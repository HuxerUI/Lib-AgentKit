#include "workbench_panel.h"
#include "git_process.h"
#include "link_navigation.h"
#include "office_documents.h"
#include "pdf_documents.h"
#include "preview_theme.h"

#include <app_resources.h>
#include <huxerui/agentkit.h>
#include <huxerui/transfer.h>
#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>
#include <huxerui/markdown.h>
#include <huxerui/terminal.h>
#if defined(AGENTKIT_PREVIEW_HAS_MEDIA)
#include <huxerui/media_player.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace agentkit_preview {
using namespace huxerui;
namespace kit = agentkit;
namespace ce = codeeditor;
namespace term = terminal;

namespace {

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

std::string FileNameFromPath(std::string_view path) {
  const auto pos = path.find_last_of("/\\");
  if (pos == std::string_view::npos || pos + 1 >= path.size()) return std::string(path);
  return std::string(path.substr(pos + 1));
}

std::string FormatByteSize(std::uintmax_t bytes) {
  if (bytes < 1024) return std::to_string(bytes) + " B";
  const double kb = static_cast<double>(bytes) / 1024.0;
  std::ostringstream oss;
  oss << std::fixed << std::setprecision(1);
  if (kb < 1024.0) {
    oss << kb << " KB";
    return oss.str();
  }
  const double mb = kb / 1024.0;
  if (mb < 1024.0) {
    oss << mb << " MB";
    return oss.str();
  }
  oss << (mb / 1024.0) << " GB";
  return oss.str();
}

std::string FormatMediaSeconds(double seconds) {
  if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
  const long long total = static_cast<long long>(std::floor(seconds));
  const long long hrs = total / 3600;
  const long long mins = (total % 3600) / 60;
  const long long secs = total % 60;
  char buf[32];
  if (hrs > 0) {
    std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", hrs, mins, secs);
  } else {
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld", mins, secs);
  }
  return buf;
}

std::string_view FileKindBadge(WorkbenchFileKind kind) {
  switch (kind) {
    case WorkbenchFileKind::Image: return "IMG";
    case WorkbenchFileKind::Video: return "VID";
    case WorkbenchFileKind::Audio: return "AUD";
    case WorkbenchFileKind::Pdf: return "PDF";
    case WorkbenchFileKind::Word: return "DOCX";
    case WorkbenchFileKind::Spreadsheet: return "XLSX";
    case WorkbenchFileKind::Presentation: return "PPTX";
    case WorkbenchFileKind::Markdown: return "MD";
    case WorkbenchFileKind::Code: return "CODE";
  }
  return "FILE";
}

bool ShouldSkipDirectoryEntry(std::string_view name) {
  return name == ".git" || name == "node_modules" || name == ".huxerui" ||
         name == "__pycache__" || name == ".vs" || name == ".idea";
}

struct DirectoryEntryItem {
  std::string name;
  std::string full_path;
  bool is_directory = false;
  std::uintmax_t size_bytes = 0;

  bool operator==(const DirectoryEntryItem&) const = default;
};

struct DirectoryListing {
  std::vector<DirectoryEntryItem> entries;
  std::string error;

  bool operator==(const DirectoryListing&) const = default;
};

DirectoryListing ReadDirectoryEntriesSync(const std::filesystem::path& dir) {
  DirectoryListing out;
  std::error_code ec;
  if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
    out.error = "Directory does not exist";
    return out;
  }
  constexpr std::size_t kMaxEntries = 500;
  for (const auto& entry : std::filesystem::directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
    if (out.entries.size() >= kMaxEntries) break;
    std::error_code item_ec;
    const auto name = entry.path().filename().u8string();
    const std::string name_str(reinterpret_cast<const char*>(name.data()), name.size());
    if (name_str.empty() || ShouldSkipDirectoryEntry(name_str)) continue;
    const bool is_dir = entry.is_directory(item_ec);
    const std::uintmax_t size = is_dir ? 0 : entry.file_size(item_ec);
    const auto u8full = entry.path().u8string();
    out.entries.push_back(DirectoryEntryItem{
        .name = name_str,
        .full_path = std::string(reinterpret_cast<const char*>(u8full.data()), u8full.size()),
        .is_directory = is_dir,
        .size_bytes = item_ec ? 0 : size,
    });
  }
  if (ec) {
    out.error = ec.message();
    return out;
  }
  std::ranges::sort(out.entries, [](const DirectoryEntryItem& a, const DirectoryEntryItem& b) {
    if (a.is_directory != b.is_directory) return a.is_directory > b.is_directory;
    return LowerAscii(a.name) < LowerAscii(b.name);
  });
  return out;
}

ButtonStyle CompactChipButton(ButtonStyle style, const ColorScheme& colors, bool active = false) {
  style.normal.background = active ? colors.primary_container : colors.surface_container_high;
  style.disabled.background = colors.surface_container;
  style.label_style = {Font::System(12.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Medium),
                       active ? colors.on_primary_container : colors.on_surface};
  style.padding = EdgeInsets::Symmetric(10.0F, 5.0F);
  style.minimum_height = 28.0F;
  style.normal.corner_radii = CornerRadii{7.0F};
  return style;
}

Color GitStatusColor(std::string_view status, const ThemeSpec& theme) {
  const auto& colors = theme.colors;
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  if (status.find('D') != std::string_view::npos) return colors.error;
  if (status.find('A') != std::string_view::npos || status == "??") {
    return dark ? Color::Rgb(110, 214, 152) : Color::Rgb(24, 134, 72);
  }
  if (status.find('R') != std::string_view::npos) return colors.primary;
  return dark ? Color::Rgb(240, 186, 98) : Color::Rgb(186, 114, 14);
}

std::string UnquoteGitPath(std::string_view raw) {
  if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"') {
    std::string out;
    out.reserve(raw.size() - 2);
    for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
      if (raw[i] == '\\' && i + 2 < raw.size()) {
        ++i;
      }
      out.push_back(raw[i]);
    }
    return out;
  }
  return std::string(raw);
}

// --- Files Explorer Tab (Native Expandable TreeView) ---

struct FileTreeNode {
  std::string name;
  std::string full_path;
  std::string key_suffix;
  std::string rel_dir;
  bool is_directory = false;
  std::uintmax_t size_bytes = 0;

  bool operator==(const FileTreeNode&) const = default;
};

