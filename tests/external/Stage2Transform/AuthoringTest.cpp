#include <Ecs/control/EcsWorld.hpp>
#include <Transform/base/TransformWorld.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include <stdexcept>
#include <limits>

namespace {
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
TyeTransformNodeV4 Node(TyeEcsEntityV1 e){return {e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};}
TyeEcsEntityV1 Entity(TyeTransformNodeV4 e){return {e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};}
struct Preview {
    tye::ecs::World* World;
    TyeEcsAuthoringTokenV1 Token;
};
const TyeTransformHierarchyV1 Hierarchy{
    sizeof(TyeTransformHierarchyV1),1,TYE_TRANSFORM_HIERARCHY_HASH_V1,
    [](const void* p,TyeTransformNodeV4 e){const auto& c=*static_cast<const Preview*>(p);return tye::ecs::AuthoringApi().Alive(c.World,c.Token,Entity(e));},
    [](const void* p,TyeTransformNodeV4 e,TyeTransformNodeV4* out){
        const auto& c=*static_cast<const Preview*>(p);TyeEcsEntityV1 parent{};
        const auto result=tye::ecs::AuthoringApi().Parent(c.World,c.Token,Entity(e),&parent);
        if(result==0 && out)*out=Node(parent);
        return result;
    },
    [](const void* p){const auto& c=*static_cast<const Preview*>(p);return tye::ecs::AuthoringApi().Count(c.World,c.Token);}
};
TyeTransformTrsV3 Trs(float x){return {{x,0,0},{0,0,0,1},{1,1,1}};}
}
int main(){
    tye::ecs::World ecs(4,2);tye::transform::World transforms(4,2);
    const auto& ea=tye::ecs::AuthoringApi();const auto& ta=tye::transform::AuthoringApi();
    const auto api=tye::transform_ecs::WorldApi(tye::transform::Api());
    TyeEcsEntityV1 old{};Check(ecs.QueueCreate({},&old)==0 && ecs.Commit()==0,"seed ECS");
    auto oldLocal=Trs(5);Check(api.SetLocal(&transforms,&tye::ecs::ReadApi(),&ecs,old,&oldLocal)==0,"seed Transform");
    TyeEcsAuthoringTokenV1 et{};TyeTransformAuthoringTokenV1 tt{};
    Check(ea.Begin(&ecs,&et)==0,"begin ECS");TyeEcsEntityV1 added{};
    Check(ea.Create(&ecs,et,&added)==0 && ea.Reparent(&ecs,et,added,old)==0 && ea.Seal(&ecs,et)==0,"seal candidate hierarchy");
    const Preview view{&ecs,et};
    TyeTransformAuthoringValueV1 write{Node(added),Trs(2)};
    Check(ta.Prepare(&transforms,&Hierarchy,&view,&write,1,nullptr,0,&tt)==0,"prepare candidate Transform with unborn ECS nodes");
    TyeTransformTrsV3 current{};
    Check(api.GetLocal(&transforms,&tye::ecs::ReadApi(),&ecs,old,&current)==0 && current.Position.X==5 && !ecs.Alive(added),"preparation altered live World");
    Check(ta.Abort(&transforms,tt)==0 && ea.Abort(&ecs,et)==0,"abort participant batch");
    Check(ea.Begin(&ecs,&et)==0 && ea.Create(&ecs,et,&added)==0 && ea.Reparent(&ecs,et,added,old)==0 && ea.Seal(&ecs,et)==0,"prepare second hierarchy");
    const Preview second{&ecs,et};write.Node=Node(added);
    Check(ta.Prepare(&transforms,&Hierarchy,&second,&write,1,nullptr,0,&tt)==0,"prepare second Transform");
    Check(ta.Ready(&transforms,tt)==0 && ea.Ready(&ecs,et)==0,"participants not ready");
    Check(ea.Adopt(&ecs,et)==0 && ta.Adopt(&transforms,tt)==0,"adopt participants");
    Check(api.GetWorld(&transforms,&tye::ecs::ReadApi(),&ecs,added,&current)==0 && current.Position.X==7,"candidate propagation was not adopted");
    Check(ea.Begin(&ecs,&et)==0 && ea.Seal(&ecs,et)==0,"invalid value hierarchy");
    const Preview invalid{&ecs,et};write.Local.Rotation={0,0,0,0};
    Check(ta.Prepare(&transforms,&Hierarchy,&invalid,&write,1,nullptr,0,&tt)==TYE_TRANSFORM_INVALID_V3,"invalid quaternion accepted");
    Check(ea.Abort(&ecs,et)==0 && api.GetWorld(&transforms,&tye::ecs::ReadApi(),&ecs,added,&current)==0 && current.Position.X==7,"failed Transform preparation changed live data");
    Check(ea.Begin(&ecs,&et)==0 && ea.Destroy(&ecs,et,added)==0 && ea.Seal(&ecs,et)==0,"unload hierarchy");
    const Preview removed{&ecs,et};const auto removedNode=Node(added);
    Check(ta.Prepare(&transforms,&Hierarchy,&removed,nullptr,0,&removedNode,1,&tt)==0 && ea.Adopt(&ecs,et)==0 && ta.Adopt(&transforms,tt)==0,"unload participants");
    Check(ecs.Alive(old) && !ecs.Alive(added) && api.GetLocal(&transforms,&tye::ecs::ReadApi(),&ecs,old,&current)==0 && current.Position.X==5,"unload altered unrelated Transform");
}
