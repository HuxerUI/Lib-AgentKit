#include <huxerui/agentkit/web.h>

#include "json_wire.h"
#include "runtime_internal.h"

#include <huxerui/data.h>
#include <huxerui/task.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <ranges>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace huxerui::agentkit {
namespace {

using Json = nlohmann::json;

template <class T>
AgentResult<T> FailWeb(ErrorCode code, std::string message) {
  return AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::string LowerAscii(std::string_view text) {
  std::string out(text);
  for (auto& ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

std::string Trim(std::string_view text) {
  constexpr std::string_view ws = " \t\r\n";
  const auto first = text.find_first_not_of(ws);
  if (first == text.npos) return {};
  const auto last = text.find_last_not_of(ws);
  return std::string(text.substr(first, last - first + 1));
}

bool ValidWebUrl(std::string_view url, bool allow_loopback_http = true) {
  auto parsed = Uri::Parse(url);
  if (!parsed || !parsed->Authority() || parsed->Authority()->empty() ||
      parsed->Authority()->find('@') != std::string_view::npos) {
    return false;
  }
  const auto scheme = LowerAscii(parsed->Scheme());
  if (scheme == "https") return true;
  if (scheme != "http") return false;
  if (allow_loopback_http) return true;
  return false;
}

bool ValidEndpointUrl(std::string_view url) {
  auto parsed = Uri::Parse(url);
  if (!parsed || !parsed->Authority() || parsed->Authority()->empty() ||
      parsed->Authority()->find('@') != std::string_view::npos) {
    return false;
  }
  const auto scheme = LowerAscii(parsed->Scheme());
  if (scheme == "https") return true;
  if (scheme != "http") return false;
  const auto authority = LowerAscii(*parsed->Authority());
  const auto host = authority.starts_with('[') ? authority.substr(0, authority.find(']') + 1)
                                               : authority.substr(0, authority.find(':'));
  return host == "127.0.0.1" || host == "localhost" || host == "[::1]";
}

std::string ExtractHost(std::string_view url) {
  auto parsed = Uri::Parse(url);
  if (!parsed || !parsed->Authority()) return {};
  auto authority = LowerAscii(*parsed->Authority());
  if (authority.starts_with('[')) {
    const auto close = authority.find(']');
    return close == std::string::npos ? authority : authority.substr(0, close + 1);
  }
  const auto colon = authority.find(':');
  auto host = colon == std::string::npos ? authority : authority.substr(0, colon);
  if (host.starts_with("www.")) host.erase(0, 4);
  return host;
}

bool HostMatchesDomain(std::string_view host, std::string_view domain) {
  auto h = LowerAscii(host);
  auto d = LowerAscii(domain);
  while (d.starts_with('.')) d.erase(0, 1);
  if (d.starts_with("www.")) d.erase(0, 4);
  if (d.empty() || h.size() < d.size()) return false;
  if (h == d) return true;
  return h.ends_with(d) && h[h.size() - d.size() - 1] == '.';
}

bool AllowedByDomains(std::string_view url, const std::vector<std::string>& allowed,
                      const std::vector<std::string>& blocked) {
  const auto host = ExtractHost(url);
  if (host.empty()) return false;
  for (const auto& deny : blocked) {
    if (HostMatchesDomain(host, deny)) return false;
  }
  if (allowed.empty()) return true;
  return std::ranges::any_of(allowed, [&](const std::string& allow) { return HostMatchesDomain(host, allow); });
}

std::string UrlEncode(std::string_view value) {
  static constexpr char hex[] = "0123456789ABCDEF";
  std::string encoded;
  encoded.reserve(value.size() * 2);
  for (unsigned char ch : value) {
    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
        ch == '-' || ch == '_' || ch == '.' || ch == '~') {
      encoded.push_back(static_cast<char>(ch));
    } else {
      encoded.push_back('%');
      encoded.push_back(hex[ch >> 4]);
      encoded.push_back(hex[ch & 0x0F]);
    }
  }
  return encoded;
}

std::string CleanControlChars(std::string_view bytes) {
  if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
  std::string out;
  out.reserve(bytes.size());
  for (unsigned char ch : bytes) {
    if (ch < 32 && ch != '\t' && ch != '\r' && ch != '\n') continue;
    out.push_back(static_cast<char>(ch));
  }
  if (detail::ValidUtf8(out)) return out;
  // Replace invalid UTF-8 sequences with '?'.
  std::string safe;
  safe.reserve(out.size());
  std::size_t i = 0;
  while (i < out.size()) {
    const unsigned char c = static_cast<unsigned char>(out[i]);
    std::size_t len = 1;
    if (c < 0x80) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    else { safe.push_back('?'); ++i; continue; }
    if (i + len <= out.size() && detail::ValidUtf8(std::string_view(out).substr(i, len))) {
      safe.append(out, i, len);
      i += len;
    } else {
      safe.push_back('?');
      ++i;
    }
  }
  return safe;
}

void AppendCodePointUtf8(std::string& out, std::uint32_t cp) {
  if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return;
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

std::string DecodeHtmlEntities(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '&') {
      const auto semi = text.find(';', i + 1);
      if (semi != text.npos && semi - i <= 12) {
        const auto entity = text.substr(i + 1, semi - i - 1);
        if (entity == "amp") { out.push_back('&'); i = semi + 1; continue; }
        if (entity == "lt") { out.push_back('<'); i = semi + 1; continue; }
        if (entity == "gt") { out.push_back('>'); i = semi + 1; continue; }
        if (entity == "quot") { out.push_back('"'); i = semi + 1; continue; }
        if (entity == "apos" || entity == "#39" || entity == "#x27") { out.push_back('\''); i = semi + 1; continue; }
        if (entity == "nbsp") { out.push_back(' '); i = semi + 1; continue; }
        if (entity.starts_with('#') && entity.size() >= 2) {
          std::uint32_t cp = 0;
          const bool hex = entity[1] == 'x' || entity[1] == 'X';
          const auto digits = entity.substr(hex ? 2 : 1);
          const auto res = std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
          if (res.ec == std::errc{} && res.ptr == digits.data() + digits.size() && cp >= 32) {
            AppendCodePointUtf8(out, cp);
            i = semi + 1;
            continue;
          }
        }
      }
    }
    out.push_back(text[i++]);
  }
  return out;
}

bool LimitUtf8(std::string& text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) return false;
  auto cut = max_bytes;
  while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
  text.resize(cut);
  return true;
}

std::string NormalizeWhitespace(std::string_view input, bool preserve_newlines) {
  std::string out;
  out.reserve(input.size());
  bool prev_space = false;
  int newlines = 0;
  for (char ch : input) {
    if (ch == '\r') continue;
    if (ch == '\n') {
      if (!preserve_newlines) {
        if (!prev_space && !out.empty()) { out.push_back(' '); prev_space = true; }
      } else {
        while (!out.empty() && out.back() == ' ') out.pop_back();
        if (!out.empty() && newlines < 2) { out.push_back('\n'); ++newlines; }
        prev_space = false;
      }
      continue;
    }
    if (ch == ' ' || ch == '\t') {
      if (!prev_space && !out.empty() && out.back() != '\n') {
        out.push_back(' ');
        prev_space = true;
      }
      continue;
    }
    newlines = 0;
    prev_space = false;
    out.push_back(ch);
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
  return out;
}

std::string ExtractHtmlAttribute(std::string_view tag_content, std::string_view attr) {
  const auto lower = LowerAscii(tag_content);
  auto pos = lower.find(attr);
  while (pos != std::string::npos) {
    if (pos > 0 && std::isalnum(static_cast<unsigned char>(lower[pos - 1]))) {
      pos = lower.find(attr, pos + 1);
      continue;
    }
    auto eq = lower.find_first_not_of(" \t\r\n", pos + attr.size());
    if (eq == std::string::npos || lower[eq] != '=') {
      pos = lower.find(attr, pos + 1);
      continue;
    }
    auto val_start = lower.find_first_not_of(" \t\r\n", eq + 1);
    if (val_start == std::string::npos) return {};
    if (tag_content[val_start] == '"' || tag_content[val_start] == '\'') {
      const char quote = tag_content[val_start];
      const auto end = tag_content.find(quote, val_start + 1);
      if (end != std::string_view::npos) return DecodeHtmlEntities(tag_content.substr(val_start + 1, end - val_start - 1));
    } else {
      const auto end = tag_content.find_first_of(" \t\r\n>", val_start);
      return DecodeHtmlEntities(tag_content.substr(val_start, end == std::string_view::npos ? end : end - val_start));
    }
    break;
  }
  return {};
}

struct ExtractedHtml {
  std::string title;
  std::string content;
};

ExtractedHtml ExtractHtmlContent(std::string_view html, WebFetchFormat format) {
  ExtractedHtml result;
  const bool markdown = format == WebFetchFormat::Markdown;
  std::string raw;
  raw.reserve(html.size() / 2 + 64);

  bool in_title = false;
  std::string title_buf;
  bool in_pre = false;
  bool in_code = false;
  std::string active_href;
  std::string active_link_text;
  bool in_link = false;

  const auto append_text = [&](std::string_view chunk) {
    const auto decoded = DecodeHtmlEntities(chunk);
    if (in_title) {
      title_buf += decoded;
      return;
    }
    if (in_link) active_link_text += decoded;
    else raw += decoded;
  };

  std::size_t i = 0;
  while (i < html.size()) {
    const auto lt = html.find('<', i);
    if (lt == html.npos) {
      append_text(html.substr(i));
      break;
    }
    if (lt > i) append_text(html.substr(i, lt - i));

    if (html.substr(lt).starts_with("<!--")) {
      const auto end_comment = html.find("-->", lt + 4);
      i = end_comment == html.npos ? html.size() : end_comment + 3;
      continue;
    }

    const auto gt = html.find('>', lt + 1);
    if (gt == html.npos) break;
    const auto tag_body = html.substr(lt + 1, gt - lt - 1);
    i = gt + 1;

    auto trimmed = Trim(tag_body);
    if (trimmed.empty() || trimmed[0] == '!') continue;
    const bool closing = trimmed[0] == '/';
    if (closing) trimmed.erase(0, 1);
    const auto name_end = trimmed.find_first_of(" \t\r\n/");
    const auto tag = LowerAscii(trimmed.substr(0, name_end));

    // Skip invisible/boilerplate tag subtrees completely.
    if (!closing && (tag == "script" || tag == "style" || tag == "noscript" || tag == "svg" || tag == "template" || tag == "iframe")) {
      const std::string close_marker = "</" + tag;
      auto search = i;
      while (search < html.size()) {
        const auto next = html.find('<', search);
        if (next == html.npos) { i = html.size(); break; }
        if (LowerAscii(html.substr(next, close_marker.size())) == close_marker) {
          const auto close_gt = html.find('>', next + close_marker.size());
          i = close_gt == html.npos ? html.size() : close_gt + 1;
          break;
        }
        search = next + 1;
      }
      continue;
    }

    if (tag == "title") {
      in_title = !closing;
      continue;
    }

    if (markdown) {
      if (tag == "a") {
        if (!closing) {
          const auto href = ExtractHtmlAttribute(tag_body, "href");
          if (href.starts_with("http://") || href.starts_with("https://")) {
            in_link = true;
            active_href = href;
            active_link_text.clear();
          }
        } else if (in_link) {
          const auto label = NormalizeWhitespace(active_link_text, false);
          if (!label.empty() && label != active_href) {
            raw += "[" + label + "](" + active_href + ")";
          } else if (!label.empty()) {
            raw += label;
          }
          in_link = false;
          active_href.clear();
          active_link_text.clear();
        }
        continue;
      }
      if (!closing && (tag == "h1" || tag == "h2" || tag == "h3" || tag == "h4")) {
        const int level = tag[1] - '0';
        raw += "\n\n";
        raw.append(static_cast<std::size_t>(level), '#');
        raw.push_back(' ');
        continue;
      }
      if (closing && (tag == "h1" || tag == "h2" || tag == "h3" || tag == "h4")) {
        raw += "\n\n";
        continue;
      }
      if (!closing && tag == "li") { raw += "\n- "; continue; }
      if (closing && tag == "li") { raw += "\n"; continue; }
      if (tag == "pre") {
        if (!closing && !in_pre) { in_pre = true; raw += "\n\n```\n"; }
        else if (closing && in_pre) { in_pre = false; raw += "\n```\n\n"; }
        continue;
      }
      if (tag == "code" && !in_pre) {
        if (!closing && !in_code) { in_code = true; raw.push_back('`'); }
        else if (closing && in_code) { in_code = false; raw.push_back('`'); }
        continue;
      }
    }

    if (tag == "br") {
      raw.push_back('\n');
    } else if (tag == "p" || tag == "div" || tag == "section" || tag == "article" ||
               tag == "main" || tag == "header" || tag == "footer" || tag == "tr" ||
               tag == "blockquote" || tag == "ul" || tag == "ol" || tag == "table") {
      raw += markdown ? "\n\n" : "\n";
    } else if (tag == "td" || tag == "th") {
      if (!closing) raw += " ";
      else raw += markdown ? " | " : " ";
    }
  }

  result.title = NormalizeWhitespace(title_buf, false);
  result.content = NormalizeWhitespace(raw, true);
  return result;
}

std::string StripInlineHtml(std::string_view text) {
  auto extracted = ExtractHtmlContent(text, WebFetchFormat::PlainText);
  return NormalizeWhitespace(extracted.content, false);
}

std::string HeaderValue(std::span<const HttpHeader> headers, std::string_view name) {
  const auto want = LowerAscii(name);
  for (const auto& h : headers) {
    if (LowerAscii(h.name) == want) return h.value;
  }
  return {};
}

class CustomSearchProvider final : public WebSearchProvider {
public:
  CustomSearchProvider(std::string name, std::function<Async<WebSearchResponse>(WebSearchRequest)> fn)
      : name_(std::move(name)), fn_(std::move(fn)) {}

  std::string_view Name() const override { return name_; }
  Async<WebSearchResponse> SearchAsync(WebSearchRequest request) override { return fn_(std::move(request)); }

private:
  std::string name_;
  std::function<Async<WebSearchResponse>(WebSearchRequest)> fn_;
};

class CustomFetchProvider final : public WebFetchProvider {
public:
  CustomFetchProvider(std::string name, std::function<Async<WebFetchResponse>(WebFetchRequest)> fn)
      : name_(std::move(name)), fn_(std::move(fn)) {}

  std::string_view Name() const override { return name_; }
  Async<WebFetchResponse> FetchAsync(WebFetchRequest request) override { return fn_(std::move(request)); }

private:
  std::string name_;
  std::function<Async<WebFetchResponse>(WebFetchRequest)> fn_;
};

struct WebHttpResponse {
  int status_code = 0;
  std::string final_url;
  std::string content_type;
  std::string location;
  std::string body;
  bool truncated = false;
};

#ifdef _WIN32
std::wstring ToWideWeb(std::string_view text) {
  const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(len, L'\0');
  if (len) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len);
  return out;
}

std::string FromWideWeb(std::wstring_view text) {
  const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string out(len, '\0');
  if (len) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len, nullptr, nullptr);
  return out;
}

