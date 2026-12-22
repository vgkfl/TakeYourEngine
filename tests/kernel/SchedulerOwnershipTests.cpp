#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <condition_variable>
#include <cstring>
#include "../fixtures/TestHostInterfaceSupport.hpp"

#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerTestHooks.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>

namespace tye::scheduler_test {
// Test-only friend invokes the original RuntimeControl-owned path; no public
// Scheduler API or alternate publication implementation is introduced.
struct ColdStartupAccess {
    static auto Gate(Scheduler& s) { return s.SharedPublicationVisibilityGate(); }
    static auto RegistryLock(Scheduler& s) { return std::unique_lock(s._planBuildMutex); }
    static bool InsideBoundary(const Scheduler& s) { return s._insideEpochBoundary.load(std::memory_order_acquire); }
    static Result<void> Claim(Scheduler& s, const void* owner) { return s.ClaimColdStartup(owner); }
    static void Release(Scheduler& s, const void* owner) { s.ReleaseColdStartup(owner); }
    static Result<ExecutionBuildTicket> Submit(Scheduler& s, const void* owner,
        std::shared_ptr<const RuntimePlanSnapshot> plan) { return s.SubmitPlanForOwner(std::move(plan), owner); }
    static Result<void> Publish(Scheduler& s, const void* owner, ExecutionBuildTicket ticket,
        ExecutionPublicationHooks hooks) { return s.PublishColdStartup(owner, ticket, std::move(hooks)); }
};
}

namespace {

using namespace tye;

void Require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct CommandProbe final {
    std::atomic<std::size_t>* Runs = nullptr;
    struct PublicationInterleave* Interleave = nullptr;
};

struct PublicationInterleave final {
    std::atomic<bool> Enabled{false};
    std::atomic<bool> StartQueue{false};
    std::atomic<bool> Preparing{false};
    std::atomic<bool> Queued{false};
    std::atomic<bool> ReleasePreparing{false};
    std::atomic<bool> QueueAttempted{false};
};

struct QueueVisibleReuseProbe final {
    std::atomic<bool> CallbackEntered{false};
    std::atomic<bool> ReleaseCallback{false};
    std::atomic<bool> CallbackReturned{false};
    std::atomic<bool> LifetimeDestroyed{false};
    std::atomic<bool> LifetimeDestroyedDuringCallback{false};
    std::atomic<std::size_t> OldCancels{0};
    std::atomic<std::size_t> NewCancels{0};
    std::atomic<std::size_t> Commits{0};
};

struct QueueVisibleLifetime final {
    QueueVisibleReuseProbe* Probe = nullptr;

