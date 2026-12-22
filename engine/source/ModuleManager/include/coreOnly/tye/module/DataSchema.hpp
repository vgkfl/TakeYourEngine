#ifndef TYE_CORE_MODULE_MANAGER_BASE_DATA_SCHEMA_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_DATA_SCHEMA_HPP

// Internal kernel contract. This header is never installed for modules.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>

namespace tye {

template <std::size_t Size>
[[nodiscard]] constexpr abi::StringView AbiString(
    const char (&text)[Size]) noexcept {
    static_assert(Size > 0);
    return abi::StringView{text, Size - 1};
}

template <typename Owner, typename Field>
[[nodiscard]] constexpr abi::FieldDescriptor MakeSchemaField(
    abi::StringView name,
    TypeId fieldType,
    std::size_t offset,
    std::uint32_t arrayExtent = 0) noexcept {
    static_assert(std::is_standard_layout_v<Owner>);
    return abi::FieldDescriptor{
        name,
        fieldType,
        static_cast<std::uint32_t>(offset),
        static_cast<std::uint32_t>(sizeof(Field)),
        arrayExtent,
    };
}

constexpr std::uint64_t SchemaHashSeed = 1469598103934665603ull;

[[nodiscard]] constexpr std::uint64_t SchemaHashText(
    std::string_view text,
    std::uint64_t hash = SchemaHashSeed) noexcept {
    for (const char character : text) {
        hash ^= static_cast<unsigned char>(character);
        hash *= 1099511628211ull;
    }
    return hash;
}

[[nodiscard]] constexpr std::uint64_t SchemaHashValue(
    std::uint64_t hash,
    std::uint64_t value) noexcept {
    for (std::size_t index = 0; index < sizeof(value); ++index) {
        hash ^= static_cast<unsigned char>((value >> (index * 8u)) & 0xFFu);
        hash *= 1099511628211ull;
    }
    return hash;
}

template <std::size_t FieldCount>
[[nodiscard]] constexpr std::uint64_t ComputeLayoutHash(
    std::string_view typeName,
    std::uint32_t size,
    std::uint32_t alignment,
    const std::array<abi::FieldDescriptor, FieldCount>& fields) noexcept {
    auto hash = SchemaHashText(typeName);
    hash = SchemaHashValue(hash, size);
    hash = SchemaHashValue(hash, alignment);
    for (const auto& field : fields) {
        hash = SchemaHashText(
            std::string_view(field.Name.Data, field.Name.Size), hash);
        hash = SchemaHashValue(hash, field.Type);
        hash = SchemaHashValue(hash, field.Offset);
        hash = SchemaHashValue(hash, field.Size);
        hash = SchemaHashValue(hash, field.ArrayExtent);
    }
    return hash;
}

template <typename T>
[[nodiscard]] constexpr std::uint32_t DataTypeFlagSet() noexcept {
    std::uint32_t flags = abi::DataTypeNone;
    if constexpr (std::is_standard_layout_v<T>) {
        flags |= abi::DataTypeStandardLayout;
    }
    if constexpr (std::is_trivially_copyable_v<T>) {
        flags |= abi::DataTypeTriviallyCopyable;
    }
    if constexpr (std::is_trivially_destructible_v<T>) {
        flags |= abi::DataTypeTriviallyDestructible;
    }
    return flags;
}


template <typename T, std::size_t FieldCount>
[[nodiscard]] constexpr abi::DataTypeDescriptor MakeDataTypeDescriptor(
    TypeId type,
    abi::StringView name,
    std::uint32_t schemaVersion,
    const std::array<abi::FieldDescriptor, FieldCount>& fields) noexcept {
    return abi::DataTypeDescriptor{
        type,
        name,
        schemaVersion,
        static_cast<std::uint32_t>(sizeof(T)),
        static_cast<std::uint32_t>(alignof(T)),
        DataTypeFlagSet<T>(),
        ComputeLayoutHash(
            std::string_view(name.Data, name.Size),
            static_cast<std::uint32_t>(sizeof(T)),
            static_cast<std::uint32_t>(alignof(T)),
            fields),
        fields.empty() ? nullptr : fields.data(),
        static_cast<std::uint32_t>(fields.size()),
    };
}

#define TYE_SCHEMA_FIELD(OWNER, FIELD, TYPE_ID_VALUE)                     \
    ::tye::MakeSchemaField<OWNER, decltype(OWNER::FIELD)>(                 \
        ::tye::AbiString(#FIELD),                                          \
        (TYPE_ID_VALUE),                                                   \
        offsetof(OWNER, FIELD))

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_DATA_SCHEMA_HPP
