#include "chat_chrome.h"
#include "side_chat.h"
#include <app_resources.h>

#include "design.h"
#include "design_surface.h"
#include "design_to_code.h"
#include "code_tools.h"
#include "code_workflow.h"
#include "presentation_view.h"
#include "preview_theme.h"
#include "preview_settings.h"
#include "preview_json.h"
#include "workspace_evidence.h"

#include <huxerui/huxerui.h>
#include <algorithm>
#include <map>

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;

struct ReviewedDesign {
  std::shared_ptr<const DesignBoard> board;
  std::optional<kit::AgentChatApprovalRef> review;
  std::optional<kit::ArtifactRef> artifact;
  kit::Revision access_revision = 0;
  bool operator==(const ReviewedDesign&) const = default;
};

using ReviewNodes = std::map<std::pair<kit::ArtifactId, kit::Revision>, std::string>;

struct DesignImpactItem {
  kit::ArtifactRef artifact;
  std::string name;
  bool approximate;
  std::vector<kit::ArtifactPart> parts;
};

struct DesignImpactReview {
  std::shared_ptr<kit::Conversation> owner;
  kit::ArtifactRef artifact;
  std::optional<kit::PartId> part;
  std::optional<std::string> diff;
};

kit::Async<DesignImpactReview> OpenDesignImpact(std::shared_ptr<kit::AgentRuntime> runtime, kit::ArtifactImpactQuery query,
    kit::ArtifactRef artifact, std::optional<kit::PartId> part, bool approximate, std::optional<File> evidence) {
  using Result = kit::AgentResult<DesignImpactReview>;
  auto record = co_await runtime->Artifacts().ReadAsync(artifact);
  if (!record.Succeeded()) co_return Result::Failure(record.Error());
  const auto& metadata = record.Value();
  if (part && std::ranges::find(metadata.parts, *part, &kit::ArtifactPart::id) == metadata.parts.end())
    co_return Result::Failure({.code = kit::ErrorCode::NotFound, .message = "This affected part is unavailable"});
  auto opening = metadata.metadata.type == "presentation/pptx"
      ? OpenPresentationReviewAsync(runtime, {metadata.session, artifact, part})
      : runtime->Sessions().OpenAsync(metadata.session);
  auto opened = co_await std::move(opening);
  if (!opened.Succeeded()) co_return Result::Failure(opened.Error());
  auto owner = std::move(opened).Value();
  const auto snapshot = owner->Snapshot();
  if (!snapshot || snapshot->summary.project != query.project ||
      std::ranges::find(snapshot->artifacts, artifact) == snapshot->artifacts.end()) {
    co_return Result::Failure({.code = kit::ErrorCode::NotFound, .message = "This affected artifact is unavailable"});
  }
  std::optional<std::string> diff;
  if (part && metadata.metadata.type == ImplementationEvidence) {
    if (!evidence) co_return Result::Failure({.code = kit::ErrorCode::Unsupported, .message = "Applied file history is unavailable"});
    auto preview = co_await PreviewAppliedFile(*evidence, metadata, *snapshot, *part);
    if (!preview.Succeeded()) co_return Result::Failure(preview.Error());
    diff = std::move(preview).Value();
  }
  auto latest = co_await runtime->Artifacts().InspectImpactAsync(std::move(query));
  if (!latest.Succeeded()) co_return Result::Failure(latest.Error());
  const auto matched = std::ranges::find(latest.Value().affected, artifact, &kit::ImpactItem::affected);
  if (matched == latest.Value().affected.end() || matched->approximate != approximate ||
      (part ? std::ranges::find(matched->parts, *part) == matched->parts.end() : !matched->parts.empty())) {
    co_return Result::Failure({.code = kit::ErrorCode::Conflict, .message = "The affected scope changed. Inspect the design node again."});
  }
  co_return Result::Success({std::move(owner), std::move(artifact), std::move(part), std::move(diff)});
}

[[huxerui::composable]]
View ReviewDesignImpact(std::shared_ptr<kit::AgentRuntime> runtime, std::shared_ptr<const DesignImpactReview> target,
    std::function<void()> close) {
  PresentationReviewPages initial;
  if (target->part) initial.emplace(std::pair{target->artifact.id, target->artifact.version}, *target->part);
  const auto pages = UseState(std::move(initial));
  kit::AgentChatOptions options{
      .navigation = {.review_request = kit::AgentChatReviewRequest{target->artifact, 1}, .review_only = true}};
  ConfigurePreviewArtifactReview(options, runtime, pages);
  if (target->diff) {
    options.renderers.artifact = [target](const kit::ArtifactPreview& preview, std::shared_ptr<kit::Conversation>,
        State<kit::AgentChatDraftSources>) -> std::optional<View> {
      if (preview.artifact != target->artifact) return {};
      return AppliedFileDiff(target->artifact, *target->part, *target->diff);
    };
  }
  auto chrome = std::make_shared<const ChatHeader>(
      [close = std::move(close)](const kit::AgentChatPage&, std::optional<View>) -> std::optional<View> {
        return Row{Button(::app::strings::ui_close_review).OnClick(close), Spacer()}.With(Padding(14.0F));
      });
  auto layout = UseEnvironment<kit::AgentChatLayoutStyle>();
  layout.content_width = 0.0F;
  return ProvideEnvironment(layout, ProvideEnvironment(ChatChrome{std::move(chrome)},
      PreviewChat(target->owner, std::move(options))));
}

} // namespace

std::optional<View> RenderDesignArtifact(const kit::ArtifactPreview& preview) {
  if (!preview.artifact.id.value.starts_with(DesignArtifactPrefix) || !preview.structured) return {};
  auto verified = ParseDesign(*preview.structured);
  if (!verified.Succeeded()) return Text(verified.Error().message);
  auto board = std::make_shared<const DesignBoard>(std::move(verified).Value());
  return ScrollView(Column{Text(board->title, TextRole::Title), Text(board->brief),
      RenderDesignSurface(board, {}, std::nullopt).Key("design-source-artboard")}
      .With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)))
      .With(Grow(), ScrollBar());
}

