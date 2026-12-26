#include "chat_chrome.h"
#include "side_chat.h"
#include <app_resources.h>

#include "presentation_view.h"

#include "general_workflow.h"
#include "office_documents.h"
#include "pdf_documents.h"
#include "presentation_export.h"
#include "presentation_tools.h"
#include "presentation_workflow.h"
#include "preview_theme.h"
#include "report_document.h"
#include "workspace_evidence.h"

#include <huxerui/huxerui.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <map>
#include <sstream>

#ifdef __EMSCRIPTEN__
#include "browser_workspace.h"
#include "code_workspace.h"
#include <emscripten.h>
#endif

namespace agentkit_preview {
namespace {
using namespace huxerui;
namespace kit = huxerui::agentkit;
using kit::JsonValue;

#ifdef __EMSCRIPTEN__
EM_JS_DEPS(agentkit_download_helpers, "$UTF8ToString");
EM_JS(bool, DownloadPowerPoint, (const std::byte* data, std::size_t size, const char* name), {
  if (navigator.userActivation?.isActive === false) return false;
  try {
    const bytes = HEAPU8.slice(data, data + size);
    const type = 'application/vnd.openxmlformats-officedocument.presentationml.presentation';
    const url = URL.createObjectURL(new Blob([bytes], {type}));
    const link = document.createElement('a');
    link.href = url;
    link.download = UTF8ToString(name);
    document.body.appendChild(link);
    try {
      link.click();
    } finally {
      link.remove();
      setTimeout(() => URL.revokeObjectURL(url), 60000);
    }
    return true;
  } catch {
    return false;
  }
});

[[huxerui::composable]]
View BrowserExportCard(File file, kit::ArtifactRef artifact, std::weak_ptr<kit::AgentRuntime> runtime) {
  const auto tasks = UseTaskScope();
  const auto error = UseState(std::string{});
  const auto downloading = UseState(false);
  constexpr auto max_size = 32 << 20;
  std::vector<View> body{Row{Text(file.Name()), Button(::app::strings::ui_download_powerpoint).OnClick([tasks, file, artifact, runtime, error, downloading] {
    if (downloading.Get()) return;
    downloading = true;
    error = "";
    tasks.Launch([file, artifact, runtime, error, downloading]() -> Task<void> {
      const auto owner = runtime.lock();
      if (owner) {
        auto allowed = co_await owner->Artifacts().ReadAsync(artifact);
        if (allowed.Succeeded() && allowed->metadata.type == PresentationArtifactType) {
          const auto info = file.Stat();
          if (info.Succeeded() && info->size > 0 && info->size <= max_size) {
            auto bytes = file.ReadBytes();
            if (bytes.Succeeded() && bytes->size() == info->size) {
              if (!DownloadPowerPoint(bytes->data(), bytes->size(), file.Name().c_str()))
                error = "Click Download PowerPoint again to start the browser download.";
              downloading = false;
              co_return;
            }
          }
        }
      }
      error = "The approved PowerPoint export is unavailable.";
      downloading = false;
    });
  }).With(Enabled(!downloading.Get()))}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))};
  if (!error->empty()) body.push_back(Text(error.Get(), TextRole::Label));
  return Column(std::move(body)).With(Spacing(6.0F));
}
#endif

struct EditableSlide {
  TextEditingValue title;
  TextEditingValue bullets;
  std::optional<SlideLayout> layout;
  std::optional<std::string> media;
  bool operator==(const EditableSlide&) const = default;
};

struct FormDraft {
  std::map<std::string, TextEditingValue> fields;
  std::vector<EditableSlide> slides;
  std::size_t page = 0;
  std::string error;
  bool submitting = false;
  bool operator==(const FormDraft&) const = default;
};

using Drafts = std::map<kit::InteractionId, FormDraft>;

[[huxerui::composable]]
View ScreenshotPreview(std::shared_ptr<kit::AgentRuntime> runtime, kit::ArtifactRef ref) {
  const auto tasks = UseTaskScope();
  const auto image = UseState(std::shared_ptr<const ImageAsset>{});
  const auto error = UseState(std::string{});
  Lifecycle([tasks, runtime, ref, image, error] {
    auto load = tasks.Launch([runtime, ref, image, error]() -> Task<void> {
      auto opened = co_await LoadVerificationScreenshot(runtime, ref);
      if (opened.Succeeded()) image = std::make_shared<const ImageAsset>(std::move(opened).Value());
      else error = opened.Error().message;
    });
    return [load] { load.Cancel(); };
  }, runtime, ref);
  if (!error->empty()) return Text(error.Get());
  if (const auto asset = image.Get()) {
    return Image(*asset).Fit(ImageFit::Contain).With(Frame{.max_height = 220.0F},
        Semantics{.label = ::app::strings::ui_implementation_screenshot});
  }
  return Text(::app::strings::ui_loading_implementation_screenshot, TextRole::Label);
}

std::optional<File> PictureReviewDirectory(const ApplicationHandle& application) {
  try {
    return application.Directories().temporary_directory;
  } catch (const std::logic_error&) {
#ifdef AGENTKIT_PREVIEW_TEST
    std::error_code error;
    const auto directory = std::filesystem::temp_directory_path(error);
    if (!error) return File(directory.u8string());
#endif
    return {};
  }
}

[[huxerui::composable]]
View SlideScreenshot(std::shared_ptr<kit::AgentRuntime> runtime, kit::ArtifactRef artifact, std::size_t page,
    std::function<void()> select) {
  const auto tasks = UseTaskScope();
  const auto temporary = PictureReviewDirectory(UseApplication());
  const auto screenshot = UseState(std::shared_ptr<const PresentationScreenshot>{});
  const auto error = UseState(std::string{});
  Lifecycle([tasks, runtime, artifact, page, temporary, screenshot, error] {
    auto load = tasks.Launch([runtime, artifact, page, temporary, screenshot, error]() -> Task<void> {
      if (!temporary) {
        error = "The temporary directory for picture review is unavailable";
        co_return;
      }
      auto opened = co_await LoadPresentationScreenshot(runtime, artifact, page, *temporary);
      if (opened.Succeeded()) screenshot = std::make_shared<const PresentationScreenshot>(std::move(opened).Value());
      else error = opened.Error().message;
    });
    return [load] { load.Cancel(); };
  }, runtime, artifact, page);
  if (!error->empty()) return Text(error.Get());
  if (const auto picture = screenshot.Get()) {
    std::vector<View> body{Image(picture->image).Fit(ImageFit::Contain).With(Grow(),
        Semantics{.label = std::string(PresentationScreenshotLabel)})};
    if (picture->selectable && select)
      body.push_back(Button(::app::strings::ui_select_implementation_screenshot).OnClick(std::move(select)));
    return Column(std::move(body)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }
  return Text(::app::strings::ui_loading_implementation_screenshot, TextRole::Label);
}

const std::string& ReadString(const JsonValue::Object& object, const char* key) {
  return std::get<std::string>(object.at(key).value);
}

FormDraft InitialDraft(const PresentationOutline& outline) {
  FormDraft draft;
  draft.fields.emplace("title", TextEditingValue::FromText(outline.title));
  for (const auto& slide : outline.slides) {
    std::string bullets;
    for (const auto& item : slide.bullets) {
      if (!bullets.empty()) bullets += '\n';
      bullets += item;
    }
    draft.slides.push_back({TextEditingValue::FromText(slide.title), TextEditingValue::FromText(std::move(bullets)), slide.layout, slide.media});
  }
  return draft;
}

PresentationOutline EditedOutline(const FormDraft& draft) {
  PresentationOutline outline{.title = draft.fields.at("title").text};
  for (const auto& editor : draft.slides) {
    SlideOutline slide{.title = editor.title.text, .layout = editor.layout, .media = editor.media};
    std::istringstream lines(editor.bullets.text);
    for (std::string line; std::getline(lines, line);) {
      if (!line.empty()) slide.bullets.push_back(std::move(line));
    }
    outline.slides.push_back(std::move(slide));
  }
  return outline;
}

ButtonStyle PresentationNavigationStyle(ButtonStyle action, Color ink) {
  action.normal.background = Color::Transparent();
  action.disabled.background = Color::Transparent();
  action.label_style = {Font::System(12.0F).WithWeight(FontWeight::Medium), ink};
  action.padding = EdgeInsets::Symmetric(6.0F, 4.0F);
  action.minimum_height = 28.0F;
  return action;
}

View SlideStepper(std::size_t page, std::size_t count, const std::function<void(std::size_t)>& select, const ButtonStyle& action) {
  return ProvideEnvironment(action, Row{
      Button(::app::strings::ui_previous_slide).OnClick([select, page] { if (page > 0) select(page - 1); }).With(Enabled(page > 0)),
      Text(std::to_string(page + 1) + " / " + std::to_string(count), TextRole::Label),
      Button(::app::strings::ui_next_slide).OnClick([select, page, count] { if (page + 1 < count) select(page + 1); })
          .With(Enabled(page + 1 < count)),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)));
}

class OutlineColumns final : public Layout<OutlineColumns> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    const float width = constraints.ConstrainWidth(constraints.HasBoundedWidth() ? constraints.max_width : 620.0F);
    const bool split = width >= 500.0F;
    constexpr float gap = 12.0F;
    const float index_width = split ? std::min(198.0F, width * 0.31F) : width;
    auto& index = node.ChildAt(0);
    auto& editor = node.ChildAt(1);
    const auto index_size = context.Measure(index, {
        .min_width = index_width, .max_width = index_width, .max_height = split ? 198.0F : 95.0F});
    const float editor_width = split ? width - index_width - gap : width;
    const auto editor_size = context.Measure(editor, {.min_width = editor_width, .max_width = editor_width});
    const Point editor_origin = split ? Point{index_width + gap, 0.0F} : Point{0.0F, index_size.height + gap};
    return LayoutResult{}.Place(index, {}).Place(editor, editor_origin)
        .SetSize(constraints.Constrain({width, std::max(index_size.height, editor_origin.y + editor_size.height)}));
  }
};

View OutlineSlideIndex(const FormDraft& draft, std::function<void(std::size_t)> select, const ColorScheme& colors,
                       const std::string& untitled_slide) {
  std::vector<View> rows;
  for (std::size_t index = 0; index < draft.slides.size(); ++index) {
    const auto& title = draft.slides[index].title.text;
    const auto& label = title.empty() ? untitled_slide : title;
    const auto number = std::to_string(index + 1);
    const bool selected = index == draft.page;
    const auto open = [select, index] { select(index); };
    rows.push_back(Row{
        Text(number, TextRole::Label).Style({Font::System(11.0F), colors.on_surface_variant}).With(Frame{.width = 19.0F}),
        Text(label).Style({Font::System(12.0F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
            selected ? colors.on_primary_container : colors.on_surface}).LineLimit(2).Overflow(TextOverflow::Ellipsis).With(Grow()),
    }.OnClick(open).On<ViewEvents::KeyDown>([open](const KeyEvent& event) {
      if (event.key != Key::Enter && event.key != Key::Space) return false;
      if (!event.repeat) open();
      return true;
    }).With(Focusable{}, Semantics{.role = SemanticRole::Button,
        .label = StringVariant::Format(::app::strings::ui_slide_number_and_title, index + 1, label), .selected = selected},
        Frame{.min_height = 34.0F}, Padding(EdgeInsets::Symmetric(7.0F, 4.0F)), Spacing(5.0F),
        CrossAlign(CrossAxisAlignment::Center), CornerRadius(6.0F),
        Background(selected ? colors.primary_container : Color::Transparent())).Key("outline-slide/" + number));
  }
  return ScrollView(Column(std::move(rows)).With(Spacing(2.0F), Padding(4.0F), CrossAlign(CrossAxisAlignment::Stretch)))
      .With(ScrollBar(), CornerRadius(8.0F), Border{colors.outline}, Background(colors.surface)).Key("outline-slide-index");
}

constexpr float InlineSlideHeight = 368.0F;

struct SlideHeightLimit {
  using Value = float;
};

class PresentationViewport final : public Layout<PresentationViewport> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    constexpr float ratio = static_cast<float>(PresentationWidth) / PresentationHeight;
    const auto limit = node.LayoutValue<SlideHeightLimit>();
    const auto height_limit = limit ? std::min(constraints.max_height, *limit) : constraints.max_height;
    const auto width = constraints.HasBoundedWidth() || constraints.HasBoundedHeight() || limit
        ? std::min(constraints.max_width, height_limit * ratio) : static_cast<float>(PresentationWidth);
    const auto height = width / ratio;
    const auto viewport = constraints.Constrain({width, height});
    auto& slide = node.ChildAt(0);
    context.Measure(slide, {.min_width = width, .max_width = width, .min_height = height, .max_height = height});
    return LayoutResult{}.SetSize(viewport).Place(slide, {(viewport.width - width) * 0.5F, (viewport.height - height) * 0.5F});
  }
};

struct SlideElementBounds {
  using Value = SlideRect;
};

Rect ScaledBounds(SlideRect bounds, float scale) {
  return {bounds.x * scale, bounds.y * scale, bounds.width * scale, bounds.height * scale};
}

class SlideSceneLayout final : public Layout<SlideSceneLayout> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    const auto size = constraints.Constrain({constraints.max_width, constraints.max_height});
    auto result = LayoutResult{}.SetSize(size);
    for (std::size_t i = 0; i < node.ChildCount(); ++i) {
      auto& child = node.ChildAt(i);
      const auto bounds = ScaledBounds(child.LayoutValueOr<SlideElementBounds>({0, 0, 1280, 720}), size.width / 1280);
      context.Measure(child, {.min_width = bounds.width, .max_width = bounds.width,
          .min_height = bounds.height, .max_height = bounds.height});
      result.Place(child, {bounds.x, bounds.y});
    }
    return result;
  }
};

