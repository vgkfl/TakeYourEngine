#pragma once

#include <cerrno>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace tye::common {

// Apple libc++ versions used by the macOS-15 runner provide the integral
// charconv overloads but not floating-point from_chars.  Keep parsing
// locale-independent at the call sites by accepting only the decimal syntax
// used by TYE and validating the complete input after strtof/strtod.
template <typename T>
inline bool ParseFloating(std::string_view text, T& output) noexcept {
    static_assert(std::is_same_v<T, float> || std::is_same_v<T, double>);
    if (text.empty() || text.size() >= 256 || text.front() == '+' ||
        std::isspace(static_cast<unsigned char>(text.front())) != 0)
        return false;

    char buffer[256];
    std::memcpy(buffer, text.data(), text.size());
    buffer[text.size()] = '\0';
    char* end = nullptr;
    errno = 0;
    const T value = [&] {
        if constexpr (std::is_same_v<T, float>) return std::strtof(buffer, &end);
        else return std::strtod(buffer, &end);
    }();
    if (errno == ERANGE || end != buffer + text.size() || !std::isfinite(value))
        return false;
    output = value;
    return true;
}

} // namespace tye::common
