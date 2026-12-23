#include <app_resources.h>

#include "preview_settings.h"
#include "code_workspace.h"

#include "general_workflow.h"
#include "mcp_templates.h"
#include "preview_theme.h"
#include "settings_transfer.h"
#include "../../../support/token_count.h"

#include <huxerui/huxerui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#endif

namespace agentkit_preview {
namespace {

using namespace huxerui;
namespace kit = huxerui::agentkit;
using Json = nlohmann::json;

constexpr std::size_t instruction_limit = 4096;
const std::array appearance_labels{::app::strings::ui_dark, ::app::strings::ui_light, ::app::strings::ui_follow_system};
const std::array tone_labels{::app::strings::ui_default, ::app::strings::ui_concise, ::app::strings::ui_friendly, ::app::strings::ui_formal};
const std::array web_search_provider_labels{
    ::app::strings::ui_web_search_off,
    ::app::strings::ui_web_search_brave,
    ::app::strings::ui_web_search_tavily,
    ::app::strings::ui_web_search_searxng,
};

constexpr std::size_t max_web_key_bytes = 4096;

#ifdef _WIN32
struct ProtectedSecretBlob {
  DATA_BLOB blob{};

  ~ProtectedSecretBlob() {
    if (!blob.pbData) return;
    SecureZeroMemory(blob.pbData, blob.cbData);
    LocalFree(blob.pbData);
  }
};

std::vector<std::uint8_t> ProtectWebKey(const std::string& key) {
  std::string copy = key;
  DATA_BLOB input{static_cast<DWORD>(copy.size()), reinterpret_cast<BYTE*>(copy.data())};
  ProtectedSecretBlob output;
  const bool ok = CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.blob) != 0;
  SecureZeroMemory(copy.data(), copy.size());
  if (!ok) throw std::runtime_error("Windows could not protect the web search API key.");
  return {output.blob.pbData, output.blob.pbData + output.blob.cbData};
}

std::string UnprotectWebKey(const Json& value) {
  if (!value.is_array() || value.empty() || value.size() > max_web_key_bytes * 2) return {};
  auto bytes = value.get<std::vector<std::uint8_t>>();
  DATA_BLOB input{static_cast<DWORD>(bytes.size()), bytes.data()};
  ProtectedSecretBlob output;
  if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.blob) ||
      !output.blob.cbData || output.blob.cbData > max_web_key_bytes) {
    return {};
  }
  return {reinterpret_cast<const char*>(output.blob.pbData), output.blob.cbData};
}
#endif

std::string_view WebSearchProviderId(WebSearchProviderKind kind) {
  switch (kind) {
  case WebSearchProviderKind::Off: return "off";
  case WebSearchProviderKind::Brave: return "brave";
  case WebSearchProviderKind::Tavily: return "tavily";
  case WebSearchProviderKind::Searxng: return "searxng";
  }
  return "off";
}

WebSearchProviderKind ParseWebSearchProvider(std::string_view id) {
  if (id == "brave") return WebSearchProviderKind::Brave;
  if (id == "tavily") return WebSearchProviderKind::Tavily;
  if (id == "searxng") return WebSearchProviderKind::Searxng;
  return WebSearchProviderKind::Off;
}

WebSearchSettings ReadWebSearchSettings(const Json& doc) {
  WebSearchSettings settings;
  const auto it = doc.find("web_search");
  if (it == doc.end() || !it->is_object()) return settings;
  settings.provider = ParseWebSearchProvider(it->value("provider", std::string{"off"}));
  settings.endpoint = TrimModelField(it->value("endpoint", std::string{}));
  if (settings.endpoint.size() > 2048) settings.endpoint.clear();
  const auto env = TrimModelField(it->value("api_key_env", std::string{}));
  if (!env.empty()) {
    settings.api_key = "${" + env + "}";
  }
#ifdef _WIN32
  else if (const auto protected_key = it->find("protected_api_key"); protected_key != it->end()) {
    settings.api_key = UnprotectWebKey(*protected_key);
  }
#endif
  return settings;
}

struct PaletteChoice {
  PreviewPalette palette;
  std::string_view id;
  StringResource label;
};

const std::array palettes{
    PaletteChoice{PreviewPalette::Graphite, "graphite", ::app::strings::ui_palette_graphite},
    PaletteChoice{PreviewPalette::Indigo, "indigo", ::app::strings::ui_palette_indigo},
    PaletteChoice{PreviewPalette::Forest, "forest", ::app::strings::ui_palette_forest},
    PaletteChoice{PreviewPalette::Sandstone, "sandstone", ::app::strings::ui_palette_sandstone},
};

enum class SettingsSection { Models, Personalization, Memory, Appearance, Permissions, Skills, Mcp, WebSearch, Storage };

struct SettingsCategory {
  SettingsSection section;
  StringResource title;
  const char* key;
};

const std::array categories{
    SettingsCategory{SettingsSection::Models, ::app::strings::ui_models, "settings-section-models"},
    SettingsCategory{SettingsSection::Personalization, ::app::strings::ui_personalization, "settings-section-personalization"},
    SettingsCategory{SettingsSection::Memory, ::app::strings::ui_memory, "settings-section-memory"},
    SettingsCategory{SettingsSection::Appearance, ::app::strings::ui_appearance, "settings-section-appearance"},
    SettingsCategory{SettingsSection::Permissions, ::app::strings::ui_permissions, "settings-section-permissions"},
    SettingsCategory{SettingsSection::Skills, ::app::strings::ui_skills, "settings-section-skills"},
    SettingsCategory{SettingsSection::Mcp, ::app::strings::ui_mcp, "settings-section-mcp"},
    SettingsCategory{SettingsSection::WebSearch, ::app::strings::ui_web_search, "settings-section-web-search"},
    SettingsCategory{SettingsSection::Storage, ::app::strings::ui_storage, "settings-section-storage"},
};

Json ModelRecord(const std::optional<kit::ModelProviderRef>& model) {
  if (!model) return nullptr;
  return {{"id", model->id.value}, {"version", model->version}};
}

std::optional<kit::ModelProviderRef> ReadModel(const Json& document, const char* key) {
  const auto value = document.find(key);
  if (value == document.end() || value->is_null()) return {};
  kit::ModelProviderRef model{{value->at("id").get<std::string>()}, value->at("version").get<kit::Revision>()};
  if (model.id.value.empty() || !model.version) throw std::invalid_argument("Invalid model role");
  return model;
}

using ModelRole = std::optional<kit::ModelProviderRef> PreviewSettings::*;

std::vector<McpServer> ReadMcpServers(const Json& records) {
  if (!records.is_array() || records.size() > 12) throw std::invalid_argument("Invalid MCP server list");
  std::vector<McpServer> servers;
  std::set<std::string> ids;
  for (const auto& record : records) {
    McpServer server{record.at("id").get<std::string>(), record.at("name").get<std::string>(),
        record.value("url", std::string{}), record.value("token_reference", std::string{}),
        record.value("enabled", true), record.value("legacy", false)};
    server.oauth_client_id = record.value("oauth_client_id", std::string{});
    if (const auto program = record.find("program"); program != record.end()) {
      server.program = McpProgram{program->at("executable").get<std::string>(),
          program->value("arguments", std::vector<std::string>{}), program->value("directory", std::string{})};
    }
    ValidateMcpServer(server);
    if (!ids.insert(server.id).second) throw std::invalid_argument("Duplicate MCP server identity");
    servers.push_back(std::move(server));
  }
  return servers;
}

View ModelRoleField(StringVariant label, std::vector<ModelChoice> choices, StringVariant fallback,
    State<PreviewSettings> draft, ModelRole role) {
  const auto selected = draft.Get().*role;
  std::vector<std::pair<std::optional<kit::ModelProviderRef>, StringVariant>> options{{std::nullopt, std::move(fallback)}};
  for (auto& item : choices) options.emplace_back(std::move(item.ref), std::move(item.label));
  auto found = std::ranges::find_if(options, [&](const auto& option) {
    return selected ? option.first && option.first->id == selected->id : !option.first;
  });
  if (found == options.end()) {
    options.emplace_back(selected, ::app::strings::ui_saved_model_unavailable);
    found = std::prev(options.end());
  }
  const auto index = static_cast<std::size_t>(found - options.begin());
  return Select(options, index, [](const auto& option) { return Text(option.second).LineLimit(1).Overflow(TextOverflow::Ellipsis); })
      .Label(label).OnChanged([draft, role, options = std::move(options)](std::size_t selected_index) {
        auto settings = draft.Get();
        settings.*role = options.at(selected_index).first;
        draft = std::move(settings);
      });
}

class SettingsFieldRow final : public Layout<SettingsFieldRow> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    auto& label = node.ChildAt(0);
    auto& control = node.ChildAt(1);
    const float lane = constraints.max_width;
    const float gap = std::min(20.0F, lane * 0.04F);
    const float control_width = std::min(260.0F, lane * 0.44F);
    const float label_width = std::max(0.0F, lane - control_width - gap);
    const auto label_size = context.Measure(label, constraints.Loose().TightWidth(label_width));
    const auto control_size = context.Measure(control, constraints.Loose().TightWidth(control_width));
    const auto size = constraints.Constrain({lane, std::max(label_size.height, control_size.height)});
    return LayoutResult{}.SetSize(size)
        .Place(label, {0.0F, (size.height - label_size.height) / 2.0F})
        .Place(control, {label_width + gap, (size.height - control_size.height) / 2.0F});
  }
};

View SettingsRow(StringVariant label, StringVariant help, View control, bool stacked, const ColorScheme& colors) {
  auto copy = Column{
      Text(label).Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
      Text(help).Style({Font::System(12.5F), colors.on_surface_variant}),
  }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch));
  if (stacked) return Column{std::move(copy), std::move(control)}.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
  return SettingsFieldRow{std::move(copy), std::move(control)};
}

View SettingsActionRow(StringVariant label, StringVariant help, View control, bool stacked, const ColorScheme& colors) {
  auto copy = Column{
      Text(label).Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
      Text(help).Style({Font::System(12.5F), colors.on_surface_variant}),
  }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch));
  if (stacked) return Column{std::move(copy), std::move(control)}.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Start));
  return Row{std::move(copy).With(Grow()), std::move(control)}
      .With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Center));
}

