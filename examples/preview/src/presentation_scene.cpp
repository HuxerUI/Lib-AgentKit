#include "presentation.h"

#include <huxerui/data.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace agentkit_preview {
using namespace huxerui;
namespace {

const PresentationChart octoverse{
    "GitHub contributions (100 million)", "GitHub Octoverse 2025",
    "https://github.blog/news-insights/octoverse/octoverse-a-new-developer-joins-github-every-second-as-ai-leads-typescript-to-1/",
    {{"2024 (~)", 10.0}, {"2025", 11.28}}};

std::string_view Trim(std::string_view line) {
  const auto start = line.find_first_not_of(" \t\r");
  if (start == line.npos) return {};
  return line.substr(start, line.find_last_not_of(" \t\r") - start + 1);
}

std::optional<std::pair<std::string_view, std::string_view>> Cells(std::string_view row) {
  if (!row.starts_with('|') || !row.ends_with('|') || row.size() < 4) return {};
  row = row.substr(1, row.size() - 2);
  const auto divider = row.find('|');
  if (divider == row.npos || row.find('|', divider + 1) != row.npos) return {};
  const auto label = Trim(row.substr(0, divider));
  const auto value = Trim(row.substr(divider + 1));
  if (label.empty() || value.empty() || label.size() > 96 || value.size() > 96) return {};
  return std::pair{label, value};
}

bool Separator(std::string_view cell) {
  return cell.find('-') != cell.npos && cell.find_first_not_of(":-") == cell.npos;
}

float TextWidthInEm(std::string_view text) {
  float width = 0;
  for (unsigned char byte : text) {
    if (byte < 0x80) width += byte == ' ' ? 0.3F : 0.56F;
    else if (byte >= 0xC0) width += 1.0F;
  }
  return std::max(1.0F, width);
}

bool MentionsOpenSourceTopic(std::string_view topic) {
  std::string lower;
  lower.reserve(topic.size());
  for (unsigned char ch : topic) lower.push_back(static_cast<char>(std::tolower(ch)));
  return lower.find("github") != std::string::npos || lower.find("octoverse") != std::string::npos ||
      lower.find("open source") != std::string::npos || lower.find("open-source") != std::string::npos ||
      topic.find("\xe5\xbc\x80\xe6\xba\x90") != std::string_view::npos;
}

SlideRect PreviewRect(SlideRect emu) {
  constexpr auto unit = PresentationWidth / 1280;
  return {emu.x / unit, emu.y / unit, std::max(1, emu.width / unit), std::max(1, emu.height / unit)};
}

SlideScene ComposeClassicSlide(const PresentationOutline& outline, std::size_t page, SlideLayout layout, bool has_screenshot) {
  const auto& slide = outline.slides[page];
  const auto palette = ResolvePresentationPalette(outline.theme, true);
  const bool cover = layout == SlideLayout::Cover;
  const auto accent = cover ? palette.cover_accent : palette.accent;
  const auto title_ink = cover ? palette.dark_ink : palette.ink;
  const auto body_ink = cover ? palette.dark_muted : palette.muted;
  SlideScene result{.background = cover ? palette.dark_bg : palette.background};
  const auto shape = [&](SlideRect bounds, unsigned color, SlideShape form = SlideShape::Rectangle, int radius = 0) {
    result.elements.push_back({.bounds = PreviewRect(bounds), .shape = form, .color = color, .corner_radius = radius});
  };
  const auto text = [&](SlideRect bounds, const std::string& value, int size, unsigned color, bool bold = false,
                        std::optional<std::size_t> excerpt = {}, bool vertically_centered = false) {
    result.elements.push_back({.bounds = PreviewRect(bounds), .shape = SlideShape::Text, .color = color,
        .text = value, .size = size, .bold = bold, .excerpt = excerpt, .vertically_centered = vertically_centered});
  };
  shape({880000, 587000, 46000, 250000}, accent);
  if (cover) {
    shape({8350000, 1870000, 2870000, 2870000}, 0x1D4B48, SlideShape::Circle);
    shape({8670000, 2190000, 2230000, 2230000}, palette.dark_bg, SlideShape::Circle);
    shape({9330000, 2850000, 910000, 910000}, 0x265A51, SlideShape::Circle);
    shape({10590000, 2120000, 460000, 460000}, accent, SlideShape::Circle);
  } else {
    shape({880000, 2350000, 10432000, 18000}, palette.line);
  }
  text({1050000, 573000, 10200000, 430000}, outline.title, 17, accent, true);
  text({880000, cover ? 2020000 : 1110000, cover ? 7250000 : 10432000, cover ? 1550000 : 1170000},
      slide.title, cover ? 61 : 44, title_ink, true, 0);

  const auto count = static_cast<int>(slide.bullets.size());
  if (layout == SlideLayout::List || cover) {
    const auto y = cover ? 3690000 : 2680000;
    const auto width = has_screenshot ? 3650000 : cover ? 7020000 : 10100000;
    const auto step = std::min(650000, (cover ? 1600000 : 3560000) / std::max(1, count));
    for (int i = 0; i < count; ++i) {
      const auto top = y + i * step;
      if (!cover) text({880000, top, 235000, step - 55000}, "\xe2\x80\xa2", 22, accent);
      const auto indent = cover ? 0 : 282000;
      text({880000 + indent, top, width - indent, step - 55000}, slide.bullets[i],
          cover ? 28 : has_screenshot ? 23 : 27, body_ink, false, i + 1);
    }
    if (has_screenshot) result.screenshot = PreviewRect({4870000, 2440000, 6390000, 3970000});
    return result;
  }

  const bool flow = layout == SlideLayout::Flow;
  for (int i = 0; i < count; ++i) {
    const auto card = ClassicDiagramCard(layout, count, i);
    const bool alternate = layout == SlideLayout::Comparison && i == 1;
    const bool compact = slide.bullets[i].size() > 72;
    const auto size = flow && count > 2 ? (compact ? 22 : 26) : (compact ? 25 : 29);
    shape(card, alternate ? palette.surface_alt : palette.surface, SlideShape::Rectangle, 10);
    if (!flow)
      shape({card.x + 185000, card.y + 115000, 280000, 46000}, alternate ? palette.accent_alt : palette.accent);
    text({card.x + 205000, card.y + 130000, card.width - 410000, card.height - 260000}, slide.bullets[i], size,
        alternate ? 0x273B5D : 0x163C36, !compact, i + 1, true);
    if (flow && i + 1 < count)
      shape({card.x + card.width + 70000, card.y + card.height / 2 - 61000, 240000, 122000}, palette.accent, SlideShape::RightArrow);
  }
  return result;
}

double LinearChannel(unsigned byte) {
  const double c = static_cast<double>(byte) / 255.0;
  return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double RelativeLuminance(unsigned rgb) {
  return 0.2126 * LinearChannel((rgb >> 16) & 0xFF) +
         0.7152 * LinearChannel((rgb >> 8) & 0xFF) +
         0.0722 * LinearChannel(rgb & 0xFF);
}

double ContrastRatio(unsigned a, unsigned b) {
  const double la = RelativeLuminance(a);
  const double lb = RelativeLuminance(b);
  const double hi = std::max(la, lb);
  const double lo = std::min(la, lb);
  return (hi + 0.05) / (lo + 0.05);
}

unsigned BlendRgb(unsigned a, unsigned b, double weight_b) {
  const auto mix = [weight_b](unsigned x, unsigned y) -> unsigned {
    const double v = static_cast<double>(x) * (1.0 - weight_b) + static_cast<double>(y) * weight_b;
    return static_cast<unsigned>(std::clamp(std::lround(v), 0L, 255L));
  };
  return (mix((a >> 16) & 0xFF, (b >> 16) & 0xFF) << 16) |
         (mix((a >> 8) & 0xFF, (b >> 8) & 0xFF) << 8) |
         mix(a & 0xFF, b & 0xFF);
}

unsigned EnsureReadableText(unsigned candidate, unsigned bg) {
  if (ContrastRatio(candidate, bg) >= 4.5) return candidate;
  const unsigned light = 0xF8FAFC;
  const unsigned dark = 0x0F172A;
  return ContrastRatio(light, bg) >= ContrastRatio(dark, bg) ? light : dark;
}

unsigned EnsureVisibleAccent(unsigned candidate, unsigned bg) {
  if (ContrastRatio(candidate, bg) >= 2.4) return candidate;
  const bool bg_dark = RelativeLuminance(bg) < 0.30;
  return BlendRgb(candidate, bg_dark ? 0xFFFFFF : 0x0F172A, 0.55);
}

} // namespace

std::optional<unsigned> ParseHexColor(std::string_view text) {
  text = Trim(text);
  if (text.starts_with('#')) text.remove_prefix(1);
  if (text.size() != 6) return std::nullopt;
  unsigned value = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, 16);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
  return value & 0xFFFFFFU;
}

