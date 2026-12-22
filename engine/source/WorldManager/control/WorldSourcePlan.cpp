#include "WorldSourcePlanPrivate.hpp"
#include "WorldCAbiCommandPrivate.hpp"
#include "WorldHostPortPrivate.hpp"

#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace tye {

LogicalCommandId FromCAbi(TyeAbiCommandIdentity command) noexcept {
    return LogicalCommandId{command.Host, command.Slot, command.Generation};
}

Result<std::string> CopyCAbiText(
    TyeAbiStringView value,
    const char* code,
    const char* message,
    bool allowEmpty) {
    if (value.Size > std::numeric_limits<std::size_t>::max() ||
        (value.Data == nullptr && value.Size != 0) ||
        (!allowEmpty && value.Size == 0)) {
        return Result<std::string>::Failure(code, message);
    }
    try {
        return Result<std::string>::Success(std::string(
            value.Data == nullptr ? "" : value.Data,
            static_cast<std::size_t>(value.Size)));
    } catch (...) {
        return Result<std::string>::Failure(
            "module.system_plan_allocation_failed",
            "Core could not copy a C ABI System plan string.");
    }
}

namespace {

bool ValidCAbiCommandDescriptor(const TyePlanCommandV2& command) {
    return command.StructSize == sizeof(command) &&
           command.DescriptorVersion == TYE_PLAN_COMMAND_VERSION &&
           command.ContractHash == TYE_PLAN_COMMAND_HASH &&
           command.Identity.Host != 0 &&
           command.Identity.Slot != TYE_ABI_INVALID_INDEX &&
           command.Identity.Generation != 0 &&
           command.Run != nullptr && command.Affinity <= TYE_ABI_EXECUTION_SCHEDULER_THREAD &&
           (command.Before != nullptr || command.BeforeCount == 0) &&
           (command.After != nullptr || command.AfterCount == 0) &&
           command.Flags == 0;
}

bool ValidCAbiCommandDescriptor(const TyeLocationPlanCommandV2& command) {
    return TyeValidateLocationPlanCommandV2(&command) != 0;
}

} // namespace