View SettingsToggleRow(StringVariant label, View toggle, const ColorScheme& colors) {
  return Row{
      Text(label).Style({Font::System(13.5F), colors.on_surface}).With(Grow()),
      std::move(toggle),
  }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Center));
}

class CenteredSettingsLane final : public Layout<CenteredSettingsLane> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    auto& child = node.ChildAt(0);
    const float available = std::isfinite(constraints.max_width) ? constraints.max_width : 860.0F;
    const float width = std::min(available, 860.0F);
    auto child_constraints = constraints;
    child_constraints.min_width = width;
    child_constraints.max_width = width;
    const auto child_size = context.Measure(child, child_constraints);
    const auto size = constraints.Constrain({available, child_size.height});
    const float x = std::max(0.0F, (size.width - child_size.width) * 0.5F);
    return LayoutResult{}.SetSize(size).Place(child, {x, 0.0F});
  }
};

View SettingsPanel(std::vector<View> rows, const ColorScheme& colors) {
  std::vector<View> content;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (i > 0) {
      content.push_back(ProvideEnvironment(DividerStyle{PreviewHairline(colors)},
          Divider().With(Padding(EdgeInsets::Symmetric(18.0F, 0.0F)))));
    }
    content.push_back(Column{std::move(rows[i])}
        .With(Padding(EdgeInsets::Symmetric(18.0F, 14.0F)), CrossAlign(CrossAxisAlignment::Stretch)));
  }
  return Column(std::move(content))
      .With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container),
          Border{PreviewHairline(colors), 1.0F}, CornerRadius(12.0F), ClipChildren{});
}

[[huxerui::composable]]
View McpServerDialog(DialogContext dialog, McpServer initial, State<PreviewSettings> draft) {
  const auto name = UseState(TextEditingValue::FromText(initial.name));
  const auto endpoint = UseState(TextEditingValue::FromText(initial.url));
  const auto token = UseState(TextEditingValue::FromText(initial.token_reference));
  const auto oauth = UseState(TextEditingValue::FromText(initial.oauth_client_id));
  const auto legacy = UseState(initial.legacy);
  const auto local = UseState(initial.program.has_value());
  const auto executable = UseState(TextEditingValue::FromText(initial.program ? initial.program->executable : ""));
  const auto directory = UseState(TextEditingValue::FromText(initial.program ? initial.program->directory : ""));
  std::string argument_lines;
  if (initial.program) {
    for (const auto& argument : initial.program->arguments) argument_lines += argument + '\n';
  }
  const auto arguments = UseState(TextEditingValue::FromText(std::move(argument_lines)));
  const auto error = UseState(std::string{});
  const auto& colors = UseTheme().colors;
  const auto style = UseEnvironment<ButtonStyle>();
  auto fields = UseEnvironment<TextFieldStyle>();
  fields.label_placement = TextFieldLabelPlacement::Hidden;
  const auto save = [initial, name, endpoint, token, oauth, legacy, local, executable, directory, arguments, draft, dialog, error] {
    auto server = initial;
    server.name = TrimModelField(name->text);
    server.legacy = legacy.Get();
    server.program.reset();
    if (local.Get()) {
      server.url.clear();
      server.token_reference.clear();
      server.oauth_client_id.clear();
      McpProgram program{.executable = TrimModelField(executable->text), .directory = TrimModelField(directory->text)};
      std::string_view lines = arguments->text;
      while (!lines.empty()) {
        const auto end = lines.find('\n');
        auto line = lines.substr(0, end);
        if (line.ends_with('\r')) line.remove_suffix(1);
        program.arguments.emplace_back(line);
        if (end == lines.npos) break;
        lines.remove_prefix(end + 1);
      }
      server.program = std::move(program);
    } else {
      server.url = TrimModelField(endpoint->text);
      server.token_reference = TrimModelField(token->text);
      server.oauth_client_id = TrimModelField(oauth->text);
    }
    try { ValidateMcpServer(server); }
    catch (const std::exception& invalid) { error = invalid.what(); return; }
    auto settings = draft.Get();
    auto existing = std::ranges::find(settings.mcp_servers, server.id, &McpServer::id);
    if (existing == settings.mcp_servers.end()) settings.mcp_servers.push_back(std::move(server));
    else *existing = std::move(server);
    draft = std::move(settings);
    dialog.Dismiss();
  };
  const auto field = [&colors](StringResource label, State<TextEditingValue> value, std::string key, bool multiline = false) {
    return PreviewLabeledField(label, TextField(value).Label(label).Variant(TextFieldVariant::Outlined)
        .LineLimits(multiline ? TextFieldLineLimits::MultiLine(3, 5) : TextFieldLineLimits::SingleLine())
        .OnChanged([value](const TextEditingValue& next) { value = next; }).Key(std::move(key)), colors);
  };
  std::vector<View> inputs{field(::app::strings::ui_mcp_name, name, "mcp-server-name")};
#ifdef _WIN32
  const std::array transport_labels{::app::strings::ui_mcp_http, ::app::strings::ui_mcp_stdio};
  inputs.push_back(PreviewLabeledField(::app::strings::ui_mcp_transport,
      Select(transport_labels, static_cast<std::size_t>(local.Get()), [](auto label) { return Text(label); })
          .Label(::app::strings::ui_mcp_transport).OnChanged([local, legacy, initial](std::size_t index) {
            const bool selected = index == 1;
            if (selected == local.Get()) return;
            local = selected;
            legacy = selected == initial.program.has_value() ? initial.legacy : selected;
          }).Key("mcp-server-transport"), colors));
#endif
  if (local.Get()) {
    inputs.push_back(field(::app::strings::ui_mcp_executable, executable, "mcp-server-executable"));
    inputs.push_back(field(::app::strings::ui_mcp_arguments, arguments, "mcp-server-arguments", true));
    inputs.push_back(field(::app::strings::ui_mcp_directory, directory, "mcp-server-directory"));
  } else {
    inputs.push_back(field(::app::strings::ui_mcp_endpoint, endpoint, "mcp-server-url"));
    inputs.push_back(field(::app::strings::ui_mcp_token, token, "mcp-server-token"));
#ifdef _WIN32
    inputs.push_back(field(::app::strings::ui_mcp_oauth_client, oauth, "mcp-server-oauth-client"));
#endif
  }
  inputs.push_back(Checkbox(::app::strings::ui_mcp_legacy, legacy.Get()).OnChanged([legacy](bool value) { legacy = value; })
      .Key("mcp-server-legacy"));
  if (!error->empty()) inputs.push_back(Text(error.Get()).With(Foreground(colors.error)));
  auto body = Column(std::move(inputs)).With(Spacing(10.0F),
      Padding(EdgeInsets::Symmetric(20.0F, 15.0F)), CrossAlign(CrossAxisAlignment::Stretch));
  auto actions = Row{Spacer(),
      ProvideEnvironment(PreviewSecondaryButton(style, colors), Button(::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); })),
      ProvideEnvironment(PreviewPrimaryButton(style, colors), Button(::app::strings::ui_mcp_save).OnClick(save)
          .With(Enabled(!name->text.empty() && !(local.Get() ? executable->text : endpoint->text).empty())).Key("mcp-server-save")),
  }.With(Spacing(8.0F));
  return ProvideEnvironment(fields, PreviewFormDialog(initial.name.empty() ? ::app::strings::ui_mcp_add : ::app::strings::ui_mcp_edit,
      std::move(body), std::move(actions), colors, 500.0F)).Key("mcp-server-dialog");
}

[[huxerui::composable]]
View SettingsCategoryLink(SettingsCategory category, State<SettingsSection> active) {
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto select = [active, section = category.section] { active = section; };
  const bool selected = active.Get() == category.section;
  return Row{
      Text(category.title).Style({Font::System(13.0F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Medium),
          selected ? colors.on_primary_container : colors.on_surface_variant}),
  }
      .OnClick(select).On<ViewEvents::KeyDown>([select](const KeyEvent& event) {
        if (event.key != Key::Enter && event.key != Key::Space) return false;
        select();
        return true;
      })
      .With(Padding(EdgeInsets::Symmetric(11.0F, 6.0F)), CornerRadius(8.0F),
          Background(selected ? colors.primary_container : Color::Transparent()),
          Focusable{}, PreviewRowIndication(theme, 8.0F),
          PointerCursor(PointerCursorKind::Hand),
          Semantics{.role = SemanticRole::Button, .label = category.title, .selected = selected});
}

[[huxerui::composable]]
View RemoveModelDialog(DialogContext dialog, ModelChoice model, RemoveModelProfile remove_model) {
  const auto tasks = UseApplicationTaskScope();
  const auto removing = UseState(false);
  const auto failed = UseState(false);
  const auto& colors = UseTheme().colors;
  const auto style = UseEnvironment<ButtonStyle>();
  const auto remove = [dialog, model, remove_model, tasks, removing, failed] {
    if (removing.Get()) return;
    removing = true;
    failed = false;
    tasks.Launch([dialog, ref = model.ref, remove_model, removing, failed]() mutable -> Task<void> {
      auto result = co_await remove_model(std::move(ref));
      removing = false;
      if (result.Succeeded()) dialog.Dismiss();
      else failed = true;
    });
  };
  auto body = Column{
      Text(StringVariant::Format(::app::strings::ui_remove_model_description, model.label))
          .With(Foreground(colors.on_surface_variant)),
      failed.Get() ? Text(::app::strings::ui_model_remove_failed).With(Foreground(colors.error)) : View{},
  }.With(Spacing(8.0F), Padding(EdgeInsets::Symmetric(20.0F, 15.0F)), CrossAlign(CrossAxisAlignment::Stretch));
  auto actions = Row{Spacer(),
      ProvideEnvironment(PreviewSecondaryButton(style, colors), Button(::app::strings::ui_cancel)
          .OnClick([dialog] { dialog.Dismiss(); }).With(Enabled(!removing.Get())).Key("cancel-remove-model")),
      ProvideEnvironment(PreviewPrimaryButton(style, colors), Button(::app::strings::ui_remove_model)
          .OnClick(remove).With(Enabled(!removing.Get())).Key("confirm-remove-model")),
  }.With(Spacing(8.0F));
  return PreviewFormDialog(::app::strings::ui_remove_model, std::move(body), std::move(actions), colors, 440.0F)
      .Key("remove-model-dialog");
}

