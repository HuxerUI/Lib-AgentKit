#pragma once

#include <huxerui/agentkit.h>
#include <huxerui/file.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

inline constexpr std::string_view ReportDocumentArtifactType = "document/markdown";
inline constexpr std::string_view ReportDocumentArtifactPrefix = "preview-report-doc-";
inline const huxerui::agentkit::ToolId PublishReportDocument{"publish_report_document"};

struct ReportSection {
  std::string id;
  int level = 2;
  std::string title;
  std::size_t line_start = 0;
  std::size_t line_end = 0;
  bool operator==(const ReportSection&) const = default;
};

struct ReportSource {
  std::string title;
  std::string url;
  bool operator==(const ReportSource&) const = default;
};

struct ReportDocument {
  std::string title;
  std::string summary;
  std::string markdown;
  std::vector<ReportSection> sections;
  std::vector<ReportSource> sources;
  bool operator==(const ReportDocument&) const = default;
};

bool IsReportDocumentArtifact(const huxerui::agentkit::ArtifactRef& ref);

std::vector<ReportSection> ExtractReportSections(std::string_view markdown);

huxerui::agentkit::AgentResult<ReportDocument> ParseReportDocument(const huxerui::agentkit::JsonValue& data);

std::string BuildReportHtml(const ReportDocument& document);

huxerui::agentkit::ArtifactStore WithReportDocumentArtifacts(
    huxerui::agentkit::ArtifactStore fallback, huxerui::File directory);

huxerui::agentkit::AgentResult<void> RegisterReportDocumentTools(
    const std::shared_ptr<huxerui::agentkit::AgentRuntime>& runtime, huxerui::File directory);

huxerui::View RenderReportDocumentInline(
    huxerui::agentkit::ArtifactRef artifact,
    std::shared_ptr<huxerui::agentkit::AgentRuntime> runtime,
    huxerui::agentkit::Revision access_revision,
    std::function<void()> open_review);

huxerui::View RenderReportDocumentReview(
    const huxerui::agentkit::ArtifactPreview& preview);

} // namespace agentkit_preview
