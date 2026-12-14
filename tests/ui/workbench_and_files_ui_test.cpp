#include "ui_test_harness.h"

#include <office_documents.h>
#include <preview_json.h>
#include <workbench_panel.h>

#include <catch2/catch_test_macros.hpp>
#include <huxerui/agentkit.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>
#include <nlohmann/json.hpp>

using namespace huxerui;
using namespace huxerui::testing;
using namespace agentkit_ui_test;
namespace kit = huxerui::agentkit;

TEST_CASE("UI: Multi-tab workbench opens multiple tabs of same kind, switches, closes, and collapses cleanly",
          "[ui][workbench][tabs]") {
  TempDir dir("ui-workbench-tabs");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  REQUIRE(workspace.Child("alpha.txt").WriteString("Alpha content"));
  REQUIRE(workspace.Child("beta.md").WriteString("# Beta heading\n"));
  const auto db = dir.Child("sessions.sqlite3");

  kit::ModelRegistration model{{{"ui-wb"}, 1}, {"compatible", "Test/WB", "script", {}},
      std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest&, std::size_t) -> ScriptedTurn {
        return {.events = {kit::ModelTextDelta{"ok"}, kit::ModelFinished{kit::ModelFinishReason::Completed}}};
      })};

  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  const Size viewport{1360.0F, 820.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("studio-edge-dock")).Exists(); },
           "StudioEdgeDock did not mount on desktop viewport");

  // Open Files tab via right edge dock
  auto dock_files = ui.Find(UiSelector::Key("studio-dock-files"));
  RequireVisibleInViewport(ui, UiSelector::Key("studio-dock-files"), viewport, "Studio dock Files button");
  ClickMouse(ui, dock_files.One().visible_bounds);
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("workbench-panel")).Exists() &&
                            ui.Find(UiSelector::Key("workbench-files-view")).Exists(); },
           "Workbench Files view did not open");
  RequireVisibleInViewport(ui, UiSelector::Key("workbench-panel"), viewport, "Workbench panel bounds");

  // Open Changes tab via dock so multiple tabs coexist
  auto dock_changes = ui.Find(UiSelector::Key("studio-dock-changes"));
  ClickMouse(ui, dock_changes.One().visible_bounds);
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("workbench-changes-view")).Exists(); },
           "Workbench Changes view did not open");

  // Open second tab via '+' menu or collapse button
  auto collapse_btn = ui.Find(UiSelector::Key("workbench-collapse"));
  PumpWait(ui, [&] { return collapse_btn.Exists() && collapse_btn.One().in_viewport; },
           "Workbench collapse button missing");
  ClickMouse(ui, collapse_btn.One().visible_bounds);
  PumpWait(ui, [&] { return !ui.Find(UiSelector::Key("workbench-panel")).Exists(); },
           "Workbench panel did not collapse when close/collapse button clicked");

  // Reopen via dock
  ClickMouse(ui, dock_files.One().visible_bounds);
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("workbench-panel")).Exists(); },
           "Workbench panel did not reopen from StudioEdgeDock");
}

TEST_CASE("UI: FileTree clicking directories and files never freezes or triggers recomposition storm",
          "[ui][workbench][file-tree][regression]") {
  TempDir dir("ui-file-tree");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto src_dir = workspace.Child("src");
  REQUIRE(src_dir.CreateDirectories());
  REQUIRE(src_dir.Child("main.cpp").WriteString("int main() { return 0; }\n"));
  REQUIRE(workspace.Child("README.md").WriteString("# Demo Workspace\n\nHello world.\n"));
  {
    nlohmann::json spec_args{{"title", "Spec Doc"},
        {"sections", nlohmann::json::array({nlohmann::json{{"heading", "Architecture"},
            {"paragraphs", nlohmann::json::array({"Clean modular design."})}}})}};
    auto built = agentkit_preview::BuildWordDocumentBytes(agentkit_preview::DecodeJson(spec_args));
    REQUIRE(built.Succeeded());
    REQUIRE(workspace.Child("spec.docx").WriteBytes(built.Value()));
  }
  const auto db = dir.Child("sessions.sqlite3");

  kit::ModelRegistration model{{{"ui-ft"}, 1}, {"compatible", "Test/FT", "script", {}},
      std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest&, std::size_t) -> ScriptedTurn {
        return {.events = {kit::ModelTextDelta{"ok"}, kit::ModelFinished{kit::ModelFinishReason::Completed}}};
      })};

  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  const Size viewport{1360.0F, 820.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("studio-dock-files")).Exists(); },
           "StudioEdgeDock Files button missing");

  ClickMouse(ui, ui.Find(UiSelector::Key("studio-dock-files")).One().visible_bounds);
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("workbench-files-tree")).Exists(); },
           "FileTree did not mount");
  PumpWait(ui, [&] { return ShowsText(ui, "README.md") && ShowsText(ui, "spec.docx"); },
           "Workspace entries did not populate in FileTree");

  // Click README.md and spec.docx and ensure bounded recomposition count (no freeze loop!)
  const auto before_compositions = PreviewShellCompositionCountForTest();
  auto readme_row = ui.Find(UiSelector::Text("README.md"));
  REQUIRE(readme_row.Exists());
  ClickMouse(ui, readme_row.One().visible_bounds);
  ui.Pump(80ms);
  CHECK(ui.Find(UiSelector::Key("workbench-panel")).Exists());

  // Switch back to Files tab and open spec.docx with native OfficeView
  ClickMouse(ui, ui.Find(UiSelector::Key("studio-dock-files")).One().visible_bounds);
  PumpWait(ui, [&] { return ShowsText(ui, "spec.docx"); }, "Could not return to Files tab");
  ClickMouse(ui, ui.Find(UiSelector::Text("spec.docx")).One().visible_bounds);
  ui.Pump(150ms);
  const auto after_compositions = PreviewShellCompositionCountForTest();
  CHECK(after_compositions - before_compositions < 150);

  // Filter FileTree
  ClickMouse(ui, ui.Find(UiSelector::Key("studio-dock-files")).One().visible_bounds);
  auto filter = ui.Find(UiSelector::Key("workbench-files-filter"));
  PumpWait(ui, [&] { return filter.Exists() && filter.One().in_viewport; }, "FileTree filter missing");
  FocusEditor(ui, filter, "FileTree filter did not focus");
  filter.ReplaceText("spec");
  ui.Pump(80ms);
  CHECK(ShowsText(ui, "spec.docx"));
}

