#pragma once
#include <SceneContent/include/Support/tye/scene_content/SceneRuntime.hpp>

namespace tye::scene_content {
struct SourceClosureProjection final {
    AssetReference Changed;
    std::uint64_t ExpectedRevision=0;
    std::shared_ptr<const ContentSource> Edited;
    std::vector<SourceReplacement> Roots;
};
// One immutable projection for all affected original root sources. The caller
// supplies source documents through its existing issuing preparation owner.
template<class ReadSource>Result<SourceClosureProjection> ProjectSourceClosure(std::span<const Instance> instances,
    AssetReference changed,const ContentDocument& candidate,ReadSource&& read){
    using Output=Result<SourceClosureProjection>;auto valid=ValidateContent(candidate);if(!valid)return Output::Failure(valid.GetError());
    if(!changed.Asset.IsValid() || !changed.Subresource.empty())return Output::Failure("content.source_projection_identity","A source projection needs its complete original source identity.");
    SourceClosureProjection result;result.Changed=changed;std::map<decltype(IdKey(changed.Asset)),std::shared_ptr<const ContentSource>> roots;
    for(const auto& instance:instances)if(!instance.WorldOwned && instance.Source){const auto revision=ContentDependencyRevision(*instance.Source,changed.Asset);if(!revision)continue;
        if(result.ExpectedRevision && result.ExpectedRevision!=revision)return Output::Failure("content.source_versions_pending","Wait for the original nested source revisions to settle before publishing another update.");
        result.ExpectedRevision=revision;roots.try_emplace(IdKey(instance.Source->Asset.Asset),instance.Source);
    }
    if(roots.empty())return Output::Failure("content.source_unused","No original content instance uses the selected source.");
    auto encoded=EncodeContentText(candidate);if(!encoded)return Output::Failure(encoded.GetError());auto edited=std::make_shared<ContentSource>();edited->Asset=changed;edited->Revision=MakeTypeId(encoded.Value());if(!edited->Revision)edited->Revision=1;edited->Document=candidate;result.Edited=edited;
    std::map<decltype(IdKey(changed.Asset)),ContentDocument> inputs;std::size_t inputBytes=0,projectedBytes=0;
    for(const auto& [key,original]:roots){(void)key;
        const auto load=[&](AssetReference asset)->Result<ContentDocument>{
            if(asset==changed)return Result<ContentDocument>::Success(candidate);
            auto found=inputs.find(IdKey(asset.Asset));
            if(found==inputs.end()){
                auto document=read(asset,ContentDependencyRevision(*original,asset.Asset));if(!document)return document;
                auto bytes=EncodeContentText(document.Value());if(!bytes)return Result<ContentDocument>::Failure(bytes.GetError());
                if(bytes.Value().size()>MaxEncodedBytes-inputBytes)return Result<ContentDocument>::Failure("content.source_projection_capacity","The source projection input closure exceeds its bounded text capacity.");inputBytes+=bytes.Value().size();found=inputs.emplace(IdKey(asset.Asset),std::move(document).Value()).first;
            }
            const ContentDocument* expected=nullptr;
            if(original->Composition){for(const auto& dependency:original->Composition->Dependencies)if(dependency.Asset==asset)expected=dependency.Document.get();}
            else if(original->Asset==asset)expected=&original->Document;
            if(expected && *expected!=found->second)return Result<ContentDocument>::Failure("content.source_dependency_stale","An unchanged source input differs from its original live snapshot; retain the source draft and settle that update first.");
            return Result<ContentDocument>::Success(found->second);
        };
        ContentDocument root;
        if(original->Asset==changed){root=candidate;edited->Name=original->Name;}
        else{auto current=load(original->Asset);if(!current)return Output::Failure(current.GetError());root=std::move(current).Value();}
        std::shared_ptr<const ContentSource> replacement;
        if(root.References.empty()){
            if(original->Asset!=changed)return Output::Failure("content.source_projection_provenance","A dependent original root omitted its authored Prefab references.");
            if(encoded.Value().size()>MaxEncodedBytes-projectedBytes)return Output::Failure("content.source_projection_capacity","The affected root source projections exceed their shared text capacity.");projectedBytes+=encoded.Value().size();
            replacement=edited;
        }else{
            auto composed=ComposeContent(original->Asset,root,load);if(!composed)return Output::Failure(composed.GetError());
            auto bytes=EncodeContentText(composed.Value().Document);if(!bytes)return Output::Failure(bytes.GetError());
            if(bytes.Value().size()>MaxEncodedBytes-projectedBytes)return Output::Failure("content.source_projection_capacity","The affected root source projections exceed their shared text capacity.");projectedBytes+=bytes.Value().size();
            replacement=MakeComposedSource(*original,std::move(composed).Value());
        }
        result.Roots.push_back({std::move(replacement),original->Revision});
    }
    return Output::Success(std::move(result));
}
}
