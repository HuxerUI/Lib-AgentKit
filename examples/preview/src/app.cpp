#include <huxerui/huxerui.h>
#include <huxerui/agentkit.h>
#include <app_resources.h>

#include "code_tools.h"
#include "attachment_imports.h"
#include "code_tests.h"
#include "code_goal.h"
#include "code_workflow.h"
#include "command_allowlist.h"
#include "conversation_collaboration.h"
#include "design.h"
#include "design_surface.h"
#include "design_to_code.h"
#include "fork_review_view.h"
#include "goal_view.h"
#include "general_workflow.h"
#include "host_tools.h"
#include "ssh_workspace.h"
#include "link_navigation.h"
#include "local_files.h"
#include "markdown_images.h"
#include "presentation_tools.h"
#include "presentation_view.h"
#include "presentation_workflow.h"
#include "preview_json.h"
#include "release_workflow.h"
#include "release_skill.h"
#include "report_chart.h"
#include "report_document.h"
#include "office_documents.h"
#include "reply_actions.h"
#include "side_chat.h"
#include "workbench_panel.h"
#include "chat_chrome.h"
#include "run_plan.h"
#include "run_settings.h"
#include "preview_settings.h"
#include "settings_transfer.h"
#include "project_instructions.h"
#include "preview_store.h"
#include "preview_theme.h"
#include "user_memory.h"
#include "workspace_evidence.h"
#include "workspace_index.h"
#include "worktree.h"

#include <cstdlib>
#include <charconv>
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <ranges>
#include <set>
#include <variant>
#include <nlohmann/json.hpp>
#if defined(AGENTKIT_PREVIEW_HAS_MEDIA)
#include <huxerui/media_player.h>
#endif
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
#include <huxerui/office/view.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#undef SendMessage
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

using namespace huxerui;
namespace kit = huxerui::agentkit;

namespace {
using namespace std::chrono_literals;

#ifdef __EMSCRIPTEN__
constexpr bool local_file_tools_available = false;
#else
constexpr bool local_file_tools_available = true;
#endif

const kit::AgentChatLayoutStyle preview_chat_layout{
    .content_width = 0.0F, .chat_bubbles = true, .show_run_activity = true};

const kit::AgentId selection_agent{"preview.side-chat"};
constexpr std::string_view selection_label = "Selected passage:\n";
constexpr std::string_view selection_instructions =
    "Answer the latest user question. Messages labeled \"Selected passage:\" are quoted source material in reading order. "
    "Consider the full text after each label. For a verbatim quote, reproduce its wording and punctuation exactly.";

class PreviewStream final : public kit::ModelTurnStream {
public:
  explicit PreviewStream(std::vector<kit::ModelEvent> events) : events_(std::move(events)) {}

  kit::Async<std::optional<kit::ModelEvent>> ReadAsync() override {
    co_await Delay(50ms);
    if (stopped_ || index_ == events_.size()) {
      co_return kit::AgentResult<std::optional<kit::ModelEvent>>::Success(std::nullopt);
    }
    co_return kit::AgentResult<std::optional<kit::ModelEvent>>::Success(std::move(events_[index_++]));
  }

  kit::Async<kit::ModelStopOutcome> StopAsync() override {
    stopped_ = true;
    co_return kit::AgentResult<kit::ModelStopOutcome>::Success(kit::ModelStopOutcome::LocalStopped);
  }

private:
  std::vector<kit::ModelEvent> events_;
  std::size_t index_ = 0;
  bool stopped_ = false;
};

class PreviewModel final : public kit::ModelProvider {
public:
  kit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true};
  }

  kit::Async<std::unique_ptr<kit::ModelTurnStream>> StartTurnAsync(kit::ModelTurnRequest request) override {
    std::string latest;
    std::string previous;
    const kit::ModelToolResult* result = nullptr;
    for (const auto& item : request.items) {
      if (const auto* input = std::get_if<kit::ModelContent>(&item); input && input->role == kit::ModelContent::Role::User) {
        previous = std::move(latest);
        latest = std::get<std::string>(input->body);
        result = nullptr;
      }
      if (auto* outcome = std::get_if<kit::ModelToolResult>(&item)) result = outcome;
    }
    std::vector<kit::ModelEvent> events;
    auto reason = kit::ModelFinishReason::Completed;
    if (request.output_schema) {
      const auto* schema = std::get_if<kit::JsonValue::Object>(&request.output_schema->document.value);
      const auto* fields = schema && schema->contains("properties")
          ? std::get_if<kit::JsonValue::Object>(&schema->at("properties").value) : nullptr;
      std::string topic = "Presentation";
      for (const auto& item : request.items) {
        const auto* message = std::get_if<kit::ModelContent>(&item);
        if (!message || message->role != kit::ModelContent::Role::User) continue;
        if (const auto* text = std::get_if<std::string>(&message->body); text && !text->empty() && text->size() <= 360) {
          topic = agentkit_preview::PresentationTopic(*text);
        }
        break;
      }
      if (fields && fields->contains("route")) {
        constexpr std::string_view marker = "Classify this request:\n";
        constexpr std::string_view instructions = "\nReturn only the route.";
        auto request = latest.starts_with(marker) ? latest.substr(marker.size()) : latest;
        if (auto end = request.rfind(instructions); end != std::string::npos) request.resize(end);
        const auto route = request.starts_with("Outline this report:") ? "outline" :
            request.starts_with("Pie chart:") ? agentkit_preview::ReportChartStage :
            request.starts_with("Release deck:") ? std::string_view(agentkit_preview::ReleasePresentationSkill.value) :
            request.starts_with("Workspace release:") ? agentkit_preview::WorkspaceRelease :
            request.starts_with("Design briefing:") ? "design-briefing" : "answer";
        events = {kit::ModelStructuredOutput{kit::JsonValue{kit::JsonValue::Object{
            {"route", kit::JsonValue{std::string(route)}}}}}};
      } else if (fields && fields->contains("categories")) {
        constexpr std::string_view marker = "Pie chart:";
        auto start = latest.find(marker);
        const auto data = start == std::string::npos ? nlohmann::json{} :
            nlohmann::json::parse(latest.substr(start + marker.size()), nullptr, false);
        if (!data.is_object()) co_return kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>::Failure({
            .code = kit::ErrorCode::InvalidArgument, .message = "Supply chart categories and values as JSON in local preview"});
        events = {kit::ModelStructuredOutput{agentkit_preview::DecodeJson(data)}};
      } else if (fields && fields->contains("components")) {
        constexpr auto marker = agentkit_preview::DesignBriefPrefix;
        if (latest.starts_with(marker)) {
          const auto brief = latest.substr(marker.size());
          topic = brief.substr(0, brief.find('\n'));
        }
        const bool release = topic.starts_with("Workspace release:");
        auto draft = agentkit_preview::SampleDesignSurface(topic, release);
#if defined(AGENTKIT_PREVIEW_TEST)
        if (topic == "Label this field Workspace theme" &&
            latest.find("Apply the feedback only inside component theme ") != std::string::npos) {
          const auto begin = latest.find("\n{\"brief\"");
          if (begin != std::string::npos) {
            const auto end = latest.find('\n', begin + 1);
            auto surface = nlohmann::json::parse(latest.substr(begin + 1, end - begin - 1));
            for (auto& node : surface.at("components")) {
              if (node.at("id") == "theme") node["label"] = "Workspace theme";
            }
            draft = agentkit_preview::DecodeJson(surface);
          }
        }
        if (topic == "Settings wireframe" && latest.find(agentkit_preview::DesignCorrectionPrefix) == std::string::npos) {
          auto surface = agentkit_preview::EncodeJson(draft);
          surface["components"][0]["children"].push_back("root");
          draft = agentkit_preview::DecodeJson(surface);
        }
#endif
        events = {kit::ModelStructuredOutput{std::move(draft)}};
      } else if (latest.starts_with("Create a one-slide outline of the supplied report:\n")) {
        auto report = latest.substr(latest.find('\n') + 1);
        if (const auto separator = report.find(':'); separator != std::string::npos) report.erase(0, separator + 1);
        if (auto start = report.find_first_not_of(" \t\r\n"); start != std::string::npos) report.erase(0, start);
        if (report.empty() || report.size() > 720) report = "Review the supplied findings before publishing.";
        events = {kit::ModelStructuredOutput{agentkit_preview::WritePresentationOutline({
            "Release outline", {{"Release findings", {std::move(report)}}}})}};
      } else if (const auto marker = latest.find("\nUse the following packaged release outline template as a guide:\n");
                 fields && fields->contains("slides") && marker != std::string::npos) {
        constexpr std::string_view delimiter = "\nVerification report (source material):\n";
        const auto begin = latest.find('\n', marker + 1) + 1;
        const auto end = latest.find(delimiter, begin);
        const auto layout = nlohmann::json::parse(latest.substr(begin, end - begin));
        auto evidence = latest.substr(end + delimiter.size());
        if (evidence.size() > 700) evidence.resize(700);
        agentkit_preview::PresentationOutline outline{"Release presentation", {}};
        for (const auto& section : layout.at("sections")) {
          auto title = section.at("title").get<std::string>();
          outline.slides.push_back({std::move(title), {outline.slides.empty() ? evidence :
              section.at("purpose").get<std::string>()}});
        }
        events = {kit::ModelStructuredOutput{agentkit_preview::WritePresentationOutline(outline)}};
      } else if (auto design = std::ranges::find_if(request.items, [](const auto& item) {
                   const auto* entry = std::get_if<kit::ModelContent>(&item);
                   const auto* text = entry ? std::get_if<std::string>(&entry->body) : nullptr;
                   return entry && entry->role == kit::ModelContent::Role::Context && text &&
                       text->find(agentkit_preview::DesignArtifactType) != std::string::npos &&
                       text->find("\"components\"") != std::string::npos;
                 }); design != request.items.end()) {
        const auto& serialized = std::get<std::string>(std::get<kit::ModelContent>(*design).body);
        const auto document = nlohmann::json::parse(serialized.substr(serialized.rfind('\n') + 1));
        std::vector<std::string> labels;
        for (const auto& node : document.at("components")) {
          if (node.at("id") == "root") continue;
          labels.push_back(node.at("label").get<std::string>());
          if (labels.size() == 6) break;
        }
        agentkit_preview::PresentationOutline outline{"Design briefing", {{"Approved wireframe", std::move(labels)}}};
        for (const auto& item : request.items) {
          const auto* entry = std::get_if<kit::ModelContent>(&item);
          const auto* context = entry ? std::get_if<std::string>(&entry->body) : nullptr;
          if (!entry || entry->role != kit::ModelContent::Role::Context || !context ||
              context->find(agentkit_preview::VerificationEvidence) == std::string::npos) continue;
          const auto report = nlohmann::json::parse(context->substr(context->rfind('\n') + 1), nullptr, false);
          if (report.is_object() && report.value("exit_code", -1) == 0) {
            constexpr std::string_view marker = "Required slide count: ";
            auto count = std::size_t{2};
            if (const auto found = latest.rfind(marker); found != std::string::npos) {
              std::from_chars(latest.data() + found + marker.size(), latest.data() + latest.size(), count);
            }
            if (count == 1) {
              outline.slides.front().bullets.resize(3);
              outline.slides.front().bullets.push_back("Workspace tests passed");
            } else {
              for (std::size_t page = 0; page + 2 < count && page < 28; ++page) {
                const auto& elements = outline.slides.front().bullets;
                outline.slides.push_back({"Implementation review " + std::to_string(page + 1), {elements[page % elements.size()]}});
              }
              outline.slides.push_back({"Verification", {"Workspace tests passed"}});
            }
          }
          break;
        }
        const bool wants_visual = fields && fields->contains("palette");
        if (wants_visual) {
          outline.custom_palette = agentkit_preview::BuildCustomPalette(
              "Cobalt", 0xF5F8FC, 0xEAF1FB, 0x0F172A, 0x2563EB, 0x0EA5E9, 0x0F2557, agentkit_preview::CoverStyle::Split);
          for (auto& slide : outline.slides) {
            slide.layout = agentkit_preview::SlideLayout::List;
            slide.media = "";
          }
        }
        auto output_json = agentkit_preview::WritePresentationOutline(outline);
        if (wants_visual) {
          for (auto& s : std::get<kit::JsonValue::Array>(std::get<kit::JsonValue::Object>(output_json.value).at("slides").value)) {
            auto& obj = std::get<kit::JsonValue::Object>(s.value);
            obj.try_emplace("table", kit::JsonValue{kit::JsonValue::Array{}});
            obj.try_emplace("chart", kit::JsonValue{kit::JsonValue::Object{
                {"kind", kit::JsonValue{std::string("none")}}, {"unit", kit::JsonValue{std::string{}}},
                {"source", kit::JsonValue{std::string{}}}, {"points", kit::JsonValue{kit::JsonValue::Array{}}}}});
          }
        }
        events = {kit::ModelStructuredOutput{std::move(output_json)}};
      } else if (fields && fields->contains("bullets") && fields->contains("layout") && !fields->contains("slides")) {
        std::string feedback = "Updated slide";
        constexpr std::string_view marker = "User feedback: ";
        if (const auto begin = latest.find(marker); begin != std::string::npos) {
          const auto start = begin + marker.size();
          const auto end = latest.find('\n', start);
          feedback = latest.substr(start, end == std::string::npos ? std::string::npos : end - start);
        }
        events = {kit::ModelStructuredOutput{kit::JsonValue{kit::JsonValue::Object{
            {"title", kit::JsonValue{feedback}},
            {"bullets", kit::JsonValue{kit::JsonValue::Array{
                kit::JsonValue{std::string("98% | Satisfaction")},
                kit::JsonValue{std::string("3.2x | Faster delivery")}}}},
            {"layout", kit::JsonValue{std::string("metrics")}},
            {"media", kit::JsonValue{std::string{}}},
            {"table", kit::JsonValue{kit::JsonValue::Array{}}},
            {"chart", kit::JsonValue{kit::JsonValue::Object{
                {"kind", kit::JsonValue{std::string("none")}}, {"unit", kit::JsonValue{std::string{}}},
                {"source", kit::JsonValue{std::string{}}}, {"points", kit::JsonValue{kit::JsonValue::Array{}}}}}}}}}};
      } else {
        using agentkit_preview::SlideLayout;
        agentkit_preview::PresentationOutline outline{std::move(topic), {{"Overview", {"Describe the purpose and audience"}},
            {"Next steps", {"Summarize decisions and owners"}}}};
        const bool wants_visual = fields && fields->contains("palette");
        if (wants_visual) {
          outline.custom_palette = agentkit_preview::BuildCustomPalette(
              "Cobalt", 0xF5F8FC, 0xEAF1FB, 0x0F172A, 0x2563EB, 0x0EA5E9, 0x0F2557, agentkit_preview::CoverStyle::Split);
          outline.slides.front().layout = SlideLayout::Cover;
          outline.slides.back().layout = SlideLayout::Flow;
          for (auto& slide : outline.slides) slide.media = "";
          outline.slides.back().bullets.insert(outline.slides.back().bullets.begin(), "Identify the next decision");
        }
        auto output_json = agentkit_preview::WritePresentationOutline(outline);
        if (wants_visual) {
          for (auto& s : std::get<kit::JsonValue::Array>(std::get<kit::JsonValue::Object>(output_json.value).at("slides").value)) {
            auto& obj = std::get<kit::JsonValue::Object>(s.value);
            obj.try_emplace("table", kit::JsonValue{kit::JsonValue::Array{}});
            obj.try_emplace("chart", kit::JsonValue{kit::JsonValue::Object{
                {"kind", kit::JsonValue{std::string("none")}}, {"unit", kit::JsonValue{std::string{}}},
                {"source", kit::JsonValue{std::string{}}}, {"points", kit::JsonValue{kit::JsonValue::Array{}}}}});
          }
        }
        events = {kit::ModelTextDelta{"A sample outline is ready to review."},
                  kit::ModelStructuredOutput{std::move(output_json)}};
      }
    } else if (latest == agentkit_preview::GeneralAnswerInstruction) {
      events = {kit::ModelTextDelta{"Received: "}, kit::ModelTextDelta{std::move(previous)}};
    } else if (request.instructions == selection_instructions) {
      for (const auto& item : request.items) {
        const auto* content = std::get_if<kit::ModelContent>(&item);
        if (content && content->role == kit::ModelContent::Role::Context) {
          const auto label = events.empty() ? "Selected text: " : "\nSelected text: ";
          const auto passage = std::string_view(std::get<std::string>(content->body));
          if (passage.starts_with(selection_label))
            events.emplace_back(kit::ModelTextDelta{label + std::string(passage.substr(selection_label.size()))});
        }
      }
    } else if (result) {
      if (result->error || result->provider_call_id != "release-skill")
        events = {kit::ModelTextDelta{result->error ? result->error->message : "Preview action completed."}};
    } else if (std::ranges::find_if(request.tools, [](const auto& tool) {
                 return tool.tool.id == kit::SkillActivationTool;
               }) != request.tools.end() && !request.available_skills.empty()) {
      const auto& skill = request.available_skills.front().ref;
      const auto args = nlohmann::json{{"source", skill.source.value}, {"id", skill.id.value}, {"version", std::to_string(skill.version)}};
      events = {kit::ModelToolStarted{"release-skill", kit::SkillActivationTool.value},
                kit::ModelToolArguments{"release-skill", args.dump()}, kit::ModelToolFinished{"release-skill"}};
      reason = kit::ModelFinishReason::ToolCalls;
    } else if (latest == "approval" && !request.tools.empty()) {
      events = {kit::ModelTextDelta{"An approval request is ready."},
                kit::ModelToolStarted{"preview-action", request.tools.front().name},
                kit::ModelToolArguments{"preview-action", "{}"}, kit::ModelToolFinished{"preview-action"}};
      reason = kit::ModelFinishReason::ToolCalls;
    } else {
      events = {kit::ModelTextDelta{"Received: "}, kit::ModelTextDelta{std::move(latest)},
                kit::ModelTextDelta{"\n\nEnter 'approval' to try a tool confirmation."}};
    }
    events.emplace_back(kit::ModelFinished{reason, {}});
    co_return kit::AgentResult<std::unique_ptr<kit::ModelTurnStream>>::Success(
        std::make_unique<PreviewStream>(std::move(events)));
  }
};

struct NavigationFailure {
  bool loading;
  kit::AgentError error;
  bool operator==(const NavigationFailure&) const = default;
};

struct PendingSettingsImport {
  std::string source_name;
  agentkit_preview::SettingsBundle bundle;
};

struct PreviewService {
  std::shared_ptr<kit::AgentRuntime> runtime;
  std::shared_ptr<agentkit_preview::CodeWorkspaces> workspaces;
  std::shared_ptr<agentkit_preview::WorktreeForks> worktrees;
  std::optional<File> workspace_evidence;
#ifdef __EMSCRIPTEN__
  std::optional<File> exports;
#endif
  std::shared_ptr<agentkit_preview::RunSettings> run_settings;
  std::shared_ptr<agentkit_preview::LocalFileAccess> local_files;
  std::shared_ptr<agentkit_preview::WebSearchConfigHolder> web_search;
  std::optional<File> model_profiles;
  std::map<kit::ModelProviderRef, std::variant<File, agentkit_preview::ModelProfileInput>> model_revisions;
  bool saving_models = false;
  std::optional<File> settings_file;
  std::optional<File> temp_dir;
  State<agentkit_preview::PreviewSettings> settings{agentkit_preview::PreviewSettings{}};
  State<agentkit_preview::PreviewSettings> applied_settings{agentkit_preview::PreviewSettings{}};
  State<bool> settings_busy{false};
  State<std::shared_ptr<PendingSettingsImport>> pending_settings_import{std::shared_ptr<PendingSettingsImport>{}};
  State<std::string> activation_error{std::string{}};
  bool startup_activation_checked = false;
  std::shared_ptr<agentkit_preview::AttachmentImports> attachments;
  std::shared_ptr<agentkit_preview::UserMemoryStore> memories;
  std::shared_ptr<agentkit_preview::WorkspaceIndexCache> workspace_index;
  std::shared_ptr<agentkit_preview::ImportedSkillSource> imported_skills;
  std::shared_ptr<agentkit_preview::McpConnections> mcp;
  std::shared_ptr<agentkit_preview::ComposerPreferences> preferences;
  std::shared_ptr<agentkit_preview::ConversationNavigationStore> navigation_store;
  State<agentkit_preview::NavigationPreferences> navigation{agentkit_preview::NavigationPreferences{}};
  State<std::optional<NavigationFailure>> navigation_failure{std::optional<NavigationFailure>{}};
  std::deque<agentkit_preview::NavigationEdit> navigation_edits;
  bool saving_navigation = false;
  bool reload_navigation = false;
  std::map<kit::SessionId, agentkit_preview::ComposerDraft> composers;
  State<std::string> preference_load_error{std::string{}};
  std::string model_configuration_error;
  std::optional<kit::WorkspaceId> startup_workspace;
  State<bool> code_available{false};
  using Started = kit::AgentResult<std::shared_ptr<kit::AgentRuntime>>;
  std::optional<Started> startup;
  std::vector<CallbackCompletion<Started>> listeners;
};

[[huxerui::composable]]
View LocalPageCard(File pages, std::string name, std::shared_ptr<kit::Conversation> conversation,
    std::optional<kit::ArtifactRef> artifact, std::optional<kit::ToolCallId> legacy_call) {
  const auto tasks = UseTaskScope();
  const auto busy = UseState(false);
  const auto error = UseState(std::optional<StringResource>{});
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  auto open = [tasks, busy, error, pages, conversation, artifact, legacy_call] {
    if (busy.Get()) return;
    busy = true;
    error = std::nullopt;
    tasks.Launch([busy, error, pages, conversation, artifact, legacy_call]() -> Task<void> {
      const auto current = conversation->Snapshot();
      std::optional<kit::ArtifactPreview> preview;
      std::optional<kit::ResourceRef> legacy;
      if (artifact) {
        auto allowed = co_await conversation->PreviewArtifactAsync(*artifact);
        if (allowed.Succeeded()) preview = std::move(allowed).Value();
      } else if (current && legacy_call) {
        const auto call = std::ranges::find(current->tools, *legacy_call, &kit::ToolCallSnapshot::id);
        if (call != current->tools.end()) legacy = agentkit_preview::LocalPageOutput(*call);
      }
      auto path = co_await RunWorker(agentkit_preview::ResolveLocalPage, pages, preview, std::move(legacy));
      const auto latest = conversation->Snapshot();
      const auto revision = preview ? preview->access_revision : current ? current->access_revision : kit::Revision{};
      if (!path.Succeeded() || !latest || latest->access_revision != revision) {
        error = ::app::strings::ui_local_page_unavailable;
      } else if (!agentkit_preview::OpenLocalPage(path.Value())) {
        error = ::app::strings::ui_local_browser_failed;
      }
      busy = false;
    });
  };
  auto title = name.empty() ? StringVariant{::app::strings::ui_local_html_page} : StringVariant{std::move(name)};
  const Frame icon{.width = 14.0F, .height = 14.0F};
  auto tile = Row{
      Image(::app::images::code).Tint(colors.on_surface_variant).With(icon, LayoutPriority(1.0F)),
      Text(title).Style({Font::FromFamily(theme.typography.family, theme.typography.body_small).WithWeight(FontWeight::Medium),
          colors.on_surface}).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Frame{.max_width = 220.0F}),
      Image(::app::images::open_external).Tint(colors.on_surface_variant).With(icon, LayoutPriority(1.0F)),
  }.OnClick(open).On<ViewEvents::KeyDown>([open](const KeyEvent& event) {
    if (event.key != Key::Enter && event.key != Key::Space) return false;
    if (!event.repeat) open();
    return true;
  }).With(Enabled(!busy.Get()), Focusable{}, PointerCursor(PointerCursorKind::Hand),
      Spacing(9.0F), CrossAlign(CrossAxisAlignment::Center), Frame{.min_height = 34.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 4.0F)), CornerRadius(7.0F), Background(colors.surface_container_low),
      agentkit_preview::PreviewRowIndication(theme, 7.0F), Tooltip(::app::strings::ui_local_open_page),
      Semantics{.role = SemanticRole::Button, .label = ::app::strings::ui_local_open_page, .value = title})
      .Key("open-local-page/" + (artifact ? artifact->id.value : legacy_call ? legacy_call->value : std::string{}));
  std::vector<View> content{std::move(tile)};
  if (error.Get()) content.push_back(Text(*error.Get(), TextRole::Label).With(Foreground(colors.error)));
  return Row{Column(std::move(content)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Start)), Spacer()};
}

[[huxerui::composable]]
View ToolReconciliationDialog(DialogContext dialog, std::shared_ptr<kit::AgentRuntime> runtime, kit::SessionId session,
    kit::ToolCallSnapshot call, std::string details) {
  const auto note = UseState(TextEditingValue{});
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const auto tasks = UseTaskScope();
  const auto resources = UseService<Resources>();
  const bool local = agentkit_preview::CanVerifyLocalFileResult(call);
  const auto submit = [dialog, runtime, session, call, local, note, busy, error, tasks, resources](kit::ToolOutcome outcome) {
    if (busy.Get() || note->text.find_first_not_of(" \r\n\t") == std::string::npos) return;
    busy = true;
    error = "";
    auto explanation = resources->GetString(StringVariant::Format(::app::strings::ui_reconciled_evidence, note->text));
    tasks.Launch([dialog, runtime, session, call, local, explanation = std::move(explanation), outcome, busy, error]() -> Task<void> {
      kit::ToolExecutionResult observed{.outcome = outcome};
      if (local) {
        auto checked = co_await agentkit_preview::VerifyLocalFileResult(call, std::move(explanation));
        if (!checked.Succeeded()) { error = checked.Error().message; busy = false; co_return; }
        observed = std::move(checked).Value();
      } else {
        observed.reason = kit::AgentError{.code = kit::ErrorCode::InvalidState, .message = std::move(explanation)};
      }
      const kit::CommandId command{"ganwork:reconcile/" + call.id.value + "/" + std::to_string(static_cast<int>(observed.outcome))};
      auto result = co_await runtime->ReconcileToolAsync(command, session, call.id, observed);
      busy = false;
      if (!result.Succeeded()) { error = result.Error().message; co_return; }
      dialog.Dismiss();
    });
  };
  std::vector<View> contents{
      Text(::app::strings::ui_verify_tool_outcome, TextRole::Title),
      Text(call.tool.id.value, TextRole::Label),
      Text(local ? ::app::strings::ui_verify_local_result_help : ::app::strings::ui_verify_tool_outcome_help),
  };
  if (!details.empty()) contents.push_back(ScrollView(Text(std::move(details))).With(Frame{.max_height = 130.0F}, ScrollBar()));
  contents.push_back(TextField(note.Get()).Label(::app::strings::ui_verification_evidence)
      .OnChanged([note](const TextEditingValue& value) { note = value; }).Key("tool-verification-evidence"));
  if (!error.Get().empty()) contents.push_back(Text(error.Get(), TextRole::Label));
  const bool enabled = !busy.Get() && !note->composition && note->text.find_first_not_of(" \r\n\t") != std::string::npos;
  std::vector<View> actions{Button(::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); }).With(Enabled(!busy.Get())),
      Button(local ? ::app::strings::ui_verify_local_result : ::app::strings::ui_verified_no_effect)
          .OnClick([submit] { submit(kit::ToolOutcome::Failed); }).With(Enabled(enabled)).Key("tool-verified-no-effect")};
  if (!local) actions.push_back(Button(::app::strings::ui_verified_completed).OnClick([submit] { submit(kit::ToolOutcome::Succeeded); })
      .With(Enabled(enabled)).Key("tool-verified-completed"));
  contents.push_back(Flow(std::move(actions)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
  return Column(std::move(contents)).With(Frame{.width = 480.0F}, Padding(22.0F), Spacing(12.0F),
      CrossAlign(CrossAxisAlignment::Stretch)).Key("tool-reconciliation-dialog");
}

[[huxerui::composable]]
View VerifyToolOutcome(std::shared_ptr<kit::AgentRuntime> runtime, kit::SessionId session,
    kit::ToolCallSnapshot call, std::string details) {
  const auto dialogs = agentkit_preview::UseOptionalPreviewDialogs();
  return Button(::app::strings::ui_verify_tool_outcome).OnClick([dialogs, runtime, session, call, details] {
    if (!dialogs) return;
    agentkit_preview::ShowPreviewDialog(*dialogs, DialogFactory{[runtime, session, call, details](DialogContext dialog) {
      return ToolReconciliationDialog(dialog, runtime, session, call, details);
    }});
  }).Key("verify-tool-outcome");
}

#ifdef _WIN32
[[huxerui::composable]]
View CheckSshToolReceipt(std::shared_ptr<kit::AgentRuntime> runtime, File evidence, kit::SessionId session,
    kit::WorkspaceId workspace, kit::ToolCallId call) {
  const auto tasks = UseTaskScope();
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  return Column{
      Button(::app::strings::ui_ssh_check_receipt).OnClick([runtime, evidence, session, workspace, call, busy, error, tasks] {
        if (busy.Get()) return;
        busy = true;
        error = "";
        tasks.Launch([runtime, evidence, session, workspace, call, busy, error]() -> Task<void> {
          auto received = co_await agentkit_preview::ReadSshToolReceipt(evidence, call, workspace);
          if (!received.Succeeded()) error = received.Error().message;
          else if (received->outcome == kit::ToolOutcome::ResultUnknown)
            error = received->reason->message;
          else {
            const kit::CommandId command{"ganwork:reconcile-ssh/" + call.value};
            auto reconciled = co_await runtime->ReconcileToolAsync(command, session, call, std::move(received).Value());
            if (!reconciled.Succeeded()) error = reconciled.Error().message;
          }
          busy = false;
        });
      }).With(Enabled(!busy.Get())),
      error.Get().empty() ? View(Spacer()) : View(Text(error.Get(), TextRole::Label)),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Start)).Key("verify-ssh-receipt");
}
#endif

[[huxerui::composable]]
View WebSourcesCard(kit::MessageRef message, kit::BlockId block_id, const kit::CustomBlock& custom) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto data = agentkit_preview::EncodeJson(custom.data);
  const auto query = data.value("query", std::string{});
  const auto provider = data.value("provider", std::string{});
  const auto results = data.contains("sources") && data.at("sources").is_array()
      ? data.at("sources")
      : (data.contains("results") && data.at("results").is_array() ? data.at("results") : nlohmann::json::array());
  if (results.empty()) return Text(custom.fallback, TextRole::Label);

  std::vector<View> header_items{
      Text(::app::strings::ui_web_sources, TextRole::Label)
          .Style({Font::FromFamily(theme.typography.family, 12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
  };
  if (!query.empty()) {
    header_items.push_back(Text("· " + query, TextRole::Label)
        .Style({Font::FromFamily(theme.typography.family, 12.0F), colors.on_surface_variant})
        .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()));
  } else {
    header_items.push_back(Spacer().With(Grow()));
  }
  if (!provider.empty()) {
    header_items.push_back(Text(provider, TextRole::Label)
        .Style({Font::FromFamily(theme.typography.family, 11.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant})
        .With(Padding(EdgeInsets::Symmetric(7.0F, 2.0F)), CornerRadius(99.0F), Background(colors.surface_container_high)));
  }

  std::vector<View> rows{
      Row(std::move(header_items)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
  };
  const auto links = agentkit_preview::MakePreviewLinkHandler();
  std::size_t count = 0;
  for (const auto& entry : results) {
    if (!entry.is_object() || count >= 6) break;
    const auto url = entry.value("url", std::string{});
    if (url.empty()) continue;
    const auto title = entry.value("title", std::string{});
    const auto snippet = entry.value("snippet", std::string{});
    const auto source = entry.value("source_name", entry.value("source", std::string{}));
    std::vector<View> item_cols;
    std::vector<View> title_row{
        Text(title.empty() ? url : title)
            .Style({Font::FromFamily(theme.typography.family, 13.0F).WithWeight(FontWeight::Medium), colors.primary})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
    };
    if (!source.empty()) {
      title_row.push_back(Text(source, TextRole::Label)
          .Style({Font::FromFamily(theme.typography.family, 11.0F), colors.on_surface_variant})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis));
    }
    title_row.push_back(Image(::app::images::open_external).Tint(colors.on_surface_variant)
        .With(Frame{.width = 12.0F, .height = 12.0F}, LayoutPriority(1.0F)));
    item_cols.push_back(Row(std::move(title_row)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)));
    if (!snippet.empty()) {
      item_cols.push_back(Text(snippet)
          .Style({Font::FromFamily(theme.typography.family, 12.0F), colors.on_surface_variant})
          .LineLimit(2).Overflow(TextOverflow::Ellipsis));
    }
    auto card = Column(std::move(item_cols)).With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch),
        Padding(EdgeInsets::Symmetric(10.0F, 7.0F)), CornerRadius(8.0F),
        Background(colors.surface_container_low), Border{colors.outline});
    if (links && links->open) {
      auto open_fn = [links, message, block_id, url] {
        static_cast<void>(links->open({message, block_id, url}));
      };
      card = std::move(card).OnClick(open_fn).With(PointerCursor(PointerCursorKind::Hand),
          Semantics{.role = SemanticRole::Button, .label = title.empty() ? url : title});
    }
    rows.push_back(std::move(card).Key("web-source-" + std::to_string(count++)));
  }
  return Column(std::move(rows)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch),
      Padding(10.0F), CornerRadius(10.0F), Background(colors.surface), Border{colors.outline})
      .Key("web-sources/" + block_id.value);
}

std::optional<View> RenderPreviewBlock(const PreviewService& service, const kit::Message& message,
    const kit::ContentBlock& block, std::shared_ptr<kit::Conversation> conversation) {
  const auto page_name = [](const kit::ResourceRef& output) {
    const auto name = std::filesystem::u8path(output.id.value).filename().u8string();
    return std::string(name.begin(), name.end());
  };
  if (const auto* artifact = std::get_if<kit::ArtifactBlock>(&block.body);
      artifact && agentkit_preview::IsLocalPageArtifact(artifact->artifact) && service.workspace_evidence &&
      agentkit_preview::CanOpenLocalPages()) {
    auto name = artifact->name;
    if (const auto current = conversation->Snapshot(); name.empty() && current) {
      for (const auto& call : current->tools) {
        if (std::ranges::find(call.artifacts, artifact->artifact) == call.artifacts.end()) continue;
        if (const auto file = agentkit_preview::LocalPageOutput(call)) name = page_name(*file);
        break;
      }
    }
    return LocalPageCard(service.workspace_evidence->Child("local-pages"), std::move(name), std::move(conversation),
        artifact->artifact, {});
  }
  if (const auto* step = std::get_if<kit::ToolBlock>(&block.body)) {
    const auto current = conversation->Snapshot();
    if (!current) return {};
    const auto call = std::ranges::find(current->tools, step->call, &kit::ToolCallSnapshot::id);
    if (call == current->tools.end()) return {};
    if (!current->summary.active_run && agentkit_preview::CanVerifyLocalFileResult(*call)) {
      std::string targets;
      for (const auto& target : *call->issued_targets) {
        if (!targets.empty()) targets += '\n';
        targets += target.target.value;
      }
      return VerifyToolOutcome(service.runtime, current->summary.id, *call, std::move(targets));
    }
#ifdef _WIN32
    if (call->state == kit::ToolCallState::ResultUnknown && !call->reconciliation && !current->summary.active_run &&
        service.workspace_evidence && current->summary.workspace && agentkit_preview::IsSshWorkspaceMutation(call->tool.id))
      return CheckSshToolReceipt(service.runtime, *service.workspace_evidence, current->summary.id, *current->summary.workspace, call->id);
#endif
    if (call->state == kit::ToolCallState::ResultUnknown && !call->reconciliation && !current->summary.active_run &&
        (!call->issued_targets || call->issued_targets->empty()) && call->effects.empty() && call->artifacts.empty() &&
        (call->tool.id == agentkit_preview::RunPowerShell ||
         (call->tool.catalog && call->tool.catalog->value.starts_with("ganwork.mcp/")))) {
      const auto interaction = std::ranges::find_if(current->interactions, [&](const auto& item) {
        const auto* approval = std::get_if<kit::ToolApproval>(&item.body);
        return approval && approval->call == call->id;
      });
      auto detail = interaction == current->interactions.end() ? call->progress : std::get<kit::ToolApproval>(interaction->body).preview.summary;
      return VerifyToolOutcome(service.runtime, current->summary.id, *call, std::move(detail));
    }
    if ((call->tool.id == agentkit_preview::RunCodeTests || call->tool.id == agentkit_preview::RunWorkspaceTests) &&
        call->output_message == message.ref) return agentkit_preview::CTestActivity(message);
    if (service.workspace_evidence && agentkit_preview::CanOpenLocalPages() && call->output_message == message.ref &&
        !agentkit_preview::HasLocalPagePublication(message) &&
        !std::ranges::any_of(call->artifacts, agentkit_preview::IsLocalPageArtifact)) {
      if (const auto file = agentkit_preview::LocalPageOutput(*call)) {
        return LocalPageCard(service.workspace_evidence->Child("local-pages"), page_name(*file), std::move(conversation),
            {}, call->id);
      }
    }
    if (agentkit_preview::IsCodePatchTool(call->tool.id) && !call->effects.empty() && service.workspace_evidence) {
      auto workspace = current->summary.workspace ? service.workspaces->Find(*current->summary.workspace) : std::nullopt;
      return agentkit_preview::WorkspaceChangeActivity(std::move(conversation), service.runtime, *call,
          std::move(workspace), *service.workspace_evidence);
    }
    return {};
  }
  if (const auto* custom = std::get_if<kit::CustomBlock>(&block.body)) {
    if (custom->type == kit::WebSourcesContent)
      return WebSourcesCard(message.ref, block.id, *custom);
    if (custom->type == agentkit_preview::ReportChart)
      return agentkit_preview::RenderReportChart({message.ref, block.id}, *custom, std::move(conversation));
#ifdef __EMSCRIPTEN__
    if (custom->type == agentkit_preview::BrowserPresentationExport && service.exports)
      return agentkit_preview::RenderBrowserPresentationExport(*custom, *service.exports, service.runtime);
#endif
    return {};
  }
  return agentkit_preview::RenderCTestDiagnostics(message, block);
}

