#include "ProjectBuildPanel.hpp"

#include <imgui.h>

namespace tye::workbench {
namespace {

const char* PhaseLabel(project::abi::ProjectBuildPhase phase) noexcept {
    using Phase = project::abi::ProjectBuildPhase;
    switch (phase) {
    case Phase::Prepared: return "Preparing";
    case Phase::Running: return "Building";
    case Phase::CancelRequested: return "Cancelling";
    case Phase::Succeeded: return "Succeeded";
    case Phase::Failed: return "Failed";
    case Phase::Cancelled: return "Cancelled";
    }
    return "Unknown";
}

}  // namespace

void DrawProjectBuildPanel(ProjectBuildPanelModel& model,
                           std::string_view projectName) {
    static_cast<void>(model.Tick());
    if (!ImGui::Begin("Project")) {
        ImGui::End();
        return;
    }
    if (projectName.empty()) {
        ImGui::TextUnformatted("No project");
    } else {
        ImGui::TextUnformatted(projectName.data(),
            projectName.data() + projectName.size());
    }

    ImGui::BeginDisabled(!model.CanBuild());
    if (ImGui::Button("Build")) static_cast<void>(model.Build());
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!model.CanCancel());
    if (ImGui::Button("Cancel build")) static_cast<void>(model.Cancel());
    ImGui::EndDisabled();

    if (model.HasPendingBuild() && !model.Snapshot().has_value())
        ImGui::TextUnformatted("Submitted");
    if (const auto& snapshot = model.Snapshot(); snapshot.has_value()) {
        ImGui::TextUnformatted(PhaseLabel(snapshot->Phase));
        ImGui::Text("Artifact generation: %llu",
            static_cast<unsigned long long>(snapshot->ActiveArtifactGeneration));
        if (!snapshot->ActiveArtifact.empty()) {
            ImGui::TextWrapped("%s", snapshot->ActiveArtifact.c_str());
        }
        if (!snapshot->DiagnosticCode.empty())
            ImGui::TextUnformatted(snapshot->DiagnosticCode.c_str());
        if (!snapshot->DiagnosticMessage.empty())
            ImGui::TextWrapped("%s", snapshot->DiagnosticMessage.c_str());
    }
    if (!model.ErrorCode().empty())
        ImGui::TextUnformatted(model.ErrorCode().data());
    if (!model.ErrorMessage().empty())
        ImGui::TextWrapped("%s", model.ErrorMessage().data());
    ImGui::End();
}

}  // namespace tye::workbench
