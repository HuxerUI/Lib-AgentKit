#pragma once

#include <huxerui/huxerui.h>
#include <huxerui/file.h>
#include <huxerui/state.h>
#include <huxerui/view.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

enum class WorkbenchFileKind {
  Image,
  Video,
  Audio,
  Pdf,
  Word,
  Spreadsheet,
  Presentation,
  Markdown,
  Code,
};

enum class WorkbenchTabKind {
  SideChat,
  Files,
  Changes,
  Terminal,
  FilePreview,
};

struct GitChangedFile {
  std::string status;
  std::string path;
  std::string old_path;

  bool operator==(const GitChangedFile&) const = default;
};

struct SideChatTabPayload {
  std::string key;
  std::string title;
  std::uint64_t generation = 0;
  std::function<huxerui::View(std::function<void()> on_close)> render;
};

struct WorkbenchTab {
  std::string id;
  WorkbenchTabKind kind = WorkbenchTabKind::Files;
  std::string title;
  std::string path;
  std::uint64_t generation = 0;
  std::shared_ptr<const SideChatTabPayload> side_chat;

  bool operator==(const WorkbenchTab&) const = default;
};

struct WorkbenchState {
  std::vector<WorkbenchTab> tabs;
  std::string active_tab_id;
  int next_terminal_index = 1;
  int next_side_chat_index = 1;
  bool expanded = false;
  bool collapsed = false;

  bool operator==(const WorkbenchState&) const = default;
};

struct CommandPaletteAction {
  std::string id;
  huxerui::StringVariant label;
  std::string shortcut;
  std::string keywords;
  std::function<void()> run;
};

struct WorkbenchHost {
  std::shared_ptr<const std::function<void()>> open_files;
  std::shared_ptr<const std::function<void()>> open_changes;
  std::shared_ptr<const std::function<void(std::string)>> open_terminal;
  std::shared_ptr<const std::function<void(std::string)>> open_file;
  std::shared_ptr<const std::function<void(std::shared_ptr<const SideChatTabPayload>)>> open_side_chat;
  std::shared_ptr<const std::function<void(std::uint64_t)>> close_side_chat;

  static WorkbenchHost Default() { return {}; }
  bool operator==(const WorkbenchHost&) const = default;
};

[[nodiscard]] WorkbenchFileKind ClassifyWorkbenchFile(std::string_view path);
[[nodiscard]] std::vector<GitChangedFile> ParseGitStatusPorcelain(std::string_view output);

void OpenFilesTab(WorkbenchState& state);
void OpenChangesTab(WorkbenchState& state);
void OpenTerminalTab(WorkbenchState& state, std::string working_directory = {});
void OpenFilePreviewTab(WorkbenchState& state, std::string path);
void OpenSideChatTab(WorkbenchState& state, std::shared_ptr<const SideChatTabPayload> payload);
void CloseSideChatTab(WorkbenchState& state, std::uint64_t generation = 0);
void SelectWorkbenchTab(WorkbenchState& state, std::string_view id);
void CloseWorkbenchTab(WorkbenchState& state, std::string_view id);
void CloseAllWorkbenchTabs(WorkbenchState& state);
[[nodiscard]] const WorkbenchTab* FindActiveWorkbenchTab(const WorkbenchState& state);
[[nodiscard]] bool HasWorkbenchTabKind(const WorkbenchState& state, WorkbenchTabKind kind);

huxerui::View WorkbenchRightSplit(
    huxerui::View content,
    huxerui::State<WorkbenchState> state,
    std::optional<std::filesystem::path> workspace_root,
    huxerui::File scratch_dir,
    bool hide_workbench);

huxerui::View StudioEdgeDock(
    huxerui::State<WorkbenchState> state,
    std::optional<std::filesystem::path> workspace_root);

huxerui::View CommandPaletteDialog(
    huxerui::DialogContext dialog,
    std::vector<CommandPaletteAction> actions,
    std::optional<std::filesystem::path> workspace_root,
    std::function<void(std::string)> on_open_file);

} // namespace agentkit_preview
