#pragma once

#include "design.h"

namespace agentkit_preview {

huxerui::agentkit::JsonSchema DesignSurfaceSchema();
huxerui::agentkit::JsonValue SampleDesignSurface(std::string title, bool release = false);
std::optional<std::string> CheckDesignSurface(huxerui::TaskScope tasks, const DesignBoard& board);
huxerui::View RenderDesignSurface(std::shared_ptr<const DesignBoard> board, std::string highlighted,
    std::optional<float> height, std::function<void(std::string)> select = {});

} // namespace agentkit_preview
