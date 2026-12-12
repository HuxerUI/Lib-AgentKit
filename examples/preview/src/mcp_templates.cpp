#include "mcp_templates.h"

#include <algorithm>
#include <filesystem>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace agentkit_preview {
namespace {

std::string ResolveExecutablePath(std::string_view name, std::string_view fallback) {
#ifdef _WIN32
  std::wstring wide_name(name.begin(), name.end());
  wchar_t buffer[MAX_PATH]{};
  const DWORD len = SearchPathW(nullptr, wide_name.c_str(), nullptr, MAX_PATH, buffer, nullptr);
  if (len > 0 && len < MAX_PATH) {
    const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, buffer, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (utf8_len > 0) {
      std::string out(static_cast<std::size_t>(utf8_len), '\0');
      WideCharToMultiByte(CP_UTF8, 0, buffer, static_cast<int>(len), out.data(), utf8_len, nullptr, nullptr);
      return out;
    }
  }
#endif
  static_cast<void>(name);
  return std::string(fallback);
}

std::string DefaultDirectoryForTemplate(std::string_view workspace_dir) {
  if (!workspace_dir.empty()) {
    std::error_code ec;
    const auto p = std::filesystem::u8path(workspace_dir);
    if (p.is_absolute()) return std::string(workspace_dir);
  }
#ifdef _WIN32
  return "C:\\Users\\Public\\Documents";
#else
  return "/tmp";
#endif
}

} // namespace

const std::vector<McpServerTemplate>& BuiltinMcpTemplates() {
  static const std::vector<McpServerTemplate> templates{
      {
          .id = "github-http",
          .name = "GitHub",
          .category = "Developer",
          .description = "Issues, pull requests, repositories, and code search via GitHub MCP.",
          .stdio = false,
          .setup_hint = "Set GITHUB_PERSONAL_ACCESS_TOKEN in your environment.",
      },
      {
          .id = "linear-http",
          .name = "Linear",
          .category = "Productivity",
          .description = "Read and manage Linear issues, projects, and cycles.",
          .stdio = false,
          .setup_hint = "Set LINEAR_API_KEY in your environment.",
      },
      {
          .id = "notion-http",
          .name = "Notion",
          .category = "Knowledge",
          .description = "Search and read Notion pages and databases.",
          .stdio = false,
          .setup_hint = "Set NOTION_TOKEN in your environment.",
      },
      {
          .id = "local-http",
          .name = "Local HTTP MCP",
          .category = "Custom",
          .description = "Connect to a self-hosted Streamable HTTP MCP server on localhost.",
          .stdio = false,
          .setup_hint = "Adjust port/path to match your local MCP endpoint.",
      },
#ifdef _WIN32
      {
          .id = "filesystem-stdio",
          .name = "Filesystem (stdio)",
          .category = "Local",
          .description = "Expose an authorized folder through the official Filesystem MCP server.",
          .stdio = true,
          .setup_hint = "Requires Node.js (npx). Replace the folder argument as needed.",
      },
      {
          .id = "sqlite-stdio",
          .name = "SQLite (stdio)",
          .category = "Database",
          .description = "Run read-only SQL queries and schema inspection against a local SQLite database.",
          .stdio = true,
          .setup_hint = "Requires uv (uvx). Point --db-path to your .sqlite3/.db file.",
      },
      {
          .id = "postgres-stdio",
          .name = "PostgreSQL (stdio)",
          .category = "Database",
          .description = "Inspect schemas and query a PostgreSQL database (read-only recommended).",
          .stdio = true,
          .setup_hint = "Requires Node.js (npx). Replace the PostgreSQL connection URI.",
      },
      {
          .id = "fetch-stdio",
          .name = "Fetch (stdio)",
          .category = "Web",
          .description = "Fetch and convert web pages to Markdown via the official Fetch MCP server.",
          .stdio = true,
          .setup_hint = "Requires uv (uvx). Ready to run with no API key.",
      },
#endif
  };
  return templates;
}

McpServer InstantiateMcpTemplate(std::string_view template_id, std::string server_id,
                                 std::string_view default_workspace_dir) {
  McpServer server{.id = std::move(server_id), .enabled = true};
  if (template_id == "github-http") {
    server.name = "GitHub";
    server.url = "https://api.githubcopilot.com/mcp/";
    server.token_reference = "${GITHUB_PERSONAL_ACCESS_TOKEN}";
    return server;
  }
  if (template_id == "linear-http") {
    server.name = "Linear";
    server.url = "https://mcp.linear.app/mcp";
    server.token_reference = "${LINEAR_API_KEY}";
    return server;
  }
  if (template_id == "notion-http") {
    server.name = "Notion";
    server.url = "https://mcp.notion.com/mcp";
    server.token_reference = "${NOTION_TOKEN}";
    return server;
  }
  if (template_id == "local-http") {
    server.name = "Local HTTP MCP";
    server.url = "http://127.0.0.1:3000/mcp";
    return server;
  }
  if (template_id == "filesystem-stdio") {
    server.name = "Filesystem";
    server.program = McpProgram{
        .executable = ResolveExecutablePath("npx.cmd", "C:\\Program Files\\nodejs\\npx.cmd"),
        .arguments = {"-y", "@modelcontextprotocol/server-filesystem",
                      DefaultDirectoryForTemplate(default_workspace_dir)},
    };
    return server;
  }
  if (template_id == "sqlite-stdio") {
    server.name = "SQLite";
    server.program = McpProgram{
        .executable = ResolveExecutablePath("uvx.exe", "C:\\Users\\Public\\uvx.exe"),
        .arguments = {"mcp-server-sqlite", "--db-path",
                      DefaultDirectoryForTemplate(default_workspace_dir) + "\\data.sqlite3"},
    };
    return server;
  }
  if (template_id == "postgres-stdio") {
    server.name = "PostgreSQL";
    server.program = McpProgram{
        .executable = ResolveExecutablePath("npx.cmd", "C:\\Program Files\\nodejs\\npx.cmd"),
        .arguments = {"-y", "@modelcontextprotocol/server-postgres", "postgresql://localhost/postgres"},
    };
    return server;
  }
  if (template_id == "fetch-stdio") {
    server.name = "Fetch";
    server.program = McpProgram{
        .executable = ResolveExecutablePath("uvx.exe", "C:\\Users\\Public\\uvx.exe"),
        .arguments = {"mcp-server-fetch"},
    };
    return server;
  }
  server.name = "Custom MCP";
  server.url = "https://example.com/mcp";
  return server;
}

} // namespace agentkit_preview
