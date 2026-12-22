#pragma once
#include <ProjectManager/include/Interface/tye/project/ProjectAssetApi.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <charconv>

namespace tye::project {
inline std::string AssetIdText(abi::ProjectAssetId id){
    std::string text(32,'0');constexpr char hex[]="0123456789abcdef";
    for(unsigned half=0;half<2;++half){auto value=half?id.Low:id.High;for(unsigned i=0;i<16;++i){text[half*16+15-i]=hex[value&15];value>>=4;}}
    return text;
}
inline Result<abi::ProjectAssetId> ParseAssetId(std::string_view text){
    abi::ProjectAssetId id;
    if(text.size()!=32)return Result<abi::ProjectAssetId>::Failure("project.asset_id_invalid","Asset identity requires 32 hexadecimal digits.");
    for(unsigned half=0;half<2;++half){auto& value=half?id.Low:id.High;const auto* start=text.data()+half*16;
        const auto parsed=std::from_chars(start,start+16,value,16);
        if(parsed.ec!=std::errc{} || parsed.ptr!=start+16)return Result<abi::ProjectAssetId>::Failure("project.asset_id_invalid","Invalid hexadecimal asset identity.");}
    if(!id.IsValid())return Result<abi::ProjectAssetId>::Failure("project.asset_id_invalid","Asset identity cannot be zero.");
    return Result<abi::ProjectAssetId>::Success(id);
}
inline Result<std::string> EncodeProjectAssetMetadata(abi::ProjectAssetId id){
    if(!id.IsValid())return Result<std::string>::Failure("project.asset_id_invalid","Asset metadata requires a persistent nonzero identity.");
    return Result<std::string>::Success("{\n  \"assetId\": \""+AssetIdText(id)+"\",\n  \"schemaVersion\": 1\n}\n");
}
inline Result<abi::ProjectAssetId> DecodeProjectAssetMetadata(std::string_view text){
    auto limits=CheckJsonInputLimits(text,"asset metadata",{.Bytes=65536});
    if(!limits)return Result<abi::ProjectAssetId>::Failure(limits.GetError());
    json::Json parsed(nullptr);std::string error;
    if(!json::Parser(text).Parse(parsed,error) || !parsed.AsObject() || !json::Schema(*parsed.AsObject(),1) ||
        !json::Only(*parsed.AsObject(),{"schemaVersion","assetId","importSettings"}) ||
        (json::Find(*parsed.AsObject(),"importSettings") && !json::Find(*parsed.AsObject(),"importSettings")->AsObject()))
        return Result<abi::ProjectAssetId>::Failure("project.asset_metadata_invalid","Invalid asset metadata format.");
    const auto* value=json::Find(*parsed.AsObject(),"assetId");const auto* id=value?value->AsString():nullptr;
    if(!id)return Result<abi::ProjectAssetId>::Failure("project.asset_id_invalid","Asset metadata has no identity.");
    return ParseAssetId(*id);
}
} // namespace tye::project