[[huxerui::composable]]
View FilesTabView(std::optional<std::filesystem::path> workspace_root, State<WorkbenchState> wb_state) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto picker = UseOptionalPreviewFilePicker();
  const auto tasks = UseTaskScope();
  const auto on_open_file = [wb_state](std::string path) {
    auto next = wb_state.Get();
    OpenFilePreviewTab(next, std::move(path));
    wb_state = std::move(next);
  };
  const auto root_str = workspace_root ? [&] {
    const auto u8 = workspace_root->u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
  }() : std::string{};

  using DirCache = std::map<std::string, std::vector<DirectoryEntryItem>>;
  const auto filter = UseState(TextEditingValue::FromText({}));
  const auto expanded_dirs = UseState(std::set<std::string>{});
  const auto dir_cache = UseState(std::make_shared<const DirCache>());
  const auto selected_path = UseState(std::string{});
  const auto loading = UseState(false);
  const auto root_error = UseState(std::string{});
  const auto reload_tick = UseState(0);

  const auto load_dir = [tasks, dir_cache, root_error](std::string dir_path_str, bool is_root) {
    if (dir_path_str.empty()) return;
    const auto fs_path = std::filesystem::u8path(dir_path_str);
    tasks.Launch([dir_path_str = std::move(dir_path_str), fs_path, dir_cache, root_error, is_root]() -> Task<void> {
      auto result = co_await RunWorker(ReadDirectoryEntriesSync, fs_path);
      if (is_root) root_error = result.error;
      auto next = std::make_shared<DirCache>(*dir_cache.Get());
      (*next)[dir_path_str] = std::move(result.entries);
      dir_cache = std::move(next);
      co_return;
    });
  };

  Lifecycle([root_str, tasks, dir_cache, expanded_dirs, loading, root_error]() -> std::function<void()> {
    if (root_str.empty()) {
      dir_cache = std::make_shared<const DirCache>();
      expanded_dirs = std::set<std::string>{};
      root_error = std::string{};
      loading = false;
      return [] {};
    }
    loading = true;
    const auto open_dirs = expanded_dirs.Get();
    auto task = tasks.Launch([root_str, open_dirs, dir_cache, loading, root_error]() -> Task<void> {
      auto fresh = co_await RunWorker([root_str, open_dirs]() {
        std::pair<std::string, std::shared_ptr<DirCache>> out;
        out.second = std::make_shared<DirCache>();
        auto root_res = ReadDirectoryEntriesSync(std::filesystem::u8path(root_str));
        out.first = std::move(root_res.error);
        (*out.second)[root_str] = std::move(root_res.entries);
        for (const auto& dir : open_dirs) {
          if (dir == root_str) continue;
          auto sub = ReadDirectoryEntriesSync(std::filesystem::u8path(dir));
          if (sub.error.empty()) (*out.second)[dir] = std::move(sub.entries);
        }
        return out;
      });
      root_error = std::move(fresh.first);
      dir_cache = std::shared_ptr<const DirCache>(std::move(fresh.second));
      loading = false;
      co_return;
    });
    return [task] { task.Cancel(); };
  }, root_str, reload_tick.Get());

  const auto open_external_picker = [picker, tasks, on_open_file] {
    if (!picker || !picker->CanOpenFiles()) return;
    tasks.Launch([picker, on_open_file]() -> Task<void> {
      auto selected = co_await picker->OpenFileAsync({});
      if (!selected) co_return;
      if (const auto local = selected->AsFile(); local && !local->Path().empty()) {
        on_open_file(local->Path());
      }
    });
  };

  if (root_str.empty()) {
    std::vector<View> empty_items{
        Text(::app::strings::ui_workbench_no_workspace)
            .Style({Font::System(13.0F), colors.on_surface_variant}),
    };
    if (picker && picker->CanOpenFiles()) {
      empty_items.push_back(ProvideEnvironment(
          CompactChipButton(UseEnvironment<ButtonStyle>(), colors, true),
          Button(::app::strings::ui_workbench_open_file).OnClick(open_external_picker).Key("workbench-files-open-any")));
    }
    return Column(std::move(empty_items))
        .With(Grow(), Spacing(12.0F), Padding(24.0F), Align(HorizontalAlignment::Center, VerticalAlignment::Center));
  }

  auto quiet_btn = UseEnvironment<ButtonStyle>();
  quiet_btn.normal.background = Color::Transparent();
  quiet_btn.label_style = {Font::System(11.5F), colors.on_surface_variant};
  quiet_btn.padding = EdgeInsets::Symmetric(6.0F, 3.0F);
  quiet_btn.minimum_height = 24.0F;
  quiet_btn.normal.corner_radii = CornerRadii{6.0F};
  quiet_btn.indication = PreviewRowIndication(theme, 6.0F);

  auto toolbar = Row{
      Text(FileNameFromPath(root_str), TextRole::Label)
          .Style({Font::System(12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface_variant})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(Grow(), Tooltip(root_str)),
      ProvideEnvironment(quiet_btn, Button(::app::strings::ui_workbench_refresh)
          .OnClick([reload_tick] { reload_tick = reload_tick.Get() + 1; })
          .Key("workbench-files-refresh")),
  }.With(Spacing(6.0F), Padding(EdgeInsets{.top = 6.0F, .right = 8.0F, .bottom = 4.0F, .left = 12.0F}),
      CrossAlign(CrossAxisAlignment::Center));

  auto field_style = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);
  field_style.label_placement = TextFieldLabelPlacement::Hidden;
  field_style.outlined.minimum_height = 30.0F;
  field_style.padding = EdgeInsets::Symmetric(9.0F, 5.0F);
  field_style.text_style = {Font::System(12.5F), colors.on_surface};
  field_style.placeholder_style = {Font::System(12.5F), colors.on_surface_variant};

  const auto cache = dir_cache.Get();
  const auto expanded = expanded_dirs.Get();
  const auto sel = selected_path.Get();
  const std::string query = LowerAscii(filter->text);

  // Capture shared_ptr `cache` by VALUE so TreeView::Children never holds a dangling stack reference!
  const auto make_nodes = [cache](const std::string& dir_key, const std::string& prefix) {
    std::vector<FileTreeNode> out;
    if (!cache) return out;
    const auto it = cache->find(dir_key);
    if (it == cache->end()) return out;
    out.reserve(it->second.size());
    for (const auto& entry : it->second) {
      out.push_back(FileTreeNode{
          .name = entry.name,
          .full_path = entry.full_path,
          .key_suffix = prefix.empty() ? entry.name : (prefix + "/" + entry.name),
          .rel_dir = prefix,
          .is_directory = entry.is_directory,
          .size_bytes = entry.size_bytes,
      });
    }
    return out;
  };

  std::vector<FileTreeNode> roots;
  if (query.empty()) {
    roots = make_nodes(root_str, {});
  } else if (cache) {
    // Collect matching nodes from all loaded directories in the workspace
    std::function<void(const std::string&, const std::string&)> collect =
        [&](const std::string& dir_key, const std::string& prefix) {
          const auto it = cache->find(dir_key);
          if (it == cache->end()) return;
          for (const auto& entry : it->second) {
            const std::string rel = prefix.empty() ? entry.name : (prefix + "/" + entry.name);
            if (LowerAscii(entry.name).find(query) != std::string::npos ||
                LowerAscii(rel).find(query) != std::string::npos) {
              roots.push_back(FileTreeNode{
                  .name = entry.name,
                  .full_path = entry.full_path,
                  .key_suffix = rel,
                  .rel_dir = prefix,
                  .is_directory = false, // flat filtered result
                  .size_bytes = entry.size_bytes,
              });
            }
            if (entry.is_directory && cache->contains(entry.full_path)) {
              collect(entry.full_path, rel);
            }
          }
        };
    collect(root_str, {});
  }

  const auto folder_tint = dark ? Color::Rgb(218, 178, 118) : Color::Rgb(168, 114, 42);
  const auto image_tint = dark ? Color::Rgb(142, 204, 168) : Color::Rgb(34, 128, 84);
  const auto doc_tint = dark ? Color::Rgb(152, 182, 232) : Color::Rgb(54, 102, 178);
  const auto word_tint = dark ? Color::Rgb(124, 176, 248) : Color::Rgb(34, 96, 198);
  const auto sheet_tint = dark ? Color::Rgb(118, 214, 154) : Color::Rgb(26, 134, 74);
  const auto slide_tint = dark ? Color::Rgb(242, 166, 114) : Color::Rgb(198, 92, 34);

  TreeViewStyle tree_style = UseEnvironment<TreeViewStyle>();
  tree_style.background = Color::Transparent();
  tree_style.foreground = colors.on_surface_variant;
  tree_style.selected_background = colors.primary_container;
  tree_style.active_background = PreviewTint(colors.surface, colors.on_surface, 0.06F);
  tree_style.focus_indicator = Color::Transparent();
  tree_style.item_extent = 28.0F;
  tree_style.indentation = 16.0F;
  tree_style.indicator_size = 11.0F;
  tree_style.item_padding = 6.0F;
  tree_style.indication = PreviewRowIndication(theme, 6.0F);

  const auto toggle_folder = [expanded_dirs, dir_cache, load_dir](const FileTreeNode& node, bool open) {
    if (!node.is_directory) return;
    auto next = expanded_dirs.Get();
    if (open) {
      next.insert(node.full_path);
      const auto cur = dir_cache.Get();
      if (!cur || !cur->contains(node.full_path)) {
        load_dir(node.full_path, false);
      }
    } else {
      next.erase(node.full_path);
    }
    expanded_dirs = std::move(next);
  };

  View list_body = loading.Get() && roots.empty()
      ? View(Text(::app::strings::ui_workbench_loading, TextRole::Label)
            .Style({Font::System(12.5F), colors.on_surface_variant}).With(Padding(16.0F)))
      : !root_error.Get().empty()
      ? View(Text(root_error.Get(), TextRole::Label)
            .Style({Font::System(12.5F), colors.error}).With(Padding(16.0F)))
      : roots.empty()
      ? View(Text(::app::strings::ui_workbench_empty_folder, TextRole::Label)
            .Style({Font::System(12.5F), colors.on_surface_variant}).With(Padding(16.0F)))
      : View(TreeView<FileTreeNode>(
            std::move(roots),
            [colors, folder_tint, image_tint, doc_tint, word_tint, sheet_tint, slide_tint, sel, filtering = !query.empty()](const FileTreeNode& node) -> View {
              const bool is_selected = sel == node.full_path;
              ImageResource icon = ::app::images::code;
              Color tint = colors.on_surface_variant;
              if (node.is_directory) {
                icon = ::app::images::folder;
                tint = folder_tint;
              } else {
                switch (ClassifyWorkbenchFile(node.name)) {
                  case WorkbenchFileKind::Video:
                  case WorkbenchFileKind::Audio:
                    icon = ::app::images::media_play;
                    tint = colors.primary;
                    break;
                  case WorkbenchFileKind::Image:
                    icon = ::app::images::design;
                    tint = image_tint;
                    break;
                  case WorkbenchFileKind::Word:
                    icon = ::app::images::code;
                    tint = word_tint;
                    break;
                  case WorkbenchFileKind::Spreadsheet:
                    icon = ::app::images::code;
                    tint = sheet_tint;
                    break;
                  case WorkbenchFileKind::Presentation:
                    icon = ::app::images::slides;
                    tint = slide_tint;
                    break;
                  case WorkbenchFileKind::Markdown:
                  case WorkbenchFileKind::Pdf:
                    icon = ::app::images::code;
                    tint = doc_tint;
                    break;
                  case WorkbenchFileKind::Code:
                    icon = ::app::images::code;
                    tint = colors.on_surface_variant;
                    break;
                }
              }
              std::string tip = node.full_path;
              if (!node.is_directory && node.size_bytes > 0) {
                tip += " (" + FormatByteSize(node.size_bytes) + ")";
              }
              std::vector<View> cols{
                  Image(icon).Tint(is_selected ? colors.on_primary_container : tint)
                      .With(Frame{.width = 14.0F, .height = 14.0F}),
                  Text(node.name)
                      .Style({Font::System(12.5F).WithWeight(node.is_directory ? FontWeight::Medium : FontWeight::Regular),
                              is_selected ? colors.on_primary_container : colors.on_surface})
                      .LineLimit(1).Overflow(TextOverflow::Ellipsis)
                      .With(Grow()),
              };
              if (filtering && !node.rel_dir.empty()) {
                cols.push_back(Text(node.rel_dir, TextRole::Label)
                    .Style({Font::System(11.0F), colors.on_surface_variant})
                    .LineLimit(1).Overflow(TextOverflow::Ellipsis));
              }
              return Row(std::move(cols))
                  .With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(4.0F, 0.0F)),
                      CrossAlign(CrossAxisAlignment::Center), Tooltip(std::move(tip)))
                  .Key("workbench-file/" + node.key_suffix);
            },
            [expanded, sel, filtering = !query.empty()](const FileTreeNode& node) -> TreeItemInfo {
              const bool expandable = !filtering && node.is_directory;
              return TreeItemInfo{
                  .label = node.name,
                  .enabled = true,
                  .expandable = expandable,
                  .expanded = expandable && expanded.contains(node.full_path),
                  .selected = sel == node.full_path,
              };
            })
            .Children([make_nodes, filtering = !query.empty()](const FileTreeNode& node) -> std::vector<FileTreeNode> {
              if (filtering || !node.is_directory) return {};
              return make_nodes(node.full_path, node.key_suffix);
            })
            .DisclosureIcon(::app::images::chevron_right)
            .ItemExtent(28.0F)
            .Style(tree_style)
            .OnExpandedChanged([toggle_folder](const FileTreeNode& node, bool open) {
              toggle_folder(node, open);
            })
            .OnSelectionChanged([selected_path, on_open_file](const FileTreeNode& node, bool is_selected) {
              if (!is_selected) return;
              selected_path = node.full_path;
              if (!node.is_directory) {
                on_open_file(node.full_path);
              }
            })
            .OnActivated([expanded_dirs, toggle_folder, selected_path, on_open_file](const FileTreeNode& node) {
              selected_path = node.full_path;
              if (node.is_directory) {
                const bool currently_open = expanded_dirs.Get().contains(node.full_path);
                toggle_folder(node, !currently_open);
              } else {
                on_open_file(node.full_path);
              }
            })
            .With(Grow(), Padding(EdgeInsets::Symmetric(4.0F, 4.0F)))
            .Key("workbench-files-tree"));

  return Column{
      std::move(toolbar),
      ProvideEnvironment(field_style,
          TextField(filter).Placeholder(::app::strings::ui_workbench_filter_files)
              .Variant(TextFieldVariant::Outlined)
              .OnChanged([filter](const TextEditingValue& next) { filter = next; })
              .With(Padding(EdgeInsets{.top = 0.0F, .right = 10.0F, .bottom = 6.0F, .left = 10.0F}))
              .Key("workbench-files-filter")),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      std::move(list_body).With(Grow()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-files-view");
}

// --- Git Changes / Diff Tab ---

struct GitChangesSnapshot {
  bool is_repo = true;
  std::vector<GitChangedFile> files;
  std::string error;

  bool operator==(const GitChangesSnapshot&) const = default;
};

bool HasGitRepository(const std::filesystem::path& start) {
  std::error_code ec;
  auto current = std::filesystem::weakly_canonical(start, ec);
  if (ec || current.empty()) current = start;
  for (int depth = 0; depth < 32 && !current.empty(); ++depth) {
    if (std::filesystem::exists(current / ".git", ec)) return true;
    const auto parent = current.parent_path();
    if (parent == current) break;
    current = parent;
  }
  return false;
}

[[huxerui::composable]]
View ChangesTabView(std::optional<std::filesystem::path> workspace_root, File scratch_dir) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto tasks = UseTaskScope();
  const auto status = UseState(GitChangesSnapshot{});
  const auto selected_path = UseState(std::string{});
  const auto diff_text = UseState(std::string{});
  const auto diff_loading = UseState(false);
  const auto loading = UseState(false);
  const auto refresh_tick = UseState(0);

  const std::string root_key = workspace_root ? [&] {
    const auto u8 = workspace_root->u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
  }() : std::string{};

  Lifecycle([workspace_root, scratch_dir, tasks, status, loading, selected_path, diff_text]() -> std::function<void()> {
    if (!workspace_root) {
      status = GitChangesSnapshot{};
      selected_path = std::string{};
      diff_text = std::string{};
      return [] {};
    }
    loading = true;
    const auto root = *workspace_root;
    auto task = tasks.Launch([root, scratch_dir, status, loading, selected_path, diff_text]() -> Task<void> {
      const bool is_git = co_await RunWorker(HasGitRepository, root);
      if (!is_git) {
        loading = false;
        status = GitChangesSnapshot{.is_repo = false, .files = {}, .error = {}};
        co_return;
      }
      auto res = co_await RunWorker(RunGit, scratch_dir, root, std::vector<std::string>{"status", "--porcelain=v1"});
      loading = false;
      if (!res.Succeeded()) {
        status = GitChangesSnapshot{.is_repo = false, .files = {}, .error = res.Error().message};
        co_return;
      }
      if (res->exit_code != 0) {
        status = GitChangesSnapshot{.is_repo = false, .files = {}, .error = {}};
        co_return;
      }
      auto parsed = ParseGitStatusPorcelain(res->output);
      const bool had_selected = !selected_path.Get().empty() &&
          std::ranges::any_of(parsed, [&](const GitChangedFile& f) { return f.path == selected_path.Get(); });
      if (!had_selected) {
        selected_path = parsed.empty() ? std::string{} : parsed.front().path;
        diff_text = std::string{};
      }
      status = GitChangesSnapshot{.is_repo = true, .files = std::move(parsed), .error = {}};
      co_return;
    });
    return [task] { task.Cancel(); };
  }, root_key, refresh_tick.Get());

  const auto chosen = selected_path.Get();
  Lifecycle([workspace_root, scratch_dir, tasks, chosen, status, diff_text, diff_loading]() -> std::function<void()> {
    if (!workspace_root || chosen.empty()) {
      diff_text = std::string{};
      diff_loading = false;
      return [] {};
    }
    diff_loading = true;
    const auto root = *workspace_root;
    bool untracked = false;
    for (const auto& f : status->files) {
      if (f.path == chosen && f.status == "??") {
        untracked = true;
        break;
      }
    }
    auto task = tasks.Launch([root, scratch_dir, chosen, untracked, diff_text, diff_loading]() -> Task<void> {
      std::string out = co_await RunWorker([root, scratch_dir, chosen, untracked]() {
        std::string result;
        if (untracked) {
          std::ifstream in(root / std::filesystem::u8path(chosen), std::ios::binary);
          std::string line;
          std::size_t count = 0;
          while (std::getline(in, line) && count < 250) {
            result += "+" + line + "\n";
            ++count;
          }
        } else {
          auto res = RunGit(scratch_dir, root, {"diff", "--no-color", "--", chosen});
          if (res.Succeeded() && !res->output.empty()) {
            result = std::move(res->output);
          } else {
            auto staged = RunGit(scratch_dir, root, {"diff", "--cached", "--no-color", "--", chosen});
            if (staged.Succeeded()) result = std::move(staged->output);
          }
        }
        if (result.size() > 128 * 1024) {
          result.resize(128 * 1024);
          result += "\n... (diff truncated)\n";
        }
        return result;
      });
      diff_text = std::move(out);
      diff_loading = false;
      co_return;
    });
    return [task] { task.Cancel(); };
  }, root_key, chosen, refresh_tick.Get());

  if (!workspace_root) {
    return Column{
        Text(::app::strings::ui_workbench_no_workspace)
            .Style({Font::System(13.0F), colors.on_surface_variant}),
    }.With(Grow(), Padding(24.0F), Align(HorizontalAlignment::Center, VerticalAlignment::Center));
  }

  auto quiet_btn = UseEnvironment<ButtonStyle>();
  quiet_btn.normal.background = Color::Transparent();
  quiet_btn.label_style = {Font::System(11.5F), colors.on_surface_variant};
  quiet_btn.padding = EdgeInsets::Symmetric(6.0F, 3.0F);
  quiet_btn.minimum_height = 24.0F;
  quiet_btn.normal.corner_radii = CornerRadii{6.0F};
  quiet_btn.indication = PreviewRowIndication(theme, 6.0F);
  const auto snap = status.Get();
  std::vector<View> header{
      Text(std::to_string(snap.files.size()) + " ", TextRole::Label)
          .Style({Font::System(12.0F).WithWeight(FontWeight::SemiBold), colors.primary}),
      Text(::app::strings::ui_changed_files, TextRole::Label)
          .Style({Font::System(12.0F), colors.on_surface_variant})
          .With(Grow()),
      ProvideEnvironment(quiet_btn, Button(::app::strings::ui_workbench_refresh)
          .OnClick([refresh_tick] { refresh_tick = refresh_tick.Get() + 1; })
          .Key("workbench-changes-refresh")),
  };

  if (loading.Get()) {
    return Column{
        Row(std::move(header)).With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
            CrossAlign(CrossAxisAlignment::Center)),
        ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
        Text(::app::strings::ui_workbench_loading, TextRole::Label)
            .Style({Font::System(12.5F), colors.on_surface_variant}).With(Padding(16.0F)),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-changes-view");
  }

  if (!snap.is_repo) {
    return Column{
        Row(std::move(header)).With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
            CrossAlign(CrossAxisAlignment::Center)),
        ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
        Text(::app::strings::ui_workbench_not_git_repo, TextRole::Label)
            .Style({Font::System(13.0F), colors.on_surface_variant}).With(Padding(20.0F)),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-changes-view");
  }

  if (snap.files.empty()) {
    return Column{
        Row(std::move(header)).With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
            CrossAlign(CrossAxisAlignment::Center)),
        ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
        Text(::app::strings::ui_workbench_no_changes, TextRole::Label)
            .Style({Font::System(13.0F), colors.on_surface_variant}).With(Padding(20.0F)),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-changes-view");
  }

  std::vector<View> file_rows;
  for (const auto& file : snap.files) {
    const bool is_selected = file.path == chosen;
    const auto badge_color = GitStatusColor(file.status, theme);
    file_rows.push_back(Row{
        Text(file.status, TextRole::Label)
            .Style({Font::Monospace(11.0F).WithWeight(FontWeight::SemiBold), badge_color})
            .With(Frame{.min_width = 22.0F}),
        Text(file.path)
            .Style({Font::System(12.5F), is_selected ? colors.on_primary_container : colors.on_surface})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis)
            .With(Grow(), Tooltip(file.path)),
    }.OnClick([selected_path, path = file.path] { selected_path = path; })
        .With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 6.0F)), Frame{.min_height = 30.0F},
            CornerRadius(7.0F), Background(is_selected ? colors.primary_container : Color::Transparent()),
            CrossAlign(CrossAxisAlignment::Center), PreviewRowIndication(theme, 7.0F),
            PointerCursor(PointerCursorKind::Hand), Semantics{.role = SemanticRole::Button, .label = file.path})
        .Key("workbench-change/" + file.path));
  }

  std::vector<View> diff_lines;
  const auto& raw_diff = diff_text.Get();
  if (diff_loading.Get()) {
    diff_lines.push_back(Text(::app::strings::ui_workbench_loading, TextRole::Label)
        .Style({Font::System(12.0F), colors.on_surface_variant}).With(Padding(12.0F)));
  } else if (chosen.empty()) {
    diff_lines.push_back(Text(::app::strings::ui_workbench_select_diff, TextRole::Label)
        .Style({Font::System(12.0F), colors.on_surface_variant}).With(Padding(12.0F)));
  } else if (raw_diff.empty()) {
    diff_lines.push_back(Text(::app::strings::ui_workbench_diff_empty, TextRole::Label)
        .Style({Font::System(12.0F), colors.on_surface_variant}).With(Padding(12.0F)));
  } else {
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    const Color add_bg = dark ? Color::Rgb(34, 94, 58, 0.34F) : Color::Rgb(220, 248, 230);
    const Color add_fg = dark ? Color::Rgb(152, 232, 178) : Color::Rgb(16, 110, 56);
    const Color del_bg = dark ? Color::Rgb(126, 42, 48, 0.36F) : Color::Rgb(254, 226, 228);
    const Color del_fg = dark ? Color::Rgb(246, 158, 162) : Color::Rgb(168, 34, 42);
    const Color hunk_bg = dark ? Color::Rgb(42, 68, 108, 0.30F) : Color::Rgb(230, 240, 254);
    const Color hunk_fg = colors.primary;

    std::size_t pos = 0;
    std::size_t rendered = 0;
    while (pos < raw_diff.size() && rendered < 250) {
      const auto end = raw_diff.find('\n', pos);
      std::string_view line = end == std::string::npos
          ? std::string_view(raw_diff).substr(pos)
          : std::string_view(raw_diff).substr(pos, end - pos);
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      pos = end == std::string::npos ? raw_diff.size() : end + 1;
      ++rendered;

      Color fg = colors.on_surface;
      std::optional<Color> bg;
      if (line.starts_with("@@")) {
        fg = hunk_fg;
        bg = hunk_bg;
      } else if (line.starts_with("+") && !line.starts_with("+++")) {
        fg = add_fg;
        bg = add_bg;
      } else if (line.starts_with("-") && !line.starts_with("---")) {
        fg = del_fg;
        bg = del_bg;
      } else if (line.starts_with("diff ") || line.starts_with("index ") || line.starts_with("---") || line.starts_with("+++")) {
        fg = colors.on_surface_variant;
      }
      View row = Text(line.empty() ? std::string(" ") : std::string(line))
          .Style({Font::Monospace(12.0F), fg})
          .With(Padding(EdgeInsets::Symmetric(10.0F, 1.5F)));
      if (bg) row = std::move(row).With(Background(*bg));
      diff_lines.push_back(std::move(row));
    }
  }

  return Column{
      Row(std::move(header)).With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
          CrossAlign(CrossAxisAlignment::Center)),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      ScrollView(Column(std::move(file_rows))
          .With(Spacing(2.0F), Padding(EdgeInsets::Symmetric(8.0F, 6.0F)), CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Frame{.min_height = 84.0F, .max_height = 200.0F}),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      SelectionArea(ScrollView(Column(std::move(diff_lines))
          .With(Padding(EdgeInsets::Symmetric(0.0F, 6.0F)), CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Grow(), Background(colors.surface_container_low))),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-changes-view");
}

// --- Embedded Terminal Tab ---

[[huxerui::composable]]
View TerminalTabView(std::string cwd, std::optional<std::filesystem::path> workspace_root) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto tasks = UseTaskScope();
  const auto background = UseApplicationTaskScope();
  const auto session = UseState(std::optional<term::TerminalSession>{});
  const auto error = UseState(std::string{});
  const auto restart_tick = UseState(0);

  const std::optional<std::filesystem::path> effective_cwd = !cwd.empty()
      ? std::optional<std::filesystem::path>{std::filesystem::u8path(cwd)}
      : workspace_root;

  Lifecycle([effective_cwd, tasks, background, session, error] {
    auto alive = std::make_shared<bool>(true);
    auto opened_session = std::make_shared<std::optional<term::TerminalSession>>();
    error = std::string{};
    tasks.Launch([effective_cwd, session, error, alive, opened_session, background]() -> Task<void> {
      term::TerminalShellOptions shell{};
#ifdef _WIN32
      shell.executable = "powershell.exe";
      shell.arguments = {"-NoLogo"};
#else
      shell.executable = "/bin/sh";
#endif
      shell.working_directory = effective_cwd;
      auto res = co_await term::OpenShellAsync(std::move(shell));
      if (!*alive) {
        if (res.Succeeded()) {
          auto s = std::move(res).Value();
          background.Launch([s]() -> Task<void> { static_cast<void>(co_await s.CloseAsync()); });
        }
        co_return;
      }
      if (!res.Succeeded()) {
        error = res.Error().message;
        co_return;
      }
      auto s = std::move(res).Value();
      *opened_session = s;
      session = std::move(s);
    });
    return [alive, opened_session, session, background] {
      *alive = false;
      if (opened_session->has_value()) {
        auto s = std::move(*opened_session);
        opened_session->reset();
        background.Launch([s = std::move(*s)]() -> Task<void> { static_cast<void>(co_await s.CloseAsync()); });
      }
      session = std::nullopt;
    };
  }, restart_tick.Get());

  const auto current = session.Get();
  const auto snap = current ? std::optional<term::TerminalSnapshot>{current->Snapshot()} : std::nullopt;
  const bool exited = snap && (snap->status == term::TerminalStatus::Exited ||
                               snap->status == term::TerminalStatus::Closed ||
                               snap->status == term::TerminalStatus::Failed);

  term::TerminalStyle term_style{};
  term_style.font = Font::Monospace(13.0F);
  term_style.background = theme.brightness == ThemeBrightness::Dark ? Color::Rgb(16, 17, 20) : Color::Rgb(248, 249, 251);
  term_style.foreground = colors.on_surface;
  term_style.cursor = colors.primary;

  View body = !error.Get().empty()
      ? View(Text(error.Get(), TextRole::Label)
            .Style({Font::System(12.5F), colors.error}).With(Padding(16.0F)))
      : !current
      ? View(Text(::app::strings::ui_workbench_terminal_starting, TextRole::Label)
            .Style({Font::System(12.5F), colors.on_surface_variant}).With(Padding(16.0F)))
      : View(term::Terminal(*current, term_style, {.auto_focus = false})
            .With(Grow(), Padding(EdgeInsets::Symmetric(8.0F, 6.0F)), Background(*term_style.background))
            .Key("workbench-terminal-grid"));

  std::vector<View> items;
  if (exited || !error.Get().empty()) {
    const auto chip = CompactChipButton(UseEnvironment<ButtonStyle>(), colors);
    items.push_back(Row{
        Text(::app::strings::ui_workbench_terminal_exited, TextRole::Label)
            .Style({Font::System(12.0F), colors.on_surface_variant}).With(Grow()),
        ProvideEnvironment(chip, Button(::app::strings::ui_workbench_terminal_restart)
            .OnClick([restart_tick] { restart_tick = restart_tick.Get() + 1; })
            .Key("workbench-terminal-restart")),
    }.With(Spacing(8.0F), Padding(EdgeInsets::Symmetric(10.0F, 6.0F)), CrossAlign(CrossAxisAlignment::Center)));
    items.push_back(ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()));
  }
  items.push_back(std::move(body).With(Grow()));
  return Column(std::move(items)).With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-terminal-view");
}