Color SlideColor(unsigned rgb) {
  return Color::Rgb((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
}

void DrawConnector(PaintContext& context, Rect bounds, SlideShape direction, Color color) {
  const bool horizontal = direction == SlideShape::LeftArrow || direction == SlideShape::RightArrow;
  const bool reverse = direction == SlideShape::LeftArrow || direction == SlideShape::UpArrow;
  const auto length = horizontal ? bounds.width : bounds.height;
  const auto height = horizontal ? bounds.height : bounds.width;
  const auto head = std::min(length * 0.4F, height);
  const auto point = [&](float x, float y) -> Point {
    if (reverse) x = length - x;
    return horizontal ? Point{bounds.x + x, bounds.y + y} : Point{bounds.x + y, bounds.y + x};
  };
  Path arrow;
  arrow.MoveTo(point(0, height / 4)).LineTo(point(length - head, height / 4)).LineTo(point(length - head, 0))
      .LineTo(point(length, height / 2)).LineTo(point(length - head, height)).LineTo(point(length - head, height * 0.75F))
      .LineTo(point(0, height * 0.75F)).Close();
  context.FillPath(std::move(arrow), color);
}

std::string ChartNumber(double value) {
  char buffer[40];
  const auto end = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, 6).ptr;
  return {buffer, end};
}

constexpr std::array<PresentationTheme, 6> kPresentationThemes{
    PresentationTheme::Midnight,
    PresentationTheme::Cobalt,
    PresentationTheme::Editorial,
    PresentationTheme::Emerald,
    PresentationTheme::Sunset,
    PresentationTheme::Slate,
};

StringVariant PresentationThemeLabel(PresentationTheme theme) {
  switch (theme) {
  case PresentationTheme::Midnight: return ::app::strings::ui_ppt_theme_midnight;
  case PresentationTheme::Cobalt: return ::app::strings::ui_ppt_theme_cobalt;
  case PresentationTheme::Editorial: return ::app::strings::ui_ppt_theme_editorial;
  case PresentationTheme::Emerald: return ::app::strings::ui_ppt_theme_emerald;
  case PresentationTheme::Sunset: return ::app::strings::ui_ppt_theme_sunset;
  case PresentationTheme::Slate: return ::app::strings::ui_ppt_theme_slate;
  }
  return ::app::strings::ui_ppt_theme_editorial;
}

std::size_t PresentationThemeIndex(std::optional<PresentationTheme> theme) {
  const auto target = theme.value_or(PresentationTheme::Editorial);
  for (std::size_t i = 0; i < kPresentationThemes.size(); ++i) {
    if (kPresentationThemes[i] == target) return i;
  }
  return 2;
}

void DrawSlideChart(PaintContext& context, const SlideRect& area, const PresentationChart& chart, float scale,
                    const PresentationPalette& palette, unsigned background_rgb) {
  const auto bounds = ScaledBounds(area, scale);
  const auto axis_text = TextStyle{Font::System(16 * scale), SlideColor(palette.muted)};
  const auto value_text = TextStyle{Font::System(16 * scale).WithWeight(FontWeight::SemiBold), SlideColor(palette.ink)};
  if (chart.points.empty()) return;

  if (chart.kind == SlideChartKind::Pie) {
    double sum = 0.0;
    for (const auto& [_, v] : chart.points) sum += std::max(0.0, v);
    if (sum <= 0.0) sum = 1.0;
    const std::array<unsigned, 8> slices{
        palette.accent, palette.accent_alt, palette.cover_accent, 0xF59E0B, 0x10B981, 0x8B5CF6, 0xEC4899, 0x64748B};
    const float radius = std::min(bounds.height * 0.44F, bounds.width * 0.28F);
    const float cx = bounds.x + radius + 34 * scale;
    const float cy = bounds.y + bounds.height * 0.50F;
    constexpr float kPi = 3.14159265F;
    float angle = -kPi * 0.5F;
    for (std::size_t i = 0; i < chart.points.size(); ++i) {
      const float frac = static_cast<float>(std::max(0.0, chart.points[i].second) / sum);
      const float sweep = frac * 2.0F * kPi;
      if (sweep > 0.002F) {
        const int steps = std::max(8, static_cast<int>(std::ceil(sweep * 24.0F)));
        Path wedge;
        wedge.MoveTo({cx, cy});
        for (int s = 0; s <= steps; ++s) {
          const float a = angle + sweep * (static_cast<float>(s) / steps);
          wedge.LineTo({cx + std::cos(a) * radius, cy + std::sin(a) * radius});
        }
        wedge.Close();
        context.FillPath(std::move(wedge), SlideColor(slices[i % slices.size()]));
      }
      angle += sweep;
    }
    context.DrawCircle({cx, cy}, radius * 0.54F, SlideColor(background_rgb));
    const float leg_x = cx + radius + 38 * scale;
    const float leg_w = std::max(100 * scale, bounds.x + bounds.width - leg_x - 8 * scale);
    const float row_h = std::min(44 * scale, (bounds.height - 20 * scale) / static_cast<float>(chart.points.size()));
    const float leg_y0 = cy - row_h * static_cast<float>(chart.points.size()) * 0.5F;
    for (std::size_t i = 0; i < chart.points.size(); ++i) {
      const float y = leg_y0 + static_cast<float>(i) * row_h;
      const double pct = std::round((std::max(0.0, chart.points[i].second) / sum) * 1000.0) / 10.0;
      context.DrawRect({leg_x, y + row_h * 0.30F, 12 * scale, 12 * scale},
          SlideColor(slices[i % slices.size()]), CornerRadii{3 * scale});
      context.DrawText({leg_x + 20 * scale, y, leg_w - 86 * scale, row_h}, chart.points[i].first, axis_text,
          {.vertical_align = TextVerticalAlign::Center});
      context.DrawText({leg_x + leg_w - 64 * scale, y, 64 * scale, row_h}, ChartNumber(pct) + "%", value_text,
          {.align = TextAlign::Trailing, .vertical_align = TextVerticalAlign::Center});
    }
    return;
  }

  if (chart.kind == SlideChartKind::HorizontalBar) {
    const float label_w = std::min(190 * scale, bounds.width * 0.30F);
    const float bar_x = bounds.x + label_w + 12 * scale;
    const float bar_area_w = std::max(80 * scale, bounds.width - label_w - 84 * scale);
    const auto [minimum, maximum, step] = ChartAxis(chart);
    const double span = std::max(1e-9, maximum - std::min(0.0, minimum));
    const float row_h = (bounds.height - 16 * scale) / static_cast<float>(chart.points.size());
    for (std::size_t i = 0; i < chart.points.size(); ++i) {
      const auto& [label, val] = chart.points[i];
      const float y = bounds.y + 8 * scale + static_cast<float>(i) * row_h;
      const float bh = std::min(30 * scale, row_h * 0.56F);
      const float by = y + (row_h - bh) * 0.5F;
      const float frac = static_cast<float>(std::clamp((val - std::min(0.0, minimum)) / span, 0.0, 1.0));
      const float bw = std::max(4 * scale, bar_area_w * frac);
      context.DrawText({bounds.x, y, label_w, row_h}, label, axis_text,
          {.align = TextAlign::Trailing, .vertical_align = TextVerticalAlign::Center});
      context.DrawRect({bar_x, by, bar_area_w, bh}, SlideColor(palette.surface), CornerRadii{6 * scale});
      context.DrawRect({bar_x, by, bw, bh}, SlideColor((i % 2 == 0) ? palette.accent : palette.accent_alt), CornerRadii{6 * scale});
      context.DrawText({bar_x + bw + 8 * scale, y, 64 * scale, row_h}, ChartNumber(val), value_text,
          {.vertical_align = TextVerticalAlign::Center});
    }
    return;
  }

  const auto left = bounds.x + 65 * scale;
  const auto width = bounds.width - 90 * scale;
  const auto top = bounds.y + 18 * scale;
  const auto height = bounds.height - 64 * scale;
  const auto [minimum, maximum, step] = ChartAxis(chart);
  const auto y = [&](double value) { return top + height * static_cast<float>((maximum - value) / (maximum - minimum)); };
  for (auto tick = minimum; tick <= maximum + step * 0.01; tick += step) {
    const auto line = y(tick);
    context.DrawLine({left, line}, {left + width, line}, SlideColor(palette.line), {.width = scale});
    context.DrawText({bounds.x, line - 10 * scale, 57 * scale, 21 * scale}, ChartNumber(tick), axis_text, {.align = TextAlign::Trailing});
  }
  const auto slot = width / chart.points.size();
  const TextLayoutOptions centered{.align = TextAlign::Center};
  if (chart.kind == SlideChartKind::Line) {
    for (std::size_t i = 0; i + 1 < chart.points.size(); ++i) {
      const float x1 = left + (static_cast<float>(i) + 0.5F) * slot;
      const float y1 = y(chart.points[i].second);
      const float x2 = left + (static_cast<float>(i + 1) + 0.5F) * slot;
      const float y2 = y(chart.points[i + 1].second);
      context.DrawLine({x1, y1}, {x2, y2}, SlideColor(palette.accent), {.width = 3.2F * scale});
    }
    for (std::size_t i = 0; i < chart.points.size(); ++i) {
      const auto& [label, value] = chart.points[i];
      const float cx = left + (static_cast<float>(i) + 0.5F) * slot;
      const float cy = y(value);
      context.DrawCircle({cx, cy}, 6.5F * scale, SlideColor(palette.accent));
      context.DrawCircle({cx, cy}, 3.0F * scale, SlideColor(background_rgb));
      context.DrawText({left + i * slot, cy - 28 * scale, slot, 22 * scale}, ChartNumber(value), value_text, centered);
      context.DrawText({left + i * slot, top + height + 7 * scale, slot, 35 * scale}, label, axis_text, centered);
    }
    return;
  }
  for (std::size_t i = 0; i < chart.points.size(); ++i) {
    const auto& [label, value] = chart.points[i];
    const auto x = left + i * slot;
    const auto end = y(value);
    const auto start = y(0);
    context.DrawRect({x + slot * 0.27F, std::min(start, end), slot * 0.46F, std::abs(start - end)},
        SlideColor(palette.accent), CornerRadii{5 * scale});
    context.DrawText({x, value >= 0 ? end - 26 * scale : end + 3 * scale, slot, 24 * scale}, ChartNumber(value), value_text, centered);
    context.DrawText({x, top + height + 7 * scale, slot, 35 * scale}, label, axis_text, centered);
  }
}

void DrawSlideTable(PaintContext& context, const SlideRect& area, const SlideTable& table, float scale,
                    const PresentationPalette& palette, std::string_view font_name) {
  if (table.headers.empty()) return;
  const auto bounds = ScaledBounds(area, scale);
  const std::size_t cols = table.headers.size();
  const std::size_t total_rows = table.rows.size() + 1;
  const float header_h = std::min(54 * scale, bounds.height / std::max<float>(2.0F, static_cast<float>(total_rows)));
  const float row_h = table.rows.empty() ? 0.0F : (bounds.height - header_h) / static_cast<float>(table.rows.size());
  const float first_w = cols >= 3 ? bounds.width * 0.27F : bounds.width / static_cast<float>(cols);
  const float other_w = cols > 1 ? (bounds.width - first_w) / static_cast<float>(cols - 1) : bounds.width;
  const auto col_x = [&](std::size_t c) { return bounds.x + (c == 0 ? 0.0F : first_w + static_cast<float>(c - 1) * other_w); };
  const auto col_w = [&](std::size_t c) { return c == 0 ? first_w : other_w; };

  const double acc_lum = 0.2126 * ((palette.accent >> 16) & 255) +
      0.7152 * ((palette.accent >> 8) & 255) + 0.0722 * (palette.accent & 255);
  const Color header_ink = acc_lum < 150.0 ? Color::White() : SlideColor(0x0F172A);
  context.DrawRect({bounds.x, bounds.y, bounds.width, header_h}, SlideColor(palette.accent), CornerRadii{8 * scale});
  const float pad = 14 * scale;
  const auto head_style = TextStyle{Font::Named(std::string(font_name), 16 * scale).WithWeight(FontWeight::Bold), header_ink};
  for (std::size_t c = 0; c < cols; ++c) {
    context.DrawText({col_x(c) + pad, bounds.y, col_w(c) - pad * 2, header_h}, table.headers[c], head_style,
        {.vertical_align = TextVerticalAlign::Center});
  }
  const auto lead_style = TextStyle{Font::Named(std::string(font_name), 15 * scale).WithWeight(FontWeight::SemiBold), SlideColor(palette.ink)};
  const auto cell_style = TextStyle{Font::Named(std::string(font_name), 15 * scale), SlideColor(palette.muted)};
  for (std::size_t r = 0; r < table.rows.size(); ++r) {
    const float y = bounds.y + header_h + static_cast<float>(r) * row_h;
    context.DrawRect({bounds.x, y, bounds.width, row_h}, SlideColor((r % 2 == 0) ? palette.background : palette.surface));
    context.DrawLine({bounds.x, y + row_h}, {bounds.x + bounds.width, y + row_h}, SlideColor(palette.line), {.width = scale});
    for (std::size_t c = 0; c < cols && c < table.rows[r].size(); ++c) {
      context.DrawText({col_x(c) + pad, y, col_w(c) - pad * 2, row_h}, table.rows[r][c],
          c == 0 ? lead_style : cell_style, {.vertical_align = TextVerticalAlign::Center});
    }
  }
}

SlideScene FitSlideText(SlideScene scene, TextMeasurer& measurer) {
  for (auto& element : scene.elements) {
    if (element.shape != SlideShape::Text || element.size <= 0) continue;
    const auto weight = element.bold ? FontWeight::Bold : FontWeight::Regular;
    const std::string& head_face = !element.font_family.empty() ? element.font_family
        : (element.excerpt && *element.excerpt == 0) ? scene.heading_font : scene.body_font;
    const auto fits = [&](float ratio) {
      const int sz = std::max(1, static_cast<int>(std::floor(element.size * ratio)));
      const TextStyle style{Font::Named(head_face, static_cast<float>(sz)).WithWeight(weight), Color::Black()};
      float total = measurer.MeasureText(element.text, style, static_cast<float>(element.bounds.width)).size.height;
      if (!element.subtext.empty()) {
        const int ssz = std::max(1, static_cast<int>(std::floor((element.sub_size > 0 ? element.sub_size : element.size) * ratio)));
        const TextStyle sub_style{Font::Named(scene.body_font, static_cast<float>(ssz)), Color::Black()};
        total += 8.0F + measurer.MeasureText(element.subtext, sub_style, static_cast<float>(element.bounds.width)).size.height;
      }
      return total <= element.bounds.height;
    };
    if (fits(1.0F)) continue;
    float low = 0.25F, high = 1.0F;
    for (int iter = 0; iter < 10; ++iter) {
      const float mid = (low + high) * 0.5F;
      if (fits(mid)) low = mid;
      else high = mid;
    }
    element.size = std::max(1, static_cast<int>(std::floor(element.size * low)));
    if (!element.subtext.empty() && element.sub_size > 0) {
      element.sub_size = std::max(1, static_cast<int>(std::floor(element.sub_size * low)));
    }
  }
  return scene;
}

void PaintSlideScene(PaintContext& context, Size size, const SlideScene& scene,
    const std::optional<PresentationChart>& chart, const PresentationPalette& palette,
    const std::shared_ptr<const ImageAsset>& asset,
    const std::optional<ImageAsset>& inline_screenshot = {}) {
  if (size.width <= 0 || size.height <= 0) return;
  const auto scale = size.width / 1280;
  context.DrawRect({0, 0, size.width, size.height}, SlideColor(scene.background));
  if (scene.image) {
    const auto destination = ScaledBounds(*scene.image, scale);
    if (asset) {
      const auto width = static_cast<float>(asset->PixelWidth());
      const auto height = static_cast<float>(asset->PixelHeight());
      const auto ratio = destination.width / std::max(1.0F, destination.height);
      const auto w = std::min(width, height * ratio);
      const auto h = std::min(height, width / ratio);
      context.DrawImageRect(*asset, {(width - w) / 2, (height - h) / 2, w, h}, destination);
    } else {
      context.DrawRect(destination, SlideColor(palette.surface));
    }
  }
  if (scene.screenshot && inline_screenshot && inline_screenshot->HasValue()) {
    const auto destination = ScaledBounds(*scene.screenshot, scale);
    const auto width = static_cast<float>(inline_screenshot->PixelWidth());
    const auto height = static_cast<float>(inline_screenshot->PixelHeight());
    if (width > 0 && height > 0) {
      const auto fit = std::min(destination.width / width, destination.height / height);
      const float dw = width * fit;
      const float dh = height * fit;
      context.DrawImageRect(*inline_screenshot, {0, 0, width, height},
          {destination.x + (destination.width - dw) * 0.5F, destination.y + (destination.height - dh) * 0.5F, dw, dh});
    }
  }
  if (scene.chart && chart) DrawSlideChart(context, *scene.chart, *chart, scale, palette, scene.background);
  if (scene.table_area && scene.table) DrawSlideTable(context, *scene.table_area, *scene.table, scale, palette, scene.body_font);
  for (const auto& element : scene.elements) {
    const auto bounds = ScaledBounds(element.bounds, scale);
    const auto color = SlideColor(element.color);
    switch (element.shape) {
    case SlideShape::Text: {
      const std::string& face = !element.font_family.empty() ? element.font_family
          : (element.excerpt && *element.excerpt == 0) ? scene.heading_font : scene.body_font;
      auto style = TextStyle{Font::Named(face, element.size * scale).WithWeight(element.bold ? FontWeight::Bold : FontWeight::Regular), color};
      const auto align = element.centered ? TextAlign::Center : TextAlign::Leading;
      if (element.subtext.empty()) {
        auto options = TextLayoutOptions{.align = align,
            .vertical_align = element.vertically_centered ? TextVerticalAlign::Center : TextVerticalAlign::Top};
        context.DrawText(bounds, element.text, style, options);
      } else {
        const float head_h = std::min(bounds.height * 0.56F, std::max(element.size * scale * 1.45F, 24 * scale));
        const float gap = 6 * scale;
        const float sub_h = std::max(12 * scale, bounds.height - head_h - gap);
        const float start_y = element.vertically_centered ? bounds.y + std::max(0.0F, (bounds.height - (head_h + gap + std::min(sub_h, element.sub_size * scale * 3.0F))) * 0.35F) : bounds.y;
        context.DrawText({bounds.x, start_y, bounds.width, head_h}, element.text, style,
            {.align = align, .vertical_align = TextVerticalAlign::Top});
        const auto sub_color = SlideColor(element.sub_color ? element.sub_color : element.color);
        const float sub_sz = (element.sub_size > 0 ? element.sub_size : element.size) * scale;
        auto sub_style = TextStyle{Font::Named(scene.body_font, sub_sz), sub_color};
        context.DrawText({bounds.x, start_y + head_h + gap, bounds.width, std::max(10 * scale, bounds.y + bounds.height - (start_y + head_h + gap))},
            element.subtext, sub_style, {.align = align, .vertical_align = TextVerticalAlign::Top});
      }
      break;
    }
    case SlideShape::Rectangle:
      context.DrawRect(bounds, color, CornerRadii{element.corner_radius * scale});
      break;
    case SlideShape::Circle:
      context.DrawCircle({bounds.x + bounds.width / 2, bounds.y + bounds.height / 2}, bounds.width / 2, color);
      break;
    default:
      DrawConnector(context, bounds, element.shape, color);
      break;
    }
  }
}

[[huxerui::composable]]
View ExportSlideSurface(PresentationOutline outline, std::size_t page_index,
    std::optional<ImageAsset> illustration, std::optional<ImageAsset> screenshot) {
  const bool has_screenshot = screenshot.has_value();
  const auto fallback_measurer = UseState(std::make_shared<std::shared_ptr<TextMeasurer>>());
  const auto composed = ComposeSlide(outline, page_index, has_screenshot);
  auto* measurer = UseOptionalPreviewTextMeasurer(fallback_measurer);
  const auto scene = measurer ? FitSlideText(composed, *measurer) : composed;
  const auto* chart = ChartFor(outline, outline.slides[page_index]);
  const auto palette = ResolveDeckPalette(outline, false);
  auto asset = illustration ? std::make_shared<const ImageAsset>(std::move(*illustration)) : std::shared_ptr<const ImageAsset>{};
  return Canvas([scene, chart = chart ? std::optional{*chart} : std::nullopt, palette, asset, screenshot](
                    PaintContext& context, Size size) {
    PaintSlideScene(context, size, scene, chart, palette, asset, screenshot);
  }).With(Frame{.width = 1280.0F, .height = 720.0F});
}

[[huxerui::composable]]
View VisualPresentationSlide(SlideScene scene, std::optional<PresentationChart> chart,
    std::shared_ptr<kit::AgentRuntime> runtime, std::optional<kit::ArtifactRef> artifact, std::size_t page,
    std::function<void(std::size_t)> select, std::optional<float> height_limit, std::optional<View> screenshot,
    std::string surface_key = "presentation-slide",
    PresentationPalette palette = ResolvePresentationPalette(std::nullopt, false)) {
  const auto tasks = UseTaskScope();
  const auto fallback_measurer = UseState(std::make_shared<std::shared_ptr<TextMeasurer>>());
  auto* measurer = UseOptionalPreviewTextMeasurer(fallback_measurer);
  const auto fitted_scene = measurer ? FitSlideText(scene, *measurer) : scene;
  const auto temporary = PictureReviewDirectory(UseApplication());
  const auto image = UseState(std::shared_ptr<const ImageAsset>{});
  const auto failed = UseState(false);
  const bool illustrated = scene.image.has_value();
  Lifecycle([tasks, runtime, artifact, page, temporary, image, failed, illustrated] {
    image = {};
    failed = false;
    std::optional<TaskHandle> load;
    if (illustrated && artifact && temporary) load = tasks.Launch([runtime, artifact, page, temporary, image, failed]() -> Task<void> {
      auto opened = co_await LoadPresentationIllustration(runtime, *artifact, page, *temporary);
      if (opened.Succeeded()) image = std::make_shared<const ImageAsset>(std::move(opened).Value());
      else failed = true;
    });
    return [load] { if (load) load->Cancel(); };
  }, runtime, artifact, page, illustrated);
  std::vector<View> elements;
  elements.push_back(Canvas([scene = fitted_scene, chart, palette, asset = image.Get()](PaintContext& context, Size size) {
    PaintSlideScene(context, size, scene, chart, palette, asset);
  }).Key("presentation-diagram"));
  for (const auto& element : scene.elements) {
    if (!element.excerpt) continue;
    const auto index = *element.excerpt;
    const auto key = index == 0 ? "slide-title" : select ? "slide-bullet-" + std::to_string(index - 1)
        : "presentation-point/" + std::to_string(index - 1);
    const std::string full_text = element.subtext.empty() ? element.text : element.text + " | " + element.subtext;
    View text = Text(full_text).Style({Font::System(14), Color::Transparent()}).Key(key);
    if (select) {
      const auto activate = [select, index] { select(index); };
      text = std::move(text).OnClick(activate).On<ViewEvents::KeyDown>([activate](const KeyEvent& event) {
        if (event.key != Key::Enter && event.key != Key::Space) return false;
        if (!event.repeat) activate();
        return true;
      }).With(Focusable{}, PointerCursor(PointerCursorKind::Hand), Semantics{.role = SemanticRole::Button, .label = full_text});
    }
    elements.push_back(std::move(text).LayoutValue<SlideElementBounds>(element.bounds));
  }
  if (scene.image && !image.Get()) {
    const auto status = failed.Get() || !artifact || !temporary ?
        ::app::strings::ui_ppt_illustration_unavailable : ::app::strings::ui_ppt_illustration_loading;
    elements.push_back(Text(status, TextRole::Label).With(Foreground(SlideColor(palette.muted)), Padding(12))
        .LayoutValue<SlideElementBounds>(*scene.image));
  }
  if (scene.screenshot && screenshot)
    elements.push_back(View(*screenshot).LayoutValue<SlideElementBounds>(*scene.screenshot));
  auto surface = SlideSceneLayout(std::move(elements)).With(ClipChildren{}, CornerRadius(5.0F)).Key(std::move(surface_key));
  View viewport = PresentationViewport{std::move(surface)};
  return height_limit ? std::move(viewport).LayoutValue<SlideHeightLimit>(*height_limit) : std::move(viewport);
}

View PreviewSlideControls(const PresentationOutline& outline, std::size_t page,
                          const std::function<void(std::size_t)>& select, const ButtonStyle& navigation) {
  if (outline.slides.size() == 1) return SlideStepper(page, 1, select, navigation);
  std::vector<StringVariant> options;
  for (std::size_t index = 0; index < outline.slides.size(); ++index)
    options.push_back(StringVariant::Format(::app::strings::ui_slide_number_and_title, index + 1, outline.slides[index].title));
  return Flow{
      Select(std::move(options), page, [](const StringVariant& label) {
        return Text(label).LineLimit(1).Overflow(TextOverflow::Ellipsis);
      }).Label(::app::strings::ui_slide_title).OnChanged(select).With(Frame{.width = 265.0F}).Key("presentation-slide-picker"),
      SlideStepper(page, outline.slides.size(), select, navigation),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

kit::PartId SlidePart(std::size_t index) { return {"slide-" + std::to_string(index + 1)}; }

bool HasLaterVersion(const kit::SessionSnapshot& session, const kit::ArtifactRef& deck) {
  return std::ranges::any_of(session.artifacts, [&](const auto& ref) {
    return ref.id == deck.id && ref.version > deck.version;
  });
}

struct AffectedPresentation {
  std::string title;
  bool approximate;
  std::vector<std::pair<PresentationLocation, std::string>> destinations;
};

kit::ArtifactImpactQuery ReportImpact(kit::ProjectId project, kit::ArtifactRef report) {
  return {std::move(project), {{{std::move(report)}, {}, kit::SourceChangeKind::Modified}}};
}

kit::Async<std::vector<AffectedPresentation>> ListAffectedPresentations(
    std::shared_ptr<kit::AgentRuntime> runtime, kit::ArtifactImpactQuery query) {
  using Result = kit::AgentResult<std::vector<AffectedPresentation>>;
  auto impact = co_await runtime->Artifacts().InspectImpactAsync(query);
  if (!impact.Succeeded()) co_return Result::Failure(impact.Error());
  std::vector<AffectedPresentation> decks;
  for (const auto& affected : impact->affected) {
    auto deck = co_await runtime->Artifacts().ReadAsync(affected.affected);
    if (!deck.Succeeded() || deck->metadata.type != "presentation/pptx") continue;
    auto owner = co_await runtime->Sessions().OpenAsync(deck->session);
    if (!owner.Succeeded()) continue;
    const auto current = owner.Value()->Snapshot();
    if (!current || current->summary.project != query.project || HasLaterVersion(*current, affected.affected)) continue;
    AffectedPresentation entry{deck->metadata.name + " v" + std::to_string(affected.affected.version),
        affected.approximate};
    if (affected.parts.empty()) {
      entry.destinations.emplace_back(PresentationLocation{deck->session, affected.affected}, "Review presentation");
    } else {
      for (const auto& part : deck->parts) {
        if (std::ranges::find(affected.parts, part.id) == affected.parts.end()) continue;
        const auto page = PresentationPartPage(part.id);
        if (!page) continue;
        entry.destinations.emplace_back(PresentationLocation{deck->session, affected.affected, part.id},
            "Review slide " + std::to_string(*page) + " / " + part.label);
      }
    }
    if (!entry.destinations.empty()) decks.push_back(std::move(entry));
  }
  co_return Result::Success(std::move(decks));
}

[[huxerui::composable]]
View VerificationReportSummary(kit::ArtifactPreview report, std::shared_ptr<kit::Conversation> conversation,
    std::shared_ptr<kit::AgentRuntime> runtime, OpenPresentationLocation open) {
  const auto tasks = UseTaskScope();
  const auto results = UseState(std::shared_ptr<const std::vector<AffectedPresentation>>{});
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  std::vector<View> body{Text(::app::strings::ui_verification_report, TextRole::Label), Text(report.summary)};
  const auto current = conversation->Snapshot();
  if (!open || !current || !current->summary.project) return Column(std::move(body)).With(Spacing(6.0F));
  const auto query = ReportImpact(*current->summary.project, report.artifact);
  body.push_back(Button(results.Get() ? ::app::strings::ui_refresh_affected_slides : ::app::strings::ui_find_affected_slides)
      .OnClick([tasks, runtime, query, results, busy, error] {
        if (busy.Get()) return;
        busy = true;
        error = "";
        tasks.Launch([runtime, query, results, busy, error]() -> Task<void> {
          auto impact = co_await ListAffectedPresentations(runtime, query);
          busy = false;
          if (impact.Succeeded())
            results = std::make_shared<const std::vector<AffectedPresentation>>(std::move(impact).Value());
          else {
            results = std::shared_ptr<const std::vector<AffectedPresentation>>{};
            error = impact.Error().message;
          }
        });
      }).With(Enabled(!busy.Get())));
  if (const auto found = results.Get()) {
    std::vector<View> rows;
    for (const auto& entry : *found) {
      rows.push_back(Text(entry.title, TextRole::Label));
      if (entry.approximate) rows.push_back(Text(::app::strings::ui_affected_scope_needs_review, TextRole::Label));
      for (const auto& [location, title] : entry.destinations) {
        rows.push_back(Button(title).OnClick([tasks, query, location, runtime, open, results, busy, error] {
          if (busy.Get()) return;
          busy = true;
          tasks.Launch([query, location, runtime, open, results, busy, error]() -> Task<void> {
            auto current = co_await runtime->Artifacts().InspectImpactAsync(query);
            busy = false;
            auto link = current.Succeeded() ? std::ranges::find(current->affected, location.deck, &kit::ImpactItem::affected)
                                              : std::vector<kit::ImpactItem>::iterator{};
            if (!current.Succeeded() || link == current->affected.end() ||
                (location.part && std::ranges::find(link->parts, *location.part) == link->parts.end()) ||
                (!location.part && !link->parts.empty())) {
              results = std::shared_ptr<const std::vector<AffectedPresentation>>{};
              error = current.Succeeded() ? "This presentation is no longer an available impact." : current.Error().message;
              co_return;
            }
            error = "";
            open(location);
          });
        }).With(Enabled(!busy.Get())).Key(location.deck.id.value + "/" +
            std::to_string(location.deck.version) + "/" + (location.part ? location.part->value : "deck")));
      }
    }
    if (rows.empty()) body.push_back(Text(::app::strings::ui_no_current_presentations_use_this_report));
    else body.push_back(ScrollView(Column(std::move(rows)).With(Spacing(6.0F)))
        .With(Frame{.max_height = 145.0F}, ScrollBar()));
  }
  if (!error->empty()) body.push_back(Text(error.Get(), TextRole::Label));
  return Column(std::move(body)).With(Spacing(6.0F));
}

struct ReportVersion {
  kit::SourceRef ref;
  std::string name;
  std::string conversation;
  std::string conclusion;

  kit::Revision Version() const {
    if (const auto* artifact = std::get_if<kit::ArtifactRef>(&ref)) return artifact->version;
    return std::get<kit::SharedContextRef>(ref).version;
  }
};

struct ReworkChoices {
  std::vector<ReportVersion> previous;
  std::vector<ReportVersion> replacement;
};

Task<std::optional<ReportVersion>> ReadReportVersion(std::shared_ptr<kit::AgentRuntime> runtime,
    kit::SourceRef ref, std::string conversation) {
  if (const auto* shared = std::get_if<kit::SharedContextRef>(&ref)) {
    auto item = co_await runtime->Projects().ReadContextAsync(*shared);
    if (!item.Succeeded()) co_return std::nullopt;
    auto report = ReadImportedReport(item.Value());
    if (!report) co_return std::nullopt;
    co_return ReportVersion{std::move(ref), std::move(report->name), "Imported report", std::move(report->summary)};
  }
  const auto* artifact = std::get_if<kit::ArtifactRef>(&ref);
  if (!artifact) co_return std::nullopt;
  auto record = co_await runtime->Artifacts().ReadAsync(*artifact);
  if (!record.Succeeded() || record->metadata.type != VerificationEvidence) co_return std::nullopt;
  auto preview = co_await runtime->Artifacts().PreviewAsync(*artifact);
  if (!preview.Succeeded()) co_return std::nullopt;
  co_return ReportVersion{ref, record->metadata.name, std::move(conversation), std::move(preview->summary)};
}

kit::Async<ReworkChoices> ReadReworkChoices(std::shared_ptr<kit::AgentRuntime> runtime, kit::SessionSummary session,
    std::vector<kit::ArtifactRef> local, kit::ArtifactRef deck, kit::PartId page) {
  using Result = kit::AgentResult<ReworkChoices>;
  auto record = co_await runtime->Artifacts().ReadAsync(deck);
  if (!record.Succeeded()) co_return Result::Failure(record.Error());
  if (record->session != session.id) co_return Result::Failure({.code = kit::ErrorCode::PermissionDenied,
      .message = "Open the conversation that owns this presentation to rework it."});

  std::vector<kit::SourceRef> inputs;
  for (const auto& edge : record->dependencies) {
    if (edge.output_part == page && edge.input.parts.empty() && !edge.input.text_range &&
        std::ranges::find(inputs, edge.input.source) == inputs.end()) inputs.push_back(edge.input.source);
  }
  ReworkChoices choices;
  for (const auto& input : inputs) {
    auto report = co_await ReadReportVersion(runtime, input, {});
    if (report) choices.previous.push_back(std::move(*report));
  }
  if (choices.previous.empty()) co_return Result::Success(std::move(choices));

  std::vector<std::pair<kit::SourceRef, std::string>> candidates;
  for (auto& ref : local) candidates.emplace_back(std::move(ref), session.title);
  if (session.project) {
    auto project = co_await runtime->Projects().ReadAsync(*session.project);
    if (!project.Succeeded()) co_return Result::Failure(project.Error());
    for (const auto& report : project->shared_context) candidates.emplace_back(report, std::string{});
    std::optional<kit::PageCursor> cursor;
    do {
      auto list = co_await runtime->Sessions().ListAsync({.project = session.project}, cursor);
      if (!list.Succeeded()) co_return Result::Failure(list.Error());
      for (const auto& member : list->sessions) {
        if (member.id == session.id) continue;
        auto opened = co_await runtime->Sessions().OpenAsync(member.id);
        if (!opened.Succeeded()) continue;
        if (auto current = opened.Value()->Snapshot()) {
          for (const auto& ref : current->artifacts) candidates.emplace_back(ref, member.title);
        }
      }
      cursor = list->next;
    } while (cursor);
  }
  for (auto& [ref, title] : candidates) {
    if (std::ranges::find(choices.replacement, ref, &ReportVersion::ref) != choices.replacement.end()) continue;
    auto report = co_await ReadReportVersion(runtime, ref, std::move(title));
    if (report) choices.replacement.push_back(std::move(*report));
  }
  co_return Result::Success(std::move(choices));
}

View ReportChoice(const ReportVersion& report, bool selected, std::function<void()> choose) {
  const auto* artifact = std::get_if<kit::ArtifactRef>(&report.ref);
  const auto revision = report.Version();
  auto name = report.name + " v" + std::to_string(revision);
  if (!report.conversation.empty()) name += "  /  " + report.conversation;
  return Column{
      Button(StringVariant::Format(selected ? ::app::strings::ui_selected_0 : ::app::strings::ui_use_0, name)).OnClick(std::move(choose)),
      Text(report.conclusion),
  }.With(Spacing(4.0F)).Key((artifact ? artifact->id.value : std::get<kit::SharedContextRef>(report.ref).item.value) +
      "/" + std::to_string(revision));
}

std::optional<View> WorkspaceReportPicker([[maybe_unused]] const std::shared_ptr<CodeWorkspaces>& workspaces,
    [[maybe_unused]] const kit::SessionSummary& session, [[maybe_unused]] std::shared_ptr<kit::AgentRuntime> runtime,
    [[maybe_unused]] std::function<void(ImportedPresentationReport)> imported) {
#ifdef __EMSCRIPTEN__
  if (workspaces && session.workspace && session.project) {
    auto folder = workspaces->Find(*session.workspace);
    if (folder && !folder->browser_name.empty()) {
      return BrowserWorkspaceReportControl(std::move(runtime), *session.project, workspaces->BrowserStore(),
          folder->id, folder->browser_name, std::move(imported));
    }
  }
#endif
  return {};
}

[[huxerui::composable]]
View ReportReworkDialog(DialogContext dialog, std::shared_ptr<kit::AgentRuntime> runtime,
                       std::shared_ptr<kit::Conversation> conversation, kit::ArtifactRef deck, kit::PartId page,
                       std::size_t slide, std::shared_ptr<CodeWorkspaces> workspaces) {
  const auto tasks = UseTaskScope();
  const auto choices = UseState(std::shared_ptr<const ReworkChoices>{});
  const auto original = UseState(std::size_t{0});
  const auto replacement = UseState(std::optional<kit::SourceRef>{});
  const auto imports = UseState(std::uint64_t{0});
  const auto request = UseState(std::optional<kit::CommandId>{});
  const auto busy = UseState(false);
  const auto accepted = UseState(false);
  const auto error = UseState(std::string{});
  Lifecycle([tasks, runtime, conversation, deck, page, choices, error] {
    auto loading = tasks.Launch([runtime, conversation, deck, page, choices, error]() -> Task<void> {
      auto current = conversation->Snapshot();
      if (!current) { error = "The conversation is unavailable."; co_return; }
      auto result = co_await ReadReworkChoices(runtime, current->summary, current->artifacts, deck, page);
      if (!result.Succeeded()) { error = result.Error().message; co_return; }
      choices = std::make_shared<const ReworkChoices>(std::move(result).Value());
    });
    return [loading] { loading.Cancel(); };
  }, conversation, deck, page, imports.Get());

  std::vector<View> body{Text(::app::strings::ui_replace_verification_report, TextRole::Title),
      Text(StringVariant::Format(::app::strings::ui_slide_0_presentation_v_1, slide, deck.version), TextRole::Label)};
  const auto available = choices.Get();
  if (accepted.Get()) {
    body.push_back(Text(::app::strings::ui_return_to_the_conversation_to_review_the_bfe8e7));
  } else if (available && !available->previous.empty()) {
    const auto& before = available->previous[original.Get()];
    body.push_back(Text(::app::strings::ui_current_source, TextRole::Label));
    if (available->previous.size() == 1) {
    body.push_back(Text(before.name + " v" + std::to_string(before.Version())));
      body.push_back(Text(before.conclusion));
    } else {
      for (std::size_t i = 0; i < available->previous.size(); ++i) {
        body.push_back(ReportChoice(available->previous[i], i == original.Get(), [original, replacement, busy, request, i] {
          if (busy.Get()) return;
          original = i;
          replacement = std::nullopt;
          request = std::nullopt;
        }));
      }
    }
    std::vector<View> reports;
    for (const auto& report : available->replacement) {
      if (report.ref == before.ref) continue;
      reports.push_back(ReportChoice(report, replacement.Get() == report.ref, [replacement, busy, request, ref = report.ref] {
        if (busy.Get() || replacement.Get() == ref) return;
        replacement = ref;
        request = std::nullopt;
      }));
    }
    if (auto current = conversation->Snapshot(); current && current->summary.project && !busy.Get()) {
      auto use_report = [imports, replacement, request](ImportedPresentationReport report) {
        replacement = kit::SourceRef{std::move(report.ref)};
        request = std::nullopt;
        imports = imports.Get() + 1;
      };
      if (auto folder = WorkspaceReportPicker(workspaces, current->summary, runtime, use_report))
        body.push_back(std::move(*folder));
      body.push_back(ImportReportControl(runtime, *current->summary.project, std::move(use_report)));
    }
    if (reports.empty()) body.push_back(Text(::app::strings::ui_no_other_report_is_available_in_this));
    else {
      body.push_back(Text(::app::strings::ui_replacement_source, TextRole::Label));
      body.push_back(ScrollView(Column(std::move(reports)).With(Spacing(10.0F)))
          .With(Frame{.max_height = 200.0F}, ScrollBar()));
    }
  } else if (available) {
    body.push_back(Text(::app::strings::ui_this_slide_has_no_available_verification_report));
  } else if (error->empty()) {
    body.push_back(Text(::app::strings::ui_loading_verification_reports, TextRole::Label));
  }
  if (!error->empty()) body.push_back(Text(error.Get(), TextRole::Label));

  std::vector<View> actions{Spacer(), Button(accepted.Get() ? ::app::strings::ui_done : ::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); })};
  if (replacement.Get() && !accepted.Get()) {
    actions.push_back(Button(::app::strings::ui_prepare_slide_change).OnClick([runtime, tasks, conversation, deck, page, choices, original,
        replacement, request, busy, accepted, error] {
      if (busy.Get() || !replacement.Get()) return;
      const auto current = conversation->Snapshot();
      if (!current) { error = "The conversation is unavailable."; return; }
      if (!request.Get()) request = kit::NewCommandId();
      kit::ReworkRequest plan{.session = current->summary.id, .baseline = deck, .parts = {page},
          .replacements = {{{choices.Get()->previous[original.Get()].ref}, {*replacement.Get()}}}};
      busy = true;
      error = "";
      tasks.Launch([runtime, plan = std::move(plan), command = *request.Get(), busy, accepted, error]() mutable -> Task<void> {
        auto result = co_await runtime->Artifacts().PrepareReworkAsync(command, std::move(plan));
        busy = false;
        if (result.Succeeded()) accepted = true;
        else error = result.Error().message;
      });
    }).With(Enabled(!busy.Get())));
  }
  body.push_back(Row(std::move(actions)).With(Spacing(8.0F)));
  return Column(std::move(body)).With(Frame{.width = 520.0F}, Padding(20.0F), Spacing(10.0F));
}

std::string DefaultExportFilename(std::string_view title, kit::Revision version, std::string fallback) {
  if (title.empty()) return fallback;
  std::string stem;
  stem.reserve(title.size());
  for (unsigned char ch : title) {
    if (ch < 32 || ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' ||
        ch == '"' || ch == '<' || ch == '>' || ch == '|') {
      if (!stem.empty() && stem.back() != ' ') stem.push_back(' ');
    } else {
      stem.push_back(static_cast<char>(ch));
    }
  }
  while (!stem.empty() && (stem.front() == ' ' || stem.front() == '.')) stem.erase(stem.begin());
  while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.')) stem.pop_back();
  if (stem.size() >= 5 && stem.ends_with(".pptx")) stem.resize(stem.size() - 5);
  while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.')) stem.pop_back();
  if (stem.empty()) return fallback;
  if (stem.size() > 64) {
    std::size_t cut = 64;
    while (cut > 0 && (static_cast<unsigned char>(stem[cut]) & 0xC0) == 0x80) --cut;
    stem.resize(cut);
    while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.')) stem.pop_back();
  }
  if (stem.empty()) return fallback;
  std::string candidate = version > 1 ? stem + "-v" + std::to_string(version) + ".pptx" : stem + ".pptx";
  return ValidatePresentationFilename(candidate).Succeeded() ? candidate : fallback;
}

[[huxerui::composable]]
View StagedExportDialog(DialogContext dialog, std::shared_ptr<kit::Conversation> conversation, kit::ArtifactRef artifact,
                        std::string deck_title = {}) {
  const auto tasks = UseTaskScope();
  const auto fallback_name = UseString(StringVariant::Format(::app::strings::ui_presentation_v_0_pptx, artifact.version));
  const auto name = UseState(TextEditingValue::FromText(DefaultExportFilename(deck_title, artifact.version, fallback_name)));
  const auto command = UseState(std::optional<kit::CommandId>{});
  const auto busy = UseState(false);
  const auto accepted = UseState(false);
  const auto error = UseState(std::string{});
  const auto submit = [tasks, name, command, busy, accepted, error, conversation, artifact] {
    if (busy.Get() || accepted.Get()) return;
    auto valid = ValidatePresentationFilename(name->text);
    if (!valid.Succeeded()) { error = valid.Error().message; return; }
    if (!command.Get()) command = kit::NewCommandId();
    busy = true;
    error = "";
    tasks.Launch([conversation, artifact, id = *command.Get(), file_name = name->text,
                  busy, accepted, error]() -> Task<void> {
      kit::ArtifactAction action{artifact, std::string(ExportStagedPresentation), JsonValue{file_name}};
      auto result = co_await conversation->DispatchArtifactActionAsync(id, std::move(action));
      busy = false;
      if (result.Succeeded()) accepted = true;
      else error = result.Error().message;
    });
  };
  const auto colors = UseTheme().colors;
  const auto field_style = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);
  auto navigation = PresentationNavigationStyle(UseEnvironment<ButtonStyle>(), colors.on_surface_variant);
  navigation.minimum_height = 34.0F;
  std::vector<View> body{Row{Text(::app::strings::ui_export_powerpoint, TextRole::Title).With(Grow()),
      Text(StringVariant::Format(::app::strings::ui_version_0, artifact.version), TextRole::Label)}
      .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))};
  if (accepted.Get()) {
    body.push_back(Text(::app::strings::ui_return_to_the_conversation_to_review_the_9860c0));
  } else {
    body.push_back(ProvideEnvironment(field_style, TextField(name).Label(::app::strings::ui_file_name).Variant(TextFieldVariant::Outlined)
        .OnChanged([name, command, busy, error](const TextEditingValue& value) {
          if (busy.Get()) return;
          if (name->text != value.text) command = std::nullopt;
          name = value;
          error = "";
        }).OnSubmitted(submit).With(Enabled(!busy.Get())).Key("ppt-review-export-name")));
  }
  if (!error->empty()) body.push_back(Text(error.Get(), TextRole::Label).Style({Font::System(12.0F), colors.error}));
  auto dismiss = Button(accepted.Get() ? ::app::strings::ui_done : ::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); }).With(Enabled(!busy.Get()));
  std::vector<View> actions{Spacer(), accepted.Get() ? std::move(dismiss) : ProvideEnvironment(navigation, std::move(dismiss))};
  if (!accepted.Get())
    actions.push_back(Button(::app::strings::ui_review_export).OnClick(submit).With(Enabled(!busy.Get() && !name->text.empty())));
  body.push_back(Row(std::move(actions)).With(Spacing(8.0F)));
  return Column(std::move(body)).With(Frame{.width = 440.0F}, Padding(18.0F), Spacing(12.0F),
      CrossAlign(CrossAxisAlignment::Stretch));
}

