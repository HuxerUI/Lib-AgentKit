#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#include "mcp_oauth.h"
#include "../../../support/third_party/picosha2.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cstring>
#include <ranges>

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;
using Json = nlohmann::json;
using namespace std::chrono_literals;

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::wstring Wide(std::string_view value) {
  if (value.empty()) return {};
  const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
  if (!length) throw std::invalid_argument("Invalid URL or header");
  std::wstring result(length, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), length);
  return result;
}

std::string ReadHeader(HINTERNET request, DWORD name, LPCWSTR custom = WINHTTP_HEADER_NAME_BY_INDEX) {
  DWORD bytes = 0;
  WinHttpQueryHeaders(request, name, custom, nullptr, &bytes, WINHTTP_NO_HEADER_INDEX);
  if (!bytes || bytes > 32768) return {};
  std::wstring value(bytes / sizeof(wchar_t), L'\0');
  if (!WinHttpQueryHeaders(request, name, custom, value.data(), &bytes, WINHTTP_NO_HEADER_INDEX)) return {};
  value.resize(bytes / sizeof(wchar_t));
  const auto length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
  std::string utf8(length, '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), utf8.data(), length, nullptr, nullptr);
  return utf8;
}

struct HttpHandle {
  HINTERNET handle;
  ~HttpHandle() { if (handle) WinHttpCloseHandle(handle); }
};

struct Endpoint {
  std::wstring host;
  INTERNET_PORT port;
  std::wstring path;
  bool secure;
  std::string origin;
};

Endpoint ParseEndpoint(const std::string& url) {
  if (url.empty() || url.size() > 8192 || url.find_first_of("#\\ \t\r\n") != url.npos || url.find('\0') != url.npos)
    throw std::invalid_argument("Invalid OAuth endpoint");
  auto wide = Wide(url);
  URL_COMPONENTS parts{sizeof(parts)};
  parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = parts.dwUserNameLength = parts.dwPasswordLength = DWORD(-1);
  if (!WinHttpCrackUrl(wide.data(), static_cast<DWORD>(wide.size()), 0, &parts) ||
      !parts.dwHostNameLength || parts.dwUserNameLength || parts.dwPasswordLength)
    throw std::invalid_argument("Invalid OAuth endpoint");
  const auto colon = url.find("://");
  if (colon == url.npos) throw std::invalid_argument("Invalid OAuth endpoint");
  std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
  const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
  if (!secure && (parts.nScheme != INTERNET_SCHEME_HTTP ||
      (host != L"127.0.0.1" && host != L"localhost" && host != L"[::1]" && host != L"::1")))
    throw std::invalid_argument("OAuth endpoints must use HTTPS");
  const auto path = url.find_first_of("/?", colon + 3);
  std::wstring target = parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
  if (parts.dwExtraInfoLength) target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
  return {std::move(host), parts.nPort, std::move(target), secure, url.substr(0, path)};
}

std::string Escape(std::string_view text) {
  constexpr std::string_view hex = "0123456789ABCDEF";
  std::string result;
  for (const unsigned char ch : text) {
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
        ch == '_' || ch == '-' || ch == '.' || ch == '~') {
      result += ch;
    } else {
      result += '%';
      result += hex[ch >> 4];
      result += hex[ch & 15];
    }
  }
  return result;
}

std::string Form(std::initializer_list<std::pair<std::string_view, std::string_view>> fields) {
  std::string result;
  for (const auto& [key, value] : fields) {
    if (!result.empty()) result += '&';
    result += key;
    result += '=';
    result += Escape(value);
  }
  return result;
}

std::string Base64Url(std::span<const unsigned char> bytes) {
  constexpr std::string_view letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string result;
  unsigned value = 0;
  unsigned bits = 0;
  for (auto byte : bytes) {
    value = (value << 8) | byte;
    bits += 8;
    while (bits >= 6) {
      bits -= 6;
      result += letters[(value >> bits) & 63];
    }
  }
  if (bits) result += letters[(value << (6 - bits)) & 63];
  return result;
}

std::string RandomSecret() {
  std::array<unsigned char, 32> bytes{};
  if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    throw std::runtime_error("Could not generate OAuth state");
  return Base64Url(bytes);
}

std::string AuthParameter(std::string_view challenge, std::string_view key) {
  if (challenge.size() < 7 || _strnicmp(challenge.data(), "Bearer ", 7) != 0) return {};
  challenge.remove_prefix(7);
  const auto field = std::string(key) + "=\"";
  while (!challenge.empty()) {
    const auto start = challenge.find_first_not_of(" ,\t");
    if (start == challenge.npos) break;
    challenge.remove_prefix(start);
    if (challenge.starts_with(field)) {
      const auto end = challenge.find('"', field.size());
      if (end != challenge.npos) return std::string(challenge.substr(field.size(), end - field.size()));
      break;
    }
    const auto next = challenge.find(',');
    if (next == challenge.npos) break;
    challenge.remove_prefix(next + 1);
  }
  return {};
}

