#ifndef TYE_ECS_COMPONENT_DATA_SCHEMA_HPP
#define TYE_ECS_COMPONENT_DATA_SCHEMA_HPP

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tye::ecs::data {

enum class FieldKind : std::uint8_t {
    Unsigned32 = 1,
    Unsigned64 = 2,
    Boolean32 = 3,
    Float32 = 4,
    Float3 = 5,
    Int32 = 6,
    Boolean = 7,
    Utf8 = 8,
};

struct Field final {
    std::string_view Name;
    FieldKind Kind;
    std::size_t Offset;
    std::uint32_t Id = 0;
    bool Editable = false;
    bool Transient = false;
    std::uint32_t Capacity = 0; // Utf8 char[N], including the terminating NUL
};

inline constexpr std::uint32_t ArchiveMagic = 0x31444345u; // ECD1
inline constexpr std::size_t MaxArchiveBytes = 1024 * 1024;

inline constexpr std::size_t FieldBytes(FieldKind kind) noexcept {
    switch (kind) {
        case FieldKind::Unsigned32:
        case FieldKind::Boolean32:
        case FieldKind::Float32: return 4;
        case FieldKind::Int32: return 4;
        case FieldKind::Boolean: return 1;
        case FieldKind::Unsigned64: return 8;
        case FieldKind::Float3: return 12;
        case FieldKind::Utf8: return 0; // Requires the field's explicit capacity.
    }
    return 0;
}
inline constexpr std::size_t FieldBytes(const Field& field) noexcept {
    return field.Kind==FieldKind::Utf8 ? (field.Capacity>=2 && field.Capacity<=1024?field.Capacity:0)
        : (field.Capacity?0:FieldBytes(field.Kind));
}
inline bool ValidUtf8(std::string_view text) noexcept {
    for(std::size_t i=0;i<text.size();) {
        auto c=static_cast<unsigned char>(text[i++]);if(!c)return false;
        if(c<128)continue;
        unsigned n=0,value=0,minimum=0;
        if(c>=0xc2 && c<=0xdf){n=1;value=c&31;minimum=0x80;}
        else if(c>=0xe0 && c<=0xef){n=2;value=c&15;minimum=0x800;}
        else if(c>=0xf0 && c<=0xf4){n=3;value=c&7;minimum=0x10000;}
        else return false;
        if(n>text.size()-i)return false;
        while(n--){c=static_cast<unsigned char>(text[i++]);if((c&0xc0)!=0x80)return false;value=(value<<6)|(c&63);}
        if(value<minimum || value>0x10ffff || (value>=0xd800 && value<=0xdfff))return false;
    }
    return true;
}
inline bool ReadUtf8(const void* bytes,std::size_t capacity,std::string_view& output) noexcept {
    const auto* begin=static_cast<const char*>(bytes);
    const auto* end=static_cast<const char*>(std::memchr(bytes,0,capacity));
    if(!end)return false;
    const std::string_view value(begin,end-begin);if(!ValidUtf8(value))return false;
    output=value;return true;
}

inline void Append(std::vector<std::uint8_t>& out, std::uint64_t value,
                   std::size_t bytes) {
    for (std::size_t i = 0; i < bytes; ++i)
        out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

inline bool Take(std::span<const std::uint8_t> bytes, std::size_t& offset,
                 std::size_t count, std::uint64_t& value) noexcept {
    if (count > 8 || offset > bytes.size() || count > bytes.size() - offset)
        return false;
    value = 0;
    for (std::size_t i = 0; i < count; ++i)
        value |= static_cast<std::uint64_t>(bytes[offset + i]) << (i * 8);
    offset += count;
    return true;
}

inline bool ValidField(const Field& field, std::size_t objectBytes) noexcept {
    const auto bytes = FieldBytes(field);
    return field.Id && bytes && field.Offset <= objectBytes &&
        bytes <= objectBytes - field.Offset;
}

template<class T>
constexpr std::uint64_t LayoutHash(std::span<const Field> fields) noexcept {
    std::uint64_t hash = 14695981039346656037ull;
    const auto mix = [&hash](std::uint64_t value) {
        for (std::size_t i = 0; i < 8; ++i) {
            hash ^= static_cast<std::uint8_t>(value >> (i * 8));
            hash *= 1099511628211ull;
        }
    };
    mix(sizeof(T));
    mix(alignof(T));
    for (const auto& field : fields) {
        mix(field.Id);
        mix(static_cast<std::uint8_t>(field.Kind));
        mix(field.Offset);
        if(field.Kind==FieldKind::Utf8)mix(field.Capacity);
        if (field.Transient) mix(0x7472616e7369656eull);
    }
    return hash;
}

inline std::size_t PersistentFieldCount(std::span<const Field> fields) noexcept {
    std::size_t count=0;
    for(const auto& field:fields) if(!field.Transient) ++count;
    return count;
}

template<class T>
bool Encode(const T& value, std::uint64_t typeId, std::uint32_t version,
            std::span<const Field> fields,
            std::vector<std::uint8_t>& output) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if (!typeId || !version || fields.size() > 1024) return false;
    try {
        std::vector<std::uint8_t> next;
        next.reserve(20 + fields.size() * 21);
        Append(next, ArchiveMagic, 4);
        Append(next, typeId, 8);
        Append(next, version, 4);
        Append(next, PersistentFieldCount(fields), 4);
        const auto* source = reinterpret_cast<const std::uint8_t*>(&value);
        for (const auto& field : fields) {
            if (!ValidField(field, sizeof(T))) return false;
            if (field.Transient) continue;
            const auto size = FieldBytes(field);
            if(field.Kind==FieldKind::Utf8) {
                std::string_view text;if(!ReadUtf8(source+field.Offset,size,text))return false;
                Append(next,field.Id,4);Append(next,static_cast<std::uint8_t>(field.Kind),1);Append(next,text.size(),4);
                if(text.size()>MaxArchiveBytes-next.size())return false;
                next.insert(next.end(),text.begin(),text.end());continue;
            }
            Append(next, field.Id, 4);
            Append(next, static_cast<std::uint8_t>(field.Kind), 1);
            Append(next, size, 4);
            if (field.Kind == FieldKind::Boolean) {
                bool value=false;
                std::memcpy(&value, source + field.Offset, sizeof(value));
                Append(next, value?1:0, 1);
                continue;
            }
            if (field.Kind == FieldKind::Unsigned64) {
                std::uint64_t integer = 0;
                std::memcpy(&integer, source + field.Offset, 8);
                Append(next, integer, 8);
                continue;
            }
            for (std::size_t i = 0; i < size; i += 4) {
                std::uint32_t word = 0;
                std::memcpy(&word, source + field.Offset + i, 4);
                if (field.Kind == FieldKind::Boolean32 && word > 1)
                    return false;
                if (field.Kind == FieldKind::Float32 ||
                    field.Kind == FieldKind::Float3) {
                    float scalar = 0;
                    std::memcpy(&scalar, &word, 4);
                    if (!std::isfinite(scalar)) return false;
                }
                Append(next, word, 4);
            }
            if (next.size() > MaxArchiveBytes) return false;
        }
        output.swap(next);
        return true;
    } catch (...) { return false; }
}

template<class T>
bool Decode(std::span<const std::uint8_t> bytes, std::uint64_t typeId,
            std::uint32_t version, std::span<const Field> fields,
            T& output) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if (!typeId || !version || bytes.size() > MaxArchiveBytes ||
        fields.size() > 1024) return false;
    std::size_t offset = 0;
    std::uint64_t magic = 0, storedType = 0, storedVersion = 0, count = 0;
    if (!Take(bytes, offset, 4, magic) || magic != ArchiveMagic ||
        !Take(bytes, offset, 8, storedType) || storedType != typeId ||
        !Take(bytes, offset, 4, storedVersion) || storedVersion != version ||
        !Take(bytes, offset, 4, count) || count != PersistentFieldCount(fields)) return false;
    try {
        T candidate{};
        std::vector<bool> seen(fields.size(), false);
        auto* target = reinterpret_cast<std::uint8_t*>(&candidate);
        for (std::size_t row = 0; row < count; ++row) {
            std::uint64_t id = 0, kind = 0, size = 0;
            if (!Take(bytes, offset, 4, id) || !Take(bytes, offset, 1, kind) ||
                !Take(bytes, offset, 4, size) ||
                offset > bytes.size() || size > bytes.size() - offset)
                return false;
            std::size_t index = 0;
            while (index < fields.size() && fields[index].Id != id) ++index;
            if (index == fields.size() || seen[index] || fields[index].Transient ||
                !ValidField(fields[index], sizeof(T)) ||
                kind != static_cast<std::uint8_t>(fields[index].Kind)) return false;
            seen[index] = true;
            if(fields[index].Kind==FieldKind::Utf8) {
                const auto capacity=FieldBytes(fields[index]);if(size>=capacity)return false;
                const std::string_view text(reinterpret_cast<const char*>(bytes.data()+offset),size);
                if(!ValidUtf8(text))return false;
                std::memset(target+fields[index].Offset,0,capacity);
                if(size)std::memcpy(target+fields[index].Offset,text.data(),size);
                offset+=size;continue;
            }
            if(size!=FieldBytes(fields[index]))return false;
            if (fields[index].Kind == FieldKind::Boolean) {
                std::uint64_t bit=0;
                if(!Take(bytes,offset,1,bit) || bit>1) return false;
                const bool value=bit!=0;
                std::memcpy(target+fields[index].Offset,&value,sizeof(value));
                continue;
            }
            if (fields[index].Kind == FieldKind::Unsigned64) {
                std::uint64_t integer = 0;
                if (!Take(bytes, offset, 8, integer)) return false;
                std::memcpy(target + fields[index].Offset, &integer, 8);
                continue;
            }
            for (std::size_t i = 0; i < size; i += 4) {
                std::uint64_t word = 0;
                if (!Take(bytes, offset, 4, word)) return false;
                const auto bits = static_cast<std::uint32_t>(word);
                if (fields[index].Kind == FieldKind::Float32 ||
                    fields[index].Kind == FieldKind::Float3) {
                    float scalar = 0;
                    std::memcpy(&scalar, &bits, 4);
                    if (!std::isfinite(scalar)) return false;
                }
                std::memcpy(target + fields[index].Offset + i, &bits, 4);
            }
            if (fields[index].Kind == FieldKind::Boolean32) {
                std::uint32_t value = 0;
                std::memcpy(&value, target + fields[index].Offset, 4);
                if (value > 1) return false;
            }
        }
        if (offset != bytes.size()) return false;
        for (std::size_t i=0;i<fields.size();++i) if (!seen[i] && !fields[i].Transient) return false;
        output = candidate;
        return true;
    } catch (...) { return false; }
}

