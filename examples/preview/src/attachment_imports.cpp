#include <app_resources.h>
#include <huxerui/app.h>
#include <huxerui/theme.h>

#include "attachment_imports.h"
#include "office_documents.h"
#include "pdf_documents.h"
#include "preview_json.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <iterator>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
using namespace huxerui;

constexpr std::string_view prefix = "preview-attachment:";
constexpr std::size_t max_bytes = 4 << 20;
constexpr std::size_t max_inline_text_bytes = 256 << 10;
constexpr std::size_t max_pdf_extract_bytes = 16 << 20;
constexpr std::size_t max_office_extract_bytes = 24 << 20;
constexpr std::array<std::pair<std::string_view, std::string_view>, 7> formats{{
    {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"webp", "image/webp"}, {"heic", "image/heic"},
    {"heif", "image/heif"}, {"pdf", "application/pdf"},
}};
constexpr std::array<std::string_view, 33> text_extensions{{
    "txt", "md", "markdown", "csv", "tsv", "json", "yaml", "yml", "xml", "html", "htm",
    "css", "js", "jsx", "ts", "tsx", "py", "cpp", "cc", "cxx", "c", "h", "hpp",
    "rs", "go", "java", "kt", "swift", "sql", "log", "ini", "toml", "sh",
}};
constexpr std::array<std::string_view, 4> extra_text_extensions{{"cmake", "ps1", "bat", "properties"}};

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

bool Supports(kit::ModelCapabilities caps, std::string_view media_type) {
  return media_type.starts_with("image/") ? caps.image_input : caps.file_input;
}

std::string LowerExtension(std::string_view name) {
  const auto dot = name.find_last_of('.');
  if (dot == name.npos || dot + 1 >= name.size()) return {};
  std::string extension(name.substr(dot + 1));
  for (char& ch : extension) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return extension;
}

std::string TextAttachmentMediaType(const FileReference& file) {
  const auto ext = LowerExtension(file.Name());
  if (ext == "csv") return "text/csv";
  if (ext == "md" || ext == "markdown") return "text/markdown";
  if (ext == "json") return "application/json";
  if (ext == "xml") return "application/xml";
  if (ext == "html" || ext == "htm") return "text/html";
  if (!ext.empty() && (std::ranges::find(text_extensions, ext) != text_extensions.end() ||
      std::ranges::find(extra_text_extensions, ext) != extra_text_extensions.end())) {
    return "text/plain";
  }
  if (const auto mime = file.ContentType()) {
    if (mime->starts_with("text/") || *mime == "application/json" || *mime == "application/xml") return *mime;
  }
  return {};
}

std::string MediaType(const FileReference& file) {
  const auto extension = LowerExtension(file.Name());
  if (!extension.empty()) {
    const auto found = std::ranges::find_if(formats, [&](const auto& format) { return format.first == extension; });
    if (found != formats.end()) return std::string(found->second);
  }
  const auto metadata = file.ContentType();
  const auto found = std::ranges::find_if(formats, [&](const auto& format) { return metadata && *metadata == format.second; });
  return found == formats.end() ? std::string{} : std::string(found->second);
}

std::string FormatByteSize(std::size_t bytes) {
  char buf[32]{};
  if (bytes >= (1U << 20)) {
    std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / static_cast<double>(1U << 20));
    return buf;
  }
  if (bytes >= 1024U) {
    std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    return buf;
  }
  return std::to_string(bytes) + " B";
}

bool ValidUtf8Text(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c == 0) return false;
    if (c < 0x80) { ++i; continue; }
    std::size_t len = 0;
    std::uint32_t cp = 0;
    if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
    else return false;
    if (i + len > text.size()) return false;
    for (std::size_t k = 1; k < len; ++k) {
      const auto b = static_cast<unsigned char>(text[i + k]);
      if ((b & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (b & 0x3F);
    }
    if ((len == 2 && cp < 0x80) || (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) ||
        (len == 4 && (cp < 0x10000 || cp > 0x10FFFF))) return false;
    i += len;
  }
  return true;
}

