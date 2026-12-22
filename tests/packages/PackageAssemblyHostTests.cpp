#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "Bootstrapper/default/service/ProjectSession.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <WAV/include/Data/tye/wav/PcmData.hpp>
#include <cstdio>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <fstream>

namespace {
template<class T>T Take(tye::Result<T> value){if(!value){std::fprintf(stderr,"Package step failed: %.*s: %.*s\n",int(value.GetError().Code().size()),value.GetError().Code().data(),int(value.GetError().Message().size()),value.GetError().Message().data());throw std::runtime_error(std::string(value.GetError().Code())+": "+std::string(value.GetError().Message()));}return std::move(value).Value();}
void Take(tye::Result<void> value){if(!value){std::fprintf(stderr,"Package step failed: %.*s: %.*s\n",int(value.GetError().Code().size()),value.GetError().Code().data(),int(value.GetError().Message().size()),value.GetError().Message().data());throw std::runtime_error(std::string(value.GetError().Code())+": "+std::string(value.GetError().Message()));}}
void Check(bool value,const char* text){if(!value){std::fprintf(stderr,"Package check failed: %s\n",text);throw std::runtime_error(text);}}
}
int main(int argc,char** argv){
    try {
        Check(argc==3 || argc==4,"Expected project root and manager manifest");
        using namespace tye;
        EventLog events;ResourceManager resources(events,test::ExplicitResourceBudget());
        ModuleManager modules(events,test::ExplicitResourceBudget());WorldManager worlds(events);
        Executor executor;Scheduler scheduler(executor,events);
        modules.BindResourceManager(resources);
        Take(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()));
        Check(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) && scheduler.RegisterScopeProvider(worlds.ScopeProvider()),"Connect package Host");
        service::ProjectSession session;
        auto opened=session.Open({.Manifest=argv[2],.ProjectRoot=argv[1],.PollInterval=std::chrono::milliseconds(1)},modules);
        const bool save=argc==4 && std::string_view(argv[3])=="--save";
        const bool disabled=argc==4 && std::string_view(argv[3])=="--disabled";
        if(argc==4 && !save && !disabled) {
            Check(!opened && opened.GetError().Code()==argv[3],"Expected discovery refusal");
            std::puts(std::string(opened.GetError().Message()).c_str());
            std::puts("Package Host: expected stale/conflicting assembly refused");return 0;
        }
        Take(std::move(opened));
        if(save) {
            auto draft=Take(session.BeginProfileEdit());
            project::abi::ProjectProfileEditOperation op{};op.Kind=project::abi::ProjectProfileEditOperationKind::PluginEnable;
            op.Value={"tye.package.wav",15};op.Enabled=0;
            draft=Take(session.ApplyProfileEdit(draft.Handle,op));
            Check(draft.RequiresDiscovery,"Saved package changes must require a new discovery result");
            Take(session.CommitProfileEdit(draft.Handle));
            Check(session.Current().Assembly.Resources->Importers.size()==4,"Saving author data must preserve the current runtime plan");
            Take(session.Close());return 0;
        }
        if(disabled) {
            Check(session.Current().Assembly.Resources->Importers.size()==3 && session.Current().Assembly.Resources->Representations.size()==8,"Rebuilt selection must remove disabled package registrations");
            Take(session.Close());return 0;
        }
        {
            auto lifecycle=Take(modules.AcquireCapability<package::abi::PackageLifecycleApi>());
            const auto root=std::string(argv[1]);abi::ModuleError error{};
            Check(!lifecycle->Uninstall(lifecycle->Context,{root.data(),root.size()},{"tye.package.wav",15},{"1.0.0",5},&error) &&
                std::string_view(error.Code)=="project.package_in_use","An active Session must block package removal");
        }
        {
            auto draft=Take(session.BeginProfileEdit());
            Check(draft.RequiresDiscovery,"Discovery drafts must explicitly require a build");
            project::abi::ProjectProfileEditOperation operation{};
            operation.Kind=project::abi::ProjectProfileEditOperationKind::WorldValidation;
            operation.WorldKey={"main",4};operation.Value={"safe",4};
            draft=Take(session.ApplyProfileEdit(draft.Handle,operation));
            operation.Kind=project::abi::ProjectProfileEditOperationKind::PluginEnable;
            operation.WorldKey={};operation.Value={"tye.package.wav",15};operation.Enabled=0;
            draft=Take(session.ApplyProfileEdit(draft.Handle,operation));
            Check(draft.RequiresDiscovery,"Package changes must remain authoring-only");
            session.CancelProfileEdit(draft.Handle);
        }
        const auto declaration=std::filesystem::path(argv[1])/"Source/Assets/Packages/Fbx/Source/Registration.hpp";
        const auto modified=std::filesystem::last_write_time(declaration);
        std::ifstream originalFile(declaration,std::ios::binary);
        const std::string original((std::istreambuf_iterator<char>(originalFile)),{});
        auto changed=original;changed.back()=changed.back()=='\n'?' ':'\n';
        {std::ofstream file(declaration,std::ios::binary|std::ios::trunc);file<<changed;}
        std::filesystem::last_write_time(declaration,modified);std::this_thread::sleep_for(std::chrono::milliseconds(2));
        auto refused=session.Refresh();
        {std::ofstream file(declaration,std::ios::binary|std::ios::trunc);file<<original;}
        std::filesystem::last_write_time(declaration,modified);
        Check(!refused && refused.GetError().Code()=="project.discovery_invalid" && session.IsOpen(),"Refresh must reject same-size/restored-mtime authoring changes and retain its active plan");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        Take(session.Refresh());
        const auto& plan=session.Current().Assembly;
        Check(plan.Resources && plan.Resources->DataCatalogs.size()==4 && plan.Resources->Importers.size()==4 &&
            plan.Resources->Representations.size()==9 && plan.Modules.size()==6,"Discover all package registrations and deduplicate dependencies");
        RuntimeControl runtime(resources,modules,worlds,scheduler,events);
        struct Stop {RuntimeControl& Runtime;~Stop(){static_cast<void>(Runtime.Stop());}} stop{runtime};
        auto startup=Take(runtime.Start(plan));
        Check(startup.ModulesById.contains("tye.fbx.views") && startup.ModulesById.contains("tye.image.view") && startup.ModulesById.contains("tye.wav.view") &&
            startup.ModulesById.contains("tye.ecs.script") && startup.ModulesById.contains("tye.scene_document"),"Load packaged providers");
        const std::string address="tone.wav#PCM";
        TyeAbiResourceLoadRequestV1 request{};request.StructSize=sizeof(request);
        request.Policy=TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;request.StableType=MakeTypeId("tye.audio.pcm");
        request.Address={address.data(),address.size()};
        auto loaded=resources.DeclareScopedLoad(request);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!loaded && loaded.GetError().Code()=="resource.configuration_busy" && std::chrono::steady_clock::now()<deadline) {
            resources.RetireCommittedResourceUpdates();std::this_thread::yield();
            loaded=resources.DeclareScopedLoad(request);
        }
        auto source=Take(std::move(loaded));Take(resources.PrepareScopedLoad(source));
        const auto pcm=Take(resources.ResolveScopedLoad(source));
        auto shared=Take(resources.DeclareScopedLoad(request));Take(resources.PrepareScopedLoad(shared));
        const auto repeated=Take(resources.ResolveScopedLoad(shared));
        Check(pcm.PayloadRevision && pcm.Resource.Index==repeated.Resource.Index &&
            pcm.Resource.Generation==repeated.Resource.Generation,"Discovered importer must instantiate and reuse one managed PCM payload");
        Take(resources.ReleaseScopedLoad(shared));Take(resources.ReleaseScopedLoad(source));shared.reset();source.reset();
        Take(runtime.Stop());
        {
            auto installer=Take(modules.AcquireCapability<package::abi::PackageManagerApi>());
            auto lifecycle=Take(modules.AcquireCapability<package::abi::PackageLifecycleApi>());
            const auto root=std::string(argv[1]);
            const auto source=std::filesystem::path(argv[1])/".tye/Cache/lifecycle-source";
            std::filesystem::create_directories(source/"Source");
            const auto write=[&](const char* version){
                std::ofstream file(source/"plugin.json");
                file<<"{\"schemaVersion\":2,\"id\":\"test.lifecycle\",\"version\":\""<<version<<"\",\"requiredModules\":[],\"sourceRoot\":\"Source\",\"projectConfiguration\":{}}";
            };
            const auto sourceText=source.string();abi::ModuleError error{};
            write("1.0.0");
            Check(installer->InstallLocal(installer->Context,{root.data(),root.size()},{sourceText.data(),sourceText.size()},&error),"Install inactive lifecycle package");
            write("2.0.0");
            ::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE","plugin_catalog_replace",1);
            const auto failed=lifecycle->UpdateLocal(lifecycle->Context,{root.data(),root.size()},{sourceText.data(),sourceText.size()},{"1.0.0",5},&error);
            ::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE");
            Check(!failed,"Package update publication failure must preserve the old catalog");
            Check(lifecycle->UpdateLocal(lifecycle->Context,{root.data(),root.size()},{sourceText.data(),sourceText.size()},{"1.0.0",5},&error),"Retry package update after publication failure");
            Check(!lifecycle->Uninstall(lifecycle->Context,{root.data(),root.size()},{"test.lifecycle",14},{"1.0.0",5},&error) && std::string_view(error.Code)=="project.package_version_stale","Stale package versions must not remove their replacement");
            {
                std::ofstream file(source/"plugin.json");file<<"{\"schemaVersion\":2,\"id\":\"test.dependent\",\"version\":\"1.0.0\",\"requiredModules\":[],\"requiredPackages\":[{\"id\":\"test.lifecycle\",\"version\":\"2.0.0\"}],\"sourceRoot\":\"Source\",\"projectConfiguration\":{}}";
            }
            Check(installer->InstallLocal(installer->Context,{root.data(),root.size()},{sourceText.data(),sourceText.size()},&error),"Install a package dependant");
            Check(!lifecycle->Uninstall(lifecycle->Context,{root.data(),root.size()},{"test.lifecycle",14},{"2.0.0",5},&error) && std::string_view(error.Code)=="project.package_dependency_in_use","Installed dependants must block dependency removal");
            Check(lifecycle->Uninstall(lifecycle->Context,{root.data(),root.size()},{"test.dependent",14},{"1.0.0",5},&error),"Remove unused dependant");
            const auto selected=std::filesystem::path(argv[1])/".tye/Profiles/package-safety.json";
            {std::ofstream file(selected);file<<"{\"worlds\":[],\"enabledPlugins\":[{\"id\":\"test.lifecycle\",\"worlds\":[]}]}";}
            Check(!lifecycle->Uninstall(lifecycle->Context,{root.data(),root.size()},{"test.lifecycle",14},{"2.0.0",5},&error) && std::string_view(error.Code)=="project.package_enabled","Other selected profiles must block package removal");
            std::filesystem::remove(selected);
            Check(lifecycle->Uninstall(lifecycle->Context,{root.data(),root.size()},{"test.lifecycle",14},{"2.0.0",5},&error),"Uninstall inactive package");
            Check(std::filesystem::is_directory(std::filesystem::path(argv[1])/".tye/Backups/Packages"),"Old package directories remain recoverable");
        }
        Take(session.Close());
        std::puts("Package Host: discovered providers, original World/ResourceManager registration, WAV instantiation and retirement=ok");return 0;
    }catch(const std::exception& error){std::fprintf(stderr,"Package Host failed: %s\n",error.what());return 1;}
}
