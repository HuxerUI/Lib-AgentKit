#include "project_instructions.h"
#include "ssh_workspace.h"

#include "../../../support/third_party/picosha2.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <set>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
namespace fs = std::filesystem;
using Sources = std::vector<kit::SourceSlice>;

constexpr std::string_view filename = "AGENTS.md";
constexpr std::string_view version_prefix = "ganwork-project-instructions:";
constexpr std::size_t file_limit = 16 * 1024;
constexpr std::size_t context_limit = 32 * 1024;
constexpr std::size_t target_limit = 64;

constexpr std::string_view ssh_rule_version = "ganwork-ssh-instructions:";

struct ProjectRule {
  kit::ResourceId id;
  std::string path;
  std::string text;
};

using Rules = std::vector<ProjectRule>;
using RuleResult = kit::AgentResult<Rules>;

std::string Utf8(const fs::path& path) {
  const auto text = path.generic_u8string();
  return {text.begin(), text.end()};
}

std::optional<fs::path> WithinWorkspace(const fs::path& root, const fs::path& path) {
  auto relative = (root / path).lexically_normal().lexically_relative(root);
  if (relative.empty() || *relative.begin() == "..") return std::nullopt;
  return relative;
}

std::optional<std::string> ReadRules(const fs::path& path) {
  std::error_code error;
  if (!fs::is_regular_file(path, error)) return std::nullopt;
  std::ifstream input(path, std::ios::binary);
  std::string bytes(file_limit + 1, '\0');
  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  if (!input.eof() || input.bad() || input.gcount() == 0) return std::nullopt;
  bytes.resize(static_cast<std::size_t>(input.gcount()));
  return bytes;
}

std::string Version(const CodeWorkspace& workspace, std::string_view text) {
  return std::string(workspace.ssh ? ssh_rule_version : version_prefix) + picosha2::hash256_hex_string(text.begin(), text.end());
}

void AddToolPaths(const kit::JsonValue& item, std::vector<std::string>& paths, bool accept_string = false) {
  if (paths.size() >= target_limit) return;
  if (const auto* object = std::get_if<kit::JsonValue::Object>(&item.value)) {
    constexpr std::array<std::string_view, 9> keys{"path", "paths", "files", "directory", "working_directory",
        "changes", "destination", "from", "to"};
    for (const auto key : keys) {
      const auto found = object->find(std::string(key));
      if (found != object->end()) AddToolPaths(found->second, paths, true);
    }
  } else if (const auto* array = std::get_if<kit::JsonValue::Array>(&item.value)) {
    for (const auto& value : *array) AddToolPaths(value, paths, accept_string);
  } else if (const auto* path = std::get_if<std::string>(&item.value); accept_string && path && path->size() <= 1024) {
    paths.push_back(*path);
  }
}

std::vector<std::string> TargetPaths(const kit::ContextDiscoveryRequest& request) {
  std::vector<std::string> paths;
  constexpr std::string_view separators = " \t\r\n,;()[]{}<>\"'`";
  for (auto rest = request.input; !rest.empty() && paths.size() < target_limit;) {
    const auto first = rest.find_first_not_of(separators);
    if (first == std::string_view::npos) break;
    const auto last = rest.find_first_of(separators, first);
    auto part = rest.substr(first, last == std::string_view::npos ? last : last - first);
    if (first && rest[first - 1] == '`') {
      const auto close = rest.find('`', first);
      if (close != std::string_view::npos) {
        part = rest.substr(first, close - first);
        rest.remove_prefix(close + 1);
        if (part.size() <= 1024) paths.emplace_back(part);
        continue;
      }
    }
    if (part.size() <= 1024 && part.find_first_of("/\\") != std::string_view::npos) paths.emplace_back(part);
    if (last == std::string_view::npos) break;
    rest.remove_prefix(last + 1);
  }
  for (auto item = request.items.rbegin(); item != request.items.rend() && paths.size() < target_limit; ++item) {
    if (const auto* call = std::get_if<kit::ModelToolCall>(&*item)) AddToolPaths(call->arguments, paths);
  }
  return paths;
}

std::vector<std::string> LocalRulePaths(const CodeWorkspace& workspace, const std::vector<std::string>& paths) {
  std::set<fs::path> directories{fs::path{}};
  for (const auto& path : paths) {
    if (path.empty() || path.find('\0') != std::string::npos || path.starts_with("http:") || path.starts_with("https:")) continue;
    const auto target = WithinWorkspace(workspace.root, fs::u8path(path));
    if (!target) continue;
    auto directory = ResolveCodeDirectory(workspace, Utf8(*target)).Succeeded() ? *target : target->parent_path();
    while (!directory.empty() && directories.insert(directory).second) directory = directory.parent_path();
  }
  std::vector<std::string> files;
  for (const auto& directory : directories) files.push_back(Utf8(directory / filename));
  return files;
}

RuleResult ReadLocalRules(CodeWorkspace workspace, std::vector<std::string> paths, bool discover, std::stop_token stop) {
  const auto files = discover ? LocalRulePaths(workspace, paths) : std::move(paths);
  Rules rules;
  std::size_t remaining = context_limit;
  for (const auto& path : files) {
    if (stop.stop_requested()) break;
    const auto file = ResolveCodeFile(workspace, path);
    if (!file.Succeeded()) continue;
    auto text = ReadRules(fs::u8path(file.Value().Path()));
    if (!text || text->size() > remaining) continue;
    remaining -= text->size();
    rules.push_back({{file.Value().Path()}, path, std::move(*text)});
  }
  return RuleResult::Success(std::move(rules));
}