    ~QueueVisibleLifetime() {
        Probe->LifetimeDestroyed.store(true, std::memory_order_release);
    }
};

PublicationInterleave* ActivePublicationInterleave = nullptr;

void PausePublicationPreparation() noexcept {
    auto* interleave = ActivePublicationInterleave;
    if (interleave == nullptr) return;
    interleave->Preparing.store(true, std::memory_order_release);
    while (!interleave->ReleasePreparing.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void ReleasePreparationAfterBoundary(
    scheduler_test::BoundaryPhase phase) noexcept {
    auto* interleave = ActivePublicationInterleave;
    if (interleave != nullptr &&
        phase == scheduler_test::BoundaryPhase::Exit) {
        interleave->ReleasePreparing.store(true, std::memory_order_release);
    }
}

void WaitForPreparingAfterInitialEmpty() noexcept {
    auto* interleave = ActivePublicationInterleave;
    if (interleave == nullptr) return;
    interleave->StartQueue.store(true, std::memory_order_release);
    while (!interleave->Preparing.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void WaitForQueuedAfterInitialEmpty() noexcept {
    auto* interleave = ActivePublicationInterleave;
    if (interleave == nullptr) return;
    interleave->StartQueue.store(true, std::memory_order_release);
    while (!interleave->Queued.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void StartQueueDuringLegacyBuild(
    scheduler_test::BoundaryPhase phase) noexcept {
    auto* interleave = ActivePublicationInterleave;
    if (interleave == nullptr ||
        phase != scheduler_test::BoundaryPhase::BuildCandidate) {
        return;
    }
    interleave->StartQueue.store(true, std::memory_order_release);
    while (!interleave->QueueAttempted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

void PauseAfterQueueVisible(void* context) noexcept {
    auto& probe = *static_cast<QueueVisibleReuseProbe*>(context);
    probe.CallbackEntered.store(true, std::memory_order_release);
    while (!probe.ReleaseCallback.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    probe.LifetimeDestroyedDuringCallback.store(
        probe.LifetimeDestroyed.load(std::memory_order_acquire),
        std::memory_order_release);
}

std::shared_ptr<const RuntimePlanSnapshot> MakePlan(
    std::uint64_t generation,
    std::atomic<std::size_t>& runs,
    PublicationInterleave* interleave = nullptr) {
    const auto host = 9000 + generation;
    const LogicalCommandId logical{host, 1, 1};
    const ExecutionNodeId node{logical, 0};
    CommandPackage<SchedulerCommand> commands;
    commands.SourceHost = host;
    commands.SourceRevision = generation;
    SchedulerCommand command;
    command.Name = "Scheduler.Ownership";
    command.Instance =
        std::make_shared<CommandProbe>(CommandProbe{&runs, interleave});
    command.Invoke = [](void* storage, CommandRunContext&) noexcept {
        auto& probe = *static_cast<CommandProbe*>(storage);
        probe.Runs->fetch_add(
            1, std::memory_order_relaxed);
        if (probe.Interleave != nullptr &&
            probe.Interleave->Enabled.load(std::memory_order_acquire)) {
            probe.Interleave->StartQueue.store(
                true, std::memory_order_release);
            while (!probe.Interleave->Preparing.load(
                std::memory_order_acquire)) {
                std::this_thread::yield();
            }
        }
        return CommandResult::Success();
    };
    commands.Nodes.push_back({node, std::move(command)});
    const PlanUnitId id{
        MakeTypeId("test.scheduler.ownership"), 1, generation};
    const PlanUnitRevision revision{generation};
    const ExecutionPlanVersion version{generation, 1, 1};
    auto unit = RuntimePlanUnit::Create(
        id,
        revision,
        MakePlanUnitFingerprint(id, revision, version, commands),
        version,
        std::nullopt,
        std::move(commands));
    Require(static_cast<bool>(unit), "Could not build an ownership plan unit.");
    RuntimePlanSnapshotBuilder builder;
    Require(static_cast<bool>(builder.AddUnit(std::move(unit).Value())),
            "Could not add an ownership plan unit.");
    auto plan = builder.Finish(generation, version);
    Require(static_cast<bool>(plan), "Could not finish an ownership plan.");
    return std::move(plan).Value();
}

std::shared_ptr<const RuntimePlanUnit> MakeStableUnit(
    std::uint64_t object,
    std::uint64_t revision,
    std::atomic<std::size_t>& runs,
    std::shared_ptr<void> lifetime = {},
    const RuntimePlanPublicationMetadata& publication = {}) {
    const auto host = 9500 + object;
    const LogicalCommandId logical{host, 1, 1};
    const ExecutionNodeId node{logical, 0};
    CommandPackage<SchedulerCommand> commands;
    commands.SourceHost = host;
    commands.SourceRevision = revision;
    SchedulerCommand command;
    command.Name = "Scheduler.Ownership.Stable";
    if (!publication.ModulePins.empty()) command.Owner = publication.ModulePins.front().Owner;
    command.Instance = std::make_shared<CommandProbe>(
        CommandProbe{&runs, nullptr});
    command.Invoke = [](void* storage, CommandRunContext&) noexcept {
        auto& probe = *static_cast<CommandProbe*>(storage);
        probe.Runs->fetch_add(1, std::memory_order_relaxed);
        return CommandResult::Success();
    };
    commands.Nodes.push_back({node, std::move(command)});
    if (lifetime != nullptr) {
        commands.CodeLifetimes.push_back(std::move(lifetime));
    }
    const PlanUnitId id{
        MakeTypeId("test.scheduler.ownership.stable"), 1, object};
    const PlanUnitRevision unitRevision{revision};
    const ExecutionPlanVersion version{revision, 1, 1};
    auto unit = RuntimePlanUnit::Create(
        id,
        unitRevision,
        MakePlanUnitFingerprint(id, unitRevision, version, commands, RuntimePlanValidationMode::Inherit, publication),
        version,
        std::nullopt,
        std::move(commands), RuntimePlanValidationMode::Inherit, publication);
    Require(static_cast<bool>(unit),
            "Could not build a stable ownership plan unit.");
    return std::move(unit).Value();
}

std::shared_ptr<const RuntimePlanSnapshot> MakeStablePlan(
    std::uint64_t generation,
    std::shared_ptr<const RuntimePlanUnit> first,
    std::shared_ptr<const RuntimePlanUnit> second) {
    RuntimePlanSnapshotBuilder builder;
    Require(builder.AddUnit(std::move(first)) &&
                builder.AddUnit(std::move(second)),
            "Could not add stable ownership plan units.");
    auto plan = builder.Finish(
        generation, {generation, generation, generation});
    Require(static_cast<bool>(plan),
            "Could not finish a stable ownership plan.");
    return std::move(plan).Value();
}

ExecutionBuildTicket SubmitReady(
    Scheduler& scheduler,
    std::uint64_t generation,
    std::atomic<std::size_t>& runs,
    PublicationInterleave* interleave = nullptr) {
    auto submitted = scheduler.SubmitPlan(
        MakePlan(generation, runs, interleave));
    Require(static_cast<bool>(submitted), "Scheduler rejected an ownership plan.");
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (true) {
        const auto status = scheduler.QueryBuild(submitted.Value());
        if (status.State != ExecutionBuildState::Pending) {
            Require(status.State == ExecutionBuildState::Ready,
                    "Ownership plan did not become ready.");
            return submitted.Value();
        }
        Require(std::chrono::steady_clock::now() < deadline,
                "Ownership plan build timed out.");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

struct ReentrantLifetime final {
    Scheduler* Owner = nullptr;
    std::atomic<std::size_t>* Destructions = nullptr;
    std::atomic<bool>* Reentered = nullptr;

    ~ReentrantLifetime() {
        Destructions->fetch_add(1, std::memory_order_relaxed);
        Reentered->store(
            Owner->CanQueuePublication(), std::memory_order_release);
    }
};

struct ReentrantCommand final {
    Scheduler* Owner = nullptr;
    std::atomic<std::size_t>* Destructions = nullptr;
    std::atomic<bool>* Reentered = nullptr;

    ReentrantCommand(
        Scheduler* owner,
        std::atomic<std::size_t>* destructions,
        std::atomic<bool>* reentered) noexcept
        : Owner(owner),
          Destructions(destructions),
          Reentered(reentered) {}

    ~ReentrantCommand() {
        Destructions->fetch_add(1, std::memory_order_relaxed);
        Reentered->store(
            Owner->CanQueuePublication(), std::memory_order_release);
    }

    void Bind(CommandBindContext&) noexcept {}
    CommandResult Run(CommandRunContext&) noexcept {
        return CommandResult::Success();
    }
};

struct PassiveCommand final {
    void Bind(CommandBindContext&) noexcept {}
    CommandResult Run(CommandRunContext&) noexcept {
        return CommandResult::Success();
    }
};

void InstallBoundary(
    Scheduler& scheduler,
    void* context,
    std::shared_ptr<const void> lifetime = {}) {
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    context,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    std::move(lifetime),
                    [](void*) noexcept { return true; },
                })),
            "Could not install the ownership boundary handler.");
}

class ScopedWorkerBudgetGate final {
public:
    ScopedWorkerBudgetGate() : _caller(std::this_thread::get_id()) {
        Active = this;
        budget_ledger_test::SetAdmissionHook(&Admission);
    }
    ~ScopedWorkerBudgetGate() {
        Release();
        budget_ledger_test::SetAdmissionHook(nullptr);
        Active = nullptr;
    }

    void Arm(bool reject) {
        std::lock_guard lock(_mutex);
        _armed = true;
        _reject = reject;
    }
    bool WaitForWorker() {
        std::unique_lock lock(_mutex);
        return _condition.wait_for(lock, std::chrono::seconds(3),
            [&] { return _reached; });
    }
    void Release() {
        std::lock_guard lock(_mutex);
        _released = true;
        _condition.notify_all();
    }
    bool TimedOut() {
        std::lock_guard lock(_mutex);
        return _timedOut;
    }

private:
    static bool Admission(BudgetSubsystem subsystem) noexcept {
        auto* gate = Active;
        if (gate == nullptr || subsystem != BudgetSubsystem::Graph ||
            std::this_thread::get_id() == gate->_caller) return true;
        // The existing ledger hook holds the ledger mutex. Only the caller
        // cancels; the worker never calls back into Scheduler or the ledger.
        std::unique_lock lock(gate->_mutex);
        if (!gate->_armed) return true;
        gate->_armed = false;
        gate->_reached = true;
        gate->_condition.notify_all();
        const bool released = gate->_condition.wait_for(
            lock, std::chrono::seconds(5), [&] { return gate->_released; });
        gate->_timedOut = !released;
        return released && !gate->_reject;
    }

    static inline ScopedWorkerBudgetGate* Active = nullptr;
    const std::thread::id _caller;
    std::mutex _mutex;
    std::condition_variable _condition;
    bool _armed = false;
    bool _reject = false;
    bool _reached = false;
    bool _released = false;
    bool _timedOut = false;
};

void TestClearKeepsBuildAdmissionClosed(bool destroying = false) {
    auto events = std::make_unique<EventLog>();
    Executor executor;
    SchedulerSystemHost root("ClearReentry.Root", ModuleHandle{});
    std::atomic<std::size_t> runs{0}, attempts{0};
    bool accepted = false;
    std::string rejection;
    std::string prepareRejection;
    auto scheduler = std::make_unique<Scheduler>(executor, *events);
    Require(static_cast<bool>(scheduler->RegisterRootSystemHost(root)), "Could not register the clear reentry root.");
    auto* owner = scheduler.get();
    auto pin = std::shared_ptr<void>(new int(9), [&](void* value) {
        ++attempts;
        const auto nested = owner->SubmitPlan(MakeStablePlan(2,
            MakeStableUnit(1, 2, runs), MakeStableUnit(2, 2, runs)));
        accepted = static_cast<bool>(nested);
        if (nested) owner->CancelBuild(nested.Value());
        else rejection = nested.GetError().Code();
        const auto prepared = owner->Prepare();
        if (!prepared) prepareRejection = prepared.GetError().Code();
        delete static_cast<int*>(value);
    });
    const auto ticket = scheduler->SubmitPlan(MakeStablePlan(1,
        MakeStableUnit(1, 1, runs, pin), MakeStableUnit(2, 1, runs)));
    pin.reset();
    Require(static_cast<bool>(ticket), "Could not submit the clear reentry payload.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool drained = false;
    do {
        const auto state = scheduler->Snapshot();
        drained = state.ActiveBuilds == 0 && state.PendingBuilds == 0;
        if (drained) break;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    Require(drained && scheduler->QueryBuild(ticket.Value()).State == ExecutionBuildState::Ready,
            "The clear reentry payload did not become Ready.");
    if (destroying) scheduler.reset();
    else Require(static_cast<bool>(scheduler->UnregisterRootSystemHost(root)), "Could not clear the original root.");
    std::cout << "Clear payload reentry: destroying=" << destroying << " attempts=" << attempts.load()
              << " accepted=" << accepted << " rejection=" << rejection << '\n';
    Require(attempts == 1 && !accepted && rejection == "scheduler.build_admission_closed" &&
                prepareRejection == "scheduler.build_admission_closed",
            "Scheduler reopened build admission before its cleanup payload returned.");
    if (!destroying) {
        const auto reopened = scheduler->SubmitPlan(MakeStablePlan(2,
            MakeStableUnit(1, 2, runs), MakeStableUnit(2, 2, runs)));
        Require(static_cast<bool>(reopened), "Completed reusable clear did not reopen original build admission.");
        scheduler->CancelBuild(reopened.Value());
    }
}

void TestBuildBudgetHeldThroughPayloadDestruction() {
    auto events = std::make_unique<EventLog>();
    Executor executor;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(made), "Could not create the build destruction budget ledger.");
    auto ledger = std::move(made).Value();
    std::atomic<std::uint64_t> chargedAtDelete{0};
    std::atomic<std::size_t> destructions{0}, runs{0};
    auto scheduler = std::make_unique<Scheduler>(executor, *events, SchedulerConfig{}, ledger.get());
    auto pin = std::shared_ptr<void>(new int(7), [&](void* value) {
        chargedAtDelete.store(ledger->Snapshot().Subsystems[
            BudgetSubsystemIndex(BudgetSubsystem::Graph)].ChargedBytes,
            std::memory_order_release);
        destructions.fetch_add(1, std::memory_order_relaxed);
        delete static_cast<int*>(value);
    });
    auto plan = MakeStablePlan(1, MakeStableUnit(1, 1, runs, pin), MakeStableUnit(2, 1, runs));
    const auto ticket = scheduler->SubmitPlan(std::move(plan));
    pin.reset();
    Require(static_cast<bool>(ticket), "Could not submit the build destruction budget probe.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool drained = false;
    do {
        const auto state = scheduler->Snapshot();
        drained = state.ActiveBuilds == 0 && state.PendingBuilds == 0;
        if (drained) break;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    Require(drained && scheduler->QueryBuild(ticket.Value()).State == ExecutionBuildState::Ready &&
                destructions == 0,
            "The build destruction probe did not retain its real Ready payload.");
    scheduler.reset();
    std::cout << "Build payload destruction: count=" << destructions.load()
              << " held_charge=" << chargedAtDelete.load() << '\n';
    Require(destructions == 1 && chargedAtDelete.load(std::memory_order_acquire) > 0 &&
                ledger->Snapshot().Global.ChargedBytes == 0 &&
                ledger->Snapshot().Global.ReservedBytes == 0,
            "The build record refunded its owner before its payload destruction returned.");
}

void TestBuildTerminalPayloadCleanup(bool cancel, bool rejectBudget) {
    EventLog events;
    Executor executor;
    std::atomic<std::size_t> oldRuns{0}, candidateRuns{0}, finalRuns{0};
    std::atomic<std::size_t> oldDestructions{0}, candidateDestructions{0};
    std::atomic<bool> oldReentered{false}, candidateReentered{false};
    // The gate and probes outlive Scheduler, including its worker join on a
    // failing assertion. All waits are bounded; no invalid-object experiment.
    ScopedWorkerBudgetGate gate;
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(madeLedger), "Could not create the ownership budget ledger.");
    auto ledger = std::move(madeLedger).Value();
    Scheduler scheduler(executor, events, {}, ledger.get());
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    const auto waitDrained = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            const auto state = scheduler.Snapshot();
            if (state.ActiveBuilds == 0 && state.PendingBuilds == 0) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    const auto publish = [&](std::uint64_t generation,
                             std::atomic<std::size_t>& runs,
                             std::shared_ptr<void> pin = {}) {
        auto submitted = scheduler.SubmitPlan(MakeStablePlan(generation,
            MakeStableUnit(1, generation, runs, std::move(pin)),
            MakeStableUnit(2, generation, runs)));
        Require(submitted && waitDrained() &&
                    scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Ready &&
                    scheduler.QueuePublication(submitted.Value()) && scheduler.Run(1),
                "Could not publish the terminal payload ownership probe.");
        // Run finalizes the boundary; the control owner separately drains
        // retired payload before its physical-release assertions.
        scheduler.DrainRetiredPublications();
    };

    auto oldPin = std::make_shared<ReentrantLifetime>();
    oldPin->Owner = &scheduler;
    oldPin->Destructions = &oldDestructions;
    oldPin->Reentered = &oldReentered;
    std::weak_ptr<ReentrantLifetime> observedOld = oldPin;
    publish(1, oldRuns, oldPin);
    oldPin.reset();
    auto candidatePin = std::make_shared<ReentrantLifetime>();
    candidatePin->Owner = &scheduler;
    candidatePin->Destructions = &candidateDestructions;
    candidatePin->Reentered = &candidateReentered;
    std::weak_ptr<ReentrantLifetime> observedCandidate = candidatePin;
    auto plan = MakeStablePlan(2,
        MakeStableUnit(1, 2, candidateRuns, candidatePin),
        MakeStableUnit(2, 2, candidateRuns));
    std::weak_ptr<const RuntimePlanSnapshot> observedPlan = plan;
    gate.Arm(rejectBudget);
    auto candidate = scheduler.SubmitPlan(std::move(plan));
    candidatePin.reset();
    const bool reached = candidate && gate.WaitForWorker();
    if (reached && cancel) scheduler.CancelBuild(candidate.Value());
    const bool heldDuringBuild = !observedCandidate.expired() && !observedPlan.expired();
    gate.Release();
    const bool drained = waitDrained();
    Require(reached && drained && !gate.TimedOut() && heldDuringBuild,
            "Terminal payload probe did not hold a live candidate through the controlled build.");
    const auto status = scheduler.QueryBuild(candidate.Value());
    Require(status.State == (cancel ? ExecutionBuildState::Cancelled : ExecutionBuildState::Failed) &&
                status.PlanGeneration == 2 &&
                (cancel ? !status.Failure : status.Failure &&
                    status.Failure->Code() == "budget.admission_injected_failure"),
            "Build failure overwrote cancellation or lost the retained failure diagnostic.");
    Require(observedPlan.expired() && observedCandidate.expired() &&
                candidateDestructions == 1 && candidateReentered,
            "A terminal build history record retained its candidate snapshot/code pin after worker exit.");
    Require(!observedOld.expired(), "A rejected candidate released the active baseline prematurely.");
    publish(3, finalRuns);
    Require(observedOld.expired() && oldDestructions == 1 && oldReentered,
            "A terminal build history record retained its BasePlan after baseline replacement.");
    Require(scheduler.QueryBuild(candidate.Value()).State == status.State &&
                candidateRuns == 0 && oldRuns == 4 && finalRuns == 0,
            "Terminal history was erased, rejected commands ran or the replacement preempted its boundary.");
    Require(scheduler.Run(1) && oldRuns == 4 && finalRuns == 2 && candidateRuns == 0,
            "The replacement did not run after the old graph's final epoch.");
    std::cout << "terminal payload cleanup: cancel=" << cancel
              << ", budget_rejected=" << rejectBudget
              << ", candidate_released=1, baseline_released=1, reentered=1\n";
}

void TestCancelAndHistoryTrimReentry() {
    Require(::setenv("TYE_TEST_SCHEDULER_BUILD_HISTORY_LIMIT", "2", 1) == 0,
            "Could not set the Scheduler history limit.");
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    std::atomic<std::size_t> runs{0};
    std::atomic<std::size_t> cancels{0};
    std::atomic<std::size_t> destructions{0};
    std::atomic<bool> reentered{false};
    auto lifetime = std::make_shared<ReentrantLifetime>();
    lifetime->Owner = &scheduler;
    lifetime->Destructions = &destructions;
    lifetime->Reentered = &reentered;
    std::weak_ptr<ReentrantLifetime> observed = lifetime;
    auto first = SubmitReady(scheduler, 1, runs);
    Require(static_cast<bool>(scheduler.QueuePublication(
                first,
                ExecutionPublicationHooks{
                    &cancels,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    [](void* context) noexcept {
                        static_cast<std::atomic<std::size_t>*>(context)
                            ->fetch_add(1, std::memory_order_relaxed);
                    },
                    lifetime,
                    [](void*) noexcept { return true; },
                })),
            "Could not queue the cancellation ownership probe.");
    lifetime.reset();
    scheduler.CancelBuild(first);
    auto second = SubmitReady(scheduler, 2, runs);
    scheduler.CancelBuild(second);
    auto third = SubmitReady(scheduler, 3, runs);
    scheduler.CancelBuild(third);
    Require(cancels == 1, "Cancel hook did not execute exactly once.");
    Require(observed.expired(),
            "Cancel/history cleanup retained the hook lifetime.");
    Require(destructions == 1,
            "Cancel/history cleanup destroyed the hook lifetime more than once.");
    Require(reentered,
            "Hook lifetime could not reenter Scheduler after cancellation.");
    Require(::unsetenv("TYE_TEST_SCHEDULER_BUILD_HISTORY_LIMIT") == 0,
            "Could not clear the Scheduler history limit.");
}

void TestHandlerClearReentry() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    std::atomic<std::size_t> destructions{0};
    std::atomic<bool> reentered{false};
    auto lifetime = std::make_shared<ReentrantLifetime>();
    lifetime->Owner = &scheduler;
    lifetime->Destructions = &destructions;
    lifetime->Reentered = &reentered;
    std::weak_ptr<ReentrantLifetime> observed = lifetime;
    InstallBoundary(scheduler, &boundary, lifetime);
    lifetime.reset();
    Require(static_cast<bool>(scheduler.ClearEpochBoundaryHandler(&boundary)) &&
                observed.expired() && destructions == 1 && reentered,
            "Clearing the boundary handler destroyed its lifetime under the plan mutex.");
}

void TestQueuedPublicationClearReentry() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    std::atomic<std::size_t> runs{0};
    std::atomic<std::size_t> cancels{0};
    std::atomic<std::size_t> destructions{0};
    std::atomic<bool> reentered{false};
    auto lifetime = std::make_shared<ReentrantLifetime>();
    lifetime->Owner = &scheduler;
    lifetime->Destructions = &destructions;
    lifetime->Reentered = &reentered;
    std::weak_ptr<ReentrantLifetime> observed = lifetime;
    const auto ticket = SubmitReady(scheduler, 1, runs);
    Require(static_cast<bool>(scheduler.QueuePublication(
                ticket,
                ExecutionPublicationHooks{
                    &cancels,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    [](void* context) noexcept {
                        static_cast<std::atomic<std::size_t>*>(context)
                            ->fetch_add(1, std::memory_order_relaxed);
                    },
                    lifetime,
                    [](void*) noexcept { return true; },
                })),
            "Could not queue the clear ownership probe.");
    lifetime.reset();
    Require(static_cast<bool>(scheduler.ClearEpochBoundaryHandler(&boundary)),
            "Could not clear a handler with a queued publication.");
    Require(cancels == 1 && observed.expired() && destructions == 1 &&
                reentered,
            "Clearing a queued publication retained or destroyed its hooks under the plan mutex.");
}

void TestIdleFinalizationThenPublicationCancellation() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events, {.MaxPendingPublications = 1});
    struct Boundary final {
        Scheduler* Owner;
        ExecutionBuildTicket ToCancel{};
        bool Cancel = false;
    } boundary{&scheduler};
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({
                &boundary,
                [](void* context) noexcept {
                    auto& value = *static_cast<Boundary*>(context);
                    if (value.Cancel) {
                        value.Cancel = false;
                        value.Owner->CancelBuild(value.ToCancel);
                    }
                },
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            })),
            "Could not install the idle-finalization boundary handler.");
    std::atomic<std::size_t> oldRuns{0}, cancelledRuns{0}, newRuns{0};
    auto baseline = SubmitReady(scheduler, 1, oldRuns);
    Require(scheduler.QueuePublication(baseline) && scheduler.Run(16) && oldRuns == 16,
            "Could not execute the idle-finalization baseline.");

    std::atomic<std::size_t> cancels{0}, destructions{0};
    std::atomic<bool> reentered{false};
    auto lifetime = std::make_shared<ReentrantLifetime>();
    lifetime->Owner = &scheduler;
    lifetime->Destructions = &destructions;
    lifetime->Reentered = &reentered;
    std::weak_ptr<ReentrantLifetime> observed = lifetime;
    auto rejected = SubmitReady(scheduler, 2, cancelledRuns);
    Require(static_cast<bool>(scheduler.QueuePublication(rejected, {
                &cancels,
                [](void*) noexcept {},
                [](void*) noexcept {},
                [](void* context) noexcept {
                    static_cast<std::atomic<std::size_t>*>(context)->fetch_add(1);
                },
                lifetime,
                [](void*) noexcept { return true; },
            })),
            "Could not queue the post-idle cancellation probe.");
    lifetime.reset();
    boundary.ToCancel = rejected;
    boundary.Cancel = true;
    Require(scheduler.Run(8) && oldRuns == 24 && cancelledRuns == 0 &&
                scheduler.QueryBuild(rejected).State == ExecutionBuildState::Cancelled,
            "A post-idle cancellation changed the active graph or failed to finalize.");
    Require(cancels == 1 && observed.expired() && destructions == 1 && reentered,
            "Post-idle cancellation retained its lifetime or released it under the registry lock.");

    // One publication slot: success proves that cancellation returned the slot,
    // and publication/retirement resumes after further unchanged-graph Epochs.
    auto replacement = SubmitReady(scheduler, 3, newRuns);
    Require(scheduler.QueuePublication(replacement) && scheduler.Run(2) &&
                scheduler.QueryBuild(replacement).State == ExecutionBuildState::Published &&
                oldRuns == 25 && newRuns == 1 && scheduler.Run(8) && newRuns == 9,
            "Publication after idle cancellation failed to reuse its slot or preserve Epoch ordering.");
    Require(cancels == 1 && destructions == 1,
            "Idle Epochs repeated cancellation cleanup.");
}

void TestInitialPublicationCancellationDefersCleanup(bool concurrent = false) {
    struct Probe final {
        Scheduler* Owner = nullptr;
        ExecutionBuildTicket ToCancel{};
        std::atomic<bool> InBoundaryCallback{false};
        bool Cancelled = false;
        bool CleanupReenteredBoundary = false;
        bool Concurrent = false;
        std::atomic<bool> CancelRequested{false};
        std::atomic<bool> CancelReturned{false};
        std::atomic<bool> TimedOut{false};
        std::size_t Cancels = 0;
    } probe;
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events, {.MaxPendingPublications = 1});
    probe.Owner = &scheduler;
    probe.Concurrent = concurrent;
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({
                &probe,
                [](void* context) noexcept {
                    auto& value = *static_cast<Probe*>(context);
                    if (value.Cancelled) return;
                    value.Cancelled = true;
                    value.InBoundaryCallback = true;
                    if (value.Concurrent) {
                        value.CancelRequested.store(true, std::memory_order_release);
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                        while (!value.CancelReturned.load(std::memory_order_acquire) &&
                               std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                        if (!value.CancelReturned.load(std::memory_order_acquire)) value.TimedOut = true;
                    } else {
                        value.Owner->CancelBuild(value.ToCancel);
                    }
                    value.InBoundaryCallback = false;
                },
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            })),
            "Could not install the initial cancellation handler.");
    std::atomic<std::size_t> cancelledRuns{0};
    const auto cancelled = SubmitReady(scheduler, 1, cancelledRuns);
    probe.ToCancel = cancelled;
    const auto queuedCancelled = scheduler.QueuePublication(cancelled, {
        &probe,
        [](void*) noexcept {},
        [](void*) noexcept {},
        [](void* context) noexcept {
            auto& value = *static_cast<Probe*>(context);
            ++value.Cancels;
            value.CleanupReenteredBoundary =
                value.CleanupReenteredBoundary || value.InBoundaryCallback;
            static_cast<void>(value.Owner->CanQueuePublication());
        },
        {},
        [](void*) noexcept { return true; },
    });
    Require(static_cast<bool>(queuedCancelled),
            queuedCancelled ? "" : queuedCancelled.GetError().Code());
    std::jthread cancelWorker;
    if (concurrent) {
        cancelWorker = std::jthread([&]() {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!probe.CancelRequested.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            if (probe.CancelRequested.load(std::memory_order_acquire)) scheduler.CancelBuild(cancelled);
            else probe.TimedOut = true;
            probe.CancelReturned.store(true, std::memory_order_release);
        });
    }
    const auto ran = scheduler.Run(1);
    if (cancelWorker.joinable()) cancelWorker.join();
    Require(!probe.TimedOut, "Initial cancellation interleave timed out.");
    Require(!probe.CleanupReenteredBoundary,
            "Initial cancellation ran cleanup inside the publication boundary callback.");
    Require(!ran && ran.GetError().Code() == "scheduler.execution_publication_rejected" &&
                cancelledRuns == 0 &&
                scheduler.QueryBuild(cancelled).State == ExecutionBuildState::Cancelled &&
                probe.Cancels == 1,
            "Initial cancellation published a cancelled closure or lost cleanup.");

    // No active graph exists yet. Reusing the one returned slot must still
    // publish through the original initial boundary and execute normally.
    const auto replacement = SubmitReady(scheduler, 2, cancelledRuns);
    Require(scheduler.QueuePublication(replacement) && scheduler.Run(2) &&
                cancelledRuns == 2 && probe.Cancels == 1,
            "Initial cancellation did not return the slot for a later publication.");
}

void TestPreparationFailureFinalizesDeferredCancellation(bool rejectArm) {
    struct Probe final {
        Scheduler* Owner = nullptr;
        ExecutionBuildTicket Ticket{};
        bool RejectArm = false;
        bool InPreparation = false;
        bool CleanupInPreparation = false;
        bool RejectedAsExpected = false;
        std::size_t Cancels = 0;
        ExecutionPublicationHooks Hooks;
    } probe;
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events, {.MaxPendingPublications = 1});
    probe.Owner = &scheduler;
    probe.RejectArm = rejectArm;
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    std::atomic<std::size_t> runs{0};
    probe.Ticket = SubmitReady(scheduler, 1, runs);
    probe.Hooks.Context = &probe;
    probe.Hooks.BeforeExecutionSwap = [](void*) noexcept {};
    probe.Hooks.AfterExecutionSwap = [](void*) noexcept {};
    probe.Hooks.TryClaimExecutionSwap = [](void*) noexcept { return true; };
    probe.Hooks.Cancel = [](void* context) noexcept {
        auto& value = *static_cast<Probe*>(context);
        ++value.Cancels;
        value.CleanupInPreparation = value.InPreparation;
        static_cast<void>(value.Owner->CanQueuePublication());
    };
    if (rejectArm) probe.Hooks.BeforeQueueVisible = [](void*) noexcept { return false; };
    else Require(static_cast<bool>(scheduler.QueuePublication(probe.Ticket, probe.Hooks)),
                 "Could not queue the aborted preparation probe.");
    const auto ran = scheduler.Run(1, {&probe, [](void* context) noexcept {
        auto& value = *static_cast<Probe*>(context);
        value.InPreparation = true;
        if (value.RejectArm) {
            const auto queued = value.Owner->QueuePublication(value.Ticket, value.Hooks);
            value.RejectedAsExpected = !queued && queued.GetError().Code() == "scheduler.publication_arm_rejected";
        } else value.Owner->CancelBuild(value.Ticket);
        value.InPreparation = false;
        return false;
    }});
    Require(!ran && ran.GetError().Code() == "scheduler.epoch_preparation_failed" &&
                probe.CleanupInPreparation && probe.Cancels == 1 && runs == 0 &&
                (!rejectArm || probe.RejectedAsExpected) &&
                scheduler.QueryBuild(probe.Ticket).State == ExecutionBuildState::Cancelled,
            "Idle preparation lost its synchronous cancellation cleanup or terminal state.");
    const auto replacement = SubmitReady(scheduler, 2, runs);
    Require(scheduler.QueuePublication(replacement) && scheduler.Run(1) && runs == 1,
            "Aborted preparation retained Run admission or its only publication slot.");
}

void TestColdStartupArmRejectionReturnsSlot() {
    struct Probe final {
        Scheduler* Owner = nullptr;
        std::size_t Cancels = 0;
        bool ClaimInsideBoundary = false;
        bool CleanupInsideBoundary = false;
    } probe;
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events, {.MaxPendingPublications = 1});
    probe.Owner = &scheduler;
    using Access = scheduler_test::ColdStartupAccess;
    Require(static_cast<bool>(Access::Claim(scheduler, &probe)), "Could not claim the cold arm probe.");
    std::atomic<std::size_t> runs{0};
    const auto first = Access::Submit(scheduler, &probe, MakePlan(1, runs));
    Require(static_cast<bool>(first), "Could not submit the cold arm probe.");
    ExecutionPublicationHooks hooks;
    hooks.Context = &probe;
    hooks.BeforeExecutionSwap = [](void*) noexcept {};
    hooks.AfterExecutionSwap = [](void*) noexcept {};
    hooks.TryClaimExecutionSwap = [](void*) noexcept { return true; };
    hooks.Cancel = [](void* context) noexcept {
        auto& value = *static_cast<Probe*>(context);
        ++value.Cancels;
        value.CleanupInsideBoundary = value.CleanupInsideBoundary || Access::InsideBoundary(*value.Owner);
        static_cast<void>(value.Owner->CanQueuePublication());
    };
    hooks.BeforeQueueVisible = [](void*) noexcept { return false; };
    const auto rejected = Access::Publish(scheduler, &probe, first.Value(), hooks);
    Require(!rejected && rejected.GetError().Code() == "scheduler.publication_arm_rejected" &&
                probe.Cancels == 1 && runs == 0 &&
                scheduler.QueryBuild(first.Value()).State == ExecutionBuildState::Cancelled,
            "Cold arm rejection lost cleanup before returning to its owner.");
    const auto second = Access::Submit(scheduler, &probe, MakePlan(2, runs));
    Require(static_cast<bool>(second), "Could not submit the cold claim rejection probe.");
    hooks.BeforeQueueVisible = nullptr;
    hooks.TryClaimExecutionSwap = [](void* context) noexcept {
        auto& value = *static_cast<Probe*>(context);
        value.ClaimInsideBoundary = Access::InsideBoundary(*value.Owner) && !value.Owner->IsRunning();
        return false;
    };
    const auto claimRejected = Access::Publish(scheduler, &probe, second.Value(), hooks);
    Require(!claimRejected && claimRejected.GetError().Code() == "scheduler.cold_startup_publication_rejected" &&
                probe.ClaimInsideBoundary && !probe.CleanupInsideBoundary && probe.Cancels == 2 && runs == 0 &&
                scheduler.QueryBuild(second.Value()).State == ExecutionBuildState::Cancelled,
            "Cold claim rejection lost boundary ownership, terminal state or cleanup.");
    const auto third = Access::Submit(scheduler, &probe, MakePlan(3, runs));
    Require(third && Access::Publish(scheduler, &probe, third.Value(), {}) && probe.Cancels == 2,
            "Cold rejection retained its slot or duplicated cancellation.");
    Access::Release(scheduler, &probe);
    Require(scheduler.Run(1) && runs == 1, "Cold retry did not publish a runnable execution.");
}