std::string FormatHexColor(unsigned rgb) {
  char buffer[8];
  std::snprintf(buffer, sizeof(buffer), "#%06X", rgb & 0xFFFFFFU);
  return buffer;
}

std::string_view CoverStyleName(CoverStyle style) {
  switch (style) {
  case CoverStyle::Bold: return "bold";
  case CoverStyle::Split: return "split";
  case CoverStyle::Editorial: return "editorial";
  case CoverStyle::Band: return "band";
  case CoverStyle::Frame: return "frame";
  case CoverStyle::Minimal: return "minimal";
  }
  return "bold";
}

std::optional<CoverStyle> ParseCoverStyle(std::string_view name) {
  if (name == "bold") return CoverStyle::Bold;
  if (name == "split") return CoverStyle::Split;
  if (name == "editorial") return CoverStyle::Editorial;
  if (name == "band") return CoverStyle::Band;
  if (name == "frame") return CoverStyle::Frame;
  if (name == "minimal") return CoverStyle::Minimal;
  return std::nullopt;
}

std::string_view DeckFontStyleName(DeckFontStyle style) {
  switch (style) {
  case DeckFontStyle::Sans: return "sans";
  case DeckFontStyle::Serif: return "serif";
  case DeckFontStyle::Mono: return "mono";
  }
  return "sans";
}

std::optional<DeckFontStyle> ParseDeckFontStyle(std::string_view name) {
  if (name == "sans") return DeckFontStyle::Sans;
  if (name == "serif") return DeckFontStyle::Serif;
  if (name == "mono") return DeckFontStyle::Mono;
  return std::nullopt;
}

std::string_view SlideChartKindName(SlideChartKind kind) {
  switch (kind) {
  case SlideChartKind::Bar: return "bar";
  case SlideChartKind::HorizontalBar: return "horizontal_bar";
  case SlideChartKind::Line: return "line";
  case SlideChartKind::Pie: return "pie";
  }
  return "bar";
}

std::optional<SlideChartKind> ParseSlideChartKind(std::string_view name) {
  if (name == "bar") return SlideChartKind::Bar;
  if (name == "horizontal_bar") return SlideChartKind::HorizontalBar;
  if (name == "line") return SlideChartKind::Line;
  if (name == "pie") return SlideChartKind::Pie;
  return std::nullopt;
}

std::pair<std::string_view, std::string_view> DeckFontFamilies(DeckFontStyle style) {
  switch (style) {
  case DeckFontStyle::Serif: return {"Georgia", "Georgia"};
  case DeckFontStyle::Mono: return {"Consolas", "Aptos"};
  case DeckFontStyle::Sans:
  default: return {"Aptos", "Aptos"};
  }
}