std::optional<ImageAsset> TryMakeImagePreview(std::string_view media_type, const Bytes& bytes) {
  if (media_type != "image/png" && media_type != "image/jpeg") return {};
  try {
    auto asset = ImageAsset::CopyEncoded(bytes);
    if (asset.HasValue()) return asset;
  } catch (const std::exception&) {
  }
  return {};
}

std::optional<File> PayloadFile(const File& directory, std::string_view handle) {
  if (handle.empty() || handle.size() > 128 || !std::ranges::all_of(handle, [](char ch) {
        return (ch >= '0' && ch <= '9') || ch == '-';
      })) return {};
  return directory.Child(std::string(handle) + ".bin");
}

} // namespace

struct AttachmentImports::Selection {
  kit::AgentChatAttachment attachment;
  std::string media_type;
  Bytes bytes;
  bool writing = false;
  bool saved = false;
};

AttachmentImports::AttachmentImports(File directory) : directory_(std::move(directory)) {}

kit::Async<std::shared_ptr<const kit::AgentChatAttachment>> AttachmentImports::Stage(FileReference source,
    kit::ModelCapabilities capabilities) {
  using Entry = std::shared_ptr<const kit::AgentChatAttachment>;
  auto media_type = MediaType(source);
  const bool pdf_file = IsPdfFile(source.Name(), source.ContentType());
  const bool office_file = !pdf_file && IsOfficeFile(source.Name(), source.ContentType());
  const bool native_pdf = pdf_file && capabilities.file_input;
  const bool extract_pdf = pdf_file && !native_pdf;
  const bool text_file = !extract_pdf && !office_file && media_type.empty();
  if (text_file) media_type = TextAttachmentMediaType(source);
  if (!extract_pdf && !office_file && (media_type.empty() || (!text_file && !Supports(capabilities, media_type))))
    co_return Fail<Entry>(kit::ErrorCode::Unsupported, "The selected model does not accept this file type.");
  auto opened = co_await source.OpenReadAsync();
  if (!opened.Succeeded()) co_return Fail<Entry>(kit::ErrorCode::ProviderFailure, "Could not read the selected file.");
  auto stream = std::move(opened).Value();
  const std::size_t budget = extract_pdf ? max_pdf_extract_bytes
      : office_file ? max_office_extract_bytes
      : text_file ? max_inline_text_bytes : max_bytes;
  Bytes bytes;
  for (;;) {
    auto read = co_await stream.ReadAsync(std::min<std::size_t>(32 * 1024, budget - bytes.size() + 1));
    if (!read.Succeeded()) co_return Fail<Entry>(kit::ErrorCode::ProviderFailure, "Could not read the selected file.");
    if (read.Value().empty()) break;
    if (read.Value().size() > budget - bytes.size()) {
      co_return Fail<Entry>(kit::ErrorCode::BudgetExceeded, extract_pdf
          ? "PDF documents for text extraction may use up to 16 MB."
          : office_file
          ? "Office documents may use up to 24 MB."
          : text_file
          ? "Text attachments may use up to 256 KB."
          : "The selected file exceeds the Preview attachment budget.");
    }
    bytes.insert(bytes.end(), read.Value().begin(), read.Value().end());
  }
  if (bytes.empty()) co_return Fail<Entry>(kit::ErrorCode::InvalidArgument, "The selected file is empty.");

  std::string detail;
  std::optional<ImageAsset> preview;
  if (extract_pdf) {
    auto extracted = co_await RunWorker(ExtractPdfDocument, std::string(source.Name()), std::move(bytes),
        static_cast<std::size_t>(200 * 1024), capabilities.image_input);
    if (!extracted.Succeeded()) co_return kit::AgentResult<Entry>::Failure(extracted.Error());
    auto doc = std::move(extracted).Value();
    if (doc.visual_fallback && !doc.visual_fallback_png.empty()) {
      bytes = std::move(doc.visual_fallback_png);
      media_type = "image/png";
      preview = TryMakeImagePreview("image/png", !doc.thumbnail_png.empty() ? doc.thumbnail_png : bytes);
      detail = std::move(doc.summary_detail);
    } else {
      const auto& md = doc.markdown;
      bytes.assign(reinterpret_cast<const std::byte*>(md.data()),
                   reinterpret_cast<const std::byte*>(md.data() + md.size()));
      media_type = "text/markdown";
      if (!doc.thumbnail_png.empty()) preview = TryMakeImagePreview("image/png", doc.thumbnail_png);
      detail = std::move(doc.summary_detail);
    }
  } else if (office_file) {
    auto extracted = co_await RunWorker(ExtractOfficeDocument, std::string(source.Name()), std::move(bytes),
        static_cast<std::size_t>(200 * 1024));
    if (!extracted.Succeeded()) co_return kit::AgentResult<Entry>::Failure(extracted.Error());
    auto doc = std::move(extracted).Value();
    const auto& md = doc.markdown;
    bytes.assign(reinterpret_cast<const std::byte*>(md.data()),
                 reinterpret_cast<const std::byte*>(md.data() + md.size()));
    media_type = "text/markdown";
    detail = std::move(doc.summary_detail);
  } else if (text_file) {
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    if (!ValidUtf8Text(text)) {
      co_return Fail<Entry>(kit::ErrorCode::InvalidArgument, "The selected text file is not valid UTF-8.");
    }
    detail = FormatByteSize(bytes.size());
  } else if (native_pdf) {
    auto thumb = co_await RunWorker(RenderPdfThumbnailPng, bytes, 240);
    if (!thumb.empty()) preview = TryMakeImagePreview("image/png", thumb);
    detail = "PDF \xC2\xB7 " + FormatByteSize(bytes.size());
  } else {
    preview = TryMakeImagePreview(media_type, bytes);
    detail = FormatByteSize(bytes.size());
    if (preview && preview->PixelWidth() > 0 && preview->PixelHeight() > 0) {
      detail = std::to_string(preview->PixelWidth()) + "x" + std::to_string(preview->PixelHeight()) + " \xC2\xB7 " + detail;
    }
  }
  auto selection = std::make_shared<Selection>(Selection{
      kit::AgentChatAttachment{
          .id = {std::string(prefix) + kit::NewCommandId().value},
          .name = source.Name().empty() ? "attachment.txt" : source.Name(),
          .preview = std::move(preview),
          .detail = std::move(detail),
      },
      media_type, std::move(bytes)});
  std::erase_if(drafts_, [](const auto& entry) { return entry.second.expired(); });
  drafts_.emplace(selection->attachment.id, selection);
  co_return kit::AgentResult<Entry>::Success(Entry(selection, &selection->attachment));
}

