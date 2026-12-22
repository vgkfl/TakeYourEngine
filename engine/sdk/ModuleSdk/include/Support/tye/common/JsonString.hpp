#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace tye {

// Decodes one quoted JSON string at position. Call only after bounded input
// preflight. Failure may advance position; callers discard the partial value.
inline bool DecodeJsonString(std::string_view source, std::size_t& position,
                             std::string& output) {
    if (position >= source.size() || source[position++] != '"') return false;
    const auto hex4 = [&](std::uint32_t& value) {
        value = 0;
        if (source.size() - position < 4) return false;
        for (unsigned i = 0; i < 4; ++i) {
            const auto c = source[position++];
            const int digit = c >= '0' && c <= '9' ? c - '0' :
                c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0) return false;
            value = (value << 4) | static_cast<unsigned>(digit);
        }
        return true;
    };
    while (position < source.size()) {
        const auto c = source[position++];
        if (c == '"') return true;
        if (static_cast<unsigned char>(c) < 0x20) return false;
        if (c != '\\') { output.push_back(c); continue; }
        if (position == source.size()) return false;
        switch (source[position++]) {
        case '"': output.push_back('"'); break;
        case '\\': output.push_back('\\'); break;
        case '/': output.push_back('/'); break;
        case 'b': output.push_back('\b'); break;
        case 'f': output.push_back('\f'); break;
        case 'n': output.push_back('\n'); break;
        case 'r': output.push_back('\r'); break;
        case 't': output.push_back('\t'); break;
        case 'u': {
            std::uint32_t code = 0;
            if (!hex4(code)) return false;
            if (code >= 0xd800 && code <= 0xdbff) {
                if (source.size() - position < 6 || source[position] != '\\' ||
                    source[position + 1] != 'u') return false;
                position += 2;
                std::uint32_t low = 0;
                if (!hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
                code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
            } else if (code >= 0xdc00 && code <= 0xdfff) return false;
            if (code <= 0x7f) output.push_back(static_cast<char>(code));
            else if (code <= 0x7ff) {
                output.push_back(static_cast<char>(0xc0 | (code >> 6)));
                output.push_back(static_cast<char>(0x80 | (code & 0x3f)));
            } else {
                if (code > 0xffff) output.push_back(static_cast<char>(0xf0 | (code >> 18)));
                output.push_back(static_cast<char>((code > 0xffff ? 0x80 : 0xe0) | ((code >> 12) & 0x3f)));
                output.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
                output.push_back(static_cast<char>(0x80 | (code & 0x3f)));
            }
            break;
        }
        default: return false;
        }
    }
    return false;
}

} // namespace tye
