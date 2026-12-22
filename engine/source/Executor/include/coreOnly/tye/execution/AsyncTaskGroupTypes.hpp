#ifndef TYE_CORE_EXECUTION_ASYNC_TASK_GROUP_TYPES_HPP
#define TYE_CORE_EXECUTION_ASYNC_TASK_GROUP_TYPES_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <Executor/include/coreOnly/tye/execution/AsyncRuntimeTypes.hpp>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <Executor/include/coreOnly/tye/execution/CommandAccessGrantSet.hpp>
#include <Scheduler/include/Interface/tye/system/CommandAccess.hpp>
#include <Scheduler/include/Interface/tye/system/ExecutionAffinity.hpp>

namespace tye {

struct AsyncTaskGroupHandle final {
    std::uint32_t Index = Handle<void>::InvalidIndex;
    std::uint32_t Generation = 0;
    std::uint64_t Provider = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<void>::InvalidIndex && Generation != 0 &&
               Provider != 0;
    }

    friend constexpr bool operator==(
        const AsyncTaskGroupHandle&,
        const AsyncTaskGroupHandle&) = default;
};

struct AsyncTaskHandle final {
    AsyncTaskGroupHandle Group;
    std::uint32_t Index = Handle<void>::InvalidIndex;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Group.IsValid() && Index != Handle<void>::InvalidIndex &&
               Generation != 0;
    }

    friend constexpr bool operator==(
        const AsyncTaskHandle&,
        const AsyncTaskHandle&) = default;
};

enum class AsyncTaskGroupState : std::uint8_t {
    Open,
    Joining,
    Cancelling,
    Completed,
    Cancelled,
    Failed,
};

enum class AsyncTaskState : std::uint8_t {
    Queued,
    Running,
    Completed,
    Cancelled,
    Failed,
};

enum class AsyncTaskDiagnosticKind : std::uint8_t {
    Backpressure,
    InvalidIdentity,
    PartitionOutsideParent,
    PartitionConflict,
    JoinCycle,
    JoinBudgetExceeded,
    Quiesced,
    TaskFailed,
    RetirementBlocked,
};

struct AsyncAccessPartition final {
    CommandAccessKey Key;
    CommandAccessMode Mode = CommandAccessMode::Read;
    std::uint64_t Begin = 0;
    std::uint64_t End = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Key.IsValid() && Begin < End;
    }

    friend constexpr bool operator==(
        const AsyncAccessPartition&,
        const AsyncAccessPartition&) = default;
};

enum class EffectiveInvocationPlacement : std::uint8_t { LegacyAffinity, Named };
struct AsyncTaskGroupRequest final {
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    LogicalCommandId ParentCommand;
    AsyncWorkToken ParentWork;
    AsyncTaskGroupHandle ParentGroup;
    ExecutionAffinity ParentAffinity = ExecutionAffinity::AnyWorker;
    std::vector<AsyncAccessPartition> ParentAccess;
    std::size_t BudgetBytes = 0;
    std::shared_ptr<const void> CodeLifetime;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    std::uint64_t OriginEpoch = 0;
    AsyncRuntimeGrant Grant;
    // Host-authenticated command invocation; child groups derive their
    // submitting Task from the active Host execution frame instead.
    std::uint64_t CommandInvocation = 0;
    bool StructuredPayloads = false;
    // Host-only native delegation; never populated by public C tables.
    std::shared_ptr<HostNativeClaimOwner> NativeClaim;
    std::vector<HostNativeGrantUse> NativeAccess;
    EffectiveInvocationPlacement ParentPlacement = EffectiveInvocationPlacement::LegacyAffinity;
};

struct AsyncTaskContext final {
    [[nodiscard]] bool IsCancellationRequested() const noexcept {
        return CancellationRequested != nullptr &&
               CancellationRequested(Context);
    }

    const void* Context = nullptr;
    bool (*CancellationRequested)(const void*) noexcept = nullptr;
    AsyncTaskHandle Self;
};

using AsyncTaskInvoke = bool (*)(void*, const AsyncTaskContext&) noexcept;

enum class AsyncTaskOutcome : std::uint8_t { Succeeded, Failed, Cancelled };
struct AsyncTaskPayload final {
    void* Object = nullptr;
    void (*Drop)(void*) = nullptr;
    std::size_t BudgetBytes = 0;
};
using AsyncOwnedTaskInvoke = AsyncTaskOutcome (*)(void*, const AsyncTaskContext&) noexcept;

struct AsyncTaskSubmitter final {
    std::uint64_t CommandInvocation = 0;
    AsyncTaskHandle Task;
    friend constexpr bool operator==(const AsyncTaskSubmitter&, const AsyncTaskSubmitter&) = default;
};
struct AsyncTaskPayloadReclaim final {
    AsyncTaskOutcome Outcome = AsyncTaskOutcome::Failed;
    AsyncTaskPayload Payload;
};

struct AsyncTaskRequest final {
    std::shared_ptr<void> Instance;
    AsyncTaskInvoke Invoke = nullptr;
    std::vector<AsyncAccessPartition> Access;
    std::size_t BudgetBytes = 0;
    bool RequiresSchedulerThread = false;
    // Used only by the new Host structured path. On failure the caller still
    // owns Payload; on success the record owns it. Never combine with Instance.
    AsyncTaskPayload Payload;
    AsyncOwnedTaskInvoke OwnedInvoke = nullptr;
    std::vector<HostNativeGrantUse> NativeAccess;
    // Alternative callback ABI for the same owned payload record, never a wrapper owner.
    std::uint32_t (TYE_ABI_CALL *CInvoke)(const TyeTaskInvocationV2*) = nullptr;
};