// A source description is not an executable Host. Snapshot ownership keeps all
// source values and their object/code owners alive through preparation and binding.
// Final DAG cycle/admission checks remain in the existing Scheduler pipeline.
template <typename View>
Result<PreparedSourcePlan<View>> PrepareSourcePlan(
    std::shared_ptr<OwnedSourceSnapshot<View>> snapshot) {
    PreparedSourcePlan<View> prepared;
    prepared.Snapshot = std::move(snapshot);
    const auto& plan = prepared.Snapshot->Values();
    try {
        // Reuse the old candidate-local Host index under the capture's existing
        // reservation. It lives only through preparation/materialization; the final
        // executable plan retains neither this index nor these snapshot pointers.
        auto& sourceHosts = prepared.Hosts;
        sourceHosts.reserve(plan.HostCount);
        const TyePlanHostV1* rootHost = nullptr;
        for (std::uint32_t i = 0; i < plan.HostCount; ++i) {
            const auto& source = plan.Hosts[i];
            if (source.StructSize != sizeof(source) || source.Version != 1 ||
                source.ContractHash != TYE_PLAN_HOST_HASH || !source.LocalHost ||
                source.Flags || source.Affinity > TYE_ABI_EXECUTION_SCHEDULER_THREAD)
                return Result<PreparedSourcePlan<View>>::Failure(
                    "module.plan_host_invalid", "The Plan contains an invalid Host record.");
            auto hostName = CopyCAbiText(source.Name, "module.plan_host_invalid", "A Plan Host requires valid text.", true);
            if (!hostName) return Result<PreparedSourcePlan<View>>::Failure(hostName.GetError());
            if (!sourceHosts.emplace(source.LocalHost, typename PreparedSourcePlan<View>::HostVisit{&source}).second)
                return Result<PreparedSourcePlan<View>>::Failure(
                    "module.plan_host_duplicate", "Plan Host identities must be unique.");
            if (!source.ParentHost) {
                if (rootHost) return Result<PreparedSourcePlan<View>>::Failure(
                    "module.plan_host_root_duplicate", "An object Plan has one root Host.");
                rootHost = &source;
            }
        }
        if (!rootHost) return Result<PreparedSourcePlan<View>>::Failure(
            "module.plan_host_root_missing", "An object Plan requires a root Host.");
        for (std::uint32_t i = 0; i < plan.HostCount; ++i) {
            auto current = plan.Hosts[i].LocalHost;
            while (current) {
                const auto found = sourceHosts.find(current);
                if (found == sourceHosts.end() || found->second.State == 1)
                    return Result<PreparedSourcePlan<View>>::Failure(
                        "module.plan_host_parent_invalid", "The Plan Host ancestry is missing or cyclic.");
                auto& visit = found->second;
                if (visit.State == 2) break;
                visit.State = 1;
                current = visit.Record->ParentHost;
            }
            current = plan.Hosts[i].LocalHost;
            while (current) {
                auto& visit = sourceHosts.at(current);
                if (visit.State == 2) break;
                visit.State = 2;
                current = visit.Record->ParentHost;
            }
        }
        auto name = CopyCAbiText(
            plan.Name,
            "module.c_system_plan_invalid",
            "A C ABI System plan requires a stable name.");
        if (!name) {
            return Result<PreparedSourcePlan<View>>::Failure(name.GetError());
        }

        prepared.Root = rootHost->LocalHost;
        prepared.Name = std::move(name).Value();
        prepared.Graph.Exports.reserve(plan.ExportCount);
        prepared.Graph.Points.reserve(plan.PointCount);
        prepared.Graph.Placements.reserve(plan.CommandCount);
        prepared.Graph.Triggers.reserve(plan.TriggerCount);
        for (std::uint32_t i = 0; i < plan.PointCount; ++i) {
            const auto& source = plan.Points[i];
            const auto scope = sourceHosts.find(source.Identity.Host);
            if (source.StructSize != sizeof(source) || source.Version != 1 ||
                source.ContractHash != TYE_PLAN_POINT_HASH || !source.Identity.Point || scope == sourceHosts.end())
                return Result<PreparedSourcePlan<View>>::Failure("module.plan_point_invalid", "A CheckPoint requires a valid source Host and point identity.");
            if (!scope->second.Points.insert(source.Identity.Point).second)
                return Result<PreparedSourcePlan<View>>::Failure("module.plan_point_duplicate", "A source Host cannot declare the same CheckPoint twice.");
        }
        const auto copyPoints = [&](const TyePlanPointRefV1* refs, std::uint32_t count,
                                    std::vector<ScopedCheckPoint>& output) -> Result<void> {
            output.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto scope = sourceHosts.find(refs[i].Host);
                if (scope == sourceHosts.end() || !scope->second.Points.contains(refs[i].Point))
                    return Result<void>::Failure("module.plan_point_missing", "A point reference is outside this source's declared graph closure.");
                output.push_back({refs[i].Host, refs[i].Point});
            }
            return Result<void>::Success();
        };
        for (std::uint32_t i = 0; i < plan.PointCount; ++i) {
            const auto& source = plan.Points[i];
            auto pointName = CopyCAbiText(source.Name, "module.plan_point_invalid", "A CheckPoint requires a stable name.");
            if (!pointName) return Result<PreparedSourcePlan<View>>::Failure(pointName.GetError());
            ScopedCheckPointDefinition point{{source.Identity.Host, source.Identity.Point}, std::move(pointName).Value(), {}, {}};
            auto before = copyPoints(source.Before, source.BeforeCount, point.Before);
            auto after = copyPoints(source.After, source.AfterCount, point.After);
            if (!before || !after) {
                const auto& failure = !before ? before.GetError() : after.GetError();
                return Result<PreparedSourcePlan<View>>::Failure(failure);
            }
            prepared.Graph.Points.push_back(std::move(point));
        }
        std::unordered_map<LogicalCommandId, std::uint32_t, LogicalCommandIdHash> commands;
        commands.reserve(plan.CommandCount);
        std::unordered_map<TypeId, const RegisteredCommandType*> registrations;
        registrations.reserve(plan.CommandCount);
        for (std::uint32_t index = 0; index < plan.CommandCount; ++index) {
            const auto& source = plan.Commands[index];
            const auto supportedBind = [&] {
                if constexpr (requires { source.DescriptorVersion; })
                    return source.DescriptorVersion == TYE_PLAN_COMMAND_VERSION && source.ContractHash == TYE_PLAN_COMMAND_HASH;
                else return source.Version == TYE_LOCATION_PLAN_COMMAND_VERSION && source.ContractHash == TYE_LOCATION_PLAN_COMMAND_HASH;
            }();
            if (!supportedBind) return Result<PreparedSourcePlan<View>>::Failure(
                "module.command_bind_host_version_unsupported", "The plan command must declare Bind Host v2 before its callback can be entered.");
            const auto& registration = prepared.Snapshot->Registration(index);
            if (registration.IsRegistered()) {
                const auto [found, inserted] = registrations.emplace(
                    registration.StableId, &registration);
                if (!inserted &&
                    (found->second->StableKey != registration.StableKey ||
                     found->second->HistoryNumber != registration.HistoryNumber ||
                     found->second->Required != registration.Required)) {
                    return Result<PreparedSourcePlan<View>>::Failure(
                        "module.plan_registration_conflict",
                        "One stable Command identity has conflicting declarations.");
                }
            }
            if (!ValidCAbiCommandDescriptor(source) ||
                !sourceHosts.contains(source.Identity.Host) ||
                commands.contains(FromCAbi(source.Identity))) {
                return Result<PreparedSourcePlan<View>>::Failure(
                    "module.c_system_command_invalid",
                    "A C ABI System plan contains an invalid, duplicate, or unnamed CheckPoint command record.");
            }
            auto commandName = CopyCAbiText(
                source.Name,
                "module.c_system_command_invalid",
                "A C ABI Command requires a stable name.");
            if (!commandName) {
                return Result<PreparedSourcePlan<View>>::Failure(commandName.GetError());
            }
            commands.emplace(FromCAbi(source.Identity), index);
            if (source.BeforeCount || source.AfterCount) {
                const ExecutionNodeId node{FromCAbi(source.Identity), 0};
                CommandCheckPointPlacement placement{{{node}, {node}}, {}, {}};
                auto before = copyPoints(source.Before, source.BeforeCount, placement.Before);
                auto after = copyPoints(source.After, source.AfterCount, placement.After);
                if (!before || !after) {
                    const auto& failure = !before ? before.GetError() : after.GetError();
                    return Result<PreparedSourcePlan<View>>::Failure(failure);
                }
                prepared.Graph.Placements.push_back(std::move(placement));
            }
        }
        for (std::uint32_t index = 0; index < plan.DependencyCount; ++index) {
            const auto& source = plan.Dependencies[index];
            const auto command = commands.find(FromCAbi(source.Command));
            const auto dependency = commands.find(FromCAbi(source.Dependency));
            if (source.StructSize != sizeof(source) || source.Version != 1 ||
                source.ContractHash != TYE_PLAN_DEPENDENCY_HASH || source.Flags ||
                source.Kind != TYE_ABI_EDGE_DEPENDENCY ||
                command == commands.end() ||
                dependency == commands.end()) {
                return Result<PreparedSourcePlan<View>>::Failure(
                    "module.c_system_dependency_invalid",
                    "A C ABI System plan contains an invalid dependency.");
            }
        }
        for (std::uint32_t index = 0; index < plan.ExportCount; ++index) {
            const auto& source = plan.Exports[index];
            const auto command = commands.find(FromCAbi(source.Command));
            if (source.StructSize != sizeof(source) || source.Version != 1 ||
                source.ContractHash != TYE_PLAN_EXPORT_HASH ||
                source.SourceHost == 0 || source.Port == 0 ||
                source.Command.Host != source.SourceHost ||
                command == commands.end()) {
                return Result<PreparedSourcePlan<View>>::Failure(
                    "module.c_system_export_invalid",
                    "A C ABI System plan contains an invalid Command export.");
            }
            auto exportName = CopyCAbiText(
                source.Name,
                "module.c_system_export_invalid",
                "A C ABI Command export contains invalid text.",
                true);
            if (!exportName) {
                return Result<PreparedSourcePlan<View>>::Failure(exportName.GetError());
            }
            auto& sourceScope = sourceHosts.at(source.SourceHost);
            if (!sourceScope.Ports.insert(source.Port).second) {
                return Result<PreparedSourcePlan<View>>::Failure(
                    "system_host.duplicate_command_export", "A source Host cannot export the same command port twice.");
            }
            const ExecutionNodeId node{FromCAbi(source.Command), 0};
            prepared.Graph.Exports.push_back({source.SourceHost, source.Port,
                std::move(exportName).Value(), CommandBoundary{{node}, {node}}});
        }
        for (std::uint32_t i = 0; i < plan.TriggerCount; ++i) {
            const auto& source = plan.Triggers[i];
            if (source.StructSize != sizeof(source) || source.Version != 1 || source.ContractHash != TYE_PLAN_TRIGGER_HASH ||
                !sourceHosts.contains(source.LocalHost) || !source.Trigger || !source.TargetCount || source.QueueDepth != 1)
                return Result<PreparedSourcePlan<View>>::Failure("module.plan_trigger_invalid", "A Trigger needs a declared source Host, identity, Targets and single-flight depth.");
            const auto producer = FromCAbi(source.Producer);
            if (!commands.contains(producer))
                return Result<PreparedSourcePlan<View>>::Failure("module.plan_trigger_producer_missing", "The Trigger Producer is outside its source closure.");
            std::vector<ScopedCheckPoint> release;
            auto copied = copyPoints(&source.ReleasePoint, 1, release);
            if (!copied) return Result<PreparedSourcePlan<View>>::Failure(copied.GetError());
            CommandTriggerDefinition trigger{source.LocalHost, source.Trigger, {producer, 0}, release.front(), {}, source.QueueDepth};
            trigger.Targets.reserve(source.TargetCount);
            for (std::uint32_t j = 0; j < source.TargetCount; ++j) {
                const auto& target = source.Targets[j];
                const auto command = FromCAbi(target.Command);
                if (target.StructSize != sizeof(target) || target.Version != 1 || target.ContractHash != TYE_PLAN_TARGET_HASH ||
                    target.Flags || target.Policy > static_cast<unsigned>(TriggerTargetPolicy::ObserveTerminal) ||
                    command == producer || !commands.contains(command))
                    return Result<PreparedSourcePlan<View>>::Failure("module.plan_trigger_target_invalid", "A Trigger Target requires a distinct declared Command and known policy.");
                trigger.Targets.push_back({{command, 0}, static_cast<TriggerTargetPolicy>(target.Policy)});
            }
            prepared.Graph.Triggers.push_back(std::move(trigger));
        }
        // The mapped graph alone cannot distinguish a changed source revision,
        // local Host ancestry, or original command identity. Retain their value
        // identity (never callback addresses) through every package translation.
        std::uint64_t sourceFingerprint = 1469598103934665603ull;
        const auto append = [&](std::uint64_t value) {
            for (unsigned shift = 0; shift != 64; shift += 8) {
                sourceFingerprint ^= (value >> shift) & 255u;
                sourceFingerprint *= 1099511628211ull;
            }
        };
        const auto text = [&](TyeAbiStringView value) {
            append(value.Size);
            for (std::uint64_t i = 0; i < value.Size; ++i) append(static_cast<unsigned char>(value.Data[i]));
        };
        const auto identity = [&](TyeAbiCommandIdentity value) {
            append(value.Host); append(value.Slot); append(value.Generation);
        };
        const auto points = [&](const TyePlanPointRefV1* refs, std::uint32_t count) {
            append(count);
            for (std::uint32_t i = 0; i < count; ++i) { append(refs[i].Host); append(refs[i].Point); }
        };
        append(plan.InterfaceVersion); append(plan.ContractHash); append(plan.Revision); text(plan.Name);
        append(plan.HostCount); append(plan.CommandCount); append(plan.DependencyCount); append(plan.ExportCount); append(plan.PointCount); append(plan.TriggerCount);
        for (std::uint32_t i = 0; i < plan.HostCount; ++i) {
            const auto& h = plan.Hosts[i];
            append(h.LocalHost); append(h.ParentHost); append(h.Affinity); text(h.Name);
        }
        for (std::uint32_t i = 0; i < plan.CommandCount; ++i) {
            const auto& c = plan.Commands[i];
            const auto& registration = prepared.Snapshot->Registration(i);
            identity(c.Identity);
            if constexpr (std::is_same_v<View, TyePlanViewV1>) append(c.Affinity);
            else { append(c.PlacementKind); append(c.RoleId); }
            append(c.Bind != nullptr); append(c.Run != nullptr); text(c.Name);
            append(registration.StableId);
            text({registration.StableKey.data(), registration.StableKey.size()});
            append(registration.HistoryNumber);
            append(registration.Required);
            points(c.Before, c.BeforeCount); points(c.After, c.AfterCount);
        }
        for (std::uint32_t i = 0; i < plan.PointCount; ++i) {
            const auto& p = plan.Points[i]; append(p.Identity.Host); append(p.Identity.Point); text(p.Name);
            points(p.Before, p.BeforeCount); points(p.After, p.AfterCount);
        }
        for (std::uint32_t i = 0; i < plan.DependencyCount; ++i) {
            const auto& d = plan.Dependencies[i]; identity(d.Command); identity(d.Dependency); append(d.Kind);
        }
        for (std::uint32_t i = 0; i < plan.ExportCount; ++i) {
            const auto& e = plan.Exports[i]; identity(e.Command); append(e.SourceHost); append(e.Port); text(e.Name);
        }
        for (std::uint32_t i = 0; i < plan.TriggerCount; ++i) {
            const auto& t = plan.Triggers[i];
            append(t.LocalHost); append(t.Trigger); identity(t.Producer); points(&t.ReleasePoint, 1);
            append(t.QueueDepth); append(t.TargetCount);
            for (std::uint32_t j = 0; j < t.TargetCount; ++j) { identity(t.Targets[j].Command); append(t.Targets[j].Policy); }
        }
        prepared.Fingerprint = sourceFingerprint ? sourceFingerprint : 1;
        return Result<PreparedSourcePlan<View>>::Success(std::move(prepared));
    } catch (const std::exception& exception) {
        return Result<PreparedSourcePlan<View>>::Failure(
            "module.c_system_plan_allocation_failed", exception.what());
    } catch (...) {
        return Result<PreparedSourcePlan<View>>::Failure(
            "module.c_system_plan_allocation_failed",
            "Core could not prepare the C ABI System plan.");
    }
}


