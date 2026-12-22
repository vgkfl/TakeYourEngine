#ifndef TYE_CORE_RESOURCE_DETAIL_MANAGED_RESOURCE_HPP
#define TYE_CORE_RESOURCE_DETAIL_MANAGED_RESOURCE_HPP

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <shared_mutex>
#include <string>
#include <utility>

#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Support/tye/resource/NativeResourceTypeToken.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceCodec.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceLoadIdentity.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePayloadAccess.hpp>
#include <ResourceManager/include/Interface/tye/resource/Revision.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
class BudgetReservation;
namespace resource_manager_test { struct PayloadStorageAccess; }
}

namespace tye::detail {

class ErasedResourceValue final {
public:
    ErasedResourceValue() noexcept = default;
    ~ErasedResourceValue() { Reset(); }

    ErasedResourceValue(const ErasedResourceValue&) = delete;
    ErasedResourceValue& operator=(const ErasedResourceValue&) = delete;

    ErasedResourceValue(ErasedResourceValue&& other) noexcept
        : _data(std::exchange(other._data, nullptr)),
          _interface(std::exchange(other._interface, nullptr)),
          _runtimeType(std::exchange(other._runtimeType, 0)),
          _lease(std::move(other._lease)),
          _constructed(std::exchange(other._constructed, false)) {}

    ErasedResourceValue& operator=(ErasedResourceValue&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        // Adopt and detach the source before the displaced owner's Destroy
        // can reenter this value or release either holder.
        ErasedResourceValue displaced(std::move(other));
        Swap(displaced);
        return *this;
    }

    static ErasedResourceValue Adopt(void* object, const ResourceCodec& interface,
                                     RuntimeTypeKey runtimeType, std::shared_ptr<void> lease) noexcept {
        ErasedResourceValue result;
        result._data = object;
        result._interface = &interface;
        result._runtimeType = runtimeType;
        result._lease = std::move(lease);
        result._constructed = object != nullptr;
        return result;
    }

    void Swap(ErasedResourceValue& other) noexcept {
        using std::swap;
        swap(_data, other._data);
        swap(_interface, other._interface);
        swap(_runtimeType, other._runtimeType);
        swap(_lease, other._lease);
        swap(_constructed, other._constructed);
    }

    [[nodiscard]] void* Data() noexcept { return _data; }
    [[nodiscard]] const void* Data() const noexcept { return _data; }
    [[nodiscard]] const ResourceCodec* Interface() const noexcept {
        return _interface;
    }
    [[nodiscard]] RuntimeTypeKey RuntimeType() const noexcept {
        return _runtimeType;
    }
    [[nodiscard]] ResourceObjectStorage Storage() const noexcept {
        return ResourceObjectStorage{
            _data,
            _interface == nullptr ? 0 : _interface->Size(),
            _interface == nullptr ? 0 : _interface->Alignment(),
        };
    }

    template <typename T>
    Result<T> Take(RuntimeTypeKey runtimeType) {
        if (_interface == nullptr || !_interface->AllowsNative(
                resource_detail::NativeTypeToken<T>(), ModuleGenerationOwner{})) {
            return Result<T>::Failure("resource.native_owner_mismatch",
                "Native values may only be moved within their registered code owner and local type.");
        }
        if (!_constructed || _interface == nullptr ||
            _runtimeType != runtimeType ||
            _interface->Size() != sizeof(T) ||
            _interface->Alignment() != alignof(T)) {
            return Result<T>::Failure(
                "resource.data_layout_mismatch",
                "The erased Resource Data object does not match the requested type.");
        }
        try {
            T result(std::move(*static_cast<T*>(_data)));
            Reset();
            return Result<T>::Success(std::move(result));
        } catch (...) {
            return Result<T>::Failure(
                "resource.move_failed",
                "Moving the Resource Data value into the caller failed.");
        }
    }

    void Reset() noexcept {
        const auto data = std::exchange(_data, nullptr);
        const auto interface = std::exchange(_interface, nullptr);
        _runtimeType = 0;
        auto lease = std::move(_lease);
        const auto constructed = std::exchange(_constructed, false);
        // Keep the original code/metadata lease through the actual callback
        // return. Destroy or the lease's deleter may replace/delete this holder;
        // neither path permits any subsequent member access here.
        if (data != nullptr && constructed && interface != nullptr) {
            interface->Destroy(data);
        }
    }

private:
    friend struct ManagedResourcePayload;
    friend struct resource_manager_test::PayloadStorageAccess;
    void* _data = nullptr;
    const ResourceCodec* _interface = nullptr;
    RuntimeTypeKey _runtimeType = 0;
    std::shared_ptr<void> _lease;
    bool _constructed = false;
};

struct ManagedResourcePayload final {
    static std::shared_ptr<ManagedResourcePayload> Create(
        ErasedResourceValue value, const std::string& address, const std::string& sourceKey,
        const std::string& managedAddressKey, std::shared_ptr<void> catalogLease = {},
        std::shared_ptr<tye::BudgetReservation> budget = {}) {
        // These moved locals also cover failure before value allocation. Their
        // order keeps the original value/strings ahead of the same token.
        auto preparationBudget = std::move(budget);
        auto preparationCatalog = std::move(catalogLease);
        auto preparedValue = std::move(value);
        auto preparedAddress = address;
        auto preparedSource = sourceKey;
        auto preparedKey = managedAddressKey;
        return std::shared_ptr<ManagedResourcePayload>(new ManagedResourcePayload(
            std::move(preparedValue), std::move(preparedAddress), std::move(preparedSource),
            std::move(preparedKey), preparationCatalog, preparationBudget),
            [](ManagedResourcePayload* payload) noexcept {
                auto load = std::move(payload->LoadLifetime);
                auto valueOwner = payload->Value._lease;
                auto catalog = std::move(payload->CatalogLease);
                auto charge = std::move(payload->Budget);
                delete payload;
            });
    }
    explicit ManagedResourcePayload(
        ErasedResourceValue value,
        std::string address,
        std::string sourceKey,
        std::string managedAddressKey,
        std::shared_ptr<void> catalogLease = {},
        std::shared_ptr<tye::BudgetReservation> budget = {})
        : Budget(std::move(budget)),
          CatalogLease(std::move(catalogLease)),
          Value(std::move(value)),
          Address(std::move(address)),
          SourceKey(std::move(sourceKey)),
          ManagedAddressKey(std::move(managedAddressKey)),
          ContentRevision(1) {}

    // Declared first: release only after Value, adapter and budget destructors.
    std::shared_ptr<const ResourceLoadLifetime> LoadLifetime;
    mutable ResourcePayloadAccess Mutex;
    // Create's deleter keeps this same charge through complete value deletion.
    std::shared_ptr<tye::BudgetReservation> Budget;
    // Declared before Value so the lease is destroyed after Value has invoked
    // its module-owned Destroy callback.
    std::shared_ptr<void> CatalogLease;
    ErasedResourceValue Value;
    std::string Address;
    std::string SourceKey;
    std::string ManagedAddressKey;
    ResourceInstanceId InstanceId;
    ResourceInstanceOrigin Origin = ResourceInstanceOrigin::Source;
    std::atomic<Revision> ContentRevision{1};
    std::atomic<bool> Dirty{false};
    std::atomic<bool> RuntimeModified{false};
    std::atomic<bool> SourceDetached{false};
};

}  // namespace tye::detail

#endif  // TYE_CORE_RESOURCE_DETAIL_MANAGED_RESOURCE_HPP
