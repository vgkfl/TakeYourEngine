#pragma once
#include <SceneDocument/include/Interface/tye/scene_document/ContentResourceView.hpp>
#include <SceneContent/include/Support/tye/scene_content/WorldContent.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceView.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceLoad.hpp>
#include <WorldManager/include/Interface/tye/world/WorldContext.hpp>

namespace tye {
template<>struct ResourceViewElementTraits<char>{static constexpr auto ElementFormat=scene_document::ContentTextFormat;};
}
namespace tye::scene_content {
class ContentResourceBinding final {
    using Source=std::shared_ptr<const ContentSource>;
    ResourcePreparedViewBinding<ContentResource> _view;
    AssetReference _asset;
    std::uint64_t _acceptedResourceRevision=0;
    TyeAbiHandle _acceptedResource{};
    Source _raw,_source,_acceptedRoot,_pendingSavedSource;
    project::AuthoringAccess _project;
    std::string _name;
    std::vector<std::unique_ptr<ContentResourceBinding>> _children;
    std::vector<std::pair<AssetReference,Source>> _acceptedInputs;
    bool _needsRebind=false;
    Result<void> BindOne(CommandBindContext& context,project::AuthoringAccess project,AssetReference asset){
        if(!asset.Asset.IsValid() || !asset.Subresource.empty())return Result<void>::Failure("content.source_reference_invalid","Content resources require one complete Scene/Prefab asset.");
        const project::abi::ProjectAssetId id{asset.Asset.High,asset.Asset.Low};project::abi::ProjectAssetLocation location;abi::ModuleError error{};
        if(!project.Assets.Resolve || !project.Assets.Resolve(project.Assets.Context,project.Session,&id,1,&location,1,&error))return Result<void>::Failure(FileError(error,"Content asset identity could not be resolved."));
        if(location.Asset!=id || !std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath)) || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)))return Result<void>::Failure("content.source_path_invalid","Invalid content resource or project address.");
        const std::string path=std::string(location.ResourcePath)+"#Content";
        auto load=context.DeclareLoadToRead<ContentResource>(path);if(!load)return Result<void>::Failure(load.GetError());
        auto view=context.DeclareView(load.Value(),{ContentViewId,ContentViewLayout,1,0});if(!view)return Result<void>::Failure(view.GetError());
        _name=std::filesystem::path(location.ProjectPath).stem().string();_asset=asset;_project=std::move(project);_view=std::move(view).Value();
        _acceptedResourceRevision=0;_acceptedResource={};_raw.reset();_source.reset();_acceptedRoot.reset();_pendingSavedSource.reset();_children.clear();_acceptedInputs.clear();_needsRebind=false;
        return Result<void>::Success();
    }
    Result<Source> ReadRaw(CommandRunContext& context){
        auto borrowed=context.BorrowView(_view);if(!borrowed)return Result<Source>::Failure(borrowed.GetError());
        auto lease=std::move(borrowed).Value();auto revision=lease.Revision();auto identity=lease.Identity();
        if(!revision || !identity)return Result<Source>::Failure(!revision?revision.GetError():identity.GetError());
        if(_raw && _acceptedResourceRevision==revision.Value() && identity.Value().Index==_acceptedResource.Index && identity.Value().Generation==_acceptedResource.Generation){
            auto released=lease.Release();return released?Result<Source>::Success(_raw):Result<Source>::Failure(released.GetError());
        }
        auto array=lease.Array<char>(ContentTextArray,ContentTextFormat);if(!array)return Result<Source>::Failure(array.GetError());
        auto count=array.Value().Count();if(!count || !count.Value() || count.Value()>MaxEncodedBytes)return Result<Source>::Failure("content.resource_extent","Invalid content resource view extent.");
        std::string bytes(count.Value(),'\0');auto copied=array.Value().CopyTo(std::span(bytes));if(!copied)return Result<Source>::Failure(copied.GetError());
        auto document=DecodeContentText(bytes);if(!document)return Result<Source>::Failure(document.GetError());
        auto dependencies=ValidateAssetReferences(_project,document.Value());if(!dependencies)return Result<Source>::Failure(dependencies.GetError());
        auto released=lease.Release();if(!released)return Result<Source>::Failure(released.GetError());
        auto canonical=EncodeContentText(document.Value());if(!canonical)return Result<Source>::Failure(canonical.GetError());
        auto source=std::make_shared<ContentSource>();source->Asset=_asset;source->Name=_name;source->Revision=MakeTypeId(canonical.Value());if(!source->Revision)source->Revision=1;source->Document=std::move(document).Value();
        _acceptedResourceRevision=revision.Value();_acceptedResource=identity.Value();_raw=source;return Result<Source>::Success(_raw);
    }
    ContentResourceBinding* Child(AssetReference asset)const noexcept{
        const auto found=std::find_if(_children.begin(),_children.end(),[&](const auto& value){return value->_asset==asset;});return found==_children.end()?nullptr:found->get();
    }
