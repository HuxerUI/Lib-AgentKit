#include "host_tools.h"

#include "preview_json.h"

#include <app_resources.h>
#include <huxerui/data.h>
#include <huxerui/huxerui.h>
#include <huxerui/task.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <ranges>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace agentkit_preview {

std::optional<huxerui::StringResource> HostToolLabel(const huxerui::agentkit::ToolId& id) {
  if (id == RunPowerShell) return app::strings::ui_tool_powershell;
  if (id == WebSearch) return app::strings::ui_tool_web_search;
  if (id == WebFetch) return app::strings::ui_tool_web_fetch;
  return {};
}

namespace {

namespace kit = huxerui::agentkit;
using Json = nlohmann::json;

std::string LowerAsciiWeb(std::string_view text) {
  std::string out(text);
  for (auto& ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

std::string ReadEnvValue(std::string_view name) {
  if (name.empty()) return {};
#ifdef _WIN32
  std::wstring wname(name.begin(), name.end());
  const DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
  if (!needed) return {};
  std::wstring wval(needed, L'\0');
  const DWORD count = GetEnvironmentVariableW(wname.c_str(), wval.data(), needed);
  if (!count || count >= needed) return {};
  wval.resize(count);
  const int len = WideCharToMultiByte(CP_UTF8, 0, wval.data(), static_cast<int>(wval.size()), nullptr, 0, nullptr, nullptr);
  std::string out(len, '\0');
  if (len) WideCharToMultiByte(CP_UTF8, 0, wval.data(), static_cast<int>(wval.size()), out.data(), len, nullptr, nullptr);
  return out;
#else
  std::string key(name);
  const char* val = std::getenv(key.c_str());
  return val ? std::string(val) : std::string{};
#endif
}

std::string ResolveKeyValue(std::string_view raw) {
  auto trimmed = TrimModelField(std::string(raw));
  if (trimmed.empty()) return {};
  const auto env_name = ModelKeyEnvironment(trimmed);
  if (!env_name.empty()) return ReadEnvValue(env_name);
  return trimmed;
}

bool ValidApiKey(std::string_view key) {
  return !key.empty() && key.size() <= 1024 &&
      std::ranges::none_of(key, [](unsigned char ch) { return ch <= 32 || ch >= 127; });
}

bool ValidSearchEndpointUrl(std::string_view url) {
  if (url.empty() || url.size() > 2048 ||
      std::ranges::any_of(url, [](unsigned char ch) { return ch <= 32 || ch == 127 || ch == '\\'; })) {
    return false;
  }
  const auto parsed = huxerui::Uri::Parse(url);
  if (!parsed || !parsed->Authority() || parsed->Authority()->empty() ||
      parsed->Authority()->find('@') != std::string_view::npos) {
    return false;
  }
  const auto scheme = LowerAsciiWeb(parsed->Scheme());
  if (scheme == "https") return true;
  if (scheme != "http") return false;
  auto host = *parsed->Authority();
  if (host.starts_with('[')) {
    const auto end = host.find(']');
    if (end != std::string_view::npos) host = host.substr(0, end + 1);
  } else if (const auto colon = host.find(':'); colon != std::string_view::npos) {
    host = host.substr(0, colon);
  }
  const auto lower_host = LowerAsciiWeb(host);
  return lower_host == "127.0.0.1" || lower_host == "localhost" || lower_host == "[::1]";
}

std::string WebToolLabel(huxerui::StringResource label) {
  return huxerui::UseService<huxerui::Resources>()->GetString(label);
}

} // namespace

WebSearchConfigHolder::WebSearchConfigHolder(WebSearchSettings settings, std::string env_endpoint, std::string env_key)
    : settings_(std::move(settings)), env_endpoint_(std::move(env_endpoint)), env_key_(std::move(env_key)) {}

void WebSearchConfigHolder::Update(WebSearchSettings settings) {
  std::scoped_lock lock(mutex_);
  settings_ = std::move(settings);
}

WebSearchConfigHolder::ResolvedConfig WebSearchConfigHolder::ResolveLocked() const {
  ResolvedConfig out;
  if (settings_.provider == WebSearchProviderKind::Off) {
    if (!ValidApiKey(env_key_)) return out;
    out.provider = WebSearchProviderKind::Brave;
    out.endpoint = env_endpoint_.empty() ? "https://api.search.brave.com/res/v1/web/search" : env_endpoint_;
    out.key = env_key_;
    out.valid = ValidSearchEndpointUrl(out.endpoint);
    return out;
  }
  out.provider = settings_.provider;
  out.endpoint = TrimModelField(settings_.endpoint);
  out.key = ResolveKeyValue(settings_.api_key);
  switch (out.provider) {
  case WebSearchProviderKind::Brave:
    if (out.endpoint.empty()) out.endpoint = "https://api.search.brave.com/res/v1/web/search";
    out.valid = ValidSearchEndpointUrl(out.endpoint) && ValidApiKey(out.key);
    break;
  case WebSearchProviderKind::Tavily:
    if (out.endpoint.empty()) out.endpoint = "https://api.tavily.com/search";
    out.valid = ValidSearchEndpointUrl(out.endpoint) && ValidApiKey(out.key);
    break;
  case WebSearchProviderKind::Searxng:
    out.valid = ValidSearchEndpointUrl(out.endpoint);
    break;
  case WebSearchProviderKind::Off:
    break;
  }
  return out;
}

bool WebSearchConfigHolder::Available() const {
  std::scoped_lock lock(mutex_);
  return ResolveLocked().valid;
}

std::string_view WebSearchConfigHolder::ActiveProviderName() const {
  std::scoped_lock lock(mutex_);
  const auto resolved = ResolveLocked();
  if (!resolved.valid) return "off";
  switch (resolved.provider) {
  case WebSearchProviderKind::Brave: return "brave";
  case WebSearchProviderKind::Tavily: return "tavily";
  case WebSearchProviderKind::Searxng: return "searxng";
  case WebSearchProviderKind::Off: return "off";
  }
  return "off";
}

std::string WebSearchConfigHolder::ResolvedEndpoint() const {
  std::scoped_lock lock(mutex_);
  const auto resolved = ResolveLocked();
  return resolved.valid ? resolved.endpoint : std::string{};
}

std::shared_ptr<kit::WebSearchProvider> WebSearchConfigHolder::CreateProvider() const {
  std::scoped_lock lock(mutex_);
  const auto resolved = ResolveLocked();
  if (!resolved.valid) return nullptr;
  auto key_fn = [key = resolved.key]() -> kit::Async<std::string> {
    co_return kit::AgentResult<std::string>::Success(key);
  };
  switch (resolved.provider) {
  case WebSearchProviderKind::Brave:
    return kit::MakeBraveWebSearchProvider({.endpoint = resolved.endpoint, .api_key = std::move(key_fn)});
  case WebSearchProviderKind::Tavily:
    return kit::MakeTavilyWebSearchProvider({.endpoint = resolved.endpoint, .api_key = std::move(key_fn)});
  case WebSearchProviderKind::Searxng: {
    kit::SearxngWebSearchOptions opts{.endpoint = resolved.endpoint};
    if (!resolved.key.empty()) opts.api_key = std::move(key_fn);
    return kit::MakeSearxngWebSearchProvider(std::move(opts));
  }
  case WebSearchProviderKind::Off:
    return nullptr;
  }
  return nullptr;
}

kit::AgentResult<void> RegisterWebTools(const std::shared_ptr<kit::AgentRuntime>& runtime,
    std::shared_ptr<LocalFileAccess> access, std::shared_ptr<WebSearchConfigHolder> search) {
  kit::WebToolsOptions web_options{
      .search_provider = [search]() -> std::shared_ptr<kit::WebSearchProvider> {
        return search ? search->CreateProvider() : nullptr;
      },
      .search_title = [] { return WebToolLabel(app::strings::ui_tool_web_search); },
      .fetch_title = [] { return WebToolLabel(app::strings::ui_tool_web_fetch); },
      .format_search_preview = [search](const kit::WebSearchRequest& req) {
        const auto endpoint = search ? search->ResolvedEndpoint() : std::string{};
        return endpoint.empty() ? req.query : endpoint + "\n" + req.query;
      },
      .capture_revision = [access]() {
        return access ? access->Current()->revision : std::string{};
      },
      .revision_changed = [access](std::string_view rev) {
        return access && !rev.empty() && access->Current()->revision != rev;
      },
      .default_fetch_format = kit::WebFetchFormat::Markdown,
      .emit_source_blocks = true,
  };
  auto registered = runtime->RegisterTool(kit::MakeWebFetchTool(web_options));
  if (!registered.Succeeded()) return registered;
  return runtime->RegisterTool(kit::MakeWebSearchTool(std::move(web_options)));
}

} // namespace agentkit_preview

#ifdef _WIN32
#include "ssh_workspace.h"
#include "windows_process.h"

#include <array>
#include <chrono>
#include <filesystem>

#include <wincrypt.h>

namespace agentkit_preview {
namespace {

namespace fs = std::filesystem;
namespace kit = huxerui::agentkit;
using Json = nlohmann::json;
using namespace std::chrono_literals;
using Execution = kit::AgentResult<kit::ToolExecutionResult>;

template <class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

struct Handle {
  HANDLE value = nullptr;

