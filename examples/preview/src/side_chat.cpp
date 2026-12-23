#include "side_chat.h"
#include "attachment_imports.h"
#include "chat_chrome.h"
#include "preview_json.h"
#include "preview_theme.h"
#include "workbench_panel.h"
#include "workspace_evidence.h"

#include <app_resources.h>
#include <huxerui/transfer.h>
#include <huxerui/external_drop.h>
#include <huxerui/huxerui.h>

#include <algorithm>

namespace agentkit_preview {
using namespace huxerui;
namespace kit = huxerui::agentkit;

struct PreviewSideChats::Draft {
  kit::SessionId source;
  std::vector<kit::SourceSlice> slices;
  State<std::shared_ptr<kit::Conversation>> conversation{std::shared_ptr<kit::Conversation>{}};
  State<TextEditingValue> question{TextEditingValue::FromText({})};
  State<kit::AgentChatDraftSources> sources{kit::AgentChatDraftSources{}};
  State<kit::UserRunOptions> next{kit::UserRunOptions{}};
  State<bool> pending{false};
  std::optional<kit::SessionId> created;
  State<std::string> error{std::string{}};
};

namespace {

std::optional<std::string> McpFormMessage(const kit::FormRequest& form) {
  const auto* presentation = std::get_if<kit::JsonValue::Object>(&form.presentation.value);
  if (!presentation) return {};
  const auto found = presentation->find("mcp_form_message");
  if (found == presentation->end()) return {};
  const auto* message = std::get_if<std::string>(&found->second.value);
  return message ? std::optional{*message} : std::nullopt;
}

[[huxerui::composable]]
View McpFormView(kit::InteractionSnapshot item, std::shared_ptr<kit::Conversation> conversation, std::string message) {
  const auto tasks = UseTaskScope();
  const auto error = UseState(std::string{});
  const auto& form = std::get<kit::FormRequest>(item.body);
  const auto schema = EncodeJson(form.schema.document);
  const auto properties = schema.value("properties", nlohmann::json::object());
  using Fields = std::map<std::string, TextEditingValue, std::less<>>;
  Fields initial;
  for (const auto& [name, field] : properties.items()) {
    const auto value = field.find("default");
    if (value == field.end()) continue;
    initial[name] = TextEditingValue::FromText(value->is_string() ? value->get<std::string>() : value->dump());
  }
  const auto values = UseState(std::move(initial));
  const auto busy = UseState(false);
  const auto submit = [conversation, values, properties, tasks, busy, error, id = item.id, version = item.version](bool dismiss) {
    if (busy.Get()) return;
    kit::InteractionReply reply{id, version, kit::DismissForm{}};
    if (!dismiss) {
      auto data = nlohmann::json::object();
      for (const auto& [name, value] : values.Get()) {
        if (value.text.empty()) continue;
        if (properties.at(name).value("type", "") == "string") {
          data[name] = value.text;
        } else {
          auto parsed = nlohmann::json::parse(value.text, nullptr, false);
          if (parsed.is_discarded()) { error = name + ": " + properties.at(name).value("type", ""); return; }
          data[name] = std::move(parsed);
        }
      }
      reply.response = DecodeJson(data);
    }
    busy = true;
    tasks.Launch([conversation, busy, error, reply = std::move(reply)]() -> Task<void> {
      auto result = co_await conversation->SubmitAsync(kit::NewCommandId(), reply);
      error = result.Succeeded() ? "" : result.Error().message;
      busy = false;
    });
  };
  std::vector<View> fields{Text(form.title, TextRole::Title), Text(std::move(message)),
      Text(::app::strings::ui_mcp_non_secret_input, TextRole::Label)};
  for (const auto& [name, field] : properties.items()) {
    const auto value = values->find(name);
    const auto label = field.value("title", name);
    fields.push_back(TextField(value == values->end() ? TextEditingValue{} : value->second).Label(label)
        .OnChanged([values, name](const TextEditingValue& text) { auto next = values.Get(); next[name] = text; values = std::move(next); })
        .Key(name));
    const auto hint = field.value("description", std::string{});
    if (!hint.empty()) fields.push_back(Text(hint, TextRole::Label));
    if (const auto choices = field.find("enum"); choices != field.end()) fields.push_back(Text(choices->dump(), TextRole::Label));
    if (const auto choices = field.find("items"); choices != field.end() && choices->contains("enum"))
      fields.push_back(Text(choices->at("enum").dump(), TextRole::Label));
  }
  if (!error.Get().empty()) fields.push_back(Text(error.Get(), TextRole::Label));
  fields.push_back(Row{Button(::app::strings::ui_cancel).OnClick([submit] { submit(true); }),
      Button(::app::strings::ui_mcp_submit_form).OnClick([submit] { submit(false); })}.With(Spacing(8.0F), Enabled(!busy.Get())));
  return Column(std::move(fields)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

struct SideChatRequest {
  std::shared_ptr<kit::Conversation> source;
  kit::Revision access;
  std::vector<std::string> passages;
  State<kit::AgentChatDraftSources> main_draft;
  std::function<void()> restore;
  std::function<void()> cited;
  std::shared_ptr<PreviewSideChats::Draft> draft;
  std::uint64_t generation = 0;

  bool HasAccess() const {
    auto current = source->Snapshot();
    return current && current->access_revision == access;
  }
};

struct SideChatHost {
  std::shared_ptr<const std::function<void(SideChatRequest, const kit::AgentChatCitation&)>> open;
  static SideChatHost Default() { return {}; }

  bool operator==(const SideChatHost&) const = default;
};

ButtonStyle SelectionActionStyle(ButtonStyle style, const ColorScheme& colors) {
  style.normal.background = Color::Transparent();
  style.disabled.background = Color::Transparent();
  style.label_style = {Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant};
  style.padding = EdgeInsets::Symmetric(7.0F, 4.0F);
  style.minimum_height = 32.0F;
  return style;
}

std::optional<kit::AgentChatCitation> LatestReply(const kit::SessionSnapshot& snapshot) {
  for (auto message = snapshot.messages.rbegin(); message != snapshot.messages.rend(); ++message) {
    if (message->author != kit::MessageAuthor::Agent || message->state != kit::MessageState::Complete) continue;
    std::string text;
    for (const auto& block : message->blocks) {
      if (const auto* part = std::get_if<kit::TextBlock>(&block.body)) {
        if (!text.empty()) text.push_back('\n');
        text += part->text;
      }
    }
    if (!text.empty()) return kit::AgentChatCitation{{message->ref}, std::move(text)};
  }
  return {};
}

[[huxerui::composable]]
View SideChatPane(std::shared_ptr<const SideChatRequest> request, ViewHandle focus, std::function<void()> close,
                  std::function<void()> restore, bool embedded_in_workbench = false) {
  const auto service = UseService<PreviewSideChats>();
  const auto tasks = UseTaskScope();
  const auto background = UseApplicationTaskScope();
  const auto allowed = UseState(true);
  const auto returned = UseState(false);
  const auto reply = UseState(std::optional<kit::AgentChatCitation>{});
  const auto selection = UseState(std::shared_ptr<const kit::AgentChatTextSelection>{});
  const auto follow_up_focus = UseViewHandle();
  const auto first_focused = UseState(false);
  const auto draft = request->draft;
  auto controls = service && service->composer_controls
      ? std::optional{service->composer_controls(draft->next, draft->sources)} : std::nullopt;
  auto attachment_import = service && service->attachment_import
      ? service->attachment_import(draft->next, draft->sources) : std::nullopt;
  const auto conversation = draft->conversation.Get();
  const auto scope = request->access;
  const auto visible = [request, allowed] { return allowed.Get() && request->HasAccess(); };
  Lifecycle([tasks, request, scope, allowed, conversation, reply] {
    auto subscriptions = std::make_shared<std::vector<kit::Subscription>>();
    auto worker = tasks.Launch([subscriptions, request, scope, allowed, conversation, reply]() -> Task<void> {
      auto source = co_await request->source->ObserveAsync([allowed, scope](auto result) {
        if (!result.Succeeded() || result.Value()->access_revision != scope) allowed = false;
      });
      if (source.Succeeded()) subscriptions->push_back(std::move(source).Value());
      else allowed = false;
      if (!conversation) co_return;
      auto side = co_await conversation->ObserveAsync([reply](auto result) {
        reply = result.Succeeded() ? LatestReply(*result.Value()) : std::nullopt;
      });
      if (side.Succeeded()) subscriptions->push_back(std::move(side).Value());
    });
    return [worker, subscriptions] { worker.Cancel(); subscriptions->clear(); };
  }, request, conversation);
  Lifecycle([background, returned, restore, cited = request->cited] {
    return [background, returned, restore, cited] {
      if (returned.Get()) { if (cited) background.Post(cited); }
      else if (restore) restore();
    };
  });
  Lifecycle([tasks, target = conversation ? follow_up_focus : focus, available = visible()] {
    if (available) tasks.Post([target] { target.RequestFocus(true); });
  }, static_cast<bool>(conversation), allowed.Get());

  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto buttons = SelectionActionStyle(UseEnvironment<ButtonStyle>(), colors);
  std::vector<View> body;
  if (visible()) {
    std::vector<View> passages;
    for (const auto& text : request->passages)
      passages.push_back(Text(text).Style({Font::System(13.0F), colors.on_surface}));
    StringVariant label = request->passages.size() > 1
        ? StringVariant::Format(::app::strings::ui_0_selected_passages, request->passages.size())
        : StringVariant{::app::strings::ui_selected_text};
    body.push_back(Column{Text(std::move(label), TextRole::Label)
            .Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_primary_container}),
        ScrollView(Column(std::move(passages)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Frame{.max_height = 88.0F}, ScrollBar())}
        .With(Padding(10.0F), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch),
            Background(colors.surface_container_low), Border{colors.outline}, CornerRadius(8.0F)).Key("side-chat-source"));
    if (conversation) {
      body.push_back(kit::AgentChatMessages(conversation, selection).With(Grow()).Key("side-chat-messages"));
      if (selection.Get() || reply.Get()) {
        const auto bring_back = [selection, reply, tasks, visible, request, returned, close] {
          tasks.Launch([selected = selection.Get(), whole = reply.Get(), visible, request, returned, close]() mutable -> Task<void> {
            if (!visible()) co_return;
            if (selected) {
              auto cited = co_await selected->ReadAsync();
              if (!cited.Succeeded()) { request->draft->error = cited.Error().message; co_return; }
              whole = std::move(cited).Value();
            }
            if (!whole || !visible()) co_return;
            auto draft = request->main_draft.Get();
            draft.conclusion = std::move(whole);
            request->main_draft = std::move(draft);
            returned = true;
            close();
          });
        };
        std::vector<View> actions{Button(::app::strings::ui_bring_back_conclusion).OnClick(bring_back)
            .Key(selection.Get() ? "side-chat-return-selection" : "side-chat-return-reply")};
        if (const auto selected = selection.Get()) {
          actions.push_back(Button(::app::strings::ui_quote).OnClick([selected, draft, tasks, visible, follow_up_focus] {
            tasks.Launch([selected, draft, visible, follow_up_focus]() -> Task<void> {
              auto cited = co_await selected->ReadAsync();
              if (!visible()) co_return;
              if (!cited.Succeeded()) { draft->error = cited.Error().message; co_return; }
              auto sources = draft->sources.Get();
              sources.quote = std::move(cited).Value();
              draft->sources = std::move(sources);
              follow_up_focus.RequestFocus(true);
            });
          }).Key("side-chat-quote"));
        }
        body.push_back(ProvideEnvironment(buttons, Flow(std::move(actions)).With(Spacing(5.0F))));
      }
      body.push_back(kit::AgentChatComposer(conversation, {
          .draft = draft->question,
          .sources = draft->sources,
          .focus = follow_up_focus,
          .run_controls = std::move(controls),
          .attachment_import = std::move(attachment_import),
      }).Key("side-chat-input"));
    } else {
      body.push_back(Spacer().With(Grow()));
      if (draft->pending.Get()) body.push_back(Text(::app::strings::ui_sending_message, TextRole::Label).Key("chat-sending-message"));
      const auto can_send = [draft] {
        return !draft->pending.Get() && !draft->question->composition &&
            (!draft->question->text.empty() || !draft->sources->attachments.empty());
      };
      const auto submit = [background, service, draft, visible, can_send] {
        if (!service || !visible() || !can_send()) return;
        kit::SendInput input{.text = draft->question->text};
        for (const auto& attachment : draft->sources->attachments) input.staged_attachments.push_back(attachment->id);
        kit::CreateSessionRequest start{.options = {.agent = service->assistant, .retention = kit::SessionRetention::Ephemeral},
            .initial = std::move(input), .side_chat = kit::SideChatSeed{draft->source, draft->slices},
            .user_start = draft->next.Get()};
        draft->pending = true;
        draft->error = "";
        background.Launch([draft, runtime = service->runtime, start = std::move(start)]() mutable -> Task<void> {
          if (!draft->created) {
            auto result = co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), std::move(start));
            if (!result.Succeeded()) { draft->pending = false; draft->error = result.Error().message; co_return; }
            const auto* created = std::get_if<kit::SessionCreated>(&result->outcome);
            if (!created) { draft->pending = false; draft->error = "The side chat is waiting for approval"; co_return; }
            draft->created = created->session;
          }
          auto opened = co_await runtime->Sessions().OpenAsync(*draft->created);
          draft->pending = false;
          if (!opened.Succeeded()) { draft->error = opened.Error().message; co_return; }
          draft->question = TextEditingValue::FromText({});
          draft->sources = kit::AgentChatDraftSources{};
          draft->conversation = std::move(opened).Value();
        });
      };
      std::optional<View> toolbar;
      if (controls) toolbar = controls->render({}, {});
      std::vector<View> extras;
      if (!draft->sources->attachments.empty()) extras.push_back(kit::AgentChatAttachmentChips(draft->sources));
      body.push_back(PreviewDraftComposer({
          .draft = draft->question,
          .focus = focus,
          .focused = first_focused,
          .placeholder = ::app::strings::ui_ask_about_this_selection,
          .input_key = "side-chat-question",
          .extras = std::move(extras),
          .controls = std::move(toolbar),
          .editing = !draft->pending.Get(),
          .send_available = can_send,
          .submit = submit,
          .dense = false,
          .sources = draft->sources,
          .attachment_import = std::move(attachment_import),
          .on_import_error = [draft](std::string msg) { draft->error = std::move(msg); },
      }));
    }
    if (!draft->error->empty()) body.push_back(Text(draft->error.Get(), TextRole::Label));
  } else {
    body.push_back(Text(::app::strings::ui_selection_access_changed_close_this_side_chat));
  }
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  auto body_col = Column(std::move(body)).With(Grow(), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch),
      Padding(EdgeInsets{.top = 12.0F, .right = 14.0F, .bottom = compact ? 14.0F : 20.0F, .left = 14.0F}));
  if (embedded_in_workbench) {
    return std::move(body_col).With(Background(colors.surface));
  }
  return Column{
      PreviewPaneHeader(::app::images::chat, ::app::strings::ui_side_chat, ::app::strings::ui_close, "side-chat-close", close, theme),
      ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
      std::move(body_col),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface)).Key("side-chat-pane");
}

