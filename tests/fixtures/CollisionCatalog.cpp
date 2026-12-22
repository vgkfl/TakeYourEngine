#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
#include "tests/fixtures/CatalogCollisionData.hpp"
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>

#ifndef TYE_COLLISION_KIND
#error "TYE_COLLISION_KIND is required"
#endif

namespace {

#if TYE_COLLISION_KIND == 1
using CollisionType = tye::fake_data::Mesh;
constexpr char StableName[] = "tye.fixture.mesh_alias";
constexpr char CatalogId[] = "tye.fixture.runtime_collision";
constexpr char BuildId[] = "runtime-collision-build";
#elif TYE_COLLISION_KIND == 2
using CollisionType = tye::fixture::StableCollisionData;
constexpr char StableName[] = "tye.fake.mesh";
constexpr char CatalogId[] = "tye.fixture.stable_collision";
constexpr char BuildId[] = "stable-collision-build";
#else
#error "Unsupported TYE_COLLISION_KIND"
#endif

class CollisionData final : public tye::IResourceData {
public:
    [[nodiscard]] tye::TypeId Type() const noexcept override {
        return tye::MakeTypeId(StableName);
    }

    [[nodiscard]] tye::ResourceSchemaView Schema() const noexcept override {
        return tye::ResourceSchemaView{
            tye::ResourceStringView{StableName, sizeof(StableName) - 1},
            1,
            tye::MakeTypeId(StableName),
            nullptr,
            0,
        };
    }

    [[nodiscard]] std::size_t Size() const noexcept override {
        return sizeof(CollisionType);
    }

    [[nodiscard]] std::size_t Alignment() const noexcept override {
        return alignof(CollisionType);
    }

    std::uint32_t Serialize(
        const void*,
        tye::ResourceWriter&,
        tye::ResourceModuleError* error) const noexcept override {
        tye::SetResourceModuleError(
            error,
            "fixture.collision_not_serializable",
            "The collision fixture cannot serialize Data.");
        return 0;
    }

    std::uint32_t Deserialize(
        tye::ResourceReader&,
        tye::ResourceObjectStorage,
        tye::ResourceModuleError* error) const noexcept override {
        tye::SetResourceModuleError(
            error,
            "fixture.collision_not_deserializable",
            "The collision fixture cannot deserialize Data.");
        return 0;
    }

    std::uint32_t CopyConstruct(
        const void*,
        tye::ResourceObjectStorage,
        tye::ResourceModuleError* error) const noexcept override {
        tye::SetResourceModuleError(
            error,
            "fixture.collision_not_copyable",
            "The collision fixture cannot copy Data.");
        return 0;
    }

    std::uint32_t MoveConstruct(
        void*,
        tye::ResourceObjectStorage,
        tye::ResourceModuleError* error) const noexcept override {
        tye::SetResourceModuleError(
            error,
            "fixture.collision_not_movable",
            "The collision fixture cannot move Data.");
        return 0;
    }

    void Destroy(void* object) const noexcept override {
        if (object != nullptr) {
            std::destroy_at(static_cast<CollisionType*>(object));
        }
    }
};

const CollisionData data;
const std::array entries{
    tye::resource_author::LocalCatalogEntry{&data, tye::RuntimeTypeRequestOf<CollisionType>(),
        {StableName, sizeof(StableName) - 1}}};
} // namespace

TYE_RESOURCE_EXPORT std::uint32_t TYE_GetResourceCatalogV1(
    TyeResourceCatalogV1* output, TyeResourceError* error) noexcept {
    return tye::resource_author::Catalog<1>::Publish(output, error,
        {CatalogId, sizeof(CatalogId) - 1}, {BuildId, sizeof(BuildId) - 1}, entries);
}
