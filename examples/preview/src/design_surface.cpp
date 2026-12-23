#include "design_surface.h"
#include "preview_json.h"
#include "preview_theme.h"

#include <huxerui/a2ui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;
using Json = nlohmann::json;

constexpr std::string_view catalog_id = "urn:ganwork:design:v1";
constexpr std::string_view basic_id = "https://a2ui.org/specification/v1_0/catalogs/basic/catalog.json";
constexpr std::string_view image_base = "https://ganwork.invalid/preview-assets/";
constexpr char surface_id[] = "artboard";
constexpr std::size_t max_components = 48;
constexpr float pi = 3.14159265F;

const std::map<std::string, std::set<std::string>, std::less<>> variants{
    {"Stack", {"plain", "panel", "card", "glass", "accent", "hero", "form", "row", "between", "center", "dense"}},
    {"Split", {"balanced", "feature", "sidebar"}},
    {"Tabs", {"default", "pills"}},
    {"Modal", {"default", "sheet"}},
    {"Text", {"display", "heading", "subheading", "body", "caption", "eyebrow", "metric"}},
    {"Badge", {"accent", "solid", "outline", "success", "warning"}},
    {"Icon", {"default", "accent", "circle", "square"}},
    {"Image", {"aurora", "mesh", "dashboard", "security", "waves", "brand", "workspace", "design"}},
    {"Divider", {"line", "labeled"}},
    {"TextField", {"text", "required", "email", "password", "multiline", "number"}},
    {"CheckBox", {"unchecked", "checked"}},
    {"ChoicePicker", {"chips", "radio", "multi"}},
    {"Slider", {"default", "percent"}},
    {"Button", {"primary", "secondary", "outline", "ghost", "link"}},
};

const std::set<std::string, std::less<>> appearances{"auto", "light", "dark"};
const std::set<std::string, std::less<>> palettes{
    "brand", "aurora", "midnight", "emerald", "sunset", "crimson", "ocean", "monochrome"};

bool SafeComponentId(std::string_view id) {
  const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
  return !id.empty() && id.size() <= 64 && !id.starts_with("__") && letter(id.front()) && std::ranges::all_of(id, [&](char c) {
    return letter(c) || (c >= '0' && c <= '9');
  });
}

std::optional<Color> ParseHexColor(std::string_view hex) {
  if (hex.size() != 7 || hex.front() != '#') return std::nullopt;
  auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
  };
  std::uint32_t value = 0;
  for (std::size_t i = 1; i < 7; ++i) {
    const int d = digit(hex[i]);
    if (d < 0) return std::nullopt;
    value = (value << 4U) | static_cast<std::uint32_t>(d);
  }
  return Color::Rgb(static_cast<std::uint8_t>((value >> 16U) & 0xffU),
      static_cast<std::uint8_t>((value >> 8U) & 0xffU), static_cast<std::uint8_t>(value & 0xffU));
}

Color WithAlpha(Color color, float alpha) {
  color.alpha = std::clamp(alpha, 0.0F, 1.0F);
  return color;
}

Color ContrastInk(Color background) {
  const float luminance = 0.2126F * background.red + 0.7152F * background.green + 0.0722F * background.blue;
  return luminance > 0.58F ? Color::Rgb(15, 23, 42) : Color::White();
}

std::string TextValue(const Json& json, const char* key, std::size_t limit, bool allow_empty = false) {
  auto value = json.at(key).get<std::string>();
  if (value.size() > limit || (!allow_empty && value.find_first_not_of(" \r\n\t") == std::string::npos))
    throw std::invalid_argument(std::string(key) + " is empty or too long");
  return value;
}

std::string OptionalText(const Json& json, const char* key, std::size_t limit) {
  const auto found = json.find(key);
  if (found == json.end() || found->is_null()) return {};
  auto value = found->get<std::string>();
  if (value.size() > limit) throw std::invalid_argument(std::string(key) + " is too long");
  return value;
}

std::string PropertyText(const a2ui::ComponentContext& context, std::string_view path) {
  const auto property = context.Property(path);
  const auto* text = property.value.String();
  return text ? *text : std::string{};
}

bool PropertyBool(const a2ui::ComponentContext& context, std::string_view path) {
  return context.Property(path).value.Boolean().value_or(false);
}

struct ResolvedDesignTheme {
  ThemeSpec spec;
  Color accent_secondary;
  Color canvas_start;
  Color canvas_end;
  Color hero_start;
  Color hero_end;
  Color hero_glow;
  Color glass_fill;
  Color glass_border;
  Color success;
  Color warning;
  bool dark = false;

  bool operator==(const ResolvedDesignTheme&) const = default;
};

ResolvedDesignTheme BuildDesignTheme(const DesignTheme& input, const ThemeSpec& host) {
  const auto rgb = [](std::uint32_t hex) {
    return Color::Rgb(static_cast<std::uint8_t>((hex >> 16U) & 0xffU),
        static_cast<std::uint8_t>((hex >> 8U) & 0xffU), static_cast<std::uint8_t>(hex & 0xffU));
  };
  const bool dark = input.appearance == "dark" ? true :
      input.appearance == "light" ? false : host.brightness == ThemeBrightness::Dark;
  ResolvedDesignTheme out{};
  out.dark = dark;
  out.spec = dark ? MaterialDarkThemeSpec() : MaterialLightThemeSpec();
  out.spec.typography = host.typography;
  out.spec.brightness = dark ? ThemeBrightness::Dark : ThemeBrightness::Light;
  auto& c = out.spec.colors;

  if (input.palette == "brand" && input.appearance == "auto" && input.accent.empty() && input.accent_secondary.empty()) {
    out.spec = host;
    out.accent_secondary = PreviewTint(host.colors.primary, dark ? rgb(0x38bdf8) : rgb(0x6366f1), 0.45F);
    out.canvas_start = host.colors.surface_container_low;
    out.canvas_end = PreviewTint(host.colors.surface_container_low, host.colors.primary, dark ? 0.08F : 0.04F);
    out.hero_start = dark ? PreviewTint(rgb(0x131b2e), host.colors.primary, 0.35F) : PreviewTint(rgb(0x1e293b), host.colors.primary, 0.48F);
    out.hero_end = dark ? PreviewTint(rgb(0x0d1220), out.accent_secondary, 0.32F) : PreviewTint(rgb(0x0f172a), out.accent_secondary, 0.42F);
    out.hero_glow = out.accent_secondary;
    out.glass_fill = WithAlpha(host.colors.surface, dark ? 0.78F : 0.88F);
    out.glass_border = WithAlpha(host.colors.outline, dark ? 0.72F : 0.82F);
    out.success = PreviewSuccess(out.spec.brightness);
    out.warning = PreviewWarning(out.spec.brightness);
    return out;
  }

  struct Swatch {
    std::uint32_t canvas0, canvas1, surface, raised, inset, outline, ink, muted, primary, secondary;
  };
  Swatch sw{};
  const auto& p = input.palette;
  if (dark) {
    if (p == "midnight") {
      sw = {0x070c16, 0x0f172a, 0x111a2e, 0x16223a, 0x1e2d4a, 0x2a3b5c, 0xf1f5f9, 0x94a3b8, 0x3b82f6, 0x38bdf8};
    } else if (p == "emerald") {
      sw = {0x061311, 0x0b1f1c, 0x0f2420, 0x142e29, 0x1b3b35, 0x264e46, 0xecfdf5, 0x8fb8ad, 0x10b981, 0x2dd4bf};
    } else if (p == "sunset") {
      sw = {0x130b14, 0x1e1120, 0x1e1421, 0x281a2c, 0x342239, 0x4b3152, 0xfff7ed, 0xc4a7ba, 0xf97316, 0xec4899};
    } else if (p == "crimson") {
      sw = {0x13090e, 0x1d0e16, 0x1f1118, 0x291620, 0x361e2b, 0x4d2a3d, 0xfff1f2, 0xc7a3b2, 0xf43f5e, 0xa855f7};
    } else if (p == "ocean") {
      sw = {0x06111d, 0x0b1e33, 0x0e2034, 0x132a44, 0x193657, 0x24486f, 0xf0f9ff, 0x8eb4d4, 0x06b6d4, 0x3b82f6};
    } else if (p == "monochrome") {
      sw = {0x09090b, 0x121216, 0x141418, 0x1b1b21, 0x24242c, 0x32323d, 0xfafafa, 0xa1a1aa, 0xf4f4f5, 0x71717a};
    } else { // aurora or brand-dark
      sw = {0x090c18, 0x13162d, 0x121629, 0x181d36, 0x202747, 0x2e3761, 0xf1f5ff, 0x9aa6cc, 0x6366f1, 0x06b6d4};
    }
  } else {
    if (p == "midnight") {
      sw = {0xf1f5f9, 0xe2e8f0, 0xffffff, 0xf8fafc, 0xeef2f7, 0xcbd5e1, 0x0f172a, 0x475569, 0x2563eb, 0x0284c7};
    } else if (p == "emerald") {
      sw = {0xecfdf5, 0xdcfce7, 0xffffff, 0xf7fefb, 0xe6f7f0, 0xbbe5d3, 0x064e3b, 0x3f6b5d, 0x059669, 0x0d9488};
    } else if (p == "sunset") {
      sw = {0xfff7ed, 0xfce7f3, 0xffffff, 0xfffbf7, 0xfbeee6, 0xf0d5c8, 0x291512, 0x73524d, 0xea580c, 0xdb2777};
    } else if (p == "crimson") {
      sw = {0xfff1f2, 0xf3e8ff, 0xffffff, 0xfffafb, 0xf9e8ec, 0xe8ccd5, 0x2b0e18, 0x724958, 0xe11d48, 0x9333ea};
    } else if (p == "ocean") {
      sw = {0xf0f9ff, 0xe0f2fe, 0xffffff, 0xf7fcff, 0xe6f4fc, 0xbad9ec, 0x0c2438, 0x47657d, 0x0284c7, 0x2563eb};
    } else if (p == "monochrome") {
      sw = {0xf4f4f6, 0xeaecef, 0xffffff, 0xfafafb, 0xededf0, 0xd4d4d8, 0x09090b, 0x52525b, 0x18181b, 0x52525b};
    } else { // aurora or brand-light
      sw = {0xf3f5ff, 0xeef2ff, 0xffffff, 0xf9faff, 0xedf0fb, 0xd2d8f0, 0x111827, 0x4b5563, 0x4f46e5, 0x06b6d4};
    }
  }

  const auto custom_primary = ParseHexColor(input.accent);
  const auto custom_secondary = ParseHexColor(input.accent_secondary);
  const Color primary = custom_primary.value_or(rgb(sw.primary));
  const Color secondary = custom_secondary.value_or(rgb(sw.secondary));

  c.background = rgb(sw.canvas0);
  c.surface = rgb(sw.surface);
  c.surface_container_low = rgb(sw.canvas0);
  c.surface_container = rgb(sw.raised);
  c.surface_container_high = rgb(sw.inset);
  c.surface_container_highest = PreviewTint(rgb(sw.inset), rgb(sw.ink), dark ? 0.10F : 0.06F);
  c.outline = rgb(sw.outline);
  c.on_surface = rgb(sw.ink);
  c.on_surface_variant = rgb(sw.muted);
  c.primary = primary;
  c.on_primary = ContrastInk(primary);
  c.primary_container = PreviewTint(c.surface_container, primary, dark ? 0.22F : 0.14F);
  c.on_primary_container = dark ? PreviewTint(primary, Color::White(), 0.45F) : primary;
  c.secondary = secondary;
  c.on_secondary = ContrastInk(secondary);
  c.secondary_container = PreviewTint(c.surface_container, secondary, dark ? 0.20F : 0.13F);
  c.on_secondary_container = dark ? PreviewTint(secondary, Color::White(), 0.45F) : secondary;
  c.error = dark ? rgb(0xfda4af) : rgb(0xdc2626);
  c.inverse_surface = dark ? rgb(0xf8fafc) : rgb(0x0f172a);
  c.inverse_on_surface = dark ? rgb(0x0f172a) : rgb(0xf8fafc);

  out.accent_secondary = secondary;
  out.canvas_start = rgb(sw.canvas0);
  out.canvas_end = rgb(sw.canvas1);
  out.hero_start = dark ? PreviewTint(rgb(sw.surface), primary, 0.36F) : PreviewTint(rgb(0x111827), primary, 0.54F);
  out.hero_end = dark ? PreviewTint(rgb(sw.canvas0), secondary, 0.30F) : PreviewTint(rgb(0x0f172a), secondary, 0.44F);
  out.hero_glow = secondary;
  out.glass_fill = WithAlpha(c.surface_container, dark ? 0.72F : 0.86F);
  out.glass_border = dark ? WithAlpha(Color::White(), 0.14F) : WithAlpha(primary, 0.18F);
  out.success = dark ? rgb(0x34d399) : rgb(0x059669);
  out.warning = dark ? rgb(0xfbbf24) : rgb(0xd97706);
  out.spec.interactions.focus_ring = FocusRing{primary, 1.5F, 2.0F};
  return out;
}

