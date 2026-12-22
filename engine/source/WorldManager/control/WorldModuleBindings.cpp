#include "WorldManagerPrivate.hpp"

namespace tye {
Result<void> WorldManager::CheckWorldRevision(const World& world, bool binding, bool code) const noexcept {
    if (!CanAddRevision(world.BindingRevision, binding) || !CanAddRevision(world.CodeRevision, code))
        return Result<void>::Failure("world.revision_exhausted", "The World revision space is exhausted.");
    const auto bindings = world.BindingRevision + std::uint64_t(binding);
    if (!CanAddRevision(bindings, _staticRoot.CheckPointRevision()))
        return Result<void>::Failure("world.revision_exhausted", "The World composite binding revision is exhausted.");
    return Result<void>::Success();
}
Result<void> WorldManager::InstallModuleBinding(
    WorldHandle world,
    ModuleHandle module) {
    return InstallModuleBinding(
        world, ModuleGenerationOwner{module, module.IsValid() ? 1u : 0u});
}

Result<void> WorldManager::InstallModuleBinding(
    WorldHandle world,
    ModuleGenerationOwner owner) {
    if (!owner.IsValid()) return Result<void>::Failure("world.generation_plan_owner_invalid",
        "Generation publication metadata requires an exact module owner.");
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->State == WorldState::Destroying ||
        !owner.IsValid()) {
        return Result<void>::Failure(
            "world.invalid_module_binding",
            "A module binding requires an active World and exact module generation owner.");
    }
    const auto existing = record->InstalledModules.find(owner.Module);
    if (existing != record->InstalledModules.end() &&
        existing->second != owner) {
        return Result<void>::Failure(
            "world.module_generation_binding_conflict",
            "A World cannot directly replace an installed module generation.");
    }
    if (existing == record->InstalledModules.end()) {
        auto revision = CheckWorldRevision(*record, true, true); if (!revision) return revision;
    }
    auto metadata = RegisterGenerationPlanMetadata(owner, nullptr);
    if (!metadata) return Result<void>::Failure(metadata.GetError());
    const bool inserted = record->InstalledModules.emplace(owner.Module, owner).second;
    try {
        record->InstalledModuleLifetimes[owner.Module].Metadata = metadata.Value();
    } catch (...) {
        if (inserted) record->InstalledModules.erase(owner.Module);
        return Result<void>::Failure("world.module_generation_lifetime_allocation_failed",
            "Core could not retain the installed World generation lifetime.");
    }
    if (inserted) {
        record->BindingRevision = NextRevision(record->BindingRevision);
        record->CodeRevision = NextRevision(record->CodeRevision);
    }
    return Result<void>::Success();
}

Result<void> WorldManager::InstallModuleBinding(
    WorldHandle world,
    ModuleGenerationOwner owner,
    const ModuleDescriptorSnapshot& descriptor) {
    return InstallModuleBinding(world, owner, descriptor, {});
}

Result<void> WorldManager::InstallModuleBinding(
    WorldHandle world,
    ModuleGenerationOwner owner,
    const ModuleDescriptorSnapshot& descriptor,
    std::shared_ptr<const void> codeLifetime) {
    if (!owner.IsValid()) return Result<void>::Failure("world.generation_plan_owner_invalid",
        "Generation publication metadata requires an exact module owner.");
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->State == WorldState::Destroying ||
        !owner.IsValid()) {
        return Result<void>::Failure(
            "world.invalid_module_binding",
            "A module binding requires an active World and exact module generation owner.");
    }
    const auto existing = record->InstalledModules.find(owner.Module);
    if (existing != record->InstalledModules.end() &&
        existing->second != owner) {
        return Result<void>::Failure(
            "world.module_generation_binding_conflict",
            "A World cannot directly replace an installed module generation.");
    }
    if (existing == record->InstalledModules.end()) {
        auto revision = CheckWorldRevision(*record, true, true); if (!revision) return revision;
    }
    auto metadata = RegisterGenerationPlanMetadata(owner, &descriptor, codeLifetime);
    if (!metadata) return Result<void>::Failure(metadata.GetError());
    const auto inserted =
        record->InstalledModules.emplace(owner.Module, owner).second;
    try {
        auto& lifetime = record->InstalledModuleLifetimes[owner.Module];
        lifetime.Metadata = metadata.Value();
        if (codeLifetime) lifetime.Code = std::move(codeLifetime);
    } catch (...) {
        if (inserted) record->InstalledModules.erase(owner.Module);
        return Result<void>::Failure(
            "world.module_generation_lifetime_allocation_failed",
            "Core could not retain the installed World generation lifetime.");
    }
    if (inserted) {
        record->BindingRevision = NextRevision(record->BindingRevision);
        record->CodeRevision = NextRevision(record->CodeRevision);
    }
    return Result<void>::Success();
}

bool WorldManager::HasModuleBinding(
    WorldHandle world,
    ModuleHandle module) const noexcept {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    const auto* record = _worlds.Get(world);
    return record != nullptr && record->InstalledModules.contains(module);
}

