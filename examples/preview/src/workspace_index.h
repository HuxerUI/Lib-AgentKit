#pragma once

#include "code_workspace.h"

#include <huxerui/agentkit/runtime.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

inline const huxerui::agentkit::ContextProviderId WorkspaceIndexContext{"ganwork.workspace-index"};
inline const huxerui::agentkit::ToolId LookupWorkspaceIndex{"lookup_workspace_index"};

struct IndexedSymbol {
  std::string name;
  std::string kind;
  std::string path;
  std::size_t line = 0;
};

struct IndexedFile {
  std::string path;
  std::string extension;
  std::uint64_t size_bytes = 0;
  std::int64_t mtime_ticks = 0;
  std::vector<IndexedSymbol> symbols;
};

struct WorkspaceLookupResult {
  std::vector<std::string> files;
  std::vector<IndexedSymbol> symbols;
  std::size_t total_indexed_files = 0;
  std::size_t total_indexed_symbols = 0;
};

class WorkspaceIndexCache final {
public:
  struct WorkspaceSnapshot {
    std::filesystem::path root;
    std::map<std::string, IndexedFile> files;
    std::string overview;
    std::string version;
    std::size_t total_symbols = 0;
    bool truncated = false;
  };

  WorkspaceSnapshot RefreshSync(const huxerui::agentkit::WorkspaceId& id,
      const std::filesystem::path& root, std::stop_token stop = {});

  WorkspaceLookupResult QuerySync(const huxerui::agentkit::WorkspaceId& id,
      const std::filesystem::path& root,
      std::string_view query,
      std::string_view kind = "all",
      std::size_t limit = 25,
      std::stop_token stop = {});

  void InvalidateFile(const huxerui::agentkit::WorkspaceId& id, std::string_view relative_path);
  void ClearWorkspace(const huxerui::agentkit::WorkspaceId& id);

private:
  std::mutex mutex_;
  std::map<huxerui::agentkit::WorkspaceId, WorkspaceSnapshot> cache_;
};

[[nodiscard]] huxerui::agentkit::AgentResult<void> RegisterWorkspaceIndex(
    const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime,
    std::shared_ptr<CodeWorkspaces> workspaces,
    std::shared_ptr<WorkspaceIndexCache> cache);

} // namespace agentkit_preview