template<int ratio_percent>
class SurfaceColumns final : public Layout<SurfaceColumns<ratio_percent>> {
public:
  using Layout<SurfaceColumns<ratio_percent>>::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    auto& left = node.ChildAt(0);
    auto& right = node.ChildAt(1);
    const auto width = constraints.ConstrainWidth(constraints.HasBoundedWidth() ? constraints.max_width : 760.0F);
    constexpr float gap = 20.0F;
    const bool two_columns = width >= 560.0F;
    const float ratio = static_cast<float>(ratio_percent) / 100.0F;
    const float left_width = two_columns ? (width - gap) * ratio : width;
    const float right_width = two_columns ? (width - gap - left_width) : width;
    const auto first = context.Measure(left, constraints.Loose().TightWidth(left_width));
    const auto second = context.Measure(right, constraints.Loose().TightWidth(right_width));
    const float height = two_columns ? std::max(first.height, second.height) : first.height + gap + second.height;
    if (two_columns) {
      if (first.height + 1.0F < height) {
        context.Measure(left, Constraints{.min_width = left_width, .max_width = left_width, .min_height = height, .max_height = height});
      }
      if (second.height + 1.0F < height) {
        context.Measure(right, Constraints{.min_width = right_width, .max_width = right_width, .min_height = height, .max_height = height});
      }
    }
    return LayoutResult{}.SetSize(constraints.Constrain({width, height})).Place(left, {})
        .Place(right, two_columns ? Point{left_width + gap, 0} : Point{0, first.height + gap});
  }
};

struct DesignSurfaceSelection {
  std::string selected;
  std::shared_ptr<const std::function<void(std::string)>> select;

  static DesignSurfaceSelection Default() { return {}; }
  bool operator==(const DesignSurfaceSelection& other) const {
    return selected == other.selected && static_cast<bool>(select) == static_cast<bool>(other.select);
  }
};

struct DesignSurfaceTone {
  bool in_hero = false;
  bool in_card = false;
  ResolvedDesignTheme theme;

  static DesignSurfaceTone Default() { return {}; }
  bool operator==(const DesignSurfaceTone&) const = default;
};

