#include "WorldManagerPrivate.hpp"

namespace tye {
Result<void> WorldManager::PrepareCandidateTopology(WorldChangeCandidate::State& state,
    const std::shared_ptr<const void>& codeLifetime) {
    auto& stagedStatics = state.StagedStatics;
    auto& stagedStaticSystems = state.StagedStaticSystems;
    auto& stagedWorlds = state.StagedWorlds;
    auto& preparedHosts = state.PreparedHosts;
    preparedHosts.reserve(
        state.StagedLauncherInstances.size() +
        stagedStatics.size() +
        stagedStaticSystems.size() +
        std::accumulate(
            stagedWorlds.begin(),
            stagedWorlds.end(),
            std::size_t{0},
            [](std::size_t count, const auto& staged) {
                return count + staged.Controls.size() + staged.Systems.size();
            }));
    for (auto& [key, launcher] : state.StagedLauncherInstances) {
        static_cast<void>(key);
        if (state.PreparationStorage) launcher.PreparationStorage = state.PreparationStorage;
        if (launcher.Host == nullptr) {
            return Result<void>::Failure(
                "launcher.system_host_missing",
                "A staged Launcher lost its SystemHost before topology preparation.");
        }
        auto result = launcher.Host->PrepareConnect(
            _staticRoot, BoundaryContract::ScopedServices());
        if (!result) {
            return Result<void>::Failure(result.GetError());
        }
        preparedHosts.push_back(
            WorldChangeCandidate::State::PreparedHostConnection{
                launcher.Host,
                &_staticRoot,
                BoundaryContract::ScopedServices(),
                std::move(result).Value(), launcher.SystemHost, launcher.Location});
    }
    auto prepareControls = [&](auto& controls, ISystemHost& root) -> Result<void> {
        for (auto& [type, entry] : controls) {
            static_cast<void>(type);
            if (state.PreparationStorage) entry.PreparationStorage = state.PreparationStorage;
            auto* host = EntrySystemHost(entry);
            if (host == nullptr && entry.SystemHost == nullptr &&
                (!entry.Lifecycle || entry.Value == nullptr ||
                 (entry.Lifecycle->GetSystemHost == nullptr &&
                  entry.Lifecycle->Plan.Role == TYE_PLAN_ROLE_NONE))) {
                continue;
            }
            if (host == nullptr) {
                return Result<void>::Failure(
                    "world.control_system_host_missing",
                    "A Control declared a SystemHost accessor but returned null.");
            }
            if (!entry.Lifecycle || !IsNativeCAbiDescriptor(*entry.Lifecycle))
                host->SetCodeLifetime(codeLifetime);
            auto result = host->PrepareConnect(
                root,
                BoundaryContract::ScopedServices());
            if (!result) {
                return Result<void>::Failure(result.GetError());
            }
            preparedHosts.push_back(
                WorldChangeCandidate::State::PreparedHostConnection{
                    host,
                    &root,
                    BoundaryContract::ScopedServices(),
                    std::move(result).Value(), entry.SystemHost, entry.Location});
        }
        return Result<void>::Success();
    };
    auto prepareSystems = [&](auto& systems, ISystemHost& root) -> Result<void> {
        for (auto& [type, entry] : systems) {
            static_cast<void>(type);
            if (state.PreparationStorage) entry.PreparationStorage = state.PreparationStorage;
            auto* host = EntrySystemHost(entry);
            if (host == nullptr) {
                continue;
            }
            auto result = host->PrepareConnect(
                root,
                BoundaryContract::ScopedServices());
            if (!result) {
                return Result<void>::Failure(result.GetError());
            }
            preparedHosts.push_back(
                WorldChangeCandidate::State::PreparedHostConnection{
                    host,
                    &root,
                    BoundaryContract::ScopedServices(),
                    std::move(result).Value(), entry.SystemHost, entry.Location});
        }
        return Result<void>::Success();
    };
    auto preparedControls = prepareControls(stagedStatics, _staticRoot);
    if (!preparedControls) {
        return preparedControls;
    }
    auto preparedStatics = prepareSystems(stagedStaticSystems, _staticRoot);
    if (!preparedStatics) {
        return preparedStatics;
    }
    for (auto& staged : stagedWorlds) {
        auto* world = _worlds.Get(staged.Handle);
        if (world == nullptr || world->RootSystemHost == nullptr) {
            return Result<void>::Failure(
                "module.reload_world_missing",
                "A World disappeared before candidate SystemHost preparation.");
        }
        auto preparedWorldControls = prepareControls(
            staged.Controls, *world->RootSystemHost);
        if (!preparedWorldControls) {
            return preparedWorldControls;
        }
        auto preparedWorld = prepareSystems(
            staged.Systems, *world->RootSystemHost);
        if (!preparedWorld) {
            return preparedWorld;
        }
    }
    const auto ownedStaticControlCount = static_cast<std::size_t>(
        std::count_if(
            _statics.begin(),
            _statics.end(),
            [&](const auto& value) {
                return value.second.Owner == state.PreviousOwner;
            }));
    const auto ownedStaticSystemCount = static_cast<std::size_t>(
        std::count_if(
            _staticSystems.begin(),
            _staticSystems.end(),
            [&](const auto& value) {
                return value.second.Owner == state.PreviousOwner;
            }));
    std::size_t ownedLocalControlCount = 0;
    std::size_t ownedLocalSystemCount = 0;
    for (const auto& staged : stagedWorlds) {
        const auto* world = _worlds.Get(staged.Handle);
        ownedLocalControlCount += static_cast<std::size_t>(std::count_if(
            world->Locals.begin(),
            world->Locals.end(),
            [&](const auto& value) {
                return value.second.Owner == state.PreviousOwner;
            }));
        ownedLocalSystemCount += static_cast<std::size_t>(std::count_if(
            world->Systems.begin(),
            world->Systems.end(),
            [&](const auto& value) {
                return value.second.Owner == state.PreviousOwner;
            }));
    }

    try {
        state.RetiredBindingLifetimes.reserve(
            state.WorldBaselines.size() +
            static_cast<std::size_t>(state.AffectsStatic));
        if (state.AffectsStatic) {
            _statics.reserve(
                _statics.size() - ownedStaticControlCount + stagedStatics.size());
            _staticSystems.reserve(
                _staticSystems.size() - ownedStaticSystemCount +
                stagedStaticSystems.size());
            if (state.Change ==
                WorldChangeCandidate::State::Kind::Install) {
                _staticModuleLifetimes.reserve(
                    _staticModuleLifetimes.size() + 1);
            }
        }
        for (const auto& staged : stagedWorlds) {
            auto* world = _worlds.Get(staged.Handle);
            const auto ownedControls = static_cast<std::size_t>(std::count_if(
                world->Locals.begin(),
                world->Locals.end(),
                [&](const auto& value) {
                    return value.second.Owner == state.PreviousOwner;
                }));
            const auto ownedSystems = static_cast<std::size_t>(std::count_if(
                world->Systems.begin(),
                world->Systems.end(),
                [&](const auto& value) {
                    return value.second.Owner == state.PreviousOwner;
                }));
            world->Locals.reserve(
                world->Locals.size() - ownedControls + staged.Controls.size());
            world->Systems.reserve(
                world->Systems.size() - ownedSystems + staged.Systems.size());
            if (state.Change ==
                WorldChangeCandidate::State::Kind::Install) {
                world->InstalledModules.reserve(
                    world->InstalledModules.size() + 1);
                world->InstalledModuleLifetimes.reserve(
                    world->InstalledModuleLifetimes.size() + 1);
            }
        }
        if (state.AffectsStatic && state.Change ==
            WorldChangeCandidate::State::Kind::Install) {
            _staticModuleBindings.reserve(_staticModuleBindings.size() + 1);
        }
    } catch (...) {
        return Result<void>::Failure(
            "module.reload_topology_reserve_failed",
            "Core could not reserve the candidate World topology before publication.");
    }

    auto& residentHosts = state.ResidentHosts;
    residentHosts.reserve(
        state.ExcludedLauncherInstances.size() + stagedStatics.size() +
        stagedStaticSystems.size() +
        std::accumulate(
            stagedWorlds.begin(),
            stagedWorlds.end(),
            std::size_t{0},
            [](std::size_t count, const auto& staged) {
                return count + staged.Controls.size() + staged.Systems.size();
            }));
    for (const auto& key : state.ExcludedLauncherInstances) {
        const auto found = _launcherState->Instances.find(key);
        if (found == _launcherState->Instances.end() ||
            found->second.Host == nullptr) {
            return Result<void>::Failure(
                "launcher.resident_instance_missing",
                "A resident Launcher disappeared before replacement topology capture.");
        }
        const auto connection = found->second.Host->ConnectionSnapshot();
        if (connection.Parent == nullptr) {
            return Result<void>::Failure(
                "launcher.resident_topology_missing",
                "A resident Launcher SystemHost lost its parent before replacement.");
        }
        residentHosts.push_back(
            WorldChangeCandidate::State::ResidentHostConnection{
                found->second.Host,
                connection.Parent,
                connection.Boundary});
    }
    const auto captureControlResidents = [&](auto& controls) -> Result<void> {
        for (auto& [type, entry] : controls) {
            static_cast<void>(type);
            if (entry.Owner != state.PreviousOwner) {
                continue;
            }
            auto* host = EntrySystemHost(entry);
            if (host == nullptr && entry.SystemHost == nullptr &&
                (!entry.Lifecycle || entry.Value == nullptr ||
                 (entry.Lifecycle->GetSystemHost == nullptr &&
                  entry.Lifecycle->Plan.Role == TYE_PLAN_ROLE_NONE))) {
                continue;
            }
            if (host == nullptr) {
                return Result<void>::Failure(
                    "module.reload_resident_control_host_missing",
                    "A resident Control returned no SystemHost during replacement.");
            }
            const auto connection = host->ConnectionSnapshot();
            if (connection.Parent == nullptr) {
                return Result<void>::Failure(
                    "module.reload_resident_topology_missing",
                    "A resident Control SystemHost lost its parent before replacement.");
            }
            residentHosts.push_back(
                WorldChangeCandidate::State::ResidentHostConnection{
                    host, connection.Parent, connection.Boundary});
        }
        return Result<void>::Success();
    };
    const auto captureResidents = [&](auto& systems) -> Result<void> {
        for (auto& [type, entry] : systems) {
            static_cast<void>(type);
            if (entry.Owner != state.PreviousOwner) {
                continue;
            }
            auto* host = EntrySystemHost(entry);
            if (host == nullptr) {
                continue;
            }
            const auto connection = host->ConnectionSnapshot();
            if (connection.Parent == nullptr) {
                return Result<void>::Failure(
                    "module.reload_resident_topology_missing",
                    "A resident SystemHost lost its parent before replacement.");
            }
            residentHosts.push_back(
                WorldChangeCandidate::State::ResidentHostConnection{
                    host, connection.Parent, connection.Boundary});
        }
        return Result<void>::Success();
    };
    // A World-only install/replacement must never detach the same owner's
    // Static hosts. Capture exactly the scopes that commit will replace.
    if (state.AffectsStatic) {
        auto capturedStaticControls = captureControlResidents(_statics);
        if (!capturedStaticControls) {
            return capturedStaticControls;
        }
        auto capturedStatics = captureResidents(_staticSystems);
        if (!capturedStatics) {
            return capturedStatics;
        }
    }
    for (auto& staged : stagedWorlds) {
        auto* world = _worlds.Get(staged.Handle);
        auto capturedWorldControls = captureControlResidents(world->Locals);
        if (!capturedWorldControls) {
            return capturedWorldControls;
        }
        auto capturedWorld = captureResidents(world->Systems);
        if (!capturedWorld) {
            return capturedWorld;
        }
        if (state.Change != WorldChangeCandidate::State::Kind::Replacement) continue;
        for (const auto& [type, entry] : world->Locals) {
            const auto& source = entry.SystemHost;
            if (entry.Owner == state.PreviousOwner || !source || entry.Location ||
                entry.HostPorts || !IsCAbiPlanSystemHost(*source)) continue;
            const auto plan = SystemHostTopologyTransaction::BindingPlan(*source);
            const bool needsRebind = std::any_of(plan->Commands.begin(), plan->Commands.end(),
                [&](const auto& record) {
                    auto lock = detail::LockSystemHostMutex(record->BindingMutex);
                    const auto usesPrevious = [&](const auto& binding) {
                        return binding.Provider == state.PreviousOwner;
                    };
                    return record->Binding &&
                        (std::any_of(record->Binding->Controls.begin(),
                            record->Binding->Controls.end(), usesPrevious) ||
                         std::any_of(record->Binding->Capabilities.begin(),
                            record->Binding->Capabilities.end(), usesPrevious));
                });
            if (!needsRebind) continue;
            // The original source still owns its author model. Its new plan
            // must provide independent binding instances, checked alongside
            // the other candidate Commands by PrepareBindingAuthority.
            auto refreshed = RefreshCAbiPlanSystemHost(*source);
            if (!refreshed) return Result<void>::Failure(refreshed.GetError());
            auto next = std::move(refreshed).Value();
            const auto connection = source->ConnectionSnapshot();
            if (connection.Parent != world->RootSystemHost.get())
                return Result<void>::Failure("world.source_refresh_stale",
                    "The source Control lost its World connection.");
            auto connected = next->PrepareConnect(*connection.Parent, connection.Boundary);
            if (!connected) return Result<void>::Failure(connected.GetError());
            preparedHosts.push_back({next.get(), connection.Parent, connection.Boundary,
                std::move(connected).Value(), next, {}});
            residentHosts.push_back({source.get(), connection.Parent, connection.Boundary});
            state.ReboundSources.push_back({staged.Handle, type, entry.Owner, source, std::move(next)});
        }
    }

    state.OwnedStaticControlCount = ownedStaticControlCount;
    state.OwnedStaticSystemCount = ownedStaticSystemCount;
    state.OwnedLocalControlCount = ownedLocalControlCount;
    state.OwnedLocalSystemCount = ownedLocalSystemCount;
    state.RetiredControls.reserve(
        ownedStaticControlCount + ownedLocalControlCount);
    state.RetiredSystems.reserve(
        ownedStaticSystemCount + ownedLocalSystemCount);
    try {
        const auto projectedCount =
            state.StagedLauncherInstances.size() + stagedStatics.size() +
            stagedStaticSystems.size() +
            std::accumulate(
                stagedWorlds.begin(),
                stagedWorlds.end(),
                std::size_t{0},
                [](std::size_t count, const auto& staged) {
                    return count + staged.Controls.size() +
                           staged.Systems.size();
                });
        state.ProjectedHostPorts.reserve(projectedCount);
        const auto collect = [&](const auto& entries) {
            for (const auto& [type, entry] : entries) {
                static_cast<void>(type);
                if (entry.HostPorts) {
                    state.ProjectedHostPorts.push_back(entry.HostPorts);
                }
            }
        };
        for (const auto& [key, launcher] : state.StagedLauncherInstances) {
            static_cast<void>(key);
            if (launcher.HostPorts) {
                state.ProjectedHostPorts.push_back(launcher.HostPorts);
            }
        }
        collect(stagedStatics);
        collect(stagedStaticSystems);
        for (const auto& staged : stagedWorlds) {
            collect(staged.Controls);
            collect(staged.Systems);
        }
        _projectedHostPorts.reserve(state.ProjectedHostPorts.size());
    } catch (...) {
        return Result<void>::Failure(
            "host_port.projection_allocation_failed",
            "Core could not reserve the candidate Host Port projection.");
    }
    return Result<void>::Success();
}

void WorldManager::ActivateCandidateTopology(
    WorldChangeCandidate::State& state,
    bool markChanged,
    bool projection) noexcept {
    if (state.TopologyActivated) {
        return;
    }
    for (const auto& resident : state.ResidentHosts) {
        if (markChanged) {
            resident.Host->Disconnect();
        } else {
            SystemHostTopologyTransaction::Detach(*resident.Host);
        }
    }
    for (auto& prepared : state.PreparedHosts) {
        if (projection) {
            if (!prepared.Token.IsValid() ||
                !SystemHostTopologyTransaction::ProjectPrepared(*prepared.Host, *prepared.Parent))
                std::terminate();
        } else if (markChanged) {
            if (!prepared.Host->CommitPreparedConnect(prepared.Token)) {
                std::terminate();
            }
        } else {
            if (!SystemHostTopologyTransaction::ActivatePrepared(
                    *prepared.Host, prepared.Token)) {
                std::terminate();
            }
        }
    }
    state.TopologyProjected = projection;
    _projectedHostPorts.clear();
    _projectedHostPorts.insert(
        _projectedHostPorts.end(),
        state.ProjectedHostPorts.begin(),
        state.ProjectedHostPorts.end());
    _excludedHostPortBridges = &state.ExcludedHostPorts;
    _hostPortProjectionActive = true;
    _launcherState->ProjectedInstances = &state.StagedLauncherInstances;
    _launcherState->ProjectedBindings = &state.StagedLauncherBindings;
    _launcherState->ExcludedInstances = &state.ExcludedLauncherInstances;
    _launcherState->ExcludedBindings = &state.ExcludedLauncherBindings;
    _launcherState->ProjectionActive = true;
    if (state.Change == WorldChangeCandidate::State::Kind::DestroyWorld) {
        _projectedDestroyedWorld = state.DestroyedWorld;
    } else if (state.Change == WorldChangeCandidate::State::Kind::ActivateWorld) {
        _projectedActivatedWorld = state.ActivatedWorld;
    }
    state.TopologyActivated = true;
}

void WorldManager::RestoreResidentTopology(
    WorldChangeCandidate::State& state,
    bool markChanged) noexcept {
    if (!state.TopologyActivated) {
        return;
    }
    for (const auto& prepared : state.PreparedHosts) {
        if (state.TopologyProjected) {
            SystemHostTopologyTransaction::DetachProjection(*prepared.Host);
        } else if (markChanged) {
            prepared.Host->Disconnect();
        } else {
            SystemHostTopologyTransaction::Detach(*prepared.Host);
        }
    }
    for (const auto& resident : state.ResidentHosts) {
        if (!SystemHostTopologyTransaction::RestoreResident(*resident.Host,
                *resident.Parent, resident.Boundary, markChanged)) std::terminate();
    }
    _projectedHostPorts.clear();
    _excludedHostPortBridges = nullptr;
    _hostPortProjectionActive = false;
    _launcherState->ProjectedInstances = nullptr;
    _launcherState->ProjectedBindings = nullptr;
    _launcherState->ExcludedInstances = nullptr;
    _launcherState->ExcludedBindings = nullptr;
    _launcherState->ProjectionActive = false;
    _projectedDestroyedWorld = {};
    _projectedActivatedWorld = {};
    state.TopologyActivated = false;
    state.TopologyProjected = false;
}

Result<void> WorldManager::PreflightReplacement(
    WorldChangeCandidate& candidate) {
    if (!candidate.IsValid() || candidate._state->Manager != this) {
        return Result<void>::Failure(
            "world.replacement_candidate_invalid",
            "Only a staged replacement owned by this WorldManager can be preflighted.");
    }
    auto& state = *candidate._state;
    if(state.RefreshedSource){const auto& source=*state.RefreshedSource;const auto* world=_worlds.Get(source.World);
        if(!world)return Result<void>::Failure("world.source_refresh_stale","The original source World is no longer live.");const auto found=world->Locals.find(source.Type);
        if(found==world->Locals.end() || found->second.Owner!=source.Owner || found->second.SystemHost!=source.Before)return Result<void>::Failure("world.source_refresh_stale","The exact source Control changed before publication.");}
    for (const auto& source : state.ReboundSources) {
        const auto* world = _worlds.Get(source.World);
        if (!world) return Result<void>::Failure("world.source_refresh_stale",
            "The original source World is no longer live.");
        const auto found = world->Locals.find(source.Type);
        if (found == world->Locals.end() || found->second.Owner != source.Owner ||
            found->second.SystemHost != source.Before)
            return Result<void>::Failure("world.source_refresh_stale",
                "The exact source Control changed before publication.");
    }
    if (!state.TopologyActivated && std::any_of(state.PreparedHosts.begin(), state.PreparedHosts.end(),
        [](const auto& host) { return !host.Token.IsValid(); }))
        return Result<void>::Failure("world.candidate_topology_changed", "A candidate connection was cancelled after preparation.");
    if (state.AffectsStatic && !state.PreparedHosts.empty() && _staticRoot.Revision() != state.StaticRootRevision)
        return Result<void>::Failure("world.candidate_static_topology_changed", "The Static root changed after preparation.");
    for (const auto& host : state.PreparedHosts) {
        if (host.Location && ((!host.Location->_state->Directory->IsCurrentOwner(host.Location->_state->Location) &&
            (!state.LocationInputs || !state.LocationInputs->DeadlineNs)) ||
            host.Location->Inspect() != LocationObjectConstruction::Phase::Constructed))
            return Result<void>::Failure("world.location_topology_owner", "The original object owner must drive candidate graph preparation.");
    }
    if (state.ObjectQuiesce.IsValid() && !MatchesQuiescenceTargets(*state.ObjectQuiesce._state))
        return Result<void>::Failure("world.quiescence_targets_changed", "The original retirement target set changed before publication.");
    if (state.Change == WorldChangeCandidate::State::Kind::Replacement) {
        const bool quiesced =
            HasPreparedInstanceQuiescence(state.ObjectQuiesce) &&
            state.ObjectQuiesce.Owner() == state.PreviousOwner &&
            (state.OwnerWideQuiescence
                 ? state.ObjectQuiesce._state->Covers == WorldQuiesceTransaction::State::Coverage::OwnerAll
                 : state.ObjectQuiesce._state->Covers == WorldQuiesceTransaction::State::Coverage::OwnerWorld);
        if (!quiesced) {
            return Result<void>::Failure(
                "world.replacement_not_quiesced",
                "Every replacement scope must remain quiesced until publication.");
        }
    }
    const auto module = state.CandidateOwner.Module;
    if (state.AffectsStatic && state.Change == WorldChangeCandidate::State::Kind::Install &&
        _staticModuleBindings.contains(module)) {
        return Result<void>::Failure(
            "world.static_install_baseline_changed",
            "The module became installed in Static scope after staging.");
    }
    if (state.Change == WorldChangeCandidate::State::Kind::UninstallStatic &&
        !HasStaticModuleBinding(state.PreviousOwner)) {
        return Result<void>::Failure(
            "world.static_uninstall_baseline_changed",
            "The Static installation disappeared after staging.");
    }
    for (const auto& resident : state.ResidentHosts) {
        if (resident.Host == nullptr || resident.Parent == nullptr ||
            resident.Host->Parent() != resident.Parent) {
            return Result<void>::Failure(
                "world.replacement_topology_changed",
                "The resident SystemHost topology changed after replacement staging.");
        }
    }
    for (const auto& staged : state.StagedWorlds) {
        if (_worlds.Get(staged.Handle) == nullptr) {
            return Result<void>::Failure(
                "world.replacement_world_missing",
                "A target World disappeared after replacement staging.");
        }
    }
    for (const auto& baseline : state.WorldBaselines) {
        const auto* world = _worlds.Get(baseline.Handle);
        if (world == nullptr || world->RootSystemHost == nullptr ||
            world->RootSystemHost->Revision() != baseline.RootRevision ||
            world->BindingRevision != baseline.BindingRevision ||
            world->CodeRevision != baseline.CodeRevision ||
            world->Validation != baseline.Validation ||
            (state.Change == WorldChangeCandidate::State::Kind::ActivateWorld &&
             (!world->ActivationStaged || world->State != WorldState::Paused)) ||
            (state.Change == WorldChangeCandidate::State::Kind::DestroyWorld &&
             world->State != WorldState::Destroying)) {
            return Result<void>::Failure(
                state.Change == WorldChangeCandidate::State::Kind::ValidationMode
                    ? "world.validation_baseline_changed"
                    : state.Change ==
                              WorldChangeCandidate::State::Kind::DestroyWorld
                          ? "world.destroy_baseline_changed"
                    : "world.replacement_baseline_changed",
                "A target World changed after replacement staging.");
        }
        if (state.Change != WorldChangeCandidate::State::Kind::DestroyWorld) {
            const bool validation = state.Change == WorldChangeCandidate::State::Kind::ValidationMode;
            const bool refresh=state.Change==WorldChangeCandidate::State::Kind::SourceRefresh;
            const bool binding = validation || refresh || state.Change == WorldChangeCandidate::State::Kind::Install ||
                state.Change == WorldChangeCandidate::State::Kind::UninstallWorld;
            auto revision = CheckWorldRevision(*world, binding, !validation && !refresh);
            if (!revision) return revision;
        }
        if (state.Change == WorldChangeCandidate::State::Kind::Install &&
            world->InstalledModules.contains(module)) {
            return Result<void>::Failure(
                "world.install_baseline_changed",
                "The module became installed in the target World after staging.");
        }
        if (state.Change ==
                WorldChangeCandidate::State::Kind::UninstallWorld &&
            !HasModuleBinding(baseline.Handle, state.PreviousOwner)) {
            return Result<void>::Failure(
                "world.uninstall_baseline_changed",
                "The World installation disappeared after staging.");
        }
        if (state.Change == WorldChangeCandidate::State::Kind::Replacement &&
            !HasModuleBinding(baseline.Handle, state.PreviousOwner)) {
            return Result<void>::Failure(
                "world.replacement_generation_baseline_changed",
                "A target World no longer pins the replacement's previous generation.");
        }
    }
    if (state.Change == WorldChangeCandidate::State::Kind::Replacement &&
        state.AffectsStatic &&
        !HasStaticModuleBinding(state.PreviousOwner)) {
        return Result<void>::Failure(
            "world.replacement_static_generation_baseline_changed",
            "Static scope no longer pins the replacement's previous generation.");
    }
    for (const auto& key : state.ExcludedLauncherInstances) {
        const auto found = _launcherState->Instances.find(key);
        if (found == _launcherState->Instances.end() ||
            found->second.Owner != key.Owner ||
            found->second.Descriptor.Launcher != key.Launcher) {
            return Result<void>::Failure(
                "launcher.instance_baseline_changed",
                "A Launcher instance changed after candidate staging.");
        }
    }
    for (const auto identity : state.ExcludedLauncherBindings) {
        const auto found = _launcherState->Bindings.find(identity);
        if (found == _launcherState->Bindings.end() ||
            EncodeIdentity(
                found->second.View.Binding.Index,
                found->second.View.Binding.Generation) != identity ||
            (state.Change == WorldChangeCandidate::State::Kind::DestroyWorld
                 ? found->second.View.World != state.DestroyedWorld
                 : found->second.View.Owner != state.PreviousOwner)) {
            return Result<void>::Failure(
                "launcher.binding_baseline_changed",
                "A Launcher Binding changed after candidate staging.");
        }
    }
    for (const auto& [key, launcher] : state.StagedLauncherInstances) {
        static_cast<void>(launcher);
        if (_launcherState->Instances.contains(key)) {
            return Result<void>::Failure(
                "launcher.instance_baseline_changed",
                "A conflicting Launcher instance appeared after candidate staging.");
        }
    }
    for (const auto& [identity, binding] : state.StagedLauncherBindings) {
        if (_launcherState->Bindings.contains(identity)) {
            return Result<void>::Failure(
                "launcher.binding_baseline_changed",
                "A conflicting Launcher Binding appeared after candidate staging.");
        }
        const LauncherInstanceKey key{
            binding.View.Owner, binding.View.Launcher};
        const bool stagedInstance =
            state.StagedLauncherInstances.contains(key);
        const bool activeInstance =
            _launcherState->Instances.contains(key) &&
            std::find(
                state.ExcludedLauncherInstances.begin(),
                state.ExcludedLauncherInstances.end(),
                key) == state.ExcludedLauncherInstances.end();
        if (!stagedInstance && !activeInstance) {
            return Result<void>::Failure(
                "launcher.binding_instance_baseline_changed",
                "A staged Launcher Binding lost its exact-generation static instance.");
        }
    }
    for (const auto& value : state.ProjectedHostPorts) {
        if (value != nullptr &&
            !std::static_pointer_cast<HostPortObjectBridge>(value)
                 ->SealForPublication()) {
            return Result<void>::Failure(
                "host_port.publication_state_invalid",
                "A staged Host Port changed lifecycle state before publication sealing.");
        }
    }
    state.Preflighted = true;
    return Result<void>::Success();
}

Result<std::shared_ptr<const RuntimePlanSnapshot>>
WorldManager::BuildCandidatePlan(WorldChangeCandidate& candidate, BudgetLedger* budget) {
    if (candidate.IsValid() && candidate._state->Manager == this) {
        candidate._state->CandidatePlanBuilt = false;
        candidate._state->ClearAccessProjection();
    }
    auto ready = PreflightReplacement(candidate);
    if (!ready) {
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(ready.GetError());
    }
    auto& state = *candidate._state;
    // These exact Commands leave the graph at publication. Their bindings
    // stay alive until that graph retires.
    // Resolve plans and reserve all storage here, outside the publication fence.
    if(state.Change==WorldChangeCandidate::State::Kind::Replacement){
        try{
            const auto visit=[&](auto&& callback){
                for (const auto& source : state.ReboundSources) {
                    const auto plan = SystemHostTopologyTransaction::BindingPlan(*source.Before);
                    for (const auto& command : plan->Commands)
                        if (command->Owner == source.Owner) callback(*command, source.World);
                }
                for(const auto& target:state.ObjectQuiesce._state->Targets){
                    if(!target->Capture || target->IdentityOwner!=state.PreviousOwner)continue;
                    const auto* root=std::visit([](const auto& entry)->const ISystemHost*{
                        if constexpr(requires{entry.SystemHost;})return entry.SystemHost.get();else return entry.Host;
                    },target->Record);
                    if(!root)continue;
                    for(const auto* host=root;host;host=SystemHostTopologyTransaction::NextProjected(*root,*host)){
                        const auto plan=SystemHostTopologyTransaction::BindingPlan(*host);
                        for(const auto& command:plan->Commands)if(command->Owner==state.PreviousOwner)callback(*command,target->World);
                    }
                }
            };
            std::size_t count=0;visit([&](const auto&,WorldHandle){if(count==std::numeric_limits<std::size_t>::max()/sizeof(WorldChangeCandidate::State::RetiringCommand))throw std::length_error("Retiring command evidence overflow");++count;});
            BudgetReservation charge;
            if(auto* ledger=_accessBudget?_accessBudget:budget;ledger && count){
                auto reserved=ledger->Reserve({BudgetSubsystem::Graph,BudgetAdmissionCategory::Ordinary,BudgetValueKind::Estimated,
                    count*sizeof(WorldChangeCandidate::State::RetiringCommand),1,{MakeTypeId("tye.world.retiring_commands"),_scopeProviderId,1}});
                if(!reserved)return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(reserved.GetError());
                charge=std::move(reserved).Value();auto committed=charge.Commit();if(!committed)return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(committed.GetError());
            }
            BudgetReservation previous;
            std::vector<WorldChangeCandidate::State::RetiringCommand> commands;commands.reserve(count);
            visit([&](const auto& command,WorldHandle world){commands.push_back({command.Id,command.Owner,world});});
            std::sort(commands.begin(),commands.end(),[](const auto& a,const auto& b){return std::tie(a.Id.Host,a.Id.Slot,a.Id.Generation)<std::tie(b.Id.Host,b.Id.Slot,b.Id.Generation);});
            // Keep the original charge until its complete previous vector has
            // been destroyed, including repeated candidate-plan preparation.
            previous=std::move(state.RetiringCommandStorage);state.RetiringCommands.swap(commands);
            state.RetiringCommandStorage=std::move(charge);
        }catch(...){return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure("world.retiring_command_preparation_failed","Could not prepare exact retiring Command credential evidence.");}
    }
    CandidateControlView view(state);
    auto bindingAuthority = view.PrepareBindingAuthority(budget);
    if (!bindingAuthority) return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(bindingAuthority.GetError());
    ActivateCandidateTopology(state, false, true);
    if(state.RefreshedSource){const auto& source=*state.RefreshedSource;_worlds.Get(source.World)->Locals.at(source.Type).SystemHost=source.After;}
    for (const auto& source : state.ReboundSources)
        _worlds.Get(source.World)->Locals.at(source.Type).SystemHost = source.After;
    const bool destroysWorld =
        state.Change == WorldChangeCandidate::State::Kind::DestroyWorld;
    const bool changesValidation =
        state.Change == WorldChangeCandidate::State::Kind::ValidationMode;
    const bool changesWorldBinding =
        state.Change == WorldChangeCandidate::State::Kind::Install ||
        state.Change == WorldChangeCandidate::State::Kind::UninstallWorld || state.Change==WorldChangeCandidate::State::Kind::SourceRefresh;
    for (const auto& baseline : state.WorldBaselines) {
        auto* world = _worlds.Get(baseline.Handle);
        if (world == nullptr) {
            std::terminate();
        }
        if (!destroysWorld) {
            world->CodeRevision = CheckedRevisionAdd(baseline.CodeRevision, changesValidation || state.RefreshedSource ? 0 : 1);
            if (changesWorldBinding || changesValidation) {
                world->BindingRevision = NextRevision(baseline.BindingRevision);
            }
            if (changesValidation) {
                world->Validation = state.CandidateValidation;
            }
        }
    }
    const auto module = state.CandidateOwner.Module;
    if (state.Change == WorldChangeCandidate::State::Kind::Replacement) {
        for (const auto& baseline : state.WorldBaselines) {
            auto* world = _worlds.Get(baseline.Handle);
            const auto binding = world->InstalledModules.find(module);
            if (binding == world->InstalledModules.end() ||
                binding->second != state.PreviousOwner) {
                std::terminate();
            }
            binding->second = state.CandidateOwner;
        }
        if (state.AffectsStatic) {
            const auto binding = _staticModuleBindings.find(module);
            if (binding == _staticModuleBindings.end() ||
                binding->second != state.PreviousOwner) {
                std::terminate();
            }
            binding->second = state.CandidateOwner;
        }
        state.GenerationBindingsChangedForPlan = true;
    } else if (state.Change == WorldChangeCandidate::State::Kind::Install) {
        for (auto& staged : state.StagedWorlds) {
            auto* world = _worlds.Get(staged.Handle);
            world->InstalledModules.insert(staged.Bindings.extract(module));
        }
        state.WorldBindingMovedForPlan = true;
        if (state.AffectsStatic) {
            _staticModuleBindings.insert(state.StagedBindings.extract(module));
            state.StaticBindingRemovedForPlan = true;
        }
    } else if (state.Change == WorldChangeCandidate::State::Kind::UninstallWorld) {
        auto* world = _worlds.Get(state.StagedWorlds.front().Handle);
        state.StagedBindings.insert(world->InstalledModules.extract(module));
        state.WorldBindingMovedForPlan = true;
    } else if (state.Change ==
               WorldChangeCandidate::State::Kind::UninstallStatic) {
        state.StagedBindings.insert(
            _staticModuleBindings.extract(module));
        state.StaticBindingRemovedForPlan = true;
    }
    const auto restore = [this](WorldChangeCandidate::State* value) noexcept {
        if(value->RefreshedSource){const auto& source=*value->RefreshedSource;_worlds.Get(source.World)->Locals.at(source.Type).SystemHost=source.Before;}
        for (const auto& source : value->ReboundSources)
            _worlds.Get(source.World)->Locals.at(source.Type).SystemHost = source.Before;
        for (const auto& baseline : value->WorldBaselines) {
            auto* world = _worlds.Get(baseline.Handle);
            if (world == nullptr) {
                std::terminate();
            }
            world->CodeRevision = baseline.CodeRevision;
            world->BindingRevision = baseline.BindingRevision;
            world->Validation = baseline.Validation;
        }
        const auto module = value->CandidateOwner.Module;
        if (value->GenerationBindingsChangedForPlan) {
            for (const auto& baseline : value->WorldBaselines) {
                auto* world = _worlds.Get(baseline.Handle);
                const auto binding = world->InstalledModules.find(module);
                if (binding == world->InstalledModules.end() ||
                    binding->second != value->CandidateOwner) {
                    std::terminate();
                }
                binding->second = value->PreviousOwner;
            }
            if (value->AffectsStatic) {
                const auto binding = _staticModuleBindings.find(module);
                if (binding == _staticModuleBindings.end() ||
                    binding->second != value->CandidateOwner) {
                    std::terminate();
                }
                binding->second = value->PreviousOwner;
            }
        }
        if (value->WorldBindingMovedForPlan) {
            if (value->Change ==
                WorldChangeCandidate::State::Kind::Install) {
                for (auto& staged : value->StagedWorlds) {
                    auto* world = _worlds.Get(staged.Handle);
                    staged.Bindings.insert(world->InstalledModules.extract(module));
                }
            } else {
                auto* world = _worlds.Get(value->StagedWorlds.front().Handle);
                world->InstalledModules.insert(
                    value->StagedBindings.extract(module));
            }
        }
        if (value->StaticBindingRemovedForPlan &&
            value->Change ==
                WorldChangeCandidate::State::Kind::Install) {
            value->StagedBindings.insert(
                _staticModuleBindings.extract(module));
        } else if (value->StaticBindingRemovedForPlan &&
                   value->Change ==
                       WorldChangeCandidate::State::Kind::UninstallStatic) {
            _staticModuleBindings.insert(
                value->StagedBindings.extract(module));
        }
        value->StaticBindingRemovedForPlan = false;
        value->WorldBindingMovedForPlan = false;
        value->GenerationBindingsChangedForPlan = false;
        RestoreResidentTopology(*value, false);
    };
    std::unique_ptr<WorldChangeCandidate::State, decltype(restore)> guard(
        &state, restore);
    try {
        auto plan = BuildRuntimePlanSnapshotImpl(1, budget, CachePublication::PreserveResident, &view);
        if (plan) {
            std::size_t count = 0;
            constexpr auto maximum = std::min<std::uintmax_t>(
                std::numeric_limits<std::ptrdiff_t>::max(),
                std::min<std::uintmax_t>(std::numeric_limits<std::size_t>::max(),
                    std::numeric_limits<std::uint64_t>::max()) / sizeof(const HostCommandAccessGrantSet*));
            for (const auto& unit : plan.Value()->Units()) {
                const auto size = unit->Commands().HostAccessGrants().size();
                if (size > maximum - count) throw std::length_error("candidate Access index overflow");
                count += size;
            }
            BudgetReservation reservation;
            auto* ledger = _accessBudget ? _accessBudget : budget;
            if (count && ledger) {
                auto reserved = ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
                    BudgetValueKind::Estimated, count * sizeof(const HostCommandAccessGrantSet*),
                    ledger->Config().GraphEstimateVersion,
                    {MakeTypeId("tye.world.candidate.access"), _accessHostIdentity, plan.Value()->Generation()}});
                if (!reserved) return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(reserved.GetError());
                reservation = std::move(reserved).Value();
                auto committed = reservation.Commit();
                if (!committed) return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(committed.GetError());
            }
            auto sets = count ? std::make_unique<const HostCommandAccessGrantSet*[]>(count) : nullptr;
            std::size_t index = 0;
            for (const auto& unit : plan.Value()->Units())
                for (const auto& set : unit->Commands().HostAccessGrants()) sets[index++] = set.get();
            if (count) std::sort(sets.get(), sets.get() + count, std::less<const HostCommandAccessGrantSet*>{});
            state.AccessIndexBudget = std::move(reservation);
            state.AccessSets = std::move(sets);
            state.AccessSetCount = count;
            state.AccessPlan = plan.Value().get();
            state.CandidatePlanBuilt = true;
        }
        return plan;
    } catch (const std::exception& exception) {
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
            "world.candidate_plan_allocation_failed", exception.what());
    } catch (...) {
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
            "world.candidate_plan_build_failed",
            "WorldManager could not construct the candidate runtime plan.");
    }
}

Result<void> WorldManager::ValidateScopedGenerationIsolation(
    WorldHandle world,
    ModuleHandle module,
    const RuntimePlanSnapshot& candidatePlan) const {
    if (!world.IsValid() || !module.IsValid()) {
        return Result<void>::Failure(
            "world.scoped_reload_identity_invalid",
            "Scoped generation isolation requires a valid World and Module identity.");
    }
    const auto targetId = PlanUnitOf(world);
    return ValidateScopedGenerationIsolationUnits(
        targetId, module, candidatePlan.Units());
}

Result<void> WorldManager::ValidateActiveScopedGenerationIsolation(
    WorldHandle world,
    ModuleHandle module,
    std::span<const std::shared_ptr<const RuntimePlanUnit>> activeUnits) const {
    if (!world.IsValid() || !module.IsValid()) {
        return Result<void>::Failure(
            "world.scoped_reload_identity_invalid",
            "Scoped generation isolation requires a valid World and Module identity.");
    }
    return ValidateScopedGenerationIsolationUnits(
        PlanUnitOf(world), module, activeUnits);
}
} // namespace tye
