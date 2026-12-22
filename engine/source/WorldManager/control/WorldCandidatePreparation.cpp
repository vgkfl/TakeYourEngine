#include "WorldManagerPrivate.hpp"

namespace tye {
world_test::CandidateStorageAccess::Observation
world_test::CandidateStorageAccess::Capture(const WorldChangeCandidate& candidate) noexcept {
    const auto* state = candidate._state.get();
    return {state, state && state->PreparationStorage ? state->PreparationStorage->Id() : 0};
}

world_test::CandidateStorageAccess::PreparationObservation
world_test::CandidateStorageAccess::CapturePreparation(const WorldChangeCandidate& candidate) noexcept {
    const auto* state = candidate._state.get();
    if (!state || !state->LocationInputs) return {};
    const auto& inputs = state->LocationInputs;
    return {inputs.get(), inputs->Budget.Id(), inputs};
}

WorldChangeCandidate::WorldChangeCandidate() noexcept = default;

void WorldChangeCandidate::ResetState() noexcept {
    // The estimate includes State itself. Its member reservation cannot be
    // the final owner: retain that same charge until delete frees the storage.
    const auto storage = _state ? _state->PreparationStorage : nullptr;
    _state.reset();
}

WorldChangeCandidate::~WorldChangeCandidate() {
    if (_state != nullptr && _state->Manager != nullptr &&
        !_state->Committed) {
        _state->Manager->Cancel(*this);
    }
    ResetState();
}

WorldChangeCandidate::WorldChangeCandidate(
    WorldChangeCandidate&&) noexcept = default;

WorldChangeCandidate& WorldChangeCandidate::operator=(
    WorldChangeCandidate&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    if (_state != nullptr && _state->Manager != nullptr &&
        !_state->Committed) {
        _state->Manager->Cancel(*this);
    }
    ResetState();
    _state = std::move(other._state);
    return *this;
}

bool WorldChangeCandidate::IsValid() const noexcept {
    return _state != nullptr && !_state->Committed &&
           _state->Manager != nullptr &&
           (_state->Change == State::Kind::ValidationMode ||
            _state->Change == State::Kind::DestroyWorld ||
            _state->Change == State::Kind::ActivateWorld ||
            (_state->PreviousOwner.IsValid() &&
             _state->CandidateOwner.IsValid()));
}

ModuleGenerationOwner WorldChangeCandidate::PreviousOwner() const noexcept {
    return _state == nullptr
               ? ModuleGenerationOwner{}
               : _state->PreviousOwner;
}

ModuleGenerationOwner WorldChangeCandidate::CandidateOwner() const noexcept {
    return _state == nullptr
               ? ModuleGenerationOwner{}
               : _state->CandidateOwner;
}

Result<WorldChangeCandidate> WorldManager::PrepareReplacement(
    ModuleGenerationOwner previousOwner,
    ModuleGenerationOwner candidateOwner,
    abi::ResourceHostApi resources,
    const ModuleDescriptorSnapshot& descriptor,
    const OwnedStateSnapshot& previousState,
    WorldQuiesceTransaction objectQuiesce,
    std::shared_ptr<const void> codeLifetime,
    std::span<const LocationQuiesceTarget> sources,
    std::uint64_t waitDeadlineNs) {
    if (!previousOwner.IsValid() || !candidateOwner.IsValid() ||
        previousOwner.Module != candidateOwner.Module ||
        candidateOwner.CodeGeneration <= previousOwner.CodeGeneration) {
        return Result<WorldChangeCandidate>::Failure(
            "world.replacement_owner_invalid",
            "A World replacement requires ordered generations of the same module.");
    }
    if (!MatchesQuiesceSnapshot(objectQuiesce, previousState) ||
        (objectQuiesce._state->Covers != WorldQuiesceTransaction::State::Coverage::OwnerAll &&
         objectQuiesce._state->Covers != WorldQuiesceTransaction::State::Coverage::OwnerWorld))
        return Result<WorldChangeCandidate>::Failure("module.invalid_world_state_snapshot",
            "Replacement requires the exact production transaction and its captured target inventory.");
    if (!MatchesQuiescenceTargets(*objectQuiesce._state))
        return Result<WorldChangeCandidate>::Failure("world.quiescence_targets_changed",
            "The original retirement target set changed before candidate construction.");
    auto generationMetadata =
        RegisterGenerationPlanMetadata(candidateOwner, &descriptor, codeLifetime);
    if (!generationMetadata) {
        return Result<WorldChangeCandidate>::Failure(generationMetadata.GetError());
    }
    auto state = std::make_unique<WorldChangeCandidate::State>(*this);
    state->PreviousOwner = previousOwner;
    state->CandidateOwner = candidateOwner;
    state->GenerationMetadata = generationMetadata.Value();
    state->PreparationDeadlineNs = waitDeadlineNs;
    state->ObjectQuiesce = std::move(objectQuiesce);
    auto staged = StageReplacement(
        *state,
        resources,
        descriptor,
        previousState,
        std::move(codeLifetime), {}, sources);
    if (!staged) {
        return Result<WorldChangeCandidate>::Failure(staged.GetError());
    }
    WorldChangeCandidate candidate;
    candidate._state = std::move(state);
    return Result<WorldChangeCandidate>::Success(std::move(candidate));
}

Result<WorldChangeCandidate> WorldManager::PrepareInstall(
    WorldHandle world,
    ModuleGenerationOwner owner,
    abi::ResourceHostApi resources,
    const ModuleDescriptorSnapshot& descriptor,
    std::shared_ptr<const void> codeLifetime,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration,
    std::span<const LocationQuiesceTarget> sources,
    std::uint64_t waitDeadlineNs) {
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->State == WorldState::Destroying ||
        !owner.IsValid() || !codeLifetime ||
        record->InstalledModules.contains(owner.Module)) {
        return Result<WorldChangeCandidate>::Failure(
            "world.install_candidate_invalid",
            "A World installation candidate requires an active target and a module that is not already installed.");
    }
    const auto ownsEntry = [&](const auto& entries) {
        return std::any_of(
            entries.begin(), entries.end(), [&](const auto& entry) {
                return entry.second.Owner.Module == owner.Module;
            });
    };
    if (ownsEntry(record->Locals) || ownsEntry(record->Systems)) {
        return Result<WorldChangeCandidate>::Failure(
            "world.install_candidate_inconsistent",
            "The target World already contains contexts owned by the module without a binding.");
    }
    auto generationMetadata = RegisterGenerationPlanMetadata(owner, &descriptor, codeLifetime);
    if (!generationMetadata) {
        return Result<WorldChangeCandidate>::Failure(generationMetadata.GetError());
    }

