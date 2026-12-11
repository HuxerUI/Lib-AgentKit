#include "design.h"
#include "design_surface.h"
#include "workflow_sessions.h"

#include <app_resources.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <set>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
using kit::JsonValue;
using Json = nlohmann::json;

constexpr auto type = DesignArtifactType;
constexpr auto prefix = DesignArtifactPrefix;
constexpr std::string_view publish_stage = "design.publish";
constexpr std::string_view design_resource = "design-board/";

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

JsonValue Value(const Json& json) {
  if (json.is_object()) {
    JsonValue::Object fields;
    for (auto it = json.begin(); it != json.end(); ++it) fields.emplace(it.key(), Value(it.value()));
    return {std::move(fields)};
  }
  if (json.is_array()) {
    JsonValue::Array items;
    for (const auto& item : json) items.push_back(Value(item));
    return {std::move(items)};
  }
  if (json.is_string()) return {json.get<std::string>()};
  if (json.is_boolean()) return {json.get<bool>()};
  if (json.is_number_integer()) return {json.get<std::int64_t>()};
  if (json.is_number_float()) return {json.get<double>()};
  return {};
}

Json Document(const JsonValue& value) {
  return std::visit([](const auto& item) -> Json {
    using Item = std::decay_t<decltype(item)>;
    if constexpr (std::is_same_v<Item, JsonValue::Object>) {
      auto object = Json::object();
      for (const auto& [key, entry] : item) object[key] = Document(entry);
      return object;
    } else if constexpr (std::is_same_v<Item, JsonValue::Array>) {
      auto array = Json::array();
      for (const auto& entry : item) array.push_back(Document(entry));
      return array;
    } else {
      return item;
    }
  }, value.value);
}

bool SafeId(std::string_view id) {
  return !id.empty() && id.size() <= 80 && std::ranges::all_of(id, [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
  });
}

std::optional<huxerui::File> DesignFile(const huxerui::File& directory, std::string_view handle) {
  if (!SafeId(handle)) return {};
  return directory.Child(std::string(handle) + ".design.json");
}

const JsonValue* Property(const JsonValue& object, std::string_view key) {
  const auto* items = std::get_if<JsonValue::Object>(&object.value);
  if (!items) return nullptr;
  auto found = items->find(key);
  return found == items->end() ? nullptr : &found->second;
}

std::optional<kit::ArtifactRef> Base(const JsonValue& value, std::string_view key = "base") {
  const auto* base = Property(value, key);
  if (!base || std::holds_alternative<std::nullptr_t>(base->value)) return {};
  const auto* name = Property(*base, "id");
  const auto* revision = Property(*base, "version");
  if (!name || !revision) throw std::invalid_argument("Design revision has no base artifact");
  const auto* id = std::get_if<std::string>(&name->value);
  const auto* version = std::get_if<std::int64_t>(&revision->value);
  if (!id || !id->starts_with(prefix) || !SafeId(*id) || !version || *version < 1) {
    throw std::invalid_argument("Design revision has an invalid base artifact");
  }
  return kit::ArtifactRef{{*id}, static_cast<kit::Revision>(*version)};
}

kit::ResourceRef BoardResource(const kit::ArtifactRef& artifact) {
  return {{std::string(design_resource) + artifact.id.value}, std::to_string(artifact.version)};
}

kit::ResourceEffect BoardPublicationEffect(const kit::ArtifactRef& before, const kit::ArtifactRef& after) {
  const auto prior = BoardResource(before);
  return {prior.id, kit::ResourceEffectState::Applied, prior, BoardResource(after),
      kit::UndoRef{prior.version, kit::UndoSupport::RestoreVersion}};
}

std::optional<kit::ArtifactRef> BoardVersion(const std::optional<kit::ResourceRef>& resource) {
  if (!resource || !resource->id.value.starts_with(design_resource)) return {};
  const auto id = resource->id.value.substr(design_resource.size());
  if (!id.starts_with(prefix) || !SafeId(id)) return {};
  kit::Revision version = 0;
  const auto& text = resource->version;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), version);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !version) return {};
  return kit::ArtifactRef{{id}, version};
}

JsonValue DesignReference(const kit::ArtifactRef& ref) {
  return Value(Json{{"id", ref.id.value}, {"version", ref.version}});
}

kit::Async<kit::ArtifactDraft> StageDesignDocument(huxerui::File directory, kit::ToolContext context, const JsonValue& document,
    std::optional<kit::ArtifactRef> base, std::optional<kit::ArtifactRef> source) {
  using Result = kit::AgentResult<kit::ArtifactDraft>;
  auto verified = ParseDesign(document);
  if (!verified.Succeeded()) co_return Result::Failure(verified.Error());
  if (base && base->version == UINT64_MAX) co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::Conflict, "The design version cannot advance");
  const auto handle = context.CallId().value;
  auto file = DesignFile(directory, handle);
  if (!file || !co_await directory.CreateDirectoriesAsync()) {
    co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::ProviderFailure, "Could not open the design staging directory");
  }
  const auto bytes = Document(document).dump();
  if (context.StopToken().stop_requested()) {
    co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::AlreadyClosed, "Design publication was cancelled");
  }
  if (!co_await file->WriteStringAsync(bytes)) {
    co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::ProviderFailure, "Could not save the design document");
  }
  kit::ArtifactDraft draft{.id = base ? base->id : kit::ArtifactId{std::string(prefix) + handle},
      .expected_latest = base ? std::optional{base->version} : std::nullopt,
      .type = std::string(type), .name = verified.Value().title, .storage_handle = handle, .size_bytes = bytes.size()};
  if (source) draft.dependencies.push_back({.input = {*source}});
  for (const auto& node : verified.Value().nodes) draft.parts.push_back({{node.id}, node.label});
  if (base) draft.published_effect = BoardPublicationEffect(*base, {base->id, base->version + 1});
  co_return Result::Success(std::move(draft));
}