template Result<PreparedSourcePlan<TyePlanViewV1>> PrepareSourcePlan(
    std::shared_ptr<OwnedSourceSnapshot<TyePlanViewV1>>);
template Result<PreparedSourcePlan<TyeLocationPlanViewV1>> PrepareSourcePlan(
    std::shared_ptr<OwnedSourceSnapshot<TyeLocationPlanViewV1>>);

} // namespace tye

namespace tye {
namespace {

template <CommandFormat TCommand>
class CAbiPlanSystemHost final : public SystemHost<TCommand> {
public:
    CAbiPlanSystemHost(std::string name, ModuleGenerationOwner owner, ExecutionAffinity affinity,
                      std::shared_ptr<ModulePlanReservation> reservation)
        : SystemHost<TCommand>(std::move(name), owner, affinity), Reservation(std::move(reservation)) {}
    ~CAbiPlanSystemHost() override { DissociatePlanHost(Ports, this); }
    std::shared_ptr<HostPortObjectBridge> Ports;
    std::shared_ptr<ModulePlanReservation> Reservation;
    SystemHostId SourceRoot = 0;
    std::vector<CommandPackageHost> SourceHosts;
    SourcePlanGraph SourceGraph;
    std::vector<std::shared_ptr<const HostCommandPlacementGrant>> PlacementGrants;
    // Uses the original object/provider/context and produces a private new
    // carrier. Existing executable snapshots retain their old bindings.
    std::function<Result<std::shared_ptr<ISystemHost>>()> Refresh;

protected:
    Result<void> TranslateLocal(HostBuildContext& context,
        typename SystemHost<TCommand>::Builder& output) const override {
        auto local = SystemHost<TCommand>::TranslateLocal(context, output);
        if (!local) return local;
        for (const auto& grant : PlacementGrants) {
            auto attached = HostCommandPlacementAccess::Attach(output, grant);
            if (!attached) return attached;
        }
        auto carrier = output.AddHost({this->Id(), 0, this->Name(), ExecutionAffinity::AnyWorker});
        if (!carrier) return carrier;
        for (const auto& source : SourceHosts) {
            auto added = output.AddHost(source);
            if (!added) return added;
        }
        for (const auto& point : SourceGraph.Points) {
            auto added = output.AddCheckPoint(point);
            if (!added) return added;
        }
        for (const auto& placement : SourceGraph.Placements) {
            auto added = output.AddPlacement(placement);
            if (!added) return added;
        }
        for (const auto& source : SourceGraph.Exports) {
            auto added = output.ExportFrom(source.SourceHost, source.Port, source.Name, source.Boundary);
            if (!added) return added;
        }
        for (const auto& trigger : SourceGraph.Triggers) {
            auto added = output.AddTrigger(trigger);
            if (!added) return added;
        }
        return Result<void>::Success();
    }
};

template <CommandFormat TCommand, class View>
Result<std::shared_ptr<ISystemHost>> MaterializeSourcePlan(
    PreparedSourcePlan<View> prepared,
    const std::shared_ptr<void>& object,
    ModuleGenerationOwner owner,
    WorldHandle world,
    const std::shared_ptr<const void>& codeLifetime,
    abi::ResourceHostApi resources,
    const std::shared_ptr<const CommandContextTable>& inheritedContexts,
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    const std::shared_ptr<LocationObjectConstruction>& location = {},
    const std::shared_ptr<HostPortObjectBridge>& ports = {},
    abi::ControlAccessHostApi controls = {}) {
    const auto& plan = prepared.Snapshot->Values();
    auto& sourceHosts = prepared.Hosts;
    try {
        auto planReservation = prepared.Snapshot->Reservation();
        auto objectLifetime = std::make_shared<CAbiObjectLifetimeCell>(object);
        RegisterCAbiObjectLifetimeCell(owner, world, objectLifetime);
        auto host = std::shared_ptr<CAbiPlanSystemHost<TCommand>>(
            new CAbiPlanSystemHost<TCommand>(std::move(prepared.Name), owner,
                ExecutionAffinity::AnyWorker, planReservation),
            [storage = planReservation, code = codeLifetime](CAbiPlanSystemHost<TCommand>* value) mutable noexcept {
                // The inherited Host name and plan storage outlive derived
                // members. Keep their original owners through the full delete.
                delete value;
                storage.reset();
                code.reset();
            });
        struct PlanLifetime {
            std::shared_ptr<const void> Code;
            std::shared_ptr<ModulePlanReservation> Storage;
        };
        auto lifetime = std::make_shared<PlanLifetime>(PlanLifetime{codeLifetime, planReservation});
        host->SetCodeLifetime(lifetime);
        // The adapter is only a carrier. Preserve source scopes as a flat
        // package table; do not inherit the root affinity or build a recursive
        // live Host tree for a potentially large source Plan.
        host->SourceHosts.reserve(plan.HostCount);
        for (std::uint32_t i = 0; i < plan.HostCount; ++i) {
            sourceHosts.at(plan.Hosts[i].LocalHost).Mapped =
                SystemHostTopologyTransaction::AllocateSourceHostIdentity(owner);
        }
        host->SourceRoot = sourceHosts.at(prepared.Root).Mapped;
        for (std::uint32_t i = 0; i < plan.HostCount; ++i) {
            const auto& source = plan.Hosts[i];
            host->SourceHosts.push_back({sourceHosts.at(source.LocalHost).Mapped,
                source.ParentHost ? sourceHosts.at(source.ParentHost).Mapped : host->Id(),
                (source.Name.Size ? std::string(source.Name.Data, source.Name.Size) : std::string{}) +
                    " [source Host " + std::to_string(source.LocalHost) + "]",
                static_cast<ExecutionAffinity>(source.Affinity)});
        }
        auto update = host->BeginUpdate();
        std::unordered_map<LogicalCommandId, CommandRef, LogicalCommandIdHash> commands;
        commands.reserve(plan.CommandCount);
        std::vector<LogicalCommandId> mappedCommands;
        mappedCommands.reserve(plan.CommandCount);
        for (std::uint32_t index = 0; index < plan.CommandCount; ++index) {
            const auto& source = plan.Commands[index];
            ExecutionAffinity affinity = ExecutionAffinity::AnyWorker;
            std::shared_ptr<const HostCommandPlacementGrant> placement;
            if constexpr (std::is_same_v<View, TyePlanViewV1>) {
                affinity = source.Affinity == TYE_ABI_EXECUTION_SCHEDULER_THREAD ||
                    sourceHosts.at(source.Identity.Host).Record->Affinity == TYE_ABI_EXECUTION_SCHEDULER_THREAD
                    ? ExecutionAffinity::SchedulerThread : ExecutionAffinity::AnyWorker;
            } else {
                if (!location || source.PlacementKind != TYE_LOCATION_NAMED ||
                    sourceHosts.at(source.Identity.Host).Record->Affinity == TYE_ABI_EXECUTION_SCHEDULER_THREAD)
                    return Result<std::shared_ptr<ISystemHost>>::Failure("location.command_placement_unsupported", "The original object requires its declared Named placement without forced Host affinity.");
                for (auto ancestor = source.Identity.Host; ancestor;) {
                    const auto* record = sourceHosts.at(ancestor).Record;
                    if (record->Affinity == TYE_ABI_EXECUTION_SCHEDULER_THREAD)
                        return Result<std::shared_ptr<ISystemHost>>::Failure("location.command_affinity_conflict", "Named Command conflicts with a forced ancestor Host affinity.");
                    ancestor = record->ParentHost;
                }
                auto granted = location->GrantCommand({{sourceHosts.at(source.Identity.Host).Mapped,
                    source.Identity.Slot, source.Identity.Generation}, 0}, object, source.RoleId);
                if (!granted) return Result<std::shared_ptr<ISystemHost>>::Failure(granted.GetError());
                placement = std::move(granted).Value();
                host->PlacementGrants.push_back(placement);
            }
            std::optional<AccessRegistry> accessDirectory;
            if (accessSession) {
                auto view = AccessRegistry::CommandView(*accessSession);
                if (!view) return Result<std::shared_ptr<ISystemHost>>::Failure(view.GetError());
                accessDirectory.emplace(std::move(view).Value());
            }
            auto bound = update.template BindRegistered<CAbiPersistentCommand>(
                prepared.Snapshot->Registration(index),
                CommandSpec{
                    std::string(source.Name.Data, source.Name.Size),
                    affinity,
                    {},
                    {},
                },
                CAbiPersistentCommand{
                    source.Context,
                    source.Bind,
                    source.Run,
                    owner,
                    world,
                    inheritedContexts,
                    objectLifetime,
                    codeLifetime,
                    resources,
                    {},
                    configuration,
                    std::move(accessDirectory),
                    accessSession ? accessSession->RuntimeGrant() : AsyncRuntimeGrant{},
                    placement,
                    controls,
                    {},
                    prepared.Snapshot->BindingInstance(index),
                });
            if (!bound) {
                return Result<std::shared_ptr<ISystemHost>>::Failure(bound.GetError());
            }
            commands.emplace(FromCAbi(source.Identity), bound.Value());
            mappedCommands.push_back({sourceHosts.at(source.Identity.Host).Mapped,
                source.Identity.Slot, source.Identity.Generation});
        }
        for (std::uint32_t index = 0; index < plan.DependencyCount; ++index) {
            const auto& source = plan.Dependencies[index];
            auto added = update.DependsOn(commands.at(FromCAbi(source.Command)),
                                          commands.at(FromCAbi(source.Dependency)));
            if (!added) return Result<std::shared_ptr<ISystemHost>>::Failure(added.GetError());
        }
        host->SourceGraph = std::move(prepared.Graph);
        auto mapped = SystemHostTopologyTransaction::MapSourceGraph(update, mappedCommands, host->SourceGraph,
            [&](SystemHostId source) -> SystemHostId {
                const auto found = sourceHosts.find(source);
                return found == sourceHosts.end() ? 0 : found->second.Mapped;
            }, [&](LogicalCommandId source) -> LogicalCommandId {
                const auto found = commands.find(source);
                return found == commands.end() ? LogicalCommandId{} : mappedCommands[found->second.Id.Slot - 1];
            });
        if (!mapped) return Result<std::shared_ptr<ISystemHost>>::Failure(mapped.GetError());
        auto committed = update.Commit();
        if (!committed) {
            return Result<std::shared_ptr<ISystemHost>>::Failure(committed.GetError());
        }
        SystemHostTopologyTransaction::SetSourcePlanFingerprint(*host, prepared.Fingerprint);
        host->Ports = ports;
        AssociatePlanHost(ports, host.get());
        return Result<std::shared_ptr<ISystemHost>>::Success(std::move(host));
    } catch (const std::exception& exception) {
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            "module.c_system_plan_allocation_failed", exception.what());
    } catch (...) {
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            "module.c_system_plan_allocation_failed",
            "Core could not materialize the C ABI System plan.");
    }
}

