#ifndef TYE_RESOURCE_BOUNDARY_HPP
#define TYE_RESOURCE_BOUNDARY_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <ResourceManager/include/Interface/tye/resource/ResourceImporterCApi.h>

namespace tye::resource_boundary {

// Arithmetic validation of an owner-supplied range, not proof that arbitrary
// memory belongs to the caller. The owner must supply a live buffer of Size.
[[nodiscard]] inline bool Range(const void* data, std::uint64_t size) noexcept {
    return size <= static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()) &&
        (size == 0 || data != nullptr) &&
        (data == nullptr || size <= std::numeric_limits<std::uintptr_t>::max() -
            reinterpret_cast<std::uintptr_t>(data));
}

template <typename T>
[[nodiscard]] inline bool Array(const T* data, std::uint64_t count) noexcept {
    return count <= std::numeric_limits<std::uint64_t>::max() / sizeof(T) &&
        Range(data, count * sizeof(T)) &&
        (count == 0 || reinterpret_cast<std::uintptr_t>(data) % alignof(T) == 0);
}

[[nodiscard]] inline bool Text(TyeResourceString text) noexcept {
    return Range(text.Data, text.Size);
}

// Call only after Text validation. Keeping conversion separate allows callers
// to reject malformed metadata rather than silently treating it as empty.
[[nodiscard]] inline std::string_view View(TyeResourceString text) noexcept {
    return text.Size == 0 ? std::string_view{} :
        std::string_view(text.Data, static_cast<std::size_t>(text.Size));
}

template <std::size_t N>
[[nodiscard]] inline std::string Diagnostic(const char (&text)[N], std::string fallback) {
    if (text[0] == '\0') return fallback;
    const auto end = std::find(text, text + N, '\0');
    return std::string(text, end);
}

} // namespace tye::resource_boundary
#endif
