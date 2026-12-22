#ifndef TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_PACKAGE_HPP
#define TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_PACKAGE_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <Scheduler/include/Support/tye/system/CommandFormat.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <Scheduler/include/Interface/tye/system/CommandRegistration.hpp>
#include <Scheduler/include/Interface/tye/system/ExecutionAffinity.hpp>
#include <Scheduler/include/Interface/tye/system/CommandAccess.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

class CommandBindContext;
struct CommandContextTable;
class HostCommandPlacementGrant;
class HostCommandPlacementAccess;

// Declaration and authority travel separately: losing a grant must never turn
// a Named declaration into a legacy worker command. The authority is opaque
// to installed SDK consumers and can only be produced by the Host.
struct CommandPlacementDeclaration final {
    std::uint32_t Kind = 0;
    std::uint64_t Role = 0;
    friend bool operator==(const CommandPlacementDeclaration&, const CommandPlacementDeclaration&) = default;
};
struct CommandPlacementBinding final {
    ExecutionNodeId Node;
    CommandPlacementDeclaration Declaration;
    std::shared_ptr<const HostCommandPlacementGrant> Grant;
};

enum class ExecutionEdgeKind : std::uint8_t {
    Dependency,
    Ordering,
};

struct CommandPackageEdge final {
    ExecutionNodeId Dependency;
    ExecutionNodeId Command;
    ExecutionEdgeKind Kind = ExecutionEdgeKind::Dependency;

    friend constexpr bool operator==(
        const CommandPackageEdge&,
        const CommandPackageEdge&) = default;
};

struct CommandBoundary final {
    std::vector<ExecutionNodeId> Entries;
    std::vector<ExecutionNodeId> Exits;

    [[nodiscard]] bool IsValid() const noexcept {
        return !Entries.empty() && !Exits.empty();
    }
};

struct ScopedCheckPoint final {
    SystemHostId Host = 0;
    TypeId Point = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Host != 0 && Point != 0;
    }

    friend constexpr bool operator==(
        const ScopedCheckPoint&,
        const ScopedCheckPoint&) = default;
};

struct ScopedCheckPointDefinition final {
    ScopedCheckPoint Point;
    std::string StableName;
    std::vector<ScopedCheckPoint> Before;
    std::vector<ScopedCheckPoint> After;
};

struct CommandCheckPointPlacement final {
    CommandBoundary Boundary;
    std::vector<ScopedCheckPoint> Before;
    std::vector<ScopedCheckPoint> After;
};

enum class TriggerTargetPolicy : std::uint8_t { RequireSuccess, ObserveTerminal };

struct CommandTriggerTarget final {
    ExecutionNodeId Command;
    TriggerTargetPolicy Policy = TriggerTargetPolicy::RequireSuccess;
};

// Static graph declaration only. Work state, sequence and physical-exit
// ownership are supplied by the Host after candidate admission.
struct CommandTriggerDefinition final {
    SystemHostId Host = 0;
    TypeId Trigger = 0;
    ExecutionNodeId Producer;
    ScopedCheckPoint ReleasePoint;
    std::vector<CommandTriggerTarget> Targets;
    std::uint32_t QueueDepth = 1;
};

struct CommandAccessBoundary final {
    LogicalCommandId Command;
    CommandAccessKey Key;
    CommandAccessMode Mode = CommandAccessMode::Read;
    std::string DebugName;
    CommandBoundary Boundary;
    SystemHostId Consumer = 0;
    CommandAccessLayoutEvidence Layout;
};

struct CommandBoundaryMapping final {
    ExecutionNodeId Source;
    CommandBoundary Target;
};

struct CommandExport final {
    SystemHostId SourceHost = 0;
    TypeId Port = 0;
    std::string Name;
    CommandBoundary Boundary;
};

struct DeferredCommandBinding final {
    LogicalCommandId Command;
    ModuleGenerationOwner Owner;
    std::shared_ptr<void> Instance;
    std::shared_ptr<const CommandContextTable> Contexts;
    void (*Bind)(void*, CommandBindContext&) noexcept = nullptr;
    // Explicit source-author factory. Each exported candidate receives a fresh
    // binding instance; the source definition and resident instances stay frozen.
    std::shared_ptr<void> (*PrepareInstance)(const void*) = nullptr;
};

struct CommandPackageHost final {
    SystemHostId Host = 0;
    SystemHostId Parent = 0;
    std::string Name;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    friend bool operator==(const CommandPackageHost&, const CommandPackageHost&) = default;
};

