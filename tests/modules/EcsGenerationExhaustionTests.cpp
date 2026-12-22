#include "../../modules/core/Ecs/control/EcsWorld.hpp"
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
struct Header {
    std::uint64_t Magic;
    std::uint32_t WorldIndex, WorldGeneration, SlotCount, ComponentCount;
    std::uint64_t CatalogHash, IdentityNamespace, NextIdentity;
};
struct Slot {
    std::uint32_t Generation, Parent;
    std::uint8_t Live, Reserved[3];
    std::uint32_t Reserved1;
    TyeEcsEntityRefV1 Persistent;
};
static_assert(sizeof(Header)==48 && sizeof(Slot)==32);
void Check(bool value,const char* message) {if(!value)throw std::runtime_error(message);}
std::vector<std::uint8_t> Boundary(tye::ecs::World& world,std::uint32_t generation,bool live) {
    TyeEcsEntityV1 entity{};
    Check(world.QueueCreate({},&entity)==0 && world.Commit()==0,"create exhaustion fixture");
    auto bytes=world.Capture();Slot slot{};
    std::memcpy(&slot,bytes.data()+sizeof(Header)+sizeof(Slot),sizeof(slot));
    slot.Generation=generation;slot.Live=live;
    std::memcpy(bytes.data()+sizeof(Header)+sizeof(Slot),&slot,sizeof(slot));
    Check(world.Restore(bytes.data(),bytes.size())==0,"restore legal boundary snapshot");
    return bytes;
}
void TestDestroy(std::uint32_t generation) {
    tye::ecs::World world(7,3,{});
    Boundary(world,generation,true);
    const TyeEcsEntityV1 old{7,3,1,1},current{7,3,1,generation};
    TyeEcsEntityRefV1 reference{};Check(world.GetRef(current,&reference)==0,"boundary reference");
    Check(world.QueueDestroy(current)==0 && world.Commit()==0,"destroy boundary entity");
    const auto retired=world.Capture();Slot slot{};
    std::memcpy(&slot,retired.data()+sizeof(Header)+sizeof(Slot),sizeof(slot));
    Check(!slot.Live && slot.Generation==UINT32_MAX,"dead generation must saturate");
    tye::ecs::World restored(7,3,{});
    Check(restored.Restore(retired.data(),retired.size())==0,"restore retired slot");
    for(auto* instance:{&world,&restored}) {
        TyeEcsEntityV1 next{},resolved{};
        Check(instance->QueueCreate({},&next)==0 && instance->Commit()==0,"create after retirement");
        Check(next.Slot!=1 && !instance->Alive(old) && !instance->Alive(current),"exhausted slot revived a handle");
        Check(instance->ResolveRef(reference,&resolved)==TYE_ECS_STALE_V1,"retired persistent reference resolved");
    }
}
void TestDiscard() {
    tye::ecs::World world(7,3,{});
    Boundary(world,UINT32_MAX-1,false);
    TyeEcsEntityV1 reserved{};
    Check(world.QueueCreate({},&reserved)==0 && reserved.Slot==1,"reuse last permitted candidate generation");
    Check(world.QueueDestroy(reserved)==0 && world.QueueDestroy(reserved)==0 &&
        world.Commit()==TYE_ECS_STALE_V1,"reject duplicated destruction atomically");
    TyeEcsEntityV1 next{};
    Check(world.QueueCreate({},&next)==0 && world.Commit()==0 && next.Slot!=1 &&
        !world.Alive(reserved),"discarded exhausted candidate revived");
}
void TestDeadSnapshot() {
    tye::ecs::World world(7,3,{});
    Boundary(world,UINT32_MAX,false);
    TyeEcsEntityV1 next{};
    Check(world.QueueCreate({},&next)==0 && world.Commit()==0 && next.Slot!=1,
        "snapshot rebuilt the free list with an exhausted slot");
}
}
int main() {
    try {TestDestroy(UINT32_MAX);TestDestroy(UINT32_MAX-1);TestDiscard();TestDeadSnapshot();
        std::cout<<"ecs_generation: saturated_destroy discard snapshot_retirement stale_references=ok\n";return 0;
    } catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
}