void TestReservationOutlivesScheduler() {
    std::optional<ExecutionPublicationReservation> reservation;
    {
        EventLog events;
        Executor executor;
        Scheduler scheduler(executor, events);
        int boundary = 0;
        InstallBoundary(scheduler, &boundary);
        std::atomic<std::size_t> runs{0};
        auto ticket = SubmitReady(scheduler, 1, runs);
        auto reserved = scheduler.ReservePublication(ticket);
        Require(static_cast<bool>(reserved),
                "Could not reserve publication for the lifetime gate probe.");
        reservation.emplace(std::move(reserved).Value());
    }
    reservation->Cancel();
    Require(!reservation->IsValid(),
            "A reservation stayed valid after safe cancellation past owner lifetime.");
    reservation.reset();
}

void TestLegacyGraphRetirementReentry() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    SchedulerSystemHost root("Scheduler.Ownership.Root", ModuleHandle{});
    Require(static_cast<bool>(scheduler.RegisterRootSystemHost(root)),
            "Could not connect the legacy ownership root.");

    std::atomic<std::size_t> destructions{0};
    std::atomic<bool> reentered{false};
    auto firstUpdate = root.BeginUpdate();
    auto command = firstUpdate.Bind<ReentrantCommand>(
        {.Name = "Scheduler.Ownership.Reentrant"},
        &scheduler,
        &destructions,
        &reentered);
    Require(command && firstUpdate.Commit() && scheduler.Prepare(),
            "Could not publish the first legacy ownership graph.");
    Require(static_cast<bool>(scheduler.Run(16)),
            "Could not execute unchanged legacy Epochs before retirement.");

    auto secondUpdate = root.BeginUpdate();
    Require(secondUpdate.Remove(command.Value()) &&
                secondUpdate.Bind<PassiveCommand>(
                    {.Name = "Scheduler.Ownership.Passive"}) &&
                secondUpdate.Commit(),
            "Could not replace the legacy ownership command.");
    Require(destructions == 0,
            "The retired command was released before graph publication.");
    Require(static_cast<bool>(scheduler.Prepare()) && destructions == 1 &&
                reentered,
            "Legacy graph retirement destroyed a command under the plan mutex.");
    Require(static_cast<bool>(scheduler.UnregisterRootSystemHost(root)),
            "Could not disconnect the legacy ownership root.");
}

