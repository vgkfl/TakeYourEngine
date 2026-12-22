#ifndef TYE_CORE_EXECUTION_ASYNC_RUNTIME_TYPES_HPP
#define TYE_CORE_EXECUTION_ASYNC_RUNTIME_TYPES_HPP

// Internal kernel contract. This header is never installed for modules.

#include <ModuleSdk/include/Interface/tye/common/WorkCApi.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <limits>
#include <vector>

#include <common/include/coreOnly/tye/common/AsyncHostPolicy.hpp>
#include <common/include/coreOnly/tye/common/HostInterfaceSupport.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/Interface/tye/module/ModuleError.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <Scheduler/include/Support/tye/system/CommandPackage.hpp>

namespace tye {

enum class AsyncHostFeature : std::uint64_t {
    WorkToken = 1ull << 0u,
    Trigger = 1ull << 1u,
    ResultBorrow = 1ull << 2u,
    LocalState = 1ull << 3u,
    TaskGroup = 1ull << 4u,
    CompletionAdapter = 1ull << 5u,
    StructuredTask = 1ull << 6u,
    AccessGrant = 1ull << 7u,
    TriggerOccurrence = 1ull << 8u,
};

constexpr std::uint64_t AsyncHostFeatureBit(AsyncHostFeature feature) noexcept {
    return static_cast<std::uint64_t>(feature);
}

constexpr std::uint64_t AsyncWorkHostFeatures =
    AsyncHostFeatureBit(AsyncHostFeature::WorkToken) |
    AsyncHostFeatureBit(AsyncHostFeature::Trigger) |
    AsyncHostFeatureBit(AsyncHostFeature::ResultBorrow) |
    AsyncHostFeatureBit(AsyncHostFeature::LocalState) |
    AsyncHostFeatureBit(AsyncHostFeature::CompletionAdapter);

constexpr std::uint64_t AllAsyncHostFeatures =
    AsyncWorkHostFeatures |
    AsyncHostFeatureBit(AsyncHostFeature::TaskGroup) |
    AsyncHostFeatureBit(AsyncHostFeature::StructuredTask) |
    AsyncHostFeatureBit(AsyncHostFeature::AccessGrant) |
    AsyncHostFeatureBit(AsyncHostFeature::TriggerOccurrence);

constexpr bool HasAsyncHostFeature(
    std::uint64_t granted,
    AsyncHostFeature feature) noexcept {
    return (granted & AsyncHostFeatureBit(feature)) != 0;
}

enum class AsyncScopeKind : std::uint8_t {
    Invalid,
    World,
    Static,
    Core,
};

// Execution-owned identity. Executor compares it but never interprets World
// lifecycle policy.
struct AsyncScopeIdentity final {
    AsyncScopeKind Kind = AsyncScopeKind::Invalid;
    std::uint64_t Identity = 0;
    std::uint64_t Generation = 0;

    constexpr AsyncScopeIdentity() noexcept = default;
    constexpr AsyncScopeIdentity(
        std::uint32_t index,
        std::uint32_t generation) noexcept
        : Kind(AsyncScopeKind::World),
          Identity(index),
          Generation(generation) {}
    constexpr AsyncScopeIdentity(WorldHandle world) noexcept
        : AsyncScopeIdentity(world.Index, world.Generation) {}
    constexpr AsyncScopeIdentity(
        AsyncScopeKind kind,
        std::uint64_t identity,
        std::uint64_t generation) noexcept
        : Kind(kind), Identity(identity), Generation(generation) {}

    constexpr AsyncScopeIdentity& operator=(WorldHandle world) noexcept {
        Kind = AsyncScopeKind::World;
        Identity = world.Index;
        Generation = world.Generation;
        return *this;
    }

