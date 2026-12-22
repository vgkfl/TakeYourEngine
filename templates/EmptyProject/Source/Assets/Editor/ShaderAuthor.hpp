#pragma once
#include "MaterialAuthor.hpp"
#include "PassAuthor.hpp"
#include <SceneContent/include/Support/tye/scene_content/DataAssetAuthor.hpp>
#include <SceneContent/include/Support/tye/scene_content/ImportAssetAuthor.hpp>
#include "ProjectSettingsAuthor.hpp"

namespace workspace_renderer {
class ShaderAuthor final:public tye::scene_content::ContentEditorExtension {
    using Shader=tye::render::ShaderData;
    tye::project::AuthoringAccess Access;
    std::optional<tye::scene_content::ObservedFile> File;
    Shader Draft{},Baseline{};
    std::vector<Shader> Undo,Redo;
    std::string Path,Selected,Attempted,Status,NewPath,PendingSelection;
    bool Active=false,Dirty=false,Prepared=false,Stale=false;
    static constexpr std::uint64_t Save=0x72001,Reload=0x72002,UndoId=0x72003,RedoId=0x72004,Program=0x72005,OpenSelected=0x72006;
    static constexpr std::uint64_t SaveAs=0x72007,SaveAsPath=0x72008;
    static constexpr std::uint64_t Create=0x72009;
    static bool Same(const Shader& a,const Shader& b)noexcept{return a.Program==b.Program && a.InterfaceHash==b.InterfaceHash && a.PassTags==b.PassTags;}
    tye::Result<void> Open(std::string path){
        using namespace tye;Attempted=path;
        auto file=scene_content::ObservedFile::Read(Access,path);if(!file)return Result<void>::Failure(file.GetError());
        if(!file.Value().Exists)return Result<void>::Failure("shader.source_missing","The selected Shader source does not exist.");
        auto decoded=render::DecodeShaderSource(file.Value().Bytes);
        if(!decoded)return Result<void>::Failure(decoded.GetError());
        const auto candidate=decoded.Value();
        if(File){auto closed=File->Close();if(!closed)return closed;File.reset();}
        File.emplace(std::move(file).Value());Path=std::move(path);Draft=Baseline=candidate;Dirty=Prepared=Stale=false;Undo.clear();Redo.clear();Status="已打开 Shader 源资产";
        return Result<void>::Success();
    }
    void Report(tye::Result<void> result,std::string_view message){Status=result?std::string(message):std::string(result.GetError().Message());}
    void Publish(){
        using namespace tye;
        if(!File || Stale){Status="源文件已变化；请重新载入后再保存";return;}
        MaterialAuthor::Writer writer;render::ShaderCodec codec;ResourceModuleError error{};
        if(!codec.Serialize(&Draft,writer,&error)){Status=error.Message;return;}
        if(!Prepared){auto prepared=File->Prepare(writer.Bytes);if(!prepared){Status=std::string(prepared.GetError().Message());return;}Prepared=true;}
        auto saved=File->Commit();if(!saved){Status=std::string(saved.GetError().Message());return;}
        Prepared=saved.Value().DraftLive!=0;
        if(saved.Value().Status!=project::abi::AuthorFileWriteStatus::Committed){Stale=true;Status="Shader 保存冲突；原文件与草稿保留";return;}
        Baseline=Draft;Dirty=false;Undo.clear();Redo.clear();Report(Open(Path),"Shader 源已保存；资源系统将采用新版本");
    }
    void Replay(bool redo){auto& from=redo?Redo:Undo;auto& to=redo?Undo:Redo;if(from.empty())return;
        to.push_back(Draft);Draft=from.back();from.pop_back();Dirty=!Same(Draft,Baseline);Status=redo?"已重做 Shader 修改":"已撤销 Shader 修改";}
    static std::string_view Display(std::string_view value){auto size=std::min(value.size(),std::size_t{tye::editor::MaxTextBytes});
        if(size<value.size())while(size && (static_cast<unsigned char>(value[size])&0xc0u)==0x80u)--size;return value.substr(0,size);}
public:
    explicit ShaderAuthor(std::string newPath="Source/Assets/Shaders/New.shader"):NewPath(std::move(newPath)){}
    std::string_view RequestedSelection()const noexcept override{return PendingSelection;}
    void CompleteSelection()noexcept override{PendingSelection.clear();}
    tye::Result<void> Bind(tye::project::AuthoringAccess access)override{Access=std::move(access);return tye::Result<void>::Success();}
    bool Handles(std::string_view path)const noexcept override{return path.ends_with(".shader");}
    void Select(std::string_view path)override{Active=Handles(path);Selected=path;if(!Active || path==Path || path==Attempted)return;
        if(Dirty || Prepared){Status="当前 Shader 有未保存修改；保存或放弃后再切换";return;}Report(Open(std::string(path)),"已打开 Shader 源资产");}
    tye::editor::AuthorState State()const noexcept override{tye::editor::AuthorState state;state.Unsaved=Dirty;state.Pending=Prepared;return state;}
    bool OnEvent(const tye::editor::ButtonEvent& event)override{
        using namespace tye;using Action=editor::ButtonEvent::Action;
        if(!WritesAllowed && event.Kind==Action::Activate && (event.WidgetId==Save || event.WidgetId==SaveAs || event.WidgetId==Create)){Status="停止播放后再保存 Shader；草稿保留";return true;}
        if(event.WidgetId==SaveAsPath && event.Kind==Action::EditText){NewPath.assign(event.Text,event.TextSize);return true;}
        if(event.WidgetId==Create && event.Kind==Action::Activate){
            if(Dirty || Prepared){Status="先保存或放弃当前 Shader 草稿";return true;}
            MaterialAuthor::Writer writer;render::ShaderCodec codec;ResourceModuleError error{};Shader candidate;
            if(!codec.Serialize(&candidate,writer,&error)){Status=error.Message;return true;}
            auto saved=CreateRenderAssetPair(Access,NewPath,writer.Bytes);if(!saved){Status=std::string(saved.GetError().Message());return true;}
            auto opened=Open(NewPath);if(opened)PendingSelection=Path;Report(std::move(opened),"已创建新 Shader");return true;
        }
        if(!Active)return false;
        if(event.Kind==Action::Undo){if(!Prepared)Replay(false);return true;}
        if(event.Kind==Action::Redo){if(!Prepared)Replay(true);return true;}
        if(event.Kind==Action::Activate){
            if(event.WidgetId==Save)Publish();else if(event.WidgetId==UndoId && !Prepared)Replay(false);else if(event.WidgetId==RedoId && !Prepared)Replay(true);
            else if(event.WidgetId==SaveAs && File && !Prepared){
                MaterialAuthor::Writer writer;render::ShaderCodec codec;ResourceModuleError error{};
                if(!NewPath.ends_with(".shader")){Status="请选择新的 .shader 资产路径";return true;}
                if(!codec.Serialize(&Draft,writer,&error)){Status=error.Message;return true;}
                auto saved=CreateRenderAssetPair(Access,NewPath,writer.Bytes);if(!saved){Status=std::string(saved.GetError().Message());return true;}
                auto opened=Open(NewPath);if(opened)PendingSelection=Path;Report(std::move(opened),"已另存新 Shader");
            }
            else if(event.WidgetId==Reload || event.WidgetId==OpenSelected){
                if(File && Prepared){auto cancelled=File->CancelPreparation();if(!cancelled){Status=std::string(cancelled.GetError().Message());return true;}Prepared=false;}
                Report(Open(event.WidgetId==OpenSelected || Path.empty()?Selected:Path),"已重新载入 Shader 源");
            }
            return true;
        }
        if(event.Kind!=Action::EditText || !File || Prepared)return true;
        if(event.WidgetId==SaveAsPath){NewPath.assign(event.Text,event.TextSize);return true;}
        if(event.WidgetId!=Program)return true;
        const std::string_view text(event.Text,event.TextSize);Shader value=Draft;
        if(text=="Unlit" || text=="0")value.Program=render::BuiltinShader::Unlit;
        else if(text=="StandardPbr" || text=="1")value.Program=render::BuiltinShader::StandardPbr;
        else {Status="程序需要 Unlit 或 StandardPbr；原草稿保留";return true;}
        if(!Same(value,Draft)){Undo.reserve(std::min<std::size_t>(65,Undo.size()+1));Undo.push_back(Draft);if(Undo.size()>64)Undo.erase(Undo.begin());Redo.clear();Draft=value;Dirty=!Same(Draft,Baseline);Status="Shader 有未保存修改";}
        return true;
    }
    void Build(tye::editor::EditorWindowFrame& frame)override{
        using namespace tye;editor::EditorPanel ui(frame);ui.Heading(0x72000,"Shader",Dirty?"未保存":"源资产");if(!Path.empty())ui.Label(0x72010,Display(Path));
        ui.Button(Save,"保存 Shader",bool(File) && !Stale);ui.Button(Reload,Dirty?"放弃 Shader 草稿并重新载入":"重新载入 Shader",!Selected.empty());
        ui.Button(UndoId,"撤销 Shader 修改",!Undo.empty() && !Prepared);ui.Button(RedoId,"重做 Shader 修改",!Redo.empty() && !Prepared);
        ui.TextField(SaveAsPath,"新 Shader 路径",NewPath,{.Enabled=!Prepared});ui.Button(SaveAs,"另存新 Shader",bool(File) && !Prepared);
        if(Selected!=Path)ui.Button(OpenSelected,"放弃草稿并打开所选 Shader");
        ui.Section(0x72011,"程序");if(File){ui.TextField(Program,"Program",Draft.Program==render::BuiltinShader::Unlit?"Unlit":"StandardPbr",{.Enabled=!Prepared});
            ui.Property(0x72012,"参数接口","Standard Surface v1",{.Enabled=false});}
        if(!Status.empty())ui.Label(0x72013,Display(Status));
    }
    void BuildCreation(tye::editor::EditorWindowFrame& frame)override{
        tye::editor::EditorPanel ui(frame);ui.TextField(SaveAsPath,"新 Shader 路径",NewPath,{.Enabled=!Prepared});ui.Button(Create,"新建 Shader",!Dirty && !Prepared);
        if(!Status.empty())ui.Label(0x72013,Display(Status));
    }
};

// These drafts share the original Static author instance and its copied
// transport, while retaining independent values and unsaved responsibilities.
class RenderAssetAuthor final:public tye::scene_content::ContentEditorExtension {
    MaterialAuthor Material;
    ShaderAuthor Shader;
    tye::scene_content::DataAssetAuthor Data;
    tye::scene_content::ImportAssetAuthor Import;
    ProjectSettingsAuthor Settings;
    PassAuthor Pass;
    bool ShaderSelected=false,DataSelected=false,ImportSelected=false,Creation=false;
public:
    explicit RenderAssetAuthor(std::string newMaterial="Source/Assets/Materials/New.material",std::string newShader="Source/Assets/Shaders/New.shader"):Material(newMaterial),Shader(std::move(newShader)),Data((std::filesystem::path(newMaterial).parent_path().parent_path()/"Data/New.tyedata").generic_string()){}
    tye::Result<void> Bind(tye::project::AuthoringAccess access)override{Pass.Bind(access);auto material=Material.Bind(access);if(!material)return material;auto shader=Shader.Bind(access);if(!shader)return shader;auto data=Data.Bind(access);return data?Import.Bind(std::move(access)):data;}
    tye::Result<void> BindCommand(tye::CommandBindContext& context)override{Pass.Bind(context);return Settings.Bind(context);}
    void BindCatalog(std::span<const tye::scene_document::ContentTypeContract> catalog)override{Data.BindCatalog(catalog);}
    void SetWritePermission(bool allowed)noexcept override{WritesAllowed=allowed;Material.SetWritePermission(allowed);Shader.SetWritePermission(allowed);Data.SetWritePermission(allowed);Import.SetWritePermission(allowed);Settings.SetWritePermission(allowed);}
    void AssetIdentityRegistered(std::string_view path)override{Import.AssetIdentityRegistered(path);}
    void BindPublication(const tye::scene_content::ContentPublishApi& publisher,tye::ModuleGenerationOwner producer)override{Material.BindPublication(publisher,producer);}
    void Update()override{Material.Update();Pass.Update(WritesAllowed && !Material.State().Unsaved && !Shader.State().Unsaved && !Data.State().Unsaved);}
    bool Handles(std::string_view path)const noexcept override{return Pass.Handles(path) || Material.Handles(path) || Shader.Handles(path) || Data.Handles(path) || Import.Handles(path);}
    void Select(std::string_view path)override{Pass.Select(path);Creation=path.empty();ShaderSelected=Shader.Handles(path);DataSelected=Data.Handles(path);ImportSelected=Import.Handles(path);Material.Select(path);Shader.Select(path);Data.Select(path);Import.Select(path);}
    bool OnEvent(const tye::editor::ButtonEvent& event)override{
        if(Pass.Event(event,WritesAllowed))return true;
        if(Creation && event.WidgetId>=0x76000 && event.WidgetId<0x76100)return Settings.OnEvent(event);
        if(Creation && event.WidgetId>=0x75000 && event.WidgetId<0x75200){DataSelected=true;return Data.OnEvent(event);}
        if(Creation && (event.WidgetId==0x71013 || event.WidgetId==0x71015 || event.WidgetId==0x71016 || (event.WidgetId>=0x71300 && event.WidgetId<0x71300+tye::render::TextureSlotCount) || event.WidgetId==0x72008 || event.WidgetId==0x72009)){
            DataSelected=false;ShaderSelected=event.WidgetId==0x72008 || event.WidgetId==0x72009;return ShaderSelected?Shader.OnEvent(event):Material.OnEvent(event);
        }
        if(Creation)return false;
        return ImportSelected?Import.OnEvent(event):DataSelected?Data.OnEvent(event):ShaderSelected?Shader.OnEvent(event):Material.OnEvent(event);
    }
    void Build(tye::editor::EditorWindowFrame& frame)override{if(Pass.Active)Pass.Build(frame);else if(ImportSelected)Import.Build(frame);else if(DataSelected)Data.Build(frame);else if(ShaderSelected)Shader.Build(frame);else Material.Build(frame);}
    void BuildCreation(tye::editor::EditorWindowFrame& frame)override{Material.BuildCreation(frame);Shader.BuildCreation(frame);Data.BuildCreation(frame);Settings.Build(frame);}
    tye::editor::AuthorState State()const noexcept override{auto material=Material.State();const auto shader=Shader.State(),data=Data.State(),import=Import.State();material.Unsaved|=Pass.Dirty || shader.Unsaved || data.Unsaved || import.Unsaved || Settings.Unsaved();material.Pending|=shader.Pending || data.Pending || import.Pending;return material;}
    std::string_view RequestedSelection()const noexcept override{if(!Pass.Navigate.empty())return Pass.Navigate;return DataSelected?Data.RequestedSelection():ShaderSelected?Shader.RequestedSelection():Material.RequestedSelection();}
    void CompleteSelection()noexcept override{Pass.Navigate.clear();Material.CompleteSelection();Shader.CompleteSelection();Data.CompleteSelection();}
};
}
