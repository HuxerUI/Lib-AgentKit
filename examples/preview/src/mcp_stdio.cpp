#include "mcp_stdio.h"

#ifdef _WIN32

#include "mcp_connections.h"
#include "windows_process.h"

#include <huxerui/huxerui.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <deque>
#include <filesystem>

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t message_limit = 2 << 20;

template<class T>
kit::AgentResult<T> Failure(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

struct Handle {
  HANDLE value = nullptr;

  ~Handle() {
    if (Valid()) CloseHandle(value);
  }

  bool Valid() const { return value && value != INVALID_HANDLE_VALUE; }
};

std::vector<wchar_t> ServerEnvironment() {
  std::vector<wchar_t> block;
  // Pass the Windows defaults needed by local runtimes without forwarding application credentials.
  for (const auto* name : {L"APPDATA", L"COMSPEC", L"HOMEDRIVE", L"HOMEPATH", L"LOCALAPPDATA", L"PATH", L"PATHEXT",
           L"PROGRAMDATA", L"PROGRAMFILES", L"PROGRAMFILES(X86)", L"SYSTEMDRIVE", L"SYSTEMROOT", L"TEMP", L"TMP",
           L"USERDOMAIN", L"USERNAME", L"USERPROFILE", L"WINDIR"}) {
    const auto size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) continue;
    std::wstring value(size, L'\0');
    const auto length = GetEnvironmentVariableW(name, value.data(), size);
    if (!length || length >= size) continue;
    block.insert(block.end(), name, name + std::wcslen(name));
    block.push_back(L'=');
    block.insert(block.end(), value.begin(), value.begin() + length);
    block.push_back(L'\0');
  }
  if (block.empty()) block.push_back(L'\0');
  block.push_back(L'\0');
  return block;
}

} // namespace

struct McpStdio::Process {
  Handle child;
  Handle input;
  Handle output;
  Handle job;
  bool writing = false;
  std::string error;
  std::string buffer;
  std::map<std::string, std::optional<Json>, std::less<>> requests;
  std::deque<Json> replies;
  std::string subscription;
  std::optional<Json> changed;

  std::string ExitReason() const {
    DWORD code = 0;
    if (GetExitCodeProcess(child.value, &code) && code != STILL_ACTIVE)
      return "MCP stdio process exited (code " + std::to_string(code) + ")";
    return "MCP stdio process closed its output";
  }

  void Fail(std::string reason) {
    if (!error.empty()) return;
    error = std::move(reason);
    TerminateJobObject(job.value, 1);
  }

  void Receive(Json message) {
    if (!message.is_object() || message.value("jsonrpc", Json{}) != "2.0") {
      Fail("Invalid MCP stdio response");
      return;
    }
    const auto id = message.value("id", Json{});
    const auto method = message.value("method", Json{});
    if (method.is_string() && !id.is_null()) {
      if (replies.size() == 16) {
        Fail("Too many pending MCP server requests");
        return;
      }
      Json reply{{"jsonrpc", "2.0"}, {"id", id}};
      if (method == "ping") reply["result"] = Json::object();
      else reply["error"] = {{"code", -32601}, {"message", "Method not supported by this client"}};
      replies.push_back(std::move(reply));
    } else if (method == "notifications/tools/list_changed") {
      if (!subscription.empty()) {
        const auto params = message.value("params", Json::object());
        const auto meta = params.value("_meta", Json::object());
        if (meta.value("io.modelcontextprotocol/subscriptionId", Json{}) != subscription) return;
      }
      changed = std::move(message);
    } else if (id.is_string() && !method.is_string()) {
      auto found = requests.find(id.get_ref<const std::string&>());
      if (found != requests.end() && !found->second) found->second = std::move(message);
    }
  }

