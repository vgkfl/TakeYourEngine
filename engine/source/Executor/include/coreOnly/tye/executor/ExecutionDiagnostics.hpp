#ifndef TYE_EXECUTOR_EXECUTION_DIAGNOSTICS_HPP
#define TYE_EXECUTOR_EXECUTION_DIAGNOSTICS_HPP

#include <atomic>
#include <memory_resource>
#include <memory>
#include <limits>
#include <string>
#include <vector>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/KernelBuildFeatures.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionPlan.hpp>

namespace tye {

// Process-local, non-reusing identity. Zero means exhausted, never wraps.
std::uint64_t AllocateDiagnosticGraphIdentity() noexcept;

// Host-only value records. No command, callback, backend pointer or code pin.
enum class GraphDiagnosticAvailability : std::uint8_t { Available, Disabled, Unavailable };
enum class GraphDiagnosticNodeKind : std::uint8_t {
    Command, CheckPoint, Start, Terminal, SchedulerReady, SchedulerBridge, StrictDispatcher
};
enum class GraphDiagnosticEdgeReason : std::uint32_t {
    Declared = 1, CheckPointOrder = 2, Placement = 4, AccessConflict = 8,
    BackendBridge = 16, BackendStart = 32, BackendTerminal = 64
};

// Each record owns its reservation and allocator. Peak requests cannot exceed
// the admitted capacity. Allocation failure affects evidence only.
class GraphDiagnosticStorage final : public std::pmr::memory_resource {
public:
    explicit GraphDiagnosticStorage(BudgetReservation reservation) noexcept;
    ~GraphDiagnosticStorage() override = default;
    static std::shared_ptr<GraphDiagnosticStorage> Create(BudgetLedger& ledger, std::size_t bytes) noexcept;
private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override;
    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override;
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
    BudgetReservation _budget;
    std::atomic<std::size_t> _used{0};
};

template<class T> struct GraphDiagnosticAllocator {
    using value_type = T;
    std::shared_ptr<GraphDiagnosticStorage> Storage;
    explicit GraphDiagnosticAllocator(std::shared_ptr<GraphDiagnosticStorage> storage) : Storage(std::move(storage)) {}
    template<class U> GraphDiagnosticAllocator(const GraphDiagnosticAllocator<U>& other) : Storage(other.Storage) {}
    T* allocate(std::size_t count) {
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) throw std::bad_alloc();
        return static_cast<T*>(Storage->allocate(count * sizeof(T), alignof(T)));
    }
    void deallocate(T* pointer, std::size_t count) noexcept { Storage->deallocate(pointer, count * sizeof(T), alignof(T)); }
    template<class U> bool operator==(const GraphDiagnosticAllocator<U>& other) const noexcept { return Storage == other.Storage; }
};

struct GraphDiagnosticNode final {
    explicit GraphDiagnosticNode(std::pmr::memory_resource* storage) : Name(storage), Scopes(storage) {}
    std::uint64_t Id = 0;
    GraphDiagnosticNodeKind Kind = GraphDiagnosticNodeKind::Command;
    ExecutionNodeId Command;
    ScopedCheckPoint CheckPoint;
    ModuleGenerationOwner Owner;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    std::uint32_t PlacementKind = 0;
    std::uint64_t PlacementRole = 0, LocationProvider = 0;
    std::uint32_t LocationIndex = 0, LocationGeneration = 0;
    std::pmr::string Name;
    std::pmr::vector<SchedulerScopeId> Scopes;
    // Command means Dispatch callback; StrictStable does not run ordinary anchors.
    bool ExecutedInMode = true;
};

struct GraphDiagnosticEdge final {
    std::uint64_t From = 0, To = 0;
    ExecutionEdgeKind Kind = ExecutionEdgeKind::Ordering;
    std::uint32_t Reasons = 0;
};

enum class GraphDiagnosticDispatch : std::uint8_t { ReadyCallback, SchedulerQueue, StrictDispatcher, SchedulerDirect, NamedLocationQueue, NamedLocationStrict };
struct GraphDiagnosticCommandMapping final {
    std::uint64_t Command = 0, BackendInput = 0, BackendOutput = 0, DispatchNode = 0;
    GraphDiagnosticDispatch Dispatch = GraphDiagnosticDispatch::ReadyCallback;
    bool HasDispatchNode = true;
};

struct GraphDiagnosticTrigger final {
    explicit GraphDiagnosticTrigger(std::pmr::memory_resource* storage) : Targets(storage) {}
    TypeId Trigger = 0;
    SystemHostId SourceHost = 0;
    AsyncTriggerBindingHandle Binding;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity Scope;
    ExecutionNodeId Producer;
    ScopedCheckPoint ReleaseCheckPoint;
    std::uint64_t PlanGeneration = 0, ExecutionSet = 0, Partition = 0;
    std::uint32_t QueueDepth = 1;
    std::pmr::vector<AsyncTriggerTargetSpec> Targets;
};

struct CompiledGraphDiagnostic final {
    explicit CompiledGraphDiagnostic(std::shared_ptr<GraphDiagnosticStorage> storage)
        : Storage(std::move(storage)), Nodes(Storage.get()), LogicalEdges(Storage.get()),
          BackendEdges(Storage.get()), StrictOrder(Storage.get()), Triggers(Storage.get()), Commands(Storage.get()) {}
    // First owner, last destruction: all pmr memory returned before budget.
    std::shared_ptr<GraphDiagnosticStorage> Storage;
    std::uint64_t Graph = 0;
    ExecutionMode Mode = ExecutionMode::Parallel;
    std::uint64_t OrderFingerprint = 0;
    std::pmr::vector<GraphDiagnosticNode> Nodes;
    std::pmr::vector<GraphDiagnosticEdge> LogicalEdges, BackendEdges;
    std::pmr::vector<ExecutionNodeId> StrictOrder;
    std::pmr::vector<GraphDiagnosticTrigger> Triggers;
    std::pmr::vector<GraphDiagnosticCommandMapping> Commands;
};

struct CompiledGraphDiagnosticView final {
    std::uint64_t Graph = 0;
    GraphDiagnosticAvailability Availability = GraphDiagnosticAvailability::Disabled;
    // Static reason strings only: a failed capture must itself allocate nothing.
    const char* Reason = "capture_disabled_at_compile";
    std::shared_ptr<const CompiledGraphDiagnostic> Value;
};

struct CompiledPartitionDiagnostic final {
    std::uint64_t ExecutionSet = 0, PlanGeneration = 0, Partition = 0, Fingerprint = 0;
    CompiledGraphDiagnosticView Graph;
    bool RetiredInPublication = false;
};
struct CompiledDiagnosticCollection final {
    explicit CompiledDiagnosticCollection(std::shared_ptr<GraphDiagnosticStorage> storage)
        : Storage(std::move(storage)), Partitions(Storage.get()) {}
    std::shared_ptr<GraphDiagnosticStorage> Storage;
    std::pmr::vector<CompiledPartitionDiagnostic> Partitions;
};
struct CompiledDiagnosticCollectionView final {
    GraphDiagnosticAvailability Availability = GraphDiagnosticAvailability::Unavailable;
    const char* Reason = "not_compiled";
    std::shared_ptr<const CompiledDiagnosticCollection> Value;
};

} // namespace tye
#endif
