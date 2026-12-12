#include "command_allowlist.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>

namespace agentkit_preview {
namespace {

constexpr std::size_t kMaxCustomPrefixes = 32;
constexpr std::size_t kMaxPrefixLength = 128;

std::string Trim(std::string_view text) {
  std::size_t first = 0;
  while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
  std::size_t last = text.size();
  while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
  return std::string(text.substr(first, last - first));
}

std::string LowerAscii(std::string_view text) {
  std::string out(text);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

bool ContainsShellMetacharacters(std::string_view cmd) {
  for (std::size_t i = 0; i < cmd.size(); ++i) {
    const char ch = cmd[i];
    if (ch == '\0' || ch == '\n' || ch == '\r' || ch == ';' || ch == '|' ||
        ch == '&' || ch == '>' || ch == '<' || ch == '`') {
      return true;
    }
    if (ch == '$' && i + 1 < cmd.size() && (cmd[i + 1] == '(' || cmd[i + 1] == '{')) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> SplitWhitespaceTokens(std::string_view text) {
  std::vector<std::string> tokens;
  std::string current;
  for (char ch : text) {
    if (std::isspace(static_cast<unsigned char>(ch))) {
      if (!current.empty()) {
        tokens.push_back(std::move(current));
        current.clear();
      }
    } else {
      current.push_back(ch);
    }
  }
  if (!current.empty()) tokens.push_back(std::move(current));
  return tokens;
}

bool ContainsDangerousKeyword(const std::vector<std::string>& lower_tokens) {
  static const std::set<std::string_view> banned_any{
      "iex", "invoke-expression", "invoke-webrequest", "iwr", "irm", "invoke-restmethod",
      "remove-item", "del", "erase", "rmdir", "rd", "format-volume", "set-content", "out-file",
      "-enc", "-encodedcommand", "-e", "--exec", "-exec",
  };
  for (const auto& tok : lower_tokens) {
    if (banned_any.contains(tok)) return true;
  }
  return false;
}

bool MatchesPrefixAtWordBoundary(std::string_view lower_cmd, std::string_view lower_prefix) {
  if (lower_prefix.empty() || lower_cmd.size() < lower_prefix.size()) return false;
  if (!lower_cmd.starts_with(lower_prefix)) return false;
  return lower_cmd.size() == lower_prefix.size() ||
      std::isspace(static_cast<unsigned char>(lower_cmd[lower_prefix.size()]));
}

bool IsReadOnlyGitCommand(const std::vector<std::string>& lower_tokens) {
  if (lower_tokens.size() < 2 || lower_tokens[0] != "git") return false;
  // Allow optional "-C <dir>" before subcommand.
  std::size_t idx = 1;
  while (idx + 1 < lower_tokens.size() && lower_tokens[idx] == "-c") {
    // Reject lowercase "-c key=val" (could set core.sshCommand / fsmonitor).
    return false;
  }
  if (idx + 1 < lower_tokens.size() && lower_tokens[idx] == "-c") return false;
  // Note: lower_tokens converted "-C" to "-c"; check raw tokens separately if needed.
  const std::string_view sub = lower_tokens[idx];
  if (sub == "status" || sub == "diff" || sub == "log" || sub == "show" ||
      sub == "rev-parse" || sub == "ls-files" || sub == "describe" || sub == "shortlog") {
    for (std::size_t i = idx + 1; i < lower_tokens.size(); ++i) {
      if (lower_tokens[i].starts_with("--output")) return false;
    }
    return true;
  }
  if (sub == "branch") {
    for (std::size_t i = idx + 1; i < lower_tokens.size(); ++i) {
      const std::string_view arg = lower_tokens[i];
      if (arg == "-d" || arg == "-m" || arg == "-c" || arg == "-f" ||
          arg == "--delete" || arg == "--move" || arg == "--copy" || arg == "--force" ||
          arg == "--set-upstream-to" || arg == "--unset-upstream") {
        return false;
      }
      if (!arg.starts_with('-')) return false; // creating a branch requires a name arg
    }
    return true;
  }
  if (sub == "remote") {
    return idx + 1 == lower_tokens.size() ||
        (idx + 2 == lower_tokens.size() && (lower_tokens[idx + 1] == "-v" || lower_tokens[idx + 1] == "--verbose"));
  }
  return false;
}

bool IsSafeBuildOrTestCommand(std::string_view lower_cmd) {
  static constexpr std::array<std::string_view, 13> prefixes{{
      "ctest",
      "cmake --build",
      "cargo test",
      "cargo check",
      "cargo build",
      "pytest",
      "go test",
      "npm test",
      "pnpm test",
      "yarn test",
      "dotnet test",
      "dotnet build",
      "ninja",
  }};
  for (const auto prefix : prefixes) {
    if (MatchesPrefixAtWordBoundary(lower_cmd, prefix)) return true;
  }
  return false;
}

} // namespace

std::vector<std::string> NormalizeAllowlistPrefixes(const std::vector<std::string>& raw_prefixes) {
  std::vector<std::string> out;
  std::set<std::string> seen;
  for (const auto& entry : raw_prefixes) {
    auto cleaned = Trim(entry);
    if (cleaned.empty() || cleaned.size() > kMaxPrefixLength) continue;
    if (ContainsShellMetacharacters(cleaned)) continue;
    std::vector<std::string> lower_tokens;
    for (const auto& tok : SplitWhitespaceTokens(cleaned)) lower_tokens.push_back(LowerAscii(tok));
    if (lower_tokens.empty() || ContainsDangerousKeyword(lower_tokens)) continue;
    const auto lower = LowerAscii(cleaned);
    if (seen.insert(lower).second) {
      out.push_back(std::move(cleaned));
      if (out.size() >= kMaxCustomPrefixes) break;
    }
  }
  return out;
}

bool IsSafeAllowlistedCommand(std::string_view command, const CommandAllowlistSettings& settings) {
  const auto trimmed = Trim(command);
  if (trimmed.empty() || trimmed.size() > 2048) return false;
  if (ContainsShellMetacharacters(trimmed)) return false;

  const auto raw_tokens = SplitWhitespaceTokens(trimmed);
  if (raw_tokens.empty()) return false;

  // Handle "git -C <path> <subcommand>" safely (uppercase -C only, never lowercase -c).
  std::vector<std::string> normalized_tokens;
  normalized_tokens.reserve(raw_tokens.size());
  for (std::size_t i = 0; i < raw_tokens.size(); ++i) {
    if (i == 1 && raw_tokens[0] == "git" && raw_tokens[1] == "-C" && i + 2 < raw_tokens.size()) {
      ++i; // skip "-C" and its directory argument for subcommand matching
      continue;
    }
    normalized_tokens.push_back(LowerAscii(raw_tokens[i]));
  }
  if (ContainsDangerousKeyword(normalized_tokens)) return false;

  if (settings.allow_readonly_git && IsReadOnlyGitCommand(normalized_tokens)) return true;

  const auto lower_cmd = LowerAscii(trimmed);
  if (settings.allow_build_and_test && IsSafeBuildOrTestCommand(lower_cmd)) return true;

  for (const auto& prefix : settings.custom_prefixes) {
    const auto cleaned = Trim(prefix);
    if (cleaned.empty() || ContainsShellMetacharacters(cleaned)) continue;
    if (MatchesPrefixAtWordBoundary(lower_cmd, LowerAscii(cleaned))) return true;
  }
  return false;
}

} // namespace agentkit_preview
