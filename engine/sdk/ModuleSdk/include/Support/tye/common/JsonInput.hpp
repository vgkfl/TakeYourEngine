#ifndef TYE_COMMON_JSON_INPUT_HPP
#define TYE_COMMON_JSON_INPUT_HPP

#include <array>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <istream>
#include <string>
#include <string_view>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
// Shared input policy, independent of AST/schema and of any Host instance.
// Strings count encoded bytes; nodes include object keys. Container entries
// count array elements/object members. These bounds precede recursive parsing.
struct JsonInputLimits {
    std::size_t Bytes = 16u * 1024u * 1024u;
    std::size_t Depth = 64;
    std::size_t Nodes = 262144;
    std::size_t StringBytes = 1024u * 1024u;
    std::size_t ContainerEntries = 65536;
};

inline Error JsonInputLimitError(std::string_view path, std::string_view kind,
    std::uintmax_t limit, std::uintmax_t observed) {
    return {"json.input_limit_exceeded", "kind=" + std::string(kind) +
        " limit=" + std::to_string(limit) + " observed=" + std::to_string(observed) +
        " path=" + std::string(path)};
}

// Iterative lexical preflight. It is deliberately not a second JSON parser:
// malformed syntax is left to the entry's existing parser. For every valid JSON
// document this bounds all recursive calls and all AST/string/container growth
// before the parser allocates anything. No input-sized state is allocated here.
inline Result<void> CheckJsonInputLimits(std::string_view text,
    std::string_view path, JsonInputLimits limits = {}) {
    const auto fail = [&](std::string_view kind, std::size_t limit, std::size_t observed) {
        auto error = JsonInputLimitError(path, kind, limit, observed);
        return Result<void>::Failure(std::move(error));
    };
    if (limits.Depth > 256) return Result<void>::Failure(
        "json.limits_invalid", "JSON depth policy cannot exceed the fixed 256-frame preflight stack.");
    if (text.size() > limits.Bytes) return fail("bytes", limits.Bytes, text.size());
    struct Frame { std::size_t Entries = 0; bool NextEntry = true; };
    std::array<Frame, 256> stack{};
    std::size_t depth = 0, nodes = 0;
    const auto whitespace = [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; };
    for (std::size_t i = 0; i < text.size();) {
        const auto c = text[i];
        if (whitespace(c) || c == ':') { ++i; continue; }
        if (c == ',') { if (depth != 0) stack[depth - 1].NextEntry = true; ++i; continue; }
        if (c == ']' || c == '}') { if (depth != 0) --depth; ++i; continue; }
        if (++nodes > limits.Nodes) return fail("nodes", limits.Nodes, nodes);
        if (depth != 0 && stack[depth - 1].NextEntry) {
            auto& frame = stack[depth - 1];
            if (++frame.Entries > limits.ContainerEntries)
                return fail("container_entries", limits.ContainerEntries, frame.Entries);
            frame.NextEntry = false;
        }
        if (c == '[' || c == '{') {
            if (depth == limits.Depth) return fail("depth", limits.Depth, depth + 1);
            stack[depth++] = {};
            ++i;
        } else if (c == '"') {
            const auto begin = ++i;
            while (i < text.size() && text[i] != '"') {
                if (text[i] == '\\' && i + 1 < text.size()) i += 2;
                else ++i;
                if (i - begin > limits.StringBytes)
                    return fail("string_bytes", limits.StringBytes, i - begin);
            }
            if (i < text.size()) ++i;
        } else {
            // Scalar lexemes (including invalid ones) cannot hide delimiters
            // from the preflight, nor grow a number-conversion scratch string.
            const auto begin = i;
            while (i < text.size() && !whitespace(text[i]) &&
                   text[i] != ',' && text[i] != ':' && text[i] != '"' &&
                   text[i] != '[' && text[i] != '{' && text[i] != ']' && text[i] != '}') ++i;
            if (i - begin > limits.StringBytes)
                return fail("scalar_bytes", limits.StringBytes, i - begin);
        }
    }
    return Result<void>::Success();
}

inline Result<std::string> ReadJsonInputStream(std::istream& stream,
    std::string_view path, JsonInputLimits limits = {}) {
    std::string text;
    std::array<char, 4096> chunk{};
    while (stream) {
        stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = static_cast<std::size_t>(stream.gcount());
        if (text.size() > limits.Bytes || count > limits.Bytes - text.size()) {
            auto error = JsonInputLimitError(path, "bytes", limits.Bytes, text.size() + count);
            return Result<std::string>::Failure(std::move(error));
        }
        text.append(chunk.data(), count);
    }
    if (!stream.eof()) return Result<std::string>::Failure(
        "json.read_failed", "Could not read JSON input: " + std::string(path));
    auto checked = CheckJsonInputLimits(text, path, limits);
    if (!checked) return Result<std::string>::Failure(checked.GetError());
    return Result<std::string>::Success(std::move(text));
}

inline Result<std::string> ReadJsonInput(const std::filesystem::path& path,
    JsonInputLimits limits = {}) {
    try {
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (!error && size > limits.Bytes) {
            auto failure = JsonInputLimitError(path.string(), "bytes", limits.Bytes, size);
            return Result<std::string>::Failure(std::move(failure));
        }
        std::ifstream stream(path, std::ios::binary);
        if (!stream) return Result<std::string>::Failure(
            "json.open_failed", "Could not open JSON input: " + path.string());
        return ReadJsonInputStream(stream, path.string(), limits);
    } catch (const std::exception&) {
        return Result<std::string>::Failure("json.read_failed", "Could not retain bounded JSON input.");
    }
}
} // namespace tye
#endif
