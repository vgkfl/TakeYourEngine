#ifndef TYE_RESOURCE_NATIVE_TYPE_TOKEN_HPP
#define TYE_RESOURCE_NATIVE_TYPE_TOKEN_HPP

#include <type_traits>

namespace tye::resource_detail {

// Local native-type evidence, not a stable resource identity. Hidden linkage
// prevents an ELF/Mach-O loader from coalescing this storage across DSOs.
// The Host must additionally verify the actual callback's code owner/generation.
#if defined(__GNUC__) || defined(__clang__)
#define TYE_RESOURCE_LOCAL_TYPE __attribute__((visibility("hidden")))
#else
#define TYE_RESOURCE_LOCAL_TYPE
#endif
template <typename T>
TYE_RESOURCE_LOCAL_TYPE inline unsigned char NativeTypeStorage;

template <typename T>
[[nodiscard]] TYE_RESOURCE_LOCAL_TYPE const void* NativeTypeToken() noexcept {
    return &NativeTypeStorage<std::remove_cv_t<T>>;
}
#undef TYE_RESOURCE_LOCAL_TYPE

} // namespace tye::resource_detail
#endif
