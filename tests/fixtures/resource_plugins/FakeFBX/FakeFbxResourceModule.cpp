#include <filesystem>
#include <fstream>
#include <thread>
#include <array>
#include <cstddef>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include "FakeImportAuthor.generated.hpp"
#include "tests/fixtures/resource_plugins/FakeFBX/core/FakeAnimationResourceData.hpp"

namespace {

std::uint32_t Import(
        const TyeResourceImportRequestV1& request,
        const TyeResourceImportSinkV1& output,
        tye::ResourceModuleError* error) {
        if (request.StructSize < sizeof(TyeResourceImportRequestV1) ||
            request.SourceContents.Data == nullptr) {
            tye::SetResourceModuleError(
                error,
                "fake_fbx.request_invalid",
                "FakeFBX received an invalid import request.");
            return 0;
        }
        const std::string_view source(
            reinterpret_cast<const char*>(request.SourceContents.Data),
            request.SourceContents.Size);
        if (source.starts_with("BLOCK")) {
            const std::filesystem::path path(std::string(tye::resource_author::Text(request.SourcePath)));
            std::ofstream(path.string() + ".entered").put('1');
            std::error_code fileError;
            while (!std::filesystem::exists(path.string() + ".release", fileError)) {
                if (!source.starts_with("BLOCK_UNCOOPERATIVE") &&
                    tye::resource_author::Cancelled(request)) {
                    tye::SetResourceModuleError(error, "resource.import_cancelled", "FakeFBX import cancelled.");
                    return 0;
                }
                std::this_thread::yield();
            }
        }
        if (source.starts_with("FAIL")) {
            tye::SetResourceModuleError(
                error,
                "fake_fbx.intentional_failure",
                "The FakeFBX source requested an intentional import failure.");
            return 0;
        }
        if (source.starts_with("RETRY_IO")) {
            const auto marker = std::string(tye::resource_author::Text(request.SourcePath)) + ".retried";
            if (!std::filesystem::exists(marker)) {
                std::ofstream(marker).put('1');
                tye::SetResourceModuleError(error, "fake_fbx.temporary_io", "The first dependency read is temporarily unavailable.");
                return 0;
            }
        }
        std::uint32_t vertexCount = 3;
        if (!source.empty()) {
            const auto parsed = std::from_chars(
                source.data(), source.data() + source.size(), vertexCount);
            const auto maximum = std::getenv("TYE_TEST_VIEW_BENCHMARK") ? 65536u : 64u;
            if (parsed.ec != std::errc{} || vertexCount < 3 || vertexCount > maximum) {
                vertexCount = 3;
            }
        }

        tye::fake_data::Mesh mesh;
        mesh.Label = "Body";
        mesh.UploadState.Token = 0xDEADBEEFu;
        mesh.Vertices.reserve(vertexCount);
        for (std::uint32_t index = 0; index < vertexCount; ++index) {
            mesh.Vertices.push_back(tye::fake_data::Vertex{
                static_cast<float>(index),
                static_cast<float>(index * 2),
                static_cast<float>(index * 3),
            });
        }
        mesh.Indices = {0, 1, 2};

        if (source.starts_with("SCHEMAFAIL")) {
            TyeResourceEncodingV1 encoding{}; encoding.StructSize = sizeof(encoding);
            if (!output.GetEncoding(output.Context, tye::StableTypeIdOf<tye::fake_data::Mesh>(), &encoding, error)) return 0;
            ++encoding.SchemaVersion;
            const std::array<std::byte, 1> bytes{};
            TyeResourceEncodedOutputV1 encoded{};
            encoded.StructSize = sizeof(encoded);
            encoded.Name = {"Body", 4};
            encoded.Encoding = encoding;
            encoded.Bytes = {bytes.data(), bytes.size()};
            return output.AddEncoded(output.Context, &encoded, error);
        }

        tye::fake_data::Animation animation;
        animation.Label = "Idle";
        animation.Keyframes = {0.0f, 0.5f, 1.0f};
        if ((source.find("OMIT_BODY") == std::string_view::npos &&
             tye::resource_author::AddEncoded(output, "Body",
                tye::generated_resource_data::tye_fake_primary_data::tye__fake_data__MeshAdapter, &mesh, error) == 0) ||
            tye::resource_author::AddEncoded(output, "Idle",
                tye::fake_data::AnimationResourceData{}, &animation, error) == 0) {
            return 0;
        }
        return 1;
    }

}  // namespace

TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(
    TyeResourceImporterV1* output, TyeResourceError* error) noexcept {
    if (output == nullptr || output->StructSize < sizeof(*output)) {
        tye::SetResourceModuleError(error, "fake_fbx.host_invalid", "Importer output table is incomplete.");
        return 0;
    }
    static const TyeResourceString extensions[] = {{".fbx", 4}};
    *output = {sizeof(*output), TYE_RESOURCE_IMPORTER_VERSION, TYE_RESOURCE_IMPORTER_HASH,
        nullptr, {"tye.fake_fbx", 12}, {"fake-fbx-build-1", 16}, {"1.0.0", 5},
        extensions, 1, 0,
        [](void*, const TyeResourceImportRequestV1* request, const TyeResourceImportSinkV1* sink,
           TyeResourceError* diagnostic) -> std::uint32_t {
            if (request == nullptr || sink == nullptr) return 0;
            try { return Import(*request, *sink, diagnostic); }
            catch (...) {
                tye::SetResourceModuleError(diagnostic, "fake_fbx.import_exception", "FakeFBX import failed in owner code.");
                return 0;
            }
        }, [](void*) {}};
    return 1;
}
