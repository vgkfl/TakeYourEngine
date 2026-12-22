#ifndef TYE_RESOURCE_MODULES_FAKE_FBX_DATA_FAKE_ANIMATION_RESOURCE_DATA_HPP
#define TYE_RESOURCE_MODULES_FAKE_FBX_DATA_FAKE_ANIMATION_RESOURCE_DATA_HPP

#include <array>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
#include <ResourceManager/include/Support/tye/resource/ResourceSerialization.hpp>

namespace tye::fake_data {

class AnimationResourceData final : public IResourceData {
public:
    [[nodiscard]] TypeId Type() const noexcept override {
        return MakeTypeId("tye.fake.animation");
    }

    [[nodiscard]] ResourceSchemaView Schema() const noexcept override {
        static const std::array<ResourceFieldSchema, 2> fields{{
            ResourceFieldSchema{
                ResourceStringView{"Label", 5},
                resource_serialization::FieldTypeId<std::string>()},
            ResourceFieldSchema{
                ResourceStringView{"Keyframes", 9},
                resource_serialization::FieldTypeId<std::vector<float>>()},
        }};
        static const std::array<ResourceLayoutField, 2> layout{{
            ResourceLayoutField{
                MakeTypeId("Label"),
                resource_serialization::FieldTypeId<decltype(Animation::Label)>(),
                offsetof(Animation, Label),
                sizeof(decltype(Animation::Label)),
                alignof(decltype(Animation::Label))},
            ResourceLayoutField{
                MakeTypeId("Keyframes"),
                resource_serialization::FieldTypeId<decltype(Animation::Keyframes)>(),
                offsetof(Animation, Keyframes),
                sizeof(decltype(Animation::Keyframes)),
                alignof(decltype(Animation::Keyframes))},
        }};
        return ResourceSchemaView{
            ResourceStringView{"tye.fake.animation", 18},
            1,
            MakeTypeId("tye.fake.animation@1|Label:std::string|Keyframes:std::vector<float>"),
            fields.data(),
            static_cast<std::uint32_t>(fields.size()),
            ResourceSerializationContract{
                1,
                MakeTypeId("tye.serialization.v1|tye.fake.animation@1|Label:std::string|Keyframes:std::vector<float>"),
                MakeResourceRuntimeLayoutHash(
                    MakeTypeId("tye.fake.animation"),
                    1,
                    sizeof(Animation),
                    alignof(Animation),
                    layout),
                ResourceSerializationPortability::TargetAbiBound,
            },
        };
    }

    [[nodiscard]] std::size_t Size() const noexcept override {
        return sizeof(Animation);
    }

    [[nodiscard]] std::size_t Alignment() const noexcept override {
        return alignof(Animation);
    }

    std::uint32_t Serialize(
        const void* object,
        ResourceWriter& writer,
        ResourceModuleError* error) const noexcept override {
        if (object == nullptr) {
            SetResourceModuleError(
                error,
                "resource.serialize_null",
                "Cannot serialize a null Animation.");
            return 0;
        }
        const auto& value = *static_cast<const Animation*>(object);
        return resource_serialization::Write(writer, value.Label, error) &&
                       resource_serialization::Write(
                           writer, value.Keyframes, error)
                   ? 1u
                   : 0u;
    }

    std::uint32_t Deserialize(
        ResourceReader& reader,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {
        if (storage.Data == nullptr || storage.Size < sizeof(Animation) ||
            storage.Alignment < alignof(Animation) ||
            reinterpret_cast<std::uintptr_t>(storage.Data) %
                    alignof(Animation) !=
                0 ||
            reader.SourceSchemaVersion() > 1) {
            SetResourceModuleError(
                error,
                "resource.deserialize_schema_unsupported",
                "Animation storage or source schema is incompatible.");
            return 0;
        }
        Animation* value = nullptr;
        try {
            value = std::construct_at(
                static_cast<Animation*>(storage.Data));
            if (!resource_serialization::Read(
                    reader, value->Label, error) ||
                !resource_serialization::Read(
                    reader, value->Keyframes, error)) {
                std::destroy_at(value);
                return 0;
            }
            return 1;
        } catch (...) {
            if (value != nullptr) {
                std::destroy_at(value);
            }
            SetResourceModuleError(
                error,
                "resource.deserialize_exception",
                "Animation construction threw inside its handwritten adapter.");
            return 0;
        }
    }

    std::uint32_t CopyConstruct(
        const void* object,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {
        if (object == nullptr || storage.Data == nullptr ||
            storage.Size < sizeof(Animation) ||
            storage.Alignment < alignof(Animation)) {
            SetResourceModuleError(
                error,
                "resource.copy_storage_invalid",
                "Animation copy storage is invalid.");
            return 0;
        }
        try {
            std::construct_at(
                static_cast<Animation*>(storage.Data),
                *static_cast<const Animation*>(object));
            return 1;
        } catch (...) {
            SetResourceModuleError(
                error,
                "resource.copy_exception",
                "Animation copy construction threw.");
            return 0;
        }
    }

    std::uint32_t MoveConstruct(
        void* object,
        ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {
        if (object == nullptr || storage.Data == nullptr ||
            storage.Size < sizeof(Animation) ||
            storage.Alignment < alignof(Animation)) {
            SetResourceModuleError(
                error,
                "resource.move_storage_invalid",
                "Animation move storage is invalid.");
            return 0;
        }
        try {
            std::construct_at(
                static_cast<Animation*>(storage.Data),
                std::move(*static_cast<Animation*>(object)));
            return 1;
        } catch (...) {
            SetResourceModuleError(
                error,
                "resource.move_exception",
                "Animation move construction threw.");
            return 0;
        }
    }

    void Destroy(void* object) const noexcept override {
        if (object != nullptr) {
            std::destroy_at(static_cast<Animation*>(object));
        }
    }
};

}  // namespace tye::fake_data

#endif  // TYE_RESOURCE_MODULES_FAKE_FBX_DATA_FAKE_ANIMATION_RESOURCE_DATA_HPP
