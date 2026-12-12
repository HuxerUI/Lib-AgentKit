#include "workspace_index.h"

#include "preview_json.h"
#include "../../../support/third_party/picosha2.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using kit::JsonValue;

constexpr std::string_view index_resource_prefix = "ganwork-workspace-index:";
constexpr std::string_view index_version_prefix = "ganwork-wsidx:";
constexpr std::size_t kMaxIndexedFiles = 8000;
constexpr std::size_t kMaxSymbolFileBytes = 256 * 1024;
constexpr std::size_t kMaxSymbolsPerFile = 120;
constexpr std::size_t kMaxOverviewBytes = 2048;

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::string LowerAscii(std::string_view text) {
  std::string out(text);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

std::string Trim(std::string_view text) {
  std::size_t first = 0;
  while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
  std::size_t last = text.size();
  while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
  return std::string(text.substr(first, last - first));
}

std::string Utf8Path(const fs::path& p) {
  const auto u8 = p.generic_u8string();
  return {u8.begin(), u8.end()};
}

bool IsIgnoredDirectoryName(std::string_view name) {
  const auto lower = LowerAscii(name);
  static const std::set<std::string, std::less<>> ignored{
      ".git", ".svn", ".hg", ".vs", ".vscode", ".idea", ".huxerui", ".cache", ".next",
      ".venv", "venv", "__pycache__", "node_modules", "build", "out", "dist", "target",
      "bin", "obj", "_deps", "cmakefiles", "vendor", "third_party", "3dparty",
  };
  return ignored.contains(lower);
}

bool IsIdentifierStart(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

bool IsIdentifierChar(char ch) {
  return IsIdentifierStart(ch) || (ch >= '0' && ch <= '9');
}

std::string ExtractIdentAt(std::string_view text, std::size_t pos) {
  while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
  if (pos >= text.size() || !IsIdentifierStart(text[pos])) return {};
  std::size_t end = pos + 1;
  while (end < text.size() && IsIdentifierChar(text[end])) ++end;
  return std::string(text.substr(pos, end - pos));
}

bool IsControlKeyword(std::string_view word) {
  static const std::set<std::string_view> kw{
      "if", "else", "for", "while", "switch", "catch", "return", "sizeof", "alignof",
      "decltype", "static_assert", "co_return", "co_await", "co_yield", "delete", "new",
  };
  return kw.contains(word);
}

bool HasCodeExtension(std::string_view ext) {
  static const std::set<std::string_view> exts{
      "h", "hpp", "hh", "hxx", "c", "cc", "cpp", "cxx",
      "ts", "tsx", "js", "jsx", "mjs", "cjs",
      "py", "rs", "go", "java", "kt", "swift", "cs",
      "cmake", "md", "markdown",
  };
  return exts.contains(ext);
}

void ExtractFileSymbols(const fs::path& full_path, const std::string& rel_path,
    std::string_view ext, std::vector<IndexedSymbol>& out) {
  const bool is_cmake = ext == "cmake" || LowerAscii(full_path.filename().string()) == "cmakelists.txt";
  if (!is_cmake && !HasCodeExtension(ext)) return;

  std::ifstream input(full_path, std::ios::binary);
  if (!input.is_open()) return;

  const bool is_cpp = ext == "h" || ext == "hpp" || ext == "hh" || ext == "hxx" ||
      ext == "c" || ext == "cc" || ext == "cpp" || ext == "cxx";
  const bool is_ts = ext == "ts" || ext == "tsx" || ext == "js" || ext == "jsx" || ext == "mjs" || ext == "cjs";
  const bool is_py = ext == "py";
  const bool is_rs = ext == "rs";
  const bool is_go = ext == "go";
  const bool is_md = ext == "md" || ext == "markdown";

  std::string raw_line;
  std::size_t line_no = 0;
  std::size_t bytes_read = 0;
  while (std::getline(input, raw_line) && out.size() < kMaxSymbolsPerFile) {
    ++line_no;
    bytes_read += raw_line.size() + 1;
    if (bytes_read > kMaxSymbolFileBytes) break;
    if (!raw_line.empty() && raw_line.back() == '\r') raw_line.pop_back();
    if (raw_line.empty()) continue;

    std::size_t indent = 0;
    while (indent < raw_line.size() && (raw_line[indent] == ' ' || raw_line[indent] == '\t')) ++indent;
    const std::string_view line = std::string_view(raw_line).substr(indent);
    if (line.empty()) continue;

    auto push = [&](std::string name, std::string kind) {
      if (name.empty() || name.size() > 96 || IsControlKeyword(name)) return;
      out.push_back({std::move(name), std::move(kind), rel_path, line_no});
    };

    if (is_md) {
      if (line.starts_with("# ") || line.starts_with("## ")) {
        const auto pos = line.find(' ');
        const auto heading = Trim(line.substr(pos + 1));
        if (!heading.empty() && heading.size() <= 96) push(heading, "heading");
      }
      continue;
    }

    if (is_cmake) {
      const auto lower = LowerAscii(line);
      for (const std::string_view kw : {"project(", "add_library(", "add_executable(", "function(", "macro("}) {
        if (lower.starts_with(kw)) {
          auto name = ExtractIdentAt(line, kw.size());
          if (!name.empty()) push(std::move(name), std::string(kw.substr(0, kw.size() - 1)));
          break;
        }
      }
      continue;
    }

    if (line.starts_with("//") || line.starts_with("/*") || line.starts_with("*") || line.starts_with("#")) continue;

    if (is_cpp) {
      // Skip forward declarations like "class Foo;" when scanning types.
      const bool ends_semi = line.ends_with(';');
      if (line.starts_with("namespace ")) {
        auto name = ExtractIdentAt(line, 10);
        if (!name.empty() && name != "{") push(std::move(name), "namespace");
      } else if (line.starts_with("class ") && !ends_semi) {
        auto name = ExtractIdentAt(line, 6);
        if (name == "final" || name == "alignas") continue;
        push(std::move(name), "class");
      } else if (line.starts_with("struct ") && !ends_semi) {
        auto name = ExtractIdentAt(line, 7);
        push(std::move(name), "struct");
      } else if (line.starts_with("enum ")) {
        std::size_t off = 5;
        if (line.substr(off).starts_with("class ")) off += 6;
        else if (line.substr(off).starts_with("struct ")) off += 7;
        push(ExtractIdentAt(line, off), "enum");
      } else if (indent <= 2 && !line.starts_with("using ") && !line.starts_with("typedef ") &&
                 !line.starts_with("return ") && !line.starts_with("template")) {
        const auto paren = line.find('(');
        if (paren != std::string_view::npos && paren > 2 &&
            (line.find('{', paren) != std::string_view::npos || line.ends_with(')') || line.ends_with("const") ||
             line.ends_with("noexcept") || line.ends_with(";"))) {
          // Walk backwards from '(' to extract function identifier (allowing Class::Method).
          std::size_t end = paren;
          while (end > 0 && line[end - 1] == ' ') --end;
          std::size_t start = end;
          while (start > 0 && (IsIdentifierChar(line[start - 1]) || line[start - 1] == ':' || line[start - 1] == '~')) {
            --start;
          }
          if (start < end) {
            const auto candidate = line.substr(start, end - start);
            const auto colon = candidate.rfind("::");
            const auto short_name = colon == std::string_view::npos ? candidate : candidate.substr(colon + 2);
            if (!short_name.empty() && (IsIdentifierStart(short_name.front()) || short_name.front() == '~') &&
                !IsControlKeyword(short_name) && start > 0 && line[start - 1] == ' ') {
              push(std::string(candidate), "function");
            }
          }
        }
      }
      continue;
    }

    if (is_ts) {
      std::string_view s = line;
      if (s.starts_with("export ")) s = Trim(s.substr(7));
      if (s.starts_with("default ")) s = Trim(s.substr(8));
      if (s.starts_with("async ")) s = Trim(s.substr(6));
      if (s.starts_with("class ")) push(ExtractIdentAt(s, 6), "class");
      else if (s.starts_with("interface ")) push(ExtractIdentAt(s, 10), "interface");
      else if (s.starts_with("type ")) push(ExtractIdentAt(s, 5), "type");
      else if (s.starts_with("enum ")) push(ExtractIdentAt(s, 5), "enum");
      else if (s.starts_with("function ")) push(ExtractIdentAt(s, 9), "function");
      else if ((s.starts_with("const ") || s.starts_with("let ")) && s.find("=>") != std::string_view::npos) {
        push(ExtractIdentAt(s, s.starts_with("const ") ? 6 : 4), "function");
      }
      continue;
    }

    if (is_py) {
      if (line.starts_with("class ")) push(ExtractIdentAt(line, 6), "class");
      else if (line.starts_with("def ")) push(ExtractIdentAt(line, 4), "function");
      else if (line.starts_with("async def ")) push(ExtractIdentAt(line, 10), "function");
      continue;
    }

    if (is_rs) {
      std::string_view s = line;
      if (s.starts_with("pub ")) s = Trim(s.substr(4));
      else if (s.starts_with("pub(crate) ")) s = Trim(s.substr(11));
      if (s.starts_with("async ")) s = Trim(s.substr(6));
      if (s.starts_with("struct ")) push(ExtractIdentAt(s, 7), "struct");
      else if (s.starts_with("enum ")) push(ExtractIdentAt(s, 5), "enum");
      else if (s.starts_with("trait ")) push(ExtractIdentAt(s, 6), "trait");
      else if (s.starts_with("fn ")) push(ExtractIdentAt(s, 3), "function");
      continue;
    }

    if (is_go) {
      if (line.starts_with("type ")) push(ExtractIdentAt(line, 5), "type");
      else if (line.starts_with("func ")) {
        std::size_t off = 5;
        if (off < line.size() && line[off] == '(') {
          const auto close = line.find(')', off);
          if (close != std::string_view::npos) off = close + 1;
        }
        push(ExtractIdentAt(line, off), "function");
      }
      continue;
    }
  }
}

std::string BuildOverview(const WorkspaceIndexCache::WorkspaceSnapshot& snap) {
  std::map<std::string, std::size_t> top_dirs;
  std::map<std::string, std::size_t> ext_counts;
  std::vector<std::string> root_files;

  for (const auto& [rel, entry] : snap.files) {
    const auto slash = rel.find('/');
    if (slash == std::string::npos) {
      root_files.push_back(rel);
    } else {
      ++top_dirs[rel.substr(0, slash)];
    }
    if (!entry.extension.empty()) ++ext_counts[entry.extension];
  }

  std::ostringstream out;
  out << "Workspace structure overview (" << snap.files.size() << " files, "
      << snap.total_symbols << " indexed symbols";
  if (snap.truncated) out << ", truncated at " << kMaxIndexedFiles << " files";
  out << "). Use lookup_workspace_index to jump to files or symbols before read_files.\n";

  if (!root_files.empty()) {
    out << "Root files: ";
    const std::size_t shown = std::min<std::size_t>(root_files.size(), 18);
    for (std::size_t i = 0; i < shown; ++i) {
      if (i > 0) out << ", ";
      out << root_files[i];
    }
    if (root_files.size() > shown) out << ", ... (+" << (root_files.size() - shown) << ")";
    out << "\n";
  }

  if (!top_dirs.empty()) {
    std::vector<std::pair<std::string, std::size_t>> dirs(top_dirs.begin(), top_dirs.end());
    std::ranges::sort(dirs, [](const auto& a, const auto& b) {
      return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    out << "Directories:\n";
    const std::size_t shown = std::min<std::size_t>(dirs.size(), 16);
    for (std::size_t i = 0; i < shown; ++i) {
      out << "- " << dirs[i].first << "/ (" << dirs[i].second << " files)\n";
    }
  }

  if (!ext_counts.empty()) {
    std::vector<std::pair<std::string, std::size_t>> exts(ext_counts.begin(), ext_counts.end());
    std::ranges::sort(exts, [](const auto& a, const auto& b) {
      return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    out << "Primary file types: ";
    const std::size_t shown = std::min<std::size_t>(exts.size(), 8);
    for (std::size_t i = 0; i < shown; ++i) {
      if (i > 0) out << ", ";
      out << "." << exts[i].first << " (" << exts[i].second << ")";
    }
    out << "\n";
  }

  auto text = out.str();
  if (text.size() > kMaxOverviewBytes) {
    text.resize(kMaxOverviewBytes);
    while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
  }
  return text;
}

std::vector<std::string> SplitQueryTokens(std::string_view query) {
  std::vector<std::string> tokens;
  std::string current;
  for (char ch : query) {
    if (std::isspace(static_cast<unsigned char>(ch))) {
      if (!current.empty()) {
        tokens.push_back(LowerAscii(current));
        current.clear();
      }
    } else {
      current.push_back(ch);
    }
  }
  if (!current.empty()) tokens.push_back(LowerAscii(current));
  return tokens;
}

bool MatchesAllTokens(std::string_view haystack_lower, const std::vector<std::string>& tokens) {
  for (const auto& token : tokens) {
    if (haystack_lower.find(token) == std::string_view::npos) return false;
  }
  return !tokens.empty();
}

kit::JsonSchema LookupSchema() {
  return kit::JsonSchema{DecodeJson(Json{
      {"type", "object"},
      {"additionalProperties", false},
      {"required", Json::array({"query"})},
      {"properties", {
          {"query", {{"type", "string"}, {"minLength", 1}, {"maxLength", 200},
              {"description", "Filename, path fragment, or symbol name (class, struct, function, heading) to search in the workspace index."}}},
          {"kind", {{"type", "string"}, {"enum", Json::array({"all", "files", "symbols"})}}},
          {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 50}}},
      }},
  })};
}

} // namespace

WorkspaceIndexCache::WorkspaceSnapshot WorkspaceIndexCache::RefreshSync(
    const kit::WorkspaceId& id, const fs::path& root, std::stop_token stop) {
  WorkspaceSnapshot previous;
  {
    std::scoped_lock lock(mutex_);
    if (const auto it = cache_.find(id); it != cache_.end() && it->second.root == root) {
      previous = it->second;
    }
  }

  WorkspaceSnapshot next;
  next.root = root;
  std::error_code ec;
  if (!fs::is_directory(root, ec)) {
    next.overview = "";
    next.version = std::string(index_version_prefix) + "empty";
    return next;
  }

  fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
  fs::recursive_directory_iterator end;
  while (it != end && !ec) {
    if (stop.stop_requested()) break;
    const auto& entry = *it;
    std::error_code entry_ec;
    if (entry.is_directory(entry_ec)) {
      if (IsIgnoredDirectoryName(entry.path().filename().string())) {
        it.disable_recursion_pending();
      }
      it.increment(ec);
      continue;
    }
    if (!entry.is_regular_file(entry_ec)) {
      it.increment(ec);
      continue;
    }
    if (next.files.size() >= kMaxIndexedFiles) {
      next.truncated = true;
      break;
    }

    const auto rel_path = Utf8Path(entry.path().lexically_relative(root));
    if (rel_path.empty() || rel_path.starts_with("..")) {
      it.increment(ec);
      continue;
    }
    const auto size = entry.file_size(entry_ec);
    if (entry_ec) { it.increment(ec); continue; }
    const auto ftime = entry.last_write_time(entry_ec);
    const std::int64_t mtime_ticks = entry_ec ? 0 : static_cast<std::int64_t>(ftime.time_since_epoch().count());

    if (const auto prev = previous.files.find(rel_path);
        prev != previous.files.end() && prev->second.size_bytes == size && prev->second.mtime_ticks == mtime_ticks) {
      next.total_symbols += prev->second.symbols.size();
      next.files.emplace(rel_path, prev->second);
      it.increment(ec);
      continue;
    }

    IndexedFile indexed;
    indexed.path = rel_path;
    auto ext = entry.path().extension().string();
    if (!ext.empty() && ext.front() == '.') ext.erase(ext.begin());
    indexed.extension = LowerAscii(ext);
    indexed.size_bytes = size;
    indexed.mtime_ticks = mtime_ticks;
    if (size > 0 && size <= kMaxSymbolFileBytes) {
      ExtractFileSymbols(entry.path(), rel_path, indexed.extension, indexed.symbols);
    }
    next.total_symbols += indexed.symbols.size();
    next.files.emplace(rel_path, std::move(indexed));
    it.increment(ec);
  }

  next.overview = BuildOverview(next);
  next.version = std::string(index_version_prefix) +
      picosha2::hash256_hex_string(next.overview.begin(), next.overview.end());

  if (!stop.stop_requested()) {
    std::scoped_lock lock(mutex_);
    cache_.insert_or_assign(id, next);
  }
  return next;
}

WorkspaceLookupResult WorkspaceIndexCache::QuerySync(
    const kit::WorkspaceId& id, const fs::path& root, std::string_view query,
    std::string_view kind, std::size_t limit, std::stop_token stop) {
  const auto snap = RefreshSync(id, root, stop);
  WorkspaceLookupResult out;
  out.total_indexed_files = snap.files.size();
  out.total_indexed_symbols = snap.total_symbols;

  const auto tokens = SplitQueryTokens(query);
  if (tokens.empty()) return out;
  const auto full_lower = LowerAscii(Trim(query));
  const bool want_files = kind == "all" || kind == "files";
  const bool want_symbols = kind == "all" || kind == "symbols";
  limit = std::clamp<std::size_t>(limit, 1, 50);

  if (want_files) {
    std::vector<std::pair<int, std::string>> scored;
    for (const auto& [path, entry] : snap.files) {
      const auto lower_path = LowerAscii(path);
      if (!MatchesAllTokens(lower_path, tokens)) continue;
      const auto slash = lower_path.rfind('/');
      const std::string_view base = slash == std::string::npos ? std::string_view(lower_path)
                                                               : std::string_view(lower_path).substr(slash + 1);
      int score = 1;
      if (base == full_lower) score = 100;
      else if (base.starts_with(full_lower)) score = 60;
      else if (base.find(full_lower) != std::string_view::npos) score = 40;
      scored.emplace_back(score, path);
    }
    std::ranges::sort(scored, [](const auto& a, const auto& b) {
      return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    for (std::size_t i = 0; i < std::min(scored.size(), limit); ++i) {
      out.files.push_back(std::move(scored[i].second));
    }
  }

  if (want_symbols) {
    std::vector<std::pair<int, IndexedSymbol>> scored;
    for (const auto& [path, entry] : snap.files) {
      for (const auto& sym : entry.symbols) {
        const auto lower_name = LowerAscii(sym.name);
        if (!MatchesAllTokens(lower_name, tokens)) continue;
        int score = 1;
        if (lower_name == full_lower) score = 100;
        else if (lower_name.starts_with(full_lower)) score = 60;
        else if (lower_name.find(full_lower) != std::string_view::npos) score = 30;
        scored.emplace_back(score, sym);
      }
    }
    std::ranges::sort(scored, [](const auto& a, const auto& b) {
      if (a.first != b.first) return a.first > b.first;
      if (a.second.path != b.second.path) return a.second.path < b.second.path;
      return a.second.line < b.second.line;
    });
    for (std::size_t i = 0; i < std::min(scored.size(), limit); ++i) {
      out.symbols.push_back(std::move(scored[i].second));
    }
  }

  return out;
}

void WorkspaceIndexCache::InvalidateFile(const kit::WorkspaceId& id, std::string_view relative_path) {
  std::scoped_lock lock(mutex_);
  if (const auto it = cache_.find(id); it != cache_.end()) {
    it->second.files.erase(std::string(relative_path));
  }
}

void WorkspaceIndexCache::ClearWorkspace(const kit::WorkspaceId& id) {
  std::scoped_lock lock(mutex_);
  cache_.erase(id);
}

kit::AgentResult<void> RegisterWorkspaceIndex(
    const std::shared_ptr<kit::AgentRuntime>& runtime,
    std::shared_ptr<CodeWorkspaces> workspaces,
    std::shared_ptr<WorkspaceIndexCache> cache) {
  if (!runtime || !workspaces || !cache) {
    return Fail<void>(kit::ErrorCode::InvalidArgument, "Workspace index requires runtime, workspaces, and cache.");
  }

  auto provider = runtime->RegisterContextProvider(
      WorkspaceIndexContext,
      [workspaces, cache](kit::ContextRequest request) -> kit::Async<kit::ContextSnapshot> {
        using Result = kit::AgentResult<kit::ContextSnapshot>;
        if (!request.workspace) co_return Result::Success({});
        const auto ws = workspaces->Find(*request.workspace);
        if (!ws || ws->root.empty() || ws->ssh) co_return Result::Success({});
        const std::string expected_id = std::string(index_resource_prefix) + ws->id.value;
        bool requested = false;
        kit::SourceSlice matched_slice;
        for (const auto& slice : request.selected) {
          const auto* res = std::get_if<kit::ResourceRef>(&slice.source);
          if (res && res->id.value == expected_id && res->version.starts_with(index_version_prefix)) {
            requested = true;
            matched_slice = slice;
            break;
          }
        }
        if (!requested) co_return Result::Success({});
        auto snap = co_await huxerui::RunWorker(
            [cache](kit::WorkspaceId id, fs::path root, std::stop_token stop) {
              return cache->RefreshSync(id, root, stop);
            },
            ws->id, ws->root, request.stop);
        if (request.stop.stop_requested()) {
          co_return Fail<kit::ContextSnapshot>(kit::ErrorCode::AlreadyClosed, "Workspace index read cancelled.");
        }
        if (snap.overview.empty()) co_return Result::Success({});
        kit::ContextSnapshot result;
        result.fragments.push_back({matched_slice, {kit::ModelContent::Role::Context, snap.overview}, "Workspace index"});
        co_return Result::Success(std::move(result));
      },
      [workspaces, cache](kit::ContextDiscoveryRequest request) -> kit::Async<std::vector<kit::SourceSlice>> {
        using Sources = std::vector<kit::SourceSlice>;
        if (request.workspace.value.empty()) co_return kit::AgentResult<Sources>::Success({});
        const auto ws = workspaces->Find(request.workspace);
        if (!ws || ws->root.empty() || ws->ssh) co_return kit::AgentResult<Sources>::Success({});
        auto snap = co_await huxerui::RunWorker(
            [cache](kit::WorkspaceId id, fs::path root, std::stop_token stop) {
              return cache->RefreshSync(id, root, stop);
            },
            ws->id, ws->root, request.stop);
        if (snap.overview.empty()) co_return kit::AgentResult<Sources>::Success({});
        Sources sources{{kit::ResourceRef{{std::string(index_resource_prefix) + ws->id.value}, snap.version}}};
        co_return kit::AgentResult<Sources>::Success(std::move(sources));
      });
  if (!provider.Succeeded()) return provider;

  return runtime->RegisterTool({
      .id = LookupWorkspaceIndex,
      .version = 1,
      .description = "Fast in-memory lookup of workspace file paths and top-level symbols (classes, structs, functions, headings). Use before read_files to locate definitions quickly; always inspect exact code with read_files before editing.",
      .input_schema = LookupSchema(),
      .effect = kit::ToolEffect::Read,
      .concurrency = kit::ToolConcurrency::ReadOnly,
      .prepare = [workspaces, weak = std::weak_ptr<kit::AgentRuntime>(runtime)](
          kit::ToolPrepareContext context, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        std::optional<kit::WorkspaceId> ws_id;
        if (context.actor.session) {
          if (const auto owner = weak.lock()) {
            auto opened = co_await owner->Sessions().OpenAsync(*context.actor.session);
            if (opened.Succeeded()) {
              if (const auto snap = opened.Value()->Snapshot()) ws_id = snap->summary.workspace;
            }
          }
        }
        if (!ws_id) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::PermissionDenied, "No workspace is attached to this conversation.");
        }
        const auto ws = workspaces->Find(*ws_id);
        if (!ws || ws->root.empty() || ws->ssh) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::Unsupported, "Workspace index lookup requires a local folder workspace.");
        }
        const auto args = EncodeJson(request.arguments);
        const auto query = Trim(args.value("query", std::string{}));
        if (query.empty()) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Provide a non-empty query.");
        }
        Json exec = args;
        exec["_workspace"] = ws->id.value;
        co_return kit::AgentResult<kit::PreparedChange>::Success({
            .preview = {.title = "Lookup workspace index", .summary = query},
            .execution_data = DecodeJson(exec),
            .undo_support = kit::UndoSupport::None,
        });
      },
      .execute = [workspaces, cache](kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        const auto exec = EncodeJson(call.change.execution_data);
        const kit::WorkspaceId ws_id{exec.value("_workspace", std::string{})};
        const auto ws = workspaces->Find(ws_id);
        if (!ws || ws->root.empty() || ws->ssh) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::NotFound, "Workspace is unavailable.");
        }
        const auto query = exec.value("query", std::string{});
        const auto kind = exec.value("kind", std::string{"all"});
        const auto limit = static_cast<std::size_t>(std::clamp(exec.value("limit", 25), 1, 50));

        auto found = co_await huxerui::RunWorker(
            [cache](kit::WorkspaceId id, fs::path root, std::string q, std::string k, std::size_t lim, std::stop_token stop) {
              return cache->QuerySync(id, root, q, k, lim, stop);
            },
            ws->id, ws->root, query, kind, limit, context.StopToken());

        Json files_json = Json::array();
        for (const auto& f : found.files) files_json.push_back(f);
        Json symbols_json = Json::array();
        for (const auto& s : found.symbols) {
          symbols_json.push_back(Json{{"name", s.name}, {"kind", s.kind}, {"path", s.path}, {"line", s.line}});
        }

        std::ostringstream summary;
        if (!found.files.empty()) {
          summary << "Files (" << found.files.size() << "):\n";
          for (const auto& f : found.files) summary << "- " << f << "\n";
        }
        if (!found.symbols.empty()) {
          if (!found.files.empty()) summary << "\n";
          summary << "Symbols (" << found.symbols.size() << "):\n";
          for (const auto& s : found.symbols) {
            summary << "- " << s.path << ":" << s.line << " [" << s.kind << "] " << s.name << "\n";
          }
        }
        if (found.files.empty() && found.symbols.empty()) {
          summary << "No indexed files or symbols matched \"" << query << "\" ("
                  << found.total_indexed_files << " files indexed).";
        }

        co_return kit::AgentResult<kit::ToolExecutionResult>::Success({
            .outcome = kit::ToolOutcome::Succeeded,
            .model_value = DecodeJson(Json{
                {"files", std::move(files_json)},
                {"symbols", std::move(symbols_json)},
                {"indexed_files", found.total_indexed_files},
                {"indexed_symbols", found.total_indexed_symbols},
            }),
            .blocks = {{{kit::NewCommandId().value}, kit::TextBlock{summary.str(), false}}},
        });
      },
  });
}

} // namespace agentkit_preview
