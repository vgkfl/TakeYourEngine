#ifndef TYE_RESOURCE_ACCESS_HPP
#define TYE_RESOURCE_ACCESS_HPP

#include <ResourceManager/include/Support/tye/resource/ResourceLoad.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>

namespace tye {
template<typename T> concept TypedResourcePayload = std::is_object_v<std::remove_cv_t<T>> && HasStableTypeId<std::remove_cv_t<T>>;
class StructuredTaskContext;
class StructuredTaskGroup;
template<class> struct CommandAccessTraits;
namespace abi { struct ResourceHostApi; }

namespace detail {
template<class Table> Result<Table> QueryAccessTable(const TyeAbiHostExtensionQueryApi& query,
    std::uint64_t id, std::uint64_t hash, std::uint32_t version = 1) {
    if (query.StructSize != sizeof(query) || query.InterfaceVersion != TYE_ABI_HOST_EXTENSION_QUERY_VERSION ||
        query.InterfaceId != TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID ||
        query.ContractHash != TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH ||
        query.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK ||
        (query.Scope != TYE_ABI_HOST_SCOPE_COMMAND_BIND && query.Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN &&
         query.Scope != TYE_ABI_HOST_SCOPE_TASK_RUN))
        return Result<Table>::Failure("resource.access_contract_invalid", "Invalid Resource extension query contract.");
    for (auto reserved : query.Reserved) if (reserved)
        return Result<Table>::Failure("resource.access_contract_invalid", "Reserved query fields must be zero.");
    TyeAbiHostExtensionRequest request{}; request.StructSize = sizeof(request);
    request.MinimumVersion = version; request.MinimumStructSize = sizeof(Table);
    request.Scope = query.Scope; request.InterfaceId = id; request.ContractHash = hash;
    Table table{}; TyeAbiModuleError error{};
    if (!query.Context || !query.QueryExtension ||
        !query.QueryExtension(query.Context, &request, &table, sizeof(table), &error)) {
        auto e = ResourceLoadError(error); return Result<Table>::Failure(e);
    }
    const auto& h = table.Header;
    if (h.StructSize < sizeof(table) || h.InterfaceVersion != version || h.InterfaceId != id ||
        h.ContractHash != hash || h.Scope != query.Scope || !h.Context || h.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK)
        return Result<Table>::Failure("resource.access_contract_invalid", "Incomplete Resource access table.");
    return Result<Table>::Success(table);
}
inline bool SameBorrow(TyeBatchBorrow a, TyeBatchBorrow b) noexcept {
    return a.Index == b.Index && a.Generation == b.Generation && a.Provider == b.Provider;
}
inline bool SameResource(TyeAbiHandle a, TyeAbiHandle b) noexcept {
    return a.Index == b.Index && a.Generation == b.Generation;
}
}

// Only a successful typed Command Bind can construct this full-object grant.
// A copy carries the same proof, never a new admission or a payload pointer.
template<TypedResourcePayload T> class ResourceLeaseBinding final {
public:
    ResourceLeaseBinding() noexcept = default;
    bool IsValid() const noexcept { return _grant.Provider && _grant.Generation && _handle.IsValid(); }
    auto GetHandle() const noexcept {
        if constexpr (std::is_const_v<T>) return ReadOnlyHandle<std::remove_const_t<T>>{_handle.Index, _handle.Generation};
        else return _handle;
    }
private:
    friend struct CommandAccessTraits<abi::ResourceHostApi>;
    template<class> friend struct CommandAccessTokenTraits;
    friend class StructuredTaskContext;
    friend class StructuredTaskGroup;
    template<TypedResourcePayload> friend class ResourceLease;
    ResourceLeaseBinding(TyeAccessGrant grant, Handle<std::remove_cv_t<T>> handle, LogicalCommandId command) noexcept
        : _grant(grant), _handle(handle), _command(command) {}
    TyeAccessGrant _grant{};
    Handle<std::remove_cv_t<T>> _handle{};
    LogicalCommandId _command{};
};

template<class T> class ResourceViewBinding final {
public:
    ResourceViewBinding() noexcept = default;
    bool IsValid() const noexcept { return _grant.Provider && _grant.Generation && _handle.Generation; }
private:
    friend class CommandBindContext;
    friend class CommandRunContext;
    friend class StructuredTaskContext;
    friend class StructuredTaskGroup;
    template<class> friend class ResourceViewLease;
    ResourceViewBinding(TyeAccessGrant grant, TyeAbiHandle handle, TyeResourceViewKeyV1 key, LogicalCommandId command) noexcept
        : _grant(grant), _handle(handle), _key(key), _command(command) {}
    TyeAccessGrant _grant{};
    TyeAbiHandle _handle{};
    TyeResourceViewKeyV1 _key{};
    LogicalCommandId _command{};
};

template<TypedResourcePayload T> class ResourceLease final {
public:
    ResourceLease() noexcept = default;
    ResourceLease(const ResourceLease&) = delete;
    ResourceLease& operator=(const ResourceLease&) = delete;
    ResourceLease(ResourceLease&& other) noexcept
        : _access(other._access), _query(other._query), _view(std::exchange(other._view, {})),
          _callback(std::move(other._callback)) {}
    ResourceLease& operator=(ResourceLease&& other) noexcept {
        if (this != &other) { Reset(); _access = other._access; _query = other._query;
            _view = std::exchange(other._view, {}); _callback = std::move(other._callback); }
        return *this;
    }
    ~ResourceLease() noexcept { Reset(); }
    explicit operator bool() const noexcept { TyeResourceBorrowViewV1 current{}; return Query(current); }
    T& Get() const {
        TyeResourceBorrowViewV1 current{};
        if (!Query(current)) throw std::logic_error("The Resource borrow is outside its original live callback.");
        if constexpr (std::is_const_v<T>) return *static_cast<const std::remove_const_t<T>*>(current.ReadData);
        else return *static_cast<T*>(current.WriteData);
    }
    T& operator*() const { return Get(); }
    T* operator->() const { return &Get(); }
    std::uint64_t Revision() const noexcept { return _view.PayloadRevision; }
    ModuleGenerationOwner Owner() const noexcept {
        return {{_view.Owner.Module.Index, _view.Owner.Module.Generation}, _view.Owner.CodeGeneration};
    }
    Result<void> Release() {
        const auto token = std::exchange(_view, {}).Borrow;
        if (!token.Provider || _callback.expired() || !_access.ReleaseBorrow)
            return Result<void>::Failure("resource.lease_invalid", "The Resource borrow is not active.");
        TyeAbiModuleError error{};
        if (!_access.ReleaseBorrow(_access.Header.Context, token, &error)) {
            auto e = detail::ResourceLoadError(error); return Result<void>::Failure(e);
        }
        return Result<void>::Success();
    }
private:
    template<class> friend struct CommandAccessTokenTraits;
    friend class StructuredTaskContext;
    static bool Valid(const TyeResourceBorrowViewV1& v) noexcept {
        using V = std::remove_const_t<T>;
        constexpr auto mode = std::is_const_v<T> ? TYE_ABI_ACCESS_READ : TYE_ABI_ACCESS_WRITE;
        return v.StructSize == sizeof(v) && !v.Reserved && v.Borrow.Provider && (v.Borrow.Index || v.Borrow.Generation) &&
            v.Resource.Index != TYE_ABI_INVALID_INDEX && v.Resource.Generation && v.StableType == StableTypeIdOf<V>() &&
            v.PayloadRevision && v.LayoutRevision && v.Mode == mode && v.ReadData &&
            v.ByteExtent == sizeof(V) && v.PayloadAlignment == alignof(V) &&
            reinterpret_cast<std::uintptr_t>(v.ReadData) % alignof(V) == 0 &&
            (std::is_const_v<T> ? v.WriteData == nullptr : v.WriteData == v.ReadData);
    }
    static Result<ResourceLease> Borrow(const TyeAbiHostExtensionQueryApi& extensions,
        const std::shared_ptr<void>& callback, const ResourceLeaseBinding<T>& binding) {
        if (!callback || !binding.IsValid())
            return Result<ResourceLease>::Failure("resource.lease_context_mismatch", "A live callback and typed Binding are required.");
        auto access = detail::QueryAccessTable<TyeAccessRunV1>(extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH);
        auto query = detail::QueryAccessTable<TyeResourceBorrowQueryHostV1>(extensions,
            TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID, TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH);
        if (!access) return Result<ResourceLease>::Failure(access.GetError());
        if (!query) return Result<ResourceLease>::Failure(query.GetError());
        if (!access.Value().Borrow || !access.Value().ReleaseBorrow || !query.Value().Query)
            return Result<ResourceLease>::Failure("resource.access_contract_invalid", "Resource Borrow/Query/Release chain is incomplete.");
        TyeBatchViewV1 batch{}; batch.StructSize = sizeof(batch); TyeAbiModuleError error{};
        if (!access.Value().Borrow(access.Value().Header.Context, binding._grant, &batch, &error)) {
            auto e = detail::ResourceLoadError(error); return Result<ResourceLease>::Failure(e);
        }
        ResourceLease lease; lease._access = access.Value(); lease._query = query.Value(); lease._callback = callback;
        // Arm cleanup before Query: any failure returns the same original borrow.
        lease._view.Borrow = batch.Borrow;
        TyeResourceBorrowViewV1 view{}; view.StructSize = sizeof(view);
        if (!query.Value().Query(query.Value().Header.Context, batch.Borrow, &view, &error)) {
            auto e = detail::ResourceLoadError(error); return Result<ResourceLease>::Failure(e);
        }
        if (!Valid(view))
            return Result<ResourceLease>::Failure("resource.lease_contract_mismatch", "Resource Query did not return a complete typed object with valid metadata.");
        if (!detail::SameBorrow(view.Borrow, batch.Borrow) ||
            !detail::SameResource(view.Resource, {binding._handle.Index, binding._handle.Generation}))
            return Result<ResourceLease>::Failure("resource.lease_contract_mismatch", "Resource Query identity differs from its typed Binding or original borrow.");
        if (batch.StructSize != sizeof(batch) || batch.Mode != view.Mode ||
            batch.ReadData != view.ReadData || batch.WriteData != view.WriteData ||
            batch.ByteExtent != view.ByteExtent || batch.LayoutRevision != view.LayoutRevision)
            return Result<ResourceLease>::Failure("resource.lease_contract_mismatch", "The full typed Binding does not match its original Resource borrow.");
        lease._view = view;
        return Result<ResourceLease>::Success(std::move(lease));
    }
    bool Query(TyeResourceBorrowViewV1& current) const noexcept {
        if (!_view.Borrow.Provider || _callback.expired() || !_query.Query) return false;
        current.StructSize = sizeof(current); TyeAbiModuleError error{};
        return _query.Query(_query.Header.Context, _view.Borrow, &current, &error) && Valid(current) &&
            detail::SameBorrow(current.Borrow, _view.Borrow) && detail::SameResource(current.Resource, _view.Resource) &&
            detail::SameResource(current.Owner.Module, _view.Owner.Module) && current.Owner.CodeGeneration == _view.Owner.CodeGeneration &&
            current.PayloadRevision == _view.PayloadRevision && current.LayoutRevision == _view.LayoutRevision &&
            current.ReadData == _view.ReadData && current.WriteData == _view.WriteData;
    }
    void Reset() noexcept {
        if (_view.Borrow.Provider && !_callback.expired() && _access.ReleaseBorrow) {
            TyeAbiModuleError error{}; _access.ReleaseBorrow(_access.Header.Context, _view.Borrow, &error);
        }
        _view = {}; _callback.reset();
    }
    TyeAccessRunV1 _access{};
    TyeResourceBorrowQueryHostV1 _query{};
    TyeResourceBorrowViewV1 _view{};
    std::weak_ptr<void> _callback;
};
}
#endif
