#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTestHooks.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <system_error>
#include <type_traits>
#include <unordered_set>
#include <utility>

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>

namespace tye {
namespace {
std::atomic<runtime_control_test::ControlMutexHook> ControlMutexHookForTesting{nullptr};
std::atomic<bool> FailNextTicketHistoryPublishFlag{false};
std::atomic<runtime_control_test::UnloadObservationHook> UnloadObservationHookForTesting{nullptr};
class UnloadObservationScope final {
public:
    UnloadObservationScope() noexcept : _hook(UnloadObservationHookForTesting.load(std::memory_order_acquire)) {
        if (_hook) _hook(true);
    }
    ~UnloadObservationScope() { if (_hook) _hook(false); }
private:
    runtime_control_test::UnloadObservationHook _hook;
};

std::atomic<runtime_control_test::CoordinatorLockHook>
    CoordinatorLockHookForTesting{nullptr};
std::atomic<runtime_control_test::RebaseEvidenceStorageHook>
    RebaseEvidenceStorageHookForTesting{nullptr};
std::atomic<runtime_control_test::RequestDispatchFailureHook>
    RequestDispatchFailureHookForTesting{nullptr};
std::atomic<runtime_control_test::StartupHook> StartupHookForTesting{nullptr};
bool RejectStartup(runtime_control_test::StartupPhase phase) noexcept {
    const auto hook = StartupHookForTesting.load(std::memory_order_acquire);
    return hook && hook(phase);
}

std::uintptr_t CurrentThreadToken() noexcept {
    static thread_local const std::uint8_t token = 0;
    return reinterpret_cast<std::uintptr_t>(&token);
}

bool IsTerminalRuntimeState(RuntimeChangeState state) noexcept {
    return state == RuntimeChangeState::Published ||
           state == RuntimeChangeState::Failed ||
           state == RuntimeChangeState::Cancelled;
}

BudgetReservation HoldEmergencyBudget(
    BudgetLedger* budget,
    BudgetAdmissionCategory category,
    TypeId domain,
    std::uint64_t ticket = 0) noexcept {
    if (budget == nullptr) return {};
    auto reserved = budget->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Runtime,
        category,
        BudgetValueKind::Estimated,
        1,
        1,
        BudgetScopeOwner{domain, ticket, 1},
        ticket,
        0,
        BudgetEmergencyStorageBytesPerReservation,
    });
    if (!reserved) return {};
    auto token = std::move(reserved).Value();
    if (!token.Commit()) return {};
    return token;
}

std::size_t SaturatingMultiply(
    std::size_t value,
    std::size_t multiplier) noexcept {
    if (multiplier != 0 &&
        value > std::numeric_limits<std::size_t>::max() / multiplier) {
        return std::numeric_limits<std::size_t>::max();
    }
    return value * multiplier;
}

std::size_t TicketHistoryLimit(
    const RuntimeControlConfig& config) noexcept {
    return std::max({
        std::size_t{64},
        SaturatingMultiply(config.MaxQueuedRequests, 4),
        SaturatingMultiply(config.MaxPendingChanges, 4),
    });
}

RuntimeChangeStatus UnknownTicketStatus() {
    RuntimeChangeStatus status;
    status.State = RuntimeChangeState::Failed;
    status.Failure = Error{
        "runtime.ticket_unknown",
        "The runtime change ticket is unknown to this RuntimeControl."};
    return status;
}

std::string DescribeBuildTicket(const ExecutionBuildTicket& ticket) {
    return std::to_string(ticket.RequestGeneration) + "/" +
           std::to_string(ticket.BasePlanGeneration) + "/" +
           std::to_string(ticket.BaseVersion.TopologyRevision) + ":" +
           std::to_string(ticket.BaseVersion.BindingRevision) + ":" +
           std::to_string(ticket.BaseVersion.CodeRevision);
}

RuntimeAssemblyPlan NormalizeAssembly(RuntimeAssemblyPlan plan) {
    const auto pathLess = [](const auto& left, const auto& right) {
        return left.generic_string() < right.generic_string();
    };
    std::sort(
        plan.Modules.begin(), plan.Modules.end(),
        [&](const RuntimeModulePlan& left, const RuntimeModulePlan& right) {
            if (left.Manifest != right.Manifest) {
                return pathLess(left.Manifest, right.Manifest);
            }
            return left.Watch < right.Watch;
        });
    std::sort(plan.StaticInstall.begin(), plan.StaticInstall.end());
    for (auto& world : plan.Worlds) {
        std::sort(world.Install.begin(), world.Install.end());
    }
    std::sort(
        plan.Worlds.begin(), plan.Worlds.end(),
        [](const RuntimeWorldPlan& left, const RuntimeWorldPlan& right) {
            return left.Key < right.Key;
        });
    if (plan.Resources.has_value()) {
        auto& resources = *plan.Resources;
        std::sort(resources.Representations.begin(), resources.Representations.end(),
            [](const ResourceRepresentationSelection& left,
               const ResourceRepresentationSelection& right) {
                return left.StableType < right.StableType;
            });
        std::sort(
            resources.DataCatalogs.begin(), resources.DataCatalogs.end(),
            [](const ResourceDataCatalogManifest& left,
               const ResourceDataCatalogManifest& right) {
                return left.CatalogId < right.CatalogId;
            });
        for (auto& importer : resources.Importers) {
            std::sort(importer.Extensions.begin(), importer.Extensions.end());
        }
        std::sort(
            resources.Importers.begin(), resources.Importers.end(),
            [](const ResourceImporterManifest& left,
               const ResourceImporterManifest& right) {
                return left.ModuleId < right.ModuleId;
            });
    }
    return plan;
}

}  // namespace

namespace runtime_control_test {
void SetUnloadObservationHook(UnloadObservationHook hook) noexcept {
    UnloadObservationHookForTesting.store(hook, std::memory_order_release);
}
void FailNextTicketHistoryPublish() noexcept {
    FailNextTicketHistoryPublishFlag.store(true, std::memory_order_release);
}
void SetStartupHook(StartupHook hook) noexcept {
    StartupHookForTesting.store(hook, std::memory_order_release);
}

void SetCoordinatorLockHook(CoordinatorLockHook hook) noexcept {
    CoordinatorLockHookForTesting.store(hook, std::memory_order_release);
}

void SetRebaseEvidenceStorageHook(
    RebaseEvidenceStorageHook hook) noexcept {
    RebaseEvidenceStorageHookForTesting.store(
        hook, std::memory_order_release);
}

bool RejectRebaseEvidenceStorage() noexcept {
    const auto hook = RebaseEvidenceStorageHookForTesting.load(
        std::memory_order_acquire);
    return hook != nullptr && hook();
}

void SetRequestDispatchFailureHook(
    RequestDispatchFailureHook hook) noexcept {
    RequestDispatchFailureHookForTesting.store(
        hook, std::memory_order_release);
}

const char* RequestDispatchFailure() noexcept {
    const auto hook = RequestDispatchFailureHookForTesting.load(
        std::memory_order_acquire);
    return hook == nullptr ? nullptr : hook();
}

}  // namespace runtime_control_test

static_assert(std::is_nothrow_move_constructible_v<RuntimeChangeStatus>);
static_assert(std::is_nothrow_move_assignable_v<RuntimeChangeStatus>);
static_assert(std::is_nothrow_move_assignable_v<std::optional<RuntimeAssemblyPlan>>);

struct RuntimeControl::StartupTransaction final {
    RuntimeStartupState State;
    std::optional<PreparedRuntimeStartup> Prepared;
    std::optional<ResourceConfigurationTransaction> Configuration;
    ExecutionBuildTicket Build;
    bool Claimed = false;
    bool Published = false;
    bool ResourceCommitted = false;
};

RuntimeControl::RuntimeControl(
    ResourceManager& resources,
    ModuleManager& modules,
    WorldManager& worlds,
    Scheduler& scheduler,
    EventLog& events,
    RuntimeControlConfig config,
    BudgetLedger* budget)
    : _resources(resources),
      _modules(modules),
      _worlds(worlds),
      _scheduler(scheduler),
      _events(events),
      _budget(budget),
      _config(config),
      _startup(modules, worlds, events, budget),
      _changes(std::make_unique<RuntimeChangeCoordinator>(
          modules, worlds, scheduler, config, budget)) {
    if (_config.MaxQueuedRequests == 0) {
        _config.MaxQueuedRequests = 1;
    }
    if (_config.MaxRequestsPerEpoch == 0) {
        _config.MaxRequestsPerEpoch = 1;
    }
    _config.MaxRequestsPerEpoch = std::min(
        _config.MaxRequestsPerEpoch, _config.MaxQueuedRequests);
    if (_config.RequestAgingEpochs == 0) {
        _config.RequestAgingEpochs = 1;
    }
    _config.MaxAutomaticRetries = std::min<std::uint32_t>(
        _config.MaxAutomaticRetries, 16);
    static_cast<void>(PublishDiagnosticSnapshot());
}

class RuntimeControl::OwnerOperation final {
public:
    explicit OwnerOperation(RuntimeControl& owner, bool allowUnbound = false) noexcept : _owner(owner) {
        auto lock = owner.LockControlMutex(owner._ownerThreadMutex);
        if ((owner._ownerThread == std::this_thread::get_id() ||
             (allowUnbound && owner._ownerThread == std::thread::id{})) && !owner._ownerOperationActive) {
            owner._ownerOperationActive = true;
            _held = true;
        }
    }
    ~OwnerOperation() {
        if (!_held) return;
        auto lock = _owner.LockControlMutex(_owner._ownerThreadMutex);
        _owner._ownerOperationActive = false;
    }
    explicit operator bool() const noexcept { return _held; }
    OwnerOperation(const OwnerOperation&) = delete;
    OwnerOperation& operator=(const OwnerOperation&) = delete;
private:
    RuntimeControl& _owner;
    bool _held = false;
};

namespace runtime_control_test {
void SetControlMutexHook(ControlMutexHook hook) noexcept {
    ControlMutexHookForTesting.store(hook, std::memory_order_release);
}
struct ControlIdentityAccess final {
    static bool Seed(RuntimeControl& control, ControlIdentity kind, std::uint64_t next) noexcept {
        RuntimeControl::OwnerOperation operation(control);
        if (!operation || next == 0) return false;
        if (kind == ControlIdentity::Coordinator) {
            auto lock = control.LockControlMutex(control._coordinatorMutex);
            return control._changes && SeedNextCoordinatorRequestIdentityForTesting(*control._changes, next);
        }
        auto lock = control.LockControlMutex(control._requestMutex);
        auto* counter = kind == ControlIdentity::PublicTicket ? &control._nextPublicRequestGeneration
            : kind == ControlIdentity::QueueSequence ? &control._nextQueueSequence
            : kind == ControlIdentity::EvidenceSequence ? &control._nextTicketEvidenceSequence
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
            : kind == ControlIdentity::DiagnosticSnapshot ? &control._nextDiagnosticSnapshotRevision : nullptr;
#else
            : nullptr;
#endif
        if (!counter || *counter == 0 || next < *counter) return false;
        *counter = next;
        return true;
    }
    static bool CancelQueued(RuntimeControl& control, RuntimeChangeTicket ticket) noexcept {
        RuntimeControl::OwnerOperation operation(control);
        if (!operation) return false;
        control.ProcessRequest({RuntimeControl::RequestKind::Cancel, ticket, {}, ticket.Module});
        return true;
    }
};
bool SeedNextControlIdentityForTesting(RuntimeControl& control, ControlIdentity kind, std::uint64_t next) noexcept {
    return ControlIdentityAccess::Seed(control, kind, next);
}
bool DispatchQueuedCancellationForTesting(RuntimeControl& control, RuntimeChangeTicket ticket) noexcept {
    return ControlIdentityAccess::CancelQueued(control, ticket);
}
} // namespace runtime_control_test

RuntimeControl::~RuntimeControl() {
    // The retaining Host calls Stop until callback ownership is returned.
    // Destroying an object concurrently with an operation is not a legal C++
    // lifetime; fail closed rather than free late callback dependencies.
    OwnerOperation operation(*this, true);
    if ((!operation && _changes != nullptr) || !ForceStop()) std::terminate();
}

Result<void> RuntimeControl::RequireStarted() const {
    auto lock = LockControlMutex(_stateMutex);
    return _controlState == RuntimeControlState::Running && _state != nullptr
               ? Result<void>::Success()
               : Result<void>::Failure(
                     "runtime.not_started",
                     "RuntimeControl requires one successfully opened project.");
}

void RuntimeControl::RecordBoundaryFailure(
    std::string_view code, std::string_view message) noexcept {
    try {
        auto lock = LockControlMutex(_stateMutex);
        _lastFailure = Error{std::move(code), std::move(message)};
    } catch (...) {
    }
}