kit::Async<std::shared_ptr<const kit::AgentChatAttachment>> AttachmentImports::StageImage(
    ImageAsset image, kit::ModelCapabilities capabilities, std::string name) {
  using Entry = std::shared_ptr<const kit::AgentChatAttachment>;
  if (!image.HasValue()) {
    co_return Fail<Entry>(kit::ErrorCode::InvalidArgument, "The clipboard does not contain a valid image.");
  }
  const auto encoded = image.EncodedBytes();
  if (encoded.empty()) {
    co_return Fail<Entry>(kit::ErrorCode::InvalidArgument, "The pasted image is empty.");
  }
  if (encoded.size() > max_bytes) {
    co_return Fail<Entry>(kit::ErrorCode::BudgetExceeded, "The pasted image exceeds the 4 MB attachment limit.");
  }
  const bool jpeg = image.Format() == ImageFormat::Jpeg;
  const std::string media_type = jpeg ? "image/jpeg" : "image/png";
  if (!capabilities.image_input) {
    co_return Fail<Entry>(kit::ErrorCode::Unsupported, "The selected model does not accept image attachments.");
  }
  if (name.empty()) {
    name = jpeg ? "pasted-image.jpg" : "pasted-image.png";
  }
  Bytes bytes(encoded.begin(), encoded.end());
  std::string detail = FormatByteSize(bytes.size());
  if (image.PixelWidth() > 0 && image.PixelHeight() > 0) {
    detail = std::to_string(image.PixelWidth()) + "x" + std::to_string(image.PixelHeight()) + " \xC2\xB7 " + detail;
  }
  auto selection = std::make_shared<Selection>(Selection{
      kit::AgentChatAttachment{
          .id = {std::string(prefix) + kit::NewCommandId().value},
          .name = std::move(name),
          .preview = std::move(image),
          .detail = std::move(detail),
      },
      media_type, std::move(bytes)});
  std::erase_if(drafts_, [](const auto& entry) { return entry.second.expired(); });
  drafts_.emplace(selection->attachment.id, selection);
  co_return kit::AgentResult<Entry>::Success(Entry(selection, &selection->attachment));
}

