#ifndef TYE_BOOTSTRAPPER_DEFAULT_SERVICE_PROJECT_SESSION_HPP
#define TYE_BOOTSTRAPPER_DEFAULT_SERVICE_PROJECT_SESSION_HPP

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleKind.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAuthorContextApi.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeAssemblyPlan.hpp>

namespace tye {
class ModuleManager;
}

namespace tye::service {

struct ProjectSessionOpenRequest final {
    std::filesystem::path Manifest;
    std::filesystem::path ProjectRoot;
    std::filesystem::path LaunchProfile;
    std::filesystem::path BootstrapConfiguration;
    std::chrono::milliseconds PollInterval{250};
    std::filesystem::path SharedModuleRoot;
    std::shared_ptr<const void> SharedReleaseLease;
};

enum class ProjectSessionRefreshKind : std::uint8_t {
    Unchanged,
    CandidateReady,
    ManagerRestartRequired,
};

struct ProjectSessionRefresh final {
    ProjectSessionRefreshKind Kind = ProjectSessionRefreshKind::Unchanged;
    std::uint64_t ObservedGeneration = 0;
    project::abi::ProjectPlanCandidateHandle Candidate;
    std::uint64_t CandidateFingerprint = 0;
    std::optional<ProjectOpenResult> Plan;
};

struct ProjectBuildPlan final {
    project::abi::ProjectBuildHandle Handle;
    std::filesystem::path CandidateDirectory;
    std::filesystem::path OutputArtifact;
    std::vector<std::filesystem::path> Sources;
    std::vector<std::filesystem::path> IncludeRoots;
    std::filesystem::path CmakeDirectory;
    std::string CmakeTarget;
    std::filesystem::path CmakeArtifact;
};

struct ProjectBuildSnapshot final {
    project::abi::ProjectBuildPhase Phase = project::abi::ProjectBuildPhase::Prepared;
    std::uint64_t ActiveArtifactGeneration = 0;
    std::filesystem::path ActiveArtifact;
    std::string DiagnosticCode;
    std::string DiagnosticMessage;
    std::optional<std::int32_t> ExitCode;
};

struct ProjectDirectoryEntry final {
    std::string Path;
    std::string Name;
    project::abi::ProjectEntryKind Kind = project::abi::ProjectEntryKind::Other;
};

struct ProjectProfileEditCandidate final {
    project::abi::ProjectProfileEditHandle Handle;
    ProjectOpenResult Plan;
    struct Selection final {
        project::abi::ProjectProfileSelectionKind Kind;
        std::string WorldKey;
        std::string Value;
    };
    std::vector<Selection> Selections;
    bool RequiresDiscovery = false;
};

struct ProjectModuleDescription final {
    std::string Id;
    std::string Name;
    std::string Version;
    ModuleKind Kind = ModuleKind::Ordinary;
    std::filesystem::path Manifest;
    std::vector<std::string> Dependencies;
    std::vector<std::string> InstalledWorlds;
    bool StaticInstalled = false;
    bool Watch = false;
};

struct ProjectPluginDescription final {
    std::string Id;
    std::string Version;
    std::filesystem::path Manifest;
};

Result<std::vector<ProjectModuleDescription>> DescribeProjectModules(
    const ProjectOpenResult& plan);

class ProjectSession final {
public:
    ProjectSession() noexcept = default;
    ~ProjectSession();

    ProjectSession(const ProjectSession&) = delete;
    ProjectSession& operator=(const ProjectSession&) = delete;
    ProjectSession(ProjectSession&& other) noexcept;
    ProjectSession& operator=(ProjectSession&& other) noexcept;

    // Loaded definitions, capabilities and any returned session immediately
    // belong to this owner, including when Open fails. Close retries cleanup.
    Result<void> Open(
        ProjectSessionOpenRequest request,
        ModuleManager& modules);

    [[nodiscard]] const ProjectOpenResult& Current() const noexcept {
        return _current;
    }
    [[nodiscard]] ModuleHandle Module() const noexcept { return _module; }
    [[nodiscard]] project::abi::ProjectAuthorContextV1 AuthorContext() const noexcept {
        project::abi::ProjectAuthorContextV1 context;
        if(IsOpen()){context.Session=_session;context.Manager=_api.Owner();}
        return context;
    }
    [[nodiscard]] bool IsOpen() const noexcept {
        return _modules != nullptr && _module.IsValid() && _session.IsValid();
    }

