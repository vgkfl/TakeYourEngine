#pragma once
#include <WAV/include/Support/tye/wav/PcmDataCatalog.hpp>
#include <WavView/include/Interface/tye/wav/PcmView.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <memory>
#include <new>

namespace tye::wav_view {
struct Storage {TyeWavPcmInfoV1 Info{};wav::Pcm Pcm;};
struct Payload {static constexpr const char* TyeStableTypeName="tye.audio.pcm";std::shared_ptr<const Storage> Data;};
class PcmViewData final : public IResourceData {
    wav::PcmResourceData Encoding;
    static bool Valid(ResourceObjectStorage s) noexcept{return s.Data&&s.Size>=sizeof(Payload)&&s.Alignment>=alignof(Payload)&&std::uintptr_t(s.Data)%alignof(Payload)==0;}
public:
    TypeId Type() const noexcept override{return Encoding.Type();}
    ResourceSchemaView Schema() const noexcept override{return Encoding.Schema();}
    std::size_t Size() const noexcept override{return sizeof(Payload);}
    std::size_t Alignment() const noexcept override{return alignof(Payload);}
    std::uint32_t Serialize(const void* p,ResourceWriter& writer,ResourceModuleError* error) const noexcept override{
        if(!p||!static_cast<const Payload*>(p)->Data)return 0;return Encoding.Serialize(&static_cast<const Payload*>(p)->Data->Pcm,writer,error);}
    std::uint32_t Deserialize(ResourceReader& reader,ResourceObjectStorage s,ResourceModuleError* error) const noexcept override{
        if(!Valid(s))return 0;alignas(wav::Pcm) std::byte raw[sizeof(wav::Pcm)];
        if(!Encoding.Deserialize(reader,{raw,sizeof(raw),alignof(wav::Pcm)},error))return 0;
        auto* pcm=reinterpret_cast<wav::Pcm*>(raw);
        try{auto data=std::make_shared<Storage>();data->Info={pcm->Rate,pcm->Channels,pcm->Frames,0};data->Pcm=std::move(*pcm);
            std::construct_at(static_cast<Payload*>(s.Data),Payload{std::move(data)});std::destroy_at(pcm);return 1;}
        catch(...){std::destroy_at(pcm);SetResourceModuleError(error,"wav.view_allocation_failed","PCM View preparation failed.");return 0;}
    }
    std::uint32_t CopyConstruct(const void* p,ResourceObjectStorage s,ResourceModuleError*) const noexcept override{
        if(!p||!Valid(s))return 0;std::construct_at(static_cast<Payload*>(s.Data),*static_cast<const Payload*>(p));return 1;}
    std::uint32_t MoveConstruct(void* p,ResourceObjectStorage s,ResourceModuleError*) const noexcept override{
        if(!p||!Valid(s))return 0;std::construct_at(static_cast<Payload*>(s.Data),std::move(*static_cast<Payload*>(p)));return 1;}
    void Destroy(void* p) const noexcept override{if(p)std::destroy_at(static_cast<Payload*>(p));}
};
inline TyeResourceViewContractV1 PcmViewContract() noexcept{
    static_assert(sizeof(TyeWavPcmInfoV1)==16&&alignof(TyeWavPcmInfoV1)==4);
    TyeResourceViewContractV1 result{};result.StructSize=sizeof(result);result.ArrayCount=2;
    result.Key={TYE_WAV_VIEW_ID,TYE_WAV_VIEW_LAYOUT_HASH,TYE_WAV_VIEW_VERSION,0};
    result.Arrays[0]={TYE_WAV_INFO_ARRAY_ID,TYE_WAV_INFO_FORMAT,sizeof(TyeWavPcmInfoV1),alignof(TyeWavPcmInfoV1)};
    result.Arrays[1]={TYE_WAV_SAMPLE_ARRAY_ID,TYE_WAV_SAMPLE_FORMAT,sizeof(float),alignof(float)};
    result.Export=[](void*,const void* p,TyeResourceViewExportV1* output,TyeResourceError*) noexcept ->std::uint32_t{
        if(!p||!output||output->StructSize<sizeof(*output)||!static_cast<const Payload*>(p)->Data)return 0;
        auto* guard=new(std::nothrow) std::shared_ptr<const Storage>(static_cast<const Payload*>(p)->Data);if(!guard)return 0;
        const auto& data=**guard;TyeResourceViewExportV1 candidate{};candidate.StructSize=sizeof(candidate);candidate.ArrayCount=2;candidate.Guard=guard;
        candidate.Arrays[0]={{TYE_WAV_INFO_ARRAY_ID,TYE_WAV_INFO_FORMAT,sizeof(TyeWavPcmInfoV1),alignof(TyeWavPcmInfoV1)},&data.Info,sizeof(data.Info),1,sizeof(data.Info)};
        candidate.Arrays[1]={{TYE_WAV_SAMPLE_ARRAY_ID,TYE_WAV_SAMPLE_FORMAT,sizeof(float),alignof(float)},data.Pcm.Samples.data(),data.Pcm.Samples.size()*sizeof(float),data.Pcm.Samples.size(),sizeof(float)};
        *output=candidate;return 1;};
    result.ReleaseGuard=[](void*,void* p) noexcept {delete static_cast<std::shared_ptr<const Storage>*>(p);};return result;
}
}