struct WinHttpGuard {
  HINTERNET handle = nullptr;
  ~WinHttpGuard() { if (handle) WinHttpCloseHandle(handle); }
};

std::string QueryWinHttpHeader(HINTERNET req, DWORD info) {
  std::array<wchar_t, 512> buf{};
  DWORD size = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
  if (!WinHttpQueryHeaders(req, info, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size, WINHTTP_NO_HEADER_INDEX)) return {};
  return FromWideWeb(std::wstring_view(buf.data(), size / sizeof(wchar_t)));
}

AgentResult<WebHttpResponse> WinHttpFallbackRequest(HttpMethod method, std::string url,
    std::vector<HttpHeader> headers, std::string request_body, std::chrono::milliseconds timeout,
    std::uint64_t max_bytes, HttpRedirectPolicy redirect_policy, std::stop_token stop) {
  auto wide_url = ToWideWeb(url.substr(0, url.find('#')));
  URL_COMPONENTSW parts{};
  parts.dwStructSize = sizeof(parts);
  parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (!WinHttpCrackUrl(wide_url.c_str(), static_cast<DWORD>(wide_url.size()), 0, &parts) || !parts.dwHostNameLength) {
    return FailWeb<WebHttpResponse>(ErrorCode::InvalidArgument, "Invalid HTTP URL");
  }
  const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
  std::wstring target = parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
  if (parts.dwExtraInfoLength) target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
  const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;

  WinHttpGuard session{WinHttpOpen(L"AgentKit/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
  const int ms = static_cast<int>(std::clamp<long long>(timeout.count(), 1000, 60000));
  if (!session.handle || !WinHttpSetTimeouts(session.handle, ms, ms, ms, ms)) {
    return FailWeb<WebHttpResponse>(ErrorCode::ProviderFailure, "Could not initialize HTTP session");
  }
  WinHttpGuard connection{WinHttpConnect(session.handle, host.c_str(), parts.nPort, 0)};
  if (!connection.handle) return FailWeb<WebHttpResponse>(ErrorCode::ProviderFailure, "Could not connect to host");
  const wchar_t* verb = method == HttpMethod::Post ? L"POST" : L"GET";
  WinHttpGuard req{WinHttpOpenRequest(connection.handle, verb, target.c_str(), nullptr, WINHTTP_NO_REFERER,
      WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0)};
  DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
  if (redirect_policy == HttpRedirectPolicy::Manual) disabled |= WINHTTP_DISABLE_REDIRECTS;
  if (!req.handle || !WinHttpSetOption(req.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) {
    return FailWeb<WebHttpResponse>(ErrorCode::ProviderFailure, "Could not configure HTTP request");
  }
  std::wstring hdrs;
  for (const auto& h : headers) hdrs += ToWideWeb(h.name) + L": " + ToWideWeb(h.value) + L"\r\n";
  if (stop.stop_requested()) return FailWeb<WebHttpResponse>(ErrorCode::AlreadyClosed, "Request cancelled");
  const BOOL sent = WinHttpSendRequest(req.handle, hdrs.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrs.c_str(),
      static_cast<DWORD>(hdrs.size()),
      request_body.empty() ? WINHTTP_NO_REQUEST_DATA : request_body.data(),
      static_cast<DWORD>(request_body.size()), static_cast<DWORD>(request_body.size()), 0);
  if (!sent || stop.stop_requested() || !WinHttpReceiveResponse(req.handle, nullptr)) {
    return FailWeb<WebHttpResponse>(stop.stop_requested() ? ErrorCode::AlreadyClosed : ErrorCode::ProviderFailure,
        "The web request failed or timed out");
  }
  DWORD status = 0;
  DWORD sz = sizeof(status);
  if (!WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
          WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
    return FailWeb<WebHttpResponse>(ErrorCode::ProviderFailure, "Missing HTTP status code");
  }
  WebHttpResponse out{
      .status_code = static_cast<int>(status),
      .final_url = url,
      .content_type = QueryWinHttpHeader(req.handle, WINHTTP_QUERY_CONTENT_TYPE),
      .location = QueryWinHttpHeader(req.handle, WINHTTP_QUERY_LOCATION),
  };
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  const std::uint64_t cap = max_bytes ? max_bytes : (2U << 20);
  std::array<char, 8192> buf{};
  while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
    DWORD read = 0;
    if (!WinHttpReadData(req.handle, buf.data(), static_cast<DWORD>(buf.size()), &read)) {
      return FailWeb<WebHttpResponse>(ErrorCode::ProviderFailure, "Could not read HTTP response body");
    }
    if (read == 0) return AgentResult<WebHttpResponse>::Success(std::move(out));
    const auto remaining = out.body.size() < cap ? static_cast<std::size_t>(cap - out.body.size()) : 0U;
    const auto take = std::min<std::size_t>(read, remaining);
    out.body.append(buf.data(), take);
    if (take < read) {
      out.truncated = true;
      return AgentResult<WebHttpResponse>::Success(std::move(out));
    }
  }
  return FailWeb<WebHttpResponse>(stop.stop_requested() ? ErrorCode::AlreadyClosed : ErrorCode::DeadlineExceeded,
      "HTTP response timed out");
}
#endif

Async<WebHttpResponse> ExecuteWebHttp(std::shared_ptr<HttpClient> client, HttpMethod method, std::string url,
    std::vector<HttpHeader> headers, std::string request_body, std::chrono::milliseconds timeout,
    std::uint64_t max_bytes, HttpRedirectPolicy redirect_policy, std::stop_token stop) {
  if (stop.stop_requested()) co_return FailWeb<WebHttpResponse>(ErrorCode::AlreadyClosed, "Request cancelled");
  auto http = client ? std::move(client) : std::make_shared<HttpClient>();
  HttpRequest req{
      .url = url,
      .method = method,
      .headers = headers,
      .timeout = timeout,
      .max_response_bytes = max_bytes,
      .redirect_policy = redirect_policy,
  };
  if (!request_body.empty()) req.body = HttpBody(request_body);
  auto sent = co_await http->SendAsync(std::move(req));
  if (stop.stop_requested()) co_return FailWeb<WebHttpResponse>(ErrorCode::AlreadyClosed, "Request cancelled");
  if (!sent.Succeeded()) {
#ifdef _WIN32
    if (sent.Error().code == HttpErrorCode::Unsupported) {
      co_return co_await huxerui::RunWorker(WinHttpFallbackRequest, method, std::move(url),
          std::move(headers), std::move(request_body), timeout, max_bytes, redirect_policy, stop);
    }
#endif
    const auto code = sent.Error().code == HttpErrorCode::Timeout ? ErrorCode::DeadlineExceeded : ErrorCode::ProviderFailure;
    co_return FailWeb<WebHttpResponse>(code, sent.Error().message);
  }
  auto response = std::move(sent).Value();
  WebHttpResponse out{
      .status_code = response.StatusCode(),
      .final_url = response.Url().empty() ? url : response.Url(),
      .content_type = HeaderValue(response.Headers(), "content-type"),
      .location = HeaderValue(response.Headers(), "location"),
  };
  const std::uint64_t cap = max_bytes ? max_bytes : (2U << 20);
  for (;;) {
    if (stop.stop_requested()) co_return FailWeb<WebHttpResponse>(ErrorCode::AlreadyClosed, "Request cancelled");
    auto chunk = co_await response.Body().ReadAsync(32 * 1024);
    if (!chunk.Succeeded()) {
      if (chunk.Error().code == IoErrorCode::TooLarge && !out.body.empty()) {
        out.truncated = true;
        break;
      }
      co_return FailWeb<WebHttpResponse>(ErrorCode::ProviderFailure, "Could not read HTTP response body");
    }
    if (chunk.Value().empty()) break;
    const auto remaining = out.body.size() < cap ? static_cast<std::size_t>(cap - out.body.size()) : 0U;
    const auto take = std::min(chunk.Value().size(), remaining);
    out.body.append(reinterpret_cast<const char*>(chunk.Value().data()), take);
    if (take < chunk.Value().size()) {
      out.truncated = true;
      break;
    }
  }
  co_return AgentResult<WebHttpResponse>::Success(std::move(out));
}

class BraveSearchProvider final : public WebSearchProvider {
public:
  BraveSearchProvider(BraveWebSearchOptions options, std::shared_ptr<HttpClient> client)
      : options_(std::move(options)), client_(std::move(client)) {}

  std::string_view Name() const override { return "brave"; }

  Async<WebSearchResponse> SearchAsync(WebSearchRequest request) override {
    if (request.stop.stop_requested()) co_return FailWeb<WebSearchResponse>(ErrorCode::AlreadyClosed, "Search cancelled");
    if (!ValidEndpointUrl(options_.endpoint)) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::InvalidArgument, "Brave search endpoint URL is invalid");
    }
    if (!options_.api_key) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::PermissionDenied, "Brave search API key is not configured");
    }
    auto key = co_await options_.api_key();
    if (!key.Succeeded()) co_return AgentResult<WebSearchResponse>::Failure(key.Error());
    if (key.Value().empty() || key.Value().size() > 1024 ||
        std::ranges::any_of(key.Value(), [](unsigned char ch) { return ch <= 32 || ch >= 127; })) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::PermissionDenied, "Brave search API key is invalid");
    }

    const unsigned count = std::clamp(request.max_results, 1U, 10U);
    std::string url = options_.endpoint;
    url += (url.find('?') == std::string::npos ? "?" : "&");
    url += "q=" + UrlEncode(request.query) + "&count=" + std::to_string(count);
    if (request.freshness && !request.freshness->empty()) {
      std::string f = LowerAscii(*request.freshness);
      if (f == "day") url += "&freshness=pd";
      else if (f == "week") url += "&freshness=pw";
      else if (f == "month") url += "&freshness=pm";
      else if (f == "year") url += "&freshness=py";
    }
    if (request.language && !request.language->empty() && request.language->size() <= 16) {
      url += "&search_lang=" + UrlEncode(*request.language);
    }

    auto sent = co_await ExecuteWebHttp(client_, HttpMethod::Get, std::move(url),
        {{"Accept", "application/json"}, {"X-Subscription-Token", std::move(key).Value()}}, {},
        options_.timeout, 2U << 20, HttpRedirectPolicy::Manual, request.stop);
    if (!sent.Succeeded()) {
      co_return FailWeb<WebSearchResponse>(sent.Error().code, "Brave search request failed: " + sent.Error().message);
    }
    const int status = sent.Value().status_code;
    if (status < 200 || status >= 300) {
      const auto code = status == 429 ? ErrorCode::RateLimited
          : (status == 401 || status == 403) ? ErrorCode::PermissionDenied : ErrorCode::ProviderFailure;
      co_return FailWeb<WebSearchResponse>(code, "Brave search returned HTTP " + std::to_string(status));
    }
    const auto doc = Json::parse(sent.Value().body, nullptr, false);
    if (!doc.is_object() || !doc.contains("web") || !doc.at("web").is_object() ||
        !doc.at("web").contains("results") || !doc.at("web").at("results").is_array()) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::ProviderFailure, "The search provider did not return a result list");
    }

    WebSearchResponse response{.query = request.query, .provider = "brave"};
    for (const auto& entry : doc.at("web").at("results")) {
      if (!entry.is_object() || !entry.contains("url") || !entry.at("url").is_string()) continue;
      const auto result_url = entry.at("url").get<std::string>();
      if (!ValidWebUrl(result_url) || !AllowedByDomains(result_url, request.allowed_domains, request.blocked_domains)) continue;
      auto title = entry.contains("title") && entry.at("title").is_string()
          ? StripInlineHtml(entry.at("title").get<std::string>()) : std::string{};
      auto snippet = entry.contains("description") && entry.at("description").is_string()
          ? StripInlineHtml(entry.at("description").get<std::string>()) : std::string{};
      LimitUtf8(title, 400);
      LimitUtf8(snippet, 800);
      std::optional<std::string> published;
      if (entry.contains("age") && entry.at("age").is_string()) published = entry.at("age").get<std::string>();
      response.results.push_back({
          .title = std::move(title),
          .url = result_url,
          .snippet = std::move(snippet),
          .source_name = ExtractHost(result_url),
          .published_at = std::move(published),
      });
      if (response.results.size() >= count) break;
    }
    co_return AgentResult<WebSearchResponse>::Success(std::move(response));
  }

