#include "report_document.h"

#include "preview_json.h"
#include "preview_theme.h"

#include <app_resources.h>
#include <huxerui/transfer.h>
#include <huxerui/huxerui.h>
#include <huxerui/markdown.h>
#include <huxerui/task.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <limits>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;
using Json = nlohmann::json;

constexpr std::size_t max_report_title_bytes = 240;
constexpr std::size_t max_report_summary_bytes = 1200;
constexpr std::size_t max_report_markdown_bytes = 256 * 1024;
constexpr std::size_t max_report_sources = 64;

template<class T>
kit::AgentResult<T> Fail(kit::ErrorCode code, std::string message) {
  return kit::AgentResult<T>::Failure({.code = code, .message = std::move(message)});
}

std::string Trim(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) return {};
  const auto last = text.find_last_not_of(" \t\r\n");
  return std::string(text.substr(first, last - first + 1));
}

bool SafeHandle(std::string_view id) {
  return !id.empty() && id.size() <= 96 && std::ranges::all_of(id, [](unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
  });
}

std::optional<File> ReportJsonFile(const File& directory, std::string_view handle) {
  if (!SafeHandle(handle)) return {};
  return directory.Child(std::string(handle) + ".report.json");
}

std::optional<File> ReportMarkdownFile(const File& directory, std::string_view handle) {
  if (!SafeHandle(handle)) return {};
  return directory.Child(std::string(handle) + ".md");
}

std::vector<std::string_view> SplitLines(std::string_view text) {
  std::vector<std::string_view> lines;
  std::size_t pos = 0;
  while (pos <= text.size()) {
    const auto nl = text.find('\n', pos);
    auto line = nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    lines.push_back(line);
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }
  return lines;
}

std::string SliceLines(const std::vector<std::string_view>& lines, std::size_t start, std::size_t end) {
  std::string out;
  const auto clamped_end = std::min(end, lines.size());
  for (std::size_t i = start; i < clamped_end; ++i) {
    if (i > start) out.push_back('\n');
    out.append(lines[i]);
  }
  return out;
}

bool IsFenceLine(std::string_view line, char& marker, std::size_t& count) {
  const auto first = line.find_first_not_of(" \t");
  if (first == std::string_view::npos || first > 3) return false;
  const char ch = line[first];
  if (ch != '`' && ch != '~') return false;
  std::size_t n = 0;
  while (first + n < line.size() && line[first + n] == ch) ++n;
  if (n < 3) return false;
  marker = ch;
  count = n;
  return true;
}

std::optional<std::pair<int, std::string>> ParseAtxHeading(std::string_view line) {
  const auto first = line.find_first_not_of(' ');
  if (first == std::string_view::npos || first > 3) return std::nullopt;
  std::size_t hashes = 0;
  while (first + hashes < line.size() && line[first + hashes] == '#' && hashes < 6) ++hashes;
  if (hashes == 0) return std::nullopt;
  if (first + hashes < line.size() && line[first + hashes] != ' ' && line[first + hashes] != '\t') {
    return std::nullopt;
  }
  auto rest = line.substr(first + hashes);
  auto title = Trim(rest);
  while (!title.empty() && title.back() == '#') {
    const auto before = title.size() >= 2 ? title[title.size() - 2] : ' ';
    if (before == ' ' || before == '\t' || before == '#') {
      title.pop_back();
    } else {
      break;
    }
  }
  title = Trim(title);
  if (title.empty()) return std::nullopt;
  return std::pair{static_cast<int>(hashes), std::move(title)};
}

std::string EscapeHtml(std::string_view text) {
  std::string out;
  out.reserve(text.size() + text.size() / 8);
  for (char ch : text) {
    switch (ch) {
    case '&': out += "&amp;"; break;
    case '<': out += "&lt;"; break;
    case '>': out += "&gt;"; break;
    case '"': out += "&quot;"; break;
    case '\'': out += "&#39;"; break;
    default: out.push_back(ch); break;
    }
  }
  return out;
}

bool IsSafeHref(std::string_view url) {
  const auto trimmed = Trim(url);
  if (trimmed.empty()) return false;
  if (trimmed.starts_with('#')) return true;
  std::string lower;
  lower.reserve(std::min<std::size_t>(trimmed.size(), 12));
  for (std::size_t i = 0; i < trimmed.size() && i < 12; ++i) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(trimmed[i]))));
  }
  return lower.starts_with("http://") || lower.starts_with("https://") || lower.starts_with("mailto:");
}

std::string RenderInlineHtml(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 16);
  std::size_t i = 0;
  while (i < text.size()) {
    // Inline code `...`
    if (text[i] == '`') {
      const auto end = text.find('`', i + 1);
      if (end != std::string_view::npos) {
        out += "<code>";
        out += EscapeHtml(text.substr(i + 1, end - i - 1));
        out += "</code>";
        i = end + 1;
        continue;
      }
    }
    // Markdown link [label](url)
    if (text[i] == '[') {
      const auto close_bracket = text.find(']', i + 1);
      if (close_bracket != std::string_view::npos && close_bracket + 1 < text.size() &&
          text[close_bracket + 1] == '(') {
        const auto close_paren = text.find(')', close_bracket + 2);
        if (close_paren != std::string_view::npos) {
          const auto label = text.substr(i + 1, close_bracket - i - 1);
          const auto url = Trim(text.substr(close_bracket + 2, close_paren - close_bracket - 2));
          if (IsSafeHref(url)) {
            out += "<a href=\"";
            out += EscapeHtml(url);
            out += "\" target=\"_blank\" rel=\"noopener noreferrer\">";
            out += RenderInlineHtml(label);
            out += "</a>";
          } else {
            out += EscapeHtml(label);
          }
          i = close_paren + 1;
          continue;
        }
      }
    }
    // Bold **...**
    if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '*') {
      const auto end = text.find("**", i + 2);
      if (end != std::string_view::npos && end > i + 2) {
        out += "<strong>";
        out += RenderInlineHtml(text.substr(i + 2, end - i - 2));
        out += "</strong>";
        i = end + 2;
        continue;
      }
    }
    // Italic *...*
    if (text[i] == '*' && (i + 1 < text.size() && text[i + 1] != ' ' && text[i + 1] != '*')) {
      const auto end = text.find('*', i + 1);
      if (end != std::string_view::npos && end > i + 1) {
        out += "<em>";
        out += RenderInlineHtml(text.substr(i + 1, end - i - 1));
        out += "</em>";
        i = end + 1;
        continue;
      }
    }
    // Strikethrough ~~...~~
    if (i + 1 < text.size() && text[i] == '~' && text[i + 1] == '~') {
      const auto end = text.find("~~", i + 2);
      if (end != std::string_view::npos && end > i + 2) {
        out += "<del>";
        out += RenderInlineHtml(text.substr(i + 2, end - i - 2));
        out += "</del>";
        i = end + 2;
        continue;
      }
    }
    switch (text[i]) {
    case '&': out += "&amp;"; break;
    case '<': out += "&lt;"; break;
    case '>': out += "&gt;"; break;
    case '"': out += "&quot;"; break;
    case '\'': out += "&#39;"; break;
    default: out.push_back(text[i]); break;
    }
    ++i;
  }
  return out;
}