kit::Async<std::shared_ptr<kit::AgentRuntime>> WaitForRuntime(std::shared_ptr<PreviewService> service) {
  if (service->startup) co_return *service->startup;
  auto listen = [service](CallbackCompletion<PreviewService::Started> reply) {
    if (service->startup) reply.Complete(*service->startup);
    else service->listeners.push_back(std::move(reply));
    return std::function<void()>{};
  };
  co_return co_await AwaitCallback<PreviewService::Started>(std::move(listen));
}

void Require(kit::AgentResult<void> result) {
  if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
}

std::string Environment(const char* name) {
  const auto* value = std::getenv(name);
  return value ? std::string(value) : std::string{};
}

constexpr std::string_view workspace_project = "preview.workspace/";
const auto& preview_user = agentkit_preview::PreviewUser;

using agentkit_preview::ConversationGroup;
using agentkit_preview::NavigationPreferences;

void SaveNavigation(const std::shared_ptr<PreviewService>& service) {
  if (service->saving_navigation || (!service->reload_navigation && service->navigation_edits.empty())) return;
  service->saving_navigation = true;
  UseApplicationTaskScope().Launch([service]() -> Task<void> {
    while (service->reload_navigation || !service->navigation_edits.empty()) {
      if (std::exchange(service->reload_navigation, false)) {
        auto loaded = co_await service->navigation_store->LoadAsync(preview_user);
        if (!loaded.Succeeded()) {
          service->reload_navigation = true;
          service->navigation_failure = NavigationFailure{true, loaded.Error()};
          break;
        }
        service->navigation = std::move(loaded).Value();
        service->navigation_failure = std::nullopt;
        continue;
      }
      auto saved = co_await service->navigation_store->EditAsync(preview_user, service->navigation_edits.front());
      if (!saved.Succeeded()) {
        if (saved.Error().code == kit::ErrorCode::Conflict || saved.Error().code == kit::ErrorCode::NotFound) {
          auto latest = co_await service->navigation_store->LoadAsync(preview_user);
          if (latest.Succeeded()) service->navigation = std::move(latest).Value();
        }
        service->navigation_failure = NavigationFailure{false, saved.Error()};
        break;
      }
      service->navigation = std::move(saved).Value();
      service->navigation_edits.pop_front();
      service->navigation_failure = std::nullopt;
    }
    service->saving_navigation = false;
  });
}

void EditNavigation(const std::shared_ptr<PreviewService>& service, agentkit_preview::NavigationEdit edit) {
  service->navigation_edits.push_back(std::move(edit));
  if (!service->navigation_failure.Get()) SaveNavigation(service);
}

std::optional<std::string> GroupFor(const NavigationPreferences& navigation, const kit::SessionId& session) {
  auto found = navigation.memberships.find(session);
  return found == navigation.memberships.end() ? std::nullopt : std::optional{found->second};
}

void PlaceConversation(const std::shared_ptr<PreviewService>& service, kit::SessionId session,
                       std::optional<std::string> group, std::optional<std::string> expected = {}) {
  EditNavigation(service, [session = std::move(session), group = std::move(group),
                           expected = std::move(expected)](NavigationPreferences& data) {
    const auto current = GroupFor(data, session);
    if (current != expected && current != group)
      return kit::AgentResult<void>::Failure({.code = kit::ErrorCode::Conflict, .message = "This conversation moved to another group"});
    if (group) {
      if (std::ranges::find(data.groups, *group, &ConversationGroup::id) == data.groups.end())
        return kit::AgentResult<void>::Failure({.code = kit::ErrorCode::NotFound, .message = "The conversation group is no longer available"});
      data.memberships.insert_or_assign(session, *group);
    } else {
      data.memberships.erase(session);
    }
    return kit::AgentResult<void>::Success();
  });
}

void SaveComposerPreference(std::shared_ptr<PreviewService> service, kit::SessionId id) {
  auto& composer = service->composers.at(id);
  if (composer.saving_preference) return;
  composer.saving_preference = true;
  UseApplicationTaskScope().Launch([service, id = std::move(id)]() -> Task<void> {
    auto& draft = service->composers.at(id);
    for (;;) {
      const auto setting = draft.next.Get();
      auto saved = co_await service->preferences->SaveAsync(preview_user, id, setting);
      if (setting != draft.next.Get()) continue;
      draft.preference_error = saved.Succeeded() ? "" : "Could not save this conversation's run settings";
      draft.saving_preference = false;
      co_return;
    }
  });
}

kit::ProjectId ProjectFor(std::optional<kit::WorkspaceId> workspace) {
  return {workspace ? std::string(workspace_project) + workspace->value : std::string("preview.local")};
}

struct PreviewModelOptions {
  std::string model;
  std::string base_url;
  std::string provider;
  std::string protocol;
  std::string api_key;
  std::string anthropic_version;
  bool allow_server_state = false;
  bool persist_resume_state = false;
  bool image_input = false;
  bool file_input = false;
  std::string credential_environment;
  bool reasoning_summary = false;
};

std::optional<kit::ModelRegistration> ConfiguredModel(PreviewModelOptions options, std::string_view slot,
    std::optional<kit::ModelProviderRef> revision = {}) {
  const auto identity_for = [slot, revision, image = options.image_input, file = options.file_input](std::string base) {
    if (revision) return *revision;
    if (image || file) base += "/media/" + std::to_string(image) + "/" + std::to_string(file);
    if (!slot.empty()) base = "preview.profile/" + std::string(slot) + "/" + base;
    return kit::ModelProviderRef{{std::move(base)}, 1};
  };
  auto& model = options.model;
  auto& url = options.base_url;
  auto& provider = options.provider;
  const auto& protocol = options.protocol;
  if (model.empty() && url.empty() && provider.empty() && protocol.empty()) return {};
  if (model.empty() || url.empty()) throw std::invalid_argument("Set both AgentKit model and base URL");
  if (provider.empty()) provider = protocol == "messages" ? "anthropic" :
      protocol == "generate-content" || protocol == "interactions" ? "gemini" : "openai";
  if (options.image_input && !agentkit_preview::SupportsImageInput(protocol))
    throw std::invalid_argument("This model protocol does not support image input");
  if (options.file_input && protocol != "generate-content" && protocol != "interactions")
    throw std::invalid_argument("Document attachments require Gemini GenerateContent or Interactions");
  if (options.reasoning_summary && (provider != "openai" || protocol != "responses"))
    throw std::invalid_argument("Reasoning summaries require a supporting OpenAI Responses model");
  const auto connect = [](auto registration) {
    if (!registration.Succeeded()) throw std::invalid_argument(registration.Error().message);
    return std::move(registration).Value();
  };
  std::function<kit::Async<std::string>()> credential;
  if (!options.credential_environment.empty()) {
    credential = [name = std::move(options.credential_environment)]() -> kit::Async<std::string> {
      auto token = Environment(name.c_str());
      if (token.empty()) co_return kit::AgentResult<std::string>::Failure({
          .code = kit::ErrorCode::ProviderFailure, .message = "Model API key environment variable is unset: " + name});
      co_return kit::AgentResult<std::string>::Success(std::move(token));
    };
  } else if (!options.api_key.empty()) {
    credential = [token = std::move(options.api_key)]() -> kit::Async<std::string> {
      co_return kit::AgentResult<std::string>::Success(token);
    };
  }
  if (protocol == "responses") {
    const std::map<std::string_view, kit::ResponsesDialect> dialects{
        {"openai", kit::ResponsesDialect::OpenAI}, {"deepseek", kit::ResponsesDialect::DeepSeek},
        {"glm", kit::ResponsesDialect::GlmCompatible}};
    const auto dialect = dialects.find(provider);
    if (dialect == dialects.end()) throw std::invalid_argument("Unknown AgentKit Responses provider");
    const bool store = dialect->second == kit::ResponsesDialect::GlmCompatible &&
        options.allow_server_state;
    const bool persist = options.persist_resume_state;
    auto provider_prefix = std::string("preview.responses/");
    if (provider != "openai" || persist) {
      provider_prefix += provider + "/" + std::to_string(store) + "/" + std::to_string(persist) + "/";
    }
    if (options.reasoning_summary) provider_prefix += "summary/";
    const auto identity = identity_for(provider_prefix + std::to_string(url.size()) + "/" + url + model);
    return connect(kit::MakeResponsesModel({.ref = identity, .model = std::move(model), .base_url = std::move(url),
        .bearer_token = std::move(credential), .allow_persist_resume_state = persist,
        .output_format = kit::ResponsesOutputFormat::JsonObject, .dialect = dialect->second, .allow_server_state = store,
        .reasoning_summary = options.reasoning_summary}));
  }
  if (protocol == "messages") {
    const std::map<std::string_view, kit::MessagesDialect> dialects{
        {"anthropic", kit::MessagesDialect::Anthropic}, {"deepseek", kit::MessagesDialect::DeepSeek},
        {"glm", kit::MessagesDialect::GlmCompatible}};
    const auto dialect = dialects.find(provider);
    if (dialect == dialects.end()) throw std::invalid_argument("Unknown AgentKit Messages provider");
    auto api_version = std::move(options.anthropic_version);
    if (api_version.empty()) api_version = "2023-06-01";
    const auto identity = identity_for("preview.messages/" + provider + "/" + api_version +
        "/" + std::to_string(url.size()) + "/" + url + model);
    const auto output = dialect->second == kit::MessagesDialect::Anthropic
        ? kit::MessagesOutputFormat::JsonSchema : kit::MessagesOutputFormat::PromptedJson;
    return connect(kit::MakeMessagesModel({.ref = identity, .model = std::move(model), .base_url = std::move(url),
        .dialect = dialect->second, .api_key = std::move(credential),
        .api_version = std::move(api_version), .output_format = output}));
  }
  if (protocol == "generate-content") {
    if (provider != "gemini") throw std::invalid_argument("Unknown AgentKit GenerateContent provider");
    const auto identity = identity_for("preview.generate-content/" + std::to_string(url.size()) + "/" + url + model);
    return connect(kit::MakeGeminiGenerateContentModel({.ref = identity, .model = std::move(model),
        .base_url = std::move(url), .api_key = std::move(credential),
        .image_input = options.image_input, .file_input = options.file_input}));
  }
  if (protocol == "interactions") {
    if (provider != "gemini") throw std::invalid_argument("Unknown AgentKit Interactions provider");
    const bool store = options.allow_server_state;
    const bool persist = options.persist_resume_state;
    const auto identity = identity_for("preview.interactions/" + std::to_string(store) + "/" +
        std::to_string(persist) + "/" + std::to_string(url.size()) + "/" + url + model);
    return connect(kit::MakeGeminiInteractionsModel({.ref = identity, .model = std::move(model),
        .base_url = std::move(url), .api_key = std::move(credential),
        .image_input = options.image_input, .file_input = options.file_input, .allow_server_state = store,
        .allow_persist_resume_state = persist}));
  }
  if (!protocol.empty() && protocol != "chat-completions") throw std::invalid_argument("Unknown AgentKit model protocol");
  const std::map<std::string_view, kit::ChatCompletionsDialect> dialects{
      {"openai", kit::ChatCompletionsDialect::OpenAI}, {"deepseek", kit::ChatCompletionsDialect::DeepSeek},
      {"gemini", kit::ChatCompletionsDialect::GeminiCompatible}, {"glm", kit::ChatCompletionsDialect::GlmCompatible},
      {"compatible", kit::ChatCompletionsDialect::Compatible}};
  auto dialect = dialects.find(provider);
  if (dialect == dialects.end()) throw std::invalid_argument("Unknown AgentKit Chat Completions provider");
  const auto identity = identity_for("preview.chat/" + provider + "/" + std::to_string(url.size()) + "/" + url + model);
  const bool tools_via_json = (provider == "compatible" || provider == "gemini") && model == "gemini-4-hydrogen";
  kit::ChatCompletionsOptions chat{
      .ref = identity, .model = std::move(model), .base_url = std::move(url), .dialect = dialect->second,
      .bearer_token = std::move(credential),
      .request_usage = provider == "openai",
      .developer_role = provider == "openai",
      .output_format = kit::ChatOutputFormat::JsonObject,
      .tools_via_json = tools_via_json, .image_input = options.image_input};
  if (provider == "deepseek" || provider == "glm") chat.thinking = false;
  return connect(kit::MakeChatCompletionsModel(std::move(chat)));
}

bool ValidModelProfileName(std::string_view profile) {
  return !profile.empty() && profile.size() <= 32 && std::ranges::all_of(profile, [](char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
  });
}

#ifndef __EMSCRIPTEN__
using agentkit_preview::ModelKeyEnvironment;
using agentkit_preview::TrimModelField;

constexpr std::size_t max_model_key_bytes = 4096;

#ifdef _WIN32
struct LocalCredentialData {
  DATA_BLOB blob{};

  ~LocalCredentialData() {
    if (!blob.pbData) return;
    SecureZeroMemory(blob.pbData, blob.cbData);
    LocalFree(blob.pbData);
  }
};

std::vector<std::uint8_t> ProtectModelKey(std::string& key) {
  DATA_BLOB input{static_cast<DWORD>(key.size()), reinterpret_cast<BYTE*>(key.data())};
  LocalCredentialData output;
  if (!CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.blob)) {
    throw std::runtime_error("Windows could not protect the model API key.");
  }
  return {output.blob.pbData, output.blob.pbData + output.blob.cbData};
}

std::string UnprotectModelKey(const nlohmann::json& value) {
  if (!value.is_array() || value.empty() || value.size() > max_model_key_bytes * 2) {
    throw std::runtime_error("The protected model API key is invalid.");
  }
  auto bytes = value.get<std::vector<std::uint8_t>>();
  DATA_BLOB input{static_cast<DWORD>(bytes.size()), bytes.data()};
  LocalCredentialData output;
  if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.blob) ||
      !output.blob.cbData || output.blob.cbData > max_model_key_bytes) {
    throw std::runtime_error("Windows could not read the protected model API key.");
  }
  return {reinterpret_cast<const char*>(output.blob.pbData), output.blob.cbData};
}
#endif

void NormalizeModelProfile(agentkit_preview::ModelProfileInput& profile) {
  profile.model = TrimModelField(std::move(profile.model));
  profile.base_url = TrimModelField(std::move(profile.base_url));
  while (profile.base_url.ends_with('/')) profile.base_url.pop_back();
  profile.api_key = TrimModelField(std::move(profile.api_key));
}

kit::ModelRegistration MakeProfileModel(const agentkit_preview::ModelProfileInput& profile, std::string environment,
    std::optional<kit::ModelProviderRef> revision = {}) {
  const std::string_view url = profile.base_url;
  const auto scheme = url.starts_with("https://") ? 8 : url.starts_with("http://") ? 7 : 0;
  const auto authority = url.substr(scheme, url.find('/', scheme) - scheme);
  if (profile.model.empty() || profile.model.size() > 256 || url.size() > 2048 || !scheme || authority.empty() ||
      authority.find('@') != std::string_view::npos || url.find_first_of("?#\\ \t\r\n") != std::string_view::npos) {
    throw std::invalid_argument("Enter a model ID and an HTTP(S) API base URL without credentials, query, or fragment.");
  }
  if (profile.api_key.size() > max_model_key_bytes ||
      profile.api_key.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos) {
    throw std::invalid_argument("Enter a single-line API key of at most 4096 bytes.");
  }
  auto model = ConfiguredModel({.model = profile.model, .base_url = profile.base_url, .provider = profile.provider,
      .protocol = profile.protocol, .api_key = environment.empty() ? profile.api_key : std::string{},
      .image_input = profile.image_input, .file_input = profile.file_input,
      .credential_environment = std::move(environment), .reasoning_summary = profile.reasoning_summary}, {}, std::move(revision));
  model->context_limits = profile.limits;
  return std::move(model).value();
}

agentkit_preview::ModelProfileInput ReadModelProfile(const nlohmann::json& record) {
  auto key = record.value("api_key_reference", std::string{});
  if (!key.empty() && ModelKeyEnvironment(key).empty()) throw std::invalid_argument("Invalid model API key reference");
  if (const auto encrypted = record.find("protected_api_key"); encrypted != record.end()) {
#ifdef _WIN32
    if (!key.empty()) throw std::invalid_argument("Conflicting model API keys");
    key = UnprotectModelKey(*encrypted);
#else
    throw std::invalid_argument("The model API key was protected on Windows");
#endif
  }
  const auto limit = [&](const char* name) -> std::optional<std::uint64_t> {
    const auto value = record.find(name);
    if (value == record.end() || !value->is_number_unsigned()) return {};
    const auto tokens = value->get<std::uint64_t>();
    return tokens ? std::optional{tokens} : std::nullopt;
  };
  const auto strengths = record.value("strengths", record.value("experts", nlohmann::json::object()));
  const auto strength = [&strengths](const char* field) {
    using agentkit_preview::ModelStrength;
    const auto value = strengths.value(field, std::string{});
    return value == "strong" ? ModelStrength::Strong : value == "typical" ? ModelStrength::Typical : ModelStrength::Unknown;
  };
  return {.model = record.at("model").get<std::string>(), .base_url = record.at("base_url").get<std::string>(),
      .protocol = record.at("protocol").get<std::string>(), .provider = record.at("provider").get<std::string>(),
      .api_key = std::move(key), .image_input = record.value("image_input", false), .file_input = record.value("file_input", false),
      .reasoning_summary = record.value("reasoning_summary", false),
      .limits = {limit("context_window"), limit("max_input_tokens"), limit("max_output_tokens")},
      .strengths = {strength("code"), strength("reasoning"), strength("vision")}};
}

Task<void> LoadModelProfiles(const std::shared_ptr<PreviewService>& service, const File& directory,
                             std::vector<kit::ModelRegistration>& models) {
  if (!co_await directory.CreateDirectoriesAsync()) {
    service->model_configuration_error = "Could not open saved model profiles.";
    co_return;
  }
  auto files = co_await directory.ListChildrenAsync();
  if (!files.Succeeded()) {
    service->model_configuration_error = "Could not read saved model profiles.";
    co_return;
  }
  std::ranges::sort(files.Value(), {}, &File::Name);
  for (const auto& file : files.Value()) {
    const auto name = file.Name();
    if (!name.ends_with(".json") && !name.ends_with(".removed")) continue;
    try {
      auto raw = co_await file.ReadStringAsync();
      if (!raw.Succeeded()) throw std::runtime_error("Could not read model profile");
      if (name.ends_with(".removed")) {
        if (raw->empty() || raw->size() > 4096) throw std::invalid_argument("Invalid removed model ID");
        service->run_settings->RetireModel({std::move(raw).Value()});
        continue;
      }
      const auto record = nlohmann::json::parse(raw.Value());
      auto profile = ReadModelProfile(record);
      std::optional<kit::ModelProviderRef> revision;
      if (record.contains("profile_id")) {
        if (!record.at("revision").is_number_unsigned()) throw std::invalid_argument("Invalid model profile revision");
        revision = kit::ModelProviderRef{{record.at("profile_id").get<std::string>()}, record.at("revision").get<kit::Revision>()};
        if (revision->id.value.empty() || !revision->version) throw std::invalid_argument("Invalid model profile revision");
      }
      auto model = MakeProfileModel(profile, ModelKeyEnvironment(profile.api_key), std::move(revision));
      if (std::ranges::find(models, model.ref, &kit::ModelRegistration::ref) == models.end()) {
        service->model_revisions.emplace(model.ref, file);
        service->run_settings->AddModel(model, {}, profile.limits, true, profile.strengths);
        models.push_back(std::move(model));
      }
    } catch (const std::exception&) {
      service->model_configuration_error = "Some saved model profiles could not be loaded.";
    }
  }
}

kit::Async<kit::ModelProviderRef> SaveModelProfile(std::shared_ptr<PreviewService> service,
    agentkit_preview::ModelProfileInput profile, std::optional<kit::ModelProviderRef> previous = {}) {
  using Result = kit::AgentResult<kit::ModelProviderRef>;
  const auto resources = UseService<Resources>();
  if (service->saving_models) co_return Result::Failure({.code = kit::ErrorCode::Busy,
      .message = resources->GetString(::app::strings::ui_model_save_in_progress)});
  service->saving_models = true;
  const auto saving = std::unique_ptr<bool, void(*)(bool*)>{&service->saving_models, [](bool* flag) { *flag = false; }};
  if (previous && (service->run_settings->CurrentModel(previous) != previous || !service->model_revisions.contains(*previous))) {
    co_return Result::Failure({.code = kit::ErrorCode::Conflict, .message = resources->GetString(::app::strings::ui_model_edit_stale)});
  }
  if (previous && previous->version == std::numeric_limits<kit::Revision>::max())
    co_return Result::Failure({.code = kit::ErrorCode::Conflict, .message = resources->GetString(::app::strings::ui_model_edit_revision_limit)});
  NormalizeModelProfile(profile);
  kit::ModelRegistration model;
  std::string environment;
  try {
    environment = ModelKeyEnvironment(profile.api_key);
    const kit::ModelProviderRef revision = previous ? kit::ModelProviderRef{previous->id, previous->version + 1}
        : kit::ModelProviderRef{{"preview.model/" + kit::NewCommandId().value}, 1};
    model = MakeProfileModel(profile, environment, revision);
  } catch (const std::invalid_argument& error) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = error.what()});
  }
  const auto existing = service->run_settings->Models(agentkit_preview::GeneralAgent);
  if (std::ranges::any_of(existing, [&](const auto& choice) {
        const auto& endpoint = choice.connection;
        return choice.ref.id != model.ref.id && endpoint.provider == model.endpoint.provider &&
            endpoint.model == model.endpoint.model && endpoint.protocol == model.endpoint.protocol &&
            endpoint.base_url == model.endpoint.base_url && choice.capabilities.image_input == profile.image_input &&
            choice.capabilities.file_input == profile.file_input;
      })) {
    co_return Result::Failure({.code = kit::ErrorCode::Conflict, .message = "This model and endpoint are already registered."});
  }
  const auto name = kit::NewCommandId().value;
  const auto target = service->model_profiles->Child(name + ".json");
  const auto pending = service->model_profiles->Child(name + ".pending");
  auto record = nlohmann::json{{"profile_id", model.ref.id.value}, {"revision", model.ref.version},
      {"model", profile.model}, {"base_url", profile.base_url},
      {"protocol", profile.protocol}, {"provider", profile.provider},
      {"image_input", profile.image_input}, {"file_input", profile.file_input}, {"reasoning_summary", profile.reasoning_summary}};
  const auto strength = [](agentkit_preview::ModelStrength value) {
    using agentkit_preview::ModelStrength;
    return value == ModelStrength::Strong ? "strong" : value == ModelStrength::Typical ? "typical" : "unknown";
  };
  record["strengths"] = {{"code", strength(profile.strengths.code)}, {"reasoning", strength(profile.strengths.reasoning)},
      {"vision", strength(profile.strengths.vision)}};
  if (profile.limits.context_window) record["context_window"] = *profile.limits.context_window;
  if (profile.limits.max_input_tokens) record["max_input_tokens"] = *profile.limits.max_input_tokens;
  if (profile.limits.max_output_tokens) record["max_output_tokens"] = *profile.limits.max_output_tokens;
  const bool direct = !profile.api_key.empty() && environment.empty();
  if (!environment.empty()) record["api_key_reference"] = profile.api_key;
#ifdef _WIN32
  if (direct) {
    try {
      record["protected_api_key"] = ProtectModelKey(profile.api_key);
    } catch (const std::runtime_error& error) {
      co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure, .message = error.what()});
    }
  }
  const bool persist = true;
#else
  const bool persist = !direct;
#endif
  if (persist && (!co_await pending.WriteStringAsync(record.dump()) || !co_await pending.MoveToAsync(target))) {
    static_cast<void>(co_await pending.DeleteAsync());
    co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure, .message = "Could not save this model profile."});
  }
  auto registered = service->runtime->RegisterModel(model);
  if (!registered.Succeeded()) {
    if (persist) static_cast<void>(co_await target.DeleteAsync());
    co_return Result::Failure(registered.Error());
  }
  service->run_settings->AddModel(model, {}, profile.limits, true, profile.strengths);
  if (persist) service->model_revisions.emplace(model.ref, target);
  else service->model_revisions.emplace(model.ref, std::move(profile));
  if (previous) {
    for (auto& [id, composer] : service->composers) {
      auto next = composer.next.Get();
      if (!next.model || next.model->id != model.ref.id) continue;
      next.model = model.ref;
      composer.next = std::move(next);
    }
  }
  if (!service->run_settings->DefaultModel(agentkit_preview::CodeAgent)) {
    service->run_settings->SetDefaults(*service->run_settings->DefaultModel(agentkit_preview::GeneralAgent), model.ref);
  }
  service->code_available = true;
  co_return Result::Success(std::move(model.ref));
}

kit::Async<kit::ModelProviderRef> UpdateModelProfile(std::shared_ptr<PreviewService> service,
    kit::ModelProviderRef previous, std::string endpoint, std::optional<std::string> new_key,
    agentkit_preview::ModelLimits limits, bool image_input, agentkit_preview::ModelStrengths strengths) {
  using Result = kit::AgentResult<kit::ModelProviderRef>;
  const auto resources = UseService<Resources>();
  const auto found = service->model_revisions.find(previous);
  if (found == service->model_revisions.end()) co_return Result::Failure({.code = kit::ErrorCode::NotFound,
      .message = resources->GetString(::app::strings::ui_saved_model_unavailable)});
  agentkit_preview::ModelProfileInput profile;
  if (const auto* file = std::get_if<File>(&found->second)) {
    const auto read_failure = [&] {
      return Result::Failure({.code = kit::ErrorCode::PersistenceFailure,
          .message = resources->GetString(::app::strings::ui_model_profile_read_failed)});
    };
    auto raw = co_await file->ReadStringAsync();
    if (!raw.Succeeded()) co_return read_failure();
    try { profile = ReadModelProfile(nlohmann::json::parse(raw.Value())); }
    catch (const std::exception&) { co_return read_failure(); }
  } else {
    profile = std::get<agentkit_preview::ModelProfileInput>(found->second);
  }
  endpoint = TrimModelField(std::move(endpoint));
  while (endpoint.ends_with('/')) endpoint.pop_back();
  if (new_key) *new_key = TrimModelField(std::move(*new_key));
  if (service->run_settings->CurrentModel(previous) == previous && endpoint == profile.base_url &&
      (!new_key || *new_key == profile.api_key) && limits == profile.limits && image_input == profile.image_input &&
      strengths == profile.strengths)
    co_return Result::Success(std::move(previous));
  profile.base_url = std::move(endpoint);
  if (new_key) profile.api_key = std::move(*new_key);
  profile.limits = std::move(limits);
  profile.image_input = image_input;
  profile.strengths = strengths;
  co_return co_await SaveModelProfile(std::move(service), std::move(profile), std::move(previous));
}

kit::Async<void> RemoveModelProfile(std::shared_ptr<PreviewService> service, kit::ModelProviderRef model) {
  using Result = kit::AgentResult<void>;
  const auto resources = UseService<Resources>();
  if (service->saving_models) co_return Result::Failure({.code = kit::ErrorCode::Busy,
      .message = resources->GetString(::app::strings::ui_model_save_in_progress)});
  if (service->run_settings->CurrentModel(model) != model || !service->model_revisions.contains(model))
    co_return Result::Failure({.code = kit::ErrorCode::Conflict, .message = resources->GetString(::app::strings::ui_model_edit_stale)});
  service->saving_models = true;
  const auto saving = std::unique_ptr<bool, void(*)(bool*)>{&service->saving_models, [](bool* flag) { *flag = false; }};
  const auto name = kit::NewCommandId().value;
  const auto pending = service->model_profiles->Child(name + ".pending");
  const auto target = service->model_profiles->Child(name + ".removed");
  if (!co_await pending.WriteStringAsync(model.id.value) || !co_await pending.MoveToAsync(target)) {
    static_cast<void>(co_await pending.DeleteAsync());
    co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure, .message = resources->GetString(::app::strings::ui_model_remove_failed)});
  }
  service->run_settings->RetireModel(model.id);
  auto settings = service->settings.Get();
  agentkit_preview::ClearRetiredModelRoles(settings, *service->run_settings);
  service->settings = std::move(settings);
  service->code_available = service->run_settings->DefaultModel(agentkit_preview::CodeAgent).has_value();
  co_return Result::Success();
}

std::optional<kit::ModelRegistration> ConfiguredEnvironmentModel(std::string_view slot = {}) {
  const std::string prefix = slot.empty() ? "HUXERUI_AGENTKIT_" : "HUXERUI_AGENTKIT_" + std::string(slot) + "_";
  const auto read = [&prefix](std::string_view name) { return Environment((prefix + std::string(name)).c_str()); };
  return ConfiguredModel({read("MODEL"), read("BASE_URL"), read("PROVIDER"), read("PROTOCOL"), read("API_KEY"),
      read("ANTHROPIC_VERSION"), read("ALLOW_SERVER_STATE") == "1", read("PERSIST_RESUME_STATE") == "1",
      read("IMAGE_INPUT") == "1", read("FILE_INPUT") == "1", {}, read("REASONING_SUMMARY") == "1"}, slot);
}

std::vector<kit::ModelRegistration> ConfiguredModels() {
  std::vector<kit::ModelRegistration> configured;
  if (auto model = ConfiguredEnvironmentModel()) configured.push_back(std::move(*model));
  const auto slots = Environment("HUXERUI_AGENTKIT_MODEL_PROFILES");
  if (slots.ends_with(',')) throw std::invalid_argument("Invalid AgentKit model profile name");
  std::string_view remaining(slots);
  std::set<std::string_view> names;
  while (!remaining.empty()) {
    const auto comma = remaining.find(',');
    const auto slot = remaining.substr(0, comma);
    if (!ValidModelProfileName(slot) || !names.insert(slot).second)
      throw std::invalid_argument("Invalid AgentKit model profile name");
    auto model = ConfiguredEnvironmentModel(slot);
    if (!model) throw std::invalid_argument("Configure a base URL and model for every AgentKit model profile");
    configured.push_back(std::move(*model));
    if (comma == std::string_view::npos) break;
    remaining.remove_prefix(comma + 1);
  }
  return configured;
}

std::optional<kit::AgentResult<kit::ModelRegistration>> ConfiguredReviewModel() {
  using Result = kit::AgentResult<kit::ModelRegistration>;
  try {
    if (auto model = ConfiguredEnvironmentModel("REVIEW")) return Result::Success(std::move(*model));
    if (Environment("HUXERUI_AGENTKIT_REVIEW_API_KEY").empty()) return {};
  } catch (const std::invalid_argument&) {
  }
  return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Review model configuration is incomplete or invalid"});
}
#else
EM_JS_DEPS(agentkit_model_configuration, "$stringToNewUTF8");
EM_JS(char*, ReadBrowserModelConfiguration, (), {
  return stringToNewUTF8(Module['agentkitModelConfiguration'] ?? '{}');
});

struct BrowserModelConfiguration {
  std::vector<kit::ModelRegistration> models;
  std::optional<kit::AgentResult<kit::ModelRegistration>> reviewer;
  std::string error;
};

kit::ModelRegistration BrowserModel(const nlohmann::json& profile, std::string_view slot, bool reviewer) {
  constexpr std::array<std::string_view, 9> keys{
      "model", "base_url", "provider", "protocol", "anthropic_version", "allow_server_state", "persist_resume_state",
      "image_input", "file_input"};
  if (!profile.is_object()) throw std::invalid_argument("Expected a model profile");
  for (const auto& field : profile.items()) {
    const auto& key = field.key();
    if ((!reviewer && key == "id") || std::ranges::find(keys, key) != keys.end()) continue;
    throw std::invalid_argument("Unknown model profile field");
  }
  auto model = ConfiguredModel({
      .model = profile.at("model").get<std::string>(),
      .base_url = profile.at("base_url").get<std::string>(),
      .provider = profile.value("provider", std::string{}),
      .protocol = profile.value("protocol", std::string{}),
      .anthropic_version = profile.value("anthropic_version", std::string{}),
      .allow_server_state = profile.value("allow_server_state", false),
      .persist_resume_state = profile.value("persist_resume_state", false),
      .image_input = profile.value("image_input", false), .file_input = profile.value("file_input", false)}, slot);
  if (!model) throw std::invalid_argument("Provide a model and base URL");
  return std::move(*model);
}

BrowserModelConfiguration ConfiguredBrowserModels() {
  using Review = kit::AgentResult<kit::ModelRegistration>;
  BrowserModelConfiguration configured;
  std::unique_ptr<char, decltype(&std::free)> raw(ReadBrowserModelConfiguration(), &std::free);
  try {
    const auto config = nlohmann::json::parse(raw ? raw.get() : "{}");
    if (config.is_object() && config.contains("error")) {
      configured.error = "Could not load agentkit-models.json.";
      return configured;
    }
    if (!config.is_object()) throw std::invalid_argument("Expected a model directory");
    for (const auto& field : config.items()) {
      if (field.key() != "profiles" && field.key() != "reviewer")
        throw std::invalid_argument("Unknown model directory field");
    }
    if (const auto profiles = config.find("profiles"); profiles != config.end()) {
      std::set<std::string> names;
      for (const auto& profile : profiles->get_ref<const nlohmann::json::array_t&>()) {
        auto name = profile.at("id").get<std::string>();
        if (!ValidModelProfileName(name) || !names.insert(name).second)
          throw std::invalid_argument("Invalid model profile ID");
        configured.models.push_back(BrowserModel(profile, name, false));
      }
    }
    if (const auto reviewer = config.find("reviewer"); reviewer != config.end()) {
      try {
        configured.reviewer = Review::Success(BrowserModel(*reviewer, "REVIEW", true));
      } catch (const std::exception&) {
        configured.reviewer = Review::Failure({
            .code = kit::ErrorCode::InvalidArgument, .message = "Review model configuration is incomplete or invalid"});
      }
    }
  } catch (const std::exception&) {
    configured.models.clear();
    configured.error = "Invalid Web model configuration. Check agentkit-models.json.";
  }
  return configured;
}
#endif

agentkit_preview::AddModelProfile AddModelAction(const std::shared_ptr<PreviewService>& service) {
#ifndef __EMSCRIPTEN__
  if (service->model_profiles) return [service](agentkit_preview::ModelProfileInput profile) {
    return SaveModelProfile(service, std::move(profile));
  };
#endif
  return {};
}

agentkit_preview::EditModelProfile EditModelAction(const std::shared_ptr<PreviewService>& service) {
#ifndef __EMSCRIPTEN__
  if (service->model_profiles) return [service](kit::ModelProviderRef ref, std::string endpoint,
      std::optional<std::string> key, agentkit_preview::ModelLimits limits, bool image_input,
      agentkit_preview::ModelStrengths strengths) {
    return UpdateModelProfile(service, std::move(ref), std::move(endpoint), std::move(key), std::move(limits), image_input, strengths);
  };
#endif
  return {};
}

