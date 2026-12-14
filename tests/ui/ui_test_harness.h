#pragma once

#include <catch2/catch_test_macros.hpp>
#include <huxerui/agentkit.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include "../test_resources.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

huxerui::View App();
std::size_t PreviewShellCompositionCountForTest();
huxerui::ApplicationHook MakePreviewInstaller(std::optional<huxerui::File> database, bool read_model_configuration);
using ConfiguredPreviewDriver = std::function<huxerui::Task<void>(
    huxerui::agentkit::AgentResult<std::shared_ptr<huxerui::agentkit::AgentRuntime>>,
    std::optional<huxerui::agentkit::WorkspaceId>, huxerui::agentkit::ProjectId)>;
using PreviewStoreAdapter = std::function<std::shared_ptr<huxerui::agentkit::SessionStore>(
    std::shared_ptr<huxerui::agentkit::SessionStore>)>;
huxerui::ApplicationHook MakeRunSettingsTestInstaller(
    huxerui::File database, huxerui::File workspace,
    std::vector<huxerui::agentkit::ModelRegistration> models,
    ConfiguredPreviewDriver drive, bool review_user_comparisons = false,
    PreviewStoreAdapter adapt_store = {});

namespace agentkit_ui_test {

using namespace std::chrono_literals;

struct TempDir {
  std::filesystem::path path;

  explicit TempDir(std::string_view prefix)
      : path(std::filesystem::temp_directory_path() /
             (std::string(prefix) + "-" + huxerui::agentkit::NewCommandId().value)) {
    std::filesystem::create_directories(path);
  }

  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  huxerui::File Child(std::string_view name) const {
    return huxerui::File((path / std::filesystem::u8path(name)).u8string());
  }

  huxerui::File AsFile() const { return huxerui::File(path.u8string()); }
};

inline std::string DumpVisibleTexts(const huxerui::testing::UiTest& ui) {
  std::string out;
  for (const auto& node : ui.Find(huxerui::testing::UiSelector::Type<huxerui::Text>()).All()) {
    if (!node.text || node.text->empty()) continue;
    if (!out.empty()) out += " | ";
    out += *node.text;
    if (out.size() > 600) { out += "..."; break; }
  }
  return out;
}

inline void PumpWait(huxerui::testing::UiTest& ui, const std::function<bool()>& condition,
                     const char* description, std::chrono::milliseconds wall_timeout = 8000ms) {
  const auto deadline = std::chrono::steady_clock::now() + wall_timeout;
  while (!condition() && std::chrono::steady_clock::now() < deadline) {
    ui.Pump(20ms);
    std::this_thread::sleep_for(5ms);
  }
  if (!condition()) {
    INFO(description);
    INFO("Visible texts: " << DumpVisibleTexts(ui));
    REQUIRE(condition());
  }
}

inline void ClickMouse(huxerui::testing::UiTest& ui, const huxerui::Rect& rect) {
  const huxerui::Point center{rect.x + rect.width * 0.5F, rect.y + rect.height * 0.5F};
  ui.TapAt(center, {.device_kind = huxerui::PointerDeviceKind::Mouse, .pointer_id = 1});
}

inline void FocusEditor(huxerui::testing::UiTest& ui, const huxerui::testing::UiNodeQuery& editor,
                        const char* failure_message = "Editor did not receive focus") {
  PumpWait(ui, [&] { return editor.Exists() && editor.One().in_viewport; }, failure_message);
  ClickMouse(ui, editor.One().visible_bounds);
  PumpWait(ui, [&] { return editor.Exists() && editor.One().focused; }, failure_message);
}

inline void WaitSendEnabled(huxerui::testing::UiTest& ui,
                            const char* message = "Send button did not become enabled") {
  auto send = ui.Find(huxerui::testing::UiSelector::Key("chat-send/Send"));
  PumpWait(ui, [&] { return send.Exists() && send.One().enabled; }, message);
}

inline void SelectMessageRange(huxerui::testing::UiTest& ui, const huxerui::testing::UiNodeQuery& message,
                               std::size_t start_chars, std::size_t length_chars) {
  PumpWait(ui, [&] { return message.Exists() && message.One().in_viewport; }, "Selectable message text not visible");
  const auto bounds = message.One().visible_bounds;
  ui.TapAt({bounds.x + 1.0F, bounds.y + std::min(bounds.height * 0.5F, 8.0F)},
           {.device_kind = huxerui::PointerDeviceKind::Mouse, .pointer_id = 1});
  ui.PressKey(huxerui::Key::Home);
  for (std::size_t i = 0; i < start_chars; ++i) ui.PressKey(huxerui::Key::ArrowRight);
  for (std::size_t i = 0; i < length_chars; ++i) ui.PressKey(huxerui::Key::ArrowRight, {.shift = true});
}

inline bool ShowsText(const huxerui::testing::UiTest& ui, std::string_view needle) {
  const auto nodes = ui.Find(huxerui::testing::UiSelector::Type<huxerui::Text>()).All();
  for (const auto& node : nodes) {
    if (node.text && node.text->find(needle) != std::string::npos) return true;
  }
  return false;
}

inline void RequireVisibleInViewport(const huxerui::testing::UiTest& ui,
                                     const huxerui::testing::UiSelector& selector,
                                     huxerui::Size viewport, const char* label) {
  const auto query = ui.Find(selector);
  INFO(label);
  REQUIRE(query.Exists());
  const auto info = query.One();
  CHECK(info.participates_in_layout);
  CHECK(info.in_viewport);
  CHECK(info.bounds.width > 0.0F);
  CHECK(info.bounds.height > 0.0F);
  CHECK(info.bounds.x >= -1.0F);
  CHECK(info.bounds.y >= -1.0F);
  CHECK(info.bounds.x + info.bounds.width <= viewport.width + 2.0F);
  CHECK(info.bounds.y + info.bounds.height <= viewport.height + 2.0F);
}

struct ScriptedTurn {
  std::vector<huxerui::agentkit::ModelEvent> events;
  std::optional<huxerui::agentkit::AgentError> start_error;
  std::shared_ptr<std::atomic<bool>> hold_gate;
};

class ScriptedStream final : public huxerui::agentkit::ModelTurnStream {
public:
  ScriptedStream(std::vector<huxerui::agentkit::ModelEvent> events,
                 std::shared_ptr<std::atomic<bool>> hold_gate)
      : events_(std::move(events)), hold_gate_(std::move(hold_gate)) {}