    [[nodiscard]] static constexpr AsyncScopeIdentity World(
        WorldHandle world) noexcept {
        return AsyncScopeIdentity(world);
    }
    [[nodiscard]] static constexpr AsyncScopeIdentity Static(
        std::uint64_t identity,
        std::uint64_t generation) noexcept {
        return {AsyncScopeKind::Static, identity, generation};
    }
    [[nodiscard]] static constexpr AsyncScopeIdentity Core(
        std::uint64_t identity,
        std::uint64_t generation) noexcept {
        return {AsyncScopeKind::Core, identity, generation};
    }
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        if (Kind == AsyncScopeKind::Invalid || Generation == 0) {
            return false;
        }
        if (Kind == AsyncScopeKind::World) {
            return Identity != Handle<void>::InvalidIndex &&
                Identity <= std::numeric_limits<std::uint32_t>::max() &&
                Generation <= std::numeric_limits<std::uint32_t>::max();
        }
        return Identity != 0;
    }
    [[nodiscard]] constexpr WorldHandle AsLegacyWorld() const noexcept {
        return Kind == AsyncScopeKind::World && IsValid()
            ? WorldHandle{static_cast<std::uint32_t>(Identity),
                          static_cast<std::uint32_t>(Generation)}
            : WorldHandle{};
    }

    friend constexpr bool operator==(
        const AsyncScopeIdentity&,
        const AsyncScopeIdentity&) = default;
    friend constexpr bool operator==(
        AsyncScopeIdentity left,
        WorldHandle right) noexcept {
        return left == AsyncScopeIdentity(right);
    }
};

[[nodiscard]] constexpr AsyncScopeIdentity MakeStaticAsyncScopeIdentity(
    ModuleGenerationOwner owner) noexcept {
    if (!owner.IsValid()) return {};
    return AsyncScopeIdentity::Static(
        ((static_cast<std::uint64_t>(owner.Module.Index) + 1u) << 32u) |
            owner.Module.Generation,
        owner.CodeGeneration);
}

struct AsyncOwnerScopeIdentity final {
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Owner.IsValid() && Scope.IsValid();
    }

    friend constexpr bool operator==(
        const AsyncOwnerScopeIdentity&,
        const AsyncOwnerScopeIdentity&) = default;
};

// Transitional internal spelling retained to keep the runtime implementation
// local while all stored values now carry an explicit scope kind.
using AsyncWorldIdentity = AsyncScopeIdentity;

struct AsyncRuntimeGrant final {
    std::shared_ptr<const HostContractSelection> Selection;
    std::uint64_t SelectionFingerprint = 0;
    AsyncScopeIdentity Scope;
    std::uint64_t GrantedFeatures = 0;
    std::uint32_t QueueDepth = 1;
    std::uint32_t MaxAdmittedTasks = 0;
    std::uint32_t MaxExecutingTasks = 0;
    std::uint32_t MaxNestedDepth = 0;
    std::uint64_t WorkBudgetBytes = 0;
    std::uint64_t ResultBudgetBytes = 0;
    bool SynchronousFallbackSelected = false;
    std::uint32_t PackageRevision = 0;
    std::uint64_t PolicyRevision = 0;
    std::uint64_t DeclarationHash = 0;
    std::uint64_t ManifestFingerprint = 0;
    std::uint64_t PlanInputFingerprint = 0;
    std::uint64_t PlanFingerprint = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Scope.IsValid() && QueueDepth == 1 && MaxAdmittedTasks != 0 &&
               MaxExecutingTasks != 0 && MaxExecutingTasks <= MaxAdmittedTasks &&
            MaxNestedDepth != 0 && WorkBudgetBytes != 0 &&
            ResultBudgetBytes != 0 && PackageRevision != 0 &&
            PolicyRevision == AsyncHostPolicyRevision && DeclarationHash != 0 &&
            ManifestFingerprint != 0 && PlanInputFingerprint != 0 &&
            PlanFingerprint != 0;
    }

    friend constexpr bool operator==(const AsyncRuntimeGrant& a, const AsyncRuntimeGrant& b) noexcept {
        return a.Scope == b.Scope &&
            a.GrantedFeatures == b.GrantedFeatures &&
            a.QueueDepth == b.QueueDepth &&
            a.MaxAdmittedTasks == b.MaxAdmittedTasks &&
            a.MaxExecutingTasks == b.MaxExecutingTasks &&
            a.MaxNestedDepth == b.MaxNestedDepth &&
            a.WorkBudgetBytes == b.WorkBudgetBytes &&
            a.ResultBudgetBytes == b.ResultBudgetBytes &&
            a.SynchronousFallbackSelected == b.SynchronousFallbackSelected &&
            a.PackageRevision == b.PackageRevision &&
            a.PolicyRevision == b.PolicyRevision &&
            a.DeclarationHash == b.DeclarationHash &&
            a.ManifestFingerprint == b.ManifestFingerprint &&
            a.PlanInputFingerprint == b.PlanInputFingerprint &&
            a.PlanFingerprint == b.PlanFingerprint &&
            a.SelectionFingerprint == b.SelectionFingerprint;
    }
};

