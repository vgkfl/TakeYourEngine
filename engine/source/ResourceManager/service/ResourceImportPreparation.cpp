#include "ResourceImportPreparation.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <limits>
#include <string_view>

#include <ResourceManager/include/Interface/tye/resource/ResourceBoundary.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceCodec.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <common/include/coreOnly/tye/common/HostBorrowIdentity.hpp>

namespace {
std::atomic<tye::resource_manager_test::ImportOutputAllocationFailureHook> ImportAllocationFailure{nullptr};
}
namespace tye::resource_manager_test {
void SetImportOutputAllocationFailureHook(ImportOutputAllocationFailureHook hook) noexcept {
    ImportAllocationFailure.store(hook, std::memory_order_release);
}
}

namespace tye::resource_internal {

PackageImportSink::PackageImportSink(service::ResourcePackage& package, Resolver resolver,
    OutputAdmission admission)
    : _package(package), _resolver(std::move(resolver)), _admission(std::move(admission)),
      _wireSize(service::ResourcePackageSerializedSize(package)) {
    _retainedBytes = sizeof(package) + package.SourcePath.capacity() +
        package.ImporterModuleId.capacity() + package.ImporterBuildId.capacity() +
        package.ImporterVersion.capacity() + package.Entries.capacity() * sizeof(service::ResourcePackageEntry);
    for (const auto& entry : package.Entries)
        _retainedBytes += entry.Name.capacity() + entry.CatalogId.capacity() +
            entry.CatalogBuildId.capacity() + entry.Payload.capacity();
}

bool PackageImportSink::ContainsName(std::string_view name) const noexcept {
    if (_nameIndex.empty()) {
        return std::any_of(_package.Entries.begin(), _package.Entries.end(),
            [&](const auto& entry) { return entry.Name == name; });
    }
    const auto mask = _nameIndex.size() - 1;
    auto slot = std::hash<std::string_view>{}(name) & mask;
    while (const auto entry = _nameIndex[slot]) {
        if (_package.Entries[entry - 1].Name == name) return true;
        slot = (slot + 1) & mask;
    }
    return false;
}

void PackageImportSink::IndexName(std::vector<std::size_t>& index, std::size_t entry) const noexcept {
    const auto mask = index.size() - 1;
    auto slot = std::hash<std::string_view>{}(_package.Entries[entry].Name) & mask;
    while (index[slot]) slot = (slot + 1) & mask;
    index[slot] = entry + 1;
}

TyeResourceImportSinkV1 PackageImportSink::Api() noexcept {
    return {sizeof(TyeResourceImportSinkV1), TYE_RESOURCE_IMPORTER_VERSION,
            HostCallbackContext<PackageImportSink>::Context(*this),
            [](void* context, std::uint64_t type, TyeResourceEncodingV1* output,
               TyeResourceError* error) -> std::uint32_t {
                auto* self = HostCallbackContext<PackageImportSink>::Resolve(context);
                if (!self) {
                    SetResourceModuleError(error, "resource.import_callback_scope", "The sink requires its original Import callback thread and window.");
                    return 0;
                }
                return self->GetEncoding(type, output, error);
            },
            [](void* context, const TyeResourceEncodedOutputV1* output,
                     TyeResourceError* error) -> std::uint32_t {
                auto* self = HostCallbackContext<PackageImportSink>::Resolve(context);
                if (!self) {
                    SetResourceModuleError(error, "resource.import_callback_scope", "The sink requires its original Import callback thread and window.");
                    return 0;
                }
                if (self->Failed) return 0;
                const auto result = self->AddEncoded(output, error);
                self->Failed = result == 0;
                return result;
            }};
}

std::uint32_t PackageImportSink::GetEncoding(
    TypeId type, TyeResourceEncodingV1* output,
    ResourceModuleError* error) noexcept {
    try {
        if (output == nullptr || output->StructSize < sizeof(*output)) return 0;
        auto resolved = _resolver(type);
        if (!resolved || resolved.Value().Interface == nullptr) {
            SetResourceModuleError(error, "resource.data_catalog_type_missing",
                "No serialization contract is registered for the stable type.");
            return 0;
        }
        const auto schema = resolved.Value().Interface->Schema();
        *output = {sizeof(*output), schema.Version, type, schema.LayoutHash,
            schema.Serialization.FormatVersion,
            static_cast<std::uint32_t>(schema.Serialization.Portability),
            schema.Serialization.ContractHash, schema.Serialization.RuntimeLayoutHash};
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "resource.import_encoding_query_failed",
            "The Host could not resolve an encoding contract.");
        return 0;
    }
}

