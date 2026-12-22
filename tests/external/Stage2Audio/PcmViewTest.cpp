#include <WAV/include/Support/tye/wav/PcmDataCatalog.hpp>
#include "WavView/base/PcmViewData.hpp"
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <cstring>
#include <iostream>

int main(){try{
    using namespace tye;
    wav::Pcm pcm;pcm.Rate=24000;pcm.Channels=2;pcm.Frames=2;pcm.Samples={.25f,-.5f,.75f,-1};
    wav::PcmResourceData native;resource_author::CatalogCodec source(native,RuntimeTypeRequestOf<wav::Pcm>(),native.Schema().Name);
    std::vector<std::byte> bytes;TyeResourceByteSinkV1 sink{};sink.StructSize=sizeof(sink);sink.Context=&bytes;
    sink.Write=[](void* p,TyeResourceBytes b,TyeResourceError*) ->std::uint32_t {auto& out=*static_cast<std::vector<std::byte>*>(p);
        auto* begin=static_cast<const std::byte*>(b.Data);out.insert(out.end(),begin,begin+b.Size);return 1;};
    TyeResourceError error{};auto api=source.Api();if(!api.Encode(api.Context,&pcm,&sink,&error))throw std::runtime_error("Native PCM encode failed");
    wav_view::PcmViewData data;resource_author::CatalogCodec codec(data,RuntimeTypeRequestOf<wav_view::Payload>(),data.Schema().Name);auto viewApi=codec.Api();
    void* payload=nullptr;if(!viewApi.Decode(viewApi.Context,{bytes.data(),bytes.size()},1,&payload,&error))throw std::runtime_error("PCM View decode failed");
    void* clone=nullptr;if(!viewApi.Clone(viewApi.Context,payload,&clone,&error))throw std::runtime_error("PCM View clone failed");
    auto shared=static_cast<wav_view::Payload*>(payload)->Data;std::weak_ptr<const wav_view::Storage> weak=shared;
    if(shared.get()!=static_cast<wav_view::Payload*>(clone)->Data.get())throw std::runtime_error("PCM clone duplicated sample backing");shared.reset();
    auto contract=wav_view::PcmViewContract();TyeResourceViewExportV1 exported{};exported.StructSize=sizeof(exported);
    if(!contract.Export(contract.Context,payload,&exported,&error))throw std::runtime_error("PCM View export failed");
    viewApi.Destroy(viewApi.Context,payload);viewApi.Destroy(viewApi.Context,clone);
    if(weak.expired())throw std::runtime_error("PCM guard did not preserve backing");
    auto* info=static_cast<const TyeWavPcmInfoV1*>(exported.Arrays[0].Data);auto* samples=static_cast<const float*>(exported.Arrays[1].Data);
    if(exported.ArrayCount!=2||info->Rate!=24000||info->Channels!=2||info->Frames!=2||info->Reserved||exported.Arrays[1].Count!=4||std::memcmp(samples,pcm.Samples.data(),16))throw std::runtime_error("PCM View data contract mismatch");
    contract.ReleaseGuard(contract.Context,exported.Guard);if(!weak.expired())throw std::runtime_error("PCM guard leaked backing");
    void* failed=reinterpret_cast<void*>(1);if(viewApi.Decode(viewApi.Context,{bytes.data(),bytes.size()-1},1,&failed,&error)||failed)throw std::runtime_error("Truncated PCM View decode did not reject");
    std::cout<<"PCM View: portable decode, stereo arrays, shared clone, guard lifetime and truncated input passed.\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
