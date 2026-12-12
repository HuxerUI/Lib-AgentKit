#include "presentation_export.h"

#include "presentation_tools.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

Color SlideRgb(unsigned rgb) {
  return Color::Rgb((rgb >> 16) & 255U, (rgb >> 8) & 255U, rgb & 255U);
}

bool IsAsciiOnly(std::string_view text) {
  for (unsigned char ch : text) {
    if (ch < 0x20 || ch > 0x7E) return false;
  }
  return true;
}

std::string EncodePdfString(std::string_view text) {
  if (IsAsciiOnly(text)) {
    std::string out = "(";
    for (char ch : text) {
      if (ch == '(' || ch == ')' || ch == '\\') out.push_back('\\');
      out.push_back(ch);
    }
    out.push_back(')');
    return out;
  }
  // Encode non-ASCII UTF-8 strings as UTF-16BE hex with BOM per PDF 1.4 section 3.8.1.
  std::string hex = "<FEFF";
  auto append_u16 = [&](std::uint16_t unit) {
    char buf[5]{};
    std::snprintf(buf, sizeof(buf), "%04X", unit);
    hex.append(buf, 4);
  };
  std::size_t i = 0;
  while (i < text.size()) {
    const auto c = static_cast<unsigned char>(text[i]);
    std::uint32_t cp = 0;
    std::size_t len = 1;
    if (c < 0x80) {
      cp = c;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < text.size()) {
      cp = ((c & 0x1FU) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3FU);
      len = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < text.size()) {
      cp = ((c & 0x0FU) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3FU) << 6) |
          (static_cast<unsigned char>(text[i + 2]) & 0x3FU);
      len = 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < text.size()) {
      cp = ((c & 0x07U) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3FU) << 12) |
          ((static_cast<unsigned char>(text[i + 2]) & 0x3FU) << 6) |
          (static_cast<unsigned char>(text[i + 3]) & 0x3FU);
      len = 4;
    } else {
      cp = 0xFFFD;
    }
    i += len;
    if (cp <= 0xFFFF) {
      append_u16(static_cast<std::uint16_t>(cp));
    } else if (cp <= 0x10FFFF) {
      cp -= 0x10000;
      append_u16(static_cast<std::uint16_t>(0xD800 + (cp >> 10)));
      append_u16(static_cast<std::uint16_t>(0xDC00 + (cp & 0x3FF)));
    }
  }
  hex.push_back('>');
  return hex;
}

std::string ZeroPadSlideNumber(std::size_t one_based, std::size_t total) {
  const int width = total >= 100 ? 3 : 2;
  char buf[16]{};
  std::snprintf(buf, sizeof(buf), "%0*zu", width, one_based);
  return buf;
}

kit::Async<Bitmap> RenderSlideBitmapAsync(
    const ApplicationHandle& application,
    const ThemeSpec& theme,
    const std::shared_ptr<kit::AgentRuntime>& runtime,
    const kit::ArtifactRef& artifact,
    const PresentationOutline& outline,
    std::size_t page_index,
    std::optional<std::size_t> screenshot_page,
    const File& temporary_dir,
    const SlideExportViewFactory& make_slide_view) {
  const auto scene = ComposeSlide(outline, page_index, screenshot_page == page_index + 1);
  std::optional<ImageAsset> illustration;
  if (scene.image && runtime) {
    auto loaded = co_await LoadPresentationIllustration(runtime, artifact, page_index + 1, temporary_dir);
    if (loaded.Succeeded()) illustration = std::move(loaded).Value();
  }
  std::optional<ImageAsset> screenshot;
  if (scene.screenshot && screenshot_page == page_index + 1 && runtime) {
    auto loaded = co_await LoadPresentationScreenshot(runtime, artifact, page_index + 1, temporary_dir);
    if (loaded.Succeeded()) screenshot = std::move(loaded).Value().image;
  }

  try {
    auto session = application.CreateOffscreenSession(
        [theme, make_slide_view, page_index, illustration, screenshot]() -> View {
          return MaterialTheme(theme, make_slide_view(page_index, illustration, screenshot));
        },
        Size{1280.0F, 720.0F});
    auto rendered = session.RenderBitmap(1.5F);
    if (!rendered.Succeeded()) {
      co_return Fail<Bitmap>(kit::ErrorCode::ProviderFailure,
          "Could not render slide " + std::to_string(page_index + 1) + " offscreen.");
    }
    co_return kit::AgentResult<Bitmap>::Success(std::move(rendered).Value());
  } catch (const std::exception& error) {
    co_return Fail<Bitmap>(kit::ErrorCode::ProviderFailure,
        std::string("Slide rendering failed: ") + error.what());
  }
}

} // namespace

