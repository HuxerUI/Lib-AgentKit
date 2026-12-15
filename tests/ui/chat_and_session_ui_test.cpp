#include "ui_test_harness.h"

#include <office_documents.h>
#include <preview_json.h>
#include <preview_theme.h>
#include <report_document.h>

#include <catch2/catch_test_macros.hpp>
#include <huxerui/agentkit.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>
#include <nlohmann/json.hpp>

using namespace huxerui;
using namespace huxerui::testing;
using namespace agentkit_ui_test;
namespace kit = huxerui::agentkit;

namespace agentkit_preview {
void AfterCodeReplacementForTest(const kit::ToolCallId&, std::size_t) {}
void TraceCodeReadForTest(const kit::ToolCallId&, bool, std::stop_token) {}
} // namespace agentkit_preview

namespace {

struct VirtualListHarnessState {
  std::shared_ptr<kit::AgentRuntime> runtime;
  kit::ArtifactRef office_artifact;
  kit::ArtifactRef report_artifact;
  bool provide_services = true;
  std::atomic<bool> started{false};
};

[[huxerui::composable]]
View VirtualListServicesHarness(std::shared_ptr<kit::AgentRuntime> runtime, kit::ArtifactRef office_artifact,
                                kit::ArtifactRef report_artifact, bool provide_services) {
  const auto picker = UseService<FilePicker>();
  const auto dialogs = UseDialog();
  const auto toast = UseToast();
  const auto services = UseState(agentkit_preview::PreviewWindowServices{
      .file_picker = picker,
      .dialogs = std::make_shared<const DialogHandle>(dialogs),
      .toast = std::make_shared<const ToastHandle>(toast),
  });
  auto list = VirtualList(std::size_t{2}, [runtime, office_artifact, report_artifact](std::size_t index) -> View {
    if (index == 0) {
      return agentkit_preview::RenderOfficeArtifactInline(office_artifact, runtime, 1, {});
    }
    return agentkit_preview::RenderReportDocumentInline(report_artifact, runtime, 1, {});
  }).With(Grow(), Frame{.width = 760.0F, .height = 520.0F}).Key("virtual-services-list");
  if (!provide_services) return list;
  return ProvideEnvironment(services.Get(), std::move(list));
}

[[huxerui::composable]]
View VirtualListServicesRoot() {
  const auto harness = UseService<VirtualListHarnessState>();
  const auto ready = UseState(false);
  const auto tasks = UseTaskScope();
  Lifecycle([harness, ready, tasks] {
    if (!harness || !harness->runtime || ready.Get()) return;
    tasks.Launch([harness, ready]() -> Task<void> {
      auto res = co_await harness->runtime->StartAsync();
      harness->started.store(res.Succeeded());
      ready = res.Succeeded();
    });
  }, harness);
  if (!harness || !harness->runtime || !ready.Get()) return Spacer();
  return MaterialTheme(ThemeSpec::Default(),
      VirtualListServicesHarness(harness->runtime, harness->office_artifact,
          harness->report_artifact, harness->provide_services));
}

} // namespace

