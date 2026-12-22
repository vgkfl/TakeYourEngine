#include <Image/include/Support/tye/image/ImageDataCatalogImplementation.inl>

#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>

TYE_RESOURCE_EXPORT std::uint32_t TYE_GetResourceCatalogV1(
    TyeResourceCatalogV1* output, TyeResourceError* error) noexcept {
    static const tye::image_data::ImageResourceData image;
    static const std::array entries{
        tye::resource_author::LocalCatalogEntry{
            &image, tye::RuntimeTypeRequestOf<tye::image_data::Image>(),
            {tye::image_data::Image::TyeStableTypeName,
             sizeof("tye.image.rgba8") - 1}},
    };
    return tye::resource_author::Catalog<entries.size()>::Publish(
        output, error, {"tye.image.catalog", sizeof("tye.image.catalog") - 1},
        {"tye-image-catalog-2", sizeof("tye-image-catalog-2") - 1}, entries);
}