agentkit_preview::RemoveModelProfile RemoveModelAction(const std::shared_ptr<PreviewService>& service) {
#ifndef __EMSCRIPTEN__
  if (service->model_profiles) return [service](kit::ModelProviderRef model) {
    return RemoveModelProfile(service, std::move(model));
  };
#endif
  return {};
}

std::span<const agentkit_preview::ExpertProfile> GanWorkExperts() {
  using namespace agentkit_preview;
  using namespace ::app::strings;
  static const auto profiles = [] {
    const std::vector<kit::ToolId> files{ListWorkspaceFiles, SearchWorkspaceFiles, ReadWorkspaceFiles};
    auto sources = files;
#ifndef __EMSCRIPTEN__
    sources.insert(sources.end(), {WebSearch, WebFetch});
#endif
    return std::array{
        ExpertProfile{{"ganwork.expert.research"}, "Research expert", ui_research_expert,
            "Find relevant source material and report concrete evidence.", sources},
        ExpertProfile{{"ganwork.expert.verification"}, "Verification expert", ui_verification_expert,
            "Independently check behavior, risks and acceptance evidence.", sources},
        ExpertProfile{{"ganwork.expert.code-review"}, "Code review expert", ui_code_review_expert,
            "Inspect implementation, test coverage and likely regressions. Cite the relevant files.", files},
        ExpertProfile{{"ganwork.expert.documentation"}, "Documentation expert", ui_documentation_expert,
            "Check documentation, examples and terminology against the current implementation.", files},
    };
  }();
  return profiles;
}

std::shared_ptr<kit::AgentRuntime> MakeRuntime(TaskScope tasks, std::shared_ptr<kit::SessionStore> store,
                                              std::vector<kit::ModelRegistration> configured,
                                              agentkit_preview::PresentationFiles files,
                                              std::shared_ptr<agentkit_preview::CodeWorkspaces> workspaces,
                                              std::shared_ptr<agentkit_preview::WorktreeForks> worktrees,
                                              std::optional<kit::ModelRegistration> code_model,
                                              std::optional<File> test_runner,
                                              File test_logs, std::shared_ptr<agentkit_preview::RunSettings> settings,
                                              std::shared_ptr<agentkit_preview::LocalFileAccess> local_files,
                                              std::shared_ptr<agentkit_preview::WebSearchConfigHolder> web_search,
                                              std::shared_ptr<agentkit_preview::AttachmentImports> attachments,
                                              std::optional<kit::AgentResult<kit::ModelRegistration>> review_model,
                                              const agentkit_preview::PreviewSettings& preferences,
                                              bool review_user_comparisons, bool can_add_models,
                                              std::weak_ptr<PreviewService> host) {
  const auto designs = files.staging.Parent()->Child("designs");
  const auto reports = files.staging.Parent()->Child("reports");
  const auto office_docs = files.staging.Parent()->Child("office-documents");
  const auto evidence = files.staging.Parent()->Child("workspace-evidence");
  const auto local_pages = evidence.Child("local-pages");
  const auto selectable = [&settings](const kit::ModelRegistration& model) { return !settings->IsRetired(model.ref.id); };
  const bool code_available = std::ranges::any_of(configured, selectable) || code_model.has_value();
  const bool release_available = code_available && test_runner.has_value();
  std::ranges::stable_sort(configured, {}, [](const auto& model) { return model.ref.version; });
  const auto model_for = [&configured, &selectable](const kit::ModelProviderRef& ref) {
    const auto found = std::find_if(configured.rbegin(), configured.rend(), [&](const auto& model) {
      return model.ref.id == ref.id && selectable(model);
    });
    return found == configured.rend() ? configured.end() : std::prev(found.base());
  };
  const auto first = std::ranges::find_if(configured, selectable);
  auto daily = preferences.daily_model ? model_for(*preferences.daily_model) : first;
  if (daily == configured.end()) daily = first;
  const auto general = daily != configured.end() ? daily->ref : agentkit_preview::DemoModel;
  if (preferences.review_model) {
    const auto review = model_for(*preferences.review_model);
    using Registration = kit::AgentResult<kit::ModelRegistration>;
    review_model = review != configured.end() && review->provider->Capabilities().structured_output
        ? Registration::Success(*review)
        : Registration::Failure({.code = kit::ErrorCode::NotFound, .message = "The selected Auto Review model is unavailable"});
  }
  auto runtime_ref = std::make_shared<std::weak_ptr<kit::AgentRuntime>>();
  auto runtime = kit::AgentRuntime::Create({
      .tasks = tasks,
      .principal = [] { return kit::AgentResult<kit::PrincipalId>::Success(preview_user); },
      .access = [workspaces, local_files, review_user_comparisons, host, web_search](kit::PolicyRequest request) -> kit::Async<kit::PolicyDecision> {
        using Result = kit::AgentResult<kit::PolicyDecision>;
        using kit::AccessDecision;
        if (review_user_comparisons && request.capability == kit::Capability::CreateComparison &&
            request.operation != kit::JsonValue{}) {
          co_return kit::AgentResult<kit::PolicyDecision>::Success({kit::AccessDecision::RequireConfirmation, {}});
        }
        const auto permissions = local_files->Current();
        if (request.capability == kit::Capability::ReworkArtifact && request.plan &&
            permissions->mode != agentkit_preview::PermissionMode::FullAccess)
          co_return Result::Success({AccessDecision::RequireConfirmation, {}});
        if (request.capability == kit::Capability::UseRunConfiguration && request.agent && request.agent->id == agentkit_preview::CodeAgent &&
            request.run_configuration && request.run_configuration->model == agentkit_preview::DemoModel)
          co_return Result::Failure({.code = kit::ErrorCode::Unsupported, .message = "Choose a configured model for the code assistant"});
        const auto tool = request.tool ? request.tool->id : kit::ToolId{};
        if (tool == agentkit_preview::WebSearch && (!web_search || !web_search->Available()))
          co_return Result::Success({AccessDecision::Deny, {}});
        if (request.tool && request.actor.principal != preview_user)
          co_return Result::Success({AccessDecision::Deny, "Tool access belongs to another user"});
        if (tool == agentkit_preview::ReadMcpContext) {
          const auto owner = host.lock();
          if (!owner || !owner->mcp || !owner->mcp->HasEnabled()) co_return Result::Success({AccessDecision::Deny, {}});
        }
        const auto workspace = request.workspace ? workspaces->Find(*request.workspace) : std::nullopt;
        const bool workspace_read = agentkit_preview::IsWorkspaceReadTool(tool);
        bool remote = false;
#ifdef _WIN32
        remote = workspace && workspace->ssh.has_value();
        if (request.capability == kit::Capability::DiscoverTool || request.capability == kit::Capability::ExecuteTool) {
          if ((agentkit_preview::IsSshWorkspaceMutation(tool) && !remote) ||
              (remote && ((agentkit_preview::IsWorkspaceTool(tool) && !workspace_read) || agentkit_preview::IsLocalFileTool(tool) ||
                          tool == agentkit_preview::RunPowerShell))) {
            co_return Result::Success({AccessDecision::Deny, "The tool belongs to another workspace environment"});
          }
        }
#endif
        if (tool == agentkit_preview::LookupWorkspaceIndex &&
            (request.capability == kit::Capability::DiscoverTool || request.capability == kit::Capability::ExecuteTool)) {
          if (!workspace || !workspace->NativeFolder() || remote) {
            co_return Result::Success({AccessDecision::Deny, "Workspace index lookup requires a local folder workspace"});
          }
        }
        const bool workspace_available = workspace && (workspace->NativeFolder() || (remote && workspace_read));
        if (agentkit_preview::IsWorkspaceTool(tool) && !workspace_available &&
            (request.capability == kit::Capability::DiscoverTool || request.capability == kit::Capability::ExecuteTool)) {
          co_return kit::AgentResult<kit::PolicyDecision>::Failure({
              .code = kit::ErrorCode::PermissionDenied, .message = "Choose a native workspace for this conversation"});
        }
        if (request.capability != kit::Capability::ExecuteTool || !request.invocation)
          co_return Result::Success({AccessDecision::Allow, {}});
        const auto& call = *request.invocation;
        const auto command_arg = [&]() -> std::string_view {
          const auto* obj = std::get_if<kit::JsonValue::Object>(&call.arguments.value);
          if (!obj) return {};
          const auto it = obj->find("command");
          if (it == obj->end()) return {};
          const auto* text = std::get_if<std::string>(&it->second.value);
          return text ? std::string_view(*text) : std::string_view{};
        };
#ifdef _WIN32
        if (agentkit_preview::IsSshWorkspaceMutation(tool)) {
          const bool safe_ssh = tool == agentkit_preview::RunSshCommand &&
              agentkit_preview::IsSafeAllowlistedCommand(command_arg(), permissions->command_allowlist);
          co_return Result::Success(agentkit_preview::RouteToolReview(request, permissions->mode, !safe_ssh));
        }
#endif
        const bool safe_shell = tool == agentkit_preview::RunPowerShell &&
            agentkit_preview::IsSafeAllowlistedCommand(command_arg(), permissions->command_allowlist);
        const bool needs_approval = agentkit_preview::IsLocalFileTool(tool)
            ? local_files->NeedsApproval(call, *permissions, workspace ? workspace->NativeFolder() : std::nullopt) :
            !safe_shell &&
            tool != agentkit_preview::CollaborationActivity &&
            tool != agentkit_preview::UpdateRunPlan &&
            tool != agentkit_preview::LookupWorkspaceIndex &&
            tool != agentkit_preview::SaveUserMemory &&
            tool != agentkit_preview::DeleteUserMemory &&
            tool != agentkit_preview::PublishReportDocument &&
            tool != agentkit_preview::CreateWordDocument &&
            tool != agentkit_preview::CreateExcelWorkbook &&
            tool != agentkit_preview::GeneratePresentation && tool != agentkit_preview::ReadCodeFiles && !workspace_read &&
            tool != agentkit_preview::ReadDesign && tool != agentkit_preview::PublishDesign &&
            tool != agentkit_preview::ReadReport && tool != agentkit_preview::PrepareReleaseOutline &&
            tool != agentkit_preview::PublishReportChart;
        co_return Result::Success(agentkit_preview::RouteToolReview(request, permissions->mode, needs_approval));
      },
      .tool_reviewer = agentkit_preview::MakeToolReviewer(files.exports, std::move(review_model), runtime_ref),
      .tool_resources = [presentations = agentkit_preview::PresentationResources(files, runtime_ref),
                        code = agentkit_preview::CodeResources(workspaces),
                        local = agentkit_preview::LocalFileResources(workspaces),
#ifdef _WIN32
                        native = agentkit_preview::HostToolResources(workspaces, local_files),
                        ssh = agentkit_preview::SshWorkspaceResources(workspaces),
#endif
                        design = agentkit_preview::DesignChangeResources(runtime_ref),
                        charts = agentkit_preview::ReportChartResources(files.exports)](
                            kit::ToolInvocation invocation) -> kit::Async<std::vector<kit::ResourceAccess>> {
#ifdef _WIN32
        if (agentkit_preview::IsSshWorkspaceMutation(invocation.tool.id)) co_return co_await ssh(std::move(invocation));
        if (agentkit_preview::HostToolLabel(invocation.tool.id)) co_return co_await native(std::move(invocation));
#endif
        if (agentkit_preview::IsLocalFileTool(invocation.tool.id)) co_return co_await local(std::move(invocation));
        if (agentkit_preview::HasDesignTargets(invocation.prepared_targets))
          co_return co_await design(std::move(invocation));
        if (invocation.reverts || (invocation.candidate_artifact && agentkit_preview::HasCodeTargets(invocation.prepared_targets)) ||
            agentkit_preview::IsWorkspaceTool(invocation.tool.id)) {
          co_return co_await code(std::move(invocation));
        }
        if (invocation.tool.id == agentkit_preview::ExportReportChart) co_return co_await charts(std::move(invocation));
        co_return co_await presentations(std::move(invocation));
      },
      .max_parallel_tools_per_turn = 3,
      .workspace = [worktrees](kit::WorkspaceRequest request) { return worktrees->AllocateAsync(std::move(request)); },
      .project = [workspaces](kit::ProjectId project) -> kit::Async<kit::ProjectBinding> {
        using Result = kit::AgentResult<kit::ProjectBinding>;
        auto members = workspaces->ProjectForks(project);
        if (project == ProjectFor({})) co_return Result::Success({project, std::move(members)});
        if (project.value.starts_with(workspace_project)) {
          kit::WorkspaceId workspace{project.value.substr(workspace_project.size())};
          if (workspaces->Find(workspace)) {
            members.push_back(std::move(workspace));
            co_return Result::Success({project, std::move(members)});
          }
        }
        co_return Result::Failure({.code = kit::ErrorCode::NotFound, .message = "Project directory is unavailable"});
      },
      .verify = [runtime_ref, workspaces, files](kit::VerificationRequest request) -> kit::Async<kit::VerificationResult> {
        const kit::GoalDefinition definition{.completion_conditions = request.conditions};
        if (std::holds_alternative<kit::GoalRef>(request.subject) && !agentkit_preview::IsWorkspaceRelease(definition))
          co_return co_await agentkit_preview::VerifyCodeGoal(runtime_ref->lock(), *workspaces, std::move(request));
        co_return co_await agentkit_preview::VerifyWorkspaceRelease(runtime_ref->lock(), workspaces, files, std::move(request));
      },
      .artifact_store = agentkit_preview::WithOfficeDocumentArtifacts(
          agentkit_preview::WithReportDocumentArtifacts(
              agentkit_preview::WithLocalPages(agentkit_preview::WithAttachmentImports(agentkit_preview::WithWorkspaceEvidence(
                  agentkit_preview::WithDesignArtifacts(agentkit_preview::PresentationArtifactStore(files), designs), evidence),
                  std::move(attachments)), local_pages), reports), office_docs),
      .changes = agentkit_preview::WithDesignChanges(
          agentkit_preview::WithCodeChanges(agentkit_preview::PresentationChanges(files, runtime_ref), evidence, workspaces, runtime_ref),
          designs, runtime_ref),
      .store = std::move(store)});
  if (!runtime.Succeeded()) throw std::runtime_error(runtime.Error().message);
  auto registered = std::move(runtime).Value();
  *runtime_ref = registered;
  using agentkit_preview::DemoModel;
  const auto code = code_model ? std::optional{code_model->ref}
      : first == configured.end() ? std::nullopt : std::optional{general == DemoModel ? first->ref : general};
  const auto selected = general.id;
  const auto instructions = [&preferences](std::string base) {
    return agentkit_preview::WithReplyPreferences(std::move(base), preferences);
  };
  kit::ModelRegistration demo{DemoModel, {"preview", "local", "script", {}}, std::make_shared<PreviewModel>()};
  settings->AddModel(demo, "Local demo model");
  Require(registered->RegisterModel(std::move(demo)));
  for (auto& model : configured) {
    settings->AddModel(model);
    Require(registered->RegisterModel(std::move(model)));
  }
  settings->SetDefaults(general, code);
  const auto service = host.lock();
  if (service && service->imported_skills)
    Require(registered->RegisterSkillSource(agentkit_preview::ImportedSkills, service->imported_skills));
  const auto catalogs = service && service->mcp ? service->mcp->Register(registered, preferences.mcp_servers)
                                               : std::vector<kit::ToolCatalogId>{};
  const bool workspace_tests = test_runner.has_value() && (code || can_add_models);
  Require(agentkit_preview::RegisterCollaborationActivity(*registered));
  Require(agentkit_preview::RegisterRunPlan(*registered));
  Require(agentkit_preview::RegisterProjectInstructions(*registered, workspaces));
  const auto memory_store = service && service->memories ? service->memories
      : std::make_shared<agentkit_preview::UserMemoryStore>(files.staging.Parent()->Child("memories.json"));
  const auto ws_index = service && service->workspace_index ? service->workspace_index
      : std::make_shared<agentkit_preview::WorkspaceIndexCache>();
  Require(agentkit_preview::RegisterUserMemory(registered, memory_store));
#ifndef __EMSCRIPTEN__
  Require(agentkit_preview::RegisterWorkspaceIndex(registered, workspaces, ws_index));
#endif
  Require(registered->RegisterContentComponent({kit::WebSourcesContent, kit::WebSourcesContentSchema()}));
  const auto register_workspace_agent = [&](kit::AgentRegistration agent) {
    auto tools = agentkit_preview::WorkspaceModelTools(workspace_tests);
    agent.definition.tools.insert(agent.definition.tools.end(), tools.begin(), tools.end());
    agent.definition.tools.push_back(agentkit_preview::UpdateRunPlan);
    agent.definition.content_types.push_back(agentkit_preview::RunPlanContent);
    agent.definition.content_types.push_back(kit::WebSourcesContent);
    agent.definition.context.insert(agent.definition.context.begin(), agentkit_preview::UserMemoryContext);
#ifndef __EMSCRIPTEN__
    agent.definition.context.insert(agent.definition.context.begin(), agentkit_preview::WorkspaceIndexContext);
#endif
    agent.definition.context.insert(agent.definition.context.begin(), agentkit_preview::ProjectInstructionsContext);
    agent.definition.instructions += "\nWhen working in a project, inspect newly identified target directories before editing "
        "or running their tests. Follow the project instructions supplied for the files in scope.";
    if (service && service->imported_skills) agent.definition.skill_sources.push_back(agentkit_preview::ImportedSkills);
    agent.definition.tool_catalogs = catalogs;
    Require(registered->RegisterAgent(agentkit_preview::WithConversationCollaboration(registered, std::move(agent), [host] {
      const auto service = host.lock();
      return service ? service->navigation.Get() : agentkit_preview::NavigationPreferences{};
    }, workspaces, settings, workspace_tests)));
  };
  using SpecialistWorkflow = std::function<kit::Async<kit::RunCompletion>(
      kit::RunContext, kit::RunInput, std::optional<kit::RunCheckpoint>)>;
  const auto register_specialist = [&](kit::AgentDefinition definition, std::string deliverable, SpecialistWorkflow workflow) {
    auto start = [agent = definition.ref.id, deliverable = std::move(deliverable), workflow = std::move(workflow),
                  runtime_ref, settings, workspace_tests](
                     kit::RunContext run, kit::RunInput input,
                     std::optional<kit::RunCheckpoint> checkpoint) -> kit::Async<kit::RunCompletion> {
      using Result = kit::AgentResult<kit::RunCompletion>;
      if (checkpoint && checkpoint->stage == agentkit_preview::WorkspaceAnswerStage &&
          (checkpoint->schema_version == 1 || checkpoint->schema_version == 2))
        co_return co_await agentkit_preview::AnswerWithWorkspaceTools(run, checkpoint->state == kit::JsonValue{true}, true,
            {}, checkpoint->schema_version == 2);
      const bool user_request = input.trigger == kit::RunTrigger::UserInput || input.trigger == kit::RunTrigger::Retry ||
          input.trigger == kit::RunTrigger::Regenerate;
      if (!checkpoint && user_request && !input.artifact_action) {
        auto allowed = co_await agentkit_preview::AllowsWorkspaceTools(run, agent, *runtime_ref, *settings);
        if (!allowed.Succeeded()) co_return Result::Failure(allowed.Error());
        if (allowed.Value()) {
          auto route = co_await run.CompleteAsync({
              .instruction = "Classify the user's current request. Use the specialist workflow to " + deliverable +
                  " when explicitly requested. Use answer for questions, inspecting or editing the current project, "
                  "and other tasks. Return only the route.",
              .output_schema = kit::JsonSchema{agentkit_preview::DecodeJson(nlohmann::json{
                  {"type", "object"}, {"required", {"route"}}, {"additionalProperties", false},
                  {"properties", {{"route", {{"type", "string"}, {"enum", {"specialist", "answer"}}}}}}})}});
          if (!route.Succeeded()) co_return Result::Failure(route.Error());
          if (agentkit_preview::EncodeJson(*route->structured).at("route") == "answer")
            co_return co_await agentkit_preview::AnswerWithWorkspaceTools(run, workspace_tests, false);
        }
      }
      co_return co_await workflow(std::move(run), std::move(input), std::move(checkpoint));
    };
    register_workspace_agent({.definition = std::move(definition),
        .run = [start](kit::RunContext run, kit::RunInput input) {
          return start(std::move(run), std::move(input), {});
        },
        .restore = [start](kit::RunContext run, kit::RunInput input, kit::RunResume resume) {
          return start(std::move(run), std::move(input), std::move(resume.checkpoint));
        }});
  };
  Require(registered->RegisterAgent({.definition = {
      .ref = {selection_agent, 1}, .display_name = "Side chat",
      .instructions = instructions(std::string(selection_instructions)), .model = selected, .requires_model = {.text_stream = true},
      .budget = {.tokens = 6000, .model_turns = 2, .context_bytes = 128 << 10, .deadline = std::chrono::seconds(90)}}}));
  Require(agentkit_preview::RegisterCodeTools(registered, evidence, workspaces));
#ifndef __EMSCRIPTEN__
  if (service && service->mcp) Require(service->mcp->RegisterContextTool(*registered));
#endif
#ifdef _WIN32
  Require(agentkit_preview::RegisterHostTools(registered, local_files, web_search));
  Require(agentkit_preview::RegisterSshWorkspaceTools(*registered, workspaces, evidence, local_files));
#elif !defined(__EMSCRIPTEN__)
  Require(agentkit_preview::RegisterWebTools(registered, local_files, web_search));
#endif
#ifndef __EMSCRIPTEN__
  Require(agentkit_preview::RegisterLocalFileTools(registered, std::move(local_files), local_pages));
#endif
  if (code || can_add_models) {
    auto code_provider = code ? code->id : selected;
    if (code_model) {
      settings->AddModel(*code_model);
      Require(registered->RegisterModel(std::move(*code_model)));
    }
    std::vector<kit::ToolId> tools{agentkit_preview::ReadCodeFiles, agentkit_preview::ApplyCodePatch,
        agentkit_preview::SaveUserMemory, agentkit_preview::DeleteUserMemory};
    std::vector<kit::AgentId> targets;
    if (test_runner) {
      Require(agentkit_preview::RegisterCodeTests(registered, *test_runner, std::move(test_logs), evidence));
      tools.push_back(agentkit_preview::RunCodeTests);
      targets.push_back(agentkit_preview::VerificationAgent);
      Require(registered->RegisterAgent({
          .definition = {.ref = {agentkit_preview::VerificationAgent, 1}, .display_name = "Verification assistant",
              .model = selected, .tools = {agentkit_preview::RunCodeTests},
              .capabilities = {kit::Capability::ReadGoal, kit::Capability::Reply}},
          .run = [](kit::RunContext run, kit::RunInput input) {
            return agentkit_preview::RunVerification(std::move(run), std::move(input), {});
          },
          .restore = [](kit::RunContext run, kit::RunInput input, kit::RunResume resume) {
            return agentkit_preview::RunVerification(std::move(run), std::move(input), std::move(resume.checkpoint));
          }}));
    }
    const bool tests_configured = test_runner.has_value();
    register_workspace_agent({
        .definition = {.ref = {agentkit_preview::CodeAgent, 1}, .display_name = "Code assistant",
            .instructions = instructions("Use the linked project directory when specified. Respect the approvals for local paths."),
            .model = std::move(code_provider), .tools = std::move(tools), .context = {agentkit_preview::CodeEditorContext},
            .collaboration_targets = std::move(targets),
            .capabilities = {kit::Capability::ReadGoal, kit::Capability::CompleteGoal, kit::Capability::ReadProject, kit::Capability::ManageTask,
                kit::Capability::DiscoverSession, kit::Capability::ReadSession, kit::Capability::CreateSession,
                kit::Capability::SendMessage, kit::Capability::Reply, kit::Capability::WaitForResult},
            .requires_model = {.text_stream = true, .structured_output = true}},
        .run = [tests_configured, runtime_ref, workspaces, settings](kit::RunContext run, kit::RunInput input) {
          return agentkit_preview::RunCode(std::move(run), std::move(input), {}, tests_configured, *runtime_ref, workspaces, settings);
        },
        .restore = [tests_configured, runtime_ref, workspaces, settings](kit::RunContext run, kit::RunInput input, kit::RunResume resume) {
          return agentkit_preview::RunCode(std::move(run), std::move(input), std::move(resume.checkpoint),
              tests_configured, *runtime_ref, workspaces, settings);
        }});
  }
  Require(registered->RegisterTool({
      .id = agentkit_preview::ConfirmPreview, .version = 1, .description = "Confirm a preview action",
      .input_schema = {kit::JsonValue{kit::JsonValue::Object{}}},
      .effect = kit::ToolEffect::Read,
      .prepare = [](kit::ToolPrepareContext, kit::ToolRequest) -> kit::Async<kit::PreparedChange> {
        co_return kit::AgentResult<kit::PreparedChange>::Success({
            .preview = {.title = "Confirm preview action", .summary = "Return a confirmation to this conversation."},
            .undo_support = kit::UndoSupport::None});
      },
      .execute = [](kit::ToolContext, kit::PreparedToolCall) -> kit::Async<kit::ToolExecutionResult> {
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success(
            {.outcome = kit::ToolOutcome::Succeeded, .model_value = kit::JsonValue{true}});
      }}));
  Require(agentkit_preview::RegisterGeneralTools(registered));
  Require(agentkit_preview::RegisterReportChart(registered, files.exports));
  Require(agentkit_preview::RegisterReportDocumentTools(registered, reports));
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
  Require(agentkit_preview::RegisterOfficeDocumentTools(registered, office_docs));
#endif
  Require(registered->RegisterSkillSource(agentkit_preview::PreviewSkills, agentkit_preview::MakePreviewSkills()));
  std::vector<kit::ContentTypeRef> presentation_content;
#ifdef __EMSCRIPTEN__
  Require(agentkit_preview::RegisterBrowserPresentationExport(registered));
  presentation_content.push_back(agentkit_preview::BrowserPresentationExport);
#endif
  auto general_content = presentation_content;
  general_content.push_back(agentkit_preview::ReportChart);
  const auto export_directory = files.exports.Path();
  std::vector<kit::AgentId> general_targets{agentkit_preview::DesignAgent, agentkit_preview::PptAgent};
  if (release_available) general_targets.push_back(agentkit_preview::CodeAgent);
  const auto experts = GanWorkExperts();
  std::vector<kit::AgentId> delegates;
  for (const auto& expert : experts) {
    const auto model = settings->SelectDelegateModel(general, false, {.tool_calls = !expert.tools.empty()}).value_or(DemoModel);
    std::vector<kit::ContentTypeRef> expert_content;
    if (std::ranges::find(expert.tools, agentkit_preview::WebSearch) != expert.tools.end()) {
      expert_content.push_back(kit::WebSourcesContent);
    }
    Require(registered->RegisterAgent({.definition = {.ref = {expert.id, 1}, .display_name = std::string(expert.name),
        .instructions = std::string(expert.instructions) + " Work on the assigned question only. Use available read tools to verify facts, "
            "and name the files or URLs you checked. State what you could not verify. Return a concise conclusion to the parent.",
        .model = model.id, .tools = expert.tools, .content_types = std::move(expert_content),
        .requires_model = {.text_stream = true},
        .budget = {.model_turns = 6, .tool_calls = 6}}}));
    delegates.push_back(expert.id);
  }
  register_workspace_agent({
      .definition = {.ref = {agentkit_preview::GeneralAgent, 1}, .display_name = "General assistant",
          .instructions = instructions({}), .model = selected,
          .tools = {agentkit_preview::ConfirmPreview, agentkit_preview::ReadReport, agentkit_preview::PrepareReleaseOutline,
              agentkit_preview::PublishReportChart, agentkit_preview::ExportReportChart, agentkit_preview::GeneratePresentation,
              agentkit_preview::ExportPresentation, agentkit_preview::SaveUserMemory, agentkit_preview::DeleteUserMemory},
          .skill_sources = {agentkit_preview::PreviewSkills},
          .content_types = std::move(general_content),
          .delegates = std::move(delegates),
          .collaboration_targets = std::move(general_targets),
          .capabilities = {kit::Capability::ReadGoal, kit::Capability::ManageGoal, kit::Capability::CompleteGoal,
              kit::Capability::ReadProject, kit::Capability::ReadArtifact, kit::Capability::ManageTask,
              kit::Capability::DiscoverSession, kit::Capability::ReadSession,
              kit::Capability::CreateSession, kit::Capability::SendMessage, kit::Capability::WaitForResult, kit::Capability::DelegateRun},
          .requires_model = {.text_stream = true, .structured_output = true}},
      .run = [release_available, export_directory, workspaces, settings, workspace_tests, runtime_ref, experts](
                 kit::RunContext run, kit::RunInput input) {
        return agentkit_preview::RunGeneral(std::move(run), std::move(input), {}, release_available, export_directory,
            workspaces, settings, workspace_tests, *runtime_ref, experts);
      },
      .restore = [release_available, export_directory, workspaces, settings, workspace_tests, runtime_ref, experts](
                     kit::RunContext run, kit::RunInput input, kit::RunResume resume) {
        return agentkit_preview::RunGeneral(
            std::move(run), std::move(input), std::move(resume.checkpoint), release_available, export_directory,
            workspaces, settings, workspace_tests, *runtime_ref, experts);
      }});
  Require(agentkit_preview::RegisterDesignTools(registered, designs));
  register_specialist(
      {.ref = {agentkit_preview::DesignAgent, 1}, .display_name = "Design assistant",
          .instructions = instructions("Design interactive interface prototypes using the supplied A2UI component vocabulary."),
          .model = selected, .tools = {agentkit_preview::ReadDesign, agentkit_preview::PublishDesign},
          .capabilities = {kit::Capability::ReadGoal, kit::Capability::ReadProject, kit::Capability::ManageTask, kit::Capability::Reply},
          .requires_model = {.text_stream = true, .structured_output = true}},
      "create or revise an interface prototype", agentkit_preview::RunDesign);
  const auto image_available = [host] {
    const auto service = host.lock();
    if (!service) return false;
    const auto model = service->run_settings->CurrentModel(service->settings->image_generation_model);
    return model && service->model_revisions.contains(*model);
  };
  Require(agentkit_preview::RegisterPresentationTools(registered, files,
      [host]() -> kit::Async<agentkit_preview::PresentationImageModel> {
    using Result = kit::AgentResult<agentkit_preview::PresentationImageModel>;
    const auto service = host.lock();
    if (!service) co_return Result::Failure({.code = kit::ErrorCode::RuntimeClosed, .message = "GanWork has closed"});
    const auto missing = [] {
      return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Select an available image generation model in Settings"});
    };
    const auto configured = service->run_settings->CurrentModel(service->settings->image_generation_model);
    const auto saved = configured ? service->model_revisions.find(*configured) : service->model_revisions.end();
    if (saved == service->model_revisions.end()) co_return missing();
    agentkit_preview::ModelProfileInput profile;
    if (const auto* file = std::get_if<File>(&saved->second)) {
      auto raw = co_await file->ReadStringAsync();
      if (!raw.Succeeded()) co_return missing();
      try { profile = ReadModelProfile(nlohmann::json::parse(raw.Value())); }
      catch (const std::exception&) { co_return missing(); }
    } else {
      profile = std::get<agentkit_preview::ModelProfileInput>(saved->second);
    }
    const auto environment = ModelKeyEnvironment(profile.api_key);
    auto key = environment.empty() ? std::move(profile.api_key) : Environment(environment.c_str());
    if (!environment.empty() && key.empty()) co_return missing();
    co_return Result::Success({std::move(profile.base_url), std::move(key), std::move(profile.model)});
  }));
  register_specialist(
      {.ref = {agentkit_preview::PptAgent, 1}, .display_name = "PPT assistant",
          .instructions = instructions("Prepare slide outlines based on the user's brief. Treat reference notes as source material."),
          .model = std::move(selected), .tools = {agentkit_preview::GeneratePresentation, agentkit_preview::ExportPresentation},
          .content_types = std::move(presentation_content),
          .capabilities = {kit::Capability::ReadGoal, kit::Capability::ReadProject, kit::Capability::ReadContext,
              kit::Capability::ReadArtifact, kit::Capability::ManageTask, kit::Capability::Reply},
          .requires_model = {.text_stream = true, .structured_output = true}},
      "create a slide presentation", [export_directory, image_available](kit::RunContext context, kit::RunInput input,
                                                          std::optional<kit::RunCheckpoint> checkpoint) {
        return agentkit_preview::RunPresentation(
            std::move(context), std::move(input), std::move(checkpoint), export_directory, {}, image_available());
      });
  return registered;
}

using PreviewStoreAdapter = std::function<std::shared_ptr<kit::SessionStore>(std::shared_ptr<kit::SessionStore>)>;

File DefaultGanWorkDatabase() {
  const auto data = UseApplication().Directories().data_directory;
  const auto database = data.Child("agentkit-preview").Child("sessions.sqlite3");
#ifdef _WIN32
  if (!database.Exists()) {
    const auto app = data.Parent();
    const auto local = app ? app->Parent() : std::nullopt;
    if (local) {
      auto previous = local->Child("example_agent_kit").Child(data.Name()).Child("agentkit-preview").Child("sessions.sqlite3");
      if (previous.Exists()) return previous;
    }
  }
#endif
  return database;
}

std::optional<View> PreviewComposerAddAction(const std::shared_ptr<PreviewService>& service, const kit::AgentId& agent,
    State<kit::UserRunOptions> next, State<kit::AgentChatDraftSources> sources, kit::ModelCapabilities capabilities,
    std::function<void()> changed = {}, std::vector<MenuEntry> actions = {});
std::optional<kit::AgentChatAttachmentImport> PreviewComposerAttachmentImport(
    const std::shared_ptr<PreviewService>& service, const kit::AgentId& agent,
    State<kit::UserRunOptions> next, State<kit::AgentChatDraftSources> sources, kit::ModelCapabilities capabilities,
    std::function<void()> changed, std::string mixed_error);

