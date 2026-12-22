#include <fstream>
#include <iostream>

#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeDiagnosticSnapshot.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>

int main(int argumentCount, char** arguments) {
    if (argumentCount < 2 || argumentCount > 3) {
        std::cerr << "Expected one output path.\n";
        return 1;
    }

    tye::HostDiagnosticSnapshot snapshot;
    snapshot.Revision = 42;
    snapshot.Resources.GlobalMetadataBudgetCovered = true;
    snapshot.Resources.GlobalMetadataAccountingFailed = true;
    snapshot.Resources.GlobalMetadataAllocatorBytes = 8193;
    snapshot.CaptureMode = tye::HostDiagnosticCaptureMode::Detailed;

    tye::SystemHostDiagnosticNode host;
    host.Id = 7;
    host.Name = "root\"\\\n";
    host.Revision = 9;
    snapshot.Scheduler.SystemHosts.Nodes.push_back(std::move(host));

    tye::SchedulerPlanDiagnostic plan;
    plan.State = tye::DiagnosticGraphState::Failed;
    plan.PlanGeneration = 11;
    plan.Failure = tye::Error{
        "fixture.error", "quoted \" diagnostic\\message\n"};
    tye::SchedulerPlanUnitDiagnostic unit;
    unit.Id = tye::PlanUnitId{1, 2, 3};
    unit.CheckPoints.push_back(tye::ScopedCheckPointDefinition{
        tye::ScopedCheckPoint{7, 17}, "checkpoint", {}, {}});
    unit.HostPorts.push_back(tye::SchedulerHostPortDiagnostic{
        0x100000009ull,
        0x10000000bull,
        101,
        tye::ModuleGenerationOwner{tye::ModuleHandle{3, 1}, 7},
        tye::ModuleGenerationOwner{tye::ModuleHandle{4, 1}, 8},
        tye::PlanUnitId{1, 2, 3},
        tye::PlanUnitId{1, 5, 6},
        2,
        3,
        0x1122334455667788ull,
        0x8877665544332211ull,
        19,
    });
    unit.LauncherBindings.push_back(
        tye::SchedulerLauncherBindingDiagnostic{
            0x10000000dull,
            23,
            tye::WorldHandle{1, 1},
            201,
            101,
            tye::ModuleGenerationOwner{tye::ModuleHandle{3, 1}, 7},
            0x100000009ull,
            tye::PlanUnitId{1, 2, 3},
            tye::PlanUnitId{1, 5, 6},
            tye::abi::LauncherActivation::AlwaysActive,
        });
    plan.Units.push_back(std::move(unit));
    snapshot.Scheduler.Plans.push_back(std::move(plan));

    tye::WorldDiagnosticRecord world;
    world.Handle = tye::WorldHandle{1, 1};
    world.Name = "fixture-world";
    world.Controls.push_back(101);
    tye::WorldLauncherBindingDiagnostic launcherBinding;
    launcherBinding.View.StructSize =
        sizeof(tye::abi::WorldLauncherBindingView);
    launcherBinding.View.Binding = {13, 1};
    launcherBinding.View.Revision = 23;
    launcherBinding.View.World = world.Handle;
    launcherBinding.View.Launcher = 201;
    launcherBinding.View.Control = 101;
    launcherBinding.View.Owner =
        tye::ModuleGenerationOwner{tye::ModuleHandle{3, 1}, 7};
    launcherBinding.View.Port = tye::abi::HostPortIdentity{9};
    launcherBinding.View.State = tye::abi::LauncherBindingState::Active;
    launcherBinding.LauncherUnit = tye::PlanUnitId{1, 2, 3};
    launcherBinding.WorldUnit = tye::PlanUnitId{1, 5, 6};
    world.LauncherBindings.push_back(launcherBinding);
    snapshot.Worlds.Worlds.push_back(std::move(world));
    snapshot.Worlds.LauncherInstanceCount = 1;
    snapshot.Worlds.LauncherBindings.push_back(
        std::move(launcherBinding));

    tye::RuntimeTicketDiagnosticRecord ticket;
    ticket.Ticket.RequestGeneration = 5;
    ticket.Status.State = tye::RuntimeChangeState::Failed;
    ticket.Status.RebaseAttemptCount = 1;
    ticket.Status.RebaseAttempts[0].Attempt = 1;
    ticket.Status.RebaseAttempts[0].RootFailure =
        tye::Error{"fixture.stale", "stale"};
    snapshot.Tickets.push_back(std::move(ticket));
    snapshot.Budget = tye::BudgetSnapshot{};

    auto ledgerResult = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    if (!ledgerResult) return 2;
    auto ledger = std::move(ledgerResult).Value();
    tye::Executor executor;
    const std::string_view mode = argumentCount == 3 ? arguments[2] : "complete";
    const bool enabled = mode != "disabled";
    if (enabled && (!executor.ConfigureCompiledDiagnostics(*ledger) ||
        !executor.StartExecutionTrace(*ledger, mode == "overflow" ? 1 : 64))) return 2;
    tye::CommandPackage<tye::SchedulerCommand> commands;
    constexpr std::uint64_t largeIdentity = (std::uint64_t{1} << 53) + 17;
    commands.SourceHost = largeIdentity; commands.SourceRevision = 1;
    for (std::uint32_t i = 0; i < 2; ++i) {
        tye::SchedulerCommand command;
        command.Name = "json.exact.command";
        command.Owner = {{1, 1}, largeIdentity};
        command.Affinity = i == 0 ? tye::ExecutionAffinity::AnyWorker : tye::ExecutionAffinity::SchedulerThread;
        command.Instance = std::make_shared<int>(0);
        command.Invoke = [](void*, tye::CommandRunContext&) noexcept { return tye::CommandResult::Success(); };
        commands.Nodes.push_back({{{largeIdentity, i + 1, 1}, 0}, std::move(command), {}});
    }
    commands.Edges.push_back({commands.Nodes[0].Id, commands.Nodes[1].Id, tye::ExecutionEdgeKind::Dependency});
    auto compiled = executor.Compile(commands, tye::AmbiguousAccessPolicy::Reject, false, tye::ExecutionMode::StrictStable);
    if (!compiled || executor.Execute(compiled.Value(), {}).Executed != 2) return 2;
    executor.StopExecutionTrace();
    auto trace = executor.ReadExecutionTrace();
    if (!trace || (mode == "complete" && (!trace.Value() || !trace.Value()->Complete))) return 2;
    snapshot.Scheduler.CompiledCaptureEnabled = enabled;
    snapshot.Scheduler.TraceAvailability = enabled ? tye::GraphDiagnosticAvailability::Available : tye::GraphDiagnosticAvailability::Disabled;
    snapshot.Scheduler.TraceReason = enabled ? "available" : "capture_disabled";
    snapshot.Scheduler.Trace = trace.Value();
    tye::SchedulerPlanDiagnostic actual;
    actual.State = tye::DiagnosticGraphState::Active; actual.Partitions = 1;
    actual.Compiled = executor.CaptureCompiledDiagnostic(compiled.Value().DiagnosticGraph(), compiled.Value().DiagnosticExecutionIdentity(), 0);
    snapshot.Scheduler.Plans.push_back(std::move(actual));

    auto formatted = tye::FormatHostDiagnosticSnapshotJson(snapshot);
    if (!formatted) {
        std::cerr << formatted.GetError().Code() << ": "
                  << formatted.GetError().Message() << '\n';
        return 1;
    }

    std::ofstream output(arguments[1], std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "Could not create the JSON fixture output.\n";
        return 1;
    }
    output << formatted.Value();
    return output ? 0 : 1;
}
