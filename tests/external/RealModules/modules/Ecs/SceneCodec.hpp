#pragma once
#include <cstdio>
#include <cstdlib>
#include <Ecs/include/Interface/tye/ecs/SceneView.h>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <resources/include/Support/tye/scene/SceneResourceData.hpp>

namespace {
void SceneTrace(char event) noexcept {
    if (const auto* path = std::getenv("TYE_REAL_SCENE_OWNER_TRACE"))
        if (auto* file = std::fopen(path, "ab")) { std::fputc(event, file); std::fclose(file); }
}
// This is the actual owner-local object. No consumer receives a native token.
struct ScenePayload { TyeRealSceneViewElementV1 Value; };
static_assert(sizeof(ScenePayload) == sizeof(tye::real::SceneResource));
static_assert(alignof(ScenePayload) == alignof(tye::real::SceneResource));
static_assert(offsetof(ScenePayload, Value) == 0);
static_assert(offsetof(TyeRealSceneViewElementV1, SpawnCount) == offsetof(tye::real::SceneResource, SpawnCount));
static_assert(offsetof(TyeRealSceneViewElementV1, SceneVersion) == offsetof(tye::real::SceneResource, SceneVersion));

class ScenePayloadData final : public tye::IResourceData {
public:
    tye::TypeId Type() const noexcept override { return Encoding.Type(); }
    tye::ResourceSchemaView Schema() const noexcept override { return Encoding.Schema(); }
    std::size_t Size() const noexcept override { return sizeof(ScenePayload); }
    std::size_t Alignment() const noexcept override { return alignof(ScenePayload); }
    std::uint32_t Serialize(const void* object, tye::ResourceWriter& writer, tye::ResourceModuleError* error) const noexcept override {
        if (!object) return 0;
        const auto& value = static_cast<const ScenePayload*>(object)->Value;
        return tye::resource_serialization::Write(writer, value.SpawnCount, error) &&
               tye::resource_serialization::Write(writer, value.SceneVersion, error);
    }
    std::uint32_t Deserialize(tye::ResourceReader& reader, tye::ResourceObjectStorage storage,
                              tye::ResourceModuleError* error) const noexcept override {
        if (!Valid(storage) || reader.SourceSchemaVersion() != Schema().Version) {
            tye::SetResourceModuleError(error, "real.scene.payload_schema", "Scene owner storage/schema mismatch.");
            return 0;
        }
        auto* value = std::construct_at(static_cast<ScenePayload*>(storage.Data));
        if (!tye::resource_serialization::Read(reader, value->Value.SpawnCount, error) ||
            !tye::resource_serialization::Read(reader, value->Value.SceneVersion, error)) {
            std::destroy_at(value); return 0;
        }
        SceneTrace('D');
        return 1;
    }
    std::uint32_t CopyConstruct(const void* object, tye::ResourceObjectStorage storage,
                                tye::ResourceModuleError*) const noexcept override {
        if (!object || !Valid(storage)) return 0;
        std::construct_at(static_cast<ScenePayload*>(storage.Data), *static_cast<const ScenePayload*>(object));
        return 1;
    }
    std::uint32_t MoveConstruct(void* object, tye::ResourceObjectStorage storage,
                                tye::ResourceModuleError* error) const noexcept override { return CopyConstruct(object, storage, error); }
    void Destroy(void* object) const noexcept override {
        if (object) { std::destroy_at(static_cast<ScenePayload*>(object)); SceneTrace('R'); }
    }
private:
    static bool Valid(tye::ResourceObjectStorage s) noexcept {
        return s.Data && s.Size >= sizeof(ScenePayload) && s.Alignment >= alignof(ScenePayload) &&
               reinterpret_cast<std::uintptr_t>(s.Data) % alignof(ScenePayload) == 0;
    }
    // Metadata only: the two real C fields have exactly the catalog's declared
    // offsets, sizes and alignment, for both schema/serialization versions.
    SceneResourceData<TYE_REAL_MODULE_GENERATION> Encoding;
};

struct SceneCodecOwner {
    SceneCodecOwner() { SceneTrace('O'); }
    ~SceneCodecOwner() { SceneTrace('X'); }
    ScenePayloadData Data;
    tye::resource_author::CatalogCodec Codec{Data, tye::RuntimeTypeRequestOf<ScenePayload>(), Data.Schema().Name};
    struct Guard { const ScenePayload* Payload; };
    TyeResourceViewContractV1 View() noexcept {
        TyeResourceViewContractV1 view{};
        view.StructSize = sizeof(view); view.ArrayCount = 1;
        view.Key = {TYE_REAL_SCENE_VIEW_ID, TYE_REAL_SCENE_VIEW_HASH, TYE_REAL_SCENE_VIEW_VERSION, 0};
        view.Arrays[0] = {TYE_REAL_SCENE_ARRAY_ID, TYE_REAL_SCENE_ELEMENT_FORMAT, 8, 4};
        view.Context = this;
        view.Export = [](void*, const void* object, TyeResourceViewExportV1* out, TyeResourceError*) -> std::uint32_t {
            if (!object || !out) return 0;
            auto* guard = new (std::nothrow) Guard{static_cast<const ScenePayload*>(object)};
            if (!guard) return 0;
            *out = {}; out->StructSize = sizeof(*out); out->ArrayCount = 1; out->Guard = guard;
            out->Arrays[0] = {{TYE_REAL_SCENE_ARRAY_ID, TYE_REAL_SCENE_ELEMENT_FORMAT, 8, 4},
                             &guard->Payload->Value, 8, 1, 8};
            SceneTrace('V');
            return 1;
        };
        view.ReleaseGuard = [](void*, void* guard) { delete static_cast<Guard*>(guard); SceneTrace('v'); };
        return view;
    }
};
}
