#include "modules/Ecs/SceneCodec.hpp"
#include <vector>
#include <stdexcept>
#include <iostream>

namespace {
void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(std::string(message)); }
TyeResourceByteSinkV1 Sink(std::vector<std::byte>& bytes) {
    return {sizeof(TyeResourceByteSinkV1), 0, &bytes,
        [](void* context, TyeResourceBytes data, TyeResourceError*) -> std::uint32_t {
            try {
                auto& target = *static_cast<std::vector<std::byte>*>(context);
                const auto* begin = static_cast<const std::byte*>(data.Data);
                target.insert(target.end(), begin, begin + data.Size); return 1;
            } catch (...) { return 0; }
        }};
}
}
int main() try {
    SceneCodecOwner owner;
    const auto codec = owner.Codec.Api();
    const SceneResourceData<TYE_REAL_MODULE_GENERATION> catalogData;
    tye::resource_author::CatalogCodec catalog(catalogData, tye::RuntimeTypeRequestOf<tye::real::SceneResource>(), catalogData.Schema().Name);
    const auto encoding = catalog.Api().Encoding;
    Check(codec.Encoding.StableType == encoding.StableType && codec.Encoding.SchemaVersion == encoding.SchemaVersion &&
          codec.Encoding.SchemaLayoutHash == encoding.SchemaLayoutHash && codec.Encoding.SerializationVersion == encoding.SerializationVersion &&
          codec.Encoding.SerializationHash == encoding.SerializationHash && codec.Encoding.Portability == encoding.Portability &&
          codec.Encoding.ProducerLayoutHash == encoding.ProducerLayoutHash, "catalog/provider encoding mismatch");
    const tye::real::SceneResource source{7, 9}; // catalog-owned encoding input, never a payload alias
    std::vector<std::byte> bytes;
    auto sink = Sink(bytes); TyeResourceError error{};
    auto catalogApi = catalog.Api();
    Check(catalogApi.Encode(catalogApi.Context, &source, &sink, &error), "catalog encode");
    void* payload = nullptr;
    Check(codec.Decode(codec.Context, {bytes.data(), bytes.size()}, encoding.SchemaVersion, &payload, &error), "owner decode");
    auto destroy = [&](void* value) { codec.Destroy(codec.Context, value); };
    std::unique_ptr<void, decltype(destroy)> lifetime(payload, destroy);
    const auto view = owner.View();
    TyeResourceViewExportV1 exported{};
    Check(view.Export(view.Context, payload, &exported, &error), "view export");
    auto release = [&](void* value) { view.ReleaseGuard(view.Context, value); };
    std::unique_ptr<void, decltype(release)> guard(exported.Guard, release);
    const auto* value = static_cast<const TyeRealSceneViewElementV1*>(exported.Arrays[0].Data);
    Check(value == &static_cast<ScenePayload*>(payload)->Value && value->SpawnCount == 7 && value->SceneVersion == 9 &&
          exported.ArrayCount == 1 && exported.Arrays[0].Count == 1 && exported.Arrays[0].StrideBytes == 8 &&
          exported.Arrays[0].ExtentBytes == 8 && exported.Guard, "view must expose real C subobject");
    void* clone = nullptr;
    Check(codec.Clone(codec.Context, payload, &clone, &error) && clone != payload, "independent clone");
    std::unique_ptr<void, decltype(destroy)> copy(clone, destroy);
    std::vector<std::byte> roundTrip; auto cloneSink = Sink(roundTrip);
    Check(codec.Encode(codec.Context, clone, &cloneSink, &error) && roundTrip == bytes, "owner serialization roundtrip");
    static_cast<ScenePayload*>(clone)->Value.SpawnCount = 13;
    Check(value->SpawnCount == 7, "clone mutation changed guarded original");
    return 0;
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