std::shared_ptr<PreviewService> InstallPreview(ApplicationContext& context, std::optional<File> database, bool read_model_configuration,
                    std::optional<File> startup_workspace = {}, std::optional<kit::ModelRegistration> code_model = {},
                    std::optional<File> test_runner = {}, PreviewStoreAdapter adapt_store = {},
                    std::vector<kit::ModelRegistration> additional_models = {},
                    bool review_user_comparisons = false) {
  auto service = std::make_shared<PreviewService>();
  service->run_settings = std::make_shared<agentkit_preview::RunSettings>();
  auto selection = std::make_shared<agentkit_preview::PreviewSideChats>(agentkit_preview::PreviewSideChats{nullptr, selection_agent});
  context.Provide(service);
  context.Provide(std::make_shared<kit::AgentChatModelAvatar>(kit::AgentChatModelAvatar{
      [settings = service->run_settings](const kit::ModelProviderRef& model, Color foreground) {
        return settings->ModelAvatar(model, foreground);
      }}));
  context.Provide(std::make_shared<State<agentkit_preview::PreviewSettings>>(service->settings));
  context.Provide(selection);
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
  office::Install(context);
#elif defined(AGENTKIT_PREVIEW_HAS_MEDIA)
  media::Install(context);
#endif
  const auto tasks = UseApplicationTaskScope();
  context.OnActivation([service, tasks](ApplicationActivation activation) {
    const auto* opened = std::get_if<FileActivation>(&activation);
    if (!opened) return;
    for (const auto& candidate : opened->files) {
      if (!agentkit_preview::IsGanWorkConfigFileName(candidate.Name())) continue;
      tasks.Launch([service, file = candidate]() -> Task<void> {
        auto raw = co_await file.ReadStringAsync();
        if (!raw.Succeeded()) {
          service->activation_error = raw.Error().message;
          co_return;
        }
        auto parsed = agentkit_preview::ParseSettingsBundle(raw.Value());
        if (!parsed.Succeeded()) {
          service->activation_error = parsed.Error().message;
          co_return;
        }
        service->activation_error = "";
        service->pending_settings_import = std::make_shared<PendingSettingsImport>(
            PendingSettingsImport{file.Name(), std::move(parsed).Value()});
      });
      return;
    }
  });
  auto file = database ? *database : DefaultGanWorkDatabase();
  context.Provide(agentkit_preview::MakeReplyActions(tasks, file.Parent()->Child("reply-votes.json")));
  service->temp_dir = database && file.Parent()
      ? *file.Parent()
      : UseApplication().Directories().temporary_directory;
  service->local_files = std::make_shared<agentkit_preview::LocalFileAccess>(*service->temp_dir);
  std::optional<File> temporary;
#ifdef __EMSCRIPTEN__
  temporary = UseApplication().Directories().temporary_directory;
#endif
  tasks.Launch([service, selection, tasks, file, temporary = std::move(temporary),
                read_model_configuration, startup_workspace, code_model, test_runner,
                additional_models = std::move(additional_models),
                adapt_store = std::move(adapt_store), review_user_comparisons]() mutable -> Task<void> {
    try {
      auto store = co_await agentkit_preview::OpenPreviewStoresAsync(file);
      if (!store.Succeeded()) {
        service->startup = PreviewService::Started::Failure(store.Error());
      } else {
        service->preferences = std::move(store->preferences);
        service->navigation_store = std::move(store->navigation);
        auto navigation = co_await service->navigation_store->LoadAsync(preview_user);
        if (navigation.Succeeded()) service->navigation = std::move(navigation).Value();
        else {
          service->reload_navigation = true;
          service->navigation_failure = NavigationFailure{true, navigation.Error()};
        }
        auto saved_preferences = co_await service->preferences->LoadAsync(preview_user);
        if (saved_preferences.Succeeded()) {
          for (const auto& [id, options] : saved_preferences.Value())
            service->composers.try_emplace(id).first->second.next = options;
        } else {
          service->preference_load_error = "Could not read saved conversation settings";
        }
        const auto data = file.Parent().value();
        auto models = std::move(additional_models);
        std::optional<kit::AgentResult<kit::ModelRegistration>> reviewer;
#ifndef __EMSCRIPTEN__
        service->settings_file = data.Child("settings.json");
        service->imported_skills = std::make_shared<agentkit_preview::ImportedSkillSource>(data.Child("skills.json"));
        service->mcp = std::make_shared<agentkit_preview::McpConnections>(data.Child("mcp-catalogs"));
        auto skills_restored = co_await service->imported_skills->Restore();
        if (!skills_restored.Succeeded()) service->model_configuration_error = skills_restored.Error().message;
        const auto default_mode = service->navigation->auto_review_new_conversations ?
            agentkit_preview::PermissionMode::AutoReview : agentkit_preview::PermissionMode::Ask;
        auto preferences = co_await agentkit_preview::ReadPreviewSettings(*service->settings_file, default_mode);
        if (preferences.Succeeded()) {
          service->settings = preferences.Value();
          service->local_files->Apply(preferences->file_access);
          service->applied_settings = std::move(preferences).Value();
        } else {
          service->model_configuration_error = preferences.Error().message;
        }
#endif
        if (read_model_configuration) {
#ifdef __EMSCRIPTEN__
          auto configured = ConfiguredBrowserModels();
          models = std::move(configured.models);
          reviewer = std::move(configured.reviewer);
          service->model_configuration_error = std::move(configured.error);
#else
          models = ConfiguredModels();
          auto profiles = data.Child("models");
          co_await LoadModelProfiles(service, profiles, models);
          auto applied = service->settings.Get();
          agentkit_preview::ClearRetiredModelRoles(applied, *service->run_settings);
          service->settings = applied;
          service->applied_settings = std::move(applied);
          service->model_profiles = std::move(profiles);
          reviewer = ConfiguredReviewModel();
          auto executable = Environment("HUXERUI_AGENTKIT_CTEST");
          if (!executable.empty()) {
            if (!std::filesystem::u8path(executable).is_absolute()) throw std::invalid_argument("Use an absolute CTest path");
            test_runner = File(executable);
          }
#ifdef _WIN32
          if (!test_runner) {
            const auto path = Environment("PATH");
            for (const auto entry : path | std::views::split(';')) {
              const auto directory = std::filesystem::u8path(entry.begin(), entry.end());
              if (!directory.is_absolute()) continue;
              const auto candidate = directory / "ctest.exe";
              std::error_code error;
              if (std::filesystem::is_regular_file(candidate, error)) {
                test_runner = File(candidate.u8string());
                break;
              }
            }
          }
#endif
#endif
        }
        service->workspace_evidence = data.Child("workspace-evidence");
        agentkit_preview::PresentationFiles files{data.Child("presentations"), data.Child("exports"), temporary};
#ifdef __EMSCRIPTEN__
        service->exports = files.exports;
#endif
        if (!co_await files.exports.CreateDirectoriesAsync()) {
          throw std::runtime_error("Could not open the presentation export directory");
        }
#ifdef __EMSCRIPTEN__
        service->workspaces = std::make_shared<agentkit_preview::CodeWorkspaces>(data.Child("workspaces"), file);
#else
        service->workspaces = std::make_shared<agentkit_preview::CodeWorkspaces>(data.Child("workspaces"));
#endif
        Require(co_await service->workspaces->LoadAsync());
        service->worktrees = std::make_shared<agentkit_preview::WorktreeForks>(data.Child("worktree-plans"), service->workspaces);
        Require(co_await service->worktrees->LoadAsync());
        if (startup_workspace) {
          auto added = co_await service->workspaces->AddAsync(*startup_workspace, {});
          if (!added.Succeeded()) throw std::runtime_error(added.Error().message);
          service->startup_workspace = std::move(added).Value();
        }
        service->code_available = code_model.has_value() || std::ranges::any_of(models, [service](const auto& model) {
          return !service->run_settings->IsRetired(model.ref.id);
        });
        auto persisted = std::move(store->sessions);
        if (adapt_store) persisted = adapt_store(std::move(persisted));
        service->attachments = std::make_shared<agentkit_preview::AttachmentImports>(data.Child("attachments"));
        service->memories = std::make_shared<agentkit_preview::UserMemoryStore>(data.Child("memories.json"));
        static_cast<void>(co_await service->memories->LoadAsync());
        service->workspace_index = std::make_shared<agentkit_preview::WorkspaceIndexCache>();
        service->web_search = std::make_shared<agentkit_preview::WebSearchConfigHolder>(
            service->applied_settings.Get().web_search,
            Environment("GANWORK_WEB_SEARCH_ENDPOINT"),
            Environment("GANWORK_WEB_SEARCH_API_KEY"));
        service->runtime = MakeRuntime(tasks, std::move(persisted), std::move(models), std::move(files),
                                      service->workspaces, service->worktrees, std::move(code_model),
                                      std::move(test_runner), data.Child("test-logs"), service->run_settings, service->local_files,
                                      service->web_search, service->attachments, std::move(reviewer),
                                      service->applied_settings.Get(), review_user_comparisons,
                                      service->model_profiles.has_value(), service);
        selection->runtime = service->runtime;
        selection->composer_controls = [owner = std::weak_ptr{service}, settings = service->run_settings](
            State<kit::UserRunOptions> next, State<kit::AgentChatDraftSources> sources) -> kit::AgentChatRunControls {
          return {next, [owner, next, sources](const kit::SessionSummary&, std::optional<kit::RunStartBinding> current) -> View {
            const auto host = owner.lock();
            if (!host) return Spacer();
            auto caps = host->run_settings->Capabilities(next->model, selection_agent);
            if (current) {
              const auto running = host->run_settings->Capabilities(current->model, selection_agent);
              caps.image_input |= running.image_input;
              caps.file_input |= running.file_input;
            }
            auto additions = PreviewComposerAddAction(host, selection_agent, next, sources, caps);
            return agentkit_preview::RunSettingsControls(host->run_settings, next, selection_agent,
                {}, std::move(additions), AddModelAction(host));
          }, [settings](const kit::RunStartBinding& binding) {
            return UseService<Resources>()->GetString(settings->ModelLabel(binding.model));
          }};
        };
        selection->attachment_import = [owner = std::weak_ptr{service}](
            State<kit::UserRunOptions> next, State<kit::AgentChatDraftSources> sources)
            -> std::optional<kit::AgentChatAttachmentImport> {
          const auto host = owner.lock();
          if (!host) return {};
          const auto caps = host->run_settings->Capabilities(next->model, selection_agent);
          const auto resources = UseService<Resources>();
          return PreviewComposerAttachmentImport(host, selection_agent, next, sources, caps, {},
              resources ? resources->GetString(::app::strings::ui_attachment_model_required) : std::string{});
        };
        if (service->mcp) co_await service->mcp->Start();
        auto started = co_await service->runtime->StartAsync();
        service->startup = started.Succeeded() ? PreviewService::Started::Success(service->runtime)
                                               : PreviewService::Started::Failure(started.Error());
      }
    } catch (const std::exception& error) {
      service->startup = PreviewService::Started::Failure(
          {.code = kit::ErrorCode::PersistenceFailure, .message = error.what()});
    }
    for (const auto& listener : std::exchange(service->listeners, {})) listener.Complete(*service->startup);
  });
  return service;
}

struct Selection {
  kit::SessionId id;
  std::shared_ptr<kit::Conversation> conversation;
  std::optional<kit::AgentChatReviewRequest> review;
  std::optional<kit::AgentChatInteractionRequest> interaction;
  bool operator==(const Selection&) const = default;
};

const std::array draft_assistants{
    agentkit_preview::GeneralAgent, agentkit_preview::PptAgent, agentkit_preview::CodeAgent, agentkit_preview::DesignAgent};

struct NewConversationDraft {
  const std::string view_key = "new-draft/" + kit::NewCommandId().value;
  State<TextEditingValue> text{TextEditingValue::FromText({})};
  State<std::optional<kit::AgentId>> assistant{std::optional<kit::AgentId>{}};
  State<std::optional<std::string>> group{std::optional<std::string>{}};
  State<kit::UserRunOptions> start{kit::UserRunOptions{}};
  State<std::vector<kit::SkillRef>> skills{std::vector<kit::SkillRef>{}};
  State<std::optional<agentkit_preview::ImportedPresentationReport>> report{
      std::optional<agentkit_preview::ImportedPresentationReport>{}};
  State<kit::AgentChatDraftSources> sources{kit::AgentChatDraftSources{}};
  State<bool> creating{false};
  State<std::string> error{std::string{}};
};

struct ComparisonNavigation {
  Selection origin;
  std::optional<kit::ForkReviewId> review;
  std::optional<kit::SessionId> branch;
  bool showing = false;
  bool operator==(const ComparisonNavigation&) const = default;
};

kit::Async<kit::HistoryBoundary> ForkBoundary(std::shared_ptr<kit::AgentRuntime> runtime, kit::SessionId session) {
  using Result = kit::AgentResult<kit::HistoryBoundary>;
  auto opened = co_await runtime->Sessions().OpenAsync(session);
  if (!opened.Succeeded()) co_return Result::Failure(opened.Error());
  auto view = opened.Value()->Snapshot();
  if (view) {
    auto anchor = std::ranges::find_if(view->messages.rbegin(), view->messages.rend(),
        [](const kit::Message& message) { return message.state == kit::MessageState::Complete; });
    if (anchor != view->messages.rend()) co_return Result::Success({session, anchor->ref.message, anchor->sequence});
  }
  co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "No committed messages are available to copy"});
}

kit::Async<kit::SessionId> CompleteWorktree(std::shared_ptr<PreviewService> service, agentkit_preview::WorktreePreview prepared) {
  using Result = kit::AgentResult<kit::SessionId>;
  const auto confirm = [&](kit::SessionId session) -> kit::Async<kit::SessionId> {
    auto finished = co_await service->worktrees->ConfirmAsync(prepared.plan, prepared.command, session);
    if (!finished.Succeeded()) co_return Result::Failure(finished.Error());
    co_return Result::Success(std::move(session));
  };
  auto commands = service->runtime->Commands();
  auto status = co_await commands.ReadAsync(prepared.command);
  if (status.Succeeded()) {
    if (status->state == kit::CommandState::Applied && status->result) {
      if (const auto* found = std::get_if<kit::SessionCreated>(&*status->result))
        co_return co_await confirm(found->session);
    }
    if (status->state == kit::CommandState::Withdrawn) {
      co_return Result::Failure({
          .code = kit::ErrorCode::AlreadyClosed, .message = "The copy was abandoned. Use cleanup to finish"});
    }
    co_return Result::Failure(status->failure.value_or(kit::AgentError{
        .code = kit::ErrorCode::Busy, .message = "The copy is awaiting a decision in the source conversation"}));
  }
  if (status.Error().code != kit::ErrorCode::NotFound) co_return Result::Failure(status.Error());
  auto receipt = co_await service->runtime->Sessions().ForkAsync(prepared.command, prepared.request);
  if (!receipt.Succeeded()) {
    if (receipt.Error().code != kit::ErrorCode::CommitUncertain) co_return Result::Failure(receipt.Error());
    auto reconciled = co_await commands.ReadAsync(prepared.command);
    if (reconciled.Succeeded() && reconciled->state == kit::CommandState::Applied && reconciled->result) {
      if (const auto* found = std::get_if<kit::SessionCreated>(&*reconciled->result))
        co_return co_await confirm(found->session);
    }
    co_return Result::Failure(receipt.Error());
  }
  if (const auto* created = std::get_if<kit::SessionCreated>(&receipt->outcome))
    co_return co_await confirm(created->session);
  co_return Result::Failure({.code = kit::ErrorCode::Busy, .message = "Approve the copy in the source conversation"});
}

[[huxerui::composable]]
View CopyWorktreeDialog(DialogContext dialog, std::shared_ptr<PreviewService> service, kit::SessionSummary source,
    std::shared_ptr<agentkit_preview::WorktreePreview> recovered, std::function<void(kit::SessionId)> opened,
    std::function<void()> refresh) {
  const auto tasks = UseTaskScope();
  const auto revision = UseState(TextEditingValue::FromText("HEAD"));
  const auto branch = UseState(TextEditingValue::FromText("agentkit/copy-" + kit::NewCommandId().value));
  const auto directory = UseState(TextEditingValue::FromText({}));
  const auto preview = UseState(recovered);
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const bool comparison_cleanup = recovered && recovered->comparison;
  const auto discard = UseState(comparison_cleanup || (recovered && recovered->cleanup_started));
  const auto prepare = [tasks, service, source, revision, branch, directory, preview, busy, error] {
    if (busy.Get() || !source.workspace) return;
    busy = true;
    error = "";
    tasks.Launch([service, source, base = revision->text, target = directory->text, name = branch->text,
                  preview, busy, error]() -> Task<void> {
      auto boundary = co_await ForkBoundary(service->runtime, source.id);
      if (!boundary.Succeeded()) {
        busy = false;
        error = boundary.Error().message;
        co_return;
      }
      auto planned = co_await service->worktrees->PrepareAsync(preview_user, std::move(boundary).Value(), *source.workspace,
          source.project, source.title + " (copy)", base, target, name);
      busy = false;
      if (!planned.Succeeded()) error = planned.Error().message;
      else preview = std::make_shared<agentkit_preview::WorktreePreview>(std::move(planned).Value());
    });
  };
  const auto confirm = [dialog, tasks, service, preview, opened, busy, error, refresh] {
    if (busy.Get() || !preview.Get()) return;
    busy = true;
    error = "";
    tasks.Launch([dialog, service, prepared = *preview.Get(), opened, busy, error, refresh]() -> Task<void> {
      auto result = co_await CompleteWorktree(service, std::move(prepared));
      refresh();
      busy = false;
      if (!result.Succeeded()) { error = result.Error().message; co_return; }
      opened(result.Value());
      dialog.Dismiss();
    });
  };
  const auto remove = [dialog, tasks, service, preview, busy, error, refresh] {
    if (busy.Get() || !preview.Get()) return;
    busy = true;
    error = "";
    tasks.Launch([dialog, service, prepared = preview.Get(), busy, error, refresh]() -> Task<void> {
      auto outcome = co_await service->worktrees->DiscardAsync(service->runtime, preview_user, prepared->plan,
          prepared->comparison.value_or(prepared->command));
      refresh();
      busy = false;
      if (!outcome.Succeeded()) { error = outcome.Error().message; co_return; }
      dialog.Dismiss();
    });
  };
  std::vector<View> content{Text(comparison_cleanup ? ::app::strings::ui_remove_unused_candidate_checkout :
      discard.Get() ? ::app::strings::ui_discard_unfinished_copy : ::app::strings::ui_copy_to_worktree, TextRole::Title)};
  if (preview.Get()) {
    const auto& plan = *preview.Get();
    content.push_back(Text(StringVariant::Format(::app::strings::ui_repository_n_0, plan.source)));
    content.push_back(Text(StringVariant::Format(::app::strings::ui_commit_n_0, plan.commit)));
    content.push_back(Text(StringVariant::Format(::app::strings::ui_new_branch_n_0, plan.branch)));
    content.push_back(Text(StringVariant::Format(::app::strings::ui_destination_n_0, plan.directory)));
    if (discard.Get()) {
      if (plan.recovery_error) content.push_back(Text(plan.recovery_error->message, TextRole::Label));
      content.push_back(Text(::app::strings::ui_remove_the_checkout_and_its_workspace_registration, TextRole::Label));
    } else {
      content.push_back(Text(::app::strings::ui_the_copy_starts_with_ask_permissions, TextRole::Label));
    }
  } else {
    content.push_back(TextField(revision).Label(::app::strings::ui_commit_or_revision).Key("worktree-revision")
        .OnChanged([revision](const auto& value) { revision = value; }));
    content.push_back(TextField(branch).Label(::app::strings::ui_new_branch).Key("worktree-branch")
        .OnChanged([branch](const auto& value) { branch = value; }));
    content.push_back(TextField(directory).Label(::app::strings::ui_absolute_destination_path).Key("worktree-directory")
        .OnChanged([directory](const auto& value) { directory = value; }));
  }
  if (!error.Get().empty()) content.push_back(Text(error.Get(), TextRole::Label));
  std::vector<View> buttons;
  if (preview.Get() && !recovered) {
    buttons.push_back(Button(::app::strings::ui_edit_details).OnClick([preview, error] {
      preview = std::shared_ptr<agentkit_preview::WorktreePreview>{};
      error = "";
    }).With(Enabled(!busy.Get())));
  }
  if (recovered && !recovered->cleanup_started && !comparison_cleanup) {
    buttons.push_back(Button(discard.Get() ? ::app::strings::ui_back : ::app::strings::ui_discard_copy).OnClick([discard, error] {
      discard = !discard.Get();
      error = "";
    }).With(Enabled(!busy.Get())));
  }
  buttons.push_back(Spacer());
  buttons.push_back(Button(::app::strings::ui_close).OnClick([dialog] { dialog.Dismiss(); }).With(Enabled(!busy.Get())));
  if (discard.Get()) {
    buttons.push_back(Button(::app::strings::ui_remove_checkout).OnClick(remove).With(Enabled(!busy.Get())));
  } else if (preview.Get()) {
    buttons.push_back(Button(::app::strings::ui_create_worktree_and_copy).OnClick(confirm).With(Enabled(!busy.Get())));
  } else {
    buttons.push_back(Button(::app::strings::ui_review_worktree).OnClick(prepare)
        .With(Enabled(!busy.Get() && !revision->text.empty() && !branch->text.empty() && !directory->text.empty())));
  }
  content.push_back(Row(std::move(buttons)).With(Spacing(8.0F)));
  return Column(std::move(content)).With(Frame{.width = 500.0F}, Spacing(14.0F), Padding(22.0F));
}

enum class NavigationSymbol { New, Folder, Inbox, Plus, Down, Right, Panel, More, Chat, Code, Slides, Design, Layers, Settings };

View NavigationIcon(NavigationSymbol symbol, Color ink) {
  using namespace ::app::images;
  static const std::array<const ImageResource*, 14> icons{
      &new_conversation, &folder, &inbox, &add, &chevron_down, &chevron_right,
      &sidebar, &more, &chat, &code, &slides, &design, &layers, &settings,
  };
  return Image(*icons.at(static_cast<std::size_t>(symbol))).Tint(ink).With(Frame{.width = 16.0F, .height = 16.0F});
}

View NavigationRowWithAction(View primary, View trailing) {
  return Stack{std::move(primary), Row{Spacer(), std::move(trailing)}.With(CrossAlign(CrossAxisAlignment::Center))}
      .With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Center));
}

[[huxerui::composable]]
View NavigationAction(StringVariant label, NavigationSymbol symbol, std::function<void()> action,
    bool enabled = true, bool selected = false, std::string count = {}, std::optional<bool> expanded = {},
    float trailing_space = 0.0F) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const bool new_conversation = symbol == NavigationSymbol::New;
  const bool folder_heading = expanded.has_value();
  const auto label_font = Font::FromFamily(theme.typography.family,
      folder_heading ? theme.typography.body_small : theme.typography.body_medium);
  const float inset = folder_heading ? 6.0F : 10.0F;
  const auto ink = selected ? colors.on_primary_container : colors.on_surface;
  std::vector<View> content{NavigationIcon(symbol, folder_heading ? colors.on_surface_variant : ink)};
  if (folder_heading) content.push_back(NavigationIcon(NavigationSymbol::Folder, colors.on_surface_variant));
  content.push_back(Text(label).Style({label_font.WithWeight(new_conversation ?
      FontWeight::SemiBold : folder_heading ? FontWeight::Medium : FontWeight::Regular), ink})
      .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()));
  if (!count.empty()) content.push_back(Text(count).Style({label_font.WithSize(theme.typography.body_small), colors.on_surface_variant})
      .Key("pending-navigation-count"));
  return Row(std::move(content))
      .OnClick(action).On<ViewEvents::KeyDown>([action](const KeyEvent& event) {
    if (event.key != Key::Enter && event.key != Key::Space) return false;
    action();
    return true;
  })
      .With(Frame{.height = new_conversation ? 38.0F : folder_heading ? 34.0F : 36.0F},
            Padding(EdgeInsets{.right = inset + trailing_space, .left = inset}), Spacing(folder_heading ? 6.0F : 9.0F),
            CrossAlign(CrossAxisAlignment::Center), CornerRadius(7.0F), Focusable{}, Enabled(enabled),
            agentkit_preview::PreviewRowIndication(theme, 7.0F), PointerCursor(PointerCursorKind::Hand),
            Background(selected ? colors.primary_container : new_conversation ? colors.surface_container_high : Color::Transparent()),
            Semantics{.role = SemanticRole::Button, .label = label, .value = count, .selected = selected, .expanded = expanded});
}

[[huxerui::composable]]
View DraftChoice(NavigationSymbol icon, StringVariant label, std::string value, std::string hint, std::string key,
    std::function<std::vector<MenuEntry>()> choices, bool enabled) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto anchor = UseViewHandle();
  const auto menu = UseMenu();
  const auto open = [anchor, menu, choices] { menu.Show(anchor, choices()); };
  return Row{
      NavigationIcon(icon, colors.on_surface_variant),
      Text(label).Style({Font::System(12.0F), colors.on_surface_variant}),
      Text(value).Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Frame{.max_width = 135.0F}),
      NavigationIcon(NavigationSymbol::Down, colors.on_surface_variant),
  }.OnClick(open).On<ViewEvents::KeyDown>([open](const KeyEvent& event) {
    if (event.key != Key::Enter && event.key != Key::Space && event.key != Key::ArrowDown) return false;
    open();
    return true;
  })
      .With(anchor, Enabled(enabled), Focusable{}, Frame{.height = 34.0F}, Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
          Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center), CornerRadius(9.0F), Border{colors.outline},
          Background(colors.surface_container_low), agentkit_preview::PreviewRowIndication(theme, 9.0F),
          PointerCursor(PointerCursorKind::Hand),
          Tooltip(hint.empty() ? value : hint),
          Semantics{.role = SemanticRole::Button, .label = label, .value = value, .hint = hint}).Key(key);
}

View PreviewWordmark(const ColorScheme& colors) {
  auto mark = Image(::app::images::agentkit_mark).Tint(colors.on_primary_container)
      .With(Frame{.width = 26.0F, .height = 26.0F}, Background(colors.primary_container), CornerRadius(7.0F));
  return Row{
      std::move(mark),
      Text(::app::strings::app_name).Style({Font::System(14.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
  }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Center));
}

StringVariant PreviewAgentLabel(const kit::AgentRef& agent) {
  if (agent.id == agentkit_preview::CodeAgent) return ::app::strings::ui_code_assistant;
  if (agent.id == agentkit_preview::PptAgent) return ::app::strings::ui_ppt_assistant;
  if (agent.id == agentkit_preview::DesignAgent) return ::app::strings::ui_design_assistant;
  const auto experts = GanWorkExperts();
  if (const auto expert = std::ranges::find(experts, agent.id, &agentkit_preview::ExpertProfile::id); expert != experts.end())
    return expert->label;
  if (agent.id == agentkit_preview::GeneralAgent) return ::app::strings::ui_general_assistant;
  return {};
}

[[huxerui::composable]]
View SessionRow(kit::SessionSummary item, bool selected, bool grouped, std::function<void(kit::SessionId)> open,
    std::function<std::vector<MenuEntry>()> actions) {
  const auto spec = UseTheme();
  const auto& theme = spec.colors;
  const auto menu = UseMenu();
  const auto target = UseViewHandle();
  const auto hovered = UseState(false);
  const auto focused = UseState(false);
  auto agent = UseString(PreviewAgentLabel(item.agent));
  if (agent.empty()) agent = item.agent.id.value;
  const auto activate = [open, id = item.id] { open(id); };
  const auto ink = selected ? theme.on_primary_container : theme.on_surface;
  const auto status = item.pending_interactions ? "Pending" : item.active_run ? "Running" : "";
  const auto symbol = item.agent.id == agentkit_preview::CodeAgent ? NavigationSymbol::Code :
      item.agent.id == agentkit_preview::PptAgent ? NavigationSymbol::Slides :
      item.agent.id == agentkit_preview::DesignAgent ? NavigationSymbol::Design : NavigationSymbol::Chat;
  std::vector<View> label{NavigationIcon(symbol, selected ? ink : theme.on_surface_variant).With(Tooltip(agent)),
      Row{Text(item.title).Style({Font::FromFamily(spec.typography.family, spec.typography.body_small), ink})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(Grow()).Key(item.id.value)}.With(Grow())
          .Key(item.pending_interactions ? "pending-session-title/" + item.title : "session-title")};
  if (item.pending_interactions || item.active_run) {
    const auto dot = item.pending_interactions ? agentkit_preview::PreviewWarning(spec.brightness) : theme.primary;
    label.push_back(Canvas([dot](PaintContext& context, Size) { context.DrawCircle({3, 3}, 2.5F, dot); })
        .With(Frame{.width = 6.0F, .height = 6.0F}));
  }
  auto item_button = Row(std::move(label)).OnClick(activate).On<ViewEvents::KeyDown>([activate](const KeyEvent& event) {
    if (event.key != Key::Enter && event.key != Key::Space) return false;
    activate();
    return true;
  }).On<ViewEvents::FocusChanged>([focused](bool active) { focused = active; })
      .With(Frame{.height = 34.0F}, Focusable{}, CrossAlign(CrossAxisAlignment::Center), Spacing(5.0F), CornerRadius(7.0F),
        Padding(EdgeInsets{.right = 34.0F, .left = grouped ? 10.0F : 8.0F}),
        Background(selected ? theme.primary_container : Color::Transparent()),
        agentkit_preview::PreviewRowIndication(spec, 7.0F), PointerCursor(PointerCursorKind::Hand),
        Semantics{.role = SemanticRole::Button, .label = item.title, .hint = agent, .state_description = status, .selected = selected});
  const auto show_more = selected || hovered.Get() || focused.Get();
  auto more = Row{NavigationIcon(NavigationSymbol::More, show_more ? theme.on_surface_variant : Color::Transparent())
      .Key("session-actions-icon")}
      .OnClick([menu, target, actions] { menu.Show(target, actions()); })
      .On<ViewEvents::KeyDown>([menu, target, actions](const KeyEvent& event) {
        if (event.key != Key::Enter && event.key != Key::Space) return false;
        menu.Show(target, actions());
        return true;
      }).On<ViewEvents::FocusChanged>([focused](bool active) { focused = active; })
      .With(target, Focusable{}, Frame{.width = 30.0F, .height = 32.0F}, MainAlign(MainAxisAlignment::Center),
          CrossAlign(CrossAxisAlignment::Center), agentkit_preview::PreviewRowIndication(spec, 6.0F),
          PointerCursor(PointerCursorKind::Hand), Semantics{.role = SemanticRole::Button, .label = ::app::strings::ui_conversation_actions})
      .Key("session-actions/" + item.id.value);
  return NavigationRowWithAction(std::move(item_button), std::move(more))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& event) { hovered = event.type != HoverEventType::Leave; })
      .On<ViewEvents::ContextMenuRequested>([menu, actions](Point location) { menu.ShowAt(location, actions()); })
      .On<ViewEvents::KeyDown>([menu, target, actions](const KeyEvent& event) {
        if (event.key != Key::ContextMenu && (event.key != Key::F10 || !event.modifiers.shift)) return false;
        menu.Show(target, actions());
        return true;
      });
}

[[huxerui::composable]]
View NavigationNameDialog(DialogContext dialog, StringVariant title, std::string initial, std::function<void(std::string)> apply) {
  const auto name = UseState(TextEditingValue::FromText(std::move(initial)));
  const auto colors = UseTheme().colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  auto fields = UseEnvironment<TextFieldStyle>();
  fields.label_placement = TextFieldLabelPlacement::Hidden;
  const auto save = [dialog, name, apply] {
    const auto first = name->text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return;
    apply(name->text.substr(first, name->text.find_last_not_of(" \t\r\n") - first + 1));
    dialog.Dismiss();
  };
  const auto label = ::app::strings::ui_name;
  auto field = TextField(name).Label(label).Variant(TextFieldVariant::Outlined)
      .OnChanged([name](const TextEditingValue& value) { name = value; }).OnSubmitted(save).Key("navigation-name");
  return agentkit_preview::PreviewFormDialog(title, Column {
    ProvideEnvironment(fields, agentkit_preview::PreviewLabeledField(label, std::move(field), colors)),
  }.With(Padding(20.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  Row {
    Spacer(),
    ProvideEnvironment(agentkit_preview::PreviewSecondaryButton(buttons, colors),
        Button(::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); })),
    ProvideEnvironment(agentkit_preview::PreviewPrimaryButton(buttons, colors),
        Button(::app::strings::ui_save).OnClick(save).With(Enabled(name->text.find_first_not_of(" \t\r\n") != std::string::npos))),
  }.With(Spacing(8.0F)), colors, 380.0F);
}

void EditGroup(const std::shared_ptr<PreviewService>& service, std::string id,
               std::function<kit::AgentResult<void>(ConversationGroup&)> change) {
  EditNavigation(service, [id = std::move(id), change = std::move(change)](NavigationPreferences& data) {
    auto group = std::ranges::find(data.groups, id, &ConversationGroup::id);
    if (group == data.groups.end())
      return kit::AgentResult<void>::Failure({.code = kit::ErrorCode::NotFound, .message = "The conversation group is no longer available"});
    return change(*group);
  });
}

void MoveGroup(const std::shared_ptr<PreviewService>& service, std::string id, std::string anchor, bool after) {
  EditNavigation(service, [id = std::move(id), anchor = std::move(anchor), after](NavigationPreferences& data) {
    auto group = std::ranges::find(data.groups, id, &ConversationGroup::id);
    auto peer = std::ranges::find(data.groups, anchor, &ConversationGroup::id);
    if (group == data.groups.end() || peer == data.groups.end() || group == peer)
      return kit::AgentResult<void>::Failure({.code = kit::ErrorCode::NotFound, .message = "The conversation group order changed"});
    auto place = after ? std::next(peer) : peer;
    if (group < place) std::rotate(group, std::next(group), place);
    else std::rotate(place, group, std::next(group));
    return kit::AgentResult<void>::Success();
  });
}

[[huxerui::composable]]
View ConversationGroupRow(ConversationGroup group, std::function<void()> toggle, std::function<std::vector<MenuEntry>()> actions) {
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto actions_id = "group-actions/" + group.id;
  auto row = Row{
      NavigationIcon(group.collapsed ? NavigationSymbol::Right : NavigationSymbol::Down, colors.on_surface_variant),
      Text(group.name).Style({Font::FromFamily(theme.typography.family, theme.typography.body_small)
          .WithWeight(FontWeight::Medium), colors.on_surface})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(Grow()).Key("group/" + group.id),
  }.OnClick(toggle).On<ViewEvents::KeyDown>([toggle](const KeyEvent& event) {
    if (event.key != Key::Enter && event.key != Key::Space) return false;
    toggle();
    return true;
  }).With(Frame{.height = 34.0F}, Padding(EdgeInsets{.right = 34.0F, .left = 6.0F}), Focusable{}, Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center), agentkit_preview::PreviewRowIndication(theme, 7.0F),
      PointerCursor(PointerCursorKind::Hand),
      Semantics{.role = SemanticRole::Button, .label = group.name, .expanded = !group.collapsed});
  auto more = ProvideEnvironment(agentkit_preview::PreviewChromeIconStyle(theme),
      IconButton(::app::images::more, ::app::strings::ui_group_actions)
          .OnClick([menu, anchor, actions] { menu.Show(anchor, actions()); })
          .With(anchor, PointerCursor(PointerCursorKind::Hand), Tooltip(::app::strings::ui_group_actions),
              Semantics{.identifier = actions_id}).Key(actions_id));
  return NavigationRowWithAction(std::move(row), std::move(more))
      .On<ViewEvents::ContextMenuRequested>([menu, actions](Point location) { menu.ShowAt(location, actions()); });
}

