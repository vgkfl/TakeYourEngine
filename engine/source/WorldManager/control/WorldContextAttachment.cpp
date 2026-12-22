#include "WorldManagerPrivate.hpp"

namespace tye {
Result<void> WorldManager::AttachLocalControl(
    WorldHandle world,
    OpaqueControlRequest request) {
    if (request.Descriptor.Scope != abi::ObjectScope::World) {
        return Result<void>::Failure(
            "world.control_scope_mismatch",
            "A World Control attachment requires a World-scoped descriptor.");
    }
    auto* record = _worlds.Get(world);
    if (record == nullptr) {
        return Result<void>::Failure(
            "world.invalid_handle",
            "Cannot attach an opaque Local to an inactive World.");
    }
    if (record->State == WorldState::Destroying) {
        return Result<void>::Failure(
            "world.destroying",
            "Cannot attach an opaque Local while the World is destroying.");
    }
    if (record->Locals.contains(request.Descriptor.Type)) {
        return Result<void>::Failure(
            "world.local_exists",
            "The registered module object type is already attached locally.");
    }
    const auto binding = record->InstalledModules.find(request.Owner.Module);
    if (binding != record->InstalledModules.end() &&
        binding->second != request.Owner) {
        return Result<void>::Failure(
            "world.local_generation_owner_mismatch",
            "A Local cannot be attached from a generation different from the World pin.");
    }
    auto revision = CheckWorldRevision(*record, false, true); if (!revision) return revision;
    auto registeredLocation = RegisterLocationObject(request.LocationConstruction);
    if (!registeredLocation) return registeredLocation;
    auto forgetLocation = [this, object = request.LocationConstruction](WorldManager*) noexcept { FinishLocationObjectRegistration(object); };
    std::unique_ptr<WorldManager, decltype(forgetLocation)> locationGuard(this, forgetLocation);
    auto codeLifetime = request.CodeLifetime;
    std::shared_ptr<DiagnosticBridge> diagnostics;
    std::shared_ptr<void> cAbiHostServices;
    auto valueResult = CreateOpaqueContextValue(
        request.Descriptor,
        request.Owner,
        request.Resources,
        _capabilities,
        ControlAccessApi(),
        {},
        nullptr,
        world,
        _events,
        std::move(request.CodeLifetime),
        &diagnostics,
        &cAbiHostServices,
        request.LocationConstruction);
    if (!valueResult) {
        return Result<void>::Failure(valueResult.GetError());
    }
    auto value = std::move(valueResult).Value();
    const abi::ControlBindContext context{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::ControlBindContext)),
        .World = world,
        .Scope = abi::ObjectScope::World,
        .Controls = ControlAccessApi(),
    };
    auto bound = BindControlEntry(
        request.Descriptor,
        value.get(),
        context,
        request.Owner,
        diagnostics.get(),
        CAbiObjectHostContextFrom(cAbiHostServices), request.LocationConstruction);
    if (!bound) {
        return bound;
    }
    if (request.LocationConstruction) return Result<void>::Failure(
        "world.location_publication_unavailable", "Location Bind completed; direct Attach cannot publish this object. Use a prepared candidate transaction.");
    auto preparedHost = PrepareControlHost(
        request.Descriptor,
        value,
        request.Owner,
        world,
        ScopeOf(world),
        std::move(codeLifetime),
        request.Resources,
        *record->RootSystemHost, cAbiHostServices, ControlAccessApi());
    if (!preparedHost) {
        return Result<void>::Failure(preparedHost.GetError());
    }
    try {
        record->Locals.emplace(
            request.Descriptor.Type,
            ContextEntry{
                request.Owner,
                request.Descriptor.Type,
                value,
                request.Descriptor,
                std::move(diagnostics),
                {},
                preparedHost.Value().OwnedHost,
                std::move(cAbiHostServices),
            });
    } catch (...) {
        if (preparedHost.Value().Host != nullptr) {
            preparedHost.Value().Host->CancelPreparedConnect(
                preparedHost.Value().Token);
        }
        return Result<void>::Failure(
            "world.control_install_allocation_failed",
            "Core could not retain a prepared local Control.");
    }
    if (preparedHost.Value().Host != nullptr &&
        !preparedHost.Value().Host->CommitPreparedConnect(
            preparedHost.Value().Token)) {
        std::terminate();
    }
    PublishAccessSession(record->Locals.at(request.Descriptor.Type).AbiHostServices);
    record->Locals.at(request.Descriptor.Type).GenerationMetadata = RetainGenerationPlanMetadata(request.Owner);
    record->CodeRevision = NextRevision(record->CodeRevision);
    return Result<void>::Success();
}