kit::Async<kit::ArtifactPreview> ReadDesignVersion(const std::shared_ptr<kit::AgentRuntime>& runtime, kit::SessionId session,
                                                   kit::ArtifactRef artifact) {
  using Result = kit::AgentResult<kit::ArtifactPreview>;
  auto record = co_await runtime->Artifacts().ReadAsync(artifact);
  if (!record.Succeeded()) co_return Result::Failure(record.Error());
  if (record.Value().session != session || record.Value().metadata.type != type)
    co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::PermissionDenied, "The design version belongs to another conversation");
  auto preview = co_await runtime->Artifacts().PreviewAsync(artifact);
  if (preview.Succeeded() && !preview.Value().structured)
    co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "The design version has no document");
  co_return preview;
}

kit::CommandId Stage(const kit::RunContext& run, std::string_view stage) {
  return {"design:" + run.Id().value + "/" + std::string(stage)};
}

kit::Async<kit::ToolResult> Invoke(kit::RunContext run, std::string_view stage, kit::ToolRequest request) {
  auto receipt = co_await run.StartToolAsync(Stage(run, stage), std::move(request));
  if (!receipt.Succeeded()) co_return kit::AgentResult<kit::ToolResult>::Failure(receipt.Error());
  auto result = co_await run.WaitForToolAsync(std::get<kit::ToolCallAccepted>(receipt.Value().outcome).call);
  if (result.Succeeded() && result.Value().outcome != kit::ToolOutcome::Succeeded) {
    co_return kit::AgentResult<kit::ToolResult>::Failure(result.Value().reason.value_or(kit::AgentError{
        .code = kit::ErrorCode::InvalidState, .message = "Design tool did not succeed"}));
  }
  co_return result;
}

kit::AgentResult<DesignBoard> VerifyGeneratedDesign(const std::optional<JsonValue>& document) {
  if (!document) return Fail<DesignBoard>(kit::ErrorCode::ProviderFailure, "The model returned no design document");
  auto board = ParseDesign(*document);
  if (!board.Succeeded()) return board;
  if (auto rejected = CheckDesignSurface(huxerui::UseApplicationTaskScope(), board.Value()))
    return Fail<DesignBoard>(kit::ErrorCode::InvalidArgument, std::move(*rejected));
  return board;
}

kit::AgentResult<DesignBoard> VerifyDesignFeedback(const std::optional<JsonValue>& document,
    const JsonValue* previous, std::string_view target) {
  auto board = VerifyGeneratedDesign(document);
  if (!board.Succeeded() || !previous || target.empty()) return board;
  const auto outside = [target](const JsonValue& design) {
    auto data = Document(design);
    auto& components = data.at("components");
    std::set<std::string, std::less<>> scope{std::string(target)};
    const auto include_children = [&](const auto& visit, const std::string& id) -> void {
      const auto node = std::ranges::find_if(components, [&](const auto& item) { return item.at("id") == id; });
      if (node == components.end()) return;
      for (const auto& child : node->at("children")) {
        const auto name = child.template get<std::string>();
        if (scope.insert(name).second) visit(visit, name);
      }
    };
    include_children(include_children, std::string(target));
    auto unchanged = Json::object();
    for (auto& node : components) {
      const auto id = node.at("id").template get<std::string>();
      if (scope.contains(id)) continue;
      unchanged[id] = std::move(node);
    }
    Json snapshot{{"title", data.at("title")}, {"brief", data.at("brief")}, {"components", std::move(unchanged)}};
    if (data.contains("theme")) snapshot["theme"] = data.at("theme");
    return snapshot;
  };
  // Keep the original placement of the selected component unless feedback removes it.
  auto baseline = outside(*previous);
  const auto result = outside(*document);
  if (std::ranges::none_of(board.Value().nodes, [&](const auto& node) { return node.id == target; })) {
    for (auto& node : baseline.at("components"))
      std::erase_if(node.at("children").get_ref<Json::array_t&>(), [&](const Json& child) {
        return child.get_ref<const std::string&>() == target;
      });
  }
  if (baseline != result)
    return Fail<DesignBoard>(kit::ErrorCode::InvalidArgument, "Change only the selected component or region. Restore unrelated components and their layout.");
  return board;
}

} // namespace

