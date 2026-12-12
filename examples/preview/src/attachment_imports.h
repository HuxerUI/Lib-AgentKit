#pragma once

#include <huxerui/agentkit.h>
#include <huxerui/file.h>
#include <huxerui/huxerui.h>
#include <map>

namespace agentkit_preview {

class AttachmentImports {
public:
  explicit AttachmentImports(huxerui::File directory);
  huxerui::agentkit::Async<std::shared_ptr<const huxerui::agentkit::AgentChatAttachment>> Stage(
      huxerui::FileReference source, huxerui::agentkit::ModelCapabilities capabilities);
  huxerui::agentkit::Async<std::shared_ptr<const huxerui::agentkit::AgentChatAttachment>> StageImage(
      huxerui::ImageAsset image, huxerui::agentkit::ModelCapabilities capabilities, std::string name = {});
  huxerui::agentkit::Async<huxerui::agentkit::ArtifactDraft> Resolve(huxerui::agentkit::ArtifactId id);
  std::optional<std::string> StagedMediaType(const huxerui::agentkit::ArtifactId& id) const;

  const huxerui::File& Directory() const { return directory_; }

private:
  struct Selection;
  huxerui::File directory_;
  std::map<huxerui::agentkit::ArtifactId, std::weak_ptr<Selection>> drafts_;
};

huxerui::agentkit::ArtifactStore WithAttachmentImports(huxerui::agentkit::ArtifactStore artifacts,
    std::shared_ptr<AttachmentImports> imports);
void AppendDraftAttachments(huxerui::State<huxerui::agentkit::AgentChatDraftSources> sources,
    std::vector<std::shared_ptr<const huxerui::agentkit::AgentChatAttachment>> items);
huxerui::agentkit::AgentChatAttachmentImport MakeComposerAttachmentImport(
    std::shared_ptr<AttachmentImports> imports,
    huxerui::agentkit::ModelCapabilities capabilities,
    huxerui::agentkit::ModelCapabilities image_capabilities,
    std::function<void(bool)> on_staged,
    std::string mixed_files_error);
huxerui::View ComposerAddMenu(std::shared_ptr<AttachmentImports> imports,
    huxerui::State<huxerui::agentkit::AgentChatDraftSources> sources, huxerui::agentkit::ModelCapabilities capabilities,
    huxerui::agentkit::ModelCapabilities image_capabilities, std::function<void(bool)> on_staged,
    std::vector<huxerui::MenuEntry> actions);

} // namespace agentkit_preview
