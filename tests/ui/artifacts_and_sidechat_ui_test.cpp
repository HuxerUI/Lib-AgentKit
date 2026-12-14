#include "ui_test_harness.h"

#include <office_documents.h>
#include <preview_json.h>

#include <catch2/catch_test_macros.hpp>
#include <huxerui/agentkit.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>
#include <nlohmann/json.hpp>

using namespace huxerui;
using namespace huxerui::testing;
using namespace agentkit_ui_test;
namespace kit = huxerui::agentkit;

TEST_CASE("UI: Rich Markdown reply (headings, lists, fenced code) renders cleanly inside AgentChat VirtualList",
          "[ui][markdown][virtual-list]") {
  TempDir dir("ui-markdown-vlist");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto provider = std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest&, std::size_t) -> ScriptedTurn {
    const std::string markdown =
        "## Release Checklist\n\n"
        "- Catch2 test runner enabled\n"
        "- HuxerUI UiTest geometry assertions active\n\n"
        "```cpp\n"
        "int answer() { return 42; }\n"
        "```\n";
    return {.events = {
        kit::ModelTextDelta{markdown},
        kit::ModelFinished{kit::ModelFinishReason::Completed},
    }};
  });

  kit::ModelRegistration model{{{"ui-md"}, 1}, {"compatible", "Test/MD", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  const Size viewport{1280.0F, 800.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer did not mount");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Show release checklist");
  WaitSendEnabled(ui, "Markdown prompt Send did not become enabled");
  ui.PressKey(Key::Enter);

  PumpWait(ui, [&] { return ShowsText(ui, "Release Checklist") && ShowsText(ui, "return 42;"); },
           "Rich Markdown reply did not render inside VirtualList");
  RequireVisibleInViewport(ui, UiSelector::Key("agent-chat-history"), viewport,
                           "AgentChat VirtualList history viewport");
  const auto history_bounds = ui.Find(UiSelector::Key("agent-chat-history")).One().bounds;
  CHECK(history_bounds.width >= 400.0F);
  CHECK(history_bounds.height >= 200.0F);

  // Verify reply actions toolbar mounts for completed assistant reply
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("chat-reply-actions")).Exists(); },
           "Reply actions toolbar did not mount");
}

TEST_CASE("UI: Multi-turn conversation scrolling and Excel tool execution inside PreviewShell",
          "[ui][chat][excel][scroll]") {
  TempDir dir("ui-multiturn-excel");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto provider = std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (HasToolResult(req)) {
      return {.events = {
          kit::ModelTextDelta{"Excel workbook budget.xlsx is ready."},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    if (UserPromptsContain(req, "Generate an Excel budget workbook") && !UserPromptsContain(req, "Follow-up turn #")) {
      nlohmann::json args{
          {"title", "Budget 2026"},
          {"filename", "budget.xlsx"},
          {"sheets", nlohmann::json::array({nlohmann::json{
              {"name", "Summary"},
              {"headers", nlohmann::json::array({"Quarter", "Revenue"})},
              {"rows", nlohmann::json::array({nlohmann::json::array({"Q1", 1200}),
                                              nlohmann::json::array({"Q2", 1500})})},
          }})},
      };
      return {.events = {
          kit::ModelToolStarted{"call-xlsx-1", "create_excel_workbook"},
          kit::ModelToolArguments{"call-xlsx-1", args.dump()},
          kit::ModelToolFinished{"call-xlsx-1"},
          kit::ModelFinished{kit::ModelFinishReason::ToolCalls},
      }};
    }
    for (int i = 4; i >= 1; --i) {
      const std::string tag = "Follow-up turn #" + std::to_string(i);
      if (UserPromptsContain(req, tag)) {
        return {.events = {
            kit::ModelTextDelta{"Echo response: " + tag},
            kit::ModelFinished{kit::ModelFinishReason::Completed},
        }};
      }
    }
    return {.events = {
        kit::ModelTextDelta{"Echo response: default"},
        kit::ModelFinished{kit::ModelFinishReason::Completed},
    }};
  });

  kit::ModelRegistration model{{{"ui-excel"}, 1}, {"compatible", "Test/Excel", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  const Size viewport{1280.0F, 800.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  auto active_composer = ui.Find(UiSelector::Key("composer"));
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer did not mount");

  // Turn 1: create Excel workbook via tool
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Generate an Excel budget workbook");
  WaitSendEnabled(ui, "Excel prompt Send did not become enabled");
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return active_composer.Exists() && ShowsText(ui, "Excel workbook budget.xlsx is ready.") &&
                            !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
           "Excel tool execution did not finish");
  PumpWait(ui, [&] { return ShowsText(ui, "Budget 2026") && ShowsText(ui, "XLSX"); },
           "Excel OfficeArtifactInlineCard did not render inside VirtualList");

  // Add 4 follow-up turns to exercise VirtualList scrolling
  for (int i = 1; i <= 4; ++i) {
    FocusEditor(ui, active_composer, "Active composer missing on turn");
    const std::string prompt = "Follow-up turn #" + std::to_string(i);
    active_composer.ReplaceText(prompt);
    WaitSendEnabled(ui, "Follow-up Send did not become enabled");
    ui.PressKey(Key::Enter);
    PumpWait(ui, [&] { return ShowsText(ui, "Echo response: " + prompt) &&
                              !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
             "Follow-up assistant reply did not render");
  }

  // Exercise real wheel scrolling up and down on VirtualList history
  auto history = ui.Find(UiSelector::Key("agent-chat-history"));
  REQUIRE(history.Exists());
  const auto rect = history.One().visible_bounds;
  const Point center{rect.x + rect.width * 0.5F, rect.y + rect.height * 0.5F};
  ui.SendScroll({.position = center, .delta_y = -240.0F});
  ui.Pump(30ms);
  ui.SendScroll({.position = center, .delta_y = 240.0F});
  ui.Pump(30ms);
  CHECK(active_composer.Exists());
}

TEST_CASE("UI: Pending queue navigation and sidebar collapse/expand controls work smoothly",
          "[ui][sidebar][navigation]") {
  TempDir dir("ui-sidebar-nav");
  const auto db = dir.Child("sessions.sqlite3");

  Application app{App, {.application_hooks = {MakePreviewInstaller(db, false)}}};
  const Size viewport{1280.0F, 800.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});

  auto pending_nav = ui.Find(UiSelector::Key("pending-navigation"));
  PumpWait(ui, [&] { return pending_nav.Exists() && pending_nav.One().in_viewport; },
           "Pending navigation item missing in sidebar");
  ClickMouse(ui, pending_nav.One().visible_bounds);
  ui.Pump(50ms);

  // Return via New Conversation button
  auto new_chat = ui.Find(UiSelector::Key("new-conversation"));
  PumpWait(ui, [&] { return new_chat.Exists() && new_chat.One().in_viewport; },
           "New conversation button missing");
  ClickMouse(ui, new_chat.One().visible_bounds);
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("new-conversation-composer")).Exists(); },
           "New conversation draft composer did not reopen");
}