  ~Handle() {
    if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
  }
};

bool Interrupted(const LocalFileAccess& access, std::string_view revision, std::stop_token stop) {
  return stop.stop_requested() || access.Current()->revision != revision;
}

std::wstring Wide(std::string_view text) {
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(length, L'\0');
  if (length) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
  return result;
}

std::string Utf8(std::wstring_view text) {
  const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(length, '\0');
  if (length) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
  return result;
}

std::string CleanText(std::string text) {
  std::erase_if(text, [](unsigned char ch) { return ch < 32 && ch != '\t' && ch != '\r' && ch != '\n'; });
  if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
  return Utf8(Wide(text));
}

Execution Cancelled() {
  return Execution::Success({.outcome = kit::ToolOutcome::Cancelled});
}

Execution ProcessError(std::string message, bool started) {
  return Execution::Success({.outcome = started ? kit::ToolOutcome::ResultUnknown : kit::ToolOutcome::Failed,
      .reason = kit::AgentError{.code = started ? kit::ErrorCode::ResultUnknown : kit::ErrorCode::ProviderFailure,
          .message = std::move(message)}});
}

std::optional<fs::path> PowerShellPath() {
  std::array<wchar_t, MAX_PATH> folder{};
  const auto length = GetSystemDirectoryW(folder.data(), static_cast<UINT>(folder.size()));
  if (!length || length >= folder.size()) return {};
  return fs::path(std::wstring_view{folder.data(), length}) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
}

std::wstring PowerShellCommand(const fs::path& executable, std::string_view command) {
  std::wstring script = L"[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)\n" + Wide(command);
  DWORD size = 0;
  const auto* bytes = reinterpret_cast<const BYTE*>(script.data());
  const auto length = static_cast<DWORD>(script.size() * sizeof(wchar_t));
  constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
  if (!CryptBinaryToStringW(bytes, length, flags, nullptr, &size)) return {};
  std::wstring encoded(size, L'\0');
  if (!CryptBinaryToStringW(bytes, length, flags, encoded.data(), &size)) return {};
  encoded.resize(size);
  return L"\"" + executable.wstring() + L"\" -NoLogo -NoProfile -NonInteractive -OutputFormat Text -EncodedCommand " + encoded;
}

std::vector<wchar_t> ProcessEnvironment() {
  constexpr std::wstring_view names[]{L"APPDATA", L"CommonProgramFiles", L"COMSPEC", L"HOMEDRIVE", L"HOMEPATH", L"LOCALAPPDATA",
      L"NUMBER_OF_PROCESSORS", L"OS", L"PATH", L"PATHEXT", L"PROCESSOR_ARCHITECTURE", L"ProgramData", L"ProgramFiles",
      L"ProgramFiles(x86)", L"SystemDrive", L"SystemRoot", L"TEMP", L"TMP", L"USERNAME", L"USERPROFILE", L"WINDIR"};
  std::vector<wchar_t> result;
  for (auto name : names) {
    auto size = GetEnvironmentVariableW(name.data(), nullptr, 0);
    if (!size) continue;
    std::wstring value(size, L'\0');
    const auto count = GetEnvironmentVariableW(name.data(), value.data(), size);
    if (count >= size) continue;
    result.insert(result.end(), name.begin(), name.end());
    result.push_back(L'=');
    result.insert(result.end(), value.begin(), value.begin() + count);
    result.push_back(L'\0');
  }
  if (result.empty()) result.push_back(L'\0');
  result.push_back(L'\0');
  return result;
}

struct ProcessPipe {
  Handle read, write;
  std::string text;
  bool truncated = false;