void TestPublishedCandidatePlanCleanupReentry() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    std::atomic<std::size_t> firstRuns{0};
    std::atomic<std::size_t> secondRuns{0};
    auto firstV1 = MakeStableUnit(1, 1, firstRuns);
    auto secondV1 = MakeStableUnit(
        2, 1, secondRuns, std::make_shared<int>(1));
    auto baseline = scheduler.SubmitPlan(
        MakeStablePlan(1, firstV1, secondV1));
    const auto waitReady = [&](ExecutionBuildTicket ticket) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto status = scheduler.QueryBuild(ticket);
            if (status.State != ExecutionBuildState::Pending) return status;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ExecutionBuildStatus{};
    };
    Require(baseline &&
                waitReady(baseline.Value()).State ==
                    ExecutionBuildState::Ready &&
                scheduler.QueuePublication(baseline.Value()) &&
                scheduler.Run(1),
            "Could not publish the stable ownership baseline.");
    Require(static_cast<bool>(scheduler.Run(16)),
            "Could not execute unchanged compiled Epochs before candidate cleanup.");

    std::atomic<std::size_t> destructions{0};
    std::atomic<bool> reentered{false};
    auto lifetime = std::make_shared<ReentrantLifetime>();
    lifetime->Owner = &scheduler;
    lifetime->Destructions = &destructions;
    lifetime->Reentered = &reentered;
    std::weak_ptr<ReentrantLifetime> observed = lifetime;
    auto firstV2 = MakeStableUnit(1, 2, firstRuns);
    auto unchangedCandidate = MakeStableUnit(
        2, 1, secondRuns, lifetime);
    auto candidatePlan = MakeStablePlan(
        2, firstV2, unchangedCandidate);
    auto candidate = scheduler.SubmitPlan(candidatePlan);
    candidatePlan.reset();
    firstV2.reset();
    unchangedCandidate.reset();
    lifetime.reset();
    Require(candidate &&
                waitReady(candidate.Value()).State ==
                    ExecutionBuildState::Ready &&
                scheduler.QueuePublication(candidate.Value()) &&
                scheduler.Run(1),
            "Could not publish the candidate cleanup probe.");
    Require(observed.expired() && destructions == 1 && reentered,
            "A published candidate Plan released CodeLifetime under the Scheduler registry mutex.");
}

void TestPreparingPublicationDoesNotBlockBoundary() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);

    PublicationInterleave interleave;
    std::atomic<std::size_t> oldRuns{0};
    std::atomic<std::size_t> newRuns{0};
    const auto initial = SubmitReady(scheduler, 1, oldRuns, &interleave);
    Require(static_cast<bool>(scheduler.QueuePublication(initial)),
            "Could not queue the initial preparation-interleave plan.");
    Require(static_cast<bool>(scheduler.Run(1)) && oldRuns == 1,
            "Could not publish and execute the initial interleave graph.");

    const auto replacement = SubmitReady(scheduler, 2, newRuns);
    auto reservation = scheduler.ReservePublication(replacement);
    Require(static_cast<bool>(reservation),
            "Could not reserve the replacement publication slot.");

    ActivePublicationInterleave = &interleave;
    scheduler_test::SetPublicationPreparingHook(
        &PausePublicationPreparation);
    scheduler_test::SetBoundaryPhaseHook(
        &ReleasePreparationAfterBoundary);
    std::atomic<bool> queued{false};
    std::jthread queueWorker(
        [&, owned = std::move(reservation).Value()]() mutable {
            while (!interleave.StartQueue.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            queued.store(
                static_cast<bool>(scheduler.QueuePublication(
                    std::move(owned))),
                std::memory_order_release);
        });
    interleave.Enabled.store(true, std::memory_order_release);
    const auto run = scheduler.Run(1);
    queueWorker.join();
    scheduler_test::SetBoundaryPhaseHook(nullptr);
    scheduler_test::SetPublicationPreparingHook(nullptr);
    ActivePublicationInterleave = nullptr;

    const auto replacementStatus = scheduler.QueryBuild(replacement);
    const auto snapshot = scheduler.Snapshot();
    Require(run && queued.load(std::memory_order_acquire) &&
                oldRuns == 2 && newRuns == 0 &&
                replacementStatus.State == ExecutionBuildState::Queued &&
                snapshot.BoundaryPublicationDeferredCount == 1 &&
                events.Count("scheduler.boundary_publication_deferred") == 1,
            "A Preparing publication blocked, disappeared, or starved at EpochBoundary.");
    Require(static_cast<bool>(scheduler.Run(1)) && oldRuns == 3 &&
                newRuns == 0 && scheduler.QueryBuild(replacement).State ==
                                    ExecutionBuildState::Published,
            "The replacement graph did not publish at the next EpochBoundary.");
    Require(static_cast<bool>(scheduler.Run(1)) && newRuns == 1,
            "The replacement graph did not execute after publication.");
}

