#pragma once
#include <ProjectManager/include/Support/tye/project/AuthoringBinding.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentSource.hpp>
#include <SceneDocument/include/Support/tye/scene_document/PrefabComposition.hpp>

namespace tye::scene_content {
inline Error FileError(const ::tye::abi::ModuleError& error,std::string_view fallback){
    return {*error.Code?std::string_view(error.Code,std::find(std::begin(error.Code),std::end(error.Code),'\0')-std::begin(error.Code)):std::string_view("content.file_operation_failed"),
        *error.Message?std::string_view(error.Message,std::find(std::begin(error.Message),std::end(error.Message),'\0')-std::begin(error.Message)):fallback};
}
inline Result<void> ValidateAssetReferences(const project::AuthoringAccess& access,const ContentDocument& document){
    struct Reference {project::abi::ProjectAssetId Asset;AuthoredId Entity;TypeId Type,Field;};
    std::map<std::pair<std::uint64_t,std::uint64_t>,Reference> unique;
    for(const auto& instance:document.References){
        if(unique.size()==4096 && !unique.contains(IdKey(instance.Asset.Asset)))return Result<void>::Failure("content.asset_reference_capacity","A content source exceeds the 4096 unique asset reference limit.");
        unique.try_emplace(IdKey(instance.Asset.Asset),Reference{{instance.Asset.Asset.High,instance.Asset.Asset.Low},instance.Id,0,0});
        for(const auto& local:instance.Overrides)for(const auto& field:local.Record.Fields)if(const auto* asset=std::get_if<AssetReference>(&field.Value)){
            if(unique.size()==4096 && !unique.contains(IdKey(asset->Asset)))return Result<void>::Failure("content.asset_reference_capacity","A content source exceeds the 4096 unique asset reference limit.");
            unique.try_emplace(IdKey(asset->Asset),Reference{{asset->Asset.High,asset->Asset.Low},instance.Id,local.Record.Type,field.Id});
        }
    }
    for(const auto& entity:document.Entities)for(const auto& record:entity.Records)for(const auto& field:record.Fields)
        if(const auto* asset=std::get_if<AssetReference>(&field.Value)){
            if(unique.size()==4096 && !unique.contains(IdKey(asset->Asset)))return Result<void>::Failure("content.asset_reference_capacity","A content source exceeds the 4096 unique asset reference limit.");
            unique.try_emplace(IdKey(asset->Asset),Reference{{asset->Asset.High,asset->Asset.Low},entity.Id,record.Type,field.Id});
        }
    if(unique.empty())return Result<void>::Success();
    if(!access.Assets.Resolve)return Result<void>::Failure("content.asset_resolver_missing","Content asset references need the original project asset resolver.");
    std::vector<Reference> refs;refs.reserve(unique.size());for(const auto& [id,value]:unique){(void)id;refs.push_back(value);}
    std::array<project::abi::ProjectAssetId,32> ids{};
    // Copied paths stay on the preparation heap, not a small editor stack.
    std::vector<project::abi::ProjectAssetLocation> locations(std::min(refs.size(),ids.size()));
    const auto failure=[](const Reference& ref,const Error& error){return Result<void>::Failure(Error::Compose(error.Code(),
        {"Entity ",content_json::IdText(ref.Entity),", component ",content_json::Hex64(ref.Type),", field ",content_json::Hex64(ref.Field),": ",error.Message()}));};
    for(std::size_t first=0;first<refs.size();first+=ids.size()){
        const auto count=static_cast<std::uint32_t>(std::min(ids.size(),refs.size()-first));
        for(std::uint32_t i=0;i<count;++i)ids[i]=refs[first+i].Asset;
        abi::ModuleError error{};
        if(!access.Assets.Resolve(access.Assets.Context,access.Session,ids.data(),count,locations.data(),locations.size(),&error)){
            // Resolve a rejected batch once per member to attach the original
            // resolver's precise failure to its author record. This is only a
            // failure path; successful sources resolve each distinct ID once.
            for(std::uint32_t i=0;i<count;++i)if(!access.Assets.Resolve(access.Assets.Context,access.Session,&ids[i],1,locations.data(),1,&error))
                return failure(refs[first+i],FileError(error,"Content asset dependency could not be resolved."));
            return failure(refs[first],Error{"content.asset_inputs_changed","Asset inputs changed while validating the source dependency batch; retry the complete source."});
        }
        for(std::uint32_t i=0;i<count;++i){const auto& location=locations[i];
            if(location.Asset!=ids[i] || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)) || !*location.ProjectPath ||
                !std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath)) || !*location.ResourcePath)
                return failure(refs[first+i],Error{"content.asset_location_invalid","The original resolver returned an incomplete copied asset location."});}
    }
    return Result<void>::Success();
}
class ObservedFile final {
    project::AuthoringAccess _access;
    project::abi::AuthorFileObservation _observation;
    project::abi::AuthorFileDraft _draft;
public:
    std::string Path,Bytes;
    bool Exists=false;
    project::abi::AuthorFileObservation Observation()const noexcept{return _observation;}
    const project::AuthoringAccess& Access()const noexcept{return _access;}
    ObservedFile()=default;
    ObservedFile(const ObservedFile&)=delete;
    ObservedFile& operator=(const ObservedFile&)=delete;
    ObservedFile(ObservedFile&& other)noexcept:_access(std::move(other._access)),_observation(std::exchange(other._observation,{})),_draft(std::exchange(other._draft,{})),
        Path(std::move(other.Path)),Bytes(std::move(other.Bytes)),Exists(other.Exists){}
    ~ObservedFile(){Close();}
    static Result<ObservedFile> Read(project::AuthoringAccess access,std::string path){
        if(!access.Files.Read || !access.Files.Release || !access.Files.Prepare || !access.Files.Commit || !access.Files.Cancel || !access.Session.IsValid())
            return Result<ObservedFile>::Failure("content.file_provider_missing","Content files require a bound project author capability.");
        ObservedFile file;file._access=std::move(access);file.Path=std::move(path);
        project::abi::AuthorFileSink sink;sink.Context=&file;
        sink.Capture=[](void* p,const project::abi::AuthorFileInfo* info,const std::uint8_t* data,std::uint64_t size,::tye::abi::ModuleError*) noexcept->std::uint32_t{
            try{auto& file=*static_cast<ObservedFile*>(p);file.Exists=info->Exists!=0;file.Bytes.assign(reinterpret_cast<const char*>(data),size);return 1;}catch(...){return 0;}
        };
        ::tye::abi::ModuleError error{};
        if(!file._access.Files.Read(file._access.Files.Context,file._access.Session,{file.Path.data(),file.Path.size()},&sink,&file._observation,&error))
            return Result<ObservedFile>::Failure(FileError(error,"Content file read failed."));
        return Result<ObservedFile>::Success(std::move(file));
    }
    Result<void> Prepare(std::string_view candidate){
        if(_access.RuntimeInstance)return Result<void>::Failure("content.runtime_author_write_refused","Transient execution values cannot be saved to their original author files.");
        ::tye::abi::ModuleError error{};
        if(!_access.Files.Prepare(_access.Files.Context,_access.Session,_observation,reinterpret_cast<const std::uint8_t*>(candidate.data()),candidate.size(),&_draft,&error))
            return Result<void>::Failure(FileError(error,"Content file preparation failed."));
        return Result<void>::Success();
    }
    Result<project::abi::AuthorFileCommit> Commit(){
        ::tye::abi::ModuleError error{};project::abi::AuthorFileCommit result;
        if(!_access.Files.Commit(_access.Files.Context,_access.Session,_draft,&result,&error))return Result<project::abi::AuthorFileCommit>::Failure(FileError(error,"Content file publication failed."));
        if(!result.DraftLive)_draft={};
        return Result<project::abi::AuthorFileCommit>::Success(result);
    }
    Result<void> CancelPreparation(){
        ::tye::abi::ModuleError error{};
        if(_draft.Value && !_access.Files.Cancel(_access.Files.Context,_access.Session,_draft,&error))return Result<void>::Failure(FileError(error,"Author file preparation cancellation is still pending."));
        _draft={};return Result<void>::Success();
    }
    Result<void> Close(){
        ::tye::abi::ModuleError error{};
        if(_draft.Value){if(!_access.Files.Cancel(_access.Files.Context,_access.Session,_draft,&error))return Result<void>::Failure(FileError(error,"Content file cancellation is still pending."));_draft={};}
        if(_observation.Value){if(!_access.Files.Release(_access.Files.Context,_access.Session,_observation,&error))return Result<void>::Failure(FileError(error,"Content file observation release is still pending."));_observation={};}
        return Result<void>::Success();
    }
};
inline Result<void> ApplyAuthorFiles(const project::AuthoringAccess& access,std::span<const project::abi::AuthorFileChange> changes){
    if(access.RuntimeInstance)return Result<void>::Failure("content.runtime_author_write_refused","Transient execution cannot create, retire or modify its original author assets.");
    ::tye::abi::ModuleError error{};project::abi::AuthorFileCommit committed;
    if(!access.Files.ApplyBatch || !access.Files.ApplyBatch(access.Files.Context,access.Session,changes.data(),changes.size(),&committed,&error))
        return Result<void>::Failure(FileError(error,"The original author file batch was rejected; files and history are retained."));
    return committed.Status==project::abi::AuthorFileWriteStatus::Committed?Result<void>::Success():Result<void>::Failure("content.file_batch_not_saved","The complete author file batch was not committed.");
}
struct ContentAssetFiles final {
    AssetReference Asset;
    std::string Path,Text,Metadata;
};
struct PreparedAssetFiles final {
    ObservedFile Source,Metadata;
    std::array<project::abi::AuthorFileChange,2> Changes;
};
inline Result<PreparedAssetFiles> PrepareAssetFileReplay(project::AuthoringAccess access,const ContentAssetFiles& files,bool restore){
    using Output=Result<PreparedAssetFiles>;
    auto source=ObservedFile::Read(access,files.Path);if(!source)return Output::Failure(source.GetError());
    auto metadata=ObservedFile::Read(access,files.Path+".tyemeta");if(!metadata)return Output::Failure(metadata.GetError());
    if(restore?(source.Value().Exists || metadata.Value().Exists):(!source.Value().Exists || !metadata.Value().Exists || source.Value().Bytes!=files.Text || metadata.Value().Bytes!=files.Metadata))
        return Output::Failure("content.asset_history_conflict","The created asset or metadata changed; resolve it before replaying file creation.");
    const auto change=[&](ObservedFile& file,const std::string& text){project::abi::AuthorFileChange entry;entry.Expected=file.Observation();
        entry.Kind=restore?project::abi::AuthorFileChangeKind::Write:project::abi::AuthorFileChangeKind::Remove;
        if(restore){entry.Bytes=reinterpret_cast<const std::uint8_t*>(text.data());entry.Count=text.size();}return entry;};
    const std::array changes{change(source.Value(),files.Text),change(metadata.Value(),files.Metadata)};
    return Output::Success({std::move(source).Value(),std::move(metadata).Value(),changes});
}
inline Result<void> ValidateComposedAsset(project::AuthoringAccess access,AssetReference root,const ContentDocument& document,
    std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports);
