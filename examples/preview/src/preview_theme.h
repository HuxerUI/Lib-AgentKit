#pragma once

#include <app_resources.h>
#include <huxerui/huxerui.h>

#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>

namespace agentkit_preview {

enum class PreviewPalette { Graphite, Indigo, Forest, Sandstone };

inline huxerui::Color PreviewTint(huxerui::Color surface, huxerui::Color ink, float weight) {
  return {std::lerp(surface.red, ink.red, weight), std::lerp(surface.green, ink.green, weight),
      std::lerp(surface.blue, ink.blue, weight), 1.0F};
}

inline huxerui::Color PreviewSuccess(huxerui::ThemeBrightness brightness) {
  return brightness == huxerui::ThemeBrightness::Dark ? huxerui::Color::Rgb(158, 217, 179) : huxerui::Color::Rgb(34, 102, 62);
}

inline huxerui::Color PreviewWarning(huxerui::ThemeBrightness brightness) {
  return brightness == huxerui::ThemeBrightness::Dark ? huxerui::Color::Rgb(239, 188, 117) : huxerui::Color::Rgb(146, 84, 25);
}

inline huxerui::Color PreviewHairline(const huxerui::ColorScheme& colors) {
  auto line = colors.on_surface;
  line.alpha = 0.085F;
  return line;
}

inline huxerui::Shadow PreviewSheetShadow(const huxerui::ThemeSpec& theme) {
  const bool dark = theme.brightness == huxerui::ThemeBrightness::Dark;
  return huxerui::Shadow{
      .color = huxerui::Color::Rgb(0, 0, 0, dark ? 0.34F : 0.06F),
      .offset = {0.0F, dark ? 4.0F : 2.0F},
      .blur_radius = dark ? 18.0F : 12.0F,
      .spread = -4.0F,
  };
}

inline huxerui::View PreviewFloatingSheet(huxerui::View child, const huxerui::ThemeSpec& theme, bool compact) {
  using namespace huxerui;
  const auto& colors = theme.colors;
  return Column{std::move(child).With(Grow())}
      .With(Grow(), Background(colors.surface), CornerRadius(compact ? 0.0F : 14.0F), ClipChildren{},
          Border{compact ? Color::Transparent() : PreviewHairline(colors), compact ? 0.0F : 1.0F},
          CrossAlign(CrossAxisAlignment::Stretch));
}

inline huxerui::ButtonStyle PreviewSecondaryButton(huxerui::ButtonStyle style, const huxerui::ColorScheme& colors) {
  style.normal.background = colors.surface_container_high;
  style.label_style = {huxerui::Font::System(13.0F).WithWeight(huxerui::FontWeight::Medium), colors.on_surface};
  style.disabled.background = colors.surface_container_low;
  style.disabled.foreground = colors.on_surface_variant;
  style.minimum_height = 32.0F;
  style.padding = huxerui::EdgeInsets::Symmetric(12.0F, 5.0F);
  style.normal.corner_radii = huxerui::CornerRadii{8.0F};
  return style;
}

inline huxerui::ButtonStyle PreviewDangerButton(huxerui::ButtonStyle style, const huxerui::ColorScheme& colors) {
  style = PreviewSecondaryButton(std::move(style), colors);
  auto tint = colors.error;
  tint.alpha = 0.10F;
  style.normal.background = tint;
  style.label_style.foreground = colors.error;
  style.disabled.background = colors.surface_container_low;
  style.disabled.foreground = colors.on_surface_variant;
  return style;
}

inline huxerui::ButtonStyle PreviewPrimaryButton(huxerui::ButtonStyle style, const huxerui::ColorScheme& colors) {
  style = PreviewSecondaryButton(std::move(style), colors);
  style.normal.background = colors.primary;
  style.label_style.font = style.label_style.font.WithWeight(huxerui::FontWeight::SemiBold);
  style.label_style.foreground = colors.on_primary;
  style.disabled.background = colors.surface_container_high;
  style.disabled.foreground = colors.on_surface_variant;
  return style;
}

inline huxerui::IconButtonStyle PreviewChromeIconStyle(const huxerui::ThemeSpec& theme) {
  using namespace huxerui;
  auto style = IconButtonStyle::Default();
  style.normal.foreground = theme.colors.on_surface_variant;
  style.icon_size = 18.0F;
  style.minimum_interactive_size = 34.0F;
  style.state_layer_size = 32.0F;
  style.normal.corner_radii = CornerRadii{8.0F};
  auto indication = theme.interactions.indication;
  auto hover = theme.colors.on_surface;
  hover.alpha = 0.08F;
  auto press = theme.colors.on_surface;
  press.alpha = 0.14F;
  const auto corners = CornerRadii{8.0F};
  indication.geometry = {.clip_corner_radii = corners};
  indication.hover = IndicationLayer{.fill = hover, .corner_radii = corners, .placement = IndicationPlacement::BehindContent};
  indication.press = IndicationLayer{.fill = press, .corner_radii = corners, .placement = IndicationPlacement::BehindContent};
  indication.ripple.reset();
  style.indication = std::move(indication);
  return style;
}

inline huxerui::View PreviewChromeAction(huxerui::ImageResource image, huxerui::StringVariant label,
    std::function<void()> action, const huxerui::ThemeSpec& theme) {
  using namespace huxerui;
  return ProvideEnvironment(PreviewChromeIconStyle(theme), IconButton(image, label)
      .OnClick(std::move(action)).With(PointerCursor(PointerCursorKind::Hand), Tooltip(label)));
}

inline huxerui::View PreviewBackAction(huxerui::StringVariant label, std::function<void()> back,
                                      const huxerui::ThemeSpec& theme) {
  return PreviewChromeAction(::app::images::arrow_left, std::move(label), std::move(back), theme);
}

inline huxerui::View PreviewPaneHeader(huxerui::ImageResource image, huxerui::StringVariant title,
    huxerui::StringVariant close_label, const char* close_key, std::function<void()> close, const huxerui::ThemeSpec& theme) {
  using namespace huxerui;
  return Row{
      Image(image).Tint(theme.colors.on_surface_variant).With(Frame{.width = 16.0F, .height = 16.0F}),
      Text(title, TextRole::Title)
          .Style({Font::System(15.0F).WithWeight(FontWeight::SemiBold), theme.colors.on_surface}).With(Grow()),
      PreviewChromeAction(::app::images::close, std::move(close_label), std::move(close), theme).Key(close_key),
  }.With(Frame{.min_height = 46.0F}, Padding(EdgeInsets{.right = 8.0F, .left = 14.0F}),
      Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

inline huxerui::Indication PreviewRowIndication(const huxerui::ThemeSpec& theme, float radius) {
  using namespace huxerui;
  auto indication = theme.interactions.indication;
  const auto corners = CornerRadii{radius};
  auto hover = theme.colors.on_surface;
  hover.alpha = 0.07F;
  auto press = hover;
  press.alpha = 0.13F;
  indication.geometry = {.clip_corner_radii = corners};
  indication.hover = IndicationLayer{.fill = hover,
      .corner_radii = corners, .placement = IndicationPlacement::BehindContent};
  indication.press = IndicationLayer{.fill = press,
      .corner_radii = corners, .placement = IndicationPlacement::BehindContent};
  if (indication.focus) indication.focus->corner_radii = corners;
  indication.ripple.reset();
  return indication;
}

inline huxerui::TextFieldStyle PreviewFormFieldStyle(huxerui::TextFieldStyle field, const huxerui::ColorScheme& colors) {
  using namespace huxerui;
  field.outlined = {
      .background = colors.surface,
      .disabled_background = colors.surface_container_low,
      .border = colors.outline,
      .hovered_border = PreviewTint(colors.outline, colors.on_surface, 0.28F),
      .focused_border = colors.primary,
      .disabled_border = colors.outline,
      .corner_radii = CornerRadii{8.0F},
      .minimum_height = 36.0F,
  };
  field.filled = field.outlined;
  field.filled.background = colors.surface_container_high;
  field.filled.corner_radii = CornerRadii::Top(8.0F);
  field.text_style = {field.text_style.font.WithSize(13.5F), colors.on_surface};
  field.placeholder_style.font = field.text_style.font;
  field.padding = EdgeInsets::Symmetric(11.0F, 7.0F);
  field.focused_border_width = 1.5F;
  field.focused_validation_border_width = 1.5F;
  field.caret_width = 1.0F;
  field.validation_error = colors.error;
  field.validation_text_style.foreground = colors.error;
  field.label_style.foreground = colors.on_surface_variant;
  field.floating_label_style.foreground = colors.on_surface_variant;
  field.placeholder_style.foreground = colors.on_surface_variant;
  field.focused_label = colors.on_primary_container;
  field.disabled_text = colors.on_surface_variant;
  field.disabled_label = colors.on_surface_variant;
  field.disabled_placeholder = colors.on_surface_variant;
  field.error_label = colors.error;
  field.caret = colors.on_primary_container;
  field.selection = PreviewTint(colors.surface, colors.primary, 0.25F);
  field.error_caret = colors.error;
  field.composition = colors.on_primary_container;
  return field;
}

inline huxerui::View PreviewLabeledField(huxerui::StringVariant label, huxerui::View field, const huxerui::ColorScheme& colors) {
  using namespace huxerui;
  return Column {
    Text(std::move(label), TextRole::Label)
        .Style({Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant})
        .With(Semantics{.hidden = true}),
    std::move(field),
  }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

inline huxerui::View PreviewFormDialog(huxerui::StringVariant title, huxerui::View body, huxerui::View actions,
                                      const huxerui::ColorScheme& colors, float width) {
  using namespace huxerui;
  return Column {
    Text(std::move(title), TextRole::Title).Style({Font::System(18.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
        .With(Padding(EdgeInsets::Symmetric(22.0F, 16.0F))),
    ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
    std::move(body),
    ProvideEnvironment(DividerStyle{PreviewHairline(colors)}, Divider()),
    Column {std::move(actions)}.With(Padding(EdgeInsets::Symmetric(22.0F, 13.0F)),
        CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low)),
  }.With(Frame{.width = width}, CrossAlign(CrossAxisAlignment::Stretch));
}

inline void ShowPreviewDialog(const huxerui::DialogHandle& dialogs, huxerui::DialogFactory content,
                              huxerui::DialogOptions options = {}) {
  using namespace huxerui;
  dialogs.Show(DialogFactory{[content = std::move(content)](DialogContext dialog) {
    const auto colors = UseTheme().colors;
    return Column {content(dialog)}.With(CrossAlign(CrossAxisAlignment::Stretch),
        Background(colors.surface_container), CornerRadius(14.0F), Border{colors.outline}, ClipChildren{},
        Shadow{.color = Color::Rgb(0, 0, 0, 0.34F), .blur_radius = 40.0F})
        .Key("preview-dialog-surface");
  }}, std::move(options));
}

inline huxerui::ThemeSpec PreviewTheme(PreviewPalette palette, huxerui::ThemeBrightness brightness) {
  using namespace huxerui;
  struct Tones {
    std::uint32_t surface;
    std::uint32_t shell;
    std::uint32_t raised;
    std::uint32_t inset;
    std::uint32_t outline;
    std::uint32_t ink;
    std::uint32_t muted;
    std::uint32_t accent;
  };
  const auto color = [](std::uint32_t rgb) { return Color::Rgba32((rgb << 8U) | 0xffU); };
  constexpr std::array dark_palettes{
      // Obsidian Studio (default dark): recessed obsidian frame + floating charcoal sheets + warm terracotta accent
      Tones{0x131418, 0x0b0c0e, 0x1a1c22, 0x22252d, 0x2b2f3a, 0xf2f1ec, 0xaba9a2, 0xe49269},
      // Midnight Atelier
      Tones{0x10131d, 0x090b11, 0x171b28, 0x202536, 0x2a3047, 0xeef0fa, 0xa8b0cc, 0x8da6ff},
      // Forest Studio
      Tones{0x111816, 0x0a100e, 0x18221f, 0x212f2a, 0x2a3b35, 0xeaf2ee, 0xa4bbb0, 0x76dcb1},
      // Sandstone Studio
      Tones{0x191614, 0x110f0d, 0x221e1b, 0x2c2622, 0x3a322c, 0xf3ece6, 0xbeb0a4, 0xebb580},
  };
  constexpr std::array light_palettes{
      // Warm Alabaster (default light): warm stone frame + crisp floating white sheets + terracotta accent
      Tones{0xffffff, 0xefeee9, 0xf7f6f2, 0xebeae4, 0xd9d7cf, 0x17171a, 0x575650, 0xa8431e},
      // Indigo Studio
      Tones{0xffffff, 0xeeedf5, 0xf6f6fb, 0xeae9f4, 0xdad9e8, 0x1b1c2a, 0x4e5168, 0x4338ca},
      // Forest Studio
      Tones{0xffffff, 0xebf1ed, 0xf5f9f6, 0xe5eee8, 0xd3e0d8, 0x17241e, 0x42584d, 0x046c4e},
      // Sandstone Studio
      Tones{0xfffefd, 0xf1ece5, 0xf9f6f1, 0xebe4da, 0xdfd6ca, 0x261e18, 0x5a4c41, 0x9a4408},
  };
  const auto index = static_cast<std::size_t>(palette);
  const bool dark = brightness == ThemeBrightness::Dark;
  const auto tones = (dark ? dark_palettes : light_palettes).at(index);
  auto theme = dark ? MaterialDarkThemeSpec() : MaterialLightThemeSpec();
  theme.typography.body_large = 14.0F;
  theme.typography.body_small = 13.0F;
  auto& colors = theme.colors;
  colors.surface = color(tones.surface);
  colors.background = colors.surface;
  colors.on_surface = color(tones.ink);
  colors.on_surface_variant = color(tones.muted);
  colors.primary = color(tones.accent);
  colors.on_primary = dark ? colors.surface : Color::White();
  colors.surface_container_low = color(tones.shell);
  colors.surface_container = color(tones.raised);
  colors.surface_container_high = color(tones.inset);
  colors.surface_container_highest = PreviewTint(colors.surface_container_high, colors.on_surface, dark ? 0.09F : 0.07F);
  colors.outline = color(tones.outline);
  colors.primary_container = PreviewTint(colors.surface_container, colors.primary, dark ? 0.12F : 0.10F);
  colors.on_primary_container = dark ? PreviewTint(colors.primary, colors.on_surface, 0.28F) : colors.primary;
  colors.secondary = colors.on_surface_variant;
  colors.on_secondary = colors.on_primary;
  colors.secondary_container = colors.surface_container_highest;
  colors.on_secondary_container = colors.on_surface;
  colors.tertiary_container = PreviewTint(colors.surface, PreviewWarning(brightness), dark ? 0.21F : 0.12F);
  colors.on_tertiary_container = PreviewWarning(brightness);
  colors.inverse_surface = color((dark ? light_palettes : dark_palettes).at(index).surface);
  colors.inverse_on_surface = color((dark ? light_palettes : dark_palettes).at(index).ink);
  colors.scrim = Color::Rgb(0, 0, 0, dark ? 0.58F : 0.37F);
  colors.error = dark ? color(0xffb7c0) : color(0xa32840);
  theme.interactions.focus_ring = FocusRing{colors.primary, 1.0F, 2.0F};
  theme.interactions.indication = PreviewRowIndication(theme, 7.0F);
  theme.interactions.indication.focus = IndicationLayer{.border = Border{colors.primary, 1.0F}, .corner_radii = CornerRadii{7.0F}};
  return theme;
}

inline huxerui::View PreviewControlsTheme(huxerui::View content) {
  using namespace huxerui;
  return Scope([content = std::move(content)] {
    const auto& theme = UseTheme();
    const auto& colors = theme.colors;
    ThemeDefinition overrides;
    auto button = PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors);
    button.indication = PreviewRowIndication(theme, 7.0F);
    overrides.Set(std::move(button));
    overrides.Set(PreviewFormFieldStyle(UseEnvironment<TextFieldStyle>(), colors));
    overrides.Set(DividerStyle{PreviewHairline(colors)});
    auto menu = UseEnvironment<MenuStyle>();
    menu.surface.background = colors.surface_container;
    menu.foreground = colors.on_surface;
    menu.icon_tint = colors.on_surface_variant;
    menu.separator_color = PreviewHairline(colors);
    menu.surface.corner_radii = CornerRadii{10.0F};
    menu.minimum_item_height = 34.0F;
    menu.item_indication = PreviewRowIndication(theme, 7.0F);
    overrides.Set(std::move(menu));
    auto tooltip = UseEnvironment<TooltipStyle>();
    tooltip.surface.background = colors.inverse_surface;
    tooltip.text_style.foreground = colors.inverse_on_surface;
    overrides.Set(std::move(tooltip));
    auto scroll = UseEnvironment<ScrollBarStyle>();
    scroll.thumb_color = PreviewTint(colors.surface, colors.on_surface, 0.28F);
    overrides.Set(std::move(scroll));
    auto select = UseEnvironment<SelectStyle>();
    select.background = colors.surface;
    select.foreground = colors.on_surface;
    select.border = Border{colors.outline, 1.0F};
    select.indicator = colors.on_surface_variant;
    select.trigger_padding = EdgeInsets::Symmetric(11.0F, 7.0F);
    select.minimum_height = 36.0F;
    select.minimum_width = 72.0F;
    select.corner_radii = CornerRadii{8.0F};
    select.popup_surface.background = colors.surface_container;
    select.popup_surface.corner_radii = CornerRadii{10.0F};
    select.active_item_background = colors.surface_container_high;
    select.selected_item_background = colors.primary_container;
    select.indication = PreviewRowIndication(theme, 8.0F);
    select.item_indication = PreviewRowIndication(theme, 6.0F);
    select.validation_error = colors.error;
    select.validation_text_style.foreground = colors.error;
    overrides.Set(std::move(select));
    auto checkbox = UseEnvironment<CheckboxStyle>();
    checkbox.size = 18.0F;
    checkbox.minimum_interactive_size = 24.0F;
    checkbox.state_layer_size = 24.0F;
    checkbox.checked_background = colors.primary;
    checkbox.checkmark = colors.on_primary;
    checkbox.unchecked_border = Border{colors.outline, 1.5F};
    checkbox.disabled_checked_background = colors.surface_container_high;
    checkbox.disabled_checkmark = colors.on_surface_variant;
    checkbox.disabled_unchecked_border = Border{PreviewHairline(colors), 1.5F};
    checkbox.corner_radii = CornerRadii{5.0F};
    overrides.Set(std::move(checkbox));
    auto sw = UseEnvironment<SwitchStyle>();
    sw.width = 38.0F;
    sw.height = 22.0F;
    sw.minimum_interactive_height = 24.0F;
    sw.state_layer_size = 24.0F;
    sw.checked_track = colors.primary;
    sw.unchecked_track = colors.surface_container_highest;
    sw.unchecked_track_border = colors.outline;
    sw.checked_track_border = Color::Transparent();
    sw.track_border_width = 1.0F;
    sw.checked_thumb = colors.on_primary;
    sw.unchecked_thumb = colors.on_surface_variant;
    sw.disabled_unchecked_track = colors.surface_container_high;
    sw.disabled_checked_track = colors.surface_container_high;
    sw.disabled_unchecked_track_border = PreviewHairline(colors);
    sw.disabled_checked_track_border = Color::Transparent();
    sw.disabled_unchecked_thumb = colors.on_surface_variant;
    sw.disabled_checked_thumb = colors.on_surface_variant;
    sw.unchecked_thumb_radius = 6.5F;
    sw.checked_thumb_radius = 7.5F;
    sw.corner_radius = 11.0F;
    overrides.Set(std::move(sw));
    auto dialog = UseEnvironment<DialogStyle>();
    dialog.scrim = colors.scrim;
    dialog.surface.background = colors.surface_container;
    dialog.title_style = {Font::System(20.0F).WithWeight(FontWeight::SemiBold), colors.on_surface};
    dialog.message_style = {Font::System(14.0F), colors.on_surface_variant};
    dialog.positive_action_style.foreground = colors.on_primary;
    dialog.negative_action_style.foreground = colors.on_surface;
    dialog.positive_action_background = colors.primary;
    dialog.action_separator_color = colors.outline;
    dialog.action_separator_thickness = 1.0F;
    dialog.minimum_action_height = 34.0F;
    dialog.viewport_margin = 16.0F;
    overrides.Set(std::move(dialog));
    return Theme(std::move(overrides), content);
  });
}

struct PreviewWindowServices {
  std::shared_ptr<huxerui::FilePicker> file_picker;
  std::optional<huxerui::File> temporary_directory;
  std::shared_ptr<const huxerui::DialogHandle> dialogs;
  std::shared_ptr<const huxerui::ToastHandle> toast;

  static PreviewWindowServices Default() { return {}; }
  bool operator==(const PreviewWindowServices&) const = default;
};

std::shared_ptr<huxerui::FilePicker> UseOptionalPreviewFilePicker();
std::shared_ptr<const huxerui::DialogHandle> UseOptionalPreviewDialogs();
huxerui::TextMeasurer* UseOptionalPreviewTextMeasurer(
    huxerui::State<std::shared_ptr<std::shared_ptr<huxerui::TextMeasurer>>> fallback);

} // namespace agentkit_preview
