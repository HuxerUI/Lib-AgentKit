#include "presentation.h"

#include <catch2/catch_test_macros.hpp>
#include <huxerui/agentkit/types.h>
#include <huxerui/archive.h>

#include <filesystem>
#include <iostream>

namespace {
namespace kit = huxerui::agentkit;

void Check(bool condition, const char* message) {
  INFO(message);
  REQUIRE(condition);
}

std::string Part(huxerui::archive::ArchiveReader& deck, std::string_view path) {
  auto result = deck.ReadEntry(path);
  if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
  return {reinterpret_cast<const char*>(result->data()), result->size()};
}

void Verify(const huxerui::File& destination) {
  using namespace agentkit_preview;
  PresentationOutline approved{
      "AgentKit & local execution",
      {{"What changed", {"Approval links the plan to the working copy", "UTF-8 sample: \xe6\xb5\x8b\xe8\xaf\x95"}, SlideLayout::Cover},
       {"Verified <export>", {"Use the edited outline", "Preserve quotes \" and apostrophes '"}, SlideLayout::Flow}}};
  auto outlined = ReadPresentationOutline(WritePresentationOutline(approved));
  Check(outlined.Succeeded() && outlined->slides == approved.slides,
        "approved outline changed during round trip");
  auto written = CreatePptx(outlined.Value(), destination);
  if (!written.Succeeded()) throw std::runtime_error(written.Error().message);
  auto reopened = huxerui::archive::ArchiveReader::Open(destination);
  Check(reopened.Succeeded(), "PPTX ZIP could not be reopened");
  auto& deck = reopened.Value();
  auto presentation = Part(deck, "ppt/presentation.xml");
  auto first = Part(deck, "ppt/slides/slide1.xml");
  auto second = Part(deck, "ppt/slides/slide2.xml");
  auto manifest = Part(deck, "[Content_Types].xml");
  Check(presentation.find("id=\"256\"") != std::string::npos && presentation.find("id=\"257\"") != std::string::npos &&
        presentation.find("id=\"258\"") == std::string::npos, "expected two ordered slides");
  Check(presentation.find("<p:sldSz cx=\"12192000\" cy=\"6858000\"/>") != presentation.npos, "expected widescreen slide dimensions");
  Check(first.find("AgentKit &amp; local execution") != std::string::npos &&
        first.find("UTF-8 sample: \xe6\xb5\x8b\xe8\xaf\x95") != std::string::npos &&
        second.find("Verified &lt;export&gt;") != std::string::npos &&
        second.find("Use the edited outline") != std::string::npos, "PPTX did not contain the approved text");
  Check(manifest.find("/ppt/theme/theme1.xml") != std::string::npos && manifest.find("/ppt/slides/slide2.xml") != std::string::npos,
        "required PresentationML parts were not declared");
  Check(first.find("name=\"Cover accent\"") != first.npos && first.find("<p:fade/>") != first.npos &&
        second.find("prst=\"roundRect\"") != second.npos && second.find("prst=\"rightArrow\"") != second.npos &&
        second.find("<p:timing>") != second.npos && second.find("spid=\"10\"") != second.npos && second.find("spid=\"11\"") != second.npos,
        "the cover, editable diagram and animation were not written");

  auto repeated = CreatePptx(approved, destination);
  Check(!repeated.Succeeded(), "generation unexpectedly overwrote existing PPTX");
  Check(second == Part(deck, "ppt/slides/slide2.xml"), "existing PPTX was modified");

  const auto revised = destination.Parent()->Child("reworked-" + kit::NewCommandId().value + ".pptx");
  const std::vector<PptxTextChange> changes{{2, "Use the edited outline", "Verified <8> cases & one screenshot"}};
  auto preview = ReworkPptxText(destination, {}, changes, {});
  Check(preview.Succeeded() && !revised.Stat().Succeeded(), "preparing the rework should not write a new deck");
  auto conflicting = ReworkPptxText(destination, revised, {{2, "Obsolete result", "Updated result"}}, {});
  Check(!conflicting.Succeeded() && conflicting.Error().code == kit::ErrorCode::Conflict && !revised.Stat().Succeeded(),
        "an outdated conclusion was accepted or created a staged deck");
  auto reworked = ReworkPptxText(destination, revised, changes, {});
  if (!reworked.Succeeded()) throw std::runtime_error(reworked.Error().message);
  auto updated = huxerui::archive::ArchiveReader::Open(revised);
  Check(updated.Succeeded(), "reworked PPTX could not be opened");
  const auto entries = deck.ListEntries();
  Check(entries.Succeeded(), "could not list the source presentation parts");
  for (const auto& entry : entries.Value()) {
    if (entry.path == "ppt/slides/slide2.xml") continue;
    Check(Part(deck, entry.path) == Part(updated.Value(), entry.path), "rework modified an unselected package entry");
  }
  auto revised_slide = Part(updated.Value(), "ppt/slides/slide2.xml");
  Check(revised_slide.find("Verified &lt;8&gt; cases &amp; one screenshot") != revised_slide.npos &&
        revised_slide.find("Use the edited outline") == revised_slide.npos &&
        revised_slide.find("Preserve quotes") != revised_slide.npos && revised_slide.find("<p:timing>") != revised_slide.npos &&
        second == Part(deck, "ppt/slides/slide2.xml"), "rework changed the original deck or kept stale selected text");
  updated = huxerui::archive::ArchiveReader::Open(destination);
  static_cast<void>(revised.Delete());

  approved.slides.front().bullets.front() = std::string(1, '\x01');
  auto invalid = CreatePptx(approved, destination);
  Check(!invalid.Succeeded() && invalid.Error().code == kit::ErrorCode::InvalidArgument,
        "invalid XML control characters were accepted");
}
void VerifyPreviewLayout() {
  using namespace agentkit_preview;
  const PresentationOutline outline{"Preview layout", {
      {"Cover", {"Introduction"}, SlideLayout::Cover},
      {"Cards", {"Transparency", "Collaboration", "Sharing", "Governance"}, SlideLayout::Cards},
      {"Comparison", {"Before", "After"}, SlideLayout::Comparison},
      {"Classic flow", {"Plan", "Build", "Review", "Release"}, SlideLayout::Flow},
      {"List", {"First", "Second", "Third", "Fourth", "Fifth", "Sixth"}, SlideLayout::List},
      {"Relationship", {"Plan", "Build", "Review", "Release"}, SlideLayout::Relationship},
      {"Editorial", {"Thesis", "Evidence", "Result"}, SlideLayout::Editorial},
      {"Photo", {"One", "Two"}, SlideLayout::Image, "embedded-close"},
  }};
  for (std::size_t page = 0; page < outline.slides.size(); ++page) {
    const auto scene = ComposeSlide(outline, page);
    std::vector<SlideRect> text;
    for (const auto& element : scene.elements) {
      const auto& box = element.bounds;
      Check(box.x >= 0 && box.y >= 0 && box.x + box.width <= 1280 && box.y + box.height <= 720,
          "a slide preview element extended past the edge of the canvas");
      if (element.excerpt && *element.excerpt > 0) text.push_back(box);
    }
    Check(text.size() == outline.slides[page].bullets.size(), "the slide preview did not place all body text");
    if (outline.slides[page].layout == SlideLayout::Cards) {
      Check(text[0].y == text[1].y && text[2].y == text[3].y &&
          text[0].y + text[0].height < text[2].y && text[0].x == text[2].x && text[1].x == text[3].x &&
          text[0].x + text[0].width < text[1].x, "the card preview did not keep both rows and columns visible");
    }
  }
  const auto evidence = ComposeSlide(outline, 4, true);
  Check(evidence.screenshot.has_value() && !evidence.image,
      "an implementation screenshot did not have a dedicated region in the slide preview");
}

void VerifyEditableVisuals(const huxerui::File& folder) {
  using namespace agentkit_preview;
  auto user_data = ReadSuppliedChart("Source: https://example.org/report\n| Quarter | Requests |\n| --- | --- |\n| Q1 | -12 |\n| Q2 | 24.5 |\n");
  Check(user_data && user_data->points.size() == 2 && user_data->points[0].second == -12, "sourced chart data was lost");
  Check(!ReadSuppliedChart("Source: https://example.org/report\n| Quarter | Requests |\n| --- | --- |\n| Q1 | -12 |\n| Q1 | 24.5 |\n"),
      "duplicate chart labels were accepted");
  PresentationOutline outline{"Evidence review", {
      {"Requests by quarter", {"A change of 36.5"}, SlideLayout::Chart, std::string(UserChartData)},
      {"Review loop", {"Read", "Explain", "Adjust", "Repeat"}, SlideLayout::Relationship, ""},
      {"Next steps", {"Inspect", "Agree", "Apply"}, SlideLayout::Flow, ""}}, user_data};
  const auto target = folder.Child("agentkit-visual-" + kit::NewCommandId().value + ".pptx");
  struct DeleteFile {
    const huxerui::File& file;
    ~DeleteFile() { static_cast<void>(file.Delete()); }
  } cleanup{target};
  auto missing = outline;
  missing.supplied_data.reset();
  Check(!CreatePptx(missing, target).Succeeded() && !target.Exists(), "an unsourced chart was exported");
  const auto written = CreatePptx(outline, target);
  if (!written.Succeeded()) throw std::runtime_error(written.Error().message);
  auto opened = huxerui::archive::ArchiveReader::Open(target);
  Check(opened.Succeeded(), "editable presentation could not be opened");
  auto& deck = opened.Value();
  const auto xml = Part(deck, "ppt/charts/chart1.xml");
  Check(xml.find("<c:externalData") != xml.npos && xml.find("Data!$B$2:$B$3") != xml.npos &&
      xml.find("<c:v>-12</c:v>") != xml.npos && xml.find("<c:v>24.5</c:v>") != xml.npos,
      "native chart values or workbook references were lost");
  Check(Part(deck, "ppt/embeddings/Chart1.xlsx").starts_with("PK") &&
      Part(deck, "ppt/slides/_rels/slide1.xml.rels").find("https://example.org/report") != xml.npos,
      "the editable workbook or source link was missing");
  Check(Part(deck, "ppt/slides/slide2.xml").find("prst=\"upArrow\"") != xml.npos &&
      Part(deck, "ppt/slides/slide3.xml").find("<p:timing>") != xml.npos, "editable connectors or flow animations were lost");
  auto plan = deck.ReadEntry("ppt/ganwork/plan.json");
  Check(plan.Succeeded(), "preview layout was not packaged with the presentation");
  auto restored = ReadPackedPresentationPlan(plan.Value());
  Check(restored.Succeeded() && restored->slides == outline.slides && restored->supplied_data == user_data,
      "the staged preview lost a layout or source");
  const std::vector<PptxTextChange> changed{{2, "Repeat", "Review again"}};
  Check(ReworkPptxText(target, {}, changed, {}).Succeeded(), "a native diagram text selection could not be reworked");
  Check(!ReworkPptxText(target, {}, {{1, "Requests by quarter", "Overwrite title"}}, {}).Succeeded(),
      "a conclusion edit could overwrite the slide title");
  const auto revised = folder.Child("agentkit-visual-reworked-" + kit::NewCommandId().value + ".pptx");
  DeleteFile revised_cleanup{revised};
  Check(ReworkPptxText(target, revised, changed, {}).Succeeded(), "a diagram rework did not create a new version");
  auto updated = huxerui::archive::ArchiveReader::Open(revised);
  Check(updated.Succeeded(), "could not open the reworked visual presentation");
  auto metadata = updated->ReadEntry("ppt/ganwork/plan.json");
  Check(metadata.Succeeded(), "could not read the reworked slide plan");
  auto after = ReadPackedPresentationPlan(metadata.Value());
  Check(after.Succeeded() && after->slides[1].bullets.back() == "Review again" &&
      Part(updated.Value(), "ppt/slides/slide2.xml").find(">Repeat</a:t>") == std::string::npos,
      "the reworked presentation kept obsolete text in the slide or packaged plan");
}

void VerifyThemesAndNewLayouts(const huxerui::File& folder) {
  using namespace agentkit_preview;
  // Verify open-source dataset is NOT injected for unrelated topics
  const auto generic_data = DescribePresentationData(std::nullopt, "Q3 product launch roadmap");
  Check(generic_data.find("github-octoverse-2025") == std::string::npos,
      "open-source dataset was injected for an unrelated topic");
  const auto oss_data = DescribePresentationData(std::nullopt, "GitHub open-source ecosystem trends");
  Check(oss_data.find("github-octoverse-2025") != std::string::npos,
      "open-source dataset was not offered when explicitly requested");

  // Verify all 6 themes and all 12 layouts stay within canvas bounds
  const PresentationTheme themes[] = {
      PresentationTheme::Midnight, PresentationTheme::Cobalt, PresentationTheme::Editorial,
      PresentationTheme::Emerald, PresentationTheme::Sunset, PresentationTheme::Slate,
  };
  for (const auto theme : themes) {
    PresentationOutline deck{
        "Quarterly strategy",
        {{"Opening headline", {"Focus on execution", "Clear ownership"}, SlideLayout::Cover},
         {"Part 1: Growth", {"Expanding enterprise adoption"}, SlideLayout::Section},
         {"Key quarterly results", {"98% | Uptime", "3.2x | Faster release", "$4.8M | Net ARR"}, SlideLayout::Metrics},
         {"2026 delivery roadmap", {"Q1 | Architecture", "Q2 | Beta launch", "Q3 | Enterprise GA", "Q4 | Global scale"}, SlideLayout::Timeline},
         {"Strategic pillars", {"Reliability", "Velocity", "Security", "Ecosystem"}, SlideLayout::Cards},
         {"Before vs after", {"Manual QA", "Automated gates"}, SlideLayout::Comparison},
         {"Delivery flow", {"Design", "Build", "Verify", "Ship"}, SlideLayout::Flow},
         {"Feedback loop", {"Measure", "Analyze", "Improve", "Repeat"}, SlideLayout::Relationship},
         {"Executive takeaway", {"Commit to quality gates", "Review weekly metrics"}, SlideLayout::Editorial},
         {"Action items", {"Finalize owners", "Lock milestones", "Share report"}, SlideLayout::List}},
        std::nullopt,
        theme,
    };
    const auto round_trip = ReadPresentationOutline(WritePresentationOutline(deck));
    Check(round_trip.Succeeded() && round_trip->theme == theme && round_trip->slides == deck.slides,
        "themed outline did not round-trip cleanly");
    for (std::size_t page = 0; page < deck.slides.size(); ++page) {
      const auto scene = ComposeSlide(deck, page);
      std::size_t bullet_count = 0;
      for (const auto& element : scene.elements) {
        const auto& box = element.bounds;
        Check(box.x >= 0 && box.y >= 0 && box.x + box.width <= 1280 && box.y + box.height <= 720,
            "a themed slide element extended past the canvas bounds");
        if (element.excerpt && *element.excerpt > 0) ++bullet_count;
      }
      Check(bullet_count == deck.slides[page].bullets.size(),
          "themed slide preview dropped or duplicated a bullet excerpt");
    }
  }

  // Verify PPTX packaging of theme palette, new layouts, plan.json round-trip, and rework
  PresentationOutline midnight_deck{
      "Launch keynote",
      {{"Launch keynote", {"Built for teams"}, SlideLayout::Cover},
       {"Chapter 1", {"Core performance"}, SlideLayout::Section},
       {"Performance gains", {"99.9% | Reliability", "2.4x | Throughput", "-40% | Latency"}, SlideLayout::Metrics},
       {"Rollout timeline", {"Q1 | Pilot", "Q2 | Beta", "Q3 | GA"}, SlideLayout::Timeline}},
      std::nullopt,
      PresentationTheme::Midnight,
  };
  const auto target = folder.Child("agentkit-themed-" + kit::NewCommandId().value + ".pptx");
  struct DeleteFile {
    const huxerui::File& file;
    ~DeleteFile() { static_cast<void>(file.Delete()); }
  } cleanup{target};
  auto created = CreatePptx(midnight_deck, target);
  if (!created.Succeeded()) throw std::runtime_error(created.Error().message);
  auto opened = huxerui::archive::ArchiveReader::Open(target);
  Check(opened.Succeeded(), "themed PPTX could not be opened");
  auto& zip = opened.Value();
  const auto theme_xml = Part(zip, "ppt/theme/theme1.xml");
  Check(theme_xml.find("38BDF8") != std::string::npos, "Midnight theme accent was not written into theme1.xml");
  const auto timeline_xml = Part(zip, "ppt/slides/slide4.xml");
  Check(timeline_xml.find("<p:timing>") != std::string::npos, "Timeline slide did not include step animation");
  auto plan = zip.ReadEntry("ppt/ganwork/plan.json");
  Check(plan.Succeeded(), "themed deck plan.json was not packaged");
  auto restored = ReadPackedPresentationPlan(plan.Value());
  Check(restored.Succeeded() && restored->theme == PresentationTheme::Midnight &&
      restored->slides == midnight_deck.slides,
      "packaged plan.json lost theme or new layouts");
  const auto reworked = folder.Child("agentkit-themed-reworked-" + kit::NewCommandId().value + ".pptx");
  DeleteFile reworked_cleanup{reworked};
  Check(ReworkPptxText(target, reworked, {{3, "99.9% | Reliability", "99.99% | Reliability"}}, {}).Succeeded(),
      "rework failed on a themed Metrics slide");

  // Verify freeform Agent-authored custom palette + WCAG contrast guardrail + PPTX round-trip
  PresentationOutline bespoke{
      "Cyber launch",
      {{"Cyber launch", {"Custom Agent palette"}, SlideLayout::Cover},
       {"Chapter 1", {"Bespoke identity"}, SlideLayout::Section},
       {"Adoption", {"4.5x | Growth", "99.4% | Retention"}, SlideLayout::Metrics}},
      std::nullopt,
      std::nullopt,
      BuildCustomPalette("Neon Ink", 0x120D26, 0x1D163B, 0x1A1330 /* low-contrast on purpose */,
          0xEC4899, 0x22D3EE, 0x090617, CoverStyle::Split),
  };
  Check(bespoke.custom_palette->ink == 0xF8FAFC, "low-contrast custom ink was not auto-corrected for readability");
  const auto bespoke_rt = ReadPresentationOutline(WritePresentationOutline(bespoke));
  Check(bespoke_rt.Succeeded() && bespoke_rt->custom_palette == bespoke.custom_palette,
      "custom Agent palette did not round-trip cleanly");
  const auto bespoke_file = folder.Child("agentkit-bespoke-" + kit::NewCommandId().value + ".pptx");
  DeleteFile bespoke_cleanup{bespoke_file};
  Check(CreatePptx(bespoke, bespoke_file).Succeeded(), "bespoke palette PPTX creation failed");
  auto bespoke_zip = huxerui::archive::ArchiveReader::Open(bespoke_file);
  Check(bespoke_zip.Succeeded(), "bespoke PPTX could not be opened");
  Check(Part(bespoke_zip.Value(), "ppt/theme/theme1.xml").find("EC4899") != std::string::npos,
      "custom Agent accent color was not written to theme1.xml");
  auto bespoke_plan = bespoke_zip->ReadEntry("ppt/ganwork/plan.json");
  Check(bespoke_plan.Succeeded(), "bespoke plan.json was not packaged");
  auto bespoke_restored = ReadPackedPresentationPlan(bespoke_plan.Value());
  Check(bespoke_restored.Succeeded() && bespoke_restored->custom_palette == bespoke.custom_palette,
      "bespoke custom palette was lost in plan.json");

  // Verify full-scenario deck: native table, 4 chart types (line/pie/horizontal_bar), quote, code, serif/mono fonts
  PresentationOutline full_deck{
      "Full-scenario showcase",
      {{"Executive opening", {"Unified strategy across product and tech"}, SlideLayout::Cover},
       {"Plan comparison", {"Pro unlocks SSO and dedicated SLA"}, SlideLayout::Table, "",
           SlideTable{{"Tier", "Price", "Support"}, {{"Starter", "$29", "Email"}, {"Pro", "$99", "24/7 SLA"}}}},
       {"Quarterly revenue trend", {"Steady quarter-over-quarter acceleration"}, SlideLayout::Chart, "",
           std::nullopt, PresentationChart{"USD M", "Internal FY26", "", {{"Q1", 1.4}, {"Q2", 2.1}, {"Q3", 3.2}, {"Q4", 4.6}}, SlideChartKind::Line}},
       {"Market segment share", {"Enterprise leads revenue mix"}, SlideLayout::Chart, "",
           std::nullopt, PresentationChart{"Share %", "FY26 Mix", "", {{"Enterprise", 52}, {"Mid-market", 31}, {"SMB", 17}}, SlideChartKind::Pie}},
       {"Regional benchmark", {"APAC shows fastest growth"}, SlideLayout::Chart, "",
           std::nullopt, PresentationChart{"Growth %", "FY26 YoY", "", {{"APAC", 64}, {"EMEA", 41}, {"NA", 35}}, SlideChartKind::HorizontalBar}},
       {"Leadership perspective", {"Design is not just what it looks like -- it is how it works.", "-- Product Team"}, SlideLayout::Quote},
       {"Core pipeline architecture", {"Ingestion | Zero-copy stream parser", "Storage | Transactional WAL"}, SlideLayout::Code,
           "Client -> Gateway -> Queue\n  |-> Worker Pool\n  |-> SQLite WAL"}},
      std::nullopt,
      std::nullopt,
      BuildCustomPalette("Executive Serif", 0xFAF8F5, 0xF0ECE4, 0x1C1917, 0xB45309, 0x0F766E, 0x1C1917,
          CoverStyle::Editorial, DeckFontStyle::Serif),
  };
  const auto full_rt = ReadPresentationOutline(WritePresentationOutline(full_deck));
  Check(full_rt.Succeeded() && full_rt->custom_palette == full_deck.custom_palette &&
      full_rt->slides == full_deck.slides, "full-scenario outline did not round-trip cleanly");
  for (std::size_t page = 0; page < full_deck.slides.size(); ++page) {
    const auto scene = ComposeSlide(full_deck, page);
    for (const auto& element : scene.elements) {
      const auto& box = element.bounds;
      Check(box.x >= 0 && box.y >= 0 && box.x + box.width <= 1280 && box.y + box.height <= 720,
          "full-scenario slide element exceeded canvas bounds");
    }
  }
  const auto full_file = folder.Child("agentkit-fullscenario-" + kit::NewCommandId().value + ".pptx");
  DeleteFile full_cleanup{full_file};
  auto full_created = CreatePptx(full_deck, full_file);
  if (!full_created.Succeeded()) throw std::runtime_error(full_created.Error().message);
  auto full_zip = huxerui::archive::ArchiveReader::Open(full_file);
  Check(full_zip.Succeeded(), "full-scenario PPTX could not be opened");
  Check(Part(full_zip.Value(), "ppt/theme/theme1.xml").find("Georgia") != std::string::npos,
      "Serif font Georgia was not written to theme1.xml");
  Check(Part(full_zip.Value(), "ppt/slides/slide2.xml").find("<a:tbl>") != std::string::npos,
      "Native PowerPoint table <a:tbl> was not written");
  Check(Part(full_zip.Value(), "ppt/charts/chart3.xml").find("<c:lineChart>") != std::string::npos,
      "Line chart XML was not written");
  Check(Part(full_zip.Value(), "ppt/charts/chart4.xml").find("<c:doughnutChart>") != std::string::npos,
      "Pie/doughnut chart XML was not written");
  Check(Part(full_zip.Value(), "ppt/charts/chart5.xml").find("<c:barDir val=\"bar\"/>") != std::string::npos,
      "Horizontal bar chart XML was not written");
  Check(Part(full_zip.Value(), "ppt/slides/slide7.xml").find("Consolas") != std::string::npos,
      "Code slide monospace font was not written");
}

} // namespace

TEST_CASE("PPTX outline round-trip, parts, rework, and no-overwrite", "[presentation][pptx]") {
  const auto path = std::filesystem::temp_directory_path() / ("agentkit-pptx-" + kit::NewCommandId().value + ".pptx");
  const huxerui::File file(path.u8string());
  Verify(file);
  static_cast<void>(file.Delete());
}

TEST_CASE("PPTX editable visual diagrams, charts, and shapes", "[presentation][visuals]") {
  const auto dir = std::filesystem::temp_directory_path();
  VerifyEditableVisuals(huxerui::File(dir.u8string()));
}

TEST_CASE("Presentation slide composition and preview layout", "[presentation][layout]") {
  VerifyPreviewLayout();
}

TEST_CASE("Presentation themes, native tables, charts, and code slides", "[presentation][themes]") {
  const auto dir = std::filesystem::temp_directory_path();
  VerifyThemesAndNewLayouts(huxerui::File(dir.u8string()));
}