  bool Open(SECURITY_ATTRIBUTES& inherit) {
    return CreatePipe(&read.value, &write.value, &inherit, 0) &&
        SetHandleInformation(read.value, HANDLE_FLAG_INHERIT, 0);
  }

  bool Drain(std::size_t max_output) {
    std::array<char, 8192> buffer{};
    DWORD available = 0;
    if (!PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr))
      return GetLastError() == ERROR_BROKEN_PIPE;
    if (!available) return true;
    DWORD count = 0;
    if (!ReadFile(read.value, buffer.data(), std::min(available, static_cast<DWORD>(buffer.size())), &count, nullptr))
      return GetLastError() == ERROR_BROKEN_PIPE;
    const auto keep = std::min<std::size_t>(count, max_output - text.size());
    text.append(buffer.data(), keep);
    truncated |= keep < count;
    return true;
  }
};

HANDLE OpenProcessInput(SECURITY_ATTRIBUTES& inherit, std::string_view bytes) {
  if (bytes.empty()) return CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  std::array<wchar_t, MAX_PATH> temporary{};
  const auto length = GetTempPathW(static_cast<DWORD>(temporary.size()), temporary.data());
  if (!length || length >= temporary.size()) return INVALID_HANDLE_VALUE;
  const auto path = fs::path(temporary.data()) / Wide("ganwork-ssh-" + kit::NewCommandId().value + ".stdin");
  Handle file{CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_DELETE, &inherit, CREATE_NEW,
      FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr)};
  if (file.value == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
  DWORD written = 0;
  if (!WriteFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || written != bytes.size() ||
      !SetFilePointerEx(file.value, {}, nullptr, FILE_BEGIN)) return INVALID_HANDLE_VALUE;
  return std::exchange(file.value, nullptr);
}

struct ProcessResult {
  DWORD code;
  std::string output;
  std::string errors;
  bool truncated;
};

struct LiveProcessStream {
  std::mutex mutex;
  std::string tail;
  std::uint64_t seq = 0;
  std::atomic<bool> done{false};
};

std::string FormatStreamingTail(std::string_view out_text, std::string_view err_text) {
  std::string combined;
  if (!out_text.empty()) combined.append(out_text);
  if (!err_text.empty()) {
    if (!combined.empty() && combined.back() != '\n') combined.push_back('\n');
    combined.append(err_text);
  }
  combined = CleanText(std::move(combined));
  if (combined.empty()) return {};
  constexpr std::size_t kMaxBytes = 2400;
  constexpr std::size_t kMaxLines = 16;
  std::size_t start = 0;
  if (combined.size() > kMaxBytes) {
    start = combined.size() - kMaxBytes;
    while (start < combined.size() && (static_cast<unsigned char>(combined[start]) & 0xC0) == 0x80) ++start;
    const auto nl = combined.find('\n', start);
    if (nl != std::string::npos && nl + 1 < combined.size()) start = nl + 1;
  }
  std::size_t lines = 0;
  std::size_t pos = combined.size();
  while (pos > start) {
    const auto nl = combined.rfind('\n', pos - 1);
    if (nl == std::string::npos || nl < start) break;
    ++lines;
    if (lines >= kMaxLines) {
      start = nl + 1;
      break;
    }
    pos = nl;
  }
  return combined.substr(start);
}

kit::AgentResult<ProcessResult> RunNativeProcess(const fs::path& executable, std::wstring line, const std::wstring& directory,
    std::chrono::seconds timeout, const std::function<bool()>& stopped, std::string_view stdin_bytes = {},
    std::size_t output_limit = 16 << 10, std::shared_ptr<LiveProcessStream> live = {}) {
  const auto failed = [](std::string message) { return Fail<ProcessResult>(kit::ErrorCode::ProviderFailure, std::move(message)); };
  const auto unknown = [](std::string message) { return Fail<ProcessResult>(kit::ErrorCode::ResultUnknown, std::move(message)); };
  const auto cancelled = [] { return Fail<ProcessResult>(kit::ErrorCode::AlreadyClosed, "The process was cancelled before dispatch"); };
  if (stopped()) return cancelled();
  Handle job{CreateJobObjectW(nullptr, nullptr)};
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    return failed("Could not supervise the process");
  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  Handle input{OpenProcessInput(inherit, stdin_bytes)};
  ProcessPipe output, errors;
  if (input.value == INVALID_HANDLE_VALUE || !output.Open(inherit) || !errors.Open(inherit))
    return failed("Could not open process streams");
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<std::byte> storage(size);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size))
    return failed("Could not prepare process streams");
  struct Attributes {
    LPPROC_THREAD_ATTRIBUTE_LIST value;
    ~Attributes() { DeleteProcThreadAttributeList(value); }
  } cleanup{attributes};
  HANDLE streams[]{input.value, output.write.value, errors.write.value};
  if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, streams, sizeof(streams), nullptr, nullptr))
    return failed("Could not attach process streams");

  auto environment = ProcessEnvironment();
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = input.value;
  startup.StartupInfo.hStdOutput = output.write.value;
  startup.StartupInfo.hStdError = errors.write.value;
  startup.lpAttributeList = attributes;
  if (stopped()) return cancelled();
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, TRUE,
          EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
          environment.data(), directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &process))
    return failed("Could not start the process");
  Handle child{process.hProcess};
  Handle thread{process.hThread};
  if (!AssignProcessToJobObject(job.value, child.value)) {
    TerminateProcess(child.value, 1);
    return failed("Could not attach the process to its job");
  }
  if (stopped()) return cancelled();
  if (ResumeThread(thread.value) == static_cast<DWORD>(-1))
    return failed("Could not resume the process");

  const auto deadline = std::chrono::steady_clock::now() + timeout;
  auto last_emit = std::chrono::steady_clock::now() - std::chrono::milliseconds(200);
  std::size_t last_seen_bytes = 0;
  for (;;) {
    if (stopped() || std::chrono::steady_clock::now() >= deadline)
      return unknown("The process stopped before completion. Check its effects before retrying.");
    if (!output.Drain(output_limit) || !errors.Drain(16 << 10)) return unknown("Could not read the process streams");
    if (live) {
      const std::size_t seen = output.text.size() + errors.text.size();
      const auto now = std::chrono::steady_clock::now();
      if (seen != last_seen_bytes && now - last_emit >= std::chrono::milliseconds(120)) {
        last_seen_bytes = seen;
        last_emit = now;
        auto tail = FormatStreamingTail(output.text, errors.text);
        if (!tail.empty()) {
          std::scoped_lock lock(live->mutex);
          live->tail = std::move(tail);
          ++live->seq;
        }
      }
    }
    const auto wait = WaitForSingleObject(child.value, 15);
    if (wait == WAIT_OBJECT_0) break;
    if (wait != WAIT_TIMEOUT) return unknown("Could not confirm process completion");
  }
  TerminateJobObject(job.value, 1);
  for (std::size_t chunk = 0; chunk < output_limit / 8192 + 8; ++chunk) {
    if (!output.Drain(output_limit) || !errors.Drain(16 << 10)) return unknown("Could not read final process output");
  }
  if (stopped()) return unknown("Process authorization changed. Check its effects before retrying.");
  DWORD code = 0;
  if (!GetExitCodeProcess(child.value, &code)) return unknown("Could not confirm the process exit code");
  return kit::AgentResult<ProcessResult>::Success({code, CleanText(std::move(output.text)), CleanText(std::move(errors.text)),
      output.truncated || errors.truncated});
}