View DrawVectorIcon(std::string name, Color color, float size) {
  return Canvas([name = std::move(name), color](PaintContext& paint, Size bounds) {
    const float w = bounds.width;
    const float h = bounds.height;
    const float cx = w * 0.5F;
    const float cy = h * 0.5F;
    const float s = std::min(w, h);
    const StrokeStyle stroke{.width = std::max(1.4F, s * 0.088F), .cap = StrokeCap::Round, .join = StrokeJoin::Round};
    const auto pt = [&](float nx, float ny) { return Point{cx + (nx - 0.5F) * s, cy + (ny - 0.5F) * s}; };

    if (name == "shield") {
      Path p;
      p.MoveTo(pt(0.5F, 0.12F));
      p.LineTo(pt(0.84F, 0.24F));
      p.LineTo(pt(0.84F, 0.52F));
      p.CubicTo(pt(0.84F, 0.72F), pt(0.66F, 0.84F), pt(0.5F, 0.90F));
      p.CubicTo(pt(0.34F, 0.84F), pt(0.16F, 0.72F), pt(0.16F, 0.52F));
      p.LineTo(pt(0.16F, 0.24F));
      p.Close();
      paint.StrokePath(p, color, stroke);
      paint.DrawLine(pt(0.36F, 0.52F), pt(0.47F, 0.62F), color, stroke);
      paint.DrawLine(pt(0.47F, 0.62F), pt(0.66F, 0.41F), color, stroke);
    } else if (name == "lock") {
      paint.DrawBorder({cx - s * 0.30F, cy - s * 0.04F, s * 0.60F, s * 0.42F}, color, stroke, CornerRadii{s * 0.10F});
      paint.DrawArc({cx, cy - s * 0.04F}, s * 0.18F, pi, pi, color, stroke);
      paint.DrawCircle({cx, cy + s * 0.16F}, s * 0.06F, color);
    } else if (name == "mail") {
      paint.DrawBorder({cx - s * 0.38F, cy - s * 0.26F, s * 0.76F, s * 0.52F}, color, stroke, CornerRadii{s * 0.09F});
      paint.DrawLine(pt(0.14F, 0.28F), pt(0.50F, 0.54F), color, stroke);
      paint.DrawLine(pt(0.86F, 0.28F), pt(0.50F, 0.54F), color, stroke);
    } else if (name == "user") {
      paint.DrawArc({cx, cy - s * 0.18F}, s * 0.16F, 0.0F, 2.0F * pi, color, stroke);
      paint.DrawArc({cx, cy + s * 0.38F}, s * 0.30F, pi * 1.12F, pi * 0.76F, color, stroke);
    } else if (name == "check") {
      paint.DrawLine(pt(0.20F, 0.52F), pt(0.42F, 0.74F), color, stroke);
      paint.DrawLine(pt(0.42F, 0.74F), pt(0.82F, 0.28F), color, stroke);
    } else if (name == "bolt") {
      Path p;
      p.MoveTo(pt(0.56F, 0.12F));
      p.LineTo(pt(0.22F, 0.54F));
      p.LineTo(pt(0.50F, 0.54F));
      p.LineTo(pt(0.44F, 0.88F));
      p.LineTo(pt(0.78F, 0.46F));
      p.LineTo(pt(0.50F, 0.46F));
      p.Close();
      paint.StrokePath(p, color, stroke);
    } else if (name == "globe") {
      paint.DrawArc({cx, cy}, s * 0.36F, 0.0F, 2.0F * pi, color, stroke);
      paint.DrawLine(pt(0.14F, 0.50F), pt(0.86F, 0.50F), color, stroke);
      paint.DrawLine(pt(0.50F, 0.14F), pt(0.50F, 0.86F), color, stroke);
    } else if (name == "key") {
      paint.DrawArc(pt(0.34F, 0.50F), s * 0.18F, 0.0F, 2.0F * pi, color, stroke);
      paint.DrawLine(pt(0.52F, 0.50F), pt(0.86F, 0.50F), color, stroke);
      paint.DrawLine(pt(0.74F, 0.50F), pt(0.74F, 0.65F), color, stroke);
      paint.DrawLine(pt(0.86F, 0.50F), pt(0.86F, 0.62F), color, stroke);
    } else if (name == "search") {
      paint.DrawArc(pt(0.44F, 0.44F), s * 0.24F, 0.0F, 2.0F * pi, color, stroke);
      paint.DrawLine(pt(0.62F, 0.62F), pt(0.84F, 0.84F), color, stroke);
    } else if (name == "code") {
      paint.DrawLine(pt(0.36F, 0.30F), pt(0.16F, 0.50F), color, stroke);
      paint.DrawLine(pt(0.16F, 0.50F), pt(0.36F, 0.70F), color, stroke);
      paint.DrawLine(pt(0.64F, 0.30F), pt(0.84F, 0.50F), color, stroke);
      paint.DrawLine(pt(0.84F, 0.50F), pt(0.64F, 0.70F), color, stroke);
    } else if (name == "chart") {
      paint.DrawLine(pt(0.18F, 0.82F), pt(0.84F, 0.82F), color, stroke);
      paint.DrawLine(pt(0.28F, 0.82F), pt(0.28F, 0.54F), color, stroke);
      paint.DrawLine(pt(0.50F, 0.82F), pt(0.50F, 0.32F), color, stroke);
      paint.DrawLine(pt(0.72F, 0.82F), pt(0.72F, 0.44F), color, stroke);
    } else if (name == "layers") {
      Path top;
      top.MoveTo(pt(0.50F, 0.16F));
      top.LineTo(pt(0.86F, 0.36F));
      top.LineTo(pt(0.50F, 0.56F));
      top.LineTo(pt(0.14F, 0.36F));
      top.Close();
      paint.StrokePath(top, color, stroke);
      paint.DrawLine(pt(0.14F, 0.56F), pt(0.50F, 0.76F), color, stroke);
      paint.DrawLine(pt(0.50F, 0.76F), pt(0.86F, 0.56F), color, stroke);
    } else if (name == "phone") {
      paint.DrawBorder({cx - s * 0.22F, cy - s * 0.38F, s * 0.44F, s * 0.76F}, color, stroke, CornerRadii{s * 0.09F});
      paint.DrawCircle({cx, cy + s * 0.24F}, s * 0.045F, color);
    } else if (name == "cloud") {
      paint.DrawArc(pt(0.46F, 0.46F), s * 0.20F, pi, pi, color, stroke);
      paint.DrawArc(pt(0.68F, 0.58F), s * 0.14F, -pi * 0.5F, pi, color, stroke);
      paint.DrawArc(pt(0.30F, 0.58F), s * 0.14F, pi * 0.5F, pi, color, stroke);
      paint.DrawLine(pt(0.30F, 0.72F), pt(0.68F, 0.72F), color, stroke);
    } else if (name == "arrow_right") {
      paint.DrawLine(pt(0.18F, 0.50F), pt(0.82F, 0.50F), color, stroke);
      paint.DrawLine(pt(0.56F, 0.26F), pt(0.82F, 0.50F), color, stroke);
      paint.DrawLine(pt(0.56F, 0.74F), pt(0.82F, 0.50F), color, stroke);
    } else if (name == "plus") {
      paint.DrawLine(pt(0.50F, 0.20F), pt(0.50F, 0.80F), color, stroke);
      paint.DrawLine(pt(0.20F, 0.50F), pt(0.80F, 0.50F), color, stroke);
    } else if (name == "star") {
      Path p;
      for (int i = 0; i < 10; ++i) {
        const float angle = -pi * 0.5F + static_cast<float>(i) * (pi / 5.0F);
        const float r = (i % 2 == 0) ? s * 0.38F : s * 0.16F;
        const Point v{cx + std::cos(angle) * r, cy + std::sin(angle) * r};
        if (i == 0) p.MoveTo(v);
        else p.LineTo(v);
      }
      p.Close();
      paint.StrokePath(p, color, stroke);
    } else if (name == "rocket") {
      Path p;
      p.MoveTo(pt(0.50F, 0.14F));
      p.CubicTo(pt(0.72F, 0.28F), pt(0.74F, 0.56F), pt(0.62F, 0.74F));
      p.LineTo(pt(0.38F, 0.74F));
      p.CubicTo(pt(0.26F, 0.56F), pt(0.28F, 0.28F), pt(0.50F, 0.14F));
      p.Close();
      paint.StrokePath(p, color, stroke);
      paint.DrawCircle(pt(0.50F, 0.44F), s * 0.07F, color);
      paint.DrawLine(pt(0.42F, 0.84F), pt(0.50F, 0.74F), color, stroke);
      paint.DrawLine(pt(0.58F, 0.84F), pt(0.50F, 0.74F), color, stroke);
    } else if (name == "github" || name == "chat" || name == "wechat") {
      paint.DrawArc(pt(0.48F, 0.46F), s * 0.30F, 0.0F, 2.0F * pi, color, stroke);
      paint.DrawCircle(pt(0.38F, 0.45F), s * 0.055F, color);
      paint.DrawCircle(pt(0.58F, 0.45F), s * 0.055F, color);
    } else { // spark (default)
      Path p;
      p.MoveTo(pt(0.50F, 0.12F));
      p.CubicTo(pt(0.54F, 0.40F), pt(0.60F, 0.46F), pt(0.88F, 0.50F));
      p.CubicTo(pt(0.60F, 0.54F), pt(0.54F, 0.60F), pt(0.50F, 0.88F));
      p.CubicTo(pt(0.46F, 0.60F), pt(0.40F, 0.54F), pt(0.12F, 0.50F));
      p.CubicTo(pt(0.40F, 0.46F), pt(0.46F, 0.40F), pt(0.50F, 0.12F));
      p.Close();
      paint.FillPath(p, color);
    }
  }).With(Frame{.width = size, .height = size});
}