template <CommandFormat TCommand>
struct CommandPackageNode final {
    ExecutionNodeId Id;
    TCommand Command;
    std::shared_ptr<const DeferredCommandBinding> DeferredBinding;
    RegisteredCommandType Registration;
};

template <CommandFormat TCommand>
struct CommandPackage final {
    CommandPackage() = default;
    CommandPackage(const CommandPackage&) = default;
    CommandPackage& operator=(const CommandPackage&) = default;
    CommandPackage(CommandPackage&&) noexcept = default;
    CommandPackage& operator=(CommandPackage&&) noexcept = default;

    ~CommandPackage() {
        // Command instances, Context control blocks, and access-proof anchors
        // may execute destructors implemented by a runtime DSO. Keep the
        // retained code owners alive until all module-created storage is gone.
        // Source adaptation quotas also cover these metadata containers; clear
        // alone leaves their allocations alive after CodeLifetimes is released.
        const auto release = []<typename T>(std::vector<T>& values) noexcept {
            std::vector<T>{}.swap(values);
        };
        release(Nodes);
        release(Accesses);
        release(_hostAccessGrants);
        release(_hostPlacements);
        release(Exports);
        release(Capabilities);
        release(Triggers);
        release(Placements);
        release(CheckPoints);
        release(Edges);
        release(SourcePlanInputs);
        release(Hosts);
    }

    SystemHostId SourceHost = 0;
    std::uint64_t SourceRevision = 0;
    std::vector<CommandPackageNode<TCommand>> Nodes;
    // Populated only for deferred ABI export, from the actual Host tree.
    std::vector<CommandPackageHost> Hosts;
    // Validated module snapshot identities survive flattening and translation.
    std::vector<std::pair<SystemHostId, std::uint64_t>> SourcePlanInputs;
    std::vector<CommandPackageEdge> Edges;
    std::vector<ScopedCheckPointDefinition> CheckPoints;
    std::vector<CommandCheckPointPlacement> Placements;
    std::vector<CommandTriggerDefinition> Triggers;
    std::vector<CommandAccessBoundary> Accesses;
    std::vector<CommandCapabilityDeclaration> Capabilities;
    std::vector<CommandExport> Exports;
    std::vector<std::shared_ptr<const void>> CodeLifetimes;
    const std::vector<std::shared_ptr<const HostCommandAccessGrantSet>>& HostAccessGrants() const noexcept {
        return _hostAccessGrants;
    }
    const std::vector<CommandPlacementBinding>& HostPlacements() const noexcept { return _hostPlacements; }