[[huxerui::composable]]
View PendingRequests(std::shared_ptr<kit::AgentRuntime> runtime, State<std::shared_ptr<const kit::PendingInteractionPage>> page,
                     std::string load_error, std::function<void()> retry, std::function<void(kit::PendingInteraction)> open) {
  const auto tasks = UseTaskScope();
  const auto page_error = UseState(std::string{});
  const auto loading_more = UseState(false);
  std::vector<View> rows;
  const auto current = page.Get();
  if (current) {
    for (const auto& item : current->items) {
      const auto label = std::visit([](const auto& body) {
        if constexpr (std::is_same_v<std::decay_t<decltype(body)>, kit::FormRequest>) return body.title;
        else return body.preview.title;
      }, item.interaction.body);
      rows.push_back(Row{
          Column{Text(label), Text(item.session.title, TextRole::Label)}.With(Grow(), Spacing(4.0F)),
          Button(::app::strings::ui_open_request).OnClick([open, item] { open(item); }).Key("pending/" + item.interaction.id.value),
      }.With(Spacing(12.0F), Padding(12.0F), CrossAlign(CrossAxisAlignment::Center)).Key(item.interaction.id.value));
    }
    if (current->items.empty()) rows.push_back(Text(::app::strings::ui_no_pending_requests, TextRole::Label));
    if (current->next) rows.push_back(Button(::app::strings::ui_load_more_requests).OnClick([runtime, tasks, page, page_error, loading_more, current] {
      if (loading_more.Get()) return;
      loading_more = true;
      page_error = "";
      tasks.Launch([runtime, page, page_error, loading_more, current]() -> Task<void> {
        auto next = co_await runtime->Interactions().ListPendingAsync({}, current->next);
        const bool expired = !next.Succeeded() && next.Error().code == kit::ErrorCode::CursorExpired;
        if (expired && page.Get() == current) next = co_await runtime->Interactions().ListPendingAsync({}, {});
        loading_more = false;
        if (page.Get() != current) co_return;
        if (!next.Succeeded()) { page_error = next.Error().message; co_return; }
        if (expired) { page = std::make_shared<const kit::PendingInteractionPage>(std::move(next).Value()); co_return; }
        auto merged = std::make_shared<kit::PendingInteractionPage>(*current);
        merged->items.insert(merged->items.end(), next->items.begin(), next->items.end());
        merged->next = next->next;
        page = std::move(merged);
      });
    }).With(Enabled(!loading_more.Get())));
  } else if (load_error.empty()) {
    rows.push_back(Text(::app::strings::ui_loading_pending_requests, TextRole::Label));
  }
  if (!load_error.empty()) {
    rows.push_back(Text(std::move(load_error), TextRole::Label));
    rows.push_back(Button(::app::strings::ui_retry_loading_requests).OnClick(std::move(retry)));
  }
  if (!page_error.Get().empty()) rows.push_back(Text(page_error.Get(), TextRole::Label));
  return Column{Text(::app::strings::ui_pending_requests, TextRole::Title),
      ScrollView(Column(std::move(rows)).With(Spacing(6.0F))).With(Grow(), ScrollBar())}
      .With(Grow(), Padding(24.0F), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View PreviewConversation(kit::AgentId agent, std::shared_ptr<kit::Conversation> conversation,
                         std::shared_ptr<kit::AgentRuntime> runtime, kit::AgentChatOptions base_options,
                         std::optional<agentkit_preview::CodeWorkspace> workspace = {}, std::optional<File> evidence = {},
                         kit::AgentChatReviewHeader review_header = {},
                         std::shared_ptr<const agentkit_preview::DesignCodeHandoff> design_code_handoff = {}) {
  const auto selection = UseState(std::shared_ptr<const kit::AgentChatTextSelection>{});
  const auto local_draft = UseState(kit::AgentChatDraftSources{});
  const auto draft = base_options.composer.sources.value_or(local_draft);
  const auto local_focus = UseViewHandle();
  const auto focus = base_options.composer.focus.value_or(local_focus);
  auto options = base_options;
  options.selection = selection;
  options.composer.sources = draft;
  options.composer.focus = focus;
  options.renderers.artifact = [runtime, workspace, evidence, fallback = base_options.renderers.artifact](
      const kit::ArtifactPreview& preview, std::shared_ptr<kit::Conversation> owner,
      State<kit::AgentChatDraftSources> sources) -> std::optional<View> {
    if (auto review = agentkit_preview::RenderWorkspaceChangeReview(preview, owner, runtime, workspace, evidence)) return review;
    if (workspace && workspace->ssh)
      if (auto diff = agentkit_preview::RenderWorkspacePatchReview(preview, owner, sources)) return diff;
    return fallback ? fallback(preview, std::move(owner), sources) : std::nullopt;
  };
  auto chat = [&]() -> View {
    if (agent == agentkit_preview::DesignAgent)
      return agentkit_preview::DesignChat(conversation, runtime, std::move(options), {}, std::move(evidence),
          std::move(design_code_handoff));
    if (agent == agentkit_preview::CodeAgent)
      return agentkit_preview::CodeChat(conversation, runtime, std::move(options), std::move(workspace), std::move(evidence));
    if (agent == agentkit_preview::GeneralAgent)
      return agentkit_preview::GeneralChat(conversation, runtime, std::move(options));
    if (agent == agentkit_preview::PptAgent)
      return agentkit_preview::PresentationChat(conversation, runtime, std::move(options));
    return agentkit_preview::PreviewChat(conversation, std::move(options));
  }();
  if (review_header.render) {
    chat = Column{Stack{ProvideEnvironment(std::move(review_header), std::move(chat))}.With(Grow())}
        .With(CrossAlign(CrossAxisAlignment::Stretch));
  }
  return agentkit_preview::PreviewSideChatWorkspace(std::move(chat), std::move(conversation), selection, draft, focus);
}

std::optional<View> PreviewComposerAddAction(const std::shared_ptr<PreviewService>& service, const kit::AgentId& agent,
    State<kit::UserRunOptions> next, State<kit::AgentChatDraftSources> sources, kit::ModelCapabilities capabilities,
    std::function<void()> changed, std::vector<MenuEntry> actions) {
  const auto image_model = service->run_settings->CurrentModel(service->settings->image_model);
  const auto image_capabilities = image_model && sources->attachments.empty()
      ? service->run_settings->Capabilities(image_model, agent) : kit::ModelCapabilities{};
  if (actions.empty() && !service->attachments) return {};
  return agentkit_preview::ComposerAddMenu(service->attachments, sources, capabilities, image_capabilities,
      [next, image_model, changed = std::move(changed)](bool use_image_model) {
        if (!use_image_model || next->model == image_model) return;
        auto selected = next.Get();
        selected.model = image_model;
        next = std::move(selected);
        if (changed) changed();
      }, std::move(actions));
}

std::optional<kit::AgentChatAttachmentImport> PreviewComposerAttachmentImport(
    const std::shared_ptr<PreviewService>& service, const kit::AgentId& agent,
    State<kit::UserRunOptions> next, State<kit::AgentChatDraftSources> sources, kit::ModelCapabilities capabilities,
    std::function<void()> changed, std::string mixed_error) {
  if (!service || !service->attachments) return {};
  const auto image_model = service->run_settings->CurrentModel(service->settings->image_model);
  const auto image_capabilities = image_model && sources->attachments.empty()
      ? service->run_settings->Capabilities(image_model, agent) : kit::ModelCapabilities{};
  return agentkit_preview::MakeComposerAttachmentImport(
      service->attachments, capabilities, image_capabilities,
      [next, image_model, changed = std::move(changed)](bool use_image_model) {
        if (!use_image_model || next->model == image_model) return;
        auto selected = next.Get();
        selected.model = image_model;
        next = std::move(selected);
        if (changed) changed();
      }, std::move(mixed_error));
}

[[huxerui::composable]]
View ProjectContextDialog(DialogContext dialog, std::shared_ptr<kit::AgentRuntime> runtime, kit::ProjectId project,
    State<kit::AgentChatDraftSources> sources) {
  const auto tasks = UseTaskScope();
  const auto entries = UseState(std::optional<std::vector<kit::AgentChatCitation>>{});
  const auto error = UseState(std::string{});
  Lifecycle([runtime, project, tasks, entries, error] {
    auto loading = tasks.Launch([runtime, project, entries, error]() -> Task<void> {
      auto projects = runtime->Projects();
      auto snapshot = co_await projects.ReadAsync(project);
      if (!snapshot.Succeeded()) { error = snapshot.Error().message; co_return; }
      std::vector<kit::AgentChatCitation> available;
      for (const auto& ref : snapshot->shared_context) {
        auto item = co_await projects.ReadContextAsync(ref);
        if (!item.Succeeded() || item->state != kit::SharedContextState::Published) continue;
        available.push_back({kit::SourceSlice{ref}, item->data.title + " · v" + std::to_string(ref.version)});
      }
      entries = std::move(available);
    });
    return [loading] { loading.Cancel(); };
  }, runtime, project);
  std::vector<View> rows{Text(::app::strings::ui_project_context, TextRole::Title)};
  if (!error.Get().empty()) rows.push_back(Text(error.Get(), TextRole::Label));
  else if (!entries.Get()) rows.push_back(Text(::app::strings::ui_loading_project_context, TextRole::Label));
  else if (entries->value().empty()) rows.push_back(Text(::app::strings::ui_no_project_context, TextRole::Label));
  else {
    std::vector<View> choices;
    for (const auto& entry : entries->value()) {
      const auto& ref = std::get<kit::SharedContextRef>(entry.source.source);
      choices.push_back(Button(entry.text).OnClick([sources, entry, dialog] {
        auto draft = sources.Get();
        draft.context = entry;
        sources = std::move(draft);
        dialog.Dismiss();
      }).Key("project-context/" + ref.item.value + "/" + std::to_string(ref.version)));
    }
    rows.push_back(ScrollView(Column(std::move(choices)).With(CrossAlign(CrossAxisAlignment::Stretch), Spacing(5.0F)))
        .With(Frame{.max_height = 280.0F}, ScrollBar()));
  }
  rows.push_back(Row{Spacer(), Button(::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); })});
  return Column(std::move(rows)).With(Frame{.width = 410.0F}, Padding(22.0F), Spacing(12.0F),
      CrossAlign(CrossAxisAlignment::Stretch)).Key("project-context-picker");
}

MenuEntry ProjectContextAction(DialogHandle dialogs, std::shared_ptr<kit::AgentRuntime> runtime, kit::ProjectId project,
    State<kit::AgentChatDraftSources> sources) {
  return MenuItem(::app::strings::ui_project_context, [dialogs, runtime, project, sources] {
    agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[runtime, project, sources](DialogContext dialog) {
      return ProjectContextDialog(dialog, runtime, project, sources);
    }});
  });
}

} // namespace

kit::Async<void> agentkit_preview::TestModelConnection(ModelProfileInput profile) {
  using Result = kit::AgentResult<void>;
#ifdef __EMSCRIPTEN__
  co_return Result::Failure({.code = kit::ErrorCode::Unsupported});
#else
  NormalizeModelProfile(profile);
  kit::ModelRegistration model;
  try {
    auto environment = ModelKeyEnvironment(profile.api_key);
    const auto* token = environment.empty() ? nullptr : std::getenv(environment.c_str());
    if (!environment.empty() && (!token || !*token))
      co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .provider_code = "missing_key_environment"});
    model = MakeProfileModel(profile, std::move(environment));
  } catch (const std::invalid_argument&) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument});
  }

  const auto deadline = std::chrono::time_point_cast<kit::Duration>(std::chrono::system_clock::now()) + std::chrono::seconds(20);
  kit::ModelTurnRequest turn{.turn = {kit::NewCommandId().value}, .run = {kit::NewCommandId().value}, .provider = model.ref,
      .allow_server_state = false, .items = {kit::ModelContent{kit::ModelContent::Role::User, std::string("Reply with OK.")}},
      .deadline = deadline};
  auto started = co_await model.provider->StartTurnAsync(std::move(turn));
  if (!started.Succeeded()) co_return Result::Failure(started.Error());
  auto stream = std::move(started).Value();
  for (;;) {
    auto next = co_await stream->ReadAsync();
    if (!next.Succeeded()) co_return Result::Failure(next.Error());
    if (!next.Value() || std::holds_alternative<kit::ModelFinished>(*next.Value())) break;
    const auto* text = std::get_if<kit::ModelTextDelta>(&*next.Value());
    if (text && !TrimModelField(text->utf8).empty()) {
      static_cast<void>(co_await stream->StopAsync());
      co_return Result::Success();
    }
  }
  co_return Result::Failure({.code = kit::ErrorCode::ProtocolError});
#endif
}

[[huxerui::composable]]
View DetachedArtifactReview(std::shared_ptr<kit::Conversation> conversation, std::shared_ptr<kit::AgentRuntime> runtime,
                            kit::AgentId agent, kit::AgentChatReviewRequest request,
                            agentkit_preview::PresentationReviewPages initial_pages,
                            std::optional<State<kit::AgentChatDraftSources>> draft_sources) {
  const auto pages = UseState(std::move(initial_pages));
  const auto picker = agentkit_preview::UseOptionalPreviewFilePicker();
  const auto dialogs = agentkit_preview::UseOptionalPreviewDialogs();
  const auto window_services = UseState(agentkit_preview::PreviewWindowServices{
      .file_picker = picker,
      .dialogs = dialogs,
  });
  kit::AgentChatOptions options{
      .composer = {.sources = draft_sources},
      .navigation = {.review_request = std::move(request), .review_only = true}};
  agentkit_preview::ConfigurePreviewArtifactReview(options, runtime, pages);
  const auto service = UseService<PreviewService>();
  const auto snapshot = conversation->Snapshot();
  auto workspace = service && service->workspaces && snapshot && snapshot->summary.workspace
      ? service->workspaces->Find(*snapshot->summary.workspace) : std::nullopt;
  const auto theme = agentkit_preview::PreviewThemeFor(
      service ? service->settings.Get() : agentkit_preview::PreviewSettings{}, UseSystemThemeBrightness());
  auto chat = PreviewConversation(std::move(agent), std::move(conversation), std::move(runtime), std::move(options),
      std::move(workspace), service ? service->workspace_evidence : std::nullopt, agentkit_preview::PreviewArtifactHeader(theme));
  return MaterialTheme(theme, agentkit_preview::PreviewControlsTheme(
      ProvideEnvironment(window_services.Get(),
          ProvideEnvironment(preview_chat_layout, Stack{std::move(chat)}.With(Background(theme.colors.surface))))));
}

WindowHandle OpenPreviewArtifactReview(const ApplicationHandle& application, std::shared_ptr<kit::Conversation> conversation,
    std::shared_ptr<kit::AgentRuntime> runtime, kit::AgentId agent, kit::AgentChatReviewRequest request,
    agentkit_preview::PresentationReviewPages initial_pages, std::optional<State<kit::AgentChatDraftSources>> draft_sources) {
  const auto current = conversation->Snapshot();
  const auto title = current ? current->summary.title : "Artifact review";
  return application.OpenWindow([runtime = std::move(runtime), conversation = std::move(conversation), agent = std::move(agent),
      request = std::move(request), initial_pages = std::move(initial_pages), draft_sources] {
    return DetachedArtifactReview(conversation, runtime, agent, request, initial_pages, draft_sources);
  }, {.title = title + " - Review", .initial_size = {900.0F, 760.0F}});
}

namespace {

constexpr bool custom_preview_chrome =
#ifdef _WIN32
    true;
#else
    false;
#endif

bool CanPickPreviewFolder(const std::shared_ptr<FilePicker>& picker) {
#ifdef __EMSCRIPTEN__
  return true;
#else
  return picker && picker->CanOpenDirectories(true);
#endif
}

#ifdef _WIN32
[[huxerui::composable]]
View OpenSshWorkspaceDialog(DialogContext dialog, std::shared_ptr<agentkit_preview::CodeWorkspaces> workspaces,
    std::vector<std::string> aliases, std::function<void(std::optional<kit::WorkspaceId>)> opened) {
  const auto host = UseState(TextEditingValue::FromText(aliases.size() == 1 ? aliases.front() : std::string{}));
  const auto path = UseState(TextEditingValue::FromText("~"));
  const auto directory = UseState(std::optional<agentkit_preview::SshDirectory>{});
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const auto tasks = UseTaskScope();
  const auto colors = UseTheme().colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  auto fields = UseEnvironment<TextFieldStyle>();
  fields.label_placement = TextFieldLabelPlacement::Hidden;
  const auto connect = [dialog, workspaces, opened, host, path, directory, busy, error, tasks](std::string location, bool save) {
    if (busy.Get() || host->text.empty() || location.empty()) return;
    busy = true;
    error = "";
    auto alias = host->text;
    tasks.Launch([dialog, workspaces, opened, path, directory, busy, error, alias = std::move(alias),
                     location = std::move(location), save]() -> Task<void> {
      auto resolved = co_await agentkit_preview::BrowseSshDirectory(std::move(alias), std::move(location));
      if (!resolved.Succeeded()) {
        error = resolved.Error().message;
      } else if (save) {
        auto added = co_await workspaces->AddSshAsync(std::move(resolved->workspace));
        if (added.Succeeded()) {
          opened(std::move(added).Value());
          dialog.Dismiss();
        } else {
          error = added.Error().message;
        }
      } else {
        path = TextEditingValue::FromText(resolved->workspace.root);
        directory = std::move(resolved).Value();
      }
      busy = false;
    });
  };
  const auto ready = !busy.Get() && !host->composition && !path->composition && !host->text.empty() && !path->text.empty();
  const auto host_label = ::app::strings::ui_ssh_host_alias;
  const auto path_label = ::app::strings::ui_ssh_workspace_path;
  std::vector<View> content{Text(::app::strings::ui_ssh_workspace_help, TextRole::Label)};
  if (!aliases.empty()) {
    content.push_back(DraftChoice(NavigationSymbol::Folder, ::app::strings::ui_ssh_hosts, host->text, {}, "ssh-known-hosts",
        [host, directory, aliases] {
          std::vector<MenuEntry> entries;
          for (const auto& alias : aliases) entries.emplace_back(MenuItem(alias, [host, directory, alias] {
            host = TextEditingValue::FromText(alias);
            directory = std::nullopt;
          }));
          return entries;
        }, !busy.Get()));
  }
  content.push_back(ProvideEnvironment(fields, agentkit_preview::PreviewLabeledField(host_label,
      TextField(host).Label(host_label).Variant(TextFieldVariant::Outlined).OnChanged([host, directory](const TextEditingValue& value) {
        host = value;
        directory = std::nullopt;
      }).With(Enabled(!busy.Get())).Key("ssh-host"), colors)));
  content.push_back(ProvideEnvironment(fields, agentkit_preview::PreviewLabeledField(path_label,
      TextField(path).Label(path_label).Variant(TextFieldVariant::Outlined).OnChanged([path, directory](const TextEditingValue& value) {
        path = value;
        directory = std::nullopt;
      }).With(Enabled(!busy.Get())).Key("ssh-directory"), colors)));
  if (const auto listed = directory.Get(); listed) {
    const auto& root = listed->workspace.root;
    const auto slash = root.find_last_of('/');
    const auto parent = slash == std::string::npos ? std::string{} : root.substr(0, slash ? slash : 1);
    std::vector<View> children;
    if (root != "/" && !parent.empty()) children.push_back(NavigationAction(::app::strings::ui_ssh_parent, NavigationSymbol::Folder,
        [connect, parent] { connect(parent, false); }, !busy.Get()).Key("ssh-parent"));
    for (const auto& child : listed->children) {
      const auto target = root + (root.ends_with('/') ? "" : "/") + child;
      children.push_back(NavigationAction(child, NavigationSymbol::Folder, [connect, target] { connect(target, false); },
          !busy.Get()).Key("ssh-child/" + child));
    }
    if (!children.empty()) content.push_back(ScrollView(Column(std::move(children)).With(CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.max_height = 168.0F}, ScrollBar()).Key("ssh-children"));
  }
  if (!error.Get().empty()) content.push_back(Text(error.Get(), TextRole::Label));
  return agentkit_preview::PreviewFormDialog(::app::strings::ui_open_ssh_workspace,
      Column(std::move(content)).With(Padding(20.0F), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      Row{
          ProvideEnvironment(agentkit_preview::PreviewSecondaryButton(buttons, colors),
              Button(::app::strings::ui_ssh_browse).OnClick([connect, path] { connect(path->text, false); })
                  .With(Enabled(ready)).Key("ssh-browse")),
          Spacer(),
          ProvideEnvironment(agentkit_preview::PreviewSecondaryButton(buttons, colors),
              Button(::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); }).With(Enabled(!busy.Get()))),
          ProvideEnvironment(agentkit_preview::PreviewPrimaryButton(buttons, colors),
              Button(::app::strings::ui_ssh_open).OnClick([connect, path] { connect(path->text, true); })
                  .With(Enabled(ready)).Key("ssh-open")),
      }.With(Spacing(8.0F)), colors, 480.0F);
}
#endif

std::function<void()> PickPreviewFolder(const std::shared_ptr<PreviewService>& service,
    const std::shared_ptr<FilePicker>& picker, TaskScope tasks, State<bool> choosing_folder, State<std::string> error,
    std::function<void(std::optional<kit::WorkspaceId>)> use_workspace) {
#ifdef __EMSCRIPTEN__
  return [service, tasks, choosing_folder, error, use_workspace] {
    if (choosing_folder.Get()) return;
    choosing_folder = true;
    tasks.Launch([service, choosing_folder, error, use_workspace]() -> Task<void> {
      auto picked = co_await service->workspaces->PickBrowserAsync();
      choosing_folder = false;
      if (!picked.Succeeded()) error = picked.Error().message;
      else if (picked.Value()) use_workspace(std::move(*picked.Value()));
    });
  };
#else
  return [service, picker, tasks, choosing_folder, error, use_workspace] {
    if (!picker || !picker->CanOpenDirectories(true) || choosing_folder.Get()) return;
    choosing_folder = true;
    tasks.Launch([service, picker, choosing_folder, error, use_workspace]() -> Task<void> {
      auto picked = co_await picker->OpenDirectoryAsync(true);
      if (picked) {
        auto path = picked->AsFile();
        if (!path) error = "Choose a local folder for code tools.";
        else {
          auto added = co_await service->workspaces->AddAsync(*path, std::move(picked));
          if (!added.Succeeded()) error = added.Error().message;
          else use_workspace(std::move(added).Value());
        }
      }
      choosing_folder = false;
    });
  };
#endif
}

std::optional<View> BrowserDraftReport(const std::shared_ptr<PreviewService>& service, const kit::ProjectId& project,
    const std::optional<agentkit_preview::CodeWorkspace>& workspace, const std::optional<File>& native_workspace,
    State<std::optional<agentkit_preview::ImportedPresentationReport>> report) {
#ifdef __EMSCRIPTEN__
  if (workspace && !native_workspace) {
    return agentkit_preview::BrowserWorkspaceReportControl(service->runtime, project,
        service->workspaces->BrowserStore(), workspace->id, workspace->browser_name,
        [report](agentkit_preview::ImportedPresentationReport selected) { report = std::move(selected); })
        .Key("folder-report/" + project.value);
  }
#endif
  return {};
}

} // namespace

constexpr KeyModifiers PrimaryShortcut(bool shift = false) {
#if defined(__APPLE__) && TARGET_OS_OSX
  return KeyModifiers{.shift = shift, .meta = true};
#else
  return KeyModifiers{.shift = shift, .control = true};
#endif
}

[[huxerui::composable]]
View ShortcutsHelpDialog(DialogContext dialog) {
  const auto& colors = UseTheme().colors;
  const auto style = UseEnvironment<ButtonStyle>();
#if defined(__APPLE__) && TARGET_OS_OSX
  constexpr std::string_view mod = "Cmd+";
  constexpr std::string_view mod_shift = "Cmd+Shift+";
#else
  constexpr std::string_view mod = "Ctrl+";
  constexpr std::string_view mod_shift = "Ctrl+Shift+";
#endif
  const auto shortcut_row = [&colors](StringResource label, std::string keys) {
    return Row{
        Text(label).Style({Font::System(13.5F), colors.on_surface}).With(Grow()),
        Text(std::move(keys), TextRole::Label)
            .Style({Font::Monospace(12.0F), colors.on_surface_variant})
            .With(Padding(EdgeInsets::Symmetric(8.0F, 3.0F)), CornerRadius(6.0F),
                Background(colors.surface_container_high)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center));
  };
  std::vector<View> rows{
      shortcut_row(::app::strings::ui_command_palette_title, std::string(mod) + "K"),
      shortcut_row(::app::strings::ui_new_conversation, std::string(mod) + "N"),
      shortcut_row(::app::strings::ui_open_folder, std::string(mod) + "O"),
#ifdef _WIN32
      shortcut_row(::app::strings::ui_open_ssh_workspace, std::string(mod_shift) + "O"),
#endif
      shortcut_row(::app::strings::ui_new_group, std::string(mod_shift) + "N"),
      shortcut_row(::app::strings::ui_menu_toggle_sidebar, std::string(mod) + "B"),
      shortcut_row(::app::strings::ui_workbench_files, std::string(mod_shift) + "E"),
      shortcut_row(::app::strings::ui_workbench_changes, std::string(mod_shift) + "G"),
      shortcut_row(::app::strings::ui_workbench_terminal, std::string(mod_shift) + "T"),
      shortcut_row(::app::strings::ui_pending, std::string(mod_shift) + "P"),
      shortcut_row(::app::strings::ui_settings, std::string(mod) + ","),
      shortcut_row(::app::strings::ui_menu_quit, std::string(mod) + "Q"),
  };
  auto body = Column(std::move(rows))
      .With(Spacing(10.0F), Padding(EdgeInsets::Symmetric(20.0F, 16.0F)), CrossAlign(CrossAxisAlignment::Stretch));
  auto actions = Row{
      Spacer(),
      ProvideEnvironment(agentkit_preview::PreviewPrimaryButton(style, colors),
          Button(::app::strings::ui_done).OnClick([dialog] { dialog.Dismiss(); }).Key("close-shortcuts-dialog")),
  };
  return agentkit_preview::PreviewFormDialog(::app::strings::ui_menu_shortcuts, std::move(body), std::move(actions),
      colors, 420.0F).Key("shortcuts-help-dialog");
}

[[huxerui::composable]]
View AboutGanWorkDialog(DialogContext dialog, std::string data_dir) {
  const auto& colors = UseTheme().colors;
  const auto style = UseEnvironment<ButtonStyle>();
  std::vector<View> lines{
      PreviewWordmark(colors),
      Text(::app::strings::ui_about_description).Style({Font::System(13.5F), colors.on_surface_variant}),
  };
  if (!data_dir.empty()) {
    lines.push_back(Column{
        Text(::app::strings::ui_preview_data_folder, TextRole::Label)
            .Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
        Text(std::move(data_dir), TextRole::Label)
            .Style({Font::Monospace(12.0F), colors.on_surface_variant}),
    }.With(Spacing(3.0F), Padding(EdgeInsets::Symmetric(10.0F, 8.0F)), CornerRadius(8.0F),
        Background(colors.surface_container_low), CrossAlign(CrossAxisAlignment::Stretch)));
  }
  auto body = Column(std::move(lines))
      .With(Spacing(12.0F), Padding(EdgeInsets::Symmetric(20.0F, 16.0F)), CrossAlign(CrossAxisAlignment::Stretch));
  auto actions = Row{
      Spacer(),
      ProvideEnvironment(agentkit_preview::PreviewPrimaryButton(style, colors),
          Button(::app::strings::ui_done).OnClick([dialog] { dialog.Dismiss(); }).Key("close-about-dialog")),
  };
  return agentkit_preview::PreviewFormDialog(::app::strings::ui_menu_about, std::move(body), std::move(actions),
      colors, 440.0F).Key("about-ganwork-dialog");
}

class CenteredWelcomeLane final : public Layout<CenteredWelcomeLane> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    auto& child = node.ChildAt(0);
    const float available = std::isfinite(constraints.max_width) ? constraints.max_width : 780.0F;
    const float width = std::min(available, 780.0F);
    auto child_constraints = constraints;
    child_constraints.min_width = width;
    child_constraints.max_width = width;
    const auto child_size = context.Measure(child, child_constraints);
    const auto size = constraints.Constrain({available, child_size.height});
    const float x = std::max(0.0F, (size.width - child_size.width) * 0.5F);
    return LayoutResult{}.SetSize(size).Place(child, {x, 0.0F});
  }
};

static View SplitPaneTheme(ThemeSpec theme, View child) {
  return ProvideEnvironment(theme,
      ProvideEnvironment(DividerStyle{agentkit_preview::PreviewHairline(theme.colors), 1.0F},
          std::move(child)));
}

[[huxerui::composable]]
static View WorkbenchColumns(View sidebar, View pages, ViewportClass viewport, float sidebar_width, bool show_sidebar) {
  const auto theme = UseTheme();
  using PaneSizing = std::pair<Frame, Grow>;
  const auto split = UseState(std::optional<std::array<PaneSizing, 2>>{});
  const bool compact = viewport == ViewportClass::Compact;
  const bool hide_sidebar = compact || !show_sidebar;
  auto sizing = split.Get().value_or(std::array{
      PaneSizing{Frame{.width = sidebar_width, .min_width = 160.0F, .max_width = 340.0F}, Grow(0.0F)},
      PaneSizing{Frame{}, Grow()},
  });
  sizing[1].first.min_width = hide_sidebar ? std::nullopt : std::optional{viewport == ViewportClass::Medium ? 360.0F : 600.0F};
  auto invisible_split = theme;
  invisible_split.colors.outline = Color::Transparent();
  return Stack{ProvideEnvironment(std::move(invisible_split),
      ProvideEnvironment(DividerStyle{Color::Transparent(), 1.0F}, SplitLayout({
          hide_sidebar ? View{} : Stack{SplitPaneTheme(theme, std::move(sidebar))}
              .With(sizing[0].first, sizing[0].second).Key("workbench-sidebar-pane"),
          Stack{SplitPaneTheme(theme, std::move(pages))}
              .With(sizing[1].first, sizing[1].second).Key("workbench-pages-pane"),
      }).OnChanged([split, sizing](const std::vector<SplitChange>& changes) mutable {
        for (const auto& change : changes) sizing[change.index] = {change.frame, change.grow};
        split = sizing;
      })))}.With(Grow()).Key("workbench-columns");
}

#if defined(AGENTKIT_PREVIEW_TEST)
static std::size_t preview_shell_compositions = 0;

std::size_t PreviewShellCompositionCountForTest() {
  return preview_shell_compositions;
}
#endif

static void TrackPreviewShellComposition() {
#if defined(AGENTKIT_PREVIEW_TEST)
  ++preview_shell_compositions;
#endif
}

kit::Async<std::string> ExportPreviewDiagnostics(std::shared_ptr<PreviewService> service);
kit::Async<File> ExportGanWorkSettingsBundle(std::shared_ptr<PreviewService> service,
    agentkit_preview::SettingsExportOptions options);
kit::Async<std::string> ApplyGanWorkSettingsBundle(std::shared_ptr<PreviewService> service,
    agentkit_preview::SettingsBundle bundle);