View DrawArtwork(std::string variant, const ResolvedDesignTheme& resolved) {
  const Color primary = resolved.spec.colors.primary;
  const Color secondary = resolved.accent_secondary;
  const Color base0 = resolved.hero_start;
  const Color base1 = resolved.hero_end;
  const bool dark_art = true;
  return Canvas([variant = std::move(variant), primary, secondary, base0, base1, dark_art](PaintContext& paint, Size size) {
    const Rect rect{0.0F, 0.0F, size.width, size.height};
    paint.PushClip(rect, CornerRadii{14.0F});
    paint.DrawRect(rect, LinearGradient{.start = {0.0F, 0.0F}, .end = {1.0F, 1.0F},
        .stops = {{0.0F, base0}, {1.0F, base1}}}, CornerRadii{14.0F});

    // Ambient radial glows
    paint.DrawRect(rect, RadialGradient{.center = {0.22F, 0.24F}, .radius = {0.65F, 0.85F},
        .stops = {{0.0F, WithAlpha(primary, 0.55F)}, {1.0F, WithAlpha(primary, 0.0F)}}});
    paint.DrawRect(rect, RadialGradient{.center = {0.82F, 0.78F}, .radius = {0.62F, 0.82F},
        .stops = {{0.0F, WithAlpha(secondary, 0.50F)}, {1.0F, WithAlpha(secondary, 0.0F)}}});

    const float w = size.width;
    const float h = size.height;
    const StrokeStyle hairline{.width = 1.0F};
    if (variant == "dashboard") {
      // Stylized glass analytics window
      const Rect card{w * 0.09F, h * 0.14F, w * 0.82F, h * 0.74F};
      paint.DrawShadow(card, Color::Rgb(0, 0, 0, 0.32F), {0.0F, 6.0F}, 18.0F, 0.0F, CornerRadii{10.0F});
      paint.DrawRect(card, WithAlpha(Color::Rgb(15, 23, 42), 0.72F), CornerRadii{10.0F});
      paint.DrawBorder(card, WithAlpha(Color::White(), 0.18F), hairline, CornerRadii{10.0F});
      // Window dots
      for (int i = 0; i < 3; ++i) {
        paint.DrawCircle({card.x + 14.0F + i * 10.0F, card.y + 13.0F}, 3.0F,
            WithAlpha(i == 0 ? primary : i == 1 ? secondary : Color::White(), 0.78F));
      }
      // Metric bars on left
      for (int i = 0; i < 3; ++i) {
        const float y = card.y + 30.0F + i * 24.0F;
        paint.DrawRect({card.x + 14.0F, y, card.width * 0.24F, 14.0F},
            WithAlpha(Color::White(), i == 0 ? 0.18F : 0.09F), CornerRadii{4.0F});
      }
      // Glowing trend curve
      Path wave;
      const float gx = card.x + card.width * 0.34F;
      const float gw = card.width * 0.58F;
      const float gy = card.y + card.height * 0.78F;
      wave.MoveTo({gx, gy - 14.0F});
      wave.CubicTo({gx + gw * 0.25F, gy - 46.0F}, {gx + gw * 0.48F, gy - 10.0F}, {gx + gw * 0.68F, gy - 54.0F});
      wave.CubicTo({gx + gw * 0.82F, gy - 72.0F}, {gx + gw * 0.92F, gy - 42.0F}, {gx + gw, gy - 68.0F});
      paint.StrokePath(wave, LinearGradient{.start = {0.0F, 0.5F}, .end = {1.0F, 0.5F},
          .stops = {{0.0F, primary}, {1.0F, secondary}}}, card, StrokeStyle{.width = 2.6F, .cap = StrokeCap::Round});
      paint.DrawCircle({gx + gw, gy - 68.0F}, 4.5F, Color::White());
      paint.DrawCircle({gx + gw, gy - 68.0F}, 9.0F, WithAlpha(secondary, 0.35F));
    } else if (variant == "security") {
      const Point center{w * 0.5F, h * 0.5F};
      const float r = std::min(w, h) * 0.38F;
      for (int i = 1; i <= 3; ++i) {
        paint.DrawArc(center, r * (0.48F + i * 0.28F), 0.0F, 2.0F * pi,
            WithAlpha(Color::White(), 0.18F - i * 0.04F), hairline);
      }
      Path shield;
      shield.MoveTo({center.x, center.y - r * 0.72F});
      shield.LineTo({center.x + r * 0.62F, center.y - r * 0.44F});
      shield.LineTo({center.x + r * 0.62F, center.y + r * 0.08F});
      shield.CubicTo({center.x + r * 0.62F, center.y + r * 0.48F}, {center.x + r * 0.26F, center.y + r * 0.70F},
          {center.x, center.y + r * 0.82F});
      shield.CubicTo({center.x - r * 0.26F, center.y + r * 0.70F}, {center.x - r * 0.62F, center.y + r * 0.48F},
          {center.x - r * 0.62F, center.y + r * 0.08F});
      shield.LineTo({center.x - r * 0.62F, center.y - r * 0.44F});
      shield.Close();
      paint.FillPath(shield, LinearGradient{.start = {0.0F, 0.0F}, .end = {1.0F, 1.0F},
          .stops = {{0.0F, WithAlpha(primary, 0.88F)}, {1.0F, WithAlpha(secondary, 0.82F)}}}, rect);
      paint.StrokePath(shield, WithAlpha(Color::White(), 0.45F), StrokeStyle{.width = 1.6F});
      const StrokeStyle check{.width = 3.0F, .cap = StrokeCap::Round, .join = StrokeJoin::Round};
      paint.DrawLine({center.x - r * 0.22F, center.y + r * 0.02F}, {center.x - r * 0.04F, center.y + r * 0.20F}, Color::White(), check);
      paint.DrawLine({center.x - r * 0.04F, center.y + r * 0.20F}, {center.x + r * 0.26F, center.y - r * 0.16F}, Color::White(), check);
    } else if (variant == "waves") {
      for (int i = 0; i < 4; ++i) {
        Path ribbon;
        const float y0 = h * (0.28F + i * 0.16F);
        ribbon.MoveTo({-10.0F, y0});
        ribbon.CubicTo({w * 0.30F, y0 - 34.0F + i * 8.0F}, {w * 0.66F, y0 + 36.0F - i * 6.0F}, {w + 10.0F, y0 - 12.0F});
        paint.StrokePath(ribbon, LinearGradient{.start = {0.0F, 0.5F}, .end = {1.0F, 0.5F},
            .stops = {{0.0F, WithAlpha(primary, 0.72F - i * 0.12F)}, {1.0F, WithAlpha(secondary, 0.78F - i * 0.12F)}}},
            rect, StrokeStyle{.width = 3.2F - i * 0.4F, .cap = StrokeCap::Round});
      }
    } else if (variant == "mesh") {
      for (float x = 20.0F; x < w - 12.0F; x += 22.0F) {
        for (float y = 20.0F; y < h - 12.0F; y += 22.0F) {
          paint.DrawCircle({x, y}, 1.5F, WithAlpha(Color::White(), 0.20F));
        }
      }
      const Rect tile{w * 0.26F, h * 0.22F, w * 0.48F, h * 0.56F};
      paint.DrawRect(tile, LinearGradient{.start = {0.0F, 0.0F}, .end = {1.0F, 1.0F},
          .stops = {{0.0F, WithAlpha(Color::White(), 0.16F)}, {1.0F, WithAlpha(Color::White(), 0.04F)}}}, CornerRadii{14.0F});
      paint.DrawBorder(tile, WithAlpha(Color::White(), 0.28F), hairline, CornerRadii{14.0F});
      paint.DrawCircle({w * 0.50F, h * 0.50F}, std::min(w, h) * 0.14F, WithAlpha(secondary, 0.78F));
    } else { // aurora / brand / workspace / design
      // Fine architectural grid
      for (float x = 28.0F; x < w; x += 36.0F) {
        paint.DrawLine({x, 0.0F}, {x, h}, WithAlpha(Color::White(), 0.05F), hairline);
      }
      for (float y = 28.0F; y < h; y += 36.0F) {
        paint.DrawLine({0.0F, y}, {w, y}, WithAlpha(Color::White(), 0.05F), hairline);
      }
      // Floating glass cards & glowing prism
      const Point c{w * 0.5F, h * 0.5F};
      const float r = std::min(w, h) * 0.34F;
      paint.DrawArc(c, r * 1.18F, -0.4F, 4.6F, WithAlpha(Color::White(), 0.18F), StrokeStyle{.width = 1.2F});
      paint.DrawArc(c, r * 0.82F, 0.8F, 4.4F, WithAlpha(secondary, 0.45F), StrokeStyle{.width = 1.6F});
      const Rect glass_card{c.x - r * 1.15F, c.y - r * 0.62F, r * 2.30F, r * 1.24F};
      paint.DrawRect(glass_card, LinearGradient{.start = {0.0F, 0.0F}, .end = {1.0F, 1.0F},
          .stops = {{0.0F, WithAlpha(Color::White(), 0.16F)}, {1.0F, WithAlpha(Color::White(), 0.05F)}}}, CornerRadii{12.0F});
      paint.DrawBorder(glass_card, WithAlpha(Color::White(), 0.28F), hairline, CornerRadii{12.0F});
      // Inner glowing spark emblem
      Path spark;
      const float sr = r * 0.44F;
      spark.MoveTo({c.x, c.y - sr});
      spark.CubicTo({c.x + sr * 0.16F, c.y - sr * 0.18F}, {c.x + sr * 0.18F, c.y - sr * 0.16F}, {c.x + sr, c.y});
      spark.CubicTo({c.x + sr * 0.18F, c.y + sr * 0.16F}, {c.x + sr * 0.16F, c.y + sr * 0.18F}, {c.x, c.y + sr});
      spark.CubicTo({c.x - sr * 0.16F, c.y + sr * 0.18F}, {c.x - sr * 0.18F, c.y + sr * 0.16F}, {c.x - sr, c.y});
      spark.CubicTo({c.x - sr * 0.18F, c.y - sr * 0.16F}, {c.x - sr * 0.16F, c.y - sr * 0.18F}, {c.x, c.y - sr});
      spark.Close();
      paint.FillPath(spark, LinearGradient{.start = {0.0F, 0.0F}, .end = {1.0F, 1.0F},
          .stops = {{0.0F, Color::White()}, {1.0F, WithAlpha(secondary, 0.92F)}}}, glass_card);
      paint.DrawCircle({glass_card.x + 18.0F, glass_card.y + 18.0F}, 3.5F, WithAlpha(primary, 0.95F));
      paint.DrawCircle({glass_card.x + glass_card.width - 18.0F, glass_card.y + glass_card.height - 18.0F}, 3.5F,
          WithAlpha(secondary, 0.95F));
    }
    paint.DrawBorder(rect, WithAlpha(Color::White(), dark_art ? 0.14F : 0.22F), hairline, CornerRadii{14.0F});
    paint.PopClip();
  }).With(Frame{.height = 172.0F}, CornerRadius(14.0F));
}