  void Read() {
    if (!error.empty()) return;
    DWORD available = 0;
    if (!PeekNamedPipe(output.value, nullptr, 0, nullptr, &available, nullptr)) {
      Fail(ExitReason());
      return;
    }
    if (!available) {
      if (WaitForSingleObject(child.value, 0) == WAIT_OBJECT_0) Fail(ExitReason());
      return;
    }
    std::array<char, 64 * 1024> chunk;
    DWORD read = 0;
    if (!ReadFile(output.value, chunk.data(), std::min(available, static_cast<DWORD>(chunk.size())), &read, nullptr)) {
      Fail("Could not read MCP stdio output");
      return;
    }
    buffer.append(chunk.data(), read);
    std::size_t start = 0;
    for (auto end = buffer.find('\n'); end != std::string::npos; end = buffer.find('\n', start)) {
      if (end - start > message_limit) break;
      try {
        Receive(Json::parse(buffer.data() + start, buffer.data() + end));
      } catch (const Json::exception&) {
        Fail("Invalid JSON-RPC message on MCP stdout");
      }
      if (!error.empty()) return;
      start = end + 1;
    }
    buffer.erase(0, start);
    if (buffer.size() > message_limit) Fail("MCP stdio response is too large");
  }

  kit::Async<void> Send(Json message, Clock::time_point deadline, std::stop_token stop) {
    using Result = kit::AgentResult<void>;
    while (writing && error.empty() && Clock::now() < deadline && !stop.stop_requested()) co_await Delay(10ms);
    if (!error.empty()) co_return Failure<void>(kit::ErrorCode::ProviderFailure, error);
    if (stop.stop_requested()) co_return Failure<void>(kit::ErrorCode::AlreadyClosed, "MCP request cancelled");
    if (Clock::now() >= deadline) co_return Failure<void>(kit::ErrorCode::DeadlineExceeded, "MCP stdin is busy");

    auto payload = message.dump() + '\n';
    if (payload.size() > message_limit)
      co_return Failure<void>(kit::ErrorCode::BudgetExceeded, "MCP stdio request is too large");
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!event.Valid()) co_return Failure<void>(kit::ErrorCode::ProviderFailure, "Could not initialize MCP stdin");
    struct Write {
      HANDLE input;
      bool& writing;
      OVERLAPPED operation{};
      bool pending = false;

      ~Write() {
        if (pending) {
          CancelIoEx(input, &operation);
          DWORD ignored = 0;
          GetOverlappedResult(input, &operation, &ignored, TRUE);
        }
        writing = false;
      }
    } write{input.value, writing, OVERLAPPED{.hEvent = event.value}};
    writing = true;
    DWORD transferred = 0;
    if (!WriteFile(input.value, payload.data(), static_cast<DWORD>(payload.size()), &transferred, &write.operation)) {
      write.pending = GetLastError() == ERROR_IO_PENDING;
      while (write.pending) {
        if (GetOverlappedResult(input.value, &write.operation, &transferred, FALSE)) {
          write.pending = false;
          break;
        }
        if (GetLastError() != ERROR_IO_INCOMPLETE) {
          write.pending = false;
          break;
        }
        if (!error.empty() || stop.stop_requested() || Clock::now() >= deadline) break;
        Read();
        co_await Delay(10ms);
      }
    }
    if (write.pending || transferred != payload.size()) {
      Fail("MCP stdio write did not complete");
      co_return Failure<void>(kit::ErrorCode::ProviderFailure, error);
    }
    co_return Result::Success();
  }
};

McpStdio::McpStdio(std::unique_ptr<Process> process) : process_(std::move(process)) {}

McpStdio::~McpStdio() = default;