[[huxerui::composable]]
View SelectionMenu(std::shared_ptr<kit::Conversation> conversation, kit::AgentChatTextSelection::Binding selection,
                   State<kit::AgentChatDraftSources> draft, ViewHandle composer, State<bool> restore_focus, bool hidden) {
  const auto popup = UsePopup();
  const auto host = UseEnvironment<SideChatHost>();
  const auto tasks = UseTaskScope();
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const auto layer = UseState(std::optional<LayerId>{});
  const auto current = hidden ? nullptr : selection.Get();
  const auto anchor = current ? std::optional{current->Anchor()} : std::nullopt;
  const auto caret = current ? current->Caret() : std::nullopt;
  Lifecycle([anchor, caret, selection, conversation, draft, composer, restore_focus, popup, host, tasks, busy, error, layer] {
    if (!anchor) return std::function<void()>{[] {}};
    error = "";
    const auto use = [selection, conversation, draft, composer, restore_focus, host, tasks, busy, error](PopupContext menu, bool ask) {
      const auto current = selection.Get();
      const auto snapshot = conversation->Snapshot();
      if (!current || !snapshot || busy.Get()) return;
      error = "";
      busy = true;
      tasks.Launch([current, conversation, draft, composer, restore_focus, host, tasks, busy, error, menu, ask,
                    access = snapshot->access_revision]() -> Task<void> {
        auto resolved = co_await current->ReadAsync();
        busy = false;
        if (!resolved.Succeeded()) { error = resolved.Error().message; co_return; }
        const auto cited = [current, composer] {
          current->Clear();
          composer.RequestFocus(true);
        };
        menu.Dismiss();
        if (ask && host.open) {
          current->Clear();
          (*host.open)({conversation, access, current->Passages(), draft,
              [current, restore_focus] { current->Restore(); restore_focus = true; }, cited}, resolved.Value());
        } else if (!ask) {
          auto sources = draft.Get();
          sources.quote = std::move(resolved).Value();
          draft = std::move(sources);
          cited();
        }
      });
    };
    PopupFactory actions = [selection, use, restore_focus, busy, error](PopupContext menu) {
      const auto focus = UseViewHandle();
      const auto colors = UseTheme().colors;
      const auto style = SelectionActionStyle(UseEnvironment<ButtonStyle>(), colors);
      const auto selected = selection.Get();
      Lifecycle([focus, restore_focus] {
        if (restore_focus.Get()) { restore_focus = false; focus.RequestFocus(true); }
      }, restore_focus.Get());
      std::vector<View> items{ProvideEnvironment(style, Row{
          Button(::app::strings::ui_side_chat).OnClick([use, menu] { use(menu, true); }).With(focus, Enabled(!busy.Get())),
          Button(::app::strings::ui_quote).OnClick([use, menu] { use(menu, false); }).With(Enabled(!busy.Get())),
          Button(selected && selected->IsExtending() ? ::app::strings::ui_cancel_range : ::app::strings::ui_extend_selection)
              .OnClick([selection] { if (const auto current = selection.Get()) current->Extend(); }).With(Enabled(!busy.Get())),
      }.With(Spacing(4.0F)))};
      if (!error->empty()) items.push_back(Text(error.Get(), TextRole::Label));
      return Column(std::move(items)).With(Spacing(3.0F), Padding(4.0F), CornerRadius(9.0F),
          Border{colors.outline}, Background(colors.surface_container_high)).Key("message-selection-actions");
    };
    PopupOptions options{.placement = {AnchorSide::Above, AnchorAlignment::Center}, .gap = 6.0F,
        .dismiss_on_outside_press = false, .retain_anchor_focus = true,
        .on_dismiss_request = [selection] { if (const auto current = selection.Get()) current->Clear(); }};
    try {
      const auto id = caret ? popup.ShowAtAnchor(*anchor, *caret, std::move(actions), std::move(options))
                            : popup.Show(*anchor, std::move(actions), std::move(options));
      layer = id;
      return std::function<void()>{[popup, id, layer] {
        popup.Dismiss(id);
        if (layer.Get() == id) layer = std::nullopt;
      }};
    } catch (const std::logic_error&) {
      return std::function<void()>{[] {}};
    }
  }, anchor, caret.has_value(), conversation);
  Lifecycle([popup, id = layer.Get(), caret] {
    if (id && caret) popup.UpdateAnchor(*id, *caret);
  }, layer.Get(), caret);
  return Spacer().With(Frame{.height = 0.0F, .max_height = 0.0F});
}

} // namespace