kit::ArtifactStore WithDesignArtifacts(kit::ArtifactStore fallback, huxerui::File directory) {
  auto preview = [fallback = std::move(fallback.preview), directory](
      kit::ArtifactResolveRequest request) -> kit::Async<kit::ArtifactPreview> {
    if (!request.artifact.id.value.starts_with(prefix)) co_return co_await fallback(std::move(request));
    auto file = DesignFile(directory, request.storage_handle);
    if (!file) co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "Design version unavailable");
    auto text = co_await file->ReadStringAsync();
    if (!text.Succeeded()) co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "Design document is missing");
    try {
      auto doc = Value(Json::parse(text.Value()));
      auto design = ParseDesign(doc);
      if (!design.Succeeded()) co_return kit::AgentResult<kit::ArtifactPreview>::Failure(design.Error());
      co_return kit::AgentResult<kit::ArtifactPreview>::Success(
          {.artifact = request.artifact, .structured = std::move(doc), .summary = design.Value().title});
    } catch (const Json::exception&) {
      co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::InvalidState, "The saved design document is invalid");
    }
  };
  return {
      .preview = preview,
      .open = [fallback = fallback.open, directory](kit::ArtifactResolveRequest request) -> kit::Async<huxerui::AsyncInputStream> {
        if (!request.artifact.id.value.starts_with(prefix)) co_return co_await fallback(std::move(request));
        auto file = DesignFile(directory, request.storage_handle);
        if (!file) co_return Fail<huxerui::AsyncInputStream>(kit::ErrorCode::NotFound, "Design version unavailable");
        auto source = co_await file->OpenReadAsync();
        if (!source.Succeeded()) co_return Fail<huxerui::AsyncInputStream>(kit::ErrorCode::NotFound, "Design document is missing");
        co_return kit::AgentResult<huxerui::AsyncInputStream>::Success(std::move(source).Value());
      },
      .selection = [preview, fallback = std::move(fallback.selection)](
          kit::ArtifactSelectionRequest request) -> kit::Async<std::string> {
        if (!request.resource.artifact.id.value.starts_with(prefix)) {
          if (fallback) co_return co_await fallback(std::move(request));
          co_return Fail<std::string>(kit::ErrorCode::Unsupported, "The artifact has no text selection adapter");
        }
        auto artifact = co_await preview(std::move(request.resource));
        if (!artifact.Succeeded()) co_return kit::AgentResult<std::string>::Failure(artifact.Error());
        auto design = ParseDesign(*artifact.Value().structured);
        if (!design.Succeeded()) co_return kit::AgentResult<std::string>::Failure(design.Error());
        const auto& board = design.Value();
        std::string text;
        const auto append = [&](const DesignNode& node) {
          if (!text.empty()) text += "\n\n";
          text += node.label;
          if (!node.note.empty()) text += "\n" + node.note;
        };
        if (request.parts.empty()) {
          text = board.title + "\n" + board.brief;
          for (const auto& node : board.nodes) append(node);
        } else {
          for (const auto& part : request.parts) {
            const auto node = std::ranges::find(board.nodes, part.value, &DesignNode::id);
            if (node == board.nodes.end())
              co_return Fail<std::string>(kit::ErrorCode::NotFound, "The selected design node is unavailable");
            append(*node);
          }
        }
        if (text.size() > request.byte_limit)
          co_return Fail<std::string>(kit::ErrorCode::BudgetExceeded, "The selected design text exceeds its byte limit");
        co_return kit::AgentResult<std::string>::Success(std::move(text));
      }};
}

bool HasDesignTargets(const std::vector<kit::TargetBaseline>& targets) {
  return std::ranges::any_of(targets, [](const auto& target) { return target.target.value.starts_with(design_resource); });
}

kit::TargetBaseline DesignTargetBaseline(const kit::ArtifactRef& current) {
  const auto resource = BoardResource(current);
  return {resource.id, resource};
}

kit::ToolResourceResolver DesignChangeResources(std::shared_ptr<std::weak_ptr<kit::AgentRuntime>> runtime) {
  return [runtime](kit::ToolInvocation invocation) -> kit::Async<std::vector<kit::ResourceAccess>> {
    using Result = kit::AgentResult<std::vector<kit::ResourceAccess>>;
    const auto owner = runtime->lock();
    if (!owner) co_return Fail<std::vector<kit::ResourceAccess>>(kit::ErrorCode::RuntimeClosed, "Design runtime unavailable");
    if (invocation.prepared_targets.size() != 1)
      co_return Fail<std::vector<kit::ResourceAccess>>(kit::ErrorCode::InvalidArgument, "Select one target design");
    const auto& target = invocation.prepared_targets.front();
    const auto base = BoardVersion(target.expected);
    if (!base || target.target != target.expected->id)
      co_return Fail<std::vector<kit::ResourceAccess>>(kit::ErrorCode::InvalidArgument, "The design baseline is unavailable");
    auto opened = co_await owner->Sessions().OpenAsync(invocation.session);
    if (!opened.Succeeded()) co_return Result::Failure(opened.Error());
    auto snapshot = opened.Value()->Snapshot();
    if (!snapshot) co_return Fail<std::vector<kit::ResourceAccess>>(kit::ErrorCode::NotFound, "Design conversation unavailable");
    const auto current = std::ranges::find(snapshot->artifacts.rbegin(), snapshot->artifacts.rend(), base->id, &kit::ArtifactRef::id);
    if (current == snapshot->artifacts.rend())
      co_return Fail<std::vector<kit::ResourceAccess>>(kit::ErrorCode::NotFound, "Design unavailable in this conversation");
    auto record = co_await owner->Artifacts().ReadAsync(*current);
    if (!record.Succeeded()) co_return Result::Failure(record.Error());
    if (record.Value().session != invocation.session || record.Value().metadata.type != type)
      co_return Fail<std::vector<kit::ResourceAccess>>(kit::ErrorCode::PermissionDenied, "Design change target is unavailable");
    co_return Result::Success({{target.target, BoardResource(*current), invocation.phase == kit::ToolAccessPhase::Prepare
        ? kit::ResourceAccessMode::Read : kit::ResourceAccessMode::Write, {}}});
  };
}