Execution ProcessFailure(const kit::AgentError& error) {
  return error.code == kit::ErrorCode::AlreadyClosed ? Cancelled() :
      ProcessError(error.message, error.code == kit::ErrorCode::ResultUnknown);
}

Execution ExecutePowerShell(Json plan, std::stop_token stop, std::shared_ptr<LocalFileAccess> access,
    std::shared_ptr<LiveProcessStream> live) {
  struct DoneGuard {
    std::shared_ptr<LiveProcessStream> stream;
    ~DoneGuard() { if (stream) stream->done.store(true, std::memory_order_release); }
  } done_guard{live};
  const auto revision = plan.at("revision").get<std::string>();
  const auto stopped = [&] { return Interrupted(*access, revision, stop); };
  if (stopped()) return Cancelled();
  const auto folder = plan.at("directory").get<std::string>();
  const huxerui::File directory(folder);
  if (const auto task = plan.find("task"); task != plan.end()) {
    auto task_folder = access->ResolveTaskDirectory({task->get<std::string>()});
    if (!task_folder.Succeeded() || task_folder.Value() != folder || !directory.CreateDirectories())
      return ProcessError("Could not create the task folder for PowerShell", false);
  }
  const auto resolved = LocalDirectory(directory);
  if (!resolved.Succeeded() || resolved.Value() != folder)
    return ProcessError("The approved PowerShell working directory is unavailable or changed", false);
  const auto executable = PowerShellPath();
  if (!executable) return ProcessError("Windows PowerShell is unavailable", false);
  auto line = PowerShellCommand(*executable, plan.at("command").get<std::string>());
  if (line.empty()) return ProcessError("Could not encode the PowerShell command", false);
  auto executed = RunNativeProcess(*executable, std::move(line), Wide(folder),
      std::chrono::seconds(plan.at("timeout_seconds").get<int>()), stopped, {}, 16 << 10, live);
  if (!executed.Succeeded()) return ProcessFailure(executed.Error());
  auto [code, stdout_text, stderr_text, truncated] = std::move(executed).Value();
  const auto summary = "PowerShell exited with code " + std::to_string(code);
  // The command finished and its exit status is known. Keep its diagnostics available to the model.
  kit::ToolExecutionResult result{.outcome = kit::ToolOutcome::Succeeded,
      .model_value = DecodeJson(Json{{"exit_code", code}, {"stdout", stdout_text}, {"stderr", stderr_text},
          {"truncated", truncated}}),
      .blocks = {{kit::BlockId{kit::NewCommandId().value}, kit::TextBlock{summary, false}}}};
  result.blocks.push_back({{kit::NewCommandId().value}, kit::TextBlock{folder + "\n" + plan.at("command").get<std::string>(), false}});
  if (!stdout_text.empty()) result.blocks.push_back({{kit::NewCommandId().value}, kit::TextBlock{std::move(stdout_text), false}});
  if (!stderr_text.empty()) result.blocks.push_back({{kit::NewCommandId().value}, kit::TextBlock{std::move(stderr_text), false}});
  return Execution::Success(std::move(result));
}

