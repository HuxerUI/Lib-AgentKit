#pragma once

#ifdef _WIN32
#include <huxerui/agentkit/mcp.h>
#include <huxerui/http.h>

namespace agentkit_preview {

struct McpHttpRequest {
  std::string url;
  huxerui::HttpMethod method = huxerui::HttpMethod::Get;
  std::vector<huxerui::HttpHeader> headers{};
  huxerui::Bytes body{};
  std::optional<std::chrono::milliseconds> timeout{};
};

struct McpHttpResponse {
  unsigned status = 0;
  std::string content_type;
  std::string challenge;
  std::string session;
  std::string body;
};

// Uses WinHTTP without redirects, cookies or automatic credential negotiation.
huxerui::agentkit::AgentResult<McpHttpResponse> McpHttpExchange(
    McpHttpRequest request, std::string rpc_id, std::stop_token stop);

bool OpenMcpBrowser(const std::string& url);

// Runs browser authorization on a worker and returns an in-memory bearer token.
huxerui::agentkit::AgentResult<std::string> AuthorizeMcp(
    std::string resource, std::string client_id, std::string challenge, std::stop_token stop,
    std::function<bool(const std::string&)> open_browser);

} // namespace agentkit_preview
#endif
