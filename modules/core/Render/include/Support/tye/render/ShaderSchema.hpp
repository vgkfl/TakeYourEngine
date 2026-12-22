#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>
#include <Render/include/Data/tye/render/Material.hpp>

namespace tye::render {

enum class ParameterKind : std::uint32_t { Float, Float2, Float3, Float4, Channel };
enum class ParameterPresentation : std::uint32_t { Number, LinearRgba, LinearHdrRgb, Channel };
enum class ParameterCondition : std::uint32_t { Always, AlphaClip };
struct ShaderParameter final {
    TypeId Id;
    const char* Name;
    ParameterKind Kind;
    std::uint32_t Offset;
    std::uint32_t OverrideMask;
    float Default[4]{};
    float Minimum = 0, Maximum = 0;
    bool HasRange = false;
    ParameterPresentation Presentation = ParameterPresentation::Number;
    ParameterCondition Condition = ParameterCondition::Always;
};
// The shipped Shader's one authoritative parameter interface, also consumed
// by codecs and future property UI. Offsets describe local POD data only.
inline constexpr std::array SurfaceParameters{
    ShaderParameter{MakeTypeId("BaseColor"),"BaseColor",ParameterKind::Float4,offsetof(MaterialParameters,BaseColorFactor),1,{1,1,1,1},0,1,true,ParameterPresentation::LinearRgba},
    ShaderParameter{MakeTypeId("Emissive"),"Emissive",ParameterKind::Float3,offsetof(MaterialParameters,EmissiveFactor),2,{},0,65504,true,ParameterPresentation::LinearHdrRgb},
    ShaderParameter{MakeTypeId("Metallic"),"Metallic",ParameterKind::Float,offsetof(MaterialParameters,Metallic),4,{},0,1,true},
    ShaderParameter{MakeTypeId("Roughness"),"Roughness",ParameterKind::Float,offsetof(MaterialParameters,Roughness),8,{.6f},0,1,true},
    ShaderParameter{MakeTypeId("Occlusion"),"Occlusion",ParameterKind::Float,offsetof(MaterialParameters,Occlusion),16,{1},0,1,true},
    ShaderParameter{MakeTypeId("NormalScale"),"NormalScale",ParameterKind::Float,offsetof(MaterialParameters,NormalScale),32,{1},0,16,true},
    ShaderParameter{MakeTypeId("UvScale"),"UvScale",ParameterKind::Float2,offsetof(MaterialParameters,UvScale),64,{1,1}},
    ShaderParameter{MakeTypeId("UvOffset"),"UvOffset",ParameterKind::Float2,offsetof(MaterialParameters,UvOffset),64},
    ShaderParameter{MakeTypeId("AlphaCutoff"),"AlphaCutoff",ParameterKind::Float,offsetof(MaterialParameters,AlphaCutoff),128,{.02f},0,1,true,ParameterPresentation::Number,ParameterCondition::AlphaClip},
    ShaderParameter{MakeTypeId("MetallicChannel"),"MetallicChannel",ParameterKind::Channel,offsetof(MaterialParameters,MetallicChannel),0,{},0,3,true,ParameterPresentation::Channel},
    ShaderParameter{MakeTypeId("RoughnessChannel"),"RoughnessChannel",ParameterKind::Channel,offsetof(MaterialParameters,RoughnessChannel),0,{},0,3,true,ParameterPresentation::Channel},
    ShaderParameter{MakeTypeId("OcclusionChannel"),"OcclusionChannel",ParameterKind::Channel,offsetof(MaterialParameters,OcclusionChannel),0,{},0,3,true,ParameterPresentation::Channel},
};
struct ShaderTexture final {TextureSlot Slot;const char* Name;std::uint32_t Format;float Default[4];TypeId Id;};
inline constexpr std::array SurfaceTextures{
    ShaderTexture{TextureSlot::BaseColor,"BaseColor",1,{1,1,1,1},MakeTypeId("Texture.BaseColor")},
    ShaderTexture{TextureSlot::Normal,"Normal",2,{.5f,.5f,1,1},MakeTypeId("Texture.Normal")},
    ShaderTexture{TextureSlot::Metallic,"Metallic",2,{1,1,1,1},MakeTypeId("Texture.Metallic")},
    ShaderTexture{TextureSlot::Roughness,"Roughness",2,{1,1,1,1},MakeTypeId("Texture.Roughness")},
    ShaderTexture{TextureSlot::Occlusion,"Occlusion",2,{1,1,1,1},MakeTypeId("Texture.Occlusion")},
    ShaderTexture{TextureSlot::Emissive,"Emissive",1,{1,1,1,1},MakeTypeId("Texture.Emissive")},
};
inline constexpr MaterialParameters SurfaceDefaults{};
inline bool ValidShaderPassTags(const ShaderPassTags& tags) noexcept {
    if (tags.Count > MaxShaderPassTags || tags.Reserved) return false;
    for (std::uint32_t i = 0; i < tags.Count; ++i) {
        const auto& entry = tags.Entries[i];
        if (!entry.Tag || entry.Slot >= MaxMeshMaterialSlots || entry.Reserved) return false;
        for (std::uint32_t j = 0; j < i; ++j)
            if (tags.Entries[j].Tag == entry.Tag) return false;
    }
    for (auto i = tags.Count; i < MaxShaderPassTags; ++i)
        if (tags.Entries[i] != ShaderPassTag{}) return false;
    return true;
}
inline bool ValidShader(const ShaderData& s) noexcept {
    return (s.Program == BuiltinShader::Unlit || s.Program == BuiltinShader::StandardPbr) &&
           s.InterfaceHash == StandardShaderInterface && ValidShaderPassTags(s.PassTags);
}
// This describes the shipped Metal SURFACE_INPUTS contract, not arbitrary
// shader reflection. Both current programs declare these six inputs. An
// unknown program/interface must stay unavailable instead of inheriting them.
struct ShaderDeclaration final {
    TypeId Interface = 0;
    BuiltinShader Program = BuiltinShader::Unlit;
    std::span<const ShaderTexture> Textures;
    std::span<const ShaderParameter> Parameters;
};
inline bool TryDescribeShader(const ShaderData& shader, ShaderDeclaration& output) noexcept {
    output = {};
    if (!ValidShader(shader)) return false;
    output = {shader.InterfaceHash,shader.Program,SurfaceTextures,SurfaceParameters};
    return true;
}
inline bool ParameterVisible(const ShaderParameter& parameter, AlphaMode alpha) noexcept {
    return parameter.Condition == ParameterCondition::Always || alpha == AlphaMode::Clip;
}
inline bool ValidParameters(const MaterialParameters& p) noexcept {
    const auto unit=[](float v){return std::isfinite(v)&&v>=0&&v<=1;};
    const auto finite=[](float v){return std::isfinite(v);};
    return std::all_of(std::begin(p.BaseColorFactor),std::end(p.BaseColorFactor),unit) &&
        std::all_of(std::begin(p.EmissiveFactor),std::end(p.EmissiveFactor),[](float v){return std::isfinite(v)&&v>=0&&v<=65504;}) &&
        unit(p.Metallic) && unit(p.Roughness) && unit(p.Occlusion) && unit(p.AlphaCutoff) &&
        std::isfinite(p.NormalScale) && p.NormalScale>=0 && p.NormalScale<=16 &&
        std::all_of(std::begin(p.UvScale),std::end(p.UvScale),finite) &&
        std::all_of(std::begin(p.UvOffset),std::end(p.UvOffset),finite) &&
        p.MetallicChannel<4 && p.RoughnessChannel<4 && p.OcclusionChannel<4;
}
inline bool ValidReference(const AssetReference& r, bool required = false) noexcept {
    const auto* end=static_cast<const char*>(std::memchr(r.Source,0,sizeof(r.Source)));
    if(!end || (required && end==r.Source))return false;
    if(end==r.Source)return true;
    const std::string_view path(r.Source,static_cast<std::size_t>(end-r.Source));
    if(path.front()=='/' || path.back()=='/' || path.find('\\')!=path.npos || path.find(':')!=path.npos)return false;
    for(std::size_t start=0;start<path.size();) {
        auto stop=path.find('/',start);if(stop==path.npos)stop=path.size();
        const auto part=path.substr(start,stop-start);
        if(part.empty()||part==".."||part==".")return false;
        start=stop+1;
    }
    return true;
}
inline bool ValidOverrides(const PassOverrides& values) noexcept {
    if (values.Count>MaxPassOverrides) return false;
    for (unsigned i=0;i<values.Count;++i) {
        const auto& row=values.Rows[i];
        if (!row.Target.Tag || row.Group()>RemovedPassGroup || row.Target.Slot>=MaxMeshMaterialSlots) return false;
        if (row.Group()==RemovedPassGroup && row!=PassOverride{{},{row.Target.Tag,0,RemovedPassGroup}})return false;
        for (unsigned j=0;j<i;++j) {
            const auto& prev=values.Rows[j];
            if (!row.Group() && row.Target==prev.Target && row.Pipeline==prev.Pipeline) return false;
            if (row.Group()==RemovedPassGroup || prev.Group()==RemovedPassGroup) {
                if (row.Target.Tag==prev.Target.Tag) return false;
                continue;
            }
            if (row.Group() && row.Group()==prev.Group()) {
                if (row.Pipeline==PipelineId{} || prev.Pipeline==PipelineId{}) return false;
                auto copy=row;copy.Pipeline=prev.Pipeline;
                if (copy!=prev) return false;
            }
            if (prev.Target.Tag!=row.Target.Tag) continue;
            if (bool(row.Group())!=bool(prev.Group())) return false;
            if (row.Group() && row.Pipeline!=PipelineId{} && row.Pipeline==prev.Pipeline) return false;
        }
        for (unsigned j=0;j<4;++j) {
            if (!std::isfinite(row.Values[j]) || (!row.Fields[j] && row.Values[j]!=0)) return false;
            for (unsigned k=0;k<j;++k)
                if (row.Fields[j] && row.Fields[j]==row.Fields[k]) return false;
        }
    }
    return true;
}
inline bool ValidMaterialData(const MaterialData& m) noexcept {
    const auto reference=[](const AssetIdentityReference& value,bool required){
        const auto* end=static_cast<const char*>(std::memchr(value.Subresource,0,sizeof(value.Subresource)));if(!end)return false;
        if(!value.IsValid())return !required && end==value.Subresource;
        if(end==value.Subresource)return false;
        const std::string_view key(value.Subresource,end-value.Subresource);
        return key.find_first_of("#?\\") == key.npos && std::none_of(key.begin(),key.end(),[](unsigned char c){return c<32 || c==127;});
    };
    return ValidOverrides(m.PassValues) && reference(m.Shader,true) && m.ShaderInterface==StandardShaderInterface &&
        ValidParameters(m.Parameters) && m.DoubleSided<=1 &&
        (m.Alpha==AlphaMode::Opaque||m.Alpha==AlphaMode::Clip) &&
        std::all_of(std::begin(m.Textures),std::end(m.Textures),[&](const auto& r){return reference(r,false);});
}
inline bool ApplyOverride(MaterialParameters& target,const MaterialOverride& o) noexcept {
    if(!ValidOverrides(o.PassValues) || o.Fields & ~AllOverrideFields || !ValidParameters(o.Parameters))return false;
    const auto& p=o.Parameters;
    if(o.Fields&1)std::copy_n(p.BaseColorFactor,4,target.BaseColorFactor);
    if(o.Fields&2)std::copy_n(p.EmissiveFactor,3,target.EmissiveFactor);
    if(o.Fields&4)target.Metallic=p.Metallic;
    if(o.Fields&8)target.Roughness=p.Roughness;
    if(o.Fields&16)target.Occlusion=p.Occlusion;
    if(o.Fields&32)target.NormalScale=p.NormalScale;
    if(o.Fields&64){std::copy_n(p.UvScale,2,target.UvScale);std::copy_n(p.UvOffset,2,target.UvOffset);}
    if(o.Fields&128)target.AlphaCutoff=p.AlphaCutoff;
    return true;
}
} // namespace tye::render
