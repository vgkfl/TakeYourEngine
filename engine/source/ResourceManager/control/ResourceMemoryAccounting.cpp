#include <ResourceManager/include/coreOnly/tye/resource/ResourceMemoryAccounting.hpp>

#include <limits>
#include <utility>

namespace tye::resource_internal {
namespace {

bool CheckedAdd(std::size_t& total, std::size_t value) noexcept {
    if (value > std::numeric_limits<std::size_t>::max() - total) {
        return false;
    }
    total += value;
    return true;
}

bool CheckedCapacity(
    std::size_t& total,
    std::size_t count,
    std::size_t elementSize) noexcept {
    return elementSize == 0 ||
           (count <= std::numeric_limits<std::size_t>::max() / elementSize &&
            CheckedAdd(total, count * elementSize));
}

void SaturatingAdd(std::size_t& total, std::size_t value) noexcept {
    if (value > std::numeric_limits<std::size_t>::max() - total) {
        total = std::numeric_limits<std::size_t>::max();
        return;
    }
    total += value;
}

Result<PendingObjectAccounting> AccountingOverflow() {
    return Result<PendingObjectAccounting>::Failure(
        "resource.pending_object_size_overflow",
        "Prepared resource object accounting overflowed.");
}

}  // namespace

Result<PendingObjectAccounting> CalculatePendingObjectAccounting(
    const PendingUpdate& candidate) {
    PendingObjectAccounting result;
    result.CandidateBytes = sizeof(PendingUpdate);
    if (!CheckedCapacity(
            result.PreparedPayloadArrayBytes,
            candidate.Payloads.capacity(),
            sizeof(PreparedPayload)) ||
        !CheckedCapacity(
            result.RetiredResourceArrayBytes,
            candidate.RetiredResources.capacity(),
            sizeof(Resource)) ||
        !CheckedCapacity(
            result.PathStorageBytes,
            candidate.Relative.native().capacity(),
            sizeof(std::filesystem::path::value_type)) ||
        !CheckedCapacity(
            result.PathStorageBytes,
            candidate.CandidateCachePath.native().capacity(),
            sizeof(std::filesystem::path::value_type)) ||
        !CheckedCapacity(
            result.PathStorageBytes,
            candidate.PublishedCachePath.native().capacity(),
            sizeof(std::filesystem::path::value_type))) {
        return AccountingOverflow();
    }
    for (const auto& payload : candidate.Payloads) {
        if (payload.Replacement != nullptr &&
            (!CheckedAdd(result.ReplacementMetadataBytes,
                         sizeof(detail::ManagedResourcePayload)) ||
             !CheckedAdd(result.ReplacementMetadataBytes,
                         payload.Replacement->Address.capacity()) ||
             !CheckedAdd(result.ReplacementMetadataBytes,
                         payload.Replacement->SourceKey.capacity()) ||
             !CheckedAdd(result.ReplacementMetadataBytes,
                         payload.Replacement->ManagedAddressKey.capacity()))) {
            return AccountingOverflow();
        }
        if (!CheckedAdd(
                result.ManagedAddressKeyBytes,
                payload.ManagedAddressKey.capacity()) ||
            !CheckedAdd(
                result.DecodedObjectBytes,
                payload.PreparedValue().Storage().Size)) {
            return AccountingOverflow();
        }
    }
    if (candidate.Maintenance.has_value() &&
        (!CheckedCapacity(
             result.MaintenancePathBytes,
             candidate.Maintenance->Source.native().capacity(),
             sizeof(std::filesystem::path::value_type)) ||
         !CheckedCapacity(
             result.MaintenancePathBytes,
             candidate.Maintenance->Destination.native().capacity(),
             sizeof(std::filesystem::path::value_type)) ||
         !CheckedAdd(
             result.MaintenancePathBytes,
             candidate.Maintenance->SourceKey.capacity()))) {
        return AccountingOverflow();
    }
    for (const auto value : {
             result.CandidateBytes,
             result.PreparedPayloadArrayBytes,
             result.RetiredResourceArrayBytes,
             result.PathStorageBytes,
             result.ManagedAddressKeyBytes,
             result.DecodedObjectBytes,
             result.ReplacementMetadataBytes,
             result.MaintenancePathBytes,
         }) {
        if (!CheckedAdd(result.TotalBytes, value)) {
            return AccountingOverflow();
        }
    }
    return Result<PendingObjectAccounting>::Success(std::move(result));
}

Result<ResourceBudgetCharge> CalculateResourceBudgetCharge(
    const PendingUpdate& candidate) {
    ResourceBudgetCharge result;
    result.RetainedPackageBytes = candidate.PackageBytes;
    result.CandidateObjectBytes = candidate.ObjectBytes;
    for (const auto& payload : candidate.Payloads) {
        auto decoded = payload.PreparedValue().Storage().Size;
        if (payload.Replacement != nullptr &&
            (!CheckedAdd(decoded, sizeof(detail::ManagedResourcePayload)) ||
             !CheckedAdd(decoded, payload.Replacement->Address.capacity()) ||
             !CheckedAdd(decoded, payload.Replacement->SourceKey.capacity()) ||
             !CheckedAdd(decoded, payload.Replacement->ManagedAddressKey.capacity()))) {
            return Result<ResourceBudgetCharge>::Failure(
                "resource.budget_charge_overflow",
                "Replacement version storage exceeded the budget value range.");
        }
        if (decoded > result.CandidateObjectBytes) {
            return Result<ResourceBudgetCharge>::Failure(
                "resource.budget_charge_invariant_broken",
                "Managed payload replacement bytes exceed candidate object accounting.");
        }
        result.CandidateObjectBytes -= decoded;
    }
    if (!CheckedAdd(result.TotalBytes, result.RetainedPackageBytes) ||
        !CheckedAdd(result.TotalBytes, result.CandidateObjectBytes)) {
        return Result<ResourceBudgetCharge>::Failure(
            "resource.budget_charge_overflow",
            "The non-overlapping resource candidate budget charge overflowed.");
    }
    return Result<ResourceBudgetCharge>::Success(result);
}

RetiredObjectAccounting CalculateRetiredObjectAccounting(
    const PendingUpdate& candidate) noexcept {
    RetiredObjectAccounting result;
    result.CandidateBytes = candidate.ObjectBytes;
    for (const auto& resource : candidate.RetiredResources) {
        if (resource.Payload == nullptr) continue;
        SaturatingAdd(
            result.PayloadObjectBytes,
            sizeof(detail::ManagedResourcePayload));
        try {
            std::shared_lock payloadLock(
                resource.Payload->Mutex, std::try_to_lock);
            if (!payloadLock.owns_lock()) {
                SaturatingAdd(result.BusyPayloads, 1);
                continue;
            }
            SaturatingAdd(
                result.PayloadDynamicBytes,
                resource.Payload->Value.Storage().Size);
            SaturatingAdd(
                result.PayloadDynamicBytes,
                resource.Payload->Address.capacity());
            SaturatingAdd(
                result.PayloadDynamicBytes,
                resource.Payload->SourceKey.capacity());
            SaturatingAdd(
                result.PayloadDynamicBytes,
                resource.Payload->ManagedAddressKey.capacity());
        } catch (...) {
            SaturatingAdd(result.BusyPayloads, 1);
        }
    }
    for (const auto value : {
             result.CandidateBytes,
             result.PayloadObjectBytes,
             result.PayloadDynamicBytes,
         }) {
        SaturatingAdd(result.TotalBytes, value);
    }
    return result;
}

}  // namespace tye::resource_internal
