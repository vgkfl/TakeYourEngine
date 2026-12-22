#pragma once
#include <Transform/include/Interface/tye/transform/TransformApi.h>
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <type_traits>

namespace tye::transform {
inline constexpr TypeId PropagateCommandPort=MakeTypeId("tye.transform.command.propagate");
}
namespace tye::transform_ecs {
inline TyeTransformNodeV4 Node(TyeEcsEntityV1 e) noexcept{return {e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};}
inline TyeEcsEntityV1 Entity(TyeTransformNodeV4 e) noexcept{return {e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};}
struct HierarchyContext {const TyeEcsReadApiV1* Read;const void* World;};
inline const TyeTransformHierarchyV1 Hierarchy{
    sizeof(TyeTransformHierarchyV1),1,TYE_TRANSFORM_HIERARCHY_HASH_V1,
    [](const void* raw,TyeTransformNodeV4 e)->std::uint32_t{const auto& c=*static_cast<const HierarchyContext*>(raw);return c.Read->Alive(c.World,Entity(e));},
    [](const void* raw,TyeTransformNodeV4 e,TyeTransformNodeV4* output)->std::uint32_t{
        const auto& c=*static_cast<const HierarchyContext*>(raw);TyeEcsEntityV1 parent{};
        const auto code=c.Read->Parent(c.World,Entity(e),&parent);if(code==TYE_ECS_OK_V1)*output=Node(parent);return code;
    },
    [](const void* raw)->std::uint32_t{const auto& c=*static_cast<const HierarchyContext*>(raw);return c.Read->Count(c.World);}};
inline bool Valid(const TyeEcsReadApiV1* read,const void* world)noexcept {
    return read && world && read->StructSize>=sizeof(*read) && read->Version==1 && read->ContractHash && read->Alive && read->Parent && read->Children && read->Count;
}
// Local C++ view of one exact domain function table, not another runtime ABI.
// Conversion is fixed typed code; no schema parsing or data pointers persist.
struct WorldApi final {
    std::uint32_t StructSize=0,Version=0;std::uint64_t ContractHash=0;
    template<class Function,bool Write> struct Access {
        Function FunctionPointer=nullptr;
        explicit operator bool()const noexcept{return FunctionPointer!=nullptr;}
        bool operator==(std::nullptr_t)const noexcept{return !FunctionPointer;}
        Access& operator=(std::nullptr_t)noexcept{FunctionPointer=nullptr;return *this;}
        Access& operator=(Function fn)noexcept{FunctionPointer=fn;return *this;}
        std::uint32_t operator()(std::conditional_t<Write,void*,const void*> world,const TyeEcsReadApiV1* read,const void* ecsWorld,TyeEcsEntityV1 entity,std::conditional_t<Write,const TyeTransformTrsV3*,TyeTransformTrsV3*> value)const {
            if(!FunctionPointer || !Valid(read,ecsWorld))return TYE_TRANSFORM_INVALID_V3;
            const HierarchyContext context{read,ecsWorld};return FunctionPointer(world,&Hierarchy,&context,Node(entity),value);
        }
    };
    Access<decltype(TyeTransformWorldApiV4::SetLocal),true> SetLocal;
    Access<decltype(TyeTransformWorldApiV4::GetLocal),false> GetLocal;
    Access<decltype(TyeTransformWorldApiV4::GetWorld),false> GetWorld;
    struct Propagation {
        decltype(TyeTransformWorldApiV4::Propagate) FunctionPointer=nullptr;
        explicit operator bool()const noexcept{return FunctionPointer!=nullptr;}
        std::uint32_t operator()(void* world,const TyeEcsReadApiV1* read,const void* ecsWorld,std::uint32_t* changed)const {
            if(!FunctionPointer || !Valid(read,ecsWorld))return TYE_TRANSFORM_INVALID_V3;
            const HierarchyContext context{read,ecsWorld};return FunctionPointer(world,&Hierarchy,&context,changed);
        }
    } Propagate;
    decltype(TyeTransformWorldApiV4::ComputeKeepWorldLocal) ComputeKeepWorldLocal=nullptr;
    WorldApi()=default;
    WorldApi(const TyeTransformWorldApiV4& api)noexcept {
        if(api.StructSize!=sizeof(api))return;
        StructSize=sizeof(WorldApi);Version=api.Version;ContractHash=api.ContractHash;
        if(Version!=TYE_TRANSFORM_WORLD_API_VERSION_V4 || ContractHash!=TYE_TRANSFORM_WORLD_API_HASH_V4)return;
        SetLocal.FunctionPointer=api.SetLocal;GetLocal.FunctionPointer=api.GetLocal;GetWorld.FunctionPointer=api.GetWorld;
        Propagate.FunctionPointer=api.Propagate;ComputeKeepWorldLocal=api.ComputeKeepWorldLocal;
    }
};
struct ControlView {
    WorldApi World;
    decltype(transform::TransformControlApi::GetWorld) GetWorld=nullptr;
    ControlView(const transform::TransformControlApi& api)noexcept:World(api.World),GetWorld(api.GetWorld){}
};
}
