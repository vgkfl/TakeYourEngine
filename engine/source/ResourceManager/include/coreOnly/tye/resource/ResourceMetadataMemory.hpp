#ifndef TYE_CORE_RESOURCE_METADATA_MEMORY_HPP
#define TYE_CORE_RESOURCE_METADATA_MEMORY_HPP

#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceSynchronization.hpp>
#include <limits>
#include <memory_resource>
#include <new>

namespace tye::detail {

struct ResourceMetadataBudgetExceeded final : std::bad_alloc {};

// One aggregate reservation per provider, not per Handle. allocate_shared's
// allocator retains this owner through the last weak control-block reference.
class ResourceMetadataMemory final : public std::pmr::memory_resource {
public:
    explicit ResourceMetadataMemory(BudgetLedger* ledger,
        std::pmr::memory_resource* upstream = std::pmr::new_delete_resource())
        : _ledger(ledger), _upstream(upstream) {}
    std::uint64_t Bytes() const noexcept {
        auto lock = Lock();
        return _bytes;
    }
    bool Covered() const noexcept { return _ledger != nullptr; }
    bool AccountingFailed() const noexcept {
        auto lock = Lock();
        return _accountingFailed;
    }
private:
    std::unique_lock<std::mutex> Lock() const {
        return LockResourceMutex(_mutex, resource_manager_test::ResourceMutex::GlobalMetadata);
    }
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        auto lock = Lock();
        if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0)
            throw ResourceMetadataBudgetExceeded();
        if (bytes > std::numeric_limits<std::uint64_t>::max() - _bytes)
            throw ResourceMetadataBudgetExceeded();
        const auto next = _bytes + bytes;
        if (_ledger != nullptr) {
            if (!_reservation) {
                auto reserved = _ledger->Reserve(BudgetReservationRequest{
                    BudgetSubsystem::Resource, BudgetAdmissionCategory::Ordinary,
                    BudgetValueKind::Known, next, 0,
                    BudgetScopeOwner{MakeTypeId("tye.resource.global_metadata"),
                        reinterpret_cast<std::uintptr_t>(this), 1}});
                if (!reserved) throw ResourceMetadataBudgetExceeded();
                _reservation = std::move(reserved).Value();
                if (!_reservation.Commit()) {
                    _reservation = {};
                    throw ResourceMetadataBudgetExceeded();
                }
            } else if (!_reservation.Resize(next)) {
                throw ResourceMetadataBudgetExceeded();
            }
        }
        try {
            auto* value = _upstream->allocate(bytes, alignment);
            _bytes = next;
            return value;
        } catch (...) {
            Refund(_bytes);
            throw;
        }
    }
    void do_deallocate(void* value, std::size_t bytes, std::size_t alignment) override {
        auto lock = Lock();
        _upstream->deallocate(value, bytes, alignment);
        _bytes -= bytes;
        Refund(_bytes);
    }
    void Refund(std::uint64_t bytes) noexcept {
        if (!_reservation) return;
        if (bytes == 0) _reservation = {};
        else {
            try {
                if (!_reservation.Resize(bytes)) _accountingFailed = true;
            } catch (...) {
                // Ledger expiration must not turn a late weak release into
                // termination. A live valid ledger's shrink never allocates.
                _accountingFailed = true;
            }
        }
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
    BudgetLedger* _ledger;
    std::pmr::memory_resource* _upstream;
    mutable std::mutex _mutex;
    BudgetReservation _reservation;
    std::uint64_t _bytes = 0;
    bool _accountingFailed = false;
};

template<class T> struct ResourceMetadataAllocator {
    using value_type = T;
    std::shared_ptr<ResourceMetadataMemory> Memory;
    explicit ResourceMetadataAllocator(std::shared_ptr<ResourceMetadataMemory> memory)
        : Memory(std::move(memory)) {}
    template<class U> ResourceMetadataAllocator(const ResourceMetadataAllocator<U>& other)
        : Memory(other.Memory) {}
    T* allocate(std::size_t count) {
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T))
            throw std::bad_array_new_length();
        return static_cast<T*>(Memory->allocate(count * sizeof(T), alignof(T)));
    }
    void deallocate(T* value, std::size_t count) noexcept {
        Memory->deallocate(value, count * sizeof(T), alignof(T));
    }
    template<class U> bool operator==(const ResourceMetadataAllocator<U>& other) const noexcept {
        return Memory == other.Memory;
    }
};
}
#endif
