#pragma once

#include "code_workspace.h"

namespace agentkit_preview {

inline const huxerui::agentkit::ContextProviderId ProjectInstructionsContext{"ganwork.project-instructions"};

huxerui::agentkit::AgentResult<void> RegisterProjectInstructions(huxerui::agentkit::AgentRuntime& runtime,
    std::shared_ptr<CodeWorkspaces> workspaces);

} // namespace agentkit_preview