Result<RuntimeStartupState> RuntimeControl::Start(
    const RuntimeAssemblyPlan& plan) {
    if (!ClaimOwnerThread()) {
        return Result<RuntimeStartupState>::Failure(
            "runtime.wrong_control_thread",
            "RuntimeControl::Start must be called by its control thread.");
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeStartupState>::Failure("runtime.control_operation_busy",
        "Another control operation owns startup preparation.");
    {
        auto lock = LockControlMutex(_stateMutex);
        if (_controlState != RuntimeControlState::Cold) {
            return Result<RuntimeStartupState>::Failure(
                "runtime.start_not_allowed",
                "A RuntimeControl instance may be started only once.");
        }
        _controlState = RuntimeControlState::Starting;
    }
    std::optional<RuntimeAssemblyPlan> activeAssembly;
    try {
        activeAssembly.emplace(NormalizeAssembly(plan));
        auto transaction = std::make_shared<StartupTransaction>();
        auto lock = LockControlMutex(_stateMutex);
        _startupTransaction = std::move(transaction);
        _state = &_startupTransaction->State;
    } catch (...) {
        const Error failure{
            "runtime.assembly_copy_failed",
            "RuntimeControl could not retain the normalized assembly plan."};
        auto lock = LockControlMutex(_stateMutex);
        _lastFailure = failure;
        _controlState = RuntimeControlState::Faulted;
        return Result<RuntimeStartupState>::Failure(failure);
    }
    const auto failAfterStartup = [&](const Error& failure) {
        StopWatcher();
        auto cleaned = RollbackStartup();
        Error reported = failure;
        std::shared_ptr<StartupTransaction> retired;
        {
            auto lock = LockControlMutex(_stateMutex);
            if (!cleaned) {
                reported = Error::Compose("runtime.startup_cleanup_blocked",
                    {failure.Code(), ": ", failure.Message(), "; cleanup blocked: ",
                     cleaned.GetError().Code(), ": ", cleaned.GetError().Message()});
                _controlState = RuntimeControlState::StoppingBlocked;
            } else {
                _controlState = RuntimeControlState::Faulted;
                _state = nullptr;
                retired = std::move(_startupTransaction);
            }
            _lastFailure = reported;
            _boundaryControlState.store(
                _controlState, std::memory_order_release);
        }
        return Result<RuntimeStartupState>::Failure(failure);
    };

    try {
        auto& startup = *_startupTransaction;
        auto claimed = _scheduler.ClaimColdStartup(&startup);
        if (!claimed) return failAfterStartup(claimed.GetError());
        startup.Claimed = true;
        if (_scheduler._registeredRoot != &_worlds.GetStaticSystemHost())
            return failAfterStartup(Error{"runtime.startup_scheduler_root_missing",
                "Host must register its WorldManager root and scope before Start."});
        if (_budget != nullptr) _budget->OpenOrdinaryAdmission();
        auto prepared = _startup.Prepare(plan);
        if (!prepared) return failAfterStartup(prepared.GetError());
        startup.Prepared.emplace(std::move(prepared).Value());
        auto loaded = _startup.LoadDefinitions(*startup.Prepared, startup.State);
        if (!loaded) return failAfterStartup(loaded.GetError());
        if (RejectStartup(runtime_control_test::StartupPhase::DefinitionsLoaded))
            return failAfterStartup(Error{"runtime.startup_preparation_rejected", "Definition preparation was rejected."});
        if (plan.Resources) {
            auto configured = _resources.PrepareStartupConfiguration(*plan.Resources);
            if (!configured) return failAfterStartup(configured.GetError());
            startup.Configuration.emplace(std::move(configured).Value());
            auto activated = startup.Configuration->ActivateForBind(
                std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
            if (!activated) return failAfterStartup(activated.GetError());
        }
        if (RejectStartup(runtime_control_test::StartupPhase::ConfigurationActivated))
            return failAfterStartup(Error{"runtime.startup_preparation_rejected", "Configuration preparation was rejected."});
        auto bound = _startup.BindInstallations(*startup.Prepared, startup.State,
            startup.Configuration ? startup.Configuration->BindAuthority() : nullptr,
            _config.LocationPreparationMilliseconds);
        if (!bound) return failAfterStartup(bound.GetError());
        if (RejectStartup(runtime_control_test::StartupPhase::Bound))
            return failAfterStartup(Error{"runtime.startup_preparation_rejected", "Binding preparation was rejected."});
        {
            std::uint64_t minimumGeneration;
            {
                auto lock = _scheduler.LockPlanBuildMutex();
                minimumGeneration = _scheduler._latestObservedPlanGeneration + 1;
            }
            auto graph = _worlds.BuildRuntimePlanSnapshot(minimumGeneration, _budget);
            if (!graph) return failAfterStartup(graph.GetError());
            auto submitted = _scheduler.SubmitPlanForOwner(std::move(graph).Value(), &startup);
            if (!submitted) return failAfterStartup(submitted.GetError());
            startup.Build = submitted.Value();
        }
        if (RejectStartup(runtime_control_test::StartupPhase::GraphSubmitted))
            return failAfterStartup(Error{"runtime.startup_preparation_rejected", "Graph preparation was rejected."});

        std::vector<WatchEntry> watched;
        try {
            for (const auto& module : plan.Modules) {
                if (!module.Watch) continue;
                auto manifest = service::LoadModuleManifest(module.Manifest);
                if (!manifest) {
                    return failAfterStartup(manifest.GetError());
                }
                const auto found =
                    startup.State.ModulesById.find(manifest.Value().Id);
                if (found == startup.State.ModulesById.end()) {
                    const Error failure{
                        "runtime.watch_module_missing",
                        "A watched module is absent from the startup state."};
                    return failAfterStartup(failure);
                }
                WatchEntry entry;
                entry.Module = found->second;
                watched.push_back(std::move(entry));
            }
        } catch (...) {
            const Error failure{
                "runtime.watch_allocation_failed",
                "RuntimeControl could not allocate its module watch table."};
            return failAfterStartup(failure);
        }

        RuntimeStartupState response;
        if (RejectStartup(runtime_control_test::StartupPhase::WatchPrepared))
            return failAfterStartup(Error{"runtime.startup_preparation_rejected", "Watch preparation was rejected."});
        try {
            response = startup.State;
        } catch (...) {
            return failAfterStartup(Error{
                "runtime.startup_state_copy_failed",
                "RuntimeControl could not prepare the published startup result."});
        }
        try {
            // The thread remains dormant on the empty watch table until commit.
            if (!watched.empty()) StartWatcher(std::chrono::milliseconds(_config.PollMilliseconds));
        } catch (...) {
            return failAfterStartup(Error{"runtime.watch_start_failed", "RuntimeControl could not prepare its watcher thread."});
        }
        ExecutionPublicationHooks hooks;
        if (RejectStartup(runtime_control_test::StartupPhase::ResponsePrepared))
            return failAfterStartup(Error{"runtime.startup_preparation_rejected", "Response preparation was rejected."});
        hooks.Context = &startup;
        hooks.Lifetime = _startupTransaction;
        hooks.BeforeExecutionSwap = [](void*) noexcept {};
        hooks.AfterExecutionSwap = [](void* value) noexcept {
            static_cast<StartupTransaction*>(value)->Published = true;
        };
        hooks.Cancel = [](void*) noexcept {};
        hooks.TryClaimExecutionSwap = [](void*) noexcept { return true; };
        hooks.ApplyOwnerState = [](void* value) noexcept {
            auto& transaction = *static_cast<StartupTransaction*>(value);
            if (!transaction.Configuration) return true;
            try {
                auto committed = transaction.Configuration->TryCommit(
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(5));
                if (!committed) return false;
                transaction.ResourceCommitted = committed.Value().Phase == ResourceConfigurationPhase::Committed;
                return transaction.ResourceCommitted;
            } catch (...) {
                // Retirement failure after the Resource linearization point is
                // never permission to reject graph publication or restore old state.
                transaction.ResourceCommitted = transaction.Configuration->Phase() == ResourceConfigurationPhase::Committed;
                return transaction.ResourceCommitted;
            }
        };
        auto published = _scheduler.PublishColdStartup(&startup, startup.Build, std::move(hooks));
        if (!published) return failAfterStartup(published.GetError());
        // Everything below is the no-fail handoff of preallocated owner state.
        const auto finish = [&]() noexcept {
            {
                auto stateLock = LockControlMutex(_stateMutex);
                // Publish the complete startup state as one locked state transition.
                _activeAssembly = std::move(activeAssembly);
                _lastFailure.reset();
                _controlState = RuntimeControlState::Running;
            }
            _boundaryControlState.store(
                RuntimeControlState::Running, std::memory_order_release);
            _boundaryChanges.store(_changes.get(), std::memory_order_release);
            {
                auto lock = LockControlMutex(_watchMutex);
                _watched = std::move(watched);
            }
            _scheduler.ReleaseColdStartup(&startup);
            startup.Claimed = false;
            static_cast<void>(PublishDiagnosticSnapshot());
            return Result<RuntimeStartupState>::Success(std::move(response));
        };
        return finish();
    } catch (...) {
        return failAfterStartup(Error{"runtime.startup_preparation_failed",
            "Cold startup could not complete its fallible preparation."});
    }
}

WorldHandle RuntimeControl::FindWorldByKey(std::string_view key) const {
    auto lock = LockControlMutex(_stateMutex);
    if (!_state) return {};
    for (const auto& [name, world] : _state->WorldsByKey)
        if (name == key) return world;
    return {};
}

Result<WorldHandle> RuntimeControl::StageWorld(
    std::string_view key) {
    return StageWorldDefinition(key,false);
}

Result<WorldHandle> RuntimeControl::StageWorldInstance(std::string_view key){
    return StageWorldDefinition(key,true);
}

Result<WorldHandle> RuntimeControl::StageWorldDefinition(std::string_view key,bool independent){
    auto thread = RequireOwnerThread();
    if (!thread) return Result<WorldHandle>::Failure(thread.GetError());
    OwnerOperation operation(*this);
    if (!operation) return Result<WorldHandle>::Failure(
        "runtime.control_operation_busy",
        "Another control operation owns World activation preparation.");
    if (key.empty()) {
        return Result<WorldHandle>::Failure(
            "runtime.world_definition_invalid",
            "A staged World requires a non-empty project key.");
    }
    if (_changes == nullptr || _changes->PendingCount() != 0) {
        return Result<WorldHandle>::Failure(
            "runtime.world_change_in_progress",
            "World staging requires settled runtime changes.");
    }
    RuntimeWorldPlan definition;
    std::vector<WorldCommandPortDependency> dependencies;
    std::unordered_set<TypeId> selectedCommands;
    decltype(_worldInstanceOrigins)::node_type instanceOrigin;
    WorldHandle authorWorld;
    try {
        auto lock = LockControlMutex(_stateMutex);
        if (_controlState != RuntimeControlState::Running || _state == nullptr ||
            !_activeAssembly.has_value()) {
            return Result<WorldHandle>::Failure(
                "runtime.not_started", "World staging requires a running Host.");
        }
        const auto configured = std::find_if(
            _activeAssembly->Worlds.begin(), _activeAssembly->Worlds.end(),
            [key](const RuntimeWorldPlan& world) { return world.Key == key; });
        if (configured == _activeAssembly->Worlds.end()) {
            return Result<WorldHandle>::Failure(
                "runtime.world_key_unknown",
                "Only a World declared by the active project may be staged.");
        }
        definition = *configured;
        const auto existing = _state->WorldsByKey.find(definition.Key);
        if (existing == _state->WorldsByKey.end()) {
            return Result<WorldHandle>::Failure(
                "runtime.world_ledger_missing",
                "The active project World is absent from the startup ledger.");
        }
        authorWorld=existing->second;
        if (!independent && _worlds.IsActive(existing->second)) {
            return Result<WorldHandle>::Failure(
                "runtime.world_key_active",
                "The World key already has a live instance.");
        }
        if(independent){
            for(auto it=_worldInstanceOrigins.begin();it!=_worldInstanceOrigins.end();){
                const WorldHandle handle{static_cast<std::uint32_t>(it->first>>32),static_cast<std::uint32_t>(it->first)};
                if(!_worlds.Get(handle))it=_worldInstanceOrigins.erase(it);else ++it;
            }
            if(_worldInstanceOrigins.size()>=64)return Result<WorldHandle>::Failure("runtime.world_instance_capacity","Transient World instance capacity is full.");
            _worldInstanceOrigins.reserve(_worldInstanceOrigins.size()+1);
            decltype(_worldInstanceOrigins) prepared;prepared.emplace(0,definition.Key);instanceOrigin=prepared.extract(0);
            std::erase_if(_state->Worlds,[&](WorldHandle handle){return _worlds.Get(handle)==nullptr;});
        }
        for (const auto& moduleId : definition.Install) {
            if (!_state->ModulesById.contains(moduleId)) {
                return Result<WorldHandle>::Failure(
                    "runtime.world_module_missing",
                    "A staged World references an unregistered module.");
            }
        }
        dependencies.reserve(definition.CommandPortDependencies.size());
        for (const auto& relation : definition.CommandPortDependencies) {
            const auto first = _state->ModulesById.find(relation.FirstModule);
            const auto second = _state->ModulesById.find(relation.SecondModule);
            const auto activation = _state->ModulesById.find(relation.ActivationModule);
            if (first == _state->ModulesById.end() ||
                second == _state->ModulesById.end() ||
                activation == _state->ModulesById.end() ||
                relation.FirstPort.empty() || relation.SecondPort.empty()) {
                return Result<WorldHandle>::Failure(
                    "runtime.world_dependency_invalid",
                    "A staged World has an unresolved Command Port dependency.");
            }
            dependencies.push_back({
                first->second, MakeTypeId(relation.FirstPort),
                second->second, MakeTypeId(relation.SecondPort),
                activation->second});
        }
        for (const auto& command : definition.SelectedOptionalCommands)
            selectedCommands.insert(MakeTypeId(command));
        _state->Worlds.reserve(_state->Worlds.size() + 1);
    } catch (...) {
        return Result<WorldHandle>::Failure(
            "runtime.world_stage_allocation_failed",
            "RuntimeControl could not reserve the staged World ledger.");
    }
    Result<WorldHandle> created = Result<WorldHandle>::Failure(
        "runtime.world_stage_failed", "World staging did not complete.");
    try {
        created = _worlds.CreateStagedWorld(
            definition.Name, definition.Validation, std::move(dependencies),
            std::move(selectedCommands),definition.Key,independent,authorWorld);
    } catch (...) {
        created = Result<WorldHandle>::Failure(
            "runtime.world_stage_allocation_failed",
            "WorldManager could not allocate the staged World.");
    }
    if (!created) {
        return Result<WorldHandle>::Failure(created.GetError());
    }
    {
        auto lock = LockControlMutex(_stateMutex);
        _state->Worlds.push_back(created.Value());
        if(independent){
            instanceOrigin.key()=(std::uint64_t(created.Value().Index)<<32)|created.Value().Generation;
            if(!_worldInstanceOrigins.insert(std::move(instanceOrigin)).inserted)std::terminate();
        }else _state->WorldsByKey.at(definition.Key) = created.Value();
    }
    return created;
}

Result<void> RuntimeControl::RollbackStartup() noexcept {
    if (!_startupTransaction || _startupTransaction->Published) return Result<void>::Success();
    auto& transaction = *_startupTransaction;
    if (transaction.Claimed) {
        if (transaction.Build.IsValid()) _scheduler.CancelBuild(transaction.Build);
        if (!_scheduler.ColdStartupBuildsDrained(&transaction))
            return Result<void>::Failure("runtime.startup_build_retirement_pending",
                "The startup compiler must release its graph before candidate scope cleanup.");
        _scheduler.DrainRetiredPublications();
    }
    const auto preparationDeadline = _config.LocationPreparationDeadlineNs();
    auto worlds = _startup.ShutdownWorlds(transaction.State, preparationDeadline);
    if (!worlds) return worlds;
    auto statics = _startup.ShutdownStaticInstallations(transaction.State, preparationDeadline);
    if (!statics) return statics;
    if (transaction.Configuration) {
        auto restored = transaction.Configuration->TryAbort(
            std::chrono::steady_clock::now() + std::chrono::milliseconds(5));
        if (!restored) return Result<void>::Failure(restored.GetError());
        if (restored.Value().Phase != ResourceConfigurationPhase::Aborted || restored.Value().RetirementPending)
            return Result<void>::Failure("runtime.startup_configuration_retirement_pending",
                "The candidate configuration must return before its codec providers unload.");
        transaction.Configuration.reset();
    }
    auto definitions = _startup.Shutdown(transaction.State, preparationDeadline);
    if (!definitions) return definitions;
    if (transaction.Claimed) _scheduler.ReleaseColdStartup(&transaction);
    transaction.Claimed = false;
    return Result<void>::Success();
}

Result<RuntimeAssemblyAction> RuntimeControl::EvaluateAssemblyCandidate(
    const RuntimeAssemblyPlan& candidate) const {
    std::optional<RuntimeAssemblyPlan> active;
    {
        auto lock = LockControlMutex(_stateMutex);
        if (_controlState == RuntimeControlState::Running &&
            _activeAssembly.has_value()) {
            try {
                active = *_activeAssembly;
            } catch (...) {
                return Result<RuntimeAssemblyAction>::Failure(
                    "runtime.assembly_copy_failed",
                    "RuntimeControl could not snapshot its active assembly plan.");
            }
        }
    }
    if (!active.has_value()) {
        return Result<RuntimeAssemblyAction>::Failure(
            "runtime.assembly_unavailable",
            "RuntimeControl has no active assembly plan.");
    }
    try {
        return Result<RuntimeAssemblyAction>::Success(
            NormalizeAssembly(candidate) == *active
                ? RuntimeAssemblyAction::Unchanged
                : RuntimeAssemblyAction::RestartRequired);
    } catch (...) {
        return Result<RuntimeAssemblyAction>::Failure(
            "runtime.assembly_copy_failed",
            "RuntimeControl could not normalize the candidate assembly plan.");
    }
}

void RuntimeControl::StartWatcher(std::chrono::milliseconds interval) {
    StopWatcher();
    _watcher = std::jthread(
        [this, interval](std::stop_token stop) { Watch(stop, interval); });
}

void RuntimeControl::StopWatcher() noexcept {
    if (!_watcher.joinable()) return;
    _watcher.request_stop();
    _watchWake.notify_all();
    _watcher.join();
}

void RuntimeControl::Watch(
    std::stop_token stop,
    std::chrono::milliseconds interval) {
    auto lock = LockControlMutex(_watchMutex);
    while (!stop.stop_requested()) {
        _watchWake.wait_for(
            lock, stop, interval, [] { return false; });
        if (stop.stop_requested()) break;
        for (std::size_t index = 0; index < _watched.size() && !stop.stop_requested(); ++index) {
            const auto module = _watched[index].Module;
            // The source owner performs I/O off its own lifecycle lock. Never
            // retain a watch-table reference across that call or block removal.
            lock.unlock();
            const auto observed = _modules.PollSourceChange(module);
            lock = LockControlMutex(_watchMutex);
            if (!observed || !observed.Value().ReloadRequested) continue;
            const auto entry = std::find_if(_watched.begin(), _watched.end(),
                [module](const auto& value) { return value.Module == module; });
            if (entry != _watched.end() && observed.Value().Revision > entry->AcceptedRevision)
                entry->PendingRevision = std::max(entry->PendingRevision, observed.Value().Revision);
        }
    }
}

Result<RuntimeChangeTicket> RuntimeControl::Install(
    WorldHandle world,
    ModuleHandle module,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::Install,
            {},
            world,
            module,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) ticket = _changes->Install(world, module);
    }
    return RetainAcceptedTicket(
        std::move(ticket), RequestKind::Install, world);
}

