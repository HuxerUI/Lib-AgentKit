#include "ssh_workspace.h"

#ifdef _WIN32

#include "code_tools.h"
#include "local_files.h"
#include "workspace_evidence.h"

#include <app_resources.h>
#include <huxerui/huxerui.h>
#include <huxerui/task.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
using Json = nlohmann::json;
using huxerui::File;
using Execution = kit::AgentResult<kit::ToolExecutionResult>;
using Prepared = kit::AgentResult<kit::PreparedChange>;
constexpr std::string_view resource_prefix = "ganwork-ssh/";

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::string Label(huxerui::StringResource label) {
  const auto resources = huxerui::UseService<huxerui::Resources>();
  return resources->GetString(label);
}

kit::ResourceId Resource(const kit::WorkspaceId& workspace, std::string_view path) {
  return {std::string(resource_prefix) + workspace.value + "/" + std::string(path)};
}

kit::WorkspaceId Workspace(const kit::ResourceId& resource) {
  if (!resource.value.starts_with(resource_prefix)) return {};
  const auto name = std::string_view(resource.value).substr(resource_prefix.size());
  return {std::string(name.substr(0, name.find('/')))};
}

std::optional<kit::ResourceRef> Version(const kit::ResourceId& resource, const std::string& version) {
  return version == "missing" ? std::nullopt : std::optional{kit::ResourceRef{resource, version}};
}

struct Tool {
  kit::ToolId id;
  std::string_view operation;
  huxerui::StringResource label;
  std::string_view description;
  std::string_view schema;
  kit::ToolEffect effect = kit::ToolEffect::Read;
};

const Tool tools[]{
    {EditSshFile, "edit", app::strings::ui_ssh_edit_file,
        "Create a UTF-8 file or replace exactly one occurrence of old_text in an existing remote file. "
        "Use a relative path. Omit old_text only to create a file. The parent directory must already exist.",
        R"({"properties":{"path":{"type":"string"},"text":{"type":"string"},"old_text":{"type":"string"}},"required":["path","text"]})",
        kit::ToolEffect::WriteResource},
    {RunSshCommand, "run", app::strings::ui_ssh_run_command,
        "Run a command or tests in the linked remote workspace using its POSIX shell. Returns exit code, output and timeout status. "
        "Omit working_directory to run at the workspace root.",
        R"({"properties":{"command":{"type":"string"},"working_directory":{"type":"string"},"timeout_seconds":{"type":"integer","minimum":1,"maximum":120}},"required":["command"]})",
        kit::ToolEffect::ExternalSubmit}};

struct Binding {
  kit::WorkspaceId workspace;
  SshWorkspace remote;
  kit::ResourceId resource;
  std::string baseline;
  std::optional<kit::ArtifactRef> preview;
};

Json EncodeBinding(const Binding& binding) {
  Json data{{"workspace", binding.workspace.value}, {"host", binding.remote.host}, {"root", binding.remote.root},
      {"identity", binding.remote.identity}, {"resource", binding.resource.value}, {"baseline", binding.baseline}};
  if (binding.preview) data["preview"] = {{"id", binding.preview->id.value}, {"version", binding.preview->version}};
  return data;
}

Binding DecodeBinding(const Json& data) {
  Binding binding{{data.at("workspace").get<std::string>()},
      {data.at("host").get<std::string>(), data.at("root").get<std::string>(), data.at("identity").get<std::string>()},
      {data.at("resource").get<std::string>()}, data.at("baseline").get<std::string>()};
  if (auto ref = data.find("preview"); ref != data.end())
    binding.preview = kit::ArtifactRef{{ref->at("id").get<std::string>()}, ref->at("version").get<kit::Revision>()};
  return binding;
}

File ReceiptBinding(const File& evidence, const kit::ToolCallId& call) {
  return evidence.Child("ssh-receipts").Child(call.value + ".json");
}

kit::ToolExecutionResult Unconfirmed(std::string message) {
  return {.outcome = kit::ToolOutcome::ResultUnknown,
      .reason = kit::AgentError{.code = kit::ErrorCode::ResultUnknown, .message = std::move(message)}};
}