bool WorldManager::HasModuleBinding(
    WorldHandle world,
    ModuleGenerationOwner owner) const noexcept {
    return ModuleBindingOwner(world, owner.Module) == owner;
}

bool WorldManager::HasModuleBindingInAnyWorld(ModuleHandle module) const noexcept {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    bool installed = false;
    _worlds.ForEach([&](WorldHandle, const World& world) {
        installed |= world.InstalledModules.contains(module);
    });
    return installed;
}

ModuleGenerationOwner WorldManager::ModuleBindingOwner(
    WorldHandle world,
    ModuleHandle module) const noexcept {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    const auto* record = _worlds.Get(world);
    if (record == nullptr) {
        return {};
    }
    const auto iterator = record->InstalledModules.find(module);
    return iterator == record->InstalledModules.end()
               ? ModuleGenerationOwner{}
               : iterator->second;
}

bool WorldManager::RemoveModuleBinding(
    WorldHandle world,
    ModuleHandle module) noexcept {
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->InstalledModules.erase(module) == 0) {
        return false;
    }
    record->InstalledModuleLifetimes.erase(module);
    record->BindingRevision = NextRevision(record->BindingRevision);
    PruneGenerationPlanMetadata();
    return true;
}

Result<void> WorldManager::InstallStaticModuleBinding(ModuleHandle module) {
    return InstallStaticModuleBinding(
        ModuleGenerationOwner{module, module.IsValid() ? 1u : 0u});
}

Result<void> WorldManager::InstallStaticModuleBinding(
    ModuleGenerationOwner owner) {
    if (!owner.IsValid()) {
        return Result<void>::Failure(
            "world.generation_plan_owner_invalid",
            "Generation publication metadata requires an exact module owner.");
    }
    const auto existing = _staticModuleBindings.find(owner.Module);
    if (existing != _staticModuleBindings.end() &&
        existing->second != owner) {
        return Result<void>::Failure(
            "world.static_module_generation_binding_conflict",
            "Static scope cannot directly replace an installed module generation.");
    }
    auto metadata = RegisterGenerationPlanMetadata(owner, nullptr);
    if (!metadata) return Result<void>::Failure(metadata.GetError());
    const bool inserted = _staticModuleBindings.emplace(owner.Module, owner).second;
    try {
        _staticModuleLifetimes[owner.Module].Metadata = metadata.Value();
    } catch (...) {
        if (inserted) _staticModuleBindings.erase(owner.Module);
        return Result<void>::Failure("world.static_generation_lifetime_allocation_failed",
            "Core could not retain the installed Static generation lifetime.");
    }
    return Result<void>::Success();
}

Result<void> WorldManager::InstallStaticModuleBinding(
    ModuleGenerationOwner owner,
    const ModuleDescriptorSnapshot& descriptor) {
    return InstallStaticModuleBinding(owner, descriptor, {});
}

Result<void> WorldManager::InstallStaticModuleBinding(
    ModuleGenerationOwner owner,
    const ModuleDescriptorSnapshot& descriptor,
    std::shared_ptr<const void> codeLifetime) {
    if (!owner.IsValid()) {
        return Result<void>::Failure(
            "world.generation_plan_owner_invalid",
            "Generation publication metadata requires an exact module owner.");
    }
    const auto existing = _staticModuleBindings.find(owner.Module);
    if (existing != _staticModuleBindings.end() &&
        existing->second != owner) {
        return Result<void>::Failure(
            "world.static_module_generation_binding_conflict",
            "Static scope cannot directly replace an installed module generation.");
    }
    auto metadata = RegisterGenerationPlanMetadata(owner, &descriptor, codeLifetime);
    if (!metadata) return Result<void>::Failure(metadata.GetError());
    const auto inserted =
        _staticModuleBindings.emplace(owner.Module, owner).second;
    try {
        auto& lifetime = _staticModuleLifetimes[owner.Module];
        lifetime.Metadata = metadata.Value();
        if (codeLifetime) lifetime.Code = std::move(codeLifetime);
    } catch (...) {
        if (inserted) _staticModuleBindings.erase(owner.Module);
        return Result<void>::Failure(
            "world.static_generation_lifetime_allocation_failed",
            "Core could not retain the installed Static generation lifetime.");
    }
    return Result<void>::Success();
}

bool WorldManager::HasStaticModuleBinding(ModuleHandle module) const noexcept {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    return _staticModuleBindings.contains(module);
}

bool WorldManager::HasStaticModuleBinding(
    ModuleGenerationOwner owner) const noexcept {
    return StaticModuleBindingOwner(owner.Module) == owner;
}

ModuleGenerationOwner WorldManager::StaticModuleBindingOwner(
    ModuleHandle module) const noexcept {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    const auto iterator = _staticModuleBindings.find(module);
    return iterator == _staticModuleBindings.end()
               ? ModuleGenerationOwner{}
               : iterator->second;
}

