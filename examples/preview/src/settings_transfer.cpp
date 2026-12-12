#include "settings_transfer.h"

#include "preview_theme.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <set>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace agentkit_preview {
namespace {

namespace kit = huxerui::agentkit;
using Json = nlohmann::json;

constexpr std::size_t max_bundle_bytes = 2U << 20;
constexpr std::size_t max_instruction_bytes = 4096;
constexpr std::size_t max_key_bytes = 4096;

std::string CurrentUtcIso8601() {
  const auto now = std::chrono::system_clock::now();
  const auto time = std::chrono::system_clock::to_time_t(now);
  std::tm utc{};
#ifdef _WIN32
  gmtime_s(&utc, &time);
#else
  gmtime_r(&time, &utc);
#endif
  std::ostringstream out;
  out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
  return out.str();
}

std::string_view AppearanceId(PreviewAppearance appearance) {
  switch (appearance) {
  case PreviewAppearance::Dark: return "dark";
  case PreviewAppearance::Light: return "light";
  case PreviewAppearance::System: return "system";
  }
  return "dark";
}

PreviewAppearance ParseAppearance(std::string_view id) {
  if (id == "light") return PreviewAppearance::Light;
  if (id == "system") return PreviewAppearance::System;
  if (id == "dark" || id.empty()) return PreviewAppearance::Dark;
  throw std::invalid_argument("Unsupported appearance value.");
}

std::string_view PaletteId(PreviewPalette palette) {
  switch (palette) {
  case PreviewPalette::Graphite: return "graphite";
  case PreviewPalette::Indigo: return "indigo";
  case PreviewPalette::Forest: return "forest";
  case PreviewPalette::Sandstone: return "sandstone";
  }
  return "graphite";
}

PreviewPalette ParsePalette(std::string_view id) {
  if (id == "indigo") return PreviewPalette::Indigo;
  if (id == "forest") return PreviewPalette::Forest;
  if (id == "sandstone") return PreviewPalette::Sandstone;
  return PreviewPalette::Graphite;
}

std::string_view ToneId(ReplyTone tone) {
  switch (tone) {
  case ReplyTone::Default: return "default";
  case ReplyTone::Concise: return "concise";
  case ReplyTone::Friendly: return "friendly";
  case ReplyTone::Formal: return "formal";
  }
  return "default";
}

ReplyTone ParseTone(std::string_view id) {
  if (id == "concise") return ReplyTone::Concise;
  if (id == "friendly") return ReplyTone::Friendly;
  if (id == "formal") return ReplyTone::Formal;
  if (id == "default" || id.empty()) return ReplyTone::Default;
  throw std::invalid_argument("Unsupported reply tone value.");
}

std::string_view PermissionModeId(PermissionMode mode) {
  switch (mode) {
  case PermissionMode::Ask: return "ask";
  case PermissionMode::AutoReview: return "auto-review";
  case PermissionMode::FullAccess: return "full-access";
  }
  return "ask";
}

PermissionMode ParsePermissionMode(std::string_view id) {
  if (id == "auto-review") return PermissionMode::AutoReview;
  if (id == "full-access") return PermissionMode::FullAccess;
  if (id == "ask" || id.empty()) return PermissionMode::Ask;
  throw std::invalid_argument("Unsupported execution permission mode.");
}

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

std::string_view StrengthId(ModelStrength value) {
  switch (value) {
  case ModelStrength::Strong: return "strong";
  case ModelStrength::Typical: return "typical";
  case ModelStrength::Unknown: return "unknown";
  }
  return "unknown";
}

ModelStrength ParseStrength(std::string_view id) {
  if (id == "strong") return ModelStrength::Strong;
  if (id == "typical") return ModelStrength::Typical;
  return ModelStrength::Unknown;
}

void WriteApiKeyField(Json& target, const std::string& raw_key, bool include_secrets) {
  const auto key = TrimModelField(raw_key);
  if (key.empty()) return;
  const auto env = ModelKeyEnvironment(key);
  if (!env.empty()) {
    target["api_key_reference"] = "${" + env + "}";
  } else if (include_secrets) {
    target["api_key"] = key;
  }
}

std::string ReadApiKeyField(const Json& source) {
  if (const auto ref = source.find("api_key_reference"); ref != source.end() && ref->is_string()) {
    const auto value = TrimModelField(ref->get<std::string>());
    if (!value.empty()) {
      if (ModelKeyEnvironment(value).empty()) throw std::invalid_argument("Invalid environment variable reference.");
      return value;
    }
  }
  if (const auto raw = source.find("api_key"); raw != source.end() && raw->is_string()) {
    auto value = TrimModelField(raw->get<std::string>());
    if (value.size() > max_key_bytes || value.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos) {
      throw std::invalid_argument("Invalid API key value.");
    }
    return value;
  }
  return {};
}

std::optional<std::string> ReadOptionalId(const Json& object, const char* key) {
  const auto it = object.find(key);
  if (it == object.end() || it->is_null()) return {};
  if (!it->is_string()) throw std::invalid_argument("Invalid model role identifier.");
  auto value = TrimModelField(it->get<std::string>());
  if (value.empty()) return {};
  return value;
}

} // namespace

