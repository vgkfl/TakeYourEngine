#pragma once
#include <SceneContent/include/Support/tye/scene_content/WorldContentSession.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>

namespace tye::scene_content {
// Versioned, bounded handoff through the existing object lifecycle writer.
// Only author provenance and member identities cross code generations. Native
// component storage, script state, resource leases and GPU values stay owned by
// their original providers.
inline constexpr std::size_t MaxSessionStateBytes=32u*1024u*1024u;
namespace session_state {
using namespace scene_document::content_json;
inline Json U64(std::uint64_t value){return Json(std::to_string(value));}
inline bool ReadU64(const Json* value,std::uint64_t& output){return value && value->AsString() && Integer(*value->AsString(),output);}
inline Json Id(AuthoredId value){return Json(IdText(value));}
inline void Charge(std::size_t& bytes,std::size_t amount){
    if(amount>MaxSessionStateBytes-bytes)throw std::length_error("Content controller handoff exceeds its bounded state capacity.");bytes+=amount;
}
inline Json Document(const ContentDocument& value,std::size_t& bytes){
    auto text=EncodeContentText(value);if(!text)throw std::invalid_argument(std::string(text.GetError().Message()));
    Charge(bytes,text.Value().size());
    Json output(nullptr);std::string error;if(!json::Parser(text.Value()).Parse(output,error))throw std::invalid_argument(error);return output;
}
inline Result<ContentDocument> ReadDocument(const Json* value){
    if(!value)return Result<ContentDocument>::Failure("content.restore_invalid","Content handoff document is missing.");
    std::string text;json::AppendJson(text,*value);return DecodeContentText(text);
}
inline Result<void> Invalid(std::string_view message){return Result<void>::Failure("content.restore_invalid",message);}
inline Json WriteComposition(const ContentSource& source,std::size_t& retained){
    if(!source.Composition)return Json(nullptr);
    Json::Array inputs;Charge(retained,source.Composition->Dependencies.size()*128);
    for(const auto& dependency:source.Composition->Dependencies){if(!dependency.Document)throw std::invalid_argument("A composed source is missing an original input document.");
        inputs.emplace_back(Json::Object{{"asset",WriteValue(FieldValue(dependency.Asset))},{"revision",U64(dependency.Revision)},{"document",Document(*dependency.Document,retained)}});}
    return Json(std::move(inputs));
}
inline Result<void> ReadComposition(ContentSource& source,const Json* value){
    if(!value)return Invalid("Content handoff composition metadata is missing.");
    if(std::holds_alternative<std::nullptr_t>(value->Raw()))return source.Document.References.empty()?Result<void>::Success():Invalid("A native source contains unresolved Prefab references.");
    const auto* rows=value->AsArray();if(!rows || rows->empty() || rows->size()>MaxPrefabReferences+1)return Invalid("Invalid composed source input extent.");
    std::map<decltype(IdKey(source.Asset.Asset)),ContentDocument> documents;
    for(const auto& input:*rows){const auto* row=input.AsObject();FieldValue asset;std::uint64_t revision=0;
        if(!row || !json::Only(*row,{"asset","revision","document"}) || !Get(*row,"asset") || !ReadValue("asset",*Get(*row,"asset"),asset) || !ReadU64(Get(*row,"revision"),revision) || !revision)return Invalid("Invalid composed source input identity.");
        const auto reference=std::get<AssetReference>(asset);if(!reference.Asset.IsValid() || !reference.Subresource.empty())return Invalid("Composed handoff inputs require complete source identities.");
        auto document=ReadDocument(Get(*row,"document"));if(!document)return Result<void>::Failure(document.GetError());auto encoded=EncodeContentText(document.Value());if(!encoded)return Result<void>::Failure(encoded.GetError());
        const auto expected=MakeTypeId(encoded.Value());if(revision!=(expected?expected:1) || !documents.emplace(IdKey(reference.Asset),std::move(document).Value()).second)return Invalid("Composed source revision differs from its captured original document or repeats an identity.");
    }
    const auto root=documents.find(IdKey(source.Asset.Asset));if(root==documents.end())return Invalid("Composed source handoff omitted its original root document.");
    auto composed=ComposeContent(source.Asset,root->second,[&](AssetReference asset)->Result<ContentDocument>{const auto found=documents.find(IdKey(asset.Asset));return found==documents.end()?Result<ContentDocument>::Failure("content.restore_input_missing","A composed handoff references an uncaptured source."):Result<ContentDocument>::Success(found->second);});
    if(!composed)return Result<void>::Failure(composed.GetError());
    if(composed.Value().Dependencies.size()!=documents.size() || composed.Value().Revision!=source.Revision || composed.Value().Document!=source.Document)return Invalid("Composed source handoff differs from its original closed inputs or expanded member identities.");
    source.Composition=std::make_shared<const ComposedContent>(std::move(composed).Value());return Result<void>::Success();
}
inline Json WriteDomain(const std::optional<ContentDomainState>& state,std::size_t& retained){
    if(!state)return Json(nullptr);
    Json::Array overrides,mapping;
    for(const auto& entry:state->Overrides){auto value=WriteRecord(entry.Record);std::string text;json::AppendJson(text,value);Charge(retained,text.size()+80);
        overrides.emplace_back(Json::Object{{"entity",Id(entry.Entity)},{"record",std::move(value)}});}
    for(const auto& [local,author]:state->AuthorIds)mapping.emplace_back(Json::Object{{"local",Id({local.first,local.second})},{"author",Id(author)}});
    Charge(retained,state->AuthorIds.size()*96+512);
    return Json(Json::Object{{"asset",WriteValue(FieldValue(state->Source->Asset))},{"revision",U64(state->Source->Revision)},
        {"name",Json(state->Source->Name)},{"document",Document(state->Source->Document,retained)},{"composition",WriteComposition(*state->Source,retained)},
        {"overrides",Json(std::move(overrides))},{"worldOwned",Json(state->WorldOwned)},{"authorIds",Json(std::move(mapping))}});
}
inline Result<std::optional<ContentDomainState>> ReadDomain(const Json* value,std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports){
    using Output=Result<std::optional<ContentDomainState>>;
    if(!value)return Output::Failure("content.history_state_invalid","A history domain state is missing.");
    if(std::holds_alternative<std::nullptr_t>(value->Raw()))return Output::Success({});
    const auto* input=value->AsObject();auto source=std::make_shared<ContentSource>();FieldValue asset;ContentDomainState state;
    if(!input || !json::Only(*input,{"asset","revision","name","document","composition","overrides","worldOwned","authorIds"}) ||
        !ReadU64(Get(*input,"revision"),source->Revision) || !source->Revision || !Get(*input,"asset") || !ReadValue("asset",*Get(*input,"asset"),asset) ||
        !Name(*input,"name",source->Name) || !ValidContentText(source->Name,4096))return Output::Failure("content.history_state_invalid","Invalid history source identity.");
    source->Asset=std::get<AssetReference>(std::move(asset));
    if(!source->Asset.Asset.IsValid() || !source->Asset.Subresource.empty())return Output::Failure("content.history_state_invalid","History requires a complete content asset.");
    auto document=ReadDocument(Get(*input,"document"));if(!document)return Output::Failure(document.GetError());source->Document=std::move(document).Value();
    auto composition=ReadComposition(*source,Get(*input,"composition"));if(!composition)return Output::Failure(composition.GetError());state.Source=source;
    const auto* owned=Get(*input,"worldOwned");const auto* overrides=Array(*input,"overrides");const auto* mapping=Array(*input,"authorIds");
    if(!owned || !owned->AsBool() || !overrides || overrides->size()>MaxRecords || !mapping || mapping->size()>MaxNodes)return Output::Failure("content.history_state_invalid","Invalid history domain ownership or extent.");
    state.WorldOwned=*owned->AsBool();
    for(const auto& value:*overrides){const auto* row=value.AsObject();ComponentOverride entry;
        if(!row || !json::Only(*row,{"entity","record"}) || !ReadId(Get(*row,"entity"),entry.Entity) || !Get(*row,"record") || !ReadRecord(*Get(*row,"record"),entry.Record))return Output::Failure("content.history_state_invalid","Invalid history override.");state.Overrides.push_back(std::move(entry));}
    std::set<std::pair<std::uint64_t,std::uint64_t>> targets;
    for(const auto& value:*mapping){const auto* row=value.AsObject();AuthoredId local,author;
        if(!row || !json::Only(*row,{"local","author"}) || !ReadId(Get(*row,"local"),local) || !FindEntity(source->Document,local) ||
            !ReadId(Get(*row,"author"),author) || !author.IsValid() || !state.AuthorIds.emplace(IdKey(local),author).second || !targets.insert(IdKey(author)).second)
            return Output::Failure("content.history_state_invalid","Duplicate or invalid history author identity mapping.");}
    if((state.WorldOwned && !state.Overrides.empty()) || (!state.WorldOwned && !state.AuthorIds.empty()) ||
        (!state.AuthorIds.empty() && state.AuthorIds.size()!=source->Document.Entities.size()))return Output::Failure("content.history_state_invalid","History ownership and mapping disagree.");
    if(source->Composition){auto references=ValidateComposedOverrides(*source->Composition,state.Overrides);if(!references)return Output::Failure(references.GetError());}
    auto effective=EffectiveContent(source->Document,state.Overrides);if(!effective)return Output::Failure(effective.GetError());
    auto valid=ValidateContentTypes(effective.Value(),catalog,ports);if(!valid)return Output::Failure(valid.GetError());
    return Output::Success(std::move(state));
}
}
inline Result<std::string> CaptureContentSession(const WorldContentSession& session,WorldHandle world){
    using namespace session_state;using Output=Result<std::string>;
    if(!world.IsValid() || session.EditPlayBaseline || session.Dirty || session.SourceTicket.IsValid() || session.PendingInstance || !session.Edits.empty() ||
        session.RebindRequested || session.RestorePending || (session.Runtime && session.Runtime->HasPreparedAuthoring()))
        return Output::Failure("content.capture_busy","Finish the original content edit, save, rebind or restoration before replacing its controller.");
    try{
        Json::Array instances,routes,mappings;std::size_t retained=0;
        if(session.Runtime)for(const auto& instance:session.Runtime->Instances()){
            Charge(retained,instance.Members.size()*160+instance.Source->Name.size()+512);
            Json::Array members,overrides;
            for(const auto& member:instance.Members)members.emplace_back(Json::Object{
                {"local",Id(member.Local)},{"slot",Number(member.Entity.Slot)},{"generation",Number(member.Entity.Generation)},
                {"reference",Id({member.Reference.High,member.Reference.Low})}});
            for(const auto& entry:instance.Overrides){auto value=WriteRecord(entry.Record);std::string text;json::AppendJson(text,value);Charge(retained,text.size()+80);
                overrides.emplace_back(Json::Object{{"entity",Id(entry.Entity)},{"record",std::move(value)}});}
            instances.emplace_back(Json::Object{{"handle",U64(instance.Handle.Value)},{"worldOwned",Json(instance.WorldOwned)},
                {"asset",WriteValue(FieldValue(instance.Source->Asset))},{"revision",U64(instance.Source->Revision)},
                {"name",Json(instance.Source->Name)},{"document",Document(instance.Source->Document,retained)},{"composition",WriteComposition(*instance.Source,retained)},
                {"members",Json(std::move(members))},{"overrides",Json(std::move(overrides))}});
        }
        for(const auto& [id,handle]:session.LinkedRoutes)routes.emplace_back(Json::Object{{"id",Id({id.first,id.second})},{"instance",U64(handle.Value)}});
        for(const auto& [instance,entries]:session.WorldMappings){Json::Array values;
            for(const auto& [id,target]:entries)values.emplace_back(Json::Object{{"local",Id({id.first,id.second})},{"author",Id(target)}});
            mappings.emplace_back(Json::Object{{"instance",U64(instance)},{"values",Json(std::move(values))}});
        }
        const auto& receipt=session.LastInstance;
        if(receipt.State==ContentInstanceOperationState::Queued)return Output::Failure("content.capture_busy","The original instance operation has not exited.");
        Json::Object last{{"request",U64(receipt.Request)},{"instance",U64(receipt.Instance)},
            {"state",Number(static_cast<std::uint32_t>(receipt.State))},{"code",Json(std::string(receipt.Error.Code))},{"message",Json(std::string(receipt.Error.Message))},
            {"createdSlot",Number(receipt.CreatedEntity.Slot)},{"createdGeneration",Number(receipt.CreatedEntity.Generation)}};
        Json::Array edits;
        for(const auto& entry:session.History.Entries()){
            Json assetFiles(nullptr);if(entry->CreatedAsset){const auto& files=*entry->CreatedAsset;Charge(retained,files.Path.size()+files.Text.size()+files.Metadata.size());
                assetFiles=Json(Json::Object{{"asset",WriteValue(FieldValue(files.Asset))},{"path",Json(files.Path)},{"text",Json(files.Text)},{"metadata",Json(files.Metadata)}});}
            edits.emplace_back(Json::Object{{"route",Id(entry->Route)},{"label",Json(entry->Label)},
            {"before",WriteDomain(entry->Before,retained)},{"after",WriteDomain(entry->After,retained)},
            {"sourceEdit",Json(entry->PublishesSource)},{"entity",Id(entry->Focus.Entity)},{"component",Json(Hex64(entry->Focus.Type))},{"createdAsset",std::move(assetFiles)}});}
        Json::Object history{{"revision",U64(session.History.Revision())},{"cursor",Number(static_cast<std::uint32_t>(session.History.Cursor()))},{"edits",Json(std::move(edits))}};
        Json::Object root{{"schemaVersion",Number(6)},{"worldIndex",Number(world.Index)},{"worldGeneration",Number(world.Generation)},
            {"seeded",Json(session.Seeded)},{"nextInstance",U64(session.Runtime?session.Runtime->NextInstance():1)},
            {"nextRequest",U64(session.NextInstanceRequest)},{"instances",Json(std::move(instances))},
            {"routes",Json(std::move(routes))},{"mappings",Json(std::move(mappings))},{"receipt",Json(std::move(last))},{"history",Json(std::move(history))}};
        std::string text;json::AppendJson(text,Json(std::move(root)));
        if(text.size()>MaxSessionStateBytes)return Output::Failure("content.capture_capacity","Content controller handoff exceeds its bounded state capacity.");
        return Output::Success(std::move(text));
    }catch(const std::bad_alloc&){return Output::Failure("content.capture_allocation_failed","Could not prepare the complete content controller handoff.");}
    catch(const std::length_error& error){return Output::Failure("content.capture_capacity",error.what());}
    catch(const std::exception& error){return Output::Failure("content.capture_invalid",error.what());}
}
inline Result<void> RestoreContentSession(WorldContentSession& session,WorldHandle world,std::string_view text,
    std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports){
    using namespace session_state;
    if(session.Seeded || session.Runtime || session.PendingInstance || session.SourceTicket.IsValid() || !session.Edits.empty())return Invalid("Content restore requires a fresh controller.");
    if(!world.IsValid() || text.empty() || text.size()>MaxSessionStateBytes)return Invalid("Content handoff extent or World is invalid.");
    try{
        Json value(nullptr);std::string error;if(!json::Parser(text).Parse(value,error))return Invalid(error);
        const auto* root=value.AsObject();std::uint32_t index=0,generation=0;std::uint64_t next=0,nextRequest=0;
        if(!root || !json::Only(*root,{"schemaVersion","worldIndex","worldGeneration","seeded","nextInstance","nextRequest","instances","routes","mappings","receipt","history"}) || !json::Schema(*root,6) ||
            !ReadInteger(Get(*root,"worldIndex"),index) || !ReadInteger(Get(*root,"worldGeneration"),generation) || world!=WorldHandle{index,generation} ||
            !ReadU64(Get(*root,"nextInstance"),next) || !ReadU64(Get(*root,"nextRequest"),nextRequest))return Invalid("Content handoff version or World identity differs from this controller.");
        const auto* seededValue=Get(*root,"seeded");const auto* seeded=seededValue?seededValue->AsBool():nullptr;
        const auto* rows=Array(*root,"instances");const auto* routeRows=Array(*root,"routes");const auto* mappingRows=Array(*root,"mappings");
        if(!seeded || !rows || rows->size()>MaxInstances || !routeRows || routeRows->size()>MaxInstances || !mappingRows || mappingRows->size()>MaxInstances ||
            (!*seeded && (!rows->empty() || !routeRows->empty() || !mappingRows->empty())))return Invalid("Invalid content handoff collections.");
        std::vector<Instance> instances;std::set<std::tuple<std::uint32_t,std::uint32_t>> entities;
        std::set<std::pair<std::uint64_t,std::uint64_t>> references;
        for(const auto& row:*rows){const auto* input=row.AsObject();Instance instance;auto source=std::make_shared<ContentSource>();FieldValue asset;
            if(!input || !json::Only(*input,{"handle","worldOwned","asset","revision","name","document","composition","members","overrides"}) ||
                !ReadU64(Get(*input,"handle"),instance.Handle.Value) || !ReadU64(Get(*input,"revision"),source->Revision) || !source->Revision ||
                !Get(*input,"asset") || !ReadValue("asset",*Get(*input,"asset"),asset) || !Name(*input,"name",source->Name) || !ValidContentText(source->Name,4096))return Invalid("Invalid content source handoff.");
            source->Asset=std::get<AssetReference>(std::move(asset));if(!source->Asset.Asset.IsValid() || !source->Asset.Subresource.empty())return Invalid("Invalid complete content asset identity.");
            const auto* owned=Get(*input,"worldOwned");if(!owned || !owned->AsBool())return Invalid("Missing content ownership.");instance.WorldOwned=*owned->AsBool();
            auto document=ReadDocument(Get(*input,"document"));if(!document)return Result<void>::Failure(document.GetError());source->Document=std::move(document).Value();
            auto composition=ReadComposition(*source,Get(*input,"composition"));if(!composition)return composition;
            instance.Handle.WorldIndex=world.Index;instance.Handle.WorldGeneration=world.Generation;instance.Source=std::move(source);
            const auto* overrides=Array(*input,"overrides");const auto* members=Array(*input,"members");
            if(!overrides || overrides->size()>MaxRecords || !members || members->size()!=instance.Source->Document.Entities.size() || entities.size()+members->size()>65536)return Invalid("Invalid content member handoff extent.");
            for(const auto& override:*overrides){const auto* object=override.AsObject();ComponentOverride entry;
                if(!object || !json::Only(*object,{"entity","record"}) || !ReadId(Get(*object,"entity"),entry.Entity) || !Get(*object,"record") || !ReadRecord(*Get(*object,"record"),entry.Record))return Invalid("Invalid local override handoff.");
                instance.Overrides.push_back(std::move(entry));
            }
            if(instance.WorldOwned && !instance.Overrides.empty())return Invalid("World-owned handoff cannot contain linked overrides.");
            if(instance.Source->Composition){auto references=ValidateComposedOverrides(*instance.Source->Composition,instance.Overrides);if(!references)return references;}
            auto effective=EffectiveContent(instance.Source->Document,instance.Overrides);if(!effective)return Result<void>::Failure(effective.GetError());
            auto valid=ValidateContentTypes(effective.Value(),catalog,ports);if(!valid)return valid;
            std::set<std::pair<std::uint64_t,std::uint64_t>> locals;
            for(const auto& member:*members){const auto* object=member.AsObject();Member entry;AuthoredId reference;
                entry.Entity.WorldIndex=world.Index;entry.Entity.WorldGeneration=world.Generation;
                if(!object || !json::Only(*object,{"local","slot","generation","reference"}) || !ReadId(Get(*object,"local"),entry.Local) || !FindEntity(effective.Value(),entry.Local) ||
                    !locals.insert(IdKey(entry.Local)).second || !ReadInteger(Get(*object,"slot"),entry.Entity.Slot) || !entry.Entity.Slot ||
                    !ReadInteger(Get(*object,"generation"),entry.Entity.Generation) || !entry.Entity.Generation || !ReadId(Get(*object,"reference"),reference) || !reference.IsValid() ||
                    !entities.emplace(entry.Entity.Slot,entry.Entity.Generation).second || !references.insert(IdKey(reference)).second)return Invalid("Duplicate or invalid original member identity.");
                entry.Reference={reference.High,reference.Low};instance.Members.push_back(entry);
            }
            instances.push_back(std::move(instance));
        }
        auto runtime=std::make_unique<SceneRuntime>(world.Index,world.Generation);auto restored=runtime->RestoreInstances(next,std::move(instances));if(!restored)return restored;
        decltype(session.LinkedRoutes) routes;std::set<std::uint64_t> routed;
        for(const auto& row:*routeRows){const auto* input=row.AsObject();AuthoredId id;InstanceHandle handle{0,world.Index,world.Generation};
            if(!input || !json::Only(*input,{"id","instance"}) || !ReadId(Get(*input,"id"),id) || !id.IsValid() || !ReadU64(Get(*input,"instance"),handle.Value) ||
                !routes.emplace(IdKey(id),handle).second || !routed.insert(handle.Value).second)return Invalid("Duplicate content route handoff.");
            const auto* instance=runtime->Find(handle);if(!instance || instance->WorldOwned)return Invalid("A linked route points outside its original content domain.");
        }
        for(const auto& instance:runtime->Instances())if(!instance.WorldOwned && !routed.contains(instance.Handle.Value))return Invalid("A linked content instance has no persistent route.");
        decltype(session.WorldMappings) mappings;
        for(const auto& row:*mappingRows){const auto* input=row.AsObject();std::uint64_t serial=0;
            if(!input || !json::Only(*input,{"instance","values"}) || !ReadU64(Get(*input,"instance"),serial) || mappings.contains(serial))return Invalid("Invalid World member author mapping.");
            const auto* instance=runtime->Find({serial,world.Index,world.Generation});const auto* entries=Array(*input,"values");
            if(!instance || !instance->WorldOwned || !entries || entries->size()!=instance->Members.size())return Invalid("World author mapping has no matching member domain.");
            auto& mapping=mappings[serial];std::set<std::pair<std::uint64_t,std::uint64_t>> targets;
            for(const auto& value:*entries){const auto* pair=value.AsObject();AuthoredId local,target;
                if(!pair || !json::Only(*pair,{"local","author"}) || !ReadId(Get(*pair,"local"),local) || !FindMember(instance->Members,local) || !ReadId(Get(*pair,"author"),target) || !target.IsValid() ||
                    !mapping.emplace(IdKey(local),target).second || !targets.insert(IdKey(target)).second)return Invalid("World author mapping has duplicate or missing identities.");
            }
        }
        ContentInstanceReceipt receipt;const auto* receiptValue=Get(*root,"receipt");const auto* last=receiptValue?receiptValue->AsObject():nullptr;
        std::uint32_t state=0;std::string code,message;
        if(!last || !json::Only(*last,{"request","instance","state","code","message","createdSlot","createdGeneration"}) || !ReadU64(Get(*last,"request"),receipt.Request) || !ReadU64(Get(*last,"instance"),receipt.Instance) ||
            !ReadInteger(Get(*last,"createdSlot"),receipt.CreatedEntity.Slot) || !ReadInteger(Get(*last,"createdGeneration"),receipt.CreatedEntity.Generation) ||
            ((!receipt.CreatedEntity.Slot)!=(!receipt.CreatedEntity.Generation)) ||
            !ReadInteger(Get(*last,"state"),state) || (state!=0 && state!=2 && state!=3) || (receipt.CreatedEntity.Slot && state!=2) || !Name(*last,"code",code) || !Name(*last,"message",message) ||
            !ValidContentText(code,sizeof(receipt.Error.Code)-1) || !ValidContentText(message,sizeof(receipt.Error.Message)-1) ||
            ((state==0)!=(receipt.Request==0)) || (nextRequest && receipt.Request>=nextRequest))return Invalid("Invalid content operation receipt handoff.");
        receipt.State=static_cast<ContentInstanceOperationState>(state);receipt.Controller=session.ControllerInstance;receipt.Owner=session.Producer;
        if(receipt.CreatedEntity.Slot){receipt.CreatedEntity.WorldIndex=world.Index;receipt.CreatedEntity.WorldGeneration=world.Generation;}
        std::memcpy(receipt.Error.Code,code.data(),code.size());std::memcpy(receipt.Error.Message,message.data(),message.size());
        std::vector<std::shared_ptr<const ContentSource>> sources;
        for(const auto& instance:runtime->Instances())if(!instance.WorldOwned)sources.push_back(instance.Source);
        const auto* historyValue=Get(*root,"history");const auto* history=historyValue?historyValue->AsObject():nullptr;std::uint64_t historyRevision=0;std::uint32_t cursor=0;
        if(!history || !json::Only(*history,{"revision","cursor","edits"}) || !ReadU64(Get(*history,"revision"),historyRevision) || !ReadInteger(Get(*history,"cursor"),cursor))return Invalid("Invalid author history header.");
        const auto* historyRows=Array(*history,"edits");if(!historyRows || historyRows->size()>ContentEditHistory::Capacity)return Invalid("Author history exceeds its bounded record capacity.");
        std::vector<ContentHistoryEdit> edits;
        for(const auto& value:*historyRows){const auto* row=value.AsObject();ContentHistoryEdit edit;
            if(!row || !json::Only(*row,{"route","label","before","after","sourceEdit","entity","component","createdAsset"}) || !ReadId(Get(*row,"route"),edit.Route) || !Name(*row,"label",edit.Label) || !ValidContentText(edit.Label,256) ||
                !ReadId(Get(*row,"entity"),edit.Focus.Entity) || !ReadType(Get(*row,"component"),edit.Focus.Type))return Invalid("Invalid author history entry.");
            const auto* sourceEdit=Get(*row,"sourceEdit");if(!sourceEdit || !sourceEdit->AsBool())return Invalid("Missing source history classification.");edit.PublishesSource=*sourceEdit->AsBool();
            auto before=ReadDomain(Get(*row,"before"),catalog,ports),after=ReadDomain(Get(*row,"after"),catalog,ports);
            if(!before || !after)return Result<void>::Failure(!before?before.GetError():after.GetError());edit.Before=std::move(before).Value();edit.After=std::move(after).Value();
            const auto* created=Get(*row,"createdAsset");if(!created)return Invalid("Missing created asset history classification.");
            if(!std::holds_alternative<std::nullptr_t>(created->Raw())){const auto* record=created->AsObject();auto files=std::make_shared<ContentAssetFiles>();FieldValue asset;
                if(!record || !json::Only(*record,{"asset","path","text","metadata"}) || !Get(*record,"asset") || !ReadValue("asset",*Get(*record,"asset"),asset) ||
                    !Name(*record,"path",files->Path) || !Name(*record,"text",files->Text) || !Name(*record,"metadata",files->Metadata) ||
                    !project::ValidateLogicalPath(files->Path) || files->Path.size()>4096 || files->Text.size()>project::abi::MaxAuthorFileBytes || files->Metadata.size()>65536)return Invalid("Invalid created asset history bytes or path.");
                files->Asset=std::get<AssetReference>(asset);auto id=project::DecodeProjectAssetMetadata(files->Metadata);auto document=DecodeContentText(files->Text);
                if(!id || files->Asset.Asset!=AssetId{id.Value().High,id.Value().Low} || !files->Asset.Subresource.empty() || !document ||
                    !edit.After || edit.After->Source->Asset!=files->Asset || edit.After->Source->Document!=document.Value() || edit.PublishesSource)return Invalid("Created asset history differs from its source or stable metadata.");
                edit.CreatedAsset=std::move(files);
            }
            if((!edit.Before && !edit.After) || (!edit.Route.IsValid() && ((!edit.Before || !edit.Before->WorldOwned) || (!edit.After || !edit.After->WorldOwned))))return Invalid("History domain has no stable author route.");
            if(edit.PublishesSource){
                if(!edit.Route.IsValid() || !edit.Before || !edit.After || edit.Before->WorldOwned || edit.After->WorldOwned ||
                    edit.Before->Source->Asset!=edit.After->Source->Asset || !edit.Focus.Entity.IsValid() || !edit.Focus.Type)return Invalid("Invalid focused shared source history.");
                for(const auto* domain:{&*edit.Before,&*edit.After}){const auto* entity=FindEntity(domain->Source->Document,edit.Focus.Entity);
                    if(!entity || !FindRecord(*entity,edit.Focus.Type))return Invalid("The focused source history component is missing.");}
            }else if(edit.Focus.Entity.IsValid() || edit.Focus.Type)return Invalid("Local history cannot contain an unclassified source mutation.");
            edits.push_back(std::move(edit));
        }
        auto restoredHistory=ContentEditHistory::Restore(std::move(edits),cursor,historyRevision);if(!restoredHistory)return Result<void>::Failure(restoredHistory.GetError());
        if(!*seeded && !restoredHistory.Value().Entries().empty())return Invalid("An unseeded controller cannot own author edits.");
        session.Runtime=std::move(runtime);session.LinkedRoutes.swap(routes);session.WorldMappings.swap(mappings);session.PublishedSources.swap(sources);
        session.Seeded=*seeded;session.RestorePending=*seeded;session.NextInstanceRequest=nextRequest;session.LastInstance=receipt;
        session.History=std::move(restoredHistory).Value();
        return Result<void>::Success();
    }catch(const std::bad_alloc&){return Result<void>::Failure("content.restore_allocation_failed","Could not prepare the complete content handoff; original state is retained.");}
    catch(const std::exception& error){return Result<void>::Failure("content.restore_invalid",error.what());}
}
} // namespace tye::scene_content
