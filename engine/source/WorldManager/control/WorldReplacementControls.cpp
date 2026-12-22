#include "WorldReplacementStagingPrivate.hpp"

namespace tye {
auto WorldManager::ReplacementStaging::StageStaticControls() -> Result<void> {
    auto& stagedStatics = state.StagedStatics;
    if (previousState.HadStaticScope) {
        for (const auto& candidate : descriptor.Controls) {
            if (candidate.Construction ==
                    abi::ObjectConstructionKind::ProjectFactory ||
                candidate.Scope != abi::ObjectScope::Static) {
                continue;
            }
            if (const auto* source = sourceFor({}, TYE_PLAN_OBJECT_CONTROL, candidate.Type)) {
                const auto old = previousState.StaticControls.find(candidate.Type);
                auto prepared = prepareSource(*source, old == previousState.StaticControls.end() ? nullptr : &old->second);
                if (!prepared) return Result<void>::Failure(prepared.GetError());
                stagedStatics.emplace(candidate.Type, std::move(*prepared.Value().Control));
                continue;
            }
            std::shared_ptr<DiagnosticBridge> diagnostics;
            auto ports = CreateHostPortBridge(
                ownerGeneration,
                {},
                candidate.Type,
                abi::ObjectScope::Static,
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
                {},
                manager._events,
                codeLifetime,
                &diagnostics,
                &cAbiHostServices);
            if (!value) {
                return Result<void>::Failure(value.GetError());
            }
            auto object = std::move(value).Value();
            std::shared_ptr<ISystemHost> ownedSystemHost;
            ISystemHost* host = nullptr;
            if (IsNativeCAbiDescriptor(candidate)) {
                auto created = CreateCAbiSystemHost(
                    candidate.Plan,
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
            } else if (candidate.GetSystemHost != nullptr) {
                host = candidate.GetSystemHost(object.get());
            }
            if (ports != nullptr && host != nullptr) {
                ports->SetHost(host);
            }
            stagedStatics.emplace(
                candidate.Type,
                ContextEntry{
                    ownerGeneration,
                    candidate.Type,
                    std::move(object),
                    candidate,
                    std::move(diagnostics),
                    std::move(ports),
                    std::move(ownedSystemHost),
                    std::move(cAbiHostServices)});
        }
    }
    return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::StageWorldControls() -> Result<void> {
    auto& stagedWorlds = state.StagedWorlds;
    stagedWorlds.reserve(previousState.Worlds.size());
    optionalLauncherControlSkips.reserve(previousState.Worlds.size());
    for (const auto& scope : previousState.Worlds) {
        stagedWorlds.push_back(
            WorldChangeCandidate::State::StagedWorld{
                scope.Handle, {}, {}, {}});
        optionalLauncherControlSkips.push_back(0);
        auto& staged = stagedWorlds.back();
        try {
            staged.BindingLifetimes.emplace(
                ownerGeneration.Module, ModuleBindingLifetime{codeLifetime, state.GenerationMetadata});
        } catch (...) {
            return Result<void>::Failure(
                "world.generation_lifetime_allocation_failed",
                "Core could not stage a World generation lifetime pin.");
        }
        for (const auto& candidate : descriptor.Controls) {
            if (candidate.Construction ==
                    abi::ObjectConstructionKind::ProjectFactory ||
                candidate.Scope != abi::ObjectScope::World) {
                continue;
            }
            std::shared_ptr<DiagnosticBridge> diagnostics;
            auto ports = CreateHostPortBridge(
                ownerGeneration,
                scope.Handle,
                candidate.Type,
                abi::ObjectScope::World,
                descriptor,
                codeLifetime);
            const auto launcher = std::find_if(
                descriptor.Launchers.begin(), descriptor.Launchers.end(),
                [&](const auto& value) {
                    return value.Control == candidate.Type;
                });
            const abi::LauncherBindingContext* launcherBinding = nullptr;
            std::optional<std::uint64_t> launcherBindingIdentity;
            bool optionalLauncherBinding = false;
            if (launcher != descriptor.Launchers.end()) {
                if (ports == nullptr) {
                    return Result<void>::Failure(
                        "launcher.control_host_port_missing",
                        "A paired Launcher Control has no Host Port bridge.");
                }
                const LauncherInstanceKey key{
                    ownerGeneration, launcher->Launcher};
                const LauncherInstanceRecord* instance = nullptr;
                const auto stagedInstance =
                    state.StagedLauncherInstances.find(key);
                if (stagedInstance != state.StagedLauncherInstances.end()) {
                    instance = &stagedInstance->second;
                } else {
                    const auto activeInstance =
                        manager._launcherState->Instances.find(key);
                    if (activeInstance != manager._launcherState->Instances.end()) {
                        instance = &activeInstance->second;
                    }
                }
                if (instance == nullptr || instance->HostPorts == nullptr) {
                    return Result<void>::Failure(
                        "launcher.instance_missing",
                        "A paired Launcher Control has no exact-generation static Launcher instance.");
                }
                const auto port = instance->HostPorts->FindRegistration(
                    launcher->RequiredPort);
                if (!port) {
                    return Result<void>::Failure(
                        "launcher.port_registration_missing",
                        "The static Launcher did not register its required Host Port.");
                }
                const auto duplicate = std::find_if(
                    manager._launcherState->Bindings.begin(),
                    manager._launcherState->Bindings.end(),
                    [&](const auto& entry) {
                        return entry.second.View.World == scope.Handle &&
                               entry.second.View.Launcher ==
                                   launcher->Launcher &&
                               !(state.Change ==
                                     WorldChangeCandidate::State::Kind::Replacement &&
                                 entry.second.View.Owner ==
                                     state.PreviousOwner);
                    });
                if (duplicate != manager._launcherState->Bindings.end()) {
                    return Result<void>::Failure(
                        "world.launcher_binding_exists",
                        "The World already has a binding for this Launcher type.");
                }
                const auto bindingIndex = AllocateStableIndex(
                    NextLauncherBindingIndex);
                if (!bindingIndex) {
                    return Result<void>::Failure(
                        "launcher.binding_identity_exhausted",
                        "The World Launcher Binding identity space is exhausted.");
                }
                const abi::WorldLauncherBindingIdentity bindingIdentity{
                    *bindingIndex, 1};
                const auto requirement = std::find_if(
                    descriptor.RequiredHostPorts.begin(),
                    descriptor.RequiredHostPorts.end(),
                    [&](const auto& value) {
                        return value.Port == launcher->RequiredPort &&
                               value.ConsumerObject == candidate.Type &&
                               value.Scope == abi::ObjectScope::Static;
                    });
                if (requirement == descriptor.RequiredHostPorts.end()) {
                    return Result<void>::Failure(
                        "launcher.control_requirement_missing",
                        "A paired Launcher Control has no declared Host Port requirement.");
                }
                optionalLauncherBinding =
                    requirement->Policy ==
                    abi::LauncherBindingPolicy::Optional;
                const abi::WorldLauncherBindingView view{
                    .StructSize = static_cast<std::uint32_t>(
                        sizeof(abi::WorldLauncherBindingView)),
                    .Activation = launcher->Activation,
                    .Policy = requirement->Policy,
                    .State = abi::LauncherBindingState::Ready,
                    .Binding = bindingIdentity,
                    .Revision = 1,
                    .World = scope.Handle,
                    .Launcher = launcher->Launcher,
                    .Control = launcher->Control,
                    .Owner = ownerGeneration,
                    .Port = *port,
                };
                LauncherBindingRecord record{
                    view,
                    abi::LauncherBindingContext{
                        .StructSize = static_cast<std::uint32_t>(
                            sizeof(abi::LauncherBindingContext)),
                        .InterfaceVersion =
                            abi::LauncherBindingContextVersion,
                        .Binding = view,
                        .Ports = ports->Api(),
                    },
                    manager.StaticPlanUnitOf(ownerGeneration.Module),
                    manager.PlanUnitOf(scope.Handle),
                    codeLifetime,
                };
                const auto encoded = EncodeIdentity(
                    bindingIdentity.Index, bindingIdentity.Generation);
                const auto inserted = state.StagedLauncherBindings.emplace(
                    encoded, std::move(record));
                if (!inserted.second) {
                    return Result<void>::Failure(
                        "launcher.binding_identity_collision",
                        "Core generated a duplicate World Launcher Binding identity.");
                }
                launcherBindingIdentity = encoded;
                launcherBinding = &inserted.first->second.Context;
            }
            std::shared_ptr<void> cAbiHostServices;
            std::optional<PreparedSourceObject> sourced;
            auto value = [&]() -> Result<std::shared_ptr<void>> {
                if (const auto* source = sourceFor(scope.Handle, TYE_PLAN_OBJECT_CONTROL, candidate.Type)) {
                    const auto old = scope.Controls.find(candidate.Type);
                    auto prepared = prepareSource(*source, old == scope.Controls.end() ? nullptr : &old->second, ports, launcherBinding);
                    if (!prepared) return Result<std::shared_ptr<void>>::Failure(prepared.GetError());
                    sourced.emplace(std::move(prepared).Value());
                    return Result<std::shared_ptr<void>>::Success(sourced->Control->Value);
                }
                return CreateOpaqueContextValue(candidate, ownerGeneration, resources, manager._capabilities,
                    manager.ControlAccessApi(), ports, launcherBinding, scope.Handle, manager._events, codeLifetime,
                    &diagnostics, &cAbiHostServices);
            }();
            if (!value) {
                if (optionalLauncherBinding &&
                    launcherBindingIdentity.has_value()) {
                    state.StagedLauncherBindings.erase(
                        *launcherBindingIdentity);
                    ++optionalLauncherControlSkips.back();
                    manager._events.EmitKernel([&] {
                        return Event::Create(
                            Severity::Warning,
                            DiagnosticPhase::Runtime,
                            KernelDiagnosticProducer(
                                candidate.Type,
                                ownerGeneration,
                                scope.Handle),
                            "launcher.optional_binding_skipped",
                            "Optional Launcher Control construction was skipped after [" +
                                std::string(value.GetError().Code()) + "]: " +
                                std::string(value.GetError().Message()),
                            WorldObjectDiagnosticSubjects(
                                ownerGeneration, scope.Handle));
                    });
                    continue;
                }
                return Result<void>::Failure(value.GetError());
            }
            if (sourced) {
                staged.Controls.emplace(candidate.Type, std::move(*sourced->Control));
                continue;
            }
            auto object = std::move(value).Value();
            std::shared_ptr<ISystemHost> ownedSystemHost;
            ISystemHost* host = nullptr;
            if (IsNativeCAbiDescriptor(candidate)) {
                auto created = CreateCAbiSystemHost(
                    candidate.Plan,
                    object,
                    ownerGeneration,
                    scope.Handle,
                    codeLifetime,
                    resources, {}, configuration, AccessSessionFrom(cAbiHostServices), manager.ControlAccessApi());
                if (!created) {
                    return Result<void>::Failure(created.GetError());
                }
                ownedSystemHost = std::move(created).Value();
                host = ownedSystemHost.get();
                if (host != nullptr) {
                    auto scoped = host->SetPrimaryScope(manager.ScopeOf(scope.Handle));
                    if (!scoped) return scoped;
                }
            } else if (candidate.GetSystemHost != nullptr) {
                host = candidate.GetSystemHost(object.get());
            }
            if (ports != nullptr && host != nullptr) {
                ports->SetHost(host);
            }
            staged.Controls.emplace(
                candidate.Type,
                ContextEntry{
                    ownerGeneration,
                    candidate.Type,
                    std::move(object),
                    candidate,
                    std::move(diagnostics),
                    std::move(ports),
                    std::move(ownedSystemHost),
                    std::move(cAbiHostServices)});
        }
    }
    return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::BindControls() -> Result<void> {
    auto& stagedStatics = state.StagedStatics;
    auto& stagedWorlds = state.StagedWorlds;
    const auto bindControl = [&](WorldHandle world,
                                 std::unordered_map<TypeId, ContextEntry>* locals,
                                 std::unordered_map<TypeId, ContextEntry>& controls)
        -> Result<void> {
        static_cast<void>(locals);
        const abi::ControlBindContext bindContext{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ControlBindContext)),
            .World = world,
            .Scope = world.IsValid()
                         ? abi::ObjectScope::World
                         : abi::ObjectScope::Static,
            .Controls = manager.ControlAccessApi(),
        };
        for (auto& [type, entry] : controls) {
            static_cast<void>(type);
            if (!entry.Lifecycle || entry.Value == nullptr || entry.Location) {
                continue;
            }
            auto bound = BindControlEntry(
                *entry.Lifecycle,
                entry.Value.get(),
                bindContext,
                entry.Owner,
                entry.Diagnostics.get(),
                CAbiObjectHostContextFrom(entry.AbiHostServices));
            if (!bound) {
                return bound;
            }
        }
        return Result<void>::Success();
    };
    if (previousState.HadStaticScope) {
        auto bound = bindControl({}, nullptr, stagedStatics);
        if (!bound) {
            return bound;
        }
    }
    for (auto& staged : stagedWorlds) {
        auto bound = bindControl(
            staged.Handle, &staged.Controls, staged.Controls);
        if (!bound) {
            return bound;
        }
    }
    return Result<void>::Success();
}

auto WorldManager::ReplacementStaging::RestoreControls() -> Result<void> {
    auto& stagedStatics = state.StagedStatics;
    auto& stagedWorlds = state.StagedWorlds;
    const auto restoreControl = [&](
                                    const std::vector<std::uint8_t>& state,
                                    ContextEntry& candidateEntry,
                                    const ControlDescriptorSnapshot& candidate)
        -> Result<void> {
        if (candidateEntry.Location) return Result<void>::Success(); // factory restored the exact Source object
        return RestoreCandidateObject(candidate, candidateEntry.Value, &state);
    };
    for (const auto& [type, state] : previousState.StaticControls) {
        const auto candidateDescriptor = findControl(type);
        const auto candidateEntry = stagedStatics.find(type);
        if (candidateDescriptor != descriptor.Controls.end() &&
            candidateEntry != stagedStatics.end()) {
            auto restored = restoreControl(
                state, candidateEntry->second, *candidateDescriptor);
            if (!restored) {
                return restored;
            }
        }
    }
    for (std::size_t index = 0; index < stagedWorlds.size(); ++index) {
        auto& staged = stagedWorlds[index];
        const auto& scope = previousState.Worlds[index];
        for (const auto& [type, state] : scope.Controls) {
            const auto candidateDescriptor = findControl(type);
            const auto candidateEntry = staged.Controls.find(type);
            if (candidateDescriptor != descriptor.Controls.end() &&
                candidateEntry != staged.Controls.end()) {
                auto restored = restoreControl(
                    state, candidateEntry->second, *candidateDescriptor);
                if (!restored) {
                    return restored;
                }
            }
        }
    }
    return Result<void>::Success();
}
} // namespace tye