bool IsGanWorkConfigFileName(std::string_view name) {
  constexpr std::string_view suffix = ".ganwork";
  if (name.size() < suffix.size()) return false;
  const auto tail = name.substr(name.size() - suffix.size());
  return std::ranges::equal(tail, suffix, [](char a, char b) {
    const auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch; };
    return lower(a) == b;
  });
}

std::string SerializeSettingsBundle(const PreviewSettings& settings,
    const std::vector<ExportedModelProfile>& models, const SettingsExportOptions& options) {
  auto model_list = Json::array();
  for (const auto& entry : models) {
    Json item{
        {"profile_id", entry.profile_id},
        {"model", entry.profile.model},
        {"base_url", entry.profile.base_url},
        {"protocol", entry.profile.protocol},
        {"provider", entry.profile.provider},
        {"image_input", entry.profile.image_input},
        {"file_input", entry.profile.file_input},
        {"reasoning_summary", entry.profile.reasoning_summary},
        {"strengths", {
            {"code", StrengthId(entry.profile.strengths.code)},
            {"reasoning", StrengthId(entry.profile.strengths.reasoning)},
            {"vision", StrengthId(entry.profile.strengths.vision)},
        }},
    };
    if (entry.profile.limits.context_window) item["context_window"] = *entry.profile.limits.context_window;
    if (entry.profile.limits.max_input_tokens) item["max_input_tokens"] = *entry.profile.limits.max_input_tokens;
    if (entry.profile.limits.max_output_tokens) item["max_output_tokens"] = *entry.profile.limits.max_output_tokens;
    WriteApiKeyField(item, entry.profile.api_key, options.include_secrets);
    model_list.push_back(std::move(item));
  }

  auto mcp_list = Json::array();
  for (const auto& server : settings.mcp_servers) {
    if (server.program && !options.include_local_paths) continue;
    Json record{
        {"id", server.id},
        {"name", server.name},
        {"enabled", server.enabled},
        {"legacy", server.legacy},
    };
    if (server.program) {
      record["program"] = {
          {"executable", server.program->executable},
          {"arguments", server.program->arguments},
          {"directory", server.program->directory},
      };
    } else {
      record["url"] = server.url;
      if (!server.token_reference.empty()) record["token_reference"] = server.token_reference;
      if (!server.oauth_client_id.empty()) record["oauth_client_id"] = server.oauth_client_id;
    }
    mcp_list.push_back(std::move(record));
  }

  Json web_search{
      {"provider", WebSearchProviderId(settings.web_search.provider)},
      {"endpoint", TrimModelField(settings.web_search.endpoint)},
  };
  WriteApiKeyField(web_search, settings.web_search.api_key, options.include_secrets);

  Json file_access{
      {"mode", PermissionModeId(settings.file_access.mode)},
      {"directories", options.include_local_paths ? Json(settings.file_access.directories) : Json::array()},
      {"command_allowlist", {
          {"allow_readonly_git", settings.file_access.command_allowlist.allow_readonly_git},
          {"allow_build_and_test", settings.file_access.command_allowlist.allow_build_and_test},
          {"custom_prefixes", NormalizeAllowlistPrefixes(settings.file_access.command_allowlist.custom_prefixes)},
      }},
  };

  Json roles = Json::object();
  if (settings.daily_model) roles["daily"] = settings.daily_model->id.value;
  if (settings.image_model) roles["image"] = settings.image_model->id.value;
  if (settings.review_model) roles["review"] = settings.review_model->id.value;
  if (settings.image_generation_model) roles["image_generation"] = settings.image_generation_model->id.value;

  Json document{
      {"format", GanWorkConfigFormat},
      {"schema_version", GanWorkConfigSchemaVersion},
      {"kind", "settings"},
      {"exported_at", CurrentUtcIso8601()},
      {"includes_secrets", options.include_secrets},
      {"includes_local_paths", options.include_local_paths},
      {"models", std::move(model_list)},
      {"model_roles", std::move(roles)},
      {"settings", {
          {"appearance", AppearanceId(settings.appearance)},
          {"palette", PaletteId(settings.palette)},
          {"tone", ToneId(settings.tone)},
          {"instructions", settings.instructions},
          {"file_access", std::move(file_access)},
          {"web_search", std::move(web_search)},
          {"mcp_servers", std::move(mcp_list)},
      }},
  };
  return document.dump(2) + "\n";
}

