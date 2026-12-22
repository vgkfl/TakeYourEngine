#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>

#include <atomic>
#include <limits>
#include <utility>

#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>

namespace tye {
namespace {

bool AddEstimatedBytes(
    std::uint64_t& total,
    std::size_t count,
    std::uint64_t bytesPerItem) noexcept {
    if (count > std::numeric_limits<std::uint64_t>::max() / bytesPerItem) {
        return false;
    }
    const auto bytes = static_cast<std::uint64_t>(count) * bytesPerItem;
    if (bytes > std::numeric_limits<std::uint64_t>::max() - total) {
        return false;
    }
    total += bytes;
    return true;
}

std::optional<std::uint64_t> EstimateHostDiagnosticSnapshotBytes(
    const HostDiagnosticSnapshot& snapshot) noexcept {
    std::uint64_t bytes = 64u * 1024u;
    if (!AddEstimatedBytes(
            bytes, snapshot.Scheduler.SystemHosts.Nodes.size(), 1024) ||
        !AddEstimatedBytes(bytes, snapshot.Scheduler.Plans.size(), 2048) ||
        !AddEstimatedBytes(bytes, snapshot.Modules.Modules.size(), 2048) ||
        !AddEstimatedBytes(bytes, snapshot.Worlds.Worlds.size(), 2048) ||
        !AddEstimatedBytes(
            bytes, snapshot.Worlds.StaticBindings.size(), 256) ||
        !AddEstimatedBytes(
            bytes, snapshot.Worlds.LauncherBindings.size(), 512) ||
        !AddEstimatedBytes(bytes, snapshot.Resources.Resources.size(), 1024) ||
        !AddEstimatedBytes(bytes, snapshot.Tickets.size(), 4096)) {
        return std::nullopt;
    }
    for (const auto& host : snapshot.Scheduler.SystemHosts.Nodes) {
        if (!AddEstimatedBytes(bytes, host.Commands.size(), 1024)) {
            return std::nullopt;
        }
    }
    for (const auto& plan : snapshot.Scheduler.Plans) {
        if (!AddEstimatedBytes(bytes, plan.Units.size(), 2048) ||
            !AddEstimatedBytes(bytes, plan.Relations.size(), 256)) {
            return std::nullopt;
        }
        for (const auto& unit : plan.Units) {
            for(const auto& port:unit.Exports) {
                if(!AddEstimatedBytes(bytes,port.Name.size(),1) ||
                   !AddEstimatedBytes(bytes,port.Boundary.Entries.size(),sizeof(ExecutionNodeId)) ||
                   !AddEstimatedBytes(bytes,port.Boundary.Exits.size(),sizeof(ExecutionNodeId)))return std::nullopt;
            }
            if (!AddEstimatedBytes(bytes, unit.Commands.size(), 1024) ||
                !AddEstimatedBytes(bytes, unit.Edges.size(), 256) ||
                !AddEstimatedBytes(bytes, unit.Exports.size(), 1024) ||
                !AddEstimatedBytes(bytes, unit.CheckPoints.size(), 1024) ||
                !AddEstimatedBytes(bytes, unit.Placements.size(), 512) ||
                !AddEstimatedBytes(bytes, unit.Accesses.size(), 512) ||
                !AddEstimatedBytes(bytes, unit.ModulePins.size(), 256) ||
                !AddEstimatedBytes(bytes, unit.ResourceLayouts.size(), 256) ||
                !AddEstimatedBytes(bytes, unit.Capabilities.size(), 256) ||
                !AddEstimatedBytes(bytes, unit.HostPorts.size(), 512) ||
                !AddEstimatedBytes(
                    bytes, unit.LauncherBindings.size(), 512)) {
                return std::nullopt;
            }
        }
    }
    if (!AddEstimatedBytes(bytes, snapshot.Modules.ProcessCleanup.Entries.capacity(), 512)) {
        return std::nullopt;
    }
    if (!AddEstimatedBytes(bytes, snapshot.Resources.CleanupTransactions.capacity(), 512)) {
        return std::nullopt;
    }
    for (const auto& module : snapshot.Modules.Modules) {
        if (!AddEstimatedBytes(bytes, module.Residents.size(), 512)) {
            return std::nullopt;
        }
    }
    for (const auto& world : snapshot.Worlds.Worlds) {
        if (!AddEstimatedBytes(bytes, world.Controls.size(), 64) ||
            !AddEstimatedBytes(bytes, world.ControlInstances.capacity(), sizeof(WorldControlDiagnosticRecord)) ||
            !AddEstimatedBytes(bytes, world.Systems.size(), 64) ||
            !AddEstimatedBytes(bytes, world.Bindings.size(), 256) ||
            !AddEstimatedBytes(
                bytes, world.LauncherBindings.size(), 512)) {
            return std::nullopt;
        }
        for (const auto& control : world.ControlInstances)
            if (!AddEstimatedBytes(bytes, control.Name.capacity(), 1)) return std::nullopt;
    }
    return bytes;
}

}  // namespace

void RuntimeControl::RecordDiagnosticSnapshotFailure() noexcept {
    if (_diagnosticSnapshotFailures !=
        std::numeric_limits<std::uint64_t>::max()) {
        ++_diagnosticSnapshotFailures;
    }
    if (_diagnosticSnapshotFailurePending) return;
    _diagnosticSnapshotFailurePending = true;
    _events.EmitCriticalKernel([&] {
        return Event::Create(
            Severity::RecoverableError,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(
                MakeTypeId("tye.runtime_control")),
            "diagnostic.host_snapshot_capture_failed",
            "The host could not publish a new immutable diagnostic snapshot.",
            {});
    });
}

bool RuntimeControl::PublishDiagnosticSnapshot(
    BudgetAdmissionCategory category) noexcept {
    if (_nextDiagnosticSnapshotRevision == 0) {
        RecordDiagnosticSnapshotFailure();
        return false;
    }
    try {
        const auto scratchLimit = _budget != nullptr
                                      ? _budget->Config()
                                            .DiagnosticReaderScratchLimit
                                      : BudgetLedgerConfig::Defaults()
                                            .DiagnosticReaderScratchLimit;
        BudgetReservation snapshotBudget;
        if (_budget != nullptr) {
            auto reserved = _budget->Reserve(BudgetReservationRequest{
                BudgetSubsystem::Diagnostic,
                category,
                BudgetValueKind::Estimated,
                scratchLimit,
                1,
                BudgetScopeOwner{
                    MakeTypeId("tye.diagnostic.host_snapshot"),
                    _nextDiagnosticSnapshotRevision,
                    static_cast<std::uint64_t>(_diagnosticCaptureMode),
                },
            });
            if (!reserved) {
                RecordDiagnosticSnapshotFailure();
                return false;
            }
            snapshotBudget = std::move(reserved).Value();
            if (!snapshotBudget.Commit()) {
                RecordDiagnosticSnapshotFailure();
                return false;
            }
        }
        auto storage = std::make_shared<BudgetOwnedValue<HostDiagnosticSnapshot>>();
        auto snapshot = std::shared_ptr<HostDiagnosticSnapshot>(storage, &storage->Value);
        snapshot->Revision = _nextDiagnosticSnapshotRevision;
        snapshot->CaptureMode = _diagnosticCaptureMode;
        snapshot->FailedCaptures = _diagnosticSnapshotFailures;
        snapshot->Runtime = Snapshot();
        snapshot->Events = _events.Stats();

        const bool detailed =
            _diagnosticCaptureMode == HostDiagnosticCaptureMode::Detailed;
        {
            PublicationVisibilityGuard visibility(
                _scheduler.SharedPublicationVisibilityGate());
            snapshot->Scheduler = _scheduler.DiagnosticSnapshot(detailed);
            snapshot->Modules = _modules.DiagnosticSnapshot();
            snapshot->Worlds = _worlds.DiagnosticSnapshot();
        }
        snapshot->Resources = _resources.DiagnosticSnapshot();
        if (!snapshot->Scheduler.Complete) {
            snapshot->Availability.SystemHosts =
                HostDiagnosticAvailability::Unavailable;
            snapshot->Availability.Graphs =
                HostDiagnosticAvailability::Unavailable;
            snapshot->Availability.Commands =
                HostDiagnosticAvailability::Unavailable;
        }
        if (!snapshot->Modules.Complete) {
            snapshot->Availability.Modules =
                HostDiagnosticAvailability::Unavailable;
        }
        if (!snapshot->Worlds.Complete) {
            snapshot->Availability.Worlds =
                HostDiagnosticAvailability::Unavailable;
        }
        if (!snapshot->Resources.Complete) {
            snapshot->Availability.Resources =
                HostDiagnosticAvailability::Unavailable;
        }
        if (_budget == nullptr) {
            snapshot->Availability.Budget =
                HostDiagnosticAvailability::Unavailable;
        }
        if (!detailed) {
            snapshot->Availability.Commands =
                HostDiagnosticAvailability::Disabled;
        }

        {
            auto lock = LockControlMutex(_requestMutex);
            snapshot->Tickets.reserve(_queuedRequestStates.size());
            for (const auto& [generation, state] : _queuedRequestStates) {
                static_cast<void>(generation);
                RuntimeTicketDiagnosticRecord record;
                record.Ticket = state.Ticket;
                record.ActualTicket = state.Actual;
                record.World = state.World;
                record.Owner = state.Owner;
                record.Operation =
                    static_cast<HostDiagnosticRuntimeOperation>(state.Kind);
                record.Status = PublicStatusLocked(state);
                record.EvidenceSequence = state.EvidenceSequence;
                record.QueueSequence = state.QueueSequence;
                record.EnqueueEpoch = state.EnqueueEpoch;
                record.AcceptedEmitted = state.AcceptedEmitted;
                record.TerminalEmitted = state.TerminalEmitted;
                snapshot->Tickets.push_back(std::move(record));
            }
            std::sort(
                snapshot->Tickets.begin(), snapshot->Tickets.end(),
                [](const auto& left, const auto& right) {
                    return left.EvidenceSequence < right.EvidenceSequence;
                });
        }

        const auto estimated =
            EstimateHostDiagnosticSnapshotBytes(*snapshot);
        if (!estimated.has_value() || *estimated > scratchLimit) {
            RecordDiagnosticSnapshotFailure();
            return false;
        }
        if (_budget != nullptr) {
            if (!snapshotBudget.Resize(*estimated)) {
                RecordDiagnosticSnapshotFailure();
                return false;
            }
            snapshot->StorageBudget =
                std::make_shared<BudgetReservation>(
                    std::move(snapshotBudget));
            storage->Budget = snapshot->StorageBudget;
            snapshot->Budget = _budget->Snapshot();
        }

        snapshot->Complete =
            snapshot->Scheduler.Complete && snapshot->Modules.Complete &&
            snapshot->Worlds.Complete && snapshot->Resources.Complete &&
            (!snapshot->Budget.has_value() || snapshot->Budget->Complete);
        snapshot->EvidenceComplete =
            !snapshot->Runtime.TicketEvidenceIncomplete &&
            snapshot->Events.DroppedCount == 0 &&
            snapshot->Events.FailedEmitCount == 0 &&
            snapshot->Events.BudgetRejectedCount == 0;
        snapshot->RevisionExhausted =
            snapshot->Events.RevisionExhausted;

        std::shared_ptr<const HostDiagnosticSnapshot> published =
            std::move(snapshot);
        std::atomic_store_explicit(
            &_diagnosticSnapshot,
            std::move(published),
            std::memory_order_release);
        AdvanceIdentity(_nextDiagnosticSnapshotRevision);
        _diagnosticSnapshotFailurePending = false;
        return true;
    } catch (...) {
        RecordDiagnosticSnapshotFailure();
        return false;
    }
}

Result<void> RuntimeControl::SetDiagnosticCaptureMode(
    HostDiagnosticCaptureMode mode) {
    auto owner = RequireOwnerThread();
    if (!owner) return owner;
    if (mode != HostDiagnosticCaptureMode::Essential &&
        mode != HostDiagnosticCaptureMode::Detailed) {
        return Result<void>::Failure(
            "diagnostic.capture_mode_invalid",
            "The host diagnostic capture mode is invalid.");
    }
    const auto previous = _diagnosticCaptureMode;
    _diagnosticCaptureMode = mode;
    if (PublishDiagnosticSnapshot()) {
        return Result<void>::Success();
    }
    _diagnosticCaptureMode = previous;
    return Result<void>::Failure(
        "diagnostic.snapshot_capture_failed",
        "The host could not publish the requested diagnostic snapshot.");
}

Result<void> RuntimeControl::ConfigureCompiledDiagnostics(BudgetLedger& ledger, std::size_t bytes) {
    // Diagnostic configuration is independently synchronized by Executor and
    // is intentionally legal before Start establishes the lifecycle owner.
    return _scheduler.ConfigureCompiledDiagnostics(ledger, bytes);
}
Result<void> RuntimeControl::DisableCompiledDiagnostics() {
    _scheduler.DisableCompiledDiagnostics(); return Result<void>::Success();
}
Result<void> RuntimeControl::StartExecutionTrace(BudgetLedger& ledger, std::size_t capacity, std::size_t bytes) {
    return _scheduler.StartExecutionTrace(ledger, capacity, bytes);
}
Result<void> RuntimeControl::StopExecutionTrace() {
    auto owner = RequireOwnerThread(); if (!owner) return owner;
    _scheduler.StopExecutionTrace();
    if (PublishDiagnosticSnapshot()) return Result<void>::Success();
    return Result<void>::Failure("diagnostic.snapshot_capture_failed", "Trace stopped, but Host snapshot refresh failed.");
}

std::shared_ptr<const HostDiagnosticSnapshot>
RuntimeControl::ReadDiagnosticSnapshot() const noexcept {
    return std::atomic_load_explicit(
        &_diagnosticSnapshot, std::memory_order_acquire);
}

HostDiagnosticReadResult RuntimeControl::ReadDiagnosticChanges(
    std::uint64_t fromEventRevision,
    std::size_t maximumEvents) const {
    HostDiagnosticReadResult result;
    result.Current = ReadDiagnosticSnapshot();
    result.Changes =
        _events.Reader().Snapshot(fromEventRevision, maximumEvents);
    result.RequiresFullSnapshot =
        result.Current == nullptr || !result.Current->Complete ||
        result.Changes.RevisionGap || !result.Changes.Complete;
    return result;
}

}  // namespace tye
