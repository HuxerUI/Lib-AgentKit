#pragma once

#include "design.h"

#include <huxerui/agentkit/runtime.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

enum class DesignCodeTarget {
  HuxerUICpp,
  ReactTsx,
};

struct DesignToCodeRequest {
  huxerui::agentkit::WorkspaceId workspace;
  std::string output_path;
  DesignCodeTarget target = DesignCodeTarget::HuxerUICpp;
  std::string notes;
  std::optional<huxerui::agentkit::ArtifactRef> design_artifact;
};

struct DesignCodeWorkspaceOption {
  huxerui::agentkit::WorkspaceId id;
  std::string label;
  std::string path;
  bool operator==(const DesignCodeWorkspaceOption&) const = default;
};

struct DesignCodeHandoff {
  std::function<std::vector<DesignCodeWorkspaceOption>()> list_workspaces;
  std::function<bool()> code_available;
  std::function<huxerui::agentkit::Async<std::optional<DesignCodeWorkspaceOption>>()> open_workspace_folder;
  std::function<huxerui::agentkit::Async<huxerui::agentkit::SessionId>(
      const DesignBoard& board, DesignToCodeRequest request)> start_code_session;

  [[nodiscard]] bool Available() const noexcept {
    return static_cast<bool>(list_workspaces) && static_cast<bool>(start_code_session);
  }
};

[[nodiscard]] std::string SuggestDesignComponentName(std::string_view title);
[[nodiscard]] std::string SuggestDesignCodePath(std::string_view title, DesignCodeTarget target);
[[nodiscard]] std::string BuildDesignHuxerUIScaffold(const DesignBoard& board, std::string_view component_name = {});
[[nodiscard]] std::string BuildDesignToCodePrompt(const DesignBoard& board, const DesignToCodeRequest& request);

} // namespace agentkit_preview