kit::AgentResult<SettingsBundle> ParseSettingsBundle(std::string_view raw) {
  using Result = kit::AgentResult<SettingsBundle>;
  if (raw.empty() || raw.size() > max_bundle_bytes) {
    return Result::Failure({.code = kit::ErrorCode::InvalidArgument,
        .message = "The GanWork configuration file is empty or exceeds the 2 MiB limit."});
  }
  try {
    const auto doc = Json::parse(raw);
    if (!doc.is_object()) throw std::invalid_argument("The configuration root must be a JSON object.");
    if (doc.value("format", std::string{}) != GanWorkConfigFormat) {
      throw std::invalid_argument("This file is not a valid GanWork configuration (.ganwork).");
    }
    const int version = doc.value("schema_version", 0);
    if (version != GanWorkConfigSchemaVersion) {
      throw std::invalid_argument("This GanWork configuration version is not supported.");
    }
    if (doc.value("kind", std::string{}) != "settings") {
      throw std::invalid_argument("Unsupported GanWork configuration kind.");
    }

    SettingsBundle bundle;
    bundle.exported_at = doc.value("exported_at", std::string{});
    bundle.includes_secrets = doc.value("includes_secrets", false);
    bundle.includes_local_paths = doc.value("includes_local_paths", false);

    if (const auto models_it = doc.find("models"); models_it != doc.end()) {
      if (!models_it->is_array() || models_it->size() > 64) {
        throw std::invalid_argument("Invalid models list in GanWork configuration.");
      }
      for (const auto& entry : *models_it) {
        if (!entry.is_object()) throw std::invalid_argument("Invalid model entry.");
        const auto read_limit = [&](const char* name) -> std::optional<std::uint64_t> {
          const auto it = entry.find(name);
          if (it == entry.end() || it->is_null()) return {};
          if (!it->is_number_unsigned()) throw std::invalid_argument("Invalid model token limit.");
          const auto value = it->get<std::uint64_t>();
          return value ? std::optional{value} : std::nullopt;
        };
        const auto strengths = entry.value("strengths", Json::object());
        ModelProfileInput profile{
            .model = TrimModelField(entry.at("model").get<std::string>()),
            .base_url = TrimModelField(entry.at("base_url").get<std::string>()),
            .protocol = TrimModelField(entry.at("protocol").get<std::string>()),
            .provider = TrimModelField(entry.at("provider").get<std::string>()),
            .api_key = ReadApiKeyField(entry),
            .image_input = entry.value("image_input", false),
            .file_input = entry.value("file_input", false),
            .reasoning_summary = entry.value("reasoning_summary", false),
            .limits = {read_limit("context_window"), read_limit("max_input_tokens"), read_limit("max_output_tokens")},
            .strengths = {
                ParseStrength(strengths.value("code", std::string{})),
                ParseStrength(strengths.value("reasoning", std::string{})),
                ParseStrength(strengths.value("vision", std::string{})),
            },
        };
        while (profile.base_url.ends_with('/')) profile.base_url.pop_back();
        if (profile.model.empty() || profile.base_url.empty() || profile.provider.empty()) {
          throw std::invalid_argument("Model entry is missing model, provider, or base_url.");
        }
        if (!profile.api_key.empty() && ModelKeyEnvironment(profile.api_key).empty()) {
          bundle.includes_secrets = true;
        }
        bundle.models.push_back({entry.value("profile_id", std::string{}), std::move(profile)});
      }
    }

    if (const auto roles_it = doc.find("model_roles"); roles_it != doc.end() && roles_it->is_object()) {
      bundle.daily_model_id = ReadOptionalId(*roles_it, "daily");
      bundle.image_model_id = ReadOptionalId(*roles_it, "image");
      bundle.review_model_id = ReadOptionalId(*roles_it, "review");
      bundle.image_generation_model_id = ReadOptionalId(*roles_it, "image_generation");
    }

    const auto settings_it = doc.find("settings");
    if (settings_it == doc.end() || !settings_it->is_object()) {
      throw std::invalid_argument("Missing settings object in GanWork configuration.");
    }
    const auto& cfg = *settings_it;
    bundle.settings.appearance = ParseAppearance(cfg.value("appearance", std::string{"dark"}));
    bundle.settings.palette = ParsePalette(cfg.value("palette", std::string{"graphite"}));
    bundle.settings.tone = ParseTone(cfg.value("tone", std::string{"default"}));
    bundle.settings.instructions = cfg.value("instructions", std::string{});
    if (bundle.settings.instructions.size() > max_instruction_bytes) {
      throw std::invalid_argument("Personal instructions exceed the 4 KiB limit.");
    }

    if (const auto access_it = cfg.find("file_access"); access_it != cfg.end() && access_it->is_object()) {
      bundle.settings.file_access.mode = ParsePermissionMode(access_it->value("mode", std::string{"ask"}));
      if (const auto dirs_it = access_it->find("directories"); dirs_it != access_it->end()) {
        if (!dirs_it->is_array() || dirs_it->size() > 64) throw std::invalid_argument("Invalid authorized directories list.");
        bundle.settings.file_access.directories = dirs_it->get<std::vector<std::string>>();
        if (!bundle.settings.file_access.directories.empty()) bundle.includes_local_paths = true;
      }
      if (const auto allow_it = access_it->find("command_allowlist");
          allow_it != access_it->end() && allow_it->is_object()) {
        bundle.settings.file_access.command_allowlist.allow_readonly_git =
            allow_it->value("allow_readonly_git", true);
        bundle.settings.file_access.command_allowlist.allow_build_and_test =
            allow_it->value("allow_build_and_test", false);
        if (const auto custom_it = allow_it->find("custom_prefixes");
            custom_it != allow_it->end() && custom_it->is_array()) {
          bundle.settings.file_access.command_allowlist.custom_prefixes =
              NormalizeAllowlistPrefixes(custom_it->get<std::vector<std::string>>());
        }
      }
    }

    if (const auto web_it = cfg.find("web_search"); web_it != cfg.end() && web_it->is_object()) {
      bundle.settings.web_search.provider = ParseWebSearchProvider(web_it->value("provider", std::string{"off"}));
      bundle.settings.web_search.endpoint = TrimModelField(web_it->value("endpoint", std::string{}));
      if (bundle.settings.web_search.endpoint.size() > 2048 ||
          bundle.settings.web_search.endpoint.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos) {
        throw std::invalid_argument("Invalid web search endpoint URL.");
      }
      bundle.settings.web_search.api_key = ReadApiKeyField(*web_it);
      if (!bundle.settings.web_search.api_key.empty() && ModelKeyEnvironment(bundle.settings.web_search.api_key).empty()) {
        bundle.includes_secrets = true;
      }
    }

    if (const auto mcp_it = cfg.find("mcp_servers"); mcp_it != cfg.end()) {
      if (!mcp_it->is_array() || mcp_it->size() > 12) throw std::invalid_argument("Invalid MCP server list.");
      std::set<std::string> ids;
      for (const auto& record : *mcp_it) {
        McpServer server{
            record.at("id").get<std::string>(),
            record.at("name").get<std::string>(),
            record.value("url", std::string{}),
            record.value("token_reference", std::string{}),
            record.value("enabled", true),
            record.value("legacy", false),
        };
        server.oauth_client_id = record.value("oauth_client_id", std::string{});
        if (const auto program = record.find("program"); program != record.end() && program->is_object()) {
          server.program = McpProgram{
              program->at("executable").get<std::string>(),
              program->value("arguments", std::vector<std::string>{}),
              program->value("directory", std::string{}),
          };
          bundle.includes_local_paths = true;
        }
        ValidateMcpServer(server);
        if (!ids.insert(server.id).second) throw std::invalid_argument("Duplicate MCP server identity.");
        bundle.settings.mcp_servers.push_back(std::move(server));
      }
    }

    return Result::Success(std::move(bundle));
  } catch (const std::exception& error) {
    return Result::Failure({.code = kit::ErrorCode::InvalidArgument, .message = error.what()});
  }
}

