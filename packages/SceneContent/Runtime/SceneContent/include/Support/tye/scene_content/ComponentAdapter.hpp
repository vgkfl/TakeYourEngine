#pragma once
#include <SceneContent/include/Support/tye/scene_content/SceneRuntime.hpp>
#include <Ecs/include/Support/tye/ecs/ComponentDataSchema.hpp>
#include <cstring>

namespace tye::scene_content {
inline ValueKind ContentKind(ecs::data::FieldKind kind) {
    using F=ecs::data::FieldKind;
    switch(kind){
    case F::Unsigned32:return ValueKind::Uint32;
    case F::Unsigned64:return ValueKind::Uint64;
    case F::Boolean32:case F::Boolean:return ValueKind::Boolean;
    case F::Float32:return ValueKind::Float32;
    case F::Float3:return ValueKind::Float3;
    case F::Int32:return ValueKind::Int32;
    case F::Utf8:return ValueKind::Text;
    }
    throw std::invalid_argument("Unsupported persistent component field.");
}
// Semantic author schema deliberately excludes native offsets/alignment.
inline std::uint64_t ContentSchema(TypeId type,std::uint32_t version,RecordKind kind,std::span<const FieldContract> fields) {
    std::uint64_t hash=MakeTypeId("tye.content.component.fields.v1");
    const auto append=[&](std::uint64_t value){for(unsigned i=0;i<8;++i){hash^=value&255;hash*=1099511628211ull;value>>=8;}};
    append(type);append(version);append(static_cast<unsigned>(kind));
    std::vector<FieldContract> ordered(fields.begin(),fields.end());
    std::sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){return a.Id<b.Id;});
    for(const auto& field:ordered){append(field.Id);append(static_cast<unsigned>(field.Kind));append(field.TextCapacity);append(field.ReferencedComponent);}
    return hash;
}
template<class T,class Definition> struct MarkerAdapter final {
    static_assert(std::is_empty_v<T> && std::is_trivially_copyable_v<T>);
    static_assert(Definition::Kind>=TYE_ECS_COMPONENT_MARKER_V1 && Definition::Kind<=TYE_ECS_COMPONENT_LAYER_V1);
    static constexpr RecordKind Kind=Definition::Kind==TYE_ECS_COMPONENT_TAG_V1?RecordKind::Tag:
        Definition::Kind==TYE_ECS_COMPONENT_LAYER_V1?RecordKind::Layer:RecordKind::Marker;
    static ContentRecord Capture(){
        return {Definition::Type,Definition::Version,ContentSchema(Definition::Type,Definition::Version,Kind,{}),Kind,true,{}};
    }
    static ContentTypeContract Contract(){
        const auto record=Capture();
        return {record.Type,record.Version,record.Schema,Kind,{},{},Definition::Name,nullptr,
            +[](){return Result<ContentRecord>::Success(Capture());}};
    }
    static TypeBinding Binding(){return {Contract(),0,nullptr,{Definition::Type,Definition::Layout,Definition::Version,0}};}
};

