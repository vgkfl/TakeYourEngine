#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace {
using namespace tye;

void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct ScopeProvider final {
    static constexpr auto Domain = MakeTypeId("test.scheduler.scope_capture");
    std::vector<SchedulerScopeState> States;
    std::vector<std::size_t> Queries;
    explicit ScopeProvider(std::size_t count) : States(count, SchedulerScopeState::Runnable), Queries(count) {}
    SchedulerScopeId Scope(std::size_t object) const noexcept { return {Domain, 1, object}; }
    SchedulerScopeProvider Api() noexcept {
        return {Domain, 1, this, [](void* context, SchedulerScopeId scope) noexcept {
            auto& self = *static_cast<ScopeProvider*>(context);
            if (scope.Domain != Domain || scope.Provider != 1 || !scope.Object || scope.Object > self.States.size())
                return SchedulerScopeState::Unavailable;
            ++self.Queries[scope.Object - 1];
            return self.States[scope.Object - 1];
        }, [](void*, SchedulerScopeId, const ScopeFailureView&) noexcept {}, {}};
    }
};

struct Fixture final {
    std::unique_ptr<EventLog> Events = std::make_unique<EventLog>();
    ScopeProvider Provider;
    Executor Execution;
    SchedulerSystemHost Root{"ScopeCapture.Root", ModuleHandle{}};
    Scheduler Scheduling;
    Fixture(ExecutionMode mode, std::size_t scopes = 5)
        : Provider(scopes), Scheduling(Execution, *Events, SchedulerConfig{.Mode = mode}) {
        Require(bool(Scheduling.RegisterRootSystemHost(Root)), "connect root topology");
        Require(bool(Scheduling.RegisterScopeProvider(Provider.Api())), "register scope provider");
        Require(bool(Scheduling.SetEpochBoundaryHandler({this, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }})), "install publication boundary");
    }
};

using Unit = std::shared_ptr<const RuntimePlanUnit>;
Unit MakeUnit(std::uint64_t object, std::uint64_t revision, std::vector<SchedulerScopeId> scopes,
    const std::shared_ptr<std::atomic<std::size_t>>& runs) {
    const auto host = 19500 + object;
    const LogicalCommandId logical{host, 1, 1};
    CommandPackage<SchedulerCommand> commands;
    commands.SourceHost = host;
    commands.SourceRevision = revision;
    SchedulerCommand command;
    command.Name = "ScopeCapture.Counter";
    command.Scopes.Primary = scopes.front();
    command.Scopes.All = std::move(scopes);
    command.Instance = runs;
    command.Invoke = [](void* storage, CommandRunContext&) noexcept {
        static_cast<std::atomic<std::size_t>*>(storage)->fetch_add(1, std::memory_order_relaxed);
        return CommandResult::Success();
    };
    commands.Nodes.push_back({{logical, 0}, std::move(command)});
    const PlanUnitId id{MakeTypeId("test.scheduler.scope_capture.unit"), 1, object};
    const PlanUnitRevision unitRevision{revision};
    const ExecutionPlanVersion version{revision, 1, 1};
    auto unit = RuntimePlanUnit::Create(id, unitRevision,
        MakePlanUnitFingerprint(id, unitRevision, version, commands), version, {}, std::move(commands));
    Require(bool(unit), "create scoped unit");
    return std::move(unit).Value();
}

std::shared_ptr<const RuntimePlanSnapshot> MakePlan(std::uint64_t generation, std::vector<Unit> units) {
    RuntimePlanSnapshotBuilder builder;
    for (auto& unit : units) Require(bool(builder.AddUnit(std::move(unit))), "add scoped unit");
    auto plan = builder.Finish(generation, {generation, generation, generation});
    Require(bool(plan), "finish scoped plan");
    return std::move(plan).Value();
}

ExecutionBuildTicket SubmitReady(Scheduler& scheduler, std::shared_ptr<const RuntimePlanSnapshot> plan) {
    auto submitted = scheduler.SubmitPlan(std::move(plan));
    Require(bool(submitted), "submit scoped plan");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (;;) {
        const auto status = scheduler.QueryBuild(submitted.Value());
        if (status.State != ExecutionBuildState::Pending) {
            Require(status.State == ExecutionBuildState::Ready, "compile scoped plan");
            return submitted.Value();
        }
        Require(std::chrono::steady_clock::now() < deadline, "scoped compile deadline");
        std::this_thread::yield();
    }
}

struct StateChanges final {
    ScopeProvider& Provider;
    std::size_t Object;
    unsigned Calls = 0;
    SchedulerEpochPreparationHook Hook() noexcept {
        return {this, [](void* context) noexcept {
            auto& self = *static_cast<StateChanges*>(context);
            ++self.Calls;
            self.Provider.States[self.Object - 1] = self.Calls == 2 ?
                SchedulerScopeState::Suspended : SchedulerScopeState::Runnable;
            return true;
        }};
    }
};