kit::ToolExecutionResult InterpretReceipt(const Binding& binding, const Json& receipt) {
  const auto status = receipt.value("status", std::string{});
  if (status != "succeeded" && status != "failed")
    return Unconfirmed("The remote workspace has no settled receipt for this call. Check it again after reconnecting.");
  kit::ToolExecutionResult result{.outcome = status == "succeeded" ? kit::ToolOutcome::Succeeded : kit::ToolOutcome::Failed};
  if (status == "failed") result.reason = kit::AgentError{.code = kit::ErrorCode::ProviderFailure,
      .message = receipt.value("error", std::string{"The SSH operation failed"})};
  const auto ssh_target = binding.remote.host + ":" + binding.remote.root;
  if (status == "failed" && !binding.baseline.empty()) {
    auto before = Version(binding.resource, binding.baseline);
    result.effects.push_back({binding.resource, kit::ResourceEffectState::Unchanged, before, before});
  }
  if (status == "failed") return result;
  auto value = receipt.at("value");
  if (!binding.baseline.empty()) {
    if (value.at("before") != binding.baseline)
      return Unconfirmed("The remote receipt did not match the approved file version");
    result.effects.push_back({binding.resource, kit::ResourceEffectState::Applied,
        Version(binding.resource, binding.baseline), Version(binding.resource, value.at("after").get<std::string>())});
    if (binding.preview) result.existing_artifacts.push_back(*binding.preview);
    result.blocks.push_back({{}, kit::TextBlock{ssh_target + "\n" + value.at("path").get<std::string>(), false}});
    value.erase("diff");
  } else {
    auto detail = ssh_target;
    if (value.value("timed_out", false)) detail += "\nRemote command reached its time limit";
    else detail += "\nExit code " + value.at("exit_code").dump();
    result.blocks.push_back({{}, kit::TextBlock{std::move(detail), false}});
    for (const auto channel : {"stdout", "stderr"}) {
      if (auto output = value.value(channel, std::string{}); !output.empty())
        result.blocks.push_back({{}, kit::TextBlock{std::move(output), false}});
    }
  }
  result.model_value = DecodeJson(value);
  return result;
}

kit::Async<kit::PreparedChange> Prepare(const Tool& tool, const CodeWorkspaces& workspaces, const File& evidence,
    kit::ToolPrepareContext context, kit::ToolRequest request) {
  if (context.readable.size() != 1) co_return Fail<kit::PreparedChange>(kit::ErrorCode::PermissionDenied, "SSH workspace access required");
  const auto& grant = context.readable.front();
  const auto id = Workspace(grant.resource);
  const auto workspace = workspaces.Find(id);
  if (!workspace || !workspace->ssh)
    co_return Fail<kit::PreparedChange>(kit::ErrorCode::PermissionDenied, "SSH workspace access required");
  const auto& remote = *workspace->ssh;
  auto args = EncodeJson(request.arguments);
  Binding binding{id, remote, grant.resource};
  kit::PreparedChange plan{.preview = {.title = Label(tool.label), .summary = remote.host + ":" + remote.root}};
  if (tool.id == RunSshCommand) {
    plan.preview.summary += "\n" + args.value("working_directory", std::string{"."}) + "\n\n" + args.at("command").get<std::string>();
  }
  if (tool.id == EditSshFile) {
    Json preview_request{{"op", "preview"}, {"args", args}};
    auto preview = co_await ReadSshWorkspace(remote, std::move(preview_request), context.stop);
    if (!preview.Succeeded()) co_return Prepared::Failure(preview.Error());
    const auto& value = preview.Value();
    binding.baseline = value.at("before").get<std::string>();
    const auto path = value.at("path").get<std::string>();
    plan.preview.summary += "\n" + path;
    plan.targets.push_back({grant.resource, Version(grant.resource, binding.baseline)});
    Json document{{"kind", CodePatchPreview}, {"summary", path}, {"path", path}, {"diff", value.at("diff")}};
    const kit::ToolCallId preview_id{kit::NewCommandId().value};
    auto draft = co_await StageWorkspaceEvidence(evidence, preview_id, std::string(CodePatchPreview), path, DecodeJson(document));
    if (!draft.Succeeded()) co_return Prepared::Failure(draft.Error());
    auto artifact = std::move(draft).Value();
    artifact.parts.push_back({kit::PartId{path}, path});
    plan.preview_artifacts.push_back(std::move(artifact));
  }
  auto data = EncodeBinding(binding);
  data["args"] = std::move(args);
  plan.execution_data = DecodeJson(data);
  co_return Prepared::Success(std::move(plan));
}