enum class AsyncAdmissionResource : std::uint8_t {
    WorkBytes,
    ResultBytes,
    Concurrency,
    Nesting,
    Execution,
};

struct AsyncAdmissionBackpressure final {
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    AsyncAdmissionResource Resource = AsyncAdmissionResource::WorkBytes;
    std::uint64_t Limit = 0;
    std::uint64_t Observed = 0;
    std::uint64_t Requested = 0;
    std::uint64_t PlanFingerprint = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Owner.IsValid() && Scope.IsValid() && Limit != 0 &&
            Requested != 0 && PlanFingerprint != 0;
    }
};

inline std::uint64_t ComputeAsyncRuntimePlanFingerprint(
    ModuleGenerationOwner owner,
    const AsyncRuntimeGrant& grant) noexcept {
    if (!grant.Selection || !grant.SelectionFingerprint ||
        grant.Selection->Fingerprint() != grant.SelectionFingerprint) return 0;
    std::uint64_t fingerprint = 1469598103934665603ull;
    const auto append = [&](std::uint64_t value) {
        fingerprint ^= value;
        fingerprint *= 1099511628211ull;
    };
    append(owner.Module.Index);
    append(owner.Module.Generation);
    append(owner.CodeGeneration);
    append(static_cast<std::uint64_t>(grant.Scope.Kind));
    append(grant.Scope.Identity);
    append(grant.Scope.Generation);
    append(grant.GrantedFeatures);
    append(grant.QueueDepth);
    append(grant.MaxAdmittedTasks);
    append(grant.MaxExecutingTasks);
    append(grant.MaxNestedDepth);
    append(grant.WorkBudgetBytes);
    append(grant.ResultBudgetBytes);
    append(grant.SynchronousFallbackSelected ? 1 : 0);
    append(grant.PackageRevision);
    append(grant.PolicyRevision);
    append(grant.DeclarationHash);
    append(grant.ManifestFingerprint);
    append(grant.PlanInputFingerprint);
    append(grant.SelectionFingerprint);
    return fingerprint == 0 ? 1 : fingerprint;
}

struct AsyncWorkToken final {
    std::uint32_t Index = Handle<void>::InvalidIndex;
    std::uint32_t Generation = 0;
    std::uint64_t Provider = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<void>::InvalidIndex && Generation != 0 &&
               Provider != 0;
    }

    friend constexpr bool operator==(
        const AsyncWorkToken&,
        const AsyncWorkToken&) = default;
};

struct AsyncTriggerBindingHandle final {
    std::uint32_t Index = Handle<void>::InvalidIndex;
    std::uint32_t Generation = 0;
    std::uint64_t Provider = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<void>::InvalidIndex && Generation != 0 &&
               Provider != 0;
    }

    friend constexpr bool operator==(
        const AsyncTriggerBindingHandle&,
        const AsyncTriggerBindingHandle&) = default;
};

struct AsyncResultHandle final {
    std::uint32_t Index = Handle<void>::InvalidIndex;
    std::uint32_t Generation = 0;
    std::uint64_t Provider = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<void>::InvalidIndex && Generation != 0 &&
               Provider != 0;
    }

    friend constexpr bool operator==(
        const AsyncResultHandle&,
        const AsyncResultHandle&) = default;
};