void TestPartialPublication(ExecutionMode mode) {
    Fixture fixture(mode);
    auto& scheduler = fixture.Scheduling;
    auto& provider = fixture.Provider;
    const auto oldA = std::make_shared<std::atomic<std::size_t>>(0);
    const auto oldB = std::make_shared<std::atomic<std::size_t>>(0);
    const auto newA = std::make_shared<std::atomic<std::size_t>>(0);
    const auto newB = std::make_shared<std::atomic<std::size_t>>(0);
    const auto a = MakeUnit(1, 1, {provider.Scope(1), provider.Scope(5)}, oldA);
    const auto b = MakeUnit(2, 1, {provider.Scope(2), provider.Scope(5)}, oldB);
    const auto initial = SubmitReady(scheduler, MakePlan(1, {a, b}));
    Require(bool(scheduler.QueuePublication(initial)) && bool(scheduler.Run(1)), "publish scoped baseline");
    oldA->store(0); oldB->store(0);
    std::fill(provider.Queries.begin(), provider.Queries.end(), 0);

    const auto nextA = MakeUnit(1, 2, {provider.Scope(3), provider.Scope(5)}, newA);
    const auto nextB = MakeUnit(2, 2, {provider.Scope(4), provider.Scope(5)}, newB);
    const auto accepted = SubmitReady(scheduler, MakePlan(2, {nextA, b}));
    const auto rejected = SubmitReady(scheduler, MakePlan(3, {a, nextB}));
    ExecutionPublicationHooks refusal;
    refusal.TryClaimExecutionSwap = [](void*) noexcept { return false; };
    Require(bool(scheduler.QueuePublication(accepted)) && bool(scheduler.QueuePublication(rejected, refusal)),
        "queue independent successful/refused closures");
    StateChanges state{provider, 3};
    const auto run = scheduler.Run(3, state.Hook());
    Require(run && !run.Value().CoreFatal && run.Value().Executed == 5 && run.Value().Skipped == 1,
        "partial publication and per-Epoch suspend/resume execution");
    Require(oldA->load() == 1 && oldB->load() == 3 && newA->load() == 1 && newB->load() == 0,
        "execute only the actual selected versions");
    Require(provider.Queries == std::vector<std::size_t>({1, 3, 2, 0, 3}),
        "query actual unique scopes once per Epoch; exclude refused candidate and removed old scope");
    Require(scheduler.QueryBuild(accepted).State == ExecutionBuildState::Published &&
        scheduler.QueryBuild(rejected).State == ExecutionBuildState::Cancelled, "retain partial publication outcomes");
}

struct LegacyCounter final {
    std::atomic<std::size_t>* Runs;
    explicit LegacyCounter(std::atomic<std::size_t>* runs) : Runs(runs) {}
    void Bind(CommandBindContext&) noexcept {}
    CommandResult Run(CommandRunContext&) noexcept { ++*Runs; return CommandResult::Success(); }
};

void TestLegacyScopes(ExecutionMode mode) {
    Fixture fixture(mode);
    auto& host = fixture.Root;
    Require(bool(host.SetPrimaryScope(fixture.Provider.Scope(1))), "set legacy scope");
    std::atomic<std::size_t> runs{0};
    auto update = host.BeginUpdate();
    Require(update.Bind<LegacyCounter>({.Name = "ScopeCapture.Legacy"}, &runs) && update.Commit(), "bind legacy counter");
    StateChanges changes{fixture.Provider, 1};
    const auto run = fixture.Scheduling.Run(3, changes.Hook());
    if (!(run && run.Value().Executed == 2 && run.Value().Skipped == 1 && runs == 2 && fixture.Provider.Queries[0] == 3)) {
        std::cerr << "legacy executed=" << (run ? run.Value().Executed : 0)
            << " skipped=" << (run ? run.Value().Skipped : 0) << " runs=" << runs
            << " queries=" << fixture.Provider.Queries[0] << '\n';
        if (!run) std::cerr << run.GetError().Code() << ": " << run.GetError().Message() << '\n';
    }
    Require(run && run.Value().Executed == 2 && run.Value().Skipped == 1 && runs == 2 &&
        fixture.Provider.Queries[0] == 3, "legacy identities stay reusable while states refresh each Epoch");
}

void Benchmark() {
    // Finite Debug microbenchmark; execution, state snapshots and TBB overhead
    // are included. No assertion or claim about overall engine frame rate.
    for (const std::size_t count : {std::size_t{512}, std::size_t{2048}}) {
        Fixture fixture(ExecutionMode::Parallel, count);
        auto runs = std::make_shared<std::atomic<std::size_t>>(0);
        std::vector<SchedulerScopeId> scopes;
        for (std::size_t i = 1; i <= count; ++i) scopes.push_back(fixture.Provider.Scope(i));
        const auto initial = SubmitReady(fixture.Scheduling, MakePlan(1, {MakeUnit(1, 1, std::move(scopes), runs)}));
        Require(bool(fixture.Scheduling.QueuePublication(initial)) && bool(fixture.Scheduling.Run(1)), "warm scoped benchmark");
        constexpr std::size_t epochs = 32;
        const auto begin = std::chrono::steady_clock::now();
        const auto run = fixture.Scheduling.Run(epochs);
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count();
        Require(run && run.Value().Executed == epochs && runs->load() == epochs + 1, "benchmark executes its actual epochs");
        std::cout << "scopes=" << count << " epochs=" << epochs << " microseconds=" << us << '\n';
    }
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--benchmark") Benchmark();
        else for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
            TestLegacyScopes(mode);
            TestPartialPublication(mode);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
