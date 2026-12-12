#include "user_memory.h"

#include "preview_json.h"
#include "../../../support/third_party/picosha2.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
using Json = nlohmann::json;
using kit::JsonValue;

constexpr std::string_view memory_resource_id = "ganwork-user-memory";
constexpr std::string_view memory_version_prefix = "ganwork-user-memory:";
constexpr std::size_t max_memory_items = 100;
constexpr std::size_t max_memory_content_bytes = 500;
constexpr std::size_t max_memory_context_bytes = 3072;

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::string Trim(std::string_view text) {
  std::size_t first = 0;
  while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
  std::size_t last = text.size();
  while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
  return std::string(text.substr(first, last - first));
}

std::string LowerAscii(std::string_view text) {
  std::string out(text);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

std::string NormalizeForMatch(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool prev_space = false;
  for (unsigned char ch : text) {
    if (std::isspace(ch)) {
      if (!out.empty() && !prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
    } else {
      out.push_back(static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch));
      prev_space = false;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::int64_t NowUnixSeconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string MemoryVersion(std::string_view formatted) {
  return std::string(memory_version_prefix) + picosha2::hash256_hex_string(formatted.begin(), formatted.end());
}

Json SerializeItems(const std::vector<UserMemoryItem>& items) {
  Json arr = Json::array();
  for (const auto& item : items) {
    Json obj{
        {"id", item.id},
        {"content", item.content},
        {"category", std::string(MemoryCategoryId(item.category))},
        {"enabled", item.enabled},
        {"updated_at", item.updated_at},
    };
    if (item.workspace && !item.workspace->value.empty()) {
      obj["workspace"] = item.workspace->value;
    }
    arr.push_back(std::move(obj));
  }
  return Json{{"version", 1}, {"items", std::move(arr)}};
}

std::vector<UserMemoryItem> ParseItems(const Json& doc) {
  std::vector<UserMemoryItem> items;
  if (!doc.is_object() || !doc.contains("items") || !doc["items"].is_array()) return items;
  for (const auto& entry : doc["items"]) {
    if (!entry.is_object()) continue;
    UserMemoryItem item;
    item.id = Trim(entry.value("id", std::string{}));
    item.content = Trim(entry.value("content", std::string{}));
    if (item.id.empty() || item.content.empty()) continue;
    if (item.content.size() > max_memory_content_bytes) item.content.resize(max_memory_content_bytes);
    item.category = ParseMemoryCategory(entry.value("category", std::string{"preference"}));
    item.enabled = entry.value("enabled", true);
    item.updated_at = entry.value("updated_at", std::int64_t{0});
    if (entry.contains("workspace") && entry["workspace"].is_string()) {
      const auto ws = Trim(entry["workspace"].get<std::string>());
      if (!ws.empty()) item.workspace = kit::WorkspaceId{ws};
    }
    items.push_back(std::move(item));
    if (items.size() >= max_memory_items) break;
  }
  std::ranges::stable_sort(items, [](const UserMemoryItem& a, const UserMemoryItem& b) {
    return a.updated_at > b.updated_at;
  });
  return items;
}

kit::JsonSchema SaveMemorySchema() {
  return kit::JsonSchema{DecodeJson(Json{
      {"type", "object"},
      {"additionalProperties", false},
      {"required", Json::array({"content"})},
      {"properties", {
          {"content", {{"type", "string"}, {"minLength", 1}, {"maxLength", 500},
              {"description", "Concise, atomic fact or preference to remember across future sessions."}}},
          {"category", {{"type", "string"}, {"enum", Json::array({"preference", "profile", "project", "convention"})}}},
          {"scope", {{"type", "string"}, {"enum", Json::array({"global", "workspace"})},
              {"description", "Use 'global' for user-wide preferences/profile, or 'workspace' for local notes specific to the active workspace."}}},
      }},
  })};
}

kit::JsonSchema DeleteMemorySchema() {
  return kit::JsonSchema{DecodeJson(Json{
      {"type", "object"},
      {"additionalProperties", false},
      {"required", Json::array({"query"})},
      {"properties", {
          {"query", {{"type", "string"}, {"minLength", 1}, {"maxLength", 200},
              {"description", "Memory ID or keyword matching the memory entry to forget."}}},
      }},
  })};
}

} // namespace

std::string_view MemoryCategoryId(MemoryCategory category) noexcept {
  switch (category) {
  case MemoryCategory::Preference: return "preference";
  case MemoryCategory::Profile: return "profile";
  case MemoryCategory::Project: return "project";
  case MemoryCategory::Convention: return "convention";
  }
  return "preference";
}

MemoryCategory ParseMemoryCategory(std::string_view text) noexcept {
  const auto lower = LowerAscii(Trim(text));
  if (lower == "profile") return MemoryCategory::Profile;
  if (lower == "project") return MemoryCategory::Project;
  if (lower == "convention") return MemoryCategory::Convention;
  return MemoryCategory::Preference;
}

UserMemoryStore::UserMemoryStore(huxerui::File file) : file_(std::move(file)) {}

void UserMemoryStore::SetOnChanged(std::function<void()> callback) {
  std::scoped_lock lock(mutex_);
  on_changed_ = std::move(callback);
}

void UserMemoryStore::NotifyChanged() const {
  std::function<void()> cb;
  {
    std::scoped_lock lock(mutex_);
    cb = on_changed_;
  }
  if (cb) cb();
}

kit::AgentResult<void> UserMemoryStore::LoadSync() {
  auto stat = file_.Stat();
  if (!stat.Succeeded()) {
    if (stat.Error().code == huxerui::IoErrorCode::NotFound) return kit::AgentResult<void>::Success();
    return Fail<void>(kit::ErrorCode::PersistenceFailure, "Could not inspect memory store.");
  }
  auto text = file_.ReadString();
  if (!text.Succeeded()) {
    return Fail<void>(kit::ErrorCode::PersistenceFailure, "Could not read memory store.");
  }
  try {
    auto doc = Json::parse(text.Value());
    auto parsed = ParseItems(doc);
    std::scoped_lock lock(mutex_);
    items_ = std::move(parsed);
    ++revision_;
  } catch (const std::exception&) {
    return Fail<void>(kit::ErrorCode::PersistenceFailure, "Memory store JSON is malformed.");
  }
  NotifyChanged();
  return kit::AgentResult<void>::Success();
}

kit::Async<void> UserMemoryStore::LoadAsync() {
  auto stat = co_await file_.StatAsync();
  if (!stat.Succeeded()) {
    if (stat.Error().code == huxerui::IoErrorCode::NotFound) co_return kit::AgentResult<void>::Success();
    co_return Fail<void>(kit::ErrorCode::PersistenceFailure, "Could not inspect memory store.");
  }
  auto text = co_await file_.ReadStringAsync();
  if (!text.Succeeded()) {
    co_return Fail<void>(kit::ErrorCode::PersistenceFailure, "Could not read memory store.");
  }
  try {
    auto doc = Json::parse(text.Value());
    auto parsed = ParseItems(doc);
    std::scoped_lock lock(mutex_);
    items_ = std::move(parsed);
    ++revision_;
  } catch (const std::exception&) {
    co_return Fail<void>(kit::ErrorCode::PersistenceFailure, "Memory store JSON is malformed.");
  }
  NotifyChanged();
  co_return kit::AgentResult<void>::Success();
}

std::vector<UserMemoryItem> UserMemoryStore::List() const {
  std::scoped_lock lock(mutex_);
  return items_;
}

std::vector<UserMemoryItem> UserMemoryStore::ActiveFor(
    const std::optional<kit::WorkspaceId>& workspace) const {
  std::scoped_lock lock(mutex_);
  std::vector<UserMemoryItem> out;
  for (const auto& item : items_) {
    if (!item.enabled) continue;
    if (item.workspace && (!workspace || *item.workspace != *workspace)) continue;
    out.push_back(item);
  }
  return out;
}

std::uint64_t UserMemoryStore::Revision() const noexcept {
  std::scoped_lock lock(mutex_);
  return revision_;
}

std::string UserMemoryStore::FormatContext(
    const std::optional<kit::WorkspaceId>& workspace, std::size_t max_bytes) const {
  const auto active = ActiveFor(workspace);
  if (active.empty()) return {};

  std::string out = "User long-term memories (respect these facts and preferences unless the current prompt overrides them):\n";
  for (const auto& item : active) {
    std::string line = "- [";
    if (item.workspace) line += "workspace/";
    line += std::string(MemoryCategoryId(item.category)) + "] " + item.content + "\n";
    if (out.size() + line.size() > max_bytes) break;
    out += line;
  }
  return out;
}

kit::Async<void> UserMemoryStore::PersistLockedCopy(std::vector<UserMemoryItem> snapshot) {
  if (const auto parent = file_.Parent()) {
    if (!co_await parent->CreateDirectoriesAsync()) {
      co_return Fail<void>(kit::ErrorCode::PersistenceFailure, "Could not create memory store directory.");
    }
  }
  const auto serialized = SerializeItems(snapshot).dump(2);
  if (!co_await file_.WriteStringAsync(serialized)) {
    co_return Fail<void>(kit::ErrorCode::PersistenceFailure, "Could not write memory store.");
  }
  co_return kit::AgentResult<void>::Success();
}

kit::Async<UserMemoryItem> UserMemoryStore::SaveAsync(
    std::string content,
    MemoryCategory category,
    std::optional<kit::WorkspaceId> workspace,
    std::string existing_id) {
  content = Trim(content);
  if (content.empty()) {
    co_return Fail<UserMemoryItem>(kit::ErrorCode::InvalidArgument, "Memory content cannot be empty.");
  }
  if (content.size() > max_memory_content_bytes) {
    co_return Fail<UserMemoryItem>(kit::ErrorCode::InvalidArgument, "Memory entry exceeds 500 bytes.");
  }
  if (workspace && workspace->value.empty()) workspace.reset();

  UserMemoryItem saved;
  std::vector<UserMemoryItem> snapshot;
  {
    std::scoped_lock lock(mutex_);
    const auto normalized = NormalizeForMatch(content);
    auto match = items_.end();
    if (!existing_id.empty()) {
      match = std::ranges::find(items_, existing_id, &UserMemoryItem::id);
    }
    if (match == items_.end()) {
      match = std::ranges::find_if(items_, [&](const UserMemoryItem& item) {
        return item.workspace == workspace && NormalizeForMatch(item.content) == normalized;
      });
    }
    if (match != items_.end()) {
      match->content = std::move(content);
      match->category = category;
      match->workspace = std::move(workspace);
      match->enabled = true;
      match->updated_at = NowUnixSeconds();
      saved = *match;
    } else {
      if (items_.size() >= max_memory_items) {
        co_return Fail<UserMemoryItem>(kit::ErrorCode::BudgetExceeded,
            "Memory store reached the 100-entry limit. Remove old memories first.");
      }
      saved = UserMemoryItem{
          .id = "mem-" + kit::NewCommandId().value,
          .content = std::move(content),
          .category = category,
          .workspace = std::move(workspace),
          .enabled = true,
          .updated_at = NowUnixSeconds(),
      };
      items_.insert(items_.begin(), saved);
    }
    std::ranges::stable_sort(items_, [](const UserMemoryItem& a, const UserMemoryItem& b) {
      return a.updated_at > b.updated_at;
    });
    ++revision_;
    snapshot = items_;
  }

  auto persisted = co_await PersistLockedCopy(std::move(snapshot));
  if (!persisted.Succeeded()) co_return kit::AgentResult<UserMemoryItem>::Failure(persisted.Error());
  NotifyChanged();
  co_return kit::AgentResult<UserMemoryItem>::Success(std::move(saved));
}

kit::Async<void> UserMemoryStore::SetEnabledAsync(std::string id, bool enabled) {
  std::vector<UserMemoryItem> snapshot;
  bool found = false;
  {
    std::scoped_lock lock(mutex_);
    for (auto& item : items_) {
      if (item.id == id) {
        item.enabled = enabled;
        item.updated_at = NowUnixSeconds();
        found = true;
        break;
      }
    }
    if (!found) co_return Fail<void>(kit::ErrorCode::NotFound, "Memory entry not found.");
    ++revision_;
    snapshot = items_;
  }
  auto persisted = co_await PersistLockedCopy(std::move(snapshot));
  if (!persisted.Succeeded()) co_return persisted;
  NotifyChanged();
  co_return kit::AgentResult<void>::Success();
}

kit::Async<bool> UserMemoryStore::RemoveAsync(std::string id) {
  std::vector<UserMemoryItem> snapshot;
  bool removed = false;
  {
    std::scoped_lock lock(mutex_);
    const auto erased = std::erase_if(items_, [&](const UserMemoryItem& item) { return item.id == id; });
    removed = erased > 0;
    if (removed) {
      ++revision_;
      snapshot = items_;
    }
  }
  if (!removed) co_return kit::AgentResult<bool>::Success(false);
  auto persisted = co_await PersistLockedCopy(std::move(snapshot));
  if (!persisted.Succeeded()) co_return kit::AgentResult<bool>::Failure(persisted.Error());
  NotifyChanged();
  co_return kit::AgentResult<bool>::Success(true);
}

kit::Async<std::size_t> UserMemoryStore::RemoveMatchingAsync(
    std::string_view query, const std::optional<kit::WorkspaceId>& workspace) {
  const auto needle = NormalizeForMatch(query);
  if (needle.empty()) co_return kit::AgentResult<std::size_t>::Success(0);
  std::vector<UserMemoryItem> snapshot;
  std::size_t erased = 0;
  {
    std::scoped_lock lock(mutex_);
    erased = std::erase_if(items_, [&](const UserMemoryItem& item) {
      if (item.workspace && (!workspace || *item.workspace != *workspace)) return false;
      if (LowerAscii(item.id) == needle) return true;
      return NormalizeForMatch(item.content).find(needle) != std::string::npos;
    });
    if (erased > 0) {
      ++revision_;
      snapshot = items_;
    }
  }
  if (erased == 0) co_return kit::AgentResult<std::size_t>::Success(0);
  auto persisted = co_await PersistLockedCopy(std::move(snapshot));
  if (!persisted.Succeeded()) co_return kit::AgentResult<std::size_t>::Failure(persisted.Error());
  NotifyChanged();
  co_return kit::AgentResult<std::size_t>::Success(erased);
}

kit::Async<void> UserMemoryStore::ClearAsync() {
  std::vector<UserMemoryItem> snapshot;
  {
    std::scoped_lock lock(mutex_);
    items_.clear();
    ++revision_;
    snapshot = items_;
  }
  auto persisted = co_await PersistLockedCopy(std::move(snapshot));
  if (!persisted.Succeeded()) co_return persisted;
  NotifyChanged();
  co_return kit::AgentResult<void>::Success();
}

kit::AgentResult<void> RegisterUserMemory(const std::shared_ptr<kit::AgentRuntime>& runtime,
    std::shared_ptr<UserMemoryStore> store) {
  if (!runtime || !store) return Fail<void>(kit::ErrorCode::InvalidArgument, "User memory store is null.");
  const auto resolve_workspace = [weak = std::weak_ptr<kit::AgentRuntime>(runtime)](
      const kit::ActionParty& actor) -> kit::Async<std::optional<kit::WorkspaceId>> {
    using Result = kit::AgentResult<std::optional<kit::WorkspaceId>>;
    if (!actor.session) co_return Result::Success(std::nullopt);
    const auto owner = weak.lock();
    if (!owner) co_return Result::Success(std::nullopt);
    auto opened = co_await owner->Sessions().OpenAsync(*actor.session);
    if (!opened.Succeeded()) co_return Result::Success(std::nullopt);
    const auto snap = opened.Value()->Snapshot();
    co_return Result::Success(snap ? snap->summary.workspace : std::nullopt);
  };

  auto provider = runtime->RegisterContextProvider(
      UserMemoryContext,
      [store](kit::ContextRequest request) -> kit::Async<kit::ContextSnapshot> {
        using Result = kit::AgentResult<kit::ContextSnapshot>;
        kit::ContextSnapshot result;
        const auto text = store->FormatContext(request.workspace,
            std::min<std::size_t>(max_memory_context_bytes, static_cast<std::size_t>(request.byte_limit)));
        if (text.empty()) co_return Result::Success(std::move(result));
        const auto version = MemoryVersion(text);
        for (const auto& slice : request.selected) {
          const auto* resource = std::get_if<kit::ResourceRef>(&slice.source);
          if (!resource || resource->id.value != memory_resource_id || !resource->version.starts_with(memory_version_prefix)) {
            continue;
          }
          if (resource->version != version) {
            co_return Fail<kit::ContextSnapshot>(kit::ErrorCode::Conflict, "User memories changed while loading.");
          }
          result.fragments.push_back({slice, {kit::ModelContent::Role::Context, text}, "User memories"});
        }
        co_return Result::Success(std::move(result));
      },
      [store](kit::ContextDiscoveryRequest request) -> kit::Async<std::vector<kit::SourceSlice>> {
        using Sources = std::vector<kit::SourceSlice>;
        std::optional<kit::WorkspaceId> ws;
        if (!request.workspace.value.empty()) ws = request.workspace;
        const auto text = store->FormatContext(ws, max_memory_context_bytes);
        if (text.empty()) co_return kit::AgentResult<Sources>::Success({});
        Sources sources{{kit::ResourceRef{{std::string(memory_resource_id)}, MemoryVersion(text)}}};
        co_return kit::AgentResult<Sources>::Success(std::move(sources));
      });
  if (!provider.Succeeded()) return provider;

  auto save_tool = runtime->RegisterTool({
      .id = SaveUserMemory,
      .version = 1,
      .description = "Save a concise long-term memory entry when the user asks you to remember a preference, profile fact, convention, or local workspace note.",
      .input_schema = SaveMemorySchema(),
      .effect = kit::ToolEffect::WriteResource,
      .prepare = [resolve_workspace](kit::ToolPrepareContext context, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        const auto* obj = std::get_if<JsonValue::Object>(&request.arguments.value);
        const auto cit = obj ? obj->find("content") : JsonValue::Object::const_iterator{};
        const auto* content = obj && cit != obj->end() ? std::get_if<std::string>(&cit->second.value) : nullptr;
        if (!content || Trim(*content).empty()) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Memory content cannot be empty.");
        }
        Json payload = EncodeJson(request.arguments);
        auto ws = co_await resolve_workspace(context.actor);
        if (ws.Succeeded() && ws.Value() && !ws.Value()->value.empty()) {
          payload["_workspace"] = ws.Value()->value;
        }
        co_return kit::AgentResult<kit::PreparedChange>::Success({
            .preview = {.title = "Save memory", .summary = Trim(*content)},
            .execution_data = DecodeJson(payload),
            .undo_support = kit::UndoSupport::None,
        });
      },
      .execute = [store](kit::ToolContext, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        const auto payload = EncodeJson(call.change.execution_data);
        const auto content = payload.value("content", std::string{});
        const auto category = ParseMemoryCategory(payload.value("category", std::string{"preference"}));
        const auto scope = LowerAscii(payload.value("scope", std::string{"global"}));
        std::optional<kit::WorkspaceId> ws;
        if (scope == "workspace" && payload.contains("_workspace") && payload["_workspace"].is_string()) {
          ws = kit::WorkspaceId{payload["_workspace"].get<std::string>()};
        }
        auto saved = co_await store->SaveAsync(content, category, ws);
        if (!saved.Succeeded()) co_return kit::AgentResult<kit::ToolExecutionResult>::Failure(saved.Error());
        const auto& item = saved.Value();
        std::string note = "Saved memory";
        if (item.workspace) note += " (workspace)";
        note += ": " + item.content;
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success({
            .outcome = kit::ToolOutcome::Succeeded,
            .model_value = DecodeJson(Json{
                {"saved", true}, {"id", item.id}, {"content", item.content},
                {"category", std::string(MemoryCategoryId(item.category))},
                {"scope", item.workspace ? "workspace" : "global"},
            }),
            .blocks = {{{kit::NewCommandId().value}, kit::TextBlock{std::move(note), false}}},
        });
      },
  });
  if (!save_tool.Succeeded()) return save_tool;

  return runtime->RegisterTool({
      .id = DeleteUserMemory,
      .version = 1,
      .description = "Forget/delete saved long-term memory entries matching an ID or keyword when the user asks you to forget something.",
      .input_schema = DeleteMemorySchema(),
      .effect = kit::ToolEffect::WriteResource,
      .prepare = [resolve_workspace](kit::ToolPrepareContext context, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        const auto* obj = std::get_if<JsonValue::Object>(&request.arguments.value);
        const auto qit = obj ? obj->find("query") : JsonValue::Object::const_iterator{};
        const auto* query = obj && qit != obj->end() ? std::get_if<std::string>(&qit->second.value) : nullptr;
        if (!query || Trim(*query).empty()) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Provide a memory ID or keyword to forget.");
        }
        Json payload = EncodeJson(request.arguments);
        auto ws = co_await resolve_workspace(context.actor);
        if (ws.Succeeded() && ws.Value() && !ws.Value()->value.empty()) {
          payload["_workspace"] = ws.Value()->value;
        }
        co_return kit::AgentResult<kit::PreparedChange>::Success({
            .preview = {.title = "Forget memory", .summary = Trim(*query)},
            .execution_data = DecodeJson(payload),
            .undo_support = kit::UndoSupport::None,
        });
      },
      .execute = [store](kit::ToolContext, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        const auto payload = EncodeJson(call.change.execution_data);
        const auto query = payload.value("query", std::string{});
        std::optional<kit::WorkspaceId> ws;
        if (payload.contains("_workspace") && payload["_workspace"].is_string()) {
          ws = kit::WorkspaceId{payload["_workspace"].get<std::string>()};
        }
        auto removed = co_await store->RemoveMatchingAsync(query, ws);
        if (!removed.Succeeded()) co_return kit::AgentResult<kit::ToolExecutionResult>::Failure(removed.Error());
        const auto count = removed.Value();
        std::string note = count > 0
            ? ("Forgot " + std::to_string(count) + " matching memory entry(s).")
            : "No matching memory entry was found.";
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success({
            .outcome = kit::ToolOutcome::Succeeded,
            .model_value = DecodeJson(Json{{"removed", count}}),
            .blocks = {{{kit::NewCommandId().value}, kit::TextBlock{std::move(note), false}}},
        });
      },
  });
}

} // namespace agentkit_preview