kit::Async<kit::ArtifactDraft> AttachmentImports::Resolve(kit::ArtifactId id) {
  const auto found = drafts_.find(id);
  auto selected = found == drafts_.end() ? nullptr : found->second.lock();
  if (!selected) co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::NotFound, "The draft attachment is no longer available.");
  if (selected->writing) co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::Busy, "The attachment is being saved.");
  const auto handle = id.value.substr(prefix.size());
  const auto file = PayloadFile(directory_, handle);
  if (!file) co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::InvalidArgument, "Invalid attachment ID.");
  if (!selected->saved) {
    selected->writing = true;
    const auto release = std::unique_ptr<bool, void(*)(bool*)>(&selected->writing, [](bool* writing) { *writing = false; });
    if (!co_await directory_.CreateDirectoriesAsync())
      co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::PersistenceFailure, "Could not open the private attachment directory.");
    const auto prior = co_await file->StatAsync();
    if (prior.Succeeded()) co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::Conflict, "The attachment path is already occupied.");
    if (prior.Error().code != IoErrorCode::NotFound)
      co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::PersistenceFailure, "Could not check the attachment destination.");
    if (!co_await file->WriteBytesAsync(selected->bytes)) {
      static_cast<void>(co_await file->DeleteAsync());
      co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::PersistenceFailure, "Could not save the attachment snapshot.");
    }
    selected->saved = true;
  }
  co_return kit::AgentResult<kit::ArtifactDraft>::Success({.id = std::move(id), .type = selected->media_type,
      .name = selected->attachment.name, .storage_handle = handle, .size_bytes = selected->bytes.size()});
}

std::optional<std::string> AttachmentImports::StagedMediaType(const kit::ArtifactId& id) const {
  const auto found = drafts_.find(id);
  if (found == drafts_.end()) return {};
  const auto selected = found->second.lock();
  if (!selected) return {};
  return selected->media_type;
}

kit::ArtifactStore WithAttachmentImports(kit::ArtifactStore artifacts, std::shared_ptr<AttachmentImports> imports) {
  artifacts.resolve_staged_attachment = [imports](kit::ActionParty actor, kit::SessionId, kit::ArtifactId id)
      -> kit::Async<kit::ArtifactDraft> {
    if (actor.kind != kit::ActionParty::Kind::User)
      co_return Fail<kit::ArtifactDraft>(kit::ErrorCode::PermissionDenied, "An attachment requires a user submission.");
    co_return co_await imports->Resolve(std::move(id));
  };
  artifacts.open = [directory = imports->Directory(), open = std::move(artifacts.open)](kit::ArtifactResolveRequest request)
      -> kit::Async<AsyncInputStream> {
    if (!request.artifact.id.value.starts_with(prefix) && open) co_return co_await open(std::move(request));
    const auto file = PayloadFile(directory, request.storage_handle);
    if (!file || request.artifact.version != 1 || request.artifact.id.value != std::string(prefix) + request.storage_handle)
      co_return Fail<AsyncInputStream>(kit::ErrorCode::NotFound, "Attachment version unavailable.");
    auto stream = co_await file->OpenReadAsync();
    if (!stream.Succeeded()) co_return Fail<AsyncInputStream>(kit::ErrorCode::NotFound, "Attachment snapshot unavailable.");
    co_return kit::AgentResult<AsyncInputStream>::Success(std::move(stream).Value());
  };
  artifacts.preview = [directory = imports->Directory(), preview = std::move(artifacts.preview)](kit::ArtifactResolveRequest request)
      -> kit::Async<kit::ArtifactPreview> {
    if (!request.artifact.id.value.starts_with(prefix) && preview) co_return co_await preview(std::move(request));
    const auto file = PayloadFile(directory, request.storage_handle);
    if (!file || request.artifact.version != 1 || request.artifact.id.value != std::string(prefix) + request.storage_handle)
      co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "Attachment snapshot unavailable.");
    const auto status = co_await file->StatAsync();
    if (!status.Succeeded())
      co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "Attachment snapshot unavailable.");
    std::optional<kit::JsonValue> structured;
    if (auto reader = co_await file->OpenReadAsync(); reader.Succeeded()) {
      auto head = co_await reader.Value().ReadAsync(5);
      if (head.Succeeded() && head.Value().size() == 5 &&
          std::string_view(reinterpret_cast<const char*>(head.Value().data()), 5) == "%PDF-") {
        structured = DecodeJson(nlohmann::json{{"kind", "application/pdf"}, {"file", file->Path()}});
      }
    }
    co_return kit::AgentResult<kit::ArtifactPreview>::Success({
        .artifact = request.artifact, .structured = std::move(structured)});
  };
  return artifacts;
}

