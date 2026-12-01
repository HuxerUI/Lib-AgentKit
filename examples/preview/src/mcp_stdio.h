#pragma once

#ifdef _WIN32

#include <huxerui/agentkit/mcp.h>
#include <nlohmann/json.hpp>

namespace agentkit_preview {

struct McpProgram;

class McpStdio {
public:
  static huxerui::agentkit::AgentResult<std::shared_ptr<McpStdio>> Start(const McpProgram& program);
  ~McpStdio();

  huxerui::agentkit::Async<nlohmann::json> Exchange(nlohmann::json message, std::stop_token stop);
  huxerui::agentkit::Async<void> Subscribe(nlohmann::json metadata, std::stop_token stop);
  huxerui::Task<void> Poll();
  std::optional<nlohmann::json> TakeListChange();
  const std::string& Error() const;
  void Stop();

private:
  struct Process;
  explicit McpStdio(std::unique_ptr<Process> process);
  std::unique_ptr<Process> process_;
};

} // namespace agentkit_preview

#endif