std::string JoinAllowlistLines(const std::vector<std::string>& prefixes) {
  std::string out;
  for (std::size_t i = 0; i < prefixes.size(); ++i) {
    if (i > 0) out.push_back('\n');
    out += prefixes[i];
  }
  return out;
}

std::vector<std::string> SplitAllowlistLines(std::string_view text) {
  std::vector<std::string> lines;
  while (!text.empty()) {
    const auto end = text.find('\n');
    auto line = text.substr(0, end);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (!line.empty()) lines.emplace_back(line);
    if (end == std::string_view::npos) break;
    text.remove_prefix(end + 1);
  }
  return NormalizeAllowlistPrefixes(lines);
}

} // namespace

kit::Async<PreviewSettings> ReadPreviewSettings(File file, PermissionMode default_mode) {
  using Result = kit::AgentResult<PreviewSettings>;
  if (!file.Exists()) co_return Result::Success({.file_access = {.mode = default_mode}});
  const auto raw = co_await file.ReadStringAsync();
  if (!raw.Succeeded()) co_return Result::Failure({
      .code = kit::ErrorCode::PersistenceFailure, .message = "Could not read Preview settings."});
  try {
    const auto doc = Json::parse(raw.Value());
    const auto appearance = doc.value("appearance", std::size_t{});
    const auto palette = doc.value("palette", std::string("graphite"));
    const auto choice = std::ranges::find(palettes, palette, &PaletteChoice::id);
    const auto tone = doc.value("tone", std::size_t{});
    auto instructions = doc.value("instructions", std::string{});
    if (appearance >= appearance_labels.size() || tone >= tone_labels.size() || instructions.size() > instruction_limit) {
      throw std::invalid_argument("Invalid Preview settings");
    }
    const auto generation = doc.find("image_generation_model");
    const auto image_generation_model = generation != doc.end() && generation->is_string()
        ? std::nullopt : ReadModel(doc, "image_generation_model");
    LocalFilePermissions file_access{.mode = default_mode};
    if (const auto access = doc.find("file_access"); access != doc.end()) {
      const auto mode = access->value("mode", std::string{});
      if (mode == "ask") file_access.mode = PermissionMode::Ask;
      else if (mode == "auto-review") file_access.mode = PermissionMode::AutoReview;
      else if (mode == "full-access") file_access.mode = PermissionMode::FullAccess;
      else if (access->contains("mode")) throw std::invalid_argument("Invalid execution mode");
      file_access.directories = access->at("directories").get<std::vector<std::string>>();
      file_access.revision = access->at("revision").get<std::string>();
      if (const auto allow = access->find("command_allowlist"); allow != access->end() && allow->is_object()) {
        file_access.command_allowlist.allow_readonly_git = allow->value("allow_readonly_git", true);
        file_access.command_allowlist.allow_build_and_test = allow->value("allow_build_and_test", false);
        if (const auto custom = allow->find("custom_prefixes"); custom != allow->end() && custom->is_array()) {
          file_access.command_allowlist.custom_prefixes =
              NormalizeAllowlistPrefixes(custom->get<std::vector<std::string>>());
        }
      }
      if (file_access.revision.empty() || file_access.directories.size() > 64)
        throw std::invalid_argument("Invalid file access settings");
    }
    co_return Result::Success({.appearance = static_cast<PreviewAppearance>(appearance),
        .palette = choice == palettes.end() ? PreviewPalette::Graphite : choice->palette, .tone = static_cast<ReplyTone>(tone),
        .instructions = std::move(instructions), .daily_model = ReadModel(doc, "daily_model"),
        .image_model = ReadModel(doc, "image_model"), .review_model = ReadModel(doc, "review_model"),
        .image_generation_model = image_generation_model, .file_access = std::move(file_access),
        .mcp_servers = ReadMcpServers(doc.value("mcp_servers", Json::array())),
        .web_search = ReadWebSearchSettings(doc)});
  } catch (const std::exception&) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "The saved Preview settings are invalid."});
  }
}

kit::Async<void> SavePreviewSettings(File file, PreviewSettings settings) {
  using Result = kit::AgentResult<void>;
  if (settings.instructions.size() > instruction_limit) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Personal instructions may use up to 4 KiB."});
  }
  auto temporary = file.Parent()->Child(kit::NewCommandId().value + ".settings-pending");
  const auto palette = std::ranges::find(palettes, settings.palette, &PaletteChoice::palette);
  auto mcp_servers = Json::array();
  for (const auto& server : settings.mcp_servers) {
    Json record{{"id", server.id}, {"name", server.name}, {"enabled", server.enabled}, {"legacy", server.legacy}};
    if (server.program) {
      record["program"] = {{"executable", server.program->executable}, {"arguments", server.program->arguments},
          {"directory", server.program->directory}};
    } else {
      record["url"] = server.url;
      record["token_reference"] = server.token_reference;
      if (!server.oauth_client_id.empty()) record["oauth_client_id"] = server.oauth_client_id;
    }
    mcp_servers.push_back(std::move(record));
  }
  settings.web_search.endpoint = TrimModelField(std::move(settings.web_search.endpoint));
  settings.web_search.api_key = TrimModelField(std::move(settings.web_search.api_key));
  if (settings.web_search.endpoint.size() > 2048 ||
      settings.web_search.endpoint.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Enter a valid web search endpoint URL."});
  }
  if (settings.web_search.api_key.size() > max_web_key_bytes ||
      settings.web_search.api_key.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos) {
    co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = "Enter a single-line web search API key."});
  }
  Json web_search_json{
      {"provider", WebSearchProviderId(settings.web_search.provider)},
      {"endpoint", settings.web_search.endpoint},
  };
  if (!settings.web_search.api_key.empty()) {
    const auto env_name = ModelKeyEnvironment(settings.web_search.api_key);
    if (!env_name.empty()) {
      web_search_json["api_key_env"] = env_name;
    } else {
#ifdef _WIN32
      try {
        web_search_json["protected_api_key"] = ProtectWebKey(settings.web_search.api_key);
      } catch (const std::exception& err) {
        co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure, .message = err.what()});
      }
#else
      co_return Result::Failure({.code = kit::ErrorCode::InvalidArgument,
          .message = "Use an environment variable reference such as ${ENV_VAR} for the web search API key."});
#endif
    }
  }
  settings.file_access.command_allowlist.custom_prefixes =
      NormalizeAllowlistPrefixes(settings.file_access.command_allowlist.custom_prefixes);
  auto contents = Json{{"appearance", static_cast<std::size_t>(settings.appearance)},
      {"palette", palette == palettes.end() ? palettes.front().id : palette->id},
      {"tone", static_cast<std::size_t>(settings.tone)}, {"instructions", std::move(settings.instructions)},
      {"daily_model", ModelRecord(settings.daily_model)}, {"image_model", ModelRecord(settings.image_model)},
      {"review_model", ModelRecord(settings.review_model)},
      {"image_generation_model", ModelRecord(settings.image_generation_model)},
      {"mcp_servers", std::move(mcp_servers)}, {"web_search", std::move(web_search_json)}, {"file_access", {
        {"mode", settings.file_access.mode == PermissionMode::FullAccess ? "full-access" :
                 settings.file_access.mode == PermissionMode::AutoReview ? "auto-review" : "ask"},
        {"directories", std::move(settings.file_access.directories)},
        {"revision", std::move(settings.file_access.revision)},
        {"command_allowlist", {
            {"allow_readonly_git", settings.file_access.command_allowlist.allow_readonly_git},
            {"allow_build_and_test", settings.file_access.command_allowlist.allow_build_and_test},
            {"custom_prefixes", settings.file_access.command_allowlist.custom_prefixes}}}}}}.dump();
  if (!co_await temporary.WriteStringAsync(std::move(contents)) || !co_await temporary.MoveToAsync(file, true)) {
    static_cast<void>(co_await temporary.DeleteAsync());
    co_return Result::Failure({.code = kit::ErrorCode::PersistenceFailure, .message = "Could not save Preview settings."});
  }
  co_return Result::Success();
}

std::string WithReplyPreferences(std::string instructions, const PreviewSettings& settings) {
  if (settings.tone == ReplyTone::Default && settings.instructions.empty()) return instructions;
  instructions += "\nApply these preferences to user-facing replies while preserving the requested output format.";
  switch (settings.tone) {
  case ReplyTone::Default: break;
  case ReplyTone::Concise: instructions += "\nKeep replies concise and direct."; break;
  case ReplyTone::Friendly: instructions += "\nUse a friendly, conversational tone."; break;
  case ReplyTone::Formal: instructions += "\nUse a formal, professional tone."; break;
  }
  if (!settings.instructions.empty()) instructions += "\nUser preferences for replies:\n" + settings.instructions;
  return instructions;
}

ThemeSpec PreviewThemeFor(const PreviewSettings& settings, ThemeBrightness system) {
  const auto brightness = settings.appearance == PreviewAppearance::System ? system :
      settings.appearance == PreviewAppearance::Light ? ThemeBrightness::Light : ThemeBrightness::Dark;
  return PreviewTheme(settings.palette, brightness);
}

void ClearRetiredModelRoles(PreviewSettings& settings, const RunSettings& models) {
  for (const auto role : {&settings.daily_model, &settings.image_model, &settings.image_generation_model, &settings.review_model}) {
    if (*role && models.IsRetired((*role)->id)) role->reset();
  }
}