bool WorldManager::HasActiveControlCredentials(
    ModuleGenerationOwner owner,const WorldChangeCandidate* retiring) const noexcept {
    if (!owner.IsValid()) return false;
    const auto* candidate=retiring && retiring->_state && retiring->_state->Manager==this &&
        retiring->_state->Change==WorldChangeCandidate::State::Kind::Replacement && retiring->_state->PreviousOwner==owner &&
        retiring->_state->Preflighted && retiring->_state->CandidatePlanBuilt &&
        HasPreparedInstanceQuiescence(retiring->_state->ObjectQuiesce)?retiring->_state.get():nullptr;
    std::scoped_lock lock(_controlAccessMutex);
    return std::any_of(
        _controlTokens.begin(),
        _controlTokens.end(),
        [owner,candidate](const auto& entry) {
            const auto& credential=entry.second;
            if(credential.Kind!=ControlTokenKind::Binding || credential.ProviderOwner!=owner)return false;
            if (candidate && !candidate->OwnerWideQuiescence &&
                credential.ProviderWorld.IsValid() &&
                credential.ProviderWorld != candidate->ObjectQuiesce.World()) return false;
            if(candidate && credential.CommandBound){
                const auto& commands=candidate->RetiringCommands;
                const auto found=std::lower_bound(commands.begin(),commands.end(),credential.CallerCommand,
                    [](const auto& command,const auto& id){return std::tie(command.Id.Host,command.Id.Slot,command.Id.Generation)<std::tie(id.Host,id.Slot,id.Generation);});
                if(found!=commands.end() && found->Id==credential.CallerCommand && found->Owner==credential.CallerOwner && found->World==credential.CallerWorld)return false;
            }
            return true;
        });
}

bool WorldManager::RemoveStaticModuleBinding(ModuleHandle module) noexcept {
    const auto removed = _staticModuleBindings.erase(module) != 0;
    if (removed) _staticModuleLifetimes.erase(module);
    PruneGenerationPlanMetadata();
    return removed;
}

std::size_t WorldManager::RemoveModuleBindingsOwnedBy(
    ModuleHandle module) noexcept {
    std::size_t removed = _staticModuleBindings.erase(module);
    if (removed != 0) _staticModuleLifetimes.erase(module);
    _worlds.ForEach([&](WorldHandle, World& world) {
        if (world.InstalledModules.erase(module) != 0) {
            world.InstalledModuleLifetimes.erase(module);
            world.BindingRevision = NextRevision(world.BindingRevision);
            ++removed;
        }
    });
    PruneGenerationPlanMetadata();
    return removed;
}

bool WorldManager::IsActive(WorldHandle handle) const noexcept {
    return _worlds.IsActive(handle);
}

bool WorldManager::IsRunnable(WorldHandle handle) const noexcept {
    const auto* world = _worlds.Get(handle);
    return world != nullptr && world->State == WorldState::Running;
}

SchedulerScopeId WorldManager::ScopeOf(WorldHandle handle) const noexcept {
    if (!handle.IsValid()) {
        return {};
    }
    const auto object =
        (static_cast<std::uint64_t>(handle.Index) << 32u) |
        static_cast<std::uint64_t>(handle.Generation);
    return SchedulerScopeId{
        WorldSchedulerScopeDomain,
        _scopeProviderId,
        object,
    };
}

PlanUnitId WorldManager::PlanUnitOf(WorldHandle handle) const noexcept {
    if (!handle.IsValid()) {
        return {};
    }
    const auto object =
        (static_cast<std::uint64_t>(handle.Index) << 32u) |
        static_cast<std::uint64_t>(handle.Generation);
    return PlanUnitId{
        WorldRuntimePlanUnitDomain,
        _scopeProviderId,
        object,
    };
}

PlanUnitId WorldManager::StaticPlanUnitOf(
    ModuleHandle module) const noexcept {
    if (!module.IsValid()) {
        return {};
    }
    const auto object =
        (static_cast<std::uint64_t>(module.Index) << 32u) |
        static_cast<std::uint64_t>(module.Generation);
    return PlanUnitId{
        StaticRuntimePlanUnitDomain,
        _scopeProviderId,
        object,
    };
}

PlanUnitId WorldManager::StaticRootPlanUnit() const noexcept {
    return PlanUnitId{
        StaticRootRuntimePlanUnitDomain,
        _scopeProviderId,
        1,
    };
}

ExecutionPlanVersion WorldManager::PlanVersionOf(
    WorldHandle handle) const noexcept {
    const auto* world = _worlds.Get(handle);
    if (world == nullptr) {
        return {};
    }
    return ExecutionPlanVersion{
        world->RootSystemHost == nullptr
            ? 0
            : world->RootSystemHost->Revision(),
        CheckedRevisionAdd(world->BindingRevision, _staticRoot.CheckPointRevision()),
        world->CodeRevision,
    };
}
} // namespace tye