bool IsTableSeparatorLine(std::string_view line) {
  const auto trimmed = Trim(line);
  if (trimmed.empty() || trimmed.find('|') == std::string::npos || trimmed.find('-') == std::string::npos) {
    return false;
  }
  return std::ranges::all_of(trimmed, [](char ch) {
    return ch == '|' || ch == '-' || ch == ':' || ch == ' ' || ch == '\t';
  });
}

std::vector<std::string> SplitTableRow(std::string_view line) {
  auto trimmed = Trim(line);
  if (!trimmed.empty() && trimmed.front() == '|') trimmed.erase(trimmed.begin());
  if (!trimmed.empty() && trimmed.back() == '|') trimmed.pop_back();
  std::vector<std::string> cells;
  std::size_t start = 0;
  while (start <= trimmed.size()) {
    const auto sep = trimmed.find('|', start);
    if (sep == std::string::npos) {
      cells.push_back(Trim(std::string_view(trimmed).substr(start)));
      break;
    }
    cells.push_back(Trim(std::string_view(trimmed).substr(start, sep - start)));
    start = sep + 1;
  }
  return cells;
}

bool IsUnorderedListLine(std::string_view line, std::string_view& item_out) {
  const auto first = line.find_first_not_of(" \t");
  if (first == std::string_view::npos) return false;
  const char ch = line[first];
  if ((ch == '-' || ch == '*' || ch == '+') && first + 1 < line.size() &&
      (line[first + 1] == ' ' || line[first + 1] == '\t')) {
    item_out = line.substr(first + 2);
    return true;
  }
  return false;
}

bool IsOrderedListLine(std::string_view line, std::string_view& item_out) {
  const auto first = line.find_first_not_of(" \t");
  if (first == std::string_view::npos) return false;
  std::size_t pos = first;
  while (pos < line.size() && std::isdigit(static_cast<unsigned char>(line[pos]))) ++pos;
  if (pos == first || pos + 1 >= line.size()) return false;
  if ((line[pos] == '.' || line[pos] == ')') && (line[pos + 1] == ' ' || line[pos + 1] == '\t')) {
    item_out = line.substr(pos + 2);
    return true;
  }
  return false;
}

bool IsHorizontalRule(std::string_view line) {
  const auto trimmed = Trim(line);
  if (trimmed.size() < 3) return false;
  const char ch = trimmed.front();
  if (ch != '-' && ch != '*' && ch != '_') return false;
  std::size_t count = 0;
  for (char c : trimmed) {
    if (c == ch) ++count;
    else if (c != ' ' && c != '\t') return false;
  }
  return count >= 3;
}

std::string RenderMarkdownBodyHtml(std::string_view markdown, const std::vector<ReportSection>& sections) {
  const auto lines = SplitLines(markdown);
  std::string out;
  out.reserve(markdown.size() * 2);

  std::size_t sec_index = 0;
  std::size_t i = 0;
  while (i < lines.size()) {
    const auto line = lines[i];
    const auto trimmed = Trim(line);
    if (trimmed.empty()) {
      ++i;
      continue;
    }

    // Fenced code block
    char fence_char = 0;
    std::size_t fence_len = 0;
    if (IsFenceLine(line, fence_char, fence_len)) {
      const auto first = line.find_first_not_of(" \t");
      const auto lang = Trim(line.substr(first + fence_len));
      ++i;
      std::string code;
      while (i < lines.size()) {
        char end_char = 0;
        std::size_t end_len = 0;
        if (IsFenceLine(lines[i], end_char, end_len) && end_char == fence_char && end_len >= fence_len) {
          ++i;
          break;
        }
        code.append(lines[i]);
        code.push_back('\n');
        ++i;
      }
      out += "<pre><code";
      if (!lang.empty()) {
        out += " class=\"language-";
        out += EscapeHtml(lang);
        out += "\"";
      }
      out += ">";
      out += EscapeHtml(code);
      out += "</code></pre>\n";
      continue;
    }

    // Heading
    if (const auto heading = ParseAtxHeading(line)) {
      std::string id_attr;
      if (sec_index < sections.size() && sections[sec_index].line_start == i) {
        id_attr = " id=\"" + EscapeHtml(sections[sec_index].id) + "\"";
        ++sec_index;
      }
      const int lvl = std::clamp(heading->first, 1, 6);
      out += "<h" + std::to_string(lvl) + id_attr + ">";
      out += RenderInlineHtml(heading->second);
      out += "</h" + std::to_string(lvl) + ">\n";
      ++i;
      continue;
    }

    // Horizontal rule
    if (IsHorizontalRule(line)) {
      out += "<hr>\n";
      ++i;
      continue;
    }

    // GFM table
    if (line.find('|') != std::string_view::npos && i + 1 < lines.size() && IsTableSeparatorLine(lines[i + 1])) {
      const auto headers = SplitTableRow(line);
      out += "<div class=\"table-wrap\"><table><thead><tr>";
      for (const auto& cell : headers) {
        out += "<th>" + RenderInlineHtml(cell) + "</th>";
      }
      out += "</tr></thead><tbody>\n";
      i += 2;
      while (i < lines.size() && !Trim(lines[i]).empty() && lines[i].find('|') != std::string_view::npos) {
        const auto cells = SplitTableRow(lines[i]);
        out += "<tr>";
        for (const auto& cell : cells) {
          out += "<td>" + RenderInlineHtml(cell) + "</td>";
        }
        out += "</tr>\n";
        ++i;
      }
      out += "</tbody></table></div>\n";
      continue;
    }

    // Blockquote
    if (trimmed.front() == '>') {
      std::string quote;
      while (i < lines.size()) {
        const auto t = Trim(lines[i]);
        if (t.empty() || t.front() != '>') break;
        std::string_view content(t);
        content.remove_prefix(1);
        if (!content.empty() && content.front() == ' ') content.remove_prefix(1);
        if (!quote.empty()) quote += "<br>";
        quote += RenderInlineHtml(content);
        ++i;
      }
      out += "<blockquote><p>" + quote + "</p></blockquote>\n";
      continue;
    }

    // Unordered list
    std::string_view list_item;
    if (IsUnorderedListLine(line, list_item)) {
      out += "<ul>\n";
      while (i < lines.size() && IsUnorderedListLine(lines[i], list_item)) {
        out += "<li>" + RenderInlineHtml(list_item) + "</li>\n";
        ++i;
      }
      out += "</ul>\n";
      continue;
    }

    // Ordered list
    if (IsOrderedListLine(line, list_item)) {
      out += "<ol>\n";
      while (i < lines.size() && IsOrderedListLine(lines[i], list_item)) {
        out += "<li>" + RenderInlineHtml(list_item) + "</li>\n";
        ++i;
      }
      out += "</ol>\n";
      continue;
    }

    // Paragraph
    std::string para;
    while (i < lines.size()) {
      const auto cur = lines[i];
      const auto cur_trim = Trim(cur);
      if (cur_trim.empty()) break;
      if (ParseAtxHeading(cur).has_value() || IsHorizontalRule(cur) || cur_trim.front() == '>') break;
      char fc = 0;
      std::size_t fl = 0;
      if (IsFenceLine(cur, fc, fl)) break;
      std::string_view dummy;
      if (IsUnorderedListLine(cur, dummy) || IsOrderedListLine(cur, dummy)) break;
      if (cur.find('|') != std::string_view::npos && i + 1 < lines.size() && IsTableSeparatorLine(lines[i + 1])) break;
      if (!para.empty()) para += "<br>";
      para += RenderInlineHtml(cur_trim);
      ++i;
    }
    out += "<p>" + para + "</p>\n";
  }

  return out;
}

