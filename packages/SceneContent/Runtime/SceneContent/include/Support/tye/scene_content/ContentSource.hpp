#pragma once
#include <SceneDocument/include/Support/tye/scene_document/ContentDocument.hpp>
#include <SceneDocument/include/Support/tye/scene_document/PrefabComposition.hpp>
#include <cstddef>

namespace tye::scene_content {
using namespace scene_document;
inline constexpr std::size_t MaxInstances=128;
struct ContentSource final {
    AssetReference Asset;
    std::uint64_t Revision=0;
    ContentDocument Document;
    std::string Name; // Copied presentation metadata, outside the persistent document/revision.
    std::shared_ptr<const ComposedContent> Composition;
};
inline const ContentDocument& AuthoredContent(const ContentSource& source)noexcept{
    if(source.Composition)for(const auto& dependency:source.Composition->Dependencies)if(dependency.Asset==source.Asset && dependency.Document)return *dependency.Document;
    return source.Document;
}
inline std::uint64_t ContentDependencyRevision(const ContentSource& source,AssetId asset)noexcept{
    if(source.Composition){for(const auto& dependency:source.Composition->Dependencies)if(dependency.Asset.Asset==asset)return dependency.Revision;return 0;}
    return source.Asset.Asset==asset?source.Revision:0;
}
inline std::shared_ptr<const ContentSource> MakeComposedSource(const ContentSource& original,ComposedContent value){
    auto source=std::make_shared<ContentSource>();source->Asset=original.Asset;source->Name=original.Name;source->Revision=value.Revision;source->Document=value.Document;
    source->Composition=std::make_shared<const ComposedContent>(std::move(value));return source;
}
inline const ComposedMemberOrigin* FindSourceOrigin(const ContentSource& source,AuthoredId member)noexcept{
    if(source.Composition)for(const auto& origin:source.Composition->Origins)if(origin.Member==member)return &origin;
    return nullptr;
}
inline const ContentDocument* FindSourceDocument(const ContentSource& source,AssetReference asset)noexcept{
    if(source.Composition){for(const auto& input:source.Composition->Dependencies)if(input.Asset==asset)return input.Document.get();return nullptr;}
    return source.Asset==asset?&source.Document:nullptr;
}
// Author-time projection only. Persistent references are mapped back through
// the selected instance path; another repeated Prefab remains a different domain.
inline Result<std::shared_ptr<const ContentSource>> EditOriginComponent(const ContentSource& source,AuthoredId member,ContentRecord record,bool exempt){
    using Output=Result<std::shared_ptr<const ContentSource>>;
    const auto* origin=FindSourceOrigin(source,member);const auto asset=origin?origin->Source:source.Asset;const auto local=origin?origin->SourceMember:member;
    const auto* input=FindSourceDocument(source,asset);if(!input)return Output::Failure("content.source_origin_missing","The selected member omitted its original source document.");
    auto document=*input;auto entity=std::find_if(document.Entities.begin(),document.Entities.end(),[&](const auto& value){return value.Id==local;});
    if(entity==document.Entities.end())return Output::Failure("content.source_origin_missing","The selected member is absent from its original source.");
    auto target=std::find_if(entity->Records.begin(),entity->Records.end(),[&](const auto& value){return value.Type==record.Type;});
    if(target==entity->Records.end() || !SameRecordShape(*target,record))return Output::Failure("content.source_origin_component","The selected component differs from its original source contract.");
    if(exempt){if(!IsExempt(document,local,record.Type))document.Exemptions.push_back({local,record.Type});}
    else{
        for(auto& field:record.Fields){AuthoredId* reference=nullptr;
            if(auto* value=std::get_if<EntityReference>(&field.Value))reference=&value->Entity;
            if(auto* value=std::get_if<ComponentReference>(&field.Value))reference=&value->Entity;
            if(!reference || !reference->IsValid() || !origin)continue;
            const auto* referenced=FindSourceOrigin(source,*reference);
            if(!referenced || referenced->Source!=asset || referenced->InstancePath!=origin->InstancePath)return Output::Failure("content.source_reference_domain","Applying a component cannot introduce a reference to another content domain.");
            *reference=referenced->SourceMember;
        }
        *target=std::move(record);
    }
    auto encoded=EncodeContentText(document);if(!encoded)return Output::Failure(encoded.GetError());
    if(!source.Composition){auto next=std::make_shared<ContentSource>(source);next->Document=std::move(document);next->Revision=MakeTypeId(encoded.Value());if(!next->Revision)next->Revision=1;return Output::Success(std::move(next));}
    const auto& root=asset==source.Asset?document:AuthoredContent(source);
    auto composed=ComposeContent(source.Asset,root,[&](AssetReference dependency)->Result<ContentDocument>{
        if(dependency==asset)return Result<ContentDocument>::Success(document);
        const auto* value=FindSourceDocument(source,dependency);return value?Result<ContentDocument>::Success(*value):Result<ContentDocument>::Failure("content.source_origin_missing","The original source closure omitted a required input.");
    });
    return composed?Output::Success(MakeComposedSource(source,std::move(composed).Value())):Output::Failure(composed.GetError());
}
} // namespace tye::scene_content
