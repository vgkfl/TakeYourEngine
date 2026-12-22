#ifndef TYE_PROJECT_PROJECT_MANAGER_API_HPP
#define TYE_PROJECT_PROJECT_MANAGER_API_HPP

#include <cstddef>
#include <cstdint>

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ProjectManager/include/Interface/tye/package/PackageManagerApi.hpp>

namespace tye::project::abi {

using StringView = ::tye::package::abi::StringView;

enum class ProjectValidationMode : std::uint8_t {
    Release = 0,
    Debug = 1,
    Safe = 2,
};

struct ProjectOpenRequest final {
    std::uint32_t StructSize = sizeof(ProjectOpenRequest);
    StringView ProjectRoot;
    StringView LaunchProfile;
    // Optional suffix. The Host holds the selected engine release for the session.
    StringView SharedModuleRoot;
};
inline constexpr std::size_t ProjectOpenRequestPrefix = offsetof(ProjectOpenRequest, SharedModuleRoot);

using SetProjectIdentityFunction = std::uint32_t (*)(
    void*, StringView, StringView, ::tye::abi::ModuleError*) noexcept;
using SetCacheRootFunction = std::uint32_t (*)(
    void*, StringView, ::tye::abi::ModuleError*) noexcept;
using AddInputDependencyFunction = std::uint32_t (*)(
    void*, StringView, ::tye::abi::ModuleError*) noexcept;
using SetResourceRootsFunction = std::uint32_t (*)(
    void*, StringView, StringView, ::tye::abi::ModuleError*) noexcept;

enum class ProjectResourceDirtyPolicy : std::uint8_t {
    Reject = 0,
};

struct ProjectResourceUpdateView final {
    std::uint32_t StructSize = sizeof(ProjectResourceUpdateView);
    std::uint32_t PollMilliseconds = 250;
    std::uint64_t MaxPendingBytes = 256ull * 1024ull * 1024ull;
    std::uint64_t MaxPendingBytesPerSource = 64ull * 1024ull * 1024ull;
    std::uint32_t MaxConcurrentPrepares = 2;
    std::uint8_t Watch = 1;
    ProjectResourceDirtyPolicy DirtyPolicy =
        ProjectResourceDirtyPolicy::Reject;
    std::uint16_t Reserved = 0;
};

using SetResourceUpdatePolicyFunction = std::uint32_t (*)(
    void*, const ProjectResourceUpdateView*,
    ::tye::abi::ModuleError*) noexcept;
using AddDataCatalogFunction = std::uint32_t (*)(
    void*, StringView, StringView, StringView,
    ::tye::abi::ModuleError*) noexcept;
using AddImporterFunction = std::uint32_t (*)(
    void*, StringView, StringView, StringView, StringView,
    const StringView*, std::uint32_t,
    ::tye::abi::ModuleError*) noexcept;
using AddModuleFunction = std::uint32_t (*)(
    void*, StringView, std::uint32_t, ::tye::abi::ModuleError*) noexcept;
using AddStaticInstallFunction = std::uint32_t (*)(
    void*, StringView, ::tye::abi::ModuleError*) noexcept;
using AddWorldFunction = std::uint32_t (*)(
    void*, StringView, StringView, ProjectValidationMode,
    ::tye::abi::ModuleError*) noexcept;
using AddWorldInstallFunction = std::uint32_t (*)(
    void*, StringView, StringView, ::tye::abi::ModuleError*) noexcept;

// v5: explicit project-owned selection. Strings are borrowed only during the
// sink call. A zero codec is valid only with an empty provider (catalog codec).
struct ProjectResourceRepresentationView final {
    std::uint32_t StructSize = sizeof(ProjectResourceRepresentationView);
    std::uint32_t Reserved = 0;
    std::uint64_t StableType = 0;
    std::uint64_t Representation = 0;
    std::uint64_t Recipe = 0;
    StringView CatalogId;
    StringView ProviderModuleId;
    std::uint64_t CodecId = 0;
};

using AddResourceRepresentationFunction = std::uint32_t (*)(
    void*, const ProjectResourceRepresentationView*,
    ::tye::abi::ModuleError*) noexcept;
using AddWorldCommandPortDependencyFunction = std::uint32_t (*)(
    void*, StringView, StringView, StringView, StringView, StringView,
    StringView, ::tye::abi::ModuleError*) noexcept;
using SetWorldStartActiveFunction = std::uint32_t (*)(
    void*, StringView, std::uint8_t, ::tye::abi::ModuleError*) noexcept;
using AddWorldOptionalCommandFunction = std::uint32_t (*)(
    void*, StringView, StringView, ::tye::abi::ModuleError*) noexcept;

struct ProjectPlanSink final {
    std::uint32_t StructSize = sizeof(ProjectPlanSink);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    SetProjectIdentityFunction SetIdentity = nullptr;
    SetCacheRootFunction SetCacheRoot = nullptr;
    AddInputDependencyFunction AddInputDependency = nullptr;
    SetResourceRootsFunction SetResourceRoots = nullptr;
    SetResourceUpdatePolicyFunction SetResourceUpdatePolicy = nullptr;
    AddDataCatalogFunction AddDataCatalog = nullptr;
    AddImporterFunction AddImporter = nullptr;
    AddModuleFunction AddModule = nullptr;
    AddStaticInstallFunction AddStaticInstall = nullptr;
    AddWorldFunction AddWorld = nullptr;
    AddWorldInstallFunction AddWorldInstall = nullptr;
    AddResourceRepresentationFunction AddResourceRepresentation = nullptr;
    AddWorldCommandPortDependencyFunction AddWorldCommandPortDependency = nullptr;
    SetWorldStartActiveFunction SetWorldStartActive = nullptr;
    AddWorldOptionalCommandFunction AddWorldOptionalCommand = nullptr;
};

struct ProjectSessionHandle final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }
};