    // Apply a World candidate's optional-command selection before publication.
    // A removed command may depend on a retained one, but a retained command
    // must never depend on a removed command or trigger target.
    Result<void> AdmitOptionalCommands(const std::unordered_set<TypeId>& selected) {
        std::unordered_set<ExecutionNodeId, ExecutionNodeIdHash> removed;
        std::unordered_set<LogicalCommandId, LogicalCommandIdHash> removedCommands;
        std::unordered_map<TypeId, const RegisteredCommandType*> registrations;
        for (const auto& node : Nodes) {
            const auto& registration = node.Registration;
            if (!registration.IsRegistered()) continue;
            const auto [found, inserted] = registrations.emplace(
                registration.StableId, &registration);
            if (!inserted &&
                (found->second->StableKey != registration.StableKey ||
                 found->second->HistoryNumber != registration.HistoryNumber ||
                 found->second->Required != registration.Required)) {
                return Result<void>::Failure(
                    "world.command_registration_conflict",
                    "One stable Command identity has conflicting declarations.");
            }
            if (!registration.Required && !selected.contains(registration.StableId)) {
                removed.insert(node.Id);
                removedCommands.insert(node.Id.Origin);
            }
        }
        for (const auto id : selected) {
            const auto found = registrations.find(id);
            if (found == registrations.end() || found->second->Required)
                return Result<void>::Failure(
                    "world.selected_command_missing",
                    "A selected optional Command is not provided by the installed World modules.");
        }
        if (removed.empty()) return Result<void>::Success();
        const auto excluded = [&](ExecutionNodeId id) {
            return removed.contains(id);
        };
        const auto boundaryState = [&](const CommandBoundary& boundary) {
            bool present = false, absent = false;
            for (const auto id : boundary.Entries) (excluded(id) ? absent : present) = true;
            for (const auto id : boundary.Exits) (excluded(id) ? absent : present) = true;
            return std::pair{present, absent};
        };
        for (const auto& edge : Edges) {
            if (!excluded(edge.Command) && excluded(edge.Dependency))
                return Result<void>::Failure(
                    "world.command_dependency_excluded",
                    "A retained Command depends on an unselected optional Command.");
        }
        for (const auto& trigger : Triggers) {
            if (excluded(trigger.Producer)) {
                if (std::any_of(trigger.Targets.begin(), trigger.Targets.end(),
                                [&](const auto& target) { return !excluded(target.Command); }))
                    return Result<void>::Failure(
                        "world.command_trigger_excluded",
                        "An excluded Trigger producer still has a retained target.");
                continue;
            }
            if (std::any_of(trigger.Targets.begin(), trigger.Targets.end(),
                            [&](const auto& target) { return excluded(target.Command); }))
                return Result<void>::Failure(
                    "world.command_trigger_excluded",
                    "A retained Trigger targets an unselected optional Command.");
        }
        for (const auto& placement : Placements) {
            const auto [present, absent] = boundaryState(placement.Boundary);
            if (present && absent)
                return Result<void>::Failure(
                    "world.command_boundary_partial",
                    "An optional Command selection would split a CheckPoint boundary.");
        }
        for (const auto& access : Accesses) {
            const auto [present, absent] = boundaryState(access.Boundary);
            if (present && absent)
                return Result<void>::Failure(
                    "world.command_boundary_partial",
                    "An optional Command selection would split an access boundary.");
            if (!removedCommands.contains(access.Command) && absent)
                return Result<void>::Failure(
                    "world.command_access_excluded",
                    "A retained Command has an excluded access boundary.");
        }
        for (const auto& exported : Exports) {
            const auto [present, absent] = boundaryState(exported.Boundary);
            if (present && absent)
                return Result<void>::Failure(
                    "world.command_boundary_partial",
                    "An optional Command selection would split an exported port.");
        }
        std::erase_if(Nodes, [&](const auto& node) { return excluded(node.Id); });
        std::erase_if(Edges, [&](const auto& edge) { return excluded(edge.Command); });
        std::erase_if(Triggers, [&](const auto& trigger) { return excluded(trigger.Producer); });
        std::erase_if(Placements, [&](const auto& placement) {
            return boundaryState(placement.Boundary).second;
        });
        std::erase_if(Accesses, [&](const auto& access) {
            return removedCommands.contains(access.Command);
        });
        std::erase_if(Capabilities, [&](const auto& capability) {
            return removedCommands.contains(capability.Command);
        });
        std::erase_if(Exports, [&](const auto& exported) {
            return boundaryState(exported.Boundary).second;
        });
        std::erase_if(_hostPlacements, [&](const auto& binding) {
            return excluded(binding.Node);
        });
        return Result<void>::Success();
    }
private:
    template<CommandFormat> friend class CommandPackageBuilder;
    friend class HostCommandPlacementAccess;
    std::vector<CommandPlacementBinding> _hostPlacements;
    // Incomplete Host-owned evidence only; never part of C System plan export.
    std::vector<std::shared_ptr<const HostCommandAccessGrantSet>> _hostAccessGrants;
};

struct ErasedCommandPackage final {
    CommandFormatView Format;
    SystemHostId SourceHost = 0;
    std::uint64_t SourceRevision = 0;
    std::shared_ptr<const void> Storage;

    template <CommandFormat TCommand>
    [[nodiscard]] const CommandPackage<TCommand>* As() const noexcept {
        return Format == CommandFormatOf<TCommand>()
                   ? static_cast<const CommandPackage<TCommand>*>(Storage.get())
                   : nullptr;
    }
};

template <CommandFormat TCommand>
class CommandPackageBuilder final {
    friend class HostCommandPlacementAccess;
public:
    explicit CommandPackageBuilder(
        SystemHostId sourceHost,
        std::uint64_t sourceRevision) {
        _package.SourceHost = sourceHost;
        _package.SourceRevision = sourceRevision;
    }

    void AddSourcePlanInput(SystemHostId host, std::uint64_t fingerprint) {
        const auto input = std::make_pair(host, fingerprint);
        if (std::find(_package.SourcePlanInputs.begin(), _package.SourcePlanInputs.end(), input) ==
            _package.SourcePlanInputs.end()) _package.SourcePlanInputs.push_back(input);
    }

    Result<void> AddHost(CommandPackageHost host) {
        if (!host.Host) return Result<void>::Failure("system_host.invalid_host_identity", "An exported Host needs an identity.");
        if (!host.Parent && host.Host != _package.SourceHost) host.Parent = _package.SourceHost;
        const auto [found, inserted] = _hostIds.emplace(host.Host, _package.Hosts.size());
        if (!inserted) {
            if (_package.Hosts[found->second] == host) return Result<void>::Success();
            return Result<void>::Failure("system_host.conflicting_host_identity", "A Host has conflicting exported topology.");
        }
        try {
            _package.Hosts.push_back(std::move(host));
        } catch (...) {
            _hostIds.erase(found);
            throw;
        }
        return Result<void>::Success();
    }

