#ifndef TYE_CORE_SCHEDULER_DIAGNOSTICS_HPP
#define TYE_CORE_SCHEDULER_DIAGNOSTICS_HPP

// Host-only diagnostic contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <Executor/include/coreOnly/tye/execution/RuntimePlan.hpp>
#include <Executor/include/coreOnly/tye/executor/ExecutionTrace.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <Scheduler/include/Interface/tye/system/BoundaryContract.hpp>
#include <Scheduler/include/Interface/tye/system/CommandAccess.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>

namespace tye {

class ISystemHost;
struct SchedulerSnapshot;

struct SystemHostCommandDiagnostic final {
    LogicalCommandId Id;
    std::string Name;
    ModuleGenerationOwner Owner;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    bool BindingAttempted = false;
    std::vector<Error> BindingDiagnostics;
};

struct SystemHostDependencyDiagnostic final {
    LogicalCommandId Command;
    LogicalCommandId Dependency;
};

struct SystemHostDiagnosticNode final {
    SystemHostId Id = 0;
    SystemHostId Parent = 0;
    std::string Name;
    ModuleGenerationOwner Owner;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    BoundaryContract Boundary;
    std::uint64_t Revision = 0;
    std::uint64_t LocalRevision = 0;
    std::uint64_t CheckPointRevision = 0;
    std::size_t LocalCommands = 0;
    std::size_t LocalDependencies = 0;
    std::size_t LocalCheckPoints = 0;
    std::vector<SystemHostCommandDiagnostic> Commands;
    std::vector<SystemHostDependencyDiagnostic> Dependencies;
};

struct SystemHostTreeDiagnosticSnapshot final {
    std::uint64_t RootRevision = 0;
    bool Detailed = true;
    bool Complete = true;
    std::optional<Error> Failure;
    std::vector<SystemHostDiagnosticNode> Nodes;
};

class SystemHostDiagnosticInspector final {
public:
    static Result<SystemHostTreeDiagnosticSnapshot> Capture(
        const ISystemHost& root,
        bool detailed = true);
};

enum class DiagnosticGraphState : std::uint8_t {
    Active,
    Candidate,
    Blocked,
    Failed,
    Retired,
};

enum class DiagnosticExecutionBuildState : std::uint8_t {
    Pending,
    Ready,
    Queued,
    Publishing,
    Published,
    Failed,
    Cancelled,
    Superseded,
};

struct DiagnosticExecutionBuildTicket final {
    std::uint64_t RequestGeneration = 0;
    std::uint64_t BasePlanGeneration = 0;
    ExecutionPlanVersion BaseVersion;
};

struct SchedulerCommandDiagnostic final {
    ExecutionNodeId Node;
    std::string Name;
    ModuleGenerationOwner Owner;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    std::vector<SchedulerScopeId> Scopes;
};

struct SchedulerAccessDiagnostic final {
    LogicalCommandId Command;
    CommandAccessKey Key;
    CommandAccessMode Mode = CommandAccessMode::Read;
    std::string Name;
    std::uint64_t LayoutRevision = 0;
};

struct SchedulerResourceLayoutDiagnostic final {
    CommandAccessKey Owner;
    std::uint64_t LayoutRevision = 0;
};

struct SchedulerHostPortDiagnostic final {
    std::uint64_t PortIdentity = 0;
    std::uint64_t ConnectionIdentity = 0;
    TypeId Port = 0;
    ModuleGenerationOwner Provider;
    ModuleGenerationOwner Consumer;
    PlanUnitId ProviderUnit;
    PlanUnitId ConsumerUnit;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
    std::uint64_t ScopeRevision = 0;
};

struct SchedulerLauncherBindingDiagnostic final {
    std::uint64_t BindingIdentity = 0;
    std::uint64_t Revision = 0;
    WorldHandle World;
    TypeId Launcher = 0;
    TypeId Control = 0;
    ModuleGenerationOwner Owner;
    std::uint64_t PortIdentity = 0;
    PlanUnitId LauncherUnit;
    PlanUnitId WorldUnit;
    abi::LauncherActivation Activation = abi::LauncherActivation::OnDemand;
};

struct SchedulerPlanUnitDiagnostic final {
    PlanUnitId Id;
    PlanUnitRevision Revision;
    PlanUnitFingerprint Fingerprint;
    ExecutionPlanVersion Version;
    RuntimePlanValidationMode Validation = RuntimePlanValidationMode::Inherit;
    RuntimePlanUnitScopeKind Scope = RuntimePlanUnitScopeKind::Core;
    std::optional<SchedulerScopeId> PrimaryScope;
    SystemHostId SourceHost = 0;
    std::uint64_t SourceRevision = 0;
    std::vector<SchedulerCommandDiagnostic> Commands;
    // Source scopes may be logical Plan records, not live ISystemHost nodes.
    std::vector<CommandPackageHost> SourceHosts;
    std::vector<CommandPackageEdge> Edges;
    std::vector<CommandExport> Exports;
    std::vector<ScopedCheckPointDefinition> CheckPoints;
    std::vector<CommandCheckPointPlacement> Placements;
    std::vector<SchedulerAccessDiagnostic> Accesses;
    std::vector<RuntimePlanModulePin> ModulePins;
    std::vector<SchedulerResourceLayoutDiagnostic> ResourceLayouts;
    std::vector<RuntimePlanCapabilityBinding> Capabilities;
    std::vector<SchedulerHostPortDiagnostic> HostPorts;
    std::vector<SchedulerLauncherBindingDiagnostic> LauncherBindings;
};

struct SchedulerPlanDiagnostic final {
    CompiledDiagnosticCollectionView Compiled;
    // Authoritative plan membership, independent of successful graph capture.
    std::vector<std::uint64_t> ExpectedCompiledPartitions;
    DiagnosticGraphState State = DiagnosticGraphState::Candidate;
    DiagnosticExecutionBuildState BuildState =
        DiagnosticExecutionBuildState::Pending;
    DiagnosticExecutionBuildTicket BuildTicket;
    std::uint64_t PlanGeneration = 0;
    ExecutionPlanVersion Version;
    std::uint64_t ClosureId = 0;
    bool GlobalClosure = false;
    bool DetailAvailable = true;
    std::size_t Partitions = 0;
    std::optional<Error> Failure;
    std::vector<SchedulerPlanUnitDiagnostic> Units;
    std::vector<RuntimePlanRelation> Relations;
};

struct SchedulerDiagnosticSnapshot final {
    bool CompiledCaptureEnabled = false;
    GraphDiagnosticAvailability TraceAvailability = GraphDiagnosticAvailability::Disabled;
    const char* TraceReason = "capture_disabled";
    std::shared_ptr<const ExecutionTraceSnapshot> Trace;
    std::uint64_t PublicationRevision = 0;
    bool Detailed = true;
    bool Complete = true;
    std::optional<Error> Failure;
    SystemHostTreeDiagnosticSnapshot SystemHosts;
    std::vector<SchedulerPlanDiagnostic> Plans;
};

Result<SchedulerPlanDiagnostic> CaptureSchedulerPlanDiagnostic(
    const RuntimePlanSnapshot& plan,
    bool detailed = true);
Result<SchedulerPlanUnitDiagnostic> CaptureSchedulerPlanUnitDiagnostic(
    const RuntimePlanUnit& unit,
    bool detailed = true);

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_DIAGNOSTICS_HPP