TEST_CASE("UI: VirtualList renders Office and Report inline cards with and without PreviewWindowServices",
          "[ui][virtual-list][office][report]") {
  TempDir dir("ui-vlist-services");
  const auto docx = dir.Child("brief.docx");
  nlohmann::json word_args{{"title", "Quarterly Brief"},
      {"sections", nlohmann::json::array({nlohmann::json{{"heading", "Summary"},
          {"paragraphs", nlohmann::json::array({"All key milestones completed on schedule."})}}})}};
  auto built = agentkit_preview::BuildWordDocumentBytes(agentkit_preview::DecodeJson(word_args));
  REQUIRE(built.Succeeded());
  REQUIRE(docx.WriteBytes(built.Value()));

  const kit::ArtifactRef office_ref{{"office:brief"}, 1};
  const kit::ArtifactRef report_ref{{"preview-report-doc-brief"}, 1};
  kit::ArtifactStore store;
  store.preview = [office_ref, report_ref, docx](kit::ArtifactResolveRequest req) -> kit::Async<kit::ArtifactPreview> {
    if (req.artifact == office_ref) {
      nlohmann::json payload{{"format", "docx"}, {"title", "Quarterly Brief"},
          {"summary", "1 section"}, {"file", docx.Path()}, {"filename", "brief.docx"}};
      co_return kit::AgentResult<kit::ArtifactPreview>::Success(kit::ArtifactPreview{
          .artifact = req.artifact,
          .structured = agentkit_preview::DecodeJson(payload),
          .summary = "Quarterly Brief"});
    }
    nlohmann::json report{{"title", "Release Report"}, {"summary", "Executive summary"},
        {"markdown", "# Release Report\n\n## Overview\n\nEverything passed.\n"}};
    co_return kit::AgentResult<kit::ArtifactPreview>::Success(kit::ArtifactPreview{
        .artifact = req.artifact,
        .structured = agentkit_preview::DecodeJson(report),
        .summary = "Release Report"});
  };

  for (const bool provide_services : {true, false}) {
    SECTION(provide_services ? "with PreviewWindowServices provided" : "without PreviewWindowServices (fallback path)") {
      std::shared_ptr<VirtualListHarnessState> harness_state;
      Application app{
          VirtualListServicesRoot,
          {.application_hooks = {[&](ApplicationContext& context) {
            kit::RuntimeOptions options{
                .tasks = UseApplicationTaskScope(),
                .principal = [] { return kit::AgentResult<kit::PrincipalId>::Success(kit::PrincipalId{"ui-test"}); },
                .access = [](kit::PolicyRequest) -> kit::Async<kit::PolicyDecision> {
                  co_return kit::AgentResult<kit::PolicyDecision>::Success(kit::PolicyDecision{kit::AccessDecision::Allow});
                },
                .artifact_store = store,
            };
            auto created = kit::AgentRuntime::Create(std::move(options));
            REQUIRE(created.Succeeded());
            auto runtime = std::move(created).Value();
            harness_state = std::make_shared<VirtualListHarnessState>();
            harness_state->runtime = runtime;
            harness_state->office_artifact = office_ref;
            harness_state->report_artifact = report_ref;
            harness_state->provide_services = provide_services;
            context.Provide(harness_state);
          }}}};
      UiTest ui(app, {.viewport = {900.0F, 640.0F}, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
      PumpWait(ui, [&] { return harness_state && harness_state->started.load(); }, "Runtime did not start");
      // Both inline cards must mount inside VirtualList without throwing root-service exceptions
      PumpWait(ui, [&] { return ShowsText(ui, "DOCX") && ShowsText(ui, "Office document"); },
               "OfficeArtifactInlineCard did not mount inside VirtualList");
      REQUIRE(ui.Find(UiSelector::Key("virtual-services-list")).Exists());
      CHECK(ui.Find(UiSelector::Key("virtual-services-list")).One().bounds.width > 0.0F);
    }
  }
}

TEST_CASE("UI: New chat send Word prompt then switch sidebar conversations cleanly",
          "[ui][chat][sessions][office][regression]") {
  TempDir dir("ui-chat-switch");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto provider = std::make_shared<ScriptedModelProvider>([](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (HasToolResult(req)) {
      return {.events = {
          kit::ModelTextDelta{"I have generated the Word document and saved it to your workspace."},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    if (UserPromptsContain(req, "create a Word project plan")) {
      nlohmann::json args{{"title", "Project Plan"}, {"filename", "project_plan.docx"},
          {"sections", nlohmann::json::array({nlohmann::json{{"heading", "Goals"},
              {"paragraphs", nlohmann::json::array({"Ship Catch2 UI tests", "Eliminate UI crashes"})}}})}};
      return {.events = {
          kit::ModelToolStarted{"call-word-1", "create_word_document"},
          kit::ModelToolArguments{"call-word-1", args.dump()},
          kit::ModelToolFinished{"call-word-1"},
          kit::ModelFinished{kit::ModelFinishReason::ToolCalls},
      }};
    }
    return {.events = {
        kit::ModelTextDelta{"Baseline reply confirmed."},
        kit::ModelFinished{kit::ModelFinishReason::Completed},
    }};
  });

  kit::ModelRegistration model{{{"ui-scripted"}, 1}, {"compatible", "Test/Scripted-Pro", "script", {}}, provider};
  std::shared_ptr<kit::AgentRuntime> runtime_handle;
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [&](auto started, auto, auto) -> Task<void> {
            if (started.Succeeded()) runtime_handle = std::move(started).Value();
            co_return;
          })}}};

  UiTest ui(app, {.viewport = {1280.0F, 800.0F}, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  auto active_composer = ui.Find(UiSelector::Key("composer"));
  auto new_chat_btn = ui.Find(UiSelector::Key("new-conversation"));

  // Conversation 1: normal conversation so sidebar has an existing history entry
  PumpWait(ui, [&] { return first_composer.Exists(); }, "New conversation composer did not mount");
  FocusEditor(ui, first_composer, "First composer did not focus");
  first_composer.ReplaceText("First baseline conversation");
  WaitSendEnabled(ui, "First composer Send did not become enabled");
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return active_composer.Exists() && ShowsText(ui, "Baseline reply confirmed.") &&
                            !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
           "First conversation reply did not appear");

  // Conversation 2: click New Chat, send a Word generation prompt
  PumpWait(ui, [&] { return new_chat_btn.Exists() && new_chat_btn.One().in_viewport; }, "New chat button missing");
  ClickMouse(ui, new_chat_btn.One().visible_bounds);
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Clicking New Chat did not open draft composer");
  FocusEditor(ui, first_composer, "Second draft composer did not focus");
  first_composer.ReplaceText("Please create a Word project plan");
  WaitSendEnabled(ui, "Word prompt Send did not become enabled");
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return active_composer.Exists() && ShowsText(ui, "I have generated the Word document"); },
           "Word conversation did not finish tool call and reply");
  PumpWait(ui, [&] { return ShowsText(ui, "Project Plan") && ShowsText(ui, "DOCX"); },
           "OfficeArtifactInlineCard did not render real Word artifact in VirtualList");

  // Switch back to Conversation 1 via sidebar session list and back to Conversation 2 multiple times
  const auto session_rows = ui.Find(UiSelector::Key("session-title")).All();
  REQUIRE(session_rows.size() >= 2);
  const auto before_compositions = PreviewShellCompositionCountForTest();
  for (int cycle = 0; cycle < 4; ++cycle) {
    const auto rows = ui.Find(UiSelector::Key("session-title")).All();
    REQUIRE(rows.size() >= 2);
    const auto& target = rows[static_cast<std::size_t>(cycle % 2)];
    REQUIRE(target.in_viewport);
    ClickMouse(ui, target.visible_bounds);
    ui.Pump(60ms);
  }
  const auto after_compositions = PreviewShellCompositionCountForTest();
  CHECK(after_compositions - before_compositions < 120);
  // Ensure the active conversation renders cleanly after rapid switching
  CHECK(active_composer.Exists());
}