    Result<void> AddNode(
        ExecutionNodeId id,
        TCommand command,
        std::shared_ptr<const DeferredCommandBinding> deferredBinding = {},
        RegisteredCommandType registration = {}) {
        if (!id.IsValid()) {
            return Result<void>::Failure(
                "system_host.invalid_execution_node",
                "A translated command requires a valid execution node identity.");
        }
        if (!_nodeIds.insert(id).second) {
            return Result<void>::Failure(
                "system_host.duplicate_execution_node",
                "A translated command package contains a duplicate execution node.");
        }
        try {
            _package.Nodes.push_back(
                CommandPackageNode<TCommand>{
                    id, std::move(command), std::move(deferredBinding),
                    std::move(registration)});
        } catch (...) {
            _nodeIds.erase(id);
            throw;
        }
        return Result<void>::Success();
    }

    Result<void> AddEdge(
        ExecutionNodeId dependency,
        ExecutionNodeId command,
        ExecutionEdgeKind kind = ExecutionEdgeKind::Dependency) {
        if (!dependency.IsValid() || !command.IsValid() ||
            dependency == command) {
            return Result<void>::Failure(
                "system_host.invalid_package_edge",
                "A translated dependency requires two distinct valid nodes.");
        }
        const CommandPackageEdge edge{dependency, command, kind};
        for (auto& existing : _package.Edges) {
            if (existing == edge) {
                return Result<void>::Success();
            }
            if (existing.Dependency == dependency &&
                existing.Command == command) {
                if (kind == ExecutionEdgeKind::Dependency) {
                    existing.Kind = kind;
                }
                return Result<void>::Success();
            }
        }
        _package.Edges.push_back(edge);
        return Result<void>::Success();
    }

    Result<void> AddCheckPoint(ScopedCheckPointDefinition definition) {
        if (!definition.Point.IsValid() || definition.StableName.empty()) {
            return Result<void>::Failure(
                "scheduler.invalid_check_point",
                "A scoped CheckPoint requires a valid owner and stable name.");
        }
        for (auto& existing : _package.CheckPoints) {
            if (existing.Point != definition.Point) {
                continue;
            }
            if (existing.StableName != definition.StableName) {
                return Result<void>::Failure(
                    "scheduler.check_point_name_conflict",
                    "The same scoped CheckPoint was declared with different names.");
            }
            auto merge = [](auto& target, const auto& source) {
                for (const auto& point : source) {
                    if (std::find(target.begin(), target.end(), point) ==
                        target.end()) {
                        target.push_back(point);
                    }
                }
            };
            merge(existing.Before, definition.Before);
            merge(existing.After, definition.After);
            return Result<void>::Success();
        }
        _package.CheckPoints.push_back(std::move(definition));
        return Result<void>::Success();
    }

    Result<void> AddPlacement(CommandCheckPointPlacement placement) {
        if (!placement.Boundary.IsValid()) {
            return Result<void>::Failure(
                "scheduler.invalid_check_point_placement",
                "A CheckPoint placement requires a valid command boundary.");
        }
        _package.Placements.push_back(std::move(placement));
        return Result<void>::Success();
    }

    Result<void> AddTrigger(CommandTriggerDefinition trigger) {
        if (!trigger.Host || !trigger.Trigger || !trigger.Producer.IsValid() ||
            !trigger.ReleasePoint.IsValid() || trigger.Targets.empty() || trigger.QueueDepth != 1)
            return Result<void>::Failure("system_host.invalid_trigger", "A Trigger requires source identity, Producer, release point, Targets and single-flight depth.");
        for (const auto& existing : _package.Triggers) {
            if (existing.Host == trigger.Host && existing.Trigger == trigger.Trigger)
                return Result<void>::Failure("system_host.duplicate_trigger", "A source Host cannot declare a Trigger twice.");
            if (existing.Producer == trigger.Producer && existing.Trigger == trigger.Trigger)
                return Result<void>::Failure("system_host.ambiguous_trigger_producer", "Arm requires a unique Trigger number for each compiled Producer.");
        }
        for (const auto& target : trigger.Targets) {
            if (!target.Command.IsValid() || target.Command == trigger.Producer ||
                static_cast<unsigned>(target.Policy) > static_cast<unsigned>(TriggerTargetPolicy::ObserveTerminal))
                return Result<void>::Failure("system_host.invalid_trigger_target", "A Trigger requires distinct Targets and an explicit terminal policy.");
        }
        _package.Triggers.push_back(std::move(trigger));
        return Result<void>::Success();
    }

