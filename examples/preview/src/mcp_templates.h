#pragma once

#include "mcp_connections.h"

#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

struct McpServerTemplate {
  std::string_view id;
  std::string_view name;
  std::string_view category;
  std::string_view description;
  bool stdio = false;
  std::string_view setup_hint;
};

const std::vector<McpServerTemplate>& BuiltinMcpTemplates();

McpServer InstantiateMcpTemplate(std::string_view template_id, std::string server_id,
                                 std::string_view default_workspace_dir = {});

} // namespace agentkit_preview