template<class T,class Definition> struct ComponentAdapter final {
    static_assert(std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>);
    static std::vector<FieldContract> Fields(){
        std::vector<FieldContract> output;
        for(const auto& field:Definition::Fields)if(!field.Transient)output.push_back({field.Id,ContentKind(field.Kind),field.Capacity,0,field.Editable,field.Name});
        return output;
    }
    static ContentTypeContract Contract(std::span<const FieldContract> fields,std::span<const TypeId> ports={}) {
        ContentTypeContract contract{Definition::Type,Definition::Version,ContentSchema(Definition::Type,Definition::Version,RecordKind::Component,fields),RecordKind::Component,fields,ports,{}};
        if constexpr(requires{Definition::Name;})contract.Name=Definition::Name;
        if constexpr(requires{Definition::DataAssetValue;})contract.DataAssetValue=Definition::DataAssetValue;
        contract.ValidateRecord=&ValidateRecord;
        contract.CreateRecord=[](){return Result<ContentRecord>::Success(Capture(T{}));};
        return contract;
    }
    static Result<T> Decode(const ContentRecord& record) {
        T candidate{};
        for(const auto& field:Definition::Fields) {
            if(field.Transient)continue;
            const auto found=std::find_if(record.Fields.begin(),record.Fields.end(),[&](const auto& value){return value.Id==field.Id;});
            if(found==record.Fields.end() || KindOf(found->Value)!=ContentKind(field.Kind) || !ecs::data::ValidField(field,sizeof(T)))
                return Result<T>::Failure("content.component_field_invalid","A persistent field differs from its compiled native adapter.");
            auto* target=reinterpret_cast<std::byte*>(&candidate)+field.Offset;
            using F=ecs::data::FieldKind;
            switch(field.Kind){
            case F::Unsigned32:{const auto v=std::get<std::uint32_t>(found->Value);std::memcpy(target,&v,4);break;}
            case F::Unsigned64:{const auto v=std::get<std::uint64_t>(found->Value);std::memcpy(target,&v,8);break;}
            case F::Int32:{const auto v=std::get<std::int32_t>(found->Value);std::memcpy(target,&v,4);break;}
            case F::Boolean:{const auto v=std::get<bool>(found->Value);std::memcpy(target,&v,sizeof(v));break;}
            case F::Boolean32:{const std::uint32_t v=std::get<bool>(found->Value);std::memcpy(target,&v,4);break;}
            case F::Float32:{const auto v=std::get<float>(found->Value);std::memcpy(target,&v,4);break;}
            case F::Float3:{const auto& v=std::get<std::array<float,3>>(found->Value);std::memcpy(target,v.data(),12);break;}
            case F::Utf8:{const auto& v=std::get<std::string>(found->Value);if(!ValidContentText(v,field.Capacity-1))return Result<T>::Failure("content.text_capacity","Component text exceeds its native capacity.");std::memset(target,0,field.Capacity);std::memcpy(target,v.data(),v.size());break;}
            }
        }
        if constexpr(requires{Definition::Validate(std::span<const std::byte>{});}) {
            if(!Definition::Validate({reinterpret_cast<const std::byte*>(&candidate),sizeof(candidate)}))
                return Result<T>::Failure("content.component_rejected","The component owner rejected its candidate values.");
        }
        return Result<T>::Success(candidate);
    }
    static Result<void> ValidateRecord(const ContentRecord& record){
        auto candidate=Decode(record);return candidate?Result<void>::Success():Result<void>::Failure(candidate.GetError());
    }
    static Result<void> Stage(void*,const PreparedEcs& ecs,const PreparedRecord& input){
        auto value=Decode(*input.Record);if(!value)return Result<void>::Failure(value.GetError());
        const auto& candidate=value.Value();
        if(!ecs.Api->Set || ecs.Api->Set(ecs.World,ecs.Token,Definition::Type,input.Target->Entity,&candidate,sizeof(candidate))!=TYE_ECS_OK_V1)
            return Result<void>::Failure("content.component_rejected","ECS rejected a prepared native component.");
        return Result<void>::Success();
    }
    static ContentRecord Capture(const T& value){
        const auto fields=Fields();const auto contract=Contract(fields);
        ContentRecord record{contract.Type,contract.Version,contract.Schema,RecordKind::Component,true,{}};
        const auto* bytes=reinterpret_cast<const std::byte*>(&value);
        for(const auto& field:Definition::Fields){if(field.Transient)continue;if(!ecs::data::ValidField(field,sizeof(T)))throw std::invalid_argument("Invalid native component field.");
            const auto* source=bytes+field.Offset;FieldValue result=false;using F=ecs::data::FieldKind;
            switch(field.Kind){
            case F::Unsigned32:{std::uint32_t v;std::memcpy(&v,source,4);result=v;break;}
            case F::Unsigned64:{std::uint64_t v;std::memcpy(&v,source,8);result=v;break;}
            case F::Int32:{std::int32_t v;std::memcpy(&v,source,4);result=v;break;}
            case F::Boolean:{bool v;std::memcpy(&v,source,sizeof(v));result=v;break;}
            case F::Boolean32:{std::uint32_t v;std::memcpy(&v,source,4);if(v>1)throw std::invalid_argument("Invalid Boolean32 component field.");result=v!=0;break;}
            case F::Float32:{float v;std::memcpy(&v,source,4);result=v;break;}
            case F::Float3:{std::array<float,3> v;std::memcpy(v.data(),source,12);result=v;break;}
            case F::Utf8:{std::string_view text;if(!ecs::data::ReadUtf8(source,field.Capacity,text))throw std::invalid_argument("Invalid UTF-8 component field.");result=std::string(text);break;}
            }
            record.Fields.push_back({field.Id,std::move(result)});
        }
        return record;
    }
    static TypeBinding Binding(std::span<const FieldContract> fields,std::span<const TypeId> ports={}) {
        return {Contract(fields,ports),0,&Stage,{Definition::Type,Definition::Layout,Definition::Version,sizeof(T)}};
    }
};
} // namespace tye::scene_content