kit::ChangeAdapters WithDesignChanges(kit::ChangeAdapters changes, huxerui::File directory,
                                     std::shared_ptr<std::weak_ptr<kit::AgentRuntime>> runtime) {
  changes.prepare_revert = [fallback = std::move(changes.prepare_revert), runtime](
      kit::ChangePrepareContext context, kit::RevertRequest request) -> kit::Async<kit::PreparedChange> {
    using Result = kit::AgentResult<kit::PreparedChange>;
    if (!HasDesignTargets(request.expected_current)) {
      if (fallback) co_return co_await fallback(std::move(context), std::move(request));
      co_return Fail<kit::PreparedChange>(kit::ErrorCode::Unsupported, "No restore adapter is configured for the selected targets");
    }
    const auto owner = runtime->lock();
    if (!owner) co_return Fail<kit::PreparedChange>(kit::ErrorCode::RuntimeClosed, "Design runtime unavailable");
    if (context.original_effects.size() != 1)
      co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Select one design to restore");
    const auto& effect = context.original_effects.front();
    const auto current = BoardVersion(effect.after);
    const auto previous = BoardVersion(effect.before);
    if (!current || !previous || current->id != previous->id || previous->version >= current->version ||
        !effect.undo || effect.undo->support != kit::UndoSupport::RestoreVersion || effect.undo->handle != effect.before->version) {
      co_return Fail<kit::PreparedChange>(kit::ErrorCode::Unsupported, "The original design restore record is unavailable");
    }
    auto from = co_await ReadDesignVersion(owner, request.session, *current);
    if (!from.Succeeded()) co_return Result::Failure(from.Error());
    auto to = co_await ReadDesignVersion(owner, request.session, *previous);
    if (!to.Succeeded()) co_return Result::Failure(to.Error());
    co_return Result::Success({.preview = {.title = "Review design restore",
        .summary = "Current v" + std::to_string(current->version) + "   \xc2\xb7   " + from.Value().summary +
            "\nRestore v" + std::to_string(previous->version) + "   \xc2\xb7   " + to.Value().summary,
        .artifacts = {*current, *previous}},
        .targets = std::move(request.expected_current), .inputs = {{*current}, {*previous}},
        .execution_data = JsonValue{JsonValue::Object{{"base", DesignReference(*current)}, {"restore", DesignReference(*previous)}}},
        .undo_support = kit::UndoSupport::RestoreVersion});
  };
  changes.execute_revert = [fallback = std::move(changes.execute_revert), runtime, directory](
      kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
    using Result = kit::AgentResult<kit::ToolExecutionResult>;
    const auto reject = [](kit::AgentError reason) { return Result::Success({.outcome = kit::ToolOutcome::Failed, .reason = std::move(reason)}); };
    if (!HasDesignTargets(call.change.targets)) {
      if (fallback) co_return co_await fallback(std::move(context), std::move(call));
      co_return reject({.code = kit::ErrorCode::Unsupported, .message = "Restore adapter unavailable"});
    }
    const auto owner = runtime->lock();
    if (!owner) co_return reject({.code = kit::ErrorCode::RuntimeClosed, .message = "Design runtime unavailable"});
    const auto current = Base(call.change.execution_data);
    const auto previous = Base(call.change.execution_data, "restore");
    if (!current || !previous || current->id != previous->id || call.change.targets.size() != 1 ||
        call.change.targets.front().expected != BoardResource(*current)) {
      co_return reject({.code = kit::ErrorCode::Conflict, .message = "The restore no longer matches the reviewed design"});
    }
    const auto record = co_await owner->Artifacts().ReadAsync(*current);
    if (!record.Succeeded()) co_return reject(record.Error());
    auto source = co_await ReadDesignVersion(owner, record.Value().session, *previous);
    if (!source.Succeeded()) co_return reject(source.Error());
    auto draft = co_await StageDesignDocument(directory, std::move(context), *source.Value().structured, current, previous);
    if (!draft.Succeeded()) co_return reject(draft.Error());
    std::vector<kit::ArtifactDraft> drafts;
    drafts.push_back(std::move(draft).Value());
    co_return Result::Success({.outcome = kit::ToolOutcome::Succeeded, .new_artifacts = std::move(drafts)});
  };
  changes.prepare_adoption = [fallback = std::move(changes.prepare_adoption), runtime](
      kit::ChangePrepareContext context, kit::AdoptCandidateRequest request) -> kit::Async<kit::PreparedChange> {
    using Result = kit::AgentResult<kit::PreparedChange>;
    if (!HasDesignTargets(request.targets) && fallback)
      co_return co_await fallback(std::move(context), std::move(request));
    if (!context.artifact || context.artifact->metadata.type != type || request.targets.size() != 1)
      co_return Fail<kit::PreparedChange>(kit::ErrorCode::Unsupported, "Adoption requires a design candidate and one target board");
    if (!request.parts.empty()) {
      kit::AgentError error{.code = kit::ErrorCode::ScopeExpansionRequired, .message = "This design adoption replaces the whole board",
          .proposed_scope = kit::ScopeExpansion{.whole_artifact = true, .summary = "Review and adopt the whole design board"}};
      co_return Result::Failure(std::move(error));
    }
    const auto owner = runtime->lock();
    const auto current = BoardVersion(request.targets.front().expected);
    if (!owner || !current) co_return Fail<kit::PreparedChange>(kit::ErrorCode::NotFound, "The target design version is unavailable");
    auto target = co_await ReadDesignVersion(owner, request.target_session, *current);
    if (!target.Succeeded()) co_return Result::Failure(target.Error());
    auto candidate = co_await ReadDesignVersion(owner, context.artifact->session, request.candidate_artifact);
    if (!candidate.Succeeded()) co_return Result::Failure(candidate.Error());
    const auto summary = "Current v" + std::to_string(current->version) + "   \xc2\xb7   " + target.Value().summary +
        "\nSelected candidate v" + std::to_string(request.candidate_artifact.version) + "   \xc2\xb7   " + candidate.Value().summary;
    co_return Result::Success({
        .preview = {.title = "Review design adoption", .summary = summary, .artifacts = {*current, request.candidate_artifact}},
        .targets = std::move(request.targets), .inputs = {{*current}, {request.candidate_artifact}},
        .execution_data = JsonValue{JsonValue::Object{{"base", DesignReference(*current)},
            {"candidate", DesignReference(request.candidate_artifact)}}},
        .undo_support = kit::UndoSupport::RestoreVersion});
  };
  changes.execute_adoption = [fallback = std::move(changes.execute_adoption), runtime, directory](
      kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
    using Result = kit::AgentResult<kit::ToolExecutionResult>;
    if (!HasDesignTargets(call.change.targets) && fallback)
      co_return co_await fallback(std::move(context), std::move(call));
    const auto reject = [](kit::AgentError reason) { return Result::Success({.outcome = kit::ToolOutcome::Failed, .reason = std::move(reason)}); };
    const auto owner = runtime->lock();
    const auto current = Base(call.change.execution_data);
    const auto selected = Base(call.change.execution_data, "candidate");
    if (!owner || !current || !selected || call.change.targets.size() != 1 ||
        call.change.targets.front().expected != BoardResource(*current)) {
      co_return reject({.code = kit::ErrorCode::Conflict, .message = "The reviewed design adoption no longer matches its target"});
    }
    auto record = co_await owner->Artifacts().ReadAsync(*selected);
    if (!record.Succeeded()) co_return reject(record.Error());
    auto candidate = co_await ReadDesignVersion(owner, record.Value().session, *selected);
    if (!candidate.Succeeded()) co_return reject(candidate.Error());
    auto draft = co_await StageDesignDocument(directory, std::move(context), *candidate.Value().structured, current, selected);
    if (!draft.Succeeded()) co_return reject(draft.Error());
    draft.Value().dependencies.push_back({.input = {*current}});
    std::vector<kit::ArtifactDraft> drafts;
    drafts.push_back(std::move(draft).Value());
    co_return Result::Success({.outcome = kit::ToolOutcome::Succeeded, .new_artifacts = std::move(drafts)});
  };
  return changes;
}