Result<RuntimeChangeTicket> RuntimeControl::InstallStatic(
    ModuleHandle module,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::InstallStatic,
            {},
            {},
            module,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) ticket = _changes->InstallStatic(module);
    }
    return RetainAcceptedTicket(
        std::move(ticket), RequestKind::InstallStatic);
}

Result<RuntimeChangeTicket> RuntimeControl::Uninstall(
    WorldHandle world,
    ModuleHandle module,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::Uninstall,
            {},
            world,
            module,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) ticket = _changes->Uninstall(world, module);
    }
    return RetainAcceptedTicket(
        std::move(ticket), RequestKind::Uninstall, world);
}

Result<RuntimeChangeTicket> RuntimeControl::UninstallStatic(
    ModuleHandle module,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::UninstallStatic,
            {},
            {},
            module,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) ticket = _changes->UninstallStatic(module);
    }
    return RetainAcceptedTicket(
        std::move(ticket), RequestKind::UninstallStatic);
}

Result<RuntimeChangeTicket> RuntimeControl::Reload(
    ModuleHandle module,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::Reload,
            {},
            {},
            module,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) ticket = _changes->RequestReload(module);
    }
    return RetainAcceptedTicket(
        std::move(ticket), RequestKind::Reload);
}

Result<RuntimeChangeTicket> RuntimeControl::Reload(
    WorldHandle world,
    ModuleHandle module,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::ScopedReload,
            {},
            world,
            module,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) {
            ticket = _changes->RequestReload(world, module);
        }
    }
    return RetainAcceptedTicket(
        std::move(ticket), RequestKind::ScopedReload, world);
}

Result<RuntimeChangeTicket> RuntimeControl::RequestUnload(
    ModuleHandle module,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::Unload,
            {},
            {},
            module,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) ticket = _changes->RequestUnload(module);
    }
    ticket = RetainAcceptedTicket(
        std::move(ticket), RequestKind::Unload);
    if (ticket) {
        auto tracked = TrackUnloadTicket(ticket.Value(), module);
        if (!tracked) {
            FailQueuedRequest(
                QueuedRequest{RequestKind::Unload, ticket.Value(), {}, module},
                tracked.GetError());
        }
    }
    return ticket;
}

Result<RuntimeChangeTicket> RuntimeControl::SetValidationMode(
    WorldHandle world,
    ValidationMode validation,
    RuntimeRequestOptions options) {
    if (!IsOwnerThread() ||
        options.Priority != RuntimeRequestPriority::Interactive ||
        options.AutomaticRetry || options.Deferred) {
        QueuedRequest request{
            RequestKind::ValidationMode,
            {},
            world,
            {},
            validation,
        };
        request.Priority = options.Priority;
        request.AutomaticRetry = options.AutomaticRetry;
        return EnqueueRequest(std::move(request));
    }
    OwnerOperation operation(*this);
    if (!operation) return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy",
        "Another control operation owns module preparation.");
    auto ready = RequireStarted();
    if (!ready) {
        return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    }
    Result<RuntimeChangeTicket> ticket =
        Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    {
        if (_changes != nullptr) {
            ticket = _changes->RequestValidationMode(world, validation);
        }
    }
    return RetainAcceptedTicket(
        std::move(ticket), RequestKind::ValidationMode, world);
}

Result<RuntimeChangeTicket> RuntimeControl::RefreshControlSource(WorldHandle world,TypeId type,ModuleGenerationOwner owner){
    if(!IsOwnerThread())return Result<RuntimeChangeTicket>::Failure("runtime.source_refresh_owner","Source refresh requires the original Host control thread.");
    OwnerOperation operation(*this);if(!operation)return Result<RuntimeChangeTicket>::Failure("runtime.control_operation_busy","Another control operation owns source preparation.");
    auto ready=RequireStarted();if(!ready)return Result<RuntimeChangeTicket>::Failure(ready.GetError());
    if(!_changes)return Result<RuntimeChangeTicket>::Failure("runtime.stopped","Source refresh requires the original active coordinator.");
    return RetainAcceptedTicket(_changes->RequestSourceRefresh(world,type,owner),RequestKind::SourceRefresh,world);
}

Result<RuntimeChangeTicket> RuntimeControl::DestroyWorld(
    WorldHandle world,
    RuntimeRequestOptions options) {
    QueuedRequest request{
        RequestKind::DestroyWorld,
        {},
        world,
        {},
    };
    request.Priority = options.Priority;
    request.AutomaticRetry = options.AutomaticRetry;
    return EnqueueRequest(std::move(request));
}

Result<RuntimeChangeTicket> RuntimeControl::ActivateWorld(
    WorldHandle world,
    RuntimeRequestOptions options) {
    QueuedRequest request{RequestKind::ActivateWorld, {}, world, {}};
    request.Priority = options.Priority;
    request.AutomaticRetry = options.AutomaticRetry;
    return EnqueueRequest(std::move(request));
}

RuntimeChangeStatus RuntimeControl::Query(
    RuntimeChangeTicket ticket) const {
    RuntimeChangeTicket actual;
    {
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            ticket.RequestGeneration);
        if (found == _queuedRequestStates.end() ||
            found->second.Ticket != ticket) {
            return UnknownTicketStatus();
        }
        if (found->second.TerminalStatus.has_value() &&
            !found->second.TerminalStatus->RetirementBlocked) {
            return PublicStatusLocked(found->second);
        }
        actual = found->second.Actual;
        if (!actual.IsValid()) {
            return PublicStatusLocked(found->second);
        }
    }

    RuntimeChangeStatus status;
    {
        auto coordinatorLock = LockControlMutex(_coordinatorMutex);
        const auto coordinatorHook = CoordinatorLockHookForTesting.load(
            std::memory_order_acquire);
        if (coordinatorHook != nullptr) {
            coordinatorHook(runtime_control_test::CoordinatorLockPhase::Query);
        }
        if (_changes == nullptr) {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                ticket.RequestGeneration);
            if (found != _queuedRequestStates.end() &&
                found->second.Ticket == ticket &&
                found->second.TerminalStatus.has_value()) {
                return PublicStatusLocked(found->second);
            }
            RuntimeChangeStatus unavailable;
            unavailable.State = RuntimeChangeState::Failed;
            unavailable.Failure = Error{
                "runtime.not_started",
                "RuntimeControl has no active runtime change coordinator."};
            return unavailable;
        }
        status = _changes->Query(actual);
    }

    {
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            ticket.RequestGeneration);
        if (found == _queuedRequestStates.end() ||
            found->second.Ticket != ticket ||
            found->second.Actual != actual) {
            return UnknownTicketStatus();
        }
        ApplyQueueEvidenceLocked(status, found->second);
    }

    if (status.Failure.has_value() &&
        status.Failure->Code() == "runtime.change_ticket_invalid") {
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            ticket.RequestGeneration);
        if (found == _queuedRequestStates.end() ||
            found->second.Ticket != ticket) {
            return UnknownTicketStatus();
        }
        if (found->second.TerminalStatus.has_value()) {
            return PublicStatusLocked(found->second);
        }
        MarkTicketEvidenceIncompleteLocked(found->second);
        return PublicStatusLocked(found->second);
    }

    bool captured = false;
    if (IsTerminalRuntimeState(status.State)) {
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            ticket.RequestGeneration);
        if (found == _queuedRequestStates.end() ||
            found->second.Ticket != ticket ||
            found->second.Actual != actual) {
            return UnknownTicketStatus();
        }
        captured = CaptureTerminalStatusLocked(found->second, status);
    }
    if (captured) {
        auto coordinatorLock = LockControlMutex(_coordinatorMutex);
        if (_changes != nullptr) {
            static_cast<void>(
                _changes->AcknowledgeTerminalHistory(actual));
        }
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            ticket.RequestGeneration);
        if (found != _queuedRequestStates.end() &&
            found->second.Ticket == ticket &&
            found->second.TerminalStatus.has_value()) {
            return PublicStatusLocked(found->second);
        }
        return UnknownTicketStatus();
    }
    return status;
}

Result<void> RuntimeControl::Cancel(RuntimeChangeTicket ticket) {
    if (!IsOwnerThread()) {
        if (!ticket.IsValid()) {
            return Result<void>::Failure(
                "runtime.ticket_unknown",
                "The runtime change ticket is unknown to this RuntimeControl.");
        }
        const auto requestedTicket = ticket;
        bool queueCancellation = true;
        {
            auto stateLock = LockControlMutex(_stateMutex);
            auto requestLock = LockControlMutex(_requestMutex);
            if (_controlState == RuntimeControlState::Stopping ||
                _controlState == RuntimeControlState::StoppingBlocked ||
                _controlState == RuntimeControlState::Stopped) {
                return Result<void>::Failure(
                    "runtime.stopped",
                    "RuntimeControl is stopping or has already stopped.");
            }
            const auto found = _queuedRequestStates.find(
                ticket.RequestGeneration);
            if (found == _queuedRequestStates.end() ||
                found->second.Ticket != ticket) {
                return Result<void>::Failure(
                    "runtime.ticket_unknown",
                    "The runtime change ticket is unknown to this RuntimeControl.");
            }
            if (found->second.TerminalStatus.has_value() ||
                IsTerminalRuntimeState(found->second.State)) {
                return Result<void>::Failure(
                    "runtime.ticket_settled",
                    "The runtime change ticket has already reached a terminal state.");
            }
            if (!found->second.Actual.IsValid()) {
                found->second.CancelRequested = true;
                SetLocalTerminalStatusLocked(
                    found->second, RuntimeChangeState::Cancelled);
                return Result<void>::Success();
            }
            ticket = found->second.Actual;
            queueCancellation = true;
        }
        if (queueCancellation) {
            auto coordinatorLock = LockControlMutex(_coordinatorMutex);
            const auto coordinatorHook = CoordinatorLockHookForTesting.load(
                std::memory_order_acquire);
            if (coordinatorHook != nullptr) {
                coordinatorHook(
                    runtime_control_test::CoordinatorLockPhase::Cancel);
            }
            if (_changes == nullptr) {
                return Result<void>::Failure(
                    "runtime.stopped",
                    "RuntimeControl has no active runtime change coordinator.");
            }
            const auto status = _changes->Query(ticket);
            if (status.Failure.has_value() &&
                status.Failure->Code() == "runtime.change_ticket_invalid") {
                return Result<void>::Failure(
                    "runtime.ticket_unknown",
                    "The runtime change ticket is unknown to this RuntimeControl.");
            }
            if (status.State == RuntimeChangeState::Published ||
                status.State == RuntimeChangeState::Failed ||
                status.State == RuntimeChangeState::Cancelled) {
                return Result<void>::Failure(
                    "runtime.ticket_settled",
                    "The runtime change ticket has already reached a terminal state.");
            }
            // Signal the registered original transaction while preparation is
            // still running. Physical cleanup stays on its management owner.
            auto signalled = _changes->Cancel(ticket, true);
            if (signalled) return signalled;
            if (signalled.GetError().Code() != "runtime.ticket_settled") return signalled;
            // Publication already claimed it, but the public operation is
            // not terminal yet. Preserve existing queued cancellation semantics.
        }
        QueuedRequest cancellation{
            RequestKind::Cancel,
            requestedTicket,
            {},
            ticket.Module,
        };
        cancellation.Priority = RuntimeRequestPriority::Critical;
        auto queued = EnqueueRequest(std::move(cancellation));
        return queued ? Result<void>::Success()
                      : Result<void>::Failure(queued.GetError());
    }
    auto ready = RequireStarted();
    if (!ready) {
        return Result<void>::Failure(ready.GetError());
    }
    {
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            ticket.RequestGeneration);
        if (found == _queuedRequestStates.end() ||
            found->second.Ticket != ticket) {
            return Result<void>::Failure(
                "runtime.ticket_unknown",
                "The runtime change ticket is unknown to this RuntimeControl.");
        }
        if (found->second.TerminalStatus.has_value() ||
            IsTerminalRuntimeState(found->second.State)) {
            return Result<void>::Failure(
                "runtime.ticket_settled",
                "The runtime change ticket has already reached a terminal state.");
        }
        if (!found->second.Actual.IsValid()) {
            found->second.CancelRequested = true;
            SetLocalTerminalStatusLocked(
                found->second, RuntimeChangeState::Cancelled);
            return Result<void>::Success();
        }
        ticket = found->second.Actual;
    }
    OwnerOperation operation(*this);
    auto coordinatorLock = LockControlMutex(_coordinatorMutex);
    const auto coordinatorHook = CoordinatorLockHookForTesting.load(
        std::memory_order_acquire);
    if (coordinatorHook != nullptr) {
        coordinatorHook(runtime_control_test::CoordinatorLockPhase::Cancel);
    }
    if (_changes == nullptr) {
        return Result<void>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    }
    auto* changes = _changes.get();
    if (!operation) return changes->Cancel(ticket, true);
    coordinatorLock.unlock();
    return changes->Cancel(ticket);
}

