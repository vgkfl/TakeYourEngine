#include <Executor/include/coreOnly/tye/executor/ExecutionDiagnostics.hpp>
#include <Executor/include/coreOnly/tye/executor/GraphCompileTestHooks.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>

namespace tye {
namespace { std::atomic<std::uint64_t> NextGraph{1}; }
bool diagnostic_test::AdvanceGraphIdentitySource(std::uint64_t next) noexcept {
    auto current = NextGraph.load(std::memory_order_relaxed);
    while (current != 0 && (next == 0 || next >= current)) {
        if (NextGraph.compare_exchange_weak(current, next, std::memory_order_relaxed)) return true;
    }
    return false;
}
std::uint64_t AllocateDiagnosticGraphIdentity() noexcept {
    return TakeIdentity(NextGraph);
}
GraphDiagnosticStorage::GraphDiagnosticStorage(BudgetReservation reservation) noexcept
    : _budget(std::move(reservation)), _used(sizeof(GraphDiagnosticStorage) + 128) {}

std::shared_ptr<GraphDiagnosticStorage> GraphDiagnosticStorage::Create(
    BudgetLedger& ledger, std::size_t bytes) noexcept {
    try {
        if (bytes < sizeof(GraphDiagnosticStorage) + 128) return {};
        auto reservation = ledger.Reserve(BudgetReservationRequest{
            .Subsystem = BudgetSubsystem::Diagnostic,
            .ValueKind = BudgetValueKind::Estimated,
            .Bytes = bytes,
            .EstimateVersion = 1,
            .Owner = {MakeTypeId("tye.diagnostic.compiled_graph"), 0, 0},
        });
        if (!reservation || !reservation.Value().Commit()) return {};
        return std::make_shared<GraphDiagnosticStorage>(std::move(reservation).Value());
    } catch (...) { return {}; }
}
void* GraphDiagnosticStorage::do_allocate(std::size_t bytes, std::size_t alignment) {
    auto used = _used.load(std::memory_order_relaxed);
    do {
        if (bytes > _budget.Bytes() || used > _budget.Bytes() - bytes) throw std::bad_alloc();
    } while (!_used.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed));
    try { return std::pmr::new_delete_resource()->allocate(bytes, alignment); }
    catch (...) { _used.fetch_sub(bytes, std::memory_order_relaxed); throw; }
}
void GraphDiagnosticStorage::do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) {
    std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    _used.fetch_sub(bytes, std::memory_order_relaxed);
}
} // namespace tye