[[huxerui::composable]]
View SurfaceField(const a2ui::ComponentContext& context, std::string label, std::string variant,
    std::string placeholder, std::string icon) {
  const auto tone = UseEnvironment<DesignSurfaceTone>();
  const auto& colors = tone.theme.spec.colors;
  const auto binding = context.BindValue("/value");
  const auto* current = binding.value.value.String();
  const auto text = current ? *current : std::string{};
  const auto editing = UseState(TextEditingValue::FromText(text));
  auto style = PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors);
  style.label_placement = TextFieldLabelPlacement::Hidden;
  style.outlined.background = tone.in_hero ? WithAlpha(Color::White(), 0.10F) :
      tone.theme.dark ? WithAlpha(colors.surface_container_high, 0.72F) : colors.surface;
  style.outlined.border = tone.in_hero ? WithAlpha(Color::White(), 0.28F) : colors.outline;
  style.outlined.focused_border = tone.in_hero ? Color::White() : colors.primary;
  style.outlined.corner_radii = CornerRadii{9.0F};
  style.outlined.minimum_height = variant == "multiline" ? 84.0F : 42.0F;
  style.focused_border_width = 1.5F;
  if (tone.in_hero) {
    style.text_style.foreground = Color::White();
    style.placeholder_style.foreground = WithAlpha(Color::White(), 0.62F);
    style.caret = Color::White();
  }
  auto editor = TextField(editing.Get().text == text ? editing.Get() : TextEditingValue::FromText(text))
      .Label(label)
      .Variant(TextFieldVariant::Outlined)
      .OnChanged([editing, write = binding.write, text](const auto& next) {
        if (write && ((editing.Get().text == next.text && next.text == text) || write(a2ui::JsonValue(next.text)))) editing = next;
      });
  if (!placeholder.empty()) editor = std::move(editor).Placeholder(std::move(placeholder));
  if (variant == "password") editor = std::move(editor).Secure();
  if (variant == "multiline") editor = std::move(editor).LineLimits(TextFieldLineLimits::MultiLine(3, 6));
  if (variant == "number") editor = std::move(editor).InputConfiguration({.type = TextInputType::Decimal});
  const Color label_ink = tone.in_hero ? WithAlpha(Color::White(), 0.90F) : colors.on_surface;
  std::vector<View> label_row;
  if (!icon.empty()) label_row.push_back(DrawVectorIcon(icon, tone.in_hero ? WithAlpha(Color::White(), 0.78F) : colors.on_surface_variant, 13.0F));
  label_row.push_back(Text(std::move(label), TextRole::Label)
      .Style({Font::System(12.5F).WithWeight(FontWeight::Medium), label_ink}));
  return Column{
      Row(std::move(label_row)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
      ProvideEnvironment(style, std::move(editor).With(Enabled{bool(binding.write)})),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View SurfaceElement(const a2ui::ComponentContext& context) {
  const auto id = PropertyText(context, "/id");
  const auto selection = UseEnvironment<DesignSurfaceSelection>();
  const auto tone = UseEnvironment<DesignSurfaceTone>();
  const auto& theme = tone.theme.spec;
  const auto& colors = theme.colors;
  const auto kind = PropertyText(context, "/kind");
  const auto variant = PropertyText(context, "/variant");
  const auto label = PropertyText(context, "/label");
  const auto placeholder = PropertyText(context, "/placeholder");
  const auto icon = PropertyText(context, "/icon");
  const bool in_tab = PropertyBool(context, "/inTab");
  const bool in_modal = PropertyBool(context, "/inModal");
  const bool selected = selection.selected == id;
  bool styled_box = false;
  View body;

  if (kind == "Stack" || kind == "Split") {
    const auto children = context.Children("/children");
    const bool entering_hero = kind == "Stack" && (variant == "hero" || variant == "accent");
    const bool entering_card = kind == "Stack" && (variant == "panel" || variant == "card" || variant == "glass");
    auto next_tone = tone;
    if (entering_hero) next_tone.in_hero = true;
    if (entering_card || entering_hero) next_tone.in_card = true;

    std::vector<View> views;
    views.reserve(children.Size());
    for (std::size_t i = 0; i < children.Size(); ++i) {
      View child = children.Build(i);
      if (entering_hero || entering_card) child = ProvideEnvironment(next_tone, std::move(child));
      views.push_back(std::move(child));
    }
    if (kind == "Split" && views.size() == 2) {
      if (variant == "feature") body = View{SurfaceColumns<52>(std::move(views))};
      else if (variant == "sidebar") body = View{SurfaceColumns<34>(std::move(views))};
      else body = View{SurfaceColumns<50>(std::move(views))};
    } else if (variant == "between") {
      body = Row(std::move(views)).With(MainAlign{MainAxisAlignment::SpaceBetween},
          CrossAlign(CrossAxisAlignment::Center), Spacing(10.0F));
    } else if (variant == "center") {
      body = Flow(std::move(views)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
      body = Row{std::move(body)}.With(MainAlign{MainAxisAlignment::Center});
    } else if (variant == "row") {
      body = Flow(std::move(views)).With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
    } else {
      const float gap = variant == "dense" ? 8.0F : variant == "form" ? 14.0F : variant == "hero" ? 16.0F : 12.0F;
      body = Column(std::move(views)).With(Spacing(gap), CrossAlign(CrossAxisAlignment::Stretch));
    }

    if (entering_hero) {
      styled_box = true;
      const LinearGradient grad{.start = {0.0F, 0.0F}, .end = {1.0F, 1.0F},
          .stops = {{0.0F, tone.theme.hero_start}, {1.0F, tone.theme.hero_end}}};
      body = std::move(body).With(Padding(28.0F), CornerRadius(16.0F), Background(grad),
          Border{selected ? colors.primary : WithAlpha(Color::White(), 0.14F), selected ? 1.5F : 1.0F},
          Shadow{.color = Color::Rgb(0, 0, 0, tone.theme.dark ? 0.36F : 0.16F), .offset = {0.0F, 8.0F}, .blur_radius = 24.0F});
    } else if (variant == "glass") {
      styled_box = true;
      body = std::move(body).With(Padding(24.0F), CornerRadius(16.0F), Background(tone.theme.glass_fill),
          Border{selected ? colors.primary : tone.theme.glass_border, selected ? 1.5F : 1.0F},
          Shadow{.color = Color::Rgb(0, 0, 0, tone.theme.dark ? 0.34F : 0.09F), .offset = {0.0F, 8.0F}, .blur_radius = 22.0F});
    } else if (variant == "panel" || variant == "card") {
      styled_box = true;
      body = std::move(body).With(Padding(24.0F), CornerRadius(16.0F), Background(colors.surface_container),
          Border{selected ? colors.primary : colors.outline, selected ? 1.5F : 1.0F},
          Shadow{.color = Color::Rgb(0, 0, 0, tone.theme.dark ? 0.28F : 0.07F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F});
    } else if (variant == "form" && id == "root") {
      styled_box = true;
      body = Column{std::move(body).With(Padding(26.0F), CornerRadius(16.0F), Background(colors.surface_container),
          Border{selected ? colors.primary : colors.outline, selected ? 1.5F : 1.0F},
          Shadow{.color = Color::Rgb(0, 0, 0, tone.theme.dark ? 0.28F : 0.07F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F},
          Frame{.max_width = 460.0F})}.With(CrossAlign(CrossAxisAlignment::Center));
    } else if (in_tab) {
      body = std::move(body).With(Padding(EdgeInsets{.top = 16.0F}));
    }
    if (in_modal) {
      styled_box = true;
      body = std::move(body).With(Frame{.width = 420.0F}, Padding(24.0F), CornerRadius(16.0F),
          Background(colors.surface_container), Border{colors.outline},
          Shadow{.color = Color::Rgb(0, 0, 0, 0.40F), .offset = {0.0F, 12.0F}, .blur_radius = 32.0F});
    }
  } else if (kind == "Text") {
    const bool heading = variant == "display" || variant == "heading" || variant == "subheading" || variant == "metric";
    const float size = variant == "display" ? 28.0F : variant == "metric" ? 26.0F :
        variant == "heading" ? 21.0F : variant == "subheading" ? 16.0F :
        variant == "eyebrow" || variant == "caption" ? 12.0F : 14.0F;
    const auto weight = (variant == "display" || variant == "metric" || variant == "heading") ? FontWeight::Bold :
        (variant == "subheading" || variant == "eyebrow") ? FontWeight::SemiBold : FontWeight::Regular;
    Color ink = colors.on_surface_variant;
    if (tone.in_hero) {
      ink = variant == "eyebrow" ? PreviewTint(tone.theme.accent_secondary, Color::White(), 0.45F) :
          heading ? Color::White() : WithAlpha(Color::White(), 0.78F);
    } else {
      ink = variant == "eyebrow" ? colors.primary : heading ? colors.on_surface : colors.on_surface_variant;
    }
    body = Text(label, heading ? TextRole::Title : TextRole::Body)
        .Style({Font::FromFamily(theme.typography.family, size).WithWeight(weight), ink});
    if (selection.select) body = std::move(body).OnClick([select = selection.select, id] { (*select)(id); });
  } else if (kind == "Badge") {
    Color bg = colors.primary_container;
    Color fg = colors.on_primary_container;
    Color edge = WithAlpha(colors.primary, 0.25F);
    if (variant == "solid") {
      bg = colors.primary;
      fg = colors.on_primary;
      edge = colors.primary;
    } else if (variant == "outline") {
      bg = Color::Transparent();
      fg = tone.in_hero ? Color::White() : colors.on_surface;
      edge = tone.in_hero ? WithAlpha(Color::White(), 0.32F) : colors.outline;
    } else if (variant == "success") {
      bg = WithAlpha(tone.theme.success, tone.in_hero || tone.theme.dark ? 0.20F : 0.14F);
      fg = tone.in_hero ? PreviewTint(tone.theme.success, Color::White(), 0.35F) : tone.theme.success;
      edge = WithAlpha(tone.theme.success, 0.32F);
    } else if (variant == "warning") {
      bg = WithAlpha(tone.theme.warning, tone.in_hero || tone.theme.dark ? 0.20F : 0.14F);
      fg = tone.in_hero ? PreviewTint(tone.theme.warning, Color::White(), 0.35F) : tone.theme.warning;
      edge = WithAlpha(tone.theme.warning, 0.32F);
    } else if (tone.in_hero) {
      bg = WithAlpha(Color::White(), 0.14F);
      fg = Color::White();
      edge = WithAlpha(Color::White(), 0.24F);
    }
    std::vector<View> badge_parts;
    if (!icon.empty()) badge_parts.push_back(DrawVectorIcon(icon, fg, 13.0F));
    badge_parts.push_back(Text(label, TextRole::Label)
        .Style({Font::System(11.5F).WithWeight(FontWeight::SemiBold), fg}));
    auto pill = Row(std::move(badge_parts)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center),
        Padding(EdgeInsets::Symmetric(10.0F, 4.0F)), CornerRadius(999.0F), Background(bg), Border{edge, 1.0F});
    if (selection.select) pill = std::move(pill).OnClick([select = selection.select, id] { (*select)(id); });
    body = Row{std::move(pill)}.With(MainAlign{MainAxisAlignment::Start});
  } else if (kind == "Icon") {
    const std::string glyph = icon.empty() ? "spark" : icon;
    const Color fg = (variant == "accent" || variant == "circle" || variant == "square")
        ? (tone.in_hero ? Color::White() : colors.primary)
        : (tone.in_hero ? WithAlpha(Color::White(), 0.88F) : colors.on_surface_variant);
    View mark = DrawVectorIcon(glyph, fg, 18.0F);
    if (variant == "circle" || variant == "square") {
      const Color fill = tone.in_hero ? WithAlpha(Color::White(), 0.14F) : colors.primary_container;
      mark = Column{std::move(mark)}.With(Padding(8.0F), CornerRadius(variant == "circle" ? 999.0F : 10.0F),
          Background(fill), Border{tone.in_hero ? WithAlpha(Color::White(), 0.20F) : WithAlpha(colors.primary, 0.20F)});
    }
    if (!label.empty()) {
      body = Row{std::move(mark), Text(label, TextRole::Label).Style({
          Font::System(13.0F).WithWeight(FontWeight::Medium),
          tone.in_hero ? WithAlpha(Color::White(), 0.90F) : colors.on_surface})}
          .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
    } else {
      body = Row{std::move(mark)}.With(MainAlign{MainAxisAlignment::Start});
    }
    if (selection.select) body = std::move(body).OnClick([select = selection.select, id] { (*select)(id); });
  } else if (kind == "Image") {
    body = DrawArtwork(variant, tone.theme);
    if (selection.select) body = std::move(body).OnClick([select = selection.select, id] { (*select)(id); });
  } else if (kind == "Divider") {
    const Color line_color = tone.in_hero ? WithAlpha(Color::White(), 0.18F) : colors.outline;
    if (variant == "labeled" && !label.empty()) {
      body = Row{
          Column{ProvideEnvironment(DividerStyle{line_color, 1.0F}, Divider())}.With(Grow()),
          Text(label, TextRole::Label).Style({Font::System(12.0F),
              tone.in_hero ? WithAlpha(Color::White(), 0.66F) : colors.on_surface_variant}),
          Column{ProvideEnvironment(DividerStyle{line_color, 1.0F}, Divider())}.With(Grow()),
      }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center), Padding(EdgeInsets::Symmetric(0.0F, 2.0F)));
    } else {
      body = Column{ProvideEnvironment(DividerStyle{line_color, 1.0F}, context.BuildChild("/child"))}
          .With(CrossAlign(CrossAxisAlignment::Stretch));
    }
  } else if (kind == "TextField") {
    body = SurfaceField(context, label, variant, placeholder, icon);
  } else if (kind == "Button") {
    auto bstyle = UseEnvironment<ButtonStyle>();
    bstyle.normal.corner_radii = CornerRadii{9.0F};
    bstyle.minimum_height = (variant == "link" || variant == "ghost") ? 30.0F : 40.0F;
    if (variant == "primary") {
      bstyle.minimum_height = 42.0F;
      bstyle.label_style = {Font::System(14.0F).WithWeight(FontWeight::SemiBold), colors.on_primary};
      bstyle.disabled.background = PreviewTint(colors.surface_container, colors.primary, tone.theme.dark ? 0.36F : 0.42F);
      bstyle.disabled.foreground = WithAlpha(colors.on_primary, 0.85F);
    } else if (variant == "outline") {
      bstyle.normal.background = tone.in_hero ? WithAlpha(Color::White(), 0.08F) : Color::Transparent();
      bstyle.label_style = {Font::System(13.0F).WithWeight(FontWeight::Medium),
          tone.in_hero ? Color::White() : colors.on_surface};
    } else if (variant == "secondary") {
      bstyle.normal.background = tone.in_hero ? WithAlpha(Color::White(), 0.16F) : colors.surface_container_high;
      bstyle.label_style = {Font::System(13.0F).WithWeight(FontWeight::Medium),
          tone.in_hero ? Color::White() : colors.on_surface};
    } else {
      bstyle.padding = EdgeInsets::Symmetric(6.0F, 4.0F);
      bstyle.label_style = {Font::System(13.0F).WithWeight(FontWeight::Medium),
          tone.in_hero ? PreviewTint(tone.theme.accent_secondary, Color::White(), 0.45F) : colors.primary};
    }
    if (variant == "link" || variant == "ghost") {
      body = Row{ProvideEnvironment(bstyle, context.BuildChild("/child"))}.With(MainAlign{MainAxisAlignment::Start});
    } else {
      body = Column{ProvideEnvironment(bstyle, context.BuildChild("/child"))}.With(CrossAlign(CrossAxisAlignment::Stretch));
      if (variant == "outline") {
        body = std::move(body).With(CornerRadius(9.0F),
            Border{tone.in_hero ? WithAlpha(Color::White(), 0.28F) : colors.outline, 1.0F});
      } else if (variant == "primary") {
        body = std::move(body).With(CornerRadius(9.0F),
            Shadow{.color = WithAlpha(colors.primary, tone.theme.dark ? 0.32F : 0.24F), .offset = {0.0F, 4.0F}, .blur_radius = 14.0F});
      }
    }
  } else {
    // Tabs, Modal, CheckBox, ChoicePicker, Slider -- delegated directly to Lib-A2UI BasicCatalog!
    body = Stack{context.BuildChild("/child")};
  }

  if (selected && !styled_box) {
    body = std::move(body).With(CornerRadius(8.0F), Border{colors.primary, 1.5F});
  }
  return context.WithAccessibility(std::move(body)).Key("design-hit/" + id);
}

const a2ui::Catalog& DesignCatalog() {
  static const auto result = a2ui::Catalog::Create(a2ui::JsonValue::Parse(R"({
    "protocolVersion":"1.0","catalogId":"urn:ganwork:design:v1","components":{
      "Element":{"type":"object","properties":{
        "component":{"const":"Element"},"kind":{"type":"string"},"variant":{"type":"string"},"label":{"type":"string"},
        "placeholder":{"type":"string"},"icon":{"type":"string"},
        "inTab":{"type":"boolean"},"inModal":{"type":"boolean"},
        "children":{"$ref":"common_types.json#/$defs/ChildList"},
        "value":{"$ref":"common_types.json#/$defs/DynamicString"},
        "child":{"$ref":"common_types.json#/$defs/Child"}
      },"required":["component","kind","variant","label"]}
    }
  })"), {.components = {{"Element", SurfaceElement}}});
  if (!result.catalog) throw std::logic_error(result.diagnostics.front().message);
  return *result.catalog;
}

std::optional<ImageVariant> LookupBasicIcon(std::string_view name) {
  if (name == "code") return ImageVariant{::app::images::code};
  if (name == "layers") return ImageVariant{::app::images::layers};
  if (name == "design") return ImageVariant{::app::images::design};
  if (name == "settings") return ImageVariant{::app::images::settings};
  if (name == "shield") return ImageVariant{::app::images::shield};
  if (name == "chat") return ImageVariant{::app::images::chat};
  if (name == "folder") return ImageVariant{::app::images::folder};
  if (name == "add" || name == "plus") return ImageVariant{::app::images::add};
  if (name == "close") return ImageVariant{::app::images::close};
  if (name == "check") return ImageVariant{::app::images::reply_check};
  if (name == "slides") return ImageVariant{::app::images::slides};
  if (name == "goal") return ImageVariant{::app::images::goal};
  if (name == "inbox") return ImageVariant{::app::images::inbox};
  if (name == "brand" || name == "spark") return ImageVariant{::app::images::agentkit_mark};
  return {};
}

const a2ui::Catalog& NativeCatalog() {
  static const auto result = a2ui::MakeBasicCatalog({
      .load_image = [](Uri uri) -> Task<std::optional<ImageVariant>> {
        const auto asset = uri.ToString();
        if (asset == std::string(image_base) + "brand") co_return ImageVariant{::app::images::agentkit_mark};
        if (asset == std::string(image_base) + "workspace") co_return ImageVariant{::app::images::layers};
        if (asset == std::string(image_base) + "design") co_return ImageVariant{::app::images::design};
        co_return std::nullopt;
      },
      .find_icon = LookupBasicIcon,
      .build_audio_view = [](const a2ui::MediaRequest&) -> View { return {}; },
      .build_video_view = [](const a2ui::MediaRequest&) -> View { return {}; },
      .open_url = [](const Uri&) -> a2ui::FunctionResult { return a2ui::FunctionError{"unavailable", "No prototype URL action"}; }});
  if (!result.catalog) throw std::logic_error(result.diagnostics.front().message);
  return *result.catalog;
}

a2ui::RendererSession MakeRenderer(TaskScope tasks, std::function<bool(a2ui::OutboundMessage)> action = {}) {
  return a2ui::RendererSession::Create(tasks, {.catalogs = {{DesignCatalog()}, {NativeCatalog()}},
      .send_message = std::move(action)});
}

ThemeDefinition BuildSurfaceControls(const ResolvedDesignTheme& resolved) {
  const auto& theme = resolved.spec;
  const auto& colors = theme.colors;
  ThemeDefinition overrides = MaterialThemeDefinition(theme);
  auto button = PreviewSecondaryButton(ButtonStyle::Default(), colors);
  button.normal.corner_radii = CornerRadii{9.0F};
  button.minimum_height = 38.0F;
  button.indication = PreviewRowIndication(theme, 9.0F);
  overrides.Set(std::move(button));
  overrides.Set(PreviewFormFieldStyle(TextFieldStyle::Default(), colors));
  overrides.Set(DividerStyle{colors.outline, 1.0F});

  auto tabs = TabsStyle::Default();
  tabs.background = Color::Transparent();
  tabs.label_style = {Font::System(13.5F).WithWeight(FontWeight::Medium), colors.on_surface_variant};
  tabs.selected_label = colors.primary;
  tabs.disabled_label = WithAlpha(colors.on_surface_variant, 0.45F);
  tabs.indicator = colors.primary;
  tabs.indicator_height = 2.5F;
  tabs.indicator_corner_radius = 2.0F;
  tabs.divider_color = colors.outline;
  tabs.divider_height = 1.0F;
  tabs.minimum_height = 40.0F;
  tabs.item_padding = EdgeInsets::Symmetric(16.0F, 8.0F);
  tabs.indication = PreviewRowIndication(theme, 7.0F);
  overrides.Set(std::move(tabs));

  auto chip = ChipStyle::Default();
  chip.normal.background = colors.surface_container_high;
  chip.selected.background = colors.primary;
  chip.label_style = {Font::System(12.5F).WithWeight(FontWeight::Medium), colors.on_surface};
  chip.selected.foreground = colors.on_primary;
  chip.normal.border = Border{colors.outline, 1.0F};
  chip.selected.border = Border{colors.primary, 1.0F};
  chip.normal.corner_radii = CornerRadii{999.0F};
  chip.minimum_height = 30.0F;
  overrides.Set(std::move(chip));

  auto checkbox = CheckboxStyle::Default();
  checkbox.checked_background = colors.primary;
  checkbox.checkmark = colors.on_primary;
  checkbox.unchecked_border = Border{colors.outline, 1.6F};
  checkbox.corner_radii = CornerRadii{5.0F};
  overrides.Set(std::move(checkbox));

  auto radio = RadioButtonStyle::Default();
  radio.selected_color = colors.primary;
  radio.unselected_color = colors.outline;
  overrides.Set(std::move(radio));

  auto slider = SliderStyle::Default();
  slider.active_track = colors.primary;
  slider.inactive_track = WithAlpha(colors.outline, 0.45F);
  slider.thumb = colors.primary;
  overrides.Set(std::move(slider));

  return overrides;
}

} // namespace

kit::JsonSchema DesignSurfaceSchema() {
  static const auto schema = [] {
    auto value = Json::parse(R"({
      "type":"object","additionalProperties":false,"required":["title","brief","theme","components"],
      "properties":{
        "title":{"type":"string"},
        "brief":{"type":"string"},
        "theme":{
          "type":"object","additionalProperties":false,
          "required":["appearance","palette","accent","accent_secondary"],
          "properties":{
            "appearance":{"type":"string","enum":["auto","light","dark"]},
            "palette":{"type":"string","enum":["brand","aurora","midnight","emerald","sunset","crimson","ocean","monochrome"]},
            "accent":{"type":"string"},
            "accent_secondary":{"type":"string"}
          }
        },
        "components":{"type":"array","items":{"type":"object","additionalProperties":false,
          "required":["id","component","label","note","variant","placeholder","icon","options","children"],
          "properties":{
            "id":{"type":"string"},
            "component":{"type":"string"},
            "label":{"type":"string"},
            "note":{"type":"string"},
            "variant":{"type":"string"},
            "placeholder":{"type":"string"},
            "icon":{"type":"string"},
            "options":{"type":"array","items":{"type":"string"}},
            "children":{"type":"array","items":{"type":"string"}}
          }}}
      }
    })");
    auto names = Json::array();
    for (const auto& [name, choices] : variants) names.push_back(name);
    value["properties"]["components"]["items"]["properties"]["component"]["enum"] = std::move(names);
    return DecodeJson(value);
  }();
  return {schema};
}

