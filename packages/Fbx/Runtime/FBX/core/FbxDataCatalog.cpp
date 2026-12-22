#include <FBX/include/Support/tye/fbx/FbxDataCatalogImplementation.inl>

TYE_RESOURCE_EXPORT std::uint32_t TYE_GetResourceCatalogV1(
    TyeResourceCatalogV1* output, TyeResourceError* error) noexcept {
    static const tye::fbx_data::MeshResourceData mesh;
    static const tye::fbx_data::MaterialResourceData material;
    static const tye::fbx_data::SkeletonResourceData skeleton;
    static const tye::fbx_data::SkinResourceData skin;
    static const tye::fbx_data::ClipResourceData clip;
    static const std::array entries{
        tye::resource_author::LocalCatalogEntry{&mesh,
            tye::RuntimeTypeRequestOf<tye::fbx_data::Mesh>(),
            {tye::fbx_data::Mesh::TyeStableTypeName, sizeof("tye.fbx.mesh") - 1}},
        tye::resource_author::LocalCatalogEntry{&material,
            tye::RuntimeTypeRequestOf<tye::fbx_data::Material>(),
            {tye::fbx_data::Material::TyeStableTypeName, sizeof("tye.fbx.material") - 1}},
        tye::resource_author::LocalCatalogEntry{&skeleton,
            tye::RuntimeTypeRequestOf<tye::fbx_data::Skeleton>(),
            {tye::fbx_data::Skeleton::TyeStableTypeName, sizeof("tye.fbx.skeleton") - 1}},
        tye::resource_author::LocalCatalogEntry{&skin,
            tye::RuntimeTypeRequestOf<tye::fbx_data::Skin>(),
            {tye::fbx_data::Skin::TyeStableTypeName, sizeof("tye.fbx.skin") - 1}},
        tye::resource_author::LocalCatalogEntry{&clip,
            tye::RuntimeTypeRequestOf<tye::fbx_data::Clip>(),
            {tye::fbx_data::Clip::TyeStableTypeName, sizeof("tye.fbx.clip") - 1}},
    };
    return tye::resource_author::Catalog<entries.size()>::Publish(output, error,
        {"tye.fbx.catalog", sizeof("tye.fbx.catalog") - 1},
        {"tye-fbx-catalog-3", sizeof("tye-fbx-catalog-3") - 1}, entries);
}