struct AsyncTaskSnapshot final {
    AsyncTaskHandle Handle;
    AsyncTaskState State = AsyncTaskState::Queued;
    std::uint64_t StateRevision = 0;
    std::uint64_t LastStateChange = 0;
    std::size_t BudgetBytes = 0;
    std::vector<AsyncAccessPartition> Access;
    bool CallbackReturned = false;
    bool UseExited = false;
    bool PayloadReclaimed = false;
    std::size_t PendingChildren = 0;
    bool Suspended = false;
};

struct AsyncTaskGroupSnapshot final {
    AsyncTaskGroupHandle Handle;
    AsyncTaskGroupState State = AsyncTaskGroupState::Open;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    LogicalCommandId ParentCommand;
    AsyncWorkToken ParentWork;
    AsyncTaskGroupHandle ParentGroup;
    std::uint32_t NestingDepth = 0;
    std::uint64_t StateRevision = 0;
    std::uint64_t LastStateChange = 0;
    std::size_t BudgetBytes = 0;
    std::size_t PendingTasks = 0;
    AsyncCancelReason CancelReason = AsyncCancelReason::Explicit;
    std::vector<AsyncTaskSnapshot> Tasks;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    std::uint64_t OriginEpoch = 0;
    AsyncRuntimeGrant Grant;
    std::uint32_t Dispatchers = 0;
    bool PayloadCleanupPending = false;
    AsyncTaskHandle ParentTask;
};

struct AsyncTaskDiagnosticRecord final {
    AsyncTaskDiagnosticKind Kind = AsyncTaskDiagnosticKind::InvalidIdentity;
    AsyncTaskGroupHandle Group;
    AsyncTaskHandle Task;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    LogicalCommandId ParentCommand;
    std::uint64_t StateRevision = 0;
    std::uint64_t ObservedAt = 0;
    AsyncAdmissionBackpressure Admission;
};

struct AsyncTaskGroupRuntimeConfig final {
    // Live records shared by this arena, including nested and cleanup groups.
    // Release returns the slot; this is not a lifetime admission/Join count.
    std::size_t MaxGroups = 32;
    // Task records per group, independent of MaxGroups and callback tracking.
    std::size_t MaxTasksPerGroup = 256;
    std::size_t MaxQueuedTasks = 1024;
    std::size_t MaxDiagnostics = 128;
    std::size_t MaxBudgetBytes = 1u << 20u;
    // One WorkerArena runtime normally owns one retained slot. The registry
    // still enforces this as an explicit per-provider budget so multiple
    // runtimes cannot silently consume one another's retirement capacity.
    std::size_t MaxRetainedArenas = 1;
    std::uint32_t MaxNestingDepth = 32;
    std::uint32_t WorkerConcurrency = 4;
    std::uint64_t MaxJoinNanoseconds = 5'000'000'000ull;
};

struct AsyncRetainedArenaHostPolicy final {
    // This is a process Host budget shared by every Executor/WorkerArena.
    // Storage is allocated once when the idle Host applies the policy.
    std::size_t Capacity = 256;
    std::uint64_t ServicePollNanoseconds = 10'000'000ull;
    std::uint32_t MaxFinalizeAttempts = 8;
    bool ServiceEnabled = true;
};

struct AsyncTaskGroupRuntimeSnapshot final {
    std::uint64_t Provider = 0;
    std::uint64_t Revision = 0;
    std::uint64_t LastProgress = 0;
    std::size_t BudgetBytes = 0;
    std::size_t QueuedTasks = 0;
    bool ShuttingDown = false;
    std::vector<AsyncTaskGroupSnapshot> Groups;
    std::vector<AsyncTaskDiagnosticRecord> Diagnostics;
    // Drains attached to logically registered groups. Released groups' remaining
    // captures are represented by PhysicalShells/PhysicalOwners below.
    std::size_t ActiveDispatchers = 0;
    std::size_t PhysicalShellCapacity = 0;
    std::size_t PhysicalShells = 0;
    std::size_t PhysicalOwners = 0;
    std::size_t CleanupShellCapacity = 0;
    std::size_t CleanupShellReservations = 0;
    std::size_t PhysicalShellRejections = 0;
};

struct AsyncRetainedArenaRegistrySnapshot final {
    std::size_t Capacity = 0;
    std::uint64_t PolicyRevision = 0;
    std::uint64_t ServicePollNanoseconds = 0;
    std::uint32_t MaxFinalizeAttempts = 0;
    bool ServiceEnabled = false;
    std::size_t Reserved = 0;
    std::size_t Resident = 0;
    std::size_t Retained = 0;
    std::size_t Reaped = 0;
    std::size_t CapacityFailures = 0;
    std::size_t LogicalCapacityFailures = 0;
    std::size_t PolicyFailures = 0;
    std::size_t ServiceFailures = 0;
    std::size_t BackgroundWorkers = 0;
    bool ServiceJoinInProgress = false;
    bool FinalizeInProgress = false;
    bool HostStopping = false;
    bool HostShutdown = false;
    std::size_t RetirementBlockers = 0;
    std::size_t WorkerStarts = 0;
    std::size_t WorkerStops = 0;
    std::size_t PumpPasses = 0;
    std::size_t SlotReuses = 0;
    std::size_t LiveRuntimes = 0;
    std::size_t RetiringRuntimes = 0;
    std::size_t FinalizeAttempts = 0;
    std::size_t FinalizeSuccesses = 0;
    std::size_t FinalizeFailures = 0;
    std::size_t FinalizeRetryExhaustions = 0;
    bool OneTbbFinalized = false;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTION_ASYNC_TASK_GROUP_TYPES_HPP
