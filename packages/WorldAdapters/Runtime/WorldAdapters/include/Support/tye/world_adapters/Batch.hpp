#pragma once
#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <Physics/include/Interface/tye/physics/PhysicsControlApi.hpp>
#include <Audio/include/Interface/tye/audio/AudioControlApi.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <Transform/include/Interface/tye/transform/TransformApi.h>
#include <algorithm>
#include <array>
#include <span>
#include <vector>
#include <tuple>
#include <cmath>
#include <stdexcept>

namespace tye::world_adapters {
inline auto Key(TyeEcsEntityV1 e){return std::tuple{e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};}
class Client final {
    module::ClientRetirementToken* _value=module::CreateClientRetirementToken();
public:
    Client(){if(!_value)throw std::bad_alloc();}
    Client(const Client&)=delete;
    ~Client(){module::RetireClientRetirementToken(_value);module::ReleaseClientRetirementToken(_value);}
    auto* Get()const noexcept{return _value;}
};
inline void Require(std::uint32_t actual,std::uint32_t expected,const char* message){if(actual!=expected)throw std::runtime_error(message);}
struct PhysicsInput {TyeEcsEntityV1 Entity;physics::BodyDesc Description;bool Enabled=true,Dynamic=true;std::uint64_t Revision=1;};
struct PhysicsOutput {TyeEcsEntityV1 Entity;physics::BodySnapshot Body;};
// A client owns only entity<->handle mappings. The capability owns all bodies
// and sweeps retired tokens without calling back into client code.
class PhysicsBatch final {
    struct Entry {TyeEcsEntityV1 Entity;physics::BodyHandle Body;std::uint64_t Revision;bool Dynamic;physics::BodyDesc Submitted;};
    Client _client;
    std::vector<Entry> _entries;
    static bool SameDescription(const physics::BodyDesc& a,const physics::BodyDesc& b) noexcept {
        const auto fields=[](const physics::BodyDesc& d){return std::tuple{
            d.Geometry.Kind,d.Geometry.Radius,d.Geometry.HalfExtents.X,d.Geometry.HalfExtents.Y,d.Geometry.HalfExtents.Z,d.Geometry.HalfHeight,
            d.Motion,d.Position.X,d.Position.Y,d.Position.Z,d.Velocity.X,d.Velocity.Y,d.Velocity.Z,
            d.Rotation.X,d.Rotation.Y,d.Rotation.Z,d.Rotation.W,d.AngularVelocity.X,d.AngularVelocity.Y,d.AngularVelocity.Z,
            d.Mass,d.Friction,d.Restitution,d.GravityFactor,d.Sensor,d.Continuous};};
        return fields(a)==fields(b);
    }
public:
    PhysicsBatch(){_entries.reserve(physics::MaxBodies);}
    bool ResolveBody(physics::BodyHandle body,TyeEcsEntityV1& entity) const noexcept {
        for(const auto& entry:_entries)if(entry.Body==body){entity=entry.Entity;return true;}
        return false;
    }
    std::uint32_t ApplyImpulse(const physics::PhysicsControlApi& api,void* world,
        TyeEcsEntityV1 entity,physics::Vec3 impulse) const noexcept {
        if(!api.ApplyImpulse || !world)return physics::Invalid;
        for(const auto& entry:_entries)
            if(Key(entry.Entity)==Key(entity))return api.ApplyImpulse(world,entry.Body,impulse);
        return physics::Missing;
    }
    void Clear(const physics::PhysicsControlApi& api,void* world) {
        for(const auto& entry:_entries){const auto code=api.DestroyBody(world,entry.Body);if(code!=physics::Missing)Require(code,physics::Ok,"Destroy adapter body");}
        _entries.clear();
    }
    // Prepare/query static scene geometry without advancing simulation time.
    // Shares the exact original body mappings, owned clients and update path.
    void Synchronize(const physics::PhysicsControlApi& api,void* world,std::span<const PhysicsInput> input) {
        if(!api.CreateOwnedBody || !api.CollectRetiredClients || input.size()>physics::MaxBodies)
            throw std::runtime_error("Physics adapter requires bounded input and Physics Control v4");
        std::array<const PhysicsInput*,physics::MaxBodies> ordered{};
        for(std::size_t i=0;i<input.size();++i)ordered[i]=&input[i];
        const auto inputEnd=ordered.begin()+input.size();
        std::sort(ordered.begin(),inputEnd,[](auto* a,auto* b){return Key(a->Entity)<Key(b->Entity);});
        for(std::size_t i=1;i<input.size();++i)
            if(Key(ordered[i-1]->Entity)==Key(ordered[i]->Entity))throw std::runtime_error("Repeated physics entity");
        Require(api.CollectRetiredClients(world),physics::Ok,"Retire old physics clients");
        for(auto it=_entries.begin();it!=_entries.end();) {
            const auto source=std::lower_bound(ordered.begin(),inputEnd,Key(it->Entity),[](auto* v,const auto& key){return Key(v->Entity)<key;});
            if(source!=inputEnd && Key((*source)->Entity)==Key(it->Entity) && (*source)->Enabled){++it;continue;}
            const auto code=api.DestroyBody(world,it->Body);if(code!=physics::Missing)Require(code,physics::Ok,"Remove adapter body");it=_entries.erase(it);
        }
        // Entries reserve MaxBodies at construction; appending new unique
        // entities cannot invalidate pointers to the surviving entries.
        std::array<Entry*,physics::MaxBodies> known{};
        for(std::size_t i=0;i<_entries.size();++i)known[i]=&_entries[i];
        const auto knownEnd=known.begin()+_entries.size();
        std::sort(known.begin(),knownEnd,[](auto* a,auto* b){return Key(a->Entity)<Key(b->Entity);});
        for(const auto& value:input) {
            if(!value.Enabled)continue;
            const auto position=std::lower_bound(known.begin(),knownEnd,Key(value.Entity),[](auto* e,const auto& key){return Key(e->Entity)<key;});
            auto* found=position!=knownEnd && Key((*position)->Entity)==Key(value.Entity)?*position:nullptr;
            if(!found) {
                physics::BodyHandle handle{};
                Require(api.CreateOwnedBody(world,&value.Description,_client.Get(),&handle),physics::Ok,"Create adapter body");
                _entries.push_back({value.Entity,handle,value.Revision,value.Dynamic,value.Description});
            } else if(found->Revision!=value.Revision || found->Dynamic!=value.Dynamic ||
                (!value.Dynamic && (value.Description.Motion!=physics::MotionKind::Static ||
                    !SameDescription(found->Submitted,value.Description)))) {
                Require(api.UpdateBody(world,found->Body,&value.Description),physics::Ok,"Update adapter body");
                found->Revision=value.Revision;found->Dynamic=value.Dynamic;found->Submitted=value.Description;
            }
        }
    }
    std::vector<PhysicsOutput> Step(const physics::PhysicsControlApi& api,void* world,
        std::span<const PhysicsInput> input,std::uint32_t micros,std::uint32_t ticks) {
        if(!micros || !ticks)throw std::runtime_error("Physics adapter requires a positive explicit clock");
        Synchronize(api,world,input);
        Require(api.Advance(world,micros,ticks),physics::Ok,"Advance physics batch");
        std::array<physics::BodySnapshot,physics::MaxBodies> snapshots{};physics::SnapshotInfo info{};
        Require(api.ReadSnapshot(world,snapshots.data(),snapshots.size(),&info),physics::Ok,"Read physics results");
        if(info.Count>snapshots.size())throw std::runtime_error("Invalid physics snapshot extent");
        const auto snapshotEnd=snapshots.begin()+info.Count;
        std::sort(snapshots.begin(),snapshotEnd,[](const auto& a,const auto& b){return a.Handle.Serial<b.Handle.Serial;});
        std::vector<PhysicsOutput> output;output.reserve(_entries.size());
        for(const auto& entry:_entries)if(entry.Dynamic) {
            const auto found=std::lower_bound(snapshots.begin(),snapshotEnd,entry.Body.Serial,[](const auto& s,auto serial){return s.Handle.Serial<serial;});
            if(found==snapshotEnd || found->Handle!=entry.Body)throw std::runtime_error("Physics mapping became stale; rebuild the adapter binding");
            output.push_back({entry.Entity,*found});
        }
        return output;
    }
};

struct AudioInput {TyeEcsEntityV1 Entity;audio::ClipHandle Clip;audio::VoiceParams Params;std::uint64_t Playback=1;bool Playing=true;};
class AudioBatch final {
    struct Entry {TyeEcsEntityV1 Entity;audio::ClipHandle Clip;audio::VoiceHandle Voice;std::uint64_t Playback;bool Finished=false;};
    Client _client;std::vector<Entry> _entries;
public:
    AudioBatch(){_entries.reserve(audio::MaxVoices);}
    void Clear(const audio::AudioControlApi& api,void* world) {
        for(const auto& entry:_entries){const auto code=api.Stop(world,entry.Voice);if(code!=audio::Missing)Require(code,audio::Ok,"Stop adapter voice");}
        _entries.clear();Require(api.CollectRetiredClients(world),audio::Ok,"Retire stopped voices");
    }
    void Step(const audio::AudioControlApi& api,void* world,std::span<const AudioInput> input,const audio::Listener* listener=nullptr) {
        if(!api.PlayOwnedVoice || !api.CollectRetiredClients || input.size()>audio::MaxVoices)throw std::runtime_error("Audio adapter requires bounded input and Audio Control v3");
        for(std::size_t i=0;i<input.size();++i)for(std::size_t j=0;j<i;++j)
            if(Key(input[i].Entity)==Key(input[j].Entity))throw std::runtime_error("Repeated audio entity");
        Require(api.CollectRetiredClients(world),audio::Ok,"Retire old audio clients");
        if(listener)Require(api.SetListener(world,listener),audio::Ok,"Set adapter listener");
        for(auto it=_entries.begin();it!=_entries.end();) {
            const auto keep=std::find_if(input.begin(),input.end(),[&](const auto& s){return s.Playing && Key(s.Entity)==Key(it->Entity) && s.Playback==it->Playback && s.Clip==it->Clip;});
            if(keep!=input.end()){++it;continue;}
            const auto code=api.Stop(world,it->Voice);if(code!=audio::Missing)Require(code,audio::Ok,"Remove adapter voice");it=_entries.erase(it);
        }
        for(const auto& source:input) {
            if(!source.Playing)continue;
            auto found=std::find_if(_entries.begin(),_entries.end(),[&](const auto& e){return Key(e.Entity)==Key(source.Entity);});
            if(found==_entries.end()) {
                audio::VoiceHandle voice{};Require(api.PlayOwnedVoice(world,source.Clip,&source.Params,_client.Get(),&voice),audio::Ok,"Play adapter voice");
                _entries.push_back({source.Entity,source.Clip,voice,source.Playback,false});
            }else if(!found->Finished) {
                const auto code=api.UpdateVoice(world,found->Voice,&source.Params);
                if(code==audio::Missing)found->Finished=true;else Require(code,audio::Ok,"Update adapter voice");
            }
        }
    }
};
}