struct ThemePickerOption {
  std::optional<PresentationTheme> preset;
  StringVariant label;
  unsigned swatch;
  bool operator==(const ThemePickerOption&) const = default;
};

[[huxerui::composable]]
View PresentationThemePicker(const PresentationOutline& outline, kit::ArtifactRef artifact,
                             std::shared_ptr<kit::Conversation> conversation, std::string key) {
  const auto tasks = UseTaskScope();
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const auto colors = UseTheme().colors;
  std::vector<ThemePickerOption> options;
  std::size_t selected = 0;
  if (outline.custom_palette) {
    const auto& custom = *outline.custom_palette;
    options.push_back({std::nullopt, custom.name.empty() ? StringVariant(::app::strings::ui_ppt_theme) : StringVariant(custom.name),
        custom.accent});
    selected = 0;
  } else {
    selected = PresentationThemeIndex(outline.theme);
  }
  for (const auto theme : kPresentationThemes) {
    options.push_back({theme, PresentationThemeLabel(theme), ResolvePresentationPalette(theme, false).accent});
  }
  const bool has_custom = outline.custom_palette.has_value();
  const auto current_preset = outline.theme;
  const auto snapshot = conversation->Snapshot();
  const bool run_active = snapshot && snapshot->summary.active_run.has_value();
  auto select = Select(std::move(options), selected, [](const ThemePickerOption& option) {
    return Row{
        Column{}.With(Frame{.width = 9.0F, .height = 9.0F}, CornerRadius(5.0F), Background(SlideColor(option.swatch))),
        Text(option.label).LineLimit(1).Overflow(TextOverflow::Ellipsis),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Semantics{.label = option.label});
  }).Label(::app::strings::ui_ppt_theme).OnChanged([tasks, busy, error, has_custom, current_preset, artifact, conversation](std::size_t chosen) {
    if (busy.Get()) return;
    if (const auto snap = conversation->Snapshot(); snap && snap->summary.active_run) return;
    const std::size_t offset = has_custom ? 1 : 0;
    if (chosen < offset || chosen - offset >= kPresentationThemes.size()) return;
    const auto next = kPresentationThemes[chosen - offset];
    if (!has_custom && current_preset == next) return;
    busy = true;
    error = "";
    tasks.Launch([conversation, artifact, next, busy, error]() -> Task<void> {
      kit::ArtifactAction action{artifact, std::string(RestylePresentation),
          JsonValue{JsonValue::Object{{"theme", JsonValue{std::string(PresentationThemeName(next))}}}}};
      auto result = co_await conversation->DispatchArtifactActionAsync(kit::NewCommandId(), std::move(action));
      busy = false;
      if (!result.Succeeded()) error = result.Error().message;
    });
  }).With(Frame{.width = 160.0F}, Enabled(!busy.Get() && !run_active)).Key(std::move(key));
  if (error->empty()) return select;
  return Column{
      std::move(select),
      Text(error.Get(), TextRole::Label).Style({Font::System(11.0F), colors.error}),
  }.With(Spacing(4.0F));
}