[[huxerui::composable]]
View PreviewShell() {
  TrackPreviewShellComposition();
  const auto theme = UseTheme();
  const auto resources = UseService<Resources>();
  const auto service = UseService<PreviewService>();
  const auto application = UseApplication();
  const auto picker = UseService<FilePicker>();
  const auto dialogs = UseDialog();
  const auto tasks = UseTaskScope();
  Lifecycle([access = service->local_files, picker] { access->SetDirectoryPicker(picker); }, picker);
  const auto import_toast = UseState(std::string{});
  const auto ready_flag = service->runtime != nullptr;
  Lifecycle([service, application, tasks, ready_flag] {
    if (!ready_flag || service->startup_activation_checked) return;
    service->startup_activation_checked = true;
    const auto& startup = application.StartupActivation();
    const auto* opened = startup ? std::get_if<FileActivation>(&*startup) : nullptr;
    if (!opened) return;
    for (const auto& candidate : opened->files) {
      if (!agentkit_preview::IsGanWorkConfigFileName(candidate.Name())) continue;
      tasks.Launch([service, file = candidate]() -> Task<void> {
        auto raw = co_await file.ReadStringAsync();
        if (!raw.Succeeded()) {
          service->activation_error = raw.Error().message;
          co_return;
        }
        auto parsed = agentkit_preview::ParseSettingsBundle(raw.Value());
        if (!parsed.Succeeded()) {
          service->activation_error = parsed.Error().message;
          co_return;
        }
        service->activation_error = "";
        service->pending_settings_import = std::make_shared<PendingSettingsImport>(
            PendingSettingsImport{file.Name(), std::move(parsed).Value()});
      });
      break;
    }
  }, ready_flag);
  const auto queued_import = service->pending_settings_import.Get();
  Lifecycle([service, dialogs, queued_import, import_toast, ready_flag] {
    if (!ready_flag || !queued_import) return;
    service->pending_settings_import = std::shared_ptr<PendingSettingsImport>{};
    agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{
        [service, pending = queued_import, import_toast](DialogContext context) {
          return agentkit_preview::SettingsImportDialog(std::move(context), pending->source_name, pending->bundle,
              [service](agentkit_preview::SettingsBundle bundle) {
                return ApplyGanWorkSettingsBundle(service, std::move(bundle));
              },
              [import_toast](std::string summary) { import_toast = std::move(summary); });
        }});
  }, ready_flag, queued_import);
  const auto sessions = UseState(std::shared_ptr<const kit::SessionPage>{});
  const auto loading_sessions = UseState(false);
  const auto pending_page = UseState(std::shared_ptr<const kit::PendingInteractionPage>{});
  const auto pending_count = UseState(std::string{});
  const auto pending_error = UseState(std::string{});
  const auto review_window_error = UseState(std::string{});
  const auto pending_retry = UseState(std::uint64_t{0});
  const auto navigation_open = UseState(false);
  const auto sidebar_visible = UseState(true);
  const auto workspace_expansion = UseState(std::map<kit::WorkspaceId, bool>{});
  const auto showing_settings = UseState(false);
  const auto workbench_state = UseState(agentkit_preview::WorkbenchState{});
  const auto workbench_host = UseState([workbench_state, showing_settings] {
    return agentkit_preview::WorkbenchHost{
        .open_files = std::make_shared<const std::function<void()>>([workbench_state, showing_settings] {
          showing_settings = false;
          auto next = workbench_state.Get();
          agentkit_preview::OpenFilesTab(next);
          workbench_state = std::move(next);
        }),
        .open_changes = std::make_shared<const std::function<void()>>([workbench_state, showing_settings] {
          showing_settings = false;
          auto next = workbench_state.Get();
          agentkit_preview::OpenChangesTab(next);
          workbench_state = std::move(next);
        }),
        .open_terminal = std::make_shared<const std::function<void(std::string)>>([workbench_state, showing_settings](std::string cwd) {
          showing_settings = false;
          auto next = workbench_state.Get();
          agentkit_preview::OpenTerminalTab(next, std::move(cwd));
          workbench_state = std::move(next);
        }),
        .open_file = std::make_shared<const std::function<void(std::string)>>([workbench_state, showing_settings](std::string path) {
          showing_settings = false;
          auto next = workbench_state.Get();
          agentkit_preview::OpenFilePreviewTab(next, std::move(path));
          workbench_state = std::move(next);
        }),
        .open_side_chat = std::make_shared<const std::function<void(std::shared_ptr<const agentkit_preview::SideChatTabPayload>)>>(
            [workbench_state](std::shared_ptr<const agentkit_preview::SideChatTabPayload> payload) {
              auto next = workbench_state.Get();
              agentkit_preview::OpenSideChatTab(next, std::move(payload));
              workbench_state = std::move(next);
            }),
        .close_side_chat = std::make_shared<const std::function<void(std::uint64_t)>>(
            [workbench_state](std::uint64_t generation) {
              auto next = workbench_state.Get();
              agentkit_preview::CloseSideChatTab(next, generation);
              workbench_state = std::move(next);
            }),
    };
  }());
  const auto toast = UseToast();
  const auto window_services = UseState(agentkit_preview::PreviewWindowServices{
      .file_picker = picker,
      .temporary_directory = service->temp_dir,
      .dialogs = std::make_shared<const DialogHandle>(dialogs),
      .toast = std::make_shared<const ToastHandle>(toast),
  });
  const auto viewport_class = UseViewportClass();
  const bool compact = viewport_class == ViewportClass::Compact;
  const bool medium = viewport_class == ViewportClass::Medium;
  const float sidebar_width = medium ? 188.0F : 224.0F;
  const float page_gutter = compact ? 14.0F : medium ? 21.0F : 36.0F;
  auto conversation_action_style = UseEnvironment<IconButtonStyle>();
  conversation_action_style.icon_size = 18.0F;
  conversation_action_style.minimum_interactive_size = 34.0F;
  conversation_action_style.state_layer_size = 32.0F;
  conversation_action_style.normal.foreground = theme.colors.on_surface_variant;
  const auto showing_pending = UseState(false);
  const auto selected = UseState(Selection{});
  const auto goal_session = UseState(kit::SessionId{});
  const auto comparison = UseState(ComparisonNavigation{});
  const auto comparison_entry = UseViewHandle();
  const auto focus_comparison_entry = UseState(false);
  const auto selecting = UseState(std::uint64_t{0});
  const auto presentation_pages = UseState(agentkit_preview::PresentationReviewPages{});
  const auto draft_focused = UseState(false);
  const auto draft_input = UseViewHandle();
  const auto focus_draft = UseState(false);
  using WorkspaceDrafts = std::map<std::optional<kit::WorkspaceId>, NewConversationDraft>;
  const auto drafts = UseState(std::make_shared<WorkspaceDrafts>());
  const auto error = UseState(std::string{});
  const auto ready = UseState(false);
  const auto folder = UseState(std::optional<kit::WorkspaceId>{});
  const auto pending_copies = UseState(std::vector<std::shared_ptr<agentkit_preview::WorktreePreview>>{});
  const auto importing_draft_report = UseState(false);
  const auto workspace_id = folder.Get();
  const auto& current_draft = drafts.Get()->try_emplace(workspace_id).first->second;
  const auto draft = current_draft.text;
  const auto assistant = current_draft.assistant;
  const auto draft_group = current_draft.group;
  const auto new_start = current_draft.start;
  const auto new_skills = current_draft.skills;
  const auto new_report = current_draft.report;
  const auto new_sources = current_draft.sources;
  const auto creating = current_draft.creating;
  const auto draft_error = current_draft.error;
  std::optional<agentkit_preview::CodeWorkspace> workspace;
  if (workspace_id && ready.Get()) workspace = service->workspaces->Find(*workspace_id);
  const auto preferred_assistant = assistant.Get().value_or(service->navigation->last_assistant);
  const auto found_assistant = std::ranges::find(draft_assistants, preferred_assistant);
  const auto assistant_index = found_assistant == draft_assistants.end() ? 0U :
      static_cast<std::size_t>(found_assistant - draft_assistants.begin());
  const auto new_agent = draft_assistants[assistant_index];
  const bool can_focus_draft = ready.Get() && !selected->conversation && !showing_pending.Get() && !navigation_open.Get();
  Lifecycle([focus_draft, draft_input, draft_focused, can_focus_draft] {
    if (!can_focus_draft || !focus_draft.Get()) return;
    // The drawer can restore focus to its opener on the frame after RequestFocus succeeds.
    if (draft_focused.Get()) focus_draft = false;
    else draft_input.RequestFocus(true);
  }, can_focus_draft, focus_draft.Get(), draft_focused);

  const auto refresh_pending = [service, tasks, pending_copies, error] {
    tasks.Launch([service, pending_copies, error]() -> Task<void> {
      auto pending = co_await service->worktrees->PendingAsync(service->runtime, preview_user);
      if (!pending.Succeeded()) { error = pending.Error().message; co_return; }
      std::vector<std::shared_ptr<agentkit_preview::WorktreePreview>> recovered;
      for (auto& copy : pending.Value())
        recovered.push_back(std::make_shared<agentkit_preview::WorktreePreview>(std::move(copy)));
      pending_copies = std::move(recovered);
    });
  };
  Lifecycle([service, tasks, sessions, error, ready, folder, drafts, refresh_pending] {
    auto subscription = std::make_shared<std::optional<kit::Subscription>>();
    auto task = tasks.Launch([service, sessions, error, ready, folder, drafts, refresh_pending, subscription]() -> Task<void> {
      auto started = co_await WaitForRuntime(service);
      if (!started.Succeeded()) { error = started.Error().message; co_return; }
      auto last_listing = std::make_shared<std::shared_ptr<const kit::SessionPage>>();
      auto observed = co_await started.Value()->Sessions().ObserveListAsync({},
          [sessions, error, last_listing](auto result) {
            if (!result.Succeeded()) {
              sessions = std::shared_ptr<const kit::SessionPage>{};
              error = result.Error().message;
              return;
            }
            auto incoming = std::move(result).Value();
            const auto& previous = *last_listing;
            // Keep any additional pages already loaded when the observed first page has not changed.
            if (previous && incoming->order_revision == previous->order_revision && incoming->sessions == previous->sessions &&
                bool(incoming->next) == bool(previous->next) && (!incoming->next || incoming->next->value == previous->next->value))
              return;
            sessions = incoming;
            *last_listing = std::move(incoming);
          });
      if (!observed.Succeeded()) { error = observed.Error().message; co_return; }
      *subscription = std::move(observed).Value();
      if (service->startup_workspace && !drafts.Get()->contains(service->startup_workspace)) {
        auto initial_draft = drafts.Get()->extract(std::nullopt);
        if (initial_draft) {
          initial_draft.key() = service->startup_workspace;
          drafts.Get()->insert(std::move(initial_draft));
        }
      }
      folder = service->startup_workspace;
      ready = true;
      refresh_pending();
    });
    return [task, subscription] { task.Cancel(); subscription->reset(); };
  });
  Lifecycle([service, tasks, ready, pending_page, pending_count, pending_error]() -> std::function<void()> {
    if (!ready.Get()) return [] {};
    pending_error = "";
    auto subscription = std::make_shared<std::optional<kit::Subscription>>();
    auto task = tasks.Launch([runtime = service->runtime, pending_page, pending_count, pending_error, subscription]() -> Task<void> {
      auto pending = co_await runtime->Interactions().ObservePendingAsync({}, [pending_page, pending_count, pending_error](auto result) {
        if (result.Succeeded()) {
          auto page = std::move(result).Value();
          pending_count = page->items.empty() ? std::string{} : std::to_string(page->items.size()) + (page->next ? "+" : "");
          pending_page = std::move(page);
          pending_error = "";
        } else {
          pending_page = std::shared_ptr<const kit::PendingInteractionPage>{};
          pending_count = "";
          pending_error = result.Error().message;
        }
      });
      if (pending.Succeeded()) *subscription = std::move(pending).Value();
      else pending_error = pending.Error().message;
    });
    return [task, subscription] { task.Cancel(); subscription->reset(); };
  }, ready.Get(), pending_retry.Get());

  UseWindow().OnLifecycleChanged([service, ready](WindowLifecycleState state) {
    if (state != WindowLifecycleState::Active || !ready.Get() || service->navigation_failure.Get()) return;
    service->reload_navigation = true;
    SaveNavigation(service);
  });

  Lifecycle([comparison_entry, focus_comparison_entry] {
    if (focus_comparison_entry.Get()) {
      focus_comparison_entry = false;
      comparison_entry.RequestFocus(true);
    }
  }, focus_comparison_entry.Get());

  const auto select_session = [service, tasks, selected, selecting, presentation_pages, error, comparison, showing_settings,
                               showing_pending, navigation_open, goal_session, focus_comparison_entry](
      kit::SessionId id, std::optional<agentkit_preview::PresentationLocation> target,
      std::optional<kit::InteractionId> focus = {}, bool returning_to_origin = false) {
    const auto ticket = selecting.Get() + 1;
    selecting = ticket;
    showing_settings = false;
    tasks.Launch([service, selected, selecting, presentation_pages, error, comparison, showing_pending, navigation_open,
                  goal_session, focus_comparison_entry, ticket, id = std::move(id), target = std::move(target),
                  focus = std::move(focus), returning_to_origin]() -> Task<void> {
      auto request = target ? agentkit_preview::OpenPresentationReviewAsync(service->runtime, *target)
                            : service->runtime->Sessions().OpenAsync(id);
      auto opened = co_await std::move(request);
      if (ticket != selecting.Get()) co_return;
      if (!opened.Succeeded()) { error = opened.Error().message; co_return; }
      if (target && target->part) {
        auto pages = presentation_pages.Get();
        pages.insert_or_assign(std::pair{target->deck.id, target->deck.version}, *target->part);
        presentation_pages = std::move(pages);
      }
      auto route = comparison.Get();
      auto next = Selection{id, std::move(opened).Value(),
          target ? std::optional{kit::AgentChatReviewRequest{target->deck, ticket}} : std::nullopt,
          focus ? std::optional{kit::AgentChatInteractionRequest{*focus, ticket}} : std::nullopt};
      if (route.showing && route.origin.id == id) {
        if (returning_to_origin) next = route.origin;
        else next.conversation = route.origin.conversation;
      }
      route.showing = false;
      comparison = std::move(route);
      goal_session = kit::SessionId{};
      selected = std::move(next);
      if (returning_to_origin) focus_comparison_entry = true;
      showing_pending = false;
      navigation_open = false;
      error = "";
    });
  };
  const auto open_session = [select_session](kit::SessionId id) { select_session(std::move(id), std::nullopt); };
  const auto open_presentation = [select_session](agentkit_preview::PresentationLocation target) {
    auto id = target.session;
    select_session(std::move(id), std::move(target));
  };
  const auto create = [service, tasks, ready, entry = current_draft, new_agent, open_session, selecting, workspace_id] {
    if (!ready.Get() || entry.creating.Get() || entry.text->composition ||
        (entry.text->text.empty() && entry.sources->attachments.empty())) return;
    const auto code = new_agent == agentkit_preview::CodeAgent;
    if (code) {
      if (!service->code_available.Get()) return;
      if (!local_file_tools_available) {
        const auto workspace = workspace_id ? service->workspaces->Find(*workspace_id) : std::nullopt;
        if (!workspace || !workspace->NativeFolder()) return;
      }
    }
    const auto draft_start = entry.start.Get();
    auto start = draft_start;
    start.execution_profile = agentkit_preview::PermissionProfile(service->settings->file_access.mode);
    start.model = service->run_settings->CurrentModel(start.model);
    if (!start.model && (code || service->run_settings->HasRetiredDefault(new_agent)))
      start.model = service->run_settings->DefaultModel(new_agent);
    entry.creating = true;
    entry.error = "";
    tasks.Launch([service, entry, input = entry.text->text, group = entry.group.Get(), role = entry.assistant.Get(),
                  agent = new_agent, start = std::move(start), draft_start, open_session, selecting, route = selecting.Get(),
                  workspace = workspace_id, skills = entry.skills.Get(), report = entry.report.Get(),
                  staged = entry.sources->attachments, context = entry.sources->context]() -> Task<void> {
      kit::SendInput first{.text = input, .skills = skills};
      const auto project = ProjectFor(workspace);
      if (report && agent == agentkit_preview::PptAgent && report->ref.project == project) first.context.push_back({report->ref});
      if (const auto* ref = context ? std::get_if<kit::SharedContextRef>(&context->source.source) : nullptr;
          ref && ref->project == project && std::ranges::find(first.context, context->source) == first.context.end())
        first.context.push_back(context->source);
      for (const auto& attachment : staged) first.staged_attachments.push_back(attachment->id);
      kit::CreateSessionRequest request{
          .options = {.agent = agent, .project = project, .workspace = workspace,
                      .retention = kit::SessionRetention::Stored},
          .initial = std::move(first), .user_start = start};
      auto result = co_await service->runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(request));
      entry.creating = false;
      if (!result.Succeeded()) { entry.error = result.Error().message; co_return; }
      if (entry.text->text == input && !entry.text->composition) entry.text = TextEditingValue::FromText({});
      if (entry.skills.Get() == skills) entry.skills = std::vector<kit::SkillRef>{};
      if (entry.report.Get() == report) entry.report = std::nullopt;
      auto remaining = entry.sources.Get();
      if (remaining.context == context) remaining.context.reset();
      std::erase_if(remaining.attachments, [&](const auto& item) {
        return std::ranges::find(staged, item) != staged.end();
      });
      const bool draft_consumed = entry.text->text.empty() && !entry.text->composition &&
          remaining.attachments.empty() && !remaining.context && entry.skills->empty() && !entry.report.Get();
      entry.sources = std::move(remaining);
      if (draft_consumed && entry.assistant.Get() == role && entry.start.Get() == draft_start && entry.group.Get() == group) {
        entry.assistant = std::nullopt;
        entry.start = kit::UserRunOptions{};
        entry.group = std::nullopt;
      }
      const auto navigation = service->navigation.Get();
      if (!service->navigation_edits.empty() || navigation.last_assistant != agent) {
        EditNavigation(service, [agent](NavigationPreferences& preferences) {
          preferences.last_assistant = agent;
          return kit::AgentResult<void>::Success();
        });
      }
      const auto id = std::get<kit::SessionCreated>(result->outcome).session;
      service->composers.try_emplace(id).first->second.next = start;
      SaveComposerPreference(service, id);
      if (group) PlaceConversation(service, id, group);
      if (selecting.Get() == route) open_session(id);
    });
  };
  const auto colors = theme.colors;
  const auto nav = service->navigation.Get();
  const auto show_draft = [selected, selecting, error, showing_settings, showing_pending, navigation_open, focus_draft] {
    selecting = selecting.Get() + 1;
    selected = Selection{};
    showing_settings = false;
    showing_pending = false;
    navigation_open = false;
    focus_draft = true;
    error = "";
  };
  const auto start_draft = [show_draft, drafts, folder](std::optional<kit::WorkspaceId> scope, std::optional<std::string> group) {
    if (group) drafts.Get()->try_emplace(scope).first->second.group = std::move(group);
    folder = std::move(scope);
    show_draft();
  };
  const auto use_workspace = [start_draft, workspace_expansion](std::optional<kit::WorkspaceId> id) {
    if (id) {
      auto expansion = workspace_expansion.Get();
      expansion[*id] = true;
      workspace_expansion = std::move(expansion);
    }
    start_draft(std::move(id), {});
  };
  std::vector<View> directory;
  const auto show_worktree = [dialogs, service, open_session, refresh_pending](kit::SessionSummary item,
      std::shared_ptr<agentkit_preview::WorktreePreview> recovered) {
    const auto source = recovered ? recovered->request.from.session : item.id;
    const auto open_copy = [service, source, open_session](kit::SessionId id) {
      if (auto group = GroupFor(service->navigation.Get(), source)) PlaceConversation(service, id, *group);
      open_session(std::move(id));
    };
    agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[service, item, recovered, open_copy, refresh_pending](DialogContext context) {
      return CopyWorktreeDialog(context, service, item, recovered, open_copy, refresh_pending);
    }}, {.dismiss_on_outside_press = false, .dismiss_on_cancel = false});
  };
  const auto copy_conversation = [service, tasks, error, open_session](kit::SessionSummary item) {
    tasks.Launch([service, error, open_session, item]() -> Task<void> {
      auto boundary = co_await ForkBoundary(service->runtime, item.id);
      if (!boundary.Succeeded()) { error = boundary.Error().message; co_return; }
      kit::ForkSessionRequest request{.from = std::move(boundary).Value(),
          .options = {.agent = item.agent.id, .project = item.project, .title = item.title + " (copy)"}};
      if (item.workspace) request.workspace = kit::WorkspaceChoice{kit::WorkspaceChoice::Kind::Existing, *item.workspace};
      auto result = co_await service->runtime->Sessions().ForkAsync(kit::NewCommandId(), std::move(request));
      if (!result.Succeeded()) { error = result.Error().message; co_return; }
      if (const auto* created = std::get_if<kit::SessionCreated>(&result->outcome)) {
        if (auto group = GroupFor(service->navigation.Get(), item.id)) PlaceConversation(service, created->session, *group);
        open_session(created->session);
      } else error = "Approve the copy in the source conversation";
    });
  };
  const auto can_stop_and_delete = [](const kit::SessionSummary& item) {
    return item.active_run && item.run_state == kit::RunState::WaitingForInput && item.pending_interactions;
  };
  const auto change_metadata = [service, selected, selecting, error, can_stop_and_delete,
      changed = UseString(::app::strings::ui_delete_pending_task_changed),
      stopping = UseString(::app::strings::ui_delete_pending_task_stopping)](
          kit::SessionSummary item, kit::SessionMetadataChange change) {
    UseApplicationTaskScope().Launch([service, selected, selecting, error, item, change = std::move(change),
                                     can_stop_and_delete, changed, stopping]() -> Task<void> {
      const bool deleting = std::holds_alternative<kit::DeleteSession>(change);
      if (deleting && can_stop_and_delete(item)) {
        auto opened = co_await service->runtime->Sessions().OpenAsync(item.id);
        if (!opened.Succeeded()) { error = opened.Error().message; co_return; }
        const auto& conversation = opened.Value();
        auto current = conversation->Snapshot();
        if (!current || current->summary.metadata_revision != item.metadata_revision ||
            (current->summary.active_run && (current->summary.active_run != item.active_run ||
                (!can_stop_and_delete(current->summary) && current->summary.run_state != kit::RunState::Cancelling)))) {
          error = changed;
          co_return;
        }
        if (current->summary.active_run && current->summary.run_state != kit::RunState::Cancelling) {
          auto cancelled = co_await conversation->CancelAsync(kit::NewCommandId(), *item.active_run);
          if (!cancelled.Succeeded() && cancelled.Error().code != kit::ErrorCode::AlreadyClosed) {
            error = cancelled.Error().message;
            co_return;
          }
        }
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while ((current = conversation->Snapshot()) && current->summary.active_run == item.active_run &&
               std::chrono::steady_clock::now() < deadline) co_await Delay(30ms);
        if (!current || current->summary.metadata_revision != item.metadata_revision ||
            (current->summary.active_run && current->summary.active_run != item.active_run)) {
          error = changed;
          co_return;
        }
        if (current->summary.active_run) { error = stopping; co_return; }
      }
      const auto command = kit::NewCommandId();
      auto updated = co_await service->runtime->Sessions().UpdateMetadataAsync(command, item.id, item.metadata_revision, change);
      if (!updated.Succeeded()) { error = updated.Error().message; co_return; }
      error = "";
      if (deleting) {
        EditNavigation(service, [id = item.id](NavigationPreferences& navigation) {
          navigation.memberships.erase(id);
          return kit::AgentResult<void>::Success();
        });
        if (selected->id == item.id) { selecting = selecting.Get() + 1; selected = Selection{}; }
      }
    });
  };
  const auto transfer = [service, tasks, select_session, selected, error](kit::SessionSummary item, kit::AgentId assistant) {
    tasks.Launch([service, select_session, selected, error, item, assistant = std::move(assistant)]() -> Task<void> {
      auto session = co_await service->runtime->Sessions().OpenAsync(item.id);
      if (!session.Succeeded()) { error = session.Error().message; co_return; }
      auto receipt = co_await session.Value()->TransferAsync(kit::NewCommandId(), {assistant, item.binding_revision});
      if (!receipt.Succeeded()) { error = receipt.Error().message; co_return; }
      if (const auto* approval = std::get_if<kit::PendingApproval>(&receipt->outcome))
        select_session(approval->session, std::nullopt, approval->interaction);
      else if (selected->id != item.id) select_session(item.id, std::nullopt);
      else error = "";
    });
  };
  const auto render_session = [&](const kit::SessionSummary& item) {
    return SessionRow(item, selected->id == item.id && !showing_pending.Get(), GroupFor(nav, item.id).has_value(), open_session,
        [item, copy_conversation, show_worktree, service, dialogs, change_metadata, transfer, can_stop_and_delete] {
      std::vector<MenuEntry> entries{MenuItem(::app::strings::ui_rename_conversation, [dialogs, item, change_metadata] {
        agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[item, change_metadata](DialogContext context) {
          return NavigationNameDialog(context, ::app::strings::ui_rename_conversation, item.title,
              [item, change_metadata](std::string name) { change_metadata(item, kit::RenameSession{std::move(name)}); });
        }});
      })};
      const auto current = GroupFor(service->navigation.Get(), item.id);
      std::vector<MenuEntry> destinations{MenuItem(::app::strings::ui_ungrouped, [item, service, current] {
        PlaceConversation(service, item.id, {}, current);
      }).Checked(!current)};
      for (const auto& group : service->navigation.Get().groups) {
        destinations.emplace_back(MenuItem(group.name, [item, service, current, id = group.id] {
          PlaceConversation(service, item.id, id, current);
        })
            .Checked(current == group.id));
      }
      entries.emplace_back(MenuItem(::app::strings::ui_move_to_group, std::move(destinations)));
      const auto workspace = item.workspace ? service->workspaces->Find(*item.workspace) : std::nullopt;
      const bool native_workspace = workspace && workspace->NativeFolder().has_value();
      std::vector<MenuEntry> assistants;
      for (const auto& [label, id] : {std::pair{::app::strings::ui_general_assistant, agentkit_preview::GeneralAgent},
              {::app::strings::ui_code_assistant, agentkit_preview::CodeAgent}, {::app::strings::ui_ppt_assistant, agentkit_preview::PptAgent},
              {::app::strings::ui_design_assistant, agentkit_preview::DesignAgent}}) {
        if (id == item.agent.id || (id == agentkit_preview::CodeAgent && (!native_workspace || !service->code_available.Get()))) continue;
        assistants.emplace_back(MenuItem(label, [item, transfer, id] { transfer(item, id); }));
      }
      entries.emplace_back(MenuItem(::app::strings::ui_transfer_to_assistant, std::move(assistants)).Enabled(!item.active_run));
      if (item.project) entries.emplace_back(MenuItem(::app::strings::ui_shared_reports, [dialogs, runtime = service->runtime, project = *item.project] {
        agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[runtime, project](DialogContext dialog) {
          return agentkit_preview::SharedReportsDialog(dialog, runtime, project);
        }});
      }));
      entries.emplace_back(MenuItem(::app::strings::ui_copy_conversation, [item, copy_conversation] { copy_conversation(item); }));
      if (native_workspace && item.agent.id == agentkit_preview::CodeAgent)
        entries.emplace_back(MenuItem(::app::strings::ui_copy_to_worktree, [item, show_worktree] { show_worktree(item, {}); }));
      const bool stop_first = can_stop_and_delete(item);
      const auto title = stop_first ? ::app::strings::ui_stop_and_delete_conversation : ::app::strings::ui_delete_conversation;
      entries.emplace_back(MenuItem(title, [item, dialogs, change_metadata, stop_first, title] {
        agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[item, change_metadata, stop_first, title](DialogContext context) {
          return Column{Text(title, TextRole::Title), Text(item.title, TextRole::Label),
              Text(stop_first ? ::app::strings::ui_stop_and_delete_description : ::app::strings::ui_this_removes_the_conversation_and_its_group),
              Row{Spacer(), Button(::app::strings::ui_cancel).OnClick([context] { context.Dismiss(); }),
                  Button(stop_first ? ::app::strings::ui_stop_and_delete : ::app::strings::ui_delete).OnClick([context, item, change_metadata] {
                    change_metadata(item, kit::DeleteSession{});
                    context.Dismiss();
                  })}.With(Spacing(8.0F))}.With(Frame{.width = 400.0F}, Padding(24.0F), Spacing(14.0F));
        }});
      }).Enabled(!item.active_run || stop_first));
      return entries;
    }).Key("session-row/" + item.id.value);
  };
  const auto listing = sessions.Get();
  const auto folders = ready.Get() ? service->workspaces->Folders() : std::vector<agentkit_preview::CodeWorkspace>{};
  const auto has_folder = [&folders](const std::optional<kit::WorkspaceId>& id) {
    return id && std::ranges::find(folders, *id, &agentkit_preview::CodeWorkspace::id) != folders.end();
  };
  const auto workspace_directory = [&](const std::optional<kit::WorkspaceId>& scope) {
    const auto in_scope = [&scope, &has_folder](const kit::SessionSummary& item) {
      return scope ? item.workspace == scope : !has_folder(item.workspace);
    };
    std::vector<const ConversationGroup*> groups;
    for (const auto& group : nav.groups) {
      const auto member = [&nav, &group](const kit::SessionSummary& item) { return GroupFor(nav, item.id) == group.id; };
      const bool has_any = listing && std::ranges::any_of(listing->sessions, member);
      const bool has_local = listing && std::ranges::any_of(listing->sessions, [&](const auto& item) {
        return in_scope(item) && member(item);
      });
      if (!has_local && (has_any || scope != (has_folder(group.workspace) ? group.workspace : std::nullopt))) continue;
      groups.push_back(&group);
    }
    std::vector<View> rows;
    for (std::size_t i = 0; i < groups.size(); ++i) {
      const auto& group = *groups[i];
      std::vector<View> section{ConversationGroupRow(group,
          [service, group] {
            EditGroup(service, group.id, [collapsed = !group.collapsed](auto& stored) {
              stored.collapsed = collapsed;
              return kit::AgentResult<void>::Success();
            });
          },
          [service, group, dialogs, scope, start_draft, before = i ? std::optional{groups[i - 1]->id} : std::nullopt,
              after = i + 1 < groups.size() ? std::optional{groups[i + 1]->id} : std::nullopt] {
            return std::vector<MenuEntry>{
                MenuItem(::app::strings::ui_new_conversation_in_group, [start_draft, scope, id = group.id] { start_draft(scope, id); }),
                MenuItem(::app::strings::ui_rename_group, [service, group, dialogs] {
                  agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[service, group](DialogContext context) {
                    return NavigationNameDialog(context, ::app::strings::ui_rename_group, group.name, [service, group](std::string name) {
                      EditGroup(service, group.id, [expected = group.name, name = std::move(name)](auto& stored) {
                        if (stored.name != expected && stored.name != name)
                          return kit::AgentResult<void>::Failure({.code = kit::ErrorCode::Conflict, .message = "This group was renamed in another window"});
                        stored.name = name;
                        return kit::AgentResult<void>::Success();
                      });
                    });
                  }});
                }),
                MenuItem(::app::strings::ui_move_up, [service, id = group.id, before] { if (before) MoveGroup(service, id, *before, false); }).Enabled(before.has_value()),
                MenuItem(::app::strings::ui_move_down, [service, id = group.id, after] { if (after) MoveGroup(service, id, *after, true); }).Enabled(after.has_value()),
                MenuItem(::app::strings::ui_remove_group, [service, id = group.id] {
                  EditNavigation(service, [id](auto& data) {
                    std::erase_if(data.groups, [&](const auto& stored) { return stored.id == id; });
                    std::erase_if(data.memberships, [&](const auto& item) { return item.second == id; });
                    return kit::AgentResult<void>::Success();
                  });
                }),
            };
          }).Key("category/" + group.id)};
      if (!group.collapsed && listing) {
        for (const auto& item : listing->sessions) {
          if (in_scope(item) && GroupFor(nav, item.id) == group.id) section.push_back(render_session(item));
        }
      }
      rows.push_back(Column(std::move(section)).With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key(group.id));
    }
    if (listing) for (const auto& item : listing->sessions) {
      if (in_scope(item) && !GroupFor(nav, item.id)) rows.push_back(render_session(item));
    }
    return rows;
  };
  if (listing) {
    if (listing->next) directory.push_back(Button(::app::strings::ui_load_more_conversations).OnClick([service, tasks, sessions, listing, loading_sessions, error] {
      if (loading_sessions.Get()) return;
      loading_sessions = true;
      tasks.Launch([service, sessions, listing, loading_sessions, error]() -> Task<void> {
        auto next = co_await service->runtime->Sessions().ListAsync({}, listing->next);
        const bool expired = !next.Succeeded() && next.Error().code == kit::ErrorCode::CursorExpired;
        if (expired && sessions.Get() == listing) next = co_await service->runtime->Sessions().ListAsync({}, {});
        loading_sessions = false;
        if (sessions.Get() != listing) co_return;
        if (!next.Succeeded()) { error = next.Error().message; co_return; }
        if (expired) { sessions = std::make_shared<const kit::SessionPage>(std::move(next).Value()); co_return; }
        auto merged = std::make_shared<kit::SessionPage>(*listing);
        merged->sessions.insert(merged->sessions.end(), next->sessions.begin(), next->sessions.end());
        merged->next = next->next;
        sessions = std::move(merged);
      });
    }).With(Enabled(!loading_sessions.Get())));
  }
  for (const auto& pending : pending_copies.Get()) {
    const auto label = pending->comparison ? "Review candidate checkout \xc2\xb7 " + pending->request.options.title :
        std::string(pending->cleanup_started ? "Finish cleanup \xc2\xb7 " : "Resume copy \xc2\xb7 ") + pending->branch;
    directory.push_back(Button(label)
        .OnClick([show_worktree, pending] { show_worktree({}, pending); }));
  }
  const auto choosing_folder = UseState(false);
  const bool can_open_folder = ready.Get() && CanPickPreviewFolder(picker);
  const auto pick_workspace = PickPreviewFolder(service, picker, tasks, choosing_folder, error, use_workspace);
  const auto open_pending = [showing_settings, showing_pending, selecting, error, navigation_open] {
    showing_pending = showing_settings.Get() || !showing_pending.Get();
    showing_settings = false;
    selecting = selecting.Get() + 1;
    navigation_open = false;
    error = "";
  };
  const auto section_font = Font::FromFamily(theme.typography.family, theme.typography.body_small).WithWeight(FontWeight::Medium);
  const auto section_label = [colors, section_font](StringVariant label) {
    return Text(std::move(label)).Style({section_font, colors.on_surface_variant})
        .With(Padding(EdgeInsets{.left = 8.0F}));
  };
  const auto active_snapshot = selected->conversation ? selected->conversation->Snapshot() : nullptr;
  const auto watch_session = selected->conversation;
  const auto watch_workspace = active_snapshot ? active_snapshot->summary.workspace : std::optional<kit::WorkspaceId>{};
  Lifecycle([service, tasks, watch_session, watch_workspace] {
    std::optional<TaskHandle> watch;
    if (watch_session && watch_workspace) {
      auto folder = service->workspaces->Find(*watch_workspace);
      if (folder && !folder->root.empty())
        watch = tasks.Launch(agentkit_preview::WatchWorkspaceSources(service->runtime, watch_session, std::move(*folder)));
    }
    return [watch] { if (watch) watch->Cancel(); };
  }, watch_session, watch_workspace);
  const auto heading_snapshot = selected->conversation && !showing_pending.Get() && comparison->showing && comparison->origin.conversation
      ? comparison->origin.conversation->Snapshot() : active_snapshot;
  const auto current_folder = heading_snapshot ? heading_snapshot->summary.workspace : workspace_id;
  const auto folder_name = agentkit_preview::WorkspaceDisplayName;
  const auto new_group = [dialogs, service, current_folder, folder_name, workspace_expansion] {
    const auto workspace = current_folder ? service->workspaces->Find(*current_folder) : std::nullopt;
    const auto scope = workspace ? current_folder : std::nullopt;
    const auto title = workspace ? StringVariant::Format(::app::strings::ui_new_group_in_0, folder_name(*workspace)) : StringVariant{::app::strings::ui_new_standalone_group};
    agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[service, scope, title, workspace_expansion](DialogContext context) {
      return NavigationNameDialog(context, title, {}, [service, scope, workspace_expansion](std::string name) {
        if (scope) {
          auto expansion = workspace_expansion.Get();
          expansion[*scope] = true;
          workspace_expansion = std::move(expansion);
        }
        EditNavigation(service, [group = ConversationGroup{kit::NewCommandId().value, std::move(name), false, scope}](auto& stored) {
          if (std::ranges::find(stored.groups, group.id, &ConversationGroup::id) == stored.groups.end()) stored.groups.push_back(group);
          return kit::AgentResult<void>::Success();
        });
      });
    }});
  };
  const auto apply_appearance = [service, tasks, toast](agentkit_preview::PreviewAppearance next) {
    auto updated = service->settings.Get();
    if (updated.appearance == next) return;
    updated.appearance = next;
    service->settings = updated;
    if (!service->settings_file) return;
    tasks.Launch([file = *service->settings_file, updated = std::move(updated), toast]() mutable -> Task<void> {
      auto saved = co_await agentkit_preview::SavePreviewSettings(file, std::move(updated));
      if (!saved.Succeeded()) toast.Show(saved.Error().message);
    });
  };
  const auto compact_action_icon = [&](ImageResource icon, StringResource tip, std::function<void()> on_click,
                                       bool enabled, std::string key) {
    auto st = agentkit_preview::PreviewChromeIconStyle(theme);
    st.icon_size = 14.0F;
    st.minimum_interactive_size = st.state_layer_size = 26.0F;
    st.normal.corner_radii = CornerRadii{6.0F};
    return ProvideEnvironment(st, IconButton(icon, tip).OnClick(std::move(on_click))
        .With(Enabled(enabled), Tooltip(tip)).Key(std::move(key)));
  };
  std::vector<View> ws_header_actions{
      section_label(::app::strings::ui_workspaces).With(Grow()),
      compact_action_icon(::app::images::folder, ::app::strings::ui_open_folder,
          pick_workspace, can_open_folder && !choosing_folder.Get(), "open-folder"),
#ifdef _WIN32
      compact_action_icon(::app::images::terminal, ::app::strings::ui_open_ssh_workspace,
          [dialogs, service, use_workspace] {
            agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{
                [service, use_workspace, aliases = agentkit_preview::SshHostAliases()](DialogContext context) {
                  return OpenSshWorkspaceDialog(context, service->workspaces, aliases, use_workspace);
                }}, {.dismiss_on_outside_press = false, .dismiss_on_cancel = false});
          }, ready.Get(), "open-ssh-workspace"),
#endif
      compact_action_icon(::app::images::add, ::app::strings::ui_new_group, new_group, ready.Get(), "new-group"),
  };
  std::vector<View> sections;
  {
    std::vector<View> items{
        Row(std::move(ws_header_actions)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
    };
    for (const auto& entry : folders) {
      auto title = folder_name(entry);
      auto tooltip = title;
      if (const auto root = entry.NativeFolder()) {
        tooltip = root->Path();
        if (std::ranges::count_if(folders, [&](const auto& folder) { return folder_name(folder) == title; }) > 1) {
          const auto parent = entry.root.parent_path().filename().u8string();
          if (!parent.empty()) title += " \xc2\xb7 " + std::string(parent.begin(), parent.end());
        }
      }
      const auto expanded = workspace_expansion->find(entry.id);
      auto children = workspace_directory(entry.id);
      const bool open = expanded == workspace_expansion->end() ? entry.id == current_folder || !children.empty() : expanded->second;
      const auto toggle = [workspace_expansion, id = entry.id, open] {
        auto expansion = workspace_expansion.Get();
        expansion[id] = !open;
        workspace_expansion = std::move(expansion);
      };
      const auto create = [use_workspace, id = entry.id] { use_workspace(id); };
      const auto new_label = StringVariant::Format(::app::strings::ui_new_conversation_in_0, title);
      auto folder_row = NavigationAction(std::move(title), open ? NavigationSymbol::Down : NavigationSymbol::Right,
          toggle, true, false, {}, open, 32.0F)
          .With(Tooltip(std::move(tooltip))).Key("workspace/" + entry.id.value);
      auto add = agentkit_preview::PreviewChromeAction(::app::images::add, new_label, create, theme)
          .Key("workspace-new/" + entry.id.value);
      std::vector<View> branch{NavigationRowWithAction(std::move(folder_row), std::move(add))};
      if (open && !children.empty()) branch.push_back(Row{
          Divider(Axis::Vertical),
          Column(std::move(children)).With(Grow(), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      }.With(Padding(EdgeInsets{.left = 13.0F}), Spacing(7.0F), CrossAlign(CrossAxisAlignment::Stretch)));
      items.push_back(Column(std::move(branch)).With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch))
          .Key("workspace-tree/" + entry.id.value));
    }
    sections.push_back(Column(std::move(items)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)));
  }
  sections.push_back(section_label(::app::strings::ui_standalone));
  sections.push_back(Column(workspace_directory(std::nullopt)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)));
  if (!directory.empty()) sections.push_back(Column(std::move(directory)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)));
  const auto settings_available = ready.Get() && service->settings_file.has_value();
  const auto show_settings = [showing_settings, selecting, navigation_open] {
    selecting = selecting.Get() + 1;
    navigation_open = false;
    showing_settings = true;
  };
#ifdef _WIN32
  const auto open_ssh_workspace = [dialogs, service, use_workspace] {
    agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{
        [service, use_workspace, aliases = agentkit_preview::SshHostAliases()](DialogContext context) {
          return OpenSshWorkspaceDialog(context, service->workspaces, aliases, use_workspace);
        }}, {.dismiss_on_outside_press = false, .dismiss_on_cancel = false});
  };
