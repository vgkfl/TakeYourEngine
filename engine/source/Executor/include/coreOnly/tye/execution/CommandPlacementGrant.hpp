#pragma once

#include <Scheduler/include/Support/tye/system/CommandPackage.hpp>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>
#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncRuntimeTypes.hpp>

namespace tye {
class LocationObjectConstruction;
class HostCommandPlacementGrant final {
public:
    ExecutionNodeId Node() const noexcept { return _node; }
    ModuleGenerationOwner Owner() const noexcept { return _owner; }
    AsyncScopeIdentity Scope() const noexcept { return _scope; }
    std::uint64_t Role() const noexcept { return _role; }
    TyeAbiOpaqueHandle Location() const noexcept { return _location; }
    bool MatchesLocation(const LocationDirectory* directory, TyeAbiOpaqueHandle location) const noexcept {
        return _directory.get() == directory && _location.Provider == location.Provider &&
            _location.Index == location.Index && _location.Generation == location.Generation;
    }
    static constexpr std::uint64_t PolicyRevision = 1;
    bool Valid() const {
        auto health = _directory->Inspect(_location);
        return _lease && _object && _controller && _begin && _prepare && _enter && _release && _finish &&
            _directory->MatchesRole(_location, _role) && health &&
            health.Value().State == TYE_LOCATION_READY && health.Value().Health == TYE_LOCATION_HEALTHY;
    }
    bool CurrentOwner() const { return Valid() && _directory->IsCurrentOwner(_location); }
    const std::shared_ptr<LocationDirectory>& Directory() const noexcept { return _directory; }
    Result<std::shared_ptr<LocationDirectory::WorkTicket>> Prepare() const {
        return _prepare(_controller.get(), _object, _owner, _scope, _role);
    }
    Result<void> Enter(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) const {
        return _enter(_controller.get(), ticket);
    }
    void Release(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) const noexcept {
        _release(_controller.get(), ticket);
    }
    Result<std::shared_ptr<LocationDirectory::WorkTicket>> Begin() const {
        if (!CurrentOwner()) return Result<std::shared_ptr<LocationDirectory::WorkTicket>>::Failure(
            "location.command_owner_unavailable", "The original named owner is not available on this execution thread.");
        return _begin(_controller.get(), _object, _owner, _scope, _role);
    }
    Result<void> Finish(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool success) const {
        return _finish(_controller.get(), ticket, success);
    }
    template<class Append> void AppendIdentity(Append&& append) const noexcept {
        append(PolicyRevision); append(_role); append(_location.Provider);
        append(_location.Index); append(_location.Generation);
        append(_owner.Module.Index); append(_owner.Module.Generation); append(_owner.CodeGeneration);
        append(static_cast<std::uint64_t>(_scope.Kind)); append(_scope.Identity); append(_scope.Generation);
    }
private:
    friend class LocationObjectConstruction;
    HostCommandPlacementGrant() = default;
    std::shared_ptr<const void> _code;
    std::shared_ptr<LocationDirectory> _directory;
    BudgetReservation _budget;
    std::shared_ptr<LocationDirectory::Lease> _lease;
    std::shared_ptr<void> _controller, _object;
    ExecutionNodeId _node;
    ModuleGenerationOwner _owner;
    AsyncScopeIdentity _scope;
    TyeAbiOpaqueHandle _location{};
    std::uint64_t _role = 0;
    Result<std::shared_ptr<LocationDirectory::WorkTicket>> (*_begin)(void*, const std::shared_ptr<void>&, ModuleGenerationOwner, AsyncScopeIdentity, std::uint64_t) = nullptr;
    Result<std::shared_ptr<LocationDirectory::WorkTicket>> (*_prepare)(void*, const std::shared_ptr<void>&, ModuleGenerationOwner, AsyncScopeIdentity, std::uint64_t) = nullptr;
    Result<void> (*_enter)(void*, const std::shared_ptr<LocationDirectory::WorkTicket>&) = nullptr;
    void (*_release)(void*, const std::shared_ptr<LocationDirectory::WorkTicket>&) noexcept = nullptr;
    Result<void> (*_finish)(void*, const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) = nullptr;
};

// Only trusted Host plan preparation writes declarations. A declaration is not
// an execution grant. Keeping it even without authority is essential to fail
// closed while the location runtime is being connected.
class HostCommandPlacementAccess final {
public:
    template<CommandFormat T>
    static Result<void> Attach(CommandPackageBuilder<T>& builder, std::shared_ptr<const HostCommandPlacementGrant> grant) {
        auto declared = Declare(builder._package, grant->Node(), TYE_LOCATION_NAMED, grant->Role());
        if (!declared) return declared;
        return Authorize(builder._package, std::move(grant));
    }
    template<CommandFormat T>
    static Result<void> Authorize(CommandPackage<T>& package, std::shared_ptr<const HostCommandPlacementGrant> grant) {
        if (!grant || !grant->Valid()) return Result<void>::Failure("location.command_grant_invalid", "A live original location grant is required.");
        for (auto& entry : package._hostPlacements) if (entry.Node == grant->Node()) {
            if (entry.Grant || entry.Declaration.Kind != TYE_LOCATION_NAMED || entry.Declaration.Role != grant->Role())
                return Result<void>::Failure("location.command_grant_mismatch", "The grant must match one original Named declaration.");
            entry.Grant = std::move(grant); return Result<void>::Success();
        }
        return Result<void>::Failure("location.command_declaration_missing", "Authority cannot replace a missing declaration.");
    }
    template<CommandFormat T>
    static Result<void> Declare(CommandPackage<T>& package, ExecutionNodeId node,
        std::uint32_t kind, std::uint64_t role) {
        if (kind > TYE_LOCATION_NAMED || ((kind == TYE_LOCATION_NAMED) != (role != 0)) ||
            !node.IsValid() || std::none_of(package.Nodes.begin(), package.Nodes.end(),
                [&](const auto& value) { return value.Id == node; }))
            return Result<void>::Failure("location.command_declaration_invalid", "Placement requires a real node and an exact kind/role pair.");
        for (const auto& entry : package._hostPlacements)
            if (entry.Node == node)
                return Result<void>::Failure("location.command_declaration_duplicate", "Placement is declared once per actual node.");
        package._hostPlacements.push_back({node, {kind, role}, {}});
        return Result<void>::Success();
    }

