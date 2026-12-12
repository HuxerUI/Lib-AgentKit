#pragma once

#include "presentation.h"

#include <huxerui/agentkit/runtime.h>
#include <huxerui/app.h>
#include <huxerui/bitmap.h>
#include <huxerui/file.h>
#include <huxerui/theme.h>
#include <huxerui/view.h>

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace agentkit_preview {

struct SlideRasterImage {
  int width = 0;
  int height = 0;
  huxerui::Bytes jpeg_bytes;
};

[[nodiscard]] std::string SanitizeExportBasename(std::string_view title,
    std::string_view fallback = "Presentation");

// Builds a standard widescreen 16:9 multi-page PDF embedding JPEG slide rasters.
[[nodiscard]] huxerui::agentkit::AgentResult<huxerui::Bytes> BuildSlidesPdf(
    std::string_view title,
    std::span<const SlideRasterImage> slides);

using SlideExportViewFactory = std::function<huxerui::View(
    std::size_t page_index,
    std::optional<huxerui::ImageAsset> illustration,
    std::optional<huxerui::ImageAsset> screenshot)>;

struct PresentationMediaExportResult {
  bool cancelled = false;
  std::size_t exported_pages = 0;
};

[[nodiscard]] huxerui::agentkit::Async<PresentationMediaExportResult> ExportPresentationPdfAsync(
    huxerui::ApplicationHandle application,
    std::shared_ptr<huxerui::FilePicker> picker,
    huxerui::ThemeSpec theme,
    std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime,
    huxerui::agentkit::ArtifactRef artifact,
    PresentationOutline outline,
    std::optional<std::size_t> screenshot_page,
    huxerui::File temporary_dir,
    SlideExportViewFactory make_slide_view,
    std::function<void(std::size_t current, std::size_t total)> on_progress = {});

[[nodiscard]] huxerui::agentkit::Async<PresentationMediaExportResult> ExportPresentationPngsAsync(
    huxerui::ApplicationHandle application,
    std::shared_ptr<huxerui::FilePicker> picker,
    huxerui::ThemeSpec theme,
    std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime,
    huxerui::agentkit::ArtifactRef artifact,
    PresentationOutline outline,
    std::optional<std::size_t> screenshot_page,
    huxerui::File temporary_dir,
    SlideExportViewFactory make_slide_view,
    std::function<void(std::size_t current, std::size_t total)> on_progress = {});

} // namespace agentkit_preview