kit::AgentResult<std::shared_ptr<McpStdio>> McpStdio::Start(const McpProgram& program) {
  using Result = kit::AgentResult<std::shared_ptr<McpStdio>>;
  const auto failure = [](std::string message) {
    return Failure<std::shared_ptr<McpStdio>>(kit::ErrorCode::ProviderFailure, std::move(message));
  };
  auto state = std::make_unique<Process>();
  auto pipe_id = kit::NewCommandId().value;
  const auto pipe = LR"(\\.\pipe\ganwork-mcp-)" + std::wstring(pipe_id.begin(), pipe_id.end());
  state->input.value = CreateNamedPipeW(pipe.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 0, 0, nullptr);
  if (!state->input.Valid()) return failure("Could not create MCP stdin");

  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  Handle child_input{CreateFileW(pipe.c_str(), GENERIC_READ, 0, &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
  Handle child_output;
  Handle child_error{CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
  if (!child_input.Valid() ||
      !CreatePipe(&state->output.value, &child_output.value, &inherit, 0) ||
      !SetHandleInformation(state->output.value, HANDLE_FLAG_INHERIT, 0) || !child_error.Valid()) {
    return failure("Could not open MCP standard streams");
  }

  state->job.value = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!state->job.Valid() || !SetInformationJobObject(state->job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    return failure("Could not create the MCP process job");

  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  auto storage = std::make_unique<std::byte[]>(bytes);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) return failure("Could not prepare MCP process handles");
  const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
      cleanup(attributes, DeleteProcThreadAttributeList);
  std::array handles{child_input.value, child_output.value, child_error.value};
  if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        handles.data(), sizeof(handles), nullptr, nullptr)) {
    return failure("Could not assign MCP standard streams");
  }

  const auto exe = std::filesystem::u8path(program.executable).wstring();
  const auto directory = std::filesystem::u8path(program.directory).wstring();
  auto command = QuoteWindowsArgument(exe);
  for (const auto& argument : program.arguments) command += L" " + QuoteWindowsArgument(std::filesystem::u8path(argument).wstring());
  auto environment = ServerEnvironment();
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = child_input.value;
  startup.StartupInfo.hStdOutput = child_output.value;
  startup.StartupInfo.hStdError = child_error.value;
  startup.lpAttributeList = attributes;
  PROCESS_INFORMATION created{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
        environment.data(), directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &created)) {
    return failure("Could not start the MCP program (Windows error " + std::to_string(GetLastError()) + ")");
  }
  state->child.value = created.hProcess;
  Handle thread{created.hThread};
  if (!AssignProcessToJobObject(state->job.value, state->child.value) ||
      ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
    TerminateProcess(state->child.value, 1);
    return failure("Could not activate the MCP program");
  }
  return Result::Success(std::shared_ptr<McpStdio>(new McpStdio(std::move(state))));
}

kit::Async<Json> McpStdio::Exchange(Json message, std::stop_token stop) {
  using Result = kit::AgentResult<Json>;
  const auto method = message.at("method").get<std::string>();
  const auto id = message.value("id", std::string{});
  const auto deadline = Clock::now() + (method == "tools/call" ? 60s : 8s);
  if (!id.empty()) process_->requests.emplace(id, std::nullopt);
  struct Request {
    Process& process;
    const std::string& id;
    ~Request() { process.requests.erase(id); }
  } request{*process_, id};
  auto sent = co_await process_->Send(std::move(message), deadline, stop);
  if (!sent.Succeeded()) co_return Result::Failure(sent.Error());
  if (id.empty()) co_return Result::Success(nullptr);

  for (;;) {
    co_await Poll();
    auto& response = process_->requests.at(id);
    if (response) co_return Result::Success(std::move(*response));
    if (!process_->error.empty()) co_return Failure<Json>(kit::ErrorCode::ProviderFailure, process_->error);
    if (stop.stop_requested() || Clock::now() >= deadline) break;
    co_await Delay(20ms);
  }
  const bool stopped = stop.stop_requested();
  Json cancel{{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", {{"requestId", id}}}};
  static_cast<void>(co_await process_->Send(std::move(cancel), Clock::now() + 250ms, {}));
  co_return stopped ? Failure<Json>(kit::ErrorCode::AlreadyClosed, "MCP request cancelled") :
      Failure<Json>(kit::ErrorCode::DeadlineExceeded, "MCP response timed out");
}

kit::Async<void> McpStdio::Subscribe(Json metadata, std::stop_token stop) {
  process_->subscription = kit::NewCommandId().value;
  Json request{{"jsonrpc", "2.0"}, {"id", process_->subscription}, {"method", "subscriptions/listen"},
      {"params", {{"_meta", std::move(metadata)}, {"notifications", {{"toolsListChanged", true}}}}}};
  co_return co_await process_->Send(std::move(request), Clock::now() + 8s, stop);
}

Task<void> McpStdio::Poll() {
  process_->Read();
  while (process_->error.empty() && !process_->replies.empty()) {
    auto reply = std::move(process_->replies.front());
    process_->replies.pop_front();
    auto sent = co_await process_->Send(std::move(reply), Clock::now() + 250ms, {});
    if (!sent.Succeeded()) process_->Fail("Could not reply to the MCP server");
  }
}

std::optional<Json> McpStdio::TakeListChange() {
  return std::exchange(process_->changed, std::nullopt);
}

const std::string& McpStdio::Error() const {
  return process_->error;
}

void McpStdio::Stop() {
  process_->Fail("MCP stdio connection closed");
}

} // namespace agentkit_preview

#endif
