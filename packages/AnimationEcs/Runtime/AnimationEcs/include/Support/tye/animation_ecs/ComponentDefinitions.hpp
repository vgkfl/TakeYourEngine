#pragma once
#include <AnimationEcs/include/Data/tye/animation_ecs/Components.hpp>
#include <Ecs/include/Support/tye/ecs/ComponentDataSchema.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <cmath>
#include <tuple>
namespace tye::animation_ecs {
template<class T>struct Definition;
template<>struct Definition<SkeletonInstance> {
    using Value=SkeletonInstance;
    static constexpr auto Type=MakeTypeId("tye.animation.ecs.skeleton_instance");
    static constexpr auto StableName="tye.animation.ecs.skeleton_instance",Name="Skeleton instance";
    static constexpr std::uint32_t Version=1,Kind=TYE_ECS_COMPONENT_DATA_V1;
    static constexpr bool NativeSnapshot=false,StableFieldsSnapshot=true;
    static constexpr std::array Fields{
        ecs::data::Field{"Skeleton asset high",ecs::data::FieldKind::Unsigned64,offsetof(Value,AssetHigh),1,true},
        ecs::data::Field{"Skeleton asset low",ecs::data::FieldKind::Unsigned64,offsetof(Value,AssetLow),2,true},
        ecs::data::Field{"Enabled",ecs::data::FieldKind::Boolean32,offsetof(Value,Enabled),3,true}};
    static constexpr auto Layout=ecs::data::LayoutHash<Value>(Fields);
    static bool Encode(const Value& value,std::vector<std::uint8_t>& bytes)noexcept{return ecs::data::Encode(value,Type,Version,Fields,bytes);}
    static bool Decode(std::span<const std::uint8_t> bytes,Value& value)noexcept{return ecs::data::Decode(bytes,Type,Version,Fields,value);}
    static bool Validate(std::span<const std::byte> bytes)noexcept{if(bytes.size()!=sizeof(Value))return false;Value v;std::memcpy(&v,bytes.data(),sizeof(v));return v.Enabled<=1&&!v.Reserved;}
};
template<>struct Definition<BoneBinding> {
    using Value=BoneBinding;
    static constexpr auto Type=MakeTypeId("tye.animation.ecs.bone_binding");
    static constexpr auto StableName="tye.animation.ecs.bone_binding",Name="Bone binding";
    static constexpr std::uint32_t Version=1,Kind=TYE_ECS_COMPONENT_DATA_V1;
    static constexpr bool NativeSnapshot=false,StableFieldsSnapshot=true;
    static constexpr std::array Fields{
        ecs::data::Field{"Bone key",ecs::data::FieldKind::Unsigned64,offsetof(Value,Bone),1,true},
        ecs::data::Field{"IK root key",ecs::data::FieldKind::Unsigned64,offsetof(Value,Root),2,true},
        ecs::data::Field{"IK middle key",ecs::data::FieldKind::Unsigned64,offsetof(Value,Middle),3,true},
        ecs::data::Field{"Mode (0 Follow, 1 IK, 2 Local override)",ecs::data::FieldKind::Unsigned32,offsetof(Value,Mode),4,true},
        ecs::data::Field{"Enabled",ecs::data::FieldKind::Boolean32,offsetof(Value,Enabled),5,true},
        ecs::data::Field{"Weight",ecs::data::FieldKind::Float32,offsetof(Value,Weight),6,true}};
    static constexpr auto Layout=ecs::data::LayoutHash<Value>(Fields);
    static bool Encode(const Value& value,std::vector<std::uint8_t>& bytes)noexcept{return ecs::data::Encode(value,Type,Version,Fields,bytes);}
    static bool Decode(std::span<const std::uint8_t> bytes,Value& value)noexcept{return ecs::data::Decode(bytes,Type,Version,Fields,value);}
    static bool Validate(std::span<const std::byte> bytes)noexcept{if(bytes.size()!=sizeof(Value))return false;Value v;std::memcpy(&v,bytes.data(),sizeof(v));return v.Mode<=2&&v.Enabled<=1&&std::isfinite(v.Weight)&&v.Weight>=0&&v.Weight<=1;}
};
using ComponentTypes=std::tuple<SkeletonInstance,BoneBinding>;
}