Result<void> WorldManager::AttachStaticControl(OpaqueControlRequest request) {
    if (request.Descriptor.Scope != abi::ObjectScope::Static) {
        return Result<void>::Failure(
            "world.control_scope_mismatch",
            "A Static Control attachment requires a Static-scoped descriptor.");
    }
    if (_statics.contains(request.Descriptor.Type)) {
        return Result<void>::Failure(
            "world.static_exists",
            "The registered module object type is already attached statically.");
    }
    const auto binding = _staticModuleBindings.find(request.Owner.Module);
    if (binding != _staticModuleBindings.end() &&
        binding->second != request.Owner) {
        return Result<void>::Failure(
            "world.static_generation_owner_mismatch",
            "A Static cannot be attached from a generation different from the Static pin.");
    }
    auto registeredLocation = RegisterLocationObject(request.LocationConstruction);
    if (!registeredLocation) return registeredLocation;
    auto forgetLocation = [this, object = request.LocationConstruction](WorldManager*) noexcept { FinishLocationObjectRegistration(object); };
    std::unique_ptr<WorldManager, decltype(forgetLocation)> locationGuard(this, forgetLocation);
    auto codeLifetime = request.CodeLifetime;
    std::shared_ptr<DiagnosticBridge> diagnostics;
    std::shared_ptr<void> cAbiHostServices;
    auto valueResult = CreateOpaqueContextValue(
        request.Descriptor,
        request.Owner,
        request.Resources,
        _capabilities,
        ControlAccessApi(),
        {},
        nullptr,
        {},
        _events,
        std::move(request.CodeLifetime),
        &diagnostics,
        &cAbiHostServices,
        request.LocationConstruction);
    if (!valueResult) {
        return Result<void>::Failure(valueResult.GetError());
    }
    auto value = std::move(valueResult).Value();
    const abi::ControlBindContext context{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::ControlBindContext)),
        .Scope = abi::ObjectScope::Static,
        .Controls = ControlAccessApi(),
    };
    auto bound = BindControlEntry(
        request.Descriptor,
        value.get(),
        context,
        request.Owner,
        diagnostics.get(),
        CAbiObjectHostContextFrom(cAbiHostServices), request.LocationConstruction);
    if (!bound) {
        return bound;
    }
    if (request.LocationConstruction) return Result<void>::Failure(
        "world.location_publication_unavailable", "Location Bind completed; direct Attach cannot publish this object. Use a prepared candidate transaction.");
    auto preparedHost = PrepareControlHost(
        request.Descriptor,
        value,
        request.Owner,
        {},
        {},
        std::move(codeLifetime),
        request.Resources,
        _staticRoot, cAbiHostServices, ControlAccessApi());
    if (!preparedHost) {
        return Result<void>::Failure(preparedHost.GetError());
    }
    try {
        _statics.emplace(
            request.Descriptor.Type,
            ContextEntry{
                request.Owner,
                request.Descriptor.Type,
                value,
                request.Descriptor,
                std::move(diagnostics),
                {},
                preparedHost.Value().OwnedHost,
                std::move(cAbiHostServices),
            });
    } catch (...) {
        if (preparedHost.Value().Host != nullptr) {
            preparedHost.Value().Host->CancelPreparedConnect(
                preparedHost.Value().Token);
        }
        return Result<void>::Failure(
            "world.control_install_allocation_failed",
            "Core could not retain a prepared static Control.");
    }
    if (preparedHost.Value().Host != nullptr &&
        !preparedHost.Value().Host->CommitPreparedConnect(
            preparedHost.Value().Token)) {
        std::terminate();
    }
    PublishAccessSession(_statics.at(request.Descriptor.Type).AbiHostServices);
    _statics.at(request.Descriptor.Type).GenerationMetadata = RetainGenerationPlanMetadata(request.Owner);
    return Result<void>::Success();
}