    Result<ProjectSessionRefresh> Refresh();
    Result<void> Commit(project::abi::ProjectPlanCandidateHandle candidate);
    void Cancel(project::abi::ProjectPlanCandidateHandle candidate) noexcept;
    Result<ProjectBuildPlan> PrepareBuild(
        std::string_view description = {});
    Result<void> RecoverPreparedBuild();
    Result<void> MarkBuildRunning(project::abi::ProjectBuildHandle handle);
    Result<ProjectBuildSnapshot> QueryBuild(
        project::abi::ProjectBuildHandle handle);
    // Internal status-only path for retiring a build whose published artifact
    // can no longer be validated. It never returns an artifact path.
    Result<ProjectBuildSnapshot> QueryBuildWithoutArtifact(
        project::abi::ProjectBuildHandle handle);
    Result<void> CancelBuild(project::abi::ProjectBuildHandle handle);
    Result<void> ReportBuildResult(
        project::abi::ProjectBuildHandle handle,
        project::abi::ProjectBuildCompletion completion,
        std::optional<std::int32_t> exitCode,
        std::string_view diagnosticCode,
        std::string_view diagnosticMessage);
    Result<void> ReleaseBuild(project::abi::ProjectBuildHandle handle);
    Result<project::abi::ProjectSettingsView> ReadSettings();
    Result<project::abi::ProjectSettingsWriteStatus> SetRetainHistory(
        std::uint64_t expectedRevision, bool retainHistory);
    Result<std::vector<ProjectDirectoryEntry>> ListDirectory(
        std::string_view relativeDirectory = {});
    Result<project::abi::ProjectWorldFile> ResolveWorldFile(std::string_view relativePath);
    Result<void> CreateMarkerDeclaration(std::string_view manifest,
        std::string_view name, project::abi::ProjectMarkerKind kind);
    Result<ProjectProfileEditCandidate> BeginProfileEdit();
    [[nodiscard]] bool HasPendingProfileEdit(project::abi::ProjectProfileEditHandle candidate) const noexcept {
        return IsOpen() && candidate.IsValid() && candidate.Value == _pendingEdit.Value &&
            _pendingEditPlan.has_value();
    }
    Result<ProjectProfileEditCandidate> ApplyProfileEdit(
        project::abi::ProjectProfileEditHandle candidate,
        const project::abi::ProjectProfileEditOperation& operation);
    Result<void> InstallLocalPlugin(
        const std::filesystem::path& packageRoot);
    Result<void> UpdateLocalPackage(const std::filesystem::path& packageRoot,std::string_view expectedVersion);
    Result<void> UninstallPackage(std::string_view id,std::string_view expectedVersion);
    Result<std::vector<ProjectPluginDescription>> ListInstalledPlugins();
    // Commits only the profile file. The Host must apply or restart the
    // runtime separately before claiming that the live World changed.
    Result<void> CommitProfileEdit(
        project::abi::ProjectProfileEditHandle candidate);
    void CancelProfileEdit(
        project::abi::ProjectProfileEditHandle candidate) noexcept;
    Result<void> Close();

private:
    struct FileStamp final {
        bool Exists = false;
        std::uintmax_t Size = 0;
        std::filesystem::file_time_type Modified{};

        friend bool operator==(const FileStamp&, const FileStamp&) = default;
    };

    static FileStamp CaptureStamp(const std::filesystem::path& path) noexcept;
    void ForceClose() noexcept;
    void MoveFrom(ProjectSession&& other) noexcept;
    Result<ProjectBuildSnapshot> QueryBuildImpl(
        project::abi::ProjectBuildHandle handle, bool includeArtifact);

    ModuleManager* _modules = nullptr;
    std::filesystem::path _sharedModuleRoot;
    std::shared_ptr<const void> _sharedReleaseLease;
    ModuleHandle _module;
    CapabilityLease<project::abi::ProjectManagerApi> _api;
    CapabilityLease<project::abi::ProjectBuildApi> _buildApi;
    CapabilityLease<project::abi::ProjectSettingsApi> _settingsApi;
    CapabilityLease<project::abi::ProjectWorkspaceApi> _workspaceApi;
    CapabilityLease<project::abi::ProjectProfileEditApi> _editApi;
    CapabilityLease<package::abi::PackageManagerApi> _packageApi;
    CapabilityLease<package::abi::PackageLifecycleApi> _packageLifecycle;
    project::abi::ProjectSessionHandle _session;
    project::abi::ProjectProfileEditHandle _pendingEdit;
    std::optional<ProjectOpenResult> _pendingEditPlan;
    std::filesystem::path _launchProfile;
    std::optional<project::abi::ProjectBuildHandle> _preparedBuildCleanup;
    ProjectOpenResult _current;
    std::optional<ProjectOpenResult> _pendingPlan;
    project::abi::ProjectPlanCandidateHandle _pendingCandidate;
    std::uint64_t _pendingObservedGeneration = 0;
    std::uint64_t _pendingCandidateFingerprint = 0;
    std::filesystem::path _manifest;
    std::filesystem::path _library;
    std::filesystem::path _bootstrapConfiguration;
    FileStamp _manifestStamp;
    FileStamp _libraryStamp;
    FileStamp _bootstrapConfigurationStamp;
    std::chrono::milliseconds _pollInterval{250};
    std::chrono::steady_clock::time_point _nextPoll{};
};

}  // namespace tye::service

#endif  // TYE_BOOTSTRAPPER_DEFAULT_SERVICE_PROJECT_SESSION_HPP