// --- Image Preview ---

[[huxerui::composable]]
View ImagePreviewView(std::string path) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto tasks = UseTaskScope();
  const auto asset = UseState(std::optional<ImageAsset>{});
  const auto file_bytes = UseState(std::uintmax_t{0});
  const auto error = UseState(std::string{});
  const auto zoom = UseState(0.0F); // 0.0F means Fit

  Lifecycle([path, tasks, asset, file_bytes, error] {
    asset = std::nullopt;
    error = std::string{};
    tasks.Launch([path, asset, file_bytes, error]() -> Task<void> {
      auto raw = co_await File(path).ReadBytesAsync();
      if (!raw.Succeeded()) {
        error = raw.Error().message;
        co_return;
      }
      file_bytes = raw->size();
      try {
        auto img = ImageAsset::CopyEncoded(raw.Value());
        if (img.HasValue()) {
          asset = std::move(img);
        } else {
          error = "Unsupported image format";
        }
      } catch (const std::exception& ex) {
        error = ex.what();
      }
    });
    return [] {};
  }, path);

  const auto chip = CompactChipButton(UseEnvironment<ButtonStyle>(), colors);
  auto quiet_zoom = UseEnvironment<ButtonStyle>();
  quiet_zoom.normal.background = Color::Transparent();
  quiet_zoom.label_style = {Font::Monospace(11.5F), colors.on_surface_variant};
  quiet_zoom.padding = EdgeInsets::Symmetric(7.0F, 3.0F);
  quiet_zoom.minimum_height = 24.0F;
  quiet_zoom.normal.corner_radii = CornerRadii{6.0F};
  quiet_zoom.indication = PreviewRowIndication(theme, 6.0F);

  std::string meta;
  if (const auto img = asset.Get()) {
    meta = std::to_string(img->PixelWidth()) + " \xc3\x97 " + std::to_string(img->PixelHeight()) +
           " \xc2\xb7 " + FormatByteSize(file_bytes.Get());
  }
  const auto z = zoom.Get();
  std::vector<View> toolbar{
      Text(meta.empty() ? FileNameFromPath(path) : meta, TextRole::Label)
          .Style({Font::System(11.5F), colors.on_surface_variant})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
      ProvideEnvironment(quiet_zoom, Button("-").OnClick([zoom] {
        const float cur = zoom.Get() <= 0.0F ? 1.0F : zoom.Get();
        zoom = std::max(0.25F, cur - 0.25F);
      })),
      ProvideEnvironment(quiet_zoom,
          Button(z <= 0.0F ? StringVariant(::app::strings::ui_workbench_image_fit)
                           : StringVariant(std::to_string(static_cast<int>(std::round(z * 100.0F))) + "%"))
              .OnClick([zoom] { zoom = zoom.Get() <= 0.0F ? 1.0F : 0.0F; })),
      ProvideEnvironment(quiet_zoom, Button("+").OnClick([zoom] {
        const float cur = zoom.Get() <= 0.0F ? 1.0F : zoom.Get();
        zoom = std::min(4.0F, cur + 0.25F);
      })),
  };

  View body = !error.Get().empty()
      ? View(Column{
            Text(error.Get(), TextRole::Label).Style({Font::System(12.5F), colors.on_surface_variant}),
            CanOpenLocalPages()
                ? ProvideEnvironment(chip, Button(::app::strings::ui_workbench_open_external)
                      .OnClick([path] { OpenLocalPage(File(path)); }))
                : View(Spacer()),
        }.With(Grow(), Spacing(10.0F), Padding(20.0F), Align(HorizontalAlignment::Center, VerticalAlignment::Center)))
      : !asset.Get()
      ? View(Text(::app::strings::ui_workbench_loading, TextRole::Label)
            .Style({Font::System(12.5F), colors.on_surface_variant})
            .With(Grow(), Align(HorizontalAlignment::Center, VerticalAlignment::Center)))
      : [&]() -> View {
          const auto img = *asset.Get();
          if (z <= 0.0F) {
            return Column{
                Image(img).Fit(ImageFit::Contain).With(Grow()),
            }.With(Grow(), Padding(14.0F), Background(colors.surface_container_low),
                CrossAlign(CrossAxisAlignment::Stretch));
          }
          const auto natural = img.IntrinsicSize();
          return ScrollView(Column{
              Image(img).Fit(ImageFit::Contain)
                  .With(Frame{.width = std::max(32.0F, natural.width * z),
                              .height = std::max(32.0F, natural.height * z)}),
          }.With(Padding(16.0F), Align(HorizontalAlignment::Center, VerticalAlignment::Center)))
              .With(Grow(), Background(colors.surface_container_low));
        }();

  return Column{
      Row(std::move(toolbar)).With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 6.0F)),
          CrossAlign(CrossAxisAlignment::Center)),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      std::move(body).With(Grow()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-image-preview");
}

