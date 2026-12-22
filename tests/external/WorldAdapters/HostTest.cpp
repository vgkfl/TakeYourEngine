#include "../../fixtures/ExplicitResourceTestBudget.hpp"
#include "HostProbe.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <cstdio>
#include <stdexcept>
namespace {
template<class T>T Take(tye::Result<T> result){if(!result)throw std::runtime_error(std::string(result.GetError().Code())+": "+std::string(result.GetError().Message()));return std::move(result).Value();}
void Take(tye::Result<void> result){if(!result)throw std::runtime_error(std::string(result.GetError().Code())+": "+std::string(result.GetError().Message()));}
}
int main(int argc,char** argv){
    try {
        if(argc!=8)return 2;
        using namespace tye;
        EventLog events;ResourceManager resources(events,test::ExplicitResourceBudget());ModuleManager modules(events,test::ExplicitResourceBudget());
        WorldManager worlds(events);Executor executor;Scheduler scheduler(executor,events);
        modules.BindResourceManager(resources);Take(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()));
        if(!scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) || !scheduler.RegisterScopeProvider(worlds.ScopeProvider()))throw std::runtime_error("Host graph");
        RuntimeControl runtime(resources,modules,worlds,scheduler,events);
        struct Stop {RuntimeControl& R;~Stop(){static_cast<void>(R.Stop());}} stop{runtime};
        RuntimeAssemblyPlan plan;plan.Storage.ModuleShadowRoot=std::filesystem::path(argv[7])/"shadow";
        for(int i=1;i<=6;++i)plan.Modules.push_back({argv[i],false});
        RuntimeWorldPlan world;world.Key="main";world.Name="Adapter World";world.Validation=ValidationMode::Safe;world.StartActive=true;
        world.Install={"tye.ecs","tye.transform","tye.transform.ecs","tye.physics","tye.audio","test.world_adapters"};
        world.CommandPortDependencies={
            {"test.world_adapters","test.adapter.setup","tye.ecs","tye.ecs.command.structural_commit","test.world_adapters"},
            {"tye.ecs","tye.ecs.command.structural_commit","tye.transform.ecs","tye.transform.command.propagate","tye.transform.ecs"},
            {"tye.transform.ecs","tye.transform.command.propagate","test.world_adapters","tye.adapter.physics.step","test.world_adapters"},
            {"test.world_adapters","tye.adapter.physics.step","test.world_adapters","tye.adapter.audio.sync","test.world_adapters"},
            {"test.world_adapters","tye.adapter.audio.sync","test.world_adapters","test.adapter.inspect","test.world_adapters"}};
        plan.Worlds.push_back(world);auto startup=Take(runtime.Start(plan));
        Take(scheduler.SetEpochBoundaryHandler({&runtime,
            [](void* p)noexcept{static_cast<RuntimeControl*>(p)->CommitReadyAtEpochBoundary();},
            [](void* p)noexcept{static_cast<RuntimeControl*>(p)->CompleteAtEpochBoundary();},{},[](void*)noexcept{return true;}}));
        auto run=Take(scheduler.Run(30,{&runtime,[](void* p)noexcept{return static_cast<RuntimeControl*>(p)->PrepareForEpoch().ErrorCode==0;}}));
        if(run.CoreFatal)throw std::runtime_error("Adapter Host Run failed");
        auto definition=Take(modules.AcquireDefinition(startup.ModulesById.at("test.world_adapters")));
        auto control=definition.Descriptor().Controls.front();std::uint32_t runs=0;float height=0;
        if(!static_cast<const WorldAdapterProbe*>(control.Interface)->Read(worlds.GetLocalOpaque(startup.WorldsByKey.at("main"),WorldAdapterProbe::TyeControlType),&runs,&height) || runs<25 || !(height<10 && height>5))throw std::runtime_error("Adapter body/voice or Transform writeback failed");
        definition={};Take(runtime.Stop());
        std::printf("World adapter Host: runs=%u height=%f; ECS -> Physics -> Transform and Audio voice=ok\n",runs,height);return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"World adapter Host: %s\n",e.what());return 1;}
}
