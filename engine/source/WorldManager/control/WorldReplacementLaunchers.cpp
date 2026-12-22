#include "WorldReplacementStagingPrivate.hpp"

namespace tye {
auto WorldManager::ReplacementStaging::ReserveLauncherTransaction() -> Result<void> {
    if (state.Change == WorldChangeCandidate::State::Kind::Replacement &&
        !ownerWideQuiescence) {
        const auto sharedLauncher = std::find_if(
            manager._launcherState->Instances.begin(),
            manager._launcherState->Instances.end(),
            [&](const auto& entry) {
                return entry.first.Owner == state.PreviousOwner;
            });
        if (sharedLauncher != manager._launcherState->Instances.end()) {
            return Result<void>::Failure(
                "world.launcher_scoped_reload_shared_binding",
                "A scoped reload cannot split a generation shared by a static Launcher and World bindings.");
        }
    }

    if (!descriptor.Launchers.empty() &&
        previousState.Worlds.size() >
            std::numeric_limits<std::size_t>::max() /
                descriptor.Launchers.size()) {
        return Result<void>::Failure(
            "launcher.transaction_capacity_overflow",
            "The Launcher Binding transaction exceeds the addressable capacity.");
    }
    const bool replacesLauncherGeneration =
        state.Change == WorldChangeCandidate::State::Kind::Replacement &&
        ownerWideQuiescence;
    const auto retiringLauncherInstanceCount = static_cast<std::size_t>(
        std::count_if(
            manager._launcherState->Instances.begin(),
            manager._launcherState->Instances.end(),
            [&](const auto& entry) {
                return replacesLauncherGeneration &&
                       entry.first.Owner == state.PreviousOwner;
            }));
    const auto retiringLauncherBindingCount = static_cast<std::size_t>(
        std::count_if(
            manager._launcherState->Bindings.begin(),
            manager._launcherState->Bindings.end(),
            [&](const auto& entry) {
                return replacesLauncherGeneration &&
                       entry.second.View.Owner == state.PreviousOwner;
            }));
    try {
        state.StagedLauncherInstances.reserve(descriptor.Launchers.size());
        const auto bindingCapacity =
            descriptor.Launchers.size() * previousState.Worlds.size();
        state.StagedLauncherBindings.reserve(bindingCapacity);
        state.ExcludedLauncherInstances.reserve(
            retiringLauncherInstanceCount);
        state.ExcludedLauncherBindings.reserve(
            retiringLauncherBindingCount);
        state.RetiredLauncherInstances.reserve(
            retiringLauncherInstanceCount);
        state.RetiredLauncherBindings.reserve(
            retiringLauncherBindingCount);
        manager._launcherState->Instances.reserve(
            manager._launcherState->Instances.size() + descriptor.Launchers.size());
        manager._launcherState->Bindings.reserve(
            manager._launcherState->Bindings.size() + bindingCapacity);
    } catch (...) {
        return Result<void>::Failure(
            "launcher.transaction_reserve_failed",
            "Core could not reserve the Launcher and Binding transaction.");
    }
    if (replacesLauncherGeneration) {
        for (const auto& [key, launcher] : manager._launcherState->Instances) {
            static_cast<void>(launcher);
            if (key.Owner == state.PreviousOwner) {
                state.ExcludedLauncherInstances.push_back(key);
            }
        }
        for (const auto& [identity, binding] : manager._launcherState->Bindings) {
            if (binding.View.Owner == state.PreviousOwner) {
                state.ExcludedLauncherBindings.push_back(identity);
            }
        }
    }
    return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::StageLaunchers() -> Result<void> {
    const auto needsWorldLaunchers = !previousState.Worlds.empty();
    for (const auto& launcher : descriptor.Launchers) {
        const bool needsLauncher =
            needsWorldLaunchers ||
            (previousState.HadStaticScope &&
             launcher.Activation == abi::LauncherActivation::AlwaysActive);
        if (!needsLauncher) continue;
        const LauncherInstanceKey key{ownerGeneration, launcher.Launcher};
        if (manager._launcherState->Instances.contains(key)) continue;

        if (const auto* source = sourceFor({}, TYE_PLAN_OBJECT_LAUNCHER, launcher.Launcher)) {
            const auto old = previousState.StaticLaunchers.find(launcher.Launcher);
            auto prepared = prepareSource(*source, old == previousState.StaticLaunchers.end() ? nullptr : &old->second);
            if (!prepared) return Result<void>::Failure(prepared.GetError());
            state.StagedLauncherInstances.emplace(key, std::move(*prepared.Value().Launcher));
            continue;
        }

        auto prepared = PrepareLauncherObject(launcher, descriptor, ownerGeneration, resources,
            manager._capabilities, manager.ControlAccessApi(), manager._events, codeLifetime);
        if (!prepared) {
            return Result<void>::Failure(prepared.GetError());
        }
        auto object = std::move(prepared.Value().Object);
        auto ports = std::move(prepared.Value().Ports);
        auto diagnostics = std::move(prepared.Value().Diagnostics);
        auto cAbiHostServices = std::move(prepared.Value().Services);
        std::shared_ptr<ISystemHost> ownedSystemHost;
        ISystemHost* host = nullptr;
        if (IsNativeCAbiDescriptor(launcher)) {
            auto created = CreateCAbiSystemHost(
                launcher.Plan,
                object,
                ownerGeneration,
                {},
                codeLifetime,
                resources, {}, configuration, AccessSessionFrom(cAbiHostServices), manager.ControlAccessApi());
            if (!created) {
                return Result<void>::Failure(created.GetError());
            }
            ownedSystemHost = std::move(created).Value();
            host = ownedSystemHost.get();
        } else if (launcher.GetSystemHost != nullptr) {
            host = launcher.GetSystemHost(object.get());
            if (host != nullptr) host->SetCodeLifetime(codeLifetime);
        }
        if (host == nullptr) {
            return Result<void>::Failure(
                "launcher.system_host_missing",
                "A static Launcher returned no SystemHost.");
        }
        ports->SetHost(host);
        const auto oldState = previousState.StaticLaunchers.find(
            launcher.Launcher);
        const auto* stateBytes = oldState == previousState.StaticLaunchers.end()
                                     ? nullptr
                                     : &oldState->second;
        auto restored = RestoreCandidateObject(launcher, object, stateBytes);
        if (!restored) return restored;
        state.StagedLauncherInstances.emplace(
            key,
            LauncherInstanceRecord{
                ownerGeneration,
                launcher,
                std::move(object),
                std::move(diagnostics),
                std::move(ports),
                codeLifetime,
                std::move(ownedSystemHost),
                host,
                std::move(cAbiHostServices),
            });
    }
    return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::FinalizeLauncherBindings() -> Result<void> {
    for (auto iterator = state.StagedLauncherInstances.begin();
         iterator != state.StagedLauncherInstances.end();) {
        const bool retainedByBinding = std::any_of(
            state.StagedLauncherBindings.begin(),
            state.StagedLauncherBindings.end(),
            [&](const auto& binding) {
                return binding.second.View.Owner == iterator->first.Owner &&
                       binding.second.View.Launcher ==
                           iterator->first.Launcher;
            });
        if (!retainedByBinding &&
            iterator->second.Descriptor.Activation ==
                abi::LauncherActivation::OnDemand) {
            RetireAccessSession(iterator->second.AbiHostServices);
            iterator = state.StagedLauncherInstances.erase(iterator);
        } else {
            ++iterator;
        }
    }

    if (previousState.HadStaticScope) {
        try {
            state.StagedStaticBindingLifetimes.emplace(
                ownerGeneration.Module, ModuleBindingLifetime{codeLifetime, state.GenerationMetadata});
        } catch (...) {
            return Result<void>::Failure(
                "world.generation_lifetime_allocation_failed",
                "Core could not stage a Static generation lifetime pin.");
        }
    }
    return Result<void>::Success();
}
} // namespace tye
