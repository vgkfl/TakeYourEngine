#include "WorldManagerPrivate.hpp"

namespace tye {
Result<std::shared_ptr<AccessProviderSession>> WorldManager::CreateObjectAccessSession(
    ModuleGenerationOwner owner, WorldHandle world, std::shared_ptr<const void> codeLifetime) {
    using Output = Result<std::shared_ptr<AccessProviderSession>>;
    if (!_accessRegistry) return Output::Success({});
    const auto scope = world.IsValid() ? AsyncScopeIdentity::World(world) : MakeStaticAsyncScopeIdentity(owner);
    const auto entry = _generationPlanMetadata.find(owner);
    const auto* metadata = entry == _generationPlanMetadata.end() ? nullptr : entry->second.Value.get();
    if (!metadata || !metadata->DescriptorKnown)
        return _accessRegistry->CreateProviderSession(owner, scope);
    if (!metadata->AsyncPresent)
        return _accessRegistry->CreateProviderSession(owner, scope, nullptr, std::move(codeLifetime));
    const auto grant = MakeRuntimeAsyncGrant(owner, scope, metadata->Async);
    return _accessRegistry->CreateProviderSession(owner, scope, &grant, std::move(codeLifetime));
}

std::shared_ptr<const void> WorldManager::RetainGenerationPlanMetadata(ModuleGenerationOwner owner) const noexcept {
    const auto found = _generationPlanMetadata.find(owner);
    return found == _generationPlanMetadata.end() ? nullptr : found->second.Value;
}

void WorldManager::PruneGenerationPlanMetadata() noexcept {
    std::erase_if(_generationPlanMetadata, [](auto& entry) {
        // Every resident binding/object and unpublished candidate retains the
        // same metadata. Original generation leases also protect registration
        // identity while a module remains loaded but not installed anywhere.
        auto& leases = entry.second.CodeLifetimes;
        std::erase_if(leases, [](const auto& lease) { return lease.expired(); });
        return entry.second.Value.use_count() == 1 && leases.empty();
    });
}

Result<std::shared_ptr<const void>> WorldManager::RegisterGenerationPlanMetadata(
    ModuleGenerationOwner owner,
    const ModuleDescriptorSnapshot* descriptor,
    const std::shared_ptr<const void>& codeLifetime) {
    using Output = Result<std::shared_ptr<const void>>;
    if (!owner.IsValid()) {
        return Output::Failure(
            "world.generation_plan_owner_invalid",
            "Generation publication metadata requires an exact module owner.");
    }
    try {
        PruneGenerationPlanMetadata();
        auto metadata = std::make_shared<GenerationPlanMetadata>();
        if (descriptor != nullptr) {
            metadata->Policy = descriptor->GenerationPolicy;
            metadata->DescriptorKnown = true;
            metadata->AsyncPresent = descriptor->AsyncPresent;
            metadata->PlanPolicyFingerprint = descriptor->PlanPolicyFingerprint;
            metadata->PlacementFingerprint = descriptor->Location ? descriptor->Location->DeclarationFingerprint : 0;
            metadata->AsyncFeatures = AsyncFeatureMask(descriptor->Async);
            metadata->Async = descriptor->Async;
            metadata->Capabilities.reserve(descriptor->Capabilities.size());
            for (const auto& capability : descriptor->Capabilities) {
                std::uint64_t revision = 1469598103934665603ull;
                const auto append = [&](std::uint64_t value) {
                    revision ^= value;
                    revision *= 1099511628211ull;
                };
                append(capability.Capability);
                append(capability.Version);
                append(capability.InterfaceSize);
                append(capability.ContractHash);
                metadata->Capabilities.push_back(
                    RuntimePlanCapabilityBinding{
                        capability.Capability,
                        owner,
                        revision == 0 ? 1 : revision,
                        {}});
            }
            std::sort(
                metadata->Capabilities.begin(),
                metadata->Capabilities.end(),
                [](const auto& left, const auto& right) {
                    if (left.Capability != right.Capability) {
                        return left.Capability < right.Capability;
                    }
                    return left.Revision < right.Revision;
                });
        }
        auto existing = _generationPlanMetadata.find(owner);
        const bool firstRegistration = existing == _generationPlanMetadata.end();
        if (existing != _generationPlanMetadata.end()) {
            if (existing->second.Value == nullptr) {
                return Output::Failure(
                    "world.generation_plan_metadata_conflict",
                    "One module generation cannot expose conflicting publication metadata.");
            }
            if (descriptor != nullptr && existing->second.Value->DescriptorKnown &&
                *existing->second.Value != *metadata) return Output::Failure(
                "world.generation_plan_metadata_conflict",
                "One module generation cannot expose conflicting publication metadata.");
            if (codeLifetime && std::none_of(
                    existing->second.CodeLifetimes.begin(), existing->second.CodeLifetimes.end(),
                    [&](const auto& lease) {
                        return !lease.owner_before(codeLifetime) && !codeLifetime.owner_before(lease);
                    })) {
                existing->second.CodeLifetimes.emplace_back(codeLifetime);
            }
            // Seal the original shared identity once the real descriptor is
            // known. Existing bindings must not pin an abandoned placeholder.
            if (descriptor != nullptr && !existing->second.Value->DescriptorKnown) {
                static_assert(std::is_nothrow_move_assignable_v<GenerationPlanMetadata>);
                *existing->second.Value = std::move(*metadata);
            }
        } else {
            GenerationPlanMetadataEntry entry{std::move(metadata), {}};
            if (codeLifetime) entry.CodeLifetimes.emplace_back(codeLifetime);
            existing = _generationPlanMetadata.emplace(owner, std::move(entry)).first;
        }
        if (firstRegistration) {
            // Native contexts may precede the first registration. Later
            // attachments retain this identity directly; repeat registration
            // and descriptor sealing need no full object traversal.
            const auto retainObjects = [&](auto& entries) {
                for (auto& [type, entry] : entries) {
                    static_cast<void>(type);
                    if (entry.Owner == owner) entry.GenerationMetadata = existing->second.Value;
                }
            };
            retainObjects(_statics);
            retainObjects(_staticSystems);
            retainObjects(_launcherState->Instances);
            const auto staticBinding = _staticModuleBindings.find(owner.Module);
            if (staticBinding != _staticModuleBindings.end() && staticBinding->second == owner)
                _staticModuleLifetimes.at(owner.Module).Metadata = existing->second.Value;
            _worlds.ForEach([&](WorldHandle, World& world) {
                retainObjects(world.Locals);
                retainObjects(world.Systems);
                const auto binding = world.InstalledModules.find(owner.Module);
                if (binding != world.InstalledModules.end() && binding->second == owner)
                    world.InstalledModuleLifetimes.at(owner.Module).Metadata = existing->second.Value;
            });
        }
        return Output::Success(existing->second.Value);
    } catch (const std::exception& exception) {
        return Output::Failure(
            "world.generation_plan_metadata_allocation_failed",
            exception.what());
    } catch (...) {
        return Output::Failure(
            "world.generation_plan_metadata_allocation_failed",
            "WorldManager could not retain module generation publication metadata.");
    }
}

RuntimePlanPublicationMetadata WorldManager::BuildPublicationMetadata(
    RuntimePlanUnitScopeKind scope,
    std::span<const ModuleGenerationOwner> owners,
    const CommandPackage<SchedulerCommand>& commands,
    ModuleGenerationOwner sharedStatic,
    WorldHandle world) const {
    RuntimePlanPublicationMetadata result;
    result.Scope = scope;
    result.World = world;
    switch (scope) {
        case RuntimePlanUnitScopeKind::World:
            result.AsyncScope = AsyncScopeIdentity::World(world);
            break;
        case RuntimePlanUnitScopeKind::Static:
            if (sharedStatic.IsValid()) {
                result.AsyncScope =
                    MakeStaticAsyncScopeIdentity(sharedStatic);
            }
            break;
        case RuntimePlanUnitScopeKind::Core:
            result.AsyncScope = AsyncScopeIdentity::Core(1, 1);
            break;
    }
    const auto isStaticOwner = [&](ModuleGenerationOwner owner) {
        return owner == sharedStatic || std::any_of(
            _staticModuleBindings.begin(),
            _staticModuleBindings.end(),
            [&](const auto& entry) { return entry.second == owner; });
    };
    const auto addPin = [&](ModuleGenerationOwner owner, bool isSharedStatic) {
        if (!owner.IsValid()) {
            result.ProofComplete = false;
            return;
        }
        isSharedStatic = isSharedStatic || isStaticOwner(owner);
        const auto existing = std::find_if(
            result.ModulePins.begin(),
            result.ModulePins.end(),
            [&](const auto& pin) { return pin.Owner == owner; });
        if (existing != result.ModulePins.end()) {
            existing->SharedStatic =
                existing->SharedStatic || isSharedStatic;
            return;
        }
        const auto entry = _generationPlanMetadata.find(owner);
        const auto* metadata = entry == _generationPlanMetadata.end() ? nullptr : entry->second.Value.get();
        if (!metadata) {
            result.ProofComplete = false;
            result.ModulePins.push_back(RuntimePlanModulePin{
                owner, ModuleGenerationPolicy::MultiGeneration,
                isSharedStatic, 0, {}});
            return;
        }
        result.ModulePins.push_back(RuntimePlanModulePin{
            owner, metadata->Policy, isSharedStatic,
            metadata->AsyncFeatures,
            metadata->AsyncPresent ? MakeRuntimeAsyncGrant(
                owner, result.AsyncScope, metadata->Async) : AsyncRuntimeGrant{},
            metadata->Async.DeclarationHash,
            metadata->Async.ManifestFingerprint,
            metadata->Async.PlanInputFingerprint,
            metadata->Async.PackageRevision,
            metadata->PlanPolicyFingerprint,
            metadata->PlacementFingerprint});
    };
    for (const auto owner : owners) {
        addPin(owner, owner == sharedStatic);
    }
    // Verify the actual current closure BEFORE retaining any grant provider.
    // The immutable set is evidence of Bind, not permission to enlarge closure.
    for (const auto& set : commands.HostAccessGrants()) {
        if (!set || set->Directory() != _accessHostIdentity || set->Scope() != result.AsyncScope ||
            !set->PreparationValid() ||
            std::find(owners.begin(), owners.end(), set->Owner()) == owners.end()) {
            result.AccessGrantsValid = false;
            continue;
        }
        for (const auto& entry : set->Entries()) {
            const bool inScope = std::find(owners.begin(), owners.end(), entry.Provider) != owners.end();
            const bool installedStatic = std::any_of(_staticModuleBindings.begin(), _staticModuleBindings.end(),
                [&](const auto& binding) { return binding.second == entry.Provider; });
            const bool sameScope = entry.ProviderScope == result.AsyncScope;
            const bool staticProvider = entry.ProviderScope == MakeStaticAsyncScopeIdentity(entry.Provider) && installedStatic;
            if ((!inScope && !staticProvider) || (!sameScope && !staticProvider)) {
                result.AccessGrantsValid = false;
                continue;
            }
            addPin(entry.Provider, staticProvider);
        }
    }
    for (const auto& node : commands.Nodes) {
        const auto owner = node.Command.Owner;
        if (!owner.IsValid()) continue;
        const auto found = std::find_if(
            result.ModulePins.begin(), result.ModulePins.end(),
            [&](const auto& pin) { return pin.Owner == owner; });
        if (found == result.ModulePins.end()) {
            addPin(owner, owner == sharedStatic);
        }
    }
    for (const auto& access : commands.Accesses) {
        if (access.Key.Domain != ResourceCommandAccessDomain) continue;
        if (access.Key.Type == 0 || !access.Layout.IsValid()) {
            result.ProofComplete = false;
            continue;
        }
        result.ResourceLayouts.push_back(RuntimePlanResourceLayout{
            access.Key,
            access.Layout.Revision,
            access.Layout.Context,
            access.Layout.Validate,
            access.Layout.TryClaim,
            access.Layout.ReleaseClaim,
            access.Layout.Lifetime});
    }

    for (const auto& capability : commands.Capabilities) {
        const auto pin = std::find_if(
            result.ModulePins.begin(), result.ModulePins.end(),
            [&](const auto& value) {
                return value.Owner == capability.Provider;
            });
        const auto entry =
            _generationPlanMetadata.find(capability.Provider);
        const auto* metadata = entry == _generationPlanMetadata.end() ? nullptr : entry->second.Value.get();
        const auto declared =
            metadata == nullptr
                ? std::vector<RuntimePlanCapabilityBinding>::const_iterator{}
                : std::find_if(
                      metadata->Capabilities.begin(),
                      metadata->Capabilities.end(),
                      [&](const auto& value) {
                          return value.Capability == capability.Capability &&
                                 value.Provider == capability.Provider &&
                                 value.Revision == capability.ContractRevision;
                      });
        if (pin == result.ModulePins.end() ||
            metadata == nullptr ||
            declared == metadata->Capabilities.end()) {
            result.ProofComplete = false;
        }
        result.Capabilities.push_back(RuntimePlanCapabilityBinding{
            capability.Capability,
            capability.Provider,
            capability.ContractRevision,
            capability.Command});
    }
    // RuntimePlanUnit canonicalizes every pin set, including ordinary module
    // bindings without access grants. Compare in that same order so unordered
    // installation traversal cannot invalidate an unchanged source unit.
    std::sort(result.ModulePins.begin(), result.ModulePins.end(), LessRuntimePlanModulePin);
    std::sort(result.ResourceLayouts.begin(), result.ResourceLayouts.end(), LessRuntimePlanResourceLayout);
    result.ResourceLayouts.erase(std::unique(result.ResourceLayouts.begin(), result.ResourceLayouts.end()),
                                result.ResourceLayouts.end());
    std::sort(result.Capabilities.begin(), result.Capabilities.end(), LessRuntimePlanCapabilityBinding);
    result.Capabilities.erase(std::unique(result.Capabilities.begin(), result.Capabilities.end()),
                             result.Capabilities.end());
    return result;
}

std::uint64_t WorldManager::PublicationFingerprint() const noexcept {
    std::uint64_t result = 1469598103934665603ull;
    auto append = [&](std::uint64_t value) noexcept {
        result ^= value;
        result *= 1099511628211ull;
    };
    append(_staticRoot.Revision());
    append(_staticRoot.CheckPointRevision());
    const auto ownerHash = [](ModuleGenerationOwner owner) noexcept {
        std::uint64_t hash = 1469598103934665603ull;
        for (const auto value : {
                 static_cast<std::uint64_t>(owner.Module.Index),
                 static_cast<std::uint64_t>(owner.Module.Generation),
                 owner.CodeGeneration}) {
            hash ^= value;
            hash *= 1099511628211ull;
        }
        return hash;
    };
    std::uint64_t staticOwnerXor = 0;
    std::uint64_t staticOwnerSum = 0;
    for (const auto& [module, owner] : _staticModuleBindings) {
        static_cast<void>(module);
        const auto hash = ownerHash(owner);
        staticOwnerXor ^= hash;
        staticOwnerSum += hash;
    }
    append(_staticModuleBindings.size());
    append(staticOwnerXor);
    append(staticOwnerSum);
    _worlds.ForEach([&](WorldHandle handle, const World& world) noexcept {
        append(handle.Index);
        append(handle.Generation);
        append(world.BindingRevision);
        append(world.CodeRevision);
        append(static_cast<std::uint64_t>(world.Validation));
        append(world.RootSystemHost == nullptr
                   ? 0
                   : world.RootSystemHost->Revision());
        std::uint64_t ownerXor = 0;
        std::uint64_t ownerSum = 0;
        for (const auto& [module, owner] : world.InstalledModules) {
            static_cast<void>(module);
            const auto hash = ownerHash(owner);
            ownerXor ^= hash;
            ownerSum += hash;
        }
        append(world.InstalledModules.size());
        append(ownerXor);
        append(ownerSum);
    });
    return result == 0 ? 1 : result;
}

Result<std::shared_ptr<const RuntimePlanUnit>>
WorldManager::BuildWorldPlanUnit(
    WorldHandle handle,
    CommandPackage<SchedulerCommand> commands) const {
    return BuildWorldPlanUnitImpl(handle, std::move(commands), nullptr);
}

Result<std::shared_ptr<const RuntimePlanUnit>>
WorldManager::BuildWorldPlanUnitImpl(WorldHandle handle,
    CommandPackage<SchedulerCommand> commands, const CandidateControlView* view) const {
    const auto id = PlanUnitOf(handle);
    const auto version = PlanVersionOf(handle);
    const auto scope = ScopeOf(handle);
    if (!id.IsValid() || !version.IsValid() || !scope.IsValid()) {
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
            "world.plan_unit_source_missing",
            "A World plan unit requires an active World and stable identity.");
    }
    if (commands.SourceRevision != version.TopologyRevision) {
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
            "world.plan_unit_revision_mismatch",
            "A World plan unit cannot combine commands and metadata from different revisions.");
    }
    if (!CanAddRevision(version.TopologyRevision, version.BindingRevision) ||
        !CanAddRevision(version.TopologyRevision + version.BindingRevision, version.CodeRevision))
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
            "world.revision_exhausted", "The composite plan unit revision space is exhausted.");
    const PlanUnitRevision revision{
        CheckedRevisionAdd(CheckedRevisionAdd(version.TopologyRevision,
            version.BindingRevision), version.CodeRevision)};
    const auto* world = _worlds.Get(handle);
    if (world != nullptr) {
        auto admitted = commands.AdmitOptionalCommands(
            world->SelectedOptionalCommands);
        if (!admitted) {
            return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(admitted.GetError());
        }
    }
    if (world != nullptr && !world->CommandPortDependencies.empty()) {
        const auto* bindings = &world->InstalledModules;
        const auto findExport = [&](ModuleHandle module, TypeId port)
            -> Result<const CommandExport*> {
            const auto owner = bindings->find(module);
            if (owner == bindings->end()) {
                return Result<const CommandExport*>::Failure(
                    "world.command_port_module_missing",
                    "A required Command Port provider module is not installed in this World.");
            }
            const CommandExport* match = nullptr;
            for (const auto& exported : commands.Exports) {
                if (exported.Port != port) continue;
                const auto ownsBoundary = [&](ExecutionNodeId id) {
                    const auto node = std::find_if(commands.Nodes.begin(),
                        commands.Nodes.end(),
                        [id](const auto& value) { return value.Id == id; });
                    return node != commands.Nodes.end() &&
                           node->Command.Owner == owner->second;
                };
                if (!std::all_of(exported.Boundary.Entries.begin(),
                                 exported.Boundary.Entries.end(), ownsBoundary) ||
                    !std::all_of(exported.Boundary.Exits.begin(),
                                 exported.Boundary.Exits.end(), ownsBoundary)) {
                    continue;
                }
                if (match != nullptr) {
                    return Result<const CommandExport*>::Failure(
                        "world.command_port_ambiguous",
                        "More than one Command Port export matches the module generation.");
                }
                match = &exported;
            }
            if (match == nullptr) {
                return Result<const CommandExport*>::Failure(
                    "world.command_port_export_missing",
                    "An installed module did not export its required Command Port.");
            }
            return Result<const CommandExport*>::Success(match);
        };
        CommandPackageBuilder<SchedulerCommand> builder(
            commands.SourceHost, commands.SourceRevision);
        for (const auto& relation : world->CommandPortDependencies) {
            if (!bindings->contains(relation.ActivationModule)) continue;
            auto first = findExport(relation.FirstModule,
                                    relation.FirstPort);
            if (!first) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(first.GetError());
            }
            auto second = findExport(relation.SecondModule,
                                     relation.SecondPort);
            if (!second) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(second.GetError());
            }
            auto added = builder.DependsOn(
                second.Value()->Boundary, first.Value()->Boundary);
            if (!added) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(added.GetError());
            }
        }
        auto merged = builder.Merge(std::move(commands));
        if (!merged) {
            return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(merged.GetError());
        }
        commands = std::move(builder).Finish();
    }
    const auto validation = world == nullptr
                                ? RuntimePlanValidationMode::Inherit
                                : world->Validation == ValidationMode::Release
                                      ? RuntimePlanValidationMode::Release
                                      : world->Validation == ValidationMode::Debug
                                            ? RuntimePlanValidationMode::Debug
                                            : RuntimePlanValidationMode::Safe;
    std::vector<ModuleGenerationOwner> owners;
    owners.reserve(
        (world == nullptr ? 0 : world->InstalledModules.size()) +
        _staticModuleBindings.size());
    if (world != nullptr) {
        for (const auto& [module, owner] : world->InstalledModules) {
            static_cast<void>(module);
            owners.push_back(owner);
        }
    }
    for (const auto& [module, owner] : _staticModuleBindings) {
        static_cast<void>(module);
        owners.push_back(owner);
    }
    AppendCandidateControlOwners(owners, handle, view);
    auto publication = BuildPublicationMetadata(
        RuntimePlanUnitScopeKind::World, owners, commands, {}, handle);
    const auto fingerprint = MakePlanUnitFingerprint(
        id, revision, version, commands, validation, publication);
    return RuntimePlanUnit::Create(
        id,
        revision,
        fingerprint,
        version,
        scope,
        std::move(commands),
        validation,
        std::move(publication));
}

