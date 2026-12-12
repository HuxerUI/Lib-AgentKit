#pragma once

/// @file
/// @brief Default HuxerUI conversation views, composers, and UI extension points.
/// Include `huxerui/agentkit/chat.h` (or `huxerui/agentkit.h`) and link `HuxerUI::AgentKit`.
///
/// Extension layers:
/// - Application-wide services via ApplicationContext::Provide():
///   AgentChatSelection, AgentChatLinkHandler, AgentChatImageLoader, AgentChatModelAvatar, AgentChatReplyActions.
/// - Subtree visual/layout environment via ProvideEnvironment():
///   AgentChatLayoutStyle, AgentChatReviewHeader, AgentChatComposerAnchor.
/// - Per-conversation bindings via AgentChatOptions / AgentChatComposerOptions.

#include <huxerui/agentkit/runtime.h>
#include <huxerui/file.h>
#include <huxerui/view.h>

namespace huxerui::agentkit {

/// @brief Application service enabling quotation and side chat in AgentChat().
/// Register it with ApplicationContext::Provide(). The assistant must be a registered AgentId that can use the selected sources.
struct AgentChatSelection {
  /// Runtime used to create and reopen ephemeral side chats.
  std::shared_ptr<AgentRuntime> runtime;
  /// Agent definition to use for follow-up questions about selected content.
  AgentId assistant;
};

/// @brief Exact message location and destination passed to a link policy or activation callback.
struct AgentChatLink {
  /// Versioned message containing the link.
  MessageRef message;
  /// Content block in that message version.
  BlockId block;
  /// Parsed Markdown destination as supplied to both callbacks.
  std::string destination;
};

/// @brief Optional application service for explicit link activation in completed replies.
struct AgentChatLinkHandler {
  /// Pure policy check used during rendering and again at activation.
  std::function<bool(const AgentChatLink&)> allows;
  /// Synchronous UI-thread action invoked when an allowed link is activated.
  /// Return an error to show the diagnostic on the originating message.
  std::function<AgentResult<void>(const AgentChatLink&)> open;
};

/// @brief Exact message location and destination of a Markdown image.
struct AgentChatImage {
  /// Versioned message containing the image.
  MessageRef message;
  /// Content block in that message version.
  BlockId block;
  /// Parsed Markdown image source for the host to resolve.
  std::string destination;
};

/// @brief Optional service for asynchronously resolving images in completed messages.
struct AgentChatImageLoader {
  /// Returns a displayable ImageAsset or an empty asset to retain the Markdown alternative text.
  /// The view owns the task lifetime and cancels it when the image is unmounted.
  std::function<Task<ImageAsset>(AgentChatImage)> load;
};

/// @brief Optional application service for model avatars in AgentChat() and AgentChatMessages().
/// Register with ApplicationContext::Provide(). The callback receives the exact model registration
/// bound to the reply's Run and a theme foreground color for images that need tinting.
/// It runs synchronously during rendering. Return an empty result to use the default assistant avatar.
struct AgentChatModelAvatar {
  std::function<std::optional<Image>(const ModelProviderRef&, Color)> render;
};

/// @brief Optional application toolbar below a completed reply in a chat with Run activity enabled.
///
/// The first argument owns the visible reply and its exact message version. The second argument
/// regenerates the answer through Conversation::RegenerateAsync(). It is empty when regeneration is unavailable.
struct AgentChatReplyActions {
  std::function<View(std::shared_ptr<const Message>, std::function<void()>)> render;
};

/// @brief Display text and exact source slices for a composer quote or side-chat conclusion.
struct AgentChatCitation {
  /// First source slice in reading order.
  SourceSlice source;
  /// User-facing excerpt or conclusion text.
  std::string text;
  /// Further slices of the same quotation in reading order.
  std::vector<SourceSlice> additional_sources;
  /// Compares the stored fields for equality.
  bool operator==(const AgentChatCitation&) const = default;
};

namespace detail { struct ChatTextSelectionAccess; }

/// @brief A completed text selection in a mounted message view.
/// Hosts can anchor their own controls to the selection and resolve it before quoting or starting a side chat.
class AgentChatTextSelection {
public:
  /// State updated by AgentChatMessages() or AgentChat(). Empty means no selection is ready to use.
  using Binding = State<std::shared_ptr<const AgentChatTextSelection>>;

  /// Mounted control containing the active end of the selection.
  ViewHandle Anchor() const;

  /// Optional caret rectangle in the anchor's local coordinates.
  std::optional<Rect> Caret() const;

