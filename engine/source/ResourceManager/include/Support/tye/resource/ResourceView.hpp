#ifndef TYE_RESOURCE_VIEW_HPP
#define TYE_RESOURCE_VIEW_HPP

#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <span>
#include <ResourceManager/include/Support/tye/resource/ResourceLoad.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceAccess.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye {
// The author of a fixed C element specializes this trait with its immutable
// ElementFormat. Size alone is not a cross-module data contract.
template<class Element> struct ResourceViewElementTraits;
template<class Element> concept ResourceViewElement =
    std::is_standard_layout_v<Element> && std::is_trivially_copyable_v<Element> &&
    !std::is_const_v<Element> && requires { ResourceViewElementTraits<Element>::ElementFormat; };

template<class T> class ResourcePreparedViewBinding final {
public:
    ResourcePreparedViewBinding() noexcept = default;
private:
    friend class CommandBindContext;
    friend class CommandRunContext;
    ResourcePreparedViewBinding(TyeAbiOpaqueHandle token, TyeResourceViewKeyV1 key) noexcept
        : _token(token), _key(key) {}
    TyeAbiOpaqueHandle _token{};
    TyeResourceViewKeyV1 _key{};
};

namespace detail {
inline bool SdkViewSameKey(TyeResourceViewKeyV1 a, TyeResourceViewKeyV1 b) noexcept {
    return a.ViewId && a.LayoutHash && a.Version && !a.Reserved && !b.Reserved &&
        a.ViewId == b.ViewId && a.LayoutHash == b.LayoutHash && a.Version == b.Version;
}
inline bool SdkViewArrayValid(const TyeResourceViewArrayV1& a) noexcept {
    const auto& l = a.Layout;
    if (!l.ArrayId || !l.ElementFormat || !l.ElementBytes || !l.Alignment ||
        (l.Alignment & (l.Alignment - 1)) || l.ElementBytes % l.Alignment ||
        a.StrideBytes < l.ElementBytes || a.StrideBytes % l.Alignment) return false;
    if (!a.Count) return !a.Data && !a.ExtentBytes;
    const auto address = reinterpret_cast<std::uintptr_t>(a.Data);
    return address && address % l.Alignment == 0 &&
        a.ExtentBytes <= std::numeric_limits<std::uintptr_t>::max() - address &&
        a.ExtentBytes <= static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()) &&
        a.Count - 1 <= (UINT64_MAX - l.ElementBytes) / a.StrideBytes &&
        (a.Count - 1) * a.StrideBytes + l.ElementBytes <= a.ExtentBytes;
}
inline bool SdkViewValid(const TyeAbiResourceViewV1& v, TypeId type, TyeResourceViewKeyV1 key) noexcept {
    if (v.StructSize < sizeof(v) || !v.Token.Id || !v.Token.Provider ||
        v.Resource.Index == TYE_ABI_INVALID_INDEX || !v.Resource.Generation ||
        v.StableType != type || !v.PayloadRevision || !SdkViewSameKey(v.Key, key) ||
        !v.ArrayCount || v.ArrayCount > TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS ||
        std::any_of(std::begin(v.Reserved), std::end(v.Reserved), [](auto n) { return n != 0; })) return false;
    for (std::uint32_t i = 0; i < v.ArrayCount; ++i) {
        if (!SdkViewArrayValid(v.Arrays[i])) return false;
        for (std::uint32_t j = 0; j < i; ++j)
            if (v.Arrays[i].Layout.ArrayId == v.Arrays[j].Layout.ArrayId) return false;
    }
    return true;
}
inline Result<TyeAbiResourceViewHostV1> QueryResourceView(const TyeAbiHostExtensionQueryApi& query) {
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request); request.MinimumVersion = TYE_ABI_RESOURCE_VIEW_VERSION;
    request.MinimumStructSize = sizeof(TyeAbiResourceViewHostV1); request.Scope = query.Scope;
    request.InterfaceId = TYE_ABI_RESOURCE_VIEW_ID; request.ContractHash = TYE_ABI_RESOURCE_VIEW_HASH;
    TyeAbiResourceViewHostV1 api{}; TyeAbiModuleError error{};
    if (!query.Context || !query.QueryExtension ||
        !query.QueryExtension(query.Context, &request, &api, sizeof(api), &error)) {
        auto e = ResourceLoadError(error);
        return Result<TyeAbiResourceViewHostV1>::Failure(e);
    }
    if (api.StructSize < sizeof(api) || api.InterfaceVersion != request.MinimumVersion ||
        api.InterfaceId != request.InterfaceId || api.ContractHash != request.ContractHash ||
        api.Scope != query.Scope || api.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK ||
        !api.Context || !api.Declare || !api.Borrow || !api.Query || !api.Release)
        return Result<TyeAbiResourceViewHostV1>::Failure("resource.view_contract_invalid", "Incomplete view capability.");
    return Result<TyeAbiResourceViewHostV1>::Success(api);
}
// Only local validity, never a Host reservation or a payload/code owner.
struct SdkViewLifetime { bool Active = true; std::weak_ptr<void> Callback; };
inline bool SdkViewAlive(const std::weak_ptr<SdkViewLifetime>& lifetime) noexcept {
    const auto value = lifetime.lock();
    return value && value->Active && !value->Callback.expired();
}
template<class V> Result<V> SdkViewStale() {
    return Result<V>::Failure("resource.view_lease_stale", "The callback-local view has ended.");
}
}