inline Result<std::shared_ptr<const ContentAssetFiles>> PrepareNewContentAsset(project::AuthoringAccess access,std::string path,const ContentDocument& document,
    std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports){
    using Output=Result<std::shared_ptr<const ContentAssetFiles>>;
    auto valid=ValidateContentTypes(document,catalog,ports);if(!valid)return Output::Failure(valid.GetError());
    auto dependencies=ValidateAssetReferences(access,document);if(!dependencies)return Output::Failure(dependencies.GetError());
    auto text=EncodeContentText(document);if(!text)return Output::Failure(text.GetError());
    project::abi::ProjectAssetPath located;project::abi::ProjectAssetId id;::tye::abi::ModuleError error{};
    if(!access.Assets.LocatePath || !access.Assets.LocatePath(access.Assets.Context,access.Session,{path.data(),path.size()},&located,&error))return Output::Failure(FileError(error,"The new asset path is unavailable."));
    if(!std::memchr(located.ProjectPath,0,sizeof(located.ProjectPath)) || !*located.ProjectPath)return Output::Failure("content.asset_path_invalid","The project returned an invalid copied new asset path.");
    auto extension=std::filesystem::path(located.ProjectPath).extension().string();for(auto& c:extension)if(c>='A'&&c<='Z')c+=char('a'-'A');
    if((document.Kind==Scene?extension!=".scene":extension!=".prefab"))return Output::Failure("content.source_kind_mismatch","Choose the extension matching the new content kind.");
    if(!access.Assets.Generate || !access.Assets.Generate(access.Assets.Context,access.Session,&id,&error))return Output::Failure(FileError(error,"The project could not propose a new content identity."));
    auto composition=ValidateComposedAsset(access,{{id.High,id.Low},{}},document,catalog,ports);if(!composition)return Output::Failure(composition.GetError());
    auto metadata=project::EncodeProjectAssetMetadata(id);if(!metadata)return Output::Failure(metadata.GetError());
    auto files=std::make_shared<ContentAssetFiles>();files->Asset={{id.High,id.Low},{}};files->Path=located.ProjectPath;files->Text=std::move(text).Value();files->Metadata=std::move(metadata).Value();
    auto available=PrepareAssetFileReplay(access,*files,true);if(!available)return Output::Failure(available.GetError());
    return Output::Success(std::move(files));
}
struct LoadedContentFile final {
    ObservedFile File;
    std::shared_ptr<const ContentSource> Source;
};
inline Result<LoadedContentFile> ReadContentSource(project::AuthoringAccess access,AssetReference reference){
    if(!reference.Asset.IsValid() || !reference.Subresource.empty() || !access.Assets.Resolve)
        return Result<LoadedContentFile>::Failure("content.source_reference_invalid","Scene/Prefab sources use one complete asset file.");
    const project::abi::ProjectAssetId id{reference.Asset.High,reference.Asset.Low};
    project::abi::ProjectAssetLocation location;::tye::abi::ModuleError error{};
    if(!access.Assets.Resolve(access.Assets.Context,access.Session,&id,1,&location,1,&error))return Result<LoadedContentFile>::Failure(FileError(error,"Content identity could not be resolved."));
    const auto* end=static_cast<const char*>(std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)));
    if(!end || location.Asset!=id)return Result<LoadedContentFile>::Failure("content.source_path_invalid","Content identity returned an invalid copied location.");
    auto file=ObservedFile::Read(std::move(access),std::string(location.ProjectPath,static_cast<std::size_t>(end-location.ProjectPath)));
    if(!file)return Result<LoadedContentFile>::Failure(file.GetError());
    if(!file.Value().Exists)return Result<LoadedContentFile>::Failure("content.source_missing","Content source is absent.");
    auto document=DecodeContentText(file.Value().Bytes);
    if(!document)return Result<LoadedContentFile>::Failure(document.GetError());
    auto dependencies=ValidateAssetReferences(file.Value().Access(),document.Value());if(!dependencies)return Result<LoadedContentFile>::Failure(dependencies.GetError());
    auto extension=std::filesystem::path(file.Value().Path).extension().string();for(char& c:extension)if(c>='A'&&c<='Z')c+=char('a'-'A');
    if((extension!=".scene" && extension!=".prefab") || document.Value().Kind!=(extension==".scene"?Scene:Prefab))
        return Result<LoadedContentFile>::Failure("content.source_kind_mismatch","Scene/Prefab file extension differs from its document kind.");
    auto canonical=EncodeContentText(document.Value());
    if(!canonical)return Result<LoadedContentFile>::Failure(canonical.GetError());
    auto source=std::make_shared<ContentSource>();source->Asset=reference;source->Revision=MakeTypeId(canonical.Value());
    if(!source->Revision)source->Revision=1; // Same-revision/different-content is still rejected by SceneRuntime.
    source->Document=std::move(document).Value();
    source->Name=std::filesystem::path(file.Value().Path).stem().string();
    return Result<LoadedContentFile>::Success({std::move(file).Value(),std::move(source)});
}
struct PreparedContentComposition final {
    ComposedContent Value;
    std::vector<ObservedFile> Inputs;
    Result<void> GuardInputs(){
        for(auto& file:Inputs){auto locked=file.Prepare(file.Bytes);if(!locked)return locked;}
        return Result<void>::Success();
    }
};
inline Result<PreparedContentComposition> PrepareContentComposition(project::AuthoringAccess access,AssetReference root,const ContentDocument& document){
    using Output=Result<PreparedContentComposition>;PreparedContentComposition prepared;
    auto composed=ComposeContent(root,document,[&](AssetReference asset)->Result<ContentDocument>{
        auto source=ReadContentSource(access,asset);if(!source)return Result<ContentDocument>::Failure(source.GetError());
        auto value=source.Value().Source->Document;prepared.Inputs.push_back(std::move(source.Value().File));return Result<ContentDocument>::Success(std::move(value));
    });
    if(!composed)return Output::Failure(composed.GetError());prepared.Value=std::move(composed).Value();return Output::Success(std::move(prepared));
}
inline Result<void> ValidateComposedAsset(project::AuthoringAccess access,AssetReference root,const ContentDocument& document,
    std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports){
    if(document.References.empty())return Result<void>::Success();
    auto prepared=PrepareContentComposition(std::move(access),root,document);if(!prepared)return Result<void>::Failure(prepared.GetError());
    return ValidateContentTypes(prepared.Value().Value.Document,catalog,ports);
}
inline Result<std::shared_ptr<const ContentSource>> ReadComposedContentSource(project::AuthoringAccess access,AssetReference asset){
    using Output=Result<std::shared_ptr<const ContentSource>>;
    auto root=ReadContentSource(access,asset);if(!root)return Output::Failure(root.GetError());
    if(root.Value().Source->Document.References.empty())return Output::Success(root.Value().Source);
    auto composition=PrepareContentComposition(std::move(access),asset,root.Value().Source->Document);if(!composition)return Output::Failure(composition.GetError());
    return Output::Success(MakeComposedSource(*root.Value().Source,std::move(composition).Value().Value));
}
inline Result<project::abi::AuthorFileCommit> SaveContentSource(ObservedFile& file,const ContentDocument& candidate,
    std::span<const ContentTypeContract> catalog,std::span<const TypeId> availablePorts){
    auto valid=ValidateContentTypes(candidate,catalog,availablePorts);
    if(!valid)return Result<project::abi::AuthorFileCommit>::Failure(valid.GetError());
    auto dependencies=ValidateAssetReferences(file.Access(),candidate);if(!dependencies)return Result<project::abi::AuthorFileCommit>::Failure(dependencies.GetError());
    std::optional<PreparedContentComposition> composition;
    if(!candidate.References.empty()){
        auto metadata=ObservedFile::Read(file.Access(),file.Path+".tyemeta");if(!metadata)return Result<project::abi::AuthorFileCommit>::Failure(metadata.GetError());
        auto id=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!id)return Result<project::abi::AuthorFileCommit>::Failure(id.GetError());
        auto prepared=PrepareContentComposition(file.Access(),{{id.Value().High,id.Value().Low},{}},candidate);if(!prepared)return Result<project::abi::AuthorFileCommit>::Failure(prepared.GetError());
        valid=ValidateContentTypes(prepared.Value().Value.Document,catalog,availablePorts);if(!valid)return Result<project::abi::AuthorFileCommit>::Failure(valid.GetError());
        auto guarded=prepared.Value().GuardInputs();if(!guarded)return Result<project::abi::AuthorFileCommit>::Failure(guarded.GetError());composition.emplace(std::move(prepared).Value());
    }
    auto bytes=EncodeContentText(candidate);if(!bytes)return Result<project::abi::AuthorFileCommit>::Failure(bytes.GetError());
    auto prepared=file.Prepare(bytes.Value());if(!prepared)return Result<project::abi::AuthorFileCommit>::Failure(prepared.GetError());
    return file.Commit();
}
inline Result<AssetReference> CreateContentFile(project::AuthoringAccess access,std::string path,const ContentDocument& document,
    std::span<const ContentTypeContract> catalog,std::span<const TypeId> availablePorts){
    auto valid=ValidateContentTypes(document,catalog,availablePorts);if(!valid)return Result<AssetReference>::Failure(valid.GetError());
    auto dependencies=ValidateAssetReferences(access,document);if(!dependencies)return Result<AssetReference>::Failure(dependencies.GetError());
    auto extension=std::filesystem::path(path).extension().string();for(char& c:extension)if(c>='A'&&c<='Z')c+=char('a'-'A');
    if((extension!=".scene" && extension!=".prefab") || document.Kind!=(extension==".scene"?Scene:Prefab))
        return Result<AssetReference>::Failure("content.source_kind_mismatch","Choose the extension matching the content kind.");
    project::abi::ProjectAssetPath located;::tye::abi::ModuleError pathError{};
    if(!access.Assets.LocatePath || !access.Assets.LocatePath(access.Assets.Context,access.Session,{path.data(),path.size()},&located,&pathError))
        return Result<AssetReference>::Failure(FileError(pathError,"New content needs an indexed path inside the project's asset root."));
    if(!std::memchr(located.ProjectPath,0,sizeof(located.ProjectPath)) || !*located.ProjectPath || !std::memchr(located.ResourcePath,0,sizeof(located.ResourcePath)) || !*located.ResourcePath)
        return Result<AssetReference>::Failure("content.asset_path_invalid","The asset owner returned an incomplete candidate path.");
    path=located.ProjectPath;
    auto encoded=EncodeContentText(document);if(!encoded)return Result<AssetReference>::Failure(encoded.GetError());
    auto source=ObservedFile::Read(access,path);if(!source)return Result<AssetReference>::Failure(source.GetError());
    if(source.Value().Exists)return Result<AssetReference>::Failure("content.source_exists","New content cannot replace an existing source file.");
    auto metadata=ObservedFile::Read(access,path+".tyemeta");if(!metadata)return Result<AssetReference>::Failure(metadata.GetError());
    project::abi::ProjectAssetId id;std::string metadataBytes;
    if(metadata.Value().Exists){
        auto existing=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!existing)return Result<AssetReference>::Failure(existing.GetError());
        id=existing.Value();metadataBytes=metadata.Value().Bytes;
        // A retry may reuse its metadata-only identity, but copied metadata
        // must not mint a second source for an identity used elsewhere.
        project::abi::ProjectAssetLocation location;::tye::abi::ModuleError identityError{};
        if(!access.Assets.Resolve)return Result<AssetReference>::Failure("content.asset_resolver_missing","Metadata recovery needs its original project asset resolver.");
        if(access.Assets.Resolve(access.Assets.Context,access.Session,&id,1,&location,1,&identityError))
            return Result<AssetReference>::Failure("content.source_exists","The metadata identity already resolves to a source; new content cannot replace it.");
        const auto unresolved=FileError(identityError,"The metadata-only content identity cannot be recovered safely.");
        if(unresolved.Code()!="project.asset_source_unavailable")return Result<AssetReference>::Failure(unresolved);
    }else {
        ::tye::abi::ModuleError error{};
        if(!access.Assets.Generate || !access.Assets.Generate(access.Assets.Context,access.Session,&id,&error))return Result<AssetReference>::Failure(FileError(error,"New content identity could not be proposed."));
        auto bytes=project::EncodeProjectAssetMetadata(id);if(!bytes)return Result<AssetReference>::Failure(bytes.GetError());metadataBytes=std::move(bytes).Value();
    }
    std::optional<PreparedContentComposition> composition;
    if (!document.References.empty()) {
        auto prepared = PrepareContentComposition(access, {{id.High,id.Low},{}}, document);
        if (!prepared) return Result<AssetReference>::Failure(prepared.GetError());
        valid = ValidateContentTypes(prepared.Value().Value.Document, catalog, availablePorts);
        if (!valid) return Result<AssetReference>::Failure(valid.GetError());
        auto guarded = prepared.Value().GuardInputs();
        if (!guarded) return Result<AssetReference>::Failure(guarded.GetError());
        composition.emplace(std::move(prepared).Value());
    }
    // Source and metadata publish through the original recoverable PM batch.
    const std::array changes{
        project::abi::AuthorFileChange{source.Value().Observation(),project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(encoded.Value().data()),encoded.Value().size()},
        project::abi::AuthorFileChange{metadata.Value().Observation(),project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(metadataBytes.data()),metadataBytes.size()}};
    auto committed=ApplyAuthorFiles(access,changes);if(!committed)return Result<AssetReference>::Failure(committed.GetError());
    return Result<AssetReference>::Success({{id.High,id.Low},{}});
}
} // namespace tye::scene_content