  /// Whether this selection ends a range started in another message or block.
  bool IsExtending() const;

  /// Resolves the text and ordered source slices under current session permissions.
  /// @return Display text and exact original message versions and UTF-8 ranges, or a selection error.
  Async<AgentChatCitation> ReadAsync() const;

  /// Returns display passages in reading order for a selection that has been successfully resolved.
  std::vector<std::string> Passages() const;

  /// Sets the active end as the start of an extended range, or cancels an existing range.
  void Extend() const;

  /// Clears the highlighted text and any extended range.
  void Clear() const;

  /// Restores this selection after temporary host navigation, while its source is still visible.
  void Restore() const;

private:
  struct Data;
  explicit AgentChatTextSelection(std::shared_ptr<const Data> data);

  std::shared_ptr<const Data> data_;
  friend struct detail::ChatTextSelectionAccess;
};

/// @brief Composer entry for an attachment staged by the host.
struct AgentChatAttachment {
  /// Staged attachment ID for SendInput::staged_attachments.
  ArtifactId id;
  /// Visible attachment name.
  std::string name;
  /// Optional raster thumbnail preview for image attachments.
  std::optional<ImageAsset> preview = {};
  /// Optional short metadata label (e.g. dimensions or formatted size).
  std::string detail = {};
};

/// @brief Optional host handler for files or clipboard images pasted or dropped into the composer.
struct AgentChatAttachmentImport {
  /// Imports one or more files from clipboard paste or drag-and-drop into staged attachments.
  std::function<Async<std::vector<std::shared_ptr<const AgentChatAttachment>>>(std::vector<FileReference>)> import_files;
  /// Imports an encoded raster image pasted from the clipboard (e.g. a screenshot) into a staged attachment.
  std::function<Async<std::shared_ptr<const AgentChatAttachment>>(ImageAsset)> import_image;
};

/// @brief References and composer intent held until the user explicitly sends or queues input.
struct AgentChatDraftSources {
  /// Selected passage to include as a context reference.
  std::optional<AgentChatCitation> quote;
  /// Side-chat conclusion proposed for the main conversation.
  std::optional<AgentChatCitation> conclusion;
  /// Requests a new Run after a previous direct-send target closed.
  bool send_as_new_task = false;
  /// Retained staged attachment entries in display order.
  std::vector<std::shared_ptr<const AgentChatAttachment>> attachments;
  /// An explicitly selected context source and its display label, independent of the message quote.
  std::optional<AgentChatCitation> context;
  /// Compares the stored fields for equality.
  bool operator==(const AgentChatDraftSources&) const = default;
};

/// @brief Host integration for editing upcoming model and execution-profile choices.
struct AgentChatRunControls {
  /// Editable options for the next new Run or queue item.
  State<UserRunOptions> next;
  /// Renders controls with the session summary and any active or selected Run binding.
  std::function<View(const SessionSummary&, std::optional<RunStartBinding>)> render;
  /// Describes the binding captured by a pending or rejected queue item.
  std::function<std::string(const RunStartBinding&)> describe;
};

/// @brief Versioned approval binding for an independent review view.
struct AgentChatApprovalRef {
  /// Interaction owning the approval.
  InteractionId id;
  /// Version to check before enabling and submitting an approval.
  Revision version;
  /// Compares the stored fields for equality.
  bool operator==(const AgentChatApprovalRef&) const = default;
};

/// @brief Opens a specific artifact version in the corresponding review route.
struct AgentChatReviewRequest {
  /// Exact artifact version to present.
  ArtifactRef artifact;
  /// Host navigation token used to distinguish open requests.
  std::uint64_t ticket;
  /// Original approval binding, when the artifact was opened for approval.
  std::optional<AgentChatApprovalRef> approval;
  /// Optional history anchor for resolving an artifact from an older or inherited message.
  std::optional<Sequence> history_first;
  /// Compares the stored fields for equality.
  bool operator==(const AgentChatReviewRequest&) const = default;
};

/// @brief Navigation request that focuses an existing pending interaction.
struct AgentChatInteractionRequest {
  /// Interaction to display.
  InteractionId interaction;
  /// Host navigation token for this request.
  std::uint64_t ticket;
  /// Compares the stored fields for equality.
  bool operator==(const AgentChatInteractionRequest&) const = default;
};

/// @brief Active surface of the default conversation view.
using AgentChatPage = std::variant<std::monostate, InteractionId, AgentChatReviewRequest>;

/// @brief Optional layout and activity presentation for AgentChat().
/// Provide it with ProvideEnvironment() around a conversation or a group of conversations.
struct AgentChatLayoutStyle {
  /// Preferred conversation width in logical pixels. Use zero to fill the available width in the
  /// conversation, artifact reviews, and focused interaction pages.
  float content_width = 672.0F;
  /// Uses chat bubbles and the compact composer layout.
  bool chat_bubbles = false;
  /// Shows per-Run status, elapsed time, and collapsible activity from session events.
  bool show_run_activity = false;
  /// Tool IDs whose later output replaces the first visible output in the view when show_run_activity is enabled.
  std::vector<ToolId> inline_tool_updates;