[[huxerui::composable]]
View PresentationReviseDrawer(kit::ArtifactRef artifact, std::size_t current_slide,
                              std::shared_ptr<kit::Conversation> conversation, std::function<void()> close,
                              std::string key_prefix) {
  const auto tasks = UseTaskScope();
  const auto slide_only = UseState(true);
  const auto text = UseState(TextEditingValue::FromText({}));
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const auto colors = UseTheme().colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  const auto field_style = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);
  const auto nav = PresentationNavigationStyle(buttons, colors.on_surface_variant);
  const auto submit = [tasks, slide_only, text, busy, error, artifact, current_slide, conversation, close] {
    if (busy.Get()) return;
    const auto& raw = text->text;
    if (raw.find_first_not_of(" \t\r\n") == std::string::npos) return;
    busy = true;
    error = "";
    const std::int64_t target_slide = slide_only.Get() ? static_cast<std::int64_t>(current_slide) : 0;
    tasks.Launch([conversation, artifact, target_slide, feedback = raw, busy, error, close]() -> Task<void> {
      kit::ArtifactAction action{artifact, std::string(RevisePresentationSlide),
          JsonValue{JsonValue::Object{{"slide", JsonValue{target_slide}}, {"text", JsonValue{feedback}}}}};
      auto result = co_await conversation->DispatchArtifactActionAsync(kit::NewCommandId(), std::move(action));
      busy = false;
      if (result.Succeeded()) close();
      else error = result.Error().message;
    });
  };
  auto scope_slide = Button(::app::strings::ui_ppt_revise_this_slide)
      .OnClick([slide_only] { slide_only = true; }).With(Enabled(!busy.Get())).Key(key_prefix + "-scope-slide");
  auto scope_deck = Button(::app::strings::ui_ppt_revise_whole_deck)
      .OnClick([slide_only] { slide_only = false; }).With(Enabled(!busy.Get())).Key(key_prefix + "-scope-deck");
  const auto active_style = PreviewSecondaryButton(buttons, colors);
  std::vector<View> rows{
      Row{
          ProvideEnvironment(slide_only.Get() ? active_style : nav, std::move(scope_slide)),
          ProvideEnvironment(slide_only.Get() ? nav : active_style, std::move(scope_deck)),
          Spacer(),
          ProvideEnvironment(nav, Button(::app::strings::ui_cancel).OnClick(close).With(Enabled(!busy.Get()))),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
      ProvideEnvironment(field_style, Row{
          TextField(text).Label(::app::strings::ui_ppt_revise_placeholder)
              .Variant(TextFieldVariant::Outlined)
              .OnChanged([text, error](const TextEditingValue& value) {
                text = value;
                error = "";
              }).OnSubmitted(submit).With(Enabled(!busy.Get()), Grow()).Key(key_prefix + "-input"),
          ProvideEnvironment(PreviewPrimaryButton(buttons, colors), Button(::app::strings::ui_ppt_apply_revision)
              .OnClick(submit)
              .With(Enabled(!busy.Get() && text->text.find_first_not_of(" \t\r\n") != std::string::npos))
              .Key(key_prefix + "-submit")),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))),
  };
  if (!error->empty()) rows.push_back(Text(error.Get(), TextRole::Label).Style({Font::System(12.0F), colors.error}));
  return Column(std::move(rows)).With(Padding(10.0F), Spacing(8.0F), CornerRadius(8.0F),
      Border{colors.outline}, Background(colors.surface_container_low), CrossAlign(CrossAxisAlignment::Stretch))
      .Key(key_prefix + "-drawer");
}