  huxerui::agentkit::Async<std::optional<huxerui::agentkit::ModelEvent>> ReadAsync() override {
    using Result = huxerui::agentkit::AgentResult<std::optional<huxerui::agentkit::ModelEvent>>;
    if (stopped_) co_return Result::Success(std::nullopt);
    if (next_ == 1 && hold_gate_) {
      while (hold_gate_->load() && !stopped_) co_await huxerui::Delay(10ms);
      if (stopped_) co_return Result::Success(std::nullopt);
    }
    co_await huxerui::Delay(5ms);
    if (stopped_ || next_ >= events_.size()) co_return Result::Success(std::nullopt);
    co_return Result::Success(std::move(events_[next_++]));
  }

  huxerui::agentkit::Async<huxerui::agentkit::ModelStopOutcome> StopAsync() override {
    stopped_ = true;
    co_return huxerui::agentkit::AgentResult<huxerui::agentkit::ModelStopOutcome>::Success(
        huxerui::agentkit::ModelStopOutcome::LocalStopped);
  }

private:
  std::vector<huxerui::agentkit::ModelEvent> events_;
  std::shared_ptr<std::atomic<bool>> hold_gate_;
  std::size_t next_ = 0;
  std::atomic<bool> stopped_{false};
};

class ScriptedModelProvider final : public huxerui::agentkit::ModelProvider {
public:
  using Handler = std::function<ScriptedTurn(const huxerui::agentkit::ModelTurnRequest&, std::size_t)>;

  explicit ScriptedModelProvider(Handler handler) : handler_(std::move(handler)) {}

  huxerui::agentkit::ModelCapabilities Capabilities() const override {
    return {.text_stream = true, .tool_calls = true, .structured_output = true, .image_input = true};
  }

  huxerui::agentkit::Async<std::unique_ptr<huxerui::agentkit::ModelTurnStream>> StartTurnAsync(
      huxerui::agentkit::ModelTurnRequest request) override {
    using Result = huxerui::agentkit::AgentResult<std::unique_ptr<huxerui::agentkit::ModelTurnStream>>;
    if (request.output_schema) {
      huxerui::agentkit::JsonValue route{
          huxerui::agentkit::JsonValue::Object{{"route", huxerui::agentkit::JsonValue{std::string("answer")}}}};
      co_return Result::Success(std::make_unique<ScriptedStream>(
          std::vector<huxerui::agentkit::ModelEvent>{
              huxerui::agentkit::ModelStructuredOutput{std::move(route)},
              huxerui::agentkit::ModelFinished{huxerui::agentkit::ModelFinishReason::Completed},
          },
          nullptr));
    }
    const auto call_index = calls_.fetch_add(1);
    auto turn = handler_(request, call_index);
    if (turn.start_error) co_return Result::Failure(*turn.start_error);
    co_return Result::Success(std::make_unique<ScriptedStream>(std::move(turn.events), std::move(turn.hold_gate)));
  }

  std::size_t CallCount() const { return calls_.load(); }

private:
  Handler handler_;
  std::atomic<std::size_t> calls_{0};
};

inline bool UserPromptsContain(const huxerui::agentkit::ModelTurnRequest& request, std::string_view needle) {
  for (const auto& item : request.items) {
    if (const auto* content = std::get_if<huxerui::agentkit::ModelContent>(&item);
        content && content->role == huxerui::agentkit::ModelContent::Role::User) {
      if (const auto* text = std::get_if<std::string>(&content->body); text && text->find(needle) != std::string::npos) {
        return true;
      }
    }
  }
  return false;
}

inline std::string FirstUserPrompt(const huxerui::agentkit::ModelTurnRequest& request) {
  for (const auto& item : request.items) {
    if (const auto* content = std::get_if<huxerui::agentkit::ModelContent>(&item);
        content && content->role == huxerui::agentkit::ModelContent::Role::User) {
      if (const auto* text = std::get_if<std::string>(&content->body); text && !text->empty()) return *text;
    }
  }
  return {};
}

inline std::string LastUserPrompt(const huxerui::agentkit::ModelTurnRequest& request) {
  std::string last;
  for (const auto& item : request.items) {
    if (const auto* content = std::get_if<huxerui::agentkit::ModelContent>(&item);
        content && content->role == huxerui::agentkit::ModelContent::Role::User) {
      if (const auto* text = std::get_if<std::string>(&content->body)) last = *text;
    }
  }
  return last;
}

inline bool HasToolResult(const huxerui::agentkit::ModelTurnRequest& request) {
  for (const auto& item : request.items) {
    if (std::holds_alternative<huxerui::agentkit::ModelToolResult>(item)) return true;
  }
  return false;
}

} // namespace agentkit_ui_test
