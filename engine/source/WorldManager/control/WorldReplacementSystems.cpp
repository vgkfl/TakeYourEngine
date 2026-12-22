#include "WorldReplacementStagingPrivate.hpp"

namespace tye {
auto WorldManager::ReplacementStaging::stageSystem(WorldHandle world, const SystemDescriptorSnapshot& candidate,
    const std::vector<std::uint8_t>* previous, std::unordered_map<TypeId, ContextEntry>* locals,
    std::unordered_map<TypeId, SystemContextEntry>& target) -> Result<void> {

        if (const auto* source = sourceFor(world, TYE_PLAN_OBJECT_SYSTEM, candidate.Type)) {
            auto prepared = prepareSource(*source, previous);
            if (!prepared) return Result<void>::Failure(prepared.GetError());
            target.emplace(candidate.Type, std::move(*prepared.Value().System));
            return Result<void>::Success();
        }
        std::shared_ptr<DiagnosticBridge> diagnostics;
        auto ports = CreateHostPortBridge(
            ownerGeneration,
            world,
            candidate.Type,
            world.IsValid() ? abi::ObjectScope::World
                            : abi::ObjectScope::Static,
            descriptor,
            codeLifetime);
        std::shared_ptr<void> cAbiHostServices;
        auto value = CreateOpaqueContextValue(
            candidate,
            ownerGeneration,
            resources,
            manager._capabilities,
            manager.ControlAccessApi(),
            ports,
            nullptr,
            world,
            manager._events,
            codeLifetime,
            &diagnostics,
            &cAbiHostServices);
        if (!value) {
            return Result<void>::Failure(value.GetError());
        }
        auto system = std::move(value).Value();
        static_cast<void>(locals);
        const abi::SystemBindContext bindContext{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::SystemBindContext)),
            .World = world,
            .Scope = world.IsValid()
                         ? abi::ObjectScope::World
                         : abi::ObjectScope::Static,
            .Controls = manager.ControlAccessApi(),
        };
        auto bound = BindSystemEntry(
            candidate,
            system.get(),
            bindContext,
            ownerGeneration,
            diagnostics.get(),
            CAbiObjectHostContextFrom(cAbiHostServices));
        if (!bound) return bound;
        std::shared_ptr<ISystemHost> ownedSystemHost;
        ISystemHost* host = nullptr;
        if (IsNativeCAbiDescriptor(candidate)) {
            auto created = CreateCAbiSystemHost(
                candidate.Plan,
                system,
                ownerGeneration,
                world,
                codeLifetime,
                resources, {}, configuration, AccessSessionFrom(cAbiHostServices), manager.ControlAccessApi());
            if (!created) {
                return Result<void>::Failure(created.GetError());
            }
            ownedSystemHost = std::move(created).Value();
            host = ownedSystemHost.get();
            if (host != nullptr && world.IsValid()) {
                auto scoped = host->SetPrimaryScope(manager.ScopeOf(world));
                if (!scoped) return scoped;
            }
        } else if (candidate.GetSystemHost != nullptr) {
            host = candidate.GetSystemHost(system.get());
            if (host != nullptr) host->SetCodeLifetime(codeLifetime);
        }
        if (ports != nullptr && host != nullptr) ports->SetHost(host);
        auto restored = RestoreCandidateObject(candidate, system, previous);
        if (!restored) return restored;
        target.emplace(
            candidate.Type,
            SystemContextEntry{
                ownerGeneration,
                candidate.Type,
                std::move(system),
                candidate,
                std::move(diagnostics),
                std::move(ports),
                std::move(ownedSystemHost),
                std::move(cAbiHostServices)});
        return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::StageSystems() -> Result<void> {
    auto& stagedWorlds = state.StagedWorlds;
    auto& stagedStaticSystems = state.StagedStaticSystems;
    if (previousState.HadStaticScope) {
        for (const auto& candidate : descriptor.Systems) {
            if (candidate.Construction ==
                abi::ObjectConstructionKind::ProjectFactory) {
                continue;
            }
            const auto old = previousState.StaticSystems.find(candidate.Type);
            const auto* oldState = old == previousState.StaticSystems.end()
                                       ? nullptr
                                       : &old->second;
            auto staged = stageSystem(
                {}, candidate, oldState, nullptr, stagedStaticSystems);
            if (!staged) {
                return staged;
            }
        }
    }
    for (std::size_t index = 0; index < stagedWorlds.size(); ++index) {
        auto& staged = stagedWorlds[index];
        const auto& scope = previousState.Worlds[index];
        for (const auto& candidate : descriptor.Systems) {
            if (candidate.Construction ==
                abi::ObjectConstructionKind::ProjectFactory) {
                continue;
            }
            const auto old = scope.Systems.find(candidate.Type);
            const auto* oldState = old == scope.Systems.end()
                                       ? nullptr
                                       : &old->second;
            auto result = stageSystem(
                staged.Handle,
                candidate,
                oldState,
                &staged.Controls,
                staged.Systems);
            if (!result) {
                return result;
            }
        }
    }
    return Result<void>::Success();
}
} // namespace tye