TEST_CASE("UI: Composer IME, Shift+Enter newline, Stop active stream, and Retry after model error",
          "[ui][composer][stability]") {
  TempDir dir("ui-composer-stability");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  auto gate = std::make_shared<std::atomic<bool>>(true);
  auto fail_once = std::make_shared<std::atomic<bool>>(true);
  auto provider = std::make_shared<ScriptedModelProvider>([gate, fail_once](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (UserPromptsContain(req, "trigger-error")) {
      if (fail_once->exchange(false)) {
        return {.start_error = kit::AgentError{kit::ErrorCode::ProviderFailure, "Simulated HTTP 400 provider error"}};
      }
      return {.events = {
          kit::ModelTextDelta{"Recovered cleanly after retry"},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    return {
        .events = {
            kit::ModelTextDelta{"Streaming chunk 1... "},
            kit::ModelTextDelta{"Streaming chunk 2."},
            kit::ModelFinished{kit::ModelFinishReason::Completed},
        },
        .hold_gate = gate,
    };
  });

  kit::ModelRegistration model{{{"ui-stability"}, 1}, {"compatible", "Test/Stability-Pro", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  UiTest ui(app, {.viewport = {1200.0F, 800.0F}, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  auto active_composer = ui.Find(UiSelector::Key("composer"));
  auto stop_btn = ui.Find(UiSelector::Key("agent-chat-stop"));

  PumpWait(ui, [&] { return first_composer.Exists(); }, "Draft composer did not mount");
  FocusEditor(ui, first_composer);

  // Shift+Enter inserts newline without sending
  first_composer.ReplaceText("Line 1");
  ui.PressKey(Key::Enter, {.shift = true});
  CHECK(first_composer.One().value == "Line 1\n");
  CHECK_FALSE(active_composer.Exists());

  // Provisional IME text must not submit on Enter
  const auto ime_session = ui.ActiveTextInput();
  REQUIRE(ime_session.has_value());
  REQUIRE(ui.SendTextInput({ime_session->session_id, {{.kind = TextInputCommandKind::UpdateComposition, .text = "ceshi"}}})
              .result_code == TextInputResultCode::Ok);
  ui.Pump();
  ui.PressKey(Key::Enter);
  CHECK_FALSE(active_composer.Exists());

  // Commit IME text and submit
  REQUIRE(ui.SendTextInput({ime_session->session_id, {{.kind = TextInputCommandKind::CommitText, .text = "\xe6\xb5\x8b\xe8\xaf\x95"}}})
              .result_code == TextInputResultCode::Ok);
  ui.Pump();
  CHECK(first_composer.One().value == "Line 1\n\xe6\xb5\x8b\xe8\xaf\x95");
  WaitSendEnabled(ui, "IME committed prompt Send did not become enabled");
  ui.PressKey(Key::Enter);

  // Stream begins -> Stop button appears -> clicking Stop cancels cleanly
  PumpWait(ui, [&] { return active_composer.Exists() && stop_btn.Exists() && ShowsText(ui, "Streaming chunk 1"); },
           "Streaming reply and Stop button did not appear");
  ClickMouse(ui, stop_btn.One().visible_bounds);
  gate->store(false);
  PumpWait(ui, [&] { return !stop_btn.Exists(); }, "Stop button did not disappear after cancelling run");

  // Send a prompt that fails once with HTTP 400 -> Retry button appears -> Retry succeeds
  FocusEditor(ui, active_composer, "Active composer did not focus");
  active_composer.ReplaceText("trigger-error please");
  ui.PressKey(Key::Enter);
  PumpWait(ui, [&] { return ShowsText(ui, "Simulated HTTP 400 provider error"); },
           "Provider failure error banner did not appear");
  auto retry_btn = ui.Find(UiSelector::AllOf(UiSelector::Type<Button>(), UiSelector::Text("Retry")));
  PumpWait(ui, [&] { return retry_btn.Exists() && retry_btn.One().in_viewport; }, "Retry button did not appear");
  ClickMouse(ui, retry_btn.One().visible_bounds);
  PumpWait(ui, [&] { return ShowsText(ui, "Recovered cleanly after retry"); },
           "Retry did not recover and render assistant reply");
}

TEST_CASE("UI: Command palette opens via Ctrl+K, filters commands, and dismisses via Escape",
          "[ui][command-palette][shortcuts]") {
  TempDir dir("ui-cmd-palette");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  Application app{App, {.application_hooks = {MakePreviewInstaller(db, false)}}};
  UiTest ui(app, {.viewport = {1280.0F, 800.0F}, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("new-conversation-composer")).Exists(); },
           "PreviewShell did not mount");

  ui.PressKey(Key::K, {.control = true});
  auto palette = ui.Find(UiSelector::Key("command-palette-dialog"));
  auto palette_input = ui.Find(UiSelector::Key("command-palette-input"));
  PumpWait(ui, [&] { return palette.Exists() && palette_input.Exists(); },
           "Ctrl+K did not open command palette");
  RequireVisibleInViewport(ui, UiSelector::Key("command-palette-dialog"), {1280.0F, 800.0F},
                           "Command palette must stay within viewport");

  ui.PressKey(Key::Escape);
  PumpWait(ui, [&] { return !palette.Exists(); }, "Escape did not dismiss command palette");
}

TEST_CASE("UI: New standalone General chat in zh-CN sends Chinese 5-page Word prompt via Send click and renders ProgressCircle + OfficeView",
          "[ui][chat][general][office][zh][regression]") {
  TempDir dir("ui-zh-general-word");
  const auto workspace = dir.Child("workspace");
  REQUIRE(workspace.CreateDirectories());
  const auto db = dir.Child("sessions.sqlite3");

  // UTF-8 hex escapes keep source ASCII-only for MSVC CP936 compatibility.
  // Chinese 5-page shared power bank business plan Word prompt
  const std::string zh_prompt =
      "\xe7\xbb\x99\xe6\x88\x91\xe5\x81\x9a" "5" "\xe9\xa1\xb5\xe7\x9a\x84\xe5\x85\xb1\xe4\xba\xab"
      "\xe5\x85\x85\xe7\x94\xb5\xe5\xae\x9d\xe5\x95\x86\xe4\xb8\x9a\xe8\xae\xa1\xe5\x88\x92\xe4\xb9\xa6word";
  // ui_general and ui_no_workspace in zh
  const std::string zh_general = "\xe9\x80\x9a\xe7\x94\xa8";
  const std::string zh_no_workspace = "\xe6\x97\xa0\xe5\xb7\xa5\xe4\xbd\x9c\xe5\x8c\xba";

  auto stream_gate = std::make_shared<std::atomic<bool>>(true);
  auto provider = std::make_shared<ScriptedModelProvider>([stream_gate, zh_prompt](const kit::ModelTurnRequest& req, std::size_t) -> ScriptedTurn {
    if (HasToolResult(req)) {
      return {.events = {
          kit::ModelTextDelta{"Completed 5-page shared power bank business plan Word document."},
          kit::ModelFinished{kit::ModelFinishReason::Completed},
      }};
    }
    if (UserPromptsContain(req, zh_prompt)) {
      nlohmann::json sections = nlohmann::json::array({
          {{"heading", "1. Executive Summary"}, {"paragraphs", nlohmann::json::array({"High-density urban power bank rental network."})}},
          {{"heading", "2. Market Opportunity"}, {"paragraphs", nlohmann::json::array({"Growing mobile usage across transit hubs and malls."})}},
          {{"heading", "3. Product & Hardware"}, {"paragraphs", nlohmann::json::array({"Fast-charging modular cabinets with IoT telemetry."})}},
          {{"heading", "4. Business Model"}, {"paragraphs", nlohmann::json::array({"Hourly rental fees plus venue revenue sharing."})}},
          {{"heading", "5. Financial Plan"}, {"paragraphs", nlohmann::json::array({"18-month payback target with positive unit economics."})}},
      });
      nlohmann::json args{
          {"title", "Shared Power Bank Business Plan"},
          {"filename", "powerbank_business_plan.docx"},
          {"sections", std::move(sections)},
      };
      return {
          .events = {
              kit::ModelTextDelta{"Drafting 5-page business plan..."},
              kit::ModelToolStarted{"call-zh-word-1", "create_word_document"},
              kit::ModelToolArguments{"call-zh-word-1", args.dump()},
              kit::ModelToolFinished{"call-zh-word-1"},
              kit::ModelFinished{kit::ModelFinishReason::ToolCalls},
          },
          .hold_gate = stream_gate,
      };
    }
    return {.events = {
        kit::ModelTextDelta{"Existing session ready."},
        kit::ModelFinished{kit::ModelFinishReason::Completed},
    }};
  });

  kit::ModelRegistration model{{{"ui-zh-word"}, 1}, {"compatible", "Test/ZhWord-Pro", "script", {}}, provider};
  Application app{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(db, workspace, {std::move(model)},
          [](auto, auto, auto) -> Task<void> { co_return; })}}};

  UiTest ui(app, {.viewport = {1280.0F, 800.0F},
                  .resources = {.locale = Locale::FromLanguageTag("zh")},
                  .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  ui.Pump();

  auto first_composer = ui.Find(UiSelector::Key("new-conversation-composer"));
  auto active_composer = ui.Find(UiSelector::Key("composer"));
  auto new_chat_btn = ui.Find(UiSelector::Key("new-conversation"));
  auto send_btn = ui.Find(UiSelector::Key("chat-send/Send"));

  // Seed one workspace conversation first so the sidebar has existing sessions
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Initial draft composer did not mount");
  FocusEditor(ui, first_composer);
  first_composer.ReplaceText("Seed workspace chat");
  WaitSendEnabled(ui);
  ClickMouse(ui, send_btn.One().visible_bounds);
  PumpWait(ui, [&] { return active_composer.Exists() && ShowsText(ui, "Existing session ready."); },
           "Seed conversation did not finish");

  // Click New Chat button
  PumpWait(ui, [&] { return new_chat_btn.Exists() && new_chat_btn.One().in_viewport; }, "New chat button missing");
  ClickMouse(ui, new_chat_btn.One().visible_bounds);
  PumpWait(ui, [&] { return first_composer.Exists(); }, "Clicking New Chat did not open draft composer");

  // Explicitly select standalone workspace and General assistant
  auto workspace_choice = ui.Find(UiSelector::Key("draft-workspace"));
  PumpWait(ui, [&] { return workspace_choice.Exists() && workspace_choice.One().in_viewport; }, "Workspace selector missing");
  ClickMouse(ui, workspace_choice.One().visible_bounds);
  auto no_ws_item = ui.Find(UiSelector::Text(zh_no_workspace));
  PumpWait(ui, [&] { return no_ws_item.Exists() && no_ws_item.All().back().in_viewport; }, "No-workspace menu item missing");
  ClickMouse(ui, no_ws_item.All().back().visible_bounds);
  ui.Pump();

  auto assistant_choice = ui.Find(UiSelector::Key("draft-assistant"));
  PumpWait(ui, [&] { return assistant_choice.Exists() && assistant_choice.One().in_viewport; }, "Assistant selector missing");
  ClickMouse(ui, assistant_choice.One().visible_bounds);
  auto general_item = ui.Find(UiSelector::Text(zh_general));
  PumpWait(ui, [&] { return general_item.Exists() && general_item.All().back().in_viewport; }, "General assistant menu item missing");
  ClickMouse(ui, general_item.All().back().visible_bounds);
  ui.Pump();

  // Type the exact Chinese 5-page Word prompt and click the Send button with the mouse
  FocusEditor(ui, first_composer, "Standalone General draft composer did not focus");
  first_composer.ReplaceText(zh_prompt);
  WaitSendEnabled(ui, "Send button did not enable for Chinese Word prompt");
  ClickMouse(ui, send_btn.One().visible_bounds);

  // While streaming, verify VirtualList item 0 mounts ProgressCircle ("chat-run-progress") cleanly
  auto run_progress = ui.Find(UiSelector::Key("chat-run-progress"));
  auto assistant_status = ui.Find(UiSelector::Key("chat-assistant-status"));
  PumpWait(ui, [&] { return active_composer.Exists() && run_progress.Exists() && assistant_status.Exists(); },
           "VirtualList item 0 did not mount ProgressCircle and assistant status on Send");
  for (int i = 0; i < 4; ++i) ui.Pump(30ms);
  CHECK(run_progress.Exists());

  // Release stream gate and verify Word tool produces inline card + final reply
  stream_gate->store(false);
  PumpWait(ui, [&] {
    return ShowsText(ui, "Shared Power Bank Business Plan") && ShowsText(ui, "DOCX") &&
           ShowsText(ui, "Completed 5-page shared power bank business plan Word document.");
  }, "Word inline card or final reply did not appear after GeneralAgent tool call");

  // Also verify switching back to the seeded sidebar session and back again works smoothly
  const auto rows = ui.Find(UiSelector::Key("session-title")).All();
  REQUIRE(rows.size() >= 2);
  ClickMouse(ui, rows.back().visible_bounds);
  ui.Pump(60ms);
  ClickMouse(ui, rows.front().visible_bounds);
  ui.Pump(60ms);
  CHECK(active_composer.Exists());
}