Result<std::shared_ptr<const RuntimePlanUnit>>
WorldManager::BuildWorldPlanUnit(WorldHandle handle) const {
    return BuildWorldPlanUnitImpl(handle, nullptr);
}

Result<std::shared_ptr<const RuntimePlanUnit>>
WorldManager::BuildWorldPlanUnitImpl(WorldHandle handle, const CandidateControlView* view) const {
    const auto* world = _worlds.Get(handle);
    if (world == nullptr || world->RootSystemHost == nullptr) {
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
            "world.plan_unit_source_missing",
            "A World plan unit requires an active WorldSystemHost.");
    }
    HostBuildContext context;
    if (view) view->Configure(context);
    auto commandSelection = context.SetOptionalCommandSelection(
        world->SelectedOptionalCommands);
    if (!commandSelection) {
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(commandSelection.GetError());
    }
    std::vector<ModuleGenerationOwner> capabilityProviders;
    capabilityProviders.reserve(
        world->InstalledModules.size() + _staticModuleBindings.size());
    for (const auto& [module, owner] : world->InstalledModules) {
        static_cast<void>(module);
        capabilityProviders.push_back(owner);
    }
    for (const auto& [module, owner] : _staticModuleBindings) {
        static_cast<void>(module);
        capabilityProviders.push_back(owner);
    }
    AppendCandidateControlOwners(capabilityProviders, handle, view);
    auto providerScope =
        context.SetCapabilityProviderScope(capabilityProviders);
    if (!providerScope) {
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(providerScope.GetError());
    }
    auto commands = _staticRoot.BuildPlanChild(
        *world->RootSystemHost, context);
    if (!commands) {
        EmitPlanBuildDiagnostics(_events, context, world->RootSystemHost->Id(), handle);
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(commands.GetError());
    }
    return BuildWorldPlanUnitImpl(handle, std::move(commands).Value(), view);
}
} // namespace tye
