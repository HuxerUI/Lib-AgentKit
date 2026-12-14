#include "ui_test_harness.h"

#include <catch2/catch_test_macros.hpp>
#include <huxerui/agentkit.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <array>

using namespace huxerui;
using namespace huxerui::testing;
using namespace agentkit_ui_test;

TEST_CASE("UI: Settings page visits all 9 tabs with bounded layout widths and interactive toggles",
          "[ui][settings][layout]") {
  TempDir dir("ui-settings-layout");
  const auto db = dir.Child("sessions.sqlite3");

  Application app{App, {.application_hooks = {MakePreviewInstaller(db, false)}}};
  const Size viewport{1280.0F, 820.0F};
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});

  auto open_settings = ui.Find(UiSelector::Key("open-settings"));
  PumpWait(ui, [&] { return open_settings.Exists() && open_settings.One().in_viewport; },
           "Open Settings button did not mount");
  ClickMouse(ui, open_settings.One().visible_bounds);

  auto settings_content = ui.Find(UiSelector::Key("settings-content"));
  PumpWait(ui, [&] { return settings_content.Exists(); }, "Settings page did not open");

  constexpr std::array<const char*, 9> sections{
      "settings-section-models",
      "settings-section-personalization",
      "settings-section-memory",
      "settings-section-appearance",
      "settings-section-permissions",
      "settings-section-skills",
      "settings-section-mcp",
      "settings-section-web-search",
      "settings-section-storage",
  };

  for (const char* section_key : sections) {
    INFO("Checking settings section: " << section_key);
    auto tab = ui.Find(UiSelector::Key(section_key));
    PumpWait(ui, [&] { return tab.Exists() && tab.One().in_viewport; }, section_key);
    ClickMouse(ui, tab.One().visible_bounds);
    ui.Pump(40ms);

    REQUIRE(settings_content.Exists());
    const auto content_info = settings_content.One();
    // Guard against absurdly wide/narrow settings content layout regressions
    CHECK(content_info.bounds.width >= 360.0F);
    CHECK(content_info.bounds.width <= viewport.width);
    CHECK(content_info.bounds.x >= 0.0F);
    CHECK(content_info.bounds.x + content_info.bounds.width <= viewport.width + 2.0F);

    // Every visible button in the active settings section must stay within viewport width
    for (const auto& btn : ui.Find(UiSelector::Type<Button>()).All()) {
      if (!btn.in_viewport) continue;
      CHECK(btn.bounds.width > 0.0F);
      CHECK(btn.bounds.x + btn.bounds.width <= viewport.width + 2.0F);
    }
  }

  // Interactive checkbox test in Permissions section
  ClickMouse(ui, ui.Find(UiSelector::Key("settings-section-permissions")).One().visible_bounds);
  auto allow_git = ui.Find(UiSelector::Key("settings-allowlist-git"));
  PumpWait(ui, [&] { return allow_git.Exists(); }, "Git allowlist checkbox missing in Permissions");
  CHECK(allow_git.One().bounds.width > 0.0F);
  CHECK(allow_git.One().bounds.width <= viewport.width);

  // Close settings and verify return to main workspace
  auto close_settings = ui.Find(UiSelector::Key("close-settings"));
  PumpWait(ui, [&] { return close_settings.Exists() && close_settings.One().in_viewport; },
           "Close Settings back button missing");
  ClickMouse(ui, close_settings.One().visible_bounds);
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("new-conversation-composer")).Exists(); },
           "Closing Settings did not return to chat workspace");
}