SettingsImportSummary SummarizeSettingsBundle(const SettingsBundle& bundle, std::string source_name) {
  return {
      .model_count = bundle.models.size(),
      .mcp_count = bundle.settings.mcp_servers.size(),
      .has_web_search = bundle.settings.web_search.provider != WebSearchProviderKind::Off,
      .has_instructions = !bundle.settings.instructions.empty(),
      .includes_secrets = bundle.includes_secrets,
      .includes_local_paths = bundle.includes_local_paths,
      .source_name = std::move(source_name),
      .exported_at = bundle.exported_at,
  };
}

#ifdef _WIN32
namespace {

constexpr wchar_t kGanWorkProgId[] = L"GanWork.Config";

bool WriteRegistryString(HKEY root, const wchar_t* subkey, const wchar_t* name, const std::wstring& value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
  const auto bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
  const LONG status = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
  RegCloseKey(key);
  return status == ERROR_SUCCESS;
}

std::wstring CurrentExecutablePath() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) return {};
    if (length < buffer.size()) {
      buffer.resize(length);
      return buffer;
    }
    if (buffer.size() >= 32768) return {};
    buffer.resize(buffer.size() * 2);
  }
}

} // namespace

bool IsWindowsGanWorkFileAssociationRegistered() {
  wchar_t value[128]{};
  DWORD size = sizeof(value);
  const LONG status = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Classes\\.ganwork", nullptr,
      RRF_RT_REG_SZ, nullptr, value, &size);
  return status == ERROR_SUCCESS && std::wstring_view(value) == kGanWorkProgId;
}