kit::AgentChatReviewHeader PreviewArtifactHeader(const ThemeSpec& theme,
    std::function<void(kit::AgentChatReviewRequest)> open_window, std::optional<State<std::string>> error) {
  return {std::make_shared<const kit::AgentChatReviewHeader::Render>(
      [theme, open_window = std::move(open_window), error](const kit::ArtifactPreview& artifact,
          const kit::AgentChatReviewRequest& request, std::function<void()> back) -> View {
    const auto title = artifact.type == ImplementationEvidence ? StringVariant{::app::strings::ui_applied_workspace_changes}
        : artifact.name.empty() ? StringVariant{::app::strings::ui_artifact} : StringVariant{artifact.name};
    std::vector<View> tools;
    if (back) tools.push_back(PreviewBackAction(::app::strings::ui_back_to_conversation, std::move(back), theme)
        .Key("back-to-conversation"));
    tools.push_back(Text(title, TextRole::Title)
        .Style({Font::System(19.0F).WithWeight(FontWeight::SemiBold), theme.colors.on_surface})
        .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow(), Tooltip(title)).Key("artifact-review-title"));
    tools.push_back(Text(StringVariant::Format(::app::strings::ui_version_0, artifact.artifact.version), TextRole::Label)
        .Style({Font::System(12.0F), theme.colors.on_surface_variant}).Key("artifact-review-version"));
    if (open_window) tools.push_back(PreviewChromeAction(::app::images::open_external, ::app::strings::ui_open_in_new_window,
        [open_window, request] { open_window(request); }, theme).Key("review-open-in-new-window"));
    auto row = Row(std::move(tools)).With(Frame{.min_height = 40.0F}, Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
    if (error && !error->Get().empty()) return Column{std::move(row), Text(error->Get(), TextRole::Label)}
        .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
    return row;
  })};
}

