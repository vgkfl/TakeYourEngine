#include <algorithm>
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <latch>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceCommandAccess.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerTestHooks.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <WorldManager/include/Interface/tye/world/WorldInstanceContext.hpp>
#include "../fixtures/ResourceReloadObservation.hpp"
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTestHooks.hpp>
#include "Bootstrapper/default/service/ProjectSession.hpp"
#include "Bootstrapper/default/service/RuntimeConfigurationLoader.hpp"
#include "../fixtures/RuntimeModuleFixtureApi.hpp"
#include "../fixtures/RuntimeGrantFixture.hpp"

namespace tye::scheduler_test {
struct ColdStartupAccess {
    static std::shared_ptr<PublicationVisibilityGate> Gate(const Scheduler& scheduler) {
        return scheduler.SharedPublicationVisibilityGate();
    }
};
} // namespace tye::scheduler_test

namespace {

bool RejectRuntimeBudget(tye::BudgetSubsystem subsystem) noexcept {
    return subsystem != tye::BudgetSubsystem::Runtime;
}

bool RejectDiagnosticBudget(tye::BudgetSubsystem subsystem) noexcept {
    return subsystem != tye::BudgetSubsystem::Diagnostic;
}
using namespace tye;

const auto RuntimeObservationStart = std::chrono::steady_clock::now();
auto RuntimeCaseStart = RuntimeObservationStart;

// Only coarse test boundaries: a timed-out process must retain its last phase
// without querying a Manager that the phase itself may have locked.
class TestProgress final {
public:
    void Mark(const char* phase) const {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - _start).count();
        const auto global = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - RuntimeObservationStart).count();
        std::cerr << "runtime phase=" << phase << " elapsed_ms=" << elapsed
                  << " global_ms=" << global << " case_ms="
                  << std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - RuntimeCaseStart).count()
                  << std::endl;
    }
    ~TestProgress() { Mark("owners-destroyed"); }
private:
    const std::chrono::steady_clock::time_point _start =
        std::chrono::steady_clock::now();
};

bool TraceRuntimeActions = false;
std::atomic<std::uint64_t> RuntimeObservationSequence{0};

// Only test observations: never acquire a Manager to report a blocked action.
class RuntimeActionObservation final {
public:
    explicit RuntimeActionObservation(const char* action, std::uint64_t ticket = 0)
        : _action(action), _ticket(ticket), _id(TraceRuntimeActions ? ++RuntimeObservationSequence : 0) {
        Print("enter");
    }
    ~RuntimeActionObservation() { Print(std::uncaught_exceptions() > _exceptions ? "exception" : "return"); }
private:
    void Print(const char* edge) const {
        if (!_id) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - RuntimeObservationStart).count();
        const auto caseElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - RuntimeCaseStart).count();
        std::fprintf(stderr, "runtime action=%s edge=%s id=%llu ticket=%llu total_ms=%lld global_ms=%lld case_ms=%lld\n",
            _action, edge, static_cast<unsigned long long>(_id),
            static_cast<unsigned long long>(_ticket), static_cast<long long>(elapsed),
            static_cast<long long>(elapsed), static_cast<long long>(caseElapsed));
        std::fflush(stderr);
    }
    const char* _action;
    std::uint64_t _ticket, _id;
    int _exceptions = std::uncaught_exceptions();
};

template<class Function>
decltype(auto) ObserveRuntimeAction(const char* action, Function&& function) {
    RuntimeActionObservation observation(action);
    return std::forward<Function>(function)();
}

template<class Function>
decltype(auto) ObserveRuntimeCase(const char* name, Function&& function) {
    RuntimeCaseStart = std::chrono::steady_clock::now();
    return ObserveRuntimeAction(name, std::forward<Function>(function));
}

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

bool RejectDiagnosticStorage() noexcept {
    return true;
}

std::atomic<bool> RejectNextRebaseEvidence{false};
std::atomic<bool> RejectNextRequestDispatch{false};
std::atomic<bool> InsideEpochBoundary{false};
std::atomic<std::size_t> ModuleCallbacksInsideEpochBoundary{0};
std::latch PublicationOwnerClaimed{1};
std::latch ReleasePublicationOwnerClaim{1};

struct PublicationVisibilityBarrier final {
    std::latch OwnerApplied{1};
    std::latch ReleaseOwnerApply{1};
    std::atomic<bool> ReaderReturned{false};
    std::atomic<bool> ReaderReturnedBeforeRelease{false};
};

PublicationVisibilityBarrier* ActivePublicationVisibilityBarrier = nullptr;

void ObserveEpochBoundary(
    scheduler_test::BoundaryPhase phase) noexcept {
    if (phase == scheduler_test::BoundaryPhase::Enter) {
        InsideEpochBoundary.store(true, std::memory_order_release);
    } else if (phase == scheduler_test::BoundaryPhase::Exit) {
        InsideEpochBoundary.store(false, std::memory_order_release);
    }
}

void BlockAfterPublicationOwnerClaim() noexcept {
    PublicationOwnerClaimed.count_down();
    ReleasePublicationOwnerClaim.wait();
}

void BlockAfterPublicationOwnerApply() noexcept {
    if (ActivePublicationVisibilityBarrier == nullptr) return;
    ActivePublicationVisibilityBarrier->OwnerApplied.count_down();
    ActivePublicationVisibilityBarrier->ReleaseOwnerApply.wait();
}

class ScopedEpochBoundaryCallbackProbe final {
public:
    ScopedEpochBoundaryCallbackProbe() {
        InsideEpochBoundary.store(false, std::memory_order_release);
        ModuleCallbacksInsideEpochBoundary.store(0, std::memory_order_release);
        scheduler_test::SetBoundaryPhaseHook(&ObserveEpochBoundary);
    }

    ~ScopedEpochBoundaryCallbackProbe() {
        scheduler_test::SetBoundaryPhaseHook(nullptr);
        InsideEpochBoundary.store(false, std::memory_order_release);
    }
};

bool RejectRebaseEvidenceOnce() noexcept {
    return RejectNextRebaseEvidence.exchange(
        false, std::memory_order_acq_rel);
}

const char* RejectRequestDispatchOnce() noexcept {
    return RejectNextRequestDispatch.exchange(
               false, std::memory_order_acq_rel)
               ? "runtime.pending_budget_exhausted"
               : nullptr;
}

class ScopedRebaseEvidenceFailure final {
public:
    ScopedRebaseEvidenceFailure() {
        RejectNextRebaseEvidence.store(true, std::memory_order_release);
        runtime_control_test::SetRebaseEvidenceStorageHook(
            &RejectRebaseEvidenceOnce);
    }

    ~ScopedRebaseEvidenceFailure() {
        runtime_control_test::SetRebaseEvidenceStorageHook(nullptr);
        RejectNextRebaseEvidence.store(false, std::memory_order_release);
    }
};

class ScopedRequestDispatchFailure final {
public:
    ScopedRequestDispatchFailure() {
        RejectNextRequestDispatch.store(true, std::memory_order_release);
        runtime_control_test::SetRequestDispatchFailureHook(
            &RejectRequestDispatchOnce);
    }

    ~ScopedRequestDispatchFailure() {
        runtime_control_test::SetRequestDispatchFailureHook(nullptr);
        RejectNextRequestDispatch.store(false, std::memory_order_release);
    }
};

bool HasTicketSubject(
    const Event& event,
    RuntimeChangeTicket ticket) {
    return std::any_of(
        event.Subjects.begin(),
        event.Subjects.end(),
        [&](const DiagnosticSubject& subject) {
            return subject.Kind == abi::DiagnosticSubjectKind::Ticket &&
                   subject.Trust ==
                       DiagnosticSubjectTrust::HostVerified &&
                   subject.Values[0] ==
                       abi::EncodeDiagnosticHandle(ticket.Module) &&
                   subject.Values[1] == ticket.RequestGeneration;
        });
}

std::size_t CountTicketEvents(
    const DiagnosticSnapshot& snapshot,
    RuntimeChangeTicket ticket,
    std::string_view code) {
    return static_cast<std::size_t>(std::count_if(
        snapshot.Events.begin(),
        snapshot.Events.end(),
        [&](const Event& event) {
            return event.Code == code && HasTicketSubject(event, ticket);
        }));
}

std::uint64_t TicketEventRevision(
    const DiagnosticSnapshot& snapshot,
    RuntimeChangeTicket ticket,
    std::string_view code) {
    const auto found = std::find_if(
        snapshot.Events.begin(),
        snapshot.Events.end(),
        [&](const Event& event) {
            return event.Code == code && HasTicketSubject(event, ticket);
        });
    return found == snapshot.Events.end() ? 0 : found->Revision;
}

void RequireRuntimeState(
    bool condition,
    std::string_view message,
    const RuntimeControl& runtime,
    const WorldManager& worlds,
    RuntimeChangeTicket ticket,
    WorldHandle world,
    ModuleHandle module) {
    if (condition) return;
    const auto status = runtime.Query(ticket);
    const auto control = runtime.Snapshot();
    std::string failure(message);
    failure += " [ticket.request=" +
        std::to_string(ticket.RequestGeneration);
    failure += ", ticket.module=" +
        std::to_string(ticket.Module.Index) + ":" +
        std::to_string(ticket.Module.Generation);
    failure += ", ticket.state=" +
        std::to_string(static_cast<unsigned>(status.State));
    failure += ", ticket.failure=";
    if (status.Failure.has_value()) {
        failure += std::string(status.Failure->Code()) + ":" + std::string(status.Failure->Message());
    } else {
        failure += "none";
    }
    failure += ", world.state=";
    failure += worlds.GetWorldSystemHost(world) == nullptr
                   ? "missing"
                   : "active";
    failure += ", binding=";
    failure += worlds.HasModuleBinding(world, module)
                   ? "present"
                   : "absent";
    failure += ", last_failure=";
    if (control.LastFailure.has_value()) {
        failure += std::string(control.LastFailure->Code()) + ":" +
            std::string(control.LastFailure->Message());
    } else {
        failure += "none";
    }
    failure += "]";
    throw std::runtime_error(failure);
}

struct ReloadCommitProbe final {
    static constexpr const char* TyeStableTypeName =
        "test.runtime.reload_commit_probe";
};

struct PublicationAccessCommand final {
    ResourceManager* Resources = nullptr;
    Handle<ReloadCommitProbe> Resource;
    CommandAccessMode Mode = CommandAccessMode::Read;
    std::string DebugName;

    PublicationAccessCommand(
        ResourceManager* resources,
        Handle<ReloadCommitProbe> resource,
        CommandAccessMode mode,
        std::string debugName)
        : Resources(resources),
          Resource(resource),
          Mode(mode),
          DebugName(std::move(debugName)) {}

    Result<void> Bind(CommandBindContext& context) {
        if (Resources == nullptr || !Resource.IsValid()) {
            return Result<void>::Failure(
                "test.resource_access_invalid",
                "The RuntimeControl Resource access fixture is invalid.");
        }
        if (Mode == CommandAccessMode::Write) {
            auto access = context.Write<ReloadCommitProbe>(
                *Resources, Resource);
            return access
                       ? Result<void>::Success()
                       : Result<void>::Failure(access.GetError());
        }
        auto access = context.Read<ReloadCommitProbe>(*Resources, Resource);
        return access
                   ? Result<void>::Success()
                   : Result<void>::Failure(access.GetError());
    }

    CommandResult Run(CommandRunContext&) {
        return CommandResult::Success();
    }
};

struct PublicationCheckpointCommand final {
    Result<void> Bind(CommandBindContext&) {
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext&) {
        return CommandResult::Success();
    }
};

struct ManagementPreparationProbe final {
    RuntimeControl* Runtime = nullptr;
    RuntimeChangeTicket Observe;
    std::mutex Mutex;
    std::condition_variable Wake;
    bool Entered = false;
    bool Observed = false;
    bool ObservedInsidePrepare = false;
    bool StopRejected = false;
    bool PumpRejected = false;
    bool AdoptRejected = false;
    RuntimeChangeStatus Status;
    Result<void> ObservePreparation() {
        const auto stopped = Runtime->Stop();
        StopRejected = !stopped && stopped.GetError().Code() == "runtime.control_operation_busy";
        PumpRejected = Runtime->PrepareForEpoch().ErrorCode ==
            MakeTypeId("runtime.control_operation_busy");
        std::unique_lock lock(Mutex);
        Entered = true;
        Wake.notify_all();
        ObservedInsidePrepare = Wake.wait_for(lock, std::chrono::seconds(2), [&] { return Observed; });
        return ObservedInsidePrepare ? Result<void>::Success()
            : Result<void>::Failure("test.query_blocked_by_preparation",
                "Query did not return while the real PrepareQuiesce callback was held.");
    }
};

struct CrossModuleCapabilityCommand final {
    CapabilityRead<RuntimeModuleFixtureApi> Capability;
    std::int32_t* Observed = nullptr;
    ModuleGenerationOwner* Provider = nullptr;
    std::uint64_t* ContractRevision = nullptr;
    Error* BindFailure = nullptr;

    CrossModuleCapabilityCommand(
        std::int32_t* observed,
        ModuleGenerationOwner* provider,
        std::uint64_t* contractRevision,
        Error* bindFailure) noexcept
        : Observed(observed),
          Provider(provider),
          ContractRevision(contractRevision),
          BindFailure(bindFailure) {}

    Result<void> Bind(CommandBindContext& context) {
        auto capability =
            context.RequireCapability<RuntimeModuleFixtureApi>();
        if (!capability) {
            if (BindFailure != nullptr) {
                *BindFailure = capability.GetError();
            }
            return Result<void>::Failure(capability.GetError());
        }
        Capability = std::move(capability).Value();
        *Provider = Capability.ProviderOwner();
        *ContractRevision = Capability.ContractRevision();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) {
        auto capability = context.Read(Capability);
        if (!capability) {
            return CommandResult::Fatal(
                capability.GetError().Code(),
                capability.GetError().Message());
        }
        *Observed = capability.Value()->Value;
        return CommandResult::Success();
    }
};

struct CrossModuleControlCommand final {
    ControlBinding<RuntimeModuleFixtureControlApi> Control;
    std::int32_t* Observed = nullptr;
    ModuleGenerationOwner* Provider = nullptr;

    CrossModuleControlCommand(
        std::int32_t* observed,
        ModuleGenerationOwner* provider) noexcept
        : Observed(observed), Provider(provider) {}

    Result<void> Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        auto control = context.Read(
            world.Get<RuntimeModuleFixtureControlApi>());
        if (!control) {
            return Result<void>::Failure(control.GetError());
        }
        Control = std::move(control).Value();
        *Provider = Control.Owner();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) {
        auto control = context.Read(Control);
        if (!control) {
            return CommandResult::Fatal(
                control.GetError().Code(), control.GetError().Message());
        }
        auto lease = std::move(control).Value();
        *Observed = lease.Api().Read(lease.Instance());
        return CommandResult::Success();
    }
};

struct DestroyQuiesceControl final {
    explicit DestroyQuiesceControl(
        const abi::ObjectHostContext&) noexcept {}

    ~DestroyQuiesceControl() {
        DestroyCalls.fetch_add(1, std::memory_order_relaxed);
        if (InsideEpochBoundary.load(std::memory_order_acquire)) {
            ModuleCallbacksInsideEpochBoundary.fetch_add(
                1, std::memory_order_relaxed);
        }
    }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError* error) noexcept {
        if (PreparationProbe != nullptr) {
            auto observed = PreparationProbe->ObservePreparation();
            if (!observed) {
                abi::SetModuleError(error, observed.GetError().Code().data(), observed.GetError().Message().data());
                return 0;
            }
        }
        QuiesceCalls.fetch_add(1, std::memory_order_relaxed);
        if (InsideEpochBoundary.load(std::memory_order_acquire)) {
            ModuleCallbacksInsideEpochBoundary.fetch_add(
                1, std::memory_order_relaxed);
        }
        if (!Reject.load(std::memory_order_acquire)) return 1;
        abi::SetModuleError(
            error,
            "test.destroy_control_busy",
            "The destroy Control is intentionally busy.");
        return 0;
    }

    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError* error) noexcept {
        CommitCalls.fetch_add(1, std::memory_order_relaxed);
        if (!RejectCommit.load(std::memory_order_acquire)) return 1;
        abi::SetModuleError(
            error,
            "test.destroy_control_commit_busy",
            "The destroy Control intentionally retained its retirement owner.");
        return 0;
    }

    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept {
        AbortCalls.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }

    static inline std::atomic<bool> Reject{false};
    static inline ManagementPreparationProbe* PreparationProbe = nullptr;
    static inline std::atomic<bool> RejectCommit{false};
    static inline std::atomic<std::size_t> QuiesceCalls{0};
    static inline std::atomic<std::size_t> CommitCalls{0};
    static inline std::atomic<std::size_t> AbortCalls{0};
    static inline std::atomic<std::size_t> DestroyCalls{0};
};

ControlDescriptorSnapshot DestroyQuiesceDescriptor() {
    constexpr abi::StringView name{
        "DestroyQuiesceControl",
        sizeof("DestroyQuiesceControl") - 1};
    constexpr auto descriptor =
        abi::MakeHostInjectedControlDescriptor<DestroyQuiesceControl>(
            MakeTypeId("test.runtime.destroy_quiesce_control"),
            name,
            0xd35f91b462c80117ull);
    return ControlDescriptorSnapshot{
        .Type = descriptor.Type,
        .Name = "DestroyQuiesceControl",
        .Construction = descriptor.Construction,
        .Size = descriptor.Size,
        .Alignment = descriptor.Alignment,
        .ContractHash = descriptor.ContractHash,
        .Construct = descriptor.Construct,
        .ConstructWithHost = descriptor.ConstructWithHost,
        .Destroy = descriptor.Destroy,
        .BindControl = descriptor.BindControl,
        .GetSystemHost = descriptor.GetSystemHost,
        .PrepareQuiesce = descriptor.PrepareQuiesce,
        .CommitQuiesce = descriptor.CommitQuiesce,
        .AbortQuiesce = descriptor.AbortQuiesce,
        .CaptureState = descriptor.CaptureState,
        .RestoreState = descriptor.RestoreState,
        .Scope = descriptor.Scope,
        .AllowedAccess = descriptor.AllowedAccess,
        .InterfaceVersion = descriptor.InterfaceVersion,
        .InterfaceSize = descriptor.InterfaceSize,
        .Interface = descriptor.Interface,
    };
}

ControlDescriptorSnapshot SecondDestroyQuiesceDescriptor() {
    auto descriptor = DestroyQuiesceDescriptor();
    descriptor.Type = MakeTypeId("test.runtime.destroy_quiesce_control.second");
    descriptor.Name = "SecondDestroyQuiesceControl";
    descriptor.ContractHash = 0x1fd7c8a6309be452ull;
    return descriptor;
}

ControlDescriptorSnapshot StaticDestroyQuiesceDescriptor() {
    auto descriptor = DestroyQuiesceDescriptor();
    descriptor.Type = MakeTypeId(
        "test.runtime.destroy_quiesce_control.static");
    descriptor.Name = "StaticDestroyQuiesceControl";
    descriptor.ContractHash = 0xb14741db49125283ull;
    descriptor.Scope = abi::ObjectScope::Static;
    return descriptor;
}

struct ResourceRegistryBarrier final {
    std::latch Locked{1};
    std::latch Release{1};
};

ResourceRegistryBarrier* ActiveResourceRegistryBarrier = nullptr;

void BlockLockedResourceRegistry(
    resource_manager_test::RegistryPhase phase) noexcept {
    if (phase != resource_manager_test::RegistryPhase::ReleaseLocked ||
        ActiveResourceRegistryBarrier == nullptr) {
        return;
    }
    ActiveResourceRegistryBarrier->Locked.count_down();
    ActiveResourceRegistryBarrier->Release.wait();
}

class ScopedResourceRegistryBarrier final {
public:
    ScopedResourceRegistryBarrier() {
        ActiveResourceRegistryBarrier = &_barrier;
        resource_manager_test::SetRegistryHook(
            &BlockLockedResourceRegistry);
    }

    ~ScopedResourceRegistryBarrier() {
        Release();
        resource_manager_test::SetRegistryHook(nullptr);
        ActiveResourceRegistryBarrier = nullptr;
    }

    void WaitUntilLocked() {
        RuntimeActionObservation observation("registry.WaitUntilLocked");
        _barrier.Locked.wait();
    }
    void Release() noexcept {
        if (_released) return;
        RuntimeActionObservation observation("registry.Release");
        _barrier.Release.count_down();
        _released = true;
    }

private:
    ResourceRegistryBarrier _barrier;
    bool _released = false;
};

struct CoordinatorMutexBarrier final {
    runtime_control_test::CoordinatorLockPhase Target =
        runtime_control_test::CoordinatorLockPhase::Query;
    std::latch Locked{1};
    std::latch Release{1};
};

CoordinatorMutexBarrier* ActiveCoordinatorMutexBarrier = nullptr;

void BlockCoordinatorMutex(
    runtime_control_test::CoordinatorLockPhase phase) noexcept {
    auto* barrier = ActiveCoordinatorMutexBarrier;
    if (barrier == nullptr || barrier->Target != phase) return;
    barrier->Locked.count_down();
    barrier->Release.wait();
}

class ScopedCoordinatorMutexBarrier final {
public:
    explicit ScopedCoordinatorMutexBarrier(
        runtime_control_test::CoordinatorLockPhase target) {
        _barrier.Target = target;
        ActiveCoordinatorMutexBarrier = &_barrier;
        runtime_control_test::SetCoordinatorLockHook(&BlockCoordinatorMutex);
    }

    ~ScopedCoordinatorMutexBarrier() {
        Release();
        runtime_control_test::SetCoordinatorLockHook(nullptr);
        ActiveCoordinatorMutexBarrier = nullptr;
    }

    void WaitUntilLocked() { _barrier.Locked.wait(); }
    void Release() noexcept {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }

private:
    CoordinatorMutexBarrier _barrier;
    bool _released = false;
};

std::atomic<bool> SuppressNextPublicationCancel{false};
std::atomic<std::size_t> SuppressedPublicationCancels{0};

bool ControlPublicationCancelDelivery(void*) noexcept {
    if (!SuppressNextPublicationCancel.exchange(
            false, std::memory_order_acq_rel)) {
        return true;
    }
    SuppressedPublicationCancels.fetch_add(1, std::memory_order_relaxed);
    return false;
}

class ScopedPublicationCancelSuppression final {
public:
    ScopedPublicationCancelSuppression() {
        SuppressedPublicationCancels.store(0, std::memory_order_relaxed);
        SuppressNextPublicationCancel.store(true, std::memory_order_release);
        scheduler_test::SetPublicationCancelDeliveryHook(
            &ControlPublicationCancelDelivery);
    }

    ~ScopedPublicationCancelSuppression() {
        scheduler_test::SetPublicationCancelDeliveryHook(nullptr);
        SuppressNextPublicationCancel.store(false, std::memory_order_release);
    }

    [[nodiscard]] std::size_t Suppressed() const noexcept {
        return SuppressedPublicationCancels.load(std::memory_order_relaxed);
    }
};

void Write(const std::filesystem::path& path, const std::string& value) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Could not write runtime test data.");
    output << value;
}

std::string Hex(std::uint64_t value) {
    char buffer[17]{};
    std::snprintf(
        buffer,
        sizeof(buffer),
        "%016llx",
        static_cast<unsigned long long>(value));
    return buffer;
}

std::string RuntimeModuleManifest(
    const std::filesystem::path& source,
    std::string_view id,
    std::string_view name,
    std::string_view version,
    std::string_view generationPolicy,
    std::string_view contractsJson,
    const abi::RuntimeContractSummary& contracts = {}) {
    auto parsed = service::LoadModuleManifest(source.string() + ".manifest.json");
    Require(bool(parsed), "Could not read runtime fixture metadata sidecar");
    auto input = test::CopyManifestInput(parsed.Value());
    static_cast<void>(contractsJson);
    Require(input.Contracts.ExportedControlCount == contracts.ExportedControlCount &&
        input.Contracts.ExportedControlHash == contracts.ExportedControlHash &&
        input.Contracts.ExportedSystemCount == contracts.ExportedSystemCount &&
        input.Contracts.ExportedSystemHash == contracts.ExportedSystemHash,
        "Runtime fixture contracts differ from the declared test expectation");
    input.Id = id; input.Name = name; input.Version = version;
    input.Binary = source.filename().string();
    input.GenerationPolicy = generationPolicy == "single_generation_only" ? 1 : 0;
    return abi::WriteModuleManifestV10(input);
}

void TestStagedWorldInstallationBlocksUnload(const std::filesystem::path& source) {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-staged-unload-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    std::filesystem::copy_file(source, root / source.filename());
    const auto manifest = root / "module.json";
    Write(manifest, RuntimeModuleManifest(source, "test.runtime.fixture",
        "Runtime fixture", "1.0.0", "multi_generation", "[]"));
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(budget.IsSuccess(), "staged unload budget failed");
    EventLog events;
    ResourceManager resources(events, budget.Value().get());
    ModuleManager modules(events, budget.Value().get());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    Executor executor;
    Scheduler scheduler(executor, events);
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = root / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = manifest});
    Require(loaded.IsSuccess(), "staged unload module failed to load");
    auto staged = worlds.CreateStagedWorld("unload-hidden", ValidationMode::Safe);
    auto definition = modules.AcquireDefinition(loaded.Value());
    Require(staged && definition && worlds.InstallModuleBinding(staged.Value(), definition.Value().Owner(),
        definition.Value().Descriptor(), definition.Value().CodeLifetime()), "staged unload binding failed");
    definition = decltype(definition)::Failure("released", "released");
    Require(worlds.GetActiveWorlds().empty() && worlds.HasModuleBinding(staged.Value(), loaded.Value()),
        "staged unload fixture must be installed but absent from executable projection");
    auto unload = runtime.RequestUnload(loaded.Value());
    const auto code = unload ? std::string_view("accepted") : unload.GetError().Code();
    if (unload) Require(runtime.Cancel(unload.Value()).IsSuccess(), "staged unload cleanup cancellation failed");
    std::cout << "Staged-only module unload: result=" << code
              << " binding=" << worlds.HasModuleBinding(staged.Value(), loaded.Value()) << '\n';
    Require(!unload && code == "runtime.module_still_installed" && modules.IsLoaded(loaded.Value()) &&
        worlds.HasModuleBinding(staged.Value(), loaded.Value()),
        "Runtime unload ignored an installed staged World hidden from active projection");
}

void TestUnloadPublicationHonorsVisibilityGate(const std::filesystem::path& source, bool direct = false) {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-unload-visibility-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    std::filesystem::copy_file(source, root / source.filename());
    const auto manifest = root / "module.json";
    Write(manifest, RuntimeModuleManifest(source, "test.runtime.fixture",
        "Runtime fixture", "1.0.0", "multi_generation", "[]"));
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(budget.IsSuccess(), "unload visibility budget failed");
    auto events = std::make_unique<EventLog>();
    ResourceManager resources(*events, budget.Value().get());
    ModuleManager modules(*events, budget.Value().get());
    modules.BindResourceManager(resources);
    WorldManager worlds(*events);
    Executor executor;
    Scheduler scheduler(executor, *events);
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler, {}, budget.Value().get());
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = root / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = manifest});
    Require(loaded.IsSuccess(), "unload visibility module failed to load");
    std::optional<ModuleUnloadCandidate> candidate;
    std::optional<RuntimeChangeTicket> unload;
    if (direct) {
        auto prepared = modules.PrepareUnload(loaded.Value());
        Require(prepared.IsSuccess(), "direct module visibility unload did not prepare");
        candidate.emplace(std::move(prepared).Value());
    } else {
        auto requested = runtime.RequestUnload(loaded.Value());
        Require(requested && runtime.Query(requested.Value()).State == RuntimeChangeState::Queued,
                "unload visibility request did not become ready for its actual completion path");
        unload = requested.Value();
    }
    struct Probe {
        std::mutex Mutex;
        std::condition_variable Condition;
        bool Held = false, Done = false, CompletedWhileHeld = false;
    } probe;
    auto gate = scheduler_test::ColdStartupAccess::Gate(scheduler);
    std::jthread observer([&] {
        PublicationVisibilityGuard visibility(gate);
        std::unique_lock lock(probe.Mutex);
        probe.Held = true; probe.Condition.notify_all();
        probe.Condition.wait_for(lock, std::chrono::seconds(1), [&] { return probe.Done; });
        probe.CompletedWhileHeld = probe.Done;
        // Do not read Module containers while the original writer may bypass
        // this gate. Only observe the completion flag; no data-race experiment.
    });
    bool held;
    {
        std::unique_lock lock(probe.Mutex);
        held = probe.Condition.wait_for(lock, std::chrono::seconds(1), [&] { return probe.Held; });
    }
    const auto firstPublication = !held ? 0 : direct ? static_cast<std::size_t>(
        modules.CommitUnloadAtEpochBoundary(*candidate)) : runtime.CompletePublicationsAtEpochBoundary();
    {
        std::lock_guard lock(probe.Mutex);
        probe.Done = true; probe.Condition.notify_all();
    }
    observer.join();
    const bool retained = modules.IsLoaded(loaded.Value()) &&
        (direct ? candidate->IsValid() : runtime.Query(*unload).State == RuntimeChangeState::Queued);
    const auto published = direct ? static_cast<std::size_t>(
        modules.CommitUnloadAtEpochBoundary(*candidate)) : runtime.CompletePublicationsAtEpochBoundary();
    const bool publishedState = direct || runtime.Query(*unload).State == RuntimeChangeState::Published;
    const bool unloaded = !modules.IsLoaded(loaded.Value());
    if (direct && published) modules.RetireUnload(*candidate);
    bool stopReady = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        runtime.PrepareControlThread();
        stopReady = runtime.PrepareStop();
        if (stopReady) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    std::cout << "Unload visibility gate: direct=" << direct << " held=" << held << " completed_while_held="
              << probe.CompletedWhileHeld << " published=" << published << " unloaded=" << unloaded
              << " stop_ready=" << stopReady << '\n';
    Require(stopReady, "unload visibility fixture did not reach its strict physical stop prerequisite");
    Require(held && probe.CompletedWhileHeld && firstPublication == 0 && retained && published == 1 && unloaded &&
                publishedState,
            "Unload failed to defer without mutation under the visibility gate or failed its later terminal handoff");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
}

struct Boundary final {
    RuntimeControl* Runtime = nullptr;
    WorldManager* Worlds = nullptr;

    void BeforeExecutionSwap() noexcept {
        static_cast<void>(Runtime->CommitReadyAtEpochBoundary());
    }

    void AfterExecutionSwap() noexcept {
        Runtime->CompleteAtEpochBoundary();
    }
};

Result<SchedulerRunReport> RunEpoch(
    RuntimeControl& runtime,
    Scheduler& scheduler) {
    RuntimeActionObservation observation("RunEpoch");
    return scheduler.Run(
        1,
        SchedulerEpochPreparationHook{
            &runtime,
            [](void* context) noexcept {
                return static_cast<RuntimeControl*>(context)
                           ->PrepareForEpoch()
                           .ErrorCode == 0;
            },
        });
}

void TestRuntimeSourceWatch(const std::filesystem::path& first, const std::filesystem::path& second) {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-source-watch-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    const auto binary = root / first.filename();
    const auto manifest = root / "module.json";
    std::filesystem::copy_file(first, binary);
    std::filesystem::copy_file(first.string() + ".manifest.json", manifest);
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(made.IsSuccess(), "source watch budget failed");
    std::shared_ptr<BudgetLedger> budget = std::move(made).Value();
    auto events = std::make_unique<EventLog>();
    ResourceManager resources(*events, budget.get());
    ModuleManager modules(*events, budget.get(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    WorldManager worlds(*events);
    Executor executor;
    Scheduler scheduler(executor, *events);
    RuntimeControlConfig config; config.PollMilliseconds = 5;
    RuntimeControl runtime(resources, modules, worlds, scheduler, *events, config, budget.get());
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
        worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "source watch root failed");
    RuntimeAssemblyPlan plan;
    plan.Storage.ModuleShadowRoot = root / "shadow";
    plan.Modules.push_back({manifest, true});
    auto started = runtime.Start(plan);
    Require(started.IsSuccess(), "source watch startup failed");
    Boundary boundary{&runtime, &worlds};
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({&boundary,
        [](void* p) noexcept { static_cast<Boundary*>(p)->BeforeExecutionSwap(); },
        [](void* p) noexcept { static_cast<Boundary*>(p)->AfterExecutionSwap(); }, {},
        [](void*) noexcept { return true; }})), "source watch boundary failed");
    const auto module = started.Value().Modules.front();
    const auto originalTime = std::filesystem::last_write_time(binary);
    const auto replace = [&](const std::filesystem::path& source) {
        const auto replacement = root / "replacement.dylib";
        std::filesystem::copy_file(source, replacement);
        std::filesystem::last_write_time(replacement, originalTime);
        std::filesystem::rename(replacement, binary);
    };
    replace(second);
    struct ResetAdmission final {
        ~ResetAdmission() { budget_ledger_test::SetAdmissionHook(nullptr); }
    } resetAdmission;
    budget_ledger_test::SetAdmissionHook(RejectRuntimeBudget);
    RuntimeAdvanceReport rejected;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        rejected = runtime.PrepareForEpoch();
        if (rejected.ObservedModuleChanges) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    budget_ledger_test::SetAdmissionHook(nullptr);
    Require(rejected.ObservedModuleChanges == 1 && rejected.AcceptedModuleChanges == 0 &&
        rejected.FailedModuleChanges == 1, "preserved-mtime replacement was not retained after budget rejection");
    const auto accepted = runtime.PrepareForEpoch();
    Require(accepted.ObservedModuleChanges == 1 && accepted.AcceptedModuleChanges == 1,
        "source watch failed to retry its original observation after budget recovery");
    Require(runtime.PrepareForEpoch().AcceptedModuleChanges == 0,
        "source watch created a second automatic ticket for the same observation");
    const auto waitForGeneration = [&](std::uint64_t generation) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            Require(static_cast<bool>(RunEpoch(runtime, scheduler)), "source watch epoch failed");
            if (modules.GetCodeGeneration(module) > generation) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (std::chrono::steady_clock::now() < until);
        if (const auto snapshot = runtime.ReadDiagnosticSnapshot()) {
            const auto json = FormatHostDiagnosticSnapshotJson(*snapshot);
            if (json) std::cerr << "source watch snapshot=" << json.Value() << '\n';
        }
        const auto evidence = events->Reader().Snapshot();
        const auto begin = evidence.Events.size() > 16 ? evidence.Events.size() - 16 : 0;
        for (auto index = begin; index < evidence.Events.size(); ++index) {
            const auto& event = evidence.Events[index];
            std::cerr << "source watch event=" << event.Revision << ' '
                << event.Code.View() << ' ' << event.Message.View() << '\n';
        }
        return false;
    };
    Require(waitForGeneration(1), "source watch failed to publish the recovered observation");
    const auto generation = modules.GetCodeGeneration(module);
    replace(first);
    Require(waitForGeneration(generation), "a later preserved-mtime observation was suppressed by the earlier acknowledgement");
    Require(runtime.Stop().IsSuccess(), "source watch stop failed");
    std::error_code error;
    std::filesystem::remove_all(root, error);
}

