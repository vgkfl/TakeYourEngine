#pragma once
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentOverrides.hpp>
#include <memory>

namespace tye::scene_document {
namespace prefab_composition_detail {
struct StackPop final {std::vector<AssetId>& Stack;~StackPop(){Stack.pop_back();}};
}
struct ComposedMemberOrigin final {
    AuthoredId Member{};
    AssetReference Source;
    AuthoredId SourceMember{};
    std::vector<AuthoredId> InstancePath;
    // Member identities in each containing domain, from this root to source.
    std::vector<AuthoredId> RelativeMembers;
};
struct ComposedSourceDependency final {
    AssetReference Asset;
    std::uint64_t Revision=0;
    std::shared_ptr<const ContentDocument> Document;
};
struct ComposedContent final {
    ContentDocument Document;
    std::uint64_t Revision=0;
    std::vector<ComposedMemberOrigin> Origins;
    std::vector<ComposedSourceDependency> Dependencies;
};
inline Result<void> ValidateComposedOverrides(const ComposedContent& content,std::span<const ComponentOverride> overrides){
    const auto origin=[&](AuthoredId member)->const ComposedMemberOrigin*{for(const auto& value:content.Origins)if(value.Member==member)return &value;return nullptr;};
    for(const auto& value:overrides){const auto* owner=origin(value.Entity);if(!owner)return Result<void>::Failure("content.override_origin_missing","A nested override omitted its original source member.");
        for(const auto& field:value.Record.Fields){const AuthoredId* reference=nullptr;
            if(const auto* item=std::get_if<EntityReference>(&field.Value))reference=&item->Entity;
            if(const auto* item=std::get_if<ComponentReference>(&field.Value))reference=&item->Entity;
            if(!reference || !reference->IsValid())continue;
            const auto* target=origin(*reference);
            if(!target || target->Source!=owner->Source || target->InstancePath!=owner->InstancePath)return Result<void>::Failure("content.override_reference_domain","A nested component override cannot reference another original content domain.");
        }
    }
    return Result<void>::Success();
}
inline AuthoredId ComposedMemberId(AuthoredId instance,AuthoredId member)noexcept{
    const auto lane=[&](std::uint64_t seed){for(const auto value:{instance.High,instance.Low,member.High,member.Low})for(unsigned shift=0;shift<64;shift+=8){seed^=(value>>shift)&255;seed*=1099511628211ull;}return seed;};
    return {lane(MakeTypeId("tye.prefab.member.namespace.high.v1")),lane(MakeTypeId("tye.prefab.member.namespace.low.v1"))};
}
// Preparation helper only. The caller provides documents from its original
// file/resource owner and retains those observations until adoption or abort.
// This function owns no registry, IO, ECS entities or execution declarations.
template<class ReadSource>Result<ComposedContent> ComposeContent(AssetReference root,const ContentDocument& document,ReadSource&& read){
    using Output=Result<ComposedContent>;
    if(!root.Asset.IsValid() || !root.Subresource.empty())return Output::Failure("content.composition_root_invalid","Content composition requires one complete root asset identity.");
    struct Cached {std::shared_ptr<const ContentDocument> Document;std::uint64_t Revision;};
    std::map<decltype(IdKey(root.Asset)),Cached> cache;
    std::vector<AssetId> stack;std::size_t references=0,retainedBytes=0;
    const auto remember=[&](ContentDocument value)->Result<Cached>{
        auto encoded=EncodeContentText(value);if(!encoded)return Result<Cached>::Failure(encoded.GetError());
        if(encoded.Value().size()>MaxEncodedBytes-retainedBytes)return Result<Cached>::Failure("content.prefab_source_capacity","The complete Prefab source closure exceeds its bounded retained text capacity.");retainedBytes+=encoded.Value().size();
        const auto revision=MakeTypeId(encoded.Value());return Result<Cached>::Success({std::make_shared<const ContentDocument>(std::move(value)),revision?revision:1});
    };
    auto first=remember(document);if(!first)return Output::Failure(first.GetError());cache.emplace(IdKey(root.Asset),std::move(first).Value());
    const auto compose=[&](auto&& self,AssetReference asset,DocumentKind expected)->Output{
        if(std::find(stack.begin(),stack.end(),asset.Asset)!=stack.end())return Output::Failure("content.prefab_cycle","A nested content reference forms a direct or indirect source cycle.");
        if(stack.size()>=MaxPrefabDepth)return Output::Failure("content.prefab_depth","Nested Prefab composition exceeds its bounded depth.");
        auto found=cache.find(IdKey(asset.Asset));
        if(found==cache.end()){
            if(cache.size()>=MaxPrefabReferences+1)return Output::Failure("content.prefab_dependency_capacity","Content composition exceeds its distinct source capacity.");
            auto loaded=read(asset);if(!loaded)return Output::Failure(loaded.GetError());
            auto value=remember(std::move(loaded).Value());if(!value)return Output::Failure(value.GetError());found=cache.emplace(IdKey(asset.Asset),std::move(value).Value()).first;
        }
        const auto& source=*found->second.Document;
        if(source.Kind!=expected)return Output::Failure("content.prefab_source_kind","A nested content source differs from its declared kind.");
        stack.push_back(asset.Asset);prefab_composition_detail::StackPop pop{stack};
        ComposedContent result;result.Document=source;result.Document.References.clear();
        std::set<decltype(IdKey(root.Asset))> used;
        for(const auto& entity:source.Entities){used.insert(IdKey(entity.Id));result.Origins.push_back({entity.Id,asset,entity.Id,{}, {entity.Id}});}
        std::map<decltype(IdKey(root.Asset)),ComposedSourceDependency> dependencies;
        dependencies.emplace(IdKey(asset.Asset),ComposedSourceDependency{asset,found->second.Revision,found->second.Document});
        for(const auto& instance:source.References){
            if(++references>MaxPrefabReferences)return Output::Failure("content.prefab_instance_capacity","The complete expanded content exceeds its nested instance capacity.");
            auto child=self(self,instance.Asset,instance.Kind);if(!child)return child;
            auto references=ValidateComposedOverrides(child.Value(),instance.Overrides);if(!references)return Output::Failure(references.GetError());
            auto effective=EffectiveContent(child.Value().Document,instance.Overrides);if(!effective)return Output::Failure(effective.GetError());
            if(effective.Value().Entities.size()>MaxNodes-result.Document.Entities.size())return Output::Failure("content.prefab_member_capacity","The complete expanded content exceeds its member capacity.");
            std::map<decltype(IdKey(root.Asset)),AuthoredId> mapping;
            for(const auto& entity:effective.Value().Entities){const auto id=ComposedMemberId(instance.Id,entity.Id);
                if(!id.IsValid() || !used.insert(IdKey(id)).second)return Output::Failure("content.prefab_member_collision","A derived Prefab member identity collides with another author member.");mapping.emplace(IdKey(entity.Id),id);}
            auto remapped=RemapContent(effective.Value(),mapping);if(!remapped)return Output::Failure(remapped.GetError());
            for(auto& entity:remapped.Value().Entities)result.Document.Entities.push_back(std::move(entity));
            for(auto& exemption:remapped.Value().Exemptions)result.Document.Exemptions.push_back(exemption);
            auto bounded=ValidateContent(result.Document);if(!bounded)return Output::Failure(bounded.GetError());
            for(auto& origin:child.Value().Origins){origin.Member=mapping.at(IdKey(origin.Member));origin.InstancePath.insert(origin.InstancePath.begin(),instance.Id);origin.RelativeMembers.insert(origin.RelativeMembers.begin(),origin.Member);result.Origins.push_back(std::move(origin));}
            for(auto& dependency:child.Value().Dependencies)dependencies.try_emplace(IdKey(dependency.Asset.Asset),std::move(dependency));
        }
        CanonicalizeContent(result.Document);auto valid=ValidateContent(result.Document);if(!valid)return Output::Failure(valid.GetError());
        auto encoded=EncodeContentText(result.Document);if(!encoded)return Output::Failure(encoded.GetError());result.Revision=MakeTypeId(encoded.Value());
        for(auto& [key,value]:dependencies){(void)key;for(const auto word:{value.Asset.Asset.High,value.Asset.Asset.Low,value.Revision})for(unsigned shift=0;shift<64;shift+=8){result.Revision^=(word>>shift)&255;result.Revision*=1099511628211ull;}result.Dependencies.push_back(std::move(value));}
        if(!result.Revision)result.Revision=1;return Output::Success(std::move(result));
    };
    return compose(compose,root,document.Kind);
}
}
