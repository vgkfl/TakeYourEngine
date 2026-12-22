#pragma once
#include <SceneContent/include/Support/tye/scene_content/ContentFiles.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentOverrides.hpp>
#include <Editor/include/Support/tye/editor/EditHistory.hpp>

namespace tye::scene_content {
class ContentEditorModel final {
    struct Edit {
        std::shared_ptr<const ContentDocument> Before,After;
        std::size_t BeforeBytes=0,AfterBytes=0;
    };
    project::AuthoringAccess _access;
    std::optional<LoadedContentFile> _file;
    std::shared_ptr<const ContentDocument> _current,_saved;
    std::size_t _currentBytes=0;
    editor::EditHistory<Edit,64> _history;
    std::span<const ContentTypeContract> _catalog;
    std::span<const TypeId> _ports;
    bool _stale=false;
    struct Creation {ContentAssetFiles Files;std::string PreviousPath;};
    std::shared_ptr<const Creation> _creation;
    bool _creationUndone=false;
    std::optional<Error> _historyError;
    Result<void> (*_validateMetadata)(const ContentDocument&)=nullptr;
public:
    struct Publication final {
        AssetReference Asset;
        std::uint64_t ExpectedRevision=0;
        std::shared_ptr<const ContentDocument> Document;
        std::string Text;
    };
    explicit ContentEditorModel(project::AuthoringAccess access,std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports,Result<void>(*validateMetadata)(const ContentDocument&)=nullptr)
        :_access(std::move(access)),_catalog(catalog),_ports(ports),_validateMetadata(validateMetadata){}
    bool Opened()const noexcept{return bool(_current);}
    bool CanUndo()const noexcept{return _history.UndoCount() || (_creation && !_creationUndone);}
    bool CanRedo()const noexcept{return _history.RedoCount() || (_creation && _creationUndone);}
    bool Dirty()const noexcept{return _current && _saved && *_current!=*_saved;}
    bool Stale()const noexcept{return _stale;}
    std::string_view HistoryError()const noexcept{return _historyError?_historyError->Message():std::string_view{};}
    void MarkStale()noexcept{_stale=true;}
    const ContentDocument* Document()const noexcept{return _current.get();}
    std::shared_ptr<const ContentDocument> Snapshot()const noexcept{return _current;}
    AssetReference Asset()const{return _file?_file->Source->Asset:AssetReference{};}
    std::string_view Path()const noexcept{return _file?std::string_view(_file->File.Path):std::string_view{};}
    Result<void> Close(bool discard=false){
        if(Dirty() && !discard)return Result<void>::Failure("content.unsaved","Save or discard the current source draft before leaving it.");
        if(_file){auto closed=_file->File.Close();if(!closed)return closed;}
        _file.reset();_current.reset();_saved.reset();_history.Clear();_creation.reset();_creationUndone=false;_historyError.reset();_stale=false;return Result<void>::Success();
    }
    Result<void> OpenPath(std::string path,bool discard=false){
        if(Dirty() && !discard)return Result<void>::Failure("content.unsaved","Save or discard the current source draft before opening another file.");
        auto metadata=ObservedFile::Read(_access,path+".tyemeta");if(!metadata)return Result<void>::Failure(metadata.GetError());
        if(!metadata.Value().Exists)return Result<void>::Failure("content.metadata_missing","Content source has no persistent asset metadata.");
        auto id=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!id)return Result<void>::Failure(id.GetError());
        auto loaded=ReadContentSource(_access,{{id.Value().High,id.Value().Low},{}});if(!loaded)return Result<void>::Failure(loaded.GetError());
        auto valid=ValidateContentTypes(loaded.Value().Source->Document,_catalog,_ports);if(!valid)return valid;
        valid=ValidateComposedAsset(_access,loaded.Value().Source->Asset,loaded.Value().Source->Document,_catalog,_ports);if(!valid)return valid;
        if(_validateMetadata){valid=_validateMetadata(loaded.Value().Source->Document);if(!valid)return valid;}
        auto bytes=EncodeContentText(loaded.Value().Source->Document);if(!bytes)return Result<void>::Failure(bytes.GetError());
        auto current=std::make_shared<const ContentDocument>(loaded.Value().Source->Document);
        auto closed=Close(discard);if(!closed)return closed;
        _file.emplace(std::move(loaded).Value());_current=current;_saved=std::move(current);_currentBytes=bytes.Value().size();return Result<void>::Success();
    }
    Result<void> ReplaceDraft(ContentDocument candidate){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a content source before editing it.");
        auto valid=ValidateContentTypes(candidate,_catalog,_ports);if(!valid)return valid;
        valid=ValidateComposedAsset(_access,Asset(),candidate,_catalog,_ports);if(!valid)return valid;
        if(_validateMetadata){valid=_validateMetadata(candidate);if(!valid)return valid;}
        CanonicalizeContent(candidate);if(candidate==*_current)return Result<void>::Success();
        auto encoded=EncodeContentText(candidate);if(!encoded)return Result<void>::Failure(encoded.GetError());
        auto next=std::make_shared<const ContentDocument>(std::move(candidate));
        _history.EndEdit();_history.Push({_current,next,_currentBytes,encoded.Value().size()},[](Edit&,const Edit&){return false;});
        while(_history.RetainedBytes([](const Edit& e){return e.BeforeBytes+e.AfterBytes;})>32u*1024u*1024u)if(!_history.DiscardOldest())break;
        _current=std::move(next);_currentBytes=encoded.Value().size();return Result<void>::Success();
    }
    Result<void> EditField(AuthoredId entity,TypeId type,TypeId field,FieldValue value){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a content source before editing it.");
        const auto owner=std::find_if(_catalog.begin(),_catalog.end(),[=](const auto& c){return c.Type==type;});
        if(owner==_catalog.end())return Result<void>::Failure("content.type_missing","Component author type is unavailable.");
        const auto descriptor=std::find_if(owner->Fields.begin(),owner->Fields.end(),[=](const auto& f){return f.Id==field;});
        if(descriptor==owner->Fields.end() || !descriptor->Editable)return Result<void>::Failure("content.field_readonly","This field is not editable.");
        auto next=*_current;
        for(auto& e:next.Entities)if(e.Id==entity)for(auto& r:e.Records)if(r.Type==type)for(auto& f:r.Fields)if(f.Id==field){f.Value=std::move(value);return ReplaceDraft(std::move(next));}
        return Result<void>::Failure("content.field_missing","The edited member/component/field is no longer present.");
    }
    Result<void> RenameEntity(AuthoredId entity,std::string name){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a content source before renaming its member.");
        auto next=*_current;for(auto& member:next.Entities)if(member.Id==entity){member.Name=std::move(name);return ReplaceDraft(std::move(next));}
        return Result<void>::Failure("content.entity_missing","The renamed content member is no longer present.");
    }
    Result<void> ToggleScriptEnabled(AuthoredId entity,TypeId type){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a source before changing its script enable state.");
        auto next=*_current;
        for(auto& member:next.Entities)if(member.Id==entity)for(auto& record:member.Records)if(record.Type==type && record.Kind==RecordKind::Script){record.Enabled=!record.Enabled;return ReplaceDraft(std::move(next));}
        return Result<void>::Failure("content.script_missing","The selected author script is no longer present.");
    }
    Result<AuthoredId> CreateEntity(std::string name,AuthoredId parent={},std::span<const ContentRecord> records={}){
        if(!_current)return Result<AuthoredId>::Failure("content.editor_closed","Open a content source before adding a member.");
        if(parent.IsValid() && !FindEntity(*_current,parent))return Result<AuthoredId>::Failure("content.parent_missing","The selected parent is no longer in this content.");
        // Reuse the project's UUID proposal service. This does not register an
        // asset or mint an ECS entity; the ID is local to this author document.
        project::abi::ProjectAssetId proposed;abi::ModuleError error{};
        if(!_access.Assets.Generate || !_access.Assets.Generate(_access.Assets.Context,_access.Session,&proposed,&error))
            return Result<AuthoredId>::Failure(FileError(error,"Could not propose a new author member identity."));
        const AuthoredId id{proposed.High,proposed.Low};
        if(!id.IsValid() || FindEntity(*_current,id))return Result<AuthoredId>::Failure("content.entity_identity_conflict","The proposed member identity is already in this content.");
        auto next=*_current;next.Entities.push_back({id,parent,std::move(name),{records.begin(),records.end()}});
        auto edited=ReplaceDraft(std::move(next));if(!edited)return Result<AuthoredId>::Failure(edited.GetError());
        return Result<AuthoredId>::Success(id);
    }
    Result<AuthoredId> DuplicateEntity(AuthoredId entity){
        using Output=Result<AuthoredId>;
        if(!_current || !FindEntity(*_current,entity))return Output::Failure("content.entity_missing","Open and select a content member before duplicating it.");
        std::set<std::pair<std::uint64_t,std::uint64_t>> subtree{IdKey(entity)},used;
        bool changed=true;while(changed){changed=false;for(const auto& value:_current->Entities)if(subtree.contains(IdKey(value.Parent)))changed|=subtree.insert(IdKey(value.Id)).second;}
        if(subtree.size()>MaxNodes-_current->Entities.size())return Output::Failure("content.entity_capacity","Duplicating this subtree exceeds the content entity capacity.");
        for(const auto& value:_current->Entities)used.insert(IdKey(value.Id));
        std::map<std::pair<std::uint64_t,std::uint64_t>,AuthoredId> mapping;
        for(const auto& value:_current->Entities){
            if(!subtree.contains(IdKey(value.Id))){mapping.emplace(IdKey(value.Id),value.Id);continue;}
            project::abi::ProjectAssetId proposed;abi::ModuleError error{};
            if(!_access.Assets.Generate || !_access.Assets.Generate(_access.Assets.Context,_access.Session,&proposed,&error))return Output::Failure(FileError(error,"Could not propose a duplicated author identity."));
            AuthoredId id{proposed.High,proposed.Low};if(!id.IsValid() || !used.insert(IdKey(id)).second)return Output::Failure("content.entity_identity_conflict","Duplicated member identity is invalid or already in use.");
            mapping.emplace(IdKey(value.Id),id);
        }
        auto remapped=RemapContent(*_current,mapping);if(!remapped)return Output::Failure(remapped.GetError());
        auto next=*_current;
        for(auto& value:remapped.Value().Entities)if(!FindEntity(*_current,value.Id)){
            if(value.Id==mapping.at(IdKey(entity))){
                constexpr std::string_view suffix=" (Copy)";auto size=std::min(value.Name.size(),63-suffix.size());
                if(size<value.Name.size())while(size && (static_cast<unsigned char>(value.Name[size])&0xc0u)==0x80u)--size;
                value.Name.resize(size);value.Name+=suffix;
            }
            next.Entities.push_back(std::move(value));
        }
        for(const auto& exemption:remapped.Value().Exemptions)if(!FindEntity(*_current,exemption.Entity))next.Exemptions.push_back(exemption);
        auto replaced=ReplaceDraft(std::move(next));return replaced?Output::Success(mapping.at(IdKey(entity))):Output::Failure(replaced.GetError());
    }
    Result<void> ReparentEntity(AuthoredId entity,AuthoredId parent){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a content source before moving a member.");
        auto next=*_current;for(auto& member:next.Entities)if(member.Id==entity){member.Parent=parent;return ReplaceDraft(std::move(next));}
        return Result<void>::Failure("content.entity_missing","The moved member is no longer in this content.");
    }
    Result<void> SetPrefabPrimary(AuthoredId entity){
        if(!_current || _current->Kind!=Prefab || !FindEntity(*_current,entity))return Result<void>::Failure("content.prefab_primary_missing","Open a Prefab and select its current primary member.");
        auto candidate=*_current;candidate.Primary=entity;return ReplaceDraft(std::move(candidate));
    }
    Result<AuthoredId> AddPrefabReference(std::string path){
        using Output=Result<AuthoredId>;
        if(!_current)return Output::Failure("content.editor_closed","Open a Scene or Prefab before adding a nested Prefab reference.");
        project::abi::ProjectAssetPath location;abi::ModuleError error{};
        if(!_access.Assets.LocatePath(_access.Assets.Context,_access.Session,{path.data(),path.size()},&location,&error) || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)))return Output::Failure(FileError(error,"Choose a Prefab inside the project's original asset root."));
        auto metadata=ObservedFile::Read(_access,std::string(location.ProjectPath)+".tyemeta");if(!metadata)return Output::Failure(metadata.GetError());
        auto asset=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!asset)return Output::Failure(asset.GetError());
        project::abi::ProjectAssetId identity;if(!_access.Assets.Generate(_access.Assets.Context,_access.Session,&identity,&error))return Output::Failure(FileError(error,"Could not propose a nested Prefab instance identity."));
        const AuthoredId id{identity.High,identity.Low};auto candidate=*_current;candidate.References.push_back({id,{{asset.Value().High,asset.Value().Low},{}},{}});
        auto replaced=ReplaceDraft(std::move(candidate));return replaced?Output::Success(id):Output::Failure(replaced.GetError());
    }
    Result<void> RemovePrefabReference(AuthoredId instance){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open content before removing a Prefab reference.");
        auto candidate=*_current;const auto removed=std::erase_if(candidate.References,[=](const auto& value){return value.Id==instance;});
        return removed?ReplaceDraft(std::move(candidate)):Result<void>::Failure("content.prefab_instance_missing","The selected nested Prefab instance is no longer in this source.");
    }
    Result<void> SetPrefabOverride(AuthoredId instance,AuthoredId entity,ContentRecord record){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open content before editing a nested Prefab component.");
        auto candidate=*_current;const auto reference=std::find_if(candidate.References.begin(),candidate.References.end(),[=](const auto& row){return row.Id==instance;});
        if(reference==candidate.References.end())return Result<void>::Failure("content.prefab_instance_missing","The nested Prefab instance changed before its component edit.");
        auto source=ReadContentSource(_access,reference->Asset);if(!source)return Result<void>::Failure(source.GetError());
        auto composed=PrepareContentComposition(_access,reference->Asset,source.Value().Source->Document);if(!composed)return Result<void>::Failure(composed.GetError());
        auto changed=EditLocalComponent(composed.Value().Value.Document,reference->Overrides,entity,std::move(record));if(!changed)return Result<void>::Failure(changed.GetError());
        auto references=ValidateComposedOverrides(composed.Value().Value,changed.Value());if(!references)return references;reference->Overrides=std::move(changed).Value();
        return ReplaceDraft(std::move(candidate));
    }
    Result<ContentDocument> PrefabContent(AuthoredId instance)const{
        using Output=Result<ContentDocument>;
        if(!_current)return Output::Failure("content.editor_closed","Open content before inspecting a nested Prefab.");
        const auto reference=std::find_if(_current->References.begin(),_current->References.end(),[=](const auto& row){return row.Id==instance;});
        if(reference==_current->References.end())return Output::Failure("content.prefab_instance_missing","The selected Prefab reference is no longer in this source.");
        auto source=ReadComposedContentSource(_access,reference->Asset);if(!source)return Output::Failure(source.GetError());return EffectiveContent(source.Value()->Document,reference->Overrides);
    }
    Result<void> DissolvePrefabReference(AuthoredId instance){
        auto effective=PrefabContent(instance);if(!effective)return Result<void>::Failure(effective.GetError());
        std::map<decltype(IdKey(instance)),AuthoredId> mapping;
        for(const auto& member:effective.Value().Entities)mapping.emplace(IdKey(member.Id),ComposedMemberId(instance,member.Id));
        auto remapped=RemapContent(effective.Value(),mapping);if(!remapped)return Result<void>::Failure(remapped.GetError());
        auto next=*_current;std::erase_if(next.References,[&](const auto& value){return value.Id==instance;});
        for(auto& member:remapped.Value().Entities)next.Entities.push_back(std::move(member));
        for(auto& exemption:remapped.Value().Exemptions)next.Exemptions.push_back(exemption);
        return ReplaceDraft(std::move(next));
    }
    Result<void> EditPrefabField(AuthoredId instance,AuthoredId entity,TypeId type,TypeId field,FieldValue value){
        const auto owner=std::find_if(_catalog.begin(),_catalog.end(),[=](const auto& row){return row.Type==type;});
        if(owner==_catalog.end())return Result<void>::Failure("content.type_missing","The original nested component type is unavailable.");
        const auto descriptor=std::find_if(owner->Fields.begin(),owner->Fields.end(),[=](const auto& row){return row.Id==field;});
        if(descriptor==owner->Fields.end() || !descriptor->Editable || descriptor->Kind!=KindOf(value))return Result<void>::Failure("content.field_readonly","The original nested field is readonly, transient or has a different value kind.");
        auto effective=PrefabContent(instance);if(!effective)return Result<void>::Failure(effective.GetError());
        const auto* member=FindEntity(effective.Value(),entity);const auto* record=member?FindRecord(*member,type):nullptr;
        if(!record)return Result<void>::Failure("content.component_missing","The selected nested component is no longer in its original source.");
        auto changed=*record;const auto target=std::find_if(changed.Fields.begin(),changed.Fields.end(),[=](const auto& row){return row.Id==field;});
        if(target==changed.Fields.end())return Result<void>::Failure("content.field_missing","The selected nested field is no longer in its original component.");target->Value=std::move(value);return SetPrefabOverride(instance,entity,std::move(changed));
    }
    Result<void> ResetPrefabOverride(AuthoredId instance,AuthoredId entity,TypeId type){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open content before resetting a nested component override.");
        auto candidate=*_current;const auto reference=std::find_if(candidate.References.begin(),candidate.References.end(),[=](const auto& row){return row.Id==instance;});
        if(reference==candidate.References.end())return Result<void>::Failure("content.prefab_instance_missing","The selected nested Prefab reference is no longer in this source.");
        std::erase_if(reference->Overrides,[=](const auto& value){return value.Entity==entity && value.Record.Type==type;});return ReplaceDraft(std::move(candidate));
    }
    Result<void> SavePrefabAs(std::string path,AuthoredId primary,std::span<const AuthoredId> additional={}){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open content before selecting Prefab members.");
        if(Dirty())return Result<void>::Failure("content.unsaved","Save or discard the current content draft before exporting a Prefab.");
        auto candidate=SelectPrefabMembers(*_current,primary,additional);if(!candidate)return Result<void>::Failure(candidate.GetError());
        return New(std::move(path),std::move(candidate).Value());
    }
    Result<void> NewPrefab(std::string path,std::string name="Entity"){
        project::abi::ProjectAssetId proposed;abi::ModuleError error{};
        if(!_access.Assets.Generate || !_access.Assets.Generate(_access.Assets.Context,_access.Session,&proposed,&error))return Result<void>::Failure(FileError(error,"Could not propose the Prefab primary author identity."));
        ContentDocument document;document.Kind=Prefab;document.Primary={proposed.High,proposed.Low};document.Entities.push_back({document.Primary,{},std::move(name),{}});
        return New(std::move(path),std::move(document));
    }
    Result<void> RemoveEntity(AuthoredId entity){
        if(!_current || !FindEntity(*_current,entity))return Result<void>::Failure("content.entity_missing","The removed member is no longer in this content.");
        auto next=*_current;std::set<std::pair<std::uint64_t,std::uint64_t>> removed{IdKey(entity)};
        bool changed=true;
        while(changed){changed=false;for(const auto& member:next.Entities)if(removed.contains(IdKey(member.Parent)))changed|=removed.insert(IdKey(member.Id)).second;}
        std::erase_if(next.Entities,[&](const auto& member){return removed.contains(IdKey(member.Id));});
        std::erase_if(next.Exemptions,[&](const auto& entry){return removed.contains(IdKey(entry.Entity));});
        // Remaining entity/component references are validated before the draft
        // changes. A delete never silently clears another member's reference.
        return ReplaceDraft(std::move(next));
    }
    Result<void> AddRecord(AuthoredId entity,ContentRecord record){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a content source before adding a component.");
        auto next=*_current;for(auto& member:next.Entities)if(member.Id==entity){
            if(FindRecord(member,record.Type))return Result<void>::Failure("content.component_exists","The member already has this component.");
            member.Records.push_back(std::move(record));return ReplaceDraft(std::move(next));
        }
        return Result<void>::Failure("content.entity_missing","The component member is no longer in this content.");
    }
    Result<void> AddDefaultRecord(AuthoredId entity,TypeId type){
        const auto contract=std::find_if(_catalog.begin(),_catalog.end(),[=](const auto& row){return row.Type==type;});
        if(contract==_catalog.end() || !contract->CreateRecord)return Result<void>::Failure("content.component_default_missing","This component owner has no author default recipe.");
        auto record=contract->CreateRecord();if(!record)return Result<void>::Failure(record.GetError());
        if(record.Value().Type!=type)return Result<void>::Failure("content.component_default_invalid","The component default recipe returned another type.");
        return AddRecord(entity,std::move(record).Value());
    }
    Result<void> RemoveRecord(AuthoredId entity,TypeId type){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a content source before removing a component.");
        auto next=*_current;for(auto& member:next.Entities)if(member.Id==entity){
            if(!FindRecord(member,type))return Result<void>::Failure("content.component_missing","The component is no longer present.");
            std::erase_if(member.Records,[=](const auto& record){return record.Type==type;});
            std::erase_if(next.Exemptions,[=](const auto& entry){return entry.Entity==entity && entry.Type==type;});
            return ReplaceDraft(std::move(next));
        }
        return Result<void>::Failure("content.entity_missing","The component member is no longer in this content.");
    }
    Result<void> SetExemption(AuthoredId entity,TypeId type,bool enabled){
        if(!_current)return Result<void>::Failure("content.editor_closed","Open a content source before editing it.");
        auto next=*_current;const auto found=std::find_if(next.Exemptions.begin(),next.Exemptions.end(),[=](const auto& e){return e.Entity==entity && e.Type==type;});
        if(enabled && found==next.Exemptions.end())next.Exemptions.push_back({entity,type});
        if(!enabled && found!=next.Exemptions.end())next.Exemptions.erase(found);
        return ReplaceDraft(std::move(next));
    }
    bool Undo(){
        _historyError.reset();
        if(_history.UndoCount())return _history.Undo([&](const Edit& edit,bool){if(_current!=edit.After)return false;_current=edit.Before;_currentBytes=edit.BeforeBytes;return true;});
        if(!_creation || _creationUndone)return false;
        const auto creation=_creation;
        auto prepared=PrepareAssetFileReplay(_access,creation->Files,false);if(!prepared){_historyError=prepared.GetError();return false;}
        auto removed=ApplyAuthorFiles(_access,prepared.Value().Changes);if(!removed){_historyError=removed.GetError();return false;}
        auto closed=Close(true);if(!closed){_historyError=closed.GetError();return false;}
        if(!creation->PreviousPath.empty()){auto previous=OpenPath(creation->PreviousPath);if(!previous){_creation=creation;_creationUndone=true;_historyError=previous.GetError();return true;}}
        _creation=creation;_creationUndone=true;return true;
    }
    bool Redo(){
        _historyError.reset();
        if(_creation && _creationUndone){
            if(Dirty()){_historyError=Error{"content.unsaved","Save or discard the current draft before restoring the created asset."};return false;}
            const auto creation=_creation;
            auto prepared=PrepareAssetFileReplay(_access,creation->Files,true);if(!prepared){_historyError=prepared.GetError();return false;}
            auto restored=ApplyAuthorFiles(_access,prepared.Value().Changes);if(!restored){_historyError=restored.GetError();return false;}
            auto opened=OpenPath(creation->Files.Path,true);if(!opened){_historyError=opened.GetError();return false;}
            _creation=creation;_creationUndone=false;return true;
        }
        return _history.Redo([&](const Edit& edit,bool){if(_current!=edit.Before)return false;_current=edit.After;_currentBytes=edit.AfterBytes;return true;});
    }
    Result<Publication> PreparePublication()const{
        if(!_file || !_current)return Result<Publication>::Failure("content.editor_closed","Open a content source before saving it.");
        if(_stale)return Result<Publication>::Failure("content.editor_stale","Reload or resolve the external source change before saving.");
        auto valid=ValidateContentTypes(*_current,_catalog,_ports);if(!valid)return Result<Publication>::Failure(valid.GetError());
        valid=ValidateComposedAsset(_access,Asset(),*_current,_catalog,_ports);if(!valid)return Result<Publication>::Failure(valid.GetError());
        if(_validateMetadata){valid=_validateMetadata(*_current);if(!valid)return Result<Publication>::Failure(valid.GetError());}
        auto dependencies=ValidateAssetReferences(_access,*_current);if(!dependencies)return Result<Publication>::Failure(dependencies.GetError());
        auto text=EncodeContentText(*_current);if(!text)return Result<Publication>::Failure(text.GetError());
        return Result<Publication>::Success({_file->Source->Asset,_file->Source->Revision,_current,std::move(text).Value()});
    }
    Result<void> AdoptPublication(const Publication& publication){
        if(!_file || !_current || !publication.Document || _file->Source->Asset!=publication.Asset)
            return Result<void>::Failure("content.editor_selection_changed","The saved source no longer belongs to the current author draft.");
        _saved=publication.Document;
        auto refreshed=ReadContentSource(_access,publication.Asset);
        if(!refreshed){_stale=true;return Result<void>::Failure(refreshed.GetError());}
        auto closed=_file->File.Close();if(!closed){_stale=true;return closed;}
        const auto expected=MakeTypeId(publication.Text);
        _stale=refreshed.Value().Source->Revision!=(expected?expected:1);
        _file.emplace(std::move(refreshed).Value());
        return Result<void>::Success();
    }
    Result<project::abi::AuthorFileCommit> Save(){
        if(!_file || !_current)return Result<project::abi::AuthorFileCommit>::Failure("content.editor_closed","Open a content source before saving it.");
        if(_stale)return Result<project::abi::AuthorFileCommit>::Failure("content.editor_stale","Reload or resolve the external source change before saving.");
        auto saved=SaveContentSource(_file->File,*_current,_catalog,_ports);if(!saved)return saved;
        if(saved.Value().Status!=project::abi::AuthorFileWriteStatus::Committed){_stale=saved.Value().Status==project::abi::AuthorFileWriteStatus::Conflict;return saved;}
        _saved=_current;
        auto refreshed=ReadContentSource(_access,_file->Source->Asset);
        if(!refreshed || refreshed.Value().Source->Document!=*_current){_stale=true;return saved;}
        auto closed=_file->File.Close();if(!closed)return Result<project::abi::AuthorFileCommit>::Failure(closed.GetError());
        _file.reset();_file.emplace(std::move(refreshed).Value());return saved;
    }
    Result<void> New(std::string path,ContentDocument document){
        if(Dirty())return Result<void>::Failure("content.unsaved","Save or discard the current draft before creating another source.");
        if(_validateMetadata){auto valid=_validateMetadata(document);if(!valid)return valid;}
        auto files=PrepareNewContentAsset(_access,path,document,_catalog,_ports);if(!files)return Result<void>::Failure(files.GetError());
        auto creation=std::make_shared<Creation>();creation->PreviousPath=Path();creation->Files=*files.Value();
        auto candidate=PrepareAssetFileReplay(_access,creation->Files,true);if(!candidate)return Result<void>::Failure(candidate.GetError());
        auto created=ApplyAuthorFiles(_access,candidate.Value().Changes);if(!created)return created;
        auto opened=OpenPath(creation->Files.Path);
        // File publication already succeeded. Retain its undo responsibility
        // even if opening the new editor model cannot prepare a later read.
        _creation=std::move(creation);_creationUndone=false;
        if(!opened)return opened;
        return Result<void>::Success();
    }
};
} // namespace tye::scene_content