template<class T> class ResourceViewLease;
template<ResourceViewElement Element> class ResourceViewArrayReader final {
public:
    ResourceViewArrayReader() noexcept = default;
    Result<std::uint64_t> Count() const {
        if (!detail::SdkViewAlive(_lifetime)) return detail::SdkViewStale<std::uint64_t>();
        return Result<std::uint64_t>::Success(_array.Count);
    }
    Result<Element> Read(std::uint64_t index) const {
        if (!detail::SdkViewAlive(_lifetime)) return detail::SdkViewStale<Element>();
        if (index >= _array.Count || index > (UINT64_MAX - sizeof(Element)) / _array.StrideBytes)
            return Result<Element>::Failure("resource.view_index_out_of_range", "View index is outside the array.");
        const auto offset = index * _array.StrideBytes;
        if (offset + sizeof(Element) > _array.ExtentBytes)
            return Result<Element>::Failure("resource.view_extent_invalid", "View element exceeds its extent.");
        std::array<std::byte, sizeof(Element)> bytes;
        std::memcpy(bytes.data(), static_cast<const unsigned char*>(_array.Data) + offset, bytes.size());
        return Result<Element>::Success(std::bit_cast<Element>(bytes));
    }
    // Synchronous owned copy under the same callback-local lease. No backing
    // pointer escapes; all refusal checks precede any destination write.
    Result<void> CopyBytesTo(std::span<std::byte> destination,
                             std::uint64_t first = 0) const {
        if (!detail::SdkViewAlive(_lifetime)) return detail::SdkViewStale<void>();
        if (destination.size() % sizeof(Element))
            return Result<void>::Failure("resource.view_copy_size_invalid", "Copy must contain complete C elements.");
        const auto count = destination.size() / sizeof(Element);
        if (first > _array.Count || count > _array.Count - first)
            return Result<void>::Failure("resource.view_index_out_of_range", "Copy range is outside the array.");
        if (!count) return Result<void>::Success();
        if (!detail::SdkViewArrayValid(_array))
            return Result<void>::Failure("resource.view_extent_invalid", "Copy exceeds the C array extent.");
        const auto* source = static_cast<const std::byte*>(_array.Data) + first * _array.StrideBytes;
        const auto sourceBytes = (count - 1) * _array.StrideBytes + sizeof(Element);
        const auto sourceAddress = reinterpret_cast<std::uintptr_t>(source);
        const auto destinationAddress = reinterpret_cast<std::uintptr_t>(destination.data());
        if (destination.size() > UINTPTR_MAX - destinationAddress ||
            (destinationAddress < sourceAddress + sourceBytes &&
             sourceAddress < destinationAddress + destination.size()))
            return Result<void>::Failure("resource.view_copy_overlap", "Copy destination must be independent owned storage.");
        if (_array.StrideBytes == sizeof(Element)) {
            std::memcpy(destination.data(), source, destination.size());
        } else {
            for (std::size_t i = 0; i < count; ++i)
                std::memcpy(destination.data() + i * sizeof(Element),
                            source + i * _array.StrideBytes, sizeof(Element));
        }
        return Result<void>::Success();
    }
    Result<void> CopyTo(std::span<Element> destination, std::uint64_t first = 0) const {
        return CopyBytesTo(std::as_writable_bytes(destination), first);
    }
private:
    template<class> friend class ResourceViewLease;
    ResourceViewArrayReader(TyeResourceViewArrayV1 array, std::weak_ptr<detail::SdkViewLifetime> lifetime) noexcept
        : _array(array), _lifetime(std::move(lifetime)) {}
    TyeResourceViewArrayV1 _array{};
    std::weak_ptr<detail::SdkViewLifetime> _lifetime;
};

