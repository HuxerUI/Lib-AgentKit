#pragma once

#include "preview_settings.h"

#include <huxerui/agentkit/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace agentkit_preview {

inline constexpr std::string_view GanWorkConfigExtension = "ganwork";
inline constexpr std::string_view GanWorkConfigMimeType = "application/vnd.huxerui.ganwork+json";
inline constexpr std::string_view GanWorkConfigFormat = "ganwork.config";
inline constexpr int GanWorkConfigSchemaVersion = 1;

struct ExportedModelProfile {
  std::string profile_id;
  ModelProfileInput profile;

  bool operator==(const ExportedModelProfile&) const = default;
};

struct SettingsExportOptions {
  bool include_secrets = false;
  bool include_local_paths = false;
};

struct SettingsBundle {
  std::string exported_at;
  bool includes_secrets = false;
  bool includes_local_paths = false;
  PreviewSettings settings;
  std::vector<ExportedModelProfile> models;
  std::optional<std::string> daily_model_id;
  std::optional<std::string> image_model_id;
  std::optional<std::string> review_model_id;
  std::optional<std::string> image_generation_model_id;
};

struct SettingsImportSummary {
  std::size_t model_count = 0;
  std::size_t mcp_count = 0;
  bool has_web_search = false;
  bool has_instructions = false;
  bool includes_secrets = false;
  bool includes_local_paths = false;
  std::string source_name;
  std::string exported_at;
};

bool IsGanWorkConfigFileName(std::string_view name);

std::string SerializeSettingsBundle(const PreviewSettings& settings,
    const std::vector<ExportedModelProfile>& models, const SettingsExportOptions& options = {});

huxerui::agentkit::AgentResult<SettingsBundle> ParseSettingsBundle(std::string_view raw);

SettingsImportSummary SummarizeSettingsBundle(const SettingsBundle& bundle, std::string source_name = {});

#ifdef _WIN32
bool IsWindowsGanWorkFileAssociationRegistered();
huxerui::agentkit::AgentResult<void> RegisterWindowsGanWorkFileAssociation();
#endif

} // namespace agentkit_preview
