#ifndef TYE_RESOURCE_LOAD_HPP
#define TYE_RESOURCE_LOAD_HPP

#include <algorithm>
#include <string>
#include <string_view>
#include <memory>
#include <stdexcept>
#include <utility>
#include <type_traits>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/ReadOnlyHandle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceLoadCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceNativeCApi.h>
#include <ResourceManager/include/Support/tye/resource/NativeResourceTypeToken.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>

namespace tye {
class CommandBindContext;
class CommandRunContext;
template<class> struct CommandAccessTokenTraits;

// A typed declaration identifies this scope's acquisition, never the final
// resource. It grants no native pointer access and performs no implicit load.
template<class T> class ResourceLoadDeclaration final {
public:
    ResourceLoadDeclaration() noexcept = default;
private:
    friend class CommandBindContext;
    friend class CommandRunContext;
    template<class> friend struct CommandAccessTokenTraits;
    explicit ResourceLoadDeclaration(TyeAbiOpaqueHandle token) noexcept : _token(token) {}
    TyeAbiOpaqueHandle _token{};
};
template<class T> class ResourceReadOnlyLoadDeclaration final {
public:
    ResourceReadOnlyLoadDeclaration() noexcept = default;
private:
    friend class CommandBindContext;
    friend class CommandRunContext;
    template<class> friend struct CommandAccessTokenTraits;
    explicit ResourceReadOnlyLoadDeclaration(TyeAbiOpaqueHandle token) noexcept : _token(token) {}
    TyeAbiOpaqueHandle _token{};
};
template<class T> class ResourcePreparedReadBinding final {
public:
    ResourcePreparedReadBinding() noexcept = default;
private:
    friend class CommandBindContext;
    friend class CommandRunContext;
    template<class> friend struct CommandAccessTokenTraits;
    explicit ResourcePreparedReadBinding(TyeAbiOpaqueHandle token) noexcept : _token(token) {}
    TyeAbiOpaqueHandle _token{};
};
template<class T> class ResourcePreparedWriteBinding final {
public:
    ResourcePreparedWriteBinding() noexcept = default;
private:
    friend class CommandBindContext;
    friend class CommandRunContext;
    template<class> friend struct CommandAccessTokenTraits;
    explicit ResourcePreparedWriteBinding(TyeAbiOpaqueHandle token) noexcept : _token(token) {}
    TyeAbiOpaqueHandle _token{};
};

namespace detail {
inline Error ResourceLoadError(const TyeAbiModuleError& error) noexcept {
    return Error::FromBuffers(error.Code, error.Message, "resource.load_rejected",
        "The Host rejected the resource operation.");
}
inline Result<TyeAbiResourceNativeHostV1> QueryResourceNative(const TyeAbiHostExtensionQueryApi& query) {
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request); request.MinimumVersion = TYE_ABI_RESOURCE_NATIVE_VERSION;
    request.MinimumStructSize = sizeof(TyeAbiResourceNativeHostV1); request.Scope = query.Scope;
    request.InterfaceId = TYE_ABI_RESOURCE_NATIVE_ID; request.ContractHash = TYE_ABI_RESOURCE_NATIVE_HASH;
    TyeAbiResourceNativeHostV1 api{}; TyeAbiModuleError error{};
    if (!query.Context || !query.QueryExtension || !query.QueryExtension(query.Context, &request, &api, sizeof(api), &error)) {
        auto failure = ResourceLoadError(error);
        return Result<TyeAbiResourceNativeHostV1>::Failure(failure);
    }
    if (api.StructSize < sizeof(api) || api.InterfaceVersion != TYE_ABI_RESOURCE_NATIVE_VERSION ||
        api.InterfaceId != request.InterfaceId || api.ContractHash != request.ContractHash || api.Scope != query.Scope ||
        api.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK || !api.Context || !api.Declare || !api.Borrow || !api.Query || !api.Release)
        return Result<TyeAbiResourceNativeHostV1>::Failure("resource.native_contract_invalid", "The native capability is incomplete.");
    return Result<TyeAbiResourceNativeHostV1>::Success(api);
}
template<class T> Result<void> DeclareResourceNative(const TyeAbiHostExtensionQueryApi& query,
    TyeAbiOpaqueHandle acquisition, std::uint32_t access) {
    auto api = QueryResourceNative(query);
    if (!api) return Result<void>::Failure(api.GetError());
    TyeAbiResourceNativeRequestV1 request{};
    request.StructSize = sizeof(request); request.Access = access; request.Acquisition = acquisition;
    request.StableType = StableTypeIdOf<T>(); request.NativeType = resource_detail::NativeTypeToken<T>();
    request.PayloadSize = sizeof(T); request.PayloadAlignment = alignof(T);
    TyeAbiModuleError error{};
    if (!api.Value().Declare(api.Value().Context, &request, &error)) {
        auto failure = ResourceLoadError(error);
        return Result<void>::Failure(failure);
    }
    return Result<void>::Success();
}
inline Result<TyeAbiResourceLoadHostV1> QueryResourceLoad(const TyeAbiHostExtensionQueryApi& query) {
    if (!query.Context || !query.QueryExtension)
        return Result<TyeAbiResourceLoadHostV1>::Failure("resource.load_context_unavailable", "This callback has no resource loading capability.");
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request); request.MinimumVersion = TYE_ABI_RESOURCE_LOAD_VERSION;
    request.MinimumStructSize = sizeof(TyeAbiResourceLoadHostV1); request.Scope = query.Scope;
    request.InterfaceId = TYE_ABI_RESOURCE_LOAD_INTERFACE_ID; request.ContractHash = TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH;
    TyeAbiResourceLoadHostV1 result{}; TyeAbiModuleError error{};
    if (!query.QueryExtension(query.Context, &request, &result, sizeof(result), &error)) {
        auto failure = ResourceLoadError(error);
        return Result<TyeAbiResourceLoadHostV1>::Failure(std::move(failure));
    }
    if (result.StructSize < sizeof(result) || result.InterfaceVersion != TYE_ABI_RESOURCE_LOAD_VERSION ||
        result.InterfaceId != TYE_ABI_RESOURCE_LOAD_INTERFACE_ID || result.ContractHash != TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH ||
        result.Scope != query.Scope || result.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK ||
        !result.Context || !result.Declare || !result.DeclareAccess || !result.Resolve || !result.Release)
        return Result<TyeAbiResourceLoadHostV1>::Failure("resource.load_contract_invalid", "The Host returned an incomplete resource loading capability.");
    return Result<TyeAbiResourceLoadHostV1>::Success(result);
}
inline Result<TyeAbiOpaqueHandle> DeclareResourceLoad(const TyeAbiHostExtensionQueryApi& query,
    TypeId type, std::string_view address, std::uint32_t policy) {
    auto api = QueryResourceLoad(query);
    if (!api) return Result<TyeAbiOpaqueHandle>::Failure(api.GetError());
    TyeAbiResourceLoadRequestV1 request{};
    request.StructSize = sizeof(request); request.Policy = policy; request.StableType = type;
    request.Address = {address.data(), address.size()};
    TyeAbiOpaqueHandle token{}; TyeAbiModuleError error{};
    if (!api.Value().Declare(api.Value().Context, &request, &token, &error)) {
        auto failure = ResourceLoadError(error);
        return Result<TyeAbiOpaqueHandle>::Failure(std::move(failure));
    }
    if (!token.Provider || !token.Generation || token.Index == TYE_ABI_INVALID_INDEX)
        return Result<TyeAbiOpaqueHandle>::Failure("resource.load_token_invalid", "The Host returned an invalid acquisition identity.");
    return Result<TyeAbiOpaqueHandle>::Success(token);
}
inline Result<void> DeclareResourceLoadAccess(const TyeAbiHostExtensionQueryApi& query,
    TyeAbiOpaqueHandle token, std::uint32_t mode) {
    auto api = QueryResourceLoad(query);
    if (!api) return Result<void>::Failure(api.GetError());
    TyeAbiModuleError error{};
    if (!api.Value().DeclareAccess(api.Value().Context, token, mode, &error)) {
        auto failure = ResourceLoadError(error);
        return Result<void>::Failure(std::move(failure));
    }
    return Result<void>::Success();
}
inline Result<TyeAbiResourceLoadResultV1> ResolveResourceLoad(const TyeAbiHostExtensionQueryApi& query,
    TyeAbiOpaqueHandle token, std::uint32_t policy) {
    auto api = QueryResourceLoad(query);
    if (!api) return Result<TyeAbiResourceLoadResultV1>::Failure(api.GetError());
    TyeAbiResourceLoadResultV1 result{}; result.StructSize = sizeof(result);
    TyeAbiModuleError error{};
    if (!api.Value().Resolve(api.Value().Context, token, &result, &error)) {
        auto failure = ResourceLoadError(error);
        return Result<TyeAbiResourceLoadResultV1>::Failure(std::move(failure));
    }
    if (result.StructSize < sizeof(result) ||
        std::any_of(std::begin(result.Reserved), std::end(result.Reserved), [](auto value) { return value != 0; }) ||
        result.Policy != policy || result.Resource.Generation == 0 || result.Resource.Index == TYE_ABI_INVALID_INDEX ||
        !result.Domain || !result.DomainGeneration || !result.Representation || !result.Recipe || !result.PayloadRevision)
        return Result<TyeAbiResourceLoadResultV1>::Failure("resource.load_identity_invalid", "The Host returned an incompatible prepared resource identity.");
    return Result<TyeAbiResourceLoadResultV1>::Success(result);
}
inline Result<void> ReleaseResourceLoad(const TyeAbiHostExtensionQueryApi& query, TyeAbiOpaqueHandle token) {
    auto api = QueryResourceLoad(query);
    if (!api) return Result<void>::Failure(api.GetError());
    TyeAbiModuleError error{};
    if (!api.Value().Release(api.Value().Context, token, &error)) {
        auto failure = ResourceLoadError(error);
        return Result<void>::Failure(std::move(failure));
    }
    return Result<void>::Success();
}
}

