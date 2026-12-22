#include <WAV/include/Support/tye/wav/PcmDataCatalog.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

extern "C" std::uint32_t TYE_GetResourceImporterV1(TyeResourceImporterV1*, TyeResourceError*) noexcept;
extern "C" std::uint32_t TYE_GetResourceCatalogV1(TyeResourceCatalogV1*, TyeResourceError*) noexcept;

int main() {
    const auto check = [](bool condition) { if (!condition) throw std::runtime_error("WAV codec/parser boundary failed"); };
    TyeResourceImporterV1 importer{}; importer.StructSize = sizeof(importer);
    TyeResourceCatalogV1 catalog{}; catalog.StructSize = sizeof(catalog);
    TyeResourceError error{};
    check(TYE_GetResourceImporterV1(&importer, &error) && TYE_GetResourceCatalogV1(&catalog, &error));
    constexpr std::array<std::uint8_t, 48> wave{
        'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,
        1,0,1,0,128,187,0,0,0,119,1,0,2,0,16,0,'d','a','t','a',4,0,0,0,0,64,0,192};
    std::vector<std::byte> encoded;
    TyeResourceImportSinkV1 sink{};
    sink.StructSize = sizeof(sink); sink.InterfaceVersion = TYE_RESOURCE_IMPORTER_VERSION;
    sink.Context = &encoded;
    sink.AddEncoded = [](void* context, const TyeResourceEncodedOutputV1* value, TyeResourceError*) -> std::uint32_t {
        const auto* begin = static_cast<const std::byte*>(value->Bytes.Data);
        static_cast<std::vector<std::byte>*>(context)->assign(begin, begin + value->Bytes.Size);
        return 1;
    };
    TyeResourceImportRequestV1 request{};
    request.StructSize = sizeof(request); request.InterfaceVersion = TYE_RESOURCE_IMPORTER_VERSION;
    request.SourceContents = {wave.data(), wave.size()};
    check(importer.Import(importer.Context, &request, &sink, &error) && encoded.size() == 20);
    auto validEncoding = encoded;
    auto& codec = catalog.Entries[0];
    void* object = nullptr;
    check(codec.Decode(codec.Context, {encoded.data(), encoded.size()}, 1, &object, &error) && object);
    const auto& pcm = *static_cast<tye::wav::Pcm*>(object);
    check(pcm.Samples == std::vector<float>{.5f, -.5f});
    void* copy = nullptr;
    check(codec.Clone(codec.Context, object, &copy, &error) && copy && copy != object);
    codec.Destroy(codec.Context, object); codec.Destroy(codec.Context, copy);
    for (std::size_t length = 0; length < wave.size(); ++length) {
        encoded.clear();
        request.SourceContents = {wave.data(), length};
        check(!importer.Import(importer.Context, &request, &sink, &error) && encoded.empty());
    }
    // Deterministic single-byte mutations exercise every header, count, format,
    // sample and padding branch through the real C importer and native codec.
    for (std::size_t index = 0; index < wave.size(); ++index) {
        for (const std::uint8_t value : {std::uint8_t(0), std::uint8_t(1), std::uint8_t(127), std::uint8_t(255)}) {
            auto changed = wave; changed[index] = value;
            request.SourceContents = {changed.data(), changed.size()};
            encoded.clear();
            if (!importer.Import(importer.Context, &request, &sink, &error)) { check(encoded.empty()); continue; }
            object = nullptr;
            check(codec.Decode(codec.Context, {encoded.data(), encoded.size()}, 1, &object, &error) && object);
            codec.Destroy(codec.Context, object);
        }
    }
    for (std::size_t length = 0; length < validEncoding.size(); ++length) {
        object = reinterpret_cast<void*>(std::uintptr_t(1));
        check(!codec.Decode(codec.Context, {validEncoding.data(), length}, 1, &object, &error) && !object);
    }
    object = reinterpret_cast<void*>(std::uintptr_t(1));
    check(!codec.Decode(codec.Context, {validEncoding.data(), validEncoding.size()}, 2, &object, &error) && !object);
    importer.Release(importer.Context); catalog.Release(catalog.Context);
}
