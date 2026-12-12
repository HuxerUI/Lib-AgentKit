#include "presentation_workflow.h"

#include "presentation_tools.h"
#include "preview_json.h"
#include "workflow_sessions.h"
#include "workspace_evidence.h"
#include "release_workflow.h"
#include "release_skill.h"

#include <ranges>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
using kit::JsonValue;
using Completion = kit::AgentResult<kit::RunCompletion>;

kit::JsonSchema StringFields(std::initializer_list<std::string_view> names) {
  JsonValue::Object properties;
  JsonValue::Array required;
  for (auto name : names) {
    properties.emplace(name, JsonValue{JsonValue::Object{{"type", JsonValue{std::string("string")}}}});
    required.push_back(JsonValue{std::string(name)});
  }
  return {JsonValue{JsonValue::Object{{"type", JsonValue{std::string("object")}},
      {"properties", JsonValue{std::move(properties)}}, {"required", JsonValue{std::move(required)}},
      {"additionalProperties", JsonValue{false}}}}};
}

const std::string& AnswerText(const JsonValue& answer, const char* name) {
  return std::get<std::string>(std::get<JsonValue::Object>(answer.value).at(name).value);
}

kit::CommandId StageCommand(const kit::RunContext& context, std::string_view stage) {
  return {"ppt:" + context.Id().value + "/" + std::string(stage)};
}

kit::Async<JsonValue> Confirm(kit::RunContext context, std::string_view stage, kit::FormRequest form) {
  auto receipt = co_await context.RequestInputAsync(StageCommand(context, stage), std::move(form));
  if (!receipt.Succeeded()) co_return kit::AgentResult<JsonValue>::Failure(receipt.Error());
  auto reply = co_await context.WaitForInputAsync(std::get<kit::InputRequested>(receipt.Value().outcome).id);
  if (!reply.Succeeded()) co_return kit::AgentResult<JsonValue>::Failure(reply.Error());
  if (reply.Value().state != kit::InteractionState::Submitted || !reply.Value().value) {
    co_return kit::AgentResult<JsonValue>::Failure({
        .code = reply.Value().state == kit::InteractionState::Expired ? kit::ErrorCode::DeadlineExceeded
                                                                     : kit::ErrorCode::AlreadyClosed,
        .message = "Presentation form was not confirmed"});
  }
  co_return kit::AgentResult<JsonValue>::Success(std::move(*reply.Value().value));
}

kit::Async<kit::ToolResult> Invoke(kit::RunContext context, std::string_view stage, kit::ToolRequest tool) {
  auto receipt = co_await context.StartToolAsync(StageCommand(context, stage), std::move(tool));
  if (!receipt.Succeeded()) co_return kit::AgentResult<kit::ToolResult>::Failure(receipt.Error());
  auto outcome = co_await context.WaitForToolAsync(std::get<kit::ToolCallAccepted>(receipt.Value().outcome).call);
  if (outcome.Succeeded() && outcome.Value().outcome != kit::ToolOutcome::Succeeded) {
    co_return kit::AgentResult<kit::ToolResult>::Failure(outcome.Value().reason.value_or(kit::AgentError{
        .code = kit::ErrorCode::ProviderFailure, .message = "Presentation tool did not succeed"}));
  }
  co_return outcome;
}

bool OutlineReviewLine(std::string_view line) {
  const auto begin = line.find_first_not_of(" \t\r");
  if (begin == line.npos) return false;
  line = line.substr(begin, line.find_last_not_of(" \t\r") - begin + 1);
  return line == "Review the outline first" || line == "\xe5\x85\x88\xe5\xae\xa1\xe9\x98\x85\xe5\xa4\xa7\xe7\xba\xb2";
}

bool HasOutlineReviewRequest(std::string_view input) {
  for (auto line : input | std::views::split('\n')) {
    if (OutlineReviewLine(std::string_view(line.begin(), line.end()))) return true;
  }
  return false;
}

