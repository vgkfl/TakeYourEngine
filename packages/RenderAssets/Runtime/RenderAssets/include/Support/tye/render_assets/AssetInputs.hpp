#pragma once

#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <cstdint>
#include <optional>

namespace tye::render_assets {

// The caller supplies bytes from its prepared asset snapshot or build inputs.
inline Result<json::Json::Object> DecodeObject(std::string_view input, std::string_view name) {
    using Output = Result<json::Json::Object>;
    const auto limits = CheckJsonInputLimits(input, name,
        {.Bytes=65536,.Depth=12,.Nodes=2048,.StringBytes=1024,.ContainerEntries=64});
    if (!limits) return Output::Failure(limits.GetError());
    json::Json value(nullptr);
    std::string error;
    if (!json::Parser(input).Parse(value, error) || !value.AsObject() ||
        !json::Schema(*value.AsObject(), 1))
        return Output::Failure("render.asset_schema", "Expected a version 1 render asset object.");
    return Output::Success(std::move(*value.AsObject()));
}

inline std::optional<std::uint32_t> UInt(const json::Json::Object& object,
    std::string_view name, std::uint32_t fallback = 0) {
    const auto* value = json::Find(object, name);
    if (!value) return fallback;
    const auto* number = value->AsJsonNumber();
    if (!number) return {};
    std::uint32_t result = 0;
    const auto* end = number->Text.data() + number->Text.size();
    const auto parsed = std::from_chars(number->Text.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end
        ? std::optional<std::uint32_t>(result) : std::nullopt;
}

} // namespace tye::render_assets
