#ifndef TYE_CORE_EXECUTOR_GRAPH_COMPILE_TEST_HOOKS_HPP
#define TYE_CORE_EXECUTOR_GRAPH_COMPILE_TEST_HOOKS_HPP

#include <memory>
#include <mutex>
#include <cstdint>
#include <span>
#include <vector>

namespace tye { class BudgetReservation; class Executor; class ExecutionTraceSession; struct ExecutionNodeId; struct AsyncAccessPartition; }

namespace tye::graph_compile_test {
// Tests the original Host owner-queue allocation boundary. May throw; null in
// ordinary operation, never installed in the SDK.
using OwnerQueueAdmissionHook = void (*)();
void SetOwnerQueueAdmissionHook(OwnerQueueAdmissionHook hook) noexcept;
enum class IdentitySource { ExecutionSet, Epoch, WorkerArena };
// Isolated-process boundary tests only. May advance/close a live namespace,
// never rewind it or reopen an exhausted source. Never SDK-installed.
bool AdvanceIdentitySource(IdentitySource source, std::uint64_t next) noexcept;
// Default null. The returned valid object is graph-owned and destroyed last,
// after oneTBB and all other graph members. Never installed in ModuleSdk.
using LifetimeProbeFactory = std::shared_ptr<const void> (*)();
void SetLifetimeProbeFactory(LifetimeProbeFactory factory) noexcept;
// Finite valid-callback epilogue observation, after logical completion but
// before the real oneTBB body returns. Null in production; never SDK-installed.
using EpilogueObserver = void (*)() noexcept;
void SetEpilogueObserver(EpilogueObserver observer) noexcept;
enum class BudgetPhase { Started, DomainsReleased, UniqueEdge, DuplicateEdge, Allocated, Deallocated, Settled, Aborted };
struct BudgetObservation {
    BudgetPhase Phase;
    const BudgetReservation* Token;
    std::uint64_t Initial, Base, Credit, Persistent, Map, Scratch, Allocation;
};
// Captured once per synchronous Compile; null in ordinary operation.
using BudgetObserver = void (*)(const BudgetObservation&) noexcept;
void SetBudgetObserver(BudgetObserver observer) noexcept;
enum class PathQueryKind { Declared, Access };
struct PathQueryObservation {
    PathQueryKind Kind;
    std::size_t TotalEdges, ExpandedNodes = 0, EnumeratedEdges = 0;
    bool Found = false;
};
// One aggregate notification per completed query, never per edge.
using PathQueryObserver = void (*)(const PathQueryObservation&) noexcept;
void SetPathQueryObserver(PathQueryObserver observer) noexcept;
struct AccessPairObservation {
    std::size_t Candidates = 0, Conflicts = 0, BoundaryConversions = 0;
};
// One aggregate notification per Compile, including failure, never per pair.
using AccessPairObserver = void (*)(const AccessPairObservation&) noexcept;
void SetAccessPairObserver(AccessPairObserver observer) noexcept;
// One synchronous, borrowed view after domain generation; never retain it.
using AccessDomainObserver = void (*)(std::span<const ExecutionNodeId>,
    std::span<const std::vector<AsyncAccessPartition>>) noexcept;
void SetAccessDomainObserver(AccessDomainObserver observer) noexcept;
struct OwnerWakeObservation {
    std::uint64_t ExecutionSet = 0, PlanGeneration = 0, Partition = 0, Epoch = 0;
    bool Accepted = false;
};
// Internal-only observation of a real Named admission; success is measured
// before the wait fallback can conceal a rejected notification.
using OwnerWakeObserver = void (*)(const OwnerWakeObservation&) noexcept;
void SetOwnerWakeObserver(OwnerWakeObserver observer) noexcept;
}
namespace tye::diagnostic_test {
using TraceMutexHook = void (*)(const void*, bool tryOnly);
void SetTraceMutexHook(TraceMutexHook hook) noexcept;
struct TraceAccess {
    static std::mutex& Control(Executor&) noexcept;
    static std::mutex& Graph(ExecutionTraceSession&) noexcept;
    static std::shared_ptr<ExecutionTraceSession> Session(const Executor&) noexcept;
};
// Forward-only injection into the original idle process counters. Exhaustion
// is permanent; selectors must run in isolated processes. Never SDK-installed.
bool AdvanceGraphIdentitySource(std::uint64_t next) noexcept;
enum class TraceIdentitySource { Window, Worker };
bool AdvanceTraceIdentitySource(TraceIdentitySource source, std::uint64_t next) noexcept;
}
#endif
