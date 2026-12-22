#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <Render/include/Support/tye/render/AssetCodec.hpp>
#include <Render/include/Support/tye/render/MaterialBinding.hpp>
#include <Render/include/Interface/tye/render/AssetResourceView.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace tye;
using namespace tye::render;
namespace {
void Check(bool value,const char* text){if(!value)throw std::runtime_error(text);}
template<class T>T Take(Result<T> r,const char* text){if(!r)throw std::runtime_error(std::string(std::string(text)+": "+std::string(r.GetError().Code())+" "+std::string(r.GetError().Message())));return std::move(r).Value();}
void Take(Result<void> r,const char* text){if(!r)throw std::runtime_error(std::string(std::string(text)+": "+std::string(r.GetError().Code())+" "+std::string(r.GetError().Message())));}
struct Temporary final {
    std::filesystem::path Path=std::filesystem::temp_directory_path()/
        ("tye-material-resource-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Temporary(){std::filesystem::create_directories(Path/"Assets");}
    ~Temporary(){std::error_code ignored;std::filesystem::remove_all(Path,ignored);}
};
template<class T>void Save(const std::filesystem::path& path,const T& data) {
    resource_author::EncodedWriter writer;ResourceModuleError error{};
    Check(AssetCodec<T>{}.Serialize(&data,writer,&error),"asset fixture encode");
    std::ofstream file(path,std::ios::binary);file.write(reinterpret_cast<const char*>(writer.Bytes.data()),writer.Bytes.size());
    Check(bool(file),"asset fixture write");
}
template<class T>void CheckImporter(const TyeResourceImporterV1& importer,const T& data,
                                    std::initializer_list<std::string_view> names) {
    resource_author::EncodedWriter writer;ResourceModuleError error{};
    Check(AssetCodec<T>{}.Serialize(&data,writer,&error),"direct importer fixture encode");
    struct Sink {TypeId Type;unsigned Calls=0;} state{MakeTypeId(T::TyeStableTypeName)};
    TyeResourceImportSinkV1 sink{};sink.StructSize=sizeof(sink);sink.InterfaceVersion=TYE_RESOURCE_IMPORTER_VERSION;sink.Context=&state;
    sink.AddEncoded=[](void* raw,const TyeResourceEncodedOutputV1* output,TyeResourceError*)->std::uint32_t {
        auto& state=*static_cast<Sink*>(raw);++state.Calls;return output->Encoding.StableType==state.Type;
    };
    TyeResourceImportRequestV1 request{};request.StructSize=sizeof(request);request.InterfaceVersion=TYE_RESOURCE_IMPORTER_VERSION;
    request.SourceContents={writer.Bytes.data(),writer.Bytes.size()};
    for(const auto name:names){
        request.RelativePath={name.data(),name.size()};const auto before=state.Calls;
        Check(importer.Import(importer.Context,&request,&sink,&error)&&state.Calls==before+1,"direct importer extension mismatch");
    }
    const auto accepted=state.Calls;
    request.IsCancellationRequested=[](void*)->std::uint32_t{return 1;};
    Check(!importer.Import(importer.Context,&request,&sink,&error)&&state.Calls==accepted,"cancelled case variant published output");
    request.IsCancellationRequested=nullptr;--request.SourceContents.Size;
    Check(!importer.Import(importer.Context,&request,&sink,&error)&&state.Calls==accepted,"invalid case variant published output");
    request.SourceContents.Size=writer.Bytes.size();
    constexpr std::string_view wrong="Wrong.material.bak";request.RelativePath={wrong.data(),wrong.size()};
    Check(!importer.Import(importer.Context,&request,&sink,&error)&&state.Calls==accepted,"unregistered extension was accepted");
}
}
int main(int argc,char** argv) {
    if(argc!=3)return 2;
    try {
        Temporary temp;ShaderData shader{};
        {
            std::ofstream file(temp.Path/"Assets/PBR.shader");
            file << R"({"schemaVersion":2,"program":"StandardPbr","passTags":["Geometry(0):0","Silhouette(3):2"]})";
            Check(bool(file),"write tagged author Shader");
        }
        MaterialData red{},green{};red.Shader.High=1;red.Shader.Low=2;std::strcpy(red.Shader.Subresource,"Shader");green=red;
        red.Parameters.BaseColorFactor[1]=red.Parameters.BaseColorFactor[2]=0;
        green.Parameters.BaseColorFactor[0]=green.Parameters.BaseColorFactor[2]=0;
        Save(temp.Path/"Assets/Red.material",red);Save(temp.Path/"Assets/Green.material",green);
        {
            auto library=Take(NativeLibrary::Open(argv[1]),"direct importer library");
            const auto entry=Take(library.FindSymbol("TYE_GetResourceImporterV1"),"direct importer entry");
            using GetImporter=std::uint32_t (*)(TyeResourceImporterV1*,TyeResourceError*) noexcept;
            TyeResourceImporterV1 importer{};importer.StructSize=sizeof(importer);ResourceModuleError error{};
            Check(reinterpret_cast<GetImporter>(entry)(&importer,&error),"direct importer publication");
            CheckImporter(importer,shader,{"a.shader","b.SHADER","c.ShAdEr"});
            CheckImporter(importer,red,{"a.material","b.MATERIAL","c.MaTeRiAl"});
            importer.Release(importer.Context);Check(library.Close(),"direct importer library retirement");
        }
        auto budget=std::shared_ptr<BudgetLedger>(Take(BudgetLedger::Create(BudgetLedgerConfig::Defaults()),"budget"));
        EventLog events;ResourceManager resources(events,budget.get());
        ModuleManager modules(events,budget.get(),TestHostInterfaceSupport());modules.BindResourceManager(resources);
        Take(modules.BindSourceBudgetOwner(budget),"source budget");
        Take(modules.LoadDefinitions(ModuleLoadRequest{.Name="tye.render",.ShadowDirectory=temp.Path/"Shadow",
            .InterfaceId=abi::RuntimeModuleInterfaceId,.InterfaceVersion=abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize=sizeof(abi::RuntimeModuleDescriptor),.WatchSource=false,.ManifestPath=argv[2]}),"Render module admission");
        ResourceManagerConfig config;config.AssetRoot=temp.Path/"Assets";config.CacheRoot=temp.Path/"Cache";config.Updates.Watch=false;
        config.DataCatalogs.push_back({"tye.render.catalog","tye-render-assets-1",argv[1]});
        config.Importers.push_back({"tye.render.assets","tye-render-assets-1","1.0.0",argv[1],{".shader",".material"}});
        config.Representations.push_back({MakeTypeId(ShaderData::TyeStableTypeName),AssetRepresentation,AssetRecipe,"tye.render.catalog","tye.render",ShaderCodecId});
        config.Representations.push_back({MakeTypeId(MaterialData::TyeStableTypeName),AssetRepresentation,AssetRecipe,"tye.render.catalog","tye.render",MaterialCodecId});
        Take(resources.Configure(config),"asset ResourceManager configuration");
        const LogicalCommandId command{0x6d6174,1,1};const abi::ExecutionContextIdentity execution{
            .ExecutionSet=1,.Epoch=1,.CommandHost=command.Host,.CommandSlot=command.Slot,.CommandGeneration=command.Generation};
        const auto load=[&](std::string_view address,TypeId type) {
            TyeAbiResourceLoadRequestV1 request{};request.StructSize=sizeof(request);request.Policy=TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
            request.StableType=type;request.Address={address.data(),address.size()};return Take(resources.DeclareScopedLoad(request),"asset declaration");
        };
        const auto borrow=[&](auto acquisition,TypeId type,TypeId id,TypeId hash) {
            TyeAbiResourceViewRequestV1 request{};request.StructSize=sizeof(request);request.Access=TYE_ABI_ACCESS_READ;
            request.StableType=type;request.Key={id,hash,id==MaterialViewId?MaterialViewVersion:AssetViewVersion,0};
            auto binding=Take(resources.DeclareScopedViewAccess(acquisition,command,request,nullptr),"asset view declaration");
            auto view=Take(resources.BorrowViewPayload(binding.Token,execution),"asset view borrow");return std::pair{binding,view};
        };
        const auto shaderLoad=load("PBR.shader#Shader",MakeTypeId(ShaderData::TyeStableTypeName));
        Take(resources.PrepareScopedLoad(shaderLoad),"Shader resource import");
        auto [shaderBinding,shaderView]=borrow(shaderLoad,MakeTypeId(ShaderData::TyeStableTypeName),ShaderViewId,ShaderViewLayout);
        Check(shaderView.ArrayCount==1&&shaderView.Arrays[0].Count==1&&shaderView.Arrays[0].Layout.ElementBytes==sizeof(ShaderData),"Shader view layout");
        const auto* loadedShader=static_cast<const ShaderData*>(shaderView.Arrays[0].Data);
        Check(loadedShader->PassTags.Count==2 &&
              loadedShader->PassTags.Entries[0]==ShaderPassTag{MakeTypeId("Geometry(0)"),0,0} &&
              loadedShader->PassTags.Entries[1]==ShaderPassTag{MakeTypeId("Silhouette(3)"),2,0},
              "author tags recorded in the managed Shader view");
        const auto release=[&](auto acquisition,auto binding,const auto& view) {
            Take(resources.ReleaseViewPayload({view.Token.Id,view.Token.Provider},execution),"view release");
            abi::ModuleError e{};const auto api=resources.PayloadLeaseHostApi();Check(api.Release(api.Context,binding.Token,&e),"binding release");
            Take(resources.ReleaseScopedLoad(acquisition),"acquisition release");resources.PumpScopedLoads();
        };
        // The manager chooses importers with normalized extensions. The DSO
        // must accept the original path spelling without rewriting its case.
        for(const auto name:{"Upper.SHADER","Mixed.ShAdEr"}) {
            Save(temp.Path/"Assets"/name,shader);
            const auto request=load(std::string(name)+"#Shader",MakeTypeId(ShaderData::TyeStableTypeName));
            Take(resources.PrepareScopedLoad(request),"case-insensitive Shader import");
            auto [binding,view]=borrow(request,MakeTypeId(ShaderData::TyeStableTypeName),ShaderViewId,ShaderViewLayout);
            Check(static_cast<const ShaderData*>(view.Arrays[0].Data)->InterfaceHash==shader.InterfaceHash,"Shader path case changed the imported payload");
            release(request,binding,view);
        }
        for(const auto name:{"Upper.MATERIAL","Mixed.MaTeRiAl"}) {
            Save(temp.Path/"Assets"/name,red);
            const auto request=load(std::string(name)+"#Material",MakeTypeId(MaterialData::TyeStableTypeName));
            Take(resources.PrepareScopedLoad(request),"case-insensitive Material import");
            auto [binding,view]=borrow(request,MakeTypeId(MaterialData::TyeStableTypeName),MaterialViewId,MaterialViewLayout);
            Check(static_cast<const MaterialData*>(view.Arrays[0].Data)->Parameters==red.Parameters,"Material path case changed the imported payload");
            release(request,binding,view);
        }
        for(const char* address:{"Red.material#Material","Green.material#Material"}) {
            const auto materialLoad=load(address,MakeTypeId(MaterialData::TyeStableTypeName));
            Take(resources.PrepareScopedLoad(materialLoad),"Material resource import");
            auto [binding,view]=borrow(materialLoad,MakeTypeId(MaterialData::TyeStableTypeName),MaterialViewId,MaterialViewLayout);
            Check(view.ArrayCount==1&&view.Arrays[0].Layout.ElementBytes==sizeof(MaterialData)&&view.Arrays[0].Count==1,"Material view layout");
            const auto* data=static_cast<const MaterialData*>(view.Arrays[0].Data);
            ImageHandle textures[TextureSlotCount]{};MaterialBinding runtime{};
            Check(BuildMaterialBinding(*loadedShader,*data,textures,runtime)&&runtime.Shader==BuiltinShader::StandardPbr,"one loaded Shader serves multiple Materials");
            const auto same=Take(resources.ResolveScopedLoad(shaderLoad),"shared Shader resolve");
            Check(same.PayloadRevision==shaderView.PayloadRevision,"Material loads do not replace shared Shader");
            const auto missing=load("Missing.shader#Shader",MakeTypeId(ShaderData::TyeStableTypeName));
            Check(!resources.PrepareScopedLoad(missing),"missing Shader resource rejected");
            Take(resources.ReleaseScopedLoad(missing),"failed acquisition release");
            std::ofstream bad(temp.Path/"Assets/Bad.material",std::ios::binary);bad<<"invalid";bad.close();
            const auto broken=load("Bad.material#Material",MakeTypeId(MaterialData::TyeStableTypeName));
            Check(!resources.PrepareScopedLoad(broken),"failed material import rejected");
            Take(resources.ReleaseScopedLoad(broken),"broken acquisition release");
            Check(data->ShaderInterface==loadedShader->InterfaceHash&&ValidParameters(data->Parameters),"failed candidates preserve borrowed accepted versions");
            release(materialLoad,binding,view);
        }
        // Exercise the real epoch-boundary update path, not just codec roundtrips.
        const auto liveLoad=load("Red.material#Material",MakeTypeId(MaterialData::TyeStableTypeName));
        Take(resources.PrepareScopedLoad(liveLoad),"live Material reload acquisition");
        const TyeResourceViewKeyV1 preparationView{MaterialViewId,MaterialViewLayout,MaterialViewVersion,0};
        struct PreparationCapture {MaterialData Data;Revision Version=0;unsigned Calls=0;} captured;
        const auto capture=+[](void* raw,const TyeResourceViewExportV1& view,Revision revision)->Result<void>{
            auto& value=*static_cast<PreparationCapture*>(raw);++value.Calls;
            if(view.ArrayCount!=1 || view.Arrays[0].Count!=1 || view.Arrays[0].Layout.ElementBytes!=sizeof(MaterialData) || view.Arrays[0].Layout.ElementFormat!=MaterialViewLayout)
                return Result<void>::Failure("test.prepared_view_invalid","Preparation View did not match its declared material record.");
            value.Data=*static_cast<const MaterialData*>(view.Arrays[0].Data);value.Version=revision;return Result<void>::Success();
        };
        Take(resources.ReadPreparedView(liveLoad,preparationView,&captured,capture),"Host material preparation capture");
        Check(captured.Calls==1 && captured.Version && captured.Data.Parameters==red.Parameters && captured.Data.Shader==red.Shader,
            "Host preparation did not copy the original guarded material identity/data");
        auto wrongPreparation=preparationView;wrongPreparation.Version=1;
        Check(!resources.ReadPreparedView(liveLoad,wrongPreparation,&captured,capture) && captured.Calls==1,"Host preparation exported an unknown View version or called its capture");
        const auto captureRejected=resources.ReadPreparedView(liveLoad,preparationView,nullptr,+[](void*,const TyeResourceViewExportV1&,Revision)->Result<void>{return Result<void>::Failure("test.capture_rejected","Original capture rejected the candidate.");});
        Check(!captureRejected && captureRejected.GetError().Code()=="test.capture_rejected","Host preparation changed the original capture failure");
        const auto throwing=resources.ReadPreparedView(liveLoad,preparationView,nullptr,+[](void*,const TyeResourceViewExportV1&,Revision)->Result<void>{throw std::runtime_error("prepared capture exception");});
        Check(!throwing && throwing.GetError().Code()=="resource.prepared_view_capture_failed","Host preparation lost its exceptional callback recovery");
        Take(resources.ReadPreparedView(liveLoad,preparationView,&captured,capture),"Host material preparation retry after capture rejection");
        Check(captured.Calls==2,"failed Host preparation left its original resource read/export blocked");
        const auto unprepared=load("Green.material#Material",MakeTypeId(MaterialData::TyeStableTypeName));
        Check(!resources.ReadPreparedView(unprepared,preparationView,&captured,capture) && captured.Calls==2,"Host preparation performed implicit loading during a View read");
        Take(resources.ReleaseScopedLoad(unprepared),"unprepared Host acquisition release");
        const auto lexicalLoad=load("Green.material#Material",MakeTypeId(MaterialData::TyeStableTypeName));Take(resources.PrepareScopedLoad(lexicalLoad),"lexical Host resource preparation");
        struct RetireDuringCapture {ResourceManager* Resources;std::shared_ptr<detail::ResourceLoadRequest> Request;MaterialData Copy;bool Returned=false;} retiringCapture{&resources,lexicalLoad};
        Take(resources.ReadPreparedView(lexicalLoad,preparationView,&retiringCapture,+[](void* raw,const TyeResourceViewExportV1& view,Revision)->Result<void>{
            auto& value=*static_cast<RetireDuringCapture*>(raw);const auto* material=static_cast<const MaterialData*>(view.Arrays[0].Data);
            auto released=value.Resources->ReleaseScopedLoad(value.Request);if(!released)return released;
            // Original lease and codec code must cover callback return even
            // when its last acquisition is retired reentrantly.
            value.Copy=*material;value.Returned=true;return Result<void>::Success();
        }),"Host view survives original acquisition retirement inside capture");
        Check(retiringCapture.Returned && retiringCapture.Copy.Parameters==green.Parameters &&
            !resources.ReadPreparedView(lexicalLoad,preparationView,&captured,capture),"prepared callback lost its guarded bytes or a retired acquisition was reused");
        resources.PumpScopedLoads();
        TyeAbiResourceViewRequestV1 oldMaterialView{};oldMaterialView.StructSize=sizeof(oldMaterialView);oldMaterialView.Access=TYE_ABI_ACCESS_READ;
        oldMaterialView.StableType=MakeTypeId(MaterialData::TyeStableTypeName);oldMaterialView.Key={MaterialViewId,MaterialViewLayout,1,0};
        Check(!resources.DeclareScopedViewAccess(liveLoad,command,oldMaterialView,nullptr),"old Material View version was reinterpreted as the new identity layout");
        auto [liveBinding,liveView]=borrow(liveLoad,MakeTypeId(MaterialData::TyeStableTypeName),MaterialViewId,MaterialViewLayout);
        const auto* oldMaterial=static_cast<const MaterialData*>(liveView.Arrays[0].Data);
        const auto oldRevision=liveView.PayloadRevision;
        auto blue=red;blue.Parameters.BaseColorFactor[0]=0;blue.Parameters.BaseColorFactor[2]=1;
        Save(temp.Path/"Assets/Red.material",blue);
        const auto prepared=Take(resources.PrepareResourceUpdates(),"prepare changed Material source");
        Check(prepared.Prepared==1,"changed Material source prepares exactly one replacement");
        const auto committed=resources.TryCommitResourceUpdatesAtEpochBoundary();
        Check(committed.CommittedSources==1&&committed.BusySources==0,
            "readonly Material replacement publishes without waiting for old version readers");
        resources.RetireCommittedResourceUpdates();
        const auto retained=Take(resources.QueryViewPayload({liveView.Token.Id,liveView.Token.Provider},execution),
            "query old Material view after publication and retirement");
        Check(retained.PayloadRevision==oldRevision&&retained.Arrays[0].Data==oldMaterial&&
            oldMaterial->Parameters==red.Parameters,"old Material backing data remains protected by its version lease");
        auto [newBinding,newView]=borrow(liveLoad,MakeTypeId(MaterialData::TyeStableTypeName),MaterialViewId,MaterialViewLayout);
        const auto* newMaterial=static_cast<const MaterialData*>(newView.Arrays[0].Data);
        Check(newView.PayloadRevision!=oldRevision&&newMaterial->Parameters==blue.Parameters,
            "same acquisition resolves the new accepted Material revision");
        // Bad.material from the earlier failure fixture is also still on disk.
        std::ofstream(temp.Path/"Assets/Red.material",std::ios::binary)<<"invalid replacement";
        const auto failed=Take(resources.PrepareResourceUpdates(),"observe invalid Material replacement");
        Check(failed.Failed>=1&&failed.Prepared==0&&resources.PendingResourceUpdateCount()==0,
            "invalid Material replacements do not stage a publishable candidate");
        const auto rejected=resources.TryCommitResourceUpdatesAtEpochBoundary();
        const auto current=Take(resources.ResolveScopedLoad(liveLoad),"resolve retained Material after failed update");
        Check(rejected.CommittedSources==0&&current.PayloadRevision==newView.PayloadRevision&&
            newMaterial->Parameters==blue.Parameters,"failed reimport preserves the accepted Material version and view");
        Take(resources.ReleaseViewPayload({liveView.Token.Id,liveView.Token.Provider},execution),"release old Material view");
        abi::ModuleError leaseError{};const auto leaseApi=resources.PayloadLeaseHostApi();
        Check(leaseApi.Release(leaseApi.Context,liveBinding.Token,&leaseError),"release old Material binding");
        release(liveLoad,newBinding,newView);
        release(shaderLoad,shaderBinding,shaderView);
        Check(resources.DiagnosticSnapshot().ActivePayloadLeases==0,"all resource leases returned");
        std::cout<<"Render catalog/importer/provider -> ResourceManager -> Shader/Material views: ok\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