kit::Async<Rules> ReadProjectRules(CodeWorkspace workspace, std::vector<std::string> paths, bool discover, std::stop_token stop) {
#ifdef _WIN32
  if (workspace.ssh) {
    nlohmann::json input{{"op", "rules"}, {"args", {{"paths", std::move(paths)}, {"exact", !discover}}}};
    auto received = co_await ReadSshWorkspace(*workspace.ssh, std::move(input), stop);
    if (!received.Succeeded()) co_return RuleResult::Failure(received.Error());
    Rules rules;
    for (const auto& rule : received.Value()) {
      auto path = rule.at("path").get<std::string>();
      rules.push_back({{workspace.id.value + "/" + path}, std::move(path), rule.at("text").get<std::string>()});
    }
    co_return RuleResult::Success(std::move(rules));
  }
#endif
  if (workspace.root.empty()) co_return RuleResult::Success({});
  co_return co_await huxerui::RunWorker(ReadLocalRules, std::move(workspace), std::move(paths), discover, stop);
}

std::optional<std::string> RulePath(const CodeWorkspace& workspace, const kit::ResourceRef& source) {
  if (workspace.ssh) {
    const auto prefix = workspace.id.value + "/";
    if (!source.version.starts_with(ssh_rule_version) || !source.id.value.starts_with(prefix)) return {};
    return source.id.value.substr(prefix.size());
  }
  if (workspace.root.empty() || !source.version.starts_with(version_prefix)) return {};
  const auto path = WithinWorkspace(workspace.root, fs::u8path(source.id.value));
  return path ? std::optional{Utf8(*path)} : std::nullopt;
}

kit::Async<Sources> DiscoverRules(CodeWorkspace workspace, std::vector<std::string> paths, std::stop_token stop) {
  using Result = kit::AgentResult<Sources>;
  auto received = co_await ReadProjectRules(workspace, std::move(paths), true, stop);
  if (!received.Succeeded()) co_return Result::Failure(received.Error());
  Sources sources;
  std::size_t remaining = context_limit;
  for (const auto& rule : received.Value()) {
    if (rule.text.empty() || rule.text.size() > file_limit || rule.text.size() > remaining) continue;
    remaining -= rule.text.size();
    kit::SourceSlice source{kit::ResourceRef{rule.id, Version(workspace, rule.text)}};
    if (std::ranges::find(sources, source) == sources.end()) sources.push_back(std::move(source));
  }
  co_return Result::Success(std::move(sources));
}

kit::Async<kit::ContextSnapshot> ResolveRules(CodeWorkspace workspace, kit::ContextRequest request) {
  using Result = kit::AgentResult<kit::ContextSnapshot>;
  std::vector<std::string> paths;
  std::vector<const kit::SourceSlice*> selected;
  for (const auto& slice : request.selected) {
    const auto* source = std::get_if<kit::ResourceRef>(&slice.source);
    if (!source || (!source->version.starts_with(version_prefix) && !source->version.starts_with(ssh_rule_version))) continue;
    auto path = RulePath(workspace, *source);
    if (!path || fs::u8path(*path).filename() != filename || !slice.parts.empty() || slice.text_range)
      co_return Result::Failure({.code = kit::ErrorCode::PermissionDenied, .message = "Project instructions are outside the workspace or invalid"});
    paths.push_back(std::move(*path));
    selected.push_back(&slice);
  }
  if (selected.empty()) co_return Result::Success({});
  auto received = co_await ReadProjectRules(workspace, std::move(paths), false, request.stop);
  if (!received.Succeeded()) co_return Result::Failure(received.Error());
  kit::ContextSnapshot result;
  std::size_t remaining = context_limit;
  for (const auto* slice : selected) {
    if (request.stop.stop_requested())
      co_return Result::Failure({.code = kit::ErrorCode::AlreadyClosed, .message = "Project instructions read cancelled"});
    const auto& source = std::get<kit::ResourceRef>(slice->source);
    const auto found = std::ranges::find(received.Value(), source.id, &ProjectRule::id);
    if (found == received.Value().end() || found->text.empty() || found->text.size() > file_limit ||
        Version(workspace, found->text) != source.version)
      co_return Result::Failure({.code = kit::ErrorCode::Conflict, .message = "Project instructions changed while being loaded"});
    if (found->text.size() > remaining)
      co_return Result::Failure({.code = kit::ErrorCode::BudgetExceeded, .message = "Project instructions exceed the context budget"});
    remaining -= found->text.size();
    auto context = "Project instructions from " + found->path +
        "\nApply to files in this directory and its descendants. More specific instructions take precedence. "
        "When discovering a new target directory, inspect it before changing files or running its tests.\n\n" + found->text;
    result.fragments.push_back({*slice, {kit::ModelContent::Role::Context, std::move(context)}, found->path});
  }
  co_return Result::Success(std::move(result));
}

} // namespace

kit::AgentResult<void> RegisterProjectInstructions(kit::AgentRuntime& runtime, std::shared_ptr<CodeWorkspaces> workspaces) {
  return runtime.RegisterContextProvider(ProjectInstructionsContext,
      [workspaces](kit::ContextRequest request) -> kit::Async<kit::ContextSnapshot> {
        const auto workspace = request.workspace ? workspaces->Find(*request.workspace) : std::nullopt;
        if (!workspace) co_return kit::AgentResult<kit::ContextSnapshot>::Success({});
        co_return co_await ResolveRules(*workspace, std::move(request));
      },
      [workspaces](kit::ContextDiscoveryRequest request) -> kit::Async<Sources> {
        const auto workspace = workspaces->Find(request.workspace);
        if (!workspace) co_return kit::AgentResult<Sources>::Success({});
        co_return co_await DiscoverRules(*workspace, TargetPaths(request), request.stop);
      });
}

} // namespace agentkit_preview
