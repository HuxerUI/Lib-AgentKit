#pragma once

#include <huxerui/agentkit.h>
#include <huxerui/file.h>

namespace agentkit_preview {

std::shared_ptr<huxerui::agentkit::AgentChatReplyActions> MakeReplyActions(huxerui::TaskScope tasks, huxerui::File votes);

} // namespace agentkit_preview
