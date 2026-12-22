#ifndef TYE_CORE_RESOURCE_DETAIL_RESOURCE_PACKAGE_HPP
#define TYE_CORE_RESOURCE_DETAIL_RESOURCE_PACKAGE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::service {

using ResourceDigest = std::array<std::byte, 32>;

struct ResourcePackageEntry final {
    std::string Name;
    TypeId Type = 0;
    std::uint32_t SchemaVersion = 0;
    std::uint64_t SchemaLayoutHash = 0;
    std::string CatalogId;
    std::string CatalogBuildId;
    std::uint32_t SerializationFormatVersion = 1;
    std::uint64_t SerializationContractHash = 0;
    std::uint64_t ProducerRuntimeLayoutHash = 0;
    ResourceSerializationPortability Portability =
        ResourceSerializationPortability::TargetAbiBound;
    std::vector<std::byte> Payload;
    ResourceDigest Checksum{};
    friend bool operator==(const ResourcePackageEntry&, const ResourcePackageEntry&) = default;
};

struct ResourcePackage final {
    std::string SourcePath;
    ResourceDigest SourceHash{};
    std::string ImporterModuleId;
    std::string ImporterBuildId;
    std::string ImporterVersion;
    std::uint64_t CatalogSetFingerprint = 0;
    std::uint64_t TargetAbiFingerprint = 0;
    std::vector<ResourcePackageEntry> Entries;
    friend bool operator==(const ResourcePackage&, const ResourcePackage&) = default;
};

// Wire-format projection only, not an import quota or retained-memory charge.
struct ResourcePackageEntrySize final {
    std::uint64_t NameBytes = 0, CatalogIdBytes = 0, CatalogBuildIdBytes = 0, PayloadBytes = 0;
};
Result<std::uint64_t> ResourcePackageSerializedSize(const ResourcePackage& package,
    const ResourcePackageEntrySize* additional = nullptr);
// Advance a previously validated projection without rescanning retained entries.
Result<std::uint64_t> AppendResourcePackageSerializedSize(std::uint64_t bytes,
    std::size_t entryCount, const ResourcePackageEntrySize& additional);

[[nodiscard]] ResourceDigest Sha256(std::span<const std::byte> data) noexcept;
[[nodiscard]] std::uint64_t CurrentResourceTargetAbiFingerprint() noexcept;
Result<ResourceDigest> Sha256File(const std::filesystem::path& path);
Result<std::vector<std::byte>> ReadBinaryFile(
    const std::filesystem::path& path);
Result<ResourcePackage> ReadResourcePackage(
    const std::filesystem::path& path);
Result<void> WriteResourcePackageAtomically(
    const std::filesystem::path& path,
    const ResourcePackage& package);
bool ReplaceFileAtomically(
    const std::filesystem::path& source,
    const std::filesystem::path& destination,
    std::error_code& error) noexcept;

[[nodiscard]] std::filesystem::path ResourceCachePath(
    const std::filesystem::path& cacheRoot,
    const std::filesystem::path& relativeSource);
[[nodiscard]] std::string DigestHex(const ResourceDigest& digest);

}  // namespace tye::service

#endif  // TYE_CORE_RESOURCE_DETAIL_RESOURCE_PACKAGE_HPP