private:
  BraveWebSearchOptions options_;
  std::shared_ptr<HttpClient> client_;
};

class TavilySearchProvider final : public WebSearchProvider {
public:
  TavilySearchProvider(TavilyWebSearchOptions options, std::shared_ptr<HttpClient> client)
      : options_(std::move(options)), client_(std::move(client)) {}

  std::string_view Name() const override { return "tavily"; }

  Async<WebSearchResponse> SearchAsync(WebSearchRequest request) override {
    if (request.stop.stop_requested()) co_return FailWeb<WebSearchResponse>(ErrorCode::AlreadyClosed, "Search cancelled");
    if (!ValidEndpointUrl(options_.endpoint)) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::InvalidArgument, "Tavily search endpoint URL is invalid");
    }
    if (!options_.api_key) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::PermissionDenied, "Tavily search API key is not configured");
    }
    auto key = co_await options_.api_key();
    if (!key.Succeeded()) co_return AgentResult<WebSearchResponse>::Failure(key.Error());
    if (key.Value().empty() || key.Value().size() > 1024) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::PermissionDenied, "Tavily search API key is invalid");
    }

    const unsigned count = std::clamp(request.max_results, 1U, 10U);
    Json payload{
        {"api_key", key.Value()},
        {"query", request.query},
        {"max_results", count},
        {"search_depth", "basic"},
    };
    if (!request.allowed_domains.empty()) payload["include_domains"] = request.allowed_domains;
    if (!request.blocked_domains.empty()) payload["exclude_domains"] = request.blocked_domains;

    auto sent = co_await ExecuteWebHttp(client_, HttpMethod::Post, options_.endpoint,
        {{"Content-Type", "application/json"}, {"Accept", "application/json"}}, payload.dump(),
        options_.timeout, 2U << 20, HttpRedirectPolicy::Manual, request.stop);
    if (!sent.Succeeded()) {
      co_return FailWeb<WebSearchResponse>(sent.Error().code, "Tavily search request failed: " + sent.Error().message);
    }
    const int status = sent.Value().status_code;
    if (status < 200 || status >= 300) {
      const auto code = status == 429 ? ErrorCode::RateLimited
          : (status == 401 || status == 403) ? ErrorCode::PermissionDenied : ErrorCode::ProviderFailure;
      co_return FailWeb<WebSearchResponse>(code, "Tavily search returned HTTP " + std::to_string(status));
    }
    const auto doc = Json::parse(sent.Value().body, nullptr, false);
    if (!doc.is_object() || !doc.contains("results") || !doc.at("results").is_array()) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::ProviderFailure, "Tavily did not return a result list");
    }

    WebSearchResponse response{.query = request.query, .provider = "tavily"};
    for (const auto& entry : doc.at("results")) {
      if (!entry.is_object() || !entry.contains("url") || !entry.at("url").is_string()) continue;
      const auto result_url = entry.at("url").get<std::string>();
      if (!ValidWebUrl(result_url) || !AllowedByDomains(result_url, request.allowed_domains, request.blocked_domains)) continue;
      auto title = entry.contains("title") && entry.at("title").is_string()
          ? StripInlineHtml(entry.at("title").get<std::string>()) : std::string{};
      auto snippet = entry.contains("content") && entry.at("content").is_string()
          ? StripInlineHtml(entry.at("content").get<std::string>()) : std::string{};
      LimitUtf8(title, 400);
      LimitUtf8(snippet, 800);
      std::optional<std::string> published;
      if (entry.contains("published_date") && entry.at("published_date").is_string()) {
        published = entry.at("published_date").get<std::string>();
      }
      response.results.push_back({
          .title = std::move(title),
          .url = result_url,
          .snippet = std::move(snippet),
          .source_name = ExtractHost(result_url),
          .published_at = std::move(published),
      });
      if (response.results.size() >= count) break;
    }
    co_return AgentResult<WebSearchResponse>::Success(std::move(response));
  }

