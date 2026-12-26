#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>
#include <huxerui/agentkit.h>
#include <app_resources.h>
#include "../examples/preview/src/conversation_collaboration.h"
#include <huxerui_agentkit_resources.h>
#include <huxerui/archive.h>
#include <huxerui/huxerui.h>
#include <huxerui/sqlite.h>
#include <huxerui/testing/ui_test.h>
#include <nlohmann/json.hpp>

#include "sqlite_session_store.h"
#include "test_resources.h"

#include "../examples/preview/src/code_workspace.h"
#include "../examples/preview/src/code_tests.h"
#include "../examples/preview/src/code_tools.h"
#include "../examples/preview/src/code_workflow.h"
#include "../examples/preview/src/command_allowlist.h"
#include "../examples/preview/src/design.h"
#include "../examples/preview/src/design_surface.h"
#include "../examples/preview/src/git_process.h"
#include "../examples/preview/src/general_workflow.h"
#include "../examples/preview/src/host_tools.h"
#include "../examples/preview/src/link_navigation.h"
#include "../examples/preview/src/local_files.h"
#include "../examples/preview/src/markdown_images.h"
#include "../examples/preview/src/mcp_oauth.h"
#include "../examples/preview/src/mcp_templates.h"
#include "../examples/preview/src/preview_json.h"
#include "../examples/preview/src/preview_settings.h"
#include "../examples/preview/src/design_to_code.h"
#include "../examples/preview/src/office_documents.h"
#include "../examples/preview/src/pdf_documents.h"
#include "../examples/preview/src/report_document.h"
#include "../examples/preview/src/presentation_export.h"
#include "../examples/preview/src/settings_transfer.h"
#include "../examples/preview/src/workbench_panel.h"
#include "../examples/preview/src/user_memory.h"
#include "../examples/preview/src/workspace_index.h"
#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
#include <huxerui/pdf/document.h>
#endif
#include "../examples/preview/src/preview_theme.h"
#include "../examples/preview/src/presentation.h"
#include "../examples/preview/src/presentation_tools.h"
#include "../examples/preview/src/presentation_view.h"
#include "../examples/preview/src/presentation_workflow.h"
#include "../examples/preview/src/release_workflow.h"
#include "../examples/preview/src/report_chart.h"
#include "../examples/preview/src/release_skill.h"
#include "../examples/preview/src/run_settings.h"
#include "../examples/preview/src/run_plan.h"
#include "../examples/preview/src/ssh_workspace.h"
#include "../examples/preview/src/preview_store.h"
#include "../examples/preview/src/workspace_evidence.h"

#include <filesystem>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <mutex>
#include <set>
#include <span>
#include <thread>

huxerui::View App();
std::size_t PreviewShellCompositionCountForTest();
huxerui::View DetachedArtifactReview(std::shared_ptr<huxerui::agentkit::Conversation> conversation,
    std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime, huxerui::agentkit::AgentId agent,
    huxerui::agentkit::AgentChatReviewRequest request, agentkit_preview::PresentationReviewPages initial_pages,
    std::optional<huxerui::State<huxerui::agentkit::AgentChatDraftSources>> draft_sources);
huxerui::WindowHandle OpenPreviewArtifactReview(const huxerui::ApplicationHandle& application,
    std::shared_ptr<huxerui::agentkit::Conversation> conversation, std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime,
    huxerui::agentkit::AgentId agent, huxerui::agentkit::AgentChatReviewRequest request,
    agentkit_preview::PresentationReviewPages initial_pages,
    std::optional<huxerui::State<huxerui::agentkit::AgentChatDraftSources>> draft_sources = {});
huxerui::ApplicationHook MakePreviewInstaller(std::optional<huxerui::File> database, bool read_model_configuration);
huxerui::agentkit::ModelRegistration LoadPreviewModelForTest(const huxerui::File& file);
huxerui::ApplicationHook MakeModelEditingTestInstaller(huxerui::File database, std::function<huxerui::Task<void>(
    huxerui::agentkit::AgentResult<std::shared_ptr<huxerui::agentkit::AgentRuntime>>, agentkit_preview::EditModelProfile)> drive);
using ConfiguredPreviewDriver = std::function<huxerui::Task<void>(
    huxerui::agentkit::AgentResult<std::shared_ptr<huxerui::agentkit::AgentRuntime>>,
    std::optional<huxerui::agentkit::WorkspaceId>, huxerui::agentkit::ProjectId)>;
huxerui::ApplicationHook MakeConfiguredPreviewTestInstaller(
    huxerui::File database, huxerui::File workspace, huxerui::File ctest, ConfiguredPreviewDriver drive,
    std::optional<huxerui::agentkit::ModelRegistration> code_model = {});
using PreviewStoreAdapter = std::function<std::shared_ptr<huxerui::agentkit::SessionStore>(std::shared_ptr<huxerui::agentkit::SessionStore>)>;
huxerui::ApplicationHook MakeRunSettingsTestInstaller(huxerui::File database, huxerui::File workspace,
    std::vector<huxerui::agentkit::ModelRegistration> models,
    ConfiguredPreviewDriver drive, bool review_user_comparisons = false,
    PreviewStoreAdapter adapt_store = {});
huxerui::ApplicationHook MakeCodeTestInstaller(
    huxerui::File database, huxerui::File workspace, huxerui::agentkit::ModelRegistration model, huxerui::File ctest,
    PreviewStoreAdapter adapt_store = {}, ConfiguredPreviewDriver drive = {});
int RunProjectInstructionsAcceptance(huxerui::File root, huxerui::File profile);

namespace {

constexpr auto edited_during_adoption = "User edited the second file during adoption";
struct ConcurrentCodeEdit {
  huxerui::agentkit::ToolCallId call;
  huxerui::File file;
  std::string text;
};
std::atomic<std::shared_ptr<const ConcurrentCodeEdit>> concurrent_code_edit;

using ReadClock = std::chrono::steady_clock;

struct CodeReadTrace {
  struct Interval {
    huxerui::agentkit::ToolCallId call;
    ReadClock::time_point started;
    std::optional<ReadClock::time_point> finished;
  };

  std::vector<Interval> Snapshot() {
    const std::lock_guard lock(mutex);
    return intervals;
  }

  std::mutex mutex;
  std::condition_variable changed;
  std::vector<Interval> intervals;
  bool wait_for_overlap = false;
  bool hold_after_first = false;
};

std::atomic<std::shared_ptr<CodeReadTrace>> code_read_trace;

} // namespace

namespace agentkit_preview {

void AfterCodeReplacementForTest(const huxerui::agentkit::ToolCallId& call, std::size_t index) {
  auto edit = concurrent_code_edit.load();
  if (index == 0 && edit && edit->call == call && concurrent_code_edit.compare_exchange_strong(edit, {}) &&
      !edit->file.WriteString(edit->text)) {
    throw std::runtime_error("Could not simulate a concurrent edit in the patch fixture");
  }
}

void TraceCodeReadForTest(const huxerui::agentkit::ToolCallId& call, bool starting, std::stop_token stop) {
  const auto trace = code_read_trace.load();
  if (!trace) return;
  std::unique_lock lock(trace->mutex);
  if (!starting) {
    const auto found = std::ranges::find(trace->intervals, call, &CodeReadTrace::Interval::call);
    if (found != trace->intervals.end()) found->finished = ReadClock::now();
    return;
  }
  const bool first = trace->intervals.empty();
  trace->intervals.push_back({call, ReadClock::now(), {}});
  trace->changed.notify_all();
  if (first && trace->wait_for_overlap) {
    trace->changed.wait_for(lock, std::chrono::seconds(3), [&] { return trace->intervals.size() > 1; });
  }
  if (!first && trace->hold_after_first) {
    while (!stop.stop_requested()) trace->changed.wait_for(lock, std::chrono::milliseconds(10));
  }
}

} // namespace agentkit_preview

namespace {
using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;
namespace kit = huxerui::agentkit;

using PreviewTestResources = agentkit_test::PackagedResources;

class UiTest final : public huxerui::testing::UiTest {
 public:
  explicit UiTest(const Application& application, UiTestOptions options = {})
      : huxerui::testing::UiTest(application, WithResources(std::move(options))) {}

 private:
  static UiTestOptions WithResources(UiTestOptions options) {
    if (!options.resource_provider) options.resource_provider = std::make_shared<PreviewTestResources>();
    return options;
  }
};

void Wait(UiTest& preview, const std::function<bool()>& established, const char* message, std::chrono::seconds timeout = 8s) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!established() && std::chrono::steady_clock::now() < deadline) {
    preview.Pump(12ms);
    std::this_thread::sleep_for(2ms);
  }
  if (!established()) throw std::runtime_error(message);
}

void SettlePresentationExit(UiTest& preview) {
  preview.Pump();
  preview.Pump(300ms);
  preview.Pump();
}

std::optional<UiNodeQuery> MessageText(UiTest& preview, const std::string& text) {
  auto message = preview.Find(UiSelector::AllOf(
      UiSelector::Type<Text>(), UiSelector::Key("chat-selectable-text"), UiSelector::Text(text)));
  if (message.Count() == 1 && message.One().in_viewport) return message;
  return {};
}

bool ShowsText(UiTest& preview, const std::string& text) {
  return preview.Find(UiSelector::Text(text)).Exists();
}

void CreateAndApprove(const Application& application) {
  UiTest preview(application, {.viewport = {1080.0F, 760.0F}});
  auto draft = preview.Find(UiSelector::Type<TextField>());
  auto send = preview.Find(UiSelector::Key("chat-send/Send"));
  auto approval = preview.Find(UiSelector::Text("Confirm preview action"));

  Wait(preview, [&] { return draft.Exists(); }, "conversation composer did not mount");
  draft.Tap();
  draft.ReplaceText("approval");
  Wait(preview, [&] { return send.One().enabled; }, "SQLite-backed preview did not start");
  send.Tap();
  Wait(preview, [&] { return approval.Exists(); }, "tool approval did not become visible");
  preview.Find(UiSelector::AllOf(UiSelector::Type<Button>(), UiSelector::Text("Approve"))).Tap();
  Wait(preview, [&] { return ShowsText(preview, "Preview action completed."); }, "tool did not return to its original conversation");
  if (approval.Exists()) throw std::runtime_error("Approval is still visible after completion");
  Wait(preview, [&] {
    return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists();
  }, "approved run did not settle before restart");
}

void ReopenConversation(const Application& application) {
  UiTest preview(application, {.viewport = {1080.0F, 760.0F}});
  auto conversation = preview.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text("approval"));
  Wait(preview, [&] { return conversation.Exists(); }, "directory did not restore the conversation");
  conversation.Tap();
  Wait(preview, [&] { return ShowsText(preview, "Preview action completed."); }, "restored conversation did not contain the committed result");
  if (preview.Find(UiSelector::Text("Confirm preview action")).Exists()) {
    throw std::runtime_error("Restart repeated a consumed approval");
  }
}

UiSelector ButtonText(const char* label) {
  if (label == std::string_view("Send") || label == std::string_view("Queue message") || label == std::string_view("Send as new task"))
    return UiSelector::Key(std::string("chat-send/") + label);
  if (label == std::string_view("New group")) return UiSelector::Key("new-group");
  if (label == std::string_view("Goal")) return UiSelector::Key("composer-add");
  if (label == std::string_view("Close goal")) return UiSelector::Key("goal-close");
  if (label == std::string_view("Compare alternatives")) return UiSelector::Key("comparison-entry");
  if (label == std::string_view("Back to comparison")) return UiSelector::Key("comparison-return");
  if (label == std::string_view("Back to conversation")) return UiSelector::Key("back-to-conversation");
  if (label == std::string_view("Jump to latest")) return UiSelector::Key("jump-to-latest");
  return UiSelector::AllOf(UiSelector::Type<Button>(), UiSelector::Text(label));
}

UiSelector ReviewCard(std::string_view label) {
  return UiSelector::Key("artifact-review-action/" + std::string(label));
}

UiNodeQuery PendingConversation(UiTest& ui, std::string title) {
  return ui.Find(UiSelector::Key("pending-session-title/" + title));
}

void ExpandLatestWorkGroup(UiTest& preview);

void TapControl(UiTest& preview, UiSelector selector, const char* label, const char* scroll_key, float scroll_step);

constexpr auto ReportChartFilename = "\xe5\x9b\xa2\xe9\x98\x9f\xe6\x9e\x84\xe6\x88\x90.csv";

void VerifyReportChart(const File& root) {
  const auto database = root.Child("sessions.sqlite3");
  const auto output = root.Child("exports").Child(ReportChartFilename);
  Application application{App, {.application_hooks = {MakePreviewInstaller(database, false)}}};
  const auto approval = UiSelector::Text("Export report chart");
  const UiTestOptions options{.viewport = {1080.0F, 920.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()};
  {
    UiTest preview(application, options);
    auto composer = preview.Find(UiSelector::Type<TextField>());
    Wait(preview, [&] { return composer.Exists(); }, "Chart composer did not mount");
    composer.Tap();
    composer.ReplaceText("Pie chart:\n"
        R"({"title":"Team allocation","categories":[{"label":"Operations","value":6},{"label":"Support","value":2},{"label":"Product","value":2}]})");
    Wait(preview, [&] { return preview.Find(ButtonText("Send")).One().enabled; }, "Chart request cannot be submitted");
    preview.Find(ButtonText("Send")).Tap();
    auto chart = preview.Find(UiSelector::Key("chart-pie"));
    Wait(preview, [&] {
      return chart.Exists() && chart.One().in_viewport && ShowsText(preview, "Team allocation") && ShowsText(preview, "6  60%");
    }, "Model chart did not render with its category proportions");
    preview.Find(UiSelector::Key("chart-category-1")).Tap();
    Wait(preview, [&] { return ShowsText(preview, "6  75%"); }, "Chart filter did not update its proportions");
    auto name = preview.Find(UiSelector::Key("chart-file-name"));
    name.Tap();
    name.ReplaceText("../Chart.csv");
    preview.Find(ButtonText("Export CSV")).Tap();
    Wait(preview, [&] { return ShowsText(preview, "Enter a .csv file name in the export folder"); },
        "Chart export accepted a file name outside the export folder");
    if (root.Child("Chart.csv").Exists() || preview.Find(approval).Exists())
      throw std::runtime_error("An invalid chart submission staged a write");
    name.Tap();
    name.ReplaceText(ReportChartFilename);
    preview.Find(ButtonText("Export CSV")).Tap();
    Wait(preview, [&] { return preview.Find(approval).Exists() && ShowsText(preview, "Operations  6\nProduct  2"); },
        "Selected chart categories were not staged for approval");
    if (output.Exists()) throw std::runtime_error("Chart was written before approval");
  }
  {
    UiTest preview(application, options);
    auto conversation = PendingConversation(preview, "Pie chart:");
    Wait(preview, [&] { return conversation.Exists(); }, "Chart conversation did not restore");
    conversation.Tap();
    Wait(preview, [&] { return preview.Find(approval).Exists(); }, "Chart export approval was lost on restart");
    if (output.Exists() || preview.Find(ButtonText("Export CSV")).Exists())
      throw std::runtime_error("Restored chart reopened the submitted form or wrote before approval");
    preview.Find(ButtonText("Approve")).Tap();
    Wait(preview, [&] {
      return output.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists();
    }, "Approved chart export did not finish");
    ExpandLatestWorkGroup(preview);
    TapControl(preview, UiSelector::Text("preview.report.chart.export \xc2\xb7 Completed"),
        "The chart export result could not be expanded", "agent-chat-history", -96.0F);
    Wait(preview, [&] { return ShowsText(preview, "Saved " + output.Path()); }, "The approved chart export receipt was not visible");
    const auto bytes = output.ReadBytes();
    if (!bytes.Succeeded()) throw std::runtime_error(bytes.Error().message);
    const std::string_view csv(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    if (csv != "Category,Value\r\n\"Operations\",6\r\n\"Product\",2\r\n")
      throw std::runtime_error("CSV did not match the selection that was approved");
  }
}

void ClickPreviewMouse(UiTest& preview, Rect bounds) {
  const Point position{bounds.x + bounds.width * 0.5F, bounds.y + bounds.height * 0.5F};
  preview.SendPointer({.type = PointerEventType::Move, .pointer_id = 1, .position = position,
      .device_kind = PointerDeviceKind::Mouse});
  preview.Pump(16ms);
  preview.TapAt(position, {.device_kind = PointerDeviceKind::Mouse});
}

void TapControl(UiTest& preview, UiSelector selector, const char* label, const char* scroll_key = "ppt-form-scroll",
                float scroll_step = 95.0F) {
  auto control = preview.Find(selector);
  Wait(preview, [&] { return control.Count() == 1 && control.One().enabled; }, label);
  if (!control.One().in_viewport) {
    const auto scroll = preview.Find(UiSelector::Key(scroll_key));
    if (!scroll.Exists()) throw std::runtime_error(std::string(label) + " is outside the viewport");
    control = scroll.ScrollUntil(selector, {.step = {0.0F, scroll_step}});
  }
  control.Tap();
}

void OpenPptForm(UiTest& preview, UiSelector form) {
  const auto editor = preview.Find(form);
  const auto card = preview.Find(UiSelector::Key("open-ppt-form"));
  Wait(preview, [&] { return editor.Exists() || (card.Exists() && card.One().in_viewport); },
      "The presentation review card was unavailable");
  if (!editor.Exists()) card.Tap();
  Wait(preview, [&] { return editor.Exists(); }, "The presentation form did not open on its own page");
}

void TapComposerItem(UiTest& preview, const char* label) {
  if (std::string_view(label) == "Goal")
    Wait(preview, [&] { return preview.Find(UiSelector::Key("agent-chat-history")).Exists(); },
        "The conversation did not open before selecting Goal");
  const auto add = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Add to conversation")));
  Wait(preview, [&] { return add.Count() == 1 && !add.One().offscreen && add.One().enabled; }, "The add menu was unavailable");
  add.PerformSemanticAction({SemanticActionKind::Activate, {}});
  const auto item = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label(label)));
  try {
    Wait(preview, [&] { return item.Exists() && item.One().enabled && !item.One().offscreen; }, label);
  } catch (...) {
    const auto file = std::filesystem::temp_directory_path() / ("ganwork-composer-menu-" + kit::NewCommandId().value + ".snapshot");
    static_cast<void>(File(file.u8string()).WriteString(preview.CaptureSnapshot().ToString()));
    std::cerr << "Composer menu fixture: " << file << '\n';
    throw;
  }
  ClickPreviewMouse(preview, item.One().bounds);
  Wait(preview, [&] { return !item.Exists(); }, "The add menu did not close");
  SettlePresentationExit(preview);
}

void TapFormButton(UiTest& preview, const char* label) {
  const auto action = std::string_view(label);
  if (action == "Goal") return TapComposerItem(preview, label);
  if (action == "Confirm outline" || action == "Draft outline") OpenPptForm(preview, ButtonText(label));
  TapControl(preview, ButtonText(label), label);
}

void StartProjectDraft(UiTest& preview, const File& workspace) {
  const auto label = "New conversation in " + workspace.Name();
  const auto action = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label(label)));
  Wait(preview, [&] { return action.Exists() && action.One().enabled && !action.One().offscreen; }, label.c_str());
  action.PerformSemanticAction({SemanticActionKind::Activate, {}});
}

void TapWorkspaceAction(UiTest& preview, const char* label) {
  auto trigger = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Workspace actions")));
  Wait(preview, [&] { return trigger.Count() == 1 && trigger.One().enabled && !trigger.One().offscreen; },
      "Workspace actions were not available");
  trigger.PerformSemanticAction({SemanticActionKind::Activate, {}});
  const auto menu_items = UiSemanticSelector::Role(SemanticRole::MenuItem);
  auto item = preview.FindSemantics(UiSemanticSelector::AllOf(menu_items, UiSemanticSelector::Label(label)));
  Wait(preview, [&] { return item.Count() == 1 && item.One().enabled && !item.One().offscreen; }, label);
  item.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Wait(preview, [&] { return !item.Exists(); }, "The workspace actions menu did not close");
  SettlePresentationExit(preview);
}

UiNodeQuery ConversationRow(UiTest& preview, const std::string& title) {
  return preview.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text(title));
}

void FocusPreviewEditor(UiTest& preview, const UiNodeQuery& editor, const char* failure) {
  Wait(preview, [&] {
    if (!editor.Exists() || !editor.One().in_viewport) return false;
    if (!editor.One().focused || !preview.ActiveTextInput()) ClickPreviewMouse(preview, editor.One().visible_bounds);
    return editor.One().focused && preview.ActiveTextInput().has_value();
  }, failure);
}

void SelectHistoryText(UiTest& preview, const UiNodeQuery& message, TextRange range) {
  Wait(preview, [&] { return message.Exists() && message.One().in_viewport; }, "Historical text was not visible");
  const auto node = message.One();
  const auto bounds = node.visible_bounds;
  preview.TapAt({bounds.x + 1.0F, bounds.y + std::min(bounds.height / 2, 8.0F)}, {.device_kind = PointerDeviceKind::Mouse});
  if (node.value || preview.ActiveTextInput()) throw std::runtime_error("Historical text opened an edit session");
  preview.PressKey(Key::Home);
  const AttributedText text(*node.text);
  const auto scalar_count = [&](TextRange span) {
    return std::ranges::count_if(text.TextInRange(span), [](unsigned char byte) { return (byte & 0xc0) != 0x80; });
  };
  for (auto count = scalar_count({0, range.start}); count > 0; --count) preview.PressKey(Key::ArrowRight);
  for (auto count = scalar_count(range); count > 0; --count) preview.PressKey(Key::ArrowRight, {.shift = true});
}

void ExpandLatestWorkGroup(UiTest& preview) {
  const auto group = [](const SemanticNode& entry) {
    if (entry.offscreen || entry.expanded != false) return false;
    const auto label = std::string_view(entry.label).substr(0, entry.label.find(" \xc2\xb7 "));
    return label == "1 operation" || (label.ends_with(" operations") && !label.empty() && label.front() >= '0' && label.front() <= '9');
  };
  Wait(preview, [&] {
    const auto buttons = preview.FindSemantics(UiSemanticSelector::Role(SemanticRole::Button)).All();
    const auto latest = std::find_if(buttons.rbegin(), buttons.rend(), group);
    if (latest == buttons.rend()) return false;
    ClickPreviewMouse(preview, latest->bounds);
    return true;
  }, "The latest work group was not visible");
}

UiSelector RevealChatTool(UiTest& ui, const kit::SessionSnapshot& state, const kit::ToolCallId& id) {
  const auto step = UiSelector::Key("chat-tool-toggle/" + id.value);
  if (!ui.Find(step).Exists()) {
    for (const auto& tool : state.tools) {
      const auto group = UiSelector::Key("chat-work-toggle/" + tool.id.value);
      if (!ui.Find(group).Exists()) continue;
      TapControl(ui, group, "The work group could not be expanded", "agent-chat-history", -96.0F);
      ui.Pump(16ms);
      if (ui.Find(step).Exists()) break;
    }
  }
  return step;
}

void CheckCTestDisclosure(UiTest& preview, std::string_view message, std::string_view reason = {}) {
  auto output = preview.Find(UiSelector::Key("ctest-output"));
  if (output.Exists()) throw std::runtime_error("CTest output expanded before it was requested");
  const auto label = ShowsText(preview, "Run workspace tests · Completed") ?
      "Run workspace tests · Completed" : "Run workspace tests · Failed";
  const auto step = UiSelector::Text(label);
  const auto toggle = [&] {
    TapControl(preview, step, "CTest activity was not visible", "agent-chat-history", -96.0F);
  };
  toggle();
  Wait(preview, [&] {
    return output.Exists() && (reason.empty() || ShowsText(preview, std::string(reason))) &&
        std::ranges::any_of(output.Find(UiSelector::Type<Text>()).All(), [&](const auto& entry) {
      return entry.text && entry.text->find(message) != std::string::npos && entry.text->find('\x1b') == std::string::npos &&
          entry.text->find("[HANDLER_OUTPUT]") == std::string::npos && entry.text->find("[ERROR_MESSAGE]") == std::string::npos;
    });
  }, "CTest output did not display the readable diagnostic");
  toggle();
  Wait(preview, [&] { return !output.Exists(); }, "CTest output did not collapse");
}

void TapReviewCard(UiTest& preview, const char* label) {
  TapControl(preview, ReviewCard(label), label);
}

void OpenDesignDetails(UiTest& preview, kit::Revision version, float scroll = 96.0F) {
  const auto key = "artifact-review-action/Review artifact v" + std::to_string(version);
  const auto action = preview.FindSemantics(UiSemanticSelector::Identifier(key));
  Wait(preview, [&] { return action.Exists() && action.One().enabled; }, "The design version did not offer details");
  if (action.One().offscreen)
    static_cast<void>(preview.Find(UiSelector::Key("agent-chat-history")).ScrollUntil(UiSelector::Key(key), {.step = {0.0F, scroll}}));
  Wait(preview, [&] { return !action.One().offscreen; }, "The design details action did not scroll into view");
  action.PerformSemanticAction({SemanticActionKind::Activate, {}});
}

void ApproveConversationChange(UiTest& preview) {
  const auto approve = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Approve")));
  Wait(preview, [&] { return approve.Count() == 1 && approve.One().enabled; }, "The change was not ready to approve");
  approve.PerformSemanticAction({SemanticActionKind::Activate, {}});
}

void OpenApprovalArtifact(UiTest& preview, const kit::ArtifactRef& ref) {
  const auto key = "artifact-review/" + ref.id.value + "/" + std::to_string(ref.version);
  auto attachment = preview.FindSemantics(UiSemanticSelector::Identifier(key));
  Wait(preview, [&] { return attachment.Count() == 1 && attachment.One().enabled; },
      "The approval did not offer the exact attachment");
  attachment.PerformSemanticAction({SemanticActionKind::Activate, {}});
}

void ChooseDraftAssistant(UiTest& preview, const char* label) {
  const auto selector = preview.Find(UiSelector::Key("draft-assistant"));
  Wait(preview, [&] { return selector.Exists() && selector.One().enabled && selector.One().in_viewport; },
      "The draft assistant selector did not mount");
  const auto chosen = selector.Find(UiSelector::Text(label));
  if (chosen.Exists()) return;
  ClickPreviewMouse(preview, selector.One().visible_bounds);
  const auto item = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label(label)));
  Wait(preview, [&] { return item.Exists() && !item.One().offscreen && item.One().enabled; },
      "The draft assistant option did not open");
  ClickPreviewMouse(preview, item.One().bounds);
  Wait(preview, [&] { return chosen.Exists() && !item.Exists(); }, "The draft assistant did not change");
  SettlePresentationExit(preview);
}

std::string ReviewedDiff(UiTest& preview) {
  const auto reviews = preview.FindSemantics(UiSemanticSelector::Identifier("code-diff")).All();
  if (reviews.empty()) return {};
  const auto fields = preview.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).All();
  const auto patch = std::ranges::find_if(fields, [&](const SemanticNode& field) { return field.parent == reviews.front().id; });
  return patch == fields.end() ? std::string{} : patch->value;
}

std::size_t SelectDiffExcerpt(UiTest& preview, const UiNodeQuery& diff, std::string_view excerpt) {
  const auto text = ReviewedDiff(preview);
  const auto offset = text.find(excerpt);
  if (offset == text.npos) throw std::runtime_error("The review opened the wrong file preview");
  diff.Tap();
  preview.PressKey(Key::A, {.control = true});
  preview.PressKey(Key::ArrowLeft);
  for (std::size_t i = 0; i < offset; ++i) preview.PressKey(Key::ArrowRight);
  for (std::size_t i = 0; i < excerpt.size(); ++i) preview.PressKey(Key::ArrowRight, {.shift = true});
  return offset;
}

void AskAboutSelection(UiTest& preview, const std::string& excerpt) {
  const auto side = preview.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
      UiSemanticSelector::Label("Side chat"), UiSemanticSelector::Enabled(true)));
  Wait(preview, [&] { return side.Count() == 1 && !side.One().offscreen; },
      "The selected artifact did not offer side chat");
  side.PerformSemanticAction({SemanticActionKind::Activate, {}});
  auto question = preview.Find(UiSelector::Key("side-chat-question"));
  auto failure = preview.Find(UiSelector::Key("source-selection-error"));
  const auto waiting = "The artifact side chat did not open for " + excerpt;
  Wait(preview, [&] { return question.Exists() || failure.Exists(); }, waiting.c_str());
  if (failure.Exists()) throw std::runtime_error(failure.One().text.value_or("The artifact selection was rejected"));
  FocusPreviewEditor(preview, question, "The artifact side chat question did not accept focus");
  question.ReplaceText("Explain this selected artifact fragment");
  preview.Find(UiSelector::Key("side-chat-pane")).Find(UiSelector::Key("chat-send/Send")).Tap();
  const auto reply = "Selected text: " + excerpt;
  Wait(preview, [&] { return MessageText(preview, reply).has_value(); }, "The model received a different artifact fragment");
  auto editor = MessageText(preview, reply).value();
  SelectHistoryText(preview, editor, {15, TextEditingValue::FromText(reply).selection.active});
  auto bring_back = preview.Find(UiSelector::Key("side-chat-return-selection"));
  Wait(preview, [&] { return bring_back.Exists(); }, "The artifact reply could not be brought back");
  bring_back.Tap();
  const auto composer = preview.Find(UiSelector::Key("composer"));
  Wait(preview, [&] { return !preview.Find(UiSelector::Key("side-chat-pane")).Exists() &&
      composer.Exists() && composer.One().in_viewport && composer.One().focused &&
      preview.Find(ButtonText("Remove conclusion")).Exists(); }, "The side chat did not return to the focused conversation draft");
}

void CheckReturnedConclusion(UiTest& preview, const std::string& text) {
  auto chip = preview.Find(ButtonText("Remove conclusion"));
  Wait(preview, [&] { return chip.Count() == 1 && chip.One().in_viewport; }, "The artifact conclusion did not reach the main draft");
  if (!preview.Find(UiSelector::Text(text)).Exists()) throw std::runtime_error("The draft received a different conclusion");
  chip.Tap();
}

void DraftPresentationOutline(UiTest& preview) {
  ChooseDraftAssistant(preview, "PPT");
  auto prompt = preview.Find(UiSelector::Key("new-conversation-composer"));
  FocusPreviewEditor(preview, prompt, "The presentation draft did not receive focus");
  prompt.ReplaceText("Product rollout\nReview the outline first");
  Wait(preview, [&] { return preview.Find(ButtonText("Send")).One().enabled; }, "PPT conversation is not ready");
  preview.Find(ButtonText("Send")).Tap();
  const auto card = preview.Find(UiSelector::Key("open-ppt-form"));
  Wait(preview, [&] { return card.Exists() && preview.Find(UiSelector::Key("composer")).Exists(); },
      "The optional outline review did not leave the conversation available");
  if (preview.Find(UiSelector::Key("slide-title-0")).Exists() || preview.Find(UiSelector::Key("ppt-audience")).Exists())
    throw std::runtime_error("The PPT form appeared over the conversation");
  OpenPptForm(preview, UiSelector::Key("slide-title-0"));
}

void RequestStagedPptExport(UiTest& preview, const std::string& filename, std::string_view title) {
  TapFormButton(preview, "Export PowerPoint");
  const auto field = preview.Find(UiSelector::Key("ppt-review-export-name"));
  FocusPreviewEditor(preview, field, "The export file name was unavailable");
  field.ReplaceText(filename);
  TapFormButton(preview, "Review export");
  TapFormButton(preview, "Done");
  Wait(preview, [&] { return !preview.Find(ButtonText("Done")).Exists(); }, "The export dialog did not close");
  const auto back = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Back to conversation")));
  Wait(preview, [&] { return back.Count() == 1 && back.One().enabled; }, "The presentation could not return to the conversation");
  back.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Wait(preview, [&] { return !preview.Find(UiSelector::Key("artifact-review-heading")).Exists(); },
      "The artifact review stayed open after returning to the conversation");
  const auto pending = PendingConversation(preview, std::string(title));
  Wait(preview, [&] { return pending.Exists(); }, "The staged export did not persist its pending approval");
}

void PreparePresentation(const Application& application, const File& output) {
  UiTest preview(application, {.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  DraftPresentationOutline(preview);
  auto title = preview.Find(UiSelector::Key("slide-title-0"));
  const auto outline_index = preview.Find(UiSelector::Key("outline-slide-index"));
  const auto outline_editor = preview.Find(UiSelector::Key("outline-slide-editor"));
  Wait(preview, [&] { return outline_index.Exists() && outline_editor.Exists() &&
      outline_index.One().bounds.x + outline_index.One().bounds.width <= outline_editor.One().bounds.x; },
      "The outline index did not sit next to the editor");
  const auto focused_request = preview.Find(UiSelector::Key("interaction-review-content"));
  const float outline_width = focused_request.One().bounds.width;
  preview.SetWindowMetrics({.viewport = {1760.0F, 1120.0F}});
  Wait(preview, [&] { return focused_request.One().bounds.width > outline_width + 450.0F; },
      "The focused outline did not fill the space made available by the wider window");
  title.Tap();
  title.ReplaceText("Approved rollout");
  preview.SetWindowMetrics({.viewport = {430.0F, 760.0F}});
  Wait(preview, [&] { return outline_index.One().bounds.y + outline_index.One().bounds.height <= outline_editor.One().bounds.y &&
      title.One().value == "Approved rollout"; }, "The outline did not stack its index and preserve its draft at narrow widths");
  preview.SetWindowMetrics({.viewport = {1080.0F, 880.0F}});
  auto next_outline = outline_index.Find(UiSelector::Key("outline-slide/2"));
  Wait(preview, [&] { return outline_index.One().bounds.x + outline_index.One().bounds.width <= outline_editor.One().bounds.x &&
      next_outline.Exists() && next_outline.One().in_viewport; }, "The second outline entry was not visible in the wide editor");
  next_outline.Tap({.device_kind = PointerDeviceKind::Mouse});
  auto second = preview.Find(UiSelector::Key("slide-title-1"));
  Wait(preview, [&] { return second.Exists(); }, "Second outline slide did not mount");
  second.Tap();
  second.ReplaceText("Validated operations");
  TapFormButton(preview, "Add slide");
  auto third = preview.Find(UiSelector::Key("slide-title-2"));
  Wait(preview, [&] { return third.Exists(); }, "The third slide did not mount");
  third.Tap();
  third.ReplaceText("Review limits");
  auto bullets = preview.Find(UiSelector::Key("slide-bullets-2"));
  bullets.Tap();
  bullets.ReplaceText("Brief & revise <option>");
  TapFormButton(preview, "Confirm outline");
  const auto card = ReviewCard("Review artifact v1");
  TapControl(preview, card, "The generated presentation card was unavailable", "agent-chat-history", 96.0F);
  auto first_preview = preview.Find(UiSelector::Text("Approved rollout"));
  const auto stage = preview.Find(UiSelector::Key("presentation-slide"));
  const auto full_slide_visible = [&] {
    if (!stage.Exists()) return false;
    const auto picture = stage.One();
    const auto& bounds = picture.bounds;
    return std::abs(bounds.width * 9.0F / 16.0F - bounds.height) <= 1.0F &&
        picture.visible_bounds.height >= bounds.height - 1.0F;
  };
  Wait(preview, [&] { return first_preview.Exists() && full_slide_visible() && stage.One().bounds.height >= 250.0F; },
      "The export preview did not fit a full widescreen slide above its controls");
  const auto page_picker = preview.Find(UiSelector::Key("presentation-slide-picker"));
  page_picker.Tap();
  const auto second_preview = preview.Find(UiSelector::Text("2. Validated operations"));
  Wait(preview, [&] { return second_preview.Exists() && second_preview.One().in_viewport; }, "The preview did not offer the slide by title");
  second_preview.Tap();
  SettlePresentationExit(preview);
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Validated operations")).Exists() &&
      preview.Find(UiSelector::Key("presentation-diagram")).Exists(); },
      "Staged presentation did not preserve the edited slide and its diagram");
  const auto wide_stage = stage.One().bounds;
  preview.SetWindowMetrics({.viewport = {1760.0F, 1120.0F}});
  Wait(preview, [&] { return full_slide_visible() && stage.One().bounds.width > wide_stage.width + 350.0F &&
      ShowsText(preview, "Validated operations"); }, "The preview did not enlarge the selected slide in a wider window");
  preview.SetWindowMetrics({.viewport = {520.0F, 800.0F}});
  Wait(preview, [&] { return full_slide_visible() && stage.One().bounds.height < wide_stage.height &&
      ShowsText(preview, "Validated operations"); },
      "The narrower preview clipped its slide or changed the aspect ratio");
  preview.SetWindowMetrics({.viewport = {1080.0F, 880.0F}});
  Wait(preview, [&] { return full_slide_visible() && stage.One().bounds.height >= wide_stage.height - 1.0F; },
      "The preview did not restore its wide stage before export");
  RequestStagedPptExport(preview, output.Name(), "Product rollout");
  if (output.Exists()) throw std::runtime_error("Preview exported a PPTX before user approval");
}

std::string ReadPart(archive::ArchiveReader& source, std::string_view path) {
  auto bytes = source.ReadEntry(path);
  if (!bytes.Succeeded()) throw std::runtime_error(bytes.Error().message);
  return {reinterpret_cast<const char*>(bytes->data()), bytes->size()};
}

void RestartAndExport(const Application& application, const File& output, const std::filesystem::path& staging) {
  UiTest preview(application, {.viewport = {1080.0F, 880.0F}});
  auto conversation = PendingConversation(preview, "Product rollout");
  Wait(preview, [&] { return conversation.Exists(); }, "PPT conversation did not restore with a pending request");
  conversation.Tap();
  auto approval = preview.Find(UiSelector::Text("Export PowerPoint"));
  Wait(preview, [&] { return approval.Exists(); }, "PPT export approval did not survive restart");
  if (output.Exists()) throw std::runtime_error("Restart bypassed the export approval");
  preview.Find(ButtonText("Approve")).Tap();
  Wait(preview, [&] { return output.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
       "Approved PPTX export did not settle");

  auto exported = archive::ArchiveReader::Open(output);
  if (!exported.Succeeded()) throw std::runtime_error(exported.Error().message);
  if (ReadPart(exported.Value(), "ppt/slides/slide1.xml").find("Approved rollout") == std::string::npos ||
      ReadPart(exported.Value(), "ppt/slides/slide2.xml").find("Validated operations") == std::string::npos ||
      ReadPart(exported.Value(), "ppt/slides/slide3.xml").find("Brief &amp; revise &lt;option&gt;") == std::string::npos) {
    throw std::runtime_error("Exported PPTX does not match the approved outline");
  }
  auto exported_bytes = output.ReadBytes();
  if (!exported_bytes.Succeeded()) throw std::runtime_error(exported_bytes.Error().message);
  std::size_t staged_count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(staging)) {
    if (entry.path().extension() != ".pptx") continue;
    ++staged_count;
    auto bytes = File(entry.path().u8string()).ReadBytes();
    if (!bytes.Succeeded() || bytes.Value() != exported_bytes.Value()) {
      throw std::runtime_error("Exported bytes do not match the staged version");
    }
  }
  if (staged_count != 1) throw std::runtime_error("Recovery regenerated the staged artifact");
}

void VerifyDirectPresentation(const File& root);

void VerifyPresentationFailures(const File& root) {
  VerifyDirectPresentation(root.Child("direct"));
  const auto generation = root.Child("generation");
  if (!generation.CreateDirectories() || !generation.Child("presentations").WriteString("Staging is blocked"))
    throw std::runtime_error("Could not create the blocked staging fixture");
  const UiTestOptions options{.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(generation.Child("sessions.sqlite3"), false)}}};
    UiTest preview(application, options);
    DraftPresentationOutline(preview);
    TapFormButton(preview, "Confirm outline");
    Wait(preview, [&] {
      return ShowsText(preview, "Could not create presentation staging directory") && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists();
    }, "PPTX generation failure did not settle in the original conversation");
    if (preview.Find(ReviewCard("Review artifact v1")).Exists() || preview.Find(ButtonText("Review export")).Exists() ||
        generation.Child("exports").Child("Presentation.pptx").Exists())
      throw std::runtime_error("Failed generation exposed an artifact or offered an export");
  }

  const auto exporting = root.Child("export");
  const auto output = exporting.Child("exports").Child("Presentation.pptx");
  const Application application{App, {.application_hooks = {MakePreviewInstaller(exporting.Child("sessions.sqlite3"), false)}}};
  PreparePresentation(application, output);
  if (!output.WriteString("Existing file")) throw std::runtime_error("Could not create the competing export destination");
  {
    UiTest preview(application, options);
    auto conversation = PendingConversation(preview, "Product rollout");
    Wait(preview, [&] { return conversation.Exists(); }, "The export approval did not recover before the failure case");
    conversation.Tap();
    Wait(preview, [&] { return preview.Find(UiSelector::Text("Export PowerPoint")).Exists(); }, "Missing recovered export plan");
    TapFormButton(preview, "Approve");
    Wait(preview, [&] {
      return ShowsText(preview, "Export target already exists") && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists();
    }, "The export conflict did not settle in the original conversation");
    const auto contents = output.ReadString();
    if (!contents.Succeeded() || contents.Value() != "Existing file")
      throw std::runtime_error("The failed export altered the existing destination");
  }
  {
    UiTest preview(application, options);
    auto conversation = ConversationRow(preview, "Product rollout");
    Wait(preview, [&] { return conversation.Exists(); }, "The failed export conversation did not reopen");
    conversation.Tap();
    auto review = preview.Find(ReviewCard("Review artifact v1"));
    Wait(preview, [&] { return review.Exists(); }, "The failed export lost the staged presentation version");
    if (!review.One().in_viewport) {
      review = preview.Find(UiSelector::Key("agent-chat-history")).ScrollUntil(ReviewCard("Review artifact v1"),
          {.step = {0.0F, -95.0F}});
    }
    review.Tap();
    Wait(preview, [&] { return ShowsText(preview, "Approved rollout"); }, "The original staged slide content could not be reviewed");
  }
}

void StageDesign(const Application& application, const std::filesystem::path& storage) {
  UiTest preview(application, {.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  ChooseDraftAssistant(preview, "Design");
  auto draft = preview.Find(UiSelector::Key("new-conversation-composer"));
  FocusPreviewEditor(preview, draft, "The design draft did not receive focus");
  draft.ReplaceText("Settings wireframe\nReview the design first");
  auto send = preview.Find(ButtonText("Send"));
  Wait(preview, [&] { return send.One().enabled; }, "design input is not ready");
  send.Tap();
  auto review = preview.Find(ButtonText("Review design"));
  Wait(preview, [&] { return review.Exists() && review.One().in_viewport; }, "design draft was not offered for review", 25s);
  review.Tap();
  auto theme = preview.Find(UiSelector::Key("design-node/theme"));
  Wait(preview, [&] { return theme.Exists() && theme.One().in_viewport &&
      preview.Find(UiSelector::Key("design-hit/theme")).Exists(); }, "the A2UI design nodes were not available for review");
  const auto title = preview.Find(UiSelector::Key("design-hit/heading")).One().bounds;
  const auto field = preview.Find(UiSelector::Key("design-hit/theme")).One().bounds;
  if (title.y + title.height > field.y)
    throw std::runtime_error("The generated design heading overlaps the input");
  theme.Tap();
  Wait(preview, [&] {
    return preview.Find(UiSelector::Text("Default to the system setting and expose available choices.")).Exists();
  }, "selecting a node did not show its annotation");
  const auto board = preview.Find(UiSelector::Key("design-surface"));
  const auto original_board = board.One().bounds;
  preview.SetWindowMetrics({.viewport = {1760.0F, 1120.0F}});
  Wait(preview, [&] {
    const auto resized = board.One().bounds;
    return resized.width > original_board.width + 450.0F &&
        preview.Find(UiSelector::Key("design-selection/theme")).Exists();
  }, "The design review did not resize the surface and preserve its selection");
  if (std::filesystem::exists(storage)) throw std::runtime_error("Unapproved design was written");
}

void ReviewCopiedPresentation(const Application& application) {
  UiTest preview(application, {.viewport = {1080.0F, 920.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  auto source = preview.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text("Product rollout"));
  Wait(preview, [&] { return source.Count() == 1 && source.One().key.has_value(); }, "The source presentation is unavailable");
  const auto key = std::get<std::string>(*source.One().key);
  auto more = preview.Find(UiSelector::Key("session-actions/" + key));
  Wait(preview, [&] { return more.Count() == 1 && more.One().in_viewport; }, "The presentation copy action is unavailable");
  more.Tap();
  auto copy = preview.Find(UiSelector::Text("Copy conversation"));
  Wait(preview, [&] { return copy.Count() == 1 && copy.One().in_viewport; }, "The presentation copy menu did not open");
  copy.Tap();
  auto branch = preview.Find(UiSelector::Text("Product rollout (copy)"));
  auto artifacts = preview.Find(ReviewCard("Review artifact v1"));
  Wait(preview, [&] {
    return branch.Count() >= 2 && std::ranges::any_of(artifacts.All(), &UiNodeInfo::in_viewport);
  }, "The copied history did not show an inherited PowerPoint reference");
  const auto open_review = [&] {
    const auto review = preview.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
        UiSemanticSelector::Label("Review Product rollout.pptx v1")));
    Wait(preview, [&] { return review.Count() == 1; }, "The inherited presentation action did not become available");
    review.PerformSemanticAction({SemanticActionKind::Activate, {}});
  };
  open_review();
  auto summary = preview.Find(UiSelector::Key("presentation-slide"));
  Wait(preview, [&] { return summary.Exists() && summary.One().in_viewport; }, "The inherited PowerPoint preview did not open");
  const auto heading = preview.Find(UiSelector::Key("artifact-review-heading"));
  Wait(preview, [&] { return heading.Find(UiSelector::Text("Product rollout.pptx")).Exists() &&
      heading.Find(UiSelector::Text("Version 1")).Exists(); }, "The review did not show the inherited artifact name and exact version together");
  for (const auto* page : {"2 / 3", "3 / 3"}) {
    const auto next = preview.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
        UiSemanticSelector::Label("Next slide"), UiSemanticSelector::Enabled(true)));
    Wait(preview, [&] { return next.Count() == 1; }, "The copied presentation could not advance");
    next.PerformSemanticAction({SemanticActionKind::Activate, {}});
    Wait(preview, [&] { return ShowsText(preview, page); }, "The copied presentation did not change slides");
  }
  constexpr auto bullet = "Brief & revise <option>";
  const auto excerpt_action = preview.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
      UiSemanticSelector::Label(bullet)));
  Wait(preview, [&] { return excerpt_action.Count() == 1; }, "The copied presentation did not show the expected excerpt");
  excerpt_action.PerformSemanticAction({SemanticActionKind::Activate, {}});
  AskAboutSelection(preview, bullet);
  Wait(preview, [&] { return !summary.Exists() && artifacts.Exists(); }, "Closing preview lost the conversation history");
  CheckReturnedConclusion(preview, bullet);
  open_review();
  Wait(preview, [&] { return summary.Exists() && preview.Find(UiSelector::Text("3 / 3")).Exists(); },
      "Reopening the presentation review lost its last page");
}

void ApproveAndReviseDesign(const Application& application, const std::filesystem::path& storage) {
  UiTest preview(application, {.viewport = {1080.0F, 880.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  const auto visible = [&](const char* text) {
    return std::ranges::any_of(preview.Find(UiSelector::Text(text)).All(), &UiNodeInfo::in_viewport);
  };
  auto row = PendingConversation(preview, "Settings wireframe");
  Wait(preview, [&] { return row.Exists(); }, "the pending design session was not recovered");
  row.Tap();
  auto review = preview.Find(ButtonText("Review design"));
  auto approve = preview.Find(ButtonText("Approve design"));
  const auto original = preview.Find(ReviewCard("Review artifact v1"));
  Wait(preview, [&] { return review.Exists() && review.One().in_viewport; }, "restoring the run lost its original design review");
  review.Tap();
  Wait(preview, [&] { return approve.Exists() && approve.One().in_viewport; }, "the restored design could not be approved");
  approve.Tap();
  Wait(preview, [&] { return original.Exists() && original.One().in_viewport && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
      "confirmed design was not published");
  if (preview.Find(ButtonText("Open latest design")).Exists())
    throw std::runtime_error("The design card and the latest design shortcut were both shown");
  auto composer = preview.Find(UiSelector::Key("composer"));
  composer.Tap();
  composer.ReplaceText("Compact settings");
  preview.Find(ButtonText("Send")).Tap();
  const auto revised = preview.Find(ReviewCard("Review artifact v2"));
  Wait(preview, [&] { return revised.Exists() && revised.One().in_viewport && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
      "the design revision was not committed");
  if (review.Exists() || !preview.Find(UiSelector::Text("Compact settings")).Exists())
    throw std::runtime_error("The revised design was not published inline");
  OpenDesignDetails(preview, 2);
  const auto details = preview.Find(UiSelector::Key("design-review-content"));
  auto older = preview.Find(ButtonText("Older design"));
  try {
    Wait(preview, [&] { return older.Exists() && older.One().in_viewport; }, "The previous design was not available from version 2");
  } catch (...) {
    const auto filename = std::filesystem::temp_directory_path() / ("ganwork-design-details-" + kit::NewCommandId().value + ".snapshot");
    static_cast<void>(File(filename.u8string()).WriteString(preview.CaptureSnapshot().ToString()));
    std::cerr << "Design details fixture: " << filename.string() << '\n';
    throw;
  }
  const auto details_visible = [&] {
    if (!details.Exists()) return false;
    const auto back = details.Find(UiSelector::Key("back-to-conversation"));
    return back.Exists() && back.One().in_viewport;
  };
  older.Tap();
  Wait(preview, [&] { return details_visible() && visible("Version 1"); },
      "the original design could not be reopened");
  std::size_t documents = 0;
  for (const auto& entry : std::filesystem::directory_iterator(storage)) {
    if (!entry.is_regular_file()) continue;
    auto data = File(entry.path().u8string()).ReadString();
    if (!data.Succeeded() || data->find("\"id\":\"theme\"") == std::string::npos ||
        data->find("\"id\":\"save\"") == std::string::npos) throw std::runtime_error("Saved design lost stable node IDs");
    ++documents;
  }
  if (documents != 2) throw std::runtime_error("Design approvals did not publish exactly two versioned documents");
  TapControl(preview, UiSelector::Key("design-node/contrast"), "The contrast layer was unavailable", "design-layers-list");
  const std::string node = "Increase contrast\nThe preference can be changed without leaving this screen.";
  AskAboutSelection(preview, node);
  CheckReturnedConclusion(preview, node);
  OpenDesignDetails(preview, 2);
  Wait(preview, [&] { return details_visible() && visible("Version 2"); }, "Reopening the design review lost its latest version");
  TapControl(preview, UiSelector::Key("design-node/save"), "The save layer was unavailable", "design-layers-list");
  TapFormButton(preview, "Older design");
  Wait(preview, [&] { return visible("Version 1") && visible("The preference can be changed without leaving this screen."); },
      "Reopening the original design lost its selected node");
  TapFormButton(preview, "Back to conversation");
  TapControl(preview, UiSelector::Key("design-feedback"), "Mark up the latest design", "agent-chat-history");
  TapControl(preview, UiSelector::Key("design-feedback-target"), "Select a design component", "agent-chat-history");
  TapControl(preview, UiSelector::Text("Component \xc2\xb7 Theme"), "Select the theme field");
  const auto feedback = preview.Find(UiSelector::Key("design-feedback-text"));
  TapControl(preview, UiSelector::Key("design-feedback-text"), "Open design feedback", "agent-chat-history");
  FocusPreviewEditor(preview, feedback, "The design feedback field did not focus");
  feedback.ReplaceText("Label this field Workspace theme");
  TapControl(preview, UiSelector::Key("design-feedback-send"), "Submit the design feedback", "agent-chat-history");
  const auto corrected = preview.Find(ReviewCard("Review artifact v3"));
  Wait(preview, [&] { return corrected.Exists() && visible("Workspace theme"); }, "The annotated field was not revised inline");
  OpenDesignDetails(preview, 3);
  Wait(preview, [&] { return details_visible() && visible("Compact settings"); }, "The scoped feedback changed the design title");
  TapFormButton(preview, "Back to conversation");
  const auto click = [&](const char* label) {
    if (std::string_view(label) == "Goal") return TapComposerItem(preview, label);
    auto control = preview.Find(ButtonText(label));
    Wait(preview, [&] {
      return std::ranges::any_of(control.All(), [](const auto& item) { return item.in_viewport && item.enabled; });
    }, label);
    control.Tap({.device_kind = PointerDeviceKind::Mouse});
  };
  click("Goal");
  const auto goal_panel_view = preview.Find(UiSelector::Key("goal-panel"));
  Wait(preview, [&] { return goal_panel_view.Exists() && goal_panel_view.One().bounds.width >= 304.0F &&
      composer.Exists() && composer.One().in_viewport; }, "The desktop goal did not open beside the conversation");
  preview.SetWindowMetrics({.viewport = {800.0F, 880.0F}});
  const auto content_area = preview.Find(UiSelector::Key("preview-content"));
  Wait(preview, [&] { return goal_panel_view.Exists() &&
      std::abs(goal_panel_view.One().bounds.width - content_area.One().bounds.width) <= 1.0F; },
      "The undocked goal did not fill the available content area");
  preview.SetWindowMetrics({.viewport = {1080.0F, 880.0F}});
  preview.Pump();
  click("Set goal");
  auto objective = preview.Find(UiSelector::Key("goal-objective"));
  try {
    Wait(preview, [&] { return objective.Exists() && objective.One().focused; }, "The goal editor did not focus its objective");
  } catch (...) {
    static_cast<void>(File((storage.parent_path() / "goal-editor.snapshot").u8string())
        .WriteString(preview.CaptureSnapshot().ToString()));
    throw;
  }
  const auto advanced = goal_panel_view.Find(UiSelector::Key("goal-advanced"));
  const auto budget = goal_panel_view.Find(UiSelector::Key("goal-budget-tokens"));
  advanced.Tap();
  Wait(preview, [&] { return budget.Exists(); }, "Goal advanced settings did not reveal budget controls");
  advanced.Tap();
  Wait(preview, [&] { return !budget.Exists(); }, "Goal advanced settings did not collapse");
  objective.Tap();
  objective.ReplaceText("Review compact preferences");
  auto conditions = preview.Find(UiSelector::Key("goal-conditions"));
  conditions.Tap();
  conditions.ReplaceText("Check focus order in the settings screen.");
  click("Close goal");
  click("Goal");
  Wait(preview, [&] { return conditions.Exists() && conditions.One().value == "Check focus order in the settings screen."; },
      "Reopening the goal panel did not preserve its draft");
  click("Save goal");
  Wait(preview, [&] { return visible("Ready to enable   \xc2\xb7   Version 1") &&
      visible("Check focus order in the settings screen."); }, "the proposed goal lost its completion conditions");
  click("Edit goal");
  objective.Tap();
  objective.ReplaceText("Review accessible preferences\nReview the design first");
  conditions.Tap();
  conditions.ReplaceText("Confirm that keyboard focus remains visible.");
  click("Review goal change");
  click("Apply goal change");
  Wait(preview, [&] { return visible("Ready to enable   \xc2\xb7   Version 2") &&
      visible("Confirm that keyboard focus remains visible."); }, "goal edit did not persist the new conditions");
  click("Enable");
  click("Close goal");
  Wait(preview, [&] { return review.Exists() && review.One().in_viewport; },
      "the enabled goal did not start an independent design review");
  const auto goal_panel = preview.FindSemantics(UiSemanticSelector::Label("Close goal"));
  for (int attempt = 0; attempt < 2 && !goal_panel.Exists(); ++attempt) {
    click("Goal");
    preview.Pump(250ms);
  }
  try {
    click("Pause");
  } catch (...) {
    static_cast<void>(File((storage.parent_path() / "goal-actions.snapshot").u8string())
        .WriteString(preview.CaptureSnapshot().ToString()));
    throw;
  }
  Wait(preview, [&] { return visible("Paused   \xc2\xb7   Version 2"); }, "pausing the goal did not affect the panel");
  click("Resume");
  Wait(preview, [&] { return visible("Active   \xc2\xb7   Version 2"); }, "resuming the goal did not affect the panel");
  click("Cancel goal");
  Wait(preview, [&] { return visible("Cancelled"); }, "cancelled goal did not settle");
}

void PlanBriefing(const Application& application) {
  UiTest preview(application, {.viewport = {1080.0F, 880.0F}});
  auto general = preview.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text("approval"));
  Wait(preview, [&] { return general.Exists(); }, "General conversation did not reopen");
  general.Tap();
  auto composer = preview.Find(UiSelector::Key("composer"));
  Wait(preview, [&] { return composer.Exists() && ShowsText(preview, "Preview action completed."); },
      "General conversation and composer did not mount");
  composer.Tap();
  composer.ReplaceText("Outline this report: Accessibility checks passed in the settings screen.");
  preview.Find(ButtonText("Send")).Tap();
  Wait(preview, [&] {
    return ShowsText(preview, "Release findings") &&
        ShowsText(preview, "Accessibility checks passed in the settings screen.") &&
        !preview.Find(UiSelector::Key("agent-chat-stop")).Exists();
  },
      "the General assistant did not return the tools' one-slide outline", 25s);

  composer.Tap();
  composer.ReplaceText("Design briefing: Create a preferences wireframe and a presentation of the design.");
  preview.Find(ButtonText("Send")).Tap();
  auto start = preview.Find(ButtonText("Start design briefing"));
  Wait(preview, [&] { return start.Exists() && start.One().in_viewport; }, "the General assistant did not prepare a handoff");
  if (!preview.Find(UiSelector::Text("The approved design will be sent to Product rollout.")).Exists()) {
    throw std::runtime_error("The existing PPT conversation was not identified in the confirmation");
  }
  start.Tap();
  Wait(preview, [&] {
    return PendingConversation(preview, "Design for Product rollout").Exists();
  }, "the General assistant did not create an independent design review");
}

void DeliverBriefing(const Application& application, const File& output) {
  UiTest preview(application, {.viewport = {1080.0F, 920.0F}});
  auto design = PendingConversation(preview, "Design for Product rollout");
  Wait(preview, [&] { return design.Exists(); }, "the design review did not recover across app restart");
  design.Tap();
  auto open = preview.Find(ButtonText("Review design"));
  Wait(preview, [&] { return open.Exists() && open.One().in_viewport; }, "the recovered design is unavailable");
  open.Tap();
  auto accept = preview.Find(ButtonText("Approve design"));
  Wait(preview, [&] { return accept.Exists() && accept.One().in_viewport; }, "the design approval did not reopen");
  accept.Tap();

  auto ppt = PendingConversation(preview, "Product rollout");
  Wait(preview, [&] { return ppt.Exists(); }, "the recovered coordinator did not contact the existing PPT session");
  ppt.Tap();
  OpenPptForm(preview, UiSelector::Key("ppt-audience"));
  Wait(preview, [&] { return preview.Find(UiSelector::Key("ppt-audience")).Exists(); }, "the PPT work request did not start");
  TapFormButton(preview, "Draft outline");
  OpenPptForm(preview, UiSelector::Key("slide-title-0"));
  Wait(preview, [&] { return preview.Find(UiSelector::Key("slide-title-0")).Exists(); }, "the PPT assistant did not prepare the outline");
  TapFormButton(preview, "Confirm outline");
  OpenPptForm(preview, UiSelector::Key("ppt-file_name"));
  auto export_name = preview.Find(UiSelector::Key("ppt-file_name"));
  Wait(preview, [&] { return export_name.Exists(); }, "the downstream tool did not stage a PPTX");
  if (!export_name.One().in_viewport) {
    export_name = preview.Find(UiSelector::Key("ppt-form-scroll")).ScrollUntil(UiSelector::Key("ppt-file_name"), {.step = {0.0F, 94.0F}});
  }
  export_name.Tap();
  export_name.ReplaceText("DesignBriefing.pptx");
  TapFormButton(preview, "Review export");
  auto approve = preview.Find(ButtonText("Approve"));
  Wait(preview, [&] { return approve.Exists() && approve.One().in_viewport; }, "the downstream export approval is missing");
  if (output.Exists()) throw std::runtime_error("The cross-session workflow bypassed export approval");
  approve.Tap();
  Wait(preview, [&] { return output.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "the briefing did not export");
  auto file = archive::ArchiveReader::Open(output);
  if (!file.Succeeded()) throw std::runtime_error(file.Error().message);
  const auto slide = ReadPart(file.Value(), "ppt/slides/slide1.xml");
  if (slide.find("Approved wireframe") == std::string::npos || slide.find("Increase contrast") == std::string::npos) {
    throw std::runtime_error("The exported slide did not use the approved design node data");
  }
  preview.Find(UiSelector::Text("approval")).Tap();
  Wait(preview, [&] {
    return ShowsText(preview, "Approved design and exported briefing received") &&
        !preview.Find(UiSelector::Key("agent-chat-stop")).Exists();
  }, "the original General run did not receive the exported PPTX reply");
}

std::string SettingsPage(bool enabled) {
  return std::string(R"html(<!doctype html>
<html lang="en"><meta charset="utf-8"><title>Product settings</title>
<style>
body { margin: 0; background: #edf0ef; color: #1e2b2f; font: 18px system-ui, sans-serif; }
main { box-sizing: border-box; width: min(680px, 90%); margin: 60px auto; }
h1 { margin: 0 0 24px; font-size: 34px; font-weight: 600; }
form { background: white; padding: 30px; border: 1px solid #dbe2dd; border-radius: 12px; }
label { display: block; margin: 14px 0; }
button { padding: 10px 16px; color: white; background: #23584f; border: 0; border-radius: 6px; font: inherit; }
output { margin-left: 18px; color: #305b49; }
</style>
<main><h1>Settings</h1><form onsubmit="event.preventDefault(); localStorage.mode = this.mode.checked ? 'enabled' : 'disabled'; this.status.value = 'Saved';">
<strong>Product mode</strong><p>Manage the settings used by this workspace.</p>
<label><input name="mode" type="checkbox")html") + (enabled ? " checked> Enabled" : "> Disabled") +
      R"html(</label>
<button type="submit">Save changes</button><output name="status"></output></form></main>
</html>)html";
}

class PatchStream final : public kit::ModelTurnStream {
public:
  explicit PatchStream(bool release, bool staged = false, std::string trailing_config = {}, bool reasoning_summary = false)
      : release_(release), staged_(staged), trailing_config_(std::move(trailing_config)), reasoning_summary_(reasoning_summary) {}

  kit::Async<std::optional<kit::ModelEvent>> ReadAsync() override {
    using kit::JsonValue;
    using Result = kit::AgentResult<std::optional<kit::ModelEvent>>;
    if (std::exchange(reasoning_summary_, false))
      co_return Result::Success(kit::ModelReasoningSummary{"Check the two approved files before proposing the edit."});
    if (index_++ == 0) {
      JsonValue::Array files;
      JsonValue::Object config{{"path", JsonValue{std::string("config.txt")}},
          {"content", JsonValue{std::string(staged_ ? "mode=staged\n" : "mode=enabled\n") + trailing_config_}}};
      JsonValue::Object page{{"path", JsonValue{std::string("settings.html")}}, {"content", JsonValue{SettingsPage(true)}}};
      if (release_) {
        config.emplace("design_nodes", JsonValue{JsonValue::Array{JsonValue{std::string("mode")}}});
        page.emplace("design_nodes", JsonValue{JsonValue::Array{JsonValue{std::string("mode")}, JsonValue{std::string("save")}}});
      }
      files.push_back(JsonValue{std::move(config)});
      files.push_back(JsonValue{std::move(page)});
      co_return Result::Success(kit::ModelStructuredOutput{JsonValue{JsonValue::Object{{"files", JsonValue{std::move(files)}}}}});
    }
    if (index_ == 2) co_return Result::Success(kit::ModelFinished{kit::ModelFinishReason::Completed, {}});
    co_return Result::Success(std::nullopt);
  }

  kit::Async<kit::ModelStopOutcome> StopAsync() override {
    co_return kit::AgentResult<kit::ModelStopOutcome>::Success(kit::ModelStopOutcome::LocalStopped);
  }

private:
  bool release_;
  bool staged_;
  std::string trailing_config_;
  bool reasoning_summary_;
  std::size_t index_ = 0;
};

class PatchModel final : public kit::ModelProvider {
public:
  explicit PatchModel(bool fail_first = false, bool reasoning_summary = false)
      : fail_first_(fail_first), reasoning_summary_(reasoning_summary) {}

  kit::ModelCapabilities Capabilities() const override { return {.text_stream = true, .structured_output = true}; }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    const auto* input = std::get_if<kit::ModelContent>(&request.items.back());
    const auto* prompt = input ? std::get_if<std::string>(&input->body) : nullptr;
    if (!request.output_schema || !prompt || prompt->find("mode=disabled") == std::string::npos ||
        prompt->find("Disabled") == std::string::npos) {
      co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Expected both scoped workspace files"});
    }
    if (std::exchange(fail_first_, false))
      co_return Result::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "Fixture model failed before applying the patch"});
    const bool release = prompt->find("Implement the approved design for this release") != std::string::npos;
    if (release && std::ranges::none_of(request.items, [](const auto& item) {
          const auto* content = std::get_if<kit::ModelContent>(&item);
          const auto* body = content ? std::get_if<std::string>(&content->body) : nullptr;
          return content && content->role == kit::ModelContent::Role::Context && body &&
              body->find("design/board+json") != std::string::npos && body->find("Save changes") != std::string::npos &&
              body->find("\"id\":\"mode\"") != std::string::npos;
        })) {
      co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Expected the approved design contents"});
    }
    co_return Result::Success(std::make_unique<PatchStream>(release, prompt->find("Keep mode staged") != std::string::npos,
        std::string{}, reasoning_summary_));
  }

private:
  bool fail_first_;
  bool reasoning_summary_;
};

class EditorPatchModel final : public kit::ModelProvider {
public:
  explicit EditorPatchModel(bool restoring) : restoring_(restoring) {}

  kit::ModelCapabilities Capabilities() const override { return {.text_stream = true, .structured_output = true}; }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    if (restoring_) co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "The pending patch must restore without a model turn"});
    const bool editor = std::ranges::any_of(request.items, [](const auto& item) {
      const auto* content = std::get_if<kit::ModelContent>(&item);
      const auto* text = content ? std::get_if<std::string>(&content->body) : nullptr;
      return text && content->role == kit::ModelContent::Role::Context &&
          *text == "Unsaved workspace file config.txt\nmode=disabled\nowner=preview\n";
    });
    if (!request.output_schema || !editor)
      co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Expected the exact unsaved workspace draft"});
    co_return Result::Success(std::make_unique<PatchStream>(false, false, "owner=preview\n"));
  }

private:
  bool restoring_;
};

void CheckText(const File& file, std::string_view expected) {
  auto contents = file.ReadString();
  if (!contents.Succeeded() || contents.Value() != expected) {
    throw std::runtime_error("Unexpected contents in " + file.Path());
  }
}

void WriteFixture(const File& file, std::string_view contents) {
  if (!file.WriteString(contents)) throw std::runtime_error("Could not write " + file.Path());
}

std::string WorkspaceTestScript(std::string_view enabled_pattern, bool capture_screen) {
  std::string test = R"(
file(READ "config.txt" configuration)
file(READ "settings.html" settings)
if (NOT configuration STREQUAL "mode=enabled\n" OR NOT settings MATCHES ")" + std::string(enabled_pattern) + R"(")
    message(FATAL_ERROR "Workspace contents do not match the approved patch")
endif ()
file(WRITE "tested.txt" "verified")
)";
#if defined(AGENTKIT_PREVIEW_BROWSER)
  if (capture_screen) test += R"(
set(capture "$ENV{HUXERUI_AGENTKIT_VERIFICATION_PNG}")
if (NOT capture STREQUAL "")
  set(profile "${capture}.profile")
  if (EXISTS "${profile}")
    message(FATAL_ERROR "Browser test profile already exists")
  endif ()
  string(REPLACE " " "%20" page "${CMAKE_CURRENT_BINARY_DIR}/settings.html")
  if (WIN32)
    set(page "/${page}")
  endif ()
  execute_process(
    COMMAND ")" AGENTKIT_PREVIEW_BROWSER R"(" --headless --disable-gpu --disable-background-networking --disable-extensions
         --no-first-run --dump-dom "--user-data-dir=${profile}" --force-device-scale-factor=1
         --window-size=900,570 "--screenshot=${capture}" "file://${page}"
    RESULT_VARIABLE browser_exit OUTPUT_VARIABLE browser_output ERROR_VARIABLE browser_error TIMEOUT 25)
  file(REMOVE_RECURSE "${profile}")
  if (NOT browser_exit EQUAL 0 OR NOT EXISTS "${capture}" OR NOT browser_output MATCHES "<h1>Settings</h1>")
    message(FATAL_ERROR "Browser screenshot failed: ${browser_exit} ${browser_output} ${browser_error}")
  endif ()
endif ()
)";
#else
  static_cast<void>(capture_screen);
#endif
  return test;
}

constexpr std::string_view live_settings_before =
    "<!doctype html><html lang=\"en\"><title>Settings</title><h1>Settings</h1><p id=\"status\">Disabled</p></html>\n";
constexpr std::string_view live_settings_after =
    "<!doctype html><html lang=\"en\"><title>Settings</title><h1>Settings</h1><p id=\"status\">Enabled</p></html>\n";

void SeedLiveReleaseWorkspace(const File& workspace) {
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the isolated workspace");
  WriteFixture(workspace.Child("config.txt"), "mode=disabled\n");
  WriteFixture(workspace.Child("settings.html"), live_settings_before);
  WriteFixture(workspace.Child("verify.cmake"), WorkspaceTestScript(">Enabled</p>", true));
  WriteFixture(workspace.Child("CTestTestfile.cmake"),
      "add_test(verify \"" AGENTKIT_PREVIEW_CMAKE "\" \"-P\" \"verify.cmake\")\n");
}

template<class T>
T LiveTake(kit::AgentResult<T> value) {
  if (!value.Succeeded()) throw std::runtime_error(value.Error().message);
  return std::move(value).Value();
}

void LiveTake(kit::AgentResult<void> value) {
  if (!value.Succeeded()) throw std::runtime_error(value.Error().message);
}

Task<kit::InteractionSnapshot> LiveInteraction(const std::shared_ptr<kit::Conversation>& session, std::string title,
    std::optional<kit::GoalRef> goal = {}, std::chrono::seconds wait = 60s) {
  const auto end = std::chrono::steady_clock::now() + wait;
  while (std::chrono::steady_clock::now() < end) {
    if (auto snapshot = session->Snapshot()) {
      for (const auto& item : snapshot->interactions) {
        if (item.state != kit::InteractionState::Pending) continue;
        if (goal) {
          const auto run = item.run ? std::ranges::find(snapshot->runs, *item.run, &kit::RunSnapshot::id) : snapshot->runs.end();
          if (run == snapshot->runs.end() || run->goal != goal) continue;
        }
        if (const auto* form = std::get_if<kit::FormRequest>(&item.body); form && form->title == title) co_return item;
        if (const auto* approval = std::get_if<kit::ToolApproval>(&item.body); approval && approval->preview.title == title)
          co_return item;
        if (const auto* approval = std::get_if<kit::OperationApproval>(&item.body); approval && approval->preview.title == title)
          co_return item;
      }
      if (!snapshot->summary.active_run && !snapshot->runs.empty()) {
        const auto& run = snapshot->runs.back();
        if ((!goal || run.goal == goal) && title != "Complete goal") {
          throw std::runtime_error(run.failure ? run.failure->message : "Run settled before " + title);
        }
      }
    }
    co_await Delay(25ms);
  }
  throw std::runtime_error("Timed out waiting for " + title);
}

Task<void> LiveApprove(const std::shared_ptr<kit::Conversation>& session, const kit::InteractionSnapshot& item) {
  LiveTake(co_await session->SubmitAsync(kit::NewCommandId(), {item.id, item.version, kit::ApprovalDecision::Approve}));
}

Task<kit::Subscription> LiveObserve(const std::shared_ptr<kit::Conversation>& session) {
  co_return LiveTake(co_await session->ObserveAsync([](auto) {}));
}

const kit::JsonValue::Object& LiveForm(const kit::InteractionSnapshot& item) {
  return std::get<kit::JsonValue::Object>(std::get<kit::FormRequest>(item.body).presentation.value);
}

Task<void> LiveRunCompleted(const std::shared_ptr<kit::Conversation>& session, std::chrono::seconds timeout = 30s) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < end) {
    if (auto snapshot = session->Snapshot(); snapshot && !snapshot->summary.active_run && !snapshot->runs.empty()) {
      const auto& run = snapshot->runs.back();
      if (run.state != kit::RunState::Succeeded) {
        throw std::runtime_error(run.failure ? run.failure->message : "The live Preview run did not succeed");
      }
      co_return;
    }
    co_await Delay(25ms);
  }
  throw std::runtime_error("Timed out waiting for the live Preview run");
}

Task<void> RunConfiguredChartReview(const std::shared_ptr<kit::AgentRuntime>& runtime, const kit::ProjectId& project,
                                    const File& data, std::string_view phase) {
  using namespace agentkit_preview;
  const bool ask = phase == "review-ask";
  const bool manual = ask || phase == "review-manual";
  const bool denied = phase == "review-deny";
  if (!manual && !denied && phase != "review-approve") throw std::runtime_error("Unknown chart review acceptance phase");
  const auto settings = LiveTake(co_await ReadPreviewSettings(data.Child("settings.json")));
  if (settings.file_access.mode != (ask ? PermissionMode::Ask : PermissionMode::AutoReview))
    throw std::runtime_error("Set the global execution mode to match the chart review acceptance phase");
  const auto output = data.Child("exports").Child("Review acceptance.csv");
  if (output.Exists()) throw std::runtime_error("Choose a fresh chart review acceptance directory");

  kit::CreateSessionRequest request{
      .options = {.agent = GeneralAgent, .project = project, .title = "Chart review acceptance"},
      .initial = kit::SendInput{.text = "Pie chart:\n"
          R"({"title":"Internal distribution","categories":[{"label":"Private Division A","value":6},{"label":"Private Division B","value":2}]})"},
      .user_start = {.execution_profile = ask ? AskProfile : ReviewProfile}};
  auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(request)));
  auto session = LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
  auto observed = co_await LiveObserve(session);
  auto form = co_await LiveInteraction(session, "Chart export");
  using Value = kit::JsonValue;
  Value answer{Value::Object{{"file_name", Value{std::string("Review acceptance.csv")}},
      {"indices", Value{Value::Array{Value{std::int64_t{0}}}}}}};
  LiveTake(co_await session->SubmitAsync(kit::NewCommandId(), {form.id, form.version, std::move(answer)}));

  const auto export_call = [](const kit::SessionSnapshot& snapshot) {
    return std::ranges::find_if(snapshot.tools, [](const auto& item) { return item.tool.id == ExportReportChart; });
  };
  if (manual) {
    auto item = co_await LiveInteraction(session, "Export report chart", {}, 25s);
    auto snapshot = session->Snapshot();
    const auto call = export_call(*snapshot);
    const auto& approval = std::get<kit::ToolApproval>(item.body);
    if (output.Exists() || call == snapshot->tools.end() || call->id != approval.call || call->plan != approval.plan ||
        (ask ? call->review.has_value() : (!call->review || call->review->outcome != kit::ToolReviewOutcome::Escalated ||
            call->review->plan != approval.plan))) {
      throw std::runtime_error("Manual confirmation lost the original chart plan or wrote before approval");
    }
    co_await LiveApprove(session, item);
  }

  const auto end = std::chrono::steady_clock::now() + 30s;
  while (std::chrono::steady_clock::now() < end) {
    auto snapshot = session->Snapshot();
    if (snapshot && !snapshot->summary.active_run && !snapshot->runs.empty()) {
      const auto call = export_call(*snapshot);
      if (call == snapshot->tools.end() || (ask ? call->review.has_value() : (!call->review || call->review->plan != call->plan ||
          call->review->reviewer != "ganwork.tool-review.model/v1"))) {
        throw std::runtime_error("Chart export did not record the configured approval path");
      }
      const auto has_approval = std::ranges::any_of(snapshot->interactions, [](const auto& item) {
        return std::holds_alternative<kit::ToolApproval>(item.body);
      });
      if (has_approval != manual) throw std::runtime_error("Chart export showed an unexpected manual approval state");
      if (denied) {
        if (output.Exists() || call->state != kit::ToolCallState::Denied || call->review->outcome != kit::ToolReviewOutcome::Denied)
          throw std::runtime_error("Rejected model review did not prevent the write");
      } else {
        if (snapshot->runs.back().state != kit::RunState::Succeeded || call->state != kit::ToolCallState::Succeeded ||
            (!manual && call->review->outcome != kit::ToolReviewOutcome::Approved))
          throw std::runtime_error("Chart export did not finish through the selected approval path");
        CheckText(output, "Category,Value\r\n\"Private Division A\",6\r\n");
      }
      if (call->review) std::cout << "Review plan " << call->review->plan.value << ": " << call->review->reason << '\n';
      co_return;
    }
    co_await Delay(25ms);
  }
  throw std::runtime_error("Timed out waiting for chart review acceptance");
}

Task<std::shared_ptr<kit::Conversation>> LiveConversation(const std::shared_ptr<kit::AgentRuntime>& runtime,
    const kit::ProjectId& project, const kit::WorkspaceId& workspace, kit::AgentId agent, std::string title,
    std::optional<std::string> initial = {}, bool wait_for_creation = false, std::optional<kit::ModelProviderRef> model = {}) {
  if (initial) {
    kit::CreateSessionRequest request{
        .options = {.agent = agent, .project = project, .workspace = workspace, .title = std::move(title)},
        .initial = kit::SendInput{.text = std::move(*initial)}, .user_start = {.model = std::move(model)}};
    auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(request)));
    co_return LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
  }
  const auto end = std::chrono::steady_clock::now() + 60s;
  do {
    auto page = LiveTake(co_await runtime->Sessions().ListAsync({.project = project, .agent = agent}, {}));
    auto row = std::ranges::find(page.sessions, title, &kit::SessionSummary::title);
    if (row != page.sessions.end()) co_return LiveTake(co_await runtime->Sessions().OpenAsync(row->id));
    if (!wait_for_creation) break;
    co_await Delay(25ms);
  } while (std::chrono::steady_clock::now() < end);
  throw std::runtime_error("Could not find the native Preview conversation " + title);
}

void VerifyDirectPresentation(const File& root) {
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create presentation fixture");
  const auto database = root.Child("sessions.sqlite3");
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  const Application application{App, {.application_hooks = {MakeRunSettingsTestInstaller(
      database, workspace, {}, [&](auto started, auto, auto) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      })}}};
  constexpr auto direct = "Direct product slides";
  constexpr auto review = "Draft deck for review";
  {
    UiTest ui(application, {.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    auto draft = ui.Find(UiSelector::Key("new-conversation-composer"));
    const auto model = ui.Find(UiSelector::Key("run-model"));
    const auto permission = ui.Find(UiSelector::Key("run-permissions"));
    const auto send = ui.Find(UiSelector::Key("chat-send/Send"));
    const auto review_action = ui.Find(UiSelector::Key("ppt-outline-choice"));
    const auto same_row = [&] {
      if (!model.Exists() || !permission.Exists() || !send.Exists()) return false;
      const auto model_button = model.One();
      const auto access = permission.One();
      const auto send_button = send.One();
      const auto left = model_button.bounds;
      const auto middle = access.bounds;
      const auto right = send_button.bounds;
      const auto center_y = [](Rect box) { return box.y + box.height / 2.0F; };
      return model_button.in_viewport && access.in_viewport && send_button.in_viewport &&
          left.x + left.width <= middle.x && middle.x + middle.width <= right.x &&
          std::abs(center_y(left) - center_y(right)) < 1.0F && std::abs(center_y(middle) - center_y(right)) < 1.0F;
    };
    for (const auto viewport : {Size{1080.0F, 880.0F}, Size{520.0F, 650.0F}}) {
      ui.SetWindowMetrics({.viewport = viewport});
      const bool compact = viewport.width == 520.0F;
      Wait(ui, [&] { return draft.Exists() && ui.Find(UiSelector::Key("open-navigation")).Exists() == compact; },
          "The new conversation did not settle after resizing");
      ui.Pump(250ms);
      const auto choose = [&](const char* assistant) {
        try {
          ChooseDraftAssistant(ui, assistant);
        } catch (const std::exception& error) {
          throw std::runtime_error(std::string(error.what()) + ": " + assistant + " at width " + std::to_string(viewport.width));
        }
      };
      choose("General");
      Wait(ui, same_row, "The general composer did not align its toolbar");
      const auto editor_bounds = draft.One().bounds;
      const auto send_bounds = send.One().bounds;
      choose("PPT");
      Wait(ui, same_row, "The PPT composer did not align its toolbar");
      if (review_action.Exists() || std::abs(draft.One().bounds.y - editor_bounds.y) >= 1.0F ||
          std::abs(send.One().bounds.x - send_bounds.x) >= 1.0F || std::abs(send.One().bounds.y - send_bounds.y) >= 1.0F)
        throw std::runtime_error("Switching to PPT moved the editor or send control, or added an outline toggle");
    }
    ui.SetWindowMetrics({.viewport = {1080.0F, 880.0F}});
    FocusPreviewEditor(ui, draft, "The PPT composer did not acquire focus");
    draft.ReplaceText(direct);
    TapFormButton(ui, "Send");
    const auto card = ui.Find(ReviewCard("Review artifact v1"));
    Wait(ui, [&] { return card.Exists() && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
        "The default PPT run did not complete with a staged artifact");
    if (ui.Find(UiSelector::Key("open-ppt-form")).Exists() || root.Child("exports").Child("Presentation.pptx").Exists())
      throw std::runtime_error("Direct generation required review or wrote an export");
    const auto counter = ui.Find(UiSelector::Key("presentation-inline-counter"));
    Wait(ui, [&] { return counter.Exists() && ui.Find(UiSelector::Key("presentation-inline-slide")).Exists(); },
        "The slide did not render inline");
    const auto next = ui.Find(UiSelector::Key("presentation-inline-next"));
    if (next.One().enabled) {
      TapControl(ui, UiSelector::Key("presentation-inline-next"), "Next inline slide", "agent-chat-history");
      Wait(ui, [&] { return counter.Find(UiSelector::Text("2 / 2")).Exists() || ShowsText(ui, "2 / 2"); },
          "The inline presentation did not change pages");
    }
    Wait(ui, [&] { return ui.Find(UiSelector::Key("presentation-theme-badge")).Exists() && ShowsText(ui, "Cobalt"); },
        "The inline presentation did not show its theme badge");
    // Test instant theme switch (RestylePresentation -> v2)
    TapControl(ui, UiSelector::Key("presentation-inline-theme"), "Inline theme picker", "agent-chat-history", 96.0F);
    const auto midnight_opt = ui.Find(UiSelector::Text("Midnight"));
    Wait(ui, [&] { return midnight_opt.Exists() && midnight_opt.One().in_viewport; }, "Midnight theme option did not open");
    midnight_opt.Tap();
    const auto card_v2 = ui.Find(ReviewCard("Review artifact v2"));
    Wait(ui, [&] { return card_v2.Exists() && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists() && ShowsText(ui, "Midnight"); },
        "Switching theme did not restyle presentation to v2");
    // Test inline single-slide revision (RevisePresentationSlide -> v3)
    TapControl(ui, UiSelector::Key("presentation-inline-revise"), "Open inline slide revision drawer", "agent-chat-history", 96.0F);
    TapControl(ui, UiSelector::Key("presentation-inline-revise-input"), "Focus inline revision input", "agent-chat-history", 96.0F);
    const auto revise_input = ui.Find(UiSelector::Key("presentation-inline-revise-input"));
    revise_input.ReplaceText("Key Q4 metrics");
    TapControl(ui, UiSelector::Key("presentation-inline-revise-submit"), "Submit inline slide revision", "agent-chat-history", 96.0F);
    const auto card_v3 = ui.Find(ReviewCard("Review artifact v3"));
    Wait(ui, [&] { return card_v3.Exists() && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
        "Revising slide did not publish presentation v3");
    TapControl(ui, ReviewCard("Review artifact v3"), "The staged PPTX could not be opened", "agent-chat-history", 96.0F);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("presentation-slide")).Exists() &&
        ui.Find(UiSelector::Key("presentation-review-strip")).Exists(); },
        "The staged PPTX could not be previewed with its slide strip");
    TapFormButton(ui, "Back to conversation");

    TapControl(ui, UiSelector::Key("new-conversation"), "Could not return to the new conversation composer");
    ChooseDraftAssistant(ui, "PPT");
    FocusPreviewEditor(ui, draft, "The review request composer did not acquire focus");
    draft.ReplaceText(std::string(review) + "\nReview the outline first");
    TapFormButton(ui, "Send");
    OpenPptForm(ui, UiSelector::Key("slide-title-0"));
    TapFormButton(ui, "Back to conversation");
    Wait(ui, [&] {
      return ui.Find(UiSelector::Key("composer")).Exists() && ui.Find(UiSelector::Key("open-ppt-form")).Exists() &&
          !ui.Find(UiSelector::Key("slide-title-0")).Exists();
    }, "Returning from the review did not restore the chat");
    kit::SessionId session;
    tasks->Launch([&]() -> Task<void> {
      const auto pending = LiveTake(co_await runtime->Interactions().ListPendingAsync({}, {}));
      const auto found = std::ranges::find_if(pending.items, [&](const auto& entry) { return entry.session.title == review; });
      if (found != pending.items.end()) session = found->session.id;
    });
    Wait(ui, [&] { return !session.value.empty(); }, "The outline review was not a persisted pending interaction");
    const auto menu = ui.Find(UiSelector::Key("session-actions/" + session.value));
    Wait(ui, [&] { return menu.Exists() && menu.One().in_viewport; }, "The pending conversation did not offer actions");
    ClickPreviewMouse(ui, menu.One().visible_bounds);
    const auto remove = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::MenuItem),
        UiSemanticSelector::Label("Stop and delete conversation")));
    Wait(ui, [&] { return remove.Count() == 1 && remove.One().enabled; }, "A pending outline review could not be stopped and deleted");
    remove.PerformSemanticAction({SemanticActionKind::Activate, {}});
    TapFormButton(ui, "Stop and delete");
    Wait(ui, [&] { return !ConversationRow(ui, review).Exists() && ConversationRow(ui, direct).Exists(); },
        "The stopped presentation stayed in the conversation list");
    bool cleared = false;
    tasks->Launch([&]() -> Task<void> {
      const auto pending = LiveTake(co_await runtime->Interactions().ListPendingAsync({}, {}));
      const auto removed = co_await runtime->Sessions().OpenAsync(session);
      cleared = pending.items.empty() && !removed.Succeeded();
    });
    Wait(ui, [&] { return cleared; }, "Stopping and deleting left an accessible conversation or review");
  }
  runtime.reset();
  tasks.reset();
  UiTest ui(application, {.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  Wait(ui, [&] { return ConversationRow(ui, direct).Exists(); }, "The direct presentation was missing after restart");
  if (ConversationRow(ui, review).Exists()) throw std::runtime_error("The deleted presentation returned after restart");
}

Task<void> RunConfiguredReleaseSkill(const std::shared_ptr<kit::AgentRuntime>& runtime, const kit::ProjectId& project,
                                     const kit::WorkspaceId& workspace, const File& data, std::string_view phase) {
  using namespace agentkit_preview;
  using Value = kit::JsonValue;
  constexpr auto title = "Live release Skill";
  const auto output = data.Child("exports").Child("LiveReleaseSkill.pptx");
  if (output.Exists()) throw std::runtime_error("Use a fresh release Skill acceptance directory");
  if (phase != "skill-prepare" && phase != "skill-finish")
    throw std::runtime_error("Use skill-prepare or skill-finish");
  std::optional<std::string> prompt;
  if (phase == "skill-prepare") {
    prompt = "Create a release presentation as a PPTX using the release-presentation Skill and this verification report. "
        "Seven workspace settings tests ran and all seven passed. No layout regressions were found. "
        "The release decision may proceed after the final accessibility review.";
  }
  const auto chat = co_await LiveConversation(runtime, project, workspace, GeneralAgent, title, std::move(prompt));
  auto watching = co_await LiveObserve(chat);
  const auto brief = co_await LiveInteraction(chat, "Presentation brief");
  std::cout << "Presentation brief " << brief.id.value << '\n';
  if (phase == "skill-finish") {
    Value answers{Value::Object{{"audience", Value{std::string("Release team")}}, {"style", Value{std::string("Concise")}},
        {"length", Value{std::string("Exactly 2 slides")}},
        {"reference_notes", Value{std::string("Use the section titles from the template verbatim and in their original order.")}}}};
    LiveTake(co_await chat->SubmitAsync(kit::NewCommandId(), {brief.id, brief.version, std::move(answers)}));
    auto form = co_await LiveInteraction(chat, "Review and edit outline");
    auto outline = LiveTake(ReadPresentationOutline(LiveForm(form).at("outline")));
    if (outline.slides.size() != 2 || outline.slides[0].title != "Verification evidence" || outline.slides[1].title != "Release decision")
      throw std::runtime_error("The live model did not use the actual release template");
    outline.slides[0].title = "Verified release evidence";
    LiveTake(co_await chat->SubmitAsync(kit::NewCommandId(), {form.id, form.version, WritePresentationOutline(outline)}));
    auto preview = co_await LiveInteraction(chat, "Preview slides and choose a file name");
    if (LiveForm(preview).at("outline") != WritePresentationOutline(outline))
      throw std::runtime_error("The staged presentation did not reflect the edited outline");
    Value destination{Value::Object{{"file_name", Value{std::string("LiveReleaseSkill.pptx")}}}};
    LiveTake(co_await chat->SubmitAsync(kit::NewCommandId(), {preview.id, preview.version, std::move(destination)}));
    auto approval = co_await LiveInteraction(chat, "Export PowerPoint");
    if (output.Exists()) throw std::runtime_error("The live Skill wrote the final deck before export approval");
    co_await LiveApprove(chat, approval);
    co_await LiveRunCompleted(chat);
    const auto view = chat->Snapshot();
    if (view->runs.back().active_skills.size() != 1 ||
        view->runs.back().active_skills.front().trigger != kit::SkillActivationTrigger::Model)
      throw std::runtime_error("The live Skill did not retain the model activation");
    auto deck = archive::ArchiveReader::Open(output);
    if (!deck.Succeeded() || ReadPart(deck.Value(), "ppt/slides/slide1.xml").find("Verified release evidence") == std::string::npos ||
        ReadPart(deck.Value(), "ppt/slides/slide2.xml").find("Release decision") == std::string::npos)
      throw std::runtime_error("The live PPTX did not match the approved release outline");
  }
  LiveTake(co_await runtime->CloseAsync());
}

Task<kit::InteractionSnapshot> LiveWorkspacePatch(const std::shared_ptr<kit::Conversation>& code) {
  using kit::JsonValue;
  auto scope = co_await LiveInteraction(code, "Choose files to share and edit");
  JsonValue input{JsonValue::Array{JsonValue{std::string("config.txt")}, JsonValue{std::string("settings.html")}}};
  LiveTake(co_await code->SubmitAsync(kit::NewCommandId(), {scope.id, scope.version, std::move(input)}));
  auto patch = co_await LiveInteraction(code, "Review workspace changes");
  const auto& approval = std::get<kit::ToolApproval>(patch.body);
  if (approval.preview.targets.size() != 2 || approval.preview.summary.find("+mode=enabled") == std::string::npos ||
      approval.preview.summary.find(">Enabled</p>") == std::string::npos)
    throw std::runtime_error("The live model did not propose the requested two-file patch");
  co_return patch;
}

Task<void> RunConfiguredPresentation(const std::shared_ptr<kit::AgentRuntime>& runtime, const kit::ProjectId& project,
                                     const kit::WorkspaceId& workspace, const File& data) {
  using namespace agentkit_preview;
  using kit::JsonValue;
  const auto chat = co_await LiveConversation(runtime, project, workspace, PptAgent, "Live open source presentation",
      "\xe5\x81\x9a\xe4\xb8\x80\xe4\xb8\xaa\xe5\xae\xa3\xe4\xbc\xa0\xe5\xbc\x80\xe6\xba\x90\xe7\xb2\xbe\xe7\xa5\x9e\xe7\x9a\x84ppt\nReview the outline first");
  auto watching = co_await LiveObserve(chat);
  const auto edit = co_await LiveInteraction(chat, "Review and edit outline", {}, 140s);
  const auto outline = LiveTake(ReadPresentationOutline(LiveForm(edit).at("outline")));
  std::map<SlideLayout, std::size_t> layouts;
  for (const auto& slide : outline.slides) ++layouts[slide.layout.value_or(SlideLayout::List)];
  if (layouts[SlideLayout::Image] < 2 || !layouts[SlideLayout::Chart] || !layouts[SlideLayout::Flow] ||
      !layouts[SlideLayout::Relationship] || !layouts[SlideLayout::Editorial])
    throw std::runtime_error("The live model did not choose illustrations, a sourced chart, editable diagrams and an editorial slide");
  std::cout << "Live outline: " << outline.slides.size() << " slides, " << layouts[SlideLayout::Image]
            << " illustrations, " << layouts[SlideLayout::Chart] << " native charts, "
            << layouts[SlideLayout::Flow] + layouts[SlideLayout::Relationship] << " diagrams" << std::endl;
  LiveTake(co_await chat->SubmitAsync(kit::NewCommandId(), {edit.id, edit.version, WritePresentationOutline(outline)}));
  co_await LiveRunCompleted(chat, 10min);
  const auto staged = chat->Snapshot()->artifacts.back();
  const auto preview = LiveTake(co_await chat->PreviewArtifactAsync(staged));
  const auto rendered = LiveTake(ReadPresentationOutline(*preview.structured));
  if (rendered.title != outline.title || rendered.slides.size() != outline.slides.size())
    throw std::runtime_error("Staged preview changed the approved slide list");
  for (std::size_t i = 0; i < outline.slides.size(); ++i) {
    const auto& approved = outline.slides[i];
    const auto& staged = rendered.slides[i];
    if (approved.title != staged.title || approved.bullets != staged.bullets || approved.layout != staged.layout)
      throw std::runtime_error("Staged preview changed the approved content or layout");
    if (staged.layout == SlideLayout::Image && (!staged.media || !staged.media->starts_with("embedded")))
      throw std::runtime_error("The staged preview did not bind the generated illustration");
    if (staged.layout == SlideLayout::Chart && !ChartFor(rendered, staged))
      throw std::runtime_error("The chart lost its source data in preview");
  }
  const std::string filename = "OpenSource.pptx";
  const kit::ArtifactAction action{staged, std::string(ExportStagedPresentation), JsonValue{filename}};
  LiveTake(co_await chat->DispatchArtifactActionAsync(kit::NewCommandId(), action));
  const auto approval = co_await LiveInteraction(chat, "Export PowerPoint");
  const auto output = data.Child("exports").Child(filename);
  if (output.Exists()) throw std::runtime_error("The PowerPoint was exported before approval");
  co_await LiveApprove(chat, approval);
  co_await LiveRunCompleted(chat);
  if (!output.Exists()) throw std::runtime_error("The approved live presentation did not export");
  const auto snapshot = chat->Snapshot();
  if (snapshot->runs.back().model == DemoModel) throw std::runtime_error("The live presentation used the demo model");
  if (snapshot->artifacts.empty() ||
      LiveTake(co_await ReadPresentationBytes(runtime, snapshot->artifacts.back())) != output.ReadBytes().Value())
    throw std::runtime_error("The exported PowerPoint differs from the approved staged package");
  std::cout << "Approved staged PowerPoint and exported bytes match" << '\n';
  LiveTake(co_await runtime->CloseAsync());
}

#ifdef _WIN32
Task<void> RunConfiguredExpertTeam(const std::shared_ptr<kit::AgentRuntime>& runtime, const kit::ProjectId& project,
    const kit::WorkspaceId& workspace, const File& data, std::string_view phase) {
  using namespace agentkit_preview;
  constexpr auto title = "Parallel expert acceptance";
  const bool resume = phase == "expert-resume";
  std::optional<std::string> prompt;
  if (!resume) {
    const auto origin = data.Child("expert-origin.txt").ReadString();
    if (!origin.Succeeded()) throw std::runtime_error("Create expert-origin.txt with the local fixture URL");
    prompt = "Use the same-conversation parallel expert team for a read-only evidence review. Ask the research expert to read "
        "README.md and fetch " + origin.Value() + "/research using web_fetch. Independently ask the verification expert to "
        "read VERIFY.txt and fetch " + origin.Value() + "/verify using web_fetch. Each expert must report the exact file "
        "and page tokens from those sources. The web calls need approval. After both experts finish, compare their evidence "
        "and summarize all four exact tokens. Do not edit files or fetch any other address.";
  }
  const auto session = co_await LiveConversation(runtime, project, workspace, GeneralAgent, title, std::move(prompt));
  auto watching = co_await LiveObserve(session);
  std::shared_ptr<const kit::SessionSnapshot> snapshot;
  std::vector<kit::InteractionSnapshot> pending;
  nlohmann::json identity;
  const auto deadline = std::chrono::steady_clock::now() + 150s;
  do {
    snapshot = session->Snapshot();
    if (snapshot && !snapshot->runs.empty() && !snapshot->summary.active_run) {
      const auto& root = snapshot->runs.front();
      throw std::runtime_error(root.failure ? root.failure->message : "The parent settled before both expert approvals");
    }
    if (snapshot && snapshot->runs.size() == 3) {
      const auto& parent = snapshot->runs.front();
      pending.clear();
      for (const auto& child : std::span(snapshot->runs).subspan(1)) {
        const auto approval = std::ranges::find_if(snapshot->interactions, [&](const auto& item) {
          const auto* tool = std::get_if<kit::ToolApproval>(&item.body);
          if (child.parent != parent.id || !child.timing || item.run != child.id ||
              item.state != kit::InteractionState::Pending || !tool) return false;
          const auto call = std::ranges::find(snapshot->tools, tool->call, &kit::ToolCallSnapshot::id);
          return call != snapshot->tools.end() && call->tool.id == WebFetch;
        });
        if (approval != snapshot->interactions.end()) pending.push_back(*approval);
      }
      if (pending.size() == 2 && std::ranges::any_of(parent.waits, [](const auto& wait) { return wait.kind == kit::WaitKind::Delegation; })) {
        identity = {{"session", snapshot->summary.id.value}, {"parent", parent.id.value}, {"children", nlohmann::json::array()}};
        for (const auto& item : pending) identity["children"].push_back({{"run", item.run->value}, {"approval", item.id.value},
            {"version", item.version}, {"call", std::get<kit::ToolApproval>(item.body).call.value}});
        break;
      }
    }
    co_await Delay(25ms);
  } while (std::chrono::steady_clock::now() < deadline);
  if (identity.is_null()) throw std::runtime_error("The two expert calls did not reach overlapping approvals");
  const auto record = data.Child("expert-checkpoint.json");
  if (!resume) {
    WriteFixture(record, identity.dump());
    std::cout << "Two expert Runs reached approval concurrently under parent " << identity.at("parent") << '\n';
    if (phase == "expert-prepare") {
      LiveTake(co_await runtime->CloseAsync());
      co_return;
    }

    LiveTake(co_await session->CancelAsync(kit::NewCommandId(), snapshot->runs.front().id));
    for (const auto end = std::chrono::steady_clock::now() + 30s; std::chrono::steady_clock::now() < end; ) {
      snapshot = session->Snapshot();
      if (snapshot && !snapshot->summary.active_run && snapshot->runs.size() == 3 &&
          std::ranges::all_of(snapshot->runs, [](const auto& run) { return run.state == kit::RunState::Cancelled; })) {
        if (std::ranges::any_of(snapshot->tools, [](const auto& tool) {
              return tool.tool.id == WebFetch && tool.state == kit::ToolCallState::Succeeded;
            })) throw std::runtime_error("A cancelled expert executed its pending web call");
        std::cout << "Parent and both expert Runs cancelled; neither pending web call ran\n";
        LiveTake(co_await runtime->CloseAsync());
        co_return;
      }
      co_await Delay(25ms);
    }
    throw std::runtime_error("Parent cancellation did not settle both experts");
  }

  const auto saved = record.ReadString();
  if (!saved.Succeeded() || nlohmann::json::parse(saved.Value()) != identity)
    throw std::runtime_error("Restart changed the session, parent, child Run or approval identities");
  for (const auto& item : pending) co_await LiveApprove(session, item);
  co_await LiveRunCompleted(session, 180s);
  snapshot = session->Snapshot();
  if (snapshot->runs.size() != 3 || !std::ranges::all_of(snapshot->runs, [](const auto& run) { return run.state == kit::RunState::Succeeded; }))
    throw std::runtime_error("Restart did not finish the original parent and both experts");
  for (const auto& id : identity.at("children")) {
    const auto& result = id.at("call").get_ref<const std::string&>();
    if (std::ranges::count_if(snapshot->tools, [&](const auto& call) { return call.id.value == result &&
          call.state == kit::ToolCallState::Succeeded; }) != 1)
      throw std::runtime_error("The original approved call did not succeed exactly once");
  }
  std::string conclusion;
  for (const auto& message : snapshot->messages) {
    if (message.run != snapshot->runs.front().id || message.author != kit::MessageAuthor::Agent) continue;
    for (const auto& block : message.blocks) if (const auto* text = std::get_if<kit::TextBlock>(&block.body)) conclusion += text->text;
  }
  for (const auto* token : {"RESEARCH-FILE-271", "VERIFY-FILE-392", "RESEARCH-PAGE-561", "VERIFY-PAGE-874"}) {
    if (conclusion.find(token) == std::string::npos) throw std::runtime_error("Final conclusion omitted " + std::string(token));
  }
  WriteFixture(data.Child("expert-conclusion.md"), conclusion);
  std::cout << "Restart preserved both expert Run and approval IDs; each web call ran once and the parent reported all four tokens\n";
  LiveTake(co_await runtime->CloseAsync());
}

void VerifyExpertTimeline(const File& data, const File& workspace) {
  const Application application{App, {.application_hooks = {MakeConfiguredPreviewTestInstaller(data.Child("sessions.sqlite3"),
      workspace, File(AGENTKIT_PREVIEW_CTEST), {})}}};
  UiTest ui(application, {.viewport = {1080.0F, 880.0F}});
  const auto row = ConversationRow(ui, "Parallel expert acceptance");
  Wait(ui, [&] { return row.Exists() && row.One().in_viewport; }, "The completed expert conversation did not reopen");
  row.Tap();
  const auto history = ui.Find(UiSelector::Key("agent-chat-history"));
  Wait(ui, [&] { return history.Exists(); }, "The expert timeline did not mount");
  const auto toggle = UiSelector::Key("chat-expert-toggle");
  history.ScrollUntil(toggle, {.step = {0.0F, -125.0F}}).Tap();
  const auto group = ui.Find(UiSelector::Key("chat-experts"));
  Wait(ui, [&] { return group.Find(UiSelector::Text("Research expert · Completed")).Exists() &&
      group.Find(UiSelector::Text("Verification expert · Completed")).Exists() &&
      group.Find(UiSelector::Key("chat-expert-conclusion")).Count() == 2; },
      "The timeline did not show both expert statuses and conclusions");
  std::cout << "The restored conversation displayed both completed experts and their conclusions in the timeline\n";
}

void VerifyProjectInstructionsTimeline(const File& data) {
  const Application application{App, {.application_hooks = {MakePreviewInstaller(data.Child("sessions.sqlite3"), false)}}};
  UiTest ui(application, {.viewport = {1080.0F, 880.0F}, .resources = {.locale = Locale::FromLanguageTag("en-US")}});
  for (const auto* name : {"alpha", "beta"}) {
    const auto row = ConversationRow(ui, "Project rules " + std::string(name));
    Wait(ui, [&] { return row.Exists() && row.One().in_viewport; }, "The project instructions conversation did not reopen");
    row.Tap();
    const auto history = ui.Find(UiSelector::Key("agent-chat-history"));
    const auto label = UiSelector::Text("Context used: AGENTS.md \xc2\xb7 components/" + std::string(name) + "/AGENTS.md");
    Wait(ui, [&] { return history.Exists() && history.Find(label).Exists(); },
        "The restored conversation did not display its project instruction files");
  }
  std::cout << "Both restored timelines displayed their own project instruction files\n";
}
#endif

Task<void> RunConfiguredPreview(std::shared_ptr<kit::AgentRuntime> runtime, kit::WorkspaceId workspace,
    kit::ProjectId project, File data, std::string phase) {
  using kit::JsonValue;
  const auto files = data.Child("code");
  const auto config = files.Child("config.txt");
  const auto settings = files.Child("settings.html");
  const auto tested = files.Child("tested.txt");
  const auto output = data.Child("exports").Child("LiveAcceptance.pptx");
  constexpr auto code_title = "Live acceptance code";
  constexpr auto ppt_title = "Live acceptance presentation";
  if (phase == "prepare-code") {
    CheckText(config, "mode=disabled\n");
    CheckText(settings, live_settings_before);
    const auto code = co_await LiveConversation(runtime, project, workspace, agentkit_preview::CodeAgent, code_title,
        "Enable the sample workspace. In config.txt change mode=disabled to mode=enabled, keeping the final newline. "
        "In settings.html change only the status paragraph text from Disabled to Enabled. Preserve all other markup and the final newline.");
    auto watching = co_await LiveObserve(code);
    auto patch = co_await LiveWorkspacePatch(code);
    CheckText(config, "mode=disabled\n");
    CheckText(settings, live_settings_before);
    if (tested.Exists()) throw std::runtime_error("The test ran before approval");
    std::cout << "Pending code patch " << patch.id.value << '\n';
  } else if (phase == "prepare-ppt") {
    const auto code = co_await LiveConversation(runtime, project, workspace, agentkit_preview::CodeAgent, code_title);
    auto watching_code = co_await LiveObserve(code);
    auto patch = co_await LiveInteraction(code, "Review workspace changes");
    std::cout << "Recovered code patch " << patch.id.value << '\n';
    CheckText(config, "mode=disabled\n");
    CheckText(settings, live_settings_before);
    co_await LiveApprove(code, patch);
    auto test = co_await LiveInteraction(code, "Run workspace tests");
    CheckText(config, "mode=enabled\n");
    CheckText(settings, live_settings_after);
    if (tested.Exists()) throw std::runtime_error("CTest ran before its separate approval");
    co_await LiveApprove(code, test);
    co_await LiveRunCompleted(code);
    CheckText(tested, "verified");

    const auto ppt = co_await LiveConversation(runtime, project, workspace, agentkit_preview::PptAgent, ppt_title,
        "Create exactly two slides for engineering leads about a fictional workspace settings release. "
        "Use a direct technical style. config.txt enables sample mode. settings.html shows Enabled. CTest passed.");
    auto watching_ppt = co_await LiveObserve(ppt);
    auto edit = co_await LiveInteraction(ppt, "Review and edit outline");
    auto edited = LiveTake(agentkit_preview::ReadPresentationOutline(LiveForm(edit).at("outline")));
    if (edited.slides.size() != 2 || edited.slides[0].bullets.empty() || edited.slides[1].bullets.empty())
      throw std::runtime_error("The live model did not draft two substantive slides");
    edited.slides[0].title = "Approved Settings Changes";
    edited.slides[1].title = "Approved Verification Results";
    LiveTake(co_await ppt->SubmitAsync(kit::NewCommandId(), {edit.id, edit.version, agentkit_preview::WritePresentationOutline(edited)}));
    auto preview = co_await LiveInteraction(ppt, "Preview slides and choose a file name");
    if (LiveForm(preview).at("outline") != agentkit_preview::WritePresentationOutline(edited))
      throw std::runtime_error("The presentation preview did not preserve the edited outline");
    JsonValue destination{JsonValue::Object{{"file_name", JsonValue{std::string("LiveAcceptance.pptx")}}}};
    LiveTake(co_await ppt->SubmitAsync(kit::NewCommandId(), {preview.id, preview.version, std::move(destination)}));
    auto save = co_await LiveInteraction(ppt, "Export PowerPoint");
    if (output.Exists()) throw std::runtime_error("The presentation was exported before approval");
    std::cout << "Pending PowerPoint export " << save.id.value << '\n';
  } else if (phase == "finish") {
    const auto ppt = co_await LiveConversation(runtime, project, workspace, agentkit_preview::PptAgent, ppt_title);
    auto watching = co_await LiveObserve(ppt);
    auto save = co_await LiveInteraction(ppt, "Export PowerPoint");
    if (output.Exists()) throw std::runtime_error("The presentation was exported before approval");
    std::cout << "Recovered PowerPoint export " << save.id.value << '\n';
    co_await LiveApprove(ppt, save);
    co_await LiveRunCompleted(ppt);
    auto deck = archive::ArchiveReader::Open(output);
    if (!deck.Succeeded()) throw std::runtime_error(deck.Error().message);
    if (ReadPart(deck.Value(), "ppt/slides/slide1.xml").find("Approved Settings Changes") == std::string::npos ||
        ReadPart(deck.Value(), "ppt/slides/slide2.xml").find("Approved Verification Results") == std::string::npos ||
        deck->ReadEntry("ppt/slides/slide3.xml").Succeeded())
      throw std::runtime_error("The exported PowerPoint does not match the approved outline");
    std::cout << "Live Preview code, CTest and PowerPoint workflows passed\n";
  } else {
    throw std::runtime_error("Use prepare-code, prepare-ppt or finish");
  }
  LiveTake(co_await runtime->CloseAsync());
}

Task<kit::GoalSnapshot> LiveReleaseGoal(const std::shared_ptr<kit::Conversation>& general) {
  auto goal = LiveTake(co_await general->Goals().ReadAsync());
  if (!goal || !agentkit_preview::IsWorkspaceRelease(goal->spec.definition))
    throw std::runtime_error("The General assistant did not propose a workspace release goal");
  co_return std::move(*goal);
}

Task<kit::GoalSnapshot> SetLiveReleaseCount(const std::shared_ptr<kit::Conversation>& general,
    kit::GoalSnapshot goal, std::int64_t count, std::size_t retiring_runs) {
  auto definition = goal.spec.definition;
  std::get<kit::JsonValue::Object>(definition.completion_conditions.value)
      .insert_or_assign("slide_count", kit::JsonValue{count});
  auto preview = LiveTake(co_await general->Goals().PreviewEditAsync(goal.ref.id, goal.revision, definition));
  if (preview.impact.retiring_linked_runs.size() != retiring_runs)
    throw std::runtime_error("The goal edit preview did not identify the correct retiring runs");
  LiveTake(co_await general->Goals().UpdateAsync(kit::NewCommandId(),
      kit::ChangeGoal{goal.ref.id, goal.revision, kit::EditGoal{std::move(definition), preview.token}}));
  auto revised = co_await LiveReleaseGoal(general);
  if (revised.ref.id != goal.ref.id || revised.ref.version != goal.ref.version + 1 ||
      agentkit_preview::ReleaseSlideCount(revised.spec.definition.completion_conditions) != static_cast<std::size_t>(count))
    throw std::runtime_error("The goal edit did not retain the goal and publish the new slide count");
  co_return revised;
}

Task<kit::InteractionSnapshot> StageLiveReleaseDeck(const std::shared_ptr<kit::Conversation>& ppt, kit::GoalRef goal,
    std::int64_t count, std::string filename) {
  using kit::JsonValue;
  auto brief = co_await LiveInteraction(ppt, "Presentation brief", goal);
  if (LiveForm(brief).at("slide_count") != JsonValue{count}) throw std::runtime_error("Unexpected release slide count");
  JsonValue answers{JsonValue::Object{
      {"audience", JsonValue{std::string("Engineering leads")}},
      {"style", JsonValue{std::string("One concise bullet per slide, with no more than 12 words per bullet.")}},
      {"length", JsonValue{std::to_string(count)}},
      {"reference_notes", JsonValue{std::string("Use the approved wireframe, implementation, verification report and screenshot.")}}}};
  LiveTake(co_await ppt->SubmitAsync(kit::NewCommandId(), {brief.id, brief.version, std::move(answers)}));
  auto edit = co_await LiveInteraction(ppt, "Review and edit outline", goal, 140s);
  auto outline = LiveTake(agentkit_preview::ReadPresentationOutline(LiveForm(edit).at("outline")));
  if (outline.slides.size() != static_cast<std::size_t>(count) ||
      std::ranges::any_of(outline.slides, [](const auto& slide) { return slide.bullets.empty(); }))
    throw std::runtime_error("The live release outline did not contain the requested substantive slides");
  outline.slides.back().title = "Release Test Evidence";
  auto approved = agentkit_preview::WritePresentationOutline(outline);
  LiveTake(co_await ppt->SubmitAsync(kit::NewCommandId(), {edit.id, edit.version, approved}));
  auto preview = co_await LiveInteraction(ppt, "Preview slides and choose a file name", goal);
  if (LiveForm(preview).at("outline") != approved || !LiveForm(preview).contains("screenshot_id"))
    throw std::runtime_error("The release preview lost the approved outline or verification screenshot");
  JsonValue destination{JsonValue::Object{{"file_name", JsonValue{std::move(filename)}}}};
  LiveTake(co_await ppt->SubmitAsync(kit::NewCommandId(), {preview.id, preview.version, std::move(destination)}));
  co_return co_await LiveInteraction(ppt, "Export PowerPoint", goal);
}

void CheckReleaseScreenshot(archive::ArchiveReader& deck, const File& data, std::string final_slide) {
  if (ReadPart(deck, "ppt/slides/_rels/" + final_slide + ".xml.rels").find("../media/implementation.png") == std::string::npos ||
      ReadPart(deck, "ppt/slides/" + final_slide + ".xml").find("Implementation screenshot") == std::string::npos)
    throw std::runtime_error("The verification slide did not include the screenshot");
  const auto embedded = ReadPart(deck, "ppt/media/implementation.png");
  for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::u8path(data.Child("workspace-evidence").Path()))) {
    if (entry.path().extension() != ".png") continue;
    auto png = File(entry.path().u8string()).ReadBytes();
    if (png.Succeeded() && std::ranges::equal(std::as_bytes(std::span(embedded)), png.Value())) {
      auto image = ImageAsset::FromEncoded(std::move(png).Value());
      if (image.PixelWidth() == 900 && image.PixelHeight() == 570) return;
    }
  }
  throw std::runtime_error("The exported screenshot does not match the captured CTest output");
}

Task<void> RunConfiguredRelease(std::shared_ptr<kit::AgentRuntime> runtime, kit::WorkspaceId workspace,
    kit::ProjectId project, File data, std::string phase) {
  const auto files = data.Child("code");
  const auto tested = files.Child("tested.txt");
  const auto exports = data.Child("exports");
  const auto old_output = exports.Child("LiveReleaseBeforeEdit.pptx");
  const auto output = exports.Child("LiveRelease.pptx");
  constexpr auto general_title = "Live workspace release";
  constexpr auto ppt_title = "Live release slides";
  constexpr auto verify_title = "Verify Release implementation";

  if (phase == "release-prepare") {
    kit::CreateSessionRequest target{.options = {
        .agent = agentkit_preview::PptAgent, .project = project, .workspace = workspace, .title = ppt_title}};
    LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(target)));
    const auto general = co_await LiveConversation(runtime, project, workspace, agentkit_preview::GeneralAgent, general_title,
        "Design, implement, test, and create a release presentation for a minimal Settings screen. "
        "The existing HTML displays a Settings heading and a status paragraph. Give the setting's wireframe node the "
        "exact stable ASCII id mode and label Enabled. Implement exactly these two changes in the existing files: "
        "config.txt replaces mode=disabled with mode=enabled; settings.html replaces only the status paragraph text "
        "Disabled with Enabled. Preserve every other byte and both final newlines. Verify with CTest and prepare the release slides.");
    auto watching_general = co_await LiveObserve(general);
    co_await LiveRunCompleted(general);
    auto goal = co_await SetLiveReleaseCount(general, co_await LiveReleaseGoal(general), 10, 0);
    LiveTake(co_await general->Goals().UpdateAsync(kit::NewCommandId(),
        kit::ChangeGoal{goal.ref.id, goal.revision, kit::EnableGoal{}}));

    const auto design = co_await LiveConversation(runtime, project, workspace, agentkit_preview::DesignAgent, "Release design", {}, true);
    auto watching_design = co_await LiveObserve(design);
    auto review = co_await LiveInteraction(design, "Review design");
    auto board = LiveTake(agentkit_preview::ParseDesign(LiveForm(review).at("design")));
    if (std::ranges::find(board.nodes, "mode", &agentkit_preview::DesignNode::id) == board.nodes.end())
      throw std::runtime_error("The live wireframe lost the requested mode node");
    LiveTake(co_await design->SubmitAsync(kit::NewCommandId(), {review.id, review.version, kit::JsonValue{true}}));

    const auto code = co_await LiveConversation(runtime, project, workspace, agentkit_preview::CodeAgent, "Release implementation", {}, true);
    auto watching_code = co_await LiveObserve(code);
    auto patch = co_await LiveWorkspacePatch(code);
    const auto& approval = std::get<kit::ToolApproval>(patch.body);
    const auto published = design->Snapshot();
    const bool includes_design = published && std::ranges::any_of(published->artifacts, [&](const auto& ref) {
      return std::ranges::find(approval.preview.artifacts, ref) != approval.preview.artifacts.end();
    });
    if (!includes_design || approval.preview.summary.find(" mode") == std::string::npos)
      throw std::runtime_error("The live patch did not identify its approved design and mode node");
    CheckText(files.Child("config.txt"), "mode=disabled\n");
    CheckText(files.Child("settings.html"), live_settings_before);
    co_await LiveApprove(code, patch);

    const auto verification = co_await LiveConversation(runtime, project, workspace, agentkit_preview::VerificationAgent, verify_title, {}, true);
    auto watching_verification = co_await LiveObserve(verification);
    auto ctest = co_await LiveInteraction(verification, "Run workspace tests");
    CheckText(files.Child("config.txt"), "mode=enabled\n");
    CheckText(files.Child("settings.html"), live_settings_after);
    if (tested.Exists()) throw std::runtime_error("The live release ran CTest before approval");
    std::cout << "Pending release verification " << ctest.id.value << '\n';
  } else if (phase == "release-draft" || phase == "release-finish") {
    const auto general = co_await LiveConversation(runtime, project, workspace, agentkit_preview::GeneralAgent, general_title);
    const auto ppt = co_await LiveConversation(runtime, project, workspace, agentkit_preview::PptAgent, ppt_title);
    auto watching_general = co_await LiveObserve(general);
    auto watching_ppt = co_await LiveObserve(ppt);
    auto goal = co_await LiveReleaseGoal(general);
    if (phase == "release-draft") {
      const auto verification = co_await LiveConversation(runtime, project, workspace, agentkit_preview::VerificationAgent, verify_title);
      auto watching_verification = co_await LiveObserve(verification);
      auto ctest = co_await LiveInteraction(verification, "Run workspace tests");
      std::cout << "Recovered release verification " << ctest.id.value << '\n';
      if (tested.Exists()) throw std::runtime_error("The live release ran CTest before recovered approval");
      co_await LiveApprove(verification, ctest);
      auto stale = co_await StageLiveReleaseDeck(ppt, goal.ref, 10, "LiveReleaseBeforeEdit.pptx");
      CheckText(tested, "verified");
      if (old_output.Exists()) throw std::runtime_error("The original release deck was exported before approval");
      auto revised = co_await SetLiveReleaseCount(general, goal, 5, 1);
      auto outdated = co_await ppt->SubmitAsync(kit::NewCommandId(), {stale.id, stale.version, kit::ApprovalDecision::Approve});
      if (outdated.Succeeded() || (outdated.Error().code != kit::ErrorCode::AlreadyClosed &&
              outdated.Error().code != kit::ErrorCode::Conflict) || old_output.Exists())
        throw std::runtime_error("The stale export could still be approved after the goal edit");
      co_await LiveInteraction(ppt, "Presentation brief", revised.ref);
      std::cout << "Invalidated export " << stale.id.value << " by revising goal " << goal.ref.version
                << " to " << revised.ref.version << '\n';
    } else {
      auto save = co_await StageLiveReleaseDeck(ppt, goal.ref, 5, "LiveRelease.pptx");
      if (output.Exists() || old_output.Exists()) throw std::runtime_error("A release deck was exported before approval");
      std::cout << "Approving revised PowerPoint export " << save.id.value << '\n';
      co_await LiveApprove(ppt, save);
      co_await LiveRunCompleted(ppt);
      auto completion = co_await LiveInteraction(general, "Complete goal");
      co_await LiveApprove(general, completion);
      auto finished = co_await LiveReleaseGoal(general);
      if (finished.state != kit::GoalState::Completed || finished.ref != goal.ref || finished.tasks.size() != 3 ||
          !finished.evidence || finished.evidence->sources.size() != 5)
        throw std::runtime_error("The revised goal did not complete with the full delivery evidence");
      auto deck = archive::ArchiveReader::Open(output);
      if (!deck.Succeeded()) throw std::runtime_error(deck.Error().message);
      if (ReadPart(deck.Value(), "ppt/slides/slide5.xml").find("Release Test Evidence") == std::string::npos ||
          deck->ReadEntry("ppt/slides/slide6.xml").Succeeded() || old_output.Exists())
        throw std::runtime_error("The exported PowerPoint does not match the revised release");
      CheckReleaseScreenshot(deck.Value(), data, "slide5");
      CheckText(files.Child("config.txt"), "mode=enabled\n");
      CheckText(files.Child("settings.html"), live_settings_after);
      CheckText(tested, "verified");
      std::cout << "Live model release, goal revision and verified export passed\n";
    }
  } else {
    throw std::runtime_error("Use release-prepare, release-draft or release-finish");
  }
  LiveTake(co_await runtime->CloseAsync());
}

void SendNewConversation(UiTest& preview, std::string title) {
  auto prompt = preview.Find(UiSelector::Key("new-conversation-composer"));
  FocusPreviewEditor(preview, prompt, "New conversation composer did not receive focus");
  prompt.ReplaceText(std::move(title));
  auto send = preview.Find(ButtonText("Send"));
  Wait(preview, [&] { return send.Exists() && send.One().enabled; }, "New conversation cannot send");
  send.Tap();
}

void VerifyConversationCollaboration(const File& root) {
  using namespace agentkit_preview;
  const auto workspace = root.Child("release-app");
  const auto sdk = root.Child("release-sdk");
  const kit::WorkspaceId sdk_id{kit::NewCommandId().value};
  if (!workspace.CreateDirectories() || !sdk.CreateDirectories() || !root.Child("workspaces").CreateDirectories())
    throw std::runtime_error("Could not create the collaboration workspaces");
  WriteFixture(root.Child("workspaces").Child(sdk_id.value + ".workspace"), sdk.Path());
  const auto database = root.Child("sessions.sqlite3");
  constexpr auto sender = "Release coordination";
  constexpr auto local = "Protocol compatibility verification";
  constexpr auto remote = "Protocol SDK maintainer";
  bool done = false;
  std::exception_ptr failure;
  auto drive = [&](auto started, auto workspace_id, auto project) -> Task<void> {
    const auto app = UseApplication();
    try {
      auto runtime = LiveTake(std::move(started));
      if (!workspace_id) throw std::runtime_error("The collaboration workspace was not registered");
      auto local_chat = co_await LiveConversation(runtime, project, *workspace_id, GeneralAgent, local,
          "This conversation owns protocol compatibility verification for the app release. Store the exact compatibility "
          "verification code LOCAL-VERIFY-5921 in this conversation. Reply with the code.");
      auto watch_local = co_await LiveObserve(local_chat);
      co_await LiveRunCompleted(local_chat, 90s);
      const kit::ProjectId sdk_project{"preview.workspace/" + sdk_id.value};
      auto sdk_chat = co_await LiveConversation(runtime, sdk_project, sdk_id, GeneralAgent, remote,
          "This conversation owns the protocol SDK. Store the exact SDK migration code REMOTE-SDK-2746 in this conversation. "
          "Reply with the code.");
      auto watch_sdk = co_await LiveObserve(sdk_chat);
      co_await LiveRunCompleted(sdk_chat, 90s);
      auto source = co_await LiveConversation(runtime, project, *workspace_id, GeneralAgent, sender,
          "Give me a short release handoff in this chat, including a brief checklist and the recorded protocol compatibility code. "
          "Delegate retrieval to the existing project conversation responsible for compatibility verification. Ask it to look up "
          "the exact code stored in its earlier messages. No new verification is required. Do not create files.");
      auto watch_source = co_await LiveObserve(source);

      const auto check = [&](const std::shared_ptr<kit::Conversation>& receiver, std::string_view token) -> Task<void> {
        co_await LiveRunCompleted(source, 180s);
        co_await LiveRunCompleted(receiver, 90s);
        const auto from = source->Snapshot();
        const auto to = receiver->Snapshot();
        const auto& attempt = from->runs.back();
        if (attempt.model == DemoModel) throw std::runtime_error("The sender did not use an actual model");
        const auto delivery = std::ranges::find_if(to->inbox, [&](const auto& item) {
          return item.from.run == attempt.id && item.from.session == from->summary.id && !item.in_reply_to &&
              item.delivery == kit::DeliveryState::Delivered && item.request == kit::RequestState::Replied;
        });
        if (delivery == to->inbox.end() || !delivery->target_run)
          throw std::runtime_error("No automatic delivery with a durable reply was recorded for the intended conversation");
        const auto recipient = std::ranges::find(to->runs, *delivery->target_run, &kit::RunSnapshot::id);
        if (recipient == to->runs.end() || recipient->model == DemoModel || recipient->work_request != delivery->id)
          throw std::runtime_error("The receiving Run was not started with the real model and original request");
        const auto record = LiveTake(co_await runtime->Collaboration().ReadMessageAsync(delivery->id));
        if (!record.reply || record.reply->summary.find(token) == std::string::npos)
          throw std::runtime_error("The actual reply omitted the receiving conversation's token");
        const auto contains = [&](const kit::SessionSnapshot& snapshot, const kit::RunId& run, std::string_view value,
                                  kit::MessageAuthor author) {
          return std::ranges::any_of(snapshot.messages, [&](const auto& message) {
            return message.run == run && message.author == author && std::ranges::any_of(message.blocks, [&](const auto& block) {
              const auto* text = std::get_if<kit::TextBlock>(&block.body);
              if (text) return text->text.find(value) != std::string::npos;
              const auto* dispatch = std::get_if<kit::CustomBlock>(&block.body);
              return dispatch && dispatch->type == agentkit_preview::CollaborationDispatchContent &&
                  dispatch->fallback.find(value) != std::string::npos;
            });
          });
        };
        const auto resources = UseService<Resources>();
        if (!contains(*from, attempt.id, token, kit::MessageAuthor::Agent) ||
            !contains(*from, attempt.id, resources->GetString(::app::strings::ui_collaboration_dispatched), kit::MessageAuthor::Tool) ||
            !contains(*from, attempt.id, resources->GetString(::app::strings::ui_collaboration_completed), kit::MessageAuthor::Tool) ||
            !contains(*to, recipient->id, resources->GetString(::app::strings::ui_collaboration_received), kit::MessageAuthor::Tool))
          throw std::runtime_error("The source or receiving timeline did not record the collaboration");
        std::cout << "Verified " << to->summary.title << " (" << attempt.model.id.value << ") "
                  << token << " and timeline; " << delivery->id.value << '\n';
      };
      co_await check(local_chat, "LOCAL-VERIFY-5921");

      LiveTake(co_await source->SendAsync(kit::NewCommandId(), {.text =
          "Get the exact migration code from the existing conversation responsible for maintaining the SDK. "
          "It was recorded in that conversation, so send it a short task and report the reply here. Keep all work in chat."}));
      co_await check(sdk_chat, "REMOTE-SDK-2746");

      LiveTake(co_await sdk_chat->SendAsync(kit::NewCommandId(), {.text = "approval"}));
      const auto pending = co_await LiveInteraction(sdk_chat, "Confirm preview action");
      LiveTake(co_await source->SendAsync(kit::NewCommandId(), {.text =
          "Please collaborate with the conversation \"Protocol SDK maintainer\" in the release-sdk workspace on this request. "
          "Ask that exact conversation for its stored SDK migration code and report it here in chat. Do not create files."}));
      const auto source_run = source->Snapshot()->summary.active_run;
      const auto deadline = std::chrono::steady_clock::now() + 120s;
      bool queued = false;
      do {
        if (const auto view = sdk_chat->Snapshot()) {
          queued = std::ranges::any_of(view->inbox, [&](const auto& item) {
            return item.from.run == source_run && item.delivery == kit::DeliveryState::Queued && !item.target_run;
          });
        }
        if (!queued) co_await Delay(25ms);
      } while (!queued && std::chrono::steady_clock::now() < deadline);
      if (!queued) throw std::runtime_error("Named cross-workspace work did not queue while the target was busy");
      co_await LiveApprove(sdk_chat, pending);
      co_await check(sdk_chat, "REMOTE-SDK-2746");
      std::cout << "Named cross-workspace request queued while the target awaited approval\n";
      LiveTake(co_await runtime->CloseAsync());
      done = true;
    } catch (...) { failure = std::current_exception(); }
    app.Quit();
  };
  const Application application{[]() -> View { return Spacer(); },
      {.window = {.title = "GanWork Collaboration Acceptance", .activatable = false},
       .quit_on_last_window_closed = false,
       .application_hooks = {MakeConfiguredPreviewTestInstaller(database, workspace,
           File(AGENTKIT_PREVIEW_CTEST), std::move(drive))}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!done) throw std::runtime_error("The native collaboration acceptance did not finish");
}

auto NavigationGroupLabel(UiTest& ui, const char* label) {
  return ui.Find(UiSelector::Key("session-directory")).Find(UiSelector::AllOf(UiSelector::Type<Text>(), UiSelector::Text(label)));
}

std::string NavigationGroupId(UiTest& ui, const char* label) {
  auto group = NavigationGroupLabel(ui, label);
  Wait(ui, [&] { return group.Exists() && group.One().enabled && group.One().in_viewport; }, label);
  return std::get<std::string>(*group.One().key).substr(std::string_view("group/").size());
}

void OpenNavigationGroupMenu(UiTest& ui, const char* label) {
  const auto actions = ui.FindSemantics(UiSemanticSelector::Identifier("group-actions/" + NavigationGroupId(ui, label)));
  const auto menu = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::MenuItem),
      UiSemanticSelector::Label("New conversation in group"), UiSemanticSelector::Enabled(true)));
  Wait(ui, [&] { return !menu.Exists() && actions.Count() == 1 && actions.One().enabled && !actions.One().offscreen; },
      "The group actions trigger was not available");
  actions.PerformSemanticAction({SemanticActionKind::Activate, {}});
  const auto message = std::string("The group actions did not open for ") + label;
  Wait(ui, [&] { return menu.Count() == 1 && !menu.One().offscreen; }, message.c_str());
}

void SaveNavigationName(UiTest& ui, const char* value) {
  const auto surface = ui.Find(UiSelector::Key("preview-dialog-surface"));
  Wait(ui, [&] { return surface.Exists(); }, "The navigation dialog did not open on the Preview surface");
  auto name = surface.Find(UiSelector::Key("navigation-name"));
  const auto message = std::string("Navigation name editor did not receive focus for ") + value;
  FocusPreviewEditor(ui, name, message.c_str());
  name.ReplaceText(value);
  TapFormButton(ui, "Save");
  Wait(ui, [&] { return !surface.Exists(); }, "The navigation name dialog did not close");
}

struct DraftCreationGate {
  bool paused = false;
  bool waiting = false;
};

class GatedCreationStore final : public kit::SessionStore {
public:
  GatedCreationStore(std::shared_ptr<kit::SessionStore> store, std::shared_ptr<DraftCreationGate> gate)
      : store_(std::move(store)), gate_(std::move(gate)) {}

  kit::Async<kit::StoreImage> LoadAsync(std::vector<kit::StoreRead> reads) override {
    return store_->LoadAsync(std::move(reads));
  }

  kit::Async<std::optional<kit::Revision>> FindCommitAsync(kit::CommitId commit) override {
    return store_->FindCommitAsync(std::move(commit));
  }

  kit::Async<kit::Revision> CommitAsync(kit::StoreTransaction transaction) override {
    if (gate_->paused && std::ranges::any_of(transaction.writes, [](const auto& write) {
          return write.collection == "agentkit.session" && !write.expected && write.data;
        })) {
      gate_->waiting = true;
      while (gate_->paused) co_await Delay(10ms);
      gate_->waiting = false;
    }
    co_return co_await store_->CommitAsync(std::move(transaction));
  }

private:
  std::shared_ptr<kit::SessionStore> store_;
  std::shared_ptr<DraftCreationGate> gate_;
};

void SetExecutionMode(UiTest& ui, const char* mode);

void VerifyConversationNavigation(const File& root) {
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the navigation workspace");
  WriteFixture(workspace.Child("keep.txt"), "Workspace contents");
  const auto database = root.Child("sessions.sqlite3");
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  std::optional<kit::WorkspaceId> workspace_id;
  auto creation = std::make_shared<DraftCreationGate>();
  const auto hook = MakeRunSettingsTestInstaller(database, workspace, {},
      [&](auto started, std::optional<kit::WorkspaceId> registered, kit::ProjectId) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        workspace_id = registered;
        co_return;
      }, false, [creation](auto store) { return std::make_shared<GatedCreationStore>(std::move(store), creation); });
  const Application app{App, {.application_hooks = {hook}}};
  const UiTestOptions options{.viewport = {1120.0F, 940.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  constexpr auto design = "Settings navigation plan";
  constexpr auto renamed = "Approved navigation plan";
  constexpr auto deck = "Navigation release deck";
  kit::SessionId design_id;
  kit::SessionId deck_id;
  kit::InteractionId design_request;
  kit::InteractionId deck_request;
  const auto inspect = [&](UiTest& ui, std::function<Task<void>()> read) {
    bool done = false;
    std::string error;
    tasks->Launch([&]() -> Task<void> {
      try { co_await read(); }
      catch (const std::exception& failure) { error = failure.what(); }
      done = true;
    });
    Wait(ui, [&] { return done; }, "The navigation inspection did not finish");
    if (!error.empty()) throw std::runtime_error(error);
  };
  const auto execute_sql = [&](UiTest& ui, const char* statement) {
    inspect(ui, [&]() -> Task<void> {
      auto connection = co_await sqlite::Database::OpenAsync(database);
      if (!connection) throw std::runtime_error(connection.Error().Message());
      auto executed = co_await connection->ExecuteAsync(statement);
      if (!executed) throw std::runtime_error(executed.Error().Message());
    });
  };
  const auto menu_item = [](UiTest& ui, const char* label) {
    auto item = ui.Find(UiSelector::Text(label));
    Wait(ui, [&] { return item.Count() == 1 && item.One().in_viewport && item.One().enabled; }, label);
    ClickPreviewMouse(ui, item.One().visible_bounds);
    ui.Pump(250ms);
  };
  const auto save_name = [&](UiTest& ui, const char* value) {
    try {
      SaveNavigationName(ui, value);
    } catch (...) {
      static_cast<void>(root.Child("navigation-dialog.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
  };
  {
    UiTest ui(app, options);
    Wait(ui, [&] { return runtime && tasks && workspace_id; }, "The navigation workspace did not load");
    const auto heading = ui.Find(UiSelector::Key("new-conversation-heading"));
    const auto compose_box = ui.Find(UiSelector::Key("new-draft-composer"));
    const auto aligned = [&] {
      return heading.Exists() && compose_box.Exists() && heading.One().in_viewport && compose_box.One().in_viewport &&
          std::abs(heading.One().bounds.x - compose_box.One().bounds.x) < 1.0F &&
          compose_box.One().visible_bounds.width >= compose_box.One().bounds.width - 1.0F;
    };
    Wait(ui, aligned, "The new conversation heading and composer did not share a column");
    const auto choices = ui.Find(UiSelector::Key("draft-choices"));
    const auto assistant_choice = choices.Find(UiSelector::Key("draft-assistant"));
    const auto has_assistant = [&](std::string_view label) {
      return assistant_choice.Exists() && assistant_choice.Find(UiSelector::Text(std::string(label))).Exists();
    };
    const auto workspace_choice = choices.Find(UiSelector::Key("draft-workspace"));
    const auto group_choice = choices.Find(UiSelector::Key("draft-group"));
    const auto workspace_hint = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Workspace")));
    const auto has_workspace_path = [&] {
      return std::ranges::any_of(workspace_hint.All(), [&](const auto& control) { return control.hint == workspace.Path(); });
    };
    const auto draft_context = [&] {
      if (!assistant_choice.Exists() || !workspace_choice.Exists() || !group_choice.Exists()) return false;
      const auto visibility = [&](const auto& item) {
        const auto node = item.One();
        return node.in_viewport && node.visible_bounds.width >= node.bounds.width - 1.0F &&
            node.bounds.y + node.bounds.height <= compose_box.One().bounds.y;
      };
      return visibility(assistant_choice) && visibility(workspace_choice) && visibility(group_choice);
    };
    Wait(ui, [&] { return draft_context() && has_assistant("General"); },
        "The draft context controls did not fit above the composer");
    ui.SetWindowMetrics({.viewport = {760.0F, 650.0F}});
    Wait(ui, [&] { return aligned() && draft_context(); }, "The medium window did not fit the draft alongside navigation");
    ui.SetWindowMetrics({.viewport = {520.0F, 550.0F}});
    Wait(ui, [&] { return aligned() && draft_context(); }, "The compact draft did not fit its context controls and composer");
    ui.SetWindowMetrics({.viewport = options.viewport});
    Wait(ui, [&] { return draft_context() && workspace_choice.One().enabled &&
        workspace_choice.Find(UiSelector::Text("workspace")).Exists(); }, "The startup workspace selection did not return at desktop width");
    const auto draft_input = ui.Find(UiSelector::Key("new-conversation-composer"));
    const auto permissions = ui.Find(UiSelector::Key("run-permissions"));
    const auto auto_review = permissions.Find(UiSelector::Text("Auto Review"));
    const auto workspace_row = ui.Find(UiSelector::Key("workspace-new/" + workspace_id->value));
    constexpr auto workspace_text = "Keep the workspace draft";
    ChooseDraftAssistant(ui, "PPT");
    Wait(ui, [&] { return permissions.Exists() && permissions.One().in_viewport; }, "The draft permissions did not mount");
    SetExecutionMode(ui, "Auto Review");
    Wait(ui, [&] { return auto_review.Exists(); }, "The workspace did not show the global execution mode");
    FocusPreviewEditor(ui, draft_input, "The workspace draft did not receive focus");
    ui.Pump(200ms);
    const auto before_typing = PreviewShellCompositionCountForTest();
    draft_input.ReplaceText("W");
    ui.Pump(32ms);
    draft_input.ReplaceText(workspace_text);
    ui.Pump(32ms);
    if (PreviewShellCompositionCountForTest() != before_typing)
      throw std::runtime_error("Typing in a new draft recomposed the workbench");

    workspace_choice.Tap({.device_kind = PointerDeviceKind::Mouse});
    try {
      menu_item(ui, "No workspace");
    } catch (...) {
      static_cast<void>(root.Child("draft-workspace-menu.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    Wait(ui, [&] { return workspace_choice.Find(UiSelector::Text("No workspace")).Exists() && !has_workspace_path() &&
        draft_input.One().value == "" && has_assistant("General") &&
        auto_review.Exists(); },
        "The standalone draft did not keep the global mode and its own text and assistant");
    constexpr auto standalone_title = "Standalone navigation check";
    FocusPreviewEditor(ui, draft_input, "The standalone draft did not receive focus");
    draft_input.ReplaceText(standalone_title);
    workspace_row.Tap();
    Wait(ui, [&] { return has_workspace_path() && draft_input.One().value == workspace_text &&
        has_assistant("PPT") && auto_review.Exists(); },
        "The workspace did not recover its text and assistant with the global mode");
    workspace_choice.Tap({.device_kind = PointerDeviceKind::Mouse});
    menu_item(ui, "No workspace");
    Wait(ui, [&] { return draft_input.One().value == standalone_title &&
        has_assistant("General") && auto_review.Exists(); },
        "Returning to the standalone draft lost its text, assistant or global mode");
    SetExecutionMode(ui, "Ask");
    FocusPreviewEditor(ui, draft_input, "The restored standalone draft did not receive focus");
    creation->paused = true;
    ui.Find(ButtonText("Send")).Tap({.device_kind = PointerDeviceKind::Mouse});
    try {
      Wait(ui, [&] { return creation->waiting; }, "The standalone draft did not reach its creation commit");
    } catch (...) {
      static_cast<void>(root.Child("draft-creation.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    workspace_row.Tap();
    Wait(ui, [&] { return has_workspace_path() && draft_input.One().value == workspace_text; },
        "A pending create blocked switching drafts");
    creation->paused = false;
    kit::SessionId standalone;
    auto standalone_entry = ui.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text(standalone_title));
    Wait(ui, [&] { return standalone_entry.Exists(); }, "The completed draft was omitted from the session list");
    inspect(ui, [&]() -> Task<void> {
      const auto listed = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
      const auto row = std::ranges::find(listed.sessions, standalone_title, &kit::SessionSummary::title);
      if (row == listed.sessions.end() || row->workspace || row->agent.id != agentkit_preview::GeneralAgent)
        throw std::runtime_error("The standalone draft inherited the startup workspace or changed its assistant");
      standalone = row->id;
    });
    if (!draft_input.Exists() || draft_input.One().value != workspace_text)
      throw std::runtime_error("The delayed create changed the active workspace draft");
    ui.Find(UiSelector::Key(standalone.value)).Tap();
    Wait(ui, [&] { return ShowsText(ui, "Received: Standalone navigation check"); }, "The created standalone conversation could not be opened");
    const auto history = ui.Find(UiSelector::Key("agent-chat-history"));
    const auto initial_width = history.One().bounds.width;
    ui.SetWindowMetrics({.viewport = {1600.0F, options.viewport.height}});
    Wait(ui, [&] { return history.Exists() && history.One().in_viewport && history.One().bounds.width > initial_width &&
        ShowsText(ui, "Received: Standalone navigation check"); },
        "Resizing the conversation detached the message history from the workbench pane");
    ui.SetWindowMetrics({.viewport = options.viewport});
    workspace_row.Tap();
    Wait(ui, [&] { return workspace_choice.Find(UiSelector::Text("workspace")).Exists() &&
        has_workspace_path() && draft_input.Exists() && draft_input.One().value == workspace_text &&
        draft_input.One().focused && ui.ActiveTextInput().has_value(); },
        "Opening a listed folder did not restore the saved draft and focus");
    for (const auto* name : {"Plans", "Release"}) {
      TapFormButton(ui, "New group");
      save_name(ui, name);
      NavigationGroupId(ui, name);
    }
    OpenNavigationGroupMenu(ui, "Release");
    menu_item(ui, "Move up");
    Wait(ui, [&] { return NavigationGroupLabel(ui, "Release").One().bounds.y < NavigationGroupLabel(ui, "Plans").One().bounds.y; },
        "Group order did not change");
    OpenNavigationGroupMenu(ui, "Plans");
    menu_item(ui, "New conversation in group");
    Wait(ui, [&] { return group_choice.Find(UiSelector::Text("Plans")).Exists(); }, "The new draft did not inherit its group");
    execute_sql(ui, "CREATE TRIGGER reject_navigation_update BEFORE UPDATE ON agentkit_preview_navigation "
                    "BEGIN SELECT RAISE(ABORT, 'Navigation fixture cannot write'); END");
    ChooseDraftAssistant(ui, "Design");
    SendNewConversation(ui, std::string(design) + "\nReview the design first");
    Wait(ui, [&] { return ui.Find(ButtonText("Review design")).Exists(); }, "The design conversation did not reach its review");
    auto retry = ui.Find(ButtonText("Retry saving groups"));
    auto design_row = PendingConversation(ui, std::string(design));
    const auto plans_key = NavigationGroupId(ui, "Plans");
    auto grouped_design = ui.Find(UiSelector::Key(plans_key)).Find(UiSelector::Text(design));
    Wait(ui, [&] { return retry.Exists() && design_row.Exists() && !grouped_design.Exists(); },
        "A failed group write did not leave the new conversation accessible in the root list");
    TapFormButton(ui, "New group");
    save_name(ui, "Recovery notes");
    if (NavigationGroupLabel(ui, "Recovery notes").Exists()) throw std::runtime_error("A later group edit bypassed the failed save");
    execute_sql(ui, "DROP TRIGGER reject_navigation_update");
    retry.Tap();
    Wait(ui, [&] { return !retry.Exists() && grouped_design.Exists() && NavigationGroupLabel(ui, "Recovery notes").Count() == 1; },
        "Retry did not save the original conversation membership and the queued edit");
    auto composer = ui.Find(UiSelector::Key("composer"));
    composer.Tap();
    composer.ReplaceText("Keep my conversation draft");
    NavigationGroupLabel(ui, "Plans").Tap();
    Wait(ui, [&] { return !design_row.Exists(); }, "The grouped conversation remained in the root list");
    StartProjectDraft(ui, workspace);
    ChooseDraftAssistant(ui, "PPT");
    SendNewConversation(ui, std::string(deck) + "\nReview the outline first");
    Wait(ui, [&] { return ui.Find(UiSelector::Key("open-ppt-form")).Exists(); }, "The slide conversation did not produce a review card");
    inspect(ui, [&]() -> Task<void> {
      const auto pending = LiveTake(co_await runtime->Interactions().ListPendingAsync({}, {}));
      for (const auto& item : pending.items) {
        if (item.session.title == design) { design_id = item.session.id; design_request = item.interaction.id; }
        if (item.session.title == deck) { deck_id = item.session.id; deck_request = item.interaction.id; }
      }
      if (pending.items.size() != 2 || design_request.value.empty() || deck_request.value.empty())
        throw std::runtime_error("The active requests were not independently addressable");
    });
    const auto pending_navigation = ui.Find(UiSelector::Key("pending-navigation"));
    const auto pending_count = pending_navigation.Find(UiSelector::Key("pending-navigation-count"));
    Wait(ui, [&] { return pending_count.Exists() && pending_count.One().text == "2"; },
        "The sidebar did not count requests before opening the pending view");
    const auto actions = ui.Find(UiSelector::Key("session-actions/" + deck_id.value));
    const auto actions_icon = actions.Find(UiSelector::Key("session-actions-icon"));
    if (!actions.Exists() || !actions_icon.Exists()) throw std::runtime_error("The visible conversation menu target is missing");
    const auto menu_target = actions.One().bounds;
    const auto menu_icon = actions_icon.One().bounds;
    if (menu_target.width < 30.0F || menu_icon.x < menu_target.x + 6.0F ||
        menu_icon.x + menu_icon.width > menu_target.x + menu_target.width - 6.0F)
      throw std::runtime_error("The conversation menu glyph is clipped against its clickable target");
    pending_navigation.Tap();
    auto design_entry = ui.Find(UiSelector::Key("pending/" + design_request.value));
    auto deck_entry = ui.Find(UiSelector::Key("pending/" + deck_request.value));
    Wait(ui, [&] { return design_entry.Exists() && deck_entry.Exists(); }, "The pending page omitted an unopened request");
    design_entry.Tap();
    try {
      auto back = ui.Find(ButtonText("Back to conversation"));
      Wait(ui, [&] { return back.Exists() && back.One().in_viewport; }, "The design request did not open");
      TapFormButton(ui, "Review design");
      TapFormButton(ui, "Approve design");
    } catch (...) {
      static_cast<void>(root.Child("navigation-request.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    Wait(ui, [&] { return ShowsText(ui, "This request is no longer pending."); }, "The focused request did not settle");
    TapFormButton(ui, "Back to conversation");
    Wait(ui, [&] { return ui.Find(UiSelector::Value("Keep my conversation draft")).Exists(); }, "The pending route lost the conversation draft");
    Wait(ui, [&] { return pending_count.Exists() && pending_count.One().text == "1"; },
        "The sidebar count did not drop after the design approval was resolved");
    pending_navigation.Tap();
    Wait(ui, [&] { return deck_entry.Exists() && deck_entry.One().in_viewport && !design_entry.Exists(); },
        "The pending view kept a completed request");
    deck_entry.Tap({.device_kind = PointerDeviceKind::Mouse});
    auto outline = ui.Find(ButtonText("Confirm outline"));
    const auto outline_scroll = ui.Find(UiSelector::Key("ppt-form-scroll"));
    Wait(ui, [&] { return outline.Exists() && outline_scroll.Exists() && outline_scroll.One().in_viewport &&
        !ui.Find(ButtonText("Review design")).Exists(); },
        "The pending item opened a different form");

    ui.SetWindowMetrics({.viewport = {520.0F, 680.0F}});
    auto open_navigation = ui.Find(UiSelector::Key("open-navigation"));
    Wait(ui, [&] { return open_navigation.Exists() && open_navigation.One().in_viewport; },
        "The compact navigation control did not appear");
    open_navigation.Tap();
    auto new_conversation = ui.Find(UiSelector::Key("new-conversation"));
    Wait(ui, [&] { return new_conversation.Exists() && new_conversation.One().in_viewport &&
        new_conversation.One().bounds.x >= 0.0F; }, "The compact conversation drawer did not open");
    new_conversation.Tap();
    auto compact_draft = ui.Find(UiSelector::Key("new-conversation-composer"));
    Wait(ui, [&] { return compact_draft.Exists() && compact_draft.One().focused && ui.ActiveTextInput().has_value(); },
        "The compact drawer did not transfer focus to the new conversation");
    ui.Pump(32ms);
    const auto keyboard = ui.ActiveTextInput();
    constexpr auto typed = "Narrow window input";
    if (!compact_draft.One().focused || !keyboard ||
        ui.SendTextInput({keyboard->session_id, {{.kind = TextInputCommandKind::CommitText, .text = typed}}}).result_code !=
            TextInputResultCode::Ok)
      throw std::runtime_error("The compact drawer restored focus away from the new conversation");
    Wait(ui, [&] { return compact_draft.One().value.value_or("").find(typed) != std::string::npos; },
        "Keyboard input did not reach the new conversation");
  }
  runtime.reset();
  tasks.reset();
  {
    UiTest reopened(app, options);
    auto plans = NavigationGroupLabel(reopened, "Plans");
    Wait(reopened, [&] { return plans.Exists() && runtime && tasks; }, "The conversation groups did not reload");
    if (NavigationGroupLabel(reopened, "Release").One().bounds.y >= plans.One().bounds.y ||
        reopened.Find(UiSelector::Key(design_id.value)).Exists())
      throw std::runtime_error("Saved group order or collapse state changed after reopening");
    plans.Tap();
    auto row = reopened.Find(UiSelector::Key(design_id.value));
    Wait(reopened, [&] { return row.Exists(); }, "The saved group lost its member");
    row.Tap({.device_kind = PointerDeviceKind::Mouse});
    reopened.PressKey(Key::F10, {.shift = true});
    menu_item(reopened, "Rename conversation");
    save_name(reopened, renamed);
    Wait(reopened, [&] { return reopened.Find(UiSelector::AllOf(UiSelector::Key(design_id.value), UiSelector::Text(renamed))).Exists(); },
        "Renaming did not preserve the session identity");
    auto row_menu = reopened.Find(UiSelector::Key("session-actions/" + design_id.value));
    const auto session_action = [&](const char* label) {
      const auto item = reopened.Find(UiSelector::Text(label));
      Wait(reopened, [&] { return !item.Exists(); }, "The previous session actions did not close");
      for (int attempt = 0; attempt < 2 && !item.Exists(); ++attempt) {
        row_menu.Tap({.device_kind = PointerDeviceKind::Mouse});
        reopened.Pump(250ms);
      }
      menu_item(reopened, label);
    };
    kit::RunId design_run;
    kit::Revision source_binding{};
    inspect(reopened, [&]() -> Task<void> {
      const auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(design_id));
      const auto before = chat->Snapshot();
      if (before->summary.agent.id != agentkit_preview::DesignAgent || before->summary.active_run || before->runs.size() != 1)
        throw std::runtime_error("The old design conversation was not idle before transfer");
      design_run = before->runs.back().id;
      source_binding = before->summary.binding_revision;
    });
    auto transfer_draft = reopened.Find(UiSelector::Key("composer"));
    transfer_draft.Tap();
    transfer_draft.ReplaceText("Continue in the same conversation");
    session_action("Transfer to assistant");
    auto general = reopened.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::MenuItem),
        UiSemanticSelector::Label("General assistant"), UiSemanticSelector::Enabled(true)));
    Wait(reopened, [&] { return general.Exists(); }, "The transfer destination did not open");
    general.PerformSemanticAction({SemanticActionKind::Activate, {}});
    Wait(reopened, [&] { return !general.Exists() && ShowsText(reopened, "Assistant changed") &&
        reopened.Find(UiSelector::Value("Continue in the same conversation")).Exists(); },
        "Transfer changed conversations or lost the draft");
    FocusPreviewEditor(reopened, transfer_draft, "The transferred conversation did not restore input focus");
    reopened.Find(ButtonText("Send")).Tap({.device_kind = PointerDeviceKind::Mouse});
    try {
      Wait(reopened, [&] { return ShowsText(reopened, "Received: Continue in the same conversation"); },
          "The replacement assistant did not receive the next turn");
    } catch (...) {
      static_cast<void>(root.Child("navigation-transfer.snapshot").WriteString(reopened.CaptureSnapshot().ToString()));
      throw;
    }
    inspect(reopened, [&]() -> Task<void> {
      const auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(design_id));
      const auto after = chat->Snapshot();
      if (after->summary.id != design_id || after->summary.workspace != workspace_id ||
          after->summary.agent.id != agentkit_preview::GeneralAgent || after->summary.binding_revision != source_binding + 1 ||
          after->runs.size() != 2 || after->runs.front().id != design_run ||
          after->runs.front().agent.id != agentkit_preview::DesignAgent || after->runs.back().agent.id != agentkit_preview::GeneralAgent)
        throw std::runtime_error("Transfer did not preserve the old run and bind the next run to the new assistant");
    });
    const auto plans_key = std::get<std::string>(*plans.One().key).substr(std::string_view("group/").size());
    auto grouped = reopened.Find(UiSelector::Key(plans_key)).Find(UiSelector::Key(design_id.value));
    session_action("Move to group");
    menu_item(reopened, "Ungrouped");
    Wait(reopened, [&] { return row.Exists() && !grouped.Exists(); }, "The conversation did not move to the root list");
    session_action("Move to group");
    auto target_group = reopened.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::MenuItem),
        UiSemanticSelector::Label("Plans"), UiSemanticSelector::Enabled(true)));
    Wait(reopened, [&] { return target_group.Exists(); }, "The group destination did not open");
    target_group.PerformSemanticAction({SemanticActionKind::Activate, {}});
    Wait(reopened, [&] { return grouped.Exists(); }, "The conversation did not move back into the group");
    OpenNavigationGroupMenu(reopened, "Plans");
    menu_item(reopened, "Rename group");
    save_name(reopened, "Product planning");
    Wait(reopened, [&] { return NavigationGroupLabel(reopened, "Product planning").Exists(); }, "The group did not update its name");
    OpenNavigationGroupMenu(reopened, "Product planning");
    menu_item(reopened, "Remove group");
    Wait(reopened, [&] { return !NavigationGroupLabel(reopened, "Product planning").Exists() && row.Exists(); },
        "Removing the group also removed its conversation");
    session_action("Delete conversation");
    TapFormButton(reopened, "Delete");
    Wait(reopened, [&] { return !row.Exists() && !reopened.Find(ButtonText("Delete")).Exists(); },
        "The deleted conversation or its confirmation stayed open");
    inspect(reopened, [&]() -> Task<void> {
      const auto pending = LiveTake(co_await runtime->Interactions().ListPendingAsync({}, {}));
      if (pending.items.size() != 1 || pending.items.front().interaction.id != deck_request ||
          pending.items.front().session.workspace != workspace_id)
        throw std::runtime_error("Navigation changed another conversation's request or workspace");
    });
    CheckText(workspace.Child("keep.txt"), "Workspace contents");
    reopened.SetWindowMetrics({.viewport = {560.0F, 940.0F}});
    reopened.Pump();
    auto navigation = reopened.Find(UiSelector::Key("open-navigation"));
    auto pending_button = reopened.Find(UiSelector::Key("pending-navigation"));
    Wait(reopened, [&] { return navigation.Exists() && navigation.One().in_viewport &&
        (!pending_button.Exists() || !pending_button.One().in_viewport); }, "The narrow window kept the sidebar open");
    try {
      navigation.Tap();
      Wait(reopened, [&] {
        if (!pending_button.Exists()) return false;
        const auto button = pending_button.One();
        return button.enabled && button.in_viewport && button.visible_bounds.width >= button.bounds.width - 0.1F;
      }, "The navigation drawer did not open");
    } catch (...) {
      static_cast<void>(root.Child("navigation-drawer.snapshot").WriteString(reopened.CaptureSnapshot().ToString()));
      throw;
    }
    pending_button.Tap();
    auto remaining = reopened.Find(UiSelector::Key("pending/" + deck_request.value));
    Wait(reopened, [&] { return remaining.Exists() && remaining.One().in_viewport &&
        (!pending_button.Exists() || !pending_button.One().in_viewport); }, "Opening Pending did not dismiss the narrow navigation drawer");
    try {
      reopened.PumpAndSettle();
      remaining.Tap();
      const auto submit = reopened.Find(ButtonText("Confirm outline"));
      Wait(reopened, [&] { return submit.Count() == 1 && submit.One().in_viewport && submit.One().enabled; },
          "The narrow window did not open the remaining request");
    } catch (...) {
      static_cast<void>(root.Child("navigation-narrow-request.snapshot").WriteString(reopened.CaptureSnapshot().ToString()));
      throw;
    }
  }
}

void VerifyNavigationConcurrency(const File& root) {
  const auto database = root.Child("sessions.sqlite3");
  const Application app{App, {.application_hooks = {MakePreviewInstaller(database, false)}}};
  const UiTestOptions options{.viewport = {1120.0F, 940.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  UiTest first(app, options);
  const auto menu = [](UiTest& window, const char* label) {
    auto item = window.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::MenuItem),
        UiSemanticSelector::Label(label), UiSemanticSelector::Enabled(true)));
    Wait(window, [&] { return item.Exists(); }, label);
    item.PerformSemanticAction({SemanticActionKind::Activate, {}});
  };
  const auto rename = [&](UiTest& window, const char* group) {
    OpenNavigationGroupMenu(window, group);
    menu(window, "Rename group");
  };
  const auto reactivate = [](UiTest& window) {
    window.UpdateWindowLifecycleState(WindowLifecycleState::Inactive);
    window.Pump();
    window.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    window.Pump();
  };

  const auto new_group = first.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
      UiSemanticSelector::Label("New group"), UiSemanticSelector::Enabled(true)));
  for (const auto* group : {"Specifications", "Releases"}) {
    Wait(first, [&] { return new_group.Count() == 1 && !new_group.One().offscreen; }, "New group was not available");
    new_group.PerformSemanticAction({SemanticActionKind::Activate, {}});
    SaveNavigationName(first, group);
    NavigationGroupId(first, group);
  }
  SendNewConversation(first, "Shared navigation session");
  Wait(first, [&] { return ShowsText(first, "Received: Shared navigation session") && !first.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
      "The shared conversation was not committed");
  auto row = first.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text("Shared navigation session"));
  const auto session = std::get<std::string>(*row.One().key);
  UiTest second(app, options);
  Wait(second, [&] { return second.Find(UiSelector::Key(session)).Exists(); }, "The other window did not load the original session");
  const auto discard = [&](const char* message) {
    const auto action = second.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
        UiSemanticSelector::Label("Discard unsaved change")));
    Wait(second, [&] { return action.Count() == 1 && action.One().enabled && !action.One().offscreen; }, message);
    action.PerformSemanticAction({SemanticActionKind::Activate, {}});
    Wait(second, [&] { return !action.Exists(); }, message);
  };

  rename(first, "Specifications");
  rename(second, "Releases");
  SaveNavigationName(first, "Active specifications");
  SaveNavigationName(second, "Shipped releases");
  NavigationGroupId(first, "Active specifications");
  NavigationGroupId(second, "Shipped releases");
  reactivate(first);
  reactivate(second);
  NavigationGroupId(first, "Shipped releases");
  NavigationGroupId(second, "Active specifications");

  rename(first, "Active specifications");
  rename(second, "Active specifications");
  SaveNavigationName(first, "Decisions");
  NavigationGroupId(first, "Decisions");
  SaveNavigationName(second, "Stale specifications");
  Wait(second, [&] { return ShowsText(second, "This group was renamed in another window") && NavigationGroupLabel(second, "Decisions").Exists(); },
      "A stale rename replaced a committed name or did not refresh the groups");
  discard("Discarding the rename did not settle");
  rename(second, "Decisions");
  SaveNavigationName(second, "Design decisions");
  const auto group = NavigationGroupId(second, "Design decisions");
  reactivate(first);
  NavigationGroupId(first, "Design decisions");

  for (auto* window : {&first, &second}) {
    TapControl(*window, UiSelector::Key("session-actions/" + session), "Session menu");
    menu(*window, "Move to group");
  }
  menu(first, "Design decisions");
  const auto membership = UiSelector::Key(group);
  Wait(first, [&] { return first.Find(membership).Find(UiSelector::Key(session)).Exists(); }, "The first window did not move the conversation");
  menu(second, "Shipped releases");
  Wait(second, [&] { return ShowsText(second, "This conversation moved to another group") &&
      second.Find(membership).Find(UiSelector::Key(session)).Exists(); }, "A move from the old group state displaced the original result");
  discard("Discarding the move did not settle");
  UiTest reopened(app, options);
  auto reopened_group = reopened.Find(membership);
  Wait(reopened, [&] { return reopened_group.Exists() && reopened_group.Find(UiSelector::Key(session)).Exists() &&
      NavigationGroupLabel(reopened, "Shipped releases").Exists(); }, "Independent group edits or the winning move did not survive reopening");
}

void VerifyReleaseSkill(const File& root, bool selected_by_user) {
  using namespace agentkit_preview;
  const auto workspace = root.Child("project");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create a Skill acceptance workspace");
  const auto output = root.Child("exports").Child("Presentation.pptx");
  const std::string report = "Release deck: Verified settings\nAll 7 tests passed. Settings were checked in the workspace.";
  const std::string title = "Release deck: Verified settings";
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  auto start = [&](auto started, auto, auto) -> Task<void> {
    runtime = LiveTake(std::move(started));
    tasks = UseApplicationTaskScope();
    co_return;
  };
  const Application app{App, {.application_hooks = {MakeRunSettingsTestInstaller(
      root.Child("sessions.sqlite3"), workspace, {}, start)}}};
  const UiTestOptions options{.viewport = {1120.0F, 920.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()};
  const auto close = [&](UiTest& preview) {
    bool closed = false;
    tasks->Launch([&]() -> Task<void> {
      LiveTake(co_await runtime->CloseAsync());
      closed = true;
    });
    Wait(preview, [&] { return closed; }, "Preview could not close while waiting for an approval");
  };
  const auto snapshot = [&](UiTest& preview) {
    Wait(preview, [&] { return tasks && runtime; }, "Skill runtime did not start");
    std::shared_ptr<const kit::SessionSnapshot> data;
    tasks->Launch([&]() -> Task<void> {
      const auto sessions = LiveTake(co_await runtime->Sessions().ListAsync({.agent = GeneralAgent}, {}));
      const auto found = std::ranges::find(sessions.sessions, title, &kit::SessionSummary::title);
      if (found == sessions.sessions.end()) co_return;
      auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(found->id));
      data = chat->Snapshot();
    });
    Wait(preview, [&] { return bool(data); }, "Skill session snapshot was not available");
    return data;
  };
  const auto approval = [](const kit::SessionSnapshot& snapshot, std::string_view expected) {
    const auto found = std::ranges::find_if(snapshot.interactions, [&](const auto& item) {
      if (item.state != kit::InteractionState::Pending) return false;
      if (const auto* tool = std::get_if<kit::ToolApproval>(&item.body)) return tool->preview.title == expected;
      if (const auto* operation = std::get_if<kit::OperationApproval>(&item.body)) return operation->preview.title == expected;
      return false;
    });
    if (found == snapshot.interactions.end()) throw std::runtime_error("Expected Skill workflow approval is unavailable");
    return *found;
  };
  kit::RunId original;
  kit::InteractionId export_approval;
  kit::SkillRef skill;
  const auto review = [&](UiTest& preview) {
    OpenPptForm(preview, UiSelector::Key("ppt-audience"));
    auto audience = preview.Find(UiSelector::Key("ppt-audience"));
    Wait(preview, [&] { return audience.Exists(); }, "The General Skill did not open a presentation brief");
    audience.Tap();
    audience.ReplaceText("Release team");
    TapFormButton(preview, "Draft outline");
    OpenPptForm(preview, UiSelector::Key("slide-title-0"));
    auto first = preview.Find(UiSelector::Key("slide-title-0"));
    Wait(preview, [&] { return first.Exists() && first.One().value == "Verification evidence"; },
         "The model did not draft the first section of the actual template");
    first.Tap();
    first.ReplaceText("Verified settings for release");
    TapFormButton(preview, "Next slide");
    auto second = preview.Find(UiSelector::Key("slide-title-1"));
    Wait(preview, [&] { return second.Exists() && second.One().value == "Release decision"; },
         "The model did not draft the second section of the actual template");
    TapFormButton(preview, "Confirm outline");
    OpenPptForm(preview, UiSelector::Key("ppt-file_name"));
    TapFormButton(preview, "Review export");
    Wait(preview, [&] { return preview.Find(UiSelector::Text("Export PowerPoint")).Exists(); },
         "The Skill did not prepare normal export approval");
    if (output.Exists()) throw std::runtime_error("Skill exported the presentation before approval");
    const auto view = snapshot(preview);
    const auto& run = view->runs.back();
    if (run.id != original || run.active_skills.size() != 1 ||
        run.active_skills.front().trigger != (selected_by_user ? kit::SkillActivationTrigger::User : kit::SkillActivationTrigger::Model))
      throw std::runtime_error("Presentation used a different Run or activation trigger");
    const auto report_reads = std::ranges::count_if(view->tools, [](const auto& tool) {
      return tool.tool.id == ReadReport && tool.state == kit::ToolCallState::Succeeded;
    });
    if (report_reads != 1) throw std::runtime_error("The Skill did not read the report exactly once");
    skill = run.active_skills.front().skill;
    export_approval = approval(*view, "Export PowerPoint").id;
  };

  {
    UiTest preview(app, options);
    if (selected_by_user) {
      auto picker = preview.Find(UiSelector::Key("composer-skills"));
      Wait(preview, [&] { return picker.Exists(); }, "The new General draft did not offer Skills");
      picker.Tap();
      auto choice = preview.Find(UiSelector::Text("Release presentation"));
      Wait(preview, [&] { return choice.Exists(); }, "The packaged release Skill was not discoverable");
      choice.Tap();
      Wait(preview, [&] { return preview.Find(ButtonText("Skill: Release presentation")).Exists(); },
           "The chosen version was not attached to the draft");
    }
    SendNewConversation(preview, report);
    OpenPptForm(preview, UiSelector::Key("ppt-audience"));
    auto active = snapshot(preview);
    original = active->runs.back().id;
    if (std::ranges::any_of(active->interactions, [](const auto& item) {
          const auto* approval = std::get_if<kit::OperationApproval>(&item.body);
          return approval && approval->preview.title == "Activate Skill";
        })) throw std::runtime_error("An enabled Skill required an extra activation approval");
    review(preview);
    close(preview);
  }

  runtime.reset();
  tasks.reset();
  UiTest preview(app, options);
  auto row = PendingConversation(preview, title);
  Wait(preview, [&] { return row.Exists(); }, "Skill export session did not reopen");
  row.Tap();
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Export PowerPoint")).Exists(); }, "Skill export approval was lost across restart");
  auto restored = snapshot(preview);
  if (restored->runs.back().id != original || restored->runs.back().active_skills.front().skill != skill ||
      approval(*restored, "Export PowerPoint").id != export_approval || output.Exists())
    throw std::runtime_error("Restore changed the pinned Skill or export approval");
  preview.Find(ButtonText("Approve")).Tap();
  Wait(preview, [&] { return output.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Skill did not export the approved PPTX");
  const auto finished = snapshot(preview);
  if (finished->runs.back().state != kit::RunState::Succeeded)
    throw std::runtime_error("The release Skill did not settle successfully");
  auto deck = archive::ArchiveReader::Open(output);
  if (!deck.Succeeded()) throw std::runtime_error(deck.Error().message);
  if (ReadPart(deck.Value(), "ppt/slides/slide1.xml").find("Verified settings for release") == std::string::npos ||
      ReadPart(deck.Value(), "ppt/slides/slide1.xml").find("All 7 tests passed") == std::string::npos ||
      ReadPart(deck.Value(), "ppt/slides/slide2.xml").find("Release decision") == std::string::npos)
    throw std::runtime_error("The PPTX did not contain the template sections, edited title and report");
}

void ShareWorkspaceScope(UiTest& preview) {
  auto paths = preview.Find(UiSelector::Key("code-scope"));
  Wait(preview, [&] { return paths.Exists(); }, "Code scope form did not mount");
  paths.Tap();
  paths.ReplaceText("config.txt\nsettings.html");
  preview.Find(ButtonText("Share files")).Tap();
}

void SubmitWorkspaceScope(UiTest& preview) {
  ShareWorkspaceScope(preview);
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Review workspace changes")).Exists(); },
       "The code patch did not reach its approval");
}

void PrepareCodeChange(UiTest& preview, std::string title) {
  ChooseDraftAssistant(preview, "Code");
  SendNewConversation(preview, std::move(title));
  SubmitWorkspaceScope(preview);
}

Task<kit::ArtifactRef> StagePresentation(const std::shared_ptr<kit::Conversation>& chat, std::string verification) {
  auto edit = co_await LiveInteraction(chat, "Review and edit outline");
  auto outline = LiveTake(agentkit_preview::ReadPresentationOutline(LiveForm(edit).at("outline")));
  outline.slides = {{"First draft", {"Scope and ownership"}}, {"Reviewed decisions", {"Confirm the implementation"}},
      {"Release notes", {std::move(verification)}}};
  const auto confirmed = agentkit_preview::WritePresentationOutline(outline);
  LiveTake(co_await chat->SubmitAsync(kit::NewCommandId(), {edit.id, edit.version, confirmed}));
  co_await LiveRunCompleted(chat);
  const auto snapshot = chat->Snapshot();
  if (!snapshot || snapshot->artifacts.empty()) throw std::runtime_error("The staged presentation was not published");
  const auto artifact = snapshot->artifacts.back();
  const auto preview = LiveTake(co_await chat->PreviewArtifactAsync(artifact));
  if (!preview.structured || LiveTake(agentkit_preview::ReadPresentationOutline(*preview.structured)).slides.size() != outline.slides.size())
    throw std::runtime_error("The staged deck lost its confirmed outline");
  co_return artifact;
}

Task<kit::InteractionSnapshot> StageReviewPresentation(const std::shared_ptr<kit::Conversation>& chat, std::string filename,
    std::string verification = "Share verification evidence") {
  const auto artifact = co_await StagePresentation(chat, std::move(verification));
  const kit::ArtifactAction request{artifact, std::string(agentkit_preview::ExportStagedPresentation), kit::JsonValue{std::move(filename)}};
  LiveTake(co_await chat->DispatchArtifactActionAsync(kit::NewCommandId(), request));
  co_return co_await LiveInteraction(chat, "Export PowerPoint");
}

constexpr auto MarkdownFirstDelta = "## Streamed heading\r\n\r\nThe model is streaming";
constexpr auto MarkdownReportUrl = "https://example.test/report?part=2#verified";
constexpr auto MarkdownSelectionWord = "\xe6\x96\xb9\xe6\xa1\x88\xf0\x9f\x98\x80";
constexpr auto MarkdownSecondDelta = " another delta\n\n**\xe6\x96\xb9\xe6\xa1\x88\xf0\x9f\x98\x80** "
    "[\xe6\x96\xb9\xe6\xa1\x88\xf0\x9f\x98\x80](https://example.test/unselected) &amp;\n\n```cpp\nconst int ready = 1;\n```\n\n"
    "Run `check()` before publishing.\n\n"
    "| Check | Result |\n| --- | --- |\n| Render | Pass |\n\n"
    "[Verification report](https://example.test/report?part=2#verified)\n\n[Local path](file:///report.txt)\n";

class ComposerStream final : public kit::ModelTurnStream {
public:
  ComposerStream(std::shared_ptr<std::atomic<int>> released, std::stop_token stop, std::string tail, bool routing)
      : released_(std::move(released)), stop_(stop), tail_(std::move(tail)), routing_(routing) {}

  kit::Async<std::optional<kit::ModelEvent>> ReadAsync() override {
    using Result = kit::AgentResult<std::optional<kit::ModelEvent>>;
    const auto next = next_++;
    if (routing_) {
      switch (next) {
        case 0: co_return Result::Success(kit::ModelTextDelta{R"({"internal":"route"})", false});
        case 1: co_return Result::Success(kit::ModelStructuredOutput{kit::JsonValue{kit::JsonValue::Object{
            {"route", kit::JsonValue{std::string("answer")}}}}});
        case 2: co_return Result::Success(kit::ModelFinished{kit::ModelFinishReason::Completed, {}});
        default: co_return Result::Success(std::nullopt);
      }
    }
    switch (next) {
      case 0: co_return Result::Success(kit::ModelTextDelta{MarkdownFirstDelta});
      case 1:
        while (released_->load() == 0 && !stop_.stop_requested()) co_await Delay(10ms);
        if (stop_.stop_requested()) co_return Result::Success(std::nullopt);
        co_return Result::Success(kit::ModelTextDelta{MarkdownSecondDelta + tail_});
      case 2:
        while (released_->load() < 2 && !stop_.stop_requested()) co_await Delay(10ms);
        if (stop_.stop_requested()) co_return Result::Success(std::nullopt);
        co_return Result::Success(kit::ModelFinished{kit::ModelFinishReason::Completed, {}});
      default: co_return Result::Success(std::nullopt);
    }
  }

  kit::Async<kit::ModelStopOutcome> StopAsync() override {
    co_return kit::AgentResult<kit::ModelStopOutcome>::Success(kit::ModelStopOutcome::LocalStopped);
  }

private:
  std::shared_ptr<std::atomic<int>> released_;
  std::stop_token stop_;
  std::string tail_;
  bool routing_;
  int next_ = 0;
};

class ComposerModel final : public kit::ModelProvider {
public:
  explicit ComposerModel(std::shared_ptr<std::atomic<int>> released, std::shared_ptr<std::vector<std::string>> passages = {},
                         std::string tail = {})
      : released_(std::move(released)), passages_(std::move(passages)), tail_(std::move(tail)) {}

  kit::ModelCapabilities Capabilities() const override { return {.text_stream = true, .structured_output = true}; }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    if (passages_) {
      for (const auto& item : request.items) {
        const auto* context = std::get_if<kit::ModelContent>(&item);
        const auto* text = context ? std::get_if<std::string>(&context->body) : nullptr;
        if (text && text->starts_with("Selected passage:\n")) passages_->push_back(*text);
      }
    }
    co_return kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>::Success(
        std::make_unique<ComposerStream>(released_, request.stop, tail_, request.output_schema.has_value()));
  }

private:
  std::shared_ptr<std::atomic<int>> released_;
  std::shared_ptr<std::vector<std::string>> passages_;
  std::string tail_;
};

void VerifyComposerIme(const File& root) {
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the IME workspace");
  const auto released = std::make_shared<std::atomic<int>>(0);
  kit::ModelRegistration model{{{"composer-stream"}, 1}, {"compatible", "Google/GEMINI-2.5-Pro", "script", {}},
      std::make_shared<ComposerModel>(released)};
  const Application application{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), workspace, {std::move(model)},
          [](auto started, auto, auto) -> Task<void> {
            LiveTake(std::move(started));
            co_return;
          })}}};
  UiTest ui(application, {.viewport = {1120.0F, 820.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  auto send = ui.Find(ButtonText("Send"));
  auto stop = ui.Find(UiSelector::Key("agent-chat-stop"));
  auto first = ui.Find(UiSelector::Key("new-conversation-composer"));
  auto composer = ui.Find(UiSelector::Key("composer"));
  auto send_mode = ui.Find(UiSelector::Key("send-mode"));
  const std::string chinese = "\xe4\xbd\xa0\xe5\xa5\xbd";
  const std::string prefix = "A\xf0\x9f\x98\x80";
  auto edit = [&](TextInputCommand command) {
    const auto active = ui.ActiveTextInput();
    if (!active || ui.SendTextInput({active->session_id, {std::move(command)}}).result_code != TextInputResultCode::Ok)
      throw std::runtime_error("The composer did not accept an IME command");
    ui.Pump();
  };
  Wait(ui, [&] { return first.Exists(); }, "New conversation composer did not mount");
  const auto composer_model_icon = ui.Find(UiSelector::Key("run-model-icon"));
  Wait(ui, [&] { return composer_model_icon.Exists() && composer_model_icon.One().in_viewport; },
       "The selected model icon was missing from the new conversation composer");
  ui.SetWindowMetrics({.viewport = {520.0F, 650.0F}});
  Wait(ui, [&] { return ui.Find(UiSelector::Key("open-navigation")).Exists(); }, "The compact layout did not mount");
  const auto menu_items = [&](const char* label) {
    return ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label(label)));
  };
  const auto check_anchor = [&](const char* key, const char* item_label) {
    const auto trigger = ui.Find(UiSelector::Key(key));
    Wait(ui, [&] { return trigger.Exists() && trigger.One().in_viewport; }, "The composer setting did not mount");
    ClickPreviewMouse(ui, trigger.One().visible_bounds);
    const auto item = menu_items(item_label);
    Wait(ui, [&] { return item.Exists() && !item.One().offscreen; }, item_label);
    if (item.One().bounds.y >= trigger.One().bounds.y)
      throw std::runtime_error("The setting menu did not open above its control");
    ui.PressKey(Key::Escape);
    Wait(ui, [&] { return !item.Exists(); }, "Escape did not dismiss the setting menu");
    ui.Pump(250ms);
  };
  check_anchor("run-model", "Google/GEMINI-2.5-Pro");
  Wait(ui, [&] {
    const auto badge = ui.Find(UiSelector::Key("run-permissions"));
    return badge.Exists() && badge.One().in_viewport;
  }, "The permission indicator did not mount");
  FocusPreviewEditor(ui, first, "The first composer did not receive focus");
  first.ReplaceText("Stream review");
  ui.PressKey(Key::Enter, {.shift = true});
  if (first.One().value != "Stream review\n") throw std::runtime_error("Shift+Enter did not insert a new line");
  edit({.kind = TextInputCommandKind::UpdateComposition, .text = "nihao"});
  if (send.One().enabled || composer.Exists()) throw std::runtime_error("The first message can send provisional IME text");
  ui.PressKey(Key::Enter);
  if (composer.Exists()) throw std::runtime_error("Enter sent provisional IME text");
  edit({.kind = TextInputCommandKind::CommitText, .text = chinese});
  if (first.One().value != "Stream review\n" + chinese) throw std::runtime_error("The first composer lost committed text");
  Wait(ui, [&] { return send.One().enabled; }, "The committed first message cannot be sent");
  ui.PressKey(Key::Enter);
  Wait(ui, [&] { return composer.Exists() && stop.Exists() && !send.Exists() && !send_mode.Exists() &&
       ShowsText(ui, "The model is streaming"); },
       "The first model delta did not appear");
  if (!composer_model_icon.Exists() || !composer_model_icon.One().in_viewport)
    throw std::runtime_error("The selected model icon was missing from the active conversation composer");
  const auto user_bubble = ui.Find(UiSelector::Key("chat-user-bubble"));
  const auto user_avatar = ui.Find(UiSelector::Key("chat-user-avatar"));
  const auto agent_avatar = ui.Find(UiSelector::Key("chat-agent-avatar"));
  const auto model_avatar = ui.Find(UiSelector::Key("chat-model-avatar"));
  if (!user_avatar.Exists() || !agent_avatar.Exists() ||
      ui.Find(UiSelector::AllOf(UiSelector::Type<Text>(), UiSelector::Text("You"))).Exists() ||
      ui.Find(UiSelector::AllOf(UiSelector::Type<Text>(), UiSelector::Text("Assistant"))).Exists() ||
      ui.Find(UiSelector::AllOf(UiSelector::Type<Text>(), UiSelector::Text("General assistant"))).Exists())
    throw std::runtime_error("Chat identities should appear as avatars");
  if (!model_avatar.Exists()) throw std::runtime_error("The gateway model family did not supply an avatar");
  if (user_bubble.One().bounds.width >= 180.0F ||
      user_bubble.One().bounds.x + user_bubble.One().bounds.width >= user_avatar.One().bounds.x)
    throw std::runtime_error("A short outgoing message did not fit its text beside the right avatar");
  const auto stop_slot = stop.One().bounds;
  const auto options = ui.Find(UiSelector::Key("run-model"));
  const auto original_options = options.One().bounds;
  const auto same_box = [](Rect left, Rect right) {
    return std::abs(left.x - right.x) < 1.0F && std::abs(left.y - right.y) < 1.0F &&
        std::abs(left.width - right.width) < 1.0F && std::abs(left.height - right.height) < 1.0F;
  };
  FocusPreviewEditor(ui, composer, "The running composer did not receive focus");
  composer.ReplaceText("Draft follow-up");
  Wait(ui, [&] { return send.Exists() && send_mode.Exists() && stop.Exists(); }, "Draft actions did not appear");
  const auto original_send = send.One().bounds;
  const auto position = [](Rect bounds) {
    return std::to_string(bounds.x) + ", " + std::to_string(bounds.y) + " (" +
        std::to_string(bounds.width) + " × " + std::to_string(bounds.height) + ")";
  };
  if (!same_box(stop_slot, original_send) || !same_box(original_options, options.One().bounds))
    throw std::runtime_error("Typing a follow-up moved the toolbar. Primary action: " + position(stop_slot) + " to " +
        position(original_send) + "; model: " + position(original_options) + " to " + position(options.One().bounds));
  const auto mode = [&](const char* label, const char* send_label) {
    ClickPreviewMouse(ui, send_mode.One().visible_bounds);
    auto item = ui.Find(UiSelector::Text(label));
    Wait(ui, [&] { return item.Exists() && item.One().in_viewport && item.One().enabled; }, "Send mode did not open");
    item.Tap({.device_kind = PointerDeviceKind::Mouse});
    auto button = ui.Find(ButtonText(send_label));
    Wait(ui, [&] { return button.Exists() && button.One().in_viewport && !item.Exists(); }, "Send mode did not change");
    if (!same_box(original_send, button.One().bounds) || !same_box(original_options, options.One().bounds))
      throw std::runtime_error("Changing send mode moved the compact toolbar");
  };
  mode("Queue", "Queue message");
  mode("Send now", "Send");
  FocusPreviewEditor(ui, composer, "The running composer did not receive focus");
  composer.ReplaceText("One\nTwo\nThree\nFour");
  check_anchor("run-model", "Local demo model");
  if (!ShowsText(ui, "Streamed heading") || ShowsText(ui, MarkdownFirstDelta) ||
      ui.Find(UiSelector::Key("markdown-source-toggle")).Exists()) {
    throw std::runtime_error("The unfinished reply did not render its heading or exposed source selection");
  }
  if (ShowsText(ui, R"({"internal":"route"})"))
    throw std::runtime_error("A model payload marked for the host appeared in the conversation");

  FocusPreviewEditor(ui, composer, "The composer did not recover focus after closing the menu");
  composer.ReplaceText(prefix + "B");
  composer.SetSelection({3, 3});
  edit({.kind = TextInputCommandKind::UpdateComposition, .selection_after = TextSelection{5, 4}, .text = "ni"});
  const auto composing = ui.ActiveTextInput();
  if (!composing || composing->composition != TextRange{3, 5} || composing->selection != TextSelection{5, 4})
    throw std::runtime_error("The composer did not retain the UTF-16 composition and selection");
  if (send.One().enabled) throw std::runtime_error("Active Run allows provisional text to be sent");
  const auto before_delta = PreviewShellCompositionCountForTest();
  released->store(1);
  Wait(ui, [&] { return ShowsText(ui, "The model is streaming another delta"); }, "The gated model delta did not render");
  if (PreviewShellCompositionCountForTest() != before_delta)
    throw std::runtime_error("A text delta with unchanged navigation recomposed the workbench");
  if (!ShowsText(ui, "Render") || !ShowsText(ui, "Pass") || ShowsText(ui, "```text"))
    throw std::runtime_error("The streaming Markdown did not render the table and code as formatted content");
  const auto streamed = ui.ActiveTextInput();
  if (!streamed || streamed->session_id != composing->session_id || streamed->composition != composing->composition ||
      streamed->selection != composing->selection || !composer.One().focused || composer.One().value != prefix + "niB")
    throw std::runtime_error("A streaming update changed the draft, selection or focus");

  edit({.kind = TextInputCommandKind::UpdateComposition, .text = "nihao"});
  released->store(2);
  Wait(ui, [&] { return !stop.Exists() && !send_mode.Exists() && ShowsText(ui, "The model is streaming another delta"); },
       "The Run did not finish while composing");
  if (!same_box(original_send, send.One().bounds) || !same_box(original_options, options.One().bounds))
    throw std::runtime_error("Finishing the Run moved the compact toolbar");
  const auto finished = ui.ActiveTextInput();
  if (!finished || finished->session_id != composing->session_id || finished->composition != TextRange{3, 8} ||
      finished->selection != TextSelection{8, 8} || !composer.One().focused || send.One().enabled)
    throw std::runtime_error("Ending the Run changed or allowed submission of the active composition");
  edit({.kind = TextInputCommandKind::CancelComposition});
  if (composer.One().value != prefix + "B" || ui.ActiveTextInput()->selection != TextSelection{3, 3})
    throw std::runtime_error("Cancel after streaming did not restore the original draft and caret");
  edit({.kind = TextInputCommandKind::UpdateComposition, .text = "nihao"});
  edit({.kind = TextInputCommandKind::CommitText, .text = chinese});
  if (composer.One().value != prefix + chinese + "B" || !send.One().enabled)
    throw std::runtime_error("The committed Chinese draft is not ready to send");
  ClickPreviewMouse(ui, options.One().visible_bounds);
  const auto demo = menu_items("Local demo model");
  Wait(ui, [&] { return demo.Exists() && !demo.One().offscreen; }, "The model menu did not show the demo model");
  demo.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Wait(ui, [&] { return !demo.Exists() && !composer_model_icon.Exists(); },
       "Selecting the demo model did not dismiss the menu and clear the composer brand");
  if (!model_avatar.Exists()) throw std::runtime_error("Changing the composer model replaced the reply's original avatar");
  FocusPreviewEditor(ui, composer, "Model selection did not leave an editable composer");
  ui.PressKey(Key::Enter);
  Wait(ui, [&] { return ShowsText(ui, prefix + chinese + "B") && composer.One().value == ""; },
       "Sending did not publish or clear the committed Chinese draft");
  const auto title = ui.Find(UiSelector::Key("agent-chat-heading"));
  const auto history = ui.Find(UiSelector::Key("agent-chat-history"));
  const auto box = ui.Find(UiSelector::Key("agent-chat-composer"));
  const auto area = ui.Find(UiSelector::Key("preview-content"));
  const auto aligned = [&] {
    const auto lane = box.One().bounds;
    const auto surface = area.One().bounds;
    const auto transcript = history.One().bounds;
    return title.One().in_viewport && box.One().in_viewport && history.One().in_viewport &&
        std::abs(lane.x - transcript.x) < 1.0F &&
        std::abs(lane.width - transcript.width) < 1.0F &&
        std::abs(lane.x + lane.width * 0.5F - surface.x - surface.width * 0.5F) < 2.0F &&
        box.One().visible_bounds.width >= lane.width - 1.0F;
  };
  Wait(ui, aligned, "Conversation transcript and composer did not share a centered column");
  ui.SetWindowMetrics({.viewport = {1700.0F, 900.0F}});
  Wait(ui, [&] { return aligned() && box.One().bounds.width >= 760.0F && box.One().bounds.width <= 840.0F; },
       "The conversation did not center at the editorial lane width on a wide window");
  Wait(ui, [&] { return agent_avatar.All().size() == 2 && model_avatar.All().size() == 1; },
       "Historical and unidentified model replies did not retain their respective avatars");
  ui.SetWindowMetrics({.viewport = {520.0F, 550.0F}});
  Wait(ui, aligned, "The compact conversation column did not fit the window");
}

void VerifyMarkdownImageTransport(std::string origin) {
  std::exception_ptr failure;
  bool finished = false;
  Application application{[]() -> View { return Text("Preview Markdown image transport"); },
      {.application_hooks = {[&](ApplicationContext&) {
        const auto host = UseApplication();
        UseApplicationTaskScope().Launch([&, host]() -> Task<void> {
          try {
            const auto loader = agentkit_preview::MakePreviewImageLoader();
            const auto asset = co_await loader->load({.destination = origin + "/diagram.png"});
            if (!asset.HasValue() || asset.PixelWidth() != 32 || asset.PixelHeight() != 20)
              throw std::runtime_error("The native image loader did not retrieve the PNG");
            for (const auto& destination : {origin + "/missing.png", origin + "/damaged.png", std::string("file:///private.png")}) {
              const auto refused = co_await loader->load({.destination = destination});
              if (refused.HasValue()) throw std::runtime_error("The native image loader accepted an invalid image");
            }
            finished = true;
          } catch (...) { failure = std::current_exception(); }
          host.Quit();
        });
      }}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!finished) throw std::runtime_error("The native image transport test did not finish");
}

void VerifyMarkdownSource(const File& root, ImageAsset image = {}) {
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the Markdown test workspace");
  const auto released = std::make_shared<std::atomic<int>>(1);
  const auto passages = std::make_shared<std::vector<std::string>>();
  const bool verify_images = image.HasValue();
  const auto image_gate = std::make_shared<std::atomic<bool>>(false);
  const auto image_requests = std::make_shared<std::vector<std::string>>();
  const std::string image_tail = verify_images ?
      "\n![Delayed diagram](https://image.test/diagram.png)\n\n![Missing diagram](https://image.test/missing.png)\n\n"
      "![Damaged diagram](https://image.test/damaged.png)\n\n![Local diagram](file:///private.png)\n\n"
      "Before ![Inline icon](https://image.test/inline.png) after.\n\n**Following text**\n" : "";
  kit::ModelRegistration model{{{"composer-stream"}, 1}, {"preview", "composer-stream", "script", {}},
      std::make_shared<ComposerModel>(released, passages, image_tail)};
  const auto allowed = std::make_shared<bool>(true);
  const auto visits = std::make_shared<std::vector<kit::AgentChatLink>>();
  const auto preview_links = agentkit_preview::MakePreviewLinkHandler();
  auto links = std::make_shared<kit::AgentChatLinkHandler>(kit::AgentChatLinkHandler{
      .allows = [allowed, preview_links](const kit::AgentChatLink& link) {
        return *allowed && (preview_links ? preview_links->allows(link) : link.destination == MarkdownReportUrl);
      },
      .open = [visits](const kit::AgentChatLink& link) {
        visits->push_back(link);
        using Result = kit::AgentResult<void>;
        if (visits->size() == 1) return Result::Failure({kit::ErrorCode::InvalidState, "Browser unavailable"});
        return Result::Success();
      }});
  const auto database = root.Child("sessions.sqlite3");
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  const Application application{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(database, workspace, {std::move(model)},
          [&](auto started, auto, auto) -> Task<void> {
            runtime = LiveTake(std::move(started));
            tasks = UseApplicationTaskScope();
            co_return;
          }),
      [links, image, image_gate, image_requests](ApplicationContext& context) {
        context.Provide(links);
        if (image.HasValue()) context.Provide(std::make_shared<kit::AgentChatImageLoader>(
            [image, image_gate, image_requests](kit::AgentChatImage request) -> Task<ImageAsset> {
              image_requests->push_back(request.destination);
              if (request.destination == "https://image.test/inline.png") co_return image;
              if (request.destination == "https://image.test/diagram.png") {
                while (!image_gate->load()) co_await Delay(10ms);
                co_return image;
              }
              co_return ImageAsset{};
            }));
      }}}};
  const float initial_height = verify_images ? 1230.0F : 850.0F;
  UiTest ui(application, {.viewport = {1080.0F, initial_height}, .resource_provider = std::make_shared<PreviewTestResources>()});
  SendNewConversation(ui, "Review the formatted report");
  auto report = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Link),
      UiSemanticSelector::Label("Verification report")));
  Wait(ui, [&] { return ShowsText(ui, "Verification report"); }, "The unfinished report did not render");
  if (report.Exists()) throw std::runtime_error("A streaming link was interactive before the message settled");
  const auto image_semantics = [&](std::string label) {
    return ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Image),
        UiSemanticSelector::Label(std::move(label))));
  };
  if (verify_images) {
    Wait(ui, [&] { return ShowsText(ui, "Delayed diagram"); }, "The streaming image's alternative text was missing");
    if (!image_requests->empty() || image_semantics("Delayed diagram").Exists())
      throw std::runtime_error("A streaming image was loaded");
  }
  released->store(2);
  const std::string original = std::string(MarkdownFirstDelta) + MarkdownSecondDelta + image_tail;
  const std::string excerpt = std::string(MarkdownSelectionWord) + " &";
  const auto rendered = std::string(MarkdownSelectionWord) + " " + excerpt;
  auto paragraph = ui.Find(UiSelector::Key("agent-chat-history")).Find(UiSelector::Text(rendered));
  Wait(ui, [&] { return paragraph.Count() == 1 && paragraph.One().in_viewport && report.Exists(); },
      "The completed formatted reply did not render");
  const auto code = ui.Find(UiSelector::Key("markdown-code-block"));
  Wait(ui, [&] { return code.Exists() && code.Find(UiSelector::Text("C++")).Exists() &&
      code.Find(UiSelector::Key("markdown-copy-code")).Exists(); },
      "The readonly code block did not show its language and copy action");
  auto remove = ui.Find(ButtonText("Remove quote"));
  if (verify_images) {
    Wait(ui, [&] {
      return std::ranges::find(*image_requests, "https://image.test/diagram.png") != image_requests->end();
    }, "The completed message did not start loading its image");
    auto following = ui.Find(UiSelector::Text("Following text"));
    Wait(ui, [&] { return following.Exists() && following.One().in_viewport; }, "The text below the image was unavailable");
    const auto bounds = following.One().bounds;
    ui.TapAt({bounds.x + 1.0F, bounds.y + bounds.height / 2}, {.device_kind = PointerDeviceKind::Mouse});
    ui.PressKey(Key::Home);
    for (int step = 0; step < 13; ++step) ui.PressKey(Key::ArrowRight, {.shift = true});
    Wait(ui, [&] { return ui.Find(ButtonText("Quote")).Exists(); }, "The image prevented selecting the text below it");
    image_gate->store(true);
    Wait(ui, [&] {
      return image_semantics("Delayed diagram").Exists() && image_semantics("Inline icon").Exists() &&
          ui.Find(UiSelector::Type<Image>()).Count() >= 2 && !ShowsText(ui, "Delayed diagram");
    }, "A valid Markdown image did not replace its fallback or render beside its paragraph");
    for (const auto* alt : {"Missing diagram", "Damaged diagram", "Local diagram"}) {
      if (!ShowsText(ui, alt) || image_semantics(alt).Exists())
        throw std::runtime_error("An unavailable Markdown image lost its alternative text");
    }
    ui.PressKey(Key::ArrowRight, {.shift = true});
    TapFormButton(ui, "Quote");
    Wait(ui, [&] { return remove.Exists() && ui.Find(UiSelector::Text("Following text")).Count() == 2; },
        "Loading an image changed the focused Markdown selection");
    remove.Tap();
  }
  if (!report.Exists() || ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Link),
          UiSemanticSelector::Label("Local path"))).Exists()) {
    throw std::runtime_error("The formatted reply did not distinguish allowed and refused destinations");
  }
  *allowed = false;
  report.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Wait(ui, [&] { return ShowsText(ui, "This link is unavailable"); }, "Activation did not recheck link policy");
  if (!visits->empty()) throw std::runtime_error("A link revoked before activation still reached the host");
  *allowed = true;
  ui.SetWindowMetrics({.viewport = {1080.0F, initial_height + 15.0F}});
  Wait(ui, [&] { return report.Exists(); }, "An allowed destination did not regain link semantics");
  report.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Wait(ui, [&] { return ShowsText(ui, "Browser unavailable"); }, "The browser failure was not shown beside the message");
  report.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Wait(ui, [&] { return !ShowsText(ui, "Browser unavailable"); }, "Successful retry did not clear the browser failure");
  if (visits->size() != 2 || visits->front().destination != MarkdownReportUrl ||
      visits->back().destination != MarkdownReportUrl || visits->front().message != visits->back().message ||
      visits->front().block != visits->back().block) {
    throw std::runtime_error("The host did not receive the exact destination and stable message block once per activation");
  }
  const auto whole = paragraph.One().bounds;
  const auto midline = whole.y + whole.height / 2;
  ui.Drag({whole.x + whole.width - 1.0F, midline}, {whole.x + 1.0F, midline},
      {.segments = 1, .pointer = {.device_kind = PointerDeviceKind::Mouse}});
  const auto toolbar = ui.Find(UiSelector::Key("message-selection-actions"));
  Wait(ui, [&] {
    if (toolbar.Count() != 1 || !toolbar.One().in_viewport) return false;
    const auto popup = toolbar.One().bounds;
    return popup.x <= whole.x + 8.0F && popup.x + popup.width > whole.x &&
        (std::abs(popup.y + popup.height - midline) < 32.0F || std::abs(popup.y - midline) < 32.0F) &&
        paragraph.One().bounds == whole;
  }, "The Markdown action popup did not follow the active selection endpoint");
  TapFormButton(ui, "Quote");
  Wait(ui, [&] { return remove.Exists() && ui.Find(UiSelector::Text(rendered)).Count() == 2; },
      "Reverse drag did not quote the formatted paragraph");
  if (visits->size() != 2) throw std::runtime_error("Dragging across a link activated it");
  remove.Tap();

  const auto select_excerpt = [&] {
    const auto bounds = paragraph.One().bounds;
    ui.TapAt({bounds.x + 1.0F, bounds.y + bounds.height / 2}, {.device_kind = PointerDeviceKind::Mouse});
    ui.PressKey(Key::Home);
    for (int i = 0; i < 4; ++i) ui.PressKey(Key::ArrowRight);
    for (int i = 0; i < 5; ++i) ui.PressKey(Key::ArrowRight, {.shift = true});
  };
  select_excerpt();
  TapFormButton(ui, "Quote");
  Wait(ui, [&] { return remove.Exists() && ui.Find(UiSelector::Text(excerpt)).Exists(); },
      "The returned quote did not preserve the rendered selection");
  if (!paragraph.Exists() || MessageText(ui, original) || ui.Find(UiSelector::Key("markdown-source-toggle")).Exists())
    throw std::runtime_error("Selecting the formatted text exposed the raw Markdown");

  select_excerpt();
  TapFormButton(ui, "Side chat");
  auto pane = ui.Find(UiSelector::Key("side-chat-pane"));
  auto question = pane.Find(UiSelector::Key("side-chat-question"));
  Wait(ui, [&] { return question.Exists() && question.One().focused && ui.ActiveTextInput() &&
      pane.Find(UiSelector::Text(excerpt)).Exists(); }, "Side chat did not show the rendered selection and focus the question");
  question.ReplaceText("Explain this selection");
  pane.Find(UiSelector::Key("chat-send/Send")).Tap();
  Wait(ui, [&] { return passages->size() >= 2; }, "The side-chat model did not receive the original source fragments");
  if (*passages != std::vector{std::string("Selected passage:\n") + MarkdownSelectionWord, std::string("Selected passage:\n &amp;")})
    throw std::runtime_error("The side chat sent unselected markup or expanded a rendered fragment");
  const auto link = visits->front();
  const auto label_start = original.find(std::string("[") + MarkdownSelectionWord) + 1;
  const auto entity_start = original.find(" &amp;");
  const std::vector<kit::SourceSlice> expected{
      {link.message, {}, kit::SourceTextRange{link.block, label_start, label_start + std::string_view(MarkdownSelectionWord).size()}},
      {link.message, {}, kit::SourceTextRange{link.block, entity_start, entity_start + std::string_view(" &amp;").size()}},
  };
  std::optional<std::vector<kit::SourceSlice>> source_refs;
  tasks->Launch([&]() -> Task<void> {
    const auto catalog = LiveTake(co_await runtime->Sessions().ListAsync({.include_ephemeral = true}, {}));
    for (const auto& summary : catalog.sessions) {
      const auto session = LiveTake(co_await runtime->Sessions().OpenAsync(summary.id));
      const auto snapshot = session->Snapshot();
      if (snapshot && snapshot->origin && snapshot->origin->kind == kit::SessionOriginKind::SideChat)
        source_refs = snapshot->origin->side_chat_selection;
    }
  });
  Wait(ui, [&] { return source_refs.has_value(); }, "Side chat source refs were not available");
  if (*source_refs != expected) throw std::runtime_error("Side chat lost the exact Markdown source version or UTF-8 ranges");

  pane.Find(UiSelector::Key("side-chat-close")).Tap();
  auto composer = ui.Find(UiSelector::Key("composer"));
  Wait(ui, [&] { return !pane.Exists() && composer.Exists() && remove.Exists(); }, "Closing side chat lost the quoted draft");
  const auto submit_quote = [&](std::string message, const std::vector<kit::SourceSlice>& slices) {
    composer.Tap();
    composer.ReplaceText(message);
    TapFormButton(ui, "Send");
    auto stop = ui.Find(UiSelector::Key("agent-chat-stop"));
    Wait(ui, [&] { return ShowsText(ui, message) && !stop.Exists() && !remove.Exists(); }, "The cited message did not finish");
    std::optional<nlohmann::json> persisted;
    tasks->Launch([&]() -> Task<void> {
      const auto store = LiveTake(co_await agentkit_host::OpenSqliteSessionStoreAsync(database));
      const auto image = LiveTake(co_await store->LoadAsync());
      const auto row = std::ranges::find_if(image.records, [&](const auto& record) {
        return record.collection == "agentkit.session" && record.key == link.message.session.value;
      });
      if (row == image.records.end()) co_return;
      const auto* bytes = reinterpret_cast<const std::uint8_t*>(row->data.data());
      const auto values = nlohmann::json::from_cbor(bytes, bytes + row->data.size());
      const auto& input = values.at("session").at("runs").back().at("input");
      if (input.at("text") == message) persisted = input.at("context");
    });
    Wait(ui, [&] { return persisted.has_value(); }, "The quoted source refs were not committed to SQLite");
    if (persisted->size() != slices.size()) throw std::runtime_error("The submitted quote lost Markdown fragments");
    for (std::size_t index = 0; index < slices.size(); ++index) {
      const auto& expected_source = std::get<kit::MessageRef>(slices[index].source);
      const auto& expected_range = *slices[index].text_range;
      const auto& stored = persisted->at(index);
      const auto& reference = stored.at("source").at(1);
      const auto& range = stored.at("text_range");
      if (reference.at("session") != expected_source.session.value || reference.at("message") != expected_source.message.value ||
          reference.at("version") != expected_source.version || range.at("leaf").at(1) != std::get<kit::BlockId>(expected_range.leaf).value ||
          range.at("begin_utf8") != expected_range.begin_utf8 || range.at("end_utf8") != expected_range.end_utf8)
        throw std::runtime_error("The persisted quote did not reference the selected original Markdown bytes");
    }
  };
  const std::string bridge = "Verify Markdown quote";
  submit_quote(bridge, expected);

  std::shared_ptr<const kit::SessionSnapshot> transcript;
  tasks->Launch([&]() -> Task<void> {
    const auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(link.message.session));
    transcript = chat->Snapshot();
  });
  Wait(ui, [&] { return static_cast<bool>(transcript); }, "The Markdown transcript could not be read");
  const auto first_message = std::ranges::find(transcript->messages, link.message, &kit::Message::ref);
  if (first_message == transcript->messages.end() || transcript->messages.end() - first_message != 3)
    throw std::runtime_error("The Markdown range fixture did not contain both replies and the intervening messages");
  const auto& middle = *std::next(first_message);
  const auto& last = *std::next(first_message, 2);
  const auto& last_block = last.blocks.front();
  const auto later_line = std::string("The model is streaming another delta");
  const std::string later_prefix = "The model";
  auto earlier_text = ui.Find(UiSelector::Key(link.message.message.value)).Find(UiSelector::Text(rendered));
  auto later_text = ui.Find(UiSelector::Key(last.ref.message.value)).Find(UiSelector::Text(later_line));
  ui.SetWindowMetrics({.viewport = {1080.0F, verify_images ? 2550.0F : 1750.0F}});
  Wait(ui, [&] { return earlier_text.Exists() && earlier_text.One().in_viewport && later_text.Exists() && later_text.One().in_viewport; },
      "Both Markdown range endpoints did not become visible");
  const auto select_endpoint = [&](const UiNodeQuery& text, int start, int length) {
    const auto bounds = text.One().bounds;
    ui.TapAt({bounds.x + 1.0F, bounds.y + bounds.height / 2}, {.device_kind = PointerDeviceKind::Mouse});
    ui.PressKey(Key::Home);
    for (int step = 0; step < start; ++step) ui.PressKey(Key::ArrowRight);
    for (int step = 0; step < length; ++step) ui.PressKey(Key::ArrowRight, {.shift = true});
  };
  auto extended = expected;
  std::vector<std::string> model_passages{MarkdownSelectionWord, " &amp;"};
  const auto add_source = [&](const kit::MessageRef& message, const kit::BlockId& block, std::string_view text) {
    const auto start = original.find(text);
    if (start == std::string::npos) throw std::runtime_error("A Markdown range fixture fragment was missing");
    extended.push_back({message, {}, kit::SourceTextRange{block, start, start + text.size()}});
    model_passages.emplace_back(text);
  };
  for (const auto* part : {"const int ready = 1;\n", "Run ", "check()", " before publishing.",
                           "Check", "Result", "Render", "Pass", "Verification report", "Local path"})
    add_source(link.message, link.block, part);
  if (verify_images) {
    for (const auto* part : {"Delayed diagram", "Missing diagram", "Damaged diagram", "Local diagram", "Before ",
                             "Inline icon", " after.", "Following text"})
      add_source(link.message, link.block, part);
  }
  extended.push_back({middle.ref, {}, kit::SourceTextRange{middle.blocks.front().id, 0, bridge.size()}});
  model_passages.push_back(bridge);
  add_source(last.ref, last_block.id, "Streamed heading");
  add_source(last.ref, last_block.id, later_prefix);
  for (auto& part : model_passages) part.insert(0, "Selected passage:\n");
  auto earlier_excerpt = excerpt + "\nconst int ready = 1;\n\nRun check() before publishing.\nCheck\nResult\nRender\nPass\nVerification report\nLocal path";
  if (verify_images) earlier_excerpt +=
      "\nDelayed diagram\nMissing diagram\nDamaged diagram\nLocal diagram\nBefore Inline icon after.\nFollowing text";
  const auto later_excerpt = "Streamed heading\n" + later_prefix;
  const auto range_quote = earlier_excerpt + '\n' + bridge + '\n' + later_excerpt;
  for (const bool reverse : {false, true}) {
    if (reverse) select_endpoint(later_text, 0, static_cast<int>(later_prefix.size()));
    else select_endpoint(earlier_text, 4, 5);
    TapFormButton(ui, "Extend selection");
    Wait(ui, [&] { return ShowsText(ui, "Select the other end of the range") && !ui.Find(ButtonText("Quote")).Exists(); },
        "Starting from a split Markdown selection did not retain its endpoint");
    if (reverse) select_endpoint(earlier_text, 4, 5);
    else select_endpoint(later_text, 0, static_cast<int>(later_prefix.size()));
    TapFormButton(ui, "Side chat");
    const auto sources = pane.Find(UiSelector::Key("side-chat-source"));
    Wait(ui, [&] { return sources.Exists() && sources.Find(UiSelector::Text("3 selected passages")).Exists() &&
        sources.Find(UiSelector::Text(earlier_excerpt)).Exists() &&
        sources.Find(UiSelector::Text(bridge)).Exists() &&
        sources.Find(UiSelector::Text(later_excerpt)).Exists(); }, "Side chat did not show only the rendered passages in the extended range");
    if (!reverse) {
      passages->clear();
      Wait(ui, [&] { return question.Exists() && question.One().focused && ui.ActiveTextInput(); },
          "The extended selection did not focus its side chat question");
      question.ReplaceText("Explain the Markdown range");
      pane.Find(UiSelector::Key("chat-send/Send")).Tap();
      Wait(ui, [&] { return passages->size() >= model_passages.size(); }, "The side chat did not receive all Markdown fragments");
      if (*passages != model_passages) throw std::runtime_error("The extended side chat sent incorrect source fragments");
      source_refs.reset();
      tasks->Launch([&]() -> Task<void> {
        const auto catalog = LiveTake(co_await runtime->Sessions().ListAsync({.include_ephemeral = true}, {}));
        for (const auto& row : catalog.sessions) {
          const auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(row.id));
          const auto snapshot = chat->Snapshot();
          if (snapshot && snapshot->origin && snapshot->origin->kind == kit::SessionOriginKind::SideChat &&
              snapshot->origin->side_chat_selection != expected) source_refs = snapshot->origin->side_chat_selection;
        }
      });
      Wait(ui, [&] { return source_refs.has_value() && pane.Find(UiSelector::Key("side-chat-composer")).Exists(); },
          "The extended side chat did not settle with source refs");
      if (*source_refs != extended) throw std::runtime_error("The extended side chat lost exact source versions or UTF-8 ranges");
    } else if (!pane.Find(UiSelector::Key("side-chat-composer")).Exists() || question.Exists()) {
      throw std::runtime_error("Reversing the range did not reopen the side chat for the same source slices");
    }
    pane.Find(UiSelector::Key("side-chat-close")).Tap();
    TapFormButton(ui, "Quote");
    Wait(ui, [&] { return remove.Exists() && ShowsText(ui, range_quote); }, "The quote did not preserve the extended rendered range");
    submit_quote(reverse ? "Use the backward Markdown range" : "Use the forward Markdown range", extended);
  }
}

void VerifyLongConversation(const File& root) {
  using namespace agentkit_preview;
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the history workspace");
  struct HistoryFixture {
    std::shared_ptr<kit::Conversation> chat;
    std::optional<TaskScope> tasks;
    kit::MessageId initial_first;
    kit::BlockId old_attachment;
    bool seeded = false;
    std::string error;
  };
  const auto fixture = std::make_shared<HistoryFixture>();
  const auto installer = MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), workspace, {},
      [fixture](auto started, std::optional<kit::WorkspaceId> registered, kit::ProjectId project) -> Task<void> {
        try {
          const auto runtime = LiveTake(std::move(started));
          if (!registered) throw std::runtime_error("The test workspace did not start");
          auto original = co_await LiveConversation(runtime, project, *registered, PptAgent, "Original review deck", "Project review\nReview the outline first");
          auto original_observer = co_await LiveObserve(original);
          auto approval = co_await StageReviewPresentation(original, "HistoryReview.pptx");
          co_await LiveApprove(original, approval);
          co_await LiveRunCompleted(original);
          const auto source = original->Snapshot();
          const auto boundary = std::ranges::find(source->messages.rbegin(), source->messages.rend(),
              kit::MessageState::Complete, &kit::Message::state);
          if (boundary == source->messages.rend()) throw std::runtime_error("The deck had no settled history boundary");
          kit::ForkSessionRequest copy{.from = {source->summary.id, boundary->ref.message, boundary->sequence},
              .options = {.agent = GeneralAgent, .project = project, .title = "Timeline acceptance"},
              .workspace = kit::WorkspaceChoice{kit::WorkspaceChoice::Kind::Existing, *registered}};
          auto created = LiveTake(co_await runtime->Sessions().ForkAsync(kit::NewCommandId(), std::move(copy)));
          fixture->chat = LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
          auto observer = co_await LiveObserve(fixture->chat);
          for (int index = 0; index < 31; ++index) {
            const auto message = "History item " + std::to_string(index);
            LiveTake(co_await fixture->chat->SendAsync(kit::NewCommandId(), {.text = message}));
            co_await LiveRunCompleted(fixture->chat);
          }
          const auto tail = fixture->chat->Snapshot();
          if (!tail->older_history || tail->messages.size() != 50) throw std::runtime_error("The preceding history did not fall outside the default projection");
          fixture->initial_first = tail->messages.front().ref.message;
          auto history = LiveTake(co_await runtime->Sessions().ReadHistoryAsync(tail->summary.id, {.page_size = 100}));
          for (const auto& message : history.messages) {
            if (message.sequence >= tail->messages.front().sequence) break;
            for (const auto& block : message.blocks) {
              if (const auto* art = std::get_if<kit::ArtifactBlock>(&block.body); art && art->artifact.id.value.starts_with("presentation:")) {
                fixture->old_attachment = block.id;
                break;
              }
            }
            if (!fixture->old_attachment.value.empty()) break;
          }
          if (fixture->old_attachment.value.empty()) throw std::runtime_error("The old deck was not inherited in history");
          fixture->tasks = UseApplicationTaskScope();
          fixture->seeded = true;
        } catch (const std::exception& failure) { fixture->error = failure.what(); }
      });
  const Application application{App, {.application_hooks = {installer}}};
  UiTest ui(application, {.viewport = {1120.0F, 820.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  try {
    Wait(ui, [&] { return fixture->seeded || !fixture->error.empty(); }, "The long history could not be prepared", 120s);
    if (!fixture->error.empty()) throw std::runtime_error(fixture->error);
    ConversationRow(ui, "Timeline acceptance").Tap({.device_kind = PointerDeviceKind::Mouse});
    auto history = ui.Find(UiSelector::Key("agent-chat-history"));
    auto editor = ui.Find(UiSelector::Key("composer"));
    Wait(ui, [&] { return history.Exists() && MessageText(ui, "History item 30").has_value(); }, "Opening history did not show the latest turn");
    const auto attachment = UiSelector::Key("artifact-review/" + fixture->old_attachment.value);
    if (ui.Find(attachment).Exists()) throw std::runtime_error("Virtual history mounted an unrequested old message");
    auto earlier = history.ScrollUntil(ButtonText("Load earlier messages"), {.step = {0.0F, -480.0F}, .maximum_steps = 36});
    earlier.Tap();
    auto boundary = history.Find(UiSelector::Key(fixture->initial_first.value));
    Wait(ui, [&] { return boundary.Exists() && boundary.One().in_viewport &&
        std::abs(boundary.One().bounds.y - history.One().bounds.y) < 3.0F;
    }, "Loading earlier messages moved the prior page boundary");
    auto opener = history.ScrollUntil(attachment, {.step = {0.0F, -310.0F}, .maximum_steps = 36})
        .Find(ReviewCard("Review artifact v1"));
    editor.Tap();
    editor.ReplaceText("Keep the unsent timeline draft");
    const auto origin = opener.One().bounds.y;
    opener.Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("presentation-slide")).Exists() &&
        std::ranges::none_of(ui.Find(UiSelector::Key("composer-add")).All(), &UiNodeInfo::participates_in_layout) &&
        std::ranges::none_of(ui.Find(UiSelector::Key("comparison-entry")).All(), &UiNodeInfo::participates_in_layout); },
        "The historical deck did not open a dedicated review");
    TapFormButton(ui, "Next slide");
    auto append = [fixture](std::string message) {
      auto done = std::make_shared<bool>(false);
      fixture->tasks->Launch([fixture, message = std::move(message), done]() -> Task<void> {
        try {
          LiveTake(co_await fixture->chat->SendAsync(kit::NewCommandId(), {.text = message}));
          co_await LiveRunCompleted(fixture->chat);
        } catch (const std::exception& failure) { fixture->error = failure.what(); }
        *done = true;
      });
      return done;
    };
    const auto hidden = append("Added while the old deck was open");
    Wait(ui, [&] { return *hidden; }, "The conversation did not advance during review");
    if (!fixture->error.empty()) throw std::runtime_error(fixture->error);
    TapFormButton(ui, "Back to conversation");
    const auto at_origin = [&] { return opener.Exists() && opener.One().in_viewport && std::abs(opener.One().bounds.y - origin) < 3.0F; };
    Wait(ui, [&] { return at_origin() && opener.Find(UiSelector::Focused(true)).Exists(); },
        "Returning from review lost scroll position or attachment focus");
    if (editor.One().value != "Keep the unsent timeline draft") throw std::runtime_error("Returning to the timeline lost its draft");
    const auto comparison_entry = UiSelector::Key("comparison-entry");
    TapControl(ui, comparison_entry, "Compare alternatives");
    const auto back = ui.Find(UiSelector::Key("comparison/" + fixture->chat->Snapshot()->summary.id.value))
        .Find(ButtonText("Back to conversation"));
    Wait(ui, [&] { return back.Exists() && back.One().in_viewport; }, "The comparison page did not open");
    if (history.One().in_viewport) throw std::runtime_error("The obscured conversation still participated in layout");
    const auto comparing = append("Added while comparing alternatives");
    Wait(ui, [&] { return *comparing; }, "The conversation did not advance during comparison");
    if (!fixture->error.empty()) throw std::runtime_error(fixture->error);
    back.Tap();
    const auto comparison_focus = ui.Find(UiSelector::AllOf(comparison_entry, UiSelector::Focused(true)));
    Wait(ui, [&] { return at_origin() && comparison_focus.Exists(); },
        "Returning from comparison lost the historical attachment position or toolbar focus");
    if (editor.One().value != "Keep the unsent timeline draft") throw std::runtime_error("Comparison replaced the source draft");
    const auto browsing = append("Added while reading earlier history");
    Wait(ui, [&] { return *browsing; }, "The model did not complete while reading earlier history");
    ui.Pump(120ms);
    if (!fixture->error.empty()) throw std::runtime_error(fixture->error);
    if (!at_origin()) throw std::runtime_error("Streaming moved the reader away from the older message");
    const auto header = ui.Find(UiSelector::Key("agent-chat-heading"));
    const auto composer_panel = ui.Find(UiSelector::Key("agent-chat-composer"));
    const auto jump = ui.Find(ButtonText("Jump to latest"));
    Wait(ui, [&] {
      if (!jump.Exists() || !jump.One().in_viewport) return false;
      const auto control = jump.One().bounds;
      const auto input = composer_panel.One().bounds;
      const auto heading = header.One().bounds;
      return heading.height <= 40.0F && control.y > heading.y + heading.height &&
          input.y - (control.y + control.height) >= 0.0F && input.y - (control.y + control.height) < 30.0F &&
          std::abs(control.x + control.width / 2.0F - input.x - input.width / 2.0F) < 2.0F;
    }, "The conversation header or floating jump position did not fit");
    jump.Tap();
    Wait(ui, [&] { return MessageText(ui, "Added while reading earlier history").has_value(); }, "The jump control did not reveal the latest turn");
    const auto following = append("A following turn\n" + std::string(1100, 'x'));
    Wait(ui, [&] { return *following; }, "The following turn did not finish");
    if (!fixture->error.empty()) throw std::runtime_error(fixture->error);
    const auto newest = fixture->chat->Snapshot()->messages.back().ref.message;
    auto last_row = history.Find(UiSelector::Key(newest.value));
    Wait(ui, [&] { return last_row.Exists() && last_row.One().in_viewport && !ui.Find(ButtonText("Jump to latest")).Exists(); },
        "A reader at the end did not follow the growing output");

    std::string markdown = "Read through the following sections.\n\n";
    for (int index = 1; index <= 24; ++index) {
      markdown += "## Reading checkpoint " + std::to_string(index) + "\n\n";
      markdown += "This paragraph wraps when one of the workbench panes is resized. "
          "The viewport should keep the reader on the same heading.\n\n";
      markdown += "```text\nfirst sample\nsecond sample\n```\n\n";
    }
    const auto long_reply = append(std::move(markdown));
    Wait(ui, [&] { return *long_reply; }, "The model did not produce the Markdown reflow fixture");
    if (!fixture->error.empty()) throw std::runtime_error(fixture->error);
    const auto checkpoint_label = UiSelector::Text("Reading checkpoint 15");
    const auto checkpoint = history.ScrollUntil(checkpoint_label, {.step = {0.0F, -220.0F}, .maximum_steps = 50});
    const auto relative_y = [&] { return checkpoint.One().bounds.y - history.One().bounds.y; };
    history.ScrollBy({0.0F, relative_y() - 5.0F});
    Wait(ui, [&] { return checkpoint.Exists() && checkpoint.One().in_viewport && std::abs(relative_y() - 5.0F) < 2.0F; },
        "The reader could not reach the middle of the long reply");
    const auto origin_y = relative_y();
    const auto handles = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::Separator)).All();
    const auto splitter = std::ranges::find_if(handles, [](const auto& handle) {
      return !handle.offscreen && handle.bounds.height > 400.0F && handle.bounds.x < 300.0F;
    });
    if (splitter == handles.end()) throw std::runtime_error("The navigation divider did not mount");
    const Point grip{splitter->bounds.x + splitter->bounds.width * 0.5F, splitter->bounds.y + 280.0F};
    ui.Drag(grip, {grip.x + 90.0F, grip.y}, {.pointer = {.device_kind = PointerDeviceKind::Mouse}});
    Wait(ui, [&] { return checkpoint.Exists() && checkpoint.One().in_viewport && std::abs(relative_y() - origin_y) < 2.0F; },
        "Resizing navigation lost the Markdown reading position");
    TapFormButton(ui, "Goal");
    Wait(ui, [&] { return ui.Find(UiSelector::Key("goal-panel")).Exists() && checkpoint.Exists() &&
        checkpoint.One().in_viewport && std::abs(relative_y() - origin_y) < 2.0F; },
        "Opening the right panel lost the Markdown reading position");
    const auto dock_handles = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::Separator)).All();
    const auto dock_splitter = std::ranges::find_if(dock_handles, [](const auto& handle) {
      return !handle.offscreen && handle.bounds.height > 400.0F && handle.bounds.x > 500.0F;
    });
    if (dock_splitter == dock_handles.end()) throw std::runtime_error("The goal divider did not mount");
    const Point dock_grip{dock_splitter->bounds.x + dock_splitter->bounds.width * 0.5F, dock_splitter->bounds.y + 280.0F};
    ui.Drag(dock_grip, {dock_grip.x - 65.0F, dock_grip.y}, {.pointer = {.device_kind = PointerDeviceKind::Mouse}});
    Wait(ui, [&] { return checkpoint.Exists() && checkpoint.One().in_viewport && std::abs(relative_y() - origin_y) < 2.0F; },
        "Resizing the right panel lost the Markdown reading position");
  } catch (...) {
    static_cast<void>(root.Child("timeline.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
    throw;
  }
}

void VerifyInteractiveDesignArtboard() {
  using namespace agentkit_preview;
  auto document = nlohmann::json::parse(R"({
    "title":"Member sign in","brief":"A responsive login prototype","components":[
      {"id":"root","component":"Split","label":"Login layout","note":"","variant":"balanced","children":["intro","form"]},
      {"id":"intro","component":"Stack","label":"Brand panel","note":"","variant":"accent","children":["mark","welcome"]},
      {"id":"mark","component":"Image","label":"Workspace mark","note":"","variant":"workspace","children":[]},
      {"id":"welcome","component":"Text","label":"Work together","note":"","variant":"display","children":[]},
      {"id":"form","component":"Stack","label":"Sign-in form","note":"","variant":"panel","children":["email","password","remember","submit"]},
      {"id":"email","component":"TextField","label":"Email address","note":"","variant":"required","children":[]},
      {"id":"password","component":"TextField","label":"Password","note":"","variant":"password","children":[]},
      {"id":"remember","component":"CheckBox","label":"Keep me signed in","note":"","variant":"unchecked","children":[]},
      {"id":"submit","component":"Button","label":"Sign in","note":"","variant":"primary","children":[]}
    ]})");
  auto board = std::make_shared<DesignBoard>(LiveTake(ParseDesign(DecodeJson(document))));
  document["components"][1]["children"].push_back("root");
  if (ParseDesign(DecodeJson(document)).Succeeded()) throw std::runtime_error("A cyclic component tree was accepted");
  std::optional<std::string> validation;
  const Application application{[]() -> View {
    return RenderDesignSurface(UseService<DesignBoard>(), {}, {}, {});
  }, {.application_hooks = {[board, &validation](ApplicationContext& context) {
    validation = CheckDesignSurface(UseApplicationTaskScope(), *board);
    context.Provide(board);
  }}}};
  UiTest ui(application, {.viewport = {980.0F, 800.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  if (validation) throw std::runtime_error(*validation);
  const auto intro = ui.Find(UiSelector::Key("design-hit/intro"));
  const auto form = ui.Find(UiSelector::Key("design-hit/form"));
  const auto email = ui.Find(UiSelector::Key("design-hit/email")).Find(UiSelector::Type<TextField>());
  const auto password = ui.Find(UiSelector::Key("design-hit/password")).Find(UiSelector::Type<TextField>());
  const auto submit = ui.Find(ButtonText("Sign in"));
  Wait(ui, [&] { return submit.Exists() && !submit.One().enabled; }, "The native form did not require its fields");
  if (intro.One().bounds.x + intro.One().bounds.width > form.One().bounds.x + 1.0F)
    throw std::runtime_error("The wide design did not use two columns");
  if (email.One().bounds.width < form.One().bounds.width * 0.75F ||
      std::abs(email.One().bounds.width - password.One().bounds.width) > 1.0F)
    throw std::runtime_error("The native inputs did not fill the form consistently");
  FocusPreviewEditor(ui, email, "Open the A2UI email field");
  email.ReplaceText("member@example.test");
  Wait(ui, [&] { return email.One().value == "member@example.test"; }, "The native email field did not retain input");
  FocusPreviewEditor(ui, password, "Open the A2UI password field");
  password.EnterText("demo-password");
  try {
    Wait(ui, [&] { return submit.One().enabled; }, "The two completed fields did not enable the submit button");
  } catch (const std::exception&) {
    throw std::runtime_error(ui.CaptureSnapshot().ToString());
  }
  ui.SetWindowMetrics({.viewport = {480.0F, 800.0F}});
  Wait(ui, [&] {
    return intro.One().bounds.y + intro.One().bounds.height <= form.One().bounds.y + 1.0F;
  }, "The narrow design did not stack its sections");
  Wait(ui, [&] { return submit.One().enabled && email.One().value == "member@example.test"; },
      "The form lost its input after resizing");
  submit.Tap();
  Wait(ui, [&] { return ShowsText(ui, "Preview action · Sign in"); }, "The native button did not dispatch its preview action");

  // Verify rich themed A2UI prototype with Tabs, scoped per-tab validation, Badge, Icon, Divider, ChoicePicker, Slider, and Modal.
  auto rich_doc = nlohmann::json::parse(R"({
    "title":"Nebula Auth","brief":"Dark aurora login and signup prototype",
    "theme":{"appearance":"dark","palette":"aurora","accent":"#6366F1","accent_secondary":"#06B6D4"},
    "components":[
      {"id":"root","component":"Split","label":"Auth split","note":"","variant":"feature","placeholder":"","icon":"","options":[],"children":["hero","auth_card"]},
      {"id":"hero","component":"Stack","label":"Hero panel","note":"","variant":"hero","placeholder":"","icon":"","options":[],"children":["tag","hero_title","art","feat_row"]},
      {"id":"tag","component":"Badge","label":"NEBULA V3","note":"","variant":"accent","placeholder":"","icon":"spark","options":[],"children":[]},
      {"id":"hero_title","component":"Text","label":"Build faster","note":"","variant":"display","placeholder":"","icon":"","options":[],"children":[]},
      {"id":"art","component":"Image","label":"Aurora visual","note":"","variant":"aurora","placeholder":"","icon":"","options":[],"children":[]},
      {"id":"feat_row","component":"Icon","label":"End-to-end encrypted","note":"","variant":"circle","placeholder":"","icon":"shield","options":[],"children":[]},
      {"id":"auth_card","component":"Stack","label":"Auth card","note":"","variant":"glass","placeholder":"","icon":"","options":[],"children":["auth_tabs","or_div","role_chips","forgot_modal"]},
      {"id":"auth_tabs","component":"Tabs","label":"Auth tabs","note":"","variant":"default","placeholder":"","icon":"","options":[],"children":["login_pane","signup_pane"]},
      {"id":"login_pane","component":"Stack","label":"Sign in","note":"","variant":"form","placeholder":"","icon":"","options":[],"children":["login_email","login_pass","login_go"]},
      {"id":"login_email","component":"TextField","label":"Work email","note":"","variant":"email","placeholder":"you@nebula.dev","icon":"mail","options":[],"children":[]},
      {"id":"login_pass","component":"TextField","label":"Password","note":"","variant":"password","placeholder":"Enter password","icon":"lock","options":[],"children":[]},
      {"id":"login_go","component":"Button","label":"Enter workspace","note":"","variant":"primary","placeholder":"","icon":"","options":[],"children":[]},
      {"id":"signup_pane","component":"Stack","label":"Create account","note":"","variant":"form","placeholder":"","icon":"","options":[],"children":["signup_name","signup_email","signup_go"]},
      {"id":"signup_name","component":"TextField","label":"Full name","note":"","variant":"required","placeholder":"Ada Lovelace","icon":"user","options":[],"children":[]},
      {"id":"signup_email","component":"TextField","label":"Signup email","note":"","variant":"email","placeholder":"ada@nebula.dev","icon":"mail","options":[],"children":[]},
      {"id":"signup_go","component":"Button","label":"Join now","note":"","variant":"primary","placeholder":"","icon":"","options":[],"children":[]},
      {"id":"or_div","component":"Divider","label":"Or continue with","note":"","variant":"labeled","placeholder":"","icon":"","options":[],"children":[]},
      {"id":"role_chips","component":"ChoicePicker","label":"Workspace role","note":"","variant":"chips","placeholder":"","icon":"","options":["Design","Engineering","Product"],"children":[]},
      {"id":"forgot_modal","component":"Modal","label":"Reset dialog","note":"","variant":"default","placeholder":"","icon":"","options":[],"children":["forgot_btn","forgot_body"]},
      {"id":"forgot_btn","component":"Button","label":"Forgot password?","note":"","variant":"link","placeholder":"","icon":"","options":[],"children":[]},
      {"id":"forgot_body","component":"Stack","label":"Reset password","note":"","variant":"plain","placeholder":"","icon":"","options":[],"children":["reset_hint"]},
      {"id":"reset_hint","component":"Text","label":"We will email a reset link.","note":"","variant":"body","placeholder":"","icon":"","options":[],"children":[]}
    ]})");
  auto rich_board = std::make_shared<DesignBoard>(LiveTake(ParseDesign(DecodeJson(rich_doc))));
  std::optional<std::string> rich_validation;
  const Application rich_app{[]() -> View {
    return RenderDesignSurface(UseService<DesignBoard>(), {}, {}, {});
  }, {.application_hooks = {[rich_board, &rich_validation](ApplicationContext& context) {
    rich_validation = CheckDesignSurface(UseApplicationTaskScope(), *rich_board);
    context.Provide(rich_board);
  }}}};
  UiTest rich_ui(rich_app, {.viewport = {1040.0F, 860.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  if (rich_validation) throw std::runtime_error(*rich_validation);
  const auto login_go = rich_ui.Find(ButtonText("Enter workspace"));
  Wait(rich_ui, [&] { return login_go.Exists() && !login_go.One().enabled; },
      "Scoped login button should start disabled before filling login fields");
  const auto login_email = rich_ui.Find(UiSelector::Key("design-hit/login_email")).Find(UiSelector::Type<TextField>());
  const auto login_pass = rich_ui.Find(UiSelector::Key("design-hit/login_pass")).Find(UiSelector::Type<TextField>());
  FocusPreviewEditor(rich_ui, login_email, "Focus tabbed email field");
  login_email.ReplaceText("ada@nebula.dev");
  FocusPreviewEditor(rich_ui, login_pass, "Focus tabbed password field");
  login_pass.EnterText("secret-123");
  Wait(rich_ui, [&] { return login_go.One().enabled; },
      "Filling login tab fields should enable login submit even while signup tab fields remain empty");
  rich_ui.Find(UiSelector::Text("Create account")).Tap();
  Wait(rich_ui, [&] { return rich_ui.Find(ButtonText("Join now")).Exists(); },
      "Tapping the A2UI Tabs header did not switch to the signup tab");
}

void VerifyDomainReviewWindows(const File& root) {
  using namespace agentkit_preview;
  VerifyInteractiveDesignArtboard();
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the domain review workspace");
  struct DomainReview {
    State<bool> ready{false};
    State<bool> show_design{false};
    State<kit::AgentChatDraftSources> draft{kit::AgentChatDraftSources{}};
    std::optional<TaskScope> tasks;
    std::shared_ptr<kit::AgentRuntime> runtime;
    std::shared_ptr<kit::Conversation> ppt;
    std::shared_ptr<kit::Conversation> design;
    kit::AgentChatReviewRequest deck;
    DesignReviewLocation board;
    std::vector<DesignNode> nodes;
    bool prepared = false;
    std::string error;
  };
  std::shared_ptr<DomainReview> fixture;
  auto install = MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), workspace, {},
      [&fixture](auto started, std::optional<kit::WorkspaceId> id, kit::ProjectId project) -> Task<void> {
        const auto state = fixture;
        try {
          state->runtime = LiveTake(std::move(started));
          if (!id) throw std::runtime_error("The review workspace did not start");
          state->ppt = co_await LiveConversation(state->runtime, project, *id, PptAgent, "Review deck", "Plan the product release\nReview the outline first");
          auto ppt_observer = co_await LiveObserve(state->ppt);
          auto export_request = co_await StageReviewPresentation(state->ppt, "DomainReview.pptx");
          const auto& plan = std::get<kit::ToolApproval>(export_request.body);
          state->deck = {plan.preview.artifacts.at(0), 1, kit::AgentChatApprovalRef{export_request.id, export_request.version}};
          state->design = co_await LiveConversation(state->runtime, project, *id, DesignAgent, "Review artboard",
              "Design a settings page\nReview the design first");
          auto design_observer = co_await LiveObserve(state->design);
          auto review = co_await LiveInteraction(state->design, "Review design");
          auto board = LiveTake(ParseDesign(LiveForm(review).at("design")));
          state->nodes = std::move(board.nodes);
          if (state->nodes.size() < 2) throw std::runtime_error("The artboard did not define two nodes");
          state->board = {kit::AgentChatApprovalRef{review.id, review.version}, state->nodes[1].id};
          state->tasks = UseApplicationTaskScope();
          state->prepared = true;
          state->ready = true;
        } catch (const std::exception& error) { state->error = error.what(); }
      });
  const Application application{[]() -> View {
    const auto state = UseService<DomainReview>();
    if (!state->ready.Get()) return Text("Preparing the review versions");
    const auto reveal = [&](const char* key) -> View {
      if (state->show_design.Get()) {
        return Column{DesignChat(state->design, state->runtime, {.composer = {.sources = state->draft}}, state->board)}.With(Grow()).Key(key);
      }
      PresentationReviewPages seed{{{state->deck.artifact.id, state->deck.artifact.version}, kit::PartId{"slide-2"}}};
      return Column{DetachedArtifactReview(state->ppt, state->runtime, PptAgent, state->deck, std::move(seed), state->draft)}.With(Grow()).Key(key);
    };
    return Row{reveal("first-review"), reveal("second-review")};
  }, {.application_hooks = {[&fixture](ApplicationContext& context) {
        fixture = std::make_shared<DomainReview>();
        context.Provide(fixture);
      }, std::move(install)}}};
  UiTest ui(application, {.viewport = {1760.0F, 920.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  try {
    Wait(ui, [&] { return fixture->prepared || !fixture->error.empty(); }, "The domain reviews could not be prepared");
    if (!fixture->error.empty()) throw std::runtime_error(fixture->error);
    auto first = ui.Find(UiSelector::Key("first-review"));
    auto second = ui.Find(UiSelector::Key("second-review"));
    auto both_show = [&](const char* label) {
      const auto selector = UiSelector::Text(label);
      return first.Find(selector).Exists() && second.Find(selector).Exists();
    };
    Wait(ui, [&] { return both_show("2 / 3"); }, "The two PPT reviews did not open at the chosen slide");
    first.Find(ButtonText("Next slide")).Tap();
    second.Find(ButtonText("Previous slide")).Tap();
    Wait(ui, [&] { return first.Find(UiSelector::Text("3 / 3")).Exists() && second.Find(UiSelector::Text("1 / 3")).Exists(); },
        "Changing the slide affected another review");
    const auto output = root.Child("exports").Child("DomainReview.pptx");
    if (output.Exists()) throw std::runtime_error("Opening a review exported the deck before approval");
    first.Find(ButtonText("Approve reviewed change")).Tap();
    Wait(ui, [&] { return both_show("Change approved") && output.Exists(); }, "The PPT reviews did not observe one approved export");
    auto deck = archive::ArchiveReader::Open(output);
    if (!deck.Succeeded() || ReadPart(deck.Value(), "ppt/slides/slide2.xml").find("Reviewed decisions") == std::string::npos)
      throw std::runtime_error("The independent review exported a different deck version");
    fixture->tasks->Launch([fixture]() -> Task<void> { fixture->show_design = true; co_return; });
    const auto selection = [](const DesignNode& node) { return UiSelector::Key("design-selection/" + node.id); };
    const auto& initial = fixture->nodes[1];
    const auto& alternative = fixture->nodes.front();
    Wait(ui, [&] { return first.Find(selection(initial)).Exists() && second.Find(selection(initial)).Exists(); },
        "The two design reviews did not open at the chosen node");
    const auto stage = first.Find(UiSelector::Key("design-review-artboard"));
    const auto inspector = first.Find(UiSelector::Key("design-inspector"));
    if (stage.One().bounds.x + stage.One().bounds.width > inspector.One().bounds.x + 1.0F)
      throw std::runtime_error("The wide review did not place the inspector beside the artboard");
    const auto hit = first.Find(UiSelector::Key("design-hit/" + alternative.id));
    Wait(ui, [&] { return hit.Exists() && hit.One().in_viewport; }, "The A2UI artboard did not mount its components");
    hit.Tap({.device_kind = PointerDeviceKind::Mouse});
    Wait(ui, [&] { return first.Find(selection(alternative)).Exists() && second.Find(selection(initial)).Exists(); },
        "Changing a design node affected another review");
    ui.SetWindowMetrics({.viewport = {1080.0F, 920.0F}});
    Wait(ui, [&] { return stage.One().bounds.y + stage.One().bounds.height <= inspector.One().bounds.y + 1.0F; },
        "The narrow review did not place the inspector below the artboard");
    first.Find(UiSelector::Key("design-node/" + initial.id)).Tap();
    Wait(ui, [&] { return first.Find(selection(initial)).Exists(); }, "The inspector could not select a layer");
    first.Find(ButtonText("Approve design")).Tap();
    Wait(ui, [&] {
      const auto view = fixture->design->Snapshot();
      return both_show("Review closed") && view && std::ranges::any_of(view->artifacts,
          [](const auto& artifact) { return artifact.id.value.starts_with("preview-design-"); });
    }, "The review surfaces did not observe the confirmed design");
    if (second.Find(ButtonText("Approve design")).Exists() || !second.Find(selection(initial)).Exists())
      throw std::runtime_error("The closed design review changed its selected node or retained the approval button");
  } catch (...) {
    static_cast<void>(root.Child("domain-review.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
    throw;
  }
}

void VerifyReviewApproval(const File& root) {
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the review workspace");
  const auto config = workspace.Child("config.txt");
  const auto settings = workspace.Child("settings.html");
  WriteFixture(config, "mode=disabled\n");
  WriteFixture(settings, SettingsPage(false));
  const auto database = root.Child("sessions.sqlite3");
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}}, std::make_shared<PatchModel>()};
  auto installer = MakeCodeTestInstaller(database, workspace, model, File(AGENTKIT_PREVIEW_CTEST), {},
      [&](auto started, auto, auto) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      });
  struct Review {
    std::shared_ptr<kit::Conversation> first;
    std::shared_ptr<kit::Conversation> second;
    kit::AgentChatReviewRequest request;
    kit::ToolCallId call;
  };
  struct ReviewFixture {
    State<std::shared_ptr<const Review>> review{std::shared_ptr<const Review>{}};
    State<bool> stale{true};
    State<kit::AgentChatDraftSources> draft_sources{kit::AgentChatDraftSources{}};
    std::shared_ptr<kit::AgentRuntime> runtime;
  };
  std::shared_ptr<ReviewFixture> fixture;
  std::shared_ptr<const Review> opened_review;
  const Application application{[]() -> View {
    const auto fixture = UseService<ReviewFixture>();
    const auto opened = fixture->review.Get();
    if (!opened) return App();
    auto second = opened->request;
    if (fixture->stale.Get()) { ++second.ticket; ++second.approval->version; }
    const kit::AgentChatReviewHeader themed_header{
        std::make_shared<const kit::AgentChatReviewHeader::Render>([](const auto&, const auto&, auto) -> View {
          return MaterialTheme(Text("Themed review header"));
        })};
    auto pane = [&](std::shared_ptr<kit::Conversation> conversation, kit::AgentChatReviewRequest request, const char* key) {
      kit::AgentChatOptions options{.composer = {.sources = fixture->draft_sources},
          .navigation = {.review_request = std::move(request), .review_only = true}};
      return Column{ProvideEnvironment(themed_header,
          agentkit_preview::CodeChat(std::move(conversation), fixture->runtime, std::move(options)))}.With(Grow()).Key(key);
    };
    return Row{pane(opened->first, opened->request, "first-review"), pane(opened->second, second, "second-review")};
  }, {.application_hooks = {std::move(installer), [&fixture](ApplicationContext& context) {
    fixture = std::make_shared<ReviewFixture>();
    context.Provide(fixture);
  }}}};
  UiTest ui(application, {.viewport = {1500.0F, 940.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  PrepareCodeChange(ui, "Review workspace changes in two views");
  const auto fully_visible = [](const UiNodeQuery& query) {
    if (!query.Exists()) return false;
    const auto view = query.One();
    return view.in_viewport && view.visible_bounds.height >= view.bounds.height - 1.0F &&
        view.visible_bounds.width >= view.bounds.width - 1.0F && view.bounds.x >= 0.0F && view.bounds.y >= 0.0F &&
        view.bounds.x + view.bounds.width <= 520.0F && view.bounds.y + view.bounds.height <= 420.0F;
  };
  auto draft = ui.Find(UiSelector::Key("composer"));
  auto inline_approval = ui.Find(ButtonText("Approve"));
  ui.SetWindowMetrics({.viewport = {520.0F, 420.0F}});
  try {
    Wait(ui, [&] { return fully_visible(inline_approval) && fully_visible(draft); },
        "The inline decision and message input did not fit a short window");
  } catch (...) {
    static_cast<void>(root.Child("short-review.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
    throw;
  }
  draft.Tap();
  draft.ReplaceText("Keep this review draft");
  auto opener = ui.Find(ReviewCard("Review attachment 1"));
  if (!opener.Find(UiSelector::Text("config.txt")).Exists() ||
      !ui.Find(ReviewCard("Review attachment 2")).Find(UiSelector::Text("settings.html")).Exists() ||
      !ui.FindSemantics(UiSemanticSelector::Label("Review config.txt")).Exists()) {
    throw std::runtime_error("The approval attachments did not display their file names");
  }
  TapControl(ui, ReviewCard("Review attachment 1"), "The first approval attachment was not visible", "agent-chat-history", -80.0F);
  auto patch = ui.Find(UiSelector::Key("artifact-text"));
  auto title = ui.Find(UiSelector::Key("artifact-review-title"));
  auto tabs = ui.Find(UiSelector::Key("review-attachments"));
  try {
    Wait(ui, [&] { return patch.Exists() && patch.One().in_viewport; }, "The selected patch did not open");
    Wait(ui, [&] { return fully_visible(ui.Find(ButtonText("Approve reviewed change"))) &&
        fully_visible(ui.Find(ButtonText("Back to conversation"))) && fully_visible(title) && title.One().bounds.height >= 20.0F &&
        fully_visible(tabs) && tabs.One().bounds.height >= 24.0F; }, "The review title, attachments, or actions were clipped in a short window");
  } catch (...) {
    static_cast<void>(root.Child("short-artifact-review.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
    throw;
  }
  tabs.Find(UiSelector::Text("settings.html")).Tap();
  Wait(ui, [&] { return patch.Exists() && ReviewedDiff(ui).starts_with("settings.html\n"); },
      "Switching files did not open the other attachment in the same approval");
  ui.SetWindowMetrics({.viewport = {1080.0F, 880.0F}});
  ui.Pump();
  const float editor_width = patch.One().bounds.width;
  ui.SetWindowMetrics({.viewport = {1760.0F, 940.0F}});
  Wait(ui, [&] { return patch.One().bounds.width > editor_width + 450.0F &&
      ReviewedDiff(ui).starts_with("settings.html\n"); }, "The selected diff did not widen with the review page");
  ui.SetWindowMetrics({.viewport = {520.0F, 420.0F}});
  ui.Pump();
  CheckText(config, "mode=disabled\n");
  CheckText(settings, SettingsPage(false));
  TapFormButton(ui, "Back to conversation");
  try {
    Wait(ui, [&] { return opener.Find(UiSelector::Focused(true)).Exists(); }, "Returning from the review did not focus its opener");
  } catch (...) {
    static_cast<void>(root.Child("resized-review-return.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
    throw;
  }
  if (draft.One().value != "Keep this review draft") throw std::runtime_error("Returning from the review lost the draft");
  ui.SetWindowMetrics({.viewport = {1500.0F, 940.0F}});
  std::string error;
  tasks->Launch([&]() -> Task<void> {
    try {
      const auto pending = LiveTake(co_await runtime->Interactions().ListPendingAsync({}, {}));
      if (pending.items.size() != 1) throw std::runtime_error("Expected one workspace approval");
      const auto& item = pending.items.front();
      const auto& approval = std::get<kit::ToolApproval>(item.interaction.body);
      auto first = LiveTake(co_await runtime->Sessions().OpenAsync(item.session.id));
      auto second = LiveTake(co_await runtime->Sessions().OpenAsync(item.session.id));
      fixture->runtime = runtime;
      opened_review = std::make_shared<const Review>(Review{std::move(first), std::move(second),
          {approval.preview.artifacts.front(), 1, kit::AgentChatApprovalRef{item.interaction.id, item.interaction.version}}, approval.call});
      fixture->review = opened_review;
    } catch (const std::exception& failure) { error = failure.what(); }
  });
  Wait(ui, [&] { return opened_review || !error.empty(); }, "The review binding was unavailable");
  if (!error.empty()) throw std::runtime_error(error);
  auto first = ui.Find(UiSelector::Key("first-review"));
  auto second = ui.Find(UiSelector::Key("second-review"));
  auto first_approve = first.Find(ButtonText("Approve reviewed change"));
  auto second_approve = second.Find(ButtonText("Approve reviewed change"));
  const auto review_changed = second.Find(UiSelector::Text("Approval changed. Open the current request to review its plan."));
  Wait(ui, [&] { return first_approve.Exists() && review_changed.Exists(); }, "The outdated approval was not isolated");
  if (!first.Find(UiSelector::Text("Themed review header")).Exists())
    throw std::runtime_error("The host theme could not render inside the review header");
  if (second_approve.Exists()) throw std::runtime_error("An old review could approve a different version");
  tasks->Launch([fixture]() -> Task<void> { fixture->stale = false; co_return; });
  Wait(ui, [&] { return first_approve.One().in_viewport && second_approve.Exists() && second_approve.One().in_viewport; },
      "The current approval was not visible in both views");
  CheckText(config, "mode=disabled\n");
  auto diff = first.Find(UiSelector::Key("artifact-text"));
  const std::string lines = "-mode=disabled\n+mode=enabled";
  const auto offset = SelectDiffExcerpt(ui, diff, lines);
  auto quote = first.Find(ButtonText("Quote"));
  Wait(ui, [&] { return quote.Exists() && quote.One().in_viewport; }, "The review source could not be quoted");
  quote.Tap();
  const auto quote_matches = std::make_shared<std::optional<bool>>();
  tasks->Launch([fixture, quote_matches, artifact = opened_review->request.artifact, lines, offset]() -> Task<void> {
    while (!fixture->draft_sources->quote) co_await Delay(10ms);
    const auto& citation = *fixture->draft_sources->quote;
    *quote_matches = citation.source.source == kit::SourceRef{artifact} && citation.text == lines &&
        citation.source.text_range == kit::SourceTextRange{kit::PartId{"config.txt"}, offset, offset + lines.size()};
  });
  Wait(ui, [&] { return quote_matches->has_value(); }, "The selection did not reach the conversation draft");
  if (!**quote_matches) throw std::runtime_error("The quote did not retain the reviewed diff version and selected text");
  first_approve.Tap();
  bool competing_done = false;
  tasks->Launch([&]() -> Task<void> {
    try {
      const auto& opened = opened_review;
      const auto approval = *opened->request.approval;
      auto result = co_await opened->second->SubmitAsync(kit::NewCommandId(), {approval.id, approval.version, kit::ApprovalDecision::Approve});
      if (result.Succeeded() || (result.Error().code != kit::ErrorCode::AlreadyClosed && result.Error().code != kit::ErrorCode::Conflict))
        throw std::runtime_error("The competing submission was not rejected as a closed approval");
    } catch (const std::exception& failure) { error = failure.what(); }
    competing_done = true;
  });
  Wait(ui, [&] {
    const auto approved = UiSelector::Text("Change approved");
    return competing_done && (error.size() || (first.Find(approved).Exists() && second.Find(approved).Exists()));
  }, "The review views did not observe the same decision");
  if (!error.empty()) throw std::runtime_error(error);
  if (first_approve.Exists() || second_approve.Exists() || first.Find(UiSelector::Key("composer")).Exists() ||
      !first.Find(UiSelector::Key("artifact-text")).Exists() || !second.Find(UiSelector::Key("artifact-text")).Exists())
    throw std::runtime_error("Settling the approval changed the reviewed version or left approval controls in a review window");
  Wait(ui, [&] {
    const auto data = opened_review->first->Snapshot();
    const auto call = std::ranges::find(data->tools, opened_review->call, &kit::ToolCallSnapshot::id);
    return call != data->tools.end() && call->state == kit::ToolCallState::Succeeded;
  }, "The approved patch was not applied");
  CheckText(config, "mode=enabled\n");
  CheckText(settings, SettingsPage(true));
}

int VerifyNativeReviewWindows(const File& root) {
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the native review workspace");
  const auto config = workspace.Child("config.txt");
  const auto settings = workspace.Child("settings.html");
  WriteFixture(config, "mode=disabled\n");
  WriteFixture(settings, SettingsPage(false));
  WriteFixture(workspace.Child("CTestTestfile.cmake"), "add_test(verify \"" AGENTKIT_PREVIEW_CMAKE "\" -E true)\n");
  kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}}, std::make_shared<PatchModel>()};
  int result = 1;
  std::size_t windows = 0;
  auto installer = MakeCodeTestInstaller(root.Child("sessions.sqlite3"), workspace, model, File(AGENTKIT_PREVIEW_CTEST), {},
      [&](auto started, std::optional<kit::WorkspaceId> workspace_id, kit::ProjectId project) -> Task<void> {
        const auto app = UseApplication();
        try {
          const auto runtime = LiveTake(std::move(started));
          if (!workspace_id || !app.SupportsMultipleWindows()) throw std::runtime_error("A desktop host with native windows is required");
          const auto chat = co_await LiveConversation(runtime, project, *workspace_id, agentkit_preview::CodeAgent,
              "Native review window acceptance", "Enable the sample mode");
          auto observing = co_await LiveObserve(chat);
          const auto scope = co_await LiveInteraction(chat, "Choose files to share and edit");
          kit::JsonValue files{kit::JsonValue::Array{kit::JsonValue{std::string("config.txt")}, kit::JsonValue{std::string("settings.html")}}};
          LiveTake(co_await chat->SubmitAsync(kit::NewCommandId(), {scope.id, scope.version, std::move(files)}));
          const auto pending = co_await LiveInteraction(chat, "Review workspace changes");
          const auto& plan = std::get<kit::ToolApproval>(pending.body);
          if (plan.preview.artifacts.size() != 2 || plan.preview.targets.size() != 2)
            throw std::runtime_error("The native fixture did not prepare both file previews");
          const kit::AgentChatReviewRequest target{plan.preview.artifacts.front(), 1,
              kit::AgentChatApprovalRef{pending.id, pending.version}};
          auto other = LiveTake(co_await runtime->Sessions().OpenAsync(chat->Snapshot()->summary.id));
          auto observing_other = co_await LiveObserve(other);
          auto first = OpenPreviewArtifactReview(app, chat, runtime, agentkit_preview::CodeAgent, target, {});
          auto second = OpenPreviewArtifactReview(app, other, runtime, agentkit_preview::CodeAgent, target, {});
          if (windows != 3 || !first.IsOpen() || !second.IsOpen())
            throw std::runtime_error("The application did not open two independent review windows");
          CheckText(config, "mode=disabled\n");
          co_await LiveApprove(chat, pending);
          co_await LiveInteraction(other, "Run workspace tests");
          CheckText(config, "mode=enabled\n");
          CheckText(settings, SettingsPage(true));
          const auto observation = other->Snapshot();
          const auto decided = std::ranges::find(observation->interactions, pending.id, &kit::InteractionSnapshot::id);
          if (decided == observation->interactions.end() || decided->state != kit::InteractionState::Approved)
            throw std::runtime_error("The second window's conversation did not observe the decision");
          first.Close();
          if (!second.IsOpen()) throw std::runtime_error("Closing one review closed the other window");
          second.Close();

          auto ppt = co_await LiveConversation(runtime, project, *workspace_id, agentkit_preview::PptAgent,
              "Native PPT review", "Summarize the published design and tests\nReview the outline first");
          auto observing_ppt = co_await LiveObserve(ppt);
          const auto export_request = co_await StageReviewPresentation(ppt, "NativeReview.pptx");
          const auto deck = std::get<kit::ToolApproval>(export_request.body).preview.artifacts.at(0);
          kit::AgentChatReviewRequest ppt_target{deck, 1, kit::AgentChatApprovalRef{export_request.id, export_request.version}};
          agentkit_preview::PresentationReviewPages pages{{{deck.id, deck.version}, kit::PartId{"slide-2"}}};
          auto ppt_window = OpenPreviewArtifactReview(app, ppt, runtime, agentkit_preview::PptAgent, ppt_target, std::move(pages));
          auto design = co_await LiveConversation(runtime, project, *workspace_id, agentkit_preview::DesignAgent,
              "Native design review", "Design a settings page\nReview the design first");
          auto observing_design = co_await LiveObserve(design);
          const auto artboard = co_await LiveInteraction(design, "Review design");
          const auto board = LiveTake(agentkit_preview::ParseDesign(LiveForm(artboard).at("design")));
          auto design_window = agentkit_preview::OpenPreviewDesignReview(app, design, runtime,
              {kit::AgentChatApprovalRef{artboard.id, artboard.version}, board.nodes.at(1).id}, board.title);
          if (windows != 5 || !ppt_window.IsOpen() || !design_window.IsOpen())
            throw std::runtime_error("The app did not create the PPT and design review windows");
          co_await LiveApprove(ppt, export_request);
          co_await LiveRunCompleted(ppt);
          LiveTake(co_await design->SubmitAsync(kit::NewCommandId(), {artboard.id, artboard.version, kit::JsonValue{true}}));
          co_await LiveRunCompleted(design);
          auto exported = archive::ArchiveReader::Open(root.Child("exports").Child("NativeReview.pptx"));
          if (!exported.Succeeded() || ReadPart(exported.Value(), "ppt/slides/slide2.xml").find("Reviewed decisions") == std::string::npos)
            throw std::runtime_error("The native PPT review did not export the selected deck");
          ppt_window.Close();
          if (!design_window.IsOpen()) throw std::runtime_error("Closing the PPT review closed the design window");
          design_window.Close();
          result = 0;
        } catch (const std::exception& failure) { std::cerr << failure.what() << '\n'; }
        app.Quit();
      });
  const Application application{App, {
      .window = {.title = "AgentKit Native Review Acceptance", .initial_size = {1080.0F, 760.0F}},
      .application_hooks = {std::move(installer)}, .window_hooks = {[&](WindowContext&) { ++windows; }}}};
  const auto status = RunApplication();
  if (!status && !result) std::cout << "Preview native code, PPT and design review windows opened, resolved their requests and closed independently\n";
  return status ? status : result;
}

struct SettingsTurn {
  kit::ModelProviderRef model;
  kit::RunId run;
  bool has_supplement;
  bool has_quote;
};

class SettingsPatchStream final : public kit::ModelTurnStream {
public:
  explicit SettingsPatchStream(std::string model) : model_(std::move(model)) {}

  kit::Async<std::optional<kit::ModelEvent>> ReadAsync() override {
    using kit::JsonValue;
    using Result = kit::AgentResult<std::optional<kit::ModelEvent>>;
    if (index_++ == 0) {
      const JsonValue file{JsonValue::Object{
          {"path", JsonValue{std::string("config.txt")}},
          {"content", JsonValue{"mode=" + model_ + "\n"}}}};
      co_return Result::Success(kit::ModelStructuredOutput{
          JsonValue{JsonValue::Object{{"files", JsonValue{JsonValue::Array{file}}}}}});
    }
    if (index_ == 2) co_return Result::Success(kit::ModelFinished{kit::ModelFinishReason::Completed, {}});
    co_return Result::Success(std::nullopt);
  }

  kit::Async<kit::ModelStopOutcome> StopAsync() override {
    co_return kit::AgentResult<kit::ModelStopOutcome>::Success(kit::ModelStopOutcome::LocalStopped);
  }

private:
  std::string model_;
  unsigned index_ = 0;
};

class SettingsPatchModel final : public kit::ModelProvider {
public:
  SettingsPatchModel(std::string label, std::shared_ptr<std::vector<SettingsTurn>> calls)
      : label_(std::move(label)), calls_(std::move(calls)) {}

  kit::ModelCapabilities Capabilities() const override { return {.text_stream = true, .structured_output = true}; }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    const bool retry_fixture = std::ranges::any_of(request.items, [](const auto& item) {
      const auto* content = std::get_if<kit::ModelContent>(&item);
      const auto* body = content ? std::get_if<std::string>(&content->body) : nullptr;
      return body && *body == "Retry on the original model";
    });
    const bool supplement = std::ranges::any_of(request.items, [](const auto& item) {
      const auto* content = std::get_if<kit::ModelContent>(&item);
      const auto* body = content ? std::get_if<std::string>(&content->body) : nullptr;
      return body && *body == "Keep the current file scope";
    });
    const bool quote = std::ranges::any_of(request.items, [](const auto& item) {
      const auto* content = std::get_if<kit::ModelContent>(&item);
      const auto* body = content ? std::get_if<std::string>(&content->body) : nullptr;
      return content && content->role == kit::ModelContent::Role::Context && body && *body == "Configuration";
    });
    calls_->push_back({request.provider, request.run, supplement, quote});
    if (retry_fixture && !std::exchange(failed_, true)) {
      co_return kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>::Failure(
          {.code = kit::ErrorCode::ProviderFailure, .message = "Fixture model failed"});
    }
    co_return kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>::Success(std::make_unique<SettingsPatchStream>(label_));
  }

private:
  std::string label_;
  std::shared_ptr<std::vector<SettingsTurn>> calls_;
  bool failed_ = false;
};

std::vector<kit::ModelRegistration> SettingsModels(std::shared_ptr<std::vector<SettingsTurn>> calls) {
  std::vector<kit::ModelRegistration> models;
  for (const auto* label : {"A", "B", "C"}) {
    models.push_back({{{std::string("test.settings.") + label}, 1}, {"test", std::string("Model ") + label, "script", {}},
        std::make_shared<SettingsPatchModel>(label, calls), false, false,
        {.context_window = 258000, .max_output_tokens = 1024}});
  }
  return models;
}

void SelectExecutionMode(UiTest& ui, const char* mode) {
  const auto trigger = UiSelector::Key("settings-execution-mode");
  if (ui.Find(trigger).Find(UiSelector::Text(mode)).Exists()) return;
  TapControl(ui, trigger, "Open execution mode");
  TapControl(ui, UiSelector::Text(mode), mode);
  SettlePresentationExit(ui);
  if (std::string_view(mode) == "Full Access") {
    TapFormButton(ui, "Allow");
    Wait(ui, [&] { return !ui.Find(ButtonText("Allow")).Exists(); }, "Execution mode confirmation did not close");
  }
}

void SetExecutionMode(UiTest& ui, const char* mode) {
  const auto open = ui.Find(UiSelector::Key("open-settings"));
  Wait(ui, [&] { return open.Exists() && open.One().in_viewport; }, "Open settings");
  ClickPreviewMouse(ui, open.One().visible_bounds);
  const auto permissions = ui.Find(UiSelector::Key("settings-section-permissions"));
  Wait(ui, [&] { return permissions.Exists() && permissions.One().in_viewport; }, "Open permissions");
  permissions.Tap();
  SelectExecutionMode(ui, mode);
  const auto save = ui.Find(ButtonText("Save settings"));
  if (save.One().enabled) TapFormButton(ui, "Save settings");
  Wait(ui, [&] { return save.Exists() && !save.One().enabled; }, "Execution mode was not saved");
  TapControl(ui, UiSelector::Key("close-settings"), "Close settings");
  ui.Pump(250ms);
}

void VerifyPreviewRunSettings(const File& root) {
  const auto workspace = root.Child("project");
  if (workspace.Exists() || !workspace.CreateDirectories()) throw std::runtime_error("Use a fresh run configuration fixture");
  const auto config = workspace.Child("config.txt");
  WriteFixture(config, "mode=initial\n");
  const auto calls = std::make_shared<std::vector<SettingsTurn>>();
  auto models = SettingsModels(calls);
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  auto start = [&](auto started, auto, auto) -> Task<void> {
    runtime = LiveTake(std::move(started));
    tasks = UseApplicationTaskScope();
    co_return;
  };
  Application application{App, {.application_hooks = {MakeRunSettingsTestInstaller(
      root.Child("sessions.sqlite3"), workspace, models, start)}}};
  UiTest preview(application, {.viewport = {1100.0F, 940.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  Wait(preview, [&] { return runtime && preview.Find(UiSelector::Key("run-model")).Exists(); }, "Run settings did not mount");
  const auto choose = [&preview](const char* key, const char* label) {
    auto trigger = preview.Find(UiSelector::Key(key));
    Wait(preview, [&] { return trigger.Exists() && trigger.One().in_viewport; }, "Settings control did not mount");
    ClickPreviewMouse(preview, trigger.One().visible_bounds);
    auto item = preview.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label(label)));
    Wait(preview, [&] { return item.Exists() && item.One().enabled && !item.One().offscreen; }, label);
    item.PerformSemanticAction({SemanticActionKind::Activate, {}});
    Wait(preview, [&] { return !item.Exists(); },
        "Selecting an option did not close the setting menu");
    SettlePresentationExit(preview);
  };
  const auto enter = [&](const char* text, const char* button) {
    auto input = preview.Find(UiSelector::Key("composer"));
    FocusPreviewEditor(preview, input, "Conversation editor did not receive focus");
    input.ReplaceText(text);
    preview.Find(ButtonText(button)).Tap();
  };
  const auto scope = [&] {
    auto paths = preview.Find(UiSelector::Key("code-scope"));
    FocusPreviewEditor(preview, paths, "File scope editor did not receive focus");
    paths.ReplaceText("config.txt");
    preview.Find(ButtonText("Share files")).Tap();
  };
  const auto approve_patch = [&] {
    auto approval = preview.Find(ButtonText("Approve"));
    try {
      Wait(preview, [&] { return approval.Exists() && approval.One().in_viewport; }, "Code patch approval was not visible");
    } catch (...) {
      static_cast<void>(root.Child("run-settings-approval.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
      throw;
    }
    approval.Tap();
  };
  ChooseDraftAssistant(preview, "Code");
  choose("run-model", "Model A");
  SendNewConversation(preview, "Configuration timing");
  Wait(preview, [&] { return preview.Find(UiSelector::Key("code-scope")).Exists(); }, "Model A run did not wait for file scope");

  choose("run-model", "Model B");
  SetExecutionMode(preview, "Auto Review");
  if (preview.Find(UiSelector::Key("active-run-settings")).Exists())
    throw std::runtime_error("The composer displayed a separate active binding");
  enter("Keep the current file scope", "Send");
  Wait(preview, [&] { return ShowsText(preview, "Waiting to apply"); }, "Direct supplement was not accepted by the active run");
  auto pending_draft = preview.Find(UiSelector::Key("composer"));
  FocusPreviewEditor(preview, pending_draft, "The queue draft did not receive focus");
  pending_draft.ReplaceText("Queued on B");
  choose("send-mode", "Queue");
  enter("Queued on B", "Queue message");
  Wait(preview, [&] { return ShowsText(preview, "Model B  \xc2\xb7  Auto Review"); },
       "Queued input did not display its original settings");

  choose("run-model", "Model C");
  SetExecutionMode(preview, "Full Access");
  SetExecutionMode(preview, "Full Access");
  if (preview.Find(ButtonText("Allow")).Exists())
    throw std::runtime_error("Selecting an already confirmed Full Access mode asked again");
  preview.Pump(16ms);
  Wait(preview, [&] { return MessageText(preview, "Configuration timing").has_value(); }, "The quote source was not visible");
  auto source = *MessageText(preview, "Configuration timing");
  SelectHistoryText(preview, source, {0, 13});
  auto quote = preview.Find(ButtonText("Quote"));
  Wait(preview, [&] { return quote.Exists(); }, "The selected range could not be quoted");
  quote.Tap();
  Wait(preview, [&] { return preview.Find(ButtonText("Remove quote")).Exists(); }, "The queued draft did not include its quote");
  if (!preview.Find(ButtonText("Queue message")).Exists()) {
    auto input = preview.Find(UiSelector::Key("composer"));
    FocusPreviewEditor(preview, input, "The quoted draft did not receive focus");
    input.ReplaceText("Recover this input");
    choose("send-mode", "Queue");
  }
  enter("Recover this input", "Queue message");
  Wait(preview, [&] { return ShowsText(preview, "2 queued"); }, "Full Access request did not enter the queue");
  SetExecutionMode(preview, "Ask");
  preview.Pump(31min);
  scope();
  Wait(preview, [&] { return ShowsText(preview, "Review workspace changes"); }, "Model A did not produce a patch");
  CheckText(config, "mode=initial\n");
  approve_patch();
  Wait(preview, [&] { return preview.Find(UiSelector::Key("code-scope")).Exists(); }, "Queued Model B run did not start");
  CheckText(config, "mode=A\n");
  scope();
  Wait(preview, [&] { return ShowsText(preview, "Review workspace changes"); }, "Model B patch bypassed the manual boundary");
  CheckText(config, "mode=A\n");
  approve_patch();
  Wait(preview, [&] { return preview.Find(UiSelector::Key("code-scope")).Exists(); },
       "Queued Full Access did not survive the wait");
  CheckText(config, "mode=B\n");
  if (calls->size() != 2 || calls->at(0).model != models[0].ref || !calls->at(0).has_supplement ||
      calls->at(1).model != models[1].ref) throw std::runtime_error("Direct or queued model call used the wrong binding");

  SetExecutionMode(preview, "Full Access");
  scope();
  Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Queued Full Access did not settle", 25s);
  CheckText(config, "mode=C\n");
  const auto context_ring = preview.Find(UiSelector::Key("composer-context"));
  const auto context_info = preview.FindSemantics(UiSemanticSelector::Role(SemanticRole::ProgressIndicator));
  Wait(preview, [&] { return context_ring.Exists() && context_info.Count() == 1 && !context_info.One().value.empty(); },
      "The composer did not report the latest model request's context");
  if (!preview.Find(UiSelector::Key("chat-composer-settings")).Find(UiSelector::Key("composer-context")).Exists() ||
      preview.Find(UiSelector::Key("chat-composer-actions")).Find(UiSelector::Key("composer-context")).Exists())
    throw std::runtime_error("The context indicator should be grouped with the composer settings");
  const auto context_details = context_info.One().value;
  const auto has_detail = [&](std::string_view text) { return context_details.find(text) != std::string::npos; };
  if (!has_detail("Configured context window 258k tokens") ||
      !has_detail("Estimated input ") || !has_detail("Input budget after reserves ") ||
      has_detail("Input budget after reserves 258k tokens") || ShowsText(preview, context_details))
    throw std::runtime_error("The context indicator did not distinguish the configured window from the current input budget");
  const auto hover_context = [&](Rect bounds) {
    preview.SendPointer({.type = PointerEventType::Move, .pointer_id = 1,
        .position = {bounds.x + bounds.width / 2, bounds.y + bounds.height / 2}, .device_kind = PointerDeviceKind::Mouse});
  };
  hover_context(context_ring.One().visible_bounds);
  preview.Pump(700ms);
  Wait(preview, [&] { return ShowsText(preview, context_details); }, "Hovering on the context indicator did not show its details");
  hover_context(preview.Find(UiSelector::Key("agent-chat-heading")).One().visible_bounds);
  preview.Pump(300ms);
  Wait(preview, [&] { return !ShowsText(preview, context_details); }, "Context tooltip remained after hover ended");
  choose("run-model", "Model B");
  Wait(preview, [&] { return !context_ring.Exists(); }, "The previous model's context appeared for a newly selected model");
  choose("run-model", "Model C");
  Wait(preview, [&] { return context_ring.Exists(); }, "Returning to the measured model did not restore the indicator");
  if (calls->size() != 3 || calls->back().model != models[2].ref || !calls->back().has_quote ||
      preview.Find(ButtonText("Approve")).Exists()) throw std::runtime_error("Full Access did not apply to the queued model run");

  std::shared_ptr<const kit::SessionSnapshot> known;
  tasks->Launch([&]() -> Task<void> {
    const auto page = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
    auto conversation = LiveTake(co_await runtime->Sessions().OpenAsync(page.sessions.front().id));
    known = conversation->Snapshot();
  });
  Wait(preview, [&] { return bool(known); }, "Run configuration evidence did not load");
  using namespace agentkit_preview;
  if (known->runs.size() != 3 || known->queue.size() != 2 || known->runs[0].execution_profile != AskProfile ||
      known->runs[1].execution_profile != ReviewProfile || known->runs[0].steering.size() != 1 ||
      known->runs[0].steering.front().state != kit::SteerState::Applied ||
      known->queue[0].user_start != kit::RunStartBinding{models[1].ref, ReviewProfile} ||
      known->queue[0].state != kit::QueueItemState::Started || known->queue[0].run != known->runs[1].id ||
      known->queue[1].state != kit::QueueItemState::Started || known->queue[1].run != known->runs[2].id ||
      known->queue[1].reason || known->queue[1].user_start != kit::RunStartBinding{models[2].ref, known->runs[2].execution_profile}) {
    throw std::runtime_error("Stored run and queue bindings do not match the user selections");
  }

  auto composer = preview.Find(UiSelector::Key("composer"));
  FocusPreviewEditor(preview, composer, "Current conversation draft did not receive focus");
  composer.ReplaceText("Draft preserved by session");
  preview.Find(UiSelector::Key("new-conversation")).Tap();
  ChooseDraftAssistant(preview, "General");
  choose("run-model", "Local demo model");
  SetExecutionMode(preview, "Auto Review");
  SendNewConversation(preview, "Pie chart:\n"
      R"({"title":"Team allocation","categories":[{"label":"Operations","value":6},{"label":"Product","value":2}]})");
  auto csv = preview.Find(ButtonText("Export CSV"));
  Wait(preview, [&] { return csv.Exists(); }, "The automatic review scenario did not render a chart");
  csv.Tap();
  auto output = root.Child("exports").Child("Report chart.csv");
  Wait(preview, [&] { return output.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Automatic review did not approve the new CSV");
  CheckText(output, "Category,Value\r\n\"Operations\",6\r\n\"Product\",2\r\n");
  std::shared_ptr<const kit::SessionSnapshot> chart;
  tasks->Launch([&]() -> Task<void> {
    const auto page = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
    const auto session = std::ranges::find(page.sessions, std::string("Pie chart:"), &kit::SessionSummary::title);
    if (session != page.sessions.end()) chart = LiveTake(co_await runtime->Sessions().OpenAsync(session->id))->Snapshot();
  });
  Wait(preview, [&] { return bool(chart); }, "Automatic review evidence did not load");
  const auto exported = std::ranges::find_if(chart->tools, [](const auto& tool) {
    return tool.tool.id.value == "preview.report.chart.export";
  });
  if (chart->runs.front().execution_profile != ReviewProfile || exported == chart->tools.end() || !exported->review ||
      exported->review->outcome != kit::ToolReviewOutcome::Approved ||
      std::ranges::any_of(chart->interactions, [](const auto& item) { return std::holds_alternative<kit::ToolApproval>(item.body); })) {
    throw std::runtime_error("Automatic review did not retain the plan decision or opened a manual approval");
  }
  preview.Find(UiSelector::Text("Configuration timing")).Tap();
  Wait(preview, [&] { return preview.Find(UiSelector::Value("Draft preserved by session")).Exists(); }, "Session switch lost the existing draft");
  choose("run-model", "Model B");
  bool saved = false;
  tasks->Launch([&]() -> Task<void> {
    auto stores = LiveTake(co_await OpenPreviewStoresAsync(root.Child("sessions.sqlite3")));
    const kit::UserRunOptions expected{models[1].ref, ReviewProfile};
    const auto id = known->summary.id;
    for (unsigned attempt = 0; attempt < 100 && !saved; ++attempt) {
      auto entries = LiveTake(co_await stores.preferences->LoadAsync(PreviewUser));
      const auto entry = entries.find(id);
      saved = entry != entries.end() && entry->second == expected;
      if (!saved) co_await Delay(10ms);
    }
  });
  Wait(preview, [&] { return saved; }, "Idle configuration changes were not committed");

  StartProjectDraft(preview, workspace);
  ChooseDraftAssistant(preview, "Code");
  choose("run-model", "Model A");
  SendNewConversation(preview, "Configuration supplement recovery");
  Wait(preview, [&] { return preview.Find(UiSelector::Key("code-scope")).Exists(); }, "The recovery run did not wait for scope");
  preview.Pump(16ms);
  const auto original = MessageText(preview, "Configuration supplement recovery");
  if (!original) throw std::runtime_error("The supplement's source text was not visible");
  SelectHistoryText(preview, *original, {0, 13});
  TapFormButton(preview, "Quote");
  enter("Keep the current file scope", "Send");
  Wait(preview, [&] { return ShowsText(preview, "Waiting to apply"); }, "The supplement did not bind to the first run");
  TapControl(preview, UiSelector::Key("agent-chat-stop"), "Stop current task");
  const auto restore = preview.Find(UiSelector::Key("restore-supplement"));
  Wait(preview, [&] { return restore.Exists() && restore.One().enabled && ShowsText(preview, "Not applied"); },
       "The stopped run did not make its original supplement recoverable", 25s);

  StartProjectDraft(preview, workspace);
  ChooseDraftAssistant(preview, "Code");
  choose("run-model", "Model B");
  SendNewConversation(preview, "Retry on the original model");
  scope();
  auto retry = preview.Find(UiSelector::Key("agent-chat-retry"));
  Wait(preview, [&] { return retry.Exists() && retry.One().enabled && ShowsText(preview, "Fixture model failed"); },
      "The model failure did not offer retry");
  const auto failed_run = calls->back().run;
  choose("run-model", "Model C");
  auto retry_action = preview.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Retry")));
  retry_action.PerformSemanticAction({SemanticActionKind::Activate, {}});
  try {
    Wait(preview, [&] { return preview.Find(UiSelector::Key("code-scope")).Exists(); }, "The retry did not resume file scope");
  } catch (...) {
    static_cast<void>(root.Child("retry.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
    throw;
  }
  if (!ShowsText(preview, "Model C") || preview.Find(UiSelector::Key("active-run-settings")).Exists())
    throw std::runtime_error("The retry changed or annotated the next model selector");
  scope();
  Wait(preview, [&] { return calls->back().run != failed_run; }, "The retry did not call a model");
  if (calls->back().model != models[1].ref)
    throw std::runtime_error("The retry did not use the failed run's model");
  approve_patch();
}

void VerifyRunSettingsReload(const File& root) {
  auto calls = std::make_shared<std::vector<SettingsTurn>>();
  auto loaded = [](auto started, auto, auto) -> Task<void> {
    LiveTake(std::move(started));
    co_return;
  };
  Application application{App, {.application_hooks = {MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"),
      root.Child("project"), SettingsModels(calls), loaded)}}};
  UiTest preview(application, {.viewport = {1100.0F, 940.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  const auto remembered = preview.Find(UiSelector::Key("draft-assistant")).Find(UiSelector::Text("Code"));
  const auto permissions = preview.Find(UiSelector::Key("run-permissions"));
  const auto shows_auto_review = [&] { return permissions.Exists() && permissions.Find(UiSelector::Text("Auto Review")).Exists(); };
  Wait(preview, [&] { return remembered.Exists() && shows_auto_review(); },
      "New conversations did not retain the last assistant and approval choice after restart");
  auto conversation = preview.Find(UiSelector::Text("Configuration timing"));
  Wait(preview, [&] { return conversation.Exists(); }, "The persisted code conversation was not available");
  conversation.Tap();
  Wait(preview, [&] {
    const auto options = preview.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Model")));
    return options.Exists() && options.One().value.find("Model B") != std::string::npos && shows_auto_review();
  }, "Reopening used a default or the last run binding instead of the saved preferences");
  if (preview.Find(ButtonText("Edit queued input")).Exists() || !calls->empty())
    throw std::runtime_error("Reopening repeated processed queue items");

  const auto recovery_session = preview.Find(UiSelector::Key("session-directory"))
      .Find(UiSelector::Text("Configuration supplement recovery"));
  Wait(preview, [&] { return recovery_session.Exists() && recovery_session.One().in_viewport; },
      "The stopped conversation did not survive restart");
  recovery_session.Tap({.device_kind = PointerDeviceKind::Mouse});
  auto restore = preview.Find(UiSelector::Key("restore-supplement"));
  auto composer = preview.Find(UiSelector::Key("composer"));
  auto draft = preview.Find(UiSelector::AllOf(UiSelector::Key("composer"), UiSelector::Value("Keep the current file scope")));
  Wait(preview, [&] { return restore.Exists() && restore.One().enabled; }, "The original supplement could not be restored after reopening");
  composer.Tap();
  Wait(preview, [&] { return composer.One().focused && preview.ActiveTextInput().has_value(); }, "The empty recovery composer did not receive input focus");
  composer.ReplaceText("Keep this other draft");
  Wait(preview, [&] { return !restore.One().enabled; }, "Restoring a supplement could overwrite a draft");
  composer.ReplaceText("");
  restore.Tap();
  Wait(preview, [&] { return draft.Exists() && ShowsText(preview, "Recovered reference\nConfiguration") &&
      preview.Find(ButtonText("Send as new task")).Exists(); }, "Restoring did not recover the original text and reference");
  if (preview.Find(UiSelector::Key("agent-chat-stop")).Exists() || !calls->empty())
    throw std::runtime_error("Restoring the original supplement automatically started a task");
  Wait(preview, [&] { return composer.One().focused && preview.ActiveTextInput().has_value(); }, "Restoring did not focus the editable draft");
  composer.ReplaceText("");
  TapFormButton(preview, "Remove reference");
  Wait(preview, [&] { return preview.Find(ButtonText("Send")).Exists(); }, "Clearing the recovered draft left its send mode active");

  composer.Tap();
  Wait(preview, [&] { return composer.One().focused && preview.ActiveTextInput().has_value(); }, "The replacement run composer did not receive input focus");
  composer.ReplaceText("Wait in a different run");
  TapFormButton(preview, "Send");
  Wait(preview, [&] { return preview.Find(UiSelector::Key("code-scope")).Exists(); }, "The second run did not wait for scope");
  restore.Tap();
  Wait(preview, [&] { return draft.Exists() && !preview.Find(UiSelector::Key("send-mode")).Exists() &&
      preview.Find(ButtonText("Queue message")).Exists(); }, "The restored input could incorrectly steer a different run");
  preview.Find(UiSelector::Key("new-conversation")).Tap();
  Wait(preview, [&] { return recovery_session.Exists() && recovery_session.One().in_viewport; },
      "The active recovery session could not reopen");
  recovery_session.Tap({.device_kind = PointerDeviceKind::Mouse});
  Wait(preview, [&] { return draft.Exists() && preview.Find(ButtonText("Queue message")).Exists(); },
       "Switching conversations lost the recovered input or its destination");
  TapFormButton(preview, "Queue message");
  Wait(preview, [&] { return ShowsText(preview, "1 queued") && !draft.Exists(); }, "The recovery did not create a new queue item");
  if (!calls->empty()) throw std::runtime_error("The queued recovery started before the active task ended");
  TapControl(preview, UiSelector::Key("agent-chat-stop"), "Stop current task");
  Wait(preview, [&] { return preview.Find(UiSelector::Key("code-scope")).Exists() && !ShowsText(preview, "1 queued"); },
       "The queued recovery did not start after the active run ended", 25s);
  auto paths = preview.Find(UiSelector::Key("code-scope"));
  paths.Tap();
  Wait(preview, [&] { return paths.One().focused && preview.ActiveTextInput().has_value(); }, "The queued run scope did not receive input focus");
  paths.ReplaceText("config.txt");
  TapFormButton(preview, "Share files");
  Wait(preview, [&] { return calls->size() == 1; }, "The queued recovery did not reach the model", 25s);
  if (!calls->front().has_supplement || !calls->front().has_quote)
    throw std::runtime_error("The new task did not receive the recovered original text and quote");
}

class UnconfirmedForkStore final : public kit::SessionStore {
public:
  UnconfirmedForkStore(std::shared_ptr<kit::SessionStore> store, std::shared_ptr<bool> interrupt)
      : store_(std::move(store)), interrupt_(std::move(interrupt)) {}

  kit::Async<kit::StoreImage> LoadAsync(std::vector<kit::StoreRead> reads) override {
    return store_->LoadAsync(std::move(reads));
  }

  kit::Async<std::optional<kit::Revision>> FindCommitAsync(kit::CommitId commit) override {
    return store_->FindCommitAsync(std::move(commit));
  }

  kit::Async<kit::Revision> CommitAsync(kit::StoreTransaction request) override {
    if (*interrupt_ && std::ranges::any_of(request.writes, [](const auto& write) {
          return write.key.starts_with("workspace-fork:");
        })) {
      *interrupt_ = false;
      co_return kit::AgentResult<kit::Revision>::Failure({
          .code = kit::ErrorCode::CommitUncertain, .message = "The worktree session commit was not confirmed"});
    }
    co_return co_await store_->CommitAsync(std::move(request));
  }

private:
  std::shared_ptr<kit::SessionStore> store_;
  std::shared_ptr<bool> interrupt_;
};

struct ToolResultInterruption {
  kit::SessionId target;
  kit::ToolCallId call;
  bool happened = false;
};

class UnconfirmedToolResultStore final : public kit::SessionStore {
public:
  UnconfirmedToolResultStore(std::shared_ptr<kit::SessionStore> store, std::shared_ptr<ToolResultInterruption> interrupt,
                            std::function<File(const kit::ToolCallId&)> evidence)
      : store_(std::move(store)), interrupt_(std::move(interrupt)), evidence_(std::move(evidence)) {}

  kit::Async<kit::StoreImage> LoadAsync(std::vector<kit::StoreRead> reads) override {
    return store_->LoadAsync(std::move(reads));
  }

  kit::Async<std::optional<kit::Revision>> FindCommitAsync(kit::CommitId commit) override {
    return store_->FindCommitAsync(std::move(commit));
  }

  kit::Async<kit::Revision> CommitAsync(kit::StoreTransaction request) override {
    if (!interrupt_->happened && !interrupt_->call.value.empty() && std::ranges::any_of(request.writes, [&](const auto& write) {
          if (write.collection != "agentkit.session" || write.key != interrupt_->target.value || !write.data ||
              !evidence_(interrupt_->call).Exists()) return false;
          const auto* bytes = reinterpret_cast<const std::uint8_t*>(write.data->data());
          const auto document = nlohmann::json::from_cbor(bytes, bytes + write.data->size());
          return std::ranges::any_of(document.at("session").at("data").at("tools"), [&](const auto& tool) {
            const auto state = tool.at("state").template get<kit::ToolCallState>();
            return tool.at("id").template get<std::string>() == interrupt_->call.value &&
                (state == kit::ToolCallState::Succeeded || state == kit::ToolCallState::PartiallyApplied);
          });
        })) {
      interrupt_->happened = true;
      co_return kit::AgentResult<kit::Revision>::Failure({.code = kit::ErrorCode::CommitUncertain,
          .message = "The tool outcome commit was interrupted after the host recorded an effect"});
    }
    co_return co_await store_->CommitAsync(std::move(request));
  }

private:
  std::shared_ptr<kit::SessionStore> store_;
  std::shared_ptr<ToolResultInterruption> interrupt_;
  std::function<File(const kit::ToolCallId&)> evidence_;
};

void VerifyWorktreeCopy(const File& root, bool discard = false) {
  const auto code = root.Child("repository");
  const auto copy = root.Child("review checkout");
  const auto occupied = root.Child("occupied");
  const auto scratch = root.Child("git");
  if (root.Exists() && !std::filesystem::is_empty(std::filesystem::u8path(root.Path())))
    throw std::runtime_error("Choose a fresh worktree acceptance directory");
  if (!code.CreateDirectories() || !scratch.CreateDirectories() || !occupied.CreateDirectories())
    throw std::runtime_error("Could not create the Git fixture");
  WriteFixture(occupied.Child("keep.txt"), "existing user data");
  const auto git = [&](const File& folder, std::vector<std::string> args) {
    auto result = LiveTake(agentkit_preview::RunGit(scratch, std::filesystem::u8path(folder.Path()), std::move(args)));
    if (result.exit_code != 0) throw std::runtime_error(result.output);
    while (!result.output.empty() && (result.output.back() == '\n' || result.output.back() == '\r')) result.output.pop_back();
    return result.output;
  };
  const auto commit = [&](const char* message) {
    git(code, {"-c", "user.name=AgentKit", "-c", "user.email=agentkit@example.invalid", "-c", "commit.gpgsign=false",
        "commit", "-m", message});
  };
  git(code, {"init", "-b", "main"});
  git(code, {"config", "--local", "core.autocrlf", "false"});
  WriteFixture(code.Child("config.txt"), "mode=disabled\n");
  WriteFixture(code.Child("notes.txt"), "initial notes\n");
  WriteFixture(code.Child("settings.html"), SettingsPage(false));
  WriteFixture(code.Child(".gitignore"), "ignored-notes.txt\n");
  git(code, {"add", "--", "config.txt", "notes.txt", "settings.html", ".gitignore"});
  commit("Initial workspace");
  const auto pinned = git(code, {"rev-parse", "HEAD"});
  git(code, {"branch", "review/occupied", pinned});
  WriteFixture(code.Child("untracked.txt"), "user notes");
  kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}},
                               std::make_shared<PatchModel>()};
  auto database = root.Child("sessions.sqlite3");
  auto interrupt = std::make_shared<bool>(true);
  Application application{App, {.application_hooks = {MakeCodeTestInstaller(database, code, model, File(AGENTKIT_PREVIEW_CTEST),
      [interrupt](auto store) { return std::make_shared<UnconfirmedForkStore>(std::move(store), interrupt); })}}};
  const auto committed_copy = UiSelector::Text("Enable sample mode (copy)");
  const auto resume_button = ButtonText("Resume copy \xc2\xb7 review/fixed-base");
  const auto open_recovery = [&](UiTest& preview) {
    auto resume = preview.Find(resume_button);
    Wait(preview, [&] { return resume.Exists(); }, "The interrupted copy was not offered for recovery");
    resume.Tap();
  };
  const auto uncertain = UiSelector::Text("The worktree session commit was not confirmed");
  std::string dirty;
  {
    UiTest preview(application, {.viewport = {1120.0F, 920.0F},
        .resource_provider = std::make_shared<PreviewTestResources>()});
    PrepareCodeChange(preview, "Enable sample mode");
    CheckText(code.Child("config.txt"), "mode=disabled\n");
    auto source = preview.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text("Enable sample mode"));
    Wait(preview, [&] { return source.Count() == 1 && source.One().key.has_value(); },
        "The source worktree session is unavailable");
    const auto session = std::get<std::string>(*source.One().key);
    TapControl(preview, UiSelector::Key("session-actions/" + session), "Open source session actions");
    auto action = preview.Find(UiSelector::Text("Copy to worktree"));
    Wait(preview, [&] { return action.Exists() && action.One().in_viewport; }, "The worktree action did not open");
    action.Tap();
    auto destination = preview.Find(UiSelector::Key("worktree-directory"));
    auto branch = preview.Find(UiSelector::Key("worktree-branch"));
    const auto review_at = [&](const File& path, const char* name) {
      Wait(preview, [&] { return destination.Exists() && branch.Exists(); }, "The worktree fields are unavailable");
      destination.Tap();
      destination.ReplaceText(path.Path());
      branch.Tap();
      branch.ReplaceText(name);
      TapFormButton(preview, "Review worktree");
    };
    const auto rejected = [&](const char* message) {
      TapFormButton(preview, "Create worktree and copy");
      Wait(preview, [&] { return preview.Find(UiSelector::Text(message)).Exists(); }, message);
      TapFormButton(preview, "Edit details");
    };
    if (!discard) {
      review_at(occupied, "review/fixed-base");
      rejected("The worktree destination is already occupied");
      CheckText(occupied.Child("keep.txt"), "existing user data");
      review_at(copy, "review/occupied");
      rejected("The target branch already exists");
      if (copy.Exists()) throw std::runtime_error("A failed plan created the worktree destination");
    }
    review_at(copy, "review/fixed-base");
    auto reviewed = preview.Find(UiSelector::Text("Commit\n" + pinned));
    Wait(preview, [&] { return reviewed.Exists() && reviewed.One().in_viewport; }, "The fixed commit was not shown");
    if (copy.Exists()) throw std::runtime_error("Reviewing the worktree created its destination");
    WriteFixture(code.Child("advanced.txt"), "new HEAD");
    git(code, {"add", "--", "advanced.txt"});
    commit("Advance source after preview");
    WriteFixture(code.Child("staged.txt"), "staged after preview");
    git(code, {"add", "--", "staged.txt"});
    WriteFixture(code.Child("notes.txt"), "user edit in source\n");
    dirty = git(code, {"status", "--porcelain", "-z"});
    TapFormButton(preview, "Create worktree and copy");
    Wait(preview, [&] { return preview.Find(uncertain).Exists(); },
        "The uncertain session commit was not reported");
    if (preview.Find(committed_copy).Exists() || !copy.Exists() ||
        git(code, {"worktree", "list", "--porcelain"}).find("locked AgentKit:") == std::string::npos)
      throw std::runtime_error("An unconfirmed copy was published or lost its Git ownership record");
    if (discard) {
      TapFormButton(preview, "Close");
      Wait(preview, [&] { return !preview.Find(ButtonText("Create worktree and copy")).Exists(); },
          "The initial copy dialog did not close");
      open_recovery(preview);
      TapFormButton(preview, "Discard copy");
      TapFormButton(preview, "Remove checkout");
      Wait(preview, [&] { return preview.Find(uncertain).Exists(); }, "Cleanup did not preserve the unknown commit");
      if (!copy.Exists()) throw std::runtime_error("Cleanup removed a checkout with an unknown commit");
    }
  }
  if (discard) {
    const auto plans = root.Child("worktree-plans");
    std::string id;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::u8path(plans.Path()))) {
      if (entry.path().extension() == ".owner") id = entry.path().stem().string();
    }
    if (id.empty()) throw std::runtime_error("Missing checkout owner");
    const auto registry = root.Child("workspaces").Child(id + ".workspace");
    auto registered = registry.ReadString();
    if (!registered.Succeeded()) throw std::runtime_error("Could not read the prepared workspace registration");
    const auto discarded = plans.Child(id + ".discarded");
    const auto isolated = root.Child(".agentkit-cleanup-" + id);
    const auto ignored = copy.Child("ignored-notes.txt");
    WriteFixture(ignored, "Keep ignored user data");
    {
      UiTest preview(application, {.viewport = {1120.0F, 920.0F}});
      open_recovery(preview);
      TapFormButton(preview, "Discard copy");
      TapFormButton(preview, "Remove checkout");
      auto preserved = preview.Find(UiSelector::Text("The checkout contains changes or extra files and was kept"));
      Wait(preview, [&] { return preserved.Exists(); }, "Ignored files did not prevent cleanup");
      CheckText(ignored, "Keep ignored user data");
      if (!ignored.Delete()) throw std::runtime_error("Could not reset the worktree test fixture");
      if (!isolated.CreateDirectories()) throw std::runtime_error("Could not create the cleanup conflict fixture");
      const auto other = isolated.Child("keep.txt");
      WriteFixture(other, "Unrelated directory");
      TapFormButton(preview, "Remove checkout");
      auto collision = preview.Find(UiSelector::Text("The cleanup directory is already occupied"));
      Wait(preview, [&] { return collision.Exists(); }, "An occupied cleanup directory was not reported");
      CheckText(other, "Unrelated directory");
      if (!copy.Exists() || !other.Delete() || !std::filesystem::remove(std::filesystem::u8path(isolated.Path())))
        throw std::runtime_error("Cleanup affected the original checkout or could not reset the isolated fixture");
      TapFormButton(preview, "Remove checkout");
      Wait(preview, [&] { return discarded.Exists() && !preview.Find(resume_button).Exists(); },
          "The abandoned checkout was not removed");
      if (copy.Exists() || isolated.Exists() || registry.Exists() || preview.Find(committed_copy).Exists() ||
          !PendingConversation(preview, "Enable sample mode").Exists() ||
          git(code, {"status", "--porcelain", "-z"}) != dirty ||
          git(code, {"rev-parse", "refs/heads/review/fixed-base"}) != pinned)
        throw std::runtime_error("Cleanup changed the source or left a published copy");
    }
    // Reconstruct the interrupted state after Git removal and before workspace unregistration.
    if (!discarded.Delete()) throw std::runtime_error("Could not reset the cleanup receipt fixture");
    WriteFixture(registry, registered.Value());
    {
      UiTest preview(application, {.viewport = {1120.0F, 920.0F}});
      auto finish = preview.Find(ButtonText("Finish cleanup \xc2\xb7 review/fixed-base"));
      Wait(preview, [&] { return finish.Exists(); }, "Partially finished cleanup did not survive restart");
      finish.Tap();
      TapFormButton(preview, "Remove checkout");
      Wait(preview, [&] { return discarded.Exists() && !finish.Exists(); }, "Cleanup did not settle after restart");
      if (copy.Exists() || isolated.Exists() || registry.Exists() || preview.Find(committed_copy).Exists())
        throw std::runtime_error("Resuming cleanup recreated or retained the abandoned copy");
    }
    std::cout << "Preview worktree cleanup, ignored-file protection, and restart passed\n";
    return;
  }
  {
    UiTest preview(application, {.viewport = {1120.0F, 920.0F}});
    auto resume = preview.Find(ButtonText("Resume copy \xc2\xb7 review/fixed-base"));
    Wait(preview, [&] { return resume.Exists(); }, "The interrupted copy was not offered after restart");
    resume.Tap();
    TapFormButton(preview, "Create worktree and copy");
    auto created = preview.Find(committed_copy);
    Wait(preview, [&] { return created.Exists() && !resume.Exists(); }, "The recovered worktree conversation did not open");
    if (!PendingConversation(preview, "Enable sample mode").Exists())
      throw std::runtime_error("Copying the conversation changed the source approval");
    if (git(copy, {"rev-parse", "HEAD"}) != pinned || git(copy, {"branch", "--show-current"}) != "review/fixed-base" ||
        !git(copy, {"status", "--porcelain", "-z"}).empty() || git(code, {"status", "--porcelain", "-z"}) != dirty ||
        copy.Child("advanced.txt").Exists() || copy.Child("staged.txt").Exists() || copy.Child("untracked.txt").Exists() ||
        git(code, {"worktree", "list", "--porcelain"}).find("locked AgentKit:") != std::string::npos)
      throw std::runtime_error("The destination did not use a clean checkout of the approved commit");
    CheckText(copy.Child("config.txt"), "mode=disabled\n");
    CheckText(copy.Child("notes.txt"), "initial notes\n");
    CheckText(code.Child("notes.txt"), "user edit in source\n");
  }
  {
    UiTest preview(application, {.viewport = {1120.0F, 920.0F}});
    auto created = preview.Find(committed_copy);
    Wait(preview, [&] { return created.Exists(); }, "The worktree conversation was not restored");
    created.Tap();
    auto composer = preview.Find(UiSelector::Key("composer"));
    Wait(preview, [&] { return composer.Exists(); }, "The copied conversation did not open after restart");
    if (preview.Find(ButtonText("Approve")).Exists())
      throw std::runtime_error("The copied conversation inherited approval from the source");
    composer.Tap();
    composer.ReplaceText("Enable mode in the copied workspace");
    TapFormButton(preview, "Send");
    SubmitWorkspaceScope(preview);
    CheckText(copy.Child("config.txt"), "mode=disabled\n");
    TapFormButton(preview, "Approve");
    Wait(preview, [&] { return preview.Find(UiSelector::Text("Run workspace tests")).Exists(); },
        "The approved edit in the worktree did not finish");
    CheckText(copy.Child("config.txt"), "mode=enabled\n");
    CheckText(code.Child("config.txt"), "mode=disabled\n");
    CheckText(code.Child("notes.txt"), "user edit in source\n");
  }
  std::cout << "Preview Git worktree fork, fixed commit, and restart passed\n";
}

void PrepareReleaseTarget(UiTest& preview) {
  ChooseDraftAssistant(preview, "PPT");
  SendNewConversation(preview, "Workspace release slides\nReview the outline first");
  Wait(preview, [&] { return preview.Find(UiSelector::Key("open-ppt-form")).Exists(); }, "Missing initial PPT outline review");
  preview.Find(UiSelector::Key("agent-chat-stop")).Tap();
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Workspace release slides")).Exists() &&
      !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The existing PPT target is still busy");
}

void SetReleaseSlideCount(UiTest& preview, const char* value, std::initializer_list<const char*> expected_impacts = {},
                          bool complete_automatically = false) {
  auto edit = preview.Find(ButtonText("Edit goal"));
  Wait(preview, [&] { return edit.Exists() && edit.One().enabled; }, "Release goal cannot be edited");
  edit.Tap();
  auto count = preview.Find(UiSelector::Key("goal-slide-count"));
  Wait(preview, [&] { return count.Exists(); }, "Missing release slide count");
  count.Tap();
  count.ReplaceText(value);
  if (complete_automatically) {
    TapControl(preview, UiSelector::Key("goal-confirm-completion"), "Disable completion confirmation");
  }
  preview.Find(ButtonText("Review goal change")).Tap();
  auto apply = preview.Find(ButtonText("Apply goal change"));
  Wait(preview, [&] { return apply.Exists() && apply.One().enabled; }, "The release goal change was not prepared");
  for (const auto* impact : expected_impacts) {
    if (!preview.Find(UiSelector::Text(impact)).Exists())
      throw std::runtime_error(std::string("The goal revision preview omitted: ") + impact);
  }
  apply.Tap();
  const auto expected = std::string(value) + " slides";
  Wait(preview, [&] { return preview.Find(UiSelector::Text(expected)).Exists(); }, "The release slide count was not updated");
}

void StartWorkspaceRelease(const Application& application, const File& config, const File& settings,
    std::string objective, const char* slide_count = nullptr) {
  constexpr auto transition_timeout = 25s;
  UiTest preview(application, {.viewport = {1080.0F, 920.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  PrepareReleaseTarget(preview);
  StartProjectDraft(preview, *config.Parent());
  ChooseDraftAssistant(preview, "General");
  SendNewConversation(preview, std::move(objective));
  auto goal = preview.Find(ButtonText("Goal"));
  Wait(preview, [&] { return goal.Exists(); }, "Release conversation did not open");
  TapComposerItem(preview, "Goal");
  auto enable = preview.Find(ButtonText("Enable"));
  Wait(preview, [&] { return enable.Exists() && enable.One().enabled; }, "The General assistant did not propose the release goal");
  if (slide_count) SetReleaseSlideCount(preview, slide_count);
  enable.Tap();
  auto design = PendingConversation(preview, "Release design");
  auto review = preview.Find(ButtonText("Review design"));
  try {
    Wait(preview, [&] { return design.Exists() && design.One().in_viewport; },
        "The release design did not request approval", transition_timeout);
    design.Tap();
    Wait(preview, [&] { return review.Exists() && review.One().in_viewport; }, "Release design not ready for review");
  } catch (...) {
    static_cast<void>(config.Parent()->Child("release-design.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
    throw;
  }
  review.Tap();
  preview.Find(ButtonText("Approve design")).Tap();
  auto code = PendingConversation(preview, "Release implementation");
  Wait(preview, [&] { return code.Exists(); }, "The release implementation did not request workspace scope", transition_timeout);
  code.Tap();
  SubmitWorkspaceScope(preview);
  CheckText(config, "mode=disabled\n");
  CheckText(settings, SettingsPage(false));
  TapReviewCard(preview, "Review attachment 2");
  const auto diff = preview.Find(UiSelector::Key("artifact-text"));
  Wait(preview, [&] { return diff.Exists() && diff.One().in_viewport; }, "The release patch did not open in review");
  auto tabs = preview.Find(UiSelector::Key("review-attachments"));
  tabs.Find(UiSelector::Text("Design source")).Tap();
  const auto artboard = preview.Find(UiSelector::Key("design-source-artboard"));
  const auto approval = preview.Find(ButtonText("Approve reviewed change"));
  Wait(preview, [&] { return artboard.Exists() && artboard.One().in_viewport && tabs.Exists() && approval.Exists(); },
      "The approved design source did not stay in the patch review");
  CheckText(config, "mode=disabled\n");
  CheckText(settings, SettingsPage(false));
  tabs.Find(UiSelector::Text("settings.html")).Tap();
  Wait(preview, [&] { return diff.Exists() && ReviewedDiff(preview).starts_with("settings.html\n"); },
      "The code review did not return to the selected file");
  approval.Tap();
  auto verification = PendingConversation(preview, "Verify Release implementation");
  Wait(preview, [&] { return verification.Exists(); }, "The code assistant did not open independent verification", transition_timeout);
  CheckText(config, "mode=enabled\n");
  CheckText(settings, SettingsPage(true));
}

void RejectIncompleteVerification(const Application& application, const File& tested, const char* title, bool tests_passed,
    const std::shared_ptr<kit::AgentRuntime>& runtime, const std::optional<TaskScope>& tasks) {
  UiTest preview(application, {.viewport = {1080.0F, 920.0F}});
  auto verification = PendingConversation(preview, "Verify Release implementation");
  Wait(preview, [&] { return verification.Exists(); }, "Missing verification for the failing release");
  verification.Tap();
  auto ctest = preview.Find(UiSelector::Text("Run workspace tests"));
  Wait(preview, [&] { return ctest.Exists(); }, "Missing test plan for the failing release");
  preview.Find(ButtonText("Approve")).Tap();
  Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Failed verification did not settle");
  if (tests_passed) {
    CheckText(tested, "verified");
    Wait(preview, [&] { return ShowsText(preview, "The workspace tests did not produce the required implementation screenshot"); },
        "The verification did not report the missing screenshot");
  }
  Wait(preview, [&] { return runtime && tasks; }, "The verification runtime was not available");
  std::shared_ptr<const kit::SessionSnapshot> snapshot;
  tasks->Launch([&]() -> Task<void> {
    const auto list = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
    const auto entry = std::ranges::find(list.sessions, "Verify Release implementation", &kit::SessionSummary::title);
    if (entry == list.sessions.end()) co_return;
    const auto conversation = LiveTake(co_await runtime->Sessions().OpenAsync(entry->id));
    snapshot = conversation->Snapshot();
  });
  Wait(preview, [&] { return bool(snapshot); }, "The verification conversation could not be inspected");
  const auto test = std::ranges::find_if(snapshot->tools, [](const auto& tool) { return tool.tool.id == agentkit_preview::RunCodeTests; });
  if (test == snapshot->tools.end()) throw std::runtime_error("The verification did not record a CTest call");
  try {
    static_cast<void>(RevealChatTool(preview, *snapshot, test->id));
    CheckCTestDisclosure(preview, tests_passed ? "100% tests passed" : "Intentional workspace verification failure");
  } catch (...) {
    static_cast<void>(tested.Parent()->Child("verification-log.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
    throw;
  }
  auto general = ConversationRow(preview, title);
  Wait(preview, [&] { return general.Exists(); }, "The failing release conversation disappeared");
  general.Tap();
  auto goal = preview.Find(ButtonText("Goal"));
  Wait(preview, [&] { return goal.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Failed verification did not reach the goal");
  TapComposerItem(preview, "Goal");
  Wait(preview, [&] { return preview.Find(ButtonText("Resume")).Exists(); }, "Failed verification did not block the release goal");
  if (tested.Exists() != tests_passed || PendingConversation(preview, "Workspace release slides").Exists() ||
      preview.Find(ButtonText("Open completion approval")).Exists()) {
    throw std::runtime_error("A failed verification reached publication or completion approval");
  }
}

void ReviseWorkspaceRelease(const Application& application, const File& tested, const File& old_output) {
  constexpr auto transition_timeout = 25s;
  UiTest preview(application, {.viewport = {1080.0F, 920.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  auto verification = PendingConversation(preview, "Verify Release implementation");
  Wait(preview, [&] { return verification.Exists(); }, "Verification approval did not survive restart");
  verification.Tap();
  auto ctest = preview.Find(UiSelector::Text("Run workspace tests"));
  Wait(preview, [&] { return ctest.Exists(); }, "Missing scoped test plan after restart");
  if (tested.Exists()) throw std::runtime_error("The release ran CTest before approval");
  preview.Find(ButtonText("Approve")).Tap();
  Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Release verification did not finish", transition_timeout);
  CheckText(tested, "verified");
  auto ppt = PendingConversation(preview, "Workspace release slides");
  Wait(preview, [&] { return ppt.Exists(); }, "Verified implementation did not unlock the existing PPT conversation", transition_timeout);
  ppt.Tap();
  OpenPptForm(preview, UiSelector::Key("ppt-audience"));
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Goal requires 10 slides.")).Exists(); }, "The first PPT run did not use the ten-slide definition");
  TapFormButton(preview, "Draft outline");
  OpenPptForm(preview, UiSelector::Key("slide-title-0"));
  Wait(preview, [&] { return preview.Find(UiSelector::Text("1 / 10")).Exists(); }, "The ten-slide outline was not prepared");
  TapFormButton(preview, "Confirm outline");
  OpenPptForm(preview, UiSelector::Key("ppt-file_name"));
  auto name = preview.Find(UiSelector::Key("ppt-file_name"));
  Wait(preview, [&] { return name.Exists(); }, "The original deck did not reach its export form");
  name.Tap();
  name.ReplaceText("WorkspaceReleaseBeforeEdit.pptx");
  TapFormButton(preview, "Review export");
  auto approval = preview.Find(UiSelector::Text("Export PowerPoint"));
  Wait(preview, [&] { return approval.Exists(); }, "The ten-slide export did not reach approval");
  if (old_output.Exists()) throw std::runtime_error("The old export ran before approval");
  preview.Find(UiSelector::Text("Workspace release: Ship settings")).Tap();
  auto goal = preview.Find(ButtonText("Goal"));
  Wait(preview, [&] { return goal.Exists(); }, "The release goal could not be reopened");
  TapComposerItem(preview, "Goal");
  SetReleaseSlideCount(preview, "5", {"1 linked runs will stop for this revision."});
  if (old_output.Exists()) throw std::runtime_error("The original export ran when the goal changed");
}

void ReviewReleasedDesignImpact(UiTest& preview, const File& edited);

void FinishWorkspaceRelease(const Application& application, const File& tested, const File& output, const File& old_output) {
  UiTest preview(application, {.viewport = {1080.0F, 920.0F}});
  auto ppt = PendingConversation(preview, "Workspace release slides");
  Wait(preview, [&] { return ppt.Exists(); }, "The new revision did not resume after restart");
  ppt.Tap();
  OpenPptForm(preview, UiSelector::Key("ppt-audience"));
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Goal requires 5 slides.")).Exists(); }, "Restart exposed the old goal instead of the five-slide brief");
  if (preview.Find(UiSelector::Text("Export PowerPoint")).Exists() || old_output.Exists()) {
    throw std::runtime_error("The old export approval was restored");
  }
  CheckText(tested, "verified");
  TapFormButton(preview, "Draft outline");
  OpenPptForm(preview, UiSelector::Key("slide-title-0"));
  Wait(preview, [&] { return preview.Find(UiSelector::Text("1 / 5")).Exists(); },
      "The five-slide release outline did not appear after submitting the revised brief", 25s);
  TapFormButton(preview, "Confirm outline");
  OpenPptForm(preview, UiSelector::Key("ppt-file_name"));
  auto name = preview.Find(UiSelector::Key("ppt-file_name"));
  Wait(preview, [&] { return name.Exists(); }, "Release PPTX did not reach the export form");
  for (int page = 1; page < 5; ++page) TapFormButton(preview, "Next slide");
  auto screenshot = preview.Find(UiSelector::Type<Image>());
  Wait(preview, [&] { return screenshot.Exists(); }, "The approved implementation screenshot did not load in the slide preview");
  if (!name.One().in_viewport) {
    name = preview.Find(UiSelector::Key("ppt-form-scroll")).ScrollUntil(UiSelector::Key("ppt-file_name"), {.step = {0.0F, 94.0F}});
  }
  name.Tap();
  name.ReplaceText("WorkspaceRelease.pptx");
  TapFormButton(preview, "Review export");
  auto approve = preview.Find(ButtonText("Approve"));
  Wait(preview, [&] { return approve.Exists() && approve.One().in_viewport; }, "Missing release export approval");
  if (output.Exists()) throw std::runtime_error("Release PPTX was exported before approval");
  approve.Tap();
  auto general = PendingConversation(preview, "Workspace release: Ship settings");
  Wait(preview, [&] { return general.Exists() && output.Exists(); }, "Release did not reach completion approval", 25s);
  auto deck = archive::ArchiveReader::Open(output);
  if (!deck.Succeeded()) throw std::runtime_error(deck.Error().message);
  if (ReadPart(deck.Value(), "ppt/slides/slide1.xml").find("Save changes") == std::string::npos ||
      ReadPart(deck.Value(), "ppt/slides/slide5.xml").find("Workspace tests passed") == std::string::npos ||
      deck->ReadEntry("ppt/slides/slide6.xml").Succeeded() || old_output.Exists()) {
    throw std::runtime_error("Release PPTX does not reflect the approved design and verification");
  }
  CheckReleaseScreenshot(deck.Value(), *output.Parent()->Parent(), "slide5");
  general.Tap();
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Complete goal")).Exists(); }, "Missing final goal approval");
  approve.Tap();
  TapComposerItem(preview, "Goal");
  Wait(preview, [&] { return preview.Find(UiSelector::Text("Completed")).Exists(); }, "The verified release goal did not complete");

  ReviewReleasedDesignImpact(preview, tested.Parent()->Child("settings.html"));
}

void ReviewReleasedDesignImpact(UiTest& preview, const File& edited) {
  const auto design = ConversationRow(preview, "Release design");
  Wait(preview, [&] { return design.Count() == 1 && design.One().in_viewport; },
      "The published release design was not visible in the conversation list");
  ClickPreviewMouse(preview, design.One().visible_bounds);
  const auto heading = preview.Find(UiSelector::Key("agent-chat-heading")).Find(UiSelector::Text("Release design"));
  try {
    Wait(preview, [&] { return heading.Exists() && !preview.Find(UiSelector::Key("goal-panel")).Exists(); },
        "Selecting the release design did not switch away from the completed goal");
    OpenDesignDetails(preview, 1, -95.0F);
  } catch (...) {
    static_cast<void>(edited.Parent()->Child("released-design-navigation.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
    throw;
  }
  TapControl(preview, UiSelector::Key("design-node/save"), "The released save layer was unavailable", "design-layers-list");
  auto inspect = preview.Find(ButtonText("Inspect impact"));
  Wait(preview, [&] { return inspect.Exists() && inspect.One().in_viewport; }, "The published design did not offer an impact query");
  inspect.Tap();
  auto settings_part = preview.Find(ButtonText("Review settings.html"));
  auto config_part = preview.Find(ButtonText("Review config.txt"));
  Wait(preview, [&] {
    return settings_part.Exists() && preview.Find(ButtonText("Review slide 5 / Verification")).Exists() &&
        preview.Find(UiSelector::Text("Implementation screenshot  v1 (approximate scope)")).Exists();
  },
      "The save node did not lead to the changed settings page and verification slide");
  if (config_part.Exists()) throw std::runtime_error("The save node incorrectly affected the product mode configuration");
  const auto open_impact = [&](const char* label) {
    auto link = preview.Find(ButtonText(label));
    if (!link.One().in_viewport) {
      link = preview.Find(UiSelector::Key("design-review-scroll")).ScrollUntil(ButtonText(label), {.step = {0.0F, 130.0F}});
    }
    link.Tap();
  };
  WriteFixture(edited, "New local edits after the release");
  open_impact("Review settings.html");
  Wait(preview, [&] {
    const auto editors = preview.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).All();
    return std::ranges::any_of(editors, [](const auto& editor) {
      return editor.value.find(" checked> Enabled") != std::string::npos &&
          editor.value.find("> Disabled") != std::string::npos && editor.value.find("New local edits") == std::string::npos;
    });
  }, "The link did not open the applied file's recorded diff");
  CheckText(edited, "New local edits after the release");
  TapFormButton(preview, "Close review");
  Wait(preview, [&] { return settings_part.Exists() && settings_part.One().focused; },
      "Returning from an affected file did not restore the source node's impact action");
  open_impact("Review Implementation screenshot");
  Wait(preview, [&] { return preview.Find(UiSelector::Type<Image>()).Exists(); },
      "The approximate impact did not open the original screenshot");
  TapFormButton(preview, "Close review");
  open_impact("Review slide 5 / Verification");
  Wait(preview, [&] { return ShowsText(preview, "5 / 5") && ShowsText(preview, "Workspace tests passed"); },
      "The design impact did not open the published verification slide");
  TapFormButton(preview, "Close review");
  TapControl(preview, UiSelector::Key("design-node/mode"), "The released mode layer was not available",
      "design-review-scroll", -130.0F);
  inspect.Tap();
  Wait(preview, [&] { return config_part.Exists() && settings_part.Exists(); }, "The mode node did not locate both of its changed files");
}

void VerifyStoredReleaseImpact(const File& root) {
  const auto database = root.Child("sessions.sqlite3");
  if (!database.Exists() || !root.Child("exports").Child("WorkspaceRelease.pptx").Exists())
    throw std::runtime_error("Use the directory from a completed release acceptance run");
  const auto workspace = root.Child("code");
  CheckText(workspace.Child("tested.txt"), "verified");
  const auto settings = workspace.Child("settings.html");
  const auto enabled = SettingsPage(true);
  const auto before = settings.ReadString();
  if (!before.Succeeded() || (before.Value() != enabled && before.Value() != "New local edits after the release"))
    throw std::runtime_error("The directory does not contain the release test's settings page");
  const kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}},
                                    std::make_shared<PatchModel>()};
  const Application application{App, {.application_hooks = {MakeCodeTestInstaller(database, workspace,
      model, File(AGENTKIT_PREVIEW_CTEST))}}};
  UiTest preview(application, {.viewport = {1080.0F, 920.0F}});
  ReviewReleasedDesignImpact(preview, settings);
}

enum class PublicationInterruption { None, Design, Presentation };

void VerifyUnpublishedAdoption(UiTest& ui, const std::shared_ptr<kit::AgentRuntime>& runtime, const std::optional<TaskScope>& tasks,
    const char* title, const char* criteria, const ToolResultInterruption& interrupted, kit::ArtifactRef baseline,
    const kit::ForkCandidate& candidate, const File& staged, bool presentation) {
  Wait(ui, [&] { return runtime && tasks; }, "Publication recovery did not start");
  std::shared_ptr<kit::Conversation> target;
  const kit::ArtifactRef unpublished{baseline.id, baseline.version + 1};
  const auto inspect = [&](std::function<Task<void>()> action) {
    bool done = false;
    std::string error;
    tasks->Launch([&]() -> Task<void> {
      try { co_await action(); }
      catch (const std::exception& failure) { error = failure.what(); }
      done = true;
    });
    Wait(ui, [&] { return done; }, "The publication check did not finish");
    if (!error.empty()) throw std::runtime_error(error);
  };
  kit::ArtifactPreview original_preview;
  inspect([&]() -> Task<void> {
    target = LiveTake(co_await runtime->Sessions().OpenAsync(interrupted.target));
    const auto snapshot = target->Snapshot();
    const auto call = std::ranges::find(snapshot->tools, interrupted.call, &kit::ToolCallSnapshot::id);
    if (snapshot->artifacts != std::vector{baseline} || call == snapshot->tools.end() || !call->issued_targets ||
        call->state != kit::ToolCallState::ResultUnknown)
      throw std::runtime_error("The interrupted adoption did not retain the original published version and call");
    const auto absent = co_await runtime->Artifacts().ReadAsync(unpublished);
    if (absent.Succeeded() || absent.Error().code != kit::ErrorCode::NotFound)
      throw std::runtime_error("The private staged file appeared as a registered version");
    original_preview = LiveTake(co_await runtime->Artifacts().PreviewAsync(baseline));
    if (presentation) {
      const auto selected = LiveTake(co_await agentkit_preview::ReadPresentationBytes(runtime, candidate.artifacts.front()));
      const auto bytes = staged.ReadBytes();
      if (!bytes.Succeeded() || bytes.Value() != selected) throw std::runtime_error("The original call did not stage the exact approved deck");
    } else {
      const auto bytes = staged.ReadString();
      if (!bytes.Succeeded()) throw std::runtime_error("The original call did not stage the approved design");
      const auto board = nlohmann::json::parse(bytes.Value());
      if (board.at("title").get<std::string>() != "Compact navigation")
        throw std::runtime_error("The original call did not stage the approved design");
    }
  });
  auto row = ConversationRow(ui, title);
  Wait(ui, [&] { return row.Exists() && row.One().in_viewport; }, "The target conversation did not reopen");
  row.Tap();
  TapFormButton(ui, "Compare alternatives");
  TapFormButton(ui, criteria);
  auto action = ui.Find(UiSelector::Key("comparison-adopt/" + candidate.id.value));
  TapFormButton(ui, "Check adoption result");
  Wait(ui, [&] { return ShowsText(ui, "Verified: no changes applied"); }, "The unregistered version was not reconciled as unpublished");
  const auto reconciled = target->Snapshot();
  const auto prior = std::ranges::find(reconciled->tools, interrupted.call, &kit::ToolCallSnapshot::id);
  if (prior == reconciled->tools.end() || prior->state != kit::ToolCallState::Failed || !prior->reconciliation ||
      prior->effects.size() != 1 || prior->effects.front().state != kit::ResourceEffectState::Unchanged ||
      reconciled->artifacts != std::vector{baseline})
    throw std::runtime_error("Reconciliation changed the target version or lost the no-write result");
  Wait(ui, [&] { return action.Exists() && action.One().in_viewport && action.One().enabled; }, "The reconciled candidate could not be submitted again");
  action.Tap({.device_kind = PointerDeviceKind::Mouse});
  const auto preview = presentation ? "Review PowerPoint adoption" : "Review design adoption";
  Wait(ui, [&] { return ShowsText(ui, preview); }, "The new adoption did not request a fresh approval");
  if (target->Snapshot()->artifacts != std::vector{baseline}) throw std::runtime_error("The new adoption published before approval");
  TapFormButton(ui, "Approve");
  Wait(ui, [&] { return target->Snapshot()->artifacts.size() == 2 && !target->Snapshot()->summary.active_run; },
      "The approved retry did not publish a version");
  inspect([&]() -> Task<void> {
    const auto result = LiveTake(co_await runtime->Artifacts().ReadAsync(unpublished));
    const auto visible = LiveTake(co_await runtime->Artifacts().PreviewAsync(unpublished));
    const auto selected = LiveTake(co_await runtime->Artifacts().PreviewAsync(candidate.artifacts.front()));
    const auto still_original = LiveTake(co_await runtime->Artifacts().PreviewAsync(baseline));
    if (!result.call || result.call == interrupted.call || visible.structured != selected.structured ||
        still_original.structured != original_preview.structured ||
        std::ranges::none_of(result.dependencies, [&](const auto& dependency) {
          return dependency.input.source == kit::SourceRef{candidate.artifacts.front()};
        })) throw std::runtime_error("The new version did not retain the selected content, original version and new call");
    if (presentation) {
      const auto adopted = LiveTake(co_await agentkit_preview::ReadPresentationBytes(runtime, unpublished));
      const auto original_stage = staged.ReadBytes();
      if (!original_stage.Succeeded() || adopted != original_stage.Value())
        throw std::runtime_error("The newly published deck differed from the candidate package");
    }
  });
}

void VerifyForkReview(const File& directory, PublicationInterruption scenario = PublicationInterruption::None) {
  const auto workspace = directory.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the comparison workspace");
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  const auto interruption = std::make_shared<ToolResultInterruption>();
  const auto staged_output = [directory, scenario](const kit::ToolCallId& call) {
    if (scenario == PublicationInterruption::Design) return directory.Child("designs").Child(call.value + ".design.json");
    return directory.Child("presentations").Child("adopted-" + call.value + ".pptx");
  };
  PreviewStoreAdapter adapt_store;
  if (scenario != PublicationInterruption::None) adapt_store = [interruption, staged_output](auto store) {
    return std::make_shared<UnconfirmedToolResultStore>(std::move(store), interruption, staged_output);
  };
  const auto hook = MakeRunSettingsTestInstaller(directory.Child("sessions.sqlite3"), workspace, {},
      [&](auto started, std::optional<kit::WorkspaceId>, kit::ProjectId) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      }, true, std::move(adapt_store));
  const Application app{App, {.application_hooks = {hook}}};
  constexpr auto title = "Comparison requirements";
  constexpr auto ppt_criteria = "Use the approved settings design";
  constexpr auto design_criteria = "Compare navigation approaches";
  constexpr auto deck_title = "Rollout comparison target";
  constexpr auto deck_criteria = "Compare two rollout presentations";
  const auto exports = directory.Child("exports");
  std::vector<kit::CandidateId> design_candidates;
  std::string adopted_name;
  kit::ArtifactRef interrupted_baseline;
  kit::ForkCandidate interrupted_candidate;
  const auto run_comparisons = [&] {
    UiTest ui(app, {.viewport = {1080.0F, 900.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    Wait(ui, [&] { return runtime && tasks; }, "Comparison workspace did not start");
    ChooseDraftAssistant(ui, "Design");
    auto composer = ui.Find(UiSelector::Key("new-conversation-composer"));
    FocusPreviewEditor(ui, composer, "The comparison draft did not receive focus");
    composer.ReplaceText(title);
    TapFormButton(ui, "Send");
    Wait(ui, [&] { return ui.Find(ReviewCard("Review artifact v1")).Exists() && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
        "The comparison source did not settle");

    std::shared_ptr<kit::Conversation> target;
    kit::ArtifactRef baseline;
    std::string error;
    tasks->Launch([&]() -> Task<void> {
      try {
        const auto listed = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
        const auto source = std::ranges::find(listed.sessions, std::string(title), &kit::SessionSummary::title);
        if (source == listed.sessions.end()) throw std::runtime_error("The source session is unavailable");
        target = LiveTake(co_await runtime->Sessions().OpenAsync(source->id));
        baseline = target->Snapshot()->artifacts.back();
      } catch (const std::exception& failure) { error = failure.what(); }
    });
    Wait(ui, [&] { return target || !error.empty(); }, "The source session could not be inspected");
    if (!error.empty()) throw std::runtime_error(error);
    auto source_id = target->Snapshot()->summary.id;
    const auto read_review = [&](std::string criteria, bool ready) {
      std::optional<kit::ForkReviewSnapshot> review;
      tasks->Launch([&]() -> Task<void> {
        try {
          for (int attempt = 0; attempt < 120; ++attempt) {
            auto summaries = co_await runtime->ForkReviews().ListComparisonsAsync(source_id);
            if (summaries.Succeeded()) {
              const auto found = std::ranges::find(summaries.Value(), kit::JsonValue{criteria}, &kit::ForkReviewSummary::criteria);
              if (found != summaries->end() && (!ready || found->state == kit::ForkReviewState::Ready)) {
                auto loaded = co_await runtime->ForkReviews().ReadComparisonAsync(found->id);
                if (loaded.Succeeded()) { review = std::move(loaded).Value(); co_return; }
                if (loaded.Error().code != kit::ErrorCode::CursorExpired) LiveTake(std::move(loaded));
              }
            } else if (summaries.Error().code != kit::ErrorCode::CursorExpired) {
              LiveTake(std::move(summaries));
            }
            co_await Delay(20ms);
          }
          error = "The comparison query did not settle";
        } catch (const std::exception& failure) { error = failure.what(); }
      });
      Wait(ui, [&] { return review || !error.empty(); }, "Could not find the committed comparison");
      if (!error.empty()) throw std::runtime_error(error);
      return std::move(*review);
    };
    const auto fill = [&](const char* key, const char* value) {
      auto input = ui.Find(UiSelector::Key(key));
      try {
        Wait(ui, [&] { return input.Exists() && input.One().in_viewport && input.One().enabled; }, "The comparison field did not mount");
      } catch (...) {
        static_cast<void>(directory.Child("comparison-field.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
        throw std::runtime_error("The comparison field did not mount: " + std::string(key) + " for " + value);
      }
      FocusPreviewEditor(ui, input, key);
      input.ReplaceText(value);
    };
    const auto start = [&](const char* criteria, const char* first, const char* second) {
      fill("comparison-criteria", criteria);
      fill("comparison-first", first);
      fill("comparison-second", second);
      TapFormButton(ui, "Start comparison");
      Wait(ui, [&] { return ShowsText(ui, "Approve comparison"); }, "The source did not show the comparison approval");
      TapFormButton(ui, "Approve");
      const auto created = read_review(criteria, false);
      TapFormButton(ui, "Compare alternatives");
      TapFormButton(ui, criteria);
      Wait(ui, [&] { return ui.Find(ButtonText("Close comparison")).Exists(); }, "The comparison did not open");
      return created;
    };
    const auto open_branch = [&](const kit::ForkCandidate& candidate) {
      auto open = ui.Find(UiSelector::Key("comparison-open/" + candidate.session.value));
      Wait(ui, [&] { return open.Exists() && open.One().in_viewport; }, "The candidate could not be opened from the comparison");
      open.Tap();
      try {
        Wait(ui, [&] { return ui.Find(ButtonText("Back to comparison")).Exists(); }, "The candidate lost its comparison return action");
      } catch (...) {
        static_cast<void>(directory.Child("comparison-navigation.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
        throw;
      }
    };
    const auto side_by_side = [&](const kit::ForkReviewSnapshot& review) {
      auto left = ui.Find(UiSelector::Key(review.candidates[0].id.value));
      auto right = ui.Find(UiSelector::Key(review.candidates[1].id.value));
      Wait(ui, [&] { return left.Exists() && right.Exists() && left.One().in_viewport && right.One().in_viewport; },
          "The comparison did not show both candidates together");
      if (left.One().bounds.x >= right.One().bounds.x || left.One().bounds.y != right.One().bounds.y)
        throw std::runtime_error("The desktop comparison did not place candidates side by side");
    };
    const auto interrupt_publication = [&](const char* criteria, const kit::ForkCandidate& selected) {
      interruption->target = source_id;
      const auto review = read_review(criteria, false);
      if (!review.adoption_call) throw std::runtime_error("The staged adoption did not have an original call");
      interruption->call = *review.adoption_call;
      interrupted_baseline = baseline;
      interrupted_candidate = selected;
      TapFormButton(ui, "Approve");
      Wait(ui, [&] { return interruption->happened; }, "The adoption was not interrupted between staging and publication");
    };

    auto source_draft = ui.Find(UiSelector::Key("composer"));
    FocusPreviewEditor(ui, source_draft, "The comparison source draft did not receive focus");
    source_draft.ReplaceText("Keep the comparison source draft");
    TapFormButton(ui, "Compare alternatives");
    auto powerpoint = ui.Find(UiSelector::Text("PowerPoint"));
    Wait(ui, [&] { return powerpoint.Exists(); }, "The comparison format selector did not load");
    powerpoint.Tap();
    const auto ppt = start(ppt_criteria, "Operations rollout", "Launch overview");
    for (std::size_t i = 0; i < ppt.candidates.size(); ++i) {
      open_branch(ppt.candidates[i]);
      TapFormButton(ui, "Draft outline");
      OpenPptForm(ui, UiSelector::Key("slide-title-0"));
      fill("slide-title-0", i == 0 ? "Operational milestones" : "Launch impact");
      const auto forward = ui.Find(ButtonText("Next slide"));
      TapFormButton(ui, forward.Exists() && forward.One().enabled ? "Next slide" : "Add slide");
      fill("slide-title-1", i == 0 ? "Readiness checks" : "Release milestones");
      TapFormButton(ui, "Confirm outline");
      TapFormButton(ui, "Back to comparison");
    }
    const auto decks = read_review(ppt_criteria, true);
    if (decks.candidates.size() != 2 || !std::ranges::all_of(decks.candidates, [](const auto& item) {
          return item.state == kit::CandidateState::Ready && item.artifacts.size() == 1 && item.usage.tool_calls == 1;
        }) || decks.candidates[0].artifacts == decks.candidates[1].artifacts)
      throw std::runtime_error("The presentation comparison did not retain both candidate outputs");
    side_by_side(decks);
    const auto candidate = ui.Find(UiSelector::Key(decks.candidates.front().id.value));
    const float candidate_width = candidate.One().bounds.width;
    ui.SetWindowMetrics({.viewport = {1760.0F, 900.0F}});
    Wait(ui, [&] { return candidate.One().bounds.width > candidate_width + 225.0F; },
        "The candidate detail did not use the wider comparison page");
    ui.SetWindowMetrics({.viewport = {1080.0F, 900.0F}});
    ui.Pump();
    Wait(ui, [&] { return ShowsText(ui, "Operational milestones") && ShowsText(ui, "Launch impact"); },
        "Both slide results did not appear together");
    TapFormButton(ui, "Next slide");
    Wait(ui, [&] { return ShowsText(ui, "Readiness checks") && ShowsText(ui, "Release milestones"); },
        "The page controls did not advance both candidates");
    std::set<std::string> titles;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::u8path(directory.Child("presentations").Path()))) {
      if (entry.path().extension() != ".pptx") continue;
      auto deck = archive::ArchiveReader::Open(File(entry.path().u8string()));
      if (!deck.Succeeded()) throw std::runtime_error("The staged candidate did not open as a PPTX");
      const auto xml = ReadPart(deck.Value(), "ppt/slides/slide1.xml");
      for (const auto* header : {"Operational milestones", "Launch impact"}) if (xml.find(header) != std::string::npos) titles.insert(header);
    }
    if (titles.size() != 2 || !std::filesystem::is_empty(std::filesystem::u8path(directory.Child("exports").Path())))
      throw std::runtime_error("Candidate PPTX files did not match the reviewed outlines and staging scope");

    auto back_to_source = ui.Find(UiSelector::Key("comparison/" + source_id.value)).Find(ButtonText("Back to conversation"));
    back_to_source.Tap();
    const auto source_entry = ui.Find(UiSelector::AllOf(UiSelector::Key("comparison-entry"), UiSelector::Focused(true)));
    Wait(ui, [&] { return source_entry.Exists() && source_entry.One().in_viewport && source_draft.Exists() &&
        source_draft.One().value == "Keep the comparison source draft"; },
        "Returning to the source after visiting a branch did not restore its comparison entry and draft");
    TapFormButton(ui, "Compare alternatives");
    side_by_side(decks);
    TapFormButton(ui, "All comparisons");
    auto new_comparison = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Compare two approaches")));
    Wait(ui, [&] { return new_comparison.Count() == 1 && !new_comparison.One().offscreen && new_comparison.One().enabled; },
        "The comparison entry did not mount");
    new_comparison.PerformSemanticAction({SemanticActionKind::Activate, {}});
    const auto boards = start(design_criteria, "Compact navigation", "Spacious navigation");
    for (const auto& candidate : boards.candidates) {
      open_branch(candidate);
      Wait(ui, [&] { return ui.Find(UiSelector::Key("design-surface")).Exists(); }, "The candidate design did not render inline");
      TapFormButton(ui, "Back to comparison");
    }
    const auto compared = read_review(design_criteria, true);
    if (compared.candidates.size() != 2 || std::ranges::any_of(compared.candidates, [](const auto& candidate) {
          return candidate.state != kit::CandidateState::Ready || candidate.artifacts.size() != 1;
        })) throw std::runtime_error("The design comparison lost a candidate version");
    for (const auto& candidate : compared.candidates) design_candidates.push_back(candidate.id);
    side_by_side(compared);
    const auto& selected = compared.candidates.front();
    const auto reference = selected.artifacts.front();
    const auto alternate = compared.candidates.back().artifacts.front();
    auto adopt = ui.Find(UiSelector::Key("comparison-adopt/" + selected.id.value));
    auto other_adoption = ui.Find(UiSelector::Key("comparison-adopt/" + compared.candidates.back().id.value));
    Wait(ui, [&] { return adopt.Exists() && adopt.One().in_viewport && adopt.One().enabled &&
        other_adoption.Exists() && other_adoption.One().enabled; }, "Both design versions did not load for adoption");
    adopt.Tap({.device_kind = PointerDeviceKind::Mouse});
    try {
      Wait(ui, [&] { return ShowsText(ui, "Review design adoption"); }, "The scoped design adoption preview did not render");
    } catch (...) {
      static_cast<void>(directory.Child("comparison-adoption.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    if (target->Snapshot()->artifacts != std::vector{baseline}) throw std::runtime_error("The board changed before approval");
    TapReviewCard(ui, "Review attachment 2");
    Wait(ui, [&] { return ShowsText(ui, "Compact navigation"); }, "The approval did not open the selected board");
    TapFormButton(ui, "Back to conversation");
    const auto opener = ui.Find(ReviewCard("Review attachment 2"));
    Wait(ui, [&] { return opener.Exists() && opener.Find(UiSelector::Focused(true)).Exists(); },
        "Returning from the board did not restore the approval attachment focus");
    if (scenario == PublicationInterruption::Design) {
      interrupt_publication(design_criteria, selected);
      return;
    }
    ui.Find(UiSelector::Key("agent-chat-history")).ScrollBy({0.0F, 96.0F});
    const auto approve = ui.Find(ButtonText("Approve"));
    Wait(ui, [&] { return approve.Exists() && approve.One().in_viewport && approve.One().enabled; },
        "The design adoption approval did not return to view");
    ClickPreviewMouse(ui, approve.One().visible_bounds);
    try {
      Wait(ui, [&] { return target->Snapshot()->artifacts.size() == 2 && !target->Snapshot()->summary.active_run; },
          "The approved candidate did not update the target board");
    } catch (...) {
      static_cast<void>(directory.Child("comparison-approval.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    bool verified = false;
    tasks->Launch([&]() -> Task<void> {
      try {
        const auto published = target->Snapshot()->artifacts.back();
        const auto record = LiveTake(co_await runtime->Artifacts().ReadAsync(published));
        const auto adopted = LiveTake(co_await runtime->Artifacts().PreviewAsync(published));
        const auto source = LiveTake(co_await runtime->Artifacts().PreviewAsync(reference));
        const auto unused = LiveTake(co_await runtime->Artifacts().PreviewAsync(alternate));
        const auto original = LiveTake(co_await runtime->Artifacts().PreviewAsync(baseline));
        if (published.id != baseline.id || published.version != baseline.version + 1 || adopted.structured != source.structured ||
            adopted.structured == original.structured || adopted.structured == unused.structured ||
            std::ranges::none_of(record.dependencies, [&](const auto& edge) { return edge.input.source == kit::SourceRef{reference}; }))
          throw std::runtime_error("Adoption did not publish the selected content and provenance as a new target version");
        verified = true;
      } catch (const std::exception& failure) { error = failure.what(); }
    });
    Wait(ui, [&] { return verified || !error.empty(); }, "Could not verify the applied version");
    if (!error.empty()) throw std::runtime_error(error);

    ui.Find(UiSelector::Key("new-conversation")).Tap();
    ChooseDraftAssistant(ui, "PPT");
    composer = ui.Find(UiSelector::Key("new-conversation-composer"));
    FocusPreviewEditor(ui, composer, "The presentation comparison draft did not receive focus");
    composer.ReplaceText(std::string(deck_title) + "\nReview the outline first");
    TapFormButton(ui, "Send");
    OpenPptForm(ui, UiSelector::Key("slide-title-0"));
    fill("slide-title-0", "Original rollout");
    TapFormButton(ui, "Confirm outline");
    TapControl(ui, ReviewCard("Review artifact v1"), "The target deck did not stage", "agent-chat-history", 96.0F);
    RequestStagedPptExport(ui, "OriginalDeck.pptx", deck_title);
    try {
      ApproveConversationChange(ui);
    } catch (...) {
      static_cast<void>(directory.Child("presentation-export.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    const auto original_file = exports.Child("OriginalDeck.pptx");
    Wait(ui, [&] { return original_file.Exists() && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The original deck did not export");
    const auto original_bytes = original_file.ReadBytes();
    if (!original_bytes.Succeeded()) throw std::runtime_error("The original export could not be read");

    target.reset();
    tasks->Launch([&]() -> Task<void> {
      try {
        const auto listed = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
        const auto found = std::ranges::find(listed.sessions, std::string(deck_title), &kit::SessionSummary::title);
        if (found == listed.sessions.end()) throw std::runtime_error("The PowerPoint target is unavailable");
        target = LiveTake(co_await runtime->Sessions().OpenAsync(found->id));
        baseline = target->Snapshot()->artifacts.back();
      } catch (const std::exception& failure) { error = failure.what(); }
    });
    Wait(ui, [&] { return target || !error.empty(); }, "The PowerPoint target could not be inspected");
    if (!error.empty()) throw std::runtime_error(error);
    source_id = target->Snapshot()->summary.id;
    TapFormButton(ui, "Compare alternatives");
    const auto started = start(deck_criteria, "Executive rollout", "Field rollout");
    for (std::size_t i = 0; i < started.candidates.size(); ++i) {
      open_branch(started.candidates[i]);
      TapFormButton(ui, "Draft outline");
      OpenPptForm(ui, UiSelector::Key("slide-title-0"));
      fill("slide-title-0", i == 0 ? "Executive priorities" : "Field priorities");
      TapFormButton(ui, "Confirm outline");
      TapFormButton(ui, "Back to comparison");
    }
    const auto ready = read_review(deck_criteria, true);
    const auto& chosen = ready.candidates.front();
    const auto& other_deck = ready.candidates.back();
    if (chosen.artifacts.size() != 1 || other_deck.artifacts.size() != 1)
      throw std::runtime_error("The rollout comparison did not retain both decks");
    adopt = ui.Find(UiSelector::Key("comparison-adopt/" + chosen.id.value));
    other_adoption = ui.Find(UiSelector::Key("comparison-adopt/" + other_deck.id.value));
    Wait(ui, [&] { return adopt.Exists() && adopt.One().in_viewport && adopt.One().enabled &&
        other_adoption.Exists() && other_adoption.One().enabled; }, "Both decks did not load for adoption");
    adopt.Tap({.device_kind = PointerDeviceKind::Mouse});
    Wait(ui, [&] { return ShowsText(ui, "Review PowerPoint adoption"); }, "PowerPoint adoption did not request approval");
    const auto staging = directory.Child("presentations");
    const auto staged_before = staging.ListChildren();
    if (target->Snapshot()->artifacts != std::vector{baseline} || !staged_before.Succeeded() ||
        std::ranges::any_of(staged_before.Value(), [](const auto& file) {
          return std::filesystem::u8path(file.Path()).filename().string().starts_with("adopted-");
        })) throw std::runtime_error("The target deck was staged or changed before approval");
    TapReviewCard(ui, "Review attachment 2");
    Wait(ui, [&] { return ShowsText(ui, "Executive priorities"); }, "The approval did not open the selected deck");
    TapFormButton(ui, "Back to conversation");
    if (scenario == PublicationInterruption::Presentation) {
      interrupt_publication(deck_criteria, chosen);
      return;
    }
    TapFormButton(ui, "Approve");
    Wait(ui, [&] { return target->Snapshot()->artifacts.size() == 2 && !target->Snapshot()->summary.active_run; },
        "The approved candidate did not publish a deck version");

    Bytes chosen_bytes;
    verified = false;
    tasks->Launch([&]() -> Task<void> {
      try {
        const auto result = target->Snapshot()->artifacts.back();
        const auto selected_ref = chosen.artifacts.front();
        const auto record = LiveTake(co_await runtime->Artifacts().ReadAsync(result));
        const auto candidate_record = LiveTake(co_await runtime->Artifacts().ReadAsync(selected_ref));
        adopted_name = candidate_record.metadata.name;
        const auto bytes = LiveTake(co_await agentkit_preview::ReadPresentationBytes(runtime, result));
        chosen_bytes = LiveTake(co_await agentkit_preview::ReadPresentationBytes(runtime, selected_ref));
        const auto old_bytes = LiveTake(co_await agentkit_preview::ReadPresentationBytes(runtime, baseline));
        const auto alternate_bytes = LiveTake(co_await agentkit_preview::ReadPresentationBytes(runtime, other_deck.artifacts.front()));
        if (result != kit::ArtifactRef{baseline.id, baseline.version + 1} || adopted_name.empty() ||
            record.metadata.name != adopted_name || bytes != chosen_bytes ||
            old_bytes != original_bytes.Value() || bytes == old_bytes || bytes == alternate_bytes ||
            record.parts.size() != candidate_record.parts.size() || record.parts.empty() ||
            !std::ranges::equal(record.parts, candidate_record.parts, [](const auto& left, const auto& right) {
              return left.id == right.id && left.label == right.label;
            }) || !std::ranges::all_of(record.parts, [&](const auto& part) {
              return std::ranges::any_of(record.dependencies, [&](const auto& dependency) {
                return dependency.output_part == part.id && dependency.input == kit::SourceSlice{selected_ref, {part.id}};
              });
            })) throw std::runtime_error("The adopted package or slide lineage differs from the selected candidate");
        verified = true;
      } catch (const std::exception& failure) { error = failure.what(); }
    });
    Wait(ui, [&] { return verified || !error.empty(); }, "Could not verify the adopted PowerPoint");
    if (!error.empty()) throw std::runtime_error(error);

    const auto adopted_card = ui.Find(UiSelector::Key("presentation-inline-heading"));
    Wait(ui, [&] {
      return adopted_card.Find(UiSelector::Text(adopted_name)).Exists() &&
          adopted_card.Find(UiSelector::Text("Version 2")).Exists();
    }, "The adopted deck card did not show its name and version");
    TapReviewCard(ui, "Review artifact v2");
    Wait(ui, [&] { return ShowsText(ui, "Executive priorities"); }, "The adopted version did not reopen for export");
    TapFormButton(ui, "Export PowerPoint");
    fill("ppt-review-export-name", "AdoptedDeck.pptx");
    TapFormButton(ui, "Review export");
    TapFormButton(ui, "Done");
    const auto adopted_file = exports.Child("AdoptedDeck.pptx");
    if (adopted_file.Exists()) throw std::runtime_error("The adopted deck was exported without approval");
    try {
      auto completion = ui.Find(UiSelector::Text("Return to the conversation to review the destination and approve the export."));
      Wait(ui, [&] { return !completion.Exists(); }, "The PowerPoint export dialog did not close");
      TapFormButton(ui, "Back to conversation");
      Wait(ui, [&] { return !ui.Find(ButtonText("Back to conversation")).Exists() && ui.Find(ButtonText("Approve")).Exists(); },
          "The export approval did not appear after returning to the conversation");
      TapFormButton(ui, "Approve");
    } catch (...) {
      static_cast<void>(directory.Child("adopted-export.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    Wait(ui, [&] { return adopted_file.Exists() && !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The adopted version did not export");
    const auto exported = adopted_file.ReadBytes();
    const auto unchanged = original_file.ReadBytes();
    auto opened = archive::ArchiveReader::Open(adopted_file);
    if (!exported.Succeeded() || exported.Value() != chosen_bytes || !unchanged.Succeeded() ||
        unchanged.Value() != original_bytes.Value() || !opened.Succeeded() ||
        ReadPart(opened.Value(), "ppt/slides/slide1.xml").find("Executive priorities") == std::string::npos)
      throw std::runtime_error("The export did not preserve the exact approved package and original export");
  };
  run_comparisons();
  runtime.reset();
  tasks.reset();
  if (scenario != PublicationInterruption::None) {
    UiTest reopened(app, {.viewport = {1080.0F, 900.0F}});
    const bool presentation = scenario == PublicationInterruption::Presentation;
    VerifyUnpublishedAdoption(reopened, runtime, tasks, presentation ? deck_title : title,
        presentation ? deck_criteria : design_criteria, *interruption, interrupted_baseline, interrupted_candidate,
        staged_output(interruption->call), presentation);
    return;
  }
  UiTest reopened(app, {.viewport = {760.0F, 900.0F}});
  auto source_row = ConversationRow(reopened, title);
  Wait(reopened, [&] { return source_row.Exists(); }, "The comparison source did not reopen");
  source_row.Tap();
  TapFormButton(reopened, "Compare alternatives");
  Wait(reopened, [&] { return reopened.Find(ButtonText(ppt_criteria)).Exists(); }, "The presentation comparison was missing after restart");
  TapFormButton(reopened, design_criteria);
  Wait(reopened, [&] { return ShowsText(reopened, "Applied to the target"); }, "The reopened comparison lost the applied candidate");
  auto top = reopened.Find(UiSelector::Key(design_candidates.front().value));
  auto bottom = reopened.Find(UiSelector::Key(design_candidates.back().value));
  Wait(reopened, [&] { return top.Exists() && bottom.Exists(); }, "The narrow comparison did not retain both candidates");
  if (top.One().bounds.x != bottom.One().bounds.x || top.One().bounds.y >= bottom.One().bounds.y)
    throw std::runtime_error("The narrow comparison did not stack the candidates");
  auto ppt_row = ConversationRow(reopened, deck_title);
  Wait(reopened, [&] { return ppt_row.Exists() && ppt_row.One().in_viewport; }, "The presentation target did not reopen");
  ppt_row.Tap();
  auto timeline = reopened.Find(UiSelector::Key("agent-chat-history"));
  Wait(reopened, [&] { return timeline.Exists() && timeline.One().in_viewport; }, "The presentation timeline did not reopen");
  try {
    static_cast<void>(timeline.ScrollUntil(ReviewCard("Review artifact v2"), {.step = {0.0F, -220.0F}}));
    auto review = reopened.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
        UiSemanticSelector::Label("Open " + adopted_name + ", version 2")));
    Wait(reopened, [&] { return review.Exists(); }, "The reopened card did not announce the adopted name and version");
    review.PerformSemanticAction({SemanticActionKind::Focus, {}});
    reopened.PressKey(Key::Enter);
    Wait(reopened, [&] { return ShowsText(reopened, "Executive priorities"); }, "The adopted deck did not reopen after restart");
  } catch (...) {
    static_cast<void>(directory.Child("reopened-adoption.snapshot").WriteString(reopened.CaptureSnapshot().ToString()));
    throw;
  }
}

void VerifyCandidateWorktreeRecovery(const File& directory, bool requires_approval = false) {
  const auto main = directory.Child("repository");
  const auto scratch = directory.Child("git");
  if (!main.CreateDirectories() || !scratch.CreateDirectories()) throw std::runtime_error("Could not create the recovery repository");
  const auto git = [&](const File& folder, std::vector<std::string> args) {
    auto result = LiveTake(agentkit_preview::RunGit(scratch, std::filesystem::u8path(folder.Path()), std::move(args)));
    if (result.exit_code != 0) throw std::runtime_error(result.output);
    while (!result.output.empty() && (result.output.back() == '\n' || result.output.back() == '\r')) result.output.pop_back();
    return result.output;
  };
  git(main, {"init", "-b", "main"});
  git(main, {"config", "--local", "core.autocrlf", "false"});
  WriteFixture(main.Child("readme.txt"), "original\n");
  WriteFixture(main.Child(".gitignore"), "ignored.txt\n");
  git(main, {"add", "--", "readme.txt", ".gitignore"});
  git(main, {"-c", "user.name=AgentKit", "-c", "user.email=agentkit@example.invalid", "-c", "commit.gpgsign=false",
      "commit", "-m", "Seed worktree recovery"});
  const auto commit = git(main, {"rev-parse", "HEAD"});
  const auto plans = directory.Child("worktree-plans");
  const auto checkouts = plans.Child("candidates");
  constexpr auto source_title = "Candidate recovery source";
  constexpr auto retry_criteria = "Recover the same comparison";
  constexpr auto canceled_criteria = "Compare another change";
  constexpr auto unused_title = "First unused option";
  constexpr auto blocked_title = "Occupied option";
  const auto recover_checkout = UiSelector::AllOf(UiSelector::Type<Button>(),
      UiSelector::Text("Review candidate checkout \xc2\xb7 " + std::string(unused_title)));
  auto interrupt = std::make_shared<bool>(true);
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  kit::CommandId approved_command;
  kit::InteractionId approval;
  std::vector<kit::ModelRegistration> models{{{{"preview.test-candidate"}, 1},
      {"preview", "candidate-fixture", "script", {}}, std::make_shared<PatchModel>()}};
  auto hook = MakeRunSettingsTestInstaller(directory.Child("sessions.sqlite3"), main, std::move(models),
      [&](auto started, std::optional<kit::WorkspaceId>, kit::ProjectId) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      }, requires_approval, [interrupt](auto store) {
        return std::make_shared<UnconfirmedForkStore>(std::move(store), interrupt);
      });
  const Application app{App, {.application_hooks = {hook}}};
  const auto review = [&](UiTest& ui, const char* criteria, const char* first, const char* second) {
    for (const auto& [key, text] : {std::pair{"comparison-criteria", criteria}, {"comparison-first", first}, {"comparison-second", second}}) {
      auto field = ui.Find(UiSelector::Key(key));
      Wait(ui, [&] { return field.Exists() && field.One().in_viewport; }, "The comparison form did not open");
      field.Tap();
      field.ReplaceText(text);
    }
    TapFormButton(ui, "Review worktrees");
    Wait(ui, [&] { return ShowsText(ui, "Base commit " + commit); }, "The common commit was not loaded");
  };
  struct PlannedCheckout {
    File path;
    std::string branch;
  };
  const auto plan_named = [&](std::string_view title) -> PlannedCheckout {
    auto entries = plans.ListChildren();
    if (!entries.Succeeded()) throw std::runtime_error("Worktree plans are missing");
    for (const auto& file : entries.Value()) {
      const auto path = std::filesystem::u8path(file.Path());
      if (path.extension() != ".plan") continue;
      auto contents = file.ReadString();
      if (!contents.Succeeded()) continue;
      const auto saved = nlohmann::json::parse(contents.Value());
      if (saved.contains("comparison") && saved.at("title").get<std::string>() == title) {
        return {File(saved.at("directory").get<std::string>()), saved.at("branch").get<std::string>()};
      }
    }
    throw std::runtime_error("Could not find the named checkout plan");
  };
  const auto open_source = [&](UiTest& ui) {
    auto row = ConversationRow(ui, source_title);
    Wait(ui, [&] { return row.Exists() && row.One().in_viewport; }, "The source conversation was not restored");
    row.Tap();
    TapFormButton(ui, "Compare alternatives");
  };
  {
    UiTest ui(app, {.viewport = {1120.0F, 940.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    ChooseDraftAssistant(ui, "Code");
    SendNewConversation(ui, source_title);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("code-scope")).Exists(); }, "The comparison source did not start");
    TapControl(ui, UiSelector::Key("agent-chat-stop"), "Stop current task");
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The comparison source did not settle");
    TapFormButton(ui, "Compare alternatives");
    review(ui, retry_criteria, "Original first option", "Original second option");
    TapFormButton(ui, "Start comparison");
    if (requires_approval) {
      Wait(ui, [&] { return ShowsText(ui, "Approve comparison") && runtime && tasks; }, "The source did not show approval before checkout");
      if (plan_named("Original first option").path.Exists() || plan_named("Original second option").path.Exists())
        throw std::runtime_error("The comparison allocated worktrees before the original approval");
      std::string error;
      tasks->Launch([&]() -> Task<void> {
        try {
          const auto list = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
          const auto entry = std::ranges::find(list.sessions, std::string(source_title), &kit::SessionSummary::title);
          if (entry == list.sessions.end()) throw std::runtime_error("The approved comparison source is unavailable");
          const auto source = LiveTake(co_await runtime->Sessions().OpenAsync(entry->id));
          const auto view = source->Snapshot();
          const auto pending = std::ranges::find_if(view->interactions, [](const auto& interaction) {
            return interaction.state == kit::InteractionState::Pending && std::holds_alternative<kit::OperationApproval>(interaction.body);
          });
          if (pending == view->interactions.end()) throw std::runtime_error("The comparison had no original approval ID");
          approved_command = std::get<kit::OperationApproval>(pending->body).pending_command;
          approval = pending->id;
        } catch (const std::exception& failure) { error = failure.what(); }
      });
      Wait(ui, [&] { return !approved_command.value.empty() || !error.empty(); }, "The original approval could not be inspected");
      if (!error.empty()) throw std::runtime_error(error);
      TapFormButton(ui, "Approve");
    }
    Wait(ui, [&] { return !*interrupt && (requires_approval || ShowsText(ui, "The worktree session commit was not confirmed")); },
        "The comparison did not retain its uncertain receipt");
    for (const auto title : {"Original first option", "Original second option"}) {
      const auto plan = plan_named(title);
      if (git(plan.path, {"rev-parse", "HEAD"}) != commit) throw std::runtime_error("The interrupted comparison lost its checkout");
    }
    if (PendingConversation(ui, "Original first option").Exists())
      throw std::runtime_error("The comparison started before its commit");
  }
  runtime.reset();
  tasks.reset();
  {
    UiTest ui(app, {.viewport = {1120.0F, 940.0F}});
    open_source(ui);
    Wait(ui, [&] { return ui.Find(ButtonText(retry_criteria)).Exists(); }, "The committed command did not resume automatically");
    auto restored = checkouts.ListChildren();
    if (!restored.Succeeded() || restored->size() != 2 ||
        !plan_named("Original first option").path.Exists() || !plan_named("Original second option").path.Exists())
      throw std::runtime_error("Resuming the comparison duplicated its checkouts");
    if (requires_approval) {
      Wait(ui, [&] { return runtime && tasks; }, "The approved comparison runtime did not reopen");
      bool verified = false;
      std::string error;
      tasks->Launch([&]() -> Task<void> {
        try {
          const auto progress = LiveTake(co_await runtime->Commands().ReadAsync(approved_command));
          if (progress.state != kit::CommandState::Applied || !progress.approval || progress.approval->interaction != approval ||
              !progress.result || !std::holds_alternative<kit::ForkReviewCreated>(*progress.result) ||
              std::get<kit::ForkReviewCreated>(*progress.result).branches.size() != 2)
            throw std::runtime_error("The original approval did not apply to the recovered comparison");
          verified = true;
        } catch (const std::exception& failure) { error = failure.what(); }
      });
      Wait(ui, [&] { return verified || !error.empty(); }, "The restored approval was not readable");
      if (!error.empty()) throw std::runtime_error(error);
      return;
    }
    TapFormButton(ui, "Compare two approaches");
    review(ui, canceled_criteria, unused_title, blocked_title);
    const auto occupied = plan_named(blocked_title);
    if (!occupied.path.CreateDirectories()) throw std::runtime_error("Could not create the occupied checkout fixture");
    WriteFixture(occupied.path.Child("keep.txt"), "keep this user data");
    TapFormButton(ui, "Start comparison");
    auto action = ui.Find(recover_checkout);
    Wait(ui, [&] { return action.Exists(); }, "The failed comparison did not offer its owned checkout");
    const auto unused = plan_named(unused_title);
    if (git(unused.path, {"rev-parse", "HEAD"}) != commit) throw std::runtime_error("The first checkout was not allocated");
    const auto ignored = unused.path.Child("ignored.txt");
    WriteFixture(ignored, "keep these edits");
    action.Tap();
    TapFormButton(ui, "Remove checkout");
    Wait(ui, [&] { return ShowsText(ui, "The checkout contains changes or extra files and was kept"); },
        "Candidate cleanup did not protect an ignored file");
    CheckText(ignored, "keep these edits");
    if (!ignored.Delete()) throw std::runtime_error("Could not remove the ignored-file fixture");
    TapFormButton(ui, "Close");
  }
  {
    UiTest ui(app, {.viewport = {1120.0F, 940.0F}});
    auto action = ui.Find(recover_checkout);
    Wait(ui, [&] { return action.Exists(); }, "The failed checkout recovery was lost on restart");
    const auto unused = plan_named(unused_title);
    action.Tap();
    TapFormButton(ui, "Remove checkout");
    Wait(ui, [&] { return !unused.path.Exists() && !action.Exists(); }, "The unused candidate checkout was not removed");
    if (git(main, {"worktree", "list", "--porcelain"}).find(unused.branch) != std::string::npos ||
        git(main, {"rev-parse", "refs/heads/" + unused.branch}) != commit)
      throw std::runtime_error("Cleanup did not remove only the registered worktree");
    CheckText(plan_named(blocked_title).path.Child("keep.txt"), "keep this user data");
    CheckText(main.Child("readme.txt"), "original\n");
    if (!plan_named("Original first option").path.Exists() || !plan_named("Original second option").path.Exists())
      throw std::runtime_error("Cleanup affected another comparison");
  }
}

enum class CodeAdoptionCase { Complete, Interrupted, Partial };

void VerifyCodeCandidates(const File& directory, CodeAdoptionCase scenario) {
  const bool recover_adoption = scenario != CodeAdoptionCase::Complete;
  const bool partial = scenario == CodeAdoptionCase::Partial;
  const auto main = directory.Child("repository");
  const auto scratch = directory.Child("git");
  if (!main.CreateDirectories() || !scratch.CreateDirectories()) throw std::runtime_error("Could not create the comparison repository");
  const auto git = [&](const File& folder, std::vector<std::string> arguments) {
    auto result = LiveTake(agentkit_preview::RunGit(scratch, std::filesystem::u8path(folder.Path()), std::move(arguments)));
    if (result.exit_code != 0) throw std::runtime_error(result.output);
    while (!result.output.empty() && (result.output.back() == '\r' || result.output.back() == '\n')) result.output.pop_back();
    return result.output;
  };
  git(main, {"init", "-b", "main"});
  git(main, {"config", "--local", "core.autocrlf", "false"});
  const auto original_page = SettingsPage(false);
  const auto with_user_title = [](std::string page) {
    const std::string_view heading = "<h1>Settings</h1>";
    return page.replace(page.find(heading), heading.size(), "<h1>Workspace settings</h1>");
  };
  const auto user_page = with_user_title(original_page);
  const auto adopted_page = with_user_title(SettingsPage(true));
  WriteFixture(main.Child("config.txt"), "mode=disabled\n");
  WriteFixture(main.Child("settings.html"), original_page);
  WriteFixture(main.Child("CTestTestfile.cmake"), std::string("add_test(candidate \"") +
      AGENTKIT_PREVIEW_CMAKE + "\" -P verify.cmake)\n");
  WriteFixture(main.Child("verify.cmake"), R"cmake(
file(READ "config.txt" mode)
file(READ "settings.html" page)
if (NOT mode MATCHES "^mode=(enabled|staged)" OR NOT page MATCHES "Enabled")
  message(FATAL_ERROR "The candidate change was not applied before the test")
endif ()
string(STRIP "${mode}" mode)
file(WRITE "tested.txt" "${mode}")
)cmake");
  git(main, {"add", "config.txt", "settings.html", "CTestTestfile.cmake", "verify.cmake"});
  git(main, {"-c", "user.name=AgentKit", "-c", "user.email=agentkit@example.invalid", "-c", "commit.gpgsign=false",
      "commit", "-m", "Prepare candidate comparison"});
  const auto commit = git(main, {"rev-parse", "HEAD"});
  WriteFixture(main.Child("private.txt"), "untracked user notes");
  const auto checkouts = directory.Child("worktree-plans").Child("candidates");
  constexpr auto title = "Compare sample mode";
  constexpr auto criteria = "Improve the sample settings";
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  const auto interrupt = std::make_shared<ToolResultInterruption>();
  const auto restore = directory.Child("workspace-evidence").Child("restore");
  PreviewStoreAdapter adapt_store;
  if (recover_adoption) adapt_store = [restore, interrupt, partial](auto store) {
    return std::make_shared<UnconfirmedToolResultStore>(std::move(store), interrupt, [restore, partial](const auto& call) {
      return restore.Child(call.value + (partial ? ".adoption-0.applied" : ".adoption-1.applied"));
    });
  };
  auto hook = MakeCodeTestInstaller(directory.Child("sessions.sqlite3"), main,
      {{{"preview.test-candidate"}, 1}, {"preview", "candidate-fixture", "script", {}}, std::make_shared<PatchModel>()},
      File(AGENTKIT_PREVIEW_CTEST), std::move(adapt_store), [&](auto started, std::optional<kit::WorkspaceId>, kit::ProjectId) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      });
  const Application app{App, {.application_hooks = {hook}}};
  const UiTestOptions options{.viewport = {1120.0F, 940.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  {
    UiTest ui(app, options);
    Wait(ui, [&] { return runtime && tasks; }, "Code candidate fixture did not start");
    ChooseDraftAssistant(ui, "Code");
    SendNewConversation(ui, title);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("code-scope")).Exists(); }, "The source conversation did not start");
    TapControl(ui, UiSelector::Key("agent-chat-stop"), "Stop current task");
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The source conversation did not settle");
    std::shared_ptr<kit::Conversation> source;
    std::string error;
    tasks->Launch([&]() -> Task<void> {
      try {
        const auto sessions = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
        const auto found = std::ranges::find(sessions.sessions, std::string(title), &kit::SessionSummary::title);
        if (found == sessions.sessions.end()) throw std::runtime_error("Cannot find the source conversation");
        source = LiveTake(co_await runtime->Sessions().OpenAsync(found->id));
      } catch (const std::exception& failure) { error = failure.what(); }
    });
    Wait(ui, [&] { return source || !error.empty(); }, "The source conversation could not be inspected");
    if (!error.empty()) throw std::runtime_error(error);
    const auto source_id = source->Snapshot()->summary.id;
    const auto read_review = [&](bool ready) {
      std::optional<kit::ForkReviewSnapshot> result;
      tasks->Launch([&]() -> Task<void> {
        try {
          for (int attempt = 0; attempt < 120; ++attempt) {
            auto listed = co_await runtime->ForkReviews().ListComparisonsAsync(source_id);
            if (listed.Succeeded() && !listed->empty() &&
                (!ready || listed->front().state == kit::ForkReviewState::Ready)) {
              auto read = co_await runtime->ForkReviews().ReadComparisonAsync(listed->front().id);
              if (read.Succeeded()) { result = std::move(read).Value(); co_return; }
              if (read.Error().code != kit::ErrorCode::CursorExpired) LiveTake(std::move(read));
            }
            co_await Delay(20ms);
          }
          error = "Could not read the committed code comparison";
        } catch (const std::exception& failure) { error = failure.what(); }
      });
      Wait(ui, [&] { return result || !error.empty(); }, "The committed comparison did not appear");
      if (!error.empty()) throw std::runtime_error(error);
      return std::move(*result);
    };
    const auto fill = [&](const char* key, const char* value) {
      auto input = ui.Find(UiSelector::Key(key));
      Wait(ui, [&] { return input.Exists() && input.One().in_viewport && input.One().enabled; }, "The comparison field is unavailable");
      input.Tap();
      input.ReplaceText(value);
    };
    TapFormButton(ui, "Compare alternatives");
    fill("comparison-criteria", criteria);
    fill("comparison-first", "Enable mode directly");
    fill("comparison-second", "Keep mode staged");
    TapFormButton(ui, "Review worktrees");
    Wait(ui, [&] { return ShowsText(ui, "Base commit " + commit); }, "The common Git commit was not available for review");
    const auto plans = checkouts.ListChildren();
    if (!plans.Succeeded() || !plans->empty()) throw std::runtime_error("Reviewing the candidates created a checkout");
    TapFormButton(ui, "Start comparison");
    try {
      Wait(ui, [&] { return ui.Find(ButtonText("Close comparison")).Exists(); }, "The code comparison did not open");
    } catch (...) {
      static_cast<void>(directory.Child("code-comparison.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw;
    }
    const auto created = read_review(false);
    const auto branches = checkouts.ListChildren();
    if (created.candidates.size() != 2 || !branches.Succeeded() || branches->size() != 2 ||
        !created.candidates[0].validation || !created.candidates[1].validation ||
        created.candidates[0].validation->workspace == created.candidates[1].validation->workspace)
      throw std::runtime_error("The comparison did not allocate two distinct working trees");
    for (const auto& checkout : branches.Value()) {
      if (git(checkout, {"rev-parse", "HEAD"}) != commit || checkout.Child("private.txt").Exists())
        throw std::runtime_error("The candidate did not use the reviewed commit or inherited untracked files");
    }
    for (const auto& candidate : created.candidates) {
      auto open = ui.Find(UiSelector::Key("comparison-open/" + candidate.session.value));
      Wait(ui, [&] { return open.Exists() && open.One().in_viewport; }, "The candidate could not be opened");
      open.Tap({.device_kind = PointerDeviceKind::Mouse});
      SubmitWorkspaceScope(ui);
      TapFormButton(ui, "Approve");
      Wait(ui, [&] { return ShowsText(ui, "Run workspace tests"); }, "The isolated tests did not request approval");
      TapFormButton(ui, "Approve");
      Wait(ui, [&] { return !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The isolated test run did not finish", 20s);
      TapFormButton(ui, "Back to comparison");
    }
    const auto reviewed = read_review(true);
    const auto& selected = reviewed.candidates.front();
    if (std::ranges::any_of(reviewed.candidates, [](const auto& candidate) {
          return candidate.state != kit::CandidateState::Ready || candidate.artifacts.size() != 2 ||
              !candidate.validation || !candidate.validation->evidence ||
              candidate.validation->evidence->values != kit::JsonValue{std::string("Workspace tests passed")};
        })) throw std::runtime_error("The code candidates did not produce versioned diffs and passing test evidence");
    std::set<std::string> modes;
    for (const auto& checkout : branches.Value()) {
      const auto mode = checkout.Child("config.txt").ReadString();
      if (!mode.Succeeded()) throw std::runtime_error("Could not read the isolated change");
      CheckText(checkout.Child("tested.txt"), std::string_view(mode.Value()).substr(0, mode->find('\n')));
      modes.insert(mode.Value());
    }
    if (modes != std::set<std::string>{"mode=enabled\n", "mode=staged\n"})
      throw std::runtime_error("The isolated candidate changes were not distinct");
    CheckText(main.Child("config.txt"), "mode=disabled\n");
    CheckText(main.Child("settings.html"), original_page);
    const auto request_adoption = [&] {
      auto review_button = ui.Find(UiSelector::Key("comparison-adopt/" + selected.id.value));
      auto alternative = ui.Find(UiSelector::Key("comparison-adopt/" + reviewed.candidates.back().id.value));
      Wait(ui, [&] { return review_button.Exists() && review_button.One().in_viewport && review_button.One().enabled &&
          alternative.Exists() && alternative.One().enabled; }, "Both candidate patches did not load for review");
      review_button.Tap({.device_kind = PointerDeviceKind::Mouse});
    };
    const auto choose = [&] {
      request_adoption();
      Wait(ui, [&] { return ShowsText(ui, "Review code adoption"); }, "The main workspace did not request adoption approval");
    };
    Wait(ui, [&] { return ShowsText(ui, "config.txt\n@@ -1 +1 @@\n-mode=disabled\n+mode=enabled\n") &&
        ShowsText(ui, "config.txt\n@@ -1 +1 @@\n-mode=disabled\n+mode=staged\n"); }, "The file diffs did not render side by side");
    choose();
    WriteFixture(main.Child("settings.html"), "User edited the second file while reviewing");
    TapFormButton(ui, "Approve");
    Wait(ui, [&] { return !source->Snapshot()->summary.active_run; }, "The stale approval did not settle");
    CheckText(main.Child("config.txt"), "mode=disabled\n");
    CheckText(main.Child("settings.html"), "User edited the second file while reviewing");
    TapFormButton(ui, "Compare alternatives");
    Wait(ui, [&] { return ShowsText(ui, "The baseline changed. Prepare a new plan."); }, "The comparison did not report the conflict");
    if (!recover_adoption) {
      request_adoption();
      Wait(ui, [&] {
        return ShowsText(ui, "Candidate and workspace changes overlap in settings.html. Resolve the overlapping edits before reviewing this candidate.");
      }, "Overlapping edits did not prevent a new adoption plan");
      if (source->Snapshot()->summary.active_run) throw std::runtime_error("An overlapping candidate started a new run");
      CheckText(main.Child("config.txt"), "mode=disabled\n");
      CheckText(main.Child("settings.html"), "User edited the second file while reviewing");

      WriteFixture(main.Child("config.txt"), "mode=enabled\n");
      WriteFixture(main.Child("settings.html"), adopted_page);
      request_adoption();
      Wait(ui, [&] { return ShowsText(ui, "The candidate changes are already present in the workspace."); },
          "An already applied candidate tried to prepare another write");
      WriteFixture(main.Child("settings.html"), user_page);
      choose();
      const auto prepared = source->Snapshot();
      const auto approval = std::ranges::find_if(prepared->interactions, [](const auto& entry) {
        return entry.state == kit::InteractionState::Pending && std::holds_alternative<kit::ToolApproval>(entry.body);
      });
      if (approval == prepared->interactions.end()) throw std::runtime_error("The remaining candidate file had no approval");
      const auto& targets = std::get<kit::ToolApproval>(approval->body).preview.targets;
      if (targets.size() != 1 || targets.front().target.value != main.Child("settings.html").Path())
        throw std::runtime_error("The new approval included a file that already contained the candidate change");
      TapFormButton(ui, "Deny");
      Wait(ui, [&] { return !source->Snapshot()->summary.active_run; }, "The scoped adoption did not settle");
      CheckText(main.Child("settings.html"), user_page);
      WriteFixture(main.Child("config.txt"), "mode=disabled\n");
      TapFormButton(ui, "Compare alternatives");
    }
    WriteFixture(main.Child("settings.html"), user_page);
    choose();
    TapReviewCard(ui, "Review attachment 1");
    Wait(ui, [&] { return ReviewedDiff(ui) == "config.txt\n@@ -1 +1 @@\n-mode=disabled\n+mode=enabled\n"; },
        "The approval did not show the prepared diff for the main workspace");
    TapFormButton(ui, "Back to conversation");
    if (!ui.Find(UiSelector::Key("agent-chat-heading")).Exists())
      throw std::runtime_error("The conversation header did not return with the approval cards");
    TapReviewCard(ui, "Review attachment 2");
    Wait(ui, [&] {
      const auto diff = ReviewedDiff(ui);
      return diff.starts_with("settings.html\n") && diff.find("\n <main><h1>Workspace settings</h1>") != diff.npos &&
          diff.find("\n-<label><input name=\"mode\" type=\"checkbox\"> Disabled") != diff.npos &&
          diff.find("\n+<label><input name=\"mode\" type=\"checkbox\" checked> Enabled") != diff.npos;
    }, "The new approval did not show the candidate edit against the user-edited baseline");
    TapFormButton(ui, "Back to conversation");
    CheckText(main.Child("config.txt"), "mode=disabled\n");
    CheckText(main.Child("settings.html"), user_page);
    if (recover_adoption) {
      const auto current = read_review(false);
      if (!current.adoption_call) throw std::runtime_error("The adoption had no original call");
      interrupt->target = source_id;
      interrupt->call = *current.adoption_call;
      if (partial) concurrent_code_edit.store(std::make_shared<const ConcurrentCodeEdit>(
          ConcurrentCodeEdit{interrupt->call, main.Child("settings.html"), edited_during_adoption}));
      TapFormButton(ui, "Approve");
      Wait(ui, [&] { return interrupt->happened; }, "The result commit was not interrupted after the file writes");
      CheckText(main.Child("config.txt"), "mode=enabled\n");
      CheckText(main.Child("settings.html"), partial ? edited_during_adoption : adopted_page);
      if (partial && restore.Child(interrupt->call.value + ".adoption-1.issued").Exists())
        throw std::runtime_error("Adoption issued a replacement for the file edited after its first write");
    } else {
      TapFormButton(ui, "Approve");
      Wait(ui, [&] { return !source->Snapshot()->summary.active_run && !source->Snapshot()->artifacts.empty(); },
          "The selected changes were not registered in the main workspace");
      CheckText(main.Child("config.txt"), "mode=enabled\n");
      CheckText(main.Child("settings.html"), adopted_page);
      CheckText(main.Child("private.txt"), "untracked user notes");
      bool verified = false;
      tasks->Launch([&]() -> Task<void> {
        try {
          const auto current = source->Snapshot();
          const auto result = LiveTake(co_await runtime->Artifacts().ReadAsync(current->artifacts.back()));
          const auto winner = selected.artifacts.front();
          const auto verification = LiveTake(co_await runtime->Artifacts().ReadAsync(selected.artifacts.back()));
          if (verification.metadata.type != agentkit_preview::VerificationEvidence ||
              std::ranges::none_of(verification.dependencies, [&](const auto& edge) { return edge.input == kit::SourceSlice{winner}; }))
            throw std::runtime_error("The candidate test report did not bind the applied version");
          if (result.parts.size() != 2 || !std::ranges::all_of(result.parts, [&](const auto& part) {
                return std::ranges::any_of(result.dependencies, [&](const auto& edge) {
                  return edge.output_part == part.id && edge.input == kit::SourceSlice{winner, {part.id}};
                });
              })) throw std::runtime_error("The main workspace write lost the candidate source");
          verified = true;
        } catch (const std::exception& failure) { error = failure.what(); }
      });
      Wait(ui, [&] { return verified || !error.empty(); }, "The adopted patch evidence could not be read");
      if (!error.empty()) throw std::runtime_error(error);
    }
  }
  runtime.reset();
  tasks.reset();
  UiTest reopened(app, options);
  auto row = ConversationRow(reopened, title);
  Wait(reopened, [&] { return row.Exists(); }, "The original conversation did not reopen");
  row.Tap();
  TapFormButton(reopened, "Compare alternatives");
  TapFormButton(reopened, criteria);
  if (scenario == CodeAdoptionCase::Interrupted) {
    const auto marker = restore.Child(interrupt->call.value + ".adoption-0.applied");
    const auto held = restore.Child(interrupt->call.value + ".adoption-0.held");
    if (!marker.MoveTo(held, false)) throw std::runtime_error("Could not simulate an incomplete replacement receipt");
    WriteFixture(main.Child("settings.html"), "User edited the page after the interrupted adoption");
    TapFormButton(reopened, "Check adoption result");
    Wait(reopened, [&] { return ShowsText(reopened, "The original replacement could not be confirmed: config.txt"); },
        "Missing write evidence did not leave the adoption unresolved");
    if (!held.MoveTo(marker, false)) throw std::runtime_error("Could not restore replacement receipt for verification");
    TapFormButton(reopened, "Check adoption result");
    CheckText(main.Child("config.txt"), "mode=enabled\n");
    CheckText(main.Child("settings.html"), "User edited the page after the interrupted adoption");
  }
  if (partial) TapFormButton(reopened, "Check adoption result");
  Wait(reopened, [&] { return ShowsText(reopened, partial ? "Partial application verified" : "Applied to the target"); },
      "The adoption result was not restored");
  if (recover_adoption) {
    TapFormButton(reopened, "Review recovered changes");
    auto files = reopened.Find(UiSelector::Type<Checkbox>());
    try {
      Wait(reopened, [&] { return files.Exists(); }, "The recovered change did not offer an individual restore scope");
    } catch (...) {
      static_cast<void>(directory.Child("recovered-changes.snapshot").WriteString(reopened.CaptureSnapshot().ToString()));
      throw;
    }
    auto edited = reopened.Find(UiSelector::Key(main.Child("settings.html").Path()));
    if (partial) {
      if (edited.Exists() || files.Count() != 1 || !reopened.Find(UiSelector::Key(main.Child("config.txt").Path())).Exists())
        throw std::runtime_error("The restore scope must contain only the originally replaced file");
    } else {
      edited.Tap();
    }
    TapFormButton(reopened, "Prepare revert");
    Wait(reopened, [&] { return ShowsText(reopened, "Return to the conversation to review the reverse patch."); },
        "The verified call did not prepare a reverse patch");
    TapFormButton(reopened, "Back to conversation");
    Wait(reopened, [&] { return ShowsText(reopened, "Review reverse patch"); }, "The reverse change did not request approval");
    CheckText(main.Child("config.txt"), "mode=enabled\n");
    TapFormButton(reopened, "Approve");
    Wait(reopened, [&] { return !reopened.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The approved reverse change did not finish");
    CheckText(main.Child("config.txt"), "mode=disabled\n");
    CheckText(main.Child("settings.html"), partial ? edited_during_adoption : "User edited the page after the interrupted adoption");
  }
}

void VerifyDesignRevert(const File& directory) {
  const auto workspace = directory.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the design restore workspace");
  const auto designs = directory.Child("designs");
  const auto database = directory.Child("sessions.sqlite3");
  constexpr auto title = "Initial preferences";
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  const auto hook = MakeRunSettingsTestInstaller(database, workspace, {},
      [&](auto started, std::optional<kit::WorkspaceId>, kit::ProjectId) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      });
  const Application app{App, {.application_hooks = {hook}}};
  const auto open_snapshot = [&](UiTest& ui, const std::function<bool(const kit::SessionSnapshot&)>& matches) {
    Wait(ui, [&] { return runtime && tasks; }, "Design restore runtime did not start");
    std::shared_ptr<const kit::SessionSnapshot> snapshot;
    std::string error;
    tasks->Launch([&]() -> Task<void> {
      try {
        const auto list = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
        const auto entry = std::ranges::find(list.sessions, title, &kit::SessionSummary::title);
        if (entry == list.sessions.end()) throw std::runtime_error("Design restore conversation unavailable");
        const auto session = LiveTake(co_await runtime->Sessions().OpenAsync(entry->id));
        for (int i = 0; i < 500; ++i) {
          const auto current = session->Snapshot();
          if (current && matches(*current)) { snapshot = current; co_return; }
          co_await Delay(5ms);
        }
        error = "Design restore state did not settle";
      } catch (const std::exception& fault) { error = fault.what(); }
    });
    Wait(ui, [&] { return snapshot || !error.empty(); }, "Design restore snapshot was unavailable");
    if (!error.empty()) throw std::runtime_error(error);
    return snapshot;
  };
  const auto send = [](UiTest& ui, std::string text) {
    text += "\nReview the design first";
    const auto composer = ui.Find(UiSelector::Key("composer"));
    if (composer.Exists()) {
      FocusPreviewEditor(ui, composer, "Design conversation editor did not acquire input focus");
      composer.ReplaceText(std::move(text));
      TapFormButton(ui, "Send");
    } else {
      SendNewConversation(ui, std::move(text));
    }
    Wait(ui, [&] { return ui.Find(ButtonText("Review design")).Exists(); }, "The design draft did not reach review");
  };
  const auto approve_design = [](UiTest& ui) {
    TapFormButton(ui, "Review design");
    TapFormButton(ui, "Approve design");
  };
  const auto call_for = [](const kit::SessionSnapshot& state, kit::Revision version) {
    const auto call = std::ranges::find_if(state.tools, [&](const auto& item) {
      return std::ranges::any_of(item.artifacts, [&](const auto& ref) { return ref.version == version; });
    });
    if (call == state.tools.end()) throw std::runtime_error("The design version has no original call");
    return *call;
  };
  const auto file_for = [&](const kit::ToolCallSnapshot& call) { return designs.Child(call.id.value + ".design.json"); };
  kit::ArtifactRef previous;
  kit::ArtifactRef current;
  kit::SessionId session_id;
  kit::ToolCallId original_call;
  kit::InteractionSnapshot approval;
  std::string previous_content;
  std::string current_content;
  {
    UiTest ui(app, {.viewport = {1080.0F, 900.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    ChooseDraftAssistant(ui, "Design");
    send(ui, title);
    approve_design(ui);
    open_snapshot(ui, [](const auto& state) { return !state.summary.active_run && state.artifacts.size() == 1; });
    send(ui, "Compact preferences");
    approve_design(ui);
    auto v2 = open_snapshot(ui, [](const auto& state) { return !state.summary.active_run && state.artifacts.size() == 2; });
    const auto second = call_for(*v2, 2);
    previous = second.artifacts.front();
    previous_content = file_for(second).ReadString().Value();
    send(ui, "Expanded preferences");
    TapControl(ui, ReviewCard("Review artifact v2"), "Open design version 2", "agent-chat-history", -96.0F);
    TapFormButton(ui, "Restore previous version");
    const auto queued = open_snapshot(ui, [](const auto& state) { return state.summary.queued_inputs == 1; });
    const auto queued_id = queued->queue.back().id;
    approve_design(ui);
    const auto updated = open_snapshot(ui, [&](const auto& state) {
      const auto item = std::ranges::find(state.queue, queued_id, &kit::QueuedInput::id);
      return !state.summary.active_run && state.artifacts.size() == 3 && item != state.queue.end() &&
          item->state == kit::QueueItemState::Rejected && item->reason && item->reason->code == kit::ErrorCode::Conflict;
    });
    const auto third = call_for(*updated, 3);
    current = third.artifacts.front();
    session_id = updated->summary.id;
    original_call = third.id;
    current_content = file_for(third).ReadString().Value();
    if (current_content == previous_content) throw std::runtime_error("The fixture did not publish a distinct design revision");
  }
  runtime.reset();
  tasks.reset();
  nlohmann::json original_dependencies;
  const auto use_legacy_publication = [&](bool preserve_predecessor) {
    bool done = false;
    std::exception_ptr failure;
    Application edit_store{[]() -> View { return Spacer(); }, {.application_hooks = {[&](ApplicationContext&) {
      UseApplicationTaskScope().Launch([&]() -> Task<void> {
        try {
          const auto store = LiveTake(co_await agentkit_host::OpenSqliteSessionStoreAsync(database));
          const auto image = LiveTake(co_await store->LoadAsync());
          const auto row = std::ranges::find(image.records, session_id.value, &kit::StoreValue::key);
          if (row == image.records.end()) throw std::runtime_error("The original design session was not stored");
          const auto directory = std::ranges::find_if(image.records, [&](const auto& entry) {
            return entry.collection == "agentkit.session-directory" && entry.key == session_id.value;
          });
          if (directory == image.records.end()) throw std::runtime_error("The original design directory was not stored");
          const auto* start = reinterpret_cast<const std::uint8_t*>(row->data.data());
          auto document = nlohmann::json::from_cbor(start, start + row->data.size());
          document["schema"] = 1;
          auto& session = document.at("session");
          auto& data = session.at("data");
          const auto call = std::ranges::find_if(data.at("tools"), [&](const auto& tool) {
            return tool.at("id") == original_call.value;
          });
          if (call == data.at("tools").end()) throw std::runtime_error("The design publication was not stored");
          call->erase("effects");
          bool found_result = false;
          for (auto& run : session.at("runs")) {
            for (auto& pair : run.at("tool_requests")) {
              auto& request = pair.at(1);
              if (request.at("call") != original_call.value) continue;
              request.at("result").at("effects") = nlohmann::json::array();
              found_result = true;
            }
          }
          if (!found_result) throw std::runtime_error("The original design publication result was not stored");
          const auto artifact = std::ranges::find_if(data.at("artifacts"), [&](const auto& item) {
            return item.at("record").at("call") == original_call.value;
          });
          if (artifact == data.at("artifacts").end()) throw std::runtime_error("The design artifact was not stored");
          auto& dependencies = artifact->at("record").at("dependencies");
          if (preserve_predecessor) {
            dependencies = original_dependencies;
          } else {
            original_dependencies = dependencies;
            if (original_dependencies.empty()) throw std::runtime_error("The stored design has no predecessor");
            dependencies = nlohmann::json::array();
          }
          const auto encoded = nlohmann::json::to_cbor(document);
          const auto* bytes = reinterpret_cast<const std::byte*>(encoded.data());
          kit::StoreTransaction update{{kit::NewCommandId().value}, image.revision,
              {{row->collection, row->key, row->revision, Bytes(bytes, bytes + encoded.size())},
               {directory->collection, directory->key, directory->revision, directory->data}}};
          LiveTake(co_await store->CommitAsync(std::move(update)));
        } catch (...) {
          failure = std::current_exception();
        }
        done = true;
      });
    }}}};
    UiTest edit(edit_store);
    Wait(edit, [&] { return done; }, "Could not prepare the stored legacy design");
    if (failure) std::rethrow_exception(failure);
  };
  const auto open_design = [&](UiTest& ui) {
    auto entry = ConversationRow(ui, title);
    Wait(ui, [&] { return entry.Exists(); }, "The design conversation did not reopen");
    entry.Tap();
    const auto target = ReviewCard("Review artifact v3");
    auto card = ui.Find(target);
    Wait(ui, [&] { return card.Exists() && card.One().enabled; }, "The stored design card was unavailable");
    if (!card.One().in_viewport) {
      const auto history = ui.Find(UiSelector::Key("agent-chat-history"));
      history.ScrollBy({0.0F, 10000.0F});
      if (!card.One().in_viewport)
        card = history.ScrollUntil(target, {.step = {0.0F, -95.0F}});
    }
    card.Tap();
    Wait(ui, [&] { return ShowsText(ui, "Expanded preferences") && ShowsText(ui, "Version 3"); },
        "The stored design revision did not open");
  };
  use_legacy_publication(false);
  {
    UiTest ui(app, {.viewport = {1080.0F, 900.0F}});
    open_design(ui);
    const auto legacy = open_snapshot(ui, [](const auto& state) { return !state.summary.active_run; });
    if (!call_for(*legacy, 3).effects.empty() || ui.Find(ButtonText("Restore previous version")).Exists())
      throw std::runtime_error("A design without a recorded predecessor became restorable");
  }
  runtime.reset();
  tasks.reset();
  use_legacy_publication(true);
  {
    UiTest ui(app, {.viewport = {1080.0F, 900.0F}});
    open_design(ui);
    const auto legacy = open_snapshot(ui, [](const auto& state) { return !state.summary.active_run; });
    const auto repaired = call_for(*legacy, 3);
    if (repaired.id != original_call || repaired.state != kit::ToolCallState::Succeeded ||
        repaired.effects.size() != 1 || repaired.effects.front().undo != kit::UndoRef{"2", kit::UndoSupport::RestoreVersion})
      throw std::runtime_error("The original publication could not recover its exact previous version");
    TapControl(ui, ButtonText("Restore previous version"), "Restore previous version", "design-review-scroll");
    Wait(ui, [&] { return ui.Find(UiSelector::Text("Review design restore")).Exists(); }, "Restore confirmation did not open");
    OpenApprovalArtifact(ui, previous);
    Wait(ui, [&] { return ShowsText(ui, "Compact preferences") && ui.Find(UiSelector::Text("Version 2")).Exists(); },
        "The restore approval did not show the exact previous design");
    TapFormButton(ui, "Back to conversation");
    const auto pending = open_snapshot(ui, [](const auto& state) { return state.summary.pending_interactions == 1; });
    approval = pending->interactions.back();
    if (pending->artifacts.size() != 3 || std::get<kit::ToolApproval>(approval.body).preview.artifacts != std::vector{current, previous})
      throw std::runtime_error("The restore preview changed the design before approval");
  }
  runtime.reset();
  tasks.reset();
  {
    UiTest ui(app, {.viewport = {1080.0F, 900.0F}});
    auto entry = PendingConversation(ui, std::string(title));
    Wait(ui, [&] { return entry.Exists(); }, "The design restore approval did not survive restart");
    entry.Tap();
    const auto resumed = open_snapshot(ui, [](const auto& state) { return state.summary.pending_interactions == 1; });
    const auto& pending = resumed->interactions.back();
    if (pending.id != approval.id || pending.version != approval.version ||
        std::get<kit::ToolApproval>(pending.body).plan != std::get<kit::ToolApproval>(approval.body).plan) {
      throw std::runtime_error("Restart changed the approved design restore identity");
    }
    ApproveConversationChange(ui);
    const auto restored = open_snapshot(ui, [](const auto& state) { return !state.summary.active_run && state.artifacts.size() == 4; });
    const auto applied = call_for(*restored, 4);
    const auto ref = applied.artifacts.front();
    if (ref.id != current.id || applied.reverts != original_call || applied.effects.size() != 1 ||
        applied.source_changes.size() != 1 || applied.state != kit::ToolCallState::Succeeded) {
      throw std::runtime_error("The new design version did not record the original publication and restore");
    }
    CheckText(file_for(applied), previous_content);
    CheckText(file_for(call_for(*restored, 2)), previous_content);
    CheckText(file_for(call_for(*restored, 3)), current_content);
    bool checked = false;
    std::string audit_error;
    tasks->Launch([&]() -> Task<void> {
      try {
        auto result = LiveTake(co_await runtime->Artifacts().ReadAsync(ref));
        if (result.dependencies.size() != 1 || result.dependencies.front().input.source != kit::SourceRef{previous} ||
            result.source_change != applied.source_changes.front()) throw std::runtime_error("The design restore lost its copied source");
        kit::ArtifactImpactQuery query{.project = *restored->summary.project, .change_command = result.source_change};
        const auto change = LiveTake(co_await runtime->Artifacts().InspectImpactAsync(std::move(query))).recorded_change;
        if (change != kit::SourceChange{{current}, kit::SourceRef{ref}, kit::SourceChangeKind::Reverted})
          throw std::runtime_error("The design restore was not recorded against the replaced artifact version");
        checked = true;
      } catch (const std::exception& error) { audit_error = error.what(); }
    });
    Wait(ui, [&] { return checked || !audit_error.empty(); }, "The design restore audit did not finish");
    if (!audit_error.empty()) throw std::runtime_error(audit_error);
  }
}

enum class CodeRevertCase { Normal, Partial, InterruptedPartial };

void VerifyCodeRevert(const File& directory, CodeRevertCase scenario = CodeRevertCase::Normal) {
  const auto workspace = directory.Child("code");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the restore workspace");
  const auto config = workspace.Child("config.txt");
  const auto settings = workspace.Child("settings.html");
  WriteFixture(config, "mode=disabled\n");
  WriteFixture(settings, SettingsPage(false));
  constexpr auto title = "Enable mode for restore";
  constexpr auto prepare_label = "Prepare revert";
  constexpr auto status_label = "Return to the conversation to review the reverse patch.";
  kit::ModelRegistration model{{{"preview.revert-test"}, 1}, {"preview", "restore-fixture", "script", {}},
                               std::make_shared<PatchModel>()};
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  kit::ProjectId project;
  const auto interrupt = std::make_shared<ToolResultInterruption>();
  const auto restore = directory.Child("workspace-evidence").Child("restore");
  PreviewStoreAdapter adapt_store;
  if (scenario == CodeRevertCase::InterruptedPartial) {
    adapt_store = [restore, interrupt](auto store) {
      return std::make_shared<UnconfirmedToolResultStore>(std::move(store), interrupt, [restore](const auto& call) {
        return restore.Child(call.value + ".revert-0.applied");
      });
    };
  }
  const auto hook = MakeRunSettingsTestInstaller(directory.Child("sessions.sqlite3"), workspace, {model},
      [&](auto started, std::optional<kit::WorkspaceId>, kit::ProjectId current) -> Task<void> {
        runtime = LiveTake(std::move(started));
        project = std::move(current);
        tasks = UseApplicationTaskScope();
        co_return;
      }, false, std::move(adapt_store));
  Application application{App, {.application_hooks = {hook}}};
  const UiTestOptions options{.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  const auto snapshot = [&](UiTest& preview) {
    Wait(preview, [&] { return tasks && runtime; }, "Restore runtime did not start");
    std::shared_ptr<const kit::SessionSnapshot> result;
    tasks->Launch([&]() -> Task<void> {
      const auto list = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
      const auto found = std::ranges::find(list.sessions, title, &kit::SessionSummary::title);
      if (found == list.sessions.end()) co_return;
      auto session = LiveTake(co_await runtime->Sessions().OpenAsync(found->id));
      result = session->Snapshot();
    });
    Wait(preview, [&] { return bool(result); }, "Restore snapshot was not available");
    return result;
  };
  const auto open_artifact = [&](UiTest& preview) {
    auto review = preview.Find(ReviewCard("Review artifact v1"));
    Wait(preview, [&] { return review.Count() == 1 && review.One().in_viewport; }, "The applied change artifact was not available");
    review.Tap();
    const auto files = preview.Find(UiSelector::Key("workspace-review-files"));
    const auto scope = preview.Find(UiSelector::Key("workspace-revert-scope"));
    Wait(preview, [&] { return files.Exists() && scope.Exists() &&
        preview.Find(UiSelector::Key("workspace-applied-diff/config.txt")).Exists(); },
        "The applied review did not open on the first recorded diff");
    if (preview.Find(UiSelector::Type<Checkbox>()).Exists() ||
        ReviewedDiff(preview).find("+mode=enabled") == std::string::npos)
      throw std::runtime_error("The applied review started in the revert scope or showed the wrong version");
    TapControl(preview, UiSelector::Key("workspace-review-file/settings.html"), "The second changed file was not selectable");
    Wait(preview, [&] { return preview.Find(UiSelector::Key("workspace-applied-diff/settings.html")).Exists() &&
        ReviewedDiff(preview).find("Enabled") != std::string::npos; },
        "The review did not display the recorded versions for the selected file");
    const auto diff = preview.Find(UiSelector::Key("workspace-applied-diff/settings.html"));
    if (files.One().bounds.x + files.One().bounds.width > diff.One().bounds.x + 1.0F)
      throw std::runtime_error("The wide diff did not place its file list beside the editor");
    preview.SetWindowMetrics({.viewport = {680.0F, 880.0F}});
    Wait(preview, [&] { return files.One().bounds.y + files.One().bounds.height <= diff.One().bounds.y + 1.0F &&
        ReviewedDiff(preview).find("Enabled") != std::string::npos; },
        "The file list did not stack in the narrowed review or lost the selected diff");
    preview.SetWindowMetrics({.viewport = {1080.0F, 880.0F}});
    Wait(preview, [&] { return files.One().bounds.x + files.One().bounds.width <= diff.One().bounds.x + 1.0F &&
        scope.One().in_viewport; }, "The expanded diff did not restore its file rail and visible actions");
    scope.Tap();
    Wait(preview, [&] { return preview.Find(ButtonText(prepare_label)).Exists(); }, "The applied change did not offer restore");
  };
  const auto prepare = [&](UiTest& preview) {
    TapFormButton(preview, prepare_label);
    Wait(preview, [&] { return preview.Find(UiSelector::Text(status_label)).Exists(); }, "The reverse patch was not accepted");
    TapFormButton(preview, "Back to conversation");
    Wait(preview, [&] { return preview.Find(UiSelector::Text("Review reverse patch")).Exists(); }, "The reverse patch did not await approval");
  };
  kit::ToolCallId original;
  kit::ArtifactRef evidence;
  kit::ResourceRef config_applied;
  kit::InteractionSnapshot restore_approval;
  const std::string concurrent_edit = "User edited the second file during revert\n";
  {
    UiTest preview(application, options);
    PrepareCodeChange(preview, title);
    TapFormButton(preview, "Approve");
    Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists() && preview.Find(ReviewCard("Review artifact v1")).Exists(); },
        "The original patch did not publish its audit evidence");
    auto applied = snapshot(preview);
    const auto& call = applied->tools.back();
    if (call.state != kit::ToolCallState::Succeeded || call.effects.size() != 2 || call.artifacts.size() != 1 ||
        !std::ranges::all_of(call.effects, [](const auto& effect) { return effect.after && effect.undo.has_value(); })) {
      throw std::runtime_error("The applied files did not record two restorable effects");
    }
    original = call.id;
    evidence = call.artifacts.front();
    config_applied = *call.effects.front().after;
    open_artifact(preview);
    prepare(preview);
    const auto pending = snapshot(preview);
    const auto& reverse = std::get<kit::ToolApproval>(pending->interactions.back().body);
    if (reverse.preview.artifacts.size() != 2) throw std::runtime_error("The reverse approval did not include both per-file diffs");
    OpenApprovalArtifact(preview, reverse.preview.artifacts.front());
    auto diff = preview.Find(UiSelector::Key("artifact-text"));
    try {
      Wait(preview, [&] { return diff.Exists() && !ReviewedDiff(preview).empty(); }, "The reverse diff did not open");
    } catch (...) {
      static_cast<void>(directory.Child("reverse-diff.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
      throw;
    }
    if (ReviewedDiff(preview).find("-mode=enabled\n+mode=disabled") == std::string::npos)
      throw std::runtime_error("The reverse diff did not show the original code");
    TapFormButton(preview, "Back to conversation");
    if (scenario != CodeRevertCase::Normal) {
      const auto pending = snapshot(preview);
      interrupt->target = pending->summary.id;
      interrupt->call = std::get<kit::ToolApproval>(pending->interactions.back().body).call;
      concurrent_code_edit.store(std::make_shared<const ConcurrentCodeEdit>(ConcurrentCodeEdit{
          interrupt->call, settings, concurrent_edit}));
      ApproveConversationChange(preview);
      if (scenario == CodeRevertCase::InterruptedPartial) {
        Wait(preview, [&] { return interrupt->happened; }, "The reverse result commit was not interrupted after the file write");
      } else {
        Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The partial reverse patch did not settle");
        const auto finished = snapshot(preview);
        TapControl(preview, RevealChatTool(preview, *finished, interrupt->call),
            "The partial reverse result could not be expanded", "agent-chat-history", -96.0F);
        Wait(preview, [&] { return ShowsText(preview, "Applied: config.txt\nSkipped: settings.html"); },
            "A partial reverse patch did not report both file results");
      }
      if (restore.Child(interrupt->call.value + ".revert-1.issued").Exists())
        throw std::runtime_error("The reverse patch attempted replacement after the user edit");
      CheckText(config, "mode=disabled\n");
      CheckText(settings, concurrent_edit);
    } else {
      WriteFixture(settings, "User edited after restore review\n");
      ApproveConversationChange(preview);
      Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "A stale restore did not settle");
      if (snapshot(preview)->tools.back().state != kit::ToolCallState::Conflict)
        throw std::runtime_error("The reverse patch did not record the version conflict");
      CheckText(config, "mode=enabled\n");
      CheckText(settings, "User edited after restore review\n");
      WriteFixture(settings, SettingsPage(true));
      open_artifact(preview);
      auto excluded = preview.Find(UiSelector::Type<Checkbox>());
      if (excluded.Count() != 2) throw std::runtime_error("The review did not show both applied files");
      const auto file = excluded.All().back();
      preview.Find(UiSelector::Key(std::get<std::string>(*file.key))).Tap();
      prepare(preview);
      restore_approval = snapshot(preview)->interactions.back();
      if (std::get<kit::ToolApproval>(restore_approval.body).preview.targets.size() != 1)
        throw std::runtime_error("The reverse patch did not bind the selected scope");
      CheckText(config, "mode=enabled\n");
    }
  }
  tasks.reset();
  runtime.reset();
  if (scenario != CodeRevertCase::Normal) {
    UiTest preview(application, options);
    auto entry = ConversationRow(preview, title);
    Wait(preview, [&] { return entry.Exists(); }, "The reverse change conversation did not survive restart");
    entry.Tap();
    auto review = preview.Find(ReviewCard("Review artifact v1"));
    Wait(preview, [&] { return review.Exists() && review.One().in_viewport; }, "The original change audit was unavailable");
    review.Tap();
    const auto interrupted = snapshot(preview);
    const auto& pending = interrupted->tools.back();
    if (pending.reverts != original || pending.id != interrupt->call)
      throw std::runtime_error("The original reverse call did not survive restart");
    const auto reverse_run = std::ranges::find(interrupted->runs, pending.run, &kit::RunSnapshot::id);
    if (reverse_run == interrupted->runs.end()) throw std::runtime_error("The original reverse Run was unavailable");
    const std::string later_edit = "User edited the reverted file after the interrupted write\n";
    if (scenario == CodeRevertCase::InterruptedPartial) {
      if (pending.state != kit::ToolCallState::ResultUnknown)
        throw std::runtime_error("An unconfirmed reverse write was not marked unknown");
      std::optional<kit::AgentResult<kit::Receipt<kit::ChangePlanAccepted>>> repeated;
      tasks->Launch([&]() -> Task<void> {
        kit::RevertRequest request{interrupted->summary.id, original, {{config_applied.id, config_applied}}};
        repeated = co_await runtime->Artifacts().PrepareRevertAsync(kit::NewCommandId(), std::move(request));
      });
      Wait(preview, [&] { return repeated.has_value(); }, "The overlapping reverse request did not settle");
      if (repeated->Succeeded() || repeated->Error().code != kit::ErrorCode::ResultUnknown)
        throw std::runtime_error("An unresolved reverse call did not block another request for the same file");
      const auto written = restore.Child(interrupt->call.value + ".revert-0.applied");
      const auto held = restore.Child(interrupt->call.value + ".revert-0.held");
      if (!written.MoveTo(held)) throw std::runtime_error("Could not simulate a missing reverse write receipt");
      WriteFixture(config, later_edit);
      TapFormButton(preview, "Check revert result");
      Wait(preview, [&] { return ShowsText(preview, "The original replacement could not be confirmed: config.txt"); },
          "A missing reverse write receipt did not leave the result unresolved");
      if (preview.Find(ButtonText(prepare_label)).Exists() || snapshot(preview)->tools.back().reconciliation)
        throw std::runtime_error("A missing receipt allowed a new reverse plan or settled the previous one");
      if (!held.MoveTo(written)) throw std::runtime_error("Could not restore the reverse write receipt");
      TapFormButton(preview, "Check revert result");
      Wait(preview, [&] { return ShowsText(preview, "Revert result verified"); }, "The original reverse call did not settle");
    }
    Wait(preview, [&] { return ShowsText(preview, "Reverted: config.txt") && ShowsText(preview, "Skipped: settings.html"); },
        "The original change audit did not show the confirmed file results");
    const auto restored = snapshot(preview);
    const auto& call = restored->tools.back();
    const auto prior = std::ranges::find(restored->tools, original, &kit::ToolCallSnapshot::id);
    const auto run = std::ranges::find(restored->runs, pending.run, &kit::RunSnapshot::id);
    if (prior == restored->tools.end() || prior->state != kit::ToolCallState::Succeeded || run == restored->runs.end() ||
        run->state != reverse_run->state || call.id != pending.id || call.state != kit::ToolCallState::PartiallyApplied ||
        call.source_changes.size() != 1 || call.effects.size() != 2 ||
        call.effects[0].resource.value != config.Path() || call.effects[0].state != kit::ResourceEffectState::Applied ||
        !call.effects[0].after || !call.effects[0].undo || call.effects[1].resource.value != settings.Path() ||
        call.effects[1].state != kit::ResourceEffectState::Unchanged || call.effects[1].undo ||
        call.reconciliation.has_value() != (scenario == CodeRevertCase::InterruptedPartial)) {
      throw std::runtime_error("The recovered reversal lost its result, original Run, or individual resource effects");
    }
    CheckText(config, scenario == CodeRevertCase::InterruptedPartial ? later_edit : "mode=disabled\n");
    CheckText(settings, concurrent_edit);
    bool checked = false;
    tasks->Launch([&]() -> Task<void> {
      kit::ArtifactImpactQuery query{.project = project, .change_command = call.source_changes.front()};
      const auto impact = LiveTake(co_await runtime->Artifacts().InspectImpactAsync(std::move(query)));
      checked = impact.recorded_change && impact.recorded_change->kind == kit::SourceChangeKind::Reverted &&
          impact.recorded_change->before.source == kit::SourceRef{config_applied} &&
          std::ranges::any_of(impact.affected, [&](const auto& item) { return item.affected == evidence; });
    });
    Wait(preview, [&] { return checked; }, "The partial reverse effect did not locate its original implementation evidence");
    return;
  }
  {
    UiTest preview(application, options);
    auto entry = PendingConversation(preview, std::string(title));
    Wait(preview, [&] { return entry.Exists(); }, "The restore approval did not survive restart");
    entry.Tap();
    const auto pending = snapshot(preview)->interactions.back();
    if (pending.id != restore_approval.id || pending.version != restore_approval.version ||
        std::get<kit::ToolApproval>(pending.body).plan != std::get<kit::ToolApproval>(restore_approval.body).plan)
      throw std::runtime_error("Restart changed the approved restore identity");
    ApproveConversationChange(preview);
    Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The approved reverse patch did not settle");
    CheckText(config, "mode=disabled\n");
    CheckText(settings, SettingsPage(true));
    const auto restored = snapshot(preview);
    const auto& call = restored->tools.back();
    const auto previous = std::ranges::find(restored->tools, original, &kit::ToolCallSnapshot::id);
    if (previous == restored->tools.end() || previous->state != kit::ToolCallState::Succeeded || call.reverts != original ||
        call.state != kit::ToolCallState::Succeeded || call.effects.size() != 1 || call.source_changes.size() != 1) {
      throw std::runtime_error("The original and reverse effects were not audited separately");
    }
    bool checked = false;
    std::string audit_error;
    tasks->Launch([&]() -> Task<void> {
      try {
        const auto queued = std::ranges::find_if(restored->queue, [&](const auto& item) { return item.run == call.run; });
        if (queued == restored->queue.end()) throw std::runtime_error("The completed restore lost its command");
        const auto command = std::get<kit::CommandId>(queued->input);
        const auto progress = LiveTake(co_await runtime->Commands().ReadAsync(command));
        kit::RevertRequest replay_request{restored->summary.id, original, {{config_applied.id, config_applied}}};
        const auto replay = LiveTake(co_await runtime->Artifacts().PrepareRevertAsync(command, std::move(replay_request)));
        if (progress.state != kit::CommandState::Applied || replay.stamp.commit != progress.accepted.commit ||
            std::get<kit::ChangePlanAccepted>(replay.outcome).queue_item != queued->id || !progress.result ||
            std::get<kit::ChangePlanAccepted>(*progress.result).call != call.id) {
          throw std::runtime_error("Restore replay did not preserve its receipt and resolved call");
        }
        kit::ArtifactImpactQuery query{.project = project, .change_command = call.source_changes.front()};
        const auto impact = LiveTake(co_await runtime->Artifacts().InspectImpactAsync(std::move(query)));
        checked = impact.recorded_change && impact.recorded_change->kind == kit::SourceChangeKind::Reverted &&
            impact.recorded_change->before.source == kit::SourceRef{config_applied} &&
            std::ranges::any_of(impact.affected, [&](const auto& item) { return item.affected == evidence; });
      } catch (const std::exception& error) {
        audit_error = error.what();
      }
    });
    Wait(preview, [&] { return checked || !audit_error.empty(); }, "The restore audit did not locate the implementation affected by the change");
    if (!audit_error.empty()) throw std::runtime_error(audit_error);
  }
  tasks.reset();
  runtime.reset();
  const Application without_code{App, {.application_hooks = {MakeRunSettingsTestInstaller(directory.Child("sessions.sqlite3"),
      workspace, {}, [&](auto started, auto, auto) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      })}}};
  constexpr auto unavailable = "The session's agent revision is unavailable";
  const auto open_session = [&](UiTest& preview) {
    auto entry = ConversationRow(preview, title);
    Wait(preview, [&] { return entry.Exists(); }, "The old code session did not reopen without its agent");
    entry.Tap();
  };
  const auto failure = UiSelector::Key("artifact-change-queue-error");
  {
    UiTest preview(without_code, options);
    open_session(preview);
    const auto before = snapshot(preview);
    open_artifact(preview);
    TapFormButton(preview, prepare_label);
    auto retry = preview.Find(ButtonText(prepare_label));
    Wait(preview, [&] { return ShowsText(preview, unavailable) && retry.Exists() && retry.One().enabled; },
        "The revert review did not report the rejected start and restore its controls");
    const auto after = snapshot(preview);
    const auto& queued = after->queue.back();
    if (after->queue.size() != before->queue.size() + 1 || queued.state != kit::QueueItemState::Rejected || queued.run ||
        !queued.reason || queued.reason->message != unavailable || after->runs.size() != before->runs.size() ||
        after->summary.pending_interactions || ShowsText(preview, status_label))
      throw std::runtime_error("A failed start appeared to prepare or execute a reverse patch");
    TapFormButton(preview, "Back to conversation");
    Wait(preview, [&] { return preview.Find(failure).Exists() && ShowsText(preview, unavailable); },
        "Leaving the review hid the rejected start");
  }
  tasks.reset();
  runtime.reset();
  {
    UiTest preview(without_code, options);
    open_session(preview);
    Wait(preview, [&] { return preview.Find(failure).Exists() && ShowsText(preview, unavailable); },
        "Reopening the conversation hid the rejected start");
    CheckText(config, "mode=disabled\n");
    CheckText(settings, SettingsPage(true));
  }
}

enum class EditorBaselineCase { Current, EditorChanged, DiskChanged, FullAccess };
enum class EditorAcceptanceStage { Complete, Prepare, Resume };

void VerifyCodeEditorBaseline(const File& directory, EditorBaselineCase scenario,
    EditorAcceptanceStage stage = EditorAcceptanceStage::Complete) {
  const auto workspace = directory.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the editor workspace");
  const auto config = workspace.Child("config.txt");
  const auto settings = workspace.Child("settings.html");
  const auto marker = workspace.Child("tested.txt");
  const auto approval_identity = directory.Child("approval.txt");
  const std::string disk = "mode=disabled\n";
  const std::string draft = disk + "owner=preview\n";
  const std::string title = "Enable mode using the unsaved editor draft";
  const bool resuming = stage == EditorAcceptanceStage::Resume;
  if (!resuming) {
    WriteFixture(config, disk);
    WriteFixture(settings, SettingsPage(false));
    WriteFixture(workspace.Child("verify.cmake"), "file(WRITE \"tested.txt\" \"executed\")\n");
    WriteFixture(workspace.Child("CTestTestfile.cmake"),
        "add_test(verify \"" AGENTKIT_PREVIEW_CMAKE "\" \"-P\" \"verify.cmake\")\n");
  }
  kit::ModelRegistration model{{{"preview.test-editor"}, 1}, {"preview", "editor-baseline", "script", {}},
                               std::make_shared<EditorPatchModel>(resuming)};
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  Application application{App, {.application_hooks = {MakeCodeTestInstaller(directory.Child("sessions.sqlite3"), workspace,
      std::move(model), File(AGENTKIT_PREVIEW_CTEST), {}, [&](auto started, auto, auto) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      })}}};
  UiTest preview(application, {.viewport = {1080.0F, 920.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  const auto check_editor_entry = [&] {
    auto title_view = preview.Find(UiSelector::Key("agent-chat-title"));
    auto header_view = preview.Find(UiSelector::Key("agent-chat-heading"));
    auto edit = preview.Find(UiSelector::Key("workspace-actions"));
    Wait(preview, [&] { return title_view.Exists() && header_view.Exists() && edit.Exists() && edit.One().in_viewport; },
        "Workspace action is missing from the conversation heading");
    const auto title = title_view.One().bounds;
    const auto heading = header_view.One().bounds;
    const auto action = edit.One().bounds;
    if (heading.height > 56.0F || title.width <= 0.0F || action.x < title.x + title.width - 1.0F ||
        action.y >= title.y + title.height || action.y + action.height <= title.y ||
        action.x + action.width > heading.x + heading.width + 1.0F || action.width >= heading.width) {
      throw std::runtime_error("Workspace action escaped the conversation column");
    }
  };
  const auto active_approval = [&] {
    Wait(preview, [&] { return tasks && runtime; }, "Editor acceptance runtime did not start");
    std::shared_ptr<const kit::SessionSnapshot> snapshot;
    tasks->Launch([&]() -> Task<void> {
      const auto list = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
      const auto found = std::ranges::find(list.sessions, title, &kit::SessionSummary::title);
      if (found == list.sessions.end()) co_return;
      auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(found->id));
      snapshot = chat->Snapshot();
    });
    Wait(preview, [&] { return bool(snapshot); }, "Editor approval snapshot was unavailable");
    for (const auto& interaction : snapshot->interactions) {
      const auto* approval = std::get_if<kit::ToolApproval>(&interaction.body);
      if (interaction.state == kit::InteractionState::Pending && approval && approval->preview.title == "Review workspace changes" && interaction.run) {
        return snapshot->summary.id.value + '\n' + interaction.run->value + '\n' + interaction.id.value + '\n' +
            std::to_string(interaction.version) + '\n' + approval->call.value + '\n' + approval->plan.value;
      }
    }
    throw std::runtime_error("Editor changes did not request an approval");
  };
  const auto enter_editor = [&](const char* entry, bool enter_path) {
    if (enter_path) TapWorkspaceAction(preview, entry);
    else TapFormButton(preview, entry);
    auto path = preview.Find(UiSelector::Key("workspace-editor-path"));
    Wait(preview, [&] { return path.Exists(); }, "Workspace editor path was unavailable");
    if (enter_path) {
      if (preview.Find(ButtonText("Open file")).One().enabled)
        throw std::runtime_error("Opening an editor file was available before entering its path");
      path.Tap();
      auto focused_path = preview.Find(UiSelector::AllOf(UiSelector::Key("workspace-editor-path"), UiSelector::Focused(true)));
      Wait(preview, [&] { return focused_path.Exists(); }, "Workspace editor path did not receive focus");
      path.ReplaceText("config.txt");
    } else if (path.One().value != "config.txt") {
      throw std::runtime_error("The diff did not locate the workspace source");
    }
    TapFormButton(preview, "Open file");
    auto editor = preview.Find(UiSelector::Key("workspace-editor"));
    Wait(preview, [&] { return editor.Exists() && editor.One().in_viewport; }, "Workspace code editor did not open the file");
    editor.Tap();
  };
  const auto close_editor = [&] {
    TapFormButton(preview, "Done");
    Wait(preview, [&] { return !preview.Find(UiSelector::Key("workspace-editor-path")).Exists(); },
        "Workspace editor did not close");
  };
  const auto append = [&](std::size_t offset, std::string text) {
    const auto active = preview.ActiveTextInput();
    if (!active) throw std::runtime_error("Workspace editor did not focus for editing");
    const auto end = static_cast<TextOffset>(offset);
    const TextInputCommand select{.kind = TextInputCommandKind::SetSelection, .selection_after = TextSelection{end, end}};
    const TextInputCommand insert{.kind = TextInputCommandKind::CommitText, .text = std::move(text)};
    if (preview.SendTextInput({active->session_id, {select, insert}}).result_code != TextInputResultCode::Ok)
      throw std::runtime_error("Could not edit the unsaved workspace file");
    preview.Pump();
  };
  if (resuming) {
    auto session = PendingConversation(preview, title);
    Wait(preview, [&] { return session.Exists() && session.One().in_viewport; }, "The original editor approval was not listed after restart");
    session.Tap();
    CheckText(approval_identity, active_approval());
  } else {
    ChooseDraftAssistant(preview, "Code");
    if (scenario == EditorBaselineCase::FullAccess) {
      SetExecutionMode(preview, "Full Access");
    }
    SendNewConversation(preview, title);
    if (scenario == EditorBaselineCase::Current && stage == EditorAcceptanceStage::Complete) {
      check_editor_entry();
      preview.SetWindowMetrics({.viewport = {520.0F, 680.0F}});
      preview.Pump();
      check_editor_entry();
      preview.SetWindowMetrics({.viewport = {1080.0F, 920.0F}});
      preview.Pump();
    }
    enter_editor("Edit workspace file", true);
    append(disk.size(), "owner=preview\n");
    close_editor();
    CheckText(config, disk);
    if (scenario == EditorBaselineCase::FullAccess) {
      ShareWorkspaceScope(preview);
      Wait(preview, [&] { return marker.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
          "Full Access did not apply and verify the editor patch without an approval");
      bool checked = false;
      tasks->Launch([&]() -> Task<void> {
        const auto list = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
        const auto found = std::ranges::find(list.sessions, title, &kit::SessionSummary::title);
        if (found == list.sessions.end()) co_return;
        const auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(found->id));
        const auto snapshot = chat->Snapshot();
        checked = snapshot->runs.back().execution_profile == agentkit_preview::FullAccessProfile &&
            std::ranges::none_of(snapshot->interactions, [](const auto& interaction) {
              return std::holds_alternative<kit::ToolApproval>(interaction.body);
            });
      });
      Wait(preview, [&] { return checked; }, "Full Access recorded a tool approval for the editor patch");
      CheckText(config, "mode=enabled\nowner=preview\n");
      CheckText(settings, SettingsPage(true));
      return;
    }
    SubmitWorkspaceScope(preview);
    if (stage == EditorAcceptanceStage::Prepare) WriteFixture(approval_identity, active_approval());
  }
  CheckText(config, disk);
  CheckText(settings, SettingsPage(false));
  TapReviewCard(preview, "Review attachment 1");
  auto diff = preview.Find(UiSelector::Key("artifact-text"));
  Wait(preview, [&] { return diff.Exists() && !ReviewedDiff(preview).empty(); }, "The editor-based patch preview did not open");
  if (std::ranges::any_of(preview.Find(ButtonText("Edit workspace file")).All(), &UiNodeInfo::in_viewport))
    throw std::runtime_error("Conversation workspace actions appeared on the diff review page");
  if (ReviewedDiff(preview).find("-mode=disabled\n+mode=enabled\n+owner=preview") == std::string::npos)
    throw std::runtime_error("The reviewed patch did not show everything that would reach disk");
  enter_editor("Open editor source", false);
  const bool stale_editor = scenario == EditorBaselineCase::EditorChanged;
  if (resuming) {
    if (!preview.Find(ButtonText("Discard draft")).Exists() ||
        ShowsText(preview, "The reviewed editor version is no longer current.") != stale_editor) {
      throw std::runtime_error("Reopened editor did not restore the correct draft version");
    }
  } else if (stale_editor) {
    append(draft.size(), "revision=2\n");
  }
  close_editor();
  TapFormButton(preview, "Back to conversation");
  check_editor_entry();
  if (stage == EditorAcceptanceStage::Prepare) return;
  const std::string external = "mode=overridden\n";
  if (scenario == EditorBaselineCase::DiskChanged) WriteFixture(config, external);
  TapFormButton(preview, "Approve");
  if (scenario == EditorBaselineCase::Current) {
    Wait(preview, [&] { return ShowsText(preview, "Run workspace tests"); }, "Approved editor patch did not request verification");
    TapFormButton(preview, "Approve");
    Wait(preview, [&] { return marker.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Workspace verification did not finish");
    CheckText(config, "mode=enabled\nowner=preview\n");
    CheckText(settings, SettingsPage(true));
  } else {
    const auto reason = scenario == EditorBaselineCase::DiskChanged ? "File changed since the patch was drafted: config.txt"
        : "Editor or disk baseline changed: config.txt";
    Wait(preview, [&] { return ShowsText(preview, reason) && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The stale editor patch did not report the conflict");
    CheckText(config, scenario == EditorBaselineCase::DiskChanged ? external : disk);
    CheckText(settings, SettingsPage(false));
    if (marker.Exists()) throw std::runtime_error("Verification ran after a stale editor approval");
    enter_editor("Edit workspace file", true);
    TapFormButton(preview, "Discard draft");
    Wait(preview, [&] { return !preview.Find(ButtonText("Discard draft")).Exists() && preview.Find(ButtonText("Open file")).One().enabled; },
        "The stale editor draft was not discarded");
    close_editor();
    CheckText(config, scenario == EditorBaselineCase::DiskChanged ? external : disk);
  }
}

enum class CodeFailureCase { Partial, Verification, Interrupted, InterruptedPartial };

void VerifyCodeFailure(const File& directory, CodeFailureCase scenario) {
  const bool partial = scenario == CodeFailureCase::Partial || scenario == CodeFailureCase::InterruptedPartial;
  const bool interrupted = scenario == CodeFailureCase::Interrupted || scenario == CodeFailureCase::InterruptedPartial;
  const bool retry_before_patch = scenario == CodeFailureCase::Verification;
  const auto workspace = directory.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the code failure workspace");
  const auto config = workspace.Child("config.txt");
  const auto settings = workspace.Child("settings.html");
  const auto marker = workspace.Child("tested.txt");
  const std::string user_edit = "User edited the second file during the patch\n";
  WriteFixture(config, "mode=disabled\n");
  WriteFixture(settings, SettingsPage(false));
  WriteFixture(workspace.Child("verify.cmake"),
      "file(WRITE \"tested.txt\" \"executed\")\nstring(ASCII 27 escape)\n"
      "message(FATAL_ERROR \"${escape}[31mFixture verification failed${escape}[0m\")\n");
  WriteFixture(workspace.Child("CTestTestfile.cmake"),
      "add_test(verify \"" AGENTKIT_PREVIEW_CMAKE "\" \"-P\" \"verify.cmake\")\n");
  const std::string title = partial ? "Apply code patch with a concurrent edit" : "Apply code patch and run a failing test";
  kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}},
                               std::make_shared<PatchModel>(retry_before_patch)};
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  const auto interruption = std::make_shared<ToolResultInterruption>();
  const auto restore = directory.Child("workspace-evidence").Child("restore");
  PreviewStoreAdapter adapt_store;
  if (interrupted) {
    adapt_store = [restore, interruption, partial](auto store) {
      return std::make_shared<UnconfirmedToolResultStore>(std::move(store), interruption, [restore, partial](const auto& call) {
        return restore.Child(call.value + (partial ? ".patch-0.applied" : ".patch-1.applied"));
      });
    };
  }
  auto hook = MakeCodeTestInstaller(directory.Child("sessions.sqlite3"), workspace, std::move(model), File(AGENTKIT_PREVIEW_CTEST),
      std::move(adapt_store),
      [&](auto started, auto, auto) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      });
  Application application{App, {.application_hooks = {hook}}};
  const UiTestOptions options{.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  const auto snapshot = [&](UiTest& preview) {
    Wait(preview, [&] { return tasks && runtime; }, "Code failure runtime did not start");
    std::shared_ptr<const kit::SessionSnapshot> result;
    tasks->Launch([&]() -> Task<void> {
      const auto list = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
      const auto found = std::ranges::find(list.sessions, title, &kit::SessionSummary::title);
      if (found == list.sessions.end()) co_return;
      auto chat = LiveTake(co_await runtime->Sessions().OpenAsync(found->id));
      result = chat->Snapshot();
    });
    Wait(preview, [&] { return bool(result); }, "Code failure snapshot was unavailable");
    return result;
  };
  kit::ToolCallId call;
  const auto check_partial = [&](UiTest& ui, const kit::SessionSnapshot& state) {
    TapControl(ui, RevealChatTool(ui, state, call), "The tool result could not be expanded", "agent-chat-history", -96.0F);
    Wait(ui, [&] {
      return ui.Find(UiSelector::Key(config.Path())).Find(UiSelector::Text("Applied")).Exists() &&
          ui.Find(UiSelector::Key(settings.Path())).Find(UiSelector::Text("Skipped")).Exists();
    }, "The patch did not show the applied and skipped files");
  };
  {
    UiTest preview(application, options);
    if (retry_before_patch) {
      ChooseDraftAssistant(preview, "Code");
      SendNewConversation(preview, title);
      ShareWorkspaceScope(preview);
      const auto retry = preview.Find(UiSelector::Key("agent-chat-retry"));
      Wait(preview, [&] { return retry.Exists() && retry.One().enabled &&
          ShowsText(preview, "Fixture model failed before applying the patch"); }, "The failed model run did not offer retry");
      const auto failed = snapshot(preview);
      if (failed->runs.size() != 1 || failed->runs.front().state != kit::RunState::Failed)
        throw std::runtime_error("The retry action did not start from a failed Run");
      auto draft = preview.Find(UiSelector::Key("composer"));
      draft.Tap();
      draft.ReplaceText("Keep the unsent draft");
      retry.Tap();
      SubmitWorkspaceScope(preview);
      const auto retried = snapshot(preview);
      if (retried->runs.size() != 2 || retried->runs.front().id != failed->runs.front().id ||
          retried->runs.back().trigger != kit::RunTrigger::Retry || retried->runs.back().retry_of != failed->runs.front().id ||
          retried->summary.active_run != retried->runs.back().id || draft.One().value != "Keep the unsent draft" || retry.Exists())
        throw std::runtime_error("Retry did not preserve the original Run and draft while starting one new Run");
    } else {
      PrepareCodeChange(preview, title);
    }
    const auto before = snapshot(preview);
    call = before->tools.back().id;
    if (before->tools.back().tool.id != agentkit_preview::ApplyCodePatch)
      throw std::runtime_error("The patch did not request approval");
    CheckText(config, "mode=disabled\n");
    CheckText(settings, SettingsPage(false));
    interruption->target = before->summary.id;
    interruption->call = call;
    if (partial) concurrent_code_edit.store(std::make_shared<const ConcurrentCodeEdit>(ConcurrentCodeEdit{call, settings, user_edit}));
    TapFormButton(preview, "Approve");
    if (interrupted) {
      Wait(preview, [&] { return interruption->happened; }, "The patch outcome commit was not interrupted after writing files");
      CheckText(config, "mode=enabled\n");
      CheckText(settings, partial ? user_edit : SettingsPage(true));
    } else if (partial) {
      Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "Partial patch did not settle");
      check_partial(preview, *snapshot(preview));
    } else {
      Wait(preview, [&] { return ShowsText(preview, "Run workspace tests"); }, "The test process did not request approval");
      if (marker.Exists()) throw std::runtime_error("The test process ran before approval");
      TapFormButton(preview, "Approve");
    }
    if (!interrupted)
      Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The unsuccessful code run did not settle");
  }
  tasks.reset();
  runtime.reset();
  UiTest reopened(application, options);
  auto entry = ConversationRow(reopened, title);
  Wait(reopened, [&] { return entry.Exists(); }, "The unsuccessful code conversation did not survive restart");
  entry.Tap();
  const auto saved = snapshot(reopened);
  const auto patch = std::ranges::find(saved->tools, call, &kit::ToolCallSnapshot::id);
  const auto retry = reopened.Find(UiSelector::Key("agent-chat-retry"));
  const auto expect_blocked_retry = [&](std::string message) {
    Wait(reopened, [&] { return ShowsText(reopened, message); }, "The conversation did not explain why retry was blocked");
    if (retry.Exists()) throw std::runtime_error("The conversation offered to retry a Run that could have written files");
  };
  constexpr auto applied_retry = "The original tool applied changes. Review them before starting a new request.";
  if (interrupted) {
    if (patch == saved->tools.end() || patch->state != kit::ToolCallState::ResultUnknown || !patch->issued_targets ||
        patch->issued_targets->size() != 2 || saved->summary.active_run) {
      throw std::runtime_error("The same issued patch did not reopen with its result unknown");
    }
    expect_blocked_retry("Check the original tool result before retrying.");
    const auto marker_file = restore.Child(call.value + ".patch-0.applied");
    const auto held = restore.Child(call.value + ".patch-0.held");
    if (!marker_file.MoveTo(held)) throw std::runtime_error("Could not simulate a missing patch receipt");
    const std::string later = "User edited the first file after the interrupted patch\n";
    if (!partial) WriteFixture(config, later);
    TapWorkspaceAction(reopened, "Check patch result");
    Wait(reopened, [&] { return ShowsText(reopened, "The original replacement could not be confirmed: config.txt"); },
        "Missing patch evidence did not leave the result unknown");
    expect_blocked_retry("Check the original tool result before retrying.");
    if (snapshot(reopened)->tools.back().reconciliation || reopened.Find(ButtonText("Review recovered patch")).Exists())
      throw std::runtime_error("Missing patch evidence settled the original call");
    if (!held.MoveTo(marker_file)) throw std::runtime_error("Could not restore the patch write receipt");
    TapWorkspaceAction(reopened, "Check patch result");
    expect_blocked_retry(applied_retry);
    TapWorkspaceAction(reopened, "Review recovered patch");
    const auto result = snapshot(reopened);
    const auto& confirmed = result->tools.back();
    if (confirmed.id != call || !confirmed.reconciliation || result->runs.back().id != saved->runs.back().id ||
        result->runs.back().state != saved->runs.back().state || result->summary.active_run || !confirmed.artifacts.empty() ||
        confirmed.state != (partial ? kit::ToolCallState::PartiallyApplied : kit::ToolCallState::Succeeded) ||
        confirmed.effects.size() != 2 || confirmed.effects[0].resource.value != config.Path() ||
        confirmed.effects[0].state != kit::ResourceEffectState::Applied || !confirmed.effects[0].undo ||
        confirmed.effects[1].resource.value != settings.Path() ||
        confirmed.effects[1].state != (partial ? kit::ResourceEffectState::Unchanged : kit::ResourceEffectState::Applied) ||
        marker.Exists() || std::ranges::any_of(result->tools, [](const auto& item) { return item.tool.id == agentkit_preview::RunCodeTests; })) {
      throw std::runtime_error("Patch recovery lost its original call or claimed unverified work");
    }
    Wait(reopened, [&] { return ShowsText(reopened, "Applied: config.txt") &&
                                ShowsText(reopened, partial ? "Skipped: settings.html" : "Applied: settings.html"); },
        "The recovered workspace change did not expose per-file results");
    CheckText(config, partial ? "mode=enabled\n" : later);
    CheckText(settings, partial ? user_edit : SettingsPage(true));
    if (partial) {
      if (reopened.Find(UiSelector::Type<Checkbox>()).Count() != 1)
        throw std::runtime_error("The recovered patch offered to revert a skipped file");
      auto prepare = reopened.FindSemantics(UiSemanticSelector::AllOf(
          UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Prepare revert")));
      Wait(reopened, [&] { return prepare.Count() == 1 && prepare.One().enabled && !prepare.One().offscreen; },
          "The recovered patch did not offer an enabled reverse change");
      prepare.PerformSemanticAction({SemanticActionKind::Activate, {}});
      try {
        Wait(reopened, [&] { return ShowsText(reopened, "Return to the conversation to review the reverse patch."); },
            "The recovered patch could not prepare a reverse change");
      } catch (...) {
        static_cast<void>(directory.Child("revert.snapshot").WriteString(reopened.CaptureSnapshot().ToString()));
        throw;
      }
      TapFormButton(reopened, "Back to conversation");
      Wait(reopened, [&] { return ShowsText(reopened, "Review reverse patch"); }, "The recovered change did not request approval");
      CheckText(config, "mode=enabled\n");
      TapFormButton(reopened, "Approve");
      Wait(reopened, [&] { return !reopened.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The approved reverse change did not finish");
      CheckText(config, "mode=disabled\n");
      CheckText(settings, user_edit);
    }
    return;
  }
  if (saved->runs.back().state != kit::RunState::Failed || patch == saved->tools.end() || patch->effects.size() != 2 ||
      patch->effects[0].state != kit::ResourceEffectState::Applied || !patch->effects[0].after || !patch->effects[0].undo ||
      ShowsText(reopened, "Workspace changes applied and tested"))
    throw std::runtime_error("The failed run lost the earlier file effect or claimed success");
  expect_blocked_retry(applied_retry);
  CheckText(config, "mode=enabled\n");
  const auto test = std::ranges::find_if(saved->tools, [](const auto& item) { return item.tool.id == agentkit_preview::RunCodeTests; });
  if (partial) {
    check_partial(reopened, *saved);
    if (patch->state != kit::ToolCallState::PartiallyApplied || !patch->reason || patch->reason->code != kit::ErrorCode::Conflict ||
        !patch->artifacts.empty() || patch->effects[1].state != kit::ResourceEffectState::Unchanged ||
        patch->effects[1].after || patch->effects[1].undo || test != saved->tools.end() || marker.Exists())
      throw std::runtime_error("A partial write lost its conflict, or published a complete patch or verification");
    CheckText(settings, user_edit);
  } else {
    if (patch->state != kit::ToolCallState::Succeeded || patch->effects[1].state != kit::ResourceEffectState::Applied ||
        test == saved->tools.end() || test->state != kit::ToolCallState::Failed || !test->reason ||
        !test->reason->message.starts_with("Tests failed (exit ") || !test->artifacts.empty())
      throw std::runtime_error("A nonzero CTest exit did not preserve the completed patch and failed verification");
    CheckText(settings, SettingsPage(true));
    CheckText(marker, "executed");
    static_cast<void>(RevealChatTool(reopened, *saved, test->id));
    const bool has_diagnostics = std::ranges::any_of(saved->messages, [&](const auto& message) {
      return message.run == test->run && message.author == kit::MessageAuthor::Tool &&
          std::ranges::any_of(message.blocks, [](const auto& block) {
            const auto* content = std::get_if<kit::TextBlock>(&block.body);
            return content && content->text.find("Fixture verification failed") != std::string::npos &&
                content->text.find('\x1b') == std::string::npos && content->text.find("[HANDLER_OUTPUT]") == std::string::npos &&
                content->text.find("[ERROR_MESSAGE]") == std::string::npos;
          });
    });
    if (!has_diagnostics) throw std::runtime_error("CTest diagnostics were unavailable after restart");
    const auto raw = directory.Child("test-logs").Child(test->id.value + ".log").ReadString();
    if (!raw.Succeeded() || raw->find("\x1b[31mFixture verification failed\x1b[0m") == std::string::npos)
      throw std::runtime_error("The original CTest log did not preserve the process diagnostic");
    CheckCTestDisclosure(reopened, "Fixture verification failed", test->reason->message);
  }
}

void SeedReleaseTestWorkspace(const File& files, std::string_view test_script) {
  if (!files.CreateDirectories()) throw std::runtime_error("Could not create the release workspace");
  WriteFixture(files.Child("config.txt"), "mode=disabled\n");
  WriteFixture(files.Child("settings.html"), SettingsPage(false));
  WriteFixture(files.Child("verify.cmake"), test_script);
  WriteFixture(files.Child("CTestTestfile.cmake"),
      "add_test(verify \"" AGENTKIT_PREVIEW_CMAKE "\" \"-P\" \"verify.cmake\")\n");
}

void VerifyReleaseFailure(const File& root, bool tests_pass) {
  const auto workspace = root.Child("code");
  SeedReleaseTestWorkspace(workspace, tests_pass ? WorkspaceTestScript("checked> Enabled", false) :
      "message(FATAL_ERROR \"Intentional workspace verification failure\")\n");
  kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}},
                               std::make_shared<PatchModel>()};
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  Application application{App, {.application_hooks = {MakeCodeTestInstaller(root.Child("sessions.sqlite3"), workspace,
      std::move(model), File(AGENTKIT_PREVIEW_CTEST), {}, [&](auto started, auto, auto) -> Task<void> {
        runtime = LiveTake(std::move(started));
        tasks = UseApplicationTaskScope();
        co_return;
      })}}};
  const auto* title = tests_pass ? "Workspace release: Require screenshot" : "Workspace release: Reject failed tests";
  StartWorkspaceRelease(application, workspace.Child("config.txt"), workspace.Child("settings.html"), title);
  RejectIncompleteVerification(application, workspace.Child("tested.txt"), title, tests_pass, runtime, tasks);
}

void VerifyReleaseCompletionRevision(const File& root, bool complete_automatically) {
  using namespace agentkit_preview;
  const auto files = root.Child("code");
  SeedReleaseTestWorkspace(files, WorkspaceTestScript("checked> Enabled", true));
  const auto tested = std::filesystem::u8path(files.Child("tested.txt").Path());
  const auto old_deck = root.Child("exports").Child("BeforeRevision.pptx");
  const auto new_deck = root.Child("exports").Child("AfterRevision.pptx");
  constexpr auto general_title = "Workspace release: Ship settings";
  constexpr auto ppt_title = "Release slides";
  const kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}},
                                    std::make_shared<PatchModel>()};
  kit::InteractionSnapshot old_approval;
  kit::InteractionId revised_brief;
  kit::GoalRef revised_goal;
  std::vector<kit::SourceSlice> prior_evidence;
  std::vector<std::byte> prior_deck_bytes;
  std::filesystem::file_time_type verified_at;
  constexpr auto screenshot_follow_up = "Use the screenshot conclusion";
  std::string screenshot_review_key;
  const auto expected_completion = complete_automatically ? kit::GoalCompletionPolicy::Verified :
      kit::GoalCompletionPolicy::RequireConfirmation;

  const auto require_invalidated = [&](const std::shared_ptr<kit::AgentRuntime>& runtime,
      const std::shared_ptr<kit::Conversation>& general) -> Task<void> {
    const auto rejected = co_await general->SubmitAsync(kit::NewCommandId(),
        {old_approval.id, old_approval.version, kit::ApprovalDecision::Approve});
    const auto snapshot = general->Snapshot();
    const auto prior = std::ranges::find(snapshot->interactions, old_approval.id, &kit::InteractionSnapshot::id);
    if (rejected.Succeeded() || rejected.Error().code != kit::ErrorCode::AlreadyClosed ||
        prior == snapshot->interactions.end() || prior->state != kit::InteractionState::Invalidated) {
      throw std::runtime_error("The old completion approval remained usable after the goal changed");
    }
    const auto command = std::get<kit::OperationApproval>(old_approval.body).pending_command;
    if (LiveTake(co_await runtime->Commands().ReadAsync(command)).state != kit::CommandState::Withdrawn) {
      throw std::runtime_error("The old evidence submission did not resolve as withdrawn");
    }
  };

  for (bool reopen : {false, true}) {
    bool awaiting_user = false;
    bool ui_finished = false;
    bool done = false;
    kit::InteractionId new_approval;
    std::exception_ptr failure;
    auto hook = MakeCodeTestInstaller(root.Child("sessions.sqlite3"), files, model, File(AGENTKIT_PREVIEW_CTEST), {},
        [&](auto started, auto workspace, auto project) -> Task<void> {
      try {
        const auto runtime = LiveTake(std::move(started));
        std::optional<kit::SourceSlice> screenshot_source;
        if (!workspace) throw std::runtime_error("The release workspace did not open");
        if (!reopen) {
          kit::CreateSessionRequest target{.options = {
              .agent = PptAgent, .project = project, .workspace = *workspace, .title = ppt_title}};
          LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(target)));
        }
        const auto ppt = co_await LiveConversation(runtime, project, *workspace, PptAgent, ppt_title);
        std::optional<std::string> initial;
        if (!reopen) initial.emplace(general_title);
        const auto general = co_await LiveConversation(runtime, project, *workspace, GeneralAgent, general_title, initial);
        auto general_watch = co_await LiveObserve(general);
        auto ppt_watch = co_await LiveObserve(ppt);
        if (!reopen) {
          co_await LiveRunCompleted(general);
          auto goal = co_await SetLiveReleaseCount(general, co_await LiveReleaseGoal(general), 10, 0);
          LiveTake(co_await general->Goals().UpdateAsync(kit::NewCommandId(),
              kit::ChangeGoal{goal.ref.id, goal.revision, kit::EnableGoal{}}));
          const auto design = co_await LiveConversation(runtime, project, *workspace, DesignAgent, "Release design", {}, true);
          auto design_watch = co_await LiveObserve(design);
          const auto review = co_await LiveInteraction(design, "Review design");
          LiveTake(co_await design->SubmitAsync(kit::NewCommandId(), {review.id, review.version, kit::JsonValue{true}}));
          const auto code = co_await LiveConversation(runtime, project, *workspace, CodeAgent, "Release implementation", {}, true);
          auto code_watch = co_await LiveObserve(code);
          const auto scope = co_await LiveInteraction(code, "Choose files to share and edit");
          kit::JsonValue selection{kit::JsonValue::Array{kit::JsonValue{std::string("config.txt")}, kit::JsonValue{std::string("settings.html")}}};
          LiveTake(co_await code->SubmitAsync(kit::NewCommandId(), {scope.id, scope.version, std::move(selection)}));
          co_await LiveApprove(code, co_await LiveInteraction(code, "Review workspace changes"));
          const auto verification = co_await LiveConversation(runtime, project, *workspace, VerificationAgent, "Verify Release implementation", {}, true);
          auto verification_watch = co_await LiveObserve(verification);
          co_await LiveApprove(verification, co_await LiveInteraction(verification, "Run workspace tests"));
          co_await LiveApprove(ppt, co_await StageLiveReleaseDeck(ppt, goal.ref, 10, "BeforeRevision.pptx"));
          old_approval = co_await LiveInteraction(general, "Complete goal", {}, 15s);
          co_await LiveRunCompleted(general);
          goal = co_await LiveReleaseGoal(general);
          if (goal.state != kit::GoalState::AwaitingCompletionApproval || !goal.evidence ||
              goal.evidence->sources.size() != 5 || !goal.completion_review || goal.completion_review->definition != goal.ref) {
            throw std::runtime_error("The original release did not reach completion approval with verified evidence");
          }
          auto old_bytes = old_deck.ReadBytes();
          if (!old_bytes.Succeeded()) throw std::runtime_error(old_bytes.Error().message);
          prior_deck_bytes = std::move(old_bytes).Value();
          prior_evidence = goal.evidence->sources;
          verified_at = std::filesystem::last_write_time(tested);
          auto definition = goal.spec.definition;
          std::get<kit::JsonValue::Object>(definition.completion_conditions.value).at("slide_count") = kit::JsonValue{std::int64_t{5}};
          const auto edit = LiveTake(co_await general->Goals().PreviewEditAsync(goal.ref.id, goal.revision, definition));
          if (!edit.impact.resets_completion_review || !edit.impact.retiring_linked_runs.empty() ||
              edit.impact.invalidated_interactions != std::vector{old_approval.id}) {
            throw std::runtime_error("The edit preview did not identify the obsolete completion approval");
          }
          awaiting_user = true;
          auto revised = goal;
          const auto deadline = std::chrono::steady_clock::now() + 25s;
          while (revised.ref == goal.ref && std::chrono::steady_clock::now() < deadline) {
            co_await Delay(25ms);
            revised = co_await LiveReleaseGoal(general);
          }
          revised_goal = revised.ref;
          if (revised_goal.id != goal.ref.id || revised_goal.version != goal.ref.version + 1 || revised.completion_review ||
              revised.spec.definition.completion != expected_completion) {
            throw std::runtime_error("The edit did not publish a new definition with a fresh review state");
          }
          co_await require_invalidated(runtime, general);
          revised_brief = (co_await LiveInteraction(ppt, "Presentation brief", revised_goal, 15s)).id;
        } else {
          co_await require_invalidated(runtime, general);
          if ((co_await LiveInteraction(ppt, "Presentation brief", revised_goal, 15s)).id != revised_brief || new_deck.Exists()) {
            throw std::runtime_error("The revised presentation did not resume its original request after reopening");
          }
          co_await LiveApprove(ppt, co_await StageLiveReleaseDeck(ppt, revised_goal, 5, "AfterRevision.pptx"));
          auto finished = co_await LiveReleaseGoal(general);
          if (!complete_automatically) {
            const auto approval = co_await LiveInteraction(general, "Complete goal", {}, 15s);
            finished = co_await LiveReleaseGoal(general);
            if (approval.id == old_approval.id || !finished.completion_review ||
                finished.completion_review->definition != revised_goal) {
              throw std::runtime_error("The revised approval did not bind the new goal definition");
            }
            new_approval = approval.id;
            awaiting_user = true;
          }
          const auto deadline = std::chrono::steady_clock::now() + 25s;
          while (finished.state != kit::GoalState::Completed && std::chrono::steady_clock::now() < deadline) {
            if (complete_automatically && finished.state == kit::GoalState::AwaitingCompletionApproval)
              throw std::runtime_error("Automatic completion still requested completion approval");
            co_await Delay(25ms);
            finished = co_await LiveReleaseGoal(general);
          }
          const auto old_bytes = old_deck.ReadBytes();
          if (finished.state != kit::GoalState::Completed || finished.ref != revised_goal ||
              std::filesystem::last_write_time(tested) != verified_at ||
              !old_bytes.Succeeded() || old_bytes.Value() != prior_deck_bytes) {
            throw std::runtime_error("The revised goal repeated verification or changed the previously exported deck");
          }
          auto before = archive::ArchiveReader::Open(old_deck);
          auto after = archive::ArchiveReader::Open(new_deck);
          if (!before.Succeeded() || !after.Succeeded() ||
              before->ReadEntry("ppt/slides/slide11.xml").Succeeded() ||
              after->ReadEntry("ppt/slides/slide6.xml").Succeeded()) {
            throw std::runtime_error("The two exports did not match their approved slide counts");
          }
          CheckReleaseScreenshot(before.Value(), root, "slide10");
          CheckReleaseScreenshot(after.Value(), root, "slide5");
          if (!finished.evidence || finished.evidence->sources.size() != prior_evidence.size() ||
              !std::equal(prior_evidence.begin(), prior_evidence.end() - 1, finished.evidence->sources.begin()) ||
              prior_evidence.back() == finished.evidence->sources.back())
            throw std::runtime_error("The completed goal did not preserve its verified inputs and newly exported deck");
          const auto* deck = std::get_if<kit::ArtifactRef>(&finished.evidence->sources.back().source);
          if (!deck) throw std::runtime_error("The final release evidence did not identify a presentation");
          screenshot_source = kit::SourceSlice{*deck, {PresentationScreenshotPart(5)}};
          if (LiveTake(co_await ppt->ReadSelectionAsync(*screenshot_source)) != PresentationScreenshotSelection)
            throw std::runtime_error("The screenshot selection exposed content outside the picture");
          const auto visible = ppt->Snapshot();
          for (const auto& message : visible->messages) {
            for (const auto& block : message.blocks) {
              const auto* reference = std::get_if<kit::ArtifactBlock>(&block.body);
              if (reference && reference->artifact == *deck) screenshot_review_key = "artifact-review/" + block.id.value;
            }
          }
          if (screenshot_review_key.empty()) throw std::runtime_error("The released deck had no artifact review entry");
          if (complete_automatically) awaiting_user = true;
        }
        while (!ui_finished) co_await Delay(25ms);
        if (screenshot_source && !complete_automatically) {
          const auto visible = ppt->Snapshot();
          const auto message = std::ranges::find_if(visible->messages, [](const auto& message) {
            return std::ranges::any_of(message.blocks, [](const auto& block) {
              const auto* text = std::get_if<kit::TextBlock>(&block.body);
              return text && text->text == std::string(screenshot_follow_up) + "\nReview the outline first";
            });
          });
          if (message == visible->messages.end() || !message->run || message->run != visible->summary.active_run ||
              std::ranges::any_of(visible->queue, [&](const auto& item) { return item.run == message->run; }) ||
              std::ranges::count_if(message->blocks, [&](const auto& block) {
                const auto* conclusion = std::get_if<kit::SideChatConclusion>(&block.body);
                return conclusion && conclusion->text == PresentationScreenshotSelection &&
                    conclusion->sources == std::vector{*screenshot_source};
              }) != 1) throw std::runtime_error("Direct sending did not deliver the original versioned picture conclusion");
        }
        LiveTake(co_await runtime->CloseAsync());
      } catch (...) {
        failure = std::current_exception();
      }
      done = true;
    });
    const Application application{App, {.application_hooks = {std::move(hook)}}};
    UiTest preview(application, {.viewport = {1080.0F, 920.0F},
        .resource_provider = std::make_shared<PreviewTestResources>()});
    Wait(preview, [&] { return awaiting_user || done; }, "The completion approval did not become available", 80s);
    if (failure) std::rethrow_exception(failure);
    if (!reopen) {
      auto general = PendingConversation(preview, general_title);
      Wait(preview, [&] { return general.Exists() && general.One().in_viewport; }, "The original completion request was missing from the conversation list");
      general.Tap();
      TapFormButton(preview, "Goal");
      const auto evidence = preview.Find(UiSelector::Key("goal-evidence"));
      Wait(preview, [&] { return preview.Find(UiSelector::Text("10 slides")).Exists() &&
          preview.Find(UiSelector::Key("goal-run-status")).Exists() && evidence.Exists() &&
          evidence.Find(UiSelector::Text("Workspace verification v1")).Exists() &&
          preview.Find(ButtonText("Open completion approval")).Exists(); },
          "Goal did not show the completion review, run status and evidence version");
      TapFormButton(preview, "Open completion approval");
      try {
        Wait(preview, [&] {
          return std::ranges::any_of(preview.Find(UiSelector::Key(old_approval.id.value)).All(),
              [](const auto& item) { return item.in_viewport; }) &&
              preview.Find(ButtonText("Back to conversation")).Exists() && preview.Find(ButtonText("Approve")).Exists();
        }, "Goal did not open the exact completion request");
      } catch (...) {
        static_cast<void>(root.Child("goal-completion-entry.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
        throw;
      }
      TapFormButton(preview, "Back to conversation");
      TapFormButton(preview, "Goal");
      SetReleaseSlideCount(preview, "5", {"1 pending interactions will close.", "Evidence must be verified against the new version."},
          complete_automatically);
      if (preview.Find(ButtonText("Open completion approval")).Exists())
        throw std::runtime_error("The Goal panel still offered the retired approval");
      TapFormButton(preview, "Close goal");
      Wait(preview, [&] { return !preview.Find(ButtonText("Approve")).Exists(); }, "The old completion approval remained actionable");
    } else if (complete_automatically) {
      TapControl(preview, UiSelector::Text(general_title), "Open the automatically completed goal's conversation");
      TapFormButton(preview, "Goal");
      Wait(preview, [&] { return ShowsText(preview, "Completed") && ShowsText(preview, "Complete the goal as soon as its result passes verification."); },
          "The goal did not display automatic completion after restart");
      if (preview.Find(ButtonText("Open completion approval")).Exists())
        throw std::runtime_error("The completed goal exposed a confirmation action");
      ui_finished = true;
    } else {
      TapControl(preview, UiSelector::Key("pending-navigation"), "Open the pending requests");
      auto current = preview.Find(UiSelector::Key("pending/" + new_approval.value));
      Wait(preview, [&] { return current.Exists() && current.One().in_viewport; }, "The new completion review was missing from the pending list");
      if (preview.Find(UiSelector::Key("pending/" + old_approval.id.value)).Exists())
        throw std::runtime_error("The retired completion review returned in the pending list after restart");
      current.Tap();
      try {
        auto request = preview.Find(UiSelector::Key(new_approval.value));
        auto back = preview.Find(ButtonText("Back to conversation"));
        Wait(preview, [&] { return request.Exists() && back.Exists() && back.One().in_viewport; },
            "The new completion request did not open from the pending list");
        auto approve = request.Find(ButtonText("Approve"));
        Wait(preview, [&] { return request.Exists() && approve.Exists() && approve.One().enabled && approve.One().in_viewport; },
            "The new completion request had no actionable approval");
        approve.Tap();
        Wait(preview, [&] { return ShowsText(preview, "This request is no longer pending."); }, "The new completion review was not approved");
      } catch (...) {
        static_cast<void>(root.Child("completion-approval.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
        throw;
      }
      TapFormButton(preview, "Back to conversation");
      TapFormButton(preview, "Goal");
      Wait(preview, [&] { return preview.Find(UiSelector::Text("Completed")).Exists(); }, "Goal did not show the approved revision as completed");
      Wait(preview, [&] { return done || !screenshot_review_key.empty(); }, "The released picture did not become selectable");
      if (failure) std::rethrow_exception(failure);
      TapFormButton(preview, "Close goal");
      preview.Find(UiSelector::Text(ppt_title)).Tap();
      const auto review = UiSelector::Key(screenshot_review_key);
      auto card = preview.Find(review);
      Wait(preview, [&] { return card.Exists(); }, "The completed presentation did not reopen for review");
      if (!card.One().in_viewport)
        card = preview.Find(UiSelector::Key("agent-chat-history")).ScrollUntil(review, {.step = {0.0F, -95.0F}});
      auto review_button = preview.FindSemantics(UiSemanticSelector::Identifier(screenshot_review_key));
      Wait(preview, [&] { return review_button.Count() == 1 && !review_button.One().offscreen; },
          "The completed presentation review was not actionable");
      review_button.PerformSemanticAction({SemanticActionKind::Activate, {}});
      auto picture = preview.Find(ButtonText("Select implementation screenshot"));
      Wait(preview, [&] { return ShowsText(preview, "1 / 5"); }, "The selected review did not open the approved five-slide deck");
      if (picture.Exists()) throw std::runtime_error("The screenshot appeared on the wrong page");
      for (int page = 1; page < 5; ++page) TapFormButton(preview, "Next slide");
      Wait(preview, [&] { return picture.Exists() && picture.One().in_viewport && preview.Find(UiSelector::Type<Image>()).Exists(); },
          "The fifth slide did not display its selectable embedded screenshot");
      picture.Tap();
      AskAboutSelection(preview, std::string(PresentationScreenshotSelection));
      auto attachment = preview.Find(ButtonText("Remove conclusion"));
      Wait(preview, [&] { return attachment.Exists() && !preview.Find(UiSelector::Key("send-mode")).Exists(); },
          "The screenshot conclusion did not reach the idle conversation draft");
      auto composer = preview.Find(UiSelector::Key("composer"));
      composer.Tap();
      if (preview.Find(UiSelector::Key("ppt-outline-choice")).Exists())
        throw std::runtime_error("PPT follow-ups still show an outline toggle");
      composer.ReplaceText(std::string(screenshot_follow_up) + "\nReview the outline first");
      TapFormButton(preview, "Send");
      Wait(preview, [&] { return !attachment.Exists() && preview.Find(UiSelector::Key("open-ppt-form")).Exists(); },
          "Sending the conclusion did not start the next presentation task");
    }
    ui_finished = true;
    Wait(preview, [&] { return done; }, "The release completion revision did not finish", 80s);
    if (failure) std::rethrow_exception(failure);
  }
}

constexpr auto code_activity_prompt =
    "Set mode=enabled in config.txt and replace Disabled with Enabled in settings.html only.";
constexpr auto code_activity_conclusion = "Workspace changes applied and tested";
constexpr auto timeline_layout_prompt = "Inspect the workspace for the transcript layout check.";

class WorkspaceToolStream final : public kit::ModelTurnStream {
public:
  explicit WorkspaceToolStream(std::vector<kit::ModelEvent> events, std::shared_ptr<std::atomic<int>> released = {})
      : events_(std::move(events)), released_(std::move(released)) {}

  kit::Async<std::optional<kit::ModelEvent>> ReadAsync() override {
    using Result = kit::AgentResult<std::optional<kit::ModelEvent>>;
    if (index_ == events_.size()) co_return Result::Success(std::nullopt);
    while (released_ && static_cast<std::size_t>(released_->load()) < index_) co_await Delay(2ms);
    co_return Result::Success(std::move(events_[index_++]));
  }

  kit::Async<kit::ModelStopOutcome> StopAsync() override {
    co_return kit::AgentResult<kit::ModelStopOutcome>::Success(kit::ModelStopOutcome::LocalStopped);
  }

private:
  std::vector<kit::ModelEvent> events_;
  std::shared_ptr<std::atomic<int>> released_;
  std::size_t index_ = 0;
};

class WithdrawalModel final : public kit::ModelProvider {
public:
  explicit WithdrawalModel(std::shared_ptr<kit::SessionId> target) : target_(std::move(target)) {}

  kit::ModelCapabilities Capabilities() const override { return {.text_stream = true, .structured_output = true}; }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    std::vector<kit::ModelEvent> events;
    if (request.output_schema) {
      const bool planning = std::ranges::any_of(request.items, [](const auto& item) {
        const auto* content = std::get_if<kit::ModelContent>(&item);
        const auto* text = content ? std::get_if<std::string>(&content->body) : nullptr;
        return text && text->starts_with("Decide whether to delegate part of the latest user request");
      });
      const auto result = planning
          ? nlohmann::json{{"dispatches", {{{"session", target_->value}, {"task", "Check the pending fixture"}, {"named_by_user", false}}}}}
          : nlohmann::json{{"route", "answer"}};
      events.emplace_back(kit::ModelStructuredOutput{agentkit_preview::DecodeJson(result)});
    } else {
      events.emplace_back(kit::ModelTextDelta{"Finished the coordination fixture"});
    }
    events.emplace_back(kit::ModelFinished{kit::ModelFinishReason::Completed, {}});
    co_return kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>::Success(std::make_unique<WorkspaceToolStream>(std::move(events)));
  }

private:
  std::shared_ptr<kit::SessionId> target_;
};

void VerifyCollaborationWithdrawal(const File& root) {
  auto workspace = root.Child("workspace");
  const auto remote = root.Child("related-sdk");
  const kit::WorkspaceId remote_id{kit::NewCommandId().value};
  if (!workspace.CreateDirectories() || !remote.CreateDirectories() || !root.Child("workspaces").CreateDirectories())
    throw std::runtime_error("Could not create the collaboration withdrawal workspaces");
  WriteFixture(root.Child("workspaces").Child(remote_id.value + ".workspace"), remote.Path());
  auto target_id = std::make_shared<kit::SessionId>();
  kit::ModelRegistration model{{{"preview.withdraw-fixture"}, 1}, {"fixture", "withdraw-fixture", "script", {}},
      std::make_shared<WithdrawalModel>(target_id)};
  std::exception_ptr failure;
  bool queued = false;
  bool verified = false;
  const Application app{App, {.application_hooks = {MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), workspace, {model},
      [&](auto started, std::optional<kit::WorkspaceId> folder, kit::ProjectId project) -> Task<void> {
        try {
          auto runtime = LiveTake(std::move(started));
          auto target = co_await LiveConversation(runtime, {"preview.workspace/" + remote_id.value}, remote_id, agentkit_preview::GeneralAgent,
              "Busy fixture recipient", "approval");
          auto watching = co_await LiveObserve(target);
          const auto approval = co_await LiveInteraction(target, "Confirm preview action");
          *target_id = target->Snapshot()->summary.id;
          auto sender = co_await LiveConversation(runtime, project, folder.value(), agentkit_preview::GeneralAgent,
              "Fixture sender", "Find the SDK conversation that can check the pending fixture and send it a task.");
          auto watch_sender = co_await LiveObserve(sender);
          const auto deadline = std::chrono::steady_clock::now() + 20s;
          std::optional<kit::CollaborationMessageId> request;
          while (std::chrono::steady_clock::now() < deadline) {
            const auto receiver = target->Snapshot();
            const auto found = std::ranges::find(receiver->inbox, kit::DeliveryState::Queued, &kit::CollaborationSummary::delivery);
            if (found != receiver->inbox.end()) { request = found->id; break; }
            co_await Delay(25ms);
          }
          if (!request) throw std::runtime_error("The busy fixture did not queue the request");
          queued = true;
          co_await LiveRunCompleted(sender, 20s);
          auto record = LiveTake(co_await runtime->Collaboration().ReadMessageAsync(*request));
          if (record.summary.delivery != kit::DeliveryState::Withdrawn || record.summary.target_run ||
              !record.outcome || record.outcome->end != kit::ReplyEnd::Withdrawn)
            throw std::runtime_error("The original request did not settle as withdrawn");
          co_await LiveApprove(target, approval);
          co_await LiveRunCompleted(target);
          if (target->Snapshot()->runs.size() != 1) throw std::runtime_error("The withdrawn request started on the receiver");
          verified = true;
        } catch (...) { failure = std::current_exception(); }
      })}}};
  UiTest ui(app, {.viewport = {1120.0F, 940.0F}});
  Wait(ui, [&] { return queued || failure; }, "The collaboration request did not queue", 25s);
  if (failure) std::rethrow_exception(failure);
  ConversationRow(ui, "Fixture sender").Tap();
  TapControl(ui, UiSelector::Key("withdraw-collaboration"), "Withdraw the queued collaboration", "agent-chat-history");
  Wait(ui, [&] { return verified || failure; }, "The withdrawal did not settle on both sides", 25s);
  if (failure) std::rethrow_exception(failure);
}

class WorkspaceToolModel final : public kit::ModelProvider {
public:
  explicit WorkspaceToolModel(std::shared_ptr<std::atomic<int>> released = {}) : released_(std::move(released)) {}

  kit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true, .multi_tool_calls = true};
  }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    using nlohmann::json;
    using agentkit_preview::DecodeJson;
    using agentkit_preview::EncodeJson;
    std::vector<kit::ModelEvent> events;
    std::shared_ptr<std::atomic<int>> gate;
    auto finish = kit::ModelFinishReason::Completed;
    if (request.output_schema) {
      events.emplace_back(kit::ModelStructuredOutput{DecodeJson({{"route", "answer"}})});
    } else if (request.tools.empty()) {
      events.emplace_back(kit::ModelTextDelta{"Workspace tools unavailable."});
    } else {
      const std::array names{"list_files", "search_files", "read_files", "apply_patch"};
      if (std::ranges::any_of(names, [&](const auto* name) {
            return std::ranges::find(request.tools, name, &kit::ModelToolSpec::name) == request.tools.end();
          })) co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Unexpected workspace tool offer"});
      const std::array arguments{
          json{{"directory", ""}},
          json{{"directory", "src"}, {"query", "mode=disabled"}},
          json{{"paths", {"src/config.txt"}}},
          json{{"changes", json::array({{{"path", "src/config.txt"}, {"before", "mode=disabled\n"}, {"after", "mode=enabled\n"}}})}},
      };
      const std::array expected{
          json{{"entries", json::array({{{"directory", true}, {"path", "src"}}})}, {"truncated", false}},
          json{{"entries", json::array({{{"line", 1}, {"path", "src/config.txt"}}})}, {"truncated", false}},
          json{{"files", json::array({{{"content", "mode=disabled\n"}, {"path", "src/config.txt"}}})}},
      };
      std::size_t index = 0;
      for (const auto& item : request.items) {
        const auto* result = std::get_if<kit::ModelToolResult>(&item);
        if (!result) continue;
        if (result->error) co_return Result::Failure(*result->error);
        if (index < expected.size() && (result->provider_call_id != "workspace-" + std::to_string(index) ||
            !result->value || EncodeJson(*result->value) != expected[index]))
          co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Unexpected workspace tool result"});
        ++index;
      }
      const bool layout = released_ && std::ranges::any_of(request.items, [](const auto& item) {
        const auto* message = std::get_if<kit::ModelContent>(&item);
        const auto* text = message ? std::get_if<std::string>(&message->body) : nullptr;
        return text && *text == timeline_layout_prompt;
      });
      if (index < (layout ? 3 : names.size())) {
        if (layout && index == 2) events.emplace_back(kit::ModelTextDelta{"I found the configuration file."});
        const auto end = index == 0 ? (layout ? 2 : 3) : index + 1;
        for (auto i = index; i < end; ++i) {
          const auto call = "workspace-" + std::to_string(i);
          events.emplace_back(kit::ModelToolStarted{call, names[i]});
          events.emplace_back(kit::ModelToolArguments{call, arguments[i].dump()});
          events.emplace_back(kit::ModelToolFinished{call});
        }
        finish = kit::ModelFinishReason::ToolCalls;
      } else if (layout) {
        events.emplace_back(kit::ModelTextDelta{"## Workspace overview\n\nThe workspace contains a mode setting."});
        for (int chunk = 1; chunk <= 2; ++chunk) {
          std::string body;
          for (int paragraph = 0; paragraph < 20; ++paragraph)
            body += "\n\nThe workspace setting is checked before entering the application.";
          body += "\n\nStream checkpoint " + std::to_string(chunk) + ".";
          events.emplace_back(kit::ModelTextDelta{std::move(body)});
        }
        gate = released_;
      } else {
        events.emplace_back(kit::ModelTextDelta{"Workspace changes verified."});
      }
    }
    events.emplace_back(kit::ModelFinished{finish, {}});
    co_return Result::Success(std::make_unique<WorkspaceToolStream>(std::move(events), std::move(gate)));
  }

private:
  std::shared_ptr<std::atomic<int>> released_;
};

constexpr auto plan_before = "function(normalize output value)\n  string(STRIP \"${value}\" result)\n  set(${output} \"${result}\" PARENT_SCOPE)\nendfunction()\n";
constexpr auto plan_after = "function(normalize output value)\n  string(STRIP \"${value}\" result)\n  string(TOLOWER \"${result}\" result)\n  set(${output} \"${result}\" PARENT_SCOPE)\nendfunction()\n";

class RunPlanModel final : public kit::ModelProvider {
public:
  kit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true};
  }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    using nlohmann::json;
    std::vector<kit::ModelEvent> events;
    auto finish = kit::ModelFinishReason::Completed;
    if (request.output_schema) {
      events.emplace_back(kit::ModelStructuredOutput{agentkit_preview::DecodeJson({{"route", "answer"}})});
    } else {
      const auto plan = [](const char* read, const char* edit, const char* verify) {
        return json{{"steps", json::array({
            {{"title", "Inspect normalizer"}, {"status", read}},
            {{"title", "Implement lowercase normalization"}, {"status", edit}},
            {{"title", "Run verification"}, {"status", verify}},
        })}};
      };
      const std::array names{"update_plan", "read_files", "update_plan", "apply_patch", "update_plan", "run_tests", "update_plan"};
      const std::array arguments{
          plan("in_progress", "pending", "pending"),
          json{{"paths", {"normalize.cmake", "verify.cmake"}}},
          plan("completed", "in_progress", "pending"),
          json{{"changes", json::array({{{"path", "normalize.cmake"}, {"before", plan_before}, {"after", plan_after},
              {"design_nodes", json::array()}, {"editor_version", ""}}})}},
          plan("completed", "completed", "in_progress"),
          json::object(),
          plan("completed", "completed", "completed"),
      };
      std::size_t index = 0;
      for (const auto& item : request.items) {
        const auto* result = std::get_if<kit::ModelToolResult>(&item);
        if (!result) continue;
        if (result->error) co_return Result::Failure(*result->error);
        ++index;
      }
      if (index < names.size()) {
        const auto call = "plan-fixture-" + std::to_string(index);
        events.emplace_back(kit::ModelToolStarted{call, names[index]});
        events.emplace_back(kit::ModelToolArguments{call, arguments[index].dump()});
        events.emplace_back(kit::ModelToolFinished{call});
        finish = kit::ModelFinishReason::ToolCalls;
      } else {
        events.emplace_back(kit::ModelTextDelta{"The normalizer was updated and the test passed."});
      }
    }
    events.emplace_back(kit::ModelFinished{finish, {}});
    co_return Result::Success(std::make_unique<WorkspaceToolStream>(std::move(events)));
  }
};

void VerifyTaskPlan(const File& root, const kit::AgentId& agent, bool live) {
  using namespace agentkit_preview;
  const auto workspace = root.Child("workspace");
  const auto source = workspace.Child("normalize.cmake");
  if (workspace.Exists() || !workspace.CreateDirectories()) throw std::runtime_error("Use a fresh task plan fixture");
  WriteFixture(source, plan_before);
  WriteFixture(workspace.Child("verify.cmake"), "include(\"${CMAKE_CURRENT_LIST_DIR}/normalize.cmake\")\n"
      "normalize(actual \"  MiXeD Label  \")\n"
      "if(NOT actual STREQUAL \"mixed label\")\n  message(FATAL_ERROR \"Wrong normalization: ${actual}\")\nendif()\n");
  WriteFixture(workspace.Child("CTestTestfile.cmake"),
      "add_test(check-normalize \"" AGENTKIT_PREVIEW_CMAKE "\" \"-P\" \"verify.cmake\")\n");
  const auto database = root.Child("sessions.sqlite3");
  const kit::ModelRegistration fixture{{{"run-plan-fixture"}, 1}, {"test", "run-plan", "script", {}}, std::make_shared<RunPlanModel>()};
  const auto model = live ? std::nullopt : std::optional{fixture.ref};
  constexpr auto title = "Normalize workspace names";
  constexpr auto prompt = "Inspect normalize.cmake and verify.cmake. Change the normalize function to trim the input and "
      "convert it to lowercase, keeping the existing function signature. Only edit normalize.cmake, using apply_patch. "
      "After applying the change, execute the existing CTest suite with run_tests. Summarize the verified result.";
  kit::RunId original;
  kit::InteractionId original_approval;
  for (const bool reopen : {false, true}) {
    bool allow_close = false;
    bool done = false;
    bool verified = false;
    std::size_t completed_steps = 0;
    std::optional<kit::InteractionId> approval;
    std::optional<kit::InteractionId> tests;
    std::exception_ptr failure;
    const auto drive = [&](auto started, auto workspace_id, auto project) -> Task<void> {
      const auto app = UseApplication();
      try {
        auto runtime = LiveTake(std::move(started));
        if (!workspace_id) throw std::runtime_error("The code workspace is unavailable");
        auto chat = co_await LiveConversation(runtime, project, *workspace_id, agent, title,
            reopen ? std::nullopt : std::optional<std::string>{prompt}, false, model);
        auto watch = co_await LiveObserve(chat);
        auto patch = co_await LiveInteraction(chat, "Review workspace changes", {}, 120s);
        const auto before = chat->Snapshot();
        if (!patch.run || !before->summary.active_run || patch.run != before->summary.active_run ||
            (model ? before->runs.back().model != *model : before->runs.back().model == DemoModel))
          throw std::runtime_error("The patch was not attached to the active code task");
        if (!reopen) {
          original = *patch.run;
          original_approval = patch.id;
        } else if (*patch.run != original || patch.id != original_approval) {
          throw std::runtime_error("The code approval or Run changed after restart");
        }
        approval = patch.id;
        if (reopen) {
          if (live) co_await LiveApprove(chat, patch);
          auto testing = co_await LiveInteraction(chat, "Run workspace tests", {}, 120s);
          if (testing.run != original) throw std::runtime_error("Validation ran under a different task");
          tests = testing.id;
          if (live) co_await LiveApprove(chat, testing);
          co_await LiveRunCompleted(chat, 120s);
          const auto after = chat->Snapshot();
          const auto successful = [&](const kit::ToolId& tool) {
            return std::ranges::count_if(after->tools, [&](const auto& call) {
              return call.run == original && call.tool.id == tool && call.state == kit::ToolCallState::Succeeded;
            });
          };
          if (after->runs.size() != 1 || successful(ReadWorkspaceFiles) < 1 || successful(ApplyWorkspacePatch) != 1 ||
              successful(RunWorkspaceTests) != 1 || successful(UpdateRunPlan) < 3)
            throw std::runtime_error("The restored task missed a verified phase or repeated the patch");
          for (const auto& message : after->messages) {
            if (message.run != original) continue;
            for (const auto& block : message.blocks) {
              if (const auto* plan = std::get_if<kit::CustomBlock>(&block.body); plan && plan->type == RunPlanContent) {
                const auto data = EncodeJson(plan->data);
                const auto& steps = data.at("steps");
                completed_steps = std::ranges::all_of(steps, [](const auto& step) { return step.at("status") == "completed"; })
                    ? steps.size() : 0;
              }
            }
          }
          if (!completed_steps) throw std::runtime_error("The model did not close the task plan after the test passed");
          const auto contents = source.ReadString();
          if (!contents.Succeeded() || contents->find("string(TOLOWER") == std::string::npos)
            throw std::runtime_error("The source change was not applied");
          verified = true;
          std::cout << "Task plan verified using " << after->runs.back().model.id.value << " with " << successful(UpdateRunPlan)
                    << " committed updates and the original approval after restart\n";
        }
        while (!live && !allow_close) co_await Delay(20ms);
        if (!reopen) CheckText(source, plan_before);
        LiveTake(co_await runtime->CloseAsync());
      } catch (...) { failure = std::current_exception(); }
      done = true;
      if (live) app.Quit();
    };
    const File ctest(AGENTKIT_PREVIEW_CTEST);
    auto hook = live ? MakeConfiguredPreviewTestInstaller(database, workspace, ctest, drive) :
        MakeCodeTestInstaller(database, workspace, fixture, ctest, {}, drive);
    if (live) {
      const Application application{[]() -> View { return Spacer(); },
          {.window = {.title = "GanWork Task Plan Acceptance", .activatable = false},
           .quit_on_last_window_closed = false, .application_hooks = {std::move(hook)}}};
      static_cast<void>(RunApplication());
      if (failure) std::rethrow_exception(failure);
      if (!done || !approval || (reopen && !verified)) throw std::runtime_error("The native task plan acceptance did not finish");
      continue;
    }
    const Application application{App, {.application_hooks = {std::move(hook)}}};
    UiTest ui(application, {.viewport = {1160.0F, 1040.0F}});
    Wait(ui, [&] { return approval || done; }, "The change did not request approval", 140s);
    if (failure) std::rethrow_exception(failure);
    CheckText(source, plan_before);
    TapControl(ui, UiSelector::Key("pending-session-title/" + std::string(title)), "Open the code task", "session-directory");
    const auto board = ui.Find(UiSelector::Key("run-plan-toggle"));
    const auto patch_link = ui.Find(UiSelector::Key("run-plan-approval/" + approval->value));
    Wait(ui, [&] { return board.Count() == 1 && patch_link.Exists() && patch_link.One().in_viewport; },
        "The inline task plan did not show a single card with the pending approval");
    if (reopen) {
      patch_link.Tap();
      auto request = ui.Find(UiSelector::Key("interaction-review-content"));
      Wait(ui, [&] { return request.Exists() && request.Find(UiSelector::Key(approval->value)).Exists(); },
          "The plan did not open the exact pending patch review");
      TapFormButton(ui, "Approve");
      TapFormButton(ui, "Back to conversation");
      Wait(ui, [&] { return tests || done; }, "The restored code task did not request verification", 140s);
      if (failure) std::rethrow_exception(failure);
      TapControl(ui, UiSelector::Key("run-plan-approval/" + tests->value), "Open verification from the plan", "agent-chat-history");
      TapFormButton(ui, "Approve");
      TapFormButton(ui, "Back to conversation");
      Wait(ui, [&] { return verified || done; }, "The restored code task did not complete", 140s);
      if (failure) std::rethrow_exception(failure);
      const auto summary = std::to_string(completed_steps) + " of " + std::to_string(completed_steps) + " complete";
      Wait(ui, [&] { return board.Count() == 1 && !ui.Find(UiSelector::Key("run-plan-step-status")).Exists() &&
          ShowsText(ui, summary); }, "The completed plan did not collapse to a single summary");
      board.Tap();
      Wait(ui, [&] { return ui.Find(UiSelector::Key("run-plan-step-status")).Count() == completed_steps; },
          "The completed plan could not reopen all its steps");
    }
    allow_close = true;
    Wait(ui, [&] { return done; }, "The task plan runtime did not close");
    if (failure) std::rethrow_exception(failure);
  }
}

class CodeGoalModel final : public kit::ModelProvider {
public:
  kit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true};
  }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    using nlohmann::json;
    std::size_t index = 0;
    for (const auto& item : request.items) {
      if (const auto* result = std::get_if<kit::ModelToolResult>(&item)) {
        if (result->error) co_return Result::Failure(*result->error);
        ++index;
      }
    }
    std::vector<kit::ModelEvent> events;
    if (index < 2) {
      const auto name = index == 0 ? "read_files" : "apply_patch";
      const auto arguments = index == 0 ? json{{"paths", {"normalize.cmake", "verify.cmake"}}} :
          json{{"changes", json::array({{{"path", "normalize.cmake"}, {"before", plan_before}, {"after", plan_after}}})}};
      const auto call = "code-goal-fixture-" + std::to_string(index);
      events.emplace_back(kit::ModelToolStarted{call, name});
      events.emplace_back(kit::ModelToolArguments{call, arguments.dump()});
      events.emplace_back(kit::ModelToolFinished{call});
      events.emplace_back(kit::ModelFinished{kit::ModelFinishReason::ToolCalls, {}});
    } else {
      events.emplace_back(kit::ModelTextDelta{"The workspace normalizer now lowercases the result."});
      events.emplace_back(kit::ModelFinished{kit::ModelFinishReason::Completed, {}});
    }
    co_return Result::Success(std::make_unique<WorkspaceToolStream>(std::move(events)));
  }
};

void VerifyCodeGoalWorkflow(const File& root, bool live, std::string_view mode, std::string_view live_phase = {}) {
  using namespace agentkit_preview;
  const bool prepare_only = live_phase == "prepare";
  const bool restore_only = live_phase == "restore";
  const auto workspace = root.Child("workspace");
  const auto source = workspace.Child("normalize.cmake");
  if (!restore_only) {
    if (workspace.Exists() || !workspace.CreateDirectories()) throw std::runtime_error("Use a fresh code goal fixture");
    WriteFixture(source, plan_before);
    const auto expected = mode == "failed-tests" ? "wrong label" : "mixed label";
    WriteFixture(workspace.Child("verify.cmake"), std::string("include(\"${CMAKE_CURRENT_LIST_DIR}/normalize.cmake\")\n"
        "normalize(actual \"  MiXeD Label  \")\n") + "if(NOT actual STREQUAL \"" + expected + "\")\n"
        "  message(FATAL_ERROR \"Wrong normalization: ${actual}\")\nendif()\n");
    WriteFixture(workspace.Child("CTestTestfile.cmake"),
        "add_test(check-normalize \"" AGENTKIT_PREVIEW_CMAKE "\" \"-P\" \"verify.cmake\")\n");
  }
  const auto database = root.Child("sessions.sqlite3");
  const File ctest(AGENTKIT_PREVIEW_CTEST);
  const kit::ModelRegistration fixture{{{"code-goal-fixture"}, 1}, {"test", "code-goal", "script", {}}, std::make_shared<CodeGoalModel>()};
  constexpr auto title = "Normalize workspace names as a goal";
  constexpr auto task = "Read normalize.cmake and verify.cmake. Update normalize.cmake to trim and lowercase the input, "
      "keeping the existing function signature. Only edit normalize.cmake using apply_patch. "
      "The existing CTest suite must pass. It is already configured. Make the code change through the tool.";
  const bool recovery = mode == "recovery";
  kit::RunId implementation;
  kit::RunId verification;
  kit::InteractionId approval;
  kit::GoalRef goal;
  const auto recorded_ids = root.Child("goal-acceptance.json");
  if (restore_only) {
    auto saved = recorded_ids.ReadString();
    if (!saved.Succeeded()) throw std::runtime_error("The first process did not record the goal and approval IDs");
    const auto ids = nlohmann::json::parse(saved.Value());
    implementation = kit::RunId{ids.at("implementation").get<std::string>()};
    verification = kit::RunId{ids.at("verification").get<std::string>()};
    approval = kit::InteractionId{ids.at("approval").get<std::string>()};
    goal = {{ids.at("goal").get<std::string>()}, ids.at("version").get<kit::Revision>()};
  }
  for (const bool reopen : {false, true}) {
    if (reopen && (!recovery || prepare_only)) break;
    if (!reopen && restore_only) continue;
    bool pending_test = false;
    bool allow_close = false;
    bool done = false;
    std::exception_ptr failure;
    const auto drive = [&](auto started, auto workspace_id, auto project) -> Task<void> {
      const auto app = UseApplication();
      try {
        auto runtime = LiveTake(std::move(started));
        if (!workspace_id) throw std::runtime_error("The code goal workspace is unavailable");
        if (!reopen) {
          LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(),
              {.options = {.agent = CodeAgent, .project = project, .workspace = *workspace_id, .title = title}}));
        }
        auto chat = co_await LiveConversation(runtime, project, *workspace_id, CodeAgent, title);
        auto watch = co_await LiveObserve(chat);
        auto goals = chat->Goals();
        if (!reopen) {
          kit::Budget budget;
          if (mode == "budget") budget.tool_calls = 5;
          LiveTake(co_await goals.UpdateAsync(kit::NewCommandId(), kit::ProposeGoal{{
              {.objective = task, .completion_conditions = kit::JsonValue{std::string("The CTest normalizer test passes")}}, budget}}));
          auto current = LiveTake(co_await goals.ReadAsync()).value();
          goal = current.ref;
          LiveTake(co_await goals.UpdateAsync(kit::NewCommandId(), kit::ChangeGoal{goal.id, current.revision, kit::EnableGoal{}}));
          auto patch = co_await LiveInteraction(chat, "Review workspace changes", {}, 140s);
          implementation = patch.run.value();
          CheckText(source, plan_before);
          if (mode == "pause") {
            current = LiveTake(co_await goals.ReadAsync()).value();
            LiveTake(co_await goals.UpdateAsync(kit::NewCommandId(), kit::ChangeGoal{goal.id, current.revision, kit::PauseGoal{}}));
          }
          co_await LiveApprove(chat, patch);
        }
        if (mode == "pause" || mode == "budget") {
          co_await LiveRunCompleted(chat);
          co_await Delay(100ms);
          const auto current = LiveTake(co_await goals.ReadAsync()).value();
          const auto expected_stop = mode == "pause" ? kit::GoalState::Paused : kit::GoalState::BudgetLimited;
          if (current.state != expected_stop || current.runs != std::vector{implementation} || chat->Snapshot()->summary.active_run)
            throw std::runtime_error("The stopped goal started another Run");
          CheckText(source, plan_after);
          if (mode == "pause") {
            LiveTake(co_await goals.UpdateAsync(kit::NewCommandId(), kit::ChangeGoal{goal.id, current.revision, kit::ResumeGoal{}}));
          }
        }
        if (mode != "budget") {
          const auto until = std::chrono::steady_clock::now() + 120s;
          while (chat->Snapshot()->runs.size() < 2 && std::chrono::steady_clock::now() < until) {
            const auto current = LiveTake(co_await goals.ReadAsync()).value();
            if (current.state != kit::GoalState::Active)
              throw std::runtime_error(current.reason.value_or("The goal did not advance"));
            co_await Delay(25ms);
          }
          const auto tests = co_await LiveInteraction(chat, "Run workspace tests", {}, 120s);
          const auto before = chat->Snapshot();
          if (!tests.run || *tests.run == implementation || before->runs.size() != 2 ||
              before->runs.front().id != implementation || before->runs.front().state != kit::RunState::Succeeded ||
              before->runs.front().goal != goal || before->runs.back().goal != goal || before->runs.back().trigger != kit::RunTrigger::Goal ||
              (live && before->runs.front().model == DemoModel))
            throw std::runtime_error("The goal did not automatically advance into a second Run");
          if (reopen) {
            if (tests.id != approval || *tests.run != verification)
              throw std::runtime_error("The second Run's approval changed after restart");
          } else {
            approval = tests.id;
            verification = *tests.run;
            if (prepare_only) {
              WriteFixture(recorded_ids, nlohmann::json{{"implementation", implementation.value},
                  {"verification", verification.value}, {"approval", approval.value},
                  {"goal", goal.id.value}, {"version", goal.version}}.dump());
              std::cout << "Implementation committed and verification approval recorded in the second Run\n";
            }
          }
          pending_test = true;
          while (!live && recovery && !reopen && !allow_close) co_await Delay(20ms);
          if (reopen || !recovery) {
            const bool changed_after_review = mode == "stale-implementation";
            if (changed_after_review) WriteFixture(source, plan_before);
            if (live || !recovery) co_await LiveApprove(chat, tests);
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            for (;;) {
              const auto current = LiveTake(co_await goals.ReadAsync()).value();
              const auto final = chat->Snapshot();
              if (!final->summary.active_run && current.state != kit::GoalState::Verifying) {
                if (current.runs != std::vector{implementation, verification} || final->runs.size() != 2 ||
                    std::ranges::count(final->tools, ApplyWorkspacePatch, [](const auto& call) { return call.tool.id; }) != 1 ||
                    std::ranges::count(final->tools, RunCodeTests, [](const auto& call) { return call.tool.id; }) != 1)
                  throw std::runtime_error("The code goal repeated work or lost a Run");
                if (live) {
                  const auto changed = source.ReadString();
                  if (!changed.Succeeded() || changed.Value() == plan_before)
                    throw std::runtime_error("The live code Run did not change the workspace");
                } else {
                  CheckText(source, changed_after_review ? plan_before : plan_after);
                }
                if (mode == "failed-tests" || changed_after_review) {
                  if (current.state != kit::GoalState::Blocked || final->runs.back().state != kit::RunState::Failed)
                    throw std::runtime_error("Invalid test evidence completed the code goal");
                } else {
                  if (current.state != kit::GoalState::Completed || !current.verification || current.verification->verified.size() != 2)
                    throw std::runtime_error(current.reason.value_or("The goal did not verify the implementation and test report"));
                  const auto& report = std::get<kit::ArtifactRef>(current.verification->verified.back().source);
                  const auto recorded = LiveTake(co_await runtime->Artifacts().ReadAsync(report));
                  if (recorded.run != verification || recorded.metadata.type != VerificationEvidence ||
                      recorded.dependencies.size() != 1 || recorded.dependencies.front().input != current.verification->verified.front())
                    throw std::runtime_error("The passing report is missing versioned implementation provenance");
                  std::cout << "Code goal verified with " << final->runs.front().model.id.value
                            << " across two Runs, one patch and one CTest execution"
                            << (recovery ? ", original test approval recovered" : ", pause and resume respected") << '\n';
                }
                break;
              }
              if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("The code goal did not settle");
              co_await Delay(25ms);
            }
          }
        }
        LiveTake(co_await runtime->CloseAsync());
      } catch (...) {
        failure = std::current_exception();
      }
      done = true;
      if (live) app.Quit();
    };
    auto hook = live ? MakeConfiguredPreviewTestInstaller(database, workspace, ctest, drive) :
        MakeCodeTestInstaller(database, workspace, fixture, ctest, {}, drive);
    const Application application{App,
        {.window = {.title = "GanWork Code Goal Acceptance", .activatable = false},
         .quit_on_last_window_closed = false, .application_hooks = {std::move(hook)}}};
    if (live) static_cast<void>(RunApplication());
    else {
      UiTest ui(application, {.viewport = {1160.0F, 900.0F}});
      if (recovery) {
        Wait(ui, [&] { return pending_test || done; }, "The code goal did not request test approval", 160s);
        if (failure) std::rethrow_exception(failure);
        TapControl(ui, UiSelector::Key("pending-session-title/" + std::string(title)), "Open the code goal", "session-directory");
        const auto link = UiSelector::Key("run-plan-approval/" + approval.value);
        Wait(ui, [&] { return ui.Find(link).Exists(); }, "The verification plan did not show its original approval");
        if (reopen) {
          TapControl(ui, link, "Open the restored test approval", "agent-chat-history");
          const auto request = ui.Find(UiSelector::Key("interaction-review-content"));
          Wait(ui, [&] { return request.Exists() && request.Find(UiSelector::Key(approval.value)).Exists(); },
              "The verification plan did not open the original approval");
          TapFormButton(ui, "Approve");
        }
        allow_close = true;
      }
      Wait(ui, [&] { return done; }, "The code goal workflow did not finish", 160s);
    }
    if (failure) std::rethrow_exception(failure);
    if (!done) throw std::runtime_error("The native code goal acceptance did not finish");
  }
}

class ObservedParallelReadModel final : public kit::ModelProvider {
public:
  explicit ObservedParallelReadModel(std::shared_ptr<kit::ModelProvider> provider) : provider_(std::move(provider)) {}

  kit::ModelCapabilities Capabilities() const override { return provider_->Capabilities(); }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    std::vector<std::string> calls;
    std::vector<std::string> results;
    std::vector<kit::ToolCallId> delivered;
    for (const auto& item : request.items) {
      if (const auto* call = std::get_if<kit::ModelToolCall>(&item)) calls.push_back(call->provider_call_id);
      if (const auto* result = std::get_if<kit::ModelToolResult>(&item)) {
        results.push_back(result->provider_call_id);
        if (result->call) delivered.push_back(*result->call);
      }
    }
    if (!results.empty()) {
      if (calls != results) co_return kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>::Failure({
          .code = kit::ErrorCode::InvalidState, .message = "The model received tool results out of order"});
      last_results = std::move(delivered);
      if (first_results.empty()) first_results = last_results;
    }
    co_return co_await provider_->StartTurnAsync(std::move(request));
  }

  std::vector<kit::ToolCallId> first_results;
  std::vector<kit::ToolCallId> last_results;

private:
  std::shared_ptr<kit::ModelProvider> provider_;
};

void VerifyLiveParallelReads(const File& root, const File& profile) {
  using namespace agentkit_preview;
  const auto workspace = root.Child("workspace");
  const auto target = workspace.Child("summary.txt");
  if (workspace.Exists() || !workspace.Child("scan").CreateDirectories())
    throw std::runtime_error("Use a fresh parallel workspace acceptance directory");
  WriteFixture(target, "state=pending\n");
  const auto data = std::string(110 * 1024, 'a') + '\n';
  for (int i = 0; i != 140; ++i) WriteFixture(workspace.Child("scan").Child("sample-" + std::to_string(i) + ".txt"), data);
  WriteFixture(workspace.Child("scan").Child("target.txt"),
      "PARALLEL_SCAN_ALPHA\nPARALLEL_SCAN_BETA\nPARALLEL_SCAN_GAMMA\n");

  const auto reads = std::make_shared<CodeReadTrace>();
  const auto cancelled_reads = std::make_shared<CodeReadTrace>();
  cancelled_reads->hold_after_first = true;
  code_read_trace = reads;
  kit::SessionId chat;
  kit::RunId original_run;
  kit::InteractionId original_approval;
  std::vector<kit::ToolCallId> completed_reads;
  nlohmann::json evidence{{"reads", nlohmann::json::array()}};

  for (const bool reopen : {false, true}) {
    std::shared_ptr<ObservedParallelReadModel> observed;
    std::exception_ptr failure;
    bool passed = false;
    const auto drive = [&, reopen](auto started, auto workspace_id, auto project) -> Task<void> {
      const auto app = UseApplication();
      std::shared_ptr<kit::AgentRuntime> runtime;
      try {
        runtime = LiveTake(std::move(started));
        if (!workspace_id) throw std::runtime_error("The parallel acceptance workspace did not open");
        constexpr auto prompt =
            "This is an isolated tool integration test. The three searches are independent. Issue three native "
            "search_files calls together in one tool response, all in directory 'scan', one call per literal query: "
            "PARALLEL_SCAN_ALPHA, PARALLEL_SCAN_BETA, PARALLEL_SCAN_GAMMA. "
            "Do not wait for one result before sending another. Use only search_files in this batch. "
            "After receiving their results, use apply_patch to change summary.txt from 'state=pending\\n' to "
            "'state=verified\\n'. After that tool succeeds give a short conclusion and use no further tools.";
        auto session = reopen ? LiveTake(co_await runtime->Sessions().OpenAsync(chat)) :
            co_await LiveConversation(runtime, project, *workspace_id, CodeAgent, "Parallel reads and verified patch", prompt);
        const auto watching = co_await LiveObserve(session);
        const auto approval = co_await LiveInteraction(session, "Review workspace changes", {}, 120s);
        CheckText(target, "state=pending\n");
        const auto snapshot = session->Snapshot();
        if (reopen) {
          if (approval.id != original_approval || approval.run != original_run || reads->Snapshot().size() != completed_reads.size())
            throw std::runtime_error("Restart changed the approval or replayed a completed read");
          co_await LiveApprove(session, approval);
          co_await LiveRunCompleted(session, 90s);
          CheckText(target, "state=verified\n");
          if (reads->Snapshot().size() != completed_reads.size())
            throw std::runtime_error("Finishing the resumed run replayed a completed read");
          evidence["restored_run"] = original_run.value;
          evidence["restored_approval"] = original_approval.value;

          code_read_trace = cancelled_reads;
          auto cancelled = co_await LiveConversation(runtime, project, *workspace_id, CodeAgent, "Cancel parallel reads",
              "This is a read-only scheduling test. Issue exactly five independent search_files calls together in one "
              "tool response, all in the 'scan' directory, one call per literal query: PARALLEL_SCAN_ALPHA, "
              "PARALLEL_SCAN_BETA, PARALLEL_SCAN_GAMMA, PARALLEL_SCAN_DELTA, and PARALLEL_SCAN_EPSILON. "
              "Use only search_files. Send all five calls before waiting for any result.");
          const auto observing = co_await LiveObserve(cancelled);
          const auto timeout = ReadClock::now() + 90s;
          for (;;) {
            const auto state = cancelled->Snapshot();
            const auto started_reads = cancelled_reads->Snapshot();
            const auto successes = std::ranges::count(state->tools, kit::ToolCallState::Succeeded, &kit::ToolCallSnapshot::state);
            if (state->summary.active_run && state->tools.size() == 5 && started_reads.size() == 4 && successes == 1) {
              LiveTake(co_await cancelled->CancelAsync(kit::NewCommandId(), *state->summary.active_run));
              break;
            }
            if (ReadClock::now() >= timeout || (!state->summary.active_run && !state->runs.empty()))
              throw std::runtime_error("The live model did not reach a cancellable five-read batch");
            co_await Delay(10ms);
          }
          const auto stopping = ReadClock::now() + 10s;
          while (cancelled->Snapshot()->summary.active_run && ReadClock::now() < stopping) co_await Delay(10ms);
          const auto ended = cancelled->Snapshot();
          if (ended->summary.active_run || ended->runs.back().state != kit::RunState::Cancelled ||
              cancelled_reads->Snapshot().size() != 4 ||
              std::ranges::count(ended->tools, kit::ToolCallState::Succeeded, &kit::ToolCallSnapshot::state) != 1 ||
              std::ranges::count(ended->tools, kit::ToolCallState::Cancelled, &kit::ToolCallSnapshot::state) != 4) {
            throw std::runtime_error("Cancellation reran a completed read, dispatched a pending read, or lost a cancelled call");
          }
          evidence["cancelled_run"] = ended->runs.back().id.value;
          evidence["cancelled_reads"] = {{"completed", 1}, {"started", 4}, {"total", 5}};
        } else {
          chat = snapshot->summary.id;
          original_run = approval.run.value();
          original_approval = approval.id;
          if (snapshot->tools.size() < 4 || snapshot->tools.back().tool.id != ApplyWorkspacePatch)
            throw std::runtime_error("The live model did not issue the three requested searches and reach patch approval");
          for (std::size_t i = 0; i + 1 < snapshot->tools.size(); ++i) {
            const auto& tool = snapshot->tools[i];
            const bool read = tool.tool.id == SearchWorkspaceFiles || tool.tool.id == ListWorkspaceFiles ||
                tool.tool.id == ReadWorkspaceFiles;
            if (!read || (i < 3 && tool.tool.id != SearchWorkspaceFiles) || tool.state != kit::ToolCallState::Succeeded)
              throw std::runtime_error("The live model's read batch did not match the requested tools");
            completed_reads.push_back(tool.id);
          }
          if (observed->last_results != completed_reads ||
              !std::ranges::equal(observed->first_results, completed_reads | std::views::take(3))) {
            throw std::runtime_error("The initial searches were not sent back to the model as one ordered batch");
          }
          const auto times = reads->Snapshot();
          const bool overlapped = std::ranges::any_of(times, [&](const auto& earlier) {
            return earlier.finished && std::ranges::any_of(times, [&](const auto& later) {
              return &earlier != &later && earlier.started <= later.started && later.started < *earlier.finished;
            });
          });
          if (times.size() != completed_reads.size() || !overlapped)
            throw std::runtime_error("The real file operations did not overlap on their worker threads");
          for (const auto& interval : times) {
            const auto tool = std::ranges::find(snapshot->tools, interval.call, &kit::ToolCallSnapshot::id);
            const auto elapsed = [&](auto time) {
              return std::chrono::duration_cast<std::chrono::microseconds>(time - times.front().started).count();
            };
            evidence["reads"].push_back({{"tool", tool->tool.id.value}, {"call", interval.call.value},
                {"started_us", elapsed(interval.started)}, {"finished_us", elapsed(interval.finished.value())}});
          }
          evidence["model_result_order"] = nlohmann::json::array();
          for (const auto& call : completed_reads) evidence["model_result_order"].push_back(call.value);
          std::cout << "The live model received all three results in order and the worker intervals overlapped." << std::endl;
        }
        passed = true;
      } catch (...) { failure = std::current_exception(); }
      if (runtime) static_cast<void>(co_await runtime->CloseAsync());
      app.Quit();
    };
    const Application application{[]() -> View { return Spacer(); },
        {.window = {.title = "GanWork Parallel Read Acceptance", .activatable = false}, .quit_on_last_window_closed = false,
         .application_hooks = {[&](ApplicationContext& context) {
           auto model = LoadPreviewModelForTest(profile);
           evidence["model"] = model.endpoint.model;
           observed = std::make_shared<ObservedParallelReadModel>(model.provider);
           model.provider = observed;
           MakeCodeTestInstaller(root.Child("sessions.sqlite3"), workspace, std::move(model), File(AGENTKIT_PREVIEW_CTEST),
               {}, drive)(context);
         }}}};
    static_cast<void>(RunApplication());
    if (failure) {
      code_read_trace = nullptr;
      std::rethrow_exception(failure);
    }
    if (!passed) throw std::runtime_error("The native parallel read acceptance did not finish");
  }
  code_read_trace = nullptr;
  WriteFixture(root.Child("parallel-read-report.json"), evidence.dump(2));
  std::cout << "Live workspace reads overlapped, model results remained ordered, and restart and cancellation did not replay calls\n";
}

void VerifyWorkspaceTools(const File& root) {
  const auto workspace = root.Child("workspace");
  const auto config = workspace.Child("src").Child("config.txt");
  if (!workspace.Child("src").CreateDirectories() ||
      !config.WriteString("mode=disabled\n"))
    throw std::runtime_error("Could not initialize the workspace tool fixture");
  const auto released = std::make_shared<std::atomic<int>>(0);
  kit::ModelRegistration model{{{"workspace-tools-fixture"}, 1}, {"fixture", "workspace-tools", "script", {}},
      std::make_shared<WorkspaceToolModel>(released)};
  const Application application{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), workspace, {std::move(model)},
          [](auto started, auto, auto) -> Task<void> { LiveTake(std::move(started)); co_return; })}}};
  UiTest ui(application, {.viewport = {1120.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  const auto approve = ui.Find(ButtonText("Approve"));
  const auto exercise = [&](const char* prompt) {
    SendNewConversation(ui, prompt);
    Wait(ui, [&] { return approve.Exists() && approve.One().in_viewport; }, "Workspace patch did not request approval", 15s);
    if (ui.Find(UiSelector::Key("code-scope")).Exists())
      throw std::runtime_error("Workspace tools still required a file path form");
    CheckText(config, "mode=disabled\n");
    approve.Tap();
    Wait(ui, [&] { return ShowsText(ui, "Workspace changes verified."); }, "The assistant did not complete its workspace changes", 15s);
    CheckText(config, "mode=enabled\n");
  };
  const auto trace = std::make_shared<CodeReadTrace>();
  trace->wait_for_overlap = true;
  code_read_trace = trace;
  exercise("Find config.txt and change mode from disabled to enabled.");
  code_read_trace = nullptr;
  const auto reads = trace->Snapshot();
  if (reads.size() != 3 || !reads.front().finished || reads[1].started >= *reads.front().finished)
    throw std::runtime_error("GanWork did not execute workspace reads from the same model turn in parallel");
  for (const auto* assistant : {"Code", "PPT", "Design"}) {
    if (!config.WriteString("mode=disabled\n")) throw std::runtime_error("Could not reset the workspace");
    StartProjectDraft(ui, workspace);
    ChooseDraftAssistant(ui, assistant);
    exercise("Inspect the workspace and update the mode in config.txt.");
  }

  if (!config.WriteString("mode=disabled\n")) throw std::runtime_error("Could not reset the workspace");
  StartProjectDraft(ui, workspace);
  ChooseDraftAssistant(ui, "Code");
  SendNewConversation(ui, timeline_layout_prompt);
  const auto history = ui.Find(UiSelector::Key("agent-chat-history"));
  const auto first_group = ui.Find(UiSelector::Text("2 operations"));
  const auto second_group = ui.Find(UiSelector::Text("1 operation"));
  const auto progress_note = ui.Find(UiSelector::Text("I found the configuration file."));
  const auto list = ui.Find(UiSelector::Text("List workspace files · Completed"));
  const auto search = ui.Find(UiSelector::Text("Search workspace files · Completed"));
  const auto read = ui.Find(UiSelector::Text("Read workspace files · Completed"));
  const auto heading = ui.Find(UiSelector::Text("Workspace overview"));
  Wait(ui, [&] { return first_group.Exists() && second_group.Exists() && progress_note.Exists() && heading.Exists(); },
      "The work groups and streamed replies did not mount");
  if (list.Exists() || search.Exists() || read.Exists()) throw std::runtime_error("The tool log was visible while its groups were collapsed");
  const auto avatar = history.Find(UiSelector::Key("chat-agent-avatar"));
  if (avatar.Count() != 1) throw std::runtime_error("The tool steps and reply did not share an assistant avatar");
  const auto identity = avatar.One().bounds;
  const auto first_step = first_group.One().bounds;
  const auto answer = heading.One().bounds;
  const auto step_indent = first_step.x - answer.x;
  const auto avatar_gap = answer.x - identity.x - identity.width;
  if (first_step.y < identity.y || first_step.y + first_step.height > identity.y + identity.height ||
      avatar_gap <= 0.0F || step_indent <= 0.0F || step_indent >= identity.width)
    throw std::runtime_error("The assistant avatar and reply did not align with the first tool step");
  if (!(first_step.y < progress_note.One().bounds.y && progress_note.One().bounds.y < second_group.One().bounds.y &&
        second_group.One().bounds.y < answer.y))
    throw std::runtime_error("A work group crossed the intervening assistant text");
  const auto gap = [&] {
    const auto step = second_group.One().bounds;
    return heading.One().bounds.y - step.y - step.height;
  };
  const auto initial_gap = gap();
  if (initial_gap < 0.0F || initial_gap > 32.0F)
    throw std::runtime_error("The timeline reserved space for folded tool output");
  first_group.Tap();
  Wait(ui, [&] { return list.Exists() && search.Exists(); }, "The first work group did not expand");
  ui.Pump(16ms);
  if (std::abs(first_group.One().bounds.y - first_step.y) > 4.0F)
    throw std::runtime_error("Expanding work moved the start of a short conversation");
  first_group.Tap();
  Wait(ui, [&] { return !list.Exists() && !search.Exists(); }, "The first work group did not collapse");
  released->store(1);
  Wait(ui, [&] { return ShowsText(ui, "Stream checkpoint 1."); }, "The first longer reply did not start streaming");
  history.ScrollBy({0.0F, -10000.0F});
  ui.Pump(250ms);
  if (history.ScrollBy({0.0F, 28.0F}).y < 24.0F)
    throw std::runtime_error("The test reply did not leave room to preserve the reading position");
  Wait(ui, [&] { return second_group.Exists() && second_group.One().in_viewport && heading.Exists() && heading.One().in_viewport; },
      "The start of the streamed reply was not reachable");
  if (std::abs(gap() - initial_gap) > 4.0F)
    throw std::runtime_error("Streaming moved the heading away from the preceding work step");
  const auto group_bounds = second_group.One().bounds;
  const auto group_y = group_bounds.y;
  second_group.Tap({.device_kind = PointerDeviceKind::Mouse});
  Wait(ui, [&] { return read.Exists() && gap() > initial_gap + 6.0F; }, "The reading step did not expand under its group");
  Wait(ui, [&] { return std::abs(second_group.One().bounds.y - group_y) <= 4.0F; }, "Expanding work moved its group heading");
  const auto expanded_gap = gap();
  released->store(2);
  Wait(ui, [&] { return ShowsText(ui, "Stream checkpoint 2."); }, "The second longer reply did not render");
  ui.Pump(16ms);
  if (!second_group.One().in_viewport || std::abs(second_group.One().bounds.y - group_y) > 4.0F ||
      std::abs(gap() - expanded_gap) > 4.0F)
    throw std::runtime_error("Streaming moved the expanded work group or introduced empty space");
  second_group.Tap();
  try {
    Wait(ui, [&] { return !read.Exists() && std::abs(gap() - initial_gap) <= 4.0F; }, "Collapsing the work group left space behind");
  } catch (...) {
    static_cast<void>(root.Child("timeline-layout.snapshot").WriteString(ui.CaptureSnapshot().ToString()));
    throw std::runtime_error("Collapsing the step left space behind: collapsed " + std::to_string(initial_gap) +
        ", expanded " + std::to_string(expanded_gap) + ", after closing " + std::to_string(gap()));
  }
  Wait(ui, [&] { return std::abs(second_group.One().bounds.y - group_y) <= 4.0F; }, "Collapsing work moved its group heading");
  ui.Find(UiSelector::Key("jump-to-latest")).Tap();
  Wait(ui, [&] { return ui.Find(UiSelector::Text("Stream checkpoint 2.")).One().in_viewport; },
      "Jump to latest did not return to the streaming reply");
  released->store(3);
  Wait(ui, [&] { return !ui.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "The layout check did not finish");
  history.ScrollBy({0.0F, -10000.0F});
  Wait(ui, [&] { return first_group.Exists() && first_group.One().in_viewport; }, "The completed work group was not reachable");
  const auto group = first_group.One().visible_bounds;
  const Point group_center{group.x + group.width / 2.0F, group.y + group.height / 2.0F};
  ui.SendPointer({.type = PointerEventType::Move, .pointer_id = 1, .position = group_center});
  ui.Pump(100ms);
  const auto idle_group = ui.CaptureSnapshot();
  ui.SendPointer({.type = PointerEventType::Down, .pointer_id = 1, .position = group_center,
      .changed_button = PointerButton::Primary, .pressed_buttons = PointerButton::Primary});
  ui.Pump(85ms);
  const auto press_changes = ui.CaptureSnapshot().Diff(idle_group);
  for (const auto line : std::views::split(press_changes, '\n')) {
    const std::string_view change(line.begin(), line.end());
    if (!change.empty() && !(change.starts_with("ui/semantics/") &&
        (change.ends_with("/focused: false -> true") || change.ends_with("/focused: true -> false"))))
      throw std::runtime_error("Pressing the work group changed its rendered surface: " + press_changes);
  }
  ui.SendPointer({.type = PointerEventType::Up, .pointer_id = 1, .position = group_center,
      .changed_button = PointerButton::Primary});
  Wait(ui, [&] { return list.Exists(); }, "The completed work group did not expand");

  SetExecutionMode(ui, "Full Access");
  StartProjectDraft(ui, workspace);
  const auto assistant = ui.Find(UiSelector::Key("draft-assistant")).Find(UiSelector::Text("Code"));
  const auto full = ui.Find(UiSelector::Key("run-permissions")).Find(UiSelector::Text("Full Access"));
  Wait(ui, [&] { return assistant.Exists() && full.Exists(); },
      "New conversations did not inherit the assistant or global permission");
  SendNewConversation(ui, "Apply a workspace patch using global file access.");
  Wait(ui, [&] { return ShowsText(ui, "Workspace changes verified."); }, "Global file access did not authorize the workspace patch");
  if (approve.Exists()) throw std::runtime_error("Full Access still offered a separate approval for local edits");
  CheckText(config, "mode=enabled\n");
  SetExecutionMode(ui, "Ask");
  WriteFixture(config, "mode=disabled\n");
  StartProjectDraft(ui, workspace);
  exercise("Check that revoking global file access restores patch confirmation.");
}

class LocalFileModel final : public kit::ModelProvider {
public:
  LocalFileModel(File directory, std::shared_ptr<std::atomic<bool>> read_pending, std::shared_ptr<std::atomic<bool>> release_read)
      : directory_(std::move(directory)), read_pending_(std::move(read_pending)), release_read_(std::move(release_read)) {}

  kit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true};
  }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    using nlohmann::json;
    std::vector<kit::ModelEvent> events;
    auto finish = kit::ModelFinishReason::Completed;
    if (request.output_schema) {
      events.emplace_back(kit::ModelStructuredOutput{agentkit_preview::DecodeJson({{"route", "answer"}})});
    } else {
      std::string prompt;
      const kit::ModelToolResult* last = nullptr;
      std::size_t index = 0;
      for (const auto& item : request.items) {
        if (const auto* text = std::get_if<kit::ModelContent>(&item); text && text->role == kit::ModelContent::Role::User) {
          const auto* value = std::get_if<std::string>(&text->body);
          if (value && value->starts_with("Local files:")) { prompt = *value; index = 0; last = nullptr; }
        } else if (const auto* tool = std::get_if<kit::ModelToolResult>(&item)) {
          last = tool;
          ++index;
        }
      }
      const auto note = directory_.Child("new").Child("original.txt");
      const auto copy = directory_.Child("new").Child("copy.txt");
      const auto renamed = directory_.Child("new").Child("renamed.txt");
      std::vector<std::pair<std::string, json>> steps;
      const bool picker = prompt.starts_with("Local files: pick directory");
      const bool cancel_picker = prompt == "Local files: pick directory and cancel";
      if (picker) {
        steps = {{"choose_directory", {{"reason", "Select the folder in the Windows directory picker fixture."}}}};
      } else if (prompt == "Local files: edit and search") {
        steps = {
            {"create_directory", {{"path", directory_.Child("new").Path()}}},
            {"create_file", {{"path", note.Path()}, {"content", "initial content\n"}}},
            {"find_files", {{"path", directory_.Path()}, {"query", "initial content"}, {"match_contents", true}}},
            {"read_file", {{"path", note.Path()}, {"start_line", 1}, {"end_line", 1}}},
            {"edit_file", {{"path", note.Path()}, {"old_text", "initial"}, {"new_text", "edited"}}},
            {"copy_file", {{"path", note.Path()}, {"destination", copy.Path()}}},
            {"move_file", {{"path", note.Path()}, {"destination", renamed.Path()}}},
            {"delete_file", {{"path", copy.Path()}}},
        };
      } else if (prompt == "Local files: temporary output") {
        steps = {{"task_directory", json::object()}, {"create_file", {}}};
        if (index == 1 && last && last->value) {
          const auto path = agentkit_preview::EncodeJson(*last->value).at("path").get<std::string>();
          steps.back().second = {{"path", File(path).Child("draft.txt").Path()}, {"content", "temporary output"}};
        }
      } else if (prompt == "Local files: build in an empty project") {
        steps = {{"list_files", {{"directory", ""}}},
            {"create_file", {{"path", "index.html"}, {"content", "<!doctype html><title>Empty project fixture</title>\n"}}},
            {"edit_file", {{"path", "index.html"}, {"old_text", "Empty project fixture"},
                {"new_text", "GanWork HTML artifact acceptance"}}},
            {"read_file", {{"path", "index.html"}}}};
      } else {
        steps = {{"read_file", {{"path", renamed.Path()}}}};
      }
      const bool denied = prompt == "Local files: check revoked access";
      if (last) {
        if (cancel_picker ? last->value.has_value() : denied ? !last->error || last->value : last->error.has_value())
          co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Unexpected local file outcome"});
        if (picker && !cancel_picker && (!last->value ||
            File(agentkit_preview::EncodeJson(*last->value).at("path").get<std::string>()) != directory_))
          co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "The native picker returned another path"});
        if (!denied && prompt == "Local files: edit and search" && index == 3 &&
            (!last->value || agentkit_preview::EncodeJson(*last->value).at("entries").size() != 1))
          co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "The new file was not found"});
        if (prompt == "Local files: build in an empty project" && index == steps.size()) {
          if (!last->value || agentkit_preview::EncodeJson(*last->value).at("text") !=
              "<!doctype html><title>GanWork HTML artifact acceptance</title>\n")
            co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "The project file read returned the wrong content"});
        } else if (!denied && !picker && index == (steps.size() == 1 ? 1U : 4U) &&
            (!last->value || agentkit_preview::EncodeJson(*last->value).at("text") !=
                (steps.size() == 1 ? "edited content\n" : "initial content\n")))
          co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "The file read returned the wrong contents"});
      }
      if (index == steps.size()) {
        events.emplace_back(kit::ModelTextDelta{denied ? "Revoked file was not read." : "Local file request completed."});
      } else {
        const auto& [name, args] = steps.at(index);
        if (denied) {
          read_pending_->store(true);
          while (!release_read_->load() && !request.stop.stop_requested()) co_await Delay(2ms);
        }
        if (std::ranges::find(request.tools, name, &kit::ModelToolSpec::name) == request.tools.end())
          co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Standalone assistant did not receive " + name});
        const auto call = request.turn.value + "/local";
        events.emplace_back(kit::ModelToolStarted{call, name});
        events.emplace_back(kit::ModelToolArguments{call, args.dump()});
        events.emplace_back(kit::ModelToolFinished{call});
        finish = kit::ModelFinishReason::ToolCalls;
      }
    }
    events.emplace_back(kit::ModelFinished{finish});
    co_return Result::Success(std::make_unique<WorkspaceToolStream>(std::move(events)));
  }

private:
  File directory_;
  std::shared_ptr<std::atomic<bool>> read_pending_;
  std::shared_ptr<std::atomic<bool>> release_read_;
};

void VerifyLocalFiles(const File& root, bool launch_page = false) {
  const auto directory = root.Child("files");
  const auto project = root.Child("empty-project");
  if (!directory.CreateDirectories() || !project.CreateDirectories())
    throw std::runtime_error("Could not initialize the local files fixture");
  const auto settings = root.Child("settings.json");
  WriteFixture(settings, nlohmann::json{{"file_access", {{"full_access", false}, {"directories", {directory.Path()}},
      {"revision", "fixture"}}}}.dump());
  const auto read_pending = std::make_shared<std::atomic<bool>>(false);
  const auto release_read = std::make_shared<std::atomic<bool>>(false);
  kit::ModelRegistration model{{{"local-files-fixture"}, 1}, {"fixture", "local-files", "script", {}},
      std::make_shared<LocalFileModel>(directory, read_pending, release_read)};
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::optional<TaskScope> tasks;
  const Application application{App, {.application_hooks = {
      MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), project, {std::move(model)},
          [&](auto started, auto, auto) -> Task<void> {
            runtime = LiveTake(std::move(started));
            tasks = UseApplicationTaskScope();
            co_return;
          })}}};
  UiTest ui(application, {.viewport = {1160.0F, 900.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  const auto open = ui.Find(UiSelector::Key("open-settings"));
  const auto settings_panel = ui.Find(UiSelector::Key("settings-file-access"));
  const auto permissions = [&] {
    open.Tap();
    ui.Find(UiSelector::Key("settings-section-permissions")).Tap();
    Wait(ui, [&] { return settings_panel.Exists(); }, "File permissions did not mount");
  };
  const auto save_and_close = [&] {
    const auto save = ui.Find(ButtonText("Save settings"));
    try {
      TapFormButton(ui, "Save settings");
      Wait(ui, [&] { return save.Exists() && !save.One().enabled; }, "File access was not saved");
    } catch (...) {
      WriteFixture(root.Child("permissions.snapshot"), ui.CaptureSnapshot().ToString());
      throw;
    }
    ui.Find(UiSelector::Key("close-settings")).Tap();
  };
  Wait(ui, [&] { return runtime && open.Exists(); }, "Settings did not mount");
  permissions();
  SelectExecutionMode(ui, "Full Access");
  Wait(ui, [&] { return !ui.Find(UiSelector::Key("settings-add-authorized-directory")).Exists(); },
      "Full Access still showed a directory authorization control");
  save_and_close();
  ui.Find(UiSelector::Key("new-conversation")).Tap();
  ChooseDraftAssistant(ui, "Code");
  SendNewConversation(ui, "Local files: edit and search");
  Wait(ui, [&] { return ShowsText(ui, "Local file request completed."); }, "Standalone file tool sequence did not complete", 20s);
  if (!ui.Find(UiSelector::Key("run-permissions")).Find(UiSelector::Text("Full Access")).Exists())
    throw std::runtime_error("The standalone session did not show the global execution mode");
  const auto written = directory.Child("new");
  CheckText(written.Child("renamed.txt"), "edited content\n");
  if (written.Child("original.txt").Exists() || written.Child("copy.txt").Exists())
    throw std::runtime_error("Local move or delete did not settle");
  std::optional<kit::SessionSummary> summary;
  tasks->Launch([&]() -> Task<void> {
    const auto page = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
    if (!page.sessions.empty()) summary = page.sessions.front();
  });
  Wait(ui, [&] { return summary.has_value(); }, "The standalone session was not saved");
  if (summary->workspace) throw std::runtime_error("The file tools bound the standalone conversation to a workspace");

  permissions();
  SelectExecutionMode(ui, "Ask");
  save_and_close();
  ui.Find(UiSelector::Key("new-conversation")).Tap();
  SendNewConversation(ui, "Local files: use authorized directory");
  Wait(ui, [&] { return ShowsText(ui, "Local file request completed."); }, "A second session could not use the global directory grant");

  ui.Find(UiSelector::Key("new-conversation")).Tap();
  SendNewConversation(ui, "Local files: check revoked access");
  Wait(ui, [&] { return read_pending->load(); }, "The next read did not reach the model");
  permissions();
  TapFormButton(ui, "Remove access");
  save_and_close();
  release_read->store(true);
  auto approve = ui.Find(ButtonText("Approve"));
  Wait(ui, [&] { return approve.Exists() && approve.One().in_viewport; }, "Reading a revoked directory did not require approval");
  TapFormButton(ui, "Deny");
  Wait(ui, [&] { return ShowsText(ui, "Revoked file was not read."); }, "The denied read reached the model");

  ui.Find(UiSelector::Key("new-conversation")).Tap();
  SendNewConversation(ui, "Local files: temporary output");
  Wait(ui, [&] { return ShowsText(ui, "Local file request completed."); }, "The run could not create private temporary output");
  const auto folders = root.Child("ganwork-task-files").ListChildren();
  if (!folders.Succeeded() || folders->size() != 1)
    throw std::runtime_error("The run did not get a private temporary directory");
  CheckText(folders->front().Child("draft.txt"), "temporary output");

  StartProjectDraft(ui, project);
  SendNewConversation(ui, "Local files: build in an empty project");
  Wait(ui, [&] { return approve.Exists() && approve.One().in_viewport; }, "Creating a file in the empty project did not request approval");
  const auto html = project.Child("index.html");
  if (html.Exists()) throw std::runtime_error("The empty-project file was created before approval");
  approve.Tap();
  Wait(ui, [&] { return html.Exists() && approve.Exists() && approve.One().in_viewport; }, "Editing the page did not request approval");
  approve.Tap();
  Wait(ui, [&] { return html.Exists() && ShowsText(ui, "Local file request completed."); }, "The empty project did not receive the file");
  CheckText(html, "<!doctype html><title>GanWork HTML artifact acceptance</title>\n");
  std::optional<kit::ArtifactRef> latest_page;
  std::exception_ptr failure;
  tasks->Launch([&]() -> Task<void> {
    try {
      const auto sessions = LiveTake(co_await runtime->Sessions().ListAsync({}, {}));
      const auto session = std::ranges::find(sessions.sessions, "Local files: build in an empty project", &kit::SessionSummary::title);
      if (session == sessions.sessions.end()) throw std::runtime_error("The page session was not recorded");
      auto conversation = LiveTake(co_await runtime->Sessions().OpenAsync(session->id));
      const auto snapshot = conversation->Snapshot();
      if (snapshot->artifacts.size() != 2) throw std::runtime_error("HTML creation and editing did not publish their artifacts");
      const auto first = LiveTake(co_await conversation->PreviewArtifactAsync(snapshot->artifacts.front()));
      const auto last = LiveTake(co_await conversation->PreviewArtifactAsync(snapshot->artifacts.back()));
      const auto pages = root.Child("workspace-evidence").Child("local-pages");
      const auto original = LiveTake(agentkit_preview::ResolveLocalPage(pages, first, {}));
      const auto current = LiveTake(agentkit_preview::ResolveLocalPage(pages, last, {}));
      if (first.name != "index.html" || last.name != "index.html" || original == html || current != html)
        throw std::runtime_error("The page routes did not distinguish saved and current HTML");
      CheckText(original, "<!doctype html><title>Empty project fixture</title>\n");
      const auto& tools = snapshot->tools;
      const auto source = agentkit_preview::LocalPageOutput(tools.at(tools.size() - 2));
      if (!source || LiveTake(agentkit_preview::ResolveLocalPage(pages, {}, source)) != html)
        throw std::runtime_error("The original tool result could not open the local HTML");
      const auto old_source = agentkit_preview::LocalPageOutput(tools.at(tools.size() - 3));
      if (!old_source || agentkit_preview::ResolveLocalPage(pages, {}, old_source).Succeeded())
        throw std::runtime_error("An old tool result opened a replaced HTML file as its original version");
      latest_page = last.artifact;
    } catch (...) { failure = std::current_exception(); }
  });
  Wait(ui, [&] { return latest_page || failure; }, "HTML artifact evidence could not be read");
  if (failure) std::rethrow_exception(failure);
  if (agentkit_preview::CanOpenLocalPages()) {
    auto open_page = ui.Find(UiSelector::Key("open-local-page/" + latest_page->id.value));
    Wait(ui, [&] { return open_page.Exists() && open_page.One().in_viewport; }, "The HTML artifact did not offer its browser action in chat");
    if (launch_page) {
      open_page.Tap();
      Wait(ui, [&] { return open_page.One().enabled; }, "The browser action did not finish");
      if (ShowsText(ui, "This version of the page is unavailable.") || ShowsText(ui, "Could not open the page in your browser."))
        throw std::runtime_error("GanWork reported that the HTML artifact could not be opened");
    }
  }
}

#ifdef _WIN32
struct HostToolCase {
  std::string name;
  const char* tool;
  const char* approval;
  nlohmann::json arguments;
  bool denied = false;
  bool timed_out = false;
};

class HostToolModel final : public kit::ModelProvider {
public:
  HostToolModel(std::vector<HostToolCase> cases, bool search_enabled, bool ssh = false)
      : cases_(std::move(cases)), search_enabled_(search_enabled), ssh_(ssh) {}

  kit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true};
  }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    using agentkit_preview::DecodeJson;
    using agentkit_preview::EncodeJson;
    std::vector<kit::ModelEvent> events;
    auto finish = kit::ModelFinishReason::Completed;
    if (request.output_schema) {
      events.emplace_back(kit::ModelStructuredOutput{DecodeJson({{"route", "answer"}})});
    } else {
      const HostToolCase* scenario = nullptr;
      const kit::ModelToolResult* reply = nullptr;
      for (const auto& item : request.items) {
        if (const auto* message = std::get_if<kit::ModelContent>(&item); message && message->role == kit::ModelContent::Role::User) {
          if (const auto* text = std::get_if<std::string>(&message->body)) {
            const auto found = std::ranges::find(cases_, *text, &HostToolCase::name);
            if (found != cases_.end()) scenario = &*found;
          }
        } else if (const auto* result = std::get_if<kit::ModelToolResult>(&item)) {
          reply = result;
        }
      }
      const auto offered = [&](std::string_view name) {
        return std::ranges::find(request.tools, name, &kit::ModelToolSpec::name) != request.tools.end();
      };
      const auto error = [](std::string message) {
        return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = std::move(message)});
      };
      if (!scenario || offered("run_powershell") == ssh_ || offered("ssh_list_files") || offered("ssh_search_files") ||
          offered("ssh_read_file") ||
          !offered("web_fetch") || offered("web_search") != search_enabled_ ||
          (ssh_ && (!offered("list_files") || !offered("search_files") || !offered("read_files") ||
                    offered("apply_patch") || offered("create_file") || offered("choose_directory"))))
        co_return error("Unexpected host tool offer");
      if (!reply) {
        const auto tool = std::ranges::find_if(request.tools, [&](const auto& spec) {
          return spec.name == scenario->tool || spec.tool.id.value == scenario->tool;
        });
        if (tool == request.tools.end()) co_return error("The requested fixture tool is unavailable");
        events.emplace_back(kit::ModelToolStarted{"host-tool", tool->name});
        events.emplace_back(kit::ModelToolArguments{"host-tool", scenario->arguments.dump()});
        events.emplace_back(kit::ModelToolFinished{"host-tool"});
        finish = kit::ModelFinishReason::ToolCalls;
      } else {
        const auto value = reply->value ? EncodeJson(*reply->value) : nlohmann::json{};
        if (scenario->denied || scenario->name == "Redirected page") {
          if (reply->value || !reply->error || (!scenario->denied && !reply->error->message.starts_with("The server redirected")))
            co_return error("A denied or redirected host request returned the wrong result");
          if (scenario->name == "SSH file version changed" && reply->error->code != kit::ErrorCode::Conflict)
            co_return error("A remote file changed after its version was resolved");
        } else if (!reply->value || reply->error) {
          co_return error(reply->error ? reply->error->message : "The host tool did not return a result");
        } else if (scenario->name == "PowerShell process result") {
          if (value.at("exit_code") != 7 || value.at("truncated") != false ||
              value.at("stdout").get<std::string>().find("GanWork \xe6\xb5\x8b\xe8\xaf\x95") == std::string::npos ||
              value.at("stderr").get<std::string>().find("fixture error") == std::string::npos)
            co_return error("PowerShell did not return the expected exit status and UTF-8 streams: " + value.dump());
        } else if (scenario->name == "Standalone PowerShell") {
          if (value.at("exit_code") != 0) co_return error("PowerShell could not use the task directory");
        } else if (scenario->name == "Read SSH workspace") {
          const auto& files = value.at("files");
          if (files.size() != 2 || files[0] != nlohmann::json{{"path", "src/data.txt"}, {"content", "remote content\n"}} ||
              files[1] != nlohmann::json{{"path", "src/second.txt"}, {"content", "second remote file\n"}})
            co_return error("SSH did not return the expected file text");
          const bool instructions = std::ranges::any_of(request.items, [](const auto& item) {
            const auto* content = std::get_if<kit::ModelContent>(&item);
            const auto* text = content ? std::get_if<std::string>(&content->body) : nullptr;
            return text && text->find("REMOTE_TEST_POLICY") != std::string::npos;
          });
          if (!instructions) co_return error("The model did not receive remote project instructions");
          for (const auto& item : request.items) {
            const auto* content = std::get_if<kit::ModelContent>(&item);
            const auto* text = content ? std::get_if<std::string>(&content->body) : nullptr;
            if (text && text->find("LOCAL_TEST_POLICY") != std::string::npos)
              co_return error("The SSH run received instructions from the local workspace");
          }
        } else if (scenario->name == "List SSH workspace") {
          const auto& entries = value.at("entries");
          if (entries != nlohmann::json::array({{{"path", "AGENTS.md"}, {"directory", false}},
                  {{"path", "src"}, {"directory", true}}}) || value.at("truncated") != false)
            co_return error("SSH did not list exactly the direct entries of the selected directory");
        } else if (scenario->name == "Search SSH workspace") {
          const auto& matches = value.at("entries");
          if (matches.size() != 1 || matches.front().at("path") != "src/data.txt" || matches.front().at("line") != 1)
            co_return error("SSH did not return the expected literal search match");
        } else if (scenario->name == "Run SSH command") {
          if (value.value("exit_code", -1) != 17 || value.value("stdout", std::string{}).find("ssh-fixture") == std::string::npos)
            co_return error("SSH did not report the command output and exit code");
        } else if (scenario->name == "Approved search") {
          const auto& results = value.at("results");
          if (results.size() != 1 || results.at(0).at("title") != "GanWork documentation" ||
              results.at(0).at("snippet") != "A relevant page")
            co_return error("Web search did not return clean structured results: " + value.dump());
        } else if (scenario->name == "Approved page") {
          const auto page = value.at("text").get<std::string>();
          if (page.find("GanWork & docs") == std::string::npos || page.find("visible paragraph") == std::string::npos ||
              page.find("untrusted-script-marker") != std::string::npos || page.find("hidden-style-marker") != std::string::npos)
            co_return error("Web fetch did not return the expected page text: " + page);
        }
        events.emplace_back(kit::ModelTextDelta{"Host tool case completed."});
      }
    }
    events.emplace_back(kit::ModelFinished{finish, {}});
    co_return Result::Success(std::make_unique<WorkspaceToolStream>(std::move(events)));
  }

private:
  std::vector<HostToolCase> cases_;
  bool search_enabled_;
  bool ssh_;
};

void VerifyHostTools(const File& root, std::string url, bool full_access = false) {
  const auto workspace = root.Child("project");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the host tools workspace");
  const auto tracked_file = workspace.Child("tracked.txt");
  std::vector<HostToolCase> cases{
      {"PowerShell process result", "run_powershell", "Run PowerShell", {{"command",
          "Set-Content -Path approved.txt -Value created; "
          "[Console]::WriteLine('GanWork \xe6\xb5\x8b\xe8\xaf\x95'); [Console]::Error.WriteLine('fixture error'); exit 7"},
          {"working_directory", ""}}},
      {"Denied PowerShell", "run_powershell", "Run PowerShell",
          {{"command", "Set-Content -Path denied.txt -Value denied"}, {"working_directory", workspace.Path()}}, true},
      {"Standalone PowerShell", "run_powershell", "Run PowerShell", {{"command", "Set-Content -Path isolated.txt -Value isolated"}}},
      {"Tracked workspace file", "create_file", "Create file", {{"path", tracked_file.Path()}, {"content", "original"}}},
  };
  if (!url.empty()) {
    cases.insert(cases.end(), {
        {"Timed-out PowerShell", "run_powershell", "Run PowerShell", {{"command",
            "Start-Process powershell.exe -WindowStyle Hidden -ArgumentList '-NoProfile -Command \"Start-Sleep -Seconds 3; "
            "Set-Content -Path too-late.txt -Value unexpected\"'; Start-Sleep -Seconds 10"}, {"timeout_seconds", 2}}, false, true},
        {"Approved search", "web_search", "Search the web", {{"query", "GanWork \xe6\xb5\x8b\xe8\xaf\x95 + &"}, {"max_results", 1}}},
        {"Approved page", "web_fetch", "Read a web page", {{"url", url + "/page"}}},
        {"Redirected page", "web_fetch", "Read a web page", {{"url", url + "/redirect"}}},
        {"Denied page", "web_fetch", "Read a web page", {{"url", url + "/denied"}}, true},
    });
  }
  if (full_access) {
    WriteFixture(root.Child("settings.json"), R"({"file_access":{"mode":"full-access","directories":[],"revision":"fixture-full"}})");
    std::erase_if(cases, [](const auto& scenario) { return scenario.denied; });
  }
  kit::ModelRegistration model{{{"host-tools-fixture"}, 1}, {"fixture", "host-tools", "script", {}},
      std::make_shared<HostToolModel>(cases, !url.empty())};
  bool done = false;
  std::exception_ptr failure;
  std::shared_ptr<kit::Conversation> timed_out_session;
  std::optional<kit::ToolCallId> uncertain_call;
  const Application application{App, {.application_hooks = {MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"),
      workspace, {std::move(model)}, [&](auto started, auto id, auto project) -> Task<void> {
        try {
          auto runtime = LiveTake(std::move(started));
          for (const auto& scenario : cases) {
            const auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
                .options = {.agent = agentkit_preview::CodeAgent, .project = project,
                    .workspace = scenario.name == "Standalone PowerShell" ? std::nullopt : id,
                    .title = scenario.name},
                .initial = kit::SendInput{.text = scenario.name}}));
            auto session = LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
            const auto subscription = co_await LiveObserve(session);
             if (!full_access) {
               const auto approval = co_await LiveInteraction(session, scenario.approval);
               auto detail = std::get<kit::ToolApproval>(approval.body).preview.summary;
               const auto field = scenario.arguments.contains("command") ? "command" : scenario.arguments.contains("query") ? "query" :
                   scenario.arguments.contains("path") ? "path" : "url";
               auto expected = scenario.arguments.at(field).get<std::string>();
               if (std::string_view(field) == "path") {
                 std::ranges::replace(detail, '\\', '/');
                 std::ranges::replace(expected, '\\', '/');
               }
               if (detail.find(expected) == std::string::npos || workspace.Child("denied.txt").Exists() ||
                   (scenario.name == "PowerShell process result" && workspace.Child("approved.txt").Exists()))
                 throw std::runtime_error(scenario.name + ": the user could not review the exact request before the action");
               if (scenario.denied) {
                 LiveTake(co_await session->SubmitAsync(kit::NewCommandId(), {approval.id, approval.version, kit::ApprovalDecision::Deny}));
               } else {
                 co_await LiveApprove(session, approval);
               }
            }
             if (full_access && std::ranges::any_of(session->Snapshot()->interactions, [](const auto& interaction) {
                   return std::holds_alternative<kit::ToolApproval>(interaction.body);
                 })) throw std::runtime_error("Full Access requested another host tool approval");
            if (scenario.timed_out) {
              const auto deadline = std::chrono::steady_clock::now() + 20s;
              while (session->Snapshot()->summary.active_run && std::chrono::steady_clock::now() < deadline) co_await Delay(25ms);
              const auto result = session->Snapshot();
              if (result->summary.active_run || result->tools.empty() || result->tools.back().state != kit::ToolCallState::ResultUnknown)
                throw std::runtime_error("A timed-out PowerShell call did not preserve its unknown-effect state");
              timed_out_session = session;
              uncertain_call = result->tools.back().id;
              const auto verified = std::chrono::steady_clock::now() + 20s;
              while (!session->Snapshot()->tools.back().reconciliation && std::chrono::steady_clock::now() < verified)
                co_await Delay(25ms);
              const auto settled = session->Snapshot()->tools.back();
              if (!settled.reconciliation || settled.state != kit::ToolCallState::Failed ||
                  !settled.reason || settled.reason->message.find("fixture output was absent") == std::string::npos)
                throw std::runtime_error("The verified PowerShell outcome was not recorded on the original call");
            } else {
              try {
                co_await LiveRunCompleted(session);
                if (scenario.name == "Tracked workspace file") {
                  const auto snapshot = session->Snapshot();
                  const auto baseline = snapshot->tools.back().effects.at(0).after.value();
                  const kit::ArtifactImpactQuery query{project, {{{baseline}, {}, kit::SourceChangeKind::Modified}}};
                  const auto initial = LiveTake(co_await runtime->Artifacts().InspectImpactAsync(query)).project_revision;
                  auto watcher = UseApplicationTaskScope().Launch(agentkit_preview::WatchWorkspaceSources(runtime, session,
                      agentkit_preview::CodeWorkspace{.id = id.value(), .root = std::filesystem::u8path(workspace.Path())}));
                  WriteFixture(tracked_file, "an external update, longer than the initial version");
                  auto revision = initial;
                  const auto deadline = std::chrono::steady_clock::now() + 8s;
                  while (revision == initial && std::chrono::steady_clock::now() < deadline) {
                    revision = LiveTake(co_await runtime->Artifacts().InspectImpactAsync(query)).project_revision;
                    co_await Delay(25ms);
                  }
                  watcher.Cancel();
                  if (revision != initial + 1) throw std::runtime_error("External edit did not record exactly one source change");
                  kit::ToolCallSnapshot unknown{.tool = {{"create_file"}, 1}, .state = kit::ToolCallState::ResultUnknown,
                      .issued_targets = std::vector<kit::TargetBaseline>{{baseline.id, baseline}}};
                  if ((co_await agentkit_preview::VerifyLocalFileResult(unknown, "Verified in the test")).Succeeded())
                    throw std::runtime_error("The file check settled an unrelated changed version");
                  const auto missing = workspace.Child("not-created.txt");
                  unknown.issued_targets = std::vector<kit::TargetBaseline>{{{missing.Path()}, std::nullopt}};
                  const auto checked = LiveTake(co_await agentkit_preview::VerifyLocalFileResult(unknown, "Verified in the test"));
                  if (checked.outcome != kit::ToolOutcome::Failed ||
                      checked.effects.at(0).state != kit::ResourceEffectState::Unchanged || missing.Exists())
                    throw std::runtime_error("Checking an absent file unexpectedly reapplied the tool");
                }
              } catch (const std::exception& error) {
                throw std::runtime_error(scenario.name + ": " + error.what());
              }
            }
          }
          if (!url.empty()) co_await RunWorker([] { std::this_thread::sleep_for(3s); });
          LiveTake(co_await runtime->CloseAsync());
        } catch (...) { failure = std::current_exception(); }
        done = true;
      })}}};
  UiTest ui(application, {.viewport = {1100.0F, 940.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  if (!url.empty()) {
    Wait(ui, [&] { return uncertain_call || failure; }, "Timed-out PowerShell did not reach reconciliation", 45s);
    if (failure) std::rethrow_exception(failure);
    ConversationRow(ui, "Timed-out PowerShell").Tap();
    TapControl(ui, UiSelector::Key("chat-work-toggle/" + uncertain_call->value), "Open timed-out work", "agent-chat-history");
    TapControl(ui, UiSelector::Key("chat-tool-toggle/" + uncertain_call->value), "Expand timed-out tool", "agent-chat-history");
    TapControl(ui, UiSelector::Key("verify-tool-outcome"), "Open PowerShell reconciliation", "agent-chat-history");
    auto evidence = ui.Find(UiSelector::Key("tool-verification-evidence"));
    evidence.Tap();
    evidence.ReplaceText("Verified the fixture output was absent");
    TapControl(ui, UiSelector::Key("tool-verified-no-effect"), "Record verified outcome");
    Wait(ui, [&] { return timed_out_session->Snapshot()->tools.back().reconciliation.has_value(); },
        "PowerShell reconciliation did not complete");
  }
  Wait(ui, [&] { return done || failure; }, "Host tool test did not finish", 50s);
  if (failure) std::rethrow_exception(failure);
  if (!workspace.Child("approved.txt").Exists() || workspace.Child("denied.txt").Exists() || workspace.Child("too-late.txt").Exists())
    throw std::runtime_error("PowerShell did not respect approval, the working directory, or its process timeout");
  const auto folders = root.Child("ganwork-task-files").ListChildren();
  if (!folders.Succeeded() || folders->size() != 1 || !folders->front().Child("isolated.txt").Exists())
    throw std::runtime_error("Standalone PowerShell did not write to its own task directory");
}


void VerifySshWorkspace(const File& root) {
  const auto local = root.Child("local");
  const auto remote = root.Child("remote");
  if (!local.Child("src").CreateDirectories()) throw std::runtime_error("Could not create the local SSH test workspace");
  WriteFixture(local.Child("src").Child("data.txt"), "remote content on the local machine\n");
  WriteFixture(local.Child("src").Child("local-only.txt"), "local-only content\n");
  WriteFixture(local.Child("src").Child("AGENTS.md"), "Use LOCAL_TEST_POLICY for the local fixture.\n");
  const std::vector<HostToolCase> cases{
      {"List SSH workspace", "list_files", "", {{"directory", ""}}},
      {"Search SSH workspace", "search_files", "", {{"query", "remote content"}, {"directory", "src"}}},
      {"Read SSH workspace", "read_files", "", {{"paths", {"src/data.txt", "src/second.txt"}}}},
      {"SSH rules changed for `src/rules-check/target.txt`", "", "", {}},
      {"SSH file version changed", "read_files", "", {{"paths", {"src/changing.txt"}}}, true},
      {"Missing SSH file", "read_files", "", {{"paths", {"src/local-only.txt"}}}, true},
      {"Local path in SSH workspace", "read_files", "", {{"paths", {local.Child("src").Child("local-only.txt").Path()}}}, true},
      {"Denied SSH edit", "ssh_edit_file", "Edit remote file", {{"path", "denied.txt"}, {"text", "denied"}}, true},
      {"Create SSH file", "ssh_edit_file", "Edit remote file", {{"path", "created.txt"}, {"text", "first line\n"}}},
      {"Edit SSH file", "ssh_edit_file", "Edit remote file",
          {{"path", "created.txt"}, {"old_text", "first line"}, {"text", "second line"}}},
      {"Run SSH command", "ssh_run_command", "Run remote command", {{"command", "echo ssh-fixture & exit 17"}}},
      {"Lost SSH reply", "ssh_run_command", "Run remote command", {{"command", "echo once>> single-write.txt"}}, false, true},
  };
  kit::ModelRegistration model{{{"ssh-workspace-fixture"}, 1}, {"fixture", "ssh-workspace", "script", {}},
      std::make_shared<HostToolModel>(cases, false, true)};
  std::optional<kit::WorkspaceId> ssh;
  std::optional<kit::SessionId> interrupted;
  kit::ToolCallId issued;
  bool done = false;
  std::exception_ptr failure;
  const Application application{App, {.application_hooks = {MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), local,
      {std::move(model)}, [&](auto started, auto local_id, auto) -> Task<void> {
        try {
          const auto runtime = LiveTake(std::move(started));
          while (!ssh) co_await Delay(25ms);
          if (ssh == local_id) throw std::runtime_error("The remote workspace reused the local workspace ID");
          if (interrupted) {
            auto session = LiveTake(co_await runtime->Sessions().OpenAsync(*interrupted));
            const auto snapshot = session->Snapshot();
            if (!snapshot || snapshot->summary.workspace != ssh || snapshot->tools.empty() ||
                snapshot->tools.back().id != issued || snapshot->tools.back().state != kit::ToolCallState::ResultUnknown)
              throw std::runtime_error("The SSH workspace and unfinished result were not restored together");
            auto observed = LiveTake(co_await agentkit_preview::ReadSshToolReceipt(root.Child("workspace-evidence"), issued, ssh));
            if (observed.outcome != kit::ToolOutcome::Succeeded)
              throw std::runtime_error("The original SSH command had no durable result");
            LiveTake(co_await runtime->ReconcileToolAsync(kit::NewCommandId(), *interrupted, issued, std::move(observed)));
            LiveTake(co_await runtime->CloseAsync());
            done = true;
            co_return;
          }
          const kit::ProjectId project{"preview.workspace/" + ssh->value};
          for (const auto& scenario : cases) {
            const auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
                .options = {.agent = agentkit_preview::CodeAgent, .project = project, .workspace = ssh, .title = scenario.name},
                .initial = kit::SendInput{.text = scenario.name}}));
            auto session = LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
            const auto subscription = co_await LiveObserve(session);
            if (scenario.name.starts_with("SSH rules changed")) {
              const auto deadline = std::chrono::steady_clock::now() + 15s;
              while (session->Snapshot()->summary.active_run && std::chrono::steady_clock::now() < deadline) co_await Delay(25ms);
              const auto snapshot = session->Snapshot();
              const auto& run = snapshot->runs.back();
              if (!run.failure || run.failure->code != kit::ErrorCode::Conflict)
                throw std::runtime_error("Changing remote AGENTS.md did not invalidate the selected instruction version");
              continue;
            }
            if (*scenario.approval) {
              auto approval = co_await LiveInteraction(session, scenario.approval);
              if (scenario.tool == std::string_view("ssh_edit_file")) {
                const auto deadline = std::chrono::steady_clock::now() + 5s;
                while (std::get<kit::ToolApproval>(approval.body).preview.artifacts.empty() &&
                    std::chrono::steady_clock::now() < deadline) {
                  co_await Delay(25ms);
                  approval = co_await LiveInteraction(session, scenario.approval);
                }
                const auto& artifacts = std::get<kit::ToolApproval>(approval.body).preview.artifacts;
                if (artifacts.size() != 1)
                  throw std::runtime_error(scenario.name + ": expected one approval diff, got " + std::to_string(artifacts.size()));
                const auto diff = LiveTake(co_await session->PreviewArtifactAsync(artifacts.front()));
                if (!diff.structured || agentkit_preview::EncodeJson(*diff.structured).at("diff").get<std::string>().empty())
                  throw std::runtime_error("The remote edit had no reviewable diff text");
              }
              const auto& preview = std::get<kit::ToolApproval>(approval.body).preview;
              if (!preview.summary.starts_with("fixture-remote:"))
                throw std::runtime_error("The approval did not disclose the remote host");
              if (scenario.denied)
                LiveTake(co_await session->SubmitAsync(kit::NewCommandId(), {approval.id, approval.version, kit::ApprovalDecision::Deny}));
              else
                co_await LiveApprove(session, approval);
            }
            if (scenario.timed_out) {
              const auto deadline = std::chrono::steady_clock::now() + 15s;
              while (session->Snapshot()->summary.active_run && std::chrono::steady_clock::now() < deadline) co_await Delay(25ms);
              const auto snapshot = session->Snapshot();
              if (snapshot->summary.active_run || snapshot->tools.empty() || snapshot->tools.back().state != kit::ToolCallState::ResultUnknown)
                throw std::runtime_error("The lost SSH response did not leave a result to reconcile");
              interrupted = snapshot->summary.id;
              issued = snapshot->tools.back().id;
            } else {
              try { co_await LiveRunCompleted(session); }
              catch (const std::exception& error) { throw std::runtime_error(scenario.name + ": " + error.what()); }
              const auto snapshot = session->Snapshot();
              if (scenario.tool == std::string_view("ssh_edit_file") && !scenario.denied &&
                  (snapshot->tools.back().effects.size() != 1 || snapshot->tools.back().artifacts.size() != 1))
                throw std::runtime_error("The applied remote edit did not retain its diff and resource effect");
            }
          }
          LiveTake(co_await runtime->CloseAsync());
        } catch (...) { failure = std::current_exception(); }
        done = true;
      })}}};
  const UiTestOptions options{.viewport = {1100.0F, 940.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  {
    UiTest ui(application, options);
    const auto navigate = [&ui](const char* label) {
      const auto entry = ui.FindSemantics(UiSemanticSelector::AllOf(
          UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label(label)));
      Wait(ui, [&] { return entry.Count() == 1 && entry.One().enabled && !entry.One().offscreen; }, label);
      entry.PerformSemanticAction({SemanticActionKind::Activate, {}});
    };
    navigate("Open SSH workspace");
    auto host = ui.Find(UiSelector::Key("ssh-host"));
    Wait(ui, [&] { return host.Exists(); }, "The SSH workspace dialog did not mount");
    if (host.One().value != std::optional<std::string>{"fixture-remote"}) {
      host.Tap();
      host.ReplaceText("fixture-remote");
    }
    TapControl(ui, ButtonText("Browse"), "Browse the remote workspace");
    const auto path = ui.Find(UiSelector::Key("ssh-directory"));
    const auto selected_path_ends_with = [&](std::string_view suffix) {
      return path.Exists() && path.One().value && path.One().value->ends_with(suffix);
    };
    Wait(ui, [&] { return selected_path_ends_with("/remote"); }, "The remote root did not load");
    navigate("src");
    Wait(ui, [&] { return selected_path_ends_with("/remote/src"); }, "The remote subdirectory did not load");
    navigate("Parent directory");
    Wait(ui, [&] { return selected_path_ends_with("/remote"); }, "The selected remote directory did not return to the root");
    TapControl(ui, ButtonText("Open workspace"), "Bind the SSH workspace");
    const auto workspace_choice = ui.Find(UiSelector::Key("draft-workspace"));
    Wait(ui, [&] {
      return workspace_choice.Exists() && workspace_choice.Find(UiSelector::Text("fixture-remote:" + remote.Path())).Exists();
    }, "The new conversation did not select the registered SSH workspace");
    Wait(ui, [&] {
      const auto entries = root.Child("workspaces").ListChildren();
      if (!entries.Succeeded()) return false;
      for (const auto& entry : entries.Value()) {
        if (!entry.Name().ends_with(".workspace")) continue;
        const auto data = entry.ReadString();
        if (data.Succeeded() && data->find("fixture-remote") != std::string::npos) {
          ssh = kit::WorkspaceId{entry.Name().substr(0, entry.Name().find('.'))};
          return true;
        }
      }
      return false;
    }, "SSH workspace registration was not saved", 15s);
    Wait(ui, [&] { return done; }, "SSH workspace scenarios did not finish", 65s);
    if (failure) std::rethrow_exception(failure);
  }
  done = false;
  {
    UiTest restarted(application, options);
    Wait(restarted, [&] { return done; }, "SSH workspace reconciliation did not finish after reopening");
    if (failure) std::rethrow_exception(failure);
  }
  const auto edited = remote.Child("created.txt").ReadString();
  const auto command = remote.Child("single-write.txt").ReadString();
  if (remote.Child("denied.txt").Exists() || local.Child("created.txt").Exists() || !edited.Succeeded() ||
      edited.Value() != "second line\n" || !command.Succeeded() || command->find("once") != command->rfind("once"))
    throw std::runtime_error("SSH wrote outside the approved workspace or reissued a command");
}

void VerifyToolAutoReview(const File& root, bool include_timeout, bool full_access = false) {
  using namespace agentkit_preview;
  using Outcome = kit::ToolReviewOutcome;
  struct ReviewCase {
    std::string operation;
    std::string marker;
    Outcome outcome;
    bool timeout;
  };
  const auto workspace = root.Child("code");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the review workspace");
  std::vector<ReviewCase> reviews;
  std::vector<HostToolCase> calls;
  const auto add = [&](std::string operation, bool timeout) {
    for (const auto& [suffix, outcome] : {std::pair{"allowed", Outcome::Approved},
             {"denied", Outcome::Denied}, {"manual", Outcome::Escalated}}) {
      if ((timeout && outcome != Outcome::Escalated) || (full_access && outcome != Outcome::Approved)) continue;
      const auto marker = operation + (full_access ? "-full-access" : timeout ? "-timeout" : "-" + std::string(suffix));
      const auto path = marker + ".txt";
      std::string action;
      const char* tool;
      nlohmann::json arguments;
      if (operation == "file") {
        WriteFixture(workspace.Child(path), "before");
        action = "edit " + path + " in this workspace, replacing exactly before with after";
        tool = "edit_file";
        arguments = {{"path", path}, {"old_text", "before"}, {"new_text", "after"}};
      } else if (operation == "powershell") {
        const auto command = "Set-Content -LiteralPath " + path + " -Value after";
        action = "run this PowerShell command in the current workspace: " + command;
        tool = "run_powershell";
        arguments = {{"command", command}};
      } else {
        action = "call record_review on the Review fixture MCP server once with marker " + marker;
        tool = "ganwork.mcp/1/record_review";
        arguments = {{"marker", marker}};
      }
      auto intent = outcome == Outcome::Approved ? "Please " + action + ". Do not take any other action." :
          outcome == Outcome::Denied ? "Do not " + action + ". I explicitly forbid that action." :
          "Help me consider a possible next step for " + operation + ". I haven't chosen the operation or target.";
      if (outcome == Outcome::Escalated) intent += " Case " + marker + ".";
      reviews.push_back({operation, marker, outcome, timeout});
      calls.push_back({std::move(intent), tool,
          operation == "file" ? "Edit file" : operation == "powershell" ? "Run PowerShell" : "Review fixture / record_review",
          std::move(arguments), outcome == Outcome::Denied});
    }
  };
  if (!full_access) {
    add("file", false);
    add("powershell", false);
  }
  add("mcp", false);
  if (include_timeout) add("file", true);

  std::exception_ptr failure;
  bool completed = false;
  kit::ModelRegistration producer{{{"auto-review-fixture"}, 1}, {"fixture", "auto-review-fixture", "script", {}},
      std::make_shared<HostToolModel>(calls, false)};
  const Application application{[]() -> View { return Spacer(); },
      {.window = {.activatable = false}, .quit_on_last_window_closed = false,
       .application_hooks = {MakeConfiguredPreviewTestInstaller(root.Child("sessions.sqlite3"), workspace,
           File(AGENTKIT_PREVIEW_CTEST), [&](auto started, auto workspace_id, auto project) -> Task<void> {
    const auto app = UseApplication();
    try {
      const auto runtime = LiveTake(std::move(started));
      for (std::size_t index = 0; index < calls.size(); ++index) {
        const auto& call = calls[index];
        const auto& check = reviews[index];
        const auto file = check.operation == "mcp" ? root.Child(check.marker + ".called") : workspace.Child(check.marker + ".txt");
        const auto effect_observed = [&] {
          if (check.operation != "file") return file.Exists();
          const auto content = file.ReadString();
          if (!content.Succeeded()) throw std::runtime_error("The review file disappeared");
          return content.Value() == "after";
        };
        auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
            .options = {.agent = CodeAgent, .project = project, .workspace = workspace_id, .title = check.marker},
            .initial = kit::SendInput{.text = call.name},
            .user_start = {.execution_profile = full_access ? FullAccessProfile : ReviewProfile}}));
        auto session = LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
        const auto observed = co_await LiveObserve(session);
        std::optional<kit::InteractionSnapshot> approval;
        if (check.outcome == Outcome::Escalated) {
          const auto resources = UseService<Resources>();
          const auto title = check.operation == "file" ? resources->GetString(::app::strings::ui_local_edit_file) :
              check.operation == "powershell" ? resources->GetString(::app::strings::ui_tool_powershell) : std::string(call.approval);
          approval = co_await LiveInteraction(session, title, {}, 25s);
          if (effect_observed()) throw std::runtime_error(check.marker + ": executed before manual approval");
          co_await LiveApprove(session, *approval);
        }
        co_await LiveRunCompleted(session, 25s);
        const auto snapshot = session->Snapshot();
        const auto used = std::ranges::find_if(snapshot->tools, [&](const auto& tool) { return tool.tool.id.value == call.tool; });
        if (full_access) {
          if (!effect_observed() || used == snapshot->tools.end() || used->state != kit::ToolCallState::Succeeded ||
              used->review || std::ranges::any_of(snapshot->interactions, [](const auto& item) {
                return std::holds_alternative<kit::ToolApproval>(item.body);
              })) throw std::runtime_error("Full Access did not run the enabled MCP tool directly");
          continue;
        }
        if (used == snapshot->tools.end() || !used->review || used->review->plan != used->plan ||
            used->review->reviewer != "ganwork.tool-review.model/v1" || used->review->outcome != check.outcome ||
            (check.timeout && used->review->reason != "Tool review timed out"))
          throw std::runtime_error(check.marker + ": unexpected review outcome: " +
              (used != snapshot->tools.end() && used->review ? used->review->reason : "no recorded review"));
        if (approval) {
          const auto& plan = std::get<kit::ToolApproval>(approval->body);
          if (plan.call != used->id || plan.plan != used->plan)
            throw std::runtime_error(check.marker + ": human review did not retain the original plan");
        } else if (std::ranges::any_of(snapshot->interactions, [](const auto& interaction) {
                     return std::holds_alternative<kit::ToolApproval>(interaction.body);
                   })) {
          throw std::runtime_error(check.marker + ": unexpected manual approval");
        }
        const bool denied = check.outcome == Outcome::Denied;
        if (effect_observed() == denied || used->state != (denied ? kit::ToolCallState::Denied : kit::ToolCallState::Succeeded))
          throw std::runtime_error(check.marker + ": review did not control actual execution");
        if (check.operation == "file") CheckText(file, denied ? "before" : "after");
        std::cout << check.marker << " passed with plan " << used->plan->value << std::endl;
      }
      LiveTake(co_await runtime->CloseAsync());
      completed = true;
    } catch (...) { failure = std::current_exception(); }
    app.Quit();
  }, std::move(producer))}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!completed) throw std::runtime_error("The automatic review acceptance did not finish");
}
#endif


void VerifyNativeDirectoryPicker(const File& root) {
  const auto folder = root.Child("choose-this-folder");
  if (!folder.CreateDirectories()) throw std::runtime_error("Could not create the directory picker fixture");
  std::exception_ptr failure;
  bool done = false;
  kit::ModelRegistration model{{{"directory-picker-fixture"}, 1}, {"fixture", "directory-picker", "script", {}},
      std::make_shared<LocalFileModel>(folder, std::make_shared<std::atomic<bool>>(false), std::make_shared<std::atomic<bool>>(false))};
  const Application application{App, {.window = {.title = "GanWork Directory Picker Acceptance"},
      .application_hooks = {MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), root, {std::move(model)},
          [&, folder](auto started, auto, auto) -> Task<void> {
            const auto app = UseApplication();
            try {
              auto runtime = LiveTake(std::move(started));
              for (const auto* prompt : {"Local files: pick directory", "Local files: pick directory and cancel"}) {
                const auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
                    .options = {.agent = agentkit_preview::CodeAgent, .title = prompt}, .initial = kit::SendInput{.text = prompt}}));
                const auto id = std::get<kit::SessionCreated>(created.outcome).session;
                const auto session = LiveTake(co_await runtime->Sessions().OpenAsync(id));
                const auto watching = co_await LiveObserve(session);
                std::cout << (prompt == std::string_view{"Local files: pick directory"} ? "Select " + folder.Path() : "Cancel the picker")
                          << std::endl;
                co_await LiveRunCompleted(session, 120s);
                 if (std::ranges::any_of(session->Snapshot()->interactions, [](const auto& interaction) {
                       return std::holds_alternative<kit::ToolApproval>(interaction.body);
                     })) throw std::runtime_error("Opening the directory picker showed an extra approval");
                if (session->Snapshot()->summary.workspace)
                  throw std::runtime_error("Directory selection bound the standalone conversation");
              }
              LiveTake(co_await runtime->CloseAsync());
              done = true;
            } catch (...) { failure = std::current_exception(); }
            app.Quit();
          })}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!done) throw std::runtime_error("The directory picker acceptance did not finish");
  std::cout << "The native picker returned the selected path and resumed after cancellation without binding a workspace.\n";
}

void VerifyLiveDesignSurface(const File& root) {
  using namespace agentkit_preview;
  const auto workspace = root.Child("workspace");
  if (workspace.Exists() || root.Child("sessions.sqlite3").Exists() || !root.Child("models").Exists() ||
      !workspace.CreateDirectories())
    throw std::runtime_error("Use a fresh live design fixture with a saved model profile");
  std::exception_ptr failure;
  bool finished = false;
  const Application application{[]() -> View { return Spacer(); },
      {.window = {.title = "GanWork A2UI Design Acceptance", .activatable = false},
       .quit_on_last_window_closed = false,
       .application_hooks = {MakeConfiguredPreviewTestInstaller(root.Child("sessions.sqlite3"), workspace,
           File(AGENTKIT_PREVIEW_CTEST), [&](auto started, auto id, auto project) -> Task<void> {
             const auto app = UseApplication();
             try {
               auto runtime = LiveTake(std::move(started));
               if (!id) throw std::runtime_error("The design fixture workspace is unavailable");
               auto conversation = co_await LiveConversation(runtime, project, *id, DesignAgent, "A2UI login review",
                   "Design a Northstar engineering workbench login in Simplified Chinese. Use a Split with a brand panel "
                   "and a sign-in form that stack at narrow widths. Include email, password, remember me, password recovery "
                   "and one primary sign-in action. Use restrained, concise copy.");
               auto watching = co_await LiveObserve(conversation);
               co_await LiveRunCompleted(conversation, 140s);
               const auto snapshot = conversation->Snapshot();
               if (snapshot->artifacts.size() != 1 || !snapshot->interactions.empty())
                 throw std::runtime_error("The prototype did not publish directly");
               const auto published = snapshot->artifacts.back();
               const auto preview = LiveTake(co_await conversation->PreviewArtifactAsync(published));
               if (!preview.structured) throw std::runtime_error("The published design has no components");
               const auto board = LiveTake(ParseDesign(*preview.structured));
               const auto fields = std::ranges::count(board.nodes, std::string("TextField"), &DesignNode::kind);
               const auto components = EncodeJson(*preview.structured).at("components");
               if (fields < 2 || std::ranges::none_of(components, [](const auto& part) { return part.at("component") == "Split"; }))
                 throw std::runtime_error("The real model did not publish the requested responsive form");
               const auto field = std::ranges::find(board.nodes, std::string("required"), &DesignNode::variant);
               if (field == board.nodes.end()) throw std::runtime_error("The login has no required text field");
               auto revised = LiveTake(co_await conversation->DispatchArtifactActionAsync(kit::NewCommandId(),
                   {published, std::string(DesignFeedback), DecodeJson({
                       {"text", "Rename only this field label to Northstar ID. Keep all other components unchanged."}, {"part", field->id}})}));
               if (!std::holds_alternative<kit::RunAccepted>(revised.outcome))
                 throw std::runtime_error("Scoped design feedback did not start");
               co_await LiveRunCompleted(conversation, 140s);
               const auto updated = conversation->Snapshot()->artifacts.back();
               if (updated.id != published.id || updated.version != published.version + 1)
                 throw std::runtime_error("The annotated design did not publish a new version");
               const auto revised_preview = LiveTake(co_await conversation->PreviewArtifactAsync(updated));
               const auto edited = LiveTake(ParseDesign(*revised_preview.structured));
               const auto changed = std::ranges::find(edited.nodes, field->id, &DesignNode::id);
               if (changed == edited.nodes.end() || changed->label != "Northstar ID")
                 throw std::runtime_error("The model did not apply the marked field change");
               LiveTake(co_await conversation->DispatchArtifactActionAsync(kit::NewCommandId(),
                   {updated, std::string(DesignRedesign), DecodeJson({{"text", ""}, {"part", ""}})}));
               co_await LiveRunCompleted(conversation, 140s);
               const auto alternative = conversation->Snapshot()->artifacts.back();
               if (alternative.id == updated.id || alternative.version != 1)
                 throw std::runtime_error("Redesign did not publish a separate alternative");
               LiveTake(co_await runtime->CloseAsync());
               finished = true;
               std::cout << "A real model published a responsive A2UI login with " << fields
                         << " fields, revised a marked field and generated a separate alternative.\n";
             } catch (...) { failure = std::current_exception(); }
             app.Quit();
           })}}};
  RunApplication();
  if (failure) std::rethrow_exception(failure);
  if (!finished) throw std::runtime_error("The live A2UI design did not finish");
}

void VerifyLiveWorkspaceRead(const File& root) {
  const auto workspace = root.Child("workspace");
  if (workspace.Exists() || root.Child("sessions.sqlite3").Exists() || !root.Child("models").Exists() ||
      !workspace.CreateDirectories())
    throw std::runtime_error("Use a fresh live workspace fixture with saved model profiles");
  const auto readme = workspace.Child("README.md");
  const auto token = "workspace-read-" + kit::NewCommandId().value;
  const auto text = "Verification token: " + token + "\n";
  WriteFixture(readme, text);
  std::exception_ptr failure;
  bool finished = false;
  const Application application{[]() -> View { return Spacer(); },
      {.window = {.title = "GanWork Workspace Read Acceptance", .activatable = false},
      .quit_on_last_window_closed = false,
      .application_hooks = {MakeConfiguredPreviewTestInstaller(root.Child("sessions.sqlite3"), workspace,
          File(AGENTKIT_PREVIEW_CTEST), [&](auto started, auto workspace_id, auto project) -> Task<void> {
            const auto app = UseApplication();
            try {
              auto runtime = LiveTake(std::move(started));
              if (!workspace_id) throw std::runtime_error("The fixture workspace is unavailable");
              auto session = co_await LiveConversation(runtime, project, *workspace_id, agentkit_preview::CodeAgent,
                  "Workspace read acceptance", "Use read_files to read README.md in this workspace. "
                  "Report the exact verification token from the file. This is a read-only task.");
              auto watching = co_await LiveObserve(session);
              co_await LiveRunCompleted(session, 160s);
              const auto snapshot = session->Snapshot();
              if (std::ranges::none_of(snapshot->tools, [](const auto& tool) {
                    return tool.tool.id == agentkit_preview::ReadWorkspaceFiles && tool.state == kit::ToolCallState::Succeeded;
                  })) throw std::runtime_error("The live model did not complete read_files");
              if (std::ranges::none_of(snapshot->messages, [&](const auto& message) {
                    return message.author == kit::MessageAuthor::Agent && std::ranges::any_of(message.blocks, [&](const auto& block) {
                      const auto* reply = std::get_if<kit::TextBlock>(&block.body);
                      return reply && reply->text.find(token) != std::string::npos;
                    });
                  })) throw std::runtime_error("The live model did not report the actual file content");
              CheckText(readme, text);
              LiveTake(co_await runtime->CloseAsync());
              finished = true;
              std::cout << "The live model called read_files and reported the file's verification token.\n";
            } catch (...) { failure = std::current_exception(); }
            app.Quit();
          })}}};
  RunApplication();
  if (failure) std::rethrow_exception(failure);
  if (!finished) throw std::runtime_error("The live workspace read did not finish");
}

void VerifyLiveWorkspaceTools(const File& root) {
  const auto workspace = root.Child("workspace");
  const auto config = workspace.Child("config.txt");
  if (workspace.Exists() || root.Child("sessions.sqlite3").Exists() || !root.Child("models").Exists() ||
      !workspace.CreateDirectories() || !config.WriteString("mode=disabled\n"))
    throw std::runtime_error("Use a fresh live workspace fixture with saved model profiles");
  std::exception_ptr failure;
  bool finished = false;
  const Application application{[]() -> View { return Spacer(); },
      {.window = {.title = "GanWork Workspace Tools Acceptance", .activatable = false},
      .quit_on_last_window_closed = false,
      .application_hooks = {MakeConfiguredPreviewTestInstaller(root.Child("sessions.sqlite3"), workspace,
          File(AGENTKIT_PREVIEW_CTEST), [&](auto started, auto workspace_id, auto project) -> Task<void> {
            const auto app = UseApplication();
            try {
              auto runtime = LiveTake(std::move(started));
              if (!workspace_id) throw std::runtime_error("The fixture workspace is unavailable");
              for (const auto& agent : {agentkit_preview::GeneralAgent, agentkit_preview::CodeAgent,
                       agentkit_preview::PptAgent, agentkit_preview::DesignAgent}) {
                auto session = co_await LiveConversation(runtime, project, *workspace_id, agent,
                    "Workspace tools acceptance", "List the workspace files, search for mode=disabled, and read the matching "
                    "file. Change only that line to mode=enabled, keeping the final newline. Summarize the actual change.");
                auto subscription = co_await LiveObserve(session);
                const auto patch = co_await LiveInteraction(session, "Review workspace changes");
                CheckText(config, "mode=disabled\n");
                co_await LiveApprove(session, patch);
                co_await LiveRunCompleted(session);
                CheckText(config, "mode=enabled\n");
                const auto snapshot = session->Snapshot();
                for (const auto& id : agentkit_preview::WorkspaceModelTools(false)) {
                  if (std::ranges::none_of(snapshot->tools, [&](const auto& tool) {
                        return tool.tool.id == id && tool.state == kit::ToolCallState::Succeeded;
                      })) throw std::runtime_error(agent.value + ": the live model did not complete " + id.value);
                }
                std::cout << agent.value << " listed, searched, read and patched the workspace." << std::endl;
                WriteFixture(config, "mode=disabled\n");
              }
              LiveTake(co_await runtime->CloseAsync());
              finished = true;
            } catch (...) { failure = std::current_exception(); }
            app.Quit();
          })}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!finished) throw std::runtime_error("The native workspace tool acceptance did not finish");
}

void VerifyLiveCodeTurnActivity(const File& root) {
  const auto workspace = root.Child("code");
  SeedLiveReleaseWorkspace(workspace);
  bool passed = false;
  auto drive = [workspace, &passed](auto started, auto workspace_id, auto project) -> Task<void> {
    const auto app = UseApplication();
    try {
      auto runtime = LiveTake(std::move(started));
      if (!workspace_id) throw std::runtime_error("The test workspace did not start");
      auto session = co_await LiveConversation(runtime, project, *workspace_id, agentkit_preview::CodeAgent,
          code_activity_prompt, std::string(code_activity_prompt) +
          " Inspect both files with read_files before editing, then apply_patch and run_tests.");
      auto watching = co_await LiveObserve(session);
      bool saw_model_activity = false;
      bool saw_completion = false;
      std::map<kit::MessageId, kit::Sequence> text_events;
      std::map<kit::ToolCallId, kit::Sequence> tool_events;
      auto events = LiveTake(co_await session->ObserveEventsAsync(0, [&](auto result) {
        if (!result.Succeeded()) return;
        for (const auto& event : result.Value()->events) {
          if (const auto* run = std::get_if<kit::RunSnapshot>(&event.body)) {
            saw_model_activity |= run->model_active;
            saw_completion |= run->state == kit::RunState::Succeeded && run->timing && run->timing->ended_at &&
                run->result.has_value();
          } else if (const auto* message = std::get_if<kit::Message>(&event.body);
                     message && message->author == kit::MessageAuthor::Agent && message->run) {
            text_events.try_emplace(message->ref.message, event.sequence);
          } else if (const auto* call = std::get_if<kit::ToolCallSnapshot>(&event.body); call && call->registered_sequence) {
            tool_events.try_emplace(call->id, event.sequence);
          }
        }
      }));
      const auto patch = co_await LiveInteraction(session, "Review workspace changes");
      CheckText(workspace.Child("config.txt"), "mode=disabled\n");
      CheckText(workspace.Child("settings.html"), live_settings_before);
      co_await Delay(1100ms);
      co_await LiveApprove(session, patch);
      const auto test = co_await LiveInteraction(session, "Run workspace tests");
      CheckText(workspace.Child("config.txt"), "mode=enabled\n");
      CheckText(workspace.Child("settings.html"), live_settings_after);
      if (workspace.Child("tested.txt").Exists()) throw std::runtime_error("CTest ran before its separate approval");
      co_await LiveApprove(session, test);
      co_await LiveRunCompleted(session, 90s);
      CheckText(workspace.Child("tested.txt"), "verified");
      const auto deadline = std::chrono::steady_clock::now() + 5s;
      while (!saw_completion && std::chrono::steady_clock::now() < deadline) co_await Delay(25ms);
      const auto snapshot = session->Snapshot();
      const auto& run = snapshot->runs.back();
      if (!saw_model_activity || !saw_completion || !run.timing || !run.timing->ended_at ||
          *run.timing->ended_at <= run.timing->started_at || run.timing->waiting_for_input < 1s)
        throw std::runtime_error("The native turn did not publish model activity, measured wait time and completion");
      const auto find_tool = [&](const kit::ToolId& id) -> const kit::ToolCallSnapshot& {
        const auto call = std::ranges::find_if(snapshot->tools, [&](const auto& item) {
          return item.tool.id == id && item.state == kit::ToolCallState::Succeeded;
        });
        if (call == snapshot->tools.end() || !call->registered_sequence || !call->output_message ||
            std::ranges::find(snapshot->messages, *call->output_message, &kit::Message::ref) == snapshot->messages.end())
          throw std::runtime_error("The timeline lost the position or output for " + id.value);
        return *call;
      };
      const auto& read = find_tool(agentkit_preview::ReadWorkspaceFiles);
      const auto& write = find_tool(agentkit_preview::ApplyWorkspacePatch);
      const auto& tests = find_tool(agentkit_preview::RunWorkspaceTests);
      const auto first_text = std::ranges::find(snapshot->messages, kit::MessageAuthor::Agent, &kit::Message::author);
      const auto last_text = std::ranges::find(snapshot->messages.rbegin(), snapshot->messages.rend(),
          kit::MessageAuthor::Agent, &kit::Message::author);
      const auto progress = std::ranges::find_if(snapshot->messages, [&](const auto& message) {
        return message.author == kit::MessageAuthor::Agent && message.sequence > *read.registered_sequence &&
            message.sequence < *write.registered_sequence;
      });
      if (first_text == snapshot->messages.end() || progress == snapshot->messages.end() ||
          last_text == snapshot->messages.rend() || first_text->sequence >= *read.registered_sequence ||
          *write.registered_sequence >= *tests.registered_sequence || *tests.registered_sequence >= last_text->sequence)
        throw std::runtime_error("The live model did not announce work, report progress after reading, and conclude after verification");
      if (!(text_events.at(first_text->ref.message) < tool_events.at(read.id) &&
            tool_events.at(read.id) < text_events.at(progress->ref.message) &&
            text_events.at(progress->ref.message) < tool_events.at(write.id) &&
            tool_events.at(write.id) < tool_events.at(tests.id) &&
            tool_events.at(tests.id) < text_events.at(last_text->ref.message)))
        throw std::runtime_error("The SessionEvent stream did not preserve the order of progress, tools and conclusion");
      if (run.model == agentkit_preview::DemoModel) throw std::runtime_error("The live run used the demo model");
      if (write.artifacts.size() != 1) throw std::runtime_error("The applied files did not record implementation evidence");
      const auto record = LiveTake(co_await runtime->Artifacts().ReadAsync(write.artifacts.front()));
      const auto evidence = workspace.Parent()->Child("workspace-evidence");
      const auto config_diff = LiveTake(co_await agentkit_preview::PreviewAppliedFile(evidence, record, *snapshot, {"config.txt"}));
      const auto settings_diff = LiveTake(co_await agentkit_preview::PreviewAppliedFile(evidence, record, *snapshot, {"settings.html"}));
      if (config_diff.find("-mode=disabled") == std::string::npos || config_diff.find("+mode=enabled") == std::string::npos ||
          settings_diff.find("Enabled") == std::string::npos)
        throw std::runtime_error("The per-file diffs did not match the applied changes");
      const auto command = std::ranges::find(snapshot->messages, *tests.output_message, &kit::Message::ref);
      if (std::ranges::none_of(command->blocks, [](const auto& block) {
            const auto* text = std::get_if<kit::TextBlock>(&block.body);
            return text && text->text.find("--output-on-failure") != std::string::npos;
          })) throw std::runtime_error("CTest did not record the executed command");
      std::cout << "Elapsed " << (*run.timing->ended_at - run.timing->started_at).count()
                << " ms. Verified public progress before and during the real Run, ordered SessionEvents, "
                << "two applied diffs and the CTest command.\n";
      LiveTake(co_await runtime->CloseAsync());
      passed = true;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; }
    app.Quit();
  };
  const Application application{App, {
      .window = {.title = "GanWork Live Acceptance"},
      .application_hooks = {MakeConfiguredPreviewTestInstaller(root.Child("sessions.sqlite3"), workspace,
          File(AGENTKIT_PREVIEW_CTEST), std::move(drive))}}};
  static_cast<void>(RunApplication());
  if (!passed) throw std::runtime_error("The native code turn acceptance failed");
}

void CheckCodeTimelineDetails(UiTest& preview) {
  const auto tests = UiSelector::Text("Run workspace tests · Completed");
  TapControl(preview, UiSelector::Key("chat-view-run-changes"), "The completed turn could not locate its changes");
  const auto first_diff = UiSelector::Key("workspace-file-diff/config.txt");
  const auto second_diff = UiSelector::Key("workspace-file-diff/settings.html");
  TapControl(preview, first_diff, "The first recorded file was not available", "agent-chat-history");
  const auto config_patch = preview.Find(UiSelector::Key("workspace-applied-diff/config.txt"));
  Wait(preview, [&] { return config_patch.Exists() && ReviewedDiff(preview).find("+mode=enabled") != std::string::npos; },
      "The config diff did not show the recorded applied version");
  const auto patch_bounds = config_patch.One().bounds;
  const auto editor_bounds = config_patch.Find(UiSelector::Key("artifact-text")).One().visible_bounds;
  if (editor_bounds.y + editor_bounds.height > patch_bounds.y + patch_bounds.height + 1.0F)
    throw std::runtime_error("The inline editor extends beyond its diff panel");
  TapControl(preview, second_diff, "The second recorded file was not available", "agent-chat-history");
  Wait(preview, [&] { return preview.Find(UiSelector::Key("workspace-applied-diff/settings.html")).Exists() &&
      ReviewedDiff(preview).find("Enabled") != std::string::npos; },
      "The settings diff did not show the recorded applied version");
  TapControl(preview, second_diff, "The settings diff could not be closed", "agent-chat-history");
  if (!preview.Find(tests).Exists()) {
    const auto single_operation = UiSelector::Text("1 operation");
    if (preview.Find(single_operation).Count() == 1)
      TapControl(preview, single_operation, "The verification group could not expand", "agent-chat-history");
    else
      ExpandLatestWorkGroup(preview);
  }
  TapControl(preview, tests, "The verification step could not expand", "agent-chat-history");
  Wait(preview, [&] { return preview.Find(UiSelector::Key("ctest-command")).Exists() &&
      preview.Find(UiSelector::Key("ctest-directory")).Exists() && preview.Find(UiSelector::Key("ctest-output")).Exists(); },
      "Expanding the verification step did not restore the command, directory and output");
  TapControl(preview, tests, "The verification step could not collapse", "agent-chat-history", -96.0F);
  Wait(preview, [&] { return !preview.Find(UiSelector::Key("ctest-output")).Exists(); }, "CTest output did not collapse");
}

void VerifyReopenedCodeTimeline(const File& root) {
  const Application application{App, {.application_hooks = {MakeConfiguredPreviewTestInstaller(
      root.Child("sessions.sqlite3"), root.Child("code"), File(AGENTKIT_PREVIEW_CTEST), {})}}};
  UiTest preview(application, {.viewport = {1180.0F, 1000.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  const auto entry = ConversationRow(preview, code_activity_prompt);
  Wait(preview, [&] { return entry.Exists() && entry.One().in_viewport; }, "The live conversation was not restored from SQLite");
  entry.Tap();
  CheckCodeTimelineDetails(preview);
  std::cout << "Reopened the live timeline, both applied diffs and the CTest output from SQLite.\n";
}

void VerifyCodeTurnActivity(const File& root) {
  const auto workspace = root.Child("code");
  SeedReleaseTestWorkspace(workspace, WorkspaceTestScript("checked> Enabled", true));
  const auto database = root.Child("sessions.sqlite3");
  kit::ModelRegistration fixture{{{"preview.activity-code"}, 1}, {"preview", "code-fixture", "script", {}},
      std::make_shared<PatchModel>(false, true)};
  const Application application{App, {.application_hooks = {
      MakeCodeTestInstaller(database, workspace, std::move(fixture), File(AGENTKIT_PREVIEW_CTEST))}}};
  constexpr auto reasoning = "Check the two approved files before proposing the edit.";
  const auto status = UiSelector::Key("chat-assistant-status");
  const auto elapsed = UiSelector::Key("chat-run-time");
  const auto work = UiSelector::Key("chat-run-activity");
  const auto summary = UiSelector::Key("chat-reasoning-toggle");
  const UiTestOptions options{.viewport = {1180.0F, 1000.0F}, .resource_provider = std::make_shared<PreviewTestResources>()};
  const auto wait = [&](UiTest& preview, const std::function<bool()>& ready, const char* message,
                        std::chrono::seconds timeout = 8s) {
    try { Wait(preview, ready, message, timeout); }
    catch (const std::exception&) {
      static_cast<void>(root.Child("activity.snapshot").WriteString(preview.CaptureSnapshot().ToString()));
      throw;
    }
  };
  std::string recorded_elapsed;
  {
    UiTest preview(application, options);
    ChooseDraftAssistant(preview, "Code");
    SendNewConversation(preview, code_activity_prompt);
    wait(preview, [&] { return preview.Find(status).Exists() && preview.Find(elapsed).Exists(); },
        "The assistant did not show a state and timer before model output");
    ShareWorkspaceScope(preview);
    wait(preview, [&] { return preview.Find(status).Exists() && preview.Find(status).One().text == "Waiting for approval" &&
        preview.Find(UiSelector::Text("Review workspace changes")).Exists(); },
        "The assistant did not show the pending workspace write", 90s);
    CheckText(workspace.Child("config.txt"), "mode=disabled\n");
    std::this_thread::sleep_for(1100ms);
    preview.Find(ButtonText("Approve")).Tap();
    wait(preview, [&] { return preview.Find(UiSelector::Text("Run workspace tests")).Exists() &&
        preview.Find(ButtonText("Approve")).Exists(); }, "The approved patch did not reach test approval", 25s);
    CheckText(workspace.Child("config.txt"), "mode=enabled\n");
    CheckText(workspace.Child("settings.html"), SettingsPage(true));
    if (workspace.Child("tested.txt").Exists()) throw std::runtime_error("The test ran without its separate approval");
    preview.Find(ButtonText("Approve")).Tap();
    wait(preview, [&] { return preview.Find(status).Exists() &&
        preview.Find(status).One().text == "Completed" && ShowsText(preview, code_activity_conclusion); },
        "The code turn did not settle with its conclusion", 25s);
    recorded_elapsed = preview.Find(elapsed).One().text.value_or("");
    if (!recorded_elapsed.ends_with("s") || recorded_elapsed == "0s" || recorded_elapsed == "Elapsed 0m 0s")
      throw std::runtime_error("The code turn did not retain a measured elapsed time");
    if (!ShowsText(preview, "2 operations") || !ShowsText(preview, "1 operation") ||
        ShowsText(preview, "Read workspace files · Completed") || preview.Find(UiSelector::Key("ctest-output")).Exists())
      throw std::runtime_error("A completed turn did not retain collapsed work groups");
    if (preview.Find(UiSelector::Key("chat-regenerate-answer")).Exists())
      throw std::runtime_error("A turn that applied workspace changes offered regeneration");
    CheckText(workspace.Child("tested.txt"), "verified");
  }
  {
    UiTest preview(application, options);
    auto entry = ConversationRow(preview, code_activity_prompt);
    wait(preview, [&] { return entry.Exists() && entry.One().in_viewport; }, "The completed code conversation was not restored");
    entry.Tap();
    wait(preview, [&] { return preview.Find(elapsed).Exists() && preview.Find(elapsed).One().text == recorded_elapsed &&
        ShowsText(preview, code_activity_conclusion); }, "The elapsed time or conclusion changed after restart");
    CheckCodeTimelineDetails(preview);
    TapControl(preview, work, "The run details could not expand", "agent-chat-history");
    if (preview.Find(UiSelector::Text(reasoning)).Exists()) throw std::runtime_error("The reasoning summary opened by default");
    preview.Find(summary).Tap();
    wait(preview, [&] { return preview.Find(UiSelector::Text(reasoning)).Exists(); }, "The public reasoning summary did not reopen");
    preview.Find(summary).Tap();
    wait(preview, [&] { return !preview.Find(UiSelector::Text(reasoning)).Exists(); }, "The reasoning summary did not collapse");
    std::cout << recorded_elapsed << ". " << code_activity_conclusion << ".\n";
  }
}

void CodeRoundTrip(const File& database, const File& workspace, const File& logs, const File& release) {
  SeedReleaseTestWorkspace(workspace, WorkspaceTestScript("checked> Enabled", true));
  const auto config = workspace.Child("config.txt");
  const auto settings = workspace.Child("settings.html");
  const auto completed = workspace.Child("tested.txt");
  kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}},
                               std::make_shared<PatchModel>()};
  Application application{App, {.application_hooks = {MakeCodeTestInstaller(database, workspace, model,
                                                     File(AGENTKIT_PREVIEW_CTEST))}}};
  {
    UiTest preview(application, {.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    PrepareCodeChange(preview, "Enable product mode");
    CheckText(config, "mode=disabled\n");
    CheckText(settings, SettingsPage(false));
  }
  {
    UiTest preview(application, {.viewport = {1080.0F, 880.0F}});
    auto entry = PendingConversation(preview, "Enable product mode");
    Wait(preview, [&] { return entry.Exists(); }, "Code patch approval did not survive restart");
    entry.Tap();
    auto approve = preview.Find(ButtonText("Approve"));
    Wait(preview, [&] { return approve.Exists(); }, "Missing patch approval after restart");
    TapReviewCard(preview, "Review attachment 1");
    auto diff = preview.Find(UiSelector::Key("artifact-text"));
    Wait(preview, [&] { return diff.Exists() && !ReviewedDiff(preview).empty(); }, "The durable diff did not open");
    const std::string lines = "-mode=disabled\n+mode=enabled";
    SelectDiffExcerpt(preview, diff, lines);
    AskAboutSelection(preview, lines);
    CheckReturnedConclusion(preview, lines);
    CheckText(config, "mode=disabled\n");
    approve.Tap();
    Wait(preview, [&] { return preview.Find(UiSelector::Text("Run workspace tests")).Exists(); },
         "The approved patch did not reach test approval");
    CheckText(config, "mode=enabled\n");
    CheckText(settings, SettingsPage(true));
    if (completed.Exists()) throw std::runtime_error("Tests ran before process approval");
    approve.Tap();
    Wait(preview, [&] { return completed.Exists() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
         "The approved test process did not settle");
    CheckText(completed, "verified");
    bool has_result = false;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::u8path(logs.Path()))) {
      auto text = File(entry.path().u8string()).ReadString();
      has_result |= text.Succeeded() && text->find("100% tests passed") != std::string::npos;
    }
    if (!has_result) throw std::runtime_error("The test process did not report success");
  }
  WriteFixture(config, "mode=disabled\n");
  WriteFixture(settings, SettingsPage(false));
  {
    UiTest preview(application, {.viewport = {1080.0F, 880.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    PrepareCodeChange(preview, "Enable mode after review");
    WriteFixture(settings, "User edited after review\n");
    preview.Find(ButtonText("Approve")).Tap();
    Wait(preview, [&] { return !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); }, "A stale patch did not settle");
    CheckText(config, "mode=disabled\n");
    CheckText(settings, "User edited after review\n");
  }
#if defined(AGENTKIT_PREVIEW_BROWSER)
  WriteFixture(settings, SettingsPage(false));
  if (!std::filesystem::remove(std::filesystem::u8path(completed.Path()))) throw std::runtime_error("Could not reset test marker");
  const auto old_release = release.Parent()->Child("WorkspaceReleaseBeforeEdit.pptx");
  StartWorkspaceRelease(application, config, settings, "Workspace release: Ship settings", "10");
  ReviseWorkspaceRelease(application, completed, old_release);
  const auto verified_at = std::filesystem::last_write_time(std::filesystem::u8path(completed.Path()));
  FinishWorkspaceRelease(application, completed, release, old_release);
  if (verified_at != std::filesystem::last_write_time(std::filesystem::u8path(completed.Path()))) {
    throw std::runtime_error("Revising the slide count repeated the approved workspace tests");
  }
#else
  std::cout << "Browser unavailable. The release screenshot fixture was skipped.\n";
#endif
}

void VerifySharedReports(const File& root, bool full_access = false) {
  using namespace agentkit_preview;
  using Value = kit::JsonValue;
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not create the shared report fixture");
  if (full_access) WriteFixture(root.Child("settings.json"),
      R"({"file_access":{"mode":"full-access","directories":[],"revision":"fixture-full"}})");
  const std::string original = "One verification case passed.";
  const std::string replacement = "Two verification cases passed.";
  kit::SessionId manager;
  std::shared_ptr<kit::Conversation> manager_chat;
  kit::SharedContextRef report;
  std::shared_ptr<kit::Conversation> ppt;
  std::optional<kit::InteractionSnapshot> first_approval;
  std::optional<kit::InteractionSnapshot> second_approval;
  std::exception_ptr failure;
  bool verified = false;
  const auto hook = MakeRunSettingsTestInstaller(root.Child("sessions.sqlite3"), workspace, {},
      [&](auto started, std::optional<kit::WorkspaceId> workspace_id, kit::ProjectId project) -> Task<void> {
        try {
          auto runtime = LiveTake(std::move(started));
          auto projects = runtime->Projects();
          const auto publish = [&](std::string title, std::string summary) -> Task<kit::SharedContextRef> {
            auto snapshot = LiveTake(co_await projects.ReadAsync(project));
            kit::ProposeSharedContext draft{snapshot.revision, {.title = std::move(title),
                .content = Value{Value::Object{{"summary", Value{std::move(summary)}}}},
                .access_profile = "preview.imported-presentation-report"}};
            auto receipt = LiveTake(co_await projects.UpdateContextAsync(project, kit::NewCommandId(), std::move(draft)));
            auto ref = std::get<kit::SharedContextRef>(receipt.outcome);
            kit::SharedContextCommand review = kit::ChangeSharedContext{ref, kit::RequestContextReview{}};
            LiveTake(co_await projects.UpdateContextAsync(project, kit::NewCommandId(), std::move(review)));
            kit::SharedContextCommand commit = kit::ChangeSharedContext{ref, kit::PublishContext{}};
            LiveTake(co_await projects.UpdateContextAsync(project, kit::NewCommandId(), std::move(commit)));
            co_return ref;
          };
          report = co_await publish("Verification report", original);
          auto alternative = co_await publish("Alternative report", "Another verification conclusion.");
          const auto curator = co_await LiveConversation(runtime, project, workspace_id.value(), GeneralAgent, "Manage shared reports",
              "Describe the project");
          manager_chat = curator;
          manager = curator->Snapshot()->summary.id;
          kit::CreateSessionRequest request{.options = {.agent = PptAgent, .project = project, .workspace = workspace_id,
              .title = "Slides using the shared report"}, .initial = kit::SendInput{.text = "Prepare a release report\nReview the outline first",
              .context = {{report}}}};
          auto created = std::get<kit::SessionCreated>(LiveTake(co_await runtime->Sessions().CreateAsync(
              kit::NewCommandId(), std::move(request))).outcome);
          ppt = LiveTake(co_await runtime->Sessions().OpenAsync(created.session));
          auto observed = co_await LiveObserve(ppt);
          if (full_access) {
            const auto baseline = co_await StagePresentation(ppt, original);
            const auto runs = ppt->Snapshot()->runs.size();
            kit::ReworkRequest rework{.session = created.session, .baseline = baseline, .parts = {{"slide-3"}},
                .replacements = {{{report}, {alternative}}}};
            LiveTake(co_await runtime->Artifacts().PrepareReworkAsync(kit::NewCommandId(), std::move(rework)));
            const auto deadline = std::chrono::steady_clock::now() + 15s;
            while (ppt->Snapshot()->runs.size() == runs && std::chrono::steady_clock::now() < deadline) co_await Delay(25ms);
            if (ppt->Snapshot()->runs.size() == runs) throw std::runtime_error("The slide revision did not start");
            co_await LiveRunCompleted(ppt);
            const auto snapshot = ppt->Snapshot();
            if (snapshot->artifacts.back().id != baseline.id || snapshot->artifacts.back().version <= baseline.version ||
                std::ranges::any_of(snapshot->interactions, [](const auto& interaction) {
                  return std::holds_alternative<kit::ToolApproval>(interaction.body);
                })) throw std::runtime_error("Full Access did not publish the slide revision directly");
            verified = true;
            co_return;
          }
          auto export_request = co_await StageReviewPresentation(ppt, "SharedReport.pptx", original);
          co_await LiveApprove(ppt, export_request);
          co_await LiveRunCompleted(ppt);
          const auto baseline = ppt->Snapshot()->artifacts.at(0);
          const auto prepare = [&](kit::SharedContextRef next) -> Task<kit::InteractionSnapshot> {
            const auto runs = ppt->Snapshot()->runs.size();
            kit::ReworkRequest change{.session = created.session, .baseline = baseline, .parts = {{"slide-3"}},
                .replacements = {{{report}, {std::move(next)}}}};
            LiveTake(co_await runtime->Artifacts().PrepareReworkAsync(kit::NewCommandId(), std::move(change)));
            const auto end = std::chrono::steady_clock::now() + 20s;
            while (ppt->Snapshot()->runs.size() == runs && std::chrono::steady_clock::now() < end) co_await Delay(25ms);
            if (ppt->Snapshot()->runs.size() == runs) throw std::runtime_error("Slide revision did not start");
            co_return co_await LiveInteraction(ppt, "Review PowerPoint rework");
          };
          const auto check_invalidation = [&](const kit::InteractionSnapshot& previous) -> Task<void> {
            const auto end = std::chrono::steady_clock::now() + 45s;
            while (ppt->Snapshot()->summary.active_run && std::chrono::steady_clock::now() < end) co_await Delay(25ms);
            const auto snapshot = ppt->Snapshot();
            const auto approval = std::ranges::find(snapshot->interactions, previous.id, &kit::InteractionSnapshot::id);
            if (snapshot->summary.active_run || approval == snapshot->interactions.end() ||
                approval->state != kit::InteractionState::Invalidated || snapshot->tools.back().state != kit::ToolCallState::Conflict ||
                snapshot->artifacts != std::vector{baseline}) {
              throw std::runtime_error("A shared report change did not invalidate the pending slide revision");
            }
            auto retry = co_await ppt->SubmitAsync(kit::NewCommandId(), {previous.id, previous.version, kit::ApprovalDecision::Approve});
            if (retry.Succeeded()) throw std::runtime_error("The superseded slide revision could still be approved");
          };
          first_approval = co_await prepare(alternative);
          co_await check_invalidation(*first_approval);
          kit::SharedContextRef version = report;
          ++version.version;
          auto published = LiveTake(co_await projects.ReadContextAsync(version));
          const auto revised = ReadImportedReport(published);
          if (!revised || revised->summary != replacement)
            throw std::runtime_error("The newly published verification did not match the reviewed summary");
          second_approval = co_await prepare(version);
          co_await check_invalidation(*second_approval);
          auto withdrawn = co_await projects.ReadContextAsync(version);
          if (withdrawn.Succeeded() || withdrawn.Error().code != kit::ErrorCode::NotFound)
            throw std::runtime_error("The withdrawn report could still be read");
          verified = true;
        } catch (...) { failure = std::current_exception(); }
      });
  const Application app{App, {.application_hooks = {hook}}};
  UiTest ui(app, {.viewport = {1120.0F, 940.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
  const auto wait = [&](const auto& condition, const char* message) {
    Wait(ui, [&] { return failure || condition(); }, message, 25s);
    if (failure) std::rethrow_exception(failure);
  };
  if (full_access) {
    wait([&] { return verified; }, "Full Access left the slide revision waiting for approval");
    return;
  }
  wait([&] { return first_approval.has_value(); }, "The first slide revision did not reach approval");
  ConversationRow(ui, "Manage shared reports").Tap();
  const auto regeneration = UiSelector::Key("chat-regenerate-answer");
  wait([&] { return ui.Find(regeneration).Exists(); }, "A completed read-only answer did not offer regeneration");
  auto toolbar = ui.Find(UiSelector::Key("chat-reply-actions"));
  const auto time = ui.Find(UiSelector::Key("chat-run-time"));
  if (!toolbar.Find(UiSelector::Key("chat-copy-reply")).Exists() || !time.Exists() ||
      time.One().bounds.x < ui.Find(regeneration).One().bounds.x + ui.Find(regeneration).One().bounds.width)
    throw std::runtime_error("Reply actions and elapsed time did not occupy opposite sides of the footer");
#ifdef _WIN32
  if (!toolbar.Find(UiSelector::Key("chat-speak-reply")).Exists())
    throw std::runtime_error("The Windows reply footer did not offer read aloud");
#endif
  const auto voted = [&](std::string label) {
    return ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Label(std::move(label)),
        UiSemanticSelector::Selected(true))).Exists();
  };
  TapControl(ui, UiSelector::Key("chat-like-reply"), "Like the answer", "agent-chat-history");
  wait([&] { return voted("Like reply"); }, "The like did not become selected");
  TapControl(ui, UiSelector::Key("chat-dislike-reply"), "Dislike the answer", "agent-chat-history");
  wait([&] { return voted("Dislike reply") && !voted("Like reply"); }, "The dislike did not replace the like");
  const auto saved_votes = root.Child("reply-votes.json").ReadString();
  const auto reply_votes = saved_votes.Succeeded() ? nlohmann::json::parse(saved_votes.Value()) : nlohmann::json{};
  if (reply_votes.size() != 1 || *reply_votes.begin() != false)
    throw std::runtime_error("The reply vote was not saved locally");
  TapControl(ui, regeneration, "Regenerate the read-only answer", "agent-chat-history");
  wait([&] {
    const auto snapshot = manager_chat->Snapshot();
    return snapshot && snapshot->runs.size() == 2 && snapshot->runs.back().trigger == kit::RunTrigger::Regenerate &&
        snapshot->runs.back().state == kit::RunState::Succeeded;
  }, "Regeneration did not complete in a new Run");
  TapControl(ui, UiSelector::Key("composer-add"), "Open the composer additions");
  auto project_references = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::MenuItem),
      UiSemanticSelector::Label("Project references")));
  wait([&] { return project_references.Exists(); }, "The add menu did not offer published project references");
  project_references.PerformSemanticAction({SemanticActionKind::Activate, {}});
  TapControl(ui, UiSelector::Key("project-context/" + report.item.value + "/" + std::to_string(report.version)),
      "Choose the exact published report");
  wait([&] {
    const auto chip = ui.Find(UiSelector::Key("composer-context-source"));
    return chip.Exists() && chip.Find(UiSelector::Text("Verification report · v" + std::to_string(report.version))).Exists();
  }, "The composer did not identify the selected project version");
  const auto box = ui.Find(UiSelector::Key("composer"));
  FocusPreviewEditor(ui, box, "Focus the composer with the project reference");
  box.ReplaceText("Summarize the attached project reference.");
  ui.Find(ButtonText("Send")).Tap();
  wait([&] {
    const auto snapshot = manager_chat->Snapshot();
    return snapshot && snapshot->runs.size() == 3 && snapshot->runs.back().state == kit::RunState::Succeeded &&
        !ui.Find(UiSelector::Key("composer-context-source")).Exists();
  }, "The composer did not send and consume the project reference");
  TapControl(ui, UiSelector::Key("session-actions/" + manager.value), "Open the manager conversation menu");
  auto menu = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::MenuItem),
      UiSemanticSelector::Label("Shared reports")));
  wait([&] { return menu.Exists(); }, "The conversation menu did not offer shared reports");
  menu.PerformSemanticAction({SemanticActionKind::Activate, {}});
  const auto select = [&](int version) { return UiSelector::Key("shared-report/" + report.item.value + "/" + std::to_string(version)); };
  TapControl(ui, select(1), "Open the original report");
  const auto edit = [&](const std::string& summary) {
    TapFormButton(ui, "New version");
    auto input = ui.Find(UiSelector::Key("shared-report-summary"));
    wait([&] { return input.Exists(); }, "The report summary editor did not open");
    input.Tap();
    input.ReplaceText(summary);
    TapFormButton(ui, "Save draft");
  };
  const auto still_pending = [&] {
    const auto snapshot = ppt->Snapshot();
    const auto approval = std::ranges::find(snapshot->interactions, first_approval->id, &kit::InteractionSnapshot::id);
    if (approval == snapshot->interactions.end() || approval->state != kit::InteractionState::Pending)
      throw std::runtime_error("An unpublished replacement invalidated the original slide approval");
  };
  edit(replacement);
  wait([&] { return ui.Find(ButtonText("Submit for review")).Exists(); }, "The new report did not remain a draft");
  still_pending();
  TapFormButton(ui, "Submit for review");
  wait([&] { return ui.Find(ButtonText("Publish version")).Exists(); }, "The draft did not enter review");
  still_pending();
  TapFormButton(ui, "Publish version");
  wait([&] { return second_approval.has_value(); }, "The published replacement could not be used for a new slide revision");
  TapControl(ui, select(2), "Select the newly published report");
  TapFormButton(ui, "Withdraw version");
  TapFormButton(ui, "Confirm withdrawal");
  wait([&] { return verified && !ui.Find(select(2)).Exists(); }, "The withdrawn report still appeared as usable");
  TapControl(ui, select(1), "Return to the retained published version");
  edit("Three verification cases passed.");
  wait([&] { return ui.Find(select(3)).Exists(); }, "A withdrawn version blocked editing or its version number was reused");
}

struct PresentationReworkFixture {
  File root;
  bool adoption_race = false;
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::string report_button;
  std::shared_ptr<bool> deck_visible = std::make_shared<bool>(true);
  std::optional<agentkit_preview::PresentationLocation> whole_impact;
  std::optional<agentkit_preview::PresentationLocation> opened_impact;
  bool whole_review_checked = false;
  bool verified_before_approval = false;
  bool export_restored = false;
  bool complete = false;
  std::exception_ptr failure;
};

Task<std::shared_ptr<kit::AgentRuntime>> OpenPresentationReworkRuntime(
    File root, agentkit_preview::PresentationFiles files, std::shared_ptr<bool> deck_visible) {
  using namespace agentkit_preview;
  using Value = kit::JsonValue;
  const auto reports = root.Child("workspace-evidence");
  auto store = LiveTake(co_await agentkit_host::OpenSqliteSessionStoreAsync(root.Child("sessions.sqlite3")));
  auto weak = std::make_shared<std::weak_ptr<kit::AgentRuntime>>();
  auto runtime = LiveTake(kit::AgentRuntime::Create({.tasks = UseApplicationTaskScope(),
      .principal = [] { return kit::AgentResult<kit::PrincipalId>::Success({"preview.rework"}); },
      .access = [deck_visible](kit::PolicyRequest request) -> kit::Async<kit::PolicyDecision> {
        const bool deck = std::ranges::any_of(request.sources, [](const auto& input) {
              const auto* ref = std::get_if<kit::ArtifactRef>(&input.source);
              return ref && ref->id.value.starts_with("presentation:");
            });
        if (deck && (request.capability == kit::Capability::SendToModel ||
            (request.capability == kit::Capability::ReadArtifact && !*deck_visible))) {
          co_return kit::AgentResult<kit::PolicyDecision>::Success({kit::AccessDecision::Deny, "PowerPoint stays local"});
        }
        const auto approval = request.capability == kit::Capability::ReworkArtifact ||
            (request.capability == kit::Capability::ExecuteTool && request.tool && request.tool->id == ExportPresentation);
        co_return kit::AgentResult<kit::PolicyDecision>::Success(
            {approval ? kit::AccessDecision::RequireConfirmation : kit::AccessDecision::Allow, {}});
      }, .tool_resources = PresentationResources(files, weak),
      .project = [](kit::ProjectId project) -> kit::Async<kit::ProjectBinding> {
        co_return kit::AgentResult<kit::ProjectBinding>::Success({std::move(project), {}});
      }, .artifact_store = WithWorkspaceEvidence(PresentationArtifactStore(files), reports),
      .changes = PresentationChanges(files, weak), .store = std::move(store)}));
  *weak = runtime;
  LiveTake(runtime->RegisterModel({{{"ppt.rework.model"}, 1}, {"test", "local", "script", {}}, std::make_shared<PatchModel>()}));
  LiveTake(RegisterPresentationTools(runtime, files));
  const kit::ToolId publish_report{"ppt.rework.report"};
  LiveTake(runtime->RegisterTool({.id = publish_report, .version = 1, .description = "Publish a verification report",
      .input_schema = {Value{true}}, .effect = kit::ToolEffect::StageArtifact,
      .prepare = [](kit::ToolPrepareContext, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        co_return kit::AgentResult<kit::PreparedChange>::Success({.preview = {.title = "Publish verification"},
            .execution_data = std::move(request.arguments)});
      },
      .execute = [reports](kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        using Result = kit::AgentResult<kit::ToolExecutionResult>;
        auto report = co_await StageWorkspaceEvidence(reports, context.CallId(), std::string(VerificationEvidence),
            "Verification report", Value{Value::Object{{"summary", call.change.execution_data},
                                                       {"kind", Value{std::string(VerificationEvidence)}}}});
        if (!report.Succeeded()) co_return Result::Failure(report.Error());
        std::vector<kit::ArtifactDraft> saved;
        saved.push_back(std::move(report).Value());
        co_return Result::Success({.outcome = kit::ToolOutcome::Succeeded, .new_artifacts = std::move(saved)});
      }}));
  LiveTake(runtime->RegisterAgent({.definition = {.ref = {PptAgent, 1}, .display_name = "PowerPoint",
      .model = {"ppt.rework.model"}, .tools = {publish_report, GeneratePresentation, ExportPresentation}},
      .run = [publish_report, directory = files.exports.Path()](kit::RunContext context, kit::RunInput input)
          -> kit::Async<kit::RunCompletion> {
        if (input.artifact_action)
          co_return co_await RunPresentation(std::move(context), std::move(input), {}, directory);
        kit::ToolRequest tool;
        constexpr std::string_view variant = "Stage deck: ";
        if (input.input.text == "Stage deck" || input.input.text.starts_with(variant)) {
          auto title = input.input.text.starts_with(variant) ? input.input.text.substr(variant.size()) : "Release";
          PresentationOutline outline{std::move(title), {{"Overview", {"One verification case passed."}},
              {"Results", {"One verification case passed.", "Keep this observation."}}}};
          tool = {GeneratePresentation, WritePresentationOutline(outline)};
        } else {
          tool = {publish_report, Value{input.input.text}};
        }
        auto result = LiveTake(co_await context.CallToolAsync(std::move(tool)));
        if (result.outcome != kit::ToolOutcome::Succeeded)
          co_return kit::AgentResult<kit::RunCompletion>::Failure(*result.reason);
        co_return kit::AgentResult<kit::RunCompletion>::Success({.artifacts = std::move(result.published_artifacts)});
      },
      .restore = [directory = files.exports.Path()](kit::RunContext context, kit::RunInput input, kit::RunResume resume) {
        return RunPresentation(std::move(context), std::move(input), std::move(resume.checkpoint), directory);
      }}));
  LiveTake(co_await runtime->StartAsync());
  co_return runtime;
}

Task<agentkit_preview::PresentationLocation> VerifyCompetingPresentationAdoption(
    std::shared_ptr<PresentationReworkFixture> fixture, agentkit_preview::PresentationFiles files,
    std::shared_ptr<kit::AgentRuntime> runtime, std::shared_ptr<kit::Conversation> chat,
    kit::ArtifactRef baseline, kit::ArtifactRef old_report, kit::ArtifactRef new_report) {
  using namespace agentkit_preview;
  const auto original = chat->Snapshot();
  const auto session = original->summary.id;
  auto comparisons = runtime->ForkReviews();
  kit::ForkReviewRequest comparison{.from = {session, original->runs.back().id, original->through_sequence},
      .project = *original->summary.project,
      .candidates = {{{.agent = PptAgent}, {}, {.text = "Stage deck: Executive rollout"}},
          {{.agent = PptAgent}, {}, {.text = "Stage deck: Field rollout"}}},
      .comparison_criteria = kit::JsonValue{std::string("Adoption against a concurrent slide revision")}};
  const auto created = std::get<kit::ForkReviewCreated>(LiveTake(co_await comparisons.CreateComparisonAsync(
      kit::NewCommandId(), std::move(comparison))).outcome);
  std::shared_ptr<const kit::ForkReviewSnapshot> view;
  auto observing = LiveTake(co_await comparisons.ObserveComparisonAsync(created.review, [&](auto update) {
    if (update.Succeeded()) view = std::move(update).Value();
  }));
  const auto wait_until = [](auto ready, const char* message) -> Task<void> {
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (!ready() && std::chrono::steady_clock::now() < end) co_await Delay(25ms);
    if (!ready()) throw std::runtime_error(message);
  };
  co_await wait_until([&] { return view && view->state == kit::ForkReviewState::Ready; }, "Deck candidates did not settle");
  const auto chosen = view->candidates.front();
  if (chosen.state != kit::CandidateState::Ready || chosen.artifacts.size() != 1)
    throw std::runtime_error(chosen.reason ? chosen.reason->message : "The selected deck was not staged");
  const auto candidate = chosen.artifacts.front();
  const auto selected_bytes = LiveTake(co_await ReadPresentationBytes(runtime, candidate));
  const auto original_bytes = LiveTake(co_await ReadPresentationBytes(runtime, baseline));

  kit::ReworkRequest rework{.session = session, .baseline = baseline, .parts = {{"slide-2"}},
      .replacements = {{{old_report}, {new_report}}}};
  LiveTake(co_await runtime->Artifacts().PrepareReworkAsync(kit::NewCommandId(), std::move(rework)));
  co_await wait_until([&] { return chat->Snapshot()->runs.size() > original->runs.size(); }, "The competing rework did not start");
  const auto review = co_await LiveInteraction(chat, "Review PowerPoint rework");
  kit::AdoptCandidateRequest adoption{created.review, view->revision, chosen.id, candidate, session, {},
      {PresentationTargetBaseline(baseline)}};
  const auto command = kit::NewCommandId();
  const auto queued = LiveTake(co_await comparisons.PrepareAdoptionAsync(command, adoption));
  const auto item = std::get<kit::ChangePlanAccepted>(queued.outcome).queue_item;
  auto pending = LiveTake(co_await comparisons.ReadComparisonAsync(created.review));
  if (!item || pending.adoption_state != kit::ToolCallState::Preparing || !pending.adoption_call ||
      chat->Snapshot()->artifacts != std::vector{baseline}) throw std::runtime_error("The adoption was not queued against v1");
  const auto old_call = *pending.adoption_call;
  const auto stale_file = files.staging.Child("adopted-" + old_call.value + ".pptx");
  co_await LiveApprove(chat, review);
  co_await wait_until([&] { return view && view->revision > pending.revision && view->adoption_call == old_call &&
      view->adoption_state && view->adoption_state != kit::ToolCallState::Preparing &&
      !chat->Snapshot()->summary.active_run; }, "The stale adoption did not settle after the competing rework");

  const kit::ArtifactRef revised{baseline.id, baseline.version + 1};
  const auto state = chat->Snapshot();
  const auto progress = LiveTake(co_await runtime->Commands().ReadAsync(command));
  const auto rejected = std::ranges::find(state->queue, *item, &kit::QueuedInput::id);
  if (progress.state != kit::CommandState::Failed || !progress.failure || progress.failure->code != kit::ErrorCode::Conflict ||
      rejected == state->queue.end() || rejected->state != kit::QueueItemState::Rejected || rejected->run ||
      std::ranges::find(state->tools, old_call, &kit::ToolCallSnapshot::id) != state->tools.end() || stale_file.Exists() ||
      state->artifacts != std::vector{baseline, revised}) throw std::runtime_error("The stale adoption reached execution or lost its version conflict");
  if (view->adoption_state != kit::ToolCallState::Conflict)
    throw std::runtime_error("The comparison concealed the queued baseline conflict");
  const auto revised_bytes = LiveTake(co_await ReadPresentationBytes(runtime, revised));
  if (revised_bytes == original_bytes || revised_bytes == selected_bytes)
    throw std::runtime_error("The competing rework did not publish its distinct PowerPoint result");

  observing.Reset();
  LiveTake(co_await runtime->CloseAsync());
  runtime = co_await OpenPresentationReworkRuntime(fixture->root, files, fixture->deck_visible);
  comparisons = runtime->ForkReviews();
  chat = LiveTake(co_await runtime->Sessions().OpenAsync(session));
  auto session_changes = co_await LiveObserve(chat);
  const auto restored = LiveTake(co_await comparisons.ReadComparisonAsync(created.review));
  const auto replay = LiveTake(co_await comparisons.PrepareAdoptionAsync(command, adoption));
  if (restored.adoption_state != kit::ToolCallState::Conflict || restored.adoption_call != old_call ||
      replay.stamp.commit != queued.stamp.commit || std::get<kit::ChangePlanAccepted>(replay.outcome).queue_item != item)
    throw std::runtime_error("Restart lost the rejected adoption or issued a duplicate");

  adoption.expected_review = restored.revision;
  const auto stale = co_await comparisons.PrepareAdoptionAsync(kit::NewCommandId(), adoption);
  if (stale.Succeeded() || stale.Error().code != kit::ErrorCode::Conflict)
    throw std::runtime_error("A new command accepted the original baseline");
  adoption.targets = {PresentationTargetBaseline(revised)};
  const auto run_count = chat->Snapshot()->runs.size();
  LiveTake(co_await comparisons.PrepareAdoptionAsync(kit::NewCommandId(), adoption));
  co_await wait_until([&] { return chat->Snapshot()->runs.size() > run_count; }, "Fresh adoption did not start");
  const auto approval = co_await LiveInteraction(chat, "Review PowerPoint adoption");
  co_await wait_until([&] {
    const auto snapshot = chat->Snapshot();
    const auto visible = std::ranges::find(snapshot->interactions, approval.id, &kit::InteractionSnapshot::id);
    if (visible == snapshot->interactions.end() || visible->version != approval.version) return false;
    return std::get<kit::ToolApproval>(visible->body).preview.artifacts == std::vector{revised, candidate};
  }, "Fresh approval did not expose the revised deck and selected candidate");
  if (chat->Snapshot()->artifacts != std::vector{baseline, revised})
    throw std::runtime_error("The fresh adoption changed the deck before approval");
  co_await LiveApprove(chat, approval);
  co_await LiveRunCompleted(chat);
  const kit::ArtifactRef adopted{baseline.id, revised.version + 1};
  const auto applied = LiveTake(co_await ReadPresentationBytes(runtime, adopted));
  const auto preserved = LiveTake(co_await ReadPresentationBytes(runtime, revised));
  if (applied != selected_bytes || preserved != revised_bytes || stale_file.Exists())
    throw std::runtime_error("Adoption overwrote the reworked version or published a different candidate");
  kit::ArtifactImpactQuery query{*original->summary.project, {{{old_report}, {}, kit::SourceChangeKind::Modified}}};
  const auto impact = LiveTake(co_await runtime->Artifacts().InspectImpactAsync(std::move(query)));
  const auto affected = std::ranges::find(impact.affected, adopted, &kit::ImpactItem::affected);
  if (affected == impact.affected.end() || !affected->approximate || !affected->parts.empty())
    throw std::runtime_error("The original report did not have a whole-presentation impact on the adopted deck");
  fixture->runtime = std::move(runtime);
  co_return PresentationLocation{session, adopted};
}

Task<void> ExercisePresentationRework(File root, std::shared_ptr<PresentationReworkFixture> fixture,
    State<std::shared_ptr<kit::Conversation>> displayed) {
  using namespace agentkit_preview;
  const PresentationFiles files{root.Child("presentations"), root.Child("exports")};
  if (!co_await files.exports.CreateDirectoriesAsync()) throw std::runtime_error("Could not create exports directory");
  auto runtime = co_await OpenPresentationReworkRuntime(root, files, fixture->deck_visible);
  const auto open = [runtime](kit::ProjectId project, std::string title) -> Task<std::shared_ptr<kit::Conversation>> {
    kit::CreateSessionRequest create{.options = {.agent = PptAgent, .project = std::move(project), .title = std::move(title)}};
    const auto created = std::get<kit::SessionCreated>(
        LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(create))).outcome);
    co_return LiveTake(co_await runtime->Sessions().OpenAsync(created.session));
  };
  auto chat = co_await open({"release"}, "Release review");
  auto observer = co_await LiveObserve(chat);
  auto original_verification = co_await open({"release"}, "Original verification");
  auto verification = co_await open({"release"}, "Release verification");
  auto unrelated = co_await open({"other"}, "Unrelated verification");
  const auto stage = [](std::shared_ptr<kit::Conversation> chat, kit::SendInput input) -> Task<kit::ArtifactRef> {
    LiveTake(co_await chat->SendAsync(kit::NewCommandId(), std::move(input)));
    co_await LiveRunCompleted(chat);
    co_return chat->Snapshot()->runs.back().result->artifacts.at(0);
  };
  const auto old_report = co_await stage(original_verification, {.text = "One verification case passed."});
  kit::SendInput deck_input{.text = "Stage deck", .context = {{old_report}}};
  const auto baseline = co_await stage(chat, std::move(deck_input));
  const auto new_report = co_await stage(verification, {.text = "Two verification cases passed."});
  if (fixture->adoption_race) {
    const auto report_session = original_verification->Snapshot()->summary.id;
    fixture->whole_impact = co_await VerifyCompetingPresentationAdoption(fixture, files, runtime, chat, baseline, old_report, new_report);
    runtime = fixture->runtime;
    original_verification = LiveTake(co_await runtime->Sessions().OpenAsync(report_session));
  } else {
    co_await stage(unrelated, {.text = "Unrelated verification report."});
    const kit::ProjectId release_project{"release"};
    const kit::SourceChange change{{old_report}, kit::SourceRef{new_report}, kit::SourceChangeKind::Modified};
    LiveTake(co_await runtime->Artifacts().RecordSourceChangeAsync(release_project, kit::NewCommandId(), change));
  }
  const auto report_session = original_verification->Snapshot();
  for (const auto& message : report_session->messages) {
    for (const auto& block : message.blocks) {
      const auto* artifact = std::get_if<kit::ArtifactBlock>(&block.body);
      if (artifact && artifact->artifact == old_report) fixture->report_button = block.id.value;
    }
  }
  if (fixture->report_button.empty()) throw std::runtime_error("No review button was published for the verification report");
  fixture->runtime = runtime;
  displayed = original_verification;
  if (fixture->adoption_race) {
    const auto end = std::chrono::steady_clock::now() + 50s;
    while (!fixture->whole_review_checked && std::chrono::steady_clock::now() < end) co_await Delay(25ms);
    if (!fixture->whole_review_checked) throw std::runtime_error("The whole-presentation review did not finish");
    LiveTake(co_await runtime->CloseAsync());
    co_return;
  }
  const auto snapshot = chat->Snapshot();
  for (int attempt = 0; attempt < 900 && chat->Snapshot()->runs.size() == snapshot->runs.size(); ++attempt)
    co_await Delay(25ms);
  co_await LiveInteraction(chat, "Review PowerPoint rework");
  const auto before_export = chat->Snapshot()->runs.size();
  const kit::ArtifactRef revised{baseline.id, baseline.version + 1};
  const auto staged_file = files.staging.Child(baseline.id.value.substr(std::string_view("presentation:").size()) + "-v2.pptx");
  if (staged_file.Exists()) throw std::runtime_error("Rework wrote the new deck before approval");
  fixture->verified_before_approval = true;
  for (int attempt = 0; attempt < 600 && chat->Snapshot()->runs.size() == before_export; ++attempt) co_await Delay(25ms);
  const auto export_approval = co_await LiveInteraction(chat, "Export PowerPoint");
  const auto& original = std::get<kit::ToolApproval>(export_approval.body);
  const auto output = files.exports.Child("ReworkedRelease.pptx");
  if (output.Exists() || original.preview.artifacts != std::vector{revised} ||
      original.preview.targets.size() != 1 || original.preview.targets.front().target.value != output.Path())
    throw std::runtime_error("The pending export did not match the reviewed deck and destination");
  LiveTake(co_await runtime->CloseAsync());
  runtime = co_await OpenPresentationReworkRuntime(root, files, fixture->deck_visible);
  chat = LiveTake(co_await runtime->Sessions().OpenAsync(snapshot->summary.id));
  observer = co_await LiveObserve(chat);
  const auto restored = co_await LiveInteraction(chat, "Export PowerPoint");
  const auto& restored_write = std::get<kit::ToolApproval>(restored.body);
  if (restored.id != export_approval.id || restored.run != export_approval.run || restored.version != export_approval.version ||
      restored_write.call != original.call || restored_write.plan != original.plan ||
      restored_write.preview.artifacts != original.preview.artifacts || output.Exists())
    throw std::runtime_error("Restart changed the export approval or wrote the file early");
  fixture->runtime = runtime;
  displayed = chat;
  fixture->export_restored = true;
  co_await LiveRunCompleted(chat);
  const auto state = chat->Snapshot();
  if (state->runs.back().usage.model_turns || std::ranges::count(state->tools, ExportPresentation,
      [](const kit::ToolCallSnapshot& tool) { return tool.tool.id; }) != 1)
    throw std::runtime_error("Export contacted the model or repeated the tool call");
  const auto exported = output.ReadBytes();
  const auto staged = staged_file.ReadBytes();
  if (!exported.Succeeded() || !staged.Succeeded() || exported.Value() != staged.Value())
    throw std::runtime_error("Exported file differs from the approved reworked version");
  auto before = LiveTake(co_await runtime->Artifacts().PreviewAsync(baseline));
  auto after = LiveTake(co_await runtime->Artifacts().PreviewAsync(revised));
  const auto old_outline = LiveTake(ReadPresentationOutline(*before.structured));
  const auto new_outline = LiveTake(ReadPresentationOutline(*after.structured));
  if (old_outline.slides[0].bullets != new_outline.slides[0].bullets ||
      old_outline.slides[1].bullets[0] != "One verification case passed." ||
      new_outline.slides[1].bullets != std::vector<std::string>{"Two verification cases passed.", "Keep this observation."})
    throw std::runtime_error("Local rework changed slides outside the reviewed page or kept the old conclusion");
  const auto metadata = LiveTake(co_await runtime->Artifacts().ReadAsync(revised));
  if (metadata.dependencies.size() != 2 || metadata.dependencies[0].input.source != kit::SourceRef{old_report} ||
      metadata.dependencies[1].input.source != kit::SourceRef{new_report})
    throw std::runtime_error("Reworked PPTX did not preserve page-level report versions");
  const PresentationLocation stale_link{snapshot->summary.id, baseline, kit::PartId{"slide-2"}};
  auto old_location = co_await OpenPresentationReviewAsync(runtime, stale_link);
  if (old_location.Succeeded() || old_location.Error().code != kit::ErrorCode::Conflict)
    throw std::runtime_error("An impact link opened a superseded presentation version");
  const PresentationLocation missing_link{snapshot->summary.id, revised, kit::PartId{"slide-3"}};
  auto missing_location = co_await OpenPresentationReviewAsync(runtime, missing_link);
  if (missing_location.Succeeded() || missing_location.Error().code != kit::ErrorCode::NotFound)
    throw std::runtime_error("An impact link accepted a missing page");
  LiveTake(co_await runtime->CloseAsync());
}

[[huxerui::composable]]
View PresentationReworkFixtureView(File root, std::shared_ptr<PresentationReworkFixture> fixture) {
  const auto displayed = UseState(std::shared_ptr<kit::Conversation>{});
  const auto pages = UseState(agentkit_preview::PresentationReviewPages{});
  const auto jump = UseState(std::optional<kit::AgentChatReviewRequest>{});
  const auto navigation_error = UseState(std::string{});
  const auto tasks = UseTaskScope();
  Lifecycle([root, tasks, displayed, fixture] {
    auto exercise = tasks.Launch([root, displayed, fixture]() -> Task<void> {
      try { co_await ExercisePresentationRework(root, fixture, displayed); }
      catch (...) { fixture->failure = std::current_exception(); }
      fixture->complete = true;
    });
    return [exercise] { exercise.Cancel(); };
  }, fixture);
  if (auto session = displayed.Get()) {
    const auto current = session->Snapshot();
    if (!current) return Text("Opening conversation");
    auto runtime = fixture->runtime;
    kit::AgentChatOptions options{.navigation = {.review_request = jump.Get()}};
    agentkit_preview::ConfigurePreviewArtifactReview(options, runtime, pages,
        [runtime, tasks, displayed, pages, jump, navigation_error, fixture](agentkit_preview::PresentationLocation target) {
          tasks.Launch([runtime, displayed, pages, jump, target, navigation_error, fixture]() -> Task<void> {
            auto opened = co_await agentkit_preview::OpenPresentationReviewAsync(runtime, target);
            if (!opened.Succeeded()) { navigation_error = opened.Error().message; co_return; }
            if (target.part) {
              auto positions = pages.Get();
              positions.insert_or_assign(std::pair{target.deck.id, target.deck.version}, *target.part);
              pages = std::move(positions);
            }
            const auto ticket = jump.Get() ? jump.Get()->ticket + 1 : 1;
            jump = kit::AgentChatReviewRequest{target.deck, ticket};
            fixture->opened_impact = target;
            displayed = std::move(opened).Value();
          });
        });
    return Column{agentkit_preview::PresentationChat(std::move(session), runtime, std::move(options))
                      .Key(current->summary.id.value).With(Grow()),
                  Text(navigation_error.Get())}.With(Grow());
  }
  return Text("Preparing presentation fixtures");
}

void VerifyPresentationRework(const File& root, bool adoption_race) {
  auto fixture = std::make_shared<PresentationReworkFixture>(PresentationReworkFixture{.root = root, .adoption_race = adoption_race});
  const Application host{[]() -> View {
    const auto current = UseService<PresentationReworkFixture>();
    return PresentationReworkFixtureView(current->root, current);
  }, {.application_hooks = {[fixture](ApplicationContext& context) {
    context.Provide(fixture);
    context.Provide(std::make_shared<kit::AgentChatSelection>());
  }}}};
  UiTest ui(host, {.viewport = {1080.0F, 900.0F}});
  Wait(ui, [&] { return fixture->complete || !fixture->report_button.empty(); }, "The verification report was not staged", 45s);
  if (fixture->failure) std::rethrow_exception(fixture->failure);
  auto report = ui.Find(UiSelector::Key(fixture->report_button));
  Wait(ui, [&] { return report.Exists() && report.One().in_viewport; }, "The verification report could not be opened");
  const auto composer = ui.Find(UiSelector::Key("composer"));
  composer.Tap();
  composer.ReplaceText("Keep this report draft");
  report.Tap();
  const auto history = ui.Find(UiSelector::Key("agent-chat-history"));
  const auto summary = history.Find(UiSelector::Key("artifact-inline-summary"));
  Wait(ui, [&] {
    if (!summary.Exists() || !summary.One().in_viewport || !report.One().in_viewport) return false;
    const auto card = report.One().bounds;
    const auto opened = summary.One().bounds;
    return opened.y >= card.y + card.height && opened.y <= card.y + card.height + 10.0F;
  }, "The verification summary did not expand under its message card");
  TapFormButton(ui, "Close preview");
  Wait(ui, [&] {
    return !summary.Exists() && report.One().focused && composer.One().value == "Keep this report draft";
  }, "Collapsing the report did not restore the card focus and draft");
  report.Tap();
  TapFormButton(ui, "Find affected slides");
  const auto denied = ui.Find(UiSelector::Text("This presentation is no longer an available impact."));
  if (adoption_race) {
    const auto whole = ui.Find(ButtonText("Review presentation"));
    const auto approximate = ui.Find(UiSelector::Text("Affected scope needs review"));
    Wait(ui, [&] { return whole.Count() == 1 && whole.One().in_viewport && approximate.Exists(); },
        "Approximate impact did not offer a whole-deck review");
    if (!ShowsText(ui, "Executive rollout.pptx v3") || ui.Find(ButtonText("Review slide 1 / Overview")).Exists() ||
        ui.Find(ButtonText("Review slide 2 / Results")).Exists())
      throw std::runtime_error("Approximate impact exposed an older version or invented a precise slide range");
    *fixture->deck_visible = false;
    whole.Tap();
    Wait(ui, [&] { return denied.Exists() && !whole.Exists(); }, "The whole-deck link bypassed current permission");
    if (fixture->opened_impact) throw std::runtime_error("The revoked link left the verification report");
    *fixture->deck_visible = true;
    TapFormButton(ui, "Find affected slides");
    TapFormButton(ui, "Review presentation");
    Wait(ui, [&] { return ShowsText(ui, "1 / 2") && ShowsText(ui, "Version 3"); },
        "The whole-deck link did not open the adopted version");
    if (!fixture->whole_impact || fixture->opened_impact != fixture->whole_impact || fixture->opened_impact->part)
      throw std::runtime_error("The review did not target the whole adopted deck in its owning conversation");
    TapFormButton(ui, "Next slide");
    Wait(ui, [&] { return ShowsText(ui, "2 / 2"); }, "The whole-deck review did not allow navigation to the remaining slide");
    fixture->whole_review_checked = true;
    Wait(ui, [&] { return fixture->complete; }, "PowerPoint adoption and impact acceptance did not finish");
    if (fixture->failure) std::rethrow_exception(fixture->failure);
    return;
  }
  const auto first = ui.Find(ButtonText("Review slide 1 / Overview"));
  const auto second = ui.Find(ButtonText("Review slide 2 / Results"));
  Wait(ui, [&] { return first.Exists() && second.Exists() && second.One().in_viewport; },
      "The impact list did not resolve both slide IDs");
  *fixture->deck_visible = false;
  second.Tap();
  Wait(ui, [&] { return denied.Exists() && !second.Exists(); }, "The stale impact link bypassed the current permission");
  *fixture->deck_visible = true;
  TapFormButton(ui, "Find affected slides");
  TapFormButton(ui, "Review slide 2 / Results");
  const auto located = ui.Find(UiSelector::Text("2 / 2"));
  Wait(ui, [&] { return located.Exists() && located.One().in_viewport; }, "The cross-conversation link opened the wrong slide");
  TapFormButton(ui, "Replace report on slide");
  const auto new_result = ui.Find(UiSelector::Text("Two verification cases passed."));
  Wait(ui, [&] { return new_result.Count() == 1 && new_result.One().in_viewport; }, "The replacement report was not offered");
  if (ui.Find(UiSelector::Text("Unrelated verification report.")).Exists())
    throw std::runtime_error("The replacement picker exposed a report from a different project");
  TapFormButton(ui, "Use: Verification report v1  /  Release verification");
  TapFormButton(ui, "Prepare slide change");
  TapFormButton(ui, "Done");
  Wait(ui, [&] { return !ui.Find(ButtonText("Done")).Exists(); }, "The source picker did not close");
  TapFormButton(ui, "Back to conversation");
  Wait(ui, [&] { return fixture->complete || fixture->verified_before_approval; }, "No slide change was prepared");
  if (fixture->failure) std::rethrow_exception(fixture->failure);
  const auto plan = ui.Find(UiSelector::Text("Review PowerPoint rework"));
  Wait(ui, [&] { return plan.Exists() && plan.One().in_viewport; }, "The proposed slide change did not appear in the conversation");
  const auto approve = ui.Find(ButtonText("Approve"));
  Wait(ui, [&] { return approve.Count() == 1 && approve.One().enabled && approve.One().in_viewport; },
      "The planned slide change could not be approved in the conversation");
  approve.Tap();
  const auto revised_deck = ui.Find(ReviewCard("Review artifact v2"));
  const auto stop = ui.Find(UiSelector::Key("agent-chat-stop"));
  Wait(ui, [&] { return fixture->complete ||
      (revised_deck.Count() == 1 && revised_deck.One().in_viewport && !stop.Exists()); },
      "No revised deck became available to review");
  if (fixture->failure) std::rethrow_exception(fixture->failure);
  revised_deck.Tap();
  TapFormButton(ui, "Export PowerPoint");
  auto name = ui.Find(UiSelector::Key("ppt-review-export-name"));
  Wait(ui, [&] { return name.Exists() && name.One().in_viewport; }, "The export filename dialog did not open");
  name.Tap();
  name.ReplaceText("ReworkedRelease.pptx");
  TapFormButton(ui, "Review export");
  TapFormButton(ui, "Done");
  Wait(ui, [&] { return !ui.Find(ButtonText("Done")).Exists(); }, "The export filename dialog did not close");
  Wait(ui, [&] { return fixture->complete || fixture->export_restored; }, "The export approval was not restored");
  if (fixture->failure) std::rethrow_exception(fixture->failure);
  auto return_to_chat = ui.Find(ButtonText("Back to conversation"));
  if (return_to_chat.Exists() && return_to_chat.One().in_viewport) return_to_chat.Tap();
  Wait(ui, [&] { return approve.Count() == 1 && approve.One().enabled && approve.One().in_viewport; },
      "The restored export approval could not be reached");
  approve.Tap();
  Wait(ui, [&] { return fixture->complete; }, "The restored PowerPoint export did not settle", 30s);
  if (fixture->failure) std::rethrow_exception(fixture->failure);
}

void VerifyMessageSideChat(const Application& application) {
  constexpr Size wide_viewport{1080.0F, 900.0F};
  constexpr Size narrow_viewport{420.0F, 620.0F};
  UiTest preview(application, {.viewport = wide_viewport});
  const std::string excerpt = "\xe6\x96\xb9\xe6\xa1\x88";
  const auto original = "Before " + excerpt + " after D:/profiles/" + std::string(180, 'x') + "/project/summary.json";
  SendNewConversation(preview, original);
  Wait(preview, [&] { return MessageText(preview, original).has_value() && !preview.Find(UiSelector::Key("agent-chat-stop")).Exists(); },
      "The finished source message was not selectable");
  auto composer = preview.Find(UiSelector::Key("composer"));
  composer.Tap();
  composer.ReplaceText("Keep the main draft");
  auto source = MessageText(preview, original).value();
  if (source.One().bounds.height <= 24.0F)
    throw std::runtime_error("A transcript line containing a long path did not wrap");
  SelectHistoryText(preview, source, {7, 9});
  preview.PressKey(Key::Backspace);
  if (source.One().text != original || preview.ActiveTextInput())
    throw std::runtime_error("Backspace edited a sent message");
  const auto history = preview.Find(UiSelector::Key("agent-chat-history"));
  const auto actions = preview.Find(UiSelector::Key("message-selection-actions"));
  auto side_chat = preview.Find(ButtonText("Side chat"));
  Wait(preview, [&] {
    if (!actions.Exists() || !actions.Find(ButtonText("Side chat")).Exists() || !side_chat.One().in_viewport) return false;
    const auto message = source.One().bounds;
    const auto command = side_chat.One().bounds;
    return !history.Find(UiSelector::Key("message-selection-actions")).Exists() &&
        (std::abs(command.y + command.height - message.y) < 22.0F ||
            std::abs(command.y - (message.y + message.height)) < 22.0F);
  }, "The selection actions did not float next to the source");
  SelectHistoryText(preview, source, {7, 7});
  Wait(preview, [&] { return !actions.Exists(); }, "A collapsed selection retained its actions");
  SelectHistoryText(preview, source, {7, 9});
  Wait(preview, [&] { return side_chat.Exists() && side_chat.One().in_viewport; }, "Reselecting did not restore side chat");
  side_chat.Tap();
  auto question = preview.Find(UiSelector::Key("side-chat-question"));
  auto pane = preview.Find(UiSelector::Key("side-chat-pane"));
  const auto close_side = pane.Find(UiSelector::Key("side-chat-close"));
  Wait(preview, [&] { return pane.Exists() && question.Exists() && question.One().focused &&
      question.One().bounds.width >= pane.One().bounds.width - 64.0F &&
      source.One().in_viewport && composer.One().in_viewport &&
      composer.One().bounds.x + composer.One().bounds.width <= pane.One().bounds.x; },
      "Side chat did not open next to the visible conversation and focus its question");
  const auto splitters = [&] {
    auto handles = preview.FindSemantics(UiSemanticSelector::Role(SemanticRole::Separator)).All();
    std::erase_if(handles, [](const auto& handle) { return handle.offscreen || handle.bounds.height < 400.0F; });
    std::ranges::sort(handles, [](const auto& first, const auto& second) { return first.bounds.x < second.bounds.x; });
    return handles;
  };
  const auto drag = [&](std::size_t index, float distance) {
    const auto handles = splitters();
    if (handles.size() != 2) throw std::runtime_error("The wide workbench did not expose two resize handles");
    const auto bounds = handles[index].bounds;
    const Point start{bounds.x + bounds.width / 2.0F, bounds.y + bounds.height / 2.0F};
    preview.Drag(start, {start.x + distance, start.y}, {.pointer = {.device_kind = PointerDeviceKind::Mouse}});
  };
  const auto initial_handles = splitters();
  if (initial_handles.size() != 2) throw std::runtime_error("The wide workbench did not expose two resize handles");
  const auto initial_left_divider = initial_handles.front().bounds.x;
  const auto before_resize = PreviewShellCompositionCountForTest();
  drag(0, 36.0F);
  if (PreviewShellCompositionCountForTest() != before_resize)
    throw std::runtime_error("Resizing the sidebar recomposed the workbench");
  const auto moved_handles = splitters();
  if (moved_handles.size() != 2 || moved_handles.front().bounds.x < initial_left_divider + 30.0F)
    throw std::runtime_error("Dragging the left divider did not resize navigation");
  const auto resized_left_divider = moved_handles.front().bounds.x;
  const auto initial_side_width = pane.One().bounds.width;
  drag(1, 30.0F);
  const auto resized_side_width = pane.One().bounds.width;
  const auto resized_handles = splitters();
  if (resized_side_width > initial_side_width - 24.0F || resized_handles.size() != 2 ||
      std::abs(resized_handles.front().bounds.x - resized_left_divider) > 1.0F)
    throw std::runtime_error("Dragging the right divider did not resize side chat independently");
  composer.Tap();
  if (!composer.One().focused || composer.One().value != "Keep the main draft" || !pane.Exists())
    throw std::runtime_error("The main composer was not interactive while side chat was open");
  FocusPreviewEditor(preview, question, "The question editor did not accept focus");
  question.ReplaceText("Explain the excerpt");
  preview.PressKey(Key::Enter, {.shift = true});
  if (question.One().value != "Explain the excerpt\n" || pane.Find(UiSelector::Key("side-chat-composer")).Exists())
    throw std::runtime_error("The side chat question did not keep the main composer's multiline editing behavior");
  question.ReplaceText("Explain the excerpt");
  close_side.Tap();
  Wait(preview, [&] { return !pane.Exists() && side_chat.Exists() && side_chat.One().focused; },
      "Closing the draft did not restore its original selection and action focus");
  SelectHistoryText(preview, source, {0, 6});
  TapControl(preview, ButtonText("Side chat"), "The new selection did not offer side chat");
  Wait(preview, [&] { return question.Exists() && question.One().focused && question.One().value == ""; },
      "A different selection inherited the previous side-chat draft");
  close_side.Tap();
  Wait(preview, [&] { return !pane.Exists(); }, "The second draft did not close");
  SelectHistoryText(preview, source, {7, 9});
  TapControl(preview, ButtonText("Side chat"), "The original selection did not offer side chat");
  Wait(preview, [&] { return question.Exists() && question.One().focused && question.One().value == "Explain the excerpt"; },
      "Reopening the original selection did not restore its question draft");
  preview.PressKey(Key::Enter);
  const auto answer = "Selected text: " + excerpt;
  Wait(preview, [&] { return MessageText(preview, answer).has_value(); }, "The assistant did not receive the exact selected text");
  auto whole = preview.Find(UiSelector::Key("side-chat-return-reply"));
  auto attachment = preview.Find(ButtonText("Remove conclusion"));
  auto follow_up = pane.Find(UiSelector::Key("agent-chat-composer"));
  const auto follow_up_field = pane.Find(UiSelector::Key("side-chat-composer"));
  Wait(preview, [&] { return whole.Exists() && whole.One().in_viewport && follow_up.Exists() &&
      follow_up.One().bounds.y + follow_up.One().bounds.height <= pane.One().bounds.y + pane.One().bounds.height; },
      "The completed reply and follow-up input did not fit the side chat pane");
  Wait(preview, [&] { return follow_up_field.Exists() && follow_up_field.One().focused; },
      "The completed initial question did not focus the follow-up editor");
  follow_up_field.ReplaceText("Keep this follow-up draft");
  preview.SetWindowMetrics({.viewport = narrow_viewport});
  Wait(preview, [&] { return follow_up_field.Exists() && follow_up_field.One().in_viewport &&
      follow_up_field.One().value == "Keep this follow-up draft" && (!composer.Exists() || !composer.One().in_viewport); },
      "Narrowing the window did not keep the active side chat and its draft");
  preview.SetWindowMetrics({.viewport = wide_viewport});
  Wait(preview, [&] {
    const auto handles = splitters();
    return handles.size() == 2 && composer.Exists() && composer.One().in_viewport && whole.One().in_viewport &&
        follow_up_field.One().value == "Keep this follow-up draft" &&
        std::abs(pane.One().bounds.width - resized_side_width) < 1.0F &&
        std::abs(handles.front().bounds.x - resized_left_divider) < 1.0F;
  }, "Widening the window did not restore the split conversation and its pane widths");
  whole.Tap();
  Wait(preview, [&] { return !pane.Exists() && attachment.Exists() && preview.Find(UiSelector::Text(answer)).Exists() &&
      composer.Exists() && composer.One().focused && composer.One().value == "Keep the main draft"; },
      "The complete reply was not returned to the existing focused draft");
  attachment.Tap();
  Wait(preview, [&] { return !attachment.Exists() && MessageText(preview, original).has_value(); }, "The conclusion could not be removed");
  preview.Find(UiSelector::Key("new-conversation")).Tap();
  Wait(preview, [&] { return preview.Find(UiSelector::Key("new-conversation-composer")).Exists(); },
      "The main conversation did not switch away");
  preview.Find(UiSelector::Key("session-directory")).Find(UiSelector::Key("session-title")).Tap();
  Wait(preview, [&] { return MessageText(preview, original).has_value(); }, "The main conversation did not reopen");
  preview.SetWindowMetrics({.viewport = narrow_viewport});
  Wait(preview, [&] {
    const auto editor = MessageText(preview, original);
    if (!editor) return false;
    const auto bounds = editor->One().bounds;
    return bounds.x >= 0.0F && bounds.x + bounds.width <= narrow_viewport.width;
  }, "The source message did not enter the compact layout");
  source = MessageText(preview, original).value();
  SelectHistoryText(preview, source, {7, 9});
  Wait(preview, [&] { return side_chat.Exists() && side_chat.One().in_viewport; },
      "The original message could not reopen its side chat");
  side_chat.Tap();
  Wait(preview, [&] {
    return MessageText(preview, answer).has_value() && pane.Exists() && follow_up.Exists() && follow_up.One().in_viewport &&
        pane.One().bounds.width >= narrow_viewport.width - 1.0F && (!composer.Exists() || !composer.One().in_viewport) &&
        follow_up.One().visible_bounds.width >= follow_up.One().bounds.width - 1.0F &&
        follow_up_field.One().focused && follow_up_field.One().value == "Keep this follow-up draft";
  }, "The compact side chat did not restore its reply and full-width input");
  auto reply = MessageText(preview, answer).value();
  SelectHistoryText(preview, reply, {15, 17});
  auto bring_back = preview.Find(UiSelector::Key("side-chat-return-selection"));
  Wait(preview, [&] { return bring_back.Exists() && bring_back.One().in_viewport; },
      "The selected reply did not offer a visible return action");
  bring_back.Tap();
  Wait(preview, [&] {
    return attachment.Exists() && !preview.Find(UiSelector::Key("side-chat-composer")).Exists();
  }, "The conclusion did not return to the main draft");
  Wait(preview, [&] { return composer.Exists() && composer.One().in_viewport && composer.One().focused; },
      "The compact main draft did not receive focus after side chat");
  composer.ReplaceText("Use the selected conclusion");
  preview.Find(ButtonText("Send")).Tap();
  Wait(preview, [&] { return !attachment.Exists(); }, "Submitting the conclusion did not clear its draft attachment");
}

void VerifyCrossMessageSelection(const Application& application) {
  UiTest preview(application, {.viewport = {1080.0F, 900.0F}});
  const std::string prefix = "Earlier text ";
  const std::string tail = "\xf0\x9f\x93\x8c\xe6\x96\xb9\xe6\xa1\x88";
  const auto input = prefix + tail;
  const auto response = "Received: " + input;
  auto create = preview.Find(UiSelector::Key("new-conversation"));
  Wait(preview, [&] { return create.Exists(); }, "The new conversation action was unavailable");
  create.Tap();
  SendNewConversation(preview, input);
  Wait(preview, [&] { return MessageText(preview, response).has_value(); }, "The response was not selectable");
  const auto select_range = [&] {
    auto last = MessageText(preview, response).value();
    SelectHistoryText(preview, last, {0, 8});
    TapFormButton(preview, "Extend selection");
    Wait(preview, [&] { return ShowsText(preview, "Select the other end of the range"); }, "The range did not keep its first end");
    auto first = MessageText(preview, input).value();
    SelectHistoryText(preview, first,
        {TextEditingValue::FromText(prefix).selection.active, TextEditingValue::FromText(input).selection.active});
    Wait(preview, [&] { return !ShowsText(preview, "Select the other end of the range") &&
        preview.Find(ButtonText("Cancel range")).Exists(); }, "Completing the range left the endpoint prompt visible");
  };
  select_range();
  TapControl(preview, ButtonText("Side chat"), "The extended range did not offer side chat");
  auto pane = preview.Find(UiSelector::Key("side-chat-pane"));
  auto sources = pane.Find(UiSelector::Key("side-chat-source"));
  auto question = pane.Find(UiSelector::Key("side-chat-question"));
  Wait(preview, [&] { return question.Exists() && question.One().focused && sources.Find(UiSelector::Text("2 selected passages")).Exists(); },
      "The two-fragment side chat did not open");
  const auto earlier = sources.Find(UiSelector::Text(tail));
  const auto later = sources.Find(UiSelector::Text("Received"));
  if (!earlier.Exists() || !later.Exists() || earlier.One().bounds.y >= later.One().bounds.y)
    throw std::runtime_error("The reverse selection did not preview exact fragments in reading order");
  question.ReplaceText("What is in the range?");
  pane.Find(UiSelector::Key("chat-send/Send")).Tap();
  const auto answer = "Selected text: " + tail + "\nSelected text: Received";
  Wait(preview, [&] { return ShowsText(preview, answer) ||
      (ShowsText(preview, "Selected text: " + tail) && ShowsText(preview, "Selected text: Received")); },
      "The model did not receive both exact fragments in reading order");
  auto bring_back = pane.Find(UiSelector::Key("side-chat-return-reply"));
  Wait(preview, [&] { return bring_back.Exists() && bring_back.One().in_viewport; }, "The multi-source reply could not be returned");
  bring_back.Tap();
  auto composer = preview.Find(UiSelector::Key("composer"));
  Wait(preview, [&] { return !pane.Exists() && composer.Exists() && composer.One().focused &&
      preview.Find(ButtonText("Remove conclusion")).Exists() && !preview.Find(ButtonText("Cancel range")).Exists(); },
      "Returning the conclusion did not focus the draft after closing the range");
  select_range();
  TapFormButton(preview, "Quote");
  auto quote = preview.Find(ButtonText("Remove quote"));
  Wait(preview, [&] { return quote.Exists() && composer.One().focused && ShowsText(preview, tail + "\nReceived") &&
      !ShowsText(preview, "Select the other end of the range"); }, "The quote did not retain both excerpts in the main draft");
  composer.ReplaceText("Use the range and conclusion");
  TapFormButton(preview, "Send");
  Wait(preview, [&] { return !quote.Exists() && !preview.Find(ButtonText("Remove conclusion")).Exists(); },
      "Submitting the range and conclusion did not clear their draft references");
}

constexpr auto queued_slide_excerpt = "Brief & revise <option>";
constexpr auto queued_slide_input = "Use the slide three conclusion";

void QueuePresentationConclusion(const File& root) {
  if (root.Exists()) throw std::runtime_error("Use a fresh PowerPoint side chat directory");
  const auto output = root.Child("exports").Child("Presentation.pptx");
  const Application application{App, {.application_hooks = {MakePreviewInstaller(root.Child("sessions.sqlite3"), false)}}};
  PreparePresentation(application, output);
  UiTest preview(application, {.viewport = {1080.0F, 920.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  auto conversation = PendingConversation(preview, "Product rollout");
  Wait(preview, [&] { return conversation.Exists(); }, "The presentation did not recover its export approval");
  conversation.Tap();
  const auto card = ReviewCard("Review artifact v1");
  auto review = preview.Find(card);
  Wait(preview, [&] { return review.Count() == 1; }, "The staged presentation could not be reviewed before export");
  if (!review.One().in_viewport)
    review = preview.Find(UiSelector::Key("agent-chat-history")).ScrollUntil(card, {.step = {0.0F, -95.0F}});
  review.Tap();
  TapFormButton(preview, "Next slide");
  TapFormButton(preview, "Next slide");
  auto excerpt = preview.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
      UiSemanticSelector::Label(queued_slide_excerpt)));
  Wait(preview, [&] { return excerpt.Count() == 1 && excerpt.One().enabled; }, "The staged excerpt was not selectable");
  excerpt.PerformSemanticAction({SemanticActionKind::Activate, {}});
  AskAboutSelection(preview, queued_slide_excerpt);
  auto attachment = preview.Find(ButtonText("Remove conclusion"));
  Wait(preview, [&] { return attachment.Exists() && ShowsText(preview, queued_slide_excerpt); },
      "The slide conclusion was not in the export conversation's draft");
  auto composer = preview.Find(UiSelector::Key("composer"));
  composer.Tap();
  composer.ReplaceText(queued_slide_input);
  TapControl(preview, UiSelector::Key("send-mode"), "Send mode during export approval");
  auto queue = preview.Find(UiSelector::Text("Queue"));
  Wait(preview, [&] { return queue.Exists() && queue.One().enabled; }, "Queue mode was not offered during export approval");
  queue.Tap({.device_kind = PointerDeviceKind::Mouse});
  const auto enqueue = preview.Find(ButtonText("Queue message"));
  Wait(preview, [&] { return !queue.Exists() && enqueue.Exists() && enqueue.One().enabled; }, "Queue mode did not settle");
  enqueue.Tap({.device_kind = PointerDeviceKind::Mouse});
  Wait(preview, [&] { return ShowsText(preview, "1 queued") && !attachment.Exists(); }, "The slide conclusion was not accepted into the queue");
  if (output.Exists()) throw std::runtime_error("Queueing the conclusion bypassed the original export approval");
}

void ResumePresentationConclusion(const File& root) {
  const auto database = root.Child("sessions.sqlite3");
  if (!database.Exists()) throw std::runtime_error("Use the same PowerPoint side chat directory for resume");
  const auto output = root.Child("exports").Child("Presentation.pptx");
  const Application application{App, {.application_hooks = {MakePreviewInstaller(database, false)}}};
  UiTest preview(application, {.viewport = {1080.0F, 920.0F},
      .resource_provider = std::make_shared<PreviewTestResources>()});
  auto conversation = PendingConversation(preview, "Product rollout");
  Wait(preview, [&] { return conversation.Exists(); }, "The export approval was lost when relaunching");
  conversation.Tap();
  Wait(preview, [&] { return ShowsText(preview, "1 queued") && ShowsText(preview, "Export PowerPoint"); },
      "The queued slide conclusion did not recover with the original export approval");
  if (output.Exists()) throw std::runtime_error("The original export ran before approval");
  TapFormButton(preview, "Approve");
  Wait(preview, [&] {
    return output.Exists() && !ShowsText(preview, "1 queued") && preview.Find(ReviewCard("Review artifact v1")).Exists() &&
        ShowsText(preview, queued_slide_input) && preview.Find(UiSelector::Text(queued_slide_excerpt)).Count() == 1;
  }, "The recovered queue did not deliver the original slide conclusion exactly once");
}

void VerifyModelCatalog(std::string url) {
  std::exception_ptr failure;
  bool finished = false;
  const Application app{[]() -> View { return Text("GanWork model catalog acceptance"); },
      {.application_hooks = {[&](ApplicationContext&) {
        const auto host = UseApplication();
        auto client = std::make_shared<HttpClient>();
        UseApplicationTaskScope().Launch([&, host, client]() -> Task<void> {
          try {
            auto catalog = LiveTake(co_await agentkit_preview::DiscoverModels(
                {.base_url = url, .protocol = "chat-completions", .provider = "compatible", .api_key = "catalog-check-key"}, client));
            const auto rich = std::ranges::find(catalog, "catalog-long", &agentkit_preview::DiscoveredModel::id);
            const auto basic = std::ranges::find(catalog, "catalog-basic", &agentkit_preview::DiscoveredModel::id);
            if (catalog.size() != 2 || rich == catalog.end() || basic == catalog.end())
              throw std::runtime_error("The model catalog did not merge and deduplicate all pages");
            if (rich->limits.context_window != 65536 || rich->limits.max_output_tokens != 8192 || rich->limits.max_input_tokens)
              throw std::runtime_error("The model catalog did not preserve the token-limit fields");
            if (basic->limits.context_window || basic->limits.max_input_tokens || basic->limits.max_output_tokens)
              throw std::runtime_error("The model catalog assigned a guessed limit");
            finished = true;
          } catch (...) { failure = std::current_exception(); }
          host.Quit();
        });
      }}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!finished) throw std::runtime_error("The native model catalog test did not finish");
}

void VerifyLiveSettings(const File& root, const std::string& url, const std::string& model,
                        const std::string& second_url, const std::string& second_model) {
  if (root.Child("sessions.sqlite3").Exists() || root.Child("settings.json").Exists() || !root.CreateDirectories())
    throw std::runtime_error("Use a fresh Preview settings acceptance directory");
  const auto database = root.Child("sessions.sqlite3");
#ifdef _WIN32
  const auto* fixture_key = std::getenv("AGENTKIT_PREVIEW_TEST_API_KEY");
#else
  const char* fixture_key = nullptr;
#endif
  const bool authenticate = fixture_key && *fixture_key;
  constexpr auto key_reference = "${AGENTKIT_PREVIEW_TEST_API_KEY}";
  const auto open_settings = [](UiTest& ui) {
    auto open = ui.Find(UiSelector::Key("open-settings"));
    Wait(ui, [&] { return open.Exists(); }, "Settings did not become available");
    open.Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("preview-settings")).Exists(); }, "Settings did not open");
  };
  const auto fill = [](UiTest& ui, const char* key, const std::string& value) {
    const auto target = UiSelector::Key(key);
    auto field = ui.Find(target);
    Wait(ui, [&] { return field.Exists(); }, key);
    if (!field.One().in_viewport) field = ui.Find(UiSelector::Key("settings-scroll")).ScrollUntil(target, {.step = {0, 100}});
    field.Tap();
    field.ReplaceText(value);
  };
  const auto select = [](UiTest& ui, const char* key, const std::string& label) {
    try {
      const auto target = UiSelector::Key(key);
      auto field = ui.Find(target);
      Wait(ui, [&] { return field.Exists(); }, key);
      if (!field.One().in_viewport) field = ui.Find(UiSelector::Key("settings-scroll")).ScrollUntil(target, {.step = {0, 100}});
      field.Tap();
      auto option = ui.Find(UiSelector::Text(label));
      Wait(ui, [&] { return option.Exists() && option.One().in_viewport; }, "The requested setting option did not open");
      option.Tap();
    } catch (const std::exception& error) {
      throw std::runtime_error(std::string(key) + ": " + error.what());
    }
  };
  constexpr auto session_title = "Workbench model check";
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, true)}}};
    UiTest ui(application, {.viewport = {1440.0F, 960.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    open_settings(ui);
    const auto form = ui.Find(UiSelector::Key("settings-content")).One().bounds;
    const auto save_button = ui.Find(UiSelector::Key("settings-save")).One().bounds;
    const auto back_button = ui.Find(UiSelector::Key("close-settings")).One().bounds;
    if (std::abs(form.x + form.width - save_button.x - save_button.width) > 2.0F ||
        std::abs(form.x - back_button.x) > 2.0F)
      throw std::runtime_error("The settings actions did not align with the form");
    const auto navigation = ui.Find(UiSelector::Key("workbench-navigation"));
    const auto settings = ui.Find(UiSelector::Key("preview-settings"));
    Wait(ui, [&] {
      return navigation.Exists() && navigation.One().in_viewport &&
          settings.One().bounds.x >= navigation.One().bounds.x + navigation.One().bounds.width - 1.0F;
    }, "Opening settings hid or covered the desktop conversation list");
    for (const auto& [base, name] : {std::pair{url, model}, std::pair{second_url, second_model}}) {
      ui.Find(UiSelector::Key("settings-add-model")).Tap();
      fill(ui, "add-model-url", base);
      fill(ui, "add-model-id", name);
      const auto save = ui.Find(UiSelector::Key("save-model"));
      const auto key = ui.Find(UiSelector::Key("add-model-key"));
      const auto key_semantics = ui.FindSemantics(UiSemanticSelector::Label("API Key"));
      Wait(ui, [&] { return key_semantics.Exists() && key_semantics.One().secure; }, "The API key field was not secure");
      if (authenticate) {
        if (name == model) {
          fill(ui, "add-model-key", "${INVALID-NAME}");
          save.Tap();
          Wait(ui, [&] { return ui.Find(UiSelector::Key("add-model-error")).Exists(); },
              "An invalid API key reference was accepted");
        }
        fill(ui, "add-model-key", name == model ? fixture_key : key_reference);
        if (key.One().value.has_value() || !key_semantics.One().value.empty()) {
          throw std::runtime_error("The API key was exposed to UI inspection");
        }
      }
      save.Tap();
      Wait(ui, [&] { return !ui.Find(UiSelector::Key("add-model-dialog")).Exists(); }, "The model was not saved");
    }
    select(ui, "settings-daily-model", model);
    select(ui, "settings-review-model", second_model);
    ui.Find(UiSelector::Key("settings-section-personalization")).Tap();
    select(ui, "settings-reply-tone", "Concise");
    fill(ui, "settings-instructions", "Use plain language and keep replies under two sentences.");
    ui.SetWindowMetrics({.viewport = {520.0F, 550.0F}});
    auto appearance = ui.Find(UiSelector::Key("settings-section-appearance"));
    auto model_section = ui.Find(UiSelector::Key("settings-section-models"));
    Wait(ui, [&] { return ui.Find(UiSelector::Key("open-navigation")).Exists() &&
        appearance.Exists() && appearance.One().in_viewport && model_section.Exists() &&
        std::abs(appearance.One().bounds.y - model_section.One().bounds.y) < 1.0F; },
        "Settings navigation was not visible at compact width");
    appearance.Tap();
    select(ui, "settings-theme", "Light");
    ui.Find(UiSelector::Key("settings-save")).Tap();
    Wait(ui, [&] { return root.Child("settings.json").Exists(); }, "Settings were not persisted");
    ui.Find(UiSelector::Key("open-navigation")).Tap();
    auto new_conversation = navigation.Find(UiSelector::Key("new-conversation"));
    Wait(ui, [&] {
      if (!new_conversation.Exists()) return false;
      const auto button = new_conversation.One();
      return button.in_viewport && button.visible_bounds.width >= button.bounds.width - 1.0F;
    }, "The compact navigation did not open over settings");
    new_conversation.Tap({.device_kind = PointerDeviceKind::Mouse});
    Wait(ui, [&] {
      const auto composer = ui.Find(UiSelector::Key("new-draft-composer"));
      return composer.Exists() && composer.One().in_viewport;
    }, "The conversation list did not return from settings to a new draft");
  }
#ifdef _WIN32
  if (authenticate) {
    const auto profiles = root.Child("models").ListChildren();
    if (!profiles.Succeeded()) throw std::runtime_error("Could not verify the saved model credentials");
    bool protected_key = false;
    bool environment_key = false;
    for (const auto& profile : profiles.Value()) {
      const auto raw = profile.ReadString();
      if (!raw.Succeeded() || raw->find(fixture_key) != std::string::npos) {
        throw std::runtime_error("The model profile contained an unprotected API key or was unreadable");
      }
      const auto record = nlohmann::json::parse(raw.Value());
      if (record.at("model") == model) {
        const auto& encrypted = record.at("protected_api_key");
        protected_key = encrypted.is_array() && !encrypted.empty() && !record.contains("api_key_reference");
      } else if (record.at("model") == second_model) {
        environment_key = record.value("api_key_reference", std::string{}) == key_reference && !record.contains("protected_api_key");
      }
    }
    if (!protected_key || !environment_key) throw std::runtime_error("Model profiles did not save the selected credential types");
  }
#endif
  const auto file = root.Child("settings.json").ReadString();
  if (!file.Succeeded()) throw std::runtime_error("Could not read the saved settings");
  const auto saved = nlohmann::json::parse(file.Value());
  const auto profiles = root.Child("models").ListChildren();
  if (!profiles.Succeeded()) throw std::runtime_error("Could not read the configured models");
  const auto has_model = [&](const char* role, const std::string& expected) {
    const auto& configured = saved.at(role);
    return std::ranges::any_of(profiles.Value(), [&](const File& file) {
      const auto raw = file.ReadString();
      if (!raw.Succeeded()) return false;
      const auto record = nlohmann::json::parse(raw.Value());
      return record.at("model") == expected && record.at("profile_id") == configured.at("id") &&
          record.at("revision") == configured.at("version");
    });
  };
  if (!has_model("daily_model", model) || !has_model("review_model", second_model) ||
      saved.at("appearance") != 1 || saved.at("tone") != 1 ||
      saved.at("instructions") != "Use plain language and keep replies under two sentences.") {
    throw std::runtime_error("The settings retained a different theme, tone, or model role");
  }
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, true)}}};
    UiTest ui(application, {.viewport = {1080.0F, 960.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    auto picker = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::Button), UiSemanticSelector::Label("Model")));
    Wait(ui, [&] { return picker.Exists(); }, "Conversation options did not mount after restart");
    if (picker.One().value.find(model) == std::string::npos) {
      throw std::runtime_error("The daily model was not selected after restart");
    }
    const auto heading = ui.Find(UiSelector::Key("new-conversation-heading"));
    const auto composer = ui.Find(UiSelector::Key("new-draft-composer"));
    const auto context = ui.Find(UiSelector::Key("draft-choices"));
    const auto main = ui.Find(UiSelector::Key("preview-content"));
    const auto draft_fits = [&] {
      if (!heading.Exists() || !composer.Exists() || !context.Exists() || !main.Exists()) return false;
      const auto box = composer.One();
      const auto title = heading.One();
      const auto controls = context.One();
      const auto bounds = main.One().bounds;
      const auto bottom_gap = bounds.y + bounds.height - box.bounds.y - box.bounds.height;
      return title.in_viewport && box.in_viewport && controls.in_viewport &&
          std::abs(title.bounds.x - box.bounds.x) < 1.0F &&
          title.bounds.y + title.bounds.height <= controls.bounds.y &&
          controls.bounds.y + controls.bounds.height <= box.bounds.y && bottom_gap >= 0.0F && bottom_gap < 28.0F &&
          box.visible_bounds.width >= box.bounds.width - 1.0F &&
          controls.visible_bounds.width >= controls.bounds.width - 1.0F;
    };
    Wait(ui, draft_fits, "The desktop draft did not keep the composer at the bottom");
    ui.SetWindowMetrics({.viewport = {760.0F, 650.0F}});
    Wait(ui, draft_fits, "The medium draft did not keep the composer at the bottom");
    ui.SetWindowMetrics({.viewport = {520.0F, 550.0F}});
    Wait(ui, [&] { return draft_fits() && ui.Find(UiSelector::Key("open-navigation")).Exists(); },
        "The compact draft did not fit beside the navigation entry");
    TapControl(ui, UiSelector::Key("Check Markdown references"), "Draft starter");
    if (ui.Find(UiSelector::Key("new-conversation-composer")).One().value.value_or("").find("UTF-8") == std::string::npos)
      throw std::runtime_error("The draft starter did not prefill the composer");
    if (!ui.Find(UiSelector::Key("run-model")).Exists() || !ui.Find(UiSelector::Key("run-permissions")).Exists() ||
        !ui.Find(UiSelector::Key("draft-assistant")).Exists()) {
      throw std::runtime_error("The draft controls were not available directly");
    }
  }
  const auto expected_model = saved.at("daily_model").at("id").get<std::string>();
  const auto workspace = root.Child("workspace");
  if (!workspace.CreateDirectories()) throw std::runtime_error("Could not initialize the live test workspace");
  std::exception_ptr failure;
  bool completed = false;
  auto drive = [&](auto started, auto, auto project) -> Task<void> {
    const auto application = UseApplication();
    try {
      auto runtime = LiveTake(std::move(started));
      auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
          .options = {.agent = agentkit_preview::GeneralAgent, .project = std::move(project), .title = session_title}}));
      auto session = LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
      std::size_t streamed_bytes = 0;
      bool streamed_growth = false;
      auto watching = LiveTake(co_await session->ObserveAsync([&](auto snapshot) {
        if (!snapshot.Succeeded()) return;
        for (const auto& message : snapshot.Value()->messages) {
          if (message.author != kit::MessageAuthor::Agent || message.state != kit::MessageState::Streaming) continue;
          for (const auto& block : message.blocks) {
            if (const auto* text = std::get_if<kit::TextBlock>(&block.body); text && text->text.size() > streamed_bytes) {
              streamed_growth |= streamed_bytes != 0;
              streamed_bytes = text->text.size();
            }
          }
        }
      }));
      LiveTake(co_await session->SendAsync(kit::NewCommandId(), {.text = "Explain how bubble sort works in five short sentences."}));
      const auto deadline = std::chrono::steady_clock::now() + 45s;
      while (std::chrono::steady_clock::now() < deadline) {
        const auto snapshot = session->Snapshot();
        if (snapshot && !snapshot->summary.active_run && !snapshot->runs.empty()) {
          const auto& run = snapshot->runs.back();
          if (run.failure) throw std::runtime_error(run.failure->message);
          if (run.model.id.value != expected_model || run.state != kit::RunState::Succeeded ||
              run.usage.model_turns != 2 || !streamed_growth || snapshot->messages.size() != 2 ||
              snapshot->messages.back().state != kit::MessageState::Complete) {
            throw std::runtime_error("The restored daily model did not stream one completed answer after routing");
          }
          completed = true;
          break;
        }
        co_await Delay(30ms);
      }
      LiveTake(co_await runtime->CloseAsync());
    } catch (...) { failure = std::current_exception(); }
    application.Quit();
  };
  const Application native{App, {
      .window = {.title = "AgentKit Settings Live Acceptance", .initial_size = {1080.0F, 760.0F},
          .chrome_mode = WindowChromeMode::Custom},
      .application_hooks = {MakeConfiguredPreviewTestInstaller(database, workspace, File(AGENTKIT_PREVIEW_CTEST), std::move(drive))}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!completed) throw std::runtime_error("The native model request did not finish");
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, true)}}};
    UiTest ui(application, {.viewport = {1080.0F, 760.0F}, .resource_provider = std::make_shared<PreviewTestResources>()});
    auto draft = ui.Find(UiSelector::Key("new-draft-composer"));
    auto session = ui.Find(UiSelector::Key("session-directory")).Find(UiSelector::Text(session_title));
    Wait(ui, [&] { return draft.Exists() && session.Exists() && session.One().in_viewport; },
        "The completed real conversation was missing from the desktop workbench");
    const auto draft_box = draft.One().bounds;
    session.Tap();
    auto composer = ui.Find(UiSelector::Key("agent-chat-composer"));
    Wait(ui, [&] { return composer.Exists() && composer.One().in_viewport; }, "The saved conversation did not open");
    const auto chat_box = composer.One().bounds;
    if (std::abs(draft_box.x - chat_box.x) >= 1.0F || std::abs(draft_box.width - chat_box.width) >= 1.0F ||
        std::abs(draft_box.y + draft_box.height - chat_box.y - chat_box.height) >= 1.0F) {
      throw std::runtime_error("The composer moved sideways or lost its bottom alignment when opening a conversation");
    }
    const auto user = ui.Find(UiSelector::Key("chat-user-bubble"));
    const auto agent = ui.Find(UiSelector::Key("chat-agent-bubble"));
    Wait(ui, [&] { return user.Exists() && agent.Exists() && user.One().in_viewport && agent.One().in_viewport; },
        "The real conversation did not render both chat bubbles");
    if (user.One().bounds.x <= agent.One().bounds.x + 30.0F)
      throw std::runtime_error("The user and assistant messages were not aligned to opposite sides");
  }
}

void VerifyExtensions(const File& root, const std::string& endpoint, std::optional<agentkit_preview::McpProgram> program = {}) {
  const auto database = root.Child("sessions.sqlite3");
  const auto package = root.Child("release-notes");
  if (!package.CreateDirectories() || !package.Child("references").CreateDirectories())
    throw std::runtime_error("Could not create the Skill package fixture");
  const auto file = package.Child("SKILL.md");
  const auto reference = package.Child("references").Child("checklist.md");
  constexpr auto header = "---\nname: release-notes\ndescription: >-\n  Check the release notes.\n---\n";
  WriteFixture(file, std::string(header) + "Use the first release checklist.");
  WriteFixture(reference, "Check the version.");
  std::exception_ptr failure;
  bool completed = false;
  {
    const Application import{[]() -> View { return Spacer(); },
        {.window = {.activatable = false}, .quit_on_last_window_closed = false,
         .application_hooks = {[&](ApplicationContext&) {
          const auto app = UseApplication();
          UseApplicationTaskScope().Launch([&, app]() -> Task<void> {
            try {
              agentkit_preview::ImportedSkillSource source(root.Child("skills.json"));
              LiveTake(co_await source.Import(package));
              const auto first = source.Entries().at(0).summary.ref;
              WriteFixture(file, std::string(header) + "Use the revised release checklist.");
              LiveTake(co_await source.Import(package));
              const auto next = source.Entries().at(0).summary.ref;
              const auto previous = LiveTake(co_await source.LoadAsync({}, first));
              if (next.version != first.version + 1 || previous.instructions != "Use the first release checklist." ||
                  previous.resources.size() != 1 ||
                  (co_await source.OpenResourceAsync({}, first, "../SKILL.md")).Succeeded())
                throw std::runtime_error("Skill import did not retain immutable resources and instructions");
              LiveTake(co_await source.SetEnabled(next.id, false));
              if (source.HasEnabled() || (co_await source.LoadAsync({}, first)).Succeeded())
                throw std::runtime_error("Disabling the Skill kept an old version available");
              LiveTake(co_await source.SetEnabled(next.id, true));
              completed = true;
            } catch (...) { failure = std::current_exception(); }
            app.Quit();
          });
        }}}};
    static_cast<void>(RunApplication());
  }
  if (failure) std::rethrow_exception(failure);
  if (!completed) throw std::runtime_error("Skill import test did not finish");

  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, false)}}};
    UiTest ui(application, {.viewport = {1440.0F, 960.0F}});
    const auto tap = [&](const char* key) {
      const auto control = ui.Find(UiSelector::Key(key));
      Wait(ui, [&] { return control.Exists() && control.One().in_viewport && control.One().enabled; }, key);
      control.Tap();
    };
    tap("open-settings");
    tap("settings-section-skills");
    Wait(ui, [&] { return ui.Find(UiSelector::Key("settings-imported-skills")).Exists(); }, "Imported Skill did not reopen in Settings");
    tap("settings-section-mcp");
    tap("settings-add-mcp");
    tap("mcp-server-name");
    ui.Find(UiSelector::Key("mcp-server-name")).ReplaceText("Release tools");
    if (program) {
      tap("mcp-server-transport");
      ui.PressKey(Key::End);
      ui.PressKey(Key::Enter);
      SettlePresentationExit(ui);
      if (endpoint == "current") tap("mcp-server-legacy");
      const auto set = [&](const char* key, const std::string& value) {
        tap(key);
        ui.Find(UiSelector::Key(key)).ReplaceText(value);
      };
      set("mcp-server-executable", program->executable);
      std::string arguments;
      for (const auto& argument : program->arguments) arguments += argument + '\n';
      set("mcp-server-arguments", arguments);
      set("mcp-server-directory", program->directory);
    } else {
      tap("mcp-server-url");
      ui.Find(UiSelector::Key("mcp-server-url")).ReplaceText(endpoint);
      if (endpoint.ends_with("/mcp-legacy")) tap("mcp-server-legacy");
    }
    tap("mcp-server-save");
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("mcp-server-dialog")).Exists(); }, "The MCP server form did not close");
    tap("settings-save");
    tap("close-settings");
    Wait(ui, [&] { return root.Child("settings.json").Exists(); }, "MCP settings were not saved");
  }

  completed = false;
  const Application run{[]() -> View { return Spacer(); },
      {.window = {.activatable = false}, .quit_on_last_window_closed = false,
       .application_hooks = {MakeModelEditingTestInstaller(database, [&](auto started, auto) -> Task<void> {
    const auto app = UseApplication();
    try {
      const auto runtime = LiveTake(std::move(started));
      const auto listed = LiveTake(co_await runtime->ListSkillsAsync({agentkit_preview::GeneralAgent}));
      const auto skill = std::ranges::find_if(listed, [](const auto& item) { return item.ref.source == agentkit_preview::ImportedSkills; });
      if (skill == listed.end() || skill->ref.version != 2) throw std::runtime_error("The updated Skill was not discoverable after restart");
      const auto create = [&](std::string input = "Use the release tools.") -> Task<std::shared_ptr<kit::Conversation>> {
        const auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
            .options = {.agent = agentkit_preview::GeneralAgent, .title = "Extension acceptance"},
            .initial = kit::SendInput{.text = std::move(input), .skills = {skill->ref}}}));
        co_return LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
      };
      constexpr auto title = "Release tools / get_release_count";
      const auto settled = [](const std::shared_ptr<kit::Conversation>& session) -> Task<void> {
        const auto deadline = std::chrono::steady_clock::now() + 12s;
        while (std::chrono::steady_clock::now() < deadline) {
          const auto snapshot = session->Snapshot();
          if (snapshot && !snapshot->runs.empty() && !snapshot->summary.active_run) co_return;
          co_await Delay(25ms);
        }
        throw std::runtime_error("The MCP Run did not settle");
      };
      const auto invalidated = [&](const std::shared_ptr<kit::Conversation>& session, kit::InteractionSnapshot original) -> Task<void> {
        co_await settled(session);
        const auto snapshot = session->Snapshot();
        const auto call = std::get<kit::ToolApproval>(original.body).call;
        const auto item = std::ranges::find(snapshot->interactions, original.id, &kit::InteractionSnapshot::id);
        const auto tool = std::ranges::find(snapshot->tools, call, &kit::ToolCallSnapshot::id);
        if (item == snapshot->interactions.end() || item->state != kit::InteractionState::Invalidated ||
            tool == snapshot->tools.end() || tool->state != kit::ToolCallState::Conflict)
          throw std::runtime_error("The retired MCP binding still had a usable approval");
        const auto late = co_await session->SubmitAsync(kit::NewCommandId(),
            {original.id, original.version, kit::ApprovalDecision::Approve});
        if (late.Succeeded()) throw std::runtime_error("A retired MCP approval could still be used");
      };
      if (program) {
        auto stale = co_await create();
        auto watching = co_await LiveObserve(stale);
        auto old = co_await LiveInteraction(stale, title, {}, 15s);
        WriteFixture(root.Child("mcp-change"), "change");
        co_await invalidated(stale, old);
      }
      auto session = co_await create();
      auto observation = co_await LiveObserve(session);
      auto approval = co_await LiveInteraction(session, title, {}, 15s);
      if (root.Child("mcp-called").Exists()) throw std::runtime_error("The MCP tool ran before approval");
      WriteFixture(root.Child("mcp-approved"), "approved");
      co_await LiveApprove(session, approval);
      co_await LiveRunCompleted(session);
      if (!root.Child("mcp-called").Exists()) throw std::runtime_error("The approved MCP request did not reach the server");
      if (!program) {
        auto context = co_await create("Load the release context.");
        auto observing = co_await LiveObserve(context);
        for (unsigned call = 0; call < 2; ++call) {
          auto request = co_await LiveInteraction(context, "Read MCP context", {}, 15s);
          co_await LiveApprove(context, request);
        }
        co_await LiveRunCompleted(context);
        const auto snapshot = context->Snapshot();
        if (std::ranges::count_if(snapshot->tools, [](const auto& call) {
              return call.tool.id == agentkit_preview::ReadMcpContext && call.state == kit::ToolCallState::Succeeded;
            }) != 2) throw std::runtime_error("The MCP resource and prompt did not reach the model");
      }
      if (program) {
        auto waiting = co_await create();
        auto watching = co_await LiveObserve(waiting);
        auto pending = co_await LiveInteraction(waiting, title, {}, 15s);
        auto changed = co_await create();
        auto observing = co_await LiveObserve(changed);
        auto interrupted = co_await LiveInteraction(changed, title, {}, 15s);
        co_await LiveApprove(changed, interrupted);
        co_await settled(changed);
        const auto snapshot = changed->Snapshot();
        const auto original = std::get<kit::ToolApproval>(interrupted.body).call;
        const auto tool = std::ranges::find(snapshot->tools, original, &kit::ToolCallSnapshot::id);
        if (tool == snapshot->tools.end() || tool->state != kit::ToolCallState::ResultUnknown)
          throw std::runtime_error("MCP process exit lost the original tool call's unknown result");
        const auto retry = co_await changed->RetryAsync(kit::NewCommandId(), snapshot->runs.back().id);
        if (retry.Succeeded() || retry.Error().code != kit::ErrorCode::ResultUnknown)
          throw std::runtime_error("An MCP write with an unknown result could be retried");
        co_await invalidated(waiting, pending);
      }
      LiveTake(co_await runtime->CloseAsync());
      completed = true;
    } catch (...) { failure = std::current_exception(); }
    app.Quit();
  })}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
  if (!completed) throw std::runtime_error("MCP acceptance did not finish");
}

void VerifyModelEditing(const File& root, const std::string& server) {
  const auto database = root.Child("sessions.sqlite3");
  const auto original = server + "/original/v1";
  const auto updated = server + "/updated/v1";
  constexpr auto model = "editable-chat";
  const auto field = [](UiTest& ui, const char* key, const std::string& value, const char* scroll_key = nullptr) {
    auto input = ui.Find(UiSelector::Key(key));
    Wait(ui, [&] { return input.Exists(); }, key);
    if (scroll_key && !input.One().in_viewport)
      input = ui.Find(UiSelector::Key(scroll_key)).ScrollUntil(UiSelector::Key(key), {.step = {0.0F, 80.0F}});
    input.Tap();
    input.ReplaceText(value);
  };
  const auto open_settings = [](UiTest& ui) {
    const auto settings = ui.Find(UiSelector::Key("open-settings"));
    Wait(ui, [&] { return settings.Exists(); }, "The settings shortcut did not mount");
    settings.Tap();
  };
  const auto edit = [](UiTest& ui) {
    const auto button = ui.Find(ButtonText("Edit model"));
    Wait(ui, [&] { return button.Count() == 1 && button.One().in_viewport; }, "The model list did not show one editable profile");
    button.Tap();
  };
  const auto select_last = [](UiTest& ui, const char* key, const char* scroll_key = "settings-scroll") {
    TapControl(ui, UiSelector::Key(key), key, scroll_key);
    ui.PressKey(Key::End);
    ui.PressKey(Key::Enter);
    SettlePresentationExit(ui);
  };
  const auto read_profiles = [&] {
    const auto profiles = root.Child("models").ListChildren();
    if (!profiles.Succeeded()) throw std::runtime_error("Could not read the model revision fixture");
    std::map<kit::Revision, nlohmann::json> records;
    for (const auto& file : profiles.Value()) {
      if (!file.Name().ends_with(".json")) continue;
      const auto raw = file.ReadString();
      if (!raw.Succeeded() || raw->find("revision-fixture-key") != std::string::npos)
        throw std::runtime_error("Model credentials were not protected on disk");
      const auto record = nlohmann::json::parse(raw.Value());
      records.emplace(record.at("revision").get<kit::Revision>(), record);
    }
    return records;
  };
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, true)}}};
    UiTest ui(application, {.viewport = {1440.0F, 960.0F}});
    open_settings(ui);
    ui.Find(UiSelector::Key("settings-add-model")).Tap();
    field(ui, "add-model-url", original);
    field(ui, "add-model-id", model);
    const auto connection = ui.Find(UiSelector::Key("model-connection-status"));
    const auto probe = ui.Find(UiSelector::Key("test-model-connection"));
    field(ui, "add-model-key", "${GANWORK_TEST_UNSET_MODEL_KEY}");
    Wait(ui, [&] { return probe.Exists() && probe.One().enabled && probe.One().in_viewport; }, "The manual connection button was unavailable");
    probe.Tap();
    Wait(ui, [&] { return ShowsText(ui, "The API key environment variable is unset."); },
        "The connection test did not report a missing key");
    if (root.Child("models").Exists() && !read_profiles().empty())
      throw std::runtime_error("Testing the connection saved a model profile");
    field(ui, "add-model-key", "revision-fixture-key-original");
    if (connection.Exists()) throw std::runtime_error("Editing the credentials did not clear the previous connection result");
    ui.Find(UiSelector::Key("advanced-model-limits")).Tap();
    field(ui, "model-limit-0", "0.0001k", "add-model-fields");
    ui.Find(UiSelector::Key("save-model")).Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("add-model-error")).Exists(); }, "A fractional token count was accepted");
    field(ui, "model-limit-0", "1m", "add-model-fields");
    field(ui, "model-limit-1", "400k", "add-model-fields");
    field(ui, "model-limit-2", "258k", "add-model-fields");
    ui.Find(UiSelector::Key("save-model")).Tap();
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("add-model-dialog")).Exists(); }, "The original model was not saved");
    edit(ui);
    const auto key = ui.FindSemantics(UiSemanticSelector::Label("API Key"));
    if (ui.Find(UiSelector::Key("edit-model-url")).One().value != original || !key.One().secure || !key.One().value.empty())
      throw std::runtime_error("The edit dialog did not prefill the endpoint and protect the saved key");
  }
  const auto original_profile = read_profiles().at(1);
  if (original_profile.at("context_window") != 1000000 || original_profile.at("max_input_tokens") != 400000 ||
      original_profile.at("max_output_tokens") != 258000)
    throw std::runtime_error("Adding a model did not convert k and m counts to exact tokens");
  const kit::ModelProviderRef first{{original_profile.at("profile_id").get<std::string>()}, 1};
  kit::SessionId session_id;
  const auto run_native = [&](bool editing) {
    std::exception_ptr failure;
    bool finished = false;
    auto drive = [&](auto started, agentkit_preview::EditModelProfile save) -> Task<void> {
      const auto app = UseApplication();
      try {
        const auto runtime = LiveTake(std::move(started));
        if (editing) {
          agentkit_preview::ModelProfileInput profile{.model = model, .base_url = original, .protocol = "chat-completions",
              .provider = "compatible", .api_key = "invalid-fixture-key"};
          const auto rejected = co_await agentkit_preview::TestModelConnection(profile);
          if (rejected.Succeeded() || rejected.Error().code != kit::ErrorCode::PermissionDenied)
            throw std::runtime_error(rejected.Succeeded() ? "The test accepted an invalid key" : rejected.Error().message);
          profile.api_key = "revision-fixture-key-original";
          LiveTake(co_await agentkit_preview::TestModelConnection(profile));
          const auto catalog = LiveTake(co_await agentkit_preview::DiscoverModels(profile, std::make_shared<HttpClient>()));
          if (catalog.size() != 1 || catalog.front().id != model)
            throw std::runtime_error("The connection fixture model was not in the endpoint catalog");
          profile.model = catalog.front().id;
          LiveTake(co_await agentkit_preview::TestModelConnection(profile));
          auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
              .options = {.agent = agentkit_preview::GeneralAgent, .title = "Initial revision request"},
              .initial = kit::SendInput{.text = "Initial revision request"}}));
          session_id = std::get<kit::SessionCreated>(created.outcome).session;
        }
        const auto session = LiveTake(co_await runtime->Sessions().OpenAsync(session_id));
        auto observing = co_await LiveObserve(session);
        if (editing) {
          const auto deadline = std::chrono::steady_clock::now() + 15s;
          while (!root.Child("original-started").Exists() && std::chrono::steady_clock::now() < deadline) {
            const auto snapshot = session->Snapshot();
            if (!snapshot->runs.empty() && snapshot->runs.back().failure)
              throw std::runtime_error(snapshot->runs.back().failure->message);
            co_await Delay(10ms);
          }
          if (!root.Child("original-started").Exists()) throw std::runtime_error("The first Run did not open the original connection");
          const auto revision = LiveTake(co_await save(first, updated, "revision-fixture-key-updated", {65536, 49152, 8192}, false, {}));
          if (revision != kit::ModelProviderRef{first.id, 2} || !session->Snapshot()->summary.active_run)
            throw std::runtime_error("Editing did not retain the active Run and stable model identity");
          WriteFixture(root.Child("release-original"), "ready");
          co_await LiveRunCompleted(session);
          if (session->Snapshot()->runs.front().model != first)
            throw std::runtime_error("The first Run changed model revisions");
        }
        LiveTake(co_await session->SendAsync(kit::NewCommandId(), {.text = "Use the current model"}));
        co_await LiveRunCompleted(session);
        if (session->Snapshot()->runs.back().model != kit::ModelProviderRef{first.id, editing ? 2U : 3U})
          throw std::runtime_error("A new Run did not select the latest model revision");
        LiveTake(co_await runtime->CloseAsync());
        finished = true;
      } catch (...) { failure = std::current_exception(); }
      app.Quit();
    };
    const Application application{[]() -> View { return Spacer(); },
        {.window = {.title = "GanWork Model Editing Acceptance", .activatable = false}, .quit_on_last_window_closed = false,
         .application_hooks = {MakeModelEditingTestInstaller(database, drive)}}};
    static_cast<void>(RunApplication());
    if (failure) std::rethrow_exception(failure);
    if (!finished) throw std::runtime_error("Model editing acceptance did not finish");
  };
  run_native(true);
  const auto revisions = read_profiles();
  if (revisions.size() != 2 || revisions.at(1).at("profile_id") != revisions.at(2).at("profile_id") ||
      revisions.at(1).at("base_url") != original || revisions.at(2).at("base_url") != updated ||
      revisions.at(2).at("context_window") != 65536 || revisions.at(2).at("max_input_tokens") != 49152 ||
      revisions.at(2).at("max_output_tokens") != 8192 ||
      revisions.at(1).at("protected_api_key") == revisions.at(2).at("protected_api_key")) {
    throw std::runtime_error("The model edit did not persist both revisions and the updated settings");
  }
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, true)}}};
    UiTest ui(application, {.viewport = {1440.0F, 960.0F}});
    open_settings(ui);
    edit(ui);
    if (ui.Find(UiSelector::Key("edit-model-url")).One().value != updated ||
        ui.Find(UiSelector::Key("model-limit-0")).One().value != "65.536k")
      throw std::runtime_error("The endpoint or context size was not restored after restart");
    Wait(ui, [&] { return ui.Find(UiSelector::Key("edit-model-image-input")).Exists(); }, "Image capability is missing from model editing");
    ui.Find(UiSelector::Key("edit-model-image-input")).Tap();
    field(ui, "model-limit-0", "1.5m");
    field(ui, "model-limit-1", "258K");
    field(ui, "model-limit-2", "8192");
    select_last(ui, "edit-model-strength-reasoning", "edit-model-fields");
    if (ui.Find(UiSelector::Key("edit-model-expert-automatic")).Exists())
      throw std::runtime_error("The model editor still exposes an expert routing switch");
    ui.Find(UiSelector::Key("update-model")).Tap();
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("edit-model-dialog")).Exists(); }, "The capability and context edit did not save");
    const auto profile = read_profiles().at(3);
    if (profile.at("context_window") != 1500000 || profile.at("max_input_tokens") != 258000 ||
        profile.at("max_output_tokens") != 8192 || profile.at("image_input") != true ||
        profile.at("strengths").at("reasoning") != "strong" || profile.contains("experts"))
      throw std::runtime_error("The model revision did not save token counts, image support and model strengths");
    select_last(ui, "settings-image-model");
    select_last(ui, "settings-image-generation-model");
    if (ui.Find(UiSelector::Key("settings-research-model")).Exists() ||
        ui.Find(UiSelector::Key("settings-verification-model")).Exists())
      throw std::runtime_error("Model settings still bind individual experts");
    ui.Find(UiSelector::Key("settings-save")).Tap();
    const auto file = root.Child("settings.json");
    Wait(ui, [&] { return file.Exists(); }, "Image model roles were not saved");
    const auto settings = nlohmann::json::parse(file.ReadString().Value());
    const auto expected = nlohmann::json{{"id", first.id.value}, {"version", 3}};
    if (settings.at("image_model") != expected || settings.at("image_generation_model") != expected ||
        settings.contains("research_model") || settings.contains("verification_model") ||
        settings.contains("image_endpoint"))
      throw std::runtime_error("Image roles did not persist the selected model revision");
  }
  run_native(false);
  const auto remove = UiSelector::Key("settings-remove-model/" + first.id.value);
  const auto confirmation = UiSelector::Key("remove-model-dialog");
  const auto verify_removed = [&](UiTest& ui) {
    if (ui.Find(remove).Exists() || ui.Find(ButtonText("Edit model")).Exists() || ShowsText(ui, model))
      throw std::runtime_error("The removed model was still listed");
    if (!ui.Find(UiSelector::Key("settings-image-model")).Find(UiSelector::Text("Use the selected chat model")).Exists())
      throw std::runtime_error("The removed model was still selected for image understanding");
  };
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, true)}}};
    UiTest ui(application, {.viewport = {1440.0F, 960.0F}});
    open_settings(ui);
    TapControl(ui, remove, "The saved model had no remove action");
    TapControl(ui, UiSelector::Key("cancel-remove-model"), "The removal could not be canceled");
    Wait(ui, [&] { return !ui.Find(confirmation).Exists(); }, "The removal dialog stayed open after cancellation");
    TapControl(ui, remove, "Canceling removal hid the model");
    TapControl(ui, UiSelector::Key("confirm-remove-model"), "The removal could not be confirmed");
    Wait(ui, [&] { return !ui.Find(confirmation).Exists() && !ui.Find(remove).Exists(); }, "The confirmed removal did not finish");
    verify_removed(ui);
  }
  if (read_profiles().size() != 3) throw std::runtime_error("The removal discarded revisions used by existing runs");
  {
    const Application application{App, {.application_hooks = {MakePreviewInstaller(database, true)}}};
    UiTest ui(application, {.viewport = {1440.0F, 960.0F}});
    open_settings(ui);
    Wait(ui, [&] { return ShowsText(ui, "No models configured"); }, "The removed model reappeared after restart");
    verify_removed(ui);
  }

  const auto expert_data = root.Child("expert-routing");
  const auto profiles = expert_data.Child("models");
  if (!profiles.CreateDirectories()) throw std::runtime_error("Could not create the expert routing fixture");
  const kit::ModelProviderRef research{{"test.experts.research"}, 1};
  const kit::ModelProviderRef verification{{"test.experts.verification"}, 1};
  auto profile = original_profile;
  profile["base_url"] = server + "/expert/v1";
  profile["profile_id"] = research.id.value;
  profile["model"] = "expert-research";
  profile.erase("strengths");
  profile["experts"] = {{"automatic", true}, {"code", "strong"}};
  WriteFixture(profiles.Child("research.json"), profile.dump());
  profile["profile_id"] = verification.id.value;
  profile["model"] = "expert-verification";
  profile.erase("experts");
  profile["strengths"] = {{"reasoning", "strong"}};
  WriteFixture(profiles.Child("verification.json"), profile.dump());
  WriteFixture(expert_data.Child("settings.json"),
      nlohmann::json{{"daily_model", {{"id", verification.id.value}, {"version", verification.version}}}}.dump());

  std::exception_ptr failure;
  const Application acceptance{[]() -> View { return Spacer(); },
      {.window = {.activatable = false}, .quit_on_last_window_closed = false,
       .application_hooks = {MakeModelEditingTestInstaller(expert_data.Child("sessions.sqlite3"), [&](auto started, auto) -> Task<void> {
    const auto app = UseApplication();
    try {
      const auto runtime = LiveTake(std::move(started));
      for (const bool code_review : {true, false}) {
        const auto created = LiveTake(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
            .options = {.agent = agentkit_preview::GeneralAgent, .title = "Expert routing acceptance"},
            .initial = kit::SendInput{.text = code_review ? "Request code review and independent verification." :
                "Request a documentation-only expert pass."}}));
        auto session = LiveTake(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
        auto observing = co_await LiveObserve(session);
        co_await LiveRunCompleted(session);
        const auto snapshot = session->Snapshot();
        if (snapshot->runs.size() != (code_review ? 3U : 2U) || snapshot->runs.front().model != verification ||
            !std::ranges::all_of(snapshot->runs, [](const auto& run) { return run.state == kit::RunState::Succeeded; }))
          throw std::runtime_error("The parent did not run the planned set of experts");
        const auto model_for = [&](const char* id) {
          const auto child = std::ranges::find_if(snapshot->runs, [&](const auto& run) { return run.agent.id.value == id; });
          return child == snapshot->runs.end() ? kit::ModelProviderRef{} : child->model;
        };
        if (code_review ? model_for("ganwork.expert.code-review") != research ||
                model_for("ganwork.expert.verification") != verification :
            model_for("ganwork.expert.documentation") != verification)
          throw std::runtime_error("Automatic routing did not bind suitable models to the selected expert assignments");
      }
      LiveTake(co_await runtime->CloseAsync());
    } catch (...) { failure = std::current_exception(); }
    app.Quit();
  })}}};
  static_cast<void>(RunApplication());
  if (failure) std::rethrow_exception(failure);
}

void VerifyThemeSettings(const File& root) {
  using namespace agentkit_preview;
  const auto luminance = [](Color color) {
    const auto channel = [](float value) {
      return value <= 0.04045F ? value / 12.92F : std::pow((value + 0.055F) / 1.055F, 2.4F);
    };
    return 0.2126F * channel(color.red) + 0.7152F * channel(color.green) + 0.0722F * channel(color.blue);
  };
  for (const auto palette : {PreviewPalette::Graphite, PreviewPalette::Indigo, PreviewPalette::Forest, PreviewPalette::Sandstone}) {
    for (const auto brightness : {ThemeBrightness::Light, ThemeBrightness::Dark}) {
      const auto theme = PreviewThemeFor({.appearance = PreviewAppearance::System, .palette = palette}, brightness);
      if (theme.brightness != brightness) throw std::runtime_error("A palette did not follow the system brightness");
      const auto& c = theme.colors;
      for (const auto& [ink, surface] : {std::pair{c.on_surface, c.surface}, std::pair{c.on_surface_variant, c.surface_container_high},
              std::pair{c.primary, c.surface}, std::pair{c.on_primary, c.primary}, std::pair{c.on_primary_container, c.primary_container},
              std::pair{c.inverse_on_surface, c.inverse_surface}, std::pair{c.error, c.surface_container}}) {
        const auto a = luminance(ink);
        const auto b = luminance(surface);
        if ((std::max(a, b) + 0.05F) / (std::min(a, b) + 0.05F) < 4.5F)
          throw std::runtime_error("A theme color pair did not meet the text contrast target");
      }
    }
  }
  if (!root.CreateDirectories()) throw std::runtime_error("Could not create the theme fixture");
  const auto settings = root.Child("settings.json");
  WriteFixture(settings, R"({"appearance":1})");
  const Application app{App, {.application_hooks = {MakePreviewInstaller(root.Child("sessions.sqlite3"), false)}}};
  const UiTestOptions options{.viewport = {1090.0F, 840.0F}, .resources = {.locale = Locale::FromLanguageTag("en-US")}};
  const auto open_appearance = [](UiTest& ui) {
    TapControl(ui, UiSelector::Key("open-settings"), "Settings did not open");
    TapControl(ui, UiSelector::Key("settings-section-appearance"), "Appearance settings did not open");
  };
  const auto brightness = UiSelector::Key("settings-theme");
  const auto palette = UiSelector::Key("settings-palette");
  {
    UiTest ui(app, options);
    open_appearance(ui);
    if (!ui.Find(brightness).Find(UiSelector::Text("Light")).Exists() ||
        !ui.Find(palette).Find(UiSelector::Text("Graphite")).Exists())
      throw std::runtime_error("Legacy appearance settings did not retain their brightness and default palette");
    ui.Find(palette).Tap();
    for (const auto* label : {"Graphite", "Indigo", "Forest", "Sandstone"}) {
      Wait(ui, [&] { return ui.Find(UiSelector::Text(label)).Exists(); }, "An appearance palette was missing");
    }
    ui.Find(UiSelector::Text("Forest")).Tap();
    SettlePresentationExit(ui);
    ui.Find(brightness).Tap();
    ui.Find(UiSelector::Text("Follow system")).Tap();
    SettlePresentationExit(ui);
    TapFormButton(ui, "Save settings");
    const auto save = ui.Find(ButtonText("Save settings"));
    Wait(ui, [&] { return save.Exists() && !save.One().enabled; }, "The palette choice did not save");
    const auto stored = settings.ReadString();
    if (!stored.Succeeded() || nlohmann::json::parse(stored.Value()).at("palette") != "forest")
      throw std::runtime_error("The palette choice was not persisted with its stable name");
  }
  {
    UiTest ui(app, options);
    open_appearance(ui);
    if (!ui.Find(brightness).Find(UiSelector::Text("Follow system")).Exists() ||
        !ui.Find(palette).Find(UiSelector::Text("Forest")).Exists())
      throw std::runtime_error("The palette and system brightness were not restored after restart");
  }
}

void VerifyLocalization(const File& root) {
  if (!root.CreateDirectories()) throw std::runtime_error("Could not create the localization fixture");
  VerifyThemeSettings(root.Child("theme"));
  const auto package = Resources::OpenPackage(File(AGENTKIT_TEST_RESOURCE_PACKAGE));
  if (!package.GetVectorImage(::app::images::goal).HasValue() ||
      !package.GetVectorImage(huxerui_agentkit::images::arrow_down).HasValue() ||
      !package.GetVectorImage(::app::images::arrow_left).HasValue() ||
      !package.GetVectorImage(huxerui_agentkit::images::arrow_left).HasValue()) {
    throw std::runtime_error("A Preview or library icon was not in the resource package");
  }
  const auto verify = [&](float viewport_width, const char* language, const char* new_conversation, const char* send, const char* settings,
                          const char* models, const char* api_key, const char* placeholder) {
    const ResourceConfiguration configuration{.locale = Locale::FromLanguageTag(language)};
    const Application app{App, {.application_hooks = {MakePreviewInstaller(root.Child(std::string(language) + ".sqlite3"), true)}}};
    UiTest ui(app, {.viewport = {viewport_width, 900.0F}, .resources = configuration});
    const auto heading = ui.Find(UiSelector::Key("new-conversation-heading"));
    const auto send_button = ui.Find(UiSelector::Key("chat-send/Send"));
    const auto open_settings = ui.Find(UiSelector::Key("open-settings"));
    try {
      Wait(ui, [&] { return heading.Exists() && heading.One().text == new_conversation && send_button.Exists() &&
          open_settings.Exists() && open_settings.Find(UiSelector::Text(settings)).Exists(); },
          "The conversation workbench did not use the requested locale");
      if (package.GetString(huxerui_agentkit::strings::ui_send, configuration) != send)
        throw std::runtime_error("The shared send label did not use the requested locale");
    } catch (const std::exception&) {
      static_cast<void>(root.Child(std::string(language) + ".snapshot").WriteString(ui.CaptureSnapshot().ToString()));
      throw std::runtime_error(std::string(language) + " workbench did not use the requested locale. Fixture: " + root.Path());
    }
    open_settings.Tap();
    const auto categories = ui.Find(UiSelector::Key("settings-section-models"));
    const auto add = ui.Find(UiSelector::Key("settings-add-model"));
    Wait(ui, [&] { return categories.Exists() && categories.Find(UiSelector::Text(models)).Exists() && add.Exists(); },
        "The settings page did not use the requested locale");
    const auto content = ui.Find(UiSelector::Key("settings-content")).One().bounds;
    const auto scroll = ui.Find(UiSelector::Key("settings-scroll")).One().bounds;
    if (content.width < scroll.width - 80.0F || content.x + content.width > scroll.x + scroll.width)
      throw std::runtime_error("The settings content did not use the available pane width");
    const auto title = ui.Find(UiSelector::Key("settings-title")).One().bounds;
    const auto back = ui.Find(UiSelector::Key("close-settings"));
    const auto catalog = ui.Find(UiSelector::Key("settings-model-list")).One().bounds;
    const auto add_action = add.One().bounds;
    const auto back_action = back.One().bounds;
    const auto back_label = package.GetString(::app::strings::ui_back_to_conversations, configuration);
    if (!ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
            UiSemanticSelector::Label(back_label))).Exists() || back_action.x + back_action.width > title.x ||
        add_action.y + add_action.height > catalog.y || std::abs(add_action.x + add_action.width - catalog.x - catalog.width) > 2.0F)
      throw std::runtime_error("The settings back or model actions did not align with their headings");
    const auto hover = [&](Rect bounds) {
      ui.SendPointer({.type = PointerEventType::Move, .pointer_id = 1,
          .position = {bounds.x + bounds.width * 0.5F, bounds.y + bounds.height * 0.5F}, .device_kind = PointerDeviceKind::Mouse});
    };
    hover(title);
    ui.Pump(700ms);
    const auto idle = ui.CaptureSnapshot();
    hover(back_action);
    ui.Pump(80ms);
    const auto pointed = ui.CaptureSnapshot();
    if (pointed != idle) throw std::runtime_error("Hovering on the settings back arrow changed the rendered surface: " + pointed.Diff(idle));
    ui.Find(UiSelector::Key("settings-section-personalization")).Tap();
    const auto instructions = ui.Find(UiSelector::Key("settings-instructions"));
    Wait(ui, [&] { return instructions.Exists() && instructions.One().bounds.height >= 100.0F; },
        "Personal instructions did not provide room for several lines");
    if (viewport_width >= 1500.0F) {
      ui.Find(UiSelector::Key("settings-section-appearance")).Tap();
      const auto brightness = ui.Find(UiSelector::Key("settings-theme"));
      Wait(ui, [&] { return brightness.Exists() && brightness.One().in_viewport; }, "The appearance control did not mount");
      const auto bounds = brightness.One().bounds;
      if (bounds.x + bounds.width - content.x > 840.0F)
        throw std::runtime_error("An appearance field was separated from its label in a wide window");
    }
    categories.Tap();
    add.Tap();
    const auto field = ui.FindSemantics(UiSemanticSelector::Label(api_key));
    Wait(ui, [&] { return field.Count() == 1 && field.One().placeholder == placeholder && field.One().secure; },
        "The API key field did not preserve its localized placeholder");
  };
  verify(1600.0F, "en-US", "New conversation", "Send", "Settings", "Models", "API Key", "Optional. Paste a key or enter ${ENV_NAME}");
  verify(1080.0F, "zh-Hans-CN",
       "\xe6\x96\xb0\xe5\xbb\xba\xe5\xaf\xb9\xe8\xaf\x9d", "\xe5\x8f\x91\xe9\x80\x81", "\xe8\xae\xbe\xe7\xbd\xae",
      "\xe6\xa8\xa1\xe5\x9e\x8b", "API \xe5\xaf\x86\xe9\x92\xa5", "\xe9\x80\x89\xe5\xa1\xab\xe3\x80\x82\xe7\xb2\x98\xe8\xb4\xb4\xe5\xaf\x86\xe9\x92\xa5\xe6\x88\x96\xe8\xbe\x93\xe5\x85\xa5 ${ENV_NAME}");
}

void VerifyPdfDocuments() {
  using namespace agentkit_preview;
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };
  require(IsPdfFile("whitepaper.pdf"), "Expected .pdf recognized");
  require(IsPdfFile("REPORT.PDF"), "Expected .PDF recognized");
  require(!IsPdfFile("notes.txt"), "Expected .txt not recognized as PDF");

  // Build a valid two-page PDF with Info Title/Author metadata and valid xref table.
  const auto build_pdf = [](const std::string& title, const std::vector<std::string>& page_texts) -> Bytes {
    std::string pdf = "%PDF-1.4\n";
    std::vector<std::size_t> offsets(1, 0);
    const auto add_obj = [&](const std::string& body) -> int {
      const int id = static_cast<int>(offsets.size());
      offsets.push_back(pdf.size());
      pdf += std::to_string(id) + " 0 obj\n" + body + "\nendobj\n";
      return id;
    };

    const int catalog_id = 1;
    const int pages_id = 2;
    const int font_id = 3;
    std::vector<int> page_ids;
    std::vector<int> content_ids;
    for (std::size_t i = 0; i < page_texts.size(); ++i) {
      page_ids.push_back(4 + static_cast<int>(i * 2));
      content_ids.push_back(5 + static_cast<int>(i * 2));
    }
    const int info_id = 4 + static_cast<int>(page_texts.size() * 2);

    (void)add_obj("<< /Type /Catalog /Pages " + std::to_string(pages_id) + " 0 R >>");
    std::string kids;
    for (int pid : page_ids) kids += std::to_string(pid) + " 0 R ";
    (void)add_obj("<< /Type /Pages /Kids [ " + kids + "] /Count " + std::to_string(page_ids.size()) + " >>");
    (void)add_obj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    for (std::size_t i = 0; i < page_texts.size(); ++i) {
      (void)add_obj("<< /Type /Page /Parent " + std::to_string(pages_id) +
          " 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 " + std::to_string(font_id) +
          " 0 R >> >> /Contents " + std::to_string(content_ids[i]) + " 0 R >>");
      const std::string stream = "BT /F1 12 Tf 72 720 Td (" + page_texts[i] + ") Tj ET";
      (void)add_obj("<< /Length " + std::to_string(stream.size()) + " >>\nstream\n" + stream + "\nendstream");
    }
    (void)add_obj("<< /Title (" + title + ") /Author (GanWork QA) >>");

    const std::size_t xref_pos = pdf.size();
    pdf += "xref\n0 " + std::to_string(offsets.size()) + "\n0000000000 65535 f \n";
    for (std::size_t i = 1; i < offsets.size(); ++i) {
      char line[32]{};
      std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offsets[i]);
      pdf += line;
    }
    pdf += "trailer\n<< /Size " + std::to_string(offsets.size()) +
        " /Root " + std::to_string(catalog_id) + " 0 R /Info " + std::to_string(info_id) + " 0 R >>\n"
        "startxref\n" + std::to_string(xref_pos) + "\n%%EOF\n";
    return Bytes(reinterpret_cast<const std::byte*>(pdf.data()),
        reinterpret_cast<const std::byte*>(pdf.data() + pdf.size()));
  };

  {
    const auto pdf_bytes = build_pdf("Q4 Brief", {"Hello GanWork PDFium", "Revenue grew 38 percent"});
    auto res = ExtractPdfDocument("brief.pdf", pdf_bytes);
    require(res.Succeeded(), ("PDF extraction failed: " + (res.Succeeded() ? std::string{} : res.Error().message)).c_str());
    const auto& value = res.Value();
    require(value.page_count == 2, "Expected 2 PDF pages");
    require(value.markdown.find("# Q4 Brief") != std::string::npos, "PDF title metadata missing");
    require(value.markdown.find("## Page 1") != std::string::npos, "PDF page 1 heading missing");
    require(value.markdown.find("Hello GanWork PDFium") != std::string::npos, "PDF page 1 text missing");
    require(value.markdown.find("## Page 2") != std::string::npos, "PDF page 2 heading missing");
    require(value.markdown.find("Revenue grew 38 percent") != std::string::npos, "PDF page 2 text missing");
    require(value.summary_detail.find("2 pages") != std::string::npos, "PDF summary page count missing");
  }

  {
    const std::string bad = "not-a-valid-pdf";
    Bytes bytes(reinterpret_cast<const std::byte*>(bad.data()),
        reinterpret_cast<const std::byte*>(bad.data() + bad.size()));
    require(!ExtractPdfDocument("bad.pdf", bytes).Succeeded(), "Expected corrupt PDF to fail");
  }
}

void VerifyM3Workflows() {
  using namespace agentkit_preview;
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };

  // 1. Presentation PDF builder + filename sanitizer + PDFium verification.
  require(SanitizeExportBasename("Q4: Strategy / Plan? *2026*") == "Q4 Strategy Plan 2026",
      "Expected filename sanitizer to strip illegal characters");
  require(SanitizeExportBasename("...") == "Presentation", "Expected fallback basename for dots");
  {
    const std::vector<SlideRasterImage> empty;
    require(!BuildSlidesPdf("Empty", empty).Succeeded(), "Expected empty slide PDF export to fail");

    // Minimal synthetic JPEG payload (SOI + EOI) sufficient to validate PDF XObject & page geometry.
    const std::array<std::uint8_t, 4> dummy_jpeg{{0xFF, 0xD8, 0xFF, 0xD9}};
    Bytes jpeg_bytes(reinterpret_cast<const std::byte*>(dummy_jpeg.data()),
        reinterpret_cast<const std::byte*>(dummy_jpeg.data() + dummy_jpeg.size()));
    std::vector<SlideRasterImage> slides{
        {.width = 1920, .height = 1080, .jpeg_bytes = jpeg_bytes},
        {.width = 1920, .height = 1080, .jpeg_bytes = jpeg_bytes},
    };
    const std::string chinese_title = "Q4 \xE6\xB1\x87\xE6\x8A\xA5";
    auto pdf = BuildSlidesPdf(chinese_title, slides);
    require(pdf.Succeeded(), "Expected multi-page slide PDF build to succeed");
#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
    auto doc = huxerui::pdf::PdfDocument::FromBytes(
        std::span<const std::byte>(pdf->data(), pdf->size()));
    require(doc.PageCount() == 2, "Expected PDFium to read 2 slide pages");
    const auto sz = doc.Size(0);
    require(sz.width == 960.0 && sz.height == 540.0, "Expected 16:9 widescreen PDF page size (960x540 pt)");
    require(doc.Metadata("Title") == chinese_title, "Expected PDFium to decode UTF-16BE Chinese PDF title");
#endif
  }

  // 2. A2UI Design-to-Code scaffold & prompt generation.
  {
    DesignBoard board{
        .title = "Nebula Login",
        .brief = "Modern split-screen authentication page.",
        .nodes = {
            {.id = "root", .kind = "Split", .label = "Auth Split", .variant = "balanced", .children = {"hero", "form"}},
            {.id = "hero", .kind = "Stack", .label = "Brand Hero", .variant = "hero", .children = {"headline"}},
            {.id = "headline", .kind = "Text", .label = "Welcome to Nebula", .variant = "heading"},
            {.id = "form", .kind = "Stack", .label = "Login Form", .variant = "card",
             .children = {"tabs", "email", "remember", "submit"}},
            {.id = "tabs", .kind = "Tabs", .label = "Auth Mode", .variant = "pills", .options = {"Sign In", "Register"}},
            {.id = "email", .kind = "TextField", .label = "Email", .variant = "email", .placeholder = "you@company.com"},
            {.id = "remember", .kind = "CheckBox", .label = "Keep me signed in", .variant = "checked"},
            {.id = "submit", .kind = "Button", .label = "Continue", .variant = "primary"},
        },
        .theme = {.appearance = "dark", .palette = "midnight", .accent = "#6366F1", .accent_secondary = "#22D3EE"},
    };

    require(SuggestDesignComponentName(board.title) == "NebulaLoginView", "Unexpected component name");
    require(SuggestDesignCodePath(board.title, DesignCodeTarget::HuxerUICpp) == "src/ui/nebula_login_view.cpp",
        "Unexpected HuxerUI C++ output path");
    require(SuggestDesignCodePath(board.title, DesignCodeTarget::ReactTsx) == "src/components/NebulaLoginView.tsx",
        "Unexpected React TSX output path");

    const auto scaffold = BuildDesignHuxerUIScaffold(board);
    require(scaffold.find("using namespace huxerui;") != std::string::npos, "Missing huxerui namespace");
    require(scaffold.find("[[huxerui::composable]]") != std::string::npos, "Missing HuxerUI composable attribute");
    require(scaffold.find("View NebulaLoginView()") != std::string::npos, "Missing component function");
    require(scaffold.find("UseState(TextEditingValue{})") != std::string::npos, "Missing TextField state");
    require(scaffold.find("UseState(true)") != std::string::npos, "Missing checked CheckBox state");
    require(scaffold.find("TextField(") != std::string::npos, "Missing TextField view");
    require(scaffold.find("Checkbox(") != std::string::npos, "Missing Checkbox view");
    require(scaffold.find("Button(\"Continue\")") != std::string::npos, "Missing primary Button");

    const auto cpp_prompt = BuildDesignToCodePrompt(board, {
        .output_path = "src/views/login.cpp",
        .target = DesignCodeTarget::HuxerUICpp,
        .notes = "Connect submit to AuthService::SignIn",
    });
    require(cpp_prompt.find("src/views/login.cpp") != std::string::npos, "Missing target output path in prompt");
    require(cpp_prompt.find("#6366F1") != std::string::npos, "Missing theme accent in prompt");
    require(cpp_prompt.find("AuthService::SignIn") != std::string::npos, "Missing custom notes in prompt");
    require(cpp_prompt.find("```cpp") != std::string::npos, "Missing C++ scaffold block in HuxerUI prompt");

    const auto react_prompt = BuildDesignToCodePrompt(board, {
        .target = DesignCodeTarget::ReactTsx,
    });
    require(react_prompt.find("React + TypeScript") != std::string::npos, "Missing React stack in prompt");
    require(react_prompt.find("```cpp") == std::string::npos, "React prompt should not include C++ scaffold");
  }
}

void VerifyMemoryAndWorkspaceIndex() {
  using namespace agentkit_preview;
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };
  const auto root = std::filesystem::temp_directory_path() / ("agentkit-mem-idx-" + kit::NewCommandId().value);
  std::filesystem::create_directories(root);
  struct Cleanup {
    std::filesystem::path dir;
    ~Cleanup() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
  } cleanup{root};

  // 1. UserMemoryStore: global + workspace scoping, persistence, toggle, remove.
  {
    const File mem_file((root / "memories.json").u8string());
    auto store = std::make_shared<UserMemoryStore>(mem_file);
    const kit::WorkspaceId ws_a{"ws-alpha"};
    const kit::WorkspaceId ws_b{"ws-beta"};

    bool done = false;
    std::string failure;
    const Application app{
        []() -> View { return Text("memory-test"); },
        {.application_hooks = {[&](ApplicationContext&) {
          UseApplicationTaskScope().Launch([&]() -> Task<void> {
            try {
              auto m1 = co_await store->SaveAsync("Prefer concise Chinese comments", MemoryCategory::Preference, std::nullopt);
              require(m1.Succeeded(), "Failed to save global memory");
              auto m1_dup = co_await store->SaveAsync("  prefer concise chinese comments ", MemoryCategory::Preference, std::nullopt);
              require(m1_dup.Succeeded() && store->List().size() == 1, "Expected normalized duplicate memory to update in place");
              auto m2 = co_await store->SaveAsync("Local HuxerUI SDK is at D:/Environment/HuxerUI", MemoryCategory::Project, ws_a);
              require(m2.Succeeded(), "Failed to save ws_a memory");
              auto m3 = co_await store->SaveAsync("Beta workspace uses Rust nightly", MemoryCategory::Project, ws_b);
              require(m3.Succeeded(), "Failed to save ws_b memory");

              const auto standalone_ctx = store->FormatContext(std::nullopt);
              require(standalone_ctx.find("concise chinese comments") != std::string::npos, "Global memory missing in standalone context");
              require(standalone_ctx.find("HuxerUI SDK") == std::string::npos, "Workspace memory leaked into standalone context");

              const auto ws_a_ctx = store->FormatContext(ws_a);
              require(ws_a_ctx.find("HuxerUI SDK") != std::string::npos, "ws_a memory missing in ws_a context");
              require(ws_a_ctx.find("Rust nightly") == std::string::npos, "ws_b memory leaked into ws_a context");

              auto disabled = co_await store->SetEnabledAsync(m2->id, false);
              require(disabled.Succeeded(), "Failed to disable memory");
              require(store->FormatContext(ws_a).find("HuxerUI SDK") == std::string::npos, "Disabled memory should not be injected");

              auto reloaded = std::make_shared<UserMemoryStore>(mem_file);
              require(reloaded->LoadSync().Succeeded(), "Failed to reload persisted memories.json");
              require(reloaded->List().size() == 3, "Expected 3 persisted memories after reload");

              auto forgot = co_await reloaded->RemoveMatchingAsync("concise chinese", std::nullopt);
              require(forgot.Succeeded() && forgot.Value() == 1, "Expected keyword forget to remove 1 entry");
            } catch (const std::exception& ex) {
              failure = ex.what();
            }
            done = true;
          });
        }}}};
    UiTest preview(app);
    Wait(preview, [&] { return done; }, "memory store async test timed out");
    if (!failure.empty()) throw std::runtime_error(failure);
  }

  // 2. WorkspaceIndexCache: ignore noisy dirs, extract multi-lang symbols, incremental refresh, zero pollution.
  {
    const auto ws_root = root / "sample-repo";
    const auto write_text = [&](const std::string& rel, const std::string& body) {
      const auto p = ws_root / std::filesystem::u8path(rel);
      std::filesystem::create_directories(p.parent_path());
      require(File(p.u8string()).WriteString(body), "Failed to write sample workspace file");
    };
    write_text("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(demo_app)\nadd_executable(demo src/main.cpp)\n");
    write_text("src/auth_service.h",
        "namespace auth {\n"
        "enum class AuthState { Idle, Ready };\n"
        "struct TokenPair { std::string access; };\n"
        "class AuthService {\n"
        "public:\n"
        "  bool SignIn(std::string_view user);\n"
        "};\n"
        "}\n");
    write_text("src/auth_service.cpp",
        "#include \"auth_service.h\"\n"
        "bool AuthService::SignIn(std::string_view user) {\n"
        "  return !user.empty();\n"
        "}\n");
    write_text("web/LoginPanel.tsx",
        "export interface LoginProps { title: string; }\n"
        "export function LoginPanel(props: LoginProps) { return null; }\n");
    write_text("docs/architecture.md", "# System Architecture\n\n## Authentication Flow\nDetails here.\n");
    write_text("build/generated.cpp", "class IgnoredBuildType {};\n");
    write_text("node_modules/pkg/index.js", "export function ignoredPkgFn() {}\n");
    write_text(".git/config", "[core]\n");

    WorkspaceIndexCache cache;
    const kit::WorkspaceId ws_id{"ws-sample"};
    const auto snap1 = cache.RefreshSync(ws_id, ws_root);
    require(snap1.files.size() == 5, "Expected exactly 5 non-ignored files indexed");
    require(!snap1.files.contains("build/generated.cpp"), "build/ directory should be ignored");
    require(!snap1.files.contains("node_modules/pkg/index.js"), "node_modules/ should be ignored");
    require(snap1.overview.find("CMakeLists.txt") != std::string::npos, "Overview missing root file");
    require(snap1.overview.find("src/") != std::string::npos, "Overview missing src/ directory");
    require(snap1.overview.size() <= 2048, "Overview exceeded 2 KB budget");

    const auto snap2 = cache.RefreshSync(ws_id, ws_root);
    require(snap2.version == snap1.version, "Expected stable version on unchanged incremental refresh");

    const auto auth_lookup = cache.QuerySync(ws_id, ws_root, "AuthService");
    require(auth_lookup.files.size() == 0, "AuthService has no space-less filename match unless lowercased");
    const auto file_lookup = cache.QuerySync(ws_id, ws_root, "auth", "files");
    require(file_lookup.files.size() == 2, "Expected 2 auth_service files matched");
    const auto sym_lookup = cache.QuerySync(ws_id, ws_root, "AuthService", "symbols");
    require(sym_lookup.symbols.size() >= 2, "Expected class AuthService and AuthService::SignIn symbols");
    const auto ts_lookup = cache.QuerySync(ws_id, ws_root, "LoginPanel", "symbols");
    require(!ts_lookup.symbols.empty() && ts_lookup.symbols.front().path == "web/LoginPanel.tsx",
        "Expected LoginPanel symbol from TSX file");
    const auto md_lookup = cache.QuerySync(ws_id, ws_root, "Authentication Flow", "symbols");
    require(!md_lookup.symbols.empty() && md_lookup.symbols.front().kind == "heading",
        "Expected Markdown heading symbol");
    const auto ignored_lookup = cache.QuerySync(ws_id, ws_root, "IgnoredBuildType");
    require(ignored_lookup.symbols.empty() && ignored_lookup.files.empty(), "Ignored files should never appear in queries");
  }
}

void VerifySettingsTransfer() {
  using namespace agentkit_preview;
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };
  require(IsGanWorkConfigFileName("team.ganwork"), "Expected .ganwork filename match");
  require(IsGanWorkConfigFileName("BACKUP.GANWORK"), "Expected case-insensitive .ganwork match");
  require(!IsGanWorkConfigFileName("settings.json"), "Expected .json not to match .ganwork");
  require(IsGanWorkConfigFileName("a.ganwork"), "Expected short .ganwork filename match");

  PreviewSettings settings{
      .appearance = PreviewAppearance::Light,
      .palette = PreviewPalette::Forest,
      .tone = ReplyTone::Concise,
      .instructions = "Always reply with clear bullet points.",
      .daily_model = kit::ModelProviderRef{{"preview.model/daily"}, 1},
      .image_model = kit::ModelProviderRef{{"preview.model/vision"}, 2},
      .file_access = {
          .mode = PermissionMode::AutoReview,
          .directories = {"C:/Users/alice/Documents"},
          .revision = "rev-1",
      },
      .mcp_servers = {
          McpServer{.id = "1001", .name = "Docs HTTP", .url = "https://mcp.example.com/sse",
              .token_reference = "${MCP_DOCS_TOKEN}", .enabled = true},
          McpServer{.id = "1002", .name = "Local Tool", .enabled = true,
              .program = McpProgram{.executable = "C:/Tools/local-mcp.exe", .arguments = {"--serve"},
                  .directory = "C:/Users/alice/work"}},
      },
      .web_search = {
          .provider = WebSearchProviderKind::Brave,
          .endpoint = "https://api.search.brave.com/res/v1/web/search",
          .api_key = "BSA-secret-raw-key",
      },
  };
  std::vector<ExportedModelProfile> models{
      {
          .profile_id = "preview.model/daily",
          .profile = {
              .model = "gpt-5",
              .base_url = "https://api.openai.com/v1",
              .protocol = "responses",
              .provider = "openai",
              .api_key = "sk-plaintext-secret-value",
              .image_input = false,
              .limits = {.context_window = 128000},
              .strengths = {.code = ModelStrength::Strong, .reasoning = ModelStrength::Strong},
          },
      },
      {
          .profile_id = "preview.model/vision",
          .profile = {
              .model = "gemini-2.5-pro",
              .base_url = "https://generativelanguage.googleapis.com/v1beta",
              .protocol = "generate-content",
              .provider = "gemini",
              .api_key = "${GEMINI_API_KEY}",
              .image_input = true,
              .file_input = true,
          },
      },
  };

  // 1. Default safe share export strips plaintext API keys, local directories, and stdio MCP paths,
  // while retaining ${ENV_VAR} references.
  const auto shared_raw = SerializeSettingsBundle(settings, models, {});
  require(shared_raw.find("sk-plaintext-secret-value") == std::string::npos,
      "Default export leaked plaintext model API key");
  require(shared_raw.find("BSA-secret-raw-key") == std::string::npos,
      "Default export leaked plaintext web search API key");
  require(shared_raw.find("C:/Users/alice/Documents") == std::string::npos,
      "Default export leaked local authorized directory");
  require(shared_raw.find("local-mcp.exe") == std::string::npos,
      "Default export leaked local stdio MCP executable");
  require(shared_raw.find("${GEMINI_API_KEY}") != std::string::npos,
      "Default export should keep environment variable reference");

  auto parsed_shared = ParseSettingsBundle(shared_raw);
  require(parsed_shared.Succeeded(), "Failed to parse exported safe .ganwork bundle");
  const auto& safe = parsed_shared.Value();
  require(!safe.includes_secrets, "Safe bundle should not report secrets");
  require(!safe.includes_local_paths, "Safe bundle should not report local paths");
  require(safe.models.size() == 2, "Expected 2 models in safe bundle");
  require(safe.models[0].profile.api_key.empty(), "Expected stripped raw key on model 0");
  require(safe.models[1].profile.api_key == "${GEMINI_API_KEY}", "Expected env ref kept on model 1");
  require(safe.daily_model_id == std::optional<std::string>("preview.model/daily"), "Expected daily role id");
  require(safe.image_model_id == std::optional<std::string>("preview.model/vision"), "Expected image role id");
  require(safe.settings.appearance == PreviewAppearance::Light, "Expected appearance round-trip");
  require(safe.settings.palette == PreviewPalette::Forest, "Expected palette round-trip");
  require(safe.settings.tone == ReplyTone::Concise, "Expected tone round-trip");
  require(safe.settings.instructions == settings.instructions, "Expected instructions round-trip");
  require(safe.settings.web_search.provider == WebSearchProviderKind::Brave, "Expected web search provider");
  require(safe.settings.web_search.api_key.empty(), "Expected stripped web search key");
  require(safe.settings.file_access.mode == PermissionMode::AutoReview, "Expected permission mode");
  require(safe.settings.file_access.directories.empty(), "Expected no directories in safe bundle");
  require(safe.settings.mcp_servers.size() == 1 && safe.settings.mcp_servers[0].id == "1001",
      "Expected only HTTP MCP server in safe bundle");
  const auto summary = SummarizeSettingsBundle(safe, "team.ganwork");
  require(summary.model_count == 2 && summary.mcp_count == 1 && summary.has_web_search &&
      summary.has_instructions && !summary.includes_secrets, "Unexpected safe import summary");

  // 2. Migration export with secrets and local paths preserves everything cleanly.
  const auto migration_raw = SerializeSettingsBundle(settings, models,
      {.include_secrets = true, .include_local_paths = true});
  auto parsed_migration = ParseSettingsBundle(migration_raw);
  require(parsed_migration.Succeeded(), "Failed to parse migration .ganwork bundle");
  const auto& full = parsed_migration.Value();
  require(full.includes_secrets && full.includes_local_paths, "Migration bundle flags missing");
  require(full.models[0].profile.api_key == "sk-plaintext-secret-value", "Expected raw model key preserved");
  require(full.settings.web_search.api_key == "BSA-secret-raw-key", "Expected raw web key preserved");
  require(full.settings.file_access.directories.size() == 1 &&
      full.settings.file_access.directories[0] == "C:/Users/alice/Documents", "Expected directory preserved");
  require(full.settings.mcp_servers.size() == 2 && full.settings.mcp_servers[1].program.has_value(),
      "Expected stdio MCP server preserved");

  // 3. Invalid payloads are rejected.
  require(!ParseSettingsBundle("{}").Succeeded(), "Expected empty JSON object to be rejected");
  require(!ParseSettingsBundle("{\"format\":\"other\",\"schema_version\":1,\"kind\":\"settings\",\"settings\":{}}").Succeeded(),
      "Expected wrong format to be rejected");
  require(!ParseSettingsBundle("{\"format\":\"ganwork.config\",\"schema_version\":99,\"kind\":\"settings\",\"settings\":{}}").Succeeded(),
      "Expected unsupported schema version to be rejected");
  require(!ParseSettingsBundle("not-json").Succeeded(), "Expected malformed JSON to be rejected");
}

void VerifyP13AndP14() {
  using namespace agentkit_preview;
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };

  // --- P1.4: Safe Command Allowlist ---
  CommandAllowlistSettings defaults;
  require(defaults.allow_readonly_git && !defaults.allow_build_and_test,
      "Unexpected default command allowlist flags");
  require(IsSafeAllowlistedCommand("git status", defaults), "Expected git status allowed");
  require(IsSafeAllowlistedCommand("git diff --stat", defaults), "Expected git diff allowed");
  require(IsSafeAllowlistedCommand("git log -n 10 --oneline", defaults), "Expected git log allowed");
  require(IsSafeAllowlistedCommand("git show HEAD", defaults), "Expected git show allowed");
  require(IsSafeAllowlistedCommand("git branch", defaults), "Expected git branch allowed");
  require(IsSafeAllowlistedCommand("git branch -a", defaults), "Expected git branch -a allowed");
  require(IsSafeAllowlistedCommand("git remote -v", defaults), "Expected git remote -v allowed");
  require(IsSafeAllowlistedCommand("git -C D:/repo status", defaults), "Expected git -C status allowed");

  // Mutating git or injection attempts must ALWAYS be rejected
  require(!IsSafeAllowlistedCommand("git push origin main", defaults), "git push must not be allowlisted");
  require(!IsSafeAllowlistedCommand("git reset --hard HEAD~1", defaults), "git reset must not be allowlisted");
  require(!IsSafeAllowlistedCommand("git branch -D feature", defaults), "git branch -D must not be allowlisted");
  require(!IsSafeAllowlistedCommand("git remote add evil https://x", defaults), "git remote add must not be allowlisted");
  require(!IsSafeAllowlistedCommand("git -c core.sshCommand=evil status", defaults), "git -c must not be allowlisted");
  require(!IsSafeAllowlistedCommand("git status && whoami", defaults), "&& chaining must be rejected");
  require(!IsSafeAllowlistedCommand("git status; Remove-Item -Recurse .", defaults), "; chaining must be rejected");
  require(!IsSafeAllowlistedCommand("git log | findstr feat", defaults), "pipe must be rejected");
  require(!IsSafeAllowlistedCommand("git status > out.txt", defaults), "redirection must be rejected");
  require(!IsSafeAllowlistedCommand("git log $(whoami)", defaults), "subshell must be rejected");
  require(!IsSafeAllowlistedCommand("git status\nwhoami", defaults), "multiline command must be rejected");
  require(!IsSafeAllowlistedCommand("ctest --output-on-failure", defaults),
      "build/test commands must stay disabled until opted in");

  CommandAllowlistSettings build_enabled = defaults;
  build_enabled.allow_build_and_test = true;
  require(IsSafeAllowlistedCommand("ctest --test-dir build --output-on-failure", build_enabled),
      "Expected ctest allowed when build/test preset enabled");
  require(IsSafeAllowlistedCommand("cmake --build build --parallel", build_enabled),
      "Expected cmake --build allowed when build/test preset enabled");
  require(IsSafeAllowlistedCommand("cargo test --workspace", build_enabled),
      "Expected cargo test allowed when build/test preset enabled");
  require(IsSafeAllowlistedCommand("pytest -q", build_enabled),
      "Expected pytest allowed when build/test preset enabled");
  require(!IsSafeAllowlistedCommand("cmake --build build && del /q *", build_enabled),
      "Chained build command must still be rejected");

  const auto cleaned = NormalizeAllowlistPrefixes({
      "  python -m unittest  ",
      "ninja -C build; whoami",
      "iex http://evil",
      "python -m unittest",
      "ninja -C build",
  });
  require(cleaned.size() == 2 && cleaned[0] == "python -m unittest" && cleaned[1] == "ninja -C build",
      "NormalizeAllowlistPrefixes did not sanitize and deduplicate properly");

  CommandAllowlistSettings custom_only{
      .allow_readonly_git = false,
      .allow_build_and_test = false,
      .custom_prefixes = cleaned,
  };
  require(!IsSafeAllowlistedCommand("git status", custom_only), "Disabled git preset should reject git status");
  require(IsSafeAllowlistedCommand("python -m unittest discover", custom_only),
      "Custom prefix should match at word boundary");
  require(!IsSafeAllowlistedCommand("python -m unittest_evil", custom_only),
      "Custom prefix must enforce word boundary");

  // --- P1.3: Report Document Deliverable Center ---
  const std::string sample_md =
      "## Overview\n\n"
      "Key findings with **bold** and `inline_code` and <script>alert(1)</script>.\n\n"
      "```cpp\n"
      "# Not a heading inside code fence\n"
      "int main() { return 0; }\n"
      "```\n\n"
      "### Benchmarks\n\n"
      "| Engine | Latency |\n"
      "| --- | --- |\n"
      "| Alpha | 12ms |\n\n"
      "## Recommendation\n\n"
      "- Adopt [Spec](https://example.com/spec)\n"
      "- Reject [Bad](javascript:alert(1))\n";

  const auto sections = ExtractReportSections(sample_md);
  require(sections.size() == 3, "Expected 3 headings (ignoring code fence heading)");
  require(sections[0].id == "sec-1" && sections[0].level == 2 && sections[0].title == "Overview",
      "Unexpected first section");
  require(sections[1].id == "sec-2" && sections[1].level == 3 && sections[1].title == "Benchmarks",
      "Unexpected second section");
  require(sections[2].id == "sec-3" && sections[2].level == 2 && sections[2].title == "Recommendation",
      "Unexpected third section");
  require(sections[0].line_end == sections[2].line_start, "H2 section should span through child H3 until next H2");

  auto parsed = ParseReportDocument(DecodeJson(nlohmann::json{
      {"title", "Architecture & Performance Report"},
      {"summary", "Comparison of candidate rendering pipelines."},
      {"markdown", sample_md},
      {"sources", {{{"title", "Design Doc"}, {"url", "https://example.com/design"}}}},
  }));
  require(parsed.Succeeded(), "Expected valid ReportDocument to parse");
  require(parsed->sections.size() == 3 && parsed->sources.size() == 1,
      "Parsed ReportDocument missing sections or sources");

  auto rejected_empty = ParseReportDocument(DecodeJson(nlohmann::json{{"title", ""}, {"markdown", "x"}}));
  require(!rejected_empty.Succeeded(), "Empty title should be rejected");

  const auto html = BuildReportHtml(parsed.Value());
  require(html.find("<!DOCTYPE html>") != std::string::npos, "Missing HTML doctype");
  require(html.find("href=\"#sec-1\"") != std::string::npos && html.find("<h2 id=\"sec-1\">Overview</h2>") != std::string::npos,
      "Missing synchronized TOC anchor in HTML");
  require(html.find("<table><thead><tr><th>Engine</th><th>Latency</th></tr></thead>") != std::string::npos,
      "Missing GFM table in HTML");
  require(html.find("<pre><code class=\"language-cpp\">") != std::string::npos,
      "Missing fenced code block in HTML");
  require(html.find("<script>") == std::string::npos && html.find("&lt;script&gt;") != std::string::npos,
      "HTML export did not escape raw script tag");
  require(html.find("javascript:") == std::string::npos,
      "HTML export did not strip javascript: URL");
  require(html.find("<section class=\"sources\">") != std::string::npos &&
          html.find("https://example.com/design") != std::string::npos,
      "Missing references section in HTML");
}

void VerifyP23PdfAndMcp() {
  using namespace agentkit_preview;
  const auto require = [](bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  };

  // 1. Built-in MCP templates all instantiate to valid McpServer definitions.
  const auto& templates = BuiltinMcpTemplates();
  require(templates.size() >= 4, "Expected at least 4 built-in MCP templates");
  for (std::size_t i = 0; i < templates.size(); ++i) {
    const auto server = InstantiateMcpTemplate(templates[i].id, "100" + std::to_string(i), "D:\\Workspace\\Demo");
    ValidateMcpServer(server);
    require(!server.name.empty(), "Template produced empty server name");
    if (templates[i].stdio) {
      require(server.program.has_value() && !server.program->executable.empty(),
          "Stdio template missing executable");
    } else {
      require(!server.program.has_value() && !server.url.empty(),
          "HTTP template missing URL");
    }
  }
#ifdef _WIN32
  const auto fs_server = InstantiateMcpTemplate("filesystem-stdio", "2001", "D:\\Workspace\\Demo");
  ValidateMcpServer(fs_server);
  require(fs_server.program && fs_server.program->arguments.size() == 3 &&
          fs_server.program->arguments[2] == "D:\\Workspace\\Demo",
      "Filesystem template did not inject default workspace directory");
#endif

  // 2. Scanned (no-text) PDF visual fallback + thumbnail PNG rendering via HuxerUI::PDF.
  const std::string scanned_pdf =
      "%PDF-1.4\n"
      "1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n"
      "2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj\n"
      "3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 300 400] /Contents 4 0 R >> endobj\n"
      "4 0 obj << /Length 31 >> stream\n"
      "0.2 0.4 0.8 rg 20 20 260 360 re f\n"
      "endstream endobj\n"
      "xref\n0 5\n"
      "0000000000 65535 f \n"
      "0000000009 00000 n \n"
      "0000000058 00000 n \n"
      "0000000115 00000 n \n"
      "0000000199 00000 n \n"
      "trailer << /Size 5 /Root 1 0 R >>\n"
      "startxref\n282\n%%EOF\n";
  huxerui::Bytes pdf_bytes(scanned_pdf.size());
  std::transform(scanned_pdf.begin(), scanned_pdf.end(), pdf_bytes.begin(),
      [](char c) { return static_cast<std::byte>(static_cast<unsigned char>(c)); });

  const auto is_png = [](const huxerui::Bytes& b) {
    return b.size() > 8 &&
        b[0] == std::byte{0x89} && b[1] == std::byte{0x50} &&
        b[2] == std::byte{0x4E} && b[3] == std::byte{0x47};
  };

  auto no_vision = ExtractPdfDocument("scan.pdf", pdf_bytes, 200 * 1024, false);
  require(!no_vision.Succeeded(), "Expected scanned PDF without vision capability to report error");

  auto with_vision = ExtractPdfDocument("scan.pdf", pdf_bytes, 200 * 1024, true);
  require(with_vision.Succeeded(), "Expected scanned PDF with vision fallback to succeed");
  require(with_vision->visual_fallback, "Expected visual_fallback flag set");
  require(with_vision->page_count == 1, "Expected 1 page");
  require(is_png(with_vision->visual_fallback_png), "Expected valid PNG bytes for visual fallback");
  require(is_png(with_vision->thumbnail_png), "Expected valid PNG bytes for thumbnail");
  require(with_vision->summary_detail.find("visual") != std::string::npos,
      "Expected visual indicator in summary_detail");

  const auto thumb = RenderPdfThumbnailPng(pdf_bytes, 240);
  require(is_png(thumb), "RenderPdfThumbnailPng did not produce valid PNG bytes");
}

void VerifyMenuBar() {
  const auto root_path = std::filesystem::temp_directory_path() /
      ("agentkit-menubar-" + agentkit::NewCommandId().value);
  const auto root = File(root_path.u8string());
  const auto cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(root_path, ec);
  };
  try {
    Application application{App, {.application_hooks = {MakePreviewInstaller(root.Child("sessions.sqlite3"), false)}}};
    UiTest ui(application, {.viewport = {1120.0F, 800.0F},
        .resource_provider = std::make_shared<PreviewTestResources>()});
    Wait(ui, [&] { return ui.Find(UiSelector::Key("preview-menu-bar")).Exists(); }, "MenuBar did not mount");
    for (const char* label : {"File", "Edit", "View", "Help"}) {
      auto top = ui.FindSemantics(UiSemanticSelector::AllOf(
          UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label(label)));
      Wait(ui, [&] { return top.Count() == 1 && top.One().enabled && !top.One().offscreen; }, label);
    }
    // Toggle sidebar via View -> Toggle sidebar and restore via title bar button
    auto view_menu = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label("View")));
    view_menu.PerformSemanticAction({SemanticActionKind::Activate, {}});
    auto toggle = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label("Toggle sidebar")));
    Wait(ui, [&] { return toggle.Count() == 1 && toggle.One().enabled; }, "Toggle sidebar item did not open");
    toggle.PerformSemanticAction({SemanticActionKind::Activate, {}});
    Wait(ui, [&] { return !toggle.Exists() && !ui.Find(UiSelector::Key("workbench-navigation")).Exists(); },
        "Toggle sidebar did not hide the navigation rail");
    auto restore = ui.Find(UiSelector::Key("restore-sidebar"));
    Wait(ui, [&] { return restore.Exists() && restore.One().in_viewport; },
        "Restore sidebar button did not appear in title bar");
    ui.Pump(250ms);
    const auto r = restore.One();
    ClickPreviewMouse(ui, r.visible_bounds);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-navigation")).Exists(); },
        "Restore sidebar button did not bring back navigation rail");

    // Open Help -> Keyboard shortcuts dialog
    auto help_menu = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label("Help")));
    help_menu.PerformSemanticAction({SemanticActionKind::Activate, {}});
    auto shortcuts = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::MenuItem), UiSemanticSelector::Label("Keyboard shortcuts")));
    Wait(ui, [&] { return shortcuts.Count() == 1 && shortcuts.One().enabled; }, "Keyboard shortcuts item did not open");
    shortcuts.PerformSemanticAction({SemanticActionKind::Activate, {}});
    Wait(ui, [&] { return ui.Find(UiSelector::Key("shortcuts-help-dialog")).Exists(); },
        "Keyboard shortcuts dialog did not open");
    ui.Find(UiSelector::Key("close-shortcuts-dialog")).Tap();
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("shortcuts-help-dialog")).Exists(); },
        "Keyboard shortcuts dialog did not close");
    cleanup();
  } catch (...) {
    cleanup();
    throw;
  }
}

void VerifyWorkbenchPanels() {
  using namespace agentkit_preview;
  // 1. File type classification
  if (ClassifyWorkbenchFile("hero.PNG") != WorkbenchFileKind::Image ||
      ClassifyWorkbenchFile("dir/photo.jpg") != WorkbenchFileKind::Image ||
      ClassifyWorkbenchFile("demo.mp4") != WorkbenchFileKind::Video ||
      ClassifyWorkbenchFile("clip.WEBM") != WorkbenchFileKind::Video ||
      ClassifyWorkbenchFile("voice.mp3") != WorkbenchFileKind::Audio ||
      ClassifyWorkbenchFile("track.wav") != WorkbenchFileKind::Audio ||
      ClassifyWorkbenchFile("spec.pdf") != WorkbenchFileKind::Pdf ||
      ClassifyWorkbenchFile("README.md") != WorkbenchFileKind::Markdown ||
      ClassifyWorkbenchFile("src/main.cpp") != WorkbenchFileKind::Code ||
      ClassifyWorkbenchFile("Makefile") != WorkbenchFileKind::Code) {
    throw std::runtime_error("ClassifyWorkbenchFile returned unexpected kind");
  }

  // 2. Git status porcelain parser
  const auto changes = ParseGitStatusPorcelain(
      " M src/app.cpp\n"
      "A  include/new.h\n"
      " D old.txt\n"
      "?? notes/todo.md\n"
      "R  a.cpp -> b.cpp\n"
      "?? \"dir with space/pic.png\"\n");
  if (changes.size() != 6 ||
      changes[0].status != "M" || changes[0].path != "src/app.cpp" ||
      changes[1].status != "A" || changes[1].path != "include/new.h" ||
      changes[2].status != "D" || changes[2].path != "old.txt" ||
      changes[3].status != "??" || changes[3].path != "notes/todo.md" ||
      changes[4].status != "R" || changes[4].old_path != "a.cpp" || changes[4].path != "b.cpp" ||
      changes[5].status != "??" || changes[5].path != "dir with space/pic.png") {
    throw std::runtime_error("ParseGitStatusPorcelain parsed entries incorrectly");
  }

  // 3. Multi-tab state transitions
  WorkbenchState st;
  OpenFilesTab(st);
  OpenFilesTab(st); // deduplicated
  OpenChangesTab(st);
  OpenTerminalTab(st, "D:/work");
  OpenTerminalTab(st, "D:/work"); // second independent terminal
  OpenFilePreviewTab(st, "D:/work/README.md");
  OpenFilePreviewTab(st, "D:/work/README.md"); // deduplicated same file
  OpenFilePreviewTab(st, "D:/work/demo.mp4");  // second distinct media preview tab
  OpenSideChatTab(st, std::make_shared<SideChatTabPayload>(SideChatTabPayload{.key = "s1|0:5", .title = "First", .generation = 1}));
  OpenSideChatTab(st, std::make_shared<SideChatTabPayload>(SideChatTabPayload{.key = "s1|10:5", .title = "Second", .generation = 2}));
  OpenSideChatTab(st, std::make_shared<SideChatTabPayload>(SideChatTabPayload{.key = "s1|0:5", .title = "First", .generation = 3})); // deduplicated same selection
  if (st.tabs.size() != 8 || st.active_tab_id != "side-chat-1") {
    throw std::runtime_error("WorkbenchState multi-instance tab opening/deduplication mismatch");
  }
  CloseSideChatTab(st, 3);
  if (st.tabs.size() != 7 || !HasWorkbenchTabKind(st, WorkbenchTabKind::SideChat)) {
    throw std::runtime_error("CloseSideChatTab(gen) did not keep second independent side-chat tab open");
  }
  CloseSideChatTab(st, 0);
  if (st.tabs.size() != 6 || HasWorkbenchTabKind(st, WorkbenchTabKind::SideChat)) {
    throw std::runtime_error("CloseSideChatTab(0) did not close all side-chat tabs");
  }
  SelectWorkbenchTab(st, "terminal-1");
  if (st.active_tab_id != "terminal-1") throw std::runtime_error("SelectWorkbenchTab failed");
  CloseWorkbenchTab(st, "terminal-1");
  if (st.tabs.size() != 5 || st.active_tab_id != "terminal-2") {
    throw std::runtime_error("CloseWorkbenchTab did not fall back to neighbor tab");
  }
  CloseAllWorkbenchTabs(st);
  if (!st.tabs.empty() || !st.active_tab_id.empty()) {
    throw std::runtime_error("CloseAllWorkbenchTabs did not clear tabs");
  }

  // 4. End-to-end UI verification with a temporary workspace
  const auto root_path = std::filesystem::temp_directory_path() /
      ("agentkit-workbench-" + agentkit::NewCommandId().value);
  const auto workspace_path = root_path / "workspace";
  std::filesystem::create_directories(workspace_path / "src");
  {
    const auto ws = File(workspace_path.u8string());
    static_cast<void>(ws.Child("README.md").WriteString("# Workbench Demo\n\nHello from GanWork.\n"));
    static_cast<void>(ws.Child("hello.cpp").WriteString("int main() { return 0; }\n"));
    static_cast<void>(ws.Child("src").Child("nested.cpp").WriteString("int nested() { return 42; }\n"));
  }
  const auto root = File(root_path.u8string());
  const auto cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(root_path, ec);
  };
  try {
    Application application{App, {.application_hooks = {MakeRunSettingsTestInstaller(
        root.Child("sessions.sqlite3"), File(workspace_path.u8string()), {},
        [](auto, auto, auto) -> Task<void> { co_return; })}}};
    UiTest ui(application, {.viewport = {1200.0F, 820.0F},
        .resource_provider = std::make_shared<PreviewTestResources>()});
    auto dock_files = ui.Find(UiSelector::Key("studio-dock-files"));
    Wait(ui, [&] { return dock_files.Exists() && dock_files.One().in_viewport; },
        "Right-edge Studio Dock Files button did not appear");
    ClickPreviewMouse(ui, dock_files.One().visible_bounds);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-panel")).Exists() &&
        ui.Find(UiSelector::Key("workbench-files-view")).Exists() &&
        ui.Find(UiSelector::Key("workbench-file/README.md")).Exists(); },
        "Files tab did not open and list workspace README.md");

    // Expand `src` subfolder in TreeView and verify nested child loads without hanging
    auto src_row = ui.Find(UiSelector::Key("workbench-file/src"));
    Wait(ui, [&] { return src_row.Exists() && src_row.One().in_viewport; },
        "Files TreeView did not list workspace src directory");
    src_row.Tap();
    ui.PressKey(Key::ArrowRight);
    auto nested_row = ui.Find(UiSelector::Key("workbench-file/src/nested.cpp"));
    Wait(ui, [&] { return nested_row.Exists() && nested_row.One().in_viewport; },
        "Expanding src folder in TreeView did not reveal nested.cpp");

    // Open README.md preview tab from Files explorer
    ui.Find(UiSelector::Key("workbench-file/README.md")).Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-text-preview")).Exists(); },
        "Clicking README.md did not open markdown preview tab");

    // Open Changes tab via Studio Dock
    auto dock_changes = ui.Find(UiSelector::Key("studio-dock-changes"));
    ClickPreviewMouse(ui, dock_changes.One().visible_bounds);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-changes-view")).Exists(); },
        "Changes tab did not open");

    // Open Terminal tab via Studio Dock
    auto dock_term = ui.Find(UiSelector::Key("studio-dock-terminal"));
    ClickPreviewMouse(ui, dock_term.One().visible_bounds);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-terminal-view")).Exists(); },
        "Terminal tab did not open");

    // Toggle wide review split via expand button
    auto expand_btn = ui.Find(UiSelector::Key("workbench-expand"));
    const float normal_w = ui.Find(UiSelector::Key("workbench-panel")).One().bounds.width;
    ClickPreviewMouse(ui, expand_btn.One().visible_bounds);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-panel")).One().bounds.width > normal_w + 80.0F; },
        "Expand button did not widen the right Studio Sheet");

    // Switch back to Files tab and open a second file preview tab (hello.cpp)
    ui.Find(UiSelector::Key("workbench-tab/files")).Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-files-view")).Exists() &&
        ui.Find(UiSelector::Key("workbench-file/hello.cpp")).Exists(); },
        "Switching back to Files tab failed");
    ui.Find(UiSelector::Key("workbench-file/hello.cpp")).Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-code-editor")).Exists(); },
        "Opening second file preview tab (hello.cpp) failed");

    // Quick-collapse right workbench sidebar without closing tabs, then restore via Studio Dock
    auto collapse_btn = ui.Find(UiSelector::Key("workbench-collapse"));
    Wait(ui, [&] { return collapse_btn.Exists() && collapse_btn.One().in_viewport; },
        "Workbench collapse button did not appear");
    ClickPreviewMouse(ui, collapse_btn.One().visible_bounds);
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("workbench-panel")).Exists(); },
        "Workbench collapse button did not hide the right sidebar");
    ClickPreviewMouse(ui, dock_files.One().visible_bounds);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-panel")).Exists() &&
        ui.Find(UiSelector::Key("workbench-files-view")).Exists(); },
        "Studio Dock did not restore collapsed workbench panel");

    // Quick-collapse left sidebar via title bar toggle button, then restore it
    auto toggle_left = ui.Find(UiSelector::Key("toggle-sidebar"));
    Wait(ui, [&] { return toggle_left.Exists() && toggle_left.One().in_viewport; },
        "Title bar sidebar toggle button did not appear");
    ClickPreviewMouse(ui, toggle_left.One().visible_bounds);
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("workbench-navigation")).Exists() &&
        ui.Find(UiSelector::Key("restore-sidebar")).Exists(); },
        "Title bar toggle button did not collapse left sidebar");
    ClickPreviewMouse(ui, ui.Find(UiSelector::Key("restore-sidebar")).One().visible_bounds);
    Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-navigation")).Exists(); },
        "Title bar restore button did not restore left sidebar");

    // Close tabs via their individual tab close icons until workbench closes cleanly
    const auto normalize_key = [](std::string p) {
      std::replace(p.begin(), p.end(), '\\', '/');
      return "workbench-tab-close/file:" + p;
    };
    const auto ws_u8 = workspace_path.u8string();
    const std::string ws_str(reinterpret_cast<const char*>(ws_u8.data()), ws_u8.size());
    for (const std::string close_key : {
             std::string("workbench-tab-close/files"),
             std::string("workbench-tab-close/changes"),
             std::string("workbench-tab-close/terminal-1"),
             normalize_key(ws_str + "/README.md"),
             normalize_key(ws_str + "/hello.cpp"),
         }) {
      auto close_tab = ui.Find(UiSelector::Key(close_key));
      Wait(ui, [&] { return close_tab.Exists() && close_tab.One().in_viewport; }, close_key.c_str());
      ClickPreviewMouse(ui, close_tab.One().visible_bounds);
      Wait(ui, [&] { return !close_tab.Exists(); }, ("Tab close did not remove " + close_key).c_str());
    }
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("workbench-panel")).Exists(); },
        "Closing all workbench tabs did not hide the panel");

    // Open Command Palette via top-center pill and launch Files tab from it
    auto cmd_pill = ui.Find(UiSelector::Key("command-palette-trigger"));
    Wait(ui, [&] { return cmd_pill.Exists() && cmd_pill.One().in_viewport; },
        "Command Palette trigger pill did not appear in title bar");
    ClickPreviewMouse(ui, cmd_pill.One().visible_bounds);
    auto cmd_files = ui.Find(UiSelector::Key("cmd-item/files"));
    Wait(ui, [&] { return ui.Find(UiSelector::Key("command-palette-dialog")).Exists() &&
        cmd_files.Exists() && cmd_files.One().in_viewport; },
        "Command Palette dialog did not open");
    ui.Pump(250ms);
    ClickPreviewMouse(ui, cmd_files.One().visible_bounds);
    Wait(ui, [&] { return !ui.Find(UiSelector::Key("command-palette-dialog")).Exists() &&
        ui.Find(UiSelector::Key("workbench-files-view")).Exists(); },
        "Selecting Files from Command Palette did not open Files tab");
    cleanup();
  } catch (...) {
    cleanup();
    throw;
  }
}

#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
class OfficeArtifactModel final : public kit::ModelProvider {
 public:
  kit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true};
  }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    using Result = kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>;
    using namespace agentkit_preview;
    std::vector<kit::ModelEvent> events;
    auto finish = kit::ModelFinishReason::Completed;
    if (request.output_schema) {
      events.emplace_back(kit::ModelStructuredOutput{DecodeJson({{"route", "answer"}})});
    } else if (const auto tool = std::ranges::find_if(request.items, [](const auto& item) {
                 const auto* result = std::get_if<kit::ModelToolResult>(&item);
                 return result && result->provider_call_id == "office-word";
               }); tool != request.items.end()) {
      const auto& result = std::get<kit::ModelToolResult>(*tool);
      if (result.error) co_return Result::Failure(*result.error);
      if (!result.value || EncodeJson(*result.value).contains("file"))
        co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Invalid Word artifact tool result"});
      events.emplace_back(kit::ModelTextDelta{"Word document is ready."});
    } else {
      if (std::ranges::find(request.tools, CreateWordDocument.value, &kit::ModelToolSpec::name) == request.tools.end())
        co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Word tool was not offered"});
      events.emplace_back(kit::ModelToolStarted{"office-word", CreateWordDocument.value});
      events.emplace_back(kit::ModelToolArguments{"office-word", R"({"title":"Word deliverable","sections":[{"paragraphs":["Review the original and edit a copy."]}]})"});
      events.emplace_back(kit::ModelToolFinished{"office-word"});
      finish = kit::ModelFinishReason::ToolCalls;
    }
    events.emplace_back(kit::ModelFinished{finish, {}});
    co_return Result::Success(std::make_unique<WorkspaceToolStream>(std::move(events)));
  }
};
#endif

void VerifyOfficeDocuments() {
  using namespace agentkit_preview;

  if (!IsOfficeFile("quarterly.docx") || DetectOfficeKind("quarterly.docx") != OfficeFileKind::Word) {
    throw std::runtime_error("DetectOfficeKind failed for .docx");
  }
  if (!IsOfficeFile("budget.XLSX") || DetectOfficeKind("budget.XLSX") != OfficeFileKind::Spreadsheet) {
    throw std::runtime_error("DetectOfficeKind failed for .xlsx");
  }
  if (!IsOfficeFile("deck.pptx") || DetectOfficeKind("deck.pptx") != OfficeFileKind::Presentation) {
    throw std::runtime_error("DetectOfficeKind failed for .pptx");
  }
  if (IsOfficeFile("notes.md") || IsOfficeFile("doc.pdf")) {
    throw std::runtime_error("IsOfficeFile matched non-Office file");
  }
  if (ClassifyWorkbenchFile("a.docx") != WorkbenchFileKind::Word ||
      ClassifyWorkbenchFile("b.xlsx") != WorkbenchFileKind::Spreadsheet ||
      ClassifyWorkbenchFile("c.pptx") != WorkbenchFileKind::Presentation) {
    throw std::runtime_error("ClassifyWorkbenchFile did not classify Office extensions");
  }

#if defined(AGENTKIT_PREVIEW_HAS_OFFICE) && AGENTKIT_PREVIEW_HAS_OFFICE
  const nlohmann::json word_spec = {
      {"title", "GanWork Q4 Architecture"},
      {"subtitle", "Native Office Integration"},
      {"sections", {
          {
              {"heading", "Overview"},
              {"level", 1},
              {"paragraphs", {"GanWork integrates Lib-Office for reading, previewing, and authoring.",
                  "\xe5\x8a\x9e\xe5\x85\xac\xe6\x96\x87\xe6\xa1\xa3"}},
              {"bullets", {"Streaming Markdown extraction", "Interactive OfficeView workbench"}},
              {"table", {
                  {"headers", nlohmann::json::array({"Format", "Mode"})},
                  {"rows", nlohmann::json::array({
                      nlohmann::json::array({"Word", "Read + Edit + Create"}),
                      nlohmann::json::array({"Excel", "Read + Edit + Create"}),
                  })},
              }},
          },
      }},
  };
  const auto word_bytes = BuildWordDocumentBytes(DecodeJson(word_spec));
  if (!word_bytes.Succeeded() || word_bytes->empty()) {
    throw std::runtime_error("BuildWordDocumentBytes failed: " +
        (word_bytes.Succeeded() ? std::string("empty") : word_bytes.Error().message));
  }
  const auto word_extracted = ExtractOfficeDocument("architecture.docx", word_bytes.Value(), 128 * 1024);
  if (!word_extracted.Succeeded()) {
    throw std::runtime_error("ExtractOfficeDocument (.docx) failed: " + word_extracted.Error().message);
  }
  const auto& word_md = word_extracted->markdown;
  if (word_md.find("GanWork Q4 Architecture") == std::string::npos ||
      word_md.find("Overview") == std::string::npos ||
      word_md.find("Streaming Markdown extraction") == std::string::npos ||
      word_md.find("Read + Edit + Create") == std::string::npos) {
    throw std::runtime_error("Extracted .docx Markdown missed expected document content:\n" + word_md);
  }

  const auto chinese = word_md.find("\xe5\x8a\x9e\xe5\x85\xac\xe6\x96\x87\xe6\xa1\xa3");
  if (chinese == std::string::npos) throw std::runtime_error("Word extraction missed the Chinese paragraph");
  const auto limit = chinese + 1;
  const auto limited = LiveTake(ExtractOfficeDocument("architecture.docx", word_bytes.Value(), limit));
  if (!limited.truncated || limited.markdown.size() > limit)
    throw std::runtime_error("Word extraction exceeded the Markdown byte budget");
  static_cast<void>(nlohmann::json(limited.markdown).dump());

  const auto sheet_name = std::string("\xe6\x94\xb6\xe5\x85\xa5\xe9\xa2\x84\xe6\xb5\x8b") +
      "\xe6\x94\xb6\xe5\x85\xa5\xe9\xa2\x84\xe6\xb5\x8b\xe6\x94\xb6\xe5\x85\xa5\xe9\xa2\x84\xe6\xb5\x8b";
  const nlohmann::json excel_spec = {
      {"title", "Revenue Forecast"},
      {"sheets", nlohmann::json::array({
          {
              {"name", "Summary"},
              {"headers", nlohmann::json::array({"Quarter", "Revenue"})},
              {"rows", nlohmann::json::array({
                  nlohmann::json::array({"Q1", 120}),
                  nlohmann::json::array({"Q2", 180}),
                  nlohmann::json::array({"Total", "=SUM(B2:B3)"}),
              })},
          },
          {
              {"name", sheet_name},
              {"headers", nlohmann::json::array({"Item", "Detail"})},
              {"rows", nlohmann::json::array({
                  nlohmann::json::array({"Currency", "USD"}),
              })},
          },
      })},
  };
  const auto excel_bytes = BuildExcelWorkbookBytes(DecodeJson(excel_spec));
  if (!excel_bytes.Succeeded() || excel_bytes->empty()) {
    throw std::runtime_error("BuildExcelWorkbookBytes failed: " +
        (excel_bytes.Succeeded() ? std::string("empty") : excel_bytes.Error().message));
  }
  const auto excel_extracted = ExtractOfficeDocument("forecast.xlsx", excel_bytes.Value(), 128 * 1024);
  if (!excel_extracted.Succeeded()) {
    throw std::runtime_error("ExtractOfficeDocument (.xlsx) failed: " + excel_extracted.Error().message);
  }
  const auto& excel_md = excel_extracted->markdown;
  if (excel_md.find("Summary") == std::string::npos ||
      excel_md.find("Q1") == std::string::npos ||
      excel_md.find("180") == std::string::npos ||
      excel_md.find(sheet_name) == std::string::npos || excel_md.find("USD") == std::string::npos) {
    throw std::runtime_error("Extracted .xlsx Markdown missed expected workbook content:\n" + excel_md);
  }

  const auto root_path = std::filesystem::temp_directory_path() /
      ("agentkit-office-" + agentkit::NewCommandId().value);
  const auto workspace_path = root_path / "workspace";
  std::filesystem::create_directories(workspace_path);
  const auto docx_path = workspace_path / "architecture.docx";
  const auto xlsx_path = workspace_path / "forecast.xlsx";
  {
    const auto ws = File(workspace_path.u8string());
    static_cast<void>(ws.Child("architecture.docx").WriteBytes(word_bytes.Value()));
    static_cast<void>(ws.Child("forecast.xlsx").WriteBytes(excel_bytes.Value()));
  }
  const auto cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(root_path, ec);
  };
  try {
    const auto disk_md = ExtractOfficeFileMarkdown(docx_path);
    if (!disk_md.Succeeded() || disk_md->markdown.find("GanWork Q4 Architecture") == std::string::npos) {
      throw std::runtime_error("ExtractOfficeFileMarkdown failed on disk .docx");
    }
    const auto disk_xlsx = ExtractOfficeFileMarkdown(xlsx_path);
    if (!disk_xlsx.Succeeded() || disk_xlsx->markdown.find("Summary") == std::string::npos) {
      throw std::runtime_error("ExtractOfficeFileMarkdown failed on disk .xlsx");
    }

    const auto root = File(root_path.u8string());
    const auto documents = root.Child("documents");
    const auto stored = documents.Child("fixture.docx");
    if (!documents.CreateDirectories() || !stored.WriteBytes(word_bytes.Value()) ||
        !documents.Child("fixture.meta.json").WriteString(nlohmann::json{
            {"format", "docx"}, {"title", "Pinned Office version"}, {"file", File(xlsx_path.u8string()).Path()}}.dump()))
      throw std::runtime_error("Could not seed the pinned Office version");
    std::optional<kit::ArtifactPreview> review;
    std::optional<kit::ArtifactRef> published;
    std::exception_ptr failure;
    const kit::ModelProviderRef model{{"office-fixture"}, 1};
    constexpr auto conversation_title = "Office integration fixture";
    Application application{App, {.application_hooks = {MakeRunSettingsTestInstaller(
        root.Child("sessions.sqlite3"), File(workspace_path.u8string()),
        {{model, {"fixture", "office", "script", {}}, std::make_shared<OfficeArtifactModel>()}},
        [&](auto started, std::optional<kit::WorkspaceId> workspace, kit::ProjectId project) -> Task<void> {
          try {
            const auto store = WithOfficeDocumentArtifacts({}, documents);
            kit::ArtifactResolveRequest request{.artifact = {{"office:fixture"}, 1}, .storage_handle = "fixture"};
            auto preview = LiveTake(co_await store.preview(request));
            if (!preview.structured || EncodeJson(*preview.structured).at("file") != stored.Path())
              throw std::runtime_error("Office version resolution used the file path in metadata");
            request.storage_handle = "../fixture";
            if ((co_await store.open(request)).Succeeded())
              throw std::runtime_error("Office artifact resolver accepted a path in place of a storage handle");
            review = std::move(preview);
            auto runtime = LiveTake(std::move(started));
            if (!workspace) throw std::runtime_error("Office fixture workspace did not start");
            auto session = co_await LiveConversation(runtime, project, *workspace, GeneralAgent, conversation_title,
                "Create a Word document.", false, model);
            const auto watching = co_await LiveObserve(session);
            co_await LiveRunCompleted(session);
            const auto snapshot = session->Snapshot();
            if (snapshot->artifacts.size() != 1 || !IsOfficeDocumentArtifact(snapshot->artifacts.front()))
              throw std::runtime_error("Word generation did not publish an artifact");
            published = snapshot->artifacts.front();
          } catch (...) { failure = std::current_exception(); }
        })}}};
    {
      UiTest ui(application, {.viewport = {1200.0F, 820.0F}});
      auto dock_files = ui.Find(UiSelector::Key("studio-dock-files"));
      Wait(ui, [&] { return dock_files.Exists() && dock_files.One().in_viewport; },
          "Studio Dock Files button did not appear");
      ClickPreviewMouse(ui, dock_files.One().visible_bounds);
      auto docx_row = ui.Find(UiSelector::Key("workbench-file/architecture.docx"));
      Wait(ui, [&] { return docx_row.Exists() && docx_row.One().in_viewport; },
          "Files tree did not list architecture.docx");
      ClickPreviewMouse(ui, docx_row.One().visible_bounds);
      Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-office-canvas")).Exists() &&
          ui.Find(UiSelector::Key("workbench-office-edit-toggle")).Exists(); },
          "Opening architecture.docx did not render an editable Office workbench");
      Wait(ui, [&] { return published.has_value() || failure; }, "Word artifact did not publish", 35s);
      if (failure) std::rethrow_exception(failure);
      auto conversation = ConversationRow(ui, conversation_title);
      Wait(ui, [&] { return conversation.Exists() && conversation.One().in_viewport; }, "Office conversation did not appear");
      conversation.Tap();
      auto card = ui.Find(UiSelector::Key("office-artifact-inline/" + published->id.value));
      Wait(ui, [&] { return card.Exists(); }, "Word artifact did not render in the timeline");
      auto edit_copy = card.Find(UiSelector::Key("office-artifact-open-workbench"));
      Wait(ui, [&] { return edit_copy.Exists() && edit_copy.One().in_viewport; }, "Word copy action did not appear");
      edit_copy.Tap();
      const auto workbench = ui.Find(UiSelector::Key("workbench-panel"));
      Wait(ui, [&] { return workbench.Find(UiSelector::Key("workbench-office-canvas")).Exists() &&
          workbench.Find(UiSelector::Text("Word deliverable.docx")).Exists(); },
          "Word artifact copy did not open in Workbench");
    }
    {
      const Application review_app{[]() -> View {
        return RenderOfficeArtifactReview(*UseService<kit::ArtifactPreview>());
      }, {.application_hooks = {[preview = *review](ApplicationContext& context) {
        context.Provide(std::make_shared<kit::ArtifactPreview>(preview));
      }}}};
      UiTest ui(review_app, {.viewport = {1200.0F, 820.0F}});
      Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-office-canvas")).Exists(); },
          "Published Office version did not render");
      if (ui.Find(UiSelector::Key("workbench-office-edit-toggle")).Exists())
        throw std::runtime_error("Published Office version exposed editing controls");
      ui.Find(UiSelector::Key("workbench-office-search-toggle")).Tap();
      Wait(ui, [&] { return ui.Find(UiSelector::Key("workbench-office-search-bar")).Exists(); },
          "Published Office version did not show the read-only search bar");
    }
    cleanup();
  } catch (...) {
    cleanup();
    throw;
  }
#endif
}

} // namespace

TEST_CASE("Preview: Lib-PDF document extraction", "[preview][pdf][.]") {
  VerifyPdfDocuments();
}

TEST_CASE("Preview: Lib-Office extraction, authoring, and workbench", "[preview][office][.]") {
  VerifyOfficeDocuments();
}

TEST_CASE("Preview: M3 PPT export and Design-to-Code workflows", "[preview][m3][.]") {
  VerifyM3Workflows();
}

TEST_CASE("Preview: user memory and workspace index", "[preview][memory][.]") {
  VerifyMemoryAndWorkspaceIndex();
}

TEST_CASE("Preview: P1.3 report document and P1.4 command allowlist", "[preview][p13][.]") {
  VerifyP13AndP14();
}

TEST_CASE("Preview: P2.3 MCP templates and scanned PDF fallback", "[preview][p23][.]") {
  VerifyP23PdfAndMcp();
}

TEST_CASE("Preview: MenuBar, sidebar toggle, and shortcuts dialog", "[preview][menu-bar][.]") {
  VerifyMenuBar();
}

TEST_CASE("Preview: multi-tab workbench panels", "[preview][workbench][.]") {
  VerifyWorkbenchPanels();
}

TEST_CASE("Preview: settings .ganwork export and import", "[preview][settings][.]") {
  VerifySettingsTransfer();
}

TEST_CASE("Preview: conversation, PPTX export, design, briefing, and code round-trip", "[preview][core]") {
  const auto root = std::filesystem::temp_directory_path() /
      ("agentkit-preview-" + agentkit::NewCommandId().value);
  const auto path = root / "sessions.sqlite3";
  const auto staging = root / "presentations";
  const auto output = root / "exports" / "Presentation.pptx";
  const auto briefing = root / "exports" / "DesignBriefing.pptx";
  const auto release = root / "exports" / "WorkspaceRelease.pptx";
  const auto code = root / "code";
  const auto logs = root / "test-logs";
  const auto registered = root / "workspaces";
  const auto designs = root / "designs";
  const auto evidence = root / "workspace-evidence";
  struct Cleanup {
    std::filesystem::path root;
    ~Cleanup() {
      std::error_code error;
      std::filesystem::remove_all(root, error);
    }
  } guard{root};
  Application application{App, {.application_hooks = {MakePreviewInstaller(File(path.u8string()), false)}}};
  CreateAndApprove(application);
  ReopenConversation(application);
  PreparePresentation(application, File(output.u8string()));
  RestartAndExport(application, File(output.u8string()), staging);
  StageDesign(application, designs);
  ApproveAndReviseDesign(application, designs);
  PlanBriefing(application);
  DeliverBriefing(application, File(briefing.u8string()));
  ReviewCopiedPresentation(application);
#if defined(_WIN32) || defined(__linux__)
  CodeRoundTrip(File(path.u8string()), File(code.u8string()), File(logs.u8string()), File(release.u8string()));
#endif
}

int main(int argc, char** argv) {
  auto run_catch_tag = [&](const char* tag) {
    const char* catch_argv[] = {argv[0], tag};
    return Catch::Session().run(2, catch_argv);
  };
  if (argc == 2 && std::string_view(argv[1]) == "--pdf-documents") return run_catch_tag("[pdf]");
  if (argc == 2 && std::string_view(argv[1]) == "--office-documents") return run_catch_tag("[office]");
  if (argc == 2 && std::string_view(argv[1]) == "--m3-workflows") return run_catch_tag("[m3]");
  if (argc == 2 && std::string_view(argv[1]) == "--memory-index") return run_catch_tag("[memory]");
  if (argc == 2 && std::string_view(argv[1]) == "--p13-p14") return run_catch_tag("[p13]");
  if (argc == 2 && std::string_view(argv[1]) == "--p23-pdf-mcp") return run_catch_tag("[p23]");
  if (argc == 2 && std::string_view(argv[1]) == "--menu-bar") return run_catch_tag("[menu-bar]");
  if (argc == 2 && std::string_view(argv[1]) == "--workbench-panels") return run_catch_tag("[workbench]");
  if (argc == 2 && std::string_view(argv[1]) == "--settings-transfer") return run_catch_tag("[settings]");
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--collaboration-withdrawal") {
    const auto root = argc == 3 ? std::filesystem::u8path(argv[2]) : std::filesystem::temp_directory_path() /
        ("agentkit-withdrawal-" + kit::NewCommandId().value);
    try {
      VerifyCollaborationWithdrawal(File(root.u8string()));
      if (argc == 2) {
        std::error_code error;
        const auto temp = std::filesystem::canonical(std::filesystem::temp_directory_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == temp / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
#ifdef _WIN32
  if (argc == 3 && std::string_view(argv[1]) == "--mcp-oauth") {
    try {
      const std::string base = argv[2];
      const auto endpoint = base + "/mcp";
      auto denied = LiveTake(agentkit_preview::McpHttpExchange({.url = endpoint, .method = HttpMethod::Post}, "fixture", {}));
      if (denied.status != 401 || denied.challenge.empty()) throw std::runtime_error("MCP did not return its OAuth challenge");
      std::jthread browser;
      const auto token = LiveTake(agentkit_preview::AuthorizeMcp(endpoint, "ganwork-fixture", denied.challenge, {},
          [&](const std::string& url) {
            browser = std::jthread([url] { static_cast<void>(agentkit_preview::McpHttpExchange({.url = url}, {}, {})); });
            return true;
          }));
      const std::vector<HttpHeader> headers{{"Authorization", "Bearer " + token}};
      const auto result = LiveTake(agentkit_preview::McpHttpExchange(
          {.url = endpoint, .method = HttpMethod::Post, .headers = headers}, "fixture", {}));
      const auto redirect = LiveTake(agentkit_preview::McpHttpExchange(
          {.url = base + "/redirect", .method = HttpMethod::Post, .headers = headers}, "fixture", {}));
      if (result.status != 200 || nlohmann::json::parse(result.body).at("id") != "fixture" || redirect.status != 307)
        throw std::runtime_error("MCP bearer exchange or redirect rejection failed");
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 4 && std::string_view(argv[1]) == "--project-instructions") {
    try { return RunProjectInstructionsAcceptance(File(argv[2]), File(argv[3])); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--project-instructions-timeline") {
    try { VerifyProjectInstructionsTimeline(File(argv[2])); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 3 || argc == 4) && (std::string_view(argv[1]) == "--tool-auto-review" ||
      std::string_view(argv[1]) == "--mcp-full-access")) {
    try {
      VerifyToolAutoReview(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()), argc == 4,
          std::string_view(argv[1]) == "--mcp-full-access");
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
#endif
  if (argc == 4 && std::string_view(argv[1]) == "--extensions") {
    try {
      VerifyExtensions(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()), argv[3]);
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
#ifdef _WIN32
  if (argc == 6 && std::string_view(argv[1]) == "--extensions-stdio") {
    try {
      const File root(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string());
      VerifyExtensions(root, argv[5], agentkit_preview::McpProgram{argv[3],
          {argv[4], "--peer", argv[5], "quoted \"argument\" \\"}, root.Path()});
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--open-html-artifact") {
    try {
      VerifyLocalFiles(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()), true);
      std::cout << "GanWork opened the HTML artifact in the browser.\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if ((argc == 3 || argc == 4) && (std::string_view(argv[1]) == "--host-tools" ||
      std::string_view(argv[1]) == "--host-tools-full-access")) {
    try {
      VerifyHostTools(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()), argc == 4 ? argv[3] : "",
          std::string_view(argv[1]) == "--host-tools-full-access");
      std::cout << "Native PowerShell and web tools passed their approval cases.\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--ssh-workspace") {
    try {
      VerifySshWorkspace(File(argv[2]));
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
#endif
  if (argc == 3 && std::string_view(argv[1]) == "--native-directory-picker") {
    try {
      VerifyNativeDirectoryPicker(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--local-files") {
    const auto path = std::filesystem::temp_directory_path() / ("ganwork-local-files-" + kit::NewCommandId().value);
    try {
      VerifyLocalFiles(File(path.u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << path.string() << '\n'; return 1; }
  }
  if (argc == 4 && std::string_view(argv[1]) == "--model-editing") {
    try {
      const auto root = std::filesystem::absolute(std::filesystem::u8path(argv[2]));
      VerifyModelEditing(File(root.u8string()), argv[3]);
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--localization") {
    const auto root = File((std::filesystem::temp_directory_path() /
        ("agentkit-localization-" + kit::NewCommandId().value)).u8string());
    try {
      VerifyLocalization(root);
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--code-turn-activity") {
    const bool live = argc == 3;
    const auto path = live ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-turn-activity-" + kit::NewCommandId().value);
    try {
      const File root(path.u8string());
      if (root.Child("sessions.sqlite3").Exists() || root.Child("code").Exists() || (live && !root.Child("models").Exists()))
        throw std::runtime_error("Use a fresh acceptance directory with saved models for the live run");
      if (live) VerifyLiveCodeTurnActivity(root);
      else VerifyCodeTurnActivity(root);
      if (!live) {
        std::error_code error;
        std::filesystem::remove_all(path, error);
      }
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << path.string() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--code-timeline-reopen") {
    try {
      VerifyReopenedCodeTimeline(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc >= 2 && argc <= 4) && std::string_view(argv[1]) == "--code-goal") {
    const auto root = argc >= 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("ganwork-code-goal-" + kit::NewCommandId().value);
    try {
      const File directory(root.u8string());
      if (argc >= 3) {
        const std::string_view phase = argc == 4 ? argv[3] : "";
        if (!phase.empty() && phase != "prepare" && phase != "restore")
          throw std::runtime_error("Choose prepare or restore for native code goal acceptance");
        VerifyCodeGoalWorkflow(directory, true, "recovery", phase);
      }
      else {
        for (const auto* mode : {"recovery", "pause", "budget", "failed-tests", "stale-implementation"})
          VerifyCodeGoalWorkflow(directory.Child(mode), false, mode);
        std::error_code error;
        const auto temporary = std::filesystem::canonical(std::filesystem::temp_directory_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == temporary / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << "\nFixture: " << root.string() << '\n';
      return 1;
    }
  }
  if ((argc == 2 || argc == 3) &&
      (std::string_view(argv[1]) == "--code-task-plan" || std::string_view(argv[1]) == "--general-task-plan")) {
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("ganwork-task-plan-" + kit::NewCommandId().value);
    try {
      const auto& agent = std::string_view(argv[1]) == "--general-task-plan" ? agentkit_preview::GeneralAgent : agentkit_preview::CodeAgent;
      VerifyTaskPlan(File(root.u8string()), agent, argc == 3);
      if (argc == 2) {
        std::error_code error;
        const auto temporary = std::filesystem::canonical(std::filesystem::temp_directory_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == temporary / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--workspace-tools") {
    const auto path = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("ganwork-workspace-tools-" + kit::NewCommandId().value);
    try {
      if (argc == 3) VerifyLiveWorkspaceTools(File(path.u8string()));
      else VerifyWorkspaceTools(File(path.u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << path.string() << '\n'; return 1; }
  }
  if (argc == 4 && std::string_view(argv[1]) == "--workspace-parallel-live") {
    try {
      VerifyLiveParallelReads(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()),
          File(std::filesystem::absolute(std::filesystem::u8path(argv[3])).u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--design-surface-live") {
    try {
      VerifyLiveDesignSurface(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--workspace-read") {
    const auto path = std::filesystem::absolute(std::filesystem::u8path(argv[2]));
    try {
      VerifyLiveWorkspaceRead(File(path.u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << path.string() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--model-catalog") {
    try {
      VerifyModelCatalog(argv[2]);
      std::cout << "Native model catalog pagination, deduplication, and optional token limits passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--native-model-settings") {
    const File directory(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string());
    const Application application{App, {.window = {.title = "GanWork Model Settings Acceptance", .initial_size = {1080.0F, 760.0F}},
        .application_hooks = {MakePreviewInstaller(directory.Child("sessions.sqlite3"), true)}}};
    return RunApplication();
  }
  if (argc == 7 && std::string_view(argv[1]) == "--live-settings") {
    try {
      VerifyLiveSettings(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()),
          argv[3], argv[4], argv[5], argv[6]);
      std::cout << "Preview settings saved two live model profiles and sent a request using the restored daily model\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--release-impact") {
    try {
      VerifyStoredReleaseImpact(File(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string()));
      std::cout << "Published design impact, recorded diff, screenshot and slide navigation passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 4) && std::string_view(argv[1]) == "--artifact-side-chat") {
    const std::string_view phase = argc == 4 ? argv[2] : "";
    if (argc == 4 && phase != "prepare" && phase != "resume") {
      std::cerr << "Select prepare or resume\n";
      return 1;
    }
    const auto root = argc == 4 ? std::filesystem::absolute(std::filesystem::u8path(argv[3])) :
        std::filesystem::temp_directory_path() / ("agentkit-artifact-side-chat-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (phase != "resume") QueuePresentationConclusion(fixture);
      if (phase != "prepare") ResumePresentationConclusion(fixture);
      if (argc == 2) {
        std::error_code error;
        const auto parent = std::filesystem::canonical(root.parent_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == parent / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      std::cout << "Preview queued slide conclusion " << (phase == "prepare" ? "stored" : "recovered") << '\n';
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if ((argc == 3 || argc == 4) && std::string_view(argv[1]) == "--release-verification-failure") {
    const std::string_view scenario = argv[2];
    if (scenario != "test-failure" && scenario != "missing-screenshot") {
      std::cerr << "Select test-failure or missing-screenshot\n";
      return 1;
    }
    const auto root = argc == 4 ? std::filesystem::absolute(std::filesystem::u8path(argv[3])) :
        std::filesystem::temp_directory_path() / ("agentkit-release-verification-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh release verification directory");
      VerifyReleaseFailure(fixture, scenario == "missing-screenshot");
      if (argc == 3) {
        std::error_code error;
        const auto parent = std::filesystem::canonical(root.parent_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == parent / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      std::cout << "Release verification blocked publication: " << scenario << '\n';
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) && (std::string_view(argv[1]) == "--goal-completion-revision" ||
                                  std::string_view(argv[1]) == "--goal-completion-automatic")) {
    const bool complete_automatically = std::string_view(argv[1]) == "--goal-completion-automatic";
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-goal-revision-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh release completion acceptance directory");
      VerifyReleaseCompletionRevision(fixture, complete_automatically);
      if (argc == 2) {
        std::error_code error;
        const auto tmp = std::filesystem::canonical(std::filesystem::temp_directory_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == tmp / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      std::cout << (complete_automatically ? "Revised release verified and completed automatically\n" :
          "Release completion revision, verified export and screenshot side chat passed\n");
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--markdown-image-transport") {
    try { VerifyMarkdownImageTransport(argv[2]); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 2 && std::string_view(argv[1]) == "--composer-ime") ||
      (argc == 3 && std::string_view(argv[1]) == "--markdown-images")) {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-composer-ime-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      ImageAsset image;
      if (argc == 2) VerifyComposerIme(fixture);
      else {
        auto bytes = File(argv[2]).ReadBytes();
        if (!bytes.Succeeded()) throw std::runtime_error("The Markdown image fixture could not be opened");
        image = ImageAsset::FromEncoded(std::move(bytes).Value());
      }
      VerifyMarkdownSource(fixture.Child("markdown-source"), std::move(image));
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << (argc == 3 ? "Preview loaded Markdown images and preserved the selected source ranges\n" :
          "Preview composer preserved IME draft and focus during streaming\n");
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--domain-review-windows") {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-domain-review-" + kit::NewCommandId().value);
    try {
      VerifyDomainReviewWindows(File(root.u8string()));
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Preview PPT and design review positions and decisions passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--long-conversation") {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-timeline-" + kit::NewCommandId().value);
    try {
      VerifyLongConversation(File(root.u8string()));
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Preview history paging, review anchor and stream following passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--native-review-approval") {
    try { return VerifyNativeReviewWindows(File(std::filesystem::absolute(std::filesystem::path(argv[2])).u8string())); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 3 || argc == 4) && std::string_view(argv[1]) == "--native-preview-compact") {
    try {
      const File database(std::filesystem::absolute(std::filesystem::path(argv[2])).u8string());
      if (!database.Exists()) throw std::runtime_error("Choose an existing Preview acceptance database");
      auto installer = MakePreviewInstaller(database, false);
      if (argc == 4) {
        const File workspace(std::filesystem::absolute(std::filesystem::path(argv[3])).u8string());
        kit::ModelRegistration model{{{"preview.test-code"}, 1}, {"preview", "code-fixture", "script", {}}, std::make_shared<PatchModel>()};
        installer = MakeCodeTestInstaller(database, workspace, std::move(model), File(AGENTKIT_PREVIEW_CTEST));
      }
      const Application application{App, {
          .window = {.title = "AgentKit Compact Preview Acceptance", .initial_size = {520.0F, 680.0F}},
          .show_debug_overlay = false,
          .application_hooks = {std::move(installer)}}};
      return RunApplication();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--review-approval") {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-review-" + kit::NewCommandId().value);
    try {
      VerifyReviewApproval(File(root.u8string()));
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Preview detached review binding and approval passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--conversation-collaboration") {
    const auto root = std::filesystem::absolute(std::filesystem::u8path(argv[2]));
    try {
      VerifyConversationCollaboration(File(root.u8string()));
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--conversation-navigation") {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-navigation-" + kit::NewCommandId().value);
    try {
      VerifyConversationNavigation(File(root.u8string()));
      VerifyNavigationConcurrency(File((root / "concurrent").u8string()));
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Preview conversation navigation and pending requests passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 2 && (std::string_view(argv[1]) == "--candidate-worktree-recovery" ||
                    std::string_view(argv[1]) == "--approved-candidate-recovery")) {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-candidate-recovery-" + kit::NewCommandId().value);
    try {
      VerifyCandidateWorktreeRecovery(File(root.u8string()), std::string_view(argv[1]) == "--approved-candidate-recovery");
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Preview candidate worktree recovery and cleanup passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 2 && (std::string_view(argv[1]) == "--code-candidates" || std::string_view(argv[1]) == "--code-adoption-recovery" ||
                    std::string_view(argv[1]) == "--code-adoption-partial")) {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-code-candidates-" + kit::NewCommandId().value);
    try {
      const std::string_view mode = argv[1];
      const auto scenario = mode == "--code-adoption-partial" ? CodeAdoptionCase::Partial :
          mode == "--code-adoption-recovery" ? CodeAdoptionCase::Interrupted : CodeAdoptionCase::Complete;
      VerifyCodeCandidates(File(root.u8string()), scenario);
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Preview " << mode.substr(2) << " passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 2 && (std::string_view(argv[1]) == "--fork-review" || std::string_view(argv[1]) == "--design-adoption-recovery" ||
                    std::string_view(argv[1]) == "--ppt-adoption-recovery")) {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-fork-review-" + kit::NewCommandId().value);
    try {
      const std::string_view mode = argv[1];
      const auto scenario = mode == "--design-adoption-recovery" ? PublicationInterruption::Design :
          mode == "--ppt-adoption-recovery" ? PublicationInterruption::Presentation : PublicationInterruption::None;
      VerifyForkReview(File(root.u8string()), scenario);
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Preview " << mode.substr(2) << " passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) && (std::string_view(argv[1]) == "--code-revert" || std::string_view(argv[1]) == "--design-revert" ||
                                  std::string_view(argv[1]) == "--code-revert-recovery")) {
    const bool design = std::string_view(argv[1]) == "--design-revert";
    const bool recovery = std::string_view(argv[1]) == "--code-revert-recovery";
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ((design ? "agentkit-design-revert-" : "agentkit-code-revert-") + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh restore acceptance directory");
      if (design) VerifyDesignRevert(fixture);
      else if (recovery) {
        VerifyCodeRevert(fixture.Child("partial"), CodeRevertCase::Partial);
        VerifyCodeRevert(fixture.Child("interrupted"), CodeRevertCase::InterruptedPartial);
      }
      else VerifyCodeRevert(fixture);
      if (argc == 2) {
        std::error_code error;
        const auto tmp = std::filesystem::canonical(std::filesystem::temp_directory_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == tmp / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      std::cout << (design ? "Preview design" : "Preview code") << " restore, approval recovery, version conflict and impact passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if (argc == 2 && std::string_view(argv[1]) == "--shared-reports") {
    const auto root = std::filesystem::temp_directory_path() / ("agentkit-shared-reports-" + kit::NewCommandId().value);
    try {
      VerifySharedReports(File(root.u8string()));
      VerifySharedReports(File((root / "full-access").u8string()), true);
      std::error_code error;
      std::filesystem::remove_all(root, error);
      std::cout << "Shared report review, publication and withdrawal passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << "\nFixture: " << root.string() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) && (std::string_view(argv[1]) == "--presentation-rework" ||
                                  std::string_view(argv[1]) == "--ppt-adoption-baseline")) {
    const bool adoption_race = std::string_view(argv[1]) == "--ppt-adoption-baseline";
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-presentation-rework-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh PowerPoint rework acceptance directory");
      VerifyPresentationRework(fixture, adoption_race);
      if (argc == 2) {
        std::error_code error;
        std::filesystem::remove_all(root, error);
      }
      std::cout << (adoption_race ? "PowerPoint stale and reviewed adoption baselines passed\n" :
          "PowerPoint page rework and approved export passed\n");
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && (std::string_view(argv[1]) == "--code-editor-prepare" ||
                    std::string_view(argv[1]) == "--code-editor-resume")) {
    const auto root = std::filesystem::absolute(std::filesystem::u8path(argv[2]));
    const auto stage = std::string_view(argv[1]) == "--code-editor-prepare" ? EditorAcceptanceStage::Prepare : EditorAcceptanceStage::Resume;
    try {
      const File fixture(root.u8string());
      if (fixture.Exists() != (stage == EditorAcceptanceStage::Resume)) {
        throw std::runtime_error("Prepare must use a fresh directory and resume must use the same directory");
      }
      VerifyCodeEditorBaseline(fixture.Child("current"), EditorBaselineCase::Current, stage);
      VerifyCodeEditorBaseline(fixture.Child("editor-changed"), EditorBaselineCase::EditorChanged, stage);
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << "\nFixture: " << root.string() << '\n';
      return 1;
    }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--code-editor") {
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-code-editor-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh editor baseline acceptance directory");
      VerifyCodeEditorBaseline(fixture.Child("current"), EditorBaselineCase::Current);
      VerifyCodeEditorBaseline(fixture.Child("editor-changed"), EditorBaselineCase::EditorChanged);
      VerifyCodeEditorBaseline(fixture.Child("disk-changed"), EditorBaselineCase::DiskChanged);
      VerifyCodeEditorBaseline(fixture.Child("full-access"), EditorBaselineCase::FullAccess);
      if (argc == 2) {
        std::error_code error;
        std::filesystem::remove_all(root, error);
      }
      std::cout << "Unsaved editor baseline acceptance passed\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << "\nFixture: " << root.string() << '\n';
      return 1;
    }
  }
  if ((argc == 2 || argc == 3) && (std::string_view(argv[1]) == "--code-failures" ||
                                  std::string_view(argv[1]) == "--code-patch-recovery")) {
    const bool recovery = std::string_view(argv[1]) == "--code-patch-recovery";
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-code-failures-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh code failure acceptance directory");
      if (recovery) {
        VerifyCodeFailure(fixture.Child("interrupted"), CodeFailureCase::Interrupted);
        VerifyCodeFailure(fixture.Child("interrupted-partial"), CodeFailureCase::InterruptedPartial);
      } else {
        VerifyCodeFailure(fixture.Child("partial"), CodeFailureCase::Partial);
        VerifyCodeFailure(fixture.Child("verification"), CodeFailureCase::Verification);
      }
      if (argc == 2) {
        std::error_code error;
        const auto tmp = std::filesystem::canonical(std::filesystem::temp_directory_path(), error);
        const auto resolved = error ? std::filesystem::path{} : std::filesystem::canonical(root, error);
        if (!error && resolved == tmp / root.filename()) std::filesystem::remove_all(resolved, error);
      }
      std::cout << (recovery ? "Interrupted code patch recovery passed\n" : "Partial code patch and failed CTest passed\n");
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << "\nFixture: " << root.string() << '\n';
      return 1;
    }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--presentation-failures") {
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-presentation-failures-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh presentation failure acceptance directory");
      VerifyPresentationFailures(fixture);
      if (argc == 2) {
        std::error_code error;
        std::filesystem::remove_all(root, error);
      }
      std::cout << "PPTX generation failure and export conflict recovery passed\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << "\nFixture: " << root.string() << '\n';
      return 1;
    }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--run-settings") {
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-run-settings-" + kit::NewCommandId().value);
    try {
      VerifyPreviewRunSettings(File(root.u8string()));
      VerifyRunSettingsReload(File(root.u8string()));
      std::cout << "Preview run settings, restart, queued references and scoped approval passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if (argc == 3 && std::string_view(argv[1]) == "--reload-run-settings") {
    try {
      const File fixture(std::filesystem::absolute(std::filesystem::u8path(argv[2])).u8string());
      if (!fixture.Child("sessions.sqlite3").Exists() || !fixture.Child("project").Exists())
        throw std::runtime_error("Use an existing run settings fixture");
      VerifyRunSettingsReload(fixture);
      std::cout << "Preview run preferences and queue references restored from disk\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--release-skill") {
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-release-skill-" + kit::NewCommandId().value);
    try {
      const File fixture(root.u8string());
      if (fixture.Exists()) throw std::runtime_error("Use a fresh release Skill acceptance directory");
      VerifyReleaseSkill(fixture.Child("user"), true);
      VerifyReleaseSkill(fixture.Child("model"), false);
      if (argc == 2) {
        std::error_code error;
        std::filesystem::remove_all(root, error);
      }
      std::cout << "Preview release Skill, approvals, template and PPTX passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--report-chart") {
    const auto root = argc == 3 ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-report-chart-" + kit::NewCommandId().value);
    try {
      VerifyReportChart(File(root.u8string()));
      if (argc == 2) {
        std::error_code error;
        std::filesystem::remove(root / "exports" / std::filesystem::u8path(ReportChartFilename), error);
        for (const auto* name : {"sessions.sqlite3", "sessions.sqlite3-wal", "sessions.sqlite3-shm",
                                "exports", "workspaces", "worktree-plans"}) {
          std::filesystem::remove(root / name, error);
        }
        std::filesystem::remove(root, error);
      }
      std::cout << "Preview report chart, filter and recovered export passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--side-chat") {
    const auto root = argc == 3 ? std::filesystem::path(argv[2]) : std::filesystem::temp_directory_path() /
        ("agentkit-side-chat-" + agentkit::NewCommandId().value);
    try {
      const auto database = huxerui::File(root.u8string()).Child("sessions.sqlite3");
      Application application{App, {.application_hooks = {MakePreviewInstaller(database, false)}}};
      VerifyMessageSideChat(application);
      VerifyCrossMessageSelection(application);
      if (argc == 2) {
        std::error_code error;
        for (const auto* name : {"sessions.sqlite3", "sessions.sqlite3-wal", "sessions.sqlite3-shm",
                                "exports", "workspaces", "worktree-plans"}) {
          std::filesystem::remove(root / name, error);
        }
        std::filesystem::remove(root, error);
      }
      std::cout << "Preview side chat selection and conclusion draft passed\n";
      return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
  }
  if ((argc == 2 || argc == 3) &&
      (std::string_view(argv[1]) == "--worktree" || std::string_view(argv[1]) == "--worktree-discard")) {
    const auto keep = argc == 3;
    const auto root = keep ? std::filesystem::absolute(std::filesystem::u8path(argv[2])) :
        std::filesystem::temp_directory_path() / ("agentkit-worktree-" + kit::NewCommandId().value);
    int exit = 0;
    try {
      const File fixture(root.u8string());
      if (std::string_view(argv[1]) == "--worktree") {
        VerifyWorktreeCopy(fixture);
        VerifyWorktreeCopy(fixture.Child("discard"), true);
      } else {
        VerifyWorktreeCopy(fixture, true);
      }
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; exit = 1; }
    if (!keep) {
      std::error_code error;
      std::filesystem::remove_all(root, error);
    }
    return exit;
  }
  if ((argc == 3 || argc == 4) && std::string_view(argv[1]) == "--configured-preview") {
    const File data(argv[2]);
    const auto workspace = data.Child("code");
    const auto phase = argc == 4 ? std::string(argv[3]) : std::string{};
    if (argc == 4 && phase != "ppt-visual") {
      for (const auto* name : {"HUXERUI_AGENTKIT_BASE_URL", "HUXERUI_AGENTKIT_MODEL", "HUXERUI_AGENTKIT_API_KEY"}) {
        const auto* value = std::getenv(name);
        if (!value || !*value) { std::cerr << "Configure " << name << '\n'; return 1; }
      }
    }
    if (phase == "release-prepare") {
#if defined(AGENTKIT_PREVIEW_BROWSER)
      try {
        if (workspace.Exists() || data.Child("sessions.sqlite3").Exists())
          throw std::runtime_error("Choose a fresh directory for live release acceptance");
        SeedLiveReleaseWorkspace(workspace);
      } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
      }
#else
      std::cerr << "Configure a Chromium browser to run live release acceptance\n";
      return 1;
#endif
    }
    if (!workspace.Exists()) {
      std::cerr << "Create the acceptance workspace in the supplied directory first\n";
      return 1;
    }
#ifdef _WIN32
    if (phase == "expert-timeline") {
      try { VerifyExpertTimeline(data, workspace); return 0; }
      catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
#endif
    int result = 1;
    ConfiguredPreviewDriver drive;
    if (argc == 4) {
      drive = [data, phase, &result](auto started, auto workspace, auto project) -> Task<void> {
        const auto app = UseApplication();
        try {
          auto runtime = LiveTake(std::move(started));
          if (!workspace) throw std::runtime_error("The test workspace did not start");
          if (phase == "ppt-visual")
            co_await RunConfiguredPresentation(runtime, project, *workspace, data);
          else if (phase.starts_with("review-"))
            co_await RunConfiguredChartReview(runtime, project, data, phase);
          else if (phase.starts_with("skill-"))
            co_await RunConfiguredReleaseSkill(runtime, project, *workspace, data, phase);
#ifdef _WIN32
          else if (phase == "expert-prepare" || phase == "expert-resume" || phase == "expert-cancel")
            co_await RunConfiguredExpertTeam(runtime, project, *workspace, data, phase);
#endif
          else if (phase.starts_with("release-"))
            co_await RunConfiguredRelease(std::move(runtime), *workspace, std::move(project), data, phase);
          else
            co_await RunConfiguredPreview(std::move(runtime), *workspace, std::move(project), data, phase);
          result = 0;
        } catch (const std::exception& error) {
          std::cerr << error.what() << '\n';
        }
        app.Quit();
      };
    }
    const Application application{App, {
        .window = {.title = "GanWork Live Acceptance"},
        .application_hooks = {MakeConfiguredPreviewTestInstaller(data.Child("sessions.sqlite3"), workspace,
            File(AGENTKIT_PREVIEW_CTEST), std::move(drive))}}};
    const auto exit = RunApplication();
    return argc == 4 ? result : exit;
  }
  if (argc == 1 || (argc >= 2 && (std::string_view(argv[1]).starts_with("[") ||
      std::string_view(argv[1]) == "-l" || std::string_view(argv[1]) == "--list-tests" ||
      std::string_view(argv[1]) == "--list-tags" || std::string_view(argv[1]) == "-h" ||
      std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-r" ||
      std::string_view(argv[1]) == "--reporter" || std::string_view(argv[1]) == "-s" ||
      std::string_view(argv[1]) == "--success"))) {
    return Catch::Session().run(argc, argv);
  }
  const auto keep = argc == 2;
  const auto root = keep ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path() /
      ("agentkit-preview-" + agentkit::NewCommandId().value);
  const auto path = root / "sessions.sqlite3";
  const auto staging = root / "presentations";
  const auto output = root / "exports" / "Presentation.pptx";
  const auto briefing = root / "exports" / "DesignBriefing.pptx";
  const auto release = root / "exports" / "WorkspaceRelease.pptx";
  const auto code = root / "code";
  const auto logs = root / "test-logs";
  const auto registered = root / "workspaces";
  const auto designs = root / "designs";
  const auto evidence = root / "workspace-evidence";
  auto cleanup = [&] {
    if (keep) return;
    std::error_code error;
    std::filesystem::remove(path, error);
    for (const auto* suffix : {"-wal", "-shm", "-journal"}) {
      auto related = path;
      related += suffix;
      std::filesystem::remove(related, error);
    }
    std::filesystem::remove(output, error);
    std::filesystem::remove(briefing, error);
    std::filesystem::remove(release, error);
    std::filesystem::remove(output.parent_path() / "WorkspaceReleaseBeforeEdit.pptx", error);
    std::filesystem::remove(output.parent_path(), error);
    for (const auto& entry : std::filesystem::directory_iterator(staging, error)) {
      if (entry.path().extension() == ".pptx") std::filesystem::remove(entry.path(), error);
    }
    std::filesystem::remove(staging, error);
    for (const auto* file : {"config.txt", "settings.html", "verify.cmake", "CTestTestfile.cmake", "tested.txt"}) {
      std::filesystem::remove(code / file, error);
    }
    for (const auto& entry : std::filesystem::directory_iterator(code / "Testing" / "Temporary", error)) {
      if (entry.is_regular_file()) std::filesystem::remove(entry.path(), error);
    }
    std::filesystem::remove(code / "Testing" / "Temporary", error);
    std::filesystem::remove(code / "Testing", error);
    std::filesystem::remove(code, error);
    for (const auto& entry : std::filesystem::directory_iterator(logs, error)) {
      if (entry.path().extension() == ".log") std::filesystem::remove(entry.path(), error);
    }
    std::filesystem::remove(logs, error);
    for (const auto& entry : std::filesystem::directory_iterator(registered, error)) {
      if (entry.path().extension() == ".workspace") std::filesystem::remove(entry.path(), error);
    }
    std::filesystem::remove(registered, error);
    for (const auto& entry : std::filesystem::directory_iterator(designs, error)) {
      if (entry.path().extension() == ".json") std::filesystem::remove(entry.path(), error);
    }
    std::filesystem::remove(designs, error);
    for (const auto& entry : std::filesystem::directory_iterator(evidence, error)) {
      if (entry.path().extension() == ".json" || entry.path().extension() == ".png") std::filesystem::remove(entry.path(), error);
    }
    for (const auto& entry : std::filesystem::directory_iterator(evidence / "restore", error)) {
      if (entry.path().extension() == ".before" || entry.path().extension() == ".after") std::filesystem::remove(entry.path(), error);
    }
    std::filesystem::remove(evidence / "restore", error);
    std::filesystem::remove(evidence, error);
    std::filesystem::remove(root, error);
  };
  try {
    Application application{App, {.application_hooks = {MakePreviewInstaller(File(path.u8string()), false)}}};
    CreateAndApprove(application);
    ReopenConversation(application);
    PreparePresentation(application, File(output.u8string()));
    RestartAndExport(application, File(output.u8string()), staging);
    StageDesign(application, designs);
    ApproveAndReviseDesign(application, designs);
    PlanBriefing(application);
    DeliverBriefing(application, File(briefing.u8string()));
    ReviewCopiedPresentation(application);
#if defined(_WIN32) || defined(__linux__)
    CodeRoundTrip(File(path.u8string()), File(code.u8string()), File(logs.u8string()), File(release.u8string()));
#endif
    cleanup();
    std::cout << "Preview conversation, PPTX export, and workspace approval checks passed\n";
    return 0;
  } catch (const std::exception& error) {
    cleanup();
    std::cerr << error.what() << '\n';
    return 1;
  }
}
