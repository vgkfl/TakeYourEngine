#include <Ecs/control/EcsWorld.hpp>
#include <Ecs/base/EcsComponentCatalog.hpp>
#include <array>
#include <cstdlib>
#include <new>
#include <stdexcept>

namespace { bool RejectAllocation = false; }
void* operator new(std::size_t size) {
    if (RejectAllocation) throw std::bad_alloc();
    if (void* value = std::malloc(size ? size : 1)) return value;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* value) noexcept { ::operator delete(value); }

namespace {
using namespace tye::ecs;
struct Value { float Number = 0; };
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
bool Same(TyeEcsEntityV1 a, TyeEcsEntityV1 b) {
    return a.WorldIndex == b.WorldIndex && a.WorldGeneration == b.WorldGeneration && a.Slot == b.Slot && a.Generation == b.Generation;
}
float Read(World& world, TyeEcsEntityV1 entity) {
    float result = -1;
    struct Context { TyeEcsEntityV1 Entity; float* Output; } context{entity,&result};
    Check(world.VisitReadPage(42,true,[](void* p,const TyeEcsEntityV1* ids,const void* rows,std::uint32_t count,std::uint32_t stride) {
        auto& c = *static_cast<Context*>(p);
        for (unsigned i=0;i<count;++i) if (Same(ids[i],c.Entity)) *c.Output = reinterpret_cast<const Value*>(static_cast<const std::byte*>(rows)+i*stride)->Number;
        return std::uint32_t{1};
    },&context) == TYE_ECS_OK_V1,"read failed");
    return result;
}
void Test() {
    const std::array catalog{MakeComponentType<Value>(42,99)}; // Unsupported native snapshot is still valid live data.
    World world(1,1,catalog), other(2,1,catalog);
    TyeEcsEntityV1 original{};
    Check(world.QueueCreate({},&original) == TYE_ECS_OK_V1,"seed create failed");
    Value first{7};
    Check(world.QueueSetComponent(42,original,&first,sizeof(first)) == TYE_ECS_OK_V1 && world.Commit() == TYE_ECS_OK_V1,"seed commit failed");
    const auto& api = AuthoringApi();
    TyeEcsAuthoringTokenV1 token{};
    Check(api.Begin(&world,&token) == TYE_ECS_OK_V1,"author begin rejected live unsupported-snapshot component");
    Value replacement{99};
    Check(api.Set(&world,token,42,original,&replacement,sizeof(replacement)) == TYE_ECS_OK_V1,"candidate value failed");
    TyeEcsEntityV1 abandoned{};
    Check(api.Create(&world,token,&abandoned) == TYE_ECS_OK_V1 && !world.Alive(abandoned),"prepared birth became live");
    Check(Read(world,original) == 7 && world.Count() == 1,"preparation changed live state");
    Check(world.QueueDestroy(original) == TYE_ECS_INVALID_V1,"ordinary writer bypassed prepared owner");
    Check(api.Abort(&other,token) == TYE_ECS_INVALID_V1,"foreign World accepted candidate token");
    Check(api.Abort(&world,token) == TYE_ECS_OK_V1 && Read(world,original) == 7,"abort changed original component");
    Check(api.Begin(&world,&token) == TYE_ECS_OK_V1,"second begin failed");
    TyeEcsEntityV1 adopted{}; TyeEcsEntityRefV1 ref{};
    Check(api.Create(&world,token,&adopted) == TYE_ECS_OK_V1 && !Same(adopted,abandoned),"aborted handle identity revived");
    Check(api.Reference(&world,token,adopted,&ref) == TYE_ECS_OK_V1 && ref.High && ref.Low,"prepared identity unavailable for reference fixups");
    Check(api.Set(&world,token,42,adopted,&replacement,sizeof(replacement)) == TYE_ECS_OK_V1,"new candidate component failed");
    Check(api.Seal(&world,token) == TYE_ECS_OK_V1 && api.Ready(&world,token) == TYE_ECS_OK_V1,"seal failed");
    Check(api.Create(&world,token,&abandoned) == TYE_ECS_INVALID_V1,"sealed candidate remained mutable");
    RejectAllocation = true;
    const auto result = api.Adopt(&world,token);
    RejectAllocation = false;
    Check(result == TYE_ECS_OK_V1 && world.Count() == 2 && Read(world,original) == 7 && Read(world,adopted) == 99,"adoption allocated or changed unrelated entities");
    Check(api.Adopt(&world,token) == TYE_ECS_INVALID_V1,"candidate was adopted twice");
    TyeEcsEntityV1 resolved{};
    Check(world.ResolveRef(ref,&resolved) == TYE_ECS_OK_V1 && Same(resolved,adopted),"adopted reference changed");
    Check(api.Begin(&world,&token) == TYE_ECS_OK_V1,"unload begin failed");
    Check(api.Destroy(&world,token,adopted) == TYE_ECS_OK_V1 && api.Seal(&world,token) == TYE_ECS_OK_V1 && api.Adopt(&world,token) == TYE_ECS_OK_V1,"scoped removal failed");
    Check(world.Count() == 1 && world.Alive(original) && !world.Alive(adopted) && Read(world,original) == 7,"scoped removal touched another owner");
    Check(api.Begin(&world,&token) == TYE_ECS_OK_V1,"cycle begin failed");
    TyeEcsEntityV1 a{},b{};
    Check(api.Create(&world,token,&a) == TYE_ECS_OK_V1 && api.Create(&world,token,&b) == TYE_ECS_OK_V1,"cycle births failed");
    Check(api.Reparent(&world,token,a,b) == TYE_ECS_OK_V1 && api.Reparent(&world,token,b,a) == TYE_ECS_OK_V1,"cycle queue failed");
    Check(api.Seal(&world,token) == TYE_ECS_CYCLE_V1 && api.Ready(&world,token) == TYE_ECS_INVALID_V1,"cycle was sealed");
    Check(api.Abort(&world,token) == TYE_ECS_OK_V1 && world.Count() == 1 && Read(world,original) == 7,"rejected batch changed active contents");
}
}
int main() { Test(); }