struct ProjectPlanCandidateHandle final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }
};

enum class ProjectRefreshKind : std::uint8_t {
    Unchanged,
    CandidateReady,
};

struct ProjectRefreshResult final {
    std::uint32_t StructSize = sizeof(ProjectRefreshResult);
    ProjectRefreshKind Kind = ProjectRefreshKind::Unchanged;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::uint64_t ObservedGeneration = 0;
    ProjectPlanCandidateHandle Candidate;
    std::uint64_t CandidateFingerprint = 0;
};

enum class ProjectCommitStatus : std::uint8_t {
    Committed = 0,
    Stale = 1,
    RetryableFailure = 2,
};

struct ProjectCommitResult final {
    std::uint32_t StructSize = sizeof(ProjectCommitResult);
    ProjectCommitStatus Status = ProjectCommitStatus::RetryableFailure;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::uint64_t CommittedGeneration = 0;
    ProjectPlanCandidateHandle Candidate;
    std::uint64_t CandidateFingerprint = 0;
};

struct ProjectManagerApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.manager");
    static constexpr std::uint32_t TyeCapabilityVersion = 8;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.project.manager.v8;world-optional-command-selection");

    std::uint32_t StructSize = sizeof(ProjectManagerApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*OpenProject)(
        void*, const ProjectOpenRequest*, ProjectSessionHandle*,
        ProjectPlanSink*, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*PrepareRefresh)(
        void*, ProjectSessionHandle, ProjectRefreshResult*, ProjectPlanSink*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*CommitRefresh)(
        void*, ProjectSessionHandle, ProjectPlanCandidateHandle,
        ProjectCommitResult*, ::tye::abi::ModuleError*) noexcept = nullptr;
    void (*CancelRefresh)(
        void*, ProjectSessionHandle,
        ProjectPlanCandidateHandle) noexcept = nullptr;
    std::uint32_t (*CloseProject)(
        void*, ProjectSessionHandle,
        ::tye::abi::ModuleError*) noexcept = nullptr;
};