private:
  TavilyWebSearchOptions options_;
  std::shared_ptr<HttpClient> client_;
};

class SearxngSearchProvider final : public WebSearchProvider {
public:
  SearxngSearchProvider(SearxngWebSearchOptions options, std::shared_ptr<HttpClient> client)
      : options_(std::move(options)), client_(std::move(client)) {}

  std::string_view Name() const override { return "searxng"; }

  Async<WebSearchResponse> SearchAsync(WebSearchRequest request) override {
    if (request.stop.stop_requested()) co_return FailWeb<WebSearchResponse>(ErrorCode::AlreadyClosed, "Search cancelled");
    if (!ValidEndpointUrl(options_.endpoint)) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::InvalidArgument, "SearXNG search endpoint URL is invalid");
    }

    const unsigned count = std::clamp(request.max_results, 1U, 10U);
    std::string url = options_.endpoint;
    url += (url.find('?') == std::string::npos ? "?" : "&");
    url += "q=" + UrlEncode(request.query) + "&format=json";
    if (request.language && !request.language->empty() && request.language->size() <= 16) {
      url += "&language=" + UrlEncode(*request.language);
    }

    std::vector<HttpHeader> headers{{"Accept", "application/json"}};
    if (options_.api_key) {
      auto key = co_await options_.api_key();
      if (!key.Succeeded()) co_return AgentResult<WebSearchResponse>::Failure(key.Error());
      if (!key.Value().empty()) headers.push_back({"Authorization", "Bearer " + std::move(key).Value()});
    }

    auto sent = co_await ExecuteWebHttp(client_, HttpMethod::Get, std::move(url), std::move(headers), {},
        options_.timeout, 2U << 20, HttpRedirectPolicy::Manual, request.stop);
    if (!sent.Succeeded()) {
      co_return FailWeb<WebSearchResponse>(sent.Error().code, "SearXNG search request failed: " + sent.Error().message);
    }
    const int status = sent.Value().status_code;
    if (status < 200 || status >= 300) {
      const auto code = status == 429 ? ErrorCode::RateLimited
          : (status == 401 || status == 403) ? ErrorCode::PermissionDenied : ErrorCode::ProviderFailure;
      co_return FailWeb<WebSearchResponse>(code, "SearXNG search returned HTTP " + std::to_string(status));
    }
    const auto doc = Json::parse(sent.Value().body, nullptr, false);
    if (!doc.is_object() || !doc.contains("results") || !doc.at("results").is_array()) {
      co_return FailWeb<WebSearchResponse>(ErrorCode::ProviderFailure, "SearXNG did not return a result list");
    }

    WebSearchResponse response{.query = request.query, .provider = "searxng"};
    for (const auto& entry : doc.at("results")) {
      if (!entry.is_object() || !entry.contains("url") || !entry.at("url").is_string()) continue;
      const auto result_url = entry.at("url").get<std::string>();
      if (!ValidWebUrl(result_url) || !AllowedByDomains(result_url, request.allowed_domains, request.blocked_domains)) continue;
      auto title = entry.contains("title") && entry.at("title").is_string()
          ? StripInlineHtml(entry.at("title").get<std::string>()) : std::string{};
      auto snippet = entry.contains("content") && entry.at("content").is_string()
          ? StripInlineHtml(entry.at("content").get<std::string>()) : std::string{};
      LimitUtf8(title, 400);
      LimitUtf8(snippet, 800);
      std::optional<std::string> published;
      if (entry.contains("publishedDate") && entry.at("publishedDate").is_string()) {
        published = entry.at("publishedDate").get<std::string>();
      }
      response.results.push_back({
          .title = std::move(title),
          .url = result_url,
          .snippet = std::move(snippet),
          .source_name = ExtractHost(result_url),
          .published_at = std::move(published),
      });
      if (response.results.size() >= count) break;
    }
    co_return AgentResult<WebSearchResponse>::Success(std::move(response));
  }