[[huxerui::composable]]
View PreviewChat(std::shared_ptr<kit::Conversation> conversation, kit::AgentChatOptions options, std::optional<View> actions) {
  auto body = options;
  body.renderers.form = [render = std::move(body.renderers.form)](
      const kit::InteractionSnapshot& item, std::shared_ptr<kit::Conversation> chat) -> std::optional<View> {
    if (render) {
      if (auto view = render(item, chat)) return view;
    }
    if (const auto* form = std::get_if<kit::FormRequest>(&item.body)) {
      if (auto message = McpFormMessage(*form)) return McpFormView(item, std::move(chat), std::move(*message));
    }
    return {};
  };
  const auto chrome = UseEnvironment<ChatChrome>();
  if (!chrome.header) return kit::AgentChat(conversation, std::move(body));
  const auto local_page = UseState(kit::AgentChatPage{});
  const auto page = options.navigation.page.value_or(local_page);
  body.navigation.page = page;
  auto header = (*chrome.header)(page.Get(), actions);
  return Column{header ? std::move(*header) : View{Spacer().With(Grow(0.0F), Frame{.height = 0.0F, .max_height = 0.0F})},
      kit::AgentChat(conversation, std::move(body)).With(Grow()).Key("preview-chat-body")}
      .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

namespace {

bool HandleDraftPasteKey(const KeyEvent& event, const std::shared_ptr<Clipboard>& clipboard,
                         const kit::AgentChatAttachmentImport& importer,
                         State<kit::AgentChatDraftSources> sources, TaskScope tasks,
                         std::function<void(std::string)> on_error) {
  if (!clipboard || (!importer.import_files && !importer.import_image)) return false;
  if (event.type != KeyEventType::Down || event.repeat || event.key != Key::V ||
      event.modifiers.alt || event.modifiers.shift) return false;
  const bool shortcut = (event.modifiers.control && !event.modifiers.meta) ||
                        (event.modifiers.meta && !event.modifiers.control);
  if (!shortcut || !clipboard->SupportsSynchronousText()) return false;
  if (const auto text = clipboard->ReadText(); text && !text->empty()) return false;
  tasks.Launch([clipboard, importer, sources, on_error = std::move(on_error)]() -> Task<void> {
    if (importer.import_files) {
      auto files = co_await clipboard->ReadFilesAsync();
      if (files.Succeeded() && !files->empty()) {
        auto imported = co_await importer.import_files(std::move(files).Value());
        if (imported.Succeeded()) AppendDraftAttachments(sources, std::move(imported).Value());
        else if (on_error) on_error(imported.Error().message);
        co_return;
      }
    }
    if (importer.import_image) {
      auto image = co_await clipboard->ReadImageAsync();
      if (image.Succeeded() && image->HasValue()) {
        auto imported = co_await importer.import_image(std::move(image).Value());
        if (imported.Succeeded()) {
          if (auto item = std::move(imported).Value()) AppendDraftAttachments(sources, {std::move(item)});
        } else if (on_error) {
          on_error(imported.Error().message);
        }
        co_return;
      }
    }
  });
  return true;
}

} // namespace

[[huxerui::composable]]
View PreviewDraftComposer(PreviewDraftComposerOptions options) {
  const auto drop_hover = UseState(false);
  const auto clipboard = UseApplication().Clipboard();
  const auto tasks = UseTaskScope();
  auto content = options.extras;
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  if (drop_hover.Get()) {
    content.insert(content.begin(),
        Text(::app::strings::ui_drop_files_to_attach, TextRole::Label)
            .Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_primary_container})
            .With(Padding(EdgeInsets::Symmetric(10.0F, 6.0F)), CornerRadius(7.0F),
                  Background(colors.primary_container))
            .Key("composer-drop-hint"));
  }
  const bool can_send = options.editing && options.send_available();
  auto field = UseEnvironment<TextFieldStyle>();
  field.label_placement = TextFieldLabelPlacement::Hidden;
  field.standard.border = field.standard.hovered_border = field.standard.focused_border = Color::Transparent();
  field.standard.minimum_height = 0.0F;
  const auto font = Font::FromFamily(theme.typography.family, theme.typography.body_large);
  field.text_style = {font, colors.on_surface};
  field.placeholder_style = {font, colors.on_surface_variant};
  field.caret = colors.on_primary_container;
  field.padding = {};
  content.push_back(ProvideEnvironment(field, Row {
    TextField(options.draft).Label(::app::strings::ui_message).Placeholder(options.placeholder)
        .Variant(TextFieldVariant::Standard).LineLimits(TextFieldLineLimits::MultiLine(options.dense ? 1 : 2, 5))
        .On<ViewEvents::KeyIntercept>([draft = options.draft, submit = options.submit, editing = options.editing,
                                       clipboard, tasks, sources = options.sources,
                                       attachment_import = options.attachment_import,
                                       on_import_error = options.on_import_error](const KeyEvent& event) {
          if (editing && attachment_import && sources &&
              HandleDraftPasteKey(event, clipboard, *attachment_import, *sources, tasks, on_import_error)) {
            return true;
          }
          if (event.type != KeyEventType::Down || (event.key != Key::Enter && event.key != Key::NumpadEnter) ||
              event.modifiers.control || event.modifiers.alt || event.modifiers.meta) return false;
          if (draft->composition) return true;
          if (event.modifiers.shift) return false;
          if (!event.repeat) submit();
          return true;
        })
        .OnChanged([draft = options.draft](const TextEditingValue& value) { draft = value; })
        .On<ViewEvents::FocusChanged>([focused = options.focused](bool value) { focused = value; })
        .OnSubmitted(options.submit)
        .With(options.focus, Grow(), Enabled(options.editing)).Key(options.input_key),
  }.With(Frame{.min_height = options.dense ? 38.0F : 46.0F},
      Padding(EdgeInsets{.top = 4.0F, .right = 4.0F, .left = 4.0F}))).Key("message-input"));
  auto send = UseEnvironment<IconButtonStyle>();
  send.icon_size = 20.0F;
  send.minimum_interactive_size = send.state_layer_size = 38.0F;
  send.normal.corner_radii = CornerRadii{11.0F};
  send.normal.foreground = colors.on_primary;
  send.disabled.foreground = colors.on_surface_variant;
  content.push_back(Row {
    options.controls ? View(Column {*options.controls}.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))) : View(Spacer()),
    ProvideEnvironment(send, IconButton(::app::images::send, ::app::strings::ui_send).OnClick(options.submit)
        .With(Enabled(can_send), Background(can_send ? colors.primary : colors.surface_container_high),
              CornerRadius(11.0F), Tooltip(::app::strings::ui_send)).Key("chat-send/Send")),
  }.With(CrossAlign(CrossAxisAlignment::Center)).Key("agent-chat-toolbar"));
  const auto focused_border = PreviewTint(colors.outline, colors.primary, 0.32F);
  View panel = Column(std::move(content)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch), Padding(11.0F),
      CornerRadius(14.0F), Background(colors.surface_container),
      Shadow{.color = Color::Rgb(0, 0, 0, 0.08F), .blur_radius = 14.0F, .spread = -4.0F},
      Border{drop_hover.Get() ? colors.primary : options.focused.Get() ? focused_border : colors.outline,
             drop_hover.Get() ? 1.5F : 1.0F}, Enabled(options.editing))
      .Key("agent-chat-composer");
  if (options.editing && options.sources && options.attachment_import && options.attachment_import->import_files) {
    auto import_files = options.attachment_import->import_files;
    panel = std::move(panel)
        .With(FileDropTarget::Accepts({.allows_multiple = true}))
        .On<FileDropEvents::Entered>([drop_hover](const ExternalDropOffer&, const ExternalDropEvent&) { drop_hover = true; })
        .On<FileDropEvents::Exited>([drop_hover](const ExternalDropOffer&, const ExternalDropEvent&) { drop_hover = false; })
        .On<FileDropEvents::Failed>([drop_hover, on_import_error = options.on_import_error](const IoError& err, const ExternalDropEvent&) {
          drop_hover = false;
          if (!err.message.empty() && on_import_error) on_import_error(err.message);
        })
        .On<FileDropEvents::Dropped>([drop_hover, tasks, import_files = std::move(import_files),
                                      sources = *options.sources, on_import_error = options.on_import_error](
            const std::vector<FileReference>& files, const ExternalDropEvent&) {
          drop_hover = false;
          if (files.empty()) return;
          tasks.Launch([import_files, files, sources, on_import_error]() -> Task<void> {
            auto imported = co_await import_files(files);
            if (imported.Succeeded()) AppendDraftAttachments(sources, std::move(imported).Value());
            else if (on_import_error) on_import_error(imported.Error().message);
          });
        });
  }
  return panel;
}