Json FetchMetadata(std::string url, std::stop_token stop) {
  auto reply = McpHttpExchange({.url = std::move(url), .headers = {{"Accept", "application/json"}}, .timeout = 8s}, {}, stop);
  if (!reply.Succeeded() || reply.Value().status != 200) return {};
  return Json::parse(reply.Value().body);
}

std::string CallbackValue(std::string_view query, std::string_view name) {
  while (!query.empty()) {
    const auto end = query.find('&');
    const auto part = query.substr(0, end);
    if (part.starts_with(name) && part.size() > name.size() && part[name.size()] == '=') {
      std::string value;
      const auto raw = part.substr(name.size() + 1);
      const auto hex = [](char ch) {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        return -1;
      };
      for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%') {
          if (i + 2 >= raw.size()) return {};
          const auto hi = hex(raw[i + 1]), lo = hex(raw[i + 2]);
          if (hi < 0 || lo < 0 || (hi == 0 && lo == 0)) return {};
          value += static_cast<char>(hi * 16 + lo);
          i += 2;
        } else {
          value += raw[i] == '+' ? ' ' : raw[i];
        }
      }
      return value;
    }
    if (end == query.npos) break;
    query.remove_prefix(end + 1);
  }
  return {};
}

struct Socket {
  SOCKET value;
  ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};

class Loopback {
public:
  Loopback() {
    WSADATA data{};
    started_ = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    if (!started_) return;
    listener_.value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener_.value == INVALID_SOCKET) return;
    const BOOL exclusive = TRUE;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(address);
    if (setsockopt(listener_.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) ||
        bind(listener_.value, reinterpret_cast<const sockaddr*>(&address), size) ||
        listen(listener_.value, 4) || getsockname(listener_.value, reinterpret_cast<sockaddr*>(&address), &size)) return;
    redirect = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/oauth/callback";
  }

  ~Loopback() {
    if (listener_.value != INVALID_SOCKET) closesocket(std::exchange(listener_.value, INVALID_SOCKET));
    if (started_) WSACleanup();
  }

  std::string Wait(std::string_view state, std::string_view issuer, bool issuer_required, std::stop_token stop) const {
    const auto deadline = std::chrono::steady_clock::now() + 2min;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
      fd_set ready;
      FD_ZERO(&ready);
      FD_SET(listener_.value, &ready);
      timeval timeout{0, 200000};
      if (select(0, &ready, nullptr, nullptr, &timeout) <= 0) continue;
      Socket client{accept(listener_.value, nullptr, nullptr)};
      if (client.value == INVALID_SOCKET) continue;
      const DWORD timeout_ms = 500;
      setsockopt(client.value, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
      setsockopt(client.value, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
      std::array<char, 2048> bytes{};
      std::string request;
      while (request.size() < 8192 && request.find("\r\n\r\n") == request.npos && !stop.stop_requested() &&
          std::chrono::steady_clock::now() < deadline) {
        const auto received = recv(client.value, bytes.data(), static_cast<int>(bytes.size()), 0);
        if (received <= 0) break;
        request.append(bytes.data(), received);
      }
      constexpr std::string_view start = "GET /oauth/callback?";
      const auto end = request.find(' ', start.size());
      const auto query = request.starts_with(start) && end != request.npos ?
          std::string_view(request).substr(start.size(), end - start.size()) : std::string_view{};
      const auto reported_issuer = CallbackValue(query, "iss");
      const bool valid = CallbackValue(query, "state") == state &&
          (reported_issuer.empty() ? !issuer_required : reported_issuer == issuer);
      auto code = valid ? CallbackValue(query, "code") : std::string{};
      auto message = valid && !code.empty() ?
          "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\nConnection: close\r\n\r\nReturn to GanWork to finish signing in." :
          "HTTP/1.1 400 Bad Request\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\nConnection: close\r\n\r\nGanWork could not accept this sign-in.";
      send(client.value, message, static_cast<int>(strlen(message)), 0);
      if (valid) return code;
    }
    return {};
  }

  std::string redirect;

private:
  bool started_ = false;
  Socket listener_{INVALID_SOCKET};
};

} // namespace

