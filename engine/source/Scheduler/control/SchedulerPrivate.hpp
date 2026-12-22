#pragma once

// Private to this owner; state layout and ownership are unchanged.
#include <common/include/coreOnly/tye/common/IdentityTestAccess.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerTestHooks.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntime.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/RuntimePlanPartitioner.hpp>


namespace tye::scheduler_detail {
extern std::atomic<bool> FailBuildWorkerStart;
} // namespace tye::scheduler_detail

namespace tye { using namespace scheduler_detail; }

namespace tye::scheduler_detail {
extern std::atomic<bool> FailBuildRecordAllocation;

extern std::atomic<bool> SaturateBuildAdmission;

extern std::atomic<void (*)() noexcept> BuildStartedHook;

extern std::atomic<void (*)(scheduler_test::BuildWorkerPhase) noexcept> BuildWorkerPhaseHook;

extern std::atomic<void (*)(scheduler_test::ColdStartupPreparePhase, const char*) noexcept> ColdStartupPrepareHook;

extern std::atomic<void (*)() noexcept> PublicationStorageHookForTesting;

static_assert(std::is_nothrow_move_constructible_v<PublicationPartitionState>);

static_assert(std::is_nothrow_move_assignable_v<PublicationPartitionState>);

static_assert(std::is_nothrow_move_constructible_v<RuntimePlanRelation>);

static_assert(std::is_nothrow_move_assignable_v<RuntimePlanRelation>);

extern std::atomic<scheduler_test::PublicationCancelDeliveryHook>
    PublicationCancelDeliveryHookForTesting;

extern std::atomic<scheduler_test::BoundaryPhaseHook>
    BoundaryPhaseHookForTesting;

extern std::atomic<scheduler_test::PublicationPreparingHook>
    PublicationPreparingHookForTesting;

extern std::atomic<void (*)() noexcept> AfterQueueVisibleHookForTesting;

extern std::atomic<scheduler_test::InitialPublicationEmptyObservedHook>
    InitialPublicationEmptyObservedHookForTesting;

extern std::atomic<void (*)(scheduler_test::InitialBatchPreparePhase, bool, const char*) noexcept>
    InitialBatchPrepareHookForTesting;

extern std::atomic<scheduler_test::ResourceLayoutClaimHook>
    ResourceLayoutClaimHookForTesting;

extern std::atomic<scheduler_test::ResourceLayoutsClaimedHook>
    ResourceLayoutsClaimedHookForTesting;

extern std::atomic<scheduler_test::PublicationOwnerClaimedHook>
    PublicationOwnerClaimedHookForTesting;

extern std::atomic<void (*)() noexcept> PublicationAdmissionHookForTesting;

extern std::atomic<scheduler_test::AccessPublicationHook> AccessPublicationHookForTesting;

void NotifyBoundaryPhaseForTesting(
    scheduler_test::BoundaryPhase phase) noexcept;

std::size_t BuildHistoryLimit() noexcept;

std::size_t PublicationSlotCapacity(std::size_t requested) noexcept;

bool AddEstimatedBytes(
    std::uint64_t& total,
    std::size_t count,
    std::uint64_t bytesPerItem) noexcept;

Result<std::uint64_t> EstimatePlanBuildBytes(
    const RuntimePlanSnapshot& plan);

Result<std::uint64_t> EstimateActivePublicationBytes(
    std::size_t units,
    std::size_t relations,
    std::size_t partitions,
    ExecutionMode mode);

Result<std::uint64_t> EstimateCompiledPartitionBytes(
    const ExecutionPartitionPlan& partition);

Result<std::uint64_t> EstimateLegacyGraphBytes(
    const CommandPackage<SchedulerCommand>& commands,
    ExecutionMode mode);

bool LessPlanUnit(PlanUnitId left, PlanUnitId right) noexcept;

bool LessPlanRelation(
    const RuntimePlanRelation& left,
    const RuntimePlanRelation& right) noexcept;

struct PublicationCandidateView final {
    const PublicationClosure* Closure = nullptr;
    const RuntimePlanSnapshot* Plan = nullptr;
    const ActiveExecutionSet* Execution = nullptr;
};

// A merged publication can be unavailable for two different reasons.  A
// reservation conflict is expected to clear when another candidate completes;
// a closure that no longer covers the merged partition must be rebuilt by its
// owner.  Keep that distinction internal to Scheduler so RuntimeControl can
// make the corresponding progress decision without changing the ABI.
enum class PublicationMergeKind : std::uint8_t {
    Valid,
    ReservationBusy,
    ClosureStale,
    PartitionUnproven,
    ProofFailed,
};

struct PublicationMergeClassification final {
    PublicationMergeKind Kind = PublicationMergeKind::ProofFailed;
    std::size_t StaleCandidate = std::numeric_limits<std::size_t>::max();
    // The candidate list is sorted inside ProveMergedPublication.  Returning
    // the owning closure as well as its temporary index keeps callers from
    // accidentally applying the result to a different slot when the input
    // order differs from closure order.
    const PublicationClosure* StaleClosure = nullptr;
};

Result<void> ValidateResourceLayoutEvidence(
    const RuntimePlanSnapshot& plan);

bool ValidateAccessPublication(const RuntimePlanSnapshot& plan,
    const PublicationVisibilityGate* gate, const ExecutionBuildTicket& ticket,
    const ExecutionPublicationHooks& hooks, bool claimed) noexcept;

void ReleaseResourceLayoutClaimsAtBoundary(
    const RuntimePlanSnapshot& plan,
    std::size_t maximum = std::numeric_limits<std::size_t>::max()) noexcept;

bool ClaimResourceLayoutEvidenceAtBoundary(
    const RuntimePlanSnapshot& plan) noexcept;

bool HasCompiledPartition(
    const ActiveExecutionSet* execution,
    const ExecutionPartitionPlan& partition) noexcept;

Result<void> ProveMergedPublication(
    PublicationPlanView active,
    const ActiveExecutionSet* activeExecution,
    std::span<const PublicationCandidateView> candidates,
    RuntimePlanPartitionerConfig config,
    PublicationMergeClassification* classification = nullptr);

std::vector<DiagnosticSubject> CommandDiagnosticSubjects(
    const CommandExecutionIssue& issue);
} // namespace tye::scheduler_detail