RuntimeChangeStatus WaitFor(
    RuntimeControl& runtime,
    Scheduler& scheduler,
    RuntimeChangeTicket ticket) {
    RuntimeActionObservation observation("WaitFor", ticket.RequestGeneration);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < deadline) {
        auto run = RunEpoch(runtime, scheduler);
        if (!run) {
            if (run.GetError().Code() ==
                "scheduler.boundary_publication_busy") {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            throw std::runtime_error(
                "Scheduler failed during runtime change: " +
                std::string(run.GetError().Code()) + ": " + std::string(run.GetError().Message()));
        }
        const auto status = ObserveRuntimeAction("WaitFor.Query", [&] { return runtime.Query(ticket); });
        if (TraceRuntimeActions) std::fprintf(stderr,
            "runtime ticket=%llu state=%u failure=%s\n",
            static_cast<unsigned long long>(ticket.RequestGeneration),
            static_cast<unsigned>(status.State), status.Failure ? status.Failure->Code().data() : "none");
        if (status.State == RuntimeChangeState::Published ||
            status.State == RuntimeChangeState::Failed ||
            status.State == RuntimeChangeState::Cancelled) {
            return status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto status = runtime.Query(ticket);
    throw std::runtime_error(
        "Runtime change did not settle before timeout (ticket=" +
        std::to_string(ticket.RequestGeneration) + ", state=" +
        std::to_string(static_cast<unsigned>(status.State)) +
        ", failure=" +
        (status.Failure.has_value() ? std::string(status.Failure->Code())
                                    : std::string{"none"}) +
        ").");
}

struct AsyncScopeIsolationCommand final {
    unsigned* Runs;
    Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
    CommandResult Run(CommandRunContext&) { ++*Runs; return CommandResult::Success(); }
};

template<class Host> struct AsyncScopeIsolationSystem final : ISystemHostProvider {
    inline static unsigned* Runs = nullptr;
    Host Commands;
    explicit AsyncScopeIsolationSystem(const abi::ObjectHostContext& context)
        : Commands("Async.Scope", ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        auto update = Commands.BeginUpdate();
        Require(update.template Bind<AsyncScopeIsolationCommand>({.Name = "Scope.Noop"},
            AsyncScopeIsolationCommand{Runs}) && update.Commit(), "Static async source Command failed");
    }
    ISystemHost& GetSystemHost() noexcept override { return Commands; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};

void TestStaticUninstallAsyncIsolation(const std::filesystem::path& source) {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-static-async-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    std::filesystem::copy_file(source, root / source.filename());
    const auto manifest = root / "module.json";
    Write(manifest, RuntimeModuleManifest(source, "test.runtime.fixture",
        "Runtime fixture", "1.0.0", "multi_generation", "[]"));
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(budget.IsSuccess(), "Static async shared budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget.Value());
    EventLog events;
    ResourceManager resources(events, ledger.get());
    ModuleManager modules(events, ledger.get(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(99031, ledger).IsSuccess(), "Static async Host budget binding failed");
    AsyncTaskGroupRuntimeConfig workerConfig;
    workerConfig.WorkerConcurrency = 2;
    workerConfig.MaxJoinNanoseconds = 2'000'000;
    Executor executor(workerConfig);
    Scheduler scheduler(executor, events);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "Static async owner registration failed");
    int boundary = 0;
    Require(scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}).IsSuccess(), "Static async boundary failed");
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler, {}, ledger.get());
    const auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = manifest});
    Require(loaded.IsSuccess(), loaded ? "" : "Static async module load: " +
        std::string(loaded.GetError().Code()) + ": " + std::string(loaded.GetError().Message()));
    auto definition = modules.AcquireDefinition(loaded.Value());
    Require(definition.IsSuccess(), "Static async definition failed");
    const auto owner = definition.Value().Owner();
    auto world = worlds.CreateWorld("static-async-world", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(world.IsSuccess(), "Static async World failed");
    const auto queue = [&](RuntimeChangeTicket ticket) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        RuntimeChangeStatus state;
        do {
            state = runtime.Poll(ticket);
            if (state.State == RuntimeChangeState::Queued || state.State == RuntimeChangeState::Failed) return state;
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < deadline);
        return state;
    };
    const auto run = [&] {
        auto result = scheduler.Run(1, SchedulerEpochPreparationHook{&runtime, [](void* p) noexcept {
            static_cast<RuntimeChangeCoordinator*>(p)->PrepareControlThread(); return true;
        }});
        runtime.CompletePublicationsAtEpochBoundary();
        runtime.PrepareControlThread();
        return result;
    };
    const auto publish = [&](auto requested, const char* stage) {
        Require(requested.IsSuccess(), requested ? "" : std::string(stage) + ": " +
            std::string(requested.GetError().Code()));
        const auto queued = queue(requested.Value());
        if (queued.State != RuntimeChangeState::Queued) {
            std::cerr << stage << " queue_state=" << static_cast<unsigned>(queued.State);
            if (queued.Failure) std::cerr << ' ' << queued.Failure->Code() << ':' << queued.Failure->Message();
            std::cerr << '\n';
        }
        Require(queued.State == RuntimeChangeState::Queued, "Static async fixture queue failed");
        const auto ran = run();
        if (!ran) std::cerr << stage << ' ' << ran.GetError().Code() << ':' << ran.GetError().Message() << '\n';
        Require(ran && runtime.Query(requested.Value()).State == RuntimeChangeState::Published,
            "Static async fixture publication failed");
    };
    publish(runtime.InstallStatic(loaded.Value()), "install-static");
    publish(runtime.Install(world.Value(), loaded.Value()), "install-world");
    unsigned staticRuns = 0, worldRuns = 0;
    using StaticSystem = AsyncScopeIsolationSystem<SchedulerSystemHost>;
    using WorldSystem = AsyncScopeIsolationSystem<WorldCommandSystemHost>;
    StaticSystem::Runs = &staticRuns;
    WorldSystem::Runs = &worldRuns;
    const auto descriptor = []<class T>(std::type_identity<T>, TypeId type) {
        const auto raw = abi::MakeHostInjectedSystemDescriptor<T>(type, {"Async scope", 11}, 0x92832u);
        SystemDescriptorSnapshot result;
        result.Type = raw.Type; result.Name = "Async scope"; result.Construction = raw.Construction;
        result.Size = raw.Size; result.Alignment = raw.Alignment; result.ContractHash = raw.ContractHash;
        result.Construct = raw.Construct; result.ConstructWithHost = raw.ConstructWithHost;
        result.Destroy = raw.Destroy; result.GetSystemHost = raw.GetSystemHost;
        result.PrepareQuiesce = raw.PrepareQuiesce; result.CommitQuiesce = raw.CommitQuiesce;
        result.AbortQuiesce = raw.AbortQuiesce;
        return result;
    };
    Require(worlds.AttachStaticSystem({owner, definition.Value().ResourceHost(),
        descriptor(std::type_identity<StaticSystem>{}, MakeTypeId("test.static.async.source")), definition.Value().CodeLifetime()}) &&
        worlds.AttachLocalSystem(world.Value(), {owner, definition.Value().ResourceHost(),
        descriptor(std::type_identity<WorldSystem>{}, MakeTypeId("test.world.async.source")), definition.Value().CodeLifetime()}),
        "Static async source Objects failed");
    auto plan = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
    Require(plan.IsSuccess(), plan ? "" : "Static async initial plan: " + std::string(plan.GetError().Code()));
    auto built = scheduler.SubmitPlan(plan.Value());
    Require(built.IsSuccess(), "Static async initial build failed");
    const auto buildDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto buildState = scheduler.QueryBuild(built.Value());
    while (buildState.State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < buildDeadline) {
        std::this_thread::yield();
        buildState = scheduler.QueryBuild(built.Value());
    }
    Require(buildState.State == ExecutionBuildState::Ready && scheduler.QueuePublication(built.Value()) && run(),
        "Static async actual source plan did not publish");
    Require(run().IsSuccess(), "Static async published source Epoch failed");
    if (!staticRuns || !worldRuns)
        std::cerr << "Static async source runs: static=" << staticRuns << " world=" << worldRuns
            << " commands=" << scheduler.Snapshot().Commands << " world_state="
            << static_cast<unsigned>(worlds.Get(world.Value())->State) << '\n';
    Require(staticRuns && worldRuns, "Static async Commands did not run");
    auto observation = scheduler.PrepareAsyncQuiesce();
    Require(observation && observation.Value()->ExecutionOwner, "Static async execution observation failed");
    auto execution = observation.Value()->ExecutionOwner;
    Require(scheduler.AbortAsyncQuiesce(observation.Value()).IsSuccess(), "Static async observation Abort failed");
    std::shared_ptr<CompiledExecutionPartition> worldPartition, staticPartition;
    for (const auto& partition : execution->Partitions) {
        const auto scopes = partition->Scopes();
        if (std::find(scopes.begin(), scopes.end(), worlds.ScopeOf(world.Value())) != scopes.end())
            worldPartition = partition;
        else staticPartition = partition;
    }
    Require(worldPartition && staticPartition, "Static async fixture requires distinct actual scope partitions");
    auto* arena = worldPartition->TaskGroups();
    struct Held final {
        std::atomic<bool> Entered{false}, Release{false}, Cancelled{false};
    };
    auto localTask = std::make_shared<Held>(), staticTask = std::make_shared<Held>(), currentTask = std::make_shared<Held>();
    struct Unblock final {
        std::shared_ptr<Held> Local, Static, Current;
        ~Unblock() { Local->Release = true; Static->Release = true; Current->Release = true; }
    } unblock{localTask, staticTask, currentTask};
    const auto request = [&](AsyncScopeIdentity scope, const auto& partition) {
        AsyncTaskGroupRequest result;
        result.Owner = owner; result.World = scope;
        for (const auto& unit : plan.Value()->Units()) {
            if (unit->Publication().World == scope.AsLegacyWorld() && !unit->Commands().Nodes.empty()) {
                result.ParentCommand = unit->Commands().Nodes.front().Id.Origin;
                break;
            }
        }
        result.CodeLifetime = definition.Value().CodeLifetime();
        result.ExecutionSet = execution->ExecutionIdentity;
        result.PlanGeneration = execution->PlanGeneration;
        result.Partition = partition->Id().Value;
        result.OriginEpoch = scheduler.Snapshot().Epochs;
        result.StructuredPayloads = false; // Host-owned Instance/Invoke route, not a module payload transfer.
        return result;
    };
    const auto localRequest = request(AsyncScopeIdentity::World(world.Value()), worldPartition);
    const auto staticRequest = request(MakeStaticAsyncScopeIdentity(owner), staticPartition);
    const auto submit = [&](AsyncTaskGroupHandle group, const auto& held) {
        AsyncTaskRequest task;
        task.Instance = held;
        task.Invoke = [](void* p, const AsyncTaskContext& context) noexcept {
            auto& state = *static_cast<Held*>(p);
            state.Entered = true;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!state.Release && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            state.Cancelled = context.IsCancellationRequested();
            return !state.Cancelled;
        };
        Require(arena->Submit(group, std::move(task)).IsSuccess(), "Static async Host Task failed");
    };
    const auto begin = [&](const auto& input, const auto& held) {
        auto group = arena->BeginTaskGroup(input);
        Require(group.IsSuccess(), group ? "" : "Static async Host TaskGroup: " +
            std::string(group.GetError().Code()) + ": " + std::string(group.GetError().Message()));
        submit(group.Value(), held);
        return group.Value();
    };
    const auto localGroup = begin(localRequest, localTask);
    const auto staticGroup = begin(staticRequest, staticTask);
    const auto started = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while ((!localTask->Entered || !staticTask->Entered) && std::chrono::steady_clock::now() < started)
        std::this_thread::yield();
    Require(localTask->Entered && staticTask->Entered, "Static async Tasks did not enter");
    auto first = runtime.UninstallStatic(loaded.Value());
    Require(first.IsSuccess(), "Static async uninstall did not prepare");
    auto admitted = arena->BeginTaskGroup(localRequest);
    const bool localAdmission = admitted.IsSuccess();
    if (admitted) { static_cast<void>(arena->Join(admitted.Value())); static_cast<void>(arena->ReleaseTaskGroup(admitted.Value())); }
    Require(queue(first.Value()).State == RuntimeChangeState::Queued && runtime.Cancel(first.Value()),
        "Static async pending request did not cancel");
    runtime.PrepareControlThread();
    const auto afterAbort = arena->Query(localGroup);
    const bool abortPreserved = afterAbort && afterAbort.Value().State == AsyncTaskGroupState::Open &&
        worlds.HasStaticModuleBinding(owner);
    // A new plan may replace an immutable World partition. End that original
    // task normally, then test retirement against work in the published World.
    localTask->Release = true;
    const auto localExit = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < localExit) {
        const auto local = arena->Query(localGroup);
        if (!local || local.Value().PendingTasks == 0) break;
        std::this_thread::yield();
    }
    Require(arena->Join(localGroup) && arena->ReleaseTaskGroup(localGroup), "Static async original World Task did not exit");
    execution.reset(); worldPartition.reset(); staticPartition.reset();
    plan = decltype(plan)::Failure("released", "original snapshot released");
    auto removal = runtime.UninstallStatic(loaded.Value());
    Require(removal && queue(removal.Value()).State == RuntimeChangeState::Queued && run() &&
        runtime.Query(removal.Value()).State == RuntimeChangeState::Published, "Static async uninstall did not publish");
    auto currentObservation = scheduler.PrepareAsyncQuiesce(owner, AsyncScopeIdentity::World(world.Value()));
    Require(currentObservation && currentObservation.Value()->ExecutionOwner, "Static async current execution observation failed");
    auto current = currentObservation.Value()->ExecutionOwner;
    Require(scheduler.AbortAsyncQuiesce(currentObservation.Value()).IsSuccess(), "Static async current observation Abort failed");
    auto currentRequest = localRequest;
    currentRequest.ExecutionSet = current->ExecutionIdentity;
    currentRequest.PlanGeneration = current->PlanGeneration;
    currentRequest.OriginEpoch = scheduler.Snapshot().Epochs;
    for (const auto& partition : current->Partitions) {
        const auto scopes = partition->Scopes();
        if (std::find(scopes.begin(), scopes.end(), worlds.ScopeOf(world.Value())) != scopes.end()) {
            Require(partition->TaskGroups() == arena, "Static async current World changed WorkerArena");
            currentRequest.Partition = partition->Id().Value;
        }
    }
    auto currentGroup = arena->BeginTaskGroup(currentRequest);
    const bool currentAdmission = currentGroup.IsSuccess();
    if (currentGroup) submit(currentGroup.Value(), currentTask);
    const auto currentStart = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (currentGroup && !currentTask->Entered && std::chrono::steady_clock::now() < currentStart) std::this_thread::yield();
    const auto pendingLocal = currentGroup ? arena->Query(currentGroup.Value()) :
        Result<AsyncTaskGroupSnapshot>::Failure("test.no_current_group", "current admission rejected");
    const bool localPreserved = pendingLocal && pendingLocal.Value().State == AsyncTaskGroupState::Open &&
        pendingLocal.Value().PendingTasks == 1 && currentTask->Entered && !currentTask->Release;
    staticTask->Release = true;
    std::size_t retired = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    do {
        scheduler.DrainRetiredPublications();
        retired += runtime.DrainRetiredChanges();
        if (retired) break;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    const bool retiredWithoutLocalExit = retired != 0 && !currentTask->Release && currentGroup && arena->Query(currentGroup.Value()) &&
        worlds.HasModuleBinding(world.Value(), owner) && !worlds.HasStaticModuleBinding(owner);
    currentTask->Release = true;
    const auto cleanup = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < cleanup) {
        const auto local = currentGroup ? arena->Query(currentGroup.Value()) :
            Result<AsyncTaskGroupSnapshot>::Failure("test.no_current_group", "current admission rejected");
        if (!local || local.Value().PendingTasks == 0) break;
        std::this_thread::yield();
    }
    if (currentGroup) { static_cast<void>(arena->Join(currentGroup.Value())); static_cast<void>(arena->ReleaseTaskGroup(currentGroup.Value())); }
    while (((currentGroup && arena->Query(currentGroup.Value())) || arena->Query(staticGroup)) && std::chrono::steady_clock::now() < cleanup) {
        static_cast<void>(arena->PumpRetirement(owner));
        scheduler.DrainRetiredPublications();
        static_cast<void>(runtime.DrainRetiredChanges());
        std::this_thread::yield();
    }
    std::cout << "Static async isolation: admission=" << localAdmission << " abort=" << abortPreserved
        << " current_admission=" << currentAdmission << " world_task=" << localPreserved
        << " retired_without_world_exit=" << retiredWithoutLocalExit << '\n';
    Require(localAdmission && abortPreserved && currentAdmission && localPreserved && retiredWithoutLocalExit &&
        !localTask->Cancelled && !currentTask->Cancelled && staticTask->Cancelled && !arena->Query(localGroup) &&
        !arena->Query(staticGroup) && (!currentGroup || !arena->Query(currentGroup.Value())),
        "Static uninstall expanded async admission, cancellation or retirement into the surviving World");
    Require(scheduler.ClearEpochBoundaryHandler(&boundary).IsSuccess(), "Static async boundary cleanup failed");
}

void TestCoordinatorRequestIdentityExhaustion(const std::filesystem::path& source) {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-request-identity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    std::filesystem::copy_file(source, root / source.filename());
    const auto manifest = root / "module.json";
    Write(manifest, RuntimeModuleManifest(source, "test.runtime.fixture",
        "Runtime fixture", "1.0.0", "multi_generation", "[]"));
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(made.IsSuccess(), "Request identity budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(made.Value());
    EventLog events;
    ResourceManager resources(events, ledger.get());
    ModuleManager modules(events, ledger.get(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(99041, ledger).IsSuccess(), "Request identity Host budget failed");
    Executor executor;
    Scheduler scheduler(executor, events);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "Request identity owner registration failed");
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler, {}, ledger.get());
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
    Require(loaded.IsSuccess(), "Request identity definition load failed");
    auto a = worlds.CreateWorld("identity-a", ValidationMode::Safe, WorldModuleMode::Manual);
    auto b = worlds.CreateWorld("identity-b", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(a && b, "Request identity Worlds failed");
    const auto drain = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            if (runtime.PrepareStop()) return;
            std::this_thread::yield();
        }
        Require(false, "Request identity original cleanup did not drain");
    };
    auto old = runtime.RequestValidationMode(b.Value(), ValidationMode::Debug);
    Require(old && old.Value().IsValid() && old.Value().RequestGeneration == 1 && runtime.Cancel(old.Value()),
        "Request identity initial ticket failed");
    Require(runtime.AcknowledgeTerminalHistory(old.Value()), "Request identity initial history failed");
    drain();
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    Require(!runtime_control_test::SeedNextCoordinatorRequestIdentityForTesting(runtime, 0) &&
        !runtime_control_test::SeedNextCoordinatorRequestIdentityForTesting(runtime, 1) &&
        runtime_control_test::SeedNextCoordinatorRequestIdentityForTesting(runtime, maximum),
        "Request identity boundary probe reset, reversed or failed to advance the original counter");
    auto last = runtime.RequestValidationMode(a.Value(), ValidationMode::Debug);
    Require(last && last.Value().IsValid() && last.Value().RequestGeneration == maximum,
        "Request identity MAX ticket was not issued exactly once");
    Require(!runtime_control_test::SeedNextCoordinatorRequestIdentityForTesting(runtime, maximum),
        "Request identity probe changed an active coordinator");
    Require(runtime.Cancel(last.Value()) && runtime.AcknowledgeTerminalHistory(last.Value()),
        "Request identity last ticket did not cancel");
    drain();
    const auto fingerprint = worlds.PublicationFingerprint();
    auto after = runtime.RequestValidationMode(a.Value(), ValidationMode::Debug);
    auto repeated = runtime.RequestValidationMode(b.Value(), ValidationMode::Debug);
    const bool rejected = !after && after.GetError().Code() == "runtime.request_identity_exhausted" &&
        !repeated && repeated.GetError().Code() == "runtime.request_identity_exhausted";
    const bool invalidAccepted = after && !after.Value().IsValid();
    const bool oldRevived = repeated && repeated.Value() == old.Value();
    static unsigned dispatchCalls = 0;
    dispatchCalls = 0;
    runtime_control_test::SetRequestDispatchFailureHook([]() noexcept -> const char* { ++dispatchCalls; return nullptr; });
    auto destroy = runtime.DestroyWorld(a.Value());
    runtime_control_test::SetRequestDispatchFailureHook(nullptr);
    auto module = runtime.InstallStatic(loaded.Value());
    const bool beforePrepare = !destroy && destroy.GetError().Code() == "runtime.request_identity_exhausted" &&
        !module && module.GetError().Code() == "runtime.request_identity_exhausted" && dispatchCalls == 0 &&
        worlds.PublicationFingerprint() == fingerprint && !worlds.HasStaticModuleBinding(loaded.Value());
    const bool seedCannotRevive = !runtime_control_test::SeedNextCoordinatorRequestIdentityForTesting(runtime, maximum);
    const auto historical = runtime.Query(old.Value());
    auto wrongWorld = old.Value();
    wrongWorld.World = a.Value();
    const bool oldPreserved = historical.State == RuntimeChangeState::Cancelled &&
        runtime.Query(wrongWorld).State == RuntimeChangeState::Failed;
    // The old implementation can register an unreachable zero ticket and a
    // colliding historical id. Drain the original slot owners before reporting.
    drain();
    std::cout << "Request identity exhaustion: invalid_accepted=" << invalidAccepted << " old_revived=" << oldRevived
        << " rejected=" << rejected << " before_prepare=" << beforePrepare << " old_history=" << oldPreserved << '\n';
    Require(rejected && !invalidAccepted && !oldRevived && beforePrepare && seedCannotRevive && oldPreserved,
        "Coordinator request identity wrapped, revived history, or entered preparation after exhaustion");
}

struct PublicationGrantCommand final {
    AccessRegistry* Directory;
    AccessBackingHandle Backing;
    ModuleGenerationOwner Owner;
    unsigned* Runs = nullptr;
    AsyncScopeIdentity Scope;
    Result<void> Bind(CommandBindContext& context) {
        auto grant = Directory->BindNativeCommand(context, Scope.IsValid() ? Scope : MakeStaticAsyncScopeIdentity(Owner),
            Backing, 1, 0, AccessMode::Read);
        return grant ? Result<void>::Success() : Result<void>::Failure(grant.GetError());
    }
    CommandResult Run(CommandRunContext&) { if (Runs) ++*Runs; return CommandResult::Success(); }
};
struct PublicationGrantRevoke final {
    AccessRegistry* Directory; ModuleGenerationOwner Owner; AccessBackingHandle Backing;
    bool Called = false, Revoked = false;
};
std::shared_ptr<const void>* CapturedPublicationLifetime = nullptr;
void CapturePublicationLifetime(const ExecutionBuildTicket&, const RuntimePlanSnapshot&,
    const ExecutionPublicationHooks& hooks, const PublicationVisibilityGate*, bool) noexcept {
    if (CapturedPublicationLifetime != nullptr) *CapturedPublicationLifetime = hooks.Lifetime;
}

struct QueueLifetimeBarrier final {
    std::mutex Mutex;
    std::condition_variable Wake;
    bool Entered = false;
    bool Released = false;
    bool TimedOut = false;
};
QueueLifetimeBarrier* ActiveQueueLifetimeBarrier = nullptr;
void HoldAfterQueueLifetime() noexcept {
    auto* barrier = ActiveQueueLifetimeBarrier;
    if (barrier == nullptr) return;
    std::unique_lock lock(barrier->Mutex);
    barrier->Entered = true;
    barrier->Wake.notify_all();
    barrier->TimedOut = !barrier->Wake.wait_for(lock, std::chrono::seconds(2),
        [&] { return barrier->Released; });
}
PublicationGrantRevoke* GrantRevokeAtAdmission = nullptr;

struct CandidateAccessObservation final {
    const RuntimePlanSnapshot* ForeignPlan = nullptr;
    const HostCommandAccessGrantSet* ForeignSet = nullptr;
    unsigned Checks = 0;
    bool Valid = true;
};
CandidateAccessObservation* CandidateAccessProbe = nullptr;
void ObserveCandidateAccess(const ExecutionBuildTicket& ticket, const RuntimePlanSnapshot& plan,
    const ExecutionPublicationHooks& hooks, const PublicationVisibilityGate* gate, bool claimed) noexcept {
    auto* probe = CandidateAccessProbe;
    if (!probe) return;
    ++probe->Checks;
    HostAccessPublicationProjection projection;
    auto wrongTicket = ticket; ++wrongTicket.RequestGeneration;
    auto wrongBase = ticket; ++wrongBase.BasePlanGeneration;
    if (!hooks.PrepareAccessPublication ||
        hooks.PrepareAccessPublication(hooks.Context, wrongTicket, plan, claimed, projection) ||
        hooks.PrepareAccessPublication(hooks.Context, wrongBase, plan, claimed, projection) ||
        hooks.PrepareAccessPublication(hooks.Context, ticket, *probe->ForeignPlan, claimed, projection) ||
        hooks.PrepareAccessPublication(hooks.Context, ticket, plan, !claimed, projection) ||
        !hooks.PrepareAccessPublication(hooks.Context, ticket, plan, claimed, projection)) {
        probe->Valid = false; return;
    }
    if (probe->ForeignSet->PublicationValid(gate, &projection)) probe->Valid = false;
    for (const auto& unit : plan.Units()) for (const auto& set : unit->Commands().HostAccessGrants())
        if (!set->PublicationValid(gate, &projection) || set->PublicationValid(nullptr, &projection))
            probe->Valid = false;
}

template<class GrantHost = SchedulerSystemHost>
void TestGrantClaimCoordinatorCleanup(const std::filesystem::path& first, unsigned candidateInstall = 0,
    bool residentOnly = false) {
    std::cerr << "grant-coordinator start\n";
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-grant-publication-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    const auto binary = root / first.filename();
    std::filesystem::copy_file(first, binary);
    const auto manifest = root / "module.json";
    const auto sourceManifest = service::LoadModuleManifest(first.string() + ".manifest.json");
    if (!sourceManifest) std::cerr << sourceManifest.GetError().Code() << ": " << sourceManifest.GetError().Message() << '\n';
    Require(bool(sourceManifest), "grant fixture manifest missing");
    auto manifestInput = test::CopyManifestInput(sourceManifest.Value());
    manifestInput.Binary = first.filename().string();
    Write(manifest, abi::WriteModuleManifestV10(manifestInput));
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(budget.IsSuccess(), "grant coordinator budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget.Value());
    EventLog events;
    ResourceManager resources(events, ledger.get());
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(921, ledger).IsSuccess(), "grant coordinator directory failed");
    ModuleManager modules(events, ledger.get(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    Executor executor;
    Scheduler scheduler(executor, events);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "grant coordinator registration failed");
    int boundary = 0;
    Require(scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}).IsSuccess(), "grant coordinator boundary failed");
    RuntimeControlConfig config;
    config.MaxPendingChanges = 1;
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler, config, ledger.get());
    const auto queue = [&](RuntimeChangeTicket ticket) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        RuntimeChangeStatus state;
        do {
            state = runtime.Poll(ticket);
            if (state.State == RuntimeChangeState::Queued || state.State == RuntimeChangeState::Failed) return state;
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < deadline);
        return state;
    };
    const auto run = [&] {
        auto result = scheduler.Run(1, SchedulerEpochPreparationHook{&runtime, [](void* p) noexcept {
            static_cast<RuntimeChangeCoordinator*>(p)->PrepareControlThread();
            return true;
        }});
        runtime.CompletePublicationsAtEpochBoundary();
        runtime.PrepareControlThread();
        return result;
    };
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
    Require(loaded.IsSuccess(), loaded ? "" : "grant coordinator module load: " + std::string(loaded.GetError().Code()) + ": " + std::string(loaded.GetError().Message()));
    auto world = worlds.CreateWorld("grant-coordinator", ValidationMode::Safe);
    Require(world.IsSuccess(), "grant coordinator World failed");
    const ModuleGenerationOwner native = candidateInstall
        ? ModuleGenerationOwner{loaded.Value(), modules.GetCodeGeneration(loaded.Value())}
        : ModuleGenerationOwner{{901, 1}, 1};
    const auto scope = candidateInstall == 2 ? AsyncScopeIdentity::World(world.Value()) : MakeStaticAsyncScopeIdentity(native);
    if (!candidateInstall) Require(worlds.InstallStaticModuleBinding(native).IsSuccess(), "grant native owner failed");
    const auto requestInstall = [&] { return candidateInstall == 1 ? runtime.InstallStatic(loaded.Value()) :
        runtime.Install(world.Value(), loaded.Value()); };
    if (residentOnly) {
        auto initial = requestInstall();
        Require(initial && queue(initial.Value()).State == RuntimeChangeState::Queued && run() &&
            runtime.Query(initial.Value()).State == RuntimeChangeState::Published,
            "resident reload fixture requires a real published installation");
        Require(runtime.AcknowledgeTerminalHistory(initial.Value()), "resident initial history");
    }
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::weak_ptr<const void> oldGrantStorage = storage;
    const std::array<AccessRange, 1> range{{{0, 32}}};
    auto backing = worlds.Accesses()->RegisterNative({native, scope, storage->data(),
        32, 8, 1, range, std::make_shared<int>(1), storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }});
    Require(backing.IsSuccess(), "grant coordinator native backing failed");
    GrantHost host("Grant.Coordinator", native);
    Require(host.Connect(candidateInstall == 2 ? static_cast<ISystemHost&>(*worlds.GetWorldSystemHost(world.Value())) :
        static_cast<ISystemHost&>(worlds.GetStaticSystemHost())).IsSuccess(),
        "grant coordinator connect failed");
    auto update = host.BeginUpdate();
    unsigned runs = 0;
    auto command = update.template Bind<PublicationGrantCommand>({.Name = "Grant.Coordinator.Read"},
        PublicationGrantCommand{worlds.Accesses(), backing.Value(), native, &runs, scope});
    Require(command && update.Commit(), "grant coordinator command failed");
    if (candidateInstall && !residentOnly) {
        auto api = modules.AcquireCapability<RuntimeGrantFixtureApi>();
        Require(bool(api), "candidate grant fixture configuration capability");
        const auto h = backing.Value();
        api.Value()->Configure({h.Index, h.Generation, h.Provider}, &runs);
    }
    std::shared_ptr<const RuntimePlanSnapshot> foreignPlan;
    CandidateAccessObservation probe;
    if (candidateInstall == 1 && !residentOnly) {
        auto snapshot = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
        Require(snapshot.IsSuccess(), "candidate foreign snapshot");
        foreignPlan = snapshot.Value(); probe.ForeignPlan = foreignPlan.get();
        for (const auto& unit : foreignPlan->Units()) for (const auto& set : unit->Commands().HostAccessGrants())
            probe.ForeignSet = set.get();
        Require(probe.ForeignSet != nullptr, "candidate foreign set");
        auto replace = host.BeginUpdate();
        Require(replace.Remove(command.Value()).IsSuccess(), "candidate replace initial command");
        Require(replace.Commit().IsSuccess(), "foreign command removal");
    } else if (candidateInstall && !residentOnly) {
        auto remove = host.BeginUpdate();
        Require(remove.Remove(command.Value()) && remove.Commit(), "candidate uses its own prepared author");
    }
    // This native Host is resident, not an object prepared by the module
    // installation below. Initialize its immutable binding through the ordinary
    // resident build; a speculative candidate must not first-bind this author.
    if (!candidateInstall || residentOnly) {
        const auto resident = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
        if (!resident) std::cerr << resident.GetError().Code() << ": " << resident.GetError().Message() << '\n';
        Require(resident.IsSuccess(), "grant resident initialization failed");
        if (residentOnly) {
            auto submitted = scheduler.SubmitPlan(resident.Value());
            Require(bool(submitted), "resident plan submit");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Pending &&
                std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Require(scheduler.QueuePublication(submitted.Value()).IsSuccess(), "resident plan queue");
            Require(run().IsSuccess(), "resident plan publication");
        }
    }
    if (residentOnly) {
        Require(run() && runs == 1, "legal resident grant did not execute");
        auto stale = runtime.RequestReload(loaded.Value());
        const auto expected = candidateInstall == 1 ? "world.static_generation_owner_ambiguous" :
            "access.publication_closure_invalid";
        Require(!stale && stale.GetError().Code() == expected &&
            modules.GetCodeGeneration(loaded.Value()) == native.CodeGeneration && run() && runs == 2 && run() && runs == 3,
            "mixed-generation candidate escaped early rejection or damaged old execution");
        return;
    }
    auto install = requestInstall();
    std::cerr << "grant-coordinator install-requested\n";
    if (!install) std::cerr << install.GetError().Code() << ": " << install.GetError().Message() << '\n';
    Require(install.IsSuccess(), "grant coordinator install request failed");
    if (candidateInstall == 1) {
        Require(::setenv("TYE_TEST_RUNTIME_CHANGE_ALLOCATION_FAILURE", "publication_lifetime", 1) == 0,
            "Could not select bounded publication-lifetime admission failure.");
        const auto refused = queue(install.Value());
        Require(::unsetenv("TYE_TEST_RUNTIME_CHANGE_ALLOCATION_FAILURE") == 0,
            "Could not clear publication-lifetime admission failure.");
        runtime.PrepareControlThread();
        Require(refused.State == RuntimeChangeState::Failed && refused.Failure &&
            refused.Failure->Code() == "runtime.publication_lifetime_allocation_failed" &&
            runtime.AcknowledgeTerminalHistory(install.Value()) && !worlds.HasStaticModuleBinding(native),
            "Failure before hook lifetime transfer stranded a candidate or its callback marker.");
        install = requestInstall();
        Require(install.IsSuccess(), "Hook allocation rejection did not return installation ownership.");
        QueueLifetimeBarrier barrier;
        ActiveQueueLifetimeBarrier = &barrier;
        scheduler_test::SetAfterQueueVisibleHook(&HoldAfterQueueLifetime);
        bool queryCompleted = false, cancellationWon = false, stopDeferred = false;
        std::jthread competing([&] {
            {
                std::unique_lock lock(barrier.Mutex);
                if (!barrier.Wake.wait_for(lock, std::chrono::seconds(2), [&] { return barrier.Entered; })) return;
            }
            const auto before = runtime.Query(install.Value());
            queryCompleted = before.State == RuntimeChangeState::Queued && before.BuildTicket.IsValid();
            cancellationWon = runtime.Cancel(install.Value()).IsSuccess();
            scheduler.CancelBuild(before.BuildTicket);
            // A busy management pump must leave the same cleanup pending.
            runtime.PrepareControlThread();
            stopDeferred = !runtime.PrepareStop();
            std::lock_guard lock(barrier.Mutex);
            barrier.Released = true;
            barrier.Wake.notify_all();
        });
        const auto cancelled = queue(install.Value());
        competing.join();
        scheduler_test::SetAfterQueueVisibleHook(nullptr);
        ActiveQueueLifetimeBarrier = nullptr;
        Require(!barrier.TimedOut && queryCompleted && cancellationWon && stopDeferred &&
            cancelled.State == RuntimeChangeState::Cancelled && !worlds.HasStaticModuleBinding(native),
            "The original afterQueue holder blocked Query/cancel or allowed concurrent cleanup/Stop.");
        runtime.PrepareControlThread();
        Require(runtime.AcknowledgeTerminalHistory(install.Value()), "Late queue cleanup did not settle.");
        install = requestInstall();
        Require(install.IsSuccess(), "Late queue cleanup did not return the original installation ownership.");
    }
    const auto installed = queue(install.Value());
    if (installed.Failure) std::cerr << installed.Failure->Code() << ": " << installed.Failure->Message() << '\n';
    Require(installed.State == RuntimeChangeState::Queued, "grant coordinator install failed");
    if (candidateInstall) {
        Require(!worlds.HasStaticModuleBinding(native) && !worlds.HasModuleBinding(world.Value(), native) && !runs,
            "candidate became visible before publication");
        Require(runtime.Cancel(install.Value()).IsSuccess(), "candidate queued cancel");
        runtime.PrepareControlThread();
        Require(runtime.Query(install.Value()).State == RuntimeChangeState::Cancelled && !runs &&
            runtime.AcknowledgeTerminalHistory(install.Value()), "candidate cancellation did not remain unpublished");
        install = requestInstall();
        Require(install && queue(install.Value()).State == RuntimeChangeState::Queued, "candidate retry install");
        if (candidateInstall == 1) {
            CandidateAccessProbe = &probe;
            scheduler_test::SetAccessPublicationHook(&ObserveCandidateAccess);
        }
    }
    const auto installedRun = run();
    scheduler_test::SetAccessPublicationHook(nullptr); CandidateAccessProbe = nullptr;
    if (candidateInstall && runtime.Query(install.Value()).State != RuntimeChangeState::Published) {
        const auto failed = scheduler.QueryBuild(runtime.Query(install.Value()).BuildTicket);
        throw std::runtime_error("candidate Access publication: " + (failed.Failure ? std::string(failed.Failure->Code()) : std::string("no failure evidence")));
    }
    Require(installedRun.IsSuccess(), "grant coordinator install execution failed");
    Require(runtime.Query(install.Value()).State == RuntimeChangeState::Published, "install not finalized");
    Require(runtime.AcknowledgeTerminalHistory(install.Value()), "grant install history not terminal");
    if (candidateInstall) {
        Require(candidateInstall != 1 || (probe.Checks == 2 && probe.Valid), "candidate exact slot/plan/set/phase evidence failed");
        Require(candidateInstall == 1 ? worlds.HasStaticModuleBinding(native) : worlds.HasModuleBinding(world.Value(), native),
            "candidate binding did not publish");
        // This fixture completes owner publication on the control pump after
        // Run; World admission resumes at the following Epoch.
        const unsigned initialRuns = candidateInstall == 2 ? 0 : 1;
        if (runs != initialRuns) throw std::runtime_error("candidate initial callback runs=" + std::to_string(runs) +
            " failed=" + std::to_string(installedRun.Value().Failed) + " executed=" + std::to_string(installedRun.Value().Executed));
        if (candidateInstall == 2) Require(run() && runs == 1, "candidate World did not resume after control completion");
        Require(run() && runs == 2, "candidate compiled callback did not repeat");
        Require(run() && runs == 3 && run() && runs == 4, "published candidate callback continuity");
        return;
    }
    std::cerr << "grant-coordinator installed\n";
    const auto generation = modules.GetCodeGeneration(loaded.Value());
    auto reload = runtime.RequestReload(loaded.Value());
    Require(reload && queue(reload.Value()).State == RuntimeChangeState::Queued, "grant coordinator reload not prepared");
    std::cerr << "grant-coordinator reload-queued\n";
    PublicationGrantRevoke action{worlds.Accesses(), native, backing.Value()};
    GrantRevokeAtAdmission = &action;
    scheduler_test::SetPublicationAdmissionHook([]() noexcept {
        auto* action = GrantRevokeAtAdmission;
        if (action && !action->Called) {
            action->Called = true;
            action->Revoked = action->Directory->Revoke(action->Owner, action->Backing).IsSuccess();
        }
    });
    auto attempted = run();
    std::cerr << "grant-coordinator rejection-returned\n";
    scheduler_test::SetPublicationAdmissionHook(nullptr);
    GrantRevokeAtAdmission = nullptr;
    static_cast<void>(attempted);
    const auto rejected = runtime.Poll(reload.Value());
    const auto rejectedBuild = scheduler.QueryBuild(rejected.BuildTicket);
    Require(rejectedBuild.State == ExecutionBuildState::Failed && rejectedBuild.Failure &&
        rejectedBuild.Failure->Code() == "scheduler.access_grant_stale",
        "the real Runtime ticket lost its terminal Scheduler admission failure");
    Require(action.Called && action.Revoked && rejected.State == RuntimeChangeState::Cancelled &&
        !rejected.RetirementBlocked && modules.GetCodeGeneration(loaded.Value()) == generation &&
        worlds.HasModuleBinding(world.Value(), {loaded.Value(), generation}),
        "consumed real owner claim failed to cancel without changing the resident generation");
    Require(runtime.AcknowledgeTerminalHistory(reload.Value()), "rejected grant reload history not terminal");
    // Remove the revoked optional native consumer through its normal Host update.
    // Another real reload with capacity one proves prepared participants and the
    // coordinator retirement slot were returned, not reopened under the old claim.
    auto remove = host.BeginUpdate();
    Require(remove.Remove(command.Value()) && remove.Commit(), "grant consumer removal failed");
    Require(worlds.Accesses()->Release(native, backing.Value()).IsSuccess(), "grant backing release failed");
    storage.reset();
    Require(!oldGrantStorage.expired(), "failed candidate released old active Grant storage");
    auto retry = runtime.RequestReload(loaded.Value());
    std::cerr << "grant-coordinator retry-requested\n";
    Require(retry && queue(retry.Value()).State == RuntimeChangeState::Queued && run(),
        "cancelled admission stranded prepared participants or the sole retirement slot");
    Require(runtime.Query(retry.Value()).State == RuntimeChangeState::Published &&
        modules.GetCodeGeneration(loaded.Value()) != generation, "fresh replacement did not publish after claim cancellation");
    std::cerr << "grant-coordinator complete\n";
}

