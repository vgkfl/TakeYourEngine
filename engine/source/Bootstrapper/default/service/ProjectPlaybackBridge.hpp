#pragma once
#include "ProjectSession.hpp"
#include <Editor/include/Interface/tye/editor/EditorPlaybackHostApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentValidationApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tye::service {
// Original RuntimeControl owns every staged/active World and its eventual
// retirement. This bridge retains only a copied Editor request and its ticket.
class ProjectPlaybackBridge final {
    struct Pending {
        editor::PlaybackHostRequest Request;
        ModuleGenerationOwner EditorOwner;
        WorldHandle RuntimeWorld;
        std::vector<ModuleHandle> Modules;
        std::size_t Next=0;
        RuntimeChangeTicket Ticket;
        std::string Name;
        Error Failure;
        bool Failed=false,Activating=false,Ready=false,Cleanup=false,Abandoned=false,Destroying=false,Reported=false;
        std::chrono::steady_clock::time_point Deadline;
    };
    std::optional<Pending> _pending;
    bool _closing=false;
    static bool Terminal(RuntimeChangeState state){return state==RuntimeChangeState::Published || state==RuntimeChangeState::Failed || state==RuntimeChangeState::Cancelled;}
    static void Fail(Pending& pending,const Error& error){pending.Failed=true;pending.Failure=error;pending.Ready=false;pending.Cleanup=true;}
    static void PreparePlay(Pending& item, ProjectSession& project,
                            ModuleManager& modules, RuntimeControl& runtime) {
        const auto& definitions = project.Current().Assembly.Worlds;
        const auto definition = std::find_if(definitions.begin(), definitions.end(),
            [&](const auto& value) { return runtime.FindWorldByKey(value.Key) == item.Request.AuthorWorld; });
        if (definition == definitions.end()) {
            Fail(item, {"project.playback_author_stale", "The requested author World is no longer in the active project."});
            return;
        }
        item.Name = definition->Name;
        auto remaining = definition->Install;
        item.Modules.reserve(remaining.size());
        while (!remaining.empty()) {
            const auto ready = std::find_if(remaining.begin(), remaining.end(), [&](const auto& id) {
                const auto* descriptor = modules.GetDescriptor(modules.FindById(id));
                return descriptor && std::none_of(descriptor->Dependencies.begin(), descriptor->Dependencies.end(),
                    [&](const auto& dependency) { return std::find(remaining.begin(), remaining.end(), dependency.Id) != remaining.end(); });
            });
            if (ready == remaining.end()) {
                Fail(item, {"project.playback_dependencies_invalid", "The play World requires a complete acyclic module installation."});
                return;
            }
            item.Modules.push_back(modules.FindById(*ready));
            remaining.erase(ready);
        }
        auto staged = runtime.StageWorldInstance(definition->Key);
        if (!staged) Fail(item, staged.GetError());
        else item.RuntimeWorld = staged.Value();
    }
    bool Cleanup(Pending& pending,RuntimeControl& runtime,WorldManager& worlds){
        if(pending.Ticket.IsValid()){
            const auto status=runtime.Query(pending.Ticket);if(!Terminal(status.State)){if(!pending.Destroying)(void)runtime.Cancel(pending.Ticket);return false;}pending.Ticket={};pending.Destroying=false;
        }
        if(pending.RuntimeWorld.IsValid() && worlds.Get(pending.RuntimeWorld)){
            auto paused=worlds.RequestPause(pending.RuntimeWorld,"project.playback_stop","Retiring the original transient play World.",Severity::Info);if(!paused)return false;
            worlds.FinalizePauses();auto destroyed=runtime.DestroyWorld(pending.RuntimeWorld);if(!destroyed)return false;pending.Ticket=destroyed.Value();pending.Destroying=true;return false;
        }
        return true;
    }
public:
    void Close()noexcept{_closing=true;if(_pending){_pending->Abandoned=true;_pending->Ready=false;_pending->Cleanup=true;}}
    template<class CanStart>
    void Update(ProjectSession& project,ModuleManager& modules,RuntimeControl& runtime,
                WorldManager& worlds,EventLog& events, CanStart&& canStart) noexcept {
        try{
            // The first supported author projects opt in with their actual
            // project catalog; older/system-only projects retain their gate.
            auto catalog=modules.AcquireCapability<scene_content::ContentValidationApi>();
            auto provider=modules.AcquireCapability<editor::EditorPlaybackHostApi>();
            const auto* api=provider?provider.Value().Get():nullptr;
            const bool available=api && api->StructSize>=sizeof(*api) && !api->Reserved && api->Context && api->Enable && api->Take && api->Read && api->Publish;
            if(!_pending){
                if(_closing || !available || (catalog && !api->Enable(api->Context)))return;
                editor::PlaybackHostRequest request;if(!api->Take(api->Context,&request))return;
                Pending pending;pending.Request=request;pending.EditorOwner=provider.Value().Owner();
                pending.Deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);_pending=std::move(pending);
                auto& item=*_pending;
                if(request.StructSize<sizeof(request) || !request.Request || !request.AuthorWorld.IsValid() || request.Reserved || request.Cancelled>1 ||
                    static_cast<unsigned>(request.Action)>static_cast<unsigned>(editor::PlaybackHostAction::Stop))Fail(item,{"project.playback_request_invalid","The original playback request is invalid."});
                else if(request.Action==editor::PlaybackHostAction::Stop){
                    const auto* host=worlds.GetWorldSystemHost(request.RuntimeWorld);
                    if(request.RuntimeWorld.IsValid() && !worlds.Get(request.RuntimeWorld)){item.RuntimeWorld=request.RuntimeWorld;item.Cleanup=true;}
                    else if(!host || !host->InstanceContext().Transient || host->InstanceContext().World!=request.RuntimeWorld ||
                        host->InstanceContext().AuthorWorld!=request.AuthorWorld)
                        Fail(item,{"project.playback_runtime_stale","Stop requires the original transient World and its exact author World."});
                    else {item.RuntimeWorld=request.RuntimeWorld;item.Cleanup=true;}
                }
                else if(request.Cancelled){item.Cleanup=true;}
                else if(request.RuntimeWorld.IsValid())Fail(item,{"project.playback_request_invalid","Play cannot adopt an existing World."});
            }
            auto& item=*_pending;editor::PlaybackHostRequest observed;
            if(_closing || !available || provider.Value().Owner()!=item.EditorOwner || !api->Read(api->Context,&item.Request,&observed)){
                item.Abandoned=true;item.Ready=false;item.Cleanup=true;
            }else if(observed.Cancelled){item.Ready=false;item.Cleanup=true;}
            if(!catalog && !item.Cleanup)Fail(item,{"project.playback_catalog_stale","The original project author catalog is unavailable; the play World will retire."});
            if(!item.Cleanup && std::chrono::steady_clock::now()>=item.Deadline)Fail(item,{"project.playback_timeout","Preparing the original play World timed out; its cleanup remains owned."});
            if (!item.Cleanup && !item.RuntimeWorld.IsValid()) {
                if (!canStart(item.Request.AuthorWorld)) return;
                PreparePlay(item, project, modules, runtime);
            }
            if(!item.Cleanup && item.Ticket.IsValid()){
                const auto status=runtime.Query(item.Ticket);if(!Terminal(status.State))return;
                item.Ticket={};if(status.State!=RuntimeChangeState::Published)Fail(item,status.Failure?*status.Failure:Error{"project.playback_cancelled","The original play World preparation was cancelled."});
                else if(item.Activating)item.Ready=true;
            }
            if(!item.Cleanup && !item.Ready && !item.Ticket.IsValid()){
                if(item.Next<item.Modules.size()){
                    auto installed=runtime.Install(item.RuntimeWorld,item.Modules[item.Next]);if(!installed)Fail(item,installed.GetError());else {item.Ticket=installed.Value();++item.Next;}
                }else {auto activated=runtime.ActivateWorld(item.RuntimeWorld);if(!activated)Fail(item,activated.GetError());else {item.Ticket=activated.Value();item.Activating=true;}}
            }
            if(item.Failed && !item.Reported){
                events.EmitKernel([&]{return Event::Create(Severity::RecoverableError,DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(MakeTypeId("tye.bootstrap.project_playback")),item.Failure.Code(),item.Failure.Message(),{});});
                item.Reported=true;
            }
            if(item.Cleanup && !Cleanup(item,runtime,worlds))return;
            if(item.Abandoned){_pending.reset();return;}
            if(item.Ready || item.Cleanup){
                editor::PlaybackHostOutcome result;result.Expected=item.Request;result.RuntimeWorld=item.RuntimeWorld;
                result.Completed=!item.Failed && (item.Ready || item.Request.Action==editor::PlaybackHostAction::Stop);
                const auto name=std::string_view(item.Name);auto size=std::min(name.size(),sizeof(result.Name)-1);if(size<name.size())while(size && (static_cast<unsigned char>(name[size])&0xc0u)==0x80u)--size;
                if(size)std::memcpy(result.Name,name.data(),size);if(item.Failed)item.Failure.WriteToBuffers(result.Error.Code,result.Error.Message);
                if(api->Publish(api->Context,&result)){
                    if(const auto* path=std::getenv("TYE_TEST_PLAYBACK_WORLD_TRACE"))if(auto* trace=std::fopen(path,"a")){
                        std::fprintf(trace,"request=%llu action=%u author=%u:%u runtime=%u:%u completed=%u code=%s\n",static_cast<unsigned long long>(item.Request.Request),unsigned(item.Request.Action),
                            item.Request.AuthorWorld.Index,item.Request.AuthorWorld.Generation,item.RuntimeWorld.Index,item.RuntimeWorld.Generation,result.Completed,result.Error.Code);std::fclose(trace);}
                    _pending.reset();
                }
            }
        }catch(const std::exception& error){if(_pending)Fail(*_pending,{"project.playback_prepare_failed",error.what()});}
        catch(...){if(_pending)Fail(*_pending,{"project.playback_prepare_failed","Playback preparation failed; the original World remains unchanged."});}
    }
};
}
