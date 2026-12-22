#pragma once
#include "../../../../Assets/DefaultWorld/DefaultWorld.hpp"
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <stdexcept>
namespace workspace {
template<bool Views> class DefaultWorldControl {
    tye::WorldHandle World;
    std::shared_ptr<tye::WorldCommandSystemHost> Host;
    std::shared_ptr<SceneState> State;
public:
    static constexpr std::uint64_t ExecutionLocationRole = Views ? tye::window::ProcessMainLocationRole : 0;
    explicit DefaultWorldControl(const tye::abi::ObjectHostContext& c):World(c.World),Host(std::make_shared<tye::WorldCommandSystemHost>(Views?"DefaultWorld.Views":"DefaultWorld.Scene",tye::ModuleGenerationOwner{c.Owner,c.CodeGeneration})){
        if(!World.IsValid())throw std::invalid_argument("Default World requires World scope.");
        if constexpr(Views)RegisterDefaultViews(*Host);else {State=CreateSceneState(Host);InitializeContentAuthor(*State,c);RegisterDefaultWorld(*Host,State);}
    }
    tye::ISystemHost& GetSystemHost() noexcept{return *Host;}
    SceneState& Content()noexcept{return *State;}
    const SceneState& Content()const noexcept{return *State;}
    std::uint32_t BindControl(const tye::abi::ControlBindContext& c,tye::abi::ModuleError*) noexcept{return c.Scope==tye::abi::ObjectScope::World && c.World==World;}
    std::uint32_t PrepareQuiesce(const tye::abi::ObjectQuiesceContext& c,tye::abi::ModuleError*)noexcept{if constexpr(Views)return 1;else return BeginContentAuthorGate(*State,c);}
    std::uint32_t AbortQuiesce(tye::abi::QuiesceTransactionHandle token,tye::abi::ModuleError*)noexcept{if constexpr(Views)return 1;else return EndContentAuthorGate(*State,token);}
    std::uint32_t CommitQuiesce(tye::abi::QuiesceTransactionHandle token,tye::abi::ModuleError*)noexcept{if constexpr(Views)return 1;else return EndContentAuthorGate(*State,token);}
    std::uint32_t CaptureState(tye::abi::ObjectStateWriter& writer,tye::abi::ModuleError* error)const noexcept{if constexpr(Views)return 1;else return CaptureContentState(*State,writer,error);}
    std::uint32_t RestoreState(const tye::abi::ObjectStateReader& reader,tye::abi::ModuleError* error)noexcept{if constexpr(Views)return reader.Size==0;else return RestoreContentState(*State,reader,error);}
};
}
