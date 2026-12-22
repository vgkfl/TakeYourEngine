#pragma once
#include <SceneContent/include/Support/tye/scene_content/DomainParticipants.hpp>
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>

namespace tye::scene_content {
// Read the declared Data defaults without constructing the gameplay object or
// invoking its lifecycle. Runtime entity identities are never author defaults.
template<class T> Result<ContentRecord> ScriptDefaultRecord() {
    using Definition=ecs_script::ScriptDefinition<T>;
    using Data=std::remove_cvref_t<decltype(std::declval<T&>().Data)>;
    static_assert(Definition::Fields.size()<=TYE_SCRIPT_MAX_FIELDS);
    try {
        const Data defaults{};
        const auto type=ecs_script::ScriptType<T>();
        ContentRecord record{type.TypeId,type.Version,type.ContractHash,RecordKind::Script,true,{}};
        for(const auto& field:Definition::Fields){
            if(field.Transient)continue;
            const auto nameEnd=std::find(std::begin(field.Name),std::end(field.Name),'\0');
            const std::string_view name(field.Name,nameEnd-field.Name);
            const auto invalid=[&](std::string_view reason){return Result<ContentRecord>::Failure(Error::Compose(
                "content.script_default_invalid",{"Script ",Definition::Name,", field ",name,": ",reason}));};
            TyeScriptValueV1 value{};
            if(nameEnd==std::end(field.Name) || !Definition::Read(defaults,field.Id,value) || value.Kind!=field.Kind)
                return invalid("the declared default cannot be read by its field codec.");
            FieldValue authored=false;
            switch(value.Kind){
            case TYE_SCRIPT_BOOL:
                if(value.Unsigned>1)return invalid("invalid Boolean value.");
                authored=value.Unsigned!=0;break;
            case TYE_SCRIPT_INT32:authored=value.Integer;break;
            case TYE_SCRIPT_UINT32:
                if(value.Unsigned>UINT32_MAX)return invalid("value exceeds uint32.");
                authored=static_cast<std::uint32_t>(value.Unsigned);break;
            case TYE_SCRIPT_UINT64:authored=value.Unsigned;break;
            case TYE_SCRIPT_FLOAT:
                if(!std::isfinite(value.Vector[0]))return invalid("non-finite scalar.");
                authored=value.Vector[0];break;
            case TYE_SCRIPT_VEC3:
                for(float scalar:value.Vector)if(!std::isfinite(scalar))return invalid("non-finite vector.");
                authored=std::array<float,3>{value.Vector[0],value.Vector[1],value.Vector[2]};break;
            case TYE_SCRIPT_TEXT:
                if(value.TextSize>TYE_SCRIPT_TEXT_BYTES || !ValidContentText({value.Text,value.TextSize},TYE_SCRIPT_TEXT_BYTES))
                    return invalid("invalid or oversized UTF-8 text.");
                authored=std::string(value.Text,value.TextSize);break;
            case TYE_SCRIPT_ENTITY:
                if(value.Entity.High || value.Entity.Low)return invalid("runtime entity references cannot be source defaults.");
                authored=EntityReference{};break;
            case TYE_SCRIPT_COMPONENT:
                if(value.Entity.High || value.Entity.Low || !field.ComponentTypeId || value.Unsigned!=field.ComponentTypeId)
                    return invalid("runtime component references cannot be source defaults.");
                authored=ComponentReference{{},field.ComponentTypeId};break;
            default:return invalid("unsupported persistent field kind.");
            }
            record.Fields.push_back({field.Id,std::move(authored)});
        }
        return Result<ContentRecord>::Success(std::move(record));
    }catch(const std::exception& error){return Result<ContentRecord>::Failure("content.script_default_failed",error.what());}
    catch(...){return Result<ContentRecord>::Failure("content.script_default_failed","The script Data default recipe failed; no gameplay instance was created.");}
}

template<class T> ContentTypeContract ScriptContract(std::span<const FieldContract> fields,std::span<const TypeId> ports={}) {
    const auto type=ecs_script::ScriptType<T>();
    return {type.TypeId,type.Version,type.ContractHash,RecordKind::Script,fields,ports,
        type.Authoring->DisplayName,nullptr,&ScriptDefaultRecord<T>};
}
} // namespace tye::scene_content