    auto state = std::make_unique<WorldChangeCandidate::State>(*this);
    state->Change = WorldChangeCandidate::State::Kind::Install;
    state->PreviousOwner = owner;
    state->CandidateOwner = owner;
    state->GenerationMetadata = generationMetadata.Value();
    state->PreparationDeadlineNs = waitDeadlineNs;
    OwnedStateSnapshot empty;
    empty.Owner = owner;
    empty.Worlds.push_back(OwnedStateSnapshot::WorldScope{world, {}, {}});
    auto staged = StageReplacement(
        *state,
        resources,
        descriptor,
        empty,
        std::move(codeLifetime), std::move(configuration), sources);
    if (!staged) return Result<WorldChangeCandidate>::Failure(staged.GetError());
    try {
        state->StagedWorlds.front().Bindings.emplace(owner.Module, owner);
    } catch (...) {
        return Result<WorldChangeCandidate>::Failure(
            "world.install_binding_allocation_failed",
            "Core could not stage the World module binding.");
    }
    WorldChangeCandidate candidate;
    candidate._state = std::move(state);
    return Result<WorldChangeCandidate>::Success(std::move(candidate));
}

Result<WorldChangeCandidate> WorldManager::PrepareStaticInstall(
    ModuleGenerationOwner owner,
    abi::ResourceHostApi resources,
    const ModuleDescriptorSnapshot& descriptor,
    std::shared_ptr<const void> codeLifetime,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration,
    std::span<const LocationQuiesceTarget> sources,
    std::uint64_t waitDeadlineNs) {
    if (!owner.IsValid() || !codeLifetime ||
        _staticModuleBindings.contains(owner.Module)) {
        return Result<WorldChangeCandidate>::Failure(
            "world.static_install_candidate_invalid",
            "A Static installation candidate requires a module that is not already installed.");
    }
    const auto ownsEntry = [&](const auto& entries) {
        return std::any_of(
            entries.begin(), entries.end(), [&](const auto& entry) {
                return entry.second.Owner.Module == owner.Module;
            });
    };
    if (ownsEntry(_statics) || ownsEntry(_staticSystems)) {
        return Result<WorldChangeCandidate>::Failure(
            "world.static_install_candidate_inconsistent",
            "The Static scope already contains contexts owned by the module without a binding.");
    }
    auto generationMetadata = RegisterGenerationPlanMetadata(owner, &descriptor, codeLifetime);
    if (!generationMetadata) {
        return Result<WorldChangeCandidate>::Failure(generationMetadata.GetError());
    }

    auto state = std::make_unique<WorldChangeCandidate::State>(*this);
    state->Change = WorldChangeCandidate::State::Kind::Install;
    state->PreviousOwner = owner;
    state->CandidateOwner = owner;
    state->GenerationMetadata = generationMetadata.Value();
    state->PreparationDeadlineNs = waitDeadlineNs;
    OwnedStateSnapshot empty;
    empty.Owner = owner;
    empty.HadStaticScope = true;
    auto staged = StageReplacement(
        *state,
        resources,
        descriptor,
        empty,
        std::move(codeLifetime), std::move(configuration), sources);
    if (!staged) {
        return Result<WorldChangeCandidate>::Failure(staged.GetError());
    }
    try {
        state->StagedBindings.emplace(owner.Module, owner);
    } catch (...) {
        return Result<WorldChangeCandidate>::Failure(
            "world.static_install_binding_allocation_failed",
            "Core could not stage the Static module binding.");
    }
    WorldChangeCandidate candidate;
    candidate._state = std::move(state);
    return Result<WorldChangeCandidate>::Success(std::move(candidate));
}