struct BoundaryLockProbe final {
    std::mutex Mutex;
    std::condition_variable Wake;
    bool Entered = false, Locked = false, Exited = false, TimedOut = false;
};
BoundaryLockProbe* ActiveBoundaryLockProbe = nullptr;
void ObserveContendedBoundary(scheduler_test::BoundaryPhase phase) noexcept {
    auto* probe = ActiveBoundaryLockProbe;
    if (!probe) return;
    std::unique_lock lock(probe->Mutex);
    if (phase == scheduler_test::BoundaryPhase::Enter) {
        probe->Entered = true;
        probe->Wake.notify_all();
        if (!probe->Wake.wait_for(lock, std::chrono::seconds(2), [&] { return probe->Locked; }))
            probe->TimedOut = true;
    } else if (phase == scheduler_test::BoundaryPhase::Exit) {
        probe->Exited = true;
        probe->Wake.notify_all();
    }
}

void TestBoundaryDoesNotWaitForRegistry(bool visibility, bool replacement, ExecutionMode mode) {
    auto events = std::make_unique<EventLog>();
    Executor executor;
    SchedulerConfig config; config.Mode = mode;
    Scheduler scheduler(executor, *events, config);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    std::atomic<std::size_t> oldRuns{0}, newRuns{0};
    const auto baseline = SubmitReady(scheduler, 1, oldRuns);
    Require(scheduler.QueuePublication(baseline) && scheduler.Run(1), "boundary contention baseline failed");
    ExecutionBuildTicket candidate;
    if (replacement) {
        candidate = SubmitReady(scheduler, 2, newRuns);
        Require(static_cast<bool>(scheduler.QueuePublication(candidate)), "boundary contention candidate failed");
    }
    BoundaryLockProbe probe;
    ActiveBoundaryLockProbe = &probe;
    scheduler_test::SetBoundaryPhaseHook(ObserveContendedBoundary);
    std::thread holder([&] {
        {
            std::unique_lock lock(probe.Mutex);
            if (!probe.Wake.wait_for(lock, std::chrono::seconds(2), [&] { return probe.Entered; })) {
                probe.TimedOut = true;
                return;
            }
        }
        const auto waitForExit = [&] {
            std::unique_lock lock(probe.Mutex);
            probe.Locked = true;
            probe.Wake.notify_all();
            if (!probe.Wake.wait_for(lock, std::chrono::seconds(2), [&] { return probe.Exited; }))
                probe.TimedOut = true;
        };
        if (visibility) {
            std::unique_lock lock(scheduler_test::ColdStartupAccess::Gate(scheduler)->Mutex);
            waitForExit();
        } else {
            auto lock = scheduler_test::ColdStartupAccess::RegistryLock(scheduler);
            waitForExit();
        }
    });
    const auto run = scheduler.Run(1);
    holder.join();
    scheduler_test::SetBoundaryPhaseHook(nullptr);
    ActiveBoundaryLockProbe = nullptr;
    Require(run && !probe.TimedOut && probe.Exited && oldRuns == 2,
        "EpochBoundary waited for a visibility reader or build registry lock");
    if (replacement) {
        Require(scheduler.QueryBuild(candidate).State == (visibility ? ExecutionBuildState::Queued : ExecutionBuildState::Published),
            "contended publication lost its original candidate or published through a reader");
        Require(static_cast<bool>(scheduler.Run(1)), "deferred boundary retry failed");
        Require(scheduler.QueryBuild(candidate).State == ExecutionBuildState::Published,
            "deferred boundary did not publish after the reader returned");
        Require(static_cast<bool>(scheduler.Run(1)) && newRuns != 0,
            "deferred candidate never executed");
    }
}

void TestBoundaryLockContention() {
    for (const auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        TestBoundaryDoesNotWaitForRegistry(true, false, mode);
        TestBoundaryDoesNotWaitForRegistry(true, true, mode);
        TestBoundaryDoesNotWaitForRegistry(false, true, mode);
    }
}

void TestInitialPreparingPublicationReturnsBusyAndRetries() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);

    PublicationInterleave interleave;
    std::atomic<std::size_t> runs{0};
    const auto ticket = SubmitReady(scheduler, 1, runs);
    auto reservation = scheduler.ReservePublication(ticket);
    Require(static_cast<bool>(reservation),
            "Could not reserve the initial publication slot.");

    ActivePublicationInterleave = &interleave;
    scheduler_test::SetPublicationPreparingHook(
        &PausePublicationPreparation);
    scheduler_test::SetBoundaryPhaseHook(
        &ReleasePreparationAfterBoundary);
    std::atomic<bool> queued{false};
    std::jthread queueWorker(
        [&, owned = std::move(reservation).Value()]() mutable {
            while (!interleave.StartQueue.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            queued.store(
                static_cast<bool>(scheduler.QueuePublication(
                    std::move(owned))),
                std::memory_order_release);
        });
    const auto first = scheduler.Run(
        1,
        SchedulerEpochPreparationHook{
            &interleave,
            [](void* context) noexcept {
                auto& state = *static_cast<PublicationInterleave*>(context);
                state.StartQueue.store(true, std::memory_order_release);
                while (!state.Preparing.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                return true;
            },
        });
    queueWorker.join();
    scheduler_test::SetBoundaryPhaseHook(nullptr);
    scheduler_test::SetPublicationPreparingHook(nullptr);
    ActivePublicationInterleave = nullptr;

    Require(!first &&
                first.GetError().Code() ==
                    "scheduler.boundary_publication_busy" &&
                queued.load(std::memory_order_acquire) &&
                scheduler.QueryBuild(ticket).State ==
                    ExecutionBuildState::Queued &&
                runs == 0,
            "An initial Preparing publication blocked or lost its retryable candidate.");
    Require(static_cast<bool>(scheduler.Run(1)) && runs == 1 &&
                scheduler.QueryBuild(ticket).State ==
                    ExecutionBuildState::Published,
            "The retained initial publication did not publish on the next Run.");
}

void TestInitialEmptyToPreparingReturnsBusyAndRetries() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);

    PublicationInterleave interleave;
    std::atomic<std::size_t> runs{0};
    const auto ticket = SubmitReady(scheduler, 1, runs);
    auto reservation = scheduler.ReservePublication(ticket);
    Require(static_cast<bool>(reservation),
            "Could not reserve the Empty-to-Preparing publication slot.");

    ActivePublicationInterleave = &interleave;
    scheduler_test::SetInitialPublicationEmptyObservedHook(
        &WaitForPreparingAfterInitialEmpty);
    scheduler_test::SetPublicationPreparingHook(
        &PausePublicationPreparation);
    scheduler_test::SetBoundaryPhaseHook(
        &ReleasePreparationAfterBoundary);
    std::atomic<bool> queued{false};
    std::jthread queueWorker(
        [&, owned = std::move(reservation).Value()]() mutable {
            while (!interleave.StartQueue.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            queued.store(
                static_cast<bool>(scheduler.QueuePublication(
                    std::move(owned))),
                std::memory_order_release);
        });

    const auto first = scheduler.Run(1);
    queueWorker.join();
    scheduler_test::SetBoundaryPhaseHook(nullptr);
    scheduler_test::SetPublicationPreparingHook(nullptr);
    scheduler_test::SetInitialPublicationEmptyObservedHook(nullptr);
    ActivePublicationInterleave = nullptr;

    Require(!first &&
                first.GetError().Code() ==
                    "scheduler.boundary_publication_busy" &&
                queued.load(std::memory_order_acquire) &&
                scheduler.QueryBuild(ticket).State ==
                    ExecutionBuildState::Queued &&
                runs == 0,
            "The initial Empty-to-Preparing interleave lost its retryable publication.");
    Require(static_cast<bool>(scheduler.Run(1)) && runs == 1,
            "The Empty-to-Preparing publication did not run after retry.");
}

void TestInitialEmptyToQueuedPublishes() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);

    PublicationInterleave interleave;
    std::atomic<std::size_t> runs{0};
    const auto ticket = SubmitReady(scheduler, 1, runs);
    auto reservation = scheduler.ReservePublication(ticket);
    Require(static_cast<bool>(reservation),
            "Could not reserve the Empty-to-Queued publication slot.");

    ActivePublicationInterleave = &interleave;
    scheduler_test::SetInitialPublicationEmptyObservedHook(
        &WaitForQueuedAfterInitialEmpty);
    std::jthread queueWorker(
        [&, owned = std::move(reservation).Value()]() mutable {
            while (!interleave.StartQueue.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            const auto result = scheduler.QueuePublication(std::move(owned));
            interleave.Queued.store(
                static_cast<bool>(result), std::memory_order_release);
        });

    const auto run = scheduler.Run(1);
    queueWorker.join();
    scheduler_test::SetInitialPublicationEmptyObservedHook(nullptr);
    ActivePublicationInterleave = nullptr;

    Require(run && interleave.Queued.load(std::memory_order_acquire) &&
                runs == 1 && scheduler.QueryBuild(ticket).State ==
                                 ExecutionBuildState::Published,
            "The initial Empty-to-Queued interleave did not publish before execution.");
}

void TestInitialLegacyClaimRejectsConcurrentQueue() {
    EventLog events;
    Executor executor;
    SchedulerSystemHost root(
        "Scheduler.Ownership.InitialLegacy", ModuleHandle{});
    Scheduler scheduler(executor, events);
    Require(static_cast<bool>(scheduler.RegisterRootSystemHost(root)),
            "Could not connect the initial legacy claim root.");
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    auto rootUpdate = root.BeginUpdate();
    Require(rootUpdate.Bind<PassiveCommand>(
                {.Name = "Scheduler.Ownership.InitialLegacy"}) &&
                rootUpdate.Commit(),
            "Could not prepare the initial legacy claim graph.");

    PublicationInterleave interleave;
    std::atomic<std::size_t> runs{0};
    const auto ticket = SubmitReady(scheduler, 1, runs);
    auto reservation = scheduler.ReservePublication(ticket);
    Require(static_cast<bool>(reservation),
            "Could not reserve the concurrent initial publication.");
    ActivePublicationInterleave = &interleave;
    scheduler_test::SetBoundaryPhaseHook(&StartQueueDuringLegacyBuild);
    std::atomic<bool> queueSucceeded{true};
    std::jthread queueWorker(
        [&, owned = std::move(reservation).Value()]() mutable {
            while (!interleave.StartQueue.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            queueSucceeded.store(
                static_cast<bool>(scheduler.QueuePublication(
                    std::move(owned))),
                std::memory_order_release);
            interleave.QueueAttempted.store(true, std::memory_order_release);
        });

    const auto legacyRun = scheduler.Run(1);
    queueWorker.join();
    scheduler_test::SetBoundaryPhaseHook(nullptr);
    ActivePublicationInterleave = nullptr;
    Require(legacyRun &&
                interleave.QueueAttempted.load(std::memory_order_acquire) &&
                !queueSucceeded.load(std::memory_order_acquire) &&
                scheduler.QueryBuild(ticket).State ==
                    ExecutionBuildState::Ready &&
                runs == 0,
            "A concurrent Queue bypassed the initial legacy preparation claim.");
    Require(static_cast<bool>(scheduler.QueuePublication(ticket)) &&
                scheduler.Run(1) &&
                scheduler.QueryBuild(ticket).State ==
                    ExecutionBuildState::Published &&
                runs == 1 && scheduler.Run(1) && runs == 2,
            "The candidate could not retry after the initial legacy claim released.");
    Require(static_cast<bool>(scheduler.UnregisterRootSystemHost(root)),
            "Could not disconnect the initial legacy claim root.");
}

void TestRetainedExecutionKeepsPublicationBudget() {
    auto events = std::make_unique<EventLog>();
    Executor executor;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(made), "Could not create the execution metadata budget ledger.");
    auto ledger = std::move(made).Value();
    SchedulerSystemHost root("ExecutionBudget.Owner", ModuleHandle{});
    std::atomic<std::size_t> runs{0};
    Scheduler scheduler(executor, *events, {}, ledger.get());
    Require(static_cast<bool>(scheduler.RegisterRootSystemHost(root)), "Could not register the execution budget root.");
    int boundary = 0; InstallBoundary(scheduler, &boundary);
    auto submitted = scheduler.SubmitPlan(MakeStablePlan(1,
        MakeStableUnit(1, 1, runs), MakeStableUnit(2, 1, runs)));
    Require(static_cast<bool>(submitted), "Could not submit the execution budget plan.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Pending &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Ready &&
                scheduler.QueuePublication(submitted.Value()) && scheduler.Run(1) && runs == 2,
            "Could not publish the execution metadata budget probe.");
    scheduler.DrainRetiredPublications();
    auto prepared = scheduler.PrepareAsyncQuiesce();
    Require(prepared && prepared.Value()->ExecutionOwner, "Could not retain the original execution through its quiesce handle.");
    auto retained = prepared.Value()->ExecutionOwner;
    std::weak_ptr<ActiveExecutionSet> weakExecution = retained;
    Require(scheduler.AbortAsyncQuiesce(prepared.Value()).IsSuccess(), "Could not finish the execution budget observation's Prepare/Abort pair.");
    prepared.Value().reset();
    Require(scheduler.UnregisterRootSystemHost(root).IsSuccess(), "Could not clear the execution budget root.");
    const auto partitions = retained->Partitions.size();
    const auto sources = ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)]
        .Values[BudgetValueKindIndex(BudgetValueKind::Estimated)].Sources;
    std::cout << "Retained execution metadata budget: partitions=" << partitions << " sources=" << sources << '\n';
    Require(partitions == 2 && sources >= partitions + 1,
            "The retained execution outlived its publication metadata charge.");
    retained.reset();
    Require(weakExecution.expired() && ledger->Snapshot().Global.ChargedBytes == 0 &&
                ledger->Snapshot().Global.ReservedBytes == 0,
            "The final execution owner did not return publication and compiled storage budgets.");
}