void TestReloadCommitObservations(const std::filesystem::path& first,
                                  const std::filesystem::path& second) {
    using Mutex = resource_manager_test::CodecPublicationMutex;
    using Phase = resource_manager_test::ReloadPublicationPhase;
    using Busy = resource_manager_test::ReloadBusyMutex;
    for (const auto target : {Mutex::Pipeline, Mutex::Loads, Mutex::Resource}) {
        for (const bool hasOwnedResource : {false, true}) {
            test::ReloadObservations observations;
            std::cerr << "commit-reference case-start mutex=" << static_cast<unsigned>(target)
                      << " owned=" << hasOwnedResource << '\n';
            const auto root = std::filesystem::temp_directory_path() /
                ("tye-commit-observation-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            std::filesystem::create_directories(root);
            const auto binary = root / first.filename();
            std::filesystem::copy_file(first, binary);
            const auto manifest = root / "module.json";
            Write(manifest, RuntimeModuleManifest(first, "test.runtime.fixture",
                "Runtime fixture", "1.0.0", "multi_generation", "[]"));
            auto ledger = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
            Require(ledger.IsSuccess(), "observation budget failed");
            {
                EventLog events;
                ResourceManager resources(events, ledger.Value().get());
                ModuleManager modules(events, ledger.Value().get());
                modules.BindResourceManager(resources);
                WorldManager worlds(events);
                Executor executor;
                Scheduler scheduler(executor, events);
                Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                    scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "observation scheduler registration failed");
                Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(SchedulerEpochBoundaryHandler{
                    &scheduler, [](void*) noexcept {}, [](void*) noexcept {}, {}, [](void*) noexcept { return true; }})),
                    "observation boundary failed");
                RuntimeChangeCoordinator runtime(modules, worlds, scheduler);
                auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
                    .ShadowDirectory = root / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
                    .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                    .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
                    .ManifestPath = manifest});
                Require(loaded.IsSuccess(), "observation module failed to load");
                const auto module = loaded.Value();
                auto world = worlds.CreateWorld("commit-observation", ValidationMode::Safe);
                Require(world.IsSuccess(), "observation world failed");
                const auto queued = [&](RuntimeChangeTicket ticket) {
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                    RuntimeChangeStatus status;
                    do {
                        status = runtime.Poll(ticket);
                        if (status.State == RuntimeChangeState::Queued || status.State == RuntimeChangeState::Failed)
                            return status;
                        std::this_thread::yield();
                    } while (std::chrono::steady_clock::now() < deadline);
                    return status;
                };
                auto installed = runtime.Install(world.Value(), module);
                Require(installed && queued(installed.Value()).State == RuntimeChangeState::Queued,
                    "observation install did not queue");
                std::cerr << "commit-reference install-queued\n";
                const auto observationInstall = scheduler.Run(1, SchedulerEpochPreparationHook{
                    &runtime, [](void* context) noexcept {
                        static_cast<RuntimeChangeCoordinator*>(context)->PrepareControlThread();
                        return true;
                    }});
                if (!observationInstall) {
                    const auto status = runtime.Query(installed.Value());
                    const auto& ticket = status.BuildTicket;
                    const auto build = scheduler.QueryBuild(ticket);
                    std::cerr << "commit-reference step=install-run mutex=" << static_cast<unsigned>(target)
                        << " owned=" << hasOwnedResource << " request=" << installed.Value().RequestGeneration
                        << " runtime-state=" << static_cast<unsigned>(status.State)
                        << " build-request=" << ticket.RequestGeneration << " base-plan=" << ticket.BasePlanGeneration
                        << " base-version=" << ticket.BaseVersion.TopologyRevision << '/'
                        << ticket.BaseVersion.BindingRevision << '/' << ticket.BaseVersion.CodeRevision
                        << " build-state=" << static_cast<unsigned>(build.State) << " candidate-plan=" << build.PlanGeneration
                        << " current-plan=" << scheduler.Snapshot().GraphGeneration
                        << " build-error=" << (build.Failure ? build.Failure->Code() : "none")
                        << " runtime-error=" << (status.Failure ? status.Failure->Code() : "none") << '\n';
                    throw std::runtime_error("observation install failed: " +
                        std::string(observationInstall.GetError().Code()) + ": " + std::string(observationInstall.GetError().Message()));
                }
                runtime.CompletePublicationsAtEpochBoundary();
                runtime.PrepareControlThread();
                std::cerr << "commit-reference install-published\n";
                const auto previous = worlds.ModuleBindingOwner(world.Value(), module);
                std::optional<Handle<ReloadCommitProbe>> owned;
                if (hasOwnedResource) {
                    auto value = resources.Allocate<ReloadCommitProbe>(previous);
                    Require(value.IsSuccess(), "observation old owner resource allocation failed");
                    owned = value.Value(); // Descriptor has zero loaders; ownership still exists.
                }
                const auto baseline = resources.DiagnosticSnapshot();
                const auto graph = scheduler.Snapshot().GraphGeneration;
                std::filesystem::copy_file(second, binary, std::filesystem::copy_options::overwrite_existing);
                auto change = runtime.RequestReload(module);
                Require(change.IsSuccess(), "observation reload admission failed");
                const auto ready = queued(change.Value());
                Require(ready.State == RuntimeChangeState::Queued, "observation reload did not finish preflight");
                std::cerr << "commit-reference reload-queued\n";
                {
                    test::ReloadMutexBarrier barrier(resources, target);
                    Require(barrier.Wait(), "observation actual mutex was not held");
                    struct Preparation {
                        RuntimeChangeCoordinator* Runtime;
                        RuntimeChangeTicket Ticket;
                        ModuleGenerationOwner Owner;
                        test::ReloadMutexBarrier* Barrier;
                        const test::ReloadObservations* Observations;
                    } preparation{&runtime, change.Value(), ready.Owner, &barrier, &observations};
                    std::cerr << "commit-reference no-action-epoch-enter\n";
                    Require(static_cast<bool>(scheduler.Run(1, SchedulerEpochPreparationHook{
                        &preparation, [](void* context) noexcept {
                            auto& value = *static_cast<Preparation*>(context);
                            try {
                                bool committed = false;
                                value.Observations->Visit([&](const auto& record) {
                                    committed = committed || (record.CandidateOwner == value.Owner && record.Phase == Phase::Committed);
                                });
                                if (committed || value.Runtime->Query(value.Ticket).State == RuntimeChangeState::Failed)
                                    value.Barrier->Release();
                                // Release only after Resource commit was observed;
                                // ordinary retirement still uses its original locks.
                                value.Runtime->PrepareControlThread();
                                return true;
                            } catch (...) { return false; }
                        }})), "observation no-action epoch failed");
                    std::cerr << "commit-reference no-action-epoch-return\n";
                    barrier.Release();
                    Require(!barrier.TimedOut(), "observation mutex barrier expired");
                    if (owned) {
                        const auto owner = resources.GetOwner(*owned);
                        Require(owner && owner.Value() == previous,
                            "no-action publication must preserve unrelated ownership before retirement");
                    }
                    runtime.CompletePublicationsAtEpochBoundary();
                }
                runtime.PrepareControlThread();
                std::cerr << "commit-reference cleanup\n";
                const auto published = runtime.Query(change.Value());
                Require(published.State == RuntimeChangeState::Published && !published.Failure && runtime.PendingCount() == 0 &&
                    worlds.ModuleBindingOwner(world.Value(), module) == ready.Owner &&
                    modules.GetPreferredGeneration(module) == ready.Owner &&
                    scheduler.Snapshot().GraphGeneration == graph + 1,
                    "no-action publication did not publish exactly once");
                const auto cleanup = resources.DiagnosticSnapshot();
                Require(cleanup.CleanupTransactions.empty() &&
                    cleanup.CleanupMetadataBudgetBytes == baseline.CleanupMetadataBudgetBytes &&
                    cleanup.CleanupAllocatorBytes == baseline.CleanupAllocatorBytes,
                    "no-action publication did not refund transaction metadata");
                std::size_t preflight = 0, busy = 0, committed = 0;
                observations.Visit([&](const auto& value) {
                    if (value.CandidateOwner != ready.Owner || value.PreviousOwner != previous) return;
                    if (value.Phase == Phase::Preflighted) ++preflight;
                    if (value.Phase == Phase::Busy) ++busy;
                    if (value.Phase != Phase::Committed) return;
                    Require(value.BusyMutex == Busy::None &&
                        value.PreviousOwnedResources == (hasOwnedResource ? 1u : 0u) &&
                        value.HasPreflightCounts && value.TransferCount == 0 && value.CandidateCount == 0 &&
                        value.StagedCount == 0 && value.CodecMappings == 0 && value.CodecVersions == 0,
                        "observation lock/counts differ from controlled empty mutation");
                    ++committed;
                });
                Require(preflight == 1 && busy == 0 && committed == 1 && observations.Complete(),
                    "no-action reference lost preflight/commit identity or repeated publication");
                if (owned) {
                    Require(!resources.IsActiveUntyped(StableTypeIdOf<ReloadCommitProbe>(),
                        {owned->Index, owned->Generation}), "old generation retirement must release its own unrelated resource");
                }
                std::cerr << "commit-reference owner-teardown-enter\n";
            }
            std::cerr << "commit-reference owner-teardown-return\n";
            const auto budget = ledger.Value()->Snapshot();
            Require(budget.Global.ChargedBytes == 0 && budget.Global.ReservedBytes == 0,
                "observation owner teardown left budget charged");
            observations.Print(std::cerr);
        }
    }
}

