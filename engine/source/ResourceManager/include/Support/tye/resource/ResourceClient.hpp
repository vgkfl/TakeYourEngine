#ifndef TYE_RESOURCE_RESOURCE_CLIENT_HPP
#define TYE_RESOURCE_RESOURCE_CLIENT_HPP

#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/HostSynchronization.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>

namespace tye::abi {

template <typename T>
[[nodiscard]] constexpr ResourceIdentity ToResourceIdentity(
    Handle<T> handle) noexcept {
    return {handle.Index, handle.Generation};
}

template <typename T>
[[nodiscard]] constexpr Handle<T> ToResourceHandle(
    ResourceIdentity handle) noexcept {
    return {handle.Index, handle.Generation};
}

template <typename T>
std::uint32_t AllocateResource(
    const ResourceHostApi& resources,
    Handle<T>& outHandle,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    outHandle = {};
    if (resources.StructSize < sizeof(ResourceHostApi) ||
        resources.Allocate == nullptr) {
        return 0;
    }
    ResourceIdentity identity;
    if (resources.Allocate(
            resources.Context,
            StableTypeIdOf<T>(),
            &identity,
            outError) == 0) {
        return 0;
    }
    outHandle = ToResourceHandle<T>(identity);
    return 1;
}

template <typename T>
std::uint32_t ReleaseResource(
    const ResourceHostApi& resources,
    Handle<T> handle,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    return resources.Release == nullptr
               ? 0u
               : resources.Release(
                     resources.Context,
                     StableTypeIdOf<T>(),
                     ToResourceIdentity(handle),
                     outError);
}

template <typename T>
std::uint32_t RetainResourceForReload(
    const ResourceHostApi& resources,
    Handle<T> handle,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    return resources.RetainForReload == nullptr
               ? 0u
               : resources.RetainForReload(
                     resources.Context,
                     StableTypeIdOf<T>(),
                     ToResourceIdentity(handle),
                     outError);
}

template <typename T>
std::uint32_t PrepareResourceBinding(
    const ResourceHostApi& resources,
    Handle<T> handle,
    std::uint64_t token,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    return resources.PrepareBinding == nullptr
               ? 0u
               : resources.PrepareBinding(
                     resources.Context,
                     StableTypeIdOf<T>(),
                     ToResourceIdentity(handle),
                     token,
                     outError);
}

template <typename T>
std::uint32_t CommitResourceBinding(
    const ResourceHostApi& resources,
    Handle<T> handle,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    return resources.CommitBinding == nullptr
               ? 0u
               : resources.CommitBinding(
                     resources.Context,
                     StableTypeIdOf<T>(),
                     ToResourceIdentity(handle),
                     outError);
}

template <typename T>
std::uint32_t RollbackResourceBinding(
    const ResourceHostApi& resources,
    Handle<T> handle,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    return resources.RollbackBinding == nullptr
               ? 0u
               : resources.RollbackBinding(
                     resources.Context,
                     StableTypeIdOf<T>(),
                     ToResourceIdentity(handle),
                     outError);
}

template <typename T>
[[nodiscard]] bool IsResourceActive(
    const ResourceHostApi& resources,
    Handle<T> handle) noexcept {
    static_assert(HasStableTypeId<T>);
    return resources.IsActive != nullptr &&
           resources.IsActive(
               resources.Context,
               StableTypeIdOf<T>(),
               ToResourceIdentity(handle)) != 0;
}

template <typename T>
std::uint32_t GetResourceRevision(
    const ResourceHostApi& resources,
    Handle<T> handle,
    std::uint64_t& outRevision,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    outRevision = 0;
    return resources.GetRevision == nullptr
               ? 0u
               : resources.GetRevision(
                     resources.Context,
                     StableTypeIdOf<T>(),
                     ToResourceIdentity(handle),
                     &outRevision,
                     outError);
}

template <typename T>
std::uint32_t ReadResourceBinding(
    const ResourceHostApi& resources,
    Handle<T> handle,
    ResourceBindingView& outBinding,
    ModuleError* outError = nullptr) noexcept {
    static_assert(HasStableTypeId<T>);
    outBinding = {};
    return resources.ReadBinding == nullptr
               ? 0u
               : resources.ReadBinding(
                     resources.Context,
                     StableTypeIdOf<T>(),
                     ToResourceIdentity(handle),
                     &outBinding,
                     outError);
}

}  // namespace tye::abi

namespace tye {

namespace detail {

class ResourceHostLifetimeRegistry final {
public:
    static bool Register(
        void* context,
        const std::shared_ptr<const void>& lifetime) noexcept {
        if (context == nullptr || lifetime == nullptr) return false;
        try {
            auto lock = LockSystemHostMutex(Mutex());
            Entries()[context] = lifetime;
            return true;
        } catch (...) {
            return false;
        }
    }

    static std::shared_ptr<const void> Acquire(void* context) noexcept {
        if (context == nullptr) return {};
        try {
            auto lock = LockSystemHostMutex(Mutex());
            const auto found = Entries().find(context);
            if (found == Entries().end()) return {};
            auto lifetime = found->second.lock();
            if (lifetime == nullptr) Entries().erase(found);
            return lifetime;
        } catch (...) {
            return {};
        }
    }

