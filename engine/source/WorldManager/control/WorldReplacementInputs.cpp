#include "WorldReplacementStagingPrivate.hpp"

namespace tye {
auto WorldManager::ReplacementStaging::ValidateInputs() -> Result<void> {
    const bool exactQuiescence =
        manager.MatchesQuiesceSnapshot(state.ObjectQuiesce, previousState) &&
        state.ObjectQuiesce.Owner() == state.PreviousOwner;
    ownerWideQuiescence =
        exactQuiescence && state.ObjectQuiesce._state->Covers == WorldQuiesceTransaction::State::Coverage::OwnerAll;
    const bool scopedQuiescence =
        exactQuiescence && state.ObjectQuiesce._state->Covers == WorldQuiesceTransaction::State::Coverage::OwnerWorld &&
        !previousState.HadStaticScope && previousState.Worlds.size() == 1 &&
        previousState.Worlds.front().Handle == state.ObjectQuiesce.World();
    if (previousState.Owner != state.PreviousOwner ||
        (state.Change == WorldChangeCandidate::State::Kind::Replacement &&
         !ownerWideQuiescence && !scopedQuiescence)) {
        return Result<void>::Failure(
            "module.invalid_world_state_snapshot",
            "World staging requires a matching owner snapshot; replacement also requires quiescence.");
    }
    state.OwnerWideQuiescence = ownerWideQuiescence;
    state.AffectsStatic = previousState.HadStaticScope;
    state.StaticRootRevision = manager._staticRoot.Revision();
    if (!codeLifetime) {
        return Result<void>::Failure(
            "world.generation_lifetime_missing",
            "A staged World generation requires an address-stable code lifetime.");
    }
    if (descriptor.Location) {
        for (const auto& rule : descriptor.Location->Objects) {
            bool staticScope = rule.ObjectKind == TYE_PLAN_OBJECT_LAUNCHER;
            bool worldScope = rule.ObjectKind == TYE_PLAN_OBJECT_SYSTEM;
            if (rule.ObjectKind == TYE_PLAN_OBJECT_CONTROL) {
                const auto control = std::find_if(descriptor.Controls.begin(), descriptor.Controls.end(),
                    [&](const auto& value) { return value.Type == rule.ObjectType; });
                if (control == descriptor.Controls.end())
                    return Result<void>::Failure("world.candidate_source_identity", "Declared location Control is absent.");
                staticScope = control->Scope == abi::ObjectScope::Static;
                worldScope = control->Scope == abi::ObjectScope::World;
            } else if (rule.ObjectKind == TYE_PLAN_OBJECT_SYSTEM) {
                staticScope = true;
            }
            const auto count = [&](WorldHandle world) {
                return std::count_if(sources.begin(), sources.end(), [&](const auto& input) {
                    const auto* selected = input.Request.Selected();
                    return input.World == world && selected && selected->Kind == rule.ObjectKind &&
                        selected->Id == rule.ObjectType;
                });
            };
            const bool needsLauncher = rule.ObjectKind == TYE_PLAN_OBJECT_LAUNCHER &&
                !previousState.Worlds.empty() &&
                !manager._launcherState->Instances.contains({ownerGeneration, rule.ObjectType});
            if (staticScope && (state.AffectsStatic || needsLauncher) && count({}) != 1)
                return Result<void>::Failure("world.candidate_source_required", "A Static location object needs exactly one fixed Source target.");
            if (worldScope)
                for (const auto& scope : previousState.Worlds)
                    if (count(scope.Handle) != 1)
                        return Result<void>::Failure("world.candidate_source_required", "A World location object needs exactly one fixed Source target.");
        }
    }
    if (!sources.empty()) {
        if (!manager._locationObjects || sources.size() > 64 || state.LocationInputs)
            return Result<void>::Failure("world.candidate_location_inputs", "Candidate requires one bounded immutable location selection.");
        auto directory = manager._locationObjects->Directory;
        auto allocated = MakeLocationPreparationInputs(directory, state.PreparationDeadlineNs);
        if (!allocated) return Result<void>::Failure(allocated.GetError());
        auto inputs = std::move(allocated).Value();
        for (const auto& input : sources) {
            if (!input.Controller || !input.Request.Preparation() || !input.Request.Selected() ||
                input.Request.Preparation()->Owner() != ownerGeneration ||
                &input.Request.Preparation()->Descriptor() != &descriptor ||
                input.Request.Preparation()->RootLifetime() != codeLifetime)
                return Result<void>::Failure("world.candidate_source_identity", "All candidate inputs must belong to the original generation before callbacks.");
            const auto& object = *input.Controller->_state;
            if (object.Directory != directory || object.Owner != ownerGeneration || object.World != input.World ||
                object.Type != input.Request.Selected()->Id || object.Object ||
                input.Controller->Inspect() != LocationObjectConstruction::Phase::Empty)
                return Result<void>::Failure("world.candidate_location_identity", "The candidate must own fresh exact location objects.");
            auto lease = directory->Acquire(object.Location, LocationDirectory::LeaseKind::Object);
            if (!lease) return Result<void>::Failure(lease.GetError());
            inputs->Objects[inputs->Count++] = std::move(lease).Value();
        }
        state.LocationInputs = std::move(inputs);
    }
    return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::sourceFor(WorldHandle world, std::uint32_t kind, TypeId type) -> const LocationQuiesceTarget* {

        const auto found = std::find_if(sources.begin(), sources.end(), [&](const auto& input) {
            const auto* selected = input.Request.Selected();
            return input.World == world && selected && selected->Kind == kind && selected->Id == type;
        });
        return found == sources.end() ? nullptr : &*found;
}

auto WorldManager::ReplacementStaging::prepareSource(const LocationQuiesceTarget& input, const std::vector<std::uint8_t>* previous,
    std::shared_ptr<void> ports, const abi::LauncherBindingContext* binding) -> Result<PreparedSourceObject> {

        if (!input.Request.Preparation() || input.Request.Preparation()->Owner() != ownerGeneration ||
            &input.Request.Preparation()->Descriptor() != &descriptor || input.Request.Preparation()->RootLifetime() != codeLifetime)
            return Result<PreparedSourceObject>::Failure("world.candidate_source_identity", "Candidate Source must match the exact generation descriptor and code owner.");
        PreparedSourceObject entry;
        std::shared_ptr<ISystemHost> host;
        ++consumedSourceCount;
        auto& object = *input.Controller->_state;
        object.PreparationInputs = state.LocationInputs;
        object.PreparationBefore = state.LastLocationPreparation;
        object.Object = state.LocationInputs->Objects[static_cast<std::size_t>(&input - sources.data())];
        auto releaseInputs = [&](LocationObjectConstruction::State*) noexcept {
            state.LastLocationPreparation = std::move(object.PreparationBefore);
            object.PreparationInputs.reset();
            // Registration/validation can reject before Prepare takes custody.
            if (input.Controller->Inspect() == LocationObjectConstruction::Phase::Empty) object.Object.reset();
        };
        std::unique_ptr<LocationObjectConstruction::State, decltype(releaseInputs)> inputScope(&object, releaseInputs);
        // This scope borrows the original snapshot. The concrete Restore
        // payload copies/charges its own bytes before any owner dispatch.
        auto prepared = manager.PrepareLocationSourceImpl(input.World, input.Request, input.Controller, resources, &host,
            {!input.Request.Control() || previous != nullptr, previous, 0}, input.World.IsValid(), &entry,
            std::move(ports), binding, configuration);
        if (!prepared) return Result<PreparedSourceObject>::Failure(prepared.GetError());
        if (entry.Control) entry.Control->PreparationStorage = state.PreparationStorage;
        if (entry.System) entry.System->PreparationStorage = state.PreparationStorage;
        if (entry.Launcher) entry.Launcher->PreparationStorage = state.PreparationStorage;
        return Result<PreparedSourceObject>::Success(std::move(entry));
}

auto WorldManager::ReplacementStaging::findControl(TypeId type) -> std::vector<ControlDescriptorSnapshot>::const_iterator {

        return std::find_if(
            descriptor.Controls.begin(),
            descriptor.Controls.end(),
            [type](const auto& candidate) { return candidate.Type == type; });
}

auto WorldManager::ReplacementStaging::ValidateInventory() -> Result<void> {
    for (const auto& candidate : descriptor.Controls) {
        if (candidate.Construction ==
            abi::ObjectConstructionKind::ProjectFactory) {
            continue;
        }
        auto& scopeTypes = candidate.Scope == abi::ObjectScope::World
                               ? candidateWorldControlTypes
                               : candidateStaticControlTypes;
        if (!scopeTypes.insert(candidate.Type).second) {
            return Result<void>::Failure(
                "module.reload_duplicate_control",
                "A replacement descriptor contains duplicate Control TypeIds in one scope.");
        }
    }
    for (const auto& candidate : descriptor.Systems) {
        if (candidate.Construction ==
            abi::ObjectConstructionKind::ProjectFactory) {
            continue;
        }
        if (!candidateSystemTypes.insert(candidate.Type).second) {
            return Result<void>::Failure(
                "module.reload_duplicate_system",
                "A replacement descriptor contains duplicate System TypeIds.");
        }
    }
    const auto preflightScope = [&]<typename ControlMap, typename SystemMap>(
                                    const ControlMap& controls,
                                    const SystemMap& systems,
                                    const auto& candidateControlTypes) -> Result<void> {
        for (const auto type : candidateControlTypes) {
            const auto existing = controls.find(type);
            if (existing != controls.end() &&
                existing->second.Owner != state.PreviousOwner) {
                return Result<void>::Failure(
                    "module.reload_world_control_collision",
                    "A replacement Control TypeId collides with a Context installed directly in the target World scope.");
            }
        }
        for (const auto type : candidateSystemTypes) {
            const auto existing = systems.find(type);
            if (existing != systems.end() &&
                existing->second.Owner != state.PreviousOwner) {
                return Result<void>::Failure(
                    "module.reload_world_system_collision",
                    "A replacement System TypeId collides with a Context installed directly in the target World scope.");
            }
        }
        return Result<void>::Success();
    };
    if (previousState.HadStaticScope) {
        auto collision = preflightScope(
            manager._statics, manager._staticSystems, candidateStaticControlTypes);
        if (!collision) {
            return collision;
        }
    }
    std::unordered_set<WorldHandle, HandleHash<WorldHandle>> snapshotWorlds;
    state.WorldBaselines.reserve(previousState.Worlds.size());
    for (const auto& scope : previousState.Worlds) {
        if (!snapshotWorlds.insert(scope.Handle).second) {
            return Result<void>::Failure(
                "module.reload_duplicate_world_scope",
                "The captured replacement state contains the same World more than once.");
        }
        const auto* world = manager._worlds.Get(scope.Handle);
        if (world == nullptr) {
            return Result<void>::Failure(
                "module.reload_world_missing",
                "A World disappeared after old-generation state capture.");
        }
        state.WorldBaselines.push_back(
            WorldChangeCandidate::State::WorldBaseline{
                scope.Handle,
                world->RootSystemHost == nullptr
                    ? 0
                    : world->RootSystemHost->Revision(),
                world->BindingRevision,
                world->CodeRevision,
                world->Validation,
            });
        auto collision = preflightScope(
            world->Locals, world->Systems, candidateWorldControlTypes);
        if (!collision) {
            return collision;
        }
    }
    return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::CaptureExcludedHostPorts() -> Result<void> {
    try {
        const auto collectExcludedHostPorts = [&](const auto& entries) {
            for (const auto& [type, entry] : entries) {
                static_cast<void>(type);
                if (entry.Owner == state.PreviousOwner && entry.HostPorts) {
                    state.ExcludedHostPorts.push_back(entry.HostPorts.get());
                }
            }
        };
        if (previousState.HadStaticScope) {
            state.ExcludedHostPorts.reserve(
                state.ExcludedHostPorts.size() + manager._statics.size() +
                manager._staticSystems.size());
            collectExcludedHostPorts(manager._statics);
            collectExcludedHostPorts(manager._staticSystems);
        }
        for (const auto& scope : previousState.Worlds) {
            const auto* world = manager._worlds.Get(scope.Handle);
            if (world == nullptr) {
                return Result<void>::Failure(
                    "module.reload_world_missing",
                    "A World disappeared while its Host Port projection was captured.");
            }
            state.ExcludedHostPorts.reserve(
                state.ExcludedHostPorts.size() + world->Locals.size() +
                world->Systems.size());
            collectExcludedHostPorts(world->Locals);
            collectExcludedHostPorts(world->Systems);
        }
    } catch (...) {
        return Result<void>::Failure(
            "host_port.exclusion_allocation_failed",
            "Core could not retain the exact Host Port exclusion set.");
    }
    return Result<void>::Success();
}
} // namespace tye
