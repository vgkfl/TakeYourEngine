#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerDiagnostics.hpp>

#include <algorithm>
#include <memory>
#include <utility>

#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>

namespace tye {

Result<SchedulerPlanUnitDiagnostic> CaptureSchedulerPlanUnitDiagnostic(
    const RuntimePlanUnit& unit,
    bool detailed) {
    try {
        SchedulerPlanUnitDiagnostic output;
        output.Id = unit.Id();
        output.Revision = unit.Revision();
        output.Fingerprint = unit.Fingerprint();
        output.Version = unit.Version();
        output.Validation = unit.Validation();
        output.Scope = unit.Publication().Scope;
        output.PrimaryScope = unit.PrimaryScope();
        const auto& commands = unit.Commands();
        output.SourceHost = commands.SourceHost;
        output.SourceRevision = commands.SourceRevision;
        output.ModulePins = unit.Publication().ModulePins;
        output.Capabilities = unit.Publication().Capabilities;
        output.HostPorts.reserve(unit.Publication().HostPorts.size());
        for (const auto& port : unit.Publication().HostPorts) {
            output.HostPorts.push_back(SchedulerHostPortDiagnostic{
                port.PortIdentity,
                port.ConnectionIdentity,
                port.Port,
                port.Provider,
                port.Consumer,
                port.ProviderUnit,
                port.ConsumerUnit,
                port.ContractVersion,
                port.CommandFormatVersion,
                port.ContractHash,
                port.CommandFormatHash,
                port.ScopeRevision,
            });
        }
        output.LauncherBindings.reserve(
            unit.Publication().LauncherBindings.size());
        for (const auto& binding : unit.Publication().LauncherBindings) {
            output.LauncherBindings.push_back(
                SchedulerLauncherBindingDiagnostic{
                    binding.BindingIdentity,
                    binding.Revision,
                    binding.World,
                    binding.Launcher,
                    binding.Control,
                    binding.Owner,
                    binding.PortIdentity,
                    binding.LauncherUnit,
                    binding.WorldUnit,
                    binding.Activation,
                });
        }
        output.ResourceLayouts.reserve(
            unit.Publication().ResourceLayouts.size());
        for (const auto& layout : unit.Publication().ResourceLayouts) {
            output.ResourceLayouts.push_back(
                SchedulerResourceLayoutDiagnostic{
                    layout.Owner, layout.LayoutRevision});
        }
        if (detailed) {
            output.SourceHosts = commands.Hosts;
            output.Commands.reserve(commands.Nodes.size());
            for (const auto& node : commands.Nodes) {
                output.Commands.push_back(SchedulerCommandDiagnostic{
                    node.Id,
                    node.Command.Name,
                    node.Command.Owner,
                    node.Command.Affinity,
                    node.Command.Scopes.All,
                });
            }
            output.Edges = commands.Edges;
            output.Exports = commands.Exports;
            output.CheckPoints = commands.CheckPoints;
            output.Placements = commands.Placements;
            output.Accesses.reserve(commands.Accesses.size());
            for (const auto& access : commands.Accesses) {
                output.Accesses.push_back(SchedulerAccessDiagnostic{
                    access.Command,
                    access.Key,
                    access.Mode,
                    access.DebugName,
                    access.Layout.Revision,
                });
            }
        }
        return Result<SchedulerPlanUnitDiagnostic>::Success(
            std::move(output));
    } catch (...) {
        return Result<SchedulerPlanUnitDiagnostic>::Failure(
            "diagnostic.plan_unit_snapshot_failed",
            "The host could not retain a pointer-free Scheduler plan unit diagnostic.");
    }
}

Result<SchedulerPlanDiagnostic> CaptureSchedulerPlanDiagnostic(
    const RuntimePlanSnapshot& plan,
    bool detailed) {
    try {
        SchedulerPlanDiagnostic result;
        result.PlanGeneration = plan.Generation();
        result.Version = plan.Version();
        result.Units.reserve(plan.Units().size());
        for (const auto& unit : plan.Units()) {
            if (unit == nullptr) {
                return Result<SchedulerPlanDiagnostic>::Failure(
                    "diagnostic.plan_unit_missing",
                    "A Scheduler diagnostic plan contains a null unit.");
            }
            auto captured =
                CaptureSchedulerPlanUnitDiagnostic(*unit, detailed);
            if (!captured) {
                return Result<SchedulerPlanDiagnostic>::Failure(captured.GetError());
            }
            result.Units.push_back(std::move(captured).Value());
        }
        result.Relations = plan.Relations();
        return Result<SchedulerPlanDiagnostic>::Success(std::move(result));
    } catch (...) {
        return Result<SchedulerPlanDiagnostic>::Failure(
            "diagnostic.plan_snapshot_failed",
            "The host could not retain a pointer-free Scheduler plan diagnostic.");
    }
}

Result<SystemHostTreeDiagnosticSnapshot>
SystemHostDiagnosticInspector::Capture(
    const ISystemHost& root,
    bool detailed) {
    try {
        SystemHostTreeDiagnosticSnapshot result;
        result.RootRevision = root.Revision();
        result.Detailed = detailed;

        std::vector<std::pair<const ISystemHost*, SystemHostId>> pending;
        pending.emplace_back(&root, 0);
        while (!pending.empty()) {
            const auto [host, expectedParent] = pending.back();
            pending.pop_back();
            if (host == nullptr) {
                result.Complete = false;
                continue;
            }

            SystemHostDiagnosticNode node;
            std::vector<ISystemHost*> children;
            std::shared_ptr<const HostPlan> plan;
            {
                auto lock = detail::LockSystemHostMutex(host->_mutex, true);
                if (!lock.owns_lock()) {
                    return Result<SystemHostTreeDiagnosticSnapshot>::Failure(
                        "diagnostic.system_host_snapshot_busy",
                        "A SystemHost changed while the host diagnostic snapshot was captured.");
                }
                node.Id = host->_id;
                node.Parent = host->_parent == nullptr ? 0 : host->_parent->_id;
                node.Name = host->_name;
                node.Owner = host->_owner;
                node.Affinity = host->_affinity;
                node.Boundary = host->_boundary;
                node.Revision = host->_revision.load(std::memory_order_acquire);
                node.LocalRevision =
                    host->_localRevision.load(std::memory_order_acquire);
                node.CheckPointRevision =
                    host->_checkPointRevision.load(std::memory_order_acquire);
                children = host->_children;
                plan = host->_plan;
            }
            if (node.Parent != expectedParent) result.Complete = false;
            if (plan != nullptr) {
                node.LocalCommands = plan->Commands.size();
                node.LocalDependencies = plan->Dependencies.size();
                node.LocalCheckPoints = plan->CheckPoints.size();
                if (detailed) {
                    node.Commands.reserve(plan->Commands.size());
                    for (const auto& command : plan->Commands) {
                        if (command == nullptr) {
                            result.Complete = false;
                            continue;
                        }
                        SystemHostCommandDiagnostic item;
                        item.Id = command->Id;
                        item.Name = command->Spec.Name;
                        item.Owner = command->Owner;
                        item.Affinity = command->Spec.Affinity;
                        {
                            auto bindingLock = detail::LockSystemHostMutex(command->BindingMutex);
                            item.BindingAttempted = command->BindingAttempted;
                            item.BindingDiagnostics =
                                command->BindingDiagnostics;
                        }
                        node.Commands.push_back(std::move(item));
                    }
                    node.Dependencies.reserve(plan->Dependencies.size());
                    for (const auto& dependency : plan->Dependencies) {
                        node.Dependencies.push_back(
                            SystemHostDependencyDiagnostic{
                                dependency.Command,
                                dependency.Dependency,
                            });
                    }
                }
            }
            result.Nodes.push_back(std::move(node));
            std::sort(children.begin(), children.end(), [](auto* left, auto* right) {
                if (left == nullptr) return false;
                if (right == nullptr) return true;
                return left->Id() < right->Id();
            });
            for (auto iterator = children.rbegin();
                 iterator != children.rend(); ++iterator) {
                pending.emplace_back(*iterator, host->Id());
            }
        }
        std::sort(
            result.Nodes.begin(), result.Nodes.end(),
            [](const auto& left, const auto& right) {
                return left.Id < right.Id;
            });
        if (root.Revision() != result.RootRevision) result.Complete = false;
        return Result<SystemHostTreeDiagnosticSnapshot>::Success(
            std::move(result));
    } catch (...) {
        return Result<SystemHostTreeDiagnosticSnapshot>::Failure(
            "diagnostic.system_host_snapshot_failed",
            "The host could not capture an immutable SystemHost tree snapshot.");
    }
}

}  // namespace tye