template <CommandFormat TCommand>
Result<std::shared_ptr<ISystemHost>> CreateCAbiSystemHostTyped(
    const ObjectPlanBinding& binding,
    const std::shared_ptr<void>& object,
    ModuleGenerationOwner owner,
    WorldHandle world,
    std::shared_ptr<const void> codeLifetime,
    abi::ResourceHostApi resources,
    std::shared_ptr<const CommandContextTable> inheritedContexts,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    abi::ControlAccessHostApi controls) {
    if (binding.Role == TYE_PLAN_ROLE_NONE) {
        return Result<std::shared_ptr<ISystemHost>>::Success({});
    }
    if (binding.Role != TYE_PLAN_ROLE_PLAN || !binding.Protocol.GetSource ||
        !object || !codeLifetime) {
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            "module.plan_source_unavailable", "The object has no admitted Plan protocol.");
    }
    if (!binding.Budget || !binding.Budget->Ledger)
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            "module.plan_budget_required", "Plan acquisition requires the original Host budget owner.");
    TyeObjectPlanSourceV1 sourceHost{};
    TyeAbiModuleError error{};
    const TyeAbiHostExtensionRequest sourceRequest{
        sizeof(sourceRequest), 1, sizeof(sourceHost), TYE_ABI_HOST_SCOPE_OBJECT,
        TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH, {}};
    if (binding.Protocol.GetSource(
            binding.Protocol.Header.Context, binding.Kind, binding.ObjectId,
            object.get(), &sourceRequest, &sourceHost, sizeof(sourceHost), &error) == 0) {
        auto code = ReadModuleText(
            error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        auto message = ReadModuleText(
            error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            code.empty() ? "module.c_system_host_missing" : std::move(code),
            message.empty()
                ? "A C ABI System rejected its SystemHost snapshot interface."
                : std::move(message));
    }
    if (!TyeValidateObjectPlanSourceV1(&sourceHost)) {
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            "module.c_system_host_invalid",
            "A C ABI System returned an invalid SystemHost interface.");
    }

    TyePlanViewV1 borrowedPlan{};
    if (sourceHost.Snapshot(sourceHost.Header.Context, 1, TYE_PLAN_VIEW_HASH,
            &borrowedPlan, sizeof(borrowedPlan), &error) == 0) {
        auto code = ReadModuleText(
            error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        auto message = ReadModuleText(
            error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            code.empty() ? "module.c_system_plan_snapshot_failed" : std::move(code),
            message.empty()
                ? "A C ABI System could not snapshot its immutable plan."
                : std::move(message));
    }
    struct SnapshotGuard final {
        const TyeObjectPlanSourceV1& Host;
        const TyePlanViewV1& Plan;
        ~SnapshotGuard() { Host.ReleaseSnapshot(Host.Header.Context, &Plan); }
    } snapshotGuard{sourceHost, borrowedPlan};

    if (borrowedPlan.StructSize != sizeof(borrowedPlan) ||
        borrowedPlan.InterfaceVersion != 1 ||
        borrowedPlan.ContractHash != TYE_PLAN_VIEW_HASH ||
        borrowedPlan.Revision == 0 || !borrowedPlan.HostCount || !borrowedPlan.Hosts ||
        (borrowedPlan.Commands == nullptr && borrowedPlan.CommandCount != 0) ||
        (borrowedPlan.Dependencies == nullptr && borrowedPlan.DependencyCount != 0) ||
        (borrowedPlan.Exports == nullptr && borrowedPlan.ExportCount != 0) ||
        (borrowedPlan.Points == nullptr && borrowedPlan.PointCount != 0) ||
        (borrowedPlan.Triggers == nullptr && borrowedPlan.TriggerCount != 0)) {
        return Result<std::shared_ptr<ISystemHost>>::Failure(
            "module.c_system_plan_invalid",
            "A C ABI System returned an invalid or foreign plan snapshot.");
    }
    if (borrowedPlan.TriggerCount) {
        constexpr auto required = TYE_ABI_ASYNC_FEATURE_WORK_TOKEN | TYE_ABI_ASYNC_FEATURE_TRIGGER |
            TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER;
        if (!accessSession || !accessSession->RuntimeGrant().IsValid() ||
            (accessSession->RuntimeGrant().GrantedFeatures & required) != required)
            return Result<std::shared_ptr<ISystemHost>>::Failure(
                "module.plan_trigger_ungranted", "A Trigger graph requires the complete admitted Work/Trigger/Completion chain.");
    }
    TyePlanCommandRegistryViewV1 registry{};
    TyeAbiModuleError registryError{};
    const bool hasRegistry = sourceHost.Snapshot(sourceHost.Header.Context,
        TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION,
        TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH,
        reinterpret_cast<TyePlanViewV1*>(&registry), sizeof(registry),
        &registryError) != 0;
    TyePlanBindInstancesViewV1 bindingInstances{};TyeAbiModuleError bindingError{};
    const bool hasBindings=sourceHost.Snapshot(sourceHost.Header.Context,TYE_PLAN_BIND_INSTANCES_SNAPSHOT_VERSION,TYE_PLAN_BIND_INSTANCES_VIEW_HASH,
        reinterpret_cast<TyePlanViewV1*>(&bindingInstances),sizeof(bindingInstances),&bindingError)!=0;
    auto captured = OwnedSourceSnapshot<TyePlanViewV1>::Copy(
        borrowedPlan, binding.Budget, object, codeLifetime,
        hasRegistry ? &registry : nullptr,hasBindings?&bindingInstances:nullptr);
    if (!captured) return Result<std::shared_ptr<ISystemHost>>::Failure(captured.GetError());
    auto preparedResult = PrepareSourcePlan(captured.Value());
    if (!preparedResult) return Result<std::shared_ptr<ISystemHost>>::Failure(preparedResult.GetError());
    auto prepared = std::move(preparedResult).Value();
    auto materialized=MaterializeSourcePlan<TCommand>(std::move(prepared), object, owner, world,
        codeLifetime, resources, inheritedContexts, configuration, accessSession, {}, {}, controls);
    if(materialized){auto host=std::static_pointer_cast<CAbiPlanSystemHost<TCommand>>(materialized.Value());
        host->Refresh=[binding,object,owner,world,codeLifetime,resources,inheritedContexts,accessSession,controls]{
            return CreateCAbiSystemHost(binding,object,owner,world,codeLifetime,resources,inheritedContexts,{},accessSession,controls);
        };}
    return materialized;
}

} // namespace

