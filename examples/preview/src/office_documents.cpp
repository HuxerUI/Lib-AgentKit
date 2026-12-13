#include "office_documents.h"

#include "link_navigation.h"
#include "preview_json.h"
#include "preview_theme.h"
#include "workbench_panel.h"

#include <app_resources.h>
#include <huxerui/huxerui.h>
#include <nlohmann/json.hpp>

#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
#include <huxerui/office.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <optional>
#include <sstream>
#include <utility>

namespace agentkit_preview {
using namespace huxerui;
namespace kit = agentkit;
namespace {

using Json = nlohmann::json;

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::string LowerAscii(std::string_view input) {
  std::string out(input);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

std::string LowerExtension(std::string_view name) {
  const auto dot = name.find_last_of('.');
  if (dot == std::string_view::npos || dot + 1 >= name.size()) return {};
  return LowerAscii(name.substr(dot + 1));
}

bool SafeHandle(std::string_view handle) {
  if (handle.empty() || handle.size() > 160) return false;
  return std::ranges::all_of(handle, [](unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '-' || ch == '_';
  });
}

std::string_view OfficeUtf8Prefix(std::string_view text, std::size_t limit) {
  if (text.size() <= limit) return text;
  while (limit > 0 && (static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80) --limit;
  return text.substr(0, limit);
}

std::string SanitizeFilename(std::string_view raw, std::string_view fallback_stem, std::string_view ext) {
  std::string stem;
  for (unsigned char ch : raw) {
    if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
        ch == '<' || ch == '>' || ch == '|' || ch < 0x20) {
      stem.push_back('_');
    } else {
      stem.push_back(static_cast<char>(ch));
    }
  }
  while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.')) stem.pop_back();
  while (!stem.empty() && stem.front() == ' ') stem.erase(stem.begin());
  if (stem.empty()) stem = std::string(fallback_stem);
  stem.resize(OfficeUtf8Prefix(stem, 80).size());
  const std::string lower = LowerAscii(stem);
  const std::string lower_ext = LowerAscii(ext);
  if (!lower.ends_with(lower_ext)) stem += ext;
  return stem;
}

std::optional<File> OfficeMetaFile(const File& directory, std::string_view handle) {
  if (!SafeHandle(handle)) return {};
  return directory.Child(std::string(handle) + ".meta.json");
}

std::optional<File> OfficeBinaryFile(const File& directory, std::string_view handle, std::string_view ext) {
  if (!SafeHandle(handle)) return {};
  return directory.Child(std::string(handle) + std::string(ext));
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

std::string_view KindBadge(OfficeFileKind kind) {
  switch (kind) {
    case OfficeFileKind::Word: return "DOCX";
    case OfficeFileKind::Spreadsheet: return "XLSX";
    case OfficeFileKind::Presentation: return "PPTX";
    case OfficeFileKind::Unknown: return "OFFICE";
  }
  return "OFFICE";
}

#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
OfficeFileKind FromLibFormat(office::DocumentFormat fmt) {
  switch (fmt) {
    case office::DocumentFormat::Docx: return OfficeFileKind::Word;
    case office::DocumentFormat::Xlsx: return OfficeFileKind::Spreadsheet;
    case office::DocumentFormat::Pptx: return OfficeFileKind::Presentation;
    default: return OfficeFileKind::Unknown;
  }
}

kit::AgentResult<ExtractedOffice> ExtractFromPackage(
    const office::OfficePackage& pkg,
    std::size_t max_output_bytes) {
  const OfficeFileKind kind = FromLibFormat(pkg.Format());
  if (kind == OfficeFileKind::Unknown) {
    return Fail<ExtractedOffice>(kit::ErrorCode::Unsupported, "Unsupported Office document format.");
  }

  // Use streaming DocumentChunker to bound memory even on very large spreadsheets/documents.
  office::ChunkOptions chunk_opts{};
  chunk_opts.max_chars = 3000;
  chunk_opts.overlap_chars = 0;
  chunk_opts.include_context_header = true;
  chunk_opts.repeat_table_headers = true;
  chunk_opts.include_speaker_notes = true;
  chunk_opts.include_comments = true;

  std::string markdown;
  bool truncated = false;
  office::DocumentChunker chunker(chunk_opts);
  auto stream_res = chunker.StreamChunks(pkg, [&](office::DocumentChunk chunk) -> bool {
    if (chunk.markdown.empty()) return true;
    if (!markdown.empty() && max_output_bytes - markdown.size() < 2) {
      truncated = true;
      return false;
    }
    if (!markdown.empty()) markdown += "\n\n";
    const auto text = OfficeUtf8Prefix(chunk.markdown, max_output_bytes - markdown.size());
    markdown.append(text);
    truncated = text.size() < chunk.markdown.size();
    return !truncated;
  });

  if (!stream_res.Succeeded()) {
    // Fallback to full DOM markdown export for small/unusual packages.
    auto doc_res = pkg.ReadDocument({});
    if (!doc_res.Succeeded()) {
      return Fail<ExtractedOffice>(kit::ErrorCode::ProviderFailure,
          "Could not parse Office document: " + doc_res.Error().message);
    }
    office::MarkdownOptions md_opts{};
    md_opts.include_comments = true;
    md_opts.include_speaker_notes = true;
    md_opts.max_rows_per_sheet = 500;
    markdown = office::OfficeExporter::ToMarkdown(doc_res.Value(), md_opts);
    const auto size = OfficeUtf8Prefix(markdown, max_output_bytes).size();
    truncated = size < markdown.size();
    markdown.resize(size);
  }

  constexpr std::string_view truncated_note = "\n\n_(Content truncated to fit context budget)_\n";
  if (truncated && truncated_note.size() <= max_output_bytes) {
    markdown.resize(OfficeUtf8Prefix(markdown, max_output_bytes - truncated_note.size()).size());
    markdown.append(truncated_note);
  }

  std::string detail(KindBadge(kind));
  if (kind == OfficeFileKind::Spreadsheet) {
    if (auto wb = pkg.OpenWorkbookReader(); wb.Succeeded()) {
      const auto count = wb.Value().Sheets().size();
      detail += " \xc2\xb7 " + std::to_string(count) + (count == 1 ? " sheet" : " sheets");
    }
  } else if (kind == OfficeFileKind::Presentation) {
    if (auto pr = pkg.OpenPresentationReader(); pr.Succeeded()) {
      const auto count = pr.Value().SlideCount();
      detail += " \xc2\xb7 " + std::to_string(count) + (count == 1 ? " slide" : " slides");
    }
  } else if (!markdown.empty()) {
    detail += " \xc2\xb7 " + FormatByteSize(markdown.size());
  }

  if (markdown.empty() && !truncated) {
    markdown = OfficeUtf8Prefix("_(Empty Office document)_", max_output_bytes);
  }

  return kit::AgentResult<ExtractedOffice>::Success(ExtractedOffice{
      .kind = kind,
      .markdown = std::move(markdown),
      .summary_detail = std::move(detail),
      .truncated = truncated,
  });
}

office::OfficeTable BuildWordTableFromJson(const Json& table_json) {
  office::OfficeTable table;
  table.banded_rows = true;
  table.show_borders = true;
  table.border_preset = office::TableBorderPreset::All;

  if (const auto headers = table_json.find("headers"); headers != table_json.end() && headers->is_array() && !headers->empty()) {
    office::OfficeTableRow hrow;
    hrow.is_header_row = true;
    for (const auto& cell_val : *headers) {
      std::string text = cell_val.is_string() ? cell_val.get<std::string>() : cell_val.dump();
      office::OfficeTableCell cell;
      cell.is_header = true;
      cell.background_rgb = "F2F4F7";
      cell.paragraphs.push_back(office::OfficeParagraph{
          .runs = {office::OfficeRun{.text = std::move(text), .bold = true}},
      });
      hrow.cells.push_back(std::move(cell));
    }
    table.rows.push_back(std::move(hrow));
  }

  if (const auto rows = table_json.find("rows"); rows != table_json.end() && rows->is_array()) {
    for (const auto& row_val : *rows) {
      if (!row_val.is_array()) continue;
      office::OfficeTableRow row;
      for (const auto& cell_val : row_val) {
        std::string text = cell_val.is_string() ? cell_val.get<std::string>()
                         : cell_val.is_null() ? std::string{} : cell_val.dump();
        office::OfficeTableCell cell;
        cell.paragraphs.push_back(office::OfficeParagraph{
            .runs = {office::OfficeRun{.text = std::move(text)}},
        });
        row.cells.push_back(std::move(cell));
      }
      if (!row.cells.empty()) table.rows.push_back(std::move(row));
    }
  }
  return table;
}
#endif

kit::JsonSchema CreateWordSchema() {
  return kit::JsonSchema{DecodeJson(Json::parse(R"json({
    "type": "object",
    "properties": {
      "title": {"type": "string", "description": "Document title used for heading and metadata."},
      "filename": {"type": "string", "description": "Optional .docx filename."},
      "subtitle": {"type": "string", "description": "Optional subtitle or executive summary intro."},
      "sections": {
        "type": "array",
        "description": "Ordered document sections containing headings, paragraphs, bullet lists, and tables.",
        "items": {
          "type": "object",
          "properties": {
            "heading": {"type": "string"},
            "level": {"type": "integer", "minimum": 1, "maximum": 4},
            "paragraphs": {"type": "array", "items": {"type": "string"}},
            "bullets": {"type": "array", "items": {"type": "string"}},
            "table": {
              "type": "object",
              "properties": {
                "headers": {"type": "array", "items": {"type": "string"}},
                "rows": {"type": "array", "items": {"type": "array"}}
              }
            }
          }
        }
      }
    },
    "required": ["title", "sections"],
    "additionalProperties": false
  })json"))};
}

kit::JsonSchema CreateExcelSchema() {
  return kit::JsonSchema{DecodeJson(Json::parse(R"json({
    "type": "object",
    "properties": {
      "title": {"type": "string", "description": "Workbook title stored in metadata."},
      "filename": {"type": "string", "description": "Optional .xlsx filename."},
      "sheets": {
        "type": "array",
        "description": "Ordered worksheets. Cell values may be text, numbers, booleans, or Excel formulas starting with '=' (for example '=SUM(B2:B10)').",
        "items": {
          "type": "object",
          "properties": {
            "name": {"type": "string", "description": "Worksheet tab name (up to 31 characters)."},
            "headers": {"type": "array", "items": {"type": "string"}},
            "rows": {"type": "array", "items": {"type": "array"}}
          },
          "required": ["name"]
        }
      }
    },
    "required": ["title", "sheets"],
    "additionalProperties": false
  })json"))};
}

#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
ButtonStyle QuietOfficeBarButton(ButtonStyle style, const ThemeSpec& theme, bool active = false) {
  const auto& colors = theme.colors;
  style.background = active ? colors.primary_container : Color::Transparent();
  style.disabled_background = Color::Transparent();
  style.label_style = {Font::System(12.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Medium),
                       active ? colors.on_primary_container : colors.on_surface_variant};
  style.disabled_label = PreviewTint(colors.surface, colors.on_surface_variant, 0.45F);
  style.padding = EdgeInsets::Symmetric(8.0F, 3.0F);
  style.minimum_height = 26.0F;
  style.corner_radii = CornerRadii{6.0F};
  style.indication = PreviewRowIndication(theme, 6.0F);
  return style;
}

[[huxerui::composable]]
View OfficeFindBar(office::OfficeController controller) {
  const auto query = UseState(TextEditingValue::FromText(controller.SearchQuery()));
  const auto count = controller.SearchMatches().size();
  return Row{
      TextField(query).Placeholder(::app::strings::ui_office_search)
          .OnChanged([query, controller](const TextEditingValue& next) {
            query = next;
            controller.SetSearchQuery(next.text, controller.ActiveSearchOptions());
          })
          .OnSubmitted([controller] { controller.NextSearchMatch(); }).With(Grow()),
      Text(count ? std::to_string(controller.ActiveSearchMatchIndex() + 1) + " / " + std::to_string(count) : "0"),
      Button(::app::strings::ui_office_previous_match).OnClick([controller] { controller.PrevSearchMatch(); })
          .With(Enabled(count > 0)),
      Button(::app::strings::ui_office_next_match).OnClick([controller] { controller.NextSearchMatch(); })
          .With(Enabled(count > 0)),
  }.With(Spacing(6.0F), Padding(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

#endif

[[huxerui::composable]]
View OfficeWorkbenchPanelView(std::string path, bool allow_edit, std::string display_name) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
  const auto tasks = UseTaskScope();
  const auto picker = UseOptionalPreviewFilePicker();
  const auto controller = office::UseOfficeController();
  const auto loading = UseState(true);
  const auto error = UseState(std::string{});
  const auto editable = UseState(true);
  const auto show_search = UseState(false);
  const auto saving = UseState(false);
  const auto save_notice = UseState(std::string{});

  Lifecycle([path, display_name, tasks, controller, loading, error, save_notice]() -> std::function<void()> {
    loading = true;
    error = std::string{};
    save_notice = std::string{};
    auto task = tasks.Launch([path, display_name, controller, loading, error]() -> Task<void> {
      const File target(path);
      auto opened = co_await office::OfficeDocument::OpenAsync(target);
      if (!opened.Succeeded()) {
        error = opened.Error().message;
        loading = false;
        co_return;
      }
      controller.Load(std::move(opened).Value(), display_name.empty() ? target.Name() : display_name);
      loading = false;
    });
    return [task, controller] {
      task.Cancel();
      controller.Clear();
    };
  }, path, display_name);

  (void)controller.Revision();
  const bool dirty = controller.IsDirty();
  const float zoom = controller.Zoom();
  const auto saved_label = UseString(::app::strings::ui_office_saved);

  const auto save_in_place = [allow_edit, controller, path, tasks, saving, error, save_notice, saved_label] {
    if (!allow_edit || saving.Get() || !controller.HasDocument()) return;
    saving = true;
    error = std::string{};
    save_notice = std::string{};
    tasks.Launch([controller, path, saving, error, save_notice, saved_label]() -> Task<void> {
      auto res = co_await controller.SaveAsync(File(path));
      saving = false;
      if (res.Succeeded()) save_notice = saved_label;
      else error = res.Error().message;
    });
  };

  const auto export_failed = UseString(::app::strings::ui_office_export_failed);
  const auto filter_label = UseString(::app::strings::ui_office_document);
  const auto save_as = [allow_edit, controller, path, display_name, picker, tasks, saving, error, save_notice, saved_label,
                        export_failed, filter_label] {
    const auto* document = controller.Document();
    if (saving.Get() || !document || !picker || !picker->CanSaveFiles()) return;
    saving = true;
    error = std::string{};
    save_notice = std::string{};
    tasks.Launch([document = allow_edit ? std::optional{*document} : std::nullopt,
                  path, display_name, picker, saving, error, save_notice, saved_label,
                  export_failed, filter_label]() -> Task<void> {
      const File src(path);
      const std::string ext = LowerExtension(src.Name());
      const std::string filter_ext = ext.empty() ? "docx" : ext;
      const SaveFileOptions options{
          .suggested_name = display_name.empty() ? src.Name() : display_name,
          .filter = {.name = filter_label, .extensions = {filter_ext}},
      };
      if (!document) {
        const bool ok = co_await picker->SaveFileAsync(src, options);
        saving = false;
        if (ok) save_notice = saved_label;
        co_return;
      }
      auto bytes_res = co_await RunWorker([document = std::move(*document)] { return document.SaveToBytes(); });
      if (!bytes_res.Succeeded()) {
        saving = false;
        error = bytes_res.Error().message;
        co_return;
      }
      auto temp_dir = File(std::filesystem::temp_directory_path().u8string());
      auto temp = temp_dir.Child("ganwork-office-" + kit::NewCommandId().value + "." + filter_ext);
      if (!co_await temp.WriteBytesAsync(bytes_res.Value())) {
        saving = false;
        error = export_failed;
        co_return;
      }
      const bool ok = co_await picker->SaveFileAsync(temp, options);
      static_cast<void>(co_await temp.DeleteAsync());
      saving = false;
      if (ok) save_notice = saved_label;
    });
  };

  const auto base_btn = UseEnvironment<ButtonStyle>();
  std::vector<View> bar_items;
  const std::string summary = controller.HasDocument()
      ? (dirty ? "* " : "") + controller.Document()->Summary()
      : File(path).Name();
  bar_items.push_back(Text(summary, TextRole::Label)
      .Style({Font::System(11.5F), dirty ? colors.primary : colors.on_surface_variant})
      .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()));
  if (!save_notice->empty()) {
    bar_items.push_back(Text(save_notice.Get(), TextRole::Label)
        .Style({Font::System(11.5F), PreviewSuccess(theme.brightness)}));
  }
  bar_items.push_back(ProvideEnvironment(QuietOfficeBarButton(base_btn, theme, show_search.Get()),
      Button(::app::strings::ui_office_search).OnClick([show_search] { show_search = !show_search.Get(); })
          .With(Enabled(controller.HasDocument())).Key("workbench-office-search-toggle")));
  bar_items.push_back(ProvideEnvironment(QuietOfficeBarButton(base_btn, theme, false),
      Button("-").OnClick([controller] { controller.ZoomOut(); }).With(Enabled(controller.HasDocument()))));
  bar_items.push_back(ProvideEnvironment(QuietOfficeBarButton(base_btn, theme, false),
      Button(std::to_string(static_cast<int>(std::round(zoom * 100.0F))) + "%")
          .OnClick([controller] { controller.ResetZoom(); }).With(Enabled(controller.HasDocument()))));
  bar_items.push_back(ProvideEnvironment(QuietOfficeBarButton(base_btn, theme, false),
      Button("+").OnClick([controller] { controller.ZoomIn(); }).With(Enabled(controller.HasDocument()))));
  const bool can_edit = allow_edit && editable.Get() && !saving.Get();
  if (allow_edit) {
    bar_items.push_back(ProvideEnvironment(QuietOfficeBarButton(base_btn, theme, editable.Get()),
        Button(editable.Get() ? ::app::strings::ui_office_edit_mode : ::app::strings::ui_office_readonly_mode)
            .OnClick([editable] { editable = !editable.Get(); })
            .With(Enabled(controller.HasDocument() && !saving.Get())).Key("workbench-office-edit-toggle")));
  }
  if (allow_edit && dirty) {
    bar_items.push_back(ProvideEnvironment(PreviewPrimaryButton(base_btn, colors),
        Button(::app::strings::ui_save).OnClick(save_in_place)
            .With(Enabled(!saving.Get())).Key("workbench-office-save")));
  }
  if (picker && picker->CanSaveFiles()) {
    bar_items.push_back(ProvideEnvironment(QuietOfficeBarButton(base_btn, theme, false),
        Button(::app::strings::ui_office_save_as).OnClick(save_as)
            .With(Enabled(controller.HasDocument() && !saving.Get())).Key("workbench-office-save-as")));
  }

  std::vector<View> column;
  column.push_back(Row(std::move(bar_items))
      .With(Spacing(4.0F), Padding(EdgeInsets::Symmetric(10.0F, 5.0F)), CrossAlign(CrossAxisAlignment::Center)));
  column.push_back(ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()));

  if (show_search.Get() && controller.HasDocument()) {
    column.push_back(can_edit ? office::OfficeSearchBar(controller).Key("workbench-office-search-bar")
                              : OfficeFindBar(controller).Key("workbench-office-search-bar"));
    column.push_back(ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()));
  }

  if (loading.Get()) {
    column.push_back(Text(::app::strings::ui_workbench_loading, TextRole::Label)
        .Style({Font::System(12.5F), colors.on_surface_variant})
        .With(Grow(), Align(HorizontalAlignment::Center, VerticalAlignment::Center)));
  } else if (!error->empty()) {
    column.push_back(Text(error.Get(), TextRole::Label)
        .Style({Font::System(12.5F), colors.error}).With(Padding(16.0F)));
  } else if (controller.HasDocument()) {
    office::OfficeViewOptions opts{};
    opts.word.editable = can_edit;
    opts.word.show_ruler = false;
    opts.spreadsheet.editable = can_edit;
    opts.presentation.editable = can_edit;
    opts.presentation.show_thumbnails = true;
    opts.presentation.show_notes = true;
    column.push_back(Stack{office::OfficeView(controller, opts)}.With(Grow()).Key("workbench-office-canvas"));
    column.push_back(office::OfficeStatusBar(controller).Key("workbench-office-status"));
  } else {
    column.push_back(Spacer().With(Grow()));
  }

  return Column(std::move(column))
      .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([allow_edit, save_in_place, show_search, controller](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down || !ev.modifiers.control || ev.modifiers.alt) return false;
        if (ev.key == Key::S && allow_edit && controller.IsDirty()) { save_in_place(); return true; }
        if (ev.key == Key::F && controller.HasDocument()) { show_search = !show_search.Get(); return true; }
        return false;
      })
      .Key("workbench-office-preview");
#else
  (void)allow_edit;
  std::vector<View> fallback{
      Text(display_name.empty() ? File(path).Name() : display_name, TextRole::Title)
          .Style({Font::System(15.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
      Text(::app::strings::ui_office_unavailable, TextRole::Label)
          .Style({Font::System(12.5F), colors.on_surface_variant}),
  };
  if (CanOpenLocalPages()) {
    fallback.push_back(ProvideEnvironment(PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors),
        Button(::app::strings::ui_workbench_open_external).OnClick([path] { OpenLocalPage(File(path)); })));
  }
  return Column(std::move(fallback))
      .With(Grow(), Spacing(10.0F), Padding(24.0F), Align(HorizontalAlignment::Center, VerticalAlignment::Center))
      .Key("workbench-office-preview");
#endif
}

struct OfficeArtifactMeta {
  std::string format;
  std::string title;
  std::string summary;
  std::string filename;

  bool operator==(const OfficeArtifactMeta&) const = default;
};

struct StoredOfficeArtifact {
  File file;
  Json metadata;
};

kit::Async<StoredOfficeArtifact> ReadStoredOfficeArtifact(File directory, std::string handle) {
  const auto meta_file = OfficeMetaFile(directory, handle);
  if (!meta_file) co_return Fail<StoredOfficeArtifact>(kit::ErrorCode::NotFound, "Invalid Office artifact handle.");
  auto raw = co_await meta_file->ReadStringAsync();
  if (!raw.Succeeded()) co_return Fail<StoredOfficeArtifact>(kit::ErrorCode::NotFound, "Office artifact metadata is unavailable.");
  auto data = Json::parse(raw.Value(), nullptr, false);
  if (data.is_object()) {
    const auto format = data.find("format");
    if (format != data.end() && (*format == "docx" || *format == "xlsx")) {
      for (const auto* field : {"title", "summary", "filename"}) {
        const auto value = data.find(field);
        if (value != data.end() && !value->is_string()) {
          co_return Fail<StoredOfficeArtifact>(kit::ErrorCode::PersistenceFailure, "Corrupted Office artifact metadata.");
        }
      }
      auto file = directory.Child(handle + "." + format->get<std::string>());
      data["file"] = file.Path();
      co_return kit::AgentResult<StoredOfficeArtifact>::Success({std::move(file), std::move(data)});
    }
  }
  co_return Fail<StoredOfficeArtifact>(kit::ErrorCode::PersistenceFailure, "Corrupted Office artifact metadata.");
}

Task<kit::AgentResult<File>> StageOfficeArtifactCopy(std::shared_ptr<kit::AgentRuntime> runtime, kit::ArtifactRef artifact,
    File stage, std::string filename) {
  auto opened = co_await runtime->Artifacts().OpenAsync(std::move(artifact));
  if (!opened.Succeeded()) co_return kit::AgentResult<File>::Failure(opened.Error());
  if (!co_await stage.CreateDirectoriesAsync()) {
    co_return Fail<File>(kit::ErrorCode::ProviderFailure, "Could not create the Office copy directory.");
  }
  const auto destination = stage.Child(filename);
  if (auto output = co_await destination.OpenWriteAsync(); output.Succeeded()) {
    auto input = std::move(opened).Value();
    auto copied = co_await input.CopyToAsync(output.Value(), 64 * 1024);
    auto closed = co_await output.Value().CloseAsync();
    if (copied.Succeeded() && closed.Succeeded()) co_return kit::AgentResult<File>::Success(destination);
  }
  static_cast<void>(co_await destination.DeleteAsync());
  static_cast<void>(co_await stage.DeleteAsync());
  co_return Fail<File>(kit::ErrorCode::ProviderFailure, "Could not copy the Office document.");
}

[[huxerui::composable]]
View OfficeArtifactInlineCard(kit::ArtifactRef artifact, std::shared_ptr<kit::AgentRuntime> runtime,
                              kit::Revision access_revision, std::function<void()> open_review) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto tasks = UseTaskScope();
  const auto picker = UseOptionalPreviewFilePicker();
  const auto workbench = UseEnvironment<WorkbenchHost>();
  const auto temporary = UseEnvironment<PreviewWindowServices>().temporary_directory;
  const auto meta = UseState(std::optional<OfficeArtifactMeta>{});
  const auto error = UseState(std::string{});
  const auto busy = UseState(false);
  const auto document_label = UseString(::app::strings::ui_office_document);
  const auto unavailable = UseString(::app::strings::ui_office_preview_missing);

  Lifecycle([artifact, runtime, tasks, meta, error, document_label, unavailable]() -> std::function<void()> {
    meta = std::nullopt;
    error = std::string{};
    auto task = tasks.Launch([artifact, runtime, meta, error, document_label, unavailable]() -> Task<void> {
      auto preview = co_await runtime->Artifacts().PreviewAsync(artifact);
      if (!preview.Succeeded() || !preview.Value().structured) {
        error = preview.Succeeded() ? unavailable : preview.Error().message;
        co_return;
      }
      const auto data = EncodeJson(*preview.Value().structured);
      meta = OfficeArtifactMeta{
          .format = data.value("format", std::string("docx")),
          .title = data.value("title", document_label),
          .summary = data.value("summary", std::string{}),
          .filename = data.value("filename", std::string("document.docx")),
      };
    });
    return [task] { task.Cancel(); };
  }, artifact, access_revision);

  const auto current = meta.Get();
  const bool is_excel = current && current->format == "xlsx";
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const Color badge_bg = is_excel
      ? (dark ? Color::Rgb(24, 78, 48) : Color::Rgb(220, 246, 232))
      : (dark ? Color::Rgb(30, 62, 108) : Color::Rgb(224, 236, 255));
  const Color badge_fg = is_excel
      ? (dark ? Color::Rgb(138, 224, 174) : Color::Rgb(18, 114, 58))
      : (dark ? Color::Rgb(152, 194, 255) : Color::Rgb(32, 84, 172));

  const auto secondary = PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors);
  std::vector<View> actions;
  const auto make_copy = [tasks, runtime, artifact, temporary, picker, open_file = workbench.open_file,
                          error, busy, document_label](OfficeArtifactMeta document, bool edit) {
    if (!temporary || busy.Get()) return;
    busy = true;
    error = std::string{};
    tasks.Launch([runtime, artifact, temporary, picker, open_file, error, busy, document_label,
                  document = std::move(document), edit]() -> Task<void> {
      const auto stage = temporary->Child("office-copies").Child(kit::NewCommandId().value);
      const auto name = SanitizeFilename(document.filename, "document", "." + document.format);
      auto copied = co_await StageOfficeArtifactCopy(runtime, artifact, stage, name);
      if (copied.Succeeded()) {
        auto file = std::move(copied).Value();
        if (edit) {
          (*open_file)(file.Path());
        } else {
          static_cast<void>(co_await picker->SaveFileAsync(file, {
              .suggested_name = name,
              .filter = {.name = document_label, .extensions = {document.format}},
          }));
          static_cast<void>(co_await file.DeleteAsync());
          static_cast<void>(co_await stage.DeleteAsync());
        }
      } else {
        error = copied.Error().message;
      }
      busy = false;
    });
  };
  if (current && temporary && workbench.open_file) {
    actions.push_back(ProvideEnvironment(PreviewPrimaryButton(UseEnvironment<ButtonStyle>(), colors),
        Button(::app::strings::ui_office_open_workbench)
            .OnClick([make_copy, document = *current] { make_copy(document, true); })
            .With(Enabled(!busy.Get())).Key("office-artifact-open-workbench")));
  }
  if (current && temporary && picker && picker->CanSaveFiles()) {
    actions.push_back(ProvideEnvironment(secondary,
        Button(::app::strings::ui_office_export_file)
            .OnClick([make_copy, document = *current] { make_copy(document, false); })
            .With(Enabled(!busy.Get())).Key("office-artifact-export")));
  }

  std::vector<View> card_rows{
      Row{
          Text(is_excel ? "XLSX" : "DOCX", TextRole::Label)
              .Style({Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold), badge_fg})
              .With(Padding(EdgeInsets::Symmetric(7.0F, 2.5F)), CornerRadius(5.0F), Background(badge_bg)),
          Column{
              Text(current ? current->title : document_label)
                  .Style({Font::System(14.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                  .LineLimit(1).Overflow(TextOverflow::Ellipsis),
              Text(!error->empty() ? error.Get() : (current ? current->summary : std::string{}), TextRole::Label)
                  .Style({Font::System(12.0F), !error->empty() ? colors.error : colors.on_surface_variant})
                  .LineLimit(2).Overflow(TextOverflow::Ellipsis),
          }.With(Spacing(2.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
      }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
  };
  if (!actions.empty()) {
    card_rows.push_back(Row(std::move(actions)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
  }

  auto card = Column(std::move(card_rows))
      .With(Spacing(10.0F), Padding(EdgeInsets::Symmetric(14.0F, 12.0F)),
          CornerRadius(12.0F), Background(colors.surface_container),
          Border{PreviewHairline(colors), 1.0F}, CrossAlign(CrossAxisAlignment::Stretch));
  if (open_review) {
    card = std::move(card).OnClick(std::move(open_review))
        .With(PointerCursor(PointerCursorKind::Hand), PreviewRowIndication(theme, 12.0F));
  }
  return std::move(card).Key("office-artifact-inline/" + artifact.id.value);
}

} // namespace

OfficeFileKind DetectOfficeKind(std::string_view file_name, const std::optional<std::string>& content_type) {
  const auto ext = LowerExtension(file_name);
  if (ext == "docx") return OfficeFileKind::Word;
  if (ext == "xlsx") return OfficeFileKind::Spreadsheet;
  if (ext == "pptx") return OfficeFileKind::Presentation;
  if (content_type) {
    const auto mime = LowerAscii(*content_type);
    if (mime == OfficeWordArtifactType) return OfficeFileKind::Word;
    if (mime == OfficeExcelArtifactType) return OfficeFileKind::Spreadsheet;
    if (mime == OfficePptArtifactType) return OfficeFileKind::Presentation;
  }
  return OfficeFileKind::Unknown;
}

bool IsOfficeFile(std::string_view file_name, const std::optional<std::string>& content_type) {
  return DetectOfficeKind(file_name, content_type) != OfficeFileKind::Unknown;
}

bool IsOfficeDocumentArtifact(const kit::ArtifactRef& artifact) {
  return artifact.id.value.starts_with(OfficeArtifactPrefix);
}

kit::AgentResult<ExtractedOffice> ExtractOfficeDocument(
    std::string_view file_name,
    const Bytes& raw_bytes,
    std::size_t max_output_bytes) {
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
  if (raw_bytes.empty()) {
    return Fail<ExtractedOffice>(kit::ErrorCode::InvalidArgument, "The Office document is empty.");
  }
  auto pkg = office::OfficePackage::Open(std::span<const std::byte>(raw_bytes));
  if (!pkg.Succeeded()) {
    return Fail<ExtractedOffice>(kit::ErrorCode::ProviderFailure,
        "Could not open Office document '" + std::string(file_name) + "': " + pkg.Error().message);
  }
  return ExtractFromPackage(pkg.Value(), max_output_bytes);
#else
  (void)file_name;
  (void)raw_bytes;
  (void)max_output_bytes;
  return Fail<ExtractedOffice>(kit::ErrorCode::Unsupported, "Lib-Office is not enabled in this build.");
#endif
}

kit::AgentResult<ExtractedOffice> ExtractOfficeFileMarkdown(
    const std::filesystem::path& path,
    std::size_t max_output_bytes) {
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
  const auto u8 = path.u8string();
  const File file(std::string(reinterpret_cast<const char*>(u8.data()), u8.size()));
  auto pkg = office::OfficePackage::Open(file);
  if (!pkg.Succeeded()) {
    return Fail<ExtractedOffice>(kit::ErrorCode::ProviderFailure,
        "Could not open Office file: " + pkg.Error().message);
  }
  return ExtractFromPackage(pkg.Value(), max_output_bytes);
#else
  (void)path;
  (void)max_output_bytes;
  return Fail<ExtractedOffice>(kit::ErrorCode::Unsupported, "Lib-Office is not enabled in this build.");
#endif
}

kit::AgentResult<Bytes> BuildWordDocumentBytes(
    const kit::JsonValue& arguments,
    std::string* out_title,
    std::string* out_summary) {
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
  const auto data = EncodeJson(arguments);
  if (!data.is_object()) {
    return Fail<Bytes>(kit::ErrorCode::InvalidArgument, "Expected a JSON object for create_word_document.");
  }
  const std::string title = data.value("title", std::string{});
  if (title.empty()) {
    return Fail<Bytes>(kit::ErrorCode::InvalidArgument, "Provide a non-empty document title.");
  }
  auto doc = office::OfficeDocument::CreateWord(title);
  doc.Metadata().title = title;
  doc.Metadata().creator = "GanWork";
  auto& word = *doc.AsWord();

  if (const auto sub = data.find("subtitle"); sub != data.end() && sub->is_string() && !sub->get_ref<const std::string&>().empty()) {
    word.blocks.push_back(office::DocumentBlock{
        .kind = office::BlockKind::Paragraph,
        .paragraph = office::OfficeParagraph{
            .runs = {office::OfficeRun{.text = sub->get<std::string>(), .italic = true, .color_rgb = "57606A"}},
        },
    });
  }

  std::size_t section_count = 0;
  std::size_t table_count = 0;
  if (const auto sections = data.find("sections"); sections != data.end() && sections->is_array()) {
    for (const auto& sec : *sections) {
      if (!sec.is_object()) continue;
      ++section_count;
      if (const auto h = sec.find("heading"); h != sec.end() && h->is_string() && !h->get_ref<const std::string&>().empty()) {
        const std::uint32_t level = static_cast<std::uint32_t>(std::clamp(sec.value("level", 2), 1, 4));
        doc.AppendParagraph(h->get<std::string>(), level);
      }
      if (const auto paras = sec.find("paragraphs"); paras != sec.end() && paras->is_array()) {
        for (const auto& p : *paras) {
          if (p.is_string() && !p.get_ref<const std::string&>().empty()) {
            doc.AppendParagraph(p.get<std::string>(), 0);
          }
        }
      }
      if (const auto bullets = sec.find("bullets"); bullets != sec.end() && bullets->is_array()) {
        for (const auto& b : *bullets) {
          if (b.is_string() && !b.get_ref<const std::string&>().empty()) {
            word.blocks.push_back(office::DocumentBlock{
                .kind = office::BlockKind::Paragraph,
                .paragraph = office::OfficeParagraph{
                    .runs = {office::OfficeRun{.text = b.get<std::string>()}},
                    .list = office::ListInfo{.is_ordered = false, .level = 0, .marker = "-"},
                },
            });
          }
        }
      }
      if (const auto tbl = sec.find("table"); tbl != sec.end() && tbl->is_object()) {
        auto built = BuildWordTableFromJson(*tbl);
        if (!built.rows.empty()) {
          ++table_count;
          word.blocks.push_back(office::DocumentBlock{
              .kind = office::BlockKind::Table,
              .table = std::move(built),
          });
        }
      }
    }
  }

  auto bytes_res = doc.SaveToBytes();
  if (!bytes_res.Succeeded()) {
    return Fail<Bytes>(kit::ErrorCode::ProviderFailure, "Failed to serialize DOCX: " + bytes_res.Error().message);
  }
  if (out_title) *out_title = title;
  if (out_summary) {
    *out_summary = "DOCX \xc2\xb7 " + std::to_string(section_count) + " sections" +
        (table_count > 0 ? (", " + std::to_string(table_count) + " tables") : "") +
        " \xc2\xb7 " + FormatByteSize(bytes_res.Value().size());
  }
  return kit::AgentResult<Bytes>::Success(std::move(bytes_res).Value());
#else
  (void)arguments;
  (void)out_title;
  (void)out_summary;
  return Fail<Bytes>(kit::ErrorCode::Unsupported, "Lib-Office is not enabled in this build.");
#endif
}

kit::AgentResult<Bytes> BuildExcelWorkbookBytes(
    const kit::JsonValue& arguments,
    std::string* out_title,
    std::string* out_summary) {
#if defined(AGENTKIT_PREVIEW_HAS_OFFICE)
  const auto data = EncodeJson(arguments);
  if (!data.is_object()) {
    return Fail<Bytes>(kit::ErrorCode::InvalidArgument, "Expected a JSON object for create_excel_workbook.");
  }
  const std::string title = data.value("title", std::string{});
  if (title.empty()) {
    return Fail<Bytes>(kit::ErrorCode::InvalidArgument, "Provide a non-empty workbook title.");
  }
  const auto sheets_it = data.find("sheets");
  if (sheets_it == data.end() || !sheets_it->is_array() || sheets_it->empty()) {
    return Fail<Bytes>(kit::ErrorCode::InvalidArgument, "Provide at least one worksheet.");
  }

  auto doc = office::OfficeDocument::CreateWorkbook(title);
  doc.Metadata().title = title;
  doc.Metadata().creator = "GanWork";

  std::size_t sheet_count = 0;
  std::size_t total_rows = 0;
  for (const auto& sh : *sheets_it) {
    if (!sh.is_object()) continue;
    std::string name = sh.value("name", std::string{});
    if (name.empty()) name = "Sheet" + std::to_string(sheet_count + 1);
    std::size_t utf16_units = 0;
    for (std::size_t byte = 0; byte < name.size(); ++byte) {
      const auto lead = static_cast<unsigned char>(name[byte]);
      if ((lead & 0xc0) == 0x80) continue;
      utf16_units += lead >= 0xf0 ? 2 : 1;
      if (utf16_units > 31) {
        name.resize(byte);
        break;
      }
    }

    std::size_t sheet_idx = 0;
    if (sheet_count == 0) {
      doc.RenameWorksheet(0, name);
    } else {
      const auto added = doc.AddWorksheet(name);
      if (!added) {
        return Fail<Bytes>(kit::ErrorCode::ProviderFailure, "Could not add worksheet: " + name);
      }
      sheet_idx = *added;
    }
    ++sheet_count;

    std::uint32_t row_idx = 1;
    if (const auto headers = sh.find("headers"); headers != sh.end() && headers->is_array() && !headers->empty()) {
      std::uint32_t col_idx = 1;
      for (const auto& cell : *headers) {
        const std::string text = cell.is_string() ? cell.get<std::string>() : cell.dump();
        doc.SetCellInput(sheet_idx, row_idx, col_idx, text);
        ++col_idx;
      }
      ++row_idx;
      ++total_rows;
    }
    if (const auto rows = sh.find("rows"); rows != sh.end() && rows->is_array()) {
      for (const auto& r : *rows) {
        if (!r.is_array()) continue;
        std::uint32_t col_idx = 1;
        for (const auto& cell : r) {
          if (cell.is_string()) {
            doc.SetCellInput(sheet_idx, row_idx, col_idx, cell.get_ref<const std::string&>());
          } else if (cell.is_boolean()) {
            doc.SetCellInput(sheet_idx, row_idx, col_idx, cell.get<bool>() ? "TRUE" : "FALSE");
          } else if (cell.is_number()) {
            doc.SetCellInput(sheet_idx, row_idx, col_idx, cell.dump());
          }
          ++col_idx;
        }
        ++row_idx;
        ++total_rows;
      }
    }
  }

  auto bytes_res = doc.SaveToBytes();
  if (!bytes_res.Succeeded()) {
    return Fail<Bytes>(kit::ErrorCode::ProviderFailure, "Failed to serialize XLSX: " + bytes_res.Error().message);
  }
  if (out_title) *out_title = title;
  if (out_summary) {
    *out_summary = "XLSX \xc2\xb7 " + std::to_string(sheet_count) + (sheet_count == 1 ? " sheet" : " sheets") +
        ", " + std::to_string(total_rows) + " rows \xc2\xb7 " + FormatByteSize(bytes_res.Value().size());
  }
  return kit::AgentResult<Bytes>::Success(std::move(bytes_res).Value());
#else
  (void)arguments;
  (void)out_title;
  (void)out_summary;
  return Fail<Bytes>(kit::ErrorCode::Unsupported, "Lib-Office is not enabled in this build.");
#endif
}

kit::ArtifactStore WithOfficeDocumentArtifacts(kit::ArtifactStore base, File directory) {
  base.preview = [fallback = std::move(base.preview), directory](
      kit::ArtifactResolveRequest request) -> kit::Async<kit::ArtifactPreview> {
    if (!IsOfficeDocumentArtifact(request.artifact)) {
      if (fallback) co_return co_await fallback(std::move(request));
      co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "Artifact preview is unavailable.");
    }
    auto stored = co_await ReadStoredOfficeArtifact(directory, std::move(request.storage_handle));
    if (!stored.Succeeded()) co_return kit::AgentResult<kit::ArtifactPreview>::Failure(stored.Error());
    const auto& parsed = stored.Value().metadata;
    co_return kit::AgentResult<kit::ArtifactPreview>::Success(kit::ArtifactPreview{
        .artifact = request.artifact,
        .structured = DecodeJson(parsed),
        .summary = parsed.value("summary", parsed.value("title", std::string{})),
    });
  };
  base.open = [fallback = std::move(base.open), directory](
      kit::ArtifactResolveRequest request) -> kit::Async<AsyncInputStream> {
    if (!IsOfficeDocumentArtifact(request.artifact)) {
      if (fallback) co_return co_await fallback(std::move(request));
      co_return Fail<AsyncInputStream>(kit::ErrorCode::NotFound, "Artifact content is unavailable.");
    }
    auto stored = co_await ReadStoredOfficeArtifact(directory, std::move(request.storage_handle));
    if (!stored.Succeeded()) co_return kit::AgentResult<AsyncInputStream>::Failure(stored.Error());
    auto stream = co_await stored.Value().file.OpenReadAsync();
    if (!stream.Succeeded()) {
      co_return Fail<AsyncInputStream>(kit::ErrorCode::NotFound, "Could not open Office artifact file.");
    }
    co_return kit::AgentResult<AsyncInputStream>::Success(std::move(stream).Value());
  };
  return base;
}

kit::AgentResult<void> RegisterOfficeDocumentTools(
    const std::shared_ptr<kit::AgentRuntime>& runtime,
    File directory) {
  auto word_res = runtime->RegisterTool({
      .id = CreateWordDocument,
      .version = 1,
      .description = "Create a real editable Microsoft Word (.docx) document with structured headings, "
                     "paragraphs, bullet lists, and tables, saved and published as an interactive artifact card.",
      .input_schema = CreateWordSchema(),
      .effect = kit::ToolEffect::StageArtifact,
      .prepare = [](kit::ToolPrepareContext, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        const auto data = EncodeJson(request.arguments);
        const std::string title = data.is_object() ? data.value("title", std::string{}) : std::string{};
        if (title.empty()) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Provide a non-empty Word document title.");
        }
        co_return kit::AgentResult<kit::PreparedChange>::Success(kit::PreparedChange{
            .preview = {.title = "Create Word document", .summary = title},
            .execution_data = request.arguments,
        });
      },
      .execute = [directory](kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        auto built = co_await RunWorker([args = call.change.execution_data]() {
          struct Built {
            kit::AgentResult<Bytes> bytes;
            std::string title;
            std::string summary;
          };
          Built out{.bytes = Fail<Bytes>(kit::ErrorCode::ProviderFailure, "Unset")};
          out.bytes = BuildWordDocumentBytes(args, &out.title, &out.summary);
          return out;
        });
        if (!built.bytes.Succeeded()) {
          co_return kit::AgentResult<kit::ToolExecutionResult>::Failure(built.bytes.Error());
        }
        const auto data = EncodeJson(call.change.execution_data);
        const std::string filename = SanitizeFilename(data.value("filename", built.title), "document", ".docx");
        const std::string handle = context.CallId().value;
        const auto meta_file = OfficeMetaFile(directory, handle);
        const auto bin_file = OfficeBinaryFile(directory, handle, ".docx");
        if (!meta_file || !bin_file || !co_await directory.CreateDirectoriesAsync()) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure, "Could not access Office artifact directory.");
        }
        const auto& bytes = built.bytes.Value();
        if (!co_await bin_file->WriteBytesAsync(bytes)) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure, "Could not save .docx file.");
        }
        const Json meta{
            {"kind", std::string(OfficeWordArtifactType)},
            {"format", "docx"},
            {"title", built.title},
            {"summary", built.summary},
            {"filename", filename},
        };
        if (!co_await meta_file->WriteStringAsync(meta.dump())) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure, "Could not save .docx metadata.");
        }
        const kit::ArtifactId artifact_id{std::string(OfficeArtifactPrefix) + handle};
        std::vector<kit::ArtifactDraft> drafts;
        drafts.push_back(kit::ArtifactDraft{
            .id = artifact_id,
            .type = std::string(OfficeWordArtifactType),
            .name = filename,
            .storage_handle = handle,
            .size_bytes = bytes.size(),
        });
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success(kit::ToolExecutionResult{
            .outcome = kit::ToolOutcome::Succeeded,
            .model_value = DecodeJson(Json{
                {"artifact_id", artifact_id.value},
                {"title", built.title},
                {"filename", filename},
                {"summary", built.summary},
            }),
            .new_artifacts = std::move(drafts),
        });
      },
  });
  if (!word_res.Succeeded()) return word_res;