bool RuntimeControl::ClaimOwnerThread() noexcept {
    auto lock = LockControlMutex(_ownerThreadMutex);
    const auto current = std::this_thread::get_id();
    if (_ownerThread == std::thread::id{}) {
        _ownerThread = current;
        _ownerThreadToken.store(
            CurrentThreadToken(), std::memory_order_release);
        return true;
    }
    return _ownerThread == current;
}

bool RuntimeControl::IsBoundaryOwnerThread() const noexcept {
    const auto owner = _ownerThreadToken.load(std::memory_order_acquire);
    return owner != 0 && owner == CurrentThreadToken();
}

bool RuntimeControl::IsOwnerThread() const noexcept {
    auto lock = LockControlMutex(_ownerThreadMutex);
    return _ownerThread != std::thread::id{} &&
           _ownerThread == std::this_thread::get_id();
}

bool RuntimeControl::HasOwnerThread() const noexcept {
    auto lock = LockControlMutex(_ownerThreadMutex);
    return _ownerThread != std::thread::id{};
}

Result<void> RuntimeControl::RequireOwnerThread() const {
    return IsOwnerThread()
               ? Result<void>::Success()
               : Result<void>::Failure(
                     "runtime.wrong_control_thread",
                     "This RuntimeControl operation must run on the control thread.");
}

Result<RuntimeChangeTicket> RuntimeControl::EnqueueRequest(
    QueuedRequest request) {
    if (static_cast<std::uint8_t>(request.Priority) >
        static_cast<std::uint8_t>(RuntimeRequestPriority::Background)) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.request_priority_invalid",
            "RuntimeControl rejected an unknown request priority.");
    }
    std::shared_ptr<BudgetReservation> ticketBudget;
    if (request.Kind != RequestKind::Cancel) {
        const auto owner = ModuleGenerationOwner{
            request.Module,
            _modules.GetCodeGeneration(request.Module)};
        auto reserved = ReserveTicketHistoryBudget({}, owner);
        if (!reserved) {
            return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
        }
        ticketBudget = reserved.Value();
    }
    std::shared_ptr<BudgetReservation> retiredBudget;
    auto stateLock = LockControlMutex(_stateMutex);
    auto requestLock = LockControlMutex(_requestMutex);
    if (_controlState != RuntimeControlState::Running ||
        _state == nullptr || _changes == nullptr) {
        const bool stopped = _controlState == RuntimeControlState::Stopping ||
                             _controlState == RuntimeControlState::StoppingBlocked ||
                             _controlState == RuntimeControlState::Stopped;
        return Result<RuntimeChangeTicket>::Failure(
            stopped ? "runtime.stopped" : "runtime.not_started",
            stopped
                ? "RuntimeControl is stopping or has already stopped."
                : "RuntimeControl requires one successfully opened project.");
    }
    if (request.ParentTicket.IsValid()) {
        const auto parent = _queuedRequestStates.find(
            request.ParentTicket.RequestGeneration);
        if (parent == _queuedRequestStates.end() ||
            parent->second.Ticket != request.ParentTicket ||
            !parent->second.TerminalStatus.has_value()) {
            return Result<RuntimeChangeTicket>::Failure(
                "runtime.retry_parent_unavailable",
                "RuntimeControl cannot create a retry without its immutable parent terminal history.");
        }
    }
    const auto historyLimit = TicketHistoryLimit(_config);
    if (_queuedRequestStates.size() >= historyLimit &&
        !PruneTicketHistoryLocked(
            historyLimit, retiredBudget, request.ParentTicket)) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.ticket_history_full",
            "RuntimeControl cannot retain another ticket without dropping an active history record.");
    }
    if (_requestQueue.size() >= _config.MaxQueuedRequests) {
        if (_rejectedRequests != std::numeric_limits<std::size_t>::max()) {
            ++_rejectedRequests;
        }
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.request_queue_full",
            "RuntimeControl request queue reached MaxQueuedRequests.");
    }
    bool insertedProvisional = false;
    try {
        if (_nextQueueSequence == 0) {
            return Result<RuntimeChangeTicket>::Failure(
                "runtime.request_queue_sequence_exhausted",
                "RuntimeControl exhausted stable request queue sequence values.");
        }
        request.QueueSequence = _nextQueueSequence;
        request.EnqueueEpoch = _requestEpoch;
        if (request.Kind != RequestKind::Cancel) {
            if (_nextPublicRequestGeneration == 0) {
                return Result<RuntimeChangeTicket>::Failure(
                    "runtime.request_ticket_exhausted",
                    "RuntimeControl exhausted public request ticket values.");
            }
            if (_nextTicketEvidenceSequence == 0) {
                return Result<RuntimeChangeTicket>::Failure(
                    "runtime.ticket_history_exhausted",
                    "RuntimeControl exhausted unique ticket evidence sequence values.");
            }
            request.Ticket = RuntimeChangeTicket{
                TakeIdentity(_nextPublicRequestGeneration),
                request.Module,
                (request.Kind == RequestKind::ValidationMode ||
                 request.Kind == RequestKind::ActivateWorld ||
                 request.Kind == RequestKind::DestroyWorld)
                    ? request.World
                    : WorldHandle{}};
            QueuedRequestState state;
            state.Ticket = request.Ticket;
            state.World = request.World;
            state.Owner = ModuleGenerationOwner{
                request.Module,
                _modules.GetCodeGeneration(request.Module)};
            state.ProvisionalIdentity = true;
            state.Kind = request.Kind;
            state.EvidenceSequence = _nextTicketEvidenceSequence;
            state.Budget = ticketBudget;
            state.Priority = request.Priority;
            state.ParentTicket = request.ParentTicket;
            state.Attempt = request.Attempt;
            state.QueueSequence = request.QueueSequence;
            state.EnqueueEpoch = request.EnqueueEpoch;
            state.AutomaticRetry = request.AutomaticRetry;
            const auto inserted = _queuedRequestStates.emplace(
                request.Ticket.RequestGeneration, std::move(state));
            insertedProvisional = inserted.second;
            if (!inserted.second) {
                return Result<RuntimeChangeTicket>::Failure(
                    "runtime.ticket_history_conflict",
                    "RuntimeControl generated a duplicate public ticket identity.");
            }
            static_cast<void>(TakeIdentity(_nextTicketEvidenceSequence));
        }
        _requestQueue.push_back(request);
        if (request.ParentTicket.IsValid()) {
            auto parent = _queuedRequestStates.find(
                request.ParentTicket.RequestGeneration);
            parent->second.RetryTicket = request.Ticket;
            parent->second.RetryLinkPending = false;
            if (_automaticRetries !=
                std::numeric_limits<std::size_t>::max()) {
                ++_automaticRetries;
            }
        }
        static_cast<void>(TakeIdentity(_nextQueueSequence));
    } catch (...) {
        if (insertedProvisional) {
            _queuedRequestStates.erase(request.Ticket.RequestGeneration);
        }
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.request_enqueue_failed",
            "RuntimeControl could not retain a cross-thread request.");
    }
    const auto found = _queuedRequestStates.find(
        request.Ticket.RequestGeneration);
    if (found != _queuedRequestStates.end()) {
        static_cast<void>(EmitTicketDiagnosticLocked(
            found->second, false));
    }
    return Result<RuntimeChangeTicket>::Success(request.Ticket);
}

bool RuntimeControl::PruneTicketHistoryLocked(
    std::size_t historyLimit,
    std::shared_ptr<BudgetReservation>& retiredBudget,
    RuntimeChangeTicket protectedTicket) noexcept {
    while (_queuedRequestStates.size() >= historyLimit) {
        auto oldest = _queuedRequestStates.end();
        for (auto iterator = _queuedRequestStates.begin();
             iterator != _queuedRequestStates.end();
             ++iterator) {
            if (!iterator->second.TerminalStatus.has_value()) {
                continue;
            }
            if (iterator->second.RetryLinkPending) continue;
            if (protectedTicket.IsValid() &&
                iterator->second.Ticket == protectedTicket) {
                continue;
            }
            if (oldest == _queuedRequestStates.end() ||
                iterator->second.EvidenceSequence <
                    oldest->second.EvidenceSequence) {
                oldest = iterator;
            }
        }
        if (oldest == _queuedRequestStates.end()) {
            return false;
        }
        // Once removed, even a fully emitted record is no longer queryable.
        // Record that public-history gap explicitly instead of treating the
        // EventLog window as a substitute for the authoritative snapshot.
        _ticketEvidenceIncomplete = true;
        if (_droppedTicketEvidence !=
            std::numeric_limits<std::size_t>::max()) {
            ++_droppedTicketEvidence;
        }
        retiredBudget = oldest->second.Budget;
        _queuedRequestStates.erase(oldest);
    }
    return true;
}

RuntimeChangeStatus RuntimeControl::PublicStatusLocked(
    const QueuedRequestState& state) const {
    if (state.TerminalStatus.has_value()) {
        auto status = *state.TerminalStatus;
        ApplyQueueEvidenceLocked(status, state);
        return status;
    }
    RuntimeChangeStatus status;
    status.State = state.State;
    status.Failure = state.Failure;
    status.EvidenceIncomplete = state.EvidenceIncomplete;
    ApplyQueueEvidenceLocked(status, state);
    return status;
}

void RuntimeControl::ApplyQueueEvidenceLocked(
    RuntimeChangeStatus& status,
    const QueuedRequestState& state) const noexcept {
    status.ParentTicket = state.ParentTicket;
    status.RetryTicket = state.RetryTicket;
    status.Attempt = state.Attempt;
    status.Priority = state.Priority;
    status.EvidenceIncomplete =
        status.EvidenceIncomplete || state.EvidenceIncomplete;
}

void RuntimeControl::MarkTicketEvidenceIncompleteLocked(
    QueuedRequestState& state) const noexcept {
    if (!state.EvidenceIncomplete &&
        _droppedTicketEvidence !=
            std::numeric_limits<std::size_t>::max()) {
        ++_droppedTicketEvidence;
    }
    state.EvidenceIncomplete = true;
    _ticketEvidenceIncomplete = true;
}

void RuntimeControl::ObserveRebaseEvidenceLocked(
    QueuedRequestState& state,
    const RuntimeChangeStatus& status) const noexcept {
    if (status.DroppedRebaseAttempts > state.RebaseDroppedObserved) {
        const auto delta =
            status.DroppedRebaseAttempts - state.RebaseDroppedObserved;
        const auto room = std::numeric_limits<std::size_t>::max() -
                          _droppedTicketEvidence;
        _droppedTicketEvidence =
            delta > room
                ? std::numeric_limits<std::size_t>::max()
                : _droppedTicketEvidence + static_cast<std::size_t>(delta);
        state.RebaseDroppedObserved = status.DroppedRebaseAttempts;
    }
    if (status.EvidenceIncomplete) {
        state.EvidenceIncomplete = true;
        _ticketEvidenceIncomplete = true;
    }
}

bool RuntimeControl::CaptureTerminalStatusLocked(
    QueuedRequestState& state,
    const RuntimeChangeStatus& status) const noexcept {
    if (!IsTerminalRuntimeState(status.State)) return false;
    if (state.TerminalStatus.has_value()) {
        auto& terminal = *state.TerminalStatus;
        if (terminal.State != RuntimeChangeState::Published ||
            status.State != RuntimeChangeState::Published) {
            return true;
        }
        terminal.RetirementBlockers = status.RetirementBlockers;
        terminal.RetirementBlockerCount = status.RetirementBlockerCount;
        terminal.DroppedRetirementBlockers =
            status.DroppedRetirementBlockers;
        terminal.RetirementBlocked = status.RetirementBlocked;
        return true;
    }
    try {
        RuntimeChangeStatus captured = status;
        state.TerminalStatus.emplace(std::move(captured));
    } catch (...) {
        MarkTicketEvidenceIncompleteLocked(state);
        return false;
    }
    state.State = state.TerminalStatus->State;
    if (state.TerminalStatus->Owner.IsValid()) {
        state.Owner = state.TerminalStatus->Owner;
    }
    state.Failure.reset();
    state.RebaseObservedSequence = state.TerminalStatus->RebaseSequence;
    ObserveRebaseEvidenceLocked(state, *state.TerminalStatus);
    return true;
}

void RuntimeControl::SetLocalTerminalStatusLocked(
    QueuedRequestState& state,
    RuntimeChangeState terminal,
    std::optional<Error> failure) const noexcept {
    if (state.TerminalStatus.has_value()) return;
    RuntimeChangeStatus status;
    status.State = terminal;
    status.Failure = std::move(failure);
    status.Owner = state.Owner;
    state.TerminalStatus.emplace(std::move(status));
    state.State = terminal;
    state.Failure.reset();
}

Result<RuntimeChangeTicket> RuntimeControl::RetainAcceptedTicket(
    Result<RuntimeChangeTicket> ticket,
    RequestKind kind,
    WorldHandle world) {
    if (!ticket) return ticket;
    const auto actual = ticket.Value();
    RuntimeChangeTicket accepted;
    {
        auto lock = LockControlMutex(_requestMutex);
        accepted = {TakeIdentity(_nextPublicRequestGeneration), actual.Module, actual.World};
    }
    if (accepted.IsValid() && TrackAcceptedTicket(accepted, actual, kind, world))
        return Result<RuntimeChangeTicket>::Success(accepted);

    if (_changes != nullptr) {
        static_cast<void>(_changes->Cancel(actual));
        const auto status = _changes->Query(actual);
        if (IsTerminalRuntimeState(status.State)) {
            static_cast<void>(
                _changes->AcknowledgeTerminalHistory(actual));
        }
    }
    return Result<RuntimeChangeTicket>::Failure(
        accepted.RequestGeneration == 0 ? "runtime.request_ticket_exhausted" : "runtime.ticket_history_unavailable",
        accepted.RequestGeneration == 0 ? "RuntimeControl exhausted public request ticket values." :
            "RuntimeControl could not retain the authoritative public ticket history record.");
}