// --- Media (Video / Audio) Preview ---

[[huxerui::composable]]
View MediaPreviewView(std::string path, bool is_audio) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto chip = CompactChipButton(UseEnvironment<ButtonStyle>(), colors);

#if defined(AGENTKIT_PREVIEW_HAS_MEDIA)
  const auto player = media::UseMediaPlayer();
  const auto progress = UseState(media::MediaPlaybackProgress{});
  const auto error_msg = UseState(std::string{});
  const auto scrubbing = UseState(std::optional<float>{});

  player.OnProgress([progress](const media::MediaPlaybackProgress& value) {
    const auto prev = progress.Get();
    if (prev.duration != value.duration ||
        std::abs(value.position.count() - prev.position.count()) >= 0.2) {
      progress = value;
    }
  });
  player.OnError([error_msg](const media::MediaError& err) {
    error_msg = err.message;
  });

  Lifecycle([player, path, error_msg] {
    error_msg = std::string{};
    static_cast<void>(player.Prepare(media::MediaSource(File(path))));
    return [player] {
      static_cast<void>(player.Clear());
    };
  }, path);

  const auto state = player.Status();
  const bool playing = state.phase == media::MediaPlaybackPhase::Playing || state.play_when_ready;
  const double pos_sec = progress->position.count();
  const double dur_sec = progress->duration ? progress->duration->count() : 0.0;
  const float slider_max = dur_sec > 0.1 ? static_cast<float>(dur_sec) : 1.0F;
  const float slider_val = scrubbing.Get().value_or(
      static_cast<float>(std::clamp(pos_sec, 0.0, static_cast<double>(slider_max))));
  const bool can_seek = state.seekability == media::MediaSeekability::Seekable && dur_sec > 0.1;

  View surface = is_audio
      ? View(Column{
            Text(FileNameFromPath(path), TextRole::Title)
                .Style({Font::System(16.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                .LineLimit(2).Overflow(TextOverflow::Ellipsis),
            Text(FormatMediaSeconds(pos_sec) + " / " + FormatMediaSeconds(dur_sec), TextRole::Label)
                .Style({Font::Monospace(13.0F), colors.on_surface_variant}),
        }.With(Grow(), Spacing(8.0F), Padding(24.0F), Background(colors.surface_container_low),
            Align(HorizontalAlignment::Center, VerticalAlignment::Center)))
      : View(media::VideoSurface(player, {.fit = ImageFit::Contain})
            .With(Grow(), Frame{.min_height = 220.0F}, Background(Color::Rgb(12, 13, 16))));

  std::vector<View> controls{
      ProvideEnvironment(CompactChipButton(UseEnvironment<ButtonStyle>(), colors, playing),
          Button(playing ? ::app::strings::ui_workbench_media_pause : ::app::strings::ui_workbench_media_play)
              .OnClick([player, playing] {
                if (playing) static_cast<void>(player.Pause());
                else static_cast<void>(player.Play());
              }).Key("workbench-media-play-toggle")),
      Text(FormatMediaSeconds(pos_sec) + " / " + FormatMediaSeconds(dur_sec), TextRole::Label)
          .Style({Font::Monospace(11.5F), colors.on_surface_variant}),
      Spacer().With(Grow()),
      ProvideEnvironment(CompactChipButton(UseEnvironment<ButtonStyle>(), colors, state.muted),
          Button(state.muted ? ::app::strings::ui_workbench_media_unmute : ::app::strings::ui_workbench_media_mute)
              .OnClick([player, muted = state.muted] { static_cast<void>(player.SetMuted(!muted)); })),
  };

  std::vector<View> bottom{
      Slider(slider_val).Range(0.0F, slider_max)
          .OnChanged([scrubbing](float v) { scrubbing = v; })
          .OnCommitted([player, scrubbing](float v) {
            scrubbing = std::nullopt;
            static_cast<void>(player.SeekTo(media::MediaTime{static_cast<double>(v)}));
          })
          .OnCanceled([scrubbing] { scrubbing = std::nullopt; })
          .With(Enabled(can_seek)),
      Row(std::move(controls)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
  };
  if (!error_msg.Get().empty()) {
    bottom.push_back(Text(error_msg.Get(), TextRole::Label).Style({Font::System(12.0F), colors.error}));
  }

  return Column{
      std::move(surface).With(Grow()),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      Column(std::move(bottom)).With(Spacing(8.0F), Padding(EdgeInsets::Symmetric(12.0F, 10.0F)),
          Background(colors.surface_container), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-media-preview");
#else
  std::vector<View> fallback{
      Text(FileNameFromPath(path), TextRole::Title)
          .Style({Font::System(15.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
      Text(::app::strings::ui_workbench_media_unavailable, TextRole::Label)
          .Style({Font::System(12.5F), colors.on_surface_variant}),
  };
  if (CanOpenLocalPages()) {
    fallback.push_back(ProvideEnvironment(chip, Button(::app::strings::ui_workbench_open_external)
        .OnClick([path] { OpenLocalPage(File(path)); })));
  }
  return Column(std::move(fallback))
      .With(Grow(), Spacing(10.0F), Padding(24.0F), Align(HorizontalAlignment::Center, VerticalAlignment::Center));
#endif
}

// --- Code & Markdown Preview ---

[[huxerui::composable]]
View TextOrMarkdownPreviewView(std::string path, bool is_markdown) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto tasks = UseTaskScope();
  const auto clipboard = UseApplication().Clipboard();
  const auto controller = ce::UseCodeEditor();
  const auto content = UseState(std::string{});
  const auto document = UseState(std::optional<ce::Document>{});
  const auto parsed_markdown = UseState(std::shared_ptr<const markdown::MarkdownDocument>{});
  const auto truncated = UseState(false);
  const auto loading = UseState(true);
  const auto error = UseState(std::string{});
  const auto show_rendered = UseState(is_markdown);

  Lifecycle([path, tasks, content, document, parsed_markdown, truncated, loading, error, is_markdown, show_rendered] {
    loading = true;
    error = std::string{};
    truncated = false;
    parsed_markdown = std::shared_ptr<const markdown::MarkdownDocument>{};
    show_rendered = is_markdown;
    auto task = tasks.Launch([path, content, document, parsed_markdown, truncated, loading, error, is_markdown]() -> Task<void> {
      constexpr std::size_t kMaxBytes = 512 * 1024;
      auto raw = co_await File(path).ReadStringAsync();
      if (!raw.Succeeded()) {
        loading = false;
        error = raw.Error().message;
        content = std::string{};
        document = std::nullopt;
        co_return;
      }
      std::string text = std::move(raw).Value();
      bool was_truncated = false;
      if (text.size() > kMaxBytes) {
        text.resize(kMaxBytes);
        was_truncated = true;
      }
      if (is_markdown) {
        auto parsed = co_await RunWorker([text]() {
          return std::make_shared<const markdown::MarkdownDocument>(
              markdown::ParseMarkdown(text, markdown::ParseOptions::GitHub()));
        });
        parsed_markdown = std::move(parsed);
      }
      truncated = was_truncated;
      document = ce::Document(text);
      content = std::move(text);
      loading = false;
    });
    return [task] { task.Cancel(); };
  }, path);

  View body = loading.Get()
      ? View(Text(::app::strings::ui_workbench_loading, TextRole::Label)
            .Style({Font::System(12.5F), colors.on_surface_variant}).With(Padding(16.0F)))
      : !error.Get().empty()
      ? View(Text(error.Get(), TextRole::Label)
            .Style({Font::System(12.5F), colors.error}).With(Padding(16.0F)))
      : (is_markdown && show_rendered.Get() && parsed_markdown.Get())
      ? [&]() -> View {
          markdown::MarkdownOptions md_opts{.selectable = true};
          return ScrollView(Column{markdown::Markdown(*parsed_markdown.Get(), std::move(md_opts))}
              .With(Padding(EdgeInsets::Symmetric(16.0F, 14.0F)), CrossAlign(CrossAxisAlignment::Stretch)))
              .With(Grow(), Background(colors.surface));
        }()
      : document.Get()
      ? [&]() -> View {
          ce::EditorOptions opts{.document = *document.Get()};
          opts.settings.read_only = true;
          opts.theme = ce::EditorTheme::FromThemeSpec(theme);
          return ce::CodeEditor(controller, std::move(opts)).With(Grow()).Key("workbench-code-editor");
        }()
      : View(Spacer());

  std::vector<View> column;
  if (is_markdown) {
    column.push_back(Row{
        ProvideEnvironment(CompactChipButton(UseEnvironment<ButtonStyle>(), colors, show_rendered.Get()),
            Button(::app::strings::ui_workbench_markdown_rendered).OnClick([show_rendered] { show_rendered = true; })),
        ProvideEnvironment(CompactChipButton(UseEnvironment<ButtonStyle>(), colors, !show_rendered.Get()),
            Button(::app::strings::ui_workbench_markdown_source).OnClick([show_rendered] { show_rendered = false; })),
        Spacer().With(Grow()),
    }.With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 6.0F)), CrossAlign(CrossAxisAlignment::Center)));
    column.push_back(ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()));
  }
  if (truncated.Get()) {
    column.push_back(Text(::app::strings::ui_workbench_file_truncated, TextRole::Label)
        .Style({Font::System(11.5F), colors.on_primary_container})
        .With(Padding(EdgeInsets::Symmetric(10.0F, 4.0F)), Background(colors.primary_container)));
  }
  column.push_back(std::move(body).With(Grow()));
  return Column(std::move(column)).With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("workbench-text-preview");
}

// --- File Preview Dispatcher ---

[[huxerui::composable]]
View FilePreviewTabView(std::string path) {
  switch (ClassifyWorkbenchFile(path)) {
    case WorkbenchFileKind::Image:
      return ImagePreviewView(std::move(path));
    case WorkbenchFileKind::Video:
      return MediaPreviewView(std::move(path), false);
    case WorkbenchFileKind::Audio:
      return MediaPreviewView(std::move(path), true);
    case WorkbenchFileKind::Pdf: {
      kit::ArtifactRef ref{.id = {"workbench-pdf/" + path}, .version = 1};
      return RenderPdfArtifactReview(std::move(ref), File(path));
    }
    case WorkbenchFileKind::Word:
    case WorkbenchFileKind::Spreadsheet:
    case WorkbenchFileKind::Presentation:
      return RenderOfficeWorkbenchView(std::move(path));
    case WorkbenchFileKind::Markdown:
      return TextOrMarkdownPreviewView(std::move(path), true);
    case WorkbenchFileKind::Code:
      return TextOrMarkdownPreviewView(std::move(path), false);
  }
  return TextOrMarkdownPreviewView(std::move(path), false);
}

// --- Multi-Tab Workbench Container ---

[[huxerui::composable]]
View WorkbenchPanel(State<WorkbenchState> state, std::optional<std::filesystem::path> workspace_root, File scratch_dir) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto picker = UseOptionalPreviewFilePicker();
  const auto tasks = UseTaskScope();
  const auto add_anchor = UseViewHandle();
  const auto add_menu = UseMenu();
  const auto current = state.Get();

  const auto open_file = [state](std::string path) {
    auto next = state.Get();
    OpenFilePreviewTab(next, std::move(path));
    state = std::move(next);
  };
  const auto pick_and_open_file = [picker, tasks, open_file] {
    if (!picker || !picker->CanOpenFiles()) return;
    tasks.Launch([picker, open_file]() -> Task<void> {
      auto selected = co_await picker->OpenFileAsync({});
      if (!selected) co_return;
      if (const auto local = selected->AsFile(); local && !local->Path().empty()) {
        open_file(local->Path());
      }
    });
  };

  // True flush IDE-style tab strip (flat surface-merged active tab + 2px primary bottom indicator)
  const auto* active_tab_ptr = FindActiveWorkbenchTab(current);
  const bool active_is_side_chat = active_tab_ptr && active_tab_ptr->kind == WorkbenchTabKind::SideChat;

  const auto tab_icon_for = [](const WorkbenchTab& tab) -> ImageResource {
    switch (tab.kind) {
      case WorkbenchTabKind::SideChat: return ::app::images::chat;
      case WorkbenchTabKind::Files: return ::app::images::folder;
      case WorkbenchTabKind::Changes: return ::app::images::git_diff;
      case WorkbenchTabKind::Terminal: return ::app::images::terminal;
      case WorkbenchTabKind::FilePreview: {
        const auto kind = ClassifyWorkbenchFile(tab.path);
        if (kind == WorkbenchFileKind::Video || kind == WorkbenchFileKind::Audio) return ::app::images::media_play;
        if (kind == WorkbenchFileKind::Presentation) return ::app::images::slides;
        return ::app::images::code;
      }
    }
    return ::app::images::code;
  };

  std::vector<View> tab_chips;
  std::size_t active_index = 0;
  for (std::size_t i = 0; i < current.tabs.size(); ++i) {
    const auto& tab = current.tabs[i];
    const bool active = tab.id == current.active_tab_id;
    if (active) active_index = i;

    StringVariant tab_label = [&]() -> StringVariant {
      switch (tab.kind) {
        case WorkbenchTabKind::SideChat:
          return tab.title.empty() ? StringVariant(::app::strings::ui_side_chat) : StringVariant(tab.title);
        case WorkbenchTabKind::Files: return ::app::strings::ui_workbench_files;
        case WorkbenchTabKind::Changes: return ::app::strings::ui_workbench_changes;
        case WorkbenchTabKind::Terminal:
          return tab.title.empty() ? StringVariant(::app::strings::ui_workbench_terminal) : StringVariant(tab.title);
        case WorkbenchTabKind::FilePreview: return tab.title;
      }
      return tab.title;
    }();

    IconButtonStyle close_btn = UseEnvironment<IconButtonStyle>();
    close_btn.icon_size = 11.0F;
    close_btn.minimum_interactive_size = close_btn.state_layer_size = 18.0F;
    close_btn.normal.corner_radii = CornerRadii{4.0F};
    close_btn.normal.foreground = active ? colors.on_surface_variant : PreviewTint(colors.surface_container_low, colors.on_surface_variant, 0.72F);

    const bool is_active_side_chat = active && tab.kind == WorkbenchTabKind::SideChat;
    auto close_icon = ProvideEnvironment(close_btn,
        IconButton(::app::images::close, ::app::strings::ui_close)
            .OnClick([state, id = tab.id] {
              auto next = state.Get();
              CloseWorkbenchTab(next, id);
              state = std::move(next);
            })
            .Key(is_active_side_chat ? std::string("side-chat-close") : ("workbench-tab-close/" + tab.id)));

    auto tab_select = Row{
        Image(tab_icon_for(tab))
            .Tint(active ? colors.primary : colors.on_surface_variant)
            .With(Frame{.width = 13.0F, .height = 13.0F}),
        Text(tab_label, TextRole::Label)
            .Style({Font::System(12.5F).WithWeight(active ? FontWeight::Medium : FontWeight::Regular),
                    active ? colors.on_surface : colors.on_surface_variant})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis)
            .With(Frame{.max_width = 124.0F}),
    }.OnClick([state, id = tab.id] {
      auto next = state.Get();
      SelectWorkbenchTab(next, id);
      state = std::move(next);
    }).With(Spacing(6.0F), Padding(EdgeInsets{.top = 0.0F, .right = 4.0F, .bottom = 0.0F, .left = 10.0F}),
        Frame{.height = 36.0F}, CrossAlign(CrossAxisAlignment::Center),
        PointerCursor(PointerCursorKind::Hand),
        Semantics{.role = SemanticRole::Tab, .label = tab_label})
        .Key("workbench-tab/" + tab.id);

    auto tab_face = Row{
        std::move(tab_select),
        std::move(close_icon),
    }.With(Spacing(0.0F), Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = 0.0F}),
        Frame{.height = 36.0F}, CrossAlign(CrossAxisAlignment::Center),
        PreviewRowIndication(theme, 0.0F));

    auto indicator = Canvas([color = active ? colors.primary : Color::Transparent()](PaintContext& ctx, Size sz) {
      if (color.alpha > 0.0F) ctx.DrawRect({0.0F, 0.0F, sz.width, sz.height}, color);
    }).With(Frame{.height = 2.0F});

    if (i > 0) {
      tab_chips.push_back(ProvideEnvironment(DividerStyle{PreviewHairline(colors)},
          Divider(Axis::Vertical).With(Padding(EdgeInsets::Symmetric(0.0F, 9.0F)))));
    }
    tab_chips.push_back(Column{
        std::move(tab_face),
        std::move(indicator),
    }.With(Background(active ? colors.surface : Color::Transparent()),
        CrossAlign(CrossAxisAlignment::Stretch)));
  }

  auto strip_icon_style = PreviewChromeIconStyle(theme);
  strip_icon_style.icon_size = 14.0F;
  strip_icon_style.minimum_interactive_size = strip_icon_style.state_layer_size = 28.0F;
  strip_icon_style.normal.corner_radii = CornerRadii{6.0F};

  auto add_menu_btn = ProvideEnvironment(
      strip_icon_style,
      IconButton(::app::images::add, ::app::strings::ui_workbench_add_tab)
          .OnClick([add_anchor, add_menu, state, workspace_root, picker, pick_and_open_file] {
            std::vector<MenuEntry> add_entries{
                MenuItem(::app::strings::ui_workbench_new_terminal, [state, workspace_root] {
                  auto next = state.Get();
                  std::string cwd;
                  if (workspace_root) {
                    const auto u8 = workspace_root->u8string();
                    cwd = std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
                  }
                  OpenTerminalTab(next, std::move(cwd));
                  state = std::move(next);
                }),
                MenuItem(::app::strings::ui_workbench_files, [state] {
                  auto next = state.Get();
                  OpenFilesTab(next);
                  state = std::move(next);
                }),
                MenuItem(::app::strings::ui_workbench_changes, [state] {
                  auto next = state.Get();
                  OpenChangesTab(next);
                  state = std::move(next);
                }),
            };
            if (picker && picker->CanOpenFiles()) {
              add_entries.emplace_back(MenuSection{});
              add_entries.emplace_back(MenuItem(::app::strings::ui_workbench_open_file, pick_and_open_file));
            }
            add_menu.Show(add_anchor, std::move(add_entries));
          })
          .With(add_anchor, Tooltip(::app::strings::ui_workbench_add_tab))
          .Key("workbench-add-tab"));

  auto expand_style = strip_icon_style;
  if (current.expanded) expand_style.normal.foreground = colors.primary;
  auto expand_btn = ProvideEnvironment(expand_style,
      IconButton(::app::images::expand, ::app::strings::ui_workbench_expand)
          .OnClick([state] {
            auto next = state.Get();
            next.expanded = !next.expanded;
            state = std::move(next);
          })
          .With(Tooltip(::app::strings::ui_workbench_expand))
          .Key("workbench-expand"));

  auto collapse_btn = ProvideEnvironment(strip_icon_style,
      IconButton(::app::images::chevron_right, ::app::strings::ui_workbench_collapse)
          .OnClick([state] {
            auto next = state.Get();
            next.collapsed = true;
            state = std::move(next);
          })
          .With(Tooltip(::app::strings::ui_workbench_collapse))
          .Key("workbench-collapse"));

  auto tab_bar = Row{
      ScrollView(Row(std::move(tab_chips)).With(Spacing(0.0F), CrossAlign(CrossAxisAlignment::Stretch)))
          .ScrollAxis(Axis::Horizontal).With(Grow()),
      Row{
          std::move(add_menu_btn),
          std::move(expand_btn),
          std::move(collapse_btn),
      }.With(Spacing(2.0F), Padding(EdgeInsets::Symmetric(6.0F, 0.0F)), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Spacing(0.0F), Frame{.min_height = 38.0F, .max_height = 38.0F},
      Background(colors.surface_container_low), CrossAlign(CrossAxisAlignment::Center)).Key("workbench-tab-bar");

  std::vector<View> pages;
  pages.reserve(current.tabs.size());
  for (const auto& tab : current.tabs) {
    const std::string page_key = "workbench-page/" + tab.id + "/" + std::to_string(tab.generation);
    switch (tab.kind) {
      case WorkbenchTabKind::SideChat:
        if (tab.side_chat && tab.side_chat->render) {
          pages.push_back(tab.side_chat->render([state, gen = tab.generation] {
            auto next = state.Get();
            CloseSideChatTab(next, gen);
            state = std::move(next);
          }).Key(page_key));
        } else {
          pages.push_back(Spacer().Key(page_key));
        }
        break;
      case WorkbenchTabKind::Files:
        pages.push_back(FilesTabView(workspace_root, state).Key(page_key));
        break;
      case WorkbenchTabKind::Changes:
        pages.push_back(ChangesTabView(workspace_root, scratch_dir).Key(page_key));
        break;
      case WorkbenchTabKind::Terminal:
        pages.push_back(TerminalTabView(tab.path, workspace_root).Key(page_key));
        break;
      case WorkbenchTabKind::FilePreview:
        pages.push_back(FilePreviewTabView(tab.path).Key(page_key));
        break;
    }
  }

  View inner = Column{
      std::move(tab_bar),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      pages.empty() ? View(Spacer().With(Grow()))
                    : IndexedPages(std::move(pages), active_index).With(Grow()),
  }.With(Grow(), Background(colors.surface), CrossAlign(CrossAxisAlignment::Stretch));
  if (active_is_side_chat) {
    inner = std::move(inner).Key("side-chat-pane");
  }
  return Column{std::move(inner).With(Grow())}
      .With(Grow(), Background(colors.surface), CrossAlign(CrossAxisAlignment::Stretch))
      .Key("workbench-panel");
}

} // namespace