std::optional<kit::RevertRequest> DesignRevertRequest(const kit::SessionSnapshot& session, const kit::ArtifactRef& current) {
  if (std::ranges::any_of(session.artifacts, [&](const auto& ref) { return ref.id == current.id && ref.version > current.version; })) return {};
  const auto target = BoardResource(current);
  for (const auto& tool : session.tools) {
    if (tool.state != kit::ToolCallState::Succeeded || std::ranges::find(tool.artifacts, current) == tool.artifacts.end()) continue;
    const auto effect = std::ranges::find_if(tool.effects, [&](const auto& item) {
      return item.state == kit::ResourceEffectState::Applied && item.after == target && item.undo &&
          item.undo->support == kit::UndoSupport::RestoreVersion;
    });
    if (effect != tool.effects.end()) return kit::RevertRequest{session.summary.id, tool.id, {{target.id, target}}};
  }
  return {};
}

kit::AgentResult<void> RegisterDesignTools(const std::shared_ptr<kit::AgentRuntime>& runtime, huxerui::File directory) {
  const auto owner = std::weak_ptr<kit::AgentRuntime>(runtime);
  for (const bool redesign : {false, true}) {
    auto action = runtime->RegisterArtifactAction({
      .artifact_type = std::string(type), .action = std::string(redesign ? DesignRedesign : DesignFeedback),
      .payload_schema = {Value(Json{{"type", "object"}, {"required", {"text", "part"}}, {"additionalProperties", false},
          {"properties", {{"text", {{"type", "string"}, {"maxLength", 2000}}},
              {"part", {{"type", "string"}, {"maxLength", 64}}}}}})},
      .prepare = [owner, redesign](kit::ArtifactActionContext context, JsonValue payload) -> kit::Async<kit::SendInput> {
        using Result = kit::AgentResult<kit::SendInput>;
        const auto runtime = owner.lock();
        if (!runtime) co_return Fail<kit::SendInput>(kit::ErrorCode::RuntimeClosed, "Design runtime unavailable");
        auto record = co_await runtime->Artifacts().ReadAsync(context.artifact);
        if (!record.Succeeded()) co_return Result::Failure(record.Error());
        if (record.Value().session != context.session)
          co_return Fail<kit::SendInput>(kit::ErrorCode::PermissionDenied, "Open the conversation that owns this design");
        auto opened = co_await runtime->Sessions().OpenAsync(context.session);
        if (!opened.Succeeded()) co_return Result::Failure(opened.Error());
        const auto snapshot = opened.Value()->Snapshot();
        if (!snapshot || snapshot->summary.agent.id != DesignAgent)
          co_return Fail<kit::SendInput>(kit::ErrorCode::Unsupported, "The current assistant cannot revise this design");
        if (!redesign && std::ranges::any_of(snapshot->artifacts, [&](const auto& ref) {
              return ref.id == context.artifact.id && ref.version > context.artifact.version;
            })) co_return Fail<kit::SendInput>(kit::ErrorCode::Conflict, "Open the latest version to revise this design");
        auto text = std::get<std::string>(Property(payload, "text")->value);
        const auto& part = std::get<std::string>(Property(payload, "part")->value);
        kit::SourceSlice source{context.artifact};
        if (!redesign && !part.empty()) {
          const auto node = std::ranges::find(record.Value().parts, kit::PartId{part}, &kit::ArtifactPart::id);
          if (node == record.Value().parts.end())
            co_return Fail<kit::SendInput>(kit::ErrorCode::InvalidArgument, "The selected design component is unavailable");
          source.parts.push_back(node->id);
        }
        if (!redesign && text.find_first_not_of(" \r\n\t") == std::string::npos)
          co_return Fail<kit::SendInput>(kit::ErrorCode::InvalidArgument, "Enter feedback for the design");
        if (text.empty()) text = huxerui::UseService<huxerui::Resources>()->GetString(::app::strings::ui_design_redesign);
        co_return Result::Success({.text = std::move(text), .context = {std::move(source)}});
      }});
    if (!action.Succeeded()) return action;
  }
  auto read = runtime->RegisterTool({
      .id = ReadDesign, .version = 1, .description = "Read a published design from the current conversation",
      .input_schema = {Value(Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"base", true}}}})},
      .effect = kit::ToolEffect::Read,
      .prepare = [owner](kit::ToolPrepareContext context, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        const auto runtime = owner.lock();
        if (!runtime || !context.actor.session) co_return Fail<kit::PreparedChange>(kit::ErrorCode::RuntimeClosed, "Design session unavailable");
        auto opened = co_await runtime->Sessions().OpenAsync(*context.actor.session);
        if (!opened.Succeeded()) co_return kit::AgentResult<kit::PreparedChange>::Failure(opened.Error());
        auto snapshot = opened.Value()->Snapshot();
        if (!snapshot) co_return Fail<kit::PreparedChange>(kit::ErrorCode::PermissionDenied, "The design session is unavailable");
        auto found = std::ranges::find_if(snapshot->artifacts.rbegin(), snapshot->artifacts.rend(),
            [](const auto& artifact) { return artifact.id.value.starts_with(prefix); });
        kit::PreparedChange plan{.preview = {.title = "Read design"}};
        std::optional<kit::ArtifactRef> base;
        try { base = Base(request.arguments); }
        catch (const std::invalid_argument& error) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, error.what());
        }
        if (!base && found != snapshot->artifacts.rend()) base = *found;
        if (base) {
          auto preview = co_await ReadDesignVersion(runtime, *context.actor.session, *base);
          if (!preview.Succeeded()) co_return kit::AgentResult<kit::PreparedChange>::Failure(preview.Error());
          plan.inputs.push_back({*base});
          plan.execution_data = JsonValue{JsonValue::Object{
              {"document", *preview.Value().structured},
              {"base", DesignReference(*base)}}};
        }
        co_return kit::AgentResult<kit::PreparedChange>::Success(std::move(plan));
      },
      .execute = [](kit::ToolContext, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success({
            .outcome = kit::ToolOutcome::Succeeded, .model_value = std::move(call.change.execution_data)});
      }});
  if (!read.Succeeded()) return read;
  return runtime->RegisterTool({
      .id = PublishDesign, .version = 1, .description = "Publish a design in the current conversation",
      .input_schema = {Value(Json{{"type", "object"}, {"required", {"document", "base"}}, {"additionalProperties", false},
          {"properties", {{"document", Document(DesignSurfaceSchema().document)}, {"base", true}}}})},
      .effect = kit::ToolEffect::StageArtifact,
      .prepare = [owner](kit::ToolPrepareContext context, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        auto verified = ParseDesign(*Property(request.arguments, "document"));
        if (!verified.Succeeded()) co_return kit::AgentResult<kit::PreparedChange>::Failure(verified.Error());
        kit::PreparedChange plan{.preview = {.title = "Publish design", .summary = verified.Value().title}};
        try {
          if (const auto base = Base(request.arguments)) {
            const auto runtime = owner.lock();
            if (!runtime) co_return Fail<kit::PreparedChange>(kit::ErrorCode::RuntimeClosed, "Design runtime unavailable");
            auto source = co_await runtime->Artifacts().ReadAsync(*base);
            if (!source.Succeeded()) co_return kit::AgentResult<kit::PreparedChange>::Failure(source.Error());
            if (source.Value().session != context.actor.session || source.Value().metadata.type != type) {
              co_return Fail<kit::PreparedChange>(kit::ErrorCode::PermissionDenied, "The design base belongs to another session");
            }
            plan.inputs.push_back({*base});
            plan.undo_support = kit::UndoSupport::RestoreVersion;
          }
        } catch (const std::invalid_argument& error) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, error.what());
        }
        plan.execution_data = std::move(request.arguments);
        co_return kit::AgentResult<kit::PreparedChange>::Success(std::move(plan));
      },
      .execute = [directory](kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        const auto& doc = *Property(call.change.execution_data, "document");
        const auto base = Base(call.change.execution_data);
        auto artifact = co_await StageDesignDocument(directory, std::move(context), doc, base, base);
        if (!artifact.Succeeded()) co_return kit::AgentResult<kit::ToolExecutionResult>::Failure(artifact.Error());
        std::vector<kit::ArtifactDraft> drafts;
        drafts.push_back(std::move(artifact).Value());
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success({
            .outcome = kit::ToolOutcome::Succeeded, .model_value = doc, .new_artifacts = std::move(drafts)});
      },
      .recover_published_effect = [](const kit::ArtifactRecord& before, const kit::ArtifactRecord& after)
          -> std::optional<kit::ResourceEffect> {
        const auto& ref = after.metadata.ref;
        if (after.metadata.type != DesignArtifactType || !ref.id.value.starts_with(prefix) || !SafeId(ref.id.value)) return {};
        return BoardPublicationEffect(before.metadata.ref, ref);
      }});
}