// Callback-local native lease. The weak callback marker prevents a moved-out
// SDK wrapper from dereferencing an expired extension Context in its destructor.
// Host EndExecution is still the authoritative exactly-once release owner.
template<class T> class ResourcePreparedLease final {
public:
    ResourcePreparedLease() = default;
    ResourcePreparedLease(const ResourcePreparedLease&) = delete;
    ResourcePreparedLease& operator=(const ResourcePreparedLease&) = delete;
    ResourcePreparedLease(ResourcePreparedLease&& other) noexcept
        : _api(other._api), _view(std::exchange(other._view, {})), _callback(std::move(other._callback)) {}
    ResourcePreparedLease& operator=(ResourcePreparedLease&& other) noexcept {
        if (this != &other) { Reset(); _api = other._api; _view = std::exchange(other._view, {}); _callback = std::move(other._callback); }
        return *this;
    }
    ~ResourcePreparedLease() { Reset(); }
    T& Get() const {
        TyeAbiResourceNativeViewV1 current{}; current.StructSize = sizeof(current);
        TyeAbiModuleError error{};
        if (_callback.expired() || !_view.Token.Id || !_api.Query ||
            !_api.Query(_api.Context, _view.Token, &current, &error) || current.Payload != _view.Payload ||
            current.PayloadRevision != _view.PayloadRevision || current.StableType != StableTypeIdOf<std::remove_const_t<T>>() ||
            current.PayloadSize != sizeof(T) || current.PayloadAlignment != alignof(T) ||
            (!std::is_const_v<T> && current.Access != TYE_ABI_ACCESS_WRITE))
            throw std::logic_error("Native resource lease is outside its authorized callback.");
        if constexpr (std::is_const_v<T>) return *static_cast<const std::remove_const_t<T>*>(current.Payload);
        else return *static_cast<T*>(const_cast<void*>(current.Payload));
    }
    T& operator*() const { return Get(); }
    T* operator->() const { return &Get(); }
    std::uint64_t Revision() const noexcept { return _view.PayloadRevision; }
    Result<void> Release() {
        if (_callback.expired() || !_view.Token.Id || !_api.Release)
            return Result<void>::Failure("resource.native_lease_stale", "Native lease has ended.");
        TyeAbiModuleError error{};
        const auto token = std::exchange(_view.Token, {});
        if (!_api.Release(_api.Context, token, &error)) {
            auto failure = detail::ResourceLoadError(error);
            return Result<void>::Failure(failure);
        }
        return Result<void>::Success();
    }
private:
    friend class CommandRunContext;
    ResourcePreparedLease(TyeAbiResourceNativeHostV1 api, TyeAbiResourceNativeViewV1 view, std::weak_ptr<void> callback)
        : _api(api), _view(view), _callback(std::move(callback)) {}
    void Reset() noexcept {
        if (!_callback.expired() && _view.Token.Id && _api.Release) {
            TyeAbiModuleError ignored{}; _api.Release(_api.Context, _view.Token, &ignored);
        }
        _view = {};
    }
    TyeAbiResourceNativeHostV1 _api{};
    TyeAbiResourceNativeViewV1 _view{};
    std::weak_ptr<void> _callback;
};
}
#endif