    Result<void> AddAccess(CommandAccessBoundary access) {
        if (!access.Command.IsValid() || !access.Key.IsValid() ||
            !access.Boundary.IsValid() ||
            (!access.Layout.IsEmpty() && !access.Layout.IsValid())) {
            return Result<void>::Failure(
                "scheduler.invalid_command_access",
                "A command access requires a valid command, key, and boundary.");
        }
        _package.Accesses.push_back(std::move(access));
        return Result<void>::Success();
    }

    Result<void> AddCapability(CommandCapabilityDeclaration capability) {
        if (!capability.Command.IsValid() || capability.Capability == 0 ||
            !capability.Provider.IsValid() ||
            capability.ContractRevision == 0) {
            return Result<void>::Failure(
                "scheduler.invalid_command_capability_binding",
                "A Command Capability binding requires exact command, provider, and contract identities.");
        }
        const auto existing = std::find_if(
            _package.Capabilities.begin(),
            _package.Capabilities.end(),
            [&](const auto& value) {
                return value.Command == capability.Command &&
                       value.Capability == capability.Capability;
            });
        if (existing != _package.Capabilities.end()) {
            return *existing == capability
                       ? Result<void>::Success()
                       : Result<void>::Failure(
                             "scheduler.command_capability_binding_conflict",
                             "One Command package contains conflicting Capability providers.");
        }
        _package.Capabilities.push_back(std::move(capability));
        return Result<void>::Success();
    }

    Result<void> ConsumeAccessDomain(TypeId domain, SystemHostId consumer) {
        if (domain == 0 || consumer == 0) {
            return Result<void>::Failure(
                "system_host.invalid_access_consumer",
                "An access consumer requires a stable domain and SystemHost.");
        }
        for (auto& access : _package.Accesses) {
            if (access.Key.Domain == domain && access.Consumer == 0) {
                access.Consumer = consumer;
            }
        }
        return Result<void>::Success();
    }

    Result<void> Export(TypeId port, std::string name, CommandBoundary boundary) {
        return ExportFrom(
            _package.SourceHost,
            port,
            std::move(name),
            std::move(boundary));
    }

    Result<void> ExportFrom(
        SystemHostId sourceHost,
        TypeId port,
        std::string name,
        CommandBoundary boundary) {
        if (sourceHost == 0 || port == 0 || !boundary.IsValid()) {
            return Result<void>::Failure(
                "system_host.invalid_command_export",
                "A command export requires a stable port and non-empty entry/exit nodes.");
        }
        for (const auto& existing : _package.Exports) {
            if (existing.SourceHost == sourceHost && existing.Port == port) {
                return Result<void>::Failure(
                    "system_host.duplicate_command_export",
                    "A command package exported the same port more than once.");
            }
        }
        _package.Exports.push_back(
            CommandExport{
                sourceHost,
                port,
                std::move(name),
                std::move(boundary)});
        return Result<void>::Success();
    }

    [[nodiscard]] const CommandExport* FindExport(
        SystemHostId sourceHost,
        TypeId port) const noexcept {
        for (const auto& exported : _package.Exports) {
            if (exported.SourceHost == sourceHost && exported.Port == port) {
                return &exported;
            }
        }
        return nullptr;
    }

    template <typename TPort>
    [[nodiscard]] const CommandExport* FindExport(
        SystemHostId sourceHost) const noexcept {
        return FindExport(sourceHost, StableTypeIdOf<TPort>());
    }

    Result<void> DependsOn(
        const CommandBoundary& command,
        const CommandBoundary& dependency) {
        if (!command.IsValid() || !dependency.IsValid()) {
            return Result<void>::Failure(
                "system_host.invalid_boundary_dependency",
                "A boundary dependency requires non-empty Entry and Exit nodes.");
        }
        for (const auto& dependencyExit : dependency.Exits) {
            for (const auto& commandEntry : command.Entries) {
                auto added = AddEdge(
                    dependencyExit,
                    commandEntry,
                    ExecutionEdgeKind::Dependency);
                if (!added) {
                    return added;
                }
            }
        }
        return Result<void>::Success();
    }

    Result<void> DependsOn(
        SystemHostId commandHost,
        TypeId commandPort,
        SystemHostId dependencyHost,
        TypeId dependencyPort) {
        const auto* command = FindExport(commandHost, commandPort);
        const auto* dependency = FindExport(dependencyHost, dependencyPort);
        if (command == nullptr || dependency == nullptr) {
            return Result<void>::Failure(
                "system_host.export_dependency_missing",
                "A parent Host dependency references an unavailable child export.");
        }
        return DependsOn(command->Boundary, dependency->Boundary);
    }