PresentationPalette BuildCustomPalette(std::string name, unsigned background, unsigned surface, unsigned ink,
                                       unsigned accent, unsigned accent_alt, unsigned cover_bg,
                                       CoverStyle cover_style, DeckFontStyle font_style) {
  const bool dark = RelativeLuminance(background) < 0.30;
  const unsigned safe_ink = EnsureReadableText(ink, background);
  unsigned safe_surface = surface;
  if (ContrastRatio(safe_surface, background) < 1.08 || ContrastRatio(safe_ink, safe_surface) < 4.0) {
    safe_surface = BlendRgb(background, safe_ink, dark ? 0.08 : 0.06);
  }
  const unsigned surface_alt = BlendRgb(safe_surface, accent_alt, dark ? 0.14 : 0.10);
  const unsigned muted = BlendRgb(safe_ink, background, 0.36);
  const unsigned line = BlendRgb(background, safe_ink, dark ? 0.22 : 0.16);
  const unsigned safe_accent = EnsureVisibleAccent(accent, background);
  const unsigned safe_accent_alt = EnsureVisibleAccent(accent_alt, background);
  const unsigned dark_ink = EnsureReadableText(RelativeLuminance(cover_bg) < 0.35 ? 0xF8FAFC : 0x0F172A, cover_bg);
  const unsigned dark_muted = BlendRgb(dark_ink, cover_bg, 0.28);
  const unsigned cover_accent = EnsureVisibleAccent(accent, cover_bg);
  return {
      .background = background,
      .surface = safe_surface,
      .surface_alt = surface_alt,
      .dark_bg = cover_bg,
      .dark_ink = dark_ink,
      .dark_muted = dark_muted,
      .ink = safe_ink,
      .muted = muted,
      .accent = safe_accent,
      .accent_alt = safe_accent_alt,
      .line = line,
      .link = safe_accent,
      .cover_accent = cover_accent,
      .dark = dark,
      .name = std::move(name),
      .cover_style = cover_style,
      .font_style = font_style,
  };
}

PresentationPalette ResolveDeckPalette(const PresentationOutline& outline, bool classic) {
  if (outline.custom_palette) return *outline.custom_palette;
  return ResolvePresentationPalette(outline.theme, classic);
}

PresentationPalette ResolvePresentationPalette(std::optional<PresentationTheme> theme, bool classic) {
  const auto chosen = theme.value_or(classic ? PresentationTheme::Emerald : PresentationTheme::Editorial);
  switch (chosen) {
  case PresentationTheme::Midnight:
    return {
        .background = 0x0B1020, .surface = 0x141C33, .surface_alt = 0x182542,
        .dark_bg = 0x070B16, .dark_ink = 0xF8FAFC, .dark_muted = 0x94A3B8,
        .ink = 0xF1F5F9, .muted = 0x94A3B8,
        .accent = 0x6366F1, .accent_alt = 0x22D3EE, .line = 0x243152, .link = 0x38BDF8,
        .cover_accent = 0x38BDF8, .dark = true, .cover_style = CoverStyle::Bold};
  case PresentationTheme::Cobalt:
    return {
        .background = 0xF5F8FC, .surface = 0xEAF1FB, .surface_alt = 0xE1ECF8,
        .dark_bg = 0x0F2557, .dark_ink = 0xF8FAFC, .dark_muted = 0xBFDBFE,
        .ink = 0x0F172A, .muted = 0x475569,
        .accent = 0x2563EB, .accent_alt = 0x0EA5E9, .line = 0xCBD5E1, .link = 0x1D4ED8,
        .cover_accent = 0x38BDF8, .dark = false, .cover_style = CoverStyle::Split};
  case PresentationTheme::Sunset:
    return {
        .background = 0xFFF8F4, .surface = 0xFDEEE7, .surface_alt = 0xFCE7F3,
        .dark_bg = 0x241226, .dark_ink = 0xFFF7ED, .dark_muted = 0xFBCFE8,
        .ink = 0x29151E, .muted = 0x6B4A58,
        .accent = 0xE11D48, .accent_alt = 0xEA580C, .line = 0xE8D2C8, .link = 0xBE123C,
        .cover_accent = 0xFB7185, .dark = false, .cover_style = CoverStyle::Band};
  case PresentationTheme::Slate:
    return {
        .background = 0xFAFAFB, .surface = 0xEFEFF3, .surface_alt = 0xE6E7F2,
        .dark_bg = 0x141418, .dark_ink = 0xFAFAFA, .dark_muted = 0xA1A1AA,
        .ink = 0x111114, .muted = 0x52525B,
        .accent = 0x18181B, .accent_alt = 0x4F46E5, .line = 0xD4D4D8, .link = 0x4338CA,
        .cover_accent = 0x818CF8, .dark = false, .cover_style = CoverStyle::Frame};
  case PresentationTheme::Emerald:
    return {
        .background = 0xF7F9F7, .surface = 0xEAF1EE, .surface_alt = 0xE8EEF8,
        .dark_bg = 0x102C2C, .dark_ink = 0xF6FBF9, .dark_muted = 0xC9E2D9,
        .ink = 0x172B30, .muted = 0x33474B,
        .accent = 0x166F62, .accent_alt = 0x5374AC, .line = 0xD1DEDA, .link = 0x176E8C,
        .cover_accent = 0x8DE2C6, .dark = false, .cover_style = CoverStyle::Minimal};
  case PresentationTheme::Editorial:
  default:
    return {
        .background = 0xF5EFE3, .surface = 0xECE4D4, .surface_alt = 0xE6DED2,
        .dark_bg = 0x25211E, .dark_ink = 0xFAF3E8, .dark_muted = 0xD6CBB8,
        .ink = 0x221F1B, .muted = 0x655D54,
        .accent = 0xB63A29, .accent_alt = 0x176E8C, .line = 0xCCBFAF, .link = 0x176E8C,
        .cover_accent = 0xEE6951, .dark = false, .cover_style = CoverStyle::Editorial};
  }
}

std::string_view PresentationThemeName(PresentationTheme theme) {
  switch (theme) {
  case PresentationTheme::Midnight: return "midnight";
  case PresentationTheme::Cobalt: return "cobalt";
  case PresentationTheme::Editorial: return "editorial";
  case PresentationTheme::Emerald: return "emerald";
  case PresentationTheme::Sunset: return "sunset";
  case PresentationTheme::Slate: return "slate";
  }
  return "editorial";
}

std::optional<PresentationTheme> ParsePresentationTheme(std::string_view name) {
  if (name == "midnight") return PresentationTheme::Midnight;
  if (name == "cobalt") return PresentationTheme::Cobalt;
  if (name == "editorial") return PresentationTheme::Editorial;
  if (name == "emerald") return PresentationTheme::Emerald;
  if (name == "sunset") return PresentationTheme::Sunset;
  if (name == "slate") return PresentationTheme::Slate;
  return std::nullopt;
}