public:
    ContentResourceBinding()=default;
    ContentResourceBinding(const ContentResourceBinding&)=delete;
    ContentResourceBinding(ContentResourceBinding&&)=default;
    ContentResourceBinding& operator=(ContentResourceBinding&&)=default;
    Result<void> Bind(CommandBindContext& context,project::AuthoringAccess project,AssetReference asset){
        auto bound=BindOne(context,project,asset);if(!bound)return bound;
        auto root=ReadContentSource(project,asset);if(!root)return Result<void>::Failure(root.GetError());
        if(root.Value().Source->Document.References.empty())return Result<void>::Success();
        auto composed=PrepareContentComposition(project,asset,root.Value().Source->Document);if(!composed)return Result<void>::Failure(composed.GetError());
        for(const auto& dependency:composed.Value().Value.Dependencies)if(dependency.Asset!=asset){
            auto child=std::make_unique<ContentResourceBinding>();auto declared=child->BindOne(context,project,dependency.Asset);if(!declared)return declared;_children.push_back(std::move(child));
        }
        return Result<void>::Success();
    }
    Result<Source> Candidate(CommandRunContext& context){
        _needsRebind=false;auto raw=ReadRaw(context);if(!raw)return raw;
        bool changed=!_source || _acceptedRoot!=raw.Value();
        if(changed && _source && _source->Composition){_needsRebind=true;return Result<Source>::Failure("content.source_bindings_changed","Composed content changed; refresh its original World bindings before adopting the new members.");}
        if(!changed)for(const auto& accepted:_acceptedInputs){
            auto* child=Child(accepted.first);
            if(!child){_needsRebind=true;return Result<Source>::Failure("content.source_bindings_changed","Nested content resources changed; the current World is retained while its bindings refresh.");}
            auto current=child->ReadRaw(context);if(!current)return current;
            if(current.Value()!=accepted.second){_needsRebind=true;return Result<Source>::Failure("content.source_bindings_changed","A nested source changed; the original World needs its prepared resource bindings refreshed.");}
        }
        if(changed){
            Source candidate;std::vector<std::pair<AssetReference,Source>> inputs;
            if(raw.Value()->Document.References.empty())candidate=raw.Value();
            else{
                auto composed=ComposeContent(_asset,raw.Value()->Document,[&](AssetReference asset)->Result<ContentDocument>{
                    auto* child=Child(asset);if(!child){_needsRebind=true;return Result<ContentDocument>::Failure("content.source_bindings_changed","A new nested source requires the original World resource binding refresh.");}
                    auto value=child->ReadRaw(context);if(!value)return Result<ContentDocument>::Failure(value.GetError());
                    const auto accepted=std::find_if(_acceptedInputs.begin(),_acceptedInputs.end(),[&](const auto& input){return input.first==asset;});
                    if(_source && accepted!=_acceptedInputs.end() && accepted->second!=value.Value()){_needsRebind=true;return Result<ContentDocument>::Failure("content.source_bindings_changed","A changed nested source needs its original World resource bindings refreshed.");}
                    inputs.emplace_back(asset,value.Value());return Result<ContentDocument>::Success(value.Value()->Document);
                });
                if(!composed)return Result<Source>::Failure(composed.GetError());candidate=MakeComposedSource(*raw.Value(),std::move(composed).Value());
            }
            _source=std::move(candidate);_acceptedRoot=raw.Value();_acceptedInputs=std::move(inputs);
        }
        return EffectiveSource();
    }
    bool NeedsRebind()const noexcept{return _needsRebind;}
    void AdoptSavedSource(Source source)noexcept{if(source && source->Asset==_asset)_pendingSavedSource=std::move(source);}
    const AssetReference& Asset()const noexcept{return _asset;}
