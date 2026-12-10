#pragma once

#include <huxerui/agentkit/mcp.h>
#include <huxerui/file.h>
#include <huxerui/state.h>

#include <map>

namespace agentkit_preview {

inline const huxerui::agentkit::ToolId ReadMcpContext{"read_mcp_context"};

#ifdef _WIN32
class McpStdio;
#endif

struct McpProgram {
  std::string executable;
  std::vector<std::string> arguments;
  std::string directory;
  bool operator==(const McpProgram&) const = default;
};

struct McpServer {
  std::string id;
  std::string name;
  std::string url;
  std::string token_reference;
  bool enabled = true;
  bool legacy = false;
  std::optional<McpProgram> program;
  std::string oauth_client_id;
  bool operator==(const McpServer&) const = default;
};

void ValidateMcpServer(const McpServer& server);

class McpConnections : public std::enable_shared_from_this<McpConnections> {
public:
  explicit McpConnections(huxerui::File directory);

  std::vector<huxerui::agentkit::ToolCatalogId> Register(
      const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime, const std::vector<McpServer>& servers);
  huxerui::Task<void> Start();
  huxerui::agentkit::Async<void> Refresh(std::string id);
  huxerui::agentkit::Async<void> Apply(const std::vector<McpServer>& servers);
  huxerui::agentkit::AgentResult<void> RegisterContextTool(huxerui::agentkit::AgentRuntime& runtime);
  bool HasEnabled() const;
#ifdef _WIN32
  huxerui::agentkit::Async<void> Authorize(std::string id);
#endif

  struct Status {
    std::size_t tools = 0;
    std::string error;
  };
  std::optional<Status> ConnectionStatus(const McpServer& server) const;

private:
  struct Connection;
  struct Entry {
    McpServer server;
    std::shared_ptr<Connection> connection;
    std::shared_ptr<huxerui::agentkit::McpToolCatalog> catalog;
    huxerui::State<Status> status;
  };

  huxerui::agentkit::Async<void> Refresh(std::string id, std::optional<huxerui::agentkit::JsonValue> notification);
#ifdef _WIN32
  static huxerui::Task<void> Watch(std::weak_ptr<McpConnections> owner, std::string id, std::weak_ptr<McpStdio> process);
  huxerui::agentkit::Async<void> Disconnect(const std::string& id);
#endif

  huxerui::File directory_;
  std::map<std::string, Entry, std::less<>> servers_;
};

} // namespace agentkit_preview