bool RuntimeControl::TrackAcceptedTicket(
    RuntimeChangeTicket ticket,
    RuntimeChangeTicket actual,
    RequestKind kind,
    WorldHandle world) noexcept {
    const auto owner = ModuleGenerationOwner{
        ticket.Module,
        _modules.GetCodeGeneration(ticket.Module)};
    auto ticketBudget = ReserveTicketHistoryBudget(ticket, owner);
    if (!ticketBudget) {
        auto lock = LockControlMutex(_requestMutex);
        _ticketEvidenceIncomplete = true;
        if (_droppedTicketEvidence !=
            std::numeric_limits<std::size_t>::max()) {
            ++_droppedTicketEvidence;
        }
        return false;
    }
    auto ticketBudgetGuard = ticketBudget.Value();
    std::shared_ptr<BudgetReservation> retiredBudget;
    try {
        QueuedRequestState state;
        state.Ticket = ticket;
        state.Actual = actual;
        state.World = world;
        state.Owner = owner;
        state.Kind = kind;
        state.Budget = ticketBudgetGuard;
        auto lock = LockControlMutex(_requestMutex);
        const auto historyLimit = TicketHistoryLimit(_config);
        if (_queuedRequestStates.size() >= historyLimit &&
            !PruneTicketHistoryLocked(historyLimit, retiredBudget)) {
            _ticketEvidenceIncomplete = true;
            return false;
        }
        if (_nextTicketEvidenceSequence == 0) {
            _ticketEvidenceIncomplete = true;
            return false;
        }
        state.EvidenceSequence = _nextTicketEvidenceSequence;
        if (FailNextTicketHistoryPublishFlag.exchange(false, std::memory_order_acq_rel))
            throw std::bad_alloc{};
        const auto inserted = _queuedRequestStates.emplace(
            ticket.RequestGeneration, std::move(state));
        if (inserted.second) {
            static_cast<void>(TakeIdentity(_nextTicketEvidenceSequence));
        }
        auto& tracked = inserted.first->second;
        if (!inserted.second && (tracked.Ticket != ticket || tracked.Actual != actual)) {
            _ticketEvidenceIncomplete = true;
            return false;
        }
        static_cast<void>(EmitTicketDiagnosticLocked(tracked, false));
        return true;
    } catch (...) {
        // The publication lock has unwound; Snapshot and queued callers still
        // observe these same history fields under the original request mutex.
        auto lock = LockControlMutex(_requestMutex);
        _ticketEvidenceIncomplete = true;
        if (_droppedTicketEvidence !=
            std::numeric_limits<std::size_t>::max()) {
            ++_droppedTicketEvidence;
        }
        return false;
    }
}

Result<std::shared_ptr<BudgetReservation>>
RuntimeControl::ReserveTicketHistoryBudget(
    RuntimeChangeTicket ticket,
    ModuleGenerationOwner owner) const {
    if (_budget == nullptr) {
        return Result<std::shared_ptr<BudgetReservation>>::Success({});
    }
    constexpr std::uint64_t TicketEvidenceEstimate = 4096;
    BudgetReservationRequest request;
    request.Subsystem = BudgetSubsystem::Runtime;
    request.Category = BudgetAdmissionCategory::Ordinary;
    request.ValueKind = BudgetValueKind::Estimated;
    request.Bytes = TicketEvidenceEstimate;
    request.EstimateVersion = 1;
    request.Owner = BudgetScopeOwner{
        MakeTypeId("tye.runtime.ticket_history"),
        owner.Module.Index,
        owner.CodeGeneration};
    request.Ticket = ticket.RequestGeneration;
    auto reserved = _budget->Reserve(request);
    if (!reserved) {
        return Result<std::shared_ptr<BudgetReservation>>::Failure(reserved.GetError());
    }
    try {
        auto token = std::make_shared<BudgetReservation>(
            std::move(reserved).Value());
        auto committed = token->Commit();
        if (!committed) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(committed.GetError());
        }
        return Result<std::shared_ptr<BudgetReservation>>::Success(
            std::move(token));
    } catch (...) {
        return Result<std::shared_ptr<BudgetReservation>>::Failure(
            "runtime.ticket_budget_token_allocation_failed",
            "RuntimeControl could not retain the ticket history budget token.");
    }
}

bool RuntimeControl::EmitTicketDiagnosticLocked(
    QueuedRequestState& state,
    bool terminal) noexcept {
    if ((!terminal && state.AcceptedEmitted) ||
        (terminal && state.TerminalEmitted)) {
        return true;
    }
    if (terminal && !state.AcceptedEmitted) {
        return false;
    }
    const bool worldScoped =
        state.Kind == RequestKind::Install ||
        state.Kind == RequestKind::Uninstall ||
        state.Kind == RequestKind::ScopedReload ||
        state.Kind == RequestKind::ValidationMode || state.Kind==RequestKind::SourceRefresh ||
        state.Kind == RequestKind::ActivateWorld ||
        state.Kind == RequestKind::DestroyWorld;
    const auto emit = [&](auto&& factory) noexcept {
        return terminal
                   ? _events.EmitCriticalKernel(
                         std::forward<decltype(factory)>(factory))
                   : _events.EmitKernel(
                         std::forward<decltype(factory)>(factory));
    };
    const auto emitted = emit([&] {
        std::array<DiagnosticSubject, 3> subjects{};
        std::size_t subjectCount = 0;
        subjects[subjectCount++] = HostVerifiedDiagnosticSubject(
            abi::MakeTicketSubject(
                state.Ticket.Module,
                state.Ticket.RequestGeneration));
        if (state.Owner.IsValid()) {
            subjects[subjectCount++] = HostVerifiedDiagnosticSubject(
                abi::MakeModuleSubject(state.Owner));
        }
        if (worldScoped && state.World.IsValid()) {
            subjects[subjectCount++] = HostVerifiedDiagnosticSubject(
                abi::MakeWorldSubject(state.World));
        }

        std::string_view code = "runtime.change_accepted";
        std::string_view message =
            "RuntimeControl accepted a runtime change ticket.";
        auto level = Severity::Info;
        auto phase = DiagnosticPhase::Runtime;
        if (terminal) {
            const auto& failure = state.TerminalStatus.has_value()
                                      ? state.TerminalStatus->Failure
                                      : state.Failure;
            if (state.State == RuntimeChangeState::Published) {
                code = "runtime.change_published";
                message =
                    "RuntimeControl observed the runtime change publication.";
                phase = DiagnosticPhase::EpochBoundary;
            } else if (state.State == RuntimeChangeState::Cancelled) {
                code = "runtime.change_cancelled";
                message = "RuntimeControl cancelled the runtime change.";
            } else {
                level = Severity::RecoverableError;
                if (failure.has_value() && !failure->Code().empty()) {
                    code = failure->Code();
                } else {
                    code = "runtime.change_failed";
                }
                if (failure.has_value() && !failure->Message().empty()) {
                    message = failure->Message();
                } else {
                    message =
                        "RuntimeControl observed a failed runtime change.";
                }
            }
        }
        return Event::CreateFixed(
            level,
            phase,
            KernelDiagnosticProducer(
                MakeTypeId("tye.runtime.control"),
                state.Owner,
                worldScoped ? state.World : WorldHandle{}),
            code,
            message,
            std::span(subjects.data(), subjectCount));
    });
    if (!emitted) return false;
    if (terminal) {
        state.TerminalEmitted = true;
    } else {
        state.AcceptedEmitted = true;
    }
    return true;
}

bool RuntimeControl::EmitRebaseDiagnosticLocked(
    QueuedRequestState& state,
    const RuntimeChangeStatus& status) noexcept {
    if (!state.AcceptedEmitted) return false;
    if (status.EvidenceIncomplete) state.EvidenceIncomplete = true;
    if (status.RebaseAttemptCount == 0) {
        if (status.EvidenceIncomplete) {
            state.RebaseEmittedSequence = status.RebaseSequence;
        }
        return true;
    }
    if (status.OldestRebaseAttempt > state.RebaseEmittedSequence &&
        status.OldestRebaseAttempt - state.RebaseEmittedSequence > 1) {
        state.EvidenceIncomplete = true;
        state.RebaseEmittedSequence = status.OldestRebaseAttempt - 1;
    }

    try {
        const bool worldScoped =
            state.Kind == RequestKind::Install ||
            state.Kind == RequestKind::Uninstall ||
            state.Kind == RequestKind::ScopedReload ||
            state.Kind == RequestKind::ValidationMode || state.Kind==RequestKind::SourceRefresh ||
            state.Kind == RequestKind::ActivateWorld ||
            state.Kind == RequestKind::DestroyWorld;
        for (std::size_t index = 0; index < status.RebaseAttemptCount;
             ++index) {
            const auto& attempt = status.RebaseAttempts[index];
            if (attempt.Attempt <= state.RebaseEmittedSequence) continue;
            const auto causeCode = attempt.RootFailure.has_value() &&
                                           !attempt.RootFailure->Code().empty()
                                       ? attempt.RootFailure->Code()
                                       : "scheduler.publication_closure_stale";
            const auto causeMessage = attempt.RootFailure.has_value() &&
                                              !attempt.RootFailure->Message().empty()
                                          ? attempt.RootFailure->Message()
                                          : "The publication closure became stale.";
            const auto message =
                std::string{"RuntimeControl rebased public ticket "} +
                std::to_string(state.Ticket.RequestGeneration) +
                " attempt " + std::to_string(attempt.Attempt) +
                " from Scheduler build " +
                DescribeBuildTicket(attempt.ParentTicket) + " to " +
                DescribeBuildTicket(attempt.Ticket) + " after " + std::string(causeCode) +
                ": " + std::string(causeMessage);
            std::vector<DiagnosticSubject> subjects;
            subjects.reserve(
                1 + (state.Owner.IsValid() ? 1 : 0) +
                (worldScoped && state.World.IsValid() ? 1 : 0));
            subjects.push_back(HostVerifiedDiagnosticSubject(
                abi::MakeTicketSubject(
                    state.Ticket.Module,
                    state.Ticket.RequestGeneration)));
            if (state.Owner.IsValid()) {
                subjects.push_back(HostVerifiedDiagnosticSubject(
                    abi::MakeModuleSubject(state.Owner)));
            }
            if (worldScoped && state.World.IsValid()) {
                subjects.push_back(HostVerifiedDiagnosticSubject(
                    abi::MakeWorldSubject(state.World)));
            }
            if (!_events.EmitKernel([&] {
                    return Event::Create(
                        Severity::Warning,
                        DiagnosticPhase::Runtime,
                        KernelDiagnosticProducer(
                            MakeTypeId("tye.runtime.control"),
                            state.Owner,
                            worldScoped ? state.World : WorldHandle{}),
                        "runtime.publication_rebased",
                        message,
                        std::move(subjects));
                })) {
                return false;
            }
            state.RebaseEmittedSequence = attempt.Attempt;
        }
        if (status.EvidenceIncomplete &&
            state.RebaseEmittedSequence < status.RebaseSequence) {
            state.RebaseEmittedSequence = status.RebaseSequence;
        }
        return true;
    } catch (...) {
        state.EvidenceIncomplete = true;
        return false;
    }
}

void RuntimeControl::FlushTicketDiagnostics() noexcept {
    struct Probe final {
        RuntimeChangeTicket Public;
        RuntimeChangeTicket Actual;
    };
    struct ObservedStatus final {
        Probe Identity;
        RuntimeChangeStatus Status;
        bool TerminalCaptured = false;
    };
    std::vector<Probe> probes;
    try {
        {
            auto lock = LockControlMutex(_requestMutex);
            probes.reserve(_queuedRequestStates.size());
            for (auto& [generation, state] : _queuedRequestStates) {
                static_cast<void>(generation);
                if (!state.AcceptedEmitted) {
                    static_cast<void>(EmitTicketDiagnosticLocked(
                        state, false));
                }
                const bool retirementPending =
                    state.TerminalStatus.has_value() &&
                    state.TerminalStatus->State ==
                        RuntimeChangeState::Published &&
                    state.TerminalStatus->RetirementBlocked;
                if (state.Actual.IsValid() &&
                    (!state.TerminalStatus.has_value() ||
                     retirementPending)) {
                    probes.push_back(Probe{state.Ticket, state.Actual});
                }
            }
        }

        std::vector<ObservedStatus> statuses;
        statuses.reserve(probes.size());
        {
            auto coordinatorLock = LockControlMutex(_coordinatorMutex);
            if (_changes != nullptr) {
                for (const auto& probe : probes) {
                    statuses.push_back(ObservedStatus{
                        probe,
                        _changes->Query(probe.Actual),
                    });
                }
            }
        }

        {
            auto lock = LockControlMutex(_requestMutex);
            for (auto& observed : statuses) {
                auto& probe = observed.Identity;
                auto& status = observed.Status;
                const auto found = _queuedRequestStates.find(
                    probe.Public.RequestGeneration);
                if (found == _queuedRequestStates.end() ||
                    found->second.Ticket != probe.Public ||
                    found->second.Actual != probe.Actual) {
                    continue;
                }
                if (status.Failure.has_value() &&
                    status.Failure->Code() ==
                        "runtime.change_ticket_invalid") {
                    if (!found->second.TerminalStatus.has_value()) {
                        MarkTicketEvidenceIncompleteLocked(found->second);
                    }
                    continue;
                }
                if (IsTerminalRuntimeState(status.State)) {
                    observed.TerminalCaptured =
                        CaptureTerminalStatusLocked(found->second, status);
                    continue;
                }
                found->second.State = status.State;
                found->second.Failure = status.Failure;
                found->second.RebaseObservedSequence =
                    status.RebaseSequence;
                ObserveRebaseEvidenceLocked(found->second, status);
                found->second.RebaseEmitBlocked =
                    !EmitRebaseDiagnosticLocked(found->second, status) ||
                    found->second.RebaseEmittedSequence <
                        status.RebaseSequence;
                if (found->second.EvidenceIncomplete) {
                    _ticketEvidenceIncomplete = true;
                }
            }
        }

        {
            auto coordinatorLock = LockControlMutex(_coordinatorMutex);
            if (_changes != nullptr) {
                for (const auto& observed : statuses) {
                    if (observed.TerminalCaptured) {
                        static_cast<void>(
                            _changes->AcknowledgeTerminalHistory(
                                observed.Identity.Actual));
                    }
                }
            }
        }

        auto lock = LockControlMutex(_requestMutex);
        for (auto& [generation, state] : _queuedRequestStates) {
            static_cast<void>(generation);
            if (!state.TerminalStatus.has_value()) continue;
            const auto& terminal = *state.TerminalStatus;
            state.RebaseObservedSequence = terminal.RebaseSequence;
            state.RebaseEmitBlocked =
                !EmitRebaseDiagnosticLocked(state, terminal) ||
                state.RebaseEmittedSequence < terminal.RebaseSequence;
            if (state.EvidenceIncomplete) {
                _ticketEvidenceIncomplete = true;
            }
            if (!state.RebaseEmitBlocked &&
                !state.TerminalEmitted) {
                static_cast<void>(EmitTicketDiagnosticLocked(state, true));
            }
        }
    } catch (...) {
    }
}

