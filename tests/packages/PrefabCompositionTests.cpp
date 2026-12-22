#include <SceneDocument/include/Support/tye/scene_document/PrefabComposition.hpp>
#include <iostream>
#include <stdexcept>

using namespace tye;using namespace tye::scene_document;
namespace {
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
ContentDocument Leaf(){ContentDocument document;document.Kind=Prefab;document.Primary={1,1};
    document.Entities={{{1,1},{},"Main",{{42,1,99,RecordKind::Component,true,{{1,.25f},{2,EntityReference{{1,2}}},{3,ComponentReference{{1,1},42}}}}}},{{1,2},{1,1},"Extra",{}}};document.Exemptions={{{1,1},42}};return document;}
}
int main(){try{
    const AssetReference root{{10,1},{}},leaf{{10,2},{}},middle{{10,3},{}};std::map<decltype(IdKey(root.Asset)),ContentDocument> files;
    files.emplace(IdKey(leaf.Asset),Leaf());ContentDocument scene;scene.Entities.push_back({{9,1},{},"Local",{}});scene.References={{{4,1},leaf,{}},{{4,2},leaf,{}}};
    const auto before=EncodeContentText(scene);Check(bool(before),"nested Scene did not encode its explicit references");auto decoded=DecodeContentText(before.Value());Check(decoded && decoded.Value()==scene,"nested Scene text lost its references or explicit instance identities");
    unsigned reads=0;auto read=[&](AssetReference asset)->Result<ContentDocument>{++reads;const auto found=files.find(IdKey(asset.Asset));return found==files.end()?Result<ContentDocument>::Failure("fixture.source_missing","The requested original source is missing."):Result<ContentDocument>::Success(found->second);};
    auto composed=ComposeContent(root,scene,read);Check(composed && reads==1 && composed.Value().Document.References.empty() && composed.Value().Document.Entities.size()==5 && composed.Value().Origins.size()==5 && composed.Value().Dependencies.size()==2,"repeated Prefab composition did not retain bounded shared source reads and independent members");
    const auto one=ComposedMemberId({4,1},{1,1}),two=ComposedMemberId({4,2},{1,1});Check(one!=two && one!=AuthoredId{1,1} && FindEntity(composed.Value().Document,one) && FindEntity(composed.Value().Document,two),"repeated Prefab instances reused a member identity");
    const auto& first=*FindEntity(composed.Value().Document,one);Check(std::get<EntityReference>(first.Records[0].Fields[1].Value).Entity==ComposedMemberId({4,1},{1,2}) && FindEntity(composed.Value().Document,ComposedMemberId({4,1},{1,2}))->Parent==one,"Prefab internal references or parenting crossed the other instance domain");
    auto override=files.at(IdKey(leaf.Asset)).Entities[0].Records[0];override.Fields[0].Value=.75f;scene.References[0].Overrides={{{1,1},override}};
    auto changed=ComposeContent(root,scene,read);Check(changed && std::get<float>(FindEntity(changed.Value().Document,one)->Records[0].Fields[0].Value)==.75f && std::get<float>(FindEntity(changed.Value().Document,two)->Records[0].Fields[0].Value)==.25f && changed.Value().Revision!=composed.Value().Revision,"nested component override changed another instance or retained the old source revision");
    auto text=EncodeContentText(scene);Check(text && DecodeContentText(text.Value()).Value()==scene,"nested component overrides did not retain their portable shape/value");
    std::reverse(scene.References.begin(),scene.References.end());auto reordered=ComposeContent(root,scene,read);Check(reordered && reordered.Value().Revision==changed.Value().Revision && reordered.Value().Document==changed.Value().Document,"equivalent source order changed the canonical composed revision");
    files.at(IdKey(leaf.Asset)).Exemptions.clear();Check(!ComposeContent(root,scene,read),"nested source removal of a used exemption silently discarded its override");files.at(IdKey(leaf.Asset))=Leaf();
    ContentDocument nesting;nesting.Kind=Prefab;nesting.Primary={8,1};nesting.Entities={{{8,1},{},"Wrapper",{}}};nesting.References={{{7,1},leaf,{}}};files.emplace(IdKey(middle.Asset),nesting);
    ContentDocument outer;outer.References={{{6,1},middle,{}}};auto deep=ComposeContent(root,outer,read);Check(deep && deep.Value().Document.Entities.size()==3 && deep.Value().Dependencies.size()==3,"nested Prefab source closure lost members or source versions");
    const auto member=ComposedMemberId({6,1},ComposedMemberId({7,1},{1,1}));const auto origin=std::find_if(deep.Value().Origins.begin(),deep.Value().Origins.end(),[&](const auto& row){return row.Member==member;});
    Check(origin!=deep.Value().Origins.end() && origin->Source==leaf && origin->SourceMember==AuthoredId{1,1} && origin->InstancePath==std::vector<AuthoredId>{{6,1},{7,1}} && origin->RelativeMembers==std::vector<AuthoredId>{member,ComposedMemberId({7,1},{1,1}),{1,1}},"composition lost the original leaf/member provenance needed for linked author actions");
    auto repeated=nesting;repeated.References.push_back({{7,2},leaf,{}});files.at(IdKey(middle.Asset))=repeated;
    auto repeatedContent=ComposeContent(middle,repeated,read);Check(bool(repeatedContent),"prepare nested override reference-domain fixture");
    auto crossRecord=FindEntity(repeatedContent.Value().Document,ComposedMemberId({7,1},{1,1}))->Records[0];crossRecord.Fields[1].Value=EntityReference{ComposedMemberId({7,2},{1,2})};
    auto crossDomain=outer;crossDomain.References[0].Overrides={{{ComposedMemberId({7,1},{1,1})},crossRecord}};
    auto crossResult=ComposeContent(root,crossDomain,read);Check(!crossResult && crossResult.GetError().Code()=="content.override_reference_domain","a nested component override referenced another repeated Prefab domain");
    crossDomain.References[0].Overrides[0].Record.Fields[1].Value=EntityReference{ComposedMemberId({7,1},{1,2})};Check(bool(ComposeContent(root,crossDomain,read)),"same-original-domain nested entity reference was rejected");
    crossDomain.References[0].Overrides[0].Record.Fields[2].Value=ComponentReference{ComposedMemberId({7,2},{1,1}),42};crossResult=ComposeContent(root,crossDomain,read);Check(!crossResult && crossResult.GetError().Code()=="content.override_reference_domain","a nested component handle referenced another repeated Prefab domain");
    crossDomain.References[0].Overrides[0].Record.Fields[2].Value=ComponentReference{ComposedMemberId({7,1},{1,1}),42};Check(bool(ComposeContent(root,crossDomain,read)),"same-original-domain nested component handle was rejected");files.at(IdKey(middle.Asset))=nesting;
    files.at(IdKey(leaf.Asset)).References={{{5,1},middle,{}}};auto cycle=ComposeContent(root,outer,read);Check(!cycle && cycle.GetError().Code()=="content.prefab_cycle","indirect Prefab cycle was accepted");files.at(IdKey(leaf.Asset))=Leaf();
    files.at(IdKey(leaf.Asset)).Kind=Scene;files.at(IdKey(leaf.Asset)).Primary={};Check(!ComposeContent(root,outer,read),"nested content silently accepted a Scene source as a Prefab");files.at(IdKey(leaf.Asset))=Leaf();
    auto missing=outer;missing.References[0].Asset.Asset={99,99};Check(!ComposeContent(root,missing,read) && EncodeContentText(scene).Value()==text.Value(),"missing nested source modified an original source draft");
    auto collision=outer;collision.Entities.push_back({member,{},"Conflicting local identity",{}});auto denied=ComposeContent(root,collision,read);Check(!denied && denied.GetError().Code()=="content.prefab_member_collision","derived member identity collision was accepted");
    ContentDocument deepRoot;deepRoot.References={{{1,9},{{20,1},{}},{}}};
    for(std::uint64_t level=1;level<=MaxPrefabDepth;++level){auto source=Leaf();if(level<MaxPrefabDepth)source.References={{{2,9},{{20,level+1},{}},{}}};files.emplace(IdKey(AssetId{20,level}),std::move(source));}
    auto depth=ComposeContent(root,deepRoot,read);Check(!depth && depth.GetError().Code()=="content.prefab_depth","unbounded nested source depth was accepted");
    auto broad=nesting;broad.References.clear();for(std::uint64_t i=0;i<MaxPrefabReferences;++i)broad.References.push_back({{30,i+1},leaf,{}});files.insert_or_assign(IdKey(middle.Asset),broad);
    auto capacity=ComposeContent(root,outer,read);Check(!capacity && capacity.GetError().Code()=="content.prefab_instance_capacity","the complete nested expansion exceeded its global instance capacity");
    std::cout<<"Prefab composition: stable explicit routes, typed overrides, independent internal references, canonical source closure, original provenance, missing/kind/cycle/collision refusal=ok\n";
    return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