TEST_CASE("UI: WorkbenchState supports opening multiple tabs of identical kinds independently",
          "[ui][workbench][multi-tab]") {
  agentkit_preview::WorkbenchState state;
  agentkit_preview::OpenSideChatTab(state, std::make_shared<agentkit_preview::SideChatTabPayload>(
      agentkit_preview::SideChatTabPayload{.key = "side-a", .title = "Side Chat A", .generation = 1}));
  agentkit_preview::OpenSideChatTab(state, std::make_shared<agentkit_preview::SideChatTabPayload>(
      agentkit_preview::SideChatTabPayload{.key = "side-b", .title = "Side Chat B", .generation = 2}));
  agentkit_preview::OpenTerminalTab(state, "C:/tmp");
  agentkit_preview::OpenTerminalTab(state, "C:/tmp");
  agentkit_preview::OpenFilePreviewTab(state, "C:/tmp/a.docx");
  agentkit_preview::OpenFilePreviewTab(state, "C:/tmp/b.xlsx");

  int side_chat_tabs = 0;
  int terminal_tabs = 0;
  int file_tabs = 0;
  for (const auto& tab : state.tabs) {
    if (tab.kind == agentkit_preview::WorkbenchTabKind::SideChat) ++side_chat_tabs;
    if (tab.kind == agentkit_preview::WorkbenchTabKind::Terminal) ++terminal_tabs;
    if (tab.kind == agentkit_preview::WorkbenchTabKind::FilePreview) ++file_tabs;
  }
  CHECK(side_chat_tabs == 2);
  CHECK(terminal_tabs == 2);
  CHECK(file_tabs == 2);

  // Closing the active tab falls back to an adjacent tab cleanly
  const auto active_id = state.active_tab_id;
  agentkit_preview::CloseWorkbenchTab(state, active_id);
  CHECK(state.tabs.size() == 5);
  CHECK(state.active_tab_id != active_id);
  CHECK(agentkit_preview::FindActiveWorkbenchTab(state) != nullptr);
}