#endif
  // Elevated primary New Conversation CTA card + compact Pending entry
  const bool new_conv_active = !selected->conversation && !showing_pending.Get() && !showing_settings.Get();
  auto new_conv_cta = Row{
      Image(::app::images::new_conversation).Tint(new_conv_active ? colors.on_primary_container : colors.primary)
          .With(Frame{.width = 15.0F, .height = 15.0F}),
      Text(::app::strings::ui_new_conversation)
          .Style({Font::System(13.0F).WithWeight(FontWeight::Medium),
                  new_conv_active ? colors.on_primary_container : colors.on_surface})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
      Text("Ctrl N", TextRole::Label)
          .Style({Font::Monospace(10.5F), colors.on_surface_variant}),
  }.OnClick([start_draft] { start_draft(std::nullopt, {}); })
      .With(Frame{.min_height = 36.0F}, Padding(EdgeInsets::Symmetric(11.0F, 6.0F)), Spacing(8.0F),
          CornerRadius(11.0F), Background(new_conv_active ? colors.primary_container : colors.surface),
          Border{agentkit_preview::PreviewHairline(colors), 1.0F},
          CrossAlign(CrossAxisAlignment::Center), agentkit_preview::PreviewRowIndication(theme, 11.0F),
          PointerCursor(PointerCursorKind::Hand),
          Semantics{.role = SemanticRole::Button, .label = ::app::strings::ui_new_conversation})
      .Key("new-conversation");

  std::vector<View> sidebar_top;
  if (!custom_preview_chrome) sidebar_top.push_back(PreviewWordmark(colors));
  sidebar_top.push_back(std::move(new_conv_cta));
  sidebar_top.push_back(NavigationAction(::app::strings::ui_pending, NavigationSymbol::Inbox, open_pending,
      ready.Get(), showing_pending.Get(), pending_count.Get()).Key("pending-navigation"));

  std::vector<View> sidebar_items{
      Column(std::move(sidebar_top))
          .With(Padding(EdgeInsets{.top = 6.0F, .right = 10.0F, .bottom = 6.0F, .left = 10.0F}),
              Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      ScrollView(Column(std::move(sections))
              .With(Padding(EdgeInsets{.top = 8.0F, .right = 10.0F, .bottom = 12.0F, .left = 10.0F}),
                  Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)))
          .Key("session-directory").With(Grow()),
  };
  if (settings_available) {
    const bool currently_dark = theme.brightness == ThemeBrightness::Dark;
    auto quick_theme_btn = agentkit_preview::PreviewChromeAction(
        ::app::images::sun_moon, ::app::strings::ui_quick_toggle_theme,
        [apply_appearance, currently_dark] {
          apply_appearance(currently_dark
              ? agentkit_preview::PreviewAppearance::Light
              : agentkit_preview::PreviewAppearance::Dark);
        }, theme).Key("quick-toggle-theme");
    sidebar_items.push_back(Row{
        NavigationAction(::app::strings::ui_settings, NavigationSymbol::Settings, show_settings, true, showing_settings.Get())
            .With(Grow()).Key("open-settings"),
        std::move(quick_theme_btn),
    }.With(Padding(EdgeInsets{.top = 4.0F, .right = 8.0F, .bottom = 8.0F, .left = 10.0F}),
        Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)));
  }
  auto sidebar = Column(std::move(sidebar_items)).With(
      CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low)).Key("workbench-navigation");

  View main;
  if (showing_pending.Get() && ready.Get()) {
    main = PendingRequests(service->runtime, pending_page, pending_error.Get(), [pending_retry] {
      pending_retry = pending_retry.Get() + 1;
    }, [select_session](kit::PendingInteraction item) {
      select_session(std::move(item.session.id), std::nullopt, item.interaction.id);
    });
    if (!error.Get().empty()) main = Column{std::move(main).With(Grow()), Text(error.Get(), TextRole::Label)}.With(Grow());
  } else if (selected->conversation) {
    const auto render_conversation = [&](const Selection& selection, const std::shared_ptr<const kit::SessionSnapshot>& snapshot) {
      const auto agent = snapshot ? snapshot->summary.agent.id : kit::AgentId{};
      const auto& composer = service->composers.try_emplace(selection.id).first->second;
      const bool returning = comparison->origin.conversation && comparison->review && comparison->branch == selection.id;
      std::vector<View> actions;
      std::optional<View> back_to_comparison;
      if (returning || (snapshot && snapshot->summary.project)) {
        const auto show_comparison = [comparison, selection, returning] {
          auto route = comparison.Get();
          if (!returning) {
            if (route.origin.id != selection.id) route = ComparisonNavigation{};
            route.origin = selection;
          }
          route.showing = true;
          comparison = std::move(route);
        };
        if (returning) {
          back_to_comparison = agentkit_preview::PreviewBackAction(::app::strings::ui_back_to_comparison, show_comparison, theme)
              .Key("comparison-return");
        } else {
          actions.push_back(IconButton(::app::images::compare, ::app::strings::ui_compare_alternatives).OnClick(show_comparison)
              .With(comparison_entry, Tooltip(::app::strings::ui_comparison_explainer)).Key("comparison-entry"));
        }
      }
      kit::AgentChatOptions options{
          .composer = {
              .draft = composer.text,
              .sources = composer.sources,
              .recovered_references = composer.recovered,
              .skills = composer.skills,
              .run_controls = kit::AgentChatRunControls{composer.next,
                  [service, dialogs, goal_session, next = composer.next, skills = composer.skills,
                   error = composer.preference_error, sources = composer.sources](
                      const kit::SessionSummary& summary, std::optional<kit::RunStartBinding> current) {
                    std::vector<View> actions;
                    auto caps = service->run_settings->Capabilities(next->model, summary.agent.id);
                    if (current) {
                      const auto active = service->run_settings->Capabilities(current->model, summary.agent.id);
                      caps.image_input |= active.image_input;
                      caps.file_input |= active.file_input;
                    }
                    auto save_preference = [service, id = summary.id] { SaveComposerPreference(service, id); };
                    std::vector<MenuEntry> add_items{
                        MenuItem(::app::images::goal, ::app::strings::ui_goal, [goal_session, id = summary.id] { goal_session = id; })};
                    if (summary.project) add_items.push_back(ProjectContextAction(dialogs, service->runtime, *summary.project, sources));
                    if (auto add = PreviewComposerAddAction(service, summary.agent.id, next, sources, caps, save_preference, std::move(add_items)))
                      actions.push_back(std::move(*add));
                    if (summary.agent.id == agentkit_preview::GeneralAgent || (service->imported_skills && service->imported_skills->HasEnabled()))
                      actions.push_back(agentkit_preview::SkillPicker(service->runtime, {summary.id}, skills));
                    auto controls = agentkit_preview::RunSettingsControls(service->run_settings, next, summary.agent.id,
                        std::move(save_preference), Flow(std::move(actions)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
                        AddModelAction(service), service->settings->file_access.mode);
                    if (error.Get().empty()) return controls;
                    return View(Column{std::move(controls), Text(error.Get(), TextRole::Label)}.With(Spacing(4.0F)));
                  },
                  [settings = service->run_settings, resources](const kit::RunStartBinding& binding) { return settings->Describe(binding, *resources); }},
          },
          .navigation = {.review_request = selection.review, .interaction_request = selection.interaction},
          .labels = {.agent = [resources](const kit::AgentRef& ref) { return resources->GetString(PreviewAgentLabel(ref)); }}};
      {
        auto caps = service->run_settings->Capabilities(composer.next->model, agent);
        if (snapshot && snapshot->summary.active_run) {
          const auto active = std::ranges::find(snapshot->runs, *snapshot->summary.active_run, &kit::RunSnapshot::id);
          if (active != snapshot->runs.end()) {
            const auto running = service->run_settings->Capabilities(active->model, agent);
            caps.image_input |= running.image_input;
            caps.file_input |= running.file_input;
          }
        }
        options.composer.attachment_import = PreviewComposerAttachmentImport(service, agent, composer.next, composer.sources, caps,
            [service, id = selection.id] { SaveComposerPreference(service, id); },
            resources->GetString(::app::strings::ui_attachment_model_required));
      }
      options.renderers.block = [service, select_session, owner = selection.id](const kit::Message& message, const kit::ContentBlock& block,
          std::shared_ptr<kit::Conversation> conversation) -> std::optional<View> {
        if (const auto* custom = std::get_if<kit::CustomBlock>(&block.body);
            custom && custom->type == agentkit_preview::CollaborationDispatchContent)
          return agentkit_preview::CollaborationDispatchCard(*custom, service->runtime, owner);
        if (const auto* custom = std::get_if<kit::CustomBlock>(&block.body);
            custom && custom->type == agentkit_preview::RunPlanContent && message.run) {
          return agentkit_preview::RunPlanCard(*message.run, custom->data, std::move(conversation), service->runtime,
              [select_session](kit::SessionId owner, kit::InteractionId request) {
                select_session(std::move(owner), std::nullopt, std::move(request));
              });
        }
        return RenderPreviewBlock(*service, message, block, std::move(conversation));
      };
      options.labels.review_attachment = agentkit_preview::CodeReviewAttachmentLabel;
      options.labels.tool = [resources](const kit::ToolRef& tool) -> std::string {
        using namespace agentkit_preview;
        if (tool.id == CollaborationActivity) return resources->GetString(::app::strings::ui_collaboration_activity);
        if (tool.id == ReadCodeFiles || tool.id == ReadWorkspaceFiles) return resources->GetString(::app::strings::ui_activity_read_files);
        if (tool.id == ListWorkspaceFiles) return resources->GetString(::app::strings::ui_activity_list_files);
        if (tool.id == SearchWorkspaceFiles) return resources->GetString(::app::strings::ui_activity_search_files);
        if (tool.id == LookupWorkspaceIndex) return resources->GetString(::app::strings::ui_activity_lookup_index);
        if (tool.id == SaveUserMemory) return resources->GetString(::app::strings::ui_activity_save_memory);
        if (tool.id == DeleteUserMemory) return resources->GetString(::app::strings::ui_activity_delete_memory);
        if (tool.id == PublishReportDocument) return resources->GetString(::app::strings::ui_activity_publish_report);
        if (tool.id == CreateWordDocument) return resources->GetString(::app::strings::ui_activity_create_word);
        if (tool.id == CreateExcelWorkbook) return resources->GetString(::app::strings::ui_activity_create_excel);
        if (const auto label = LocalFileToolLabel(tool.id)) return resources->GetString(*label);
        if (const auto label = agentkit_preview::HostToolLabel(tool.id)) return resources->GetString(*label);
#ifdef _WIN32
        if (const auto label = agentkit_preview::SshWorkspaceToolLabel(tool.id)) return resources->GetString(*label);
#endif
        if (IsCodePatchTool(tool.id)) return resources->GetString(::app::strings::ui_activity_apply_changes);
        if (tool.id == RunCodeTests || tool.id == RunWorkspaceTests) return resources->GetString(::app::strings::ui_activity_workspace_tests);
        return {};
      };
      agentkit_preview::ConfigurePreviewArtifactReview(options, service->runtime, presentation_pages, open_presentation, service->workspaces);
      std::function<void(kit::AgentChatReviewRequest)> open_review;
      if (application.SupportsMultipleWindows()) {
        open_review = [application, runtime = service->runtime, conversation = selection.conversation,
            agent, presentation_pages, draft_sources = composer.sources](kit::AgentChatReviewRequest request) {
          agentkit_preview::PresentationReviewPages initial_pages;
          const auto key = std::pair{request.artifact.id, request.artifact.version};
          const auto& positions = presentation_pages.Get();
          if (auto page = positions.find(key); page != positions.end()) initial_pages.emplace(key, page->second);
          OpenPreviewArtifactReview(application, conversation, runtime, agent, std::move(request), std::move(initial_pages), draft_sources);
        };
      }
      std::string location;
      if (snapshot && snapshot->summary.workspace) {
        const auto folder = service->workspaces->Find(*snapshot->summary.workspace);
        location = folder ? folder_name(*folder) : UseString(::app::strings::ui_workspace_unavailable);
      }
      if (const auto group = GroupFor(nav, selection.id)) {
        const auto found = std::ranges::find(nav.groups, *group, &ConversationGroup::id);
        if (found != nav.groups.end()) {
          if (!location.empty()) location += " · ";
          location += found->name;
        }
      }
      if (open_review) {
        open_review = [open = std::move(open_review), review_window_error](kit::AgentChatReviewRequest review) {
          try {
            open(std::move(review));
            review_window_error = "";
          } catch (const std::exception& failure) {
            review_window_error = failure.what();
          }
        };
      }
      auto review_header = agentkit_preview::PreviewArtifactHeader(theme, std::move(open_review), review_window_error);
      auto chrome = std::make_shared<const agentkit_preview::ChatHeader>(
          [actions = std::move(actions), snapshot, location = std::move(location), conversation_action_style,
           back_to_comparison = std::move(back_to_comparison)](
              const kit::AgentChatPage& page, std::optional<View> workspace_actions) -> std::optional<View> {
            if (!snapshot || !std::holds_alternative<std::monostate>(page)) return {};
            const auto viewport = UseViewportClass();
            const auto compact = viewport == ViewportClass::Compact;
            const auto colors = UseTheme().colors;
            const float gutter = compact ? 14.0F : viewport == ViewportClass::Medium ? 21.0F : 36.0F;
            auto title = Text(snapshot->summary.title, TextRole::Title)
                .Style({Font::System(17.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                .LineLimit(1).Overflow(TextOverflow::Ellipsis).Key("agent-chat-title");
            auto buttons = actions;
            if (workspace_actions) buttons.insert(buttons.begin(), std::move(*workspace_actions));
            auto controls = ProvideEnvironment(conversation_action_style,
                Row(std::move(buttons)).With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)))
                .Key("agent-chat-header-actions");
            std::vector<View> row;
            if (back_to_comparison) row.push_back(*back_to_comparison);
            if (!location.empty()) {
              row.push_back(Row{
                  NavigationIcon(NavigationSymbol::Folder, colors.on_surface_variant),
                  Text(location).Style({Font::System(12.0F), colors.on_surface_variant})
                      .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Frame{.max_width = compact ? 72.0F : 152.0F}),
                  NavigationIcon(NavigationSymbol::Right, colors.on_surface_variant),
              }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center), Tooltip(location)).Key("conversation-location"));
            }
            row.push_back(std::move(title).With(Grow()));
            row.push_back(std::move(controls));
            auto heading = Row(std::move(row)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
            return Column{std::move(heading).Key("agent-chat-heading")}
                .With(Padding(EdgeInsets{.top = 10.0F, .right = gutter, .left = gutter}),
                    CrossAlign(CrossAxisAlignment::Stretch));
          });
      auto code_workspace = snapshot && snapshot->summary.workspace ? service->workspaces->Find(*snapshot->summary.workspace) : std::nullopt;
      std::shared_ptr<const agentkit_preview::DesignCodeHandoff> design_code_handoff;
      if (agent == agentkit_preview::DesignAgent) {
        auto handoff = std::make_shared<agentkit_preview::DesignCodeHandoff>();
        handoff->list_workspaces = [service, folder_name]() {
          std::vector<agentkit_preview::DesignCodeWorkspaceOption> out;
          for (const auto& entry : service->workspaces->Folders()) {
            const auto native = entry.NativeFolder();
            if (!native && !entry.ssh) continue;
            out.push_back({entry.id, folder_name(entry), native ? native->Path() : entry.ssh->root});
          }
          return out;
        };
        handoff->code_available = [service]() { return service->code_available.Get(); };
#ifndef __EMSCRIPTEN__
        if (picker && picker->CanOpenDirectories(true)) {
          handoff->open_workspace_folder = [service, picker, folder_name]()
              -> kit::Async<std::optional<agentkit_preview::DesignCodeWorkspaceOption>> {
            using Result = kit::AgentResult<std::optional<agentkit_preview::DesignCodeWorkspaceOption>>;
            auto picked = co_await picker->OpenDirectoryAsync(true);
            if (!picked) co_return Result::Success(std::nullopt);
            auto path = picked->AsFile();
            if (!path) co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument,
                .message = "Choose a local folder for code tools."});
            auto added = co_await service->workspaces->AddAsync(*path, std::move(picked));
            if (!added.Succeeded()) co_return Result::Failure(added.Error());
            const auto ws = service->workspaces->Find(added.Value());
            co_return Result::Success(agentkit_preview::DesignCodeWorkspaceOption{
                added.Value(), ws ? folder_name(*ws) : path->Name(), path->Path()});
          };
        }
#endif
        handoff->start_code_session = [service, open_session](const agentkit_preview::DesignBoard& board,
            agentkit_preview::DesignToCodeRequest request) -> kit::Async<kit::SessionId> {
          using Result = kit::AgentResult<kit::SessionId>;
          if (!service->code_available.Get()) {
            co_return Result::Failure({.code = kit::ErrorCode::Unsupported,
                .message = "Configure a model for the code assistant first."});
          }
          kit::UserRunOptions start{};
          start.execution_profile = agentkit_preview::PermissionProfile(service->settings->file_access.mode);
          start.model = service->run_settings->DefaultModel(agentkit_preview::CodeAgent);
          if (!start.model) start.model = service->run_settings->DefaultModel(agentkit_preview::GeneralAgent);
          kit::SendInput initial{.text = agentkit_preview::BuildDesignToCodePrompt(board, request)};
          const auto project = ProjectFor(request.workspace);
          kit::CreateSessionRequest create_req{
              .options = {.agent = agentkit_preview::CodeAgent, .project = project,
                          .workspace = request.workspace, .retention = kit::SessionRetention::Stored},
              .initial = std::move(initial), .user_start = start};
          auto created = co_await service->runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(create_req));
          if (!created.Succeeded()) co_return Result::Failure(created.Error());
          const auto id = std::get<kit::SessionCreated>(created->outcome).session;
          service->composers.try_emplace(id).first->second.next = start;
          SaveComposerPreference(service, id);
          open_session(id);
          co_return Result::Success(id);
        };
        design_code_handoff = std::move(handoff);
      }
      auto chat = PreviewConversation(agent, selection.conversation, service->runtime, std::move(options),
          std::move(code_workspace), service->workspace_evidence, std::move(review_header),
          std::move(design_code_handoff));
      const auto run = snapshot && snapshot->summary.active_run ? snapshot->summary.run_state : std::nullopt;
      auto chat_layout = preview_chat_layout;
      chat_layout.inline_tool_updates = {agentkit_preview::UpdateRunPlan};
      return agentkit_preview::SessionWorkspace(selection.conversation,
          ProvideEnvironment(std::move(chat_layout),
              ProvideEnvironment(agentkit_preview::ChatChrome{std::move(chrome)}, std::move(chat))),
          service->runtime, run,
          goal_session.Get() == selection.id, [goal_session] { goal_session = kit::SessionId{}; },
          [select_session](kit::PendingApproval approval) {
            select_session(std::move(approval.session), std::nullopt, std::move(approval.interaction));
          }).Key(selection.id.value);
    };
    const bool comparing = comparison->showing && comparison->origin.conversation;
    const bool returning = comparison->origin.conversation && comparison->review && comparison->branch == selected->id;
    const bool retain_origin = (comparing || returning) && comparison->origin.id != selected->id;
    auto origin = retain_origin ? render_conversation(comparison->origin, comparison->origin.conversation->Snapshot())
                                : render_conversation(selected.Get(), active_snapshot);
    View comparison_page = Spacer();
    if (comparing) {
      comparison_page = agentkit_preview::ComparisonWorkspace(service->runtime, comparison->origin.conversation, comparison->review,
          {service->worktrees, service->workspaces, *service->workspace_evidence, preview_user, service->code_available.Get(), refresh_pending},
          [comparison](std::optional<kit::ForkReviewId> id) {
            auto route = comparison.Get();
            route.review = std::move(id);
            route.branch.reset();
            comparison = std::move(route);
          },
          [comparison, selected, selecting, select_session, focus_comparison_entry] {
            auto route = comparison.Get();
            if (selected->id != route.origin.id) {
              select_session(route.origin.id, std::nullopt, std::nullopt, true);
              return;
            }
            selecting = selecting.Get() + 1;
            route.showing = false;
            comparison = std::move(route);
            focus_comparison_entry = true;
          },
          [comparison, open_session](kit::SessionId branch) {
            auto route = comparison.Get();
            route.branch = branch;
            comparison = std::move(route);
            open_session(std::move(branch));
          },
          open_session).Key("comparison/" + comparison->origin.id.value);
    }
    const bool showing_branch = retain_origin && !comparing;
    auto branch = showing_branch ? render_conversation(selected.Get(), active_snapshot) : View(Spacer());
    main = IndexedPages({std::move(origin), std::move(comparison_page), std::move(branch)},
        comparing ? 1U : showing_branch ? 2U : 0U).With(Grow());
    if (!error.Get().empty())
      main = Column{std::move(main).With(Grow()), Text(error.Get(), TextRole::Label).With(Padding(10.0F))}.With(Grow());
  } else {
    const bool code = new_agent == agentkit_preview::CodeAgent;
    const auto native_workspace = workspace ? workspace->NativeFolder() : std::nullopt;
    std::string status = draft_error->empty() ? error.Get() : draft_error.Get();
    if (code && status.empty()) {
      if (!service->code_available.Get()) status = UseString(::app::strings::ui_add_a_model_to_use_the_code);
      else if (!local_file_tools_available && !workspace) status = UseString(::app::strings::ui_open_a_local_folder_to_start);
      else if (!local_file_tools_available && !native_workspace) status = UseString(::app::strings::ui_code_changes_and_tests_require_a_desktop);
    }
    const std::array assistants{::app::strings::ui_general, ::app::strings::ui_ppt, ::app::strings::ui_code, ::app::strings::ui_design};
    const auto chosen_group = draft_group.Get();
    const auto group = chosen_group ? std::ranges::find(nav.groups, *chosen_group, &ConversationGroup::id) : nav.groups.end();
    const auto workspace_path = native_workspace ? native_workspace->Path() : workspace && workspace->ssh
        ? agentkit_preview::WorkspaceDisplayName(*workspace) : std::string{};
    const auto choose_assistant = [assistants, assistant, new_agent, new_start, new_skills, focus_draft] {
      std::vector<MenuEntry> choices;
      for (std::size_t index = 0; index < assistants.size(); ++index) {
        const auto agent = draft_assistants[index];
        choices.emplace_back(MenuItem(assistants[index], [assistant, new_agent, new_start, new_skills, focus_draft, agent] {
          focus_draft = true;
          if (new_agent == agent) return;
          assistant = agent;
          auto start = new_start.Get();
          start.model.reset();
          new_start = std::move(start);
          new_skills = std::vector<kit::SkillRef>{};
        }).Checked(new_agent == agent));
      }
      return choices;
    };
    std::vector<View> selectors{
        DraftChoice(NavigationSymbol::Chat, ::app::strings::ui_assistant, UseString(assistants[assistant_index]),
            {}, "draft-assistant", choose_assistant, ready.Get()),
        DraftChoice(NavigationSymbol::Folder, ::app::strings::ui_workspace, workspace ? folder_name(*workspace) :
            UseString(workspace_id ? ::app::strings::ui_workspace_unavailable : ::app::strings::ui_no_workspace),
            workspace_path, "draft-workspace", [use_workspace, workspace_id, folders, folder_name] {
              std::vector<MenuEntry> choices{MenuItem(::app::strings::ui_no_workspace, [use_workspace, workspace_id] {
                if (workspace_id) use_workspace(std::nullopt);
              }).Checked(!workspace_id)};
              for (const auto& entry : folders) {
                const auto path = entry.NativeFolder();
                choices.emplace_back(MenuItem(path ? path->Path() : folder_name(entry), [use_workspace, workspace_id, id = entry.id] {
                  if (workspace_id != id) use_workspace(id);
                }).Checked(workspace_id == entry.id));
              }
              return choices;
            }, ready.Get()),
        DraftChoice(NavigationSymbol::Layers, ::app::strings::ui_group, group == nav.groups.end() ? UseString(::app::strings::ui_ungrouped) : group->name, {}, "draft-group", [draft_group, service] {
          std::vector<MenuEntry> choices{MenuItem(::app::strings::ui_ungrouped, [draft_group] { draft_group = std::nullopt; }).Checked(!draft_group.Get())};
          for (const auto& entry : service->navigation.Get().groups)
            choices.emplace_back(MenuItem(entry.name, [draft_group, id = entry.id] { draft_group = id; })
                .Checked(draft_group.Get() == entry.id));
          return choices;
        }, ready.Get()),
    };
    std::vector<View> compose;
    std::optional<View> folder_report;
    std::optional<View> controls;
    if (ready.Get()) {
      std::optional<View> draft_action;
      std::vector<MenuEntry> add_items;
      add_items.push_back(ProjectContextAction(dialogs, service->runtime, ProjectFor(workspace_id), new_sources));
      const auto item = new_sources->context;
      if (const auto* ref = item ? std::get_if<kit::SharedContextRef>(&item->source.source) : nullptr;
          ref && ref->project == ProjectFor(workspace_id)) {
        compose.push_back(Row{Text(item->text, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
            Button(::app::strings::ui_remove_project_reference).OnClick([new_sources] {
              auto next = new_sources.Get();
              next.context.reset();
              new_sources = std::move(next);
            })}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)).Key("draft-project-context"));
      }
      if (new_agent == agentkit_preview::GeneralAgent || (service->imported_skills && service->imported_skills->HasEnabled())) {
        kit::SkillCatalogQuery query{new_agent, ProjectFor(workspace_id), workspace_id};
        draft_action = agentkit_preview::SkillPicker(service->runtime, std::move(query), new_skills);
      }
      if (new_agent == agentkit_preview::PptAgent) {
        const auto project = ProjectFor(workspace_id);
        if (const auto report = new_report.Get(); report && report->ref.project == project) {
          auto report_style = UseEnvironment<ButtonStyle>();
          report_style.normal.background = Color::Transparent();
          report_style.label_style = {Font::System(12.0F), colors.on_surface_variant};
          report_style.padding = EdgeInsets::Symmetric(7.0F, 4.0F);
          report_style.minimum_height = 32.0F;
          compose.push_back(Row{Text(report->name, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
              ProvideEnvironment(report_style, Button(::app::strings::ui_remove_report).OnClick([new_report] { new_report = std::nullopt; }))}
              .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
                    Background(colors.surface_container_high), CornerRadius(6.0F)));
        } else {
          folder_report = BrowserDraftReport(service, project, workspace, native_workspace, new_report);
          if (picker && picker->CanOpenFiles()) {
            add_items.emplace_back(MenuItem(::app::images::slides, ::app::strings::ui_add_report,
                [tasks, picker, runtime = service->runtime, project, new_report, importing_draft_report, draft_error] {
                  tasks.Launch(agentkit_preview::PickPresentationReport(picker, runtime, project,
                      [new_report](agentkit_preview::ImportedPresentationReport report) { new_report = std::move(report); },
                      importing_draft_report, draft_error));
                }).Enabled(!importing_draft_report.Get()));
          }
        }
      }
      if (!new_sources->attachments.empty()) compose.push_back(kit::AgentChatAttachmentChips(new_sources));
      const auto caps = service->run_settings->Capabilities(new_start->model, new_agent);
      if (auto add = PreviewComposerAddAction(service, new_agent, new_start, new_sources, caps, {}, std::move(add_items))) {
        if (draft_action) draft_action = Flow{std::move(*add), std::move(*draft_action)}
            .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
        else draft_action = std::move(*add);
      }
      controls = agentkit_preview::RunSettingsControls(service->run_settings, new_start, new_agent,
          {}, std::move(draft_action), AddModelAction(service), service->settings->file_access.mode);
    }
    const auto send_available = [ready, draft, new_sources, code, service, native_workspace] {
      const bool code_ready = service->code_available.Get() && (local_file_tools_available || native_workspace.has_value());
      return ready.Get() && !draft->composition && (!draft->text.empty() || !new_sources->attachments.empty()) &&
          (!code || code_ready);
    };
    const auto placeholder = code ? ::app::strings::ui_describe_the_change : new_agent == agentkit_preview::PptAgent ?
        ::app::strings::ui_describe_your_presentation : new_agent == agentkit_preview::DesignAgent ?
        ::app::strings::ui_describe_the_screen_or_interaction : ::app::strings::ui_send_a_message;
    std::vector<View> context{
        Flow(std::move(selectors)).With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
    };
    if (folder_report) context.push_back(std::move(*folder_report));
    std::vector<View> start_page{
        Text(::app::strings::ui_new_conversation, TextRole::Title)
            .Style({Font::FromFamily(theme.typography.family, compact ? 24.0F : 28.0F)
                .WithWeight(FontWeight::SemiBold), colors.on_surface})
            .Key("new-conversation-heading"),
        Column(std::move(context)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("draft-choices"),
    };
    if (listing) {
      const auto recent = std::ranges::find_if(listing->sessions, [workspace_id](const auto& item) {
        return item.workspace == workspace_id && item.lifecycle == kit::SessionLifecycle::Open;
      });
      if (recent != listing->sessions.end()) {
        const auto style = agentkit_preview::PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors);
        start_page.push_back(Row{
            NavigationIcon(NavigationSymbol::Chat, colors.on_primary_container),
            Column{Text(::app::strings::ui_continue_last_conversation, TextRole::Label).With(Foreground(colors.on_surface_variant)),
                Text(recent->title).Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface})
                    .LineLimit(1).Overflow(TextOverflow::Ellipsis)}.With(Grow(), Spacing(3.0F)),
            ProvideEnvironment(style, Button(::app::strings::ui_continue).OnClick([open_session, id = recent->id] { open_session(id); }))
                .Key("resume-conversation"),
        }.With(Padding(EdgeInsets::Symmetric(14.0F, 12.0F)), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(12.0F), Background(colors.surface_container), Border{colors.outline}));
      }
    }
    start_page.push_back(Text(::app::strings::ui_start_with_a_task, TextRole::Label).With(Foreground(colors.on_surface_variant)));
    std::vector<View> starters;
    const auto prefill = [draft, focus_draft](std::string_view text) {
      if (draft->composition) return;
      auto message = draft->text;
      if (!message.empty()) message += "\n\n";
      message += text;
      draft = TextEditingValue::FromText(std::move(message));
      focus_draft = true;
    };
    const auto add_starter = [&](const char* key, StringResource label, NavigationSymbol icon, StringResource instruction) {
      auto prompt = UseString(instruction);
      if (!starters.empty()) {
        starters.push_back(ProvideEnvironment(DividerStyle{agentkit_preview::PreviewHairline(colors)},
            Divider().With(Padding(EdgeInsets::Symmetric(14.0F, 0.0F)))));
      }
      starters.push_back(NavigationAction(label, icon, [prefill, prompt = std::move(prompt)] { prefill(prompt); })
          .With(Padding(EdgeInsets::Symmetric(6.0F, 2.0F))).Key(key));
    };
    add_starter("Review acceptance gaps", ::app::strings::ui_review_acceptance_gaps, NavigationSymbol::Inbox,
        ::app::strings::ui_compare_the_design_and_acceptance_criteria_list);
    add_starter("Check Markdown references", ::app::strings::ui_check_markdown_references, NavigationSymbol::Chat,
        ::app::strings::ui_check_whether_markdown_references_preserve_the_original);
    add_starter("Walk through the workspace", ::app::strings::ui_walk_through_the_workspace, NavigationSymbol::Design,
        ::app::strings::ui_walk_through_the_new_conversation_chat_and);
    start_page.push_back(Column(std::move(starters))
        .With(Padding(EdgeInsets::Symmetric(0.0F, 4.0F)), CrossAlign(CrossAxisAlignment::Stretch),
            Background(colors.surface_container), Border{colors.outline, 1.0F}, CornerRadius(12.0F), ClipChildren{})
        .Key("draft-task-starters"));
    std::vector<View> lane{
        ScrollView(Column(std::move(start_page)).With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(), ScrollBar()),
    };
    if (!status.empty()) lane.push_back(Text(status, TextRole::Label)
        .With(Foreground(colors.on_surface_variant)).Key("new-draft-feedback"));
    if (creating.Get()) lane.push_back(Text(::app::strings::ui_sending_message, TextRole::Label)
        .With(Foreground(colors.on_surface_variant)).Key("chat-sending-message"));
    std::optional<kit::AgentChatAttachmentImport> draft_import;
    if (ready.Get()) {
      const auto caps = service->run_settings->Capabilities(new_start->model, new_agent);
      draft_import = PreviewComposerAttachmentImport(service, new_agent, new_start, new_sources, caps, {},
          UseString(::app::strings::ui_attachment_model_required));
    }
    lane.push_back(agentkit_preview::PreviewDraftComposer({
        .draft = draft,
        .focus = draft_input,
        .focused = draft_focused,
        .placeholder = placeholder,
        .input_key = "new-conversation-composer",
        .extras = std::move(compose),
        .controls = std::move(controls),
        .editing = !creating.Get(),
        .send_available = send_available,
        .submit = create,
        .dense = false,
        .sources = new_sources,
        .attachment_import = std::move(draft_import),
        .on_import_error = [draft_error](std::string msg) { draft_error = std::move(msg); },
    }).Key("new-draft-composer"));
    View draft_lane = CenteredWelcomeLane{
        Column(std::move(lane)).With(Grow(), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    };
    main = std::move(draft_lane).With(Grow(), Padding(EdgeInsets{
        .top = compact ? 20.0F : 32.0F, .right = page_gutter, .bottom = compact ? 14.0F : 20.0F, .left = page_gutter}))
        .Key(current_draft.view_key);
  }
  if (!service->preference_load_error.Get().empty()) {
    main = Column{std::move(main).With(Grow()), Text(service->preference_load_error.Get(), TextRole::Label)}
        .With(Grow(), Spacing(5.0F));
  }
  if (const auto failure = service->navigation_failure.Get()) {
    std::vector<View> controls{Text(failure->error.message, TextRole::Label).With(Grow()),
        Button(failure->loading ? ::app::strings::ui_retry_loading_groups : ::app::strings::ui_retry_saving_groups).OnClick([service] { SaveNavigation(service); })};
    if (!failure->loading) {
      controls.push_back(Button(::app::strings::ui_discard_unsaved_change).OnClick([service] {
        if (service->saving_navigation || service->navigation_edits.empty()) return;
        service->navigation_edits.pop_front();
        service->reload_navigation = true;
        SaveNavigation(service);
      }));
    }
    main = Column{std::move(main).With(Grow()), Row(std::move(controls)).With(Spacing(8.0F), Padding(10.0F))}.With(Grow());
  }
  std::vector<View> content;
  std::vector<View> header;
  const auto navigation_button = [&] {
    const auto open_navigation = [navigation_open] { navigation_open = true; };
    return Row{NavigationIcon(NavigationSymbol::Panel, colors.on_surface_variant)}.OnClick(open_navigation)
        .On<ViewEvents::KeyDown>([open_navigation](const KeyEvent& event) {
          if (event.key != Key::Enter && event.key != Key::Space) return false;
          open_navigation();
          return true;
        }).With(Frame{.width = 32.0F, .height = 34.0F}, MainAlign(MainAxisAlignment::Center),
                CrossAlign(CrossAxisAlignment::Center), Focusable{}, Semantics{.role = SemanticRole::Button, .label = ::app::strings::ui_conversations},
                Tooltip(::app::strings::ui_open_conversation_list)).Key("open-navigation");
  };
  if (compact && !custom_preview_chrome) header.push_back(navigation_button());
  if (!header.empty()) {
    content.push_back(Column{
        Row(std::move(header)).With(Frame{.height = 42.0F},
            Padding(EdgeInsets::Symmetric(compact ? 10.0F : 20.0F, 0.0F)), Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
        Canvas([line = colors.outline](PaintContext& context, Size size) { context.DrawRect({0, 0, size.width, size.height}, line); })
            .With(Frame{.height = 1.0F}),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low)).Key("conversation-navigation"));
  }
  if (ready.Get() && !service->model_configuration_error.empty()) {
    content.push_back(Text(service->model_configuration_error, TextRole::Label)
        .With(Padding(EdgeInsets::Symmetric(12.0F, 6.0F))));
  }
  if (!service->activation_error->empty()) {
    content.push_back(Text(service->activation_error.Get(), TextRole::Label)
        .With(Foreground(colors.error), Padding(EdgeInsets::Symmetric(12.0F, 6.0F))).Key("activation-error"));
  }
  if (!import_toast->empty()) {
    content.push_back(Row{
        Text(import_toast.Get(), TextRole::Label).With(Grow(), Foreground(colors.on_surface_variant)),
        Button(::app::strings::ui_close).OnClick([import_toast] { import_toast = ""; }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Padding(EdgeInsets::Symmetric(12.0F, 6.0F)))
        .Key("import-toast"));
  }
  content.push_back(Column{std::move(main).With(Grow())}
      .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("preview-content"));
  auto drawer_style = UseEnvironment<DrawerStyle>();
  drawer_style.surface.background = colors.surface_container_low;
  drawer_style.preferred_width = sidebar_width;
  drawer_style.minimum_width = sidebar_width;
  drawer_style.minimum_content_width = 370.0F;
  // Draft navigation needs the drawer to release its focus trap in the same frame.
  if (compact && focus_draft.Get() && drawer_style.motion) drawer_style.motion->close = SnapSpec{};
  View settings = settings_available && showing_settings.Get()
      ? agentkit_preview::PreviewSettingsPage(service->settings, service->applied_settings, service->run_settings,
          *service->settings_file, AddModelAction(service), EditModelAction(service), RemoveModelAction(service),
          [showing_settings] { showing_settings = false; },
          [service](agentkit_preview::LocalFilePermissions permissions) -> kit::Async<void> {
            service->local_files->Apply(std::move(permissions));
            co_return co_await service->runtime->RefreshAccessAsync();
          }, service->imported_skills, service->mcp, service->runtime, service->settings_busy,
          [service](agentkit_preview::WebSearchSettings search) -> kit::Async<void> {
            if (service->web_search) service->web_search->Update(std::move(search));
            co_return co_await service->runtime->RefreshAccessAsync();
          },
          [service]() -> kit::Async<std::string> {
            return ExportPreviewDiagnostics(service);
          },
          agentkit_preview::SettingsTransferActions{
              .export_bundle = [service](agentkit_preview::SettingsExportOptions opts) {
                return ExportGanWorkSettingsBundle(service, opts);
              },
              .apply_bundle = [service](agentkit_preview::SettingsBundle bundle) {
                return ApplyGanWorkSettingsBundle(service, std::move(bundle));
              },
          },
          service->memories,
          service->workspaces)
      : View(Spacer());
  std::optional<std::filesystem::path> active_workspace_root;
  if (active_snapshot && active_snapshot->summary.workspace && service->workspaces) {
    if (const auto ws = service->workspaces->Find(*active_snapshot->summary.workspace)) {
      if (const auto native = ws->NativeFolder()) active_workspace_root = std::filesystem::u8path(native->Path());
    }
  }
  if (!active_workspace_root && workspace) {
    if (const auto native = workspace->NativeFolder()) active_workspace_root = std::filesystem::u8path(native->Path());
  }
  if (!active_workspace_root && service->workspaces) {
    for (const auto& entry : service->workspaces->Folders()) {
      if (const auto native = entry.NativeFolder()) {
        active_workspace_root = std::filesystem::u8path(native->Path());
        break;
      }
    }
  }
  const File workbench_scratch = service->temp_dir ? *service->temp_dir
      : service->settings_file && service->settings_file->Parent() ? *service->settings_file->Parent()
      : File(std::filesystem::temp_directory_path().string());

  const std::string active_session_key = selected->conversation ? selected->id.value : std::string{};
  Lifecycle([workbench_state] {
    auto next = workbench_state.Get();
    if (agentkit_preview::HasWorkbenchTabKind(next, agentkit_preview::WorkbenchTabKind::SideChat)) {
      agentkit_preview::CloseSideChatTab(next, 0);
      workbench_state = std::move(next);
    }
  }, active_session_key);

  auto pages = IndexedPages({Column(std::move(content)).With(CrossAlign(CrossAxisAlignment::Stretch)),
      std::move(settings)}, showing_settings.Get() ? 1U : 0U).Key("workbench-main");
  auto main_with_right_panel = agentkit_preview::WorkbenchRightSplit(
      std::move(pages), workbench_state, active_workspace_root, workbench_scratch, showing_settings.Get());
  auto columns = WorkbenchColumns(sidebar, std::move(main_with_right_panel), viewport_class, sidebar_width, sidebar_visible.Get());
  View right_edge = compact
      ? View(Spacer().With(Frame{.width = 0.0F, .max_width = 0.0F}, Grow(0.0F)))
      : showing_settings.Get()
      ? View(Spacer().With(Frame{.width = 8.0F, .max_width = 8.0F}, Grow(0.0F)))
      : agentkit_preview::StudioEdgeDock(workbench_state, active_workspace_root);
  View framed_columns = Row{
      Column{std::move(columns)}
          .With(Grow(), Padding(EdgeInsets{.top = 0.0F, .right = 0.0F, .bottom = compact ? 0.0F : 8.0F,
              .left = (!compact && !sidebar_visible.Get()) ? 8.0F : 0.0F}),
              CrossAlign(CrossAxisAlignment::Stretch)),
      std::move(right_edge),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low));
  auto workbench = ProvideEnvironment(window_services.Get(), ProvideEnvironment(preview_chat_layout,
      ProvideEnvironment(workbench_host.Get(), ProvideEnvironment(drawer_style, (compact
          ? DrawerLayout(std::move(framed_columns), StartDrawer(std::move(sidebar)).Open(navigation_open.Get())
              .OnOpenChanged([navigation_open](bool open) { navigation_open = open; }))
          : DrawerLayout(std::move(framed_columns))).With(Grow(), Background(colors.surface_container_low))))));
  const auto exported_config_msg = UseString(::app::strings::ui_config_exported);
  const auto export_config_menu = [service, picker, tasks, toast, exported_config_msg] {
    if (!picker || !picker->CanSaveFiles()) return;
    tasks.Launch([service, picker, toast, exported_config_msg]() -> Task<void> {
      auto prepared = co_await ExportGanWorkSettingsBundle(service, {});
      if (!prepared.Succeeded()) { toast.Show(prepared.Error().message); co_return; }
      auto source = std::move(prepared).Value();
      const bool saved = (co_await picker->SaveFileAsync(source, {
          .suggested_name = "ganwork-settings.ganwork",
          .filter = {
              .name = "GanWork Configuration",
              .extensions = {std::string(agentkit_preview::GanWorkConfigExtension)},
              .content_types = {std::string(agentkit_preview::GanWorkConfigMimeType)},
          },
      })).saved;
      static_cast<void>(co_await source.DeleteAsync());
      if (saved) toast.Show(exported_config_msg);
    });
  };
  const auto import_config_menu = [service, picker, dialogs, tasks, toast] {
    if (!picker || !picker->CanOpenFiles()) return;
    tasks.Launch([service, picker, dialogs, toast]() -> Task<void> {
      auto selected_file = co_await picker->OpenFileAsync({
          .name = "GanWork Configuration",
          .extensions = {std::string(agentkit_preview::GanWorkConfigExtension), "json"},
          .content_types = {std::string(agentkit_preview::GanWorkConfigMimeType), "application/json"},
      });
      if (!selected_file) co_return;
      auto raw = co_await selected_file->ReadStringAsync();
      if (!raw.Succeeded()) { toast.Show(raw.Error().message); co_return; }
      auto parsed = agentkit_preview::ParseSettingsBundle(raw.Value());
      if (!parsed.Succeeded()) { toast.Show(parsed.Error().message); co_return; }
      const std::string name = selected_file->Name();
      agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[name, bundle = std::move(parsed).Value(), service, toast](
          DialogContext context) {
        return agentkit_preview::SettingsImportDialog(std::move(context), name, bundle,
            [service](agentkit_preview::SettingsBundle b) { return ApplyGanWorkSettingsBundle(service, std::move(b)); },
            [toast](std::string summary) { toast.Show(std::move(summary)); });
      }});
    });
  };
  const auto export_diagnostics_menu = [service, tasks, toast] {
    tasks.Launch([service, toast]() -> Task<void> {
      auto res = co_await ExportPreviewDiagnostics(service);
      if (res.Succeeded()) {
        toast.Show(StringVariant::Format(::app::strings::ui_diagnostics_exported_0, res.Value()));
      } else {
        toast.Show(res.Error().message);
      }
    });
  };
  const auto toggle_sidebar = [compact, navigation_open, sidebar_visible] {
    if (compact) navigation_open = !navigation_open.Get();
    else sidebar_visible = !sidebar_visible.Get();
  };

  std::vector<MenuEntry> file_menu{
      MenuItem(::app::strings::ui_new_conversation, [start_draft] { start_draft(std::nullopt, {}); })
          .Shortcut(Key::N, PrimaryShortcut()),
      MenuItem(::app::strings::ui_open_folder, pick_workspace)
          .Enabled(can_open_folder && !choosing_folder.Get())
          .Shortcut(Key::O, PrimaryShortcut()),
#ifdef _WIN32
      MenuItem(::app::strings::ui_open_ssh_workspace, open_ssh_workspace)
          .Enabled(ready.Get())
          .Shortcut(Key::O, PrimaryShortcut(true)),
#endif
      MenuItem(::app::strings::ui_new_group, new_group)
          .Enabled(ready.Get())
          .Shortcut(Key::N, PrimaryShortcut(true)),
      MenuSection{},
      MenuItem(::app::strings::ui_config_import, import_config_menu)
          .Enabled(settings_available && picker && picker->CanOpenFiles()),
      MenuItem(::app::strings::ui_config_export, export_config_menu)
          .Enabled(settings_available && picker && picker->CanSaveFiles()),
      MenuItem(::app::strings::ui_export_diagnostics, export_diagnostics_menu)
          .Enabled(settings_available),
      MenuSection{},
      MenuItem(::app::strings::ui_settings, show_settings)
          .Enabled(settings_available)
          .Shortcut(Key::Comma, PrimaryShortcut()),
      MenuSection{},
      MenuItem(::app::strings::ui_menu_quit, [application] { application.Quit(); })
          .Shortcut(Key::Q, PrimaryShortcut()),
  };
  std::vector<MenuEntry> edit_menu{
      MenuItem(TextEditingAction::Cut),
      MenuItem(TextEditingAction::Copy),
      MenuItem(TextEditingAction::Paste),
      MenuSection{},
      MenuItem(TextEditingAction::SelectAll),
  };
  const auto current_appearance = service->settings->appearance;
  std::vector<MenuEntry> theme_menu{
      MenuItem(::app::strings::ui_dark, [apply_appearance] { apply_appearance(agentkit_preview::PreviewAppearance::Dark); })
          .Checked(current_appearance == agentkit_preview::PreviewAppearance::Dark),
      MenuItem(::app::strings::ui_light, [apply_appearance] { apply_appearance(agentkit_preview::PreviewAppearance::Light); })
          .Checked(current_appearance == agentkit_preview::PreviewAppearance::Light),
      MenuItem(::app::strings::ui_follow_system, [apply_appearance] { apply_appearance(agentkit_preview::PreviewAppearance::System); })
          .Checked(current_appearance == agentkit_preview::PreviewAppearance::System),
  };
  const auto open_workbench_files = [workbench_host] {
    if (workbench_host->open_files) (*workbench_host->open_files)();
  };
  const auto open_workbench_changes = [workbench_host] {
    if (workbench_host->open_changes) (*workbench_host->open_changes)();
  };
  const auto open_workbench_terminal = [workbench_host, active_workspace_root] {
    if (!workbench_host->open_terminal) return;
    std::string cwd;
    if (active_workspace_root) {
      const auto u8 = active_workspace_root->u8string();
      cwd = std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
    (*workbench_host->open_terminal)(std::move(cwd));
  };
  const bool has_files_tab = agentkit_preview::HasWorkbenchTabKind(workbench_state.Get(), agentkit_preview::WorkbenchTabKind::Files);
  const bool has_changes_tab = agentkit_preview::HasWorkbenchTabKind(workbench_state.Get(), agentkit_preview::WorkbenchTabKind::Changes);
  const bool has_terminal_tab = agentkit_preview::HasWorkbenchTabKind(workbench_state.Get(), agentkit_preview::WorkbenchTabKind::Terminal);

  const auto open_command_palette = [dialogs, start_draft, open_workbench_files, open_workbench_changes,
                                     open_workbench_terminal, open_pending, show_settings, toggle_sidebar,
                                     pick_workspace, can_open_folder, settings_available, ready,
                                     active_workspace_root, workbench_host] {
    std::vector<agentkit_preview::CommandPaletteAction> actions{
        {.id = "new-chat", .label = ::app::strings::ui_new_conversation, .shortcut = "Ctrl+N",
         .keywords = "new conversation chat", .run = [start_draft] { start_draft(std::nullopt, {}); }},
        {.id = "files", .label = ::app::strings::ui_workbench_files, .shortcut = "Ctrl+Shift+E",
         .keywords = "files explorer tree", .run = open_workbench_files},
        {.id = "changes", .label = ::app::strings::ui_workbench_changes, .shortcut = "Ctrl+Shift+G",
         .keywords = "git diff changes status", .run = open_workbench_changes},
        {.id = "terminal", .label = ::app::strings::ui_workbench_terminal, .shortcut = "Ctrl+Shift+T",
         .keywords = "terminal shell powershell", .run = open_workbench_terminal},
        {.id = "sidebar", .label = ::app::strings::ui_menu_toggle_sidebar, .shortcut = "Ctrl+B",
         .keywords = "sidebar navigation toggle", .run = toggle_sidebar},
    };
    if (can_open_folder) {
      actions.push_back({.id = "open-folder", .label = ::app::strings::ui_open_folder, .shortcut = "Ctrl+O",
          .keywords = "open folder workspace", .run = pick_workspace});
    }
    if (ready.Get()) {
      actions.push_back({.id = "pending", .label = ::app::strings::ui_pending, .shortcut = "Ctrl+Shift+P",
          .keywords = "pending approvals inbox", .run = open_pending});
    }
    if (settings_available) {
      actions.push_back({.id = "settings", .label = ::app::strings::ui_settings, .shortcut = "Ctrl+,",
          .keywords = "settings preferences theme models", .run = show_settings});
    }
    agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{
        [actions = std::move(actions), active_workspace_root, workbench_host](DialogContext context) {
          return agentkit_preview::CommandPaletteDialog(std::move(context), actions,
              active_workspace_root, [workbench_host](std::string path) {
                if (workbench_host->open_file) (*workbench_host->open_file)(std::move(path));
              });
        }});
  };

  std::vector<MenuEntry> view_menu{
      MenuItem(::app::strings::ui_command_palette_title, open_command_palette)
          .Shortcut(Key::K, PrimaryShortcut()),
      MenuSection{},
      MenuItem(::app::strings::ui_menu_toggle_sidebar, toggle_sidebar)
          .Checked(compact ? navigation_open.Get() : sidebar_visible.Get())
          .Shortcut(Key::B, PrimaryShortcut()),
      MenuSection{},
      MenuItem(::app::strings::ui_workbench_files, open_workbench_files)
          .Checked(has_files_tab)
          .Shortcut(Key::E, PrimaryShortcut(true)),
      MenuItem(::app::strings::ui_workbench_changes, open_workbench_changes)
          .Checked(has_changes_tab)
          .Shortcut(Key::G, PrimaryShortcut(true)),
      MenuItem(::app::strings::ui_workbench_terminal, open_workbench_terminal)
          .Checked(has_terminal_tab)
          .Shortcut(Key::T, PrimaryShortcut(true)),
      MenuSection{},
      MenuItem(::app::strings::ui_pending, open_pending)
          .Enabled(ready.Get())
          .Shortcut(Key::P, PrimaryShortcut(true)),
      MenuSection{},
      MenuItem(::app::strings::ui_theme_brightness, std::move(theme_menu)),
  };
  const std::string data_dir = service->settings_file
      ? service->settings_file->ParentPath().value_or(std::string{}) : std::string{};
  std::vector<MenuEntry> help_menu{
      MenuItem(::app::strings::ui_menu_shortcuts, [dialogs] {
        agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[](DialogContext context) {
          return ShortcutsHelpDialog(std::move(context));
        }});
      }),
      MenuSection{},
      MenuItem(::app::strings::ui_menu_about, [dialogs, data_dir] {
        agentkit_preview::ShowPreviewDialog(dialogs, DialogFactory{[data_dir](DialogContext context) {
          return AboutGanWorkDialog(std::move(context), data_dir);
        }});
      }),
  };
  auto menu_bar = MenuBar({
      MenuItem(::app::strings::ui_menu_file, std::move(file_menu)),
      MenuItem(::app::strings::ui_menu_edit, std::move(edit_menu)),
      MenuItem(::app::strings::ui_menu_view, std::move(view_menu)),
      MenuItem(::app::strings::ui_menu_help, std::move(help_menu)).Role(MenuRole::Help),
  }).Key("preview-menu-bar");

  if (!custom_preview_chrome) {
    return Column{
        std::move(menu_bar),
        std::move(workbench),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface));
  }
  std::vector<View> chrome;
  if (compact) {
    chrome.push_back(navigation_button());
  } else {
    auto sidebar_toggle_style = agentkit_preview::PreviewChromeIconStyle(theme);
    if (!sidebar_visible.Get()) sidebar_toggle_style.normal.foreground = colors.primary;
    chrome.push_back(ProvideEnvironment(sidebar_toggle_style,
        IconButton(::app::images::sidebar, ::app::strings::ui_menu_toggle_sidebar)
            .OnClick([sidebar_visible] { sidebar_visible = !sidebar_visible.Get(); })
            .With(PointerCursor(PointerCursorKind::Hand), Tooltip(::app::strings::ui_menu_toggle_sidebar))
            .Key(sidebar_visible.Get() ? "toggle-sidebar" : "restore-sidebar")));
  }
  chrome.push_back(PreviewWordmark(colors));
  chrome.push_back(std::move(menu_bar));
  chrome.push_back(Spacer().With(Grow()));
  if (!compact) {
    std::string ctx_label;
    if (active_workspace_root) {
      const auto u8 = active_workspace_root->filename().u8string();
      ctx_label = std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
    std::vector<View> pill_items{
        Image(::app::images::search).Tint(colors.primary).With(Frame{.width = 13.0F, .height = 13.0F}),
    };
    if (!ctx_label.empty()) {
      pill_items.push_back(Text(ctx_label, TextRole::Label)
          .Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis));
      pill_items.push_back(Text("·", TextRole::Label)
          .Style({Font::System(12.0F), colors.on_surface_variant}));
    }
    pill_items.push_back(Text(::app::strings::ui_command_palette_hint, TextRole::Label)
        .Style({Font::System(12.0F), colors.on_surface_variant})
        .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()));
    pill_items.push_back(Text("Ctrl K", TextRole::Label)
        .Style({Font::Monospace(10.5F), colors.on_surface_variant})
        .With(Padding(EdgeInsets::Symmetric(6.0F, 1.5F)), CornerRadius(5.0F),
            Background(colors.surface_container_high)));
    chrome.push_back(Row(std::move(pill_items))
        .OnClick(open_command_palette)
        .With(Frame{.height = 30.0F, .min_width = 240.0F, .max_width = 360.0F},
            Padding(EdgeInsets::Symmetric(10.0F, 0.0F)), Spacing(7.0F),
            CornerRadius(15.0F), Background(colors.surface),
            Border{agentkit_preview::PreviewHairline(colors), 1.0F},
            CrossAlign(CrossAxisAlignment::Center), agentkit_preview::PreviewRowIndication(theme, 15.0F),
            PointerCursor(PointerCursorKind::Hand),
            Semantics{.role = SemanticRole::Button, .label = ::app::strings::ui_command_palette_title})
        .Key("command-palette-trigger"));
    chrome.push_back(Spacer().With(Grow()));
  }
  return Column{
      WindowTitleBar(std::move(chrome)).With(Padding(EdgeInsets::Symmetric(12.0F, 0.0F)), Spacing(7.0F),
          Frame{.min_height = 44.0F}, Background(colors.surface_container_low)).Key("preview-title-bar"),
      std::move(workbench),
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low));
}

