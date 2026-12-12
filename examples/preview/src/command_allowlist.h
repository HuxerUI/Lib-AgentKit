#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

struct CommandAllowlistSettings {
  bool allow_readonly_git = true;
  bool allow_build_and_test = false;
  std::vector<std::string> custom_prefixes;

  bool operator==(const CommandAllowlistSettings&) const = default;
};

// Returns true only when `command` is a single non-chained, non-redirected command
// that matches an enabled safe preset or user-configured prefix.
[[nodiscard]] bool IsSafeAllowlistedCommand(
    std::string_view command,
    const CommandAllowlistSettings& settings);

// Sanitizes user-supplied custom command prefixes (trims, drops empty/unsafe entries, caps count).
[[nodiscard]] std::vector<std::string> NormalizeAllowlistPrefixes(
    const std::vector<std::string>& raw_prefixes);

} // namespace agentkit_preview