struct AsyncLocalStateHandle final {
    std::uint32_t Index = Handle<void>::InvalidIndex;
    std::uint32_t Generation = 0;
    std::uint64_t Provider = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<void>::InvalidIndex && Generation != 0 &&
               Provider != 0;
    }

    friend constexpr bool operator==(
        const AsyncLocalStateHandle&,
        const AsyncLocalStateHandle&) = default;
};

struct AsyncLocalStateClaim final {
    AsyncLocalStateHandle State;
    std::uint64_t StateRevision = 0;
    std::uint64_t ClaimRevision = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return State.IsValid() && StateRevision != 0 && ClaimRevision != 0;
    }
};

enum class AsyncQuiescePhase : std::uint8_t {
    Prepared,
    CommittedRetiring,
    ResidentRetiring,
    Retired,
    Aborted,
};

struct AsyncQuiesceToken final {
    std::uint32_t Index = Handle<void>::InvalidIndex;
    std::uint32_t Generation = 0;
    std::uint64_t Provider = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<void>::InvalidIndex && Generation != 0 &&
               Provider != 0;
    }

    friend constexpr bool operator==(
        const AsyncQuiesceToken&,
        const AsyncQuiesceToken&) = default;
};

enum class AsyncWorkKind : std::uint8_t {
    Cpu,
    ExternalCompletion,
};

enum class AsyncWorkState : std::uint8_t {
    Registered,
    Running,
    Completing,
    Cancelling,
    Completed,
    Cancelled,
    Failed,
};

enum class AsyncTriggerState : std::uint8_t {
    Idle,
    Armed,
    Open,
};

enum class AsyncTerminalState : std::uint8_t {
    None,
    Completed,
    Cancelled,
    Failed,
};

enum class AsyncCancelReason : std::uint8_t {
    Explicit,
    Quiesce,
    Stop,
    WorldDestroy,
    Deadline,
    NoProgress,
};

enum class AsyncTargetActivationPolicy : std::uint8_t {
    RequireSuccess,
    ObserveTerminal,
};

enum class AsyncDiagnosticKind : std::uint8_t {
    Backpressure,
    InvalidIdentity,
    DuplicateCompletion,
    DuplicateCancel,
    LateCompletion,
    WrongGeneration,
    WrongWorld,
    WrongSequence,
    BorrowOutstanding,
    NoProgress,
    DeadlineExceeded,
    RetirementBlocked,
    Quiesced,
};

struct AsyncTriggerTargetSpec final {
    ExecutionNodeId Target;
    AsyncTargetActivationPolicy Activation =
        AsyncTargetActivationPolicy::RequireSuccess;

    friend constexpr bool operator==(
        const AsyncTriggerTargetSpec&,
        const AsyncTriggerTargetSpec&) = default;
};

struct AsyncTriggerBindingSpec final {
    TypeId Trigger = 0;
    std::uint64_t PlanGeneration = 0;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    ExecutionNodeId Producer;
    ScopedCheckPoint ReleaseCheckPoint;
    std::vector<AsyncTriggerTargetSpec> Targets;
    std::uint32_t QueueDepth = 1;
    std::shared_ptr<const void> CodeLifetime;
    // Internal publication identity. These fields never cross the module
    // boundary and make retirement ownership exact for shared WorkerArena
    // records.
    std::uint64_t ExecutionSet = 0;
    std::uint64_t Partition = 0;
    // Host-mapped declaration scope; distinct from the Producer's Host.
    // Zero is reserved for legacy kernel-authored bindings, never a C Plan.
    SystemHostId SourceHost = 0;

    friend bool operator==(
        const AsyncTriggerBindingSpec&,
        const AsyncTriggerBindingSpec&) = default;
};