Result<void> WorldManager::AttachLocalSystem(
    WorldHandle world,
    OpaqueSystemRequest request) {
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->State == WorldState::Destroying) {
        return Result<void>::Failure(
            "world.invalid_system_world",
            "Cannot attach a dynamic System to an inactive or destroying World.");
    }
    if (record->Systems.contains(request.Descriptor.Type)) {
        return Result<void>::Failure(
            "world.system_exists",
            "The registered System type is already attached locally.");
    }
    const auto binding = record->InstalledModules.find(request.Owner.Module);
    if (binding != record->InstalledModules.end() &&
        binding->second != request.Owner) {
        return Result<void>::Failure(
            "world.system_generation_owner_mismatch",
            "A System cannot be attached from a generation different from the World pin.");
    }
    auto revision = CheckWorldRevision(*record, false, true); if (!revision) return revision;
    auto registeredLocation = RegisterLocationObject(request.LocationConstruction);
    if (!registeredLocation) return registeredLocation;
    auto forgetLocation = [this, object = request.LocationConstruction](WorldManager*) noexcept { FinishLocationObjectRegistration(object); };
    std::unique_ptr<WorldManager, decltype(forgetLocation)> locationGuard(this, forgetLocation);
    auto codeLifetime = request.CodeLifetime;
    std::shared_ptr<DiagnosticBridge> diagnostics;
    std::shared_ptr<void> cAbiHostServices;
    auto valueResult =
        CreateOpaqueContextValue(
            request.Descriptor,
            request.Owner,
            request.Resources,
            _capabilities,
            ControlAccessApi(),
            {},
            nullptr,
            world,
            _events,
            std::move(request.CodeLifetime),
            &diagnostics,
            &cAbiHostServices,
            request.LocationConstruction);
    if (!valueResult) {
        return Result<void>::Failure(valueResult.GetError());
    }
    auto value = std::move(valueResult).Value();
    const abi::SystemBindContext context{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::SystemBindContext)),
        .World = world,
        .Scope = abi::ObjectScope::World,
        .Controls = ControlAccessApi(),
    };
    auto bound = BindSystemEntry(
        request.Descriptor,
        value.get(),
        context,
        request.Owner,
        diagnostics.get(),
        CAbiObjectHostContextFrom(cAbiHostServices), request.LocationConstruction);
    if (!bound) return bound;
    if (request.LocationConstruction) return Result<void>::Failure(
        "world.location_publication_unavailable", "Location Bind completed; direct Attach cannot publish this object. Use a prepared candidate transaction.");
    std::shared_ptr<ISystemHost> ownedSystemHost;
    ISystemHost* host = nullptr;
    if (IsNativeCAbiDescriptor(request.Descriptor)) {
        auto created = CreateCAbiSystemHost(
            request.Descriptor.Plan,
            value,
            request.Owner,
            world,
            codeLifetime,
            request.Resources, {}, {}, AccessSessionFrom(cAbiHostServices), ControlAccessApi());
        if (!created) {
            return Result<void>::Failure(created.GetError());
        }
        ownedSystemHost = std::move(created).Value();
        host = ownedSystemHost.get();
        if (host != nullptr) {
            auto scoped = host->SetPrimaryScope(ScopeOf(world));
            if (!scoped) return scoped;
        }
    } else if (request.Descriptor.GetSystemHost != nullptr) {
        host = request.Descriptor.GetSystemHost(value.get());
        if (host != nullptr) host->SetCodeLifetime(codeLifetime);
    }
    SystemHostConnectionToken connection;
    if (host != nullptr) {
        auto prepared = host->PrepareConnect(
            *record->RootSystemHost,
            BoundaryContract::ScopedServices());
        if (!prepared) return Result<void>::Failure(prepared.GetError());
        connection = std::move(prepared).Value();
    }
    record->Systems.emplace(
        request.Descriptor.Type,
        SystemContextEntry{
            request.Owner,
            request.Descriptor.Type,
            value,
            request.Descriptor,
            std::move(diagnostics),
            {},
            ownedSystemHost,
            std::move(cAbiHostServices),
        });
    if (host != nullptr && !host->CommitPreparedConnect(connection)) std::terminate();
    PublishAccessSession(record->Systems.at(request.Descriptor.Type).AbiHostServices);
    record->Systems.at(request.Descriptor.Type).GenerationMetadata = RetainGenerationPlanMetadata(request.Owner);
    record->CodeRevision = NextRevision(record->CodeRevision);
    return Result<void>::Success();
}