kit::AgentResult<void> RegisterWindowsGanWorkFileAssociation() {
  const auto exe = CurrentExecutablePath();
  if (exe.empty()) {
    return kit::AgentResult<void>::Failure({.code = kit::ErrorCode::ProviderFailure,
        .message = "Could not locate the GanWork executable path."});
  }
  const std::wstring icon = exe + L",0";
  const std::wstring command = L"\"" + exe + L"\" \"%1\"";
  const bool ok =
      WriteRegistryString(HKEY_CURRENT_USER, L"Software\\Classes\\.ganwork", nullptr, kGanWorkProgId) &&
      WriteRegistryString(HKEY_CURRENT_USER, L"Software\\Classes\\.ganwork", L"Content Type",
                          L"application/vnd.huxerui.ganwork+json") &&
      WriteRegistryString(HKEY_CURRENT_USER, L"Software\\Classes\\.ganwork", L"PerceivedType", L"text") &&
      WriteRegistryString(HKEY_CURRENT_USER, L"Software\\Classes\\GanWork.Config", nullptr,
                          L"GanWork Configuration") &&
      WriteRegistryString(HKEY_CURRENT_USER, L"Software\\Classes\\GanWork.Config\\DefaultIcon", nullptr, icon) &&
      WriteRegistryString(HKEY_CURRENT_USER, L"Software\\Classes\\GanWork.Config\\shell\\open\\command", nullptr,
                          command);
  if (!ok) {
    return kit::AgentResult<void>::Failure({.code = kit::ErrorCode::PersistenceFailure,
        .message = "Windows could not register the .ganwork file association."});
  }
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return kit::AgentResult<void>::Success();
}
#endif

} // namespace agentkit_preview