void AppendDraftAttachments(State<kit::AgentChatDraftSources> sources,
    std::vector<std::shared_ptr<const kit::AgentChatAttachment>> items) {
  if (items.empty()) return;
  auto next = sources.Get();
  bool changed = false;
  for (auto& item : items) {
    if (!item) continue;
    const bool duplicate = std::ranges::any_of(next.attachments, [&](const auto& existing) {
      return existing && existing->id == item->id;
    });
    if (duplicate) continue;
    next.attachments.push_back(std::move(item));
    changed = true;
  }
  if (changed) sources = std::move(next);
}

kit::AgentChatAttachmentImport MakeComposerAttachmentImport(
    std::shared_ptr<AttachmentImports> imports,
    kit::ModelCapabilities capabilities,
    kit::ModelCapabilities image_capabilities,
    std::function<void(bool)> on_staged,
    std::string mixed_files_error) {
  using AttachmentList = std::vector<std::shared_ptr<const kit::AgentChatAttachment>>;
  using AttachmentEntry = std::shared_ptr<const kit::AgentChatAttachment>;
  const kit::ModelCapabilities accepted{
      .image_input = capabilities.image_input || image_capabilities.image_input,
      .file_input = capabilities.file_input,
  };
  return {
      .import_files = [imports, capabilities, image_capabilities, accepted, on_staged, mixed_files_error](
          std::vector<FileReference> files) -> kit::Async<AttachmentList> {
        if (!imports || files.empty()) co_return kit::AgentResult<AttachmentList>::Success({});
        AttachmentList staged_items;
        std::optional<kit::AgentError> last_error;
        bool has_image = false;
        bool has_binary_file = false;
        for (auto& file : files) {
          const auto binary_type = MediaType(file);
          auto staged = co_await imports->Stage(std::move(file), accepted);
          if (!staged.Succeeded()) {
            last_error = staged.Error();
            continue;
          }
          const auto actual_type = imports->StagedMediaType(staged.Value()->id).value_or(binary_type);
          if (!actual_type.empty()) {
            const bool is_image = actual_type.starts_with("image/");
            const bool is_native_pdf = actual_type == "application/pdf" && accepted.file_input;
            has_image |= is_image;
            has_binary_file |= !is_image && is_native_pdf;
          }
          staged_items.push_back(std::move(staged).Value());
        }
        if (staged_items.empty()) {
          co_return last_error ? kit::AgentResult<AttachmentList>::Failure(*last_error)
                               : kit::AgentResult<AttachmentList>::Success({});
        }
        const bool use_image_model = has_image && image_capabilities.image_input &&
            (!has_binary_file || image_capabilities.file_input);
        if (!use_image_model &&
            ((has_image && !capabilities.image_input) || (has_binary_file && !capabilities.file_input))) {
          co_return Fail<AttachmentList>(kit::ErrorCode::Unsupported, mixed_files_error);
        }
        if (on_staged) on_staged(use_image_model);
        co_return kit::AgentResult<AttachmentList>::Success(std::move(staged_items));
      },
      .import_image = [imports, capabilities, image_capabilities, accepted, on_staged, mixed_files_error](
          ImageAsset image) -> kit::Async<AttachmentEntry> {
        if (!imports) co_return kit::AgentResult<AttachmentEntry>::Success({});
        auto staged = co_await imports->StageImage(std::move(image), accepted);
        if (!staged.Succeeded()) co_return kit::AgentResult<AttachmentEntry>::Failure(staged.Error());
        const bool use_image_model = !capabilities.image_input && image_capabilities.image_input;
        if (!use_image_model && !capabilities.image_input) {
          co_return Fail<AttachmentEntry>(kit::ErrorCode::Unsupported, mixed_files_error);
        }
        if (on_staged) on_staged(use_image_model);
        co_return kit::AgentResult<AttachmentEntry>::Success(std::move(staged).Value());
      },
  };
}

