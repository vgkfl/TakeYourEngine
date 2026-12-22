#pragma once

#include <bit>
#include <charconv>
#include <memory>
#include <type_traits>
#include <Render/include/Support/tye/render/ShaderSchema.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>

namespace tye::render {
namespace asset_codec {
inline bool Write32(ResourceWriter& w,std::uint32_t v) noexcept {
    const std::uint8_t bytes[]{std::uint8_t(v),std::uint8_t(v>>8),std::uint8_t(v>>16),std::uint8_t(v>>24)};
    return w.WriteBytes(bytes,4);
}
inline bool Read32(ResourceReader& r,std::uint32_t& v) noexcept {
    std::uint8_t b[4]{};if(!r.ReadBytes(b,4))return false;
    v=std::uint32_t(b[0])|(std::uint32_t(b[1])<<8)|(std::uint32_t(b[2])<<16)|(std::uint32_t(b[3])<<24);return true;
}
inline bool Write64(ResourceWriter& w,std::uint64_t v) noexcept {
    return Write32(w,std::uint32_t(v))&&Write32(w,std::uint32_t(v>>32));
}
inline bool Read64(ResourceReader& r,std::uint64_t& v) noexcept {
    std::uint32_t lo=0,hi=0;if(!Read32(r,lo)||!Read32(r,hi))return false;
    v=lo|(std::uint64_t(hi)<<32);return true;
}
inline bool WriteReference(ResourceWriter& w,const AssetReference& ref) noexcept {
    const auto length=std::strlen(ref.Source);
    return Write32(w,static_cast<std::uint32_t>(length))&&w.WriteBytes(ref.Source,length);
}
inline bool ReadReference(ResourceReader& r,AssetReference& ref) noexcept {
    std::uint32_t length=0;
    if(!Read32(r,length)||length>=sizeof(ref.Source)||length>r.Remaining()||!r.ReadBytes(ref.Source,length))return false;
    if(std::memchr(ref.Source,0,length))return false;
    ref.Source[length]=0;return true;
}
inline bool WriteReference(ResourceWriter& w,const AssetIdentityReference& ref)noexcept{
    const auto size=std::strlen(ref.Subresource);
    return Write64(w,ref.High) && Write64(w,ref.Low) && Write32(w,static_cast<std::uint32_t>(size)) && w.WriteBytes(ref.Subresource,size);
}
inline bool ReadReference(ResourceReader& r,AssetIdentityReference& ref)noexcept{
    std::uint32_t size=0;
    if(!Read64(r,ref.High) || !Read64(r,ref.Low) || !Read32(r,size) || size>=sizeof(ref.Subresource) || size>r.Remaining() || !r.ReadBytes(ref.Subresource,size) || std::memchr(ref.Subresource,0,size))return false;
    ref.Subresource[size]=0;return true;
}
inline unsigned Width(ParameterKind kind) noexcept {
    return kind==ParameterKind::Float2?2:kind==ParameterKind::Float3?3:kind==ParameterKind::Float4?4:1;
}
// Encode via the Shader interface, never by copying struct padding or host endian.
inline bool WriteParameters(ResourceWriter& w,const MaterialParameters& p) noexcept {
    for(const auto& field:SurfaceParameters)for(unsigned c=0;c<Width(field.Kind);++c) {
        std::uint32_t bits=0;std::memcpy(&bits,reinterpret_cast<const std::byte*>(&p)+field.Offset+c*4,4);
        if(!Write32(w,bits))return false;
    }
    return true;
}
inline bool ReadParameters(ResourceReader& r,MaterialParameters& p) noexcept {
    for(const auto& field:SurfaceParameters)for(unsigned c=0;c<Width(field.Kind);++c) {
        std::uint32_t bits=0;if(!Read32(r,bits))return false;
        std::memcpy(reinterpret_cast<std::byte*>(&p)+field.Offset+c*4,&bits,4);
    }
    return true;
}
inline bool Valid(const ShaderData& d) noexcept {return ValidShader(d);}
inline bool Valid(const MaterialData& d) noexcept {return ValidMaterialData(d);}
inline bool Write(ResourceWriter& w,const ShaderData& d) noexcept {
    if (!Write32(w,0x53455954) || !Write32(w,2) ||
        !Write32(w,static_cast<std::uint32_t>(d.Program)) || !Write64(w,d.InterfaceHash) ||
        !Write32(w,d.PassTags.Count)) return false;
    for (std::uint32_t i = 0; i < d.PassTags.Count; ++i)
        if (!Write64(w,d.PassTags.Entries[i].Tag) || !Write32(w,d.PassTags.Entries[i].Slot)) return false;
    return true;
}
inline bool Write(ResourceWriter& w,const MaterialData& d) noexcept {
    if(d.PassValues.Count>MaxPassOverrides)return false;
    unsigned version=3;
    for(unsigned i=0;i<d.PassValues.Count;++i)if(d.PassValues.Rows[i].Group())version=4;
    if(!Write32(w,0x4d455954)||!Write32(w,version)||!WriteReference(w,d.Shader)||
        !Write64(w,d.ShaderInterface)||!WriteParameters(w,d.Parameters))return false;
    for(const auto& texture:d.Textures)if(!WriteReference(w,texture))return false;
    if (!Write32(w,static_cast<std::uint32_t>(d.Alpha)) || !Write32(w,d.DoubleSided) ||
        d.PassValues.Count>MaxPassOverrides || !Write32(w,d.PassValues.Count)) return false;
    for (unsigned i=0;i<d.PassValues.Count;++i) {
        const auto& row=d.PassValues.Rows[i];
        if (!Write64(w,row.Pipeline.High) || !Write64(w,row.Pipeline.Low) ||
            !Write64(w,row.Target.Tag) || !Write32(w,row.Target.Slot)) return false;
        if (version==4 && !Write32(w,row.Group())) return false;
        for (unsigned j=0;j<4;++j)
            if (!Write64(w,row.Fields[j]) || !Write32(w,std::bit_cast<std::uint32_t>(row.Values[j]))) return false;
    }
    return true;
}
inline bool Read(ResourceReader& r,ShaderData& d) noexcept {
    std::uint32_t magic=0,version=0,program=0;
    if(!Read32(r,magic)||magic!=0x53455954||!Read32(r,version)||(version!=1 && version!=2)||
        !Read32(r,program)||!Read64(r,d.InterfaceHash))return false;
    d.Program=static_cast<BuiltinShader>(program);
    if (version == 1) return true;
    if (!Read32(r,d.PassTags.Count) || d.PassTags.Count > MaxShaderPassTags) return false;
    for (std::uint32_t i = 0; i < d.PassTags.Count; ++i)
        if (!Read64(r,d.PassTags.Entries[i].Tag) || !Read32(r,d.PassTags.Entries[i].Slot)) return false;
    return true;
}
inline bool Read(ResourceReader& r,MaterialData& d) noexcept {
    std::uint32_t magic=0,version=0,alpha=0;
    if(!Read32(r,magic)||magic!=0x4d455954||!Read32(r,version)||(version<2 || version>4)||
       !ReadReference(r,d.Shader)||!Read64(r,d.ShaderInterface)||!ReadParameters(r,d.Parameters))return false;
    for(auto& texture:d.Textures)if(!ReadReference(r,texture))return false;
    if(!Read32(r,alpha)||!Read32(r,d.DoubleSided))return false;
    d.Alpha=static_cast<AlphaMode>(alpha);
    if (version==2) return true;
    if (!Read32(r,d.PassValues.Count) || d.PassValues.Count>MaxPassOverrides) return false;
    for (unsigned i=0;i<d.PassValues.Count;++i) {
        auto& row=d.PassValues.Rows[i];
        if (!Read64(r,row.Pipeline.High) || !Read64(r,row.Pipeline.Low) ||
            !Read64(r,row.Target.Tag) || !Read32(r,row.Target.Slot)) return false;
        if (version==4 && !Read32(r,row.Target.Reserved)) return false;
        for (unsigned j=0;j<4;++j) {
            std::uint32_t bits;
            if (!Read64(r,row.Fields[j]) || !Read32(r,bits)) return false;
            row.Values[j]=std::bit_cast<float>(bits);
        }
    }
    return true;
}
} // namespace asset_codec

template<class Data>
class AssetCodec final : public IResourceData {
    static_assert(std::is_same_v<Data,ShaderData>||std::is_same_v<Data,MaterialData>);
    static bool Storage(ResourceObjectStorage s) noexcept {
        return s.Data && s.Size>=sizeof(Data) && s.Alignment>=alignof(Data) &&
            reinterpret_cast<std::uintptr_t>(s.Data)%alignof(Data)==0;
    }
public:
    TypeId Type() const noexcept override {return MakeTypeId(Data::TyeStableTypeName);}
    ResourceSchemaView Schema() const noexcept override {
        constexpr auto name=std::string_view(Data::TyeStableTypeName);
        constexpr auto layout=MakeTypeId(std::is_same_v<Data,ShaderData>?
            "tye.render.shader.le.v2|program:u32|interface:u64|passTags:count32,tag64-slot32":
            "tye.render.material.le.v3|passFields.v1|shader:asset128-subkey127|interface:u64|surface.v1|textures:asset128-subkey127x6|alpha:u32|sided:u32");
        static constexpr ResourceFieldSchema shaderFields[]{
            {{"Program",7},MakeTypeId("uint32")},{{"InterfaceHash",13},MakeTypeId("uint64")},
            {{"PassTags",8},MakeTypeId("tye.render.shader.pass-tags.v1")}};
        static constexpr ResourceFieldSchema materialFields[]{
            {{"Shader",6},MakeTypeId("asset_identity_reference.v1")},{{"Parameters",10},StandardShaderInterface},
            {{"ShaderInterface",15},MakeTypeId("uint64")},
            {{"Textures",8},MakeTypeId("asset_identity_reference.v1.array6")},{{"Alpha",5},MakeTypeId("uint32")},
            {{"DoubleSided",11},MakeTypeId("uint32")},{{"PassValues",10},MakeTypeId("tye.render.pass-values.v1")}};
        constexpr std::uint32_t version=std::is_same_v<Data,ShaderData>?2u:3u;
        return {{name.data(),name.size()},version,layout,
            std::is_same_v<Data,ShaderData>?shaderFields:materialFields,
            std::is_same_v<Data,ShaderData>?3u:7u,{version,layout,0,ResourceSerializationPortability::Portable}};
    }
    std::size_t Size() const noexcept override {return sizeof(Data);}
    std::size_t Alignment() const noexcept override {return alignof(Data);}
    std::uint32_t Serialize(const void* object,ResourceWriter& w,ResourceModuleError* e) const noexcept override {
        if(object && asset_codec::Valid(*static_cast<const Data*>(object)) && asset_codec::Write(w,*static_cast<const Data*>(object)))return 1;
        SetResourceModuleError(e,"render.asset_encode_failed","Shader/Material data or writer is invalid.");return 0;
    }
    std::uint32_t Deserialize(ResourceReader& r,ResourceObjectStorage storage,ResourceModuleError* e) const noexcept override {
        Data candidate{};
        if(Storage(storage)&&(r.SourceSchemaVersion()==2u || (std::is_same_v<Data,MaterialData> && r.SourceSchemaVersion()==3u) ||
           (std::is_same_v<Data,ShaderData> && r.SourceSchemaVersion()==1u)) && r.Remaining()<=4096&&
            asset_codec::Read(r,candidate)&&!r.Remaining()&&asset_codec::Valid(candidate)) {
            std::construct_at(static_cast<Data*>(storage.Data),candidate);return 1;
        }
        SetResourceModuleError(e,"render.asset_decode_failed","Shader/Material extent, version, interface or parameters are invalid.");return 0;
    }
    std::uint32_t CopyConstruct(const void* object,ResourceObjectStorage storage,ResourceModuleError* e) const noexcept override {
        if(!object||!Storage(storage)||!asset_codec::Valid(*static_cast<const Data*>(object))) {
            SetResourceModuleError(e,"render.asset_copy_failed","Shader/Material storage or object is invalid.");return 0;
        }
        std::construct_at(static_cast<Data*>(storage.Data),*static_cast<const Data*>(object));return 1;
    }
    std::uint32_t MoveConstruct(void* object,ResourceObjectStorage storage,ResourceModuleError* e) const noexcept override {
        return CopyConstruct(object,storage,e);
    }
    void Destroy(void* object) const noexcept override {if(object)std::destroy_at(static_cast<Data*>(object));}
};
using ShaderCodec=AssetCodec<ShaderData>;
using MaterialCodec=AssetCodec<MaterialData>;

inline Result<ShaderData> DecodeShaderSource(std::string_view text) {
    using Output = Result<ShaderData>;
    const auto reject = [](const char* details) { return Output::Failure("render.shader_author_source",details); };
    if (text.empty() || text.size() > 4096) return reject("Shader source exceeds its bounded extent.");
    const auto first = text.find_first_not_of(" \t\r\n");
    ShaderData shader{};
    if (first != text.npos && text[first] == '{') {
        const auto checked = CheckJsonInputLimits(text,".shader",
            {.Bytes=4096,.Depth=3,.Nodes=32,.StringBytes=128,.ContainerEntries=MaxShaderPassTags});
        if (!checked) return Output::Failure(checked.GetError());
        json::Json root(nullptr);
        std::string message, program;
        if (!json::Parser(text).Parse(root,message) || !root.AsObject() ||
            !json::Schema(*root.AsObject(),2) || !json::Only(*root.AsObject(),{"schemaVersion","program","passTags"}) ||
            !json::RequiredString(*root.AsObject(),"program",program))
            return reject("Expected a version 2 Shader source.");
        if (program == "Unlit") shader.Program = BuiltinShader::Unlit;
        else if (program != "StandardPbr") return reject("Unknown built-in Shader program.");
        if (const auto* tagList = json::Find(*root.AsObject(),"passTags")) {
            const auto* entries = tagList->AsArray();
            if (!entries || entries->size() > MaxShaderPassTags) return reject("Invalid Shader passTags array.");
            for (const auto& item : *entries) {
                const auto* textTag = item.AsString();
                if (!textTag) return reject("Shader pass tags must be strings.");
                const std::string_view token = *textTag;
                const auto colon = token.find(':');
                const auto tag = token.substr(0,colon);
                if (colon == token.npos || !ValidPassKey(tag))
                    return reject("Invalid Shader pass tag name.");
                auto& entry = shader.PassTags.Entries[shader.PassTags.Count++];
                entry.Tag = MakeTypeId(tag);
                {
                    const auto number = token.substr(colon+1);
                    if (number.size()>1 && number.front()=='0') return reject("Invalid slot.");
                    const auto parsed = std::from_chars(number.data(),number.data()+number.size(),entry.Slot);
                    if (parsed.ec != std::errc{} || parsed.ptr != number.data()+number.size())
                        return reject("Invalid Shader pass tag slot.");
                }
            }
        }
    } else {
        class Reader final : public ResourceReader {
        public:
            explicit Reader(std::string_view input) : _input(input) {}
            bool ReadBytes(void* value,std::size_t length) noexcept override {
                if (length > _input.size()) return false;
                if (length) std::memcpy(value,_input.data(),length);
                _input.remove_prefix(length);
                return true;
            }
            std::size_t Remaining() const noexcept override { return _input.size(); }
            std::uint32_t SourceSchemaVersion() const noexcept override { return 2; }
        private:
            std::string_view _input;
        } reader(text);
        if (!asset_codec::Read(reader,shader) || reader.Remaining())
            return reject("Invalid binary Shader source.");
    }
    return ValidShader(shader) ? Output::Success(shader) :
        reject("Shader contains repeated pass tags, invalid slots or an unsupported program.");
}
} // namespace tye::render