void TestRunPreparationStopSurvivesAdmission(bool initial, bool boundaryStop = false,
    ExecutionMode mode = ExecutionMode::Parallel) {
    auto events = std::make_unique<EventLog>();
    Executor executor;
    SchedulerSystemHost root("RunPreparation.Stop", ModuleHandle{});
    std::atomic<std::size_t> runs{0};
    Scheduler scheduler(executor, *events, SchedulerConfig{.Mode = mode});
    Require(scheduler.RegisterRootSystemHost(root).IsSuccess(), "Run-stop root registration failed.");
    struct Preparation { Scheduler* Owner; unsigned Calls = 0, Boundaries = 0; } preparation{&scheduler};
    int boundary = 0;
    if (boundaryStop) {
        Require(scheduler.SetEpochBoundaryHandler({&preparation, [](void* context) noexcept {
            auto& value = *static_cast<Preparation*>(context);
            ++value.Boundaries;
            value.Owner->RequestStop();
        }, [](void*) noexcept {}, {}, [](void*) noexcept { return true; }}).IsSuccess(),
            "Run-stop initial boundary registration failed.");
    } else InstallBoundary(scheduler, &boundary);
    auto submitted = scheduler.SubmitPlan(MakePlan(1, runs));
    Require(submitted.IsSuccess(), "Run-stop plan submission failed.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Pending &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Ready &&
                scheduler.QueuePublication(submitted.Value()), "Run-stop plan did not queue.");
    if (!initial) Require(scheduler.Run(1).IsSuccess(), "Run-stop warmup failed.");
    const auto epochs = scheduler.Snapshot().Epochs;
    const auto executed = runs.load();
    const SchedulerEpochPreparationHook hook{&preparation, [](void* context) noexcept {
        auto& value = *static_cast<Preparation*>(context);
        ++value.Calls;
        value.Owner->RequestStop();
        return true;
    }};
    const auto stopped = scheduler.Run(2, boundaryStop ? SchedulerEpochPreparationHook{} : hook);
    const auto stoppedBoundaries = preparation.Boundaries;
    const auto stoppedRuns = runs.load() - executed;
    const auto stoppedEpochs = scheduler.Snapshot().Epochs - epochs;
    const bool releasedAdmission = !scheduler.IsRunning();
    const auto restarted = scheduler.Run(1);
    const bool nextRunValid = restarted && restarted.Value().Epochs == 1 &&
        runs.load() == executed + stoppedRuns + 1;
    std::cout << "Run preparation stop: mode=" << ExecutionModeName(stopped ? stopped.Value().Mode : mode)
              << " initial=" << initial << " boundary_stop=" << boundaryStop
              << " prepare_calls=" << preparation.Calls << " initial_boundaries=" << stoppedBoundaries
              << " stopped_epochs=" << stoppedEpochs << " stopped_runs=" << stoppedRuns
              << " admission_released=" << releasedAdmission << " next_run_valid=" << nextRunValid << '\n';
    Require(stopped && stopped.Value().Epochs == 0 && stopped.Value().Mode == mode &&
                preparation.Calls == (boundaryStop ? 0u : 1u) &&
                (!boundaryStop || stoppedBoundaries == 1) && stoppedEpochs == 0 &&
                stoppedRuns == 0 && releasedAdmission && nextRunValid,
            "Run discarded a stop request made by its admitted preparation callback.");
}

void TestRetiredPlanDoesNotPinIndependentClosure() {
    auto events = std::make_unique<EventLog>();
    Executor executor;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(made.IsSuccess(), "Retired plan budget ledger creation failed.");
    auto ledger = std::move(made).Value();
    SchedulerSystemHost root("RetiredPlan.Isolation", ModuleHandle{});
    std::atomic<std::size_t> runs{0};
    Scheduler scheduler(executor, *events, {}, ledger.get());
    Require(scheduler.RegisterRootSystemHost(root).IsSuccess(), "Retired plan root registration failed.");
    int boundary = 0; InstallBoundary(scheduler, &boundary);
    const auto publish = [&](std::shared_ptr<const RuntimePlanSnapshot> plan) {
        auto submitted = scheduler.SubmitPlan(std::move(plan));
        Require(submitted.IsSuccess(), "Retired plan isolation submission failed.");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Pending &&
               std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        const auto ready = scheduler.QueryBuild(submitted.Value());
        Require(ready.State == ExecutionBuildState::Ready && scheduler.QueuePublication(submitted.Value()) &&
                    scheduler.Run(1), "Retired plan isolation publication failed.");
        scheduler.DrainRetiredPublications();
        return ready;
    };
    auto oldLeftCode = std::make_shared<int>(1);
    auto oldRightCode = std::make_shared<int>(2);
    std::weak_ptr<const void> weakLeft = oldLeftCode, weakRight = oldRightCode;
    const ModuleGenerationOwner owner{ModuleHandle{301, 1}, 1};
    const WorldHandle world{401, 1};
    AsyncRuntimeGrant grant;
    grant.Scope = AsyncScopeIdentity::World(world);
    grant.GrantedFeatures = AsyncWorkHostFeatures;
    grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
    grant.WorkBudgetBytes = grant.ResultBudgetBytes = 1024;
    grant.PackageRevision = 1; grant.PolicyRevision = AsyncHostPolicyRevision;
    grant.DeclarationHash = 11; grant.ManifestFingerprint = 12; grant.PlanInputFingerprint = 13;
    TestAttachHostSelection(grant);
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    RuntimePlanPublicationMetadata publication;
    publication.Scope = RuntimePlanUnitScopeKind::World;
    publication.World = world; publication.AsyncScope = grant.Scope;
    publication.ModulePins.push_back({owner, ModuleGenerationPolicy::MultiGeneration, false,
        grant.GrantedFeatures, grant});
    auto left = MakeStableUnit(1, 1, runs, oldLeftCode, publication);
    auto right = MakeStableUnit(2, 1, runs, oldRightCode);
    publish(MakeStablePlan(1, left, right));
    auto observation = scheduler.PrepareAsyncQuiesce();
    Require(observation && observation.Value()->ExecutionOwner &&
                observation.Value()->ExecutionOwner->Partitions.size() == 2,
            "Retired plan isolation did not produce two independent partitions.");
    auto execution = observation.Value()->ExecutionOwner;
    std::shared_ptr<CompiledExecutionPartition> partition;
    for (const auto& candidate : execution->Partitions)
        if (candidate->AsyncState() != nullptr) {
            Require(partition == nullptr, "Retired plan fixture has more than one async partition.");
            partition = candidate;
        }
    Require(partition && partition->AsyncScopes().size() == 1 &&
                partition->AsyncScopes().front().Owner == owner &&
                partition->AsyncScopes().front().Scope == grant.Scope,
            "Retired plan isolation did not locate the left partition.");
    Require(scheduler.AbortAsyncQuiesce(observation.Value()).IsSuccess(), "Retired plan observation Abort failed.");
    observation.Value().reset();
    auto* async = partition->AsyncState();
    Require(async != nullptr, "Retired plan fixture omitted the actual async Host declaration.");
    AsyncWorkRequest request{owner, world, {{9501, 1, 1}, 0}, 1, 1,
        AsyncWorkKind::ExternalCompletion, false, 8, oldLeftCode};
    request.ExecutionSet = execution->ExecutionIdentity;
    request.PlanGeneration = execution->PlanGeneration;
    request.Partition = partition->Id().Value;
    auto work = async->BeginWork(std::move(request));
    Require(work && async->StartWork(work.Value()), "Retired plan left Work did not start.");
    const AsyncResultPayload payload{MakeTypeId("test.retired.plan.result"), 1, {std::byte{1}}};
    Require(async->SignalCompletion(work.Value(), 1, payload) && async->DrainCompletions().Completed == 1,
            "Retired plan left result did not complete.");
    auto observed = async->QueryWork(work.Value());
    Require(observed.IsSuccess(), "Retired plan left Work observation failed.");
    auto borrowed = async->BorrowResult(observed.Value().Result, owner, world, payload.Type, 1);
    Require(borrowed.IsSuccess(), "Retired plan left result did not borrow.");
    auto borrow = std::move(borrowed).Value();
    execution.reset(); left.reset(); oldLeftCode.reset(); oldRightCode.reset();
    auto replacementLeft = MakeStableUnit(1, 2, runs);
    const auto leftChange = publish(MakeStablePlan(2, replacementLeft, right));
    const bool leftBlocked = scheduler.HasAsyncRetirementBlocker(owner, world);
    const auto rightChange = publish(MakeStablePlan(3, replacementLeft, MakeStableUnit(2, 2, runs)));
    right.reset();
    scheduler.DrainRetiredPublications();
    const bool rightReleasedWhileLeftBlocked = weakRight.expired();
    const bool originalLeftRetained = !weakLeft.expired() && scheduler.HasAsyncRetirementBlocker(owner, world);
    const auto graphSources = [&] {
        return ledger->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)]
            .Values[BudgetValueKindIndex(BudgetValueKind::Estimated)].Sources;
    };
    const auto sourcesWhileBlocked = graphSources();
    // Always finish the ordinary Result borrow before any assertion can unwind
    // the Scheduler. No task or callback points into a failed test's stack.
    borrow = {};
    scheduler.DrainRetiredPublications();
    // The old compiled partition is still held locally. Only its retired
    // execution container's original publication reservation can return here.
    const auto sourcesAfterBorrow = graphSources();
    const bool originalPublicationFeeHeld = sourcesWhileBlocked == sourcesAfterBorrow + 1;
    partition.reset();
    const bool releasedAfterBorrow = weakLeft.expired() && weakRight.expired() &&
        !scheduler.HasAsyncRetirementBlocker(owner, world);
    std::cout << "Retired plan isolation: left_reused=" << leftChange.ReusedPartitions
              << " right_reused=" << rightChange.ReusedPartitions << " left_blocked=" << leftBlocked
              << " left_retained=" << originalLeftRetained << " right_released_while_left_blocked="
              << rightReleasedWhileLeftBlocked << " released_after_borrow=" << releasedAfterBorrow
              << " publication_fee_held=" << originalPublicationFeeHeld << " sources_while_blocked="
              << sourcesWhileBlocked << " sources_after_borrow=" << sourcesAfterBorrow << '\n';
    Require(leftChange.ReusedPartitions == 1 && rightChange.ReusedPartitions == 1 && leftBlocked &&
                originalLeftRetained && rightReleasedWhileLeftBlocked && releasedAfterBorrow && originalPublicationFeeHeld,
            "A closure-local retirement retained another independent closure's old Plan code owner.");
}

