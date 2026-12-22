#include <array>
#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <resources/include/Support/tye/scene/SceneResourceData.hpp>

namespace {
const SceneResourceData data;
const std::array entries{
    tye::resource_author::LocalCatalogEntry{&data, tye::RuntimeTypeRequestOf<tye::real::SceneResource>(),
        {tye::real::SceneResource::TyeStableTypeName, sizeof("tye.real.ecs.scene_resource") - 1}}};
}

TYE_RESOURCE_EXPORT std::uint32_t TYE_GetResourceCatalogV1(
    TyeResourceCatalogV1* output, TyeResourceError* error) noexcept {
    return tye::resource_author::Catalog<1>::Publish(output, error,
        {"tye.real.scene.catalog", sizeof("tye.real.scene.catalog") - 1},
#if TYE_REAL_RESOURCE_LAYOUT_VERSION == 1
        {"real-scene-catalog-1", sizeof("real-scene-catalog-1") - 1},
#else
        {"real-scene-catalog-2", sizeof("real-scene-catalog-2") - 1},
#endif
        entries);
}
