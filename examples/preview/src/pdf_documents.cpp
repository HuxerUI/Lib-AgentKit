#include "pdf_documents.h"

#if defined(AGENTKIT_PREVIEW_HAS_PDF) && AGENTKIT_PREVIEW_HAS_PDF
#include <huxerui/pdf/document.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <span>

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
using huxerui::Bytes;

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

} // namespace

bool IsPdfFile(std::string_view file_name, const std::optional<std::string>& content_type) {
  if (LowerExtension(file_name) == "pdf") return true;
  if (content_type) {
    const auto mime = LowerAscii(*content_type);
    if (mime == "application/pdf") return true;
  }
  return false;
}

kit::AgentResult<ExtractedPdf> ExtractPdfDocument(std::string_view, const Bytes& raw_bytes,
    std::size_t max_output_bytes) {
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
      return Fail<ExtractedPdf>(kit::ErrorCode::InvalidArgument,
          "This PDF contains no extractable text (it may be a scanned image PDF).");
    }

    out = TrimWhitespace(out);
    if (truncated) out += "\n\n[Truncated to fit context budget]";

    std::string detail = "PDF \xC2\xB7 " + std::to_string(page_count) +
        (page_count == 1 ? " page \xC2\xB7 " : " pages \xC2\xB7 ") + FormatSize(raw_bytes.size());
    return kit::AgentResult<ExtractedPdf>::Success({std::move(out), std::move(detail), page_count, truncated});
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
  (void)max_output_bytes;
  return Fail<ExtractedPdf>(kit::ErrorCode::Unsupported,
      "Local PDF text extraction is not available on this platform.");
#endif
}

} // namespace agentkit_preview