void TestBeforeQueueCallbackLifetimeSurvivesClear(bool duringLayout = false) {
    struct State {
        std::mutex Mutex;
        std::condition_variable Condition;
        bool Entered = false, Release = false, Returned = false, TimedOut = false;
        std::atomic<std::size_t> Destroyed{0};
        std::atomic<bool> DestroyedDuringCallback{false}, DestructorReentered{false};
        std::atomic<std::size_t> PlanDestroyed{0};
        std::atomic<bool> PlanQueryReturned{false}, PlanQueryDuringDestruction{false};
        Scheduler* Owner = nullptr;
    };
    struct Context {
        std::shared_ptr<State> Probe;
        ~Context() {
            {
                std::lock_guard lock(Probe->Mutex);
                Probe->DestroyedDuringCallback = Probe->Entered && !Probe->Returned;
            }
            Probe->DestructorReentered = Probe->Owner->CanQueuePublication();
            ++Probe->Destroyed;
        }
    };
    auto probe = std::make_shared<State>();
    auto events = std::make_unique<EventLog>();
    Executor executor;
    SchedulerSystemHost root("BeforeQueue.Owner", ModuleHandle{});
    Scheduler scheduler(executor, *events, {.MaxPendingPublications = 1});
    probe->Owner = &scheduler;
    Require(static_cast<bool>(scheduler.RegisterRootSystemHost(root)), "Could not register the BeforeQueue lifetime root.");
    std::thread planReader;
    struct FinishPlanReader {
        Scheduler& Owner;
        ISystemHost& Root;
        std::thread& Reader;
        ~FinishPlanReader() {
            static_cast<void>(Owner.UnregisterRootSystemHost(Root));
            if (Reader.joinable()) Reader.join();
        }
    } finishPlanReader{scheduler, root, planReader};
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);
    std::atomic<std::size_t> runs{0};
    auto code = std::shared_ptr<void>(new int(7), [probe, &planReader](void* value) {
        planReader = std::thread([probe] {
            static_cast<void>(probe->Owner->CanQueuePublication());
            probe->PlanQueryReturned.store(true, std::memory_order_release);
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!probe->PlanQueryReturned.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        probe->PlanQueryDuringDestruction = probe->PlanQueryReturned.load(std::memory_order_acquire);
        ++probe->PlanDestroyed;
        delete static_cast<int*>(value);
    });
    std::weak_ptr<void> observedCode = code;
    RuntimePlanPublicationMetadata publication;
    if (duringLayout) {
        publication.ResourceLayouts.push_back({
            {ResourceCommandAccessDomain, 1, 1, MakeTypeId("test.queue.layout")}, 1, probe.get(),
            [](const void* opaque, CommandAccessKey, std::uint64_t) noexcept {
                auto& state = *const_cast<State*>(static_cast<const State*>(opaque));
                std::unique_lock lock(state.Mutex);
                state.Entered = true; state.Condition.notify_all();
                if (!state.Condition.wait_for(lock, std::chrono::seconds(3), [&] { return state.Release; }))
                    state.TimedOut = true;
                state.Returned = true;
                return true;
            },
            [](const void*, CommandAccessKey, std::uint64_t) noexcept { return true; },
            [](const void*) noexcept {}, probe});
    }
    const auto submitted = scheduler.SubmitPlan(MakeStablePlan(1,
        MakeStableUnit(1, 1, runs, code, publication), MakeStableUnit(2, 1, runs)));
    publication = {};
    code.reset();
    Require(submitted.IsSuccess(), "Could not submit the BeforeQueue retained-plan probe.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Pending &&
        std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(scheduler.QueryBuild(submitted.Value()).State == ExecutionBuildState::Ready,
        "The BeforeQueue retained-plan probe did not become Ready.");
    const auto ticket = submitted.Value();
    auto reservation = scheduler.ReservePublication(ticket);
    Require(static_cast<bool>(reservation), "Could not reserve the BeforeQueue lifetime slot.");
    auto context = std::make_shared<Context>(); context->Probe = probe;
    std::weak_ptr<Context> observed = context;
    bool queueSucceeded = false;
    std::string queueFailure;
    std::jthread queue([&, owner = std::move(context), reserved = std::move(reservation).Value()]() mutable {
        ExecutionPublicationHooks hooks;
        hooks.Context = owner.get();
        hooks.Lifetime = std::move(owner);
        if (!duringLayout) hooks.BeforeQueueVisible = [](void* opaque) noexcept {
            // Retain only the independent observer, not the callback owner.
            // The bounded barrier models descheduling in an atomic arm callback.
            // Never dereference opaque after another thread may clear the slot.
            auto state = static_cast<Context*>(opaque)->Probe;
            std::unique_lock lock(state->Mutex);
            state->Entered = true; state->Condition.notify_all();
            if (!state->Condition.wait_for(lock, std::chrono::seconds(3), [&] { return state->Release; }))
                state->TimedOut = true;
            state->Returned = true;
            return true;
        };
        const auto result = scheduler.QueuePublication(std::move(reserved), std::move(hooks));
        queueSucceeded = static_cast<bool>(result);
        if (!result) queueFailure = result.GetError().Code();
    });
    struct ReleaseOnExit {
        std::shared_ptr<State> Probe;
        ~ReleaseOnExit() {
            std::lock_guard lock(Probe->Mutex);
            Probe->Release = true; Probe->Condition.notify_all();
        }
    } releaseOnExit{probe};
    bool entered;
    {
        std::unique_lock lock(probe->Mutex);
        entered = probe->Condition.wait_for(lock, std::chrono::seconds(1), [&] { return probe->Entered; });
    }
    const bool cleared = entered && static_cast<bool>(scheduler.UnregisterRootSystemHost(root));
    const bool heldUntilCallbackReturn = !observed.expired() && probe->Destroyed == 0;
    const bool planHeldDuringCallback = !observedCode.expired() && probe->PlanDestroyed == 0;
    {
        std::lock_guard lock(probe->Mutex);
        probe->Release = true; probe->Condition.notify_all();
    }
    queue.join();
    if (planReader.joinable()) planReader.join();
    std::cout << "BeforeQueue callback owner: layout=" << duringLayout << " entered=" << entered << " cleared=" << cleared
              << " held=" << heldUntilCallbackReturn << " destroyed_during=" << probe->DestroyedDuringCallback.load()
              << " destroyed=" << probe->Destroyed.load() << " failure=" << queueFailure
              << " plan_held=" << planHeldDuringCallback << " plan_destroyed=" << probe->PlanDestroyed
              << " plan_query_in_destructor=" << probe->PlanQueryDuringDestruction << '\n';
    Require(entered && cleared && !probe->TimedOut && heldUntilCallbackReturn &&
                !queueSucceeded && queueFailure == "scheduler.publication_reservation_invalid" &&
                !probe->DestroyedDuringCallback && probe->Destroyed == 1 && probe->DestructorReentered &&
                observed.expired() && runs == 0,
            "BeforeQueueVisible lost its independent owner during Clear or retained it after the actual callback returned.");
    Require(planHeldDuringCallback && observedCode.expired() && probe->PlanDestroyed == 1 &&
        probe->PlanQueryDuringDestruction && probe->PlanQueryReturned,
        "QueuePublication released its retained Plan/code owner under the registry mutex after Clear.");
}

void TestQueueVisibleCallbackCannotAffectReusedSlot() {
    EventLog events;
    Executor executor;
    Scheduler scheduler(
        executor,
        events,
        SchedulerConfig{.MaxPendingPublications = 1});
    int boundary = 0;
    InstallBoundary(scheduler, &boundary);

    std::atomic<std::size_t> oldRuns{0};
    std::atomic<std::size_t> newRuns{0};
    QueueVisibleReuseProbe probe;
    auto oldLifetime = std::make_shared<QueueVisibleLifetime>();
    oldLifetime->Probe = &probe;
    std::weak_ptr<QueueVisibleLifetime> observedLifetime = oldLifetime;

    const auto oldTicket = SubmitReady(scheduler, 1, oldRuns);
    auto oldReservation = scheduler.ReservePublication(oldTicket);
    Require(static_cast<bool>(oldReservation),
            "Could not reserve the old callback publication.");
    ExecutionPublicationHooks oldHooks;
    oldHooks.Context = &probe;
    oldHooks.BeforeExecutionSwap = [](void* context) noexcept {
        static_cast<QueueVisibleReuseProbe*>(context)
            ->Commits.fetch_add(1, std::memory_order_relaxed);
    };
    oldHooks.AfterExecutionSwap = [](void*) noexcept {};
    oldHooks.Cancel = [](void* context) noexcept {
        static_cast<QueueVisibleReuseProbe*>(context)
            ->OldCancels.fetch_add(1, std::memory_order_relaxed);
    };
    oldHooks.Lifetime = oldLifetime;
    oldHooks.TryClaimExecutionSwap = [](void*) noexcept { return true; };
    oldHooks.AfterQueueVisible = &PauseAfterQueueVisible;
    oldLifetime.reset();

    std::atomic<bool> oldQueueSucceeded{false};
    std::jthread oldQueueWorker(
        [&, owned = std::move(oldReservation).Value(),
         hooks = std::move(oldHooks)]() mutable {
            oldQueueSucceeded.store(
                static_cast<bool>(scheduler.QueuePublication(
                    std::move(owned), std::move(hooks))),
                std::memory_order_release);
            probe.CallbackReturned.store(true, std::memory_order_release);
        });
    while (!probe.CallbackEntered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    scheduler.CancelBuild(oldTicket);
    Require(scheduler.QueryBuild(oldTicket).State ==
                ExecutionBuildState::Cancelled &&
                probe.OldCancels.load(std::memory_order_acquire) == 1,
            "The old publication did not cancel while its visibility callback was paused.");

    const auto newTicket = SubmitReady(scheduler, 2, newRuns);
    auto newReservation = scheduler.ReservePublication(newTicket);
    Require(static_cast<bool>(newReservation),
            "The finalized publication slot could not be reused.");
    ExecutionPublicationHooks newHooks;
    newHooks.Context = &probe;
    newHooks.BeforeExecutionSwap = [](void* context) noexcept {
        static_cast<QueueVisibleReuseProbe*>(context)
            ->Commits.fetch_add(1, std::memory_order_relaxed);
    };
    newHooks.AfterExecutionSwap = [](void*) noexcept {};
    newHooks.Cancel = [](void* context) noexcept {
        static_cast<QueueVisibleReuseProbe*>(context)
            ->NewCancels.fetch_add(1, std::memory_order_relaxed);
    };
    newHooks.TryClaimExecutionSwap = [](void*) noexcept { return true; };

    PublicationInterleave preparing;
    ActivePublicationInterleave = &preparing;
    scheduler_test::SetPublicationPreparingHook(
        &PausePublicationPreparation);
    std::atomic<bool> newQueueSucceeded{false};
    std::jthread newQueueWorker(
        [&, owned = std::move(newReservation).Value(),
         hooks = std::move(newHooks)]() mutable {
            newQueueSucceeded.store(
                static_cast<bool>(scheduler.QueuePublication(
                    std::move(owned), std::move(hooks))),
                std::memory_order_release);
        });
    while (!preparing.Preparing.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    scheduler.CancelBuild(newTicket);

    probe.ReleaseCallback.store(true, std::memory_order_release);
    while (!probe.CallbackReturned.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    oldQueueWorker.join();
    Require(!probe.LifetimeDestroyedDuringCallback.load(
                std::memory_order_acquire) &&
                probe.LifetimeDestroyed.load(std::memory_order_acquire) &&
                observedLifetime.expired(),
            "AfterQueueVisible outlived its hook Lifetime guard.");

    preparing.ReleasePreparing.store(true, std::memory_order_release);
    newQueueWorker.join();
    scheduler_test::SetPublicationPreparingHook(nullptr);
    ActivePublicationInterleave = nullptr;

    Require(oldQueueSucceeded.load(std::memory_order_acquire) &&
                newQueueSucceeded.load(std::memory_order_acquire) &&
                scheduler.QueryBuild(newTicket).State ==
                    ExecutionBuildState::Cancelled &&
                probe.NewCancels.load(std::memory_order_acquire) == 1 &&
                probe.Commits.load(std::memory_order_acquire) == 0,
            "The old callback consumed the reused slot's cancellation or duplicated publication hooks.");
}

struct ColdLockInterleave {
    std::mutex Mutex;
    std::condition_variable Condition;
    bool Drained = false, EnterPrepare = false, Locked = false, Release = false, TimedOut = false;
    const char* Reason = nullptr;
    int Mode = 0; // release on contention / acquire timeout / cancellation
    bool Contended = false;
    Scheduler* Target = nullptr;
    ExecutionBuildTicket Ticket;
};
ColdLockInterleave* ColdLock = nullptr;
void ObserveColdWorker(scheduler_test::BuildWorkerPhase phase) noexcept {
    auto& p = *ColdLock;
    std::unique_lock lock(p.Mutex);
    if (phase == scheduler_test::BuildWorkerPhase::AfterDrain) {
        p.Drained = true; p.Condition.notify_all();
        if (!p.Condition.wait_for(lock, std::chrono::seconds(3), [&] { return p.EnterPrepare || p.Release; })) p.TimedOut = true;
    } else if (p.Drained && !p.Release) {
        p.Locked = true; p.Condition.notify_all();
        if (!p.Condition.wait_for(lock, std::chrono::seconds(7), [&] { return p.Release; })) p.TimedOut = true;
    }
}
void ObserveColdPrepare(scheduler_test::ColdStartupPreparePhase phase, const char* reason) noexcept {
    auto& p = *ColdLock;
    std::unique_lock lock(p.Mutex);
    if (phase == scheduler_test::ColdStartupPreparePhase::Before) {
        p.EnterPrepare = true; p.Condition.notify_all();
        if (!p.Condition.wait_for(lock, std::chrono::seconds(3), [&] { return p.Locked; })) p.TimedOut = true;
    } else if (phase == scheduler_test::ColdStartupPreparePhase::LockContended) {
        p.Contended = true;
        if (p.Mode != 1) { p.Release = true; p.Condition.notify_all(); }
        if (p.Mode == 2) {
            lock.unlock();
            p.Target->CancelBuild(p.Ticket); // Genuine cancellation while Prepare owns no registry lock.
        }
    } else {
        p.Reason = reason; p.Release = true; p.Condition.notify_all();
    }
}
void TestColdStartupIdleWorkerContention(int mode) {
    ColdLockInterleave interleave;
    interleave.Mode = mode;
    ColdLock = &interleave;
    struct ClearHooks {
        ~ClearHooks() {
            scheduler_test::SetBuildWorkerPhaseHook(nullptr);
            scheduler_test::SetColdStartupPrepareHook(nullptr);
            ColdLock = nullptr;
        }
    } clear;
    EventLog events;
    Executor executor;
    SchedulerConfig config; config.MaxConcurrentBuilds = 1;
    Scheduler scheduler(executor, events, config);
    interleave.Target = &scheduler;
    using Access = scheduler_test::ColdStartupAccess;
    Require(Access::Claim(scheduler, &interleave).IsSuccess(), "Cold owner claim failed.");
    scheduler_test::SetBuildWorkerPhaseHook(ObserveColdWorker);
    scheduler_test::SetColdStartupPrepareHook(ObserveColdPrepare);
    std::atomic<std::size_t> runs{0};
    auto ticket = Access::Submit(scheduler, &interleave, MakePlan(1, runs));
    Require(ticket.IsSuccess(), "Cold build admission failed.");
    interleave.Ticket = ticket.Value();
    struct Counts { unsigned Cancels = 0, Commits = 0, After = 0; } counts;
    ExecutionPublicationHooks hooks; hooks.Context = &counts;
    hooks.Cancel = [](void* p) noexcept { ++static_cast<Counts*>(p)->Cancels; };
    hooks.BeforeExecutionSwap = [](void* p) noexcept { ++static_cast<Counts*>(p)->Commits; };
    hooks.AfterExecutionSwap = [](void* p) noexcept { ++static_cast<Counts*>(p)->After; };
    hooks.TryClaimExecutionSwap = [](void*) noexcept { return true; };
    const auto start = std::chrono::steady_clock::now();
    auto published = Access::Publish(scheduler, &interleave, ticket.Value(), std::move(hooks));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    bool lockEvidence;
    {
        std::lock_guard lock(interleave.Mutex);
        lockEvidence = !interleave.TimedOut && interleave.Locked && interleave.Contended && interleave.Reason;
        std::cerr << "cold regression mode=" << mode << ": drained=" << interleave.Drained << " before=" << interleave.EnterPrepare
            << " locked=" << interleave.Locked << " timeout=" << interleave.TimedOut
            << " reason=" << (interleave.Reason ? interleave.Reason : "unset")
            << " result=" << (published ? "success" : published.GetError().Code())
            << " message=" << (published ? "" : published.GetError().Message()) << '\n';
        interleave.Release = true; interleave.Condition.notify_all();
    }
    Require(lockEvidence,
        "Cold wait did not observe the controlled worker contention.");
    if (mode == 0) {
        Require(published.IsSuccess() && counts.Cancels == 0 && counts.Commits == 1 && counts.After == 1 &&
            scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Published,
            "The original cold ticket did not publish exactly once after transient contention.");
    } else {
        const auto expected = mode == 1 ? "cold-lock-timeout" : "cold-ticket-not-queued";
        Require(!published && published.GetError().Code() == "scheduler.cold_startup_batch_failed" &&
            std::strcmp(interleave.Reason, expected) == 0 && counts.Cancels == 1 && counts.Commits == 0 &&
            counts.After == 0 && scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Cancelled,
            "Cold timeout/cancellation lost exact reason, cleanup or terminal identity.");
    }
    Require(elapsed < std::chrono::seconds(7) && runs == 0,
        "Controlled acquisition exceeded its bound or ran commands before Epoch.");
    std::cout << "cold-start regression: mode=" << mode << ", reason=" << interleave.Reason
        << ", cancels=" << counts.Cancels << ", commits=" << counts.Commits << ", runs=" << runs << '\n';
    Access::Release(scheduler, &interleave);
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--boundary-lock") {
            TestBoundaryLockContention();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--run-preparation-stop") {
            for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                TestRunPreparationStopSurvivesAdmission(true, false, mode);
                TestRunPreparationStopSurvivesAdmission(false, false, mode);
                TestRunPreparationStopSurvivesAdmission(true, true, mode);
            }
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--retired-plan-isolation") {
            TestRetiredPlanDoesNotPinIndependentClosure();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--execution-metadata-budget") {
            TestRetainedExecutionKeepsPublicationBudget();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--before-queue-lifetime") {
            TestBeforeQueueCallbackLifetimeSurvivesClear();
            TestBeforeQueueCallbackLifetimeSurvivesClear(true);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--initial-cancel") {
            TestInitialPublicationCancellationDefersCleanup();
            TestInitialPublicationCancellationDefersCleanup(true);
            TestPreparationFailureFinalizesDeferredCancellation(false);
            TestPreparationFailureFinalizesDeferredCancellation(true);
            TestColdStartupArmRejectionReturnsSlot();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--cold-start-lock") {
            for (int mode = 0; mode < 3; ++mode) TestColdStartupIdleWorkerContention(mode);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--build-budget-tail") {
            TestBuildBudgetHeldThroughPayloadDestruction();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--build-clear-reentry") {
            TestClearKeepsBuildAdmissionClosed();
            return 0;
        }
        TestClearKeepsBuildAdmissionClosed();
        TestClearKeepsBuildAdmissionClosed(true);
        TestBuildBudgetHeldThroughPayloadDestruction();
        TestBuildTerminalPayloadCleanup(true, true);
        TestBuildTerminalPayloadCleanup(false, true);
        TestBuildTerminalPayloadCleanup(true, false);
        TestCancelAndHistoryTrimReentry();
        TestHandlerClearReentry();
        TestQueuedPublicationClearReentry();
        TestIdleFinalizationThenPublicationCancellation();
        TestInitialPublicationCancellationDefersCleanup();
        TestInitialPublicationCancellationDefersCleanup(true);
        TestPreparationFailureFinalizesDeferredCancellation(false);
        TestPreparationFailureFinalizesDeferredCancellation(true);
        TestColdStartupArmRejectionReturnsSlot();
        TestReservationOutlivesScheduler();
        TestLegacyGraphRetirementReentry();
        TestPublishedCandidatePlanCleanupReentry();
        TestPreparingPublicationDoesNotBlockBoundary();
        TestBoundaryLockContention();
        TestInitialPreparingPublicationReturnsBusyAndRetries();
        TestInitialEmptyToPreparingReturnsBusyAndRetries();
        TestInitialEmptyToQueuedPublishes();
        TestInitialLegacyClaimRejectsConcurrentQueue();
        TestRetainedExecutionKeepsPublicationBudget();
        for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
            TestRunPreparationStopSurvivesAdmission(true, false, mode);
            TestRunPreparationStopSurvivesAdmission(false, false, mode);
            TestRunPreparationStopSurvivesAdmission(true, true, mode);
        }
        TestRetiredPlanDoesNotPinIndependentClosure();
        TestBeforeQueueCallbackLifetimeSurvivesClear();
        TestBeforeQueueCallbackLifetimeSurvivesClear(true);
        TestQueueVisibleCallbackCannotAffectReusedSlot();
        std::cout << "scheduler ownership tests passed\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "scheduler ownership test failed: "
                  << exception.what() << '\n';
        return 1;
    }
}