Result<RuntimeChangeTicket> RuntimeControl::ExecuteRequest(
    const QueuedRequest& request) {
    if (const auto* injected =
            runtime_control_test::RequestDispatchFailure();
        injected != nullptr) {
        return Result<RuntimeChangeTicket>::Failure(
            injected,
            "RuntimeControl request dispatch failure was injected for testing.");
    }
    if (_changes == nullptr) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.stopped",
            "RuntimeControl has no active runtime change coordinator.");
    }
    switch (request.Kind) {
        case RequestKind::Install:
            return _changes->Install(request.World, request.Module);
        case RequestKind::InstallStatic:
            return _changes->InstallStatic(request.Module);
        case RequestKind::Uninstall:
            return _changes->Uninstall(request.World, request.Module);
        case RequestKind::UninstallStatic:
            return _changes->UninstallStatic(request.Module);
        case RequestKind::Reload:
            return _changes->RequestReload(request.Module);
        case RequestKind::ScopedReload:
            return _changes->RequestReload(request.World, request.Module);
        case RequestKind::Unload:
            return _changes->RequestUnload(request.Module);
        case RequestKind::SourceRefresh:
            return Result<RuntimeChangeTicket>::Failure("runtime.source_refresh_owner","Source refresh is an owner-thread request.");
        case RequestKind::ValidationMode:
            return _changes->RequestValidationMode(
                request.World, request.Validation);
        case RequestKind::DestroyWorld:
            return _changes->DestroyWorld(request.World);
        case RequestKind::ActivateWorld:
            {
                auto lock = LockControlMutex(_stateMutex);
                if (_state == nullptr || !_activeAssembly.has_value()) {
                    return Result<RuntimeChangeTicket>::Failure(
                        "runtime.not_started", "World activation requires a running project.");
                }
                const auto key = std::find_if(
                    _state->WorldsByKey.begin(), _state->WorldsByKey.end(),
                    [&](const auto& entry) { return entry.second == request.World; });
                const auto origin=_worldInstanceOrigins.find((std::uint64_t(request.World.Index)<<32)|request.World.Generation);
                if (key == _state->WorldsByKey.end() && origin==_worldInstanceOrigins.end()) {
                    return Result<RuntimeChangeTicket>::Failure(
                        "runtime.world_key_unknown", "The World is not owned by the active project.");
                }
                const std::string_view definitionKey=origin==_worldInstanceOrigins.end()?std::string_view(key->first):std::string_view(origin->second);
                const auto definition = std::find_if(
                    _activeAssembly->Worlds.begin(), _activeAssembly->Worlds.end(),
                    [&](const RuntimeWorldPlan& world) { return world.Key == definitionKey; });
                if (definition == _activeAssembly->Worlds.end()) {
                    return Result<RuntimeChangeTicket>::Failure(
                        "runtime.world_key_unknown", "The World definition is unavailable.");
                }
                for (const auto& moduleId : definition->Install) {
                    const auto module = _state->ModulesById.find(moduleId);
                    if (module == _state->ModulesById.end() ||
                        !_worlds.HasModuleBinding(request.World, module->second)) {
                        return Result<RuntimeChangeTicket>::Failure(
                            "runtime.world_install_incomplete",
                            "Every configured World module must be installed before activation.");
                    }
                }
            }
            return _changes->ActivateWorld(request.World);
        case RequestKind::Cancel:
            return Result<RuntimeChangeTicket>::Failure(
                "runtime.request_kind_invalid",
                "Cancel requests are processed by the request dispatcher.");
    }
    return Result<RuntimeChangeTicket>::Failure(
        "runtime.request_kind_invalid",
        "RuntimeControl received an unknown request kind.");
}

void RuntimeControl::ProcessRequest(
    const QueuedRequest& request) noexcept {
    if (request.Kind == RequestKind::Cancel) {
        std::optional<RuntimeChangeTicket> actual;
        bool knownPublic = false;
        {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found != _queuedRequestStates.end()) {
                knownPublic = true;
                if (found->second.Ticket != request.Ticket) {
                    return;
                }
                if (found->second.State == RuntimeChangeState::Published ||
                    found->second.State == RuntimeChangeState::Failed ||
                    found->second.State == RuntimeChangeState::Cancelled) {
                    return;
                }
                if (found->second.Actual.IsValid()) {
                    actual = found->second.Actual;
                } else {
                    found->second.CancelRequested = true;
                    SetLocalTerminalStatusLocked(
                        found->second, RuntimeChangeState::Cancelled);
                    return;
                }
            }
        }
        if (!knownPublic) {
            // Pruned public history is terminal. Its numeric identity cannot
            // authorize cancellation in the independent coordinator namespace.
            return;
        }
        if (actual.has_value()) {
            auto cancelled = _changes == nullptr
                                  ? Result<void>::Failure(
                                        "runtime.stopped",
                                        "RuntimeControl has no active runtime change coordinator.")
                                  : _changes->Cancel(*actual);
            RuntimeChangeStatus settledStatus;
            bool settled = false;
            if (!cancelled &&
                cancelled.GetError().Code() == "runtime.ticket_settled" &&
                _changes != nullptr) {
                settledStatus = _changes->Query(*actual);
                settled = IsTerminalRuntimeState(settledStatus.State);
            }
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found != _queuedRequestStates.end()) {
                if (cancelled) {
                    found->second.State = RuntimeChangeState::Cancelled;
                } else if (settled) {
                    // Publication claim and Cancel share the Coordinator's
                    // PollMutex. If publication won the race, reflect its
                    // real terminal state instead of misreporting Failed.
                    found->second.State = settledStatus.State;
                    found->second.Failure = settledStatus.Failure;
                } else {
                    found->second.State = RuntimeChangeState::Failed;
                    found->second.Failure = cancelled.GetError();
                }
            }
        }
        return;
    }

    {
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            request.Ticket.RequestGeneration);
        if (found == _queuedRequestStates.end() ||
            found->second.CancelRequested) {
            return;
        }
    }

    try {
        auto result = ExecuteRequest(request);
        bool cancelAfterDispatch = false;
        std::optional<Error> dispatchFailure;
        {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found == _queuedRequestStates.end()) return;
            if (!result) {
                SetLocalTerminalStatusLocked(
                    found->second,
                    RuntimeChangeState::Failed,
                    result.GetError());
                dispatchFailure = result.GetError();
                found->second.RetryLinkPending =
                    ShouldAutomaticallyRetry(request, *dispatchFailure);
            } else {
                found->second.Actual = result.Value();
                cancelAfterDispatch = found->second.CancelRequested;
            }
        }
        if (dispatchFailure.has_value()) {
            static_cast<void>(ScheduleAutomaticRetry(
                request, *dispatchFailure));
            return;
        }
        if (cancelAfterDispatch) {
            auto cancelled = Result<void>::Failure(
                "runtime.stopped",
                "RuntimeControl stopped before the request was dispatched.");
            {
                cancelled = _changes == nullptr
                                ? Result<void>::Failure(
                                      "runtime.stopped",
                                      "RuntimeControl stopped before the request was dispatched.")
                                : _changes->Cancel(result.Value());
            }
            RuntimeChangeStatus settledStatus;
            bool settled = false;
            if (!cancelled &&
                cancelled.GetError().Code() == "runtime.ticket_settled") {
                if (_changes != nullptr) {
                    settledStatus = _changes->Query(result.Value());
                    settled = IsTerminalRuntimeState(settledStatus.State);
                }
            }
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found != _queuedRequestStates.end()) {
                if (cancelled) {
                    found->second.State = RuntimeChangeState::Cancelled;
                } else if (settled) {
                    found->second.State = settledStatus.State;
                    found->second.Failure = settledStatus.Failure;
                } else {
                    found->second.State = RuntimeChangeState::Failed;
                    found->second.Failure = cancelled.GetError();
                }
            }
            return;
        }
        {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found == _queuedRequestStates.end()) return;
            if (_changes == nullptr) {
                SetLocalTerminalStatusLocked(
                    found->second,
                    RuntimeChangeState::Failed,
                    Error{
                        "runtime.not_started",
                        "RuntimeControl stopped before the request was dispatched."});
                return;
            }
            found->second.State = _changes->Query(result.Value()).State;
        }
        if (request.Kind == RequestKind::Unload) {
            auto tracked = TrackUnloadTicket(request.Ticket, request.Module);
            if (!tracked) FailQueuedRequest(request, tracked.GetError());
        }
    } catch (const std::exception& exception) {
        FailQueuedRequest(
            request,
            Error{"runtime.request_dispatch_exception", exception.what()});
    } catch (...) {
        FailQueuedRequest(
            request,
            Error{
                "runtime.request_dispatch_exception",
                "RuntimeControl request dispatch threw an unknown exception."});
    }
}

Result<void> RuntimeControl::TrackUnloadTicket(
    RuntimeChangeTicket ticket, ModuleHandle module) {
    try {
        RuntimeChangeTicket actual;
        {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(ticket.RequestGeneration);
            if (found == _queuedRequestStates.end() || found->second.Ticket != ticket ||
                !found->second.Actual.IsValid() || found->second.Actual.Module != module)
                return Result<void>::Failure("runtime.unload_ticket_unknown",
                    "Unload observation requires the original public ticket and actual module transaction.");
            actual = found->second.Actual;
        }
        UnloadObservationScope observation;
        auto lock = LockControlMutex(_unloadMutex);
        _unloadTickets.emplace(actual.RequestGeneration, module);
        return Result<void>::Success();
    } catch (const std::bad_alloc&) {
        // Public history already owns the accepted request. Its original
        // cleanup path must settle that same Ticket, including a late winner.
        return Result<void>::Failure(
            "runtime.unload_observation_allocation_failed",
            "RuntimeControl could not retain the accepted unload observation.");
    }
}

void RuntimeControl::FailQueuedRequest(
    const QueuedRequest& request,
    Error failure) noexcept {
    RuntimeChangeTicket actual;
    bool cleaned = false;
    std::optional<RuntimeChangeStatus> settledStatus;
    try {
        {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found == _queuedRequestStates.end()) return;
            if (found->second.Ticket != request.Ticket) {
                return;
            }
            actual = found->second.Actual;
        }
        if (actual.IsValid()) {
            if (_changes != nullptr) {
                const auto cancelled = _changes->Cancel(actual);
                if (cancelled) {
                    cleaned = true;
                } else if (cancelled.GetError().Code() ==
                           "runtime.ticket_settled") {
                    const auto status = _changes->Query(actual);
                    cleaned = IsTerminalRuntimeState(status.State);
                    if (cleaned) settledStatus = status;
                }
            }
            if (cleaned) {
                if (settledStatus.has_value() &&
                    settledStatus->State == RuntimeChangeState::Published &&
                    request.Kind == RequestKind::Unload) {
                    RemoveWatch(request.Module);
                }
                auto unloadLock = LockControlMutex(_unloadMutex);
                _unloadTickets.erase(actual.RequestGeneration);
            }
        } else {
            cleaned = true;
        }
    } catch (...) {
        cleaned = false;
    }
    if (!cleaned) {
        try {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found != _queuedRequestStates.end() &&
                found->second.Ticket == request.Ticket &&
                !IsTerminalRuntimeState(found->second.State)) {
                found->second.CancelRequested = true;
                found->second.DispatchFailure = std::move(failure);
            }
        } catch (...) {
        }
        return;
    }
    try {
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            request.Ticket.RequestGeneration);
        if (found == _queuedRequestStates.end()) return;
        if (found->second.State == RuntimeChangeState::Cancelled) return;
        if (settledStatus.has_value()) {
            found->second.State = settledStatus->State;
            found->second.Failure = settledStatus->Failure;
            return;
        }
        found->second.DispatchFailure.reset();
        SetLocalTerminalStatusLocked(
            found->second,
            RuntimeChangeState::Failed,
            std::move(failure));
    } catch (...) {
    }
}

void RuntimeControl::RetryQueuedRequestCleanups() noexcept {
    std::vector<std::pair<QueuedRequest, Error>> retries;
    try {
        {
            auto lock = LockControlMutex(_requestMutex);
            retries.reserve(_queuedRequestStates.size());
            for (const auto& [generation, state] : _queuedRequestStates) {
                static_cast<void>(generation);
                if (!state.DispatchFailure.has_value() ||
                    !state.Actual.IsValid() ||
                    IsTerminalRuntimeState(state.State)) {
                    continue;
                }
                retries.emplace_back(
                    QueuedRequest{
                        state.Kind,
                        state.Ticket,
                        state.World,
                        state.Ticket.Module,
                    },
                    *state.DispatchFailure);
            }
        }
        for (auto& [request, failure] : retries) {
            FailQueuedRequest(request, std::move(failure));
        }
    } catch (...) {
        // Cleanup remains registered and is retried at the next boundary.
    }
}

bool RuntimeControl::IsRequestBlockedLocked(
    const QueuedRequest& request) const noexcept {
    if (request.Kind == RequestKind::Cancel) return false;
    for (const auto& [generation, state] : _queuedRequestStates) {
        static_cast<void>(generation);
        if (state.Ticket == request.Ticket ||
            state.TerminalStatus.has_value() ||
            IsTerminalRuntimeState(state.State) ||
            !state.Actual.IsValid()) {
            continue;
        }
        if (request.Module.IsValid() && state.Ticket.Module.IsValid() &&
            request.Module == state.Ticket.Module) {
            return true;
        }
        if (request.World.IsValid() && state.World.IsValid() &&
            request.World == state.World) {
            return true;
        }
    }
    return false;
}

std::uint8_t RuntimeControl::EffectivePriorityLocked(
    const QueuedRequest& request) const noexcept {
    auto priority = static_cast<std::uint8_t>(request.Priority);
    const auto age = _requestEpoch >= request.EnqueueEpoch
                         ? _requestEpoch - request.EnqueueEpoch
                         : std::uint64_t{0};
    const auto promotions = age / _config.RequestAgingEpochs;
    if (promotions >= priority) return 0;
    return static_cast<std::uint8_t>(
        priority - static_cast<std::uint8_t>(promotions));
}

bool RuntimeControl::ShouldAutomaticallyRetry(
    const QueuedRequest& request,
    const Error& failure) const noexcept {
    if (!request.AutomaticRetry || request.Kind == RequestKind::Cancel ||
        request.Attempt > _config.MaxAutomaticRetries) {
        return false;
    }
    return failure.Code() == "runtime.module_change_in_progress" ||
           failure.Code() == "runtime.module_retirement_pending" ||
           failure.Code() == "runtime.pending_budget_exhausted" ||
           failure.Code() == "runtime.change_history_full" ||
           failure.Code() == "scheduler.publication_registry_busy" ||
           failure.Code() == "scheduler.publication_queue_busy" ||
           failure.Code() == "scheduler.publication_closure_busy" ||
           failure.Code() == "runtime.world_change_in_progress" ||
           failure.Code() == "world.destroy_quiesce_busy";
}