    template<CommandFormat T>
    static Result<void> Validate(const CommandPackage<T>& package) {
        for (std::size_t i = 0; i < package.HostPlacements().size(); ++i) {
            const auto& entry = package.HostPlacements()[i];
            const auto found = std::find_if(package.Nodes.begin(), package.Nodes.end(),
                [&](const auto& node) { return node.Id == entry.Node; });
            if (found == package.Nodes.end())
                return Result<void>::Failure("location.command_node_missing", "Placement evidence lost its executable node.");
            for (std::size_t j = 0; j < i; ++j)
                if (package.HostPlacements()[j].Node == entry.Node)
                    return Result<void>::Failure("location.command_declaration_duplicate", "Multiple placements address the same executable node.");
            if (entry.Declaration.Kind == TYE_LOCATION_NAMED) {
                if (found->Command.Affinity == ExecutionAffinity::SchedulerThread)
                    return Result<void>::Failure("location.command_affinity_conflict", "Named placement conflicts with a forced SchedulerThread affinity.");
                if (!entry.Grant) return Result<void>::Failure("location.command_grant_required", "Named execution requires a verified Host location grant.");
                if (entry.Grant->Node() != entry.Node || entry.Grant->Owner() != found->Command.Owner ||
                    entry.Grant->Role() != entry.Declaration.Role || !entry.Grant->Valid())
                    return Result<void>::Failure("location.command_grant_mismatch", "The executable node differs from its original location authority.");
                continue;
            }
            if (entry.Declaration.Kind != static_cast<std::uint32_t>(found->Command.Affinity))
                return Result<void>::Failure("location.command_affinity_conflict", "Declared legacy placement differs from the executable affinity.");
        }
        return Result<void>::Success();
    }
};
} // namespace tye
