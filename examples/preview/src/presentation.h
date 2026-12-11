#pragma once

#include <huxerui/agentkit/types.h>
#include <huxerui/file.h>
#include <huxerui/resource.h>
#include <map>
#include <span>
#include <stop_token>

namespace agentkit_preview {

inline constexpr int PresentationWidth = 12192000;
inline constexpr int PresentationHeight = 6858000;

enum class SlideLayout {
  Cover, List, Cards, Flow, Comparison, Image, Chart, Relationship, Editorial,
  Metrics, Section, Timeline, Table, Quote, Code
};

enum class PresentationTheme { Emerald, Editorial, Midnight, Cobalt, Sunset, Slate };

enum class CoverStyle { Bold, Split, Editorial, Band, Frame, Minimal };

enum class DeckFontStyle { Sans, Serif, Mono };

enum class SlideChartKind { Bar, HorizontalBar, Line, Pie };

struct PresentationPalette {
  unsigned background;
  unsigned surface;
  unsigned surface_alt;
  unsigned dark_bg;
  unsigned dark_ink;
  unsigned dark_muted;
  unsigned ink;
  unsigned muted;
  unsigned accent;
  unsigned accent_alt;
  unsigned line;
  unsigned link;
  unsigned cover_accent;
  bool dark = false;
  std::string name;
  CoverStyle cover_style = CoverStyle::Bold;
  DeckFontStyle font_style = DeckFontStyle::Sans;
  bool operator==(const PresentationPalette&) const = default;
};

struct PresentationOutline;

PresentationPalette ResolvePresentationPalette(std::optional<PresentationTheme> theme, bool classic = false);
PresentationPalette ResolveDeckPalette(const PresentationOutline& outline, bool classic = false);
std::optional<unsigned> ParseHexColor(std::string_view text);
std::string FormatHexColor(unsigned rgb);
PresentationPalette BuildCustomPalette(std::string name, unsigned background, unsigned surface, unsigned ink,
                                       unsigned accent, unsigned accent_alt, unsigned cover_bg,
                                       CoverStyle cover_style = CoverStyle::Bold,
                                       DeckFontStyle font_style = DeckFontStyle::Sans);
std::string_view CoverStyleName(CoverStyle style);
std::optional<CoverStyle> ParseCoverStyle(std::string_view name);
std::string_view DeckFontStyleName(DeckFontStyle style);
std::optional<DeckFontStyle> ParseDeckFontStyle(std::string_view name);
std::string_view SlideChartKindName(SlideChartKind kind);
std::optional<SlideChartKind> ParseSlideChartKind(std::string_view name);
std::pair<std::string_view, std::string_view> DeckFontFamilies(DeckFontStyle style);
std::string_view PresentationThemeName(PresentationTheme theme);
std::optional<PresentationTheme> ParsePresentationTheme(std::string_view name);
std::string PresentationImageDirection(const PresentationOutline& outline);

struct PresentationChart {
  std::string unit;
  std::string source;
  std::string url;
  std::vector<std::pair<std::string, double>> points;
  SlideChartKind kind = SlideChartKind::Bar;
  bool operator==(const PresentationChart&) const = default;
};

struct SlideTable {
  std::vector<std::string> headers;
  std::vector<std::vector<std::string>> rows;
  bool operator==(const SlideTable&) const = default;
};

struct PresentationChartAxis {
  double minimum;
  double maximum;
  double step;
};

PresentationChartAxis ChartAxis(const PresentationChart& chart);

struct SlideOutline {
  std::string title;
  std::vector<std::string> bullets;
  std::optional<SlideLayout> layout;
  std::optional<std::string> media;
  std::optional<SlideTable> table;
  std::optional<PresentationChart> chart;
  bool operator==(const SlideOutline&) const = default;
};

struct PresentationOutline {
  std::string title;
  std::vector<SlideOutline> slides;
  std::optional<PresentationChart> supplied_data;
  std::optional<PresentationTheme> theme;
  std::optional<PresentationPalette> custom_palette;
};

enum class SlideLayoutField { Omit, Optional, Visual };

inline constexpr std::string_view OctoverseData = "github-octoverse-2025";
inline constexpr std::string_view UserChartData = "user-provided-data";

std::optional<PresentationChart> ReadSuppliedChart(std::string_view text);
const PresentationChart* ChartFor(const PresentationOutline& outline, const SlideOutline& slide);
std::string DescribePresentationData(const std::optional<PresentationChart>& supplied, std::string_view topic = {});

struct SlideRect { int x, y, width, height; };

enum class SlideShape { Text, Rectangle, Circle, RightArrow, LeftArrow, UpArrow, DownArrow };

struct SlideElement {
  SlideRect bounds;
  SlideShape shape;
  unsigned color;
  std::string text;
  int size = 0;
  bool bold = false;
  bool centered = false;
  std::optional<std::size_t> excerpt;
  bool vertically_centered = false;
  int corner_radius = 0;
  std::string subtext;
  int sub_size = 0;
  unsigned sub_color = 0;
  std::string font_family;
};

struct SlideScene {
  unsigned background;
  std::vector<SlideElement> elements;
  std::optional<SlideRect> image;
  std::optional<SlideRect> chart;
  std::optional<SlideRect> screenshot;
  std::optional<SlideRect> table_area;
  std::optional<SlideTable> table;
  std::string heading_font = "Aptos";
  std::string body_font = "Aptos";
};

inline constexpr bool UsesSlideScene(SlideLayout layout, const SlideOutline& slide) {
  return layout == SlideLayout::Image || layout == SlideLayout::Chart || layout == SlideLayout::Relationship ||
      layout == SlideLayout::Editorial || layout == SlideLayout::Metrics || layout == SlideLayout::Section ||
      layout == SlideLayout::Timeline || layout == SlideLayout::Table || layout == SlideLayout::Quote ||
      layout == SlideLayout::Code || (layout == SlideLayout::Flow && slide.media.has_value());
}

inline constexpr bool UsesDeckScene(const PresentationOutline& outline, SlideLayout layout, const SlideOutline& slide) {
  return outline.custom_palette.has_value() || outline.theme.has_value() || UsesSlideScene(layout, slide);
}

// Coordinates in PowerPoint English Metric Units, shared by the preview and the editable export.
SlideRect ClassicDiagramCard(SlideLayout layout, int count, int index);

SlideScene ComposeSlide(const PresentationOutline& outline, std::size_t page, bool has_screenshot = false);

huxerui::agentkit::JsonSchema PresentationOutlineSchema(SlideLayoutField layout = SlideLayoutField::Omit, bool include_evidence = false);
huxerui::agentkit::AgentResult<PresentationOutline> ReadPresentationOutline(const huxerui::agentkit::JsonValue& value);
huxerui::agentkit::JsonValue WritePresentationOutline(const PresentationOutline& outline);
SlideLayout ResolveSlideLayout(const PresentationOutline& outline, std::size_t page, bool has_screenshot = false);
huxerui::agentkit::AgentResult<void> CreatePptx(const PresentationOutline& outline, const huxerui::File& destination,
    const std::optional<huxerui::ImageAsset>& screenshot = {},
    const std::map<std::size_t, huxerui::ImageAsset>& illustrations = {});
huxerui::agentkit::AgentResult<PresentationOutline> ReadPackedPresentationPlan(std::span<const std::byte> bytes);

struct PptxTextChange {
  std::size_t slide;
  std::string previous;
  std::string replacement;
};

huxerui::agentkit::AgentResult<void> ReworkPptxText(const huxerui::File& source,
    const std::optional<huxerui::File>& destination, const std::vector<PptxTextChange>& changes, std::stop_token stop);

} // namespace agentkit_preview
