#include <common/include/coreOnly/tye/common/IdentityTestAccess.hpp>
#include <atomic>
#include <array>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <latch>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <system_error>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/GraphCompileTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntimeTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/OneTbbVersionContract.hpp>
#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleBinaryApi.hpp>
#include <ModuleManager/include/Support/tye/module/ControlAccess.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceCommandAccess.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include "internal/SystemHostTestHooks.hpp"
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SystemHostTopologyTransaction.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerTestHooks.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/RuntimePlanPartitioner.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldCommandAccess.hpp>

struct RegisteredCommandProbe final {
    int* Bound = nullptr;
    explicit RegisteredCommandProbe(int* bound = nullptr) : Bound(bound) {}
    void Bind(tye::CommandBindContext&) {
        if (Bound != nullptr) ++*Bound;
    }
    tye::CommandResult Run(tye::CommandRunContext&) {
        return tye::CommandResult::Success();
    }
};

template <>
struct tye::CommandTypeRegistration<RegisteredCommandProbe> final {
    static constexpr std::string_view StableKey = "test.scheduler.registered_probe";
    static constexpr std::uint32_t HistoryNumber = 7;
    static constexpr bool Required = false;
};

namespace tye {
// Observe original registries; the bounded identity fault below temporarily
// closes allocation without issuing or reusing a token. Lifecycles use the
// normal install/cancel/retirement operations.
struct WorldManagerMetadataTestAccess final {
    static std::size_t Count(const WorldManager& worlds) {
        return worlds._generationPlanMetadata.size();
    }
    static std::size_t QuiesceCount(const WorldManager& worlds) { return worlds._quiesceTransactions.size(); }
    static std::uint64_t ExchangeQuiesceNext(WorldManager& worlds, std::uint64_t next) {
        return std::exchange(worlds._nextQuiesceTransaction, next);
    }
    static std::weak_ptr<const void> Observe(const WorldManager& worlds, ModuleGenerationOwner owner) {
        const auto found = worlds._generationPlanMetadata.find(owner);
        return found == worlds._generationPlanMetadata.end()
            ? std::weak_ptr<const void>{} : found->second.Value;
    }
    static std::size_t LeaseCount(const WorldManager& worlds, ModuleGenerationOwner owner) {
        const auto found = worlds._generationPlanMetadata.find(owner);
        return found == worlds._generationPlanMetadata.end() ? 0 : found->second.CodeLifetimes.size();
    }
};
} // namespace tye

namespace {

using namespace tye;

std::atomic<bool> ExecutionAbortEntered{false};
std::atomic<bool> ExecutionAbortRelease{false};
void HoldExecutionAbort() noexcept {
    ExecutionAbortEntered.store(true, std::memory_order_release);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ExecutionAbortRelease.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

constexpr CheckPoint InputPoint =
    CheckPoint::Named("test.check_point.input");
constexpr CheckPoint UpdatePoint =
    CheckPoint::Named("test.check_point.update");
constexpr CheckPoint WorldReadyPoint =
    CheckPoint::Named("test.check_point.world_ready");
constexpr TypeId FakeAccessDomain =
    MakeTypeId("test.command_access.fake");
constexpr std::array UpdateAfter{InputPoint};
constexpr CheckPointSpec InputPointSpec{.Point = InputPoint};
constexpr CheckPointSpec UpdatePointSpec{
    .Point = UpdatePoint,
    .After = UpdateAfter,
};
constexpr CheckPointSpec WorldReadyPointSpec{
    .Point = WorldReadyPoint,
};

void Require(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

void TestCommandTypeRegistration() {
    static_assert(sizeof(TyePlanCommandRegistrationV1) == 56);
    static_assert(sizeof(TyePlanCommandRegistryViewV1) == 32);
    HostBuildContext selection;
    Require(selection.SetOptionalCommandSelection(
                {MakeTypeId("test.scheduler.registered_probe")}) &&
                selection.AdmitCommand(
                    RegisteredCommandOf<RegisteredCommandProbe>()),
            "A valid optional Command selection was rejected.");
    Require(!selection.SetOptionalCommandSelection({0}) &&
                selection.AdmitCommand(
                    RegisteredCommandOf<RegisteredCommandProbe>()),
            "An invalid selection modified an already frozen candidate context.");
    SchedulerSystemHost host("Registered.Commands", ModuleHandle{});
    auto update = host.BeginUpdate();
    auto first = update.Bind<RegisteredCommandProbe>(
        CommandSpec{.Name = "First instance"});
    auto second = update.Bind<RegisteredCommandProbe>(
        CommandSpec{.Name = "Second instance"});
    auto invalid = update.BindRegistered<RegisteredCommandProbe>(
        RegisteredCommandType{1, "test.scheduler.invalid", 7, false},
        CommandSpec{.Name = "Invalid registration"});
    Require(!invalid && invalid.GetError().Code() ==
                "system_host.command_registration_invalid",
            "A forged Command registration entered the Host plan.");
    Require(first && second && update.Commit(),
            "A registered Command type could not be bound twice.");
    HostBuildContext context;
    auto package = host.BuildCAbiPackage(context);
    Require(package && package.Value().Nodes.size() == 2,
            "A registered Command type did not enter the package.");
    for (const auto& node : package.Value().Nodes) {
        Require(node.Registration.StableId ==
                    MakeTypeId("test.scheduler.registered_probe") &&
                    node.Registration.StableKey ==
                        "test.scheduler.registered_probe" &&
                    node.Registration.HistoryNumber == 7 &&
                    !node.Registration.Required,
                "Command registration was not retained at package build.");
    }
    CommandPackageBuilder<SchedulerCommand> transformed(host.Id(), host.Revision());
    auto converted = transformed.TransformFrom(
        package.Value(), [](const SchedulerCommand& command) {
            return Result<SchedulerCommand>::Success(command);
        });
    Require(static_cast<bool>(converted),
            "A registered Command package could not be transformed.");
    auto convertedPackage = std::move(transformed).Finish();
    Require(convertedPackage.Nodes.size() == 2 &&
                convertedPackage.Nodes[0].Registration.StableId ==
                    MakeTypeId("test.scheduler.registered_probe") &&
                convertedPackage.Nodes[1].Registration.HistoryNumber == 7,
            "Command registration was lost during package translation.");
    auto none = convertedPackage;
    Require(none.AdmitOptionalCommands({}) && none.Nodes.empty(),
            "An unselected optional Command entered the graph.");
    auto both = convertedPackage;
    Require(both.AdmitOptionalCommands(
                {MakeTypeId("test.scheduler.registered_probe")}) &&
                both.Nodes.size() == 2,
            "One selected type did not admit both Command instances.");
    auto missing = convertedPackage;
    Require(!missing.AdmitOptionalCommands({MakeTypeId("test.command.unknown")}) &&
                missing.Nodes.size() == 2,
            "An unknown selection changed the candidate graph.");
    auto dependent = convertedPackage;
    dependent.Nodes[0].Registration = {};
    dependent.Edges.push_back({dependent.Nodes[1].Id,
                               dependent.Nodes[0].Id});
    auto rejected = dependent.AdmitOptionalCommands({});
    Require(!rejected && rejected.GetError().Code() ==
                "world.command_dependency_excluded" &&
                dependent.Nodes.size() == 2 && dependent.Edges.size() == 1,
            "A retained Command lost its excluded dependency.");
    auto removable = convertedPackage;
    removable.Nodes[0].Registration = {};
    removable.Edges.push_back({removable.Nodes[0].Id,
                               removable.Nodes[1].Id});
    removable.Exports.push_back({host.Id(), MakeTypeId("test.optional.port"),
        "Optional", {{removable.Nodes[1].Id}, {removable.Nodes[1].Id}}});
    Require(removable.AdmitOptionalCommands({}) &&
                removable.Nodes.size() == 1 && removable.Edges.empty() &&
                removable.Exports.empty(),
            "An excluded optional branch retained graph edges or exports.");
    auto triggered = convertedPackage;
    triggered.Nodes[0].Registration = {};
    triggered.Triggers.push_back({host.Id(), MakeTypeId("test.optional.trigger"),
        triggered.Nodes[0].Id, {host.Id(), MakeTypeId("test.optional.point")},
        {{triggered.Nodes[1].Id, TriggerTargetPolicy::RequireSuccess}}, 1});
    Require(!triggered.AdmitOptionalCommands({}) &&
                triggered.Nodes.size() == 2,
            "A retained Trigger accepted an excluded target.");
    auto orphanedTarget = convertedPackage;
    orphanedTarget.Nodes[1].Registration = {};
    orphanedTarget.Triggers.push_back({host.Id(), MakeTypeId("test.optional.trigger"),
        orphanedTarget.Nodes[0].Id, {host.Id(), MakeTypeId("test.optional.point")},
        {{orphanedTarget.Nodes[1].Id, TriggerTargetPolicy::RequireSuccess}}, 1});
    Require(!orphanedTarget.AdmitOptionalCommands({}) &&
                orphanedTarget.Nodes.size() == 2,
            "An excluded Trigger producer left a retained target without activation.");
    abi::CAbiCppSystemHostBridge bridge;
    TyeObjectPlanSourceV1 source{};
    TyeAbiModuleError error{};
    Require(bridge.Export(host, source, &error) != 0,
            "A registered Host could not export a C ABI Plan source.");
    TyePlanViewV1 view{};
    Require(source.Snapshot(source.Header.Context, 1, TYE_PLAN_VIEW_HASH,
                &view, sizeof(view), &error) != 0,
            "A registered Host could not snapshot its C ABI Plan.");
    TyePlanCommandRegistryViewV1 registry{};
    const auto registered = source.Snapshot(source.Header.Context,
        TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION,
        TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH,
        reinterpret_cast<TyePlanViewV1*>(&registry), sizeof(registry),
        &error);
    Require(registered != 0 && registry.Count == 2 && registry.Entries != nullptr,
            "C ABI Plan omitted the registered Command view.");
    for (std::uint32_t index = 0; index < registry.Count; ++index) {
        const auto& entry = registry.Entries[index];
        Require(entry.Identity.Host == view.Commands[index].Identity.Host &&
                    entry.Identity.Slot == view.Commands[index].Identity.Slot &&
                    entry.Identity.Generation ==
                        view.Commands[index].Identity.Generation &&
                    std::string_view(entry.StableKey.Data, entry.StableKey.Size) ==
                        "test.scheduler.registered_probe" &&
                    entry.HistoryNumber == 7 &&
                    entry.Flags == TYE_PLAN_COMMAND_REGISTRATION_OPTIONAL,
                "C ABI Command registration does not match its Plan command.");
    }
    source.ReleaseSnapshot(source.Header.Context, &view);
}

struct SystemHostCommitInterleave final {
    std::atomic<std::size_t> BeforeLockCalls{0};
    std::atomic<std::size_t> ValidatedCalls{0};
    std::latch FirstValidated{1};
    std::latch SecondEntered{1};
    std::latch ReleaseFirst{1};
};

SystemHostCommitInterleave* ActiveSystemHostCommitInterleave = nullptr;

struct HostPortMutexInterleave final {
    std::atomic<bool> MutationEntered{false};
    std::atomic<bool> ReleaseMutation{false};
    std::atomic<bool> SealAttempted{false};
};

std::atomic<HostPortMutexInterleave*> ActiveHostPortMutexInterleave{nullptr};

void PauseHostPortMutationWithLock() noexcept {
    auto* interleave = ActiveHostPortMutexInterleave.load(
        std::memory_order_acquire);
    if (interleave == nullptr) return;
    interleave->MutationEntered.store(true, std::memory_order_release);
    while (!interleave->ReleaseMutation.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void ObserveHostPortSealAttempt() noexcept {
    auto* interleave = ActiveHostPortMutexInterleave.load(
        std::memory_order_acquire);
    if (interleave != nullptr) {
        interleave->SealAttempted.store(true, std::memory_order_release);
    }
}

struct SystemHostClearInterleave final {
    std::latch ParentCaptured{1};
    std::latch Release{1};
};

SystemHostClearInterleave* ActiveSystemHostClearInterleave = nullptr;

struct BoundarySideEffectProbe final {
    bool Inside = false;
    bool BuildInside = false;
    bool EventInside = false;
    std::size_t Builds = 0;
};

BoundarySideEffectProbe* ActiveBoundarySideEffectProbe = nullptr;

struct IndependentPublicationInterleave final {
    std::atomic<bool> Preparing{false};
    std::atomic<bool> Release{false};
};

IndependentPublicationInterleave* ActiveIndependentPublicationInterleave =
    nullptr;

struct ResourceLayoutClaimInterleave final {
    std::atomic<bool> Reached{false};
    std::atomic<bool> Release{false};
};

ResourceLayoutClaimInterleave* ActiveResourceLayoutClaimInterleave = nullptr;

struct GraphBudgetAdmissionInterleave final {
    std::atomic<bool> Reached{false};
    std::atomic<bool> Release{false};
};

GraphBudgetAdmissionInterleave* ActiveGraphBudgetAdmissionInterleave = nullptr;

bool PauseGraphBudgetAdmission(BudgetSubsystem subsystem) noexcept {
    auto* interleave = ActiveGraphBudgetAdmissionInterleave;
    if (interleave == nullptr || subsystem != BudgetSubsystem::Graph) {
        return true;
    }
    interleave->Reached.store(true, std::memory_order_release);
    while (!interleave->Release.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    return true;
}

class ScopedGraphBudgetAdmissionInterleave final {
public:
    ScopedGraphBudgetAdmissionInterleave() {
        ActiveGraphBudgetAdmissionInterleave = &_interleave;
        budget_ledger_test::SetAdmissionHook(&PauseGraphBudgetAdmission);
    }

    ~ScopedGraphBudgetAdmissionInterleave() {
        Disable();
        Release();
    }

    [[nodiscard]] bool WaitFor(std::chrono::seconds timeout) const {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!_interleave.Reached.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return _interleave.Reached.load(std::memory_order_acquire);
    }

    void Disable() noexcept {
        budget_ledger_test::SetAdmissionHook(nullptr);
        ActiveGraphBudgetAdmissionInterleave = nullptr;
    }

    void Release() noexcept {
        _interleave.Release.store(true, std::memory_order_release);
    }

private:
    GraphBudgetAdmissionInterleave _interleave;
};

void PauseBeforeResourceLayoutClaim() noexcept {
    auto* interleave = ActiveResourceLayoutClaimInterleave;
    if (interleave == nullptr) return;
    interleave->Reached.store(true, std::memory_order_release);
    while (!interleave->Release.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

class ScopedResourceLayoutClaimInterleave final {
public:
    ScopedResourceLayoutClaimInterleave() {
        ActiveResourceLayoutClaimInterleave = &_interleave;
        scheduler_test::SetResourceLayoutClaimHook(
            &PauseBeforeResourceLayoutClaim);
    }

    ~ScopedResourceLayoutClaimInterleave() {
        Release();
        scheduler_test::SetResourceLayoutClaimHook(nullptr);
        ActiveResourceLayoutClaimInterleave = nullptr;
    }

    [[nodiscard]] bool WaitFor(std::chrono::seconds timeout) const {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!_interleave.Reached.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return _interleave.Reached.load(std::memory_order_acquire);
    }

    void Release() noexcept {
        _interleave.Release.store(true, std::memory_order_release);
    }

private:
    ResourceLayoutClaimInterleave _interleave;
};

class ScopedResourceLayoutsClaimedInterleave final {
public:
    ScopedResourceLayoutsClaimedInterleave() {
        ActiveResourceLayoutClaimInterleave = &_interleave;
        scheduler_test::SetResourceLayoutsClaimedHook(
            &PauseBeforeResourceLayoutClaim);
    }

    ~ScopedResourceLayoutsClaimedInterleave() {
        Release();
        scheduler_test::SetResourceLayoutsClaimedHook(nullptr);
        ActiveResourceLayoutClaimInterleave = nullptr;
    }

    [[nodiscard]] bool WaitFor(std::chrono::seconds timeout) const {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!_interleave.Reached.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return _interleave.Reached.load(std::memory_order_acquire);
    }

    void Release() noexcept {
        _interleave.Release.store(true, std::memory_order_release);
    }

private:
    ResourceLayoutClaimInterleave _interleave;
};

void PauseIndependentPublicationPreparation() noexcept {
    auto* interleave = ActiveIndependentPublicationInterleave;
    if (interleave == nullptr) return;
    interleave->Preparing.store(true, std::memory_order_release);
    while (!interleave->Release.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void ObserveBoundaryPhase(
    scheduler_test::BoundaryPhase phase) noexcept {
    auto* probe = ActiveBoundarySideEffectProbe;
    if (probe == nullptr) return;
    if (phase == scheduler_test::BoundaryPhase::Enter) {
        probe->Inside = true;
    } else if (phase == scheduler_test::BoundaryPhase::Exit) {
        probe->Inside = false;
    } else {
        ++probe->Builds;
        if (probe->Inside) probe->BuildInside = true;
    }
}

void ObserveEventEmit() noexcept {
    auto* probe = ActiveBoundarySideEffectProbe;
    if (probe != nullptr && probe->Inside) {
        probe->EventInside = true;
    }
}

bool RejectDiagnosticStorage() noexcept {
    return true;
}

class ScopedBoundarySideEffectProbe final {
public:
    ScopedBoundarySideEffectProbe() {
        ActiveBoundarySideEffectProbe = &_probe;
        scheduler_test::SetBoundaryPhaseHook(&ObserveBoundaryPhase);
        event_log_test::SetEmitHook(&ObserveEventEmit);
    }

    ~ScopedBoundarySideEffectProbe() {
        event_log_test::SetEmitHook(nullptr);
        scheduler_test::SetBoundaryPhaseHook(nullptr);
        ActiveBoundarySideEffectProbe = nullptr;
    }

    [[nodiscard]] const BoundarySideEffectProbe& Get() const noexcept {
        return _probe;
    }

private:
    BoundarySideEffectProbe _probe;
};

void InterleaveSystemHostCommits(
    system_host_test::CommitPhase phase) noexcept {
    auto* interleave = ActiveSystemHostCommitInterleave;
    if (interleave == nullptr) return;
    if (phase == system_host_test::CommitPhase::BeforeLock) {
        if (interleave->BeforeLockCalls.fetch_add(
                1, std::memory_order_acq_rel) == 1) {
            interleave->SecondEntered.count_down();
        }
        return;
    }
    if (phase != system_host_test::CommitPhase::Validated) {
        return;
    }
    if (interleave->ValidatedCalls.fetch_add(
            1, std::memory_order_acq_rel) == 0) {
        interleave->FirstValidated.count_down();
        interleave->ReleaseFirst.wait();
    }
}

void InterleaveSystemHostClear(
    system_host_test::CommitPhase phase) noexcept {
    auto* interleave = ActiveSystemHostClearInterleave;
    if (interleave == nullptr ||
        phase != system_host_test::CommitPhase::PreparedParentCaptured) {
        return;
    }
    interleave->ParentCaptured.count_down();
    interleave->Release.wait();
}

class ScopedSystemHostCommitInterleave final {
public:
    ScopedSystemHostCommitInterleave() {
        ActiveSystemHostCommitInterleave = &_interleave;
        system_host_test::SetCommitHook(&InterleaveSystemHostCommits);
    }

    ~ScopedSystemHostCommitInterleave() {
        Release();
        system_host_test::SetCommitHook(nullptr);
        ActiveSystemHostCommitInterleave = nullptr;
    }

    ScopedSystemHostCommitInterleave(
        const ScopedSystemHostCommitInterleave&) = delete;
    ScopedSystemHostCommitInterleave& operator=(
        const ScopedSystemHostCommitInterleave&) = delete;

    void WaitUntilFirstValidated() { _interleave.FirstValidated.wait(); }
    void WaitUntilSecondEntered() { _interleave.SecondEntered.wait(); }
    void Release() {
        if (_released) return;
        _interleave.ReleaseFirst.count_down();
        _released = true;
    }

private:
    SystemHostCommitInterleave _interleave;
    bool _released = false;
};

struct Runtime final {
    std::unique_ptr<EventLog> EventStorage = std::make_unique<EventLog>();
    EventLog& Events = *EventStorage;
    ResourceManager Resources{Events};
    WorldManager Worlds{Events};
    ModuleManager Modules{Events};
    Executor Execution;
    Scheduler Scheduling{Execution, Events};

    [[nodiscard]] abi::ResourceHostApi ResourceApi() noexcept {
        return abi::ResourceHostApi{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ResourceHostApi)),
            .Context = this,
            .Allocate = [](void*, TypeId, abi::ResourceIdentity*,
                           abi::ModuleError*) noexcept { return 0u; },
            .Release = [](void*, TypeId, abi::ResourceIdentity,
                          abi::ModuleError*) noexcept { return 0u; },
            .RetainForReload = [](void*, TypeId, abi::ResourceIdentity,
                                  abi::ModuleError*) noexcept { return 0u; },
            .IsActive = [](void*, TypeId,
                           abi::ResourceIdentity) noexcept { return 0u; },
            .PrepareBinding = [](void*, TypeId, abi::ResourceIdentity,
                                 std::uint64_t,
                                 abi::ModuleError*) noexcept { return 0u; },
            .CommitBinding = [](void*, TypeId, abi::ResourceIdentity,
                                abi::ModuleError*) noexcept { return 0u; },
            .RollbackBinding = [](void*, TypeId, abi::ResourceIdentity,
                                  abi::ModuleError*) noexcept { return 0u; },
            .GetRevision = [](void*, TypeId, abi::ResourceIdentity,
                              std::uint64_t*,
                              abi::ModuleError*) noexcept { return 0u; },
            .ReadBinding = [](void*, TypeId, abi::ResourceIdentity,
                              abi::ResourceBindingView*,
                              abi::ModuleError*) noexcept { return 0u; },
            .Leases = Resources.PayloadLeaseHostApi(),
        };
    }

    Runtime() {
        auto root = Scheduling.RegisterRootSystemHost(
            Worlds.GetStaticSystemHost());
        auto scopes = Scheduling.RegisterScopeProvider(
            Worlds.ScopeProvider());
        auto topology = Worlds.BindSchedulerTopology(
            Scheduling.TopologyCallbacks());
        auto boundary = Scheduling.SetEpochBoundaryHandler(
            SchedulerEpochBoundaryHandler{
                this,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            });
        if (!root || !scopes || !topology || !boundary) {
            throw std::runtime_error(
                "Could not connect the test runtime to Scheduler.");
        }
        auto capabilityContext =
            Worlds.GetStaticSystemHost().ProvideContext(
                Modules.Capabilities());
        if (!capabilityContext) {
            throw std::runtime_error(
                "Could not provide the module capability context.");
        }
        auto update = Scheduling.GetSystemHost().BeginUpdate();
        if (!update.DeclareCheckPoint(InputPointSpec) ||
            !update.DeclareCheckPoint(UpdatePointSpec) ||
            !update.Commit()) {
            throw std::runtime_error("Could not declare test CheckPoints.");
        }
    }

    ~Runtime() {
        Worlds.UnbindSchedulerTopology(&Scheduling);
        static_cast<void>(Scheduling.ClearEpochBoundaryHandler(this));
        static_cast<void>(Scheduling.UnregisterRootSystemHost(
            Worlds.GetStaticSystemHost()));
    }
};

void TestWorldCommandTypeSelection() {
    Runtime runtime;
    int unselectedBinds = 0, selectedBinds = 0;
    const auto firstWorld = runtime.Worlds.CreateWorld(
        "Unselected", ValidationMode::Safe);
    const auto secondWorld = runtime.Worlds.CreateWorld(
        "Selected", ValidationMode::Safe, WorldModuleMode::Manual, {},
        {MakeTypeId("test.scheduler.registered_probe")});
    Require(firstWorld && secondWorld,
            "Could not create isolated World command selections.");
    for (const auto world : {firstWorld.Value(), secondWorld.Value()}) {
        auto* root = runtime.Worlds.GetWorldSystemHost(world);
        Require(root != nullptr, "A selected World has no command root.");
        auto update = root->BeginUpdate();
        Require(update.Bind<RegisteredCommandProbe>(
                    CommandSpec{.Name = "Shared type"},
                    world == firstWorld.Value()
                        ? &unselectedBinds : &selectedBinds) &&
                    update.Commit(),
                "Could not bind the registered Command in both Worlds.");
    }
    auto unselected = runtime.Worlds.BuildWorldPlanUnit(firstWorld.Value());
    auto selected = runtime.Worlds.BuildWorldPlanUnit(secondWorld.Value());
    Require(unselected && selected && unselected.Value()->Commands().Nodes.empty() &&
                selected.Value()->Commands().Nodes.size() == 1 &&
                unselectedBinds == 0 && selectedBinds == 1,
            "A Command type selection leaked between Worlds or bound an unselected Command.");
}

Result<void> DestroyWorldCandidateForTest(
    WorldManager& worlds,
    WorldHandle world) {
    auto candidate = worlds.PrepareDestroy(world);
    if (!candidate) {
        return Result<void>::Failure(candidate.GetError());
    }
    auto plan = worlds.BuildCandidatePlan(candidate.Value());
    if (!plan) {
        worlds.Cancel(candidate.Value());
        return Result<void>::Failure(plan.GetError());
    }
    auto committed = worlds.Commit(candidate.Value());
    if (!committed) {
        return Result<void>::Failure(committed.GetError());
    }
    worlds.Retire(candidate.Value());
    return Result<void>::Success();
}

Result<SchedulerRunReport> PublishWorldDestroyForTest(
    Runtime& runtime,
    WorldHandle world) {
    struct Publication final {
        WorldManager* Worlds = nullptr;
        WorldChangeCandidate Candidate;
    };

    auto candidate = runtime.Worlds.PrepareDestroy(world);
    if (!candidate) {
        return Result<SchedulerRunReport>::Failure(candidate.GetError());
    }
    auto plan = runtime.Worlds.BuildCandidatePlan(candidate.Value());
    if (!plan) {
        runtime.Worlds.Cancel(candidate.Value());
        return Result<SchedulerRunReport>::Failure(plan.GetError());
    }
    auto ticket = runtime.Scheduling.SubmitPlan(plan.Value());
    if (!ticket) {
        runtime.Worlds.Cancel(candidate.Value());
        return Result<SchedulerRunReport>::Failure(ticket.GetError());
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto status = runtime.Scheduling.QueryBuild(ticket.Value());
    while (status.State == ExecutionBuildState::Pending &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
        status = runtime.Scheduling.QueryBuild(ticket.Value());
    }
    if (status.State != ExecutionBuildState::Ready) {
        runtime.Scheduling.CancelBuild(ticket.Value());
        runtime.Worlds.Cancel(candidate.Value());
        return Result<SchedulerRunReport>::Failure(
            status.Failure.has_value()
                ? status.Failure->Code()
                : "test.world_destroy_build_not_ready",
            status.Failure.has_value()
                ? status.Failure->Message()
                : "The World destroy plan did not become Ready.");
    }

    auto publication = std::make_shared<Publication>();
    publication->Worlds = &runtime.Worlds;
    publication->Candidate = std::move(candidate).Value();
    auto queued = runtime.Scheduling.QueuePublication(
        ticket.Value(),
        ExecutionPublicationHooks{
            publication.get(),
            [](void* context) noexcept {
                auto& state = *static_cast<Publication*>(context);
                state.Worlds->Commit(state.Candidate);
            },
            [](void*) noexcept {},
            [](void* context) noexcept {
                auto& state = *static_cast<Publication*>(context);
                state.Worlds->Cancel(state.Candidate);
            },
            publication,
            [](void*) noexcept { return true; },
        });
    if (!queued) {
        runtime.Worlds.Cancel(publication->Candidate);
        return Result<SchedulerRunReport>::Failure(queued.GetError());
    }
    auto run = runtime.Scheduling.Run(1);
    runtime.Scheduling.DrainRetiredPublications();
    if (!run) {
        runtime.Worlds.Cancel(publication->Candidate);
        return run;
    }
    runtime.Worlds.Retire(publication->Candidate);
    return run;
}

struct TestCapabilityApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("test.module.capability");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0x91f4c2a65d87e301ull;

    std::uint32_t StructSize = sizeof(TestCapabilityApi);
    const int* Value = nullptr;
};

struct WrongCapabilityApi final {
    static constexpr TypeId TyeCapabilityId =
        TestCapabilityApi::TyeCapabilityId;
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0x1111111111111111ull;
};

struct TestControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("test.typed_control.counter");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash =
        0x5ed98ca712f4b031ull;

    int (*Read)(const void*) noexcept = nullptr;
    void (*Write)(void*, int) noexcept = nullptr;
};

struct WrongTestControlApi final {
    static constexpr TypeId TyeControlType = TestControlApi::TyeControlType;
    static constexpr std::uint32_t TyeInterfaceVersion = 2;
    static constexpr std::uint64_t TyeContractHash =
        TestControlApi::TyeContractHash;

    int (*Read)(const void*) noexcept = nullptr;
    void (*Write)(void*, int) noexcept = nullptr;
};

struct TypedCounterControl final {
    int Value = 0;
};

constexpr TestControlApi TestControlInterface{
    .Read = [](const void* instance) noexcept {
        return static_cast<const TypedCounterControl*>(instance)->Value;
    },
    .Write = [](void* instance, int value) noexcept {
        static_cast<TypedCounterControl*>(instance)->Value = value;
    },
};

ControlDescriptorSnapshot MakeTypedCounterDescriptor(
    abi::ObjectScope scope,
    std::uint8_t allowedAccess =
        abi::ControlAccessRead | abi::ControlAccessWrite) {
    constexpr abi::StringView name{
        "TypedCounterControl", sizeof("TypedCounterControl") - 1};
    const auto value = abi::MakeTypedControlDescriptor<TypedCounterControl>(
        TestControlApi::TyeControlType,
        name,
        scope,
        allowedAccess,
        TestControlApi::TyeInterfaceVersion,
        sizeof(TestControlApi),
        TestControlApi::TyeContractHash,
        &TestControlInterface);
    return ControlDescriptorSnapshot{
        .Type = value.Type,
        .Name = "TypedCounterControl",
        .Construction = value.Construction,
        .Size = value.Size,
        .Alignment = value.Alignment,
        .ContractHash = value.ContractHash,
        .Construct = value.Construct,
        .ConstructWithHost = value.ConstructWithHost,
        .Destroy = value.Destroy,
        .BindControl = value.BindControl,
        .GetSystemHost = value.GetSystemHost,
        .PrepareQuiesce = value.PrepareQuiesce,
        .CommitQuiesce = value.CommitQuiesce,
        .AbortQuiesce = value.AbortQuiesce,
        .CaptureState = value.CaptureState,
        .RestoreState = value.RestoreState,
        .Scope = value.Scope,
        .AllowedAccess = value.AllowedAccess,
        .InterfaceVersion = value.InterfaceVersion,
        .InterfaceSize = value.InterfaceSize,
        .Interface = value.Interface,
    };
}

template <TypedControlApi Api = TestControlApi>
struct TypedControlCommand final {
    unsigned BindCalls = 0;
    ControlBinding<Api> Binding;
    int* Output = nullptr;
    ModuleGenerationOwner* Owner = nullptr;
    bool Write = false;
    bool Static = false;
    std::atomic<bool>* Pause = nullptr;
    std::atomic<bool>* Running = nullptr;
    std::atomic<bool>* ReleaseRun = nullptr;
    std::optional<ControlLease<Api>>* RetainedLease = nullptr;

    TypedControlCommand(
        int* output,
        ModuleGenerationOwner* owner,
        bool write,
        bool staticScope,
        std::atomic<bool>* pause = nullptr,
        std::atomic<bool>* running = nullptr,
        std::atomic<bool>* releaseRun = nullptr,
        std::optional<ControlLease<Api>>* retainedLease = nullptr) noexcept
        : Output(output),
          Owner(owner),
          Write(write),
          Static(staticScope),
          Pause(pause),
          Running(running),
          ReleaseRun(releaseRun),
          RetainedLease(retainedLease) {}

    Result<void> Bind(CommandBindContext& context) {
        ++BindCalls;
        Result<ControlBinding<Api>> binding = [&]() {
            if (Static) {
                auto& world = context.Get<WorldContext>();
                return Write ? context.Write(world.GetStatic<Api>())
                             : context.Read(world.GetStatic<Api>());
            }
            auto& world = context.Get<WorldContext>();
            return Write ? context.Write(world.Get<Api>())
                         : context.Read(world.Get<Api>());
        }();
        if (!binding) {
            return Result<void>::Failure(binding.GetError());
        }
        Binding = std::move(binding).Value();
        if (Owner != nullptr) *Owner = Binding.Owner();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) {
        auto lease = Write ? context.Write(Binding) : context.Read(Binding);
        if (!lease) {
            return CommandResult::Failure(
                Severity::RecoverableError, lease.GetError());
        }
        auto borrowed = std::move(lease).Value();
        if (Pause != nullptr && Running != nullptr && ReleaseRun != nullptr &&
            Pause->load(std::memory_order_acquire)) {
            Running->store(true, std::memory_order_release);
            while (!ReleaseRun->load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
        }
        if (Write) {
            borrowed.Api().Write(borrowed.Instance(), 91);
        }
        *Output = borrowed.Api().Read(borrowed.Instance());
        if (RetainedLease != nullptr) {
            RetainedLease->emplace(std::move(borrowed));
            return CommandResult::Success();
        }
        const auto released = borrowed.Release();
        const auto duplicate = borrowed.Release();
        if (!released || duplicate) {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.control_release_contract_failed",
                "Typed Control lease release was not exactly once.");
        }
        return CommandResult::Success();
    }
};

template <TypedControlApi Api = TestControlApi>
class TypedControlConsumerSystem final : public ISystemHostProvider {
public:
    static inline TypedControlConsumerSystem* LastCreated = nullptr;
    static constexpr const char* TyeStableTypeName =
        "test.typed_control.consumer_system";

    TypedControlConsumerSystem(
        ModuleGenerationOwner owner,
        EventLog&,
        int* output,
        ModuleGenerationOwner* provider,
        bool write = false,
        bool staticScope = false,
        std::atomic<bool>* pause = nullptr,
        std::atomic<bool>* running = nullptr,
        std::atomic<bool>* releaseRun = nullptr,
        std::optional<ControlLease<Api>>* retainedLease = nullptr)
        : _host("TypedControlConsumer", owner) {
        auto update = _host.BeginUpdate();
        auto command = update.template Bind<TypedControlCommand<Api>>(
            CommandSpec{.Name = "TypedControlConsumer.Run"},
            output,
            provider,
            write,
            staticScope,
            pause,
            running,
            releaseRun,
            retainedLease);
        if (!command || !update.Commit()) {
            throw std::runtime_error(
                "Could not publish the typed Control consumer Command.");
        }
        LastCreated = this;
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

private:
    WorldCommandSystemHost _host;
};

struct CapabilityGenerationResolverProbe final {
    ModuleGenerationOwner GenerationOne;
    ModuleGenerationOwner GenerationTwo;
    TestCapabilityApi* First = nullptr;
    TestCapabilityApi* Second = nullptr;
    std::shared_ptr<const void> FirstLifetime = std::make_shared<int>(1);
    std::shared_ptr<const void> SecondLifetime = std::make_shared<int>(2);
    std::shared_ptr<const void> ResolverLifetime = std::make_shared<int>(3);
    std::atomic<std::size_t> PreferredAcquires{0};
    std::atomic<std::size_t> ExactAcquires{0};
    CapabilityContext Context;

    CapabilityGenerationResolverProbe(
        ModuleGenerationOwner generationOne,
        ModuleGenerationOwner generationTwo,
        TestCapabilityApi& first,
        TestCapabilityApi& second)
        : GenerationOne(generationOne),
          GenerationTwo(generationTwo),
          First(&first),
          Second(&second),
          Context(CapabilityResolver{
              this,
              [](void* context, const CapabilityRequirement& requirement) {
                  auto& probe =
                      *static_cast<CapabilityGenerationResolverProbe*>(context);
                  probe.PreferredAcquires.fetch_add(
                      1, std::memory_order_relaxed);
                  return probe.Resolve(requirement, {});
              },
              ResolverLifetime,
              [](void* context,
                 const CapabilityRequirement& requirement,
                 ModuleGenerationOwner owner) {
                  auto& probe =
                      *static_cast<CapabilityGenerationResolverProbe*>(context);
                  probe.ExactAcquires.fetch_add(
                      1, std::memory_order_relaxed);
                  return probe.Resolve(requirement, owner);
              }}) {}

    Result<CapabilityLeaseData> Resolve(
        const CapabilityRequirement& requirement,
        ModuleGenerationOwner owner) const {
        if (requirement.Capability != TestCapabilityApi::TyeCapabilityId) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_not_provided_by_generation",
                "The probe generation does not provide this Capability.");
        }
        if (requirement.MinimumVersion > TestCapabilityApi::TyeCapabilityVersion ||
            requirement.InterfaceSize > sizeof(TestCapabilityApi) ||
            requirement.ContractHash !=
                TestCapabilityApi::TyeCapabilityContractHash) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_contract_mismatch",
                "The probe Capability contract does not match.");
        }
        if (!owner.IsValid()) owner = GenerationTwo;
        const auto first = owner == GenerationOne;
        if (!first && owner != GenerationTwo) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_not_provided_by_generation",
                "The probe generation does not provide this Capability.");
        }
        return Result<CapabilityLeaseData>::Success(CapabilityLeaseData{
            first ? FirstLifetime : SecondLifetime,
            first ? static_cast<const void*>(First)
                  : static_cast<const void*>(Second),
            owner,
            TestCapabilityApi::TyeCapabilityVersion,
            static_cast<std::uint32_t>(sizeof(TestCapabilityApi)),
            TestCapabilityApi::TyeCapabilityContractHash,
            MakeCapabilityContractRevision(requirement),
        });
    }
};

struct CapabilityCommand final {
    CapabilityRead<TestCapabilityApi> Capability;
    int* Output = nullptr;
    ModuleGenerationOwner* BoundOwner = nullptr;
    std::uint64_t* BoundRevision = nullptr;
    std::latch* RunEntered = nullptr;
    std::latch* RunRelease = nullptr;

    explicit CapabilityCommand(
        int* output,
        ModuleGenerationOwner* boundOwner = nullptr,
        std::uint64_t* boundRevision = nullptr,
        std::latch* runEntered = nullptr,
        std::latch* runRelease = nullptr)
        : Output(output),
          BoundOwner(boundOwner),
          BoundRevision(boundRevision),
          RunEntered(runEntered),
          RunRelease(runRelease) {}

    Result<void> Bind(CommandBindContext& context) {
        auto capability = context.RequireCapability<TestCapabilityApi>();
        if (!capability) {
            return Result<void>::Failure(capability.GetError());
        }
        Capability = std::move(capability).Value();
        if (BoundOwner != nullptr) {
            *BoundOwner = Capability.ProviderOwner();
        }
        if (BoundRevision != nullptr) {
            *BoundRevision = Capability.ContractRevision();
        }
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) {
        if (RunEntered != nullptr) RunEntered->count_down();
        if (RunRelease != nullptr) RunRelease->wait();
        auto capability = context.Read(Capability);
        if (!capability) {
            return CommandResult::Failure(
                Severity::RecoverableError, capability.GetError());
        }
        *Output = *capability.Value()->Value;
        return CommandResult::Success();
    }
};

struct LayoutProofResource final {
    static constexpr const char* TyeStableTypeName =
        "test.scheduler.layout_proof_resource";
};

struct LayoutProofCommand final {
    ResourceManager* Resources = nullptr;
    Handle<LayoutProofResource> Resource;
    ResourceRead<LayoutProofResource> Access;

    LayoutProofCommand(
        ResourceManager* resources,
        Handle<LayoutProofResource> resource) noexcept
        : Resources(resources), Resource(resource) {}

    Result<void> Bind(CommandBindContext& context) {
        if (Resources == nullptr) {
            return Result<void>::Failure(
                "test.resource_manager_missing",
                "The layout proof fixture requires ResourceManager.");
        }
        auto access = context.Read<LayoutProofResource>(*Resources, Resource);
        if (!access) {
            return Result<void>::Failure(access.GetError());
        }
        Access = std::move(access).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext&) {
        return CommandResult::Success();
    }
};

struct CountingCommand final {
    std::atomic<std::size_t>* Binds = nullptr;
    std::atomic<std::size_t>* Runs = nullptr;

    void Bind(CommandBindContext&) {
        Binds->fetch_add(1, std::memory_order_relaxed);
    }

    CommandResult Run(CommandRunContext&) {
        Runs->fetch_add(1, std::memory_order_relaxed);
        return CommandResult::Success();
    }
};

struct MutatingScopeBindCommand final {
    ISystemHost* Parent;
    SchedulerScopeId Next;
    std::atomic<std::size_t>* Binds;
    void Bind(CommandBindContext&) { ++*Binds; Require(static_cast<bool>(Parent->SetPrimaryScope(Next)), "Could not mutate fixture scope during Bind."); }
    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};

struct CacheLifetimeCommand final {
    std::shared_ptr<int> Lifetime;

    explicit CacheLifetimeCommand(std::shared_ptr<int> lifetime)
        : Lifetime(std::move(lifetime)) {}

    void Bind(CommandBindContext&) {}

    CommandResult Run(CommandRunContext&) {
        return CommandResult::Success();
    }
};

struct CodeLifetimeDestructionProbe final {
    std::weak_ptr<const void> Lifetime;
    std::atomic<std::size_t> Destructions{0};
    std::atomic<bool> LifetimeAliveAtDestruction{false};
};

struct CodeLifetimeOrderCommand final {
    explicit CodeLifetimeOrderCommand(
        std::shared_ptr<CodeLifetimeDestructionProbe> probe)
        : Probe(std::move(probe)) {}

    ~CodeLifetimeOrderCommand() {
        if (Probe == nullptr) return;
        Probe->LifetimeAliveAtDestruction.store(
            !Probe->Lifetime.expired(), std::memory_order_release);
        Probe->Destructions.fetch_add(1, std::memory_order_acq_rel);
    }

    void Bind(CommandBindContext&) {}

    CommandResult Run(CommandRunContext&) {
        return CommandResult::Success();
    }

    std::shared_ptr<CodeLifetimeDestructionProbe> Probe;
};

struct OrderedCommand final {
    int Value = 0;
    std::vector<int>* Order = nullptr;
    std::mutex* Mutex = nullptr;
    std::atomic<int>* Required = nullptr;
    bool SetRequired = false;

    void Bind(CommandBindContext&) {}

    CommandResult Run(CommandRunContext&) {
        if (Required != nullptr && !SetRequired &&
            Required->load(std::memory_order_acquire) == 0) {
            return CommandResult::Failure(
                Severity::CoreFatal,
                "test.check_point_barrier_missing",
                "A later CheckPoint ran before the prior CheckPoint completed.");
        }
        {
            std::scoped_lock lock(*Mutex);
            Order->push_back(Value);
        }
        if (Required != nullptr && SetRequired) {
            Required->store(1, std::memory_order_release);
        }
        return CommandResult::Success();
    }
};

struct ThreadCommand final {
    std::thread::id* Observed = nullptr;

    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext&) {
        *Observed = std::this_thread::get_id();
        return CommandResult::Success();
    }
};

struct ResultCommand final {
    Severity Level = Severity::Info;
    bool Fail = false;
    std::atomic<std::size_t>* Runs = nullptr;

    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext&) {
        Runs->fetch_add(1, std::memory_order_relaxed);
        return Fail
                   ? CommandResult::Failure(
                         Level, "test.command_failure", "Expected failure.")
                   : CommandResult::Success();
    }
};

constexpr TypeId FakeSchedulerScopeDomain =
    MakeTypeId("test.scheduler.scope");

struct FakeSchedulerScopeRuntime final {
    static constexpr std::size_t ScopeCount = 4;

    std::uint64_t Provider = 0;
    std::array<std::atomic<SchedulerScopeState>, ScopeCount> States;
    std::array<std::atomic<std::size_t>, ScopeCount> Failures;

    explicit FakeSchedulerScopeRuntime(std::uint64_t provider)
        : Provider(provider) {
        for (auto& state : States) {
            state.store(
                SchedulerScopeState::Runnable,
                std::memory_order_relaxed);
        }
        for (auto& failure : Failures) {
            failure.store(0, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] SchedulerScopeId Scope(
        std::uint64_t object) const noexcept {
        return SchedulerScopeId{
            FakeSchedulerScopeDomain,
            Provider,
            object,
        };
    }

    [[nodiscard]] SchedulerScopeProvider Registration() noexcept {
        return SchedulerScopeProvider{
            FakeSchedulerScopeDomain,
            Provider,
            this,
            [](void* context, SchedulerScopeId scope) noexcept {
                auto& runtime =
                    *static_cast<FakeSchedulerScopeRuntime*>(context);
                if (scope.Domain != FakeSchedulerScopeDomain ||
                    scope.Provider != runtime.Provider || scope.Object == 0 ||
                    scope.Object > ScopeCount) {
                    return SchedulerScopeState::Unavailable;
                }
                return runtime.States[scope.Object - 1].load(
                    std::memory_order_acquire);
            },
            [](void* context,
               SchedulerScopeId scope,
               const ScopeFailureView&) noexcept {
                auto& runtime =
                    *static_cast<FakeSchedulerScopeRuntime*>(context);
                if (scope.Domain != FakeSchedulerScopeDomain ||
                    scope.Provider != runtime.Provider || scope.Object == 0 ||
                    scope.Object > ScopeCount) {
                    return;
                }
                runtime.Failures[scope.Object - 1].fetch_add(
                    1, std::memory_order_relaxed);
                runtime.States[scope.Object - 1].store(
                    SchedulerScopeState::Suspended,
                    std::memory_order_release);
            },
            {},
        };
    }
};

struct ParallelScopeCommand final {
    std::atomic<std::size_t>* Entered = nullptr;
    std::size_t Expected = 0;

    void Bind(CommandBindContext&) {}

    CommandResult Run(CommandRunContext&) {
        Entered->fetch_add(1, std::memory_order_acq_rel);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (Entered->load(std::memory_order_acquire) < Expected) {
            if (std::chrono::steady_clock::now() >= deadline) {
                return CommandResult::Fatal(
                    "test.scope_parallelism_missing",
                    "Independent Scheduler Scopes did not execute concurrently.");
            }
            std::this_thread::yield();
        }
        return CommandResult::Success();
    }
};

struct ScopedImpactCommand final {
    CommandFailureImpact Impact = CommandFailureImpact::None;
    std::atomic<std::size_t>* Runs = nullptr;

    void Bind(CommandBindContext&) {}

    CommandResult Run(CommandRunContext&) {
        Runs->fetch_add(1, std::memory_order_relaxed);
        if (Impact == CommandFailureImpact::PrimaryScope) {
            return CommandResult::ScopeFailure(
                Severity::RecoverableError,
                "test.primary_scope_failure",
                "Expected Primary Scope failure.");
        }
        if (Impact == CommandFailureImpact::AllScopes) {
            return CommandResult::AllScopesFailure(
                Severity::RecoverableError,
                "test.all_scopes_failure",
                "Expected All Scopes failure.");
        }
        return CommandResult::Success();
    }
};

struct LocalCapability final {
    static constexpr const char* TyeStableTypeName =
        "test.context.local";
    int Value = 0;
};

struct StaticCapability final {
    static constexpr const char* TyeStableTypeName =
        "test.context.static";
    int Value = 0;
};

struct SiblingCapability final {
    static constexpr const char* TyeStableTypeName =
        "test.context.sibling";
    int Value = 0;
};

struct WorldLocalState final {
    int Value = 0;
};

struct KernelStaticState final {
    int Value = 0;
};

struct WorldObservation final {
    WorldHandle BoundWorld;
    int BoundValue = 0;
    int RunValue = 0;
    std::atomic<std::size_t> Runs{0};
};

struct WorldContextCommand final {
    WorldObservation* Observation = nullptr;
    WorldLocalState* Local = nullptr;
    KernelStaticState* Static = nullptr;

    void Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        Observation->BoundWorld = world.GetWorld();
        Observation->BoundValue = Local->Value + Static->Value;
    }

    CommandResult Run(CommandRunContext& context) {
        auto& world = context.Get<WorldContext>();
        static_cast<void>(world);
        Observation->RunValue = Local->Value + Static->Value;
        Observation->Runs.fetch_add(1, std::memory_order_relaxed);
        return CommandResult::Success();
    }
};

struct DirectStaticContextCommand final {
    void Bind(CommandBindContext& context) {
        static_cast<void>(context.Get<StaticContext>());
    }

    CommandResult Run(CommandRunContext&) {
        return CommandResult::Success();
    }
};

struct CrossWorldCommand final {
    WorldHandle Source;
    WorldHandle Target;
    WorldLocalState* SourceState = nullptr;
    WorldLocalState* TargetState = nullptr;
    bool Fail = false;
    std::atomic<std::size_t>* Runs = nullptr;
    WorldRead SourceAccess;
    WorldWrite TargetAccess;

    Result<void> Bind(CommandBindContext& context) {
        auto& statics = context.Get<StaticContext>();
        auto source = context.Read(statics.World(Source));
        auto target = context.Write(statics.World(Target));
        if (!source) {
            return Result<void>::Failure(source.GetError());
        }
        if (!target) {
            return Result<void>::Failure(target.GetError());
        }
        SourceAccess = std::move(source).Value();
        TargetAccess = std::move(target).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) {
        auto source = context.Read(SourceAccess);
        auto target = context.Write(TargetAccess);
        if (!source || !target) {
            return CommandResult::AllScopesFailure(
                Severity::RecoverableError,
                "test.cross_world_access_failed",
                "Cross-World tokens could not resolve their Worlds.");
        }
        TargetState->Value = SourceState->Value;
        Runs->fetch_add(1, std::memory_order_relaxed);
        return Fail
                   ? CommandResult::AllScopesFailure(
                         Severity::RecoverableError,
                         "test.cross_world_failure",
                         "Expected cross-World failure.")
                   : CommandResult::Success();
    }
};

class WorldAwareSystem final : public ISystemHostProvider {
public:
    WorldAwareSystem(
        ModuleGenerationOwner owner,
        EventLog& events,
        WorldObservation* observation,
        WorldLocalState* local,
        KernelStaticState* staticState)
        : _host("WorldAware", owner) {
        static_cast<void>(events);
        auto update = _host.BeginUpdate();
        auto command = update.Bind<WorldContextCommand>(
            CommandSpec{.Name = "WorldAware.Update"},
            observation,
            local,
            staticState);
        if (!command || !update.Commit()) {
            throw std::runtime_error(
                "Could not publish the World-aware command.");
        }
    }

    [[nodiscard]] ISystemHost& GetSystemHost() noexcept override {
        return _host;
    }

private:
    WorldCommandSystemHost _host;
};

class InvalidWorldSystem final : public ISystemHostProvider {
public:
    InvalidWorldSystem(ModuleGenerationOwner owner, EventLog& events)
        : _host("InvalidWorld", owner) {
        static_cast<void>(events);
    }

    [[nodiscard]] ISystemHost& GetSystemHost() noexcept override {
        return _host;
    }

private:
    SchedulerSystemHost _host;
};

struct ContextCommand final {
    int* BoundValue = nullptr;
    int* RunValue = nullptr;

    void Bind(CommandBindContext& context) {
        *BoundValue = context.Get<LocalCapability>().Value +
                      context.Get<StaticCapability>().Value;
    }

    CommandResult Run(CommandRunContext& context) {
        *RunValue = context.Get<LocalCapability>().Value +
                    context.Get<StaticCapability>().Value;
        return CommandResult::Success();
    }
};

struct SiblingAccessCommand final {
    void Bind(CommandBindContext& context) {
        static_cast<void>(context.Get<SiblingCapability>());
    }
    CommandResult Run(CommandRunContext&) {
        return CommandResult::Success();
    }
};

struct ReplacementControl final {
    int Value = 0;
};

class ReplaceableSystem final : public ISystemHostProvider {
public:
    ReplaceableSystem(
        ModuleGenerationOwner owner,
        EventLog& events,
        std::atomic<std::size_t>* runs,
        bool invalidGraph)
        : _host("Replaceable", owner) {
        static_cast<void>(events);
        auto update = _host.BeginUpdate();
        if (invalidGraph) {
            auto early = update.Bind<CountingCommand>(
                CommandSpec{
                    .Name = "Invalid.Early",
                    .Before = {UpdatePoint}},
                &_binds,
                runs);
            auto late = update.Bind<CountingCommand>(
                CommandSpec{
                    .Name = "Invalid.Late",
                    .After = {UpdatePoint}},
                &_binds,
                runs);
            if (!early || !late ||
                !update.DependsOn(early.Value(), late.Value())) {
                throw std::runtime_error(
                    "Could not construct the invalid replacement graph.");
            }
        } else {
            auto command = update.Bind<CountingCommand>(
                CommandSpec{.Name = "Replacement.Update"},
                &_binds,
                runs);
            if (!command) {
                throw std::runtime_error(
                    "Could not construct the replacement graph.");
            }
        }
        if (!update.Commit()) {
            throw std::runtime_error(
                "Could not publish ReplaceableSystem commands.");
        }
    }

    [[nodiscard]] ISystemHost& GetSystemHost() noexcept override {
        return _host;
    }

private:
    WorldCommandSystemHost _host;
    std::atomic<std::size_t> _binds{0};
};

struct PassiveRegisteredControl final {
    int Value = 0;
};

struct FailingDiagnosticControl final {
    explicit FailingDiagnosticControl(const abi::ObjectHostContext&) noexcept {}

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError* error) noexcept {
        if (!RejectQuiesce.load(std::memory_order_acquire)) return 1;
        abi::SetModuleError(
            error,
            "test.control_quiesce_failed",
            "Expected local Control quiesce failure.");
        return 0;
    }

    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

    static inline std::atomic<bool> RejectQuiesce{true};
};

struct TransactionOwnedQuiesceControl final {
    explicit TransactionOwnedQuiesceControl(
        const abi::ObjectHostContext&) noexcept {}

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept {
        PrepareCalls.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }

    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept {
        return 1;
    }

    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept {
        AbortCalls.fetch_add(1, std::memory_order_relaxed);
        return 1;
    }

    static inline std::atomic<std::size_t> PrepareCalls{0};
    static inline std::atomic<std::size_t> AbortCalls{0};
};

template <int Index>
struct StaticRemovalQuiesceProbe final {
    explicit StaticRemovalQuiesceProbe(const abi::ObjectHostContext&) noexcept {}
    ~StaticRemovalQuiesceProbe() { ++Destroys; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                abi::ModuleError*) noexcept {
        ++Prepares;
        ValidScope = ValidScope && !context.World.IsValid() && context.Owner.IsValid();
        return RejectPrepare ? 0u : 1u;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept {
        ++Commits;
        return RejectCommit ? 0u : 1u;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                              abi::ModuleError*) noexcept {
        ++Aborts;
        return 1;
    }
    static inline int Prepares = 0, Commits = 0, Aborts = 0, Destroys = 0;
    static inline bool RejectPrepare = false, RejectCommit = false, ValidScope = true;
};

struct PartialRollbackEvents final {
    static inline std::atomic<unsigned> Count{0};
    static inline std::array<int, 128> Values{};
    static inline WorldManager* Worlds = nullptr;
    static inline WorldQuiesceTransaction* Transaction = nullptr;
    static inline unsigned ReentryRefusals = 0;
    static inline bool InvalidReentry = false;
    static void Observe() noexcept {
        if (!Worlds || !Transaction) return;
        const auto result = Worlds->CommitInstanceQuiescence(*Transaction);
        if (!result && result.GetError().Code() == "world.quiescence_commit_active") ++ReentryRefusals;
        else InvalidReentry = true;
    }
    static void Add(int value) noexcept {
        const auto index = Count.fetch_add(1);
        if (index < Values.size()) Values[index] = value;
    }
};

template <int Index>
struct PartialRollbackQuiesceProbe final {
    explicit PartialRollbackQuiesceProbe(const abi::ObjectHostContext&) noexcept {}
    ~PartialRollbackQuiesceProbe() { ++Destroys; PartialRollbackEvents::Add(400 + Index); }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                abi::ModuleError*) noexcept {
        ++Prepares;
        PartialRollbackEvents::Add(100 + Index);
        PartialRollbackEvents::Observe();
        if (RejectPrepare) return 0;
        if (!FirstToken.IsValid()) FirstToken = context.Transaction;
        LastToken = context.Transaction;
        Token = context.Transaction;
        return 1;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle token,
                               abi::ModuleError* error) noexcept {
        ++Commits;
        PartialRollbackEvents::Add(300 + Index);
        PartialRollbackEvents::Observe();
        if (!Token.IsValid() || token != Token) {
            ++InvalidCommits;
            abi::SetModuleError(error, "test.commit_without_prepare", "Commit requires the object's original successful Prepare token.");
            return 0;
        }
        if (RejectCommit) return 0;
        Token = {};
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle token,
                              abi::ModuleError*) noexcept {
        ++Aborts;
        PartialRollbackEvents::Add(200 + Index);
        if (!Token.IsValid() || token != Token || RejectAbort) return 0;
        Token = {};
        return 1;
    }
    abi::QuiesceTransactionHandle Token{};
    static inline int Prepares = 0, Commits = 0, Aborts = 0, Destroys = 0, InvalidCommits = 0;
    static inline bool RejectPrepare = false, RejectCommit = false, RejectAbort = false;
    static inline abi::QuiesceTransactionHandle FirstToken{}, LastToken{};
};

static_assert(!std::is_copy_constructible_v<WorldQuiesceTransaction>);
static_assert(!std::is_copy_assignable_v<WorldQuiesceTransaction>);
static_assert(std::is_nothrow_move_constructible_v<WorldQuiesceTransaction>);
static_assert(std::is_nothrow_move_assignable_v<WorldQuiesceTransaction>);

class FailingDiagnosticSystem final : public ISystemHostProvider {
public:
    explicit FailingDiagnosticSystem(const abi::ObjectHostContext& context)
        : _host(
              "FailingDiagnosticSystem",
              ModuleGenerationOwner{
                  context.Owner, context.CodeGeneration}) {}

    [[nodiscard]] ISystemHost& GetSystemHost() noexcept override {
        return _host;
    }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError* error) noexcept {
        abi::SetModuleError(
            error,
            "test.system_quiesce_failed",
            "Expected local System quiesce failure.");
        return 0;
    }

    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

private:
    WorldCommandSystemHost _host;
};

class ControlRegisteredSystem final {
public:
    ControlRegisteredSystem(const abi::ObjectHostContext& context)
        : _host(
              "ControlRegistered.SystemHost",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        auto update = _host.BeginUpdate();
        auto command = update.template Bind<CountingCommand>(
            {.Name = "ControlRegistered.Update"},
            Binds,
            Runs);
        if (!command || !update.Commit()) {
            throw std::runtime_error(
                "Could not publish Control-registered System commands.");
        }
    }

    std::uint32_t BindControl(
        const abi::ControlBindContext& context,
        abi::ModuleError*) noexcept {
        BoundWorld = context.World;
        return context.World.IsValid() ? 1u : 0u;
    }

    ISystemHost& GetSystemHost() noexcept {
        return _host;
    }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept {
        Quiesces->fetch_add(1, std::memory_order_relaxed);
        return 1;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

    static std::atomic<std::size_t>* Binds;
    static std::atomic<std::size_t>* Runs;
    static std::atomic<std::size_t>* Quiesces;
    static WorldHandle BoundWorld;

private:
    WorldCommandSystemHost _host;
};

std::atomic<std::size_t>* ControlRegisteredSystem::Binds = nullptr;
std::atomic<std::size_t>* ControlRegisteredSystem::Runs = nullptr;
std::atomic<std::size_t>* ControlRegisteredSystem::Quiesces = nullptr;
WorldHandle ControlRegisteredSystem::BoundWorld;

class CountingHost final : public SchedulerSystemHost {
public:
    using SchedulerSystemHost::SchedulerSystemHost;

    [[nodiscard]] std::size_t TranslationCount() const noexcept {
        return _translations.load(std::memory_order_relaxed);
    }

protected:
    Result<void> TranslateLocal(
        HostBuildContext& context,
        Builder& output) const override {
        _translations.fetch_add(1, std::memory_order_relaxed);
        return SchedulerSystemHost::TranslateLocal(context, output);
    }

private:
    mutable std::atomic<std::size_t> _translations{0};
};

struct HostPortFixturePort final {
    static constexpr const char* TyeStableTypeName =
        "test.host_port.command_upload";
};

inline constexpr TypeId HostPortFixtureType =
    StableTypeIdOf<HostPortFixturePort>();
inline constexpr std::uint32_t HostPortFixtureContractVersion = 3;
inline constexpr std::uint32_t HostPortFixtureFormatVersion = 7;
inline constexpr std::uint64_t HostPortFixtureContractHash =
    0x5a772f3b9dc81421ull;
inline constexpr std::uint64_t HostPortFixtureFormatHash =
    0x16872b40cc359fe1ull;

struct HostPortOrderObservation final {
    std::atomic<unsigned> Stage{0};
    std::atomic<std::size_t> Uploads{0}, Receives{0}, OutOfOrder{0};
};

template <
    bool StaticScope,
    bool Provider,
    std::size_t Variant = 0,
    std::uint64_t ContractHashDelta = 0>
class HostPortFixtureControl final : public ISystemHostProvider {
public:
    using Host = std::conditional_t<
        StaticScope, SchedulerSystemHost, WorldCommandSystemHost>;

    struct UploadOrderCommand final {
        std::atomic<std::size_t>* Binds;
        std::atomic<std::size_t>* Runs;
        void Bind(CommandBindContext&) { Binds->fetch_add(1, std::memory_order_relaxed); }
        CommandResult Run(CommandRunContext&) {
            Runs->fetch_add(1, std::memory_order_relaxed);
            if (auto* order = Order) {
                const auto previous = order->Stage.exchange(Provider ? 0u : 1u);
                if (previous != (Provider ? 1u : 0u)) ++order->OutOfOrder;
                if constexpr (Provider) ++order->Receives;
                else ++order->Uploads;
            }
            return CommandResult::Success();
        }
    };

    explicit HostPortFixtureControl(const abi::ObjectHostContext& context)
        : _host(
              Provider ? "HostPort.Provider" : "HostPort.Consumer",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (context.World.IsValid() == StaticScope ||
            context.Ports.StructSize < sizeof(abi::HostPortHostApi) ||
            context.Ports.InterfaceVersion != abi::HostPortHostApiVersion ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error("Host Port fixture received an invalid scope API.");
        }
        LastApi = context.Ports;
        auto update = _host.BeginUpdate();
        auto command = update.template Bind<UploadOrderCommand>(
            {.Name = Provider ? "HostPort.Receive" : "HostPort.Upload"},
            &Binds,
            &Runs);
        if (!command ||
            !update.template Export<HostPortFixturePort>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error("Host Port fixture could not export its Command.");
        }
        abi::ModuleError error{};
        if constexpr (Provider) {
            const abi::HostPortRegistrationRequest request{
                .StructSize = static_cast<std::uint32_t>(sizeof(request)),
                .Scope = StaticScope ? abi::ObjectScope::Static
                                     : abi::ObjectScope::World,
                .Port = HostPortFixtureType,
                .ProviderObject = ObjectType,
                .World = context.World,
                .ContractVersion = HostPortFixtureContractVersion,
                .CommandFormatVersion = HostPortFixtureFormatVersion,
                .ContractHash =
                    HostPortFixtureContractHash ^ ContractHashDelta,
                .CommandFormatHash = HostPortFixtureFormatHash,
                .ProviderOwner = ModuleGenerationOwner{
                    context.Owner, context.CodeGeneration},
            };
            if (context.Ports.Register(
                    context.Ports.Context,
                    &request,
                    &Port,
                    &error) == 0) {
                throw std::runtime_error(
                    std::string("Host Port registration failed: ") +
                    error.Code);
            }
        } else {
            const abi::HostPortConnectionRequest request{
                .StructSize = static_cast<std::uint32_t>(sizeof(request)),
                .Port = HostPortFixtureType,
                .Scope = StaticScope ? abi::ObjectScope::Static
                                     : abi::ObjectScope::World,
                .World = context.World,
                .ContractVersion = HostPortFixtureContractVersion,
                .CommandFormatVersion = HostPortFixtureFormatVersion,
                .ContractHash =
                    HostPortFixtureContractHash ^ ContractHashDelta,
                .CommandFormatHash = HostPortFixtureFormatHash,
                .ConsumerOwner = ModuleGenerationOwner{
                    context.Owner, context.CodeGeneration},
            };
            if (context.Ports.Connect(
                    context.Ports.Context,
                    &request,
                    &Connection,
                    &error) == 0) {
                throw std::runtime_error(
                    std::string("Host Port connection failed: ") +
                    error.Code);
            }
        }
        LastHost = _host.Id();
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    static constexpr TypeId ObjectType = MakeTypeId(
        Provider ? (StaticScope ? "test.host_port.static_provider"
                                : "test.host_port.world_provider")
                 : (StaticScope
                        ? (Variant == 0
                               ? "test.host_port.static_consumer"
                               : "test.host_port.static_consumer.secondary")
                        : (Variant == 0
                               ? "test.host_port.world_consumer"
                               : "test.host_port.world_consumer.secondary")));
    static inline std::atomic<std::size_t> Binds{0};
    static inline std::atomic<std::size_t> Runs{0};
    static inline HostPortOrderObservation* Order = nullptr;
    static inline SystemHostId LastHost = 0;
    static inline abi::HostPortIdentity Port;
    static inline abi::HostPortConnectionIdentity Connection;
    static inline abi::HostPortHostApi LastApi;

private:
    Host _host;
};

template <
    bool StaticScope,
    bool Provider,
    std::size_t Variant = 0,
    std::uint64_t ContractHashDelta = 0>
ControlDescriptorSnapshot MakeHostPortFixtureControlDescriptor() {
    using Fixture = HostPortFixtureControl<
        StaticScope, Provider, Variant, ContractHashDelta>;
    constexpr abi::StringView name{
        Provider ? "HostPortProvider" : "HostPortConsumer",
        Provider ? sizeof("HostPortProvider") - 1
                 : sizeof("HostPortConsumer") - 1};
    auto value = abi::MakeHostInjectedControlDescriptor<Fixture>(
        Fixture::ObjectType,
        name,
        Provider ? 0x9011u : 0x9012u);
    value.Scope = StaticScope ? abi::ObjectScope::Static
                              : abi::ObjectScope::World;
    return ControlDescriptorSnapshot{
        .Type = value.Type,
        .Name = Provider ? "HostPortProvider" : "HostPortConsumer",
        .Construction = value.Construction,
        .Size = value.Size,
        .Alignment = value.Alignment,
        .ContractHash = value.ContractHash,
        .Construct = value.Construct,
        .ConstructWithHost = value.ConstructWithHost,
        .Destroy = value.Destroy,
        .BindControl = value.BindControl,
        .GetSystemHost = value.GetSystemHost,
        .PrepareQuiesce = value.PrepareQuiesce,
        .CommitQuiesce = value.CommitQuiesce,
        .AbortQuiesce = value.AbortQuiesce,
        .CaptureState = value.CaptureState,
        .RestoreState = value.RestoreState,
        .Scope = value.Scope,
    };
}

template <
    bool StaticScope,
    bool Provider,
    std::size_t Variant = 0,
    std::uint64_t ContractHashDelta = 0>
ModuleDescriptorSnapshot MakeHostPortFixtureModule(const char* id) {
    using Fixture = HostPortFixtureControl<
        StaticScope, Provider, Variant, ContractHashDelta>;
    ModuleDescriptorSnapshot descriptor;
    descriptor.Id = id;
    descriptor.DisplayName = id;
    descriptor.Version = "1.0.0";
    descriptor.Kind = ModuleKind::Ordinary;
    descriptor.Controls.push_back(
        MakeHostPortFixtureControlDescriptor<
            StaticScope, Provider, Variant, ContractHashDelta>());
    if constexpr (Provider) {
        descriptor.HostPorts.push_back(HostPortDescriptorSnapshot{
            HostPortFixtureType,
            "HostPortFixture",
            Fixture::ObjectType,
            StaticScope ? abi::ObjectScope::Static
                        : abi::ObjectScope::World,
            abi::HostPortMultiplicity::Single,
            HostPortFixtureContractVersion,
            HostPortFixtureFormatVersion,
            HostPortFixtureContractHash ^ ContractHashDelta,
            HostPortFixtureFormatHash,
        });
    } else {
        descriptor.RequiredHostPorts.push_back(
            HostPortRequirementSnapshot{
                HostPortFixtureType,
                "HostPortFixture",
                Fixture::ObjectType,
                StaticScope ? abi::ObjectScope::Static
                            : abi::ObjectScope::World,
                abi::LauncherBindingPolicy::Required,
                HostPortFixtureContractVersion,
                HostPortFixtureFormatVersion,
                HostPortFixtureContractHash ^ ContractHashDelta,
                HostPortFixtureFormatHash,
            });
    }
    return descriptor;
}

struct LauncherFixturePort final {
    static constexpr const char* TyeStableTypeName =
        "test.launcher.command_port";
};

inline constexpr TypeId LauncherFixturePortType =
    StableTypeIdOf<LauncherFixturePort>();
inline constexpr TypeId LauncherFixtureType =
    MakeTypeId("test.launcher.static");
inline constexpr TypeId LauncherControlFixtureType =
    MakeTypeId("test.launcher.control");
inline constexpr std::uint32_t LauncherContractVersion = 2;
inline constexpr std::uint32_t LauncherFormatVersion = 4;
inline constexpr std::uint64_t LauncherContractHash =
    0x2b36a80697489111ull;
inline constexpr std::uint64_t LauncherFormatHash =
    0x952b2e74485f63a1ull;

class LauncherFixture final : public ISystemHostProvider {
public:
    explicit LauncherFixture(const abi::ObjectHostContext& context)
        : _host(
              "LauncherFixture.Static",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (context.World.IsValid() || context.LauncherBinding != nullptr ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error(
                "Static Launcher received an invalid host context.");
        }
        auto update = _host.BeginUpdate();
        auto command = update.Bind<CountingCommand>(
            {.Name = "LauncherFixture.Receive"}, &Binds, &Runs);
        if (!command ||
            !update.Export<LauncherFixturePort>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error(
                "Static Launcher could not export its Host Port Command.");
        }
        const abi::HostPortRegistrationRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Scope = abi::ObjectScope::Static,
            .Port = LauncherFixturePortType,
            .ProviderObject = LauncherFixtureType,
            .ContractVersion = LauncherContractVersion,
            .CommandFormatVersion = LauncherFormatVersion,
            .ContractHash = LauncherContractHash,
            .CommandFormatHash = LauncherFormatHash,
            .ProviderOwner = ModuleGenerationOwner{
                context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Register(
                context.Ports.Context, &request, &Port, &error) == 0) {
            throw std::runtime_error(
                std::string("Launcher Host Port registration failed: ") +
                error.Code);
        }
        ++Constructed;
    }

    ~LauncherFixture() { ++Destroyed; }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept {
        ++Quiesced;
        return FailQuiesce.load(std::memory_order_acquire) ? 0u : 1u;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

    static inline std::atomic<std::size_t> Constructed{0};
    static inline std::atomic<std::size_t> Destroyed{0};
    static inline std::atomic<std::size_t> Quiesced{0};
    static inline std::atomic<std::size_t> Binds{0};
    static inline std::atomic<std::size_t> Runs{0};
    static inline abi::HostPortIdentity Port;
    static inline std::atomic<bool> FailQuiesce{false};

private:
    SchedulerSystemHost _host;
};

class LauncherControlFixture final : public ISystemHostProvider {
public:
    explicit LauncherControlFixture(const abi::ObjectHostContext& context)
        : _host(
              "LauncherFixture.WorldControl",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (FailConstruction.load(std::memory_order_acquire)) {
            throw std::runtime_error(
                "Launcher Control construction failure requested by the test.");
        }
        if (!context.World.IsValid() || context.LauncherBinding == nullptr ||
            context.LauncherBinding->StructSize <
                sizeof(abi::LauncherBindingContext) ||
            context.LauncherBinding->InterfaceVersion !=
                abi::LauncherBindingContextVersion ||
            context.LauncherBinding->Binding.World != context.World ||
            context.LauncherBinding->Binding.Owner !=
                ModuleGenerationOwner{context.Owner, context.CodeGeneration} ||
            context.LauncherBinding->Binding.Launcher != LauncherFixtureType ||
            context.LauncherBinding->Binding.Control !=
                LauncherControlFixtureType ||
            context.LauncherBinding->Binding.Port != LauncherFixture::Port ||
            context.LauncherBinding->Ports.Context != context.Ports.Context) {
            throw std::runtime_error(
                "Launcher Control received an invalid BindingContext.");
        }
        auto update = _host.BeginUpdate();
        auto command = update.Bind<CountingCommand>(
            {.Name = "LauncherFixture.Upload"}, &Binds, &Runs);
        if (!command ||
            !update.Export<LauncherFixturePort>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error(
                "Launcher Control could not export its uploaded Command.");
        }
        const abi::HostPortConnectionRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Port = LauncherFixturePortType,
            .Scope = abi::ObjectScope::Static,
            .ContractVersion = LauncherContractVersion,
            .CommandFormatVersion = LauncherFormatVersion,
            .ContractHash = LauncherContractHash,
            .CommandFormatHash = LauncherFormatHash,
            .ConsumerOwner = ModuleGenerationOwner{
                context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Connect(
                context.Ports.Context, &request, &Connection, &error) == 0) {
            throw std::runtime_error(
                std::string("Launcher Control Host Port connection failed: ") +
                error.Code);
        }
        LastBinding = context.LauncherBinding->Binding.Binding;
        LastWorld = context.World;
        ++Constructed;
    }

    ~LauncherControlFixture() { ++Destroyed; }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept {
        ++Quiesced;
        return 1;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

    static inline std::atomic<std::size_t> Constructed{0};
    static inline std::atomic<std::size_t> Destroyed{0};
    static inline std::atomic<std::size_t> Quiesced{0};
    static inline abi::HostPortConnectionIdentity Connection;
    static inline abi::WorldLauncherBindingIdentity LastBinding;
    static inline WorldHandle LastWorld;
    static inline std::atomic<std::size_t> Binds{0};
    static inline std::atomic<std::size_t> Runs{0};
    static inline std::atomic<bool> FailConstruction{false};

private:
    WorldCommandSystemHost _host;
};

struct LauncherFixturePortTwo final {
    static constexpr const char* TyeStableTypeName =
        "test.launcher.command_port_two";
};

inline constexpr TypeId LauncherFixturePortTypeTwo =
    StableTypeIdOf<LauncherFixturePortTwo>();
inline constexpr TypeId LauncherFixtureTypeTwo =
    MakeTypeId("test.launcher.static_two");
inline constexpr TypeId LauncherControlFixtureTypeTwo =
    MakeTypeId("test.launcher.control_two");

class LauncherFixtureTwo final : public ISystemHostProvider {
public:
    explicit LauncherFixtureTwo(const abi::ObjectHostContext& context)
        : _host(
              "LauncherFixture.StaticTwo",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (context.World.IsValid() || context.LauncherBinding != nullptr ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error(
                "Second static Launcher received an invalid host context.");
        }
        auto update = _host.BeginUpdate();
        auto command = update.Bind<CountingCommand>(
            {.Name = "LauncherFixture.ReceiveTwo"}, &Binds, &Runs);
        if (!command ||
            !update.Export<LauncherFixturePortTwo>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error(
                "Second static Launcher could not export its Host Port Command.");
        }
        const abi::HostPortRegistrationRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Scope = abi::ObjectScope::Static,
            .Port = LauncherFixturePortTypeTwo,
            .ProviderObject = LauncherFixtureTypeTwo,
            .ContractVersion = LauncherContractVersion,
            .CommandFormatVersion = LauncherFormatVersion,
            .ContractHash = LauncherContractHash + 1,
            .CommandFormatHash = LauncherFormatHash + 1,
            .ProviderOwner = ModuleGenerationOwner{
                context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Register(
                context.Ports.Context, &request, &Port, &error) == 0) {
            throw std::runtime_error(
                std::string("Second Launcher Host Port registration failed: ") +
                error.Code);
        }
        ++Constructed;
    }

    ~LauncherFixtureTwo() { ++Destroyed; }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept {
        ++Quiesced;
        return 1;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

    std::uint32_t CaptureState(
        abi::ObjectStateWriter& writer,
        abi::ModuleError*) const noexcept {
        constexpr std::uint32_t marker = 0x22aabbccu;
        return writer.Write != nullptr &&
                       writer.Write(writer.UserData, &marker, sizeof(marker)) != 0
                   ? 1u
                   : 0u;
    }

    std::uint32_t RestoreState(
        const abi::ObjectStateReader& reader,
        abi::ModuleError*) noexcept {
        if (FailRestore.load(std::memory_order_acquire)) return 0;
        return reader.Size == 0 ||
                       (reader.Data != nullptr &&
                        reader.Size == sizeof(std::uint32_t))
                   ? 1u
                   : 0u;
    }

    static inline std::atomic<std::size_t> Constructed{0};
    static inline std::atomic<std::size_t> Destroyed{0};
    static inline std::atomic<std::size_t> Quiesced{0};
    static inline std::atomic<std::size_t> Binds{0};
    static inline std::atomic<std::size_t> Runs{0};
    static inline abi::HostPortIdentity Port;
    static inline std::atomic<bool> FailRestore{false};

private:
    SchedulerSystemHost _host;
};

class LauncherControlFixtureTwo final : public ISystemHostProvider {
public:
    explicit LauncherControlFixtureTwo(const abi::ObjectHostContext& context)
        : _host(
              "LauncherFixture.WorldControlTwo",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (!context.World.IsValid() || context.LauncherBinding == nullptr ||
            context.LauncherBinding->Binding.World != context.World ||
            context.LauncherBinding->Binding.Launcher !=
                LauncherFixtureTypeTwo ||
            context.LauncherBinding->Binding.Control !=
                LauncherControlFixtureTypeTwo ||
            context.LauncherBinding->Binding.Port != LauncherFixtureTwo::Port ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error(
                "Second Launcher Control received an invalid BindingContext.");
        }
        auto update = _host.BeginUpdate();
        auto command = update.Bind<CountingCommand>(
            {.Name = "LauncherFixture.UploadTwo"}, &Binds, &Runs);
        if (!command ||
            !update.Export<LauncherFixturePortTwo>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error(
                "Second Launcher Control could not export its uploaded Command.");
        }
        const abi::HostPortConnectionRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Port = LauncherFixturePortTypeTwo,
            .Scope = abi::ObjectScope::Static,
            .ContractVersion = LauncherContractVersion,
            .CommandFormatVersion = LauncherFormatVersion,
            .ContractHash = LauncherContractHash + 1,
            .CommandFormatHash = LauncherFormatHash + 1,
            .ConsumerOwner = ModuleGenerationOwner{
                context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Connect(
                context.Ports.Context,
                &request,
                &Connection,
                &error) == 0) {
            throw std::runtime_error(
                std::string("Second Launcher Control connection failed: ") +
                error.Code);
        }
        ++Constructed;
    }

    ~LauncherControlFixtureTwo() { ++Destroyed; }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept {
        ++Quiesced;
        return 1;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

    static inline std::atomic<std::size_t> Constructed{0};
    static inline std::atomic<std::size_t> Destroyed{0};
    static inline std::atomic<std::size_t> Quiesced{0};
    static inline std::atomic<std::size_t> Binds{0};
    static inline std::atomic<std::size_t> Runs{0};
    static inline abi::HostPortConnectionIdentity Connection;

private:
    WorldCommandSystemHost _host;
};

ModuleDescriptorSnapshot MakeLauncherFixtureModule(const char* id) {
    constexpr abi::StringView launcherName{
        "LauncherFixture", sizeof("LauncherFixture") - 1};
    constexpr abi::StringView controlName{
        "LauncherControlFixture", sizeof("LauncherControlFixture") - 1};
    constexpr auto launcher = abi::MakeLauncherDescriptor<LauncherFixture>(
        LauncherFixtureType,
        LauncherControlFixtureType,
        LauncherFixturePortType,
        launcherName,
        1,
        1,
        0x4a11u,
        0x4b11u,
        abi::LauncherActivation::OnDemand);
    constexpr auto control =
        abi::MakeHostInjectedControlDescriptor<LauncherControlFixture>(
            LauncherControlFixtureType, controlName, 0x4c11u);
    static_assert(
        launcher.Construction == abi::ObjectConstructionKind::HostInjected);

    ModuleDescriptorSnapshot descriptor;
    descriptor.Id = id;
    descriptor.DisplayName = id;
    descriptor.Version = "1.0.0";
    descriptor.Kind = ModuleKind::Launcher;
    descriptor.Controls.push_back(ControlDescriptorSnapshot{
        .Type = control.Type,
        .Name = "LauncherControlFixture",
        .Construction = control.Construction,
        .Size = control.Size,
        .Alignment = control.Alignment,
        .ContractHash = control.ContractHash,
        .Construct = control.Construct,
        .ConstructWithHost = control.ConstructWithHost,
        .Destroy = control.Destroy,
        .BindControl = control.BindControl,
        .GetSystemHost = control.GetSystemHost,
        .PrepareQuiesce = control.PrepareQuiesce,
        .CommitQuiesce = control.CommitQuiesce,
        .AbortQuiesce = control.AbortQuiesce,
        .CaptureState = control.CaptureState,
        .RestoreState = control.RestoreState,
        .Scope = abi::ObjectScope::World,
    });
    descriptor.HostPorts.push_back(HostPortDescriptorSnapshot{
        LauncherFixturePortType,
        "LauncherFixturePort",
        LauncherFixtureType,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        LauncherContractVersion,
        LauncherFormatVersion,
        LauncherContractHash,
        LauncherFormatHash,
    });
    descriptor.RequiredHostPorts.push_back(HostPortRequirementSnapshot{
        LauncherFixturePortType,
        "LauncherFixturePort",
        LauncherControlFixtureType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        LauncherContractVersion,
        LauncherFormatVersion,
        LauncherContractHash,
        LauncherFormatHash,
    });
    descriptor.Launchers.push_back(LauncherDescriptorSnapshot{
        launcher.Launcher,
        launcher.Control,
        "LauncherFixture",
        launcher.DescriptorVersion,
        launcher.BindingContractVersion,
        launcher.DescriptorHash,
        launcher.BindingContractHash,
        launcher.RequiredPort,
        launcher.Execution,
        launcher.Activation,
        launcher.Construction,
        launcher.Size,
        launcher.Alignment,
        launcher.Construct,
        launcher.ConstructWithHost,
        launcher.Destroy,
        launcher.GetSystemHost,
        launcher.PrepareQuiesce,
        launcher.CommitQuiesce,
        launcher.AbortQuiesce,
        launcher.CaptureState,
        launcher.RestoreState,
    });
    return descriptor;
}

void AppendSecondLauncherFixture(
    ModuleDescriptorSnapshot& descriptor,
    abi::LauncherActivation activation = abi::LauncherActivation::OnDemand) {
    constexpr abi::StringView launcherName{
        "LauncherFixtureTwo", sizeof("LauncherFixtureTwo") - 1};
    constexpr abi::StringView controlName{
        "LauncherControlFixtureTwo",
        sizeof("LauncherControlFixtureTwo") - 1};
    const auto launcher = abi::MakeLauncherDescriptor<LauncherFixtureTwo>(
        LauncherFixtureTypeTwo,
        LauncherControlFixtureTypeTwo,
        LauncherFixturePortTypeTwo,
        launcherName,
        1,
        1,
        0x4a12u,
        0x4b12u,
        activation);
    const auto control =
        abi::MakeHostInjectedControlDescriptor<LauncherControlFixtureTwo>(
            LauncherControlFixtureTypeTwo, controlName, 0x4c12u);
    descriptor.Controls.push_back(ControlDescriptorSnapshot{
        .Type = control.Type,
        .Name = "LauncherControlFixtureTwo",
        .Construction = control.Construction,
        .Size = control.Size,
        .Alignment = control.Alignment,
        .ContractHash = control.ContractHash,
        .Construct = control.Construct,
        .ConstructWithHost = control.ConstructWithHost,
        .Destroy = control.Destroy,
        .BindControl = control.BindControl,
        .GetSystemHost = control.GetSystemHost,
        .PrepareQuiesce = control.PrepareQuiesce,
        .CommitQuiesce = control.CommitQuiesce,
        .AbortQuiesce = control.AbortQuiesce,
        .CaptureState = control.CaptureState,
        .RestoreState = control.RestoreState,
        .Scope = abi::ObjectScope::World,
    });
    descriptor.HostPorts.push_back(HostPortDescriptorSnapshot{
        LauncherFixturePortTypeTwo,
        "LauncherFixturePortTwo",
        LauncherFixtureTypeTwo,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        LauncherContractVersion,
        LauncherFormatVersion,
        LauncherContractHash + 1,
        LauncherFormatHash + 1,
    });
    descriptor.RequiredHostPorts.push_back(HostPortRequirementSnapshot{
        LauncherFixturePortTypeTwo,
        "LauncherFixturePortTwo",
        LauncherControlFixtureTypeTwo,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        LauncherContractVersion,
        LauncherFormatVersion,
        LauncherContractHash + 1,
        LauncherFormatHash + 1,
    });
    descriptor.Launchers.push_back(LauncherDescriptorSnapshot{
        launcher.Launcher,
        launcher.Control,
        "LauncherFixtureTwo",
        launcher.DescriptorVersion,
        launcher.BindingContractVersion,
        launcher.DescriptorHash,
        launcher.BindingContractHash,
        launcher.RequiredPort,
        launcher.Execution,
        launcher.Activation,
        launcher.Construction,
        launcher.Size,
        launcher.Alignment,
        launcher.Construct,
        launcher.ConstructWithHost,
        launcher.Destroy,
        launcher.GetSystemHost,
        launcher.PrepareQuiesce,
        launcher.CommitQuiesce,
        launcher.AbortQuiesce,
        launcher.CaptureState,
        launcher.RestoreState,
    });
}

ModuleDescriptorSnapshot MakeSecondLauncherFixtureModule(const char* id) {
    ModuleDescriptorSnapshot descriptor;
    descriptor.Id = id;
    descriptor.DisplayName = id;
    descriptor.Version = "1.0.0";
    descriptor.Kind = ModuleKind::Launcher;
    AppendSecondLauncherFixture(descriptor);
    return descriptor;
}

struct LeafPort final {
    static constexpr const char* TyeStableTypeName = "test.port.leaf";
};

struct ManualRunnable final {
    int Value = 0;
    std::vector<int>* Order = nullptr;
    std::mutex* Mutex = nullptr;

    CommandResult Run(CommandRunContext&) {
        std::scoped_lock lock(*Mutex);
        Order->push_back(Value);
        return CommandResult::Success();
    }
};

CommandResult InvokeManual(
    void* storage,
    CommandRunContext& context) noexcept {
    try {
        return static_cast<ManualRunnable*>(storage)->Run(context);
    } catch (const std::exception& exception) {
        return CommandResult::Failure(
            Severity::CoreFatal,
            "test.manual_exception",
            exception.what());
    }
}

struct LeafCommand final {
    static constexpr const char* TyeStableTypeName = "test.command.leaf";
    static constexpr std::uint32_t TyeCommandFormatVersion = 1;
    static constexpr std::uint64_t TyeCommandFormatHash = 0x1001;

    int Base = 0;
    std::vector<int>* Order = nullptr;
    std::mutex* Mutex = nullptr;
};

class LeafHost final : public SystemHost<LeafCommand> {
public:
    LeafHost(
        std::string name,
        int base,
        std::vector<int>& order,
        std::mutex& mutex)
        : SystemHost(std::move(name), ModuleHandle{}),
          _base(base),
          _order(order),
          _mutex(mutex) {}

protected:
    Result<void> TranslateLocal(
        HostBuildContext& context,
        Builder& output) const override {
        const ExecutionNodeId node{{Id(), 1, 1}, 0};
        auto added = output.AddNode(
            node,
            LeafCommand{_base, &_order, &_mutex});
        if (!added) {
            return added;
        }
        auto point = context.Resolve(InputPoint);
        if (!point) {
            return Result<void>::Failure(point.GetError());
        }
        added = output.AddPlacement(CommandCheckPointPlacement{
            CommandBoundary{{node}, {node}},
            {point.Value()},
            {}});
        if (!added) {
            return added;
        }
        added = output.AddAccess(CommandAccessBoundary{
            node.Origin,
            CommandAccessKey{FakeAccessDomain, Id(), 1, 0},
            CommandAccessMode::Read,
            "expanded-fake-access",
            CommandBoundary{{node}, {node}},
            Id(),
            {}});
        if (!added) {
            return added;
        }
        return output.Export(
            StableTypeIdOf<LeafPort>(),
            "Leaf",
            CommandBoundary{{node}, {node}});
    }

private:
    int _base = 0;
    std::vector<int>& _order;
    std::mutex& _mutex;
};

class OrchestratingHost final : public SchedulerSystemHost {
public:
    OrchestratingHost(SystemHostId first, SystemHostId second)
        : SchedulerSystemHost("Parent", ModuleHandle{}),
          _first(first),
          _second(second) {
        RegisterInput<LeafCommand>(
            [](const CommandPackage<LeafCommand>& input,
               Builder& output,
               HostBuildContext&) -> Result<void> {
                std::vector<CommandBoundaryMapping> mappings;
                mappings.reserve(input.Nodes.size());
                for (const auto& source : input.Nodes) {
                    const ExecutionNodeId entry{source.Id.Origin, 0};
                    const ExecutionNodeId exit{source.Id.Origin, 1};
                    auto first = std::make_shared<ManualRunnable>(
                        ManualRunnable{
                            source.Command.Base,
                            source.Command.Order,
                            source.Command.Mutex});
                    auto second = std::make_shared<ManualRunnable>(
                        ManualRunnable{
                            source.Command.Base + 1,
                            source.Command.Order,
                            source.Command.Mutex});
                    SchedulerCommand firstCommand{
                        .Name = "Expand.Entry",
                        .Affinity = ExecutionAffinity::AnyWorker,
                        .Instance = first,
                        .Contexts = nullptr,
                        .Invoke = &InvokeManual};
                    SchedulerCommand secondCommand{
                        .Name = "Expand.Exit",
                        .Affinity = ExecutionAffinity::AnyWorker,
                        .Instance = second,
                        .Contexts = nullptr,
                        .Invoke = &InvokeManual};
                    auto added = output.AddNode(entry, std::move(firstCommand));
                    if (!added) {
                        return added;
                    }
                    added = output.AddNode(exit, std::move(secondCommand));
                    if (!added) {
                        return added;
                    }
                    added = output.AddEdge(entry, exit);
                    if (!added) {
                        return added;
                    }
                    mappings.push_back(CommandBoundaryMapping{
                        source.Id,
                        CommandBoundary{{entry}, {exit}}});
                }
                return output.ImportMappedMetadata(
                    input, mappings);
            });
    }

protected:
    Result<void> TranslateLocal(
        HostBuildContext& context,
        Builder& output) const override {
        auto local = SchedulerSystemHost::TranslateLocal(context, output);
        if (!local) {
            return local;
        }
        return output.DependsOn<LeafPort, LeafPort>(_second, _first);
    }

private:
    SystemHostId _first = 0;
    SystemHostId _second = 0;
};

struct LayerProbe final {
    std::vector<std::string>* Pulls = nullptr;
    std::atomic<std::size_t>* Runs = nullptr;
};

#define TYE_TEST_LAYER_COMMAND(NAME, TYPE_NAME, HASH_VALUE)                  \
    struct NAME final {                                                     \
        static constexpr const char* TyeStableTypeName = TYPE_NAME;         \
        static constexpr std::uint32_t TyeCommandFormatVersion = 1;         \
        static constexpr std::uint64_t TyeCommandFormatHash = HASH_VALUE;   \
        std::shared_ptr<LayerProbe> Probe;                                   \
    }

TYE_TEST_LAYER_COMMAND(ScriptCommand, "test.command.script", 0x2001);
TYE_TEST_LAYER_COMMAND(EcsCommand, "test.command.ecs", 0x2002);
TYE_TEST_LAYER_COMMAND(LayerWorldCommand, "test.command.world", 0x2003);

#undef TYE_TEST_LAYER_COMMAND

class ScriptHost final : public SystemHost<ScriptCommand> {
public:
    explicit ScriptHost(std::shared_ptr<LayerProbe> probe)
        : SystemHost("Script", ModuleHandle{}),
          _probe(std::move(probe)) {}

protected:
    Result<void> TranslateLocal(
        HostBuildContext&,
        Builder& output) const override {
        _probe->Pulls->push_back("Script");
        return output.AddNode(
            ExecutionNodeId{{Id(), 1, 1}, 0},
            ScriptCommand{_probe});
    }

private:
    std::shared_ptr<LayerProbe> _probe;
};

template <CommandFormat TOutput, CommandFormat TInput>
class ForwardHost : public SystemHost<TOutput> {
public:
    using Base = SystemHost<TOutput>;
    using Builder = typename Base::Builder;

    ForwardHost(std::string name, std::string marker)
        : Base(std::move(name), ModuleHandle{}),
          _marker(std::move(marker)) {
        this->template RegisterInput<TInput>(
            [this](const CommandPackage<TInput>& input,
                   Builder& output,
                   HostBuildContext&) -> Result<void> {
                for (const auto& node : input.Nodes) {
                    node.Command.Probe->Pulls->push_back(_marker);
                    auto added = output.AddNode(
                        node.Id,
                        TOutput{node.Command.Probe});
                    if (!added) {
                        return added;
                    }
                }
                for (const auto& edge : input.Edges) {
                    auto added = output.AddEdge(edge.Dependency, edge.Command);
                    if (!added) {
                        return added;
                    }
                }
                return Result<void>::Success();
            });
    }

private:
    std::string _marker;
};

class StaticLayerHost final : public SchedulerSystemHost {
public:
    StaticLayerHost()
        : SchedulerSystemHost("Static", ModuleHandle{}) {
        RegisterInput<LayerWorldCommand>(
            [](const CommandPackage<LayerWorldCommand>& input,
               Builder& output,
               HostBuildContext&) -> Result<void> {
                for (const auto& node : input.Nodes) {
                    node.Command.Probe->Pulls->push_back("Static");
                    auto runnable = std::make_shared<CountingCommand>(
                        CountingCommand{nullptr, node.Command.Probe->Runs});
                    SchedulerCommand command;
                    command.Name = "Layer.Command";
                    command.Instance = runnable;
                    command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
                        auto* value = static_cast<CountingCommand*>(storage);
                        value->Runs->fetch_add(1, std::memory_order_relaxed);
                        static_cast<void>(context);
                        return CommandResult::Success();
                    };
                    auto added = output.AddNode(node.Id, std::move(command));
                    if (!added) {
                        return added;
                    }
                }
                return Result<void>::Success();
            });
    }
};

void TestFirstBindPublication() {
    struct Evidence {
        std::atomic<bool> Entered{false}, Release{false};
        std::atomic<unsigned> Binds{0};
        bool Fail = false;
    };
    struct Command {
        Evidence* E;
        void Bind(CommandBindContext& context) {
            ++E->Binds;
            const auto declared = context.DeclareAccess({FakeAccessDomain, 1, 1, 1}, CommandAccessMode::Read);
            if (!declared) { context.Reject(declared.GetError().Code(), declared.GetError().Message()); return; }
            E->Entered.store(true, std::memory_order_release);
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!E->Release.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < end)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (E->Fail) context.Reject("test.bind_declined", "The original callback declined binding.");
        }
        CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
    };
    for (bool fail : {false, true}) {
        Evidence evidence; evidence.Fail = fail;
        SystemHost<SchedulerCommand> host("FirstBindPublication", ModuleHandle{});
        auto update = host.BeginUpdate();
        Require(update.Bind<Command>({.Name = "OwnedBind"}, &evidence) && update.Commit(), "Could not prepare binding publication fixture.");
        const auto plan = SystemHostTopologyTransaction::BindingPlan(host);
        const auto& record = *plan->Commands.front();
        auto first = Result<ErasedCommandPackage>::Failure("test.not_started", "");
        std::jthread builder([&] { HostBuildContext context; first = host.BuildErased(context); });
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!evidence.Entered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool entered = evidence.Entered.load(std::memory_order_acquire);
        // Probe from a different thread using a valid mutex; release the held
        // callback before reporting a failure, so this test cannot strand it.
        std::unique_lock binding(record.BindingMutex, std::try_to_lock);
        if (!entered || !binding.owns_lock()) {
            evidence.Release = true; builder.join();
            Require(false, "The first Bind callback retained BindingMutex instead of publishing an owned pending attempt.");
        }
        const bool pending = record.BindingAttempted && !record.Binding && !record.Contexts &&
            record.BindingDiagnostics.size() == 1 && record.BindingDiagnostics.front().Code() == "system_host.command_bind_pending";
        binding.unlock();
        Require(pending, "First Bind exposed a partially written recorder or lost its original attempt.");
        auto observed = SystemHostDiagnosticInspector::Capture(host);
        Require(observed && observed.Value().Nodes.size() == 1 &&
            observed.Value().Nodes.front().Commands.front().BindingDiagnostics.front().Code() == "system_host.command_bind_pending",
            "Diagnostics could not observe the original pending attempt.");
        HostBuildContext secondContext;
        auto second = host.BuildErased(secondContext);
        Require(!second && evidence.Binds == 1 && secondContext.Diagnostics.size() == 1 &&
            secondContext.Diagnostics.front().Code() == "system_host.command_bind_pending",
            "A concurrent build invoked Bind again or consumed half-written declarations.");
        evidence.Release = true; builder.join();
        Require(first.IsSuccess() != fail && evidence.Binds == 1, "First Bind outcome was not consumed exactly once.");
        {
            std::lock_guard lock(record.BindingMutex);
            Require(record.Binding && record.Binding->Accesses.size() == 1 && record.Contexts &&
                (fail ? record.BindingDiagnostics.size() == 1 && record.BindingDiagnostics.front().Code() == "test.bind_declined"
                      : record.BindingDiagnostics.empty()), "Bind output was not published as one final result.");
        }
        HostBuildContext laterContext;
        auto later = host.BuildErased(laterContext);
        Require(later.IsSuccess() != fail && evidence.Binds == 1, "Final Bind was repeated or its failure was forgotten.");
    }
}

void TestBindOnceRunRepeatedly() {
    TestFirstBindPublication();
    Runtime runtime;
    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    auto update = runtime.Scheduling.GetSystemHost().BeginUpdate();
    Require(
        static_cast<bool>(update.Bind<CountingCommand>(
            CommandSpec{.Name = "Counter"}, &binds, &runs)),
        "Could not bind the counter command.");
    Require(static_cast<bool>(update.Commit()), "Could not publish the command.");
    auto first = runtime.Scheduling.Run(3);
    Require(static_cast<bool>(first), "The first Scheduler run failed.");
    auto second = runtime.Scheduling.Run(2);
    Require(static_cast<bool>(second), "The second Scheduler run failed.");
    Require(binds == 1, "A persistent command was bound more than once.");
    Require(runs == 5, "A persistent command did not run once per Epoch.");
    Require(
        runtime.Scheduling.Snapshot().GraphBuilds == 1,
        "An unchanged topology rebuilt during ordinary Epoch execution.");
}

void TestCheckPointOrdering() {
    Runtime runtime;
    std::vector<int> order;
    std::mutex mutex;
    std::atomic<int> inputComplete{0};
    auto update = runtime.Scheduling.GetSystemHost().BeginUpdate();
    Require(static_cast<bool>(update.Bind<OrderedCommand>(
                CommandSpec{
                    .Name = "Input",
                    .Before = {UpdatePoint}},
                1,
                &order,
                &mutex,
                &inputComplete,
                true)),
            "Could not bind the Input command.");
    Require(static_cast<bool>(update.Bind<OrderedCommand>(
                CommandSpec{
                    .Name = "Update",
                    .After = {UpdatePoint}},
                2,
                &order,
                &mutex,
                &inputComplete,
                false)),
            "Could not bind the Update command.");
    Require(static_cast<bool>(update.Commit()), "Could not publish commands.");
    auto run = runtime.Scheduling.Run(1);
    Require(static_cast<bool>(run) && !run.Value().CoreFatal,
            "CheckPoint execution failed.");
    Require(order == std::vector<int>({1, 2}),
            "CheckPoint barriers did not preserve global order.");

    Runtime reverse;
    auto reverseUpdate = reverse.Scheduling.GetSystemHost().BeginUpdate();
    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    auto early = reverseUpdate.Bind<CountingCommand>(
        CommandSpec{.Name = "Early", .Before = {UpdatePoint}},
        &binds,
        &runs);
    auto late = reverseUpdate.Bind<CountingCommand>(
        CommandSpec{.Name = "Late", .After = {UpdatePoint}},
        &binds,
        &runs);
    Require(early && late, "Could not bind reverse-order commands.");
    Require(
        static_cast<bool>(reverseUpdate.DependsOn(early.Value(), late.Value())),
        "Could not declare the reverse dependency.");
    Require(static_cast<bool>(reverseUpdate.Commit()),
            "Could not publish reverse dependency.");
    auto prepared = reverse.Scheduling.Prepare();
    Require(!prepared &&
                prepared.GetError().Code() ==
                    "scheduler.command_cycle",
            "A dependency that points backward across CheckPoints was accepted.");
}

void TestCommandGroupsAndOrderingEdges() {
    Runtime runtime;
    std::vector<int> order;
    std::mutex mutex;
    std::atomic<int> groupComplete{0};
    auto update = runtime.Scheduling.GetSystemHost().BeginUpdate();
    auto group = update.DeclareCommandGroup(CommandGroupSpec{
        .Name = "BeforeUpdate",
        .Before = {UpdatePoint},
    });
    Require(static_cast<bool>(group), "Could not declare a CommandGroup.");
    auto first = update.Bind<OrderedCommand>(
        group.Value(),
        {.Name = "Grouped.First"},
        1,
        &order,
        &mutex,
        &groupComplete,
        true);
    auto second = update.Bind<OrderedCommand>(
        {.Name = "Grouped.Second"},
        2,
        &order,
        &mutex,
        nullptr,
        false);
    Require(first && second, "Could not bind grouped commands.");
    Require(static_cast<bool>(
                update.AddToGroup(group.Value(), second.Value())),
            "Could not add a command to its second-step Group membership.");
    auto after = update.Bind<OrderedCommand>(
        {.Name = "AfterGroup", .After = {UpdatePoint}},
        3,
        &order,
        &mutex,
        &groupComplete,
        false);
    Require(after && update.Commit(), "Could not publish CommandGroup markers.");
    auto run = runtime.Scheduling.Run(1);
    Require(run && !run.Value().CoreFatal,
            "CommandGroup CheckPoint markers did not execute.");
    Require(runtime.Scheduling.Snapshot().Commands == 3,
            "CommandGroup incorrectly produced a runtime execution node.");
    Require(!order.empty() && order.back() == 3,
            "CommandGroup markers were not expanded onto member commands.");

    auto multiple = runtime.Scheduling.GetSystemHost().BeginUpdate();
    auto secondGroup = multiple.DeclareCommandGroup(CommandGroupSpec{
        .Name = "AlsoBeforeUpdate",
        .Before = {UpdatePoint},
    });
    Require(secondGroup &&
                multiple.AddToGroup(secondGroup.Value(), first.Value()) &&
                multiple.Commit(),
            "A command could not join multiple CommandGroups.");
    groupComplete.store(0, std::memory_order_release);
    Require(runtime.Scheduling.Run(1) && groupComplete == 1,
            "Multiple CommandGroup memberships changed command execution.");

    auto removeGroup = runtime.Scheduling.GetSystemHost().BeginUpdate();
    Require(removeGroup.Remove(group.Value()) && removeGroup.Commit(),
            "A CommandGroup could not be removed independently.");
    groupComplete.store(0, std::memory_order_release);
    Require(runtime.Scheduling.Run(1) &&
                runtime.Scheduling.Snapshot().Commands == 3 &&
                groupComplete == 1,
            "Removing a CommandGroup removed or detached member commands.");

    auto removeCommand = runtime.Scheduling.GetSystemHost().BeginUpdate();
    Require(removeCommand.Remove(first.Value()) && removeCommand.Commit(),
            "A command with CommandGroup memberships could not be removed.");
    Require(runtime.Scheduling.Run(1) &&
                runtime.Scheduling.Snapshot().Commands == 2,
            "Removing a command did not clean its Group memberships.");

    Runtime ordering;
    std::atomic<std::size_t> failedRuns{0};
    std::atomic<std::size_t> afterRuns{0};
    auto orderingUpdate = ordering.Scheduling.GetSystemHost().BeginUpdate();
    auto failed = orderingUpdate.Bind<ResultCommand>(
        {.Name = "Ordering.Failed", .Before = {UpdatePoint}},
        Severity::RecoverableError,
        true,
        &failedRuns);
    auto continued = orderingUpdate.Bind<ResultCommand>(
        {.Name = "Ordering.Continued", .After = {UpdatePoint}},
        Severity::Info,
        false,
        &afterRuns);
    Require(failed && continued && orderingUpdate.Commit(),
            "Could not publish Ordering-edge failure probe.");
    auto orderingRun = ordering.Scheduling.Run(1);
    Require(orderingRun && failedRuns == 1 && afterRuns == 1 &&
                orderingRun.Value().Failed == 1 &&
                orderingRun.Value().Skipped == 0,
            "CheckPoint Ordering incorrectly propagated command failure.");
}

void TestScopedCheckPoints() {
    Runtime runtime;
    auto worldA = runtime.Worlds.CreateWorld(
        "ScopedA", ValidationMode::Safe, WorldModuleMode::Manual);
    auto worldB = runtime.Worlds.CreateWorld(
        "ScopedB", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(worldA && worldB, "Could not create scoped CheckPoint Worlds.");

    std::vector<int> order;
    std::mutex mutex;
    std::atomic<int> readyA{0};
    std::atomic<int> readyB{0};
    const auto configure = [&](WorldHandle world,
                               int base,
                               std::atomic<int>& ready) {
        auto* host = runtime.Worlds.GetWorldSystemHost(world);
        Require(host != nullptr, "A World has no WorldSystemHost.");
        auto update = host->BeginUpdate();
        Require(static_cast<bool>(
                    update.DeclareCheckPoint(WorldReadyPointSpec)),
                "Could not declare a World-scoped CheckPoint.");
        auto before = update.Bind<OrderedCommand>(
            {.Name = "World.Before", .Before = {WorldReadyPoint}},
            base,
            &order,
            &mutex,
            &ready,
            true);
        auto after = update.Bind<OrderedCommand>(
            {.Name = "World.After", .After = {WorldReadyPoint}},
            base + 1,
            &order,
            &mutex,
            &ready,
            false);
        Require(before && after && update.Commit(),
                "Could not publish World-scoped CheckPoint commands.");
    };
    configure(worldA.Value(), 10, readyA);
    configure(worldB.Value(), 20, readyB);

    auto run = runtime.Scheduling.Run(1);
    Require(run && !run.Value().CoreFatal,
            "World-scoped CheckPoint graph failed.");
    Require(runtime.Scheduling.Snapshot().CheckPoints == 4,
            "Equal CheckPoint names in sibling Worlds were merged globally.");
    Require(readyA == 1 && readyB == 1,
            "A World-scoped CheckPoint did not release its own commands.");

    Runtime shared;
    auto sharedA = shared.Worlds.CreateWorld(
        "SharedA", ValidationMode::Safe, WorldModuleMode::Manual);
    auto sharedB = shared.Worlds.CreateWorld(
        "SharedB", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(sharedA && sharedB,
            "Could not create shared CheckPoint Worlds.");
    auto sharedPoint = shared.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(sharedPoint.DeclareCheckPoint(WorldReadyPointSpec) &&
                sharedPoint.Commit(),
            "StaticSystemHost could not declare a shared CheckPoint.");
    std::vector<int> sharedOrder;
    std::mutex sharedMutex;
    std::atomic<int> sharedReady{0};
    auto before = shared.Worlds.GetWorldSystemHost(
        sharedA.Value())->BeginUpdate();
    Require(before.Bind<OrderedCommand>(
                {.Name = "Shared.Before", .Before = {WorldReadyPoint}},
                30,
                &sharedOrder,
                &sharedMutex,
                &sharedReady,
                true) &&
                before.Commit(),
            "World A could not reference an ancestor CheckPoint.");
    auto after = shared.Worlds.GetWorldSystemHost(
        sharedB.Value())->BeginUpdate();
    Require(after.Bind<OrderedCommand>(
                {.Name = "Shared.After", .After = {WorldReadyPoint}},
                31,
                &sharedOrder,
                &sharedMutex,
                &sharedReady,
                false) &&
                after.Commit(),
            "World B could not reference an ancestor CheckPoint.");
    Require(shared.Scheduling.Run(1) &&
                sharedOrder == std::vector<int>({30, 31}),
            "A Static ancestor CheckPoint did not order work across Worlds.");
}

void TestRuntimeModuleAbi11Contract() {
    static_assert(abi::ModuleAbiVersion == 15);
    static_assert(abi::RuntimeModuleInterfaceVersion == 15);
    static_assert(abi::DiagnosticHostApiVersion == 1);
    static_assert(
        abi::DiagnosticHostApiContractHash ==
        MakeTypeId("tye.diagnostic.host_api.v1"));
    static_assert(std::is_same_v<
                  std::underlying_type_t<abi::DiagnosticSubjectKind>,
                  std::uint32_t>);
    static_assert(std::is_same_v<
                  std::underlying_type_t<Severity>,
                  std::uint8_t>);
    static_assert(
        static_cast<std::uint32_t>(abi::DiagnosticSubjectKind::Module) == 1);
    static_assert(
        static_cast<std::uint32_t>(abi::DiagnosticSubjectKind::World) == 2);
    static_assert(
        static_cast<std::uint32_t>(abi::DiagnosticSubjectKind::Command) == 3);
    static_assert(
        static_cast<std::uint32_t>(abi::DiagnosticSubjectKind::Ticket) == 4);
    static_assert(
        static_cast<std::uint32_t>(abi::DiagnosticSubjectKind::Binding) == 5);
    static_assert(static_cast<std::uint8_t>(Severity::Info) == 0);
    static_assert(static_cast<std::uint8_t>(Severity::Warning) == 1);
    static_assert(
        static_cast<std::uint8_t>(Severity::RecoverableError) == 2);
    static_assert(static_cast<std::uint8_t>(Severity::CoreFatal) == 3);
    static_assert(std::is_standard_layout_v<abi::ModuleError>);
    static_assert(std::is_trivially_copyable_v<abi::ModuleError>);
    static_assert(std::is_standard_layout_v<abi::DiagnosticStringView>);
    static_assert(std::is_trivially_copyable_v<abi::DiagnosticStringView>);
    static_assert(std::is_standard_layout_v<abi::DiagnosticSubjectView>);
    static_assert(std::is_trivially_copyable_v<abi::DiagnosticSubjectView>);
    static_assert(std::is_standard_layout_v<abi::ModuleDiagnosticEventView>);
    static_assert(std::is_trivially_copyable_v<abi::ModuleDiagnosticEventView>);
    static_assert(std::is_standard_layout_v<abi::DiagnosticHostApi>);
    static_assert(std::is_trivially_copyable_v<abi::DiagnosticHostApi>);
    static_assert(sizeof(void*) != 8 || sizeof(abi::ModuleError) == 448);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleError, Code) == 0);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleError, Message) == 64);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::DiagnosticStringView) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticStringView, Data) == 0);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticStringView, Size) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticStringView, Reserved) == 12);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::DiagnosticSubjectView) == 48);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticSubjectView, StructSize) == 0);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticSubjectView, Kind) == 4);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticSubjectView, Reserved0) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticSubjectView, Reserved1) == 12);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ModuleDiagnosticEventView) == 72);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, StructSize) == 0);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Reserved0) == 4);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Level) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Reserved1) == 9);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Reserved2) == 10);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::DiagnosticHostApi) == 56);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticSubjectView, Values) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Code) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, CodeName) == 24);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Message) == 40);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Subjects) == 56);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, SubjectCount) == 64);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ModuleDiagnosticEventView, Reserved3) == 68);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticHostApi, StructSize) == 0);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticHostApi, InterfaceVersion) == 4);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticHostApi, Context) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticHostApi, Emit) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::DiagnosticHostApi, Reserved) == 24);
    static_assert(std::is_standard_layout_v<abi::ObjectHostContext>);
    static_assert(std::is_trivially_copyable_v<abi::ObjectHostContext>);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ObjectHostContext) == 424);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, StructSize) == 0);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, Reserved) == 4);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, Owner) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, CodeGeneration) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, World) == 24);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, Resources) == 32);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, Diagnostics) == 360);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ObjectHostContext, Capabilities) == 416);
    static_assert(std::is_standard_layout_v<abi::RuntimeModuleDescriptor>);
    static_assert(std::is_standard_layout_v<abi::ControlDescriptor>);
    static_assert(std::is_trivially_copyable_v<abi::RuntimeModuleDescriptor>);
    static_assert(std::is_trivially_copyable_v<abi::ControlDescriptor>);
    static_assert(std::is_standard_layout_v<abi::ControlAccessHostApi>);
    static_assert(std::is_trivially_copyable_v<abi::ControlAccessHostApi>);
    static_assert(std::is_standard_layout_v<abi::ExecutionContextIdentity>);
    static_assert(std::is_trivially_copyable_v<abi::ExecutionContextIdentity>);
    static_assert(std::is_standard_layout_v<abi::ControlAccessToken>);
    static_assert(std::is_trivially_copyable_v<abi::ControlAccessToken>);
    static_assert(std::is_standard_layout_v<abi::ControlAccessRequest>);
    static_assert(std::is_trivially_copyable_v<abi::ControlAccessRequest>);
    static_assert(std::is_standard_layout_v<abi::ControlAccessView>);
    static_assert(std::is_trivially_copyable_v<abi::ControlAccessView>);
    static_assert(!std::is_copy_constructible_v<CommandRunContext>);
    static_assert(!std::is_move_constructible_v<CommandRunContext>);
    static_assert(!std::is_constructible_v<
                  CommandRunContext,
                  LogicalCommandId,
                  std::shared_ptr<const CommandContextTable>,
                  abi::ExecutionContextIdentity>);
    static_assert(std::is_standard_layout_v<abi::ResourceLeaseHostApi>);
    static_assert(std::is_trivially_copyable_v<abi::ResourceLeaseHostApi>);
    static_assert(std::is_standard_layout_v<abi::ResourceLeaseRequest>);
    static_assert(std::is_trivially_copyable_v<abi::ResourceLeaseRequest>);
    static_assert(std::is_standard_layout_v<abi::ResourceAccessBindingView>);
    static_assert(std::is_trivially_copyable_v<abi::ResourceAccessBindingView>);
    static_assert(std::is_standard_layout_v<abi::ResourcePayloadView>);
    static_assert(std::is_trivially_copyable_v<abi::ResourcePayloadView>);
    static_assert(std::is_standard_layout_v<abi::HostPortHostApi>);
    static_assert(std::is_trivially_copyable_v<abi::HostPortHostApi>);
    static_assert(std::is_standard_layout_v<abi::LauncherDescriptor>);
    static_assert(std::is_trivially_copyable_v<abi::LauncherDescriptor>);
    static_assert(std::is_standard_layout_v<abi::HostPortDescriptor>);
    static_assert(std::is_trivially_copyable_v<abi::HostPortDescriptor>);
    static_assert(std::is_standard_layout_v<abi::RuntimeContractSummary>);
    static_assert(std::is_trivially_copyable_v<abi::RuntimeContractSummary>);
    static_assert(std::is_same_v<
                  std::underlying_type_t<abi::AccessMode>, std::uint8_t>);
    static_assert(std::is_same_v<
                  std::underlying_type_t<abi::ObjectScope>, std::uint8_t>);
    static_assert(std::is_same_v<
                  std::underlying_type_t<abi::LauncherActivation>,
                  std::uint8_t>);
    static_assert(offsetof(abi::RuntimeModuleDescriptor, Controls) >
                  offsetof(abi::RuntimeModuleDescriptor, DataTypes));
    static_assert(offsetof(abi::RuntimeModuleDescriptor, Capabilities) >
                  offsetof(abi::RuntimeModuleDescriptor, ResourceLoaders));
    static_assert(offsetof(abi::ControlDescriptor, GetSystemHost) >
                  offsetof(abi::ControlDescriptor, BindControl));
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::RuntimeModuleDescriptor) == 400);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ControlDescriptor) == 296);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::CapabilityDescriptor) == 48);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ResourceHostApi) == 160);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ControlAccessHostApi) == 80);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ExecutionContextIdentity) == 32);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ControlAccessToken) == 16);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ControlAccessRequest) == 72);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ControlAccessView) == 72);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ControlAccessHostApi, ProviderIdentity) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ControlAccessHostApi, Context) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ControlAccessHostApi, EndExecution) == 56);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ControlAccessHostApi, Reserved) == 64);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ResourceLeaseRequest) == 72);
    static_assert(sizeof(void*) != 8 ||
                  alignof(abi::ResourceLeaseRequest) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseRequest, Access) == 4);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseRequest, Type) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseRequest, Resource) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseRequest,
                           ExpectedPayloadRevision) == 24);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseRequest, PayloadSize) == 32);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseRequest, Execution) == 40);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ResourceAccessBindingView) == 72);
    static_assert(sizeof(void*) != 8 ||
                  alignof(abi::ResourceAccessBindingView) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceAccessBindingView, Token) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceAccessBindingView,
                           LayoutRevision) == 24);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceAccessBindingView,
                           LayoutContext) == 32);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceAccessBindingView,
                           ValidateLayout) == 40);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceAccessBindingView,
                           TryClaimLayout) == 48);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceAccessBindingView,
                           ReleaseLayoutClaim) == 56);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceAccessBindingView, Reserved1) == 64);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ResourcePayloadView) == 88);
    static_assert(sizeof(void*) != 8 ||
                  alignof(abi::ResourcePayloadView) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView, Type) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView, Token) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView, Resource) == 32);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView, Owner) == 40);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView, Payload) == 56);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView,
                           PayloadRevision) == 64);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView, PayloadSize) == 72);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourcePayloadView, Reserved2) == 80);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::ResourceLeaseHostApi) == 72);
    static_assert(sizeof(void*) != 8 ||
                  alignof(abi::ResourceLeaseHostApi) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi,
                           ProviderIdentity) == 8);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi, Context) == 16);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi, Declare) == 24);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi, Borrow) == 32);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi, Release) == 40);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi, Query) == 48);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi, EndExecution) == 56);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceLeaseHostApi, Reserved) == 64);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::HostPortHostApi) == 80);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::LauncherDescriptor) == 304);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::HostPortDescriptor) == 64);
    static_assert(sizeof(void*) != 8 ||
                  sizeof(abi::RuntimeContractSummary) == 64);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::RuntimeModuleDescriptor, Controls) == 104);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::RuntimeModuleDescriptor, Capabilities) == 200);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ControlDescriptor, GetSystemHost) == 96);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::CapabilityDescriptor, Interface) == 40);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceHostApi, ReadBinding) == 80);
    static_assert(sizeof(void*) != 8 ||
                  offsetof(abi::ResourceHostApi, Leases) == 88);

    const abi::SystemBindContext context{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::SystemBindContext)),
        .World = WorldHandle{3, 1},
        .Scope = abi::ObjectScope::World,
    };
    Require(context.World == WorldHandle{3, 1} &&
                context.Scope == abi::ObjectScope::World &&
                context.Controls.Declare == nullptr,
            "ABI 13 bind context did not freeze typed Control scope fields.");
}

void TestControlOptionalSystemHostRegistration() {
    constexpr abi::StringView passiveName{
        "PassiveRegisteredControl",
        sizeof("PassiveRegisteredControl") - 1};
    constexpr auto passive = abi::MakeControlDescriptor<
        PassiveRegisteredControl>(
        MakeTypeId("test.control.passive"), passiveName, 0x1111u);
    static_assert(passive.BindControl == nullptr);
    static_assert(passive.GetSystemHost == nullptr);
    static_assert(passive.PrepareQuiesce == nullptr);
    static_assert(passive.CommitQuiesce == nullptr);
    static_assert(passive.AbortQuiesce == nullptr);

    constexpr abi::StringView scheduledName{
        "ControlRegisteredSystem",
        sizeof("ControlRegisteredSystem") - 1};
    constexpr auto scheduled = abi::MakeHostInjectedControlDescriptor<
        ControlRegisteredSystem>(
        MakeTypeId("test.control.scheduled"), scheduledName, 0x2222u);
    static_assert(scheduled.BindControl != nullptr);
    static_assert(scheduled.GetSystemHost != nullptr);
    static_assert(scheduled.PrepareQuiesce != nullptr);
    static_assert(scheduled.CommitQuiesce != nullptr);
    static_assert(scheduled.AbortQuiesce != nullptr);

    Runtime runtime;
    auto world = runtime.Worlds.CreateWorld(
        "ControlRegistration",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    auto owner = runtime.Modules.RegisterHostGeneration(
        "test.control.registration");
    Require(world && owner, "Could not create Control registration fixtures.");

    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    std::atomic<std::size_t> quiesces{0};
    ControlRegisteredSystem::Binds = &binds;
    ControlRegisteredSystem::Runs = &runs;
    ControlRegisteredSystem::Quiesces = &quiesces;
    ControlRegisteredSystem::BoundWorld = {};

    ControlDescriptorSnapshot descriptor{
        .Type = scheduled.Type,
        .Name = "ControlRegisteredSystem",
        .Construction = scheduled.Construction,
        .Size = scheduled.Size,
        .Alignment = scheduled.Alignment,
        .ContractHash = scheduled.ContractHash,
        .Construct = scheduled.Construct,
        .ConstructWithHost = scheduled.ConstructWithHost,
        .Destroy = scheduled.Destroy,
        .BindControl = scheduled.BindControl,
        .GetSystemHost = scheduled.GetSystemHost,
        .PrepareQuiesce = scheduled.PrepareQuiesce,
        .CommitQuiesce = scheduled.CommitQuiesce,
        .AbortQuiesce = scheduled.AbortQuiesce,
        .CaptureState = scheduled.CaptureState,
        .RestoreState = scheduled.RestoreState,
    };
    const auto resources = runtime.ResourceApi();
    auto attached = runtime.Worlds.AttachLocalControl(
        world.Value(),
        OpaqueControlRequest{
            ModuleGenerationOwner{owner.Value(), 1},
            resources,
            descriptor,
            std::make_shared<int>(1),
        });
    Require(static_cast<bool>(attached),
            "A structurally scheduled Control did not attach.");
    Require(
        ControlRegisteredSystem::BoundWorld == world.Value(),
        "Control BindControl did not receive its owning World.");

    auto run = runtime.Scheduling.Run(1);
    Require(run && binds == 1 && runs == 1,
            "A Control-owned SystemHost did not enter the execution graph.");

    Require(runtime.Worlds.RequestPause(
                world.Value(), "test.control.stop", "Expected stop") &&
                (runtime.Worlds.FinalizePauses(), true) &&
                DestroyWorldCandidateForTest(runtime.Worlds, world.Value()),
            "Could not destroy the Control registration World.");
    Require(quiesces == 1,
            "Control Quiesce was not called before its SystemHost retired.");
}

void TestHostPortEdgeSequenceBaseline() {
    const CommandPackageEdge base{{{41, 2, 3}, 4}, {{51, 6, 7}, 8}, ExecutionEdgeKind::Ordering};
    auto dependency = base; dependency.Kind = ExecutionEdgeKind::Dependency;
    CommandPackage<SchedulerCommand> actual;
    actual.SourceHost = 41; actual.SourceRevision = 1;
    actual.Edges = {base, base, dependency}; // Old duplicates and different Kind stay intact.
    auto expected = actual;
    std::vector<CommandPackageEdge> pending{dependency, base};
    // Every full node identity field distinguishes an edge. Append in a deliberately
    // non-sorted field order; repeats in pending must retain only their first arrival.
    for (unsigned field : {7u, 0u, 5u, 2u, 6u, 1u, 4u, 3u}) {
        auto edge = dependency;
        if (field == 0) ++edge.Dependency.Origin.Host;
        if (field == 1) ++edge.Dependency.Origin.Slot;
        if (field == 2) ++edge.Dependency.Origin.Generation;
        if (field == 3) ++edge.Dependency.ExpansionIndex;
        if (field == 4) ++edge.Command.Origin.Host;
        if (field == 5) ++edge.Command.Origin.Slot;
        if (field == 6) ++edge.Command.Origin.Generation;
        if (field == 7) ++edge.Command.ExpansionIndex;
        expected.Edges.push_back(edge);
        pending.push_back(edge); pending.push_back(edge);
    }
    Require(world_test::AppendHostPortEdgesForTesting(actual.Edges, pending).IsSuccess() &&
        actual.Edges == expected.Edges, "World full-edge append changed duplicate/Kind/identity/order semantics");
    Require(MakePlanUnitFingerprint({1, 2, 3}, {1}, {1, 1, 1}, actual) ==
        MakePlanUnitFingerprint({1, 2, 3}, {1}, {1, 1, 1}, expected),
        "World full-edge sequence fingerprint changed");
    Require(world_test::AppendHostPortEdgesForTesting(actual.Edges, {}).IsSuccess() &&
        actual.Edges == expected.Edges, "empty HostPort append changed existing edges");
    std::vector<CommandPackageEdge> kindEdges{base};
    const std::array<CommandPackageEdge, 2> kindPending{dependency, dependency};
    Require(world_test::AppendHostPortEdgesForTesting(kindEdges, kindPending).IsSuccess() &&
        kindEdges == std::vector<CommandPackageEdge>{base, dependency},
        "World append upgraded or discarded Ordering instead of appending distinct Dependency");
}

void RequireWorldUnitInputFingerprints(const RuntimePlanSnapshot& snapshot) {
    for (const auto& unit : snapshot.Units()) {
        Require(unit->Fingerprint() == MakePlanUnitFingerprint(unit->Id(), unit->Revision(), unit->Version(),
                    unit->Commands(), unit->Validation(), unit->Publication()),
                "World plan fingerprint must describe its retained package and publication inputs.");
    }
}

void RequireStableBindingSnapshots(WorldManager& worlds) {
    auto first = worlds.BuildRuntimePlanSnapshot();
    Require(first.IsSuccess(), "Could not capture resident binding snapshot.");
    RequireWorldUnitInputFingerprints(*first.Value());
    for (unsigned attempt = 0; attempt != 3; ++attempt) {
        auto next = worlds.BuildRuntimePlanSnapshot();
        Require(next && next.Value()->Units().size() == first.Value()->Units().size() &&
                    next.Value()->Relations() == first.Value()->Relations(),
                "Unchanged bindings changed the snapshot topology.");
        RequireWorldUnitInputFingerprints(*next.Value());
        for (std::size_t index = 0; index != first.Value()->Units().size(); ++index) {
            const auto& before = first.Value()->Units()[index];
            const auto& after = next.Value()->Units()[index];
            Require(before->Id() == after->Id() && before->Revision() == after->Revision() &&
                        before->Version() == after->Version() && before->Fingerprint() == after->Fingerprint(),
                    "Unchanged HostPort/Launcher bindings rebuilt a base unit or advanced its revision.");
            Require(before->Publication() == after->Publication() &&
                        before->Commands().Edges == after->Commands().Edges,
                    "Repeated binding assembly accumulated metadata or upload edges.");
        }
    }
}

void TestHostPortRegistrationConnectionAndUpload() {
    TestHostPortEdgeSequenceBaseline();
    {
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(created.IsSuccess(), "HostPort index ledger failed");
        auto ledger = std::move(created).Value();
        const CommandPackageEdge edge{{{41, 2, 3}, 4}, {{51, 6, 7}, 8}, ExecutionEdgeKind::Dependency};
        const std::array<CommandPackageEdge, 2> pending{edge, edge};
        std::vector<CommandPackageEdge> edges;
        Require(world_test::AppendHostPortEdgesForTesting(edges, pending, ledger.get()).IsSuccess() &&
            edges == std::vector<CommandPackageEdge>{edge}, "budgeted HostPort edge append failed");
        const auto graph = BudgetSubsystemIndex(BudgetSubsystem::Graph);
        Require(ledger->Snapshot().Subsystems[graph].HighWaterBytes == 2 * sizeof(std::size_t) &&
            ledger->Snapshot().Global.ChargedBytes == 0, "HostPort fixed index charge/refund changed");
        ledger->CloseOrdinaryAdmission();
        Require(world_test::AppendHostPortEdgesForTesting(edges, {}, ledger.get()).IsSuccess() &&
            ledger->Snapshot().Global.ChargedBytes == 0, "empty pending attempted budget admission");
    }
    const auto installWorld = [](
                                  Runtime& runtime,
                                  WorldHandle world,
                                  ModuleGenerationOwner owner,
                                  ModuleDescriptorSnapshot descriptor,
                                  std::shared_ptr<const void> lifetime)
        -> Result<std::shared_ptr<const RuntimePlanSnapshot>> {
        auto candidate = runtime.Worlds.PrepareInstall(
            world,
            owner,
            runtime.ResourceApi(),
            descriptor,
            std::move(lifetime));
        if (!candidate) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(candidate.GetError());
        }
        auto plan = runtime.Worlds.BuildCandidatePlan(candidate.Value());
        if (!plan) {
            return plan;
        }
        runtime.Worlds.Commit(candidate.Value());
        runtime.Worlds.Retire(candidate.Value());
        return plan;
    };
    const auto installStatic = [](
                                   Runtime& runtime,
                                   ModuleGenerationOwner owner,
                                   ModuleDescriptorSnapshot descriptor,
                                   std::shared_ptr<const void> lifetime)
        -> Result<std::shared_ptr<const RuntimePlanSnapshot>> {
        auto candidate = runtime.Worlds.PrepareStaticInstall(
            owner,
            runtime.ResourceApi(),
            descriptor,
            std::move(lifetime));
        if (!candidate) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(candidate.GetError());
        }
        auto plan = runtime.Worlds.BuildCandidatePlan(candidate.Value());
        if (!plan) return plan;
        runtime.Worlds.Commit(candidate.Value());
        runtime.Worlds.Retire(candidate.Value());
        return plan;
    };

    Runtime runtime;
    const auto world = runtime.Worlds.CreateWorld(
        "HostPort.World", ValidationMode::Debug, WorldModuleMode::Manual);
    const auto providerModule = runtime.Modules.RegisterHostGeneration(
        "test.host_port.provider");
    const auto consumerModule = runtime.Modules.RegisterHostGeneration(
        "test.host_port.consumer");
    Require(world && providerModule && consumerModule,
            "Could not create Host Port World fixtures.");
    const ModuleGenerationOwner provider{providerModule.Value(), 1};
    const ModuleGenerationOwner consumer{consumerModule.Value(), 1};
    auto providerLifetime = std::make_shared<int>(11);
    auto consumerLifetime = std::make_shared<int>(12);
    auto providerPlan = installWorld(
        runtime,
        world.Value(),
        provider,
        MakeHostPortFixtureModule<false, true>(
            "test.host_port.provider"),
        providerLifetime);
    Require(static_cast<bool>(providerPlan),
            providerPlan ? "Host Port provider unexpectedly failed."
                         : "Host Port provider failed: " +
                               std::string(providerPlan.GetError().Code()));
    auto consumerCandidate = runtime.Worlds.PrepareInstall(world.Value(), consumer, runtime.ResourceApi(),
        MakeHostPortFixtureModule<false, false>(
            "test.host_port.consumer"),
        consumerLifetime);
    Require(consumerCandidate.IsSuccess(), "budgeted consumer candidate preparation failed");
    auto madeBudget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(madeBudget.IsSuccess(), "candidate scratch budget creation failed");
    auto scratchBudget = std::move(madeBudget).Value();
    const auto graphAccount = BudgetSubsystemIndex(BudgetSubsystem::Graph);
    const auto fillBytes = scratchBudget->Config().Subsystems[graphAccount].AdmissionLimit;
    auto filled = scratchBudget->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated, fillBytes, 1, {MakeTypeId("test.hostport.filler"), 1, 1}});
    Require(filled.IsSuccess(), "candidate budget filler failed");
    auto filler = std::move(filled).Value();
    Require(filler.Commit().IsSuccess(), "candidate budget filler commit failed");
    const auto priorPublication = runtime.Worlds.PublicationFingerprint();
    auto beforeDeniedSnapshot = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(beforeDeniedSnapshot.IsSuccess(), "Could not capture pre-rejection generation");
    auto denied = runtime.Worlds.BuildCandidatePlan(consumerCandidate.Value(), scratchBudget.get());
    Require(!denied && denied.GetError().Code() == "budget.admission_limit_exceeded" &&
        !runtime.Worlds.HasModuleBinding(world.Value(), consumer.Module) &&
        runtime.Worlds.PublicationFingerprint() == priorPublication &&
        scratchBudget->Snapshot().Global.ChargedBytes == fillBytes,
        "index budget rejection published a candidate, changed resident state or leaked reservation");
    auto afterDeniedSnapshot = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(afterDeniedSnapshot && afterDeniedSnapshot.Value()->Generation() ==
        beforeDeniedSnapshot.Value()->Generation() + 1,
        "structured candidate failure consumed a snapshot generation");
    const auto providerRuns = HostPortFixtureControl<false, true>::Runs.load();
    Require(runtime.Scheduling.Run(1).IsSuccess() && HostPortFixtureControl<false, true>::Runs > providerRuns,
        "HostPort index rejection stopped old provider callbacks");
    filler = {};
    auto connectedPlan = runtime.Worlds.BuildCandidatePlan(consumerCandidate.Value(), scratchBudget.get());
    Require(scratchBudget->Snapshot().Global.ChargedBytes == 0,
        "successful World plan retained HostPort index scratch budget");
    if (connectedPlan) {
        Require(runtime.Worlds.Commit(consumerCandidate.Value()).IsSuccess(), "recovered HostPort candidate commit failed");
        runtime.Worlds.Retire(consumerCandidate.Value());
    }
    Require(static_cast<bool>(connectedPlan),
            connectedPlan ? "Host Port consumer unexpectedly failed."
                          : "Host Port consumer failed: " +
                                std::string(connectedPlan.GetError().Code()));
    const auto worldUnit = std::find_if(
        connectedPlan.Value()->Units().begin(),
        connectedPlan.Value()->Units().end(),
        [&](const auto& unit) {
            return unit != nullptr && unit->Id() ==
                                          runtime.Worlds.PlanUnitOf(
                                              world.Value());
        });
    Require(worldUnit != connectedPlan.Value()->Units().end(),
            "The Host Port World plan unit is missing.");
    const auto& bindings = (*worldUnit)->Publication().HostPorts;
    Require(bindings.size() == 1 && bindings.front().Port ==
                                         HostPortFixtureType &&
                bindings.front().Provider == provider &&
                bindings.front().Consumer == consumer &&
                bindings.front().ProviderLifetime == providerLifetime &&
                bindings.front().ConsumerLifetime == consumerLifetime,
            "Host Port publication metadata did not freeze both exact generations and lifetimes.");
    const auto diagnostic = CaptureSchedulerPlanUnitDiagnostic(**worldUnit, true);
    Require(
        diagnostic && diagnostic.Value().HostPorts.size() == 1 &&
            diagnostic.Value().HostPorts.front().PortIdentity ==
                bindings.front().PortIdentity &&
            diagnostic.Value().HostPorts.front().ConnectionIdentity ==
                bindings.front().ConnectionIdentity &&
            diagnostic.Value().HostPorts.front().Provider == provider &&
            diagnostic.Value().HostPorts.front().Consumer == consumer,
        "The Scheduler diagnostic snapshot omitted generation-pinned Host Port evidence.");
    const auto uploaded = std::find_if(
        (*worldUnit)->Commands().Edges.begin(),
        (*worldUnit)->Commands().Edges.end(),
        [&](const auto& edge) {
            return edge.Dependency.Origin.Host ==
                       HostPortFixtureControl<false, false>::LastHost &&
                   edge.Command.Origin.Host ==
                       HostPortFixtureControl<false, true>::LastHost;
        });
    Require(uploaded != (*worldUnit)->Commands().Edges.end(),
            "The consumer Host Port export was not uploaded before the provider boundary.");
    RequireStableBindingSnapshots(runtime.Worlds);

    abi::ModuleError activeError{};
    const auto providerApi =
        HostPortFixtureControl<false, true>::LastApi;
    Require(
        providerApi.Unregister(
            providerApi.Context,
            HostPortFixtureControl<false, true>::Port,
            &activeError) == 0 &&
            std::string_view(activeError.Code) ==
                "host_port.transaction_required",
        "A published Host Port registration changed outside RuntimeControl.");
    activeError = {};
    const auto consumerApi =
        HostPortFixtureControl<false, false>::LastApi;
    Require(
        consumerApi.Disconnect(
            consumerApi.Context,
            HostPortFixtureControl<false, false>::Connection,
            &activeError) == 0 &&
            std::string_view(activeError.Code) ==
                "host_port.transaction_required",
        "A published Host Port connection changed outside RuntimeControl.");

    auto ticket = runtime.Scheduling.SubmitPlan(connectedPlan.Value());
    Require(static_cast<bool>(ticket),
            "Scheduler rejected the Host Port candidate plan.");
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline &&
           runtime.Scheduling.QueryBuild(ticket.Value()).State ==
               ExecutionBuildState::Pending) {
        std::this_thread::yield();
    }
    Require(runtime.Scheduling.QueryBuild(ticket.Value()).State ==
                ExecutionBuildState::Ready,
            "Scheduler could not partition the Host Port upload edge.");
    runtime.Scheduling.CancelBuild(ticket.Value());

    HostPortOrderObservation worldOrder;
    const auto executePublished = [](Runtime& target, const std::shared_ptr<const RuntimePlanSnapshot>& plan) {
        auto next = target.Worlds.BuildRuntimePlanSnapshot(plan->Generation() + 1);
        Require(next.IsSuccess(), "Host Port execution snapshot rebuild failed");
        auto published = target.Scheduling.SubmitPlan(next.Value());
        Require(published.IsSuccess(), published ? "Host Port execution plan unexpectedly failed" :
            "Host Port execution plan submission failed: " + std::string(published.GetError().Code()));
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (target.Scheduling.QueryBuild(published.Value()).State == ExecutionBuildState::Pending &&
            std::chrono::steady_clock::now() < until) std::this_thread::yield();
        Require(target.Scheduling.QueryBuild(published.Value()).State == ExecutionBuildState::Ready &&
            target.Scheduling.QueuePublication(published.Value()), "Host Port execution plan publication failed");
        auto result = target.Scheduling.Run(3);
        target.Scheduling.DrainRetiredPublications();
        return result;
    };
    HostPortFixtureControl<false, true>::Order = &worldOrder;
    HostPortFixtureControl<false, false>::Order = &worldOrder;
    const auto worldExecuted = executePublished(runtime, connectedPlan.Value());
    HostPortFixtureControl<false, true>::Order = nullptr;
    HostPortFixtureControl<false, false>::Order = nullptr;
    Require(worldExecuted && worldOrder.Uploads == 3 && worldOrder.Receives == 3 &&
        worldOrder.OutOfOrder == 0 && worldOrder.Stage == 0,
        "The World Host Port upload did not execute before its provider in every Epoch");

    Runtime missing;
    const auto missingWorld = missing.Worlds.CreateWorld(
        "HostPort.Missing", ValidationMode::Debug, WorldModuleMode::Manual);
    const auto missingConsumerModule =
        missing.Modules.RegisterHostGeneration(
            "test.host_port.missing_consumer");
    Require(missingWorld && missingConsumerModule,
            "Could not create missing-provider Host Port fixtures.");
    auto missingCandidate = missing.Worlds.PrepareInstall(
        missingWorld.Value(),
        ModuleGenerationOwner{missingConsumerModule.Value(), 1},
        missing.ResourceApi(),
        MakeHostPortFixtureModule<false, false>(
            "test.host_port.missing_consumer"),
        std::make_shared<int>(13));
    Require(static_cast<bool>(missingCandidate),
            "The missing-provider fixture failed before candidate proof.");
    auto rejected = missing.Worlds.BuildCandidatePlan(
        missingCandidate.Value());
    Require(!rejected && rejected.GetError().Code() ==
                             "host_port.provider_missing",
            "A missing Host Port provider did not fail closed during candidate proof.");
    missing.Worlds.Cancel(missingCandidate.Value());
    Require(!missing.Worlds.HasModuleBinding(
                missingWorld.Value(), missingConsumerModule.Value()),
            "A rejected Host Port candidate changed the active World binding.");

    Runtime mismatch;
    const auto mismatchWorld = mismatch.Worlds.CreateWorld(
        "HostPort.Mismatch", ValidationMode::Debug, WorldModuleMode::Manual);
    const auto mismatchProviderModule =
        mismatch.Modules.RegisterHostGeneration(
            "test.host_port.mismatch_provider");
    const auto mismatchConsumerModule =
        mismatch.Modules.RegisterHostGeneration(
            "test.host_port.mismatch_consumer");
    Require(mismatchWorld && mismatchProviderModule && mismatchConsumerModule,
            "Could not create Host Port contract mismatch fixtures.");
    Require(static_cast<bool>(installWorld(
                mismatch,
                mismatchWorld.Value(),
                ModuleGenerationOwner{mismatchProviderModule.Value(), 1},
                MakeHostPortFixtureModule<false, true>(
                    "test.host_port.mismatch_provider"),
                std::make_shared<int>(31))),
            "Could not install the Host Port mismatch provider.");
    auto mismatchCandidate = mismatch.Worlds.PrepareInstall(
        mismatchWorld.Value(),
        ModuleGenerationOwner{mismatchConsumerModule.Value(), 1},
        mismatch.ResourceApi(),
        MakeHostPortFixtureModule<false, false, 0, 1>(
            "test.host_port.mismatch_consumer"),
        std::make_shared<int>(32));
    Require(static_cast<bool>(mismatchCandidate),
            "The mismatch fixture failed before final contract proof.");
    auto mismatchPlan = mismatch.Worlds.BuildCandidatePlan(
        mismatchCandidate.Value());
    Require(
        !mismatchPlan &&
            mismatchPlan.GetError().Code() == "host_port.contract_mismatch",
        "An incompatible Host Port contract was mistaken for a missing provider.");
    mismatch.Worlds.Cancel(mismatchCandidate.Value());

    Runtime multiple;
    const auto multipleWorld = multiple.Worlds.CreateWorld(
        "HostPort.Multiple", ValidationMode::Debug, WorldModuleMode::Manual);
    const auto multipleProviderModule =
        multiple.Modules.RegisterHostGeneration(
            "test.host_port.single_provider");
    const auto multipleConsumerModule =
        multiple.Modules.RegisterHostGeneration(
            "test.host_port.multiple_consumers");
    Require(multipleWorld && multipleProviderModule && multipleConsumerModule,
            "Could not create Host Port multiplicity fixtures.");
    Require(static_cast<bool>(installWorld(
                multiple,
                multipleWorld.Value(),
                ModuleGenerationOwner{multipleProviderModule.Value(), 1},
                MakeHostPortFixtureModule<false, true>(
                    "test.host_port.single_provider"),
                std::make_shared<int>(41))),
            "Could not install the single-consumer Host Port provider.");
    auto multipleDescriptor = MakeHostPortFixtureModule<false, false>(
        "test.host_port.multiple_consumers");
    auto secondaryDescriptor =
        MakeHostPortFixtureModule<false, false, 1>(
            "test.host_port.multiple_consumers.secondary");
    multipleDescriptor.Controls.push_back(
        std::move(secondaryDescriptor.Controls.front()));
    multipleDescriptor.RequiredHostPorts.push_back(
        std::move(secondaryDescriptor.RequiredHostPorts.front()));
    auto multipleCandidate = multiple.Worlds.PrepareInstall(
        multipleWorld.Value(),
        ModuleGenerationOwner{multipleConsumerModule.Value(), 1},
        multiple.ResourceApi(),
        std::move(multipleDescriptor),
        std::make_shared<int>(42));
    Require(static_cast<bool>(multipleCandidate),
            "The multiplicity fixture failed before final connection proof.");
    auto multiplePlan = multiple.Worlds.BuildCandidatePlan(
        multipleCandidate.Value());
    Require(
        !multiplePlan &&
            multiplePlan.GetError().Code() ==
                "host_port.multiplicity_exceeded",
        "A single-consumer Host Port accepted two consumers.");
    multiple.Worlds.Cancel(multipleCandidate.Value());

    Runtime cancelled;
    const auto cancelledWorld = cancelled.Worlds.CreateWorld(
        "HostPort.Cancelled", ValidationMode::Debug, WorldModuleMode::Manual);
    const auto cancelledModule = cancelled.Modules.RegisterHostGeneration(
        "test.host_port.cancelled");
    Require(cancelledWorld && cancelledModule,
            "Could not create the cancelled Host Port fixture.");
    auto cancelledLifetime = std::make_shared<int>(51);
    std::weak_ptr<int> cancelledLifetimeProbe = cancelledLifetime;
    auto cancelledCandidate = cancelled.Worlds.PrepareInstall(
        cancelledWorld.Value(),
        ModuleGenerationOwner{cancelledModule.Value(), 1},
        cancelled.ResourceApi(),
        MakeHostPortFixtureModule<false, true>(
            "test.host_port.cancelled"),
        cancelledLifetime);
    Require(static_cast<bool>(cancelledCandidate),
            "Could not stage the cancelled Host Port fixture.");
    auto cancelledSnapshot = cancelled.Worlds.BuildCandidatePlan(cancelledCandidate.Value());
    Require(cancelledSnapshot.IsSuccess(), "Could not complete the cancelled candidate snapshot");
    cancelledLifetime.reset();
    Require(!cancelledLifetimeProbe.expired(),
            "A staged Host Port did not retain its module generation.");
    cancelled.Worlds.Cancel(cancelledCandidate.Value());
    Require(!cancelledLifetimeProbe.expired(),
            "Cancel released code still owned by a complete candidate snapshot");
    cancelledSnapshot.Value().reset();
    Require(cancelledLifetimeProbe.expired(),
            "Releasing the cancelled candidate snapshot leaked its generation lifetime.");

    Runtime staticRuntime;
    const auto staticProviderModule =
        staticRuntime.Modules.RegisterHostGeneration(
            "test.host_port.static_provider");
    const auto staticConsumerModule =
        staticRuntime.Modules.RegisterHostGeneration(
            "test.host_port.static_consumer");
    Require(staticProviderModule && staticConsumerModule,
            "Could not create Static Host Port fixtures.");
    const ModuleGenerationOwner staticProvider{
        staticProviderModule.Value(), 1};
    const ModuleGenerationOwner staticConsumer{
        staticConsumerModule.Value(), 1};
    Require(static_cast<bool>(installStatic(
                staticRuntime,
                staticProvider,
                MakeHostPortFixtureModule<true, true>(
                    "test.host_port.static_provider"),
                std::make_shared<int>(21))),
            "Could not install the Static Host Port provider.");
    auto staticPlan = installStatic(
        staticRuntime,
        staticConsumer,
        MakeHostPortFixtureModule<true, false>(
            "test.host_port.static_consumer"),
        std::make_shared<int>(22));
    Require(static_cast<bool>(staticPlan),
            staticPlan ? "Static Host Port unexpectedly failed."
                       : "Static Host Port failed: " +
                             std::string(staticPlan.GetError().Code()));
    const auto staticBindings = std::accumulate(
        staticPlan.Value()->Units().begin(),
        staticPlan.Value()->Units().end(),
        std::size_t{0},
        [](std::size_t count, const auto& unit) {
            return count + (unit == nullptr
                                ? 0
                                : unit->Publication().HostPorts.size());
        });
    Require(staticBindings == 2,
            "A cross-unit Static Host Port connection was not retained by both plan units.");
    const auto related = std::find_if(
        staticPlan.Value()->Relations().begin(),
        staticPlan.Value()->Relations().end(),
        [](const auto& relation) {
            return relation.Kind == RuntimePlanRelationKind::Dependency;
        });
    Require(related != staticPlan.Value()->Relations().end(),
            "A cross-unit Static Host Port did not create publication coupling.");
    RequireStableBindingSnapshots(staticRuntime.Worlds);
    auto staticTicket = staticRuntime.Scheduling.SubmitPlan(staticPlan.Value());
    Require(static_cast<bool>(staticTicket),
            "Scheduler rejected the cross-unit Static Host Port upload.");
    const auto staticDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < staticDeadline &&
           staticRuntime.Scheduling.QueryBuild(staticTicket.Value()).State ==
               ExecutionBuildState::Pending) {
        std::this_thread::yield();
    }
    Require(
        staticRuntime.Scheduling.QueryBuild(staticTicket.Value()).State ==
            ExecutionBuildState::Ready,
        "Scheduler could not build the cross-unit Static Host Port upload.");
    staticRuntime.Scheduling.CancelBuild(staticTicket.Value());

    HostPortOrderObservation staticOrder;
    HostPortFixtureControl<true, true>::Order = &staticOrder;
    HostPortFixtureControl<true, false>::Order = &staticOrder;
    const auto staticExecuted = executePublished(staticRuntime, staticPlan.Value());
    HostPortFixtureControl<true, true>::Order = nullptr;
    HostPortFixtureControl<true, false>::Order = nullptr;
    Require(staticExecuted && staticOrder.Uploads == 3 && staticOrder.Receives == 3 &&
        staticOrder.OutOfOrder == 0 && staticOrder.Stage == 0,
        "The cross-unit Static Host Port upload did not execute before its provider in every Epoch");
    std::cout << "Host Port actual upload order: World=3/3 Static=3/3 out_of_order=0\n";
}

void TestHostPortPublicationSealAvoidsBoundaryMutex() {
    Runtime runtime;
    const auto world = runtime.Worlds.CreateWorld(
        "HostPort.Seal", ValidationMode::Debug, WorldModuleMode::Manual);
    const auto module = runtime.Modules.RegisterHostGeneration(
        "test.host_port.seal");
    Require(world && module, "Could not create Host Port seal fixtures.");

    auto candidate = runtime.Worlds.PrepareInstall(
        world.Value(),
        ModuleGenerationOwner{module.Value(), 1},
        runtime.ResourceApi(),
        MakeHostPortFixtureModule<false, true>("test.host_port.seal"),
        std::make_shared<int>(61));
    Require(static_cast<bool>(candidate),
            "Could not stage the Host Port seal fixture.");
    const auto api = HostPortFixtureControl<false, true>::LastApi;
    Require(api.Unregister != nullptr,
            "The Host Port seal fixture did not receive a host API.");

    HostPortMutexInterleave sealInterleave;
    ActiveHostPortMutexInterleave.store(
        &sealInterleave, std::memory_order_release);
    world_test::SetHostPortMutationLockedHook(
        &PauseHostPortMutationWithLock);
    world_test::SetHostPortSealAttemptHook(&ObserveHostPortSealAttempt);
    abi::ModuleError mutationError{};
    std::thread mutation([&] {
        api.Unregister(
            api.Context,
            abi::HostPortIdentity{
                std::numeric_limits<std::uint32_t>::max() - 1, 1},
            &mutationError);
    });
    const auto mutationDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sealInterleave.MutationEntered.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < mutationDeadline) {
        std::this_thread::yield();
    }
    const bool mutationEntered =
        sealInterleave.MutationEntered.load(std::memory_order_acquire);

    std::atomic<bool> preflightDone{false};
    std::atomic<bool> preflightSucceeded{false};
    std::thread preflight([&] {
        auto result = runtime.Worlds.PreflightReplacement(candidate.Value());
        preflightSucceeded.store(
            static_cast<bool>(result), std::memory_order_release);
        preflightDone.store(true, std::memory_order_release);
    });
    const auto sealDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sealInterleave.SealAttempted.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < sealDeadline) {
        std::this_thread::yield();
    }
    const bool sealAttempted =
        sealInterleave.SealAttempted.load(std::memory_order_acquire);
    const bool preflightWaited =
        !preflightDone.load(std::memory_order_acquire);
    sealInterleave.ReleaseMutation.store(true, std::memory_order_release);
    mutation.join();
    preflight.join();
    world_test::SetHostPortMutationLockedHook(nullptr);
    world_test::SetHostPortSealAttemptHook(nullptr);
    ActiveHostPortMutexInterleave.store(nullptr, std::memory_order_release);
    Require(mutationEntered && sealAttempted && preflightWaited &&
                preflightSucceeded.load(std::memory_order_acquire),
            "Host Port preflight did not serialize mutation before sealing.");
    Require(std::string_view(mutationError.Code) ==
                "host_port.registration_stale",
            "The pre-seal mutation fixture did not retain its expected result.");

    auto plan = runtime.Worlds.BuildCandidatePlan(candidate.Value());
    Require(static_cast<bool>(plan),
            plan ? "Host Port sealed plan unexpectedly failed."
                 : "Host Port sealed plan failed: " + std::string(plan.GetError().Code()));

    HostPortMutexInterleave commitInterleave;
    ActiveHostPortMutexInterleave.store(
        &commitInterleave, std::memory_order_release);
    world_test::SetHostPortMutationLockedHook(
        &PauseHostPortMutationWithLock);
    abi::ModuleError activeMutationError{};
    std::thread activeMutation([&] {
        api.Unregister(
            api.Context,
            abi::HostPortIdentity{
                std::numeric_limits<std::uint32_t>::max() - 1, 1},
            &activeMutationError);
    });
    const auto activeMutationDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!commitInterleave.MutationEntered.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < activeMutationDeadline) {
        std::this_thread::yield();
    }
    const bool activeMutationEntered =
        commitInterleave.MutationEntered.load(std::memory_order_acquire);

    std::atomic<bool> commitDone{false};
    std::thread commit([&] {
        runtime.Worlds.Commit(candidate.Value());
        commitDone.store(true, std::memory_order_release);
    });
    const auto commitDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!commitDone.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < commitDeadline) {
        std::this_thread::yield();
    }
    const bool commitDidNotWait = commitDone.load(std::memory_order_acquire);
    commitInterleave.ReleaseMutation.store(true, std::memory_order_release);
    activeMutation.join();
    commit.join();
    world_test::SetHostPortMutationLockedHook(nullptr);
    ActiveHostPortMutexInterleave.store(nullptr, std::memory_order_release);

    Require(activeMutationEntered && commitDidNotWait,
            "Epoch publication waited for the Host Port mutation mutex.");
    Require(std::string_view(activeMutationError.Code) ==
                "host_port.transaction_required",
            "A sealed Host Port accepted mutation during publication.");
    runtime.Worlds.Retire(candidate.Value());
}

void TestLauncherBindingTransactionAndGenerationRetirement() {
    LauncherFixture::Constructed = 0;
    LauncherFixture::Destroyed = 0;
    LauncherFixture::Quiesced = 0;
    LauncherFixture::Binds = 0;
    LauncherFixture::Runs = 0;
    LauncherFixture::Port = {};
    LauncherFixture::FailQuiesce.store(false, std::memory_order_release);
    LauncherControlFixture::Constructed = 0;
    LauncherControlFixture::Destroyed = 0;
    LauncherControlFixture::Quiesced = 0;
    LauncherControlFixture::Binds = 0;
    LauncherControlFixture::Runs = 0;
    LauncherControlFixture::Connection = {};
    LauncherControlFixture::LastBinding = {};
    LauncherControlFixture::LastWorld = {};
    LauncherControlFixture::FailConstruction.store(
        false, std::memory_order_release);

    Runtime runtime;
    const auto worldA = runtime.Worlds.CreateWorld(
        "Launcher.WorldA", ValidationMode::Safe, WorldModuleMode::Manual);
    const auto worldB = runtime.Worlds.CreateWorld(
        "Launcher.WorldB", ValidationMode::Safe, WorldModuleMode::Manual);
    const auto module = runtime.Modules.RegisterHostGeneration(
        "test.launcher.binding");
    Require(worldA && worldB && module,
            "Could not create Launcher Binding fixtures.");
    const ModuleGenerationOwner owner1{module.Value(), 1};
    const ModuleGenerationOwner owner2{module.Value(), 2};
    const auto descriptor = MakeLauncherFixtureModule(
        "test.launcher.binding");
    const auto resources = runtime.ResourceApi();
    auto lifetime1 = std::make_shared<int>(1);
    std::weak_ptr<const void> retiredLifetime = lifetime1;

    const auto launcherEvidence = [](const RuntimePlanSnapshot& plan) {
        std::vector<RuntimePlanLauncherBinding> result;
        for (const auto& unit : plan.Units()) {
            result.insert(
                result.end(),
                unit->Publication().LauncherBindings.begin(),
                unit->Publication().LauncherBindings.end());
        }
        return result;
    };

    auto installedA = runtime.Worlds.PrepareInstall(
        worldA.Value(), owner1, resources, descriptor, lifetime1);
    Require(static_cast<bool>(installedA),
            installedA ? "Could not stage Launcher World A."
                       : "Could not stage Launcher World A: " +
                             std::string(installedA.GetError().Code()));
    auto planA = runtime.Worlds.BuildCandidatePlan(installedA.Value());
    Require(static_cast<bool>(planA),
            planA ? "Could not build Launcher World A."
                  : "Could not build Launcher World A: " +
                        std::string(planA.GetError().Code()));
    auto evidenceA = launcherEvidence(*planA.Value());
    Require(evidenceA.size() == 2 &&
                evidenceA[0].BindingIdentity ==
                    evidenceA[1].BindingIdentity &&
                evidenceA[0].Owner == owner1 &&
                evidenceA[0].World == worldA.Value() &&
                evidenceA[0].LauncherUnit ==
                    runtime.Worlds.StaticPlanUnitOf(module.Value()) &&
                evidenceA[0].WorldUnit ==
                    runtime.Worlds.PlanUnitOf(worldA.Value()),
            "The first Launcher Binding was not frozen in both plan units.");
    const auto conflictingSource = std::find_if(
        planA.Value()->Units().begin(),
        planA.Value()->Units().end(),
        [](const auto& unit) {
            return !unit->Publication().LauncherBindings.empty();
        });
    Require(conflictingSource != planA.Value()->Units().end(),
            "The Launcher plan did not expose a conflict-test unit.");
    auto conflictingCommands = (*conflictingSource)->Commands();
    auto conflictingPublication = (*conflictingSource)->Publication();
    auto conflictingBinding = conflictingPublication.LauncherBindings.front();
    ++conflictingBinding.Revision;
    conflictingPublication.LauncherBindings.push_back(conflictingBinding);
    const auto conflictingFingerprint = MakePlanUnitFingerprint(
        (*conflictingSource)->Id(),
        (*conflictingSource)->Revision(),
        (*conflictingSource)->Version(),
        conflictingCommands,
        (*conflictingSource)->Validation(),
        conflictingPublication);
    const auto conflictingUnit = RuntimePlanUnit::Create(
        (*conflictingSource)->Id(),
        (*conflictingSource)->Revision(),
        conflictingFingerprint,
        (*conflictingSource)->Version(),
        (*conflictingSource)->PrimaryScope(),
        std::move(conflictingCommands),
        (*conflictingSource)->Validation(),
        std::move(conflictingPublication));
    Require(!conflictingUnit &&
                conflictingUnit.GetError().Code() ==
                    "scheduler.plan_launcher_binding_conflict",
            "Conflicting Launcher Binding metadata was not rejected.");
    conflictingBinding.CodeLifetime.reset();
    runtime.Worlds.Commit(installedA.Value());
    runtime.Worlds.Retire(installedA.Value());
    Require(LauncherFixture::Constructed == 1 &&
                LauncherControlFixture::Constructed == 1 &&
                LauncherControlFixture::LastWorld == worldA.Value(),
            "The first World did not create one Launcher and one paired Control.");
    RequireStableBindingSnapshots(runtime.Worlds);

    auto cancelledB = runtime.Worlds.PrepareInstall(
        worldB.Value(), owner1, resources, descriptor, lifetime1);
    Require(cancelledB &&
                runtime.Worlds.BuildCandidatePlan(cancelledB.Value()),
            "Could not stage the cancelled Launcher World B transaction.");
    runtime.Worlds.Cancel(cancelledB.Value());
    Require(LauncherFixture::Constructed == 1 &&
                LauncherFixture::Destroyed == 0 &&
                LauncherControlFixture::Constructed == 2 &&
                LauncherControlFixture::Destroyed == 1 &&
                runtime.Worlds.HasModuleBinding(worldA.Value(), owner1) &&
                !runtime.Worlds.HasModuleBinding(worldB.Value(), owner1),
            "Cancelling a second World changed the active Launcher topology.");

    auto installedB = runtime.Worlds.PrepareInstall(
        worldB.Value(), owner1, resources, descriptor, lifetime1);
    Require(static_cast<bool>(installedB),
            installedB ? "Could not restage Launcher World B."
                       : "Could not restage Launcher World B: " +
                             std::string(installedB.GetError().Code()));
    auto planB = runtime.Worlds.BuildCandidatePlan(installedB.Value());
    Require(static_cast<bool>(planB),
            planB ? "Could not build Launcher World B."
                  : "Could not build Launcher World B: " +
                        std::string(planB.GetError().Code()));
    runtime.Worlds.Commit(installedB.Value());
    runtime.Worlds.Retire(installedB.Value());
    auto evidenceB = launcherEvidence(*planB.Value());
    std::vector<std::uint64_t> bindingIds;
    for (const auto& binding : evidenceB) {
        if (std::find(
                bindingIds.begin(), bindingIds.end(),
                binding.BindingIdentity) == bindingIds.end()) {
            bindingIds.push_back(binding.BindingIdentity);
        }
    }
    Require(LauncherFixture::Constructed == 1 &&
                LauncherControlFixture::Constructed == 3 &&
                bindingIds.size() == 2,
            "One Launcher was not shared by two independent World bindings.");

    Require(runtime.Worlds.RequestPause(
                worldB.Value(), "test.launcher_pause", "Pause fixture.") &&
                (runtime.Worlds.FinalizePauses(), true),
            "Could not pause the second Launcher World.");
    const auto pausedSnapshot = runtime.Worlds.DiagnosticSnapshot();
    const auto pausedWorld = std::find_if(
        pausedSnapshot.Worlds.begin(), pausedSnapshot.Worlds.end(),
        [&](const auto& item) { return item.Handle == worldB.Value(); });
    Require(pausedSnapshot.Complete &&
                pausedSnapshot.LauncherInstanceCount == 1 &&
                pausedSnapshot.LauncherBindings.size() == 2 &&
                pausedWorld != pausedSnapshot.Worlds.end() &&
                pausedWorld->LauncherBindings.size() == 1 &&
                pausedWorld->LauncherBindings.front().View.State ==
                    abi::LauncherBindingState::Paused &&
                runtime.Worlds.Resume(worldB.Value()),
            "Pause/resume did not preserve the shared Launcher or expose its Binding state.");
    const auto resumedSnapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(std::all_of(
                resumedSnapshot.LauncherBindings.begin(),
                resumedSnapshot.LauncherBindings.end(),
                [](const auto& binding) {
                    return binding.View.State ==
                           abi::LauncherBindingState::Active;
                }),
            "Resume did not restore all affected Launcher Binding states.");

    Require(runtime.Worlds.RequestPause(worldB.Value(),
                "test.launcher_scope_hold", "Pause the runtime-held scope.") &&
                (runtime.Worlds.FinalizePauses(), true),
            "Could not pause the runtime-held Launcher scope.");
    const std::array releasedScopes{worldB.Value()};
    runtime.Worlds.ResumeChangeScopesAtEpochBoundary(releasedScopes);
    const auto releasedSnapshot = runtime.Worlds.DiagnosticSnapshot();
    const bool bindingsResumed = std::all_of(
        releasedSnapshot.LauncherBindings.begin(), releasedSnapshot.LauncherBindings.end(),
        [](const auto& binding) { return binding.View.State == abi::LauncherBindingState::Active; });
    std::cout << "Runtime scope resume: runnable=" << runtime.Worlds.IsRunnable(worldB.Value())
              << " launcher_bindings_active=" << bindingsResumed << '\n';
    Require(runtime.Worlds.IsRunnable(worldB.Value()) && bindingsResumed &&
                releasedSnapshot.LauncherBindings.size() == 2,
        "Runtime scope restoration left a runnable World's Launcher binding paused");

    auto uninstalledA = runtime.Worlds.PrepareUninstall(
        worldA.Value(), owner1);
    Require(static_cast<bool>(uninstalledA),
            uninstalledA ? "Could not stage Launcher World A uninstall."
                         : "Could not stage Launcher World A uninstall: " +
                               std::string(uninstalledA.GetError().Code()));
    auto planWithoutA = runtime.Worlds.BuildCandidatePlan(
        uninstalledA.Value());
    Require(static_cast<bool>(planWithoutA),
            planWithoutA ? "Could not build Launcher World A uninstall."
                         : "Could not build Launcher World A uninstall: " +
                               std::string(planWithoutA.GetError().Code()));
    runtime.Worlds.Commit(uninstalledA.Value());
    runtime.Worlds.Retire(uninstalledA.Value());
    auto evidenceWithoutA = launcherEvidence(*planWithoutA.Value());
    Require(LauncherFixture::Destroyed == 0 &&
                runtime.Worlds.HasModuleBinding(worldB.Value(), owner1) &&
                std::all_of(
                    evidenceWithoutA.begin(), evidenceWithoutA.end(),
                    [&](const auto& binding) {
                        return binding.World == worldB.Value();
                    }),
            "Removing one World retired the shared Launcher or retained its binding.");

    auto objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(owner1);
    Require(static_cast<bool>(objectQuiesce),
            "Could not quiesce the resident Launcher generation.");
    auto captured =
        runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
            objectQuiesce.Value());
    Require(captured &&
                captured.Value().StaticLaunchers.contains(LauncherFixtureType) &&
                captured.Value().Worlds.size() == 1 &&
                captured.Value().Worlds.front().Handle == worldB.Value(),
            "The Launcher generation snapshot did not preserve static and World scopes.");

    auto lifetime2 = std::make_shared<int>(2);
    auto replacement = runtime.Worlds.PrepareReplacement(
        owner1,
        owner2,
        resources,
        descriptor,
        captured.Value(),
        std::move(objectQuiesce).Value(),
        lifetime2);
    Require(static_cast<bool>(replacement),
            replacement ? "Could not stage Launcher generation replacement."
                        : "Could not stage Launcher generation replacement: " +
                              std::string(replacement.GetError().Code()));
    auto replacementPlan = runtime.Worlds.BuildCandidatePlan(
        replacement.Value());
    Require(static_cast<bool>(replacementPlan),
            replacementPlan ? "Could not build Launcher generation replacement."
                            : "Could not build Launcher generation replacement: " +
                                  std::string(replacementPlan.GetError().Code()));
    runtime.Worlds.Commit(replacement.Value());
    lifetime1.reset();
    evidenceA.clear();
    evidenceB.clear();
    evidenceWithoutA.clear();
    planA.Value().reset();
    planB.Value().reset();
    planWithoutA.Value().reset();
    Require(!retiredLifetime.expired() &&
                runtime.Worlds.ModuleBindingOwner(
                    worldB.Value(), module.Value()) == owner2,
            "Launcher replacement released the old generation before retirement.");
    runtime.Worlds.Retire(replacement.Value());
    Require(retiredLifetime.expired(),
            "Launcher retirement retained the old Binding, Control, Port, or plan lifetime.");

    auto active = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(static_cast<bool>(active),
            active ? "Could not inspect the replacement Launcher plan."
                   : "Could not inspect the replacement Launcher plan: " +
                         std::string(active.GetError().Code()));
    const auto activeEvidence = launcherEvidence(*active.Value());
    Require(!activeEvidence.empty() &&
                std::all_of(
                    activeEvidence.begin(), activeEvidence.end(),
                    [&](const auto& binding) {
                        return binding.Owner == owner2 &&
                               binding.World == worldB.Value();
                    }) &&
                LauncherFixture::Constructed == 2 &&
                LauncherFixture::Destroyed == 1,
            "The replacement Launcher Binding did not publish the new generation exactly once.");

    auto finalUninstall = runtime.Worlds.PrepareUninstall(
        worldB.Value(), owner2);
    Require(static_cast<bool>(finalUninstall),
            finalUninstall
                ? "Could not stage the final Launcher uninstall."
                : "Could not stage the final Launcher uninstall: " +
                      std::string(finalUninstall.GetError().Code()));
    auto finalPlan = runtime.Worlds.BuildCandidatePlan(finalUninstall.Value());
    Require(static_cast<bool>(finalPlan),
            finalPlan ? "Could not build the final Launcher uninstall."
                      : "Could not build the final Launcher uninstall: " +
                            std::string(finalPlan.GetError().Code()));
    runtime.Worlds.Commit(finalUninstall.Value());
    runtime.Worlds.Retire(finalUninstall.Value());
    const auto retiredSnapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(retiredSnapshot.Complete &&
                retiredSnapshot.LauncherInstanceCount == 0 &&
                retiredSnapshot.LauncherBindings.empty() &&
                !runtime.Worlds.HasModuleBinding(worldB.Value(), owner2) &&
                LauncherFixture::Destroyed == 2,
            "The final Launcher Binding did not retire its OnDemand static instance.");

    {
        Runtime requiredRuntime;
        const auto requiredWorld = requiredRuntime.Worlds.CreateWorld(
            "Launcher.RequiredFailure",
            ValidationMode::Safe,
            WorldModuleMode::Manual);
        const auto requiredModule =
            requiredRuntime.Modules.RegisterHostGeneration(
                "test.launcher.required_failure");
        Require(requiredWorld && requiredModule,
                "Could not create the required Launcher failure fixture.");
        LauncherControlFixture::FailConstruction.store(
            true, std::memory_order_release);
        auto requiredDescriptor = MakeLauncherFixtureModule(
            "test.launcher.required_failure");
        auto required = requiredRuntime.Worlds.PrepareInstall(
            requiredWorld.Value(),
            ModuleGenerationOwner{requiredModule.Value(), 1},
            requiredRuntime.ResourceApi(),
            requiredDescriptor,
            std::make_shared<int>(31));
        Require(!required,
                "A Required Launcher Control construction failure was ignored.");
    }
    {
        Runtime optionalRuntime;
        const auto optionalWorld = optionalRuntime.Worlds.CreateWorld(
            "Launcher.OptionalFailure",
            ValidationMode::Safe,
            WorldModuleMode::Manual);
        const auto optionalModule =
            optionalRuntime.Modules.RegisterHostGeneration(
                "test.launcher.optional_failure");
        Require(optionalWorld && optionalModule,
                "Could not create the optional Launcher failure fixture.");
        auto optionalDescriptor = MakeLauncherFixtureModule(
            "test.launcher.optional_failure");
        optionalDescriptor.RequiredHostPorts.front().Policy =
            abi::LauncherBindingPolicy::Optional;
        auto optional = optionalRuntime.Worlds.PrepareInstall(
            optionalWorld.Value(),
            ModuleGenerationOwner{optionalModule.Value(), 1},
            optionalRuntime.ResourceApi(),
            optionalDescriptor,
            std::make_shared<int>(32));
        Require(static_cast<bool>(optional),
                optional
                    ? "Could not stage the optional Launcher failure."
                    : "Could not stage the optional Launcher failure: " +
                          std::string(optional.GetError().Code()));
        auto optionalPlan = optionalRuntime.Worlds.BuildCandidatePlan(
            optional.Value());
        Require(static_cast<bool>(optionalPlan),
                optionalPlan
                    ? "Could not build the optional Launcher failure plan."
                    : "Could not build the optional Launcher failure plan: " +
                          std::string(optionalPlan.GetError().Code()));
        optionalRuntime.Worlds.Commit(optional.Value());
        optionalRuntime.Worlds.Retire(optional.Value());
        const auto optionalSnapshot =
            optionalRuntime.Worlds.DiagnosticSnapshot();
        Require(optionalSnapshot.LauncherInstanceCount == 0 &&
                    optionalSnapshot.LauncherBindings.empty() &&
                    optionalRuntime.Events.Count(
                        "launcher.optional_binding_skipped") == 1,
                "An Optional Launcher failure retained a partial instance or lost its diagnostic.");
    }
    LauncherControlFixture::FailConstruction.store(
        false, std::memory_order_release);

    {
        Runtime destroyRuntime;
        const auto destroyWorld = destroyRuntime.Worlds.CreateWorld(
            "Launcher.DestroyBusy",
            ValidationMode::Safe,
            WorldModuleMode::Manual);
        const auto destroyModule =
            destroyRuntime.Modules.RegisterHostGeneration(
                "test.launcher.destroy_busy");
        Require(destroyWorld && destroyModule,
                "Could not create the Launcher destroy fixture.");
        const ModuleGenerationOwner destroyOwner{destroyModule.Value(), 1};
        const auto destroyDescriptor = MakeLauncherFixtureModule(
            "test.launcher.destroy_busy");
        auto destroyInstall = destroyRuntime.Worlds.PrepareInstall(
            destroyWorld.Value(),
            destroyOwner,
            destroyRuntime.ResourceApi(),
            destroyDescriptor,
            std::make_shared<int>(51));
        Require(destroyInstall &&
                    destroyRuntime.Worlds.BuildCandidatePlan(
                        destroyInstall.Value()),
                "Could not stage the Launcher destroy fixture.");
        destroyRuntime.Worlds.Commit(destroyInstall.Value());
        destroyRuntime.Worlds.Retire(destroyInstall.Value());
        Require(destroyRuntime.Worlds.RequestPause(
                    destroyWorld.Value(),
                    "test.launcher_destroy",
                    "Pause destroy fixture.") &&
                    (destroyRuntime.Worlds.FinalizePauses(), true),
                "Could not pause the Launcher destroy fixture.");
        LauncherFixture::FailQuiesce.store(
            true, std::memory_order_release);
        const auto rejectedDestroy = DestroyWorldCandidateForTest(
            destroyRuntime.Worlds, destroyWorld.Value());
        const auto retainedDestroy =
            destroyRuntime.Worlds.DiagnosticSnapshot();
        if (rejectedDestroy || rejectedDestroy.GetError().Code() != "world.destroy_quiesce_busy")
            std::cerr << "launcher rollback diagnostic: success=" << bool(rejectedDestroy)
                      << " code=" << (rejectedDestroy ? std::string_view{} : rejectedDestroy.GetError().Code()) << '\n';
        Require(!rejectedDestroy &&
                    rejectedDestroy.GetError().Code() ==
                        "world.destroy_quiesce_busy" &&
                    retainedDestroy.Worlds.size() == 1 &&
                    retainedDestroy.Worlds.front().State ==
                        WorldState::Paused &&
                    retainedDestroy.LauncherInstanceCount == 1 &&
                    retainedDestroy.LauncherBindings.size() == 1 &&
                    retainedDestroy.LauncherBindings.front().View.State ==
                        abi::LauncherBindingState::Paused,
                "A rejected Launcher quiesce did not restore its paused World and Binding.");
        LauncherFixture::FailQuiesce.store(
            false, std::memory_order_release);
        Require(DestroyWorldCandidateForTest(
                    destroyRuntime.Worlds, destroyWorld.Value()) &&
                    destroyRuntime.Worlds.DiagnosticSnapshot().Worlds.empty(),
                "The Launcher World did not destroy after quiescence recovered.");
    }
}

void TestLauncherMultiPairingActivationAndRollback() {
    LauncherFixture::Constructed = 0;
    LauncherFixture::Destroyed = 0;
    LauncherFixture::Quiesced = 0;
    LauncherFixture::Port = {};
    LauncherFixture::FailQuiesce.store(false, std::memory_order_release);
    LauncherControlFixture::Constructed = 0;
    LauncherControlFixture::Destroyed = 0;
    LauncherControlFixture::Quiesced = 0;
    LauncherControlFixture::Connection = {};
    LauncherControlFixture::FailConstruction.store(
        false, std::memory_order_release);
    LauncherFixtureTwo::Constructed = 0;
    LauncherFixtureTwo::Destroyed = 0;
    LauncherFixtureTwo::Quiesced = 0;
    LauncherFixtureTwo::Port = {};
    LauncherFixtureTwo::FailRestore.store(false, std::memory_order_release);
    LauncherControlFixtureTwo::Constructed = 0;
    LauncherControlFixtureTwo::Destroyed = 0;
    LauncherControlFixtureTwo::Quiesced = 0;
    LauncherControlFixtureTwo::Connection = {};

    Runtime runtime;
    const auto worldA = runtime.Worlds.CreateWorld(
        "Launcher.Multi.WorldA",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto worldB = runtime.Worlds.CreateWorld(
        "Launcher.Multi.WorldB",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto module = runtime.Modules.RegisterHostGeneration(
        "test.launcher.multi_pairing");
    Require(worldA && worldB && module,
            "Could not create multi-pairing Launcher fixtures.");
    const ModuleGenerationOwner owner1{module.Value(), 1};
    const ModuleGenerationOwner owner2{module.Value(), 2};
    auto descriptor = MakeLauncherFixtureModule(
        "test.launcher.multi_pairing");
    descriptor.Launchers.front().Activation =
        abi::LauncherActivation::AlwaysActive;
    AppendSecondLauncherFixture(
        descriptor, abi::LauncherActivation::OnDemand);
    const auto resources = runtime.ResourceApi();
    auto lifetime1 = std::make_shared<int>(101);

    auto staticInstall = runtime.Worlds.PrepareStaticInstall(
        owner1, resources, descriptor, lifetime1);
    Require(staticInstall &&
                runtime.Worlds.BuildCandidatePlan(staticInstall.Value()),
            "Could not stage the AlwaysActive static Launcher.");
    runtime.Worlds.Commit(staticInstall.Value());
    runtime.Worlds.Retire(staticInstall.Value());
    auto snapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(snapshot.LauncherInstanceCount == 1 &&
                snapshot.LauncherBindings.empty() &&
                LauncherFixture::Constructed == 1 &&
                LauncherFixtureTwo::Constructed == 0,
            "Static installation did not distinguish AlwaysActive and OnDemand Launchers.");

    auto installA = runtime.Worlds.PrepareInstall(
        worldA.Value(), owner1, resources, descriptor, lifetime1);
    Require(installA && runtime.Worlds.BuildCandidatePlan(installA.Value()),
            "Could not stage two Launcher pairings in World A.");
    runtime.Worlds.Commit(installA.Value());
    runtime.Worlds.Retire(installA.Value());
    auto installB = runtime.Worlds.PrepareInstall(
        worldB.Value(), owner1, resources, descriptor, lifetime1);
    Require(installB && runtime.Worlds.BuildCandidatePlan(installB.Value()),
            "Could not stage two Launcher pairings in World B.");
    runtime.Worlds.Commit(installB.Value());
    runtime.Worlds.Retire(installB.Value());

    snapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(snapshot.LauncherInstanceCount == 2 &&
                snapshot.LauncherBindings.size() == 4 &&
                LauncherFixture::Constructed == 1 &&
                LauncherFixtureTwo::Constructed == 1 &&
                LauncherControlFixture::Constructed == 2 &&
                LauncherControlFixtureTwo::Constructed == 2,
            "One module with two pairings did not create two shared Launchers and four World bindings.");

    auto objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(owner1);
    Require(static_cast<bool>(objectQuiesce),
            "Could not quiesce the multi-pairing Launcher generation.");
    auto captured =
        runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
            objectQuiesce.Value());
    Require(captured && captured.Value().Worlds.size() == 2 &&
                captured.Value().StaticLaunchers.size() == 2,
            "The shared Launcher closure did not capture Static and both World scopes.");
    auto lifetime2 = std::make_shared<int>(102);
    LauncherFixtureTwo::FailRestore.store(true, std::memory_order_release);
    auto failedReplacement = runtime.Worlds.PrepareReplacement(
        owner1,
        owner2,
        resources,
        descriptor,
        captured.Value(),
        std::move(objectQuiesce).Value(),
        lifetime2);
    LauncherFixtureTwo::FailRestore.store(false, std::memory_order_release);
    snapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(!failedReplacement &&
                failedReplacement.GetError().Code() ==
                    "launcher.state_restore_failed" &&
                snapshot.LauncherInstanceCount == 2 &&
                snapshot.LauncherBindings.size() == 4 &&
                runtime.Worlds.HasStaticModuleBinding(owner1) &&
                runtime.Worlds.HasModuleBinding(worldA.Value(), owner1) &&
                runtime.Worlds.HasModuleBinding(worldB.Value(), owner1) &&
                std::all_of(
                    snapshot.LauncherBindings.begin(),
                    snapshot.LauncherBindings.end(),
                    [&](const auto& binding) {
                        return binding.View.Owner == owner1;
                    }),
            "A Launcher restore failure partially changed the shared generation closure.");

    objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(owner1);
    Require(static_cast<bool>(objectQuiesce),
            "Could not requiesce the Launcher closure after rollback.");
    captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
        objectQuiesce.Value());
    Require(static_cast<bool>(captured),
            "Could not recapture the Launcher closure after rollback.");
    auto replacement = runtime.Worlds.PrepareReplacement(
        owner1,
        owner2,
        resources,
        descriptor,
        captured.Value(),
        std::move(objectQuiesce).Value(),
        lifetime2);
    Require(replacement &&
                runtime.Worlds.BuildCandidatePlan(replacement.Value()),
            "Could not restage the complete Launcher generation closure.");
    runtime.Worlds.Commit(replacement.Value());
    runtime.Worlds.Retire(replacement.Value());
    snapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(snapshot.LauncherInstanceCount == 2 &&
                snapshot.LauncherBindings.size() == 4 &&
                runtime.Worlds.HasStaticModuleBinding(owner2) &&
                runtime.Worlds.HasModuleBinding(worldA.Value(), owner2) &&
                runtime.Worlds.HasModuleBinding(worldB.Value(), owner2) &&
                std::all_of(
                    snapshot.LauncherBindings.begin(),
                    snapshot.LauncherBindings.end(),
                    [&](const auto& binding) {
                        return binding.View.Owner == owner2;
                    }),
            "The shared Launcher generation did not publish atomically after rollback.");

    auto uninstallA = runtime.Worlds.PrepareUninstall(worldA.Value(), owner2);
    Require(uninstallA &&
                runtime.Worlds.BuildCandidatePlan(uninstallA.Value()),
            "Could not remove World A from the shared Launcher closure.");
    runtime.Worlds.Commit(uninstallA.Value());
    runtime.Worlds.Retire(uninstallA.Value());
    snapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(snapshot.LauncherInstanceCount == 2 &&
                snapshot.LauncherBindings.size() == 2,
            "Removing one World retired a Launcher still bound to another World.");

    const auto secondDestroyedBeforeLastWorld =
        LauncherFixtureTwo::Destroyed.load(std::memory_order_acquire);
    auto uninstallB = runtime.Worlds.PrepareUninstall(worldB.Value(), owner2);
    Require(uninstallB &&
                runtime.Worlds.BuildCandidatePlan(uninstallB.Value()),
            "Could not remove the final World Launcher bindings.");
    runtime.Worlds.Commit(uninstallB.Value());
    runtime.Worlds.Retire(uninstallB.Value());
    snapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(snapshot.LauncherInstanceCount == 1 &&
                snapshot.LauncherBindings.empty() &&
                LauncherFixtureTwo::Destroyed.load(std::memory_order_acquire) ==
                    secondDestroyedBeforeLastWorld + 1,
            "The final Binding did not retire OnDemand while retaining AlwaysActive.");

    auto staticUninstall = runtime.Worlds.PrepareStaticUninstall(owner2);
    Require(staticUninstall &&
                runtime.Worlds.BuildCandidatePlan(staticUninstall.Value()),
            "Could not retire the final AlwaysActive Launcher.");
    runtime.Worlds.Commit(staticUninstall.Value());
    runtime.Worlds.Retire(staticUninstall.Value());
    snapshot = runtime.Worlds.DiagnosticSnapshot();
    Require(snapshot.LauncherInstanceCount == 0 &&
                snapshot.LauncherBindings.empty() &&
                !runtime.Worlds.HasStaticModuleBinding(owner2),
            "Static uninstall retained an AlwaysActive Launcher instance.");
}

void TestLauncherModuleIsolationInSameWorld() {
    LauncherFixture::Port = {};
    LauncherFixture::FailQuiesce.store(false, std::memory_order_release);
    LauncherControlFixture::FailConstruction.store(
        false, std::memory_order_release);
    LauncherFixtureTwo::Port = {};
    LauncherFixtureTwo::FailRestore.store(false, std::memory_order_release);

    Runtime runtime;
    const auto world = runtime.Worlds.CreateWorld(
        "Launcher.Isolation.World",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto moduleA = runtime.Modules.RegisterHostGeneration(
        "test.launcher.isolation.a");
    const auto moduleB = runtime.Modules.RegisterHostGeneration(
        "test.launcher.isolation.b");
    Require(world && moduleA && moduleB,
            "Could not create Launcher isolation fixtures.");
    const ModuleGenerationOwner ownerA1{moduleA.Value(), 1};
    const ModuleGenerationOwner ownerA2{moduleA.Value(), 2};
    const ModuleGenerationOwner ownerB1{moduleB.Value(), 1};
    auto descriptorA = MakeLauncherFixtureModule(
        "test.launcher.isolation.a");
    const auto descriptorB = MakeSecondLauncherFixtureModule(
        "test.launcher.isolation.b");
    const auto resources = runtime.ResourceApi();
    auto lifetimeA1 = std::make_shared<int>(201);
    auto lifetimeB1 = std::make_shared<int>(202);

    auto installA = runtime.Worlds.PrepareInstall(
        world.Value(), ownerA1, resources, descriptorA, lifetimeA1);
    Require(installA && runtime.Worlds.BuildCandidatePlan(installA.Value()),
            "Could not install Launcher module A.");
    runtime.Worlds.Commit(installA.Value());
    runtime.Worlds.Retire(installA.Value());
    auto installB = runtime.Worlds.PrepareInstall(
        world.Value(), ownerB1, resources, descriptorB, lifetimeB1);
    Require(installB && runtime.Worlds.BuildCandidatePlan(installB.Value()),
            "Could not install Launcher module B in the same World.");
    runtime.Worlds.Commit(installB.Value());
    runtime.Worlds.Retire(installB.Value());

    auto objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(ownerA1);
    Require(static_cast<bool>(objectQuiesce),
            "Could not quiesce only Launcher module A.");
    auto stateA =
        runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
            objectQuiesce.Value());
    auto lifetimeA2 = std::make_shared<int>(203);
    auto replaceA = stateA
        ? runtime.Worlds.PrepareReplacement(
              ownerA1,
              ownerA2,
              resources,
              descriptorA,
              stateA.Value(),
              std::move(objectQuiesce).Value(),
              lifetimeA2)
        : Result<WorldChangeCandidate>::Failure(
              "test.capture_failed",
              "Could not capture Launcher module A.");
    Require(replaceA && runtime.Worlds.BuildCandidatePlan(replaceA.Value()),
            "Could not replace Launcher A independently of Launcher B.");
    runtime.Worlds.Commit(replaceA.Value());
    runtime.Worlds.Retire(replaceA.Value());

    const auto snapshot = runtime.Worlds.DiagnosticSnapshot();
    const auto bindingA = std::find_if(
        snapshot.LauncherBindings.begin(),
        snapshot.LauncherBindings.end(),
        [](const auto& binding) {
            return binding.View.Launcher == LauncherFixtureType;
        });
    const auto bindingB = std::find_if(
        snapshot.LauncherBindings.begin(),
        snapshot.LauncherBindings.end(),
        [](const auto& binding) {
            return binding.View.Launcher == LauncherFixtureTypeTwo;
        });
    Require(snapshot.LauncherInstanceCount == 2 &&
                snapshot.LauncherBindings.size() == 2 &&
                bindingA != snapshot.LauncherBindings.end() &&
                bindingA->View.Owner == ownerA2 &&
                bindingB != snapshot.LauncherBindings.end() &&
                bindingB->View.Owner == ownerB1 &&
                runtime.Worlds.ModuleBindingOwner(
                    world.Value(), moduleA.Value()) == ownerA2 &&
                runtime.Worlds.ModuleBindingOwner(
                    world.Value(), moduleB.Value()) == ownerB1,
            "Updating Launcher A migrated the unrelated Launcher B in the same World.");
}

struct CandidateControlEvidence {
    int Observed = -1;
    ModuleGenerationOwner Owner{};
    unsigned Binds = 0;
    unsigned DuplicateBinds = 0;
};

template<bool Static>
struct CandidateControlConsumer final : ISystemHostProvider {
    static inline CandidateControlEvidence* Evidence = nullptr;
    static inline ISystemHost* BorrowedHost = nullptr;
    static inline ISystemHost* LastOwnedHost = nullptr;
    struct Command {
        CandidateControlEvidence* E;
        ControlBinding<TestControlApi> Binding;
        bool Bound = false;
        Result<void> Bind(CommandBindContext& context) {
            if (Bound) ++E->DuplicateBinds;
            Bound = true; ++E->Binds;
            const auto target = [&] {
                if constexpr (Static) return context.Get<StaticContext>().Get<TestControlApi>();
                else return context.Get<WorldContext>().Get<TestControlApi>();
            }();
            auto binding = context.Read(target);
            if (!binding) return Result<void>::Failure(binding.GetError());
            Binding = std::move(binding).Value(); E->Owner = Binding.Owner();
            return Result<void>::Success();
        }
        CommandResult Run(CommandRunContext& context) {
            auto borrowed = context.Read(Binding);
            if (!borrowed) return CommandResult::Failure(Severity::RecoverableError, borrowed.GetError());
            auto lease = std::move(borrowed).Value();
            E->Observed = lease.Api().Read(lease.Instance());
            return CommandResult::Success();
        }
    };
    SystemHost<std::conditional_t<Static, SchedulerCommand, WorldCommand>> Host;
    explicit CandidateControlConsumer(const abi::ObjectHostContext& context)
        : Host("CandidateOwnedConsumer", ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        auto update = Host.BeginUpdate();
        auto command = update.template Bind<Command>({.Name = "CandidateOwnedConsumer.Run"}, Evidence);
        if (!command || !update.Commit()) throw std::runtime_error("candidate consumer construction failed");
        LastOwnedHost = &Host;
    }
    ISystemHost& GetSystemHost() noexcept override { return BorrowedHost ? *BorrowedHost : Host; }
    static SystemDescriptorSnapshot Descriptor() {
        constexpr abi::StringView name{"CandidateOwnedConsumer", sizeof("CandidateOwnedConsumer") - 1};
        const auto d = abi::MakeHostInjectedSystemDescriptor<CandidateControlConsumer>(MakeTypeId("test.candidate.consumer"), name, 9941);
        return {.Type = d.Type, .Name = "CandidateOwnedConsumer", .Construction = d.Construction,
            .Size = d.Size, .Alignment = d.Alignment, .ContractHash = d.ContractHash,
            .Construct = d.Construct, .ConstructWithHost = d.ConstructWithHost, .Destroy = d.Destroy,
            .BindWorld = d.BindWorld, .GetSystemHost = d.GetSystemHost, .PrepareQuiesce = d.PrepareQuiesce,
            .CommitQuiesce = d.CommitQuiesce, .AbortQuiesce = d.AbortQuiesce,
            .CaptureState = d.CaptureState, .RestoreState = d.RestoreState};
    }
};

void TestCandidateTypedControlView() {
    {
        Runtime runtime;
        auto world = runtime.Worlds.CreateWorld("CandidateHostOwnership", ValidationMode::Safe);
        auto module = runtime.Modules.RegisterHostGeneration("test.candidate.shared.host");
        Require(world && module, "shared candidate fixture failed");
        const ModuleGenerationOwner owner{module.Value(), 1};
        CandidateControlEvidence evidence;
        using Consumer = CandidateControlConsumer<false>;
        Consumer::Evidence = &evidence;
        ModuleDescriptorSnapshot descriptor;
        descriptor.Id = "test.candidate.shared.host";
        descriptor.Controls.push_back(MakeTypedCounterDescriptor(abi::ObjectScope::World));
        descriptor.Systems.push_back(Consumer::Descriptor());
        auto first = runtime.Worlds.PrepareInstall(world.Value(), owner, runtime.ResourceApi(), descriptor, std::make_shared<int>(1));
        Require(first.IsSuccess(), "first candidate preparation failed");
        const auto plan = SystemHostTopologyTransaction::BindingPlan(*Consumer::LastOwnedHost);
        const auto& record = *plan->Commands.front();
        Consumer::BorrowedHost = Consumer::LastOwnedHost;
        auto alias = runtime.Worlds.PrepareInstall(world.Value(), owner, runtime.ResourceApi(), descriptor, std::make_shared<int>(2));
        Consumer::BorrowedHost = nullptr;
        Require(!alias && alias.GetError().Code() == "system_host.already_connected" &&
            !evidence.Binds && !record.BindingAttempted && !record.Binding && record.BindingDiagnostics.empty(),
            "second candidate reused the first candidate's Host before binding ownership was established");
        Require(runtime.Worlds.BuildCandidatePlan(first.Value()) && evidence.Binds == 1 && !evidence.DuplicateBinds,
            "rejected candidate alias damaged the original transaction");
        runtime.Worlds.Cancel(first.Value());
    }
    for (bool staticScope : {false, true}) for (bool cancel : {false, true}) {
        Runtime runtime;
        auto world = runtime.Worlds.CreateWorld("CandidateControl", ValidationMode::Safe);
        auto providerModule = runtime.Modules.RegisterHostGeneration("test.candidate.control.provider");
        Require(world && providerModule, "candidate Control fixture failed");
        const ModuleGenerationOwner provider{providerModule.Value(), 1};
        CandidateControlEvidence evidence;
        CandidateControlConsumer<true>::Evidence = CandidateControlConsumer<false>::Evidence = &evidence;
        ModuleDescriptorSnapshot descriptor;
        descriptor.Id = "test.candidate.control.provider";
        descriptor.Controls.push_back(MakeTypedCounterDescriptor(staticScope ? abi::ObjectScope::Static : abi::ObjectScope::World));
        descriptor.Systems.push_back(staticScope ? CandidateControlConsumer<true>::Descriptor() : CandidateControlConsumer<false>::Descriptor());
        auto candidate = staticScope
            ? runtime.Worlds.PrepareStaticInstall(provider, runtime.ResourceApi(), descriptor, std::make_shared<int>(1))
            : runtime.Worlds.PrepareInstall(world.Value(), provider, runtime.ResourceApi(), descriptor, std::make_shared<int>(1));
        Require(candidate.IsSuccess(), "candidate provider prepare failed");
        auto snapshot = runtime.Worlds.BuildCandidatePlan(candidate.Value());
        Require(snapshot && evidence.Owner == provider && evidence.Binds == 1 && !evidence.DuplicateBinds,
            "candidate-owned native Bind did not select the staged zero-Command provider exactly once");
        CommandPackageBuilder<SchedulerCommand> builder(9941, 1);
        for (const auto& unit : snapshot.Value()->Units())
            Require(builder.Merge(unit->Commands()).IsSuccess(), "candidate package merge failed");
        auto graph = runtime.Execution.Compile(std::move(builder).Finish(), AmbiguousAccessPolicy::Reject);
        Require(graph.IsSuccess(), "candidate provider graph compile failed");
        if (cancel) runtime.Worlds.Cancel(candidate.Value());
        else Require(runtime.Worlds.Commit(candidate.Value()).IsSuccess(), "common candidate Commit failed");
        const auto scope = runtime.Worlds.ScopeOf(world.Value());
        const auto scopes = runtime.Worlds.ScopeProvider();
        const auto run = runtime.Execution.Execute(graph.Value(), ScopeExecutionSnapshot({{scope, scopes.Query(scopes.Context, scope)}}));
        Require(cancel ? run.Failed == 1 && evidence.Observed == -1 : run.Executed == 1 && !run.Failed && evidence.Observed == 0,
            "ordinary binding stopped being weak, or Commit discarded the prepared provider");
        if (cancel) {
            auto retry = staticScope
                ? runtime.Worlds.PrepareStaticInstall(provider, runtime.ResourceApi(), descriptor, std::make_shared<int>(2))
                : runtime.Worlds.PrepareInstall(world.Value(), provider, runtime.ResourceApi(), descriptor, std::make_shared<int>(2));
            Require(retry && runtime.Worlds.BuildCandidatePlan(retry.Value()) && runtime.Worlds.Commit(retry.Value()),
                "cancelled install prevented a fresh provider transaction");
            Require(runtime.Scheduling.Run(1).IsSuccess() && evidence.Observed == 0 && evidence.Owner == provider &&
                evidence.Binds == 2 && !evidence.DuplicateBinds,
                "cancelled install left the resident consumer bound to the discarded provider");
        }
    }
    for (bool staticScope : {false, true}) {
        Runtime runtime;
        auto world = runtime.Worlds.CreateWorld("RemovedCandidateControl", ValidationMode::Safe);
        auto providerModule = runtime.Modules.RegisterHostGeneration("test.removed.control.provider");
        auto consumerModule = runtime.Modules.RegisterHostGeneration("test.removed.control.consumer");
        Require(world && providerModule && consumerModule, "removed Control fixture failed");
        const ModuleGenerationOwner provider{providerModule.Value(), 1}, consumer{consumerModule.Value(), 1};
        auto descriptor = MakeTypedCounterDescriptor(staticScope ? abi::ObjectScope::Static : abi::ObjectScope::World);
        Require((staticScope ? runtime.Worlds.InstallStaticModuleBinding(provider)
                             : runtime.Worlds.InstallModuleBinding(world.Value(), provider)).IsSuccess(), "provider pin failed");
        auto attached = staticScope
            ? runtime.Worlds.AttachStaticControl({provider, runtime.ResourceApi(), descriptor, std::make_shared<int>(1)})
            : runtime.Worlds.AttachLocalControl(world.Value(), {provider, runtime.ResourceApi(), descriptor, std::make_shared<int>(1)});
        Require(attached.IsSuccess(), "removed provider attach failed");
        int observed = -1;
        ModuleGenerationOwner observedOwner{};
        Require(runtime.Worlds.InstallModuleBinding(world.Value(), consumer) &&
            runtime.Worlds.AttachLocalSystem<TypedControlConsumerSystem<>>(world.Value(), consumer,
                &observed, &observedOwner, false, staticScope), "removed consumer attach failed");
        const auto residentPlan = SystemHostTopologyTransaction::BindingPlan(
            TypedControlConsumerSystem<>::LastCreated->GetSystemHost());
        Require(residentPlan->Commands.size() == 1, "resident fixture command count changed");
        const auto& record = *residentPlan->Commands.front();
        const auto* author = static_cast<const TypedControlCommand<TestControlApi>*>(record.Instance.get());
        const auto contexts = record.Contexts;
        const auto binding = record.Binding;
        Require(!record.BindingAttempted && record.BindingDiagnostics.empty() && author->BindCalls == 0,
            "resident fixture was already bound before candidate preparation");
        auto candidate = staticScope ? runtime.Worlds.PrepareStaticUninstall(provider)
                                     : runtime.Worlds.PrepareUninstall(world.Value(), provider);
        Require(candidate.IsSuccess(), "provider uninstall prepare failed");
        auto snapshot = runtime.Worlds.BuildCandidatePlan(candidate.Value());
        Require(!snapshot && snapshot.GetError().Code() == "system_host.candidate_bind_not_owned" && !observedOwner.IsValid(),
            "removed candidate provider fell back to the resident object");
        Require(!record.BindingAttempted && record.BindingDiagnostics.empty() && record.Contexts == contexts &&
            record.Binding == binding && author->BindCalls == 0,
            "candidate refusal mutated the borrowed record or invoked its author Bind");
        runtime.Worlds.Cancel(candidate.Value());
        Require(staticScope ? runtime.Worlds.HasStaticModuleBinding(provider) : runtime.Worlds.HasModuleBinding(world.Value(), provider),
            "candidate cancellation changed the resident binding");
        const auto restored = runtime.Worlds.BuildRuntimePlanSnapshot();
        Require(restored.IsSuccess(), "cancelled uninstall poisoned the resident consumer Bind state");
        Require(runtime.Scheduling.Run(1).IsSuccess() && observed == 0 && observedOwner == provider,
            "cancelled uninstall did not restore resident execution");
        Require(record.BindingAttempted && author->BindCalls == 1,
            "resident initialization did not bind exactly once after candidate cancellation");
    }
}

struct ModuleControlWindowProbe final {
    static constexpr const char* TyeStableTypeName = "test.control.module_window";
    static inline TyeAbiControlAccessHostApi Controls{};
    explicit ModuleControlWindowProbe(const TyeAbiObjectHostContext& host) { Controls = host.Controls; }
};

void TestModuleControlRequiresCommandWindow() {
    Runtime runtime;
    auto world = runtime.Worlds.CreateWorld("Control.Window", ValidationMode::Safe);
    const auto module = runtime.Modules.RegisterHostGeneration("test.control.module_window");
    Require(world && module, "Control window setup failed");
    const ModuleGenerationOwner owner{module.Value(), 1};
    Require(runtime.Worlds.InstallModuleBinding(world.Value(), owner) &&
        runtime.Worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{owner, runtime.ResourceApi(),
            MakeTypedCounterDescriptor(abi::ObjectScope::World), std::make_shared<int>(1)}),
        "Control window provider setup failed");
    ControlDescriptorSnapshot descriptor;
    descriptor.Type = MakeTypeId(ModuleControlWindowProbe::TyeStableTypeName);
    descriptor.Name = "ControlWindowProbe";
    descriptor.Construction = abi::ObjectConstructionKind::HostInjected;
    descriptor.Size = sizeof(ModuleControlWindowProbe);
    descriptor.Alignment = alignof(std::max_align_t);
    descriptor.ContractHash = descriptor.Type;
    descriptor.Scope = abi::ObjectScope::World;
    descriptor.CAbiLifecycle = abi::MakeCAbiLifecycle<ModuleControlWindowProbe, true>();
    Require(runtime.Worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{owner, runtime.ResourceApi(),
        descriptor, std::make_shared<int>(2)}).IsSuccess(), "Control window native Object setup failed");
    auto& controls = ModuleControlWindowProbe::Controls;
    TyeAbiControlAccessRequest request{};
    request.StructSize = sizeof(request); request.Scope = TYE_ABI_OBJECT_SCOPE_WORLD;
    request.Access = TYE_ABI_ACCESS_READ; request.Type = TestControlApi::TyeControlType;
    request.World = {world.Value().Index, world.Value().Generation};
    request.InterfaceVersion = TestControlApi::TyeInterfaceVersion; request.InterfaceSize = sizeof(TestControlApi);
    request.ContractHash = TestControlApi::TyeContractHash;
    request.Execution.CommandHost = 77; request.Execution.CommandGeneration = 1;
    TyeAbiOpaqueHandle binding{}; TyeAbiModuleError error{};
    const bool declared = controls.Declare(controls.Context, &request, &binding, &error) != 0;
    auto execution = request.Execution; execution.ExecutionSet = 1; execution.Epoch = 1;
    TyeAbiControlAccessView view{}; view.StructSize = sizeof(view);
    const bool resolved = declared && controls.Resolve(controls.Context, binding, &execution, &view, &error) != 0;
    if (resolved) controls.Release(controls.Context, view.Borrow, &error);
    if (declared) controls.Release(controls.Context, binding, &error);
    std::cout << "Module Control outside Command window: declared=" << declared << " resolved=" << resolved << '\n';
    Require(!declared && !resolved, "Module Object Host Control table minted a binding and lease outside a Command callback");
}

void TestGenerationSafeTypedControlAccess() {
    TestModuleControlRequiresCommandWindow();
    TestCandidateTypedControlView();
    Runtime runtime;
    const auto world = runtime.Worlds.CreateWorld(
        "TypedControlWorld", ValidationMode::Safe, WorldModuleMode::Manual);
    const auto providerModule = runtime.Modules.RegisterHostGeneration(
        "test.typed_control.provider");
    const auto consumerModule = runtime.Modules.RegisterHostGeneration(
        "test.typed_control.consumer");
    Require(world && providerModule && consumerModule,
            "Could not create typed Control fixtures.");
    const ModuleGenerationOwner provider{providerModule.Value(), 1};
    const ModuleGenerationOwner consumer{consumerModule.Value(), 1};
    Require(runtime.Worlds.InstallModuleBinding(world.Value(), provider) &&
                runtime.Worlds.InstallModuleBinding(world.Value(), consumer),
            "Could not pin typed Control provider and consumer generations.");

    const auto resources = runtime.ResourceApi();
    const auto descriptor =
        MakeTypedCounterDescriptor(abi::ObjectScope::World);
    int observed = 0;
    ModuleGenerationOwner observedOwner{};
    std::optional<ControlLease<TestControlApi>> callbackEscapedLease;
    Require(runtime.Worlds.AttachLocalControl(
                world.Value(),
                OpaqueControlRequest{
                    provider,
                    resources,
                    descriptor,
                    std::make_shared<int>(1)}) &&
                runtime.Worlds.AttachLocalSystem<
                    TypedControlConsumerSystem<>>(
                    world.Value(),
                    consumer,
                    &observed,
                    &observedOwner,
                    true,
                    false,
                    nullptr,
                    nullptr,
                    nullptr,
                    &callbackEscapedLease),
            "Could not attach the typed Control provider and consumer.");
    auto* value = static_cast<TypedCounterControl*>(
        runtime.Worlds.GetLocalOpaque(
            world.Value(), TestControlApi::TyeControlType));
    Require(value != nullptr, "Typed Control instance was not retained.");
    value->Value = 17;
    const auto typedRun = runtime.Scheduling.Run(2);
    bool staleApiRejected = false;
    if (callbackEscapedLease.has_value()) {
        try {
            static_cast<void>(callbackEscapedLease->Api());
        } catch (const std::logic_error&) {
            staleApiRejected = true;
        }
    }
    Require(typedRun && observed == 91 && observedOwner == provider &&
                callbackEscapedLease.has_value() &&
                !static_cast<bool>(*callbackEscapedLease) &&
                callbackEscapedLease->Instance() == nullptr &&
                staleApiRejected,
            "A World typed Control lease did not freeze its provider and execute repeatedly.");

    const auto plan = runtime.Worlds.BuildWorldPlanUnit(world.Value());
    Require(plan && std::any_of(
                        plan.Value()->Commands().Accesses.begin(),
                        plan.Value()->Commands().Accesses.end(),
                        [](const auto& access) {
                            return access.Key.Domain ==
                                       ControlCommandAccessDomain &&
                                   access.Key.Type ==
                                       TestControlApi::TyeControlType &&
                                   access.Mode == CommandAccessMode::Write;
                        }),
            "Typed Control Read/Write declaration did not enter the compiled access graph.");

    Runtime staticRuntime;
    const auto staticWorld = staticRuntime.Worlds.CreateWorld(
        "StaticTypedControlWorld",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto staticProvider = staticRuntime.Modules.RegisterHostGeneration(
        "test.typed_control.static_provider");
    const auto staticConsumer = staticRuntime.Modules.RegisterHostGeneration(
        "test.typed_control.static_consumer");
    Require(staticWorld && staticProvider && staticConsumer,
            "Could not create Static typed Control fixtures.");
    const ModuleGenerationOwner staticProviderOwner{
        staticProvider.Value(), 1};
    const ModuleGenerationOwner staticConsumerOwner{
        staticConsumer.Value(), 1};
    Require(staticRuntime.Worlds.InstallStaticModuleBinding(
                staticProviderOwner) &&
                staticRuntime.Worlds.InstallStaticModuleBinding(
                    staticConsumerOwner) &&
                staticRuntime.Worlds.InstallModuleBinding(
                    staticWorld.Value(), staticConsumerOwner) &&
                staticRuntime.Worlds.AttachStaticControl(
                    OpaqueControlRequest{
                        staticProviderOwner,
                        resources,
                        MakeTypedCounterDescriptor(abi::ObjectScope::Static),
                        std::make_shared<int>(2)}) &&
                staticRuntime.Worlds.AttachLocalSystem<
                    TypedControlConsumerSystem<>>(
                    staticWorld.Value(),
                    staticConsumerOwner,
                    &observed,
                    &observedOwner,
                    false,
                    true) &&
                staticRuntime.Scheduling.Run(1) &&
                observedOwner == staticProviderOwner,
            "A Static typed Control did not resolve its exact provider.");

    Runtime mismatch;
    const auto mismatchWorld = mismatch.Worlds.CreateWorld(
        "TypedControlMismatch",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto mismatchProvider = mismatch.Modules.RegisterHostGeneration(
        "test.typed_control.mismatch_provider");
    const auto mismatchConsumer = mismatch.Modules.RegisterHostGeneration(
        "test.typed_control.mismatch_consumer");
    Require(mismatchWorld && mismatchProvider && mismatchConsumer,
            "Could not create typed Control mismatch fixtures.");
    const ModuleGenerationOwner mismatchProviderOwner{
        mismatchProvider.Value(), 1};
    const ModuleGenerationOwner mismatchConsumerOwner{
        mismatchConsumer.Value(), 1};
    Require(mismatch.Worlds.InstallModuleBinding(
                mismatchWorld.Value(), mismatchProviderOwner) &&
                mismatch.Worlds.InstallModuleBinding(
                    mismatchWorld.Value(), mismatchConsumerOwner) &&
                mismatch.Worlds.AttachLocalControl(
                    mismatchWorld.Value(),
                    OpaqueControlRequest{
                        mismatchProviderOwner,
                        resources,
                        descriptor,
                        std::make_shared<int>(3)}) &&
                mismatch.Worlds.AttachLocalSystem<
                    TypedControlConsumerSystem<WrongTestControlApi>>(
                    mismatchWorld.Value(),
                    mismatchConsumerOwner,
                    &observed,
                    &observedOwner,
                    false,
                    false),
            "Could not attach typed Control mismatch fixtures.");
    const auto mismatchRun = mismatch.Scheduling.Run(1);
    Require(!mismatchRun,
            "A typed Control declaration accepted an incompatible interface version.");

    Runtime denied;
    const auto deniedWorld = denied.Worlds.CreateWorld(
        "TypedControlDenied", ValidationMode::Safe, WorldModuleMode::Manual);
    const auto deniedProvider = denied.Modules.RegisterHostGeneration(
        "test.typed_control.denied_provider");
    const auto deniedConsumer = denied.Modules.RegisterHostGeneration(
        "test.typed_control.denied_consumer");
    Require(deniedWorld && deniedProvider && deniedConsumer,
            "Could not create typed Control access-denial fixtures.");
    const ModuleGenerationOwner deniedProviderOwner{
        deniedProvider.Value(), 1};
    const ModuleGenerationOwner deniedConsumerOwner{
        deniedConsumer.Value(), 1};
    Require(denied.Worlds.InstallModuleBinding(
                deniedWorld.Value(), deniedProviderOwner) &&
                denied.Worlds.InstallModuleBinding(
                    deniedWorld.Value(), deniedConsumerOwner) &&
                denied.Worlds.AttachLocalControl(
                    deniedWorld.Value(),
                    OpaqueControlRequest{
                        deniedProviderOwner,
                        resources,
                        MakeTypedCounterDescriptor(
                            abi::ObjectScope::World,
                            abi::ControlAccessRead),
                        std::make_shared<int>(31)}) &&
                denied.Worlds.AttachLocalSystem<TypedControlConsumerSystem<>>(
                    deniedWorld.Value(),
                    deniedConsumerOwner,
                    &observed,
                    &observedOwner,
                    true,
                    false),
            "Could not attach typed Control access-denial fixtures.");
    const auto deniedRun = denied.Scheduling.Run(1);
    Require(!deniedRun,
            "A read-only typed Control descriptor accepted a Write declaration.");

    Runtime scopeMismatch;
    const auto scopeWorld = scopeMismatch.Worlds.CreateWorld(
        "TypedControlScopeMismatch",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto scopeProvider = scopeMismatch.Modules.RegisterHostGeneration(
        "test.typed_control.scope_provider");
    Require(scopeWorld && scopeProvider,
            "Could not create typed Control scope-mismatch fixtures.");
    const ModuleGenerationOwner scopeProviderOwner{
        scopeProvider.Value(), 1};
    const auto localStaticDescriptor = scopeMismatch.Worlds.AttachLocalControl(
        scopeWorld.Value(),
        OpaqueControlRequest{
            scopeProviderOwner,
            resources,
            MakeTypedCounterDescriptor(abi::ObjectScope::Static),
            std::make_shared<int>(32)});
    const auto staticWorldDescriptor = scopeMismatch.Worlds.AttachStaticControl(
        OpaqueControlRequest{
            scopeProviderOwner,
            resources,
            MakeTypedCounterDescriptor(abi::ObjectScope::World),
            std::make_shared<int>(33)});
    Require(!localStaticDescriptor && !staticWorldDescriptor &&
                localStaticDescriptor.GetError().Code() ==
                    "world.control_scope_mismatch" &&
                staticWorldDescriptor.GetError().Code() ==
                    "world.control_scope_mismatch",
            "A typed Control descriptor entered the wrong World/Static scope.");

    Runtime stale;
    const auto staleWorld = stale.Worlds.CreateWorld(
        "TypedControlStale",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto staleProviderModule = stale.Modules.RegisterHostGeneration(
        "test.typed_control.stale_provider");
    const auto staleConsumerModule = stale.Modules.RegisterHostGeneration(
        "test.typed_control.stale_consumer");
    Require(staleWorld && staleProviderModule && staleConsumerModule,
            "Could not create typed Control generation fixtures.");
    const ModuleGenerationOwner staleProviderOne{
        staleProviderModule.Value(), 1};
    const ModuleGenerationOwner staleProviderTwo{
        staleProviderModule.Value(), 2};
    const ModuleGenerationOwner staleConsumer{
        staleConsumerModule.Value(), 1};
    std::atomic<bool> pauseStaleCommand{false};
    std::atomic<bool> staleCommandRunning{false};
    std::atomic<bool> releaseStaleCommand{false};
    Require(stale.Worlds.InstallModuleBinding(
                staleWorld.Value(), staleProviderOne) &&
                stale.Worlds.InstallModuleBinding(
                    staleWorld.Value(), staleConsumer) &&
                stale.Worlds.AttachLocalControl(
                    staleWorld.Value(),
                    OpaqueControlRequest{
                        staleProviderOne,
                        resources,
                        descriptor,
                        std::make_shared<int>(4)}) &&
                stale.Worlds.AttachLocalSystem<
                    TypedControlConsumerSystem<>>(
                    staleWorld.Value(),
                    staleConsumer,
                    &observed,
                    &observedOwner,
                    false,
                    false,
                    &pauseStaleCommand,
                    &staleCommandRunning,
                    &releaseStaleCommand) &&
                stale.Scheduling.Run(1),
            "Could not establish the generation-one typed Control binding.");
    auto concurrentCandidate = stale.Worlds.PrepareValidationMode(
        staleWorld.Value(), ValidationMode::Debug);
    Require(static_cast<bool>(concurrentCandidate),
            "Could not prepare the concurrent typed Control plan candidate.");
    pauseStaleCommand.store(true, std::memory_order_release);
    auto concurrentRun = decltype(stale.Scheduling.Run(1))::Failure(
        "test.not_run", "The concurrent typed Control Command did not run.");
    auto concurrentPlan =
        Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
            "test.not_run", "The concurrent typed Control plan was not built.");
    std::jthread candidateBuilder([&] {
        const auto activeDeadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!staleCommandRunning.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < activeDeadline) {
            std::this_thread::yield();
        }
        if (staleCommandRunning.load(std::memory_order_acquire)) {
            concurrentPlan =
                stale.Worlds.BuildCandidatePlan(concurrentCandidate.Value());
        }
        releaseStaleCommand.store(true, std::memory_order_release);
    });
    concurrentRun = stale.Scheduling.Run(1);
    candidateBuilder.join();
    Require(staleCommandRunning.load(std::memory_order_acquire) &&
                concurrentPlan && concurrentRun,
            "Candidate construction modified or invalidated an executing typed Control Command.");
    stale.Worlds.Cancel(concurrentCandidate.Value());
    pauseStaleCommand.store(false, std::memory_order_release);
    staleCommandRunning.store(false, std::memory_order_release);

    auto quiesced = stale.Worlds.PrepareInstanceQuiescence(staleProviderOne);
    auto captured = quiesced
        ? stale.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
              quiesced.Value())
        : Result<WorldManager::OwnedStateSnapshot>::Failure(quiesced.GetError());
    ModuleDescriptorSnapshot replacement;
    replacement.Id = "test.typed_control.stale_provider";
    replacement.DisplayName = "Typed Control provider";
    replacement.Version = "2.0.0";
    replacement.Kind = ModuleKind::Ordinary;
    replacement.Controls.push_back(descriptor);
    auto prepared = captured
                        ? stale.Worlds.PrepareReplacement(
                              staleProviderOne,
                              staleProviderTwo,
                              resources,
                              replacement,
                              captured.Value(),
                              std::move(quiesced).Value(),
                              std::make_shared<int>(5))
                        : Result<WorldChangeCandidate>::Failure(
                              "test.capture_failed", "capture failed");
    Require(quiesced && captured && prepared,
            "Could not prepare the typed Control provider adoption.");
    const auto candidatePlan =
        stale.Worlds.BuildCandidatePlan(prepared.Value());
    Require(!candidatePlan &&
                candidatePlan.GetError().Code() ==
                    "system_host.command_control_scope_stale" &&
                stale.Worlds.ModuleBindingOwner(
                    staleWorld.Value(), staleProviderModule.Value()) ==
                    staleProviderOne,
            "Provider adoption reused a persistent Consumer credential outside its generation scope.");
    stale.Worlds.Cancel(prepared.Value());
    pauseStaleCommand.store(false, std::memory_order_release);
    Require(stale.Worlds.ModuleBindingOwner(
                staleWorld.Value(), staleProviderModule.Value()) ==
                staleProviderOne &&
                stale.Scheduling.Run(1),
            "Failed typed Control adoption did not preserve the old World, graph, and credential.");
}

void TestWorldQuiesceDiagnosticIdentity() {
    FailingDiagnosticControl::RejectQuiesce.store(
        true, std::memory_order_release);
    constexpr abi::StringView controlName{
        "FailingDiagnosticControl",
        sizeof("FailingDiagnosticControl") - 1};
    constexpr abi::StringView systemName{
        "FailingDiagnosticSystem",
        sizeof("FailingDiagnosticSystem") - 1};
    constexpr auto controlValue =
        abi::MakeHostInjectedControlDescriptor<FailingDiagnosticControl>(
            MakeTypeId("test.diagnostic.control"), controlName, 0x4411u);
    constexpr auto systemValue =
        abi::MakeHostInjectedSystemDescriptor<FailingDiagnosticSystem>(
            MakeTypeId("test.diagnostic.system"), systemName, 0x4422u);

    Runtime runtime;
    const auto world = runtime.Worlds.CreateWorld(
        "WorldQuiesceDiagnosticIdentity",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto module = runtime.Modules.RegisterModule(
        "test.world_quiesce_diagnostic_identity");
    Require(world && module,
            "Could not create World quiesce diagnostic fixtures.");
    const ModuleGenerationOwner owner{module.Value(), 1};
    const auto resources = runtime.ResourceApi();
    const ControlDescriptorSnapshot control{
        .Type = controlValue.Type,
        .Name = "FailingDiagnosticControl",
        .Construction = controlValue.Construction,
        .Size = controlValue.Size,
        .Alignment = controlValue.Alignment,
        .ContractHash = controlValue.ContractHash,
        .Construct = controlValue.Construct,
        .ConstructWithHost = controlValue.ConstructWithHost,
        .Destroy = controlValue.Destroy,
        .BindControl = controlValue.BindControl,
        .GetSystemHost = controlValue.GetSystemHost,
        .PrepareQuiesce = controlValue.PrepareQuiesce,
        .CommitQuiesce = controlValue.CommitQuiesce,
        .AbortQuiesce = controlValue.AbortQuiesce,
        .CaptureState = controlValue.CaptureState,
        .RestoreState = controlValue.RestoreState,
    };
    const SystemDescriptorSnapshot system{
        .Type = systemValue.Type,
        .Name = "FailingDiagnosticSystem",
        .Construction = systemValue.Construction,
        .Size = systemValue.Size,
        .Alignment = systemValue.Alignment,
        .ContractHash = systemValue.ContractHash,
        .Construct = systemValue.Construct,
        .ConstructWithHost = systemValue.ConstructWithHost,
        .Destroy = systemValue.Destroy,
        .BindWorld = systemValue.BindWorld,
        .GetSystemHost = systemValue.GetSystemHost,
        .PrepareQuiesce = systemValue.PrepareQuiesce,
        .CommitQuiesce = systemValue.CommitQuiesce,
        .AbortQuiesce = systemValue.AbortQuiesce,
        .CaptureState = systemValue.CaptureState,
        .RestoreState = systemValue.RestoreState,
    };
    Require(runtime.Worlds.AttachLocalControl(
                world.Value(),
                OpaqueControlRequest{
                    owner, resources, control, std::make_shared<int>(1)}) &&
                runtime.Worlds.AttachLocalSystem(
                    world.Value(),
                    OpaqueSystemRequest{
                        owner, resources, system, std::make_shared<int>(2)}),
            "Could not attach failing World-local objects.");
    const auto coordinated = runtime.Worlds.PrepareInstanceQuiescence(owner);
    const auto coordinatedSnapshot = runtime.Events.Snapshot();
    const auto coordinatedFailure = std::find_if(
        coordinatedSnapshot.begin(),
        coordinatedSnapshot.end(),
        [&](const Event& event) {
            return event.Code == "world.control_quiesce_rejected" &&
                   event.Phase == DiagnosticPhase::Quiesce &&
                   event.Producer.Component == controlValue.Type &&
                   event.Producer.Module == owner &&
                   event.Producer.World == world.Value() &&
                   std::any_of(
                       event.Subjects.begin(),
                       event.Subjects.end(),
                       [](const DiagnosticSubject& subject) {
                           return subject.Kind ==
                                      abi::DiagnosticSubjectKind::World &&
                                  subject.Trust ==
                                      DiagnosticSubjectTrust::HostVerified;
                       });
        });
    Require(!coordinated &&
                coordinated.GetError().Code() ==
                    "test.control_quiesce_failed" &&
                coordinatedFailure != coordinatedSnapshot.end(),
            "Coordinated reload quiesce lost its failing World identity.");
    FailingDiagnosticControl::RejectQuiesce.store(
        false, std::memory_order_release);
    const auto systemFailure =
        runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(!systemFailure &&
                systemFailure.GetError().Code() ==
                    "test.system_quiesce_failed",
            "Could not isolate the World-local System quiesce failure.");
    const auto snapshot = runtime.Events.Snapshot();
    const auto hasIdentity = [&](std::string_view code) {
        const auto found = std::find_if(
            snapshot.begin(), snapshot.end(), [&](const Event& event) {
                return event.Code == code;
            });
        if (found == snapshot.end() || found->Producer.Module != owner ||
            found->Producer.World != world.Value()) {
            return false;
        }
        const auto hasSubject = [&](abi::DiagnosticSubjectKind kind) {
            return std::any_of(
                found->Subjects.begin(),
                found->Subjects.end(),
                [&](const DiagnosticSubject& subject) {
                    return subject.Kind == kind &&
                           subject.Trust ==
                               DiagnosticSubjectTrust::HostVerified;
                });
        };
        return hasSubject(abi::DiagnosticSubjectKind::Module) &&
               hasSubject(abi::DiagnosticSubjectKind::World);
    };
    Require(hasIdentity("world.control_quiesce_rejected") &&
                hasIdentity("world.system_quiesce_rejected"),
            "World-local quiesce failures lost their World or module identity.");
}

void TestStaticRemovalQuiesceProgress() {
    using First = StaticRemovalQuiesceProbe<0>;
    using Second = StaticRemovalQuiesceProbe<1>;
    First::Prepares = First::Commits = First::Aborts = 0;
    Second::Prepares = Second::Commits = Second::Aborts = 0;
    Runtime runtime;
    const auto module = runtime.Modules.RegisterHostGeneration("test.static.quiesce.progress");
    Require(static_cast<bool>(module), "Could not create Static removal owner.");
    const ModuleGenerationOwner owner{module.Value(), 1};
    Require(static_cast<bool>(runtime.Worlds.InstallStaticModuleBinding(owner)),
            "Could not install Static removal binding.");
    const auto attach = [&]<class Probe>(TypeId type) {
        const auto value = abi::MakeHostInjectedControlDescriptor<Probe>(
            type, {"StaticProbe", 11}, 0x7788u);
        const ControlDescriptorSnapshot descriptor{
            .Type = type, .Name = "StaticProbe",
            .Construction = value.Construction, .Size = value.Size,
            .Alignment = value.Alignment, .ContractHash = value.ContractHash,
            .Construct = value.Construct, .ConstructWithHost = value.ConstructWithHost,
            .Destroy = value.Destroy, .BindControl = value.BindControl,
            .GetSystemHost = value.GetSystemHost,
            .PrepareQuiesce = value.PrepareQuiesce,
            .CommitQuiesce = value.CommitQuiesce,
            .AbortQuiesce = value.AbortQuiesce,
            .Scope = abi::ObjectScope::Static,
        };
        Require(static_cast<bool>(runtime.Worlds.AttachStaticControl(
                    OpaqueControlRequest{owner, runtime.ResourceApi(), descriptor,
                                         std::make_shared<int>(1)})),
                "Could not attach Static removal participant.");
    };
    attach.template operator()<First>(101);
    attach.template operator()<Second>(102);
    Second::RejectPrepare = true;
    const auto rejected = runtime.Worlds.RemoveStaticModuleAtEpochBoundary(module.Value());
    Second::RejectPrepare = false;
    Require(!rejected && First::Prepares == 1 && First::Aborts == 1 &&
                First::Commits == 0 && Second::Commits == 0,
            "Static removal committed a participant before all Prepare votes succeeded.");
    Second::RejectCommit = true;
    const auto blocked = runtime.Worlds.RemoveStaticModuleAtEpochBoundary(module.Value());
    const auto retry = runtime.Worlds.RemoveStaticModuleAtEpochBoundary(module.Value());
    Second::RejectCommit = false;
    Require(!blocked && !retry && First::Prepares == 2 && Second::Prepares == 2 &&
                First::Commits == 1 && Second::Commits == 2 && First::Aborts == 1,
            "Static removal repeated committed participants or lost roll-forward progress.");
    Require(runtime.Worlds.RemoveStaticModuleAtEpochBoundary(module.Value()) &&
                First::Commits == 1 && Second::Commits == 3 &&
                First::ValidScope && Second::ValidScope &&
                !runtime.Worlds.HasStaticModuleBinding(owner),
            "Static removal did not finish the exact transaction.");
}

void TestPartialRollbackShutdownQuiesce() {
    using First = PartialRollbackQuiesceProbe<0>;
    using Second = PartialRollbackQuiesceProbe<1>;
    using Third = PartialRollbackQuiesceProbe<2>;
    using Fourth = PartialRollbackQuiesceProbe<3>;
    for (const bool local : {false, true}) for (const int mode : {0, 1, 2}) {
        const auto reset = []<class Probe>() {
            Probe::Prepares = Probe::Commits = Probe::Aborts = Probe::Destroys = Probe::InvalidCommits = 0;
            Probe::RejectPrepare = Probe::RejectCommit = Probe::RejectAbort = false;
            Probe::FirstToken = Probe::LastToken = {};
        };
        reset.template operator()<First>(); reset.template operator()<Second>();
        reset.template operator()<Third>(); reset.template operator()<Fourth>();
        PartialRollbackEvents::Count.store(0); PartialRollbackEvents::Values = {};
        PartialRollbackEvents::Worlds = nullptr; PartialRollbackEvents::Transaction = nullptr;
        PartialRollbackEvents::ReentryRefusals = 0; PartialRollbackEvents::InvalidReentry = false;
        Runtime runtime;
        const auto module = runtime.Modules.RegisterHostGeneration("test.partial.rollback.shutdown");
        Require(static_cast<bool>(module), "Could not create partial rollback owner.");
        const ModuleGenerationOwner owner{module.Value(), 1};
        auto code = std::make_shared<int>(1);
        std::weak_ptr<const void> codePin = code;
        WorldHandle world{};
        if (local) {
            auto created = runtime.Worlds.CreateWorld("PartialRollback", ValidationMode::Safe, WorldModuleMode::Manual);
            Require(static_cast<bool>(created), "Could not create partial rollback World.");
            world = created.Value();
            Require(static_cast<bool>(runtime.Worlds.InstallModuleBinding(world, owner)), "Could not install partial rollback World binding.");
        } else Require(static_cast<bool>(runtime.Worlds.InstallStaticModuleBinding(owner)), "Could not install partial rollback Static binding.");
        const auto attach = [&]<class Probe>(TypeId type) {
            const auto value = abi::MakeHostInjectedControlDescriptor<Probe>(type, {"PartialProbe", 12}, 0x7799u);
            const ControlDescriptorSnapshot descriptor{
                .Type = type, .Name = "PartialProbe", .Construction = value.Construction,
                .Size = value.Size, .Alignment = value.Alignment, .ContractHash = value.ContractHash,
                .Construct = value.Construct, .ConstructWithHost = value.ConstructWithHost,
                .Destroy = value.Destroy, .BindControl = value.BindControl, .GetSystemHost = value.GetSystemHost,
                .PrepareQuiesce = value.PrepareQuiesce, .CommitQuiesce = value.CommitQuiesce,
                .AbortQuiesce = value.AbortQuiesce,
                .Scope = local ? abi::ObjectScope::World : abi::ObjectScope::Static};
            OpaqueControlRequest request{owner, runtime.ResourceApi(), descriptor, code};
            Require(local ? static_cast<bool>(runtime.Worlds.AttachLocalControl(world, request)) :
                            static_cast<bool>(runtime.Worlds.AttachStaticControl(request)), "Could not attach partial rollback participant.");
        };
        attach.template operator()<First>(201); attach.template operator()<Second>(202);
        attach.template operator()<Third>(203); attach.template operator()<Fourth>(204);
        code.reset();
        const auto remove = [&] { return local ? runtime.Worlds.RemoveModuleFromWorldAtEpochBoundary(world, module.Value()) :
                                                   runtime.Worlds.RemoveStaticModuleAtEpochBoundary(module.Value()); };
        First::RejectAbort = true;
        Third::RejectPrepare = mode != 2;
        WorldQuiesceTransaction original;
        if (mode == 1) Require(!remove(), "Partial shutdown Prepare unexpectedly succeeded.");
        else {
            auto prepared = local ? runtime.Worlds.PrepareInstanceQuiescence(world, owner, abi::ObjectQuiesceReason::Reload) :
                                    runtime.Worlds.PrepareInstanceQuiescence(owner, abi::ObjectQuiesceReason::Reload);
            if (mode == 2) {
                Require(static_cast<bool>(prepared), "Could not prepare the partial Abort fixture.");
                original = std::move(prepared).Value();
                Require(!runtime.Worlds.AbortInstanceQuiescence(original), "Partial Abort unexpectedly restored every participant.");
                PartialRollbackEvents::Worlds = &runtime.Worlds; PartialRollbackEvents::Transaction = &original;
            }
            else Require(!prepared, "Partial Prepare unexpectedly succeeded.");
        }
        Require(First::Prepares == 1 && Second::Prepares == 1 && Third::Prepares == 1 &&
                    Fourth::Prepares == (mode == 2 ? 1 : 0) && First::Aborts == 1 && Second::Aborts == 1 &&
                    Third::Aborts == (mode == 2 ? 1 : 0) && Fourth::Aborts == (mode == 2 ? 1 : 0),
                "Partial rollback lost its original successful Prepare/逆序Abort set.");
        Require(WorldManagerMetadataTestAccess::QuiesceCount(runtime.Worlds) == 1 && !codePin.expired(),
                "Failed preparation lost its original single registry root or code pin.");
        Third::RejectPrepare = false;
        First::RejectCommit = true;
        const auto blocked = remove();
        std::cout << "Partial rollback shutdown: local=" << local << " mode=" << mode
                  << " blocked=" << !blocked << " commits=" << First::Commits << ',' << Second::Commits
                  << ',' << Third::Commits << ',' << Fourth::Commits << " invalid="
                  << First::InvalidCommits + Second::InvalidCommits + Third::InvalidCommits + Fourth::InvalidCommits << '\n';
        Require(!blocked && First::Commits == 1 && Second::Commits == 0 && Third::Commits == 0 && Fourth::Commits == 0 &&
                    First::Destroys + Second::Destroys + Third::Destroys + Fourth::Destroys == 0,
                "Shutdown committed an aborted/unprepared participant or destroyed a blocked object.");
        Require(WorldManagerMetadataTestAccess::QuiesceCount(runtime.Worlds) == 1 && !codePin.expired(),
                "A blocked original root grew another registry entry or released its code.");
        std::vector<int> expected = mode == 2 ? std::vector<int>{100, 101, 102, 103, 203, 202, 201, 200} :
                                               std::vector<int>{100, 101, 102, 201, 200};
        expected.push_back(300);
        Require(PartialRollbackEvents::Count.load() == expected.size() &&
                    std::equal(expected.begin(), expected.end(), PartialRollbackEvents::Values.begin()),
                "Prepare/逆Abort order or blocked remainder event order changed.");
        First::RejectCommit = false;
        if (!local && mode == 0) {
            const auto next = WorldManagerMetadataTestAccess::ExchangeQuiesceNext(runtime.Worlds, 0);
            const auto exhausted = remove();
            WorldManagerMetadataTestAccess::ExchangeQuiesceNext(runtime.Worlds, next);
            Require(!exhausted && First::Commits == 2 && Second::Commits == 0 && Third::Commits == 0 && Fourth::Commits == 0 &&
                        WorldManagerMetadataTestAccess::QuiesceCount(runtime.Worlds) == 1 && !codePin.expired() &&
                        First::Destroys + Second::Destroys + Third::Destroys + Fourth::Destroys == 0,
                    "Exhausted callback identity space completed or released the original root without Prepare.");
        }
        const auto completed = remove();
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(completed && First::Prepares == 1 && Second::Prepares == 2 && Third::Prepares == 2 &&
                    Fourth::Prepares == (mode == 2 ? 2 : 1) && First::Commits == 2 && Second::Commits == 1 &&
                    Third::Commits == 1 && Fourth::Commits == 1 &&
                    First::InvalidCommits + Second::InvalidCommits + Third::InvalidCommits + Fourth::InvalidCommits == 0 &&
                    First::Destroys == 1 && Second::Destroys == 1 && Third::Destroys == 1 && Fourth::Destroys == 1,
                "Shutdown failed to prepare its remainder with fresh tokens and retire every object exactly once.");
        const std::array<int, 8> completion{300, 101, 102, 103, 301, 302, 303, 0};
        expected.insert(expected.end(), completion.begin(), completion.end() - 1);
        Require(First::FirstToken == First::LastToken && Second::LastToken != First::FirstToken &&
                    Second::LastToken == Third::LastToken && Third::LastToken == Fourth::LastToken &&
                    (mode != 2 || Second::LastToken != Second::FirstToken) &&
                    PartialRollbackEvents::Count.load() == expected.size() + 4 &&
                    std::equal(expected.begin(), expected.end(), PartialRollbackEvents::Values.begin()),
                "Retirement did not retain original A token or use one fresh matching ordered Prepare/Commit round for its remainder.");
        Require(WorldManagerMetadataTestAccess::QuiesceCount(runtime.Worlds) == 0 && codePin.expired(),
                "Completed partial rollback kept its registry root or original code pin.");
        Require(!PartialRollbackEvents::InvalidReentry && (mode != 2 ||
                    (PartialRollbackEvents::ReentryRefusals == 8 && original.Phase() == WorldQuiescePhase::Retired)),
                "A retirement callback reentered its root or lost the original management handle.");
        if (local) Require(!runtime.Worlds.HasModuleBinding(world, owner), "Partial rollback World retained its removed binding.");
    }
}

void TestWorldQuiesceTransactionAutomaticAbort() {
    TransactionOwnedQuiesceControl::PrepareCalls.store(
        0, std::memory_order_release);
    TransactionOwnedQuiesceControl::AbortCalls.store(
        0, std::memory_order_release);
    constexpr abi::StringView controlName{
        "TransactionOwnedQuiesceControl",
        sizeof("TransactionOwnedQuiesceControl") - 1};
    constexpr auto controlValue =
        abi::MakeHostInjectedControlDescriptor<
            TransactionOwnedQuiesceControl>(
            MakeTypeId("test.quiesce.transaction_owned"),
            controlName,
            0x7788u);

    Runtime runtime;
    const auto world = runtime.Worlds.CreateWorld(
        "WorldQuiesceTransactionAutomaticAbort",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    const auto module = runtime.Modules.RegisterModule(
        "test.world_quiesce_transaction_automatic_abort");
    Require(world && module,
            "Could not create transaction-owned Quiesce fixtures.");
    const ModuleGenerationOwner owner{module.Value(), 1};
    const ControlDescriptorSnapshot control{
        .Type = controlValue.Type,
        .Name = "TransactionOwnedQuiesceControl",
        .Construction = controlValue.Construction,
        .Size = controlValue.Size,
        .Alignment = controlValue.Alignment,
        .ContractHash = controlValue.ContractHash,
        .Construct = controlValue.Construct,
        .ConstructWithHost = controlValue.ConstructWithHost,
        .Destroy = controlValue.Destroy,
        .BindControl = controlValue.BindControl,
        .GetSystemHost = controlValue.GetSystemHost,
        .PrepareQuiesce = controlValue.PrepareQuiesce,
        .CommitQuiesce = controlValue.CommitQuiesce,
        .AbortQuiesce = controlValue.AbortQuiesce,
        .CaptureState = controlValue.CaptureState,
        .RestoreState = controlValue.RestoreState,
    };
    Require(static_cast<bool>(runtime.Worlds.AttachLocalControl(
                world.Value(),
                OpaqueControlRequest{
                    owner,
                    runtime.ResourceApi(),
                    control,
                    std::make_shared<int>(1)})),
            "Could not attach the transaction-owned Quiesce Control.");

    auto prepared = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(static_cast<bool>(prepared),
            "Could not Prepare the transaction-owned Quiesce fixture.");
    const auto rejected = runtime.Worlds.PrepareReplacement(
        owner,
        owner,
        {},
        {},
        {},
        std::move(prepared).Value(),
        {});
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "world.replacement_owner_invalid" &&
                TransactionOwnedQuiesceControl::AbortCalls.load(
                    std::memory_order_acquire) == 1,
            "An early replacement failure did not automatically Abort its unique Quiesce token.");

    constexpr std::size_t attempts = 80;
    for (std::size_t attempt = 0; attempt < attempts; ++attempt) {
        auto retry = runtime.Worlds.PrepareInstanceQuiescence(owner);
        Require(static_cast<bool>(retry),
                "Dropping Prepared transactions exhausted the bounded Quiesce registry.");
    }
    Require(
        TransactionOwnedQuiesceControl::PrepareCalls.load(
            std::memory_order_acquire) == attempts + 1 &&
            TransactionOwnedQuiesceControl::AbortCalls.load(
                std::memory_order_acquire) == attempts + 1,
        "Prepared transaction destruction did not restore admission exactly once.");
}

void TestQuiesceCaptureTargetInventory() {
    Runtime runtime;
    auto module = runtime.Modules.RegisterHostGeneration("test.quiesce.inventory");
    Require(static_cast<bool>(module), "Could not create capture inventory module.");
    const ModuleGenerationOwner owner{module.Value(), 1}, next{module.Value(), 2};
    const auto value = abi::MakeHostInjectedControlDescriptor<TransactionOwnedQuiesceControl>(
        MakeTypeId("test.quiesce.inventory.first"), {"Inventory", 9}, 0x7711u);
    ControlDescriptorSnapshot descriptor{
        .Type = value.Type, .Name = "Inventory", .Construction = value.Construction,
        .Size = value.Size, .Alignment = value.Alignment, .ContractHash = value.ContractHash,
        .Construct = value.Construct, .ConstructWithHost = value.ConstructWithHost,
        .Destroy = value.Destroy, .BindControl = value.BindControl,
        .RestoreState = value.RestoreState};
    descriptor.Scope = abi::ObjectScope::Static;
    descriptor.PrepareQuiesce = nullptr;
    descriptor.CommitQuiesce = nullptr;
    descriptor.AbortQuiesce = nullptr;
    descriptor.CaptureState = [](const void*, abi::ObjectStateWriter* writer, abi::ModuleError*) noexcept -> std::uint32_t {
        const std::uint8_t marker = 73;
        return writer->Write(writer->UserData, &marker, sizeof(marker));
    };
    Require(static_cast<bool>(runtime.Worlds.AttachStaticControl(
        {owner, runtime.ResourceApi(), descriptor, std::make_shared<int>(1)})), "Could not attach no-hook capture target.");
    auto transaction = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(static_cast<bool>(transaction), "Could not Prepare no-hook target inventory.");
    auto later = descriptor;
    later.Type = MakeTypeId("test.quiesce.inventory.later");
    Require(static_cast<bool>(runtime.Worlds.AttachStaticControl(
        {owner, runtime.ResourceApi(), later, std::make_shared<int>(1)})), "Could not attach later capture target.");
    auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
    Require(captured && captured.Value().HadStaticScope && captured.Value().StaticControls.size() == 1 &&
        captured.Value().StaticControls.at(descriptor.Type) == std::vector<std::uint8_t>{73} &&
        !captured.Value().StaticControls.contains(later.Type), "Capture rescanned production or skipped a no-hook target.");
    Require(static_cast<bool>(runtime.Worlds.AbortInstanceQuiescence(transaction.Value())), "Inventory Abort failed.");
    auto again = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(static_cast<bool>(again), "Inventory reprepare failed.");
    auto stale = runtime.Worlds.PrepareReplacement(owner, next, {}, {}, captured.Value(),
        std::move(again).Value(), std::make_shared<int>(2));
    Require(!stale && stale.GetError().Code() == "module.invalid_world_state_snapshot",
        "A snapshot from another transaction authorized replacement.");
    again = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(static_cast<bool>(again), "Inventory forgery reprepare failed.");
    WorldManager::OwnedStateSnapshot forged;
    forged.Owner = owner;
    forged.HadStaticScope = true;
    forged.StaticControls.emplace(descriptor.Type, std::vector<std::uint8_t>{73});
    forged.StaticControls.emplace(later.Type, std::vector<std::uint8_t>{73});
    auto fabricated = runtime.Worlds.PrepareReplacement(owner, next, {}, {}, forged,
        std::move(again).Value(), std::make_shared<int>(2));
    Require(!fabricated && fabricated.GetError().Code() == "module.invalid_world_state_snapshot",
        "A hand-built snapshot authorized replacement without Host provenance.");
    again = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(static_cast<bool>(again), "Inventory scope reprepare failed.");
    captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(again.Value());
    Require(captured && captured.Value().StaticControls.size() == 2, "Fresh inventory did not include both targets.");
    captured.Value().StaticControls.erase(later.Type);
    auto narrowed = runtime.Worlds.PrepareReplacement(owner, next, {}, {}, captured.Value(),
        std::move(again).Value(), std::make_shared<int>(2));
    Require(!narrowed && narrowed.GetError().Code() == "module.invalid_world_state_snapshot",
        "Modified capture inventory authorized replacement.");
}

void TestCaptureWriterFailureIsSticky() {
    static bool reject = true;
    static bool stayedRejected = false;
    Runtime runtime;
    auto module = runtime.Modules.RegisterHostGeneration("test.capture.writer.failure");
    Require(static_cast<bool>(module), "Could not create capture writer fixture.");
    const ModuleGenerationOwner owner{module.Value(), 1};
    const auto raw = abi::MakeHostInjectedControlDescriptor<TransactionOwnedQuiesceControl>(
        MakeTypeId("test.capture.writer.failure.control"), {"Writer", 6}, 0x7712u);
    ControlDescriptorSnapshot descriptor{.Type = raw.Type, .Name = "Writer", .Construction = raw.Construction,
        .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
        .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost, .Destroy = raw.Destroy,
        .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
    descriptor.Scope = abi::ObjectScope::Static;
    descriptor.CaptureState = [](const void*, abi::ObjectStateWriter* writer, abi::ModuleError*) noexcept -> std::uint32_t {
        const std::uint8_t marker = 29;
        if (!reject) return writer->Write(writer->UserData, &marker, sizeof(marker));
        const auto first = writer->Write(writer->UserData, nullptr, 1);
        const auto later = writer->Write(writer->UserData, &marker, sizeof(marker));
        const auto empty = writer->Write(writer->UserData, nullptr, 0);
        stayedRejected = first == 0 && later == 0 && empty == 0;
        return 1; // The Host must retain the first refusal even if a provider ignores it.
    };
    Require(runtime.Worlds.AttachStaticControl({owner, runtime.ResourceApi(), descriptor, std::make_shared<int>(1)}).IsSuccess(),
        "Could not attach capture writer fixture.");
    reject = true; stayedRejected = false;
    auto transaction = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(transaction.IsSuccess(), "Could not quiesce capture writer fixture.");
    auto failed = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
    Require(!failed && runtime.Worlds.AbortInstanceQuiescence(transaction.Value()).IsSuccess(),
        "A refused writer published partial state or failed to return its original transaction.");
    reject = false;
    transaction = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(transaction.IsSuccess(), "Could not retry capture after writer refusal.");
    auto recovered = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
    Require(recovered && recovered.Value().StaticControls.at(descriptor.Type) == std::vector<std::uint8_t>{29} &&
        runtime.Worlds.AbortInstanceQuiescence(transaction.Value()).IsSuccess(),
        "A failed capture polluted a fresh writer or the old object.");
    auto second = descriptor; second.Type = MakeTypeId("test.capture.writer.second");
    Require(runtime.Worlds.AttachStaticControl({owner, runtime.ResourceApi(), second, std::make_shared<int>(1)}).IsSuccess(),
        "Could not attach a second capture quota consumer.");
    transaction = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(transaction.IsSuccess(), "Could not quiesce aggregate capture quota.");
    auto limited = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(), 0, 1);
    Require(!limited && limited.GetError().Code() == "world.state_capture_budget_exceeded" &&
        recovered.Value().StaticControls.size() == 1 &&
        runtime.Worlds.AbortInstanceQuiescence(transaction.Value()).IsSuccess(),
        "Capture did not share its byte limit across targets or changed an old snapshot.");
    transaction = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(transaction.IsSuccess(), "Could not retry aggregate capture quota.");
    auto exact = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(), 0, 2);
    Require(exact && exact.Value().StaticControls.size() == 2 &&
        runtime.Worlds.AbortInstanceQuiescence(transaction.Value()).IsSuccess(),
        "A fresh capture did not accept an exactly fitting aggregate payload.");
    Require(stayedRejected, "World capture writer resumed accepting writes after its first refusal.");
}

void TestNativeCaptureSnapshotOwnsHostBudget(bool withDirectory = true) {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "Could not create native capture budget.");
    auto ledger = std::shared_ptr<BudgetLedger>(std::move(created).Value());
    auto made = LocationDirectory::Create(8801, ledger, 1);
    Require(made.IsSuccess(), "Could not create native capture Host directory.");
    auto directory = std::move(made).Value();
    auto root = std::make_shared<int>(1);
    Runtime runtime;
    if (withDirectory) {
        Require(runtime.Worlds.BindLocationObjectHost(directory, root,
            [](const std::shared_ptr<void>&, WorldManager*, LocationDirectory*) noexcept { return false; }).IsSuccess(),
            "Could not bind native capture Host budget.");
    } else {
        Require(runtime.Worlds.BindHostAccessRegistry(8802, ledger).IsSuccess(),
            "Could not bind native capture budget without a Location directory.");
    }
    auto module = runtime.Modules.RegisterHostGeneration("test.capture.native.budget");
    Require(module.IsSuccess(), "Could not register native capture module.");
    const auto raw = abi::MakeHostInjectedControlDescriptor<TransactionOwnedQuiesceControl>(
        MakeTypeId("test.capture.native.budget.control"), {"Native budget", 13}, 0x7714u);
    ControlDescriptorSnapshot descriptor{.Type = raw.Type, .Name = "Native budget", .Construction = raw.Construction,
        .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
        .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost, .Destroy = raw.Destroy,
        .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
    descriptor.Scope = abi::ObjectScope::Static;
    static unsigned captureCalls = 0;
    descriptor.CaptureState = [](const void*, abi::ObjectStateWriter* writer, abi::ModuleError*) noexcept -> std::uint32_t {
        ++captureCalls;
        const std::array<std::uint8_t, 4> bytes{1, 2, 3, 4};
        return writer->Write(writer->UserData, bytes.data(), 1) &&
            writer->Write(writer->UserData, bytes.data() + 1, 3);
    };
    const ModuleGenerationOwner owner{module.Value(), 1};
    Require(runtime.Worlds.AttachStaticControl({owner, runtime.ResourceApi(), descriptor, std::make_shared<int>(1)}).IsSuccess(),
        "Could not attach native budget capture object.");
    auto transaction = runtime.Worlds.PrepareInstanceQuiescence(owner);
    Require(transaction.IsSuccess(), "Could not quiesce native budget capture.");
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    const auto callsBefore = captureCalls;
    budget_ledger_test::SetAdmissionHook([](BudgetSubsystem subsystem) noexcept {
        return subsystem != BudgetSubsystem::Runtime;
    });
    auto denied = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(), 0, 4);
    budget_ledger_test::SetAdmissionHook(nullptr);
    Require(!denied && captureCalls == callsBefore && ledger->Snapshot().Global.ChargedBytes == baseline,
        "Capture entered a callback or leaked storage after its Host budget was denied");
    auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(), 0, 4);
    Require(captured &&
        captured.Value().StaticControls.at(descriptor.Type) == std::vector<std::uint8_t>({1, 2, 3, 4}),
        "A native-only capture lost its Host-owned storage or complete payload.");
    const auto charged = ledger->Snapshot().Global.ChargedBytes;
    Require(charged > baseline, "Native-only capture retained uncharged Host buffers.");
    auto copy = captured.Value();
    Require(ledger->Snapshot().Global.ChargedBytes == baseline + 2 * (charged - baseline),
        "A copied capture shared or duplicated its budget refund.");
    copy = {};
    Require(ledger->Snapshot().Global.ChargedBytes == charged, "Snapshot copy did not return its own storage charge.");
    captured = decltype(captured)::Failure("released", "released");
    Require(ledger->Snapshot().Global.ChargedBytes == baseline &&
        runtime.Worlds.AbortInstanceQuiescence(transaction.Value()).IsSuccess(),
        "Native snapshot buffers and their original charge did not retire together.");
}

void TestQuiesceInstalledTargetDrift() {
    unsigned accepted = 0;
    for (const bool isStatic : {true, false}) for (unsigned mode = 0; mode != 9; ++mode) {
        if (isStatic && mode == 5) continue; // OwnerAll intentionally covers every scope.
        Runtime runtime;
        auto module = runtime.Modules.RegisterHostGeneration("test.quiesce.installed.drift");
        auto world = runtime.Worlds.CreateWorld("drift", ValidationMode::Safe, WorldModuleMode::Manual);
        Require(module && world, "Could not establish installed drift scope.");
        const ModuleGenerationOwner owner{module.Value(), 1}, next{module.Value(), 2};
        auto installed = isStatic ? runtime.Worlds.PrepareStaticInstall(owner, runtime.ResourceApi(), {}, std::make_shared<int>(1)) :
            runtime.Worlds.PrepareInstall(world.Value(), owner, runtime.ResourceApi(), {}, std::make_shared<int>(1));
        Require(installed && runtime.Worlds.BuildCandidatePlan(installed.Value()), "Could not prepare real empty installation.");
        Require(runtime.Worlds.Commit(installed.Value()).IsSuccess(), "Could not publish real installation.");
        runtime.Worlds.Retire(installed.Value());
        Require(isStatic ? runtime.Worlds.HasStaticModuleBinding(owner) : runtime.Worlds.HasModuleBinding(world.Value(), owner),
            "Drift scenario lacks its actual generation pin.");
        const auto raw = abi::MakeHostInjectedControlDescriptor<TransactionOwnedQuiesceControl>(
            MakeTypeId("test.quiesce.installed.first"), {"Installed", 9}, 0x7712u);
        ControlDescriptorSnapshot descriptor{
            .Type = raw.Type, .Name = "Installed", .Construction = raw.Construction,
            .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
            .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost,
            .Destroy = raw.Destroy, .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
        descriptor.PrepareQuiesce = raw.PrepareQuiesce;
        descriptor.CommitQuiesce = raw.CommitQuiesce;
        descriptor.AbortQuiesce = raw.AbortQuiesce;
        descriptor.Scope = isStatic ? abi::ObjectScope::Static : abi::ObjectScope::World;
        descriptor.CaptureState = [](const void*, abi::ObjectStateWriter* writer, abi::ModuleError*) noexcept -> std::uint32_t {
            const std::uint8_t value = 73; return writer->Write(writer->UserData, &value, 1);
        };
        const auto attach = [&](const auto& value) {
            OpaqueControlRequest request{owner, runtime.ResourceApi(), value, std::make_shared<int>(1)};
            return isStatic ? runtime.Worlds.AttachStaticControl(request) : runtime.Worlds.AttachLocalControl(world.Value(), request);
        };
        Require(attach(descriptor).IsSuccess(), "Could not attach installed first object.");
        if (mode >= 7) {
            const auto aborts = TransactionOwnedQuiesceControl::AbortCalls.load();
            auto removal = isStatic ? runtime.Worlds.PrepareStaticUninstall(owner) : runtime.Worlds.PrepareUninstall(world.Value(), owner);
            Require(removal.IsSuccess(), "Could not stage real uninstall.");
            if (mode == 8) Require(runtime.Worlds.BuildCandidatePlan(removal.Value()).IsSuccess(), "Could not build uninstall plan.");
            auto late = descriptor; late.Type = MakeTypeId("test.quiesce.uninstall.late");
            Require(attach(late).IsSuccess(), "Could not attach after uninstall preparation.");
            auto rejected = mode == 7 ? runtime.Worlds.PreflightReplacement(removal.Value()) : runtime.Worlds.Commit(removal.Value());
            Require(!rejected && rejected.GetError().Code() == "world.quiescence_targets_changed", "Uninstall accepted unprepared retirement targets.");
            runtime.Worlds.Cancel(removal.Value());
            Require(TransactionOwnedQuiesceControl::AbortCalls.load() == aborts + 1 &&
                (isStatic ? runtime.Worlds.HasStaticModuleBinding(owner) : runtime.Worlds.HasModuleBinding(world.Value(), owner)) &&
                (isStatic ? runtime.Worlds.GetStaticOpaque(late.Type) != nullptr : runtime.Worlds.GetLocalOpaque(world.Value(), late.Type) != nullptr),
                "Rejected uninstall lost its binding, late object or original Abort.");
            continue;
        }
        auto transaction = isStatic ? runtime.Worlds.PrepareInstanceQuiescence(owner) :
            runtime.Worlds.PrepareInstanceQuiescence(world.Value(), owner);
        Require(transaction.IsSuccess(), "Could not freeze installed targets.");
        auto later = descriptor; later.Type = MakeTypeId("test.quiesce.installed.later");
        const auto aborts = TransactionOwnedQuiesceControl::AbortCalls.load();
        if (mode == 1 || mode == 2) {
            auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
            Require(captured.IsSuccess(), "Could not Capture prior to staging.");
            auto replacement = runtime.Worlds.PrepareReplacement(owner, next, {}, {}, captured.Value(),
                std::move(transaction).Value(), std::make_shared<int>(2));
            Require(replacement.IsSuccess(), "Unchanged target set must stage.");
            if (mode == 2) Require(runtime.Worlds.BuildCandidatePlan(replacement.Value()).IsSuccess(), "Could not build drift candidate plan.");
            Require(attach(later).IsSuccess(), "Could not attach after Stage.");
            auto rejected = mode == 1 ? runtime.Worlds.PreflightReplacement(replacement.Value()) : runtime.Worlds.Commit(replacement.Value());
            Require(!rejected && rejected.GetError().Code() == "world.quiescence_targets_changed", "Final publication did not reject target drift.");
            runtime.Worlds.Cancel(replacement.Value());
            Require(TransactionOwnedQuiesceControl::AbortCalls.load() == aborts + 1, "Candidate Abort touched the late object.");
            Require(isStatic ? runtime.Worlds.GetStaticOpaque(later.Type) != nullptr : runtime.Worlds.GetLocalOpaque(world.Value(), later.Type) != nullptr,
                "Rejected publication retired the late object.");
            continue;
        }
        if (mode == 3) {
            auto committed = runtime.Worlds.CommitInstanceQuiescence(transaction.Value());
            Require(committed && !committed.Value().HasBlockers(), "Direct unchanged Commit failed.");
            Require(attach(later).IsSuccess(), "Late attachment after direct Commit failed.");
            const auto prepares = TransactionOwnedQuiesceControl::PrepareCalls.load();
            const auto removed = isStatic ? runtime.Worlds.RemoveStaticsOwnedBy(owner.Module) : runtime.Worlds.RemoveLocalsOwnedBy(owner.Module);
            Require(removed == 2 && TransactionOwnedQuiesceControl::PrepareCalls.load() == prepares + 1,
                "A late object borrowed another object's committed retirement authorization.");
            continue;
        }
        if (mode == 4 || mode == 5) {
            auto unrelatedModule = runtime.Modules.RegisterHostGeneration("test.quiesce.unrelated");
            Require(unrelatedModule.IsSuccess(), "Could not establish unrelated owner.");
            OpaqueControlRequest request{mode == 4 ? ModuleGenerationOwner{unrelatedModule.Value(), 1} : owner,
                runtime.ResourceApi(), later, std::make_shared<int>(1)};
            if (mode == 5) {
                auto other = runtime.Worlds.CreateWorld("unrelated-scope", ValidationMode::Safe, WorldModuleMode::Manual);
                Require(other && runtime.Worlds.AttachLocalControl(other.Value(), request), "Could not attach outside scoped coverage.");
            } else Require((isStatic ? runtime.Worlds.AttachStaticControl(request) : runtime.Worlds.AttachLocalControl(world.Value(), request)).IsSuccess(),
                "Could not attach unrelated owner.");
            auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
            Require(captured.IsSuccess(), "Unrelated change invalidated Capture.");
            auto replacement = runtime.Worlds.PrepareReplacement(owner, next, {}, {}, captured.Value(),
                std::move(transaction).Value(), std::make_shared<int>(2));
            Require(replacement && runtime.Worlds.BuildCandidatePlan(replacement.Value()), "Unrelated owner/scope blocked exact retirement coverage.");
            Require(runtime.Worlds.Commit(replacement.Value()).IsSuccess(), "Unrelated owner/scope blocked Commit.");
            runtime.Worlds.Retire(replacement.Value());
            continue;
        }
        if (mode == 6) {
            const auto removed = isStatic ? runtime.Worlds.RemoveStaticsOwnedBy(owner.Module) : runtime.Worlds.RemoveLocalsOwnedBy(owner.Module);
            Require(removed == 1, "Could not replace the selected object at equal cardinality.");
            later.Type = descriptor.Type;
        }
        Require(attach(later).IsSuccess(), "Could not attach late same-owner object.");
        auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
        Require(captured.IsSuccess(), "Frozen capture must remain readable.");
        const auto& controls = isStatic ? captured.Value().StaticControls : captured.Value().Worlds.front().Controls;
        Require(controls.size() == 1 && (mode == 6 || !controls.contains(later.Type)), "Capture expanded its frozen target set.");
        auto direct = runtime.Worlds.CommitInstanceQuiescence(transaction.Value());
        Require(!direct && direct.GetError().Code() == "world.quiescence_targets_changed" && transaction.Value().Phase() == WorldQuiescePhase::Prepared,
            "Direct Commit widened its prepared set or lost abortability.");
        auto replacement = runtime.Worlds.PrepareReplacement(owner, next, {}, {}, captured.Value(),
            std::move(transaction).Value(), std::make_shared<int>(2));
        if (replacement) {
            auto preflight = runtime.Worlds.PreflightReplacement(replacement.Value());
            std::cerr << "installed-drift " << (isStatic ? "Static" : "World")
                << " Stage=accepted Preflight=" << (preflight ? "accepted" : preflight.GetError().Code()) << '\n';
            ++accepted;
        } else Require(replacement.GetError().Code() == "world.quiescence_targets_changed", "Drift rejected for an unrelated reason.");
        Require(TransactionOwnedQuiesceControl::AbortCalls.load() == aborts + 1, "Failed replacement did not Abort exactly its original participant.");
    }
    Require(accepted == 0, "Installed target drift was accepted before candidate construction.");
}

void TestPublishedQuiesceRetirementInventory() {
    using First = StaticRemovalQuiesceProbe<33>;
    using Second = StaticRemovalQuiesceProbe<34>;
    for (unsigned mode = 0; mode != 5; ++mode) {
        const bool isStatic = mode == 0 || mode == 2;
        First::Prepares = First::Commits = First::Aborts = First::Destroys = 0;
        Second::Prepares = Second::Commits = Second::Aborts = Second::Destroys = 0;
        First::RejectCommit = false; Second::RejectCommit = true;
        Runtime runtime;
        auto module = runtime.Modules.RegisterHostGeneration("test.quiesce.published");
        auto world = runtime.Worlds.CreateWorld("published-retirement", ValidationMode::Safe, WorldModuleMode::Manual);
        Require(module && world, "Could not establish publication retirement scope.");
        const ModuleGenerationOwner owner{module.Value(), 1}, next{module.Value(), 2};
        auto installed = isStatic ? runtime.Worlds.PrepareStaticInstall(owner, runtime.ResourceApi(), {}, std::make_shared<int>(1)) :
            runtime.Worlds.PrepareInstall(world.Value(), owner, runtime.ResourceApi(), {}, std::make_shared<int>(1));
        Require(installed && runtime.Worlds.BuildCandidatePlan(installed.Value()) && runtime.Worlds.Commit(installed.Value()), "Could not install publication retirement scope.");
        runtime.Worlds.Retire(installed.Value());
        const auto attach = [&]<class Object>(TypeId type) {
            const auto raw = abi::MakeHostInjectedControlDescriptor<Object>(type, {"Retire", 6}, type);
            ControlDescriptorSnapshot descriptor{
                .Type = raw.Type, .Name = "Retire", .Construction = raw.Construction,
                .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
                .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost,
                .Destroy = raw.Destroy, .BindControl = raw.BindControl};
            descriptor.PrepareQuiesce = raw.PrepareQuiesce; descriptor.CommitQuiesce = raw.CommitQuiesce; descriptor.AbortQuiesce = raw.AbortQuiesce;
            descriptor.CaptureState = [](const void*, abi::ObjectStateWriter*, abi::ModuleError*) noexcept -> std::uint32_t { return 1; };
            descriptor.Scope = isStatic ? abi::ObjectScope::Static : abi::ObjectScope::World;
            OpaqueControlRequest request{owner, runtime.ResourceApi(), descriptor, std::make_shared<int>(1)};
            Require((isStatic ? runtime.Worlds.AttachStaticControl(request) : runtime.Worlds.AttachLocalControl(world.Value(), request)).IsSuccess(),
                "Could not attach publication retirement object.");
        };
        attach.template operator()<First>(1); attach.template operator()<Second>(2);
        auto candidate = [&]() -> Result<WorldChangeCandidate> {
            if (mode == 2) return runtime.Worlds.PrepareStaticUninstall(owner);
            if (mode == 3) return runtime.Worlds.PrepareUninstall(world.Value(), owner);
            if (mode == 4) {
                Require(runtime.Worlds.RequestPause(world.Value(), "test.retirement", "Pause before real World destruction.").IsSuccess(), "Could not request destroy pause.");
                runtime.Worlds.FinalizePauses();
                return runtime.Worlds.PrepareDestroy(world.Value());
            }
            auto transaction = isStatic ? runtime.Worlds.PrepareInstanceQuiescence(owner) : runtime.Worlds.PrepareInstanceQuiescence(world.Value(), owner);
            Require(transaction.IsSuccess(), "Could not prepare publication retirement transaction.");
            auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
            Require(captured.IsSuccess(), "Could not capture publication retirement transaction.");
            return runtime.Worlds.PrepareReplacement(owner, next, {}, {}, captured.Value(), std::move(transaction).Value(), std::make_shared<int>(2));
        }();
        Require(candidate && runtime.Worlds.BuildCandidatePlan(candidate.Value()), "Could not prepare legitimate retirement publication.");
        WorldCommitReport report;
        Require(runtime.Worlds.Commit(candidate.Value(), &report) && report.Quiesce.HasBlockers(), "Commit blocker did not accompany legal publication.");
        Require(First::Commits == 1 && Second::Commits == 1 && !First::Destroys && !Second::Destroys, "Publication lost retained original objects.");
        if (mode == 4) Require(!runtime.Worlds.Get(world.Value()), "Destroyed World was not extracted from active slots.");
        else Require(isStatic ? runtime.Worlds.GetStaticOpaque(1) == nullptr : runtime.Worlds.GetLocalOpaque(world.Value(), 1) == nullptr,
            "Old objects remained in the production index.");
        Require(!runtime.Worlds.Retire(candidate.Value()) && First::Commits == 1 && Second::Commits == 2,
            "Published retirement did not retry exactly the blocked old participant.");
        Second::RejectCommit = false;
        Require(runtime.Worlds.Retire(candidate.Value()) && First::Commits == 1 && Second::Commits == 3 &&
            First::Destroys == 1 && Second::Destroys == 1, "Published retirement could not release its original targets.");
    }
}

void TestExpansionAndScopedPorts() {
    EventLog events;
    WorldManager worlds(events);
    Executor executor;
    std::vector<int> order;
    std::mutex mutex;
    LeafHost first("First", 10, order, mutex);
    LeafHost second("Second", 20, order, mutex);
    OrchestratingHost parent(first.Id(), second.Id());
    Require(static_cast<bool>(first.Connect(parent)), "First leaf did not connect.");
    Require(static_cast<bool>(second.Connect(parent)), "Second leaf did not connect.");
    auto update = parent.BeginUpdate();
    Require(update.DeclareCheckPoint(InputPointSpec) && update.Commit(),
            "Could not declare the 1:N metadata CheckPoint.");

    HostBuildContext context;
    auto erased = parent.BuildErased(context);
    Require(static_cast<bool>(erased), "The parent could not pull child packages.");
    const auto* package = erased.Value().As<SchedulerCommand>();
    Require(package != nullptr && package->Nodes.size() == 4,
            "1:N translation did not produce four execution nodes.");
    Require(package->Exports.size() == 2,
            "Equal ports from different child Hosts collided.");
    Require(package->Placements.size() == 2 &&
                package->Accesses.size() == 2,
            "1:N translation dropped CheckPoint or access metadata.");
    for (const auto& placement : package->Placements) {
        Require(placement.Boundary.Entries.size() == 1 &&
                    placement.Boundary.Exits.size() == 1 &&
                    placement.Boundary.Entries.front().ExpansionIndex == 0 &&
                    placement.Boundary.Exits.front().ExpansionIndex == 1,
                "1:N CheckPoint placement did not map to Entry/Exit boundaries.");
    }
    for (const auto& access : package->Accesses) {
        Require(access.Boundary.Entries.size() == 1 &&
                    access.Boundary.Exits.size() == 1 &&
                    access.Boundary.Entries.front().ExpansionIndex == 0 &&
                    access.Boundary.Exits.front().ExpansionIndex == 1,
                "1:N command access did not map to Entry/Exit boundaries.");
    }
    auto unconsumed = *package;
    unconsumed.Accesses.front().Consumer = 0;
    auto rejected = executor.Compile(
        unconsumed, AmbiguousAccessPolicy::Reject);
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "scheduler.unconsumed_access_domain",
            "Scheduler Root accepted an unconsumed command access domain.");
    auto graph = executor.Compile(
        *package, AmbiguousAccessPolicy::Reject);
    Require(static_cast<bool>(graph), "Expanded graph compilation failed.");
    auto report = executor.Execute(
        graph.Value(), ScopeExecutionSnapshot{});
    Require(!report.CoreFatal && report.Executed == 4,
            "Expanded graph execution failed.");
    Require(order == std::vector<int>({10, 11, 20, 21}),
            "Parent port orchestration did not connect Exit to Entry.");
}

void TestLayerPullAndContextResolution() {
    EventLog events;
    std::vector<std::string> pulls;
    std::atomic<std::size_t> runs{0};
    auto probe = std::make_shared<LayerProbe>(LayerProbe{&pulls, &runs});
    ScriptHost script(probe);
    ForwardHost<EcsCommand, ScriptCommand> ecs("ECS", "ECS");
    ForwardHost<LayerWorldCommand, EcsCommand> world("World", "World");
    StaticLayerHost statics;
    SchedulerSystemHost scheduler("Scheduler", ModuleHandle{});
    Require(static_cast<bool>(script.Connect(ecs)), "Script -> ECS failed.");
    Require(static_cast<bool>(ecs.Connect(world)), "ECS -> World failed.");
    Require(static_cast<bool>(world.Connect(statics)), "World -> Static failed.");
    Require(static_cast<bool>(statics.Connect(scheduler)),
            "Static -> Scheduler failed.");
    HostBuildContext build;
    auto package = scheduler.BuildErased(build);
    Require(static_cast<bool>(package), "The five-layer pull failed.");
    Require(
        pulls == std::vector<std::string>({"Script", "ECS", "World", "Static"}),
        "SystemHost packages were not pulled bottom-up.");

    Runtime runtime;
    LocalCapability local{7};
    StaticCapability global{11};
    SiblingCapability hidden{13};
    SchedulerSystemHost child("Child", ModuleHandle{});
    SchedulerSystemHost sibling("Sibling", ModuleHandle{});
    Require(static_cast<bool>(child.ProvideContext(local)),
            "Could not provide a Local Context.");
    Require(static_cast<bool>(runtime.Worlds.GetStaticSystemHost()
                                  .ProvideContext(global)),
            "Could not provide a Static Context.");
    Require(static_cast<bool>(sibling.ProvideContext(hidden)),
            "Could not provide a sibling Context.");
    Require(static_cast<bool>(child.Connect(runtime.Worlds.GetStaticSystemHost())),
            "Context child did not connect.");
    Require(static_cast<bool>(sibling.Connect(runtime.Worlds.GetStaticSystemHost())),
            "Context sibling did not connect.");
    int bound = 0;
    int executed = 0;
    auto update = child.BeginUpdate();
    Require(static_cast<bool>(update.Bind<ContextCommand>(
                CommandSpec{.Name = "Context"},
                &bound,
                &executed)),
            "Could not bind the Context command.");
    Require(static_cast<bool>(update.Commit()),
            "Could not publish the Context command.");
    auto run = runtime.Scheduling.Run(1);
    Require(static_cast<bool>(run) && bound == 18 && executed == 18,
            "A command did not resolve current/ancestor Contexts.");

    Runtime rejected;
    SchedulerSystemHost requester("Requester", ModuleHandle{});
    SchedulerSystemHost provider("Provider", ModuleHandle{});
    Require(static_cast<bool>(provider.ProvideContext(hidden)),
            "Could not provide the rejected sibling Context.");
    Require(static_cast<bool>(requester.Connect(
                rejected.Worlds.GetStaticSystemHost())),
            "Requester did not connect.");
    Require(static_cast<bool>(provider.Connect(
                rejected.Worlds.GetStaticSystemHost())),
            "Provider did not connect.");
    auto rejectedUpdate = requester.BeginUpdate();
    Require(static_cast<bool>(rejectedUpdate.Bind<SiblingAccessCommand>(
                CommandSpec{.Name = "SiblingAccess"})),
            "Could not bind sibling access probe.");
    Require(static_cast<bool>(rejectedUpdate.Commit()),
            "Could not publish sibling access probe.");
    auto rejectedPrepare = rejected.Scheduling.Prepare();
    Require(!rejectedPrepare &&
                rejectedPrepare.GetError().Code() ==
                    "system_host.command_bind_failed",
            "A sibling Context leaked into command resolution.");
}

void TestRevisionAffinityAndFailure() {
    Runtime runtime;
    CountingHost host("Counting", ModuleHandle{});
    Require(static_cast<bool>(host.Connect(runtime.Worlds.GetStaticSystemHost())),
            "Counting Host did not connect.");
    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    auto update = host.BeginUpdate();
    Require(static_cast<bool>(update.Bind<CountingCommand>(
                CommandSpec{.Name = "First"},
                &binds,
                &runs)),
            "Could not bind the first revision command.");
    Require(static_cast<bool>(update.Commit()), "Could not publish first revision.");
    auto first = runtime.Scheduling.Run(3);
    Require(static_cast<bool>(first), "First revision did not run.");
    Require(host.TranslationCount() == 1 && binds == 1 && runs == 3,
            "Ordinary Epochs called SystemHost or rebound a command.");
    auto secondUpdate = host.BeginUpdate();
    Require(static_cast<bool>(secondUpdate.Bind<CountingCommand>(
                CommandSpec{.Name = "Second"},
                &binds,
                &runs)),
            "Could not bind the second revision command.");
    Require(static_cast<bool>(secondUpdate.Commit()),
            "Could not publish second revision.");
    auto second = runtime.Scheduling.Run(1);
    Require(static_cast<bool>(second), "Second revision did not run.");
    Require(host.TranslationCount() == 2 && binds == 2 && runs == 5,
            "A Host revision did not rebuild once and reuse existing bindings.");

    Runtime affinity;
    std::thread::id observed;
    const auto schedulerThread = std::this_thread::get_id();
    auto affinityUpdate = affinity.Scheduling.GetSystemHost().BeginUpdate();
    Require(static_cast<bool>(affinityUpdate.Bind<ThreadCommand>(
                CommandSpec{
                    .Name = "SchedulerThread",
                    .Affinity = ExecutionAffinity::SchedulerThread},
                &observed)),
            "Could not bind SchedulerThread command.");
    Require(static_cast<bool>(affinityUpdate.Commit()),
            "Could not publish SchedulerThread command.");
    auto affinityRun = affinity.Scheduling.Run(1);
    Require(static_cast<bool>(affinityRun) && observed == schedulerThread,
            "SchedulerThread affinity did not execute on the loop owner.");

    Runtime failure;
    auto failureOwner = failure.Modules.RegisterHostGeneration(
        "test.scheduler.failure_owner");
    Require(static_cast<bool>(failureOwner),
            "Could not register the failure diagnostic owner.");
    SchedulerSystemHost failureHost(
        "Failure.Diagnostics", failureOwner.Value());
    Require(static_cast<bool>(failureHost.Connect(
                failure.Worlds.GetStaticSystemHost())),
            "Could not connect the failure diagnostic Host.");
    std::atomic<std::size_t> failedRuns{0};
    std::atomic<std::size_t> dependentRuns{0};
    auto failureUpdate = failureHost.BeginUpdate();
    auto failed = failureUpdate.Bind<ResultCommand>(
        CommandSpec{.Name = "Failed"},
        Severity::CoreFatal,
        true,
        &failedRuns);
    auto dependent = failureUpdate.Bind<ResultCommand>(
        CommandSpec{.Name = "Dependent"},
        Severity::Info,
        false,
        &dependentRuns);
    Require(failed && dependent, "Could not bind failure commands.");
    Require(static_cast<bool>(failureUpdate.DependsOn(
                dependent.Value(), failed.Value())),
            "Could not declare failure dependency.");
    Require(static_cast<bool>(failureUpdate.Commit()),
            "Could not publish failure commands.");
    auto failureRun = failure.Scheduling.Run(1);
    Require(static_cast<bool>(failureRun), "Failure graph did not return a report.");
    Require(failureRun.Value().CoreFatal && failureRun.Value().Failed == 1 &&
                failureRun.Value().Skipped == 1 && failedRuns == 1 &&
                dependentRuns == 0,
            "CoreFatal or dependency skip propagation was incorrect.");
    const auto diagnostics = failure.Events.Reader().Snapshot();
    const auto failureEvent = std::find_if(
        diagnostics.Events.begin(),
        diagnostics.Events.end(),
        [](const Event& event) {
            return event.Code == "test.command_failure";
        });
    Require(failureEvent != diagnostics.Events.end() &&
                failureEvent->Producer.Origin == DiagnosticOrigin::Kernel &&
                failureEvent->Producer.Component ==
                    MakeTypeId("tye.scheduler.executor") &&
                failureEvent->Producer.Module.Module == failureOwner.Value() &&
                failureEvent->Producer.Module.CodeGeneration == 1 &&
                failureEvent->Phase == DiagnosticPhase::Execute &&
                failureEvent->Subjects.size() == 2 &&
                failureEvent->Subjects[0].Trust ==
                    DiagnosticSubjectTrust::HostVerified &&
                failureEvent->Subjects[1].Kind ==
                    abi::DiagnosticSubjectKind::Command &&
                failureEvent->Subjects[1].Trust ==
                    DiagnosticSubjectTrust::HostVerified,
            "Scheduler did not verify the Kernel/Module/Command diagnostic origin.");
}

void TestBackendHostAllocationBoundary(bool synchronizationFailure = false) {
    Executor executor;
    CommandPackage<SchedulerCommand> package;
    package.SourceHost = 19101;
    package.SourceRevision = 1;
    auto calls = std::make_shared<std::atomic<unsigned>>(0);
    SchedulerCommand command;
    command.Instance = calls;
    command.Affinity = ExecutionAffinity::SchedulerThread;
    command.Invoke = [](void* value, CommandRunContext&) noexcept {
        ++*static_cast<std::atomic<unsigned>*>(value);
        return CommandResult::Success();
    };
    package.Nodes.push_back({{{19101, 1, 1}, 0}, std::move(command), {}, {}});
    auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
    Require(graph.IsSuccess(), "Could not compile Host backend allocation probe.");
    if (synchronizationFailure) graph_compile_test::SetOwnerQueueAdmissionHook([] {
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    });
    else graph_compile_test::SetOwnerQueueAdmissionHook([] { throw std::bad_alloc{}; });
    static_cast<void>(executor.Execute(graph.Value(), {}));
    graph_compile_test::SetOwnerQueueAdmissionHook(nullptr);
    Require(false, "Domain-external backend failure returned instead of reaching its Host fatal boundary.");
}

struct IdentityBoundaryHost final : SchedulerSystemHost {
    static inline unsigned Constructed = 0;
    static inline unsigned Destroyed = 0;
    IdentityBoundaryHost() : SchedulerSystemHost("IdentityBoundary", ModuleHandle{}) { ++Constructed; }
    ~IdentityBoundaryHost() { ++Destroyed; }
};

// This exhausts this image's original namespace, so run only in its own process.
void TestSystemHostIdentityExhaustion() {
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    SchedulerSystemHost parent("Identity.Parent", ModuleHandle{});
    SchedulerSystemHost original("Identity.Original", ModuleHandle{});
    Require(original.Connect(parent).IsSuccess(), "Could not connect identity fixture.");
    std::atomic<std::size_t> binds{0}, runs{0};
    auto update = original.BeginUpdate();
    auto command = update.Bind<CountingCommand>({.Name = "Original"}, &binds, &runs);
    Require(command && update.Commit(), "Could not bind original identity command.");
    HostBuildContext context;
    auto package = original.BuildErased(context);
    Require(package.IsSuccess(), "Could not build original identity package.");
    Require(system_host_test::Access::SeedNextHostId(maximum - 1), "Could not seed original Host namespace.");
    auto penultimate = std::make_unique<IdentityBoundaryHost>();
    auto final = std::make_unique<IdentityBoundaryHost>();
    Require(penultimate->Id() && final->Id() && penultimate->Id() != final->Id() &&
        final->Id() != original.Id() && final->Id() != parent.Id(), "Final Host identities were not distinct.");
    unsigned rejected = 0;
    bool revived = false;
    for (unsigned retry = 0; retry != 3; ++retry) {
        try {
            IdentityBoundaryHost unexpected;
            revived |= unexpected.Id() == original.Id() || unexpected.Id() == parent.Id();
        } catch (const std::overflow_error& failure) {
            Require(std::string_view(failure.what()).find("system_host.identity_exhausted") != std::string_view::npos,
                "Host exhaustion lost its cause.");
            ++rejected;
        }
    }
    std::cout << "Host identity exhaustion: rejected=" << rejected << " old_identity_revived=" << revived << '\n';
    Require(rejected == 3 && !revived && IdentityBoundaryHost::Constructed == 2,
        "SystemHost identity counter wrapped or an exhausted constructor completed.");
    Require(!system_host_test::Access::SeedNextHostId(1) &&
        !system_host_test::Access::SeedNextHostId(maximum), "Internal hook reopened the exhausted Host namespace.");

    bool sourceRejected = false;
    {
        struct RestoreTerminate {
            std::terminate_handler Previous;
            ~RestoreTerminate() { std::set_terminate(Previous); }
        } restore{std::set_terminate([] {
            std::fputs("Source Host identity exhaustion reached a noexcept wrapper.\n", stderr);
            std::_Exit(73);
        })};
        try {
            static_cast<void>(SystemHostTopologyTransaction::AllocateSourceHostIdentity({}));
        } catch (const std::overflow_error& error) {
            sourceRejected = std::string_view(error.what()).find("system_host.identity_exhausted") != std::string_view::npos;
        }
    }
    Require(sourceRejected, "Source Host identity exhaustion did not reach its preparation recovery boundary.");

    alignas(IdentityBoundaryHost) std::byte storage[sizeof(IdentityBoundaryHost)];
    TyeAbiModuleError failure{};
    const auto constructed = abi::ConstructCAbiObject<IdentityBoundaryHost, false>(nullptr, storage, sizeof(storage), nullptr, &failure);
    if (constructed) abi::DestroyCAbiObject<IdentityBoundaryHost>(nullptr, storage);
    Require(!constructed && std::string_view(failure.Code) == "runtime_module.object_construction_failed" &&
        std::string_view(failure.Message).find("system_host.identity_exhausted") != std::string_view::npos &&
        IdentityBoundaryHost::Constructed == 2, "The C object factory lost exhaustion or published an object.");

    Executor executor;
    for (const auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        auto graph = executor.Compile(*package.Value().As<SchedulerCommand>(), AmbiguousAccessPolicy::Reject, false, mode);
        Require(graph && executor.Execute(graph.Value(), {}).Executed == 1, "Host exhaustion stopped original graph execution.");
    }
    auto existing = original.BeginUpdate();
    auto added = existing.Bind<CountingCommand>({.Name = "ExistingHost"}, &binds, &runs);
    auto group = existing.DeclareCommandGroup({.Name = "ExistingGroup"});
    Require(added && group && existing.Commit(), "Host identity exhaustion closed an existing Host's local slots.");
    auto cleanup = original.BeginUpdate();
    Require(cleanup.Remove(command.Value()) && cleanup.Remove(added.Value()) && cleanup.Remove(group.Value()) && cleanup.Commit(),
        "Host identity exhaustion prevented existing reference cleanup.");
    original.Disconnect();
    final.reset(); penultimate.reset();
    Require(original.Parent() == nullptr && IdentityBoundaryHost::Destroyed == 2 && runs == 2,
        "Host exhaustion lost physical cleanup or original execution.");
}

void TestSystemHostPlanRetirementReentry() {
    SchedulerSystemHost host("PlanRetirement", ModuleHandle{});
    std::thread reader;
    struct JoinReader {
        std::thread& Reader;
        ~JoinReader() { if (Reader.joinable()) Reader.join(); }
    };
    std::atomic<bool> returned{false};
    bool returnedDuringDestruction = false;
    unsigned drops = 0;
    ISystemHost* observedParent = &host;
    JoinReader joinReader{reader};
    auto lifetime = std::shared_ptr<int>(new int(1), [&](int* value) {
        reader = std::thread([&] {
            observedParent = host.Parent();
            returned.store(true, std::memory_order_release);
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!returned.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        returnedDuringDestruction = returned.load(std::memory_order_acquire);
        ++drops;
        delete value;
    });
    auto initial = host.BeginUpdate();
    const auto command = initial.Bind<CacheLifetimeCommand>({.Name = "Retiring"}, lifetime);
    Require(command && initial.Commit(), "Could not retain plan retirement callback.");
    lifetime.reset();
    auto removal = host.BeginUpdate();
    Require(removal.Remove(command.Value()).IsSuccess(), "Could not remove retiring Command.");
    const auto committed = removal.Commit();
    if (reader.joinable()) reader.join();
    std::cout << "Plan retirement callback: drops=" << drops << " host_query_returned=" << returnedDuringDestruction << '\n';
    Require(committed && drops == 1 && returnedDuringDestruction && observedParent == nullptr,
        "The last Command destructor could not query its Host until publication released the Host mutex.");
}

void TestAbiPlanRetirementReentry() {
    for (bool outstanding : {false, true}) {
        SchedulerSystemHost host("AbiPlanRetirement", ModuleHandle{});
        abi::CAbiCppSystemHostBridge bridge;
        TyeObjectPlanSourceV1 source{};
        TyeAbiModuleError error{};
        Require(bridge.Export(host, source, &error) != 0, "Export retirement Source");
        std::thread reader;
        struct JoinReader {
            std::thread& Reader;
            ~JoinReader() { if (Reader.joinable()) Reader.join(); }
        } joinReader{reader};
        std::atomic<bool> returned{false};
        bool returnedDuringDestruction = false;
        unsigned drops = 0;
        std::uint32_t queried = 1;
        auto lifetime = std::shared_ptr<int>(new int(1), [&](int* value) {
            reader = std::thread([&] {
                TyePlanCommandRegistryViewV1 registry{};
                TyeAbiModuleError queryError{};
                queried = source.Snapshot(source.Header.Context,
                    TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION, TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH,
                    reinterpret_cast<TyePlanViewV1*>(&registry), sizeof(registry), &queryError);
                returned.store(true, std::memory_order_release);
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!returned.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            returnedDuringDestruction = returned.load(std::memory_order_acquire);
            ++drops;
            delete value;
        });
        auto initial = host.BeginUpdate();
        auto command = initial.Bind<CacheLifetimeCommand>({.Name = "Retiring"}, lifetime);
        Require(command && initial.Commit(), "Publish retirement Command");
        lifetime.reset();
        TyePlanViewV1 view{};
        Require(source.Snapshot(source.Header.Context, 1, TYE_PLAN_VIEW_HASH,
            &view, sizeof(view), &error) != 0 && view.CommandCount == 1, "Snapshot retirement Command");
        if (!outstanding) source.ReleaseSnapshot(source.Header.Context, &view);
        auto removal = host.BeginUpdate();
        Require(removal.Remove(command.Value()) && removal.Commit(), "Remove retirement Command from original Host");
        Require(drops == 0, "ABI callback history failed to retain original Command");
        bridge.DetachForRetirement();
        if (reader.joinable()) reader.join();
        std::cout << "ABI plan retirement outstanding=" << outstanding << " drops=" << drops
                  << " query_during_drop=" << returnedDuringDestruction << '\n';
        Require(drops == 1 && returnedDuringDestruction && queried == 0,
            "ABI Source Command destructor could not query its closed bridge until the bridge mutex was released");
        bridge.DetachForRetirement();
        Require(drops == 1, "Repeated ABI Source retirement dropped a Command twice");
    }
    for (bool location : {false, true}) {
        SchedulerSystemHost host("AbiSnapshotRelease", ModuleHandle{});
        abi::CAbiCppSystemHostBridge bridge;
        TyeObjectPlanSourceV1 source{};
        TyeLocationPlanSourceV1 named{};
        TyeAbiModuleError error{};
        Require(bridge.Export(host, source, &error) != 0, "Export snapshot release Source");
        if (location) Require(bridge.ExportLocation(host, MakeTypeId("test.snapshot.release.location"), named, &error),
            "Export Named snapshot release Source");
        std::thread reader;
        struct JoinReader {
            std::thread& Reader;
            ~JoinReader() { if (Reader.joinable()) Reader.join(); }
        } joinReader{reader};
        std::atomic<bool> returned{false};
        bool returnedDuringDestruction = false;
        unsigned drops = 0;
        std::uint32_t queried = 1;
        auto code = std::shared_ptr<int>(new int(1), [&](int* value) {
            reader = std::thread([&] {
                TyePlanCommandRegistryViewV1 registry{};
                TyeAbiModuleError queryError{};
                queried = source.Snapshot(source.Header.Context,
                    TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION, TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH,
                    reinterpret_cast<TyePlanViewV1*>(&registry), sizeof(registry), &queryError);
                returned.store(true, std::memory_order_release);
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!returned.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            returnedDuringDestruction = returned.load(std::memory_order_acquire);
            ++drops;
            delete value;
        });
        SystemHostTopologyTransaction::SetSourcePlanFingerprint(host, 0xabc);
        host.SetCodeLifetime(code);
        TyePlanViewV1 view{};
        TyeLocationPlanViewV1 namedView{};
        Require(location ? named.Snapshot(named.Header.Context, 1, TYE_LOCATION_PLAN_VIEW_HASH,
                &namedView, sizeof(namedView), &error) != 0
            : source.Snapshot(source.Header.Context, 1, TYE_PLAN_VIEW_HASH, &view, sizeof(view), &error) != 0,
            "Snapshot last code lifetime");
        host.SetCodeLifetime({}); code.reset();
        Require(drops == 0, "Snapshot did not retain the original code pin");
        if (location) named.ReleaseSnapshot(named.Header.Context, &namedView);
        else source.ReleaseSnapshot(source.Header.Context, &view);
        if (reader.joinable()) reader.join();
        Require(drops == 1 && returnedDuringDestruction && queried == 0,
            "Snapshot code retirement held the Source mutex while its last code owner returned");
        bridge.DetachForRetirement();
    }
}

void TestSystemHostSlotExhaustion() {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    for (const auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        SchedulerSystemHost host("SlotBoundary", ModuleHandle{});
        std::atomic<std::size_t> binds{0}, runs{0};
        auto first = host.BeginUpdate();
        const auto original = first.Bind<CountingCommand>({.Name = "Original"}, &binds, &runs);
        const auto originalGroup = first.DeclareCommandGroup({.Name = "OriginalGroup"});
        Require(original && originalGroup && first.Commit(), "Could not create original slot identities.");
        HostBuildContext originalContext;
        auto oldPackage = host.BuildErased(originalContext);
        Executor executor;
        Require(oldPackage.IsSuccess(), "Could not build original slot package.");
        auto oldGraph = executor.Compile(*oldPackage.Value().As<SchedulerCommand>(),
            AmbiguousAccessPolicy::Reject, false, mode);
        Require(oldGraph.IsSuccess(), "Could not compile original slot graph.");
        Require(system_host_test::Access::SeedSlots(host, maximum - 1, maximum - 1), "Could not seed original slot owners.");
        for (const auto slot : {maximum - 1, maximum}) {
            auto update = host.BeginUpdate();
            const auto command = update.Bind<CountingCommand>({.Name = "Final"}, &binds, &runs);
            const auto group = update.DeclareCommandGroup({.Name = "FinalGroup"});
            Require(command && group && command.Value().Id.Slot == slot && group.Value().Slot == slot &&
                command.Value().Id != original.Value().Id && group.Value() != originalGroup.Value() && update.Commit(),
                "SystemHost did not issue each final slot once.");
        }
        const auto revision = host.Revision();
        for (unsigned retry = 0; retry != 3; ++retry) {
            auto rejected = host.BeginUpdate();
            auto command = rejected.Bind<CountingCommand>({.Name = "Exhausted"}, &binds, &runs);
            auto group = rejected.DeclareCommandGroup({.Name = "ExhaustedGroup"});
            Require(!command && command.GetError().Code() == "system_host.command_identity_exhausted" &&
                !group && group.GetError().Code() == "system_host.command_group_identity_exhausted" &&
                host.Revision() == revision, "Exhausted SystemHost slots wrapped or mutated the resident plan.");
        }
        Require(!system_host_test::Access::SeedSlots(host, 1, 1) &&
            !system_host_test::Access::SeedSlots(host, maximum, maximum), "Boundary hook reopened exhausted slots.");
        HostBuildContext finalContext;
        auto finalPackage = host.BuildErased(finalContext);
        Require(finalPackage && finalPackage.Value().As<SchedulerCommand>()->Nodes.size() == 3,
            "Exhausted attempts added commands to the resident plan.");
        auto finalGraph = executor.Compile(*finalPackage.Value().As<SchedulerCommand>(),
            AmbiguousAccessPolicy::Reject, false, mode);
        Require(finalGraph && executor.Execute(finalGraph.Value(), {}).Executed == 3 &&
            executor.Execute(oldGraph.Value(), {}).Executed == 1 && runs == 4,
            "Exhaustion stopped old or final valid Command execution.");
        auto cleanup = host.BeginUpdate();
        Require(cleanup.Remove(original.Value()) && cleanup.Remove(originalGroup.Value()) && cleanup.Commit(),
            "Exhaustion prevented existing Command/Group cleanup.");
        auto stale = host.BeginUpdate();
        Require(!stale.Remove(original.Value()) && !stale.Remove(originalGroup.Value()),
            "Exhaustion revived a removed Command/Group identity.");
        SchedulerSystemHost independent("IndependentSlots", ModuleHandle{});
        auto other = independent.BeginUpdate();
        Require(other.Bind<CountingCommand>({.Name = "Other"}, &binds, &runs) &&
            other.DeclareCommandGroup({.Name = "OtherGroup"}) && other.Commit(),
            "One exhausted Host closed another Host's slot namespace.");
    }
}

void TestRejectedPackageMergeRetainsCode() {
    constexpr SystemHostId host = 77103;
    const ExecutionNodeId first{{host, 1, 1}, 0}, duplicate{{host, 2, 1}, 0};
    const auto command = [] {
        SchedulerCommand value;
        value.Name = "MergeCode.Command";
        value.Instance = std::make_shared<int>(1);
        value.Invoke = [](void*, CommandRunContext&) noexcept { return CommandResult::Success(); };
        return value;
    };
    CommandPackageBuilder<SchedulerCommand> output(host, 1);
    Require(static_cast<bool>(output.AddNode(duplicate, command())), "Could not create merge rejection boundary.");
    CommandPackageBuilder<SchedulerCommand> input(host, 2);
    auto code = std::make_shared<int>(7);
    std::weak_ptr<const void> codePin = code;
    input.Retain(code);
    Require(input.AddNode(first, command()) && input.AddNode(duplicate, command()), "Could not create source package nodes.");
    code.reset();
    auto source = std::move(input).Finish();
    const auto rejected = output.Merge(std::move(source));
    auto retained = std::move(output).Finish();
    const bool hasTransferredNode = std::any_of(retained.Nodes.begin(), retained.Nodes.end(), [&](const auto& node) { return node.Id == first; });
    std::cout << "Rejected package merge custody: transferred=" << hasTransferredNode << " code_alive=" << !codePin.expired() << '\n';
    Require(!rejected && hasTransferredNode && !codePin.expired(),
            "A rejected package merge retained module storage after releasing its original code owner.");
    for (const bool mapped : {false, true}) {
        CommandPackageBuilder<SchedulerCommand> translated(host, 3);
        CommandPackageBuilder<SchedulerCommand> original(host, 4);
        auto lifetime = std::make_shared<int>(8);
        std::weak_ptr<const void> alive = lifetime;
        original.Retain(lifetime);
        Require(original.AddNode(first, command()) && original.AddNode(duplicate, command()), "Could not create translation custody source.");
        auto owned = std::move(original).Finish(); lifetime.reset();
        Result<void> failure = Result<void>::Success();
        if (mapped) {
            Require(static_cast<bool>(translated.AddNode(first, owned.Nodes.front().Command)),
                    "Could not establish mapped storage ownership.");
            owned.CheckPoints.push_back({{host, 1}, "mapped-point", {}, {}});
            owned.Placements.push_back({{{first}, {first}}, {{host, 1}}, {}});
            failure = translated.ImportMappedMetadata(owned, {});
        } else {
            unsigned calls = 0;
            failure = translated.TransformFrom(owned, [&](const SchedulerCommand& value) -> Result<SchedulerCommand> {
                if (++calls == 2) return Result<SchedulerCommand>::Failure("test.translation_declined", "Finite mapper rejection.");
                return Result<SchedulerCommand>::Success(value);
            });
        }
        owned = {};
        auto partial = std::move(translated).Finish();
        Require(!failure && partial.Nodes.size() == 1 && !alive.expired(),
                "Rejected transformation or metadata import lost the code owner of its retained storage.");
    }
}

void TestStaticUnitInheritedScopeRevision() {
    Runtime runtime;
    const auto module = runtime.Modules.RegisterHostGeneration("test.static.inherited.scope");
    Require(static_cast<bool>(module), "Could not create inherited Static plan owner.");
    const ModuleGenerationOwner owner{module.Value(), 1};
    SchedulerSystemHost host("InheritedStatic.Host", owner);
    const SchedulerScopeId primary{FakeSchedulerScopeDomain, 77104, 1}, attached{FakeSchedulerScopeDomain, 77104, 2};
    Require(runtime.Worlds.InstallStaticModuleBinding(owner) && host.SetPrimaryScope(primary) &&
                host.Connect(runtime.Worlds.GetStaticSystemHost()), "Could not configure inherited Static plan source.");
    std::atomic<std::size_t> binds{0}, runs{0};
    auto update = host.BeginUpdate();
    Require(update.Bind<CountingCommand>({.Name="InheritedStatic.Command"}, &binds, &runs) && update.Commit(),
            "Could not bind inherited Static plan command.");
    auto before = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(before && runtime.Worlds.GetStaticSystemHost().AttachScope(attached), "Could not add a legal inherited Root scope.");
    auto after = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(static_cast<bool>(after), "Could not rebuild Static scoped plan.");
    RequireWorldUnitInputFingerprints(*before.Value());
    RequireWorldUnitInputFingerprints(*after.Value());
    const auto id = runtime.Worlds.StaticPlanUnitOf(owner.Module);
    const auto find = [&](const auto& snapshot) {
        return *std::find_if(snapshot->Units().begin(), snapshot->Units().end(), [&](const auto& unit) { return unit->Id() == id; });
    };
    auto oldUnit = find(before.Value()), current = find(after.Value());
    Executor executor;
    auto compiled = executor.Compile(current->Commands(), AmbiguousAccessPolicy::Reject);
    Require(static_cast<bool>(compiled), "Could not compile current Static scope unit.");
    const auto report = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{{
        {primary, SchedulerScopeState::Runnable}, {attached, SchedulerScopeState::Suspended}}});
    std::cout << "Inherited Static unit: reused=" << (oldUnit == current) << " contains_attached="
        << current->Commands().Nodes.front().Command.Scopes.Contains(attached) << " runs=" << runs.load() << '\n';
    host.Disconnect(); runtime.Worlds.RemoveStaticModuleBinding(owner.Module);
    Require(oldUnit != current && current->Commands().Nodes.front().Command.Scopes.Contains(attached) &&
                runs == 0 && report.Skipped == 1 && binds == 1,
            "The outer Static unit cache reused commands with stale inherited scopes.");
    Runtime worldRuntime;
    const auto world = worldRuntime.Worlds.CreateWorld("InheritedWorld", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(static_cast<bool>(world), "Could not create inherited World scope source.");
    auto* worldHost = worldRuntime.Worlds.Get(world.Value())->RootSystemHost.get();
    std::atomic<std::size_t> worldBinds{0}, worldRuns{0};
    auto worldUpdate = worldHost->BeginUpdate();
    Require(worldUpdate.Bind<CountingCommand>({.Name="InheritedWorld.Command"}, &worldBinds, &worldRuns) && worldUpdate.Commit(),
            "Could not publish inherited World command.");
    auto worldBefore = worldRuntime.Worlds.BuildRuntimePlanSnapshot();
    Require(worldBefore && worldRuntime.Worlds.GetStaticSystemHost().AttachScope(attached), "Could not update inherited World Root scope.");
    auto worldAfter = worldRuntime.Worlds.BuildRuntimePlanSnapshot();
    Require(static_cast<bool>(worldAfter), "Could not rebuild current World source.");
    RequireWorldUnitInputFingerprints(*worldBefore.Value());
    RequireWorldUnitInputFingerprints(*worldAfter.Value());
    const auto worldId = worldRuntime.Worlds.PlanUnitOf(world.Value());
    const auto worldUnit = [&](const auto& snapshot) { return *std::find_if(snapshot->Units().begin(), snapshot->Units().end(),
        [&](const auto& unit) { return unit->Id() == worldId; }); };
    auto oldWorld = worldUnit(worldBefore.Value()), newWorld = worldUnit(worldAfter.Value());
    auto worldGraph = executor.Compile(newWorld->Commands(), AmbiguousAccessPolicy::Reject);
    Require(static_cast<bool>(worldGraph), "Could not compile current World scope source.");
    const auto worldReport = executor.Execute(worldGraph.Value(), ScopeExecutionSnapshot{{
        {worldRuntime.Worlds.ScopeOf(world.Value()), SchedulerScopeState::Runnable}, {attached, SchedulerScopeState::Suspended}}});
    Require(oldWorld != newWorld && newWorld->Fingerprint() != oldWorld->Fingerprint() && worldRuns == 0 &&
                worldBinds == 1 && worldReport.Skipped == 1 && newWorld->Commands().Nodes.front().Command.Scopes.Contains(attached),
            "The inherited Root scope failed to reach World version, normalized unit, fingerprint and actual callback gating.");
}

void TestInheritedScopeGraphRevision() {
    for (const bool staged : {false, true}) {
        SchedulerSystemHost parent("InheritedScope.Parent", ModuleHandle{});
        SchedulerSystemHost child("InheritedScope.Child", ModuleHandle{});
        const SchedulerScopeId primary{FakeSchedulerScopeDomain, 77101, 1};
        const SchedulerScopeId attached{FakeSchedulerScopeDomain, 77101, 2};
        Require(static_cast<bool>(parent.SetPrimaryScope(primary)), "Could not establish inherited primary scope.");
        std::atomic<std::size_t> binds{0}, runs{0};
        auto update = child.BeginUpdate();
        Require(update.Bind<CountingCommand>({.Name = "InheritedScope.Command"}, &binds, &runs) && update.Commit(),
                "Could not publish inherited scope command.");
        SystemHostConnectionToken connection;
        if (staged) {
            Require(static_cast<bool>(parent.AttachScope(attached)), "Could not attach staged ancestor scope.");
            auto prepared = child.PrepareConnect(parent, BoundaryContract::ScopedServices());
            Require(static_cast<bool>(prepared), "Could not stage scope inheritance.");
            connection = std::move(prepared).Value();
        } else Require(static_cast<bool>(child.Connect(parent, BoundaryContract::ScopedServices())), "Could not connect scope inheritance.");
        HostBuildContext beforeContext;
        auto before = child.BuildErased(beforeContext);
        Require(static_cast<bool>(before), "Could not build initial inherited scope package.");
        if (!staged) Require(static_cast<bool>(parent.AttachScope(attached)), "Could not update ancestor scope.");
        HostBuildContext afterContext;
        auto after = child.BuildErased(afterContext);
        Require(after && after.Value().As<SchedulerCommand>(), "Could not build updated inherited scope package.");
        const auto& package = *after.Value().As<SchedulerCommand>();
        Require(package.Nodes.size() == 1, "Inherited scope package lost its actual command.");
        HostBuildContext reusedContext;
        auto reused = child.BuildErased(reusedContext);
        Require(reused && reused.Value().Storage == after.Value().Storage,
                "Unchanged inherited scope inputs lost valid package reuse.");
        Executor executor;
        auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject);
        Require(static_cast<bool>(compiled), "Could not compile inherited scope package.");
        auto report = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{{
            {primary, SchedulerScopeState::Runnable}, {attached, SchedulerScopeState::Suspended}}});
        std::cout << "Inherited scope current graph: staged=" << staged
                  << " contains_attached=" << package.Nodes.front().Command.Scopes.Contains(attached)
                  << " reused=" << (after.Value().Storage == before.Value().Storage)
                  << " runs=" << runs.load() << " skipped=" << report.Skipped << '\n';
        if (staged) Require(child.CommitPreparedConnect(connection), "Could not finish staged scope fixture.");
        child.Disconnect();
        Require(package.Nodes.front().Command.Scopes.Contains(attached) && runs == 0 && report.Executed == 0 &&
                    report.Skipped == 1 && binds == 1,
                "A legal ancestor scope change or staged parent let a suspended-scope command execute.");
    }
    SchedulerSystemHost parent("ChangingScope.Parent", ModuleHandle{});
    SchedulerSystemHost child("ChangingScope.Child", ModuleHandle{});
    const SchedulerScopeId first{FakeSchedulerScopeDomain, 77102, 1}, second{FakeSchedulerScopeDomain, 77102, 2};
    Require(parent.SetPrimaryScope(first) && child.Connect(parent), "Could not create changing-scope fixture.");
    std::atomic<std::size_t> binds{0};
    auto update = child.BeginUpdate();
    Require(update.Bind<MutatingScopeBindCommand>({.Name="ChangingScope.First"}, &parent, second, &binds) &&
                update.Bind<MutatingScopeBindCommand>({.Name="ChangingScope.Second"}, &parent, first, &binds) && update.Commit(),
            "Could not create changing-scope Bind callbacks.");
    HostBuildContext rejectedContext;
    const auto rejected = child.BuildErased(rejectedContext);
    Require(!rejected && rejected.GetError().Code() == "system_host.revision_changed_during_build" && binds == 2,
            "A scope change and return during Bind published a mixed-scope package.");
    HostBuildContext recoveredContext;
    const auto recovered = child.BuildErased(recoveredContext);
    Require(recovered && recovered.Value().As<SchedulerCommand>() && binds == 2,
            "Rejected scope preparation could not recover without replaying persistent Bind.");
    for (const auto& node : recovered.Value().As<SchedulerCommand>()->Nodes)
        Require(node.Command.Scopes.Primary == first && !node.Command.Scopes.Contains(second),
                "Recovered scope preparation retained a transient ancestor scope.");
    child.Disconnect();
}

void TestGenericSchedulerScopes() {
    Runtime parallel;
    FakeSchedulerScopeRuntime parallelScopes(101);
    Require(static_cast<bool>(parallel.Scheduling.RegisterScopeProvider(
                parallelScopes.Registration())),
            "Could not register the parallel Scope Provider.");
    auto duplicate = parallel.Scheduling.RegisterScopeProvider(
        parallelScopes.Registration());
    Require(!duplicate &&
                duplicate.GetError().Code() ==
                    "scheduler.duplicate_scope_provider",
            "Scheduler accepted a duplicate Scope Provider.");

    SchedulerSystemHost sameScope(
        "Scope.Same", ModuleHandle{});
    SchedulerSystemHost otherScope(
        "Scope.Other", ModuleHandle{});
    Require(sameScope.SetPrimaryScope(parallelScopes.Scope(1)) &&
                otherScope.SetPrimaryScope(parallelScopes.Scope(2)),
            "Could not bind generic primary Scopes to SystemHosts.");
    Require(sameScope.Connect(parallel.Worlds.GetStaticSystemHost()) &&
                otherScope.Connect(parallel.Worlds.GetStaticSystemHost()),
            "Could not connect generic scoped SystemHosts.");

    std::atomic<std::size_t> entered{0};
    auto sameUpdate = sameScope.BeginUpdate();
    Require(sameUpdate.Bind<ParallelScopeCommand>(
                {.Name = "Scope.Same.First"}, &entered, 3) &&
                sameUpdate.Bind<ParallelScopeCommand>(
                    {.Name = "Scope.Same.Second"}, &entered, 3) &&
                sameUpdate.Bind<DirectStaticContextCommand>(
                    {.Name = "Scope.Same.StaticContext"}) &&
                sameUpdate.Commit(),
            "Could not publish same-Scope parallel commands.");
    auto otherUpdate = otherScope.BeginUpdate();
    Require(otherUpdate.Bind<ParallelScopeCommand>(
                {.Name = "Scope.Other"}, &entered, 3) &&
                otherUpdate.Commit(),
            "Could not publish cross-Scope parallel command.");

    auto parallelRun = parallel.Scheduling.Run(1);
    Require(parallelRun && !parallelRun.Value().CoreFatal &&
                parallelRun.Value().Executed == 4 && entered == 3 &&
                parallelRun.Value().MaxParallelWidth >= 3,
            "Scope membership created an ordering edge or changed Context visibility.");
    auto inUse = parallel.Scheduling.UnregisterScopeProvider(
        FakeSchedulerScopeDomain, parallelScopes.Provider);
    Require(!inUse &&
                inUse.GetError().Code() == "scheduler.scope_provider_in_use",
            "Scheduler unloaded a Scope Provider used by the active graph.");

    Runtime failure;
    FakeSchedulerScopeRuntime failureScopes(202);
    Require(static_cast<bool>(failure.Scheduling.RegisterScopeProvider(
                failureScopes.Registration())),
            "Could not register the failure Scope Provider.");

    SchedulerSystemHost primaryHost(
        "Scope.Primary", ModuleHandle{});
    SchedulerSystemHost unaffectedHost(
        "Scope.Unaffected", ModuleHandle{});
    SchedulerSystemHost allHost(
        "Scope.All", ModuleHandle{});
    Require(primaryHost.SetPrimaryScope(failureScopes.Scope(1)) &&
                primaryHost.AttachScope(failureScopes.Scope(2)) &&
                unaffectedHost.SetPrimaryScope(failureScopes.Scope(2)) &&
                allHost.SetPrimaryScope(failureScopes.Scope(3)) &&
                allHost.AttachScope(failureScopes.Scope(4)),
            "Could not configure failure Scope sets.");
    Require(primaryHost.Connect(failure.Worlds.GetStaticSystemHost()) &&
                unaffectedHost.Connect(failure.Worlds.GetStaticSystemHost()) &&
                allHost.Connect(failure.Worlds.GetStaticSystemHost()),
            "Could not connect failure Scope hosts.");

    std::atomic<std::size_t> primaryFailures{0};
    std::atomic<std::size_t> primarySiblings{0};
    std::atomic<std::size_t> unaffectedRuns{0};
    std::atomic<std::size_t> allFailures{0};
    auto primaryUpdate = primaryHost.BeginUpdate();
    Require(primaryUpdate.Bind<ScopedImpactCommand>(
                {.Name = "Scope.Primary.Failure"},
                CommandFailureImpact::PrimaryScope,
                &primaryFailures) &&
                primaryUpdate.Bind<ScopedImpactCommand>(
                    {.Name = "Scope.Primary.Sibling"},
                    CommandFailureImpact::None,
                    &primarySiblings) &&
                primaryUpdate.Commit(),
            "Could not publish Primary Scope probes.");
    auto unaffectedUpdate = unaffectedHost.BeginUpdate();
    Require(unaffectedUpdate.Bind<ScopedImpactCommand>(
                {.Name = "Scope.Unaffected.Command"},
                CommandFailureImpact::None,
                &unaffectedRuns) &&
                unaffectedUpdate.Commit(),
            "Could not publish unaffected Scope probe.");
    auto allUpdate = allHost.BeginUpdate();
    Require(allUpdate.Bind<ScopedImpactCommand>(
                {.Name = "Scope.All.Failure"},
                CommandFailureImpact::AllScopes,
                &allFailures) &&
                allUpdate.Commit(),
            "Could not publish All Scopes probe.");

    auto first = failure.Scheduling.Run(1);
    Require(first && primaryFailures == 1 && primarySiblings == 1 &&
                unaffectedRuns == 1 && allFailures == 1,
            "A Scope failure changed command eligibility inside its Epoch snapshot.");
    Require(failureScopes.Failures[0] == 1 &&
                failureScopes.Failures[1] == 0 &&
                failureScopes.Failures[2] == 1 &&
                failureScopes.Failures[3] == 1,
            "PrimaryScope or AllScopes failure routing targeted the wrong Scope.");
    const auto graphBuilds = failure.Scheduling.Snapshot().GraphBuilds;

    auto second = failure.Scheduling.Run(1);
    Require(second && second.Value().Skipped == 3 &&
                primaryFailures == 1 && primarySiblings == 1 &&
                unaffectedRuns == 2 && allFailures == 1,
            "Suspended Scopes did not affect only the next Epoch.");
    Require(failure.Scheduling.Snapshot().GraphBuilds == graphBuilds,
            "A Scope state change rebuilt the persistent execution graph.");

    Runtime missingProvider;
    SchedulerSystemHost missingHost(
        "Scope.MissingProvider", ModuleHandle{});
    Require(missingHost.SetPrimaryScope(SchedulerScopeId{
                FakeSchedulerScopeDomain, 303, 1}) &&
                missingHost.Connect(
                    missingProvider.Worlds.GetStaticSystemHost()),
            "Could not configure the missing Provider probe.");
    std::atomic<std::size_t> missingRuns{0};
    auto missingUpdate = missingHost.BeginUpdate();
    Require(missingUpdate.Bind<ScopedImpactCommand>(
                {.Name = "Scope.MissingProvider.Command"},
                CommandFailureImpact::None,
                &missingRuns) &&
                missingUpdate.Commit(),
            "Could not publish the missing Provider probe.");
    auto missingPrepare = missingProvider.Scheduling.Prepare();
    Require(!missingPrepare &&
                missingPrepare.GetError().Code() ==
                    "scheduler.scope_provider_missing",
            "Scheduler compiled a Scope whose Provider was not registered.");

    Runtime missingPrimary;
    std::atomic<std::size_t> missingPrimaryRuns{0};
    auto missingPrimaryUpdate =
        missingPrimary.Scheduling.GetSystemHost().BeginUpdate();
    Require(missingPrimaryUpdate.Bind<ScopedImpactCommand>(
                {.Name = "Scope.MissingPrimary.Command"},
                CommandFailureImpact::PrimaryScope,
                &missingPrimaryRuns) &&
                missingPrimaryUpdate.Commit(),
            "Could not publish the missing Primary Scope probe.");
    auto missingPrimaryRun = missingPrimary.Scheduling.Run(1);
    Require(missingPrimaryRun && missingPrimaryRuns == 1 &&
                missingPrimary.Events.Count(
                    "scheduler.primary_scope_missing") == 1,
            "A PrimaryScope failure without a Primary Scope was not diagnosed.");
}

void TestScopeFailureDiagnosticIsolation() {
    Runtime runtime;
    const auto world = runtime.Worlds.CreateWorld(
        "ScopeFailureDiagnosticIsolation",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    Require(static_cast<bool>(world),
            "Could not create the Scope failure isolation World.");
    const auto provider = runtime.Worlds.ScopeProvider();
    const auto before = runtime.Events.Stats();

    event_log_test::SetStorageFailureHook(&RejectDiagnosticStorage);
    provider.ApplyFailure(
        provider.Context,
        runtime.Worlds.ScopeOf(world.Value()),
        ScopeFailureView{
            Severity::RecoverableError,
            "test.scope_failure",
            "Expected diagnostic storage failure.",
            {1, 1, 1},
        });
    event_log_test::SetStorageFailureHook(nullptr);

    const auto* record = runtime.Worlds.Get(world.Value());
    const auto after = runtime.Events.Stats();
    Require(record != nullptr && record->State == WorldState::Pausing &&
                after.NextRevision == before.NextRevision &&
                after.FailedEmitCount == before.FailedEmitCount + 1,
            "A Scope diagnostic failure escaped noexcept or lost the pause state.");
}

void TestMultiWorldContextIsolation() {
    Runtime runtime;
    auto worldA = runtime.Worlds.CreateWorld(
        "WorldA", ValidationMode::Safe, WorldModuleMode::Manual);
    auto worldB = runtime.Worlds.CreateWorld(
        "WorldB", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(worldA && worldB, "Could not create two concurrent Worlds.");
    const auto staleScope = runtime.Worlds.ScopeOf(worldA.Value());

    Require(static_cast<bool>(
                runtime.Worlds.AttachStaticControl<KernelStaticState>(
                    ModuleHandle{}, KernelStaticState{100})),
            "Could not attach the process-level Static state.");
    Require(static_cast<bool>(
                runtime.Worlds.AttachLocalControl<WorldLocalState>(
                    worldA.Value(), ModuleHandle{}, WorldLocalState{1})),
            "Could not attach World A Local state.");
    Require(static_cast<bool>(
                runtime.Worlds.AttachLocalControl<WorldLocalState>(
                    worldB.Value(), ModuleHandle{}, WorldLocalState{2})),
            "Could not attach World B Local state.");

    WorldObservation observedA;
    WorldObservation observedB;
    auto* staticState = runtime.Worlds.GetStatic<KernelStaticState>();
    auto* localA = runtime.Worlds.GetLocal<WorldLocalState>(worldA.Value());
    auto* localB = runtime.Worlds.GetLocal<WorldLocalState>(worldB.Value());
    Require(staticState != nullptr && localA != nullptr && localB != nullptr,
            "Core could not retain the context-isolation fixture state.");
    Require(static_cast<bool>(runtime.Worlds.AttachLocalSystem<WorldAwareSystem>(
                worldA.Value(), ModuleHandle{}, &observedA, localA, staticState)),
            "Could not attach the World-aware System to World A.");
    Require(static_cast<bool>(runtime.Worlds.AttachLocalSystem<WorldAwareSystem>(
                worldB.Value(), ModuleHandle{}, &observedB, localB, staticState)),
            "Could not attach the same System type to World B.");

    auto first = runtime.Scheduling.Run(1);
    Require(first && runtime.Scheduling.Snapshot().Commands == 2,
            "The two-World graph did not contain one command per World.");
    Require(observedA.BoundWorld == worldA.Value() &&
                observedB.BoundWorld == worldB.Value(),
            "Bind resolved a WorldContext from the wrong World.");
    Require(observedA.BoundValue == 101 && observedA.RunValue == 101 &&
                observedB.BoundValue == 102 && observedB.RunValue == 102,
            "WorldContext did not isolate Local state or share Static state.");
    Require(observedA.Runs.load(std::memory_order_relaxed) == 1 &&
                observedB.Runs.load(std::memory_order_relaxed) == 1,
            "Each World command did not execute exactly once.");

    Require(static_cast<bool>(runtime.Worlds.RequestPause(
                worldA.Value(), "test.pause_world_a", "Pause World A.")),
            "Could not request a pause for World A.");
    auto paused = runtime.Scheduling.Run(1);
    Require(paused &&
                observedA.Runs.load(std::memory_order_relaxed) == 1 &&
                observedB.Runs.load(std::memory_order_relaxed) == 2,
            "Pausing World A also stopped World B or still ran World A.");

    runtime.Worlds.FinalizePauses();
    Require(static_cast<bool>(runtime.Worlds.Resume(worldA.Value())),
            "Could not resume World A.");
    auto resumed = runtime.Scheduling.Run(1);
    Require(resumed &&
                observedA.Runs.load(std::memory_order_relaxed) == 2 &&
                observedB.Runs.load(std::memory_order_relaxed) == 3,
            "Resuming World A did not restore its existing graph command.");

    Require(static_cast<bool>(runtime.Worlds.RequestPause(
                worldA.Value(), "test.destroy_world_a", "Destroy World A.")),
            "Could not pause World A before destruction.");
    runtime.Worlds.FinalizePauses();
    const auto destroyedWorldA =
        PublishWorldDestroyForTest(runtime, worldA.Value());
    Require(
        static_cast<bool>(destroyedWorldA),
        destroyedWorldA
            ? "Could not destroy World A."
            : "Could not destroy World A [" +
                  std::string(destroyedWorldA.GetError().Code()) + "]: " +
                  std::string(destroyedWorldA.GetError().Message()));
    const auto worldProvider = runtime.Worlds.ScopeProvider();
    Require(worldProvider.Query(worldProvider.Context, staleScope) ==
                SchedulerScopeState::Unavailable,
            "A destroyed World retained a runnable Scheduler Scope.");
    Require(destroyedWorldA && runtime.Scheduling.Snapshot().Commands == 1,
            "Destroying World A did not rebuild the graph without its command.");
    Require(observedA.Runs.load(std::memory_order_relaxed) == 2 &&
                observedB.Runs.load(std::memory_order_relaxed) == 4,
            "Destroying World A affected execution in World B.");

    auto invalid = runtime.Worlds.AttachLocalSystem<InvalidWorldSystem>(
        worldB.Value(), ModuleHandle{});
    Require(!invalid &&
                invalid.GetError().Code() ==
                    "system_host.parent_format_rejected",
            "A SchedulerCommand SystemHost was accepted below a WorldSystemHost.");
}

void TestStaticContextAndCrossWorldAccess() {
    Runtime localIsolation;
    auto localWorld = localIsolation.Worlds.CreateWorld(
        "LocalIsolation", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(static_cast<bool>(localWorld),
            "Could not create Local Context isolation World.");
    auto* localHost =
        localIsolation.Worlds.GetWorldSystemHost(localWorld.Value());
    Require(localHost != nullptr, "Local World has no SystemHost.");
    auto invalidUpdate = localHost->BeginUpdate();
    Require(invalidUpdate.Bind<DirectStaticContextCommand>(
                {.Name = "DirectStaticContext"}) &&
                invalidUpdate.Commit(),
            "Could not publish direct StaticContext probe.");
    auto rejected = localIsolation.Scheduling.Prepare();
    Require(!rejected &&
                rejected.GetError().Code() == "system_host.command_bind_failed",
            "A Local command resolved StaticContext directly.");

    Runtime runtime;
    auto source = runtime.Worlds.CreateWorld(
        "TransferSource", ValidationMode::Safe, WorldModuleMode::Manual);
    auto target = runtime.Worlds.CreateWorld(
        "TransferTarget", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(source && target, "Could not create cross-World targets.");
    Require(runtime.Worlds.AttachLocalControl<WorldLocalState>(
                source.Value(), ModuleHandle{}, WorldLocalState{7}) &&
                runtime.Worlds.AttachLocalControl<WorldLocalState>(
                    target.Value(), ModuleHandle{}, WorldLocalState{0}),
            "Could not attach cross-World Local state.");
    std::atomic<std::size_t> runs{0};
    auto* sourceState = runtime.Worlds.GetLocal<WorldLocalState>(source.Value());
    auto* targetState = runtime.Worlds.GetLocal<WorldLocalState>(target.Value());
    Require(sourceState != nullptr && targetState != nullptr,
            "Core could not retain cross-World fixture state.");
    auto update = runtime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(update.Bind<CrossWorldCommand>(
                {.Name = "CrossWorld.Transfer"},
                source.Value(),
                target.Value(),
                sourceState,
                targetState,
                false,
                &runs) &&
                update.Commit(),
            "Could not publish cross-World command.");
    auto first = runtime.Scheduling.Run(1);
    Require(first && runs == 1 &&
                runtime.Worlds.GetLocal<WorldLocalState>(target.Value())->Value ==
                    7,
            "StaticContext cross-World access did not resolve both Worlds.");

    Require(static_cast<bool>(runtime.Worlds.RequestPause(
                source.Value(), "test.pause_source", "Pause source World.")),
            "Could not pause cross-World source.");
    auto skipped = runtime.Scheduling.Run(1);
    Require(skipped && runs == 1 && skipped.Value().Skipped == 1,
            "A cross-World command ran while one associated World was unavailable.");
    const auto skippedDiagnostics = runtime.Events.Reader().Snapshot();
    const auto skippedEvent = std::find_if(
        skippedDiagnostics.Events.begin(),
        skippedDiagnostics.Events.end(),
        [](const Event& event) {
            return event.Code == "executor.scope_not_runnable";
        });
    Require(skippedEvent != skippedDiagnostics.Events.end() &&
                skippedEvent->Producer.Origin == DiagnosticOrigin::Kernel &&
                skippedEvent->Phase == DiagnosticPhase::Execute &&
                skippedEvent->Subjects.size() == 1 &&
                skippedEvent->Subjects.front().Kind ==
                    abi::DiagnosticSubjectKind::Command &&
                skippedEvent->Subjects.front().Trust ==
                    DiagnosticSubjectTrust::HostVerified,
            "A skipped command did not retain its verified Command identity.");

    Runtime failure;
    auto failureA = failure.Worlds.CreateWorld(
        "FailureA", ValidationMode::Safe, WorldModuleMode::Manual);
    auto failureB = failure.Worlds.CreateWorld(
        "FailureB", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(failureA && failureB, "Could not create failure-scope Worlds.");
    Require(failure.Worlds.AttachLocalControl<WorldLocalState>(
                failureA.Value(), ModuleHandle{}, WorldLocalState{1}) &&
                failure.Worlds.AttachLocalControl<WorldLocalState>(
                    failureB.Value(), ModuleHandle{}, WorldLocalState{2}),
            "Could not attach failure-scope state.");
    std::atomic<std::size_t> failureRuns{0};
    auto* failureSource =
        failure.Worlds.GetLocal<WorldLocalState>(failureA.Value());
    auto* failureTarget =
        failure.Worlds.GetLocal<WorldLocalState>(failureB.Value());
    Require(failureSource != nullptr && failureTarget != nullptr,
            "Core could not retain failure-scope fixture state.");
    auto failureUpdate = failure.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(failureUpdate.Bind<CrossWorldCommand>(
                {.Name = "CrossWorld.Failure"},
                failureA.Value(),
                failureB.Value(),
                failureSource,
                failureTarget,
                true,
                &failureRuns) &&
                failureUpdate.Commit(),
            "Could not publish MultiWorldFault probe.");
    auto failed = failure.Scheduling.Run(1);
    Require(failed && failureRuns == 1 &&
                !failure.Worlds.IsRunnable(failureA.Value()) &&
                !failure.Worlds.IsRunnable(failureB.Value()),
            "MultiWorldFault did not pause every associated World.");
}

void TestCandidateTopologyTransaction() {
    Runtime runtime;
    auto world = runtime.Worlds.CreateWorld(
        "ReplacementWorld",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    Require(static_cast<bool>(world), "Could not create replacement World.");
    auto owner = runtime.Modules.RegisterHostGeneration("test.replacement");
    Require(static_cast<bool>(owner), "Could not create replacement owner.");
    const ModuleGenerationOwner previous{owner.Value(), 1};
    const ModuleGenerationOwner candidate{owner.Value(), 2};
    std::atomic<std::size_t> previousRuns{0};
    Require(static_cast<bool>(runtime.Worlds.AttachLocalControl<ReplacementControl>(
                world.Value(), owner.Value(), 1)),
            "Could not attach the initial replacement Control.");
    Require(static_cast<bool>(runtime.Worlds.AttachLocalSystem<ReplaceableSystem>(
                world.Value(), previous, &previousRuns, false)),
            "Could not attach the initial replacement System.");
    Require(runtime.Worlds.InstallModuleBinding(world.Value(), previous, {}).IsSuccess(),
            "Could not register native pair publication metadata.");
    const auto previousMetadata = WorldManagerMetadataTestAccess::Observe(runtime.Worlds, previous);
    auto* resident =
        runtime.Worlds.GetLocalSystem<ReplaceableSystem>(world.Value());
    auto initialRun = runtime.Scheduling.Run(1);
    Require(static_cast<bool>(initialRun) && previousRuns == 1,
            "The resident System did not run before replacement.");

    auto rejectedControl = std::make_shared<ReplacementControl>(
        ReplacementControl{2});
    std::atomic<std::size_t> rejectedRuns{0};
    auto rejectedSystem = std::make_shared<ReplaceableSystem>(
        candidate,
        runtime.Events,
        &rejectedRuns,
        true);
    auto rejected =
        runtime.Worlds.PrepareLocalPairReplacementAtEpochBoundary(
            world.Value(),
            previous,
            candidate,
            rejectedControl,
            rejectedSystem);
    Require(static_cast<bool>(rejected),
            "Could not stage the rejected replacement pair.");
    auto rejectedCommit =
        runtime.Worlds.CommitLocalPairReplacementAtEpochBoundary(
            *rejected.Value());
    Require(!rejectedCommit &&
                rejectedCommit.GetError().Code() ==
                    "scheduler.command_cycle",
            "An invalid candidate topology was published.");
    Require(runtime.Worlds.GetLocalSystem<ReplaceableSystem>(world.Value()) ==
                resident,
            "Rejected topology replacement changed the resident System.");
    runtime.Worlds.CancelLocalPairReplacementAtEpochBoundary(*rejected.Value());
    auto rollbackRun = runtime.Scheduling.Run(1);
    Require(static_cast<bool>(rollbackRun) && previousRuns == 2 &&
                rejectedRuns == 0,
            "The old graph did not continue after candidate rollback.");

    auto acceptedControl = std::make_shared<ReplacementControl>(
        ReplacementControl{3});
    std::atomic<std::size_t> acceptedRuns{0};
    auto acceptedSystem = std::make_shared<ReplaceableSystem>(
        candidate,
        runtime.Events,
        &acceptedRuns,
        false);
    auto metadataWorld = runtime.Worlds.CreateWorld("Pair.Metadata", ValidationMode::Safe);
    Require(metadataWorld && runtime.Worlds.InstallModuleBinding(metadataWorld.Value(), candidate, {}),
            "Could not register native candidate pair metadata.");
    const auto candidateMetadata = WorldManagerMetadataTestAccess::Observe(runtime.Worlds, candidate);
    auto accepted =
        runtime.Worlds.PrepareLocalPairReplacementAtEpochBoundary(
            world.Value(),
            previous,
            candidate,
            acceptedControl,
            acceptedSystem);
    Require(static_cast<bool>(accepted),
            "Could not stage the accepted replacement pair.");
    Require(runtime.Worlds.RemoveModuleBinding(metadataWorld.Value(), candidate.Module),
            "Could not release the native candidate metadata registration scope.");
    runtime.Worlds.PumpLocationObjectRetirement();
    Require(!candidateMetadata.expired(), "An unpublished native pair lost its generation metadata.");
    auto acceptedCommit =
        runtime.Worlds.CommitLocalPairReplacementAtEpochBoundary(
            *accepted.Value());
    Require(static_cast<bool>(acceptedCommit),
            "A valid candidate topology did not publish.");
    runtime.Worlds.RetireLocalPairReplacementAtEpochBoundary(*accepted.Value());
    Require(runtime.Worlds.GetLocalSystem<ReplaceableSystem>(world.Value()) ==
                acceptedSystem.get(),
            "The accepted replacement did not become resident.");
    auto acceptedRun = runtime.Scheduling.Run(1);
    Require(static_cast<bool>(acceptedRun) && acceptedRuns == 1 &&
                previousRuns == 2,
            "The published candidate graph did not replace the old graph.");
    Require(previousMetadata.expired() && !candidateMetadata.expired(),
            "Native pair publication kept old metadata or lost its new binding metadata.");
    Require(runtime.Worlds.RemoveLocalsOwnedBy(candidate.Module) == 1 &&
                runtime.Worlds.RemoveSystemsOwnedBy(candidate.Module) == 1,
            "Could not remove the native candidate pair objects.");
    runtime.Worlds.PumpLocationObjectRetirement();
    Require(!candidateMetadata.expired() && runtime.Worlds.RemoveModuleBinding(world.Value(), candidate.Module),
            "Removing native pair objects lost an installed binding's metadata.");
    runtime.Worlds.PumpLocationObjectRetirement();
    Require(candidateMetadata.expired(), "A retired native pair retained generation metadata.");
}

void TestWorldGenerationPinIsolation() {
    Runtime runtime;
    auto worldA = runtime.Worlds.CreateWorld(
        "GenerationPin.A", ValidationMode::Debug, WorldModuleMode::Manual);
    auto worldB = runtime.Worlds.CreateWorld(
        "GenerationPin.B", ValidationMode::Debug, WorldModuleMode::Manual);
    auto module = runtime.Modules.RegisterHostGeneration(
        "test.world.generation.pin");
    Require(worldA && worldB && module,
            "Could not create World generation pin fixtures.");

    const ModuleGenerationOwner previous{module.Value(), 1};
    const ModuleGenerationOwner candidateOwner{module.Value(), 2};
    Require(runtime.Worlds.InstallModuleBinding(worldA.Value(), previous) &&
                runtime.Worlds.InstallModuleBinding(worldB.Value(), previous),
            "Could not pin two independent Worlds to the resident generation.");
    const auto activeFingerprint = runtime.Worlds.PublicationFingerprint();

    auto objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(worldA.Value(), previous);
    Require(static_cast<bool>(objectQuiesce),
            "Could not quiesce the exact resident generation.");
    auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(objectQuiesce.Value());
    Require(captured && captured.Value().Worlds.size() == 1 &&
                captured.Value().Worlds.front().Handle == worldA.Value(),
            "Scoped capture lost its empty installed World inventory.");
    auto state = std::move(captured).Value();
    ModuleDescriptorSnapshot descriptor;
    descriptor.Id = "test.world.generation.pin";
    descriptor.DisplayName = "World generation pin";
    descriptor.Version = "2.0.0";
    descriptor.Kind = ModuleKind::Ordinary;
    descriptor.GenerationPolicy = ModuleGenerationPolicy::MultiGeneration;
    const auto resources = runtime.ResourceApi();

    auto cancelled = runtime.Worlds.PrepareReplacement(
        previous,
        candidateOwner,
        resources,
        descriptor,
        state,
        std::move(objectQuiesce).Value(),
        std::make_shared<int>(2));
    Require(cancelled && runtime.Worlds.BuildCandidatePlan(cancelled.Value()),
            "Could not build the isolated generation adoption candidate.");
    Require(runtime.Worlds.ModuleBindingOwner(worldA.Value(), module.Value()) ==
                    previous &&
                runtime.Worlds.ModuleBindingOwner(worldB.Value(), module.Value()) ==
                    previous &&
                runtime.Worlds.PublicationFingerprint() == activeFingerprint,
            "Candidate construction changed an active World generation pin.");
    runtime.Worlds.Cancel(cancelled.Value());
    Require(runtime.Worlds.ModuleBindingOwner(worldA.Value(), module.Value()) ==
                    previous &&
                runtime.Worlds.ModuleBindingOwner(worldB.Value(), module.Value()) ==
                    previous,
            "Candidate cancellation disturbed a resident generation pin.");

    objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(worldA.Value(), previous);
    Require(static_cast<bool>(objectQuiesce),
            "Could not re-quiesce the resident generation after cancellation.");
    captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(objectQuiesce.Value());
    Require(static_cast<bool>(captured), "Could not recapture the new exact scoped transaction.");
    state = std::move(captured).Value();
    auto adopted = runtime.Worlds.PrepareReplacement(
        previous,
        candidateOwner,
        resources,
        descriptor,
        state,
        std::move(objectQuiesce).Value(),
        std::make_shared<int>(2));
    Require(adopted && runtime.Worlds.BuildCandidatePlan(adopted.Value()),
            "Could not rebuild the isolated generation adoption candidate.");
    runtime.Worlds.Commit(adopted.Value());
    runtime.Worlds.Retire(adopted.Value());
    Require(runtime.Worlds.ModuleBindingOwner(worldA.Value(), module.Value()) ==
                    candidateOwner &&
                runtime.Worlds.ModuleBindingOwner(worldB.Value(), module.Value()) ==
                    previous &&
                runtime.Worlds.HasModuleBinding(worldA.Value(), module.Value()) &&
                runtime.Worlds.HasModuleBinding(worldB.Value(), module.Value()) &&
                runtime.Worlds.PublicationFingerprint() != activeFingerprint,
            "Independent World adoption did not preserve the unmodified World's exact generation pin.");
}

void TestStaticResidentTopologyScopeIsolation() {
    using Fixture = HostPortFixtureControl<true, true, 9>;
    Fixture::Binds = 0; Fixture::Runs = 0;
    Runtime runtime;
    auto module = runtime.Modules.RegisterHostGeneration("test.static.resident.scope");
    auto world = runtime.Worlds.CreateWorld("Scope isolation", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(module && world, "Could not create static resident scope fixture.");
    const ModuleGenerationOwner owner{module.Value(), 1}, next{module.Value(), 2};
    const auto descriptor = MakeHostPortFixtureModule<true, true, 9>("test.static.resident.scope");
    const auto resourceHost = runtime.ResourceApi();
    auto installed = runtime.Worlds.PrepareStaticInstall(owner, resourceHost, descriptor, std::make_shared<int>(1));
    Require(installed && runtime.Worlds.BuildCandidatePlan(installed.Value()), "Static resident preparation failed.");
    runtime.Worlds.Commit(installed.Value()); runtime.Worlds.Retire(installed.Value());
    auto* resident = static_cast<Fixture*>(runtime.Worlds.GetStaticOpaque(Fixture::ObjectType));
    Require(resident && runtime.Scheduling.Run(1) && Fixture::Runs == 1, "Static resident did not run.");
    const auto* parent = resident->GetSystemHost().Parent();
    const auto commandCount = [](const RuntimePlanSnapshot& plan) {
        std::size_t count = 0;
        for (const auto& unit : plan.Units()) count += unit->Commands().Nodes.size();
        return count;
    };
    // A World-only candidate must retain the Static node even in its projected
    // plan. Cancel exercises the same topology restoration used on failure.
    auto cancelled = runtime.Worlds.PrepareInstall(world.Value(), owner, resourceHost, descriptor, std::make_shared<int>(1));
    Require(static_cast<bool>(cancelled), "World-only candidate preparation failed.");
    auto projected = runtime.Worlds.BuildCandidatePlan(cancelled.Value());
    Require(projected && commandCount(*projected.Value()) == 1, "World candidate excluded an unrelated Static node.");
    runtime.Worlds.Cancel(cancelled.Value());
    Require(resident->GetSystemHost().Parent() == parent && runtime.Scheduling.Run(1) && Fixture::Runs == 2,
            "World candidate rollback did not preserve the Static connection.");
    auto accepted = runtime.Worlds.PrepareInstall(world.Value(), owner, resourceHost, descriptor, std::make_shared<int>(1));
    Require(accepted && runtime.Worlds.BuildCandidatePlan(accepted.Value()), "World candidate rebuild failed.");
    runtime.Worlds.Commit(accepted.Value()); runtime.Worlds.Retire(accepted.Value());
    Require(resident->GetSystemHost().Parent() == parent && runtime.Scheduling.Run(1) && Fixture::Runs == 3,
            "World install detached the same owner's Static host.");
    for (bool commit : {false, true}) {
        auto quiesced = runtime.Worlds.PrepareInstanceQuiescence(owner);
        Require(static_cast<bool>(quiesced), "Static replacement quiescence failed.");
        auto captured = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(quiesced.Value());
        Require(captured && captured.Value().HadStaticScope, "Static replacement lost its scope.");
        auto replacement = runtime.Worlds.PrepareReplacement(owner, next, resourceHost, descriptor,
            captured.Value(), std::move(quiesced).Value(), std::make_shared<int>(2));
        Require(static_cast<bool>(replacement), "Static replacement preparation failed.");
        auto plan = runtime.Worlds.BuildCandidatePlan(replacement.Value());
        Require(plan && commandCount(*plan.Value()) == 1 &&
                resident->GetSystemHost().Parent() == parent,
                "Static replacement projection failed to restore the resident connection.");
        if (commit) {
            runtime.Worlds.Commit(replacement.Value()); runtime.Worlds.Retire(replacement.Value());
            Require(runtime.Worlds.GetStaticOpaque(Fixture::ObjectType) != resident &&
                    runtime.Worlds.HasStaticModuleBinding(next), "AffectsStatic replacement did not publish.");
        } else {
            runtime.Worlds.Cancel(replacement.Value());
            Require(runtime.Worlds.GetStaticOpaque(Fixture::ObjectType) == resident &&
                    resident->GetSystemHost().Parent() == parent, "Static replacement rollback lost its resident.");
        }
        const auto before = Fixture::Runs.load();
        Require(runtime.Scheduling.Run(1) && Fixture::Runs == before + 1,
                "Static command did not run after replacement commit/cancel.");
    }
}

void TestControlOwnedHostReplacementLifecycle() {
    constexpr abi::StringView name{
        "ControlRegisteredSystem",
        sizeof("ControlRegisteredSystem") - 1};
    constexpr auto descriptorValue = abi::MakeHostInjectedControlDescriptor<
        ControlRegisteredSystem>(
        MakeTypeId("test.control.replacement"), name, 0x3333u);

    Runtime runtime;
    auto world = runtime.Worlds.CreateWorld(
        "ControlReplacementWorld",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    auto module = runtime.Modules.RegisterHostGeneration(
        "test.control.replacement.module");
    Require(world && module,
            "Could not create Control replacement fixtures.");
    Require(static_cast<bool>(runtime.Worlds.InstallModuleBinding(
                world.Value(), module.Value())),
            "Could not install the Control replacement World binding.");

    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    std::atomic<std::size_t> quiesces{0};
    ControlRegisteredSystem::Binds = &binds;
    ControlRegisteredSystem::Runs = &runs;
    ControlRegisteredSystem::Quiesces = &quiesces;
    ControlRegisteredSystem::BoundWorld = {};

    const ControlDescriptorSnapshot descriptor{
        .Type = descriptorValue.Type,
        .Name = "ControlRegisteredSystem",
        .Construction = descriptorValue.Construction,
        .Size = descriptorValue.Size,
        .Alignment = descriptorValue.Alignment,
        .ContractHash = descriptorValue.ContractHash,
        .Construct = descriptorValue.Construct,
        .ConstructWithHost = descriptorValue.ConstructWithHost,
        .Destroy = descriptorValue.Destroy,
        .BindControl = descriptorValue.BindControl,
        .GetSystemHost = descriptorValue.GetSystemHost,
        .PrepareQuiesce = descriptorValue.PrepareQuiesce,
        .CommitQuiesce = descriptorValue.CommitQuiesce,
        .AbortQuiesce = descriptorValue.AbortQuiesce,
        .CaptureState = descriptorValue.CaptureState,
        .RestoreState = descriptorValue.RestoreState,
    };
    const auto resources = runtime.ResourceApi();
    auto oldLifetime = std::make_shared<int>(1);
    Require(runtime.Worlds.AttachLocalControl(
                world.Value(),
                OpaqueControlRequest{
                    ModuleGenerationOwner{module.Value(), 1},
                    resources,
                    descriptor,
                    oldLifetime}) &&
                runtime.Scheduling.Run(1),
            "The initial Control-owned Host did not run.");
    Require(binds == 1 && runs == 1,
            "The initial Control-owned Host did not bind and execute.");

    auto objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(
        ModuleGenerationOwner{module.Value(), 1});
    Require(static_cast<bool>(objectQuiesce),
            "The resident Control was not quiesced before replacement.");
    auto state = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
        objectQuiesce.Value());
    Require(static_cast<bool>(state), "Could not capture the resident Control state.");

    auto* resident = runtime.Worlds.GetLocalOpaque(
        world.Value(), descriptor.Type);
    auto cancelled = runtime.Worlds.PrepareReplacement(
        ModuleGenerationOwner{module.Value(), 1},
        ModuleGenerationOwner{module.Value(), 2},
        resources,
        ModuleDescriptorSnapshot{
            {},
            "test.control.replacement.module",
            "Control replacement",
            "2.0.0",
            ModuleKind::Ordinary,
            {},
            {},
            {},
            {descriptor},
            {},
            {},
            {},
            {},
        },
        state.Value(),
        std::move(objectQuiesce).Value(),
        std::make_shared<int>(2));
    Require(cancelled && cancelled.Value().IsValid() &&
                runtime.Worlds.GetLocalOpaque(
                    world.Value(), descriptor.Type) == resident,
            "Preparing a World replacement changed the resident topology.");
    runtime.Worlds.Commit(cancelled.Value());
    Require(cancelled.Value().IsValid() &&
                runtime.Worlds.GetLocalOpaque(
                    world.Value(), descriptor.Type) == resident,
            "A World replacement published without explicit preflight.");
    Require(static_cast<bool>(
                runtime.Worlds.PreflightReplacement(cancelled.Value())),
            "Could not preflight the low-level World replacement probe.");
    runtime.Worlds.Commit(cancelled.Value());
    Require(cancelled.Value().IsValid() &&
                runtime.Worlds.GetLocalOpaque(
                    world.Value(), descriptor.Type) == resident,
            "A World replacement published before its candidate plan was built.");
    const auto activeVersion = runtime.Worlds.PlanVersionOf(world.Value());
    auto candidatePlan = runtime.Worlds.BuildCandidatePlan(cancelled.Value());
    const auto candidateUnit = candidatePlan
                                   ? std::find_if(
                                         candidatePlan.Value()->Units().begin(),
                                         candidatePlan.Value()->Units().end(),
                                         [&](const auto& unit) {
                                             return unit->Id() ==
                                                    runtime.Worlds.PlanUnitOf(
                                                        world.Value());
                                         })
                                   : decltype(candidatePlan.Value()->Units().begin()){};
    Require(candidatePlan &&
                candidateUnit != candidatePlan.Value()->Units().end() &&
                (*candidateUnit)->Version().CodeRevision ==
                    activeVersion.CodeRevision + 1 &&
                runtime.Worlds.GetLocalOpaque(
                    world.Value(), descriptor.Type) == resident &&
                runtime.Worlds.PlanVersionOf(world.Value()) == activeVersion,
            "Candidate plan construction changed the published World topology or revision.");
    runtime.Worlds.Cancel(cancelled.Value());
    Require(!cancelled.Value().IsValid() &&
                runtime.Worlds.GetLocalOpaque(
                    world.Value(), descriptor.Type) == resident,
            "Cancelling a World replacement changed the resident topology.");
    objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(
        ModuleGenerationOwner{module.Value(), 1});
    Require(static_cast<bool>(objectQuiesce),
            "The resident Control could not be quiesced after candidate cancellation.");
    state = runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
        objectQuiesce.Value());
    Require(static_cast<bool>(state),
            "Could not recapture state after candidate cancellation.");

    auto replacement = runtime.Worlds.PrepareReplacement(
        ModuleGenerationOwner{module.Value(), 1},
        ModuleGenerationOwner{module.Value(), 2},
        resources,
        ModuleDescriptorSnapshot{
            {},
            "test.control.replacement.module",
            "Control replacement",
            "2.0.0",
            ModuleKind::Ordinary,
            {},
            {},
            {},
            {descriptor},
            {},
            {},
            {},
            {},
        },
        state.Value(),
        std::move(objectQuiesce).Value(),
        std::make_shared<int>(2));
    Require(static_cast<bool>(replacement),
            "The Control-owned Host replacement did not publish.");
    auto replacementPlan = runtime.Worlds.BuildCandidatePlan(replacement.Value());
    Require(replacementPlan.IsSuccess(), "Could not build the owned replacement plan");
    auto replacementTicket = runtime.Scheduling.SubmitPlan(replacementPlan.Value());
    Require(replacementTicket.IsSuccess(), "Could not submit the owned replacement plan");
    const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (runtime.Scheduling.QueryBuild(replacementTicket.Value()).State == ExecutionBuildState::Pending &&
        std::chrono::steady_clock::now() < readyDeadline) std::this_thread::yield();
    Require(runtime.Scheduling.QueryBuild(replacementTicket.Value()).State == ExecutionBuildState::Ready,
        "The owned replacement plan did not become Ready");
    struct Publication {
        WorldManager* Worlds;
        WorldChangeCandidate Candidate;
    };
    auto publication = std::make_shared<Publication>(Publication{&runtime.Worlds, std::move(replacement).Value()});
    ExecutionPublicationHooks hooks;
    hooks.Context = publication.get(); hooks.Lifetime = publication;
    hooks.BeforeExecutionSwap = [](void*) noexcept {};
    hooks.AfterExecutionSwap = [](void*) noexcept {};
    hooks.TryClaimExecutionSwap = [](void* p) noexcept {
        auto& value = *static_cast<Publication*>(p);
        return value.Candidate.IsValid();
    };
    hooks.ApplyOwnerState = [](void* p) noexcept {
        auto& value = *static_cast<Publication*>(p);
        return value.Worlds->Commit(value.Candidate).IsSuccess();
    };
    hooks.Cancel = [](void* p) noexcept {
        auto& value = *static_cast<Publication*>(p); value.Worlds->Cancel(value.Candidate);
    };
    Require(runtime.Scheduling.QueuePublication(replacementTicket.Value(), std::move(hooks)).IsSuccess(),
        "Could not queue the owned replacement publication");
    Require(runtime.Scheduling.Run(1) && runs == 2,
            "The replacement Control-owned Host did not execute.");
    runtime.Scheduling.DrainRetiredPublications();
    Require(runtime.Worlds.Retire(publication->Candidate), "The original replacement candidate did not retire");
    auto* published = runtime.Worlds.GetLocalOpaque(
        world.Value(), descriptor.Type);
    const auto publishedVersion = runtime.Worlds.PlanVersionOf(world.Value());
    Require(published != nullptr && published != resident &&
                publishedVersion.CodeRevision ==
                    activeVersion.CodeRevision + 1 &&
                binds == 3,
            "Candidate and published Control SystemHosts did not each bind once.");
    Require(quiesces == 2,
            "Control replacement did not preserve explicit quiescence boundaries.");
    Require(runtime.Worlds.RequestPause(world.Value(), "test.replacement.cleanup", "Prepare ordinary World cleanup.") &&
        (runtime.Worlds.FinalizePauses(), true), "Could not pause the replacement World for cleanup");
    auto cleanup = runtime.Worlds.PrepareDestroy(world.Value());
    const bool cleanupReady = cleanup.IsSuccess();
    std::cout << "Direct replacement follow-up World cleanup: ready=" << cleanupReady;
    if (!cleanup) std::cout << " error=" << cleanup.GetError().Code();
    std::cout << '\n';
    if (cleanup) runtime.Worlds.Cancel(cleanup.Value());
    Require(runtime.Worlds.Resume(world.Value()).IsSuccess(), "World cleanup probe did not restore its paused World");
    Require(cleanupReady,
        "Direct replacement discarded its committed candidate before retiring the original Quiesce transaction");
}

void TestImmutableRuntimePlanUnits() {
    Runtime runtime;
    auto worldA = runtime.Worlds.CreateWorld(
        "PlanWorldA", ValidationMode::Safe, WorldModuleMode::Manual);
    auto worldB = runtime.Worlds.CreateWorld(
        "PlanWorldB", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(worldA && worldB, "Could not create immutable plan Worlds.");

    const auto makeCommands = [&](WorldHandle world) {
        CommandPackage<SchedulerCommand> commands;
        const auto* host = runtime.Worlds.GetWorldSystemHost(world);
        commands.SourceHost = host->Id();
        commands.SourceRevision = host->Revision();
        return commands;
    };
    auto unitA1 = runtime.Worlds.BuildWorldPlanUnit(
        worldA.Value(), makeCommands(worldA.Value()));
    auto unitB1 = runtime.Worlds.BuildWorldPlanUnit(
        worldB.Value(), makeCommands(worldB.Value()));
    Require(unitA1 && unitB1,
            "WorldManager did not produce initial immutable plan units.");

    RuntimePlanSnapshotBuilder firstBuilder;
    Require(firstBuilder.AddUnit(unitA1.Value()) &&
                firstBuilder.AddUnit(unitB1.Value()),
            "Could not add immutable plan units to the first snapshot.");
    auto first = firstBuilder.Finish(1, {1, 1, 1});
    Require(static_cast<bool>(first),
            "Could not publish the first immutable plan snapshot.");

    auto* hostA = runtime.Worlds.GetWorldSystemHost(worldA.Value());
    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    auto update = hostA->BeginUpdate();
    Require(update.Bind<CountingCommand>(
                {.Name = "PlanWorldA.Update"}, &binds, &runs) &&
                update.Commit(),
            "Could not change World A plan topology.");
    auto unitA2 = runtime.Worlds.BuildWorldPlanUnit(
        worldA.Value(), makeCommands(worldA.Value()));
    Require(static_cast<bool>(unitA2),
            "WorldManager did not produce the changed World A unit.");
    Require(unitA2.Value()->Id() == unitA1.Value()->Id() &&
                unitA2.Value()->Revision().Value >
                    unitA1.Value()->Revision().Value &&
                unitA2.Value()->Fingerprint() !=
                    unitA1.Value()->Fingerprint(),
            "A changed World did not preserve identity and advance content version.");

    RuntimePlanSnapshotBuilder secondBuilder;
    Require(secondBuilder.AddUnit(unitA2.Value()) &&
                secondBuilder.AddUnit(unitB1.Value()),
            "Could not reuse unchanged World B in the second snapshot.");
    auto second = secondBuilder.Finish(2, {2, 1, 1});
    Require(static_cast<bool>(second) &&
                second.Value()->Units()[1] == first.Value()->Units()[1] &&
                first.Value()->Units()[0] == unitA1.Value(),
            "Immutable snapshot replacement did not share unchanged units.");

    CommandPackage<SchedulerCommand> staleCommands;
    staleCommands.SourceHost = hostA->Id();
    staleCommands.SourceRevision = hostA->Revision() - 1;
    auto stale = runtime.Worlds.BuildWorldPlanUnit(
        worldA.Value(), std::move(staleCommands));
    Require(!stale && stale.GetError().Code() ==
                          "world.plan_unit_revision_mismatch",
            "WorldManager combined commands and metadata from different revisions.");
}

struct PlanDiagnosticFailureCommand final {
    std::size_t Causes = 1;
    void Bind(CommandBindContext& context) {
        for (std::size_t i = 0; i < Causes; ++i)
            context.Reject("test.plan_original_cause", "Original Bind failure.");
    }
    CommandResult Run(CommandRunContext&) noexcept { return CommandResult::Success(); }
};

void TestWorldPlanBuildCauseDiagnostics() {
    // All four WorldManager build-context discard sites, without changing
    // SystemHost's stable outer error or inventing a failing Command owner.
    for (int scope = 0; scope != 4; ++scope) {
        Runtime runtime;
        WorldHandle world;
        ModuleGenerationOwner installation;
        std::unique_ptr<WorldCommandSystemHost> worldChild;
        std::unique_ptr<SchedulerSystemHost> child;
        SystemHostId expectedHost = runtime.Worlds.GetStaticSystemHost().Id();
        const std::size_t causes = scope == 0 ? 66 : 1;
        const auto bind = [&](auto& host) {
            auto update = host.BeginUpdate();
            Require(update.template Bind<PlanDiagnosticFailureCommand>(
                        {.Name = "Fail during plan Bind"}, causes) && update.Commit(),
                    "Could not declare diagnostic failure Command.");
        };
        if (scope == 3) {
            auto created = runtime.Worlds.CreateWorld("DiagnosticWorld", ValidationMode::Safe, WorldModuleMode::Manual);
            Require(static_cast<bool>(created), "Could not create diagnostic World.");
            world = created.Value();
            auto& host = *runtime.Worlds.GetWorldSystemHost(world);
            expectedHost = host.Id();
            worldChild = std::make_unique<WorldCommandSystemHost>("DiagnosticWorldChild", ModuleGenerationOwner{});
            Require(static_cast<bool>(worldChild->Connect(host)), "Could not connect diagnostic World child.");
            bind(*worldChild);
        } else if (scope != 0) {
            if (scope == 2) {
                auto owner = runtime.Modules.RegisterHostGeneration("test.diagnostic.static");
                Require(static_cast<bool>(owner), "Could not register diagnostic Static owner.");
                installation = runtime.Modules.GetPreferredGeneration(owner.Value());
            }
            child = std::make_unique<SchedulerSystemHost>("DiagnosticChild", installation);
            Require(static_cast<bool>(child->Connect(runtime.Worlds.GetStaticSystemHost())),
                    "Could not connect diagnostic child.");
            expectedHost = child->Id();
            bind(*child);
        } else {
            bind(runtime.Worlds.GetStaticSystemHost());
        }
        const auto revision = runtime.Events.Stats().NextRevision;
        auto plan = runtime.Worlds.BuildRuntimePlanSnapshot();
        Require(!plan && plan.GetError().Code() == "system_host.command_bind_failed" &&
                plan.GetError().Message() == "Original Bind failure.", "Build wrapper contract changed.");
        const auto snapshot = runtime.Events.Reader().Snapshot(revision, 100);
        const auto retainedCauses = std::min<std::size_t>(causes, 64);
        Require(snapshot.Complete && snapshot.Events.size() == retainedCauses + 1 &&
                snapshot.Events.front().Code == "world.plan_build_context" &&
                snapshot.Events.front().Message.find("host=" + std::to_string(expectedHost) + " ") != std::string_view::npos &&
                snapshot.Events.front().Message.find("command=unavailable") != std::string_view::npos &&
                snapshot.Events.front().Message.find(scope == 0 ? "truncated=1" : "truncated=0") != std::string_view::npos,
                "Build diagnostic bound or direct host identity was lost.");
        for (std::size_t i = 1; i < snapshot.Events.size(); ++i) {
            const auto& event = snapshot.Events[i];
            Require(event.Code == "test.plan_original_cause" && event.Message == "Original Bind failure." &&
                    event.Producer.World == world && !event.Producer.Module.IsValid() &&
                    event.Producer.Component == MakeTypeId("tye.world.manager") &&
                    event.Subjects.size() == static_cast<std::size_t>(world.IsValid()) +
                                             static_cast<std::size_t>(installation.IsValid()),
                    "Original cause/scope was lost or an inferred Command owner was emitted.");
        }
        const auto failedBefore = runtime.Events.Stats().FailedEmitCount;
        event_log_test::SetStorageFailureHook(&RejectDiagnosticStorage);
        auto rejectedDiagnostics = runtime.Worlds.BuildRuntimePlanSnapshot();
        event_log_test::SetStorageFailureHook(nullptr);
        Require(!rejectedDiagnostics && rejectedDiagnostics.GetError().Code() == "system_host.command_bind_failed" &&
                runtime.Events.Stats().FailedEmitCount > failedBefore,
                "Diagnostic storage rejection replaced the build error or was not observable.");
    }
}

void TestWorldPlanModulePinCacheIdentity() {
    Runtime runtime;
    const auto firstWorld = runtime.Worlds.CreateWorld(
        "Pins.Forward", ValidationMode::Safe, WorldModuleMode::Manual);
    const auto secondWorld = runtime.Worlds.CreateWorld(
        "Pins.Reverse", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(firstWorld && secondWorld, "Could not create module-pin cache Worlds.");
    const std::array<ModuleGenerationOwner, 3> owners{{
        {{51, 1}, 1}, {{52, 1}, 1}, {{53, 1}, 1}}};
    for (std::size_t index = 0; index != owners.size(); ++index) {
        Require(runtime.Worlds.InstallModuleBinding(firstWorld.Value(), owners[index]) &&
                    runtime.Worlds.InstallModuleBinding(secondWorld.Value(), owners[owners.size() - index - 1]),
                "Could not install module-pin cache owners.");
    }
    auto resource = runtime.Resources.Allocate<LayoutProofResource>(owners.front());
    WorldCommandSystemHost resourceHost("Pins.ResourceReaders", owners.front().Module);
    Require(resource && resourceHost.Connect(*runtime.Worlds.GetWorldSystemHost(firstWorld.Value())),
            "Could not attach repeated resource-layout readers.");
    auto update = resourceHost.BeginUpdate();
    Require(update.Bind<LayoutProofCommand>({.Name = "Pins.ReadA"}, &runtime.Resources, resource.Value()) &&
                update.Bind<LayoutProofCommand>({.Name = "Pins.ReadB"}, &runtime.Resources, resource.Value()) &&
                update.Commit(),
            "Could not bind duplicate resource-layout evidence.");
    const auto findUnit = [&](const RuntimePlanSnapshot& snapshot, WorldHandle world) {
        const auto id = runtime.Worlds.PlanUnitOf(world);
        const auto found = std::find_if(snapshot.Units().begin(), snapshot.Units().end(),
            [&](const auto& unit) { return unit->Id() == id; });
        Require(found != snapshot.Units().end(), "Module-pin cache World unit is absent.");
        return *found;
    };
    auto first = runtime.Worlds.BuildRuntimePlanSnapshot();
    auto repeated = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(first && repeated, "Could not build module-pin cache snapshots.");
    const auto firstUnit = findUnit(*first.Value(), firstWorld.Value());
    const auto secondUnit = findUnit(*first.Value(), secondWorld.Value());
    Require(firstUnit->Publication().ModulePins.size() == 3 &&
                secondUnit->Publication().ModulePins.size() == 3 &&
                firstUnit->Commands().Accesses.size() == 2 &&
                firstUnit->Publication().ResourceLayouts.size() == 1 &&
                findUnit(*repeated.Value(), firstWorld.Value()) == firstUnit &&
                findUnit(*repeated.Value(), secondWorld.Value()) == secondUnit,
            "Unchanged module pins rebuilt a World unit because installation order was not canonical.");
    Require(runtime.Worlds.RemoveModuleBinding(firstWorld.Value(), owners.back().Module),
            "Could not remove module-pin cache owner.");
    auto changed = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(changed && findUnit(*changed.Value(), firstWorld.Value()) != firstUnit &&
                findUnit(*changed.Value(), firstWorld.Value())->Publication().ModulePins.size() == 2 &&
                firstUnit->Publication().ModulePins.size() == 3 &&
                findUnit(*changed.Value(), secondWorld.Value()) == secondUnit,
            "Module-pin invalidation changed the old snapshot or rebuilt an unrelated World.");

    const auto publishWithoutRetirement = [&](WorldChangeCandidate& candidate, WorldHandle changedWorld) {
        auto before = runtime.Worlds.BuildRuntimePlanSnapshot();
        auto projected = runtime.Worlds.BuildCandidatePlan(candidate);
        Require(before && projected, "Could not build a non-retiring World change.");
        Require(runtime.Worlds.Commit(candidate) && runtime.Worlds.Retire(candidate),
                "Could not publish and retire the non-retiring World transaction.");
        auto after = runtime.Worlds.BuildRuntimePlanSnapshot();
        Require(after.IsSuccess(), "Could not rebuild after the non-retiring transaction.");
        const auto changedId = runtime.Worlds.PlanUnitOf(changedWorld);
        for (const auto& unit : before.Value()->Units()) {
            if (unit->Id() == changedId) continue;
            const auto found = std::find_if(after.Value()->Units().begin(), after.Value()->Units().end(),
                [&](const auto& current) { return current->Id() == unit->Id(); });
            Require(found != after.Value()->Units().end() && *found == unit,
                    "A non-retiring transaction discarded an unrelated source unit cache.");
        }
        Require(findUnit(*after.Value(), changedWorld)->Validation() ==
                    (runtime.Worlds.GetValidationMode(changedWorld) == ValidationMode::Release
                         ? RuntimePlanValidationMode::Release : RuntimePlanValidationMode::Safe),
                "Preserving unrelated caches lost the changed World's validation mode.");
    };
    auto validation = runtime.Worlds.PrepareValidationMode(firstWorld.Value(), ValidationMode::Release);
    Require(validation.IsSuccess(), "Could not prepare the cache validation transaction.");
    publishWithoutRetirement(validation.Value(), firstWorld.Value());

    ModuleDescriptorSnapshot emptyModule;
    const ModuleGenerationOwner extraOwner{{54, 1}, 1};
    auto install = runtime.Worlds.PrepareInstall(firstWorld.Value(), extraOwner, runtime.ResourceApi(),
        emptyModule, std::make_shared<const int>(1));
    Require(install.IsSuccess(), "Could not prepare the cache installation transaction.");
    publishWithoutRetirement(install.Value(), firstWorld.Value());
    Require(runtime.Worlds.HasModuleBinding(firstWorld.Value(), extraOwner),
            "Cache retention lost the newly installed module binding.");

    const auto dormant = runtime.Worlds.CreateStagedWorld("Pins.Dormant", ValidationMode::Safe);
    Require(dormant.IsSuccess(), "Could not create a staged cache World.");
    auto activation = runtime.Worlds.PrepareActivate(dormant.Value());
    Require(activation.IsSuccess(), "Could not prepare the cache activation transaction.");
    publishWithoutRetirement(activation.Value(), dormant.Value());
    Require(runtime.Worlds.IsRunnable(dormant.Value()), "Cache retention lost World activation.");
}

class ProviderScopeSourceHost final : public SchedulerSystemHost {
public:
    using SchedulerSystemHost::SchedulerSystemHost;
protected:
    Result<void> TranslateLocal(HostBuildContext& context, Builder& output) const override {
        Builder base(Id(), Revision());
        auto translated = SchedulerSystemHost::TranslateLocal(context, base);
        if (!translated) return translated;
        auto package = std::move(base).Finish();
        const auto name = std::to_string(context.CapabilityProviderScopeFingerprint());
        return output.TransformFrom(package, [&](const SchedulerCommand& input) {
            auto command = input;
            command.Name = name;
            return Result<SchedulerCommand>::Success(std::move(command));
        });
    }
};

void TestUnitCacheIncludesProviderScopeInput() {
    Runtime runtime;
    const ModuleGenerationOwner consumer{{61, 1}, 1}, unrelated{{62, 1}, 1};
    Require(runtime.Worlds.InstallStaticModuleBinding(consumer).IsSuccess(), "Scope cache consumer setup failed");
    std::atomic<std::size_t> binds{0}, runs{0};
    ProviderScopeSourceHost staticHost("Scope.Static", consumer.Module);
    ProviderScopeSourceHost coreHost("Scope.Core", ModuleHandle{});
    Require(staticHost.Connect(runtime.Worlds.GetStaticSystemHost()) &&
        coreHost.Connect(runtime.Worlds.GetStaticSystemHost()), "Scope cache Host connection failed");
    for (auto* host : {&staticHost, &coreHost}) {
        auto update = host->BeginUpdate();
        Require(update.Bind<CountingCommand>({.Name = "Scope.Dependent"}, &binds, &runs) && update.Commit(),
            "Scope-dependent command setup failed");
    }
    const auto find = [&](const RuntimePlanSnapshot& snapshot, PlanUnitId id) {
        const auto found = std::find_if(snapshot.Units().begin(), snapshot.Units().end(),
            [&](const auto& unit) { return unit->Id() == id; });
        Require(found != snapshot.Units().end() && !(*found)->Commands().Nodes.empty(), "Scope cache unit missing");
        return *found;
    };
    auto before = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(before.IsSuccess(), "Scope cache initial snapshot failed");
    Require(runtime.Worlds.InstallStaticModuleBinding(unrelated).IsSuccess(), "Scope cache expansion failed");
    HostBuildContext expected;
    const std::array expanded{consumer, unrelated};
    Require(expected.SetCapabilityProviderScope(expanded).IsSuccess(), "Expected scope input failed");
    const auto expectedName = std::to_string(expected.CapabilityProviderScopeFingerprint());
    auto after = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(after.IsSuccess(), "Scope cache expanded snapshot failed");
    const auto staticId = runtime.Worlds.StaticPlanUnitOf(consumer.Module);
    const auto coreId = runtime.Worlds.StaticRootPlanUnit();
    const bool staticFresh = find(*after.Value(), staticId)->Commands().Nodes.front().Command.Name == expectedName;
    const bool coreFresh = find(*after.Value(), coreId)->Commands().Nodes.front().Command.Name == expectedName;
    std::cout << "Provider-scope unit cache: static_fresh=" << staticFresh << " core_fresh=" << coreFresh << '\n';
    Require(staticFresh && coreFresh && find(*after.Value(), staticId) != find(*before.Value(), staticId) &&
        find(*after.Value(), coreId) != find(*before.Value(), coreId),
        "Static/Core unit cache reused source output for a different provider-scope input");
    auto repeated = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(repeated && find(*repeated.Value(), staticId) == find(*after.Value(), staticId) &&
        find(*repeated.Value(), coreId) == find(*after.Value(), coreId), "Unchanged provider scope rebuilt source units");

    ModuleDescriptorSnapshot empty;
    const ModuleGenerationOwner projectedProvider{{63, 1}, 1};
    auto candidate = runtime.Worlds.PrepareStaticInstall(projectedProvider, runtime.ResourceApi(), empty,
        std::make_shared<int>(1));
    Require(candidate.IsSuccess(), "Provider-scope candidate preparation failed");
    auto projected = runtime.Worlds.BuildCandidatePlan(candidate.Value());
    HostBuildContext projectedContext;
    const std::array projectedScope{projectedProvider, unrelated, consumer};
    Require(projectedContext.SetCapabilityProviderScope(projectedScope).IsSuccess(), "Projected provider scope failed");
    const auto projectedName = std::to_string(projectedContext.CapabilityProviderScopeFingerprint());
    Require(projected && find(*projected.Value(), staticId)->Commands().Nodes.front().Command.Name == projectedName &&
        find(*projected.Value(), coreId)->Commands().Nodes.front().Command.Name == projectedName,
        "Candidate unit cache ignored projected provider-scope input");
    runtime.Worlds.Cancel(candidate.Value());
    auto cancelled = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(cancelled && find(*cancelled.Value(), staticId) == find(*after.Value(), staticId) &&
        find(*cancelled.Value(), coreId) == find(*after.Value(), coreId) &&
        cancelled.Value()->Generation() == projected.Value()->Generation() + 1,
        "Cancelled provider-scope candidate polluted resident source cache or refunded generation");
    Require(runtime.Worlds.RemoveStaticModuleBinding(unrelated.Module), "Provider-scope removal failed");
    auto removed = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(removed && find(*removed.Value(), staticId)->Commands().Nodes.front().Command.Name ==
        find(*before.Value(), staticId)->Commands().Nodes.front().Command.Name &&
        find(*removed.Value(), coreId)->Commands().Nodes.front().Command.Name ==
        find(*before.Value(), coreId)->Commands().Nodes.front().Command.Name,
        "Provider-scope removal failed to invalidate source outputs");
}

void TestGenerationPlanMetadataLifetime() {
    using Metadata = WorldManagerMetadataTestAccess;
    {
        Runtime runtime;
        auto world = runtime.Worlds.CreateWorld("Metadata.Bindings", ValidationMode::Safe);
        Require(world.IsSuccess(), "Could not create metadata binding World.");
        for (std::uint64_t generation = 1; generation != 17; ++generation) {
            const ModuleGenerationOwner owner{{71, 1}, generation};
            Require(runtime.Worlds.InstallModuleBinding(world.Value(), owner).IsSuccess(),
                    "Could not register unknown generation metadata.");
            const auto identity = Metadata::Observe(runtime.Worlds, owner);
            ModuleDescriptorSnapshot descriptor;
            descriptor.PlanPolicyFingerprint = generation;
            descriptor.GenerationPolicy = ModuleGenerationPolicy::SingleGenerationOnly;
            Require(runtime.Worlds.InstallStaticModuleBinding(owner, descriptor) &&
                        runtime.Worlds.InstallModuleBinding(world.Value(), owner, descriptor),
                    "Could not upgrade shared unknown metadata.");
            const auto upgraded = Metadata::Observe(runtime.Worlds, owner);
            Require(!identity.owner_before(upgraded) && !upgraded.owner_before(identity) &&
                        Metadata::Count(runtime.Worlds) == 1,
                    "Descriptor upgrade replaced an identity still retained by a binding.");
            auto plan = runtime.Worlds.BuildWorldPlanUnit(world.Value());
            Require(plan && plan.Value()->Publication().ModulePins.size() == 1 &&
                        plan.Value()->Publication().ModulePins.front().Policy == descriptor.GenerationPolicy &&
                        plan.Value()->Publication().ModulePins.front().PlanPolicyFingerprint == generation,
                    "Published metadata did not use the upgraded descriptor.");
            auto conflicting = descriptor;
            ++conflicting.PlanPolicyFingerprint;
            auto rejected = runtime.Worlds.InstallModuleBinding(world.Value(), owner, conflicting);
            Require(!rejected && rejected.GetError().Code() == "world.generation_plan_metadata_conflict",
                    "A resident generation accepted conflicting metadata.");
            Require(runtime.Worlds.RemoveModuleBinding(world.Value(), owner.Module),
                    "Could not remove the World metadata binding.");
            runtime.Worlds.PumpLocationObjectRetirement();
            Require(!identity.expired(), "Removing one scope reclaimed shared Static metadata.");
            Require(runtime.Worlds.RemoveStaticModuleBinding(owner.Module),
                    "Could not remove the final metadata binding.");
            runtime.Worlds.PumpLocationObjectRetirement();
            Require(identity.expired() && Metadata::Count(runtime.Worlds) == 0 &&
                        plan.Value()->Publication().ModulePins.front().PlanPolicyFingerprint == generation,
                    "Retired metadata accumulated, or its copied immutable plan evidence was lost.");
        }
        const ModuleGenerationOwner invalidTargetOwner{{72, 1}, 1};
        Require(!runtime.Worlds.InstallModuleBinding(WorldHandle{}, invalidTargetOwner, {}) &&
                    Metadata::Count(runtime.Worlds) == 0,
                "An invalid World registered orphan generation metadata.");
    }
    {
        Runtime runtime;
        auto first = runtime.Worlds.CreateWorld("Metadata.LeaseA", ValidationMode::Safe);
        auto second = runtime.Worlds.CreateWorld("Metadata.LeaseB", ValidationMode::Safe);
        const ModuleGenerationOwner owner{{73, 1}, 1};
        ModuleDescriptorSnapshot descriptor;
        auto firstLease = std::make_shared<const int>(1);
        auto secondLease = std::make_shared<const int>(2);
        Require(first && second &&
                    runtime.Worlds.InstallModuleBinding(first.Value(), owner, descriptor, firstLease) &&
                    runtime.Worlds.InstallModuleBinding(first.Value(), owner, descriptor, firstLease) &&
                    runtime.Worlds.InstallModuleBinding(second.Value(), owner, descriptor, secondLease) &&
                    Metadata::LeaseCount(runtime.Worlds, owner) == 2,
                "Independent leases were not observed, or one shared lease was registered twice.");
        const auto identity = Metadata::Observe(runtime.Worlds, owner);
        Require(runtime.Worlds.RemoveModuleBinding(first.Value(), owner.Module) &&
                    runtime.Worlds.RemoveModuleBinding(second.Value(), owner.Module),
                "Could not remove independently leased metadata bindings.");
        secondLease.reset();
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(!identity.expired() && Metadata::LeaseCount(runtime.Worlds, owner) == 1,
                "Releasing the most recent lease reclaimed metadata still observed by an earlier lease.");
        auto conflicting = descriptor;
        conflicting.PlanPolicyFingerprint = 99;
        auto rejected = runtime.Worlds.InstallStaticModuleBinding(owner, conflicting);
        Require(!rejected && rejected.GetError().Code() == "world.generation_plan_metadata_conflict",
                "An uninstalled but borrowed generation lost its metadata conflict check.");
        firstLease.reset();
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(identity.expired() && Metadata::Count(runtime.Worlds) == 0,
                "The metadata index kept the last released code lease alive.");
    }
    {
        Runtime runtime;
        auto world = runtime.Worlds.CreateWorld("Metadata.Native", ValidationMode::Safe);
        auto module = runtime.Modules.RegisterHostGeneration("test.metadata.native");
        Require(world && module, "Could not create native metadata ownership fixtures.");
        const ModuleGenerationOwner owner{module.Value(), 1};
        Require(runtime.Worlds.AttachLocalControl<WorldLocalState>(world.Value(), owner, WorldLocalState{7}) &&
                    runtime.Worlds.AttachStaticControl<KernelStaticState>(owner, KernelStaticState{9}) &&
                    runtime.Worlds.InstallModuleBinding(world.Value(), owner, {}),
                "Could not register metadata after native object creation.");
        const auto identity = Metadata::Observe(runtime.Worlds, owner);
        Require(runtime.Worlds.RemoveModuleBinding(world.Value(), owner.Module),
                "Could not remove the native metadata binding.");
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(!identity.expired(), "An existing native object did not retain registered metadata.");
        Require(runtime.Worlds.RemoveLocalsOwnedBy(owner.Module) == 1,
                "Could not remove native Local metadata owner.");
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(!identity.expired(), "Removing a Local reclaimed metadata still used by a Static object.");
        Require(runtime.Worlds.RemoveStaticsOwnedBy(owner.Module) == 1,
                "Could not remove native Static metadata owner.");
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(!identity.expired() && runtime.Worlds.RemoveStaticModuleBinding(owner.Module),
                "An empty but installed native Static binding lost its metadata.");
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(identity.expired() && Metadata::Count(runtime.Worlds) == 0,
                "Native object metadata survived the final object retirement.");
    }
    {
        Runtime runtime;
        auto firstWorld = runtime.Worlds.CreateWorld("Metadata.CandidateA", ValidationMode::Safe);
        auto secondWorld = runtime.Worlds.CreateWorld("Metadata.CandidateB", ValidationMode::Safe);
        Require(firstWorld && secondWorld, "Could not create candidate metadata Worlds.");
        ModuleDescriptorSnapshot descriptor;
        const ModuleGenerationOwner owner{{74, 1}, 1};
        auto first = runtime.Worlds.PrepareInstall(firstWorld.Value(), owner, runtime.ResourceApi(),
            descriptor, std::make_shared<const int>(1));
        auto second = runtime.Worlds.PrepareInstall(secondWorld.Value(), owner, runtime.ResourceApi(),
            descriptor, std::make_shared<const int>(2));
        Require(first && second, "Could not prepare two candidates sharing generation metadata.");
        const auto identity = Metadata::Observe(runtime.Worlds, owner);
        runtime.Worlds.Cancel(first.Value());
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(!identity.expired() && runtime.Worlds.BuildCandidatePlan(second.Value()) &&
                    runtime.Worlds.Commit(second.Value()) && runtime.Worlds.Retire(second.Value()),
                "Cancelling one candidate damaged another candidate's generation metadata.");
        Require(runtime.Worlds.RemoveModuleBinding(secondWorld.Value(), owner.Module),
                "Could not release the published candidate metadata binding.");
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(identity.expired() && Metadata::Count(runtime.Worlds) == 0,
                "A completed candidate ticket retained its preparation metadata or code lease.");
        for (std::uint64_t generation = 2; generation != 18; ++generation) {
            const ModuleGenerationOwner cancelledOwner{owner.Module, generation};
            auto cancelled = generation % 2 == 0
                ? runtime.Worlds.PrepareStaticInstall(cancelledOwner, runtime.ResourceApi(),
                    descriptor, std::make_shared<const int>(1))
                : runtime.Worlds.PrepareInstall(firstWorld.Value(), cancelledOwner, runtime.ResourceApi(),
                    descriptor, std::make_shared<const int>(1));
            Require(cancelled.IsSuccess(), "Could not prepare a repeated cancelled metadata candidate.");
            const auto cancelledIdentity = Metadata::Observe(runtime.Worlds, cancelledOwner);
            runtime.Worlds.Cancel(cancelled.Value());
            runtime.Worlds.PumpLocationObjectRetirement();
            Require(cancelledIdentity.expired() && Metadata::Count(runtime.Worlds) == 0,
                    "Cancelled generations accumulated publication metadata.");
        }
        ModuleDescriptorSnapshot failingDescriptor;
        auto invalid = MakeTypedCounterDescriptor(abi::ObjectScope::World);
        invalid.Size = 0;
        failingDescriptor.Controls.push_back(invalid);
        auto failed = runtime.Worlds.PrepareInstall(firstWorld.Value(), {owner.Module, 18}, runtime.ResourceApi(),
            failingDescriptor, std::make_shared<const int>(1));
        Require(!failed, "Invalid candidate unexpectedly completed object preparation.");
        runtime.Worlds.PumpLocationObjectRetirement();
        Require(Metadata::Count(runtime.Worlds) == 0,
                "Object preparation failure leaked registered generation metadata.");
    }
}

void TestWorldManagerRuntimePlanSnapshot() {
    {
        Runtime bounded;
        auto jump = bounded.Worlds.BuildRuntimePlanSnapshot(40);
        auto next = bounded.Worlds.BuildRuntimePlanSnapshot();
        auto maximum = bounded.Worlds.BuildRuntimePlanSnapshot(std::numeric_limits<std::uint64_t>::max());
        auto exhausted = bounded.Worlds.BuildRuntimePlanSnapshot();
        Require(jump && jump.Value()->Generation() == 40 && next && next.Value()->Generation() == 41 &&
            maximum && maximum.Value()->Generation() == std::numeric_limits<std::uint64_t>::max() &&
            !exhausted && exhausted.GetError().Code() == "world.plan_generation_exhausted",
            "snapshot minimum jump or maximum generation exhaustion changed");
    }
    Runtime runtime;
    auto worldA = runtime.Worlds.CreateWorld(
        "Plan.WorldA", ValidationMode::Safe, WorldModuleMode::Manual);
    auto worldB = runtime.Worlds.CreateWorld(
        "Plan.WorldB", ValidationMode::Safe, WorldModuleMode::Manual);
    auto worldOwner = runtime.Modules.RegisterHostGeneration(
        "test.plan.world.systems");
    auto staticOwner = runtime.Modules.RegisterHostGeneration(
        "test.plan.static.systems");
    Require(worldA && worldB && worldOwner && staticOwner,
            "Could not create authoritative World plan fixtures.");

    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    WorldCommandSystemHost hostA(
        "Plan.WorldA.System",
        worldOwner.Value());
    WorldCommandSystemHost hostB(
        "Plan.WorldB.System",
        worldOwner.Value());
    SchedulerSystemHost staticHost(
        "Plan.Static.System",
        staticOwner.Value());
    Require(hostA.Connect(
                *runtime.Worlds.GetWorldSystemHost(worldA.Value())) &&
                hostB.Connect(
                    *runtime.Worlds.GetWorldSystemHost(worldB.Value())) &&
                staticHost.Connect(runtime.Worlds.GetStaticSystemHost()),
            "Could not attach plan-unit SystemHosts to WorldManager topology.");

    auto updateA = hostA.BeginUpdate();
    auto updateB = hostB.BeginUpdate();
    auto updateStatic = staticHost.BeginUpdate();
    Require(updateA.Bind<CountingCommand>(
                {.Name = "Plan.WorldA.Count"}, &binds, &runs) &&
                updateA.Commit() &&
                updateB.Bind<CountingCommand>(
                    {.Name = "Plan.WorldB.Count"}, &binds, &runs) &&
                updateB.Commit() &&
                updateStatic.Bind<CountingCommand>(
                    {.Name = "Plan.Static.Count"}, &binds, &runs) &&
                updateStatic.Commit(),
            "Could not publish plan-unit commands.");

    std::atomic<std::size_t> transfers{0};
    auto coreUpdate = runtime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(coreUpdate.Bind<CrossWorldCommand>(
                {.Name = "Plan.Core.CrossWorld"},
                worldA.Value(),
                worldB.Value(),
                nullptr,
                nullptr,
                false,
                &transfers) &&
                coreUpdate.Commit(),
            "Could not publish the Core cross-World command.");

    const auto findUnit = [](const RuntimePlanSnapshot& snapshot,
                             PlanUnitId id) {
        const auto found = std::find_if(
            snapshot.Units().begin(),
            snapshot.Units().end(),
            [&](const auto& unit) {
                return unit != nullptr && unit->Id() == id;
            });
        return found == snapshot.Units().end()
                   ? std::shared_ptr<const RuntimePlanUnit>{}
                   : *found;
    };

    auto first = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(first && first.Value()->Units().size() == 4 &&
                first.Value()->Relations().size() == 2,
            "WorldManager did not produce World, Static, Core, and cross-World plan metadata.");
    const auto worldAId = runtime.Worlds.PlanUnitOf(worldA.Value());
    const auto worldBId = runtime.Worlds.PlanUnitOf(worldB.Value());
    const auto staticId = runtime.Worlds.StaticPlanUnitOf(
        staticOwner.Value());
    const auto coreId = runtime.Worlds.StaticRootPlanUnit();
    const auto firstA = findUnit(*first.Value(), worldAId);
    const auto firstB = findUnit(*first.Value(), worldBId);
    const auto firstStatic = findUnit(*first.Value(), staticId);
    const auto firstCore = findUnit(*first.Value(), coreId);
    Require(firstA && firstB && firstStatic && firstCore,
            "An authoritative plan unit identity was missing.");
    Require(firstA->Validation() == RuntimePlanValidationMode::Safe &&
                firstB->Validation() == RuntimePlanValidationMode::Safe,
            "World validation mode did not enter its immutable plan unit.");

    auto validationCandidate = runtime.Worlds.PrepareValidationMode(
        worldA.Value(), ValidationMode::Release);
    Require(static_cast<bool>(validationCandidate),
            "Could not prepare a World validation candidate.");
    auto validationPlan = runtime.Worlds.BuildCandidatePlan(
        validationCandidate.Value());
    const auto validationA = validationPlan
                                 ? findUnit(*validationPlan.Value(), worldAId)
                                 : nullptr;
    const auto validationB = validationPlan
                                 ? findUnit(*validationPlan.Value(), worldBId)
                                 : nullptr;
    Require(
        static_cast<bool>(validationPlan),
        validationPlan
            ? "The validation candidate plan unexpectedly failed."
            : "The validation candidate plan failed: " +
                  std::string(validationPlan.GetError().Code()) + ": " +
                  std::string(validationPlan.GetError().Message()));
    Require(validationPlan && validationA && validationB,
            "The validation candidate did not produce complete World units.");
    Require(validationA != firstA && validationB == firstB,
            "A validation candidate rebuilt an unrelated World unit.");
    Require(validationA->Validation() ==
                RuntimePlanValidationMode::Release,
            "The requested validation mode did not enter the candidate unit.");
    Require(runtime.Worlds.GetValidationMode(worldA.Value()) ==
                ValidationMode::Safe,
            "The candidate validation mode escaped before publication.");
    Require(validationPlan.Value()->Generation() == first.Value()->Generation() + 1,
        "successful candidate did not consume one snapshot generation");
    auto repeatedCandidate = runtime.Worlds.BuildCandidatePlan(validationCandidate.Value());
    const auto repeatedA = repeatedCandidate ? findUnit(*repeatedCandidate.Value(), worldAId) : nullptr;
    Require(repeatedCandidate && repeatedA && repeatedCandidate.Value()->Generation() ==
        validationPlan.Value()->Generation() + 1 && repeatedA != validationA &&
        repeatedA->Version() == validationA->Version() && repeatedA->Fingerprint() == validationA->Fingerprint() &&
        findUnit(*repeatedCandidate.Value(), worldBId) == firstB,
        "candidate rebuild polluted resident cache identity or changed generation/version/fingerprint");
    runtime.Worlds.Cancel(validationCandidate.Value());

    auto partitioned = RuntimePlanPartitioner::Build(*first.Value());
    Require(partitioned && partitioned.Value().size() == 2,
            "Explicit cross-World access did not couple Core with two World units while leaving Static independent.");

    auto second = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(second &&
                findUnit(*second.Value(), worldAId) == firstA &&
                findUnit(*second.Value(), worldBId) == firstB &&
                findUnit(*second.Value(), staticId) == firstStatic &&
                findUnit(*second.Value(), coreId) == firstCore,
            "An unchanged WorldManager snapshot rebuilt immutable plan units.");
    Require(second.Value()->Generation() == repeatedCandidate.Value()->Generation() + 1 &&
        findUnit(*second.Value(), worldAId)->Version() == firstA->Version() &&
        findUnit(*second.Value(), worldAId)->Fingerprint() == firstA->Fingerprint(),
        "Cancel refunded generation or changed resident version/fingerprint");
    auto exceptionCandidate = runtime.Worlds.PrepareValidationMode(worldA.Value(), ValidationMode::Release);
    Require(exceptionCandidate.IsSuccess(), "Could not prepare exception recovery candidate");
    const auto beforeException = runtime.Worlds.PublicationFingerprint();
    world_test::SetPlanSnapshotFinishFailure(true);
    auto exceptionPlan = runtime.Worlds.BuildCandidatePlan(exceptionCandidate.Value());
    world_test::SetPlanSnapshotFinishFailure(false);
    Require(!exceptionPlan && exceptionPlan.GetError().Code() == "world.candidate_plan_allocation_failed" &&
        !exceptionPlan.GetError().Message().empty() && runtime.Worlds.PublicationFingerprint() == beforeException &&
        runtime.Worlds.GetValidationMode(worldA.Value()) == ValidationMode::Safe,
        "candidate exception changed diagnostics or resident topology");
    auto afterException = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(afterException && afterException.Value()->Generation() == second.Value()->Generation() + 1 &&
        findUnit(*afterException.Value(), worldAId) == firstA &&
        findUnit(*afterException.Value(), worldBId) == firstB &&
        findUnit(*afterException.Value(), staticId) == firstStatic &&
        findUnit(*afterException.Value(), coreId) == firstCore,
        "candidate exception consumed generation or replaced resident cache");
    runtime.Worlds.Cancel(exceptionCandidate.Value());

    const auto rootLocalBeforeWorldChange =
        runtime.Worlds.GetStaticSystemHost().LocalRevision();
    auto changeA = hostA.BeginUpdate();
    Require(changeA.Bind<CountingCommand>(
                {.Name = "Plan.WorldA.Second"}, &binds, &runs) &&
                changeA.Commit(),
            "Could not change World A plan input.");
    auto third = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(third &&
                findUnit(*third.Value(), worldAId) != firstA &&
                findUnit(*third.Value(), worldBId) == firstB &&
                findUnit(*third.Value(), staticId) == firstStatic &&
                findUnit(*third.Value(), coreId) == firstCore &&
                runtime.Worlds.GetStaticSystemHost().LocalRevision() ==
                    rootLocalBeforeWorldChange,
            "World A changed unrelated World, Static, or Core plan units.");

    auto changeStatic = staticHost.BeginUpdate();
    Require(changeStatic.Bind<CountingCommand>(
                {.Name = "Plan.Static.Second"}, &binds, &runs) &&
                changeStatic.Commit(),
            "Could not change the Static installation plan input.");
    auto fourth = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(fourth &&
                findUnit(*fourth.Value(), worldAId) ==
                    findUnit(*third.Value(), worldAId) &&
                findUnit(*fourth.Value(), worldBId) == firstB &&
                findUnit(*fourth.Value(), staticId) != firstStatic &&
                findUnit(*fourth.Value(), coreId) == firstCore,
            "A Static installation change rebuilt unrelated plan units.");

    const auto checkPointRevision =
        runtime.Worlds.GetStaticSystemHost().CheckPointRevision();
    auto rootUpdate = runtime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(rootUpdate.DeclareCheckPoint(WorldReadyPointSpec) &&
                rootUpdate.Commit(),
            "Could not change the Static CheckPoint declaration scope.");
    auto fifth = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(fifth &&
                runtime.Worlds.GetStaticSystemHost().CheckPointRevision() >
                    checkPointRevision &&
                findUnit(*fifth.Value(), worldAId) !=
                    findUnit(*fourth.Value(), worldAId) &&
                findUnit(*fifth.Value(), worldBId) !=
                    findUnit(*fourth.Value(), worldBId) &&
                findUnit(*fifth.Value(), staticId) !=
                    findUnit(*fourth.Value(), staticId) &&
                findUnit(*fifth.Value(), coreId) !=
                    findUnit(*fourth.Value(), coreId),
            "A Static CheckPoint scope change did not invalidate its visible plan slices.");
}

void TestRuntimePlanPartitioning() {
    const CommandAccessKey sharedResource{
        MakeTypeId("test.partition.resource"), 1, 7, 0};
    const SchedulerScopeId sharedScope{
        MakeTypeId("test.partition.scope"), 1, 1};
    const auto makeUnit = [&](std::uint64_t object,
                              CommandAccessMode mode,
                              bool hasAccess,
                              ScopedCheckPoint point = {},
                              std::uint64_t topologyRevision = 1,
                              bool definitionOnly = false,
                              RuntimePlanValidationMode validation =
                                  RuntimePlanValidationMode::Inherit) {
        const PlanUnitId id{
            MakeTypeId("test.partition.unit"), 1, object};
        const auto host = 1000 + object;
        const LogicalCommandId logical{
            host, 1, 1};
        const ExecutionNodeId node{logical, 0};
        CommandPackage<SchedulerCommand> commands;
        commands.SourceHost = host;
        commands.SourceRevision = topologyRevision;
        SchedulerCommand command;
        command.Name = "Partition.Command";
        command.Instance = std::make_shared<int>(0);
        command.Invoke = [](void*, CommandRunContext&) noexcept {
            return CommandResult::Success();
        };
        command.Scopes.Primary = sharedScope;
        command.Scopes.Add(sharedScope);
        commands.Nodes.push_back({node, std::move(command)});
        if (hasAccess) {
            commands.Accesses.push_back(CommandAccessBoundary{
                logical,
                sharedResource,
                mode,
                "shared-resource-" + std::to_string(object),
                {{node}, {node}},
                host,
                {},
            });
        }
        if (point.IsValid()) {
            if (definitionOnly) {
                commands.CheckPoints.push_back(ScopedCheckPointDefinition{
                    point,
                    "test.partition.unused",
                    {},
                    {},
                });
            } else {
                commands.Placements.push_back(CommandCheckPointPlacement{
                    {{node}, {node}},
                    {point},
                    {},
                });
            }
        }
        const ExecutionPlanVersion version{topologyRevision, 1, 1};
        const PlanUnitRevision revision{topologyRevision + 2};
        const auto inputFingerprint = MakePlanUnitFingerprint(id, revision, version, commands, validation);
        auto created = RuntimePlanUnit::Create(
            id,
            revision,
            inputFingerprint,
            version,
            sharedScope,
            std::move(commands),
            validation);
        Require(static_cast<bool>(created),
                "Could not create a partition test unit.");
        return created.Value();
    };
    const auto makeSnapshot = [](
                                  std::uint64_t generation,
                                  std::vector<std::shared_ptr<const RuntimePlanUnit>> units,
                                  std::vector<RuntimePlanRelation> relations = {}) {
        RuntimePlanSnapshotBuilder builder;
        for (auto& unit : units) {
            Require(static_cast<bool>(builder.AddUnit(std::move(unit))),
                    "Could not add a partition test unit.");
        }
        for (auto relation : relations) {
            Require(static_cast<bool>(builder.AddRelation(relation)),
                    "Could not add a partition test relation.");
        }
        auto snapshot = builder.Finish(generation, {generation, 1, 1});
        Require(static_cast<bool>(snapshot),
                "Could not finish a partition test snapshot.");
        return snapshot.Value();
    };

    auto readA = makeUnit(1, CommandAccessMode::Read, true);
    auto readB = makeUnit(2, CommandAccessMode::Read, true);
    auto readOnly = RuntimePlanPartitioner::Build(
        *makeSnapshot(1, {readA, readB}));
    Require(readOnly && readOnly.Value().size() == 2,
            "Read/Read or a shared Scope incorrectly coupled plan units.");

    auto writeB = makeUnit(2, CommandAccessMode::Write, true);
    auto conflicted = RuntimePlanPartitioner::Build(
        *makeSnapshot(2, {readA, writeB}));
    Require(conflicted && conflicted.Value().size() == 1 &&
                conflicted.Value()[0].Contains(readA->Id()) &&
                conflicted.Value()[0].Contains(writeB->Id()),
            "A cross-unit Read/Write conflict did not merge its partition.");

    auto inheritedStable = RuntimePlanPartitioner::Build(
        *makeSnapshot(8, {readA, writeB}),
        RuntimePlanPartitionerConfig{
            AmbiguousAccessPolicy::StableSerialize,
            Executor::TyeExecutionContractVersion,
        });
    Require(inheritedStable &&
                inheritedStable.Value().size() == 1 &&
                inheritedStable.Value()[0].AccessPolicy ==
                    AmbiguousAccessPolicy::StableSerialize &&
                !inheritedStable.Value()[0].DetailedConflictDiagnostics,
            "A pure inherited partition did not preserve SchedulerConfig policy.");

    auto releaseRead = makeUnit(
        10,
        CommandAccessMode::Read,
        true,
        {},
        1,
        false,
        RuntimePlanValidationMode::Release);
    auto releaseWrite = makeUnit(
        11,
        CommandAccessMode::Write,
        true,
        {},
        1,
        false,
        RuntimePlanValidationMode::Release);
    auto releasePlan = RuntimePlanPartitioner::Build(
        *makeSnapshot(20, {releaseRead, releaseWrite}));
    Executor validationExecutor;
    Require(releasePlan && releasePlan.Value().size() == 1,
            "Release validation did not retain the conflict closure.");
    Require(releasePlan.Value()[0].AccessPolicy ==
                AmbiguousAccessPolicy::StableSerialize,
            "Release validation did not select stable serialization.");
    auto releaseCompiled = validationExecutor.Compile(
        releasePlan.Value()[0]);
    Require(
        static_cast<bool>(releaseCompiled),
        releaseCompiled
            ? "Release validation unexpectedly failed."
            : "Release validation failed: " +
                  std::string(releaseCompiled.GetError().Code()) + ": " +
                  std::string(releaseCompiled.GetError().Message()));
    auto repeatedRelease = RuntimePlanPartitioner::Build(
        *makeSnapshot(21, {releaseRead, releaseWrite}));
    Require(repeatedRelease &&
                releasePlan.Value()[0].Fingerprint ==
                    repeatedRelease.Value()[0].Fingerprint,
            "Release validation produced a non-deterministic fingerprint.");

    auto inheritedRejectWithRelease = RuntimePlanPartitioner::Build(
        *makeSnapshot(24, {readA, releaseWrite}),
        RuntimePlanPartitionerConfig{
            AmbiguousAccessPolicy::Reject,
            Executor::TyeExecutionContractVersion,
        });
    auto reversedInheritedRejectWithRelease = RuntimePlanPartitioner::Build(
        *makeSnapshot(25, {releaseWrite, readA}),
        RuntimePlanPartitionerConfig{
            AmbiguousAccessPolicy::Reject,
            Executor::TyeExecutionContractVersion,
        });
    Require(
        inheritedRejectWithRelease &&
            reversedInheritedRejectWithRelease &&
            inheritedRejectWithRelease.Value().size() == 1 &&
            inheritedRejectWithRelease.Value()[0].AccessPolicy ==
                AmbiguousAccessPolicy::Reject &&
            reversedInheritedRejectWithRelease.Value()[0].AccessPolicy ==
                AmbiguousAccessPolicy::Reject &&
            inheritedRejectWithRelease.Value()[0].Fingerprint ==
                reversedInheritedRejectWithRelease.Value()[0].Fingerprint &&
            !validationExecutor.Compile(
                inheritedRejectWithRelease.Value()[0]),
        "A Release World downgraded a shared inherited Reject policy.");

    auto debugWrite = makeUnit(
        12,
        CommandAccessMode::Write,
        true,
        {},
        1,
        false,
        RuntimePlanValidationMode::Debug);
    auto mixedDebug = RuntimePlanPartitioner::Build(
        *makeSnapshot(22, {releaseRead, debugWrite}));
    Require(mixedDebug &&
                mixedDebug.Value()[0].AccessPolicy ==
                    AmbiguousAccessPolicy::Reject &&
                !mixedDebug.Value()[0].DetailedConflictDiagnostics &&
                !validationExecutor.Compile(mixedDebug.Value()[0]),
            "A mixed Release/Debug partition did not use the stricter Debug policy.");

    auto safeWrite = makeUnit(
        13,
        CommandAccessMode::Write,
        true,
        {},
        1,
        false,
        RuntimePlanValidationMode::Safe);
    auto mixedSafe = RuntimePlanPartitioner::Build(
        *makeSnapshot(23, {releaseRead, safeWrite}));
    auto safeRejected = validationExecutor.Compile(mixedSafe.Value()[0]);
    Require(mixedSafe && mixedSafe.Value()[0].DetailedConflictDiagnostics &&
                !safeRejected &&
                safeRejected.GetError().Message().find("shared-resource-") !=
                    std::string::npos,
            "Safe validation did not reject with expanded conflict diagnostics.");

    auto inheritedStableWithDebug = RuntimePlanPartitioner::Build(
        *makeSnapshot(26, {readA, debugWrite}),
        RuntimePlanPartitionerConfig{
            AmbiguousAccessPolicy::StableSerialize,
            Executor::TyeExecutionContractVersion,
        });
    auto inheritedStableWithSafe = RuntimePlanPartitioner::Build(
        *makeSnapshot(27, {safeWrite, readA}),
        RuntimePlanPartitionerConfig{
            AmbiguousAccessPolicy::StableSerialize,
            Executor::TyeExecutionContractVersion,
        });
    Require(
        inheritedStableWithDebug && inheritedStableWithSafe &&
            inheritedStableWithDebug.Value()[0].AccessPolicy ==
                AmbiguousAccessPolicy::Reject &&
            !inheritedStableWithDebug.Value()[0].DetailedConflictDiagnostics &&
            inheritedStableWithSafe.Value()[0].AccessPolicy ==
                AmbiguousAccessPolicy::Reject &&
            inheritedStableWithSafe.Value()[0].DetailedConflictDiagnostics,
        "Debug or Safe validation did not dominate inherited stable serialization.");

    const auto invalidAccessPolicy = RuntimePlanPartitioner::Build(
        *makeSnapshot(28, {readA, releaseWrite}),
        RuntimePlanPartitionerConfig{
            static_cast<AmbiguousAccessPolicy>(255),
            Executor::TyeExecutionContractVersion,
        });
    Require(!invalidAccessPolicy &&
                invalidAccessPolicy.GetError().Code() ==
                    "scheduler.access_policy_invalid",
            "RuntimePlanPartitioner accepted an unknown access policy.");

    auto invalidCommands = releaseRead->Commands();
    const PlanUnitId invalidId{
        MakeTypeId("test.partition.invalid_validation"), 1, 1};
    const ExecutionPlanVersion invalidVersion{1, 1, 1};
    const PlanUnitRevision invalidRevision{1};
    const auto invalidMode = static_cast<RuntimePlanValidationMode>(255);
    const auto invalidFingerprint = MakePlanUnitFingerprint(
        invalidId, invalidRevision, invalidVersion, invalidCommands, invalidMode);
    auto invalidUnit = RuntimePlanUnit::Create(
        invalidId,
        invalidRevision,
        invalidFingerprint,
        invalidVersion,
        sharedScope,
        std::move(invalidCommands),
        invalidMode);
    Require(!invalidUnit &&
                invalidUnit.GetError().Code() ==
                    "scheduler.plan_validation_mode_invalid",
            "RuntimePlanUnit accepted an unknown validation mode.");

    constexpr ScopedCheckPoint sharedPoint{
        9001, MakeTypeId("test.partition.static_check_point")};
    auto pointA = makeUnit(3, CommandAccessMode::Read, false, sharedPoint);
    auto pointB = makeUnit(4, CommandAccessMode::Read, false, sharedPoint);
    auto checkPointCoupled = RuntimePlanPartitioner::Build(
        *makeSnapshot(3, {pointA, pointB}));
    Require(checkPointCoupled && checkPointCoupled.Value().size() == 1,
            "A shared scoped CheckPoint did not couple its plan units.");

    auto declarationA = makeUnit(
        6, CommandAccessMode::Read, false, sharedPoint, 1, true);
    auto declarationB = makeUnit(
        7, CommandAccessMode::Read, false, sharedPoint, 1, true);
    auto unusedDeclaration = RuntimePlanPartitioner::Build(
        *makeSnapshot(4, {declarationA, declarationB}));
    Require(unusedDeclaration && unusedDeclaration.Value().size() == 2,
            "An unused CheckPoint declaration became a global partition barrier.");

    auto independent = makeUnit(5, CommandAccessMode::Read, false);
    const RuntimePlanRelation relation{
        readA->Id(),
        independent->Id(),
        RuntimePlanRelationKind::PartitionCoupling,
    };
    auto explicitCoupling = RuntimePlanPartitioner::Build(
        *makeSnapshot(5, {readA, independent}, {relation}));
    Require(explicitCoupling && explicitCoupling.Value().size() == 1,
            "An explicit cross-unit relation did not merge its partition.");

    auto changed = makeUnit(
        1, CommandAccessMode::Write, true, {}, 2);
    auto originalPartition = RuntimePlanPartitioner::Build(
        *makeSnapshot(6, {readA}));
    auto changedPartition = RuntimePlanPartitioner::Build(
        *makeSnapshot(7, {changed}));
    Require(originalPartition && changedPartition &&
                originalPartition.Value()[0].Id ==
                    changedPartition.Value()[0].Id &&
                originalPartition.Value()[0].Fingerprint !=
                    changedPartition.Value()[0].Fingerprint,
            "Partition identity changed with content or content reused an old fingerprint.");
}

void TestExecutorMultiPartitionEpoch() {
    struct BarrierProbe final {
        std::atomic<std::size_t>* Entered = nullptr;
        std::size_t Expected = 0;
    };
    struct ThreadProbe final {
        std::thread::id* Observed = nullptr;
    };
    struct DelayProbe final {
        std::atomic<std::size_t>* Runs = nullptr;
        std::chrono::milliseconds Delay{0};
    };
    struct FatalProbe final {};

    const auto makeCommand = [](
                                 std::string name,
                                 std::shared_ptr<void> instance,
                                 SchedulerCommandInvoke invoke,
                                 ExecutionAffinity affinity =
                                     ExecutionAffinity::AnyWorker) {
        SchedulerCommand command;
        command.Name = std::move(name);
        command.Affinity = affinity;
        command.Instance = std::move(instance);
        command.Invoke = invoke;
        return command;
    };
    const auto makeUnit = [](
                              std::uint64_t object,
                              CommandPackage<SchedulerCommand> commands) {
        const PlanUnitId id{
            MakeTypeId("test.executor.partition.unit"), 1, object};
        const ExecutionPlanVersion version{1, 1, 1};
        const PlanUnitRevision revision{1};
        const auto inputFingerprint = MakePlanUnitFingerprint(id, revision, version, commands);
        auto unit = RuntimePlanUnit::Create(
            id,
            revision,
            inputFingerprint,
            version,
            std::nullopt,
            std::move(commands));
        Require(static_cast<bool>(unit),
                "Could not create an Executor partition unit.");
        return unit.Value();
    };
    const auto makePlans = [](
                               std::uint64_t generation,
                               std::vector<std::shared_ptr<const RuntimePlanUnit>>
                                   units) {
        RuntimePlanSnapshotBuilder builder;
        for (auto& unit : units) {
            Require(static_cast<bool>(builder.AddUnit(std::move(unit))),
                    "Could not add an Executor partition unit.");
        }
        auto snapshot = builder.Finish(generation, {generation, 1, 1});
        Require(static_cast<bool>(snapshot),
                "Could not create an Executor partition snapshot.");
        auto plans = RuntimePlanPartitioner::Build(*snapshot.Value());
        Require(static_cast<bool>(plans),
                "Could not partition an Executor snapshot.");
        return std::move(plans).Value();
    };
    const auto compile = [](Executor& executor,
                            std::vector<ExecutionPartitionPlan> plans) {
        std::vector<std::shared_ptr<CompiledExecutionPartition>> result;
        for (const auto& plan : plans) {
            auto partition = executor.Compile(plan);
            Require(static_cast<bool>(partition),
                    "Could not compile an execution partition.");
            result.push_back(std::move(partition).Value());
        }
        return result;
    };

    std::atomic<std::size_t> entered{0};
    const auto barrierInvoke = [](
                                   void* storage,
                                   CommandRunContext&) noexcept {
        auto& probe = *static_cast<BarrierProbe*>(storage);
        probe.Entered->fetch_add(1, std::memory_order_acq_rel);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (probe.Entered->load(std::memory_order_acquire) <
               probe.Expected) {
            if (std::chrono::steady_clock::now() >= deadline) {
                return CommandResult::Fatal(
                    "test.partition_parallelism_missing",
                    "Independent execution partitions did not overlap.");
            }
            std::this_thread::yield();
        }
        return CommandResult::Success();
    };
    std::vector<std::shared_ptr<const RuntimePlanUnit>> parallelUnits;
    for (std::uint64_t object = 1; object <= 2; ++object) {
        const auto host = 4000 + object;
        CommandPackage<SchedulerCommand> commands;
        commands.SourceHost = host;
        commands.SourceRevision = 1;
        commands.Nodes.push_back({
            ExecutionNodeId{LogicalCommandId{host, 1, 1}, 0},
            makeCommand(
                "Partition.Barrier",
                std::make_shared<BarrierProbe>(BarrierProbe{&entered, 2}),
                barrierInvoke),
        });
        parallelUnits.push_back(makeUnit(object, std::move(commands)));
    }

    Executor executor;
    auto parallelPartitions = compile(
        executor, makePlans(1, std::move(parallelUnits)));
    Require(parallelPartitions.size() == 2,
            "Independent units did not remain separate execution partitions.");
    auto reusedPartition = parallelPartitions.back();
    ActiveExecutionSet parallelSet{1, std::move(parallelPartitions)};
    auto parallelReport = executor.Execute(
        parallelSet, ScopeExecutionSnapshot{});
    Require(!parallelReport.CoreFatal && parallelReport.Executed == 2 &&
                parallelReport.MaxParallelWidth >= 2 && entered == 2,
            "Executor did not run independent partitions in one shared Epoch.");

    ActiveExecutionSet reusedSet{
        2,
        {parallelSet.Partitions.front(), reusedPartition},
    };
    Require(reusedSet.Partitions.back() == reusedPartition,
            "An unchanged compiled partition could not be shared by a new execution set.");
    entered.store(0, std::memory_order_release);
    auto reusedReport = executor.Execute(reusedSet, ScopeExecutionSnapshot{});
    Require(!reusedReport.CoreFatal && reusedReport.Executed == 2 &&
                entered == 2,
            "A shared compiled partition could not execute in a later plan generation.");

    std::thread::id observed;
    const auto threadInvoke = [](
                                  void* storage,
                                  CommandRunContext&) noexcept {
        *static_cast<ThreadProbe*>(storage)->Observed =
            std::this_thread::get_id();
        return CommandResult::Success();
    };
    CommandPackage<SchedulerCommand> affinityCommands;
    affinityCommands.SourceHost = 5001;
    affinityCommands.SourceRevision = 1;
    affinityCommands.Nodes.push_back({
        ExecutionNodeId{LogicalCommandId{5001, 1, 1}, 0},
        makeCommand(
            "Partition.SchedulerThread",
            std::make_shared<ThreadProbe>(ThreadProbe{&observed}),
            threadInvoke,
            ExecutionAffinity::SchedulerThread),
    });
    ActiveExecutionSet affinitySet{
        3,
        compile(
            executor,
            makePlans(3, {makeUnit(3, std::move(affinityCommands))})),
    };
    const auto schedulerThread = std::this_thread::get_id();
    auto affinityReport = executor.Execute(
        affinitySet, ScopeExecutionSnapshot{});
    Require(!affinityReport.CoreFatal && affinityReport.Executed == 1 &&
                observed == schedulerThread,
            "A partitioned SchedulerThread command left the Epoch owner thread.");

    const auto fatalInvoke = [](
                                 void*,
                                 CommandRunContext&) noexcept {
        return CommandResult::Fatal(
            "test.partition_fatal", "Expected partition fatal result.");
    };
    const auto delayInvoke = [](
                                 void* storage,
                                 CommandRunContext&) noexcept {
        auto& probe = *static_cast<DelayProbe*>(storage);
        probe.Runs->fetch_add(1, std::memory_order_relaxed);
        std::this_thread::sleep_for(probe.Delay);
        return CommandResult::Success();
    };
    std::atomic<std::size_t> delayedRuns{0};
    std::atomic<std::size_t> downstreamRuns{0};
    CommandPackage<SchedulerCommand> fatalCommands;
    fatalCommands.SourceHost = 6001;
    fatalCommands.SourceRevision = 1;
    fatalCommands.Nodes.push_back({
        ExecutionNodeId{LogicalCommandId{6001, 1, 1}, 0},
        makeCommand(
            "Partition.Fatal",
            std::make_shared<FatalProbe>(),
            fatalInvoke),
    });
    CommandPackage<SchedulerCommand> delayedCommands;
    delayedCommands.SourceHost = 6002;
    delayedCommands.SourceRevision = 1;
    const ExecutionNodeId delayNode{LogicalCommandId{6002, 1, 1}, 0};
    const ExecutionNodeId downstreamNode{LogicalCommandId{6002, 2, 1}, 0};
    delayedCommands.Nodes.push_back({
        delayNode,
        makeCommand(
            "Partition.Delay",
            std::make_shared<DelayProbe>(
                DelayProbe{&delayedRuns, std::chrono::milliseconds(50)}),
            delayInvoke),
    });
    delayedCommands.Nodes.push_back({
        downstreamNode,
        makeCommand(
            "Partition.AfterFatal",
            std::make_shared<DelayProbe>(
                DelayProbe{&downstreamRuns, std::chrono::milliseconds(0)}),
            delayInvoke),
    });
    delayedCommands.Edges.push_back({
        delayNode,
        downstreamNode,
        ExecutionEdgeKind::Dependency,
    });
    ActiveExecutionSet fatalSet{
        4,
        compile(
            executor,
            makePlans(
                4,
                {makeUnit(4, std::move(fatalCommands)),
                 makeUnit(5, std::move(delayedCommands))})),
    };
    auto fatalReport = executor.Execute(fatalSet, ScopeExecutionSnapshot{});
    Require(fatalReport.CoreFatal && fatalReport.Failed == 1 &&
                fatalReport.Skipped >= 1 && downstreamRuns == 0,
            "CoreFatal state was not shared across execution partitions.");
}

void TestLegacyCompiledPublication() {
    Runtime runtime;
    auto ledger = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(ledger && runtime.Scheduling.ConfigureCompiledDiagnostics(*ledger.Value(), 1024 * 1024), "legacy diagnostics setup failed");
    auto topology = runtime.Scheduling.TopologyCallbacks();
    Require(static_cast<bool>(topology.Prepare(topology.Context)), "legacy candidate failed");
    const auto find = [](const SchedulerDiagnosticSnapshot& snapshot, DiagnosticGraphState state) {
        for (const auto& plan : snapshot.Plans) if (plan.State == state && plan.Compiled.Value &&
            plan.Compiled.Value->Partitions.size() == 1 && plan.Compiled.Value->Partitions[0].Graph.Value)
            return plan.Compiled.Value->Partitions[0].Graph.Graph;
        return std::uint64_t{0};
    };
    const auto candidate = find(runtime.Scheduling.DiagnosticSnapshot(), DiagnosticGraphState::Candidate);
    Require(candidate != 0, "legacy candidate diagnostic missing");
    topology.Cancel(topology.Context);
    Require(find(runtime.Scheduling.DiagnosticSnapshot(), DiagnosticGraphState::Candidate) == 0,
        "cancelled legacy candidate remains current");
    Require(static_cast<bool>(topology.Prepare(topology.Context)), "legacy replacement candidate failed");
    topology.Commit(topology.Context);
    const auto active = find(runtime.Scheduling.DiagnosticSnapshot(), DiagnosticGraphState::Active);
    Require(active != 0 && active != candidate, "legacy active diagnostic missing");
    Require(static_cast<bool>(topology.Prepare(topology.Context)), "legacy next candidate failed");
    topology.Commit(topology.Context);
    Require(find(runtime.Scheduling.DiagnosticSnapshot(), DiagnosticGraphState::Retired) == active,
        "legacy last-retired graph not retained as values");
}

void TestSchedulerIncrementalPlanTransaction(bool diagnostics = false) {
    struct PlanProbe final {
        std::atomic<std::size_t>* Runs = nullptr;
    };
    struct PublicationProbe final {
        std::atomic<std::size_t> Commits{0};
        std::atomic<std::size_t> Cancels{0};
    };

    const auto invoke = [](
                            void* storage,
                            CommandRunContext&) noexcept {
        static_cast<PlanProbe*>(storage)->Runs->fetch_add(
            1, std::memory_order_relaxed);
        return CommandResult::Success();
    };
    const auto makeUnit = [invoke, diagnostics](
                              std::uint64_t object,
                              std::uint64_t revision,
                              std::atomic<std::size_t>& runs,
                              bool invalidAccess = false,
                              std::weak_ptr<void>* observedInstance = nullptr) {
        const auto host = 7000 + object;
        const LogicalCommandId logical{diagnostics ? host + 100000 : host, 1, 1};
        const ExecutionNodeId node{logical, 0};
        CommandPackage<SchedulerCommand> commands;
        commands.SourceHost = host;
        commands.SourceRevision = revision;
        SchedulerCommand command;
        command.Name = "Plan.Transaction";
        auto instance = std::make_shared<PlanProbe>(PlanProbe{&runs});
        if (observedInstance != nullptr) {
            *observedInstance = instance;
        }
        command.Instance = std::move(instance);
        command.Invoke = invoke;
        commands.Nodes.push_back({node, std::move(command)});
        if (diagnostics) {
            commands.Hosts = {{host, 0, "carrier", ExecutionAffinity::AnyWorker},
                {logical.Host, host, "source [source Host 1]", ExecutionAffinity::AnyWorker}};
            commands.Exports.push_back({logical.Host, 12345, "scoped-port", {{node}, {node}}});
        }
        if (invalidAccess) {
            commands.Accesses.push_back(CommandAccessBoundary{
                logical,
                CommandAccessKey{
                    MakeTypeId("test.plan.invalid_access"), 1, object, 0},
                CommandAccessMode::Read,
                "invalid-access",
                {{node}, {node}},
                0,
                {},
            });
        }
        const PlanUnitId id{
            MakeTypeId("test.scheduler.plan.unit"), 1, object};
        const PlanUnitRevision unitRevision{revision};
        const ExecutionPlanVersion version{revision, 1, 1};
        const auto inputFingerprint = MakePlanUnitFingerprint(id, unitRevision, version, commands);
        auto unit = RuntimePlanUnit::Create(
            id,
            unitRevision,
            inputFingerprint,
            version,
            std::nullopt,
            std::move(commands));
        Require(static_cast<bool>(unit),
                "Could not create a Scheduler transaction plan unit.");
        return unit.Value();
    };
    const auto makePlan = [](
                              std::uint64_t generation,
                              std::vector<std::shared_ptr<const RuntimePlanUnit>>
                                  units) {
        RuntimePlanSnapshotBuilder builder;
        for (auto& unit : units) {
            Require(static_cast<bool>(builder.AddUnit(std::move(unit))),
                    "Could not add a Scheduler transaction plan unit.");
        }
        auto plan = builder.Finish(generation, {generation, 1, 1});
        Require(static_cast<bool>(plan),
                "Could not finish a Scheduler transaction plan.");
        return plan.Value();
    };
    const auto waitForTerminalBuild = [](
                                          Scheduler& scheduler,
                                          ExecutionBuildTicket ticket) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (true) {
            const auto status = scheduler.QueryBuild(ticket);
            if (status.State != ExecutionBuildState::Pending) {
                return status;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                throw std::runtime_error(
                    "Scheduler background plan build did not complete.");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto hooks = [](const std::shared_ptr<PublicationProbe>& probe) {
        return ExecutionPublicationHooks{
            probe.get(),
            [](void* context) noexcept {
                static_cast<PublicationProbe*>(context)->Commits.fetch_add(
                    1, std::memory_order_relaxed);
            },
            [](void*) noexcept {},
            [](void* context) noexcept {
                static_cast<PublicationProbe*>(context)->Cancels.fetch_add(
                    1, std::memory_order_relaxed);
            },
            probe,
            [](void*) noexcept { return true; },
        };
    };

    {
        Runtime waiting;
        std::atomic<std::size_t> runs{0};
        auto initial = waiting.Scheduling.SubmitPlan(makePlan(1, {makeUnit(90, 1, runs)}));
        Require(initial && waitForTerminalBuild(waiting.Scheduling, initial.Value()).State == ExecutionBuildState::Ready &&
            waiting.Scheduling.QueuePublication(initial.Value()) && waiting.Scheduling.Run(1),
            "Could not publish prepared-quiesce waiting baseline.");
        auto prepared = waiting.Scheduling.PrepareAsyncQuiesce({}, {});
        Require(bool(prepared), "Could not prepare Scheduler-owned quiesce.");
        struct PreparationProbe {
            Scheduler* Scheduling;
            std::atomic<std::size_t> Calls{0};
        } probe{&waiting.Scheduling};
        const SchedulerEpochPreparationHook preparation{&probe, [](void* context) noexcept {
            auto& value = *static_cast<PreparationProbe*>(context);
            if (++value.Calls > 200) value.Scheduling->RequestStop();
            return true;
        }};
        const auto before = runs.load();
        std::atomic<bool> aborted{false};
        std::atomic<bool> ranWhilePrepared{false};
        std::jthread cancel([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            ranWhilePrepared.store(runs.load() != before);
            aborted.store(bool(waiting.Scheduling.AbortAsyncQuiesce(prepared.Value())));
        });
        auto resumed = waiting.Scheduling.Run(1, preparation);
        cancel.join();
        Require(aborted && !ranWhilePrepared && resumed && !resumed.Value().CoreFatal && resumed.Value().Epochs == 1 &&
            resumed.Value().Executed == 1 && runs == before + 1 && probe.Calls <= 200,
            "Prepared quiesce must wait without spinning or executing old callbacks, then Abort resumes one real Epoch: aborted=" +
                std::to_string(aborted.load()) + ", early=" + std::to_string(ranWhilePrepared.load()) +
                ", calls=" + std::to_string(probe.Calls.load()) + ", runs=" + std::to_string(runs.load()) +
                ", epochs=" + std::to_string(resumed ? resumed.Value().Epochs : 0) +
                ", executed=" + std::to_string(resumed ? resumed.Value().Executed : 0) +
                ", fatal=" + std::to_string(resumed ? resumed.Value().CoreFatal : false));
        prepared = waiting.Scheduling.PrepareAsyncQuiesce({}, {});
        Require(bool(prepared), "Could not prepare stop-while-waiting quiesce.");
        probe.Calls = 0;
        std::jthread stop([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            waiting.Scheduling.RequestStop();
        });
        auto stopped = waiting.Scheduling.Run(1, preparation);
        stop.join();
        Require(stopped && !stopped.Value().CoreFatal && stopped.Value().Epochs == 0 &&
            stopped.Value().Executed == 0 && runs == before + 1 && probe.Calls <= 200,
            "Stop during prepared quiesce must return without fabricating a completed Epoch.");
        Require(bool(waiting.Scheduling.AbortAsyncQuiesce(prepared.Value())), "Stopped quiesce must remain abortable.");

        prepared = waiting.Scheduling.PrepareAsyncQuiesce({}, {});
        Require(bool(prepared), "Could not prepare deterministic Abort window.");
        const auto execution = prepared.Value()->ExecutionOwner;
        const auto epochsBefore = waiting.Scheduling.Snapshot().Epochs;
        const auto runsBefore = runs.load();
        struct AbortWindowProbe {
            Scheduler* Scheduling;
            ActiveExecutionSet* Execution;
            std::atomic<std::size_t>* Runs;
            std::size_t EpochsBefore;
            std::size_t RunsBefore;
            std::size_t Calls = 0;
            bool Observed = false;
        } window{&waiting.Scheduling, execution.get(), &runs, epochsBefore, runsBefore};
        ExecutionAbortEntered = false; ExecutionAbortRelease = false; aborted = false;
        async_execution_runtime_test::SetExecutionAbortClaimedHook(&HoldExecutionAbort);
        std::jthread abortWorker([&] {
            aborted.store(bool(waiting.Scheduling.AbortAsyncQuiesce(prepared.Value())));
        });
        const auto entryDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (!ExecutionAbortEntered.load() && std::chrono::steady_clock::now() < entryDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool phaseClaimed = ExecutionAbortEntered &&
            prepared.Value()->Phase.load() == AsyncQuiesceTransactionPhase::Aborted &&
            execution->CurrentOperation() == ActiveExecutionOperation::PreparingQuiesce;
        auto windowRun = waiting.Scheduling.Run(1, {&window, [](void* context) noexcept {
            auto& state = *static_cast<AbortWindowProbe*>(context);
            if (++state.Calls == 3) {
                state.Observed = state.Execution->CurrentOperation() == ActiveExecutionOperation::PreparingQuiesce &&
                    state.Scheduling->Snapshot().Epochs == state.EpochsBefore && state.Runs->load() == state.RunsBefore;
                ExecutionAbortRelease.store(true, std::memory_order_release);
            }
            return true;
        }});
        ExecutionAbortRelease = true;
        abortWorker.join();
        async_execution_runtime_test::SetExecutionAbortClaimedHook(nullptr);
        Require(phaseClaimed && window.Observed && aborted && windowRun && !windowRun.Value().CoreFatal &&
            windowRun.Value().Epochs == 1 && windowRun.Value().Executed == 1 && runs == runsBefore + 1,
            "Aborted phase must not release execution before participant cleanup returns Idle.");
    }

    Runtime runtime;
    auto diagnosticLedgerResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(diagnosticLedgerResult), "publication diagnostic ledger failed");
    auto diagnosticLedger = std::move(diagnosticLedgerResult).Value();
    if (diagnostics) Require(static_cast<bool>(runtime.Scheduling.ConfigureCompiledDiagnostics(*diagnosticLedger, 1024 * 1024)),
        "publication diagnostic setup failed");
    SchedulerDiagnosticSnapshot retainedDiagnostics;
    std::atomic<std::size_t> worldARuns{0};
    std::atomic<std::size_t> worldBRuns{0};
    std::weak_ptr<void> firstExecutionInstance;
    auto worldA1 = makeUnit(
        1, 1, worldARuns, false, &firstExecutionInstance);
    auto worldB1 = makeUnit(2, 1, worldBRuns);
    const std::array sourceTables{worldA1->Commands().Hosts, worldB1->Commands().Hosts};
    const std::array sourceExports{worldA1->Commands().Exports, worldB1->Commands().Exports};
    const auto checkSourceDiagnostics = [&](const SchedulerDiagnosticSnapshot& snapshot, bool detailed) {
        for (const auto& plan : snapshot.Plans) for (const auto& unit : plan.Units) {
            if (!detailed) {
                Require(unit.SourceHosts.empty(), "summary Scheduler diagnostic retained detailed source scopes");
                continue;
            }
            const auto index = unit.Id.Object - 1;
            Require(index < sourceTables.size() && unit.SourceHosts == sourceTables[index] && unit.Commands.size() == 1,
                "actual Scheduler diagnostic lost the Plan source Host mapping");
            const auto& exported = sourceExports[index].front();
            Require(unit.Commands[0].Node == exported.Boundary.Entries.front() &&
                unit.Commands[0].Node.Origin.Host == exported.SourceHost &&
                unit.SourceHosts[1].Host == exported.SourceHost && unit.SourceHosts[1].Parent == unit.SourceHost,
                "Scheduler diagnostic Command/Export origin does not match the source scope");
        }
    };
    auto first = runtime.Scheduling.SubmitPlan(
        makePlan(1, {worldA1, worldB1}));
    Require(static_cast<bool>(first),
            "Scheduler rejected the initial immutable plan.");
    const auto firstReady = waitForTerminalBuild(
        runtime.Scheduling, first.Value());
    Require(firstReady.State == ExecutionBuildState::Ready &&
                firstReady.CompiledPartitions == 2 &&
                firstReady.ReusedPartitions == 0,
            "The initial plan did not compile two independent partitions.");
    if (diagnostics) {
        auto snapshot = runtime.Scheduling.DiagnosticSnapshot();
        bool found = false;
        for (const auto& plan : snapshot.Plans) if (plan.State == DiagnosticGraphState::Candidate && plan.PlanGeneration == 1) {
            found = plan.Compiled.Value && plan.Compiled.Value->Partitions.size() == 2;
            if (found) for (const auto& part : plan.Compiled.Value->Partitions)
                Require(part.Graph.Value && part.ExecutionSet == 0 && part.PlanGeneration == 1 && part.Partition != 0,
                    "candidate diagnostics invented executed identity or omitted compiled graph");
        }
        Require(found, "ready candidate compiled diagnostic missing");
        checkSourceDiagnostics(snapshot, true);
    }
    auto firstPublication = std::make_shared<PublicationProbe>();
    Require(static_cast<bool>(runtime.Scheduling.QueuePublication(
                first.Value(), hooks(firstPublication))),
            "Could not queue the initial plan publication.");
    auto firstRun = runtime.Scheduling.Run(1);
    Require(firstRun && firstRun.Value().Executed == 2 &&
                worldARuns == 1 && worldBRuns == 1 &&
                firstPublication->Commits == 1 &&
                runtime.Scheduling.QueryBuild(first.Value()).State ==
                    ExecutionBuildState::Published,
            "The initial partition set did not publish at the execution boundary.");
    if (diagnostics) {
        retainedDiagnostics = runtime.Scheduling.DiagnosticSnapshot();
        bool found = false;
        for (const auto& plan : retainedDiagnostics.Plans) if (plan.State == DiagnosticGraphState::Active) {
            found = plan.Compiled.Value && plan.Compiled.Value->Partitions.size() == 2;
            if (found) for (const auto& part : plan.Compiled.Value->Partitions)
                Require(part.ExecutionSet != 0 && part.PlanGeneration == 1 && part.Graph.Value,
                    "active diagnostic lacks actual execution/plan/graph identity");
        }
        Require(found, "active compiled diagnostic missing");
        checkSourceDiagnostics(retainedDiagnostics, true);
        checkSourceDiagnostics(runtime.Scheduling.DiagnosticSnapshot(false), false);
    }
    worldA1.reset();

    auto worldA2 = makeUnit(1, 2, worldARuns);
    auto second = runtime.Scheduling.SubmitPlan(
        makePlan(2, {worldA2, worldB1}));
    Require(static_cast<bool>(second),
            "Scheduler rejected the second immutable plan.");
    const auto secondReady = waitForTerminalBuild(
        runtime.Scheduling, second.Value());
    Require(secondReady.State == ExecutionBuildState::Ready &&
                secondReady.CompiledPartitions == 1 &&
                secondReady.ReusedPartitions == 1,
            "Scheduler did not reuse the unchanged World B partition.");
    auto secondPublication = std::make_shared<PublicationProbe>();
    Require(static_cast<bool>(runtime.Scheduling.QueuePublication(
                second.Value(), hooks(secondPublication))),
            "Could not queue the second plan publication.");

    auto invalid = runtime.Scheduling.SubmitPlan(makePlan(
        3,
        {makeUnit(1, 3, worldARuns, true), worldB1}));
    Require(static_cast<bool>(invalid),
            "Scheduler did not observe the newer invalid plan.");
    const auto invalidStatus = waitForTerminalBuild(
        runtime.Scheduling, invalid.Value());
    Require(invalidStatus.State == ExecutionBuildState::Failed &&
                invalidStatus.Failure &&
                invalidStatus.Failure->Code() ==
                    "scheduler.unconsumed_access_domain" &&
                runtime.Scheduling.QueryBuild(second.Value()).State ==
                    ExecutionBuildState::Queued &&
                secondPublication->Cancels == 0 &&
                secondPublication->Commits == 0,
            "A newer failed build disturbed an independent queued candidate.");
    auto staleAfterFailure = runtime.Scheduling.SubmitPlan(
        makePlan(2, {worldA2, worldB1}));
    Require(!staleAfterFailure &&
                staleAfterFailure.GetError().Code() ==
                    "scheduler.plan_generation_not_newer",
            "Scheduler accepted a plan older than its latest failed observation.");

    const auto buildsBeforePublication =
        runtime.Scheduling.Snapshot().GraphBuilds;
    auto secondRun = runtime.Scheduling.Run(1);
    Require(secondRun && secondRun.Value().Executed == 2 &&
                worldARuns == 2 && worldBRuns == 2 &&
                runtime.Scheduling.Snapshot().GraphBuilds ==
                    buildsBeforePublication + 1 &&
                secondPublication->Commits == 1 &&
                runtime.Scheduling.QueryBuild(second.Value()).State ==
                    ExecutionBuildState::Published,
            "The failed plan prevented the older queued candidate from publishing.");
    Require(!firstExecutionInstance.expired(),
            "Scheduler destroyed the old ExecutionSet inside EpochBoundary.");
    runtime.Scheduling.DrainRetiredPublications();
    Require(firstExecutionInstance.expired(),
            "Scheduler did not release the old ExecutionSet during control-thread retirement drain.");
    if (diagnostics) {
        const auto snapshot = runtime.Scheduling.DiagnosticSnapshot();
        bool found = false;
        for (const auto& plan : snapshot.Plans) if (plan.State == DiagnosticGraphState::Retired && plan.PlanGeneration == 1) {
            found = plan.Compiled.Value && plan.Compiled.Value->Partitions.size() == 2 &&
                plan.ExpectedCompiledPartitions.size() == 2 && plan.Partitions == 2;
            unsigned retired = 0, shared = 0;
            if (found) for (const auto& part : plan.Compiled.Value->Partitions) {
                Require(part.Graph.Value && part.ExecutionSet != 0, "retired mirror lost compiled identity");
                retired += part.RetiredInPublication; shared += !part.RetiredInPublication;
                Require(std::find(plan.ExpectedCompiledPartitions.begin(), plan.ExpectedCompiledPartitions.end(), part.Partition)
                    != plan.ExpectedCompiledPartitions.end(), "captured partition is not in original plan");
            }
            Require(retired == 1 && shared == 1, "retirement did not distinguish replaced and retained partitions");
        }
        Require(found && !retainedDiagnostics.Plans.empty(), "retired pointer-free diagnostic mirror missing");
        checkSourceDiagnostics(snapshot, true);
        checkSourceDiagnostics(runtime.Scheduling.DiagnosticSnapshot(false), false);
    }

    auto worldA4 = makeUnit(1, 4, worldARuns);
    auto fourth = runtime.Scheduling.SubmitPlan(
        makePlan(4, {worldA4, worldB1}));
    Require(static_cast<bool>(fourth),
            "Scheduler rejected recovery after a failed candidate.");
    const auto fourthReady = waitForTerminalBuild(
        runtime.Scheduling, fourth.Value());
    Require(fourthReady.State == ExecutionBuildState::Ready &&
                fourthReady.CompiledPartitions == 1 &&
                fourthReady.ReusedPartitions == 1,
            "Recovery did not retain the unchanged published partition.");
    auto fourthPublication = std::make_shared<PublicationProbe>();
    Require(static_cast<bool>(runtime.Scheduling.QueuePublication(
                fourth.Value(), hooks(fourthPublication))),
            "Could not queue the recovery plan.");
    auto fourthRun = runtime.Scheduling.Run(1);
    Require(fourthRun && fourthRun.Value().Executed == 2 &&
                worldARuns == 3 && worldBRuns == 3 &&
                fourthPublication->Commits == 1 &&
                runtime.Scheduling.QueryBuild(fourth.Value()).State ==
                    ExecutionBuildState::Published,
            "The recovery plan did not publish and execute.");

    auto fifth = runtime.Scheduling.SubmitPlan(makePlan(
        5,
        {makeUnit(1, 5, worldARuns), worldB1}));
    Require(fifth &&
                waitForTerminalBuild(runtime.Scheduling, fifth.Value()).State ==
                    ExecutionBuildState::Ready,
            "Scheduler did not prepare the handler-clear probe.");
    auto fifthPublication = std::make_shared<PublicationProbe>();
    Require(static_cast<bool>(runtime.Scheduling.QueuePublication(
                fifth.Value(), hooks(fifthPublication))),
            "Scheduler did not queue the handler-clear probe.");
    const auto wrongContext = runtime.Scheduling.ClearEpochBoundaryHandler(
        &worldARuns);
    Require(!wrongContext &&
                wrongContext.GetError().Code() ==
                    "scheduler.epoch_boundary_context_mismatch" &&
                runtime.Scheduling.QueryBuild(fifth.Value()).State ==
                    ExecutionBuildState::Queued,
            "A mismatched context cleared the Scheduler boundary registry.");
    std::string crossThreadClearError;
    std::jthread crossThreadClear([&] {
        const auto cleared =
            runtime.Scheduling.ClearEpochBoundaryHandler(&runtime);
        if (!cleared) crossThreadClearError = cleared.GetError().Code();
    });
    crossThreadClear.join();
    Require(crossThreadClearError == "scheduler.wrong_control_thread" &&
                runtime.Scheduling.QueryBuild(fifth.Value()).State ==
                    ExecutionBuildState::Queued,
            "A non-control thread changed the Scheduler boundary registry.");
    Require(runtime.Scheduling.ClearEpochBoundaryHandler(&runtime) &&
                runtime.Scheduling.QueryBuild(fifth.Value()).State ==
                    ExecutionBuildState::Cancelled &&
                fifthPublication->Cancels == 1 &&
                fifthPublication->Commits == 0,
            "Clearing the boundary handler did not atomically cancel its queued publication.");

    std::weak_ptr<void> shutdownInstance;
    auto sixth = runtime.Scheduling.SubmitPlan(makePlan(
        6,
        {makeUnit(
             1, 6, worldARuns, false, &shutdownInstance),
         worldB1}));
    Require(sixth &&
                waitForTerminalBuild(runtime.Scheduling, sixth.Value()).State ==
                    ExecutionBuildState::Ready,
            "Scheduler did not prepare the post-clear publication probe.");
    auto sixthPublication = std::make_shared<PublicationProbe>();
    const auto queueWithoutHandler = runtime.Scheduling.QueuePublication(
        sixth.Value(), hooks(sixthPublication));
    Require(!queueWithoutHandler &&
                queueWithoutHandler.GetError().Code() ==
                    "scheduler.boundary_swap_policy_missing",
            "Scheduler queued a publication after its boundary handler was cleared.");
    Require(runtime.Scheduling.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &runtime,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                }) &&
                runtime.Scheduling.QueuePublication(
                    sixth.Value(), hooks(sixthPublication)) &&
                runtime.Scheduling.Run(1) &&
                !shutdownInstance.expired(),
            "Scheduler did not publish after a controlled handler re-registration.");
    runtime.Worlds.UnbindSchedulerTopology(&runtime.Scheduling);
    Require(runtime.Scheduling.ClearEpochBoundaryHandler(&runtime) &&
                runtime.Scheduling.UnregisterRootSystemHost(
                runtime.Worlds.GetStaticSystemHost()) &&
                shutdownInstance.expired() &&
                runtime.Scheduling.Snapshot().Commands == 0 &&
                runtime.Scheduling.QueryBuild(sixth.Value()).Failure.has_value(),
            "unregistering the root retained an incremental execution plan or command instance.");

    const auto fillHistory = [&](Runtime& history,
                                 std::atomic<std::size_t>& runs,
                                 std::weak_ptr<void>* candidateInstance) {
        auto initialUnit = makeUnit(91, 1, runs);
        auto initialPlan = makePlan(1, {initialUnit});
        auto initial = history.Scheduling.SubmitPlan(initialPlan);
        initialUnit.reset();
        initialPlan.reset();
        Require(initial &&
                    waitForTerminalBuild(
                        history.Scheduling, initial.Value()).State ==
                        ExecutionBuildState::Ready &&
                    history.Scheduling.QueuePublication(initial.Value()) &&
                    history.Scheduling.Run(1),
                "Could not publish the history ownership baseline.");
        history.Scheduling.DrainRetiredPublications();

        std::vector<ExecutionBuildTicket> ready;
        ready.reserve(4);
        for (std::uint64_t generation = 2; generation <= 5; ++generation) {
            auto unit = makeUnit(
                91,
                generation,
                runs,
                false,
                generation == 2 ? candidateInstance : nullptr);
            auto plan = makePlan(generation, {unit});
            auto build = history.Scheduling.SubmitPlan(plan);
            unit.reset();
            plan.reset();
            Require(build &&
                        waitForTerminalBuild(
                            history.Scheduling, build.Value()).State ==
                            ExecutionBuildState::Ready,
                    "Could not fill Scheduler build history with live records.");
            ready.push_back(build.Value());
        }
        return ready;
    };

    static_cast<void>(::setenv(
        "TYE_TEST_SCHEDULER_BUILD_HISTORY_LIMIT", "4", 1));
    {
        Runtime history;
        std::atomic<std::size_t> runs{0};
        std::weak_ptr<void> rejectedCandidate;
        auto ready = fillHistory(history, runs, &rejectedCandidate);
        struct BlockingCancel final {
            std::mutex Mutex;
            std::condition_variable Changed;
            bool Entered = false;
            bool Release = false;
            std::atomic<std::size_t> Calls{0};
        };
        auto probe = std::make_shared<BlockingCancel>();
        auto reservation = history.Scheduling.ReservePublication(ready.front());
        Require(reservation && !history.Scheduling.CanQueuePublication(),
                "A Scheduler reservation did not own the publication slot.");
        auto competing = history.Scheduling.ReservePublication(ready.back());
        Require(!competing &&
                    competing.GetError().Code() ==
                        "scheduler.publication_closure_busy",
                "Scheduler admitted two publication reservations.");
        Require(history.Scheduling.QueuePublication(
                    std::move(reservation).Value(),
                    ExecutionPublicationHooks{
                        probe.get(),
                        [](void*) noexcept {},
                        [](void*) noexcept {},
                        [](void* context) noexcept {
                            auto& value = *static_cast<BlockingCancel*>(context);
                            value.Calls.fetch_add(1, std::memory_order_relaxed);
                            std::unique_lock lock(value.Mutex);
                            value.Entered = true;
                            value.Changed.notify_all();
                            value.Changed.wait(lock, [&] { return value.Release; });
                        },
                        probe,
                        [](void*) noexcept { return false; },
                    }) &&
                    history.Scheduling.Run(1),
                "Could not create a deferred cancelled publication.");

        auto deferredUnit = makeUnit(91, 6, runs);
        auto deferredPlan = makePlan(6, {deferredUnit});
        auto deferredSubmit = history.Scheduling.SubmitPlan(deferredPlan);
        deferredUnit.reset();
        deferredPlan.reset();
        Require(deferredSubmit &&
                    history.Scheduling.QueryBuild(ready.front()).State ==
                        ExecutionBuildState::Cancelled &&
                    !rejectedCandidate.expired(),
                "History trimming reclaimed DeferredCleanup before drain.");

        std::jthread drain([&] {
            history.Scheduling.DrainRetiredPublications();
        });
        {
            std::unique_lock lock(probe->Mutex);
            probe->Changed.wait(lock, [&] { return probe->Entered; });
        }
        auto claimedUnit = makeUnit(91, 7, runs);
        auto claimedPlan = makePlan(7, {claimedUnit});
        auto claimedSubmit = history.Scheduling.SubmitPlan(claimedPlan);
        claimedUnit.reset();
        claimedPlan.reset();
        Require(claimedSubmit &&
                    history.Scheduling.QueryBuild(ready.front()).State ==
                        ExecutionBuildState::Cancelled &&
                    !rejectedCandidate.expired(),
                "History trimming reclaimed CleanupClaimed during Cancel hook.");
        {
            std::lock_guard lock(probe->Mutex);
            probe->Release = true;
        }
        probe->Changed.notify_all();
        drain.join();
        Require(probe->Calls.load(std::memory_order_relaxed) == 1 &&
                    rejectedCandidate.expired(),
                "Deferred Cancel hook or candidate cleanup did not run exactly once.");
    }
    static_cast<void>(::unsetenv(
        "TYE_TEST_SCHEDULER_BUILD_HISTORY_LIMIT"));
}

void TestIndependentPublicationClosures(ExecutionMode mode = ExecutionMode::Parallel) {
    const SchedulerConfig publicationConfig{.Mode = mode};
    std::mutex orderMutex;
    std::vector<std::uint64_t> actualOrder;
    struct CounterCommand final {
        std::atomic<std::size_t>* Runs = nullptr;
        std::mutex* Mutex;
        std::vector<std::uint64_t>* Order;
        std::uint64_t Identity;
    };
    struct PublicationProbe final {
        bool Claim = true;
        std::atomic<std::size_t> Commits{0};
        std::atomic<std::size_t> Cancels{0};
        std::atomic<bool> WaitForConcurrentCancel{false};
        std::atomic<bool> ClaimEntered{false};
        std::atomic<bool> CancelReturned{false};
    };

    const auto makeUnit = [&](
                              std::uint64_t object,
                              std::uint64_t revision,
                              std::atomic<std::size_t>* runs,
                              const CommandAccessKey* accessKey = nullptr,
                              CommandAccessMode accessMode =
                                  CommandAccessMode::Read,
                              ScopedCheckPoint checkPoint = {},
                              bool defineCheckPoint = false,
                              RuntimePlanPublicationMetadata publication = {},
                              CommandAccessLayoutEvidence accessLayout = {}) {
        const auto host = 8100 + object;
        const LogicalCommandId logical{host, 1, 1};
        const ExecutionNodeId node{logical, 0};
        CommandPackage<SchedulerCommand> commands;
        commands.SourceHost = host;
        commands.SourceRevision = revision;
        SchedulerCommand command;
        command.Name = "Independent.Publication";
        command.Instance = std::make_shared<CounterCommand>(
            CounterCommand{runs, &orderMutex, &actualOrder, object * 100 + revision});
        command.Invoke = [](void* storage, CommandRunContext&) noexcept {
            auto& probe = *static_cast<CounterCommand*>(storage);
            {
                std::lock_guard lock(*probe.Mutex);
                probe.Order->push_back(probe.Identity);
            }
            if (probe.Runs != nullptr) {
                probe.Runs->fetch_add(1, std::memory_order_relaxed);
            }
            return CommandResult::Success();
        };
        commands.Nodes.push_back({node, std::move(command)});
        if (accessKey != nullptr) {
            commands.Accesses.push_back(CommandAccessBoundary{
                logical,
                *accessKey,
                accessMode,
                "independent-publication-resource",
                {{node}, {node}},
                host,
                accessLayout,
            });
        }
        if (checkPoint.IsValid()) {
            if (defineCheckPoint) {
                commands.CheckPoints.push_back(ScopedCheckPointDefinition{
                    checkPoint,
                    "independent-publication-check-point",
                    {},
                    {},
                });
            }
            commands.Placements.push_back(CommandCheckPointPlacement{
                {{node}, {node}},
                {checkPoint},
                {},
            });
        }
        const PlanUnitId id{
            MakeTypeId("test.scheduler.independent.unit"), 1, object};
        const PlanUnitRevision unitRevision{revision};
        const ExecutionPlanVersion version{revision, 1, 1};
        const auto inputFingerprint = MakePlanUnitFingerprint(
            id, unitRevision, version, commands, RuntimePlanValidationMode::Inherit, publication);
        auto unit = RuntimePlanUnit::Create(
            id,
            unitRevision,
            inputFingerprint,
            version,
            std::nullopt,
            std::move(commands),
            RuntimePlanValidationMode::Inherit,
            std::move(publication));
        Require(static_cast<bool>(unit),
                "Could not create an independent publication unit.");
        return unit.Value();
    };
    const auto makePlan = [](
                              std::uint64_t generation,
                              std::vector<std::shared_ptr<const RuntimePlanUnit>> units,
                              std::vector<RuntimePlanRelation> relations = {}) {
        RuntimePlanSnapshotBuilder builder;
        for (auto& unit : units) {
            Require(static_cast<bool>(builder.AddUnit(std::move(unit))),
                    "Could not add an independent publication unit.");
        }
        for (const auto relation : relations) {
            Require(static_cast<bool>(builder.AddRelation(relation)),
                    "Could not add an independent publication relation.");
        }
        auto plan = builder.Finish(
            generation, {generation, generation, generation});
        Require(static_cast<bool>(plan),
                "Could not finish an independent publication plan.");
        return plan.Value();
    };
    const auto waitReady = [](Scheduler& scheduler, ExecutionBuildTicket ticket) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto state = scheduler.QueryBuild(ticket);
            if (state.State != ExecutionBuildState::Pending) return state;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ExecutionBuildStatus{};
    };
    const auto hooks = [](const std::shared_ptr<PublicationProbe>& probe) {
        return ExecutionPublicationHooks{
            probe.get(),
            [](void* context) noexcept {
                static_cast<PublicationProbe*>(context)->Commits.fetch_add(
                    1, std::memory_order_relaxed);
            },
            [](void*) noexcept {},
            [](void* context) noexcept {
                static_cast<PublicationProbe*>(context)->Cancels.fetch_add(
                    1, std::memory_order_relaxed);
            },
            probe,
            [](void* context) noexcept {
                auto& value = *static_cast<PublicationProbe*>(context);
                if (value.WaitForConcurrentCancel.load(
                        std::memory_order_acquire)) {
                    value.ClaimEntered.store(true, std::memory_order_release);
                    while (!value.CancelReturned.load(
                        std::memory_order_acquire)) {
                        std::this_thread::yield();
                    }
                }
                return value.Claim;
            },
        };
    };

    std::atomic<std::size_t> unused{0};
    auto a1 = makeUnit(1, 1, &unused);
    auto b1 = makeUnit(2, 1, &unused);
    auto c1 = makeUnit(3, 1, &unused);
    auto a2 = makeUnit(1, 2, &unused);
    auto activePlan = makePlan(1, {a1, b1, c1});
    auto candidate = makePlan(2, {a2, b1, c1});
    auto activePartitions = RuntimePlanPartitioner::Build(*activePlan);
    auto candidatePartitions = RuntimePlanPartitioner::Build(*candidate);
    Require(activePartitions && candidatePartitions,
            "Could not partition the closure fixtures.");
    const auto activeDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            activePartitions.Value());
    const PublicationPlanView activeView{
        activePlan->Generation(),
        activePlan->Version(),
        activePlan->Units(),
        activePlan->Relations(),
        activeDescriptions,
    };
    auto closure = PublicationClosureBuilder::Build(
        activeView, *candidate, candidatePartitions.Value());
    auto reordered = makePlan(3, {c1, b1, a2});
    auto reorderedPartitions = RuntimePlanPartitioner::Build(*reordered);
    auto reorderedClosure = reorderedPartitions
                                ? PublicationClosureBuilder::Build(
                                      activeView,
                                      *reordered,
                                      reorderedPartitions.Value())
                                : Result<PublicationClosure>::Failure(
                                      "test.partition_failed",
                                      "Reordered partitioning failed.");
    Require(closure && reorderedClosure &&
                closure.Value().Id == reorderedClosure.Value().Id &&
                closure.Value().Units.size() == 1 &&
                closure.Value().Contains(a1->Id()),
            "PublicationClosure identity depended on candidate input order.");

    const RuntimePlanRelation relation{
        a1->Id(), b1->Id(), RuntimePlanRelationKind::PartitionCoupling};
    auto coupledCandidate = makePlan(4, {a2, b1, c1}, {relation});
    auto coupledPartitions = RuntimePlanPartitioner::Build(*coupledCandidate);
    auto coupledClosure = coupledPartitions
                              ? PublicationClosureBuilder::Build(
                                    activeView,
                                    *coupledCandidate,
                                    coupledPartitions.Value())
                              : Result<PublicationClosure>::Failure(
                                    "test.partition_failed",
                                    "Coupled partitioning failed.");
    Require(coupledClosure && coupledClosure.Value().Units.size() == 2 &&
                coupledClosure.Value().Contains(a1->Id()) &&
                coupledClosure.Value().Contains(b1->Id()),
            "A new cross-unit relation did not expand the publication closure.");

    auto activeCoupled = makePlan(5, {a1, b1, c1}, {relation});
    auto activeCoupledPartitions = RuntimePlanPartitioner::Build(*activeCoupled);
    auto splitCandidate = makePlan(6, {a2, b1, c1});
    auto splitPartitions = RuntimePlanPartitioner::Build(*splitCandidate);
    Require(activeCoupledPartitions && splitPartitions,
            "Could not partition the deleted-edge closure fixtures.");
    const auto coupledActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            activeCoupledPartitions.Value());
    auto splitClosure = PublicationClosureBuilder::Build(
        PublicationPlanView{
            activeCoupled->Generation(),
            activeCoupled->Version(),
            activeCoupled->Units(),
            activeCoupled->Relations(),
            coupledActiveDescriptions,
        },
        *splitCandidate,
        splitPartitions.Value());
    Require(splitClosure && splitClosure.Value().Units.size() == 2,
            "A deleted cross-unit relation escaped the active/candidate union closure.");

    auto explicitCoupling = PublicationClosureBuilder::Build(
        activeView,
        *candidate,
        candidatePartitions.Value(),
        std::array<PublicationCoupling, 1>{PublicationCoupling{
            a1->Id(), c1->Id()}});
    auto noChangePartitions = RuntimePlanPartitioner::Build(*activePlan);
    auto noChangeClosure = noChangePartitions
                               ? PublicationClosureBuilder::Build(
                                     activeView,
                                     *activePlan,
                                     noChangePartitions.Value())
                               : Result<PublicationClosure>::Failure(
                                     "test.partition_failed",
                                     "No-change partitioning failed.");
    Require(explicitCoupling && explicitCoupling.Value().Units.size() == 2 &&
                explicitCoupling.Value().Contains(c1->Id()) &&
                noChangeClosure && noChangeClosure.Value().GlobalFallback,
            "Explicit coupling or control-only global fallback was not preserved.");

    const CommandAccessKey sharedResource{
        MakeTypeId("test.scheduler.publication.resource"), 1, 1, 0};
    auto resourceA1 = makeUnit(
        21, 1, &unused, &sharedResource, CommandAccessMode::Read);
    auto resourceB1 = makeUnit(
        22, 1, &unused, &sharedResource, CommandAccessMode::Write);
    auto resourceA2 = makeUnit(
        21, 2, &unused, &sharedResource, CommandAccessMode::Read);
    auto resourceActive = makePlan(7, {resourceA1, resourceB1});
    auto resourceCandidate = makePlan(8, {resourceA2, resourceB1});
    auto resourceActivePartitions =
        RuntimePlanPartitioner::Build(*resourceActive);
    auto resourceCandidatePartitions =
        RuntimePlanPartitioner::Build(*resourceCandidate);
    Require(resourceActivePartitions && resourceCandidatePartitions,
            "Could not partition the shared-resource closure fixture.");
    const auto resourceActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            resourceActivePartitions.Value());
    auto resourceClosure = PublicationClosureBuilder::Build(
        PublicationPlanView{
            resourceActive->Generation(),
            resourceActive->Version(),
            resourceActive->Units(),
            resourceActive->Relations(),
            resourceActiveDescriptions,
        },
        *resourceCandidate,
        resourceCandidatePartitions.Value());
    Require(resourceClosure && resourceClosure.Value().Units.size() == 2,
            "A shared write resource did not expand the publication closure.");

    constexpr ScopedCheckPoint sharedCheckPoint{
        9901, MakeTypeId("test.scheduler.publication.check_point")};
    auto pointA1 = makeUnit(
        31, 1, &unused, nullptr, CommandAccessMode::Read, sharedCheckPoint);
    auto pointB1 = makeUnit(
        32, 1, &unused, nullptr, CommandAccessMode::Read, sharedCheckPoint);
    auto pointA2 = makeUnit(
        31, 2, &unused, nullptr, CommandAccessMode::Read, sharedCheckPoint);
    auto pointActive = makePlan(9, {pointA1, pointB1});
    auto pointCandidate = makePlan(10, {pointA2, pointB1});
    auto pointActivePartitions = RuntimePlanPartitioner::Build(*pointActive);
    auto pointCandidatePartitions = RuntimePlanPartitioner::Build(
        *pointCandidate);
    Require(pointActivePartitions && pointCandidatePartitions,
            "Could not partition the shared-checkpoint closure fixture.");
    const auto pointActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            pointActivePartitions.Value());
    auto pointClosure = PublicationClosureBuilder::Build(
        PublicationPlanView{
            pointActive->Generation(),
            pointActive->Version(),
            pointActive->Units(),
            pointActive->Relations(),
            pointActiveDescriptions,
        },
        *pointCandidate,
        pointCandidatePartitions.Value());
    Require(pointClosure && pointClosure.Value().Units.size() == 2,
            "A shared CheckPoint did not expand the publication closure.");

    const ModuleHandle generationModule{77, 3};
    const ModuleGenerationOwner generationOne{generationModule, 1};
    const ModuleGenerationOwner generationTwo{generationModule, 2};
    const auto generationMetadata = [](
                                        ModuleGenerationOwner owner,
                                        ModuleGenerationPolicy policy,
                                        bool sharedStatic = false) {
        RuntimePlanPublicationMetadata metadata;
        metadata.Scope = sharedStatic
                             ? RuntimePlanUnitScopeKind::Static
                             : RuntimePlanUnitScopeKind::World;
        metadata.ModulePins.push_back(RuntimePlanModulePin{
            owner, policy, sharedStatic});
        return metadata;
    };
    auto singleA1 = makeUnit(
        61,
        1,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationOne,
            ModuleGenerationPolicy::SingleGenerationOnly));
    auto singleB1 = makeUnit(
        62,
        1,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationOne,
            ModuleGenerationPolicy::SingleGenerationOnly));
    auto singleA2 = makeUnit(
        61,
        2,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationTwo,
            ModuleGenerationPolicy::SingleGenerationOnly));
    auto singleB2 = makeUnit(
        62,
        2,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationTwo,
            ModuleGenerationPolicy::SingleGenerationOnly));
    auto singleActive = makePlan(40, {singleA1, singleB1});
    auto singleCandidate = makePlan(41, {singleA2, singleB2});
    auto singlePartitions = RuntimePlanPartitioner::Build(*singleCandidate);
    auto singleActivePartitions = RuntimePlanPartitioner::Build(*singleActive);
    Require(singlePartitions && singleActivePartitions,
            "Could not partition single-generation closure fixtures.");
    const auto singleActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            singleActivePartitions.Value());
    const PublicationPlanView singleActiveView{
        singleActive->Generation(),
        singleActive->Version(),
        singleActive->Units(),
        singleActive->Relations(),
        singleActiveDescriptions,
    };
    auto singleClosure = PublicationClosureBuilder::Build(
        singleActiveView, *singleCandidate, singlePartitions.Value());
    auto singleReordered = makePlan(42, {singleB2, singleA2});
    auto singleReorderedPartitions =
        RuntimePlanPartitioner::Build(*singleReordered);
    auto singleReorderedClosure = singleReorderedPartitions
                                      ? PublicationClosureBuilder::Build(
                                            singleActiveView,
                                            *singleReordered,
                                            singleReorderedPartitions.Value())
                                      : Result<PublicationClosure>::Failure(
                                            "test.partition_failed",
                                            "Reordered generation partitioning failed.");
    Require(singleClosure && singleReorderedClosure &&
                singleClosure.Value().Units.size() == 2 &&
                singleClosure.Value().Id == singleReorderedClosure.Value().Id,
            "Single-generation consumers did not form a deterministic shared closure.");

    auto invalidSingleCandidate = makePlan(43, {singleA2, singleB1});
    auto invalidSinglePartitions =
        RuntimePlanPartitioner::Build(*invalidSingleCandidate);
    auto invalidSingleClosure = invalidSinglePartitions
                                    ? PublicationClosureBuilder::Build(
                                          singleActiveView,
                                          *invalidSingleCandidate,
                                          invalidSinglePartitions.Value())
                                    : Result<PublicationClosure>::Failure(
                                          "test.partition_failed",
                                          "Mixed generation partitioning failed.");
    Require(!invalidSingleClosure &&
                invalidSingleClosure.GetError().Code() ==
                    "scheduler.publication_generation_policy_conflict",
            "A mixed single-generation candidate was not rejected fail-closed.");

    auto multiA1 = makeUnit(
        71,
        1,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationOne,
            ModuleGenerationPolicy::MultiGeneration));
    auto multiB1 = makeUnit(
        72,
        1,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationOne,
            ModuleGenerationPolicy::MultiGeneration));
    auto multiA2 = makeUnit(
        71,
        2,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationTwo,
            ModuleGenerationPolicy::MultiGeneration));
    auto multiActive = makePlan(44, {multiA1, multiB1});
    auto multiCandidate = makePlan(45, {multiA2, multiB1});
    auto multiActivePartitions = RuntimePlanPartitioner::Build(*multiActive);
    auto multiCandidatePartitions = RuntimePlanPartitioner::Build(*multiCandidate);
    Require(multiActivePartitions && multiCandidatePartitions,
            "Could not partition multi-generation closure fixtures.");
    const auto multiActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            multiActivePartitions.Value());
    auto multiClosure = PublicationClosureBuilder::Build(
        PublicationPlanView{
            multiActive->Generation(),
            multiActive->Version(),
            multiActive->Units(),
            multiActive->Relations(),
            multiActiveDescriptions,
        },
        *multiCandidate,
        multiCandidatePartitions.Value());
    Require(multiClosure && multiClosure.Value().Units.size() == 1 &&
                multiClosure.Value().Contains(multiA1->Id()),
            "An isolated multi-generation update was unnecessarily coupled.");

    auto staticA2 = makeUnit(
        71,
        2,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        {},
        false,
        generationMetadata(
            generationTwo,
            ModuleGenerationPolicy::MultiGeneration,
            true));
    auto staticCandidate = makePlan(46, {staticA2, multiB1});
    auto staticCandidatePartitions =
        RuntimePlanPartitioner::Build(*staticCandidate);
    auto staticClosure = staticCandidatePartitions
                             ? PublicationClosureBuilder::Build(
                                   PublicationPlanView{
                                       multiActive->Generation(),
                                       multiActive->Version(),
                                       multiActive->Units(),
                                       multiActive->Relations(),
                                       multiActiveDescriptions,
                                   },
                                   *staticCandidate,
                                   staticCandidatePartitions.Value())
                             : Result<PublicationClosure>::Failure(
                                   "test.partition_failed",
                                   "Shared static partitioning failed.");
    Require(staticClosure && staticClosure.Value().Units.size() == 2,
            "Shared Static state did not expand a multi-generation closure.");

    auto sharedLayoutRevision =
        std::make_shared<std::atomic<std::uint64_t>>(7);
    const CommandAccessKey sharedLayoutResource{
        ResourceCommandAccessDomain,
        1,
        1,
        MakeTypeId("test.scheduler.publication.resource_layout")};
    const CommandAccessLayoutEvidence sharedLayoutEvidence{
        7,
        sharedLayoutRevision.get(),
        [](const void* context,
           CommandAccessKey,
           std::uint64_t revision) noexcept {
            return static_cast<const std::atomic<std::uint64_t>*>(context)
                       ->load(std::memory_order_acquire) == revision;
        },
        [](const void* context,
           CommandAccessKey,
           std::uint64_t revision) noexcept {
            return static_cast<const std::atomic<std::uint64_t>*>(context)
                       ->load(std::memory_order_acquire) == revision;
        },
        [](const void*) noexcept {},
        sharedLayoutRevision};
    auto readLayoutA1 = makeUnit(
        81, 1, &unused, &sharedLayoutResource, CommandAccessMode::Read,
        {}, false, {}, sharedLayoutEvidence);
    auto readLayoutB1 = makeUnit(
        82, 1, &unused, &sharedLayoutResource, CommandAccessMode::Read,
        {}, false, {}, sharedLayoutEvidence);
    auto readLayoutA2 = makeUnit(
        81, 2, &unused, &sharedLayoutResource, CommandAccessMode::Read,
        {}, false, {}, sharedLayoutEvidence);
    auto readLayoutActive = makePlan(47, {readLayoutA1, readLayoutB1});
    auto readLayoutCandidate = makePlan(48, {readLayoutA2, readLayoutB1});
    auto readLayoutActivePartitions =
        RuntimePlanPartitioner::Build(*readLayoutActive);
    auto readLayoutCandidatePartitions =
        RuntimePlanPartitioner::Build(*readLayoutCandidate);
    Require(readLayoutActivePartitions && readLayoutCandidatePartitions,
            "Could not partition shared resource-layout fixtures.");
    const auto readLayoutActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            readLayoutActivePartitions.Value());
    auto readLayoutClosure = PublicationClosureBuilder::Build(
        PublicationPlanView{
            readLayoutActive->Generation(),
            readLayoutActive->Version(),
            readLayoutActive->Units(),
            readLayoutActive->Relations(),
            readLayoutActiveDescriptions,
        },
        *readLayoutCandidate,
        readLayoutCandidatePartitions.Value());
    Require(readLayoutClosure && readLayoutClosure.Value().Units.size() == 2,
            "A shared read-only resource layout did not expand the closure.");

    auto layoutEvents = std::make_unique<EventLog>();
    Executor layoutExecutor;
    Scheduler layoutScheduler(layoutExecutor, *layoutEvents, publicationConfig);
    int layoutBoundary = 0;
    Require(
        static_cast<bool>(layoutScheduler.SetEpochBoundaryHandler(
            SchedulerEpochBoundaryHandler{
                &layoutBoundary,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            })),
        "Could not install the Resource layout publication boundary.");
    auto layoutBaseUnit = makeUnit(
        83, 1, &unused, &sharedLayoutResource, CommandAccessMode::Read,
        {}, false, {}, sharedLayoutEvidence);
    auto layoutBasePlan = makePlan(51, {layoutBaseUnit});
    auto layoutBaseTicket = layoutScheduler.SubmitPlan(layoutBasePlan);
    Require(
        layoutBaseTicket &&
            waitReady(layoutScheduler, layoutBaseTicket.Value()).State ==
                ExecutionBuildState::Ready &&
            layoutScheduler.QueuePublication(layoutBaseTicket.Value()) &&
            layoutScheduler.Run(1),
        "Could not publish the Resource layout validation baseline.");
    const auto layoutBaseGraph = layoutScheduler.Snapshot().GraphGeneration;
    auto layoutUpdateUnit = makeUnit(
        83, 2, &unused, &sharedLayoutResource, CommandAccessMode::Read,
        {}, false, {}, sharedLayoutEvidence);
    auto layoutUpdatePlan = makePlan(52, {layoutUpdateUnit});
    auto layoutUpdateTicket = layoutScheduler.SubmitPlan(layoutUpdatePlan);
    Require(
        layoutUpdateTicket &&
            waitReady(layoutScheduler, layoutUpdateTicket.Value()).State ==
                ExecutionBuildState::Ready,
        "Could not compile the Resource layout stale candidate.");
    auto layoutReservation =
        layoutScheduler.ReservePublication(layoutUpdateTicket.Value());
    Require(static_cast<bool>(layoutReservation),
            "Could not reserve the Resource layout stale candidate.");
    sharedLayoutRevision->store(8, std::memory_order_release);
    const auto staleLayoutPublication = layoutScheduler.QueuePublication(
        std::move(layoutReservation).Value());
    const auto staleLayoutStatus =
        layoutScheduler.QueryBuild(layoutUpdateTicket.Value());
    Require(
        !staleLayoutPublication &&
            staleLayoutPublication.GetError().Code() ==
                "scheduler.resource_layout_stale" &&
            staleLayoutStatus.State == ExecutionBuildState::Superseded &&
            staleLayoutStatus.Failure.has_value() &&
            staleLayoutStatus.Failure->Code() ==
                "scheduler.resource_layout_stale" &&
            layoutScheduler.Snapshot().GraphGeneration == layoutBaseGraph,
        "A changed Resource layout reached publication or displaced the active graph.");
    sharedLayoutRevision->store(7, std::memory_order_release);

    const auto capabilityMetadata = [&](ModuleGenerationOwner owner) {
        auto metadata = generationMetadata(
            owner, ModuleGenerationPolicy::MultiGeneration);
        metadata.Capabilities.push_back(RuntimePlanCapabilityBinding{
            MakeTypeId("test.scheduler.publication.capability"),
            generationOne,
            9,
            LogicalCommandId{91, 1, 1}});
        return metadata;
    };
    auto capabilityA1 = makeUnit(
        91, 1, &unused, nullptr, CommandAccessMode::Read, {}, false,
        capabilityMetadata(generationOne));
    auto capabilityB1 = makeUnit(
        92, 1, &unused, nullptr, CommandAccessMode::Read, {}, false,
        capabilityMetadata(ModuleGenerationOwner{ModuleHandle{78, 3}, 1}));
    auto capabilityA2 = makeUnit(
        91, 2, &unused, nullptr, CommandAccessMode::Read, {}, false,
        capabilityMetadata(generationTwo));
    auto capabilityActive = makePlan(49, {capabilityA1, capabilityB1});
    auto capabilityCandidate = makePlan(50, {capabilityA2, capabilityB1});
    auto capabilityActivePartitions =
        RuntimePlanPartitioner::Build(*capabilityActive);
    auto capabilityCandidatePartitions =
        RuntimePlanPartitioner::Build(*capabilityCandidate);
    Require(capabilityActivePartitions && capabilityCandidatePartitions,
            "Could not partition Capability closure fixtures.");
    const auto capabilityActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            capabilityActivePartitions.Value());
    auto capabilityClosure = PublicationClosureBuilder::Build(
        PublicationPlanView{
            capabilityActive->Generation(),
            capabilityActive->Version(),
            capabilityActive->Units(),
            capabilityActive->Relations(),
            capabilityActiveDescriptions,
        },
        *capabilityCandidate,
        capabilityCandidatePartitions.Value());
    Require(capabilityClosure && capabilityClosure.Value().Units.size() == 2,
            "A shared Capability did not expand the publication closure.");

    auto incompleteMetadata = generationMetadata(
        generationTwo, ModuleGenerationPolicy::MultiGeneration);
    incompleteMetadata.ProofComplete = false;
    auto incompleteA2 = makeUnit(
        101, 2, &unused, nullptr, CommandAccessMode::Read, {}, false,
        incompleteMetadata);
    auto incompleteA1 = makeUnit(101, 1, &unused);
    auto incompleteB1 = makeUnit(102, 1, &unused);
    auto incompleteC1 = makeUnit(103, 1, &unused);
    auto incompleteActive = makePlan(
        51, {incompleteA1, incompleteB1, incompleteC1});
    auto incompleteCandidate = makePlan(
        52, {incompleteA2, incompleteB1, incompleteC1});
    auto incompleteActivePartitions =
        RuntimePlanPartitioner::Build(*incompleteActive);
    auto incompleteCandidatePartitions =
        RuntimePlanPartitioner::Build(*incompleteCandidate);
    Require(incompleteActivePartitions && incompleteCandidatePartitions,
            "Could not partition incomplete closure fixtures.");
    const auto incompleteActiveDescriptions =
        PublicationClosureBuilder::DescribePartitions(
            incompleteActivePartitions.Value());
    auto incompleteClosure = PublicationClosureBuilder::Build(
        PublicationPlanView{
            incompleteActive->Generation(),
            incompleteActive->Version(),
            incompleteActive->Units(),
            incompleteActive->Relations(),
            incompleteActiveDescriptions,
        },
        *incompleteCandidate,
        incompleteCandidatePartitions.Value());
    Require(incompleteClosure && incompleteClosure.Value().GlobalFallback &&
                incompleteClosure.Value().Units.size() == 3,
            "Incomplete publication evidence did not fail closed to a global closure.");

    auto policyFingerprintMulti = makeUnit(
        111, 1, &unused, nullptr, CommandAccessMode::Read, {}, false,
        generationMetadata(
            generationOne, ModuleGenerationPolicy::MultiGeneration));
    auto policyFingerprintSingle = makeUnit(
        111, 1, &unused, nullptr, CommandAccessMode::Read, {}, false,
        generationMetadata(
            generationOne,
            ModuleGenerationPolicy::SingleGenerationOnly));
    Require(policyFingerprintMulti->Fingerprint() !=
                policyFingerprintSingle->Fingerprint(),
            "Generation policy did not contribute to the unit fingerprint.");

    const auto requireMergedCouplingRejected = [&]
        (std::uint64_t generation,
         const std::shared_ptr<const RuntimePlanUnit>& firstActive,
         const std::shared_ptr<const RuntimePlanUnit>& secondActive,
         const std::shared_ptr<const RuntimePlanUnit>& firstCandidate,
         const std::shared_ptr<const RuntimePlanUnit>& secondCandidate,
         const char* failure) {
        auto mergeEvents = std::make_unique<EventLog>();
        Executor mergeExecutor;
        Scheduler mergeScheduler(mergeExecutor, *mergeEvents, publicationConfig);
        int mergeBoundary = 0;
        Require(static_cast<bool>(mergeScheduler.SetEpochBoundaryHandler(
                    SchedulerEpochBoundaryHandler{
                        &mergeBoundary,
                        [](void*) noexcept {},
                        [](void*) noexcept {},
                        {},
                        [](void*) noexcept { return true; },
                    })),
                "Could not install the merged-publication boundary.");
        auto baseline = mergeScheduler.SubmitPlan(makePlan(
            generation, {firstActive, secondActive}));
        Require(baseline &&
                    waitReady(mergeScheduler, baseline.Value()).State ==
                        ExecutionBuildState::Ready &&
                    mergeScheduler.QueuePublication(baseline.Value()) &&
                    mergeScheduler.Run(1),
                "Could not publish the merged-publication baseline.");
        auto first = mergeScheduler.SubmitPlan(makePlan(
            generation + 1, {firstCandidate, secondActive}));
        auto second = mergeScheduler.SubmitPlan(makePlan(
            generation + 2, {firstActive, secondCandidate}));
        Require(first && second,
                "Could not submit the merged-publication candidates.");
        const auto firstReady = waitReady(mergeScheduler, first.Value());
        const auto secondReady = waitReady(mergeScheduler, second.Value());
        Require(firstReady.State == ExecutionBuildState::Ready,
                std::string(
                    "Could not compile the first merged-publication candidate: ") +
                    (firstReady.Failure ? std::string(firstReady.Failure->Code()) : "unknown"));
        Require(secondReady.State == ExecutionBuildState::Ready,
                std::string(
                    "Could not compile the second merged-publication candidate: ") +
                    (secondReady.Failure ? std::string(secondReady.Failure->Code()) : "unknown"));
        const auto firstQueued = mergeScheduler.QueuePublication(first.Value());
        Require(static_cast<bool>(firstQueued),
                std::string(
                    "Could not queue the first merged-publication candidate: ") +
                    std::string(firstQueued.GetError().Code()));
        auto rejected = mergeScheduler.ReservePublication(second.Value());
        Require(!rejected && rejected.GetError().Code() ==
                                 "scheduler.publication_closure_busy",
                failure);
        mergeScheduler.CancelBuild(first.Value());
        mergeScheduler.CancelBuild(second.Value());
    };

    auto mergeResourceA1 = makeUnit(41, 1, &unused);
    auto mergeResourceB1 = makeUnit(42, 1, &unused);
    auto mergeResourceA2 = makeUnit(
        41, 2, &unused, &sharedResource, CommandAccessMode::Write);
    auto mergeResourceB2 = makeUnit(
        42, 2, &unused, &sharedResource, CommandAccessMode::Read);
    requireMergedCouplingRejected(
        20,
        mergeResourceA1,
        mergeResourceB1,
        mergeResourceA2,
        mergeResourceB2,
        "Two candidates created an unproved shared-resource partition.");

    auto mergePointA1 = makeUnit(51, 1, &unused);
    auto mergePointB1 = makeUnit(52, 1, &unused);
    auto mergePointA2 = makeUnit(
        51,
        2,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        sharedCheckPoint,
        true);
    auto mergePointB2 = makeUnit(
        52,
        2,
        &unused,
        nullptr,
        CommandAccessMode::Read,
        sharedCheckPoint,
        true);
    requireMergedCouplingRejected(
        30,
        mergePointA1,
        mergePointB1,
        mergePointA2,
        mergePointB2,
        "Two candidates created an unproved shared-CheckPoint partition.");

    auto events = std::make_unique<EventLog>();
    Executor executor;
    Scheduler scheduler(executor, *events, publicationConfig);
    int boundary = 0;
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(SchedulerEpochBoundaryHandler{
                &boundary,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            })),
            "Could not install the independent publication boundary.");
    std::atomic<std::size_t> oldA{0};
    std::atomic<std::size_t> oldB{0};
    std::atomic<std::size_t> newA{0};
    std::atomic<std::size_t> newB{0};
    auto runtimeA1 = makeUnit(11, 1, &oldA);
    auto runtimeB1 = makeUnit(12, 1, &oldB);
    auto initial = scheduler.SubmitPlan(
        makePlan(10, {runtimeA1, runtimeB1}));
    Require(initial &&
                waitReady(scheduler, initial.Value()).State ==
                    ExecutionBuildState::Ready &&
                scheduler.QueuePublication(initial.Value()) &&
                scheduler.Run(1),
            "Could not publish the independent closure baseline.");

    auto runtimeA2 = makeUnit(11, 2, &newA);
    auto runtimeB2 = makeUnit(12, 2, &newB);
    auto updateA = scheduler.SubmitPlan(
        makePlan(11, {runtimeA2, runtimeB1}));
    auto updateB = scheduler.SubmitPlan(
        makePlan(12, {runtimeA1, runtimeB2}));
    Require(updateA && updateB &&
                waitReady(scheduler, updateA.Value()).State ==
                    ExecutionBuildState::Ready &&
                waitReady(scheduler, updateB.Value()).State ==
                    ExecutionBuildState::Ready,
            "Could not prepare two independent publication closures.");
    auto rejected = std::make_shared<PublicationProbe>();
    rejected->Claim = false;
    auto accepted = std::make_shared<PublicationProbe>();
    Require(scheduler.QueuePublication(updateA.Value(), hooks(rejected)) &&
                scheduler.QueuePublication(updateB.Value(), hooks(accepted)) &&
                scheduler.Run(1),
            "Could not process two independent closures in one boundary.");
    Require(scheduler.QueryBuild(updateA.Value()).State ==
                    ExecutionBuildState::Cancelled &&
                scheduler.QueryBuild(updateB.Value()).State ==
                    ExecutionBuildState::Published &&
                scheduler.Run(1) &&
                oldA == 3 && oldB == 2 && newA == 0 && newB == 1 &&
                rejected->Commits == 0 && rejected->Cancels == 1 &&
                accepted->Commits == 1 && accepted->Cancels == 0,
            "A rejected closure blocked or corrupted an independent publication.");
    if (mode == ExecutionMode::StrictStable) {
        Require(actualOrder.size() >= 2 && actualOrder[actualOrder.size()-2] == 1101 && actualOrder.back() == 1202,
                "strict final publication order did not select rejected old A and successful new B");
    }

    auto runtimeA3 = makeUnit(11, 3, &newA);
    std::atomic<std::size_t> newestB{0};
    auto runtimeB3 = makeUnit(12, 3, &newestB);
    auto preparingA = scheduler.SubmitPlan(
        makePlan(13, {runtimeA3, runtimeB2}));
    auto queuedB = scheduler.SubmitPlan(
        makePlan(14, {runtimeA1, runtimeB3}));
    Require(preparingA && queuedB &&
                waitReady(scheduler, preparingA.Value()).State ==
                    ExecutionBuildState::Ready &&
                waitReady(scheduler, queuedB.Value()).State ==
                    ExecutionBuildState::Ready,
            "Could not prepare the independent Preparing/Queued fixtures.");
    auto reservedA = scheduler.ReservePublication(preparingA.Value());
    Require(reservedA && scheduler.QueuePublication(queuedB.Value()),
            "Could not reserve A and queue independent closure B.");
    IndependentPublicationInterleave interleave;
    ActiveIndependentPublicationInterleave = &interleave;
    scheduler_test::SetPublicationPreparingHook(
        &PauseIndependentPublicationPreparation);
    std::atomic<bool> queueACompleted{false};
    std::jthread queueAWorker(
        [&, reservation = std::move(reservedA).Value()]() mutable {
            queueACompleted.store(
                static_cast<bool>(scheduler.QueuePublication(
                    std::move(reservation))),
                std::memory_order_release);
        });
    const auto preparingDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!interleave.Preparing.load(std::memory_order_acquire)) {
        Require(std::chrono::steady_clock::now() < preparingDeadline,
                "Publication A did not enter its Preparing barrier.");
        std::this_thread::yield();
    }
    const auto oldABefore = oldA.load(std::memory_order_relaxed);
    const auto oldBBefore = newB.load(std::memory_order_relaxed);
    Require(scheduler.Run(1) &&
                scheduler.QueryBuild(queuedB.Value()).State ==
                    ExecutionBuildState::Published &&
                scheduler.QueryBuild(preparingA.Value()).State ==
                    ExecutionBuildState::Ready &&
                oldA == oldABefore + 1 && newB == oldBBefore + 1,
            "A Preparing closure blocked or corrupted an independent queued closure.");
    interleave.Release.store(true, std::memory_order_release);
    queueAWorker.join();
    scheduler_test::SetPublicationPreparingHook(nullptr);
    ActiveIndependentPublicationInterleave = nullptr;
    Require(queueACompleted.load(std::memory_order_acquire) &&
                scheduler.QueryBuild(preparingA.Value()).State ==
                    ExecutionBuildState::Queued &&
                scheduler.Run(2) && newA == 1 && newestB == 2,
            "The deferred Preparing closure did not publish without reverting B.");

    std::atomic<std::size_t> newestA{0};
    auto runtimeA4 = makeUnit(11, 4, &newestA);
    auto claimWinner = scheduler.SubmitPlan(
        makePlan(15, {runtimeA4, runtimeB3}));
    Require(claimWinner &&
                waitReady(scheduler, claimWinner.Value()).State ==
                    ExecutionBuildState::Ready,
            "Could not prepare the claim/cancel publication fixture.");
    auto claimProbe = std::make_shared<PublicationProbe>();
    claimProbe->WaitForConcurrentCancel.store(
        true, std::memory_order_release);
    Require(static_cast<bool>(scheduler.QueuePublication(
                claimWinner.Value(), hooks(claimProbe))),
            "Could not queue the claim/cancel publication fixture.");
    std::jthread cancellation([&] {
        while (!claimProbe->ClaimEntered.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        scheduler.CancelBuild(claimWinner.Value());
        claimProbe->CancelReturned.store(true, std::memory_order_release);
    });
    Require(static_cast<bool>(scheduler.Run(1)),
            "Scheduler failed during the claim/cancel interleave.");
    cancellation.join();
    Require(scheduler.QueryBuild(claimWinner.Value()).State ==
                    ExecutionBuildState::Published &&
                claimProbe->Commits == 1 && claimProbe->Cancels == 0 &&
                scheduler.Run(1) && newestA == 1,
            "Cancel overwrote a closure after its boundary claim won.");

    // A candidate compiled against an older active plan must become a
    // terminally observable stale build before it can reserve a slot.  This
    // interleave is intentionally performed after the candidate is ready so
    // it cannot be mistaken for a background build failure.
    {
        auto staleEvents = std::make_unique<EventLog>();
        Executor staleExecutor;
        Scheduler staleScheduler(staleExecutor, *staleEvents, publicationConfig);
        int staleBoundary = 0;
        Require(
            static_cast<bool>(staleScheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &staleBoundary,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                })),
            "Could not install the stale-baseline boundary.");
        std::atomic<std::size_t> staleRuns{0};
        auto staleBase = staleScheduler.SubmitPlan(
            makePlan(100, {makeUnit(71, 1, &staleRuns)}));
        Require(
            staleBase &&
                waitReady(staleScheduler, staleBase.Value()).State ==
                    ExecutionBuildState::Ready &&
                staleScheduler.QueuePublication(staleBase.Value()) &&
                staleScheduler.Run(1),
            "Could not publish the stale-baseline fixture.");

        auto waiting = staleScheduler.SubmitPlan(
            makePlan(101, {makeUnit(71, 2, &staleRuns)}));
        Require(
            waiting &&
                waitReady(staleScheduler, waiting.Value()).State ==
                    ExecutionBuildState::Ready,
            "Could not compile the stale-baseline candidate.");

        auto intervening = staleScheduler.SubmitPlan(
            makePlan(102, {makeUnit(71, 3, &staleRuns)}));
        Require(
            intervening &&
                waitReady(staleScheduler, intervening.Value()).State ==
                    ExecutionBuildState::Ready &&
                staleScheduler.QueuePublication(intervening.Value()) &&
                staleScheduler.Run(1),
            "Could not publish the intervening baseline update.");

        const auto staleReservation =
            staleScheduler.ReservePublication(waiting.Value());
        Require(
            !staleReservation &&
                staleReservation.GetError().Code() ==
                    "scheduler.publication_closure_stale" &&
                staleScheduler.QueryBuild(waiting.Value()).State ==
                    ExecutionBuildState::Superseded &&
                staleScheduler.QueryBuild(waiting.Value()).Failure.has_value() &&
                staleScheduler.QueryBuild(waiting.Value()).Failure->Code() ==
                    "scheduler.publication_closure_stale" &&
                staleScheduler.CanQueuePublication(),
                "A stale publication candidate remained reservable or lost its root cause.");
    }

    // A/B become coupled only after their candidates are merged (A writes a
    // resource that B reads), while C remains independent.  The batch proof
    // must publish a deterministic compatible subset instead of leaving all
    // three queued behind the ReservationBusy result.
    {
        auto subsetEvents = std::make_unique<EventLog>();
        Executor subsetExecutor;
        Scheduler subsetScheduler(subsetExecutor, *subsetEvents, publicationConfig);
        int subsetBoundary = 0;
        Require(
            static_cast<bool>(subsetScheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &subsetBoundary,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                })),
            "Could not install the compatible-subset boundary.");
        const CommandAccessKey subsetResource{
            MakeTypeId("test.scheduler.publication.subset.resource"),
            1,
            1,
            0};
        std::atomic<std::size_t> subsetRuns{0};
        auto baseA = makeUnit(101, 1, &subsetRuns);
        auto baseB = makeUnit(102, 1, &subsetRuns);
        auto baseC = makeUnit(103, 1, &subsetRuns);
        auto basePlan = makePlan(40, {baseA, baseB, baseC});
        auto baseTicket = subsetScheduler.SubmitPlan(basePlan);
        Require(
            baseTicket &&
                waitReady(subsetScheduler, baseTicket.Value()).State ==
                    ExecutionBuildState::Ready &&
                subsetScheduler.QueuePublication(baseTicket.Value()) &&
                subsetScheduler.Run(1),
            "Could not publish the compatible-subset baseline.");

        auto candidateA = makeUnit(
            101,
            2,
            &subsetRuns,
            &subsetResource,
            CommandAccessMode::Write);
        auto candidateB = makeUnit(
            102,
            2,
            &subsetRuns,
            &subsetResource,
            CommandAccessMode::Read);
        auto candidateC = makeUnit(103, 2, &subsetRuns);
        auto planA = makePlan(41, {candidateA, baseB, baseC});
        auto planB = makePlan(42, {baseA, candidateB, baseC});
        auto planC = makePlan(43, {baseA, baseB, candidateC});
        auto ticketA = subsetScheduler.SubmitPlan(planA);
        auto ticketB = subsetScheduler.SubmitPlan(planB);
        auto ticketC = subsetScheduler.SubmitPlan(planC);
        Require(
            ticketA && ticketB && ticketC &&
                waitReady(subsetScheduler, ticketA.Value()).State ==
                    ExecutionBuildState::Ready &&
                waitReady(subsetScheduler, ticketB.Value()).State ==
                    ExecutionBuildState::Ready &&
                waitReady(subsetScheduler, ticketC.Value()).State ==
                    ExecutionBuildState::Ready,
            "Could not compile the coupled A/B and independent C candidates.");
        auto probeA = std::make_shared<PublicationProbe>();
        auto probeC = std::make_shared<PublicationProbe>();
        Require(
            subsetScheduler.QueuePublication(ticketA.Value(), hooks(probeA)) &&
                subsetScheduler.QueuePublication(ticketC.Value(), hooks(probeC)),
            "Could not queue the coupled A and independent C candidates.");
        const auto coupledQueue =
            subsetScheduler.QueuePublication(ticketB.Value());
        Require(
            !coupledQueue &&
                coupledQueue.GetError().Code() ==
                    "scheduler.publication_closure_busy",
            "Scheduler did not retain a candidate whose merged closure was coupled.");

        Require(
            static_cast<bool>(subsetScheduler.Run(1)),
            "Scheduler failed while publishing the compatible A/C subset.");
        const auto firstA = subsetScheduler.QueryBuild(ticketA.Value());
        const auto firstB = subsetScheduler.QueryBuild(ticketB.Value());
        const auto firstC = subsetScheduler.QueryBuild(ticketC.Value());
        Require(
            firstA.State == ExecutionBuildState::Published &&
                firstB.State == ExecutionBuildState::Ready &&
                firstC.State == ExecutionBuildState::Published &&
                probeA->Commits == 1 &&
                probeC->Commits == 1,
            "A coupled candidate prevented the independent A/C subset from committing.");

        const auto deferredQueue =
            subsetScheduler.QueuePublication(ticketB.Value());
        Require(
            !deferredQueue &&
                deferredQueue.GetError().Code() ==
                    "scheduler.publication_closure_stale",
            "The deferred coupled candidate remained live without stale evidence after A published.");
        const auto deferred = subsetScheduler.QueryBuild(ticketB.Value());
        Require(
            deferred.State == ExecutionBuildState::Superseded &&
                deferred.Failure.has_value() &&
                deferred.Failure->Code() == "scheduler.publication_closure_stale",
            "The deferred coupled candidate lost its stale terminal evidence.");
    }

    {
        auto subsetEvents = std::make_unique<EventLog>();
        Executor subsetExecutor;
        Scheduler subsetScheduler(subsetExecutor, *subsetEvents, publicationConfig);
        int subsetBoundary = 0;
        Require(
            static_cast<bool>(subsetScheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &subsetBoundary,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                })),
            "Could not install the checkpoint-subset boundary.");
        constexpr ScopedCheckPoint subsetCheckPoint{
            9911, MakeTypeId("test.scheduler.publication.subset.checkpoint")};
        std::atomic<std::size_t> subsetRuns{0};
        auto baseA = makeUnit(111, 1, &subsetRuns);
        auto baseB = makeUnit(112, 1, &subsetRuns);
        auto baseC = makeUnit(113, 1, &subsetRuns);
        auto basePlan = makePlan(50, {baseA, baseB, baseC});
        auto baseTicket = subsetScheduler.SubmitPlan(basePlan);
        Require(
            baseTicket &&
                waitReady(subsetScheduler, baseTicket.Value()).State ==
                    ExecutionBuildState::Ready &&
                subsetScheduler.QueuePublication(baseTicket.Value()) &&
                subsetScheduler.Run(1),
            "Could not publish the checkpoint-subset baseline.");

        auto candidateA = makeUnit(
            111, 2, &subsetRuns, nullptr, CommandAccessMode::Read,
            subsetCheckPoint, true);
        auto candidateB = makeUnit(
            112, 2, &subsetRuns, nullptr, CommandAccessMode::Read,
            subsetCheckPoint, true);
        auto candidateC = makeUnit(113, 2, &subsetRuns);
        auto planA = makePlan(51, {candidateA, baseB, baseC});
        auto planB = makePlan(52, {baseA, candidateB, baseC});
        auto planC = makePlan(53, {baseA, baseB, candidateC});
        auto ticketA = subsetScheduler.SubmitPlan(planA);
        auto ticketB = subsetScheduler.SubmitPlan(planB);
        auto ticketC = subsetScheduler.SubmitPlan(planC);
        Require(
            ticketA && ticketB && ticketC &&
                waitReady(subsetScheduler, ticketA.Value()).State ==
                    ExecutionBuildState::Ready &&
                waitReady(subsetScheduler, ticketB.Value()).State ==
                    ExecutionBuildState::Ready &&
                waitReady(subsetScheduler, ticketC.Value()).State ==
                    ExecutionBuildState::Ready,
            "Could not compile the checkpoint-coupled candidates.");

        auto probeA = std::make_shared<PublicationProbe>();
        auto probeC = std::make_shared<PublicationProbe>();
        Require(
            subsetScheduler.QueuePublication(ticketA.Value(), hooks(probeA)) &&
                subsetScheduler.QueuePublication(ticketC.Value(), hooks(probeC)),
            "Could not queue the checkpoint-coupled and independent candidates.");
        const auto coupledQueue =
            subsetScheduler.QueuePublication(ticketB.Value());
        Require(
            !coupledQueue &&
                coupledQueue.GetError().Code() ==
                    "scheduler.publication_closure_busy",
            "Scheduler did not retain a checkpoint-coupled candidate.");
        Require(
            static_cast<bool>(subsetScheduler.Run(1)) &&
                subsetScheduler.QueryBuild(ticketA.Value()).State ==
                    ExecutionBuildState::Published &&
                subsetScheduler.QueryBuild(ticketC.Value()).State ==
                    ExecutionBuildState::Published &&
                subsetScheduler.QueryBuild(ticketB.Value()).State ==
                    ExecutionBuildState::Ready &&
                probeA->Commits == 1 && probeC->Commits == 1,
            "A checkpoint coupling prevented the independent publication subset.");
        const auto deferredQueue =
            subsetScheduler.QueuePublication(ticketB.Value());
        Require(
            !deferredQueue &&
                deferredQueue.GetError().Code() ==
                    "scheduler.publication_closure_stale" &&
                subsetScheduler.QueryBuild(ticketB.Value()).State ==
                    ExecutionBuildState::Superseded &&
                subsetScheduler.QueryBuild(ticketB.Value()).Failure.has_value() &&
                subsetScheduler.QueryBuild(ticketB.Value()).Failure->Code() ==
                    "scheduler.publication_closure_stale",
            "The checkpoint-coupled candidate lost stale terminal evidence.");
    }
}

void TestPublicationVisibilityHandshake() {
    struct VisibilityProbe final {
        Scheduler* Owner = nullptr;
        ExecutionBuildTicket Ticket;
        std::atomic<bool> BeforeCalled{false};
        std::atomic<bool> BeforeSawReady{false};
        std::atomic<bool> AfterCalled{false};
        std::atomic<bool> AfterSawQueued{false};
        std::atomic<std::size_t> Cancels{0};
    };

    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    Require(
        static_cast<bool>(scheduler.SetEpochBoundaryHandler(
            SchedulerEpochBoundaryHandler{
                &boundary,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            })),
        "Could not install the publication visibility boundary.");

    CommandPackage<SchedulerCommand> commands;
    commands.SourceHost = 9201;
    commands.SourceRevision = 1;
    const LogicalCommandId logical{9201, 1, 1};
    const ExecutionNodeId node{logical, 0};
    SchedulerCommand command;
    command.Name = "Publication.Visibility";
    command.Instance = std::make_shared<int>(0);
    command.Invoke = [](void*, CommandRunContext&) noexcept {
        return CommandResult::Success();
    };
    commands.Nodes.push_back({node, std::move(command)});
    const PlanUnitId unitId{
        MakeTypeId("test.scheduler.publication.visibility"), 1, 1};
    const ExecutionPlanVersion version{1, 1, 1};
    const auto inputFingerprint = MakePlanUnitFingerprint(unitId, PlanUnitRevision{1}, version, commands);
    auto unit = RuntimePlanUnit::Create(
        unitId,
        PlanUnitRevision{1},
        inputFingerprint,
        version,
        std::nullopt,
        std::move(commands));
    Require(static_cast<bool>(unit),
            "Could not create the publication visibility unit.");
    RuntimePlanSnapshotBuilder builder;
    Require(static_cast<bool>(builder.AddUnit(unit.Value())),
            "Could not add the publication visibility unit.");
    auto plan = builder.Finish(1, version);
    Require(static_cast<bool>(plan),
            "Could not finish the publication visibility plan.");
    auto ticket = scheduler.SubmitPlan(plan.Value());
    Require(static_cast<bool>(ticket),
            "Could not submit the publication visibility plan.");
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(3);
    while (scheduler.QueryBuild(ticket.Value()).State ==
               ExecutionBuildState::Pending &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(scheduler.QueryBuild(ticket.Value()).State ==
                ExecutionBuildState::Ready,
            "The publication visibility plan did not compile.");

    auto probe = std::make_shared<VisibilityProbe>();
    probe->Owner = &scheduler;
    probe->Ticket = ticket.Value();
    const auto queued = scheduler.QueuePublication(
        ticket.Value(),
        ExecutionPublicationHooks{
            probe.get(),
            [](void*) noexcept {},
            [](void*) noexcept {},
            [](void* context) noexcept {
                static_cast<VisibilityProbe*>(context)
                    ->Cancels.fetch_add(1, std::memory_order_relaxed);
            },
            probe,
            [](void*) noexcept { return true; },
            nullptr,
            [](void* context) noexcept {
                auto& value = *static_cast<VisibilityProbe*>(context);
                value.BeforeCalled.store(true, std::memory_order_release);
                value.BeforeSawReady.store(
                    value.Owner->QueryBuild(value.Ticket).State ==
                        ExecutionBuildState::Ready,
                    std::memory_order_release);
                return true;
            },
            [](void* context) noexcept {
                auto& value = *static_cast<VisibilityProbe*>(context);
                value.AfterSawQueued.store(
                    value.Owner->QueryBuild(value.Ticket).State ==
                        ExecutionBuildState::Queued,
                    std::memory_order_release);
                value.AfterCalled.store(true, std::memory_order_release);
            },
        });
    Require(static_cast<bool>(queued),
            "The publication visibility plan could not be queued.");
    Require(
        probe->BeforeCalled.load(std::memory_order_acquire) &&
            probe->BeforeSawReady.load(std::memory_order_acquire) &&
            probe->AfterCalled.load(std::memory_order_acquire) &&
            probe->AfterSawQueued.load(std::memory_order_acquire),
        "Publication visibility callbacks observed an out-of-order Scheduler state.");
    Require(static_cast<bool>(scheduler.Run(1)),
            "The publication visibility plan could not execute.");
    Require(scheduler.QueryBuild(ticket.Value()).State ==
                ExecutionBuildState::Published,
            "The publication visibility plan did not reach Published.");
}

void TestWorldCommittedEpochEventDrain() {
    EventLog events;
    WorldManager worlds(events);
    auto world = worlds.CreateWorld(
        "Deferred validation events", ValidationMode::Safe);
    Require(static_cast<bool>(world),
            "Could not create the deferred World event fixture.");
    auto debug = worlds.PrepareValidationMode(
        world.Value(), ValidationMode::Debug);
    Require(debug && worlds.BuildCandidatePlan(debug.Value()),
            "Could not build the Debug validation candidate.");
    worlds.Commit(debug.Value());
    auto safe = worlds.PrepareValidationMode(
        world.Value(), ValidationMode::Safe);
    Require(safe && worlds.BuildCandidatePlan(safe.Value()),
            "Could not build the Safe validation candidate.");
    worlds.Commit(safe.Value());
    Require(events.Count("world.validation_mode_changed") == 0,
            "Validation commit emitted EventLog entries inside EpochBoundary.");
    worlds.DrainCommittedEpochEvents();
    Require(events.Count("world.validation_mode_changed") == 2,
            "World event drain did not emit every committed validation change.");
}

void TestGraphRetainsCodeLifetime() {
    Runtime runtime;
    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    std::weak_ptr<const void> observedLifetime;
    auto destruction = std::make_shared<CodeLifetimeDestructionProbe>();
    auto packageDestruction = std::make_shared<CodeLifetimeDestructionProbe>();
    auto metadataDestruction = std::make_shared<CodeLifetimeDestructionProbe>();
    {
        auto lifetime = std::make_shared<int>(7);
        packageDestruction->Lifetime = lifetime;
        metadataDestruction->Lifetime = lifetime;
        CommandPackage<SchedulerCommand> package;
        package.CodeLifetimes.push_back(lifetime);
        SchedulerCommand command;
        command.Name = "Lifetime.PackageDestructionOrder";
        command.Instance =
            std::make_shared<CodeLifetimeOrderCommand>(packageDestruction);
        package.Nodes.push_back(CommandPackageNode<SchedulerCommand>{
            ExecutionNodeId{{1, 1, 1}, 0}, std::move(command)});
        auto metadataLifetime = std::shared_ptr<const void>(
            new int(8),
            [metadataDestruction](const void* value) noexcept {
                metadataDestruction->LifetimeAliveAtDestruction.store(
                    !metadataDestruction->Lifetime.expired(),
                    std::memory_order_release);
                metadataDestruction->Destructions.fetch_add(
                    1, std::memory_order_acq_rel);
                delete static_cast<const int*>(value);
            });
        CommandAccessBoundary access;
        access.Layout.Lifetime = std::move(metadataLifetime);
        package.Accesses.push_back(std::move(access));
        lifetime.reset();
    }
    Require(
        packageDestruction->Destructions.load(std::memory_order_acquire) == 1 &&
            packageDestruction->LifetimeAliveAtDestruction.load(
                std::memory_order_acquire),
        "A Runtime plan package released code lifetime before destroying its Command storage.");
    Require(
        metadataDestruction->Destructions.load(std::memory_order_acquire) == 1 &&
            metadataDestruction->LifetimeAliveAtDestruction.load(
                std::memory_order_acquire),
        "A Runtime plan package released code lifetime before destroying its access-proof storage.");
    {
        auto lifetime = std::make_shared<int>(42);
        observedLifetime = lifetime;
        destruction->Lifetime = lifetime;
        auto host = std::make_unique<CountingHost>(
            "Lifetime", ModuleHandle{});
        host->SetCodeLifetime(lifetime);
        auto update = host->BeginUpdate();
        Require(static_cast<bool>(update.Bind<CountingCommand>(
                    CommandSpec{.Name = "Lifetime.Command"},
                    &binds,
                    &runs)),
                "Could not bind the lifetime command.");
        Require(static_cast<bool>(update.Bind<CodeLifetimeOrderCommand>(
                    CommandSpec{.Name = "Lifetime.DestructionOrder"},
                    destruction)),
                "Could not bind the lifetime destruction-order command.");
        Require(static_cast<bool>(update.Commit()),
                "Could not publish the lifetime command.");
        Require(static_cast<bool>(host->Connect(
                    runtime.Worlds.GetStaticSystemHost())),
                "Lifetime Host did not connect.");
        Require(static_cast<bool>(runtime.Scheduling.Prepare()),
                "Could not compile the lifetime graph.");
        lifetime.reset();
        host->Disconnect();
        host.reset();
        Require(!observedLifetime.expired(),
                "The active graph released its module code lifetime too early.");
        Require(destruction->Destructions.load(std::memory_order_acquire) == 0,
                "The active graph released its Command instance too early.");
    }
    Require(static_cast<bool>(runtime.Scheduling.Prepare()),
            "Could not replace the retired lifetime graph.");
    Require(observedLifetime.expired(),
            "A retired graph retained its module code lifetime indefinitely.");
    Require(
        destruction->Destructions.load(std::memory_order_acquire) == 1 &&
            destruction->LifetimeAliveAtDestruction.load(
                std::memory_order_acquire),
        "The compiled graph released code lifetime before destroying its Command storage.");
}

void TestWorldPlanIncludesStaticCapabilityProviderScope() {
    Runtime runtime;
    int value = 91;
    TestCapabilityApi capability{sizeof(TestCapabilityApi), &value};
    auto providerModule = runtime.Modules.RegisterHostGeneration(
        "test.capability.static_scope.provider");
    auto consumerModule = runtime.Modules.RegisterHostGeneration(
        "test.capability.static_scope.consumer");
    Require(providerModule && consumerModule,
            "Could not register the Static Capability provider scope fixtures.");
    const ModuleGenerationOwner provider{providerModule.Value(), 1};
    const ModuleGenerationOwner consumer{consumerModule.Value(), 1};
    CapabilityGenerationResolverProbe capabilities(
        provider,
        ModuleGenerationOwner{providerModule.Value(), 2},
        capability,
        capability);

    ModuleDescriptorSnapshot providerDescriptor;
    providerDescriptor.Id = "test.capability.static_scope.provider";
    providerDescriptor.DisplayName = "Static Capability Provider";
    providerDescriptor.Version = "1.0.0";
    providerDescriptor.Kind = ModuleKind::Core;
    providerDescriptor.Capabilities.push_back(CapabilityDescriptorSnapshot{
        TestCapabilityApi::TyeCapabilityId,
        "Static Scope Capability",
        TestCapabilityApi::TyeCapabilityVersion,
        static_cast<std::uint32_t>(sizeof(TestCapabilityApi)),
        TestCapabilityApi::TyeCapabilityContractHash,
        &capability,
    });
    ModuleDescriptorSnapshot consumerDescriptor;
    consumerDescriptor.Id = "test.capability.static_scope.consumer";
    consumerDescriptor.DisplayName = "Static Capability Consumer";
    consumerDescriptor.Version = "1.0.0";
    consumerDescriptor.Kind = ModuleKind::Ordinary;

    auto world = runtime.Worlds.CreateWorld(
        "StaticCapabilityScope", ValidationMode::Debug, WorldModuleMode::Manual);
    Require(world && runtime.Worlds.InstallStaticModuleBinding(
                         provider, providerDescriptor) &&
                runtime.Worlds.InstallModuleBinding(
                    world.Value(), consumer, consumerDescriptor),
            "Could not install the Static provider and World Consumer bindings.");
    auto consumerHost = std::make_unique<WorldCommandSystemHost>(
        "StaticCapabilityScope.Consumer", consumer);
    Require(consumerHost->ProvideContext(capabilities.Context) &&
                consumerHost->Connect(
                    *runtime.Worlds.GetWorldSystemHost(world.Value())),
            "Could not connect the Static Capability Consumer Host.");
    int observed = 0;
    ModuleGenerationOwner boundOwner;
    std::uint64_t boundRevision = 0;
    auto update = consumerHost->BeginUpdate();
    auto command = update.Bind<CapabilityCommand>(
        {.Name = "StaticCapabilityScope.Read"},
        &observed,
        &boundOwner,
        &boundRevision);
    Require(command && update.Commit(),
            "Could not bind the Static Capability Consumer Command.");

    auto unit = runtime.Worlds.BuildWorldPlanUnit(world.Value());
    Require(unit && boundOwner == provider && boundRevision != 0,
            "The World plan omitted its process-wide Static Capability provider scope.");
    const auto hasStaticPin = std::any_of(
        unit.Value()->Publication().ModulePins.begin(),
        unit.Value()->Publication().ModulePins.end(),
        [&](const auto& pin) {
            return pin.Owner == provider && pin.SharedStatic;
        });
    const auto hasBinding = std::any_of(
        unit.Value()->Publication().Capabilities.begin(),
        unit.Value()->Publication().Capabilities.end(),
        [&](const auto& binding) {
            return binding.Command == command.Value().Id &&
                   binding.Provider == provider &&
                   binding.Revision == boundRevision;
        });
    Require(hasStaticPin && hasBinding,
            "The World plan did not freeze its Static provider pin and exact Capability binding metadata.");
}

void TestSystemHostTranslationCacheDoesNotOwnCommandStorage() {
    SchedulerSystemHost root("Cache.Root", ModuleHandle{});
    auto child = std::make_unique<SchedulerSystemHost>(
        "Cache.Child", ModuleHandle{});
    auto lifetime = std::make_shared<int>(42);
    std::weak_ptr<int> observedLifetime = lifetime;
    {
        auto update = child->BeginUpdate();
        Require(
            static_cast<bool>(update.Bind<CacheLifetimeCommand>(
                CommandSpec{.Name = "Cache.Lifetime"}, lifetime)),
            "Could not bind the translation-cache lifetime command.");
        Require(static_cast<bool>(update.Commit()),
                "Could not publish the translation-cache lifetime Command.");
    }
    Require(static_cast<bool>(child->Connect(root)),
            "Could not connect the translation-cache lifetime Host.");

    HostBuildContext context;
    auto package = root.BuildErased(context);
    Require(static_cast<bool>(package),
            "Could not build the translation-cache lifetime package.");
    HostBuildContext cachedContext;
    auto cachedPackage = root.BuildErased(cachedContext);
    Require(cachedPackage &&
                cachedPackage.Value().Storage == package.Value().Storage,
            "A live translated package did not keep its non-owning cache reusable.");
    lifetime.reset();
    child->Disconnect();
    child.reset();
    Require(!observedLifetime.expired(),
            "The returned package did not retain its Command storage.");

    package = decltype(package)::Failure("released", "released");
    cachedPackage = decltype(cachedPackage)::Failure("released", "released");
    Require(observedLifetime.expired(),
            "A SystemHost translation cache became an independent owner of retired Command storage.");
}

void TestCapabilitySlotsAndCommandCredential() {
    Runtime runtime;
    int firstValue = 17;
    int secondValue = 29;
    TestCapabilityApi first{sizeof(TestCapabilityApi), &firstValue};
    TestCapabilityApi second{sizeof(TestCapabilityApi), &secondValue};

    auto module = runtime.Modules.RegisterModule(
        "test.capability.provider");
    Require(static_cast<bool>(module),
            "Could not register the capability provider.");
    ModuleDescriptorSnapshot descriptor;
    descriptor.Id = "test.capability.provider";
    descriptor.DisplayName = "Capability Provider";
    descriptor.Version = "1.0.0";
    descriptor.Capabilities.push_back(CapabilityDescriptorSnapshot{
        TestCapabilityApi::TyeCapabilityId,
        "Test Capability",
        TestCapabilityApi::TyeCapabilityVersion,
        static_cast<std::uint32_t>(sizeof(TestCapabilityApi)),
        TestCapabilityApi::TyeCapabilityContractHash,
        &first,
    });
    Require(static_cast<bool>(runtime.Modules.InstallDescriptor(
                module.Value(), descriptor)),
            "Could not install the capability descriptor.");
    const auto initialCapabilityRevision =
        runtime.Modules.CapabilityRevision();
    auto retainedOld =
        runtime.Modules.AcquireCapability<TestCapabilityApi>();
    Require(retainedOld && retainedOld.Value()->Value == &firstValue,
            "Could not retain the initial capability generation.");

    int observed = 0;
    ModuleGenerationOwner boundOwner;
    std::uint64_t boundRevision = 0;
    auto update = runtime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(update.Bind<CapabilityCommand>(
                {.Name = "Capability.Read"},
                &observed,
                &boundOwner,
                &boundRevision) &&
                update.Commit(),
            "Could not bind the capability command.");
    auto firstRun = runtime.Scheduling.Run(1);
    Require(firstRun && observed == firstValue &&
                boundOwner == retainedOld.Value().Owner() &&
                boundRevision == retainedOld.Value().ContractRevision() &&
                boundRevision != 0,
            "The command did not freeze the initial capability owner and contract revision.");
    const auto graphBuilds = runtime.Scheduling.Snapshot().GraphBuilds;

    auto replacement = descriptor;
    replacement.Version = "1.1.0";
    replacement.Capabilities.front().Interface = &second;
    Require(static_cast<bool>(runtime.Modules.ReplaceDescriptorAtEpochBoundary(
                module.Value(), std::move(replacement), 2)),
            "Could not publish the compatible capability generation.");
    Require(
        runtime.Modules.CapabilityRevision() > initialCapabilityRevision &&
            retainedOld.Value()->Value == &firstValue,
        "Capability publication did not preserve the old lease or advance the immutable registry revision.");
    auto secondRun = runtime.Scheduling.Run(1);
    Require(secondRun && observed == firstValue,
            "An already-bound command silently switched to the preferred capability generation.");
    Require(runtime.Scheduling.Snapshot().GraphBuilds == graphBuilds,
            "A compatible capability swap rebuilt the execution graph.");

    int preferredObserved = 0;
    ModuleGenerationOwner preferredBoundOwner;
    std::uint64_t preferredBoundRevision = 0;
    auto preferredUpdate = runtime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(preferredUpdate.Bind<CapabilityCommand>(
                {.Name = "Capability.Read.Preferred"},
                &preferredObserved,
                &preferredBoundOwner,
                &preferredBoundRevision) &&
                preferredUpdate.Commit() &&
                runtime.Scheduling.Run(1) &&
                observed == firstValue && preferredObserved == secondValue &&
                preferredBoundOwner != boundOwner &&
                preferredBoundRevision == boundRevision,
            "Old and new Commands did not retain their independently bound capability generations.");

    auto mismatch = runtime.Modules.AcquireCapability<WrongCapabilityApi>();
    Require(!mismatch &&
                mismatch.GetError().Code() ==
                    "module.capability_contract_mismatch",
            "A mismatched capability contract was accepted.");
    {
        auto lease =
            runtime.Modules.AcquireCapability<TestCapabilityApi>();
        Require(lease && lease.Value()->Value == &secondValue &&
                    lease.Value().Owner() != boundOwner &&
                    lease.Value().ContractRevision() == boundRevision,
                "A direct capability acquire did not return the new preferred generation.");
        auto blocked = runtime.Modules.BeginUnload(module.Value());
        Require(!blocked &&
                    blocked.GetError().Code() == "module.check_point_busy",
                "An active capability lease did not block module unload.");
    }
}

void TestCrossModuleCapabilityProviderGeneration() {
    Runtime runtime;
    int firstValue = 41;
    int secondValue = 73;
    TestCapabilityApi first{sizeof(TestCapabilityApi), &firstValue};
    TestCapabilityApi second{sizeof(TestCapabilityApi), &secondValue};
    auto providerModule = runtime.Modules.RegisterHostGeneration(
        "test.capability.cross_module.provider");
    auto consumerModule = runtime.Modules.RegisterHostGeneration(
        "test.capability.cross_module.consumer");
    Require(providerModule && consumerModule,
            "Could not register independent Provider and Consumer modules.");
    const ModuleGenerationOwner providerOne{providerModule.Value(), 1};
    const ModuleGenerationOwner providerTwo{providerModule.Value(), 2};
    const ModuleGenerationOwner consumerOne{consumerModule.Value(), 1};
    CapabilityGenerationResolverProbe capabilities(
        providerOne, providerTwo, first, second);

    ModuleDescriptorSnapshot providerDescriptor;
    providerDescriptor.Id = "test.capability.cross_module.provider";
    providerDescriptor.DisplayName = "Cross-module Capability Provider";
    providerDescriptor.Version = "1.0.0";
    providerDescriptor.Kind = ModuleKind::Ordinary;
    providerDescriptor.GenerationPolicy =
        ModuleGenerationPolicy::MultiGeneration;
    providerDescriptor.Capabilities.push_back(CapabilityDescriptorSnapshot{
        TestCapabilityApi::TyeCapabilityId,
        "Cross-module Test Capability",
        TestCapabilityApi::TyeCapabilityVersion,
        static_cast<std::uint32_t>(sizeof(TestCapabilityApi)),
        TestCapabilityApi::TyeCapabilityContractHash,
        &first,
    });
    ModuleDescriptorSnapshot consumerDescriptor;
    consumerDescriptor.Id = "test.capability.cross_module.consumer";
    consumerDescriptor.DisplayName = "Cross-module Capability Consumer";
    consumerDescriptor.Version = "1.0.0";
    consumerDescriptor.Kind = ModuleKind::Ordinary;
    consumerDescriptor.GenerationPolicy =
        ModuleGenerationPolicy::MultiGeneration;

    auto worldA = runtime.Worlds.CreateWorld(
        "CrossModuleCapability.A",
        ValidationMode::Debug,
        WorldModuleMode::Manual);
    auto worldB = runtime.Worlds.CreateWorld(
        "CrossModuleCapability.B",
        ValidationMode::Debug,
        WorldModuleMode::Manual);
    Require(worldA && worldB &&
                runtime.Worlds.InstallModuleBinding(
                    worldA.Value(), providerOne, providerDescriptor) &&
                runtime.Worlds.InstallModuleBinding(
                    worldA.Value(), consumerOne, consumerDescriptor) &&
                runtime.Worlds.InstallModuleBinding(
                    worldB.Value(), providerOne, providerDescriptor) &&
                runtime.Worlds.InstallModuleBinding(
                    worldB.Value(), consumerOne, consumerDescriptor),
            "Could not pin both Worlds to Provider generation one and the independent Consumer.");

    auto objectQuiesce = runtime.Worlds.PrepareInstanceQuiescence(
        worldA.Value(), providerOne);
    Require(static_cast<bool>(objectQuiesce),
            "Could not quiesce World A's Provider generation for adoption.");
    auto providerState =
        runtime.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
            objectQuiesce.Value());
    auto providerTwoDescriptor = providerDescriptor;
    providerTwoDescriptor.Version = "2.0.0";
    providerTwoDescriptor.Capabilities.front().Interface = &second;
    const auto resourceHost = runtime.ResourceApi();
    auto adopted = providerState
                       ? runtime.Worlds.PrepareReplacement(
                             providerOne,
                             providerTwo,
                             resourceHost,
                             providerTwoDescriptor,
                             providerState.Value(),
                             std::move(objectQuiesce).Value(),
                             capabilities.SecondLifetime)
                       : Result<WorldChangeCandidate>::Failure(
                             "test.capture_failed",
                             "Could not capture World A's Provider state.");
    Require(adopted && runtime.Worlds.BuildCandidatePlan(adopted.Value()),
            "Could not prepare World A's adoption of Provider generation two.");
    runtime.Worlds.Commit(adopted.Value());
    runtime.Worlds.Retire(adopted.Value());
    Require(runtime.Worlds.ModuleBindingOwner(
                worldA.Value(), providerModule.Value()) == providerTwo &&
                runtime.Worlds.ModuleBindingOwner(
                    worldB.Value(), providerModule.Value()) == providerOne,
            "World A adoption changed World B's exact Provider pin.");

    int observedA = 0;
    int observedB = 0;
    ModuleGenerationOwner boundOwnerA;
    ModuleGenerationOwner boundOwnerB;
    std::uint64_t boundRevisionA = 0;
    std::uint64_t boundRevisionB = 0;
    auto consumerHostA = std::make_unique<WorldCommandSystemHost>(
        "CrossModuleCapability.Consumer.A", consumerOne);
    auto consumerHostB = std::make_unique<WorldCommandSystemHost>(
        "CrossModuleCapability.Consumer.B", consumerOne);
    Require(consumerHostA->ProvideContext(capabilities.Context) &&
                consumerHostB->ProvideContext(capabilities.Context) &&
                consumerHostA->Connect(
                    *runtime.Worlds.GetWorldSystemHost(worldA.Value())) &&
                consumerHostB->Connect(
                    *runtime.Worlds.GetWorldSystemHost(worldB.Value())),
            "Could not connect the independent Consumer Hosts.");
    auto updateA = consumerHostA->BeginUpdate();
    auto commandA = updateA.Bind<CapabilityCommand>(
        {.Name = "CrossModuleCapability.Read.A"},
        &observedA,
        &boundOwnerA,
        &boundRevisionA);
    auto updateB = consumerHostB->BeginUpdate();
    auto commandB = updateB.Bind<CapabilityCommand>(
        {.Name = "CrossModuleCapability.Read.B"},
        &observedB,
        &boundOwnerB,
        &boundRevisionB);
    Require(commandA && commandB && updateA.Commit() && updateB.Commit(),
            "Could not add the cross-module Consumer Commands after the split.");

    auto plan = runtime.Worlds.BuildRuntimePlanSnapshot();
    Require(static_cast<bool>(plan),
            plan ? "The cross-module Capability plan unexpectedly failed."
                 : "Could not build the cross-module Capability runtime plan: " +
                       std::string(plan.GetError().Code()));
    auto ticket = runtime.Scheduling.SubmitPlan(plan.Value());
    Require(static_cast<bool>(ticket),
            "Could not submit the cross-module Capability runtime plan.");
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline &&
           runtime.Scheduling.QueryBuild(ticket.Value()).State ==
               ExecutionBuildState::Pending) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(runtime.Scheduling.QueryBuild(ticket.Value()).State ==
                ExecutionBuildState::Ready &&
                runtime.Scheduling.QueuePublication(ticket.Value()),
            "Could not queue the cross-module Capability runtime plan.");
    const auto run = runtime.Scheduling.Run(1);
    Require(static_cast<bool>(run),
            run ? "The cross-module Capability run unexpectedly failed."
                : "The cross-module Capability run failed: " +
                      std::string(run.GetError().Code()));
    auto preferred = capabilities.Context.Acquire<TestCapabilityApi>();
    Require(observedA == secondValue && observedB == firstValue &&
                boundOwnerA == providerTwo && boundOwnerB == providerOne &&
                boundRevisionA != 0 && boundRevisionA == boundRevisionB &&
                preferred && preferred.Value().Owner() == providerTwo &&
                capabilities.PreferredAcquires.load(
                    std::memory_order_relaxed) == 1,
            "World-scoped Consumer Commands did not preserve exact Provider generations independently of preferred acquire.");

    const auto findWorldUnit = [&](WorldHandle world)
        -> const RuntimePlanUnit* {
        const auto expectedScope = runtime.Worlds.ScopeOf(world);
        const auto found = std::find_if(
            plan.Value()->Units().begin(),
            plan.Value()->Units().end(),
            [&](const auto& unit) {
                return unit != nullptr && unit->PrimaryScope().has_value() &&
                       *unit->PrimaryScope() == expectedScope;
            });
        return found == plan.Value()->Units().end() ? nullptr : found->get();
    };
    const auto* unitA = findWorldUnit(worldA.Value());
    const auto* unitB = findWorldUnit(worldB.Value());
    const auto hasBinding = [&](const RuntimePlanUnit* unit,
                                LogicalCommandId command,
                                ModuleGenerationOwner provider,
                                std::uint64_t revision) {
        return unit != nullptr && std::any_of(
            unit->Publication().Capabilities.begin(),
            unit->Publication().Capabilities.end(),
            [&](const auto& binding) {
                return binding.Command == command &&
                       binding.Capability ==
                           TestCapabilityApi::TyeCapabilityId &&
                       binding.Provider == provider &&
                       binding.Provider != consumerOne &&
                       binding.Revision == revision;
            });
    };
    Require(hasBinding(
                unitA, commandA.Value().Id, providerTwo, boundRevisionA) &&
                hasBinding(
                    unitB, commandB.Value().Id, providerOne, boundRevisionB),
            "Runtime plan metadata did not retain each Command's actual cross-module Provider owner and revision.");
}

void TestCapabilityProviderScopeCacheAndCredentialValidation() {
    Runtime runtime;
    int firstValue = 41;
    int secondValue = 73;
    TestCapabilityApi first{sizeof(TestCapabilityApi), &firstValue};
    TestCapabilityApi second{sizeof(TestCapabilityApi), &secondValue};
    auto providerModule = runtime.Modules.RegisterHostGeneration(
        "test.capability.scope_cache.provider");
    auto consumerModule = runtime.Modules.RegisterHostGeneration(
        "test.capability.scope_cache.consumer");
    auto unrelatedModule = runtime.Modules.RegisterHostGeneration(
        "test.capability.scope_cache.unrelated");
    Require(providerModule && consumerModule && unrelatedModule,
            "Could not register the Capability scope-cache fixture generations.");
    const ModuleGenerationOwner providerOne{providerModule.Value(), 1};
    const ModuleGenerationOwner providerTwo{providerModule.Value(), 2};
    const ModuleGenerationOwner consumer{consumerModule.Value(), 1};
    const ModuleGenerationOwner unrelated{unrelatedModule.Value(), 1};
    CapabilityGenerationResolverProbe capabilities(
        providerOne, providerTwo, first, second);

    const auto verifyHost = [&](auto& host, std::string_view label) {
        Require(static_cast<bool>(host.ProvideContext(capabilities.Context)),
                std::string("Could not provide the Capability context to the ") +
                    std::string(label) + " Host.");
        int observed = 0;
        ModuleGenerationOwner boundOwner;
        std::uint64_t boundRevision = 0;
        std::latch runEntered(1);
        std::latch runRelease(1);
        auto update = host.BeginUpdate();
        auto command = update.template Bind<CapabilityCommand>(
            {.Name = std::string("Capability.ScopeCache.") +
                     std::string(label)},
            &observed,
            &boundOwner,
            &boundRevision,
            &runEntered,
            &runRelease);
        Require(command && update.Commit(),
                std::string("Could not bind the ") + std::string(label) +
                    " scope-cache Command.");

        HostBuildContext initialContext;
        const std::array initialScope{providerOne, consumer};
        Require(static_cast<bool>(
                    initialContext.SetCapabilityProviderScope(initialScope)),
                "Could not freeze the initial Capability provider scope.");
        auto initial = host.BuildErased(initialContext);
        Require(initial && boundOwner == providerOne && boundRevision != 0,
                std::string("The ") + std::string(label) +
                    " Command did not bind Provider generation one.");
        const auto initialStorage = initial.Value().Storage.get();
        const auto exactAfterInitial = capabilities.ExactAcquires.load(
            std::memory_order_relaxed);

        HostBuildContext reorderedContext;
        const std::array reorderedScope{consumer, providerOne};
        Require(static_cast<bool>(
                    reorderedContext.SetCapabilityProviderScope(
                        reorderedScope)),
                "Could not freeze the reordered Capability provider scope.");
        auto reordered = host.BuildErased(reorderedContext);
        Require(
            reordered && reordered.Value().Storage.get() == initialStorage &&
                reorderedContext.CapabilityProviderScopeFingerprint() ==
                    initialContext.CapabilityProviderScopeFingerprint(),
            std::string("The ") + std::string(label) +
                " Host did not normalize equivalent provider scopes to one stable cache identity.");

        using HostType = std::remove_cvref_t<decltype(host)>;
        using OutputCommand = std::conditional_t<
            std::same_as<HostType, WorldCommandSystemHost>,
            WorldCommand,
            SchedulerCommand>;
        const auto* initialPackage =
            initial.Value().template As<OutputCommand>();
        Require(initialPackage != nullptr && initialPackage->Nodes.size() == 1,
                "The scope-cache fixture did not produce one executable Command.");
        CommandResult runResult = CommandResult::Failure(
            Severity::RecoverableError,
            "test.command_not_run",
            "The scope-cache Command execution did not start.");
        std::jthread executing([&] {
            const auto& node = initialPackage->Nodes.front();
            auto runContext = detail::CommandRunContextHostAccess::Create(
                node.Id.Origin,
                node.Command.Contexts,
                abi::ExecutionContextIdentity{
                    .ExecutionSet = 1,
                    .Epoch = 1,
                    .CommandHost = node.Id.Origin.Host,
                    .CommandSlot = node.Id.Origin.Slot,
                    .CommandGeneration = node.Id.Origin.Generation,
                });
            runResult = node.Command.Invoke(
                node.Command.Instance.get(), runContext);
        });
        runEntered.wait();

        HostBuildContext expandedContext;
        const std::array expandedScope{unrelated, consumer, providerOne};
        Require(static_cast<bool>(
                    expandedContext.SetCapabilityProviderScope(expandedScope)),
                "Could not freeze the expanded Capability provider scope.");
        auto expanded = host.BuildErased(expandedContext);
        Require(expanded && expanded.Value().Storage.get() != initialStorage &&
                    boundOwner == providerOne &&
                    capabilities.ExactAcquires.load(std::memory_order_relaxed) ==
                        exactAfterInitial,
                std::string("The ") + std::string(label) +
                    " Host ignored a normalized provider-scope cache-key change or rebound a valid credential.");

        HostBuildContext replacedContext;
        const std::array replacedScope{providerTwo, consumer};
        Require(static_cast<bool>(
                    replacedContext.SetCapabilityProviderScope(replacedScope)),
                "Could not freeze the replacement Capability provider scope.");
        const auto replaced = host.BuildErased(replacedContext);
        HostBuildContext removedContext;
        Require(static_cast<bool>(
                    removedContext.SetCapabilityProviderScope({})),
                "Could not freeze the empty Capability provider scope.");
        const auto removed = host.BuildErased(removedContext);
        runRelease.count_down();
        executing.join();
        Require(!replaced &&
                    replaced.GetError().Code() ==
                        "system_host.command_capability_scope_stale" &&
                    !removed &&
                    removed.GetError().Code() ==
                        "system_host.command_capability_scope_stale" &&
                    boundOwner == providerOne &&
                    capabilities.ExactAcquires.load(std::memory_order_relaxed) ==
                        exactAfterInitial &&
                    runResult.Succeeded && observed == firstValue,
                std::string("The ") + std::string(label) +
                    " Host reused or rebound a credential whose Provider was replaced or removed from the current scope.");
    };

    WorldCommandSystemHost worldHost(
        "Capability.ScopeCache.World", consumer);
    verifyHost(worldHost, "World");

    SchedulerSystemHost staticHost(
        "Capability.ScopeCache.Static", consumer);
    verifyHost(staticHost, "Static");

    WorldCommandSystemHost emptyScopeHost(
        "Capability.ScopeCache.Empty", consumer);
    Require(static_cast<bool>(
                emptyScopeHost.ProvideContext(capabilities.Context)),
            "Could not provide the Capability context to the empty-scope Host.");
    int emptyObserved = 0;
    auto emptyUpdate = emptyScopeHost.BeginUpdate();
    Require(
        emptyUpdate.Bind<CapabilityCommand>(
            {.Name = "Capability.ScopeCache.Empty"},
            &emptyObserved) &&
            emptyUpdate.Commit(),
        "Could not stage the empty-scope Capability Command.");
    const auto preferredBeforeEmpty = capabilities.PreferredAcquires.load(
        std::memory_order_relaxed);
    const auto exactBeforeEmpty = capabilities.ExactAcquires.load(
        std::memory_order_relaxed);
    HostBuildContext emptyContext;
    Require(static_cast<bool>(
                emptyContext.SetCapabilityProviderScope({})),
            "Could not explicitly freeze a providerless plan scope.");
    const auto emptyBuild = emptyScopeHost.BuildErased(emptyContext);
    Require(
        !emptyBuild &&
            emptyBuild.GetError().Code() == "system_host.command_bind_failed" &&
            std::any_of(
                emptyContext.Diagnostics.begin(),
                emptyContext.Diagnostics.end(),
                [](const Error& diagnostic) {
                    return diagnostic.Code() ==
                           "module.capability_not_provided_in_scope";
                }) &&
            capabilities.PreferredAcquires.load(std::memory_order_relaxed) ==
                preferredBeforeEmpty &&
            capabilities.ExactAcquires.load(std::memory_order_relaxed) ==
                exactBeforeEmpty,
        "An explicitly empty Command provider scope fell back to the preferred resolver.");
}

void TestResourceLayoutProofAtBoundaryClaim() {
    Runtime runtime;
    ResourceManager resources(runtime.Events);
    const ModuleGenerationOwner owner{ModuleHandle{901, 1}, 1};
    auto resource = resources.Allocate<LayoutProofResource>(owner);
    Require(resource && runtime.Scheduling.Run(1),
            "Could not establish the Resource layout proof baseline.");

    const auto waitReady = [](Scheduler& scheduler, ExecutionBuildTicket ticket) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto state = scheduler.QueryBuild(ticket);
            if (state.State != ExecutionBuildState::Pending) return state;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ExecutionBuildStatus{};
    };
    const auto buildAndQueue = [&](
                                       const char* commandName,
                                       ExecutionPublicationHooks hooks = {}) {
        auto update = runtime.Worlds.GetStaticSystemHost().BeginUpdate();
        Require(update.Bind<LayoutProofCommand>(
                    {.Name = commandName}, &resources, resource.Value()) &&
                    update.Commit(),
                "Could not bind the Resource layout proof command.");
        auto plan = runtime.Worlds.BuildRuntimePlanSnapshot();
        Require(static_cast<bool>(plan),
                "Could not build the Resource layout proof plan.");
        auto ticket = runtime.Scheduling.SubmitPlan(plan.Value());
        Require(ticket &&
                    waitReady(runtime.Scheduling, ticket.Value()).State ==
                        ExecutionBuildState::Ready &&
                    runtime.Scheduling.QueuePublication(
                        ticket.Value(), std::move(hooks)),
                "Could not queue the Resource layout proof publication.");
        return ticket.Value();
    };

    const auto contentOnly = buildAndQueue("LayoutProof.ContentOnly");
    Require(resources.PrepareBinding(
                resource.Value(), ResourceBinding{17, owner}) &&
                resources.CommitBindingAtEpochBoundary(resource.Value()) &&
                runtime.Scheduling.Run(1) &&
                runtime.Scheduling.QueryBuild(contentOnly).State ==
                    ExecutionBuildState::Published,
            "An ordinary Resource content revision invalidated its layout proof.");

    struct HookProbe final {
        std::atomic<std::size_t> Claims{0};
        std::atomic<std::size_t> Before{0};
        std::atomic<std::size_t> After{0};
        std::atomic<std::size_t> Cancels{0};
        std::atomic<std::size_t> Supersedes{0};
    };
    const auto makeHooks = [](const std::shared_ptr<HookProbe>& probe) {
        return ExecutionPublicationHooks{
            probe.get(),
            [](void* context) noexcept {
                static_cast<HookProbe*>(context)->Before.fetch_add(
                    1, std::memory_order_relaxed);
            },
            [](void* context) noexcept {
                static_cast<HookProbe*>(context)->After.fetch_add(
                    1, std::memory_order_relaxed);
            },
            [](void* context) noexcept {
                static_cast<HookProbe*>(context)->Cancels.fetch_add(
                    1, std::memory_order_relaxed);
            },
            probe,
            [](void* context) noexcept {
                static_cast<HookProbe*>(context)->Claims.fetch_add(
                    1, std::memory_order_relaxed);
                return true;
            },
            [](void* context) noexcept {
                static_cast<HookProbe*>(context)->Supersedes.fetch_add(
                    1, std::memory_order_relaxed);
            },
            nullptr,
            nullptr,
        };
    };
    auto hookProbe = std::make_shared<HookProbe>();
    const auto stale = buildAndQueue(
        "LayoutProof.ReleaseWindow",
        makeHooks(hookProbe));
    const auto activeGeneration =
        runtime.Scheduling.Snapshot().GraphGeneration;
    bool runSucceeded = false;
    std::string runError;
    bool releaseSucceeded = false;
    bool claimWindowReached = false;
    {
        ScopedResourceLayoutClaimInterleave interleave;
        std::thread releaseThread([&]() {
            claimWindowReached = interleave.WaitFor(std::chrono::seconds(3));
            if (claimWindowReached) {
                releaseSucceeded = static_cast<bool>(
                    resources.Release(resource.Value()));
            }
            interleave.Release();
        });
        auto run = runtime.Scheduling.Run(1);
        runSucceeded = static_cast<bool>(run);
        if (!run) runError = run.GetError().Code();
        releaseThread.join();
    }
    runtime.Scheduling.DrainRetiredPublications();
    Require(claimWindowReached && releaseSucceeded,
            "Could not invalidate the queued Resource Handle before its boundary layout claim.");
    const auto staleStatus = runtime.Scheduling.QueryBuild(stale);
    Require(runSucceeded && staleStatus.State == ExecutionBuildState::Superseded &&
                staleStatus.Failure.has_value() &&
                staleStatus.Failure->Code() ==
                    "scheduler.resource_layout_stale" &&
                runtime.Scheduling.Snapshot().GraphGeneration ==
                    activeGeneration &&
                hookProbe->Claims.load(std::memory_order_relaxed) == 0 &&
                hookProbe->Before.load(std::memory_order_relaxed) == 0 &&
                hookProbe->After.load(std::memory_order_relaxed) == 0 &&
                hookProbe->Cancels.load(std::memory_order_relaxed) == 0 &&
                hookProbe->Supersedes.load(std::memory_order_relaxed) == 1,
            runSucceeded
                ? "A Resource Handle released after QueuePublication reached an owner commit hook or changed the active graph: state=" +
                      std::to_string(static_cast<int>(staleStatus.State)) +
                      ", failure=" +
                      (staleStatus.Failure.has_value()
                           ? std::string(staleStatus.Failure->Code())
                           : std::string("<none>")) +
                      ", graph=" +
                      std::to_string(runtime.Scheduling.Snapshot().GraphGeneration) +
                      ", baseline=" + std::to_string(activeGeneration) +
                      ", claim=" + std::to_string(hookProbe->Claims.load()) +
                      ", before=" + std::to_string(hookProbe->Before.load()) +
                      ", after=" + std::to_string(hookProbe->After.load()) +
                      ", cancel=" + std::to_string(hookProbe->Cancels.load()) +
                      ", supersede=" +
                      std::to_string(hookProbe->Supersedes.load())
                : "The boundary run failed while rejecting a stale Resource layout: " +
                      runError);

    Runtime partialRuntime;
    ResourceManager partialResources(partialRuntime.Events);
    auto partialFirst = partialResources.Allocate<LayoutProofResource>(owner);
    auto partialSecond = partialResources.Allocate<LayoutProofResource>(owner);
    std::atomic<std::size_t> partialBaselineBinds{0};
    std::atomic<std::size_t> partialBaselineRuns{0};
    auto partialBaseline =
        partialRuntime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(
        partialFirst && partialSecond &&
            partialBaseline.Bind<CountingCommand>(
                {.Name = "LayoutProof.Partial.Baseline"},
                &partialBaselineBinds,
                &partialBaselineRuns) &&
            partialBaseline.Commit() && partialRuntime.Scheduling.Run(1),
            "Could not establish the partial Resource layout claim baseline.");
    auto partialUpdate =
        partialRuntime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(
        partialUpdate.Bind<LayoutProofCommand>(
            {.Name = "LayoutProof.Partial.First"},
            &partialResources,
            partialFirst.Value()) &&
            partialUpdate.Bind<LayoutProofCommand>(
                {.Name = "LayoutProof.Partial.Second"},
                &partialResources,
                partialSecond.Value()) &&
            partialUpdate.Commit(),
        "Could not bind both partial Resource layout proof commands.");
    auto partialPlan = partialRuntime.Worlds.BuildRuntimePlanSnapshot();
    auto partialTicket =
        partialPlan
            ? partialRuntime.Scheduling.SubmitPlan(partialPlan.Value())
            : Result<ExecutionBuildTicket>::Failure(
                  "test.plan_failed",
                  "Could not build the partial Resource claim plan.");
    auto partialProbe = std::make_shared<HookProbe>();
    Require(
        partialTicket &&
            waitReady(
                partialRuntime.Scheduling,
                partialTicket.Value()).State == ExecutionBuildState::Ready &&
            partialRuntime.Scheduling.QueuePublication(
                partialTicket.Value(), makeHooks(partialProbe)),
        "Could not queue the partial Resource layout claim publication.");
    bool partialWindowReached = false;
    bool partialSecondReleased = false;
    bool partialRunSucceeded = false;
    {
        ScopedResourceLayoutClaimInterleave interleave;
        std::thread releaseThread([&] {
            partialWindowReached = interleave.WaitFor(std::chrono::seconds(3));
            if (partialWindowReached) {
                partialSecondReleased = static_cast<bool>(
                    partialResources.Release(partialSecond.Value()));
            }
            interleave.Release();
        });
        partialRunSucceeded =
            static_cast<bool>(partialRuntime.Scheduling.Run(1));
        releaseThread.join();
    }
    partialRuntime.Scheduling.DrainRetiredPublications();
    const auto partialStatus =
        partialRuntime.Scheduling.QueryBuild(partialTicket.Value());
    const auto partialFirstRelease =
        partialResources.Release(partialFirst.Value());
    Require(
        partialWindowReached && partialSecondReleased && partialRunSucceeded &&
            partialStatus.State == ExecutionBuildState::Superseded &&
            partialStatus.Failure.has_value() &&
            partialStatus.Failure->Code() ==
                "scheduler.resource_layout_stale" &&
            partialProbe->Claims.load(std::memory_order_relaxed) == 0 &&
            partialProbe->Before.load(std::memory_order_relaxed) == 0 &&
            partialProbe->After.load(std::memory_order_relaxed) == 0 &&
            partialProbe->Cancels.load(std::memory_order_relaxed) == 0 &&
            partialProbe->Supersedes.load(std::memory_order_relaxed) == 1 &&
            partialFirstRelease,
        "A partial multi-layout claim did not reject before owner hooks and release its earlier claims exactly once: state=" +
            std::to_string(static_cast<unsigned>(partialStatus.State)) +
            ", failure=" +
            (partialStatus.Failure.has_value()
                 ? std::string(partialStatus.Failure->Code())
                 : std::string("none")) +
            ", window=" + std::to_string(partialWindowReached) +
            ", second_release=" + std::to_string(partialSecondReleased) +
            ", run=" + std::to_string(partialRunSucceeded) +
            ", claim_hook=" + std::to_string(partialProbe->Claims.load()) +
            ", before=" + std::to_string(partialProbe->Before.load()) +
            ", after=" + std::to_string(partialProbe->After.load()) +
            ", cancel=" + std::to_string(partialProbe->Cancels.load()) +
            ", supersede=" +
            std::to_string(partialProbe->Supersedes.load()) +
            ", first_release=" +
            (partialFirstRelease
                 ? std::string("ok")
                 : std::string(partialFirstRelease.GetError().Code())));

    Runtime claimedRuntime;
    ResourceManager claimedResources(claimedRuntime.Events);
    auto claimedResource =
        claimedResources.Allocate<LayoutProofResource>(owner);
    Require(claimedResource && claimedRuntime.Scheduling.Run(1),
            "Could not establish the Resource claim-wins baseline.");
    auto claimedUpdate =
        claimedRuntime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(claimedUpdate.Bind<LayoutProofCommand>(
                {.Name = "LayoutProof.ClaimWins"},
                &claimedResources,
                claimedResource.Value()) &&
                claimedUpdate.Commit(),
            "Could not bind the Resource claim-wins command.");
    auto claimedPlan = claimedRuntime.Worlds.BuildRuntimePlanSnapshot();
    auto claimedTicket = claimedPlan
                             ? claimedRuntime.Scheduling.SubmitPlan(
                                   claimedPlan.Value())
                             : Result<ExecutionBuildTicket>::Failure(
                                   "test.plan_failed",
                                   "Could not build the claim-wins plan.");
    auto claimedProbe = std::make_shared<HookProbe>();
    Require(claimedTicket &&
                waitReady(
                    claimedRuntime.Scheduling,
                    claimedTicket.Value()).State ==
                    ExecutionBuildState::Ready &&
                claimedRuntime.Scheduling.QueuePublication(
                    claimedTicket.Value(), makeHooks(claimedProbe)),
            "Could not queue the Resource claim-wins publication.");
    bool claimObserved = false;
    bool releaseRejectedAsBusy = false;
    {
        ScopedResourceLayoutsClaimedInterleave interleave;
        std::thread releaseThread([&]() {
            claimObserved = interleave.WaitFor(std::chrono::seconds(3));
            if (claimObserved) {
                const auto released =
                    claimedResources.Release(claimedResource.Value());
                releaseRejectedAsBusy =
                    !released && released.GetError().Code() ==
                                     "resource.layout_publication_busy";
            }
            interleave.Release();
        });
        const auto claimedRun = claimedRuntime.Scheduling.Run(1);
        releaseThread.join();
        Require(claimedRun && claimObserved && releaseRejectedAsBusy,
                "A concurrent Resource release crossed a winning boundary layout claim.");
    }
    claimedRuntime.Scheduling.DrainRetiredPublications();
    const auto claimedStatus =
        claimedRuntime.Scheduling.QueryBuild(claimedTicket.Value());
    Require(claimedStatus.State == ExecutionBuildState::Published &&
                claimedProbe->Claims.load(std::memory_order_relaxed) == 1 &&
                claimedProbe->Before.load(std::memory_order_relaxed) == 1 &&
                claimedProbe->After.load(std::memory_order_relaxed) == 1 &&
                claimedProbe->Cancels.load(std::memory_order_relaxed) == 0 &&
                claimedProbe->Supersedes.load(std::memory_order_relaxed) == 0 &&
                claimedResources.Release(claimedResource.Value()),
            "A winning Resource layout claim did not publish exactly once or release its claim after the boundary.");

    Runtime cancelledRuntime;
    ResourceManager cancelledResources(cancelledRuntime.Events);
    auto cancelledResource =
        cancelledResources.Allocate<LayoutProofResource>(owner);
    Require(cancelledResource && cancelledRuntime.Scheduling.Run(1),
            "Could not establish the cancelled Resource proof baseline.");
    auto cancelledUpdate =
        cancelledRuntime.Worlds.GetStaticSystemHost().BeginUpdate();
    Require(cancelledUpdate.Bind<LayoutProofCommand>(
                {.Name = "LayoutProof.Cancelled"},
                &cancelledResources,
                cancelledResource.Value()) &&
                cancelledUpdate.Commit(),
            "Could not bind the cancelled Resource proof command.");
    auto cancelledPlan = cancelledRuntime.Worlds.BuildRuntimePlanSnapshot();
    auto cancelledTicket =
        cancelledPlan
            ? cancelledRuntime.Scheduling.SubmitPlan(cancelledPlan.Value())
            : Result<ExecutionBuildTicket>::Failure(
                  "test.plan_failed",
                  "Could not build the cancelled Resource proof plan.");
    Require(cancelledTicket &&
                waitReady(
                    cancelledRuntime.Scheduling,
                    cancelledTicket.Value()).State ==
                    ExecutionBuildState::Ready &&
                cancelledRuntime.Scheduling.QueuePublication(
                    cancelledTicket.Value()),
            "Could not queue the cancelled Resource proof publication.");
    cancelledRuntime.Scheduling.CancelBuild(cancelledTicket.Value());
    cancelledRuntime.Scheduling.DrainRetiredPublications();
    Require(cancelledRuntime.Scheduling.QueryBuild(cancelledTicket.Value()).State ==
                    ExecutionBuildState::Cancelled &&
                cancelledResources.Release(cancelledResource.Value()),
            "Cancelling a queued publication retained or consumed its Resource layout proof claim.");
}

void TestBoundarySwapPolicyRequired() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    auto result = scheduler.SetEpochBoundaryHandler(
        SchedulerEpochBoundaryHandler{
            &scheduler,
            [](void*) noexcept {},
            [](void*) noexcept {},
            {},
            nullptr,
        });
    Require(
        !result &&
            result.GetError().Code() == "scheduler.boundary_swap_policy_missing",
        "Scheduler accepted an EpochBoundary handler without swap policy.");
}

void TestConcurrentSystemHostTransactions() {
    EventLog events;
    SystemHost<SchedulerCommand> host(
        "Concurrent.Update", ModuleHandle{});
    std::atomic<std::size_t> binds{0};
    std::atomic<std::size_t> runs{0};
    auto first = host.BeginUpdate();
    auto second = host.BeginUpdate();
    Require(first.Bind<CountingCommand>(
                CommandSpec{.Name = "Concurrent.First"},
                &binds,
                &runs) &&
                second.Bind<CountingCommand>(
                    CommandSpec{.Name = "Concurrent.Second"},
                    &binds,
                    &runs),
            "Could not prepare concurrent SystemHost updates.");

    bool firstCommitted = false;
    bool secondCommitted = false;
    std::string firstError;
    std::string secondError;
    const auto initialRevision = host.Revision();
    {
        ScopedSystemHostCommitInterleave interleave;
        std::thread firstCommit([&]() {
            auto result = first.Commit();
            firstCommitted = static_cast<bool>(result);
            if (!result) firstError = result.GetError().Code();
        });
        interleave.WaitUntilFirstValidated();
        std::thread secondCommit([&]() {
            auto result = second.Commit();
            secondCommitted = static_cast<bool>(result);
            if (!result) secondError = result.GetError().Code();
        });
        interleave.WaitUntilSecondEntered();
        interleave.Release();
        firstCommit.join();
        secondCommit.join();
    }
    Require(firstCommitted != secondCommitted &&
                (!firstCommitted
                     ? firstError == "system_host.update_conflict"
                     : secondError == "system_host.update_conflict") &&
                host.Revision() == initialRevision + 1,
            "Concurrent SystemHost commits did not publish exactly one candidate.");

    HostBuildContext context;
    auto package = host.BuildErased(context);
    const auto* commands =
        package ? package.Value().As<SchedulerCommand>() : nullptr;
    Require(commands != nullptr && commands->Nodes.size() == 1,
            "Concurrent SystemHost commits lost or combined candidate plans.");
}

void TestConcurrentSystemHostTopologyReads() {
    EventLog events;
    SystemHost<SchedulerCommand> parent(
        "Concurrent.Parent", ModuleHandle{});
    SystemHost<SchedulerCommand> alternateParent(
        "Concurrent.AlternateParent", ModuleHandle{});
    SystemHost<SchedulerCommand> child(
        "Concurrent.Child", ModuleHandle{});
    const SchedulerScopeId scope{FakeSchedulerScopeDomain, 901, 1};
    Require(parent.SetPrimaryScope(scope) &&
                alternateParent.SetPrimaryScope(scope) &&
                child.Connect(parent),
            "Could not establish the concurrent topology fixture.");

    std::barrier start{2};
    std::atomic<bool> failed{false};
    std::thread reader([&]() {
        start.arrive_and_wait();
        for (std::size_t iteration = 0; iteration < 2000; ++iteration) {
            const auto* observedParent = child.Parent();
            const auto primary = child.PrimaryScope();
            const auto effective = child.EffectiveScopes();
            const auto connection = child.ConnectionSnapshot();
            const auto observedBoundary = child.Boundary();
            const bool validConnection = connection.Parent == nullptr ||
                (connection.Parent == &parent &&
                 connection.Boundary.InheritScopes == 0 &&
                 connection.Boundary.AllowCrossHostDependencies == 0) ||
                (connection.Parent == &alternateParent &&
                 connection.Boundary.InheritScopes == 1 &&
                 connection.Boundary.AllowCrossHostDependencies == 1);
            const bool validBoundary =
                (observedBoundary.InheritScopes == 0 &&
                 observedBoundary.AllowCrossHostDependencies == 0) ||
                (observedBoundary.InheritScopes == 1 &&
                 observedBoundary.AllowCrossHostDependencies == 1);
            if ((observedParent != nullptr && observedParent != &parent &&
                 observedParent != &alternateParent) ||
                !validConnection || !validBoundary ||
                (primary.has_value() && *primary != scope) ||
                (effective.Primary.has_value() &&
                 *effective.Primary != scope)) {
                failed.store(true, std::memory_order_release);
            }
        }
    });
    std::thread writer([&]() {
        start.arrive_and_wait();
        for (std::size_t iteration = 0; iteration < 2000; ++iteration) {
            child.Disconnect();
            auto& nextParent = iteration % 2 == 0 ? parent : alternateParent;
            const auto boundary = iteration % 2 == 0
                ? BoundaryContract{}
                : BoundaryContract::ScopedServices();
            if (!child.Connect(nextParent, boundary)) {
                failed.store(true, std::memory_order_release);
                break;
            }
        }
    });
    reader.join();
    writer.join();
    const auto finalConnection = child.ConnectionSnapshot();
    Require(!failed.load(std::memory_order_acquire) &&
                finalConnection.Parent == &alternateParent &&
                finalConnection.Boundary.InheritScopes == 1,
            "Concurrent SystemHost topology reads observed invalid state.");
}

void TestSystemHostPreparedConnectionIdentity() {
    EventLog events;
    SystemHost<SchedulerCommand> firstParent(
        "Prepared.FirstParent", ModuleHandle{});
    SystemHost<SchedulerCommand> child(
        "Prepared.Child", ModuleHandle{});

    auto oldPrepared = child.PrepareConnect(firstParent);
    Require(static_cast<bool>(oldPrepared),
            "Could not prepare the original SystemHost connection.");
    auto oldToken = std::move(oldPrepared).Value();
    child.CancelPreparedConnect(oldToken);
    Require(!oldToken.IsValid(),
            "Cancelling a SystemHost token did not invalidate it.");
    auto currentPrepared = child.PrepareConnect(
        firstParent, BoundaryContract::ScopedServices());
    Require(static_cast<bool>(currentPrepared),
            "Could not prepare the replacement SystemHost connection.");
    auto currentToken = std::move(currentPrepared).Value();

    std::latch attemptStaleCommit{1};
    std::latch staleCommitFinished{1};
    bool staleCommitted = true;
    std::thread staleCommit([&]() {
        attemptStaleCommit.wait();
        staleCommitted = child.CommitPreparedConnect(oldToken);
        staleCommitFinished.count_down();
    });
    attemptStaleCommit.count_down();
    staleCommitFinished.wait();
    staleCommit.join();

    Require(!staleCommitted && child.ConnectionSnapshot().Parent == nullptr &&
                child.CommitPreparedConnect(currentToken) &&
                child.ConnectionSnapshot().Parent == &firstParent,
            "A stale SystemHost connection token published a newer candidate.");
}

void TestConcurrentSystemHostCyclePrevention() {
    EventLog events;
    SystemHost<SchedulerCommand> first(
        "Cycle.First", ModuleHandle{});
    SystemHost<SchedulerCommand> second(
        "Cycle.Second", ModuleHandle{});
    std::barrier start{2};
    std::optional<SystemHostConnectionToken> firstToken;
    std::optional<SystemHostConnectionToken> secondToken;
    std::string firstError;
    std::string secondError;

    std::thread firstPrepare([&]() {
        start.arrive_and_wait();
        auto prepared = first.PrepareConnect(second);
        if (prepared) {
            firstToken.emplace(std::move(prepared).Value());
        } else {
            firstError = prepared.GetError().Code();
        }
    });
    std::thread secondPrepare([&]() {
        start.arrive_and_wait();
        auto prepared = second.PrepareConnect(first);
        if (prepared) {
            secondToken.emplace(std::move(prepared).Value());
        } else {
            secondError = prepared.GetError().Code();
        }
    });
    firstPrepare.join();
    secondPrepare.join();

    const bool firstWon = firstToken.has_value() && !secondToken.has_value() &&
        secondError == "system_host.parent_cycle";
    const bool secondWon = secondToken.has_value() && !firstToken.has_value() &&
        firstError == "system_host.parent_cycle";
    Require(firstWon || secondWon,
            "Concurrent inverse SystemHost connections did not reject one cycle edge.");
    if (firstWon) {
        Require(first.CommitPreparedConnect(*firstToken) &&
                    first.Parent() == &second && second.Parent() == nullptr,
                "The accepted first SystemHost edge did not publish cleanly.");
    } else {
        Require(second.CommitPreparedConnect(*secondToken) &&
                    second.Parent() == &first && first.Parent() == nullptr,
                "The accepted second SystemHost edge did not publish cleanly.");
    }
}

void TestSystemHostPreparedReservationAndDisconnect() {
    EventLog events;
    SystemHost<SchedulerCommand> parent(
        "Reservation.Parent", ModuleHandle{});
    SystemHost<SchedulerCommand> first(
        "Reservation.First", ModuleHandle{});
    SystemHost<SchedulerCommand> second(
        "Reservation.Second", ModuleHandle{});

    auto firstPrepared = first.PrepareConnect(parent);
    auto secondPrepared = second.PrepareConnect(parent);
    Require(firstPrepared && secondPrepared,
            "Could not stage two children for one SystemHost parent.");
    auto firstToken = std::move(firstPrepared).Value();
    auto secondToken = std::move(secondPrepared).Value();
    Require(first.CommitPreparedConnect(firstToken) &&
                second.CommitPreparedConnect(secondToken) &&
                first.Parent() == &parent && second.Parent() == &parent,
            "Multiple reserved SystemHost children did not publish safely.");

    first.Disconnect();
    auto staged = first.PrepareConnect(parent);
    Require(static_cast<bool>(staged),
            "A disconnected SystemHost could not prepare a new connection.");
    auto staleToken = std::move(staged).Value();
    first.Disconnect();
    Require(!staleToken.IsValid() &&
                !first.CommitPreparedConnect(staleToken) &&
                first.Parent() == nullptr,
            "Disconnect did not invalidate its staged SystemHost token.");
}

void TestSystemHostTokenAutomaticRollback() {
    EventLog events;
    SystemHost<SchedulerCommand> parent(
        "TokenRollback.Parent", ModuleHandle{});
    SystemHost<SchedulerCommand> child(
        "TokenRollback.Child", ModuleHandle{});

    auto prepared = child.PrepareConnect(parent);
    Require(static_cast<bool>(prepared),
            "Could not prepare the overwritten SystemHost token.");
    auto token = std::move(prepared).Value();
    Require(token.IsValid(),
            "A newly prepared SystemHost token was not valid.");
    token = SystemHostConnectionToken{};
    Require(!token.IsValid(),
            "Overwriting a SystemHost token did not invalidate it.");

    auto afterOverwrite = child.PrepareConnect(parent);
    Require(static_cast<bool>(afterOverwrite),
            "Overwriting a SystemHost token did not release its staged edge.");
    child.CancelPreparedConnect(afterOverwrite.Value());

    {
        auto scoped = child.PrepareConnect(parent);
        Require(static_cast<bool>(scoped) && scoped.Value().IsValid(),
                "Could not prepare the scoped SystemHost token.");
    }
    auto afterDrop = child.PrepareConnect(parent);
    Require(static_cast<bool>(afterDrop),
            "Dropping a SystemHost token did not release its staged edge.");
    child.CancelPreparedConnect(afterDrop.Value());
}

void TestConcurrentSystemHostTokenConsumption() {
    EventLog events;
    SystemHost<SchedulerCommand> parent(
        "TokenRace.Parent", ModuleHandle{});
    SystemHost<SchedulerCommand> child(
        "TokenRace.Child", ModuleHandle{});

    for (std::size_t iteration = 0; iteration < 32; ++iteration) {
        auto prepared = child.PrepareConnect(parent);
        Require(static_cast<bool>(prepared),
                "Could not prepare a concurrent SystemHost token.");
        auto token = std::move(prepared).Value();
        std::barrier start{3};
        bool committed = false;
        std::thread commit([&]() {
            start.arrive_and_wait();
            committed = child.CommitPreparedConnect(token);
        });
        std::thread cancel([&]() {
            start.arrive_and_wait();
            child.CancelPreparedConnect(token);
        });
        start.arrive_and_wait();
        commit.join();
        cancel.join();

        Require(!token.IsValid() &&
                    ((committed && child.Parent() == &parent) ||
                     (!committed && child.Parent() == nullptr)),
                "Concurrent SystemHost token consumption produced an invalid state.");
        child.Disconnect();
    }
}

void TestSystemHostClearCannotRemoveReplacement() {
    EventLog events;
    SystemHost<SchedulerCommand> parent(
        "ClearReplacement.Parent", ModuleHandle{});
    SystemHost<SchedulerCommand> child(
        "ClearReplacement.Child", ModuleHandle{});
    auto prepared = child.PrepareConnect(parent);
    Require(static_cast<bool>(prepared),
            "Could not prepare the original SystemHost connection.");
    auto oldToken = std::move(prepared).Value();

    SystemHostClearInterleave interleave;
    ActiveSystemHostClearInterleave = &interleave;
    system_host_test::SetCommitHook(&InterleaveSystemHostClear);
    std::thread clearer([&]() { child.Disconnect(); });
    interleave.ParentCaptured.wait();

    child.CancelPreparedConnect(oldToken);
    auto replacement = child.PrepareConnect(parent);
    const bool replacementPrepared = static_cast<bool>(replacement);
    std::optional<SystemHostConnectionToken> replacementToken;
    if (replacementPrepared) {
        replacementToken.emplace(std::move(replacement).Value());
    }
    interleave.Release.count_down();
    clearer.join();

    system_host_test::SetCommitHook(nullptr);
    ActiveSystemHostClearInterleave = nullptr;
    Require(replacementToken.has_value() &&
                child.CommitPreparedConnect(*replacementToken) &&
                child.Parent() == &parent,
            replacementPrepared
                ? "Stale SystemHost cleanup removed a replacement connection."
                : "Could not prepare a replacement SystemHost connection.");
}

void TestSystemHostParentFirstDestruction() {
    EventLog events;
    using Host = SystemHost<SchedulerCommand>;
    auto parent = std::make_unique<Host>(
        "ParentFirst.Parent", ModuleHandle{});
    Host child("ParentFirst.Child", ModuleHandle{});
    auto prepared = child.PrepareConnect(*parent);
    Require(static_cast<bool>(prepared),
            "Could not prepare the parent-first SystemHost connection.");
    auto token = std::move(prepared).Value();

    parent.reset();
    Require(!token.IsValid() &&
                !child.CommitPreparedConnect(token),
            "Destroying a parent did not invalidate its staged child token.");

    Host replacement("ParentFirst.Replacement", ModuleHandle{});
    auto restaged = child.PrepareConnect(replacement);
    Require(static_cast<bool>(restaged),
            "A staged child retained its destroyed parent.");
    auto replacementToken = std::move(restaged).Value();
    Require(child.CommitPreparedConnect(replacementToken) &&
                child.Parent() == &replacement,
            "A staged child could not connect after parent destruction.");
    child.Disconnect();
}

void TestSystemHostParentFirstMultipleChildren() {
    EventLog events;
    using Host = SystemHost<SchedulerCommand>;
    auto parent = std::make_unique<Host>(
        "ParentFirst.Many.Parent", ModuleHandle{});
    Host first("ParentFirst.Many.First", ModuleHandle{});
    Host second("ParentFirst.Many.Second", ModuleHandle{});
    auto firstPrepared = first.PrepareConnect(*parent);
    auto secondPrepared = second.PrepareConnect(*parent);
    Require(firstPrepared && secondPrepared,
            "Could not stage multiple children for parent destruction.");
    auto firstToken = std::move(firstPrepared).Value();
    auto secondToken = std::move(secondPrepared).Value();

    parent.reset();
    Require(!firstToken.IsValid() && !secondToken.IsValid() &&
                !first.CommitPreparedConnect(firstToken) &&
                !second.CommitPreparedConnect(secondToken),
            "Parent destruction did not invalidate every staged child.");

    Host replacement(
        "ParentFirst.Many.Replacement", ModuleHandle{});
    auto firstRestaged = first.PrepareConnect(replacement);
    auto secondRestaged = second.PrepareConnect(replacement);
    Require(firstRestaged && secondRestaged,
            "Staged children retained a destroyed shared parent.");
    auto firstReplacement = std::move(firstRestaged).Value();
    auto secondReplacement = std::move(secondRestaged).Value();
    Require(first.CommitPreparedConnect(firstReplacement) &&
                second.CommitPreparedConnect(secondReplacement),
            "Restaged children did not preserve cumulative reservation capacity.");
    first.Disconnect();
    second.Disconnect();
}

void TestSystemHostParentFirstDestructionStress() {
    EventLog events;
    using Host = SystemHost<SchedulerCommand>;
    for (std::size_t iteration = 0; iteration < 256; ++iteration) {
        auto child = std::make_unique<Host>(
            "ParentFirst.Stress.Child", ModuleHandle{});
        auto parent = std::make_unique<Host>(
            "ParentFirst.Stress.Parent", ModuleHandle{});
        auto prepared = child->PrepareConnect(*parent);
        Require(static_cast<bool>(prepared),
                "Could not prepare a parent-first stress connection.");
        auto token = std::move(prepared).Value();

        parent.reset();
        Require(!token.IsValid() &&
                    !child->CommitPreparedConnect(token),
                "Parent-first stress left a live staged token.");
        token = SystemHostConnectionToken{};
        child.reset();
    }
}

void TestEpochPreparationHook() {
    Runtime runtime;
    struct Preparation final {
        std::size_t Calls = 0;
        bool Fail = false;
    } preparation;
    const auto hook = SchedulerEpochPreparationHook{
        &preparation,
        [](void* context) noexcept {
            auto& value = *static_cast<Preparation*>(context);
            ++value.Calls;
            return !value.Fail;
        },
    };
    const auto first = runtime.Scheduling.Run(3, hook);
    Require(first && first.Value().Epochs == 3 && preparation.Calls == 3,
            "The Scheduler did not invoke Epoch preparation once per Epoch.");
    const auto stateless = runtime.Scheduling.Run(
        1,
        SchedulerEpochPreparationHook{
            nullptr, [](void*) noexcept { return true; }});
    Require(static_cast<bool>(stateless),
            "The Scheduler rejected a stateless Epoch preparation hook.");
    const auto epochs = runtime.Scheduling.Snapshot().Epochs;
    preparation.Fail = true;
    const auto rejected = runtime.Scheduling.Run(1, hook);
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "scheduler.epoch_preparation_failed" &&
                runtime.Scheduling.Snapshot().Epochs == epochs,
            "A failed Epoch preparation entered execution.");
}

void TestEpochBoundaryDefersTopologyPreparation() {
    EventLog events;
    WorldManager worlds(events);
    Executor executor;
    Scheduler scheduler(executor, events);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
            "Could not configure the boundary side-effect fixture.");

    struct Boundary final {
        Scheduler* Scheduling = nullptr;
        bool Mutated = false;

        void Before() noexcept {
            if (Mutated) return;
            auto update = Scheduling->GetSystemHost().BeginUpdate();
            const auto declared = update.DeclareCheckPoint(
                CheckPointSpec{
                    .Point = CheckPoint::Named(
                        "test.boundary.deferred_topology")});
            if (declared && update.Commit()) Mutated = true;
        }
    } boundary{&scheduler};
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &boundary,
                    [](void* context) noexcept {
                        static_cast<Boundary*>(context)->Before();
                    },
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                })),
            "Could not install the boundary side-effect handler.");

    ScopedBoundarySideEffectProbe probe;
    const auto before = scheduler.Snapshot().GraphBuilds;
    auto run = scheduler.Run(2);
    const auto after = scheduler.Snapshot().GraphBuilds;
    Require(run && boundary.Mutated && after == before + 2 &&
                probe.Get().Builds == 2 &&
                !probe.Get().BuildInside && !probe.Get().EventInside,
            "EpochBoundary performed graph construction or EventLog emission.");

    worlds.UnbindSchedulerTopology(&scheduler);
}

void TestCommandPackageBuilderNodeIdentityIndex() {
    CommandPackageBuilder<SchedulerCommand> builder(1, 1);
    const ExecutionNodeId node{{1, 1, 1}, 0};
    Require(static_cast<bool>(builder.AddNode(node, SchedulerCommand{})),
            "The command package builder rejected a valid node identity.");
    const auto duplicate = builder.AddNode(node, SchedulerCommand{});
    Require(!duplicate &&
                duplicate.GetError().Code() ==
                    "system_host.duplicate_execution_node",
            "The command package node index changed duplicate identity semantics.");
}

std::atomic<bool> BuildTestBlocked{false};
std::atomic<unsigned> BuildTestEntered{0};
void BlockBuildForTest() noexcept {
    BuildTestEntered.fetch_add(1, std::memory_order_release);
    while (BuildTestBlocked.load(std::memory_order_acquire)) std::this_thread::yield();
}

void TestGraphBudgetOwnership(ExecutionMode mode = ExecutionMode::Parallel) {
    const SchedulerConfig budgetMode{.Mode = mode};
    const auto makePlan = [](std::uint64_t generation,
                             std::uint64_t revision) {
        CommandPackage<SchedulerCommand> commands;
        commands.SourceHost = 1;
        commands.SourceRevision = revision;
        const PlanUnitId id{
            MakeTypeId("test.scheduler.graph_budget"), 1, 1};
        const PlanUnitRevision unitRevision{revision};
        const ExecutionPlanVersion version{revision, revision, revision};
        const auto inputFingerprint = MakePlanUnitFingerprint(id, unitRevision, version, commands);
        auto unit = RuntimePlanUnit::Create(
            id,
            unitRevision,
            inputFingerprint,
            version,
            std::nullopt,
            std::move(commands));
        Require(static_cast<bool>(unit),
                "Could not create the graph budget plan unit.");
        RuntimePlanSnapshotBuilder builder;
        Require(static_cast<bool>(builder.AddUnit(unit.Value())),
                "Could not add the graph budget plan unit.");
        auto plan = builder.Finish(generation, version);
        Require(static_cast<bool>(plan),
                "Could not finish the graph budget plan.");
        return std::move(plan).Value();
    };
    const auto waitReady = [](Scheduler& scheduler,
                              ExecutionBuildTicket ticket) {
        for (std::size_t attempt = 0; attempt < 10000; ++attempt) {
            const auto status = scheduler.QueryBuild(ticket);
            if (status.State != ExecutionBuildState::Pending) return status;
            std::this_thread::yield();
        }
        return ExecutionBuildStatus{};
    };

    {
        // Each log owns fixed diagnostic rings (~3.5 MiB). Keep independent
        // cases off the shared Debug stack; emission remains allocation-free.
        auto eventsOwner = std::make_unique<EventLog>();
        auto& events = *eventsOwner;
        Executor executor;
        Scheduler scheduler(executor, events);
        constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
        int boundary = 0;
        Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({
            &boundary, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }})), "identity boundary policy failed");
        identity_test::Access::Seed(scheduler, maximum - 1);
        for (std::uint64_t generation = 1; generation != 3; ++generation) {
            auto ticket = scheduler.SubmitPlan(makePlan(generation, generation));
            Require(ticket && ticket.Value().RequestGeneration == maximum - 2 + generation &&
                        waitReady(scheduler, ticket.Value()).State == ExecutionBuildState::Ready,
                    "Last build identities did not compile.");
            {
                auto reservation = scheduler.ReservePublication(ticket.Value());
                Require(static_cast<bool>(reservation), "Last publication identity was rejected.");
            }
            if (generation == 2) {
                for (int repeat = 0; repeat != 2; ++repeat) {
                    auto rejected = scheduler.ReservePublication(ticket.Value());
                    Require(!rejected && rejected.GetError().Code() == "scheduler.publication_identity_exhausted",
                            "Exhausted publication identity revived.");
                }
            }
            scheduler.CancelBuild(ticket.Value());
        }
        for (int repeat = 0; repeat != 2; ++repeat) {
            auto rejected = scheduler.SubmitPlan(makePlan(3, 3));
            Require(!rejected && rejected.GetError().Code() == "scheduler.build_identity_exhausted",
                    "Exhausted build identity revived.");
        }
    }

    {
        auto eventsOwner = std::make_unique<EventLog>();
        auto& events = *eventsOwner;
        Executor executor;
        SchedulerConfig config;
        config.MaxConcurrentBuilds = 1; config.MaxQueuedBuilds = 1;
        Scheduler scheduler(executor, events, config);
        struct Unblock {
            ~Unblock() { BuildTestBlocked.store(false); scheduler_test::SetBuildStartedHook(nullptr); }
        } unblock;
        BuildTestEntered.store(0); BuildTestBlocked.store(true);
        scheduler_test::SetBuildStartedHook(&BlockBuildForTest);
        scheduler_test::FailNextBuildWorkerStart();
        auto failed = scheduler.SubmitPlan(makePlan(1, 1));
        Require(!failed && failed.GetError().Code() == "scheduler.plan_worker_start_failed" &&
                    scheduler.Snapshot().PendingBuilds == 0, "Worker start failure leaked admission.");
        scheduler_test::FailNextBuildRecordAllocation();
        auto allocationFailed = scheduler.SubmitPlan(makePlan(1, 1));
        Require(!allocationFailed && scheduler.Snapshot().PendingBuilds == 0,
                "Record allocation failure leaked queue capacity.");
        auto first = scheduler.SubmitPlan(makePlan(1, 1));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (BuildTestEntered.load() == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        Require(first && BuildTestEntered.load() == 1, "Bounded worker did not start.");
        auto queued = scheduler.SubmitPlan(makePlan(2, 2));
        auto rejected = scheduler.SubmitPlan(makePlan(3, 3));
        Require(queued && !rejected && rejected.GetError().Code() == "scheduler.build_queue_saturated",
                "Direct Submit did not reject saturation.");
        scheduler.CancelBuild(queued.Value());
        Require(scheduler.Snapshot().PendingBuilds == 0 &&
                    scheduler.QueryBuild(queued.Value()).State == ExecutionBuildState::Cancelled,
                "Queued cancel did not return capacity immediately.");
        auto retry = scheduler.SubmitPlan(makePlan(3, 3));
        Require(static_cast<bool>(retry), "Saturated submission could not retry after cancellation.");
        scheduler.CancelBuild(first.Value());
        BuildTestBlocked.store(false);
        Require(waitReady(scheduler, retry.Value()).State == ExecutionBuildState::Ready,
                "Queue did not progress after running cancellation.");
        scheduler.CancelBuild(retry.Value());
        const auto snapshot = scheduler.Snapshot();
        Require(snapshot.PeakActiveBuilds == 1 && snapshot.PeakPendingBuilds == 1 &&
                    snapshot.BuildThreads == 1 && snapshot.PendingBuilds == 0,
                "Scheduler exceeded its independent worker/queue bounds.");
    }

    {
        auto ledger = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(static_cast<bool>(ledger), "Shutdown budget fixture failed.");
        auto eventsOwner = std::make_unique<EventLog>();
        auto& events = *eventsOwner;
        Executor executor;
        SchedulerConfig config; config.MaxConcurrentBuilds = 1; config.MaxQueuedBuilds = 1;
        auto scheduler = std::make_unique<Scheduler>(executor, events, config, ledger.Value().get());
        struct Unblock {
            ~Unblock() { BuildTestBlocked.store(false); scheduler_test::SetBuildStartedHook(nullptr); }
        } unblock;
        BuildTestEntered.store(0); BuildTestBlocked.store(true);
        scheduler_test::SetBuildStartedHook(&BlockBuildForTest);
        auto first = scheduler->SubmitPlan(makePlan(1, 1));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (BuildTestEntered.load() == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        Require(first && BuildTestEntered.load() == 1, "Shutdown build did not start.");
        auto queued = scheduler->SubmitPlan(makePlan(2, 2));
        Require(static_cast<bool>(queued), "Shutdown queue fixture failed.");
        std::thread shutdown([&] { scheduler.reset(); });
        BuildTestBlocked.store(false);
        shutdown.join();
        Require(ledger.Value()->Snapshot().Global.ChargedBytes == 0 &&
                    ledger.Value()->Snapshot().Global.ReservedBytes == 0,
                "Shutdown left a build worker, queued plan or budget owner.");
    }

    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(created),
            "Could not create the Graph budget fixture.");
    auto budget = std::move(created).Value();
    const auto graphBudget = BudgetSubsystemIndex(BudgetSubsystem::Graph);
    auto eventsOwner = std::make_unique<EventLog>();
    auto& events = *eventsOwner;
    Executor executor;
    {
        Require(::setenv(
                    "TYE_TEST_SCHEDULER_BUILD_HISTORY_LIMIT", "2", 1) == 0,
                "Could not configure the graph budget history fixture.");
        Scheduler scheduler(executor, events, budgetMode, budget.get());
        int boundary = 0;
        Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                    SchedulerEpochBoundaryHandler{
                        &boundary,
                        [](void*) noexcept {},
                        [](void*) noexcept {},
                        {},
                        [](void*) noexcept { return true; },
                    })),
                "Could not install the graph budget publication boundary.");
        auto first = scheduler.SubmitPlan(makePlan(1, 1));
        Require(first &&
                    waitReady(scheduler, first.Value()).State ==
                        ExecutionBuildState::Ready,
                "The budgeted graph did not compile.");
        const auto candidateCharge =
            budget->Snapshot().Subsystems[graphBudget].ChargedBytes;
        Require(candidateCharge > 0,
                "A compiled candidate graph did not retain a budget charge.");
        Require(scheduler.QueuePublication(first.Value()) &&
                    scheduler.Run(1),
                "The budgeted graph did not publish.");
        scheduler.DrainRetiredPublications();
        const auto activeCharge =
            budget->Snapshot().Subsystems[graphBudget].ChargedBytes;

        for (std::uint64_t generation = 2; generation < 6; ++generation) {
            auto trimmed = scheduler.SubmitPlan(makePlan(generation, generation));
            Require(trimmed &&
                        waitReady(scheduler, trimmed.Value()).State ==
                            ExecutionBuildState::Ready,
                    "Could not create a build-history trimming candidate.");
            scheduler.CancelBuild(trimmed.Value());
            scheduler.DrainRetiredPublications();
        }
        Require(
            budget->Snapshot().Subsystems[graphBudget].ChargedBytes >=
                activeCharge,
            "Trimming Scheduler build history released the still-active publication budget.");
        const auto afterHistoryTrim = budget->Snapshot();
        Require(
            afterHistoryTrim.Subsystems[graphBudget]
                    .Values[BudgetValueKindIndex(BudgetValueKind::Estimated)]
                    .Sources >= 4,
            "The active publication view still depended on its trimmed build-history token.");

        auto second = scheduler.SubmitPlan(makePlan(6, 6));
        Require(second &&
                    waitReady(scheduler, second.Value()).State ==
                        ExecutionBuildState::Ready,
                "The replacement graph did not compile.");
        const auto peakCharge =
            budget->Snapshot().Subsystems[graphBudget].ChargedBytes;
        Require(peakCharge > candidateCharge,
                "Active and candidate graphs did not retain their peak charge.");
        scheduler.CancelBuild(second.Value());
        scheduler.DrainRetiredPublications();
        Require(budget->Snapshot().Subsystems[graphBudget].ChargedBytes > 0,
                "Cancelling a candidate released the active graph budget.");
    }
    Require(::unsetenv("TYE_TEST_SCHEDULER_BUILD_HISTORY_LIMIT") == 0,
            "Could not clear the graph budget history fixture.");
    Require(budget->Snapshot().Subsystems[graphBudget].ChargedBytes == 0,
            "Scheduler destruction did not release graph and history budgets.");

    auto rejectingConfig = BudgetLedgerConfig::Defaults();
    rejectingConfig.Subsystems[graphBudget] = {512, 1024, 2048};
    auto rejecting = BudgetLedger::Create(rejectingConfig);
    Require(static_cast<bool>(rejecting),
            "Could not create the rejecting Graph budget fixture.");
    Scheduler rejectedScheduler(
        executor, events, budgetMode, rejecting.Value().get());
    auto rejected = rejectedScheduler.SubmitPlan(makePlan(1, 1));
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "budget.admission_limit_exceeded" &&
                rejecting.Value()
                        ->Snapshot()
                        .Subsystems[graphBudget]
                        .ChargedBytes == 0,
            "Graph budget rejection created a Ticket or retained a partial charge.");

    {
        WorldManager worlds(events);
        Scheduler legacyScheduler(executor, events, budgetMode, budget.get());
        Require(legacyScheduler.RegisterRootSystemHost(
                    worlds.GetStaticSystemHost()) &&
                    legacyScheduler.RegisterScopeProvider(
                        worlds.ScopeProvider()) &&
                    worlds.BindSchedulerTopology(
                        legacyScheduler.TopologyCallbacks()),
                "Could not configure the legacy graph budget fixture.");
        auto update = legacyScheduler.GetSystemHost().BeginUpdate();
        Require(update.DeclareCheckPoint(CheckPointSpec{
                    .Point = CheckPoint::Named(
                        "test.scheduler.legacy_budget")}) &&
                    update.Commit() && legacyScheduler.Prepare() &&
                    budget->Snapshot()
                            .Subsystems[graphBudget]
                            .ChargedBytes > 0,
                "Legacy Scheduler::Prepare did not retain a graph budget charge.");
        worlds.UnbindSchedulerTopology(&legacyScheduler);
    }
    Require(budget->Snapshot().Subsystems[graphBudget].ChargedBytes == 0,
            "Destroying a legacy active graph did not release its budget charge.");

    WorldManager rejectedWorlds(events);
    Scheduler rejectedLegacy(
        executor, events, budgetMode, rejecting.Value().get());
    Require(rejectedLegacy.RegisterRootSystemHost(
                rejectedWorlds.GetStaticSystemHost()) &&
                rejectedLegacy.RegisterScopeProvider(
                    rejectedWorlds.ScopeProvider()) &&
                rejectedWorlds.BindSchedulerTopology(
                    rejectedLegacy.TopologyCallbacks()),
            "Could not configure the rejecting legacy graph fixture.");
    auto rejectedUpdate = rejectedLegacy.GetSystemHost().BeginUpdate();
    Require(rejectedUpdate.DeclareCheckPoint(CheckPointSpec{
                .Point = CheckPoint::Named(
                    "test.scheduler.legacy_budget_rejected")}) &&
                rejectedUpdate.Commit(),
            "Could not create the rejecting legacy topology.");
    const auto rejectedPrepare = rejectedLegacy.Prepare();
    Require(!rejectedPrepare &&
                rejectedPrepare.GetError().Code() ==
                    "budget.admission_limit_exceeded" &&
                rejecting.Value()
                        ->Snapshot()
                        .Subsystems[graphBudget]
                        .ChargedBytes == 0,
            "Legacy graph budget rejection retained a partial graph.");
    rejectedWorlds.UnbindSchedulerTopology(&rejectedLegacy);
}

std::atomic<std::size_t> PublicationStorageConstructions{0};
void ObservePublicationStorage() noexcept { ++PublicationStorageConstructions; }

class InitialBatchInterleave final {
    struct Probe final {
        explicit Probe(unsigned mode) : Mode(mode) {}
        template<class Predicate>
        bool Wait(std::unique_lock<std::mutex>& lock, Predicate predicate) {
            const bool reached = Condition.wait_for(lock, std::chrono::seconds(3), predicate);
            TimedOut = TimedOut || !reached;
            return reached;
        }
        unsigned Mode;
        bool Busy = false, TimedOut = false;
        std::string Reason;
        Scheduler* Owner = nullptr;
        ExecutionBuildTicket Ticket;
        std::mutex Mutex;
        std::condition_variable Condition;
        bool Drained = false, Locked = false, ReleaseDrain = false, ReleaseLocked = false;
        std::thread::id DrainingWorker;
    };
    std::shared_ptr<Probe> _probe;
public:
    explicit InitialBatchInterleave(unsigned mode) {
        if (!mode) return;
        _probe = std::make_shared<Probe>(mode);
        std::atomic_store(&Active, _probe);
        scheduler_test::SetBuildWorkerPhaseHook(&Worker);
        scheduler_test::SetInitialBatchPrepareHook(&Prepare);
    }
    ~InitialBatchInterleave() {
        if (!_probe) return;
        {
            std::lock_guard lock(_probe->Mutex);
            _probe->ReleaseDrain = _probe->ReleaseLocked = true;
        }
        _probe->Condition.notify_all();
        EndObservation();
    }
    void EndObservation() noexcept {
        if (!_probe) return;
        scheduler_test::SetBuildWorkerPhaseHook(nullptr);
        scheduler_test::SetInitialBatchPrepareHook(nullptr);
        std::atomic_store(&Active, std::shared_ptr<Probe>{});
    }
    bool WaitDrained() {
        std::unique_lock lock(_probe->Mutex);
        return _probe->Wait(lock, [&] { return _probe->Drained; });
    }
    bool Busy() const { return _probe->Busy; }
    bool TimedOut() const { return _probe->TimedOut; }
    const std::string& Reason() const { return _probe->Reason; }
    void SetOwner(Scheduler& owner) { if (_probe) _probe->Owner = &owner; }
    void SetTicket(ExecutionBuildTicket ticket) { _probe->Ticket = ticket; }
private:
    static void Worker(scheduler_test::BuildWorkerPhase phase) noexcept {
        const auto self = std::atomic_load(&Active);
        if (!self) return;
        std::unique_lock lock(self->Mutex);
        if (phase == scheduler_test::BuildWorkerPhase::AfterDrain) {
            self->DrainingWorker = std::this_thread::get_id();
            self->Drained = true;
            self->Condition.notify_all();
            self->Wait(lock, [&] { return self->ReleaseDrain; });
        } else if (self->Drained && !self->Locked &&
                   self->DrainingWorker == std::this_thread::get_id()) {
            self->Locked = true;
            self->Condition.notify_all();
            if (self->Mode == 1)
                self->Wait(lock, [&] { return self->ReleaseLocked; });
        }
    }
    static void Prepare(scheduler_test::InitialBatchPreparePhase phase,
                        bool busy, const char* reason) noexcept {
        const auto self = std::atomic_load(&Active);
        if (!self) return;
        if (phase == scheduler_test::InitialBatchPreparePhase::Before) {
            {
                std::unique_lock lock(self->Mutex);
                self->ReleaseDrain = true;
                self->Condition.notify_all();
                self->Wait(lock, [&] { return self->Locked; });
            }
            // In the control cell, taking the real registry lock proves that
            // the worker has released it into condition_variable::wait.
            if (self->Mode == 2) static_cast<void>(self->Owner->QueryBuild(self->Ticket));
        } else {
            std::lock_guard lock(self->Mutex);
            self->Busy = busy;
            self->Reason = reason;
            self->ReleaseLocked = true;
            self->Condition.notify_all();
        }
    }
    // A timed-out or throwing fixture releases its barriers; a callback already
    // entered retains only this test probe until the real Scheduler joins it.
    inline static std::shared_ptr<Probe> Active;
};

void TestActivePublicationBudgetSlotReuse(ExecutionMode mode = ExecutionMode::Parallel,
                                        bool rejectBeforeStorage = false,
                                        bool activeBaseline = false,
                                        unsigned diagnosticInterleave = 0) {
    std::array<std::shared_ptr<std::atomic<std::size_t>>, 4> callbackCounts;
    for (auto& counter : callbackCounts) counter = std::make_shared<std::atomic<std::size_t>>(0);
    const auto makePlan = [&](std::uint64_t generation,
                             std::uint64_t revision) {
        CommandPackage<SchedulerCommand> commands;
        commands.SourceHost = 1;
        commands.SourceRevision = revision;
        SchedulerCommand command;
        command.Instance = callbackCounts.at(revision);
        command.Invoke = [](void* instance, CommandRunContext&) noexcept {
            static_cast<std::atomic<std::size_t>*>(instance)->fetch_add(1);
            return CommandResult::Success();
        };
        commands.Nodes.push_back({{{1, 1, 1}, 0}, std::move(command), {}});
        const PlanUnitId id{
            MakeTypeId("test.scheduler.budget_slot_reuse"), 1, 1};
        const PlanUnitRevision unitRevision{revision};
        const ExecutionPlanVersion version{revision, revision, revision};
        const auto inputFingerprint = MakePlanUnitFingerprint(id, unitRevision, version, commands);
        auto unit = RuntimePlanUnit::Create(
            id,
            unitRevision,
            inputFingerprint,
            version,
            std::nullopt,
            std::move(commands));
        Require(static_cast<bool>(unit),
                "Could not create the publication slot-reuse unit.");
        RuntimePlanSnapshotBuilder builder;
        Require(static_cast<bool>(builder.AddUnit(unit.Value())),
                "Could not add the publication slot-reuse unit.");
        auto plan = builder.Finish(generation, version);
        Require(static_cast<bool>(plan),
                "Could not finish the publication slot-reuse plan.");
        return std::move(plan).Value();
    };
    const auto waitReady = [](Scheduler& scheduler,
                              ExecutionBuildTicket ticket) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        auto status = scheduler.QueryBuild(ticket);
        while (status.State == ExecutionBuildState::Pending &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            status = scheduler.QueryBuild(ticket);
        }
        return status;
    };

    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(created),
            "Could not create the slot-reuse budget fixture.");
    auto budget = std::move(created).Value();
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events, {.Mode = mode}, budget.get());
    int boundary = 0;
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &boundary,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                })),
            "Could not install the slot-reuse publication boundary.");

    const bool withActiveBaseline = activeBaseline || rejectBeforeStorage;
    if (withActiveBaseline) {
        InitialBatchInterleave interleave(diagnosticInterleave);
        interleave.SetOwner(scheduler);
        auto baseline = scheduler.SubmitPlan(makePlan(1, 1));
        Require(baseline && waitReady(scheduler, baseline.Value()).State == ExecutionBuildState::Ready &&
                scheduler.QueuePublication(baseline.Value()),
            "Could not publish the budget revalidation baseline.");
        if (diagnosticInterleave) {
            interleave.SetTicket(baseline.Value());
            Require(interleave.WaitDrained(), "The real build worker did not reach AfterDrain.");
        }
        auto baselineRun = scheduler.Run(1);
        const auto baselineStatus = scheduler.QueryBuild(baseline.Value());
        std::cerr << "budget baseline observation mode=" << unsigned(mode)
                  << " reject-before-storage=" << rejectBeforeStorage
                  << " active-baseline=" << activeBaseline
                  << " result=" << (baselineRun ? "success" : baselineRun.GetError().Code())
                  << " fatal=" << (baselineRun && baselineRun.Value().CoreFatal)
                  << " stop=" << (baselineRun ? unsigned(baselineRun.Value().StopReason) : 255u)
                  << " ticket=" << unsigned(baselineStatus.State)
                  << " ticket-failure=" << (baselineStatus.Failure ? baselineStatus.Failure->Code() : "none")
                  << " executed=" << (baselineRun ? baselineRun.Value().Executed : 0)
                  << " failed=" << (baselineRun ? baselineRun.Value().Failed : 0)
                  << " skipped=" << (baselineRun ? baselineRun.Value().Skipped : 0)
                  << " waiting=" << (baselineRun ? baselineRun.Value().Waiting : 0)
                  << " callbacks=" << callbackCounts[1]->load() << '\n';
        if (diagnosticInterleave) {
            std::cerr << "initial batch interleave=" << diagnosticInterleave
                      << " busy=" << interleave.Busy() << " reason=" << interleave.Reason()
                      << " timeout=" << interleave.TimedOut() << '\n';
            Require(!interleave.TimedOut(), "The deterministic initial batch interleave timed out.");
        }
        for (const auto& event : events.Reader().Snapshot().Events)
            std::cerr << "budget baseline event=" << event.Revision << ' '
                      << event.Code.View() << ' ' << event.Message.View() << '\n';
        if (diagnosticInterleave == 1) {
            Require(!baselineRun && baselineRun.GetError().Code() == "scheduler.boundary_publication_busy" &&
                        interleave.Busy() && interleave.Reason() == "lock-contended-pending" &&
                        baselineStatus.State == ExecutionBuildState::Queued && !baselineStatus.Failure &&
                        callbackCounts[1]->load() == 0,
                    "The fixed worker contention did not preserve the queued baseline without execution.");
        } else if (diagnosticInterleave == 2) {
            Require(baselineRun && !interleave.Busy() && interleave.Reason() == "not-busy",
                    "The idle-worker control unexpectedly deferred initial publication.");
        }
        interleave.EndObservation();
        // Ready/Queued does not promise immediate initial publication. The
        // frozen Run contract leaves the same ticket queued on exact Busy;
        // retry that ticket within a bounded fixture setup, before budget fill.
        const auto baselineDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        std::size_t baselineRetries = 0;
        while (!baselineRun && baselineRun.GetError().Code() == "scheduler.boundary_publication_busy" &&
               std::chrono::steady_clock::now() < baselineDeadline) {
            std::this_thread::yield();
            ++baselineRetries;
            baselineRun = scheduler.Run(1);
        }
        const auto finalBaseline = scheduler.QueryBuild(baseline.Value());
        std::cerr << "budget baseline final retries=" << baselineRetries
                  << " result=" << (baselineRun ? "success" : baselineRun.GetError().Code())
                  << " fatal=" << (baselineRun && baselineRun.Value().CoreFatal)
                  << " stop=" << (baselineRun ? unsigned(baselineRun.Value().StopReason) : 255u)
                  << " ticket=" << unsigned(finalBaseline.State)
                  << " ticket-failure=" << (finalBaseline.Failure ? finalBaseline.Failure->Code() : "none")
                  << " executed=" << (baselineRun ? baselineRun.Value().Executed : 0)
                  << " failed=" << (baselineRun ? baselineRun.Value().Failed : 0)
                  << " skipped=" << (baselineRun ? baselineRun.Value().Skipped : 0)
                  << " waiting=" << (baselineRun ? baselineRun.Value().Waiting : 0)
                  << " callbacks=" << callbackCounts[1]->load() << '\n';
        Require(baselineRun && !baselineRun.Value().CoreFatal &&
                    baselineRun.Value().StopReason == ExecutionStopReason::None &&
                    scheduler.QueryBuild(baseline.Value()).State == ExecutionBuildState::Published &&
                    callbackCounts[1]->load() == 1,
                "The budget baseline did not publish and execute normally.");
        if (diagnosticInterleave) return;
        scheduler.DrainRetiredPublications();
    }
    const auto captureActive = [&] {
        auto captured = scheduler.SnapshotActivePlanUnits();
        if (!withActiveBaseline && !captured &&
            captured.GetError().Code() == "scheduler.active_plan_unavailable")
            return std::vector<std::shared_ptr<const RuntimePlanUnit>>{};
        Require(captured.IsSuccess(), "Could not snapshot the active publication baseline.");
        return std::move(captured).Value();
    };
    const auto oldActive = captureActive();
    Require(oldActive.size() == (withActiveBaseline ? 1u : 0u), "Unexpected budget revalidation baseline.");
    auto first = scheduler.SubmitPlan(makePlan(2, 2));
    auto second = scheduler.SubmitPlan(makePlan(3, 3));
    Require(first && second &&
                waitReady(scheduler, first.Value()).State ==
                    ExecutionBuildState::Ready &&
                waitReady(scheduler, second.Value()).State ==
                    ExecutionBuildState::Ready &&
                scheduler.QueuePublication(first.Value()),
            "Could not queue the original publication before slot reuse.");

    struct StorageObserver final {
        StorageObserver() {
            PublicationStorageConstructions.store(0);
            scheduler_test::SetPublicationStorageHook(&ObservePublicationStorage);
        }
        ~StorageObserver() { scheduler_test::SetPublicationStorageHook(nullptr); }
    } observer;
    if (rejectBeforeStorage) {
        const auto graph = BudgetSubsystemIndex(BudgetSubsystem::Graph);
        const auto charged = budget->Snapshot().Subsystems[graph].ChargedBytes;
        auto filler = budget->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated,
            budget->Config().Subsystems[graph].AdmissionLimit - charged,
            budget->Config().GraphEstimateVersion,
            {MakeTypeId("test.publication.storage_budget"), 1, 1}});
        Require(filler.IsSuccess(), "Could not fill Graph admission before publication.");
        auto token = std::move(filler).Value();
        Require(token.Commit().IsSuccess(), "Could not retain Graph budget filler.");
        static_cast<void>(scheduler.Run(1));
        const auto rejected = scheduler.QueryBuild(first.Value());
        Require(rejected.State == ExecutionBuildState::Failed &&
                    rejected.Failure.has_value() &&
                    rejected.Failure->Code() == "budget.admission_limit_exceeded" &&
                    PublicationStorageConstructions.load() == 0 &&
                    captureActive() == oldActive,
                "Rejected publication constructed growing storage before admission.");
        token = {};
        Require(scheduler.QueuePublication(second.Value()).IsSuccess(), "Could not queue after budget refund.");
        auto recoveredRun = scheduler.Run(1);
        Require(recoveredRun && !recoveredRun.Value().CoreFatal &&
                    recoveredRun.Value().StopReason == ExecutionStopReason::None &&
                    scheduler.QueryBuild(second.Value()).State == ExecutionBuildState::Published &&
                    PublicationStorageConstructions.load() == 1 &&
                    captureActive() != oldActive,
                "Publication did not construct storage once after capacity returned.");
        scheduler.DrainRetiredPublications();
        return;
    }

    ScopedGraphBudgetAdmissionInterleave interleave;
    bool admissionReached = false;
    bool replacementQueued = false;
    std::string replacementQueueError;
    std::thread coordinator([&] {
        admissionReached = interleave.WaitFor(std::chrono::seconds(3));
        std::thread canceller;
        if (admissionReached && withActiveBaseline) {
            // Running cancellation retains the slot until the normal boundary
            // finalizes it. Do not wait for that boundary while pausing Reserve.
            scheduler.CancelBuild(first.Value());
        } else if (admissionReached) {
            canceller =
                std::thread([&] { scheduler.CancelBuild(first.Value()); });
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (scheduler.QueryBuild(first.Value()).State !=
                       ExecutionBuildState::Cancelled &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            while (scheduler.QueryBuild(first.Value()).State ==
                       ExecutionBuildState::Cancelled &&
                   std::chrono::steady_clock::now() < deadline) {
                auto queued = scheduler.QueuePublication(second.Value());
                replacementQueued = static_cast<bool>(queued);
                if (replacementQueued) break;
                replacementQueueError = queued.GetError().Code();
                if (replacementQueueError !=
                    "scheduler.publication_registry_busy") {
                    break;
                }
                std::this_thread::yield();
            }
        }
        interleave.Disable();
        interleave.Release();
        if (canceller.joinable()) canceller.join();
    });

    auto firstRun = scheduler.Run(1);
    coordinator.join();

    const auto replacementAfterFirstRun = scheduler.QueryBuild(second.Value());
    Require(PublicationStorageConstructions.load() == 0 &&
                captureActive() == oldActive,
            "Changed batch identity constructed growing storage after budget recheck.");
    const bool firstDeferredReplacement = withActiveBaseline
        ? firstRun.IsSuccess() && !firstRun.Value().CoreFatal &&
            firstRun.Value().StopReason == ExecutionStopReason::None &&
            callbackCounts[1]->load() == 2 &&
            replacementAfterFirstRun.State == ExecutionBuildState::Ready
        : !firstRun && firstRun.GetError().Code() ==
            "scheduler.boundary_publication_busy" &&
        replacementAfterFirstRun.State == ExecutionBuildState::Queued;
    if (withActiveBaseline) {
        auto queued = scheduler.QueuePublication(second.Value());
        replacementQueued = queued.IsSuccess();
        if (!queued) replacementQueueError = queued.GetError().Code();
    }
    auto secondRun = scheduler.Run(1);

    Require(admissionReached && replacementQueued &&
                firstDeferredReplacement && static_cast<bool>(secondRun) &&
                !secondRun.Value().CoreFatal && secondRun.Value().StopReason == ExecutionStopReason::None &&
                scheduler.QueryBuild(second.Value()).State ==
                    ExecutionBuildState::Published &&
                scheduler.QueryBuild(first.Value()).State ==
                    ExecutionBuildState::Cancelled,
            std::string(
                "A publication budget lock window allowed an old batch to consume a reused slot: reached=") +
                (admissionReached ? "1" : "0") +
                " queued=" + (replacementQueued ? "1" : "0") +
                " queue_error=" + replacementQueueError +
                " deferred=" + (firstDeferredReplacement ? "1" : "0") +
                " first_state=" +
                std::to_string(static_cast<int>(
                    scheduler.QueryBuild(first.Value()).State)) +
                " replacement_before=" +
                std::to_string(static_cast<int>(
                    replacementAfterFirstRun.State)) +
                " storage=" + std::to_string(PublicationStorageConstructions.load()) +
                " replacement_after=" +
                std::to_string(static_cast<int>(
                    scheduler.QueryBuild(second.Value()).State)));
    Require(PublicationStorageConstructions.load() == 1 && captureActive() != oldActive,
            "Replacement publication did not replace the retained old baseline exactly once.");
    scheduler.DrainRetiredPublications();
}

void TestRejectedBatchOwnerAfterBudgetCancellation(ExecutionMode mode) {
    EventLog events;
    Executor executor;
    auto madeBudget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(madeBudget.IsSuccess(), "Could not create the rejected-batch ledger.");
    auto budget = std::move(madeBudget).Value();
    std::atomic<std::size_t> baseRuns{0}, candidateRuns{0};
    struct Probe {
        Scheduler* Owner = nullptr;
        ExecutionBuildTicket Ticket;
        std::atomic<std::size_t> Cancels{0};
        std::atomic<bool> SawTerminal{false};
    } firstProbe, secondProbe;
    // Every callback/context outlives Scheduler, including assertion unwinding.
    Scheduler scheduler(executor, events, {.Mode = mode}, budget.get());
    int boundary = 0;
    Require(scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {},
        [](void*) noexcept {}, {}, [](void*) noexcept { return true; }}).IsSuccess(),
        "Could not install the rejected-batch boundary.");
    const auto unit = [&](std::uint64_t object, std::uint64_t revision,
                          std::atomic<std::size_t>& runs) {
        CommandPackage<SchedulerCommand> commands;
        commands.SourceHost = 8000 + object;
        commands.SourceRevision = revision;
        SchedulerCommand command;
        command.Instance = std::shared_ptr<void>(&runs, [](void*) noexcept {});
        command.Invoke = [](void* instance, CommandRunContext&) noexcept {
            ++*static_cast<std::atomic<std::size_t>*>(instance);
            return CommandResult::Success();
        };
        commands.Nodes.push_back({{{commands.SourceHost, 1, 1}, 0}, std::move(command), {}});
        const PlanUnitId id{MakeTypeId("test.scheduler.rejected_batch_owner"), 1, object};
        const PlanUnitRevision changed{revision};
        const ExecutionPlanVersion version{revision, revision, revision};
        const auto inputFingerprint = MakePlanUnitFingerprint(id, changed, version, commands);
        auto result = RuntimePlanUnit::Create(id, changed,
            inputFingerprint, version,
            std::nullopt, std::move(commands));
        Require(result.IsSuccess(), "Could not create a rejected-batch unit.");
        return result.Value();
    };
    const auto plan = [&](std::uint64_t generation, auto first, auto second) {
        RuntimePlanSnapshotBuilder builder;
        Require(builder.AddUnit(std::move(first)).IsSuccess() &&
            builder.AddUnit(std::move(second)).IsSuccess(), "Could not add rejected-batch units.");
        auto result = builder.Finish(generation, {generation, 1, 1});
        Require(result.IsSuccess(), "Could not finish a rejected-batch plan.");
        return result.Value();
    };
    const auto ready = [&](ExecutionBuildTicket ticket) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        auto state = scheduler.QueryBuild(ticket).State;
        while (state == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            state = scheduler.QueryBuild(ticket).State;
        }
        return state == ExecutionBuildState::Ready;
    };
    auto baseA = unit(1, 1, baseRuns), baseB = unit(2, 1, baseRuns);
    auto baseline = scheduler.SubmitPlan(plan(1, baseA, baseB));
    Require(baseline && ready(baseline.Value()) && scheduler.QueuePublication(baseline.Value()) &&
        scheduler.Run(1), "Could not publish the rejected-batch baseline.");
    scheduler.DrainRetiredPublications();
    const auto oldActive = scheduler.SnapshotActivePlanUnits();
    Require(oldActive.IsSuccess() && baseRuns == 2, "Rejected-batch baseline did not execute.");
    auto nextA = unit(1, 2, candidateRuns), nextB = unit(2, 2, candidateRuns);
    auto first = scheduler.SubmitPlan(plan(2, nextA, baseB));
    auto second = scheduler.SubmitPlan(plan(3, baseA, nextB));
    Require(first && second && ready(first.Value()) && ready(second.Value()),
        "Could not compile the independent rejected-batch candidates.");
    firstProbe.Owner = secondProbe.Owner = &scheduler;
    firstProbe.Ticket = first.Value();
    secondProbe.Ticket = second.Value();
    const auto hooks = [](Probe& probe) {
        ExecutionPublicationHooks result;
        result.Context = &probe;
        result.BeforeExecutionSwap = [](void*) noexcept {};
        result.AfterExecutionSwap = [](void*) noexcept {};
        result.TryClaimExecutionSwap = [](void*) noexcept { return true; };
        result.Cancel = [](void* context) noexcept {
            auto& value = *static_cast<Probe*>(context);
            // Reentry proves delivery happens after releasing the registry mutex.
            const auto state = value.Owner->QueryBuild(value.Ticket).State;
            value.SawTerminal = state == ExecutionBuildState::Failed || state == ExecutionBuildState::Cancelled;
            ++value.Cancels;
        };
        return result;
    };
    Require(scheduler.QueuePublication(first.Value(), hooks(firstProbe)) &&
        scheduler.QueuePublication(second.Value(), hooks(secondProbe)),
        "Could not queue the independent rejected-batch candidates.");

    struct FailProofOnce {
        FailProofOnce() { scheduler_test::SetFailNextPublicationMergeAllocation(true); }
        ~FailProofOnce() { scheduler_test::SetFailNextPublicationMergeAllocation(false); }
    } failProof;
    ScopedGraphBudgetAdmissionInterleave interleave;
    bool reached = false, failedProofObserved = false;
    std::jthread canceller([&] {
        reached = interleave.WaitFor(std::chrono::seconds(3));
        if (reached) {
            const auto a = scheduler.QueryBuild(first.Value());
            const auto b = scheduler.QueryBuild(second.Value());
            failedProofObserved = (a.State == ExecutionBuildState::Failed && a.Failure &&
                a.Failure->Code() == "scheduler.publication_merge_failed" && b.State == ExecutionBuildState::Queued) ||
                (b.State == ExecutionBuildState::Failed && b.Failure &&
                b.Failure->Code() == "scheduler.publication_merge_failed" && a.State == ExecutionBuildState::Queued);
            scheduler.CancelBuild(a.State == ExecutionBuildState::Queued ? first.Value() : second.Value());
        }
        interleave.Disable();
        interleave.Release();
    });
    auto ran = scheduler.Run(1);
    canceller.join();
    Require(reached && failedProofObserved && ran && !ran.Value().CoreFatal,
        "Rejected-batch proof/cancellation did not reach the original budget window.");
    // The selected candidate uses normal deferred cancellation retirement;
    // drain that original owner before checking both completed deliveries.
    scheduler.DrainRetiredPublications();
    Require(firstProbe.Cancels == 1 && secondProbe.Cancels == 1 &&
        firstProbe.SawTerminal && secondProbe.SawTerminal,
        "Failed merge owner callback was dropped during budget-window cancellation: first=" +
            std::to_string(firstProbe.Cancels.load()) + " second=" + std::to_string(secondProbe.Cancels.load()));
    const auto stillActive = scheduler.SnapshotActivePlanUnits();
    Require(stillActive && stillActive.Value() == oldActive.Value() && candidateRuns == 0 && baseRuns == 4,
        "An abandoned batch changed the active plan or executed rejected commands.");
    auto recovery = scheduler.SubmitPlan(plan(4, nextA, nextB));
    Require(recovery && ready(recovery.Value()) && scheduler.QueuePublication(recovery.Value()) &&
        scheduler.Run(1) && scheduler.QueryBuild(recovery.Value()).State == ExecutionBuildState::Published &&
        candidateRuns == 0 && baseRuns == 6,
        "Rejected-batch recovery did not publish after the final old Epoch.");
    Require(scheduler.Run(1) && candidateRuns == 2 && baseRuns == 6 &&
        firstProbe.Cancels == 1 && secondProbe.Cancels == 1,
        "Rejected-batch cleanup stranded a reservation or redelivered owner cancellation.");
    scheduler.DrainRetiredPublications();
}

void TestOneTbbVersionContract() {
    const auto compatible = executor_detail::ValidateOneTbbRuntimeVersion(
        executor_detail::RequiredOneTbbProductVersion,
        executor_detail::RequiredOneTbbInterfaceVersion,
        executor_detail::RequiredOneTbbProductVersion,
        executor_detail::RequiredOneTbbInterfaceVersion,
        "/runtime/libtbb.12");
    Require(static_cast<bool>(compatible),
            "Executor rejected its required oneTBB runtime version.");

    const auto incompatibleInterface =
        executor_detail::ValidateOneTbbRuntimeVersion(
            executor_detail::RequiredOneTbbProductVersion,
            executor_detail::RequiredOneTbbInterfaceVersion,
            executor_detail::RequiredOneTbbProductVersion,
            executor_detail::RequiredOneTbbInterfaceVersion - 10,
            "/runtime/libtbb.12");
    Require(!incompatibleInterface &&
                incompatibleInterface.GetError().Code() ==
                    "executor.onetbb_interface_mismatch" &&
                incompatibleInterface.GetError().Message().find("2023.1.0") !=
                    std::string::npos &&
                incompatibleInterface.GetError().Message().find("12190") !=
                    std::string::npos &&
                incompatibleInterface.GetError().Message().find("12180") !=
                    std::string::npos &&
                incompatibleInterface.GetError().Message().find(
                    "/runtime/libtbb.12") != std::string::npos,
            "Executor did not report the interface mismatch contract.");

    const auto incompatibleProduct =
        executor_detail::ValidateOneTbbRuntimeVersion(
            executor_detail::RequiredOneTbbProductVersion,
            executor_detail::RequiredOneTbbInterfaceVersion,
            "2024.0.0",
            executor_detail::RequiredOneTbbInterfaceVersion,
            "/runtime/libtbb.12");
    Require(!incompatibleProduct &&
                incompatibleProduct.GetError().Code() ==
                    "executor.onetbb_product_version_mismatch" &&
                incompatibleProduct.GetError().Message().find("2023.1.0") !=
                    std::string::npos &&
                incompatibleProduct.GetError().Message().find("2024.0.0") !=
                    std::string::npos &&
                incompatibleProduct.GetError().Message().find("12190") !=
                    std::string::npos &&
                incompatibleProduct.GetError().Message().find(
                    "/runtime/libtbb.12") != std::string::npos,
            "Executor did not report the product mismatch contract.");
}

}  // namespace

void TestStrictCompileOrder() {
    using namespace tye;
    Executor executor;
    CommandPackage<SchedulerCommand> package;
    const ExecutionNodeId low{{9, 1, 1}, 0}, high{{9, 8, 1}, 0}, expanded{{9, 8, 1}, 1};
    const auto add = [&](ExecutionNodeId id) {
        SchedulerCommand command;
        command.Instance = std::make_shared<int>(0);
        command.Invoke = [](void*, CommandRunContext&) noexcept { return CommandResult::Success(); };
        package.Nodes.push_back({id, command, {}});
    };
    add(low); add(expanded); add(high);
    package.Edges.push_back({high, low, ExecutionEdgeKind::Dependency});
    const ScopedCheckPoint point{9, 37};
    package.CheckPoints.push_back({point, "strict-checkpoint", {}, {}});
    package.Placements.push_back({{{low}, {low}}, {point}, {}});
    package.Placements.push_back({{{expanded}, {expanded}}, {}, {point}});
    const std::vector<ExecutionNodeId> expected{high, low, expanded};
    std::uint64_t chainFingerprint = 0;
    for (unsigned permutation = 0; permutation < 3; ++permutation) {
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, ExecutionMode::StrictStable);
        Require(graph && graph.Value().Mode() == ExecutionMode::StrictStable &&
            std::equal(graph.Value().StrictOrder().begin(), graph.Value().StrictOrder().end(), expected.begin(), expected.end()),
            "strict order ignored full identity, reverse-ID edge or CheckPoint");
        if (permutation == 0) chainFingerprint = graph.Value().OrderFingerprint();
        Require(chainFingerprint != 0 && graph.Value().OrderFingerprint() == chainFingerprint,
            "reordered input changed strict sequence fingerprint");
        std::rotate(package.Nodes.begin(), package.Nodes.begin()+1, package.Nodes.end());
    }
    auto parallel = executor.Compile(package, AmbiguousAccessPolicy::Reject);
    Require(parallel && parallel.Value().StrictOrder().empty() && parallel.Value().OrderFingerprint() == 0,
        "parallel compiled strict metadata");
    package.Nodes.push_back(package.Nodes.front());
    Require(!executor.Compile(package, AmbiguousAccessPolicy::Reject, false, ExecutionMode::StrictStable),
            "strict duplicate full node identity accepted");
    package.Nodes.pop_back();
    package.Nodes.front().Id = {};
    Require(!executor.Compile(package, AmbiguousAccessPolicy::Reject, false, ExecutionMode::StrictStable),
            "strict incomplete identity accepted");
    Require(!executor.Compile(package, AmbiguousAccessPolicy::Reject, false, static_cast<ExecutionMode>(255)),
            "unknown internal mode accepted");

    // Unlike the chain above, these frontiers distinguish full-key ordering
    // from a FIFO traversal of package insertion order.
    package = {};
    add(expanded); add(high); add(low);
    const auto verifyFrontier = [&](const std::vector<ExecutionNodeId>& order) {
        std::uint64_t fingerprint = 0;
        for (unsigned permutation = 0; permutation < 3; ++permutation) {
            auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, ExecutionMode::StrictStable);
            Require(graph && std::equal(graph.Value().StrictOrder().begin(), graph.Value().StrictOrder().end(),
                                       order.begin(), order.end()), "simultaneous ready identities were not ordered by full key");
            if (permutation == 0) fingerprint = graph.Value().OrderFingerprint();
            Require(graph.Value().OrderFingerprint() == fingerprint &&
                (order == expected || fingerprint != chainFingerprint), "strict order fingerprint ignored sequence or input normalization");
            std::rotate(package.Nodes.begin(), package.Nodes.begin()+1, package.Nodes.end());
            if (!package.CheckPoints.empty()) std::reverse(package.CheckPoints.begin(), package.CheckPoints.end());
        }
    };
    verifyFrontier({low, high, expanded});
    // Both anchors start ready. The smaller anchor releases the larger command;
    // command kind precedes anchor kind, so that command runs before anchor 2.
    const ScopedCheckPoint first{9, 11}, second{9, 12};
    package.CheckPoints.push_back({second, "second", {}, {}});
    package.CheckPoints.push_back({first, "first", {}, {}});
    package.Placements.push_back({{{high}, {high}}, {}, {first}});
    package.Placements.push_back({{{low}, {low}}, {}, {second}});
    package.Placements.push_back({{{expanded}, {expanded}}, {}, {second}});
    verifyFrontier({high, low, expanded});
}

void TestStrictDispatchOrder() {
    using namespace tye;
    struct TraceState {
        std::mutex Mutex;
        std::vector<int> Events;
        std::atomic<unsigned> Running{0}, Maximum{0};
    } traceState;
    struct Probe {
        TraceState* Trace;
        int Identity;
        std::thread::id* Observed;
    };
    Executor executor;
    ActiveExecutionSet execution;
    execution.PlanGeneration = 1;
    execution.Mode = ExecutionMode::StrictStable;
    auto& trace = traceState.Events;
    trace.reserve(32);
    std::thread::id schedulerThread;
    std::vector<ScopeExecutionEntry> scopes;
    for (std::uint64_t unitId : {3, 1, 2}) {
        CommandPackage<SchedulerCommand> package;
        package.SourceHost = 9;
        package.SourceRevision = 1;
        const SchedulerScopeId scope{unitId == 1 ? MakeTypeId("test.strict.static") : MakeTypeId("test.strict.world"), 1, unitId};
        scopes.push_back({scope, SchedulerScopeState::Runnable});
        SchedulerCommand command;
        command.Instance = std::make_shared<Probe>(Probe{&traceState, static_cast<int>(40 - unitId * 10),
            unitId == 1 ? &schedulerThread : nullptr});
        command.Affinity = unitId == 1 ? ExecutionAffinity::SchedulerThread : ExecutionAffinity::AnyWorker;
        command.Scopes.Add(scope);
        command.Invoke = [](void* data, CommandRunContext&) noexcept {
            auto& probe = *static_cast<Probe*>(data);
            const auto running = probe.Trace->Running.fetch_add(1) + 1;
            auto maximum = probe.Trace->Maximum.load();
            while (maximum < running && !probe.Trace->Maximum.compare_exchange_weak(maximum, running)) {}
            if (probe.Observed) *probe.Observed = std::this_thread::get_id();
            { std::lock_guard lock(probe.Trace->Mutex); probe.Trace->Events.push_back(probe.Identity); }
            { std::lock_guard lock(probe.Trace->Mutex); probe.Trace->Events.push_back(-probe.Identity); }
            probe.Trace->Running.fetch_sub(1);
            return CommandResult::Success();
        };
        package.Nodes.push_back({{{9, static_cast<std::uint32_t>(40-unitId*10), 1}, 0}, command, {}});
        const PlanUnitId identity{1, 1, unitId};
        auto unit = RuntimePlanUnit::Create(identity, {1}, MakePlanUnitFingerprint(identity, {1}, {1,1,1}, package),
            {1,1,1}, scope, package);
        Require(static_cast<bool>(unit), unit ? "" : "strict dispatch unit failed: " + std::string(unit.GetError().Code()));
        ExecutionPartitionPlan plan;
        plan.Id = {100-unitId}; plan.Fingerprint = {unitId}; plan.Mode = execution.Mode;
        plan.Units = {unit.Value()}; plan.Commands = std::move(package);
        auto compiled = executor.Compile(plan);
        Require(static_cast<bool>(compiled), "strict dispatch partition failed");
        execution.Partitions.push_back(compiled.Value());
    }
    Require(static_cast<bool>(executor.PrepareExecutionOrder(execution)), "strict set ordering failed");
    const auto fingerprint = execution.OrderFingerprint;
    std::reverse(execution.Partitions.begin(), execution.Partitions.end());
    Require(executor.PrepareExecutionOrder(execution).IsSuccess() && execution.OrderFingerprint == fingerprint,
        "partition insertion order changed strict fingerprint");
    for (unsigned epoch=0; epoch<3; ++epoch) {
        trace.clear();
        auto result = executor.Execute(execution, ScopeExecutionSnapshot{scopes});
        Require(!result.CoreFatal && result.Mode == ExecutionMode::StrictStable && result.OrderVersion == StrictOrderVersion &&
            result.OrderFingerprint == fingerprint && result.Executed == 3 && result.MaxParallelWidth == 1 && traceState.Maximum == 1 &&
            trace == std::vector<int>{30,-30,20,-20,10,-10} && schedulerThread == std::this_thread::get_id(),
            "strict callbacks did not follow full partition order, affinity or serial completion");
    }
    // Suspension removes only that callback, never introducing a dependency
    // between adjacent strict entries.
    scopes[2].State = SchedulerScopeState::Suspended;
    trace.clear();
    auto suspended = executor.Execute(execution, ScopeExecutionSnapshot{scopes});
    Require(!suspended.CoreFatal && suspended.Executed == 2 && suspended.Skipped == 1 &&
        trace == std::vector<int>{30,-30,10,-10}, "strict adjacency propagated scope suspension");
    for (const bool checkpointOnly : {false,true}) {
        CommandPackage<SchedulerCommand> package;
        if (checkpointOnly) package.CheckPoints.push_back({{1,1}, "empty-anchor", {}, {}});
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, ExecutionMode::StrictStable);
        Require(static_cast<bool>(graph), "empty strict graph compilation failed");
        auto report = executor.Execute(graph.Value(), ScopeExecutionSnapshot{});
        Require(!report.CoreFatal && report.Executed == 0, "empty strict graph waited on ordinary terminal");
    }
}

void TestStrictLinearPublicationSelection() {
    using namespace tye;
    Executor executor;
    for (const std::size_t count : {8u, 32u}) {
        std::vector<std::shared_ptr<CompiledExecutionPartition>> old, next, alternatives;
        const auto compile = [&](std::size_t i, bool replacement) {
            CommandPackage<SchedulerCommand> package;
            package.SourceHost = 9; package.SourceRevision = replacement ? 2 : 1;
            SchedulerCommand command;
            command.Instance = std::make_shared<int>(1);
            command.Invoke = [](void*, CommandRunContext&) noexcept { return CommandResult::Success(); };
            package.Nodes.push_back({{{9, static_cast<std::uint32_t>(i + 1 + (replacement ? 100 : 0)), 1}, 0}, command, {}});
            const PlanUnitId id{1, 1, i + 1};
            const PlanUnitRevision revision{replacement ? 2u : 1u};
            auto unit = RuntimePlanUnit::Create(id, revision, MakePlanUnitFingerprint(id, revision, {1,1,1}, package),
                {1,1,1}, std::nullopt, package);
            Require(unit.IsSuccess(), "linear selection unit failed");
            ExecutionPartitionPlan plan;
            plan.Id = {2 * i + 1 + replacement}; plan.Mode = ExecutionMode::StrictStable;
            plan.Fingerprint = {plan.Id.Value}; plan.Units = {unit.Value()}; plan.Commands = std::move(package);
            auto built = executor.Compile(plan);
            Require(built.IsSuccess(), "linear selection compile failed");
            return built.Value();
        };
        for (std::size_t i = 0; i < count; ++i) {
            old.push_back(compile(i, false)); next.push_back(compile(i, true));
            alternatives.push_back(next.back()); alternatives.push_back(old.back()); alternatives.push_back(old.back());
        }
        ActiveExecutionSet execution;
        execution.Mode = ExecutionMode::StrictStable;
        execution.Partitions = old;
        std::reverse(execution.Partitions.begin(), execution.Partitions.end());
        Require(executor.PreparePublicationOrder(execution, std::move(alternatives)).IsSuccess(), "linear mapping preparation failed");
        Require(execution.StrictDirectory.size() == 2 * count, "reference dedup lost distinct versions");
        for (std::size_t i = 0; i < count; ++i) {
            Require(executor.PreparePublicationChoice(execution, old[i].get(), 1, false) &&
                executor.PreparePublicationChoice(execution, next[i].get(), 1, true), "version choice mapping failed");
        }
        const auto* storage = execution.StrictOrder.data();
        Require(executor.SelectPublicationOrder(execution, 0) && execution.StrictOrder == old &&
            execution.StrictSelectionVisits == 2 * count && execution.StrictOrder.data() == storage,
            "rejected closure selection was not one allocation-free directory pass");
        execution.StrictOrder.clear();
        execution.Partitions = next;
        Require(executor.SelectPublicationOrder(execution, 1) && execution.StrictOrder == next &&
            execution.StrictSelectionVisits == 2 * count && execution.StrictOrder.data() == storage,
            "successful closure selection was not one allocation-free directory pass");
        execution.Partitions.push_back(next.front());
        Require(!executor.PrepareExecutionOrder(execution), "overlapping units passed sorted duplicate validation");
    }
}

struct CompileBudgetProbeState {
    BudgetLedger* Ledger = nullptr;
    BudgetReservation Filler;
    bool FillOnStart = false, FillAfterDomains = false, CloseOnFirst = false;
    std::uint64_t Headroom = 0, Initial = 0, Base = 0, Persistent = 0, Final = 0;
    unsigned Started = 0, Unique = 0, Duplicate = 0, Allocations = 0, Settled = 0, Aborted = 0;
    bool Invalid = false, CoexistingBuffers = false;
    std::uint64_t PairIndexBytes = 0;
    unsigned PairRefunds = 0;
    bool PairEdgeCoexistence = false, PairReleasedBeforeSettlement = false;
    bool DomainsDone = false;
    unsigned DomainAllocations = 0, DomainRefunds = 0, DomainReleases = 0, PostDomainAllocations = 0;
    std::uint64_t DomainBytes = 0;
};
CompileBudgetProbeState* CompileBudgetProbe = nullptr;
void ObserveCompileBudget(const graph_compile_test::BudgetObservation& value) noexcept {
    auto& state = *CompileBudgetProbe;
    using Phase = graph_compile_test::BudgetPhase;
    if (!value.Token) { state.Invalid = true; return; }
    const auto graph = BudgetSubsystemIndex(BudgetSubsystem::Graph);
    const auto fill = [&] {
        const auto charged = state.Ledger->Snapshot().Subsystems[graph].ChargedBytes;
        const auto limit = state.Ledger->Config().Subsystems[graph].AdmissionLimit;
        if (charged > limit || state.Headroom > limit - charged) { state.Invalid = true; return; }
        auto filler = state.Ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, limit - charged - state.Headroom,
            1, {MakeTypeId("test.compile.filler"), 1, 1}});
        if (!filler) { state.Invalid = true; return; }
        state.Filler = std::move(filler).Value();
        if (!state.Filler.Commit()) state.Invalid = true;
    };
    if (value.Phase == Phase::Started) {
        ++state.Started; state.Initial = value.Initial; state.Base = value.Base;
        state.DomainsDone = false;
        if (value.Token->State() != BudgetReservationState::Committed) state.Invalid = true;
        if (state.FillOnStart) fill();
    } else if (value.Phase == Phase::DomainsReleased) {
        ++state.DomainReleases; state.DomainsDone = true;
        if (value.Scratch != 0 || value.Persistent != 0 || value.Map != 0 ||
            value.Token->Bytes() != value.Initial) state.Invalid = true;
        if (state.FillAfterDomains) fill();
    } else if (value.Phase == Phase::UniqueEdge) {
        ++state.Unique;
        if (state.CloseOnFirst && state.Unique == 1) state.Ledger->CloseOrdinaryAdmission();
    } else if (value.Phase == Phase::DuplicateEdge) ++state.Duplicate;
    else if (value.Phase == Phase::Allocated) {
        ++state.Allocations;
        if (!state.DomainsDone) { ++state.DomainAllocations; state.DomainBytes = value.Allocation; }
        else ++state.PostDomainAllocations;
        state.CoexistingBuffers |= value.Scratch > value.Allocation;
        state.PairEdgeCoexistence |= state.DomainsDone && state.PairIndexBytes != 0 && value.Persistent != 0 &&
            value.Scratch >= 2 * state.PairIndexBytes + value.Allocation;
        if (value.Token->Bytes() < value.Base + std::max(value.Credit, value.Persistent + value.Map + value.Scratch))
            state.Invalid = true;
    } else if (value.Phase == Phase::Deallocated) {
        if (!state.DomainsDone) ++state.DomainRefunds;
        if (state.DomainsDone && state.PairIndexBytes != 0 && value.Allocation == state.PairIndexBytes) {
            ++state.PairRefunds;
            if (state.PairRefunds >= 2 && value.Scratch != 0 && value.Persistent != 0)
                state.PairReleasedBeforeSettlement = true;
        }
    } else if (value.Phase == Phase::Settled) {
        ++state.Settled; state.Final = value.Token->Bytes(); state.Persistent = value.Persistent;
        if (value.Map != 0 || value.Scratch != 0 || state.Final != value.Base + value.Persistent) state.Invalid = true;
    } else if (value.Phase == Phase::Aborted) {
        ++state.Aborted;
        if (value.Token->Bytes() != state.Initial || value.Scratch != 0) state.Invalid = true;
    }
}
struct ScopedCompileBudgetProbe {
    explicit ScopedCompileBudgetProbe(CompileBudgetProbeState& state) {
        CompileBudgetProbe = &state;
        graph_compile_test::SetBudgetObserver(&ObserveCompileBudget);
    }
    ~ScopedCompileBudgetProbe() {
        graph_compile_test::SetBudgetObserver(nullptr);
        CompileBudgetProbe = nullptr;
    }
};

CommandPackage<SchedulerCommand> MakeEdgeBudgetPackage(std::atomic<unsigned>& calls, bool generated,
                                                     std::size_t nodes = 2) {
    CommandPackage<SchedulerCommand> package;
    package.SourceHost = 982; package.SourceRevision = 1;
    for (std::size_t i = 0; i < nodes; ++i) {
        SchedulerCommand command;
        command.Instance = std::shared_ptr<void>(&calls, [](void*) {});
        command.Invoke = [](void* data, CommandRunContext&) noexcept {
            ++*static_cast<std::atomic<unsigned>*>(data); return CommandResult::Success();
        };
        package.Nodes.push_back({{{982, static_cast<std::uint32_t>(i + 1), 1}, 0}, std::move(command), {}});
    }
    if (generated) {
        const ScopedCheckPoint point{982, 1};
        package.CheckPoints.push_back({point, "budget-point", {}, {}});
        package.Placements.push_back({{{package.Nodes[0].Id}, {package.Nodes[0].Id}}, {point}, {}});
        package.Placements.push_back({{{package.Nodes[1].Id}, {package.Nodes[1].Id}}, {}, {point}});
    }
    return package;
}

// Each selector runs in its own process: exhaustion is permanent, including
// through the test seam. Never reset a production namespace for another test.
void TestBackendIdentityBoundary(std::string_view kind, ExecutionMode mode) {
    using Source = graph_compile_test::IdentitySource;
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    std::atomic<unsigned> calls{0};
    Executor executor;
    auto package = MakeEdgeBudgetPackage(calls, false);
    const auto compile = [&](Executor& owner) {
        return owner.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
    };
    auto oldGraph = compile(executor);
    Require(static_cast<bool>(oldGraph), "identity boundary original graph failed");
    const PlanUnitId unitId{1, 1, 1};
    auto unit = RuntimePlanUnit::Create(unitId, {1},
        MakePlanUnitFingerprint(unitId, {1}, {1,1,1}, package), {1,1,1}, {}, package);
    Require(static_cast<bool>(unit), "identity boundary unit failed");
    ExecutionPartitionPlan plan;
    plan.Id = {1}; plan.Fingerprint = {1}; plan.Mode = mode;
    plan.Units = {unit.Value()}; plan.Commands = package;
    auto partition = executor.Compile(plan);
    Require(static_cast<bool>(partition), "identity boundary partition failed");
    ActiveExecutionSet oldSet;
    oldSet.PlanGeneration = 1; oldSet.Mode = mode; oldSet.Partitions = {partition.Value()};
    Require(static_cast<bool>(executor.PrepareExecutionOrder(oldSet)), "identity boundary old set preparation failed");
    if (kind == "scheduler") {
        auto events = std::make_unique<EventLog>();
        Scheduler scheduler(executor, *events, SchedulerConfig{.Mode = mode});
        Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({&calls,
            [](void*) noexcept {}, [](void*) noexcept {}, {}, [](void*) noexcept { return true; }})),
            "identity boundary publication policy failed");
        const auto makePlan = [&](std::uint64_t generation) {
            auto changed = package;
            changed.SourceRevision = generation;
            const ExecutionPlanVersion version{generation,1,1};
            const auto inputFingerprint = MakePlanUnitFingerprint(unitId, {generation}, version, changed);
            auto source = RuntimePlanUnit::Create(unitId, {generation},
                inputFingerprint, version, {}, std::move(changed));
            Require(static_cast<bool>(source), "scheduler identity unit failed");
            RuntimePlanSnapshotBuilder builder;
            Require(static_cast<bool>(builder.AddUnit(source.Value())), "scheduler identity AddUnit failed");
            auto snapshot = builder.Finish(generation, version);
            Require(static_cast<bool>(snapshot), "scheduler identity snapshot failed");
            return snapshot.Value();
        };
        const auto wait = [&](ExecutionBuildTicket ticket) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            auto status = scheduler.QueryBuild(ticket);
            while (status.State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield(); status = scheduler.QueryBuild(ticket);
            }
            return status;
        };
        auto initial = scheduler.SubmitPlan(makePlan(1));
        Require(initial && wait(initial.Value()).State == ExecutionBuildState::Ready && scheduler.QueuePublication(initial.Value()),
            "scheduler identity baseline not ready");
        auto ran = scheduler.Run(1);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!ran && ran.GetError().Code() == "scheduler.boundary_publication_busy" && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield(); ran = scheduler.Run(1);
        }
        Require(ran && !ran.Value().CoreFatal && scheduler.QueryBuild(initial.Value()).State == ExecutionBuildState::Published,
            "scheduler identity baseline not published");
        const auto active = scheduler.SnapshotActivePlanUnits();
        Require(static_cast<bool>(active), "scheduler identity active snapshot failed");
        auto candidate = scheduler.SubmitPlan(makePlan(2));
        Require(candidate && wait(candidate.Value()).State == ExecutionBuildState::Ready, "scheduler identity candidate not ready");
        struct Probe { unsigned Commits = 0, Cancels = 0; } probe;
        ExecutionPublicationHooks hooks{&probe,
            [](void* p) noexcept { ++static_cast<Probe*>(p)->Commits; }, [](void*) noexcept {},
            [](void* p) noexcept { ++static_cast<Probe*>(p)->Cancels; }, {}, [](void*) noexcept { return true; }};
        Require(graph_compile_test::AdvanceIdentitySource(Source::ExecutionSet, 0) && scheduler.QueuePublication(candidate.Value(), hooks),
            "scheduler identity exhaustion queue failed");
        const auto before = calls.load();
        static_cast<void>(scheduler.Run(1));
        const auto failed = scheduler.QueryBuild(candidate.Value());
        Require(failed.State == ExecutionBuildState::Failed && failed.Failure &&
            failed.Failure->Code() == "executor.execution_identity_exhausted" && probe.Commits == 0 && probe.Cancels == 1 &&
            scheduler.SnapshotActivePlanUnits().Value() == active.Value(),
            "staged exhaustion committed, changed active plan, or lost original cause/once cancellation");
        auto continued = scheduler.Run(1);
        Require(continued && !continued.Value().CoreFatal && calls >= before + 2 && probe.Commits == 0 && probe.Cancels == 1,
            "staged exhaustion stranded old active execution or repeated cancellation");
        scheduler.DrainRetiredPublications();
    } else if (kind == "arena") {
        Require(graph_compile_test::AdvanceIdentitySource(Source::WorkerArena, max - 1), "arena seed failed");
        Executor penultimate, last;
        for (unsigned repeat = 0; repeat < 2; ++repeat) {
            bool rejected = false;
            try { Executor exhausted; }
            catch (const std::overflow_error& error) {
                rejected = std::string_view(error.what()) == "executor.worker_arena_identity_exhausted";
            }
            Require(rejected, "exhausted arena was constructed or exhaustion cause changed");
        }
        auto a = compile(penultimate), b = compile(last);
        Require(a && b && penultimate.Execute(a.Value(), {}).Executed == 2 &&
            last.Execute(b.Value(), {}).Executed == 2 && executor.Execute(oldGraph.Value(), {}).Executed == 2,
            "arena exhaustion stranded an existing executor");
        Require(!graph_compile_test::AdvanceIdentitySource(Source::WorkerArena, 1), "arena namespace reopened");
    } else if (kind == "epoch") {
        auto ledger = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(ledger && executor.StartExecutionTrace(*ledger.Value(), 128), "epoch trace setup failed");
        Require(graph_compile_test::AdvanceIdentitySource(Source::Epoch, max - 1), "epoch seed failed");
        Require(executor.Execute(oldGraph.Value(), {}).Executed == 2 &&
            executor.Execute(oldSet, {}).Executed == 2, "last two valid epochs did not run");
        for (unsigned repeat = 0; repeat < 2; ++repeat) {
            const auto report = executor.Execute(oldSet, {});
            Require(report.CoreFatal && report.StopReason == ExecutionStopReason::EpochIdentityExhausted &&
                report.Executed == 0 && report.Mode == mode && calls == 4 &&
                oldSet.CurrentOperation() == ActiveExecutionOperation::Idle,
                "epoch exhaustion ran a callback, lost mode/cause, or stranded the claim");
        }
        executor.StopExecutionTrace();
        auto trace = executor.ReadExecutionTrace();
        bool sawPrevious = false, sawLast = false;
        Require(static_cast<bool>(trace), "epoch trace read failed");
        for (const auto& event : trace.Value()->Records) if (event.HasEpoch) {
            Require(event.Epoch == max - 1 || event.Epoch == max, "epoch wrapped or issued a sentinel");
            sawPrevious |= event.Epoch == max - 1; sawLast |= event.Epoch == max;
        }
        Require(sawPrevious && sawLast && !graph_compile_test::AdvanceIdentitySource(Source::Epoch, 1),
            "MAX epoch was lost or exhausted source reopened");
    } else {
        Require(graph_compile_test::AdvanceIdentitySource(Source::ExecutionSet, max - 1), "execution seed failed");
        if (kind == "compile") {
            auto a = compile(executor), b = compile(executor);
            Require(a && b && a.Value().DiagnosticExecutionIdentity() == max - 1 &&
                b.Value().DiagnosticExecutionIdentity() == max, "compile lost last valid identities");
            Require(executor.Execute(a.Value(), {}).Executed == 2 && executor.Execute(b.Value(), {}).Executed == 2,
                "last compiled identities did not execute");
        } else {
            Require(kind == "prepare" || kind == "publication" || kind == "direct", "unknown identity boundary selector");
            for (const auto expected : {max - 1, max}) {
                ActiveExecutionSet execution;
                execution.PlanGeneration = 1; execution.Mode = mode; execution.Partitions = {partition.Value()};
                if (kind == "publication") {
                    Require(static_cast<bool>(executor.PreparePublicationOrder(execution, execution.Partitions)),
                        "publication rejected a last valid identity");
                    Require(executor.SelectPublicationOrder(execution, 0), "prepared publication selection failed");
                } else if (kind == "prepare") {
                    Require(static_cast<bool>(executor.PrepareExecutionOrder(execution)), "candidate preparation failed");
                } else if (mode == ExecutionMode::StrictStable) {
                    execution.StrictOrder = execution.Partitions;
                }
                Require(executor.Execute(execution, {}).Executed == 2 && execution.ExecutionIdentity == expected,
                    "prepared/direct identity was reallocated or did not execute");
            }
        }
        for (unsigned repeat = 0; repeat < 2; ++repeat) {
            auto graph = compile(executor);
            auto part = executor.Compile(plan);
            Require(!graph && graph.GetError().Code() == "executor.execution_identity_exhausted" &&
                !part && part.GetError().Code() == "executor.execution_identity_exhausted",
                "Compile returned a zero-identity graph or replaced exhaustion cause");
            ActiveExecutionSet candidate, staged, direct;
            for (auto* execution : {&candidate, &staged, &direct}) {
                execution->PlanGeneration = 1; execution->Mode = mode; execution->Partitions = {partition.Value()};
            }
            auto ready = executor.PrepareExecutionOrder(candidate);
            auto published = executor.PreparePublicationOrder(staged, staged.Partitions);
            Require(!ready && ready.GetError().Code() == "executor.execution_identity_exhausted" &&
                !published && published.GetError().Code() == "executor.execution_identity_exhausted" &&
                candidate.ExecutionIdentity == 0 && staged.ExecutionIdentity == 0,
                "candidate/staged preparation admitted an exhausted identity");
            const auto report = executor.Execute(direct, {});
            Require(report.CoreFatal && report.Executed == 0 &&
                report.StopReason == ExecutionStopReason::ExecutionIdentityExhausted &&
                direct.CurrentOperation() == ActiveExecutionOperation::Idle, "direct exhaustion lost cause/claim");
        }
        const auto before = calls.load();
        Require(executor.PrepareExecutionOrder(oldSet) && executor.Execute(oldSet, {}).Executed == 2 &&
            executor.Execute(oldGraph.Value(), {}).Executed == 2 && calls == before + 4,
            "identity exhaustion prevented an existing valid execution");
        auto quiesce = oldSet.PrepareAsyncQuiesce();
        Require(quiesce && oldSet.AbortAsyncQuiesce(quiesce.Value()) &&
            oldSet.PumpAsyncRetirement().RemainingBlockers == 0 && !graph_compile_test::AdvanceIdentitySource(Source::ExecutionSet, 1),
            "identity exhaustion blocked old cleanup or reopened the namespace");
    }
    std::cout << "identity-boundary " << kind << ' ' << (mode == ExecutionMode::Parallel ? "parallel" : "strict")
        << " callbacks=" << calls << " passed\n";
}

void TestDirectCompileBudget() {
    for (unsigned shape = 0; shape < 5; ++shape) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(static_cast<bool>(made), "direct compile ledger failed");
        auto ledger = std::move(made).Value();
        std::atomic<unsigned> calls{0};
        auto package = MakeEdgeBudgetPackage(calls, shape == 3, shape == 2 ? 33 : 2);
        if (shape < 2) for (unsigned repeat = 0; repeat < 128; ++repeat)
            package.Edges.push_back({package.Nodes[0].Id, package.Nodes[1].Id,
                repeat == 1 ? ExecutionEdgeKind::Dependency : ExecutionEdgeKind::Ordering});
        if (shape == 2) for (std::size_t i = 1; i < package.Nodes.size(); ++i)
            package.Edges.push_back({package.Nodes[i-1].Id, package.Nodes[i].Id, ExecutionEdgeKind::Ordering});
        if (shape == 4) package.Edges.push_back({package.Nodes[0].Id, package.Nodes[0].Id, ExecutionEdgeKind::Ordering});
        const auto initial = 65536 + 256 * package.Edges.size();
        auto reserved = ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, initial, 77, {MakeTypeId("test.compile.direct"), 1, 1}});
        Require(static_cast<bool>(reserved), "direct compile reserve failed");
        auto token = std::move(reserved).Value();
        Require(static_cast<bool>(token.Commit()), "direct compile commit failed");
        CompileBudgetProbeState state{ledger.get()};
        state.FillOnStart = shape == 0 || shape >= 3;
        state.CloseOnFirst = shape == 1;
        // Admit P+M, then reject the vector allocation, not the new-pair estimate.
        if (shape == 3) state.Headroom = 256 +
            ((sizeof(std::pair<const std::pair<std::size_t, std::size_t>, std::size_t>) +
              4 * sizeof(void*) + alignof(std::max_align_t) - 1) / alignof(std::max_align_t)) * alignof(std::max_align_t);
        Executor executor;
        {
            ScopedCompileBudgetProbe observer(state);
            auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, ExecutionMode::Parallel, &token);
            if (shape == 4) {
                Require(!compiled && compiled.GetError().Code() == "scheduler.invalid_graph_edge" &&
                    state.Unique == 0 && state.Allocations == 0 && state.Aborted == 1,
                    "full budget replaced original self-edge validation");
            } else if (shape == 3) {
                Require(!compiled && compiled.GetError().Code() == "budget.admission_limit_exceeded" &&
                    state.Aborted == 1 && state.Allocations == 0 && token.Bytes() == initial,
                    "vector allocation rejection lost budget error or rollback");
            } else {
                Require(compiled && state.Settled == 1 && !state.Invalid && token.Request().EstimateVersion == 77,
                    "compile budget settlement or configured label changed");
                Require(executor.Execute(compiled.Value(), ScopeExecutionSnapshot{}).Executed == package.Nodes.size(),
                    "budgeted graph callbacks failed");
                if (shape < 2) Require(state.Unique == 1 && state.Duplicate == 127 && state.Allocations == 1 &&
                    ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)].AdmissionRejections == 0,
                    "duplicate pair allocated/admitted while full or closed");
                else Require(state.CoexistingBuffers && state.Unique == 32 && state.Persistent == 32 * 256,
                    "vector old/new buffers or persistent unique edges not charged");
            }
        }
        Require(!state.Invalid, "compile accounting observation invalid");
        ledger->OpenOrdinaryAdmission(); state.Filler = {}; token = {};
        Require(ledger->Snapshot().Global.ChargedBytes == 0, "direct compile retained graph budget");
    }
}

CommandPackage<SchedulerCommand> MakeAccessBudgetPackage(std::atomic<unsigned>& calls, bool accesses,
                                                       std::size_t nodes = 2) {
    auto package = MakeEdgeBudgetPackage(calls, false, nodes);
    if (accesses) for (const auto& node : package.Nodes) package.Accesses.push_back({node.Id.Origin,
        {FakeAccessDomain, 982, 1, 0}, CommandAccessMode::Write, "pair-budget",
        {{node.Id}, {node.Id}}, 982, {}});
    return package;
}

struct DomainBaselineProbe {
    std::vector<ExecutionNodeId> Nodes;
    std::vector<std::vector<AsyncAccessPartition>> Expected;
    unsigned Calls = 0;
    bool Equal = true;
};
DomainBaselineProbe* DomainBaseline = nullptr;
void ObserveDomainBaseline(std::span<const ExecutionNodeId> nodes,
    std::span<const std::vector<AsyncAccessPartition>> domains) noexcept {
    auto& probe = *DomainBaseline;
    ++probe.Calls;
    if (nodes.size() != probe.Nodes.size() || domains.size() != probe.Expected.size()) {
        probe.Equal = false; return;
    }
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i] != probe.Nodes[i] || domains[i].size() != probe.Expected[i].size()) {
            probe.Equal = false; continue;
        }
        for (std::size_t j = 0; j < domains[i].size(); ++j) {
            const auto& actual = domains[i][j]; const auto& expected = probe.Expected[i][j];
            probe.Equal &= actual.Key == expected.Key && actual.Mode == expected.Mode &&
                actual.Begin == expected.Begin && actual.End == expected.End;
        }
    }
}
struct ScopedDomainBaseline {
    explicit ScopedDomainBaseline(DomainBaselineProbe& probe) {
        DomainBaseline = &probe;
        graph_compile_test::SetAccessDomainObserver(&ObserveDomainBaseline);
    }
    ~ScopedDomainBaseline() {
        graph_compile_test::SetAccessDomainObserver(nullptr); DomainBaseline = nullptr;
    }
};

void TestAccessDomainSemanticBaseline() {
    // Exact expected output fixed while production still uses per-node find_if.
    for (unsigned stage = 0; stage < 3; ++stage) {
        std::atomic<unsigned> calls{0};
        auto package = MakeEdgeBudgetPackage(calls, false, 2);
        for (std::size_t i = 0; i < 2; ++i) {
            auto node = package.Nodes[i]; node.Id.ExpansionIndex = 1;
            package.Nodes.push_back(std::move(node));
        }
        const CommandAccessKey base{FakeAccessDomain, 982, 5, 7};
        std::array<CommandAccessKey, 5> keys{base, base, base, base, base};
        ++keys[1].Domain; ++keys[2].Provider; ++keys[3].Object; ++keys[4].Type;
        const std::array<std::array<unsigned, 5>, 2> orders{{{4, 0, 3, 1, 2}, {1, 3, 0, 2, 4}}};
        const auto unknown = static_cast<CommandAccessMode>(2);
        const auto append = [&](std::size_t origin, unsigned key, CommandAccessMode mode) {
            package.Accesses.push_back({package.Nodes[origin].Id.Origin, keys[key], mode,
                "domain-reference", {}, 982, {}});
        };
        for (std::size_t j = 0; j < 5; ++j)
            for (std::size_t origin = 0; origin < 2; ++origin)
                append(origin, orders[origin][j], j == 0 ? unknown : CommandAccessMode::Read);
        for (std::size_t origin = 0; origin < 2; ++origin) {
            append(origin, orders[origin][0], CommandAccessMode::Read);
            if (stage >= 1) append(origin, orders[origin][0], CommandAccessMode::Write);
            if (stage >= 2) {
                append(origin, orders[origin][0], unknown);
                append(origin, orders[origin][0], CommandAccessMode::Read);
            }
        }
        // Stop after observing domains, before unrelated boundary/conflict validation.
        package.CheckPoints.push_back({});
        std::reverse(package.Nodes.begin(), package.Nodes.end());
        DomainBaselineProbe probe;
        for (const auto& node : package.Nodes) {
            probe.Nodes.push_back(node.Id);
            const auto origin = node.Id.Origin.Slot - 1;
            std::vector<AsyncAccessPartition> expected;
            for (std::size_t j = 0; j < 5; ++j) expected.push_back({keys[orders[origin][j]],
                j != 0 ? CommandAccessMode::Read : stage == 0 ? unknown : CommandAccessMode::Write,
                0, std::numeric_limits<std::uint64_t>::max()});
            probe.Expected.push_back(std::move(expected));
        }
        Executor executor;
        ScopedDomainBaseline observer(probe);
        auto result = executor.Compile(package, AmbiguousAccessPolicy::Reject);
        Require(!result && result.GetError().Code() == "scheduler.invalid_check_point" &&
            probe.Calls == 1 && probe.Equal, "exact per-Origin/Expansion domain sequence or Mode changed");
    }
}

void TestAccessPairBudget() {
    TestAccessDomainSemanticBaseline();
    for (unsigned shape = 0; shape < 3; ++shape) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(made.IsSuccess(), "domain ledger failed");
        auto ledger = std::move(made).Value();
        std::atomic<unsigned> calls{0};
        auto package = MakeAccessBudgetPackage(calls, shape != 2, 4);
        auto reserved = ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, 65536, 77, {MakeTypeId("test.compile.domain"), 1, 1}});
        Require(reserved.IsSuccess(), "domain reserve failed");
        auto token = std::move(reserved).Value();
        Require(token.Commit().IsSuccess(), "domain commit failed");
        CompileBudgetProbeState state{ledger.get()};
        state.FillOnStart = shape == 0;
        {
            Executor executor;
            ScopedCompileBudgetProbe observer(state);
            auto result = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize, false,
                ExecutionMode::Parallel, &token);
            if (shape == 0) Require(!result && result.GetError().Code() == "budget.admission_limit_exceeded" &&
                state.Allocations == 0 && state.DomainReleases == 0 && state.Aborted == 1 &&
                token.Bytes() == 65536 && !state.Invalid,
                "domain allocation rejection lost stage identity or original token");
            else {
                Require(result && state.DomainReleases == 1 && state.Settled == 1 && !state.Invalid &&
                    state.DomainAllocations == (shape == 1 ? 1u : 0u) &&
                    state.DomainRefunds == state.DomainAllocations &&
                    (shape != 1 || state.DomainBytes >= package.Accesses.size() * 2 * sizeof(std::size_t)),
                    "domain scratch charge, early release or empty input behavior changed");
                Require(executor.Execute(result.Value(), {}).Executed == 4 && calls == 4,
                    "domain budget graph callbacks failed");
            }
        }
        state.Filler = {}; token = {};
        Require(ledger->Snapshot().Global.ChargedBytes == 0, "domain reservation was retained");
    }
    for (const bool rejectSecond : {true, false}) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(made.IsSuccess(), "pair ledger failed");
        auto ledger = std::move(made).Value();
        std::atomic<unsigned> calls{0};
        auto package = MakeAccessBudgetPackage(calls, true, 4);
        auto reserved = ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, 65536, 77, {MakeTypeId("test.compile.pair"), 1, 1}});
        Require(reserved.IsSuccess(), "pair reserve failed");
        auto token = std::move(reserved).Value();
        Require(token.Commit().IsSuccess(), "pair commit failed");
        CompileBudgetProbeState state{ledger.get()};
        state.PairIndexBytes = 4 * sizeof(std::size_t);
        state.FillAfterDomains = rejectSecond; state.Headroom = state.PairIndexBytes;
        Executor executor;
        {
            ScopedCompileBudgetProbe observer(state);
            auto graph = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize, false,
                ExecutionMode::Parallel, &token);
            if (rejectSecond) Require(!graph && graph.GetError().Code() == "budget.admission_limit_exceeded" &&
                state.PostDomainAllocations == 1 && state.PairRefunds == 1 && state.Aborted == 1 &&
                state.DomainAllocations == 1 && state.DomainRefunds == 1 && state.DomainReleases == 1 &&
                token.Bytes() == 65536 && !state.Invalid,
                "second index rejection did not refund first index and restore Graph token");
            else {
                Require(graph && state.DomainAllocations == 1 && state.DomainRefunds == 1 &&
                    state.DomainReleases == 1 && state.PairEdgeCoexistence && state.PairRefunds == 2 &&
                    state.PairReleasedBeforeSettlement && state.Settled == 1 && !state.Invalid,
                    "pair indexes not charged with growing edges or not released at loop end");
                Require(executor.Execute(graph.Value(), {}).Executed == 4 && calls == 4,
                    "budgeted pair graph callbacks failed");
            }
        }
        state.Filler = {}; token = {};
        Require(ledger->Snapshot().Global.ChargedBytes == 0, "pair budget was retained");
    }
}

class EdgeBudgetHost final : public SchedulerSystemHost {
public:
    EdgeBudgetHost(std::atomic<unsigned>& calls) : SchedulerSystemHost("EdgeBudget", ModuleHandle{}), Calls(calls) {}
    bool Generated = false, Pairs = false;
protected:
    Result<void> TranslateLocal(HostBuildContext&, Builder& output) const override {
        return output.Merge(Pairs ? MakeAccessBudgetPackage(Calls, Generated) : MakeEdgeBudgetPackage(Calls, Generated));
    }
private:
    std::atomic<unsigned>& Calls;
};

void TestSchedulerCompileBudget() {
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
    const bool pairs = scenario != 0, domainFailure = scenario == 2;
    for (bool partition : {false, true}) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(static_cast<bool>(made), "scheduler compile ledger failed");
        auto ledger = std::move(made).Value();
        EventLog events; Executor executor;
        std::atomic<unsigned> calls{0};
        CompileBudgetProbeState observation{ledger.get()};
        {
            EdgeBudgetHost host(calls);
            host.Pairs = pairs;
            SchedulerConfig config;
            config.AccessPolicy = AmbiguousAccessPolicy::StableSerialize;
            Scheduler scheduler(executor, events, config, ledger.get());
            if (!partition) Require(static_cast<bool>(scheduler.RegisterRootSystemHost(host)), "budget host registration failed");
            int boundary = 0;
            Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({&boundary,
                [](void*) noexcept {}, [](void*) noexcept {}, {}, [](void*) noexcept { return true; }})), "budget boundary failed");
            const auto prepare = [&](std::uint64_t generation, bool generated) -> Result<void> {
                if (!partition) {
                    host.Generated = generated;
                    auto topology = scheduler.TopologyCallbacks();
                    return topology.Prepare(topology.Context);
                }
                auto package = pairs ? MakeAccessBudgetPackage(calls, generated) : MakeEdgeBudgetPackage(calls, generated);
                const PlanUnitId id{1, 1, 982};
                const ExecutionPlanVersion version{generation, generation, generation};
                const auto fingerprint = MakePlanUnitFingerprint(id, {generation}, version, package);
                auto unit = RuntimePlanUnit::Create(id, {generation},
                    fingerprint, version, std::nullopt, std::move(package));
                Require(static_cast<bool>(unit), "budget plan unit failed");
                RuntimePlanSnapshotBuilder builder;
                Require(static_cast<bool>(builder.AddUnit(unit.Value())), "budget plan add failed");
                auto plan = builder.Finish(generation, version);
                Require(static_cast<bool>(plan), "budget plan finish failed");
                auto ticket = scheduler.SubmitPlan(plan.Value());
                if (!ticket) return Result<void>::Failure(ticket.GetError());
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                auto status = scheduler.QueryBuild(ticket.Value());
                while (status.State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::yield(); status = scheduler.QueryBuild(ticket.Value());
                }
                if (status.Failure) return Result<void>::Failure(status.Failure->Code(), status.Failure->Message());
                Require(status.State == ExecutionBuildState::Ready, "compile budget candidate not ready");
                return scheduler.QueuePublication(ticket.Value());
            };
            const auto publish = [&] {
                if (!partition) { auto topology = scheduler.TopologyCallbacks(); topology.Commit(topology.Context); }
                Require(static_cast<bool>(scheduler.Run(1)), "compile budget publication failed");
                scheduler.DrainRetiredPublications();
            };
            Require(static_cast<bool>(prepare(1, false)), "old graph prepare failed");
            publish();
            Require(calls >= 2, "old graph callback did not execute");
            const auto baseline = ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)].ChargedBytes;
            observation.FillOnStart = !pairs || domainFailure;
            observation.FillAfterDomains = pairs && !domainFailure;
            if (pairs && !domainFailure) {
                observation.PairIndexBytes = 2 * sizeof(std::size_t);
                observation.Headroom = observation.PairIndexBytes;
            }
            {
                ScopedCompileBudgetProbe observer(observation);
                auto rejected = prepare(2, true);
                Require(!rejected && rejected.GetError().Code() == "budget.admission_limit_exceeded" &&
                    observation.Started == 1 && observation.Aborted == 1 && !observation.Invalid,
                    "Scheduler did not reject Compile growth after initial committed Reserve");
                if (pairs && !domainFailure) Require(observation.PostDomainAllocations == 1 &&
                    observation.PairRefunds == 1 && observation.DomainAllocations == 1 &&
                    observation.DomainRefunds == 1 && observation.DomainReleases == 1,
                    "Scheduler second pair index failure did not refund first after domain scratch release");
                if (domainFailure) Require(observation.Allocations == 0 && observation.DomainReleases == 0 &&
                    observation.PairRefunds == 0, "Scheduler domain index rejection reached the pair phase");
            }
            const auto before = calls.load();
            Require(scheduler.Run(1) && calls > before, "growth rejection stopped old active callbacks");
            observation.Filler = {};
            // QueryBuild can observe Failed before the worker unwinds its local
            // token. Wait boundedly for that refund, without ignoring retained
            // build-history metadata owned by a separate reservation.
            const auto refundDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            auto charge = ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)].ChargedBytes;
            while (charge >= baseline + observation.Initial && std::chrono::steady_clock::now() < refundDeadline) {
                std::this_thread::yield();
                charge = ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)].ChargedBytes;
            }
            Require(charge < baseline + observation.Initial, "failed compiled Graph reservation did not refund");
            observation.FillOnStart = false;
            observation.FillAfterDomains = false;
            {
                ScopedCompileBudgetProbe observer(observation);
                Require(static_cast<bool>(prepare(3, true)), "compile did not recover after filler release");
            }
            publish();
            Require(observation.Settled == 1 && observation.Persistent == (pairs ? 256u : 512u) && !observation.Invalid,
                "recovered Scheduler graph did not settle generated edges");
            if (!partition) Require(static_cast<bool>(scheduler.UnregisterRootSystemHost(host)), "budget host disconnect failed");
        }
        Require(ledger->Snapshot().Global.ChargedBytes == 0, "Scheduler graph retirement retained persistent budget");
    }
    }
}

void TestAccessPolicyContract() {
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(bool(made), "policy contract ledger failed");
        auto ledger = std::move(made).Value();
        auto reserved = ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, 512 * 1024, ledger->Config().GraphEstimateVersion,
            {MakeTypeId("test.scheduler.access_policy"), 1, 1}, 0, 0});
        Require(bool(reserved), "policy contract Graph reserve failed");
        auto token = std::move(reserved).Value();
        Require(bool(token.Commit()), "policy contract Graph commit failed");
        const auto bytes = token.Bytes();
        std::atomic<unsigned> calls{0};
        Executor executor;
        auto package = MakeEdgeBudgetPackage(calls, false);
        auto active = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
        Require(bool(active), "policy contract active graph failed");
        const PlanUnitId id{1, 1, 982};
        const ExecutionPlanVersion version{1, 1, 1};
        auto unit = RuntimePlanUnit::Create(id, {1}, MakePlanUnitFingerprint(id, {1}, version, package),
            version, {}, package);
        Require(bool(unit), "policy contract immutable unit failed");
        RuntimePlanSnapshotBuilder builder;
        Require(bool(builder.AddUnit(unit.Value())), "policy contract AddUnit failed");
        auto plan = builder.Finish(1, version);
        Require(bool(plan), "policy contract immutable snapshot failed");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value(),
            {AmbiguousAccessPolicy::Reject, Executor::TyeExecutionContractVersion, mode});
        Require(partitions && partitions.Value().size() == 1, "policy contract partition fixture failed");

        static std::atomic<unsigned> graphConstructions{0};
        graphConstructions = 0;
        graph_compile_test::SetLifetimeProbeFactory(+[]() -> std::shared_ptr<const void> {
            ++graphConstructions; return {};
        });
        struct Restore { ~Restore() { graph_compile_test::SetLifetimeProbeFactory(nullptr); } } restore;
        for (auto raw : {2u, 255u}) {
            const auto policy = static_cast<AmbiguousAccessPolicy>(raw);
            const auto callCount = calls.load();
            const auto before = ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)];
            auto refused = executor.Compile(package, policy, false, mode, &token);
            Require(!refused && refused.GetError().Code() == "scheduler.access_policy_invalid",
                "direct Compile must reject unknown access policy");
            auto partition = partitions.Value().front();
            partition.AccessPolicy = policy;
            auto refusedPartition = executor.Compile(partition, &token);
            Require(!refusedPartition && refusedPartition.GetError().Code() == "scheduler.access_policy_invalid",
                "partition Compile must reject unknown access policy");
            auto refusedPlan = RuntimePlanPartitioner::Build(*plan.Value(),
                {policy, Executor::TyeExecutionContractVersion, mode});
            Require(!refusedPlan && refusedPlan.GetError().Code() == "scheduler.access_policy_invalid",
                "immutable planning must retain its unknown-policy refusal");
            {
                EventLog events;
                SchedulerConfig config;
                config.AccessPolicy = policy; config.Mode = mode;
                config.MaxConcurrentBuilds = 1; config.MaxQueuedBuilds = 2;
                Scheduler scheduler(executor, events, config, ledger.get());
                const auto topology = scheduler.TopologyCallbacks();
                auto legacy = topology.Prepare(topology.Context);
                Require(!legacy && legacy.GetError().Code() == "scheduler.access_policy_invalid",
                    "legacy Scheduler must retain the shared Compile refusal");
                topology.Cancel(topology.Context);
                auto ticket = scheduler.SubmitPlan(plan.Value());
                Require(bool(ticket), "policy contract immutable submission failed");
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                auto status = scheduler.QueryBuild(ticket.Value());
                while (status.State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < until) {
                    std::this_thread::yield(); status = scheduler.QueryBuild(ticket.Value());
                }
                Require(status.State == ExecutionBuildState::Failed && status.Failure &&
                    status.Failure->Code() == "scheduler.access_policy_invalid",
                    "Scheduler worker must report the immutable unknown-policy failure");
                scheduler.CancelBuild(ticket.Value());
            }
            const auto after = ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)];
            Require(graphConstructions == 0 && calls == callCount && token.Bytes() == bytes &&
                token.State() == BudgetReservationState::Committed && before.ChargedBytes == after.ChargedBytes &&
                before.ReservedBytes == after.ReservedBytes,
                "unknown policy must allocate no graph, execute nothing, and preserve/refund the original Graph charge");
            const auto prior = calls.load();
            Require(executor.Execute(active.Value(), {}).Failed == 0 && calls == prior + package.Nodes.size(),
                "policy refusal must preserve the already compiled graph");
        }
        for (auto policy : {AmbiguousAccessPolicy::Reject, AmbiguousAccessPolicy::StableSerialize}) {
            auto recovered = executor.Compile(package, policy, false, mode, &token);
            Require(recovered && executor.Execute(recovered.Value(), {}).Failed == 0,
                "valid policy must compile and execute after repeated refusals");
        }
        auto recoveredPartition = executor.Compile(partitions.Value().front(), &token);
        Require(bool(recoveredPartition), "valid partition must compile after repeated policy refusals");
    }
}

// Fixed against the original global (left,right) loop before pair filtering.
void TestAccessPairSemanticBaseline() {
    Executor executor;
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        std::atomic<unsigned> calls{0};
        auto package = MakeEdgeBudgetPackage(calls, false, 3);
        const CommandAccessKey low{FakeAccessDomain, 982, 1, 0}, high{FakeAccessDomain, 982, 2, 0};
        const auto access = [&](std::size_t node, CommandAccessKey key, std::string name) {
            return CommandAccessBoundary{package.Nodes[node].Id.Origin, key, CommandAccessMode::Write,
                std::move(name), {{package.Nodes[node].Id}, {package.Nodes[node].Id}}, 982, {}};
        };
        // high's first left creates 1->2 and 2->3 before low asks about 1->3.
        // Processing sorted key groups instead would serialize low first (3 diagnostics).
        package.Accesses = {access(1, high, "high-2"), access(0, low, "low-1"),
                            access(0, high, "high-1"), access(2, high, "high-3"), access(2, low, "low-3")};
        auto reject = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(!reject && reject.GetError().Code() == "scheduler.ambiguous_access_order" &&
            reject.GetError().Message() == "Conflicting command accesses have no dependency or CheckPoint direction. Conflicting declarations: 'high-2' and 'high-1'.",
            "cross-key baseline first conflict changed");
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize, true, mode);
        Require(graph && graph.Value().Diagnostics().size() == 2, "cross-key global pair order changed");
        for (const auto& diagnostic : graph.Value().Diagnostics()) Require(
            diagnostic.Code() == "scheduler.access_stably_serialized" &&
            diagnostic.Message() == "Scheduler serialized an ambiguous conflicting command access.",
            "cross-key diagnostic content changed");
        if (mode == ExecutionMode::StrictStable) Require(
            graph.Value().OrderFingerprint() == 179195039031560502ull &&
            std::equal(graph.Value().StrictOrder().begin(), graph.Value().StrictOrder().end(),
                package.Nodes.begin(), package.Nodes.end(), [](auto id, const auto& node) { return id == node.Id; }),
            "cross-key final order/fingerprint changed");
        auto report = executor.Execute(graph.Value(), {});
        Require(!report.CoreFatal && report.Executed == 3 && report.Failed == 0 && calls == 3,
            "cross-key valid callbacks failed");

        // Every equality field matters. Skipped pairs must not inspect boundaries.
        for (unsigned field = 0; field < 4; ++field) {
            auto other = low;
            if (field == 0) ++other.Domain;
            if (field == 1) ++other.Provider;
            if (field == 2) ++other.Object;
            if (field == 3) ++other.Type;
            package.Accesses = {access(0, low, "first"), access(1, other, "second")};
            package.Accesses[0].Boundary = {};
            Require(executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode).IsSuccess(),
                "full key identity or skipped boundary changed");
        }
        package.Accesses = {access(0, low, "first"), access(1, low, "second")};
        for (auto& value : package.Accesses) { value.Mode = CommandAccessMode::Read; value.Boundary = {}; }
        Require(executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode).IsSuccess(),
            "read/read pair validated skipped boundary");
        package.Accesses[1].Command = package.Accesses[0].Command;
        package.Accesses[1].Mode = CommandAccessMode::Write;
        Require(executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode).IsSuccess(),
            "same-command pair validated skipped boundary");

        // Direct Compile's existing unknown-mode and zero-key behavior, valid storage only.
        package.Accesses = {access(0, {}, "first"), access(1, {}, "second")};
        package.Accesses[0].Mode = CommandAccessMode::Read;
        package.Accesses[1].Mode = static_cast<CommandAccessMode>(2);
        reject = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(!reject && reject.GetError().Code() == "scheduler.ambiguous_access_order",
            "unknown mode was filtered as read or key prevalidated");
        graph = executor.Compile(package, static_cast<AmbiguousAccessPolicy>(2), true, mode);
        Require(!graph && graph.GetError().Code() == "scheduler.access_policy_invalid",
            "unknown policy must be rejected under the approved access-policy contract");
        package.Accesses.push_back(package.Accesses[1]); // duplicate declaration, same Command skipped
        graph = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize, true, mode);
        Require(graph && graph.Value().Diagnostics().size() == 1, "duplicate access changed ordering");
        for (unsigned invalid = 0; invalid < 3; ++invalid) {
            package.Accesses = {access(0, low, "first"), access(1, low, "second"), access(2, high, "later")};
            auto& boundary = package.Accesses[0].Boundary;
            if (invalid == 0) boundary = {};
            if (invalid == 1) boundary.Entries[0] = {{982, 99, 1}, 0};
            if (invalid == 2) boundary.Exits[0] = {{982, 99, 1}, 0};
            package.Accesses[1].Boundary = {};
            reject = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
            const std::array<std::string_view, 3> messages{
                "A command access has an empty execution boundary.",
                "A command access entry references a missing node.",
                "A command access exit references a missing node."};
            Require(!reject && reject.GetError().Code() == "scheduler.invalid_access_boundary" &&
                reject.GetError().Message() == messages[invalid], "boundary first-error order changed");
        }
        // Fixed before pair-local boundary reuse: only the reverse direction exists.
        package = MakeEdgeBudgetPackage(calls, false, 2);
        package.Edges = {{package.Nodes[0].Id, package.Nodes[1].Id, ExecutionEdgeKind::Ordering}};
        package.Accesses = {access(1, low, "reverse-first"), access(0, low, "reverse-second")};
        graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(graph && graph.Value().Diagnostics().empty(), "existing reverse boundary path rejected");
        if (mode == ExecutionMode::StrictStable) Require(
            graph.Value().StrictOrder().size() == 2 && graph.Value().StrictOrder()[0] == package.Nodes[0].Id &&
            graph.Value().StrictOrder()[1] == package.Nodes[1].Id, "reverse boundary changed strict execution order");
        const auto before = calls.load();
        report = executor.Execute(graph.Value(), {});
        Require(!report.CoreFatal && report.Executed == 2 && report.Failed == 0 && calls == before + 2,
            "reverse boundary valid callbacks failed");
        package.Accesses[1].Boundary.Entries[0] = {{982, 99, 1}, 0};
        reject = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(!reject && reject.GetError().Code() == "scheduler.invalid_access_boundary" &&
            reject.GetError().Message() == "A command access entry references a missing node.",
            "second boundary error after successful first conversion changed");
    }
}

graph_compile_test::AccessPairObservation PairCounts;
unsigned PairNotifications = 0;
void ObserveAccessPairs(const graph_compile_test::AccessPairObservation& value) noexcept {
    PairCounts = value; ++PairNotifications;
}
void TestAccessPairFiltering() {
    Executor executor;
    std::atomic<unsigned> calls{0};
    auto package = MakeAccessBudgetPackage(calls, true, 64);
    for (std::size_t i = 0; i < package.Accesses.size(); ++i) {
        package.Accesses[i].Key.Object = i + 1;
        package.Accesses[i].Mode = CommandAccessMode::Read;
    }
    auto duplicate = package.Accesses.front(); duplicate.Mode = CommandAccessMode::Write;
    package.Accesses.push_back(duplicate);
    duplicate.Command = package.Nodes[1].Id.Origin;
    duplicate.Boundary = {{package.Nodes[1].Id}, {package.Nodes[1].Id}};
    package.Accesses.push_back(duplicate);
    graph_compile_test::SetAccessPairObserver(&ObserveAccessPairs);
    struct Restore { ~Restore() { graph_compile_test::SetAccessPairObserver(nullptr); } } restore;
    PairNotifications = 0;
    auto graph = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize);
    Require(graph && PairNotifications == 1 && PairCounts.Candidates == 3 && PairCounts.Conflicts == 2 &&
        PairCounts.BoundaryConversions == 4 && graph.Value().Diagnostics().size() == 1,
        "pair index visited unrelated keys, lost same-command filter or reused across pairs");
    for (auto& value : package.Accesses) value.Mode = CommandAccessMode::Read;
    graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
    Require(graph && PairNotifications == 2 && PairCounts.Candidates == 0 && PairCounts.Conflicts == 0 &&
        PairCounts.BoundaryConversions == 0,
        "all-read package enumerated pairs");
    package.Accesses[0].Command.Slot = 999;
    graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
    Require(!graph && graph.GetError().Code() == "scheduler.async_command_access_unbound",
        "all-read shortcut skipped origin binding validation");
    package.Accesses[0].Command = package.Nodes[0].Id.Origin;
    package.Edges = {{package.Nodes[0].Id, package.Nodes[1].Id, ExecutionEdgeKind::Ordering},
                     {package.Nodes[1].Id, package.Nodes[0].Id, ExecutionEdgeKind::Ordering}};
    graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
    Require(!graph && graph.GetError().Code() == "scheduler.command_cycle", "all-read shortcut skipped cycle validation");
    package = MakeAccessBudgetPackage(calls, true, 4);
    graph = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize);
    Require(graph && PairCounts.Candidates == 6 && PairCounts.Conflicts == 6 && PairCounts.BoundaryConversions == 12,
        "dense same-key pairs were incorrectly removed");
    for (unsigned direction = 0; direction < 3; ++direction) {
        package = MakeAccessBudgetPackage(calls, true);
        if (direction < 2) package.Edges.push_back({package.Nodes[direction].Id,
            package.Nodes[1 - direction].Id, ExecutionEdgeKind::Ordering});
        graph = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize);
        Require(graph && PairCounts.Conflicts == 1 && PairCounts.BoundaryConversions == 2 &&
            graph.Value().Diagnostics().size() == (direction == 2 ? 1u : 0u),
            "forward/reverse/serialization did not reuse exactly two boundary conversions");
    }
    package.Accesses[1].Boundary = {};
    graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
    Require(!graph && graph.GetError().Code() == "scheduler.invalid_access_boundary" &&
        PairCounts.BoundaryConversions == 2, "second boundary failure attempt count changed");
    package.Accesses[0].Boundary = {};
    graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
    Require(!graph && graph.GetError().Code() == "scheduler.invalid_access_boundary" &&
        PairCounts.BoundaryConversions == 1, "first boundary failure still converted second boundary");
}

std::size_t AccessPathQueries = 0, AccessPathEdges = 0, AccessPathTotal = 0;
void ObserveAccessPath(const graph_compile_test::PathQueryObservation& observation) noexcept {
    if (observation.Kind != graph_compile_test::PathQueryKind::Access) return;
    ++AccessPathQueries; AccessPathEdges += observation.EnumeratedEdges;
    AccessPathTotal = observation.TotalEdges;
}
void TestPathQueryBaseline() {
    TestAccessPairSemanticBaseline();
    TestAccessPairFiltering();
    Executor executor;
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        std::atomic<unsigned> calls{0};
        auto package = MakeEdgeBudgetPackage(calls, false, 3);
        const auto access = [&](std::size_t node, CommandBoundary boundary) {
            return CommandAccessBoundary{package.Nodes[node].Id.Origin,
                {FakeAccessDomain, 982, 1, 0}, CommandAccessMode::Write,
                "path-" + std::to_string(node + 1), std::move(boundary), 982, {}};
        };
        // [2,1,3]: create 1->2, then 2->3; last 1/3 must use that new path.
        for (auto node : {1u, 0u, 2u}) package.Accesses.push_back(access(node,
            {{package.Nodes[node].Id}, {package.Nodes[node].Id}}));
        auto rejected = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(!rejected && rejected.GetError().Code() == "scheduler.ambiguous_access_order" &&
            rejected.GetError().Message() == "Conflicting command accesses have no dependency or CheckPoint direction. Conflicting declarations: 'path-2' and 'path-1'.",
            "path baseline changed first ambiguous pair diagnostic");
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::StableSerialize, true, mode);
        Require(graph && graph.Value().Diagnostics().size() == 2, "later access pair ignored dynamically added path");
        for (const auto& diagnostic : graph.Value().Diagnostics()) Require(
            diagnostic.Code() == "scheduler.access_stably_serialized" &&
            diagnostic.Message() == "Scheduler serialized an ambiguous conflicting command access.",
            "path baseline diagnostic content changed");
        if (mode == ExecutionMode::StrictStable) {
            const auto order = graph.Value().StrictOrder();
            Require(order.size() == 3 && order[0] == package.Nodes[0].Id && order[1] == package.Nodes[1].Id &&
                order[2] == package.Nodes[2].Id, "dynamic paths changed strict order");
            Require(graph.Value().OrderFingerprint() == 179195039031560502ull,
                "path baseline fixed old fingerprint changed");
        }
        auto report = executor.Execute(graph.Value(), {});
        Require(!report.CoreFatal && report.Failed == 0 && report.Executed == 3 && calls == 3,
            "dynamic path graph did not execute all valid callbacks");

        package = MakeEdgeBudgetPackage(calls, false, 4);
        package.Accesses = {access(0, {{package.Nodes[0].Id}, {package.Nodes[0].Id, package.Nodes[1].Id}}),
                            access(2, {{package.Nodes[2].Id, package.Nodes[3].Id}, {package.Nodes[3].Id}})};
        for (auto pair : {std::pair{0u,3u}, {1u,2u}, {0u,2u}})
            package.Edges.push_back({package.Nodes[pair.first].Id, package.Nodes[pair.second].Id, ExecutionEdgeKind::Ordering});
        auto partial = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(!partial && partial.GetError().Code() == "scheduler.ambiguous_access_order" &&
            partial.GetError().Message() == "Conflicting command accesses have no dependency or CheckPoint direction. Conflicting declarations: 'path-1' and 'path-3'.",
            "partial boundary combination incorrectly counted as complete order");
        package.Edges.push_back({package.Nodes[1].Id, package.Nodes[3].Id, ExecutionEdgeKind::Ordering});
        auto complete = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(complete && complete.Value().Diagnostics().empty(), "all boundary combinations did not become reachable");
        const auto completeReport = executor.Execute(complete.Value(), {});
        Require(!completeReport.CoreFatal && completeReport.Executed == 4 && completeReport.Failed == 0,
            "complete boundary graph callbacks failed");

        package = MakeEdgeBudgetPackage(calls, false);
        package.Accesses = {access(0, {{package.Nodes[0].Id}, {package.Nodes[0].Id}}),
                            access(1, {{package.Nodes[0].Id}, {package.Nodes[0].Id}})};
        auto same = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(same && same.Value().Diagnostics().empty(), "source==target lost reflexive path");
        package.Accesses[1].Boundary = {{package.Nodes[1].Id}, {package.Nodes[1].Id}};
        package.Edges = {{package.Nodes[0].Id, package.Nodes[1].Id, ExecutionEdgeKind::Ordering},
                         {package.Nodes[1].Id, package.Nodes[0].Id, ExecutionEdgeKind::Ordering}};
        auto cycle = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(!cycle && cycle.GetError().Code() == "scheduler.command_cycle", "finite cyclic path query changed cycle rejection");
        // Never execute a cyclic graph.
    }
    std::atomic<unsigned> calls{0};
    auto sparse = MakeEdgeBudgetPackage(calls, false, 33);
    sparse.Edges.push_back({sparse.Nodes[0].Id, sparse.Nodes[2].Id, ExecutionEdgeKind::Ordering});
    sparse.Edges.push_back({sparse.Nodes[2].Id, sparse.Nodes[1].Id, ExecutionEdgeKind::Ordering});
    for (std::size_t node = 4; node < sparse.Nodes.size(); ++node)
        sparse.Edges.push_back({sparse.Nodes[node-1].Id, sparse.Nodes[node].Id, ExecutionEdgeKind::Ordering});
    for (std::size_t node : {0u, 1u}) sparse.Accesses.push_back({sparse.Nodes[node].Id.Origin,
        {FakeAccessDomain, 982, 1, 0}, CommandAccessMode::Write, "sparse-path",
        {{sparse.Nodes[node].Id}, {sparse.Nodes[node].Id}}, 982, {}});
    AccessPathQueries = AccessPathEdges = AccessPathTotal = 0;
    graph_compile_test::SetPathQueryObserver(&ObserveAccessPath);
    struct Restore { ~Restore() { graph_compile_test::SetPathQueryObserver(nullptr); } } restore;
    auto compiled = executor.Compile(sparse, AmbiguousAccessPolicy::Reject);
    Require(compiled && AccessPathQueries == 1 && AccessPathEdges == 2 && AccessPathTotal == 31,
        "Access path query enumerated unrelated graph edges");
}

struct GraphBudgetDestructionState {
    BudgetLedger* Ledger = nullptr;
    std::atomic<unsigned> Live{0}, Destroyed{0}, EarlyRefund{0};
};
GraphBudgetDestructionState* GraphDestructionState = nullptr;
struct LastGraphBudgetProbe {
    GraphBudgetDestructionState* State;
    explicit LastGraphBudgetProbe(GraphBudgetDestructionState* state) : State(state) { ++State->Live; }
    ~LastGraphBudgetProbe() {
        // Every small graph in this fixture has at least the 64 KiB base.
        // Count still-live graphs so a replacement cannot mask an early refund.
        const auto charged = State->Ledger->Snapshot().Subsystems[
            BudgetSubsystemIndex(BudgetSubsystem::Graph)].ChargedBytes;
        if (charged < std::uint64_t(State->Live.load()) * 65536) ++State->EarlyRefund;
        --State->Live;
        ++State->Destroyed;
    }
};
std::shared_ptr<const void> MakeLastGraphBudgetProbe() {
    return std::make_shared<LastGraphBudgetProbe>(GraphDestructionState);
}

void TestGraphBudgetDestructionOrder() {
    for (bool partition : {false, true}) {
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(static_cast<bool>(created), "graph destruction ledger failed");
        auto ledger = std::move(created).Value();
        GraphBudgetDestructionState state{ledger.get()};
        GraphDestructionState = &state;
        graph_compile_test::SetLifetimeProbeFactory(&MakeLastGraphBudgetProbe);
        struct Restore { ~Restore() { graph_compile_test::SetLifetimeProbeFactory(nullptr); GraphDestructionState = nullptr; } } restore;
        EventLog events; Executor executor;
        {
            Scheduler scheduler(executor, events, {}, ledger.get());
            if (!partition) {
                auto topology = scheduler.TopologyCallbacks();
                Require(static_cast<bool>(topology.Prepare(topology.Context)), "legacy candidate prepare failed");
                topology.Cancel(topology.Context);
                Require(state.Destroyed == 1 && state.Live == 0, "legacy candidate not destroyed");
                Require(static_cast<bool>(topology.Prepare(topology.Context)), "legacy active prepare failed");
                topology.Commit(topology.Context);
                Require(static_cast<bool>(topology.Prepare(topology.Context)), "legacy replacement prepare failed");
                topology.Commit(topology.Context);
                Require(state.Destroyed == 2 && state.Live == 1, "legacy replacement not retired");
            } else {
                // Transition from a legacy graph to a partition publication:
                // its graph/token retire through FinalizeBoundaryPublications.
                auto topology = scheduler.TopologyCallbacks();
                Require(static_cast<bool>(topology.Prepare(topology.Context)), "legacy-to-partition prepare failed");
                topology.Commit(topology.Context);
                int boundary = 0;
                Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({&boundary,
                    [](void*) noexcept {}, [](void*) noexcept {}, {}, [](void*) noexcept { return true; }})),
                    "partition boundary setup failed");
                for (std::uint64_t generation = 1; generation <= 3; ++generation) {
                    CommandPackage<SchedulerCommand> commands;
                    commands.SourceHost = 981; commands.SourceRevision = generation;
                    const PlanUnitId id{1, 1, 981};
                    const ExecutionPlanVersion version{generation, generation, generation};
                    auto unit = RuntimePlanUnit::Create(id, {generation},
                        MakePlanUnitFingerprint(id, {generation}, version, commands), version, std::nullopt, commands);
                    Require(static_cast<bool>(unit), "partition lifetime unit failed");
                    RuntimePlanSnapshotBuilder builder;
                    Require(static_cast<bool>(builder.AddUnit(unit.Value())), "partition lifetime add failed");
                    auto plan = builder.Finish(generation, version);
                    Require(static_cast<bool>(plan), "partition lifetime plan failed");
                    auto ticket = scheduler.SubmitPlan(plan.Value());
                    Require(static_cast<bool>(ticket), "partition lifetime submit failed");
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                    auto status = scheduler.QueryBuild(ticket.Value());
                    while (status.State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline) {
                        std::this_thread::yield(); status = scheduler.QueryBuild(ticket.Value());
                    }
                    Require(status.State == ExecutionBuildState::Ready, "partition lifetime build failed");
                    if (generation == 1) scheduler.CancelBuild(ticket.Value());
                    else Require(scheduler.QueuePublication(ticket.Value()) && scheduler.Run(1), "partition lifetime publish failed");
                    scheduler.DrainRetiredPublications();
                }
            }
        }
        Require(state.Destroyed >= 3 && state.Live == 0 && state.EarlyRefund == 0,
            "Graph budget refunded before last graph-owned object destruction");
        Require(ledger->Snapshot().Global.ChargedBytes == 0, "graph budget not refunded after graph destruction");
    }
}

// Recorded against the linear addEdge implementation before the index change.
void TestEdgeIndexSemanticBaseline() {
    Executor executor;
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        std::array<std::atomic<unsigned>, 4> calls{};
        struct Probe { std::atomic<unsigned>* Calls; bool Fail; };
        CommandPackage<SchedulerCommand> package;
        const std::array<ExecutionNodeId, 4> ids{{{{91, 1, 1}, 0}, {{91, 2, 1}, 0},
                                                {{91, 3, 1}, 0}, {{91, 4, 1}, 0}}};
        for (std::size_t i = 0; i < ids.size(); ++i) {
            SchedulerCommand command;
            command.Instance = std::make_shared<Probe>(Probe{&calls[i], i == 0});
            command.Invoke = [](void* value, CommandRunContext&) noexcept {
                auto& probe = *static_cast<Probe*>(value);
                ++*probe.Calls;
                return probe.Fail ? CommandResult::Failure(Severity::RecoverableError,
                    "test.edge_baseline_failure", "Expected predecessor failure.") : CommandResult::Success();
            };
            package.Nodes.push_back({ids[i], std::move(command), {}});
        }
        for (unsigned repeat = 0; repeat < 4; ++repeat) {
            package.Edges.push_back({ids[0], ids[1], repeat == 1 ?
                ExecutionEdgeKind::Dependency : ExecutionEdgeKind::Ordering});
            package.Edges.push_back({ids[0], ids[2], ExecutionEdgeKind::Ordering});
            package.Edges.push_back({ids[2], ids[3], ExecutionEdgeKind::Ordering});
        }
        const ScopedCheckPoint point{91, 10}, after{91, 11};
        package.CheckPoints.push_back({point, "first", {}, {}});
        package.CheckPoints.push_back({after, "after", {point}, {}});
        // Duplicate placements overlap explicit transitive ordering and each other.
        for (unsigned repeat = 0; repeat < 2; ++repeat) {
            package.Placements.push_back({{{ids[0]}, {ids[0]}}, {point}, {}});
            package.Placements.push_back({{{ids[2]}, {ids[2]}}, {}, {after}});
        }
        auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
        Require(static_cast<bool>(compiled), "edge semantic baseline did not compile");
        Require(compiled.Value().Diagnostics().empty(), "edge baseline gained diagnostics");
        if (mode == ExecutionMode::StrictStable) {
            Require(std::equal(compiled.Value().StrictOrder().begin(), compiled.Value().StrictOrder().end(),
                ids.begin(), ids.end()), "edge baseline strict identities changed");
            Require(compiled.Value().OrderFingerprint() == 6945860272012743200ull,
                "edge baseline fixed old-production fingerprint changed");
        } else Require(compiled.Value().OrderFingerprint() == 0, "parallel gained strict fingerprint");
        auto report = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{});
        Require(!report.CoreFatal && report.Failed == 1 && report.Skipped == 1 &&
            calls[0] == 1 && calls[1] == 0 && calls[2] == 1 && calls[3] == 1,
            "edge Kind upgrade or Ordering failure propagation changed");
        const auto reject = [&](std::string_view error) {
            auto result = executor.Compile(package, AmbiguousAccessPolicy::Reject, true, mode);
            Require(!result && result.GetError().Code() == error, "edge baseline rejection changed: " + std::string(error));
        };
        package.Edges.push_back({ids[0], ids[0], ExecutionEdgeKind::Ordering});
        reject("scheduler.invalid_graph_edge");
        package.Edges.back() = {ids[0], {{91, 99, 1}, 0}, ExecutionEdgeKind::Ordering};
        reject("scheduler.missing_execution_dependency");
        package.Edges.back() = {ids[3], ids[0], ExecutionEdgeKind::Ordering};
        reject("scheduler.command_cycle");
    }
}

void TestDiagnosticIdentityBoundary(std::string_view kind, ExecutionMode mode) {
    using Source = diagnostic_test::TraceIdentitySource;
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    constexpr std::size_t bytes = 1024 * 1024;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(made), "diagnostic identity ledger failed");
    auto ledger = std::move(made).Value();
    const auto charged = [&] { return ledger->Snapshot().Subsystems[
        BudgetSubsystemIndex(BudgetSubsystem::Diagnostic)].ChargedBytes; };
    {
        Executor executor;
        std::atomic<unsigned> calls{0};
        auto package = MakeEdgeBudgetPackage(calls, false);
        Require(static_cast<bool>(executor.ConfigureCompiledDiagnostics(*ledger, bytes)), "diagnostic identity pool failed");
        const auto compile = [&] { return executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode); };
        auto oldGraph = compile();
        Require(oldGraph && oldGraph.Value().DiagnosticGraph().Value, "diagnostic identity baseline graph failed");
        const auto old = oldGraph.Value().DiagnosticGraph();
        if (kind == "graph") {
            Require(diagnostic_test::AdvanceGraphIdentitySource(max - 1), "graph source injection failed");
            for (const auto expected : {max - 1, max}) {
                auto graph = compile();
                Require(graph && graph.Value().DiagnosticGraph().Graph == expected &&
                    graph.Value().DiagnosticGraph().Value &&
                    graph.Value().DiagnosticGraph().Value->Graph == expected,
                    "diagnostic graph skipped final identity");
                Require(executor.Execute(graph.Value(), {}).Executed == 2, "last diagnostic graph changed execution");
            }
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                auto graph = compile();
                Require(graph && graph.Value().DiagnosticGraph().Graph == 0 &&
                    !graph.Value().DiagnosticGraph().Value &&
                    graph.Value().DiagnosticGraph().Availability == GraphDiagnosticAvailability::Unavailable &&
                    std::string_view(graph.Value().DiagnosticGraph().Reason) == "diagnostic_identity_exhausted" &&
                    executor.Execute(graph.Value(), {}).Executed == 2,
                    "diagnostic exhaustion disturbed business graph or reused identity");
            }
            Require(!diagnostic_test::AdvanceGraphIdentitySource(1) &&
                !diagnostic_test::AdvanceGraphIdentitySource(max), "exhausted graph namespace reopened");
        } else if (kind == "window") {
            auto original = ExecutionTraceSession::Create(*ledger, 8, bytes);
            Require(static_cast<bool>(original), "original trace window failed");
            Require(diagnostic_test::AdvanceTraceIdentitySource(Source::Window, max - 1), "window source injection failed");
            for (const auto expected : {max - 1, max}) {
                auto session = ExecutionTraceSession::Create(*ledger, 8, bytes);
                Require(static_cast<bool>(session), "trace window skipped final identity");
                session.Value()->Stop();
                auto snapshot = session.Value()->Snapshot();
                Require(snapshot && snapshot.Value()->Window == expected && snapshot.Value()->Complete,
                    "last trace window not readable/complete");
            }
            const auto before = charged();
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                auto rejected = ExecutionTraceSession::Create(*ledger, 8, bytes);
                Require(!rejected && rejected.GetError().Code() == "diagnostic.trace_budget" && charged() == before,
                    "window exhaustion leaked storage or reused identity");
            }
            Require(!diagnostic_test::AdvanceTraceIdentitySource(Source::Window, 1) &&
                !diagnostic_test::AdvanceTraceIdentitySource(Source::Window, max), "exhausted window namespace reopened");
            original.Value()->Stop();
            auto retained = original.Value()->Snapshot();
            Require(retained && retained.Value()->Complete && retained.Value()->Window < max - 1,
                "window exhaustion invalidated original window");
        } else {
            Require(kind == "worker", "unknown diagnostic identity selector");
            auto session = ExecutionTraceSession::Create(*ledger, 8, bytes);
            Require(static_cast<bool>(session), "worker trace session failed");
            Require(session.Value()->EnterEpoch(), "worker metadata admission failed");
            session.Value()->RegisterGraph(old);
            session.Value()->LeaveEpoch();
            Require(diagnostic_test::AdvanceTraceIdentitySource(Source::Worker, max - 1), "worker source injection failed");
            ExecutionTraceRecord event;
            event.Graph = old.Graph;
            std::latch entered(2), resume(1);
            const auto write = [&] {
                session.Value()->Write(event);
                entered.count_down();
                resume.wait();
                session.Value()->Write(event);
            };
            std::thread first(write), second(write);
            entered.wait();
            std::thread rejected([&] { session.Value()->Write(event); });
            rejected.join();
            resume.count_down();
            first.join(); second.join();
            session.Value()->Stop();
            auto snapshot = session.Value()->Snapshot();
            Require(snapshot && snapshot.Value()->Records.size() == 4 && snapshot.Value()->Reserved == 5 &&
                snapshot.Value()->Dropped == 1 && snapshot.Value()->DropCountExact && !snapshot.Value()->Complete,
                "worker final identities lost or missing worker not reported");
            unsigned penultimate = 0, final = 0;
            for (const auto& record : snapshot.Value()->Records) {
                penultimate += record.Worker == max - 1;
                final += record.Worker == max;
            }
            Require(penultimate == 2 && final == 2 && snapshot.Value()->MetadataComplete,
                "worker identity reused or existing writer lost after exhaustion");
            Require(!diagnostic_test::AdvanceTraceIdentitySource(Source::Worker, 1) &&
                !diagnostic_test::AdvanceTraceIdentitySource(Source::Worker, max), "exhausted worker namespace reopened");
        }
        Require(old.Value->Graph == old.Graph && executor.Execute(oldGraph.Value(), {}).Executed == 2,
            "diagnostic exhaustion invalidated retained graph/business execution");
        executor.DisableCompiledDiagnostics();
        Require(charged() == bytes, "diagnostic pool refunded before retained graph died");
    }
    Require(charged() == 0, "diagnostic identity storage did not refund at final release");
    std::cout << "diagnostic-identity " << kind << ' ' << (mode == ExecutionMode::Parallel ? "parallel" : "strict")
        << " final_values=2 exhausted_sticky=1 business_preserved=1 final_bytes=" << charged() << '\n';
}

void TestCompiledDiagnostics() {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(made), "diagnostic ledger create failed");
    auto ledger = std::move(made).Value();
    const auto charged = [&] { return ledger->Snapshot().Subsystems[
        BudgetSubsystemIndex(BudgetSubsystem::Diagnostic)].ChargedBytes; };
    constexpr std::size_t capacity = 1024 * 1024;
    std::atomic<unsigned> calls{0};
    Executor executor;
    auto package = MakeEdgeBudgetPackage(calls, true, 4);
    // A fork/join around a CheckPoint; the scheduler-thread output is a bridge.
    package.Nodes[1].Command.Affinity = ExecutionAffinity::SchedulerThread;
    package.Edges.push_back({package.Nodes[0].Id, package.Nodes[2].Id, ExecutionEdgeKind::Ordering});
    package.Edges.push_back({package.Nodes[0].Id, package.Nodes[2].Id, ExecutionEdgeKind::Dependency});
    package.Edges.push_back({package.Nodes[1].Id, package.Nodes[3].Id, ExecutionEdgeKind::Ordering});
    package.Edges.push_back({package.Nodes[2].Id, package.Nodes[3].Id, ExecutionEdgeKind::Ordering});
    {
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
        Require(graph && graph.Value().DiagnosticGraph().Availability == GraphDiagnosticAvailability::Disabled &&
            !graph.Value().DiagnosticGraph().Value, "default compile captured diagnostics");
    }
    Require(static_cast<bool>(executor.ConfigureCompiledDiagnostics(*ledger, capacity)), "enable diagnostic pool failed");
    CompiledGraphDiagnosticView retained;
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
        Require(static_cast<bool>(graph), "diagnostic graph compile failed");
        auto view = graph.Value().DiagnosticGraph();
        Require(view.Availability == GraphDiagnosticAvailability::Available && view.Value && view.Graph != 0,
            "compiled graph diagnostic unavailable");
        const auto& data = *view.Value;
        Require(data.Graph == view.Graph && data.Mode == mode && data.LogicalEdges.size() == 5 &&
            data.BackendEdges.size() == 8 && data.Nodes.size() == (mode == ExecutionMode::Parallel ? 12 : 13),
            "actual compiled graph node/edge mapping mismatch");
        for (std::size_t i = 0; i < data.Nodes.size(); ++i)
            Require(data.Nodes[i].Id == i, "diagnostic node IDs not dense");
        Require(data.Nodes[4].Kind == GraphDiagnosticNodeKind::CheckPoint &&
            data.Nodes[4].CheckPoint == package.CheckPoints[0].Point &&
            data.Nodes[5].Kind == GraphDiagnosticNodeKind::Start &&
            data.Nodes[6].Kind == GraphDiagnosticNodeKind::Terminal &&
            data.Nodes[7].Kind == GraphDiagnosticNodeKind::SchedulerReady &&
            data.Nodes[11].Kind == GraphDiagnosticNodeKind::SchedulerBridge &&
            data.Nodes[11].Command == package.Nodes[1].Id, "backend mapping identity lost");
        const auto edge = [](const auto& edges, std::uint64_t from, std::uint64_t to) -> const GraphDiagnosticEdge* {
            for (const auto& value : edges) if (value.From == from && value.To == to) return &value;
            return nullptr;
        };
        const auto* declared = edge(data.LogicalEdges, 0, 2);
        Require(declared && declared->Kind == ExecutionEdgeKind::Dependency &&
            declared->Reasons == static_cast<std::uint32_t>(GraphDiagnosticEdgeReason::Declared),
            "deduplicated edge lost dependency or reason");
        Require(edge(data.BackendEdges, 8, 11) && edge(data.BackendEdges, 11, 10) &&
            !edge(data.BackendEdges, 1, 3) && edge(data.BackendEdges, 5, 7) && edge(data.BackendEdges, 10, 6),
            "backend endpoints not captured from actual make_edge path");
        Require(data.Commands.size() == 4 && data.Commands[0].BackendInput == 7 &&
            data.Commands[1].BackendInput == 8 && data.Commands[1].BackendOutput == 11,
            "logical-to-backend mapping absent");
        for (std::size_t i = 7; i < 12; ++i)
            Require(data.Nodes[i].ExecutedInMode == (mode == ExecutionMode::Parallel),
                "strict mode marked ordinary Ready/bridge as executing");
        if (mode == ExecutionMode::StrictStable) {
            Require(data.Commands[0].Dispatch == GraphDiagnosticDispatch::StrictDispatcher &&
                data.Commands[0].DispatchNode == 12 && data.Commands[0].HasDispatchNode &&
                data.Commands[1].Dispatch == GraphDiagnosticDispatch::SchedulerDirect && !data.Commands[1].HasDispatchNode,
                "strict worker/scheduler dispatch path conflated");
        } else Require(data.Commands[0].Dispatch == GraphDiagnosticDispatch::ReadyCallback &&
            data.Commands[0].DispatchNode == 7 && data.Commands[1].Dispatch == GraphDiagnosticDispatch::SchedulerQueue &&
            data.Commands[1].DispatchNode == 11, "parallel Ready/queue dispatch path conflated");
        Require(data.Nodes[4].ExecutedInMode == (mode == ExecutionMode::Parallel) &&
            data.Nodes[5].ExecutedInMode == (mode == ExecutionMode::Parallel), "strict mode invented ordinary execution");
        if (mode == ExecutionMode::StrictStable)
            Require(data.StrictOrder.size() == 4 && data.OrderFingerprint == graph.Value().OrderFingerprint() &&
                data.Nodes.back().Kind == GraphDiagnosticNodeKind::StrictDispatcher, "strict execution path missing");
        Require(executor.Execute(graph.Value(), ScopeExecutionSnapshot{}).Executed == 4,
            "capture changed graph execution");
        retained = std::move(view);
    }
    Require(charged() == capacity, "diagnostic storage charged to incorrect owner");
    executor.DisableCompiledDiagnostics();
    Require(charged() == capacity && retained.Value->LogicalEdges.size() == 5,
        "retirement/disable invalidated retained value or refunded too early");
    Require(static_cast<bool>(executor.ConfigureCompiledDiagnostics(*ledger, capacity)), "replace pool failed");
    Require(charged() == 2 * capacity, "replacement aliased old reservation");
    retained = {};
    Require(charged() == capacity, "last retained record did not return old pool budget");
    {
        auto conflict = MakeAccessBudgetPackage(calls, true);
        auto graph = executor.Compile(conflict, AmbiguousAccessPolicy::StableSerialize);
        Require(graph && graph.Value().DiagnosticGraph().Value &&
            graph.Value().DiagnosticGraph().Value->LogicalEdges.size() == 1 &&
            graph.Value().DiagnosticGraph().Value->LogicalEdges.front().Reasons ==
                static_cast<std::uint32_t>(GraphDiagnosticEdgeReason::AccessConflict), "generated conflict edge absent");
    }
    executor.DisableCompiledDiagnostics();
    Require(charged() == 0, "diagnostic reservation leaked");
    Require(static_cast<bool>(executor.ConfigureCompiledDiagnostics(*ledger, capacity)), "trigger capture setup failed");
    {
        ExecutionPartitionPlan plan;
        plan.Commands = MakeEdgeBudgetPackage(calls, true, 3);
        const auto point = plan.Commands.CheckPoints[0].Point;
        plan.Commands.Placements.push_back({{{plan.Commands.Nodes[2].Id}, {plan.Commands.Nodes[2].Id}}, {}, {point}});
        const PlanUnitId unitId{1, 1, 1};
        auto unit = RuntimePlanUnit::Create(unitId, {1}, MakePlanUnitFingerprint(unitId, {1}, {1, 1, 1}, plan.Commands),
            {1, 1, 1}, std::nullopt, plan.Commands);
        Require(static_cast<bool>(unit), "diagnostic trigger unit create failed");
        plan.Id = {1}; plan.Fingerprint = {1}; plan.Units = {unit.Value()};
        auto lifetime = std::make_shared<int>(1);
        for (std::uint32_t i = 0; i < 2; ++i) {
            AsyncTriggerBindingSpec spec;
            spec.Trigger = MakeTypeId("test.diagnostic.same_trigger"); spec.PlanGeneration = 7;
            spec.Owner = {{1, 1}, 1}; spec.World = WorldHandle{i + 1, 1};
            spec.Producer = plan.Commands.Nodes[0].Id; spec.ReleaseCheckPoint = point;
            spec.Targets.push_back({plan.Commands.Nodes[i + 1].Id, AsyncTargetActivationPolicy::ObserveTerminal});
            spec.CodeLifetime = lifetime;
            plan.AsyncTriggers.push_back(std::move(spec));
        }
        auto compiled = executor.Compile(plan);
        Require(static_cast<bool>(compiled), compiled ? "" : "same-type different-scope legal partition rejected: " + std::string(compiled.GetError().Code()));
        const auto view = compiled.Value()->DiagnosticGraph();
        Require(view.Value && view.Value->Triggers.size() == 2 &&
            view.Value->Triggers[0].Binding != view.Value->Triggers[1].Binding,
            "same Trigger type aliased different scope binding");
        for (std::size_t i = 0; i < 2; ++i) {
            auto actual = compiled.Value()->AsyncState()->QueryTrigger(view.Value->Triggers[i].Binding);
            Require(actual && actual.Value().World == plan.AsyncTriggers[i].World &&
                actual.Value().PlanGeneration == 7 && view.Value->Triggers[i].Scope == actual.Value().World,
                "exported binding does not identify registered scope");
        }
    }
    executor.DisableCompiledDiagnostics();
    const auto tiny = sizeof(GraphDiagnosticStorage) + 128;
    Require(static_cast<bool>(executor.ConfigureCompiledDiagnostics(*ledger, tiny)), "tiny pool setup failed");
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
        Require(graph && graph.Value().DiagnosticGraph().Availability == GraphDiagnosticAvailability::Unavailable &&
            !graph.Value().DiagnosticGraph().Value && executor.Execute(graph.Value(), ScopeExecutionSnapshot{}).Executed == 4,
            "diagnostic capacity failure changed business compilation/execution");
    }
    executor.DisableCompiledDiagnostics();
    Require(charged() == 0, "failed capture retained budget");
    // Failed quota request must not poison subsequent valid allocation.
    auto storage = GraphDiagnosticStorage::Create(*ledger, tiny + 64);
    Require(static_cast<bool>(storage), "direct diagnostic pool create failed");
    bool refused = false;
    try { (void)storage->allocate(65, alignof(std::max_align_t)); }
    catch (const std::bad_alloc&) { refused = true; }
    Require(refused, "diagnostic pool exceeded capacity");
    auto* block = storage->allocate(64, alignof(std::max_align_t));
    storage->deallocate(block, 64, alignof(std::max_align_t));
    storage.reset();
    Require(charged() == 0, "direct diagnostic pool refund failed");
}

void MeasureExecutionTrace() {
    // Small opt-in comparison, intentionally not a CTest or a soak workload.
    constexpr unsigned epochs = 256, warmup = 16, samples = 3;
    constexpr std::size_t capacity = 8192, poolBytes = 8u * 1024u * 1024u;
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        for (unsigned sample = 0; sample < samples; ++sample) {
            std::int64_t elapsed[2]{};
            for (unsigned run = 0; run < 2; ++run) {
                const bool enabled = (run + sample) % 2 != 0;
                auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
                Require(static_cast<bool>(made), "comparison ledger failed");
                auto ledger = std::move(made).Value();
                Executor executor;
                std::atomic<unsigned> calls{0};
                if (enabled) Require(static_cast<bool>(executor.ConfigureCompiledDiagnostics(*ledger, poolBytes)), "comparison metadata failed");
                auto package = MakeEdgeBudgetPackage(calls, true, 4);
                package.Nodes[1].Command.Affinity = ExecutionAffinity::SchedulerThread;
                auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
                Require(static_cast<bool>(graph), "comparison compile failed");
                for (unsigned epoch = 0; epoch < warmup; ++epoch)
                    Require(executor.Execute(graph.Value(), {}).Executed == 4, "comparison warmup failed");
                if (enabled) Require(static_cast<bool>(executor.StartExecutionTrace(*ledger, capacity, poolBytes)), "comparison trace start failed");
                const auto start = std::chrono::steady_clock::now();
                for (unsigned epoch = 0; epoch < epochs; ++epoch)
                    Require(executor.Execute(graph.Value(), {}).Executed == 4, "comparison execution failed");
                elapsed[enabled] = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
                if (enabled) executor.StopExecutionTrace();
                auto trace = executor.ReadExecutionTrace();
                Require(trace && (!enabled || (trace.Value() && trace.Value()->Complete)), "comparison evidence incomplete");
                std::cout << "trace-comparison mode=" << (mode == ExecutionMode::Parallel ? "parallel" : "strict")
                    << " sample=" << sample << " enabled=" << enabled << " commands=4 epochs=" << epochs
                    << " warmup=" << warmup << " nanoseconds=" << elapsed[enabled]
                    << " events=" << (trace.Value() ? trace.Value()->Records.size() : 0)
                    << " dropped=" << (trace.Value() ? trace.Value()->Dropped : 0)
                    << " slots=" << (enabled ? capacity : 0)
                    << " reserved_pool_bytes=" << (enabled ? 2 * poolBytes : 0) << '\n';
            }
            std::cout << "trace-comparison delta_ns_per_epoch=" << double(elapsed[1] - elapsed[0]) / epochs << '\n';
        }
    }
}

void TestExecutionTrace() {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(made), "trace ledger create failed");
    auto ledger = std::move(made).Value();
    Executor executor;
    std::atomic<unsigned> calls{0};
    Require(executor.ReadExecutionTrace() && !executor.ReadExecutionTrace().Value(), "trace was not disabled by default");
    Require(static_cast<bool>(executor.ConfigureCompiledDiagnostics(*ledger)), "trace metadata setup failed");
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        auto package = MakeEdgeBudgetPackage(calls, true);
        package.Nodes[1].Command.Affinity = ExecutionAffinity::SchedulerThread;
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
        Require(graph && executor.StartExecutionTrace(*ledger, 128), "trace start failed");
        for (unsigned i = 0; i < 3; ++i)
            Require(executor.Execute(graph.Value(), {}).Executed == 2, "trace changed business execution");
        auto open = executor.ReadExecutionTrace();
        Require(open && !open.Value()->Complete && !open.Value()->Closed, "open window reported complete");
        executor.StopExecutionTrace();
        auto read = executor.ReadExecutionTrace();
        Require(read && read.Value()->Complete && read.Value()->Graphs.size() == 1, "closed successful trace incomplete");
        std::size_t begins = 0, ends = 0, points = 0, starts = 0, strict = 0, ready = 0;
        std::uint64_t prior = 0;
        for (const auto& event : read.Value()->Records) {
            Require(event.Sequence > prior && event.Graph == graph.Value().DiagnosticGraph().Graph && event.Worker != 0 &&
                event.HasEpoch && event.Epoch != 0 && event.ExecutionSet != 0, "trace identity incomplete");
            prior = event.Sequence;
            begins += event.Kind == ExecutionTraceKind::CallbackBegin;
            ends += event.Kind == ExecutionTraceKind::CallbackEnd;
            points += event.Kind == ExecutionTraceKind::CheckPoint;
            starts += event.Kind == ExecutionTraceKind::Start;
            strict += event.Kind == ExecutionTraceKind::StrictDispatch;
            ready += event.Kind == ExecutionTraceKind::SchedulerReady;
            if (event.Kind == ExecutionTraceKind::CallbackEnd) Require(event.Succeeded, "successful callback marked failed");
        }
        Require(begins == 6 && ends == 6, "callback trace pairs missing");
        Require(mode == ExecutionMode::Parallel ? points == 3 && starts == 3 && ready == 6 && strict == 0
                                               : points == 0 && starts == 0 && ready == 0 && strict == 3,
            "trace invented execution on inactive backend nodes");
    }
    {
        auto package = MakeEdgeBudgetPackage(calls, false);
        package.Nodes[0].Command.Invoke = [](void*, CommandRunContext&) noexcept {
            return CommandResult::Failure(Severity::RecoverableError, "test.trace_failure", "expected failure");
        };
        package.Edges.push_back({package.Nodes[0].Id, package.Nodes[1].Id, ExecutionEdgeKind::Dependency});
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
        Require(graph && executor.StartExecutionTrace(*ledger, 64), "failure trace setup failed");
        auto executed = executor.Execute(graph.Value(), {});
        executor.StopExecutionTrace();
        auto read = executor.ReadExecutionTrace();
        Require(executed.Failed == 1 && executed.Skipped == 1 && read && read.Value()->Complete, "failure trace lost completeness");
        unsigned failed = 0, skipped = 0;
        for (const auto& event : read.Value()->Records) {
            failed += event.Kind == ExecutionTraceKind::CallbackEnd && !event.Succeeded;
            skipped += event.Kind == ExecutionTraceKind::Skipped && event.SkipReason == CommandSkipReason::DependencyFailed;
        }
        Require(failed == 1 && skipped == 1, "failure/skip trace conflated");
        Require(static_cast<bool>(executor.StartExecutionTrace(*ledger, 1)), "overflow window start failed");
        executor.Execute(graph.Value(), {}); executor.StopExecutionTrace();
        read = executor.ReadExecutionTrace();
        Require(read && read.Value()->Records.size() == 1 && read.Value()->Dropped > 0 && !read.Value()->Complete,
            "bounded drop-new trace overflow incorrectly complete");
    }
    {
        struct Barrier { std::mutex Mutex; std::condition_variable Condition; unsigned Entered = 0; bool Release = false; } barrier;
        auto package = MakeEdgeBudgetPackage(calls, false);
        for (auto& node : package.Nodes) {
            node.Command.Instance = std::shared_ptr<void>(&barrier, [](void*) {});
            node.Command.Invoke = [](void* data, CommandRunContext&) noexcept {
                auto& state = *static_cast<Barrier*>(data);
                std::unique_lock lock(state.Mutex); ++state.Entered; state.Condition.notify_all();
                state.Condition.wait(lock, [&] { return state.Release; });
                return CommandResult::Success();
            };
        }
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject);
        Require(graph && executor.StartExecutionTrace(*ledger, 64), "barrier trace setup failed");
        ExecutionReport report;
        std::thread runner([&] { report = executor.Execute(graph.Value(), {}); });
        bool both;
        { std::unique_lock lock(barrier.Mutex); both = barrier.Condition.wait_for(lock, std::chrono::seconds(5), [&] { return barrier.Entered == 2; }); }
        auto active = executor.ReadExecutionTrace();
        executor.StopExecutionTrace();
        auto closing = executor.ReadExecutionTrace();
        { std::lock_guard lock(barrier.Mutex); barrier.Release = true; } barrier.Condition.notify_all();
        runner.join();
        auto final = executor.ReadExecutionTrace();
        Require(both && report.Executed == 2 && active && active.Value()->EpochHolders == 1 && !active.Value()->Complete,
            "parallel barrier or Epoch holder accounting failed");
        Require(closing && closing.Value()->Closed && closing.Value()->Interrupted && !closing.Value()->Complete &&
            final && final.Value()->EpochHolders == 0 && !final.Value()->Complete,
            "stop during callback fabricated complete evidence");
        unsigned begins = 0, ends = 0;
        for (const auto& event : final.Value()->Records) {
            begins += event.Kind == ExecutionTraceKind::CallbackBegin;
            ends += event.Kind == ExecutionTraceKind::CallbackEnd;
        }
        Require(begins == 2 && ends == 0, "stop fabricated callback endings");
        Require(closing.Value()->Records.size() == final.Value()->Records.size(), "stopped window admitted new events");
    }
    executor.DisableCompiledDiagnostics();
    auto missing = executor.Compile(MakeEdgeBudgetPackage(calls, false), AmbiguousAccessPolicy::Reject);
    Require(missing && executor.StartExecutionTrace(*ledger, 64), "missing-metadata trace setup failed");
    executor.Execute(missing.Value(), {}); executor.StopExecutionTrace();
    auto missingRead = executor.ReadExecutionTrace();
    Require(missingRead && !missingRead.Value()->MetadataComplete && !missingRead.Value()->Complete &&
        missingRead.Value()->Graphs.front().Availability == GraphDiagnosticAvailability::Disabled,
        "missing compile metadata concealed by event completeness");
    // Consumer-side incomplete fragment: a missing Arm is not evidence that it
    // happened outside the window (it can also be a dropped in-window event).
    auto fragment = ExecutionTraceSession::Create(*ledger, 4);
    Require(static_cast<bool>(fragment), "trace fragment setup failed");
    ExecutionTraceRecord terminal;
    terminal.Kind = ExecutionTraceKind::TriggerTerminal; terminal.HasTrigger = true;
    terminal.Trigger.Binding = {0, 1, 1}; terminal.Trigger.Sequence = 1; terminal.Trigger.OriginEpoch = 2;
    fragment.Value()->Write(terminal);
    fragment.Value()->Stop();
    auto incomplete = fragment.Value()->Snapshot();
    Require(incomplete && incomplete.Value()->Occurrences.size() == 1 &&
        incomplete.Value()->Occurrences.front().StartCoverage == TraceStartCoverage::Unknown &&
        !incomplete.Value()->OccurrencesComplete && !incomplete.Value()->MetadataComplete,
        "missing Arm fabricated outside-window causality or missing graph completeness");
}

void TestWorldModuleModeValidation() {
    using namespace tye;
    unsigned checked = 0, acceptedCreate = 0, acceptedSet = 0, firstAccepted = 0;
    {
        EventLog events; WorldManager worlds(events);
        auto resident = worlds.CreateWorld("Mode resident", ValidationMode::Safe);
        auto staged = worlds.CreateStagedWorld("Mode staged", ValidationMode::Debug);
        Require(resident && staged && worlds.GetModuleMode(resident.Value()) == WorldModuleMode::Manual &&
            worlds.GetModuleMode(staged.Value()) == WorldModuleMode::Manual &&
            worlds.Get(staged.Value())->State == WorldState::Paused && worlds.Get(staged.Value())->ActivationStaged,
            "Manual/staged World mode setup failed");
        for (unsigned value = 0; value != 256; ++value) {
            const auto mode = static_cast<WorldModuleMode>(value);
            const auto count = worlds.DiagnosticSnapshot().Worlds.size();
            const auto rootRevision = worlds.GetStaticSystemHost().Revision();
            const auto scope = worlds.ScopeOf(resident.Value());
            const auto bindingRevision = worlds.Get(resident.Value())->BindingRevision;
            const auto codeRevision = worlds.Get(resident.Value())->CodeRevision;
            auto set = worlds.SetModuleMode(resident.Value(), mode);
            auto created = worlds.CreateWorld("Mode probe", ValidationMode::Safe, mode);
            if (mode == WorldModuleMode::Manual) {
                Require(set && created && worlds.GetModuleMode(created.Value()) == WorldModuleMode::Manual,
                    "Valid Manual creation or idempotent mode update failed");
                continue;
            }
            ++checked;
            acceptedCreate += bool(created); acceptedSet += bool(set);
            if (created || set) {
                firstAccepted = value;
                std::cout << "world_mode accepted_value=" << value << " create=" << bool(created)
                    << " set=" << bool(set) << " resident_mode="
                    << unsigned(worlds.GetModuleMode(resident.Value())) << " worlds="
                    << worlds.DiagnosticSnapshot().Worlds.size() << '\n';
                break;
            }
            const std::string_view expected = mode == WorldModuleMode::Auto ?
                "world.auto_module_mode_unsupported" : "world.module_mode_invalid";
            Require(set.GetError().Code() == expected && created.GetError().Code() == expected &&
                worlds.GetModuleMode(resident.Value()) == WorldModuleMode::Manual &&
                worlds.DiagnosticSnapshot().Worlds.size() == count &&
                worlds.GetStaticSystemHost().Revision() == rootRevision && worlds.ScopeOf(resident.Value()) == scope &&
                worlds.Get(resident.Value())->BindingRevision == bindingRevision &&
                worlds.Get(resident.Value())->CodeRevision == codeRevision &&
                worlds.Get(resident.Value())->RootSystemHost->Parent() == &worlds.GetStaticSystemHost(),
                "Rejected World mode changed the original value, slot inventory, revision or topology");
        }
        Require(!worlds.SetModuleMode({}, WorldModuleMode::Auto) &&
            worlds.SetModuleMode(resident.Value(), WorldModuleMode::Manual) &&
            worlds.CreateStagedWorld("Mode recovery", ValidationMode::Safe),
            "World mode rejection lost invalid-handle behavior or valid retry");
    }
    std::cout << "world_mode checked_rejections=" << checked << " accepted_create=" << acceptedCreate
        << " accepted_set=" << acceptedSet << " first_accepted=" << firstAccepted << '\n';
    Require(checked == 255 && acceptedCreate == 0 && acceptedSet == 0,
        "World creation or mode update admitted an unsupported/undefined mode");
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--world-module-mode-validation") {
        try { TestWorldModuleModeValidation(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--abi-plan-retirement-reentry") {
        try { TestAbiPlanRetirementReentry(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--backend-fatal-sync") {
        TestBackendHostAllocationBoundary(true);
        return 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--backend-fatal-oom") {
        TestBackendHostAllocationBoundary();
        return 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--plan-retirement-reentry") {
        try { TestSystemHostPlanRetirementReentry(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--host-identity-exhaustion") {
        try { TestSystemHostIdentityExhaustion(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--host-slot-exhaustion") {
        try { TestSystemHostSlotExhaustion(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--package-merge-code") {
        try { TestRejectedPackageMergeRetainsCode(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--static-scope-unit") {
        try { TestStaticUnitInheritedScopeRevision(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--access-policy-contract") {
            TestAccessPolicyContract();
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--identity-boundary") {
            TestBackendIdentityBoundary(argv[2], std::string_view(argv[3]) == "strict"
                ? ExecutionMode::StrictStable : ExecutionMode::Parallel);
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--diagnostic-identity") {
            TestDiagnosticIdentityBoundary(argv[2], std::string_view(argv[3]) == "strict"
                ? ExecutionMode::StrictStable : ExecutionMode::Parallel);
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--initial-budget-interleave") {
            const bool reject = std::string_view(argv[2]) == "reject";
            const unsigned interleave = std::string_view(argv[3]) == "contended" ? 1 : 2;
            TestActivePublicationBudgetSlotReuse(ExecutionMode::Parallel, reject, !reject, interleave);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--publication-budget-slots-diagnostic") {
            TestActivePublicationBudgetSlotReuse();
            TestActivePublicationBudgetSlotReuse(ExecutionMode::Parallel, true);
            TestActivePublicationBudgetSlotReuse(ExecutionMode::Parallel, false, true);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--generation-metadata") {
            TestGenerationPlanMetadataLifetime();
            TestCandidateTopologyTransaction();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--binding-cache") {
            TestWorldPlanModulePinCacheIdentity();
            TestUnitCacheIncludesProviderScopeInput();
            TestGenerationPlanMetadataLifetime();
            TestHostPortRegistrationConnectionAndUpload();
            TestLauncherBindingTransactionAndGenerationRetirement();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--command-registration") {
            TestCommandTypeRegistration();
            TestWorldCommandTypeSelection();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--execution-trace") {
            TestExecutionTrace();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--trace-performance") {
            MeasureExecutionTrace();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--compiled-publication") {
            TestLegacyCompiledPublication();
            TestSchedulerIncrementalPlanTransaction(true);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--compiled-diagnostics") {
            TestCompiledDiagnostics();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--path-baseline") {
            TestPathQueryBaseline();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--edge-budget") {
            TestAccessPairBudget();
            TestDirectCompileBudget();
            TestSchedulerCompileBudget();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--graph-budget-lifetime") {
            TestGraphBudgetDestructionOrder();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--edge-baseline") {
            TestEdgeIndexSemanticBaseline();
            TestStrictCompileOrder();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--strict-compile") {
            TestStrictCompileOrder();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--strict-execution") {
            TestStrictLinearPublicationSelection();
            TestStrictCompileOrder();
            TestStrictDispatchOrder();
            TestIndependentPublicationClosures(ExecutionMode::StrictStable);
            TestGraphBudgetOwnership(ExecutionMode::StrictStable);
            TestActivePublicationBudgetSlotReuse(ExecutionMode::StrictStable);
            TestActivePublicationBudgetSlotReuse(ExecutionMode::StrictStable, true);
            TestActivePublicationBudgetSlotReuse(ExecutionMode::StrictStable, false, true);
            TestRejectedBatchOwnerAfterBudgetCancellation(ExecutionMode::StrictStable);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--publication-batch-cleanup") {
            TestRejectedBatchOwnerAfterBudgetCancellation(ExecutionMode::Parallel);
            TestRejectedBatchOwnerAfterBudgetCancellation(ExecutionMode::StrictStable);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--plan-build-diagnostics") {
            TestFirstBindPublication();
            TestWorldPlanBuildCauseDiagnostics();
            std::cout << "plan build diagnostic tests passed\n";
            return 0;
        }
        TestBindOnceRunRepeatedly();
        TestAccessPolicyContract();
        TestCommandTypeRegistration();
        TestWorldCommandTypeSelection();
        TestPathQueryBaseline();
        TestEdgeIndexSemanticBaseline();
        TestGraphBudgetDestructionOrder();
        TestDirectCompileBudget();
        TestAccessPairBudget();
        TestSchedulerCompileBudget();
        TestCheckPointOrdering();
        TestCommandGroupsAndOrderingEdges();
        TestScopedCheckPoints();
        TestRuntimeModuleAbi11Contract();
        TestControlOptionalSystemHostRegistration();
        TestHostPortRegistrationConnectionAndUpload();
        TestHostPortPublicationSealAvoidsBoundaryMutex();
        TestLauncherBindingTransactionAndGenerationRetirement();
        TestLauncherMultiPairingActivationAndRollback();
        TestLauncherModuleIsolationInSameWorld();
        TestGenerationSafeTypedControlAccess();
        TestWorldQuiesceDiagnosticIdentity();
        TestWorldQuiesceTransactionAutomaticAbort();
        TestQuiesceCaptureTargetInventory();
        TestCaptureWriterFailureIsSticky();
        TestNativeCaptureSnapshotOwnsHostBudget();
        TestNativeCaptureSnapshotOwnsHostBudget(false);
        TestQuiesceInstalledTargetDrift();
        TestPublishedQuiesceRetirementInventory();
        TestStaticRemovalQuiesceProgress();
        TestPartialRollbackShutdownQuiesce();
        TestExpansionAndScopedPorts();
        TestLayerPullAndContextResolution();
        TestRevisionAffinityAndFailure();
        TestGenericSchedulerScopes();
        TestSystemHostSlotExhaustion();
        TestSystemHostPlanRetirementReentry();
        TestAbiPlanRetirementReentry();
        TestRejectedPackageMergeRetainsCode();
        TestInheritedScopeGraphRevision();
        TestStaticUnitInheritedScopeRevision();
        TestScopeFailureDiagnosticIsolation();
        TestMultiWorldContextIsolation();
        TestStaticContextAndCrossWorldAccess();
        TestCandidateTopologyTransaction();
        TestWorldGenerationPinIsolation();
        TestStaticResidentTopologyScopeIsolation();
        TestControlOwnedHostReplacementLifecycle();
        TestImmutableRuntimePlanUnits();
        TestWorldPlanModulePinCacheIdentity();
        TestUnitCacheIncludesProviderScopeInput();
        TestGenerationPlanMetadataLifetime();
        TestWorldManagerRuntimePlanSnapshot();
        TestWorldPlanBuildCauseDiagnostics();
        TestRuntimePlanPartitioning();
        TestExecutorMultiPartitionEpoch();
        TestSchedulerIncrementalPlanTransaction();
        TestIndependentPublicationClosures();
        TestPublicationVisibilityHandshake();
        TestWorldCommittedEpochEventDrain();
        TestCapabilitySlotsAndCommandCredential();
        TestCrossModuleCapabilityProviderGeneration();
        TestWorldPlanIncludesStaticCapabilityProviderScope();
        TestCapabilityProviderScopeCacheAndCredentialValidation();
        TestResourceLayoutProofAtBoundaryClaim();
        TestBoundarySwapPolicyRequired();
        TestConcurrentSystemHostTransactions();
        TestConcurrentSystemHostTopologyReads();
        TestSystemHostPreparedConnectionIdentity();
        TestConcurrentSystemHostCyclePrevention();
        TestSystemHostPreparedReservationAndDisconnect();
        TestSystemHostTokenAutomaticRollback();
        TestConcurrentSystemHostTokenConsumption();
        TestSystemHostClearCannotRemoveReplacement();
        TestSystemHostParentFirstDestruction();
        TestSystemHostParentFirstMultipleChildren();
        TestSystemHostParentFirstDestructionStress();
        TestEpochPreparationHook();
        TestEpochBoundaryDefersTopologyPreparation();
        TestCommandPackageBuilderNodeIdentityIndex();
        TestGraphBudgetOwnership();
        TestActivePublicationBudgetSlotReuse();
        TestActivePublicationBudgetSlotReuse(ExecutionMode::Parallel, true);
        TestActivePublicationBudgetSlotReuse(ExecutionMode::Parallel, false, true);
        TestRejectedBatchOwnerAfterBudgetCancellation(ExecutionMode::Parallel);
        TestOneTbbVersionContract();
        TestGraphRetainsCodeLifetime();
        TestSystemHostTranslationCacheDoesNotOwnCommandStorage();
        std::cout << "scheduler tests passed\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "scheduler test failed: " << exception.what() << '\n';
        return 1;
    }
}
