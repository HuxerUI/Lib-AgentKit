#pragma once

#include "code_workspace.h"

namespace agentkit_preview {

huxerui::agentkit::Async<huxerui::agentkit::RunCompletion> RunCodeGoal(
    huxerui::agentkit::RunContext run, huxerui::agentkit::GoalRef goal,
    std::optional<huxerui::agentkit::RunCheckpoint> checkpoint, bool tests_configured,
    std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime, const CodeWorkspaces& workspaces, bool model_tools);

huxerui::agentkit::Async<huxerui::agentkit::VerificationResult> VerifyCodeGoal(
    std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime, const CodeWorkspaces& workspaces,
    huxerui::agentkit::VerificationRequest request);

} // namespace agentkit_preview