private:
  SearxngWebSearchOptions options_;
  std::shared_ptr<HttpClient> client_;
};

class HttpFetchProvider final : public WebFetchProvider {
public:
  HttpFetchProvider(HttpWebFetchOptions options, std::shared_ptr<HttpClient> client)
      : options_(std::move(options)), client_(std::move(client)) {}

  std::string_view Name() const override { return "http"; }

  Async<WebFetchResponse> FetchAsync(WebFetchRequest request) override {
    if (request.stop.stop_requested()) co_return FailWeb<WebFetchResponse>(ErrorCode::AlreadyClosed, "Fetch cancelled");
    if (!ValidWebUrl(request.url)) {
      co_return FailWeb<WebFetchResponse>(ErrorCode::InvalidArgument, "Expected a valid HTTP or HTTPS URL");
    }
    if (options_.validate_url) {
      auto checked = options_.validate_url(request.url);
      if (!checked.Succeeded()) co_return AgentResult<WebFetchResponse>::Failure(checked.Error());
    }

    auto sent = co_await ExecuteWebHttp(client_, HttpMethod::Get, request.url,
        {{"Accept", "text/html, text/markdown, text/plain, application/json"}}, {},
        options_.timeout, options_.max_response_bytes, options_.redirect_policy, request.stop);
    if (!sent.Succeeded()) {
      co_return FailWeb<WebFetchResponse>(sent.Error().code, "Could not fetch web page: " + sent.Error().message);
    }
    auto response = std::move(sent).Value();
    const int status = response.status_code;
    if (status >= 300 && status < 400) {
      auto msg = "The server redirected the approved URL (HTTP " + std::to_string(status) + ").";
      if (!response.location.empty()) msg += " Request the destination separately: " + response.location;
      co_return FailWeb<WebFetchResponse>(ErrorCode::PermissionDenied, std::move(msg));
    }
    if (status < 200 || status >= 300) {
      const auto code = status == 429 ? ErrorCode::RateLimited
          : (status == 401 || status == 403) ? ErrorCode::PermissionDenied : ErrorCode::ProviderFailure;
      co_return FailWeb<WebFetchResponse>(code, "Web page returned HTTP " + std::to_string(status));
    }

    const auto mime = Trim(LowerAscii(response.content_type.substr(0, response.content_type.find(';'))));
    if (!mime.empty() && !mime.starts_with("text/") && mime != "application/json" &&
        mime != "application/xml" && mime != "application/xhtml+xml") {
      co_return FailWeb<WebFetchResponse>(ErrorCode::Unsupported, "This URL does not return a text page");
    }

    const std::size_t char_cap = request.max_chars > 0 ? request.max_chars : options_.max_output_chars;
    WebFetchResponse out{
        .url = request.url,
        .final_url = response.final_url.empty() ? request.url : response.final_url,
        .status_code = status,
        .content_type = mime,
        .truncated = response.truncated,
    };
    const bool is_html = mime == "text/html" || mime == "application/xhtml+xml" ||
        (mime.empty() && LowerAscii(std::string_view(response.body).substr(0, 64)).find("<html") != std::string::npos);
    if (is_html && request.format != WebFetchFormat::Raw) {
      auto extracted = ExtractHtmlContent(CleanControlChars(response.body), request.format);
      out.title = std::move(extracted.title);
      out.content = std::move(extracted.content);
    } else {
      out.content = CleanControlChars(response.body);
    }
    out.truncated |= LimitUtf8(out.content, char_cap);
    co_return AgentResult<WebFetchResponse>::Success(std::move(out));
  }

private:
  HttpWebFetchOptions options_;
  std::shared_ptr<HttpClient> client_;
};

