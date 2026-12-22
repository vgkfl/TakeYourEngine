#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace tye {
namespace {
Result<void> Unavailable() {
    return Result<void>::Failure("kernel.feature_not_compiled",
        "Execution diagnostics were excluded from this kernel build.");
}
}

// Internal publication is optional evidence. Business lifecycle, ticket state
// and the bounded EventLog retain their original owners and failure handling.
bool RuntimeControl::PublishDiagnosticSnapshot(BudgetAdmissionCategory) noexcept { return true; }
void RuntimeControl::RecordDiagnosticSnapshotFailure() noexcept {}
Result<void> RuntimeControl::SetDiagnosticCaptureMode(HostDiagnosticCaptureMode) { return Unavailable(); }
Result<void> RuntimeControl::ConfigureCompiledDiagnostics(BudgetLedger&, std::size_t) { return Unavailable(); }
Result<void> RuntimeControl::DisableCompiledDiagnostics() { return Result<void>::Success(); }
Result<void> RuntimeControl::StartExecutionTrace(BudgetLedger&, std::size_t, std::size_t) { return Unavailable(); }
Result<void> RuntimeControl::StopExecutionTrace() { return Unavailable(); }
std::shared_ptr<const HostDiagnosticSnapshot> RuntimeControl::ReadDiagnosticSnapshot() const noexcept { return {}; }
HostDiagnosticReadResult RuntimeControl::ReadDiagnosticChanges(
    std::uint64_t fromEventRevision, std::size_t maximumEvents) const {
    HostDiagnosticReadResult result;
    result.Changes = _events.Reader().Snapshot(fromEventRevision, maximumEvents);
    result.RequiresFullSnapshot = true;
    return result;
}
Result<std::string> FormatHostDiagnosticSnapshotJson(const HostDiagnosticSnapshot&) {
    return Result<std::string>::Failure("kernel.feature_not_compiled",
        "Execution diagnostics were excluded from this kernel build.");
}
} // namespace tye
