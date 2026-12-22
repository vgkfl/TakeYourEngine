#pragma once
#include <SceneContent/include/Support/tye/scene_content/ContentEditorCommand.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <charconv>

namespace tye::scene_content {
class ImportAssetAuthor final:public ContentEditorExtension {
    struct Draft final {
        bool Flip=false,Valid=true,Repair=false;
        double Factor=1;
        friend bool operator==(const Draft&,const Draft&)=default;
    };
    project::AuthoringAccess _access;
    std::optional<ObservedFile> _file;
    json::Json::Object _root;
    project::abi::ProjectAssetId _asset;
    Draft _draft,_baseline;
    std::vector<Draft> _undo,_redo;
    std::string _source,_selected,_attempted,_status,_extension;
    std::deque<std::string> _strings;
    bool _active=false,_prepared=false,_stale=false,_identity=false;
    static constexpr std::uint64_t Save=0x77001,Reload=0x77002,Reset=0x77003,Undo=0x77004,Redo=0x77005,Value=0x77006;
    bool Dirty()const noexcept{return _draft!=_baseline;}
    const char* Importer()const noexcept{return _extension==".png"?"tye.image":_extension==".fbx"?"tye.fbx":"tye.wav";}
    static std::string Extension(std::string_view path){auto value=std::filesystem::path(path).extension().string();for(auto& c:value)if(c>='A' && c<='Z')c+=char('a'-'A');return value;}
    static std::string Number(double value){char bytes[64];const auto written=std::to_chars(bytes,bytes+sizeof(bytes),value);return written.ec==std::errc{}?std::string(bytes,written.ptr):"0";}
    static std::string_view Clip(std::string_view text){auto size=std::min(text.size(),std::size_t{editor::MaxTextBytes});if(size<text.size())while(size && (static_cast<unsigned char>(text[size])&0xc0u)==0x80u)--size;return text.substr(0,size);}
    std::string_view Own(std::string text){_strings.push_back(std::move(text));return _strings.back();}
    void Changed(Draft value){if(value==_draft)return;_undo.push_back(_draft);if(_undo.size()>64)_undo.erase(_undo.begin());_redo.clear();_draft=value;_status="导入设置有未保存修改";}
    void Replay(bool redo){auto& from=redo?_redo:_undo;auto& to=redo?_undo:_redo;if(from.empty() || _prepared)return;to.push_back(_draft);_draft=from.back();from.pop_back();_status=redo?"已重做导入设置":"已撤销导入设置";}
    Result<void> Open(std::string source){
        auto file=ObservedFile::Read(_access,source+".tyemeta");if(!file)return Result<void>::Failure(file.GetError());
        json::Json::Object root;project::abi::ProjectAssetId asset;Draft value;bool identity=false;std::string status;
        const auto extension=Extension(source);const auto* provider=extension==".png"?"tye.image":extension==".fbx"?"tye.fbx":"tye.wav";
        if(file.Value().Exists){
            auto id=project::DecodeProjectAssetMetadata(file.Value().Bytes);if(!id)return Result<void>::Failure(id.GetError());asset=id.Value();identity=true;
            json::Json parsed(nullptr);std::string error;if(!json::Parser(file.Value().Bytes).Parse(parsed,error) || !parsed.AsObject())return Result<void>::Failure("project.import_metadata_invalid","Import metadata is not a complete project value.");root=*parsed.AsObject();
            TyeResourceImportRequestV1 request{};request.StructSize=sizeof(request);request.InterfaceVersion=TYE_RESOURCE_IMPORTER_VERSION;request.SourceMetadata={file.Value().Bytes.data(),file.Value().Bytes.size()};request.SourceMetadataPresent=1;
            auto settings=resource_author::ImportSettings(request,provider,extension==".png"?std::initializer_list<std::string_view>{"flipY"}:extension==".fbx"?std::initializer_list<std::string_view>{"scale"}:std::initializer_list<std::string_view>{"gain"});
            if(!settings){value.Valid=false;status=std::string(settings.GetError().Message());}
            else if(extension==".png"){auto flip=resource_author::ImportBoolean(settings.Value(),"flipY",false);if(flip)value.Flip=flip.Value();else{value.Valid=false;status=std::string(flip.GetError().Message());}}
            else{auto factor=resource_author::ImportNumber(settings.Value(),extension==".fbx"?"scale":"gain",1,extension==".fbx"?.001:0,extension==".fbx"?1000:4);if(factor)value.Factor=factor.Value();else{value.Valid=false;status=std::string(factor.GetError().Message());}}
        }else{value.Valid=false;status="先登记资产身份，再编辑导入设置";}
        if(_file){auto closed=_file->Close();if(!closed)return closed;}
        _file.emplace(std::move(file).Value());_source=std::move(source);_extension=extension;_asset=asset;_identity=identity;_root=std::move(root);_draft=_baseline=value;
        _undo.clear();_redo.clear();_prepared=_stale=false;_status=status.empty()?"已打开导入设置":std::move(status);return Result<void>::Success();
    }
    void Publish(){
        if(!WritesAllowed){_status="停止播放后再保存导入设置；草稿保留";return;}
        if(!_file || !_identity || !_draft.Valid || _source!=_selected || _stale){_status="重新载入当前资产后再保存导入设置";return;}
        if(!Dirty()){_status="导入设置没有未保存修改";return;}
        project::abi::ProjectAssetLocation location;abi::ModuleError error{};
        if(!_access.Assets.Resolve(_access.Assets.Context,_access.Session,&_asset,1,&location,1,&error) || location.Asset!=_asset || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)) || std::string_view(location.ProjectPath)!=_source){_status="资产身份或路径已变化；草稿保留";return;}
        json::Json::Object values;
        if(_extension==".png")values.emplace("flipY",json::Json(_draft.Flip));else values.emplace(_extension==".fbx"?"scale":"gain",json::Json(json::Json::Number{_draft.Factor,Number(_draft.Factor)}));
        auto root=_root;root.insert_or_assign("importSettings",json::Json(json::Json::Object{{"schemaVersion",json::Json(json::Json::Number{1,"1"})},{"importer",json::Json(std::string(Importer()))},{"values",json::Json(std::move(values))}}));
        std::string text;json::AppendJson(text,json::Json(std::move(root)));text+='\n';
        if(!_prepared){auto prepared=_file->Prepare(text);if(!prepared){_status=std::string(prepared.GetError().Message());return;}_prepared=true;}
        auto result=_file->Commit();if(!result){_status=std::string(result.GetError().Message());return;}_prepared=result.Value().DraftLive!=0;
        if(result.Value().Status!=project::abi::AuthorFileWriteStatus::Committed){_stale=true;_status="导入设置保存冲突；文件与草稿保留";return;}
        _baseline=_draft;auto opened=Open(_source);_status=opened?"导入设置已保存；重新导入后采用新版本":std::string(opened.GetError().Message());
    }