kit::JsonSchema SingleSlideSchema() {
  const auto string_value = [](std::int64_t min_len, std::int64_t max_len) {
    return JsonValue{JsonValue::Object{{"type", JsonValue{std::string("string")}},
        {"minLength", JsonValue{min_len}}, {"maxLength", JsonValue{max_len}}}};
  };
  JsonValue::Array layouts;
  for (const auto name : {"cover", "list", "cards", "comparison", "image", "chart", "relationship",
                          "flow", "editorial", "metrics", "section", "timeline", "table", "quote", "code"}) {
    layouts.push_back(JsonValue{std::string(name)});
  }
  JsonValue::Array chart_kinds;
  for (const auto k : {"none", "bar", "horizontal_bar", "line", "pie"}) chart_kinds.push_back(JsonValue{std::string(k)});
  JsonValue chart_point{JsonValue::Object{
      {"type", JsonValue{std::string("object")}}, {"additionalProperties", JsonValue{false}},
      {"required", JsonValue{JsonValue::Array{JsonValue{std::string("label")}, JsonValue{std::string("value")}}}},
      {"properties", JsonValue{JsonValue::Object{
          {"label", string_value(1, 96)},
          {"value", JsonValue{JsonValue::Object{{"type", JsonValue{std::string("number")}}}}}}}}}};
  JsonValue chart_obj{JsonValue::Object{
      {"type", JsonValue{std::string("object")}}, {"additionalProperties", JsonValue{false}},
      {"required", JsonValue{JsonValue::Array{
          JsonValue{std::string("kind")}, JsonValue{std::string("unit")},
          JsonValue{std::string("source")}, JsonValue{std::string("points")}}}},
      {"properties", JsonValue{JsonValue::Object{
          {"kind", JsonValue{JsonValue::Object{{"type", JsonValue{std::string("string")}}, {"enum", JsonValue{std::move(chart_kinds)}}}}},
          {"unit", string_value(0, 120)},
          {"source", string_value(0, 200)},
          {"points", JsonValue{JsonValue::Object{{"type", JsonValue{std::string("array")}}, {"items", std::move(chart_point)}}}}}}}}};
  JsonValue table_obj{JsonValue::Object{
      {"type", JsonValue{std::string("array")}},
      {"items", JsonValue{JsonValue::Object{{"type", JsonValue{std::string("array")}}, {"items", string_value(1, 200)}}}}}};
  return {JsonValue{JsonValue::Object{
      {"type", JsonValue{std::string("object")}}, {"additionalProperties", JsonValue{false}},
      {"required", JsonValue{JsonValue::Array{
          JsonValue{std::string("title")}, JsonValue{std::string("bullets")},
          JsonValue{std::string("layout")}, JsonValue{std::string("media")},
          JsonValue{std::string("table")}, JsonValue{std::string("chart")}}}},
      {"properties", JsonValue{JsonValue::Object{
          {"title", string_value(1, 200)},
          {"bullets", JsonValue{JsonValue::Object{
              {"type", JsonValue{std::string("array")}},
              {"maxItems", JsonValue{std::int64_t{6}}},
              {"items", string_value(1, 1000)}}}},
          {"layout", JsonValue{JsonValue::Object{{"type", JsonValue{std::string("string")}},
              {"enum", JsonValue{std::move(layouts)}}}}},
          {"media", string_value(0, 2000)},
          {"table", std::move(table_obj)},
          {"chart", std::move(chart_obj)}}}}}}};
}

kit::AgentResult<SlideOutline> ReadSingleSlide(const JsonValue& value) {
  JsonValue wrapped{JsonValue::Object{
      {"title", JsonValue{std::string("Slide")}},
      {"slides", JsonValue{JsonValue::Array{value}}}}};
  auto parsed = ReadPresentationOutline(wrapped);
  if (!parsed.Succeeded()) return kit::AgentResult<SlideOutline>::Failure(parsed.Error());
  return kit::AgentResult<SlideOutline>::Success(std::move(parsed.Value().slides.front()));
}

JsonValue WithBaseArtifact(JsonValue outline_json, const kit::ArtifactRef& base) {
  auto& fields = std::get<JsonValue::Object>(outline_json.value);
  fields.insert_or_assign("base_id", JsonValue{base.id.value});
  fields.insert_or_assign("base_version", JsonValue{static_cast<std::int64_t>(base.version)});
  return outline_json;
}