std::string SanitizeExportBasename(std::string_view title, std::string_view fallback) {
  std::string out;
  out.reserve(std::min<std::size_t>(title.size(), 64));
  bool prev_space = false;
  for (unsigned char ch : title) {
    if (ch < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
        ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
      if (!out.empty() && !prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
      continue;
    }
    if (ch == ' ' || ch == '\t') {
      if (!out.empty() && !prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
      continue;
    }
    out.push_back(static_cast<char>(ch));
    prev_space = false;
    if (out.size() >= 64) break;
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
  if (out.empty() || out == "." || out == "..") return std::string(fallback);
  return out;
}

kit::AgentResult<Bytes> BuildSlidesPdf(std::string_view title, std::span<const SlideRasterImage> slides) {
  if (slides.empty()) {
    return Fail<Bytes>(kit::ErrorCode::InvalidArgument, "Presentation has no slides to export.");
  }
  for (std::size_t i = 0; i < slides.size(); ++i) {
    if (slides[i].width <= 0 || slides[i].height <= 0 || slides[i].jpeg_bytes.empty()) {
      return Fail<Bytes>(kit::ErrorCode::InvalidArgument,
          "Slide " + std::to_string(i + 1) + " has no rendered image data.");
    }
  }

  // Standard 16:9 widescreen PowerPoint page dimensions in PDF points (13.333" x 7.5").
  constexpr int kPageWidthPt = 960;
  constexpr int kPageHeightPt = 540;

  std::string pdf = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
  std::vector<std::size_t> offsets(1, 0);
  const auto add_obj = [&](std::string_view body) -> int {
    const int id = static_cast<int>(offsets.size());
    offsets.push_back(pdf.size());
    pdf += std::to_string(id) + " 0 obj\n";
    pdf.append(body);
    pdf += "\nendobj\n";
    return id;
  };

  const int catalog_id = 1;
  const int pages_id = 2;
  const std::size_t count = slides.size();
  // Objects: 1=Catalog, 2=Pages, per-slide (3 objects: Page, Image XObject, Content stream), last=Info.
  std::vector<int> page_ids;
  page_ids.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    page_ids.push_back(3 + static_cast<int>(i * 3));
  }
  const int info_id = 3 + static_cast<int>(count * 3);

  (void)add_obj("<< /Type /Catalog /Pages " + std::to_string(pages_id) + " 0 R >>");
  std::string kids;
  for (int pid : page_ids) kids += std::to_string(pid) + " 0 R ";
  (void)add_obj("<< /Type /Pages /Kids [ " + kids + "] /Count " + std::to_string(count) + " >>");

  const std::string content_stream = "q\n" + std::to_string(kPageWidthPt) + " 0 0 " +
      std::to_string(kPageHeightPt) + " 0 0 cm\n/Im0 Do\nQ\n";

  for (std::size_t i = 0; i < count; ++i) {
    const int img_id = page_ids[i] + 1;
    const int content_id = page_ids[i] + 2;
    (void)add_obj("<< /Type /Page /Parent " + std::to_string(pages_id) +
        " 0 R /MediaBox [0 0 " + std::to_string(kPageWidthPt) + " " + std::to_string(kPageHeightPt) +
        "] /Resources << /XObject << /Im0 " + std::to_string(img_id) +
        " 0 R >> >> /Contents " + std::to_string(content_id) + " 0 R >>");

    // Image XObject with JPEG stream (/DCTDecode).
    offsets.push_back(pdf.size());
    pdf += std::to_string(img_id) + " 0 obj\n<< /Type /XObject /Subtype /Image /Width " +
        std::to_string(slides[i].width) + " /Height " + std::to_string(slides[i].height) +
        " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode /Length " +
        std::to_string(slides[i].jpeg_bytes.size()) + " >>\nstream\n";
    pdf.append(reinterpret_cast<const char*>(slides[i].jpeg_bytes.data()), slides[i].jpeg_bytes.size());
    pdf += "\nendstream\nendobj\n";

    (void)add_obj("<< /Length " + std::to_string(content_stream.size()) + " >>\nstream\n" +
        content_stream + "endstream");
  }

  (void)add_obj("<< /Title " + EncodePdfString(title.empty() ? "Presentation" : title) +
      " /Creator (GanWork) >>");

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

  return kit::AgentResult<Bytes>::Success(Bytes(
      reinterpret_cast<const std::byte*>(pdf.data()),
      reinterpret_cast<const std::byte*>(pdf.data() + pdf.size())));
}

kit::Async<PresentationMediaExportResult> ExportPresentationPdfAsync(
    ApplicationHandle application,
    std::shared_ptr<FilePicker> picker,
    ThemeSpec theme,
    std::shared_ptr<kit::AgentRuntime> runtime,
    kit::ArtifactRef artifact,
    PresentationOutline outline,
    std::optional<std::size_t> screenshot_page,
    File temporary_dir,
    SlideExportViewFactory make_slide_view,
    std::function<void(std::size_t, std::size_t)> on_progress) {
  if (!picker || !picker->CanSaveFiles()) {
    co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::Unsupported,
        "Saving PDF files is not available on this host.");
  }
  if (outline.slides.empty()) {
    co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::InvalidArgument,
        "Presentation has no slides to export.");
  }
  if (!co_await temporary_dir.CreateDirectoriesAsync()) {
    co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::PersistenceFailure,
        "Could not prepare the temporary export directory.");
  }

  std::vector<SlideRasterImage> rasters;
  rasters.reserve(outline.slides.size());
  for (std::size_t i = 0; i < outline.slides.size(); ++i) {
    if (on_progress) on_progress(i + 1, outline.slides.size());
    auto bitmap = co_await RenderSlideBitmapAsync(application, theme, runtime, artifact, outline,
        i, screenshot_page, temporary_dir, make_slide_view);
    if (!bitmap.Succeeded()) co_return kit::AgentResult<PresentationMediaExportResult>::Failure(bitmap.Error());
    const auto scene = ComposeSlide(outline, i, screenshot_page == i + 1);
    Bytes jpeg;
    try {
      jpeg = co_await bitmap.Value().EncodeAsync({
          .format = ImageFormat::Jpeg,
          .jpeg_quality = 92,
          .jpeg_background = SlideRgb(scene.background),
      });
    } catch (const std::exception& error) {
      co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::ProviderFailure,
          std::string("Could not encode slide image: ") + error.what());
    }
    rasters.push_back({
        static_cast<int>(bitmap.Value().PixelWidth()),
        static_cast<int>(bitmap.Value().PixelHeight()),
        std::move(jpeg),
    });
  }

  auto pdf = BuildSlidesPdf(outline.title, rasters);
  if (!pdf.Succeeded()) co_return kit::AgentResult<PresentationMediaExportResult>::Failure(pdf.Error());

  const auto base = SanitizeExportBasename(outline.title);
  const File temp_pdf = temporary_dir.Child("ppt-export-" + kit::NewCommandId().value + ".pdf");
  if (!co_await temp_pdf.WriteBytesAsync(pdf.Value())) {
    co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::PersistenceFailure,
        "Could not stage PDF file for export.");
  }
  const bool saved = co_await picker->SaveFileAsync(temp_pdf, {
      .suggested_name = base + ".pdf",
      .filter = {.name = "PDF", .extensions = {"pdf"}, .content_types = {"application/pdf"}},
  });
  static_cast<void>(co_await temp_pdf.DeleteAsync());
  co_return kit::AgentResult<PresentationMediaExportResult>::Success({
      .cancelled = !saved,
      .exported_pages = saved ? outline.slides.size() : 0,
  });
}