// Host Ports address the object's declared source root, never an arbitrary
// child with a matching Port. The identity is from the original Plan mapping.
SystemHostId SourceExportRoot(const ISystemHost& host) noexcept {
    if (const auto* source = dynamic_cast<const CAbiPlanSystemHost<WorldCommand>*>(&host)) return source->SourceRoot;
    if (const auto* source = dynamic_cast<const CAbiPlanSystemHost<SchedulerCommand>*>(&host)) return source->SourceRoot;
    return host.Id();
}

bool IsCAbiPlanSystemHost(const ISystemHost& host) noexcept {
    return dynamic_cast<const CAbiPlanSystemHost<WorldCommand>*>(&host) != nullptr ||
        dynamic_cast<const CAbiPlanSystemHost<SchedulerCommand>*>(&host) != nullptr;
}
Result<std::shared_ptr<ISystemHost>> RefreshCAbiPlanSystemHost(const ISystemHost& host){
    if(const auto* source=dynamic_cast<const CAbiPlanSystemHost<WorldCommand>*>(&host);source && source->Refresh)return source->Refresh();
    return Result<std::shared_ptr<ISystemHost>>::Failure("world.source_refresh_unsupported","This object has no original ordinary World source refresh recipe.");
}

const ModulePlanReservation* CAbiPlanReservation(const ISystemHost& host) noexcept {
    if (const auto* source = dynamic_cast<const CAbiPlanSystemHost<WorldCommand>*>(&host))
        return source->Reservation.get();
    if (const auto* source = dynamic_cast<const CAbiPlanSystemHost<SchedulerCommand>*>(&host))
        return source->Reservation.get();
    return nullptr;
}

