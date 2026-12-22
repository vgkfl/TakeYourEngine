#pragma once
#include <ModuleSdk/include/Interface/tye/data/DataLayoutCApi.h>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <bit>
#include <cstddef>
#include <span>
#include <type_traits>

namespace tye {
using DataLayoutField = TyeDataLayoutFieldV1;

// Keep the existing resource native-layout hash algorithm byte-for-byte.
template<class Field>
[[nodiscard]] constexpr std::uint64_t MakeDataLayoutHash(TypeId type,
    std::uint32_t version, std::size_t bytes, std::size_t alignment,
    std::span<const Field> fields) noexcept {
    std::uint64_t value = 1469598103934665603ull;
    const auto mix = [&value](std::uint64_t part) constexpr noexcept {
        value ^= part; value *= 1099511628211ull;
    };
    mix(0x7479652e6c61796full); mix(version); mix(type); mix(bytes);
    mix(alignment); mix(fields.size());
    for (const auto& field : fields) {
        mix(field.Name); mix(field.Type); mix(field.Offset);
        mix(field.Size); mix(field.Alignment);
    }
    return value;
}

[[nodiscard]] constexpr std::uint64_t MakeDataLayoutHash(TypeId type,
    std::uint32_t version,std::size_t bytes,std::size_t alignment,
    std::span<const DataLayoutField> fields) noexcept {
    return MakeDataLayoutHash<DataLayoutField>(type,version,bytes,alignment,fields);
}

template<class T>
[[nodiscard]] constexpr TyeDataLayoutV1 MakeDataLayout(TypeId type,
    std::uint32_t version, TypeId semantics, std::span<const DataLayoutField> fields) noexcept {
    static_assert(std::is_standard_layout_v<T> && std::is_trivially_copyable_v<T>);
    return {sizeof(TyeDataLayoutV1), TYE_DATA_LAYOUT_RECORD_VERSION, type, version,
        static_cast<std::uint32_t>(fields.size()), semantics, sizeof(T), alignof(T),
        MakeDataLayoutHash(type, version, sizeof(T), alignof(T), fields), fields.data()};
}

// Descriptive preparation only: this object owns no grant, data pointer or
// provider lease. A consumer must use its original Host binding/Run borrow.
class PreparedDataLayout final {
public:
    static Result<PreparedDataLayout> Prepare(const TyeDataLayoutV1& required,
                                             const TyeDataLayoutV1& provided) {
        if (!Valid(required) || !Valid(provided))
            return Result<PreparedDataLayout>::Failure("data.layout_invalid", "Invalid fixed data layout descriptor.");
        if (required.Type != provided.Type || required.Version != provided.Version ||
            required.Semantics != provided.Semantics || required.ElementBytes != provided.ElementBytes ||
            required.ElementAlignment != provided.ElementAlignment ||
            required.LayoutHash != provided.LayoutHash || required.FieldCount != provided.FieldCount)
            return Result<PreparedDataLayout>::Failure("data.layout_mismatch", "Fixed data layout or semantics differ.");
        for (std::uint32_t i=0;i<required.FieldCount;++i) {
            const auto& a=required.Fields[i]; const auto& b=provided.Fields[i];
            if (a.Name!=b.Name || a.Type!=b.Type || a.Offset!=b.Offset || a.Size!=b.Size || a.Alignment!=b.Alignment)
                return Result<PreparedDataLayout>::Failure("data.layout_mismatch", "Data fields differ despite the supplied fingerprint.");
        }
        PreparedDataLayout result;
        result._type=required.Type; result._version=required.Version;
        result._semantics=required.Semantics; result._hash=required.LayoutHash;
        result._bytes=required.ElementBytes; result._alignment=required.ElementAlignment;
        return Result<PreparedDataLayout>::Success(result);
    }
    [[nodiscard]] bool IsValid() const noexcept { return _type && _version && _semantics && _hash; }
    [[nodiscard]] std::uint64_t ElementBytes() const noexcept { return _bytes; }
    [[nodiscard]] std::uint64_t ElementAlignment() const noexcept { return _alignment; }
    [[nodiscard]] std::uint64_t LayoutHash() const noexcept { return _hash; }

private:
    static bool Valid(const TyeDataLayoutV1& value) noexcept {
        if(value.StructSize!=sizeof(value) || value.RecordVersion!=TYE_DATA_LAYOUT_RECORD_VERSION ||
            !value.Type || !value.Version || !value.Semantics || !value.LayoutHash || !value.ElementBytes ||
            !std::has_single_bit(value.ElementAlignment) || value.ElementBytes%value.ElementAlignment ||
            !value.FieldCount || value.FieldCount>TYE_DATA_LAYOUT_MAX_FIELDS || !value.Fields) return false;
        const auto address=reinterpret_cast<std::uintptr_t>(value.Fields);
        if(address%alignof(DataLayoutField) || value.FieldCount>(UINTPTR_MAX-address)/sizeof(DataLayoutField))return false;
        for(std::uint32_t i=0;i<value.FieldCount;++i) {
            const auto& field=value.Fields[i];
            if(!field.Name || !field.Type || !field.Size || !std::has_single_bit(field.Alignment) ||
                field.Alignment>value.ElementAlignment || field.Offset%field.Alignment || field.Size%field.Alignment ||
                field.Offset>value.ElementBytes || field.Size>value.ElementBytes-field.Offset) return false;
            for(std::uint32_t j=0;j<i;++j) {
                const auto& old=value.Fields[j];
                if(old.Name==field.Name || (old.Offset<field.Offset+field.Size && field.Offset<old.Offset+old.Size)) return false;
            }
        }
        return value.LayoutHash==MakeDataLayoutHash(value.Type,value.Version,value.ElementBytes,
            value.ElementAlignment,{value.Fields,value.FieldCount});
    }
    TypeId _type=0, _semantics=0;
    std::uint32_t _version=0;
    std::uint64_t _hash=0, _bytes=0, _alignment=0;
};
} // namespace tye