std::string PresentationImageDirection(const PresentationOutline& outline) {
  if (outline.custom_palette) {
    const auto& p = *outline.custom_palette;
    return std::string("Presentation visual only. Cohesive art direction matching a ") +
        (p.dark ? "dark-mode" : "light-mode") + " deck palette" +
        (p.name.empty() ? std::string{} : " (" + p.name + ")") +
        " with background " + FormatHexColor(p.background) + ", primary accent " + FormatHexColor(p.accent) +
        ", secondary accent " + FormatHexColor(p.accent_alt) +
        ". Clean modern composition, full bleed, no text, no logos or watermarks.";
  }
  switch (outline.theme.value_or(PresentationTheme::Editorial)) {
  case PresentationTheme::Midnight:
    return "Presentation visual only. Sleek dark-mode keynote art with subtle indigo and cyan lighting, crisp depth, full bleed, no text, no logos or watermarks.";
  case PresentationTheme::Cobalt:
    return "Presentation visual only. Modern clean corporate product photography or architectural illustration in cool cobalt and daylight tones, full bleed, no text, no logos or watermarks.";
  case PresentationTheme::Sunset:
    return "Presentation visual only. Expressive contemporary creative artwork with warm coral, amber and plum tones, rich lighting, full bleed, no text, no logos or watermarks.";
  case PresentationTheme::Slate:
    return "Presentation visual only. Minimalist Swiss gallery photography or monochrome geometric art with subtle accent light, full bleed, no text, no logos or watermarks.";
  case PresentationTheme::Emerald:
    return "Presentation visual only. Fresh modern studio visual with natural pine, sage and crisp daylight tones, full bleed, no text, no logos or watermarks.";
  case PresentationTheme::Editorial:
  default:
    return "Presentation visual only. Refined editorial artwork with warm paper tones and clean composition, full bleed, no text, no logos or watermarks.";
  }
}

std::optional<PresentationChart> ReadSuppliedChart(std::string_view text) {
  std::istringstream stream{std::string(text)};
  std::string input;
  PresentationChart chart;
  while (std::getline(stream, input)) {
    const auto source = Trim(input);
    constexpr std::string_view english = "Source:";
    constexpr std::string_view chinese = "\xe6\x9d\xa5\xe6\xba\x90\xef\xbc\x9a";
    const auto prefix = source.starts_with(english) ? english : source.starts_with(chinese) ? chinese : std::string_view{};
    if (prefix.empty()) continue;
    const auto url = Trim(source.substr(prefix.size()));
    const auto uri = Uri::Parse(url);
    if (!uri || uri->Scheme() != "https" || !uri->Authority() || uri->Authority()->empty() ||
        uri->Authority()->find('@') != std::string_view::npos || url.size() > 400) return {};
    chart.source = std::string(*uri->Authority());
    chart.url = url;
    break;
  }
  if (chart.url.empty()) return {};
  while (std::getline(stream, input)) {
    const auto header = Cells(Trim(input));
    if (!header) continue;
    chart.unit = header->second;
    if (!std::getline(stream, input)) return {};
    const auto separator = Cells(Trim(input));
    if (!separator || !Separator(separator->first) || !Separator(separator->second)) return {};
    while (std::getline(stream, input)) {
      const auto row = Trim(input);
      if (!row.starts_with('|')) break;
      const auto cells = Cells(row);
      if (!cells || chart.points.size() >= 8) return {};
      double value = 0.0;
      const auto numeric = cells->second;
      const auto parsed = std::from_chars(numeric.data(), numeric.data() + numeric.size(), value);
      if (parsed.ec != std::errc{} || parsed.ptr != numeric.data() + numeric.size() || !std::isfinite(value) ||
          std::abs(value) > 1e12 || std::ranges::find(chart.points, cells->first, &std::pair<std::string, double>::first) != chart.points.end())
        return {};
      chart.points.emplace_back(cells->first, value);
    }
    if (chart.points.size() >= 2) return chart;
    return {};
  }
  return {};
}

const PresentationChart* ChartFor(const PresentationOutline& outline, const SlideOutline& slide) {
  if (slide.layout != SlideLayout::Chart) return nullptr;
  if (slide.chart && slide.chart->points.size() >= 2) return &*slide.chart;
  if (!slide.media) return nullptr;
  if (*slide.media == OctoverseData) return &octoverse;
  if (*slide.media == UserChartData && outline.supplied_data) return &*outline.supplied_data;
  return nullptr;
}

PresentationChartAxis ChartAxis(const PresentationChart& chart) {
  const auto [min_value, max_value] = std::ranges::minmax_element(chart.points, {},
      &std::pair<std::string, double>::second);
  const auto low = std::min(0.0, min_value->second);
  const auto high = std::max(0.0, max_value->second);
  const auto range = high - low;
  if (range < 1e-100) return {0, 1, 1};
  const auto magnitude = std::pow(10.0, std::floor(std::log10(range / 5)));
  const auto relative = range / (5 * magnitude);
  const auto step = magnitude * (relative <= 1 ? 1 : relative <= 2 ? 2 : relative <= 5 ? 5 : 10);
  return {std::floor(low / step) * step, std::ceil(high / step) * step, step};
}

std::string DescribePresentationData(const std::optional<PresentationChart>& supplied, std::string_view topic) {
  const bool include_octoverse = !topic.empty() && MentionsOpenSourceTopic(topic);
  if (!supplied && !include_octoverse) {
    return "\nNo external chart dataset is preloaded for this topic. "
           "Use layout chart ONLY when concrete numbers are present in the user's request or attached sources "
           "(populate slide.chart with kind bar/horizontal_bar/line/pie and exact points). "
           "Never fabricate statistics; otherwise use table, metrics, comparison, cards, timeline, flow, quote, code, section, editorial, or list.\n";
  }
  std::string result = "\nAvailable chart datasets (media selects the dataset ID; use only when relevant):\n";
  if (include_octoverse) {
    result += "github-octoverse-2025: GitHub Octoverse 2025; contributions to GitHub public and open-source repositories. "
              "2024 approximately 10 hundred million; 2025 11.28 hundred million. Scope is GitHub, not all open source.\n";
  }
  if (supplied) {
    result += "user-provided-data: " + supplied->unit + ", from the user-supplied table attributed to " + supplied->url + ".\n";
    for (const auto& [name, value] : supplied->points) result += name + ": " + std::to_string(value) + "\n";
  }
  return result;
}

