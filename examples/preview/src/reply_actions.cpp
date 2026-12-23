#include "reply_actions.h"
#include "preview_theme.h"

#include <huxerui/transfer.h>
#include <huxerui/markdown.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sapi.h>
#include <sphelper.h>
#include <wrl/client.h>
#endif

namespace agentkit_preview {
namespace {
using namespace huxerui;
namespace kit = huxerui::agentkit;
using namespace ::app::strings;
using Votes = std::map<std::string, bool>;

std::string ReplyText(const kit::Message& reply, bool spoken = false) {
  std::string result;
  for (const auto& block : reply.blocks) {
    const auto* text = std::get_if<kit::TextBlock>(&block.body);
    if (!text || text->text.empty()) continue;
    if (!result.empty()) result += "\n\n";
    if (spoken && text->markdown) {
      try {
        result += markdown::ParseMarkdown(text->text, markdown::ParseOptions::GitHub()).PlainText();
        continue;
      } catch (const std::exception&) {
      }
    }
    result += text->text;
  }
  return result;
}

#ifdef _WIN32
class SpeechVoice {
public:
  ~SpeechVoice() {
    Stop();
    default_voice_.Reset();
    voice_.Reset();
    if (initialized_) CoUninitialize();
  }

  bool Start(const std::string& text) {
    if (text.empty() || text.size() > std::numeric_limits<int>::max()) return false;
    const auto bytes = static_cast<int>(text.size());
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, nullptr, 0);
    if (!count) return false;
    std::wstring wide(count, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, wide.data(), count);
    if (!voice_) {
      if (!initialized_) {
        const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return false;
        initialized_ = SUCCEEDED(initialized);
      }
      if (FAILED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(voice_.GetAddressOf()))))
        return false;
      voice_->GetVoice(default_voice_.GetAddressOf());
    }
    Microsoft::WRL::ComPtr<ISpObjectToken> voice;
    const bool chinese = std::ranges::any_of(wide, [](wchar_t c) { return c >= 0x4E00 && c <= 0x9FFF; });
    if (chinese) SpFindBestToken(SPCAT_VOICES, L"Language=804", nullptr, voice.GetAddressOf());
    if (auto token = voice ? voice.Get() : default_voice_.Get()) voice_->SetVoice(token);
    return SUCCEEDED(voice_->Speak(wide.c_str(), SPF_ASYNC | SPF_IS_NOT_XML, nullptr));
  }

  bool Speaking() const {
    return voice_ && voice_->WaitUntilDone(0) == S_FALSE;
  }

  void Stop() {
    if (voice_) voice_->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
  }

private:
  bool initialized_ = false;
  Microsoft::WRL::ComPtr<ISpVoice> voice_;
  Microsoft::WRL::ComPtr<ISpObjectToken> default_voice_;
};
#endif

struct ReplyActionState {
  TaskScope tasks;
  File file;
  State<Votes> votes{Votes{}};
  State<bool> saving{true};
#ifdef _WIN32
  SpeechVoice voice;
  State<std::string> speaking{std::string{}};
  std::uint64_t playback = 0;
#endif
};