std::uint32_t PackageImportSink::AddEncoded(
    const TyeResourceEncodedOutputV1* output,
    ResourceModuleError* error) noexcept {
    FailureKind = ImportFailureKind::Retryable;
    const auto deterministicFailure = [&]() noexcept {
        FailureKind = ImportFailureKind::Deterministic;
        return std::uint32_t{0};
    };
    try {
        if (output == nullptr || output->StructSize < sizeof(*output) || output->Reserved != 0 ||
            output->Encoding.StructSize < sizeof(TyeResourceEncodingV1) ||
            output->Name.Size == 0 || !resource_boundary::Text(output->Name) ||
            output->Encoding.StableType == 0 || output->Encoding.SchemaVersion == 0 ||
            !resource_boundary::Range(output->Bytes.Data, output->Bytes.Size)) {
            SetResourceModuleError(error, "resource.import_output_invalid",
                "An imported output requires complete encoded bytes and schema identity.");
            return deterministicFailure();
        }
        service::ResourcePackageEntrySize projected{output->Name.Size, 0, 0, output->Bytes.Size};
        auto wireSize = _wireSize ? service::AppendResourcePackageSerializedSize(
            _wireSize.Value(), _package.Entries.size(), projected) : _wireSize;
        if (!wireSize) {
            SetResourceModuleError(error, wireSize.GetError().Code(), wireSize.GetError().Message());
            return deterministicFailure();
        }
        const auto nameView = resource_boundary::View(output->Name);
        if (nameView.find('#') != std::string_view::npos) {
            SetResourceModuleError(error, "resource.import_output_invalid",
                "An imported output name cannot contain a subresource delimiter.");
            return deterministicFailure();
        }
        auto resolved = _resolver(output->Encoding.StableType);
        if (!resolved || resolved.Value().Interface == nullptr) {
            SetResourceModuleError(error,
                resolved ? "resource.data_catalog_interface_missing" : resolved.GetError().Code(),
                resolved ? "The encoded output has no registered schema." : resolved.GetError().Message());
            return 0;
        }
        const auto& data = *resolved.Value().Interface;
        projected.CatalogIdBytes = resolved.Value().CatalogId.size();
        projected.CatalogBuildIdBytes = resolved.Value().CatalogBuildId.size();
        wireSize = service::AppendResourcePackageSerializedSize(
            _wireSize.Value(), _package.Entries.size(), projected);
        if (!wireSize) {
            SetResourceModuleError(error, wireSize.GetError().Code(), wireSize.GetError().Message());
            return deterministicFailure();
        }
        if (ContainsName(nameView)) {
            SetResourceModuleError(error, "resource.import_output_duplicate",
                "An importer emitted the same subresource name more than once.");
            return deterministicFailure();
        }
        const auto schema = data.Schema();
        const auto& serialization = resolved.Value().Serialization;
        if (output->Encoding.SchemaVersion != schema.Version ||
            output->Encoding.SchemaLayoutHash != resolved.Value().SchemaLayoutHash ||
            output->Encoding.SerializationVersion != serialization.FormatVersion ||
            output->Encoding.SerializationHash != serialization.ContractHash ||
            output->Encoding.Portability != static_cast<std::uint32_t>(serialization.Portability) ||
            (serialization.Portability == ResourceSerializationPortability::TargetAbiBound &&
             output->Encoding.ProducerLayoutHash != serialization.RuntimeLayoutHash)) {
            SetResourceModuleError(error, "resource.import_schema_mismatch",
                "The author's encoded output does not match the registered serialization contract.");
            return deterministicFailure();
        }
        const auto oldCapacity = _package.Entries.capacity();
        const auto grows = _package.Entries.size() == oldCapacity;
        const auto newCapacity = grows ? std::max<std::size_t>(1, oldCapacity * 2) : oldCapacity;
        // The wire entry-count check above bounds this power-of-two projection.
        const auto nameCapacity = std::max<std::size_t>(8,
            std::bit_ceil((_package.Entries.size() + 1) * 2));
        const auto growsIndex = nameCapacity > _nameIndex.size();
        std::uint64_t admittedBytes = _retainedBytes;
        const auto add = [&](std::uint64_t value) {
            if (value > std::numeric_limits<std::uint64_t>::max() - admittedBytes) return false;
            admittedBytes += value;
            return true;
        };
        // Cover the old and new entry arrays during growth, and the new
        // strings/payload and name-index scratch before allocating. Text padding
        // is an explicit staging estimate; handoff adopts actual retained sizes.
        if (newCapacity < oldCapacity || newCapacity >
                std::numeric_limits<std::uint64_t>::max() / sizeof(service::ResourcePackageEntry) ||
            !add(output->Bytes.Size) || !add(output->Name.Size) ||
            !add(resolved.Value().CatalogId.size()) || !add(resolved.Value().CatalogBuildId.size()) ||
            !add(3 * sizeof(std::string)) ||
            !add(_nameIndex.capacity() * sizeof(std::size_t)) ||
            (growsIndex && !add(nameCapacity * sizeof(std::size_t))) ||
            (grows && !add(newCapacity * sizeof(service::ResourcePackageEntry)))) {
            SetResourceModuleError(error, "resource.import_output_size_overflow",
                "Imported output byte accounting overflowed.");
            return deterministicFailure();
        }
        if (_admission) {
            auto admitted = _admission(admittedBytes);
            if (!admitted) {
                SetResourceModuleError(error, admitted.GetError().Code(), admitted.GetError().Message());
                return 0;
            }
        }
        try {
            if (growsIndex) {
                std::vector<std::size_t> index(nameCapacity, 0);
                for (std::size_t entry = 0; entry < _package.Entries.size(); ++entry)
                    IndexName(index, entry);
                _nameIndex.swap(index);
            }
            if (grows) {
                _package.Entries.reserve(newCapacity);
                _retainedBytes += (_package.Entries.capacity() - oldCapacity) * sizeof(service::ResourcePackageEntry);
            }
            service::ResourcePackageEntry entry;
            entry.Name.assign(nameView);
            entry.Type = data.Type();
            entry.SchemaVersion = data.Schema().Version;
            entry.SchemaLayoutHash = resolved.Value().SchemaLayoutHash;
            entry.CatalogId = resolved.Value().CatalogId;
            entry.CatalogBuildId = resolved.Value().CatalogBuildId;
            entry.SerializationFormatVersion =
                resolved.Value().Serialization.FormatVersion;
            entry.SerializationContractHash =
                resolved.Value().Serialization.ContractHash;
            entry.ProducerRuntimeLayoutHash = output->Encoding.ProducerLayoutHash;
            entry.Portability =
                resolved.Value().Serialization.Portability;
            if (output->Bytes.Size != 0) {
                if (const auto hook = ImportAllocationFailure.load(std::memory_order_acquire); hook && hook())
                    throw std::bad_alloc{};
                const auto* begin = static_cast<const std::byte*>(output->Bytes.Data);
                entry.Payload.assign(begin, begin + static_cast<std::size_t>(output->Bytes.Size));
            }
            entry.Checksum = service::Sha256(entry.Payload);
            const auto entryBytes = entry.Name.capacity() + entry.CatalogId.capacity() +
                entry.CatalogBuildId.capacity() + entry.Payload.capacity();
            _package.Entries.push_back(std::move(entry));
            IndexName(_nameIndex, _package.Entries.size() - 1);
            _retainedBytes += entryBytes;
            _wireSize = wireSize;
            return 1;
        } catch (...) {
            SetResourceModuleError(
                error,
                "resource.import_output_allocation_failed",
                "The host could not retain an imported output.");
            return 0;
        }
    } catch (...) {
        SetResourceModuleError(
            error,
            "resource.import_output_exception",
            "The host could not resolve or retain an imported output.");
        return 0;
    }
}

}  // namespace tye::resource_internal