std::string SafeFilenameStem(std::string_view title) {
  std::string out;
  for (unsigned char ch : title) {
    if (ch < 32 || ch == '/' || ch == '\\' || ch == ':' || ch == '*' ||
        ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
      if (!out.empty() && out.back() != '-') out.push_back('-');
    } else {
      out.push_back(static_cast<char>(ch));
    }
  }
  while (!out.empty() && (out.front() == ' ' || out.front() == '-' || out.front() == '.')) out.erase(out.begin());
  while (!out.empty() && (out.back() == ' ' || out.back() == '-' || out.back() == '.')) out.pop_back();
  if (out.size() > 64) {
    std::size_t cut = 64;
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
    out.resize(cut);
  }
  return out.empty() ? std::string("report") : out;
}

std::string FirstExcerpt(const ReportDocument& doc) {
  if (!doc.summary.empty()) return doc.summary;
  const auto lines = SplitLines(doc.markdown);
  for (const auto line : lines) {
    const auto trimmed = Trim(line);
    if (trimmed.empty() || trimmed.front() == '#' || trimmed.starts_with("```") ||
        trimmed.starts_with("---") || trimmed.front() == '|') {
      continue;
    }
    if (trimmed.size() <= 220) return trimmed;
    std::size_t cut = 220;
    while (cut > 0 && (static_cast<unsigned char>(trimmed[cut]) & 0xC0) == 0x80) --cut;
    return trimmed.substr(0, cut) + "...";
  }
  return {};
}

Json ReportDocumentToJson(const ReportDocument& doc) {
  Json sections = Json::array();
  for (const auto& s : doc.sections) {
    sections.push_back({{"id", s.id}, {"level", s.level}, {"title", s.title},
                        {"line_start", s.line_start}, {"line_end", s.line_end}});
  }
  Json sources = Json::array();
  for (const auto& src : doc.sources) {
    sources.push_back({{"title", src.title}, {"url", src.url}});
  }
  return Json{
      {"title", doc.title},
      {"summary", doc.summary},
      {"markdown", doc.markdown},
      {"sections", std::move(sections)},
      {"sources", std::move(sources)},
  };
}

kit::JsonSchema PublishReportSchema() {
  return {DecodeJson(Json{
      {"type", "object"},
      {"additionalProperties", false},
      {"required", {"title", "markdown"}},
      {"properties", {
          {"title", {{"type", "string"}, {"minLength", 1}, {"maxLength", max_report_title_bytes}}},
          {"summary", {{"type", "string"}, {"maxLength", max_report_summary_bytes}}},
          {"markdown", {{"type", "string"}, {"minLength", 1}, {"maxLength", max_report_markdown_bytes}}},
          {"base_artifact_id", {{"type", "string"}, {"maxLength", 96}}},
          {"sources", {
              {"type", "array"},
              {"maxItems", max_report_sources},
              {"items", {
                  {"type", "object"},
                  {"additionalProperties", false},
                  {"required", {"title", "url"}},
                  {"properties", {
                      {"title", {{"type", "string"}, {"minLength", 1}, {"maxLength", 240}}},
                      {"url", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}},
                  }},
              }},
          }},
      }},
  })};
}

Task<std::string> ExportReportFileAsync(std::shared_ptr<FilePicker> picker, File cache_dir,
                                        std::string suggested_name, std::string content,
                                        std::string filter_name, std::string extension, std::string mime) {
  if (!picker || !picker->CanSaveFiles()) co_return std::string("File export is unavailable.");
  static_cast<void>(co_await cache_dir.CreateDirectoriesAsync());
  auto staged = cache_dir.Child("ganwork-report-" + kit::NewCommandId().value + "." + extension);
  if (!co_await staged.WriteStringAsync(content)) {
    co_return std::string("Could not prepare export file.");
  }
  const bool saved = (co_await picker->SaveFileAsync(staged, {
      .suggested_name = std::move(suggested_name),
      .filter = {
          .name = std::move(filter_name),
          .extensions = {std::move(extension)},
          .content_types = {std::move(mime)},
      },
  })).saved;
  static_cast<void>(co_await staged.DeleteAsync());
  co_return saved ? std::string("OK") : std::string{};
}

markdown::MarkdownStyle ReportMarkdownStyle(const ThemeSpec& theme) {
  auto style = markdown::MarkdownStyle::FromTheme(theme);
  style.body = {Font::System(14.5F), theme.colors.on_surface};
  style.code = {Font::Monospace(12.5F), theme.colors.on_surface};
  style.heading_sizes = {24.0F, 20.0F, 17.5F, 16.0F, 15.0F, 14.0F};
  style.block_spacing = 12.0F;
  style.list_spacing = 5.0F;
  style.indent = 18.0F;
  style.code_background = theme.colors.surface_container_low;
  style.quote_background = theme.colors.surface_container_low;
  style.table_header_background = theme.colors.surface_container_high;
  style.code_padding = 12.0F;
  style.corner_radius = 8.0F;
  return style;
}

std::optional<File> TryReportCacheDirectory(const ApplicationHandle& app,
                                            const std::optional<File>& fallback_temp) {
  try {
    return app.Directories().cache_directory;
  } catch (const std::logic_error&) {
    return fallback_temp;
  }
}