namespace tye::scheduler_test {
void SetPublicationStorageHook(void (*hook)() noexcept) noexcept;

void SetPublicationCancelDeliveryHook(
    PublicationCancelDeliveryHook hook) noexcept;

void SetBoundaryPhaseHook(BoundaryPhaseHook hook) noexcept;

void SetPublicationPreparingHook(PublicationPreparingHook hook) noexcept;

void SetAfterQueueVisibleHook(void (*hook)() noexcept) noexcept;

void SetInitialPublicationEmptyObservedHook(
    InitialPublicationEmptyObservedHook hook) noexcept;

void SetResourceLayoutClaimHook(ResourceLayoutClaimHook hook) noexcept;

void SetResourceLayoutsClaimedHook(ResourceLayoutsClaimedHook hook) noexcept;

void SetPublicationOwnerClaimedHook(
    PublicationOwnerClaimedHook hook) noexcept;

void SetPublicationAdmissionHook(void (*hook)() noexcept) noexcept;

void SetAccessPublicationHook(AccessPublicationHook hook) noexcept;
} // namespace tye::scheduler_test

namespace tye {
// namespace scheduler_test

struct Scheduler::PlanBuildRecord final {
    // Reverse destruction: the original estimate owns every retained value
    // and payload until its complete destructor callback has returned.
    std::shared_ptr<BudgetReservation> Budget;
    CompiledDiagnosticCollectionView CompiledDiagnostic;
    CompiledDiagnosticCollectionView RetiredCompiledDiagnostic;
    ExecutionBuildTicket Ticket;
    std::shared_ptr<const PublicationActivePlan> BasePlan;
    std::shared_ptr<const RuntimePlanSnapshot> Plan;
    std::shared_ptr<const SchedulerPlanDiagnostic> DiagnosticMirror;
    bool DiagnosticMirrorIncomplete = false;
    std::uint64_t PlanGeneration = 0;
    ExecutionBuildState State = ExecutionBuildState::Pending;
    std::size_t PlannedPartitions = 0;
    std::size_t CompiledPartitions = 0;
    std::size_t ReusedPartitions = 0;
    std::optional<Error> Failure;
    std::vector<Error> Diagnostics;
    std::vector<PublicationPartitionState> CandidatePartitions;
    PublicationClosure Closure;
    std::shared_ptr<ActiveExecutionSet> Candidate;
    ExecutionPublicationHooks Hooks;
    std::shared_ptr<ActiveExecutionSet> RetiredExecution;
    std::shared_ptr<const PublicationActivePlan> RetiredPlan;
    std::shared_ptr<const SchedulerPlanDiagnostic> RetiredDiagnosticMirror;
    bool RetiredDiagnosticMirrorIncomplete = false;
    std::unique_ptr<CompiledExecutionGraph> RetiredLegacyGraph;
    std::unique_ptr<CompiledExecutionGraph> RetiredLegacyCandidate;
    bool DeferredCleanup = false;
    bool DeferredCancel = false;
    bool DeferredSupersede = false;
    bool CleanupClaimed = false;
    std::uint64_t ReservationToken = 0;
    std::size_t SlotIndex = std::numeric_limits<std::size_t>::max();
};

struct Scheduler::PublicationActivePlan final {
    // Units may release module-created storage; keep this view's own charge
    // through that return independently of compiled partition/history owners.
    std::shared_ptr<BudgetReservation> Budget;
    std::uint64_t Generation = 0;
    ExecutionPlanVersion Version;
    std::vector<std::shared_ptr<const RuntimePlanUnit>> Units;
    std::vector<RuntimePlanRelation> Relations;
    std::vector<PublicationPartitionState> Partitions;
};

struct Scheduler::PublicationRegistrySnapshot final {
    std::shared_ptr<const PublicationActivePlan> Plan;
    std::shared_ptr<ActiveExecutionSet> Execution;