Execution Dispatch(const Binding& binding, const Json& request, const std::shared_ptr<LocalFileAccess>& access,
    const std::string& revision, std::stop_token stop) {
  auto result = RequestSshWorkspace(binding.remote, request, stop, [&] { return access->Current()->revision != revision; });
  const bool mutation = request.contains("call");
  if (!result.Succeeded()) {
    const auto& error = result.Error();
    if (mutation && error.code == kit::ErrorCode::ResultUnknown) return Execution::Success(Unconfirmed(error.message));
    if (error.code == kit::ErrorCode::AlreadyClosed) return Execution::Success({.outcome = kit::ToolOutcome::Cancelled});
    return Execution::Success({.outcome = kit::ToolOutcome::Failed, .reason = error});
  }
  if (mutation) return Execution::Success(InterpretReceipt(binding, result.Value()));
  return Execution::Success({.outcome = kit::ToolOutcome::Succeeded, .model_value = DecodeJson(result.Value())});
}

kit::Async<kit::ToolExecutionResult> Execute(const Tool& tool, const CodeWorkspaces& workspaces, const File& evidence,
    const std::shared_ptr<LocalFileAccess>& access, kit::ToolContext context, kit::PreparedToolCall call) {
  const auto data = EncodeJson(call.change.execution_data);
  auto binding = DecodeBinding(data);
  const auto workspace = workspaces.Find(binding.workspace);
  const auto grants = context.Resources();
  if (!workspace || workspace->ssh != binding.remote || grants.size() != 1 || grants.front().resource != binding.resource)
    co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::PermissionDenied, "The approved SSH workspace changed");
  const auto revision = access->Current()->revision;
  Json request{{"op", tool.operation}, {"args", data.at("args")}};
  if (tool.effect != kit::ToolEffect::Read) {
    if (!call.change.preview.artifacts.empty()) binding.preview = call.change.preview.artifacts.front();
    const auto route = ReceiptBinding(evidence, call.call);
    const auto encoded = EncodeBinding(binding).dump();
    if (!co_await route.Parent()->CreateDirectoriesAsync() || !co_await route.WriteStringAsync(encoded))
      co_return Execution::Success({.outcome = kit::ToolOutcome::Failed,
          .reason = kit::AgentError{.code = kit::ErrorCode::PersistenceFailure, .message = "Could not record the SSH tool destination"}});
    request["call"] = call.call.value;
    request["baseline"] = binding.baseline;
  }
  co_return co_await huxerui::RunWorker(Dispatch, std::move(binding), std::move(request), access, revision, context.StopToken());
}

} // namespace

bool IsSshWorkspaceMutation(const kit::ToolId& id) {
  return id == EditSshFile || id == RunSshCommand;
}

std::optional<huxerui::StringResource> SshWorkspaceToolLabel(const kit::ToolId& id) {
  const auto found = std::ranges::find(tools, id, &Tool::id);
  return found == std::end(tools) ? std::nullopt : std::optional{found->label};
}

