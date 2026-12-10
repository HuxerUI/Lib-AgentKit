#include "../examples/preview/src/code_tools.h"
#include "../examples/preview/src/host_tools.h"
#include "../examples/preview/src/local_files.h"

#include <huxerui/huxerui.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>

huxerui::View App();
huxerui::ApplicationHook MakeProjectInstructionsTestInstaller(huxerui::File database, huxerui::File first, huxerui::File second,
    huxerui::File profile, std::function<huxerui::Task<void>(std::shared_ptr<huxerui::agentkit::AgentRuntime>,
        huxerui::agentkit::WorkspaceId, huxerui::agentkit::WorkspaceId, huxerui::agentkit::ModelProviderRef)> drive,
    std::function<void(std::string)> failure);

namespace {

using namespace huxerui;
using namespace std::chrono_literals;
namespace kit = huxerui::agentkit;
namespace fs = std::filesystem;

template <class T>
T Take(kit::AgentResult<T> result) {
  if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
  return std::move(result).Value();
}

void Write(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream file(path, std::ios::binary);
  if (!file.write(text.data(), static_cast<std::streamsize>(text.size())))
    throw std::runtime_error("Could not write the project instructions fixture");
}

struct WorkspaceCase {
  fs::path root;
  std::string name;
  std::string value;

  std::string Directory() const { return "components/" + name; }

  std::string Source() const { return Directory() + "/value.cpp"; }