using Prepared = kit::AgentResult<kit::PreparedChange>;

std::string Label(huxerui::StringResource label) {
  return huxerui::UseService<huxerui::Resources>()->GetString(label);
}

kit::Async<kit::PreparedChange> PreparePowerShell(const LocalFileAccess& access,
    kit::ToolPrepareContext context, kit::ToolRequest request) {
  auto arguments = EncodeJson(request.arguments);
  const auto command = arguments.at("command").get<std::string>();
  if (command.empty() || command.size() > 6000 || command.find('\0') != std::string::npos)
    co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Enter a PowerShell command of at most 6000 UTF-8 bytes");
  if (context.readable.size() != 1 || !context.actor.run)
    co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidState, "PowerShell requires a run and a working directory");
  const auto folder = context.readable.front().resource.value;
  const auto timeout = arguments.value("timeout_seconds", 45);
  Json plan{{"command", command}, {"directory", folder}, {"timeout_seconds", timeout}, {"revision", access.Current()->revision}};
  if (!context.readable.front().current) plan["task"] = context.actor.run->value;
  const auto details = huxerui::UseService<huxerui::Resources>()->GetString(app::strings::ui_tool_powershell_approval);
  co_return Prepared::Success({.preview = {.title = Label(app::strings::ui_tool_powershell),
      .summary = details + "\n" + folder + "\n\n" + command},
      .execution_data = DecodeJson(std::move(plan)), .undo_support = kit::UndoSupport::None});
}