std::string VisualStyleGuidance(bool image_generation) {
  std::string text =
      "Design a bespoke visual palette tailored specifically to the topic, audience, and emotional tone -- do NOT reuse a generic template. "
      "Output a palette object with: "
      "name (a short evocative style name in the user's language, e.g. 'Deep Aurora', 'Warm Terracotta', 'Neo-Tokyo Cyan', 'Swiss Monochrome'), "
      "background (#RRGGBB slide canvas -- freely choose dark or light mode to match the topic), "
      "surface (#RRGGBB card/panel fill subtly contrasted from background), "
      "ink (#RRGGBB high-contrast primary text color against background), "
      "accent (#RRGGBB vivid primary highlight for key metrics, bars, timeline nodes, and table headers), "
      "accent_alt (#RRGGBB harmonious secondary accent for dual-tone contrast), "
      "cover_bg (#RRGGBB dramatic hero background for cover and section divider slides), "
      "cover_style (choose a cover geometry from: bold, split, editorial, band, frame, minimal), and "
      "font_style (choose typography: sans for modern executive/SaaS, serif for editorial/brand/humanities/luxury, mono for engineering/AI/developer talks). "
      "Be genuinely creative across different topics (e.g. obsidian + electric neon for AI/tech, cream + vermilion + serif for culture/brand, "
      "deep forest + gold for finance/sustainability, crisp ice-white + cobalt for enterprise SaaS, warm clay + plum for lifestyle). "
      "Choose a layout for each slide from 15 full-scenario layouts: "
      "cover (hero opening, 0-2 bullets), section (full-bleed chapter divider, 0-2 bullets), "
      "metrics (2-4 KPI highlight cards formatted as 'BigValue | Concise Label'), "
      "table (native structured matrix for pricing, competitor comparisons, schedules, or specs -- put 2-5 columns and 2-7 rows in table with row 0 as headers, plus 0-2 takeaway bullets), "
      "chart (real quantitative visualization -- set chart.kind to bar, horizontal_bar, line, or pie, with chart.unit, chart.source, and 2-8 exact data points from the request/sources, OR set media to a supplied dataset ID; never invent fake numbers), "
      "timeline (2-5 chronological milestones formatted as 'Phase/Date | Milestone detail'), "
      "cards (2-4 parallel pillars formatted as 'Card Title | Concise explanation'), "
      "comparison (2 side-by-side contrasts formatted as 'Option/Side | Key points'), "
      "flow (2-4 ordered process steps formatted as 'Step | Action' or concise step text), "
      "relationship (4-node feedback loop, keep nodes short), "
      "quote (keynote pull-quote or vision statement: bullets[0] is the quote, bullets[1] is the attribution), "
      "code (technical/architecture split: put concise multi-line code, CLI, or ASCII architecture diagram in media, and 2-4 'Heading | Explanation' bullets on the right), "
      "editorial (high-impact narrative/closing slide with 'Heading | Detail' points), "
      "list (structured points with optional 'Lead-in | Explanation'). "
      "For non-table slides set table to []. For non-chart slides set chart to {\"kind\":\"none\",\"unit\":\"\",\"source\":\"\",\"points\":[]}. "
      "Use 'Heading | Concise body' formatting inside cards, metrics, timeline, comparison, code, and editorial bullets for crisp visual hierarchy. "
      "Vary visual rhythm across consecutive slides and avoid repeating the same layout back-to-back. "
      "Make every title a standalone message. Set media to \"\" unless using layout image, code, or an external chart dataset. "
      "When the user attaches structured document or table data (CSV, PDF, Markdown), preserve exact figures and column headers verbatim in table/chart slides and cite the filename in chart.source.\n";
  if (image_generation) {
    text += "Use layout image when a visual metaphor or scene communicates the point better than a diagram. "
        "Give each image slide a distinct media prompt describing composition, subject and palette in English that matches your custom palette. "
        "The image service will generate the illustration. Do not use URLs or tell the user to supply images. "
        "Keep illustrated slide titles under 18 Chinese characters or 7 English words, with short supporting lines up to 22 Chinese characters or 10 English words.\n";
  } else {
    text += "Image generation is not configured. Use the other 14 native layouts.\n";
  }
  return text;
}

} // namespace

std::string PresentationTopic(std::string_view input) {
  std::string topic;
  for (auto line : input | std::views::split('\n')) {
    const std::string_view text(line.begin(), line.end());
    if (OutlineReviewLine(text)) continue;
    if (!topic.empty()) topic.push_back('\n');
    topic.append(text);
  }
  return topic;
}