View PresentationThemeBadge(const PresentationOutline& outline, const ColorScheme& colors) {
  const auto palette = ResolveDeckPalette(outline, false);
  const StringVariant label = outline.custom_palette && !outline.custom_palette->name.empty()
      ? StringVariant(outline.custom_palette->name)
      : PresentationThemeLabel(outline.theme.value_or(PresentationTheme::Editorial));
  return Row{
      Column{}.With(Frame{.width = 8.0F, .height = 8.0F}, CornerRadius(4.0F), Background(SlideColor(palette.accent))),
      Text(label, TextRole::Label)
          .Style({Font::System(11.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis),
  }.With(Spacing(5.0F), Padding(EdgeInsets::Symmetric(7.0F, 3.0F)), CornerRadius(10.0F),
      Background(colors.surface_container_high), CrossAlign(CrossAxisAlignment::Center))
      .Key("presentation-theme-badge");
}

View PresentationSlideStrip(const PresentationOutline& outline, std::size_t active,
                            const std::function<void(std::size_t)>& select, const ColorScheme& colors) {
  std::vector<View> pills;
  for (std::size_t i = 0; i < outline.slides.size(); ++i) {
    const bool selected = i == active;
    const auto open = [select, i] { select(i); };
    const auto number = std::to_string(i + 1);
    const auto& title = outline.slides[i].title;
    pills.push_back(Row{
        Text(number, TextRole::Label)
            .Style({Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                selected ? colors.primary : colors.on_surface_variant}),
        Text(title, TextRole::Label)
            .Style({Font::System(11.0F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                selected ? colors.on_primary_container : colors.on_surface_variant})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis),
    }.OnClick(open).On<ViewEvents::KeyDown>([open](const KeyEvent& event) {
      if (event.key != Key::Enter && event.key != Key::Space) return false;
      if (!event.repeat) open();
      return true;
    }).With(Focusable{}, PointerCursor(PointerCursorKind::Hand), Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center),
        Frame{.max_width = 165.0F}, Padding(EdgeInsets::Symmetric(8.0F, 4.0F)), CornerRadius(6.0F),
        Border{selected ? colors.primary : colors.outline},
        Background(selected ? colors.primary_container : colors.surface_container_low),
        Semantics{.role = SemanticRole::Button,
            .label = StringVariant::Format(::app::strings::ui_slide_number_and_title, i + 1, title),
            .selected = selected})
        .Key("presentation-review-pill/" + number));
  }
  return ScrollView(Flow(std::move(pills)).With(Spacing(6.0F)))
      .With(Frame{.max_height = 68.0F}, ScrollBar()).Key("presentation-review-strip");
}

void TagEmbeddedIllustrationPages(PresentationOutline& outline) {
  for (std::size_t i = 0; i < outline.slides.size(); ++i) {
    auto& slide = outline.slides[i];
    if (slide.media && slide.media->starts_with("embedded") && slide.media->find(':') == std::string::npos) {
      slide.media = "embedded:" + std::to_string(i + 1);
    }
  }
}

struct LayoutOption {
  SlideLayout layout;
  std::string_view label;
  bool operator==(const LayoutOption&) const = default;
};

constexpr std::array<LayoutOption, 15> kSlideLayoutOptions{{
    {SlideLayout::Cover, "Cover"},
    {SlideLayout::Section, "Section"},
    {SlideLayout::Editorial, "Editorial"},
    {SlideLayout::List, "List"},
    {SlideLayout::Cards, "Cards"},
    {SlideLayout::Metrics, "Metrics"},
    {SlideLayout::Comparison, "Comparison"},
    {SlideLayout::Flow, "Flow"},
    {SlideLayout::Timeline, "Timeline"},
    {SlideLayout::Relationship, "Relationship"},
    {SlideLayout::Table, "Table"},
    {SlideLayout::Chart, "Chart"},
    {SlideLayout::Quote, "Quote"},
    {SlideLayout::Code, "Code"},
    {SlideLayout::Image, "Image"},
}};

[[huxerui::composable]]
View PresentationDirectEditDrawer(PresentationOutline outline, std::size_t slide_index, kit::ArtifactRef artifact,
                                  std::shared_ptr<kit::Conversation> conversation, std::function<void()> close,
                                  std::string key_prefix) {
  const auto tasks = UseTaskScope();
  const auto& initial = outline.slides[slide_index];
  std::string initial_bullets;
  for (const auto& b : initial.bullets) {
    if (!initial_bullets.empty()) initial_bullets += '\n';
    initial_bullets += b;
  }
  const auto title = UseState(TextEditingValue::FromText(initial.title));
  const auto bullets = UseState(TextEditingValue::FromText(initial_bullets));
  const auto layout = UseState(ResolveSlideLayout(outline, slide_index, false));
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  Lifecycle([title, bullets, layout, error, initial_title = initial.title, initial_bullets,
             initial_layout = ResolveSlideLayout(outline, slide_index, false)] {
    title = TextEditingValue::FromText(initial_title);
    bullets = TextEditingValue::FromText(initial_bullets);
    layout = initial_layout;
    error = "";
  }, artifact, slide_index);

  const auto colors = UseTheme().colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  const auto field_style = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);
  const auto nav = PresentationNavigationStyle(buttons, colors.on_surface_variant);

  const auto save = [tasks, outline, slide_index, artifact, conversation, title, bullets, layout, busy, error, close] {
    if (busy.Get()) return;
    if (title->text.find_first_not_of(" \t\r\n") == std::string::npos) {
      error = "Slide title cannot be empty.";
      return;
    }
    auto next_deck = outline;
    TagEmbeddedIllustrationPages(next_deck);
    auto& target = next_deck.slides[slide_index];
    target.title = title->text;
    target.layout = layout.Get();
    target.bullets.clear();
    std::istringstream stream(bullets->text);
    for (std::string line; std::getline(stream, line);) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.find_first_not_of(" \t") != std::string::npos) {
        target.bullets.push_back(std::move(line));
        if (target.bullets.size() >= 6) break;
      }
    }
    busy = true;
    error = "";
    tasks.Launch([conversation, artifact, next_deck = std::move(next_deck), slide_index, busy, error, close]() -> Task<void> {
      kit::ArtifactAction action{artifact, std::string(UpdatePresentationOutline),
          JsonValue{JsonValue::Object{
              {"outline", WritePresentationOutline(next_deck)},
              {"summary", JsonValue{"Edited slide " + std::to_string(slide_index + 1)}},
          }}};
      auto result = co_await conversation->DispatchArtifactActionAsync(kit::NewCommandId(), std::move(action));
      busy = false;
      if (result.Succeeded()) close();
      else error = result.Error().message;
    });
  };

  std::vector<LayoutOption> layout_opts(kSlideLayoutOptions.begin(), kSlideLayoutOptions.end());
  std::size_t selected_layout = 0;
  for (std::size_t i = 0; i < layout_opts.size(); ++i) {
    if (layout_opts[i].layout == layout.Get()) { selected_layout = i; break; }
  }

  std::vector<View> rows{
      Row{
          Text(::app::strings::ui_ppt_direct_edit_heading, TextRole::Label)
              .Style({Font::System(12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
          Spacer(),
          ProvideEnvironment(nav, Button(::app::strings::ui_cancel).OnClick(close).With(Enabled(!busy.Get()))),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
      ProvideEnvironment(field_style, Row{
          TextField(title).Label(::app::strings::ui_slide_title).Variant(TextFieldVariant::Outlined)
              .OnChanged([title, error](const TextEditingValue& v) { title = v; error = ""; })
              .With(Enabled(!busy.Get()), Grow()).Key(key_prefix + "-title"),
          Select(layout_opts, selected_layout, [](const LayoutOption& opt) {
            return Text(std::string(opt.label)).LineLimit(1).Overflow(TextOverflow::Ellipsis);
          }).Label(::app::strings::ui_ppt_layout).OnChanged([layout, layout_opts](std::size_t chosen) {
            if (chosen < layout_opts.size()) layout = layout_opts[chosen].layout;
          }).With(Frame{.width = 148.0F}, Enabled(!busy.Get())).Key(key_prefix + "-layout"),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))),
      ProvideEnvironment(field_style, TextField(bullets).Label(::app::strings::ui_bullets_one_per_line)
          .Variant(TextFieldVariant::Outlined)
          .LineLimits(TextFieldLineLimits::MultiLine(3, 6))
          .OnChanged([bullets, error](const TextEditingValue& v) { bullets = v; error = ""; })
          .With(Enabled(!busy.Get())).Key(key_prefix + "-bullets")),
      Row{
          Spacer(),
          ProvideEnvironment(PreviewPrimaryButton(buttons, colors),
              Button(::app::strings::ui_ppt_save_direct_edit).OnClick(save)
                  .With(Enabled(!busy.Get() && title->text.find_first_not_of(" \t\r\n") != std::string::npos))
                  .Key(key_prefix + "-save")),
      }.With(Spacing(8.0F)),
  };
  if (!error->empty()) rows.push_back(Text(error.Get(), TextRole::Label).Style({Font::System(12.0F), colors.error}));
  return Column(std::move(rows)).With(Padding(10.0F), Spacing(8.0F), CornerRadius(8.0F),
      Border{colors.outline}, Background(colors.surface_container_low), CrossAlign(CrossAxisAlignment::Stretch))
      .Key(key_prefix + "-drawer");
}

[[huxerui::composable]]
View StagedPresentationReview(PresentationOutline outline, std::optional<std::size_t> screenshot_page, kit::ArtifactRef artifact,
                              std::shared_ptr<kit::Conversation> conversation, std::shared_ptr<kit::AgentRuntime> runtime,
                              State<kit::AgentChatDraftSources> draft,
                              State<PresentationReviewPages> pages, std::shared_ptr<CodeWorkspaces> workspaces) {
  const auto tasks = UseTaskScope();
  const auto application = UseApplication();
  const auto picker = UseOptionalPreviewFilePicker();
  const auto theme = UseTheme();
  const auto selection = UseState(std::optional<kit::SourceSlice>{});
  const auto revising = UseState(false);
  const auto editing = UseState(false);
  const auto mutating = UseState(false);
  const auto export_busy = UseState(false);
  const auto export_status = UseState(std::string{});
  const auto export_error = UseState(std::string{});
  const auto dialogs = UseOptionalPreviewDialogs();
  const auto version = std::pair{artifact.id, artifact.version};
  const auto& saved = pages.Get();
  const auto page = saved.find(version);
  std::size_t index = 0;
  if (page != saved.end()) {
    const auto number = PresentationPartPage(page->second);
    if (!number || *number > outline.slides.size()) return Text(::app::strings::ui_this_slide_could_not_be_found_in);
    index = *number - 1;
  }
  const auto part = SlidePart(index);
  const auto& slide = outline.slides[index];
  const auto select_page = [pages, version, selection](std::size_t value) {
    selection = std::nullopt;
    auto updated = pages.Get();
    updated.insert_or_assign(version, SlidePart(value));
    pages = std::move(updated);
  };
  const auto select_field = [selection, artifact, part](std::size_t offset, std::size_t size) {
    selection = kit::SourceSlice{artifact, {}, kit::SourceTextRange{part, offset, offset + size}};
  };
  const auto& colors = theme.colors;
  const auto navigation = PresentationNavigationStyle(UseEnvironment<ButtonStyle>(), colors.on_surface_variant);
  std::optional<View> screenshot;
  if (screenshot_page == index + 1) {
    const auto picture = PresentationScreenshotPart(index + 1);
    screenshot = SlideScreenshot(runtime, artifact, index + 1, [selection, artifact, picture] {
      selection = kit::SourceSlice{artifact, {picture}};
    }).Key(picture.value);
  }
  const auto current = conversation->Snapshot();
  const bool owns_deck = current && std::ranges::find(current->artifacts, artifact) != current->artifacts.end();
  const bool run_active = current && current->summary.active_run.has_value();
  const bool can_modify = owns_deck && (current->summary.agent.id == PptAgent || current->summary.agent.id == GeneralAgent);
  const auto untitled_slide = UseString(::app::strings::ui_untitled_slide);

  const auto apply_deck_mutation = [tasks, conversation, artifact, pages, mutating, export_error](
      PresentationOutline next_deck, std::size_t next_index, std::string summary) {
    if (mutating.Get()) return;
    mutating = true;
    export_error = "";
    tasks.Launch([conversation, artifact, pages, next_deck = std::move(next_deck), next_index,
                  summary = std::move(summary), mutating, export_error]() -> Task<void> {
      kit::ArtifactAction action{artifact, std::string(UpdatePresentationOutline),
          JsonValue{JsonValue::Object{
              {"outline", WritePresentationOutline(next_deck)},
              {"summary", JsonValue{summary}},
          }}};
      auto result = co_await conversation->DispatchArtifactActionAsync(kit::NewCommandId(), std::move(action));
      mutating = false;
      if (!result.Succeeded()) {
        export_error = result.Error().message;
        co_return;
      }
      auto updated = pages.Get();
      updated.insert_or_assign({artifact.id, artifact.version + 1}, SlidePart(next_index));
      pages = std::move(updated);
    });
  };

  const auto make_export_view = [outline](std::size_t p, std::optional<ImageAsset> illus,
                                          std::optional<ImageAsset> shot) -> View {
    return ExportSlideSurface(outline, p, std::move(illus), std::move(shot));
  };
  const auto exporting_label = UseString(::app::strings::ui_ppt_exporting_progress);
  const auto pdf_done_label = UseString(::app::strings::ui_ppt_exported_pdf);
  const auto png_done_label = UseString(::app::strings::ui_ppt_exported_pngs);
  const auto temporary = PictureReviewDirectory(application);
  const auto start_media_export = [tasks, application, picker, theme, runtime, artifact, outline, screenshot_page,
                                   temporary, make_export_view, export_busy, export_status, export_error,
                                   exporting_label, pdf_done_label, png_done_label](bool as_pdf) {
    if (export_busy.Get()) return;
    if (!temporary) {
      export_error = "Temporary directory is unavailable for export.";
      return;
    }
    export_busy = true;
    export_error = "";
    export_status = exporting_label;
    tasks.Launch([application, picker, theme, runtime, artifact, outline, screenshot_page, temporary = *temporary,
                  make_export_view, as_pdf, export_busy, export_status, export_error,
                  exporting_label, pdf_done_label, png_done_label]() -> Task<void> {
      auto on_progress = [export_status, exporting_label](std::size_t done, std::size_t total) {
        export_status = exporting_label + " (" + std::to_string(done) + " / " + std::to_string(total) + ")";
      };
      auto result = co_await (as_pdf
          ? ExportPresentationPdfAsync(application, picker, theme, runtime, artifact, outline,
                screenshot_page, temporary, make_export_view, on_progress)
          : ExportPresentationPngsAsync(application, picker, theme, runtime, artifact, outline,
                screenshot_page, temporary, make_export_view, on_progress));
      export_busy = false;
      if (!result.Succeeded()) {
        export_status = "";
        export_error = result.Error().message;
        co_return;
      }
      if (result->cancelled) {
        export_status = "";
        co_return;
      }
      export_status = as_pdf ? pdf_done_label
          : (png_done_label + " (" + std::to_string(result->exported_pages) + ")");
    });
  };

  std::vector<View> actions{
      ProvideEnvironment(navigation, Button(::app::strings::ui_select_slide)
          .OnClick([selection, artifact, part] { selection = kit::SourceSlice{artifact, {part}}; })),
  };
  if (owns_deck) {
    actions.push_back(ProvideEnvironment(navigation,
        Button(::app::strings::ui_replace_report_on_slide).OnClick([dialogs, runtime, conversation, artifact, part, index, workspaces] {
      if (!dialogs) return;
      ShowPreviewDialog(*dialogs, DialogFactory{[runtime, conversation, artifact, part, index, workspaces](DialogContext dialog) {
        return ReportReworkDialog(dialog, runtime, conversation, artifact, part, index + 1, workspaces);
      }});
    })));
  }
  if (can_modify) {
    actions.push_back(PresentationThemePicker(outline, artifact, conversation, "presentation-review-theme"));
    actions.push_back(ProvideEnvironment(navigation,
        Button(::app::strings::ui_ppt_direct_edit).OnClick([editing, revising] {
          const bool next = !editing.Get();
          editing = next;
          if (next) revising = false;
        }).With(Enabled(!mutating.Get() && !run_active)).Key("presentation-review-direct-edit")));
    actions.push_back(ProvideEnvironment(navigation,
        Button(::app::strings::ui_ppt_revise_slide).OnClick([revising, editing] {
          const bool next = !revising.Get();
          revising = next;
          if (next) editing = false;
        }).With(Enabled(!mutating.Get() && !run_active)).Key("presentation-review-revise")));
    actions.push_back(ProvideEnvironment(PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors),
        Button(::app::strings::ui_export_powerpoint).OnClick([dialogs, conversation, artifact, deck_title = outline.title] {
      if (!dialogs) return;
      ShowPreviewDialog(*dialogs, DialogFactory{[conversation, artifact, deck_title](DialogContext dialog) {
        return StagedExportDialog(dialog, conversation, artifact, deck_title);
      }});
    })));
  }
  if (picker && picker->CanSaveFiles()) {
    actions.push_back(ProvideEnvironment(navigation,
        Button(::app::strings::ui_ppt_export_pdf).OnClick([start_media_export] { start_media_export(true); })
            .With(Enabled(!export_busy.Get())).Key("presentation-review-export-pdf")));
  }
  if (picker && picker->CanOpenDirectories(true)) {
    actions.push_back(ProvideEnvironment(navigation,
        Button(::app::strings::ui_ppt_export_png).OnClick([start_media_export] { start_media_export(false); })
            .With(Enabled(!export_busy.Get())).Key("presentation-review-export-png")));
  }

  std::optional<View> page_ops;
  if (can_modify) {
    const bool ops_enabled = !mutating.Get() && !run_active;
    page_ops = ProvideEnvironment(navigation, Flow{
        Button(::app::strings::ui_ppt_move_left).OnClick([apply_deck_mutation, outline, index] {
          if (index == 0) return;
          auto next = outline;
          TagEmbeddedIllustrationPages(next);
          std::swap(next.slides[index - 1], next.slides[index]);
          apply_deck_mutation(std::move(next), index - 1, "Moved slide " + std::to_string(index + 1) + " left");
        }).With(Enabled(ops_enabled && index > 0)).Key("presentation-move-left"),
        Button(::app::strings::ui_ppt_move_right).OnClick([apply_deck_mutation, outline, index] {
          if (index + 1 >= outline.slides.size()) return;
          auto next = outline;
          TagEmbeddedIllustrationPages(next);
          std::swap(next.slides[index], next.slides[index + 1]);
          apply_deck_mutation(std::move(next), index + 1, "Moved slide " + std::to_string(index + 1) + " right");
        }).With(Enabled(ops_enabled && index + 1 < outline.slides.size())).Key("presentation-move-right"),
        Button(::app::strings::ui_ppt_duplicate_slide).OnClick([apply_deck_mutation, outline, index] {
          if (outline.slides.size() >= 30) return;
          auto next = outline;
          TagEmbeddedIllustrationPages(next);
          auto copy = next.slides[index];
          next.slides.insert(next.slides.begin() + static_cast<std::ptrdiff_t>(index + 1), std::move(copy));
          apply_deck_mutation(std::move(next), index + 1, "Duplicated slide " + std::to_string(index + 1));
        }).With(Enabled(ops_enabled && outline.slides.size() < 30)).Key("presentation-duplicate-slide"),
        Button(::app::strings::ui_ppt_insert_slide).OnClick([apply_deck_mutation, outline, index, untitled_slide] {
          if (outline.slides.size() >= 30) return;
          auto next = outline;
          TagEmbeddedIllustrationPages(next);
          SlideOutline blank{.title = untitled_slide, .layout = SlideLayout::List};
          next.slides.insert(next.slides.begin() + static_cast<std::ptrdiff_t>(index + 1), std::move(blank));
          apply_deck_mutation(std::move(next), index + 1, "Inserted slide " + std::to_string(index + 2));
        }).With(Enabled(ops_enabled && outline.slides.size() < 30)).Key("presentation-insert-slide"),
        Button(::app::strings::ui_ppt_delete_slide).OnClick([apply_deck_mutation, outline, index] {
          if (outline.slides.size() <= 1) return;
          auto next = outline;
          TagEmbeddedIllustrationPages(next);
          next.slides.erase(next.slides.begin() + static_cast<std::ptrdiff_t>(index));
          const std::size_t target = std::min(index, next.slides.size() - 1);
          apply_deck_mutation(std::move(next), target, "Deleted slide " + std::to_string(index + 1));
        }).With(Enabled(ops_enabled && outline.slides.size() > 1)).Key("presentation-delete-slide"),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)).Key("presentation-page-ops"));
  }

  const auto* chart = ChartFor(outline, slide);
  const auto palette = ResolveDeckPalette(outline, false);
  auto slide_view = VisualPresentationSlide(ComposeSlide(outline, index, screenshot_page == index + 1),
      chart ? std::optional{*chart} : std::nullopt, runtime, artifact, index + 1, [select_field, slide](std::size_t field) {
        if (field == 0) { select_field(0, slide.title.size()); return; }
        auto begin = slide.title.size() + 1;
        for (std::size_t i = 1; i < field; ++i) begin += slide.bullets[i - 1].size() + 1;
        select_field(begin, slide.bullets[field - 1].size());
      }, std::nullopt, std::move(screenshot), "presentation-slide", palette).With(Grow()).Key(part.value);
  std::vector<View> content{
      PreviewSlideControls(outline, index, select_page, navigation),
      std::move(slide_view),
  };
  if (outline.slides.size() > 1) content.push_back(PresentationSlideStrip(outline, index, select_page, colors));
  if (page_ops) content.push_back(std::move(*page_ops));
  content.push_back(Divider());
  content.push_back(Flow(std::move(actions)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
  if (!export_status->empty()) {
    content.push_back(Text(export_status.Get(), TextRole::Label)
        .Style({Font::System(12.0F), colors.on_surface_variant}).Key("presentation-export-status"));
  }
  if (!export_error->empty()) {
    content.push_back(Text(export_error.Get(), TextRole::Label)
        .Style({Font::System(12.0F), colors.error}).Key("presentation-export-error"));
  }
  if (can_modify && editing.Get()) {
    content.push_back(PresentationDirectEditDrawer(outline, index, artifact, conversation,
        [editing] { editing = false; }, "presentation-review-direct-edit"));
  }
  if (can_modify && revising.Get()) {
    content.push_back(PresentationReviseDrawer(artifact, index + 1, conversation,
        [revising] { revising = false; }, "presentation-review-revise"));
  }
  if (const auto selected = selection.Get()) {
    const auto key = selected->text_range ? part.value + "/" + std::to_string(selected->text_range->begin_utf8)
                                          : selected->parts.front().value;
    content.push_back(PreviewSourceActions(conversation, *selected, draft).Key(key));
  }
  const auto count = outline.slides.size();
  return Column(std::move(content)).On<ViewEvents::KeyDown>([revising, editing, select_page, index, count](const KeyEvent& event) {
    if (revising.Get() || editing.Get()) return false;
    if (event.key == Key::ArrowLeft && index > 0) { select_page(index - 1); return true; }
    if (event.key == Key::ArrowRight && index + 1 < count) { select_page(index + 1); return true; }
    return false;
  }).With(Focusable{}, Grow(), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

std::string_view PresentationFormKind(const kit::InteractionSnapshot& interaction) {
  const auto* form = std::get_if<kit::FormRequest>(&interaction.body);
  const auto* data = form ? std::get_if<JsonValue::Object>(&form->presentation.value) : nullptr;
  if (!data) return {};
  const auto found = data->find("kind");
  if (found == data->end()) return {};
  const auto* kind = std::get_if<std::string>(&found->second.value);
  return kind ? std::string_view(*kind) : std::string_view{};
}

std::optional<View> RenderForm(const kit::InteractionSnapshot& interaction,
                               std::shared_ptr<kit::Conversation> conversation, State<Drafts> drafts,
                               TaskScope tasks, const ButtonStyle& navigation, std::shared_ptr<kit::AgentRuntime> runtime,
                               const ColorScheme& colors, const TextFieldStyle& form_fields, const ButtonStyle& buttons,
                               const std::string& untitled_slide, std::function<void()> submitted) {
  const auto kind = PresentationFormKind(interaction);
  const auto& form = std::get<kit::FormRequest>(interaction.body);
  const auto* data = std::get_if<JsonValue::Object>(&form.presentation.value);
  const bool brief = kind == PresentationBrief;
  const bool edit = kind == PresentationOutlineReview;
  const bool preview = kind == PresentationExport;
  if (!brief && !edit && !preview) return {};
  const auto fixed = data->find("slide_count");
  const auto* slide_count = fixed != data->end() ? std::get_if<std::int64_t>(&fixed->second.value) : nullptr;

  FormDraft draft;
  PresentationOutline outline;
  if (!brief) {
    auto read = ReadPresentationOutline(data->at("outline"));
    if (!read.Succeeded()) return Text(read.Error().message);
    outline = std::move(read).Value();
  }
  if (auto saved = drafts->find(interaction.id); saved != drafts->end()) {
    draft = saved->second;
  } else if (edit) {
    draft = InitialDraft(outline);
  } else if (preview) {
    draft.fields.emplace("file_name", TextEditingValue::FromText("Presentation.pptx"));
  }

  auto save = [drafts, id = interaction.id](FormDraft value) {
    auto copy = drafts.Get();
    copy.insert_or_assign(id, std::move(value));
    drafts = std::move(copy);
  };
  auto page = [save, draft](std::size_t value) mutable { draft.page = value; save(draft); };
  auto text_field = [save, draft](std::string key, StringVariant label, bool multiline = false) {
    const auto found = draft.fields.find(key);
    const auto view_key = "ppt-" + key;
    return TextField(found == draft.fields.end() ? TextEditingValue::FromText({}) : found->second).Label(label)
        .Variant(TextFieldVariant::Outlined)
        .LineLimits(multiline ? TextFieldLineLimits::MultiLine(2, 3) : TextFieldLineLimits::SingleLine())
        .OnChanged([save, draft, key = std::move(key)](const TextEditingValue& value) mutable {
          draft.fields[key] = value;
          draft.error.clear();
          save(draft);
        }).Key(view_key);
  };
  auto submit = [tasks, conversation, drafts, save, draft, submitted = std::move(submitted),
                 id = interaction.id, version = interaction.version](
                    JsonValue answer) mutable {
    if (auto current = drafts->find(id); current != drafts->end() && current->second.submitting) return;
    draft.submitting = true;
    save(draft);
    tasks.Launch([conversation, drafts, id, version, submitted, data = std::move(answer)]() -> Task<void> {
      auto reply = co_await conversation->SubmitAsync(kit::NewCommandId(), {id, version, std::move(data)});
      if (reply.Succeeded()) submitted();
      auto current = drafts.Get();
      auto element = current.find(id);
      if (element == current.end()) co_return;
      if (reply.Succeeded()) current.erase(element);
      else {
        element->second.submitting = false;
        element->second.error = reply.Error().message;
      }
      drafts = std::move(current);
    });
  };

  std::vector<View> fields;
  std::vector<View> outline_actions;
  StringVariant action;
  JsonValue answer;
  if (edit) {
    fields.push_back(text_field("title", ::app::strings::ui_presentation_title));
    std::vector<View> editor{SlideStepper(draft.page, draft.slides.size(), page, navigation)};
    if (data->contains("includes_screenshot") && draft.page + 1 == draft.slides.size()) {
      editor.push_back(Text(::app::strings::ui_implementation_screenshot_will_appear_on_this_slide, TextRole::Label));
    }
    const auto& slide = draft.slides[draft.page];
    editor.push_back(TextField(slide.title).Label(::app::strings::ui_slide_title).Variant(TextFieldVariant::Outlined)
        .OnChanged([save, draft](const TextEditingValue& value) mutable {
          draft.slides[draft.page].title = value;
          draft.error.clear();
          save(draft);
        }).Key("slide-title-" + std::to_string(draft.page)));
    editor.push_back(TextField(slide.bullets).Label(::app::strings::ui_bullets_one_per_line).Variant(TextFieldVariant::Outlined)
        .LineLimits(TextFieldLineLimits::MultiLine(3, 6))
        .OnChanged([save, draft](const TextEditingValue& value) mutable {
          draft.slides[draft.page].bullets = value;
          draft.error.clear();
          save(draft);
        }).Key("slide-bullets-" + std::to_string(draft.page)));
    if (data->contains("report_summary")) {
      const auto& summary = ReadString(*data, "report_summary");
      auto bullets = EditedOutline(draft).slides[draft.page].bullets;
      if (bullets.size() < 6 && std::ranges::find(bullets, summary) == bullets.end()) {
        editor.push_back(ProvideEnvironment(navigation,
            Button(StringVariant::Format(::app::strings::ui_insert_summary_from_0, ReadString(*data, "report_name"))).OnClick([save, draft, summary]() mutable {
          auto text = draft.slides[draft.page].bullets.text;
          if (!text.empty() && !text.ends_with('\n')) text += '\n';
          text += summary;
          draft.slides[draft.page].bullets = TextEditingValue::FromText(std::move(text));
          save(draft);
        }).Key("ppt-insert-report-summary")));
      }
    }
    fields.push_back(OutlineColumns{
        OutlineSlideIndex(draft, page, colors, untitled_slide),
        Column(std::move(editor)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("outline-slide-editor"),
    });
    if (!slide_count) {
      outline_actions.push_back(ProvideEnvironment(PreviewSecondaryButton(buttons, colors),
          Button(::app::strings::ui_add_slide).OnClick([save, draft, untitled_slide]() mutable {
          if (draft.slides.size() >= 30) return;
          draft.page = draft.slides.size();
          draft.slides.push_back({TextEditingValue::FromText(untitled_slide), TextEditingValue::FromText({})});
          save(draft);
        }).With(Enabled(draft.slides.size() < 30))));
      outline_actions.push_back(ProvideEnvironment(navigation,
          Button(::app::strings::ui_remove_slide).OnClick([save, draft]() mutable {
          if (draft.slides.size() <= 1) return;
          draft.slides.erase(draft.slides.begin() + static_cast<std::ptrdiff_t>(draft.page));
          draft.page = std::min(draft.page, draft.slides.size() - 1);
          save(draft);
        }).With(Enabled(draft.slides.size() > 1))));
    }
    action = ::app::strings::ui_confirm_outline;
    answer = WritePresentationOutline(EditedOutline(draft));
  } else if (preview) {
    const auto& slide = outline.slides[draft.page];
    const bool has_screenshot = draft.page + 1 == outline.slides.size() && data->contains("screenshot_id") && data->contains("screenshot_version");
    std::optional<View> screenshot;
    if (has_screenshot) {
      kit::ArtifactRef ref{{ReadString(*data, "screenshot_id")},
          static_cast<kit::Revision>(std::get<std::int64_t>(data->at("screenshot_version").value))};
      screenshot = ScreenshotPreview(runtime, ref).Key(ref.id.value);
    }
    std::optional<kit::ArtifactRef> staged;
    if (data->contains("pptx_id") && data->contains("pptx_version")) {
      staged = kit::ArtifactRef{{ReadString(*data, "pptx_id")},
          static_cast<kit::Revision>(std::get<std::int64_t>(data->at("pptx_version").value))};
    }
    const auto* chart = ChartFor(outline, slide);
    fields.push_back(VisualPresentationSlide(ComposeSlide(outline, draft.page, has_screenshot),
        chart ? std::optional{*chart} : std::nullopt, runtime, std::move(staged), draft.page + 1, {}, InlineSlideHeight,
        std::move(screenshot), "presentation-slide", ResolveDeckPalette(outline, false)).Key(SlidePart(draft.page).value));
    action = ::app::strings::ui_review_export;
  } else {
    fields.push_back(Text(::app::strings::ui_presentation_brief, TextRole::Title));
    fields.push_back(text_field("audience", ::app::strings::ui_audience));
    fields.push_back(text_field("style", ::app::strings::ui_style));
    if (slide_count) fields.push_back(Text(StringVariant::Format(::app::strings::ui_goal_requires_0_slides, *slide_count), TextRole::Label));
    else fields.push_back(text_field("length", ::app::strings::ui_target_slide_count));
    fields.push_back(text_field("reference_notes", ::app::strings::ui_reference_notes, true));
    action = ::app::strings::ui_draft_outline;
  }
  auto submit_button = Button(action).OnClick(
      [edit, brief, submit, save, draft, answer = std::move(answer)]() mutable {
        if (edit) {
          auto valid = ReadPresentationOutline(answer);
          if (!valid.Succeeded()) { draft.error = valid.Error().message; save(draft); return; }
        } else {
          JsonValue::Object fields;
          auto add = [&](const char* key) {
            auto found = draft.fields.find(key);
            fields.emplace(key, JsonValue{found == draft.fields.end() ? std::string{} : found->second.text});
          };
          if (brief) {
            add("audience");
            add("style");
            add("length");
            add("reference_notes");
          } else {
            auto valid = ValidatePresentationFilename(draft.fields.at("file_name").text);
            if (!valid.Succeeded()) { draft.error = valid.Error().message; save(draft); return; }
            add("file_name");
          }
          answer = JsonValue{std::move(fields)};
        }
        submit(answer);
      }).With(Enabled(!draft.submitting));
  auto primary_action = ProvideEnvironment(PreviewPrimaryButton(buttons, colors), std::move(submit_button));
  if (brief) {
    if (!draft.error.empty()) fields.push_back(Text(draft.error, TextRole::Label));
    auto content = Column(std::move(fields)).With(Padding(12.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
    return ProvideEnvironment(form_fields, Column{
        ScrollView(std::move(content)).With(Frame{.max_height = 264.0F}, ScrollBar()).Key("ppt-form-scroll"),
        Row{Spacer(), std::move(primary_action)}.With(Padding(EdgeInsets{.right = 12.0F, .bottom = 8.0F, .left = 12.0F})),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), Border{colors.outline}, CornerRadius(8.0F),
           Background(colors.surface_container_high)));
  }
  const auto heading = edit ? ::app::strings::ui_edit_presentation_outline : ::app::strings::ui_presentation_preview;
  std::vector<View> header{Text(heading, TextRole::Title)
      .Style({Font::System(17.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})};
  if (preview) header.push_back(PreviewSlideControls(outline, draft.page, page, navigation));
  auto scroll = ScrollView(Column(std::move(fields)).With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)))
      .With(Frame{.max_height = preview ? InlineSlideHeight : 318.0F}, ScrollBar()).Key("ppt-form-scroll");
  std::vector<View> footer;
  if (preview) {
    const auto folder = ReadString(*data, "directory");
    footer.push_back(Row{
        Text(::app::strings::ui_export_folder, TextRole::Label).Style({Font::System(12.0F), colors.on_surface_variant}),
        Text(folder, TextRole::Label).Style({Font::System(12.0F), colors.on_surface_variant})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow(), Tooltip(folder)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)).Key("presentation-export-folder"));
    footer.push_back(Row{text_field("file_name", ::app::strings::ui_file_name).With(Grow()), std::move(primary_action)}
        .With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
  } else {
    footer.push_back(Row{Flow(std::move(outline_actions)).With(Grow(), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        std::move(primary_action)}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
  }
  if (!draft.error.empty()) footer.push_back(Text(draft.error, TextRole::Label).Style({Font::System(12.0F), colors.error}));
  return ProvideEnvironment(form_fields, Column{
      Column(std::move(header)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch), LayoutPriority(2.0F)),
      std::move(scroll),
      Column{Divider(), Column(std::move(footer)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))}
          .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch), LayoutPriority(3.0F)).Key("presentation-form-actions"),
  }.With(Padding(12.0F), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch),
         ClipChildren{}, CornerRadius(10.0F), Border{colors.outline}, Background(colors.surface_container_low)));
}
} // namespace

kit::Async<std::shared_ptr<kit::Conversation>> OpenPresentationReviewAsync(
    std::shared_ptr<kit::AgentRuntime> runtime, PresentationLocation target) {
  using Result = kit::AgentResult<std::shared_ptr<kit::Conversation>>;
  auto opened = co_await runtime->Sessions().OpenAsync(target.session);
  if (!opened.Succeeded()) co_return opened;
  auto deck = co_await runtime->Artifacts().ReadAsync(target.deck);
  if (!deck.Succeeded()) co_return Result::Failure(deck.Error());
  const auto view = opened.Value()->Snapshot();
  const bool is_deck = deck->metadata.type == "presentation/pptx";
  const bool is_report = deck->metadata.type == ReportDocumentArtifactType;
  if (!view || deck->session != target.session || (!is_deck && !is_report) ||
      std::ranges::find(view->artifacts, target.deck) == view->artifacts.end() ||
      (target.part && std::ranges::find(deck->parts, *target.part, &kit::ArtifactPart::id) == deck->parts.end())) {
    co_return Result::Failure({.code = kit::ErrorCode::NotFound, .message = "The selected presentation or slide is unavailable"});
  }
  if (is_deck && HasLaterVersion(*view, target.deck))
    co_return Result::Failure({.code = kit::ErrorCode::Conflict, .message = "The presentation was revised. Refresh the affected slides."});
  co_return opened;
}

namespace {

struct SharedReportVersion {
  kit::SharedContextItem item;
  ImportedPresentationReport report;
};

std::string_view ReportVersionState(kit::SharedContextState state) {
  switch (state) {
  case kit::SharedContextState::Draft: return "Draft";
  case kit::SharedContextState::PendingReview: return "In review";
  case kit::SharedContextState::Published: return "Published";
  case kit::SharedContextState::Withdrawn: return "Withdrawn";
  }
  return {};
}

} // namespace

[[huxerui::composable]]
View SharedReportsDialog(DialogContext dialog, std::shared_ptr<kit::AgentRuntime> runtime, kit::ProjectId project) {
  const auto tasks = UseTaskScope();
  const auto versions = UseState(std::shared_ptr<const std::vector<SharedReportVersion>>{});
  const auto selected = UseState(std::optional<kit::SharedContextRef>{});
  const auto revision = UseState(std::optional<TextEditingValue>{});
  const auto withdrawing = UseState(false);
  const auto reload = UseState(0U);
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  Lifecycle([tasks, runtime, project, versions, error] {
    auto loading = tasks.Launch([runtime, project, versions, error]() -> Task<void> {
      auto projects = runtime->Projects();
      auto snapshot = co_await projects.ReadAsync(project);
      if (!snapshot.Succeeded()) { error = snapshot.Error().message; co_return; }
      std::vector<SharedReportVersion> reports;
      for (const auto& ref : snapshot->shared_context) {
        auto item = co_await projects.ReadContextAsync(ref);
        if (!item.Succeeded()) continue;
        if (auto report = ReadImportedReportVersion(item.Value()))
          reports.push_back({std::move(item).Value(), std::move(*report)});
      }
      versions = std::make_shared<const std::vector<SharedReportVersion>>(std::move(reports));
    });
    return [loading] { loading.Cancel(); };
  }, project, reload.Get());

  const auto change = [tasks, runtime, project, selected, revision, withdrawing, versions, reload, busy, error](
                          kit::SharedContextRef ref, kit::ContextChange action) {
    if (busy.Get()) return;
    busy = true;
    error = "";
    const bool withdraw = std::holds_alternative<kit::WithdrawContext>(action);
    tasks.Launch([runtime, project, request = kit::ChangeSharedContext{std::move(ref), std::move(action)},
                     selected, revision, withdrawing, versions, reload, busy, error, withdraw]() mutable -> Task<void> {
      auto receipt = co_await runtime->Projects().UpdateContextAsync(project, kit::NewCommandId(), std::move(request));
      if (!receipt.Succeeded()) {
        error = receipt.Error().message;
      } else if (const auto* version = std::get_if<kit::SharedContextRef>(&receipt->outcome)) {
        selected = withdraw ? std::nullopt : std::optional{*version};
        revision = std::nullopt;
        withdrawing = false;
      } else {
        error = "Review the pending request before continuing.";
      }
      versions = std::shared_ptr<const std::vector<SharedReportVersion>>{};
      reload = reload.Get() + 1;
      busy = false;
    });
  };

  std::vector<View> body{Text(::app::strings::ui_shared_reports, TextRole::Title)};
  auto available = versions.Get();
  const SharedReportVersion* current = nullptr;
  if (available && !available->empty()) {
    std::vector<View> rows;
    for (const auto& entry : *available) {
      const auto& [ref, name, summary] = entry.report;
      if (selected.Get() == ref) current = &entry;
      auto version = std::to_string(ref.version);
      rows.push_back(Button(name + " v" + version + " / " + std::string(ReportVersionState(entry.item.state)))
          .OnClick([selected, revision, withdrawing, error, ref] {
            selected = ref;
            revision = std::nullopt;
            withdrawing = false;
            error = "";
          }).With(Enabled(!busy.Get())).Key("shared-report/" + ref.item.value + "/" + version));
    }
    body.push_back(ScrollView(Column(std::move(rows)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.max_height = 150.0F}, ScrollBar()));
  } else if (available) {
    body.push_back(Text(::app::strings::ui_no_shared_reports_in_this_project));
  } else if (error->empty()) {
    body.push_back(Text(::app::strings::ui_loading_reports, TextRole::Label));
  }

  if (current) {
    const auto& [item, report] = *current;
    const bool latest = std::ranges::none_of(*available, [&](const auto& entry) {
      return entry.item.ref.item == report.ref.item && entry.item.ref.version > report.ref.version;
    });
    if (withdrawing.Get()) {
      body.push_back(Text(StringVariant::Format(::app::strings::ui_withdraw_0_v_1, report.name, report.ref.version)));
      body.push_back(Button(::app::strings::ui_confirm_withdrawal).OnClick([change, ref = report.ref] {
        change(ref, kit::WithdrawContext{});
      }).With(Enabled(!busy.Get())));
    } else if (const auto edited = revision.Get()) {
      body.push_back(TextField(*edited).Label(::app::strings::ui_report_summary).LineLimits(TextFieldLineLimits::MultiLine(2, 5))
          .OnChanged([revision](const TextEditingValue& value) { revision = value; }).Key("shared-report-summary"));
      body.push_back(Button(::app::strings::ui_save_draft).OnClick([change, revision, error, item] {
        if (!revision.Get()) return;
        const auto& summary = revision.Get()->text;
        auto valid = ValidatePresentationReportSummary(summary);
        if (!valid.Succeeded()) { error = valid.Error().message; return; }
        auto draft = item.data;
        std::get<JsonValue::Object>(draft.content.value).insert_or_assign("summary", JsonValue{summary});
        change(item.ref, kit::EditSharedContext{std::move(draft)});
      }).With(Enabled(latest && !busy.Get() && edited->text != report.summary)));
    } else {
      body.push_back(Text(report.summary));
      std::vector<View> actions;
      if (latest) {
        if (item.state == kit::SharedContextState::Draft)
          actions.push_back(Button(::app::strings::ui_submit_for_review).OnClick([change, ref = report.ref] { change(ref, kit::RequestContextReview{}); }));
        if (item.state == kit::SharedContextState::PendingReview)
          actions.push_back(Button(::app::strings::ui_publish_version).OnClick([change, ref = report.ref] { change(ref, kit::PublishContext{}); }));
        actions.push_back(Button(::app::strings::ui_new_version).OnClick([revision, summary = report.summary] {
          revision = TextEditingValue::FromText(summary);
        }));
      }
      actions.push_back(Button(::app::strings::ui_withdraw_version).OnClick([withdrawing] { withdrawing = true; }));
      body.push_back(Column(std::move(actions)).With(Spacing(6.0F), Enabled(!busy.Get())));
    }
  }
  if (!error->empty()) body.push_back(Text(error.Get(), TextRole::Label));
  body.push_back(Row {Spacer(), Button(revision.Get() || withdrawing.Get() ? ::app::strings::ui_cancel : ::app::strings::ui_close)
      .OnClick([dialog, revision, withdrawing, error] {
        if (!revision.Get() && !withdrawing.Get()) { dialog.Dismiss(); return; }
        revision = std::nullopt;
        withdrawing = false;
        error = "";
      }).With(Enabled(!busy.Get()))}.With(Spacing(8.0F)));
  return Column(std::move(body)).With(Frame{.width = UseViewportClass() == ViewportClass::Compact ? 310.0F : 440.0F},
      Padding(20.0F), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

Task<void> PickPresentationReport(std::shared_ptr<FilePicker> picker, std::shared_ptr<kit::AgentRuntime> runtime,
    kit::ProjectId project, std::function<void(ImportedPresentationReport)> imported, State<bool> busy, State<std::string> error) {
  if (busy.Get()) co_return;
  busy = true;
  error = "";
  auto selected = co_await picker->OpenFileAsync({.name = "JSON report", .extensions = {"json"}, .content_types = {"application/json"}});
  if (selected) {
    auto report = co_await ImportPresentationReport(runtime->Projects(), project, std::move(*selected));
    if (report.Succeeded()) imported(std::move(report).Value());
    else error = report.Error().message;
  }
  busy = false;
}

[[huxerui::composable]]
View ImportReportControl(std::shared_ptr<kit::AgentRuntime> runtime, kit::ProjectId project,
    std::function<void(ImportedPresentationReport)> imported) {
  const auto picker = UseOptionalPreviewFilePicker();
  const auto tasks = UseTaskScope();
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  if (!picker || !picker->CanOpenFiles()) return View{};
  auto pick = [picker, tasks, busy, error, runtime, project, imported] {
    tasks.Launch(PickPresentationReport(picker, runtime, project, imported, busy, error));
  };
  auto action = Button(::app::strings::ui_import_report_into_project).OnClick(std::move(pick)).With(Enabled(!busy.Get()));
  if (error->empty()) return action;
  return Column{std::move(action), Text(error.Get(), TextRole::Label)}.With(Spacing(6.0F));
}

#ifdef __EMSCRIPTEN__
[[huxerui::composable]]
static View BrowserReportDialog(DialogContext dialog, std::shared_ptr<kit::AgentRuntime> runtime, kit::ProjectId project,
    File store, kit::WorkspaceId workspace, std::string folder, std::vector<BrowserWorkspaceEntry> initial,
    std::function<void(ImportedPresentationReport)> imported) {
  const auto tasks = UseTaskScope();
  const auto path = UseState(std::string{});
  const auto entries = UseState(std::move(initial));
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  const auto navigate = [tasks, store, workspace, path, entries, busy, error](std::string destination) {
    if (busy.Get()) return;
    busy = true;
    error = "";
    tasks.Launch([store, workspace, path, entries, busy, error, destination = std::move(destination)]() -> Task<void> {
      auto listed = co_await ListBrowserWorkspaceReports(store, workspace, destination);
      if (listed.Succeeded()) {
        path = std::move(destination);
        entries = std::move(listed).Value();
      } else {
        error = listed.Error().message;
      }
      busy = false;
    });
  };
  const auto current = path.Get();
  std::vector<View> body{Text(::app::strings::ui_choose_a_report, TextRole::Title),
      Text(current.empty() ? folder : folder + "/" + current, TextRole::Label)};
  if (!current.empty()) {
    const auto slash = current.find_last_of('/');
    auto parent = slash == std::string::npos ? std::string{} : current.substr(0, slash);
    body.push_back(Button(::app::strings::ui_parent_folder).OnClick([navigate, parent] { navigate(parent); }).With(Enabled(!busy.Get())));
  }
  std::vector<View> rows;
  for (const auto& entry : entries.Get()) {
    auto location = current.empty() ? entry.name : current + "/" + entry.name;
    if (entry.directory) {
      rows.push_back(Button(entry.name + "/").OnClick([navigate, location] { navigate(location); }).With(Enabled(!busy.Get())).Key(entry.name));
    } else {
      rows.push_back(Button(entry.name).OnClick([tasks, store, workspace, runtime, project, dialog, imported, busy, error, location] {
        if (busy.Get()) return;
        busy = true;
        error = "";
        tasks.Launch([store, workspace, runtime, project, dialog, imported, busy, error, location]() -> Task<void> {
          auto selected = co_await ReadBrowserWorkspaceReport(store, workspace, location);
          if (!selected.Succeeded()) {
            error = selected.Error().message;
            busy = false;
            co_return;
          }
          auto file = std::move(selected).Value();
          auto report = co_await ImportPresentationReport(runtime->Projects(), project, std::move(file.name), std::move(file.text));
          if (report.Succeeded()) {
            imported(std::move(report).Value());
            dialog.Dismiss();
          } else {
            error = report.Error().message;
            busy = false;
          }
        });
      }).With(Enabled(!busy.Get())).Key(entry.name));
    }
  }
  if (rows.empty()) body.push_back(Text(::app::strings::ui_no_json_reports_or_folders_here, TextRole::Label));
  else body.push_back(ScrollView(Column(std::move(rows)).With(Spacing(4.0F)))
      .With(Frame{.max_height = 240.0F}, ScrollBar()));
  if (!error->empty()) body.push_back(Text(error.Get(), TextRole::Label));
  body.push_back(Row{Spacer(), Button(::app::strings::ui_close).OnClick([dialog] { dialog.Dismiss(); })
      .With(Enabled(!busy.Get()))}.With(Spacing(8.0F)));
  return Column(std::move(body)).With(Frame{.width = 390.0F}, Padding(20.0F), Spacing(10.0F));
}

[[huxerui::composable]]
View BrowserWorkspaceReportControl(std::shared_ptr<kit::AgentRuntime> runtime, kit::ProjectId project, File store,
    kit::WorkspaceId workspace, std::string folder, std::function<void(ImportedPresentationReport)> imported) {
  const auto dialogs = UseOptionalPreviewDialogs();
  const auto tasks = UseTaskScope();
  const auto busy = UseState(false);
  const auto error = UseState(std::string{});
  std::vector<View> body{Button(::app::strings::ui_choose_report_from_folder).OnClick(
      [dialogs, tasks, runtime, project, store, workspace, folder, imported, busy, error] {
        if (busy.Get() || !dialogs) return;
        busy = true;
        error = "";
        tasks.Launch([dialogs, runtime, project, store, workspace, folder, imported, busy, error]() -> Task<void> {
          auto allowed = co_await AuthorizeBrowserWorkspace(store, workspace);
          if (!allowed.Succeeded()) {
            error = allowed.Error().message;
            busy = false;
            co_return;
          }
          auto listed = co_await ListBrowserWorkspaceReports(store, workspace, {});
          busy = false;
          if (!listed.Succeeded()) {
            error = listed.Error().message;
            co_return;
          }
          ShowPreviewDialog(*dialogs, DialogFactory{[runtime, project, store, workspace, folder, imported,
                                      initial = std::move(listed).Value()](DialogContext dialog) {
            return BrowserReportDialog(dialog, runtime, project, store, workspace, folder, initial, imported);
          }});
        });
      }).With(Enabled(!busy.Get()))};
  if (!error->empty()) body.push_back(Text(error.Get(), TextRole::Label));
  return Column(std::move(body)).With(Spacing(6.0F));
}

kit::AgentResult<void> RegisterBrowserPresentationExport(const std::shared_ptr<kit::AgentRuntime>& runtime) {
  return runtime->RegisterContentComponent({BrowserPresentationExport,
      {JsonValue{JsonValue::Object{{"type", JsonValue{std::string("string")}}}}}});
}

View RenderBrowserPresentationExport(const kit::CustomBlock& block, const File& directory,
                                    const std::shared_ptr<kit::AgentRuntime>& runtime) {
  const auto* name = std::get_if<std::string>(&block.data.value);
  if (!name || !ValidatePresentationFilename(*name).Succeeded() || block.artifacts.size() != 1)
    return Text(block.fallback);
  return BrowserExportCard(directory.Child(*name), block.artifacts.front(), runtime);
}
#endif

namespace {

[[huxerui::composable]]
View InlinePresentation(kit::SessionId session_id, kit::ArtifactRef artifact, std::string block_id,
    std::shared_ptr<kit::Conversation> conversation, std::shared_ptr<kit::AgentRuntime> runtime,
    kit::Revision access, State<PresentationReviewPages> pages, OpenPresentationLocation open) {
  const auto tasks = UseTaskScope();
  const auto dialogs = UseOptionalPreviewDialogs();
  const auto theme = UseTheme();
  const auto preview = UseState(std::shared_ptr<const kit::ArtifactPreview>{});
  const auto error = UseState(std::string{});
  const auto revising = UseState(false);
  Lifecycle([tasks, artifact, conversation, preview, error, revising] {
    preview = nullptr;
    error = "";
    revising = false;
    auto load = tasks.Launch([artifact, conversation, preview, error]() -> Task<void> {
      auto value = co_await conversation->PreviewArtifactAsync(artifact);
      if (value.Succeeded()) preview = std::make_shared<const kit::ArtifactPreview>(std::move(value).Value());
      else error = value.Error().message;
    });
    return [load] { load.Cancel(); };
  }, artifact, conversation, access);
  if (!error->empty()) return Text(error.Get(), TextRole::Label);
  if (!preview.Get()) return Text(::app::strings::ui_reading_the_source_version, TextRole::Label);
  if (!preview.Get()->structured) return Text(::app::strings::ui_this_slide_could_not_be_found_in);
  const auto outline = ReadPresentationOutline(*preview.Get()->structured);
  if (!outline.Succeeded() || outline->slides.empty()) return Text(::app::strings::ui_this_slide_could_not_be_found_in);
  const auto version = std::pair{artifact.id, artifact.version};
  const auto& positions = pages.Get();
  const auto saved = positions.find(version);
  const auto page = saved == positions.end() ? 1 : PresentationPartPage(saved->second).value_or(1);
  const auto size = outline->slides.size();
  const auto index = std::min(page, size) - 1;
  const auto choose = [pages, version](std::size_t current) {
    auto positions = pages.Get();
    positions.insert_or_assign(version, SlidePart(current));
    pages = std::move(positions);
  };
  const auto& structured = std::get<JsonValue::Object>(preview.Get()->structured->value);
  const auto screenshot = structured.find("screenshot_page");
  const bool has_screenshot = screenshot != structured.end() &&
      screenshot->second == JsonValue{static_cast<std::int64_t>(index + 1)};
  const auto* chart = ChartFor(outline.Value(), outline->slides[index]);
  const auto& colors = theme.colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  const auto controls = PresentationNavigationStyle(buttons, colors.on_surface_variant);
  const auto title = preview.Get()->name.empty() ? outline->title : preview.Get()->name;
  const auto palette = ResolveDeckPalette(outline.Value(), false);
  const auto snapshot = conversation->Snapshot();
  const bool can_modify = snapshot &&
      std::ranges::find(snapshot->artifacts, artifact) != snapshot->artifacts.end() &&
      (snapshot->summary.agent.id == PptAgent || snapshot->summary.agent.id == GeneralAgent);

  std::vector<View> heading{
      Image(::app::images::slides).Tint(colors.primary).With(Frame{.width = 16.0F, .height = 16.0F}),
      Text(title, TextRole::Title).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
  };
  if (outline->custom_palette || outline->theme)
    heading.push_back(PresentationThemeBadge(outline.Value(), colors));
  heading.push_back(Text(StringVariant::Format(::app::strings::ui_version_0, artifact.version), TextRole::Label));
  const auto open_label = StringVariant::Format(::app::strings::ui_open_presentation, title, artifact.version);
  const auto review_id = "artifact-review/" + block_id;
  heading.push_back(Column{
      ProvideEnvironment(PreviewChromeIconStyle(theme), IconButton(::app::images::open_external, open_label)
          .OnClick([open, session = session_id, artifact, index] { open({session, artifact, SlidePart(index)}); })
          .With(PointerCursor(PointerCursorKind::Hand), Tooltip(open_label), Semantics{.identifier = review_id})
          .Key(review_id)),
  }.Key("artifact-review-action/Review artifact v" + std::to_string(artifact.version)));

  std::vector<View> pager{
      Button(::app::strings::ui_presentation_inline_previous).OnClick([choose, index] { choose(index - 1); })
          .With(Enabled(index > 0)).Key("presentation-inline-previous"),
      Text(std::to_string(index + 1) + " / " + std::to_string(size), TextRole::Label).Key("presentation-inline-counter"),
  };
  if (size > 1 && size <= 12) {
    std::vector<View> dots;
    for (std::size_t i = 0; i < size; ++i) {
      const bool active = i == index;
      const auto jump = [choose, i] { choose(i); };
      dots.push_back(Column{}.OnClick(jump).On<ViewEvents::KeyDown>([jump](const KeyEvent& event) {
        if (event.key != Key::Enter && event.key != Key::Space) return false;
        if (!event.repeat) jump();
        return true;
      }).With(Focusable{}, PointerCursor(PointerCursorKind::Hand),
          Frame{.width = active ? 18.0F : 7.0F, .height = 7.0F}, CornerRadius(4.0F),
          Background(active ? colors.primary : colors.outline),
          Semantics{.role = SemanticRole::Button,
              .label = StringVariant::Format(::app::strings::ui_slide_number_and_title, i + 1, outline->slides[i].title),
              .selected = active})
          .Key("presentation-inline-dot/" + std::to_string(i + 1)));
    }
    pager.push_back(Row(std::move(dots)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)));
  }
  pager.push_back(Button(::app::strings::ui_presentation_inline_next).OnClick([choose, index] { choose(index + 1); })
      .With(Enabled(index + 1 < size)).Key("presentation-inline-next"));

  std::vector<View> body{
      Row(std::move(heading)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)).Key("presentation-inline-heading"),
      VisualPresentationSlide(ComposeSlide(outline.Value(), index, has_screenshot),
          chart ? std::optional{*chart} : std::nullopt, runtime, artifact, index + 1, {}, 260.0F,
          has_screenshot ? std::optional<View>{SlideScreenshot(runtime, artifact, index + 1, {})} : std::nullopt,
          "presentation-inline-slide", palette),
      ProvideEnvironment(controls, Row(std::move(pager))
          .With(MainAlign{MainAxisAlignment::Center}, Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))),
  };
  if (can_modify) {
    body.push_back(Flow{
        PresentationThemePicker(outline.Value(), artifact, conversation, "presentation-inline-theme"),
        ProvideEnvironment(controls, Button(::app::strings::ui_ppt_revise_slide)
            .OnClick([revising] { revising = !revising.Get(); }).Key("presentation-inline-revise")),
        ProvideEnvironment(PreviewSecondaryButton(buttons, colors), Button(::app::strings::ui_ppt_export_pptx)
            .OnClick([dialogs, conversation, artifact, deck_title = outline->title] {
              if (!dialogs) return;
              ShowPreviewDialog(*dialogs, DialogFactory{[conversation, artifact, deck_title](DialogContext dialog) {
                return StagedExportDialog(dialog, conversation, artifact, deck_title);
              }});
            }).Key("presentation-inline-export")),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)).Key("presentation-inline-actions"));
    if (revising.Get()) {
      body.push_back(PresentationReviseDrawer(artifact, index + 1, conversation,
          [revising] { revising = false; }, "presentation-inline-revise"));
    }
  }
  return Column(std::move(body)).On<ViewEvents::KeyDown>([revising, choose, index, size](const KeyEvent& event) {
    if (revising.Get()) return false;
    if (event.key == Key::ArrowLeft && index > 0) { choose(index - 1); return true; }
    if (event.key == Key::ArrowRight && index + 1 < size) { choose(index + 1); return true; }
    return false;
  }).With(Focusable{}, CornerRadius(10.0F), Padding(12.0F), Border{colors.outline}, Background(colors.surface),
      CrossAlign(CrossAxisAlignment::Stretch), Spacing(8.0F)).Key("presentation-inline");
}

} // namespace

