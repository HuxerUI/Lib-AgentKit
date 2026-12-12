#pragma once

#include <huxerui/agentkit/core.h>
#include <huxerui/data.h>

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
};

[[nodiscard]] bool IsPdfFile(std::string_view file_name,
    const std::optional<std::string>& content_type = {});

[[nodiscard]] huxerui::agentkit::AgentResult<ExtractedPdf> ExtractPdfDocument(
    std::string_view file_name,
    const huxerui::Bytes& raw_bytes,
    std::size_t max_output_bytes = 200 * 1024);

} // namespace agentkit_preview
