#ifndef TYE_STAGE2_WORKBENCH_PROJECT_BUILD_PANEL_MODEL_HPP
#define TYE_STAGE2_WORKBENCH_PROJECT_BUILD_PANEL_MODEL_HPP

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>

namespace tye::workbench {

struct ProjectBuildView final {
    project::abi::ProjectBuildPhase Phase =
        project::abi::ProjectBuildPhase::Prepared;
    std::uint64_t ActiveArtifactGeneration = 0;
    std::string ActiveArtifact;
    std::string DiagnosticCode;
    std::string DiagnosticMessage;
    std::optional<std::int32_t> ExitCode;
};

// These operations must be bound to one live Host root. The panel does not own
// the compiler process, ProjectManager session, or build record.
struct ProjectBuildActions final {
    using Handle = project::abi::ProjectBuildHandle;
    std::function<Result<Handle>(std::string_view)> Start;
    std::function<Result<ProjectBuildView>(Handle)> Poll;
    std::function<Result<ProjectBuildView>(Handle)> Cancel;
    std::function<Result<void>(Handle)> Release;

    [[nodiscard]] bool IsComplete() const noexcept {
        return Start && Poll && Cancel && Release;
    }
};

class ProjectBuildPanelModel final {
public:
    explicit ProjectBuildPanelModel(ProjectBuildActions actions)
        : _actions(std::move(actions)) {}

    [[nodiscard]] bool CanBuild() const noexcept {
        return _actions.IsComplete() && !_handle.IsValid();
    }

    [[nodiscard]] bool CanCancel() const noexcept {
        return _actions.IsComplete() && _handle.IsValid() && !_terminal &&
            (!_snapshot.has_value() || _snapshot->Phase !=
                project::abi::ProjectBuildPhase::CancelRequested);
    }

    [[nodiscard]] bool HasPendingBuild() const noexcept {
        return _handle.IsValid();
    }

    [[nodiscard]] const std::optional<ProjectBuildView>&
    Snapshot() const noexcept { return _snapshot; }

    [[nodiscard]] const std::string& ErrorCode() const noexcept {
        return _errorCode;
    }

    [[nodiscard]] const std::string& ErrorMessage() const noexcept {
        return _errorMessage;
    }

    Result<void> Build(std::string_view description = {}) {
        if (!_actions.IsComplete())
            return Fail("workbench.build_unavailable",
                "The Host has not connected project build operations.");
        if (_handle.IsValid())
            return Fail("workbench.build_active",
                "The current build must finish and release before another starts.");
        auto started = _actions.Start(description);
        if (!started) return Fail(started.GetError().Code(),
            started.GetError().Message());
        if (!started.Value().IsValid())
            return Fail("workbench.build_handle_invalid",
                "The Host returned an invalid build handle.");
        _handle = started.Value();
        _terminal = false;
        _snapshot.reset();
        ClearError();
        return Result<void>::Success();
    }

    Result<void> Tick() {
        if (!_handle.IsValid()) return Result<void>::Success();
        if (_terminal) return ReleaseTerminal();
        auto polled = _actions.Poll(_handle);
        if (!polled) return Fail(polled.GetError().Code(),
            polled.GetError().Message());
        return Accept(std::move(polled).Value());
    }

    Result<void> Cancel() {
        if (!CanCancel())
            return Fail("workbench.build_not_cancellable",
                "No active project build can be cancelled.");
        auto cancelled = _actions.Cancel(_handle);
        if (!cancelled) return Fail(cancelled.GetError().Code(),
            cancelled.GetError().Message());
        return Accept(std::move(cancelled).Value());
    }

private:
    [[nodiscard]] static bool IsTerminal(project::abi::ProjectBuildPhase phase)
        noexcept {
        using Phase = project::abi::ProjectBuildPhase;
        return phase == Phase::Succeeded || phase == Phase::Failed ||
            phase == Phase::Cancelled;
    }

    Result<void> Accept(ProjectBuildView snapshot) {
        _terminal = IsTerminal(snapshot.Phase);
        _snapshot = std::move(snapshot);
        ClearError();
        if (_terminal) return ReleaseTerminal();
        return Result<void>::Success();
    }

    Result<void> ReleaseTerminal() {
        auto released = _actions.Release(_handle);
        if (!released) return Fail(released.GetError().Code(),
            released.GetError().Message());
        _handle = {};
        _terminal = false;
        ClearError();
        return Result<void>::Success();
    }

    Result<void> Fail(std::string_view code, std::string_view message) {
        _errorCode.assign(code);
        _errorMessage.assign(message);
        return Result<void>::Failure(_errorCode, _errorMessage);
    }

    void ClearError() noexcept {
        _errorCode.clear();
        _errorMessage.clear();
    }

    ProjectBuildActions _actions;
    project::abi::ProjectBuildHandle _handle;
    std::optional<ProjectBuildView> _snapshot;
    bool _terminal = false;
    std::string _errorCode;
    std::string _errorMessage;
};

}  // namespace tye::workbench

#endif