[[huxerui::composable]]
View ReplyToolbar(std::shared_ptr<ReplyActionState> state, std::shared_ptr<const kit::Message> reply,
    std::function<void()> regenerate) {
  const auto theme = UseTheme();
  const auto tasks = UseTaskScope();
  const auto clipboard = UseApplication().Clipboard();
  const auto copy_label = UseState(false);
  const auto error = UseState(std::optional<StringResource>{});
  const auto id = reply->ref.session.value + "/" + reply->ref.message.value + "/" + std::to_string(reply->ref.version);
  const auto& votes = state->votes.Get();
  const auto found = votes.find(id);
  const auto vote = found == votes.end() ? std::nullopt : std::optional{found->second};
  const auto icon = [&](ImageResource image, StringResource label, std::string key, std::function<void()> action,
                        bool enabled = true, std::optional<bool> selected = {}) {
    auto style = PreviewChromeIconStyle(theme);
    style.icon_size = 16.0F;
    style.minimum_interactive_size = 28.0F;
    style.state_layer_size = 28.0F;
    if (selected.value_or(false)) style.normal.foreground = theme.colors.primary;
    auto button = IconButton(image, label).OnClick(std::move(action)).With(Tooltip(label), Enabled(enabled),
        PointerCursor(PointerCursorKind::Hand), Semantics{.role = SemanticRole::Button, .label = label, .selected = selected});
    return ProvideEnvironment(style, std::move(button)).Key(std::move(key));
  };
  const auto rate = [state, id, error](bool like) {
    if (state->saving.Get()) return;
    state->saving = true;
    error = std::nullopt;
    auto revised = state->votes.Get();
    const auto current = revised.find(id);
    if (current != revised.end() && current->second == like) revised.erase(current);
    else revised[id] = like;
    state->tasks.Launch([state, revised = std::move(revised), error]() mutable -> Task<void> {
      auto pending = state->file.Parent()->Child("reply-votes.pending.json");
      if (co_await pending.WriteStringAsync(nlohmann::json(revised).dump()) && co_await pending.MoveToAsync(state->file, true))
        state->votes = std::move(revised);
      else
        error = ui_reply_vote_failed;
      state->saving = false;
    });
  };
  std::vector<View> actions;
  const bool copied = copy_label.Get();
  actions.push_back(icon(copied ? ::app::images::reply_check : ::app::images::reply_copy,
      copied ? ui_reply_copied : ui_reply_copy, "chat-copy-reply", [clipboard, reply, copy_label, tasks, error] {
        error = std::nullopt;
        tasks.Launch([clipboard, reply, copy_label, error]() -> Task<void> {
          if (!co_await clipboard->WriteItemAsync({.text = ReplyText(*reply)})) {
            error = ui_reply_copy_failed;
            co_return;
          }
          copy_label = true;
          co_await Delay(std::chrono::milliseconds(1400));
          copy_label = false;
        });
      }, bool(clipboard) && !copied));
  const bool can_rate = !state->saving.Get();
  actions.push_back(icon(::app::images::reply_like, ui_reply_like, "chat-like-reply", [rate] { rate(true); }, can_rate, vote == true));
  actions.push_back(icon(::app::images::reply_dislike, ui_reply_dislike, "chat-dislike-reply", [rate] { rate(false); }, can_rate, vote == false));
#ifdef _WIN32
  const bool speaking = state->speaking.Get() == id;
  actions.push_back(icon(speaking ? ::app::images::reply_stop : ::app::images::reply_speak,
      speaking ? ui_reply_stop_speaking : ui_reply_speak, "chat-speak-reply", [state, id, reply, error] {
        error = std::nullopt;
        const auto playback = ++state->playback;
        const bool stop = state->speaking.Get() == id;
        state->speaking = std::string{};
        state->voice.Stop();
        if (stop) return;
        if (!state->voice.Start(ReplyText(*reply, true))) {
          error = ui_reply_speech_failed;
          return;
        }
        state->speaking = id;
        state->tasks.Launch([state, playback]() -> Task<void> {
          while (playback == state->playback && state->voice.Speaking()) co_await Delay(std::chrono::milliseconds(150));
          if (playback == state->playback) state->speaking = std::string{};
        });
      }, true, speaking));
#endif
  if (regenerate) actions.push_back(icon(::app::images::reply_regenerate, ui_reply_regenerate,
      "chat-regenerate-answer", std::move(regenerate)));
  auto row = Flow(std::move(actions)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
  if (error.Get()) {
    return Column{std::move(row), Text(*error.Get(), TextRole::Label)
        .Style({Font::System(12.0F), theme.colors.error})}.With(Spacing(3.0F)).Key("chat-reply-actions");
  }
  return std::move(row).Key("chat-reply-actions");
}

} // namespace

std::shared_ptr<kit::AgentChatReplyActions> MakeReplyActions(TaskScope tasks, File votes) {
  auto state = std::make_shared<ReplyActionState>(tasks, std::move(votes));
  tasks.Launch([state]() -> Task<void> {
    const auto raw = co_await state->file.ReadStringAsync();
    if (raw.Succeeded()) {
      try {
        state->votes = nlohmann::json::parse(raw.Value()).get<Votes>();
      } catch (const nlohmann::json::exception&) {
      }
    }
    state->saving = false;
  });
  return std::make_shared<kit::AgentChatReplyActions>(kit::AgentChatReplyActions{[state](
      std::shared_ptr<const kit::Message> reply, std::function<void()> regenerate) -> View {
    return ReplyToolbar(state, std::move(reply), std::move(regenerate));
  }});
}

} // namespace agentkit_preview