struct ProjectProfileEditHandle final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }
};

enum class ProjectProfileEditStatus : std::uint8_t {
    Committed = 0,
    Stale = 1,
    RetryableFailure = 2,
};

enum class ProjectProfileEditOperationKind : std::uint8_t {
    WorldModule = 0,
    WorldStartActive = 1,
    WorldValidation = 2,
    StaticModule = 3,
    ModuleWatch = 4,
    UpgradePluginProfile = 5,
    PluginEnable = 6,
    PluginWorld = 7,
    WorldOptionalCommand = 8,
    WorldExecutionDependency = 9,
};

struct ProjectProfileEditOperation final {
    std::uint32_t StructSize = sizeof(ProjectProfileEditOperation);
    ProjectProfileEditOperationKind Kind = ProjectProfileEditOperationKind::WorldModule;
    std::uint8_t Enabled = 0;
    std::uint16_t Reserved = 0;
    StringView WorldKey;
    // Module ID for module operations, plugin ID for plugin operations,
    // release/debug/safe for WorldValidation; empty for UpgradePluginProfile.
    StringView Value;
    // WorldExecutionDependency only: named exported endpoints. Enabled must be 1.
    StringView FirstModule;
    StringView FirstPort;
    StringView SecondModule;
    StringView SecondPort;
};

enum class ProjectProfileSelectionKind : std::uint8_t {
    StaticModule = 0,
    WorldModule = 1,
    ModuleWatch = 2,
    PluginEnabled = 3,
    PluginWorld = 4,
    WorldOptionalCommand = 5,
};

struct ProjectProfileSelectionView final {
    std::uint32_t StructSize = sizeof(ProjectProfileSelectionView);
    ProjectProfileSelectionKind Kind = ProjectProfileSelectionKind::StaticModule;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    StringView WorldKey;
    StringView Value;
};

struct ProjectProfileSelectionSink final {
    std::uint32_t StructSize = sizeof(ProjectProfileSelectionSink);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*AddSelection)(
        void*, const ProjectProfileSelectionView*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
};

// Discovery profiles are authoring drafts. RequiresDiscovery explicitly marks
// their preview as unavailable for runtime adoption until a matching build.
// Commit writes only the profile; normal Open/Refresh still validate discovery.
struct ProjectProfileEditApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.profile_edit");
    static constexpr std::uint32_t TyeCapabilityVersion = 8;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.project.profile_edit.v8;explicit-authoring-discovery-state");

    std::uint32_t StructSize = sizeof(ProjectProfileEditApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*Prepare)(
        void*, const ProjectOpenRequest*, StringView,
        ProjectProfileEditHandle*, ProjectPlanSink*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*Commit)(
        void*, ProjectProfileEditHandle, ProjectProfileEditStatus*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    void (*Cancel)(void*, ProjectProfileEditHandle) noexcept = nullptr;
    std::uint32_t (*Begin)(
        void*, const ProjectOpenRequest*, ProjectProfileEditHandle*,
        ProjectPlanSink*, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*Apply)(
        void*, ProjectProfileEditHandle, const ProjectProfileEditOperation*,
        ProjectPlanSink*, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*ReadSelections)(
        void*, ProjectProfileEditHandle, ProjectProfileSelectionSink*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*RequiresDiscovery)(void*, ProjectProfileEditHandle,
        std::uint32_t*, ::tye::abi::ModuleError*) noexcept = nullptr;
};

// Package operations have their own API within this module. Existing project
// plugin names retain the unchanged v2 wire contract.
using ProjectPluginInfoView = ::tye::package::abi::PackageInfoView;
using ProjectPluginSink = ::tye::package::abi::PackageSink;
using ProjectPluginInstallApi = ::tye::package::abi::PackageManagerApi;

enum class ProjectEntryKind : std::uint8_t {
    File = 0,
    Directory = 1,
    Symlink = 2,
    Other = 3,
};

