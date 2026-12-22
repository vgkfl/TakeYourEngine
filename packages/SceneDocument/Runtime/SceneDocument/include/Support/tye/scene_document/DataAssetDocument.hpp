#pragma once
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>

namespace tye::scene_document {
struct DataAssetDocument final {
    ContentRecord Value;
    friend bool operator==(const DataAssetDocument&,const DataAssetDocument&)=default;
};
inline Result<void> ValidateDataAsset(const DataAssetDocument& document){
    if(document.Value.Kind!=RecordKind::Component)return Result<void>::Failure("data_asset.record_kind_invalid","A data asset stores one value record, without scripts, entities or marker presence.");
    ContentDocument envelope;envelope.Entities.push_back({{1,1},{},"Data",{document.Value}});
    auto valid=ValidateContent(envelope);if(!valid)return valid;
    for(const auto& field:document.Value.Fields)if(std::holds_alternative<EntityReference>(field.Value) || std::holds_alternative<ComponentReference>(field.Value))
        return Result<void>::Failure("data_asset.entity_reference_invalid","A shared data asset cannot contain entity or component references from a World content domain.");
    return Result<void>::Success();
}
inline Result<void> ValidateDataAssetType(const DataAssetDocument& document,std::span<const ContentTypeContract> catalog){
    auto valid=ValidateDataAsset(document);if(!valid)return valid;
    ContentDocument envelope;envelope.Entities.push_back({{1,1},{},"Data",{document.Value}});
    const auto found=std::find_if(catalog.begin(),catalog.end(),[&](const auto& type){return type.Type==document.Value.Type;});
    if(found==catalog.end())return Result<void>::Failure("data_asset.type_missing","The data asset's original value type is unavailable in this project.");
    if(!found->DataAssetValue)return Result<void>::Failure("data_asset.type_not_portable","The original type owner has not enabled this type as a shared author value.");
    // A data value does not install a component or require its execution port.
    // Shape/schema and the original owner's value validator still apply.
    auto type=*found;type.RequiredPorts={};return ValidateContentTypes(envelope,std::span(&type,1),{});
}
inline Result<std::string> EncodeDataAsset(DataAssetDocument document){
    auto valid=ValidateDataAsset(document);if(!valid)return Result<std::string>::Failure(valid.GetError());
    std::sort(document.Value.Fields.begin(),document.Value.Fields.end(),[](const auto& a,const auto& b){return a.Id<b.Id;});
    json::Json value(json::Json::Object{{"schemaVersion",content_json::Number(1)},{"record",content_json::WriteRecord(document.Value)}});
    std::string text;content_json::Pretty(text,value);text+='\n';
    if(text.size()>MaxRecordBytes*4)return Result<std::string>::Failure("data_asset.capacity","The encoded data asset exceeds its bounded value capacity.");
    return Result<std::string>::Success(std::move(text));
}
inline Result<DataAssetDocument> DecodeDataAsset(std::string_view text){
    auto limits=CheckJsonInputLimits(text,"data asset",{.Bytes=MaxRecordBytes*4});if(!limits)return Result<DataAssetDocument>::Failure(limits.GetError());
    json::Json value(nullptr);std::string error;DataAssetDocument document;
    if(!json::Parser(text).Parse(value,error) || !value.AsObject() || !json::Schema(*value.AsObject(),1) || !json::Only(*value.AsObject(),{"schemaVersion","record"}) ||
        !json::Find(*value.AsObject(),"record") || !content_json::ReadRecord(*json::Find(*value.AsObject(),"record"),document.Value))return Result<DataAssetDocument>::Failure("data_asset.format_invalid","Data asset must contain its complete versioned portable value record.");
    auto valid=ValidateDataAsset(document);if(!valid)return Result<DataAssetDocument>::Failure(valid.GetError());return Result<DataAssetDocument>::Success(std::move(document));
}
}
