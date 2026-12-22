#ifndef TYE_RESOURCE_IMPORT_PREPARATION_HPP
#define TYE_RESOURCE_IMPORT_PREPARATION_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::detail {
class ResourceCodec;
}

namespace tye::service {
struct ResourcePackage;
}

namespace tye::resource_internal {

enum class ImportFailureKind : std::uint8_t { Retryable, Deterministic };

class PackageImportSink final {
public:
    struct ResolvedData final {
        const detail::ResourceCodec* Interface = nullptr;
        std::shared_ptr<void> CatalogLease;
        std::string CatalogId;
        std::string CatalogBuildId;
        std::uint64_t SchemaLayoutHash = 0;
        ResourceSerializationContract Serialization;
    };

    using Resolver = std::function<Result<ResolvedData>(TypeId)>;
    using OutputAdmission = std::function<Result<void>(std::uint64_t)>;

    PackageImportSink(service::ResourcePackage& package, Resolver resolver,
        OutputAdmission admission = {});

    [[nodiscard]] TyeResourceImportSinkV1 Api() noexcept;
    std::uint32_t GetEncoding(TypeId type, TyeResourceEncodingV1* output,
                              ResourceModuleError* error) noexcept;
    std::uint32_t AddEncoded(const TyeResourceEncodedOutputV1* output,
                             ResourceModuleError* error) noexcept;

    bool Failed = false;
    ImportFailureKind FailureKind = ImportFailureKind::Retryable;

private:
    [[nodiscard]] bool ContainsName(std::string_view name) const noexcept;
    void IndexName(std::vector<std::size_t>& index, std::size_t entry) const noexcept;

    service::ResourcePackage& _package;
    Resolver _resolver;
    OutputAdmission _admission;
    std::uint64_t _retainedBytes = 0;
    Result<std::uint64_t> _wireSize;
    // One-based entry indices survive entry-array growth, including SSO moves.
    // This scratch belongs to the Import callback and its original reservation.
    std::vector<std::size_t> _nameIndex;
};

}  // namespace tye::resource_internal

#endif  // TYE_RESOURCE_IMPORT_PREPARATION_HPP