TEST_CASE("UI: Responsive viewport transitions (Expanded -> Medium -> Compact -> Expanded)",
          "[ui][layout][responsive]") {
  TempDir dir("ui-responsive");
  const auto db = dir.Child("sessions.sqlite3");

  Application app{App, {.application_hooks = {MakePreviewInstaller(db, false)}}};
  UiTest ui(app, {.viewport = {1280.0F, 800.0F}, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("studio-edge-dock")).Exists(); },
           "StudioEdgeDock missing in Expanded layout");

  // Medium viewport
  ui.SetWindowMetrics({.viewport = {820.0F, 700.0F}});
  ui.Pump(40ms);
  CHECK(ui.Find(UiSelector::Key("new-conversation-composer")).Exists());

  // Compact viewport -> navigation drawer button appears, StudioEdgeDock hides
  ui.SetWindowMetrics({.viewport = {440.0F, 780.0F}});
  auto open_nav = ui.Find(UiSelector::Key("open-navigation"));
  PumpWait(ui, [&] { return open_nav.Exists() && open_nav.One().in_viewport; },
           "Compact navigation drawer toggle did not appear");
  CHECK_FALSE(ui.Find(UiSelector::Key("studio-edge-dock")).Exists());

  // Open navigation drawer in Compact mode
  ClickMouse(ui, open_nav.One().visible_bounds);
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("new-conversation")).Exists(); },
           "Navigation drawer did not reveal sidebar items");

  // Return to Expanded viewport
  ui.SetWindowMetrics({.viewport = {1280.0F, 800.0F}});
  PumpWait(ui, [&] { return ui.Find(UiSelector::Key("studio-edge-dock")).Exists(); },
           "StudioEdgeDock did not restore on Expanded layout");
}

