#pragma once
#include <SceneContent/include/Support/tye/scene_content/ComponentAdapter.hpp>
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp>
#include <Transform/include/Support/tye/transform/TrsValidation.hpp>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptControlApi.hpp>

namespace tye::scene_content {
inline TyeTransformNodeV4 TransformNode(TyeEcsEntityV1 e) noexcept{return {e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};}
struct EcsPreviewHierarchy final {
    const PreparedEcs* Prepared;
    static const TyeTransformHierarchyV1 Api;
};
inline const TyeTransformHierarchyV1 EcsPreviewHierarchy::Api{
        sizeof(TyeTransformHierarchyV1),1,TYE_TRANSFORM_HIERARCHY_HASH_V1,
        [](const void* p,TyeTransformNodeV4 n){const auto& e=*static_cast<const EcsPreviewHierarchy*>(p)->Prepared;return e.Api->Alive(e.World,e.Token,{n.WorldIndex,n.WorldGeneration,n.Slot,n.Generation});},
        [](const void* p,TyeTransformNodeV4 n,TyeTransformNodeV4* out){
            const auto& e=*static_cast<const EcsPreviewHierarchy*>(p)->Prepared;TyeEcsEntityV1 parent{};
            const auto code=e.Api->Parent(e.World,e.Token,{n.WorldIndex,n.WorldGeneration,n.Slot,n.Generation},&parent);
            if(code==0 && out)*out=TransformNode(parent);return code;
        },
        [](const void* p){const auto& e=*static_cast<const EcsPreviewHierarchy*>(p)->Prepared;return e.Api->Count(e.World,e.Token);}
};
using TrsDefinition=generated_data_layout::Definition<TyeTransformTrsV3>;
inline const std::array<FieldContract,10> LocalTransformFields=[] {
    std::array<FieldContract,10> fields{};
    constexpr std::array names{"Position.X","Position.Y","Position.Z","Rotation.X","Rotation.Y","Rotation.Z","Rotation.W","Scale.X","Scale.Y","Scale.Z"};
    for(unsigned i=0;i<fields.size();++i)fields[i]={TrsDefinition::Fields[i].Name,ValueKind::Float32,0,0,true,names[i]};
    return fields;
}();
inline Result<void> ValidateLocalTransformRecord(const ContentRecord& record){
    TyeTransformTrsV3 value{};
    for(const auto& native:TrsDefinition::Fields){
        const auto found=std::find_if(record.Fields.begin(),record.Fields.end(),[&](const auto& field){return field.Id==native.Name;});
        const auto* scalar=found==record.Fields.end()?nullptr:std::get_if<float>(&found->Value);
        if(!scalar)return Result<void>::Failure("content.transform_field","Transform author fields differ from the owner contract.");
        std::memcpy(reinterpret_cast<std::byte*>(&value)+native.Offset,scalar,sizeof(float));
    }
    return transform::NormalizeTrs(value)?Result<void>::Success():Result<void>::Failure("content.transform_rejected","Transform author values cannot be normalized by their owner.");
}
inline ContentRecord LocalTransformRecord(const TyeTransformTrsV3& value);
inline ContentTypeContract LocalTransformContract(std::span<const TypeId> requiredPorts={}) {
    return {TrsDefinition::Type,TrsDefinition::Version,ContentSchema(TrsDefinition::Type,TrsDefinition::Version,RecordKind::Component,LocalTransformFields),RecordKind::Component,LocalTransformFields,requiredPorts,"Transform",&ValidateLocalTransformRecord,
        +[](){return Result<ContentRecord>::Success(LocalTransformRecord({{0,0,0},{0,0,0,1},{1,1,1}}));}};
}
inline ContentRecord LocalTransformRecord(const TyeTransformTrsV3& value) {
    const auto contract=LocalTransformContract();
    ContentRecord record{contract.Type,contract.Version,contract.Schema,RecordKind::Component,true,{}};
    for(const auto& field:TrsDefinition::Fields) {
        float scalar{};std::memcpy(&scalar,reinterpret_cast<const std::byte*>(&value)+field.Offset,sizeof(scalar));
        record.Fields.push_back({field.Name,scalar});
    }
    return record;
}
struct TransformParticipant final {
    const transform::TransformControlApi* Api=nullptr;
    void* World=nullptr;
    TyeTransformAuthoringTokenV1 Token{};
    Participant Interface(){
        return {this,
            [](void* p,const PreparedEcs& ecs,std::span<const TyeEcsEntityV1> scope,std::span<const PreparedRecord> records,std::span<const RemovedRecord> removals)->Result<void>{
                auto& self=*static_cast<TransformParticipant*>(p);
                if(!self.Api || !self.World || !self.Api->Authoring.Prepare)return Result<void>::Failure("content.transform_missing","World lacks the prepared Transform owner.");
                std::vector<TyeTransformAuthoringValueV1> values;
                std::vector<TyeTransformNodeV4> removed;
                for(const auto& item:records) {
                    if(item.Record->Type!=TrsDefinition::Type)return Result<void>::Failure("content.transform_type","Transform participant received another owner's record.");
                    TyeTransformAuthoringValueV1 value{TransformNode(item.Target->Entity),{}};
                    for(const auto& native:TrsDefinition::Fields) {
                        const auto field=std::find_if(item.Record->Fields.begin(),item.Record->Fields.end(),[&](const auto& v){return v.Id==native.Name;});
                        if(field==item.Record->Fields.end() || !std::holds_alternative<float>(field->Value))return Result<void>::Failure("content.transform_field","Transform field differs from its owner layout.");
                        const auto scalar=std::get<float>(field->Value);
                        std::memcpy(reinterpret_cast<std::byte*>(&value.Local)+native.Offset,&scalar,sizeof(scalar));
                    }
                    values.push_back(value);
                }
                for(const auto entity:scope)if(!ecs.Api->Alive(ecs.World,ecs.Token,entity))removed.push_back(TransformNode(entity));
                for(const auto& item:removals){if(item.Record->Type!=TrsDefinition::Type)return Result<void>::Failure("content.transform_type","Transform removal belongs to another owner.");removed.push_back(TransformNode(item.Target->Entity));}
                // SetLocal replaces a stale generation in the original slot.
                // Do not also retire that slot when the prepared ECS has
                // already assigned its next generation to a restored member.
                std::erase_if(removed,[&](const auto node){return std::any_of(values.begin(),values.end(),[&](const auto& value){return value.Node.Slot==node.Slot;});});
                const EcsPreviewHierarchy hierarchy{&ecs};self.Token={};
                if(self.Api->Authoring.Prepare(self.World,&EcsPreviewHierarchy::Api,&hierarchy,values.data(),values.size(),removed.data(),removed.size(),&self.Token)!=TYE_TRANSFORM_OK_V3)
                    return Result<void>::Failure("content.transform_rejected","Transform candidate normalization or propagation failed.");
                return Result<void>::Success();
            },
            [](const void* p) noexcept {const auto& s=*static_cast<const TransformParticipant*>(p);return s.Api->Authoring.Ready(s.World,s.Token)==TYE_TRANSFORM_OK_V3;},
            [](void* p) noexcept {auto& s=*static_cast<TransformParticipant*>(p);if(s.Api->Authoring.Adopt(s.World,s.Token)!=TYE_TRANSFORM_OK_V3)std::terminate();s.Token={};},
            [](void* p) noexcept {auto& s=*static_cast<TransformParticipant*>(p);if(s.Token.Value){s.Api->Authoring.Abort(s.World,s.Token);s.Token={};}},
            [](void*) noexcept {}
        };
    }
};
inline ValueKind ScriptValueKind(std::uint32_t kind) {
    switch(kind){
    case TYE_SCRIPT_INT32:return ValueKind::Int32;case TYE_SCRIPT_UINT32:return ValueKind::Uint32;
    case TYE_SCRIPT_UINT64:return ValueKind::Uint64;case TYE_SCRIPT_BOOL:return ValueKind::Boolean;
    case TYE_SCRIPT_FLOAT:return ValueKind::Float32;case TYE_SCRIPT_VEC3:return ValueKind::Float3;
    case TYE_SCRIPT_TEXT:return ValueKind::Text;case TYE_SCRIPT_ENTITY:return ValueKind::Entity;
    case TYE_SCRIPT_COMPONENT:return ValueKind::Component;
    default:throw std::invalid_argument("Unsupported script author field kind.");
    }
}
inline std::vector<FieldContract> ScriptFields(std::span<const TyeScriptFieldV1> fields) {
    std::vector<FieldContract> result;
    for(const auto& field:fields)if(!field.Transient)result.push_back({field.Id,ScriptValueKind(field.Kind),field.Kind==TYE_SCRIPT_TEXT?TYE_SCRIPT_TEXT_BYTES+1u:0u,field.ComponentTypeId,field.Editable!=0,field.Name});
    return result;
}
inline Result<TyeScriptValueV1> ScriptValue(const ContentField& field,std::span<const Member> members) {
    TyeScriptValueV1 output{};
    const auto ref=[&](AuthoredId local)->TyeEcsEntityRefV1 {
        if(!local.IsValid())return {};
        const auto* member=FindMember(members,local);
        if(!member)throw std::invalid_argument("Script reference is outside its content instance.");
        return member->Reference;
    };
    switch(KindOf(field.Value)){
    case ValueKind::Boolean:output.Kind=TYE_SCRIPT_BOOL;output.Unsigned=std::get<bool>(field.Value);break;
    case ValueKind::Int32:output.Kind=TYE_SCRIPT_INT32;output.Integer=std::get<std::int32_t>(field.Value);break;
    case ValueKind::Uint32:output.Kind=TYE_SCRIPT_UINT32;output.Unsigned=std::get<std::uint32_t>(field.Value);break;
    case ValueKind::Uint64:output.Kind=TYE_SCRIPT_UINT64;output.Unsigned=std::get<std::uint64_t>(field.Value);break;
    case ValueKind::Float32:output.Kind=TYE_SCRIPT_FLOAT;output.Vector[0]=std::get<float>(field.Value);break;
    case ValueKind::Float3:output.Kind=TYE_SCRIPT_VEC3;std::copy_n(std::get<std::array<float,3>>(field.Value).data(),3,output.Vector);break;
    case ValueKind::Text:{const auto& text=std::get<std::string>(field.Value);if(text.size()>TYE_SCRIPT_TEXT_BYTES)return Result<TyeScriptValueV1>::Failure("content.script_text","Script text exceeds owner capacity.");output.Kind=TYE_SCRIPT_TEXT;output.TextSize=text.size();std::memcpy(output.Text,text.data(),text.size());break;}
    case ValueKind::Entity:output.Kind=TYE_SCRIPT_ENTITY;output.Entity=ref(std::get<EntityReference>(field.Value).Entity);break;
    case ValueKind::Component:{const auto& c=std::get<ComponentReference>(field.Value);output.Kind=TYE_SCRIPT_COMPONENT;output.Entity=ref(c.Entity);output.Unsigned=c.Type;break;}
    default:return Result<TyeScriptValueV1>::Failure("content.script_kind","Unsupported script field in content.");
    }
    return Result<TyeScriptValueV1>::Success(output);
}
struct ScriptParticipant final {
    const ecs_script::EcsScriptControlApi* Api=nullptr;
    void* World=nullptr;
    TyeScriptAuthoringTokenV1 Token{};
    Participant Interface(){
        return {this,
            [](void* p,const PreparedEcs& ecs,std::span<const TyeEcsEntityV1> scope,std::span<const PreparedRecord> records,std::span<const RemovedRecord> removals)->Result<void>{
                auto& self=*static_cast<ScriptParticipant*>(p);
                if(!self.Api || !self.World || !self.Api->Authoring.Prepare)return Result<void>::Failure("content.scripts_missing","World lacks the scoped script authoring owner.");
                std::vector<TyeScriptAuthoringInstanceV1> rows;
                std::vector<TyeScriptAuthoringRemovalV1> removed;removed.reserve(removals.size());
                for(const auto& item:removals){if(item.Record->Kind!=RecordKind::Script)return Result<void>::Failure("content.script_type","Script removal belongs to another owner.");removed.push_back({item.Target->Entity,item.Record->Type});}
                std::vector<std::vector<TyeScriptAuthoringFieldV1>> fields;fields.reserve(records.size());rows.reserve(records.size());
                for(const auto& item:records) {
                    if(item.Record->Kind!=RecordKind::Script)return Result<void>::Failure("content.script_type","Script participant received a non-script record.");
                    fields.emplace_back();auto& values=fields.back();values.reserve(item.Record->Fields.size());
                    for(const auto& field:item.Record->Fields){auto value=ScriptValue(field,item.Members);if(!value)return Result<void>::Failure(value.GetError());values.push_back({field.Id,value.Value()});}
                    rows.push_back({item.Target->Entity,item.Target->Reference,item.Record->Type,item.Record->Schema,item.Record->Version,item.Record->Enabled,values.data(),static_cast<std::uint32_t>(values.size())});
                }
                self.Token={};
                if(self.Api->Authoring.Prepare(self.World,ecs.Api,ecs.World,ecs.Token,scope.data(),scope.size(),rows.data(),rows.size(),removed.data(),removed.size(),&self.Token)!=TYE_ECS_SCRIPT_OK_V1)
                    return Result<void>::Failure("content.scripts_rejected","Scoped script fields, identities or candidate construction failed.");
                return Result<void>::Success();
            },
            [](const void* p) noexcept {const auto& s=*static_cast<const ScriptParticipant*>(p);return s.Api->Authoring.Ready(s.World,s.Token)==TYE_ECS_SCRIPT_OK_V1;},
            [](void* p) noexcept {auto& s=*static_cast<ScriptParticipant*>(p);if(s.Api->Authoring.Adopt(s.World,s.Token)!=TYE_ECS_SCRIPT_OK_V1)std::terminate();},
            [](void* p) noexcept {auto& s=*static_cast<ScriptParticipant*>(p);if(s.Token.Value){s.Api->Authoring.Abort(s.World,s.Token);s.Token={};}},
            [](void* p) noexcept {auto& s=*static_cast<ScriptParticipant*>(p);if(s.Api->Authoring.Finish(s.World,s.Token)!=TYE_ECS_SCRIPT_OK_V1)std::terminate();s.Token={};}
        };
    }
};
} // namespace tye::scene_content
