#pragma once
#include "../DefaultWorld/ContentDefinitions.hpp"
#include <SceneContent/include/Support/tye/scene_content/ContentEditorCommand.hpp>
#include "ShaderAuthor.hpp"

namespace workspace {
class ContentEditorControl final {
    tye::WorldCommandSystemHost Host;
    std::shared_ptr<tye::scene_content::ContentEditorLifecycle> Lifecycle=std::make_shared<tye::scene_content::ContentEditorLifecycle>();
public:
    explicit ContentEditorControl(const tye::abi::ObjectHostContext& context):Host("Content.Editor",{context.Owner,context.CodeGeneration}){
        if(context.World.IsValid())throw std::invalid_argument("Content author tools require Static scope.");
        const auto& definitions=ContentDefinitions::Get();auto update=Host.BeginUpdate();
        auto publish=update.Bind<tye::scene_content::ContentEditorCommand>(tye::CommandSpec{.Name="Content.Editor.Publish"},definitions.Types,definitions.Ports,tye::ModuleGenerationOwner{context.Owner,context.CodeGeneration},&ContentDefinitions::NewDefaultContent,std::string("Source/Assets/Scenes/New.scene"),Lifecycle,&ContentDefinitions::ValidateEntityMetadata,std::make_shared<workspace_renderer::RenderAssetAuthor>());
        if(!publish || !update.Export(tye::scene_content::ContentEditorPort,publish.Value()) || !update.Commit())throw std::runtime_error("Content author command publication failed.");
    }
    tye::ISystemHost& GetSystemHost()noexcept{return Host;}
    std::uint32_t BindControl(const tye::abi::ControlBindContext& context,tye::abi::ModuleError*)noexcept{return context.Scope==tye::abi::ObjectScope::Static && !context.World.IsValid();}
    std::uint32_t PrepareQuiesce(const tye::abi::ObjectQuiesceContext& context,tye::abi::ModuleError* error)noexcept{return Lifecycle->Prepare(context,error);}
    std::uint32_t AbortQuiesce(tye::abi::QuiesceTransactionHandle,tye::abi::ModuleError*)noexcept{return 1;}
    std::uint32_t CommitQuiesce(tye::abi::QuiesceTransactionHandle,tye::abi::ModuleError*)noexcept{return 1;}
};
} // namespace workspace