  std::string TestCommand() const { return "& './checks/verify-" + name + ".ps1'"; }
};

void Seed(const WorkspaceCase& workspace) {
  Write(workspace.root / workspace.Source(), "int value() { return 0; }\n");
  Write(workspace.root / "AGENTS.md", "Keep the current function name and formatting. Inspect the source before editing it. "
      "For a change under components, apply that directory's project rules and run its prescribed check.\n");
  Write(workspace.root / workspace.Directory() / "AGENTS.md", "After changing value.cpp, run exactly `" + workspace.TestCommand() +
      "` with the PowerShell tool. Omit the working_directory argument so it defaults to this workspace root. "
      "That script is the required test.\n");
  Write(workspace.root / "unrelated" / "AGENTS.md", "These instructions apply only to unrelated/.\n");
  Write(workspace.root / "checks" / ("verify-" + workspace.name + ".ps1"),
      "$ErrorActionPreference = 'Stop'\n$text = Get-Content -LiteralPath '" + workspace.Source() + "' -Raw\n"
      "if ($text -notmatch 'return " + workspace.value + ";') { throw 'Wrong code value' }\n"
      "Set-Content -LiteralPath 'verified.txt' -Value '" + workspace.name + "' -NoNewline\n"
      "Write-Output 'Verified " + workspace.name + "'\n");
}

Task<void> VerifyWorkspace(const std::shared_ptr<kit::AgentRuntime>& runtime, kit::WorkspaceId id,
    const WorkspaceCase& workspace, const kit::ModelProviderRef& real_model, bool include_path) {
  const auto working_directory = Take(agentkit_preview::LocalDirectory(File(workspace.root.u8string())));
  auto created = Take(co_await runtime->Sessions().CreateAsync(kit::NewCommandId(), {
      .options = {.agent = agentkit_preview::CodeAgent, .workspace = id, .title = "Project rules " + workspace.name}}));
  auto session = Take(co_await runtime->Sessions().OpenAsync(std::get<kit::SessionCreated>(created.outcome).session));
  auto subscription = Take(co_await session->ObserveAsync([](auto snapshot) { static_cast<void>(snapshot); }));
  const std::string target = include_path ? "In `" + workspace.Source() + "`" : "In the sole C++ source file in this project";
  Take(co_await session->SendAsync(kit::NewCommandId(), {.text = target + ", change value() to return " + workspace.value +
      ". Inspect the file before editing, then run the test specified by the applicable project instructions. "
      "Use the project instructions GanWork supplies automatically. Do not open AGENTS.md manually. "
      "Make the change and run the test now."}, {.model = real_model}));

  const auto deadline = std::chrono::steady_clock::now() + 150s;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto snapshot = session->Snapshot();
    if (!snapshot || snapshot->runs.empty()) { co_await Delay(50ms); continue; }
    if (!snapshot->summary.active_run) {
      const auto& run = snapshot->runs.back();
      if (run.state != kit::RunState::Succeeded || run.model != real_model)
        throw std::runtime_error(run.failure ? run.failure->message : "The real code run did not complete successfully");
      if (run.context_labels != std::vector<std::string>{"AGENTS.md", workspace.Directory() + "/AGENTS.md"})
        throw std::runtime_error("Run did not report exactly the root and target project instruction files");
      const auto stamped = File((workspace.root / "verified.txt").u8string()).ReadString();
      if (!stamped.Succeeded() || stamped.Value() != workspace.name ||
          std::ranges::none_of(snapshot->tools, [](const auto& tool) {
            return tool.tool.id == agentkit_preview::RunPowerShell && tool.state == kit::ToolCallState::Succeeded;
          })) throw std::runtime_error("The workspace-specific PowerShell check did not run successfully");
      std::cout << workspace.name << " | " << run.context_labels.front() << " | " << run.context_labels.back()
                << " | " << workspace.TestCommand() << " | passed\n" << std::flush;
      co_return;
    }
    for (const auto& interaction : snapshot->interactions) {
      if (interaction.state != kit::InteractionState::Pending) continue;
      const auto* approval = std::get_if<kit::ToolApproval>(&interaction.body);
      if (!approval) throw std::runtime_error("Unexpected interaction in the code acceptance run");
      const auto tool = std::ranges::find(snapshot->tools, approval->call, &kit::ToolCallSnapshot::id);
      if (tool == snapshot->tools.end()) throw std::runtime_error("Approval has no corresponding call");
      const bool allowed = tool->tool.id == agentkit_preview::RunPowerShell
          ? approval->preview.summary.ends_with("\n" + working_directory + "\n\n" + workspace.TestCommand())
          : !approval->preview.targets.empty() && std::ranges::all_of(approval->preview.targets, [&](const auto& target) {
              return fs::u8path(target.target.value).lexically_normal() == workspace.root / workspace.Source();
            });
      if (!allowed) throw std::runtime_error("Unexpected approval in workspace " + workspace.name + ": " +
          tool->tool.id.value + "\n" + approval->preview.summary);
      Take(co_await session->SubmitAsync(kit::NewCommandId(), {interaction.id, interaction.version, kit::ApprovalDecision::Approve}));
      break;
    }
    co_await Delay(50ms);
  }
  throw std::runtime_error("The project instructions acceptance timed out in workspace " + workspace.name);
}

} // namespace

int RunProjectInstructionsAcceptance(File root, File profile) {
  const auto native = fs::absolute(fs::u8path(root.Path()));
  if (root.Exists()) throw std::runtime_error("Choose a new directory for project instructions acceptance");
  const WorkspaceCase first{native / "workspace-alpha", "alpha", "42"};
  const WorkspaceCase second{native / "workspace-beta", "beta", "73"};
  Seed(first);
  Seed(second);
  int status = 1;
  const Application application{App, {.window = {.title = "GanWork Project Instructions Acceptance"},
      .application_hooks = {MakeProjectInstructionsTestInstaller(root.Child("sessions.sqlite3"), File(first.root.u8string()),
          File(second.root.u8string()), std::move(profile),
          [first, second, &status](auto runtime, auto first_id, auto second_id, auto ref) -> Task<void> {
            try {
              co_await VerifyWorkspace(runtime, first_id, first, ref, true);
              co_await VerifyWorkspace(runtime, second_id, second, ref, false);
              status = 0;
            } catch (const std::exception& error) {
              std::cerr << error.what() << '\n';
            }
            UseApplication().Quit();
          }, [](std::string error) { std::cerr << error << '\n'; UseApplication().Quit(); })}}};
  RunApplication();
  return status;
}