kit::AgentResult<McpHttpResponse> McpHttpExchange(McpHttpRequest input, std::string rpc_id, std::stop_token stop) {
  using Result = kit::AgentResult<McpHttpResponse>;
  const auto failed = [] { return Fail<McpHttpResponse>(kit::ErrorCode::ProviderFailure, "MCP HTTP request failed"); };
  try {
    const auto endpoint = ParseEndpoint(input.url);
    HttpHandle session{WinHttpOpen(L"GanWork/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.handle) return failed();
    const auto timeout = static_cast<int>(input.timeout.value_or(8s).count());
    if (!WinHttpSetTimeouts(session.handle, timeout, timeout, timeout, timeout)) return failed();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
    HttpHandle connection{WinHttpConnect(session.handle, endpoint.host.c_str(), endpoint.port, 0)};
    if (!connection.handle || stop.stop_requested()) return failed();
    HttpHandle request{WinHttpOpenRequest(connection.handle, input.method == HttpMethod::Post ? L"POST" : L"GET",
        endpoint.path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        endpoint.secure ? WINHTTP_FLAG_SECURE : 0)};
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!request.handle || !WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) return failed();
    std::wstring headers;
    for (const auto& [name, value] : input.headers) {
      if (value.find_first_of("\r\n") != value.npos || value.find('\0') != value.npos) return failed();
      headers += Wide(name + ": " + value + "\r\n");
    }
    const auto size = static_cast<DWORD>(input.body.size());
    if (!WinHttpSendRequest(request.handle, headers.c_str(), static_cast<DWORD>(headers.size()), input.body.data(), size, size, 0) ||
        !WinHttpReceiveResponse(request.handle, nullptr) || stop.stop_requested()) return failed();
    McpHttpResponse result;
    DWORD status_size = sizeof(result.status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
        &result.status, &status_size, WINHTTP_NO_HEADER_INDEX)) return failed();
    result.challenge = ReadHeader(request.handle, WINHTTP_QUERY_WWW_AUTHENTICATE);
    if (result.status != 200) return Result::Success(std::move(result));
    result.content_type = ReadHeader(request.handle, WINHTTP_QUERY_CONTENT_TYPE);
    result.session = ReadHeader(request.handle, WINHTTP_QUERY_CUSTOM, L"Mcp-Session-Id");
    const bool sse = !rpc_id.empty() && result.content_type.starts_with("text/event-stream");
    std::array<char, 8192> bytes{};
    std::string data;
    std::size_t total = 0;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
      DWORD count = 0;
      if (!WinHttpReadData(request.handle, bytes.data(), static_cast<DWORD>(bytes.size()), &count)) return failed();
      if (!count) return sse ? failed() : Result::Success(std::move(result));
      total += count;
      if (total > (2U << 20)) return Fail<McpHttpResponse>(kit::ErrorCode::BudgetExceeded, "MCP response is too large");
      result.body.append(bytes.data(), count);
      if (!sse) continue;
      std::size_t begin = 0;
      for (auto end = result.body.find('\n'); end != result.body.npos; end = result.body.find('\n', begin)) {
        auto line = std::string_view(result.body).substr(begin, end - begin);
        begin = end + 1;
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty() && !data.empty()) {
          const auto message = Json::parse(data);
          if (message.is_object() && message.value("id", Json{}) == rpc_id && (message.contains("result") || message.contains("error"))) {
            result.body = std::move(data);
            result.content_type = "application/json";
            return Result::Success(std::move(result));
          }
          data.clear();
        } else if (line.starts_with("data:")) {
          line.remove_prefix(5);
          if (line.starts_with(' ')) line.remove_prefix(1);
          if (!data.empty()) data += '\n';
          data += line;
        }
      }
      result.body.erase(0, begin);
    }
  } catch (const std::exception&) {
    return failed();
  }
  return failed();
}