[[huxerui::composable]]
View ReportDocumentInlineView(kit::ArtifactRef artifact, std::shared_ptr<kit::AgentRuntime> runtime,
                              kit::Revision access_revision, std::function<void()> open_review) {
  const auto tasks = UseTaskScope();
  const auto picker = UseOptionalPreviewFilePicker();
  const auto app = UseApplication();
  const auto cache = TryReportCacheDirectory(app, UseEnvironment<PreviewWindowServices>().temporary_directory);
  const auto loaded = UseState(std::shared_ptr<const ReportDocument>{});
  const auto status = UseState(std::string{});
  const auto busy = UseState(false);

  Lifecycle([tasks, runtime, artifact, access_revision, loaded, status] {
    auto worker = tasks.Launch([runtime, artifact, loaded, status]() -> Task<void> {
      auto preview = co_await runtime->Artifacts().PreviewAsync(artifact);
      if (!preview.Succeeded() || !preview->structured) {
        status = preview.Succeeded() ? "Report preview is unavailable." : preview.Error().message;
        co_return;
      }
      auto parsed = ParseReportDocument(*preview->structured);
      if (!parsed.Succeeded()) {
        status = parsed.Error().message;
        co_return;
      }
      loaded = std::make_shared<const ReportDocument>(std::move(parsed).Value());
    });
    return [worker] { worker.Cancel(); };
  }, runtime, artifact, access_revision);

  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  const auto secondary = PreviewSecondaryButton(buttons, colors);
  const auto primary = PreviewPrimaryButton(buttons, colors);
  const auto copied_label = UseString(::app::strings::ui_report_doc_copied);
  const auto exported_label = UseString(::app::strings::ui_report_doc_exported);

  const auto doc = loaded.Get();
  if (!doc) {
    return Column{
        Text(!status->empty() ? status.Get() : UseString(::app::strings::ui_report_doc_loading), TextRole::Label)
            .With(Foreground(!status->empty() ? colors.error : colors.on_surface_variant)),
    }.With(CornerRadius(10.0F), Padding(14.0F), Border{colors.outline}, Background(colors.surface_container_low),
        CrossAlign(CrossAxisAlignment::Stretch)).Key("report-inline-loading-" + artifact.id.value);
  }

  std::vector<View> heading_row{
      Text(doc->title, TextRole::Title)
          .Style({Font::System(15.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})
          .LineLimit(2).Overflow(TextOverflow::Ellipsis).With(Grow()),
      Text("v" + std::to_string(artifact.version), TextRole::Label)
          .Style({Font::System(11.5F).WithWeight(FontWeight::Medium), colors.primary})
          .With(Padding(EdgeInsets::Symmetric(7.0F, 2.0F)), CornerRadius(999.0F),
              Background(colors.primary_container)),
  };

  std::vector<View> body;
  body.push_back(Row(std::move(heading_row)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));

  const auto excerpt = FirstExcerpt(*doc);
  if (!excerpt.empty()) {
    body.push_back(Text(excerpt)
        .Style({Font::System(13.0F), colors.on_surface_variant})
        .LineLimit(3).Overflow(TextOverflow::Ellipsis));
  }

  if (!doc->sections.empty()) {
    std::vector<View> pills;
    const std::size_t shown = std::min<std::size_t>(doc->sections.size(), 5);
    for (std::size_t i = 0; i < shown; ++i) {
      pills.push_back(Text(doc->sections[i].title, TextRole::Label)
          .Style({Font::System(11.5F), colors.on_surface_variant})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(Padding(EdgeInsets::Symmetric(8.0F, 3.0F)), CornerRadius(6.0F),
              Background(colors.surface_container_high), Frame{.max_width = 220.0F}));
    }
    if (doc->sections.size() > shown) {
      pills.push_back(Text("+" + std::to_string(doc->sections.size() - shown), TextRole::Label)
          .Style({Font::System(11.5F), colors.on_surface_variant})
          .With(Padding(EdgeInsets::Symmetric(6.0F, 3.0F))));
    }
    body.push_back(Flow(std::move(pills)).With(Spacing(6.0F)));
  }

  const auto copy_md = [doc, clipboard = app.Clipboard(), status, copied_label] {
    if (clipboard && clipboard->WriteText(doc->markdown)) status = copied_label;
  };
  const auto export_md = [doc, picker, cache, tasks, busy, status, exported_label] {
    if (busy.Get() || !cache) return;
    busy = true;
    status = "";
    tasks.Launch([doc, picker, cache = *cache, busy, status, exported_label]() -> Task<void> {
      const auto res = co_await ExportReportFileAsync(picker, cache,
          SafeFilenameStem(doc->title) + ".md", doc->markdown,
          "Markdown Document", "md", "text/markdown");
      busy = false;
      if (res == "OK") status = exported_label;
      else if (!res.empty()) status = res;
    });
  };
  const auto export_html = [doc, picker, cache, tasks, busy, status, exported_label] {
    if (busy.Get() || !cache) return;
    busy = true;
    status = "";
    tasks.Launch([doc, picker, cache = *cache, busy, status, exported_label]() -> Task<void> {
      const auto html = BuildReportHtml(*doc);
      const auto res = co_await ExportReportFileAsync(picker, cache,
          SafeFilenameStem(doc->title) + ".html", html,
          "HTML Report", "html", "text/html");
      busy = false;
      if (res == "OK") status = exported_label;
      else if (!res.empty()) status = res;
    });
  };

  std::vector<View> actions;
  if (open_review) {
    actions.push_back(ProvideEnvironment(primary, Button(::app::strings::ui_report_doc_open)
        .OnClick(std::move(open_review)).Key("report-inline-open")));
  }
  actions.push_back(ProvideEnvironment(secondary, Button(::app::strings::ui_report_doc_copy_md)
      .OnClick(copy_md).Key("report-inline-copy")));
  if (picker && picker->CanSaveFiles()) {
    actions.push_back(ProvideEnvironment(secondary, Button(::app::strings::ui_report_doc_export_md)
        .OnClick(export_md).With(Enabled(!busy.Get())).Key("report-inline-export-md")));
    actions.push_back(ProvideEnvironment(secondary, Button(::app::strings::ui_report_doc_export_html)
        .OnClick(export_html).With(Enabled(!busy.Get())).Key("report-inline-export-html")));
  }
  body.push_back(Flow(std::move(actions)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
  if (!status->empty()) {
    body.push_back(Text(status.Get(), TextRole::Label).With(Foreground(colors.on_surface_variant)));
  }

  return Column(std::move(body))
      .With(CornerRadius(10.0F), Padding(14.0F), Border{colors.outline}, Background(colors.surface),
          CrossAlign(CrossAxisAlignment::Stretch), Spacing(10.0F))
      .Key("report-inline-" + artifact.id.value + "/" + std::to_string(artifact.version));
}

[[huxerui::composable]]
View ReportDocumentReviewView(kit::ArtifactRef artifact, ReportDocument doc) {
  const auto tasks = UseTaskScope();
  const auto picker = UseOptionalPreviewFilePicker();
  const auto app = UseApplication();
  const auto cache = TryReportCacheDirectory(app, UseEnvironment<PreviewWindowServices>().temporary_directory);
  const auto selected_section = UseState(std::optional<std::size_t>{});
  const auto busy = UseState(false);
  const auto status = UseState(std::string{});
  Lifecycle([selected_section, status] {
    selected_section = std::nullopt;
    status = "";
  }, artifact);
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto viewport = UseViewportClass();
  const bool wide = viewport == ViewportClass::Expanded;
  const auto buttons = UseEnvironment<ButtonStyle>();
  const auto secondary = PreviewSecondaryButton(buttons, colors);
  const auto copied_label = UseString(::app::strings::ui_report_doc_copied);
  const auto exported_label = UseString(::app::strings::ui_report_doc_exported);

  const auto copy_md = [markdown = doc.markdown, clipboard = app.Clipboard(), status, copied_label] {
    if (clipboard && clipboard->WriteText(markdown)) status = copied_label;
  };
  const auto export_md = [title = doc.title, markdown = doc.markdown, picker, cache,
                          tasks, busy, status, exported_label] {
    if (busy.Get() || !cache) return;
    busy = true;
    status = "";
    tasks.Launch([title, markdown, picker, cache = *cache, busy, status, exported_label]() -> Task<void> {
      const auto res = co_await ExportReportFileAsync(picker, cache,
          SafeFilenameStem(title) + ".md", markdown,
          "Markdown Document", "md", "text/markdown");
      busy = false;
      if (res == "OK") status = exported_label;
      else if (!res.empty()) status = res;
    });
  };
  const auto export_html = [doc, picker, cache,
                            tasks, busy, status, exported_label] {
    if (busy.Get() || !cache) return;
    busy = true;
    status = "";
    tasks.Launch([doc, picker, cache = *cache, busy, status, exported_label]() -> Task<void> {
      const auto html = BuildReportHtml(doc);
      const auto res = co_await ExportReportFileAsync(picker, cache,
          SafeFilenameStem(doc.title) + ".html", html,
          "HTML Report", "html", "text/html");
      busy = false;
      if (res == "OK") status = exported_label;
      else if (!res.empty()) status = res;
    });
  };

  std::vector<View> toolbar_actions{
      ProvideEnvironment(secondary, Button(::app::strings::ui_report_doc_copy_md)
          .OnClick(copy_md).Key("report-review-copy")),
  };
  if (picker && picker->CanSaveFiles()) {
    toolbar_actions.push_back(ProvideEnvironment(secondary, Button(::app::strings::ui_report_doc_export_md)
        .OnClick(export_md).With(Enabled(!busy.Get())).Key("report-review-export-md")));
    toolbar_actions.push_back(ProvideEnvironment(secondary, Button(::app::strings::ui_report_doc_export_html)
        .OnClick(export_html).With(Enabled(!busy.Get())).Key("report-review-export-html")));
  }

  auto header = Column{
      Row{
          Text(doc.title, TextRole::Title)
              .Style({Font::System(19.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
              .LineLimit(2).Overflow(TextOverflow::Ellipsis).With(Grow()),
          Text("v" + std::to_string(artifact.version), TextRole::Label)
              .Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.primary})
              .With(Padding(EdgeInsets::Symmetric(8.0F, 3.0F)), CornerRadius(999.0F),
                  Background(colors.primary_container)),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
      !doc.summary.empty()
          ? View{Text(doc.summary).Style({Font::System(13.5F), colors.on_surface_variant})}
          : View{},
      Flow(std::move(toolbar_actions)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
      !status->empty()
          ? View{Text(status.Get(), TextRole::Label).With(Foreground(colors.on_surface_variant))}
          : View{},
  }.With(Spacing(8.0F), Padding(EdgeInsets::Symmetric(16.0F, 12.0F)),
      Background(colors.surface_container_low), CrossAlign(CrossAxisAlignment::Stretch));

  const auto lines = SplitLines(doc.markdown);
  std::string displayed_markdown = doc.markdown;
  if (const auto idx = selected_section.Get(); idx && *idx < doc.sections.size()) {
    const auto& sec = doc.sections[*idx];
    displayed_markdown = SliceLines(lines, sec.line_start, sec.line_end);
  }

  auto parsed_md = markdown::ParseMarkdown(displayed_markdown, markdown::ParseOptions::GitHub());
  markdown::MarkdownOptions md_options{.style = ReportMarkdownStyle(theme), .selectable = true};

  std::vector<View> article_children{
      markdown::Markdown(parsed_md, std::move(md_options)),
  };
  if (!doc.sources.empty() && !selected_section.Get().has_value()) {
    std::vector<View> source_rows{
        Text(::app::strings::ui_report_doc_sources, TextRole::Title)
            .Style({Font::System(14.5F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
    };
    for (std::size_t i = 0; i < doc.sources.size(); ++i) {
      const auto& src = doc.sources[i];
      source_rows.push_back(Column{
          Text(std::to_string(i + 1) + ". " + src.title)
              .Style({Font::System(13.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
          Text(src.url, TextRole::Label)
              .Style({Font::System(12.0F), colors.on_surface_variant})
              .LineLimit(1).Overflow(TextOverflow::Ellipsis),
      }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }
    article_children.push_back(ProvideEnvironment(DividerStyle{colors.outline}, Divider()));
    article_children.push_back(Column(std::move(source_rows))
        .With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(12.0F, 10.0F)),
            CornerRadius(8.0F), Background(colors.surface_container_low),
            CrossAlign(CrossAxisAlignment::Stretch)));
  }

  auto article_pane = ScrollView(
      Column(std::move(article_children))
          .With(Spacing(14.0F), Padding(EdgeInsets::Symmetric(20.0F, 16.0F)),
              CrossAlign(CrossAxisAlignment::Stretch)))
      .With(Grow(), ScrollBar()).Key("report-review-article");

  auto toc_button = [&](StringVariant label, std::optional<std::size_t> index, int level, std::string key) {
    const bool active = selected_section.Get() == index;
    const float indent = level <= 1 ? 8.0F : level == 2 ? 12.0F : 22.0F;
    return Row{
        Text(std::move(label))
            .Style({Font::System(12.5F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Regular),
                    active ? colors.primary : colors.on_surface_variant})
            .LineLimit(2).Overflow(TextOverflow::Ellipsis).With(Grow()),
    }.OnClick([selected_section, index] { selected_section = index; })
        .With(Padding(EdgeInsets{.top = 6.0F, .right = 8.0F, .bottom = 6.0F, .left = indent}),
            CornerRadius(6.0F),
            Background(active ? colors.primary_container : Color::Transparent()),
            PointerCursor(PointerCursorKind::Hand),
            CrossAlign(CrossAxisAlignment::Center))
        .Key(std::move(key));
  };

  if (doc.sections.empty()) {
    return Column{
        std::move(header),
        ProvideEnvironment(DividerStyle{colors.outline}, Divider()),
        std::move(article_pane),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))
        .Key("report-review-" + artifact.id.value + "/" + std::to_string(artifact.version));
  }

  std::vector<View> toc_items{
      Text(::app::strings::ui_report_doc_outline, TextRole::Label)
          .Style({Font::System(12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface_variant})
          .With(Padding(EdgeInsets{.top = 4.0F, .right = 8.0F, .bottom = 4.0F, .left = 8.0F})),
      toc_button(::app::strings::ui_report_doc_all_sections, std::nullopt, 1, "report-toc-all"),
  };
  for (std::size_t i = 0; i < doc.sections.size(); ++i) {
    toc_items.push_back(toc_button(doc.sections[i].title, i, doc.sections[i].level,
        "report-toc-" + doc.sections[i].id));
  }

  if (wide) {
    auto toc_pane = ScrollView(
        Column(std::move(toc_items))
            .With(Spacing(2.0F), Padding(EdgeInsets::Symmetric(10.0F, 12.0F)),
                CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.width = 240.0F}, Background(colors.surface_container_low), ScrollBar())
        .Key("report-review-toc");
    return Column{
        std::move(header),
        ProvideEnvironment(DividerStyle{colors.outline}, Divider()),
        Row{
            std::move(toc_pane),
            ProvideEnvironment(DividerStyle{colors.outline}, Divider(Axis::Vertical)),
            std::move(article_pane),
        }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))
        .Key("report-review-" + artifact.id.value + "/" + std::to_string(artifact.version));
  }

  // Compact layout: horizontal section chips above article
  std::vector<View> compact_chips{
      toc_button(::app::strings::ui_report_doc_all_sections, std::nullopt, 1, "report-toc-all"),
  };
  for (std::size_t i = 0; i < doc.sections.size(); ++i) {
    compact_chips.push_back(toc_button(doc.sections[i].title, i, 1, "report-toc-" + doc.sections[i].id));
  }
  return Column{
      std::move(header),
      ProvideEnvironment(DividerStyle{colors.outline}, Divider()),
      Flow(std::move(compact_chips)).With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(12.0F, 8.0F))),
      ProvideEnvironment(DividerStyle{colors.outline}, Divider()),
      std::move(article_pane),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))
      .Key("report-review-" + artifact.id.value + "/" + std::to_string(artifact.version));
}

} // namespace

bool IsReportDocumentArtifact(const kit::ArtifactRef& ref) {
  return ref.id.value.starts_with(ReportDocumentArtifactPrefix);
}

std::vector<ReportSection> ExtractReportSections(std::string_view markdown) {
  const auto lines = SplitLines(markdown);
  std::vector<ReportSection> sections;
  bool in_fence = false;
  char fence_char = 0;
  std::size_t fence_len = 0;

  for (std::size_t i = 0; i < lines.size(); ++i) {
    char ch = 0;
    std::size_t len = 0;
    if (IsFenceLine(lines[i], ch, len)) {
      if (!in_fence) {
        in_fence = true;
        fence_char = ch;
        fence_len = len;
      } else if (ch == fence_char && len >= fence_len) {
        in_fence = false;
      }
      continue;
    }
    if (in_fence) continue;
    if (const auto heading = ParseAtxHeading(lines[i])) {
      if (heading->first <= 3) {
        sections.push_back(ReportSection{
            .id = "sec-" + std::to_string(sections.size() + 1),
            .level = heading->first,
            .title = heading->second,
            .line_start = i,
            .line_end = lines.size(),
        });
      }
    }
  }

  for (std::size_t i = 0; i < sections.size(); ++i) {
    std::size_t end = lines.size();
    for (std::size_t j = i + 1; j < sections.size(); ++j) {
      if (sections[j].level <= sections[i].level) {
        end = sections[j].line_start;
        break;
      }
    }
    sections[i].line_end = end;
  }

  return sections;
}

kit::AgentResult<ReportDocument> ParseReportDocument(const kit::JsonValue& data) {
  const auto json = EncodeJson(data);
  if (!json.is_object()) {
    return Fail<ReportDocument>(kit::ErrorCode::InvalidArgument, "Report document must be a JSON object.");
  }
  const auto title = Trim(json.value("title", std::string{}));
  if (title.empty() || title.size() > max_report_title_bytes) {
    return Fail<ReportDocument>(kit::ErrorCode::InvalidArgument, "Report title must be between 1 and 240 bytes.");
  }
  const auto summary = Trim(json.value("summary", std::string{}));
  if (summary.size() > max_report_summary_bytes) {
    return Fail<ReportDocument>(kit::ErrorCode::InvalidArgument, "Report summary exceeds 1200 bytes.");
  }
  const auto markdown = json.value("markdown", std::string{});
  if (Trim(markdown).empty() || markdown.size() > max_report_markdown_bytes) {
    return Fail<ReportDocument>(kit::ErrorCode::InvalidArgument, "Report markdown must be non-empty and under 256 KiB.");
  }

  ReportDocument doc;
  doc.title = title;
  doc.summary = summary;
  doc.markdown = markdown;
  doc.sections = ExtractReportSections(doc.markdown);

  if (const auto sources_it = json.find("sources"); sources_it != json.end()) {
    if (!sources_it->is_array() || sources_it->size() > max_report_sources) {
      return Fail<ReportDocument>(kit::ErrorCode::InvalidArgument, "Report sources must be an array of at most 64 entries.");
    }
    for (const auto& entry : *sources_it) {
      if (!entry.is_object()) continue;
      const auto src_title = Trim(entry.value("title", std::string{}));
      const auto src_url = Trim(entry.value("url", std::string{}));
      if (!src_title.empty() && !src_url.empty()) {
        doc.sources.push_back(ReportSource{src_title, src_url});
      }
    }
  }
  return kit::AgentResult<ReportDocument>::Success(std::move(doc));
}

std::string BuildReportHtml(const ReportDocument& document) {
  const auto sections = document.sections.empty() ? ExtractReportSections(document.markdown) : document.sections;
  const bool show_toc = sections.size() >= 2;
  const std::string body_html = RenderMarkdownBodyHtml(document.markdown, sections);

  std::string out;
  out.reserve(body_html.size() + 4096);
  out += "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n";
  out += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n";
  out += "<title>" + EscapeHtml(document.title) + "</title>\n<style>\n";
  out += ":root{--bg:#ffffff;--surface:#f6f7f9;--text:#181a1f;--muted:#5a6270;--border:#e2e6ec;--accent:#2b59c3;--code-bg:#f2f4f8;}\n";
  out += "@media (prefers-color-scheme:dark){:root{--bg:#121418;--surface:#1b1f26;--text:#e8ecf2;--muted:#9aa4b2;--border:#2b313c;--accent:#7aa2ff;--code-bg:#1a1e25;}}\n";
  out += "*{box-sizing:border-box;}body{margin:0;background:var(--bg);color:var(--text);font:15px/1.7 -apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,'PingFang SC','Microsoft YaHei',sans-serif;}\n";
  out += ".layout{max-width:1120px;margin:0 auto;padding:32px 24px;display:grid;gap:32px;grid-template-columns:";
  out += show_toc ? "240px minmax(0,1fr);" : "minmax(0,1fr);";
  out += "}\n";
  out += ".toc{position:sticky;top:24px;align-self:start;background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:16px;max-height:calc(100vh - 48px);overflow:auto;}\n";
  out += ".toc h2{margin:0 0 10px;font-size:12px;letter-spacing:.06em;text-transform:uppercase;color:var(--muted);}\n";
  out += ".toc a{display:block;padding:4px 0;color:var(--muted);text-decoration:none;font-size:13px;line-height:1.4;}\n";
  out += ".toc a:hover{color:var(--accent);}.toc a.lvl-3{padding-left:12px;font-size:12.5px;}\n";
  out += "header.doc-head{border-bottom:1px solid var(--border);padding-bottom:18px;margin-bottom:24px;}\n";
  out += "header.doc-head h1{margin:0 0 8px;font-size:28px;line-height:1.25;}\n";
  out += ".summary{margin:0;color:var(--muted);font-size:15px;}\n";
  out += "article h1,article h2,article h3{margin-top:28px;line-height:1.3;scroll-margin-top:20px;}\n";
  out += "article h2{border-bottom:1px solid var(--border);padding-bottom:6px;}\n";
  out += "article code{background:var(--code-bg);padding:2px 5px;border-radius:4px;font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:.9em;}\n";
  out += "article pre{background:var(--code-bg);border:1px solid var(--border);border-radius:8px;padding:14px 16px;overflow:auto;}\n";
  out += "article pre code{background:none;padding:0;}\n";
  out += "article blockquote{margin:16px 0;padding:10px 16px;border-left:3px solid var(--accent);background:var(--surface);border-radius:0 6px 6px 0;}\n";
  out += ".table-wrap{overflow:auto;margin:16px 0;}table{width:100%;border-collapse:collapse;font-size:14px;}\n";
  out += "th,td{border:1px solid var(--border);padding:8px 12px;text-align:left;}th{background:var(--surface);font-weight:600;}\n";
  out += ".sources{margin-top:32px;padding:16px 18px;background:var(--surface);border:1px solid var(--border);border-radius:10px;}\n";
  out += ".sources h2{margin:0 0 10px;font-size:15px;border:none;padding:0;}.sources ol{margin:0;padding-left:20px;}\n";
  out += ".sources li{margin:4px 0;}a{color:var(--accent);}\n";
  out += "@media (max-width:860px){.layout{grid-template-columns:minmax(0,1fr);}.toc{position:static;max-height:none;}}\n";
  out += "@media print{body{background:#fff;color:#000;}.toc{display:none;}.layout{display:block;padding:0;max-width:none;}}\n";
  out += "</style>\n</head>\n<body>\n<div class=\"layout\">\n";

  if (show_toc) {
    out += "<nav class=\"toc\" aria-label=\"Outline\"><h2>Outline</h2>\n";
    for (const auto& sec : sections) {
      out += "<a class=\"lvl-" + std::to_string(sec.level) + "\" href=\"#" + EscapeHtml(sec.id) + "\">" +
             EscapeHtml(sec.title) + "</a>\n";
    }
    out += "</nav>\n";
  }

  out += "<main>\n<header class=\"doc-head\">\n<h1>" + EscapeHtml(document.title) + "</h1>\n";
  if (!document.summary.empty()) {
    out += "<p class=\"summary\">" + EscapeHtml(document.summary) + "</p>\n";
  }
  out += "</header>\n<article>\n";
  out += body_html;
  out += "</article>\n";

  if (!document.sources.empty()) {
    out += "<section class=\"sources\"><h2>References</h2><ol>\n";
    for (const auto& src : document.sources) {
      out += "<li>";
      if (IsSafeHref(src.url)) {
        out += "<a href=\"" + EscapeHtml(src.url) + "\" target=\"_blank\" rel=\"noopener noreferrer\">" +
               EscapeHtml(src.title) + "</a>";
      } else {
        out += EscapeHtml(src.title) + " (" + EscapeHtml(src.url) + ")";
      }
      out += "</li>\n";
    }
    out += "</ol></section>\n";
  }

  out += "</main>\n</div>\n</body>\n</html>\n";
  return out;
}

kit::ArtifactStore WithReportDocumentArtifacts(kit::ArtifactStore fallback, File directory) {
  auto preview = [fallback = std::move(fallback.preview), directory](
      kit::ArtifactResolveRequest request) -> kit::Async<kit::ArtifactPreview> {
    if (!IsReportDocumentArtifact(request.artifact)) co_return co_await fallback(std::move(request));
    const auto file = ReportJsonFile(directory, request.storage_handle);
    if (!file) co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "Report document is unavailable.");
    const auto raw = co_await file->ReadStringAsync();
    if (!raw.Succeeded()) co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::NotFound, "Report document file is missing.");
    try {
      auto structured = DecodeJson(Json::parse(raw.Value()));
      auto parsed = ParseReportDocument(structured);
      if (!parsed.Succeeded()) co_return kit::AgentResult<kit::ArtifactPreview>::Failure(parsed.Error());
      co_return kit::AgentResult<kit::ArtifactPreview>::Success({
          .artifact = request.artifact,
          .structured = std::move(structured),
          .summary = !parsed->summary.empty() ? parsed->summary : parsed->title,
      });
    } catch (const Json::exception&) {
      co_return Fail<kit::ArtifactPreview>(kit::ErrorCode::InvalidState, "Saved report document is corrupted.");
    }
  };
  return {
      .preview = preview,
      .open = [fallback = std::move(fallback.open), directory](
          kit::ArtifactResolveRequest request) -> kit::Async<AsyncInputStream> {
        if (!IsReportDocumentArtifact(request.artifact)) co_return co_await fallback(std::move(request));
        const auto md = ReportMarkdownFile(directory, request.storage_handle);
        if (!md) co_return Fail<AsyncInputStream>(kit::ErrorCode::NotFound, "Report document is unavailable.");
        auto stream = co_await md->OpenReadAsync();
        if (!stream.Succeeded()) co_return Fail<AsyncInputStream>(kit::ErrorCode::NotFound, "Report markdown file is missing.");
        co_return kit::AgentResult<AsyncInputStream>::Success(std::move(stream).Value());
      },
      .selection = [preview, fallback = std::move(fallback.selection)](
          kit::ArtifactSelectionRequest request) -> kit::Async<std::string> {
        if (!IsReportDocumentArtifact(request.resource.artifact)) {
          if (fallback) co_return co_await fallback(std::move(request));
          co_return Fail<std::string>(kit::ErrorCode::Unsupported, "The artifact has no text selection adapter.");
        }
        auto loaded = co_await preview(std::move(request.resource));
        if (!loaded.Succeeded() || !loaded->structured) {
          co_return Fail<std::string>(kit::ErrorCode::NotFound, "Report document is unavailable.");
        }
        auto parsed = ParseReportDocument(*loaded->structured);
        if (!parsed.Succeeded()) co_return kit::AgentResult<std::string>::Failure(parsed.Error());
        const auto& doc = parsed.Value();
        std::string text;
        if (request.parts.empty()) {
          text = doc.markdown;
        } else {
          const auto lines = SplitLines(doc.markdown);
          for (const auto& part : request.parts) {
            const auto found = std::ranges::find(doc.sections, part.value, &ReportSection::id);
            if (found == doc.sections.end()) {
              co_return Fail<std::string>(kit::ErrorCode::NotFound, "Selected report section is unavailable.");
            }
            if (!text.empty()) text += "\n\n";
            text += SliceLines(lines, found->line_start, found->line_end);
          }
        }
        if (text.size() > request.byte_limit) {
          co_return Fail<std::string>(kit::ErrorCode::BudgetExceeded, "Selected report text exceeds its byte limit.");
        }
        co_return kit::AgentResult<std::string>::Success(std::move(text));
      },
      .resolve_staged_attachment = std::move(fallback.resolve_staged_attachment),
  };
}

kit::AgentResult<void> RegisterReportDocumentTools(
    const std::shared_ptr<kit::AgentRuntime>& runtime, File directory) {
  std::weak_ptr<kit::AgentRuntime> owner = runtime;
  return runtime->RegisterTool({
      .id = PublishReportDocument,
      .version = 1,
      .description = "Publish a structured long-form Markdown report, analysis, or specification as a reviewable, "
                     "versioned deliverable card with an auto-generated outline and Markdown/HTML export.",
      .input_schema = PublishReportSchema(),
      .effect = kit::ToolEffect::StageArtifact,
      .prepare = [owner](kit::ToolPrepareContext context, kit::ToolRequest request) -> kit::Async<kit::PreparedChange> {
        auto parsed = ParseReportDocument(request.arguments);
        if (!parsed.Succeeded()) co_return kit::AgentResult<kit::PreparedChange>::Failure(parsed.Error());
        auto payload = EncodeJson(request.arguments);
        std::optional<kit::ArtifactRef> base;
        if (const auto base_it = payload.find("base_artifact_id");
            base_it != payload.end() && base_it->is_string() && !base_it->get_ref<const std::string&>().empty()) {
          const auto base_id = base_it->get<std::string>();
          if (!base_id.starts_with(ReportDocumentArtifactPrefix) || !SafeHandle(base_id)) {
            co_return Fail<kit::PreparedChange>(kit::ErrorCode::InvalidArgument, "Invalid base_artifact_id.");
          }
          const auto rt = owner.lock();
          if (!rt || !context.actor.session) {
            co_return Fail<kit::PreparedChange>(kit::ErrorCode::RuntimeClosed, "Report session is unavailable.");
          }
          auto opened = co_await rt->Sessions().OpenAsync(*context.actor.session);
          if (!opened.Succeeded()) co_return kit::AgentResult<kit::PreparedChange>::Failure(opened.Error());
          const auto snap = opened.Value()->Snapshot();
          if (!snap) co_return Fail<kit::PreparedChange>(kit::ErrorCode::PermissionDenied, "Conversation is unavailable.");
          kit::Revision latest = 0;
          for (const auto& ref : snap->artifacts) {
            if (ref.id.value == base_id && ref.version > latest) latest = ref.version;
          }
          if (latest == 0) {
            co_return Fail<kit::PreparedChange>(kit::ErrorCode::NotFound, "Base report artifact was not found in this conversation.");
          }
          base = kit::ArtifactRef{{base_id}, latest};
        }
        Json plan_data = ReportDocumentToJson(parsed.Value());
        if (base) {
          plan_data["base_id"] = base->id.value;
          plan_data["base_version"] = base->version;
        }
        kit::PreparedChange plan{
            .preview = {.title = "Publish report", .summary = parsed->title},
            .execution_data = DecodeJson(plan_data),
        };
        if (base) plan.inputs.push_back({*base});
        co_return kit::AgentResult<kit::PreparedChange>::Success(std::move(plan));
      },
      .execute = [directory](kit::ToolContext context, kit::PreparedToolCall call) -> kit::Async<kit::ToolExecutionResult> {
        auto parsed = ParseReportDocument(call.change.execution_data);
        if (!parsed.Succeeded()) co_return kit::AgentResult<kit::ToolExecutionResult>::Failure(parsed.Error());
        const auto& doc = parsed.Value();
        const auto raw_plan = EncodeJson(call.change.execution_data);
        std::optional<kit::ArtifactRef> base;
        if (raw_plan.contains("base_id") && raw_plan.contains("base_version")) {
          base = kit::ArtifactRef{{raw_plan.at("base_id").get<std::string>()},
                                  raw_plan.at("base_version").get<kit::Revision>()};
        }
        const auto handle = context.CallId().value;
        const auto json_file = ReportJsonFile(directory, handle);
        const auto md_file = ReportMarkdownFile(directory, handle);
        if (!json_file || !md_file || !co_await directory.CreateDirectoriesAsync()) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure,
              "Could not open the report storage directory.");
        }
        const auto json_bytes = ReportDocumentToJson(doc).dump();
        if (!co_await json_file->WriteStringAsync(json_bytes) ||
            !co_await md_file->WriteStringAsync(doc.markdown)) {
          co_return Fail<kit::ToolExecutionResult>(kit::ErrorCode::ProviderFailure,
              "Could not save the report document.");
        }
        const kit::ArtifactId artifact_id = base
            ? base->id
            : kit::ArtifactId{std::string(ReportDocumentArtifactPrefix) + handle};
        const kit::Revision next_version = base ? base->version + 1 : 1;
        kit::ArtifactDraft draft{
            .id = artifact_id,
            .expected_latest = base ? std::optional{base->version} : std::nullopt,
            .type = std::string(ReportDocumentArtifactType),
            .name = doc.title,
            .storage_handle = handle,
            .size_bytes = json_bytes.size(),
        };
        if (base) draft.dependencies.push_back({.input = {*base}});
        for (const auto& sec : doc.sections) {
          draft.parts.push_back({{sec.id}, sec.title});
        }
        std::vector<kit::ArtifactDraft> drafts;
        drafts.push_back(std::move(draft));
        co_return kit::AgentResult<kit::ToolExecutionResult>::Success({
            .outcome = kit::ToolOutcome::Succeeded,
            .model_value = DecodeJson(Json{
                {"artifact_id", artifact_id.value},
                {"version", next_version},
                {"title", doc.title},
                {"section_count", doc.sections.size()},
            }),
            .new_artifacts = std::move(drafts),
        });
      },
  });
}

View RenderReportDocumentInline(kit::ArtifactRef artifact, std::shared_ptr<kit::AgentRuntime> runtime,
                                kit::Revision access_revision, std::function<void()> open_review) {
  return ReportDocumentInlineView(std::move(artifact), std::move(runtime), access_revision, std::move(open_review));
}

View RenderReportDocumentReview(const kit::ArtifactPreview& preview) {
  if (!preview.structured) {
    return Text(::app::strings::ui_report_doc_unavailable);
  }
  auto parsed = ParseReportDocument(*preview.structured);
  if (!parsed.Succeeded()) {
    return Text(parsed.Error().message);
  }
  return ReportDocumentReviewView(preview.artifact, std::move(parsed).Value());
}

} // namespace agentkit_preview