[[huxerui::composable]]
View SettingsImportDialog(DialogContext dialog, std::string source_name, SettingsBundle bundle,
    std::function<kit::Async<std::string>(SettingsBundle)> apply_bundle, std::function<void(std::string)> on_imported) {
  const auto tasks = UseApplicationTaskScope();
  const auto importing = UseState(false);
  const auto error = UseState(std::string{});
  const auto& colors = UseTheme().colors;
  const auto style = UseEnvironment<ButtonStyle>();
  const auto summary = SummarizeSettingsBundle(bundle, source_name);

  const auto confirm = [dialog, bundle, apply_bundle, on_imported, tasks, importing, error] {
    if (importing.Get() || !apply_bundle) return;
    importing = true;
    error = "";
    tasks.Launch([dialog, bundle, apply_bundle, on_imported, importing, error]() mutable -> Task<void> {
      auto result = co_await apply_bundle(std::move(bundle));
      importing = false;
      if (result.Succeeded()) {
        if (on_imported) on_imported(std::move(result).Value());
        dialog.Dismiss();
      } else {
        error = result.Error().message;
      }
    });
  };

  std::vector<View> lines;
  if (!summary.source_name.empty()) {
    lines.push_back(Text(StringVariant::Format(::app::strings::ui_config_import_source_0, summary.source_name))
        .Style({Font::System(13.0F).WithWeight(FontWeight::Medium), colors.on_surface}));
  }
  lines.push_back(Text(StringVariant::Format(::app::strings::ui_config_import_models_0, std::to_string(summary.model_count)))
      .With(Foreground(colors.on_surface_variant)));
  lines.push_back(Text(StringVariant::Format(::app::strings::ui_config_import_mcp_0, std::to_string(summary.mcp_count)))
      .With(Foreground(colors.on_surface_variant)));
  lines.push_back(Text(summary.has_web_search ? ::app::strings::ui_config_import_web_search_on
                                              : ::app::strings::ui_config_import_web_search_off)
      .With(Foreground(colors.on_surface_variant)));
  if (summary.has_instructions) {
    lines.push_back(Text(::app::strings::ui_config_import_instructions_on).With(Foreground(colors.on_surface_variant)));
  }
  lines.push_back(Text(summary.includes_secrets ? ::app::strings::ui_config_import_secrets_on
                                                : ::app::strings::ui_config_import_secrets_off)
      .With(Foreground(summary.includes_secrets ? colors.primary : colors.on_surface_variant)));
  if (!error->empty()) {
    lines.push_back(Text(error.Get()).With(Foreground(colors.error)));
  }

  auto body = Column(std::move(lines))
      .With(Spacing(8.0F), Padding(EdgeInsets::Symmetric(20.0F, 15.0F)), CrossAlign(CrossAxisAlignment::Stretch));
  auto actions = Row{
      Spacer(),
      ProvideEnvironment(PreviewSecondaryButton(style, colors), Button(::app::strings::ui_cancel)
          .OnClick([dialog] { dialog.Dismiss(); }).With(Enabled(!importing.Get())).Key("cancel-import-config")),
      ProvideEnvironment(PreviewPrimaryButton(style, colors),
          Button(importing.Get() ? ::app::strings::ui_config_importing : ::app::strings::ui_config_import_confirm)
              .OnClick(confirm).With(Enabled(!importing.Get())).Key("confirm-import-config")),
  }.With(Spacing(8.0F));
  return PreviewFormDialog(::app::strings::ui_config_import_title, std::move(body), std::move(actions), colors, 460.0F)
      .Key("settings-import-dialog");
}

