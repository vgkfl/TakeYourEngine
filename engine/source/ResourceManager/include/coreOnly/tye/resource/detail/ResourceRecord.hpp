#ifndef TYE_CORE_RESOURCE_DETAIL_RESOURCE_RECORD_HPP
#define TYE_CORE_RESOURCE_DETAIL_RESOURCE_RECORD_HPP

#include <atomic>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <type_traits>

#include <ResourceManager/include/Interface/tye/resource/Revision.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceIdentity.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceLoadIdentity.hpp>

namespace tye {

class ResourceReloadTransaction;

namespace detail {
struct ManagedResourcePayload;
struct ResourceLayoutProofState final {
    static constexpr std::uint64_t Invalidating = std::uint64_t{1} << 63u;
    static constexpr std::uint64_t ClaimMask = Invalidating - 1u;

    [[nodiscard]] bool TryClaim(std::uint64_t expectedRevision) noexcept {
        if (expectedRevision == 0) return false;
        auto state = Claims.load(std::memory_order_acquire);
        while ((state & Invalidating) == 0 && (state & ClaimMask) != ClaimMask) {
            if (Claims.compare_exchange_weak(
                    state,
                    state + 1u,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                if (Revision.load(std::memory_order_acquire) ==
                    expectedRevision) {
                    return true;
                }
                ReleaseClaim();
                return false;
            }
        }
        return false;
    }

    void ReleaseClaim() noexcept {
        const auto previous = Claims.fetch_sub(1u, std::memory_order_acq_rel);
        if ((previous & Invalidating) != 0 || (previous & ClaimMask) == 0) {
            std::terminate();
        }
    }

    [[nodiscard]] bool TryBeginInvalidation() noexcept {
        std::uint64_t expected = 0;
        return Claims.compare_exchange_strong(
            expected,
            Invalidating,
            std::memory_order_acq_rel,
            std::memory_order_acquire);
    }

    void FinishInvalidation(std::uint64_t revision) noexcept {
        Revision.store(revision, std::memory_order_release);
        const auto previous = Claims.exchange(0, std::memory_order_acq_rel);
        if (previous != Invalidating) std::terminate();
    }

    std::atomic<std::uint64_t> Revision{0};
    std::atomic<std::uint64_t> Claims{0};
};
}

struct Resource final {
    TypeId Type = 0;
    ModuleGenerationOwner Owner;
    Revision ContentRevision = 0;
    ResourceTransition Transition = ResourceTransition::Unbound;
    std::optional<ResourceBinding> ActiveBinding;
    std::optional<ResourceBinding> CandidateBinding;
    std::shared_ptr<detail::ManagedResourcePayload> Payload;
    std::shared_ptr<detail::ResourceLayoutProofState> LayoutProof;
    const ResourceReloadTransaction* ReloadReservation = nullptr;
    // Host permission fact, independent of the consumer's C++ handle type.
    detail::ResourceLoadPolicy LoadPolicy = detail::ResourceLoadPolicy::Independent;
    bool ScopedAcquisition = false;
};

static_assert(std::is_nothrow_move_constructible_v<Resource>);
static_assert(std::is_nothrow_move_assignable_v<Resource>);

}  // namespace tye

#endif  // TYE_CORE_RESOURCE_DETAIL_RESOURCE_RECORD_HPP
