#ifndef TYE_RESOURCE_RESOURCE_SERIALIZATION_HPP
#define TYE_RESOURCE_RESOURCE_SERIALIZATION_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::resource_serialization {

template <typename T>
inline constexpr bool AlwaysFalse = false;

template <typename T>
bool Write(
    ResourceWriter& writer,
    const T& value,
    ResourceModuleError* error) noexcept;

template <typename T>
bool Read(
    ResourceReader& reader,
    T& value,
    ResourceModuleError* error) noexcept;

inline bool Fail(
    ResourceModuleError* error,
    std::string_view code,
    std::string_view message) noexcept {
    SetResourceModuleError(error, code, message);
    return false;
}

template <typename T>
bool WriteScalar(ResourceWriter& writer, const T& value) noexcept {
    static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
    return writer.WriteBytes(&value, sizeof(value));
}

template <typename T>
bool ReadScalar(ResourceReader& reader, T& value) noexcept {
    static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
    return reader.ReadBytes(&value, sizeof(value));
}

template <typename T>
bool Write(
    ResourceWriter& writer,
    const T& value,
    ResourceModuleError* error) noexcept {
    if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
        if (!WriteScalar(writer, value)) {
            return Fail(error, "resource.serialize_write_failed", "Could not write a scalar field.");
        }
        return true;
    } else if constexpr (std::is_same_v<T, std::string>) {
        const auto size = static_cast<std::uint64_t>(value.size());
        return Write(writer, size, error) &&
               (size == 0 || writer.WriteBytes(value.data(), value.size()));
    } else if constexpr (requires { typename T::value_type; value.size(); value.data(); } &&
                         requires { std::tuple_size<T>::value; }) {
        for (const auto& item : value) {
            if (!Write(writer, item, error)) {
                return false;
            }
        }
        return true;
    } else if constexpr (requires { typename T::value_type; value.size(); value.begin(); } &&
                         requires(T mutableValue, typename T::value_type item) {
                             mutableValue.push_back(item);
                         }) {
        const auto size = static_cast<std::uint64_t>(value.size());
        if (!Write(writer, size, error)) {
            return false;
        }
        for (const auto& item : value) {
            if (!Write(writer, item, error)) {
                return false;
            }
        }
        return true;
    } else if constexpr (requires { value.has_value(); *value; }) {
        const std::uint8_t present = value.has_value() ? 1 : 0;
        return Write(writer, present, error) &&
               (!value.has_value() || Write(writer, *value, error));
    } else {
        static_assert(AlwaysFalse<T>, "Unsupported serializable Resource Data field type.");
    }
}

template <typename T>
bool Read(
    ResourceReader& reader,
    T& value,
    ResourceModuleError* error) noexcept {
    if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
        if (!ReadScalar(reader, value)) {
            return Fail(error, "resource.deserialize_truncated", "A scalar field is truncated.");
        }
        return true;
    } else if constexpr (std::is_same_v<T, std::string>) {
        std::uint64_t size = 0;
        if (!Read(reader, size, error) || size > reader.Remaining()) {
            return Fail(error, "resource.deserialize_invalid_string", "A string field has an invalid length.");
        }
        try {
            value.resize(static_cast<std::size_t>(size));
        } catch (...) {
            return Fail(error, "resource.deserialize_allocation_failed", "Could not allocate a string field.");
        }
        return size == 0 || reader.ReadBytes(value.data(), value.size());
    } else if constexpr (requires { typename T::value_type; value.size(); value.data(); } &&
                         requires { std::tuple_size<T>::value; }) {
        for (auto& item : value) {
            if (!Read(reader, item, error)) {
                return false;
            }
        }
        return true;
    } else if constexpr (requires { typename T::value_type; value.size(); value.begin(); } &&
                         requires(T mutableValue, typename T::value_type item) {
                             mutableValue.push_back(item);
                         }) {
        std::uint64_t size = 0;
        if (!Read(reader, size, error) || size > reader.Remaining()) {
            return Fail(error, "resource.deserialize_invalid_vector", "A vector field has an invalid length.");
        }
        try {
            value.clear();
            value.reserve(static_cast<std::size_t>(size));
            for (std::uint64_t index = 0; index < size; ++index) {
                typename T::value_type item{};
                if (!Read(reader, item, error)) {
                    return false;
                }
                value.push_back(std::move(item));
            }
        } catch (...) {
            return Fail(error, "resource.deserialize_allocation_failed", "Could not allocate a vector field.");
        }
        return true;
    } else if constexpr (requires { value.has_value(); value.reset(); value.emplace(); }) {
        std::uint8_t present = 0;
        if (!Read(reader, present, error) || present > 1) {
            return Fail(error, "resource.deserialize_invalid_optional", "An optional field has an invalid marker.");
        }
        if (present == 0) {
            value.reset();
            return true;
        }
        value.emplace();
        return Read(reader, *value, error);
    } else {
        static_assert(AlwaysFalse<T>, "Unsupported serializable Resource Data field type.");
    }
}

template <typename T>
[[nodiscard]] TypeId FieldTypeId() noexcept {
    return TypeIdOf<T>();
}

}  // namespace tye::resource_serialization

#endif  // TYE_RESOURCE_RESOURCE_SERIALIZATION_HPP