kit::Async<kit::RunCompletion> RunPresentation(
    kit::RunContext context, kit::RunInput input,
    std::optional<kit::RunCheckpoint> checkpoint, std::string export_directory,
    std::optional<PresentationSkillEvidence> skill, bool image_generation) {
  if (input.artifact_action && input.artifact_action->action == ExportStagedPresentation) {
    const auto& action = *input.artifact_action;
    const auto* file_name = std::get_if<std::string>(&action.payload.value);
    auto valid = ValidatePresentationFilename(file_name ? std::string_view(*file_name) : std::string_view{});
    if (!valid.Succeeded()) co_return Completion::Failure(valid.Error());
    if (checkpoint && (checkpoint->stage != "staged-export" || checkpoint->schema_version != 1))
      co_return Completion::Failure({.code = kit::ErrorCode::Unsupported, .message = "Unknown export checkpoint"});
    if (!checkpoint) {
      auto saved = co_await context.SaveCheckpointAsync({.stage = "staged-export", .schema_version = 1});
      if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
    }
    auto exported = co_await Invoke(context, "export-staged", {
        ExportPresentation, PresentationExportArguments(action.artifact, *file_name)});
    if (!exported.Succeeded()) co_return Completion::Failure(exported.Error());
    co_return Completion::Success({.summary = "Presentation exported"});
  }
  if (input.artifact_action && input.artifact_action->action == RestylePresentation) {
    const auto& action = *input.artifact_action;
    const auto* fields = std::get_if<JsonValue::Object>(&action.payload.value);
    const auto found = fields ? fields->find("theme") : JsonValue::Object::const_iterator{};
    const auto* theme_name = fields && found != fields->end() ? std::get_if<std::string>(&found->second.value) : nullptr;
    const auto target_theme = theme_name ? ParsePresentationTheme(*theme_name) : std::nullopt;
    if (!target_theme)
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Choose a valid presentation theme"});
    if (checkpoint && (checkpoint->stage != "restyle" || checkpoint->schema_version != 1))
      co_return Completion::Failure({.code = kit::ErrorCode::Unsupported, .message = "Unknown restyle checkpoint"});
    auto preview = co_await context.Artifacts().PreviewAsync(action.artifact);
    if (!preview.Succeeded()) co_return Completion::Failure(preview.Error());
    if (!preview.Value().structured)
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidState, .message = "The staged presentation has no slide outline"});
    auto deck = ReadPresentationOutline(*preview.Value().structured);
    if (!deck.Succeeded()) co_return Completion::Failure(deck.Error());
    deck.Value().theme = *target_theme;
    deck.Value().custom_palette.reset();
    auto request = WithBaseArtifact(WritePresentationOutline(deck.Value()), action.artifact);
    if (!checkpoint) {
      auto saved = co_await context.SaveCheckpointAsync({.stage = "restyle", .schema_version = 1});
      if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
    }
    auto generated = co_await Invoke(context, "restyle-generate", {GeneratePresentation, std::move(request)});
    if (!generated.Succeeded()) co_return Completion::Failure(generated.Error());
    if (generated.Value().published_artifacts.size() != 1)
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidState, .message = "Restyle did not return one staged PPTX"});
    co_return Completion::Success({.summary = "Presentation restyled", .artifacts = generated.Value().published_artifacts});
  }
  if (input.artifact_action && input.artifact_action->action == UpdatePresentationOutline) {
    const auto& action = *input.artifact_action;
    const auto* fields = std::get_if<JsonValue::Object>(&action.payload.value);
    const auto found = fields ? fields->find("outline") : JsonValue::Object::const_iterator{};
    if (!fields || found == fields->end())
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Updated presentation outline is missing"});
    auto updated = ReadPresentationOutline(found->second);
    if (!updated.Succeeded()) co_return Completion::Failure(updated.Error());
    if (checkpoint && (checkpoint->stage != "direct-edit" || checkpoint->schema_version != 1))
      co_return Completion::Failure({.code = kit::ErrorCode::Unsupported, .message = "Unknown presentation edit checkpoint"});
    auto preview = co_await context.Artifacts().PreviewAsync(action.artifact);
    if (preview.Succeeded() && preview.Value().structured) {
      if (auto existing = ReadPresentationOutline(*preview.Value().structured); existing.Succeeded()) {
        if (!updated.Value().supplied_data) updated.Value().supplied_data = existing.Value().supplied_data;
        if (!updated.Value().custom_palette && !updated.Value().theme) {
          updated.Value().custom_palette = existing.Value().custom_palette;
          updated.Value().theme = existing.Value().theme;
        }
      }
    }
    auto request = WithBaseArtifact(WritePresentationOutline(updated.Value()), action.artifact);
    if (!checkpoint) {
      auto saved = co_await context.SaveCheckpointAsync({.stage = "direct-edit", .schema_version = 1});
      if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
    }
    auto generated = co_await Invoke(context, "direct-edit-generate", {GeneratePresentation, std::move(request)});
    if (!generated.Succeeded()) co_return Completion::Failure(generated.Error());
    if (generated.Value().published_artifacts.size() != 1)
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidState, .message = "Direct edit did not return one staged PPTX"});
    std::string summary = "Presentation updated";
    if (const auto sit = fields->find("summary"); sit != fields->end()) {
      if (const auto* text = std::get_if<std::string>(&sit->second.value);
          text && text->find_first_not_of(" \t\r\n") != std::string::npos) {
        summary = *text;
      }
    }
    co_return Completion::Success({.summary = std::move(summary), .artifacts = generated.Value().published_artifacts});
  }
  if (input.artifact_action && input.artifact_action->action == RevisePresentationSlide) {
    const auto& action = *input.artifact_action;
    const auto* fields = std::get_if<JsonValue::Object>(&action.payload.value);
    const auto slide_it = fields ? fields->find("slide") : JsonValue::Object::const_iterator{};
    const auto text_it = fields ? fields->find("text") : JsonValue::Object::const_iterator{};
    const auto* slide_num = fields && slide_it != fields->end() ? std::get_if<std::int64_t>(&slide_it->second.value) : nullptr;
    const auto* feedback = fields && text_it != fields->end() ? std::get_if<std::string>(&text_it->second.value) : nullptr;
    if (!slide_num || *slide_num < 0 || !feedback || feedback->find_first_not_of(" \t\r\n") == std::string::npos)
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Provide a slide number and revision instructions"});
    if (checkpoint && (checkpoint->stage != "revise" || checkpoint->schema_version != 1))
      co_return Completion::Failure({.code = kit::ErrorCode::Unsupported, .message = "Unknown revision checkpoint"});
    JsonValue request;
    if (checkpoint && std::holds_alternative<JsonValue::Object>(checkpoint->state.value)) {
      request = checkpoint->state;
    } else {
      auto preview = co_await context.Artifacts().PreviewAsync(action.artifact);
      if (!preview.Succeeded()) co_return Completion::Failure(preview.Error());
      if (!preview.Value().structured)
        co_return Completion::Failure({.code = kit::ErrorCode::InvalidState, .message = "The staged presentation has no slide outline"});
      auto deck_result = ReadPresentationOutline(*preview.Value().structured);
      if (!deck_result.Succeeded()) co_return Completion::Failure(deck_result.Error());
      auto deck = std::move(deck_result).Value();
      const auto current_json = EncodeJson(WritePresentationOutline(deck)).dump();
      const auto topic_hint = deck.title + "\n" + *feedback;
      if (*slide_num > 0) {
        const auto index = static_cast<std::size_t>(*slide_num - 1);
        if (index >= deck.slides.size())
          co_return Completion::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Slide index is out of range"});
        const auto previous = deck.slides[index];
        std::string instruction = "Revise ONLY slide " + std::to_string(*slide_num) + " of this presentation based on the user's feedback.\n"
            "User feedback: " + *feedback + "\n"
            "Current deck JSON:\n" + current_json + "\n"
            "Write in the same language as the deck or user feedback. Keep consistency with the rest of the deck. "
            "Choose a layout for this slide from: cover, section, metrics, table, chart, timeline, cards, comparison, flow, relationship, quote, code, editorial, list, image. "
            "For table, put 2-5 columns and 2-7 rows in table (row 0 = headers); otherwise set table to []. "
            "For chart, populate chart with kind (bar/horizontal_bar/line/pie) and exact data points from the request/deck; otherwise set chart to {\"kind\":\"none\",\"unit\":\"\",\"source\":\"\",\"points\":[]}. "
            "For code, put concise code or ASCII architecture in media. "
            "If the slide keeps its existing embedded illustration, set media to \"embedded\". Set media to \"\" otherwise.\n";
        if (!image_generation) instruction += "Image generation is not configured; do not pick layout image unless preserving an existing embedded illustration.\n";
        instruction += DescribePresentationData(deck.supplied_data, topic_hint);
        instruction += "Return a single slide JSON object with title, bullets (0 to 6 concise items), layout, media, table, and chart.";
        auto response = co_await context.CompleteAsync({.instruction = std::move(instruction), .output_schema = SingleSlideSchema()});
        if (!response.Succeeded()) co_return Completion::Failure(response.Error());
        if (!response.Value().structured)
          co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model returned no revised slide"});
        auto revised = ReadSingleSlide(*response.Value().structured);
        if (!revised.Succeeded()) co_return Completion::Failure(revised.Error());
        if (revised.Value().layout == SlideLayout::Image) {
          const bool had_embedded = previous.media && previous.media->starts_with("embedded");
          if (had_embedded && (!revised.Value().media || revised.Value().media->empty() || revised.Value().media->starts_with("embedded"))) {
            revised.Value().media = previous.media;
          } else if (!image_generation || !revised.Value().media || revised.Value().media->empty()) {
            co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model chose an image without a configured image service and prompt"});
          }
        }
        if (revised.Value().layout == SlideLayout::Chart && !ChartFor(deck, revised.Value()))
          co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model chose a chart without an available dataset"});
        deck.slides[index] = std::move(revised).Value();
      } else {
        std::string instruction = "Revise this presentation according to the user's feedback.\n"
            "User feedback: " + *feedback + "\n"
            "Current deck JSON:\n" + current_json + "\n"
            "Write in the user's language. Preserve slides that do not need changes, and keep \"embedded\" as media for unchanged illustrated slides. "
            "If the user asks for a new visual style or color scheme, invent a fresh custom palette; otherwise keep the existing palette.\n" +
            VisualStyleGuidance(image_generation) + DescribePresentationData(deck.supplied_data, topic_hint) +
            "Return a JSON object with title, palette, and slides (1 to 30 slides, up to 6 concise bullets per slide).";
        auto response = co_await context.CompleteAsync({
            .instruction = std::move(instruction),
            .output_schema = PresentationOutlineSchema(SlideLayoutField::Visual)});
        if (!response.Succeeded()) co_return Completion::Failure(response.Error());
        if (!response.Value().structured)
          co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model returned no revised presentation outline"});
        auto revised = ReadPresentationOutline(*response.Value().structured);
        if (!revised.Succeeded()) co_return Completion::Failure(revised.Error());
        if (!revised.Value().supplied_data) revised.Value().supplied_data = deck.supplied_data;
        for (std::size_t i = 0; i < revised.Value().slides.size(); ++i) {
          auto& slide = revised.Value().slides[i];
          if (slide.layout == SlideLayout::Image) {
            const bool had_embedded = i < deck.slides.size() && deck.slides[i].media && deck.slides[i].media->starts_with("embedded");
            if (had_embedded && (!slide.media || slide.media->empty() || slide.media->starts_with("embedded"))) {
              slide.media = deck.slides[i].media;
            } else if (!image_generation || !slide.media || slide.media->empty()) {
              co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model chose an image without a configured image service and prompt"});
            }
          }
          if (slide.layout == SlideLayout::Chart && !ChartFor(revised.Value(), slide))
            co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model chose a chart without an available dataset"});
        }
        deck = std::move(revised).Value();
      }
      request = WithBaseArtifact(WritePresentationOutline(deck), action.artifact);
      auto saved = co_await context.SaveCheckpointAsync({.stage = "revise", .schema_version = 1, .state = request});
      if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
    }
    auto generated = co_await Invoke(context, "revise-generate", {GeneratePresentation, std::move(request)});
    if (!generated.Succeeded()) co_return Completion::Failure(generated.Error());
    if (generated.Value().published_artifacts.size() != 1)
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidState, .message = "Revision did not return one staged PPTX"});
    co_return Completion::Success({.summary = "Presentation updated", .artifacts = generated.Value().published_artifacts});
  }
  const auto stage = checkpoint ? std::string_view(checkpoint->stage) : std::string_view{};
  if (checkpoint && (checkpoint->schema_version != 1 ||
      (stage != "brief" && stage != "draft" && stage != "outline" && stage != "review-outline" && stage != "generate"))) {
    co_return Completion::Failure({.code = kit::ErrorCode::Unsupported, .message = "Unknown presentation checkpoint"});
  }
  std::optional<std::size_t> slide_count;
  if (input.goal) {
    auto definition = co_await context.Goals().ReadDefinitionAsync(*input.goal);
    if (!definition.Succeeded()) co_return Completion::Failure(definition.Error());
    slide_count = ReleaseSlideCount(definition.Value().completion_conditions);
  }
  const bool managed = slide_count.has_value() || skill.has_value() || input.work_request.has_value() ||
      input.trigger == kit::RunTrigger::ForkComparison;
  const bool needs_brief = stage == "brief" || (!checkpoint && managed);
  const bool review_outline = managed || stage == "outline" || stage == "review-outline" ||
      (stage != "generate" && HasOutlineReviewRequest(input.input.text));
  if (!checkpoint) {
    auto saved = co_await context.SaveCheckpointAsync({.stage = needs_brief ? "brief" : "draft", .schema_version = 1});
    if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
  }
  std::optional<kit::ArtifactRef> screenshot;
  for (const auto& source : input.input.context) {
    const auto* ref = std::get_if<kit::ArtifactRef>(&source.source);
    if (!ref || !IsVerificationScreenshot(*ref)) continue;
    if (screenshot) co_return Completion::Failure({.code = kit::ErrorCode::InvalidArgument,
        .message = "Choose one implementation screenshot for this presentation"});
    screenshot = *ref;
  }

  const auto topic = review_outline ? PresentationTopic(input.input.text) : input.input.text;
  const auto data = ReadSuppliedChart(topic);
  JsonValue outline;
  if (stage == "outline" || stage == "review-outline" || stage == "generate") {
    outline = std::move(checkpoint->state);
  } else {
    auto instruction = "Draft a slide outline for this topic: " + topic + "\n";
    if (needs_brief) {
      JsonValue::Object brief_fields{{"kind", JsonValue{std::string(PresentationBrief)}}};
      if (slide_count) brief_fields.emplace("slide_count", JsonValue{static_cast<std::int64_t>(*slide_count)});
      auto brief = co_await Confirm(context, "brief", {
          .title = "Presentation brief",
          .schema = StringFields({"audience", "style", "length", "reference_notes"}),
          .presentation = JsonValue{std::move(brief_fields)}});
      if (!brief.Succeeded()) co_return Completion::Failure(brief.Error());
      instruction += "Audience: " + AnswerText(brief.Value(), "audience") +
          "\nStyle: " + AnswerText(brief.Value(), "style") +
          "\nTarget length: " + (slide_count ? std::to_string(*slide_count) : AnswerText(brief.Value(), "length")) +
          "\nUser-provided reference notes: " + AnswerText(brief.Value(), "reference_notes") + "\n";
    } else {
      instruction += "Honor any audience, style, language, length and source requirements in the request. "
          "Infer unspecified choices from the topic and supplied sources. For a general presentation, aim for 6 to 8 slides. "
          "Write in the user's language. Give each slide one takeaway and build toward a concrete next step. " +
          VisualStyleGuidance(image_generation) + DescribePresentationData(data, topic);
    }
    instruction += "Return a JSON object with title" + std::string(needs_brief ? "" : ", palette") +
        " and slides. Use 1 to 30 slides and up to 6 concise bullets per slide.";
    if (screenshot) instruction += " Put the verification conclusions on the last slide, next to the implementation screenshot.";
    if (slide_count) instruction += " Required slide count: " + std::to_string(*slide_count) + ".";
    if (skill) {
      auto layout = co_await context.ReadSkillTextForModelAsync(skill->skill, std::string(ReleaseTemplatePath));
      if (!layout.Succeeded()) co_return Completion::Failure(layout.Error());
      instruction += "\nUse the following packaged release outline template as a guide:\n" + std::move(layout).Value() +
          "\nVerification report (source material):\n" + skill->report;
    }
    auto response = co_await context.CompleteAsync({
        .instruction = std::move(instruction),
        .output_schema = PresentationOutlineSchema(needs_brief ? SlideLayoutField::Omit : SlideLayoutField::Visual)});
    if (!response.Succeeded()) co_return Completion::Failure(response.Error());
    if (!response.Value().structured) co_return Completion::Failure({
        .code = kit::ErrorCode::ProviderFailure, .message = "The model returned no structured presentation outline"});
    auto verified = ReadPresentationOutline(*response.Value().structured);
    if (!verified.Succeeded()) co_return Completion::Failure(verified.Error());
    if (slide_count && verified.Value().slides.size() != *slide_count) co_return Completion::Failure({
        .code = kit::ErrorCode::InvalidArgument, .message = "The model did not return the slide count required by this goal"});
    verified.Value().supplied_data = data;
    for (const auto& slide : verified.Value().slides) {
      if (slide.layout == SlideLayout::Chart && !ChartFor(verified.Value(), slide))
        co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model chose a chart without an available dataset"});
      if (slide.layout == SlideLayout::Image && (!image_generation || !slide.media || slide.media->empty()))
        co_return Completion::Failure({.code = kit::ErrorCode::ProviderFailure, .message = "The model chose an image without a configured image service and prompt"});
    }
    outline = std::move(*response.Value().structured);
    auto saved = co_await context.SaveCheckpointAsync({
        .stage = managed ? "outline" : review_outline ? "review-outline" : "generate", .schema_version = 1, .state = outline});
    if (!saved.Succeeded()) co_return Completion::Failure(saved.Error());
  }

  if (review_outline) {
    JsonValue::Object review{{"kind", JsonValue{std::string(PresentationOutlineReview)}}, {"outline", std::move(outline)}};
    if (screenshot) review.emplace("includes_screenshot", JsonValue{true});
    if (slide_count) review.emplace("slide_count", JsonValue{static_cast<std::int64_t>(*slide_count)});
    for (const auto& source : input.input.context) {
      const auto* ref = std::get_if<kit::SharedContextRef>(&source.source);
      if (!ref || !source.parts.empty() || source.text_range) continue;
      auto item = co_await context.Projects().ReadContextAsync(*ref);
      if (!item.Succeeded()) co_return Completion::Failure(item.Error());
      if (const auto report = ReadImportedReport(item.Value())) {
        review.emplace("report_name", JsonValue{report->name});
        review.emplace("report_summary", JsonValue{report->summary});
        break;
      }
    }
    auto approved = co_await Confirm(context, "outline", {
        .title = "Review and edit outline", .schema = PresentationOutlineSchema(SlideLayoutField::Optional),
        .presentation = JsonValue{std::move(review)}});
    if (!approved.Succeeded()) co_return Completion::Failure(approved.Error());
    outline = std::move(approved).Value();
  }
  auto approved_deck = ReadPresentationOutline(outline);
  if (!approved_deck.Succeeded()) co_return Completion::Failure(approved_deck.Error());
  if (slide_count && approved_deck.Value().slides.size() != *slide_count)
    co_return Completion::Failure({.code = kit::ErrorCode::Conflict, .message = "The approved outline does not have the goal's slide count"});
  approved_deck.Value().supplied_data = data;
  auto generated = co_await Invoke(context, "generate", {GeneratePresentation, WritePresentationOutline(approved_deck.Value())});
  if (!generated.Succeeded()) co_return Completion::Failure(generated.Error());
  if (generated.Value().published_artifacts.size() != 1) {
    co_return Completion::Failure({.code = kit::ErrorCode::InvalidState, .message = "Generation did not return one staged PPTX"});
  }
  const auto artifact = generated.Value().published_artifacts.front();
  if (input.trigger == kit::RunTrigger::ForkComparison)
    co_return Completion::Success({.summary = "Presentation candidate staged", .artifacts = {artifact}});
  if (!managed && stage != "outline")
    co_return Completion::Success({.summary = "Presentation ready to preview", .artifacts = {artifact}});
  if (!generated.Value().model_value) co_return Completion::Failure({
      .code = kit::ErrorCode::InvalidState, .message = "The staged presentation has no slide preview"});
  auto preview_outline = std::move(*generated.Value().model_value);
  JsonValue::Object preview{{"kind", JsonValue{std::string(PresentationExport)}}, {"outline", std::move(preview_outline)},
      {"directory", JsonValue{std::move(export_directory)}}, {"pptx_id", JsonValue{artifact.id.value}},
      {"pptx_version", JsonValue{static_cast<std::int64_t>(artifact.version)}}};
  if (screenshot) {
    preview.emplace("screenshot_id", JsonValue{screenshot->id.value});
    preview.emplace("screenshot_version", JsonValue{static_cast<std::int64_t>(screenshot->version)});
  }
  auto export_to = co_await Confirm(context, "destination", {
      .title = "Preview slides and choose a file name", .schema = StringFields({"file_name"}), .presentation = JsonValue{std::move(preview)}});
  if (!export_to.Succeeded()) co_return Completion::Failure(export_to.Error());

  auto exported = co_await Invoke(context, "export", {
      ExportPresentation, PresentationExportArguments(artifact, AnswerText(export_to.Value(), "file_name"))});
  if (!exported.Succeeded()) co_return Completion::Failure(exported.Error());
  if (input.task) {
    auto finished = co_await FinishProjectTask(context, *input.task, {artifact});
    if (!finished.Succeeded()) co_return Completion::Failure(finished.Error());
  }
  if (input.work_request) {
    auto reply = co_await context.Collaboration().ReplyAsync(StageCommand(context, "reply"), *input.work_request,
        {.status = kit::ReplyStatus::Succeeded, .summary = "Presentation exported", .artifacts = {artifact}});
    if (!reply.Succeeded()) co_return Completion::Failure(reply.Error());
    if (!std::holds_alternative<kit::MessageAccepted>(reply.Value().outcome)) {
      co_return Completion::Failure({.code = kit::ErrorCode::InvalidState, .message = "PPT reply is waiting for approval"});
    }
  }
  co_return Completion::Success({.summary = "Presentation exported", .artifacts = {artifact}});
}

} // namespace agentkit_preview
