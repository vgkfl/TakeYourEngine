#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <SceneDocument/include/Support/tye/scene_document/DataAssetDocument.hpp>
#include <SceneDocument/include/Interface/tye/scene_document/ContentResourceView.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <fstream>
#include <iostream>
#include <filesystem>
#include <chrono>
#include <unistd.h>

using namespace tye;using namespace tye::scene_document;
namespace {
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
template<class T>T Take(Result<T> result,const char* message){if(!result)throw std::runtime_error(std::string(message)+": "+std::string(result.GetError().Code())+" "+std::string(result.GetError().Message()));return std::move(result).Value();}
void Take(Result<void> result,const char* message){if(!result)throw std::runtime_error(std::string(message)+": "+std::string(result.GetError().Code())+" "+std::string(result.GetError().Message()));}
struct Temporary {std::filesystem::path Path;Temporary(){auto name=(std::filesystem::temp_directory_path()/"tye-data-resource-XXXXXX").string();auto* root=::mkdtemp(name.data());Check(root,"reserve isolated data resource fixture");Path=root;std::filesystem::create_directory(Path/"Assets");}~Temporary(){std::error_code error;std::filesystem::remove_all(Path,error);}};
}
int main(int argc,char** argv){
    if(argc!=3)return 2;
    try{
        Temporary fixture;const std::array<FieldContract,2> fields{{{1,ValueKind::Float32,0,0,true,"Gain"},{2,ValueKind::Uint32,0,0,false,"Owner version"}}};
        const ContentTypeContract type{MakeTypeId("fixture.shared_data"),1,7766,RecordKind::Component,fields,{},"Settings",nullptr,nullptr,true};
        DataAssetDocument original{{type.Type,1,type.Schema,RecordKind::Component,true,{{1,.25f},{2,std::uint32_t{7}}}}};
        const auto save=[&](std::string_view text){std::ofstream out(fixture.Path/"Assets/Settings.tyedata",std::ios::binary|std::ios::trunc);out<<text;Check(bool(out),"write isolated data source");};
        save(Take(EncodeDataAsset(original),"encode original data source"));
        auto budget=std::shared_ptr<BudgetLedger>(Take(BudgetLedger::Create(BudgetLedgerConfig::Defaults()),"budget"));EventLog events;ResourceManager resources(events,budget.get());
        ModuleManager modules(events,budget.get(),TestHostInterfaceSupport());modules.BindResourceManager(resources);Take(modules.BindSourceBudgetOwner(budget),"module source budget");
        Take(modules.LoadDefinitions(ModuleLoadRequest{.Name="tye.scene_document",.ShadowDirectory=fixture.Path/"Shadow",.InterfaceId=abi::RuntimeModuleInterfaceId,.InterfaceVersion=abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize=sizeof(abi::RuntimeModuleDescriptor),.WatchSource=false,.ManifestPath=argv[2]}),"load actual data codec/View provider");
        ResourceManagerConfig config;config.AssetRoot=fixture.Path/"Assets";config.CacheRoot=fixture.Path/"Cache";config.Updates.Watch=false;
        config.DataCatalogs.push_back({"tye.content.catalog","tye-content-text-1",argv[1]});config.Importers.push_back({"tye.content.assets","tye-content-text-1","1.0.0",argv[1],{".scene",".prefab",".tyedata"}});
        config.Representations.push_back({MakeTypeId(DataAssetResource::TyeStableTypeName),DataAssetRepresentation,DataAssetRecipe,"tye.content.catalog","tye.scene_document",DataAssetCodecId});Take(resources.Configure(config),"configure actual data importer/catalog/representation");
        TyeAbiResourceLoadRequestV1 request{};request.StructSize=sizeof(request);request.Policy=TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;request.StableType=MakeTypeId(DataAssetResource::TyeStableTypeName);constexpr std::string_view address="Settings.tyedata#Data";request.Address={address.data(),address.size()};
        auto load=Take(resources.DeclareScopedLoad(request),"declare original managed data acquisition");Take(resources.PrepareScopedLoad(load),"import shared data source");
        const LogicalCommandId command{0xda7a,1,1};const abi::ExecutionContextIdentity execution{.ExecutionSet=1,.Epoch=1,.CommandHost=command.Host,.CommandSlot=command.Slot,.CommandGeneration=command.Generation};
        struct Borrow{abi::ResourceAccessBindingView Binding;TyeAbiResourceViewV1 View;};
        const auto borrow=[&](){TyeAbiResourceViewRequestV1 request{};request.StructSize=sizeof(request);request.Access=TYE_ABI_ACCESS_READ;request.StableType=MakeTypeId(DataAssetResource::TyeStableTypeName);request.Key={DataAssetViewId,DataAssetViewLayout,1,0};
            auto binding=Take(resources.DeclareScopedViewAccess(load,command,request,nullptr),"declare original data View");auto view=Take(resources.BorrowViewPayload(binding.Token,execution),"borrow original data View");return Borrow{binding,view};};
        const auto decode=[&](const auto& view){Check(view.ArrayCount==1 && view.Arrays[0].Layout.ArrayId==DataAssetTextArray && view.Arrays[0].Layout.ElementFormat==ContentTextFormat && view.Arrays[0].StrideBytes==1,"data View changed its explicit portable byte layout");
            auto data=Take(DecodeDataAsset({static_cast<const char*>(view.Arrays[0].Data),static_cast<std::size_t>(view.Arrays[0].Count)}),"read typed portable shared data");Take(ValidateDataAssetType(data,std::span(&type,1)),"validate original owner data schema");return data;};
        auto old=borrow();Check(decode(old.View)==original,"data consumer lost readonly or typed values");
        auto changed=original;changed.Value.Fields[0].Value=.75f;save(Take(EncodeDataAsset(changed),"encode changed data"));auto prepared=Take(resources.PrepareResourceUpdates(),"prepare data source change");Check(prepared.Prepared==1,"changed data source did not prepare exactly one candidate");
        auto committed=resources.TryCommitResourceUpdatesAtEpochBoundary();Check(committed.CommittedSources==1,"data source failed to publish through original ResourceManager boundary");resources.RetireCommittedResourceUpdates();
        auto retained=Take(resources.QueryViewPayload({old.View.Token.Id,old.View.Token.Provider},execution),"query retained old data View");Check(decode(retained)==original && retained.PayloadRevision==old.View.PayloadRevision,"data publication invalidated a retained original version lease");
        auto current=borrow();Check(decode(current.View)==changed && current.View.PayloadRevision!=old.View.PayloadRevision,"new data consumer did not receive the accepted changed revision");
        save("invalid data input");auto invalid=Take(resources.PrepareResourceUpdates(),"observe invalid data input");Check(invalid.Failed==1 && invalid.Prepared==0 && resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==0 && decode(current.View)==changed,"invalid shared data replaced the accepted payload");
        auto schema=changed;schema.Value.Schema^=1;Check(!ValidateDataAssetType(schema,std::span(&type,1)),"typed data consumer accepted another original schema");
        save(Take(EncodeDataAsset(original),"repair original data"));Take(resources.PrepareResourceUpdates(),"retry valid data source");Check(resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==1,"valid data source could not retry after failed input");resources.RetireCommittedResourceUpdates();
        for(const auto* held:{&old,&current}){Take(resources.ReleaseViewPayload({held->View.Token.Id,held->View.Token.Provider},execution),"release actual data borrow");abi::ModuleError error{};const auto api=resources.PayloadLeaseHostApi();Check(api.Release(api.Context,held->Binding.Token,&error),"release actual data binding");}
        Take(resources.ReleaseScopedLoad(load),"release original managed data acquisition");resources.PumpScopedLoads();Check(resources.DiagnosticSnapshot().ActivePayloadLeases==0,"data resource consumer leaked an original lease");
        std::cout<<"data asset: actual importer/catalog/View consumer, typed and readonly fields, source refresh, old version lease, invalid input retained and repaired retry=ok\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