WorkbenchFileKind ClassifyWorkbenchFile(std::string_view path) {
  const auto dot = path.find_last_of('.');
  const auto slash = path.find_last_of("/\\");
  if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
    return WorkbenchFileKind::Code;
  }
  const std::string ext = LowerAscii(path.substr(dot));
  if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
      ext == ".bmp" || ext == ".gif" || ext == ".svg" || ext == ".ico") {
    return WorkbenchFileKind::Image;
  }
  if (ext == ".mp4" || ext == ".mov" || ext == ".webm" || ext == ".mkv" ||
      ext == ".avi" || ext == ".m4v" || ext == ".wmv") {
    return WorkbenchFileKind::Video;
  }
  if (ext == ".mp3" || ext == ".wav" || ext == ".m4a" || ext == ".ogg" ||
      ext == ".flac" || ext == ".aac" || ext == ".opus") {
    return WorkbenchFileKind::Audio;
  }
  if (ext == ".pdf") {
    return WorkbenchFileKind::Pdf;
  }
  if (ext == ".docx") {
    return WorkbenchFileKind::Word;
  }
  if (ext == ".xlsx") {
    return WorkbenchFileKind::Spreadsheet;
  }
  if (ext == ".pptx") {
    return WorkbenchFileKind::Presentation;
  }
  if (ext == ".md" || ext == ".markdown" || ext == ".mdx") {
    return WorkbenchFileKind::Markdown;
  }
  return WorkbenchFileKind::Code;
}