Result<std::shared_ptr<ISystemHost>> CreateCAbiSystemHost(
    const ObjectPlanBinding& binding,
    const std::shared_ptr<void>& object,
    ModuleGenerationOwner owner,
    WorldHandle world,
    std::shared_ptr<const void> codeLifetime,
    abi::ResourceHostApi resources,
    std::shared_ptr<const CommandContextTable> inheritedContexts,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    abi::ControlAccessHostApi controls) {
    if (world.IsValid()) {
        return CreateCAbiSystemHostTyped<WorldCommand>(
            binding,
            object,
            owner,
            world,
            std::move(codeLifetime),
            resources,
            std::move(inheritedContexts), std::move(configuration), accessSession, controls);
    }
    return CreateCAbiSystemHostTyped<SchedulerCommand>(
        binding,
        object,
        owner,
        world,
        std::move(codeLifetime),
        resources,
        std::move(inheritedContexts), std::move(configuration), accessSession, controls);
}

Result<std::shared_ptr<ISystemHost>> MaterializeWorldLocationSourcePlan(
    PreparedSourcePlan<TyeLocationPlanViewV1> prepared,
    const std::shared_ptr<void>& object, ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<const void>& codeLifetime, abi::ResourceHostApi resources,
    const std::shared_ptr<const CommandContextTable>& inheritedContexts,
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    const std::shared_ptr<LocationObjectConstruction>& location,
    const std::shared_ptr<HostPortObjectBridge>& ports, abi::ControlAccessHostApi controls) {
    return MaterializeSourcePlan<WorldCommand>(std::move(prepared), object, owner, world,
        codeLifetime, resources, inheritedContexts, configuration, accessSession,
        location, ports, controls);
}