// Parse into a small candidate first. Invalid input must not partially change
// a vector or its neighbouring fields in live component storage.
inline bool EditFieldText(std::span<std::byte> component, const Field& field,
                          std::string_view text) noexcept {
    if (!field.Editable || !ValidField(field, component.size()))
        return false;
    if(field.Kind==FieldKind::Utf8) {
        const auto capacity=FieldBytes(field);
        if(text.size()>=capacity || !ValidUtf8(text))return false;
        // Copy before clearing: callers may pass a view into the old field.
        std::array<char,1024> candidate{};if(!text.empty())std::memcpy(candidate.data(),text.data(),text.size());
        std::memcpy(component.data()+field.Offset,candidate.data(),capacity);return true;
    }
    if(text.empty())return false;
    std::array<std::byte, 12> candidate{};
    auto* target = candidate.data();
    if (field.Kind == FieldKind::Boolean) {
        if(text!="0" && text!="1" && text!="Yes" && text!="No" && text!="true" && text!="false")return false;
        const bool value=text=="1" || text=="Yes" || text=="true";
        std::memcpy(target,&value,sizeof(value));
    } else if (field.Kind == FieldKind::Int32) {
        std::int32_t value=0;
        const auto result=std::from_chars(text.data(),text.data()+text.size(),value);
        if(result.ec!=std::errc{} || result.ptr!=text.data()+text.size())return false;
        std::memcpy(target,&value,sizeof(value));
    } else if (field.Kind == FieldKind::Float32) {
        float value = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
            !std::isfinite(value)) return false;
        std::memcpy(target, &value, sizeof(value));
    } else if (field.Kind == FieldKind::Float3) {
        float values[3]{};
        for (std::size_t i = 0; i < 3; ++i) {
            const auto separator = text.find(',');
            if ((i < 2) != (separator != std::string_view::npos)) return false;
            auto scalar = text.substr(0, separator);
            while (!scalar.empty() && (scalar.front() == ' ' || scalar.front() == '\t'))
                scalar.remove_prefix(1);
            while (!scalar.empty() && (scalar.back() == ' ' || scalar.back() == '\t'))
                scalar.remove_suffix(1);
            if (scalar.empty()) return false;
            const auto result = std::from_chars(scalar.data(), scalar.data() + scalar.size(), values[i]);
            if (result.ec != std::errc{} ||
                result.ptr != scalar.data() + scalar.size() || !std::isfinite(values[i]))
                return false;
            if (i < 2) text.remove_prefix(separator + 1);
        }
        std::memcpy(target, values, sizeof(values));
    } else if (field.Kind == FieldKind::Unsigned32 ||
               field.Kind == FieldKind::Boolean32 ||
               field.Kind == FieldKind::Unsigned64) {
        std::uint64_t value = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
            (field.Kind == FieldKind::Boolean32 && value > 1) ||
            (field.Kind != FieldKind::Unsigned64 &&
             value > std::numeric_limits<std::uint32_t>::max())) return false;
        if (field.Kind == FieldKind::Unsigned64)
            std::memcpy(target, &value, sizeof(value));
        else {
            const auto narrow = static_cast<std::uint32_t>(value);
            std::memcpy(target, &narrow, sizeof(narrow));
        }
    } else return false;
    std::memcpy(component.data() + field.Offset, candidate.data(), FieldBytes(field.Kind));
    return true;
}

template<class T>
bool EditText(const T& original, std::span<const Field> fields,
              std::uint32_t fieldId, std::string_view text,
              T& output) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    const Field* selected = nullptr;
    for (const auto& field : fields)
        if (field.Id == fieldId) {
            if (selected) return false;
            selected = &field;
        }
    if (!selected) return false;
    T candidate = original;
    if (!EditFieldText(std::as_writable_bytes(std::span(&candidate, 1)), *selected, text))
        return false;
    output = candidate;
    return true;
}

}  // namespace tye::ecs::data

#endif