std::vector<GitChangedFile> ParseGitStatusPorcelain(std::string_view output) {
  std::vector<GitChangedFile> result;
  std::size_t pos = 0;
  while (pos < output.size()) {
    const auto end = output.find('\n', pos);
    std::string_view line = end == std::string_view::npos
        ? output.substr(pos)
        : output.substr(pos, end - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    pos = end == std::string_view::npos ? output.size() : end + 1;
    if (line.size() < 4) continue;

    std::string status(line.substr(0, 2));
    // Collapse single-side spaces to a clean 1-2 char code (e.g. " M" -> "M", "??" -> "??").
    if (status == "??" || status == "!!") {
      // keep as-is
    } else {
      std::string compact;
      for (char ch : status) {
        if (ch != ' ') compact.push_back(ch);
      }
      status = compact.empty() ? "M" : std::move(compact);
    }

    std::string_view rest = line.substr(3);
    const auto arrow = rest.find(" -> ");
    if (arrow != std::string_view::npos) {
      result.push_back(GitChangedFile{
          .status = std::move(status),
          .path = UnquoteGitPath(rest.substr(arrow + 4)),
          .old_path = UnquoteGitPath(rest.substr(0, arrow)),
      });
    } else {
      result.push_back(GitChangedFile{
          .status = std::move(status),
          .path = UnquoteGitPath(rest),
          .old_path = {},
      });
    }
  }
  return result;
}

void OpenFilesTab(WorkbenchState& state) {
  state.collapsed = false;
  constexpr std::string_view kId = "files";
  for (const auto& tab : state.tabs) {
    if (tab.id == kId) {
      state.active_tab_id = tab.id;
      return;
    }
  }
  state.tabs.push_back(WorkbenchTab{.id = std::string(kId), .kind = WorkbenchTabKind::Files, .title = "Files"});
  state.active_tab_id = std::string(kId);
}

void OpenChangesTab(WorkbenchState& state) {
  state.collapsed = false;
  constexpr std::string_view kId = "changes";
  for (const auto& tab : state.tabs) {
    if (tab.id == kId) {
      state.active_tab_id = tab.id;
      return;
    }
  }
  state.tabs.push_back(WorkbenchTab{.id = std::string(kId), .kind = WorkbenchTabKind::Changes, .title = "Changes"});
  state.active_tab_id = std::string(kId);
}

void OpenTerminalTab(WorkbenchState& state, std::string working_directory) {
  state.collapsed = false;
  const int index = state.next_terminal_index++;
  const std::string id = "terminal-" + std::to_string(index);
  state.tabs.push_back(WorkbenchTab{
      .id = id,
      .kind = WorkbenchTabKind::Terminal,
      .title = "Terminal " + std::to_string(index),
      .path = std::move(working_directory),
      .generation = static_cast<std::uint64_t>(index),
  });
  state.active_tab_id = id;
}

void OpenFilePreviewTab(WorkbenchState& state, std::string path) {
  if (path.empty()) return;
  state.collapsed = false;
  std::string norm_id = path;
  std::replace(norm_id.begin(), norm_id.end(), '\\', '/');
  const std::string id = "file:" + norm_id;
  for (const auto& tab : state.tabs) {
    if (tab.id == id) {
      state.active_tab_id = tab.id;
      return;
    }
  }
  state.tabs.push_back(WorkbenchTab{
      .id = id,
      .kind = WorkbenchTabKind::FilePreview,
      .title = FileNameFromPath(path),
      .path = std::move(path),
  });
  state.active_tab_id = id;
}

void OpenSideChatTab(WorkbenchState& state, std::shared_ptr<const SideChatTabPayload> payload) {
  if (!payload) return;
  state.collapsed = false;
  // Deduplicate ONLY if the exact same selection key is already open; otherwise allow multiple SideChat tabs!
  if (!payload->key.empty()) {
    for (auto& tab : state.tabs) {
      if (tab.kind == WorkbenchTabKind::SideChat && tab.path == payload->key) {
        tab.generation = payload->generation;
        if (!payload->title.empty()) tab.title = payload->title;
        tab.side_chat = std::move(payload);
        state.active_tab_id = tab.id;
        return;
      }
    }
  }
  const int index = state.next_side_chat_index++;
  const std::string id = "side-chat-" + std::to_string(index);
  const std::string title = payload->title.empty() ? std::string{} : payload->title;
  const std::string key = payload->key;
  const std::uint64_t gen = payload->generation;
  state.tabs.push_back(WorkbenchTab{
      .id = id,
      .kind = WorkbenchTabKind::SideChat,
      .title = title,
      .path = key,
      .generation = gen,
      .side_chat = std::move(payload),
  });
  state.active_tab_id = id;
}

void CloseSideChatTab(WorkbenchState& state, std::uint64_t generation) {
  if (generation == 0) {
    // Close all side-chat tabs (e.g. when switching main conversation).
    std::vector<std::string> ids;
    for (const auto& tab : state.tabs) {
      if (tab.kind == WorkbenchTabKind::SideChat) ids.push_back(tab.id);
    }
    for (const auto& id : ids) CloseWorkbenchTab(state, id);
    return;
  }
  for (const auto& tab : state.tabs) {
    if (tab.kind == WorkbenchTabKind::SideChat && tab.generation == generation) {
      CloseWorkbenchTab(state, tab.id);
      return;
    }
  }
}

void SelectWorkbenchTab(WorkbenchState& state, std::string_view id) {
  for (const auto& tab : state.tabs) {
    if (tab.id == id) {
      state.active_tab_id = tab.id;
      state.collapsed = false;
      return;
    }
  }
}

void CloseWorkbenchTab(WorkbenchState& state, std::string_view id) {
  const auto it = std::ranges::find_if(state.tabs, [&](const WorkbenchTab& tab) { return tab.id == id; });
  if (it == state.tabs.end()) return;
  const auto idx = static_cast<std::size_t>(std::distance(state.tabs.begin(), it));
  const bool was_active = (state.active_tab_id == id);
  state.tabs.erase(it);
  if (state.tabs.empty()) {
    state.active_tab_id.clear();
    state.collapsed = false;
  } else if (was_active) {
    const std::size_t next_idx = idx < state.tabs.size() ? idx : state.tabs.size() - 1;
    state.active_tab_id = state.tabs[next_idx].id;
  }
}

void CloseAllWorkbenchTabs(WorkbenchState& state) {
  state.tabs.clear();
  state.active_tab_id.clear();
  state.collapsed = false;
}

const WorkbenchTab* FindActiveWorkbenchTab(const WorkbenchState& state) {
  for (const auto& tab : state.tabs) {
    if (tab.id == state.active_tab_id) return &tab;
  }
  return state.tabs.empty() ? nullptr : &state.tabs.front();
}

bool HasWorkbenchTabKind(const WorkbenchState& state, WorkbenchTabKind kind) {
  return std::ranges::any_of(state.tabs, [&](const WorkbenchTab& tab) { return tab.kind == kind; });
}

static View RestoreRightPaneTheme(ThemeSpec theme, View child) {
  return ProvideEnvironment(theme,
      ProvideEnvironment(DividerStyle{PreviewHairline(theme.colors), 1.0F},
          std::move(child)));
}

[[huxerui::composable]]
View WorkbenchRightSplit(View content, State<WorkbenchState> state,
                         std::optional<std::filesystem::path> workspace_root, File scratch_dir,
                         bool hide_workbench) {
  const auto theme = UseTheme();
  const auto viewport = UseViewportClass();
  const bool compact = viewport == ViewportClass::Compact;
  const auto make_split = [](float width) {
    return DockTree::Split(Axis::Horizontal, {
        DockTree::Tabs({"source"}).With(Frame{.min_width = 316.0F}, Grow()),
        DockTree::Tabs({"workbench"}).With(Frame{.width = width, .min_width = 276.0F, .max_width = 760.0F}, Grow(0.0F)),
    });
  };
  const auto split_tree = UseState(make_split(368.0F));
  const auto last_expanded = UseState(false);
  const bool expanded = state->expanded;
  Lifecycle([expanded, last_expanded, split_tree, make_split] {
    if (last_expanded.Get() != expanded) {
      last_expanded = expanded;
      split_tree = make_split(expanded ? 580.0F : 368.0F);
    }
  }, expanded);

  const bool has_tabs = !hide_workbench && !state->tabs.empty() && !state->collapsed;
  const bool split = has_tabs && viewport == ViewportClass::Expanded;

  View main_sheet = Stack{RestoreRightPaneTheme(theme,
      Column{PreviewFloatingSheet(std::move(content), theme, compact).With(Grow())}
          .With(Grow(), Padding(EdgeInsets{.right = (!compact && split) ? 4.0F : 0.0F}),
              CrossAlign(CrossAxisAlignment::Stretch)))}
      .With(Grow()).Key("workbench-source-pane");

  std::vector<DockItem> panes;
  panes.push_back(DockItem("source", ::app::strings::ui_back_to_conversation, std::move(main_sheet)).Closable(false));
  if (has_tabs) {
    View studio_sheet = Stack{RestoreRightPaneTheme(theme,
        Column{
            PreviewFloatingSheet(WorkbenchPanel(state, std::move(workspace_root), std::move(scratch_dir)), theme, compact)
                .With(Grow()),
        }.With(Grow(), Padding(EdgeInsets{.left = (!compact && split) ? 4.0F : 0.0F}),
            CrossAlign(CrossAxisAlignment::Stretch)))}
        .With(Grow()).Key("workbench-studio-pane");
    panes.push_back(DockItem("workbench", ::app::strings::ui_workbench_files, std::move(studio_sheet)).Closable(false));
  }
  auto invisible_split = theme;
  invisible_split.colors.outline = Color::Transparent();
  return ProvideEnvironment(std::move(invisible_split),
      ProvideEnvironment(DividerStyle{Color::Transparent(), 1.0F},
          DockLayout(std::move(panes), split ? split_tree.Get() : DockTree::Tabs({has_tabs ? "workbench" : "source"}))
              .TabBar([](const DockTabBarContext&) { return View{}; })
              .OnChanged([split_tree, split](const DockTree& tree) {
                if (split) split_tree = tree;
              })
              .With(Grow()).Key("workbench-right-split")));
}

[[huxerui::composable]]
View StudioEdgeDock(State<WorkbenchState> state, std::optional<std::filesystem::path> workspace_root) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto picker = UseOptionalPreviewFilePicker();
  const auto tasks = UseTaskScope();
  const auto current = state.Get();
  const auto* active = FindActiveWorkbenchTab(current);
  const auto active_kind = (!current.collapsed && active) ? std::optional<WorkbenchTabKind>{active->kind} : std::nullopt;

  const auto dock_button = [&](ImageResource icon, StringResource tip, bool is_active, bool has_open,
                               std::function<void()> on_click, std::string key) {
    auto style = PreviewChromeIconStyle(theme);
    style.icon_size = 16.0F;
    style.minimum_interactive_size = style.state_layer_size = 32.0F;
    style.normal.corner_radii = CornerRadii{10.0F};
    style.normal.foreground = is_active ? colors.primary : has_open ? colors.on_surface : colors.on_surface_variant;
    return ProvideEnvironment(style,
        IconButton(icon, tip).OnClick(std::move(on_click))
            .With(Tooltip(tip),
                Background(is_active ? colors.surface : Color::Transparent()),
                Border{is_active ? PreviewHairline(colors) : Color::Transparent(), is_active ? 1.0F : 0.0F},
                CornerRadius(10.0F))
            .Key(std::move(key)));
  };

  std::vector<View> items;
  if (HasWorkbenchTabKind(current, WorkbenchTabKind::SideChat)) {
    items.push_back(dock_button(::app::images::chat, ::app::strings::ui_side_chat,
        active_kind == WorkbenchTabKind::SideChat, true,
        [state] {
          auto next = state.Get();
          if (!next.collapsed && FindActiveWorkbenchTab(next) &&
              FindActiveWorkbenchTab(next)->kind == WorkbenchTabKind::SideChat) {
            next.collapsed = true;
          } else {
            next.collapsed = false;
            for (const auto& t : next.tabs) {
              if (t.kind == WorkbenchTabKind::SideChat) {
                next.active_tab_id = t.id;
                break;
              }
            }
          }
          state = std::move(next);
        }, "studio-dock-sidechat"));
  }

  items.push_back(dock_button(::app::images::folder, ::app::strings::ui_workbench_files,
      active_kind == WorkbenchTabKind::Files, HasWorkbenchTabKind(current, WorkbenchTabKind::Files),
      [state] {
        auto next = state.Get();
        if (!next.collapsed && FindActiveWorkbenchTab(next) &&
            FindActiveWorkbenchTab(next)->kind == WorkbenchTabKind::Files) {
          next.collapsed = true;
        } else {
          OpenFilesTab(next);
        }
        state = std::move(next);
      }, "studio-dock-files"));

  items.push_back(dock_button(::app::images::git_diff, ::app::strings::ui_workbench_changes,
      active_kind == WorkbenchTabKind::Changes, HasWorkbenchTabKind(current, WorkbenchTabKind::Changes),
      [state] {
        auto next = state.Get();
        if (!next.collapsed && FindActiveWorkbenchTab(next) &&
            FindActiveWorkbenchTab(next)->kind == WorkbenchTabKind::Changes) {
          next.collapsed = true;
        } else {
          OpenChangesTab(next);
        }
        state = std::move(next);
      }, "studio-dock-changes"));

  items.push_back(dock_button(::app::images::terminal, ::app::strings::ui_workbench_terminal,
      active_kind == WorkbenchTabKind::Terminal, HasWorkbenchTabKind(current, WorkbenchTabKind::Terminal),
      [state, workspace_root] {
        auto next = state.Get();
        if (!next.collapsed && FindActiveWorkbenchTab(next) &&
            FindActiveWorkbenchTab(next)->kind == WorkbenchTabKind::Terminal) {
          next.collapsed = true;
        } else {
          next.collapsed = false;
          const auto existing = std::ranges::find_if(next.tabs, [](const WorkbenchTab& t) {
            return t.kind == WorkbenchTabKind::Terminal;
          });
          if (existing != next.tabs.end()) {
            next.active_tab_id = existing->id;
          } else {
            std::string cwd;
            if (workspace_root) {
              const auto u8 = workspace_root->u8string();
              cwd = std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
            }
            OpenTerminalTab(next, std::move(cwd));
          }
        }
        state = std::move(next);
      }, "studio-dock-terminal"));

  items.push_back(dock_button(::app::images::media_play, ::app::strings::ui_workbench_preview,
      active_kind == WorkbenchTabKind::FilePreview, HasWorkbenchTabKind(current, WorkbenchTabKind::FilePreview),
      [state, picker, tasks] {
        // Always let user pick another video / image / PDF / file so multiple preview tabs can coexist!
        if (picker && picker->CanOpenFiles()) {
          tasks.Launch([picker, state]() -> Task<void> {
            auto selected = co_await picker->OpenFileAsync({});
            if (!selected) co_return;
            if (const auto local = selected->AsFile(); local && !local->Path().empty()) {
              auto updated = state.Get();
              OpenFilePreviewTab(updated, local->Path());
              state = std::move(updated);
            }
          });
          return;
        }
        auto next = state.Get();
        OpenFilesTab(next);
        state = std::move(next);
      }, "studio-dock-preview"));

  return Column(std::move(items))
      .With(Frame{.width = 40.0F, .min_width = 40.0F, .max_width = 40.0F},
          Padding(EdgeInsets{.top = 6.0F, .right = 4.0F, .bottom = 6.0F, .left = 4.0F}),
          Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center),
          Background(colors.surface_container_low))
      .Key("studio-edge-dock");
}