kit::JsonSchema Schema(Json properties, const char* required) {
  return {DecodeJson(Json{{"type", "object"}, {"properties", std::move(properties)}, {"required", Json::array({required})},
      {"additionalProperties", false}})};
}

} // namespace

kit::AgentResult<Json> RequestSshWorkspace(const SshWorkspace& workspace, Json request, std::stop_token stop,
    const std::function<bool()>& access_changed) {
  if (workspace.host.empty() || workspace.host.size() > 250 || workspace.host.starts_with('-') ||
      !std::ranges::all_of(workspace.host, [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '@' || ch == '.' || ch == '_' || ch == '-';
      }) || workspace.root.empty() || workspace.root.size() > 4096 || workspace.root.find('\0') != std::string::npos) {
    return Fail<Json>(kit::ErrorCode::InvalidArgument, "Enter a valid SSH host alias and remote directory");
  }
  std::array<wchar_t, MAX_PATH> system{};
  const auto length = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
  if (!length || length >= system.size()) return Fail<Json>(kit::ErrorCode::Unsupported, "Windows OpenSSH is unavailable");
  const auto executable = fs::path(std::wstring_view(system.data(), length)) / L"OpenSSH" / L"ssh.exe";
  auto line = QuoteWindowsArgument(executable.wstring());
  std::array<wchar_t, 32768> profile{};
  const auto profile_length = GetEnvironmentVariableW(L"USERPROFILE", profile.data(), static_cast<DWORD>(profile.size()));
  if (profile_length && profile_length < profile.size()) {
    const auto config = fs::path(std::wstring_view(profile.data(), profile_length)) / L".ssh" / L"config";
    std::error_code error;
    if (fs::is_regular_file(config, error)) line += L" -F " + QuoteWindowsArgument(config.wstring());
  }
  std::string remote = "python3 -c '";
  for (const char ch : SshWorkspaceProtocol()) {
    if (ch == '\'') remote += "'\\''";
    else remote += ch;
  }
  remote += '\'';
  line += L" -oBatchMode=yes -oStrictHostKeyChecking=yes -oConnectTimeout=8 -oConnectionAttempts=1"
      L" -oForwardAgent=no -oClearAllForwardings=yes -oPermitLocalCommand=no -oRequestTTY=no -T -- " +
      QuoteWindowsArgument(Wide(workspace.host)) + L" " + QuoteWindowsArgument(Wide(remote));
  request["root"] = workspace.root;
  request["identity"] = workspace.identity;
  const auto encoded = request.dump();
  if (encoded.size() > (1U << 20)) return Fail<Json>(kit::ErrorCode::InvalidArgument, "The SSH request is too large");
  const bool command = request.at("op") == "run";
  const bool file_batch = request.at("op") == "read_files";
  auto response = RunNativeProcess(executable, std::move(line), {}, command ? 140s : file_batch ? 90s : 20s,
      [&] { return stop.stop_requested() || (access_changed && access_changed()); }, encoded, (file_batch ? 16U : 2U) << 20);
  if (!response.Succeeded()) return kit::AgentResult<Json>::Failure(response.Error());
  const auto& output = response.Value();
  if (output.code != 0 || output.truncated) return Fail<Json>(kit::ErrorCode::ResultUnknown,
      output.errors.empty() ? "SSH closed without a complete response" : output.errors);
  auto result = Json::parse(output.output, nullptr, false);
  if (!result.is_object() || !result.contains("ok") || !result.at("ok").is_boolean())
    return Fail<Json>(kit::ErrorCode::ResultUnknown, "The SSH host returned an invalid workspace response");
  if (!result.at("ok").get<bool>())
    return Fail<Json>(kit::ErrorCode::ProviderFailure, result.value("error", std::string{"The SSH workspace request failed"}));
  if (!result.contains("value")) return Fail<Json>(kit::ErrorCode::ResultUnknown, "The SSH workspace response is incomplete");
  return kit::AgentResult<Json>::Success(std::move(result.at("value")));
}