    [[nodiscard]] PublicationPlanView View() const noexcept {
        if (!Plan) return {};
        return {Plan->Generation, Plan->Version, Plan->Units,
            Plan->Relations, Plan->Partitions};
    }
};

struct Scheduler::BoundaryPublicationSlot final {
    enum class State : std::uint8_t {
        Empty,
        Reserved,
        Preparing,
        Queued,
        Staged,
        Claimed,
        PublishedPendingFinalize,
        CancelledPendingFinalize,
    };

    enum class Failure : std::uint8_t {
        None,
        ResourceLayoutStale,
        AccessGrantStale,
    };

    std::atomic<State> Current{State::Empty};
    std::atomic<bool> CancelRequested{false};
    Failure BoundaryFailure = Failure::None;
    std::optional<Error> PreparedBoundaryFailure;
    std::optional<Error> PreparedAccessFailure;
    bool ResourceLayoutsClaimed = false;
    std::shared_ptr<PlanBuildRecord> Record;
    ExecutionBuildTicket Ticket;
    std::shared_ptr<ActiveExecutionSet> Candidate;
    std::shared_ptr<const RuntimePlanSnapshot> Plan;
    ExecutionPublicationHooks Hooks;
    std::shared_ptr<ActiveExecutionSet> RetiredExecution;
    std::shared_ptr<const PublicationActivePlan> RetiredPlan;
    std::unique_ptr<CompiledExecutionGraph> RetiredLegacyGraph;
    std::unique_ptr<CompiledExecutionGraph> RetiredLegacyCandidate;
};

struct SchedulerLifetimeGate final {
    explicit SchedulerLifetimeGate(Scheduler& owner) noexcept
        : Owner(&owner) {}

    std::mutex Mutex;
    Scheduler* Owner = nullptr;
};
} // namespace tye