kit::AgentResult<DesignBoard> ParseDesign(const kit::JsonValue& document) {
  using Result = kit::AgentResult<DesignBoard>;
  try {
    const auto value = EncodeJson(document);
    if (!value.is_object()) throw std::invalid_argument("Design document must be a JSON object");
    for (const auto& [key, ignored] : value.items()) {
      if (key != "title" && key != "brief" && key != "components" && key != "theme")
        throw std::invalid_argument("Unknown design field " + key);
    }
    DesignBoard board{TextValue(value, "title", 640), TextValue(value, "brief", 4800)};
    if (const auto theme_it = value.find("theme"); theme_it != value.end() && !theme_it->is_null()) {
      if (!theme_it->is_object()) throw std::invalid_argument("theme must be an object");
      for (const auto& [key, ignored] : theme_it->items()) {
        if (key != "appearance" && key != "palette" && key != "accent" && key != "accent_secondary")
          throw std::invalid_argument("Unknown theme field " + key);
      }
      if (theme_it->contains("appearance")) board.theme.appearance = TextValue(*theme_it, "appearance", 16);
      if (theme_it->contains("palette")) board.theme.palette = TextValue(*theme_it, "palette", 24);
      board.theme.accent = OptionalText(*theme_it, "accent", 16);
      board.theme.accent_secondary = OptionalText(*theme_it, "accent_secondary", 16);
      if (!appearances.contains(board.theme.appearance))
        throw std::invalid_argument("Invalid theme appearance " + board.theme.appearance);
      if (!palettes.contains(board.theme.palette))
        throw std::invalid_argument("Invalid theme palette " + board.theme.palette);
      if (!board.theme.accent.empty() && !ParseHexColor(board.theme.accent))
        throw std::invalid_argument("theme.accent must be empty or #RRGGBB");
      if (!board.theme.accent_secondary.empty() && !ParseHexColor(board.theme.accent_secondary))
        throw std::invalid_argument("theme.accent_secondary must be empty or #RRGGBB");
    }

    const auto& components = value.at("components");
    if (!components.is_array() || components.size() < 2 || components.size() > max_components)
      throw std::invalid_argument("A design needs a root and up to 48 components");

    struct ParsedEntry {
      std::string id;
      std::string kind;
      std::string variant;
      std::string label;
      std::string note;
      std::string placeholder;
      std::string icon;
      std::vector<std::string> options;
      std::vector<std::string> children;
    };
    std::vector<ParsedEntry> entries;
    entries.reserve(components.size());
    std::map<std::string, std::size_t, std::less<>> index_by_id;

    for (const auto& entry : components) {
      if (!entry.is_object()) throw std::invalid_argument("Each component must be an object");
      for (const auto& [key, ignored] : entry.items()) {
        if (key != "id" && key != "component" && key != "label" && key != "note" && key != "variant" &&
            key != "children" && key != "placeholder" && key != "icon" && key != "options") {
          throw std::invalid_argument("Unknown component field " + key);
        }
      }
      const auto id = TextValue(entry, "id", 64);
      const auto kind = TextValue(entry, "component", 24);
      const auto variant = TextValue(entry, "variant", 24);
      const bool allow_empty_label = (kind == "Divider" && variant == "line") || kind == "Icon";
      const auto label = TextValue(entry, "label", 640, allow_empty_label);
      auto note = TextValue(entry, "note", 1920, true);
      auto placeholder = OptionalText(entry, "placeholder", 320);
      auto icon = OptionalText(entry, "icon", 32);
      std::vector<std::string> options;
      if (const auto opt = entry.find("options"); opt != entry.end() && !opt->is_null()) {
        if (!opt->is_array() || opt->size() > 12) throw std::invalid_argument("Invalid options for " + id);
        std::set<std::string> seen_options;
        for (const auto& item : *opt) {
          auto text = item.get<std::string>();
          if (text.empty() || text.size() > 120 || !seen_options.insert(text).second)
            throw std::invalid_argument("Invalid or duplicate option in " + id);
          options.push_back(std::move(text));
        }
      }
      const auto& references = entry.at("children");
      const auto choices = variants.find(kind);
      if (!SafeComponentId(id) || choices == variants.end() || !choices->second.contains(variant) ||
          !references.is_array() || references.size() > max_components || index_by_id.contains(id)) {
        throw std::invalid_argument("Invalid or duplicate design component " + id);
      }
      auto children = references.get<std::vector<std::string>>();
      const bool is_container = (kind == "Stack" || kind == "Split" || kind == "Tabs" || kind == "Modal");
      if ((kind == "Split" && children.size() != 2) || (kind == "Modal" && children.size() != 2) ||
          (kind == "Tabs" && (children.size() < 2 || children.size() > 6)) ||
          (kind == "Stack" && children.empty()) || (!is_container && !children.empty()) ||
          (id == "root" && (kind == "Modal" || !is_container || children.empty()))) {
        throw std::invalid_argument("Invalid children for component " + id);
      }
      if (kind == "ChoicePicker" && options.size() < 2) {
        throw std::invalid_argument("ChoicePicker requires at least 2 options in " + id);
      }
      index_by_id.emplace(id, entries.size());
      if (id != "root") {
        board.nodes.push_back({id, kind, label, note, variant, children, placeholder, icon, options});
      }
      entries.push_back({id, kind, variant, label, std::move(note), std::move(placeholder),
          std::move(icon), std::move(options), std::move(children)});
    }

    std::set<std::string, std::less<>> visited;
    std::map<std::string, std::string, std::less<>> parent_of;
    const auto walk = [&](const auto& self, const std::string& id, unsigned depth) -> void {
      const auto found = index_by_id.find(id);
      if (depth > 10 || found == index_by_id.end() || !visited.insert(id).second)
        throw std::invalid_argument("Component tree has a missing, repeated or cyclic child at " + id);
      const auto& node = entries[found->second];
      for (const auto& child : node.children) {
        parent_of[child] = id;
        self(self, child, depth + 1);
      }
    };
    walk(walk, "root", 0);
    if (visited.size() != entries.size()) throw std::invalid_argument("Every component must be reachable from root");

    // Validate Tabs children have non-empty titles.
    for (const auto& node : entries) {
      if (node.kind == "Tabs") {
        for (const auto& child_id : node.children) {
          if (entries[index_by_id.at(child_id)].label.empty())
            throw std::invalid_argument("Tab panel " + child_id + " needs a non-empty label as its tab title");
        }
      }
    }

    auto is_required_field = [](const ParsedEntry& entry) {
      return entry.kind == "TextField" &&
          (entry.variant == "required" || entry.variant == "password" || entry.variant == "email");
    };
    auto collect_scoped_required = [&](const std::string& button_id) -> Json {
      std::string scope = "root";
      std::string cursor = button_id;
      for (auto pit = parent_of.find(cursor); pit != parent_of.end(); pit = parent_of.find(cursor)) {
        const auto& parent = entries[index_by_id.at(pit->second)];
        if (parent.kind == "Tabs" || parent.kind == "Modal") {
          scope = cursor;
          break;
        }
        if (parent.kind == "Stack" &&
            (parent.variant == "form" || parent.variant == "panel" || parent.variant == "card" || parent.variant == "glass")) {
          // Prefer the innermost form/panel container if we haven't hit a tab/modal boundary yet.
          scope = parent.id;
          // Keep walking only to check if we are inside a Tabs/Modal branch; if so, prefer the form inside it.
          break;
        }
        cursor = pit->second;
      }
      Json checks = Json::array();
      const auto collect = [&](const auto& self, const std::string& id, bool is_scope_root) -> void {
        const auto& node = entries[index_by_id.at(id)];
        if (!is_scope_root && (node.kind == "Tabs" || node.kind == "Modal")) return;
        if (is_required_field(node)) {
          const Json binding{{"@path", "/" + node.id}};
          checks.push_back({{"condition", {{"@call", "required"}, {"catalogId", basic_id}, {"args", {{"value", binding}}}}}});
          if (node.variant == "email") {
            checks.push_back({{"condition", {{"@call", "email"}, {"catalogId", basic_id}, {"args", {{"value", binding}}}}}});
          }
        }
        for (const auto& child : node.children) self(self, child, false);
      };
      collect(collect, scope, true);
      return checks;
    };

    auto a2components = Json::array();
    auto model = Json::object();
    for (const auto& node : entries) {
      Json element{{"id", node.id}, {"component", "Element"}, {"kind", node.kind},
          {"variant", node.variant}, {"label", node.label}};
      if (!node.placeholder.empty()) element["placeholder"] = node.placeholder;
      if (!node.icon.empty()) element["icon"] = node.icon;
      if (const auto pit = parent_of.find(node.id); pit != parent_of.end()) {
        const auto& parent = entries[index_by_id.at(pit->second)];
        if (parent.kind == "Tabs") element["inTab"] = true;
        if (parent.kind == "Modal" && parent.children.size() == 2 && parent.children[1] == node.id) {
          element["inModal"] = true;
        }
      }

      if (node.kind == "Stack" || node.kind == "Split") {
        element["children"] = node.children;
      } else if (node.kind == "TextField") {
        model[node.id] = "";
        element["value"] = Json{{"@path", "/" + node.id}};
      } else if (node.kind == "CheckBox" || node.kind == "Button" || node.kind == "Tabs" ||
                 node.kind == "Modal" || node.kind == "ChoicePicker" || node.kind == "Slider" ||
                 (node.kind == "Divider" && node.variant == "line")) {
        const auto control_id = "__control_" + node.id;
        element["child"] = control_id;
        Json control{{"id", control_id}, {"component", node.kind}, {"@catalogId", basic_id}};
        const Json binding{{"@path", "/" + node.id}};
        if (node.kind == "CheckBox") {
          model[node.id] = (node.variant == "checked");
          control["label"] = node.label;
          control["value"] = binding;
        } else if (node.kind == "Button") {
          const auto caption = "__label_" + node.id;
          a2components.push_back({{"id", caption}, {"component", "Text"}, {"@catalogId", basic_id}, {"text", node.label}});
          control["child"] = caption;
          control["variant"] = (node.variant == "link" || node.variant == "ghost") ? "borderless" :
              node.variant == "primary" ? "primary" : "default";
          control["action"] = {{"event", {{"name", node.id}}}};
          if (node.variant == "primary") {
            auto scoped = collect_scoped_required(node.id);
            if (!scoped.empty()) control["@checks"] = std::move(scoped);
          }
        } else if (node.kind == "Tabs") {
          auto tabs = Json::array();
          for (const auto& child_id : node.children) {
            tabs.push_back({{"title", entries[index_by_id.at(child_id)].label}, {"child", child_id}});
          }
          control["tabs"] = std::move(tabs);
        } else if (node.kind == "Modal") {
          control["trigger"] = node.children[0];
          control["content"] = node.children[1];
        } else if (node.kind == "ChoicePicker") {
          auto opts = Json::array();
          for (const auto& text : node.options) opts.push_back({{"label", text}, {"value", text}});
          control["label"] = node.label;
          control["options"] = std::move(opts);
          control["variant"] = node.variant == "multi" ? "multipleSelection" : "mutuallyExclusive";
          control["displayStyle"] = node.variant == "chips" ? "chips" : "checkbox";
          control["value"] = binding;
          model[node.id] = node.variant == "multi" ? Json::array() : Json::array({node.options.front()});
        } else if (node.kind == "Slider") {
          control["label"] = node.label;
          control["min"] = 0;
          control["max"] = 100;
          control["value"] = binding;
          model[node.id] = 64;
        } else if (node.kind == "Divider") {
          control["axis"] = "horizontal";
        }
        a2components.push_back(std::move(control));
      }
      a2components.push_back(std::move(element));
    }

    board.surface = Json{{"version", "1.0"}, {"createSurface", {{"surfaceId", surface_id},
        {"catalogId", catalog_id}, {"components", std::move(a2components)}, {"dataModel", std::move(model)}}}}.dump();
    return Result::Success(std::move(board));
  } catch (const std::exception& error) {
    return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = error.what()});
  }
}