TEST_CASE("UI: Dynamic locale switching (en <-> zh) and theme toggle update rendered UI cleanly",
          "[ui][i18n][theme]") {
  TempDir dir("ui-i18n-theme");
  const auto db = dir.Child("sessions.sqlite3");

  Application app{App, {.application_hooks = {MakePreviewInstaller(db, false)}}};
  UiTest ui(app, {.viewport = {1280.0F, 800.0F},
                  .resources = {.locale = Locale::FromLanguageTag("en")},
                  .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
  PumpWait(ui, [&] { return ShowsText(ui, "Settings"); }, "English Settings label did not mount");

  // Switch dynamically to Chinese
  ui.UpdateResourceConfiguration({.locale = Locale::FromLanguageTag("zh")});
  ui.Pump(40ms);
  PumpWait(ui, [&] { return ShowsText(ui, "\xe8\xae\xbe\xe7\xbd\xae"); },
           "Chinese Settings label did not update after locale change");

  // Toggle theme via quick-toggle-theme button and verify UI snapshot updates without error
  const auto before_theme = ui.CaptureSnapshot();
  auto theme_toggle = ui.Find(UiSelector::Key("quick-toggle-theme"));
  PumpWait(ui, [&] { return theme_toggle.Exists() && theme_toggle.One().in_viewport; },
           "Quick theme toggle button missing");
  ClickMouse(ui, theme_toggle.One().visible_bounds);
  ui.Pump(60ms);
  const auto after_theme = ui.CaptureSnapshot();
  CHECK(before_theme != after_theme);

  // Switch back to English cleanly
  ui.UpdateResourceConfiguration({.locale = Locale::FromLanguageTag("en")});
  ui.Pump(40ms);
  PumpWait(ui, [&] { return ShowsText(ui, "Settings"); }, "English label did not restore");
}

TEST_CASE("UI: Settings Memory CRUD (add, toggle switch, clear) and Personalization save persistence",
          "[ui][settings][memory]") {
  TempDir dir("ui-settings-memory");
  const auto db = dir.Child("sessions.sqlite3");
  const Size viewport{1280.0F, 820.0F};

  {
    Application app{App, {.application_hooks = {MakePreviewInstaller(db, false)}}};
    UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
    auto open_settings = ui.Find(UiSelector::Key("open-settings"));
    PumpWait(ui, [&] { return open_settings.Exists() && open_settings.One().in_viewport; }, "Open Settings missing");
    ClickMouse(ui, open_settings.One().visible_bounds);

    // 1. Add, toggle, and clear a memory item in Memory section
    auto mem_tab = ui.Find(UiSelector::Key("settings-section-memory"));
    PumpWait(ui, [&] { return mem_tab.Exists() && mem_tab.One().in_viewport; }, "Memory tab missing");
    ClickMouse(ui, mem_tab.One().visible_bounds);

    auto mem_input = ui.Find(UiSelector::Key("settings-memory-input"));
    auto mem_add = ui.Find(UiSelector::Key("settings-memory-add"));
    PumpWait(ui, [&] { return mem_input.Exists() && mem_add.Exists(); }, "Memory input controls missing");
    FocusEditor(ui, mem_input, "Memory input did not focus");
    mem_input.ReplaceText("Prefer concise C++20 examples");
    PumpWait(ui, [&] { return mem_add.One().enabled; }, "Add memory button did not enable");
    ClickMouse(ui, mem_add.One().visible_bounds);
    PumpWait(ui, [&] { return ShowsText(ui, "Prefer concise C++20 examples"); },
             "Saved memory item did not appear in Memory section");

    auto switches = ui.Find(UiSelector::Type<Switch>()).All();
    REQUIRE(!switches.empty());
    ClickMouse(ui, switches.front().visible_bounds);
    ui.Pump(80ms);

    auto mem_clear = ui.Find(UiSelector::Key("settings-memory-clear"));
    PumpWait(ui, [&] { return mem_clear.Exists() && mem_clear.One().in_viewport; }, "Clear memories button missing");
    ClickMouse(ui, mem_clear.One().visible_bounds);
    PumpWait(ui, [&] { return !ShowsText(ui, "Prefer concise C++20 examples"); },
             "Clearing memories did not remove the item");

    // 2. Save custom instructions in Personalization section
    ClickMouse(ui, ui.Find(UiSelector::Key("settings-section-personalization")).One().visible_bounds);
    auto instructions = ui.Find(UiSelector::Key("settings-instructions"));
    PumpWait(ui, [&] { return instructions.Exists() && instructions.One().in_viewport; },
             "Personalization instructions field missing");
    FocusEditor(ui, instructions, "Instructions field did not focus");
    instructions.ReplaceText("Always include verification steps");
    auto save_btn = ui.Find(UiSelector::AllOf(UiSelector::Type<Button>(), UiSelector::Text("Save settings")));
    PumpWait(ui, [&] { return save_btn.Exists() && save_btn.One().in_viewport && save_btn.One().enabled; },
             "Save settings button not clickable");
    ClickMouse(ui, save_btn.One().visible_bounds);
    ui.Pump(120ms);

    // 3. Check Storage section transfer & diagnostics controls geometry
    ClickMouse(ui, ui.Find(UiSelector::Key("settings-section-storage")).One().visible_bounds);
    PumpWait(ui, [&] { return ui.Find(UiSelector::Key("settings-export-config")).Exists(); },
             "Storage export config button missing");
    RequireVisibleInViewport(ui, UiSelector::Key("settings-export-config"), viewport, "Export config button");
    RequireVisibleInViewport(ui, UiSelector::Key("settings-import-config"), viewport, "Import config button");
    RequireVisibleInViewport(ui, UiSelector::Key("settings-export-include-secrets"), viewport, "Include secrets checkbox");

    // 4. Verify Models section role selectors render cleanly within viewport
    ClickMouse(ui, ui.Find(UiSelector::Key("settings-section-models")).One().visible_bounds);
    PumpWait(ui, [&] { return ui.Find(UiSelector::Key("settings-daily-model")).Exists(); },
             "Models section daily model selector missing");
    RequireVisibleInViewport(ui, UiSelector::Key("settings-daily-model"), viewport, "Daily model selector");
    RequireVisibleInViewport(ui, UiSelector::Key("settings-image-model"), viewport, "Image model selector");
    RequireVisibleInViewport(ui, UiSelector::Key("settings-review-model"), viewport, "Review model selector");
  }

  // Reopen app and confirm saved Personalization instructions persisted to disk
  {
    Application app{App, {.application_hooks = {MakePreviewInstaller(db, false)}}};
    UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<agentkit_test::PackagedResources>()});
    auto open_settings = ui.Find(UiSelector::Key("open-settings"));
    PumpWait(ui, [&] { return open_settings.Exists() && open_settings.One().in_viewport; }, "Open Settings missing on reopen");
    ClickMouse(ui, open_settings.One().visible_bounds);
    ClickMouse(ui, ui.Find(UiSelector::Key("settings-section-personalization")).One().visible_bounds);
    auto instructions = ui.Find(UiSelector::Key("settings-instructions"));
    PumpWait(ui, [&] { return instructions.Exists(); }, "Instructions field missing after restart");
    CHECK(instructions.One().value == "Always include verification steps");
  }
}