Result<void> WorldManager::AttachStaticSystem(OpaqueSystemRequest request) {
    if (_staticSystems.contains(request.Descriptor.Type)) {
        return Result<void>::Failure(
            "world.static_system_exists",
            "The registered System type is already attached statically.");
    }
    const auto binding = _staticModuleBindings.find(request.Owner.Module);
    if (binding != _staticModuleBindings.end() &&
        binding->second != request.Owner) {
        return Result<void>::Failure(
            "world.static_generation_owner_mismatch",
            "A Static System cannot be attached from a generation different from the Static pin.");
    }
    auto registeredLocation = RegisterLocationObject(request.LocationConstruction);
    if (!registeredLocation) return registeredLocation;
    auto forgetLocation = [this, object = request.LocationConstruction](WorldManager*) noexcept { FinishLocationObjectRegistration(object); };
    std::unique_ptr<WorldManager, decltype(forgetLocation)> locationGuard(this, forgetLocation);
    auto codeLifetime = request.CodeLifetime;
    std::shared_ptr<DiagnosticBridge> diagnostics;
    std::shared_ptr<void> cAbiHostServices;
    auto valueResult =
        CreateOpaqueContextValue(
            request.Descriptor,
            request.Owner,
            request.Resources,
            _capabilities,
            ControlAccessApi(),
            {},
            nullptr,
            {},
            _events,
            std::move(request.CodeLifetime),
            &diagnostics,
            &cAbiHostServices,
            request.LocationConstruction);
    if (!valueResult) {
        return Result<void>::Failure(valueResult.GetError());
    }
    auto value = std::move(valueResult).Value();
    const abi::SystemBindContext context{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::SystemBindContext)),
        .Scope = abi::ObjectScope::Static,
        .Controls = ControlAccessApi(),
    };
    auto bound = BindSystemEntry(
        request.Descriptor,
        value.get(),
        context,
        request.Owner,
        diagnostics.get(),
        CAbiObjectHostContextFrom(cAbiHostServices), request.LocationConstruction);
    if (!bound) return bound;
    if (request.LocationConstruction) return Result<void>::Failure(
        "world.location_publication_unavailable", "Location Bind completed; direct Attach cannot publish this object. Use a prepared candidate transaction.");
    std::shared_ptr<ISystemHost> ownedSystemHost;
    ISystemHost* host = nullptr;
    if (IsNativeCAbiDescriptor(request.Descriptor)) {
        auto created = CreateCAbiSystemHost(
            request.Descriptor.Plan,
            value,
            request.Owner,
            {},
            codeLifetime,
            request.Resources, {}, {}, AccessSessionFrom(cAbiHostServices), ControlAccessApi());
        if (!created) {
            return Result<void>::Failure(created.GetError());
        }
        ownedSystemHost = std::move(created).Value();
        host = ownedSystemHost.get();
    } else if (request.Descriptor.GetSystemHost != nullptr) {
        host = request.Descriptor.GetSystemHost(value.get());
        if (host != nullptr) host->SetCodeLifetime(codeLifetime);
    }
    SystemHostConnectionToken connection;
    if (host != nullptr) {
        auto prepared = host->PrepareConnect(
            _staticRoot,
            BoundaryContract::ScopedServices());
        if (!prepared) return Result<void>::Failure(prepared.GetError());
        connection = std::move(prepared).Value();
    }
    _staticSystems.emplace(
        request.Descriptor.Type,
        SystemContextEntry{
            request.Owner,
            request.Descriptor.Type,
            value,
            request.Descriptor,
            std::move(diagnostics),
            {},
            ownedSystemHost,
            std::move(cAbiHostServices),
        });
    if (host != nullptr && !host->CommitPreparedConnect(connection)) std::terminate();
    PublishAccessSession(_staticSystems.at(request.Descriptor.Type).AbiHostServices);
    _staticSystems.at(request.Descriptor.Type).GenerationMetadata = RetainGenerationPlanMetadata(request.Owner);
    return Result<void>::Success();
}