kit::JsonValue SampleDesignSurface(std::string title, bool release) {
  const auto component = [](std::string id, std::string kind, std::string label, std::string variant,
                            std::string note = {}, std::vector<std::string> children = {},
                            std::string placeholder = {}, std::string icon = {},
                            std::vector<std::string> options = {}) -> Json {
    return {{"id", std::move(id)}, {"component", std::move(kind)}, {"label", std::move(label)},
        {"variant", std::move(variant)}, {"note", std::move(note)}, {"placeholder", std::move(placeholder)},
        {"icon", std::move(icon)}, {"options", std::move(options)}, {"children", std::move(children)}};
  };
  if (title.empty() || title.size() > 148 || release) title = "Settings";
  const auto panel = release ? "product" : "appearance";
  const auto field = release ? "description" : "theme";
  const auto toggle = release ? "mode" : "contrast";
  const auto caption = release ? "product_title" : "appearance_title";
  return DecodeJson({{"title", title}, {"brief", "Group preferences by purpose and make the current value visible."},
      {"theme", {{"appearance", "auto"}, {"palette", "brand"}, {"accent", ""}, {"accent_secondary", ""}}},
      {"components", Json::array({
          component("root", "Stack", title, "plain", {}, {"heading", panel, "save"}),
          component("heading", "Text", release ? "Settings" : "Preferences", "display", "Start with a clear name for the area."),
          component(panel, "Stack", release ? "Product mode" : "Appearance", "panel", "Related options share the same section.",
              {caption, field, toggle}),
          component(caption, "Text", release ? "Product mode" : "Appearance", "heading"),
          component(field, release ? "Text" : "TextField", release ? "Manage the settings used by this workspace." : "Theme",
              release ? "body" : "text", release ? "Explain what the setting changes." : "Default to the system setting and expose available choices.",
              {}, release ? "" : "System default"),
          component(toggle, "CheckBox", release ? "Enabled" : "Increase contrast", release ? "checked" : "unchecked",
              "The preference can be changed without leaving this screen."),
          component("save", "Button", "Save changes", "primary", "Keep the primary action near the bottom.")
      })}});
}