[[huxerui::composable]]
View ComposerAddMenu(std::shared_ptr<AttachmentImports> imports, State<kit::AgentChatDraftSources> sources,
    kit::ModelCapabilities capabilities, kit::ModelCapabilities image_capabilities, std::function<void(bool)> on_staged,
    std::vector<MenuEntry> actions) {
  const auto picker = UseService<FilePicker>();
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const auto mixed_files = UseString(::app::strings::ui_attachment_model_required);
  const kit::ModelCapabilities accepted{.image_input = capabilities.image_input || image_capabilities.image_input,
      .file_input = capabilities.file_input};
  const auto importer = MakeComposerAttachmentImport(imports, capabilities, image_capabilities, on_staged, mixed_files);
  const auto pick = [picker, tasks, accepted, busy, error, importer, sources] {
    if (busy.Get()) return;
    busy = true;
    error = "";
    tasks.Launch([picker, accepted, busy, error, importer, sources]() -> Task<void> {
      FilePickerFilter filter{.name = "Attachments"};
      for (const auto& [ext, mime] : formats) {
        if (!Supports(accepted, mime)) continue;
        filter.extensions.emplace_back(ext);
        if (std::ranges::find(filter.content_types, mime) == filter.content_types.end()) filter.content_types.emplace_back(mime);
      }
      for (const auto ext : {"pdf", "docx", "xlsx", "pptx", "txt", "md", "csv", "json", "log", "xml", "yaml", "yml"}) {
        if (std::ranges::find(filter.extensions, ext) == filter.extensions.end()) {
          filter.extensions.emplace_back(ext);
        }
      }
      auto selected = co_await picker->OpenFilesAsync(std::move(filter));
      if (!selected.empty() && importer.import_files) {
        auto imported = co_await importer.import_files(std::move(selected));
        if (imported.Succeeded()) AppendDraftAttachments(sources, std::move(imported).Value());
        else error = imported.Error().message;
      }
      busy = false;
    });
  };
  auto entries = actions;
  if (imports && picker && picker->CanOpenFiles())
    entries.insert(entries.begin(), MenuItem(::app::images::folder, ::app::strings::ui_attach_files, pick));
  if (entries.empty()) return View{};
  const auto label = ::app::strings::ui_composer_add;
  auto style = UseEnvironment<IconButtonStyle>();
  style.icon_size = 18.0F;
  style.minimum_interactive_size = 34.0F;
  style.state_layer_size = 30.0F;
  auto control = ProvideEnvironment(style, IconButton(::app::images::add, label)
      .OnClick([menu, anchor, entries = std::move(entries)] {
        menu.Show(anchor, entries, {.placement = {AnchorSide::Above, AnchorAlignment::Start}});
      }).With(anchor, Tooltip(label), Enabled(!busy.Get())).Key("composer-add"));
  if (error->empty()) return control;
  return Column{std::move(control), Text(error.Get(), TextRole::Label)}.With(Spacing(4.0F));
}

} // namespace agentkit_preview
