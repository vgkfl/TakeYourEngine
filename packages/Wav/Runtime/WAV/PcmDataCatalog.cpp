#include <WAV/include/Support/tye/wav/PcmDataCatalogImplementation.inl>

TYE_RESOURCE_EXPORT std::uint32_t TYE_GetResourceCatalogV1(TyeResourceCatalogV1* output, TyeResourceError* error) noexcept {
    static const tye::wav::PcmResourceData codec;
    static const std::array entries{tye::resource_author::LocalCatalogEntry{
        &codec, tye::RuntimeTypeRequestOf<tye::wav::Pcm>(), {"tye.audio.pcm", 13}}};
    return tye::resource_author::Catalog<1>::Publish(output, error,
        {"tye.wav.catalog", 15}, {"tye-wav-pcm-1", 13}, entries);
}
