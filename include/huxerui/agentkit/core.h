#pragma once

/// @file
/// @brief Headless convenience entry point for HuxerUI::AgentKitRuntime (no View dependencies).
/// Include `huxerui/agentkit/core.h` and link `HuxerUI::AgentKitRuntime` to run agents, models,
/// tools, MCP catalogs, and web search/fetch without pulling in UI views.

#include <huxerui/agentkit/runtime.h>
#include <huxerui/agentkit/providers.h>
#include <huxerui/agentkit/mcp.h>
#include <huxerui/agentkit/web.h>