private:
    Result<Source> EffectiveSource(){
        if(_pendingSavedSource){
            if(_source && _source->Revision==_pendingSavedSource->Revision)_pendingSavedSource.reset();
            else{
                auto current=ReadContentSource(_project,_asset);if(!current)return Result<Source>::Failure(current.GetError());
                auto revision=current.Value().Source->Revision;
                if(!current.Value().Source->Document.References.empty()){
                    auto composed=PrepareContentComposition(_project,_asset,current.Value().Source->Document);if(!composed)return Result<Source>::Failure(composed.GetError());revision=composed.Value().Value.Revision;
                }
                if(_source && revision==_source->Revision)_pendingSavedSource.reset();
            }
        }
        return Result<Source>::Success(_pendingSavedSource?_pendingSavedSource:_source);
    }
};
struct WorldContentBinding final {
    project::AuthoringBinding Project;
    WorldContentDocument Document;
    std::string Path;
    std::vector<ContentResourceBinding> Sources;
    std::vector<std::size_t> SourceIndices;
    AssetId WorldAsset{};
    std::vector<TypeId> Ports;
    std::optional<project::WorldDocument> Definition;
    Result<void> Bind(CommandBindContext& context){
        auto project=Project.Bind(context);if(!project)return project;
        auto path=Project.WorldPath(context,context.Get<WorldContext>().GetWorld());if(!path)return Result<void>::Failure(path.GetError());Path=std::move(path).Value();
        auto file=ObservedFile::Read(Project.Access(),Path);if(!file)return Result<void>::Failure(file.GetError());
        auto definition=project::ParseWorldDocument(file.Value().Bytes);if(!definition)return Result<void>::Failure(definition.GetError());
        Definition=definition.Value();
        if(const auto* edges=scene_document::content_json::Array(definition.Value().Object,"commandPortDependencies"))for(const auto& edge:*edges)
            for(const auto name:{"firstPort","secondPort"})if(const auto* value=json::Find(*edge.AsObject(),name);value && value->AsString())Ports.push_back(MakeTypeId(*value->AsString()));
        std::sort(Ports.begin(),Ports.end());Ports.erase(std::unique(Ports.begin(),Ports.end()),Ports.end());
        auto content=DecodeWorldContent(definition.Value());if(!content)return Result<void>::Failure(content.GetError());Document=std::move(content).Value();
        auto dependencies=ValidateAssetReferences(Project.Access(),Document.Loose);if(!dependencies)return dependencies;
        auto metadata=ObservedFile::Read(Project.Access(),Path+".tyemeta");if(!metadata)return Result<void>::Failure(metadata.GetError());
        auto identity=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!identity)return Result<void>::Failure(identity.GetError());WorldAsset={identity.Value().High,identity.Value().Low};
        std::map<std::pair<std::uint64_t,std::uint64_t>,std::size_t> unique;
        Sources.reserve(Document.Instances.size());
        for(const auto& instance:Document.Instances){const auto [found,inserted]=unique.emplace(IdKey(instance.Asset.Asset),Sources.size());
            if(inserted){Sources.emplace_back();auto bound=Sources.back().Bind(context,Project.Access(),instance.Asset);if(!bound)return bound;}
            SourceIndices.push_back(found->second);
        }
        return Result<void>::Success();
    }
    Result<void> SaveWorld(){return SaveWorld(Project.Access());}
    Result<void> SaveWorld(project::AuthoringAccess access,std::span<const project::abi::AuthorFileChange> files={}){
        if(!Definition)return Result<void>::Failure("content.world_unbound","World author definition is not bound.");
        auto dependencies=ValidateAssetReferences(access,Document.Loose);if(!dependencies)return dependencies;
        auto bytes=EncodeWorldContent(*Definition,Document);if(!bytes)return Result<void>::Failure(bytes.GetError());
        auto nextDefinition=project::ParseWorldDocument(bytes.Value());if(!nextDefinition)return Result<void>::Failure(nextDefinition.GetError());
        auto file=ObservedFile::Read(access,Path);if(!file)return Result<void>::Failure(file.GetError());
        auto current=project::ParseWorldDocument(file.Value().Bytes);if(!current)return Result<void>::Failure(current.GetError());
        auto expectedContent=DecodeWorldContent(*Definition);if(!expectedContent)return Result<void>::Failure(expectedContent.GetError());
        auto expected=EncodeWorldContent(*Definition,expectedContent.Value());
        auto actualContent=DecodeWorldContent(current.Value());if(!actualContent)return Result<void>::Failure(actualContent.GetError());
        auto actual=EncodeWorldContent(current.Value(),actualContent.Value());
        if(!expected || !actual || expected.Value()!=actual.Value())return Result<void>::Failure("content.world_conflict","World source changed externally; reload it before saving instance edits.");
        if(files.empty()){
            auto prepared=file.Value().Prepare(bytes.Value());if(!prepared)return prepared;
            auto committed=file.Value().Commit();if(!committed)return Result<void>::Failure(committed.GetError());
            if(committed.Value().Status!=project::abi::AuthorFileWriteStatus::Committed)return Result<void>::Failure("content.world_not_saved","World file save did not commit; current instance values remain unsaved.");
        }else {
            if(files.size()>3)return Result<void>::Failure("content.file_batch_capacity","World author save exceeds its original file batch capacity.");
            std::array<project::abi::AuthorFileChange,4> batch{};std::copy(files.begin(),files.end(),batch.begin());
            batch[files.size()]={file.Value().Observation(),project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(bytes.Value().data()),bytes.Value().size()};
            auto committed=ApplyAuthorFiles(access,std::span(batch).first(files.size()+1));if(!committed)return committed;
        }
        // All parsing/allocation precedes file publication. Once saved, adopt
        // the prepared observation without another recoverable failure point.
        Definition->Object.swap(nextDefinition.Value().Object);return Result<void>::Success();
    }
};
} // namespace tye::scene_content
