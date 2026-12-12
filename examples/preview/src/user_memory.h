#pragma once

#include <huxerui/agentkit/runtime.h>
#include <huxerui/file.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

inline const huxerui::agentkit::ContextProviderId UserMemoryContext{"ganwork.user-memory"};
inline const huxerui::agentkit::ToolId SaveUserMemory{"save_memory"};
inline const huxerui::agentkit::ToolId DeleteUserMemory{"delete_memory"};

enum class MemoryCategory {
  Preference,
  Profile,
  Project,
  Convention,
};

struct UserMemoryItem {
  std::string id;
  std::string content;
  MemoryCategory category = MemoryCategory::Preference;
  std::optional<huxerui::agentkit::WorkspaceId> workspace;
  bool enabled = true;
  std::int64_t updated_at = 0;

  bool operator==(const UserMemoryItem&) const = default;
};

[[nodiscard]] std::string_view MemoryCategoryId(MemoryCategory category) noexcept;
[[nodiscard]] MemoryCategory ParseMemoryCategory(std::string_view text) noexcept;

class UserMemoryStore final : public std::enable_shared_from_this<UserMemoryStore> {
public:
  explicit UserMemoryStore(huxerui::File file);

  void SetOnChanged(std::function<void()> callback);

  [[nodiscard]] huxerui::agentkit::Async<void> LoadAsync();
  [[nodiscard]] huxerui::agentkit::AgentResult<void> LoadSync();

  [[nodiscard]] std::vector<UserMemoryItem> List() const;
  [[nodiscard]] std::vector<UserMemoryItem> ActiveFor(
      const std::optional<huxerui::agentkit::WorkspaceId>& workspace) const;
  [[nodiscard]] std::uint64_t Revision() const noexcept;

  [[nodiscard]] std::string FormatContext(
      const std::optional<huxerui::agentkit::WorkspaceId>& workspace,
      std::size_t max_bytes = 3072) const;

  [[nodiscard]] huxerui::agentkit::Async<UserMemoryItem> SaveAsync(
      std::string content,
      MemoryCategory category = MemoryCategory::Preference,
      std::optional<huxerui::agentkit::WorkspaceId> workspace = {},
      std::string existing_id = {});

  [[nodiscard]] huxerui::agentkit::Async<void> SetEnabledAsync(std::string id, bool enabled);
  [[nodiscard]] huxerui::agentkit::Async<bool> RemoveAsync(std::string id);
  [[nodiscard]] huxerui::agentkit::Async<std::size_t> RemoveMatchingAsync(
      std::string_view query,
      const std::optional<huxerui::agentkit::WorkspaceId>& workspace = {});
  [[nodiscard]] huxerui::agentkit::Async<void> ClearAsync();

private:
  huxerui::agentkit::Async<void> PersistLockedCopy(std::vector<UserMemoryItem> snapshot);
  void NotifyChanged() const;

  huxerui::File file_;
  mutable std::mutex mutex_;
  std::vector<UserMemoryItem> items_;
  std::uint64_t revision_ = 0;
  std::function<void()> on_changed_;
};

[[nodiscard]] huxerui::agentkit::AgentResult<void> RegisterUserMemory(
    const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime,
    std::shared_ptr<UserMemoryStore> store);

} // namespace agentkit_preview
