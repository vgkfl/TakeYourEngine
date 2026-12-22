#ifndef TYE_FBX_TEST_SUPPORT_HPP
#define TYE_FBX_TEST_SUPPORT_HPP

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceImporterCApi.h>

extern "C" std::uint32_t TYE_GetResourceCatalogV1(TyeResourceCatalogV1*, TyeResourceError*);
extern "C" std::uint32_t TYE_GetResourceImporterV1(TyeResourceImporterV1*, TyeResourceError*);

namespace tye::fbx_test {

struct Captured {
    std::string Name;
    TyeResourceEncodingV1 Encoding{};
    std::vector<std::byte> Bytes;
};

struct Sink {
    std::vector<Captured> Outputs;
    bool Fail = false;
};

inline std::vector<std::byte> ReadFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot read FBX: " + path);
    const std::string contents(std::istreambuf_iterator<char>{file}, {});
    std::vector<std::byte> bytes;
    bytes.reserve(contents.size());
    for (unsigned char ch : contents) bytes.push_back(static_cast<std::byte>(ch));
    return bytes;
}

inline TyeResourceImportSinkV1 SinkApi(Sink& sink) {
    return {sizeof(TyeResourceImportSinkV1), TYE_RESOURCE_IMPORTER_VERSION,
        &sink, nullptr,
        [](void* context, const TyeResourceEncodedOutputV1* output, TyeResourceError*) -> std::uint32_t {
            auto& target = *static_cast<Sink*>(context);
            if (target.Fail || !output || !output->Bytes.Data || output->Bytes.Size == 0) return 0;
            Captured captured;
            captured.Name.assign(output->Name.Data, output->Name.Size);
            captured.Encoding = output->Encoding;
            const auto* bytes = static_cast<const std::byte*>(output->Bytes.Data);
            captured.Bytes.assign(bytes, bytes + output->Bytes.Size);
            target.Outputs.push_back(std::move(captured));
            return 1;
        }};
}

inline const Captured& Find(const Sink& sink, const std::string& name) {
    for (const auto& output : sink.Outputs) if (output.Name == name) return output;
    throw std::runtime_error("missing encoded output: " + name);
}

inline const TyeResourceCodecV1& CodecFor(const TyeResourceCatalogV1& catalog,
                                          const Captured& output) {
    for (size_t i = 0; i < catalog.EntryCount; ++i) {
        if (catalog.Entries[i].Encoding.StableType == output.Encoding.StableType) {
            assert(catalog.Entries[i].Encoding.SchemaLayoutHash == output.Encoding.SchemaLayoutHash);
            assert(catalog.Entries[i].Encoding.SerializationHash == output.Encoding.SerializationHash);
            return catalog.Entries[i];
        }
    }
    throw std::runtime_error("output lacks registered catalog codec");
}

template <typename T>
class Decoded {
public:
    Decoded(const TyeResourceCatalogV1& catalog, const Captured& output)
        : _codec(CodecFor(catalog, output)) {
        TyeResourceError error{};
        const TyeResourceBytes bytes{output.Bytes.data(), output.Bytes.size()};
        if (!_codec.Decode(_codec.Context, bytes, output.Encoding.SchemaVersion, &_object, &error)) {
            throw std::runtime_error(std::string("decode failed: ") + error.Message);
        }
    }
    Decoded(const Decoded&) = delete;
    Decoded& operator=(const Decoded&) = delete;
    ~Decoded() { _codec.Destroy(_codec.Context, _object); }
    const T& value() const { return *static_cast<T*>(_object); }
private:
    const TyeResourceCodecV1& _codec;
    void* _object = nullptr;
};

inline Sink ImportFile(const TyeResourceImporterV1& importer, const std::string& path,std::string_view metadata={}) {
    const auto bytes = ReadFile(path);
    const TyeResourceImportRequestV1 request{
        sizeof(TyeResourceImportRequestV1), TYE_RESOURCE_IMPORTER_VERSION,
        {path.data(), path.size()}, {path.data(), path.size()},
        {bytes.data(), bytes.size()}, nullptr, nullptr,{metadata.empty()?nullptr:metadata.data(),metadata.size()},metadata.empty()?0u:1u,0};
    Sink sink;
    const auto api = SinkApi(sink);
    TyeResourceError error{};
    if (!importer.Import(importer.Context, &request, &api, &error)) {
        throw std::runtime_error(path + ": " + error.Code + " " + error.Message);
    }
    return sink;
}

} // namespace tye::fbx_test

#endif