std::vector<std::string> SshHostAliases() {
  const auto* profile = _wgetenv(L"USERPROFILE");
  if (!profile) return {};
  const auto file = std::filesystem::path(profile) / ".ssh" / "config";
  std::error_code error;
  const auto size = std::filesystem::file_size(file, error);
  if (error || size > (256U << 10)) return {};
  std::ifstream input(file);
  std::set<std::string> hosts;
  for (std::string line; std::getline(input, line) && hosts.size() < 100;) {
    if (const auto comment = line.find('#'); comment != std::string::npos) line.resize(comment);
    std::replace(line.begin(), line.end(), '=', ' ');
    std::istringstream tokens(std::move(line));
    std::string key;
    tokens >> key;
    std::ranges::transform(key, key.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (key != "host") continue;
    for (std::string name; hosts.size() < 100 && tokens >> name;) {
      if (name.find_first_of("*?!") == std::string::npos) hosts.insert(std::move(name));
    }
  }
  return {hosts.begin(), hosts.end()};
}

kit::Async<Json> ReadSshWorkspace(SshWorkspace workspace, Json request, std::stop_token stop) {
  co_return co_await huxerui::RunWorker([](SshWorkspace remote, Json input, std::stop_token token) {
    return RequestSshWorkspace(remote, std::move(input), token);
  }, std::move(workspace), std::move(request), stop);
}

kit::Async<SshDirectory> BrowseSshDirectory(std::string host, std::string root) {
  using Result = kit::AgentResult<SshDirectory>;
  Json request{{"op", "connect"}};
  auto reply = co_await ReadSshWorkspace(SshWorkspace{host, std::move(root), {}}, std::move(request), {});
  if (!reply.Succeeded()) co_return Result::Failure(reply.Error());
  const auto& value = reply.Value();
  co_return Result::Success({{std::move(host), value.at("root").get<std::string>(), value.at("identity").get<std::string>()},
      value.at("directories").get<std::vector<std::string>>()});
}

bool IsSshWorkspaceResource(const kit::ResourceId& resource) {
  return resource.value.starts_with(resource_prefix);
}

kit::Async<std::vector<kit::ResourceAccess>> ResolveSshWorkspaceRead(const CodeWorkspace& workspace, kit::ToolInvocation invocation) {
  using Grants = std::vector<kit::ResourceAccess>;
  using Result = kit::AgentResult<Grants>;
  const auto args = EncodeJson(invocation.arguments);
  if (invocation.tool.id != ReadWorkspaceFiles)
    co_return Result::Success({{Resource(workspace.id, args.at("directory").get<std::string>()), {}, kit::ResourceAccessMode::Read}});
  const auto paths = args.at("paths").get<std::vector<std::string>>();
  if (paths.empty() || paths.size() > 20)
    co_return Fail<Grants>(kit::ErrorCode::InvalidArgument, "Choose 1 to 20 files");
  Grants grants;
  if (invocation.phase == kit::ToolAccessPhase::Prepare) {
    Json input{{"op", "read_versions"}, {"args", {{"paths", paths}}}};
    auto versions = co_await ReadSshWorkspace(*workspace.ssh, std::move(input), {});
    if (!versions.Succeeded()) co_return Result::Failure(versions.Error());
    if (!versions.Value().is_array() || versions.Value().size() != paths.size())
      co_return Fail<Grants>(kit::ErrorCode::ProviderFailure, "The SSH file version response was incomplete");
    for (std::size_t i = 0; i < paths.size(); ++i) {
      const auto resource = Resource(workspace.id, paths[i]);
      grants.push_back({resource, kit::ResourceRef{resource, versions.Value().at(i).get<std::string>()}, kit::ResourceAccessMode::Read});
    }
  } else {
    // The remote read compares its actual versions with these prepared baselines.
    for (const auto& path : paths) {
      const auto resource = Resource(workspace.id, path);
      const auto found = std::ranges::find(invocation.prepared_targets, resource, &kit::TargetBaseline::target);
      if (found == invocation.prepared_targets.end() || !found->expected)
        co_return Fail<Grants>(kit::ErrorCode::Conflict, "The prepared SSH file versions are unavailable");
      grants.push_back({resource, found->expected, kit::ResourceAccessMode::Read});
    }
  }
  co_return Result::Success(std::move(grants));
}

kit::Async<kit::ToolExecutionResult> ExecuteSshWorkspaceRead(const CodeWorkspaces& workspaces,
    std::vector<kit::ResourceAccess> grants, const kit::ToolId& tool, const kit::JsonValue& arguments, std::stop_token stop) {
  const auto id = grants.empty() ? kit::WorkspaceId{} : Workspace(grants.front().resource);
  const auto workspace = workspaces.Find(id);
  if (!workspace || !workspace->ssh)
    co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::PermissionDenied, "The authorized SSH workspace is unavailable");
  const bool read = tool == ReadWorkspaceFiles;
  auto args = EncodeJson(arguments);
  if (read) {
    if (grants.size() != args.size())
      co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::PermissionDenied, "The SSH file scope is incomplete");
    auto versions = Json::array();
    for (std::size_t i = 0; i < grants.size(); ++i) {
      const auto resource = Resource(id, args.at(i).get<std::string>());
      if (grants[i].resource != resource || !grants[i].current || grants[i].current->id != resource)
        co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::PermissionDenied, "The SSH file scope changed");
      versions.push_back(grants[i].current->version);
    }
    args = Json{{"paths", std::move(args)}, {"versions", std::move(versions)}};
  } else if (grants.size() != 1 || grants.front().resource != Resource(id, args.at("directory").get<std::string>())) {
    co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::PermissionDenied, "The SSH directory scope changed");
  }
  Json input{{"op", read ? "read_files" : tool == SearchWorkspaceFiles ? "search" : "list"}, {"args", std::move(args)}};
  auto result = co_await ReadSshWorkspace(*workspace->ssh, std::move(input), stop);
  if (stop.stop_requested() || (!result.Succeeded() && result.Error().code == kit::ErrorCode::AlreadyClosed))
    co_return Execution::Success({.outcome = kit::ToolOutcome::Cancelled});
  if (!result.Succeeded()) co_return Execution::Failure(result.Error());
  if (result.Value().contains("conflict"))
    co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::Conflict, "An SSH source file changed while loading");
  co_return Execution::Success({.outcome = kit::ToolOutcome::Succeeded, .model_value = DecodeJson(result.Value())});
}