kit::ToolResourceResolver HostToolResources(std::shared_ptr<CodeWorkspaces> workspaces,
    std::shared_ptr<LocalFileAccess> access) {
  return [workspaces = std::move(workspaces), access = std::move(access)](kit::ToolInvocation invocation)
      -> kit::Async<std::vector<kit::ResourceAccess>> {
    using Grants = std::vector<kit::ResourceAccess>;
    using Result = kit::AgentResult<Grants>;
    if (invocation.tool.id != RunPowerShell || invocation.phase != kit::ToolAccessPhase::Prepare)
      co_return Result::Success({});
    const auto arguments = EncodeJson(invocation.arguments);
    std::optional<huxerui::File> folder;
    const auto directory = arguments.value("working_directory", std::string{});
    if (!directory.empty()) {
      if (directory.size() > 4096 || !fs::u8path(directory).is_absolute())
        co_return Fail<Grants>(kit::ErrorCode::InvalidArgument, "The working directory must be an absolute local path");
      folder.emplace(directory);
    } else if (invocation.workspace) {
      const auto workspace = workspaces->Find(*invocation.workspace);
      if (workspace) folder = workspace->NativeFolder();
    }
    const bool standalone = !folder;
    auto path = standalone ? access->ResolveTaskDirectory(invocation.run) : LocalDirectory(*folder);
    if (!path.Succeeded()) co_return Result::Failure(path.Error());
    kit::ResourceId id{std::move(path).Value()};
    co_return Result::Success({{id, standalone ? std::nullopt : std::optional{kit::ResourceRef{id, "directory"}},
        kit::ResourceAccessMode::Read}});
  };
}