SlideRect ClassicDiagramCard(SlideLayout layout, int count, int index) {
  const bool flow = layout == SlideLayout::Flow;
  const int columns = flow ? count : 2;
  const int gap = flow ? 380000 : 290000;
  const int width = (10432000 - gap * (columns - 1)) / columns;
  const int height = !flow && count > 2 ? 1490000 : 2070000;
  return {880000 + (index % columns) * (width + gap), 2740000 + (index / columns) * (height + gap), width, height};
}

SlideScene ComposeSlide(const PresentationOutline& outline, std::size_t page, bool has_screenshot) {
  const auto& slide = outline.slides[page];
  const auto layout = ResolveSlideLayout(outline, page, has_screenshot);
  if (!UsesDeckScene(outline, layout, slide)) return ComposeClassicSlide(outline, page, layout, has_screenshot);

  const auto palette = ResolveDeckPalette(outline, false);
  const auto [heading_font, body_font] = DeckFontFamilies(palette.font_style);
  const bool embedded = slide.media && slide.media->starts_with("embedded");
  const bool img_cover = layout == SlideLayout::Image && (embedded ? *slide.media == "embedded-cover" : page == 0);
  const bool img_close = layout == SlideLayout::Image && (embedded ? *slide.media == "embedded-close" :
      page + 1 == outline.slides.size() && !img_cover);

  const bool editorial_light_cover = layout == SlideLayout::Cover &&
      palette.cover_style == CoverStyle::Editorial && !outline.custom_palette;
  const bool dark_slide = layout == SlideLayout::Relationship || layout == SlideLayout::Section ||
      (layout == SlideLayout::Cover && !editorial_light_cover);
  SlideScene scene{.background = dark_slide ? palette.dark_bg : palette.background,
      .heading_font = std::string(heading_font), .body_font = std::string(body_font)};

  const auto split_pipe = [](std::string_view raw) -> std::optional<std::pair<std::string, std::string>> {
    auto pos = raw.find(" | ");
    std::size_t sep_len = 3;
    if (pos == std::string_view::npos) {
      pos = raw.find("\xef\xbd\x9c"); // fullwidth vertical bar
      sep_len = 3;
    }
    if (pos == std::string_view::npos) {
      pos = raw.find('|');
      sep_len = 1;
    }
    if (pos == std::string_view::npos) return std::nullopt;
    const auto lhs = Trim(raw.substr(0, pos));
    const auto rhs = Trim(raw.substr(pos + sep_len));
    if (lhs.empty() || rhs.empty()) return std::nullopt;
    return std::pair{std::string(lhs), std::string(rhs)};
  };
  const auto text = [&](SlideRect bounds, std::string value, int size, unsigned color, bool bold = false,
                        std::optional<std::size_t> excerpt = {}, bool centered = false,
                        bool vertically_centered = false, std::string font = {}) {
    scene.elements.push_back({bounds, SlideShape::Text, color, std::move(value), size, bold, centered,
        excerpt, vertically_centered, 0, {}, 0, 0, std::move(font)});
  };
  const auto rich_point = [&](std::size_t i, SlideRect bounds, int head_size, unsigned head_color,
                              int body_size, unsigned body_color, bool bold_single = false,
                              bool centered = false, bool vcenter = false) {
    if (auto parts = split_pipe(slide.bullets[i])) {
      scene.elements.push_back({bounds, SlideShape::Text, head_color, std::move(parts->first), head_size, true,
          centered, i + 1, vcenter, 0, std::move(parts->second), body_size, body_color, {}});
    } else {
      text(bounds, slide.bullets[i], body_size, bold_single ? head_color : body_color, bold_single,
          i + 1, centered, vcenter);
    }
  };
  const auto shape = [&](SlideRect bounds, unsigned color, SlideShape kind = SlideShape::Rectangle, int radius = 0) {
    scene.elements.push_back({bounds, kind, color, {}, 0, false, false, {}, false, radius});
  };
  const auto heading = [&](SlideRect bounds, int size, unsigned color) {
    text(bounds, slide.title, size, color, true, 0, false, false, std::string(heading_font));
  };
  const auto point = [&](std::size_t i, SlideRect bounds, int font, unsigned color, bool bold = false,
                         bool centered = false, bool vcenter = false) {
    text(bounds, slide.bullets[i], font, color, bold, i + 1, centered, vcenter);
  };
  const auto add_page_footer = [&](bool on_dark = false) {
    if (outline.slides.size() <= 1) return;
    const auto num_str = [](std::size_t v) { return (v < 10 ? "0" : "") + std::to_string(v); };
    const unsigned rule_col = on_dark ? BlendRgb(scene.background, palette.dark_ink, 0.18) : palette.line;
    const unsigned num_col = on_dark ? palette.dark_muted : palette.muted;
    shape({76, 668, 1128, 1}, rule_col);
    text({76, 676, 820, 26}, outline.title, 13, num_col);
    text({1080, 676, 124, 26}, num_str(page + 1) + " / " + num_str(outline.slides.size()), 13, num_col, true, {}, true);
  };
  const auto count = static_cast<int>(slide.bullets.size());

  if (layout == SlideLayout::Cover) {
    const unsigned title_color = dark_slide ? palette.dark_ink : palette.ink;
    const unsigned sub_color = dark_slide ? palette.dark_muted : palette.muted;
    const unsigned badge_accent = dark_slide ? palette.cover_accent : palette.accent;
    const unsigned panel_tint = BlendRgb(scene.background, title_color, 0.08);
    const unsigned ring_tint = BlendRgb(scene.background, palette.accent, 0.25);
    switch (palette.cover_style) {
    case CoverStyle::Bold:
      shape({0, 0, 14, 720}, palette.accent);
      shape({900, 120, 320, 320}, palette.accent, SlideShape::Circle);
      shape({960, 180, 200, 200}, scene.background, SlideShape::Circle);
      shape({1040, 410, 140, 140}, palette.accent_alt, SlideShape::Circle);
      shape({88, 120, 56, 5}, badge_accent);
      break;
    case CoverStyle::Split:
      shape({840, 0, 440, 720}, panel_tint);
      shape({840, 0, 6, 720}, palette.accent);
      shape({930, 160, 260, 260}, palette.accent, SlideShape::Circle);
      shape({995, 225, 130, 130}, scene.background, SlideShape::Circle);
      shape({1035, 450, 120, 120}, palette.accent_alt, SlideShape::Circle);
      shape({88, 120, 56, 5}, badge_accent);
      break;
    case CoverStyle::Band:
      shape({0, 0, 1280, 16}, palette.accent);
      shape({860, 90, 340, 340}, palette.accent, SlideShape::Circle);
      shape({990, 260, 220, 220}, palette.accent_alt, SlideShape::Circle);
      shape({84, 124, 52, 6}, badge_accent);
      break;
    case CoverStyle::Frame:
      shape({80, 96, 1120, 2}, palette.accent_alt);
      shape({80, 616, 1120, 1}, BlendRgb(scene.background, title_color, 0.22));
      shape({1030, 150, 170, 420}, panel_tint, SlideShape::Rectangle, 14);
      shape({1065, 190, 100, 100}, badge_accent, SlideShape::Circle);
      break;
    case CoverStyle::Editorial:
      shape({0, 0, 42, 720}, palette.accent);
      shape({94, 134, 62, 5}, badge_accent);
      shape({94, 594, 1090, 2}, BlendRgb(scene.background, title_color, 0.22));
      shape({940, 134, 240, 420}, panel_tint, SlideShape::Rectangle, 8);
      shape({985, 190, 150, 150}, palette.accent_alt, SlideShape::Circle);
      break;
    case CoverStyle::Minimal:
      shape({878, 196, 300, 300}, ring_tint, SlideShape::Circle);
      shape({911, 229, 234, 234}, scene.background, SlideShape::Circle);
      shape({980, 298, 96, 96}, palette.accent_alt, SlideShape::Circle);
      shape({1112, 222, 48, 48}, badge_accent, SlideShape::Circle);
      shape({92, 62, 5, 26}, badge_accent);
      break;
    }
    text({92, 146, 760, 42}, outline.title, 19, badge_accent, true);
    const auto title_size = std::clamp(static_cast<int>(1080 / TextWidthInEm(slide.title)), 40, 64);
    heading({92, 206, 750, 195}, title_size, title_color);
    const auto row = std::min(74, 210 / std::max(1, count));
    for (int i = 0; i < count; ++i) {
      point(i, {92, 420 + i * row, 720, row - 6}, 24, sub_color);
    }
    return scene;
  }

  if (layout == SlideLayout::Section) {
    shape({0, 0, 1280, 8}, palette.accent);
    shape({990, 460, 220, 220}, palette.accent, SlideShape::Circle);
    shape({1040, 510, 120, 120}, palette.dark_bg, SlideShape::Circle);
    shape({92, 184, 72, 6}, palette.cover_accent);
    text({92, 122, 900, 38}, outline.title, 18, palette.cover_accent, true);
    const auto title_size = std::clamp(static_cast<int>(1180 / TextWidthInEm(slide.title)), 40, 60);
    heading({92, 224, 960, 210}, title_size, palette.dark_ink);
    const auto row = std::min(76, 190 / std::max(1, count));
    for (int i = 0; i < count; ++i) {
      point(i, {92, 456 + i * row, 880, row - 8}, 24, palette.dark_muted);
    }
    return scene;
  }

  if (layout == SlideLayout::Metrics) {
    shape({76, 56, 48, 5}, palette.accent);
    text({138, 46, 980, 32}, outline.title, 16, palette.accent, true);
    heading({76, 90, 1128, 92}, 44, palette.ink);
    const int n = std::max(1, std::min(count, 4));
    constexpr int gap = 24;
    const int card_w = (1128 - gap * (n - 1)) / n;
    for (int i = 0; i < count && i < 4; ++i) {
      const int x = 76 + i * (card_w + gap);
      const unsigned card_bg = (i % 2 == 0) ? palette.surface : palette.surface_alt;
      const unsigned top_color = (i % 2 == 0) ? palette.accent : palette.accent_alt;
      shape({x, 220, card_w, 396}, card_bg, SlideShape::Rectangle, 14);
      shape({x, 220, card_w, 10}, top_color, SlideShape::Rectangle, 4);
      shape({x + 24, 256, 44, 34}, top_color, SlideShape::Rectangle, 8);
      text({x + 24, 261, 44, 26}, "0" + std::to_string(i + 1), 16, EnsureReadableText(0xFFFFFF, top_color), true, {}, true);
      const bool compact = slide.bullets[i].size() > 48;
      rich_point(i, {x + 24, 316, card_w - 48, 274}, n >= 4 ? 38 : 48, top_color,
          compact ? 20 : 23, palette.ink, true, false, true);
    }
    add_page_footer();
    return scene;
  }

  if (layout == SlideLayout::Timeline) {
    shape({76, 56, 48, 5}, palette.accent);
    text({138, 46, 980, 32}, outline.title, 16, palette.accent, true);
    heading({76, 90, 1128, 92}, 44, palette.ink);
    const int n = std::max(1, std::min(count, 5));
    constexpr int gap = 20;
    const int card_w = (1128 - gap * (n - 1)) / n;
    const int track_y = 286;
    if (n > 1) shape({76 + card_w / 2, track_y, (n - 1) * (card_w + gap), 4}, palette.line);
    for (int i = 0; i < count && i < 5; ++i) {
      const int x = 76 + i * (card_w + gap);
      const int cx = x + card_w / 2;
      const unsigned node_color = (i % 2 == 0) ? palette.accent : palette.accent_alt;
      shape({cx - 26, track_y - 24, 52, 52}, node_color, SlideShape::Circle);
      text({cx - 26, track_y - 14, 52, 34}, std::to_string(i + 1), 22, EnsureReadableText(0xFFFFFF, node_color), true, {}, true);
      shape({cx - 1, track_y + 28, 2, 30}, palette.line);
      shape({x, 348, card_w, 280}, (i % 2 == 0) ? palette.surface : palette.surface_alt, SlideShape::Rectangle, 12);
      const bool compact = slide.bullets[i].size() > 54;
      rich_point(i, {x + 18, 368, card_w - 36, 240}, n >= 4 ? 20 : 24, node_color,
          n >= 4 ? (compact ? 17 : 19) : (compact ? 19 : 21), palette.ink, !compact, false, true);
    }
    add_page_footer();
    return scene;
  }

  if (layout == SlideLayout::Table && slide.table && !slide.table->headers.empty()) {
    shape({76, 56, 48, 5}, palette.accent);
    text({138, 46, 980, 32}, outline.title, 16, palette.accent, true);
    heading({76, 90, 1128, 86}, 42, palette.ink);
    const bool has_notes = count > 0;
    scene.table_area = SlideRect{76, 194, 1128, has_notes ? 356 : 444};
    scene.table = *slide.table;
    if (has_notes) {
      shape({76, 568, 1128, 76}, palette.surface, SlideShape::Rectangle, 10);
      shape({76, 568, 6, 76}, palette.accent, SlideShape::Rectangle, 3);
      const int note_count = std::min(count, 2);
      const int col_w = (1088 - (note_count - 1) * 20) / note_count;
      for (int i = 0; i < note_count; ++i) {
        rich_point(i, {98 + i * (col_w + 20), 576, col_w, 60}, 17, palette.accent, 16, palette.ink, false, false, true);
      }
    }
    add_page_footer();
    return scene;
  }

  if (layout == SlideLayout::Quote) {
    shape({96, 184, 8, 340}, palette.accent, SlideShape::Rectangle, 4);
    text({128, 84, 160, 130}, "\xe2\x80\x9c", 118, BlendRgb(scene.background, palette.accent, 0.35), true, {}, false, false, "Georgia");
    heading({144, 114, 960, 44}, 20, palette.muted);
    if (count > 0) {
      const int qsize = slide.bullets[0].size() > 140 ? 28 : slide.bullets[0].size() > 80 ? 34 : 40;
      point(0, {144, 198, 1020, 270}, qsize, palette.ink, true, false, true);
    }
    for (int i = 1; i < count && i < 3; ++i) {
      point(i, {144, 488 + (i - 1) * 48, 960, 44}, i == 1 ? 22 : 18, i == 1 ? palette.accent : palette.muted, i == 1);
    }
    add_page_footer();
    return scene;
  }

  if (layout == SlideLayout::Code) {
    shape({76, 56, 48, 5}, palette.accent);
    text({138, 46, 980, 32}, outline.title, 16, palette.accent, true);
    heading({76, 90, 1128, 86}, 42, palette.ink);
    const unsigned code_bg = palette.dark ? BlendRgb(palette.background, 0x000000, 0.35) : 0x0F172A;
    const unsigned code_header = BlendRgb(code_bg, 0xFFFFFF, 0.08);
    shape({76, 194, 676, 446}, code_bg, SlideShape::Rectangle, 12);
    shape({76, 194, 676, 36}, code_header, SlideShape::Rectangle, 12);
    shape({96, 206, 11, 11}, 0xEF4444, SlideShape::Circle);
    shape({115, 206, 11, 11}, 0xF59E0B, SlideShape::Circle);
    shape({134, 206, 11, 11}, 0x22C55E, SlideShape::Circle);
    const std::string snippet = (slide.media && !slide.media->empty()) ? *slide.media : std::string("// Architecture overview");
    const int code_lines = 1 + static_cast<int>(std::ranges::count(snippet, '\n'));
    const int code_size = code_lines > 14 ? 14 : code_lines > 10 ? 16 : 18;
    text({98, 244, 632, 380}, snippet, code_size, 0xE2E8F0, false, {}, false, false, "Consolas");
    const int n = std::max(1, std::min(count, 4));
    const int gap = 14;
    const int card_h = (446 - gap * (n - 1)) / n;
    for (int i = 0; i < count && i < 4; ++i) {
      const int y = 194 + i * (card_h + gap);
      shape({780, y, 424, card_h}, (i % 2 == 0) ? palette.surface : palette.surface_alt, SlideShape::Rectangle, 10);
      shape({780, y, 5, card_h}, (i % 2 == 0) ? palette.accent : palette.accent_alt, SlideShape::Rectangle, 2);
      rich_point(i, {800, y + 10, 388, card_h - 20}, 20, palette.ink, 17, palette.muted, true, false, true);
    }
    add_page_footer();
    return scene;
  }

  if (layout == SlideLayout::List) {
    shape({76, 56, 48, 5}, palette.accent);
    text({138, 46, 980, 32}, outline.title, 16, palette.accent, true);
    heading({76, 90, 1128, 92}, 44, palette.ink);
    shape({76, 202, 1128, 2}, palette.line);
    const int width = has_screenshot ? 420 : 1090;
    const int step = std::min(74, 412 / std::max(1, count));
    for (int i = 0; i < count; ++i) {
      const int y = 232 + i * step;
      shape({76, y + 10, 10, 10}, (i % 2 == 0) ? palette.accent : palette.accent_alt, SlideShape::Circle);
      rich_point(i, {104, y, width - 28, step - 8}, has_screenshot ? 19 : 22, palette.ink,
          has_screenshot ? 18 : 20, palette.ink, false, false, false);
    }
    if (has_screenshot) scene.screenshot = SlideRect{520, 232, 684, 416};
    add_page_footer();
    return scene;
  }

  if (layout == SlideLayout::Cards || layout == SlideLayout::Comparison) {
    shape({76, 56, 48, 5}, palette.accent);
    text({138, 46, 980, 32}, outline.title, 16, palette.accent, true);
    heading({76, 90, 1128, 92}, 44, palette.ink);
    shape({76, 200, 1128, 2}, palette.line);
    const int columns = 2;
    constexpr int gap = 26;
    const int card_w = (1128 - gap) / columns;
    const int card_h = count > 2 ? 194 : 386;
    for (int i = 0; i < count; ++i) {
      const int x = 76 + (i % columns) * (card_w + gap);
      const int y = 230 + (i / columns) * (card_h + gap);
      const bool alt = (layout == SlideLayout::Comparison && (i % 2 == 1)) || (layout == SlideLayout::Cards && (i % 2 == 1));
      const bool compact = slide.bullets[i].size() > 72;
      shape({x, y, card_w, card_h}, alt ? palette.surface_alt : palette.surface, SlideShape::Rectangle, 12);
      shape({x + 22, y + 18, 44, 6}, alt ? palette.accent_alt : palette.accent, SlideShape::Rectangle, 3);
      rich_point(i, {x + 24, y + 38, card_w - 48, card_h - 54}, compact ? 22 : 25,
          alt ? palette.accent_alt : palette.accent, compact ? 19 : 22, palette.ink, !compact, false, true);
    }
    add_page_footer();
    return scene;
  }

  if (layout == SlideLayout::Image) {
    if (img_cover || img_close) {
      scene.image = img_close ? SlideRect{640, 85, 640, 550} : SlideRect{666, 0, 614, 720};
      shape({76, 154, 46, 4}, palette.accent);
      const auto title_size = std::clamp(static_cast<int>(968 / TextWidthInEm(slide.title)), 38, 71);
      heading({70, 202, 540, 208}, title_size, palette.ink);
      const auto row = std::min(70, 232 / std::max(1, count));
      for (int i = 0; i < count; ++i) {
        const auto size = std::clamp(static_cast<int>(518 / TextWidthInEm(slide.bullets[i])), 20, 24);
        point(i, {76, 422 + i * row, 528, row - 6}, size, palette.muted);
      }
    } else {
      scene.image = SlideRect{0, 0, 545, 720};
      heading({602, 81, 604, 115}, 53, palette.ink);
      const auto row = std::min(94, 440 / std::max(1, count));
      for (int i = 0; i < count; ++i) {
        shape({606, 228 + i * row, 592, 1}, palette.line);
        point(i, {606, 246 + i * row, 590, row - 16}, 24, palette.ink);
      }
    }
  } else if (layout == SlideLayout::Chart) {
    heading({75, 65, 1125, 87}, 51, palette.ink);
    scene.chart = SlideRect{74, 178, 742, 410};
    shape({859, 224, 38, 4}, palette.accent);
    const auto row = std::min(115, 324 / std::max(1, count));
    for (int i = 0; i < count; ++i)
      rich_point(i, {857, 262 + i * row, 325, row - 8}, i ? 20 : 24, i ? palette.ink : palette.accent,
          i ? 20 : 25, i ? palette.muted : palette.ink, i == 0);
    if (const auto* chart = ChartFor(outline, slide)) {
      std::string caption = chart->source;
      if (!chart->unit.empty()) {
        if (!caption.empty()) caption += "  |  ";
        caption += chart->unit;
      }
      if (!caption.empty()) text({79, 621, 990, 38}, std::move(caption), 18, palette.link);
    }
    if (outline.slides.size() > 1) {
      const auto num_str = [](std::size_t v) { return (v < 10 ? "0" : "") + std::to_string(v); };
      text({1080, 624, 124, 28}, num_str(page + 1) + " / " + num_str(outline.slides.size()), 14, palette.muted, true, {}, true);
    }
  } else if (layout == SlideLayout::Relationship) {
    heading({76, 70, 1130, 100}, 51, palette.dark_ink);
    constexpr SlideRect cards[]{{158, 242, 365, 116}, {746, 242, 365, 116},
        {746, 480, 365, 116}, {158, 480, 365, 116}};
    const unsigned node_accent = palette.cover_accent;
    for (int i = 0; i < count && i < 4; ++i) {
      const auto& bounds = cards[i];
      shape({bounds.x - 24, bounds.y + 13, 11, 11}, node_accent, SlideShape::Circle);
      point(i, bounds, 29, palette.dark_ink, true);
    }
    shape({540, 257, 160, 13}, node_accent, SlideShape::RightArrow);
    shape({914, 365, 14, 72}, node_accent, SlideShape::DownArrow);
    shape({539, 496, 160, 13}, node_accent, SlideShape::LeftArrow);
    shape({323, 365, 14, 72}, node_accent, SlideShape::UpArrow);
    add_page_footer(true);
  } else if (layout == SlideLayout::Flow) {
    heading({76, 70, 1128, 102}, 51, palette.ink);
    const int stride = 1114 / std::max(1, count);
    shape({107, 291, stride * std::max(0, count - 1), 2}, palette.line);
    for (int i = 0; i < count; ++i) {
      const int x = 75 + i * stride;
      const unsigned circle_bg = i == 0 ? palette.accent : (palette.dark ? palette.surface_alt : palette.dark_bg);
      shape({x, 260, 64, 64}, circle_bg, SlideShape::Circle);
      text({x, 271, 64, 44}, std::to_string(i + 1), 29, EnsureReadableText(0xFFFFFF, circle_bg), true, {}, true);
      rich_point(i, {x, 368, stride - 18, 200}, 24, palette.ink, 21, palette.muted, true);
      if (i + 1 < count) shape({x + stride / 2, 285, 45, 13}, palette.accent, SlideShape::RightArrow);
    }
    add_page_footer();
  } else { // Editorial
    shape({0, 0, 466, 720}, palette.dark_bg);
    shape({69, 101, 41, 4}, palette.cover_accent);
    heading({67, 163, 345, 370}, 56, palette.dark_ink);
    const auto row = std::min(130, 548 / std::max(1, count));
    for (int i = 0; i < count; ++i) {
      if (i) shape({523, 98 + i * row, 667, 1}, palette.line);
      rich_point(i, {526, 116 + i * row, 659, row - 15}, 24, palette.accent,
          count > 4 ? 22 : 26, palette.ink, false);
    }
  }
  return scene;
}

} // namespace agentkit_preview
