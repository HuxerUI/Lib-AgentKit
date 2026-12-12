#pragma once

#include "code_workspace.h"
#include "command_allowlist.h"

#include <huxerui/resource.h>

#include <atomic>

namespace agentkit_preview {

enum class PermissionMode { Ask, AutoReview, FullAccess };

struct LocalFilePermissions {
  PermissionMode mode = PermissionMode::Ask;
  std::vector<std::string> directories;
  CommandAllowlistSettings command_allowlist;
  std::string revision = "default";

  bool operator==(const LocalFilePermissions&) const = default;
};

class LocalFileAccess {
public:
  explicit LocalFileAccess(huxerui::File temporary_directory);

  void Apply(LocalFilePermissions permissions);

  std::shared_ptr<const LocalFilePermissions> Current() const;

  void SetDirectoryPicker(std::weak_ptr<huxerui::FilePicker> picker);

  std::shared_ptr<huxerui::FilePicker> DirectoryPicker() const;

  bool NeedsApproval(const huxerui::agentkit::ToolInvocation& invocation, const LocalFilePermissions& permissions,
      const std::optional<huxerui::File>& workspace) const;

  huxerui::File TaskDirectory(const huxerui::agentkit::RunId& run) const;

  huxerui::agentkit::AgentResult<std::string> ResolveTaskDirectory(const huxerui::agentkit::RunId& run) const;

private:
  huxerui::File task_files_;
  std::weak_ptr<huxerui::FilePicker> picker_;
  std::atomic<std::shared_ptr<const LocalFilePermissions>> current_{std::make_shared<const LocalFilePermissions>()};
};

bool IsLocalFileTool(const huxerui::agentkit::ToolId& id);

std::optional<huxerui::StringResource> LocalFileToolLabel(const huxerui::agentkit::ToolId& id);

std::vector<huxerui::agentkit::ToolId> LocalFileTools();

huxerui::agentkit::AgentResult<std::string> LocalDirectory(const huxerui::File& directory);

bool MatchesLocalFileVersion(const huxerui::File& file, std::string_view expected);

bool CanVerifyLocalFileResult(const huxerui::agentkit::ToolCallSnapshot& call);

huxerui::agentkit::Async<huxerui::agentkit::ToolExecutionResult> VerifyLocalFileResult(
    huxerui::agentkit::ToolCallSnapshot call, std::string evidence);

huxerui::agentkit::ToolResourceResolver LocalFileResources(std::shared_ptr<CodeWorkspaces> workspaces);

bool IsLocalPageArtifact(const huxerui::agentkit::ArtifactRef& artifact);

bool HasLocalPagePublication(const huxerui::agentkit::Message& output);

std::optional<huxerui::agentkit::ResourceRef> LocalPageOutput(const huxerui::agentkit::ToolCallSnapshot& call);

huxerui::agentkit::ArtifactStore WithLocalPages(huxerui::agentkit::ArtifactStore store, huxerui::File pages);

huxerui::agentkit::AgentResult<huxerui::File> ResolveLocalPage(huxerui::File pages,
    std::optional<huxerui::agentkit::ArtifactPreview> artifact, std::optional<huxerui::agentkit::ResourceRef> legacy);

huxerui::agentkit::AgentResult<void> RegisterLocalFileTools(
    const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime, std::shared_ptr<LocalFileAccess> access, huxerui::File pages);

} // namespace agentkit_preview
