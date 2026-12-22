#ifndef TYE_CORE_SCHEDULER_CONTROL_SCHEDULER_TEST_HOOKS_HPP
#define TYE_CORE_SCHEDULER_CONTROL_SCHEDULER_TEST_HOOKS_HPP

// Internal test contract. This header is never installed for modules.

namespace tye {
struct ExecutionBuildTicket;
struct ExecutionPublicationHooks;
class RuntimePlanSnapshot;
struct PublicationVisibilityGate;
class Scheduler;
}
namespace tye::scheduler_test {
// Default null. Identity/mode of the original plan/build registry mutex,
// isolated Host facility probes only; no module callback or replacement lock.
using RegistryMutexHook = void (*)(const Scheduler*, bool tryOnly);
void SetRegistryMutexHook(RegistryMutexHook hook) noexcept;

void FailNextBuildWorkerStart() noexcept;
void FailNextBuildRecordAllocation() noexcept;
void SaturateNextBuildAdmission() noexcept;
void SetBuildStartedHook(void (*hook)() noexcept) noexcept;
enum class BuildWorkerPhase { AfterDrain, BeforeWaitLocked };
void SetBuildWorkerPhaseHook(void (*hook)(BuildWorkerPhase) noexcept) noexcept;
enum class ColdStartupPreparePhase { Before, LockContended, After };
// After observes a call-local reason before QueryBuild's later snapshot.
void SetColdStartupPrepareHook(void (*hook)(ColdStartupPreparePhase, const char*) noexcept) noexcept;

// Observes the first growing batch-publication allocation, after admission.
void SetPublicationStorageHook(void (*hook)() noexcept) noexcept;
// One-shot allocation failure inside the original merged-publication proof.
void SetFailNextPublicationMergeAllocation(bool fail) noexcept;

// Returning false suppresses publication-cancel delivery so tests can exercise
// the RuntimeControl fallback path without timing assumptions.
using PublicationCancelDeliveryHook = bool (*)(void*) noexcept;

void SetPublicationCancelDeliveryHook(
    PublicationCancelDeliveryHook hook) noexcept;

enum class BoundaryPhase {
    Enter,
    Exit,
    BuildCandidate,
};

using BoundaryPhaseHook = void (*)(BoundaryPhase) noexcept;

void SetBoundaryPhaseHook(BoundaryPhaseHook hook) noexcept;

using PublicationPreparingHook = void (*)() noexcept;

void SetPublicationPreparingHook(PublicationPreparingHook hook) noexcept;
// After the real callback, while QueuePublication still holds its independent
// lifetime copy. This does not replace any production hook or validator.
void SetAfterQueueVisibleHook(void (*hook)() noexcept) noexcept;

using InitialPublicationEmptyObservedHook = void (*)() noexcept;

void SetInitialPublicationEmptyObservedHook(
    InitialPublicationEmptyObservedHook hook) noexcept;

enum class InitialBatchPreparePhase { Before, After };
// After reports the real call-local result before the boundary marker takes
// the registry lock. An observer must release any worker it held for Before.
void SetInitialBatchPrepareHook(void (*hook)(InitialBatchPreparePhase,
    bool busy, const char* reason) noexcept) noexcept;

// Runs after the Scheduler slot claim and immediately before Resource layout
// claims. Tests use it to force a Handle invalidation into that exact window.
using ResourceLayoutClaimHook = void (*)() noexcept;

void SetResourceLayoutClaimHook(ResourceLayoutClaimHook hook) noexcept;

using ResourceLayoutsClaimedHook = void (*)() noexcept;

void SetResourceLayoutsClaimedHook(ResourceLayoutsClaimedHook hook) noexcept;

// Runs after both the Scheduler slot and publication owner have committed
// their claims, but before the visibility swap.
using PublicationOwnerClaimedHook = void (*)() noexcept;

void SetPublicationOwnerClaimedHook(
    PublicationOwnerClaimedHook hook) noexcept;

// After the real owner TryClaim returns, before final Grant admission.
void SetPublicationAdmissionHook(void (*hook)() noexcept) noexcept;
// Observe the actual slot inputs without replacing its production validator.
using AccessPublicationHook = void (*)(const ExecutionBuildTicket&, const RuntimePlanSnapshot&,
    const ExecutionPublicationHooks&, const PublicationVisibilityGate*, bool claimed) noexcept;
void SetAccessPublicationHook(AccessPublicationHook hook) noexcept;

}  // namespace tye::scheduler_test

#endif  // TYE_CORE_SCHEDULER_CONTROL_SCHEDULER_TEST_HOOKS_HPP