namespace {

const kit::JsonValue* DesignForm(const kit::InteractionSnapshot& request) {
  const auto* form = std::get_if<kit::FormRequest>(&request.body);
  const auto* data = form ? std::get_if<kit::JsonValue::Object>(&form->presentation.value) : nullptr;
  if (!data || !data->contains("kind") || !data->contains("design")) return nullptr;
  const auto* kind = std::get_if<std::string>(&data->at("kind").value);
  return kind && *kind == DesignReview ? &data->at("design") : nullptr;
}

[[huxerui::composable]]
View DesignReviewButton(std::function<void(ViewHandle)> open) {
  const auto origin = UseViewHandle();
  return Button(::app::strings::ui_review_design).With(origin).OnClick([open, origin] { open(origin); });
}

[[huxerui::composable]]
View DesignImpactButton(StringVariant label, std::function<void(ViewHandle)> open) {
  const auto origin = UseViewHandle();
  return Button(std::move(label)).With(origin).OnClick([open, origin] { open(origin); });
}

[[huxerui::composable]]
View ImplementDesignDialog(DialogContext dialog, std::shared_ptr<const DesignBoard> board,
    std::optional<kit::ArtifactRef> artifact, std::shared_ptr<const DesignCodeHandoff> handoff) {
  using namespace ::app::strings;
  const auto tasks = UseTaskScope();
  const auto clipboard = UseService<Clipboard>();
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  const auto quiet = PreviewSecondaryButton(buttons, colors);
  const auto field_style = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);

  const auto workspaces = UseState(handoff && handoff->list_workspaces ? handoff->list_workspaces()
      : std::vector<DesignCodeWorkspaceOption>{});
  const auto workspace_index = UseState(std::size_t{0});
  const auto target = UseState(DesignCodeTarget::HuxerUICpp);
  const auto output_path = UseState(TextEditingValue::FromText(
      SuggestDesignCodePath(board->title, DesignCodeTarget::HuxerUICpp)));
  const auto custom_path = UseState(false);
  const auto notes = UseState(TextEditingValue{});
  const auto busy = UseState(false);
  const auto copied = UseState(false);
  const auto error = UseState(std::string{});

  const auto current_workspaces = workspaces.Get();
  const bool code_ready = handoff && (!handoff->code_available || handoff->code_available());
  const bool can_launch = handoff && handoff->Available() && code_ready && !current_workspaces.empty() &&
      workspace_index.Get() < current_workspaces.size() && !busy.Get();

  const auto pick_folder = [tasks, handoff, workspaces, workspace_index, busy, error] {
    if (!handoff || !handoff->open_workspace_folder || busy.Get()) return;
    busy = true;
    error = "";
    tasks.Launch([handoff, workspaces, workspace_index, busy, error]() -> Task<void> {
      auto added = co_await handoff->open_workspace_folder();
      busy = false;
      if (!added.Succeeded()) { error = added.Error().message; co_return; }
      if (!added.Value()) co_return;
      auto list = handoff->list_workspaces ? handoff->list_workspaces() : std::vector<DesignCodeWorkspaceOption>{};
      std::size_t next_index = 0;
      for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i].id == added.Value()->id) { next_index = i; break; }
      }
      workspaces = std::move(list);
      workspace_index = next_index;
    });
  };

  const auto copy_scaffold = [clipboard, board, copied, error] {
    if (!clipboard) { error = "Clipboard is unavailable."; return; }
    const bool ok = clipboard->WriteText(BuildDesignHuxerUIScaffold(*board));
    if (ok) { copied = true; error = ""; }
    else error = "Could not copy scaffold to clipboard.";
  };

  const auto submit = [tasks, dialog, board, artifact, handoff, workspaces, workspace_index, target,
                       output_path, notes, busy, error, can_launch] {
    if (!can_launch) return;
    const auto list = workspaces.Get();
    const auto idx = workspace_index.Get();
    if (idx >= list.size()) return;
    busy = true;
    error = "";
    DesignToCodeRequest req{
        .workspace = list[idx].id,
        .output_path = output_path->text,
        .target = target.Get(),
        .notes = notes->text,
        .design_artifact = artifact,
    };
    tasks.Launch([dialog, board, handoff, req = std::move(req), busy, error]() mutable -> Task<void> {
      auto created = co_await handoff->start_code_session(*board, std::move(req));
      busy = false;
      if (created.Succeeded()) dialog.Dismiss();
      else error = created.Error().message;
    });
  };

  std::vector<View> body{
      Text(ui_design_implement_title, TextRole::Title),
      Text(ui_design_implement_help, TextRole::Label)
          .Style({Font::System(12.0F), colors.on_surface_variant}),
  };

  if (current_workspaces.empty()) {
    body.push_back(Text(ui_design_implement_no_workspace, TextRole::Label)
        .Style({Font::System(12.0F), colors.on_surface_variant}));
  } else {
    const auto clamped = std::min(workspace_index.Get(), current_workspaces.size() - 1);
    body.push_back(Select(current_workspaces, clamped, [](const DesignCodeWorkspaceOption& ws) {
      return Text(ws.label).LineLimit(1).Overflow(TextOverflow::Ellipsis);
    }).Label(ui_workspace).OnChanged([workspace_index](std::size_t chosen) {
      workspace_index = chosen;
    }).With(Enabled(!busy.Get())).Key("design-code-workspace"));
  }

  if (handoff && handoff->open_workspace_folder) {
    body.push_back(ProvideEnvironment(quiet, Button(ui_open_folder).OnClick(pick_folder)
        .With(Enabled(!busy.Get())).Key("design-code-open-folder")));
  }

  const std::vector<std::pair<DesignCodeTarget, StringVariant>> stacks{
      {DesignCodeTarget::HuxerUICpp, ui_design_code_stack_huxerui},
      {DesignCodeTarget::ReactTsx, ui_design_code_stack_react},
  };
  const std::size_t stack_index = target.Get() == DesignCodeTarget::ReactTsx ? 1U : 0U;
  body.push_back(Select(stacks, stack_index, [](const auto& item) { return Text(item.second); })
      .Label(ui_design_code_stack).OnChanged([target, output_path, custom_path, title = board->title](std::size_t idx) {
        const auto next = idx == 1U ? DesignCodeTarget::ReactTsx : DesignCodeTarget::HuxerUICpp;
        target = next;
        if (!custom_path.Get()) {
          output_path = TextEditingValue::FromText(SuggestDesignCodePath(title, next));
        }
      }).With(Enabled(!busy.Get())).Key("design-code-stack"));

  body.push_back(ProvideEnvironment(field_style, TextField(output_path)
      .Label(ui_design_code_output_path).Variant(TextFieldVariant::Outlined)
      .OnChanged([output_path, custom_path](const TextEditingValue& v) {
        output_path = v;
        custom_path = true;
      }).With(Enabled(!busy.Get())).Key("design-code-path")));

  body.push_back(ProvideEnvironment(field_style, TextField(notes)
      .Label(ui_design_code_notes).Variant(TextFieldVariant::Outlined)
      .LineLimits(TextFieldLineLimits::MultiLine(2, 4))
      .OnChanged([notes](const TextEditingValue& v) { notes = v; })
      .With(Enabled(!busy.Get())).Key("design-code-notes")));

  if (!code_ready) {
    body.push_back(Text(ui_add_a_model_to_use_the_code, TextRole::Label)
        .Style({Font::System(12.0F), colors.error}));
  }
  if (copied.Get()) {
    body.push_back(Text(ui_design_code_scaffold_copied, TextRole::Label)
        .Style({Font::System(12.0F), colors.primary}));
  }
  if (!error->empty()) {
    body.push_back(Text(error.Get(), TextRole::Label).Style({Font::System(12.0F), colors.error}));
  }

  std::vector<View> footer{
      ProvideEnvironment(quiet, Button(ui_design_copy_cpp_scaffold).OnClick(copy_scaffold)
          .With(Enabled(!busy.Get())).Key("design-code-copy-scaffold")),
      Spacer(),
      ProvideEnvironment(quiet, Button(ui_cancel).OnClick([dialog] { dialog.Dismiss(); })
          .With(Enabled(!busy.Get()))),
      ProvideEnvironment(PreviewPrimaryButton(buttons, colors),
          Button(ui_design_implement_launch).OnClick(submit).With(Enabled(can_launch))
              .Key("design-code-launch")),
  };
  body.push_back(Row(std::move(footer)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));

  return Column(std::move(body)).With(Frame{.width = 480.0F}, Padding(20.0F), Spacing(10.0F),
      CrossAlign(CrossAxisAlignment::Stretch)).Key("design-implement-dialog");
}