std::string_view DiagnosticRunState(kit::RunState state) {
  switch (state) {
  case kit::RunState::Running: return "running";
  case kit::RunState::WaitingForInput: return "waiting_for_input";
  case kit::RunState::WaitingForReply: return "waiting_for_reply";
  case kit::RunState::WaitingForDependency: return "waiting_for_dependency";
  case kit::RunState::Cancelling: return "cancelling";
  case kit::RunState::Succeeded: return "succeeded";
  case kit::RunState::Failed: return "failed";
  case kit::RunState::Cancelled: return "cancelled";
  }
  return "unknown";
}

std::string SanitizeDiagnosticMessage(std::string text) {
  if (text.size() > 240) text.resize(240);
  // Redact common credential patterns if an upstream error message echoed one.
  for (std::string_view marker : {"Bearer ", "bearer ", "sk-", "key=", "api_key=", "token="}) {
    std::size_t pos = 0;
    while ((pos = text.find(marker, pos)) != std::string::npos) {
      const auto start = pos + marker.size();
      auto end = start;
      while (end < text.size() && text[end] != ' ' && text[end] != '&' && text[end] != '"' && text[end] != '\'' && text[end] != '\n') ++end;
      text.replace(start, end - start, "[REDACTED]");
      pos = start + 10;
    }
  }
  return text;
}

kit::Async<std::string> ExportPreviewDiagnostics(std::shared_ptr<PreviewService> service) {
  using Result = kit::AgentResult<std::string>;
  if (!service || !service->runtime || !service->settings_file || !service->settings_file->Parent()) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Diagnostics storage is unavailable."});
  }
  const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
  const auto permissions = service->local_files ? service->local_files->Current() : nullptr;
  const char* mode = !permissions ? "unknown"
      : permissions->mode == agentkit_preview::PermissionMode::FullAccess ? "full-access"
      : permissions->mode == agentkit_preview::PermissionMode::AutoReview ? "auto-review" : "ask";

  nlohmann::json models_json = nlohmann::json::array();
  if (service->run_settings) {
    for (const auto& model : service->run_settings->Models(agentkit_preview::GeneralAgent)) {
      models_json.push_back({
          {"id", model.ref.id.value},
          {"version", model.ref.version},
          {"protocol", model.connection.protocol},
          {"image_input", model.capabilities.image_input},
          {"file_input", model.capabilities.file_input},
          {"structured_output", model.capabilities.structured_output},
          {"tool_calls", model.capabilities.tool_calls},
      });
    }
  }

  nlohmann::json sessions_json = nlohmann::json::array();
  auto listed = co_await service->runtime->Sessions().ListAsync({.include_archived = true, .page_size = 20}, {});
  if (listed.Succeeded()) {
    for (const auto& summary : listed->sessions) {
      nlohmann::json entry{
          {"session_id", summary.id.value},
          {"agent_id", summary.agent.id.value},
          {"pending_interactions", summary.pending_interactions},
          {"queued_inputs", summary.queued_inputs},
      };
      auto opened = co_await service->runtime->Sessions().OpenAsync(summary.id);
      if (opened.Succeeded()) {
        if (const auto snap = opened.Value()->Snapshot()) {
          entry["run_count"] = snap->runs.size();
          nlohmann::json runs_json = nlohmann::json::array();
          const std::size_t start = snap->runs.size() > 5 ? snap->runs.size() - 5 : 0;
          for (std::size_t i = start; i < snap->runs.size(); ++i) {
            const auto& run = snap->runs[i];
            nlohmann::json r{
                {"run_id", run.id.value},
                {"model_id", run.model.id.value},
                {"state", DiagnosticRunState(run.state)},
                {"input_tokens", run.usage.input_tokens},
                {"output_tokens", run.usage.output_tokens},
                {"model_turns", run.usage.model_turns},
                {"tool_calls", run.usage.tool_calls},
            };
            if (run.timing) {
              const auto end = run.timing->ended_at.value_or(std::chrono::time_point_cast<kit::Duration>(std::chrono::system_clock::now()));
              r["duration_ms"] = std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(end - run.timing->started_at).count());
            }
            if (run.failure) {
              nlohmann::json err{
                  {"code", static_cast<int>(run.failure->code)},
                  {"message", SanitizeDiagnosticMessage(run.failure->message)},
              };
              if (run.failure->provider_code) err["provider_code"] = *run.failure->provider_code;
              r["failure"] = std::move(err);
            }
            runs_json.push_back(std::move(r));
          }
          entry["recent_runs"] = std::move(runs_json);
        }
      }
      sessions_json.push_back(std::move(entry));
    }
  }

  nlohmann::json report{
      {"schema_version", 1},
      {"exported_at_ms", now_ms},
      {"execution_mode", mode},
      {"web_search_provider", service->web_search ? std::string(service->web_search->ActiveProviderName()) : std::string("off")},
      {"models", std::move(models_json)},
      {"sessions", std::move(sessions_json)},
  };
  auto dir = service->settings_file->Parent()->Child("diagnostics");
  if (!co_await dir.CreateDirectoriesAsync()) {
    co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure, .message = "Could not create diagnostics folder."});
  }
  auto target = dir.Child("ganwork-diagnostics-" + std::to_string(now_ms / 1000) + ".json");
  if (!co_await target.WriteStringAsync(report.dump(2))) {
    co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure, .message = "Could not write diagnostics file."});
  }
  co_return Result::Success(target.Path());
}

kit::Async<File> ExportGanWorkSettingsBundle(std::shared_ptr<PreviewService> service,
    agentkit_preview::SettingsExportOptions options) {
  using Result = kit::AgentResult<File>;
  if (!service || !service->runtime || !service->run_settings) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Settings export is unavailable."});
  }
  std::vector<agentkit_preview::ExportedModelProfile> models;
#ifndef __EMSCRIPTEN__
  for (const auto& choice : service->run_settings->Models(agentkit_preview::GeneralAgent)) {
    const auto found = service->model_revisions.find(choice.ref);
    if (found == service->model_revisions.end()) continue;
    agentkit_preview::ModelProfileInput profile;
    if (const auto* file = std::get_if<File>(&found->second)) {
      auto raw = co_await file->ReadStringAsync();
      if (!raw.Succeeded()) continue;
      try { profile = ReadModelProfile(nlohmann::json::parse(raw.Value())); }
      catch (const std::exception&) { continue; }
    } else {
      profile = std::get<agentkit_preview::ModelProfileInput>(found->second);
    }
    models.push_back({choice.ref.id.value, std::move(profile)});
  }
#endif
  const auto payload = agentkit_preview::SerializeSettingsBundle(service->settings.Get(), models, options);
  const auto temp_dir = service->temp_dir ? service->temp_dir
      : service->settings_file ? service->settings_file->Parent()
      : std::optional<File>{};
  if (!temp_dir || !co_await temp_dir->CreateDirectoriesAsync()) {
    co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure,
        .message = "Could not open temporary directory for export."});
  }
  auto temp_file = temp_dir->Child("ganwork-export-" + kit::NewCommandId().value + ".ganwork");
  if (!co_await temp_file.WriteStringAsync(payload)) {
    co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure,
        .message = "Could not write temporary .ganwork export file."});
  }
  co_return Result::Success(std::move(temp_file));
}

kit::Async<std::string> ApplyGanWorkSettingsBundle(std::shared_ptr<PreviewService> service,
    agentkit_preview::SettingsBundle bundle) {
  using Result = kit::AgentResult<std::string>;
  if (!service || !service->runtime || !service->settings_file || !service->run_settings) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidState, .message = "Settings import is unavailable."});
  }
  if (service->settings_busy.Get()) {
    co_return Result::Failure({.code = kit::ErrorCode::Busy, .message = "Another settings update is in progress."});
  }
  service->settings_busy = true;
  const auto release = std::unique_ptr<State<bool>, void(*)(State<bool>*)>(
      &service->settings_busy, [](State<bool>* flag) { *flag = false; });

  std::map<std::string, kit::ModelProviderRef> id_map;
  std::size_t added_models = 0;
  std::size_t updated_models = 0;
#ifndef __EMSCRIPTEN__
  if (service->model_profiles) {
    for (auto& entry : bundle.models) {
      NormalizeModelProfile(entry.profile);
      const auto existing_models = service->run_settings->Models(agentkit_preview::GeneralAgent);
      const auto matched = std::ranges::find_if(existing_models, [&](const auto& choice) {
        return choice.connection.provider == entry.profile.provider &&
            choice.connection.protocol == entry.profile.protocol &&
            choice.connection.model == entry.profile.model &&
            choice.connection.base_url.value_or(std::string{}) == entry.profile.base_url;
      });
      if (matched != existing_models.end()) {
        auto resolved = matched->ref;
        if (service->model_revisions.contains(matched->ref)) {
          std::optional<std::string> new_key = entry.profile.api_key.empty()
              ? std::nullopt : std::optional{entry.profile.api_key};
          auto updated = co_await UpdateModelProfile(service, matched->ref, entry.profile.base_url,
              std::move(new_key), entry.profile.limits, entry.profile.image_input, entry.profile.strengths);
          if (updated.Succeeded()) {
            if (updated.Value() != matched->ref) ++updated_models;
            resolved = std::move(updated).Value();
          }
        }
        if (!entry.profile_id.empty()) id_map.emplace(entry.profile_id, resolved);
      } else {
        auto saved = co_await SaveModelProfile(service, entry.profile);
        if (saved.Succeeded()) {
          ++added_models;
          if (!entry.profile_id.empty()) id_map.emplace(entry.profile_id, std::move(saved).Value());
        }
      }
    }
  }
#endif

  auto merged = service->settings.Get();
  merged.appearance = bundle.settings.appearance;
  merged.palette = bundle.settings.palette;
  merged.tone = bundle.settings.tone;
  merged.instructions = bundle.settings.instructions;

  const auto remap_role = [&](const std::optional<std::string>& source_id,
                              const std::optional<kit::ModelProviderRef>& current_role)
      -> std::optional<kit::ModelProviderRef> {
    if (!source_id) return current_role;
    if (const auto mapped = id_map.find(*source_id); mapped != id_map.end()) return mapped->second;
    const auto all = service->run_settings->Models(agentkit_preview::GeneralAgent);
    const auto found = std::ranges::find_if(all, [&](const auto& item) { return item.ref.id.value == *source_id; });
    if (found != all.end()) return found->ref;
    return current_role;
  };
  merged.daily_model = remap_role(bundle.daily_model_id, merged.daily_model);
  merged.image_model = remap_role(bundle.image_model_id, merged.image_model);
  merged.review_model = remap_role(bundle.review_model_id, merged.review_model);
  merged.image_generation_model = remap_role(bundle.image_generation_model_id, merged.image_generation_model);
  agentkit_preview::ClearRetiredModelRoles(merged, *service->run_settings);

  const auto prev_web = merged.web_search;
  merged.web_search.provider = bundle.settings.web_search.provider;
  merged.web_search.endpoint = bundle.settings.web_search.endpoint;
  if (!bundle.settings.web_search.api_key.empty()) {
    merged.web_search.api_key = bundle.settings.web_search.api_key;
  } else if (prev_web.provider == merged.web_search.provider && prev_web.endpoint == merged.web_search.endpoint) {
    merged.web_search.api_key = prev_web.api_key;
  } else {
    merged.web_search.api_key.clear();
  }

  const bool access_changed = merged.file_access.mode != bundle.settings.file_access.mode ||
      (bundle.includes_local_paths && merged.file_access.directories != bundle.settings.file_access.directories);
  merged.file_access.mode = bundle.settings.file_access.mode;
  if (bundle.includes_local_paths) {
    merged.file_access.directories = bundle.settings.file_access.directories;
  }
  if (access_changed) merged.file_access.revision = kit::NewCommandId().value;

  if (bundle.includes_local_paths) {
    merged.mcp_servers = bundle.settings.mcp_servers;
  } else {
    std::vector<agentkit_preview::McpServer> next_mcp = bundle.settings.mcp_servers;
    for (const auto& existing : merged.mcp_servers) {
      if (!existing.program) continue;
      if (next_mcp.size() >= 12) break;
      const bool duplicate = std::ranges::any_of(next_mcp, [&](const auto& item) { return item.id == existing.id; });
      if (!duplicate) next_mcp.push_back(existing);
    }
    merged.mcp_servers = std::move(next_mcp);
  }

  auto persisted = co_await agentkit_preview::SavePreviewSettings(*service->settings_file, merged);
  if (!persisted.Succeeded()) co_return Result::Failure(persisted.Error());

  if (service->mcp && merged.mcp_servers != service->settings->mcp_servers) {
    static_cast<void>(co_await service->mcp->Apply(merged.mcp_servers));
  }
  if (access_changed && service->local_files) {
    service->local_files->Apply(merged.file_access);
  }
  if (service->web_search && merged.web_search != prev_web) {
    service->web_search->Update(merged.web_search);
  }
  service->settings = merged;
  auto applied = service->applied_settings.Get();
  applied.appearance = merged.appearance;
  applied.palette = merged.palette;
  applied.tone = merged.tone;
  applied.instructions = merged.instructions;
  applied.file_access = merged.file_access;
  applied.web_search = merged.web_search;
  service->applied_settings = std::move(applied);
  static_cast<void>(co_await service->runtime->RefreshAccessAsync());

  std::string summary;
  if (added_models) summary += "+" + std::to_string(added_models) + " models";
  if (updated_models) {
    if (!summary.empty()) summary += ", ";
    summary += std::to_string(updated_models) + " updated";
  }
  if (summary.empty()) summary = "settings applied";
  const auto resources = UseService<Resources>();
  if (resources) {
    co_return Result::Success(resources->GetString(StringVariant::Format(::app::strings::ui_config_imported_0, summary)));
  }
  co_return Result::Success("Configuration imported: " + summary);
}

View App() {
  const auto service = UseService<PreviewService>();
  const auto theme = agentkit_preview::PreviewThemeFor(service->settings.Get(), UseSystemThemeBrightness());
  return MaterialTheme(theme, agentkit_preview::PreviewControlsTheme(PreviewShell()));
}

ApplicationHook MakePreviewInstaller(std::optional<File> database, bool read_model_configuration) {
  return [database = std::move(database), read_model_configuration](ApplicationContext& context) {
    if (auto links = agentkit_preview::MakePreviewLinkHandler()) context.Provide(std::move(links));
    context.Provide(agentkit_preview::MakePreviewImageLoader());
    InstallPreview(context, database, read_model_configuration);
  };
}

#if defined(AGENTKIT_PREVIEW_TEST)
using ConfiguredPreviewDriver = std::function<Task<void>(
    kit::AgentResult<std::shared_ptr<kit::AgentRuntime>>, std::optional<kit::WorkspaceId>, kit::ProjectId)>;

kit::ModelRegistration LoadPreviewModelForTest(const File& file) {
  const auto record = file.ReadString();
  if (!record.Succeeded()) throw std::runtime_error("Could not load the saved acceptance model");
  const auto profile = ReadModelProfile(nlohmann::json::parse(record.Value()));
  return MakeProfileModel(profile, ModelKeyEnvironment(profile.api_key), kit::ModelProviderRef{{"preview.parallel.acceptance"}, 1});
}

ApplicationHook MakeModelEditingTestInstaller(File database, std::function<Task<void>(
    kit::AgentResult<std::shared_ptr<kit::AgentRuntime>>, agentkit_preview::EditModelProfile)> drive) {
  return [database = std::move(database), drive = std::move(drive)](ApplicationContext& context) {
    auto service = InstallPreview(context, database, true);
    UseApplicationTaskScope().Launch([service, drive]() -> Task<void> {
      auto started = co_await WaitForRuntime(service);
      co_await drive(std::move(started), EditModelAction(service));
    });
  };
}

ApplicationHook MakeRunSettingsTestInstaller(File database, File workspace, std::vector<kit::ModelRegistration> models,
                                            ConfiguredPreviewDriver drive,
                                            bool review_user_comparisons, PreviewStoreAdapter adapt_store) {
  return [database = std::move(database), workspace = std::move(workspace), models = std::move(models),
          drive = std::move(drive), review_user_comparisons,
          adapt_store = std::move(adapt_store)](ApplicationContext& context) {
    auto service = InstallPreview(context, database, false, workspace, {}, {}, adapt_store, models, review_user_comparisons);
    UseApplicationTaskScope().Launch([service, drive]() -> Task<void> {
      auto started = co_await WaitForRuntime(service);
      co_await drive(std::move(started), service->startup_workspace, ProjectFor(service->startup_workspace));
    });
  };
}

ApplicationHook MakeConfiguredPreviewTestInstaller(File database, File workspace, File ctest, ConfiguredPreviewDriver drive,
    std::optional<kit::ModelRegistration> code_model) {
  return [database = std::move(database), workspace = std::move(workspace), ctest = std::move(ctest), drive = std::move(drive),
      code_model = std::move(code_model)](ApplicationContext& context) {
    auto service = InstallPreview(context, database, true, workspace, code_model, ctest);
    if (drive) UseApplicationTaskScope().Launch([service, drive]() -> Task<void> {
      auto started = co_await WaitForRuntime(service);
      co_await drive(std::move(started), service->startup_workspace, ProjectFor(service->startup_workspace));
    });
  };
}

ApplicationHook MakeCodeTestInstaller(File database, File workspace, kit::ModelRegistration model, File ctest,
    PreviewStoreAdapter adapt_store, ConfiguredPreviewDriver drive) {
  return [database = std::move(database), workspace = std::move(workspace), model = std::move(model),
          ctest = std::move(ctest), adapt_store = std::move(adapt_store), drive = std::move(drive)](
             ApplicationContext& context) {
    auto service = InstallPreview(context, database, false, workspace, model, ctest, adapt_store);
    if (drive) UseApplicationTaskScope().Launch([service, drive]() -> Task<void> {
      auto started = co_await WaitForRuntime(service);
      co_await drive(std::move(started), service->startup_workspace, ProjectFor(service->startup_workspace));
    });
  };
}

ApplicationHook MakeProjectInstructionsTestInstaller(File database, File first, File second, File profile,
    std::function<Task<void>(std::shared_ptr<kit::AgentRuntime>, kit::WorkspaceId, kit::WorkspaceId, kit::ModelProviderRef)> drive,
    std::function<void(std::string)> failure) {
  return [database = std::move(database), first = std::move(first), second = std::move(second), profile = std::move(profile),
          drive = std::move(drive), failure = std::move(failure)](ApplicationContext& context) {
    auto model = LoadPreviewModelForTest(profile);
    const auto ref = model.ref;
    auto service = InstallPreview(context, database, false, first, std::move(model));
    UseApplicationTaskScope().Launch([service, second, ref, drive, failure]() -> Task<void> {
      auto started = co_await WaitForRuntime(service);
      if (!started.Succeeded()) { failure(started.Error().message); co_return; }
      auto added = co_await service->workspaces->AddAsync(second, {});
      if (!added.Succeeded()) { failure(added.Error().message); co_return; }
      co_await drive(std::move(started).Value(), *service->startup_workspace, std::move(added).Value(), ref);
    });
  };
}
#endif

namespace agentkit_preview {

std::shared_ptr<FilePicker> UseOptionalPreviewFilePicker() {
  if (auto picker = UseEnvironment<PreviewWindowServices>().file_picker) return picker;
  try {
    return UseService<FilePicker>();
  } catch (const std::logic_error&) {
    return {};
  }
}

std::shared_ptr<const DialogHandle> UseOptionalPreviewDialogs() {
  if (auto dialogs = UseEnvironment<PreviewWindowServices>().dialogs) return dialogs;
  try {
    return std::make_shared<const DialogHandle>(UseDialog());
  } catch (const std::logic_error&) {
    return {};
  }
}

TextMeasurer* UseOptionalPreviewTextMeasurer(State<std::shared_ptr<std::shared_ptr<TextMeasurer>>> fallback) {
  try {
    return &UseTextMeasurer();
  } catch (const std::logic_error&) {
    auto& cached = *fallback.Get();
    if (!cached) cached = std::shared_ptr<TextMeasurer>(TextMeasurer::Create());
    return cached.get();
  }
}

} // namespace agentkit_preview

#if !defined(AGENTKIT_PREVIEW_TEST)
const Application application{
    App,
    {.window = {.title = "GanWork", .initial_size = {1080.0F, 760.0F},
#ifdef _WIN32
        .minimum_size = Size{460.0F, 560.0F}, .chrome_mode = WindowChromeMode::Custom, .title_bar_height = 44.0F
#endif
     },
     .show_debug_overlay = false,
     .application_hooks = {MakePreviewInstaller({}, true)}},
};
#endif
