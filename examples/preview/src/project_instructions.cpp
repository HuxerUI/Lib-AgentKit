#include "project_instructions.h"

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

std::string Version(std::string_view text) {
  return std::string(version_prefix) + picosha2::hash256_hex_string(text.begin(), text.end());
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

kit::AgentResult<Sources> DiscoverRules(const fs::path& root, std::vector<std::string> paths, std::stop_token stop) {
  using Result = kit::AgentResult<Sources>;
  Sources result;
  const CodeWorkspace workspace{.root = root};
  std::set<fs::path> directories{fs::path{}};
  for (const auto& path : paths) {
    if (stop.stop_requested()) break;
    if (path.empty() || path.find('\0') != std::string::npos || path.starts_with("http:") || path.starts_with("https:")) continue;
    const auto target = WithinWorkspace(root, fs::u8path(path));
    if (!target) continue;
    auto directory = ResolveCodeDirectory(workspace, Utf8(*target)).Succeeded() ? *target : target->parent_path();
    while (!directory.empty() && directories.insert(directory).second) directory = directory.parent_path();
  }
  std::size_t remaining = context_limit;
  for (const auto& directory : directories) {
    if (stop.stop_requested()) break;
    const auto file = ResolveCodeFile(workspace, Utf8(directory / filename));
    if (!file.Succeeded()) continue;
    const auto text = ReadRules(fs::u8path(file.Value().Path()));
    if (!text || text->size() > remaining) continue;
    remaining -= text->size();
    kit::SourceSlice source{kit::ResourceRef{{file.Value().Path()}, Version(*text)}};
    if (std::ranges::find(result, source) == result.end()) result.push_back(std::move(source));
  }
  return Result::Success(std::move(result));
}

kit::AgentResult<kit::ContextSnapshot> ResolveRules(const fs::path& root, kit::ContextRequest request) {
  using Result = kit::AgentResult<kit::ContextSnapshot>;
  kit::ContextSnapshot result;
  const CodeWorkspace workspace{.root = root};
  for (const auto& slice : request.selected) {
    const auto* source = std::get_if<kit::ResourceRef>(&slice.source);
    if (!source || !source->version.starts_with(version_prefix)) continue;
    if (request.stop.stop_requested())
      return Result::Failure({.code = kit::ErrorCode::AlreadyClosed, .message = "Project instructions read cancelled"});
    const auto relative = WithinWorkspace(root, fs::u8path(source->id.value));
    if (!relative || relative->filename() != filename || !slice.parts.empty() || slice.text_range)
      return Result::Failure({.code = kit::ErrorCode::PermissionDenied, .message = "Project instructions are outside the workspace or invalid"});
    const auto file = ResolveCodeFile(workspace, Utf8(*relative));
    if (!file.Succeeded()) return Result::Failure(file.Error());
    auto text = ReadRules(fs::u8path(file.Value().Path()));
    if (!text || Version(*text) != source->version)
      return Result::Failure({.code = kit::ErrorCode::Conflict, .message = "Project instructions changed while being loaded"});
    auto label = Utf8(*relative);
    auto context = "Project instructions from " + label +
        "\nApply to files in this directory and its descendants. More specific instructions take precedence. "
        "When discovering a new target directory, inspect it before changing files or running its tests.\n\n" + *text;
    result.fragments.push_back({slice, {kit::ModelContent::Role::Context, std::move(context)}, std::move(label)});
  }
  return Result::Success(std::move(result));
}

} // namespace

kit::AgentResult<void> RegisterProjectInstructions(kit::AgentRuntime& runtime, std::shared_ptr<CodeWorkspaces> workspaces) {
  return runtime.RegisterContextProvider(ProjectInstructionsContext,
      [workspaces](kit::ContextRequest request) -> kit::Async<kit::ContextSnapshot> {
        const auto workspace = request.workspace ? workspaces->Find(*request.workspace) : std::nullopt;
        if (!workspace || workspace->root.empty() || std::ranges::none_of(request.selected, [](const auto& slice) {
              const auto* source = std::get_if<kit::ResourceRef>(&slice.source);
              return source && source->version.starts_with(version_prefix);
            })) co_return kit::AgentResult<kit::ContextSnapshot>::Success({});
        co_return co_await huxerui::RunWorker(ResolveRules, workspace->root, std::move(request));
      },
      [workspaces](kit::ContextDiscoveryRequest request) {
        const auto workspace = workspaces->Find(request.workspace);
        return [](fs::path root, std::vector<std::string> paths, std::stop_token stop) -> kit::Async<Sources> {
          if (root.empty()) co_return kit::AgentResult<Sources>::Success({});
          co_return co_await huxerui::RunWorker(DiscoverRules, std::move(root), std::move(paths), stop);
        }(workspace ? workspace->root : fs::path{}, TargetPaths(request), request.stop);
      });
}

} // namespace agentkit_preview
