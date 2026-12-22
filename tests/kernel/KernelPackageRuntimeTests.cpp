#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <atomic>
#include <iostream>
#include <stdexcept>

using namespace tye;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void CheckRetainedTasks() {
    AsyncTaskGroupRuntime arena(19102, {.WorkerConcurrency = 1});
    AsyncTaskGroupRequest request;
    request.Owner = {{19102, 1}, 1}; request.World = WorldHandle{1, 1};
    request.ParentCommand = {19102, 1, 1};
    request.CodeLifetime = std::make_shared<int>(1); request.BudgetBytes = 8;
    request.ExecutionSet = request.PlanGeneration = request.Partition = request.OriginEpoch = 1;
    auto group = arena.BeginTaskGroup(std::move(request));
    Require(bool(group), "Retained TaskGroup admission failed.");
    auto calls = std::make_shared<std::atomic<unsigned>>(0);
    for (unsigned i = 0; i != 3; ++i) {
        AsyncTaskRequest task; task.Instance = calls; task.BudgetBytes = 1;
        task.Invoke = [](void* value, const AsyncTaskContext& context) noexcept {
            if (context.IsCancellationRequested()) return false;
            ++*static_cast<std::atomic<unsigned>*>(value); return true;
        };
        Require(bool(arena.Submit(group.Value(), std::move(task))), "Retained Task submission failed.");
    }
    Require(bool(arena.Join(group.Value(), 5'000'000'000)), "Retained Task Join failed.");
    Require(calls->load() == 3, "Retained Task callbacks did not physically complete.");
    // This is the internal owner Join; public Command/Task explicit-Join
    // uniqueness is covered by the original C ABI tests, not this fixture.
    Require(bool(arena.Join(group.Value())), "Internal owner could not observe the completed group.");
    Require(bool(arena.ReleaseTaskGroup(group.Value())) && !arena.Query(group.Value()), "Task group did not retire.");
    const auto snapshot = arena.Snapshot();
    Require(snapshot.Groups.empty() && !snapshot.QueuedTasks && !snapshot.BudgetBytes,
        "Retained Task storage or budget remained after physical Join/release.");
}

int main() {
    try {
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(created.IsSuccess(), "Budget creation failed.");
        auto budget = std::move(created).Value();
        {
            Executor executor;
            auto capture = executor.ConfigureCompiledDiagnostics(*budget);
            auto trace = executor.StartExecutionTrace(*budget);
            if (kernel::ExecutionDiagnostics) {
                Require(capture.IsSuccess() && trace.IsSuccess(), "Full kernel lost capture capability.");
            } else {
                Require(!capture && capture.GetError().Code() == "kernel.feature_not_compiled",
                    "Stripped graph capture was not explicitly rejected.");
                Require(!trace && trace.GetError().Code() == "kernel.feature_not_compiled",
                    "Stripped trace was not explicitly rejected.");
                Require(budget->Snapshot().Global.ChargedBytes == 0,
                    "Disabled diagnostics reserved resident storage.");
            }
            auto calls = std::make_shared<std::atomic<unsigned>>(0);
            for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                CommandPackage<SchedulerCommand> package;
                package.SourceHost = 19101;
                package.SourceRevision = 1;
                SchedulerCommand command;
                command.Name = "kernel package callback";
                command.Instance = calls;
                command.Affinity = ExecutionAffinity::SchedulerThread;
                command.Invoke = [](void* value, CommandRunContext&) noexcept {
                    ++*static_cast<std::atomic<unsigned>*>(value);
                    return CommandResult::Success();
                };
                package.Nodes.push_back({{{19101, 1, 1}, 0}, std::move(command), {}, {}});
                auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
                Require(graph.IsSuccess(), "Kernel graph compilation failed.");
                const auto report = executor.Execute(graph.Value(), {});
                Require(!report.CoreFatal && report.Executed == 1 && report.Failed == 0,
                    "Kernel callback did not execute successfully.");
                const auto metadata = graph.Value().DiagnosticGraph();
                Require(metadata.Availability == (kernel::ExecutionDiagnostics
                    ? GraphDiagnosticAvailability::Available : GraphDiagnosticAvailability::Disabled),
                    "Graph availability disagrees with compiled configuration.");
            }
            Require(calls->load() == 2, "Both execution modes must run callbacks.");
            CheckRetainedTasks();
            executor.StopExecutionTrace();
            const auto result = executor.ReadExecutionTrace();
            if (kernel::ExecutionDiagnostics) {
                Require(result && result.Value() && !result.Value()->Records.empty(), "Trace did not collect real execution.");
            } else {
                Require(!result && result.GetError().Code() == "kernel.feature_not_compiled",
                    "Trace read did not report stripped capability.");
                EventLog events;
                ResourceManager resources(events);
                ModuleManager modules(events);
                WorldManager worlds(events);
                Scheduler scheduler(executor, events);
                RuntimeControl runtime(resources, modules, worlds, scheduler, events);
                Require(bool(events.BindBudget(*budget)), "Retained EventLog budget rejected.");
                Require(events.Emit(Event::CreateFixed(Severity::Info, DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(MakeTypeId("test.kernel.package")),
                    "test.kernel.retained_event", "retained", {})), "Retained EventLog emission failed.");
                const auto changes = runtime.ReadDiagnosticChanges(1, 4);
                Require(changes.Changes.Events.size() == 1 &&
                    changes.Changes.Events.front().Code == "test.kernel.retained_event" &&
                    changes.RequiresFullSnapshot && !changes.Current,
                    "Stripped Host lost bounded EventLog changes.");
                Require(!runtime.ConfigureCompiledDiagnostics(*budget) &&
                    !runtime.StartExecutionTrace(*budget) &&
                    !runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Detailed) &&
                    !runtime.ReadDiagnosticSnapshot(), "Host facade recreated stripped diagnostics.");
                Require(!FormatHostDiagnosticSnapshotJson(HostDiagnosticSnapshot{}),
                    "Stripped JSON export returned success.");
            }
        }
        Require(budget->Snapshot().Global.ChargedBytes == 0 && budget->Snapshot().Global.ReservedBytes == 0,
            "Diagnostic storage did not retire after physical executor exit.");
        std::cout << "Kernel package runtime checks passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
