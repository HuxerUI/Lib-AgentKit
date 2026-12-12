#include "pdf_documents.h"

#include "preview_theme.h"

#include <app_resources.h>
#include <huxerui/huxerui.h>

#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
#include <huxerui/pdf.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <span>

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;

constexpr std::size_t max_visual_png_bytes = 3500 * 1024;

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::string LowerAscii(std::string_view text) {
  std::string out(text);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  return out;
}

std::string LowerExtension(std::string_view name) {
  const auto dot = name.find_last_of('.');
  if (dot == name.npos || dot + 1 >= name.size()) return {};
  return LowerAscii(name.substr(dot + 1));
}

std::string FormatSize(std::size_t bytes) {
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

std::string TrimWhitespace(std::string_view text) {
  std::size_t first = 0;
  while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
  std::size_t last = text.size();
  while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
  return std::string(text.substr(first, last - first));
}

std::string NormalizePageText(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  int consecutive_newlines = 0;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    char ch = raw[i];
    if (ch == '\r') {
      if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
      ch = '\n';
    }
    if (ch == '\0') continue;
    if (ch == '\n') {
      if (consecutive_newlines < 2) out.push_back('\n');
      ++consecutive_newlines;
    } else {
      out.push_back(ch);
      consecutive_newlines = 0;
    }
  }
  return TrimWhitespace(out);
}

void AppendBounded(std::string& dst, std::string_view chunk, std::size_t limit, bool& truncated) {
  if (truncated || chunk.empty()) return;
  if (dst.size() + chunk.size() <= limit) {
    dst.append(chunk);
    return;
  }
  const std::size_t room = limit > dst.size() ? limit - dst.size() : 0;
  std::size_t cut = room;
  while (cut > 0 && (static_cast<unsigned char>(chunk[cut]) & 0xC0) == 0x80) --cut;
  dst.append(chunk.substr(0, cut));
  truncated = true;
}

#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
Bytes TryRenderPagePng(const huxerui::pdf::PdfDocument& document, int page, int width) {
  try {
    huxerui::pdf::RenderOptions opts;
    opts.width = width;
    opts.background_rgb = 0xFFFFFF;
    const auto bitmap = document.Render(page, opts);
    return bitmap.ToPng();
  } catch (const std::exception&) {
    return {};
  }
}

huxerui::pdf::PageRotation NextRotation(huxerui::pdf::PageRotation current) {
  switch (current) {
  case huxerui::pdf::PageRotation::None: return huxerui::pdf::PageRotation::Clockwise90;
  case huxerui::pdf::PageRotation::Clockwise90: return huxerui::pdf::PageRotation::Clockwise180;
  case huxerui::pdf::PageRotation::Clockwise180: return huxerui::pdf::PageRotation::Clockwise270;
  case huxerui::pdf::PageRotation::Clockwise270: return huxerui::pdf::PageRotation::None;
  }
  return huxerui::pdf::PageRotation::None;
}