struct AsyncWorkRequest final {
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    ExecutionNodeId Producer;
    std::uint64_t OriginEpoch = 0;
    std::uint64_t Sequence = 0;
    AsyncWorkKind Kind = AsyncWorkKind::ExternalCompletion;
    bool DrainBeforeCommit = false;
    std::size_t BudgetBytes = 0;
    std::shared_ptr<const void> CodeLifetime;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    LogicalCommandId ParentCommand;
    AsyncRuntimeGrant Grant;
    const TyeWorkSourceV1* ExternalSource = nullptr;
};

struct AsyncArmRequest final {
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    ExecutionNodeId Producer;
    std::uint64_t OriginEpoch = 0;
    AsyncWorkKind Kind = AsyncWorkKind::ExternalCompletion;
    bool DrainBeforeCommit = false;
    std::size_t BudgetBytes = 0;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    LogicalCommandId ParentCommand;
    AsyncRuntimeGrant Grant;
    const TyeWorkSourceV1* ExternalSource = nullptr;
};

struct AsyncArmResult final {
    AsyncWorkToken Token;
    std::uint64_t Sequence = 0;
};

struct AsyncResultPayload final {
    TypeId Type = 0;
    std::uint32_t Version = 0;
    std::vector<std::byte> Bytes;
};

enum class AsyncExternalSourceState : std::uint8_t { None, Pending, CallbackInFlight, Failed, Drained };

struct AsyncWorkSnapshot final {
    AsyncWorkToken Token;
    AsyncWorkState State = AsyncWorkState::Registered;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    ExecutionNodeId Producer;
    std::uint64_t OriginEpoch = 0;
    std::uint64_t Sequence = 0;
    std::uint64_t StateRevision = 0;
    std::uint64_t LastStateChange = 0;
    AsyncCancelReason CancelReason = AsyncCancelReason::Explicit;
    bool DrainBeforeCommit = false;
    std::size_t BudgetBytes = 0;
    AsyncResultHandle Result;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    LogicalCommandId ParentCommand;
    TypeId Trigger = 0;
    std::size_t ResultBytes = 0;
    std::uint64_t ActiveExecutors = 0;
    bool ExternalExitRequested = false;
    AsyncExternalSourceState ExternalSource = AsyncExternalSourceState::None;
};

struct AsyncTriggerSnapshot final {
    AsyncTriggerBindingHandle Binding;
    TypeId Trigger = 0;
    std::uint64_t PlanGeneration = 0;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    AsyncTriggerState State = AsyncTriggerState::Idle;
    AsyncTerminalState Terminal = AsyncTerminalState::None;
    std::uint64_t OriginEpoch = 0;
    std::uint64_t Sequence = 0;
    std::uint64_t StateRevision = 0;
    std::uint64_t LastStateChange = 0;
    AsyncWorkToken Work;
    AsyncResultHandle Result;
    std::size_t PendingTargets = 0;
    SystemHostId SourceHost = 0;
};

struct AsyncLocalStateBinding final {
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    LogicalCommandId Command;
    TypeId StateType = 0;
    std::uint64_t InitialValue = 0;
    std::size_t BudgetBytes = 0;
    std::shared_ptr<const void> CodeLifetime;
    // Internal publication identity. These fields never cross the module
    // boundary and make retirement ownership exact for shared partitions.
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    AsyncRuntimeGrant Grant;
};

struct AsyncLocalStateSnapshot final {
    AsyncLocalStateHandle Handle;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    LogicalCommandId Command;
    TypeId StateType = 0;
    std::uint64_t Value = 0;
    std::uint64_t StateRevision = 0;
    std::uint64_t LastStateChange = 0;
    bool Claimed = false;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
};

struct AsyncResultSnapshot final {
    AsyncResultHandle Handle;
    AsyncWorkToken Work;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    std::uint64_t Sequence = 0;
    TypeId Type = 0;
    std::uint32_t Version = 0;
    std::size_t Bytes = 0;
    std::size_t Borrows = 0;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
};

struct AsyncTriggerOutcome final {
    AsyncTerminalState Terminal = AsyncTerminalState::None;
    AsyncResultHandle Result;
    bool Activated = false;
};

