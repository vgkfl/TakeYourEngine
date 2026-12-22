#ifndef TYE_RUNTIME_CONTROL_CONTROL_RUNTIME_CONTROL_TEST_HOOKS_HPP
#define TYE_RUNTIME_CONTROL_CONTROL_RUNTIME_CONTROL_TEST_HOOKS_HPP

// Internal test contract. This header is never installed for modules.

#include <cstdint>
#include <cstddef>

namespace tye { class RuntimeChangeCoordinator; class RuntimeControl; class BudgetLedger; struct RuntimeChangeTicket; }

namespace tye::runtime_control_test {

enum class ControlMutex : std::uint8_t { State, Watch, Request, Coordinator, Unload, OwnerThread, Other };
// Default null. Original owner/mutex identity, no new lock or ownership. May
// throw only for an isolated Host facility probe; never a module callback.
using ControlMutexHook = void (*)(const RuntimeControl*, ControlMutex);
void SetControlMutexHook(ControlMutexHook hook) noexcept;

// Forward-only boundary probe of an idle original coordinator; cannot revive 0.
[[nodiscard]] bool SeedNextCoordinatorRequestIdentityForTesting(
    RuntimeChangeCoordinator& coordinator, std::uint64_t next) noexcept;
enum class ControlIdentity : std::uint8_t { PublicTicket, QueueSequence, EvidenceSequence, Coordinator, DiagnosticSnapshot };
// Forward-only probes of the original control owner, never another namespace.
[[nodiscard]] bool SeedNextControlIdentityForTesting(
    RuntimeControl& control, ControlIdentity kind, std::uint64_t next) noexcept;
// Consume an original queued Cancel after its public history has been pruned.
[[nodiscard]] bool DispatchQueuedCancellationForTesting(RuntimeControl&, RuntimeChangeTicket) noexcept;

enum class StartupPhase { DefinitionsLoaded, ConfigurationActivated, Bound, GraphSubmitted, WatchPrepared, ResponsePrepared };
using StartupHook = bool (*)(StartupPhase) noexcept;
void SetStartupHook(StartupHook hook) noexcept;

enum class CoordinatorLockPhase {
    Query,
    Cancel,
};

using CoordinatorLockHook = void (*)(CoordinatorLockPhase) noexcept;

void SetCoordinatorLockHook(CoordinatorLockHook hook) noexcept;

using RebaseEvidenceStorageHook = bool (*)() noexcept;

void SetRebaseEvidenceStorageHook(
    RebaseEvidenceStorageHook hook) noexcept;
[[nodiscard]] bool RejectRebaseEvidenceStorage() noexcept;

using RequestDispatchFailureHook = const char* (*)() noexcept;

void SetRequestDispatchFailureHook(
    RequestDispatchFailureHook hook) noexcept;
[[nodiscard]] const char* RequestDispatchFailure() noexcept;

// Fail the original public history publication after lower-layer preparation.
// No alternate ticket store; the normal recovery/cancellation path still runs.
void FailNextTicketHistoryPublish() noexcept;

enum class BuildDispatchPhase { SelectionBegin, SelectionEnd, SubmissionBegin, SubmissionEnd };
using BuildDispatchHook = void (*)(BuildDispatchPhase) noexcept;
void SetBuildDispatchHook(BuildDispatchHook hook) noexcept;

using UnloadObservationHook = void (*)(bool entering) noexcept;
void SetUnloadObservationHook(UnloadObservationHook hook) noexcept;

using PrepareSnapshotHook = void (*)(bool entering) noexcept;
void SetPrepareSnapshotHook(PrepareSnapshotHook hook) noexcept;

// Passive identity of an admitted original transaction's charged buffer.
// Does not transfer ownership; the callback may copy test scalars only.
using PendingBudgetStorageHook = void (*)(const BudgetLedger*, std::uint64_t,
    const void*, std::size_t) noexcept;
void SetPendingBudgetStorageHook(PendingBudgetStorageHook hook) noexcept;

}  // namespace tye::runtime_control_test

#endif  // TYE_RUNTIME_CONTROL_CONTROL_RUNTIME_CONTROL_TEST_HOOKS_HPP