struct ProjectDirectoryEntryView final {
    std::uint32_t StructSize = sizeof(ProjectDirectoryEntryView);
    ProjectEntryKind Kind = ProjectEntryKind::Other;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    // Both paths are project-relative and borrowed only during AddEntry.
    StringView Path;
    StringView Name;
};

using AddProjectDirectoryEntryFunction = std::uint32_t (*)(
    void*, const ProjectDirectoryEntryView*,
    ::tye::abi::ModuleError*) noexcept;

struct ProjectDirectorySink final {
    std::uint32_t StructSize = sizeof(ProjectDirectorySink);
    void* Context = nullptr;
    AddProjectDirectoryEntryFunction AddEntry = nullptr;
};

// Project-owned source authoring; these values never register runtime types.
enum class ProjectMarkerKind : std::uint8_t { Marker = 1, Tag = 2, Layer = 3 };
struct ProjectMarkerDeclaration final {
    std::uint32_t StructSize = sizeof(ProjectMarkerDeclaration);
    ProjectMarkerKind Kind = ProjectMarkerKind::Marker;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    StringView Manifest;
    StringView Name;
};

// Project tree discovery and bounded declaration creation. Empty Directory selects the root.
// A failed call may have emitted a prefix; callers must discard that result.
// Symlinks are listed but cannot be used to traverse outside the project root.
struct ProjectWorldFile final {
    std::uint32_t StructSize = sizeof(ProjectWorldFile);
    char Key[129]{};
    char Name[257]{};
};

struct ProjectWorkspaceApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.workspace");
    static constexpr std::uint32_t TyeCapabilityVersion = 3;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.project.workspace.v3;directory;compiled-marker-declaration;world-file-resolution");

    std::uint32_t StructSize = sizeof(ProjectWorkspaceApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*ListDirectory)(
        void*, ProjectSessionHandle, StringView,
        ProjectDirectorySink*, ::tye::abi::ModuleError*) noexcept = nullptr;
    // Creates Data/Markers/Name.hpp relative to the manifest's owner directory,
    // appends one manifest entry, and leaves schema generation/build explicit.
    // Failure preserves the manifest and removes this call's new declaration.
    std::uint32_t (*CreateMarkerDeclaration)(void*, ProjectSessionHandle,
        const ProjectMarkerDeclaration*, ::tye::abi::ModuleError*) noexcept = nullptr;
    // Resolve a .world file against the session's committed Profile. Does not
    // activate, rewrite startup flags or accept undeclared/ambiguous content.
    std::uint32_t (*ResolveWorldFile)(void*, ProjectSessionHandle, StringView,
        ProjectWorldFile*, ::tye::abi::ModuleError*) noexcept = nullptr;
};

struct ProjectBuildHandle final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }
};

struct ProjectBuildRequest final {
    std::uint32_t StructSize = sizeof(ProjectBuildRequest);
    // Empty selects build.json at the project root. Paths are workspace-relative.
    StringView Description;
};

using BuildPathFunction = std::uint32_t (*)(
    void*, StringView, ::tye::abi::ModuleError*) noexcept;

struct ProjectCmakeBuild final {
    std::uint32_t StructSize = sizeof(ProjectCmakeBuild);
    StringView Directory;
    StringView Target;
    StringView Artifact;
};