Result<std::shared_ptr<ISystemHost>> MaterializeStaticLocationSourcePlan(
    PreparedSourcePlan<TyeLocationPlanViewV1> prepared,
    const std::shared_ptr<void>& object, ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<const void>& codeLifetime, abi::ResourceHostApi resources,
    const std::shared_ptr<const CommandContextTable>& inheritedContexts,
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration,
    const std::shared_ptr<AccessProviderSession>& accessSession,
    const std::shared_ptr<LocationObjectConstruction>& location,
    const std::shared_ptr<HostPortObjectBridge>& ports, abi::ControlAccessHostApi controls) {
    return MaterializeSourcePlan<SchedulerCommand>(std::move(prepared), object, owner, world,
        codeLifetime, resources, inheritedContexts, configuration, accessSession,
        location, ports, controls);
}

namespace {

template<class Source, class View>
Result<WorldManager::LocationSourceObservation> ObserveLocationSnapshot(
    const Source& source, std::uint64_t viewHash,
    const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
    const std::shared_ptr<void>& object, const std::shared_ptr<AccessProviderSession>& access,
    std::optional<PreparedSourcePlan<View>>* retained = nullptr) {
    using Output = Result<WorldManager::LocationSourceObservation>;
    View view{}; TyeAbiModuleError error{};
    if (!source.Snapshot(source.Header.Context, 1, viewHash, &view, sizeof(view), &error))
        return Output::Failure("world.location_snapshot_failed", "The selected Source rejected Snapshot.");
    struct SnapshotGuard final {
        const Source& Host;
        const View& Plan;
        ~SnapshotGuard() { Host.ReleaseSnapshot(Host.Header.Context, &Plan); }
    } snapshotGuard{source, view};
    // Observation callers retain no capture. Executable preparation keeps an
    // owned copy plus the actual object under the existing author contract.
    auto observe = [&]() -> Output {
        if (view.StructSize != sizeof(view) || view.InterfaceVersion != 1 || view.ContractHash != viewHash || !view.Revision)
            return Output::Failure("module.c_system_plan_invalid", "The selected Source returned a foreign view.");
        if (view.TriggerCount) {
            constexpr auto required = TYE_ABI_ASYNC_FEATURE_WORK_TOKEN | TYE_ABI_ASYNC_FEATURE_TRIGGER | TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER;
            if (!access || !access->RuntimeGrant().IsValid() || (access->RuntimeGrant().GrantedFeatures & required) != required)
                return Output::Failure("module.plan_trigger_ungranted", "Source triggers require the original complete grant.");
        }
        TyePlanCommandRegistryViewV1 registry{};
        TyeAbiModuleError registryError{};
        const bool hasRegistry = source.Snapshot(source.Header.Context,
            TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION,
            TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH,
            reinterpret_cast<View*>(&registry), sizeof(registry),
            &registryError) != 0;
        auto captured = OwnedSourceSnapshot<View>::Copy(
            view, request.Preparation()->Budget(), object,
            request.Preparation()->RootLifetime(),
            hasRegistry ? &registry : nullptr);
        if (!captured) return Output::Failure(captured.GetError());
        auto prepared = PrepareSourcePlan(captured.Value());
        if (!prepared) return Output::Failure(prepared.GetError());
        const auto& proof = *request.Preparation();
        const auto& selection = *request.Selected();
        auto output = Output::Success({proof.Owner(), world, selection.Id, prepared.Value().Fingerprint,
            proof.Descriptor().PlanPolicyFingerprint, proof.Descriptor().Async.DeclarationHash,
            proof.Descriptor().Async.ManifestFingerprint, selection.Kind, selection.Source, view.HostCount, view.CommandCount});
        if (retained) retained->emplace(std::move(prepared).Value());
        return output;
    };
    auto result = [&]() -> Output {
        try { return observe(); }
        catch (...) { return Output::Failure("world.location_source_prepare_failed", "Host source preparation failed."); }
    }();
    return result;
}

} // namespace