std::optional<std::string> CheckDesignSurface(TaskScope tasks, const DesignBoard& board) {
  auto renderer = MakeRenderer(tasks);
  const auto loaded = renderer.ReceiveMessage(board.surface, renderer.Capabilities());
  renderer.Close();
  if (loaded.accepted) return {};
  if (loaded.diagnostics.empty()) return "The renderer could not open the prototype";
  const auto& error = loaded.diagnostics.front();
  return error.path ? error.message + " at " + *error.path : error.message;
}

[[huxerui::composable]]
View RenderDesignSurface(std::shared_ptr<const DesignBoard> board, std::string highlighted,
    std::optional<float> height, std::function<void(std::string)> select) {
  const auto tasks = UseTaskScope();
  const auto renderer = UseState(std::optional<a2ui::RendererSession>{});
  const auto notice = UseState(std::string{});
  const auto select_ref = UseState(std::make_shared<std::function<void(std::string)>>());
  *select_ref.Get() = select;

  Lifecycle([board, tasks, renderer, notice, select_ref] {
    renderer = std::nullopt;
    notice = std::string{};
    auto session = MakeRenderer(tasks, [select_ref, notice](a2ui::OutboundMessage message) {
      const auto* action = message.envelope.Find("action");
      const auto* name = action ? action->Find("name") : nullptr;
      const auto* id = name ? name->String() : nullptr;
      if (!id) return false;
      if (const auto& cb = *select_ref.Get(); cb) cb(*id);
      notice = std::string(*id);
      return true;
    });
    auto loaded = session.ReceiveMessage(board->surface, session.Capabilities());
    if (loaded.accepted) renderer = session;
    else if (!loaded.diagnostics.empty()) notice = loaded.diagnostics.front().message;
    return [session] { session.Close(); };
  }, board);

  const auto host_theme = UseTheme();
  const auto resolved = BuildDesignTheme(board->theme, host_theme);
  const auto& colors = resolved.spec.colors;
  const auto controls = BuildSurfaceControls(resolved);

  std::vector<View> content;
  if (renderer.Get()) {
    auto surface = a2ui::SurfaceView(*renderer.Get(), surface_id);
    const DesignSurfaceTone initial_tone{.in_hero = false, .in_card = false, .theme = resolved};
    content.push_back(Theme(controls,
        ProvideEnvironment(initial_tone,
            ProvideEnvironment(DesignSurfaceSelection{std::move(highlighted),
                select ? std::make_shared<const std::function<void(std::string)>>(select) : nullptr},
                std::move(surface)))));
  }
  if (!notice.Get().empty()) {
    const auto clicked = std::ranges::find(board->nodes, notice.Get(), &DesignNode::id);
    content.push_back(Row{
        DrawVectorIcon("check", resolved.success, 14.0F),
        Text(clicked == board->nodes.end() ? StringVariant(notice.Get()) :
            StringVariant::Format(::app::strings::ui_design_action_simulated, clicked->label), TextRole::Label)
            .Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface})
            .Key("design-surface-feedback"),
    }.With(Spacing(6.0F), Padding(EdgeInsets::Symmetric(10.0F, 6.0F)), CornerRadius(8.0F),
        Background(WithAlpha(resolved.success, resolved.dark ? 0.16F : 0.12F)),
        Border{WithAlpha(resolved.success, 0.30F), 1.0F}, CrossAlign(CrossAxisAlignment::Center)));
  }

  const LinearGradient backdrop{.start = {0.0F, 0.0F}, .end = {1.0F, 1.0F},
      .stops = {{0.0F, resolved.canvas_start}, {1.0F, resolved.canvas_end}}};
  auto surface = Column(std::move(content))
      .With(Spacing(12.0F), Padding(20.0F), CrossAlign(CrossAxisAlignment::Stretch),
          Background(backdrop), CornerRadius(12.0F), Border{WithAlpha(colors.outline, 0.65F), 1.0F})
      .Key("design-surface");
  if (height) return ScrollView(std::move(surface)).With(Frame{.max_height = *height}, ScrollBar());
  return surface;
}

} // namespace agentkit_preview