Result<WorldChangeCandidate> WorldManager::PrepareUninstall(
    WorldHandle world,
    ModuleGenerationOwner owner, std::uint64_t waitDeadlineNs) {
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->State == WorldState::Destroying ||
        !owner.IsValid() ||
        !HasModuleBinding(world, owner)) {
        return Result<WorldChangeCandidate>::Failure(
            "world.uninstall_candidate_invalid",
            "A World uninstall candidate requires an active installation.");
    }

    auto state = std::make_unique<WorldChangeCandidate::State>(*this);
    state->Change = WorldChangeCandidate::State::Kind::UninstallWorld;
    state->PreviousOwner = owner;
    state->CandidateOwner = owner;
    const auto controlCount = static_cast<std::size_t>(std::count_if(
        record->Locals.begin(), record->Locals.end(), [&](const auto& entry) {
            return entry.second.Owner == owner;
        }));
    const auto systemCount = static_cast<std::size_t>(std::count_if(
        record->Systems.begin(), record->Systems.end(), [&](const auto& entry) {
            return entry.second.Owner == owner;
        }));
    const auto launcherBindingCount = static_cast<std::size_t>(std::count_if(
        _launcherState->Bindings.begin(),
        _launcherState->Bindings.end(),
        [&](const auto& entry) {
            return entry.second.View.Owner == owner &&
                   entry.second.View.World == world;
        }));
    bool ownerRemainsInstalled = HasStaticModuleBinding(owner);
    _worlds.ForEach([&](WorldHandle handle, const World& candidate) {
        const auto installed = candidate.InstalledModules.find(owner.Module);
        if (handle != world && installed != candidate.InstalledModules.end() &&
            installed->second == owner) {
            ownerRemainsInstalled = true;
        }
    });
    const auto launcherInstanceCount = static_cast<std::size_t>(std::count_if(
        _launcherState->Instances.begin(),
        _launcherState->Instances.end(),
        [&](const auto& entry) {
            return entry.first.Owner == owner &&
                   !RetainLauncherInstanceAfterScopeRemoval(
                       entry.first,
                       entry.second,
                       _launcherState->Bindings,
                       ownerRemainsInstalled,
                       world);
        }));
    try {
        state->WorldBaselines.push_back(
            WorldChangeCandidate::State::WorldBaseline{
                world,
                record->RootSystemHost == nullptr
                    ? 0
                    : record->RootSystemHost->Revision(),
                record->BindingRevision,
                record->CodeRevision,
                record->Validation,
            });
        state->StagedWorlds.push_back(
            WorldChangeCandidate::State::StagedWorld{world, {}, {}, {}});
        state->RetiredBindingLifetimes.reserve(1);
        state->ResidentHosts.reserve(
            controlCount + systemCount + launcherInstanceCount);
        state->RetiredControls.reserve(controlCount);
        state->RetiredSystems.reserve(systemCount);
        state->ExcludedLauncherBindings.reserve(launcherBindingCount);
        state->RetiredLauncherBindings.reserve(launcherBindingCount);
        state->ExcludedLauncherInstances.reserve(launcherInstanceCount);
        state->RetiredLauncherInstances.reserve(launcherInstanceCount);
        state->ExcludedHostPorts.reserve(controlCount + systemCount);
    } catch (...) {
        return Result<WorldChangeCandidate>::Failure(
            "world.uninstall_candidate_allocation_failed",
            "Core could not reserve the World uninstall transaction.");
    }
    state->OwnedLocalControlCount = controlCount;
    state->OwnedLocalSystemCount = systemCount;
    for (const auto& [type, entry] : record->Locals) {
        static_cast<void>(type);
        if (entry.Owner == owner && entry.HostPorts) {
            state->ExcludedHostPorts.push_back(entry.HostPorts.get());
        }
    }
    for (const auto& [type, entry] : record->Systems) {
        static_cast<void>(type);
        if (entry.Owner == owner && entry.HostPorts) {
            state->ExcludedHostPorts.push_back(entry.HostPorts.get());
        }
    }
    for (const auto& [identity, binding] : _launcherState->Bindings) {
        if (binding.View.Owner == owner && binding.View.World == world) {
            state->ExcludedLauncherBindings.push_back(identity);
        }
    }
    auto objectQuiesce = PrepareInstanceQuiescence(
        world, owner, abi::ObjectQuiesceReason::Uninstall, waitDeadlineNs);
    if (!objectQuiesce) {
        return Result<WorldChangeCandidate>::Failure(objectQuiesce.GetError());
    }
    state->ObjectQuiesce = std::move(objectQuiesce).Value();
    for (auto& [type, entry] : record->Locals) {
        static_cast<void>(type);
        if (entry.Owner != owner) continue;
        if (auto* host = EntrySystemHost(entry); host != nullptr) {
            const auto connection = host == nullptr
                ? SystemHostConnectionSnapshot{}
                : host->ConnectionSnapshot();
            if (connection.Parent == nullptr) {
                return Result<WorldChangeCandidate>::Failure(
                    "world.uninstall_control_host_invalid",
                    "An installed Control returned an invalid SystemHost.");
            }
            state->ResidentHosts.push_back(
                WorldChangeCandidate::State::ResidentHostConnection{
                    host, connection.Parent, connection.Boundary});
        }
    }
    for (auto& [type, entry] : record->Systems) {
        static_cast<void>(type);
        if (entry.Owner != owner) continue;
        auto* host = EntrySystemHost(entry);
        if (host != nullptr) {
            const auto connection = host->ConnectionSnapshot();
            if (connection.Parent == nullptr) {
                return Result<WorldChangeCandidate>::Failure(
                    "world.uninstall_system_host_invalid",
                    "An installed SystemHost lost its parent.");
            }
            state->ResidentHosts.push_back(
                WorldChangeCandidate::State::ResidentHostConnection{
                    host, connection.Parent, connection.Boundary});
        }
    }
    for (auto& [key, launcher] : _launcherState->Instances) {
        if (key.Owner != owner ||
            RetainLauncherInstanceAfterScopeRemoval(
                key,
                launcher,
                _launcherState->Bindings,
                ownerRemainsInstalled,
                world)) {
            continue;
        }
        if (launcher.Host == nullptr) {
            return Result<WorldChangeCandidate>::Failure(
                "launcher.system_host_missing",
                "An installed Launcher lost its SystemHost before World uninstall.");
        }
        const auto connection = launcher.Host->ConnectionSnapshot();
        if (connection.Parent == nullptr) {
            return Result<WorldChangeCandidate>::Failure(
                "launcher.resident_topology_missing",
                "An installed Launcher lost its topology before World uninstall.");
        }
        state->ExcludedLauncherInstances.push_back(key);
        state->ResidentHosts.push_back(
            WorldChangeCandidate::State::ResidentHostConnection{
                launcher.Host, connection.Parent, connection.Boundary});
    }
    WorldChangeCandidate candidate;
    candidate._state = std::move(state);
    return Result<WorldChangeCandidate>::Success(std::move(candidate));
}