bool RuntimeControl::ScheduleAutomaticRetry(
    const QueuedRequest& request,
    const Error& failure) noexcept {
    if (!ShouldAutomaticallyRetry(request, failure) ||
        request.Attempt == std::numeric_limits<std::uint64_t>::max()) {
        return false;
    }
    try {
        auto retry = request;
        retry.Ticket = {};
        retry.ParentTicket = request.Ticket;
        retry.Attempt = request.Attempt + 1;
        retry.QueueSequence = 0;
        retry.EnqueueEpoch = 0;
        auto scheduled = EnqueueRequest(std::move(retry));
        if (scheduled) return true;
        auto lock = LockControlMutex(_requestMutex);
        const auto found = _queuedRequestStates.find(
            request.Ticket.RequestGeneration);
        if (found != _queuedRequestStates.end() &&
            found->second.Ticket == request.Ticket) {
            found->second.RetryLinkPending = false;
        }
        return false;
    } catch (...) {
        try {
            auto lock = LockControlMutex(_requestMutex);
            const auto found = _queuedRequestStates.find(
                request.Ticket.RequestGeneration);
            if (found != _queuedRequestStates.end() &&
                found->second.Ticket == request.Ticket) {
                found->second.RetryLinkPending = false;
            }
        } catch (...) {
        }
        return false;
    }
}

void RuntimeControl::DrainRequests(RuntimeAdvanceReport& report) noexcept {
    try {
        for (std::size_t dispatched = 0;
             dispatched < _config.MaxRequestsPerEpoch;
             ++dispatched) {
            std::optional<QueuedRequest> selected;
            {
                auto lock = LockControlMutex(_requestMutex);
                auto best = _requestQueue.end();
                std::uint8_t bestPriority =
                    std::numeric_limits<std::uint8_t>::max();
                std::uint64_t bestSequence =
                    std::numeric_limits<std::uint64_t>::max();
                for (auto iterator = _requestQueue.begin();
                     iterator != _requestQueue.end();
                     ++iterator) {
                    if (IsRequestBlockedLocked(*iterator)) continue;
                    const auto priority = EffectivePriorityLocked(*iterator);
                    if (best == _requestQueue.end() ||
                        priority < bestPriority ||
                        (priority == bestPriority &&
                         iterator->QueueSequence < bestSequence)) {
                        best = iterator;
                        bestPriority = priority;
                        bestSequence = iterator->QueueSequence;
                    }
                }
                if (best == _requestQueue.end()) break;
                selected.emplace(std::move(*best));
                _requestQueue.erase(best);
            }
            const auto& request = *selected;
            ++report.DrainedRequests;
            ProcessRequest(request);
            if (request.Kind != RequestKind::Cancel) {
                auto lock = LockControlMutex(_requestMutex);
                const auto found = _queuedRequestStates.find(
                    request.Ticket.RequestGeneration);
                if (found != _queuedRequestStates.end() &&
                    found->second.State == RuntimeChangeState::Failed) {
                    ++report.FailedRequests;
                    if (found->second.RetryTicket.IsValid()) {
                        ++report.RetriedRequests;
                    }
                    if (report.FirstFailureCode == 0) {
                        const auto& failure =
                            found->second.TerminalStatus.has_value() &&
                                    found->second.TerminalStatus->Failure.has_value()
                                ? found->second.TerminalStatus->Failure
                                : found->second.Failure.has_value()
                                      ? found->second.Failure
                                      : found->second.DispatchFailure;
                        report.FirstFailureCode = MakeTypeId(
                            failure.has_value()
                                ? failure->Code()
                                : "runtime.request_failed");
                    }
                }
            }
        }
        auto lock = LockControlMutex(_requestMutex);
        report.DeferredRequests = _requestQueue.size();
        if (_requestEpoch != std::numeric_limits<std::uint64_t>::max()) {
            ++_requestEpoch;
        }
    } catch (...) {
        if (report.ErrorCode == 0) {
            report.ErrorCode = MakeTypeId("runtime.request_dispatch_failed");
        }
    }
}

void RuntimeControl::RemoveWatch(ModuleHandle module) noexcept {
    auto lock = LockControlMutex(_watchMutex);
    _watched.erase(
        std::remove_if(
            _watched.begin(), _watched.end(), [&](const auto& entry) {
                return entry.Module == module;
            }),
        _watched.end());
}

RuntimeAdvanceReport RuntimeControl::PrepareForEpoch() noexcept {
    RuntimeAdvanceReport report;
    if (!IsOwnerThread()) {
        report.ErrorCode = MakeTypeId("runtime.wrong_control_thread");
        return report;
    }
    OwnerOperation operation(*this);
    if (!operation) {
        report.ErrorCode = MakeTypeId("runtime.control_operation_busy");
        return report;
    }
    {
        auto lock = LockControlMutex(_stateMutex);
        report.State = _controlState;
    }
    if (report.State != RuntimeControlState::Running) {
        return report;
    }
    try {
        // Resource's existing retirement pump advances a committed startup
        // configuration; do not add a second control-call/pump chain here.
        // A cancelled candidate may lose its final snapshot long after Cancel.
        // Destroy only at this owner safe point, before taking coordinator
        // locks; progress must not depend on another successful publication.
        _worlds.PumpLocationObjectRetirement();
        _worlds.DrainCommittedEpochEvents();
        DrainRequests(report);
        RetryQueuedRequestCleanups();
        std::vector<std::pair<ModuleHandle, std::uint64_t>> observed;
        {
            auto lock = LockControlMutex(_watchMutex);
            for (const auto& entry : _watched)
                if (entry.PendingRevision > entry.AcceptedRevision)
                    observed.emplace_back(entry.Module, entry.PendingRevision);
        }
        report.ObservedModuleChanges = observed.size();
        for (const auto& [module, revision] : observed) {
            QueuedRequest observedRequest{RequestKind::Reload, {}, {}, module};
            observedRequest.Priority = RuntimeRequestPriority::Background;
            observedRequest.AutomaticRetry = true;
            auto reload = EnqueueRequest(std::move(observedRequest));
            if (!reload) {
                ++report.FailedModuleChanges;
                if (report.FirstFailureCode == 0) {
                    report.FirstFailureCode = MakeTypeId(
                        reload.GetError().Code());
                }
                const ModuleGenerationOwner owner{
                    module, _modules.GetCodeGeneration(module)};
                _events.EmitKernel([&] {
                    return Event::Create(
                        Severity::RecoverableError,
                        DiagnosticPhase::Runtime,
                        KernelDiagnosticProducer(
                            MakeTypeId("tye.runtime.control"), owner),
                        reload.GetError().Code(),
                        reload.GetError().Message(),
                        owner.IsValid()
                            ? std::vector<DiagnosticSubject>{
                                  HostVerifiedDiagnosticSubject(
                                      abi::MakeModuleSubject(owner))}
                            : std::vector<DiagnosticSubject>{});
                });
            } else {
                auto lock = LockControlMutex(_watchMutex);
                const auto entry = std::find_if(_watched.begin(), _watched.end(),
                    [module](const auto& value) { return value.Module == module; });
                if (entry != _watched.end()) {
                    entry->AcceptedRevision = std::max(entry->AcceptedRevision, revision);
                    if (entry->PendingRevision <= entry->AcceptedRevision) entry->PendingRevision = 0;
                }
                ++report.AcceptedModuleChanges;
            }
        }
        {
            if (_changes == nullptr) {
                report.ErrorCode = MakeTypeId("runtime.not_started");
                return report;
            }
            _changes->PrepareControlThread();
            {
                auto lock = LockControlMutex(_stateMutex);
                if (_state != nullptr) {
                    std::erase_if(_state->Worlds, [&](WorldHandle world) {
                        return !_worlds.IsActive(world);
                    });
                    for (auto& [key, world] : _state->WorldsByKey) {
                        static_cast<void>(key);
                        if (!_worlds.IsActive(world)) world = {};
                    }
                }
            }
            // RuntimeChangeCoordinator drains Scheduler, World, and Module
            // ownership first. Resource payload retirement is deliberately last.
            _resources.RetireCommittedResourceUpdates();
            std::vector<std::pair<std::uint64_t, ModuleHandle>> unloads;
            {
                auto lock = LockControlMutex(_unloadMutex);
                unloads.reserve(_unloadTickets.size());
                for (const auto& entry : _unloadTickets) {
                    unloads.push_back(entry);
                }
            }
            for (const auto& [generation, module] : unloads) {
                const auto status = _changes->Query(RuntimeChangeTicket{
                    generation, module});
                if (status.State == RuntimeChangeState::Published) {
                    RemoveWatch(module);
                    auto lock = LockControlMutex(_unloadMutex);
                    _unloadTickets.erase(generation);
                } else if (status.State == RuntimeChangeState::Cancelled ||
                           status.State == RuntimeChangeState::Failed) {
                    auto lock = LockControlMutex(_unloadMutex);
                    _unloadTickets.erase(generation);
                }
            }
        }
    } catch (...) {
        ++report.FailedModuleChanges;
        report.ErrorCode = MakeTypeId("runtime.advance_exception");
        if (report.FirstFailureCode == 0) {
            report.FirstFailureCode = report.ErrorCode;
        }
        RecordBoundaryFailure(
            "runtime.advance_exception",
            "RuntimeControl caught an exception during control-thread epoch preparation.");
        _events.EmitKernel([&] {
            return Event::Create(
                Severity::RecoverableError,
                DiagnosticPhase::Runtime,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.runtime.control")),
                "runtime.advance_exception",
                "RuntimeControl caught an exception during control-thread epoch preparation.",
                {});
        });
    }
    FlushTicketDiagnostics();
    static_cast<void>(PublishDiagnosticSnapshot());
    return report;
}

RuntimeBoundaryReport RuntimeControl::CommitReadyAtEpochBoundary() noexcept {
    RuntimeBoundaryReport report;
    if (!IsBoundaryOwnerThread()) {
        report.Ready = false;
        report.ErrorCode = MakeTypeId("runtime.wrong_control_thread");
        return report;
    }
    try {
        auto* changes = _boundaryChanges.load(std::memory_order_acquire);
        if (changes == nullptr) {
            report.Ready = false;
            report.ErrorCode = MakeTypeId("runtime.not_started");
            return report;
        }
        report.ValidatedChanges = 0;
        report.Ready = changes->ValidateReadyAtEpochBoundary(
            &report.ValidatedChanges);
        if (!report.Ready) {
            report.ErrorCode = MakeTypeId("runtime.ready_token_invalid");
        }
    } catch (...) {
        report.Ready = false;
        report.ErrorCode = MakeTypeId("runtime.boundary_commit_exception");
    }
    return report;
}

RuntimeCompletionReport RuntimeControl::CompleteAtEpochBoundary() noexcept {
    RuntimeCompletionReport report;
    report.State = _boundaryControlState.load(std::memory_order_acquire);
    if (!IsBoundaryOwnerThread()) return report;
    if (report.State != RuntimeControlState::Running) {
        return report;
    }
    report.Resources =
        _resources.TryCommitResourceUpdatesAtEpochBoundary();
    if (auto* changes = _boundaryChanges.load(std::memory_order_acquire);
        changes != nullptr) {
        report.PublishedChanges =
            changes->CompletePublicationsAtEpochBoundary();
    }
    return report;
}

