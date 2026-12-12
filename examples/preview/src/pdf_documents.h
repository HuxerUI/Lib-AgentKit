#pragma once

#include <huxerui/agentkit/core.h>
#include <huxerui/data.h>
#include <huxerui/file.h>
#include <huxerui/view.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace agentkit_preview {

struct ExtractedPdf {
  std::string markdown;
  std::string summary_detail;
  int page_count = 0;
  bool truncated = false;
  bool visual_fallback = false;
  huxerui::Bytes visual_fallback_png;
  huxerui::Bytes thumbnail_png;
};

[[nodiscard]] bool IsPdfFile(std::string_view file_name,
    const std::optional<std::string>& content_type = {});

[[nodiscard]] huxerui::Bytes RenderPdfThumbnailPng(const huxerui::Bytes& raw_bytes, int width = 240);

[[nodiscard]] huxerui::agentkit::AgentResult<ExtractedPdf> ExtractPdfDocument(
    std::string_view file_name,
    const huxerui::Bytes& raw_bytes,
    std::size_t max_output_bytes = 200 * 1024,
    bool allow_visual_fallback = false);

[[nodiscard]] huxerui::View RenderPdfArtifactReview(
    huxerui::agentkit::ArtifactRef artifact,
    huxerui::File pdf_file);

} // namespace agentkit_preview
