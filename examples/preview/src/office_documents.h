#pragma once

#include <huxerui/agentkit/core.h>
#include <huxerui/data.h>
#include <huxerui/file.h>
#include <huxerui/view.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace agentkit_preview {

inline const huxerui::agentkit::ToolId CreateWordDocument{"create_word_document"};
inline const huxerui::agentkit::ToolId CreateExcelWorkbook{"create_excel_workbook"};

inline constexpr std::string_view OfficeArtifactPrefix = "office:";
inline constexpr std::string_view OfficeWordArtifactType =
    "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
inline constexpr std::string_view OfficeExcelArtifactType =
    "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet";
inline constexpr std::string_view OfficePptArtifactType =
    "application/vnd.openxmlformats-officedocument.presentationml.presentation";

enum class OfficeFileKind {
  Unknown,
  Word,
  Spreadsheet,
  Presentation,
};

struct ExtractedOffice {
  OfficeFileKind kind = OfficeFileKind::Unknown;
  std::string markdown;
  std::string summary_detail;
  bool truncated = false;
};

[[nodiscard]] OfficeFileKind DetectOfficeKind(
    std::string_view file_name,
    const std::optional<std::string>& content_type = {});

[[nodiscard]] bool IsOfficeFile(
    std::string_view file_name,
    const std::optional<std::string>& content_type = {});

[[nodiscard]] bool IsOfficeDocumentArtifact(const huxerui::agentkit::ArtifactRef& artifact);

[[nodiscard]] huxerui::agentkit::AgentResult<ExtractedOffice> ExtractOfficeDocument(
    std::string_view file_name,
    const huxerui::Bytes& raw_bytes,
    std::size_t max_output_bytes = 200 * 1024);

[[nodiscard]] huxerui::agentkit::AgentResult<ExtractedOffice> ExtractOfficeFileMarkdown(
    const std::filesystem::path& path,
    std::size_t max_output_bytes = 200 * 1024);

[[nodiscard]] huxerui::agentkit::AgentResult<huxerui::Bytes> BuildWordDocumentBytes(
    const huxerui::agentkit::JsonValue& arguments,
    std::string* out_title = nullptr,
    std::string* out_summary = nullptr);

[[nodiscard]] huxerui::agentkit::AgentResult<huxerui::Bytes> BuildExcelWorkbookBytes(
    const huxerui::agentkit::JsonValue& arguments,
    std::string* out_title = nullptr,
    std::string* out_summary = nullptr);

[[nodiscard]] huxerui::agentkit::ArtifactStore WithOfficeDocumentArtifacts(
    huxerui::agentkit::ArtifactStore base,
    huxerui::File directory);

[[nodiscard]] huxerui::agentkit::AgentResult<void> RegisterOfficeDocumentTools(
    const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime,
    huxerui::File directory);

[[nodiscard]] huxerui::View RenderOfficeWorkbenchView(std::string path);

[[nodiscard]] huxerui::View RenderOfficeArtifactInline(
    huxerui::agentkit::ArtifactRef artifact,
    std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime,
    huxerui::agentkit::Revision access_revision,
    std::function<void()> open_review);

[[nodiscard]] huxerui::View RenderOfficeArtifactReview(
    const huxerui::agentkit::ArtifactPreview& preview);

} // namespace agentkit_preview
