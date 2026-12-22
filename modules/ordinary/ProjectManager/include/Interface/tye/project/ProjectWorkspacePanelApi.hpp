#ifndef TYE_PROJECT_WORKSPACE_PANEL_API_HPP
#define TYE_PROJECT_WORKSPACE_PANEL_API_HPP

#include <cstddef>
#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::project::abi {

inline constexpr std::size_t MaxWorkspaceActionValue = 1024;
inline constexpr std::size_t MaxWorkspaceActionWorld = 128;

struct WorkspaceText final {
    const char* Data = nullptr;
    std::size_t Size = 0;
};

enum class WorkspaceActionKind : std::uint8_t {
    SetRetainHistory,
    SetStaticModule,
    SetWorldModule,
    SetModuleWatch,
    SetPluginEnabled,
    SetPluginWorld,
    UpgradePluginProfile,
    InstallLocalPlugin,
    CommitCandidate,
    CancelCandidate,
    // Value=C++ identifier, World=project-relative owner manifest, Enabled=0.
    CreateMarkerDeclaration,
    AddWorldExecutionDependency,
    Invalid = 255,
};

struct WorkspaceAction final {
    std::uint32_t StructSize = sizeof(WorkspaceAction);
    WorkspaceActionKind Kind = WorkspaceActionKind::Invalid;
    std::uint8_t Enabled = 0;
    std::uint16_t Reserved = 0;
    std::uint64_t ExpectedRevision = 0;
    char Value[MaxWorkspaceActionValue]{};
    char World[MaxWorkspaceActionWorld]{};
    // Stable module/port identities plus the live World identity. Never persist rows.
    std::uint64_t WorldIdentity = 0;
    std::uint64_t FirstPort = 0;
    std::uint64_t SecondPort = 0;
    char FirstModule[256]{};
    char SecondModule[256]{};
};

struct WorkspaceModule final {
    WorkspaceText Id;
    WorkspaceText Name;
    WorkspaceText Version;
    WorkspaceText Dependencies;
    const WorkspaceText* InstalledWorlds = nullptr;
    std::size_t InstalledWorldCount = 0;
    std::uint8_t StaticInstalled = 0;
    std::uint8_t Watch = 0;
    // Read-only projection of the module manifest kind.
    std::uint8_t Kind = 2;
};

struct WorkspacePlugin final {
    WorkspaceText Id;
    WorkspaceText Version;
    WorkspaceText Manifest;
    std::uint8_t Enabled = 0;
    const WorkspaceText* Worlds = nullptr;
    std::size_t WorldCount = 0;
};

struct WorkspaceWorld final {
    WorkspaceText Key;
    WorkspaceText Name;
    std::uint64_t RuntimeIdentity = 0;
};

struct WorkspaceExecutionCommand final {
    std::uint64_t WorldIdentity = 0;
    WorkspaceText Name;
    WorkspaceText ModuleId;
    WorkspaceText HostName;
    std::uint64_t Host = 0;
    std::uint32_t Slot = 0;
    std::uint32_t Generation = 0;
    std::uint32_t Expansion = 0;
    std::uint32_t Affinity = 0;
    TypeId ControlType = 0; // Zero means no proven containing Control.
    std::uint64_t CodeGeneration = 0;
};
struct WorkspaceExecutionControl final {
    std::uint64_t WorldIdentity = 0;
    TypeId Type = 0;
    WorkspaceText Name;
    WorkspaceText ModuleId;
    std::uint64_t CodeGeneration = 0;
    std::uint64_t Host = 0;
};
struct WorkspaceExecutionEdge final {
    std::uint32_t First = 0;
    std::uint32_t Second = 0;
    std::uint32_t Kind = 0;
};
struct WorkspaceExecutionPort final {
    std::uint64_t WorldIdentity = 0;
    WorkspaceText ModuleId;
    WorkspaceText StableName;
    WorkspaceText Name;
    std::uint64_t Port = 0;
};

// Borrowed strings and arrays are valid only during Publish. This is an
// Editor projection, never a second authoritative project or runtime state.
struct WorkspaceSnapshot final {
    std::uint32_t StructSize = sizeof(WorkspaceSnapshot);
    WorkspaceText ProjectId;
    WorkspaceText ProjectModuleId;
    WorkspaceText Status;
    WorkspaceText ErrorCode;
    WorkspaceText ErrorMessage;
    std::uint64_t SettingsRevision = 0;
    std::uint8_t RetainHistory = 0;
    std::uint8_t CandidatePending = 0;
    std::uint8_t RequiresRestart = 0;
    const WorkspaceModule* Modules = nullptr;
    std::size_t ModuleCount = 0;
    const WorkspacePlugin* Plugins = nullptr;
    std::size_t PluginCount = 0;
    const WorkspaceWorld* Worlds = nullptr;
    std::size_t WorldCount = 0;
    std::uint64_t ExecutionRevision = 0;
    std::uint8_t ExecutionComplete = 0;
    const WorkspaceExecutionCommand* ExecutionCommands = nullptr;
    std::size_t ExecutionCommandCount = 0;
    const WorkspaceExecutionEdge* ExecutionEdges = nullptr;
    std::size_t ExecutionEdgeCount = 0;
    const WorkspaceExecutionPort* ExecutionPorts = nullptr;
    std::size_t ExecutionPortCount = 0;
    const WorkspaceExecutionControl* ExecutionControls = nullptr;
    std::size_t ExecutionControlCount = 0;
};

// Implemented by the project's Static module. The Host alone consumes actions
// and uses its ProjectSession to validate and commit them.
struct WorkspaceProjectBinding final {
    std::uint32_t StructSize = sizeof(WorkspaceProjectBinding);
    std::uint32_t Reserved = 0;
    WorkspaceText ProjectId;
    WorkspaceText ProviderModuleId;
};

struct ProjectWorkspacePanelApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.project.workspace_panel");
    static constexpr std::uint32_t TyeCapabilityVersion = 6;
    static constexpr std::uint64_t TyeCapabilityContractHash = MakeTypeId(
        "tye.project.workspace_panel.v6;explicit-project-binding;copied-world-execution;validated-order-intent;copied-control-instances");

    std::uint32_t StructSize = sizeof(ProjectWorkspacePanelApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    // Borrowed strings live only for this call; copy before returning. Binding
    // is immutable per Static instance and repeated identical binds succeed.
    std::uint32_t (*BindProject)(void*, const WorkspaceProjectBinding*) noexcept = nullptr;
    std::uint32_t (*Take)(void*, WorkspaceAction*) noexcept = nullptr;
    std::uint32_t (*Publish)(void*, const WorkspaceSnapshot*) noexcept = nullptr;
};

}  // namespace tye::project::abi

#endif