int Run(
    const std::filesystem::path& projectManagerLibrary,
    const std::filesystem::path& moduleLibrary,
    const std::filesystem::path& replacementLibrary,
    const std::filesystem::path& otherModuleLibrary,
    const std::filesystem::path& isolatedModuleLibrary,
    const std::filesystem::path& isolatedReplacementLibrary,
    const std::filesystem::path& controlModuleLibrary,
    const std::filesystem::path& controlReplacementLibrary) {
    const TestProgress progress;
    progress.Mark("fixture-setup");
    RuntimeChangeAttemptHistory attemptHistory;
    for (std::uint64_t attempt = 1; attempt <= 10; ++attempt) {
        attemptHistory.Record(
            ExecutionBuildTicket{
                attempt * 2,
                attempt,
                ExecutionPlanVersion{1, 1, 1}},
            ExecutionBuildTicket{
                attempt * 2 + 1,
                attempt + 1,
                ExecutionPlanVersion{2, 2, 2}},
            Error{
                "scheduler.publication_closure_stale",
                "Synthetic retained Rebase evidence."});
    }
    RuntimeChangeStatus retainedAttempts;
    attemptHistory.CopyTo(retainedAttempts);
    Require(
        retainedAttempts.RebaseSequence == 10 &&
            retainedAttempts.RebaseAttemptCount ==
                RuntimeChangeStatus::MaximumRetainedAttempts &&
            retainedAttempts.OldestRebaseAttempt == 3 &&
            retainedAttempts.NextRebaseAttempt == 11 &&
            retainedAttempts.DroppedRebaseAttempts == 2 &&
            retainedAttempts.EvidenceIncomplete &&
            retainedAttempts.RebaseAttempts.front().Attempt == 3 &&
            retainedAttempts.RebaseAttempts.back().Attempt == 10,
        "The fixed Rebase-attempt history did not retain its newest bounded window.");
    {
        ScopedRebaseEvidenceFailure rejectedEvidence;
        attemptHistory.Record(
            ExecutionBuildTicket{22, 11, ExecutionPlanVersion{3, 3, 3}},
            ExecutionBuildTicket{23, 12, ExecutionPlanVersion{4, 4, 4}},
            Error{
                "scheduler.publication_closure_stale",
                "Synthetic rejected Rebase evidence."},
            runtime_control_test::RejectRebaseEvidenceStorage());
    }
    RuntimeChangeStatus rejectedAttempt;
    attemptHistory.CopyTo(rejectedAttempt);
    Require(
        rejectedAttempt.RebaseSequence == 11 &&
            rejectedAttempt.RebaseAttemptCount ==
                RuntimeChangeStatus::MaximumRetainedAttempts &&
            rejectedAttempt.OldestRebaseAttempt == 3 &&
            rejectedAttempt.NextRebaseAttempt == 12 &&
            rejectedAttempt.DroppedRebaseAttempts == 3 &&
            rejectedAttempt.EvidenceIncomplete,
        "A rejected Rebase evidence write was not represented as an explicit bounded-history gap.");

    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
                      ("tye-runtime-control-test-" + serial);
    const auto project = root / "Project";
    std::filesystem::create_directories(project / "Assets");
    std::filesystem::create_directories(project / "Engine");
    const auto managerBinary = root / projectManagerLibrary.filename();
    const auto moduleBinary = project / moduleLibrary.filename();
    const auto otherModuleBinary = project / otherModuleLibrary.filename();
    const auto isolatedModuleBinary =
        project / isolatedModuleLibrary.filename();
    const auto controlModuleBinary =
        project / controlModuleLibrary.filename();
    std::filesystem::copy_file(projectManagerLibrary, managerBinary);
    std::filesystem::copy_file(moduleLibrary, moduleBinary);
    std::filesystem::copy_file(otherModuleLibrary, otherModuleBinary);
    std::filesystem::copy_file(isolatedModuleLibrary, isolatedModuleBinary);
    std::filesystem::copy_file(controlModuleLibrary, controlModuleBinary);

    Write(
        root / "project-manager.module.json",
        RuntimeModuleManifest(
            projectManagerLibrary,
            "tye.project.default",
            "Default ProjectManager",
            "2.0.0",
            "single_generation_only",
            "[]"));
    Write(
        project / "module.json",
        RuntimeModuleManifest(
            moduleLibrary,
            "test.runtime.fixture",
            "Runtime fixture",
            "1.0.0",
            "multi_generation",
            "[]"));
    Write(
        project / "other.module.json",
        RuntimeModuleManifest(
            otherModuleLibrary,
            "test.runtime.fixture.other",
            "Runtime fixture",
            "1.0.0",
            "multi_generation",
            "[]"));
    Write(
        project / "isolated.module.json",
        RuntimeModuleManifest(
            isolatedModuleLibrary,
            "test.runtime.fixture.isolated",
            "Runtime fixture",
            "1.0.0",
            "multi_generation",
            "[]"));
    abi::RuntimeContractSummary controlContracts{};
    controlContracts.ExportedControlCount = 1;
    controlContracts.ExportedControlHash = 0x843497141b610d2dull;
    Write(
        project / "control.module.json",
        RuntimeModuleManifest(
            controlModuleLibrary,
            "test.runtime.fixture.control",
            "Runtime fixture",
            "1.0.0",
            "multi_generation",
            "[{\"kind\":\"exported_control\",\"count\":1,"
            "\"hash\":\"843497141b610d2d\"}]",
            controlContracts));
    Write(project / ".tye/project.json", R"({
  "schemaVersion":1,"id":"test.runtime_control","name":"Runtime Control Test",
  "defaultLaunchProfile":"launch_profiles/default.json"
})");
    Write(project / "launch_profiles/default.json", R"({
  "schemaVersion":3,"id":"default",
  "resources":{"assetRoot":"Assets","updates":{"watch":true,
    "pollMilliseconds":50,"maxPendingMiB":16,
    "maxPendingMiBPerSource":8,"maxConcurrentPrepares":2,
    "dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},
  "modules":[
    {"manifest":"module.json","watch":true},
    {"manifest":"other.module.json","watch":false},
    {"manifest":"isolated.module.json","watch":false},
    {"manifest":"control.module.json","watch":false}
  ],
  "staticInstall":[],
  "worlds":[
    {"key":"main","name":"Main","validation":"safe","startActive":true,"install":[]},
    {"key":"preview","name":"Preview","validation":"safe","startActive":true,"install":[]},
    {"key":"dormant","name":"Dormant","validation":"safe","install":["test.runtime.fixture.other"]}
  ]
})");
    Write(root / "runtime.json", R"({
  "schemaVersion":4,
  "projectManager":{"manifest":"project-manager.module.json","projectRoot":"Project","restartOnChange":false},
  "scheduler":{"ambiguousAccessPolicy":"reject"},
  "runtimeChanges":{"pollMilliseconds":50,"maxPendingChanges":8,
    "maxConcurrentBuilds":2,"maxStateMiB":16,"maxStateMiBPerChange":8}
})");

    auto configuration =
        service::LoadRuntimeConfiguration(root / "runtime.json");
    Require(static_cast<bool>(configuration), "Could not load runtime schema 4.");

    progress.Mark("host-startup");
    EventLog events;
    auto budgetResult = BudgetLedger::Create(configuration.Value().Budget);
    Require(budgetResult.IsSuccess(), "Could not create the runtime budget ledger.");
    auto budget = std::move(budgetResult).Value();
    ResourceManager resources(events, budget.get());
    WorldManager worlds(events);
    ModuleManager modules(events, budget.get());
    modules.BindResourceManager(resources);
    Executor executor;
    SchedulerConfig schedulingLimits;
    schedulingLimits.MaxConcurrentBuilds = 1;
    schedulingLimits.MaxQueuedBuilds = 1;
    Scheduler scheduler(executor, events, schedulingLimits);
    ScopedEpochBoundaryCallbackProbe boundaryCallbackProbe;
    service::ProjectSession projectSession;
    auto projectOpened = projectSession.Open(
        service::ProjectSessionOpenRequest{
            configuration.Value().ProjectManager.Manifest,
            configuration.Value().ProjectManager.ProjectRoot,
            configuration.Value().ProjectManager.LaunchProfile,
            configuration.Value().Source,
            std::chrono::milliseconds(1),
        },
        modules);
    if (!projectOpened) {
        throw std::runtime_error(
            "Could not open the project session: " +
            std::string(projectOpened.GetError().Code()) + ": " +
            std::string(projectOpened.GetError().Message()));
    }
    Require(modules.IsLoaded(projectSession.Module()),
            "ProjectManager was unloaded after opening its project session.");
    RuntimeControlConfig controlConfig;
    controlConfig.PollMilliseconds = 50;
    controlConfig.MaxPendingChanges = 8;
    controlConfig.MaxConcurrentBuilds = 2;
    controlConfig.MaxQueuedRequests = 64;
    controlConfig.MaxRequestsPerEpoch = 1;
    controlConfig.RequestAgingEpochs = 2;
    controlConfig.MaxAutomaticRetries = 2;
    controlConfig.MaxStateBytes = 16u * 1024u * 1024u;
    controlConfig.MaxStateBytesPerChange = 8u * 1024u * 1024u;
    RuntimeControl runtime(
        resources,
        modules,
        worlds,
        scheduler,
        events,
        controlConfig,
        budget.get());
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
            "Could not register runtime Scheduler integration.");
    Require(static_cast<bool>(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities())),
            "Could not publish the ModuleManager Capability context to World Commands.");
    auto startup = ObserveRuntimeAction("Run.Start", [&] { return runtime.Start(projectSession.Current().Assembly); });
    if (!startup) {
        throw std::runtime_error(
            "RuntimeControl startup failed: " +
            std::string(startup.GetError().Code()) + ": " +
            std::string(startup.GetError().Message()));
    }
    const auto repeatedStart = runtime.Start(
        projectSession.Current().Assembly);
    Require(
        !repeatedStart &&
            repeatedStart.GetError().Code() == "runtime.start_not_allowed" &&
            runtime.Snapshot().State == RuntimeControlState::Running,
            "RuntimeControl did not enforce its one-shot Start lifecycle.");
    Require(
        runtime.EvaluateAssemblyCandidate(
            projectSession.Current().Assembly) &&
            runtime.EvaluateAssemblyCandidate(
                projectSession.Current().Assembly).Value() ==
                RuntimeAssemblyAction::Unchanged,
        "RuntimeControl did not recognize its active Assembly.");
    auto reorderedAssembly = projectSession.Current().Assembly;
    std::reverse(
        reorderedAssembly.Modules.begin(), reorderedAssembly.Modules.end());
    std::reverse(
        reorderedAssembly.Worlds.begin(), reorderedAssembly.Worlds.end());
    auto reorderedAction =
        runtime.EvaluateAssemblyCandidate(reorderedAssembly);
    Require(
        reorderedAction &&
            reorderedAction.Value() == RuntimeAssemblyAction::Unchanged,
        "RuntimeControl treated unordered Assembly collections as a change.");
    auto changedAssembly = projectSession.Current().Assembly;
    auto selectedAssembly = changedAssembly;
    selectedAssembly.Resources->Representations.push_back(
        {MakeTypeId("test.project.mesh"), MakeTypeId("test.project.native"),
         MakeTypeId("test.project.recipe"), "test.catalog", "test.provider", 1});
    const auto selectionAction = runtime.EvaluateAssemblyCandidate(selectedAssembly);
    Require(selectionAction && selectionAction.Value() == RuntimeAssemblyAction::RestartRequired,
            "Resource representation selection did not enter assembly restart comparison.");
    changedAssembly.Worlds.front().Name = "Changed Main";
    auto changedAction = runtime.EvaluateAssemblyCandidate(changedAssembly);
    Require(changedAction &&
                changedAction.Value() == RuntimeAssemblyAction::RestartRequired,
            "RuntimeControl accepted a changed Assembly without restart.");
    const auto module = startup.Value().ModulesById.at("test.runtime.fixture");
    const auto otherModule =
        startup.Value().ModulesById.at("test.runtime.fixture.other");
    const auto isolatedModule =
        startup.Value().ModulesById.at("test.runtime.fixture.isolated");
    const auto controlModule =
        startup.Value().ModulesById.at("test.runtime.fixture.control");
    const auto main = startup.Value().WorldsByKey.at("main");
    const auto preview = startup.Value().WorldsByKey.at("preview");
    Require(runtime.FindWorldByKey("main")==main && runtime.FindWorldByKey("preview")==preview &&
                !runtime.FindWorldByKey("missing").IsValid() && !runtime.FindWorldByKey("dormant").IsValid(),
            "Read-only World lookup must use existing mappings without creating or activating Worlds.");
    Require(worlds.GetWorldSystemHost(main) && std::string_view(worlds.GetWorldSystemHost(main)->BindingKey().Key)=="main" &&
        worlds.GetWorldSystemHost(main)->BindingKey().World==main,"Cold startup must publish the exact immutable World author key before module binding.");
    const auto runtimeBudgetIndex =
        BudgetSubsystemIndex(BudgetSubsystem::Runtime);
    const auto budgetBeforeRejection =
        budget->Snapshot().Subsystems[runtimeBudgetIndex].ChargedBytes;
    budget_ledger_test::SetAdmissionHook(&RejectRuntimeBudget);
    const auto rejectedDirect = runtime.SetValidationMode(
        main, ValidationMode::Debug);
    std::optional<Result<RuntimeChangeTicket>> rejectedProvisional;
    std::thread rejectedWorker([&] {
        rejectedProvisional.emplace(runtime.SetValidationMode(
            preview, ValidationMode::Debug));
    });
    rejectedWorker.join();
    budget_ledger_test::SetAdmissionHook(nullptr);
    Require(
        !rejectedDirect &&
            rejectedDirect.GetError().Code() ==
                "budget.admission_injected_failure" &&
            rejectedProvisional.has_value() && !*rejectedProvisional &&
            rejectedProvisional->GetError().Code() ==
                "budget.admission_injected_failure" &&
            runtime.Snapshot().PendingChanges == 0 &&
            worlds.Get(main)->Validation == ValidationMode::Safe &&
            worlds.Get(preview)->Validation == ValidationMode::Safe &&
            budget->Snapshot().Subsystems[runtimeBudgetIndex].ChargedBytes ==
                budgetBeforeRejection,
        "Runtime budget rejection must precede accepted history and preserve World state for direct and provisional Tickets.");

    RuntimeAdvanceReport wrongThreadPreparation;
    RuntimeBoundaryReport wrongThreadBoundary;
    RuntimeControlSnapshot wrongThreadSnapshot;
    std::thread wrongThreadWorker([&] {
        wrongThreadPreparation = runtime.PrepareForEpoch();
        wrongThreadBoundary = runtime.CommitReadyAtEpochBoundary();
        wrongThreadSnapshot = runtime.Snapshot();
    });
    wrongThreadWorker.join();
    Require(
        wrongThreadPreparation.ErrorCode ==
                MakeTypeId("runtime.wrong_control_thread") &&
            !wrongThreadBoundary.Ready &&
            wrongThreadBoundary.ErrorCode ==
                MakeTypeId("runtime.wrong_control_thread") &&
            wrongThreadSnapshot.OwnerThreadBound,
        "Runtime epoch preparation or boundary commit accepted the wrong control thread.");

    Boundary boundary{&runtime, &worlds};
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(SchedulerEpochBoundaryHandler{
                &boundary,
                [](void* context) noexcept {
                    static_cast<Boundary*>(context)->BeforeExecutionSwap();
                },
                [](void* context) noexcept {
                    static_cast<Boundary*>(context)->AfterExecutionSwap();
                },
                {},
                [](void*) noexcept { return true; },
            })),
            "Could not register RuntimeControl EpochBoundary.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
            "Initial runtime graph did not execute.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not publish the initial host diagnostic snapshot.");
    const auto initialDiagnostic = runtime.ReadDiagnosticSnapshot();
    Require(initialDiagnostic != nullptr,
            "The initial host diagnostic snapshot is unavailable.");
    Require(
        initialDiagnostic->SchemaVersion ==
                HostDiagnosticSnapshot::CurrentSchemaVersion &&
            initialDiagnostic->Complete,
        "The initial host diagnostic snapshot is incomplete.");
    Require(
        initialDiagnostic->Scheduler.Complete &&
            !initialDiagnostic->Scheduler.SystemHosts.Nodes.empty(),
        "The initial host diagnostic snapshot omitted SystemHost topology.");
    Require(
        std::any_of(
            initialDiagnostic->Scheduler.Plans.begin(),
            initialDiagnostic->Scheduler.Plans.end(),
            [](const auto& plan) {
                return plan.State == DiagnosticGraphState::Active;
            }),
        "The initial host diagnostic snapshot omitted the active graph.");
    Require(initialDiagnostic->Worlds.Worlds.size() == 2,
            "The initial host diagnostic snapshot omitted a World.");
    for(const auto& world:initialDiagnostic->Worlds.Worlds) {
        Require(world.ControlInstances.size()==world.Controls.size(),"World diagnostic omitted a live Control instance.");
        for(const auto& control:world.ControlInstances) {
            Require(std::find(world.Controls.begin(),world.Controls.end(),control.Type)!=world.Controls.end(),
                "World Control projection disagrees with the authoritative local map.");
        }
    }
    Require(!startup.Value().WorldsByKey.at("dormant").IsValid(),
            "A default-inactive project World acquired a startup instance.");
    Require(initialDiagnostic->Modules.Modules.size() >= 3,
            "The initial host diagnostic snapshot omitted a Module.");
    Require(initialDiagnostic->Budget.has_value(),
            "The initial host diagnostic snapshot omitted the Budget ledger.");
    const auto initialJson =
        FormatHostDiagnosticSnapshotJson(*initialDiagnostic);
    Require(
        initialJson && initialJson.Value().starts_with("{\"schemaVersion\":1,") &&
            initialJson.Value().find("\"systemHosts\":[") !=
                std::string::npos &&
            initialJson.Value().find("\"plans\":[") != std::string::npos &&
            initialJson.Value().find("\"worlds\":{") != std::string::npos &&
            initialJson.Value().find("\"tickets\":[") != std::string::npos &&
            initialJson.Value().find("\"processCleanup\":{") != std::string::npos &&
            initialJson.Value().find("\"hostCleanup\":{") != std::string::npos &&
            initialJson.Value().find("\"reloadBudgetAvailable\":true") != std::string::npos &&
            initialJson.Value().find("\"allocatorRequestedBytes\":") != std::string::npos &&
            initialJson.Value().find("\"processOverheadUnknown\":true") != std::string::npos &&
            initialJson.Value().find("0x") == std::string::npos &&
            initialJson.Value().find("\"address\"") == std::string::npos,
        "The host diagnostic JSON contract is incomplete or unstable.");
    const auto firstReader = runtime.ReadDiagnosticChanges(1, 8);
    const auto secondReader = runtime.ReadDiagnosticChanges(1, 8);
    Require(
        firstReader.Current == initialDiagnostic &&
            secondReader.Current == initialDiagnostic &&
            firstReader.Changes.OldestRevision ==
                secondReader.Changes.OldestRevision &&
            firstReader.Changes.ContinuationRevision ==
                secondReader.Changes.ContinuationRevision &&
            firstReader.Changes.Events.size() ==
                secondReader.Changes.Events.size(),
        "Two host diagnostic readers consumed or changed each other's event cursor.");
    const auto futureReader = runtime.ReadDiagnosticChanges(
        std::numeric_limits<std::uint64_t>::max(), 1);
    Require(
        futureReader.Changes.RevisionGap &&
            futureReader.RequiresFullSnapshot &&
            futureReader.Current == initialDiagnostic,
        "A future diagnostic cursor did not require a full snapshot refresh.");
    const auto snapshotFailuresBefore =
        events.Count("diagnostic.host_snapshot_capture_failed");
    const auto diagnosticBudgetIndex =
        BudgetSubsystemIndex(BudgetSubsystem::Diagnostic);
    const auto diagnosticChargeBeforeSecondSnapshot =
        budget->Snapshot()
            .Subsystems[diagnosticBudgetIndex]
            .ChargedBytes;
    budget_ledger_test::SetAdmissionHook(&RejectDiagnosticBudget);
    const auto rejectedCaptureMode = runtime.SetDiagnosticCaptureMode(
        HostDiagnosticCaptureMode::Essential);
    const auto repeatedRejectedCaptureMode = runtime.SetDiagnosticCaptureMode(
        HostDiagnosticCaptureMode::Essential);
    budget_ledger_test::SetAdmissionHook(nullptr);
    Require(
        !rejectedCaptureMode && !repeatedRejectedCaptureMode &&
            rejectedCaptureMode.GetError().Code() ==
                "diagnostic.snapshot_capture_failed" &&
            runtime.ReadDiagnosticSnapshot() == initialDiagnostic &&
            events.Count("diagnostic.host_snapshot_capture_failed") ==
                snapshotFailuresBefore + 1,
        "Diagnostic admission rejection replaced the last complete snapshot or lost its critical evidence.");
    Require(static_cast<bool>(runtime.SetDiagnosticCaptureMode(
                HostDiagnosticCaptureMode::Essential)),
            "Could not disable high-cost host diagnostic detail.");
    const auto essentialDiagnostic = runtime.ReadDiagnosticSnapshot();
    Require(
        essentialDiagnostic != nullptr &&
            essentialDiagnostic->Revision > initialDiagnostic->Revision &&
            essentialDiagnostic->FailedCaptures == 2 &&
            essentialDiagnostic->Availability.Commands ==
                HostDiagnosticAvailability::Disabled &&
            essentialDiagnostic->Runtime.State == RuntimeControlState::Running &&
            essentialDiagnostic->Budget.has_value() &&
            std::all_of(
                essentialDiagnostic->Scheduler.Plans.begin(),
                essentialDiagnostic->Scheduler.Plans.end(),
                [](const auto& plan) {
                    return std::all_of(
                        plan.Units.begin(), plan.Units.end(),
                        [](const auto& unit) {
                            return unit.Commands.empty();
                        });
                }) &&
            budget->Snapshot()
                    .Subsystems[diagnosticBudgetIndex]
                    .ChargedBytes > diagnosticChargeBeforeSecondSnapshot,
        "Essential diagnostic capture disabled a safety-critical summary or retained command detail.");
    Require(static_cast<bool>(runtime.SetDiagnosticCaptureMode(
                HostDiagnosticCaptureMode::Detailed)),
            "Could not restore detailed host diagnostic capture.");

    scheduler_test::SaturateNextBuildAdmission();
    const auto validationBaseline = scheduler.Snapshot().GraphGeneration;
    progress.Mark("world-lifecycle-validation");
    auto releaseValidation = runtime.SetValidationMode(
        main, ValidationMode::Release);
    auto previewValidation = runtime.SetValidationMode(
        preview, ValidationMode::Debug);
    Require(releaseValidation &&
                previewValidation &&
                releaseValidation.Value().World == main &&
                !releaseValidation.Value().Module.IsValid() &&
                worlds.GetValidationMode(main) == ValidationMode::Safe &&
                scheduler.Snapshot().GraphGeneration == validationBaseline,
            "Validation request escaped before its graph publication.");
    const auto releaseStatus = WaitFor(
        runtime, scheduler, releaseValidation.Value());
    Require(releaseStatus.State == RuntimeChangeState::Published &&
                worlds.GetValidationMode(main) == ValidationMode::Release &&
                scheduler.Snapshot().GraphGeneration > validationBaseline,
            "Release validation and its graph did not publish atomically.");
    const auto previewStatus = WaitFor(
        runtime, scheduler, previewValidation.Value());
    Require(scheduler.Snapshot().PeakActiveBuilds <= 1 && scheduler.Snapshot().PeakPendingBuilds <= 1,
            "Coordinator bypassed Scheduler-owned build bounds.");
    Require(previewStatus.State == RuntimeChangeState::Published &&
                worlds.GetValidationMode(preview) == ValidationMode::Debug,
            "A concurrent validation candidate did not rebase and publish.");

    RuntimeChangeTicket cancelledValidation;
    bool validationRequested = false;
    bool validationCancelled = false;
    const auto cancelledGraph = scheduler.Snapshot().GraphGeneration;
    std::thread validationCancellation([&] {
        auto requested = runtime.SetValidationMode(
            main, ValidationMode::Debug);
        validationRequested = static_cast<bool>(requested);
        if (!requested) return;
        cancelledValidation = requested.Value();
        validationCancelled = static_cast<bool>(
            runtime.Cancel(cancelledValidation));
    });
    validationCancellation.join();
    Require(validationRequested && validationCancelled &&
                runtime.Query(cancelledValidation).State ==
                    RuntimeChangeState::Cancelled &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                worlds.GetValidationMode(main) == ValidationMode::Release &&
                scheduler.Snapshot().GraphGeneration == cancelledGraph,
            "A cancelled validation ticket changed the World or active graph.");

    auto debugValidation = runtime.SetValidationMode(
        main, ValidationMode::Debug);
    Require(debugValidation &&
                WaitFor(runtime, scheduler, debugValidation.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.GetValidationMode(main) == ValidationMode::Debug,
            "Debug validation did not publish through RuntimeControl.");
    const auto invalidValidation = runtime.SetValidationMode(
        main, static_cast<ValidationMode>(255));
    Require(!invalidValidation &&
                invalidValidation.GetError().Code() ==
                    "world.validation_mode_invalid" &&
                worlds.GetValidationMode(main) == ValidationMode::Debug,
            "An invalid validation mode changed active World state.");

    const auto activePlanContains = [&](PlanUnitId id) {
        const auto active = scheduler.SnapshotActivePlanUnits();
        return active && std::any_of(
                             active.Value().begin(),
                             active.Value().end(),
                             [&](const auto& unit) {
                                 return unit != nullptr && unit->Id() == id;
                             });
    };
    const auto publishNewWorld = [&](std::string name) {
        auto created = worlds.CreateWorld(
            std::move(name),
            ValidationMode::Safe,
            WorldModuleMode::Manual);
        Require(static_cast<bool>(created),
                "Could not create a World destroy fixture.");
        auto published = runtime.SetValidationMode(
            created.Value(), ValidationMode::Debug);
        Require(published &&
                    WaitFor(runtime, scheduler, published.Value()).State ==
                        RuntimeChangeState::Published &&
                    RunEpoch(runtime, scheduler),
                "Could not publish a World destroy fixture.");
        return created.Value();
    };
    const auto pauseAtBoundary = [&](WorldHandle world) {
        const auto paused = worlds.RequestPause(
            world,
            "test.world_destroy_pause",
            "Pause a World before its destroy transaction.");
        if (!paused) return false;
        const auto boundaryRun = RunEpoch(runtime, scheduler);
        worlds.FinalizePauses();
        const auto* record = worlds.Get(world);
        return boundaryRun && record != nullptr &&
               record->State == WorldState::Paused;
    };

    Require(!runtime.StageWorld("not-in-project") &&
                !startup.Value().WorldsByKey.at("dormant").IsValid(),
            "RuntimeControl staged a World absent from the project plan.");
    auto dormant = runtime.StageWorld("dormant");
    Require(dormant && worlds.Get(dormant.Value()) != nullptr &&
                worlds.Get(dormant.Value())->State == WorldState::Paused &&
                !activePlanContains(worlds.PlanUnitOf(dormant.Value())) &&
                !runtime.StageWorld("dormant"),
            "Dormant World staging entered the graph or allowed a duplicate key.");
    Require(std::string_view(worlds.GetWorldSystemHost(dormant.Value())->BindingKey().Key)=="dormant" &&
        worlds.GetWorldSystemHost(dormant.Value())->BindingKey().World==dormant.Value(),"Lazy staging must use the same exact World author key contract.");
    const auto dormantScope = worlds.ScopeOf(dormant.Value());
    const auto scopeProvider = worlds.ScopeProvider();
    auto ordinaryResume = worlds.Resume(dormant.Value());
    const bool ordinaryResumeRejected = !ordinaryResume &&
        ordinaryResume.GetError().Code() == "world.activation_required" &&
        worlds.Get(dormant.Value())->ActivationStaged &&
        worlds.Get(dormant.Value())->State == WorldState::Paused;
    // Restore the valid fixture even when testing the old implementation that
    // incorrectly accepts Resume, so failure still permits normal teardown.
    if (ordinaryResume) {
        Require(worlds.RequestPause(dormant.Value(), "test.dormant_resume", "Restore dormant fixture.").IsSuccess(),
                "Could not restore the dormant Resume regression fixture.");
        worlds.FinalizePauses();
    }
    const std::array dormantTargets{dormant.Value()};
    worlds.ResumeChangeScopesAtEpochBoundary(dormantTargets);
    const bool boundaryResumeRejected =
        worlds.Get(dormant.Value())->ActivationStaged &&
        worlds.Get(dormant.Value())->State == WorldState::Paused &&
        !worlds.IsRunnable(dormant.Value()) &&
        scopeProvider.Query(scopeProvider.Context, dormantScope) == SchedulerScopeState::Suspended &&
        !activePlanContains(worlds.PlanUnitOf(dormant.Value()));
    if (!boundaryResumeRejected) {
        Require(worlds.RequestPause(dormant.Value(), "test.dormant_resume", "Restore dormant fixture.").IsSuccess(),
                "Could not restore the dormant boundary Resume regression fixture.");
        worlds.FinalizePauses();
    }
    if (!ordinaryResumeRejected || !boundaryResumeRejected) {
        std::cerr << "Dormant resume guards: ordinary=" << ordinaryResumeRejected
                  << " boundary=" << boundaryResumeRejected << '\n';
    }
    Require(ordinaryResumeRejected && boundaryResumeRejected,
            "Ordinary or boundary Resume bypassed explicit dormant World activation.");
    auto incomplete = runtime.ActivateWorld(dormant.Value());
    Require(incomplete &&
                WaitFor(runtime, scheduler, incomplete.Value()).State ==
                    RuntimeChangeState::Failed &&
                !activePlanContains(worlds.PlanUnitOf(dormant.Value())),
            "An incomplete dormant World installation entered the active graph.");
    auto installDormant = runtime.Install(dormant.Value(), otherModule);
    Require(installDormant &&
                WaitFor(runtime, scheduler, installDormant.Value()).State ==
                    RuntimeChangeState::Published &&
                !activePlanContains(worlds.PlanUnitOf(dormant.Value())),
            "Dormant World module installation published executable World work.");
    auto cancelledActivation = runtime.ActivateWorld(dormant.Value());
    Require(cancelledActivation &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                runtime.Cancel(cancelledActivation.Value()) &&
                runtime.Query(cancelledActivation.Value()).State ==
                    RuntimeChangeState::Cancelled &&
                worlds.Get(dormant.Value())->ActivationStaged &&
                !activePlanContains(worlds.PlanUnitOf(dormant.Value())),
            "Cancelled World activation changed the resident graph or staged state.");
    auto activateDormant = runtime.ActivateWorld(dormant.Value());
    const auto activateDormantStatus = activateDormant
        ? WaitFor(runtime, scheduler, activateDormant.Value())
        : RuntimeChangeStatus{};
    if (activateDormantStatus.State != RuntimeChangeState::Published) {
        std::cerr << "dormant activation failure: "
                  << (activateDormant
                          ? (activateDormantStatus.Failure.has_value()
                                 ? std::string(activateDormantStatus.Failure->Code()) + ": " +
                                       std::string(activateDormantStatus.Failure->Message())
                                 : "no failure detail")
                          : std::string(activateDormant.GetError().Code()) + ": " +
                                std::string(activateDormant.GetError().Message()))
                  << '\n';
    }
    Require(activateDormant &&
                activateDormantStatus.State == RuntimeChangeState::Published &&
                worlds.IsRunnable(dormant.Value()) &&
                activePlanContains(worlds.PlanUnitOf(dormant.Value())),
            "A fully installed dormant World did not publish and run.");
    Require(!runtime.StageWorldInstance("not-in-project") && !runtime.StageWorldInstance(""),
            "Transient execution accepted a World outside the active author plan.");
    auto playInstance=runtime.StageWorldInstance("dormant");
    Require(playInstance && playInstance.Value()!=dormant.Value() &&
                runtime.FindWorldByKey("dormant")==dormant.Value() && !worlds.IsRunnable(playInstance.Value()) &&
                std::string_view(worlds.GetWorldSystemHost(playInstance.Value())->BindingKey().Key)=="dormant" &&
                worlds.GetWorldSystemHost(playInstance.Value())->BindingKey().World==playInstance.Value() &&
                worlds.GetWorldSystemHost(playInstance.Value())->InstanceContext().World==playInstance.Value() &&
                worlds.GetWorldSystemHost(playInstance.Value())->InstanceContext().AuthorWorld==dormant.Value() &&
                worlds.GetWorldSystemHost(playInstance.Value())->InstanceContext().Transient==1 &&
                !worlds.GetWorldSystemHost(dormant.Value())->InstanceContext().Transient,
            "Transient World staging replaced the author route or reused its live identity.");
    auto prematurePlay=runtime.ActivateWorld(playInstance.Value());
    const auto prematurePlayStatus=prematurePlay?WaitFor(runtime,scheduler,prematurePlay.Value()):RuntimeChangeStatus{};
    Require(prematurePlay && prematurePlayStatus.State==RuntimeChangeState::Failed && prematurePlayStatus.Failure &&
                prematurePlayStatus.Failure->Code()=="runtime.world_install_incomplete" && worlds.IsRunnable(dormant.Value()),
            "Transient activation installed missing services or changed its author World.");
    auto playInstall=runtime.Install(playInstance.Value(),otherModule);
    Require(playInstall && WaitFor(runtime,scheduler,playInstall.Value()).State==RuntimeChangeState::Published,
            "Transient World did not install its original declared module.");
    auto playActivate=runtime.ActivateWorld(playInstance.Value());
    Require(playActivate && WaitFor(runtime,scheduler,playActivate.Value()).State==RuntimeChangeState::Published &&
                RunEpoch(runtime,scheduler) && worlds.IsRunnable(playInstance.Value()) && worlds.IsRunnable(dormant.Value()) &&
                activePlanContains(worlds.PlanUnitOf(playInstance.Value())) && activePlanContains(worlds.PlanUnitOf(dormant.Value())) &&
                runtime.FindWorldByKey("dormant")==dormant.Value(),
            "Transient execution did not run alongside its unchanged author World.");
    Require(pauseAtBoundary(playInstance.Value()),"pause independent play World before retirement");
    auto playDestroy=runtime.DestroyWorld(playInstance.Value());
    Require(playDestroy && WaitFor(runtime,scheduler,playDestroy.Value()).State==RuntimeChangeState::Published &&
                !worlds.Get(playInstance.Value()) && worlds.IsRunnable(dormant.Value()) && runtime.FindWorldByKey("dormant")==dormant.Value(),
            "Transient World retirement destroyed or replaced its original author route.");
    auto duplicateActivation = runtime.ActivateWorld(dormant.Value());
    Require(duplicateActivation &&
                WaitFor(runtime, scheduler, duplicateActivation.Value()).State ==
                    RuntimeChangeState::Failed &&
                pauseAtBoundary(dormant.Value()),
            "Duplicate activation succeeded or the active World could not pause.");
    auto closeDormant = runtime.DestroyWorld(dormant.Value());
    Require(closeDormant &&
                WaitFor(runtime, scheduler, closeDormant.Value()).State ==
                    RuntimeChangeState::Published &&
                !activePlanContains(worlds.PlanUnitOf(dormant.Value())),
            "Closing an activated World left its plan unit published.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "Closed World retirement did not finish before reopening.");
    auto reopened = runtime.StageWorld("dormant");
    Require(reopened && reopened.Value() != dormant.Value() &&
                worlds.Get(reopened.Value()) != nullptr &&
                !activePlanContains(worlds.PlanUnitOf(reopened.Value())),
            "Reopening did not allocate a new dormant World identity.");
    auto reinstall = runtime.Install(reopened.Value(), otherModule);
    Require(reinstall &&
                WaitFor(runtime, scheduler, reinstall.Value()).State ==
                    RuntimeChangeState::Published,
            "Reopened World installation failed.");
    auto reactivate = runtime.ActivateWorld(reopened.Value());
    Require(reactivate &&
                WaitFor(runtime, scheduler, reactivate.Value()).State ==
                    RuntimeChangeState::Published &&
                activePlanContains(worlds.PlanUnitOf(reopened.Value())) &&
                pauseAtBoundary(reopened.Value()),
            "Reopened World did not publish a runnable graph.");
    auto closeReopened = runtime.DestroyWorld(reopened.Value());
    Require(closeReopened &&
                WaitFor(runtime, scheduler, closeReopened.Value()).State ==
                    RuntimeChangeState::Published &&
                runtime.PrepareForEpoch().ErrorCode == 0,
            "Reopened World could not close cleanly.");

    const auto destroyedWorld = publishNewWorld("Destroy.Published");
    const auto destroyedUnit = worlds.PlanUnitOf(destroyedWorld);
    Require(activePlanContains(destroyedUnit) &&
                pauseAtBoundary(destroyedWorld),
            "The published destroy fixture did not reach Paused.");
    const auto destroyedEventBefore = events.Count("world.destroyed");
    auto destroyTicket = runtime.DestroyWorld(destroyedWorld);
    Require(destroyTicket && destroyTicket.Value().World == destroyedWorld &&
                worlds.Get(destroyedWorld) != nullptr,
            "World destroy did not return a provisional public Ticket.");
    const auto destroyPrepared = runtime.PrepareForEpoch();
    const auto* destroyingRecord = worlds.Get(destroyedWorld);
    Require(destroyPrepared.ErrorCode == 0 && destroyingRecord != nullptr &&
                destroyingRecord->State == WorldState::Destroying &&
                activePlanContains(destroyedUnit) &&
                events.Count("world.destroyed") == destroyedEventBefore,
            "Destroy preparation changed the active graph or retired the World before publication.");
    const auto destroyStatus =
        WaitFor(runtime, scheduler, destroyTicket.Value());
    Require(destroyStatus.State == RuntimeChangeState::Published &&
                worlds.Get(destroyedWorld) == nullptr &&
                !activePlanContains(destroyedUnit) &&
                events.Count("world.destroyed") == destroyedEventBefore,
            "World destroy did not atomically publish a graph without its World.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                events.Count("world.destroyed") ==
                    destroyedEventBefore + 1,
            "World physical retirement did not remain outside EpochBoundary.");
    const auto destroyEvidence = events.Reader().Snapshot();
    const auto destroyAccepted = TicketEventRevision(
        destroyEvidence,
        destroyTicket.Value(),
        "runtime.change_accepted");
    const auto destroyTerminal = TicketEventRevision(
        destroyEvidence,
        destroyTicket.Value(),
        "runtime.change_published");
    Require(destroyAccepted != 0 && destroyAccepted < destroyTerminal &&
                CountTicketEvents(
                    destroyEvidence,
                    destroyTicket.Value(),
                    "runtime.change_accepted") == 1 &&
                CountTicketEvents(
                    destroyEvidence,
                    destroyTicket.Value(),
                    "runtime.change_published") == 1,
            "World destroy Ticket diagnostics were missing, duplicated, or out of order.");

    const auto cancelledWorld = publishNewWorld("Destroy.Cancelled");
    const auto cancelledUnit = worlds.PlanUnitOf(cancelledWorld);
    Require(pauseAtBoundary(cancelledWorld),
            "The cancelled destroy fixture did not reach Paused.");
    auto cancelledDestroy = runtime.DestroyWorld(cancelledWorld);
    Require(cancelledDestroy &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                worlds.Get(cancelledWorld) != nullptr &&
                worlds.Get(cancelledWorld)->State == WorldState::Destroying &&
                runtime.Cancel(cancelledDestroy.Value()) &&
                runtime.Query(cancelledDestroy.Value()).State ==
                    RuntimeChangeState::Cancelled &&
                worlds.Get(cancelledWorld) != nullptr &&
                worlds.Get(cancelledWorld)->State == WorldState::Paused &&
                activePlanContains(cancelledUnit),
            "Cancelling a prepared World destroy changed the old graph or failed to restore Paused.");
    Require(worlds.Resume(cancelledWorld) &&
                pauseAtBoundary(cancelledWorld),
            "Could not restage the cancelled World for cleanup.");
    auto cancelledCleanup = runtime.DestroyWorld(cancelledWorld);
    Require(cancelledCleanup &&
                WaitFor(runtime, scheduler, cancelledCleanup.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not destroy the cancelled World with a new Ticket.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not drain the cancelled World retirement.");

    const auto retryWorld = publishNewWorld("Destroy.Retry");
    auto destroyControlDefinition =
        modules.AcquireDefinition(otherModule);
    Require(static_cast<bool>(destroyControlDefinition),
            "Could not acquire the destroy Control generation definition.");
    Require(static_cast<bool>(worlds.InstallModuleBinding(
                retryWorld,
                destroyControlDefinition.Value().Owner(),
                destroyControlDefinition.Value().Descriptor(),
                destroyControlDefinition.Value().CodeLifetime())),
            "Could not pin the destroy Control generation to its World.");
    auto attachedDestroyControl = worlds.AttachLocalControl(
        retryWorld,
        OpaqueControlRequest{
            destroyControlDefinition.Value().Owner(),
            destroyControlDefinition.Value().ResourceHost(),
            DestroyQuiesceDescriptor(),
            destroyControlDefinition.Value().CodeLifetime(),
        });
    if (!attachedDestroyControl) {
        throw std::runtime_error(
            "Could not attach the destroy Quiesce fixture [" +
            std::string(attachedDestroyControl.GetError().Code()) + "]: " +
            std::string(attachedDestroyControl.GetError().Message()));
    }
    destroyControlDefinition =
        decltype(destroyControlDefinition)::Failure("released", "released");
    auto publishRetryWorld = runtime.SetValidationMode(
        retryWorld, ValidationMode::Safe);
    Require(publishRetryWorld &&
                WaitFor(
                    runtime,
                    scheduler,
                    publishRetryWorld.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not publish the destroy Quiesce fixture.");
    Require(RunEpoch(runtime, scheduler) && pauseAtBoundary(retryWorld),
            "The destroy retry fixture did not reach Paused.");
    DestroyQuiesceControl::Reject.store(true, std::memory_order_release);
    auto destroyRetryParent = runtime.DestroyWorld(
        retryWorld,
        RuntimeRequestOptions{
            .Priority = RuntimeRequestPriority::Interactive,
            .AutomaticRetry = true,
        });
    Require(destroyRetryParent && runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not dispatch the busy World destroy parent Ticket.");
    const auto destroyRetryParentStatus =
        runtime.Query(destroyRetryParent.Value());
    Require(destroyRetryParentStatus.State == RuntimeChangeState::Failed &&
                destroyRetryParentStatus.Failure.has_value() &&
                destroyRetryParentStatus.Failure->Code() ==
                    "world.destroy_quiesce_busy" &&
                destroyRetryParentStatus.RetryTicket.IsValid() &&
                worlds.Get(retryWorld) != nullptr &&
                worlds.Get(retryWorld)->State == WorldState::Paused,
            "A rejected destroy Quiesce did not retain its failed parent Ticket and restore the paused World.");
    DestroyQuiesceControl::Reject.store(false, std::memory_order_release);
    const auto destroyRetryChild = destroyRetryParentStatus.RetryTicket;
    const auto destroyCallsBeforePublication =
        DestroyQuiesceControl::DestroyCalls.load(std::memory_order_acquire);
    const auto destroyRetryChildStatus =
        WaitFor(runtime, scheduler, destroyRetryChild);
    Require(destroyRetryChildStatus.State == RuntimeChangeState::Published &&
                destroyRetryChildStatus.ParentTicket ==
                    destroyRetryParent.Value() &&
                destroyRetryChildStatus.Attempt == 2 &&
                worlds.Get(retryWorld) == nullptr &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) ==
                    destroyCallsBeforePublication &&
                ModuleCallbacksInsideEpochBoundary.load(
                    std::memory_order_acquire) == 0,
            "The linked destroy retry did not publish with immutable parent evidence.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) ==
                    destroyCallsBeforePublication + 1 &&
                ModuleCallbacksInsideEpochBoundary.load(
                    std::memory_order_acquire) == 0,
            "Could not drain the retried World retirement.");
    const auto destroyRetryEvidence = events.Reader().Snapshot();
    Require(
        TicketEventRevision(
            destroyRetryEvidence,
            destroyRetryParent.Value(),
            "runtime.change_accepted") <
            TicketEventRevision(
                destroyRetryEvidence,
                destroyRetryParent.Value(),
                "world.destroy_quiesce_busy") &&
            TicketEventRevision(
                destroyRetryEvidence,
                destroyRetryChild,
                "runtime.change_accepted") <
            TicketEventRevision(
                destroyRetryEvidence,
                destroyRetryChild,
                "runtime.change_published") &&
            CountTicketEvents(
                destroyRetryEvidence,
                destroyRetryParent.Value(),
                "world.destroy_quiesce_busy") == 1 &&
            CountTicketEvents(
                destroyRetryEvidence,
                destroyRetryChild,
                "runtime.change_published") == 1,
        "World destroy retry evidence was missing, duplicated, or out of order.");

    const auto commitBlockedWorld = publishNewWorld("Destroy.CommitBlocked");
    auto commitBlockedDefinition = modules.AcquireDefinition(otherModule);
    Require(commitBlockedDefinition &&
                worlds.InstallModuleBinding(
                    commitBlockedWorld,
                    commitBlockedDefinition.Value().Owner(),
                    commitBlockedDefinition.Value().Descriptor(),
                    commitBlockedDefinition.Value().CodeLifetime()),
            "Could not pin the Commit-blocked destroy fixture generation.");
    auto firstCommitBlocked = worlds.AttachLocalControl(
        commitBlockedWorld,
        OpaqueControlRequest{
            commitBlockedDefinition.Value().Owner(),
            commitBlockedDefinition.Value().ResourceHost(),
            DestroyQuiesceDescriptor(),
            commitBlockedDefinition.Value().CodeLifetime(),
        });
    auto secondCommitBlocked = worlds.AttachLocalControl(
        commitBlockedWorld,
        OpaqueControlRequest{
            commitBlockedDefinition.Value().Owner(),
            commitBlockedDefinition.Value().ResourceHost(),
            SecondDestroyQuiesceDescriptor(),
            commitBlockedDefinition.Value().CodeLifetime(),
        });
    Require(firstCommitBlocked && secondCommitBlocked,
            "Could not attach both Commit-blocked destroy participants.");
    commitBlockedDefinition = decltype(commitBlockedDefinition)::Failure(
        "released", "released");
    auto publishCommitBlocked = runtime.SetValidationMode(
        commitBlockedWorld, ValidationMode::Safe);
    Require(publishCommitBlocked &&
                WaitFor(
                    runtime,
                    scheduler,
                    publishCommitBlocked.Value()).State ==
                    RuntimeChangeState::Published &&
                RunEpoch(runtime, scheduler) &&
                pauseAtBoundary(commitBlockedWorld),
            "Could not publish and pause the Commit-blocked destroy fixture.");
    const auto commitCallsBeforeBlocked =
        DestroyQuiesceControl::CommitCalls.load(std::memory_order_acquire);
    const auto destroyCallsBeforeBlocked =
        DestroyQuiesceControl::DestroyCalls.load(std::memory_order_acquire);
    DestroyQuiesceControl::RejectCommit.store(true, std::memory_order_release);
    auto commitBlockedTicket = runtime.DestroyWorld(commitBlockedWorld);
    Require(static_cast<bool>(commitBlockedTicket),
            "Could not request the Commit-blocked World destroy.");
    const auto commitBlockedStatus = WaitFor(
        runtime, scheduler, commitBlockedTicket.Value());
    Require(commitBlockedStatus.State == RuntimeChangeState::Published &&
                commitBlockedStatus.RetirementBlocked &&
                commitBlockedStatus.RetirementBlockerCount == 2 &&
                commitBlockedStatus.DroppedRetirementBlockers == 0 &&
                commitBlockedStatus.RetirementBlockers[0].Kind ==
                    RuntimeRetirementParticipantKind::Control &&
                commitBlockedStatus.RetirementBlockers[1].Kind ==
                    RuntimeRetirementParticipantKind::Control &&
                std::string_view(
                    commitBlockedStatus.RetirementBlockers[0].Error.Code) ==
                    "test.destroy_control_commit_busy" &&
                std::string_view(
                    commitBlockedStatus.RetirementBlockers[1].Error.Code) ==
                    "test.destroy_control_commit_busy" &&
                worlds.Get(commitBlockedWorld) == nullptr &&
                DestroyQuiesceControl::CommitCalls.load(
                    std::memory_order_acquire) == commitCallsBeforeBlocked + 2 &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) == destroyCallsBeforeBlocked,
            "A sealed World publication did not roll forward with complete retirement blocker evidence.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                DestroyQuiesceControl::CommitCalls.load(
                    std::memory_order_acquire) == commitCallsBeforeBlocked + 4 &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) == destroyCallsBeforeBlocked,
            "A repeated blocked retirement pass destroyed a resident participant or lost retry progress.");
    const auto commitBlockedDiagnostic = runtime.ReadDiagnosticSnapshot();
    const auto diagnosticTicket = std::find_if(
        commitBlockedDiagnostic->Tickets.begin(),
        commitBlockedDiagnostic->Tickets.end(),
        [&](const auto& record) {
            return record.Ticket == commitBlockedTicket.Value();
        });
    Require(
        diagnosticTicket != commitBlockedDiagnostic->Tickets.end() &&
            diagnosticTicket->Status.RetirementBlocked &&
            diagnosticTicket->Status.RetirementBlockerCount == 2,
        "The Host diagnostic snapshot omitted publication retirement blockers.");
    auto formattedCommitBlocked = FormatHostDiagnosticSnapshotJson(
        *commitBlockedDiagnostic);
    Require(
        formattedCommitBlocked &&
            formattedCommitBlocked.Value().find(
                "\"retirementBlocked\":true") != std::string::npos &&
            formattedCommitBlocked.Value().find(
                "test.destroy_control_commit_busy") != std::string::npos,
        "The JSON diagnostic omitted structured retirement blocker evidence.");
    DestroyQuiesceControl::RejectCommit.store(false, std::memory_order_release);
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                DestroyQuiesceControl::CommitCalls.load(
                    std::memory_order_acquire) == commitCallsBeforeBlocked + 6 &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) == destroyCallsBeforeBlocked + 2,
            "The retirement pump did not release Commit-blocked World participants after recovery.");
    const auto retiredCommitStatus = runtime.Query(commitBlockedTicket.Value());
    Require(retiredCommitStatus.State == RuntimeChangeState::Published &&
                !retiredCommitStatus.RetirementBlocked &&
                retiredCommitStatus.RetirementBlockerCount == 2,
            "The cached Published Ticket did not refresh its orthogonal retirement substate.");

    auto* validationHost = worlds.GetWorldSystemHost(main);
    Require(validationHost != nullptr,
            "The validation rollback test World has no SystemHost.");
    auto validationResource = resources.Allocate<ReloadCommitProbe>(
        ModuleGenerationOwner{
            otherModule,
            modules.GetCodeGeneration(otherModule)});
    Require(static_cast<bool>(validationResource),
            "Could not allocate the validation conflict Resource.");
    auto conflictUpdate = validationHost->BeginUpdate();
    auto firstConflict = conflictUpdate.Bind<PublicationAccessCommand>(
        CommandSpec{.Name = "Validation.Conflict.First"},
        &resources,
        validationResource.Value(),
        CommandAccessMode::Write,
        "validation-conflict-first");
    auto secondConflict = conflictUpdate.Bind<PublicationAccessCommand>(
        CommandSpec{.Name = "Validation.Conflict.Second"},
        &resources,
        validationResource.Value(),
        CommandAccessMode::Write,
        "validation-conflict-second");
    Require(firstConflict && secondConflict && conflictUpdate.Commit(),
            "Could not stage conflicting validation commands.");
    // These are resident root authors added by this test, not objects owned by
    // the validation-mode candidate. Capture their ordinary immutable bindings
    // before checking a speculative mode change; compilation below still
    // verifies the conflicting accesses under each requested validation mode.
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(),
        "Could not capture resident validation command bindings.");

    auto projectedRelease = worlds.PrepareValidationMode(
        main, ValidationMode::Release);
    auto projectedPlan = projectedRelease
                             ? worlds.BuildCandidatePlan(
                                   projectedRelease.Value())
                             : Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                                   "test.validation_projection_failed",
                                   "The Release validation projection was unavailable.");
    auto projectedPartitions = projectedPlan
                                   ? RuntimePlanPartitioner::Build(
                                         *projectedPlan.Value())
                                   : Result<std::vector<ExecutionPartitionPlan>>::Failure(projectedPlan.GetError());
    bool projectedSerialization = false;
    Executor projectionCompiler;
    if (projectedPartitions) {
        for (const auto& partition : projectedPartitions.Value()) {
            auto compiled = projectionCompiler.Compile(partition);
            if (!compiled) {
                throw std::runtime_error(
                    "Validation projection compilation failed: " +
                    std::string(compiled.GetError().Code()) + ": " +
                    std::string(compiled.GetError().Message()));
            }
            if (compiled && !compiled.Value()->Diagnostics().empty()) {
                projectedSerialization = true;
            }
        }
    }
    if (projectedRelease) worlds.Cancel(projectedRelease.Value());
    if (!projectedPlan) {
        throw std::runtime_error(
            "Validation projection plan failed: " +
            std::string(projectedPlan.GetError().Code()) + ": " +
            std::string(projectedPlan.GetError().Message()));
    }
    if (!projectedPartitions) {
        throw std::runtime_error(
            "Validation projection partitioning failed: " +
            std::string(projectedPartitions.GetError().Code()) + ": " +
            std::string(projectedPartitions.GetError().Message()));
    }
    Require(projectedPlan && projectedPartitions && projectedSerialization,
            "World validation projection did not preserve the conflicting accesses.");

    auto conflictRelease = runtime.SetValidationMode(
        main, ValidationMode::Release);
    Require(conflictRelease &&
                WaitFor(runtime, scheduler, conflictRelease.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.GetValidationMode(main) == ValidationMode::Release &&
                events.Count("scheduler.access_stably_serialized") != 0,
            "Release validation did not publish stable serialization evidence.");
    const auto conflictGraph = scheduler.Snapshot().GraphGeneration;
    auto rejectedDebug = runtime.SetValidationMode(
        main, ValidationMode::Debug);
    const auto rejectedDebugStatus = rejectedDebug
                                         ? WaitFor(
                                               runtime,
                                               scheduler,
                                               rejectedDebug.Value())
                                         : RuntimeChangeStatus{};
    Require(rejectedDebug &&
                rejectedDebugStatus.State == RuntimeChangeState::Failed &&
                rejectedDebugStatus.Failure.has_value() &&
                rejectedDebugStatus.Failure->Code() ==
                    "scheduler.ambiguous_access_order" &&
                worlds.GetValidationMode(main) == ValidationMode::Release &&
                scheduler.Snapshot().GraphGeneration == conflictGraph,
            "A rejected validation graph changed the active mode or graph.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not publish failed graph diagnostic evidence.");
    const auto failedDiagnostic = runtime.ReadDiagnosticSnapshot();
    Require(failedDiagnostic != nullptr,
            "The failed graph diagnostic snapshot is unavailable.");
    const auto failedTicket = std::find_if(
        failedDiagnostic->Tickets.begin(),
        failedDiagnostic->Tickets.end(),
        [&](const auto& ticket) {
            return ticket.Ticket == rejectedDebug.Value();
        });
    Require(
        failedDiagnostic != nullptr &&
            failedTicket != failedDiagnostic->Tickets.end() &&
            failedTicket->Status.State == RuntimeChangeState::Failed &&
            failedTicket->Status.Failure.has_value() &&
            failedTicket->Status.Failure->Code() ==
                "scheduler.ambiguous_access_order" &&
            failedTicket->Status.BuildTicket.IsValid() &&
            std::any_of(
                failedDiagnostic->Scheduler.Plans.begin(),
                failedDiagnostic->Scheduler.Plans.end(),
                [&](const auto& plan) {
                    return plan.State == DiagnosticGraphState::Failed &&
                           plan.BuildTicket.RequestGeneration ==
                               failedTicket->Status.BuildTicket.RequestGeneration &&
                           plan.Failure.has_value() &&
                           plan.Failure->Code() ==
                               "scheduler.ambiguous_access_order";
                }),
        "A failed Runtime Ticket could not be traced to its failed graph and root error.");

    auto clearConflict = validationHost->BeginUpdate();
    Require(clearConflict.Remove(firstConflict.Value()) &&
                clearConflict.Remove(secondConflict.Value()) &&
                clearConflict.Commit(),
            "Could not remove conflicting validation commands.");
    for (const auto mode : {
             ValidationMode::Debug,
             ValidationMode::Safe,
             ValidationMode::Debug,
         }) {
        auto switched = runtime.SetValidationMode(main, mode);
        Require(switched &&
                    WaitFor(runtime, scheduler, switched.Value()).State ==
                        RuntimeChangeState::Published &&
                    worlds.GetValidationMode(main) == mode,
                "Repeated validation-mode publication was not deterministic.");
    }
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not flush validation Ticket evidence.");
    const auto validationEvidence = events.Reader().Snapshot();
    const auto hasValidationWorld = std::any_of(
        validationEvidence.Events.begin(),
        validationEvidence.Events.end(),
        [&](const Event& event) {
            return event.Code == "runtime.change_published" &&
                   HasTicketSubject(event, debugValidation.Value()) &&
                   std::any_of(
                       event.Subjects.begin(),
                       event.Subjects.end(),
                       [&](const DiagnosticSubject& subject) {
                           return subject.Kind ==
                                      abi::DiagnosticSubjectKind::World &&
                                  subject.Values[0] ==
                                      abi::EncodeDiagnosticHandle(main);
                       });
        });
    Require(hasValidationWorld &&
                CountTicketEvents(
                    validationEvidence,
                    debugValidation.Value(),
                    "runtime.change_accepted") == 1 &&
                CountTicketEvents(
                    validationEvidence,
                    debugValidation.Value(),
                    "runtime.change_published") == 1,
            "Validation Ticket evidence lost its public identity or World.");
    Require(static_cast<bool>(resources.Release(validationResource.Value())),
            "Could not release the validation conflict Resource.");

    // End-to-end closure-stale interleave.  A's candidate is compiled while
    // only World A touches the shared resource.  World B is then changed to
    // introduce the opposing access before its candidate is submitted.  The
    // second candidate must wait while A is queued, become stale after A
    // publishes, and rebase under the same public ticket instead of remaining
    // ReadyToPublish forever.
    progress.Mark("resource-publication-rebase");
    auto publicationResource = resources.Allocate<ReloadCommitProbe>(
        ModuleGenerationOwner{
            otherModule,
            modules.GetCodeGeneration(otherModule)});
    Require(static_cast<bool>(publicationResource),
            "Could not allocate the publication-stale Resource.");
    auto* publicationHostA = worlds.GetWorldSystemHost(main);
    auto* publicationHostB = worlds.GetWorldSystemHost(preview);
    Require(publicationHostA != nullptr && publicationHostB != nullptr,
            "The publication-stale fixture Worlds have no SystemHost.");
    auto publicationUpdateA = publicationHostA->BeginUpdate();
    auto publicationCommandA =
        publicationUpdateA.Bind<PublicationAccessCommand>(
            CommandSpec{.Name = "Runtime.Publication.Resource.A"},
            &resources,
            publicationResource.Value(),
            CommandAccessMode::Write,
            "runtime-publication-resource-a");
    Require(publicationCommandA && publicationUpdateA.Commit(),
            "Could not stage the first publication-stale resource access.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident publication A binding");
    // Establish a Release baseline for World A first.  Both candidates then
    // use the stable-serialization policy while their resource accesses are
    // merged; A's install changes topology without changing that policy.
    auto establishRelease = runtime.SetValidationMode(main, ValidationMode::Release);
    Require(static_cast<bool>(establishRelease) &&
                WaitFor(runtime, scheduler, establishRelease.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not establish the Release baseline for publication stale testing.");
    auto publicationA = runtime.Install(main, module);
    Require(static_cast<bool>(publicationA),
            "Could not create the first publication-stale install ticket.");
    const auto publicationADeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(publicationA.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < publicationADeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed before the first stale candidate queued.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto publicationAQueuedStatus = runtime.Query(publicationA.Value());
    Require(publicationAQueuedStatus.State == RuntimeChangeState::Queued,
            "The first publication-stale candidate did not become queued.");

    auto publicationUpdateB = publicationHostB->BeginUpdate();
    auto publicationCommandB =
        publicationUpdateB.Bind<PublicationAccessCommand>(
            CommandSpec{.Name = "Runtime.Publication.Resource.B"},
            &resources,
            publicationResource.Value(),
            CommandAccessMode::Read,
            "runtime-publication-resource-b");
    Require(publicationCommandB && publicationUpdateB.Commit(),
            "Could not stage the second publication-stale resource access.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident publication B binding");
    auto publicationB = runtime.SetValidationMode(preview, ValidationMode::Release);
    Require(static_cast<bool>(publicationB),
            "Could not create the second publication-stale validation ticket.");
    const auto publicationBDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(publicationB.Value()).State !=
               RuntimeChangeState::ReadyToPublish &&
           runtime.Query(publicationB.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < publicationBDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed while the coupled candidate waited.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto publicationBWaitingStatus = runtime.Query(publicationB.Value());
    Require(publicationBWaitingStatus.State == RuntimeChangeState::ReadyToPublish,
            "The coupled publication candidate did not remain transiently ready while A was queued.");
    const auto candidateDiagnostic = runtime.ReadDiagnosticSnapshot();
    Require(
        candidateDiagnostic != nullptr &&
            publicationBWaitingStatus.BuildTicket.IsValid() &&
            std::any_of(
                candidateDiagnostic->Scheduler.Plans.begin(),
                candidateDiagnostic->Scheduler.Plans.end(),
                [&](const auto& plan) {
                    return plan.State == DiagnosticGraphState::Candidate &&
                           plan.BuildTicket.RequestGeneration ==
                               publicationBWaitingStatus.BuildTicket.RequestGeneration &&
                           plan.PlanGeneration != 0 && !plan.Units.empty();
                }),
        "The host diagnostic snapshot omitted a prepared candidate graph.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
            "Scheduler failed while publishing the first stale candidate.");
    const auto publicationAStatus = runtime.Query(publicationA.Value());
    Require(publicationAStatus.State == RuntimeChangeState::Published,
            "The first stale candidate did not publish at its boundary.");
    const auto retiredDiagnostic = scheduler.DiagnosticSnapshot(true);
    Require(
        std::any_of(
            retiredDiagnostic.Plans.begin(),
            retiredDiagnostic.Plans.end(),
            [](const auto& plan) {
                return plan.State == DiagnosticGraphState::Retired &&
                       plan.PlanGeneration != 0;
            }),
        "The Scheduler diagnostic snapshot omitted the retiring execution view.");

    const auto publicationBStaleDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    RuntimeChangeStatus publicationBStatus;
    while (std::chrono::steady_clock::now() < publicationBStaleDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed while rebasing the stale candidate.");
        publicationBStatus = runtime.Query(publicationB.Value());
        if (publicationBStatus.RebaseSequence != 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(publicationBStatus.RebaseSequence != 0 &&
                publicationBStatus.RebaseAttemptCount != 0 &&
                publicationBStatus.RebaseAttempts[0].Attempt ==
                    publicationBStatus.RebaseSequence &&
                publicationBStatus.RebaseAttempts[0].ParentTicket.RequestGeneration ==
                    publicationBStatus.RebaseFromBuild.RequestGeneration &&
                publicationBStatus.RebaseAttempts[0].Ticket.RequestGeneration ==
                    publicationBStatus.RebaseToBuild.RequestGeneration &&
                publicationBStatus.RebaseCause.has_value() &&
                publicationBStatus.RebaseCause->Code() ==
                    "scheduler.publication_closure_stale" &&
                publicationBStatus.RebaseFromBuild.IsValid() &&
                publicationBStatus.RebaseToBuild.IsValid() &&
                publicationBStatus.RebaseFromBuild.RequestGeneration !=
                    publicationBStatus.RebaseToBuild.RequestGeneration,
            "The stale candidate did not retain its root cause and old/new BuildTickets.");
    const auto buildAfterRebase = publicationBStatus.BuildTicket;
    const auto attemptAfterRebase = publicationBStatus.RebaseSequence;
    for (unsigned observation = 0; observation < 8; ++observation) {
        const auto observed = runtime.Query(publicationB.Value());
        Require(observed.BuildTicket.RequestGeneration == buildAfterRebase.RequestGeneration &&
                    observed.RebaseSequence == attemptAfterRebase &&
                    !observed.ParentTicket.IsValid() && !observed.RetryTicket.IsValid(),
                "Public query manufactured an attempt or treated internal rebase as a new request.");
    }
    publicationBStatus = WaitFor(runtime, scheduler, publicationB.Value());
    Require(publicationBStatus.State == RuntimeChangeState::Published,
            "The World-only stale candidate did not rebase and publish.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
            "RuntimeControl could not drain and snapshot retired publication evidence.");
    const auto publishedDiagnostic = runtime.ReadDiagnosticSnapshot();
    Require(
        publishedDiagnostic != nullptr &&
            std::any_of(
                publishedDiagnostic->Scheduler.Plans.begin(),
                publishedDiagnostic->Scheduler.Plans.end(),
                [](const auto& plan) {
                    return plan.State == DiagnosticGraphState::Active &&
                           plan.DetailAvailable && !plan.Units.empty() &&
                           std::any_of(
                               plan.Units.begin(), plan.Units.end(),
                               [](const auto& unit) {
                                   return !unit.Commands.empty();
                               });
                }) &&
            std::any_of(
                publishedDiagnostic->Scheduler.Plans.begin(),
                publishedDiagnostic->Scheduler.Plans.end(),
                [](const auto& plan) {
                    return plan.State == DiagnosticGraphState::Retired &&
                           plan.DetailAvailable &&
                           plan.PlanGeneration != 0;
                }),
        "The host diagnostic snapshot omitted detailed active RuntimePlan metadata.");
    const auto publicationEvidence = events.Reader().Snapshot();
    const auto publicationAcceptedRevision = TicketEventRevision(
        publicationEvidence,
        publicationB.Value(),
        "runtime.change_accepted");
    const auto publicationRebaseRevision = TicketEventRevision(
        publicationEvidence,
        publicationB.Value(),
        "runtime.publication_rebased");
    const auto publicationTerminalRevision = TicketEventRevision(
        publicationEvidence,
        publicationB.Value(),
        "runtime.change_published");
    Require(
        CountTicketEvents(
            publicationEvidence,
            publicationB.Value(),
            "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                publicationEvidence,
                publicationB.Value(),
                "runtime.change_published") == 1 &&
            CountTicketEvents(
                publicationEvidence,
                publicationB.Value(),
                "runtime.publication_rebased") == 1 &&
            publicationAcceptedRevision < publicationRebaseRevision &&
            publicationRebaseRevision < publicationTerminalRevision,
        "A stale publication did not retain one accepted, one rebase, and one terminal event.");

    // Remove the fixture commands and publish the cleanup before the rest of
    // the RuntimeControl scenarios, so their graph remains independent.
    auto publicationCleanupA = publicationHostA->BeginUpdate();
    auto publicationCleanupB = publicationHostB->BeginUpdate();
    Require(publicationCleanupA.Remove(publicationCommandA.Value()) &&
                publicationCleanupB.Remove(publicationCommandB.Value()) &&
                publicationCleanupA.Commit() && publicationCleanupB.Commit(),
            "Could not remove the publication-stale fixture commands.");
    auto publicationUninstall = runtime.Uninstall(main, module);
    Require(publicationUninstall &&
                WaitFor(runtime, scheduler, publicationUninstall.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not remove the publication-stale module installation.");
    auto publicationCleanup = runtime.SetValidationMode(main, ValidationMode::Debug);
    Require(publicationCleanup &&
                WaitFor(runtime, scheduler, publicationCleanup.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not publish publication-stale fixture cleanup.");
    Require(static_cast<bool>(resources.Release(publicationResource.Value())),
            "Could not release the publication-stale Resource.");

    // Repeat the same interleave with a CheckPoint coupling.  The CheckPoint
    // is declared by the static ancestor and published before either World
    // candidate is prepared; A and B then contribute opposite sides of the
    // barrier in separate candidates.  This keeps the stale cause specific to
    // the active/candidate partition union rather than an initial build error.
    progress.Mark("checkpoint-publication-rebase");
    auto previewDebug = runtime.SetValidationMode(preview, ValidationMode::Debug);
    Require(previewDebug &&
                WaitFor(runtime, scheduler, previewDebug.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not reset the second CheckPoint stale fixture World mode.");
    constexpr CheckPoint publicationCheckPoint =
        CheckPoint::Named("runtime.publication.checkpoint");
    auto checkPointUpdate = worlds.GetStaticSystemHost().BeginUpdate();
    Require(
        checkPointUpdate.DeclareCheckPoint(CheckPointSpec{
            publicationCheckPoint,
            std::span<const CheckPoint>{},
            std::span<const CheckPoint>{}}) &&
            checkPointUpdate.Commit(),
        "Could not declare the shared CheckPoint stale fixture.");
    auto publishCheckPoint = runtime.SetValidationMode(main, ValidationMode::Safe);
    Require(publishCheckPoint &&
                WaitFor(runtime, scheduler, publishCheckPoint.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not publish the shared CheckPoint declaration.");

    auto checkPointHostA = worlds.GetWorldSystemHost(main);
    auto checkPointHostB = worlds.GetWorldSystemHost(preview);
    Require(checkPointHostA != nullptr && checkPointHostB != nullptr,
            "The CheckPoint stale fixture Worlds have no SystemHost.");
    auto checkPointUpdateA = checkPointHostA->BeginUpdate();
    auto checkPointCommandA = checkPointUpdateA.Bind<PublicationCheckpointCommand>(
        CommandSpec{
            .Name = "Runtime.Publication.CheckPoint.A",
            .Before = {publicationCheckPoint}});
    Require(checkPointCommandA && checkPointUpdateA.Commit(),
            "Could not stage the first CheckPoint stale command.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident CheckPoint A binding");
    auto checkPointA = runtime.SetValidationMode(main, ValidationMode::Debug);
    Require(static_cast<bool>(checkPointA),
            "Could not create the first CheckPoint stale ticket.");
    const auto checkPointADeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(checkPointA.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < checkPointADeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed before the CheckPoint candidate queued.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(checkPointA.Value()).State == RuntimeChangeState::Queued,
            "The first CheckPoint stale candidate did not become queued.");

    auto checkPointUpdateB = checkPointHostB->BeginUpdate();
    auto checkPointCommandB = checkPointUpdateB.Bind<PublicationCheckpointCommand>(
        CommandSpec{
            .Name = "Runtime.Publication.CheckPoint.B",
            .After = {publicationCheckPoint}});
    Require(checkPointCommandB && checkPointUpdateB.Commit(),
            "Could not stage the second CheckPoint stale command.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident CheckPoint B binding");
    auto checkPointB = runtime.SetValidationMode(preview, ValidationMode::Release);
    Require(static_cast<bool>(checkPointB),
            "Could not create the second CheckPoint stale ticket.");
    const auto checkPointBDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(checkPointB.Value()).State !=
               RuntimeChangeState::ReadyToPublish &&
           runtime.Query(checkPointB.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < checkPointBDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed while the CheckPoint candidate waited.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(checkPointB.Value()).State ==
                RuntimeChangeState::ReadyToPublish,
            "The coupled CheckPoint candidate did not remain transiently ready.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
            "Scheduler failed while publishing the CheckPoint stale candidate.");
    Require(runtime.Query(checkPointA.Value()).State == RuntimeChangeState::Published,
            "The first CheckPoint stale candidate did not publish.");
    const auto checkPointStaleDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    RuntimeChangeStatus checkPointBStatus;
    {
        ScopedRebaseEvidenceFailure rejectedEvidence;
        while (std::chrono::steady_clock::now() < checkPointStaleDeadline) {
            Require(runtime.PrepareForEpoch().ErrorCode == 0,
                    "Runtime preparation failed while rebasing the CheckPoint candidate.");
            checkPointBStatus = runtime.Query(checkPointB.Value());
            if (checkPointBStatus.RebaseSequence != 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    Require(checkPointBStatus.RebaseSequence != 0 &&
                checkPointBStatus.RebaseAttemptCount == 0 &&
                checkPointBStatus.DroppedRebaseAttempts == 1 &&
                checkPointBStatus.EvidenceIncomplete,
            "The injected CheckPoint Rebase evidence failure did not expose an explicit gap.");
    checkPointBStatus = WaitFor(runtime, scheduler, checkPointB.Value());
    Require(checkPointBStatus.State == RuntimeChangeState::Published,
            "The CheckPoint stale candidate did not rebase and publish.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not flush CheckPoint stale evidence.");
    const auto checkPointEvidence = events.Reader().Snapshot();
    const auto incompleteSnapshot = runtime.Snapshot();
    Require(
        CountTicketEvents(
            checkPointEvidence,
            checkPointB.Value(),
            "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                checkPointEvidence,
                checkPointB.Value(),
                "runtime.change_published") == 1 &&
            CountTicketEvents(
                checkPointEvidence,
                checkPointB.Value(),
                "runtime.publication_rebased") == 0 &&
            incompleteSnapshot.TicketEvidenceIncomplete &&
            incompleteSnapshot.DroppedTicketEvidence != 0,
        "The CheckPoint stale Ticket did not preserve terminal evidence while reporting its missing Rebase attempt.");

    auto checkPointCleanupA = checkPointHostA->BeginUpdate();
    auto checkPointCleanupB = checkPointHostB->BeginUpdate();
    Require(checkPointCleanupA.Remove(checkPointCommandA.Value()) &&
                checkPointCleanupB.Remove(checkPointCommandB.Value()) &&
                checkPointCleanupA.Commit() && checkPointCleanupB.Commit(),
            "Could not remove the CheckPoint stale fixture commands.");
    auto checkPointModeCleanup = runtime.SetValidationMode(preview, ValidationMode::Debug);
    Require(checkPointModeCleanup &&
                WaitFor(runtime, scheduler, checkPointModeCleanup.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not publish CheckPoint stale fixture cleanup.");

    progress.Mark("management-lock-free-prepare");
    for (const bool cancelDuringPrepare : {false, true}) {
        const auto preparationWorld = publishNewWorld("Management.Prepare");
        auto definition = modules.AcquireDefinition(otherModule);
        Require(definition && worlds.InstallModuleBinding(preparationWorld, definition.Value().Owner(),
            definition.Value().Descriptor(), definition.Value().CodeLifetime()),
            "Could not pin the preparation probe generation.");
        Require(static_cast<bool>(worlds.AttachLocalControl(preparationWorld, OpaqueControlRequest{
            definition.Value().Owner(), definition.Value().ResourceHost(), DestroyQuiesceDescriptor(),
            definition.Value().CodeLifetime()})), "Could not attach the preparation probe.");
        definition = decltype(definition)::Failure("released", "released");
        auto prepareBaseline = runtime.SetValidationMode(preparationWorld, ValidationMode::Safe);
        Require(prepareBaseline && WaitFor(runtime, scheduler, prepareBaseline.Value()).State ==
            RuntimeChangeState::Published && pauseAtBoundary(preparationWorld), "Could not publish the probe baseline.");
        auto observationTicket = runtime.SetValidationMode(preview,
            worlds.GetValidationMode(preview) == ValidationMode::Safe ? ValidationMode::Debug : ValidationMode::Safe);
        Require(static_cast<bool>(observationTicket), observationTicket ? "" :
            "Could not create the concurrent Query ticket: " + std::string(observationTicket.GetError().Code()));
        ManagementPreparationProbe probe;
        probe.Runtime = &runtime;
        probe.Observe = observationTicket.Value();
        auto preparationTicket = runtime.DestroyWorld(preparationWorld);
        Require(static_cast<bool>(preparationTicket), "Could not enqueue the preparation probe.");
        const auto destroysBefore = DestroyQuiesceControl::DestroyCalls.load(std::memory_order_acquire);
        bool cancelled = false;
        DestroyQuiesceControl::PreparationProbe = &probe;
        std::jthread observer([&] {
            {
                std::unique_lock lock(probe.Mutex);
                if (!probe.Wake.wait_for(lock, std::chrono::seconds(2), [&] { return probe.Entered; })) return;
            }
            probe.Status = runtime.Query(probe.Observe);
            const auto adopted = runtime.AdoptRetainedHostStopThread();
            probe.AdoptRejected = !adopted && adopted.GetError().Code() == "runtime.control_operation_busy";
            if (cancelDuringPrepare) cancelled = runtime.Cancel(preparationTicket.Value()).IsSuccess();
            std::lock_guard lock(probe.Mutex);
            probe.Observed = true;
            probe.Wake.notify_all();
        });
        const auto advanced = runtime.PrepareForEpoch();
        observer.join();
        DestroyQuiesceControl::PreparationProbe = nullptr;
        Require(advanced.ErrorCode == 0 && probe.ObservedInsidePrepare && probe.StopRejected &&
            probe.PumpRejected && probe.AdoptRejected && probe.Status.BuildTicket.IsValid() && !probe.Status.Failure,
            "PrepareQuiesce blocked Query, permitted reentrant Stop/pump, or moved its active owner.");
        if (cancelDuringPrepare) {
            Require(cancelled && runtime.Query(preparationTicket.Value()).State == RuntimeChangeState::Cancelled &&
                worlds.Get(preparationWorld) != nullptr && worlds.Get(preparationWorld)->State == WorldState::Paused &&
                DestroyQuiesceControl::DestroyCalls.load(std::memory_order_acquire) == destroysBefore,
                "Cancellation did not roll back the late preparation result on its original owner.");
            preparationTicket = runtime.DestroyWorld(preparationWorld);
        }
        Require(preparationTicket && WaitFor(runtime, scheduler, preparationTicket.Value()).State ==
            RuntimeChangeState::Published && WaitFor(runtime, scheduler, observationTicket.Value()).State ==
            RuntimeChangeState::Published && worlds.Get(preparationWorld) == nullptr &&
            DestroyQuiesceControl::DestroyCalls.load(std::memory_order_acquire) == destroysBefore + 1,
            "Preparation retry did not retire exactly once or preserve the independent publication.");
    }

    for (const auto phase : {
             runtime_control_test::CoordinatorLockPhase::Query,
             runtime_control_test::CoordinatorLockPhase::Cancel}) {
        auto mutexProbe = runtime.SetValidationMode(
            main, ValidationMode::Release);
        Require(static_cast<bool>(mutexProbe),
                "Could not create the Coordinator-lock probe Ticket.");
        ScopedCoordinatorMutexBarrier coordinatorBarrier(phase);
        Result<void> queuedCancel = Result<void>::Success();
        std::thread holder([&] {
            if (phase ==
                runtime_control_test::CoordinatorLockPhase::Query) {
                static_cast<void>(runtime.Query(mutexProbe.Value()));
            } else {
                queuedCancel = runtime.Cancel(mutexProbe.Value());
            }
        });
        coordinatorBarrier.WaitUntilLocked();
        const auto started = std::chrono::steady_clock::now();
        const auto ready = runtime.CommitReadyAtEpochBoundary();
        const auto completed = runtime.CompleteAtEpochBoundary();
        const auto elapsed = std::chrono::steady_clock::now() - started;
        coordinatorBarrier.Release();
        holder.join();
        Require(ready.Ready &&
                    completed.State == RuntimeControlState::Running &&
                    elapsed < std::chrono::milliseconds(250),
                "RuntimeControl EpochBoundary waited for the outer coordinator mutex.");
        if (phase ==
            runtime_control_test::CoordinatorLockPhase::Query) {
            Require(static_cast<bool>(
                        runtime.Cancel(mutexProbe.Value())),
                    "Could not cancel the Query lock probe Ticket.");
        } else {
            Require(static_cast<bool>(queuedCancel),
                    "Could not enqueue cancellation for the Cancel lock probe Ticket.");
        }
        Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                    runtime.Query(mutexProbe.Value()).State ==
                        RuntimeChangeState::Cancelled,
                "The Coordinator-lock probe Ticket did not settle after its interleave.");
    }

    Result<void> wrongThreadStop = Result<void>::Success();
    std::thread wrongStopWorker([&] { wrongThreadStop = runtime.Stop(); });
    wrongStopWorker.join();
    Require(!wrongThreadStop &&
                wrongThreadStop.GetError().Code() ==
                    "runtime.wrong_control_thread" &&
                runtime.Snapshot().State == RuntimeControlState::Running,
            "A non-owner Stop changed the boundary coordinator lifetime.");

    Result<void> unknownCancellation = Result<void>::Success();
    std::thread unknownCancelWorker([&] {
        unknownCancellation = runtime.Cancel(RuntimeChangeTicket{
            (std::uint64_t{1} << 62u), module});
    });
    unknownCancelWorker.join();
    Require(
        !unknownCancellation &&
            unknownCancellation.GetError().Code() == "runtime.ticket_unknown" &&
            runtime.Snapshot().QueuedRequests == 0,
        "Cross-thread cancellation accepted an unknown runtime ticket.");

    const auto diagnosticStatsBefore = events.Stats();
    event_log_test::SetStorageFailureHook(&RejectDiagnosticStorage);
    const auto orderedTicket = runtime.Reload(module);
    event_log_test::SetStorageFailureHook(nullptr);
    Require(orderedTicket &&
                events.Stats().FailedEmitCount ==
                    diagnosticStatsBefore.FailedEmitCount + 1 &&
                CountTicketEvents(
                    events.Reader().Snapshot(),
                    orderedTicket.Value(),
                    "runtime.change_accepted") == 0,
            "The accepted diagnostic failure was not retained for retry.");
    Require(runtime.Cancel(orderedTicket.Value()) &&
                runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not settle the accepted-diagnostic ordering ticket.");
    const auto orderedEvidence = events.Reader().Snapshot();
    const auto accepted = std::find_if(
        orderedEvidence.Events.begin(),
        orderedEvidence.Events.end(),
        [&](const Event& event) {
            return event.Code == "runtime.change_accepted" &&
                   HasTicketSubject(event, orderedTicket.Value());
        });
    const auto terminal = std::find_if(
        orderedEvidence.Events.begin(),
        orderedEvidence.Events.end(),
        [&](const Event& event) {
            return event.Code == "runtime.change_cancelled" &&
                   HasTicketSubject(event, orderedTicket.Value());
        });
    Require(accepted != orderedEvidence.Events.end() &&
                terminal != orderedEvidence.Events.end() &&
                accepted->Revision < terminal->Revision &&
                CountTicketEvents(
                    orderedEvidence,
                    orderedTicket.Value(),
                    "runtime.change_accepted") == 1 &&
                CountTicketEvents(
                    orderedEvidence,
                    orderedTicket.Value(),
                    "runtime.change_cancelled") == 1,
            "A terminal Ticket diagnostic preceded or bypassed accepted evidence.");

    Result<RuntimeChangeTicket> invalidWorldRequest =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run", "The invalid world request worker did not run.");
    std::thread invalidWorldWorker([&] {
        invalidWorldRequest = runtime.Install(
            WorldHandle{0xfffffff0u, 1u}, module);
    });
    invalidWorldWorker.join();
    Require(static_cast<bool>(invalidWorldRequest),
            "A cross-thread invalid-world request did not receive a provisional ticket.");
    const auto invalidWorldAdvance = runtime.PrepareForEpoch();
    const auto invalidWorldStatus = runtime.Query(invalidWorldRequest.Value());
    Require(
        invalidWorldAdvance.ErrorCode == 0 &&
            invalidWorldAdvance.FailedRequests == 1 &&
            invalidWorldAdvance.HasFailures() &&
            invalidWorldStatus.State == RuntimeChangeState::Failed &&
            invalidWorldStatus.Failure.has_value() &&
            invalidWorldAdvance.FirstFailureCode ==
                MakeTypeId(invalidWorldStatus.Failure->Code()),
        "RuntimeAdvanceReport did not attribute a recoverable queued request failure.");

    const auto deferredInvalid = [&](std::uint32_t index,
                                     RuntimeRequestPriority priority) {
        return runtime.Install(
            WorldHandle{0xfffff000u + index, 1u},
            module,
            RuntimeRequestOptions{priority, false, true});
    };
    auto priorityBackground = deferredInvalid(
        1, RuntimeRequestPriority::Background);
    auto priorityNormal = deferredInvalid(2, RuntimeRequestPriority::Normal);
    auto priorityInteractive = deferredInvalid(
        3, RuntimeRequestPriority::Interactive);
    auto priorityCritical = deferredInvalid(
        4, RuntimeRequestPriority::Critical);
    const auto prioritySnapshot = runtime.Snapshot();
    Require(
        priorityBackground && priorityNormal && priorityInteractive &&
            priorityCritical && prioritySnapshot.QueuedRequests == 4 &&
            prioritySnapshot.QueuedRequestsByPriority[0] == 1 &&
            prioritySnapshot.QueuedRequestsByPriority[1] == 1 &&
            prioritySnapshot.QueuedRequestsByPriority[2] == 1 &&
            prioritySnapshot.QueuedRequestsByPriority[3] == 1,
        "RuntimeControl did not retain one request in every fixed priority class.");
    const auto priorityCriticalPass = runtime.PrepareForEpoch();
    Require(
        priorityCriticalPass.DrainedRequests == 1 &&
            runtime.Query(priorityCritical.Value()).State ==
                RuntimeChangeState::Failed &&
            runtime.Query(priorityInteractive.Value()).State ==
                RuntimeChangeState::WaitingToCompile,
        "Critical request did not dispatch before lower priorities.");
    const auto priorityInteractivePass = runtime.PrepareForEpoch();
    Require(
        priorityInteractivePass.DrainedRequests == 1 &&
            runtime.Query(priorityInteractive.Value()).State ==
                RuntimeChangeState::Failed &&
            runtime.Query(priorityNormal.Value()).State ==
                RuntimeChangeState::WaitingToCompile,
        "Interactive request did not dispatch after Critical.");
    const auto priorityNormalPass = runtime.PrepareForEpoch();
    Require(
        priorityNormalPass.DrainedRequests == 1 &&
            runtime.Query(priorityNormal.Value()).State ==
                RuntimeChangeState::Failed &&
            runtime.Query(priorityBackground.Value()).State ==
                RuntimeChangeState::WaitingToCompile,
        "Normal request did not dispatch before Background.");
    Require(
        runtime.PrepareForEpoch().DrainedRequests == 1 &&
            runtime.Query(priorityBackground.Value()).State ==
                RuntimeChangeState::Failed,
        "Background request did not dispatch after higher priorities drained.");

    auto agedBackground = deferredInvalid(
        10, RuntimeRequestPriority::Background);
    Require(static_cast<bool>(agedBackground),
            "Could not enqueue the Background aging probe.");
    std::vector<RuntimeChangeTicket> agingInteractive;
    for (std::uint32_t index = 0;
         index < 6 && runtime.Query(agedBackground.Value()).State !=
                          RuntimeChangeState::Failed;
         ++index) {
        auto interactive = deferredInvalid(
            20 + index, RuntimeRequestPriority::Interactive);
        Require(static_cast<bool>(interactive),
                "Could not enqueue sustained Interactive aging load.");
        agingInteractive.push_back(interactive.Value());
        Require(runtime.PrepareForEpoch().DrainedRequests == 1,
                "The aging dispatcher exceeded or missed its fixed epoch quota.");
    }
    Require(
        runtime.Query(agedBackground.Value()).State ==
            RuntimeChangeState::Failed &&
            runtime.Snapshot().OldestQueuedAge <= 6,
        "Background request starved under sustained Interactive load.");
    while (runtime.Snapshot().QueuedRequests != 0) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Could not drain the remaining aging requests.");
    }

    const auto retryOriginalMode = worlds.GetValidationMode(preview);
    const auto retryTargetMode = retryOriginalMode == ValidationMode::Safe
                                     ? ValidationMode::Debug
                                     : ValidationMode::Safe;
    Result<RuntimeChangeTicket> retryParent =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run", "The retry parent was not queued.");
    {
        ScopedRequestDispatchFailure failure;
        retryParent = runtime.SetValidationMode(
            preview,
            retryTargetMode,
            RuntimeRequestOptions{
                RuntimeRequestPriority::Normal,
                true,
                true,
            });
        Require(static_cast<bool>(retryParent),
                "Could not enqueue the automatic retry parent Ticket.");
        const auto failedPass = runtime.PrepareForEpoch();
        const auto parentStatus = runtime.Query(retryParent.Value());
        Require(
            failedPass.FailedRequests == 1 &&
                failedPass.RetriedRequests == 1 &&
                parentStatus.State == RuntimeChangeState::Failed &&
                parentStatus.Failure.has_value() &&
                parentStatus.Failure->Code() ==
                    "runtime.pending_budget_exhausted" &&
                parentStatus.RetryTicket.IsValid() &&
                parentStatus.Attempt == 1 &&
                parentStatus.Priority == RuntimeRequestPriority::Normal,
            "Transient admission failure did not settle the parent and create a child Ticket.");
    }
    const auto retryParentStatus = runtime.Query(retryParent.Value());
    const auto retryChild = retryParentStatus.RetryTicket;
    const auto retryChildBefore = runtime.Query(retryChild);
    Require(
        retryChildBefore.ParentTicket == retryParent.Value() &&
            retryChildBefore.Attempt == 2 &&
            retryChildBefore.Priority == RuntimeRequestPriority::Normal,
        "Automatic retry lost ParentTicket, Attempt, or priority evidence.");
    // A terminal parent's cancel endpoint cannot follow RetryTicket and cancel
    // the newly admitted public request, including from a non-owner thread.
    Result<void> cancelledRetryParent = Result<void>::Success();
    std::thread lateParentCancel([&] { cancelledRetryParent = runtime.Cancel(retryParent.Value()); });
    lateParentCancel.join();
    Require(!cancelledRetryParent &&
                cancelledRetryParent.GetError().Code() == "runtime.ticket_settled" &&
                runtime.Query(retryChild).State == retryChildBefore.State &&
                runtime.Query(retryParent.Value()).RetryTicket == retryChild,
            "Old public cancellation followed or changed the linked retry request.");
    const auto retryChildTerminal = WaitFor(runtime, scheduler, retryChild);
    Require(
        retryChildTerminal.State == RuntimeChangeState::Published &&
            runtime.Query(retryParent.Value()).State ==
                RuntimeChangeState::Failed &&
            runtime.Query(retryParent.Value()).Failure.has_value() &&
            runtime.Query(retryParent.Value()).Failure->Code() ==
                "runtime.pending_budget_exhausted" &&
            worlds.GetValidationMode(preview) == retryTargetMode &&
            runtime.Snapshot().AutomaticRetries >= 1,
        "Successful retry overwrote its parent terminal state or lost the child publication.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not flush retry terminal evidence outside EpochBoundary.");
    const auto retryEvidence = events.Reader().Snapshot();
    const auto retryParentAcceptedRevision = TicketEventRevision(
        retryEvidence, retryParent.Value(), "runtime.change_accepted");
    const auto retryParentTerminalRevision = TicketEventRevision(
        retryEvidence,
        retryParent.Value(),
        "runtime.pending_budget_exhausted");
    const auto retryChildAcceptedRevision = TicketEventRevision(
        retryEvidence, retryChild, "runtime.change_accepted");
    const auto retryChildTerminalRevision = TicketEventRevision(
        retryEvidence, retryChild, "runtime.change_published");
    Require(
        CountTicketEvents(
            retryEvidence,
            retryParent.Value(),
            "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                retryEvidence,
                retryParent.Value(),
                "runtime.pending_budget_exhausted") == 1 &&
            CountTicketEvents(
                retryEvidence,
                retryChild,
                "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                retryEvidence,
                retryChild,
                "runtime.change_published") == 1 &&
            retryParentAcceptedRevision != 0 &&
            retryParentAcceptedRevision < retryParentTerminalRevision &&
            retryChildAcceptedRevision != 0 &&
            retryChildAcceptedRevision < retryChildTerminalRevision,
        "Automatic retry duplicated or lost accepted/terminal evidence.");
    auto retryModeRestore = runtime.SetValidationMode(
        preview, retryOriginalMode);
    Require(
        retryModeRestore &&
            WaitFor(runtime, scheduler, retryModeRestore.Value()).State ==
                RuntimeChangeState::Published,
        "Could not restore the World validation mode after retry testing.");

    Result<RuntimeChangeTicket> provisional =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run", "The provisional request worker did not run.");
    std::thread provisionalWorker([&] {
        provisional = runtime.Install(main, module);
    });
    provisionalWorker.join();
    Require(static_cast<bool>(provisional),
            "A cross-thread install did not create a provisional ticket.");
    const RuntimeChangeTicket forgedProvisional{
        provisional.Value().RequestGeneration, otherModule};
    const auto forgedStatus = runtime.Query(forgedProvisional);
    Result<void> forgedCancellation = Result<void>::Success();
    std::thread forgedCancelWorker([&] {
        forgedCancellation = runtime.Cancel(forgedProvisional);
    });
    forgedCancelWorker.join();
    Require(
        forgedStatus.State == RuntimeChangeState::Failed &&
            forgedStatus.Failure &&
            forgedStatus.Failure->Code() == "runtime.ticket_unknown" &&
            !forgedCancellation &&
            forgedCancellation.GetError().Code() == "runtime.ticket_unknown",
        "A provisional ticket accepted the same generation with a different Module identity.");
    Result<void> provisionalCancellation = Result<void>::Failure(
        "test.not_run", "The provisional cancellation worker did not run.");
    std::thread provisionalCancelWorker([&] {
        provisionalCancellation = runtime.Cancel(provisional.Value());
    });
    provisionalCancelWorker.join();
    Require(provisionalCancellation &&
                runtime.Query(provisional.Value()).State ==
                    RuntimeChangeState::Cancelled,
            "A valid provisional ticket did not cancel before dispatch.");

    auto cancelledInstall = runtime.Install(main, module);
    Require(static_cast<bool>(cancelledInstall),
            "Could not create a direct control-thread ticket for cancellation.");
    const auto queuedCancellationDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(cancelledInstall.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < queuedCancellationDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed while creating a Ready token.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(cancelledInstall.Value()).State ==
                RuntimeChangeState::Queued,
            "The cancellation probe did not reach the queued Ready-token state.");
    Result<void> crossThreadCancellation = Result<void>::Failure(
        "test.not_run", "The cancellation worker did not run.");
    std::thread cancelWorker([&] {
        crossThreadCancellation = runtime.Cancel(cancelledInstall.Value());
    });
    cancelWorker.join();
    Require(static_cast<bool>(crossThreadCancellation),
            "A cross-thread cancellation could not target a control-thread ticket.");
    const auto cancelledStatus = WaitFor(
        runtime, scheduler, cancelledInstall.Value());
    Require(
        cancelledStatus.State == RuntimeChangeState::Cancelled &&
            !worlds.HasModuleBinding(main, module),
        "Cross-thread cancellation did not settle the control-thread transaction.");

    progress.Mark("watch-invalid-observation");
    Write(moduleBinary, "not a dynamic library");
    std::filesystem::last_write_time(
        moduleBinary,
        std::filesystem::file_time_type::clock::now() +
            std::chrono::seconds(1));
    const auto invalidDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (std::chrono::steady_clock::now() < invalidDeadline) {
        Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
                "Scheduler failed while observing an invalid module update.");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    Require(modules.GetCodeGeneration(module) == 1,
            "An invalid watched binary disturbed the active generation.");

    progress.Mark("watch-valid-recovery");
    std::filesystem::copy_file(
        replacementLibrary,
        moduleBinary,
        std::filesystem::copy_options::overwrite_existing);
    std::filesystem::last_write_time(
        moduleBinary,
        std::filesystem::file_time_type::clock::now() +
            std::chrono::seconds(2));
    const auto reloadDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (modules.GetCodeGeneration(module) == 1 &&
           std::chrono::steady_clock::now() < reloadDeadline) {
        Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
                "Scheduler failed during automatic module reload.");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto automaticGeneration = modules.GetCodeGeneration(module);
    if (automaticGeneration <= 1) {
        progress.Mark("watch-recovery-failed");
        // The already-published snapshot is immutable and does not acquire any
        // Manager lock. Its revision/completeness explicitly bounds this evidence.
        if (const auto snapshot = runtime.ReadDiagnosticSnapshot()) {
            const auto json = FormatHostDiagnosticSnapshotJson(*snapshot);
            if (json) std::cerr << "watch snapshot=" << json.Value() << std::endl;
        }
        const auto evidence = events.Reader().Snapshot();
        const auto begin = evidence.Events.size() > 24
            ? evidence.Events.size() - 24 : 0;
        for (auto index = begin; index < evidence.Events.size(); ++index) {
            const auto& event = evidence.Events[index];
            std::cerr << "watch event=" << event.Revision << ' '
                      << event.Code.View() << ' ' << event.Message.View()
                      << std::endl;
        }
    }
    Require(automaticGeneration > 1,
            "A later valid file observation did not recover automatic reload.");

    progress.Mark("resource-registry-contention");
    TraceRuntimeActions = true;
    auto contentionResource = ObserveRuntimeAction("contention.Allocate", [&] {
        return resources.Allocate<ReloadCommitProbe>(
            ModuleGenerationOwner{module, modules.GetCodeGeneration(module)});
    });
    Require(static_cast<bool>(contentionResource),
            "Could not allocate the RuntimeControl reload contention resource.");
    // Keep this existing Busy/cancel-fallback regression genuinely nonempty.
    // The existing C fixture allocates candidate-owned resources during Load.
    struct CandidateResourceEnvironment {
        std::optional<std::string> Previous;
        bool Active = true;
        CandidateResourceEnvironment() {
            if (const auto* value = std::getenv("TYE_TEST_STATELESS_CANDIDATE_RESOURCE")) Previous = value;
            Require(::setenv("TYE_TEST_STATELESS_CANDIDATE_RESOURCE", "1", 1) == 0, "candidate resource fixture setup");
        }
        void Restore() noexcept {
            if (!Active) return;
            if (Previous) static_cast<void>(::setenv("TYE_TEST_STATELESS_CANDIDATE_RESOURCE", Previous->c_str(), 1));
            else static_cast<void>(::unsetenv("TYE_TEST_STATELESS_CANDIDATE_RESOURCE"));
            Active = false;
        }
        ~CandidateResourceEnvironment() { Restore(); }
    } candidateResourceEnvironment;
    auto busyReload = ObserveRuntimeAction("contention.Reload", [&] { return runtime.Reload(module); });
    Require(static_cast<bool>(busyReload),
            "Could not create the RuntimeControl resource-busy reload ticket.");
    const auto busyReadyDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(busyReload.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < busyReadyDeadline) {
        Require(ObserveRuntimeAction("contention.PrepareQueued", [&] { return runtime.PrepareForEpoch(); }).ErrorCode == 0,
                "Runtime preparation failed before the resource-busy boundary.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(busyReload.Value()).State ==
                RuntimeChangeState::Queued,
            "The resource-busy reload did not reach its queued Ready token.");
    candidateResourceEnvironment.Restore();
    Require(resources.CountOwnedBy(runtime.Query(busyReload.Value()).Owner) != 0,
            "Busy/cancel-fallback fixture must contain actual candidate resources");

    Result<void> contentionRelease = Result<void>::Failure(
        "test.not_started", "The contention release did not start.");
    RuntimeAdvanceReport fallbackAdvance;
    std::size_t suppressedCancels = 0;
    {
        // Prepared-quiesce control progress may deliver deferred cancellation
        // inside Run. Suppress exactly this queued ticket during that progress.
        ScopedPublicationCancelSuppression suppression;
        {
            ScopedResourceRegistryBarrier registryBarrier;
            std::thread blocker([&] {
                RuntimeActionObservation observation("contention.worker.Release");
                contentionRelease = resources.Release(contentionResource.Value());
            });
            registryBarrier.WaitUntilLocked();
            auto contentionRun = RunEpoch(runtime, scheduler);
            Require(contentionRun && !contentionRun.Value().CoreFatal && contentionRun.Value().Epochs == 1,
                    "Scheduler failed while rejecting a resource-busy reload.");
            const auto incompleteDiagnostic = ObserveRuntimeAction("contention.ReadDiagnostic", [&] {
                return runtime.ReadDiagnosticSnapshot();
            });
            Require(
                incompleteDiagnostic != nullptr &&
                    !incompleteDiagnostic->Complete &&
                    incompleteDiagnostic->Availability.Resources ==
                        HostDiagnosticAvailability::Unavailable,
                "Resource registry contention blocked the control path or was hidden in a complete diagnostic snapshot.");
            registryBarrier.Release();
            ObserveRuntimeAction("contention.worker.Join", [&] { blocker.join(); });
        }
        Require(static_cast<bool>(contentionRelease) &&
                    modules.GetCodeGeneration(module) == automaticGeneration,
                "Resource contention changed the active module generation.");

        fallbackAdvance = ObserveRuntimeAction("contention.FallbackPrepare", [&] { return runtime.PrepareForEpoch(); });
        suppressedCancels = suppression.Suppressed();
    }
    const auto busyStatus = runtime.Query(busyReload.Value());
    Require(
        fallbackAdvance.ErrorCode == 0 && suppressedCancels == 1 &&
            busyStatus.State == RuntimeChangeState::Failed &&
            busyStatus.Failure.has_value() &&
            busyStatus.Failure->Code() == "runtime.resource_reload_busy" &&
            busyStatus.Failure->Message().find("may submit a new reload") !=
                std::string::npos &&
            runtime.Snapshot().PendingChanges == 0 &&
            modules.GetCodeGeneration(module) == automaticGeneration,
        "RuntimeControl did not attribute and clean a resource-busy reload when Scheduler omitted its cancel callback.");

    progress.Mark("resource-contention-retry-retirement");
    auto retainedReloadDefinition = modules.AcquireDefinition(module);
    Require(static_cast<bool>(retainedReloadDefinition),
            "Could not retain the pre-reload generation Definition.");
    const auto retirementBusyBefore =
        events.Count("module.generation_retirement_busy");
    const auto retirementCompleteBefore =
        events.Count("module.generation_retired");
    auto retryReload = ObserveRuntimeAction("retry.Reload", [&] { return runtime.Reload(module); });
    Require(retryReload &&
                WaitFor(runtime, scheduler, retryReload.Value()).State ==
                    RuntimeChangeState::Published &&
                modules.GetCodeGeneration(module) == automaticGeneration + 2,
            "A resource-busy reload did not release its transaction for a clean retry.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not flush published Ticket evidence.");
    const auto retainedResidents =
        modules.SnapshotResidentGenerations(module);
    Require(retainedResidents.size() == 2 &&
                retainedResidents.front().Owner ==
                    ModuleGenerationOwner{module, automaticGeneration} &&
                retainedResidents.front().State ==
                    ModuleGenerationResidenceState::Retiring &&
                retainedResidents.front().StrongReferences >= 3 &&
                runtime.Query(retryReload.Value()).State ==
                    RuntimeChangeState::Published &&
                events.Count("module.generation_retirement_busy") ==
                    retirementBusyBefore + 1,
            "RuntimeControl physically retired a generation before its retained Definition drained.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                events.Count("module.generation_retirement_busy") ==
                    retirementBusyBefore + 1,
            "A repeated retirement pass duplicated generation-busy evidence.");
    retainedReloadDefinition = decltype(retainedReloadDefinition)::Failure(
        "released", "released");
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not drain the released generation.");
    const auto retiredResidents =
        modules.SnapshotResidentGenerations(module);
    Require(retiredResidents.size() == 1 &&
                retiredResidents.front().Owner.CodeGeneration ==
                    automaticGeneration + 2 &&
                retiredResidents.front().State ==
                    ModuleGenerationResidenceState::Preferred &&
                events.Count("module.generation_retired") ==
                    retirementCompleteBefore + 1,
            "RuntimeControl did not physically retire the old generation after its final reference drained.");
    const auto ticketEvidence = events.Reader().Snapshot();
    const auto invalidFailureEvent = std::find_if(
        ticketEvidence.Events.begin(),
        ticketEvidence.Events.end(),
        [&](const Event& event) {
            return invalidWorldStatus.Failure.has_value() &&
                   event.Code == invalidWorldStatus.Failure->Code() &&
                   HasTicketSubject(event, invalidWorldRequest.Value());
        });
    Require(
        CountTicketEvents(
            ticketEvidence,
            invalidWorldRequest.Value(),
            "runtime.change_accepted") == 1 &&
            invalidFailureEvent != ticketEvidence.Events.end() &&
            invalidFailureEvent->Producer.Origin ==
                DiagnosticOrigin::Kernel &&
            invalidFailureEvent->Level == Severity::RecoverableError &&
            CountTicketEvents(
                ticketEvidence,
                provisional.Value(),
                "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                ticketEvidence,
                provisional.Value(),
                "runtime.change_cancelled") == 1 &&
            CountTicketEvents(
                ticketEvidence,
                retryReload.Value(),
                "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                ticketEvidence,
                retryReload.Value(),
                "runtime.change_published") == 1,
        "RuntimeControl did not emit one accepted and one public-Ticket terminal event.");
    const auto reloadPublished = std::find_if(
        ticketEvidence.Events.begin(),
        ticketEvidence.Events.end(),
        [&](const Event& event) {
            return event.Code == "runtime.change_published" &&
                   HasTicketSubject(event, retryReload.Value());
        });
    Require(reloadPublished != ticketEvidence.Events.end() &&
                reloadPublished->Phase == DiagnosticPhase::EpochBoundary &&
                std::any_of(
                    reloadPublished->Subjects.begin(),
                    reloadPublished->Subjects.end(),
                    [&](const DiagnosticSubject& subject) {
                        return subject.Kind ==
                                   abi::DiagnosticSubjectKind::Module &&
                               subject.Trust ==
                                   DiagnosticSubjectTrust::HostVerified &&
                               subject.Values[0] ==
                                   abi::EncodeDiagnosticHandle(module) &&
                               subject.Values[1] == automaticGeneration + 2;
                    }) &&
                std::none_of(
                    reloadPublished->Subjects.begin(),
                    reloadPublished->Subjects.end(),
                    [](const DiagnosticSubject& subject) {
                        return subject.Kind ==
                            abi::DiagnosticSubjectKind::World;
                    }),
            "A module-level reload invented World ownership in Ticket evidence.");

    auto install = runtime.Install(main, module);
    auto otherInstall = runtime.Install(preview, otherModule);
    Require(install && otherInstall &&
                !worlds.HasModuleBinding(main, module) &&
                !worlds.HasModuleBinding(preview, otherModule),
            "Parallel World installations changed active state before publication.");
    const auto installed = WaitFor(runtime, scheduler, install.Value());
    const auto otherInstalled =
        WaitFor(runtime, scheduler, otherInstall.Value());
    RequireRuntimeState(
        installed.State == RuntimeChangeState::Published &&
            worlds.HasModuleBinding(main, module),
        "The primary World installation did not rebase and publish.",
        runtime,
        worlds,
        install.Value(),
        main,
        module);
    RequireRuntimeState(
        otherInstalled.State == RuntimeChangeState::Published &&
            worlds.HasModuleBinding(preview, otherModule),
        "The independent World installation did not rebase and publish.",
        runtime,
        worlds,
        otherInstall.Value(),
        preview,
        otherModule);

    progress.Mark("publication-visibility-barrier");
    const auto rollForwardOwner = worlds.ModuleBindingOwner(main, module);
    const auto rollForwardGraph = scheduler.Snapshot().GraphGeneration;
    async_task_group_runtime_test::FailNextQuiesceCommit();
    auto rollForwardReload = ObserveRuntimeAction("roll-forward.Reload", [&] { return runtime.Reload(module); });
    Require(static_cast<bool>(rollForwardReload),
            "Could not request the Commit-blocked roll-forward reload.");
    const auto rollForwardDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(rollForwardReload.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < rollForwardDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Could not queue the Commit-blocked roll-forward reload.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(rollForwardReload.Value()).State ==
                RuntimeChangeState::Queued,
            "The Commit-blocked roll-forward reload did not reach its Ready token.");

    PublicationVisibilityBarrier visibilityBarrier;
    ActivePublicationVisibilityBarrier = &visibilityBarrier;
    scheduler_test::SetPublicationOwnerClaimedHook(
        &BlockAfterPublicationOwnerApply);
    ModuleGenerationOwner observedWorldOwner;
    ModuleGenerationOwner observedCapabilityOwner;
    std::uint64_t observedModuleGeneration = 0;
    std::uint64_t observedGraphGeneration = 0;
    std::jthread visibilityReader([&] {
        visibilityBarrier.OwnerApplied.wait();
        observedModuleGeneration = modules.GetCodeGeneration(module);
        observedWorldOwner = worlds.ModuleBindingOwner(main, module);
        auto capability = modules.AcquireCapability<RuntimeModuleFixtureApi>();
        if (capability) {
            observedCapabilityOwner = capability.Value().Owner();
        }
        observedGraphGeneration = scheduler.Snapshot().GraphGeneration;
        visibilityBarrier.ReaderReturned.store(true, std::memory_order_release);
    });
    std::jthread visibilityRelease([&] {
        visibilityBarrier.OwnerApplied.wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        visibilityBarrier.ReaderReturnedBeforeRelease.store(
            visibilityBarrier.ReaderReturned.load(std::memory_order_acquire),
            std::memory_order_release);
        visibilityBarrier.ReleaseOwnerApply.count_down();
    });
    auto rollForwardRun = RunEpoch(runtime, scheduler);
    scheduler_test::SetPublicationOwnerClaimedHook(nullptr);
    ActivePublicationVisibilityBarrier = nullptr;
    visibilityRelease.join();
    visibilityReader.join();
    Require(
        !visibilityBarrier.ReaderReturnedBeforeRelease.load(
            std::memory_order_acquire),
        "A concurrent reader observed owner state before the Scheduler publication registry became visible.");
    Require(static_cast<bool>(rollForwardRun),
            "The Commit-blocked roll-forward Epoch failed.");
    const auto rollForwardStatus = runtime.Query(rollForwardReload.Value());
    const auto publishedOwner = worlds.ModuleBindingOwner(main, module);
    Require(
        rollForwardStatus.State == RuntimeChangeState::Published &&
            rollForwardStatus.RetirementBlocked &&
            rollForwardStatus.RetirementBlockerCount == 1 &&
            rollForwardStatus.RetirementBlockers[0].Kind ==
                RuntimeRetirementParticipantKind::WorkerArena &&
            std::string_view(
                rollForwardStatus.RetirementBlockers[0].Error.Code) ==
                "async.test_task_group_quiesce_commit_blocked" &&
            modules.GetCodeGeneration(module) ==
                rollForwardOwner.CodeGeneration + 1 &&
            publishedOwner == ModuleGenerationOwner{
                                  module,
                                  rollForwardOwner.CodeGeneration + 1} &&
            scheduler.Snapshot().GraphGeneration > rollForwardGraph &&
            observedModuleGeneration == rollForwardOwner.CodeGeneration + 1 &&
            observedWorldOwner == publishedOwner &&
            observedCapabilityOwner == publishedOwner &&
            observedGraphGeneration > rollForwardGraph,
        "A sealed reload did not roll Module, World, and Execution visibility forward together: state=" +
            std::to_string(static_cast<unsigned>(rollForwardStatus.State)) +
            ", retirementBlocked=" +
            std::to_string(rollForwardStatus.RetirementBlocked) +
            ", module=" + std::to_string(observedModuleGeneration) +
            ", expectedModule=" +
            std::to_string(rollForwardOwner.CodeGeneration + 1) +
            ", world=" + std::to_string(observedWorldOwner.CodeGeneration) +
            ", publishedWorld=" +
            std::to_string(publishedOwner.CodeGeneration) +
            ", capability=" +
            std::to_string(observedCapabilityOwner.CodeGeneration) +
            ", graph=" + std::to_string(observedGraphGeneration) +
            ", previousGraph=" + std::to_string(rollForwardGraph));
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                !runtime.Query(rollForwardReload.Value()).RetirementBlocked &&
                worlds.ModuleBindingOwner(main, module) == publishedOwner &&
                modules.GetCodeGeneration(module) ==
                    publishedOwner.CodeGeneration,
            "The retirement retry changed a visibility identity or left the Published Ticket blocked.");

    const auto sealedOriginalMode = worlds.GetValidationMode(main);
    const auto sealedTargetMode = sealedOriginalMode == ValidationMode::Debug
                                      ? ValidationMode::Safe
                                      : ValidationMode::Debug;
    const auto sealedGraph = scheduler.Snapshot().GraphGeneration;
    auto sealedPublication = runtime.SetValidationMode(main, sealedTargetMode);
    Require(static_cast<bool>(sealedPublication),
            "Could not request the post-seal cancellation publication.");
    const auto sealedDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(sealedPublication.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < sealedDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Could not queue the post-seal cancellation publication.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(sealedPublication.Value()).State ==
                RuntimeChangeState::Queued,
            "The post-seal cancellation publication did not reach its Ready token.");
    scheduler_test::SetPublicationOwnerClaimedHook(
        &BlockAfterPublicationOwnerClaim);
    Result<void> lateCancellation = Result<void>::Failure(
        "test.not_run", "The post-seal cancellation worker did not run.");
    std::thread lateCancelWorker([&] {
        PublicationOwnerClaimed.wait();
        lateCancellation = runtime.Cancel(sealedPublication.Value());
        ReleasePublicationOwnerClaim.count_down();
    });
    auto sealedRun = RunEpoch(runtime, scheduler);
    lateCancelWorker.join();
    scheduler_test::SetPublicationOwnerClaimedHook(nullptr);
    Require(sealedRun && lateCancellation &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                runtime.Query(sealedPublication.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.GetValidationMode(main) == sealedTargetMode &&
                scheduler.Snapshot().GraphGeneration > sealedGraph,
            "A cancellation arriving after the publication seal rolled back an authoritative visibility swap.");
    Result<void> settledCancellation = Result<void>::Success();
    std::thread settledCancellationWorker([&] {
        settledCancellation = runtime.Cancel(install.Value());
    });
    settledCancellationWorker.join();
    Require(!settledCancellation &&
                settledCancellation.GetError().Code() ==
                    "runtime.ticket_settled" &&
                runtime.Query(install.Value()).State ==
                    RuntimeChangeState::Published,
            "Cancellation overwrote a publication that had already won its claim.");
    Require(!runtime.RequestUnload(module),
            "RuntimeControl allowed an installed module to unload.");

    auto uninstall = runtime.Uninstall(main, module);
    auto otherUninstall = runtime.Uninstall(preview, otherModule);
    Require(
        static_cast<bool>(uninstall),
        uninstall
            ? "The primary World uninstall was not accepted."
            : "The primary World uninstall was rejected: " +
                  std::string(uninstall.GetError().Code()) + ": " +
                  std::string(uninstall.GetError().Message()));
    Require(
        static_cast<bool>(otherUninstall),
        otherUninstall
            ? "The independent World uninstall was not accepted."
            : "The independent World uninstall was rejected: " +
                  std::string(otherUninstall.GetError().Code()) + ": " +
                  std::string(otherUninstall.GetError().Message()));
    Require(worlds.HasModuleBinding(main, module) &&
                worlds.HasModuleBinding(preview, otherModule),
            "Parallel World uninstalls changed active state before publication.");
    progress.Mark("parallel-uninstall");
    TraceRuntimeActions = true;
    const auto uninstalled = WaitFor(runtime, scheduler, uninstall.Value());
    const auto otherUninstalled =
        WaitFor(runtime, scheduler, otherUninstall.Value());
    RequireRuntimeState(
        uninstalled.State == RuntimeChangeState::Published &&
            !worlds.HasModuleBinding(main, module),
        "The primary World uninstall did not publish.",
        runtime,
        worlds,
        uninstall.Value(),
        main,
        module);
    RequireRuntimeState(
        otherUninstalled.State == RuntimeChangeState::Published &&
            !worlds.HasModuleBinding(preview, otherModule),
        "The independent World uninstall did not rebase and publish.",
        runtime,
        worlds,
        otherUninstall.Value(),
        preview,
        otherModule);

    // A module reload cannot be safely rebuilt after an unrelated World
    // publication expands the shared partition.  Keep the reload candidate
    // queued first, then publish the lower-ordered main-World candidate so the
    // module candidate is deterministically superseded rather than left in a
    // retry loop.  The active module generation and preview binding must stay
    // intact when RuntimeControl rejects the stale module candidate.
    // Both Worlds must use StableSerialize before either candidate is built;
    // otherwise the shared read/write pair is rejected before the closure can
    // become stale.
    auto moduleStaleMainRelease = runtime.SetValidationMode(
        main, ValidationMode::Release);
    auto moduleStalePreviewRelease = runtime.SetValidationMode(
        preview, ValidationMode::Release);
    Require(moduleStaleMainRelease && moduleStalePreviewRelease &&
                WaitFor(runtime, scheduler, moduleStaleMainRelease.Value()).State ==
                    RuntimeChangeState::Published &&
                WaitFor(runtime, scheduler, moduleStalePreviewRelease.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not establish the Release baselines for module stale testing.");
    auto moduleStaleInstall = runtime.Install(preview, module);
    Require(moduleStaleInstall &&
                WaitFor(runtime, scheduler, moduleStaleInstall.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.HasModuleBinding(preview, module),
            "Could not install the module stale fixture in the preview World.");
    const auto moduleStaleGeneration = modules.GetCodeGeneration(module);
    auto moduleStaleResource = resources.Allocate<ReloadCommitProbe>(
        ModuleGenerationOwner{
            otherModule,
            modules.GetCodeGeneration(otherModule)});
    Require(static_cast<bool>(moduleStaleResource),
            "Could not allocate the module-stale Resource.");
    auto moduleStalePreviewHost = worlds.GetWorldSystemHost(preview);
    auto moduleStaleMainHost = worlds.GetWorldSystemHost(main);
    Require(moduleStalePreviewHost != nullptr && moduleStaleMainHost != nullptr,
            "The module stale fixture Worlds have no SystemHost.");
    auto moduleStalePreviewUpdate = moduleStalePreviewHost->BeginUpdate();
    auto moduleStalePreviewCommand =
        moduleStalePreviewUpdate.Bind<PublicationAccessCommand>(
            CommandSpec{.Name = "Runtime.Publication.Module.Reload"},
            &resources,
            moduleStaleResource.Value(),
            CommandAccessMode::Write,
            "runtime-publication-module-reload");
    Require(moduleStalePreviewCommand && moduleStalePreviewUpdate.Commit(),
            "Could not stage the module reload resource access.");

    auto moduleStaleMainUpdate = moduleStaleMainHost->BeginUpdate();
    auto moduleStaleMainCommand =
        moduleStaleMainUpdate.Bind<PublicationAccessCommand>(
            CommandSpec{.Name = "Runtime.Publication.Module.Intervening"},
            &resources,
            moduleStaleResource.Value(),
            CommandAccessMode::Read,
            "runtime-publication-module-intervening");
    Require(moduleStaleMainCommand && moduleStaleMainUpdate.Commit(),
            "Could not stage the intervening World resource access.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident reload coupling binding");
    // Queue an independent World-only install first. The module reload is
    // compiled against the same coupled resource set and must be rejected as
    // stale once this publication wins the boundary.
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not drain the prior module retirement before stale testing.");
    auto moduleStaleIntervening = runtime.Install(main, otherModule);
    if (!moduleStaleIntervening) {
        throw std::runtime_error(
            "Could not create the intervening World installation ticket: " +
            std::string(moduleStaleIntervening.GetError().Code()) + ": " +
            std::string(moduleStaleIntervening.GetError().Message()));
    }
    const auto moduleStaleInterveningQueueDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(moduleStaleIntervening.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < moduleStaleInterveningQueueDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed before the intervening World installation queued.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(moduleStaleIntervening.Value()).State ==
                RuntimeChangeState::Queued,
            "The intervening World installation did not become queued.");

    auto moduleStaleReload = ObserveRuntimeAction("stale.Reload", [&] { return runtime.Reload(module); });
    Require(static_cast<bool>(moduleStaleReload),
            "Could not create the module-candidate stale reload ticket.");
    const auto moduleStaleInterveningDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (runtime.Query(moduleStaleIntervening.Value()).State !=
               RuntimeChangeState::ReadyToPublish &&
           runtime.Query(moduleStaleIntervening.Value()).State !=
               RuntimeChangeState::Queued &&
           std::chrono::steady_clock::now() < moduleStaleInterveningDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed while staging the module stale interleave.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto moduleStaleInterveningStatus =
        runtime.Query(moduleStaleIntervening.Value());
    Require(moduleStaleInterveningStatus.State ==
                RuntimeChangeState::ReadyToPublish ||
                moduleStaleInterveningStatus.State == RuntimeChangeState::Queued,
            "The intervening World installation did not remain ready.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
            "Scheduler failed while publishing the module stale interleave.");
    const auto moduleStaleInterveningPublished =
        runtime.Query(moduleStaleIntervening.Value());
    if (moduleStaleInterveningPublished.State != RuntimeChangeState::Published) {
        const auto reloadAtInterleave = runtime.Query(moduleStaleReload.Value());
        throw std::runtime_error(
            "The intervening World installation did not win its boundary claim (state=" +
            std::to_string(static_cast<unsigned>(moduleStaleInterveningPublished.State)) +
            ", failure=" +
            (moduleStaleInterveningPublished.Failure
                 ? std::string(moduleStaleInterveningPublished.Failure->Code())
                 : std::string("none")) +
            "; reload_state=" +
            std::to_string(static_cast<unsigned>(reloadAtInterleave.State)) +
            ", reload_failure=" +
            (reloadAtInterleave.Failure ? std::string(reloadAtInterleave.Failure->Code())
                                         : std::string("none")) +
            ")");
    }
    Require(runtime.Query(moduleStaleReload.Value()).State !=
                RuntimeChangeState::Published,
            "The module reload unexpectedly published before stale handling.");

    RuntimeChangeStatus moduleStaleStatus;
    const auto moduleStaleFailureDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < moduleStaleFailureDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed while settling the stale module candidate.");
        moduleStaleStatus = runtime.Query(moduleStaleReload.Value());
        if (moduleStaleStatus.State == RuntimeChangeState::Failed ||
            moduleStaleStatus.State == RuntimeChangeState::Cancelled ||
            moduleStaleStatus.State == RuntimeChangeState::Published) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!(moduleStaleStatus.State == RuntimeChangeState::Failed &&
          moduleStaleStatus.Failure.has_value() &&
          moduleStaleStatus.Failure->Code() ==
              "runtime.publication_closure_stale" &&
          modules.GetCodeGeneration(module) == moduleStaleGeneration &&
          worlds.HasModuleBinding(preview, module))) {
        throw std::runtime_error(
            "A stale ModuleCandidate was not rejected with its active generation intact (state=" +
            std::to_string(static_cast<unsigned>(moduleStaleStatus.State)) +
            ", failure=" +
            (moduleStaleStatus.Failure ? std::string(moduleStaleStatus.Failure->Code())
                                        : std::string("none")) +
            ", generation=" + std::to_string(modules.GetCodeGeneration(module)) +
            ", binding=" +
            (worlds.HasModuleBinding(preview, module) ? std::string("present")
                                                       : std::string("absent")) +
            ")");
    }
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not flush stale ModuleCandidate evidence.");
    const auto moduleStaleEvidence = events.Reader().Snapshot();
    Require(
        CountTicketEvents(
            moduleStaleEvidence,
            moduleStaleReload.Value(),
            "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                moduleStaleEvidence,
                moduleStaleReload.Value(),
                "runtime.publication_rebased") == 0 &&
            CountTicketEvents(
                moduleStaleEvidence,
                moduleStaleReload.Value(),
                "runtime.publication_closure_stale") == 1,
        "A stale ModuleCandidate did not retain one accepted and one terminal diagnostic.");

    auto moduleStalePreviewCleanup = moduleStalePreviewHost->BeginUpdate();
    auto moduleStaleMainCleanup = moduleStaleMainHost->BeginUpdate();
    Require(moduleStalePreviewCleanup.Remove(moduleStalePreviewCommand.Value()) &&
                moduleStaleMainCleanup.Remove(moduleStaleMainCommand.Value()) &&
                moduleStalePreviewCleanup.Commit() &&
                moduleStaleMainCleanup.Commit(),
            "Could not remove the module stale fixture commands.");
    auto moduleStaleInterveningCleanup =
        runtime.Uninstall(main, otherModule);
    Require(moduleStaleInterveningCleanup &&
                WaitFor(
                    runtime,
                    scheduler,
                    moduleStaleInterveningCleanup.Value()).State ==
                    RuntimeChangeState::Published &&
                !worlds.HasModuleBinding(main, otherModule),
            "Could not clean up the intervening World installation.");
    auto moduleStaleUninstall = runtime.Uninstall(preview, module);
    Require(moduleStaleUninstall &&
                WaitFor(runtime, scheduler, moduleStaleUninstall.Value()).State ==
                    RuntimeChangeState::Published &&
                !worlds.HasModuleBinding(preview, module),
            "Could not clean up the stale module fixture installation.");
    auto moduleStaleModeCleanup = runtime.SetValidationMode(main, ValidationMode::Debug);
    auto moduleStalePreviewModeCleanup = runtime.SetValidationMode(
        preview, ValidationMode::Debug);
    Require(moduleStaleModeCleanup && moduleStalePreviewModeCleanup &&
                WaitFor(runtime, scheduler, moduleStaleModeCleanup.Value()).State ==
                    RuntimeChangeState::Published &&
                WaitFor(runtime, scheduler, moduleStalePreviewModeCleanup.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not restore World validation modes after stale testing.");
    Require(static_cast<bool>(resources.Release(moduleStaleResource.Value())),
            "Could not release the module-stale Resource.");

    auto overlappingInstall = runtime.Install(main, module);
    auto overlappingOtherInstall = runtime.Install(main, otherModule);
    Require(overlappingInstall && overlappingOtherInstall,
            "Overlapping World installations were not accepted as separate module changes.");
    Require(WaitFor(runtime, scheduler, overlappingInstall.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.Get(main)->State != WorldState::Running,
            "The first overlapping publication resumed its shared Scope too early.");
    Require(WaitFor(runtime, scheduler, overlappingOtherInstall.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.Get(main)->State != WorldState::Running &&
                worlds.HasModuleBinding(main, module) &&
                worlds.HasModuleBinding(main, otherModule),
            "The overlapping candidate was not rebuilt from the latest World baseline.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)) &&
                worlds.Get(main)->State == WorldState::Running,
            "The final shared Scope hold was not released during deferred retirement.");

    const auto independentGraph = scheduler.Snapshot().GraphGeneration;
    const auto independentGeneration = modules.GetCodeGeneration(module);
    auto independentReload = ObserveRuntimeAction("independent.Reload", [&] { return runtime.Reload(module); });
    auto independentValidation = runtime.SetValidationMode(
        preview, ValidationMode::Safe);
    Require(independentReload && independentValidation,
            "Could not create independent reload and World validation changes.");
    const auto independentDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while ((runtime.Query(independentReload.Value()).State !=
                RuntimeChangeState::Queued ||
            runtime.Query(independentValidation.Value()).State !=
                RuntimeChangeState::Queued) &&
           std::chrono::steady_clock::now() < independentDeadline) {
        Require(runtime.PrepareForEpoch().ErrorCode == 0,
                "Runtime preparation failed for independent publications.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Query(independentReload.Value()).State ==
                    RuntimeChangeState::Queued &&
                runtime.Query(independentValidation.Value()).State ==
                    RuntimeChangeState::Queued,
            "Independent Runtime changes did not become queued together.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)) &&
                runtime.Query(independentReload.Value()).State ==
                    RuntimeChangeState::Published &&
                runtime.Query(independentValidation.Value()).State ==
                    RuntimeChangeState::Published &&
                modules.GetCodeGeneration(module) ==
                    independentGeneration + 2 &&
                worlds.GetValidationMode(preview) == ValidationMode::Safe &&
                scheduler.Snapshot().GraphGeneration ==
                    independentGraph + 1,
            "Independent Runtime closures did not publish as one unified Epoch view.");

    auto overlappingUninstall = runtime.Uninstall(main, module);
    auto overlappingOtherUninstall = runtime.Uninstall(main, otherModule);
    Require(overlappingUninstall && overlappingOtherUninstall,
            "Overlapping World uninstalls were not accepted.");
    Require(WaitFor(runtime, scheduler, overlappingUninstall.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.Get(main)->State != WorldState::Running,
            "The first overlapping uninstall resumed its shared Scope too early.");
    Require(WaitFor(runtime, scheduler, overlappingOtherUninstall.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.Get(main)->State != WorldState::Running &&
                !worlds.HasModuleBinding(main, module) &&
                !worlds.HasModuleBinding(main, otherModule),
            "Overlapping uninstalls did not rebuild and publish cleanly.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)) &&
                worlds.Get(main)->State == WorldState::Running,
            "Deferred uninstall retirement did not release the shared Scope.");

    auto staticInstall = runtime.InstallStatic(module);
    Require(staticInstall && !worlds.HasStaticModuleBinding(module),
            "Static installation changed active state before publication.");
    Require(WaitFor(runtime, scheduler, staticInstall.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.HasStaticModuleBinding(module),
            "Static installation did not publish.");
    auto mixedScopeWorldInstall = runtime.Install(main, module);
    Require(
        mixedScopeWorldInstall &&
            WaitFor(runtime, scheduler, mixedScopeWorldInstall.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install the mixed Static/World blocker fixture.");
    auto mixedScopeDefinition = modules.AcquireDefinition(module);
    Require(static_cast<bool>(mixedScopeDefinition),
            "Could not acquire the mixed Static/World blocker generation.");
    const auto mixedScopeOwner = mixedScopeDefinition.Value().Owner();
    const auto staticAsyncScope =
        MakeStaticAsyncScopeIdentity(mixedScopeOwner);
    const auto worldAsyncScope = AsyncScopeIdentity::World(main);
    auto mixedWorldControl = worlds.AttachLocalControl(
        main,
        OpaqueControlRequest{
            mixedScopeOwner,
            mixedScopeDefinition.Value().ResourceHost(),
            DestroyQuiesceDescriptor(),
            mixedScopeDefinition.Value().CodeLifetime(),
        });
    auto mixedStaticControl = worlds.AttachStaticControl(
        OpaqueControlRequest{
            mixedScopeOwner,
            mixedScopeDefinition.Value().ResourceHost(),
            StaticDestroyQuiesceDescriptor(),
            mixedScopeDefinition.Value().CodeLifetime(),
        });
    Require(
        mixedWorldControl && mixedStaticControl &&
            worlds.ModuleBindingOwner(main, module) == mixedScopeOwner &&
            worlds.StaticModuleBindingOwner(module) == mixedScopeOwner,
        "Could not attach both mixed Static/World blocker participants.");
    mixedScopeDefinition = decltype(mixedScopeDefinition)::Failure(
        "released", "released");

    const auto hasMixedScopeBlocker = [&](
                                          const RuntimeChangeStatus& status,
                                          AsyncScopeIdentity scope) {
        return std::count_if(
                   status.RetirementBlockers.begin(),
                   status.RetirementBlockers.begin() +
                       status.RetirementBlockerCount,
                   [&](const auto& blocker) {
                       return blocker.Kind ==
                                  RuntimeRetirementParticipantKind::Control &&
                              blocker.Owner == mixedScopeOwner &&
                              blocker.Scope == scope &&
                              std::string_view(blocker.Error.Code) ==
                                  "test.destroy_control_commit_busy";
                   }) == 1;
    };
    DestroyQuiesceControl::RejectCommit.store(
        true, std::memory_order_release);
    auto mixedScopeReload = ObserveRuntimeAction("mixed-scope.Reload", [&] { return runtime.Reload(module); });
    Require(static_cast<bool>(mixedScopeReload),
            "Could not request the mixed Static/World blocker reload.");
    progress.Mark("mixed-scope-publication");
    const auto mixedScopeStatus = WaitFor(
        runtime, scheduler, mixedScopeReload.Value());
    progress.Mark("mixed-scope-reload-settled");
    Require(
        mixedScopeStatus.State == RuntimeChangeState::Published &&
            mixedScopeStatus.RetirementBlocked &&
            hasMixedScopeBlocker(mixedScopeStatus, staticAsyncScope) &&
            hasMixedScopeBlocker(mixedScopeStatus, worldAsyncScope),
        "A global reload did not retain distinct Static and World blocker scope evidence.");
    Require(
        runtime.PrepareForEpoch().ErrorCode == 0 &&
            runtime.Query(mixedScopeReload.Value()).RetirementBlocked,
        "Could not publish the mixed Static/World retirement evidence snapshot.");
    const auto mixedScopeDiagnostic = runtime.ReadDiagnosticSnapshot();
    const auto mixedScopeDiagnosticTicket = std::find_if(
        mixedScopeDiagnostic->Tickets.begin(),
        mixedScopeDiagnostic->Tickets.end(),
        [&](const auto& record) {
            return record.Ticket == mixedScopeReload.Value();
        });
    Require(
        mixedScopeDiagnosticTicket != mixedScopeDiagnostic->Tickets.end() &&
            hasMixedScopeBlocker(
                mixedScopeDiagnosticTicket->Status, staticAsyncScope) &&
            hasMixedScopeBlocker(
                mixedScopeDiagnosticTicket->Status, worldAsyncScope),
        "The Host diagnostic snapshot lost mixed Static/World blocker scope evidence.");
    const auto mixedScopeJson = FormatHostDiagnosticSnapshotJson(
        *mixedScopeDiagnostic);
    Require(
        mixedScopeJson &&
            mixedScopeJson.Value().find(
                "\"scopeKind\":" + std::to_string(
                    static_cast<std::uint8_t>(AsyncScopeKind::Static))) !=
                std::string::npos &&
            mixedScopeJson.Value().find(
                "\"scopeKind\":" + std::to_string(
                    static_cast<std::uint8_t>(AsyncScopeKind::World))) !=
                std::string::npos &&
            mixedScopeJson.Value().find(
                "\"scopeIdentity\":" +
                std::to_string(staticAsyncScope.Identity)) !=
                std::string::npos &&
            mixedScopeJson.Value().find(
                "\"scopeIdentity\":" +
                std::to_string(worldAsyncScope.Identity)) !=
                std::string::npos,
        "The JSON diagnostic lost mixed Static/World blocker scope evidence.");
    DestroyQuiesceControl::RejectCommit.store(
        false, std::memory_order_release);
    Require(
        runtime.PrepareForEpoch().ErrorCode == 0 &&
            !runtime.Query(mixedScopeReload.Value()).RetirementBlocked,
        "The mixed Static/World blocker retirement did not recover.");

    auto mixedScopeWorldUninstall = runtime.Uninstall(main, module);
    Require(
        mixedScopeWorldUninstall &&
            WaitFor(
                runtime,
                scheduler,
                mixedScopeWorldUninstall.Value()).State ==
                RuntimeChangeState::Published &&
            !worlds.HasModuleBinding(main, module),
        "Could not remove the mixed World blocker fixture.");
    progress.Mark("mixed-scope-world-uninstalled");
    auto staticUninstall = runtime.UninstallStatic(module);
    Require(staticUninstall && worlds.HasStaticModuleBinding(module),
            "Static uninstall changed active state before publication.");
    Require(WaitFor(runtime, scheduler, staticUninstall.Value()).State ==
                    RuntimeChangeState::Published &&
                !worlds.HasStaticModuleBinding(module),
            "Static uninstall did not publish.");
    progress.Mark("mixed-scope-static-uninstalled");

    auto sharedCapabilityInstallA = runtime.Install(main, module);
    Require(
        sharedCapabilityInstallA &&
            WaitFor(runtime, scheduler, sharedCapabilityInstallA.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install the first shared-Capability scoped reload fixture.");
    auto sharedCapabilityInstallB = runtime.Install(preview, module);
    Require(
        sharedCapabilityInstallB &&
            WaitFor(runtime, scheduler, sharedCapabilityInstallB.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install the shared-Capability scoped reload fixtures.");
    progress.Mark("shared-capability-providers-installed");
    auto sharedConsumerInstallA = runtime.Install(main, otherModule);
    Require(static_cast<bool>(sharedConsumerInstallA),
            "Could not accept Consumer C's World A install.");
    const auto sharedConsumerStatusA =
        WaitFor(runtime, scheduler, sharedConsumerInstallA.Value());
    RequireRuntimeState(
        sharedConsumerStatusA.State == RuntimeChangeState::Published,
        "Could not install Consumer C in World A.",
        runtime,
        worlds,
        sharedConsumerInstallA.Value(),
        main,
        otherModule);
    progress.Mark("shared-capability-first-consumer-installed");
    const auto sharedProviderOwner =
        worlds.ModuleBindingOwner(main, module);
    const auto sharedConsumerOwner =
        worlds.ModuleBindingOwner(main, otherModule);
    Require(sharedProviderOwner.IsValid() && sharedConsumerOwner.IsValid() &&
                worlds.ModuleBindingOwner(preview, module) ==
                    sharedProviderOwner,
            "The shared-Capability fixtures did not start on exact common generations.");
    auto sharedConsumerHostA = std::make_unique<WorldCommandSystemHost>(
        "Runtime.CrossModuleConsumer.Shared.A", sharedConsumerOwner);
    auto sharedConsumerHostB = std::make_unique<WorldCommandSystemHost>(
        "Runtime.CrossModuleConsumer.Shared.B", sharedConsumerOwner);
    Require(sharedConsumerHostA->ProvideContext(modules.Capabilities()) &&
                sharedConsumerHostB->ProvideContext(modules.Capabilities()) &&
                sharedConsumerHostA->Connect(
                *worlds.GetWorldSystemHost(main)) &&
                sharedConsumerHostB->Connect(
                    *worlds.GetWorldSystemHost(preview)),
            "Could not connect the shared-Capability Consumer Hosts.");
    std::int32_t sharedObservedA = 0;
    std::int32_t sharedObservedB = 0;
    ModuleGenerationOwner sharedBoundA;
    ModuleGenerationOwner sharedBoundB;
    std::uint64_t sharedRevisionA = 0;
    std::uint64_t sharedRevisionB = 0;
    Error sharedBindFailureA;
    Error sharedBindFailureB;
    auto sharedCommandsA = sharedConsumerHostA->BeginUpdate();
    auto sharedCommandA = sharedCommandsA.Bind<CrossModuleCapabilityCommand>(
        {.Name = "Runtime.CrossModuleCapability.Shared.A"},
        &sharedObservedA,
        &sharedBoundA,
        &sharedRevisionA,
        &sharedBindFailureA);
    auto sharedCommandsB = sharedConsumerHostB->BeginUpdate();
    auto sharedCommandB = sharedCommandsB.Bind<CrossModuleCapabilityCommand>(
        {.Name = "Runtime.CrossModuleCapability.Shared.B"},
        &sharedObservedB,
        &sharedBoundB,
        &sharedRevisionB,
        &sharedBindFailureB);
    Require(sharedCommandA && sharedCommandB && sharedCommandsA.Commit() &&
                sharedCommandsB.Commit(),
            "Could not stage the actual shared-Capability Consumer Commands.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident shared Capability binding");
    auto sharedConsumerInstallB = runtime.Install(preview, otherModule);
    Require(static_cast<bool>(sharedConsumerInstallB),
            "Could not accept Consumer C's World B install.");
    const auto sharedConsumerStatusB =
        WaitFor(runtime, scheduler, sharedConsumerInstallB.Value());
    RequireRuntimeState(
        sharedConsumerStatusB.State == RuntimeChangeState::Published &&
            worlds.ModuleBindingOwner(preview, otherModule) ==
                sharedConsumerOwner,
        "Could not install Consumer C in World B.",
        runtime,
        worlds,
        sharedConsumerInstallB.Value(),
        preview,
        otherModule);
    progress.Mark("shared-command-execution");
    const auto sharedCommandPublishedRun = RunEpoch(runtime, scheduler);
    if (!sharedCommandPublishedRun) {
        throw std::runtime_error(
            "Shared-Capability Consumer execution failed: " +
            std::string(sharedCommandPublishedRun.GetError().Code()) + ": " +
            std::string(sharedCommandPublishedRun.GetError().Message()));
    }
    if (sharedBoundA != sharedProviderOwner ||
        sharedBoundB != sharedProviderOwner || sharedRevisionA == 0 ||
        sharedRevisionA != sharedRevisionB) {
        throw std::runtime_error(
            "The independent Consumer did not bind both Worlds to Provider " +
            std::to_string(sharedProviderOwner.Module.Index) + ":" +
            std::to_string(sharedProviderOwner.CodeGeneration) +
            " (A=" + std::to_string(sharedBoundA.Module.Index) + ":" +
            std::to_string(sharedBoundA.CodeGeneration) + ", B=" +
            std::to_string(sharedBoundB.Module.Index) + ":" +
            std::to_string(sharedBoundB.CodeGeneration) + ").");
    }
    const auto rejectedSharedCapabilityReload = ObserveRuntimeAction("shared-capability.Reload", [&] { return runtime.Reload(main, module); });
    Require(
        !rejectedSharedCapabilityReload &&
            rejectedSharedCapabilityReload.GetError().Code() ==
                "runtime.scoped_reload_shared_coupling" &&
            worlds.ModuleBindingOwner(main, module) ==
                worlds.ModuleBindingOwner(preview, module),
        "A scoped reload crossed a Capability shared by another World.");
    auto removeSharedA = sharedConsumerHostA->BeginUpdate();
    auto removeSharedB = sharedConsumerHostB->BeginUpdate();
    Require(removeSharedA.Remove(sharedCommandA.Value()) &&
                removeSharedB.Remove(sharedCommandB.Value()) &&
                removeSharedA.Commit() && removeSharedB.Commit() &&
                RunEpoch(runtime, scheduler) &&
                RunEpoch(runtime, scheduler),
            "Could not retire the shared-Capability Consumer credentials.");
    sharedConsumerHostA->Disconnect();
    sharedConsumerHostB->Disconnect();
    sharedConsumerHostA.reset();
    sharedConsumerHostB.reset();
    auto sharedCapabilityCleanupA = runtime.Uninstall(main, module);
    Require(
        sharedCapabilityCleanupA &&
            WaitFor(runtime, scheduler, sharedCapabilityCleanupA.Value()).State ==
                RuntimeChangeState::Published,
        "Could not remove the first shared-Capability scoped reload fixture.");
    auto sharedCapabilityCleanupB = runtime.Uninstall(preview, module);
    Require(
        sharedCapabilityCleanupB &&
            WaitFor(runtime, scheduler, sharedCapabilityCleanupB.Value()).State ==
                RuntimeChangeState::Published,
        "Could not clean up the shared-Capability scoped reload fixtures.");
    auto sharedConsumerCleanupA = runtime.Uninstall(main, otherModule);
    Require(
        sharedConsumerCleanupA &&
            WaitFor(runtime, scheduler, sharedConsumerCleanupA.Value()).State ==
                RuntimeChangeState::Published,
        "Could not clean up Consumer C's World A installation.");
    auto sharedConsumerCleanupB = runtime.Uninstall(preview, otherModule);
    Require(
        sharedConsumerCleanupB &&
            WaitFor(runtime, scheduler, sharedConsumerCleanupB.Value()).State ==
                RuntimeChangeState::Published,
        "Could not clean up Consumer C's World B installation.");

    progress.Mark("frozen-provider-reload");
    auto frozenProviderInstall = runtime.Install(main, module);
    auto frozenConsumerInstall = runtime.Install(main, otherModule);
    Require(
        frozenProviderInstall && frozenConsumerInstall &&
            WaitFor(runtime, scheduler, frozenProviderInstall.Value()).State ==
                RuntimeChangeState::Published &&
            WaitFor(runtime, scheduler, frozenConsumerInstall.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install the frozen-credential reload fixture.");
    const auto frozenProviderOwner =
        worlds.ModuleBindingOwner(main, module);
    const auto frozenConsumerOwner =
        worlds.ModuleBindingOwner(main, otherModule);
    auto frozenConsumerHost = std::make_unique<WorldCommandSystemHost>(
        "Runtime.CrossModuleConsumer.Frozen", frozenConsumerOwner);
    Require(
        frozenProviderOwner.IsValid() && frozenConsumerOwner.IsValid() &&
            frozenConsumerHost->ProvideContext(modules.Capabilities()) &&
            frozenConsumerHost->Connect(*worlds.GetWorldSystemHost(main)),
        "Could not connect the frozen-credential Consumer Host.");
    std::int32_t frozenObserved = 0;
    ModuleGenerationOwner frozenBoundOwner;
    std::uint64_t frozenBoundRevision = 0;
    Error frozenBindFailure;
    auto frozenUpdate = frozenConsumerHost->BeginUpdate();
    auto frozenCommand = frozenUpdate.Bind<CrossModuleCapabilityCommand>(
        {.Name = "Runtime.CrossModuleCapability.Frozen"},
        &frozenObserved,
        &frozenBoundOwner,
        &frozenBoundRevision,
        &frozenBindFailure);
    Require(frozenCommand && frozenUpdate.Commit(),
            "Could not stage the frozen-credential Consumer Command.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident frozen Capability binding");
    const auto frozenOriginalMode = worlds.GetValidationMode(main);
    auto frozenPublish = runtime.SetValidationMode(
        main,
        frozenOriginalMode == ValidationMode::Debug
            ? ValidationMode::Safe
            : ValidationMode::Debug);
    Require(
        frozenPublish &&
            WaitFor(runtime, scheduler, frozenPublish.Value()).State ==
                RuntimeChangeState::Published &&
            RunEpoch(runtime, scheduler) &&
            frozenBoundOwner == frozenProviderOwner &&
            frozenBoundRevision != 0,
        "Could not publish and execute the generation-one frozen credential.");
    const auto frozenGraph = scheduler.Snapshot().GraphGeneration;

    Result<RuntimeChangeTicket> frozenReload =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run", "The frozen-credential reload worker did not run.");
    std::thread frozenReloadWorker([&] {
        frozenReload = ObserveRuntimeAction("frozen.Reload", [&] { return runtime.Reload(main, module); });
    });
    frozenReloadWorker.join();
    Require(static_cast<bool>(frozenReload),
            "The frozen-credential scoped reload did not receive a public Ticket.");
    const auto frozenReloadStatus =
        WaitFor(runtime, scheduler, frozenReload.Value());
    RequireRuntimeState(
        frozenReloadStatus.State == RuntimeChangeState::Failed &&
            frozenReloadStatus.Failure.has_value() &&
            frozenReloadStatus.Failure->Code() ==
                "system_host.command_capability_scope_stale" &&
            frozenReloadStatus.RebaseAttemptCount == 0 &&
            worlds.ModuleBindingOwner(main, module) == frozenProviderOwner &&
            worlds.ModuleBindingOwner(main, otherModule) ==
                frozenConsumerOwner &&
            modules.GetCodeGeneration(module) ==
                frozenProviderOwner.CodeGeneration &&
            modules.SnapshotResidentGenerations(module).size() == 1 &&
            scheduler.Snapshot().GraphGeneration == frozenGraph &&
            frozenBoundOwner == frozenProviderOwner &&
            RunEpoch(runtime, scheduler),
        "A scoped Provider reload rebound an active Consumer Command or changed the old World/graph generation.",
        runtime,
        worlds,
        frozenReload.Value(),
        main,
        module);
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not flush frozen-credential failure evidence.");
    const auto frozenEvidence = events.Reader().Snapshot();
    Require(
        CountTicketEvents(
            frozenEvidence,
            frozenReload.Value(),
            "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                frozenEvidence,
                frozenReload.Value(),
                "system_host.command_capability_scope_stale") == 1,
        "The frozen-credential failure did not retain one accepted and one terminal event.");

    auto frozenCleanup = frozenConsumerHost->BeginUpdate();
    Require(frozenCleanup.Remove(frozenCommand.Value()) &&
                frozenCleanup.Commit(),
            "Could not remove the frozen-credential Consumer Command.");
    auto frozenRemoval =
        runtime.SetValidationMode(main, frozenOriginalMode);
    Require(frozenRemoval &&
                WaitFor(runtime, scheduler, frozenRemoval.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not publish removal of the frozen-credential Consumer Command.");
    frozenConsumerHost->Disconnect();
    frozenConsumerHost.reset();
    auto frozenConsumerCleanup = runtime.Uninstall(main, otherModule);
    auto frozenProviderCleanup = runtime.Uninstall(main, module);
    Require(
        frozenConsumerCleanup && frozenProviderCleanup &&
            WaitFor(runtime, scheduler, frozenConsumerCleanup.Value()).State ==
                RuntimeChangeState::Published &&
            WaitFor(runtime, scheduler, frozenProviderCleanup.Value()).State ==
                RuntimeChangeState::Published,
        "Could not clean up the frozen-credential reload fixture.");

    progress.Mark("control-provider-reload");
    auto controlProviderInstall = runtime.Install(main, controlModule);
    auto controlConsumerInstall = runtime.Install(main, otherModule);
    Require(
        controlProviderInstall && controlConsumerInstall &&
            WaitFor(runtime, scheduler, controlProviderInstall.Value()).State ==
                RuntimeChangeState::Published &&
            WaitFor(runtime, scheduler, controlConsumerInstall.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install the typed Control adoption fixture.");
    {
        bool foundControl=false;
        const auto controls=worlds.DiagnosticSnapshot();
        Require(controls.Complete,"Typed Control diagnostic capture failed.");
        for(const auto& world:controls.Worlds)for(const auto& control:world.ControlInstances)
            if(control.Type==RuntimeModuleFixtureControlApi::TyeControlType) {
                Require(world.Handle==main && control.Owner.Module==controlModule && control.Owner.CodeGeneration!=0 &&
                    control.Name=="Runtime fixture Control" && control.Host==0,
                    "No-Host typed Control lost its World, copied name, module generation or Host absence.");
                foundControl=true;
            }
        Require(foundControl,"World diagnostic omitted the typed no-Host Control.");
    }
    const auto controlProviderOwner =
        worlds.ModuleBindingOwner(main, controlModule);
    {
        auto secondInstall=runtime.Install(preview,controlModule);
        Require(secondInstall && WaitFor(runtime,scheduler,secondInstall.Value()).State==RuntimeChangeState::Published,
            "Could not install the second author control scope.");
        auto firstInfo=worlds.FindAuthorControl(main,RuntimeModuleFixtureControlApi::TyeControlType);
        auto secondInfo=worlds.FindAuthorControl(preview,RuntimeModuleFixtureControlApi::TyeControlType);
        Require(firstInfo && secondInfo,"Author metadata did not identify both exact installed control providers.");
        const std::array targets{firstInfo.Value().Target,secondInfo.Value().Target};
        Require(!worlds.PrepareAuthoringQuiescence(targets),"Author gate accepted running World scopes.");
        Require(worlds.RequestPause(main,"test.author","Author scope test") &&
            worlds.RequestPause(preview,"test.author","Author scope test"),"Could not pause original author scopes.");
        worlds.FinalizePauses();
        auto duplicate=targets;duplicate[1]=targets[0];
        Require(!worlds.PrepareAuthoringQuiescence(duplicate),"Author gate accepted duplicate control targets.");
        auto gate=worlds.PrepareAuthoringQuiescence(targets);
        Require(bool(gate),"Could not prepare two exact World author scopes.");
        Require(!worlds.PrepareInstanceQuiescence(controlProviderOwner,abi::ObjectQuiesceReason::Reload),
            "An overlapping module Quiesce bypassed the author gate's original provider claim.");
        auto wrong=worlds.ReadQuiescedControl(gate.Value(),targets[0],RuntimeModuleFixtureControlApi::TyeInterfaceVersion,
            sizeof(RuntimeModuleFixtureControlApi),RuntimeModuleFixtureControlApi::TyeContractHash^1,abi::AccessMode::Read);
        Require(!wrong,"Author access accepted a different native interface contract.");
        for(const auto& target:targets){
            auto view=worlds.ReadQuiescedControl(gate.Value(),target,RuntimeModuleFixtureControlApi::TyeInterfaceVersion,
                sizeof(RuntimeModuleFixtureControlApi),RuntimeModuleFixtureControlApi::TyeContractHash,abi::AccessMode::Read);
            Require(view && view.Value().Info.Target.Owner==controlProviderOwner &&
                view.Value().Gate==abi::QuiesceHandleFromWire(abi::QuiesceHandleToWire(gate.Value().Handle())) &&
                static_cast<const RuntimeModuleFixtureControlApi*>(view.Value().Interface)->Read(view.Value().Instance)!=0,
                "Prepared author access lost the actual current control table or instance.");
        }
        Require(!worlds.CommitInstanceQuiescence(gate.Value()) && gate.Value().Phase()==WorldQuiescePhase::Prepared,
            "An author gate retired live controls instead of preserving them for domain adoption.");
        Require(worlds.AbortInstanceQuiescence(gate.Value()).IsSuccess(),"Could not release original author gates.");
        Require(!worlds.ReadQuiescedControl(gate.Value(),targets[0],RuntimeModuleFixtureControlApi::TyeInterfaceVersion,
            sizeof(RuntimeModuleFixtureControlApi),RuntimeModuleFixtureControlApi::TyeContractHash,abi::AccessMode::Read),
            "An aborted author gate issued another native access.");
        Require(worlds.Resume(main) && worlds.Resume(preview),"Author gate did not restore the original World scopes.");
        auto secondRemoval=runtime.Uninstall(preview,controlModule);
        Require(secondRemoval && WaitFor(runtime,scheduler,secondRemoval.Value()).State==RuntimeChangeState::Published,
            "Could not remove the isolated second author control installation.");
    }
    const auto controlConsumerOwner =
        worlds.ModuleBindingOwner(main, otherModule);
    auto controlConsumerHost = std::make_unique<WorldCommandSystemHost>(
        "Runtime.CrossModuleControl.Frozen", controlConsumerOwner);
    Require(
        controlProviderOwner.IsValid() && controlConsumerOwner.IsValid() &&
            controlConsumerHost->Connect(*worlds.GetWorldSystemHost(main)),
        "Could not connect the typed Control Consumer Host.");
    std::int32_t controlObserved = 0;
    ModuleGenerationOwner controlBoundOwner;
    auto controlUpdate = controlConsumerHost->BeginUpdate();
    auto controlCommand = controlUpdate.Bind<CrossModuleControlCommand>(
        {.Name = "Runtime.CrossModuleControl.Frozen"},
        &controlObserved,
        &controlBoundOwner);
    Require(controlCommand && controlUpdate.Commit(),
            "Could not stage the typed Control Consumer Command.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident typed Control binding");
    const auto controlOriginalMode = worlds.GetValidationMode(main);
    auto controlPublish = runtime.SetValidationMode(
        main,
        controlOriginalMode == ValidationMode::Debug
            ? ValidationMode::Safe
            : ValidationMode::Debug);
    Require(
        controlPublish &&
            WaitFor(runtime, scheduler, controlPublish.Value()).State ==
                RuntimeChangeState::Published &&
            RunEpoch(runtime, scheduler) &&
            controlObserved != 0 &&
            controlBoundOwner == controlProviderOwner,
        "Could not publish and execute the generation-one typed Control credential.");
    const auto controlGraph = scheduler.Snapshot().GraphGeneration;
    std::filesystem::copy_file(
        controlReplacementLibrary,
        controlModuleBinary,
        std::filesystem::copy_options::overwrite_existing);
    Result<RuntimeChangeTicket> controlReload =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run", "The typed Control reload worker did not run.");
    std::thread controlReloadWorker([&] {
        controlReload = ObserveRuntimeAction("control.Reload", [&] { return runtime.Reload(main, controlModule); });
    });
    controlReloadWorker.join();
    if (!controlReload) {
        throw std::runtime_error(
            "The typed Control Provider adoption did not receive a public Ticket: " +
            std::string(controlReload.GetError().Code()) + ": " +
            std::string(controlReload.GetError().Message()));
    }
    const auto controlReloadStatus =
        WaitFor(runtime, scheduler, controlReload.Value());
    RequireRuntimeState(
        controlReloadStatus.State == RuntimeChangeState::Failed &&
            controlReloadStatus.Failure.has_value() &&
            controlReloadStatus.Failure->Code() ==
                "system_host.command_control_scope_stale" &&
            controlReloadStatus.RebaseAttemptCount == 0 &&
            worlds.ModuleBindingOwner(main, controlModule) ==
                controlProviderOwner &&
            worlds.ModuleBindingOwner(main, otherModule) ==
                controlConsumerOwner &&
            modules.GetCodeGeneration(controlModule) ==
                controlProviderOwner.CodeGeneration &&
            scheduler.Snapshot().GraphGeneration == controlGraph &&
            controlBoundOwner == controlProviderOwner &&
            RunEpoch(runtime, scheduler),
        "A scoped typed Control Provider reload changed the old World, graph, or credential.",
        runtime,
        worlds,
        controlReload.Value(),
        main,
        controlModule);
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not flush typed Control failure evidence.");
    const auto controlEvidence = events.Reader().Snapshot();
    Require(
        CountTicketEvents(
            controlEvidence,
            controlReload.Value(),
            "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                controlEvidence,
                controlReload.Value(),
                "system_host.command_control_scope_stale") == 1,
        "The typed Control adoption failure did not retain one accepted and one terminal event.");
    auto controlCleanup = controlConsumerHost->BeginUpdate();
    Require(controlCleanup.Remove(controlCommand.Value()) &&
                controlCleanup.Commit(),
            "Could not remove the typed Control Consumer Command.");
    auto controlRemoval = runtime.SetValidationMode(
        main, controlOriginalMode);
    Require(controlRemoval &&
                WaitFor(runtime, scheduler, controlRemoval.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not publish typed Control Consumer removal.");
    controlConsumerHost->Disconnect();
    controlConsumerHost.reset();
    auto controlConsumerCleanup = runtime.Uninstall(main, otherModule);
    auto controlProviderCleanup = runtime.Uninstall(main, controlModule);
    Require(
        controlConsumerCleanup && controlProviderCleanup &&
            WaitFor(runtime, scheduler, controlConsumerCleanup.Value()).State ==
                RuntimeChangeState::Published &&
            WaitFor(runtime, scheduler, controlProviderCleanup.Value()).State ==
                RuntimeChangeState::Published,
        "Could not clean up the typed Control adoption fixture.");

    progress.Mark("split-provider-regroup");
    auto splitProviderInstallA = runtime.Install(main, module);
    Require(
        splitProviderInstallA &&
            WaitFor(runtime, scheduler, splitProviderInstallA.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install split Provider P in World A.");
    auto splitProviderInstallB = runtime.Install(preview, module);
    Require(
        splitProviderInstallB &&
            WaitFor(runtime, scheduler, splitProviderInstallB.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install split Provider P in World B.");
    auto splitConsumerInstallA = runtime.Install(main, otherModule);
    Require(
        splitConsumerInstallA &&
            WaitFor(runtime, scheduler, splitConsumerInstallA.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install split Consumer C in World A.");
    auto splitConsumerInstallB = runtime.Install(preview, otherModule);
    Require(
        splitConsumerInstallB &&
            WaitFor(runtime, scheduler, splitConsumerInstallB.Value()).State ==
                RuntimeChangeState::Published,
        "Could not install split Consumer C in World B.");
    const auto splitPreviousProvider =
        worlds.ModuleBindingOwner(main, module);
    const auto splitConsumerOwner =
        worlds.ModuleBindingOwner(main, otherModule);
    Require(splitPreviousProvider.IsValid() && splitConsumerOwner.IsValid() &&
                worlds.ModuleBindingOwner(preview, module) ==
                    splitPreviousProvider,
            "The split-generation fixtures did not start on Provider generation one.");
    auto splitProviderA = ObserveRuntimeAction("split-provider.Reload", [&] { return runtime.Reload(main, module); });
    Require(splitProviderA &&
                WaitFor(runtime, scheduler, splitProviderA.Value()).State ==
                    RuntimeChangeState::Published,
            "World A could not adopt Provider generation two independently.");
    const auto splitCandidateProvider =
        worlds.ModuleBindingOwner(main, module);
    Require(splitCandidateProvider.IsValid() &&
                splitCandidateProvider != splitPreviousProvider &&
                worlds.ModuleBindingOwner(preview, module) ==
                    splitPreviousProvider,
            "World A Provider adoption disturbed World B's old generation pin.");

    auto splitConsumerHostA = std::make_unique<WorldCommandSystemHost>(
        "Runtime.CrossModuleConsumer.Split.A", splitConsumerOwner);
    auto splitConsumerHostB = std::make_unique<WorldCommandSystemHost>(
        "Runtime.CrossModuleConsumer.Split.B", splitConsumerOwner);
    Require(splitConsumerHostA->ProvideContext(modules.Capabilities()) &&
                splitConsumerHostB->ProvideContext(modules.Capabilities()) &&
                splitConsumerHostA->Connect(*worlds.GetWorldSystemHost(main)) &&
                splitConsumerHostB->Connect(
                    *worlds.GetWorldSystemHost(preview)),
            "Could not connect split-generation Consumer Hosts.");
    std::int32_t splitObservedA = 0;
    std::int32_t splitObservedB = 0;
    ModuleGenerationOwner splitBoundA;
    ModuleGenerationOwner splitBoundB;
    std::uint64_t splitRevisionA = 0;
    std::uint64_t splitRevisionB = 0;
    Error splitBindFailureA;
    Error splitBindFailureB;
    auto splitCommandsA = splitConsumerHostA->BeginUpdate();
    auto splitCommandA = splitCommandsA.Bind<CrossModuleCapabilityCommand>(
        {.Name = "Runtime.CrossModuleCapability.Split.A"},
        &splitObservedA,
        &splitBoundA,
        &splitRevisionA,
        &splitBindFailureA);
    auto splitCommandsB = splitConsumerHostB->BeginUpdate();
    auto splitCommandB = splitCommandsB.Bind<CrossModuleCapabilityCommand>(
        {.Name = "Runtime.CrossModuleCapability.Split.B"},
        &splitObservedB,
        &splitBoundB,
        &splitRevisionB,
        &splitBindFailureB);
    Require(splitCommandA && splitCommandB && splitCommandsA.Commit() &&
                splitCommandsB.Commit(),
            "Could not publish split-generation Consumer Commands.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident split Capability binding");
    const auto splitOriginalMode = worlds.GetValidationMode(preview);
    auto splitRegroup = runtime.SetValidationMode(
        preview,
        splitOriginalMode == ValidationMode::Debug
            ? ValidationMode::Safe
            : ValidationMode::Debug);
    if (!splitRegroup) {
        throw std::runtime_error(
            "World B's unrelated regroup was not accepted: " +
            std::string(splitRegroup.GetError().Code()) + ": " +
            std::string(splitRegroup.GetError().Message()) + " [A=" +
            std::string(splitBindFailureA.Code()) + ", B=" +
            std::string(splitBindFailureB.Code()) + "]");
    }
    const auto splitRegroupStatus =
        WaitFor(runtime, scheduler, splitRegroup.Value());
    RequireRuntimeState(
        splitRegroupStatus.State == RuntimeChangeState::Published,
        "World B's unrelated regroup did not publish the new Consumer Commands.",
        runtime,
        worlds,
        splitRegroup.Value(),
        preview,
        module);
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)),
            "The split-generation Consumer Commands did not execute.");
    auto directPreferred =
        modules.AcquireCapability<RuntimeModuleFixtureApi>();
    {
        const auto splitPlan = worlds.BuildRuntimePlanSnapshot();
        const auto hasCapabilityBinding = [&](WorldHandle world,
                                              LogicalCommandId command,
                                              ModuleGenerationOwner owner,
                                              std::uint64_t revision) {
            if (!splitPlan) return false;
            const auto scope = worlds.ScopeOf(world);
            const auto unit = std::find_if(
                splitPlan.Value()->Units().begin(),
                splitPlan.Value()->Units().end(),
                [&](const auto& candidate) {
                    return candidate != nullptr &&
                           candidate->PrimaryScope().has_value() &&
                           *candidate->PrimaryScope() == scope;
                });
            if (unit == splitPlan.Value()->Units().end()) return false;
            return std::any_of(
                (*unit)->Publication().Capabilities.begin(),
                (*unit)->Publication().Capabilities.end(),
                [&](const auto& binding) {
                    return binding.Command == command &&
                           binding.Capability ==
                               RuntimeModuleFixtureApi::TyeCapabilityId &&
                           binding.Provider == owner &&
                           binding.Provider != splitConsumerOwner &&
                           binding.Revision == revision;
                });
        };
        Require(splitBoundA == splitCandidateProvider &&
                    splitBoundB == splitPreviousProvider &&
                    splitRevisionA != 0 && splitRevisionA == splitRevisionB &&
                    directPreferred &&
                    directPreferred.Value().Owner() == splitCandidateProvider &&
                    hasCapabilityBinding(
                        main,
                        splitCommandA.Value().Id,
                        splitCandidateProvider,
                        splitRevisionA) &&
                    hasCapabilityBinding(
                        preview,
                        splitCommandB.Value().Id,
                        splitPreviousProvider,
                        splitRevisionB),
                "A regrouped old World fell back to the preferred Provider or lost exact Command metadata.");
    }
    const auto splitProviderResidents =
        modules.SnapshotResidentGenerations(module);
    Require(splitProviderResidents.size() == 2 &&
                splitProviderResidents.front().Owner ==
                    splitPreviousProvider &&
                splitProviderResidents.front().State ==
                    ModuleGenerationResidenceState::Retiring,
            "The old Provider DSO retired while World B's exact credential was active.");

    auto removeSplitA = splitConsumerHostA->BeginUpdate();
    auto removeSplitB = splitConsumerHostB->BeginUpdate();
    Require(removeSplitA.Remove(splitCommandA.Value()) &&
                removeSplitB.Remove(splitCommandB.Value()) &&
                removeSplitA.Commit() && removeSplitB.Commit(),
            "Could not retire split-generation Consumer credentials.");
    auto splitRegroupCleanup = runtime.SetValidationMode(
        preview, splitOriginalMode);
    Require(splitRegroupCleanup &&
                WaitFor(runtime, scheduler, splitRegroupCleanup.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not publish removal of split-generation Consumer credentials.");
    splitConsumerHostA->Disconnect();
    splitConsumerHostB->Disconnect();
    splitConsumerHostA.reset();
    splitConsumerHostB.reset();
    directPreferred = decltype(directPreferred)::Failure(
        "released", "released");
    auto adoptProviderB = ObserveRuntimeAction("adopt-provider.Reload", [&] { return runtime.Reload(preview, module); });
    Require(adoptProviderB &&
                WaitFor(runtime, scheduler, adoptProviderB.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.ModuleBindingOwner(preview, module) ==
                    splitCandidateProvider &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                modules.SnapshotResidentGenerations(module).size() == 1,
            "Provider generation one did not retire after World B and the old execution view released it.");
    auto splitProviderCleanupA = runtime.Uninstall(main, module);
    if (!splitProviderCleanupA) {
        throw std::runtime_error(
            "Could not accept cleanup of split Provider P in World A: " +
            std::string(splitProviderCleanupA.GetError().Code()) + ": " +
            std::string(splitProviderCleanupA.GetError().Message()));
    }
    const auto splitProviderCleanupStatusA =
        WaitFor(runtime, scheduler, splitProviderCleanupA.Value());
    RequireRuntimeState(
        splitProviderCleanupStatusA.State == RuntimeChangeState::Published,
        "Could not clean up split Provider P in World A.",
        runtime,
        worlds,
        splitProviderCleanupA.Value(),
        main,
        module);
    auto splitProviderCleanupB = runtime.Uninstall(preview, module);
    if (!splitProviderCleanupB) {
        throw std::runtime_error(
            "Could not accept cleanup of split Provider P in World B: " +
            std::string(splitProviderCleanupB.GetError().Code()) + ": " +
            std::string(splitProviderCleanupB.GetError().Message()));
    }
    const auto splitProviderCleanupStatusB =
        WaitFor(runtime, scheduler, splitProviderCleanupB.Value());
    RequireRuntimeState(
        splitProviderCleanupStatusB.State == RuntimeChangeState::Published,
        "Could not clean up split Provider P in World B.",
        runtime,
        worlds,
        splitProviderCleanupB.Value(),
        preview,
        module);
    auto splitConsumerCleanupA = runtime.Uninstall(main, otherModule);
    Require(splitConsumerCleanupA &&
                WaitFor(runtime, scheduler, splitConsumerCleanupA.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not clean up split Consumer C in World A.");
    auto splitConsumerCleanupB = runtime.Uninstall(preview, otherModule);
    Require(splitConsumerCleanupB &&
                WaitFor(runtime, scheduler, splitConsumerCleanupB.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not clean up split Consumer C in World B.");

    std::filesystem::copy_file(
        isolatedReplacementLibrary,
        isolatedModuleBinary,
        std::filesystem::copy_options::overwrite_existing);
    progress.Mark("scoped-generation-adoption");
    auto generationInstallA = runtime.Install(main, isolatedModule);
    Require(generationInstallA &&
                WaitFor(runtime, scheduler, generationInstallA.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not install the first scoped generation-adoption fixture.");
    auto generationInstallB = runtime.Install(preview, isolatedModule);
    Require(generationInstallB &&
                WaitFor(runtime, scheduler, generationInstallB.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not install the scoped generation-adoption fixtures.");
    const auto sharedPreviousOwner =
        worlds.ModuleBindingOwner(main, isolatedModule);
    Require(sharedPreviousOwner.IsValid() &&
                worlds.ModuleBindingOwner(preview, isolatedModule) ==
                    sharedPreviousOwner,
            "The scoped generation fixtures did not start on one exact owner.");

    auto scopedResource = resources.Allocate<ReloadCommitProbe>(
        ModuleGenerationOwner{
            otherModule,
            modules.GetCodeGeneration(otherModule)});
    Require(static_cast<bool>(scopedResource),
            "Could not allocate the scoped reload shared Resource.");
    auto* isolatedHostA = worlds.GetWorldSystemHost(main);
    auto* isolatedHostB = worlds.GetWorldSystemHost(preview);
    Require(isolatedHostA != nullptr && isolatedHostB != nullptr,
            "The scoped Resource-coupling Worlds have no SystemHost.");
    auto scopedResourceUpdateA = isolatedHostA->BeginUpdate();
    auto scopedResourceCommandA =
        scopedResourceUpdateA.Bind<PublicationAccessCommand>(
            CommandSpec{.Name = "Runtime.ScopedReload.Resource.A"},
            &resources,
            scopedResource.Value(),
            CommandAccessMode::Read,
            "runtime-scoped-reload-resource-a");
    auto scopedResourceUpdateB = isolatedHostB->BeginUpdate();
    auto scopedResourceCommandB =
        scopedResourceUpdateB.Bind<PublicationAccessCommand>(
            CommandSpec{.Name = "Runtime.ScopedReload.Resource.B"},
            &resources,
            scopedResource.Value(),
            CommandAccessMode::Read,
            "runtime-scoped-reload-resource-b");
    Require(
        scopedResourceCommandA && scopedResourceCommandB &&
            scopedResourceUpdateA.Commit() &&
            scopedResourceUpdateB.Commit(),
        "Could not stage the scoped reload Resource-coupling fixture.");
    Require(worlds.BuildRuntimePlanSnapshot(1).IsSuccess(), "resident scoped Resource binding");
    const auto rejectedResourceReload = ObserveRuntimeAction("rejected-resource.Reload", [&] { return runtime.Reload(main, isolatedModule); });
    Require(
        !rejectedResourceReload &&
            rejectedResourceReload.GetError().Code() ==
                "runtime.scoped_reload_shared_coupling" &&
            worlds.ModuleBindingOwner(main, isolatedModule) ==
                sharedPreviousOwner &&
            worlds.ModuleBindingOwner(preview, isolatedModule) ==
            sharedPreviousOwner,
        "A scoped reload crossed a Resource layout shared by another World.");
    const auto modeBeforeLayoutStale = worlds.GetValidationMode(main);
    Require(static_cast<bool>(resources.Release(scopedResource.Value())),
            "Could not invalidate the bound Resource layout Handle.");
    auto staleResourceLayout = runtime.SetValidationMode(
        main,
        modeBeforeLayoutStale == ValidationMode::Debug
            ? ValidationMode::Safe
            : ValidationMode::Debug);
    const auto staleResourceLayoutStatus = staleResourceLayout
                                               ? WaitFor(
                                                     runtime,
                                                     scheduler,
                                                     staleResourceLayout.Value())
                                               : RuntimeChangeStatus{};
    Require(
        staleResourceLayout &&
            staleResourceLayoutStatus.State == RuntimeChangeState::Failed &&
            staleResourceLayoutStatus.Failure.has_value() &&
            staleResourceLayoutStatus.Failure->Code() ==
                "scheduler.resource_layout_stale" &&
            worlds.GetValidationMode(main) == modeBeforeLayoutStale &&
            worlds.ModuleBindingOwner(main, isolatedModule) ==
                sharedPreviousOwner &&
            worlds.ModuleBindingOwner(preview, isolatedModule) ==
                sharedPreviousOwner,
        "A stale Resource layout retried indefinitely or changed active World state.");
    auto scopedResourceCleanupA = isolatedHostA->BeginUpdate();
    auto scopedResourceCleanupB = isolatedHostB->BeginUpdate();
    Require(
        scopedResourceCleanupA.Remove(scopedResourceCommandA.Value()) &&
            scopedResourceCleanupB.Remove(scopedResourceCommandB.Value()) &&
            scopedResourceCleanupA.Commit() &&
            scopedResourceCleanupB.Commit(),
        "Could not remove the scoped reload Resource-coupling fixture.");

    auto cancelledScopedReload = ObserveRuntimeAction("cancelled-scoped.Reload", [&] { return runtime.Reload(main, isolatedModule); });
    Require(cancelledScopedReload &&
                runtime.Cancel(cancelledScopedReload.Value()) &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                runtime.Query(cancelledScopedReload.Value()).State ==
                    RuntimeChangeState::Cancelled &&
                worlds.ModuleBindingOwner(main, isolatedModule) ==
                    sharedPreviousOwner &&
                worlds.ModuleBindingOwner(preview, isolatedModule) ==
                    sharedPreviousOwner &&
                modules.SnapshotResidentGenerations(isolatedModule).size() == 1,
            "Cancelling a scoped reload changed a World pin or retained its candidate generation.");

    auto scopedReload = ObserveRuntimeAction("scoped.Reload", [&] { return runtime.Reload(main, isolatedModule); });
    Require(scopedReload &&
                WaitFor(runtime, scheduler, scopedReload.Value()).State ==
                    RuntimeChangeState::Published,
            "The RuntimeControl scoped reload did not publish.");
    const auto scopedCandidateOwner =
        worlds.ModuleBindingOwner(main, isolatedModule);
    const auto splitResidents =
        modules.SnapshotResidentGenerations(isolatedModule);
    Require(scopedCandidateOwner.IsValid() &&
                scopedCandidateOwner != sharedPreviousOwner &&
                worlds.ModuleBindingOwner(preview, isolatedModule) ==
                    sharedPreviousOwner &&
                splitResidents.size() == 2 &&
                splitResidents.front().Owner == sharedPreviousOwner &&
                splitResidents.front().State ==
                    ModuleGenerationResidenceState::Retiring,
            "A scoped reload did not preserve the independent World's old generation pin.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)) &&
                worlds.ModuleBindingOwner(main, isolatedModule) ==
                    scopedCandidateOwner &&
                worlds.ModuleBindingOwner(preview, isolatedModule) ==
                    sharedPreviousOwner,
            "The split-generation execution view did not run without changing either World pin.");

    {
        auto play = runtime.StageWorldInstance("main");
        Require(bool(play), "Could not stage a play World during split residence.");
        auto install = runtime.Install(play.Value(), isolatedModule);
        Require(install && WaitFor(runtime, scheduler, install.Value()).State ==
                    RuntimeChangeState::Published &&
                    worlds.ModuleBindingOwner(play.Value(), isolatedModule) == scopedCandidateOwner &&
                    worlds.ModuleBindingOwner(preview, isolatedModule) == sharedPreviousOwner,
                "A retiring generation blocked a new play World or changed the older World.");
        auto destroy = runtime.DestroyWorld(play.Value());
        Require(destroy && WaitFor(runtime, scheduler, destroy.Value()).State ==
                    RuntimeChangeState::Published && !worlds.Get(play.Value()),
                "A play World created during scoped retirement could not retire.");
    }
    // Another build lands while preview still pins the retiring image.
    std::filesystem::copy_file(isolatedModuleLibrary, isolatedModuleBinary,
        std::filesystem::copy_options::overwrite_existing);
    auto nextSource = modules.PreferredSourceChanged(scopedCandidateOwner);
    Require(nextSource && nextSource.Value(),
            "The split generation fixture needs a different source image.");
    Result<RuntimeChangeTicket> scopedAdoption =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run", "The scoped adoption worker did not run.");
    std::thread scopedAdoptionWorker([&] {
        scopedAdoption = ObserveRuntimeAction("scoped-adoption.Reload", [&] { return runtime.Reload(preview, isolatedModule); });
    });
    scopedAdoptionWorker.join();
    Require(scopedAdoption &&
                WaitFor(runtime, scheduler, scopedAdoption.Value()).State ==
                    RuntimeChangeState::Published &&
                worlds.ModuleBindingOwner(main, isolatedModule) ==
                    scopedCandidateOwner &&
                worlds.ModuleBindingOwner(preview, isolatedModule) ==
                    scopedCandidateOwner,
            "A provisional scoped adoption did not converge both Worlds on the preferred generation.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                modules.SnapshotResidentGenerations(isolatedModule).size() == 1,
            "The old resident generation did not retire after the final World adopted the preferred owner.");

    const auto scopedEvidence = events.Reader().Snapshot();
    Require(
        CountTicketEvents(
                scopedEvidence,
                scopedReload.Value(),
                "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                scopedEvidence,
                scopedReload.Value(),
                "runtime.change_published") == 1 &&
            CountTicketEvents(
                scopedEvidence,
                scopedAdoption.Value(),
                "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                scopedEvidence,
                scopedAdoption.Value(),
                "runtime.change_published") == 1,
        "Scoped generation Tickets lost their World identity or duplicated diagnostics.");

    auto nextReload = runtime.Reload(preview, isolatedModule);
    Require(nextReload && WaitFor(runtime, scheduler, nextReload.Value()).State ==
                RuntimeChangeState::Published,
            "The next build could not publish after the old generation drained.");
    const auto nextOwner = modules.GetPreferredGeneration(isolatedModule);
    auto remainingChange = modules.PreferredSourceChanged(nextOwner);
    Require(nextOwner != scopedCandidateOwner && remainingChange && !remainingChange.Value() &&
                worlds.ModuleBindingOwner(preview, isolatedModule) == nextOwner &&
                worlds.ModuleBindingOwner(main, isolatedModule) == scopedCandidateOwner,
            "The follow-up scoped reload did not publish the latest source independently.");
    {
        auto remove = runtime.Uninstall(main, isolatedModule);
        Require(remove && WaitFor(runtime, scheduler, remove.Value()).State ==
                    RuntimeChangeState::Published && !worlds.HasModuleBinding(main, isolatedModule) &&
                    worlds.ModuleBindingOwner(preview, isolatedModule) == nextOwner &&
                    runtime.PrepareForEpoch().ErrorCode == 0 &&
                    modules.SnapshotResidentGenerations(isolatedModule).size() == 1,
                "Removing the last old binding must drain it without disturbing the preferred World.");
        auto reinstall = runtime.Install(main, isolatedModule);
        Require(reinstall && WaitFor(runtime, scheduler, reinstall.Value()).State ==
                    RuntimeChangeState::Published &&
                    worlds.ModuleBindingOwner(main, isolatedModule) == nextOwner,
                "A removed World could not rejoin the preferred generation.");
    }
    auto anotherReload = runtime.Reload(preview, isolatedModule);
    Require(anotherReload && WaitFor(runtime, scheduler, anotherReload.Value()).State ==
                RuntimeChangeState::Published,
            "Another scoped replacement must be possible after reinstallation.");
    const auto finalOwner = modules.GetPreferredGeneration(isolatedModule);
    auto nextAdoption = runtime.Reload(main, isolatedModule);
    Require(nextAdoption && WaitFor(runtime, scheduler, nextAdoption.Value()).State ==
                RuntimeChangeState::Published &&
                finalOwner != nextOwner && worlds.ModuleBindingOwner(main, isolatedModule) == finalOwner &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                modules.SnapshotResidentGenerations(isolatedModule).size() == 1,
            "Both Worlds must converge and retire the intermediate generation.");

    auto generationUninstallA = runtime.Uninstall(main, isolatedModule);
    Require(generationUninstallA &&
                WaitFor(runtime, scheduler, generationUninstallA.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not remove the first scoped generation-adoption fixture.");
    auto generationUninstallB = runtime.Uninstall(preview, isolatedModule);
    Require(generationUninstallB &&
                WaitFor(runtime, scheduler, generationUninstallB.Value()).State ==
                    RuntimeChangeState::Published &&
                !worlds.HasModuleBinding(main, isolatedModule) &&
                !worlds.HasModuleBinding(preview, isolatedModule),
            "Could not clean up the scoped generation-adoption fixtures.");

    Result<RuntimeChangeTicket> retainedProvisional =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run",
            "The retained provisional request worker did not run.");
    std::thread retainedProvisionalWorker([&] {
        retainedProvisional = runtime.SetValidationMode(
            preview, ValidationMode::Debug);
    });
    retainedProvisionalWorker.join();
    Require(retainedProvisional &&
                WaitFor(
                    runtime,
                    scheduler,
                    retainedProvisional.Value()).State ==
                    RuntimeChangeState::Published,
            "The retained provisional Ticket did not publish.");

    // Coordinator keeps at least 64 records while RuntimeControl keeps 160
    // for this configuration. Churn beyond the smaller internal window and
    // then prove that public direct/provisional terminal history remains the
    // authoritative source after acknowledged Coordinator records are gone.
    RuntimeChangeTicket recentPublished;
    for (std::size_t index = 0; index < 72; ++index) {
        const auto mode = index % 2 == 0
                              ? ValidationMode::Safe
                              : ValidationMode::Debug;
        auto churn = runtime.SetValidationMode(preview, mode);
        Require(churn &&
                    WaitFor(runtime, scheduler, churn.Value()).State ==
                        RuntimeChangeState::Published,
                "Could not churn beyond the Coordinator Ticket history limit.");
        recentPublished = churn.Value();
    }
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                runtime.PrepareForEpoch().ErrorCode == 0,
            "RuntimeControl could not flush retained Ticket history twice.");
    const auto retainedPublished = runtime.Query(publicationA.Value());
    const auto retainedFailed = runtime.Query(moduleStaleReload.Value());
    const auto retainedCancelled = runtime.Query(orderedTicket.Value());
    const auto retainedProvisionalFailed =
        runtime.Query(invalidWorldRequest.Value());
    const auto retainedProvisionalCancelled =
        runtime.Query(provisional.Value());
    const auto retainedProvisionalPublished =
        runtime.Query(retainedProvisional.Value());
    const auto retainedRebase = runtime.Query(publicationB.Value());
    Require(
        retainedPublished.State == RuntimeChangeState::Published &&
            retainedFailed.State == RuntimeChangeState::Failed &&
            retainedFailed.Failure.has_value() &&
            retainedFailed.Failure->Code() ==
                "runtime.publication_closure_stale" &&
            retainedCancelled.State == RuntimeChangeState::Cancelled &&
            retainedProvisionalFailed.State == RuntimeChangeState::Failed &&
            retainedProvisionalFailed.Failure.has_value() &&
            retainedProvisionalCancelled.State ==
                RuntimeChangeState::Cancelled &&
            retainedProvisionalPublished.State ==
                RuntimeChangeState::Published &&
            retainedRebase.State == RuntimeChangeState::Published &&
            retainedRebase.RebaseAttemptCount != 0 &&
            retainedRebase.RebaseAttempts[0].RootFailure.has_value() &&
            retainedRebase.RebaseAttempts[0].RootFailure->Code() ==
                "scheduler.publication_closure_stale",
        "RuntimeControl lost an authoritative terminal state or Rebase attempt after Coordinator history pruning.");
    const auto retainedEvidence = events.Reader().Snapshot();
    Require(
        CountTicketEvents(
            retainedEvidence,
            publicationB.Value(),
            "runtime.change_accepted") == 1 &&
            CountTicketEvents(
                retainedEvidence,
                publicationB.Value(),
                "runtime.publication_rebased") == 1 &&
            CountTicketEvents(
                retainedEvidence,
                publicationB.Value(),
                "runtime.change_published") == 1,
        "Repeated diagnostic flush duplicated accepted, Rebase, or terminal Ticket evidence.");

    const auto queueRejectionsBefore = runtime.Snapshot().RejectedRequests;
    std::vector<RuntimeChangeTicket> fullQueueTickets;
    fullQueueTickets.reserve(controlConfig.MaxQueuedRequests);
    for (std::size_t index = 0;
         index < controlConfig.MaxQueuedRequests;
         ++index) {
        auto queued = deferredInvalid(
            1000u + static_cast<std::uint32_t>(index),
            RuntimeRequestPriority::Background);
        Require(static_cast<bool>(queued),
                "Could not fill the bounded RuntimeControl request queue.");
        fullQueueTickets.push_back(queued.Value());
    }
    const auto queueOverflow = deferredInvalid(
        2000u, RuntimeRequestPriority::Background);
    const auto fullQueueSnapshot = runtime.Snapshot();
    Require(
        !queueOverflow &&
            queueOverflow.GetError().Code() == "runtime.request_queue_full" &&
            fullQueueSnapshot.QueuedRequests ==
                controlConfig.MaxQueuedRequests &&
            fullQueueSnapshot.RejectedRequests ==
                queueRejectionsBefore + 1,
        "Bounded queue backpressure did not reject overflow with its stable error.");
    while (runtime.Snapshot().QueuedRequests != 0) {
        const auto drained = runtime.PrepareForEpoch();
        Require(
            drained.ErrorCode == 0 && drained.DrainedRequests == 1,
            "Could not drain the bounded queue after backpressure testing.");
    }

    auto concurrentCancellationTicket = runtime.SetValidationMode(
        main, ValidationMode::Release);
    Require(static_cast<bool>(concurrentCancellationTicket),
            "Could not create the concurrent cancellation Ticket.");
    progress.Mark("concurrent-ticket-diagnostics");
    std::latch concurrentReady{4};
    std::latch concurrentStart{1};
    Result<RuntimeChangeTicket> concurrentEnqueue =
        Result<RuntimeChangeTicket>::Failure(
            "test.not_run", "The concurrent enqueue worker did not run.");
    RuntimeChangeStatus concurrentQuery;
    Result<void> concurrentCancel = Result<void>::Failure(
        "test.not_run", "The concurrent cancel worker did not run.");
    Result<void> concurrentStop = Result<void>::Success();
    std::thread enqueueWorker([&] {
        concurrentReady.count_down();
        concurrentStart.wait();
        concurrentEnqueue = runtime.SetValidationMode(
            preview, ValidationMode::Safe);
    });
    std::thread queryWorker([&] {
        concurrentReady.count_down();
        concurrentStart.wait();
        // The full queue and concurrent enqueue can evict publicationA.
        // Query a retained direct ticket here. Eviction is checked separately.
        concurrentQuery = runtime.Query(recentPublished);
    });
    std::thread concurrentCancelWorker([&] {
        concurrentReady.count_down();
        concurrentStart.wait();
        concurrentCancel = runtime.Cancel(
            concurrentCancellationTicket.Value());
    });
    std::thread concurrentStopWorker([&] {
        concurrentReady.count_down();
        concurrentStart.wait();
        concurrentStop = runtime.Stop();
    });
    std::atomic<bool> stopDiagnosticReader{false};
    std::atomic<bool> diagnosticReaderFailed{false};
    std::thread diagnosticReader([&] {
        std::uint64_t observedRevision = 0;
        while (!stopDiagnosticReader.load(std::memory_order_acquire)) {
            const auto snapshot = runtime.ReadDiagnosticSnapshot();
            if (snapshot == nullptr ||
                snapshot->SchemaVersion !=
                    HostDiagnosticSnapshot::CurrentSchemaVersion ||
                snapshot->Revision < observedRevision) {
                diagnosticReaderFailed.store(true, std::memory_order_release);
                return;
            }
            observedRevision = snapshot->Revision;
            const auto changes = runtime.ReadDiagnosticChanges(
                snapshot->Events.OldestRevision, 2);
            if (changes.Current == nullptr) {
                diagnosticReaderFailed.store(true, std::memory_order_release);
                return;
            }
        }
    });
    concurrentReady.wait();
    concurrentStart.count_down();
    const auto concurrentFlush = runtime.PrepareForEpoch();
    enqueueWorker.join();
    queryWorker.join();
    concurrentCancelWorker.join();
    concurrentStopWorker.join();
    stopDiagnosticReader.store(true, std::memory_order_release);
    diagnosticReader.join();
    Require(concurrentFlush.ErrorCode == 0, "Concurrent flush failed.");
    Require(bool(concurrentEnqueue), "Concurrent enqueue failed.");
    Require(concurrentQuery.State == RuntimeChangeState::Published,
        concurrentQuery.Failure ? concurrentQuery.Failure->Code() : "Concurrent query lost published status.");
    Require(bool(concurrentCancel), "Concurrent cancellation failed.");
    Require(!diagnosticReaderFailed.load(std::memory_order_acquire),
        "Concurrent diagnostic reader lost its snapshot or saw a revision regression.");
    Require(!concurrentStop && concurrentStop.GetError().Code() == "runtime.wrong_control_thread",
        "Non-owner Stop did not report a control thread violation.");
    Require(runtime.PrepareForEpoch().ErrorCode == 0 &&
                runtime.Query(concurrentCancellationTicket.Value()).State ==
                    RuntimeChangeState::Cancelled,
            "The concurrently cancelled direct Ticket did not settle.");
    Require(runtime.Cancel(concurrentEnqueue.Value()) &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                runtime.Query(concurrentEnqueue.Value()).State ==
                    RuntimeChangeState::Cancelled,
            "The concurrently enqueued provisional Ticket did not cancel cleanly.");
    progress.Mark("concurrent-ticket-settled");

    auto historyEvictionProbe = runtime.SetValidationMode(
        preview, ValidationMode::Release);
    Require(historyEvictionProbe &&
                WaitFor(
                    runtime,
                    scheduler,
                    historyEvictionProbe.Value()).State ==
                    RuntimeChangeState::Published,
            "Could not create the public-history eviction probe Ticket.");
    const auto evidenceBeforeHistoryEviction = runtime.Snapshot();
    for (std::size_t index = 0; index < 300; ++index) {
        const auto mode = index % 2 == 0
                              ? ValidationMode::Safe
                              : ValidationMode::Debug;
        auto churn = runtime.SetValidationMode(preview, mode);
        Require(churn &&
                    WaitFor(runtime, scheduler, churn.Value()).State ==
                        RuntimeChangeState::Published,
                "Could not churn through the public Ticket history window.");
    }
    const auto evictedStatus = runtime.Query(historyEvictionProbe.Value());
    const auto evidenceAfterHistoryEviction = runtime.Snapshot();
    Require(
        evictedStatus.State == RuntimeChangeState::Failed &&
            evictedStatus.Failure.has_value() &&
            evictedStatus.Failure->Code() == "runtime.ticket_unknown" &&
            evidenceAfterHistoryEviction.TicketEvidenceIncomplete &&
            evidenceAfterHistoryEviction.DroppedTicketEvidence >
                evidenceBeforeHistoryEviction.DroppedTicketEvidence,
        "Public Ticket history eviction did not expose a stable EvidenceIncomplete gap.");
    progress.Mark("ticket-history-evicted");

    for (std::size_t index = 0;
         index < EventLog::DefaultCapacity + 32;
         ++index) {
        Require(events.EmitKernel([&] {
                    return Event::Create(
                        Severity::Info,
                        DiagnosticPhase::Runtime,
                        KernelDiagnosticProducer(
                            MakeTypeId("tye.diagnostic.cursor_fixture")),
                        "diagnostic.cursor_fixture",
                        "Host snapshot reader cursor eviction fixture.",
                        {});
                }),
                "Could not fill the diagnostic event window for stale-cursor testing.");
    }
    Require(runtime.PrepareForEpoch().ErrorCode == 0,
            "Could not publish diagnostic metadata after event-window eviction.");
    const auto staleReader = runtime.ReadDiagnosticChanges(1, 4);
    Require(
        staleReader.Current != nullptr &&
            staleReader.Changes.RevisionGap &&
            staleReader.RequiresFullSnapshot &&
            staleReader.Changes.OldestRevision > 1 &&
            staleReader.Changes.Events.size() <= 4,
        "An expired host diagnostic cursor did not require a bounded full-snapshot refresh.");
    progress.Mark("event-window-evicted");

    auto unload = runtime.RequestUnload(otherModule);
    Require(unload &&
                WaitFor(runtime, scheduler, unload.Value()).State ==
                    RuntimeChangeState::Published &&
                !modules.IsLoaded(otherModule),
            "Module unload did not publish at EpochBoundary.");
    progress.Mark("module-unloaded");

    progress.Mark("shutdown-quiesce-retirement");
    auto stopDestroyDefinition = modules.AcquireDefinition(module);
    Require(static_cast<bool>(stopDestroyDefinition) &&
                static_cast<bool>(worlds.InstallModuleBinding(
                    main,
                    stopDestroyDefinition.Value().Owner(),
                    stopDestroyDefinition.Value().Descriptor(),
                    stopDestroyDefinition.Value().CodeLifetime())),
            "Could not pin the Stop destroy fixture generation.");
    auto stopDestroyControl = worlds.AttachLocalControl(
        main,
        OpaqueControlRequest{
            stopDestroyDefinition.Value().Owner(),
            stopDestroyDefinition.Value().ResourceHost(),
            DestroyQuiesceDescriptor(),
            stopDestroyDefinition.Value().CodeLifetime(),
        });
    Require(static_cast<bool>(stopDestroyControl),
            "Could not attach the Stop destroy fixture.");
    stopDestroyDefinition =
        decltype(stopDestroyDefinition)::Failure("released", "released");
    const auto stopDestroyMode =
        worlds.GetValidationMode(main) == ValidationMode::Debug
            ? ValidationMode::Safe
            : ValidationMode::Debug;
    auto stopDestroyPublication = runtime.SetValidationMode(
        main, stopDestroyMode);
    std::shared_ptr<const void> heldStopPublication;
    CapturedPublicationLifetime = &heldStopPublication;
    scheduler_test::SetAccessPublicationHook(&CapturePublicationLifetime);
    Require(stopDestroyPublication &&
                WaitFor(
                    runtime,
                    scheduler,
                    stopDestroyPublication.Value()).State ==
                    RuntimeChangeState::Published &&
                RunEpoch(runtime, scheduler) && pauseAtBoundary(main),
            "Could not publish and pause the Stop destroy fixture.");
    scheduler_test::SetAccessPublicationHook(nullptr);
    CapturedPublicationLifetime = nullptr;
    Require(heldStopPublication != nullptr, "The actual publication hook lifetime was not captured.");
    DestroyQuiesceControl::Reject.store(true, std::memory_order_release);
    auto stopDestroyTicket = runtime.DestroyWorld(main);
    Require(stopDestroyTicket &&
                runtime.PrepareForEpoch().ErrorCode == 0 &&
                runtime.Query(stopDestroyTicket.Value()).State ==
                    RuntimeChangeState::Failed &&
                worlds.Get(main) != nullptr &&
                worlds.Get(main)->State == WorldState::Paused,
            "A failed destroy did not remain available for Stop cleanup.");
    const auto destroyCallsBeforeStop =
        DestroyQuiesceControl::DestroyCalls.load(std::memory_order_acquire);

    Require(static_cast<bool>(
                scheduler.ClearEpochBoundaryHandler(&boundary)),
            "Scheduler did not clear the RuntimeControl boundary handler.");
    worlds.UnbindSchedulerTopology(&scheduler);
    static_cast<void>(
        scheduler.UnregisterRootSystemHost(worlds.GetStaticSystemHost()));
    auto stopLease = modules.AcquireGeneration(module);
    Require(static_cast<bool>(stopLease),
            "Could not retain a generation lease for Stop retry coverage.");
    auto hookBlockedStop = ObserveRuntimeAction("hook-blocked.Stop", [&] { return runtime.Stop(); });
    Require(!hookBlockedStop && hookBlockedStop.GetError().Code() == "runtime.publication_readers_pending" &&
        runtime.Snapshot().State == RuntimeControlState::StoppingBlocked && worlds.Get(main) != nullptr &&
        DestroyQuiesceControl::DestroyCalls.load(std::memory_order_acquire) == destroyCallsBeforeStop,
        "Stop released World/Coordinator ownership while an original publication hook holder remained.");
    heldStopPublication.reset();
    auto quiesceBlockedStop = ObserveRuntimeAction("quiesce-blocked.Stop", [&] { return runtime.Stop(); });
    Require(!quiesceBlockedStop &&
                quiesceBlockedStop.GetError().Code() ==
                    "world.destroy_quiesce_busy" &&
                runtime.Snapshot().State ==
                    RuntimeControlState::StoppingBlocked &&
                !budget->OrdinaryAdmissionOpen() &&
                worlds.Get(main) != nullptr &&
                worlds.Get(main)->State == WorldState::Paused &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) == destroyCallsBeforeStop,
            "RuntimeControl destroyed a World after a Control vetoed shutdown Quiesce.");
    DestroyQuiesceControl::Reject.store(false, std::memory_order_release);
    DestroyQuiesceControl::RejectCommit.store(true, std::memory_order_release);
    auto retirementBlockedStop = ObserveRuntimeAction("retirement-blocked.Stop", [&] { return runtime.Stop(); });
    Require(!retirementBlockedStop &&
                retirementBlockedStop.GetError().Code() ==
                    "world.shutdown_retirement_blocked" &&
                runtime.Snapshot().State ==
                    RuntimeControlState::StoppingBlocked &&
                worlds.Get(main) != nullptr &&
                worlds.Get(main)->State == WorldState::Destroying &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) == destroyCallsBeforeStop,
            "RuntimeControl destroyed a World whose Commit callback retained a retirement blocker.");
    DestroyQuiesceControl::RejectCommit.store(false, std::memory_order_release);
    auto leaseBlockedStop = ObserveRuntimeAction("lease-blocked.Stop", [&] { return runtime.Stop(); });
    Require(!leaseBlockedStop &&
                leaseBlockedStop.GetError().Code() ==
                    "runtime.stop_leases_busy" &&
                runtime.Snapshot().State ==
                    RuntimeControlState::StoppingBlocked &&
                worlds.Get(main) == nullptr &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) == destroyCallsBeforeStop + 1,
            "RuntimeControl did not retain module ownership while a generation lease was active: code=" +
                (leaseBlockedStop.IsSuccess()
                     ? std::string{"success"}
                     : std::string(leaseBlockedStop.GetError().Code())) +
                ", world=" +
                std::to_string(worlds.Get(main) != nullptr) +
                ", destroys=" +
                std::to_string(
                    DestroyQuiesceControl::DestroyCalls.load(
                        std::memory_order_acquire) -
                    destroyCallsBeforeStop));
    stopLease = decltype(stopLease)::Failure("released", "released");
    for (const char* fault : {"retire_close", "retire_shadow"}) {
        Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE", fault, 1) == 0,
                "Could not inject RuntimeControl Stop physical blocker.");
        const auto physicalStop = ObserveRuntimeAction("physical.Stop", [&] { return runtime.Stop(); });
        const auto physicalRetry = ObserveRuntimeAction("physical-retry.Stop", [&] { return runtime.Stop(); });
        Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
                "Could not clear RuntimeControl Stop physical blocker.");
        Require(!physicalStop && !physicalRetry &&
                    runtime.Snapshot().State == RuntimeControlState::StoppingBlocked,
                "RuntimeControl Stop incorrectly completed with pending physical retirement.");
    }
    Require(ObserveRuntimeAction("final.Stop", [&] { return runtime.Stop(); }) &&
                ObserveRuntimeAction("idempotent.Stop", [&] { return runtime.Stop(); }) &&
                runtime.Snapshot().State == RuntimeControlState::Stopped &&
                runtime.Snapshot().PendingChanges == 0 &&
                runtime.Snapshot().WatchedModules == 0 &&
                !modules.IsLoaded(module) && worlds.Get(main) == nullptr &&
                DestroyQuiesceControl::DestroyCalls.load(
                    std::memory_order_acquire) ==
                    destroyCallsBeforeStop + 1 &&
                ModuleCallbacksInsideEpochBoundary.load(
                    std::memory_order_acquire) == 0,
            "RuntimeControl Stop was not idempotent or retained runtime state.");
    progress.Mark("runtime-stopped");
    const auto stoppedDiagnostic = runtime.ReadDiagnosticSnapshot();
    const auto diagnosticEmergencyIndex =
        static_cast<std::size_t>(
            BudgetAdmissionCategory::DiagnosticCritical) - 1;
    Require(
        stoppedDiagnostic != nullptr &&
            stoppedDiagnostic->Runtime.State ==
                RuntimeControlState::Stopped &&
            stoppedDiagnostic->Budget.has_value() &&
            stoppedDiagnostic->Budget
                    ->EmergencyCategoryUsed[diagnosticEmergencyIndex] != 0,
        "RuntimeControl Stop did not preserve a final snapshot in the diagnostic emergency reserve.");
    const auto stoppedStatus = runtime.Query(unload.Value());
    Require(
        stoppedStatus.State == RuntimeChangeState::Published &&
            !runtime.Cancel(unload.Value()),
        "RuntimeControl did not preserve authoritative terminal Ticket history across Stop.");
    Require(!runtime.EvaluateAssemblyCandidate(
                projectSession.Current().Assembly),
            "stopped RuntimeControl evaluated an Assembly candidate.");
    const auto restart = runtime.Start(
        projectSession.Current().Assembly);
    Require(
        !restart && restart.GetError().Code() == "runtime.start_not_allowed",
        "a stopped RuntimeControl instance accepted a second Session.");
    const auto projectModule = projectSession.Module();
    Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                     "retire_close", 1) == 0,
            "Could not inject Project Close physical blocker.");
    const auto blockedClose = projectSession.Close();
    const auto blockedCloseRetry = projectSession.Close();
    Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not clear Project Close physical blocker.");
    Require(!blockedClose && !blockedCloseRetry &&
                projectSession.Module() == projectModule &&
                !modules.IsLoaded(projectModule),
            "Project Close lost ownership of its committed physical retirement.");
    Require(projectSession.Close() &&
                !modules.IsLoaded(projectModule),
            "ProjectManager did not close after RuntimeControl stopped.");
    progress.Mark("project-closed");
    std::error_code cleanupError;
    std::filesystem::remove_all(root, cleanupError);
    progress.Mark("owner-teardown");
    return 0;
}

}  // namespace

std::atomic<unsigned> IdentityDispatchCount{0};
const char* ObserveIdentityDispatch() noexcept { ++IdentityDispatchCount; return nullptr; }

static void TestPublicTicketIdentities() {
    using runtime_control_test::ControlIdentity;
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    bool allValid = true;
    for (unsigned scenario = 0; scenario != 5; ++scenario) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(made.IsSuccess(), "Public identity original budget failed");
        auto budget = std::move(made).Value();
        bool observed = false;
        {
            EventLog events;
            ResourceManager resources(events, budget.get());
            ModuleManager modules(events, budget.get());
            modules.BindResourceManager(resources);
            WorldManager worlds(events);
            Executor executor;
            Scheduler scheduler(executor, events);
            int boundary = 0;
            Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()) &&
                scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {}, [](void*) noexcept {}, {},
                    [](void*) noexcept { return true; }}), "Public identity root/boundary setup failed");
            RuntimeControlConfig config;
            config.MaxQueuedRequests = 2;
            config.MaxRequestsPerEpoch = 2;
            config.MaxPendingChanges = 2;
            RuntimeControl runtime(resources, modules, worlds, scheduler, events, config, budget.get());
            RuntimeAssemblyPlan plan;
            for (const auto* key : {"identity-a", "identity-b"}) {
                RuntimeWorldPlan world;
                world.Key = key; world.Name = key; world.StartActive = true;
                plan.Worlds.push_back(std::move(world));
            }
            Require(runtime.Start(plan).IsSuccess(), "Public identity startup failed");
            const auto a = runtime.FindWorldByKey("identity-a");
            const auto b = runtime.FindWorldByKey("identity-b");
            Require(a.IsValid() && b.IsValid(), "Public identity Worlds missing");
            RuntimeRequestOptions deferred; deferred.Deferred = true;
            if (scenario < 2) {
                auto old = runtime.SetValidationMode(a, ValidationMode::Safe, deferred);
                Require(old.IsSuccess(), "Original deferred identity was not accepted");
                bool evicted = true;
                if (scenario == 1) {
                    Require(runtime.Cancel(old.Value()).IsSuccess(), "Original queued cancellation failed");
                    static_cast<void>(runtime.PrepareForEpoch());
                    for (unsigned index = 0; index != 70; ++index) {
                        auto item = runtime.SetValidationMode(a, ValidationMode::Safe, deferred);
                        Require(item && runtime.Cancel(item.Value()), "Public history eviction request failed");
                        static_cast<void>(runtime.PrepareForEpoch());
                    }
                    const auto stale = runtime.Query(old.Value());
                    evicted = stale.Failure && stale.Failure->Code() == "runtime.ticket_unknown";
                }
                Require(runtime_control_test::SeedNextControlIdentityForTesting(
                    runtime, ControlIdentity::Coordinator, old.Value().RequestGeneration),
                    "Could not advance the original idle coordinator to the public identity");
                auto direct = runtime.SetValidationMode(a, ValidationMode::Safe);
                const bool distinct = direct && direct.Value() != old.Value();
                bool lateCancelIgnored = true;
                if (scenario == 1 && direct) {
                    Require(runtime_control_test::DispatchQueuedCancellationForTesting(runtime, old.Value()),
                        "Could not dispatch the original late queued Cancel on its control owner");
                    const auto current = runtime.Query(direct.Value());
                    lateCancelIgnored = current.State != RuntimeChangeState::Cancelled &&
                        current.State != RuntimeChangeState::Failed;
                }
                const auto oldStatus = runtime.Query(old.Value());
                const bool stayedEvicted = scenario == 0 ||
                    (oldStatus.Failure && oldStatus.Failure->Code() == "runtime.ticket_unknown");
                bool oldCancelled = true;
                if (scenario == 0) oldCancelled = runtime.Cancel(old.Value()).IsSuccess();
                const bool newCancelled = direct && runtime.Cancel(direct.Value()).IsSuccess();
                observed = evicted && distinct && stayedEvicted && lateCancelIgnored && oldCancelled && newCancelled;
                std::cout << "public_mapping scenario=" << scenario << " old=" << old.Value().RequestGeneration
                    << " direct=" << (direct ? direct.Value().RequestGeneration : 0)
                    << " distinct=" << distinct << " old_unknown=" << stayedEvicted
                    << " late_cancel_ignored=" << lateCancelIgnored << '\n';
            } else {
                const auto kind = scenario == 2 ? ControlIdentity::PublicTicket :
                    scenario == 3 ? ControlIdentity::QueueSequence : ControlIdentity::EvidenceSequence;
                Require(runtime_control_test::SeedNextControlIdentityForTesting(runtime, kind, maximum - 1) &&
                    !runtime_control_test::SeedNextControlIdentityForTesting(runtime, kind, maximum - 2) &&
                    !runtime_control_test::SeedNextControlIdentityForTesting(runtime, kind, 0),
                    "Public identity seed rewound, reset or failed to advance the original counter");
                auto first = runtime.SetValidationMode(a, ValidationMode::Safe, deferred);
                auto second = scenario == 3 ? runtime.SetValidationMode(b, ValidationMode::Safe, deferred) :
                    runtime.SetValidationMode(b, ValidationMode::Safe);
                bool issued = first && second && first.Value() != second.Value();
                if (scenario == 2) issued = issued && first.Value().RequestGeneration == maximum - 1 &&
                    second.Value().RequestGeneration == maximum;
                if (scenario == 3) {
                    IdentityDispatchCount = 0;
                    runtime_control_test::SetRequestDispatchFailureHook(&ObserveIdentityDispatch);
                    static_cast<void>(runtime.PrepareForEpoch());
                    runtime_control_test::SetRequestDispatchFailureHook(nullptr);
                    issued = issued && IdentityDispatchCount == 2;
                }
                const auto expected = scenario == 2 ? "runtime.request_ticket_exhausted" :
                    scenario == 3 ? "runtime.request_queue_sequence_exhausted" : "runtime.ticket_history_exhausted";
                bool sticky = true;
                for (unsigned repeat = 0; repeat != 2; ++repeat) {
                    auto rejected = runtime.SetValidationMode(a, ValidationMode::Safe, deferred);
                    sticky = sticky && !rejected && rejected.GetError().Code() == expected;
                }
                sticky = sticky && !runtime_control_test::SeedNextControlIdentityForTesting(runtime, kind, maximum) &&
                    !runtime_control_test::SeedNextControlIdentityForTesting(runtime, kind, 1);
                const bool firstCancelled = first && runtime.Cancel(first.Value()).IsSuccess();
                const bool secondCancelled = second && runtime.Cancel(second.Value()).IsSuccess();
                static_cast<void>(runtime.PrepareForEpoch());
                bool directRetention = false;
                if (scenario != 3) {
                    auto rejected = runtime.SetValidationMode(a, ValidationMode::Safe);
                    const auto directError = scenario == 2 ? "runtime.request_ticket_exhausted" :
                        "runtime.ticket_history_unavailable";
                    directRetention = !rejected && rejected.GetError().Code() == directError;
                    static_cast<void>(runtime.PrepareForEpoch());
                } else {
                    auto independent = runtime.SetValidationMode(a, ValidationMode::Safe);
                    directRetention = independent && runtime.Cancel(independent.Value()).IsSuccess();
                }
                observed = issued && sticky && firstCancelled && secondCancelled && directRetention &&
                    runtime.Snapshot().PendingChanges == 0;
                std::cout << "public_boundary scenario=" << scenario << " issued=" << issued
                    << " sticky=" << sticky << " direct_retention_ok=" << directRetention << '\n';
            }
            Require(runtime.Stop().IsSuccess() && scheduler.ClearEpochBoundaryHandler(&boundary),
                "Public identity stop did not finish original physical cleanup");
        }
        const auto settled = budget->Snapshot();
        const bool refunded = settled.Global.ChargedBytes == 0 && settled.Global.ReservedBytes == 0;
        std::cout << "public_identity_scenario=" << scenario << " mapping_ok=" << observed
            << " refunded=" << refunded << '\n';
        allValid = allValid && observed && refunded;
    }
    Require(allValid, "Public/actual identity collision, revival or final-value rejection reached the original RuntimeControl");
}

static void TestTicketHistoryFailureObservation() {
    EventLog events;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(made.IsSuccess(), "Ticket failure observer ledger failed.");
    auto budget = std::move(made).Value();
    ResourceManager resources(events, budget.get());
    ModuleManager modules(events, budget.get());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    Executor executor;
    Scheduler scheduler(executor, events);
    RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
        worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Ticket failure observer root failed.");
    RuntimeAssemblyPlan plan;
    RuntimeWorldPlan world; world.Key = "ticket-observer"; world.Name = "Ticket Observer";
    world.Validation = ValidationMode::Debug; world.StartActive = true;
    plan.Worlds.push_back(std::move(world));
    auto started = runtime.Start(plan);
    Require(started.IsSuccess(), "Ticket failure observer startup failed.");
    auto selected = runtime.FindWorldByKey("ticket-observer");
    Require(selected.IsValid(), "Ticket failure observer World missing.");
    std::atomic<bool> observing{false}, finish{false};
    std::atomic<unsigned> observations{0};
    std::jthread observer([&] {
        observing = true;
        while (!finish.load(std::memory_order_acquire)) {
            const auto view = runtime.Snapshot();
            static_cast<void>(view);
            ++observations;
        }
    });
    struct FinishObserver { std::atomic<bool>& Finish; ~FinishObserver() { Finish = true; } } finishObserver{finish};
    while (!observing) std::this_thread::yield();
    const auto initial = runtime.Snapshot();
    for (unsigned attempt = 0; attempt != 32; ++attempt) {
        runtime_control_test::FailNextTicketHistoryPublish();
        auto rejected = runtime.SetValidationMode(selected, ValidationMode::Safe);
        Require(!rejected && rejected.GetError().Code() == "runtime.ticket_history_unavailable",
            "Failed public history publication lost its original refusal.");
        const auto progress = runtime.PrepareForEpoch();
        Require(progress.ErrorCode == 0, "Failed public history cleanup lost coordinator progress.");
        const auto view = runtime.Snapshot();
        Require(view.TicketEvidenceIncomplete && view.DroppedTicketEvidence == initial.DroppedTicketEvidence + attempt + 1 &&
            view.QueuedRequests == 0 && view.PendingChanges == 0,
            "Failed public history publication stranded a request or lost its exact evidence count.");
    }
    finish = true; observer.join();
    Require(observations != 0, "Ticket history observer did not query the actual public snapshot.");
    auto next = runtime.SetValidationMode(selected, ValidationMode::Safe);
    Require(next.IsSuccess() && runtime.Cancel(next.Value()), "Ticket history failure did not recover normal admission.");
    Require(runtime.Stop().IsSuccess(), "Ticket failure observer did not physically stop.");
    std::cout << "public history failure: attempts=32 concurrent_snapshots=" << observations
        << " original_error=1 evidence_count=exact retry=1 stopped=1\n";
}

int main(int argumentCount, char** arguments) {
    try {
        if (argumentCount == 2 && std::string_view(arguments[1]) == "--public-ticket-identities") {
            TestPublicTicketIdentities();
            return 0;
        }
        if (argumentCount == 2 && std::string_view(arguments[1]) == "--ticket-history-failure") {
            TestTicketHistoryFailureObservation();
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--request-identity-exhaustion") {
            TestCoordinatorRequestIdentityExhaustion(arguments[2]);
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--static-uninstall-async") {
            TestStaticUninstallAsyncIsolation(arguments[2]);
            return 0;
        }
        if (argumentCount == 4 && std::string_view(arguments[1]) == "--source-watch") {
            TestRuntimeSourceWatch(arguments[2], arguments[3]);
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--module-unload-visibility") {
            TestUnloadPublicationHonorsVisibilityGate(arguments[2], true);
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--unload-visibility") {
            TestUnloadPublicationHonorsVisibilityGate(arguments[2]);
            return 0;
        }
        Require(argumentCount == 10,
                "Expected ProjectManager and eight runtime module paths.");
        TestTicketHistoryFailureObservation();
        TraceRuntimeActions = true;
        ObserveRuntimeCase("main.module-unload-visibility", [&] { TestUnloadPublicationHonorsVisibilityGate(arguments[2], true); });
        ObserveRuntimeCase("main.unload-visibility", [&] { TestUnloadPublicationHonorsVisibilityGate(arguments[2]); });
        ObserveRuntimeCase("main.staged-unload", [&] { TestStagedWorldInstallationBlocksUnload(arguments[2]); });
        ObserveRuntimeCase("main.grant-static", [&] { TestGrantClaimCoordinatorCleanup(arguments[9], 1); });
        ObserveRuntimeCase("main.grant-world", [&] { TestGrantClaimCoordinatorCleanup<WorldCommandSystemHost>(arguments[9], 2); });
        ObserveRuntimeCase("main.grant-static-reject", [&] { TestGrantClaimCoordinatorCleanup(arguments[2], 1, true); });
        ObserveRuntimeCase("main.grant-world-reject", [&] { TestGrantClaimCoordinatorCleanup<WorldCommandSystemHost>(arguments[2], 2, true); });
        ObserveRuntimeCase("main.grant-default", [&] { TestGrantClaimCoordinatorCleanup(arguments[2]); });
        ObserveRuntimeCase("main.reload-observations", [&] { TestReloadCommitObservations(arguments[2], arguments[3]); });
        return ObserveRuntimeCase("main.Run", [&] { return Run(
            arguments[1],
            arguments[2],
            arguments[3],
            arguments[4],
            arguments[5],
            arguments[6],
            arguments[7],
            arguments[8]); });
    } catch (const std::exception& exception) {
        std::cerr << "runtime control test failed: " << exception.what()
                  << '\n';
        return 1;
    }
}