kit::Async<PresentationMediaExportResult> ExportPresentationPngsAsync(
    ApplicationHandle application,
    std::shared_ptr<FilePicker> picker,
    ThemeSpec theme,
    std::shared_ptr<kit::AgentRuntime> runtime,
    kit::ArtifactRef artifact,
    PresentationOutline outline,
    std::optional<std::size_t> screenshot_page,
    File temporary_dir,
    SlideExportViewFactory make_slide_view,
    std::function<void(std::size_t, std::size_t)> on_progress) {
  if (!picker || !picker->CanOpenDirectories(true)) {
    co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::Unsupported,
        "Choosing a destination folder for PNG slides is not available on this host.");
  }
  if (outline.slides.empty()) {
    co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::InvalidArgument,
        "Presentation has no slides to export.");
  }
  auto destination = co_await picker->OpenDirectoryAsync(true);
  if (!destination) {
    co_return kit::AgentResult<PresentationMediaExportResult>::Success({.cancelled = true, .exported_pages = 0});
  }
  if (!co_await temporary_dir.CreateDirectoriesAsync()) {
    co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::PersistenceFailure,
        "Could not prepare the temporary export directory.");
  }

  const auto base = SanitizeExportBasename(outline.title);
  for (std::size_t i = 0; i < outline.slides.size(); ++i) {
    if (on_progress) on_progress(i + 1, outline.slides.size());
    auto bitmap = co_await RenderSlideBitmapAsync(application, theme, runtime, artifact, outline,
        i, screenshot_page, temporary_dir, make_slide_view);
    if (!bitmap.Succeeded()) co_return kit::AgentResult<PresentationMediaExportResult>::Failure(bitmap.Error());
    const File temp_png = temporary_dir.Child("ppt-slide-" + kit::NewCommandId().value + ".png");
    const bool written = co_await bitmap.Value().SaveAsync(temp_png, {.format = ImageFormat::Png});
    if (!written) {
      co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::PersistenceFailure,
          "Could not encode PNG for slide " + std::to_string(i + 1) + ".");
    }
    const std::string target_name = base + "-slide-" + ZeroPadSlideNumber(i + 1, outline.slides.size()) + ".png";
    auto copied = co_await destination->CopyFileFromAsync(temp_png, target_name, true);
    static_cast<void>(co_await temp_png.DeleteAsync());
    if (!copied.Succeeded()) {
      co_return Fail<PresentationMediaExportResult>(kit::ErrorCode::PersistenceFailure,
          "Could not write " + target_name + ": " + copied.Error().message);
    }
  }
  co_return kit::AgentResult<PresentationMediaExportResult>::Success({
      .cancelled = false,
      .exported_pages = outline.slides.size(),
  });
}

} // namespace agentkit_preview
