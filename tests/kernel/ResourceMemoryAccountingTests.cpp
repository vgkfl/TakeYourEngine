#include <ResourceManager/include/coreOnly/tye/resource/ResourceMemoryAccounting.hpp>

#include <cstddef>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace {

struct TestContext final {
    int Failures = 0;

    void Check(bool condition, const char* message) {
        if (!condition) {
            ++Failures;
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

std::size_t PathBytes(const std::filesystem::path& path) {
    return path.native().capacity() * sizeof(std::filesystem::path::value_type);
}

}  // namespace

int main() {
    using tye::detail::ManagedResourcePayload;
    using tye::resource_internal::CacheMaintenanceKind;
    using tye::resource_internal::PendingUpdate;
    using tye::resource_internal::CalculatePendingObjectAccounting;
    using tye::resource_internal::CalculateResourceBudgetCharge;
    using tye::resource_internal::CalculateRetiredObjectAccounting;

    TestContext test;
    PendingUpdate candidate;
    candidate.Relative = std::filesystem::path(std::string(37, 'r'));
    candidate.CandidateCachePath = std::filesystem::path(
        std::string(43, 'c'));
    candidate.PublishedCachePath = std::filesystem::path(
        std::string(41, 'p'));
    candidate.Payloads.reserve(3);
    candidate.RetiredResources.reserve(2);
    candidate.Payloads.emplace_back();
    candidate.Payloads.back().ManagedAddressKey = std::string(47, 'k');
    candidate.Maintenance = tye::resource_internal::CacheMaintenanceOperation{
        CacheMaintenanceKind::Remove,
        std::filesystem::path(std::string(29, 's')),
        std::filesystem::path(std::string(31, 'd')),
        0,
        0,
        {},
        std::string(53, 'o'),
        7,
        3,
    };

    const auto accounting = CalculatePendingObjectAccounting(candidate);
    test.Check(accounting.IsSuccess(), "pending accounting should succeed");
    if (accounting) {
        const auto& value = accounting.Value();
        const auto expectedPathBytes =
            PathBytes(candidate.Relative) +
            PathBytes(candidate.CandidateCachePath) +
            PathBytes(candidate.PublishedCachePath);
        const auto expectedMaintenanceBytes =
            PathBytes(candidate.Maintenance->Source) +
            PathBytes(candidate.Maintenance->Destination) +
            candidate.Maintenance->SourceKey.capacity();
        const auto expectedTotal =
            value.CandidateBytes +
            value.PreparedPayloadArrayBytes +
            value.RetiredResourceArrayBytes +
            value.PathStorageBytes +
            value.ManagedAddressKeyBytes +
            value.DecodedObjectBytes +
            value.MaintenancePathBytes;
        test.Check(
            value.CandidateBytes == sizeof(PendingUpdate),
            "pending accounting must include the PendingUpdate object exactly once");
        test.Check(
            value.PreparedPayloadArrayBytes ==
                candidate.Payloads.capacity() *
                    sizeof(tye::resource_internal::PreparedPayload),
            "pending accounting must classify PreparedPayload capacity");
        test.Check(
            value.RetiredResourceArrayBytes ==
                candidate.RetiredResources.capacity() * sizeof(tye::Resource),
            "pending accounting must classify retired resource capacity");
        test.Check(
            value.PathStorageBytes == expectedPathBytes,
            "pending accounting must classify all candidate path capacity");
        test.Check(
            value.ManagedAddressKeyBytes ==
                candidate.Payloads.front().ManagedAddressKey.capacity(),
            "pending accounting must classify managed address key capacity");
        test.Check(
            value.MaintenancePathBytes == expectedMaintenanceBytes,
            "pending accounting must classify maintenance path capacity");
        test.Check(
            value.TotalBytes == expectedTotal,
            "pending accounting total must equal its explicit categories");

        candidate.PackageBytes = 2048;
        candidate.ObjectBytes = value.TotalBytes;
        candidate.SerializedPayloadBytes = 1024;
        const auto unifiedCharge = CalculateResourceBudgetCharge(candidate);
        test.Check(
            unifiedCharge &&
                unifiedCharge.Value().RetainedPackageBytes == 2048 &&
                unifiedCharge.Value().CandidateObjectBytes == value.TotalBytes &&
                unifiedCharge.Value().TotalBytes == 2048 + value.TotalBytes,
            "unified Resource charge must sum only retained package and distinct candidate object storage");
        candidate.PackageBytes = std::numeric_limits<std::size_t>::max();
        candidate.ObjectBytes = 1;
        test.Check(
            !CalculateResourceBudgetCharge(candidate) &&
                CalculateResourceBudgetCharge(candidate).GetError().Code() ==
                    "resource.budget_charge_overflow",
            "unified Resource charge arithmetic must fail closed on overflow");

        const auto resident = std::make_shared<ManagedResourcePayload>(
            tye::detail::ErasedResourceValue{},
            std::string(71, 'a'),
            std::string(73, 's'),
            std::string(79, 'm'));
        candidate.Payloads.front().Payload = resident;
        const auto withResidentPayload =
            CalculatePendingObjectAccounting(candidate);
        test.Check(
            withResidentPayload &&
                withResidentPayload.Value().TotalBytes == value.TotalBytes,
            "pending accounting must not charge an already resident payload");

        candidate.Payloads.front().Replacement =
            std::make_shared<ManagedResourcePayload>(
                tye::detail::ErasedResourceValue{},
                std::string(83, 'a'), std::string(89, 's'), std::string(97, 'm'));
        const auto& replacement = *candidate.Payloads.front().Replacement;
        const auto replacementMetadata = sizeof(ManagedResourcePayload) +
            replacement.Address.capacity() + replacement.SourceKey.capacity() +
            replacement.ManagedAddressKey.capacity();
        const auto versionAccounting = CalculatePendingObjectAccounting(candidate);
        test.Check(
            versionAccounting &&
                versionAccounting.Value().ReplacementMetadataBytes == replacementMetadata &&
                versionAccounting.Value().TotalBytes == value.TotalBytes + replacementMetadata,
            "pending accounting must include complete new version metadata beside the resident version");
        if (versionAccounting) {
            candidate.PackageBytes = 2048;
            candidate.ObjectBytes = versionAccounting.Value().TotalBytes;
            const auto versionCharge = CalculateResourceBudgetCharge(candidate);
            test.Check(
                versionCharge && versionCharge.Value().TotalBytes == 2048 + value.TotalBytes,
                "the replacement version owns its budget; candidate reservation must not double charge it");
        }

        PendingUpdate retired;
        retired.ObjectBytes = 1234;
        retired.RetiredResources.reserve(1);
        tye::Resource retiredResource{};
        retiredResource.Payload = resident;
        retired.RetiredResources.push_back(std::move(retiredResource));
        const auto retiredAccounting =
            CalculateRetiredObjectAccounting(retired);
        const auto expectedDynamic =
            resident->Value.Storage().Size +
            resident->Address.capacity() +
            resident->SourceKey.capacity() +
            resident->ManagedAddressKey.capacity();
        test.Check(
            retiredAccounting.CandidateBytes == retired.ObjectBytes,
            "retired accounting must retain candidate metadata bytes");
        test.Check(
            retiredAccounting.PayloadObjectBytes ==
                sizeof(ManagedResourcePayload),
            "retired accounting must include one fixed payload object");
        test.Check(
            retiredAccounting.PayloadDynamicBytes == expectedDynamic &&
                retiredAccounting.BusyPayloads == 0,
            "retired accounting must include unlocked payload dynamic storage");
        test.Check(
            retiredAccounting.TotalBytes ==
                retired.ObjectBytes +
                    sizeof(ManagedResourcePayload) + expectedDynamic,
            "retired accounting total must combine fixed and dynamic bytes");

        {
            std::unique_lock busyLock(resident->Mutex);
            const auto busyAccounting =
                CalculateRetiredObjectAccounting(retired);
            test.Check(
                busyAccounting.CandidateBytes == retired.ObjectBytes &&
                    busyAccounting.PayloadObjectBytes ==
                        sizeof(ManagedResourcePayload) &&
                    busyAccounting.PayloadDynamicBytes == 0 &&
                    busyAccounting.BusyPayloads == 1 &&
                    busyAccounting.TotalBytes ==
                        retired.ObjectBytes + sizeof(ManagedResourcePayload),
                "busy retired payloads must hide only lock-dependent bytes");
        }
    }

    if (test.Failures != 0) {
        std::cerr << test.Failures << " ResourceMemoryAccounting checks failed\n";
        return 1;
    }
    std::cout << "ResourceMemoryAccounting semantic contract passed\n";
    return 0;
}