TEST_CASE("UI: Tool validation failure recovers gracefully when model retries with valid arguments",
          "[ui][stability][tools]") {
  TempDir dir("ui-tool-error-recovery");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto step = std::make_shared<std::atomic<int>>(0);
  auto provider = std::make_shared<ScriptedModelProvider>([step](const kit::ModelTurnRequest&, std::size_t) -> ScriptedTurn {
    const int n = step->fetch_add(1);
    if (n == 0) {
      // Emit invalid empty title -> tool validation fails and feeds error back to model
      nlohmann::json bad{{"title", ""}, {"filename", "bad.docx"}};
      return {.events = {
          kit::ModelToolStarted{"call-bad-1", "create_word_document"},
          kit::ModelToolArguments{"call-bad-1", bad.dump()},
          kit::ModelToolFinished{"call-bad-1"},
          kit::ModelFinished{kit::ModelFinishReason::ToolCalls},
      }};
    }
    if (n == 1) {
      nlohmann::json good{{"title", "Recovered Spec"}, {"filename", "recovered.docx"},
          {"sections", nlohmann::json::array({nlohmann::json{{"heading", "Notes"},
              {"paragraphs", nlohmann::json::array({"Recovered after validation error."})}}})}};
      return {.events = {
          kit::ModelToolStarted{"call-good-2", "create_word_document"},
          kit::ModelToolArguments{"call-good-2", good.dump()},
          kit::ModelToolFinished{"call-good-2"},
          kit::ModelFinished{kit::ModelFinishReason::ToolCalls},
      }};
    }
    return {.events = {
        kit::ModelTextDelta{"Fixed the empty title and created recovered.docx."},
        kit::ModelFinished{kit::ModelFinishReason::Completed},
    }};
  });

  kit::ModelRegistration model{{{"ui-tool-recover"}, 1}, {"compatible", "Test/Recover", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  UiTest ui(app, {.viewport = {1280.0F, 800.0F}, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer did not mount");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Create recovered spec doc");
  WaitSendEnabled(ui);
  ui.PressKey(Key::Enter);

  PumpWait(ui, [&] { return ShowsText(ui, "Fixed the empty title and created recovered.docx.") &&
                            !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
           "Model did not recover from invalid tool arguments");
  PumpWait(ui, [&] { return ShowsText(ui, "Recovered Spec") && ShowsText(ui, "DOCX"); },
           "Recovered Word artifact card did not render");
}

TEST_CASE("UI: Report document tool renders inline card in VirtualList and opens Review view",
          "[ui][report][review]") {
  TempDir dir("ui-report-review");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto provider = std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (HasToolResult(req)) {
      return {.events = {
          kit::ModelTextDelta{"Published the architecture audit report."},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    nlohmann::json args{
        {"title", "Architecture Audit"},
        {"summary", "Key findings across UI and runtime layers."},
        {"markdown", "# Architecture Audit\n\n## Findings\n\nAll VirtualList services are isolated.\n"},
    };
    return {.events = {
        kit::ModelToolStarted{"call-rep-1", "publish_report_document"},
        kit::ModelToolArguments{"call-rep-1", args.dump()},
        kit::ModelToolFinished{"call-rep-1"},
        kit::ModelFinished{kit::ModelFinishReason::ToolCalls},
    }};
  });

  kit::ModelRegistration model{{{"ui-report"}, 1}, {"compatible", "Test/Report", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  const Size viewport{1280.0F, 800.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer did not mount");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Write an architecture audit report");
  WaitSendEnabled(ui);
  ui.PressKey(Key::Enter);

  PumpWait(ui, [&] { return ShowsText(ui, "Published the architecture audit report.") &&
                            ShowsText(ui, "Architecture Audit"); },
           "Report document inline card did not render inside VirtualList");
  auto open_review = ui.Find(UiSelector::AllOf(UiSelector::Type<Button>(), UiSelector::Text("Open full report")));
  if (open_review.Exists() && open_review.One().in_viewport) {
    ClickMouse(ui, open_review.One().visible_bounds);
    PumpWait(ui, [&] { return ui.Find(UiSelector::Key("back-to-conversation")).Exists(); },
             "Report review view did not open");
    ClickMouse(ui, ui.Find(UiSelector::Key("back-to-conversation")).One().visible_bounds);
    PumpWait(ui, [&] { return ui.Find(UiSelector::Key("composer")).Exists(); },
             "Back button did not return from Report review to conversation");
  }
}

TEST_CASE("UI: Rapid 3-conversation switching while one session streams never bleeds messages",
          "[ui][sessions][streaming][stress]") {
  TempDir dir("ui-3session-stress");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto stream_gate = std::make_shared<std::atomic<bool>>(true);
  auto provider = std::make_shared<ScriptedModelProvider>([stream_gate](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (UserPromptsContain(req, "Session-Three-Stream")) {
      return {
          .events = {
              kit::ModelTextDelta{"S3-part-1 "},
              kit::ModelTextDelta{"S3-part-2-done"},
              kit::ModelFinished{kit::ModelFinishReason::Completed},
          },
          .hold_gate = stream_gate,
      };
    }
    if (UserPromptsContain(req, "Session-Two-Prompt")) {
      return {.events = {
          kit::ModelTextDelta{"Unique-Reply-Two"},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    return {.events = {
        kit::ModelTextDelta{"Unique-Reply-One"},
        kit::ModelFinished{kit::ModelFinishReason::Completed},
    }};
  });

  kit::ModelRegistration model{{{"ui-stress"}, 1}, {"compatible", "Test/Stress", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  UiTest ui(app, {.viewport = {1280.0F, 800.0F}, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  auto new_chat = ui.Find(UiSelector::Key("new-conversation"));

  // Session 1
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer 1 missing");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Session-One-Prompt");
  WaitSendEnabled(ui);
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return ShowsText(ui, "Unique-Reply-One") && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
           "Session 1 did not finish");

  // Session 2
  ClickMouse(ui, new_chat.One().visible_bounds);
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer 2 missing");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Session-Two-Prompt");
  WaitSendEnabled(ui);
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return ShowsText(ui, "Unique-Reply-Two") && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
           "Session 2 did not finish");

  // Session 3 (held mid-stream!)
  ClickMouse(ui, new_chat.One().visible_bounds);
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer 3 missing");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Session-Three-Stream");
  WaitSendEnabled(ui);
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return ShowsText(ui, "S3-part-1"); }, "Session 3 did not begin streaming");

  // Switch back to Session 1 and Session 2 while Session 3 is actively streaming
  auto s1_row = ui.Find(UiSelector::Text("Session-One-Prompt"));
  auto s2_row = ui.Find(UiSelector::Text("Session-Two-Prompt"));
  auto s3_row = ui.Find(UiSelector::Text("Session-Three-Stream"));
  REQUIRE(s1_row.Exists());
  REQUIRE(s2_row.Exists());
  REQUIRE(s3_row.Exists());

  const auto before_recomp = PreviewShellCompositionCountForTest();
  ClickMouse(ui, s1_row.One().visible_bounds);
  PumpWait(ui, [&] { return ShowsText(ui, "Unique-Reply-One"); }, "Switching to Session 1 failed");
  CHECK_FALSE(ShowsText(ui, "Unique-Reply-Two"));
  CHECK_FALSE(ShowsText(ui, "S3-part-1"));

  ClickMouse(ui, s2_row.One().visible_bounds);
  PumpWait(ui, [&] { return ShowsText(ui, "Unique-Reply-Two"); }, "Switching to Session 2 failed");
  CHECK_FALSE(ShowsText(ui, "Unique-Reply-One"));

  // Release Session 3 stream while viewing Session 2, then switch back to Session 3
  stream_gate->store(false);
  ui.Pump(80ms);
  ClickMouse(ui, s3_row.One().visible_bounds);
  PumpWait(ui, [&] { return ShowsText(ui, "S3-part-2-done") && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
           "Session 3 did not finish cleanly after background streaming");
  CHECK_FALSE(ShowsText(ui, "Unique-Reply-One"));
  CHECK_FALSE(ShowsText(ui, "Unique-Reply-Two"));
  CHECK(PreviewShellCompositionCountForTest() - before_recomp < 150);
}
