#ifndef TYE_CORE_SCHEDULER_INTERNAL_SYSTEM_HOST_TOPOLOGY_TRANSACTION_HPP
#define TYE_CORE_SCHEDULER_INTERNAL_SYSTEM_HOST_TOPOLOGY_TRANSACTION_HPP

// Internal kernel contract. This header is never installed for modules.

#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>

namespace tye {

// Value-only graph records from one admitted source snapshot. All identities
// are translated together before the unpublished adapter can bind Commands.
struct SourcePlanGraph final {
    std::vector<ScopedCheckPointDefinition> Points;
    std::vector<CommandCheckPointPlacement> Placements;
    std::vector<CommandExport> Exports;
    std::vector<CommandTriggerDefinition> Triggers;
};

// Runtime-plan owners may temporarily project a fully prepared topology while
// constructing an immutable candidate. The published Host revision changes
// only when that candidate is committed.
class SystemHostTopologyTransaction final {
public:
    [[nodiscard]] static std::shared_ptr<const HostPlan> BindingPlan(const ISystemHost& host) {
        return host.Plan();
    }
    // A source Plan has scoped logical Hosts without needing a recursive tree
    // of live ISystemHost objects. Use the same allocator as ordinary Hosts.
    [[nodiscard]] static SystemHostId AllocateSourceHostIdentity(ModuleGenerationOwner owner) {
        return ISystemHost::NextSystemHostId(owner);
    }

    // Final step on a fresh, unpublished C Plan candidate. Public update
    // operations still validate adapter-local IDs; remap once after those
    // operations, before Commit and before any Command Bind callback.
    static Result<void> MapSourceCommands(
        SystemHostUpdate& update, std::span<const LogicalCommandId> identities) {
        if (update._committed || !update._candidate ||
            update._candidate->Commands.size() != identities.size() ||
            !update._candidate->Exports.empty() || !update._candidate->Groups.empty() ||
            !update._candidate->CheckPoints.empty() || !update._candidate->Triggers.empty() ||
            !update._candidate->GroupMemberships.empty())
            return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source mapping requires a fresh Command-only candidate.");
        auto& plan = *update._candidate;
        const auto local = [&](LogicalCommandId id) {
            return id.Host == update._host->Id() && id.Generation == 1 && id.Slot > 0 &&
                id.Slot <= identities.size();
        };
        for (std::size_t i = 0; i < identities.size(); ++i) {
            if (!identities[i].IsValid() || !local(plan.Commands[i]->Id) || plan.Commands[i]->Id.Slot != i + 1)
                return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source Command mapping is incomplete.");
        }
        for (const auto& edge : plan.Dependencies) {
            if (!local(edge.Command) || !local(edge.Dependency))
                return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source dependency mapping is incomplete.");
        }
        for (auto& edge : plan.Dependencies) {
            edge.Command = identities[edge.Command.Slot - 1];
            edge.Dependency = identities[edge.Dependency.Slot - 1];
        }
        for (std::size_t i = 0; i < identities.size(); ++i) plan.Commands[i]->Id = identities[i];
        return Result<void>::Success();
    }

    template <typename HostMapper, typename CommandMapper>
    static Result<void> MapSourceGraph(
        SystemHostUpdate& update, std::span<const LogicalCommandId> identities,
        SourcePlanGraph& graph, HostMapper&& host, CommandMapper&& command) {
        const auto mapPoint = [&](ScopedCheckPoint& point) {
            point.Host = host(point.Host);
            return point.IsValid();
        };
        const auto mapPoints = [&](auto& points) {
            for (auto& point : points) if (!mapPoint(point)) return false;
            return true;
        };
        const auto mapBoundary = [&](CommandBoundary& boundary) {
            for (auto* nodes : {&boundary.Entries, &boundary.Exits}) {
                for (auto& node : *nodes) {
                    node.Origin = command(node.Origin);
                    if (!node.IsValid()) return false;
                }
            }
            return boundary.IsValid();
        };
        for (auto& point : graph.Points) {
            if (!mapPoint(point.Point) || !mapPoints(point.Before) || !mapPoints(point.After))
                return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source CheckPoint mapping is incomplete.");
        }
        for (auto& placement : graph.Placements) {
            if (!mapBoundary(placement.Boundary) || !mapPoints(placement.Before) || !mapPoints(placement.After))
                return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source placement mapping is incomplete.");
        }
        for (auto& exported : graph.Exports) {
            exported.SourceHost = host(exported.SourceHost);
            if (!exported.SourceHost || !mapBoundary(exported.Boundary))
                return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source export mapping is incomplete.");
        }
        for (auto& trigger : graph.Triggers) {
            trigger.Host = host(trigger.Host);
            trigger.Producer.Origin = command(trigger.Producer.Origin);
            if (!trigger.Host || !trigger.Producer.IsValid() || !mapPoint(trigger.ReleasePoint))
                return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source Trigger mapping is incomplete.");
            for (auto& target : trigger.Targets) {
                target.Command.Origin = command(target.Command.Origin);
                if (!target.Command.IsValid())
                    return Result<void>::Failure("module.plan_identity_mapping_invalid", "Source Trigger Target mapping is incomplete.");
            }
        }
        return MapSourceCommands(update, identities);
    }