JsonSchema BuildSchema(Json properties, const char* required) {
  return {detail::FromWireJson(Json{
      {"type", "object"},
      {"properties", std::move(properties)},
      {"required", Json::array({required})},
      {"additionalProperties", false},
  })};
}

} // namespace

std::shared_ptr<WebSearchProvider> MakeCustomWebSearchProvider(
    std::string name, std::function<Async<WebSearchResponse>(WebSearchRequest)> search) {
  if (name.empty()) name = "custom";
  return std::make_shared<CustomSearchProvider>(std::move(name), std::move(search));
}

std::shared_ptr<WebFetchProvider> MakeCustomWebFetchProvider(
    std::string name, std::function<Async<WebFetchResponse>(WebFetchRequest)> fetch) {
  if (name.empty()) name = "custom";
  return std::make_shared<CustomFetchProvider>(std::move(name), std::move(fetch));
}

std::shared_ptr<WebSearchProvider> MakeBraveWebSearchProvider(
    BraveWebSearchOptions options, std::shared_ptr<HttpClient> client) {
  return std::make_shared<BraveSearchProvider>(std::move(options), std::move(client));
}

std::shared_ptr<WebSearchProvider> MakeTavilyWebSearchProvider(
    TavilyWebSearchOptions options, std::shared_ptr<HttpClient> client) {
  return std::make_shared<TavilySearchProvider>(std::move(options), std::move(client));
}