[[huxerui::composable]]
View PreviewSideChatWorkspace(View content, std::shared_ptr<kit::Conversation> conversation,
    kit::AgentChatTextSelection::Binding selection, State<kit::AgentChatDraftSources> draft, ViewHandle composer) {
  const auto service = UseService<PreviewSideChats>();
  const auto workbench = UseEnvironment<WorkbenchHost>();
  using Active = std::shared_ptr<const SideChatRequest>;
  const auto active = UseState(Active{});
  const auto focus = UseViewHandle();
  const auto restore_focus = UseState(false);
  const auto generation = UseState(std::uint64_t{0});
  const auto open = UseState(std::make_shared<const std::function<void(SideChatRequest, const kit::AgentChatCitation&)>>(
      [active, service, workbench, focus, generation](SideChatRequest request, const kit::AgentChatCitation& citation) {
        if (!service || !service->runtime || !request.HasAccess()) return;
        const auto source = request.source->Snapshot()->summary.id;
        auto slices = citation.additional_sources;
        slices.insert(slices.begin(), citation.source);
        auto found = std::ranges::find_if(service->drafts, [&](const auto& draft) {
          return draft->source == source && draft->slices == slices;
        });
        if (found == service->drafts.end()) {
          service->drafts.push_back(std::make_shared<PreviewSideChats::Draft>(PreviewSideChats::Draft{source, std::move(slices)}));
          found = std::prev(service->drafts.end());
        }
        request.draft = *found;
        const auto next_gen = generation.Get() + 1;
        generation = next_gen;
        request.generation = next_gen;
        auto req_ptr = std::make_shared<const SideChatRequest>(std::move(request));
        active = req_ptr;
        if (workbench.open_side_chat) {
          std::string tab_key = source.value + "#" + std::to_string(reinterpret_cast<std::uintptr_t>(found->get()));
          std::string snippet;
          if (!req_ptr->passages.empty()) {
            snippet = req_ptr->passages.front();
            for (char& ch : snippet) {
              if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
            }
            if (snippet.size() > 24) {
              std::size_t cut = 24;
              while (cut > 0 && (static_cast<unsigned char>(snippet[cut]) & 0xC0) == 0x80) --cut;
              snippet.resize(cut);
              snippet += "\xe2\x80\xa6";
            }
          }
          auto payload = std::make_shared<SideChatTabPayload>(SideChatTabPayload{
              .key = std::move(tab_key),
              .title = std::move(snippet),
              .generation = next_gen,
              .render = [req_ptr, focus, active](std::function<void()> close_tab) -> View {
                return SideChatPane(req_ptr, focus,
                    [active, req_ptr, close_tab] {
                      if (active.Get() == req_ptr) active = Active{};
                      if (close_tab) close_tab();
                    },
                    [active, req_ptr] {
                      if (active.Get() == req_ptr) active = Active{};
                      if (!active.Get() && req_ptr->restore) req_ptr->restore();
                    }, true);
              },
          });
          (*workbench.open_side_chat)(std::move(payload));
        }
      }));
  const auto request = active.Get();
  View source_view = ProvideEnvironment(SideChatHost{open.Get()},
      Stack{Stack{std::move(content)}.With(Grow()), SelectionMenu(conversation, selection, draft, composer, restore_focus, bool(request))
          .With(Frame{.width = 0.0F, .height = 0.0F})}
          .With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Center)));
  if (workbench.open_side_chat) {
    return source_view;
  }
  const auto split_tree = UseState(DockTree::Split(Axis::Horizontal, {
      DockTree::Tabs({"source"}).With(Frame{.min_width = 316.0F}, Grow()),
      DockTree::Tabs({"side-chat"}).With(Frame{.width = 336.0F, .min_width = 276.0F, .max_width = 520.0F}, Grow(0.0F)),
  }));
  const bool split = request && UseViewportClass() == ViewportClass::Expanded;
  std::vector<DockItem> panes;
  panes.push_back(DockItem("source", ::app::strings::ui_back_to_conversation, std::move(source_view)).Closable(false));
  if (request) {
    panes.push_back(DockItem("side-chat", ::app::strings::ui_side_chat, SideChatPane(request, focus, [active, request] {
      if (active.Get() == request) active = Active{};
    }, [active, request] {
      if (!active.Get() && request->restore) request->restore();
    }).Key(request->generation)).Closable(false));
  }
  return DockLayout(std::move(panes), split ? split_tree.Get() : DockTree::Tabs({request ? "side-chat" : "source"}))
      .TabBar([](const DockTabBarContext&) { return View{}; })
      .OnChanged([split_tree](const DockTree& tree) { split_tree = tree; }).With(Grow());
}