[[huxerui::composable]]
View PreviewSettingsPage(State<PreviewSettings> current, State<PreviewSettings> applied,
    std::shared_ptr<RunSettings> models, File file, AddModelProfile add_model, EditModelProfile edit_model,
    RemoveModelProfile remove_model, std::function<void()> close,
    std::function<kit::Async<void>(LocalFilePermissions)> apply_file_access, std::shared_ptr<ImportedSkillSource> imported_skills,
    std::shared_ptr<McpConnections> mcp, std::shared_ptr<kit::AgentRuntime> runtime, State<bool> busy,
    std::function<kit::Async<void>(WebSearchSettings)> apply_web_search,
    std::function<kit::Async<std::string>()> export_diagnostics,
    SettingsTransferActions transfer,
    std::shared_ptr<UserMemoryStore> memories,
    std::shared_ptr<CodeWorkspaces> workspaces) {
  const auto baseline = current.Get();
  const auto draft = UseState(baseline);
  const auto draft_baseline = UseState(baseline);
  const auto instructions = UseState(TextEditingValue::FromText(baseline.instructions));
  const auto web_endpoint = UseState(TextEditingValue::FromText(baseline.web_search.endpoint));
  const auto web_key = UseState(TextEditingValue::FromText(baseline.web_search.api_key));
  const auto allowlist_prefixes = UseState(
      TextEditingValue::FromText(JoinAllowlistLines(baseline.file_access.command_allowlist.custom_prefixes)));
  const auto diagnostics_busy = UseState(false);
  const auto diagnostics_exported = UseState(std::string{});
  const auto transfer_busy = UseState(false);
  const auto include_secrets = UseState(false);
  const auto transfer_notice = UseState(std::string{});
  const auto memory_rev = UseState(std::uint64_t{0});
  const auto memory_text = UseState(TextEditingValue{});
  const auto memory_category = UseState(MemoryCategory::Preference);
  const auto memory_scope_index = UseState(std::size_t{0});
  const auto memory_busy = UseState(false);
#ifdef _WIN32
  const auto assoc_registered = UseState(false);
  Lifecycle([assoc_registered] {
    assoc_registered = IsWindowsGanWorkFileAssociationRegistered();
  });
#endif
  const auto error = UseState(std::string{});
  const auto extensions_changed = UseState(std::size_t{0});
  const auto section = UseState(SettingsSection::Models);
  const auto dialog = UseDialog();
  const auto picker = UseService<FilePicker>();
  const auto tasks = UseApplicationTaskScope();
  Lifecycle([baseline, draft_baseline, draft, instructions, web_endpoint, web_key, allowlist_prefixes, models] {
    if (draft.Get() == draft_baseline.Get()) {
      draft = baseline;
      instructions = TextEditingValue::FromText(baseline.instructions);
      web_endpoint = TextEditingValue::FromText(baseline.web_search.endpoint);
      web_key = TextEditingValue::FromText(baseline.web_search.api_key);
      allowlist_prefixes = TextEditingValue::FromText(
          JoinAllowlistLines(baseline.file_access.command_allowlist.custom_prefixes));
    } else {
      auto updated = draft.Get();
      ClearRetiredModelRoles(updated, *models);
      if (updated != draft.Get()) draft = std::move(updated);
    }
    draft_baseline = baseline;
    return [] {};
  }, baseline);
  const auto theme = UseTheme();
  const auto& colors = theme.colors;
  const auto viewport = UseViewportClass();
  const bool compact = viewport == ViewportClass::Compact;
  const bool stack_fields = viewport != ViewportClass::Expanded;
  auto fields = UseEnvironment<TextFieldStyle>();
  fields.label_placement = TextFieldLabelPlacement::Hidden;
  const auto secondary = PreviewSecondaryButton(UseEnvironment<ButtonStyle>(), colors);
  const auto danger = PreviewDangerButton(UseEnvironment<ButtonStyle>(), colors);
  const auto save = [current, draft, file, tasks, error, busy, apply_file_access, apply_web_search, mcp, models] {
    if (busy.Get()) return;
    busy = true;
    error = "";
    tasks.Launch([current, draft, file, value = draft.Get(), busy, error, apply_file_access, apply_web_search, mcp, models]() mutable -> Task<void> {
      ClearRetiredModelRoles(value, *models);
      const bool access_changed = value.file_access != current->file_access;
      const bool web_search_changed = value.web_search != current->web_search;
      if (access_changed) value.file_access.revision = kit::NewCommandId().value;
      auto saved = co_await SavePreviewSettings(file, value);
      if (saved.Succeeded()) {
        const bool mcp_changed = mcp && value.mcp_servers != current->mcp_servers;
        const bool raises_mode = value.file_access.mode > current->file_access.mode;
        const auto withdraw_connections = [&]() -> Task<void> {
          auto updated = co_await mcp->Apply(value.mcp_servers);
          if (!updated.Succeeded()) error = updated.Error().message;
        };
        if (mcp_changed && raises_mode) co_await withdraw_connections();
        if (access_changed) {
          auto updated = co_await apply_file_access(value.file_access);
          if (!updated.Succeeded()) error = updated.Error().message;
          auto current_draft = draft.Get();
          current_draft.file_access.revision = value.file_access.revision;
          draft = std::move(current_draft);
        }
        if (web_search_changed && apply_web_search) {
          auto updated = co_await apply_web_search(value.web_search);
          if (!updated.Succeeded()) error = updated.Error().message;
        }
        if (mcp_changed && !raises_mode) co_await withdraw_connections();
        ClearRetiredModelRoles(value, *models);
        current = std::move(value);
      } else error = saved.Error().message;
      busy = false;
    });
  };
  const auto pending_restart = current->daily_model != applied->daily_model ||
      current->review_model != applied->review_model || current->tone != applied->tone ||
      current->instructions != applied->instructions || models->HasRetiredDefault(GeneralAgent) || models->HasRetiredDefault(CodeAgent);
  std::vector<View> content;
  std::vector<View> links;
  for (const auto& category : categories) {
    links.push_back(SettingsCategoryLink(category, section).Key(category.key));
    if (category.section != section.Get()) continue;
    auto title = Text(category.title, TextRole::Title)
        .Style({Font::System(22.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}).Key("settings-section-title");
    if (category.section == SettingsSection::Models && add_model) {
      auto action_style = UseEnvironment<ChipStyle>();
      action_style.normal.background = Color::Transparent();
      action_style.normal.border = Border{Color::Transparent()};
      action_style.label_style = {Font::System(13.0F).WithWeight(FontWeight::Medium), colors.primary};
      action_style.normal.corner_radii = CornerRadii{7.0F};
      action_style.minimum_height = 34.0F;
      action_style.icon_size = 16.0F;
      action_style.icon_spacing = 5.0F;
      action_style.indication = theme.interactions.indication;
      action_style.indication->ripple.reset();
      content.push_back(Row{std::move(title).With(Grow()), ProvideEnvironment(action_style,
          Chip(::app::images::add, ::app::strings::ui_add_model).OnClick([dialog, add_model] {
            ShowAddModel(dialog, add_model, {});
          }).Key("settings-add-model"))}.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
    } else {
      content.push_back(std::move(title));
    }
  }
  switch (section.Get()) {
  case SettingsSection::Models: {
    auto choices = models->Models(GeneralAgent);
    std::erase_if(choices, [](const auto& item) { return item.ref == DemoModel; });
    auto vision = choices;
    std::erase_if(vision, [](const auto& item) { return !item.capabilities.image_input; });
    auto generation = choices;
    std::erase_if(generation, [](const auto& item) { return !item.editable; });
    std::vector<View> catalog;
    if (choices.empty()) catalog.push_back(Text(::app::strings::ui_no_models_configured)
        .Style({Font::System(13.0F), colors.on_surface_variant}).With(Padding(EdgeInsets::Symmetric(0.0F, 13.0F))));
    const auto token_display = [unknown = UseString(::app::strings::ui_model_limit_unknown)](auto value) {
      return value ? kit::detail::FormatTokenCount(*value) : unknown;
    };
    for (const auto& model : choices) {
      const auto& limits = model.limits;
      auto details = Column {
        Text(model.label).Style({Font::System(13.0F), colors.on_surface})
            .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Tooltip(model.endpoint + " / " + model.connection.protocol)),
        Text(StringVariant::Format(::app::strings::ui_model_limit_details, token_display(limits.context_window),
            token_display(limits.max_input_tokens), token_display(limits.max_output_tokens)), TextRole::Label)
            .With(Foreground(colors.on_surface_variant)),
      }.With(Spacing(3.0F), Grow());
      std::vector<View> row{std::move(details)};
      if (edit_model && model.editable) row.push_back(ProvideEnvironment(secondary, Button(::app::strings::ui_edit_model)
          .OnClick([dialog, model, edit_model] { ShowEditModel(dialog, model, edit_model); }).Key("settings-edit-model/" + model.ref.id.value)));
      if (remove_model && model.editable) row.push_back(ProvideEnvironment(danger, Button(::app::strings::ui_remove_model)
          .OnClick([dialog, model, remove_model] {
            ShowPreviewDialog(dialog, DialogFactory{[model, remove_model](DialogContext context) {
              return RemoveModelDialog(std::move(context), model, remove_model);
            }});
          }).With(Enabled(!busy.Get())).Key("settings-remove-model/" + model.ref.id.value)));
      catalog.push_back(Row(std::move(row)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)).Key(model.ref.id.value));
    }
    content.push_back(SettingsPanel(std::move(catalog), colors).Key("settings-model-list"));
    content.push_back(Text(::app::strings::ui_model_roles).Style({Font::System(14.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})
        .With(Padding(EdgeInsets{.top = 6.0F})));
    content.push_back(SettingsPanel({
        SettingsRow(::app::strings::ui_daily_model, ::app::strings::ui_default_for_new_conversations,
            ModelRoleField(::app::strings::ui_daily_model, choices, ::app::strings::ui_automatic, draft, &PreviewSettings::daily_model).Key("settings-daily-model"),
            stack_fields, colors),
        SettingsRow(::app::strings::ui_image_understanding, ::app::strings::ui_choose_a_model_that_accepts_images,
            ModelRoleField(::app::strings::ui_image_understanding, vision, ::app::strings::ui_use_the_selected_chat_model, draft, &PreviewSettings::image_model)
                .Key("settings-image-model"), stack_fields, colors),
        SettingsRow(::app::strings::ui_image_generation, ::app::strings::ui_image_generation_help,
            ModelRoleField(::app::strings::ui_image_generation, generation, ::app::strings::ui_image_generation_off,
                draft, &PreviewSettings::image_generation_model).Key("settings-image-generation-model"), stack_fields, colors),
        SettingsRow(::app::strings::ui_auto_review_model, ::app::strings::ui_use_for_automatic_approval_review,
            ModelRoleField(::app::strings::ui_auto_review_model, choices, ::app::strings::ui_use_the_host_review_policy, draft, &PreviewSettings::review_model)
                .Key("settings-review-model"), stack_fields, colors),
    }, colors));
    break;
  }
  case SettingsSection::Personalization:
    content.push_back(SettingsPanel({
        SettingsRow(::app::strings::ui_reply_tone, ::app::strings::ui_choose_how_the_assistant_writes_its_replies,
            Select(tone_labels, static_cast<std::size_t>(draft->tone), [](const StringResource& label) { return Text(label); })
              .Label(::app::strings::ui_reply_tone).OnChanged([draft](std::size_t index) {
                auto value = draft.Get();
                value.tone = static_cast<ReplyTone>(index);
                draft = std::move(value);
              }).Key("settings-reply-tone"), stack_fields, colors),
        Column{
            Text(::app::strings::ui_personal_instructions).Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
            ProvideEnvironment(fields, TextField(instructions).Label(::app::strings::ui_personal_instructions)
                .Variant(TextFieldVariant::Outlined)
                .Placeholder(::app::strings::ui_add_preferences_the_assistant_should_follow_when)
                .LineLimits(TextFieldLineLimits::MultiLine(6, 12)).OnChanged([draft, instructions](const TextEditingValue& text) {
                  instructions = text;
                  auto value = draft.Get();
                  value.instructions = text.text;
                  draft = std::move(value);
                }).Key("settings-instructions")),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }, colors));
    break;
  case SettingsSection::Memory: {
    (void)memory_rev.Get();
    std::vector<View> memory_rows;
    memory_rows.push_back(Text(::app::strings::ui_memory_help, TextRole::Label)
        .With(Foreground(colors.on_surface_variant)));
    if (!memories) {
      memory_rows.push_back(Text(::app::strings::ui_memory_unavailable, TextRole::Label)
          .With(Foreground(colors.on_surface_variant)));
    } else {
      struct ScopeOption {
        std::optional<kit::WorkspaceId> workspace;
        StringVariant label;
        bool operator==(const ScopeOption&) const = default;
      };
      std::vector<ScopeOption> scopes{{std::nullopt, ::app::strings::ui_memory_scope_global}};
      std::map<kit::WorkspaceId, std::string> ws_names;
      if (workspaces) {
        for (const auto& folder : workspaces->Folders()) {
          std::string label = folder.browser_name;
          if (const auto native = folder.NativeFolder()) label = native->Name();
          else if (folder.ssh) label = folder.ssh->host + ":" + folder.ssh->root;
          if (label.empty()) label = folder.id.value;
          ws_names.emplace(folder.id, label);
          scopes.push_back({folder.id, StringVariant::Format(::app::strings::ui_memory_scope_workspace_0, label)});
        }
      }
      const auto clamped_scope = std::min(memory_scope_index.Get(), scopes.size() - 1);
      const std::array<std::pair<MemoryCategory, StringResource>, 4> cat_choices{{
          {MemoryCategory::Preference, ::app::strings::ui_memory_cat_preference},
          {MemoryCategory::Profile, ::app::strings::ui_memory_cat_profile},
          {MemoryCategory::Project, ::app::strings::ui_memory_cat_project},
          {MemoryCategory::Convention, ::app::strings::ui_memory_cat_convention},
      }};
      std::size_t cat_idx = 0;
      for (std::size_t i = 0; i < cat_choices.size(); ++i) {
        if (cat_choices[i].first == memory_category.Get()) { cat_idx = i; break; }
      }

      const auto add_memory = [memories, tasks, memory_text, memory_category, scopes, clamped_scope,
                               memory_busy, memory_rev, error] {
        if (memory_busy.Get()) return;
        const auto text = memory_text->text;
        if (text.find_first_not_of(" \t\r\n") == std::string::npos) return;
        memory_busy = true;
        error = "";
        const auto ws = scopes[clamped_scope].workspace;
        const auto cat = memory_category.Get();
        tasks.Launch([memories, text, cat, ws, memory_text, memory_busy, memory_rev, error]() -> Task<void> {
          auto res = co_await memories->SaveAsync(text, cat, ws);
          memory_busy = false;
          if (res.Succeeded()) {
            memory_text = TextEditingValue{};
            memory_rev = memory_rev.Get() + 1;
          } else {
            error = res.Error().message;
          }
        });
      };

      memory_rows.push_back(Column{
          Row{
              Select(cat_choices, cat_idx, [](const auto& c) { return Text(c.second); })
                  .Label(::app::strings::ui_memory_category)
                  .OnChanged([memory_category, cat_choices](std::size_t idx) {
                    if (idx < cat_choices.size()) memory_category = cat_choices[idx].first;
                  }).With(Grow(), Enabled(!memory_busy.Get())).Key("settings-memory-category"),
              Select(scopes, clamped_scope, [](const ScopeOption& opt) {
                return Text(opt.label).LineLimit(1).Overflow(TextOverflow::Ellipsis);
              }).Label(::app::strings::ui_memory_scope)
                  .OnChanged([memory_scope_index](std::size_t idx) { memory_scope_index = idx; })
                  .With(Grow(), Enabled(!memory_busy.Get())).Key("settings-memory-scope"),
          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
          ProvideEnvironment(fields, Row{
              TextField(memory_text).Label(::app::strings::ui_memory_add_placeholder)
                  .Variant(TextFieldVariant::Outlined)
                  .OnChanged([memory_text](const TextEditingValue& v) { memory_text = v; })
                  .OnSubmitted(add_memory)
                  .With(Enabled(!memory_busy.Get()), Grow()).Key("settings-memory-input"),
              ProvideEnvironment(secondary, Button(::app::strings::ui_memory_add).OnClick(add_memory)
                  .With(Enabled(!memory_busy.Get() &&
                      memory_text->text.find_first_not_of(" \t\r\n") != std::string::npos))
                  .Key("settings-memory-add")),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))),
      }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)));

      const auto items = memories->List();
      if (items.empty()) {
        memory_rows.push_back(Text(::app::strings::ui_memory_empty, TextRole::Label)
            .With(Foreground(colors.on_surface_variant)));
      } else {
        for (const auto& item : items) {
          std::string tag = std::string(MemoryCategoryId(item.category));
          if (item.workspace) {
            const auto found = ws_names.find(*item.workspace);
            tag += " \xc2\xb7 " + (found != ws_names.end() ? found->second : item.workspace->value);
          }
          memory_rows.push_back(Row{
              Column{
                  Row{
                      Text(tag, TextRole::Label)
                          .Style({Font::System(11.0F).WithWeight(FontWeight::Medium), colors.on_primary_container})
                          .With(Padding(EdgeInsets::Symmetric(7.0F, 2.0F)), CornerRadius(99.0F),
                              Background(colors.primary_container)),
                  },
                  Text(item.content).Style({Font::System(13.0F), item.enabled ? colors.on_surface : colors.on_surface_variant}),
              }.With(Spacing(5.0F), Grow(), CrossAlign(CrossAxisAlignment::Start)),
              Switch(item.enabled).OnChanged([memories, tasks, id = item.id, memory_busy, memory_rev, error](bool on) {
                if (memory_busy.Get()) return;
                memory_busy = true;
                tasks.Launch([memories, id, on, memory_busy, memory_rev, error]() -> Task<void> {
                  auto res = co_await memories->SetEnabledAsync(id, on);
                  memory_busy = false;
                  if (res.Succeeded()) memory_rev = memory_rev.Get() + 1;
                  else error = res.Error().message;
                });
              }).With(Enabled(!memory_busy.Get())).Key("memory-toggle-" + item.id),
              ProvideEnvironment(danger, Button(::app::strings::ui_memory_delete)
                  .OnClick([memories, tasks, id = item.id, memory_busy, memory_rev, error] {
                    if (memory_busy.Get()) return;
                    memory_busy = true;
                    tasks.Launch([memories, id, memory_busy, memory_rev, error]() -> Task<void> {
                      auto res = co_await memories->RemoveAsync(id);
                      memory_busy = false;
                      if (res.Succeeded()) memory_rev = memory_rev.Get() + 1;
                      else error = res.Error().message;
                    });
                  }).With(Enabled(!memory_busy.Get())).Key("memory-delete-" + item.id)),
          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center))
              .Key("memory-row-" + item.id));
        }
        memory_rows.push_back(Row{
            Spacer(),
            ProvideEnvironment(danger, Button(::app::strings::ui_memory_clear_all)
                .OnClick([memories, tasks, memory_busy, memory_rev, error] {
                  if (memory_busy.Get()) return;
                  memory_busy = true;
                  tasks.Launch([memories, memory_busy, memory_rev, error]() -> Task<void> {
                    auto res = co_await memories->ClearAsync();
                    memory_busy = false;
                    if (res.Succeeded()) memory_rev = memory_rev.Get() + 1;
                    else error = res.Error().message;
                  });
                }).With(Enabled(!memory_busy.Get())).Key("settings-memory-clear")),
        });
      }
    }
    content.push_back(SettingsPanel(std::move(memory_rows), colors));
    break;
  }
  case SettingsSection::Appearance:
    content.push_back(SettingsPanel({
        SettingsRow(::app::strings::ui_theme_brightness, ::app::strings::ui_applies_as_soon_as_you_save,
            Select(appearance_labels, static_cast<std::size_t>(draft->appearance), [](const StringResource& label) { return Text(label); })
              .Label(::app::strings::ui_theme_brightness).OnChanged([draft](std::size_t index) {
                auto value = draft.Get();
                value.appearance = static_cast<PreviewAppearance>(index);
                draft = std::move(value);
              }).Key("settings-theme"), stack_fields, colors),
        SettingsRow(::app::strings::ui_theme_palette, ::app::strings::ui_theme_palette_help,
            Select(palettes, static_cast<std::size_t>(draft->palette), [](const PaletteChoice& choice) {
                const auto light = PreviewTheme(choice.palette, ThemeBrightness::Light).colors;
                const auto dark = PreviewTheme(choice.palette, ThemeBrightness::Dark).colors;
                return Row{
                    Column{}.With(Frame{.width = 11.0F, .height = 11.0F}, CornerRadius(3.0F), Background(light.primary)),
                    Column{}.With(Frame{.width = 11.0F, .height = 11.0F}, CornerRadius(3.0F), Background(dark.primary)),
                    Text(choice.label),
                }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Semantics{.label = choice.label});
              }).Label(::app::strings::ui_theme_palette).OnChanged([draft](std::size_t index) {
                auto value = draft.Get();
                value.palette = palettes.at(index).palette;
                draft = std::move(value);
              }).Key("settings-palette"), stack_fields, colors),
    }, colors));
    break;
  case SettingsSection::Permissions: {
    const auto revise = [draft](PermissionMode mode) {
      auto value = draft.Get();
      value.file_access.mode = mode;
      draft = std::move(value);
    };
    constexpr std::array modes{PermissionMode::Ask, PermissionMode::AutoReview, PermissionMode::FullAccess};
    auto access = Select(modes, static_cast<std::size_t>(draft->file_access.mode),
            [](PermissionMode mode) { return Text(PermissionLabel(mode)); })
        .Label(::app::strings::ui_execution_mode).OnChanged([dialog, revise, current](std::size_t index) {
          const auto mode = static_cast<PermissionMode>(index);
          if (mode != PermissionMode::FullAccess || current->file_access.mode == mode) { revise(mode); return; }
          ShowPreviewDialog(dialog, DialogFactory{[revise](DialogContext dialog) {
            const auto color = UseTheme().colors;
            const auto style = UseEnvironment<ButtonStyle>();
            return PreviewFormDialog(::app::strings::ui_full_access_mode,
                Text(::app::strings::ui_execution_full_access_confirmation).With(Padding(EdgeInsets::Symmetric(20.0F, 14.0F))),
                Row{Spacer(), ProvideEnvironment(PreviewSecondaryButton(style, color),
                    Button(::app::strings::ui_cancel).OnClick([dialog] { dialog.Dismiss(); })),
                    ProvideEnvironment(PreviewPrimaryButton(style, color),
                    Button(::app::strings::ui_allow_full_access).OnClick([dialog, revise] {
                      revise(PermissionMode::FullAccess);
                      dialog.Dismiss();
                    }))}
                    .With(Spacing(8.0F)), color, 510.0F);
          }});
        }).With(Enabled(!busy.Get())).Key("settings-execution-mode");
    const auto add_directory = [draft, busy, error, tasks, picker] {
      if (busy.Get() || draft->file_access.directories.size() >= 64) return;
      busy = true;
      tasks.Launch([draft, busy, error, picker]() -> Task<void> {
        const auto picked = co_await picker->OpenDirectoryAsync(true);
        busy = false;
        if (!picked) co_return;
        const auto file = picked->AsFile();
        if (!file) co_return;
        auto directory = LocalDirectory(*file);
        if (!directory.Succeeded()) { error = directory.Error().message; co_return; }
        auto value = draft.Get();
        if (std::ranges::find(value.file_access.directories, directory.Value()) == value.file_access.directories.end())
          value.file_access.directories.push_back(std::move(directory).Value());
        draft = std::move(value);
      });
    };
    std::vector<View> rows{SettingsRow(::app::strings::ui_execution_mode, ::app::strings::ui_execution_mode_help,
        std::move(access), stack_fields, colors)};
    if (draft->file_access.mode != PermissionMode::FullAccess) {
      rows.push_back(SettingsActionRow(::app::strings::ui_authorized_directories, ::app::strings::ui_authorized_directories_help,
          ProvideEnvironment(secondary, Button(::app::strings::ui_add_directory).OnClick(add_directory)
              .With(Enabled(!busy.Get() && draft->file_access.directories.size() < 64)).Key("settings-add-authorized-directory")),
          stack_fields, colors));
      for (const auto& directory : draft->file_access.directories) {
        rows.push_back(Row{Text(directory).Style({Font::Monospace(12.5F), colors.on_surface})
                .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow(), Tooltip(directory)),
            ProvideEnvironment(danger, Button(::app::strings::ui_revoke_directory).OnClick([draft, directory] {
              auto value = draft.Get();
              std::erase(value.file_access.directories, directory);
              draft = std::move(value);
            }).With(Enabled(!busy.Get())))}
            .With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)).Key(directory));
      }
      rows.push_back(Column{
          Column{
              Text(::app::strings::ui_command_allowlist_title)
                  .Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
              Text(::app::strings::ui_command_allowlist_help)
                  .Style({Font::System(12.5F), colors.on_surface_variant}),
          }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
          SettingsToggleRow(::app::strings::ui_command_allowlist_git,
              Switch(draft->file_access.command_allowlist.allow_readonly_git)
                  .OnChanged([draft](bool on) {
                    auto value = draft.Get();
                    value.file_access.command_allowlist.allow_readonly_git = on;
                    draft = std::move(value);
                  }).With(Enabled(!busy.Get())).Key("settings-allowlist-git"), colors),
          SettingsToggleRow(::app::strings::ui_command_allowlist_build,
              Switch(draft->file_access.command_allowlist.allow_build_and_test)
                  .OnChanged([draft](bool on) {
                    auto value = draft.Get();
                    value.file_access.command_allowlist.allow_build_and_test = on;
                    draft = std::move(value);
                  }).With(Enabled(!busy.Get())).Key("settings-allowlist-build"), colors),
          Column{
              Text(::app::strings::ui_command_allowlist_custom_label)
                  .Style({Font::System(13.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
              ProvideEnvironment(fields, TextField(allowlist_prefixes)
                  .Label(::app::strings::ui_command_allowlist_custom_label)
                  .Variant(TextFieldVariant::Outlined)
                  .Placeholder(::app::strings::ui_command_allowlist_custom_placeholder)
                  .LineLimits(TextFieldLineLimits::MultiLine(3, 6))
                  .OnChanged([draft, allowlist_prefixes](const TextEditingValue& next) {
                    allowlist_prefixes = next;
                    auto value = draft.Get();
                    value.file_access.command_allowlist.custom_prefixes = SplitAllowlistLines(next.text);
                    draft = std::move(value);
                  }).With(Enabled(!busy.Get())).Key("settings-allowlist-custom")),
          }.With(Spacing(6.0F), Padding(EdgeInsets{.top = 4.0F}), CrossAlign(CrossAxisAlignment::Stretch)),
      }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))
          .Key("settings-command-allowlist"));
    }
    content.push_back(SettingsPanel(std::move(rows), colors).Key("settings-file-access"));
    break;
  }
  case SettingsSection::Skills: {
    static_cast<void>(extensions_changed.Get());
    const auto import = [imported_skills, runtime, picker, tasks, busy, error, extensions_changed] {
      if (!imported_skills || !picker || busy.Get()) return;
      busy = true;
      error = "";
      tasks.Launch([imported_skills, runtime, picker, busy, error, extensions_changed]() -> Task<void> {
        const auto picked = co_await picker->OpenDirectoryAsync();
        if (picked) {
          if (const auto folder = picked->AsFile()) {
            auto result = co_await imported_skills->Import(*folder);
            if (result.Succeeded()) result = co_await runtime->RefreshAccessAsync();
            if (!result.Succeeded()) error = result.Error().message;
            extensions_changed = extensions_changed.Get() + 1;
          }
        }
        busy = false;
      });
    };
    content.push_back(SettingsPanel({
        SettingsActionRow(::app::strings::ui_skills, ::app::strings::ui_skill_import_help,
            ProvideEnvironment(secondary, Button(::app::strings::ui_skill_import).OnClick(import)
                .With(Enabled(imported_skills && picker && picker->CanOpenDirectories() && !busy.Get())))
                .Key("settings-import-skill"),
            stack_fields, colors),
        Column{Text(::app::strings::ui_release_presentation).Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
            Text(::app::strings::ui_skill_builtin, TextRole::Label)
            .With(Foreground(colors.on_surface_variant))}
            .With(Spacing(3.0F)),
    }, colors));
    if (!imported_skills) break;
    std::vector<View> rows;
    for (const auto& entry : imported_skills->Entries()) {
      rows.push_back(SettingsActionRow(entry.summary.name, entry.summary.description,
          Switch(entry.enabled)
              .OnChanged([imported_skills, runtime, id = entry.summary.ref.id, tasks, busy, error, extensions_changed](bool on) {
                if (busy.Get()) return;
                busy = true;
                error = "";
                tasks.Launch([imported_skills, runtime, id, busy, error, extensions_changed, on]() -> Task<void> {
                  auto result = co_await imported_skills->SetEnabled(id, on);
                  if (result.Succeeded()) result = co_await runtime->RefreshAccessAsync();
                  if (!result.Succeeded()) error = result.Error().message;
                  extensions_changed = extensions_changed.Get() + 1;
                  busy = false;
                });
              }).With(Enabled(!busy.Get())), stack_fields, colors).Key(entry.summary.ref.id.value));
    }
    if (!rows.empty()) content.push_back(SettingsPanel(std::move(rows), colors).Key("settings-imported-skills"));
    break;
  }
  case SettingsSection::Mcp: {
    static_cast<void>(extensions_changed.Get());
    const auto open = [dialog, draft](McpServer server) {
      ShowPreviewDialog(dialog, DialogFactory{[server = std::move(server), draft](DialogContext context) {
        return McpServerDialog(std::move(context), server, draft);
      }});
    };
    std::vector<View> rows{SettingsActionRow(::app::strings::ui_mcp, ::app::strings::ui_mcp_help,
        ProvideEnvironment(secondary, Button(::app::strings::ui_mcp_add).OnClick([open] {
          open({.id = kit::NewCommandId().value});
        }).With(Enabled(mcp && !busy.Get() && draft->mcp_servers.size() < 12))).Key("settings-add-mcp"),
        stack_fields, colors)};
    std::string default_workspace_dir;
    if (workspaces) {
      for (const auto& folder : workspaces->Folders()) {
        if (const auto native = folder.NativeFolder()) {
          default_workspace_dir = native->Path();
          break;
        }
      }
    }
    auto tpl_chip_style = UseEnvironment<ChipStyle>();
    tpl_chip_style.normal.background = colors.surface_container_high;
    tpl_chip_style.normal.border = Border{PreviewHairline(colors), 1.0F};
    tpl_chip_style.label_style = {Font::System(12.5F).WithWeight(FontWeight::Medium), colors.on_surface};
    tpl_chip_style.normal.corner_radii = CornerRadii{8.0F};
    tpl_chip_style.minimum_height = 30.0F;
    tpl_chip_style.padding = EdgeInsets::Symmetric(10.0F, 4.0F);
    tpl_chip_style.icon_size = 13.0F;
    tpl_chip_style.icon_spacing = 5.0F;
    tpl_chip_style.indication = PreviewRowIndication(theme, 8.0F);
    std::vector<View> template_buttons;
    for (const auto& tpl : BuiltinMcpTemplates()) {
      const std::string tip = std::string(tpl.description) + "\n" + std::string(tpl.setup_hint);
      template_buttons.push_back(ProvideEnvironment(tpl_chip_style,
          Chip(::app::images::add, std::string(tpl.name))
              .OnClick([open, id = std::string(tpl.id), default_workspace_dir] {
                open(InstantiateMcpTemplate(id, kit::NewCommandId().value, default_workspace_dir));
              })
              .With(Enabled(mcp && !busy.Get() && draft->mcp_servers.size() < 12), Tooltip(tip))
              .Key("settings-mcp-template-" + std::string(tpl.id))));
    }
    rows.push_back(Column{
        Text(::app::strings::ui_mcp_templates)
            .Style({Font::System(13.5F).WithWeight(FontWeight::Medium), colors.on_surface}),
        Text(::app::strings::ui_mcp_templates_help)
            .Style({Font::System(12.5F), colors.on_surface_variant}),
        Flow(std::move(template_buttons)).With(Spacing(6.0F)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch))
        .Key("settings-mcp-templates"));
    for (const auto& server : draft->mcp_servers) {
      const auto status = mcp ? mcp->ConnectionStatus(server) : std::nullopt;
      const auto status_text = !server.enabled ? StringVariant{::app::strings::ui_extension_disabled} :
#ifndef _WIN32
          server.program ? StringVariant{::app::strings::ui_mcp_stdio_windows} :
#endif
          !status ? StringVariant{::app::strings::ui_mcp_pending_restart} :
          status->error.empty() ? StringVariant::Format(::app::strings::ui_mcp_tools_available, std::to_string(status->tools)) :
          StringVariant{status->error};
      const auto change = [draft, id = server.id](std::optional<bool> enabled) {
        auto value = draft.Get();
        const auto found = std::ranges::find(value.mcp_servers, id, &McpServer::id);
        if (found == value.mcp_servers.end()) return;
        if (enabled) found->enabled = *enabled;
        else value.mcp_servers.erase(found);
        draft = std::move(value);
      };
      std::vector<View> mcp_left_actions{
          ProvideEnvironment(secondary, Button(::app::strings::ui_mcp_edit).OnClick([open, server] { open(server); })),
          ProvideEnvironment(secondary, Button(::app::strings::ui_mcp_refresh).OnClick([mcp, id = server.id, tasks, busy, error, extensions_changed] {
            if (!mcp || busy.Get()) return;
            busy = true;
            error = "";
            tasks.Launch([mcp, id, busy, error, extensions_changed]() -> Task<void> {
              auto refreshed = co_await mcp->Refresh(id);
              if (!refreshed.Succeeded()) error = refreshed.Error().message;
              extensions_changed = extensions_changed.Get() + 1;
              busy = false;
            });
          }).With(Enabled(status.has_value() && server.enabled))),
      };
#ifdef _WIN32
      if (!server.oauth_client_id.empty()) {
        mcp_left_actions.push_back(ProvideEnvironment(secondary, Button(::app::strings::ui_mcp_sign_in).OnClick([mcp, id = server.id, tasks, busy, error, extensions_changed] {
          if (!mcp || busy.Get()) return;
          busy = true;
          error = "";
          tasks.Launch([mcp, id, busy, error, extensions_changed]() -> Task<void> {
            auto result = co_await mcp->Authorize(id);
            if (!result.Succeeded()) error = result.Error().message;
            extensions_changed = extensions_changed.Get() + 1;
            busy = false;
          });
        }).With(Enabled(status.has_value() && server.enabled))));
      }
#endif
      rows.push_back(Column{
          Row{
              Column{
                  Text(server.name).Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
                  Text(server.program ? server.program->executable : server.url, TextRole::Label)
                      .Style({Font::Monospace(12.0F), colors.on_surface_variant})
                      .LineLimit(1).Overflow(TextOverflow::Ellipsis),
                  Text(status_text, TextRole::Label)
                      .With(Foreground(status && !status->error.empty() ? colors.error : colors.on_surface_variant)),
              }.With(Spacing(3.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
              Switch(server.enabled).OnChanged([change](bool enabled) { change(enabled); })
                  .With(Enabled(!busy.Get())),
          }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Start)),
          Row{
              Flow(std::move(mcp_left_actions)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)).With(Grow()),
              ProvideEnvironment(danger, Button(::app::strings::ui_mcp_remove).OnClick([change] { change({}); })),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Enabled(!busy.Get())),
      }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key(server.id));
    }
    content.push_back(SettingsPanel(std::move(rows), colors).Key("settings-mcp-servers"));
    break;
  }
  case SettingsSection::WebSearch: {
    const auto provider = draft->web_search.provider;
    const auto endpoint_placeholder = provider == WebSearchProviderKind::Tavily
        ? std::string("https://api.tavily.com/search")
        : provider == WebSearchProviderKind::Searxng
        ? std::string("https://searx.example.com/search")
        : std::string("https://api.search.brave.com/res/v1/web/search");
    std::vector<View> rows{
        SettingsRow(::app::strings::ui_web_search_provider, ::app::strings::ui_web_search_provider_help,
            Select(web_search_provider_labels, static_cast<std::size_t>(provider),
                [](const StringResource& label) { return Text(label); })
                .Label(::app::strings::ui_web_search_provider)
                .OnChanged([draft](std::size_t index) {
                  auto value = draft.Get();
                  value.web_search.provider = static_cast<WebSearchProviderKind>(index);
                  draft = std::move(value);
                }).With(Enabled(!busy.Get())).Key("settings-web-search-provider"),
            stack_fields, colors),
    };
    if (provider != WebSearchProviderKind::Off) {
      rows.push_back(SettingsRow(::app::strings::ui_web_search_endpoint, ::app::strings::ui_web_search_endpoint_help,
          ProvideEnvironment(fields, TextField(web_endpoint).Label(::app::strings::ui_web_search_endpoint)
              .Variant(TextFieldVariant::Outlined).Placeholder(endpoint_placeholder)
              .LineLimits(TextFieldLineLimits::SingleLine()).OnChanged([draft, web_endpoint](const TextEditingValue& next) {
                web_endpoint = next;
                auto value = draft.Get();
                value.web_search.endpoint = next.text;
                draft = std::move(value);
              }).With(Enabled(!busy.Get())).Key("settings-web-search-endpoint")),
          stack_fields, colors));
      rows.push_back(SettingsRow(::app::strings::ui_web_search_api_key, ::app::strings::ui_web_search_api_key_help,
          ProvideEnvironment(fields, TextField(web_key).Label(::app::strings::ui_web_search_api_key)
              .Variant(TextFieldVariant::Outlined).Placeholder(::app::strings::ui_web_search_api_key_placeholder)
              .LineLimits(TextFieldLineLimits::SingleLine()).OnChanged([draft, web_key](const TextEditingValue& next) {
                web_key = next;
                auto value = draft.Get();
                value.web_search.api_key = next.text;
                draft = std::move(value);
              }).With(Enabled(!busy.Get())).Key("settings-web-search-key")),
          stack_fields, colors));
    }
    content.push_back(SettingsPanel(std::move(rows), colors).Key("settings-web-search"));
    break;
  }
  case SettingsSection::Storage: {
    std::vector<View> storage_rows{
        Column{
            Text(::app::strings::ui_preview_data_folder).Style({Font::System(14.0F).WithWeight(FontWeight::Medium), colors.on_surface}),
            Text(file.ParentPath().value_or(std::string{})).Style({Font::Monospace(12.5F), colors.on_surface_variant}),
        }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    };
    if (transfer.export_bundle || transfer.apply_bundle) {
      const auto exported_text = UseString(::app::strings::ui_config_exported);
      const auto run_config_export = [export_bundle = transfer.export_bundle, picker, tasks, transfer_busy,
                                      include_secrets, transfer_notice, error, exported_text] {
        if (transfer_busy.Get() || !export_bundle || !picker || !picker->CanSaveFiles()) return;
        transfer_busy = true;
        error = "";
        transfer_notice = "";
        const SettingsExportOptions opts{
            .include_secrets = include_secrets.Get(),
            .include_local_paths = include_secrets.Get(),
        };
        tasks.Launch([export_bundle, picker, opts, transfer_busy, transfer_notice, error, exported_text]() -> Task<void> {
          auto prepared = co_await export_bundle(opts);
          if (!prepared.Succeeded()) {
            error = prepared.Error().message;
            transfer_busy = false;
            co_return;
          }
          auto source = std::move(prepared).Value();
          const bool saved = (co_await picker->SaveFileAsync(source, {
              .suggested_name = "ganwork-settings.ganwork",
              .filter = {
                  .name = "GanWork Configuration",
                  .extensions = {std::string(GanWorkConfigExtension)},
                  .content_types = {std::string(GanWorkConfigMimeType)},
              },
          })).saved;
          static_cast<void>(co_await source.DeleteAsync());
          if (saved) transfer_notice = exported_text;
          transfer_busy = false;
        });
      };
      const auto run_config_import = [apply_bundle = transfer.apply_bundle, picker, dialog, tasks, transfer_busy,
                                      transfer_notice, error] {
        if (transfer_busy.Get() || !apply_bundle || !picker || !picker->CanOpenFiles()) return;
        transfer_busy = true;
        error = "";
        transfer_notice = "";
        tasks.Launch([apply_bundle, picker, dialog, transfer_busy, transfer_notice, error]() -> Task<void> {
          auto selected = co_await picker->OpenFileAsync({
              .name = "GanWork Configuration",
              .extensions = {std::string(GanWorkConfigExtension), "json"},
              .content_types = {std::string(GanWorkConfigMimeType), "application/json"},
          });
          if (!selected) {
            transfer_busy = false;
            co_return;
          }
          auto raw = co_await selected->ReadStringAsync();
          if (!raw.Succeeded()) {
            error = raw.Error().message;
            transfer_busy = false;
            co_return;
          }
          auto parsed = ParseSettingsBundle(raw.Value());
          transfer_busy = false;
          if (!parsed.Succeeded()) {
            error = parsed.Error().message;
            co_return;
          }
          const std::string name = selected->Name();
          ShowPreviewDialog(dialog, DialogFactory{[name, bundle = std::move(parsed).Value(), apply_bundle, transfer_notice](
              DialogContext context) {
            return SettingsImportDialog(std::move(context), name, bundle, apply_bundle,
                [transfer_notice](std::string summary) { transfer_notice = std::move(summary); });
          }});
        });
      };

      std::vector<View> transfer_controls;
      if (transfer.export_bundle) {
        transfer_controls.push_back(Button(transfer_busy.Get()
                ? ::app::strings::ui_config_exporting : ::app::strings::ui_config_export)
            .OnClick(run_config_export)
            .With(Enabled(!transfer_busy.Get() && !busy.Get() && picker && picker->CanSaveFiles()))
            .Key("settings-export-config"));
      }
      if (transfer.apply_bundle) {
        transfer_controls.push_back(Button(::app::strings::ui_config_import)
            .OnClick(run_config_import)
            .With(Enabled(!transfer_busy.Get() && !busy.Get() && picker && picker->CanOpenFiles()))
            .Key("settings-import-config"));
      }
      std::vector<View> transfer_block{
          SettingsActionRow(::app::strings::ui_config_transfer, ::app::strings::ui_config_transfer_help,
              ProvideEnvironment(secondary, Row(std::move(transfer_controls)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))),
              stack_fields, colors),
          SettingsToggleRow(::app::strings::ui_config_include_secrets,
              Switch(include_secrets.Get())
                  .OnChanged([include_secrets](bool checked) { include_secrets = checked; })
                  .With(Enabled(!transfer_busy.Get() && !busy.Get())).Key("settings-export-include-secrets"), colors),
      };
      if (include_secrets.Get()) {
        transfer_block.push_back(Text(::app::strings::ui_config_secrets_warning, TextRole::Label)
            .With(Foreground(colors.error)));
      }
      if (!transfer_notice->empty()) {
        transfer_block.push_back(Text(transfer_notice.Get(), TextRole::Label)
            .With(Foreground(colors.on_surface_variant)).Key("settings-transfer-result"));
      }
      storage_rows.push_back(Column(std::move(transfer_block))
          .With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }
#ifdef _WIN32
    {
      const auto assoc_done = UseString(::app::strings::ui_config_file_assoc_done);
      const auto register_assoc = [assoc_registered, transfer_notice, error, assoc_done] {
        error = "";
        auto result = RegisterWindowsGanWorkFileAssociation();
        if (result.Succeeded()) {
          assoc_registered = true;
          transfer_notice = assoc_done;
        } else {
          error = result.Error().message;
        }
      };
      storage_rows.push_back(SettingsActionRow(::app::strings::ui_config_file_assoc, ::app::strings::ui_config_file_assoc_help,
          ProvideEnvironment(secondary, Button(assoc_registered.Get()
                  ? ::app::strings::ui_config_file_assoc_registered
                  : ::app::strings::ui_config_file_assoc_register)
              .OnClick(register_assoc).With(Enabled(!busy.Get())).Key("settings-register-file-assoc")),
          stack_fields, colors));
    }
#endif
    if (export_diagnostics) {
      const auto run_export = [export_diagnostics, tasks, diagnostics_busy, diagnostics_exported, error] {
        if (diagnostics_busy.Get()) return;
        diagnostics_busy = true;
        error = "";
        tasks.Launch([export_diagnostics, diagnostics_busy, diagnostics_exported, error]() -> Task<void> {
          auto result = co_await export_diagnostics();
          if (result.Succeeded()) {
            diagnostics_exported = result.Value();
          } else {
            error = result.Error().message;
          }
          diagnostics_busy = false;
        });
      };
      storage_rows.push_back(SettingsActionRow(::app::strings::ui_diagnostics, ::app::strings::ui_diagnostics_help,
          ProvideEnvironment(secondary, Button(diagnostics_busy.Get()
                  ? ::app::strings::ui_exporting_diagnostics : ::app::strings::ui_export_diagnostics)
              .OnClick(run_export).With(Enabled(!diagnostics_busy.Get() && !busy.Get())).Key("settings-export-diagnostics")),
          stack_fields, colors));
      if (!diagnostics_exported->empty()) {
        storage_rows.push_back(Text(StringVariant::Format(::app::strings::ui_diagnostics_exported_0, diagnostics_exported.Get()),
                TextRole::Label).With(Foreground(colors.on_surface_variant))
            .Key("settings-diagnostics-result"));
      }
    }
    content.push_back(SettingsPanel(std::move(storage_rows), colors));
    break;
  }
  }

  const auto gutter = compact ? 14.0F : 24.0F;
  const auto settings_lane = [gutter](View view) {
    return Row{Column{std::move(view)}.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))}
        .With(Padding(EdgeInsets::Symmetric(gutter, 0.0F)), CrossAlign(CrossAxisAlignment::Stretch));
  };
  auto content_area = ScrollView(settings_lane(Column(std::move(content)).With(Spacing(16.0F),
      CrossAlign(CrossAxisAlignment::Stretch), Padding(EdgeInsets{.top = 20.0F, .bottom = 28.0F})).Key("settings-content")))
      .FillViewport().With(Grow(), ScrollBar()).Key("settings-scroll");
  const auto primary = PreviewPrimaryButton(UseEnvironment<ButtonStyle>(), colors);
  auto status = !error->empty() ? Text(error.Get()).With(Foreground(colors.error)).With(Grow())
      : pending_restart ? Text(::app::strings::ui_restart_preview_to_apply_model_roles_and, TextRole::Label)
          .With(Foreground(colors.on_surface_variant)).With(Grow()) : View(Spacer().With(Grow()));
  return CenteredSettingsLane{
      Column{
          settings_lane(Column{
              Row{PreviewBackAction(::app::strings::ui_back_to_conversations, std::move(close), theme).Key("close-settings"),
                  Text(::app::strings::ui_settings, TextRole::Title)
                      .Style({Font::System(20.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}).With(Grow()).Key("settings-title"),
              }.With(Padding(EdgeInsets{.top = 18.0F, .bottom = 12.0F}), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
              Flow(std::move(links)).With(Spacing(6.0F), Padding(EdgeInsets{.bottom = 14.0F})),
          }.With(CrossAlign(CrossAxisAlignment::Stretch))),
          ProvideEnvironment(DividerStyle{PreviewHairline(colors)},
              Divider().With(Padding(EdgeInsets::Symmetric(gutter, 0.0F)))),
          std::move(content_area),
          ProvideEnvironment(DividerStyle{PreviewHairline(colors)},
              Divider().With(Padding(EdgeInsets::Symmetric(gutter, 0.0F)))),
          settings_lane(Row{std::move(status), ProvideEnvironment(primary, Button(busy.Get() ? ::app::strings::ui_saving : ::app::strings::ui_save_settings)
                  .OnClick(save).With(Enabled(!busy.Get() && draft.Get() != current.Get()))).Key("settings-save"),
          }.With(Padding(EdgeInsets::Symmetric(0.0F, 14.0F)), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center))),
      }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Grow(), Background(colors.surface)).Key("preview-settings");
}

} // namespace agentkit_preview