std::shared_ptr<WebSearchProvider> MakeSearxngWebSearchProvider(
    SearxngWebSearchOptions options, std::shared_ptr<HttpClient> client) {
  return std::make_shared<SearxngSearchProvider>(std::move(options), std::move(client));
}

std::shared_ptr<WebFetchProvider> MakeHttpWebFetchProvider(
    HttpWebFetchOptions options, std::shared_ptr<HttpClient> client) {
  return std::make_shared<HttpFetchProvider>(std::move(options), std::move(client));
}

JsonSchema WebSourcesContentSchema() {
  return {detail::FromWireJson(Json::parse(R"({
    "type": "object",
    "required": ["kind", "sources"],
    "additionalProperties": false,
    "properties": {
      "kind": {"type": "string", "enum": ["search", "fetch"]},
      "query": {"type": "string"},
      "provider": {"type": "string"},
      "sources": {
        "type": "array",
        "items": {
          "type": "object",
          "required": ["title", "url"],
          "additionalProperties": false,
          "properties": {
            "title": {"type": "string"},
            "url": {"type": "string"},
            "snippet": {"type": "string"},
            "source_name": {"type": "string"}
          }
        }
      }
    }
  })"))};
}

ToolDefinition MakeWebSearchTool(WebToolsOptions options) {
  auto shared = std::make_shared<WebToolsOptions>(std::move(options));
  return {
      .id = WebSearchTool,
      .version = 1,
      .description = "Search the web using the configured search provider. Returns titles, URLs, and short snippets.",
      .input_schema = BuildSchema({
          {"query", {{"type", "string"}, {"minLength", 1}, {"maxLength", 400}}},
          {"max_results", {{"type", "integer"}, {"minimum", 1}, {"maximum", 10}}},
      }, "query"),
      .effect = ToolEffect::Read,
      .concurrency = ToolConcurrency::ReadOnly,
      .prepare = [shared](ToolPrepareContext, ToolRequest request) -> Async<PreparedChange> {
        const auto provider = shared->search_provider ? shared->search_provider() : nullptr;
        if (!provider) {
          co_return FailWeb<PreparedChange>(ErrorCode::Unsupported, "Web search is not configured");
        }
        const auto args = detail::ToWireJson(request.arguments);
        const auto query = args.at("query").get<std::string>();
        if (query.empty() || query.size() > 400 ||
            std::ranges::any_of(query, [](unsigned char ch) { return ch < 32 || ch == 127; })) {
          co_return FailWeb<PreparedChange>(ErrorCode::InvalidArgument, "Enter a search query of at most 400 UTF-8 bytes");
        }
        const unsigned max_results = std::clamp(args.value("max_results", 5U), 1U, 10U);
        WebSearchRequest req{.query = query, .max_results = max_results};
        Json plan{{"query", query}, {"max_results", max_results}, {"provider", std::string(provider->Name())}};
        if (shared->capture_revision) plan["revision"] = shared->capture_revision();
        const auto title = shared->search_title ? shared->search_title() : std::string("Search the web");
        const auto summary = shared->format_search_preview ? shared->format_search_preview(req)
            : (std::string(provider->Name()) + "\n" + query);
        co_return AgentResult<PreparedChange>::Success({
            .preview = {.title = title, .summary = summary},
            .execution_data = detail::FromWireJson(std::move(plan)),
            .undo_support = UndoSupport::None,
        });
      },
      .execute = [shared](ToolContext context, PreparedToolCall call) -> Async<ToolExecutionResult> {
        using Execution = AgentResult<ToolExecutionResult>;
        const auto plan = detail::ToWireJson(call.change.execution_data);
        const auto revision = plan.value("revision", std::string{});
        const auto interrupted = [&] {
          return context.StopToken().stop_requested() ||
              (shared->revision_changed && !revision.empty() && shared->revision_changed(revision));
        };
        if (interrupted()) co_return Execution::Success({.outcome = ToolOutcome::Cancelled});
        const auto provider = shared->search_provider ? shared->search_provider() : nullptr;
        if (!provider) {
          co_return FailWeb<ToolExecutionResult>(ErrorCode::Conflict, "Web search configuration changed");
        }
        WebSearchRequest req{
            .query = plan.at("query").get<std::string>(),
            .max_results = std::clamp(plan.value("max_results", 5U), 1U, 10U),
            .stop = context.StopToken(),
        };
        auto result = co_await provider->SearchAsync(std::move(req));
        if (interrupted()) co_return Execution::Success({.outcome = ToolOutcome::Cancelled});
        if (!result.Succeeded()) {
          co_return Execution::Success({.outcome = ToolOutcome::Failed, .reason = result.Error()});
        }
        Json results = Json::array();
        Json sources = Json::array();
        std::string fallback;
        for (const auto& item : result.Value().results) {
          Json row{{"title", item.title}, {"url", item.url}, {"snippet", item.snippet}};
          if (!item.source_name.empty()) row["source_name"] = item.source_name;
          if (item.published_at) row["published_at"] = *item.published_at;
          results.push_back(std::move(row));
          sources.push_back({
              {"title", item.title.empty() ? item.url : item.title},
              {"url", item.url},
              {"snippet", item.snippet},
              {"source_name", item.source_name.empty() ? ExtractHost(item.url) : item.source_name},
          });
          if (!fallback.empty()) fallback += "\n";
          fallback += "- " + (item.title.empty() ? item.url : item.title) + " (" + item.url + ")";
        }
        ToolExecutionResult output{
            .outcome = ToolOutcome::Succeeded,
            .model_value = detail::FromWireJson(Json{
                {"query", result.Value().query},
                {"provider", result.Value().provider},
                {"results", std::move(results)},
            }),
        };
        if (shared->emit_source_blocks && !sources.empty()) {
          output.blocks.push_back({
              BlockId{NewCommandId().value},
              CustomBlock{
                  WebSourcesContent,
                  detail::FromWireJson(Json{
                      {"kind", "search"},
                      {"query", result.Value().query},
                      {"provider", result.Value().provider},
                      {"sources", std::move(sources)},
                  }),
                  std::move(fallback),
              },
          });
        }
        co_return Execution::Success(std::move(output));
      },
  };
}

ToolDefinition MakeWebFetchTool(WebToolsOptions options) {
  auto shared = std::make_shared<WebToolsOptions>(std::move(options));
  auto default_provider = MakeHttpWebFetchProvider();
  return {
      .id = WebFetchTool,
      .version = 1,
      .description = "Read an HTTP or HTTPS web page as clean Markdown or text. Returns the URL, title, text, and whether it was truncated.",
      .input_schema = BuildSchema({{"url", {{"type", "string"}, {"minLength", 1}, {"maxLength", 4096}}}}, "url"),
      .effect = ToolEffect::Read,
      .concurrency = ToolConcurrency::ReadOnly,
      .prepare = [shared](ToolPrepareContext, ToolRequest request) -> Async<PreparedChange> {
        const auto args = detail::ToWireJson(request.arguments);
        const auto url = args.at("url").get<std::string>();
        if (!ValidWebUrl(url)) {
          co_return FailWeb<PreparedChange>(ErrorCode::InvalidArgument, "The web URL or search endpoint is invalid");
        }
        if (shared->authorize_url) {
          auto ok = shared->authorize_url(url);
          if (!ok.Succeeded()) co_return AgentResult<PreparedChange>::Failure(ok.Error());
        }
        WebFetchRequest req{.url = url, .format = shared->default_fetch_format};
        Json plan{{"url", url}};
        if (shared->capture_revision) plan["revision"] = shared->capture_revision();
        const auto title = shared->fetch_title ? shared->fetch_title() : std::string("Read a web page");
        const auto summary = shared->format_fetch_preview ? shared->format_fetch_preview(req) : url;
        co_return AgentResult<PreparedChange>::Success({
            .preview = {.title = title, .summary = summary},
            .execution_data = detail::FromWireJson(std::move(plan)),
            .undo_support = UndoSupport::None,
        });
      },
      .execute = [shared, default_provider](ToolContext context, PreparedToolCall call) -> Async<ToolExecutionResult> {
        using Execution = AgentResult<ToolExecutionResult>;
        const auto plan = detail::ToWireJson(call.change.execution_data);
        const auto revision = plan.value("revision", std::string{});
        const auto interrupted = [&] {
          return context.StopToken().stop_requested() ||
              (shared->revision_changed && !revision.empty() && shared->revision_changed(revision));
        };
        if (interrupted()) co_return Execution::Success({.outcome = ToolOutcome::Cancelled});
        const auto url = plan.at("url").get<std::string>();
        if (shared->authorize_url) {
          auto ok = shared->authorize_url(url);
          if (!ok.Succeeded()) co_return Execution::Success({.outcome = ToolOutcome::Failed, .reason = ok.Error()});
        }
        auto provider = shared->fetch_provider ? shared->fetch_provider() : default_provider;
        if (!provider) provider = default_provider;
        WebFetchRequest req{
            .url = url,
            .format = shared->default_fetch_format,
            .stop = context.StopToken(),
        };
        auto result = co_await provider->FetchAsync(std::move(req));
        if (interrupted()) co_return Execution::Success({.outcome = ToolOutcome::Cancelled});
        if (!result.Succeeded()) {
          co_return Execution::Success({.outcome = ToolOutcome::Failed, .reason = result.Error()});
        }
        const auto& page = result.Value();
        ToolExecutionResult output{
            .outcome = ToolOutcome::Succeeded,
            .model_value = detail::FromWireJson(Json{
                {"url", page.url},
                {"final_url", page.final_url},
                {"title", page.title},
                {"text", page.content},
                {"truncated", page.truncated},
            }),
        };
        if (shared->emit_source_blocks) {
          const auto display_title = page.title.empty() ? ExtractHost(page.url) : page.title;
          auto snippet = page.content;
          LimitUtf8(snippet, 220);
          output.blocks.push_back({
              BlockId{NewCommandId().value},
              CustomBlock{
                  WebSourcesContent,
                  detail::FromWireJson(Json{
                      {"kind", "fetch"},
                      {"sources", Json::array({Json{
                          {"title", display_title.empty() ? page.url : display_title},
                          {"url", page.url},
                          {"snippet", NormalizeWhitespace(snippet, false)},
                          {"source_name", ExtractHost(page.url)},
                      }})},
                  }),
                  display_title + " (" + page.url + ")",
              },
          });
        }
        co_return Execution::Success(std::move(output));
      },
  };
}

} // namespace huxerui::agentkit