    static void Unregister(void* context) noexcept {
        if (context == nullptr) return;
        try {
            auto lock = LockSystemHostMutex(Mutex());
            Entries().erase(context);
        } catch (...) {
        }
    }

private:
    static std::mutex& Mutex() noexcept {
        static std::mutex value;
        return value;
    }

    static std::unordered_map<void*, std::weak_ptr<const void>>& Entries()
        noexcept {
        static std::unordered_map<void*, std::weak_ptr<const void>> value;
        return value;
    }
};

}  // namespace detail

template <> struct CommandAccessTraits<abi::ResourceHostApi> final {
    template<class T> static Result<ResourceLeaseBinding<const T>> BindRead(
        CommandBindContext& context, const abi::ResourceHostApi& resources, Handle<T> handle) {
        return Bind<const T>(context, resources, handle);
    }
    template<class T> static Result<ResourceLeaseBinding<const T>> BindRead(
        CommandBindContext& context, const abi::ResourceHostApi& resources, ReadOnlyHandle<T> handle) {
        return Bind<const T>(context, resources, Handle<T>{handle.Index, handle.Generation});
    }
    template<class T> static Result<ResourceLeaseBinding<T>> BindWrite(
        CommandBindContext& context, const abi::ResourceHostApi& resources, Handle<T> handle) {
        return Bind<T>(context, resources, handle);
    }
private:
    template<TypedResourcePayload T> static Result<ResourceLeaseBinding<T>> Bind(
        CommandBindContext& context, const abi::ResourceHostApi& resources, Handle<std::remove_const_t<T>> handle) {
        using V = std::remove_const_t<T>;
        if (!handle.IsValid() || !resources.Leases.ProviderIdentity)
            return Result<ResourceLeaseBinding<T>>::Failure("resource.lease_context_unavailable", "Resource identity/provider is unavailable.");
        auto api = detail::QueryAccessTable<TyeResourceBindingHostV1>(context._resourceLoads,
            TYE_RESOURCE_BINDING_INTERFACE_ID, TYE_RESOURCE_BINDING_CONTRACT_HASH);
        if (!api) return Result<ResourceLeaseBinding<T>>::Failure(api.GetError());
        if (!api.Value().Declare)
            return Result<ResourceLeaseBinding<T>>::Failure("resource.binding_contract_invalid", "Missing typed declaration operation.");
        TyeResourceBindingRequestV1 request{}; request.StructSize = sizeof(request);
        request.Mode = std::is_const_v<T> ? TYE_ABI_ACCESS_READ : TYE_ABI_ACCESS_WRITE;
        request.Provider = resources.Leases.ProviderIdentity; request.StableType = StableTypeIdOf<V>();
        request.Resource = {handle.Index, handle.Generation};
        request.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
        request.VersionPolicy = TYE_RESOURCE_VERSION_CAPTURE;
        request.NativeType = resource_detail::NativeTypeToken<V>();
        request.PayloadSize = sizeof(V); request.PayloadAlignment = alignof(V);
        TyeAccessGrant grant{}; TyeAbiModuleError error{};
        if (!api.Value().Declare(api.Value().Header.Context, &request, &grant, &error)) {
            auto e = detail::ResourceLoadError(error); return Result<ResourceLeaseBinding<T>>::Failure(e);
        }
        if (!grant.Provider || !grant.Generation)
            return Result<ResourceLeaseBinding<T>>::Failure("resource.binding_contract_invalid", "Missing full-object Resource grant.");
        return Result<ResourceLeaseBinding<T>>::Success(ResourceLeaseBinding<T>(grant, handle, context.Command()));
    }
};

template<TypedResourcePayload T> struct CommandAccessTokenTraits<ResourceLeaseBinding<T>> final {
    static Result<ResourceLease<T>> Read(CommandRunContext& context, ResourceLeaseBinding<T>& binding) {
        if constexpr (!std::is_const_v<T>)
            return Result<ResourceLease<T>>::Failure("resource.lease_access_mismatch", "Use the Binding's declared access mode.");
        return Borrow(context, binding);
    }
    static Result<ResourceLease<T>> Write(CommandRunContext& context, ResourceLeaseBinding<T>& binding) {
        if constexpr (std::is_const_v<T>)
            return Result<ResourceLease<T>>::Failure("resource.lease_access_mismatch", "A read Binding cannot provide mutable access.");
        return Borrow(context, binding);
    }
private:
    static Result<ResourceLease<T>> Borrow(CommandRunContext& context, const ResourceLeaseBinding<T>& binding) {
        if (!binding.IsValid() || binding._command != context.Command() || !context.Execution().IsValid())
            return Result<ResourceLease<T>>::Failure("resource.lease_context_mismatch", "Binding belongs to another Command.");
        if (!context._nativeCallback) {
            try { context._nativeCallback = std::make_shared<unsigned char>(0); }
            catch (...) { return Result<ResourceLease<T>>::Failure("resource.callback_allocation_failed", "Cannot track callback lifetime."); }
        }
        return ResourceLease<T>::Borrow(context._resourceLoads, context._nativeCallback, binding);
    }
};

}  // namespace tye

#endif  // TYE_RESOURCE_RESOURCE_CLIENT_HPP