struct ProjectBuildPlanSink final {
    std::uint32_t StructSize = sizeof(ProjectBuildPlanSink);
    void* Context = nullptr;
    BuildPathFunction SetCandidateDirectory = nullptr;
    BuildPathFunction SetOutputArtifact = nullptr;
    BuildPathFunction AddSource = nullptr;
    BuildPathFunction AddIncludeRoot = nullptr;
    std::uint32_t (*SetCmakeBuild)(void*, const ProjectCmakeBuild*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
};

enum class ProjectBuildPhase : std::uint8_t {
    Prepared = 0,
    Running = 1,
    CancelRequested = 2,
    Succeeded = 3,
    Failed = 4,
    Cancelled = 5,
};

enum class ProjectBuildCompletion : std::uint8_t {
    Succeeded = 0,
    Failed = 1,
    Cancelled = 2,
};

struct ProjectBuildStatus final {
    std::uint32_t StructSize = sizeof(ProjectBuildStatus);
    ProjectBuildPhase Phase = ProjectBuildPhase::Prepared;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::uint64_t ActiveArtifactGeneration = 0;
    std::uint64_t DiagnosticBytes = 0;
    std::int32_t ExitCode = 0;
    std::uint32_t HasExitCode = 0;
};

struct ProjectBuildCompletionReport final {
    std::uint32_t StructSize = sizeof(ProjectBuildCompletionReport);
    ProjectBuildCompletion Completion = ProjectBuildCompletion::Failed;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::int32_t ExitCode = 0;
    std::uint32_t HasExitCode = 0;
    StringView DiagnosticCode;
    StringView DiagnosticMessage;
};

struct ProjectBuildStatusSink final {
    std::uint32_t StructSize = sizeof(ProjectBuildStatusSink);
    void* Context = nullptr;
    // Both strings are borrowed only for this call. Empty artifact means none.
    BuildPathFunction SetActiveArtifact = nullptr;
    BuildPathFunction SetDiagnosticCode = nullptr;
    BuildPathFunction SetDiagnostic = nullptr;
};

// The Host owns process execution. This capability owns the validated plan,
// single-flight admission, cancellation intent and publication of results.
// A running request stays active after CancelBuild until ReportBuildResult.
struct ProjectBuildApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.build");
    static constexpr std::uint32_t TyeCapabilityVersion = 2;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.project.build.v2.cmake_candidate");

    std::uint32_t StructSize = sizeof(ProjectBuildApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*PrepareBuild)(
        void*, ProjectSessionHandle, const ProjectBuildRequest*,
        ProjectBuildHandle*, ProjectBuildPlanSink*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*MarkBuildRunning)(
        void*, ProjectBuildHandle, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*QueryBuild)(
        void*, ProjectBuildHandle, ProjectBuildStatus*,
        ProjectBuildStatusSink*, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*CancelBuild)(
        void*, ProjectBuildHandle, ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*ReportBuildResult)(
        void*, ProjectBuildHandle, const ProjectBuildCompletionReport*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*ReleaseBuild)(
        void*, ProjectBuildHandle, ::tye::abi::ModuleError*) noexcept = nullptr;
};

struct ProjectSettingsView final {
    std::uint32_t StructSize = sizeof(ProjectSettingsView);
    std::uint8_t RetainHistory = 0;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    // Content fingerprint used for optimistic conflict detection.
    std::uint64_t Revision = 0;
    char Name[257]{};
};

enum class ProjectSettingsWriteStatus : std::uint8_t {
    Committed = 0,
    Stale = 1,
    RetryableFailure = 2,
};

// Settings are stored in project.json. Publication does not apply a live Host
// assembly; callers must separately observe and commit a project refresh.
struct ProjectSettingsApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.settings");
    static constexpr std::uint32_t TyeCapabilityVersion = 2;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.project.settings.v2;retain-history;bounded-utf8-display-name;expected-revision;atomic-values");

    std::uint32_t StructSize = sizeof(ProjectSettingsApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*Read)(
        void*, ProjectSessionHandle, ProjectSettingsView*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*SetRetainHistory)(
        void*, ProjectSessionHandle, std::uint64_t expectedRevision,
        std::uint8_t retainHistory, ProjectSettingsWriteStatus*,
        ::tye::abi::ModuleError*) noexcept = nullptr;
    std::uint32_t (*Write)(void*,ProjectSessionHandle,const ProjectSettingsView*,
        ProjectSettingsWriteStatus*,::tye::abi::ModuleError*)noexcept=nullptr;
};

}  // namespace tye::project::abi

#endif  // TYE_PROJECT_PROJECT_MANAGER_API_HPP
