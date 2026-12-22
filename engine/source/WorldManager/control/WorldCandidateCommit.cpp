#include "WorldManagerPrivate.hpp"

namespace tye {
Result<void> WorldManager::Commit(
    WorldChangeCandidate& candidate,
    WorldCommitReport* report) noexcept {
    if (report != nullptr) *report = {};
    if (!candidate.IsValid() || candidate._state->Manager != this ||
        !candidate._state->Preflighted ||
        !candidate._state->CandidatePlanBuilt) {
        return Result<void>::Failure(
            "world.replacement_candidate_not_committable",
            "Only a preflighted candidate with a compiled plan can Commit.");
    }
    auto& state = *candidate._state;
    const auto retainMetadata = [&](auto& entries) noexcept {
        for (auto& [key, entry] : entries) {
            static_cast<void>(key);
            entry.GenerationMetadata = state.GenerationMetadata;
        }
    };
    retainMetadata(state.StagedStatics);
    retainMetadata(state.StagedStaticSystems);
    retainMetadata(state.StagedLauncherInstances);
    for (auto& world : state.StagedWorlds) {
        retainMetadata(world.Controls);
        retainMetadata(world.Systems);
    }
    if (state.ObjectQuiesce.IsValid()) {
        auto quiesced = CommitInstanceQuiescence(state.ObjectQuiesce);
        if (!quiesced) {
            return Result<void>::Failure(quiesced.GetError());
        }
        if (report != nullptr) {
            report->Quiesce = quiesced.Value();
        }
    }
    if (state.Change == WorldChangeCandidate::State::Kind::DestroyWorld) {
        if (!state.TopologyActivated) {
            ActivateCandidateTopology(state, false);
        }
        auto* world = _worlds.Get(state.DestroyedWorld);
        if (world == nullptr || world->State != WorldState::Destroying) {
            std::terminate();
        }
        const auto beginPortRetirement = [](auto& entries) noexcept {
            for (auto& [type, entry] : entries) {
                static_cast<void>(type);
                if (entry.HostPorts != nullptr) {
                    std::static_pointer_cast<HostPortObjectBridge>(
                        entry.HostPorts)->BeginRetire();
                }
            }
        };
        beginPortRetirement(world->Locals);
        beginPortRetirement(world->Systems);
        for (const auto identity : state.ExcludedLauncherBindings) {
            auto retired = _launcherState->Bindings.extract(identity);
            if (retired.empty()) std::terminate();
            retired.mapped().View.State = abi::LauncherBindingState::Retired;
            retired.mapped().Context.Binding = retired.mapped().View;
            state.RetiredLauncherBindings.push_back(std::move(retired));
        }
        for (const auto& key : state.ExcludedLauncherInstances) {
            auto retired = _launcherState->Instances.extract(key);
            if (retired.empty()) std::terminate();
            RetireAccessSession(retired.mapped().AbiHostServices);
            if (retired.mapped().HostPorts != nullptr) {
                retired.mapped().HostPorts->BeginRetire();
            }
            state.RetiredLauncherInstances.push_back(std::move(retired));
        }
        auto retiredWorld = _worlds.Extract(state.DestroyedWorld);
        if (!retiredWorld.has_value()) std::terminate();
        state.RetiredWorld.emplace(std::move(*retiredWorld));
        if (state.ObjectQuiesce.IsValid()) state.ObjectQuiesce._state->RetirementPublished = true;
        _projectedHostPorts.clear();
        _excludedHostPortBridges = nullptr;
        _hostPortProjectionActive = false;
        _launcherState->ProjectedInstances = nullptr;
        _launcherState->ProjectedBindings = nullptr;
        _launcherState->ExcludedInstances = nullptr;
        _launcherState->ExcludedBindings = nullptr;
        _launcherState->ProjectionActive = false;
        _projectedDestroyedWorld = {};
        state.Committed = true;
        return Result<void>::Success();
    }
    if (state.Change == WorldChangeCandidate::State::Kind::ActivateWorld) {
        auto* world = _worlds.Get(state.ActivatedWorld);
        if (world == nullptr || !world->ActivationStaged ||
            world->State != WorldState::Paused) std::terminate();
        world->CodeRevision = NextRevision(state.WorldBaselines.front().CodeRevision);
        world->ActivationStaged = false;
        world->State = WorldState::Running;
        RestoreResidentTopology(state, false);
        state.Committed = true;
        return Result<void>::Success();
    }
    if(state.RefreshedSource){const auto& source=*state.RefreshedSource;auto* world=_worlds.Get(source.World);if(!world)std::terminate();
        auto found=world->Locals.find(source.Type);if(found==world->Locals.end() || found->second.Owner!=source.Owner || found->second.SystemHost!=source.Before)std::terminate();
        if(!state.TopologyActivated)ActivateCandidateTopology(state,false);found->second.SystemHost=source.After;world->BindingRevision=NextRevision(state.WorldBaselines.front().BindingRevision);
        state.Committed=true;return Result<void>::Success();}
    const auto owner = state.PreviousOwner;
    const auto module = owner.Module;
    if (!state.TopologyActivated) {
        ActivateCandidateTopology(state, false);
    }
    for (const auto& source : state.ReboundSources) {
        auto& entry = _worlds.Get(source.World)->Locals.at(source.Type);
        if (entry.Owner != source.Owner || entry.SystemHost != source.Before)
            std::terminate();
        entry.SystemHost = source.After;
    }
    const bool changesWorldBinding =
        state.Change == WorldChangeCandidate::State::Kind::Install ||
        state.Change == WorldChangeCandidate::State::Kind::UninstallWorld;
    const bool changesValidation =
        state.Change == WorldChangeCandidate::State::Kind::ValidationMode;
    for (const auto& baseline : state.WorldBaselines) {
        auto* world = _worlds.Get(baseline.Handle);
        if (world == nullptr) {
            std::terminate();
        }
        world->CodeRevision = CheckedRevisionAdd(baseline.CodeRevision, changesValidation ? 0 : 1);
        if (changesWorldBinding || changesValidation) {
            world->BindingRevision = NextRevision(baseline.BindingRevision);
        }
        if (changesValidation) {
            world->Validation = state.CandidateValidation;
            if (world->PendingValidationEventCount !=
                std::numeric_limits<std::uint64_t>::max()) {
                ++world->PendingValidationEventCount;
            }
        }
    }
    auto& retiredControls = state.RetiredControls;
    auto& retiredSystems = state.RetiredSystems;
    if (state.AffectsStatic &&
        state.Change != WorldChangeCandidate::State::Kind::Install) {
        for (auto iterator = _staticSystems.begin();
             iterator != _staticSystems.end();) {
            if (iterator->second.Owner == owner) {
                RetireSystemEntryAtCommit(iterator->second);
                retiredSystems.push_back(std::move(iterator->second.Value));
                iterator = _staticSystems.erase(iterator);
            } else {
                ++iterator;
            }
        }
        for (auto iterator = _statics.begin(); iterator != _statics.end();) {
            if (iterator->second.Owner == owner) {
                RetireControlEntryAtCommit(iterator->second);
                retiredControls.push_back(std::move(iterator->second.Value));
                iterator = _statics.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }
    const auto publishNodes = [](auto& target, auto& source) noexcept {
        for (auto& [key, entry] : source) {
            static_cast<void>(key);
            if constexpr (requires { entry.AbiHostServices; }) PublishAccessSession(entry.AbiHostServices);
        }
        target.merge(source);
        if (!source.empty()) {
            std::terminate();
        }
    };
    const auto publishBindingLifetime = [&](
                                            ModuleCodeLifetimeMap& active,
                                            ModuleCodeLifetimeMap& staged,
                                            bool retireActive) noexcept {
        if (retireActive) {
            auto retired = active.extract(module);
            if (!retired.empty()) {
                state.RetiredBindingLifetimes.push_back(std::move(retired));
            }
        }
        auto replacement = staged.extract(module);
        if (!replacement.empty()) {
            const auto inserted = active.insert(std::move(replacement));
            if (!inserted.inserted) std::terminate();
        }
    };
    if (state.AffectsStatic) {
        publishNodes(_statics, state.StagedStatics);
        publishNodes(_staticSystems, state.StagedStaticSystems);
    }

    for (auto& staged : state.StagedWorlds) {
        auto* world = _worlds.Get(staged.Handle);
        for (auto iterator = world->Systems.begin();
             iterator != world->Systems.end();) {
            if (iterator->second.Owner == owner) {
                RetireSystemEntryAtCommit(iterator->second);
                retiredSystems.push_back(std::move(iterator->second.Value));
                iterator = world->Systems.erase(iterator);
            } else {
                ++iterator;
            }
        }
        for (auto iterator = world->Locals.begin();
             iterator != world->Locals.end();) {
            if (iterator->second.Owner == owner) {
                RetireControlEntryAtCommit(iterator->second);
                retiredControls.push_back(std::move(iterator->second.Value));
                iterator = world->Locals.erase(iterator);
            } else {
                ++iterator;
            }
        }
        publishNodes(world->Locals, staged.Controls);
        publishNodes(world->Systems, staged.Systems);
        if (state.Change ==
            WorldChangeCandidate::State::Kind::Install) {
            world->InstalledModules.insert(
                staged.Bindings.extract(module));
            publishBindingLifetime(
                world->InstalledModuleLifetimes,
                staged.BindingLifetimes,
                false);
        } else if (state.Change ==
                   WorldChangeCandidate::State::Kind::UninstallWorld) {
            world->InstalledModules.erase(module);
            publishBindingLifetime(
                world->InstalledModuleLifetimes,
                staged.BindingLifetimes,
                true);
        } else if (state.Change ==
                   WorldChangeCandidate::State::Kind::Replacement) {
            const auto binding = world->InstalledModules.find(module);
            if (binding == world->InstalledModules.end() ||
                binding->second != owner) {
                std::terminate();
            }
            binding->second = state.CandidateOwner;
            publishBindingLifetime(
                world->InstalledModuleLifetimes,
                staged.BindingLifetimes,
                true);
        }
    }
    if (state.AffectsStatic && state.Change == WorldChangeCandidate::State::Kind::Install) {
        _staticModuleBindings.insert(
            state.StagedBindings.extract(module));
        publishBindingLifetime(
            _staticModuleLifetimes,
            state.StagedStaticBindingLifetimes,
            false);
    } else if (state.Change ==
               WorldChangeCandidate::State::Kind::UninstallStatic) {
        _staticModuleBindings.erase(module);
        publishBindingLifetime(
            _staticModuleLifetimes,
            state.StagedStaticBindingLifetimes,
            true);
    } else if (state.Change == WorldChangeCandidate::State::Kind::Replacement &&
               state.AffectsStatic) {
        const auto binding = _staticModuleBindings.find(module);
        if (binding == _staticModuleBindings.end() ||
            binding->second != owner) {
            std::terminate();
        }
        binding->second = state.CandidateOwner;
        publishBindingLifetime(
            _staticModuleLifetimes,
            state.StagedStaticBindingLifetimes,
            true);
    }
    for (const auto identity : state.ExcludedLauncherBindings) {
        auto retired = _launcherState->Bindings.extract(identity);
        if (retired.empty()) std::terminate();
        retired.mapped().View.State = abi::LauncherBindingState::Retired;
        retired.mapped().Context.Binding = retired.mapped().View;
        state.RetiredLauncherBindings.push_back(std::move(retired));
    }
    for (const auto& key : state.ExcludedLauncherInstances) {
        auto retired = _launcherState->Instances.extract(key);
        if (retired.empty()) std::terminate();
        RetireAccessSession(retired.mapped().AbiHostServices);
        state.RetiredLauncherInstances.push_back(std::move(retired));
    }
    for (auto& [identity, binding] : state.StagedLauncherBindings) {
        static_cast<void>(identity);
        binding.View.State = abi::LauncherBindingState::Active;
        binding.Context.Binding = binding.View;
    }
    publishNodes(
        _launcherState->Instances, state.StagedLauncherInstances);
    publishNodes(
        _launcherState->Bindings, state.StagedLauncherBindings);
    for (const auto& value : state.ProjectedHostPorts) {
        if (value != nullptr) {
            if (!std::static_pointer_cast<HostPortObjectBridge>(value)
                     ->Activate()) {
                std::terminate();
            }
        }
    }
    state.ProjectedHostPorts.clear();
    _projectedHostPorts.clear();
    _excludedHostPortBridges = nullptr;
    _hostPortProjectionActive = false;
    _launcherState->ProjectedInstances = nullptr;
    _launcherState->ProjectedBindings = nullptr;
    _launcherState->ExcludedInstances = nullptr;
    _launcherState->ExcludedBindings = nullptr;
    _launcherState->ProjectionActive = false;
    _projectedDestroyedWorld = {};
    if (state.ObjectQuiesce.IsValid()) state.ObjectQuiesce._state->RetirementPublished = true;
    state.Committed = true;
    return Result<void>::Success();
}

bool WorldManager::Retire(WorldChangeCandidate& candidate) noexcept {
    if (candidate._state == nullptr || candidate._state->Manager != this ||
        !candidate._state->Committed) {
        return false;
    }
    auto& state = *candidate._state;
    // Qualification ended at publication. Drop only the non-owning preparation
    // index on the control pump, even if old Object retirement remains blocked.
    state.ClearAccessProjection();
    if (state.ObjectQuiesce.IsValid() &&
        state.ObjectQuiesce.Phase() == WorldQuiescePhase::ResidentRetiring) {
        auto retried = CommitInstanceQuiescence(state.ObjectQuiesce);
        if (!retried || retried.Value().HasBlockers()) return false;
    }
    if (state.ObjectQuiesce._state)
        state.ObjectQuiesce._state->ReleaseRetiringCommandCells();
    // Publication transferred these hosts to the active object records. The
    // completed transaction may remain queryable, but must not retain its
    // preparation pins across a later replacement of those objects. Release
    // them on the control retirement pump, never inside publication.
    state.PreparedHosts.clear();
    state.RefreshedSource.reset();
    state.ReboundSources.clear();
    // These are preparation-only dependencies. Active objects retain their own
    // leases, and dispatched frames retain their own tickets/dependency copies.
    state.LastLocationPreparation.reset();
    state.LocationInputs.reset();
    state.GenerationMetadata.reset();
    if (state.Change == WorldChangeCandidate::State::Kind::DestroyWorld) {
        RetireWorldControlBindings(state.DestroyedWorld);
        for (auto& retired : state.RetiredLauncherInstances) {
            if (retired.mapped().Host != nullptr) {
                retired.mapped().Host->Disconnect();
            }
        }
        if (state.RetiredWorld.has_value()) {
            auto& world = *state.RetiredWorld;
            for (auto& [type, system] : world.Systems) {
                static_cast<void>(type);
                RetireSystemEntryAtCommit(system);
            }
            for (auto& [type, control] : world.Locals) {
                static_cast<void>(type);
                RetireControlEntryAtCommit(control);
            }
            world.Systems.clear();
            world.Locals.clear();
            world.InstalledModuleLifetimes.clear();
            world.InstalledModules.clear();
            world.RootSystemHost.reset();
        }
        state.RetiredLauncherBindings.clear();
        state.RetiredLauncherInstances.clear();
        state.RetiredWorld.reset();
        _events.EmitKernel([&] {
            return Event::CreateFixed(
                Severity::Info,
                DiagnosticPhase::Destroy,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.world.manager"), {}, state.DestroyedWorld),
                "world.destroyed",
                "World retired after its execution publication drained.",
                std::array{HostVerifiedDiagnosticSubject(
                    abi::MakeWorldSubject(state.DestroyedWorld))});
        });
        _planUnitCache.clear();
        RetireInstanceQuiescence(state.ObjectQuiesce);
        PumpLocationObjectRetirement();
        return true;
    }
    const bool retiresResidentObjects =
        state.Change == WorldChangeCandidate::State::Kind::Replacement ||
        state.Change == WorldChangeCandidate::State::Kind::UninstallWorld ||
        state.Change == WorldChangeCandidate::State::Kind::UninstallStatic;
    state.RetiredControls.clear();
    state.RetiredSystems.clear();
    state.RetiredLauncherBindings.clear();
    state.RetiredLauncherInstances.clear();
    state.RetiredBindingLifetimes.clear();
    // Replacing/removing objects must release cached commands before their
    // generation can unload. Installation, activation and validation changes
    // retire no resident objects: retain unrelated source units and let their
    // existing version/publication checks invalidate only changed inputs.
    if (retiresResidentObjects) _planUnitCache.clear();
    RetireInstanceQuiescence(state.ObjectQuiesce);
    PumpLocationObjectRetirement();
    return true;
}

void WorldManager::Cancel(WorldChangeCandidate& candidate) noexcept {
    if (candidate._state == nullptr || candidate._state->Manager != this ||
        candidate._state->Committed) {
        return;
    }
    auto& state = *candidate._state;
    CancelCandidateState(state);
    candidate.ResetState();
    PruneGenerationPlanMetadata();
    PruneCAbiObjectLifetimeCells();
}

void WorldManager::CancelCandidateState(WorldChangeCandidate::State& state) noexcept {
    if (state.TopologyActivated && !state.Committed) {
        if (_schedulerTopology.Cancel != nullptr) {
            _schedulerTopology.Cancel(_schedulerTopology.Context);
        }
        RestoreResidentTopology(state, true);
    }
    if (state.Change == WorldChangeCandidate::State::Kind::DestroyWorld &&
        !state.Committed) {
        auto* world = _worlds.Get(state.DestroyedWorld);
        if (world != nullptr && world->State == WorldState::Destroying) {
            world->State = WorldState::Paused;
        }
    }
    if (state.ObjectQuiesce.IsValid() &&
        state.ObjectQuiesce.Phase() == WorldQuiescePhase::Prepared) {
        static_cast<void>(AbortInstanceQuiescence(state.ObjectQuiesce));
    }
    for (auto& prepared : state.PreparedHosts) {
        if (prepared.Host != nullptr) {
            prepared.Host->CancelPreparedConnect(prepared.Token);
        }
    }
    state.PreparedHosts.clear();
    for (auto& staged : state.StagedWorlds) {
        RetireAccessEntries(staged.Systems);
        RetireAccessEntries(staged.Controls);
        staged.Systems.clear();
        staged.Controls.clear();
        staged.BindingLifetimes.clear();
    }
    RetireAccessEntries(state.StagedStaticSystems);
    RetireAccessEntries(state.StagedStatics);
    state.StagedStaticSystems.clear();
    state.StagedStatics.clear();
    for (auto& [identity, binding] : state.StagedLauncherBindings) {
        static_cast<void>(identity);
        binding.View.State = abi::LauncherBindingState::Cancelled;
        binding.Context.Binding = binding.View;
    }
    state.StagedLauncherBindings.clear();
    RetireAccessEntries(state.StagedLauncherInstances);
    state.StagedLauncherInstances.clear();
    state.ProjectedHostPorts.clear();
    state.TopologyActivated = false;
    state.ObjectQuiesce = {};
    state.LastLocationPreparation.reset();
    state.LocationInputs.reset();
    state.GenerationMetadata.reset();
}

} // namespace tye
