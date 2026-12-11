#pragma once

#include "local_files.h"
#include "preview_settings.h"

#include <huxerui/agentkit/web.h>

#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace agentkit_preview {

inline const huxerui::agentkit::ToolId RunPowerShell{"run_powershell"};
inline const huxerui::agentkit::ToolId WebSearch = huxerui::agentkit::WebSearchTool;
inline const huxerui::agentkit::ToolId WebFetch = huxerui::agentkit::WebFetchTool;

std::optional<huxerui::StringResource> HostToolLabel(const huxerui::agentkit::ToolId& id);

class WebSearchConfigHolder {
public:
  WebSearchConfigHolder(WebSearchSettings settings, std::string env_endpoint, std::string env_key);

  void Update(WebSearchSettings settings);
  bool Available() const;
  std::string_view ActiveProviderName() const;
  std::string ResolvedEndpoint() const;
  std::shared_ptr<huxerui::agentkit::WebSearchProvider> CreateProvider() const;

private:
  struct ResolvedConfig {
    WebSearchProviderKind provider = WebSearchProviderKind::Off;
    std::string endpoint;
    std::string key;
    bool valid = false;
  };

  ResolvedConfig ResolveLocked() const;

  mutable std::mutex mutex_;
  WebSearchSettings settings_;
  std::string env_endpoint_;
  std::string env_key_;
};

huxerui::agentkit::AgentResult<void> RegisterWebTools(const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime,
    std::shared_ptr<LocalFileAccess> access, std::shared_ptr<WebSearchConfigHolder> search);

#ifdef _WIN32
huxerui::agentkit::ToolResourceResolver HostToolResources(std::shared_ptr<CodeWorkspaces> workspaces,
    std::shared_ptr<LocalFileAccess> access);

huxerui::agentkit::AgentResult<void> RegisterHostTools(const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime,
    std::shared_ptr<LocalFileAccess> access, std::shared_ptr<WebSearchConfigHolder> search);
#endif

} // namespace agentkit_preview