  return runtime->RegisterTool({
      .id = CreateExcelWorkbook,
      .version = 1,
      .description = "Create a real editable Microsoft Excel (.xlsx) workbook with multiple worksheets, "
                     "headers, data rows, and live Excel formulas (such as =SUM(B2:B10)), saved and published as an interactive artifact card.",
      .input_schema = CreateExcelSchema(),
      .effect = kit::ToolEffect::StageArtifact,
      .prepare = [](kit::ToolPrepareContext, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        const auto data = EncodeJson(request.arguments);
        const std::string title = data.is_object() ? data.value("title", std::string{}) : std::string{};
        if (title.empty()) {
          co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Provide a non-empty Excel workbook title.");
        }
        co_return kit::AgentResult<kit::PreparedChange>::Success(kit::PreparedChange{
            .preview = {.title = "Create Excel workbook", .summary = title},
            .execution_data = request.arguments,
        });
      },
      .execute = [directory](kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        auto built = co_await RunWorker([args = call.change.execution_data]() {
          struct Built {
            kit::AgentResult<Bytes> bytes;
            std::string title;
            std::string summary;
          };
          Built out{.bytes = Fail<Bytes>(kit::ErrorCode::ProviderFailure, "Unset")};
          out.bytes = BuildExcelWorkbookBytes(args, &out.title, &out.summary);
          return out;
        });
        if (!built.bytes.Succeeded()) {
          co_return kit::AgentResult<kit::ToolExecutionResult>::Failure(built.bytes.Error());
        }
        const auto data = EncodeJson(call.change.execution_data);
        const std::string filename = SanitizeFilename(data.value("filename", built.title), "workbook", ".xlsx");
        const std::string handle = context.CallId().value;
        const auto meta_file = OfficeMetaFile(directory, handle);
        const auto bin_file = OfficeBinaryFile(directory, handle, ".xlsx");
        if (!meta_file || !bin_file || !co_await directory.CreateDirectoriesAsync()) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure, "Could not access Office artifact directory.");
        }
        const auto& bytes = built.bytes.Value();
        if (!co_await bin_file->WriteBytesAsync(bytes)) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure, "Could not save .xlsx file.");
        }
        const Json meta{
            {"kind", std::string(OfficeExcelArtifactType)},
            {"format", "xlsx"},
            {"title", built.title},
            {"summary", built.summary},
            {"filename", filename},
        };
        if (!co_await meta_file->WriteStringAsync(meta.dump())) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure, "Could not save .xlsx metadata.");
        }
        const kit::ArtifactId artifact_id{std::string(OfficeArtifactPrefix) + handle};
        std::vector<kit::ArtifactDraft> drafts;
        drafts.push_back(kit::ArtifactDraft{
            .id = artifact_id,
            .type = std::string(OfficeExcelArtifactType),
            .name = filename,
            .storage_handle = handle,
            .size_bytes = bytes.size(),
        });
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success(kit::ToolExecutionResult{
            .outcome = kit::ToolOutcome::Succeeded,
            .model_value = DecodeJson(Json{
                {"artifact_id", artifact_id.value},
                {"title", built.title},
                {"filename", filename},
                {"summary", built.summary},
            }),
            .new_artifacts = std::move(drafts),
        });
      },
  });
}

View RenderOfficeWorkbenchView(std::string path) {
  return OfficeWorkbenchPanelView(std::move(path), true, {});
}

View RenderOfficeArtifactInline(kit::ArtifactRef artifact, std::shared_ptr<kit::AgentRuntime> runtime,
                                kit::Revision access_revision, std::function<void()> open_review) {
  return OfficeArtifactInlineCard(std::move(artifact), std::move(runtime), access_revision, std::move(open_review));
}

View RenderOfficeArtifactReview(const kit::ArtifactPreview& preview) {
  if (!preview.structured) {
    return Text(::app::strings::ui_office_preview_missing);
  }
  const auto data = EncodeJson(*preview.structured);
  const std::string path = data.value("file", std::string{});
  if (path.empty()) {
    return Text(::app::strings::ui_office_preview_missing);
  }
  return OfficeWorkbenchPanelView(path, false, preview.name);
}

} // namespace agentkit_preview
