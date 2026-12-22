#pragma once
#include <SceneContent/include/Support/tye/scene_content/ContentEditorCommand.hpp>
#include <SceneDocument/include/Support/tye/scene_document/DataAssetDocument.hpp>
#include <deque>
#include <limits>

namespace tye::scene_content {
class DataAssetAuthor final:public ContentEditorExtension {
    project::AuthoringAccess _access;
    std::vector<ContentTypeContract> _catalog;
    std::optional<ObservedFile> _file;
    std::optional<scene_document::DataAssetDocument> _draft,_baseline;
    std::vector<scene_document::DataAssetDocument> _undo,_redo;
    std::string _path,_selected,_attempted,_status,_newPath,_navigate;
    std::deque<std::string> _strings;
    std::map<std::uint64_t,TypeId> _createTypes,_fields;
    std::uint32_t _page=0,_fieldPage=0;
    bool _active=false,_dirty=false,_prepared=false,_stale=false;
    static constexpr std::uint64_t Save=0x75001,Reload=0x75002,Undo=0x75003,Redo=0x75004,Path=0x75005,Create=0x75010,Previous=0x75006,Next=0x75007,SaveAs=0x75008,FieldPrevious=0x7500d,FieldNext=0x7500e,Field=0x75100;
    const ContentTypeContract* Type(TypeId id)const noexcept{const auto found=std::find_if(_catalog.begin(),_catalog.end(),[=](const auto& type){return type.Type==id;});return found==_catalog.end()?nullptr:&*found;}
    std::string_view Own(std::string value){_strings.push_back(std::move(value));return _strings.back();}
    static std::string_view Clip(std::string_view text){auto n=std::min(text.size(),std::size_t{editor::MaxTextBytes});if(n<text.size())while(n && (static_cast<unsigned char>(text[n])&0xc0u)==0x80u)--n;return text.substr(0,n);}
    void Report(Result<void> result,std::string_view success){_status=result?std::string(success):std::string(result.GetError().Message());}
    void BoundHistory(){
        const auto retained=[&]{std::size_t bytes=0;for(const auto* values:{&_undo,&_redo})for(const auto& value:*values){auto text=scene_document::EncodeDataAsset(value);if(!text)return std::numeric_limits<std::size_t>::max();if(text.Value().size()>32u*1024u*1024u-bytes)return std::numeric_limits<std::size_t>::max();bytes+=text.Value().size();}return bytes;};
        while(_undo.size()>64 || retained()>32u*1024u*1024u){if(_undo.empty())break;_undo.erase(_undo.begin());}
    }
    Result<void> Open(std::string path){
        _attempted=path;auto file=ObservedFile::Read(_access,path);if(!file)return Result<void>::Failure(file.GetError());if(!file.Value().Exists)return Result<void>::Failure("data_asset.source_missing","The selected data asset source does not exist.");
        auto document=scene_document::DecodeDataAsset(file.Value().Bytes);if(!document)return Result<void>::Failure(document.GetError());auto valid=scene_document::ValidateDataAssetType(document.Value(),_catalog);if(!valid)return valid;
        if(_file){auto closed=_file->Close();if(!closed)return closed;_file.reset();}
        _file.emplace(std::move(file).Value());_path=std::move(path);_draft=document.Value();_baseline=std::move(document).Value();_dirty=_prepared=_stale=false;_fieldPage=0;_undo.clear();_redo.clear();return Result<void>::Success();
    }
    Result<void> Pair(std::string_view path,const scene_document::DataAssetDocument& document){
        if(!path.ends_with(".tyedata"))return Result<void>::Failure("data_asset.path_invalid","Choose a new .tyedata path inside the project's committed asset root.");
        auto valid=scene_document::ValidateDataAssetType(document,_catalog);if(!valid)return valid;
        ContentDocument envelope;envelope.Entities.push_back({{1,1},{},"Data",{document.Value}});auto dependencies=ValidateAssetReferences(_access,envelope);if(!dependencies)return dependencies;
        project::abi::ProjectAssetPath location;abi::ModuleError error{};
        if(!_access.Assets.LocatePath(_access.Assets.Context,_access.Session,{path.data(),path.size()},&location,&error))return Result<void>::Failure(FileError(error,"The data asset path is outside the original asset owner."));
        auto text=scene_document::EncodeDataAsset(document);if(!text)return Result<void>::Failure(text.GetError());
        auto source=ObservedFile::Read(_access,std::string(path)),metadata=ObservedFile::Read(_access,std::string(path)+".tyemeta");if(!source || !metadata)return Result<void>::Failure(!source?source.GetError():metadata.GetError());
        if(source.Value().Exists || metadata.Value().Exists)return Result<void>::Failure("data_asset.exists","The source or metadata already exists; original values are retained.");
        project::abi::ProjectAssetId id;if(!_access.Assets.Generate(_access.Assets.Context,_access.Session,&id,&error))return Result<void>::Failure(FileError(error,"Could not propose a data asset identity."));auto meta=project::EncodeProjectAssetMetadata(id);if(!meta)return Result<void>::Failure(meta.GetError());
        const std::array changes{project::abi::AuthorFileChange{source.Value().Observation(),project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(text.Value().data()),text.Value().size()},
            project::abi::AuthorFileChange{metadata.Value().Observation(),project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(meta.Value().data()),meta.Value().size()}};
        return ApplyAuthorFiles(_access,changes);
    }
    void Publish(){
        if(!_file || !_draft || _stale){_status="重新载入当前数据资产后再保存";return;}
        auto valid=scene_document::ValidateDataAssetType(*_draft,_catalog);if(!valid){Report(valid,{});return;}
        ContentDocument envelope;envelope.Entities.push_back({{1,1},{},"Data",{_draft->Value}});auto deps=ValidateAssetReferences(_access,envelope);if(!deps){Report(deps,{});return;}
        auto text=scene_document::EncodeDataAsset(*_draft);if(!text){_status=std::string(text.GetError().Message());return;}
        if(!_prepared){auto prepared=_file->Prepare(text.Value());if(!prepared){Report(prepared,{});return;}_prepared=true;}
        auto committed=_file->Commit();if(!committed){_status=std::string(committed.GetError().Message());return;}_prepared=committed.Value().DraftLive!=0;
        if(committed.Value().Status!=project::abi::AuthorFileWriteStatus::Committed){_stale=true;_status="数据资产保存冲突；原文件与草稿保留";return;}
        Report(Open(_path),"数据资产已保存；原资源消费者将采用新版本");
    }
    void Replay(bool redo){auto& from=redo?_redo:_undo;auto& to=redo?_undo:_redo;if(from.empty() || _prepared)return;to.push_back(*_draft);_draft=from.back();from.pop_back();_dirty=_draft!=_baseline;_status=redo?"已重做数据修改":"已撤销数据修改";}
public:
    explicit DataAssetAuthor(std::string path="Source/Assets/Data/New.tyedata"):_newPath(std::move(path)){}
    Result<void> Bind(project::AuthoringAccess access)override{_access=std::move(access);return Result<void>::Success();}
    void BindCatalog(std::span<const ContentTypeContract> catalog)override{_catalog.assign(catalog.begin(),catalog.end());}
    bool Handles(std::string_view path)const noexcept override{return path.ends_with(".tyedata");}
    editor::AuthorState State()const noexcept override{editor::AuthorState state;state.Unsaved=_dirty;state.Pending=_prepared;return state;}
    std::string_view RequestedSelection()const noexcept override{return _navigate;}
    void CompleteSelection()noexcept override{_navigate.clear();}
    void Select(std::string_view path)override{_active=Handles(path);_selected=path;if(!_active || path==_path || path==_attempted)return;if(_dirty || _prepared){_status="先保存或放弃当前数据资产草稿";return;}Report(Open(std::string(path)),"已打开数据资产");}
    bool OnEvent(const editor::ButtonEvent& event)override{
        using A=editor::ButtonEvent::Action;
        if(!WritesAllowed && event.Kind==A::Activate && (event.WidgetId==Save || event.WidgetId==SaveAs || _createTypes.contains(event.WidgetId))){_status="停止播放后再保存数据资产；草稿保留";return true;}
        if(event.WidgetId==Path && event.Kind==A::EditText){if(!_prepared)_newPath.assign(event.Text,event.TextSize);return true;}
        if(event.Kind==A::Activate){
            if(const auto create=_createTypes.find(event.WidgetId);create!=_createTypes.end()){
                if(_dirty || _prepared){_status="先保存或放弃当前数据资产草稿";return true;}const auto* type=Type(create->second);if(!type || !type->CreateRecord){_status="所选数据默认配方已变化";return true;}
                auto record=type->CreateRecord();if(!record){_status=std::string(record.GetError().Message());return true;}auto saved=Pair(_newPath,{std::move(record).Value()});if(!saved){Report(saved,{});return true;}
                Report(Open(_newPath),"已创建独立数据资产");if(_file)_navigate=_path;return true;
            }
            if(event.WidgetId==Previous){if(_page)--_page;return true;}if(event.WidgetId==Next){++_page;return true;}
            if(event.WidgetId==FieldPrevious){if(_fieldPage)--_fieldPage;return true;}if(event.WidgetId==FieldNext){++_fieldPage;return true;}
            if(!_active)return false;
            if(event.WidgetId==Save)Publish();else if(event.WidgetId==Undo)Replay(false);else if(event.WidgetId==Redo)Replay(true);
            else if(event.WidgetId==Reload){if(_file && _prepared){auto cancelled=_file->CancelPreparation();if(!cancelled){Report(cancelled,{});return true;}_prepared=false;}Report(Open(_selected),"已重新载入数据资产");}
            else if(event.WidgetId==SaveAs && _draft && !_prepared){auto saved=Pair(_newPath,*_draft);if(!saved){Report(saved,{});return true;}Report(Open(_newPath),"已另存独立数据资产");if(_file)_navigate=_path;}
            return true;
        }
        if(!_active)return false;if(event.Kind==A::Undo){Replay(false);return true;}if(event.Kind==A::Redo){Replay(true);return true;}
        if(event.Kind!=A::EditText || !_draft || _prepared)return true;const auto key=_fields.find(event.WidgetId);if(key==_fields.end())return true;
        const auto* type=Type(_draft->Value.Type);if(!type)return true;const auto descriptor=std::find_if(type->Fields.begin(),type->Fields.end(),[&](const auto& field){return field.Id==key->second;});if(descriptor==type->Fields.end() || !descriptor->Editable)return true;
        auto candidate=*_draft;auto field=std::find_if(candidate.Value.Fields.begin(),candidate.Value.Fields.end(),[&](const auto& field){return field.Id==key->second;});if(field==candidate.Value.Fields.end())return true;
        const std::string_view text(event.Text,event.TextSize);json::Json parsed(nullptr);std::string error;
        if(descriptor->Kind==ValueKind::Asset){
            const auto split=text.find('#');const auto path=text.substr(0,split);const auto previous=std::get<AssetReference>(field->Value);const auto output=split==text.npos?std::string_view(previous.Subresource):text.substr(split+1);
            project::abi::ProjectAssetPath location;abi::ModuleError error{};
            if(!_access.Assets.LocatePath(_access.Assets.Context,_access.Session,{path.data(),path.size()},&location,&error) || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath))){_status="请选择项目资产根内的资源路径";return true;}
            auto metadata=ObservedFile::Read(_access,std::string(location.ProjectPath)+".tyemeta");if(!metadata){Report(Result<void>::Failure(metadata.GetError()),{});return true;}auto id=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!id){_status=std::string(id.GetError().Message());return true;}
            project::abi::ProjectAssetLocation current;if(!_access.Assets.Resolve(_access.Assets.Context,_access.Session,&id.Value(),1,&current,1,&error) || current.Asset!=id.Value() || !std::memchr(current.ProjectPath,0,sizeof(current.ProjectPath)) || std::string_view(current.ProjectPath)!=location.ProjectPath){_status="资源身份或路径已变化；原数据草稿保留";return true;}
            field->Value=AssetReference{{id.Value().High,id.Value().Low},std::string(output)};
        }
        else if(descriptor->Kind==ValueKind::Text)field->Value=std::string(text);
        else if(!json::Parser(text).Parse(parsed,error) || !content_json::ReadValue(content_json::ValueNames[static_cast<unsigned>(descriptor->Kind)],parsed,field->Value)){_status="数据字段值无效；草稿保留";return true;}
        auto valid=scene_document::ValidateDataAssetType(candidate,_catalog);if(!valid){Report(valid,{});return true;}
        if(candidate!=*_draft){_undo.push_back(*_draft);_redo.clear();BoundHistory();_draft=std::move(candidate);_dirty=_draft!=_baseline;_status="数据资产有未保存修改";}
        return true;
    }
    void BuildCreation(editor::EditorWindowFrame& frame)override{
        _strings.clear();_createTypes.clear();editor::EditorPanel ui(frame);ui.Section(0x75000,"新建数据资产");ui.TextField(Path,"新数据资产路径",_newPath,{.Enabled=!_prepared});
        std::vector<TypeId> types;for(const auto& type:_catalog)if(type.Kind==RecordKind::Component && type.CreateRecord){auto record=type.CreateRecord();if(record && scene_document::ValidateDataAssetType({record.Value()},std::span(&type,1)))types.push_back(type.Type);}
        _page=std::min(_page,types.empty()?0u:static_cast<std::uint32_t>((types.size()-1)/8));const auto end=std::min(types.size(),std::size_t{(_page+1)*8});
        for(std::size_t i=_page*8;i<end;++i){const auto* type=Type(types[i]);const auto widget=Create+i%8;_createTypes.emplace(widget,types[i]);ui.Button(widget,Own(std::string("创建数据 ")+std::string(type->Name)),!_dirty && !_prepared);}
        ui.Button(Previous,"上一页数据类型",_page!=0);ui.Button(Next,"下一页数据类型",end<types.size());if(!_status.empty())ui.Label(0x75009,Clip(_status));
    }
    void Build(editor::EditorWindowFrame& frame)override{
        _strings.clear();_fields.clear();editor::EditorPanel ui(frame);ui.Heading(0x75000,"数据资产",_dirty?"未保存":"源资产");ui.Label(0x75009,Clip(_path));
        ui.Button(Save,"保存数据资产",bool(_file) && !_stale);ui.Button(Reload,_dirty?"放弃数据草稿并重新载入":"重新载入数据资产",!_selected.empty());
        ui.Button(Undo,"撤销数据修改",!_undo.empty() && !_prepared);ui.Button(Redo,"重做数据修改",!_redo.empty() && !_prepared);
        ui.TextField(Path,"新数据资产路径",_newPath,{.Enabled=!_prepared});ui.Button(SaveAs,"另存数据资产",bool(_draft) && !_prepared);
        if(_draft)if(const auto* type=Type(_draft->Value.Type)){ui.Section(0x7500a,Clip(type->Name));std::size_t index=0;_fieldPage=std::min(_fieldPage,_draft->Value.Fields.empty()?0u:static_cast<std::uint32_t>((_draft->Value.Fields.size()-1)/32));const auto last=std::min(_draft->Value.Fields.size(),std::size_t{(_fieldPage+1)*32});
            ui.Button(FieldPrevious,"上一页数据字段",_fieldPage!=0);ui.Button(FieldNext,"下一页数据字段",last<_draft->Value.Fields.size());
            for(std::size_t ordinal=_fieldPage*32;ordinal<last;++ordinal){const auto& field=_draft->Value.Fields[ordinal];if(frame.RemainingWidgets()<3)break;const auto definition=std::find_if(type->Fields.begin(),type->Fields.end(),[&](const auto& value){return value.Id==field.Id;});if(definition==type->Fields.end())continue;
                std::string value;if(const auto* text=std::get_if<std::string>(&field.Value))value=*text;
                else if(const auto* asset=std::get_if<AssetReference>(&field.Value)){const project::abi::ProjectAssetId id{asset->Asset.High,asset->Asset.Low};project::abi::ProjectAssetLocation location;abi::ModuleError error{};
                    if(_access.Assets.Resolve(_access.Assets.Context,_access.Session,&id,1,&location,1,&error) && location.Asset==id && std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)))value=location.ProjectPath;else value=project::AssetIdText(id);
                    if(!asset->Subresource.empty())value+="#"+asset->Subresource;
                }else json::AppendJson(value,content_json::WriteValue(field.Value));const auto widget=Field+index++;_fields.emplace(widget,field.Id);
                const bool editable=definition->Editable && !_prepared && value.size()<=editor::MaxTextBytes;ui.TextField(widget,Clip(definition->Name),Own(std::string(Clip(value))),{.Enabled=editable});}
        }
        if(!_status.empty())ui.Label(0x7500c,Clip(_status));
    }
};
}