[[huxerui::composable]]
View PreviewSourceActions(std::shared_ptr<kit::Conversation> conversation, std::optional<kit::SourceSlice> source,
    State<kit::AgentChatDraftSources> draft, std::function<void()> cited) {
  const auto host = UseEnvironment<SideChatHost>();
  const auto tasks = UseTaskScope();
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  std::vector<View> entries;
  if (source) {
    const auto use = [conversation, source = *source, draft, cited, host, tasks, busy, error](bool ask) {
      const auto snapshot = conversation->Snapshot();
      if (!snapshot || busy.Get()) return;
      busy = true;
      error = "";
      tasks.Launch([conversation, source, draft, cited, host, busy, error, access = snapshot->access_revision, ask]() -> Task<void> {
        auto read = co_await conversation->ReadSelectionAsync(source);
        busy = false;
        if (!read.Succeeded()) { error = read.Error().message; co_return; }
        const auto latest = conversation->Snapshot();
        if (!latest || latest->access_revision != access) { error = "Selection access changed"; co_return; }
        kit::AgentChatCitation citation{source, std::move(read).Value()};
        if (ask && host.open) (*host.open)({conversation, access, {citation.text}, draft, {}, cited}, citation);
        else if (!ask) {
          auto sources = draft.Get();
          sources.quote = std::move(citation);
          draft = std::move(sources);
          if (cited) cited();
        }
      });
    };
    const auto style = SelectionActionStyle(UseEnvironment<ButtonStyle>(), UseTheme().colors);
    entries.push_back(ProvideEnvironment(style, Row{
        Button(::app::strings::ui_side_chat).OnClick([use] { use(true); }).With(Enabled(!busy.Get() && bool(host.open))),
        Button(::app::strings::ui_quote).OnClick([use] { use(false); }).With(Enabled(!busy.Get())),
    }.With(Spacing(8.0F))));
  }
  if (!error.Get().empty()) entries.push_back(Text(error.Get(), TextRole::Label).Key("source-selection-error"));
  return Column(std::move(entries)).With(Spacing(6.0F));
}

} // namespace agentkit_preview