bool OpenMcpBrowser(const std::string& url) {
  const auto wide = Wide(url);
  return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

kit::AgentResult<std::string> AuthorizeMcp(std::string resource, std::string client_id, std::string challenge,
    std::stop_token stop, std::function<bool(const std::string&)> open_browser) {
  using Result = kit::AgentResult<std::string>;
  const auto denied = [](std::string message) { return Fail<std::string>(kit::ErrorCode::PermissionDenied, std::move(message)); };
  try {
    const auto endpoint = ParseEndpoint(resource);
    const auto& origin = endpoint.origin;
    const auto metadata_url = AuthParameter(challenge, "resource_metadata");
    if (!metadata_url.empty() && endpoint.secure && !ParseEndpoint(metadata_url).secure)
      return denied("The MCP authorization metadata must use HTTPS");
    constexpr std::string_view well_known = "/.well-known/oauth-protected-resource";
    const auto path = resource.substr(origin.size(), resource.find('?') == resource.npos ?
        resource.npos : resource.find('?') - origin.size());
    auto metadata = metadata_url.empty() ? FetchMetadata(origin + std::string(well_known) + (path == "/" ? "" : path), stop) :
        FetchMetadata(metadata_url, stop);
    if (!metadata.is_object() && metadata_url.empty() && !path.empty() && path != "/")
      metadata = FetchMetadata(origin + std::string(well_known), stop);
    if (!metadata.is_object() || metadata.value("resource", "") != resource)
      return denied("The MCP resource metadata does not match the configured endpoint");
    const auto issuers = metadata.at("authorization_servers").get<std::vector<std::string>>();
    if (issuers.size() != 1) return denied("The MCP server must advertise one authorization issuer");
    const auto& issuer = issuers.front();
    const auto issuer_url = ParseEndpoint(issuer);
    if (issuer.find('?') != issuer.npos || (endpoint.secure && !issuer_url.secure))
      return denied("Invalid MCP authorization issuer");
    const auto issuer_path = issuer.substr(issuer_url.origin.size());
    auto auth = FetchMetadata(issuer_url.origin + "/.well-known/oauth-authorization-server" + issuer_path, stop);
    if (!auth.is_object()) {
      const auto base = issuer.ends_with('/') ? issuer.substr(0, issuer.size() - 1) : issuer;
      auth = FetchMetadata(base + "/.well-known/openid-configuration", stop);
    }
    if (!auth.is_object() || auth.value("issuer", "") != issuer)
      return denied("The authorization server metadata does not match its issuer");
    const auto methods = auth.value("code_challenge_methods_supported", std::vector<std::string>{});
    if (std::ranges::find(methods, "S256") == methods.end()) return denied("The authorization server does not advertise PKCE S256");
    const auto authorization = auth.at("authorization_endpoint").get<std::string>();
    const auto token_endpoint = auth.at("token_endpoint").get<std::string>();
    const auto authorization_url = ParseEndpoint(authorization);
    const auto token_url = ParseEndpoint(token_endpoint);
    if (issuer_url.secure && (!authorization_url.secure || !token_url.secure)) return denied("OAuth requires HTTPS");
    Loopback callback;
    if (callback.redirect.empty() || stop.stop_requested()) return denied("The browser sign-in callback is unavailable");
    const auto state = RandomSecret();
    const auto verifier = RandomSecret();
    std::array<unsigned char, 32> digest{};
    picosha2::hash256(verifier, digest);
    auto scope = AuthParameter(challenge, "scope");
    auto parameters = Form({{"response_type", "code"}, {"client_id", client_id}, {"redirect_uri", callback.redirect},
        {"state", state}, {"code_challenge_method", "S256"}, {"code_challenge", Base64Url(digest)}, {"resource", resource}});
    if (!scope.empty()) parameters += "&scope=" + Escape(scope);
    const auto login = authorization + (authorization.find('?') == authorization.npos ? "?" : "&") + parameters;
    if (!open_browser(login))
      return denied("Could not open the browser for MCP sign-in");
    const auto code = callback.Wait(state, issuer, auth.value("authorization_response_iss_parameter_supported", false), stop);
    if (code.empty() || stop.stop_requested()) return denied("MCP browser sign-in was cancelled or timed out");
    const auto form = Form({{"grant_type", "authorization_code"}, {"client_id", client_id}, {"code", code},
        {"redirect_uri", callback.redirect}, {"code_verifier", verifier}, {"resource", resource}});
    const auto bytes = std::as_bytes(std::span(form));
    auto token = McpHttpExchange({.url = token_endpoint, .method = HttpMethod::Post,
        .headers = {{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "application/json"}},
        .body = Bytes(bytes.begin(), bytes.end()), .timeout = 8s}, {}, stop);
    if (!token.Succeeded() || token.Value().status != 200) return denied("The authorization server rejected the MCP sign-in");
    auto credentials = Json::parse(token.Value().body);
    auto access = credentials.at("access_token").get<std::string>();
    const auto type = credentials.value("token_type", "");
    if (_stricmp(type.c_str(), "Bearer") != 0 || access.empty() || access.size() > 8192 ||
        !std::ranges::all_of(access, [](unsigned char ch) { return ch > 32 && ch < 127; }))
      return denied("The authorization server returned an invalid bearer token");
    return Result::Success(std::move(access));
  } catch (const std::exception&) {
    return denied("The MCP authorization metadata or response is invalid");
  }
}

} // namespace agentkit_preview
#endif