Result<WorldManager::LocationSourceObservation> CaptureLocationSourceSnapshot(
    const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
    const std::shared_ptr<void>& object,
    const std::shared_ptr<AccessProviderSession>& access, bool retainPlan,
    std::optional<PreparedSourcePlan<TyeLocationPlanViewV1>>& plan) {
    using Output = Result<WorldManager::LocationSourceObservation>;
    const auto& proof = *request.Preparation();
    const auto selected = *request.Selected();
    TyeAbiModuleError error{};
    if (selected.Source == TYE_LOCATION_SOURCE_PLACEMENT1) {
        TyeLocationPlanSourceV1 source{};
        const TyeAbiHostExtensionRequest query{sizeof(query), 1, sizeof(source), TYE_ABI_HOST_SCOPE_OBJECT,
            TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, {}};
        if (!proof.LocationSource() || !proof.LocationSource()->GetSource(proof.LocationSource()->Header.Context,
            selected.Kind, selected.Id, object.get(), &query, &source, sizeof(source), &error))
            return Output::Failure("world.location_source_failed", "The selected Location Source rejected acquisition.");
        if (!TyeValidateLocationPlanSourceV1(&source)) return Output::Failure("world.location_source_invalid", "Invalid Location Source.");
        return ObserveLocationSnapshot<TyeLocationPlanSourceV1, TyeLocationPlanViewV1>(source,
            TYE_LOCATION_PLAN_VIEW_HASH, request, world, object, access, retainPlan ? &plan : nullptr);
    }
    TyeObjectPlanSourceV1 source{};
    const TyeAbiHostExtensionRequest query{sizeof(query), 1, sizeof(source), TYE_ABI_HOST_SCOPE_OBJECT,
        TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH, {}};
    if (!proof.OldSource() || !proof.OldSource()->GetSource(proof.OldSource()->Header.Context,
        selected.Kind, selected.Id, object.get(), &query, &source, sizeof(source), &error))
        return Output::Failure("world.location_source_failed", "The selected old Source rejected acquisition.");
    if (!TyeValidateObjectPlanSourceV1(&source)) return Output::Failure("world.location_source_invalid", "Invalid old Source.");
    return ObserveLocationSnapshot<TyeObjectPlanSourceV1, TyePlanViewV1>(source,
        TYE_PLAN_VIEW_HASH, request, world, object, access);
}

} // namespace tye
