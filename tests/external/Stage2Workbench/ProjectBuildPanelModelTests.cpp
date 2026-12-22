#include <stdexcept>
#include <string>

#include <stage2_workbench/ProjectBuildPanelModel.hpp>

namespace {

using tye::project::abi::ProjectBuildHandle;
using tye::project::abi::ProjectBuildPhase;
using tye::workbench::ProjectBuildView;
using tye::workbench::ProjectBuildActions;
using tye::workbench::ProjectBuildPanelModel;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct HostProbe final {
    int Starts = 0;
    int Polls = 0;
    int Cancels = 0;
    int Releases = 0;
    bool RejectStart = false;
    bool RejectRelease = false;
    ProjectBuildPhase Phase = ProjectBuildPhase::Running;
    std::string Diagnostic;

    ProjectBuildActions Bind() {
        return {
            [this](std::string_view) -> tye::Result<ProjectBuildHandle> {
                ++Starts;
                if (RejectStart)
                    return tye::Result<ProjectBuildHandle>::Failure(
                        "project.build_missing", "No build description.");
                return tye::Result<ProjectBuildHandle>::Success({42});
            },
            [this](ProjectBuildHandle handle)
                -> tye::Result<ProjectBuildView> {
                Require(handle.Value == 42, "Poll used the wrong Host handle.");
                ++Polls;
                ProjectBuildView snapshot;
                snapshot.Phase = Phase;
                snapshot.DiagnosticMessage = Diagnostic;
                return tye::Result<ProjectBuildView>::Success(
                    std::move(snapshot));
            },
            [this](ProjectBuildHandle handle)
                -> tye::Result<ProjectBuildView> {
                Require(handle.Value == 42, "Cancel used the wrong Host handle.");
                ++Cancels;
                ProjectBuildView snapshot;
                snapshot.Phase = ProjectBuildPhase::Cancelled;
                return tye::Result<ProjectBuildView>::Success(
                    std::move(snapshot));
            },
            [this](ProjectBuildHandle handle) -> tye::Result<void> {
                Require(handle.Value == 42, "Release used the wrong Host handle.");
                ++Releases;
                if (RejectRelease)
                    return tye::Result<void>::Failure(
                        "project.release_busy", "Try release again.");
                return tye::Result<void>::Success();
            },
        };
    }
};

void Run() {
    ProjectBuildPanelModel disconnected({});
    Require(!disconnected.CanBuild() && !disconnected.Build() &&
            disconnected.ErrorCode() == "workbench.build_unavailable",
        "Disconnected UI incorrectly accepted a build click.");

    HostProbe host;
    ProjectBuildPanelModel panel(host.Bind());
    host.RejectStart = true;
    Require(!panel.Build() && panel.ErrorCode() == "project.build_missing" &&
            panel.CanBuild(),
        "Rejected Start did not leave the button retryable.");
    host.RejectStart = false;
    Require(static_cast<bool>(panel.Build()) && !panel.CanBuild() &&
            panel.CanCancel() && host.Starts == 2,
        "Build click was not sent once to the Host.");
    Require(!panel.Build() && host.Starts == 2,
        "Repeated click submitted a second Host build.");
    Require(static_cast<bool>(panel.Tick()) && host.Polls == 1 &&
            panel.Snapshot()->Phase == ProjectBuildPhase::Running,
        "Poll did not present ProjectManager's running state.");
    host.Phase = ProjectBuildPhase::CancelRequested;
    Require(static_cast<bool>(panel.Tick()) && !panel.CanCancel() &&
            !panel.Cancel() && host.Cancels == 0,
        "Cancellation intent allowed repeated Host cancel calls.");
    host.Diagnostic = "compiler error";
    host.Phase = ProjectBuildPhase::Failed;
    host.RejectRelease = true;
    Require(!panel.Tick() && panel.HasPendingBuild() &&
            !panel.CanBuild() && !panel.CanCancel() &&
            panel.Snapshot()->DiagnosticMessage == "compiler error" &&
            host.Releases == 1,
        "Failed release lost the terminal result or admitted a new build.");
    host.RejectRelease = false;
    Require(static_cast<bool>(panel.Tick()) && host.Polls == 3 &&
            host.Releases == 2 && panel.CanBuild() &&
            panel.Snapshot()->Phase == ProjectBuildPhase::Failed,
        "Release retry repolled the build or lost the result.");

    Require(static_cast<bool>(panel.Build()) && host.Starts == 3,
        "Terminal completion did not permit a fresh build.");
    Require(static_cast<bool>(panel.Cancel()) && host.Cancels == 1 &&
            host.Releases == 3 && panel.CanBuild() &&
            panel.Snapshot()->Phase == ProjectBuildPhase::Cancelled,
        "Cancel did not pass through Host and release terminal state.");
    Require(!panel.Cancel() && host.Cancels == 1,
        "Cancel was forwarded without a live build.");
}

}  // namespace

int main() {
    try {
        Run();
        return 0;
    } catch (const std::exception&) {
        return 1;
    }
}