Result<WorldChangeCandidate> WorldManager::PrepareStaticUninstall(
    ModuleGenerationOwner owner, std::uint64_t waitDeadlineNs) {
    if (!owner.IsValid() || !HasStaticModuleBinding(owner)) {
        return Result<WorldChangeCandidate>::Failure(
            "world.static_uninstall_candidate_invalid",
            "A Static uninstall candidate requires an active installation.");
    }

    auto state = std::make_unique<WorldChangeCandidate::State>(*this);
    state->Change = WorldChangeCandidate::State::Kind::UninstallStatic;
    state->AffectsStatic = true;
    state->PreviousOwner = owner;
    state->CandidateOwner = owner;
    const auto controlCount = static_cast<std::size_t>(std::count_if(
        _statics.begin(), _statics.end(), [&](const auto& entry) {
            return entry.second.Owner == owner;
        }));
    const auto systemCount = static_cast<std::size_t>(std::count_if(
        _staticSystems.begin(), _staticSystems.end(), [&](const auto& entry) {
            return entry.second.Owner == owner;
        }));
    bool ownerRemainsInstalled = false;
    _worlds.ForEach([&](WorldHandle, const World& world) {
        const auto installed = world.InstalledModules.find(owner.Module);
        if (installed != world.InstalledModules.end() &&
            installed->second == owner) {
            ownerRemainsInstalled = true;
        }
    });
    const auto launcherInstanceCount = static_cast<std::size_t>(std::count_if(
        _launcherState->Instances.begin(),
        _launcherState->Instances.end(),
        [&](const auto& entry) {
            return entry.first.Owner == owner &&
                   !RetainLauncherInstanceAfterScopeRemoval(
                       entry.first,
                       entry.second,
                       _launcherState->Bindings,
                       ownerRemainsInstalled);
        }));
    state->ResidentHosts.reserve(
        controlCount + systemCount + launcherInstanceCount);
    state->RetiredControls.reserve(controlCount);
    state->RetiredSystems.reserve(systemCount);
    state->OwnedStaticControlCount = controlCount;
    state->OwnedStaticSystemCount = systemCount;
    try {
        state->StagedBindings.reserve(1);
        state->RetiredBindingLifetimes.reserve(1);
        state->ExcludedLauncherInstances.reserve(launcherInstanceCount);
        state->RetiredLauncherInstances.reserve(launcherInstanceCount);
        state->ExcludedHostPorts.reserve(controlCount + systemCount);
    } catch (...) {
        return Result<WorldChangeCandidate>::Failure(
            "world.static_uninstall_binding_allocation_failed",
            "Core could not reserve the retired Static module binding.");
    }
    for (const auto& [type, entry] : _statics) {
        static_cast<void>(type);
        if (entry.Owner == owner && entry.HostPorts) {
            state->ExcludedHostPorts.push_back(entry.HostPorts.get());
        }
    }
    for (const auto& [type, entry] : _staticSystems) {
        static_cast<void>(type);
        if (entry.Owner == owner && entry.HostPorts) {
            state->ExcludedHostPorts.push_back(entry.HostPorts.get());
        }
    }
    auto objectQuiesce = PrepareStaticInstanceQuiescence(
        owner, abi::ObjectQuiesceReason::Uninstall, waitDeadlineNs);
    if (!objectQuiesce) {
        return Result<WorldChangeCandidate>::Failure(objectQuiesce.GetError());
    }
    state->ObjectQuiesce = std::move(objectQuiesce).Value();
    const auto captureHost = [&](auto& entry) -> Result<void> {
        auto* host = EntrySystemHost(entry);
        if (host == nullptr) return Result<void>::Success();
        const auto connection = host->ConnectionSnapshot();
        if (connection.Parent == nullptr) {
            return Result<void>::Failure(
                "world.static_uninstall_host_invalid",
                "An installed Static SystemHost lost its parent.");
        }
        state->ResidentHosts.push_back(
            WorldChangeCandidate::State::ResidentHostConnection{
                host, connection.Parent, connection.Boundary});
        return Result<void>::Success();
    };
    const auto captureControls = [&]() -> Result<void> {
        for (auto& [type, entry] : _statics) {
            static_cast<void>(type);
            if (entry.Owner != owner) continue;
            auto captured = captureHost(entry);
            if (!captured) return captured;
        }
        return Result<void>::Success();
    };
    const auto captureSystems = [&]() -> Result<void> {
        for (auto& [type, entry] : _staticSystems) {
            static_cast<void>(type);
            if (entry.Owner != owner) continue;
            auto captured = captureHost(entry);
            if (!captured) return captured;
        }
        return Result<void>::Success();
    };
    auto controls = captureControls();
    if (!controls) {
        return Result<WorldChangeCandidate>::Failure(controls.GetError());
    }
    auto systems = captureSystems();
    if (!systems) {
        return Result<WorldChangeCandidate>::Failure(systems.GetError());
    }
    for (auto& [key, launcher] : _launcherState->Instances) {
        if (key.Owner != owner ||
            RetainLauncherInstanceAfterScopeRemoval(
                key,
                launcher,
                _launcherState->Bindings,
                ownerRemainsInstalled)) {
            continue;
        }
        if (launcher.Host == nullptr) {
            return Result<WorldChangeCandidate>::Failure(
                "launcher.system_host_missing",
                "An installed Launcher lost its SystemHost before Static uninstall.");
        }
        const auto connection = launcher.Host->ConnectionSnapshot();
        if (connection.Parent == nullptr) {
            return Result<WorldChangeCandidate>::Failure(
                "launcher.resident_topology_missing",
                "An installed Launcher lost its topology before Static uninstall.");
        }
        state->ExcludedLauncherInstances.push_back(key);
        state->ResidentHosts.push_back(
            WorldChangeCandidate::State::ResidentHostConnection{
                launcher.Host, connection.Parent, connection.Boundary});
    }
    WorldChangeCandidate candidate;
    candidate._state = std::move(state);
    return Result<WorldChangeCandidate>::Success(std::move(candidate));
}
} // namespace tye