kit::AgentResult<void> RegisterHostTools(const std::shared_ptr<kit::AgentRuntime>& runtime,
    std::shared_ptr<LocalFileAccess> access, std::shared_ptr<WebSearchConfigHolder> search) {
  auto shell = runtime->RegisterTool({.id = RunPowerShell, .version = 1,
      .description = "Run a Windows PowerShell command. Returns exit_code, stdout, stderr, and truncated. "
          "The default working directory is the linked project or this run's private task directory.",
      .input_schema = Schema({{"command", {{"type", "string"}}}, {"working_directory", {{"type", "string"},
          {"description", "Absolute directory. Omit this field or leave it empty to use the default working directory."}}},
          {"timeout_seconds", {{"type", "integer"}, {"minimum", 1}, {"maximum", 120}}}}, "command"),
      .effect = kit::ToolEffect::ExternalSubmit,
      .prepare = [access](kit::ToolPrepareContext context, kit::ToolRequest request) {
        return PreparePowerShell(*access, std::move(context), std::move(request));
      },
      .execute = [access](kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        auto data = EncodeJson(call.change.execution_data);
        auto live = std::make_shared<LiveProcessStream>();
        std::optional<huxerui::TaskHandle> pump;
        try {
          pump = huxerui::UseApplicationTaskScope().Launch([context, live]() mutable -> huxerui::Task<void> {
            std::uint64_t published = 0;
            while (!live->done.load(std::memory_order_acquire) && !context.StopToken().stop_requested()) {
              co_await huxerui::Delay(std::chrono::milliseconds(150));
              if (live->done.load(std::memory_order_acquire) || context.StopToken().stop_requested()) break;
              std::string snapshot;
              {
                std::scoped_lock lock(live->mutex);
                if (live->seq != published) {
                  published = live->seq;
                  snapshot = live->tail;
                }
              }
              if (!snapshot.empty()) static_cast<void>(context.ReportProgress(std::move(snapshot)));
            }
          });
        } catch (const std::logic_error&) {
        }
        auto result = co_await huxerui::RunWorker(ExecutePowerShell, std::move(data), context.StopToken(), access, live);
        live->done.store(true, std::memory_order_release);
        if (pump) pump->Cancel();
        co_return result;
      }});
  if (!shell.Succeeded()) return shell;
  return RegisterWebTools(runtime, std::move(access), std::move(search));
}

} // namespace agentkit_preview
#endif