Result<void> RuntimeControl::Stop() {
    auto owner = RequireOwnerThread();
    if (!owner) return owner;
    OwnerOperation operation(*this);
    if (!operation) return Result<void>::Failure("runtime.control_operation_busy",
        "A control operation is active; Stop cannot reenter its module callback.");
    if (_scheduler.HasRunInFlight()) {
        return Result<void>::Failure(
            "runtime.stop_scheduler_running",
            "RuntimeControl::Stop requires Scheduler::Run to return before coordinator retirement.");
    }
    bool faultedWithoutStartup = false;
    {
        auto lock = LockControlMutex(_stateMutex);
        faultedWithoutStartup = !_startupTransaction &&
            _controlState == RuntimeControlState::Faulted;
    }
    if (faultedWithoutStartup) {
        // A failed Start may have rolled back every scope while the
        // coordinator still owns its cold-start bookkeeping.
        auto finalized = ForceStop(false, _config.LocationPreparationDeadlineNs());
        {
            auto lock = LockControlMutex(_stateMutex);
            _controlState = finalized ? RuntimeControlState::Stopped : RuntimeControlState::StoppingBlocked;
            _boundaryControlState.store(_controlState, std::memory_order_release);
            if (!finalized) _lastFailure = finalized.GetError();
        }
        return finalized;
    }
    if (_startupTransaction && !_startupTransaction->Published) {
        StopWatcher();
        auto cleaned = RollbackStartup();
        std::shared_ptr<StartupTransaction> retired;
        {
            auto lock = LockControlMutex(_stateMutex);
            _controlState = cleaned ? RuntimeControlState::Stopping : RuntimeControlState::StoppingBlocked;
            _boundaryControlState.store(_controlState, std::memory_order_release);
            if (cleaned) {
                _state = nullptr;
                retired = std::move(_startupTransaction);
            } else _lastFailure = cleaned.GetError();
        }
        if (!cleaned) return cleaned;
        retired.reset();
        auto finalized = ForceStop(false, _config.LocationPreparationDeadlineNs());
        {
            auto lock = LockControlMutex(_stateMutex);
            _controlState = finalized ? RuntimeControlState::Stopped : RuntimeControlState::StoppingBlocked;
            _boundaryControlState.store(_controlState, std::memory_order_release);
            if (!finalized) _lastFailure = finalized.GetError();
        }
        return finalized;
    }
    RuntimeControlState state;
    {
        auto lock = LockControlMutex(_stateMutex);
        state = _controlState;
    }
    if (state == RuntimeControlState::Stopped) {
        return Result<void>::Success();
    }
    if (state == RuntimeControlState::Cold) {
        return Result<void>::Failure(
            "runtime.stop_before_start",
            "RuntimeControl cannot stop before its one allowed Start call.");
    }
    if (state != RuntimeControlState::Stopping &&
        state != RuntimeControlState::StoppingBlocked) {
        auto lock = LockControlMutex(_stateMutex);
        _controlState = RuntimeControlState::Stopping;
    }
    auto stopBudget = HoldEmergencyBudget(
        _budget,
        BudgetAdmissionCategory::Stop,
        MakeTypeId("tye.runtime.stop"));
    if (_budget != nullptr) {
        _budget->CloseOrdinaryAdmission();
    }
    _boundaryControlState.store(
        RuntimeControlState::Stopping, std::memory_order_release);
    _boundaryChanges.store(nullptr, std::memory_order_release);
    _scheduler.RequestStop();
    StopWatcher();
    // Return unpublished candidates' original Prepare claims before taking
    // Stop's global async claim. Published retirement may still be blocked:
    // continue cancelling active work, then require the full coordinator
    // barrier below before releasing any execution or World dependencies.
    if (_changes != nullptr) static_cast<void>(_changes->PrepareStop());
    auto asyncQuiesced = [&]() -> Result<AsyncQuiesceReport> {
        if (_stopAsyncQuiesce == nullptr) {
            auto prepared = _scheduler.PrepareAsyncQuiesce(
                {}, {}, AsyncCancelReason::Stop);
            if (!prepared) return Result<AsyncQuiesceReport>::Failure(prepared.GetError());
            _stopAsyncQuiesce = std::move(prepared).Value();
        }
        const auto phase = _stopAsyncQuiesce->Phase.load(std::memory_order_acquire);
        if (phase == AsyncQuiesceTransactionPhase::CommittedRetiring ||
            phase == AsyncQuiesceTransactionPhase::Retired) {
            return Result<AsyncQuiesceReport>::Success({});
        }
        return _scheduler.CommitAsyncQuiesce(_stopAsyncQuiesce);
    }();
    if (!asyncQuiesced) {
        const Error failure{
            asyncQuiesced.GetError().Code(),
            asyncQuiesced.GetError().Message()};
        {
            auto lock = LockControlMutex(_stateMutex);
            _lastFailure = failure;
            _controlState = RuntimeControlState::StoppingBlocked;
        }
        _boundaryControlState.store(
            RuntimeControlState::StoppingBlocked, std::memory_order_release);
        return Result<void>::Failure(failure);
    }
    const bool commitBlocked = asyncQuiesced.Value().BlockerCount != 0 ||
                               asyncQuiesced.Value().DroppedBlockers != 0;
    if (!commitBlocked) _scheduler.PumpAsyncRetirements();
    if (commitBlocked || _scheduler.HasAsyncRetirementBlocker()) {
        const Error failure{
            "runtime.stop_async_retirement_blocked",
            "RuntimeControl is waiting for Host-owned asynchronous work and TaskGroups to retire."};
        {
            auto lock = LockControlMutex(_stateMutex);
            _lastFailure = failure;
            _controlState = RuntimeControlState::StoppingBlocked;
        }
        _boundaryControlState.store(
            RuntimeControlState::StoppingBlocked, std::memory_order_release);
        return Result<void>::Failure(failure);
    }
    auto coordinatorReady = PrepareCoordinatorStop();
    if (!coordinatorReady) return coordinatorReady;
    const auto preparationDeadline = _config.LocationPreparationDeadlineNs();
    bool hasStartupState = false;
    {
        auto lock = LockControlMutex(_stateMutex);
        hasStartupState = _state != nullptr;
    }
    if (hasStartupState) {
        // Drop every Scheduler-owned plan, execution, and layout proof before
        // World destruction releases module object Host bridges. Retired
        // command bindings may still own ResourceLease states whose final
        // release calls back through those bridges.
        _scheduler.ClearExecutionState();
        _stopAsyncQuiesce.reset();
        auto worldsShutdown = _startup.ShutdownWorlds(*_state, preparationDeadline);
        if (!worldsShutdown) {
            const Error failure{
                worldsShutdown.GetError().Code(),
                worldsShutdown.GetError().Message()};
            {
                auto lock = LockControlMutex(_stateMutex);
                _lastFailure = failure;
                _controlState = RuntimeControlState::StoppingBlocked;
            }
            _boundaryControlState.store(
                RuntimeControlState::StoppingBlocked,
                std::memory_order_release);
            return Result<void>::Failure(failure);
        }
        auto staticShutdown =
            _startup.ShutdownStaticInstallations(*_state, preparationDeadline);
        if (!staticShutdown) {
            const Error failure{
                staticShutdown.GetError().Code(),
                staticShutdown.GetError().Message()};
            {
                auto lock = LockControlMutex(_stateMutex);
                _lastFailure = failure;
                _controlState = RuntimeControlState::StoppingBlocked;
            }
            _boundaryControlState.store(
                RuntimeControlState::StoppingBlocked,
                std::memory_order_release);
            return Result<void>::Failure(failure);
        }
        auto locationsShutdown = _worlds.PrepareLocationObjectShutdown();
        if (!locationsShutdown) {
            const Error failure{locationsShutdown.GetError().Code(),
                locationsShutdown.GetError().Message()};
            {
                auto lock = LockControlMutex(_stateMutex);
                _lastFailure = failure;
                _controlState = RuntimeControlState::StoppingBlocked;
            }
            _boundaryControlState.store(
                RuntimeControlState::StoppingBlocked, std::memory_order_release);
            return Result<void>::Failure(failure);
        }
    }
    // Dropping execution and World/Static bindings can leave retired Resource
    // versions holding provider code. The Epoch pump no longer runs after
    // Scheduler::Run returns, so advance that owner before testing code leases.
    auto resourcesShutdown=_resources.PreparePipelineShutdown(std::chrono::steady_clock::now()+
        std::chrono::milliseconds(_config.LocationPreparationMilliseconds));
    if(!resourcesShutdown){
        const Error failure{"runtime.stop_resource_retirement_pending",resourcesShutdown.GetError().Message()};
        {auto lock=LockControlMutex(_stateMutex);_lastFailure=failure;_controlState=RuntimeControlState::StoppingBlocked;}
        _boundaryControlState.store(RuntimeControlState::StoppingBlocked,std::memory_order_release);
        return Result<void>::Failure(failure);
    }
    _resources.PumpScopedLoads();
    Result<void> shutdownReady = Result<void>::Success();
    {
        auto lock = LockControlMutex(_stateMutex);
        if (_state != nullptr) {
            shutdownReady = _modules.PreflightShutdown(_state->Modules);
        }
    }
    if (!shutdownReady) {
        const Error failure{
            "runtime.stop_leases_busy",
            shutdownReady.GetError().Message()};
        {
            auto lock = LockControlMutex(_stateMutex);
            _lastFailure = failure;
            _controlState = RuntimeControlState::StoppingBlocked;
        }
        _boundaryControlState.store(
            RuntimeControlState::StoppingBlocked, std::memory_order_release);
        return Result<void>::Failure(failure);
    }
    _worlds.DrainCommittedEpochEvents();
    auto stopped = ForceStop(false, preparationDeadline);
    if (!stopped) {
        const Error failure{
            stopped.GetError().Code(),
            stopped.GetError().Message()};
        {
            auto lock = LockControlMutex(_stateMutex);
            _lastFailure = failure;
            _controlState = RuntimeControlState::StoppingBlocked;
        }
        _boundaryControlState.store(
            RuntimeControlState::StoppingBlocked, std::memory_order_release);
        return Result<void>::Failure(failure);
    }
    {
        auto lock = LockControlMutex(_stateMutex);
        _controlState = RuntimeControlState::Stopped;
    }
    _boundaryControlState.store(
        RuntimeControlState::Stopped, std::memory_order_release);
    static_cast<void>(PublishDiagnosticSnapshot(
        BudgetAdmissionCategory::DiagnosticCritical));
    return Result<void>::Success();
}

Result<void> RuntimeControl::AdoptRetainedHostStopThread() noexcept {
    if (_scheduler.HasRunInFlight()) {
        return Result<void>::Failure(
            "runtime.retained_stop_scheduler_running",
            "The retained Host service cannot adopt RuntimeControl while Scheduler is running.");
    }
    {
        auto lock = LockControlMutex(_stateMutex);
        if (_controlState != RuntimeControlState::Running &&
            _controlState != RuntimeControlState::Stopping &&
            _controlState != RuntimeControlState::StoppingBlocked &&
            _controlState != RuntimeControlState::Stopped) {
            return Result<void>::Failure(
                "runtime.retained_stop_state_invalid",
                "RuntimeControl is not in a state that permits retained Host stop adoption.");
        }
    }
    auto lock = LockControlMutex(_ownerThreadMutex);
    const auto current = std::this_thread::get_id();
    if (_ownerOperationActive) return Result<void>::Failure("runtime.control_operation_busy",
        "An active control operation must return before retained ownership can move.");
    if (_ownerThread == current) return Result<void>::Success();
    _ownerThread = current;
    _ownerThreadToken.store(CurrentThreadToken(), std::memory_order_release);
    return Result<void>::Success();
}

Result<void> RuntimeControl::PrepareCoordinatorStop() noexcept {
    if (_changes == nullptr || _changes->PrepareStop()) return Result<void>::Success();
    auto stateLock = LockControlMutex(_stateMutex);
    _controlState = RuntimeControlState::StoppingBlocked;
    _boundaryControlState.store(_controlState, std::memory_order_release);
    _lastFailure = Error{"runtime.publication_readers_pending",
        "RuntimeControl retains its owners until publication callbacks and candidate retirement have completed."};
    return Result<void>::Failure(_lastFailure->Code(), _lastFailure->Message());
}

Result<void> RuntimeControl::ForceStop(bool reserveBudget, std::uint64_t waitDeadlineNs) noexcept {
    if (_scheduler.HasRunInFlight()) return Result<void>::Failure("runtime.stop_scheduler_running",
        "Scheduler must exit before RuntimeControl ownership can be retired.");
    if (_startupTransaction && !_startupTransaction->Published) {
        StopWatcher();
        return RollbackStartup();
    }
    auto stopBudget = reserveBudget
                          ? HoldEmergencyBudget(
                                _budget,
                                BudgetAdmissionCategory::Stop,
                                MakeTypeId("tye.runtime.force_stop"))
                          : BudgetReservation{};
    _boundaryChanges.store(nullptr, std::memory_order_release);
    StopWatcher();
    _worlds.DrainCommittedEpochEvents();
    // Settle any publication completed by the last Epoch before the
    // coordinator is retired and unresolved requests are failed.
    FlushTicketDiagnostics();
    {
        auto watchLock = LockControlMutex(_watchMutex);
        _watched.clear();
    }
    {
        auto unloadLock = LockControlMutex(_unloadMutex);
        _unloadTickets.clear();
    }
    {
        auto stateLock = LockControlMutex(_stateMutex);
        auto requestLock = LockControlMutex(_requestMutex);
        for (auto& [generation, state] : _queuedRequestStates) {
            static_cast<void>(generation);
            if (state.TerminalStatus.has_value()) {
                continue;
            }
            SetLocalTerminalStatusLocked(
                state,
                RuntimeChangeState::Failed,
                Error{
                    "runtime.stopped",
                    "RuntimeControl stopped before the request completed."});
        }
        _requestQueue.clear();
    }
    auto coordinatorReady = PrepareCoordinatorStop();
    if (!coordinatorReady) return coordinatorReady;
    std::unique_ptr<RuntimeChangeCoordinator> retiredChanges;
    {
        auto coordinatorLock = LockControlMutex(_coordinatorMutex);
        retiredChanges = std::move(_changes);
    }
    retiredChanges.reset();
    if (_state != nullptr) {
        auto shutdown = _startup.Shutdown(*_state, waitDeadlineNs);
        if (!shutdown || !_state->Empty()) {
            const auto failure = !shutdown
                ? shutdown.GetError()
                : Error{
                      "runtime.stop_cleanup_incomplete",
                      "RuntimeControl retained unresolved startup ownership after shutdown."};
            auto stateLock = LockControlMutex(_stateMutex);
            _lastFailure = failure;
            _controlState = RuntimeControlState::StoppingBlocked;
            _boundaryControlState.store(
                RuntimeControlState::StoppingBlocked,
                std::memory_order_release);
            return Result<void>::Failure(failure);
        }
    }
    {
        auto stateLock = LockControlMutex(_stateMutex);
        _state = nullptr;
        _startupTransaction.reset();
        _activeAssembly.reset();
        _worldInstanceOrigins.clear();
    }
    FlushTicketDiagnostics();
    return Result<void>::Success();
}

std::unique_lock<std::mutex> RuntimeControl::LockControlMutex(std::mutex& mutex) const {
    try {
        if (const auto hook = ControlMutexHookForTesting.load(std::memory_order_acquire)) {
            using Kind = runtime_control_test::ControlMutex;
            const auto kind = &mutex == &_stateMutex ? Kind::State
                : &mutex == &_watchMutex ? Kind::Watch
                : &mutex == &_requestMutex ? Kind::Request
                : &mutex == &_coordinatorMutex ? Kind::Coordinator
                : &mutex == &_unloadMutex ? Kind::Unload
                : &mutex == &_ownerThreadMutex ? Kind::OwnerThread : Kind::Other;
            hook(this, kind);
        }
        return std::unique_lock<std::mutex>(mutex);
    } catch (const std::system_error&) {
        // Facility failure must stop at the owning lock, before capture,
        // request, startup or shutdown recovery can downgrade it.
        std::fputs("TYE fatal: Host runtime control synchronization failed.\n", stderr);
        std::abort();
    }
}

RuntimeControlSnapshot RuntimeControl::Snapshot() const {
    RuntimeControlState state;
    std::optional<Error> failure;
    {
        auto lock = LockControlMutex(_stateMutex);
        state = _controlState;
        failure = _lastFailure;
    }
    std::size_t watched = 0;
    {
        auto lock = LockControlMutex(_watchMutex);
        watched = _watched.size();
    }
    std::size_t queued = 0;
    std::array<std::size_t, 4> queuedByPriority{};
    std::uint64_t oldestQueuedAge = 0;
    std::size_t rejectedRequests = 0;
    std::size_t automaticRetries = 0;
    bool ticketEvidenceIncomplete = false;
    std::size_t droppedTicketEvidence = 0;
    {
        auto lock = LockControlMutex(_requestMutex);
        queued = _requestQueue.size();
        for (const auto& request : _requestQueue) {
            const auto priority = static_cast<std::size_t>(request.Priority);
            if (priority < queuedByPriority.size()) {
                ++queuedByPriority[priority];
            }
            const auto age = _requestEpoch >= request.EnqueueEpoch
                                 ? _requestEpoch - request.EnqueueEpoch
                                 : std::uint64_t{0};
            oldestQueuedAge = std::max(oldestQueuedAge, age);
        }
        rejectedRequests = _rejectedRequests;
        automaticRetries = _automaticRetries;
        ticketEvidenceIncomplete = _ticketEvidenceIncomplete;
        droppedTicketEvidence = _droppedTicketEvidence;
    }
    std::size_t pendingChanges = 0;
    {
        auto coordinatorLock = LockControlMutex(_coordinatorMutex);
        if (_changes != nullptr) {
            pendingChanges = _changes->PendingCount();
        }
    }
    return RuntimeControlSnapshot{
        state,
        pendingChanges,
        queued,
        queuedByPriority,
        oldestQueuedAge,
        rejectedRequests,
        automaticRetries,
        watched,
        HasOwnerThread(),
        ticketEvidenceIncomplete,
        droppedTicketEvidence,
        std::move(failure),
    };
}

}  // namespace tye
