#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>

#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceSerialization.hpp>

#ifndef TYE_REAL_RESOURCE_LAYOUT_VERSION
#define TYE_REAL_RESOURCE_LAYOUT_VERSION 1
#endif

namespace {
using namespace tye;
template <std::uint32_t SchemaVersion = TYE_REAL_RESOURCE_LAYOUT_VERSION>
class SceneResourceData final : public IResourceData {
public:
    [[nodiscard]] TypeId Type() const noexcept override {
        return StableTypeIdOf<real::SceneResource>();
    }

    [[nodiscard]] ResourceSchemaView Schema() const noexcept override {
        static const std::array fields{
            ResourceFieldSchema{
                {"SpawnCount", sizeof("SpawnCount") - 1},
                resource_serialization::FieldTypeId<std::uint32_t>()},
            ResourceFieldSchema{
                {"SceneVersion", sizeof("SceneVersion") - 1},
                resource_serialization::FieldTypeId<std::uint32_t>()},
        };
        static const std::array layout{
            ResourceLayoutField{
                MakeTypeId("SpawnCount"),
                resource_serialization::FieldTypeId<std::uint32_t>(),
                offsetof(real::SceneResource, SpawnCount),
                sizeof(std::uint32_t),
                alignof(std::uint32_t)},
            ResourceLayoutField{
                MakeTypeId("SceneVersion"),
                resource_serialization::FieldTypeId<std::uint32_t>(),
                offsetof(real::SceneResource, SceneVersion),
                sizeof(std::uint32_t),
                alignof(std::uint32_t)},
        };
        return ResourceSchemaView{
            {real::SceneResource::TyeStableTypeName,
             sizeof("tye.real.ecs.scene_resource") - 1},
            SchemaVersion,
            SchemaVersion == 1
                ? MakeTypeId("tye.real.ecs.scene_resource@1|SpawnCount:u32|SceneVersion:u32")
                : MakeTypeId("tye.real.ecs.scene_resource@2|SpawnCount:u32|SceneVersion:u32"),
            fields.data(),
            static_cast<std::uint32_t>(fields.size()),
            ResourceSerializationContract{
                SchemaVersion,
                SchemaVersion == 1 ? MakeTypeId("tye.real.scene.serialization.v1")
                                   : MakeTypeId("tye.real.scene.serialization.v2"),
                MakeResourceRuntimeLayoutHash(
                    StableTypeIdOf<real::SceneResource>(),
                    SchemaVersion,
                    sizeof(real::SceneResource),
                    alignof(real::SceneResource),
                    layout),
                ResourceSerializationPortability::Portable,
            },
        };
    }

    [[nodiscard]] std::size_t Size() const noexcept override {
        return sizeof(real::SceneResource);
    }
    [[nodiscard]] std::size_t Alignment() const noexcept override {
        return alignof(real::SceneResource);
    }

    std::uint32_t Serialize(
        const void* object,
        ResourceWriter& writer,
        ResourceModuleError* error) const noexcept override {
        if (object == nullptr) {
            SetResourceModuleError(
                error, "real.scene.serialize_null", "Scene Resource is null.");
            return 0;
        }
        const auto& value = *static_cast<const real::SceneResource*>(object);
        return resource_serialization::Write(
                   writer, value.SpawnCount, error) &&
                       resource_serialization::Write(
                           writer, value.SceneVersion, error)
                   ? 1u
                   : 0u;
    }

    std::uint32_t Deserialize(
        ResourceReader& reader,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {
        if (!ValidStorage(storage) ||
            reader.SourceSchemaVersion() != SchemaVersion) {
            SetResourceModuleError(
                error,
                "real.scene.deserialize_incompatible",
                "Scene Resource storage or schema is incompatible.");
            return 0;
        }
        auto* value = std::construct_at(
            static_cast<real::SceneResource*>(storage.Data));
        if (!resource_serialization::Read(
                reader, value->SpawnCount, error) ||
            !resource_serialization::Read(
                reader, value->SceneVersion, error)) {
            std::destroy_at(value);
            return 0;
        }
        return 1;
    }

    std::uint32_t CopyConstruct(
        const void* object,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {
        if (object == nullptr || !ValidStorage(storage)) {
            SetResourceModuleError(
                error, "real.scene.copy_invalid", "Scene copy storage is invalid.");
            return 0;
        }
        std::construct_at(
            static_cast<real::SceneResource*>(storage.Data),
            *static_cast<const real::SceneResource*>(object));
        return 1;
    }

    std::uint32_t MoveConstruct(
        void* object,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {
        return CopyConstruct(object, storage, error);
    }

    void Destroy(void* object) const noexcept override {
        if (object != nullptr) {
            std::destroy_at(static_cast<real::SceneResource*>(object));
        }
    }

private:
    static bool ValidStorage(ResourceObjectStorage storage) noexcept {
        return storage.Data != nullptr &&
               storage.Size >= sizeof(real::SceneResource) &&
               storage.Alignment >= alignof(real::SceneResource) &&
               reinterpret_cast<std::uintptr_t>(storage.Data) %
                       alignof(real::SceneResource) ==
                   0;
    }
};

}  // namespace