  /// Returns the default AgentChat layout.
  static AgentChatLayoutStyle Default() { return {}; }

  /// Compares all presentation settings.
  bool operator==(const AgentChatLayoutStyle&) const = default;
};

/// @brief Lets an application supply the header for a visible artifact review.
/// Provide around AgentChat() when the app owns review navigation and actions.
struct AgentChatReviewHeader {
  /// Builds the header for the visible version and its review request. The back action is empty in a detached review.
  using Render = std::function<View(const ArtifactPreview&, const AgentChatReviewRequest&, std::function<void()>)>;
  /// Optional application-owned renderer. An empty pointer uses the default layout.
  std::shared_ptr<const Render> render;

  /// Keeps the default review header.
  static AgentChatReviewHeader Default() { return {}; }

  /// Compares the installed header renderers.
  bool operator==(const AgentChatReviewHeader&) const = default;
};

/// @brief Optional mount point for popups opened by host composer controls.
/// Read it with UseEnvironment() from AgentChatRunControls::render descendants. A standalone
/// host composer can provide its own anchor with ProvideEnvironment().
struct AgentChatComposerAnchor {
  /// Mounted composer area. If unavailable, controls may fall back to their own handle.
  std::optional<ViewHandle> view;

  /// Returns an empty anchor.
  static AgentChatComposerAnchor Default() { return {}; }