void* WorldManager::GetLocalOpaque(
    WorldHandle world,
    TypeId type) noexcept {
    auto* record = _worlds.Get(world);
    if (record == nullptr) {
        return nullptr;
    }
    const auto iterator = record->Locals.find(type);
    return iterator == record->Locals.end()
               ? nullptr
               : iterator->second.Value.get();
}

const void* WorldManager::GetLocalOpaque(
    WorldHandle world,
    TypeId type) const noexcept {
    const auto* record = _worlds.Get(world);
    if (record == nullptr) {
        return nullptr;
    }
    const auto iterator = record->Locals.find(type);
    return iterator == record->Locals.end()
               ? nullptr
               : iterator->second.Value.get();
}

void* WorldManager::GetStaticOpaque(TypeId type) noexcept {
    const auto iterator = _statics.find(type);
    return iterator == _statics.end() ? nullptr : iterator->second.Value.get();
}

const void* WorldManager::GetStaticOpaque(TypeId type) const noexcept {
    const auto iterator = _statics.find(type);
    return iterator == _statics.end() ? nullptr : iterator->second.Value.get();
}

void* WorldManager::GetLocalSystemOpaque(
    WorldHandle world,
    TypeId type) noexcept {
    auto* record = _worlds.Get(world);
    if (record == nullptr) {
        return nullptr;
    }
    const auto iterator = record->Systems.find(type);
    return iterator == record->Systems.end()
               ? nullptr
               : iterator->second.Value.get();
}

const void* WorldManager::GetLocalSystemOpaque(
    WorldHandle world,
    TypeId type) const noexcept {
    const auto* record = _worlds.Get(world);
    if (record == nullptr) {
        return nullptr;
    }
    const auto iterator = record->Systems.find(type);
    return iterator == record->Systems.end()
               ? nullptr
               : iterator->second.Value.get();
}

void* WorldManager::GetStaticSystemOpaque(TypeId type) noexcept {
    const auto iterator = _staticSystems.find(type);
    return iterator == _staticSystems.end()
               ? nullptr
               : iterator->second.Value.get();
}

const void* WorldManager::GetStaticSystemOpaque(
    TypeId type) const noexcept {
    const auto iterator = _staticSystems.find(type);
    return iterator == _staticSystems.end()
               ? nullptr
               : iterator->second.Value.get();
}
} // namespace tye
