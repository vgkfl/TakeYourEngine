#ifndef TYE_CORE_RESOURCE_RELOAD_MEMORY_HPP
#define TYE_CORE_RESOURCE_RELOAD_MEMORY_HPP

#include <cstdint>
#include <atomic>
#include <limits>
#include <new>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <utility>

#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceSynchronization.hpp>

namespace tye { class ResourceReloadTransaction; }
namespace tye::detail {

// Estimated wrapper/bridge/control-block allowance, not a private-layout ABI.
inline constexpr std::uint64_t ReloadMetadataBaseCharge = 1024;
inline constexpr std::uint32_t ReloadMetadataEstimateVersion = 1;

struct ReloadMetadataState final {
    explicit ReloadMetadataState(BudgetReservation budget) : Budget(std::move(budget)) {}
    static std::shared_ptr<ReloadMetadataState> Create(BudgetReservation);
    mutable std::mutex Mutex;
    BudgetReservation Budget;
    std::uint64_t AllocatorBytes = 0;
    std::uint64_t PeakAllocatorBytes = 0;
    bool AccountingFailed = false;
private:
    friend class ReloadBaseReference;
    void Retain() noexcept { _references.fetch_add(1,std::memory_order_relaxed); }
    void Release() noexcept {
        if (_references.fetch_sub(1,std::memory_order_acq_rel)==1) {
            auto charge=std::move(Budget);
            delete this;
        }
    }
    // References belong to the original shared owner and its base allocations.
    // No second reservation or budget identity is created.
    std::atomic<std::size_t> _references{1};
};

class ReloadBaseReference final {
public:
    explicit ReloadBaseReference(ReloadMetadataState* state=nullptr) noexcept : _state(state) {
        if (_state) _state->Retain();
    }
    ReloadBaseReference(const ReloadBaseReference& other) noexcept : ReloadBaseReference(other._state) {}
    ReloadBaseReference(ReloadBaseReference&& other) noexcept : _state(std::exchange(other._state,nullptr)) {}
    ReloadBaseReference& operator=(ReloadBaseReference other) noexcept {
        std::swap(_state,other._state);return *this;
    }
    ~ReloadBaseReference() { if (_state) _state->Release(); }
    ReloadMetadataState* Get() const noexcept { return _state; }
private:
    ReloadMetadataState* _state;
};

template<class T> struct ReloadBaseAllocator {
    using value_type=T;
    ReloadBaseReference Owner;
    explicit ReloadBaseAllocator(ReloadMetadataState* state) noexcept : Owner(state) {}
    template<class U> ReloadBaseAllocator(const ReloadBaseAllocator<U>& other) noexcept : Owner(other.Owner) {}
    T* allocate(std::size_t count) {
        if (count>std::numeric_limits<std::size_t>::max()/sizeof(T)) throw std::bad_array_new_length();
        return std::allocator<T>{}.allocate(count);
    }
    void deallocate(T* value,std::size_t count) noexcept {
        auto retained=Owner;
        std::allocator<T>{}.deallocate(value,count);
    }
    template<class U> bool operator==(const ReloadBaseAllocator<U>& other) const noexcept {
        return Owner.Get()==other.Owner.Get();
    }
};

inline std::shared_ptr<ReloadMetadataState> ReloadMetadataState::Create(BudgetReservation budget) {
    auto* state=new ReloadMetadataState(std::move(budget));
    return std::shared_ptr<ReloadMetadataState>(state,
        [](ReloadMetadataState* value) noexcept { value->Release(); },
        ReloadBaseAllocator<ReloadMetadataState>(state));
}

class ReloadMetadataMemory final : public std::pmr::memory_resource {
public:
    explicit ReloadMetadataMemory(std::shared_ptr<ReloadMetadataState> state)
        : _state(std::move(state)) {}
    [[nodiscard]] const char* FailureCode() const noexcept;

private:
    friend struct resource_manager_test::ReloadBaseStorageAccess;
    friend class ::tye::ResourceReloadTransaction;
    void* do_allocate(std::size_t bytes, std::size_t alignment) override;
    void do_deallocate(void* address, std::size_t bytes, std::size_t alignment) override;
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
    enum class Failure : std::uint8_t { Allocation, Budget, Invalid, Overflow };
    std::shared_ptr<ReloadMetadataState> _state;
    Failure _failure = Failure::Allocation;
};

}  // namespace tye::detail
#endif