[[huxerui::composable]]
View PdfArtifactReviewView(kit::ArtifactRef artifact, File pdf_file) {
  constexpr std::array<float, 5> zoom_steps{0.75F, 1.0F, 1.25F, 1.5F, 2.0F};
  const auto page = UseState(0);
  const auto zoom_index = UseState(std::size_t{1});
  const auto rotation = UseState(huxerui::pdf::PageRotation::None);

  Lifecycle([page, zoom_index, rotation] {
    page = 0;
    zoom_index = std::size_t{1};
    rotation = huxerui::pdf::PageRotation::None;
  }, artifact, pdf_file.Path());

  const float zoom = zoom_steps[std::min(zoom_index.Get(), zoom_steps.size() - 1)];
  huxerui::pdf::PdfOptions options;
  options.page = page.Get();
  options.page_width = 720.0F;
  options.zoom = zoom;
  options.render_scale = 1.5F;
  options.rotation = rotation.Get();

  const auto session = huxerui::pdf::UsePdf(huxerui::pdf::PdfSource(pdf_file), options);
  const auto snapshot = session.Snapshot();
  const int page_count = snapshot.metadata ? snapshot.metadata->pages : 0;
  const int clamped_page = page_count > 0 ? std::clamp(page.Get(), 0, page_count - 1) : 0;

  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto secondary = PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors);

  const std::string title = snapshot.metadata && !snapshot.metadata->title.empty()
      ? snapshot.metadata->title
      : UseString(::app::strings::ui_pdf_review_title);
  const std::string page_label = page_count > 0
      ? (std::to_string(clamped_page + 1) + " / " + std::to_string(page_count))
      : std::string("...");
  const std::string zoom_label = std::to_string(static_cast<int>(zoom * 100.0F)) + "%";

  auto toolbar = Row{
      Text(title, TextRole::Title)
          .Style({Font::System(15.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
      ProvideEnvironment(secondary, Row{
          Button(::app::strings::ui_pdf_prev_page)
              .OnClick([page, clamped_page] { if (clamped_page > 0) page = clamped_page - 1; })
              .With(Enabled(clamped_page > 0)).Key("pdf-review-prev"),
          Text(page_label, TextRole::Label)
              .Style({Font::System(12.5F).WithWeight(FontWeight::Medium), colors.on_surface})
              .With(Padding(EdgeInsets::Symmetric(6.0F, 0.0F))),
          Button(::app::strings::ui_pdf_next_page)
              .OnClick([page, clamped_page, page_count] {
                if (clamped_page + 1 < page_count) page = clamped_page + 1;
              })
              .With(Enabled(clamped_page + 1 < page_count)).Key("pdf-review-next"),
          Button("-")
              .OnClick([zoom_index] { if (zoom_index.Get() > 0) zoom_index = zoom_index.Get() - 1; })
              .With(Enabled(zoom_index.Get() > 0)).Key("pdf-review-zoom-out"),
          Text(zoom_label, TextRole::Label)
              .Style({Font::System(12.5F), colors.on_surface_variant})
              .With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F))),
          Button("+")
              .OnClick([zoom_index, max_idx = zoom_steps.size() - 1] {
                if (zoom_index.Get() < max_idx) zoom_index = zoom_index.Get() + 1;
              })
              .With(Enabled(zoom_index.Get() + 1 < zoom_steps.size())).Key("pdf-review-zoom-in"),
          Button(::app::strings::ui_pdf_rotate)
              .OnClick([rotation] { rotation = NextRotation(rotation.Get()); })
              .Key("pdf-review-rotate"),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))),
  }.With(Spacing(10.0F), Padding(EdgeInsets::Symmetric(16.0F, 10.0F)),
      Background(colors.surface_container_low), CrossAlign(CrossAxisAlignment::Center));

  View body;
  if (snapshot.status == huxerui::pdf::PdfStatus::Failed && snapshot.error) {
    body = Column{
        Text(snapshot.error->message).With(Foreground(colors.error)),
    }.With(Padding(20.0F), Grow(), CrossAlign(CrossAxisAlignment::Center));
  } else if (snapshot.output) {
    const float display_w = std::max(240.0F, options.page_width * zoom);
    const double aspect = snapshot.output->size.width > 0.0 && snapshot.output->size.height > 0.0
        ? (rotation.Get() == huxerui::pdf::PageRotation::Clockwise90 ||
           rotation.Get() == huxerui::pdf::PageRotation::Clockwise270
               ? snapshot.output->size.width / snapshot.output->size.height
               : snapshot.output->size.height / snapshot.output->size.width)
        : 1.414;
    const float display_h = std::max(240.0F, static_cast<float>(display_w * aspect));
    auto page_card = Column{
        huxerui::pdf::PdfPage(session).With(Frame{.width = display_w, .height = display_h}),
    }.With(CornerRadius(6.0F), Border{colors.outline}, Background(Color::Rgb(255, 255, 255)));
    body = ScrollView(
        Column{std::move(page_card)}
            .With(Padding(EdgeInsets::Symmetric(20.0F, 20.0F)), CrossAlign(CrossAxisAlignment::Center)))
        .With(Grow(), ScrollBar(), Background(colors.surface_container))
        .Key("pdf-review-scroll");
  } else {
    body = Column{
        Text(::app::strings::ui_pdf_loading, TextRole::Label).With(Foreground(colors.on_surface_variant)),
    }.With(Padding(24.0F), Grow(), CrossAlign(CrossAxisAlignment::Center));
  }

  return Column{
      std::move(toolbar),
      ProvideEnvironment(DividerStyle{colors.outline}, Divider()),
      std::move(body),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))
      .Key("pdf-review-" + artifact.id.value + "/" + std::to_string(artifact.version));
}
#endif

} // namespace

bool IsPdfFile(std::string_view file_name, const std::optional<std::string>& content_type) {
  if (LowerExtension(file_name) == "pdf") return true;
  if (content_type) {
    const auto mime = LowerAscii(*content_type);
    if (mime == "application/pdf") return true;
  }
  return false;
}

Bytes RenderPdfThumbnailPng(const Bytes& raw_bytes, int width) {
  if (raw_bytes.empty() || width <= 0) return {};
#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
  try {
    huxerui::pdf::OpenOptions options;
    options.max_bytes = std::max<std::size_t>(raw_bytes.size(), 1);
    auto document = huxerui::pdf::PdfDocument::FromBytes(
        std::span<const std::byte>(raw_bytes.data(), raw_bytes.size()), options);
    if (document.PageCount() <= 0) return {};
    return TryRenderPagePng(document, 0, std::clamp(width, 64, 1024));
  } catch (const std::exception&) {
    return {};
  }
#else
  static_cast<void>(raw_bytes);
  static_cast<void>(width);
  return {};
#endif
}

