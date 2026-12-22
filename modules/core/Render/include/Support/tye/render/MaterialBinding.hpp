#pragma once
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Render/include/Support/tye/render/ShaderSchema.hpp>
#include <span>

namespace tye::render {
inline bool ValidBinding(const MaterialBinding& m) noexcept {
    return ValidOverrides(m.PassValues) && ValidShader({m.Shader,m.ShaderInterface,m.PassTags}) && ValidParameters(m.Parameters) &&
        (m.Alpha==AlphaMode::Opaque || m.Alpha==AlphaMode::Clip) && m.DoubleSided<=1;
}
// Called after ResourceManager has resolved the referenced Shader. Candidate
// publication belongs to the caller; failure leaves its old binding untouched.
namespace material_binding_detail {
inline bool Parameters(const ShaderData& shader,const MaterialData& data,MaterialBinding& next)noexcept{
    if(!ValidShader(shader)||!ValidMaterialData(data)||data.ShaderInterface!=shader.InterfaceHash)return false;
    next={};next.Shader=shader.Program;next.ShaderInterface=shader.InterfaceHash;
    next.Parameters=data.Parameters;next.Alpha=data.Alpha;next.DoubleSided=data.DoubleSided;
    next.PassValues=data.PassValues;next.PassTags=shader.PassTags;return true;
}
}
inline bool BuildMaterialBinding(const ShaderData& shader,const MaterialData& data,
    const ImageHandle (&textures)[TextureSlotCount],MaterialBinding& output) noexcept {
    MaterialBinding next;if(!material_binding_detail::Parameters(shader,data,next))return false;
    for(std::uint32_t slot=0;slot<TextureSlotCount;++slot) {
        if(data.Textures[slot].IsValid()!=bool(textures[slot].Value))return false;
        MaterialImage(next,slot)=textures[slot];
    }
    output=next;return true;
}
inline bool SameBinding(const MaterialBinding& a,const MaterialBinding& b) noexcept {
    if(a.Shader!=b.Shader||a.ShaderInterface!=b.ShaderInterface||a.Parameters!=b.Parameters||
       a.Alpha!=b.Alpha||a.DoubleSided!=b.DoubleSided||a.PassTags!=b.PassTags||a.PassValues!=b.PassValues)return false;
    for(std::uint32_t slot=0;slot<TextureSlotCount;++slot)
        if(MaterialImage(a,slot).Value!=MaterialImage(b,slot).Value)return false;
    return true;
}
inline ImageFormat SlotFormat(std::uint32_t slot) noexcept {
    return slot==0 || slot==5 ? ImageFormat::Rgba8Srgb : ImageFormat::Rgba8Linear;
}
// Source preparation supplies CPU images. The original Render owner uploads
// those images and fills its immutable material's GPU handles during Prepare.
inline bool BuildMaterialSourceBinding(const ShaderData& shader,const MaterialData& data,
    std::span<const ImageView> images,MaterialBinding& output)noexcept{
    MaterialBinding next;if(!material_binding_detail::Parameters(shader,data,next) || (!images.empty() && images.size()!=TextureSlotCount))return false;
    for(std::uint32_t slot=0;slot<TextureSlotCount;++slot){
        const bool referenced=data.Textures[slot].IsValid();
        if(images.empty()){if(referenced)return false;continue;}
        const auto& image=images[slot];const bool supplied=image.Identity || image.Version || image.Width || image.Height || image.RowBytes || image.Pixels;
        if(referenced!=supplied)return false;
        if(supplied && (image.StructSize!=sizeof(image) || !image.Identity || !image.Version || !image.Pixels || !image.Width || !image.Height ||
            std::uint64_t{image.Width}*4>image.RowBytes || std::uint64_t{image.RowBytes}*image.Height>MaxResidentImageBytes || image.Format!=SlotFormat(slot)))return false;
    }
    output=next;return true;
}
template<class Append>
inline void AppendMaterialRevision(const MaterialBinding& m,Append&& append) noexcept {
    append(static_cast<std::uint32_t>(m.Shader));append(m.ShaderInterface);
    append(static_cast<std::uint32_t>(m.Alpha));append(m.DoubleSided);
    append(m.PassValues.Count);
    for(unsigned i=0;i<m.PassValues.Count;++i) {
        const auto& row=m.PassValues.Rows[i];
        append(row.Pipeline.High);append(row.Pipeline.Low);append(row.Target.Tag);append(row.Target.Slot);
        if(row.Group())append(row.Group());
        for(unsigned j=0;j<4;++j) {
            std::uint32_t bits;std::memcpy(&bits,&row.Values[j],4);
            append(row.Fields[j]);append(bits);
        }
    }
    append(m.PassTags.Count);
    for (std::uint32_t i = 0; i < m.PassTags.Count; ++i) {
        append(m.PassTags.Entries[i].Tag);
        append(m.PassTags.Entries[i].Slot);
    }
    for(const auto& field:SurfaceParameters)for(unsigned c=0;c<
        (field.Kind==ParameterKind::Float2?2u:field.Kind==ParameterKind::Float3?3u:field.Kind==ParameterKind::Float4?4u:1u);++c) {
        std::uint32_t bits=0;std::memcpy(&bits,reinterpret_cast<const std::byte*>(&m.Parameters)+field.Offset+c*4,4);append(bits);
    }
}
} // namespace tye::render