[[huxerui::composable]]
View InlineDesign(kit::ArtifactRef ref, std::shared_ptr<kit::Conversation> conversation, kit::Revision access,
    bool latest, std::function<void(ViewHandle)> open, std::shared_ptr<const DesignCodeHandoff> code_handoff) {
  using namespace ::app::strings;
  const auto tasks = UseTaskScope();
  const auto dialogs = UseDialog();
  const auto origin = UseViewHandle();
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto loaded = UseState(std::shared_ptr<const DesignBoard>{});
  const auto feedback = UseState(false);
  const auto selected = UseState(std::string{});
  const auto note = UseState(TextEditingValue{});
  const auto error = UseState(std::string{});
  const auto busy = UseState(false);
  Lifecycle([tasks, conversation, ref, loaded, error, selected, feedback] {
    loaded = nullptr;
    error = "";
    selected = "";
    feedback = false;
    auto handle = tasks.Launch([conversation, ref, loaded, error]() -> Task<void> {
      auto preview = co_await conversation->PreviewArtifactAsync(ref);
      if (!preview.Succeeded()) { error = preview.Error().message; co_return; }
      if (!preview.Value().structured) { error = "Design version has no artboard."; co_return; }
      auto board = ParseDesign(*preview.Value().structured);
      if (!board.Succeeded()) { error = board.Error().message; co_return; }
      loaded = std::make_shared<const DesignBoard>(std::move(board).Value());
    });
    return [handle] { handle.Cancel(); };
  }, conversation, ref, access);
  const auto submit = [tasks, conversation, ref, selected, note, error, busy, feedback](bool redraw) {
    if (busy.Get()) return;
    const auto part = redraw ? std::string{} : selected.Get();
    const auto text = redraw ? std::string{} : note->text;
    if (!redraw && text.find_first_not_of(" \r\n\t") == std::string::npos) return;
    busy = true;
    error = "";
    tasks.Launch([conversation, ref, part, text, redraw, busy, error, feedback, note, selected]() -> Task<void> {
      auto sent = co_await conversation->DispatchArtifactActionAsync(kit::NewCommandId(),
          {ref, std::string(redraw ? DesignRedesign : DesignFeedback), DecodeJson({{"text", text}, {"part", part}})});
      busy = false;
      if (!sent.Succeeded()) { error = sent.Error().message; co_return; }
      feedback = false;
      note = TextEditingValue{};
      selected = "";
    });
  };
  const auto board = loaded.Get();
  std::vector<View> children;
  if (board) {
    children.push_back(Row{
        Image(::app::images::design).Tint(colors.primary).With(Frame{.width = 16.0F, .height = 16.0F}),
        Text(board->title, TextRole::Title).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
        Text(StringVariant::Format(ui_version_0, ref.version), TextRole::Label),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
    children.push_back(RenderDesignSurface(board, feedback.Get() ? selected.Get() : std::string{}, std::nullopt,
        feedback.Get() ? std::function<void(std::string)>{[selected](std::string id) { selected = std::move(id); }}
                       : std::function<void(std::string)>{}));
    const auto quiet = PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors);
    std::vector<View> actions;
    if (latest && !feedback.Get())
      actions.push_back(Button(ui_design_feedback).OnClick([feedback] { feedback = true; }).Key("design-feedback"));
    actions.push_back(Button(ui_design_redesign).OnClick([submit] { submit(true); })
        .With(Enabled(!busy.Get())).Key("design-redesign"));
    const auto details_key = "artifact-review-action/Review artifact v" + std::to_string(ref.version);
    actions.push_back(Button(ui_design_open).OnClick([open, origin] { open(origin); })
        .With(Semantics{.identifier = details_key}).Key(details_key));
    if (code_handoff && code_handoff->Available()) {
      actions.push_back(Button(ui_design_implement_in_workspace).OnClick([dialogs, board, ref, code_handoff] {
        ShowPreviewDialog(dialogs, DialogFactory{[board, ref, code_handoff](DialogContext dialog) {
          return ImplementDesignDialog(dialog, board, ref, code_handoff);
        }});
      }).Key("design-inline-implement"));
    }
    children.push_back(ProvideEnvironment(quiet, Flow(std::move(actions)).With(Spacing(8.0F))));
    if (latest && feedback.Get()) {
      std::vector<std::pair<std::string, StringVariant>> scopes{{"", ui_design_whole}};
      for (const auto& node : board->nodes) {
        const auto label = (node.kind == "Stack" || node.kind == "Split" || node.kind == "Tabs" || node.kind == "Modal")
            ? ui_design_region_label : ui_design_component_label;
        scopes.emplace_back(node.id, StringVariant::Format(label, node.label.empty() ? node.id : node.label));
      }
      const auto found = std::ranges::find(scopes, selected.Get(), &decltype(scopes)::value_type::first);
      const auto index = found == scopes.end() ? 0U : static_cast<std::size_t>(found - scopes.begin());
      children.push_back(Select(scopes, index, [](const auto& scope) { return Text(scope.second); })
          .Label(ui_design_feedback_target).OnChanged([selected, scopes](std::size_t item) { selected = scopes.at(item).first; })
          .Key("design-feedback-target"));
      children.push_back(TextField(note.Get()).Label(ui_design_feedback_text).Variant(TextFieldVariant::Outlined)
          .LineLimits(TextFieldLineLimits::MultiLine(2, 4)).OnChanged([note](const auto& text) { note = text; })
          .Key("design-feedback-text"));
      children.push_back(Row{Spacer(), ProvideEnvironment(quiet,
          Button(ui_cancel).OnClick([feedback, selected, note] { feedback = false; selected = ""; note = TextEditingValue{}; })),
          ProvideEnvironment(PreviewPrimaryButton(quiet, colors), Button(ui_design_send_feedback).OnClick([submit] { submit(false); })
              .With(Enabled(!busy.Get() && note->text.find_first_not_of(" \r\n\t") != std::string::npos)).Key("design-feedback-send")),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
    }
  }
  if (!error->empty()) children.push_back(Text(error.Get(), TextRole::Label));
  else if (!board) children.push_back(Text(ui_reading_the_source_version, TextRole::Label));
  return Column(std::move(children)).With(origin, Spacing(9.0F), Padding(12.0F), CrossAlign(CrossAxisAlignment::Stretch),
      CornerRadius(10.0F), Border{colors.outline}, Background(colors.surface)).Key("design-inline");
}

class DesignReviewColumns final : public Layout<DesignReviewColumns> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    auto& artboard = node.ChildAt(0);
    auto& layers = node.ChildAt(1);
    const auto width = constraints.ConstrainWidth(constraints.HasBoundedWidth() ? constraints.max_width : 1160.0F);
    const bool split = width >= 680.0F;
    constexpr float gap = 16.0F;
    constexpr float layers_width = 222.0F;
    const float board_width = split ? width - layers_width - gap : width;
    const auto board_size = context.Measure(artboard, constraints.Loose().TightWidth(board_width));
    const auto layers_size = context.Measure(layers, constraints.Loose().TightWidth(split ? layers_width : width));
    const auto height = split ? std::max(board_size.height, layers_size.height) : board_size.height + gap + layers_size.height;
    return LayoutResult{}.SetSize(constraints.Constrain({width, height})).Place(artboard, {})
        .Place(layers, split ? Point{board_width + gap, 0} : Point{0, board_size.height + gap});
  }
};

[[huxerui::composable]]
View DesignDetails(const ReviewedDesign& design, const std::vector<kit::ArtifactRef>& versions, std::string selected,
                   const std::function<void(std::string)>& select, const std::function<void()>& close,
                   const std::function<void(kit::ArtifactRef)>& open,
                   const std::function<void(bool)>& decide, bool pending, bool busy, std::string error,
                   std::function<void()> inspect, std::function<void()> restore, std::vector<View> impact,
                   std::optional<View> source_actions, bool detached, std::function<void()> detach,
                   std::function<void()> implement_in_code) {
  if (!design.board) return Spacer();
  const auto& board = *design.board;
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  auto quiet = UseEnvironment<ButtonStyle>();
  quiet.background = Color::Transparent();
  quiet.label_style = {Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant};
  quiet.padding = EdgeInsets::Symmetric(6.0F, 4.0F);
  quiet.minimum_height = 30.0F;
  std::vector<View> navigation;
  if (detached) {
    navigation.push_back(Button(::app::strings::ui_close_review).OnClick(close));
    navigation.push_back(Spacer());
  } else {
    navigation.push_back(PreviewBackAction(::app::strings::ui_back_to_conversation, close, theme).Key("back-to-conversation"));
    navigation.push_back(Text(board.title, TextRole::Title)
        .Style({Font::System(19.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
        .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow(), Tooltip(board.title)));
  }
  if (detach) navigation.push_back(PreviewChromeAction(::app::images::open_external, ::app::strings::ui_open_in_new_window,
      std::move(detach), theme).Key("review-open-in-new-window"));
  std::vector<View> revisions;
  std::vector<View> decisions;
  if (design.artifact) {
    const auto current = std::ranges::find(versions, *design.artifact);
    if (current != versions.end() && current != versions.begin()) {
      revisions.push_back(Button(::app::strings::ui_older_design).OnClick([open, prior = *std::prev(current)] { open(prior); }));
    }
    if (current != versions.end() && std::next(current) != versions.end()) {
      revisions.push_back(Button(::app::strings::ui_newer_design).OnClick([open, after = *std::next(current)] { open(after); }));
    }
    if (restore) revisions.push_back(Button(::app::strings::ui_restore_previous_version).OnClick(std::move(restore)).With(Enabled(!busy)));
    navigation.push_back(Text(StringVariant::Format(::app::strings::ui_version_0, design.artifact->version), TextRole::Label)
        .Style({Font::System(12.0F), colors.on_surface_variant}));
  } else if (pending) {
    decisions.push_back(ProvideEnvironment(quiet, Button(::app::strings::ui_dismiss_draft)
        .OnClick([decide] { decide(false); }).With(Enabled(!busy))));
    decisions.push_back(ProvideEnvironment(PreviewPrimaryButton(UseEnvironment<ButtonStyle>(), colors),
        Button(::app::strings::ui_approve_design).OnClick([decide] { decide(true); }).With(Enabled(!busy))));
  } else {
    navigation.push_back(Text(::app::strings::ui_review_closed, TextRole::Label));
  }

  std::vector<View> details;
  if (detached) details.push_back(Text(board.title, TextRole::Title)
      .Style({Font::System(27.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}));
  details.push_back(Text(board.brief).Style({Font::System(13.0F), colors.on_surface_variant}));
  std::vector<View> nodes;
  for (const auto& node : board.nodes) {
    const bool active = node.id == selected;
    const auto activate = [select, id = node.id] { select(id); };
    nodes.push_back(Row{
        Image((node.kind == "Stack" || node.kind == "Split" || node.kind == "Tabs" || node.kind == "Modal") ?
            ::app::images::layers : ::app::images::design).Tint(colors.on_surface_variant)
            .With(Frame{.width = 13.0F, .height = 13.0F}),
        Text(node.label.empty() ? node.id : node.label).Style({Font::System(12.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Regular),
            active ? colors.on_primary_container : colors.on_surface})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
    }.OnClick(activate).On<ViewEvents::KeyDown>([activate](const KeyEvent& event) {
      if (event.key != Key::Enter && event.key != Key::Space) return false;
      if (!event.repeat) activate();
      return true;
    }).With(Frame{.min_height = 30.0F}, Padding(EdgeInsets::Symmetric(8.0F, 3.0F)), Spacing(7.0F),
        CrossAlign(CrossAxisAlignment::Center), CornerRadius(6.0F), Focusable{}, PointerCursor(PointerCursorKind::Hand),
        PreviewRowIndication(theme, 6.0F), Background(active ? colors.primary_container : Color::Transparent()),
        Tooltip(node.label), Semantics{.role = SemanticRole::Button, .label = node.label, .selected = active})
        .Key("design-node/" + node.id));
  }
  std::vector<View> inspector{
      Text(::app::strings::ui_design_layers, TextRole::Label)
          .Style({Font::System(12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface_variant})
          .With(Padding(EdgeInsets::Symmetric(8.0F, 0.0F))),
      ScrollView(Column(std::move(nodes)).With(CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Frame{.max_height = 210.0F}, ScrollBar()).Key("design-layers-list"),
  };
  const auto node = std::ranges::find(board.nodes, selected, &DesignNode::id);
  if (node != board.nodes.end()) {
    inspector.push_back(Divider());
    inspector.push_back(Column{
        Text(node->label).Style({Font::System(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
        Text(node->note).Style({Font::System(12.0F), colors.on_surface_variant}),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch), Padding(EdgeInsets::Symmetric(8.0F, 0.0F)))
        .Key("design-selection/" + node->id));
  }
  if (source_actions) inspector.push_back(ProvideEnvironment(quiet, std::move(*source_actions)));
  if (inspect) inspector.push_back(ProvideEnvironment(quiet, Button(::app::strings::ui_inspect_impact).OnClick(std::move(inspect))));
  if (implement_in_code) {
    inspector.push_back(Divider());
    inspector.push_back(ProvideEnvironment(PreviewPrimaryButton(UseEnvironment<ButtonStyle>(), colors),
        Button(::app::strings::ui_design_implement_in_workspace).OnClick(std::move(implement_in_code))
            .Key("design-review-implement")));
  }
  details.push_back(DesignReviewColumns{
      RenderDesignSurface(design.board, selected, std::nullopt, select).With(Padding(14.0F), CornerRadius(10.0F),
          Border{colors.outline}, Background(colors.surface_container_low)).Key("design-review-artboard"),
      Column(std::move(inspector)).With(Spacing(8.0F), Padding(10.0F), CrossAlign(CrossAxisAlignment::Stretch),
          CornerRadius(10.0F), Border{colors.outline}, Background(colors.surface_container)).Key("design-inspector"),
  });
  if (!revisions.empty()) details.push_back(ProvideEnvironment(quiet, Flow(std::move(revisions)).With(Spacing(7.0F))));
  details.insert(details.end(), impact.begin(), impact.end());
  std::vector<View> page{
      ProvideEnvironment(quiet, Row(std::move(navigation)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))),
      ScrollView(Column(std::move(details)).With(Spacing(13.0F), CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Grow(), ScrollBar()).Key("design-review-scroll"),
  };
  if (!error.empty()) page.push_back(Text(std::move(error), TextRole::Label));
  if (!decisions.empty()) {
    page.push_back(Divider());
    auto actions = Row(std::move(decisions)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
    page.push_back(Row{Spacer(), std::move(actions)});
  }
  const auto viewport_class = UseViewportClass();
  const float gutter = viewport_class == ViewportClass::Compact ? 14.0F : viewport_class == ViewportClass::Medium ? 21.0F : 36.0F;
  return Column(std::move(page)).With(Grow(), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch),
      Padding(EdgeInsets::Symmetric(gutter, 18.0F))).Key("design-review-content");
}

} // namespace

[[huxerui::composable]]
View DesignChat(std::shared_ptr<kit::Conversation> conversation, std::shared_ptr<kit::AgentRuntime> runtime,
                kit::AgentChatOptions base_options, std::optional<DesignReviewLocation> window_review,
                std::optional<File> evidence, std::shared_ptr<const DesignCodeHandoff> code_handoff) {
  const auto tasks = UseTaskScope();
  const auto dialogs = UseDialog();
  const auto application = UseApplication();
  const auto window = UseWindow();
  const auto snapshot = UseState(conversation->Snapshot());
  const auto review = UseState(ReviewedDesign{});
  const auto selected = UseState(std::string{});
  const auto review_nodes = UseState(ReviewNodes{});
  const auto error = UseState(std::string{});
  const auto impact = UseState(std::shared_ptr<const std::vector<DesignImpactItem>>{});
  const auto impact_message = UseState(std::string{});
  const auto linked_impact = UseState(std::shared_ptr<const DesignImpactReview>{});
  const auto impact_focus = UseState(std::optional<ViewHandle>{});
  const auto restore_impact_focus = UseState(false);
  const auto busy = UseState(false);
  const auto request_id = UseState(std::uint64_t{0});
  const auto source_focus = UseState(std::optional<ViewHandle>{});
  const auto return_focus = UseState(std::optional<ViewHandle>{});
  const auto latest_focus = UseViewHandle();
  const auto local_composer_focus = UseViewHandle();
  const auto composer_focus = base_options.composer.focus.value_or(local_composer_focus);
  const auto local_sources = UseState(kit::AgentChatDraftSources{});
  const auto draft_sources = base_options.composer.sources.value_or(local_sources);
  Lifecycle([conversation, snapshot, error, tasks] {
    auto subscription = std::make_shared<std::optional<kit::Subscription>>();
    auto observe = tasks.Launch([conversation, snapshot, subscription, error]() -> Task<void> {
      auto result = co_await conversation->ObserveAsync([snapshot, error](auto update) {
        if (update.Succeeded()) snapshot = std::move(update).Value();
        else { snapshot = std::shared_ptr<const kit::SessionSnapshot>{}; error = update.Error().message; }
      });
      if (result.Succeeded()) *subscription = std::move(result).Value();
      else { snapshot = std::shared_ptr<const kit::SessionSnapshot>{}; error = result.Error().message; }
    });
    return [observe, subscription] { observe.Cancel(); subscription->reset(); };
  }, conversation);

  const auto close = [review, error, impact, impact_message, request_id, source_focus, return_focus, window,
                      detached = window_review.has_value()] {
    if (detached) { window.Close(); return; }
    request_id += 1;
    review = ReviewedDesign{};
    error = "";
    impact = nullptr;
    impact_message = "";
    return_focus = source_focus.Get();
  };
  Lifecycle([return_focus, latest_focus] {
    if (const auto origin = return_focus.Get()) {
      return_focus = std::nullopt;
      if (!origin->RequestFocus(true)) latest_focus.RequestFocus(true);
    }
  }, return_focus.Get());
  Lifecycle([restore_impact_focus, impact_focus] {
    if (!restore_impact_focus.Get()) return;
    restore_impact_focus = false;
    if (const auto origin = impact_focus.Get()) origin->RequestFocus(true);
    impact_focus = std::nullopt;
  }, restore_impact_focus.Get());
  const auto show_published = [review, selected, review_nodes, error](const kit::ArtifactPreview& item) {
    if (!item.structured) { error = "Design version has no artboard."; return; }
    auto board = ParseDesign(*item.structured);
    if (!board.Succeeded()) { error = board.Error().message; return; }
    auto value = std::make_shared<const DesignBoard>(std::move(board).Value());
    const auto& nodes = review_nodes.Get();
    const auto saved = nodes.find({item.artifact.id, item.artifact.version});
    const auto& node = saved == nodes.end() ? selected.Get() : saved->second;
    selected = std::ranges::find(value->nodes, node, &DesignNode::id) == value->nodes.end()
        ? value->nodes.front().id : node;
    review = ReviewedDesign{.board = std::move(value), .artifact = item.artifact, .access_revision = item.access_revision};
    error = "";
  };
  const auto open = [conversation, tasks, show_published, error, impact, impact_message, request_id](kit::ArtifactRef ref) {
    const auto ticket = request_id.Get() + 1;
    request_id = ticket;
    impact = nullptr;
    impact_message = "";
    tasks.Launch([conversation, show_published, error, request_id, ticket, ref = std::move(ref)]() -> Task<void> {
      auto item = co_await conversation->PreviewArtifactAsync(ref);
      if (ticket != request_id.Get()) co_return;
      if (!item.Succeeded()) { error = item.Error().message; co_return; }
      show_published(item.Value());
    });
  };
  Lifecycle([window_review, snapshot, review, selected, error, open] {
    if (!window_review) return;
    selected = window_review->node;
    if (const auto* artifact = std::get_if<kit::ArtifactRef>(&window_review->source)) { open(*artifact); return; }
    const auto& approval = std::get<kit::AgentChatApprovalRef>(window_review->source);
    const auto current = snapshot.Get();
    if (!current) { error = "Conversation unavailable"; return; }
    const auto found = std::ranges::find(current->interactions, approval.id, &kit::InteractionSnapshot::id);
    const auto* document = found != current->interactions.end() && found->version == approval.version ? DesignForm(*found) : nullptr;
    if (!document) { error = "Design review unavailable"; return; }
    auto parsed = ParseDesign(*document);
    if (!parsed.Succeeded()) { error = parsed.Error().message; return; }
    auto board = std::make_shared<const DesignBoard>(std::move(parsed).Value());
    if (std::ranges::find(board->nodes, selected.Get(), &DesignNode::id) == board->nodes.end()) selected = board->nodes.front().id;
    review = ReviewedDesign{.board = std::move(board), .review = approval};
  }, conversation, window_review);
  const auto current = snapshot.Get();
  std::function<void()> inspect;
  std::vector<View> affected;
  if (current && current->summary.project && review->artifact && !selected->empty()) {
    const kit::SourceSlice source{*review->artifact, {kit::PartId{selected.Get()}}};
    const kit::ArtifactImpactQuery query{*current->summary.project, {{source, {}, kit::SourceChangeKind::Modified}}};
    inspect = [runtime, tasks, impact, impact_message, request_id, query] {
      const auto ticket = request_id.Get() + 1;
      request_id = ticket;
      impact = nullptr;
      impact_message = "Checking affected artifacts";
      tasks.Launch([runtime, impact, impact_message, request_id, ticket, query]() -> Task<void> {
        auto matches = co_await runtime->Artifacts().InspectImpactAsync(query);
        if (request_id.Get() != ticket) co_return;
        if (!matches.Succeeded()) { impact_message = matches.Error().message; co_return; }
        std::vector<DesignImpactItem> rows;
        for (const auto& item : matches.Value().affected) {
          auto record = co_await runtime->Artifacts().ReadAsync(item.affected);
          if (request_id.Get() != ticket) co_return;
          if (!record.Succeeded()) continue;
          DesignImpactItem row{item.affected, record.Value().metadata.name, item.approximate};
          const auto& parts = record.Value().parts;
          for (std::size_t index = 0; index < parts.size(); ++index) {
            const auto& part = parts[index];
            if (std::ranges::find(item.parts, part.id) == item.parts.end()) continue;
            auto label = part.label;
            if (record.Value().metadata.type == "presentation/pptx")
              label = "slide " + std::to_string(index + 1) + " / " + label;
            row.parts.push_back({part.id, std::move(label)});
          }
          if (item.parts.empty() || !row.parts.empty()) rows.push_back(std::move(row));
        }
        impact_message = rows.empty() ? "No visible artifacts depend on this node" : "";
        impact = std::make_shared<const std::vector<DesignImpactItem>>(std::move(rows));
      });
    };
    const auto open_affected = [runtime, tasks, request_id, impact, impact_message, linked_impact, impact_focus, query, evidence](
        kit::ArtifactRef artifact, std::optional<kit::PartId> part, bool approximate, ViewHandle origin) {
      const auto ticket = request_id.Get() + 1;
      request_id = ticket;
      impact_message = "Opening affected artifact";
      tasks.Launch([runtime, query, artifact = std::move(artifact), part = std::move(part), approximate, evidence, origin,
                    request_id, ticket, impact, impact_message, linked_impact, impact_focus]() -> Task<void> {
        auto reviewed = co_await OpenDesignImpact(runtime, query, artifact, part, approximate, evidence);
        if (request_id.Get() != ticket) co_return;
        if (!reviewed.Succeeded()) {
          impact = nullptr;
          impact_message = reviewed.Error().message;
          co_return;
        }
        impact_message = "";
        impact_focus = origin;
        linked_impact = std::make_shared<const DesignImpactReview>(std::move(reviewed).Value());
      });
    };
    if (const auto rows = impact.Get()) {
      for (const auto& row : *rows) {
        auto title = row.name + "  v" + std::to_string(row.artifact.version);
        if (row.approximate) title += " (approximate scope)";
        affected.push_back(Text(std::move(title), TextRole::Label));
        const auto link = [open_affected, artifact = row.artifact, approximate = row.approximate](std::optional<kit::PartId> part) {
          return [open_affected, artifact, approximate, part = std::move(part)](ViewHandle origin) {
            open_affected(artifact, part, approximate, std::move(origin));
          };
        };
        const auto key = "design-impact/" + row.artifact.id.value + "/" + std::to_string(row.artifact.version);
        if (row.parts.empty()) affected.push_back(DesignImpactButton(StringVariant::Format(::app::strings::ui_review_0, row.name), link({})).Key(key));
        for (const auto& part : row.parts) {
          affected.push_back(DesignImpactButton(StringVariant::Format(::app::strings::ui_review_0, part.label), link(part.id)).Key(key + "/" + part.id.value));
        }
      }
    }
    if (!impact_message->empty()) affected.push_back(Text(impact_message.Get(), TextRole::Label));
  }
  const auto* observed_review = static_cast<const kit::InteractionSnapshot*>(nullptr);
  if (current && review->review) {
    auto finding = std::ranges::find(current->interactions, review->review->id, &kit::InteractionSnapshot::id);
    if (finding != current->interactions.end()) observed_review = &*finding;
  }
  const bool pending = observed_review && observed_review->state == kit::InteractionState::Pending &&
      observed_review->version == review->review->version;
  const auto decide = [conversation, tasks, busy, error, close, approval = review->review, pending,
                       detached = window_review.has_value()](bool approve) {
    if (busy.Get() || !approval || !pending) return;
    busy = true;
    tasks.Launch([conversation, busy, error, binding = *approval, approve, close, detached]() -> Task<void> {
      kit::InteractionReply answer{.id = binding.id, .expected_version = binding.version};
      if (approve) answer.response = kit::JsonValue{true};
      else answer.response = kit::DismissForm{};
      auto submitted = co_await conversation->SubmitAsync(kit::NewCommandId(), std::move(answer));
      busy = false;
      if (submitted.Succeeded()) { if (!detached) close(); }
      else error = submitted.Error().message;
    });
  };

  std::vector<kit::ArtifactRef> versions;
  if (current) {
    for (const auto& artifact : current->artifacts) {
      if (!artifact.id.value.starts_with(DesignArtifactPrefix)) continue;
      if (review->artifact && artifact.id != review->artifact->id) continue;
      versions.push_back(artifact);
    }
  }

  auto options = base_options;
  options.renderers.artifact = [fallback = base_options.renderers.artifact](const kit::ArtifactPreview& item,
      std::shared_ptr<kit::Conversation> session, State<kit::AgentChatDraftSources> draft) -> std::optional<View> {
    if (auto design = RenderDesignArtifact(item)) return design;
    return fallback ? fallback(item, std::move(session), draft) : std::nullopt;
  };
  if (options.navigation.review_only) return PreviewChat(conversation, std::move(options));
  options.renderers.block = [snapshot, open, source_focus, code_handoff, fallback = base_options.renderers.block](const kit::Message& message,
      const kit::ContentBlock& block, std::shared_ptr<kit::Conversation> session) -> std::optional<View> {
    const auto* artifact = std::get_if<kit::ArtifactBlock>(&block.body);
    if (!artifact || !artifact->artifact.id.value.starts_with(DesignArtifactPrefix) || message.author == kit::MessageAuthor::User)
      return fallback ? fallback(message, block, std::move(session)) : std::nullopt;
    const auto current = snapshot.Get();
    if (!current) return {};
    const auto latest = std::ranges::none_of(current->artifacts, [&](const auto& ref) {
      return ref.id == artifact->artifact.id && ref.version > artifact->artifact.version;
    });
    return InlineDesign(artifact->artifact, std::move(session), current->access_revision, latest,
        [open, source_focus, ref = artifact->artifact](ViewHandle origin) {
          source_focus = origin;
          open(ref);
        }, code_handoff).Key("design-inline/" + artifact->artifact.id.value + "/" + std::to_string(artifact->artifact.version));
  };
  options.navigation.open_artifact_review = [show_published, source_focus, request_id, impact, impact_message,
      fallback = base_options.navigation.open_artifact_review](const kit::ArtifactPreview& item, std::optional<ViewHandle> origin) {
    if (item.type != DesignArtifactType) return fallback && fallback(item, std::move(origin));
    request_id += 1;
    source_focus = std::move(origin);
    impact = nullptr;
    impact_message = "";
    show_published(item);
    return true;
  };
  options.renderers.form = [review, selected, error, impact, impact_message, request_id, source_focus](
      const kit::InteractionSnapshot& request, std::shared_ptr<kit::Conversation>) -> std::optional<View> {
    const auto* document = DesignForm(request);
    if (!document) return {};
    auto parsed = ParseDesign(*document);
    if (!parsed.Succeeded()) return Text(parsed.Error().message);
    return DesignReviewButton([review, selected, error, impact, impact_message, request_id, source_focus,
        board = std::make_shared<const DesignBoard>(std::move(parsed).Value()), binding = kit::AgentChatApprovalRef{request.id, request.version}](ViewHandle origin) {
      request_id += 1;
      source_focus = std::move(origin);
      selected = board->nodes.front().id;
      review = ReviewedDesign{.board = board, .review = binding};
      error = "";
      impact = nullptr;
      impact_message = "";
    });
  };
  options.composer.sources = draft_sources;
  options.composer.focus = composer_focus;

  std::vector<View> conversation_page;
  const bool latest_in_history = !versions.empty() && std::ranges::any_of(current->messages, [&](const auto& message) {
    return std::ranges::any_of(message.blocks, [&](const auto& block) {
      const auto* artifact = std::get_if<kit::ArtifactBlock>(&block.body);
      return artifact && artifact->artifact == versions.back();
    });
  });
  if (!versions.empty() && !latest_in_history) conversation_page.push_back(
      Button(::app::strings::ui_open_latest_design).With(latest_focus).OnClick([open, latest_focus, source_focus, current = versions.back()] {
        source_focus = latest_focus;
        open(current);
      }));
  if (!error->empty()) conversation_page.push_back(Text(error.Get(), TextRole::Label));
  conversation_page.push_back(PreviewChat(conversation, std::move(options)).With(Grow()));
  const auto select = [selected, review_nodes, artifact = review->artifact, impact, impact_message, request_id](std::string id) {
    request_id += 1;
    if (artifact) {
      auto nodes = review_nodes.Get();
      nodes.insert_or_assign({artifact->id, artifact->version}, id);
      review_nodes = std::move(nodes);
    }
    selected = std::move(id);
    impact = nullptr;
    impact_message = "";
  };
  std::optional<View> source_actions;
  if (current && review->artifact && !selected->empty()) {
    kit::SourceSlice source{*review->artifact, {kit::PartId{selected.Get()}}};
    std::function<void()> return_to_draft;
    if (!window_review) return_to_draft = [close, return_focus, composer_focus, request_id, ticket = request_id.Get()] {
      if (request_id.Get() != ticket) return;
      close();
      return_focus = composer_focus;
    };
    source_actions = PreviewSourceActions(conversation, std::move(source), draft_sources, std::move(return_to_draft))
        .Key(review->artifact->id.value + "/" + std::to_string(review->artifact->version) + "/" + selected.Get());
  }
  std::function<void()> restore;
  if (current && review->artifact) {
    auto request = DesignRevertRequest(*current, *review->artifact);
    if (request) {
      restore = [runtime, tasks, busy, error, close, request_id, request = std::move(*request)] {
        if (busy.Get()) return;
        busy = true;
        const auto ticket = request_id.Get();
        tasks.Launch([runtime, busy, error, close, request_id, ticket, request]() -> Task<void> {
          auto accepted = co_await runtime->Artifacts().PrepareRevertAsync(kit::NewCommandId(), request);
          busy = false;
          if (request_id.Get() != ticket) co_return;
          if (accepted.Succeeded()) close();
          else error = accepted.Error().message;
        });
      };
    }
  }
  const bool visible = current && review->board && (review->artifact ?
      review->access_revision == current->access_revision : observed_review != nullptr);
  std::function<void()> detach;
  if (visible && !window_review && application.SupportsMultipleWindows()) {
    DesignReviewLocation location;
    if (review->artifact) location.source = *review->artifact;
    else location.source = *review->review;
    location.node = selected.Get();
    detach = [application, conversation, runtime, location, draft_sources, evidence, code_handoff, error, title = review->board->title] {
      try {
        OpenPreviewDesignReview(application, conversation, runtime, location, title, draft_sources, evidence, code_handoff);
      } catch (const std::exception& failure) { error = failure.what(); }
    };
  }
  std::function<void()> implement_in_code;
  if (visible && code_handoff && code_handoff->Available()) {
    implement_in_code = [dialogs, board = review->board, artifact = review->artifact, code_handoff] {
      ShowPreviewDialog(dialogs, DialogFactory{[board, artifact, code_handoff](DialogContext dialog) {
        return ImplementDesignDialog(dialog, board, artifact, code_handoff);
      }});
    };
  }
  auto details = visible ? DesignDetails(review.Get(), window_review ? std::vector<kit::ArtifactRef>{} : versions,
      selected.Get(), select, close, open, decide, pending, busy.Get(), error.Get(), std::move(inspect),
      window_review ? std::function<void()>{} : std::move(restore), std::move(affected), std::move(source_actions),
      window_review.has_value(), std::move(detach), std::move(implement_in_code)) : View{Spacer()};
  if (visible) {
    const auto target = linked_impact.Get();
    auto impact_review = target ? ReviewDesignImpact(runtime, target, [linked_impact, restore_impact_focus] {
      linked_impact = nullptr;
      restore_impact_focus = true;
    }) : View{Spacer()};
    details = IndexedPages({details, impact_review}, target ? 1U : 0U).With(Grow());
  }
  if (window_review) {
    const auto settings = UseService<State<PreviewSettings>>();
    const auto theme = PreviewThemeFor(settings ? settings->Get() : PreviewSettings{}, UseSystemThemeBrightness());
    if (visible) return MaterialTheme(theme, PreviewControlsTheme(std::move(details).With(Background(theme.colors.surface))));
    const auto message = !error->empty() ? error.Get() : review->board ? "Design review unavailable" : "Opening design review...";
    return MaterialTheme(theme, PreviewControlsTheme(
        Column{Button(::app::strings::ui_close_review).OnClick(close), Text(message)}
            .With(Grow(), Padding(24.0F), Spacing(12.0F), Background(theme.colors.surface))));
  }
  return IndexedPages({
      Column(std::move(conversation_page)).With(Grow(), Spacing(8.0F)),
      details,
  }, visible ? 1U : 0U).With(Grow());
}

huxerui::WindowHandle OpenPreviewDesignReview(const huxerui::ApplicationHandle& app,
    std::shared_ptr<kit::Conversation> conversation, std::shared_ptr<kit::AgentRuntime> runtime,
    DesignReviewLocation location, std::string title, std::optional<State<kit::AgentChatDraftSources>> draft_sources,
    std::optional<File> evidence, std::shared_ptr<const DesignCodeHandoff> code_handoff) {
  return app.OpenWindow([conversation = std::move(conversation), runtime = std::move(runtime), location = std::move(location),
                         draft_sources, evidence, code_handoff = std::move(code_handoff)] {
    return DesignChat(conversation, runtime, {.composer = {.sources = draft_sources}}, location, evidence, code_handoff);
  }, {.title = std::move(title) + " - Design review", .initial_size = {900.0F, 760.0F}});
}

} // namespace agentkit_preview
