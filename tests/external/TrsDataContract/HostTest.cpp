#include "../../fixtures/ExplicitResourceTestBudget.hpp"
#include "ConsumerApi.hpp"
#include "Probe.hpp"
#include <ModuleSdk/include/Support/tye/module/DataLayoutCatalog.hpp>
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace {
using namespace tye;
void Check(bool value,std::string_view message){if(!value)throw std::runtime_error(std::string(message));}
struct Runtime {
    EventLog Events;
    ResourceManager Resources{Events,test::ExplicitResourceBudget()};
    ModuleManager Modules{Events,test::ExplicitResourceBudget()};
    WorldManager Worlds{Events};Executor Work;
    Scheduler Scheduling{Work,Events};
    RuntimeChangeCoordinator Changes{Modules,Worlds,Scheduling};
    int Boundary=0;
    Runtime(){
        Modules.BindResourceManager(Resources);
        Check(bool(Worlds.GetStaticSystemHost().ProvideContext(Modules.Capabilities())),"Provide capability context");
        Check(Scheduling.RegisterRootSystemHost(Worlds.GetStaticSystemHost()) &&
            Scheduling.RegisterScopeProvider(Worlds.ScopeProvider()),"Connect runtime graph");
        Check(bool(Scheduling.SetEpochBoundaryHandler({&Boundary,[](void*) noexcept{},[](void*) noexcept{}, {},[](void*) noexcept{return true;}})),"Configure boundary");
    }
    void Epoch(){
        auto run=Scheduling.Run(1,{&Changes,[](void* p) noexcept {
            static_cast<RuntimeChangeCoordinator*>(p)->PrepareControlThread();return true;}});
        Check(run && !run.Value().CoreFatal,"Run TRS Host epoch");
        static_cast<void>(Changes.CompletePublicationsAtEpochBoundary());Changes.PrepareControlThread();
    }
    RuntimeChangeStatus Drive(RuntimeChangeTicket ticket){
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(std::chrono::steady_clock::now()<end){
            Changes.PrepareControlThread();const auto status=Changes.Query(ticket);
            if(status.State==RuntimeChangeState::Published || status.State==RuntimeChangeState::Failed)return status;
            if(status.State==RuntimeChangeState::Queued)Epoch();
            std::this_thread::yield();
        }
        return Changes.Query(ticket);
    }
    void Published(Result<RuntimeChangeTicket> ticket,std::string_view operation="runtime change"){
        if(!ticket)throw std::runtime_error(std::string(operation)+": "+std::string(ticket.GetError().Code())+": "+std::string(ticket.GetError().Message()));
        auto status=Drive(ticket.Value());
        if(status.State!=RuntimeChangeState::Published) {
            const auto failure=status.Failure?std::string(status.Failure->Code())+": "+std::string(status.Failure->Message()):"no failure detail";
            throw std::runtime_error(std::string(operation)+": "+failure);
        }
    }
    void Destroy(WorldHandle world){
        Check(bool(Worlds.RequestPause(world,"test.trs.pause","Pause before destroying the TRS fixture.")),"Request TRS World pause");
        Epoch();Worlds.FinalizePauses();
        Published(Changes.DestroyWorld(world),"destroy paused TRS World");
    }
};
ModuleHandle Load(Runtime& runtime,const std::filesystem::path& manifest,const std::filesystem::path& shadow){
    auto result=runtime.Modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory=shadow,
        .InterfaceId=abi::RuntimeModuleInterfaceId,.InterfaceVersion=abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize=sizeof(abi::RuntimeModuleDescriptor),.WatchSource=false,.ManifestPath=manifest});
    if(!result)throw std::runtime_error(manifest.string()+": "+std::string(result.GetError().Code())+": "+std::string(result.GetError().Message()));
    return result.Value();
}
TrsConsumerStats Stats(Runtime& runtime,WorldHandle world,ModuleHandle consumer,bool stopEscapeProbe=false){
    auto definition=runtime.Modules.AcquireDefinition(consumer);
    Check(bool(definition),"Acquire consumer definition");
    const auto& controls=definition.Value().Descriptor().Controls;
    auto found=std::find_if(controls.begin(),controls.end(),[](const auto& c){return c.Type==TrsConsumerApi::TyeControlType;});
    Check(found!=controls.end(),"Consumer interface");
    TrsConsumerStats result{};
    Check(static_cast<const TrsConsumerApi*>(found->Interface)->Read(
        runtime.Worlds.GetLocalOpaque(world,TrsConsumerApi::TyeControlType),&result)!=0,"Read consumer stats");
    if(stopEscapeProbe)static_cast<const TrsConsumerApi*>(found->Interface)->StopEscapeProbe(
        runtime.Worlds.GetLocalOpaque(world,TrsConsumerApi::TyeControlType));
    return result;
}
void CopyProvider(const std::filesystem::path& source,const std::filesystem::path& target){
    std::filesystem::copy_file(source,target,std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(source.string()+".manifest.json",target.string()+".manifest.json",std::filesystem::copy_options::overwrite_existing);
}

std::vector<WorldCommandPortDependency> Order(ModuleHandle ecs,ModuleHandle provider,ModuleHandle consumer){
    return {{.FirstModule=ecs,.FirstPort=ecs::StructuralCommitCommandPort,
             .SecondModule=provider,.SecondPort=transform::PropagateCommandPort,.ActivationModule=provider},
            {.FirstModule=consumer,.FirstPort=TrsConsumerCommandPort,
             .SecondModule=ecs,.SecondPort=ecs::StructuralCommitCommandPort,.ActivationModule=consumer}};
}

void CheckSemanticRejection(const std::filesystem::path& ecsManifest,const std::filesystem::path& badProvider,
    const std::filesystem::path& consumerManifest,const std::filesystem::path& adapterManifest,const std::filesystem::path& temp){
    Runtime runtime;
    auto ecs=Load(runtime,ecsManifest,temp/"bad-ecs");
    auto provider=Load(runtime,badProvider.string()+".manifest.json",temp/"bad-provider");
    auto consumer=Load(runtime,consumerManifest,temp/"bad-consumer");
    auto adapter=Load(runtime,adapterManifest,temp/"bad-adapter");
    auto world=runtime.Worlds.CreateWorld("Reject incompatible TRS",ValidationMode::Safe,WorldModuleMode::Manual,Order(ecs,adapter,consumer));
    Check(bool(world) && bool(runtime.Scheduling.Prepare()),"Prepare semantic rejection World");
    runtime.Published(runtime.Changes.Install(world.Value(),ecs));
    runtime.Published(runtime.Changes.Install(world.Value(),provider));
    runtime.Published(runtime.Changes.Install(world.Value(),adapter));
    auto layout=runtime.Modules.AcquireCapability<DataLayoutCatalogApi>();Check(bool(layout),"Inspect incompatible layout provider");
    auto* probe=static_cast<TrsLayoutProbe*>(layout.Value().Get()->Context);
    auto attempted=runtime.Changes.Install(world.Value(),consumer);
    if(attempted)Check(runtime.Drive(attempted.Value()).State==RuntimeChangeState::Failed,"Incompatible TRS consumer must reject");
    Check(probe->Descriptions.load()>0 && !runtime.Worlds.HasModuleBinding(world.Value(),consumer),
        "Mismatch must be checked at owned candidate Bind, before publishing the consumer");
    layout.Value()={};
    runtime.Destroy(world.Value());
    for(auto module:{consumer,adapter,provider,ecs})runtime.Published(runtime.Changes.RequestUnload(module));
    runtime.Changes.DrainRetiredChanges();runtime.Scheduling.DrainRetiredPublications();
}
}
int main(int argc,char** argv){
    try {
        Check(argc==7,"Expected ECS manifest, provider v1/v2/bad, consumer and adapter manifests");
        std::string pattern=(std::filesystem::temp_directory_path()/"tye-trs-host-XXXXXX").string();
        Check(::mkdtemp(pattern.data())!=nullptr,"Create TRS fixture directory");
        struct Cleanup{std::filesystem::path Path;~Cleanup(){std::error_code error;std::filesystem::remove_all(Path,error);}} cleanup{pattern};
        const std::filesystem::path temp(pattern),source=temp/std::filesystem::path(argv[2]).filename();
        CopyProvider(argv[2],source);
        Runtime runtime;
        auto ecs=Load(runtime,argv[1],temp/"ecs");
        auto provider=Load(runtime,source.string()+".manifest.json",temp/"provider");
        auto consumer=Load(runtime,argv[5],temp/"consumer");
        auto adapter=Load(runtime,argv[6],temp/"adapter");
        auto world=runtime.Worlds.CreateWorld("TRS binding",ValidationMode::Safe,WorldModuleMode::Manual,Order(ecs,adapter,consumer));
        Check(bool(world),"Create TRS World");Check(bool(runtime.Scheduling.Prepare()),"Prepare root graph");
        runtime.Published(runtime.Changes.Install(world.Value(),ecs),"install ECS");
        runtime.Published(runtime.Changes.Install(world.Value(),provider),"install Transform");
        runtime.Published(runtime.Changes.Install(world.Value(),adapter),"install Transform ECS adapter");
        runtime.Published(runtime.Changes.Install(world.Value(),consumer),"install consumer");
        auto old=runtime.Modules.AcquireCapability<DataLayoutCatalogApi>();
        Check(old && old.Value().Owner()==runtime.Worlds.ModuleBindingOwner(world.Value(),provider),"Exact metadata provider");
        const auto oldOwner=old.Value().Owner();
        auto* oldProbe=static_cast<TrsLayoutProbe*>(old.Value().Get()->Context);
        auto before=Stats(runtime,world.Value(),consumer);
        auto descriptions=oldProbe->Descriptions.load();
        for(unsigned i=0;i<100;++i)runtime.Epoch();
        auto after=Stats(runtime,world.Value(),consumer);
        Check(after.Runs>=before.Runs+100 && after.Binds==before.Binds && !after.Failures && after.StaleRejected>0,
            "Cross-frame access must reuse the binding and reject escaped leases");
        Check(oldProbe->Descriptions.load()==descriptions,"Run must not describe/interpret the TRS schema again");
        Stats(runtime,world.Value(),consumer,true);
        const auto generation=runtime.Modules.GetCodeGeneration(provider);
        CopyProvider(argv[4],source);
        auto bad=runtime.Changes.RequestReload(world.Value(),provider);
        // The World rejects a candidate sharing the resident Command before Bind.
        Check(!bad && bad.GetError().Code()=="world.candidate_bind_instance_shared" &&
            runtime.Modules.GetCodeGeneration(provider)==generation &&
            Stats(runtime,world.Value(),consumer).Binds==after.Binds,
            "A resident persistent Command must not silently rebind to another Control generation");
        runtime.Epoch();Check(!Stats(runtime,world.Value(),consumer).Failures,"Failed layout update must preserve access");
        // Metadata inspection also pins the old DSO. Release it before asking
        // the original owner to physically retire this generation.
        old.Value()={};
        runtime.Published(runtime.Changes.Uninstall(world.Value(),consumer),"retire consumer command");
        runtime.Published(runtime.Changes.Uninstall(world.Value(),adapter),"retire propagation adapter command");
        runtime.Changes.DrainRetiredChanges();
        runtime.Scheduling.DrainRetiredPublications();
        runtime.Changes.DrainRetiredChanges();
        runtime.Published(runtime.Changes.Uninstall(world.Value(),provider),"retire old provider commands");
        const auto retirementDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(runtime.Worlds.HasActiveControlCredentials(oldOwner) && std::chrono::steady_clock::now()<retirementDeadline) {
            runtime.Scheduling.DrainRetiredPublications();runtime.Changes.DrainRetiredChanges();runtime.Changes.PrepareControlThread();
        }
        Check(!runtime.Worlds.HasActiveControlCredentials(oldOwner),"Retired provider and consumer commands must release their credentials");
        CopyProvider(argv[3],source);
        runtime.Published(runtime.Changes.RequestReload(provider),"compatible reload");
        runtime.Published(runtime.Changes.Install(world.Value(),provider),"construct the new provider generation");
        runtime.Published(runtime.Changes.Install(world.Value(),adapter),"bind a new propagation adapter command");
        runtime.Published(runtime.Changes.Install(world.Value(),consumer),"bind a new owned consumer command");
        auto current=runtime.Modules.AcquireCapability<DataLayoutCatalogApi>();
        Check(current && current.Value().Owner()!=oldOwner,"Reload must bind the new exact generation");
        auto* probe=static_cast<TrsLayoutProbe*>(current.Value().Get()->Context);
        const auto prepared=probe->Descriptions.load();Check(prepared>0,"New generation must be described at Bind");
        before=Stats(runtime,world.Value(),consumer);
        for(unsigned i=0;i<40;++i)runtime.Epoch();
        after=Stats(runtime,world.Value(),consumer);
        Check(after.Binds==before.Binds && after.Runs>=before.Runs+40 && !after.Failures &&
            probe->Descriptions.load()==prepared,"Rebound TRS access must remain prepared across frames");
        Stats(runtime,world.Value(),consumer,true);
        current.Value()={};
        runtime.Destroy(world.Value());
        runtime.Published(runtime.Changes.RequestUnload(consumer));
        runtime.Published(runtime.Changes.RequestUnload(adapter));
        runtime.Published(runtime.Changes.RequestUnload(provider));
        runtime.Published(runtime.Changes.RequestUnload(ecs));
        runtime.Changes.DrainRetiredChanges();
        runtime.Scheduling.DrainRetiredPublications();
        CheckSemanticRejection(argv[1],argv[4],argv[5],argv[6],temp);
        std::puts("TRS Host: persistent binding, callback leases, structural changes, semantic rejection, generation rebind and retirement=ok");
        return 0;
    }catch(const std::exception& error){std::fprintf(stderr,"TRS Host failed: %s\n",error.what());return 1;}
}