    template <typename TCommandPort, typename TDependencyPort>
    Result<void> DependsOn(
        SystemHostId commandHost,
        SystemHostId dependencyHost) {
        return DependsOn(
            commandHost,
            StableTypeIdOf<TCommandPort>(),
            dependencyHost,
            StableTypeIdOf<TDependencyPort>());
    }

    void Retain(std::shared_ptr<const void> lifetime) {
        if (lifetime) {
            _package.CodeLifetimes.push_back(std::move(lifetime));
        }
    }

private:
    template<CommandFormat> friend class SystemHost;
    void RetainHostAccess(std::shared_ptr<const HostCommandAccessGrantSet> grants) {
        if (grants && std::find(_package._hostAccessGrants.begin(), _package._hostAccessGrants.end(), grants) == _package._hostAccessGrants.end()) {
            _package._hostAccessGrants.push_back(grants);
            if (std::find(_package.CodeLifetimes.begin(), _package.CodeLifetimes.end(), grants) == _package.CodeLifetimes.end())
                Retain(std::move(grants));
        }
    }

public:
    Result<void> Merge(CommandPackage<TCommand> package) {
        // Retain code before any module-created storage crosses this boundary,
        // including partial rejection. Copy pins so failed precharge leaves the
        // source owner intact until its own storage has been destroyed.
        for (const auto& lifetime : package.CodeLifetimes) Retain(lifetime);
        for (const auto& grants : package.HostAccessGrants()) RetainHostAccess(grants);
        for (const auto& placement : package.HostPlacements()) _package._hostPlacements.push_back(placement);
        for (auto& trigger : package.Triggers) { auto added = AddTrigger(std::move(trigger)); if (!added) return added; }
        for (auto& host : package.Hosts) { auto added = AddHost(std::move(host)); if (!added) return added; }
        for (const auto& input : package.SourcePlanInputs) AddSourcePlanInput(input.first, input.second);
        for (auto& node : package.Nodes) {
            auto added = AddNode(
                node.Id,
                std::move(node.Command),
                std::move(node.DeferredBinding),
                std::move(node.Registration));
            if (!added) {
                return added;
            }
        }
        for (const auto& edge : package.Edges) {
            auto added = AddEdge(edge.Dependency, edge.Command, edge.Kind);
            if (!added) {
                return added;
            }
        }
        for (auto& point : package.CheckPoints) {
            auto added = AddCheckPoint(std::move(point));
            if (!added) {
                return added;
            }
        }
        for (auto& placement : package.Placements) {
            auto added = AddPlacement(std::move(placement));
            if (!added) {
                return added;
            }
        }
        for (auto& access : package.Accesses) {
            auto added = AddAccess(std::move(access));
            if (!added) {
                return added;
            }
        }
        for (auto& capability : package.Capabilities) {
            auto added = AddCapability(std::move(capability));
            if (!added) {
                return added;
            }
        }
        for (auto& exported : package.Exports) {
            auto added = ExportFrom(
                exported.SourceHost,
                exported.Port,
                std::move(exported.Name),
                std::move(exported.Boundary));
            if (!added) {
                return added;
            }
        }
        return Result<void>::Success();
    }

    template <CommandFormat TInput, typename Mapper>
    Result<void> TransformFrom(
        const CommandPackage<TInput>& package,
        Mapper&& mapper) {
        // Retain code before any module-created storage crosses this boundary,
        // including partial rejection. Copy pins so failed precharge leaves the
        // source owner intact until its own storage has been destroyed.
        for (const auto& lifetime : package.CodeLifetimes) Retain(lifetime);
        for (const auto& grants : package.HostAccessGrants()) RetainHostAccess(grants);
        for (const auto& placement : package.HostPlacements()) _package._hostPlacements.push_back(placement);
        for (const auto& trigger : package.Triggers) { auto added = AddTrigger(trigger); if (!added) return added; }
        for (const auto& host : package.Hosts) { auto added = AddHost(host); if (!added) return added; }
        for (const auto& input : package.SourcePlanInputs) AddSourcePlanInput(input.first, input.second);
        for (const auto& node : package.Nodes) {
            auto transformed = mapper(node.Command);
            if (!transformed) {
                return Result<void>::Failure(transformed.GetError());
            }
            auto added = AddNode(
                node.Id,
                std::move(transformed).Value(),
                node.DeferredBinding,
                node.Registration);
            if (!added) {
                return added;
            }
        }
        for (const auto& edge : package.Edges) {
            auto added = AddEdge(edge.Dependency, edge.Command, edge.Kind);
            if (!added) {
                return added;
            }
        }
        for (const auto& point : package.CheckPoints) {
            auto added = AddCheckPoint(point);
            if (!added) {
                return added;
            }
        }
        for (const auto& placement : package.Placements) {
            auto added = AddPlacement(placement);
            if (!added) {
                return added;
            }
        }
        for (const auto& access : package.Accesses) {
            auto added = AddAccess(access);
            if (!added) {
                return added;
            }
        }
        for (const auto& capability : package.Capabilities) {
            auto added = AddCapability(capability);
            if (!added) {
                return added;
            }
        }
        for (const auto& exported : package.Exports) {
            auto added = ExportFrom(
                exported.SourceHost,
                exported.Port,
                exported.Name,
                exported.Boundary);
            if (!added) {
                return added;
            }
        }
        return Result<void>::Success();
    }