void ConfigurePreviewArtifactReview(kit::AgentChatOptions& options, std::shared_ptr<kit::AgentRuntime> runtime,
    State<PresentationReviewPages> pages, OpenPresentationLocation open, std::shared_ptr<CodeWorkspaces> workspaces) {
  if (open) {
    options.renderers.block = [runtime, pages, open, fallback = options.renderers.block](const kit::Message& message,
        const kit::ContentBlock& block, std::shared_ptr<kit::Conversation> session) -> std::optional<View> {
      const auto* artifact = std::get_if<kit::ArtifactBlock>(&block.body);
      if (!artifact || message.author == kit::MessageAuthor::User)
        return fallback ? fallback(message, block, std::move(session)) : std::nullopt;
      const auto snapshot = session->Snapshot();
      if (!snapshot || std::ranges::find(snapshot->artifacts, artifact->artifact) == snapshot->artifacts.end())
        return fallback ? fallback(message, block, std::move(session)) : std::nullopt;
      if (IsReportDocumentArtifact(artifact->artifact)) {
        return RenderReportDocumentInline(artifact->artifact, runtime, snapshot->access_revision,
            [open, session_id = snapshot->summary.id, ref = artifact->artifact] {
              open({session_id, ref, {}});
            });
      }
      if (IsOfficeDocumentArtifact(artifact->artifact)) {
        return RenderOfficeArtifactInline(artifact->artifact, runtime, snapshot->access_revision,
            [open, session_id = snapshot->summary.id, ref = artifact->artifact] {
              open({session_id, ref, {}});
            });
      }
      if (!artifact->artifact.id.value.starts_with("presentation:") || HasLaterVersion(*snapshot, artifact->artifact))
        return fallback ? fallback(message, block, std::move(session)) : std::nullopt;
      return InlinePresentation(snapshot->summary.id, artifact->artifact, block.id.value, std::move(session),
          runtime, snapshot->access_revision, pages, open);
    };
  }
  options.renderers.artifact = [pages, runtime, workspaces = std::move(workspaces)](
      const kit::ArtifactPreview& preview, std::shared_ptr<kit::Conversation> session,
      State<kit::AgentChatDraftSources> draft) -> std::optional<View> {
    if (IsVerificationScreenshot(preview.artifact)) return ScreenshotPreview(runtime, preview.artifact).Key(preview.artifact.id.value);
    if (IsReportDocumentArtifact(preview.artifact)) return RenderReportDocumentReview(preview);
    if (IsOfficeDocumentArtifact(preview.artifact)) return RenderOfficeArtifactReview(preview);
    if (preview.structured) {
      if (const auto* fields = std::get_if<JsonValue::Object>(&preview.structured->value)) {
        const auto kind = fields->find("kind");
        const auto file = fields->find("file");
        if (kind != fields->end() && file != fields->end() &&
            kind->second == JsonValue{std::string("application/pdf")}) {
          if (const auto* path = std::get_if<std::string>(&file->second.value); path && !path->empty()) {
            return RenderPdfArtifactReview(preview.artifact, File(*path));
          }
        }
      }
    }
    if (!preview.artifact.id.value.starts_with("presentation:") || !preview.structured) return {};
    auto outline = ReadPresentationOutline(*preview.structured);
    if (!outline.Succeeded()) return Text(outline.Error().message);
    const auto& fields = std::get<JsonValue::Object>(preview.structured->value);
    const auto screenshot = fields.find("screenshot_page");
    std::optional<std::size_t> page;
    if (screenshot != fields.end()) {
      const auto* number = std::get_if<std::int64_t>(&screenshot->second.value);
      if (number && *number > 0 && static_cast<std::uint64_t>(*number) <= outline->slides.size())
        page = static_cast<std::size_t>(*number);
    }
    return StagedPresentationReview(std::move(outline).Value(), page, preview.artifact, std::move(session), runtime, draft, pages, workspaces)
        .Key(preview.artifact.id.value + "/" + std::to_string(preview.artifact.version));
  };
  options.renderers.artifact_summary = [runtime, open = std::move(open)](const kit::ArtifactPreview& preview,
      std::shared_ptr<kit::Conversation> session) -> std::optional<View> {
    const auto* data = preview.structured ? std::get_if<JsonValue::Object>(&preview.structured->value) : nullptr;
    if (!data) return {};
    const auto kind = data->find("kind");
    if (kind == data->end() || kind->second != JsonValue{std::string(VerificationEvidence)}) return {};
    return VerificationReportSummary(preview, std::move(session), runtime, open);
  };
}

