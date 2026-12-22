#pragma once

#include <cstdint>
#include <compare>
#include <string_view>
#include <charconv>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::render {

enum class BuiltinShader : std::uint32_t { Unlit = 0, StandardPbr = 1 };
enum class AlphaMode : std::uint32_t { Opaque = 0, Clip = 1 };
enum class TextureSlot : std::uint32_t { BaseColor, Normal, Metallic, Roughness, Occlusion, Emissive, Count };
inline constexpr std::uint32_t TextureSlotCount = 6;
inline constexpr std::uint32_t MaxMeshMaterialSlots = 8, MaxShaderPassTags = 8;
// Keep the instance number in the hashed key, independent of graph order.
inline bool ValidPassKey(std::string_view key) noexcept {
    const auto open=key.find('(');
    if (!open || open==key.npos || !key.ends_with(')')) return false;
    const auto name=key.substr(0,open);
    if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.")!=name.npos)
        return false;
    auto digits=key.substr(open+1,key.size()-open-2);
    if (digits.empty() || (digits.size()>1 && digits.front()=='0')) return false;
    std::uint32_t number{};
    const auto end=digits.data()+digits.size();
    auto parsed=std::from_chars(digits.data(),end,number);
    return parsed.ec==std::errc{} && parsed.ptr==end;
}
struct ShaderPassTag final {
    TypeId Tag = 0;
    std::uint32_t Slot = 0, Reserved = 0;
    friend auto operator<=>(const ShaderPassTag&,const ShaderPassTag&) = default;
};
struct ShaderPassTags final {
    std::uint32_t Count = 0, Reserved = 0;
    ShaderPassTag Entries[MaxShaderPassTags]{};
    friend auto operator<=>(const ShaderPassTags&,const ShaderPassTags&) = default;
};
inline constexpr std::uint64_t StandardShaderInterface = MakeTypeId(
    "tye.render.surface.v1|base:linear4|emissive:linear3|metal:float|rough:float|ao:float|normal:float|uv:float4|cutoff:float|channels:u32x3");

// Stable, project-relative resource locator. No runtime handle or GPU pointer.
// ResourceManager remains the authority for source identities and versions.
struct AssetReference final { char Source[512]{}; };
// Persistent author dependency. Paths belong to project resolution/display;
// this value survives source/metadata relocation without a native handle.
struct AssetIdentityReference final {
    std::uint64_t High=0,Low=0;
    char Subresource[128]{};
    constexpr bool IsValid()const noexcept{return High || Low;}
    friend bool operator==(const AssetIdentityReference&,const AssetIdentityReference&)=default;
};

// This release accepts the two shipped programs, not arbitrary backend source.
// InterfaceHash is checked when binding the loaded Shader and Material.
struct ShaderData final {
    static constexpr const char* TyeStableTypeName = "tye.render.shader";
    BuiltinShader Program = BuiltinShader::StandardPbr;
    std::uint64_t InterfaceHash = StandardShaderInterface;
    ShaderPassTags PassTags{};
};

} // namespace tye::render