    template <CommandFormat TInput>
    Result<void> ImportMappedMetadata(
        const CommandPackage<TInput>& package,
        std::span<const CommandBoundaryMapping> mappings) {
        // Retain code before any module-created storage crosses this boundary,
        // including partial rejection. Copy pins so failed precharge leaves the
        // source owner intact until its own storage has been destroyed.
        for (const auto& lifetime : package.CodeLifetimes) Retain(lifetime);
        for (const auto& grants : package.HostAccessGrants()) RetainHostAccess(grants);
        // Check every location mapping before importing any metadata. General
        // fan-out needs an explicit Host grant per node and is not admitted.
        for (const auto& placement : package.HostPlacements()) {
            const auto found = std::find_if(mappings.begin(), mappings.end(),
                [&](const auto& m) { return m.Source == placement.Node; });
            if (found == mappings.end() || found->Target.Entries.size() != 1 ||
                found->Target.Exits.size() != 1 || found->Target.Entries.front() != found->Target.Exits.front() ||
                found->Target.Entries.front() != placement.Node)
                return Result<void>::Failure("location.command_mapping_unsupported", "Location evidence requires an identity-preserving one-to-one mapping.");
        }
        for (const auto& placement : package.HostPlacements()) _package._hostPlacements.push_back(placement);
        for (const auto& host : package.Hosts) { auto added = AddHost(host); if (!added) return added; }
        for (const auto& input : package.SourcePlanInputs) AddSourcePlanInput(input.first, input.second);
        const auto findMapping = [&](ExecutionNodeId source)
            -> const CommandBoundary* {
            const auto found = std::find_if(
                mappings.begin(),
                mappings.end(),
                [&](const auto& mapping) {
                    return mapping.Source == source;
                });
            return found == mappings.end() ? nullptr : &found->Target;
        };
        const auto mapBoundary = [&](const CommandBoundary& source)
            -> Result<CommandBoundary> {
            if (!source.IsValid()) {
                return Result<CommandBoundary>::Failure(
                    "system_host.invalid_source_boundary",
                    "Translated metadata contains an empty source boundary.");
            }
            CommandBoundary result;
            const auto append = [](auto& target, const auto& values) {
                for (const auto value : values) {
                    if (std::find(target.begin(), target.end(), value) ==
                        target.end()) {
                        target.push_back(value);
                    }
                }
            };
            for (const auto entry : source.Entries) {
                const auto* mapped = findMapping(entry);
                if (mapped == nullptr || !mapped->IsValid()) {
                    return Result<CommandBoundary>::Failure(
                        "system_host.command_boundary_mapping_missing",
                        "A translated command entry has no valid boundary mapping.");
                }
                append(result.Entries, mapped->Entries);
            }
            for (const auto exit : source.Exits) {
                const auto* mapped = findMapping(exit);
                if (mapped == nullptr || !mapped->IsValid()) {
                    return Result<CommandBoundary>::Failure(
                        "system_host.command_boundary_mapping_missing",
                        "A translated command exit has no valid boundary mapping.");
                }
                append(result.Exits, mapped->Exits);
            }
            return Result<CommandBoundary>::Success(std::move(result));
        };

        for (const auto& mapping : mappings) {
            if (!mapping.Source.IsValid() || !mapping.Target.IsValid()) {
                return Result<void>::Failure(
                    "system_host.invalid_command_boundary_mapping",
                    "A command boundary mapping requires a valid source and target.");
            }
        }
        for (std::size_t index = 0; index < mappings.size(); ++index) {
            for (std::size_t other = index + 1;
                 other < mappings.size();
                 ++other) {
                if (mappings[index].Source == mappings[other].Source) {
                    return Result<void>::Failure(
                        "system_host.duplicate_command_boundary_mapping",
                        "A source execution node has more than one boundary mapping.");
                }
            }
        }

        for (const auto& source : package.Triggers) {
            auto trigger = source;
            const auto mapOccurrence = [&](ExecutionNodeId& node) {
                const auto* mapped = findMapping(node);
                if (!mapped || mapped->Entries.size() != 1 || mapped->Exits.size() != 1 ||
                    mapped->Entries.front() != mapped->Exits.front()) return false;
                node = mapped->Entries.front(); return true;
            };
            if (!mapOccurrence(trigger.Producer))
                return Result<void>::Failure("system_host.trigger_occurrence_mapping_invalid", "A Trigger Producer needs one explicit mapped occurrence.");
            for (auto& target : trigger.Targets) if (!mapOccurrence(target.Command))
                return Result<void>::Failure("system_host.trigger_occurrence_mapping_invalid", "A Trigger Target needs one explicit mapped occurrence.");
            auto added = AddTrigger(std::move(trigger));
            if (!added) return added;
        }
        for (const auto& edge : package.Edges) {
            const auto* dependency = findMapping(edge.Dependency);
            const auto* command = findMapping(edge.Command);
            if (dependency == nullptr || command == nullptr) {
                return Result<void>::Failure(
                    "system_host.command_boundary_mapping_missing",
                    "A translated dependency has no boundary mapping.");
            }
            for (const auto dependencyExit : dependency->Exits) {
                for (const auto commandEntry : command->Entries) {
                    auto added = AddEdge(
                        dependencyExit, commandEntry, edge.Kind);
                    if (!added) {
                        return added;
                    }
                }
            }
        }
        for (const auto& point : package.CheckPoints) {
            auto added = AddCheckPoint(point);
            if (!added) {
                return added;
            }
        }
        for (const auto& placement : package.Placements) {
            auto boundary = mapBoundary(placement.Boundary);
            if (!boundary) {
                return Result<void>::Failure(boundary.GetError());
            }
            auto added = AddPlacement(CommandCheckPointPlacement{
                std::move(boundary).Value(),
                placement.Before,
                placement.After});
            if (!added) {
                return added;
            }
        }
        for (const auto& access : package.Accesses) {
            auto boundary = mapBoundary(access.Boundary);
            if (!boundary) {
                return Result<void>::Failure(boundary.GetError());
            }
            auto added = AddAccess(CommandAccessBoundary{
                access.Command,
                access.Key,
                access.Mode,
                access.DebugName,
                std::move(boundary).Value(),
                access.Consumer,
                access.Layout});
            if (!added) {
                return added;
            }
        }
        for (const auto& capability : package.Capabilities) {
            auto added = AddCapability(capability);
            if (!added) {
                return added;
            }
        }
        for (const auto& exported : package.Exports) {
            auto boundary = mapBoundary(exported.Boundary);
            if (!boundary) {
                return Result<void>::Failure(boundary.GetError());
            }
            auto added = ExportFrom(
                exported.SourceHost,
                exported.Port,
                exported.Name,
                std::move(boundary).Value());
            if (!added) {
                return added;
            }
        }
        return Result<void>::Success();
    }

