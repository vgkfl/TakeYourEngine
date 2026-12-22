#ifndef TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MEMORY_ACCOUNTING_HPP
#define TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MEMORY_ACCOUNTING_HPP

// Internal kernel contract. This header is never installed for modules.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

#include <ResourceManager/include/coreOnly/tye/resource/detail/ManagedResource.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceRecord.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::resource_internal {

struct PreparedPayload final {
    ResourceSlotHandle Handle;
    std::shared_ptr<detail::ManagedResourcePayload> Payload;
    detail::ErasedResourceValue Value;
    std::string ManagedAddressKey;
    std::unique_lock<detail::ResourcePayloadAccess> Lock;
    bool Remove = false;
    ResourceInstanceId Instance;
    std::uint64_t ContentRevision = 0;
    std::uint64_t MembershipGeneration = 0;

    enum class CaptureState : std::uint8_t {
        Captured,
        RevisionChanged,
        Released,
        RuntimeOnlyDetached,
        DirtyConflict,
        Retired,
    } State = CaptureState::Captured;
    std::shared_ptr<detail::ResourceLayoutProofState> LayoutProof;
    std::uint64_t PreviousLayoutRevision = 0;
    bool LayoutInvalidationClaimed = false;
    // Prepared off the publication path. Publication replaces the complete
    // version; Payload retains the old object and its own budget/code lease.
    std::shared_ptr<detail::ManagedResourcePayload> Replacement;
    // Only Host-immutable replacement can publish without locking the old
    // object: publication swaps the record pointer, never mutates that object.
    // Removal and mutable legacy instances retain their exclusive-lock rule.
    bool ImmutableReplacement = false;

    [[nodiscard]] bool TryLockForPublication() {
        return ImmutableReplacement || Lock.try_lock();
    }

    void UnlockAfterPublication() noexcept {
        if (Lock.owns_lock()) Lock.unlock();
    }

    [[nodiscard]] const detail::ErasedResourceValue& PreparedValue() const noexcept {
        return Replacement == nullptr ? Value : Replacement->Value;
    }
};

enum class CacheMaintenanceKind : std::uint8_t {
    Promote,
    Remove,
};

struct CacheMaintenanceOperation final {
    CacheMaintenanceKind Kind = CacheMaintenanceKind::Promote;
    std::filesystem::path Source;
    std::filesystem::path Destination;
    std::size_t Bytes = 0;
    std::size_t Attempts = 0;
    std::chrono::steady_clock::time_point ReadyAt{};
    // Published-cache mutations belong to one source/configuration observation.
    // Zero identifies cleanup of an already owned, unique candidate path.
    std::string SourceKey{};
    std::uint64_t SourceGeneration = 0;
    std::uint64_t ConfigurationGeneration = 0;
};

struct PendingUpdate final {
    std::uint64_t Generation = 0;
    std::filesystem::path Relative;
    std::filesystem::path CandidateCachePath;
    std::filesystem::path PublishedCachePath;
    std::vector<PreparedPayload> Payloads;
    std::vector<Resource> RetiredResources;
    std::shared_ptr<const service::ResourcePackage> Artifact;
    std::optional<CacheMaintenanceOperation> Maintenance;
    std::uint64_t MembershipGeneration = 0;
    // Bytes/PackageBytes are retained-package compatibility aliases.
    std::size_t Bytes = 0;
    std::size_t PackageBytes = 0;
    std::size_t SerializedPayloadBytes = 0;
    std::size_t ObjectBytes = 0;
    bool RemoveSource = false;
    bool CaptureInvalidated = false;
    // Shared only so the final token release can be held past the pipeline
    // registry critical section when a candidate is replaced or cleared.
    std::shared_ptr<BudgetReservation> Budget;
    std::shared_ptr<BudgetReservation> PublishedBudget;
};

struct ResourceBudgetCharge final {
    std::size_t RetainedPackageBytes = 0;
    std::size_t CandidateObjectBytes = 0;
    std::size_t TotalBytes = 0;
};

struct PendingObjectAccounting final {
    std::size_t CandidateBytes = 0;
    std::size_t PreparedPayloadArrayBytes = 0;
    std::size_t RetiredResourceArrayBytes = 0;
    std::size_t PathStorageBytes = 0;
    std::size_t ManagedAddressKeyBytes = 0;
    std::size_t DecodedObjectBytes = 0;
    std::size_t ReplacementMetadataBytes = 0;
    std::size_t MaintenancePathBytes = 0;
    std::size_t TotalBytes = 0;
};

struct RetiredObjectAccounting final {
    std::size_t CandidateBytes = 0;
    std::size_t PayloadObjectBytes = 0;
    std::size_t PayloadDynamicBytes = 0;
    std::size_t BusyPayloads = 0;
    std::size_t TotalBytes = 0;
};

[[nodiscard]] Result<PendingObjectAccounting>
CalculatePendingObjectAccounting(const PendingUpdate& candidate);

[[nodiscard]] Result<ResourceBudgetCharge> CalculateResourceBudgetCharge(
    const PendingUpdate& candidate);

[[nodiscard]] RetiredObjectAccounting CalculateRetiredObjectAccounting(
    const PendingUpdate& candidate) noexcept;

}  // namespace tye::resource_internal

#endif  // TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MEMORY_ACCOUNTING_HPP