struct AsyncTriggerClaim final {
    AsyncTriggerBindingHandle Binding;
    ExecutionNodeId Target;
    std::uint64_t Sequence = 0;
    std::uint64_t ClaimRevision = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Binding.IsValid() && Target.IsValid() && Sequence != 0 &&
               ClaimRevision != 0;
    }
};

struct AsyncDiagnosticRecord final {
    AsyncDiagnosticKind Kind = AsyncDiagnosticKind::InvalidIdentity;
    AsyncWorkToken Work;
    AsyncTriggerBindingHandle Trigger;
    AsyncResultHandle Result;
    AsyncLocalStateHandle LocalState;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Sequence = 0;
    std::uint64_t OriginEpoch = 0;
    std::uint64_t StateRevision = 0;
    std::uint64_t ObservedAt = 0;
    AsyncAdmissionBackpressure Admission;
};

struct AsyncRuntimeConfig final {
    std::size_t MaxWorkTokens = 64;
    std::size_t MaxTriggerBindings = 32;
    std::size_t MaxResults = 64;
    std::size_t MaxLocalStates = 32;
    std::size_t MaxCompletionQueue = 64;
    std::size_t MaxDiagnostics = 128;
    std::size_t MaxQuiescedScopes = 64;
    std::size_t MaxBudgetBytes = 1u << 20u;
    std::uint64_t StallBudget = 32;
    std::uint64_t DeadlineEpochs = 256;
};

struct AsyncCompletionDrainReport final {
    std::size_t Consumed = 0;
    std::size_t Completed = 0;
    std::size_t Failed = 0;
    std::size_t Rejected = 0;
    bool MadeProgress = false;
};

struct AsyncQuiescedScope final {
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    AsyncCancelReason Reason = AsyncCancelReason::Quiesce;
    std::uint64_t StateRevision = 0;
};

struct AsyncQuiesceReport final {
    static constexpr std::size_t MaximumBlockerEvidence = 8;

    struct BlockerEvidence final {
        ModuleGenerationOwner Owner;
        AsyncScopeIdentity Scope;
        std::uint64_t Partition = 0;
        bool WorkerArena = false;
        abi::ModuleError Error;
    };

    std::size_t CancelledWork = 0;
    std::size_t CompletionOwnedWork = 0;
    std::size_t ReleasedTriggers = 0;
    std::size_t ReleasedLocalStates = 0;
    std::size_t RemainingBlockers = 0;
    AsyncCompletionDrainReport CompletionDrain;
    bool AdmissionClosed = false;
    std::array<BlockerEvidence, MaximumBlockerEvidence> Blockers{};
    std::size_t BlockerCount = 0;
    std::size_t DroppedBlockers = 0;
};

struct AsyncProgressReport final {
    std::size_t Inspected = 0;
    std::size_t CancelledNoProgress = 0;
    std::size_t CancelledDeadline = 0;
    std::size_t RemainingActive = 0;
    AsyncCompletionDrainReport CompletionDrain;
};

struct AsyncRuntimeSnapshot final {
    std::uint64_t Provider = 0;
    std::uint64_t Revision = 0;
    std::uint64_t LastProgress = 0;
    std::size_t BudgetBytes = 0;
    std::size_t PendingCompletions = 0;
    std::size_t DroppedDiagnostics = 0;
    std::vector<AsyncWorkSnapshot> Work;
    std::vector<AsyncTriggerSnapshot> Triggers;
    std::vector<AsyncResultSnapshot> Results;
    std::vector<AsyncLocalStateSnapshot> LocalStates;
    std::vector<AsyncQuiescedScope> QuiescedScopes;
    std::vector<AsyncDiagnosticRecord> Diagnostics;
};

struct AsyncRetirementPumpReport final {
    std::size_t CompletionsDrained = 0;
    std::size_t WorkReaped = 0;
    std::size_t TriggersReleased = 0;
    std::size_t LocalStatesReleased = 0;
    std::size_t BorrowBlocked = 0;
    std::size_t RemainingBlockers = 0;
    bool MadeProgress = false;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTION_ASYNC_RUNTIME_TYPES_HPP