    [[nodiscard]] CommandPackage<TCommand> Finish() && {
        return std::move(_package);
    }

private:
    friend class StaticSystemHost;
    CommandPackage<TCommand> _package;
    std::unordered_map<SystemHostId, std::size_t> _hostIds;
    std::unordered_set<ExecutionNodeId, ExecutionNodeIdHash> _nodeIds;
};

template <CommandFormat TCommand>
struct ErasedCommandPackageStorage final {
    std::vector<std::shared_ptr<const void>> Dependencies;
    CommandPackage<TCommand> Package;

    ErasedCommandPackageStorage(
        CommandPackage<TCommand> package,
        std::vector<std::shared_ptr<const void>> dependencies)
        : Dependencies(std::move(dependencies)),
          Package(std::move(package)) {}
};

template <CommandFormat TCommand>
ErasedCommandPackage EraseCommandPackage(
    CommandPackage<TCommand> package,
    std::vector<std::shared_ptr<const void>> dependencies = {}) {
    auto owner = std::make_shared<const ErasedCommandPackageStorage<TCommand>>(
        std::move(package), std::move(dependencies));
    std::shared_ptr<const void> storage(owner, &owner->Package);
    return ErasedCommandPackage{
        CommandFormatOf<TCommand>(),
        owner->Package.SourceHost,
        owner->Package.SourceRevision,
        std::move(storage),
    };
}

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_PACKAGE_HPP
