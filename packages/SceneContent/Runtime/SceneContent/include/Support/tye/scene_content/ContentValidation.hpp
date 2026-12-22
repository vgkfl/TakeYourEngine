#pragma once
#include <SceneContent/include/Interface/tye/scene_content/ContentValidationApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>

namespace tye::scene_content {
inline Result<void> ValidateEntityNames(const scene_document::ContentDocument& document,std::size_t maximum){
    for(const auto& entity:document.Entities)if(entity.Name.size()>maximum)return Result<void>::Failure(Error::Compose(
        "content.entity_name_capacity",{"Entity ",scene_document::content_json::IdText(entity.Id),", Name exceeds this project's author name capacity."}));
    return Result<void>::Success();
}
inline std::uint32_t ValidateSourceText(const char* bytes,std::uint64_t count,
    std::span<const scene_document::ContentTypeContract> catalog,std::span<const TypeId> ports,
    std::size_t nameCapacity,abi::ModuleError* error)noexcept{
    if(!bytes || !count || count>scene_document::MaxEncodedBytes){abi::SetModuleError(error,"content.validation_input_invalid","A complete bounded content source is required.");return 0;}
    try{
        auto document=scene_document::DecodeContentText({bytes,static_cast<std::size_t>(count)});
        if(!document){abi::SetModuleError(error,document.GetError().Code(),document.GetError().Message());return 0;}
        auto valid=scene_document::ValidateContentTypes(document.Value(),catalog,ports);
        if(valid)valid=ValidateEntityNames(document.Value(),nameCapacity);
        if(!valid){abi::SetModuleError(error,valid.GetError().Code(),valid.GetError().Message());return 0;}
        if(error)*error={};return 1;
    }catch(const std::bad_alloc&){abi::SetModuleError(error,"content.validation_allocation_failed","The owner could not prepare source validation.");return 0;}
    catch(const std::exception& failure){abi::SetModuleError(error,"content.validation_failed",failure.what());return 0;}
    catch(...){abi::SetModuleError(error,"content.validation_failed","The source author owner could not validate its document.");return 0;}
}
}