kit::Async<kit::RunCompletion> RunDesign(kit::RunContext run, kit::RunInput input,
    std::optional<kit::RunCheckpoint> checkpoint) {
  using Completion = kit::AgentResult<kit::RunCompletion>;
  const auto action = input.artifact_action;
  const bool redesign = action && action->action == DesignRedesign;
  const auto feedback = action && action->action == DesignFeedback ? Property(action->payload, "part") : nullptr;
  const auto target = feedback ? std::get<std::string>(feedback->value) : std::string{};
  auto brief = input.input.text;
  if (!checkpoint && input.goal && input.trigger == kit::RunTrigger::Goal) {
    auto goal = co_await run.Goals().ReadDefinitionAsync(*input.goal);
    if (!goal.Succeeded()) co_return Completion::Failure(goal.Error());
    brief = std::move(goal.Value().objective);
  }
  const bool review = checkpoint ? checkpoint->stage == DesignReview :
      !action && (input.task || input.work_request || brief.ends_with("\nReview the design first") ||
                  brief.ends_with("\n\xe5\x85\x88\xe5\xae\xa1\xe9\x98\x85\xe8\xae\xbe\xe8\xae\xa1"));
  JsonValue prepared;
  if (checkpoint) {
    if (checkpoint->schema_version != 1 || (checkpoint->stage != DesignReview && checkpoint->stage != publish_stage) ||
        !Property(checkpoint->state, "document") || !Property(checkpoint->state, "base")) {
      co_return Fail<kit::RunCompletion>(kit::ErrorCode::Unsupported, "Unknown design checkpoint");
    }
    prepared = std::move(checkpoint->state);
  } else {
    auto baseline = co_await Invoke(run, "base", {ReadDesign,
        action ? JsonValue{JsonValue::Object{{"base", DesignReference(action->artifact)}}} : JsonValue{JsonValue::Object{}}});
    if (!baseline.Succeeded()) co_return Completion::Failure(baseline.Error());
    std::string prompt = std::string(DesignBriefPrefix) + brief +
        "\nBuild a polished, responsive, interactive A2UI prototype. Use 2 to 48 components. "
        "Choose a cohesive theme object: appearance (auto, light, or dark), palette (aurora, midnight, emerald, sunset, crimson, ocean, monochrome, or brand), "
        "and optional #RRGGBB accent and accent_secondary colors (use \"\" if relying on the palette default). "
        "For modern, vibrant, tech, or creative briefs, pick dark or rich light palettes like aurora, midnight, ocean, emerald, or sunset with vivid accent colors. "
        "For quiet enterprise/settings briefs, light or auto with brand/midnight works well. "
        "The root id must be root (a Stack, Split, or Tabs). Use stable ASCII ids starting with a letter (letters, digits, underscores). "
        "Containers with children: "
        "Stack (plain, panel, card, glass, accent, hero, form, row, between, center, dense), "
        "Split (balanced 50/50, feature 52/48, sidebar 34/66; exactly 2 children; stacks on narrow screens), "
        "Tabs (default or pills; 2 to 6 child containers whose labels become real interactive tab titles), "
        "Modal (default or sheet; exactly 2 children: [trigger_button_id, modal_content_stack_id] for real interactive dialogs like password recovery or terms). "
        "Leaf components (children must be []): "
        "Text (display, heading, subheading, body, caption, eyebrow, metric), "
        "Badge (accent, solid, outline, success, warning; optional icon), "
        "Icon (default, accent, circle, square; set icon to one of spark, shield, lock, mail, user, key, check, globe, code, layers, settings, search, bell, star, bolt, rocket, heart, chart, chat, github, wechat, google, apple, phone, cloud, arrow_right, plus), "
        "Image (rich vector artwork: aurora, mesh, dashboard, security, waves, brand, workspace, design), "
        "Divider (line or labeled, e.g. labeled for 'Or continue with'), "
        "TextField (text, required, email, password, multiline, number; always supply helpful placeholder text and optional icon), "
        "CheckBox (unchecked, checked), "
        "ChoicePicker (chips, radio, multi; supply 2 to 12 strings in options), "
        "Slider (default, percent), "
        "Button (primary, secondary, outline, ghost, link). "
        "Leave unused placeholder/icon as \"\" and unused options/children as []. "
        "Composition guidelines: "
        "1) Never nest a bordered card/panel inside another card/panel redundantly; use form or plain inside card/glass/Tabs. "
        "2) For login & registration screens, use a Split (feature) with a hero gradient brand showcase on the left (Badge, display Text, Image aurora/security, and 2-3 Icon feature rows) and a glass/card panel on the right containing real interactive Tabs ('Sign in' and 'Sign up' in the user's language), each with its own form Stack, placeholder-equipped TextFields, between Stack for Remember me + Modal/link Forgot password, one clear primary Button, a labeled Divider, and outline social Buttons. "
        "3) Use concise, natural screen copy in the user's language and put brief design rationale in note.";
    const auto& latest = baseline.Value().model_value;
    const auto* previous = latest ? Property(*latest, "document") : nullptr;
    const auto* base = latest ? Property(*latest, "base") : nullptr;
    if (previous && redesign) {
      prompt += "\nCreate a different design concept from the original brief. Change the layout and visual hierarchy, keeping the requested capabilities.\n" +
          Document(*Property(*previous, "brief")).dump();
    } else if (previous) {
      if (!target.empty()) prompt += "\nApply the feedback only inside component " + target +
          " and its descendants. Keep its existing placement unless removing it. Preserve all other components, their order, title and brief.";
      prompt += "\nRevise this design according to the request. Keep the IDs of retained controls.\n" + Document(*previous).dump();
    }
    const auto schema = DesignSurfaceSchema();
    auto model = co_await run.CompleteAsync({.instruction = prompt, .output_schema = schema});
    if (!model.Succeeded()) co_return Completion::Failure(model.Error());
    auto verified = VerifyDesignFeedback(model.Value().structured, previous, target);
    if (!verified.Succeeded()) {
      prompt += std::string(DesignCorrectionPrefix) + verified.Error().message +
          ". Preserve the requirements and valid node IDs. Return the complete corrected document.";
      model = co_await run.CompleteAsync({.instruction = std::move(prompt), .output_schema = schema});
      if (!model.Succeeded()) co_return Completion::Failure(model.Error());
      verified = VerifyDesignFeedback(model.Value().structured, previous, target);
      if (!verified.Succeeded()) co_return Completion::Failure(verified.Error());
    }
    prepared = JsonValue{JsonValue::Object{
        {"document", *model.Value().structured}, {"base", base && !redesign ? *base : JsonValue{}}}};
    auto saved = co_await run.SaveCheckpointAsync({
        .stage = std::string(review ? DesignReview : publish_stage), .schema_version = 1, .state = prepared});
    if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
  }
  if (review) {
    auto approval = co_await run.RequestInputAsync(Stage(run, "review"), {
        .title = "Review design",
        .schema = {Value(Json{{"const", true}})},
        .presentation = JsonValue{JsonValue::Object{{"kind", JsonValue{std::string(DesignReview)}},
            {"design", *Property(prepared, "document")}, {"base", *Property(prepared, "base")}}}});
    if (!approval.Succeeded()) co_return Completion::Failure(approval.Error());
    auto decision = co_await run.WaitForInputAsync(std::get<kit::InputRequested>(approval.Value().outcome).id);
    if (!decision.Succeeded()) co_return Completion::Failure(decision.Error());
    if (decision.Value().state != kit::InteractionState::Submitted) {
      co_return Fail<kit::RunCompletion>(kit::ErrorCode::AlreadyClosed, "Design review closed");
    }
  }
  auto saved = co_await Invoke(run, "publish", {PublishDesign, std::move(prepared)});
  if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
  if (saved.Value().published_artifacts.size() != 1) {
    co_return Fail<kit::RunCompletion>(kit::ErrorCode::InvalidState, "No design artifact was published");
  }
  auto artifact = saved.Value().published_artifacts.front();
  if (input.task) {
    auto finished = co_await FinishProjectTask(run, *input.task, {artifact});
    if (!finished.Succeeded()) co_return Completion::Failure(finished.Error());
  }
  if (input.work_request) {
    auto reply = co_await run.Collaboration().ReplyAsync(Stage(run, "reply"), *input.work_request,
        {.status = kit::ReplyStatus::Succeeded, .summary = "The design was approved", .artifacts = {artifact}});
    if (!reply.Succeeded()) co_return Completion::Failure(reply.Error());
    if (!std::holds_alternative<kit::MessageAccepted>(reply.Value().outcome)) {
      co_return Fail<kit::RunCompletion>(kit::ErrorCode::InvalidState, "Design reply is waiting for confirmation");
    }
  }
  const auto resources = huxerui::UseService<huxerui::Resources>();
  co_return Completion::Success({.summary = resources->GetString(::app::strings::ui_design_ready), .artifacts = {artifact}});
}

} // namespace agentkit_preview