[[huxerui::composable]]
View CommandPaletteDialog(DialogContext dialog, std::vector<CommandPaletteAction> actions,
                          std::optional<std::filesystem::path> workspace_root,
                          std::function<void(std::string)> on_open_file) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto resources = UseService<Resources>();
  const auto query = UseState(TextEditingValue::FromText({}));
  const auto focus = UseViewHandle();
  const auto tasks = UseTaskScope();
  const auto files = UseState(std::vector<DirectoryEntryItem>{});

  Lifecycle([tasks, focus] {
    tasks.Post([focus] { focus.RequestFocus(true); });
  });

  const std::string root_str = workspace_root ? [&] {
    const auto u8 = workspace_root->u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
  }() : std::string{};

  Lifecycle([workspace_root, tasks, files]() -> std::function<void()> {
    if (!workspace_root) { files = std::vector<DirectoryEntryItem>{}; return [] {}; }
    const auto root = *workspace_root;
    auto task = tasks.Launch([root, files]() -> Task<void> {
      auto listed = co_await RunWorker(ReadDirectoryEntriesSync, root);
      std::vector<DirectoryEntryItem> only_files;
      for (auto& item : listed.entries) {
        if (!item.is_directory) only_files.push_back(std::move(item));
        if (only_files.size() >= 30) break;
      }
      files = std::move(only_files);
      co_return;
    });
    return [task] { task.Cancel(); };
  }, root_str);

  const std::string needle = LowerAscii(query->text);
  struct ResolvedEntry {
    std::string key;
    std::string label;
    std::string badge;
    std::function<void()> run;
  };
  std::vector<ResolvedEntry> matches;
  for (const auto& act : actions) {
    const std::string text = resources ? resources->GetString(act.label) : std::string{};
    const std::string hay = LowerAscii(text + " " + act.keywords + " " + act.shortcut);
    if (needle.empty() || hay.find(needle) != std::string::npos) {
      matches.push_back(ResolvedEntry{
          .key = "cmd-item/" + act.id,
          .label = text,
          .badge = act.shortcut,
          .run = act.run,
      });
    }
  }
  if (on_open_file) {
    for (const auto& f : files.Get()) {
      if (!needle.empty() && LowerAscii(f.name).find(needle) == std::string::npos) continue;
      matches.push_back(ResolvedEntry{
          .key = "cmd-file/" + f.name,
          .label = f.name,
          .badge = std::string(FileKindBadge(ClassifyWorkbenchFile(f.name))),
          .run = [on_open_file, path = f.full_path] { on_open_file(path); },
      });
      if (matches.size() >= 18) break;
    }
  }

  const auto run_first = [matches, dialog] {
    if (matches.empty()) return;
    auto fn = matches.front().run;
    dialog.Dismiss();
    if (fn) fn();
  };

  auto field_style = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);
  field_style.label_placement = TextFieldLabelPlacement::Hidden;
  field_style.standard.border = field_style.standard.hovered_border = field_style.standard.focused_border = Color::Transparent();
  field_style.standard.minimum_height = 38.0F;
  field_style.padding = EdgeInsets::Symmetric(4.0F, 6.0F);
  field_style.text_style = {Font::System(14.0F), colors.on_surface};
  field_style.placeholder_style = {Font::System(14.0F), colors.on_surface_variant};

  std::vector<View> rows;
  if (matches.empty()) {
    rows.push_back(Text(::app::strings::ui_command_palette_empty, TextRole::Label)
        .Style({Font::System(13.0F), colors.on_surface_variant})
        .With(Padding(EdgeInsets::Symmetric(14.0F, 18.0F))));
  } else {
    for (std::size_t i = 0; i < matches.size(); ++i) {
      const auto& item = matches[i];
      const bool first = (i == 0);
      std::vector<View> row_children{
          Text(item.label)
              .Style({Font::System(13.0F).WithWeight(first ? FontWeight::Medium : FontWeight::Regular), colors.on_surface})
              .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
      };
      if (!item.badge.empty()) {
        row_children.push_back(Text(item.badge, TextRole::Label)
            .Style({Font::Monospace(11.0F), colors.on_surface_variant})
            .With(Padding(EdgeInsets::Symmetric(7.0F, 2.0F)), CornerRadius(5.0F),
                Background(colors.surface_container_high)));
      }
      rows.push_back(Row(std::move(row_children))
          .OnClick([dialog, fn = item.run] {
            if (fn) fn();
            dialog.Dismiss();
          })
          .With(Focusable{}, Spacing(10.0F), Padding(EdgeInsets::Symmetric(12.0F, 8.0F)), Frame{.min_height = 36.0F},
              CornerRadius(9.0F), Background(first ? colors.surface_container_high : Color::Transparent()),
              CrossAlign(CrossAxisAlignment::Center), PreviewRowIndication(theme, 9.0F),
              PointerCursor(PointerCursorKind::Hand), Semantics{.role = SemanticRole::Button, .label = item.label})
          .Key(item.key));
    }
  }

  return Column{
      Row{
          Image(::app::images::search).Tint(colors.primary).With(Frame{.width = 16.0F, .height = 16.0F}),
          ProvideEnvironment(field_style,
              TextField(query).Placeholder(::app::strings::ui_command_palette_hint)
                  .Variant(TextFieldVariant::Standard)
                  .OnChanged([query](const TextEditingValue& next) { query = next; })
                  .OnSubmitted(run_first)
                  .On<ViewEvents::KeyIntercept>([dialog](const KeyEvent& ev) {
                    if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
                      dialog.Dismiss();
                      return true;
                    }
                    return false;
                  })
                  .With(focus, Grow()).Key("command-palette-input")),
          Text("ESC", TextRole::Label)
              .Style({Font::Monospace(10.5F), colors.on_surface_variant})
              .With(Padding(EdgeInsets::Symmetric(6.0F, 2.0F)), CornerRadius(5.0F),
                  Background(colors.surface_container_high)),
      }.With(Spacing(10.0F), Padding(EdgeInsets::Symmetric(14.0F, 8.0F)), CrossAlign(CrossAxisAlignment::Center)),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      ScrollView(Column(std::move(rows))
          .With(Spacing(2.0F), Padding(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Frame{.height = 320.0F}),
  }.With(Frame{.min_width = 480.0F, .max_width = 540.0F},
      Background(colors.surface_container), CornerRadius(16.0F), ClipChildren{},
      Border{colors.outline, 1.0F}, PreviewSheetShadow(theme),
      CrossAlign(CrossAxisAlignment::Stretch))
      .Key("command-palette-dialog");
}

} // namespace agentkit_preview