kit::AgentResult<ExtractedPdf> ExtractPdfDocument(std::string_view, const Bytes& raw_bytes,
    std::size_t max_output_bytes, bool allow_visual_fallback) {
  if (raw_bytes.empty()) {
    return Fail<ExtractedPdf>(kit::ErrorCode::InvalidArgument, "The selected PDF file is empty.");
  }
#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
  try {
    huxerui::pdf::OpenOptions options;
    options.max_bytes = std::max<std::size_t>(raw_bytes.size(), 1);
    auto document = huxerui::pdf::PdfDocument::FromBytes(
        std::span<const std::byte>(raw_bytes.data(), raw_bytes.size()), options);
    const int page_count = document.PageCount();
    if (page_count <= 0) {
      return Fail<ExtractedPdf>(kit::ErrorCode::InvalidArgument, "This PDF document has no pages.");
    }

    Bytes thumb_png = TryRenderPagePng(document, 0, 240);

    std::string out;
    bool truncated = false;
    const auto title = TrimWhitespace(document.Metadata("Title"));
    const auto author = TrimWhitespace(document.Metadata("Author"));
    if (!title.empty()) {
      AppendBounded(out, "# " + title + "\n\n", max_output_bytes, truncated);
    }
    if (!author.empty()) {
      AppendBounded(out, "_Author: " + author + "_\n\n", max_output_bytes, truncated);
    }

    int pages_with_text = 0;
    for (int page = 0; page < page_count && !truncated; ++page) {
      const auto text = NormalizePageText(document.Text(page));
      if (text.empty()) continue;
      ++pages_with_text;
      if (page_count > 1) {
        AppendBounded(out, "## Page " + std::to_string(page + 1) + "\n\n", max_output_bytes, truncated);
      }
      AppendBounded(out, text + "\n\n", max_output_bytes, truncated);
    }

    if (pages_with_text == 0) {
      if (allow_visual_fallback) {
        Bytes visual_png;
        for (int target_width : {1024, 768, 576}) {
          visual_png = TryRenderPagePng(document, 0, target_width);
          if (!visual_png.empty() && visual_png.size() <= max_visual_png_bytes) break;
        }
        if (!visual_png.empty() && visual_png.size() <= max_visual_png_bytes) {
          std::string detail = "PDF scan \xC2\xB7 visual \xC2\xB7 page 1/" + std::to_string(page_count) +
              " \xC2\xB7 " + FormatSize(visual_png.size());
          return kit::AgentResult<ExtractedPdf>::Success(ExtractedPdf{
              .markdown = {},
              .summary_detail = std::move(detail),
              .page_count = page_count,
              .truncated = page_count > 1,
              .visual_fallback = true,
              .visual_fallback_png = std::move(visual_png),
              .thumbnail_png = std::move(thumb_png),
          });
        }
      }
      return Fail<ExtractedPdf>(kit::ErrorCode::InvalidArgument,
          "This PDF contains no extractable text (it may be a scanned image PDF). Switch to a vision-capable model to inspect it visually.");
    }

    out = TrimWhitespace(out);
    if (truncated) out += "\n\n[Truncated to fit context budget]";

    std::string detail = "PDF \xC2\xB7 " + std::to_string(page_count) +
        (page_count == 1 ? " page \xC2\xB7 " : " pages \xC2\xB7 ") + FormatSize(raw_bytes.size());
    return kit::AgentResult<ExtractedPdf>::Success(ExtractedPdf{
        .markdown = std::move(out),
        .summary_detail = std::move(detail),
        .page_count = page_count,
        .truncated = truncated,
        .visual_fallback = false,
        .visual_fallback_png = {},
        .thumbnail_png = std::move(thumb_png),
    });
  } catch (const huxerui::pdf::PdfException& error) {
    if (error.Code() == huxerui::pdf::PdfErrorCode::Password) {
      return Fail<ExtractedPdf>(kit::ErrorCode::InvalidArgument,
          "This PDF is password-protected and cannot be extracted.");
    }
    return Fail<ExtractedPdf>(kit::ErrorCode::InvalidArgument,
        std::string("Could not read PDF document: ") + error.what());
  } catch (const std::exception& error) {
    return Fail<ExtractedPdf>(kit::ErrorCode::InvalidArgument,
        std::string("Could not read PDF document: ") + error.what());
  }
#else
  static_cast<void>(max_output_bytes);
  static_cast<void>(allow_visual_fallback);
  return Fail<ExtractedPdf>(kit::ErrorCode::Unsupported,
      "PDF extraction requires HuxerUI::PDF, which is not enabled in this build.");
#endif
}

View RenderPdfArtifactReview(kit::ArtifactRef artifact, File pdf_file) {
#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
  return PdfArtifactReviewView(std::move(artifact), std::move(pdf_file));
#else
  static_cast<void>(artifact);
  static_cast<void>(pdf_file);
  return Text(::app::strings::ui_pdf_unavailable);
#endif
}

} // namespace agentkit_preview