public:
    Result<void> Bind(project::AuthoringAccess access)override{_access=std::move(access);return Result<void>::Success();}
    bool Handles(std::string_view path)const noexcept override{
        const auto ends=[&](std::string_view extension){if(path.size()<extension.size())return false;const auto tail=path.substr(path.size()-extension.size());for(std::size_t i=0;i<tail.size();++i){const auto c=tail[i]>='A' && tail[i]<='Z'?tail[i]+('a'-'A'):tail[i];if(c!=extension[i])return false;}return true;};
        return ends(".png") || ends(".fbx") || ends(".wav");
    }
    void Select(std::string_view path)override{
        _active=Handles(path);_selected=path;if(!_active || path==_source || path==_attempted)return;
        if(Dirty() || _prepared){_status="先保存或放弃当前导入设置草稿";return;}_attempted=path;auto opened=Open(std::string(path));if(!opened)_status=std::string(opened.GetError().Message());
    }
    void AssetIdentityRegistered(std::string_view path)override{if(_active && path==_selected && !Dirty() && !_prepared){auto opened=Open(std::string(path));if(!opened)_status=std::string(opened.GetError().Message());}}
    editor::AuthorState State()const noexcept override{editor::AuthorState state;state.Unsaved=Dirty();state.Pending=_prepared;return state;}
    bool OnEvent(const editor::ButtonEvent& event)override{
        using A=editor::ButtonEvent::Action;if(!_active)return false;
        if(event.Kind==A::Undo){Replay(false);return true;}if(event.Kind==A::Redo){Replay(true);return true;}
        if(event.Kind==A::Activate){
            if(event.WidgetId==Save)Publish();else if(event.WidgetId==Undo)Replay(false);else if(event.WidgetId==Redo)Replay(true);
            else if(event.WidgetId==Reload){if(_file && _prepared){auto cancelled=_file->CancelPreparation();if(!cancelled){_status=std::string(cancelled.GetError().Message());return true;}_prepared=false;}auto opened=Open(_selected);if(!opened)_status=std::string(opened.GetError().Message());}
            else if(event.WidgetId==Reset && _identity && !_prepared){Draft defaults;defaults.Repair=!_draft.Valid || _draft.Repair;Changed(defaults);}
            else if(event.WidgetId==Value && _extension==".png" && _draft.Valid && !_prepared){auto value=_draft;value.Flip=!value.Flip;Changed(value);}return true;
        }
        if(event.Kind==A::EditText && event.WidgetId==Value && _extension!=".png" && _draft.Valid && !_prepared){
            json::Json parsed(nullptr);std::string error;const auto text=std::string_view(event.Text,event.TextSize);
            if(!json::Parser(text).Parse(parsed,error) || !parsed.AsNumber() || !std::isfinite(*parsed.AsNumber()) || *parsed.AsNumber()<(_extension==".fbx"?.001:0) || *parsed.AsNumber()>(_extension==".fbx"?1000:4)){_status="导入参数超出有效范围；草稿保留";return true;}
            auto value=_draft;value.Factor=*parsed.AsNumber();Changed(value);
        }return true;
    }
    void Build(editor::EditorWindowFrame& frame)override{
        _strings.clear();editor::EditorPanel ui(frame);ui.Heading(0x77000,"导入设置",Dirty()?"未保存":"源资产");ui.Label(0x77007,Clip(_source));
        ui.Button(0x74010,"登记资产身份",!Dirty() && !_prepared);
        if(_identity)ui.Property(0x7700a,"资产身份",Own(project::AssetIdText(_asset)));
        const bool current=_source==_selected;ui.Button(Save,"保存导入设置",current && _identity && _draft.Valid && !_stale);ui.Button(Reload,Dirty()?"放弃导入草稿并重新载入":"重新载入导入设置",!_selected.empty());
        ui.Button(Undo,"撤销导入修改",!_undo.empty() && !_prepared);ui.Button(Redo,"重做导入修改",!_redo.empty() && !_prepared);ui.Button(Reset,"恢复默认导入设置",current && _identity && !_prepared);
        if(_extension==".png")ui.Toggle(Value,"垂直翻转",_draft.Flip,current && _draft.Valid && !_prepared);
        else{ui.TextField(Value,_extension==".fbx"?"模型单位倍率":"导入增益",Own(Number(_draft.Factor)),{.Enabled=current && _draft.Valid && !_prepared});ui.Label(0x77008,_extension==".fbx"?"单位倍率范围：0.001–1000":"增益范围：0–4；输出超过归一化峰值时限幅");}
        if(!_status.empty())ui.Label(0x77009,Clip(_status));
    }
};
}