// Same-callback ordered use only. Copying/moving a reader never extends a
// payload guard. Concurrent Read/Release and asynchronous payload escape are
// not authorized. Hot element reads do not call the Host.
template<class T> class ResourceViewLease final {
public:
    ResourceViewLease() noexcept = default;
    ResourceViewLease(const ResourceViewLease&) = delete;
    ResourceViewLease& operator=(const ResourceViewLease&) = delete;
    ResourceViewLease(ResourceViewLease&& other) noexcept
        : _api(other._api), _access(other._access), _view(std::exchange(other._view, {})), _lifetime(std::move(other._lifetime)),
          _owned(std::exchange(other._owned, false)) {}
    ResourceViewLease& operator=(ResourceViewLease&& other) noexcept {
        if (this != &other) {
            Reset(); _api = other._api; _access = other._access; _view = std::exchange(other._view, {});
            _lifetime = std::move(other._lifetime); _owned = std::exchange(other._owned, false);
        }
        return *this;
    }
    ~ResourceViewLease() noexcept { Reset(); }
    Result<TyeAbiHandle> Identity() const {
        if (!Alive()) return detail::SdkViewStale<TyeAbiHandle>();
        return Result<TyeAbiHandle>::Success(_view.Resource);
    }
    Result<std::uint64_t> Revision() const {
        if (!Alive()) return detail::SdkViewStale<std::uint64_t>();
        return Result<std::uint64_t>::Success(_view.PayloadRevision);
    }
    Result<void> Validate() const {
        if (!Alive()) return detail::SdkViewStale<void>();
        TyeAbiResourceViewV1 current{}; current.StructSize = sizeof(current);
        TyeAbiModuleError error{};
        if (!(_access.QueryView ? _access.QueryView(_access.Header.Context, _view.Token, &current, &error) :
              _api.Query(_api.Context, _view.Token, &current, &error))) {
            _lifetime->Active = false;
            auto e = detail::ResourceLoadError(error);
            return Result<void>::Failure(e);
        }
        bool same = detail::SdkViewValid(current, StableTypeIdOf<T>(), _view.Key) &&
            current.Token.Id == _view.Token.Id && current.Token.Provider == _view.Token.Provider &&
            current.Resource.Index == _view.Resource.Index && current.Resource.Generation == _view.Resource.Generation &&
            current.PayloadRevision == _view.PayloadRevision && current.ArrayCount == _view.ArrayCount;
        for (std::uint32_t i = 0; same && i < current.ArrayCount; ++i) {
            const auto& a = current.Arrays[i]; const auto& b = _view.Arrays[i];
            same = a.Layout.ArrayId == b.Layout.ArrayId && a.Layout.ElementFormat == b.Layout.ElementFormat &&
                a.Layout.ElementBytes == b.Layout.ElementBytes && a.Layout.Alignment == b.Layout.Alignment &&
                a.Data == b.Data && a.Count == b.Count && a.StrideBytes == b.StrideBytes && a.ExtentBytes == b.ExtentBytes;
        }
        if (!same) {
            _lifetime->Active = false;
            return Result<void>::Failure("resource.view_contract_invalid", "View changed during an active borrow.");
        }
        return Result<void>::Success();
    }
    template<ResourceViewElement Element> Result<ResourceViewArrayReader<Element>> Array(
        std::uint64_t arrayId, std::uint64_t elementFormat) const {
        if (!Alive()) return detail::SdkViewStale<ResourceViewArrayReader<Element>>();
        for (std::uint32_t i = 0; i < _view.ArrayCount; ++i) {
            const auto& a = _view.Arrays[i];
            if (a.Layout.ArrayId != arrayId) continue;
            if (elementFormat != ResourceViewElementTraits<Element>::ElementFormat || a.Layout.ElementFormat != elementFormat ||
                a.Layout.ElementBytes != sizeof(Element) || a.Layout.Alignment != alignof(Element))
                return Result<ResourceViewArrayReader<Element>>::Failure("resource.view_element_contract_invalid", "Element does not match the C array contract.");
            return Result<ResourceViewArrayReader<Element>>::Success(ResourceViewArrayReader<Element>(a, _lifetime));
        }
        return Result<ResourceViewArrayReader<Element>>::Failure("resource.view_array_missing", "No array has the requested identity.");
    }
    Result<void> Release() {
        if (!_owned || !_lifetime || _lifetime->Callback.expired()) return detail::SdkViewStale<void>();
        _lifetime->Active = false;
        _owned = false;
        const auto token = std::exchange(_view.Token, {});
        TyeAbiModuleError error{};
        if (!ReleaseOriginal(token, &error)) {
            auto e = detail::ResourceLoadError(error);
            return Result<void>::Failure(e);
        }
        return Result<void>::Success();
    }
private:
    friend class CommandRunContext;
    friend class StructuredTaskContext;
    static Result<ResourceViewLease> Borrow(const TyeAbiHostExtensionQueryApi& extensions,
        const std::shared_ptr<void>& callback, const ResourceViewBinding<T>& binding) {
        if (!callback || !binding.IsValid()) return detail::SdkViewStale<ResourceViewLease>();
        auto access = detail::QueryAccessTable<TyeAccessRunV1>(extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH);
        if (!access) return Result<ResourceViewLease>::Failure(access.GetError());
        if (!access.Value().BorrowView || !access.Value().QueryView || !access.Value().ReleaseView)
            return Result<ResourceViewLease>::Failure("resource.view_contract_invalid", "Incomplete View access chain.");
        ResourceViewLease lease;
        try { lease._lifetime = std::make_shared<detail::SdkViewLifetime>(); }
        catch (...) { return Result<ResourceViewLease>::Failure("resource.view_marker_allocation_failed", "Cannot track View callback."); }
        lease._lifetime->Callback = callback; lease._access = access.Value();
        TyeAbiResourceViewV1 view{}; view.StructSize = sizeof(view); TyeAbiModuleError error{};
        if (!access.Value().BorrowView(access.Value().Header.Context, binding._grant, &view, &error)) {
            auto e = detail::ResourceLoadError(error); return Result<ResourceViewLease>::Failure(e);
        }
        lease._view = view; lease._owned = true;
        if (!detail::SdkViewValid(view, StableTypeIdOf<T>(), binding._key) || !detail::SameResource(view.Resource, binding._handle))
            return Result<ResourceViewLease>::Failure("resource.view_contract_invalid", "View differs from its typed Binding.");
        return Result<ResourceViewLease>::Success(std::move(lease));
    }
    std::uint32_t ReleaseOriginal(TyeAbiResourceViewTokenV1 token, TyeAbiModuleError* error) noexcept {
        return _access.ReleaseView ? _access.ReleaseView(_access.Header.Context, token, error) : _api.Release(_api.Context, token, error);
    }
    ResourceViewLease(TyeAbiResourceViewHostV1 api, TyeAbiResourceViewV1 view,
        std::shared_ptr<detail::SdkViewLifetime> lifetime) noexcept
        : _api(api), _view(view), _lifetime(std::move(lifetime)), _owned(true) {}
    bool Alive() const noexcept { return _view.Token.Id && detail::SdkViewAlive(_lifetime); }
    void Reset() noexcept {
        if (_lifetime) _lifetime->Active = false;
        const auto token = std::exchange(_view.Token, {});
        const bool owned = std::exchange(_owned, false);
        if (owned && _lifetime && !_lifetime->Callback.expired()) {
            TyeAbiModuleError ignored{};
            ReleaseOriginal(token, &ignored);
        }
        _lifetime.reset();
    }
    TyeAbiResourceViewHostV1 _api{};
    TyeAccessRunV1 _access{};
    TyeAbiResourceViewV1 _view{};
    std::shared_ptr<detail::SdkViewLifetime> _lifetime;
    bool _owned = false;
};
}
#endif