kit::ToolResourceResolver SshWorkspaceResources(std::shared_ptr<CodeWorkspaces> workspaces) {
  return [workspaces = std::move(workspaces)](kit::ToolInvocation invocation) -> kit::Async<std::vector<kit::ResourceAccess>> {
    using Result = kit::AgentResult<std::vector<kit::ResourceAccess>>;
    const auto workspace = invocation.workspace ? workspaces->Find(*invocation.workspace) : std::nullopt;
    if (!workspace || !workspace->ssh)
      co_return Fail<std::vector<kit::ResourceAccess>>(kit::ErrorCode::PermissionDenied, "Choose an SSH workspace");
    const bool edit = invocation.tool.id == EditSshFile;
    auto args = EncodeJson(invocation.arguments);
    auto resource = Resource(workspace->id, edit ? args.at("path").get<std::string>() : "");
    std::vector<kit::ResourceAccess> grants{{resource, {}, kit::ResourceAccessMode::Read}};
    if (edit && invocation.phase == kit::ToolAccessPhase::Execute) {
      Json stat{{"op", "stat"}, {"args", std::move(args)}};
      auto result = co_await ReadSshWorkspace(*workspace->ssh, std::move(stat), {});
      if (!result.Succeeded()) co_return Result::Failure(result.Error());
      grants.front().current = Version(resource, result.Value().get<std::string>());
      grants.front().mode = kit::ResourceAccessMode::Write;
    }
    co_return Result::Success(std::move(grants));
  };
}

kit::Async<kit::ToolExecutionResult> ReadSshToolReceipt(File evidence, kit::ToolCallId call,
    std::optional<kit::WorkspaceId> workspace) {
  const auto stored = co_await ReceiptBinding(evidence, call).ReadStringAsync();
  if (!stored.Succeeded()) co_return Execution::Success(Unconfirmed("No dispatch receipt is available for this SSH call"));
  auto data = Json::parse(stored.Value(), nullptr, false);
  if (!data.is_object()) co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::PersistenceFailure, "Invalid SSH receipt binding");
  const auto binding = DecodeBinding(data);
  if (workspace && binding.workspace != *workspace)
    co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::PermissionDenied, "The SSH receipt belongs to a different workspace");
  Json request{{"op", "receipt"}, {"call", call.value}};
  auto outcome = co_await ReadSshWorkspace(binding.remote, std::move(request), {});
  if (!outcome.Succeeded()) co_return Execution::Failure(outcome.Error());
  auto result = InterpretReceipt(binding, outcome.Value());
  result.model_value.reset();
  result.blocks.clear();
  co_return Execution::Success(std::move(result));
}

kit::AgentResult<void> RegisterSshWorkspaceTools(kit::AgentRuntime& runtime, std::shared_ptr<CodeWorkspaces> workspaces,
    File evidence, std::shared_ptr<LocalFileAccess> access) {
  for (const auto& tool : tools) {
    auto schema = Json::parse(tool.schema);
    schema["type"] = "object";
    schema["additionalProperties"] = false;
    kit::ToolDefinition definition{.id = tool.id, .version = 1, .description = std::string(tool.description),
        .input_schema = {DecodeJson(schema)}, .effect = tool.effect,
        .idempotent_by_call_id = tool.effect != kit::ToolEffect::Read,
        .prepare = [tool, workspaces, evidence](kit::ToolPrepareContext context, kit::ToolRequest request) {
          return Prepare(tool, *workspaces, evidence, std::move(context), std::move(request));
        },
        .execute = [tool, workspaces, evidence, access](kit::ToolContext context, kit::PreparedToolCall call) {
          return Execute(tool, *workspaces, evidence, access, std::move(context), std::move(call));
        }};
    if (tool.effect != kit::ToolEffect::Read) {
      definition.lookup_result = [evidence](kit::ToolCallId call) -> kit::Async<std::optional<kit::ToolExecutionResult>> {
        using Result = kit::AgentResult<std::optional<kit::ToolExecutionResult>>;
        auto receipt = co_await ReadSshToolReceipt(evidence, std::move(call), {});
        if (!receipt.Succeeded() || receipt.Value().outcome == kit::ToolOutcome::ResultUnknown)
          co_return Result::Success({});
        co_return Result::Success(std::move(receipt).Value());
      };
    }
    auto registered = runtime.RegisterTool(std::move(definition));
    if (!registered.Succeeded()) return registered;
  }
  return kit::AgentResult<void>::Success();
}

} // namespace agentkit_preview

#endif
