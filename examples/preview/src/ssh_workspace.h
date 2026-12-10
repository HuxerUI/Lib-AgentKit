#pragma once

#include "code_workspace.h"
#include "preview_json.h"

#include <huxerui/resource.h>

namespace agentkit_preview {

#ifdef _WIN32

class LocalFileAccess;

inline const huxerui::agentkit::ToolId EditSshFile{"ssh_edit_file"};
inline const huxerui::agentkit::ToolId RunSshCommand{"ssh_run_command"};

struct SshDirectory {
  SshWorkspace workspace;
  std::vector<std::string> children;
};

std::vector<std::string> SshHostAliases();
bool IsSshWorkspaceMutation(const huxerui::agentkit::ToolId& id);
std::optional<huxerui::StringResource> SshWorkspaceToolLabel(const huxerui::agentkit::ToolId& id);
std::string_view SshWorkspaceProtocol();
huxerui::agentkit::Async<SshDirectory> BrowseSshDirectory(std::string host, std::string root);
huxerui::agentkit::AgentResult<nlohmann::json> RequestSshWorkspace(
    const SshWorkspace& workspace, nlohmann::json request, std::stop_token stop,
    const std::function<bool()>& access_changed = {});
huxerui::agentkit::Async<nlohmann::json> ReadSshWorkspace(SshWorkspace workspace, nlohmann::json request, std::stop_token stop);
huxerui::agentkit::Async<std::vector<huxerui::agentkit::ResourceAccess>> ResolveSshWorkspaceRead(
    const CodeWorkspace& workspace, huxerui::agentkit::ToolInvocation invocation);
bool IsSshWorkspaceResource(const huxerui::agentkit::ResourceId& resource);
huxerui::agentkit::Async<huxerui::agentkit::ToolExecutionResult> ExecuteSshWorkspaceRead(
    const CodeWorkspaces& workspaces, std::vector<huxerui::agentkit::ResourceAccess> grants,
    const huxerui::agentkit::ToolId& tool, const huxerui::agentkit::JsonValue& arguments, std::stop_token stop);
huxerui::agentkit::ToolResourceResolver SshWorkspaceResources(std::shared_ptr<CodeWorkspaces> workspaces);
huxerui::agentkit::AgentResult<void> RegisterSshWorkspaceTools(huxerui::agentkit::AgentRuntime& runtime,
    std::shared_ptr<CodeWorkspaces> workspaces, huxerui::File evidence, std::shared_ptr<LocalFileAccess> access);
huxerui::agentkit::Async<huxerui::agentkit::ToolExecutionResult> ReadSshToolReceipt(huxerui::File evidence,
    huxerui::agentkit::ToolCallId call, std::optional<huxerui::agentkit::WorkspaceId> workspace);

#endif

} // namespace agentkit_preview
