#include <array>
#include <charconv>
#include <cstdint>
#include <new>
#include <string_view>

#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <resources/include/Support/tye/scene/SceneResourceData.hpp>

namespace {

using namespace tye;

std::uint32_t Import(const TyeResourceImportRequestV1& request,
        const TyeResourceImportSinkV1& output, ResourceModuleError* error) {
        if (request.StructSize < sizeof(TyeResourceImportRequestV1) ||
            request.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION || request.SourceContents.Data == nullptr) {
            SetResourceModuleError(
                error,
                "real.scene.import_request_invalid",
                "Scene importer received an invalid request.");
            return 0;
        }
        const std::string_view source(
            reinterpret_cast<const char*>(request.SourceContents.Data),
            request.SourceContents.Size);
        if (source.starts_with("FAIL")) {
            SetResourceModuleError(
                error,
                "real.scene.import_requested_failure",
                "Scene source requested deterministic import failure.");
            return 0;
        }
        real::SceneResource scene;
        const auto delimiter = source.find(':');
        const auto spawnText = source.substr(0, delimiter);
        const auto versionText = delimiter == std::string_view::npos
                                     ? std::string_view{}
                                     : source.substr(delimiter + 1);
        const auto spawn = std::from_chars(
            spawnText.data(), spawnText.data() + spawnText.size(),
            scene.SpawnCount);
        const auto version = std::from_chars(
            versionText.data(), versionText.data() + versionText.size(),
            scene.SceneVersion);
        if (spawn.ec != std::errc{} || version.ec != std::errc{} ||
            scene.SpawnCount == 0 || scene.SpawnCount > 64 ||
            scene.SceneVersion == 0) {
            SetResourceModuleError(
                error,
                "real.scene.source_invalid",
                "Scene source must contain '<spawn-count>:<version>'.");
            return 0;
        }
        TyeResourceEncodingV1 encoding{};
        encoding.StructSize = sizeof(encoding);
        if (output.GetEncoding == nullptr ||
            output.GetEncoding(output.Context, StableTypeIdOf<real::SceneResource>(), &encoding, error) == 0) return 0;
        if (encoding.SchemaVersion == 1)
            return resource_author::AddEncoded(output, "Main", SceneResourceData<1>{}, &scene, error);
        if (encoding.SchemaVersion == 2)
            return resource_author::AddEncoded(output, "Main", SceneResourceData<2>{}, &scene, error);
        SetResourceModuleError(error, "real.scene.encoding_unsupported", "Scene author supports schema versions 1 and 2.");
        return 0;
    }

}  // namespace

TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(
    TyeResourceImporterV1* output, TyeResourceError* error) noexcept {
    if (output == nullptr || output->StructSize < sizeof(*output)) {
        tye::SetResourceModuleError(error, "real.scene.importer_host_invalid", "Importer output table is incomplete.");
        return 0;
    }
    static const TyeResourceString extensions[] = {{".scene", 6}};
    *output = {sizeof(*output), TYE_RESOURCE_IMPORTER_VERSION, TYE_RESOURCE_IMPORTER_HASH,
        nullptr, {"tye.real.scene.importer", sizeof("tye.real.scene.importer") - 1}, {"real-scene-importer-1", sizeof("real-scene-importer-1") - 1}, {"1.0.0", 5},
        extensions, 1, 0,
        [](void*, const TyeResourceImportRequestV1* request, const TyeResourceImportSinkV1* sink,
           TyeResourceError* diagnostic) -> std::uint32_t {
            if (request == nullptr || sink == nullptr) return 0;
            try {
                if (tye::resource_author::Cancelled(*request)) return 0;
                return Import(*request, *sink, diagnostic);
            } catch (...) {
                tye::SetResourceModuleError(diagnostic, "real.scene.import_exception", "Scene import failed in owner code.");
                return 0;
            }
        }, [](void*) {}};
    return 1;
}