[[huxerui::composable]]
View PresentationChat(std::shared_ptr<kit::Conversation> conversation, std::shared_ptr<kit::AgentRuntime> runtime,
                      kit::AgentChatOptions base_options) {
  const auto drafts = UseState(Drafts{});
  const auto page = UseState(kit::AgentChatPage{});
  const auto requested = UseState(base_options.navigation.interaction_request);
  const auto next_ticket = UseState(std::uint64_t{});
  Lifecycle([requested, external = base_options.navigation.interaction_request] { requested = external; },
      base_options.navigation.interaction_request);
  const auto review_pages = UseState(PresentationReviewPages{});
  const auto tasks = UseTaskScope();
  const auto colors = UseTheme().colors;
  const auto buttons = UseEnvironment<ButtonStyle>();
  const auto navigation = PresentationNavigationStyle(buttons, colors.on_surface_variant);
  const auto form_fields = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);
  const auto untitled_slide = UseString(::app::strings::ui_untitled_slide);
  auto options = base_options;
  options.navigation.page = page;
  options.navigation.interaction_request = requested.Get();
  options.renderers.form = [drafts, tasks, runtime, navigation, colors, form_fields, buttons, untitled_slide,
                         page, requested, next_ticket, fallback = base_options.renderers.form](
      const kit::InteractionSnapshot& request, std::shared_ptr<kit::Conversation> session) -> std::optional<View> {
    const auto kind = PresentationFormKind(request);
    if (kind != PresentationBrief && kind != PresentationOutlineReview && kind != PresentationExport)
      return fallback ? fallback(request, std::move(session)) : std::nullopt;
    const auto shown = page.Get();
    if (const auto* interaction = std::get_if<kit::InteractionId>(&shown); interaction && *interaction == request.id) {
      return RenderForm(request, session, drafts, tasks, navigation, runtime, colors, form_fields, buttons, untitled_slide,
          [requested, id = request.id] {
            if (const auto pending = requested.Get(); pending && pending->interaction == id) requested = std::nullopt;
          });
    }
    const auto label = kind == PresentationBrief ? ::app::strings::ui_open_presentation_brief :
        kind == PresentationOutlineReview ? ::app::strings::ui_open_presentation_outline : ::app::strings::ui_open_presentation_export;
    const auto open = [requested, next_ticket, id = request.id] {
      auto ticket = next_ticket.Get() + 1;
      if (const auto previous = requested.Get()) ticket = std::max(ticket, previous->ticket + 1);
      next_ticket = ticket;
      requested = kit::AgentChatInteractionRequest{id, ticket};
    };
    const Frame icon{.width = 16.0F, .height = 16.0F};
    return Column{Row{Image(::app::images::slides).Tint(colors.on_surface_variant).With(icon),
        Text(label, TextRole::Label).With(Grow()),
        Image(::app::images::chevron_right).Tint(colors.on_surface_variant).With(icon)}
        .OnClick(open).On<ViewEvents::KeyDown>([open](const KeyEvent& event) {
          if (event.key != Key::Enter && event.key != Key::Space) return false;
          if (!event.repeat) open();
          return true;
        }).With(Padding(EdgeInsets::Symmetric(10.0F, 8.0F)), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center),
            Border{colors.outline}, CornerRadius(8.0F), Background(colors.surface_container_low), Focusable{},
            PointerCursor(PointerCursorKind::Hand), Tooltip(::app::strings::ui_open_presentation_review),
            Semantics{.role = SemanticRole::Button, .label = label}).Key("open-ppt-form")}
        .With(CrossAlign(CrossAxisAlignment::Stretch));
  };
  if (!options.renderers.artifact) ConfigurePreviewArtifactReview(options, runtime, review_pages);
  return PreviewChat(std::move(conversation), std::move(options));
}

} // namespace agentkit_preview