    // Candidate owners inspect the same temporarily projected tree used by
    // compilation. This is kernel-only and does not expose topology to modules.
    // The candidate already owns a stable projected topology. Walk it without
    // allocating an uncharged copy of every child list or a traversal stack.
    [[nodiscard]] static const ISystemHost* NextProjected(
        const ISystemHost& root, const ISystemHost& current) {
        {
            auto lock = detail::LockSystemHostMutex(current._mutex);
            if (!current._children.empty()) return current._children.front();
        }
        auto* node = &current;
        while (node != &root) {
            const auto* parent = node->Parent();
            if (!parent) return nullptr;
            auto lock = detail::LockSystemHostMutex(parent->_mutex);
            const auto found = std::find(parent->_children.begin(), parent->_children.end(), node);
            if (found == parent->_children.end()) return nullptr;
            if (std::next(found) != parent->_children.end()) return *std::next(found);
            node = parent;
        }
        return nullptr;
    }

    // Called only while the new adapter is unpublished, before its first build.
    static void SetSourcePlanFingerprint(ISystemHost& host, std::uint64_t value) noexcept {
        host._sourcePlanFingerprint = value;
    }
    static std::uint64_t SourcePlanFingerprint(const ISystemHost& host)noexcept{return host._sourcePlanFingerprint;}

    [[nodiscard]] static bool ActivatePrepared(
        ISystemHost& host,
        SystemHostConnectionToken& token) noexcept {
        return host.CommitPreparedConnect(token, false);
    }

    // Synchronous, unpublished projection borrows the original preparation.
    // Keep its token/registry entry intact so undo never prepares or allocates.
    [[nodiscard]] static bool ProjectPrepared(ISystemHost& host, ISystemHost& parent) noexcept {
        if (&host == &parent) return false;
        auto lock = detail::LockSystemHostMutexes(host._mutex, parent._mutex);
        if (host._parent || host._preparedParent != &parent || !host._preparedTokenState ||
            !parent.HasPreparedChildLocked(host, *host._preparedTokenState) ||
            parent._children.size() == parent._children.capacity()) return false;
        parent._children.push_back(&host);
        host._parent = &parent;
        host._boundary = host._preparedBoundary;
        return true;
    }

    static void DetachProjection(ISystemHost& host) noexcept {
        for (;;) {
            ISystemHost* parent;
            { auto lock = detail::LockSystemHostMutex(host._mutex); parent = host._parent; }
            if (!parent) return;
            auto lock = detail::LockSystemHostMutexes(host._mutex, parent->_mutex);
            if (host._parent != parent) continue;
            auto& children = parent->_children;
            children.erase(std::remove(children.begin(), children.end(), &host), children.end());
            host._parent = nullptr;
            host._boundary = {};
            return;
        }
    }

    [[nodiscard]] static bool RestoreResident(ISystemHost& host, ISystemHost& parent,
        BoundaryContract boundary, bool markChanged) noexcept {
        if (&host == &parent) return false;
        {
            auto lock = detail::LockSystemHostMutexes(host._mutex, parent._mutex);
            if (host._parent || host._preparedParent ||
                parent._children.size() == parent._children.capacity()) return false;
            parent._children.push_back(&host);
            host._parent = &parent;
            host._boundary = boundary;
        }
        if (markChanged) parent.MarkChanged();
        return true;
    }

    static void Detach(ISystemHost& host) noexcept {
        host.Disconnect(false);
    }
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_INTERNAL_SYSTEM_HOST_TOPOLOGY_TRANSACTION_HPP