  /// Compares the anchor handles.
  bool operator==(const AgentChatComposerAnchor&) const = default;
};

/// @brief Composer bindings shared by AgentChat() and AgentChatComposer().
struct AgentChatComposerOptions {
  /// Optional host-owned editor value, including selection and composition.
  std::optional<State<TextEditingValue>> draft;
  /// Optional host-owned quotation, conclusion and attachment state shared across views.
  std::optional<State<AgentChatDraftSources>> sources;
  /// Optional shared state for references recovered from rejected work.
  std::optional<State<std::vector<QueuedDraftReference>>> recovered_references;
  /// Optional shared state for selected skill versions.
  std::optional<State<std::vector<SkillRef>>> skills;
  /// Optional handle for focusing the composer from the host shell.
  std::optional<ViewHandle> focus;
  /// Optional model and execution-profile editor.
  std::optional<AgentChatRunControls> run_controls;
  /// Optional handler enabling Ctrl+V / Cmd+V image & file paste and native file drag-and-drop onto the composer.
  std::optional<AgentChatAttachmentImport> attachment_import;
};

/// @brief Navigation state and review routing bindings for AgentChat().
struct AgentChatNavigation {
  /// Optional host-driven request to open a specific artifact review.
  std::optional<AgentChatReviewRequest> review_request;
  /// Optional host-driven request to focus a particular pending interaction.
  std::optional<AgentChatInteractionRequest> interaction_request;
  /// Reports the visible chat, interaction, or review so the host can compose its own navigation.
  std::optional<State<AgentChatPage>> page;
  /// Displays the requested review on its own surface.
  bool review_only = false;
  /// Lets the host handle opening an artifact and retain optional return focus.
  /// Return true when the host consumes the navigation.
  std::function<bool(const ArtifactPreview&, std::optional<ViewHandle>)> open_artifact_review;
};

/// @brief Optional custom view renderers for AgentChat() transcript blocks, forms and artifacts.
struct AgentChatRenderers {
  /// Presents a block from the visible transcript, with an empty result selecting the default rendering.
  /// An expanded tool step also supplies a ToolBlock with its call ID, alongside the output or its history anchor.
  std::function<std::optional<View>(const Message&, const ContentBlock&, std::shared_ptr<Conversation>)> block;
  /// Returns a custom form for the snapshot, or empty to use the default form.
  std::function<std::optional<View>(const InteractionSnapshot&, std::shared_ptr<Conversation>)> form;
  /// Returns a full review for a validated preview and its originating Conversation.
  std::function<std::optional<View>(const ArtifactPreview&, std::shared_ptr<Conversation>,
      State<AgentChatDraftSources>)> artifact;
  /// Returns an inline preview for a validated artifact, or empty for the default behavior.
  std::function<std::optional<View>(const ArtifactPreview&, std::shared_ptr<Conversation>)> artifact_summary;
};

/// @brief Optional host label resolvers for AgentChat() display text.
struct AgentChatLabels {
  /// Resolves a versioned agent reference to its visible name.
  std::function<std::string(const AgentRef&)> agent;
  /// Resolves an exact tool version to a display label for Run activity.
  /// An empty callback or label falls back to the tool ID.
  std::function<std::string(const ToolRef&)> tool;
  /// Supplies a label for an artifact attached to an approval preview.
  std::function<std::string(const ApprovalPreview&, const ArtifactRef&)> review_attachment;
};

/// @brief Optional UI integration points for AgentChat().
/// The default UI can render messages and standard interactions. Supply host views only for the artifacts,
/// forms or shell controls that require application-specific presentation.
struct AgentChatOptions {
  /// Composer state, controls and attachment import bindings.
  AgentChatComposerOptions composer;
  /// Review, interaction and page navigation bindings.
  AgentChatNavigation navigation;
  /// Custom renderers for transcript blocks, forms and artifacts.
  AgentChatRenderers renderers;
  /// Custom display labels for agents, tools and review attachments.
  AgentChatLabels labels;
  /// When bound, reports selections for host-supplied controls in place of the default selection menu.
  std::optional<AgentChatTextSelection::Binding> selection;
};

/// @brief Builds the default conversation view with history, interactions, selection and a composer.
/// @param conversation Open conversation obtained through SessionService::OpenAsync().
/// @param options Optional host view, navigation and composer bindings.
/// @return A composable view that owns its observation for the lifetime of the mounted conversation.
/// @see Conversation::ObserveAsync(), AgentChatSelection, AgentChatOptions
View AgentChat(std::shared_ptr<Conversation> conversation, AgentChatOptions options = {});

/// @brief Builds a standalone virtualized message view and observes the conversation while it is mounted.
/// @param conversation Open conversation whose history and selection permissions apply.
/// @param selection Optional output for an application-owned selection menu.
View AgentChatMessages(std::shared_ptr<Conversation> conversation,
                       std::optional<AgentChatTextSelection::Binding> selection = {});

/// @brief Builds a standalone composer with send, stop and queue controls.
/// @param conversation Open conversation used to send the draft and observe the current Run.
/// @param options Optional host-owned editor state, sources, controls and attachment import bindings.
View AgentChatComposer(std::shared_ptr<Conversation> conversation, AgentChatComposerOptions options = {});

/// @brief Builds quotation and side-chat actions for a selected artifact source.
/// @param conversation Open conversation whose permissions apply to the source read.
/// @param source Versioned selection to resolve. Empty hides the actions.
/// @param draft Composer state that receives the quote or side-chat conclusion.
/// @param on_citation_added Optional notification after the composer state is updated.
/// @return The actions view. Side chat needs the application service AgentChatSelection.
/// @see AgentChatSelection, Conversation::ReadSelectionAsync()
View AgentChatSourceActions(std::shared_ptr<Conversation> conversation, std::optional<SourceSlice> source,
                            State<AgentChatDraftSources> draft, std::function<void()> on_citation_added = {});

/// @brief Builds the composer chips and removal actions for staged attachments.
/// @param draft Composer state whose attachment entries the chips display and edit.
/// @return A view with one removable chip per staged attachment.
View AgentChatAttachmentChips(State<AgentChatDraftSources> draft);

/// @brief Builds selectable text for an exact artifact part and shares resulting references with the supplied draft.
/// @param conversation Open conversation whose permissions apply to the source read.
/// @param artifact Version of the artifact being displayed.
/// @param part Part that owns the displayed text.
/// @param text Canonical UTF-8 text of that part, used to derive the source byte offsets.
/// @param draft Composer state that receives a quote or conclusion from the selection.
/// @return A selectable text view that keeps the supplied artifact and part as its citation source.
/// @see AgentChatSourceActions(), Conversation::ReadSelectionAsync()
View AgentChatArtifactText(std::shared_ptr<Conversation> conversation, ArtifactRef artifact, PartId part,
                           std::string text, State<AgentChatDraftSources> draft);

} // namespace huxerui::agentkit
