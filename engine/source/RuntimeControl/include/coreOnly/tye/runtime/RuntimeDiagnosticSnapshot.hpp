#ifndef TYE_CORE_RUNTIME_DIAGNOSTIC_SNAPSHOT_HPP
#define TYE_CORE_RUNTIME_DIAGNOSTIC_SNAPSHOT_HPP

// Host-only diagnostic contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTypes.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerDiagnostics.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>

namespace tye {

enum class HostDiagnosticCaptureMode : std::uint8_t {
    Essential,
    Detailed,
};

enum class HostDiagnosticAvailability : std::uint8_t {
    Available,
    Disabled,
    Unavailable,
};

struct HostDiagnosticFieldAvailability final {
    HostDiagnosticAvailability SystemHosts =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Commands =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Graphs =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Tickets =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Worlds =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Modules =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Resources =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Budget =
        HostDiagnosticAvailability::Available;
    HostDiagnosticAvailability Events =
        HostDiagnosticAvailability::Available;
};

enum class HostDiagnosticRuntimeOperation : std::uint8_t {
    Install,
    InstallStatic,
    Uninstall,
    UninstallStatic,
    Reload,
    ScopedReload,
    Unload,
    ValidationMode,
    Cancel,
};

struct RuntimeTicketDiagnosticRecord final {
    RuntimeChangeTicket Ticket;
    RuntimeChangeTicket ActualTicket;
    WorldHandle World;
    ModuleGenerationOwner Owner;
    HostDiagnosticRuntimeOperation Operation =
        HostDiagnosticRuntimeOperation::Install;
    RuntimeChangeStatus Status;
    std::uint64_t EvidenceSequence = 0;
    std::uint64_t QueueSequence = 0;
    std::uint64_t EnqueueEpoch = 0;
    bool AcceptedEmitted = false;
    bool TerminalEmitted = false;
};

struct HostDiagnosticSnapshot final {
    static constexpr std::uint32_t CurrentSchemaVersion = 1;

    std::uint32_t SchemaVersion = CurrentSchemaVersion;
    std::uint64_t Revision = 0;
    HostDiagnosticCaptureMode CaptureMode =
        HostDiagnosticCaptureMode::Detailed;
    bool Complete = true;
    bool EvidenceComplete = true;
    bool RevisionExhausted = false;
    std::uint64_t FailedCaptures = 0;
    HostDiagnosticFieldAvailability Availability;
    EventLogStats Events;
    RuntimeControlSnapshot Runtime;
    SchedulerDiagnosticSnapshot Scheduler;
    ModuleManagerDiagnosticSnapshot Modules;
    WorldManagerDiagnosticSnapshot Worlds;
    ResourceManagerDiagnosticSnapshot Resources;
    std::optional<BudgetSnapshot> Budget;
    std::vector<RuntimeTicketDiagnosticRecord> Tickets;
    // Keeps the Diagnostic ledger charge alive for as long as any reader
    // retains this immutable host-owned snapshot.
    std::shared_ptr<BudgetReservation> StorageBudget;
};

struct HostDiagnosticReadResult final {
    std::shared_ptr<const HostDiagnosticSnapshot> Current;
    DiagnosticSnapshot Changes;
    bool RequiresFullSnapshot = false;
};

Result<std::string> FormatHostDiagnosticSnapshotJson(
    const HostDiagnosticSnapshot& snapshot);

}  // namespace tye

#endif  // TYE_CORE_RUNTIME_DIAGNOSTIC_SNAPSHOT_HPP