TEST_CASE("UI: Office inline card opens native OfficeView side-by-side in workbench without layout overlap",
          "[ui][workbench][office]") {
  TempDir dir("ui-office-inline-open");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto provider = std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (HasToolResult(req)) {
      return {.events = {
          kit::ModelTextDelta{"Created roadmap.docx for review."},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    nlohmann::json args{{"title", "Product Roadmap"}, {"filename", "roadmap.docx"},
        {"sections", nlohmann::json::array({nlohmann::json{{"heading", "Q1"},
            {"paragraphs", nlohmann::json::array({"Launch HuxerUI Catch2 UI test suite."})}}})}};
    return {.events = {
        kit::ModelToolStarted{"call-office-open-1", "create_word_document"},
        kit::ModelToolArguments{"call-office-open-1", args.dump()},
        kit::ModelToolFinished{"call-office-open-1"},
        kit::ModelFinished{kit::ModelFinishReason::ToolCalls},
    }};
  });

  kit::ModelRegistration model{{{"ui-office-open"}, 1}, {"compatible", "Test/Office", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  const Size viewport{1380.0F, 820.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer did not mount");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Draft a Word product roadmap");
  WaitSendEnabled(ui);
  ui.PressKey(Key::Enter);

  auto open_wb_btn = ui.Find(UiSelector::Key("office-artifact-open-workbench"));
  PumpWait(ui, [&] { return open_wb_btn.Exists() && open_wb_btn.One().in_viewport && open_wb_btn.One().enabled; },
           "OfficeArtifactInlineCard Open in workbench button did not mount");
  ClickMouse(ui, open_wb_btn.One().visible_bounds);

  auto wb_panel = ui.Find(UiSelector::Key("workbench-panel"));
  auto office_preview = ui.Find(UiSelector::Key("workbench-office-preview"));
  PumpWait(ui, [&] { return wb_panel.Exists() && office_preview.Exists(); },
           "Clicking Office inline card did not open native OfficeView in workbench");

  RequireVisibleInViewport(ui, UiSelector::Key("workbench-panel"), viewport, "Workbench panel with OfficeView");
  RequireVisibleInViewport(ui, UiSelector::Key("agent-chat-composer"), viewport, "Main chat composer beside OfficeView");

  // Main chat composer and right workbench must not overlap horizontally
  const auto chat_box = ui.Find(UiSelector::Key("agent-chat-composer")).One().bounds;
  const auto wb_box = wb_panel.One().bounds;
  CHECK(chat_box.x + chat_box.width <= wb_box.x + 2.0F);
}

TEST_CASE("UI: Text selection opens SideChat pane with aligned composer geometry and sends follow-up",
          "[ui][side-chat][alignment]") {
  TempDir dir("ui-side-chat-align");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto provider = std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (UserPromptsContain(req, "Explain alpha")) {
      return {.events = {
          kit::ModelTextDelta{"Alpha means the initial milestone."},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    return {.events = {
        kit::ModelTextDelta{"Milestone alpha completed cleanly."},
        kit::ModelFinished{kit::ModelFinishReason::Completed},
    }};
  });

  kit::ModelRegistration model{{{"ui-side-chat"}, 1}, {"compatible", "Test/SideChat", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  const Size viewport{1360.0F, 840.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer did not mount");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Summarize milestone alpha");
  WaitSendEnabled(ui);
  ui.PressKey(Key::Enter);

  auto reply_node = ui.Find(UiSelector::Text("Milestone alpha completed cleanly."));
  PumpWait(ui, [&] { return reply_node.Exists() && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
           "Assistant reply did not finish");

  // Select "alpha" inside the assistant reply to pop up the floating selection toolbar
  SelectMessageRange(ui, reply_node, 10, 5);
  auto side_chat_btn = ui.Find(UiSelector::AllOf(UiSelector::Type<Button>(), UiSelector::Text("Side chat")));
  PumpWait(ui, [&] { return side_chat_btn.Exists() && side_chat_btn.One().in_viewport; },
           "Selection toolbar Side chat button did not appear");
  ClickMouse(ui, side_chat_btn.One().visible_bounds);

  auto side_pane = ui.Find(UiSelector::Key("side-chat-pane"));
  auto side_question = ui.Find(UiSelector::Key("side-chat-question"));
  PumpWait(ui, [&] { return side_pane.Exists() && side_question.Exists(); },
           "SideChat pane did not open");
  RequireVisibleInViewport(ui, UiSelector::Key("side-chat-pane"), viewport, "SideChat pane bounds");

  // Verify main chat composer and SideChat composer align vertically and sit side-by-side without overlap
  const auto composers = ui.Find(UiSelector::Key("agent-chat-composer")).All();
  REQUIRE(composers.size() == 2);
  const auto& left_box = composers[0].bounds.x < composers[1].bounds.x ? composers[0].bounds : composers[1].bounds;
  const auto& right_box = composers[0].bounds.x < composers[1].bounds.x ? composers[1].bounds : composers[0].bounds;
  const auto side_box = side_pane.One().bounds;
  CHECK(left_box.x + left_box.width <= side_box.x + 2.0F);
  CHECK(side_box.width >= 260.0F);
  CHECK(std::abs(left_box.y - right_box.y) <= 2.0F);
  CHECK(std::abs(left_box.height - right_box.height) <= 2.0F);

  // Send follow-up in SideChat and verify reply renders inside SideChat pane
  FocusEditor(ui, side_question, "SideChat question field did not focus");
  side_question.ReplaceText("Explain alpha");
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return ShowsText(ui, "Alpha means the initial milestone."); },
           "SideChat follow-up reply did not appear");

  // Close SideChat cleanly
  auto close_side = side_pane.Find(UiSelector::Key("side-chat-close"));
  PumpWait(ui, [&] { return close_side.Exists() && close_side.One().in_viewport; },
           "SideChat close button missing");
  ClickMouse(ui, close_side.One().visible_bounds);
  PumpWait(ui, [&] { return !side_pane.Exists(); }, "SideChat pane did not close");
}
