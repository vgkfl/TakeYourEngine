#include <WorldAdapters/include/Support/tye/world_adapters/Batch.hpp>
#include <WorldAdapters/include/Support/tye/world_adapters/Systems.hpp>
#include <Physics/base/PhysicsWorld.hpp>
#include <Audio/base/AudioWorld.hpp>
#include <cstdio>

namespace {
void Check(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}
unsigned PhysicsUpdates=0;
}
int main(){
    try {
        using namespace tye;using namespace world_adapters;
        physics::World physics({1,1},{{2,1},1});
        physics::PhysicsControlApi p{};
        p.CreateOwnedBody=[](void* w,const physics::BodyDesc* d,module::ClientRetirementToken* c,physics::BodyHandle* h)noexcept{return static_cast<physics::World*>(w)->Create(d,h,c);};
        p.DestroyBody=[](void* w,physics::BodyHandle h)noexcept{return static_cast<physics::World*>(w)->Destroy(h);};
        p.UpdateBody=[](void* w,physics::BodyHandle h,const physics::BodyDesc* d)noexcept{++PhysicsUpdates;return static_cast<physics::World*>(w)->Update(h,d);};
        p.Advance=[](void* w,std::uint32_t d,std::uint32_t n)noexcept{return static_cast<physics::World*>(w)->Advance(d,n);};
        p.ReadSnapshot=[](void* w,physics::BodySnapshot* v,std::uint32_t n,physics::SnapshotInfo* i)noexcept{return static_cast<physics::World*>(w)->Read(v,n,i);};
        p.CollectRetiredClients=[](void* w)noexcept{return static_cast<physics::World*>(w)->CollectRetiredClients();};
        p.ApplyImpulse=[](void* w,physics::BodyHandle h,physics::Vec3 impulse)noexcept{return static_cast<physics::World*>(w)->ApplyImpulse(h,impulse);};
        physics::BodyDesc desc;desc.Geometry.Radius=.5f;desc.Motion=physics::MotionKind::Dynamic;desc.Position.Y=10;
        PhysicsInput input{{1,1,1,1},desc,true,true,1};
        physics::BodyHandle first{};
        {
            PhysicsBatch batch;
            for(unsigned i=0;i<20;++i) {
                auto output=batch.Step(p,&physics,{&input,1},16667,1);
                Check(output.size()==1 && output[0].Body.Description.Position.Y<10,"Physics results must advance");
                if(i==0)first=output[0].Body.Handle;else Check(output[0].Body.Handle==first,"Reuse one body across frames");
            }
            Check(batch.ApplyImpulse(p,&physics,input.Entity,{1,0,0})==physics::Ok,"Apply impulse through the entity mapping");
            TyeEcsEntityV1 resolved{};Check(batch.ResolveBody(first,resolved)&&Key(resolved)==Key(input.Entity),"Resolve contact body to current entity");
            auto foreign=first;++foreign.World.Generation;
            Check(!batch.ResolveBody(foreign,resolved),"A foreign World must not resolve through the adapter");
            auto missing=input.Entity;++missing.Generation;
            Check(batch.ApplyImpulse(p,&physics,missing,{1,0,0})==physics::Missing,"A different entity generation must not receive an impulse");
            input.Enabled=false;batch.Step(p,&physics,{&input,1},16667,1);physics::SnapshotInfo info{};physics.Describe(&info);Check(info.Count==0,"Disabled body must be removed");
            input.Enabled=true;input.Entity.Generation=2;
            auto output=batch.Step(p,&physics,{&input,1},16667,1);Check(output[0].Body.Handle!=first,"Entity reuse needs a new body handle");
        }
        physics.CollectRetiredClients();physics::SnapshotInfo info{};physics.Describe(&info);Check(info.Count==0,"Client retirement removes bodies without client callbacks");
        {
            PhysicsBatch batch;input.Description.Motion=physics::MotionKind::Static;input.Dynamic=false;input.Description.Position.Y=0;
            PhysicsUpdates=0;
            for(unsigned i=0;i<20;++i)batch.Step(p,&physics,{&input,1},16667,1);
            Check(PhysicsUpdates==0,"Unchanged static bodies must not be recreated each step");
            input.Description.Position.X=2;batch.Step(p,&physics,{&input,1},16667,1);
            Check(PhysicsUpdates==1,"Static Transform edits must reach physics without a config revision");
            physics::BodySnapshot snapshot{};physics.Read(&snapshot,1,&info);
            Check(snapshot.Description.Position.X==2,"Static Transform edit was lost");
            ++input.Revision;batch.Step(p,&physics,{&input,1},16667,1);
            Check(PhysicsUpdates==2,"Explicit revision must still resubmit a static body");
            input.Description.Motion=physics::MotionKind::Kinematic;input.Description.Velocity.X=1;
            batch.Step(p,&physics,{&input,1},16667,1);batch.Step(p,&physics,{&input,1},16667,1);
            physics.Read(&snapshot,1,&info);
            Check(PhysicsUpdates==4 && snapshot.Description.Position.X>2 && snapshot.Description.Position.X<2.02f,
                "Kinematic input must retain its existing per-step submission semantics");
            batch.Clear(p,&physics);
        }
        {
            PhysicsBatch batch;physics.Describe(&info);const auto tick=info.Tick;
            input.Description.Motion=physics::MotionKind::Static;input.Description.Geometry.Kind=physics::ShapeKind::Box;input.Description.Geometry.HalfExtents={2,.1f,2};input.Description.Position={0,.5f,0};input.Description.Rotation={0,0,.1305262f,.9914449f};input.Dynamic=false;
            batch.Synchronize(p,&physics,{&input,1});physics.Describe(&info);Check(info.Tick==tick&&info.Count==1,"Static synchronization advanced the physics clock or lost its body");
            physics::RayHit hit{};Check(physics.Raycast({0,2,0},{0,-1,0},4,&hit)==physics::Ok&&hit.Normal.Y>.9f&&std::abs(hit.Normal.X)>.2f,"Synchronized rotated geometry was not available to the real raycast owner");
            input.Description.Rotation={0,0,0,1};batch.Synchronize(p,&physics,{&input,1});physics.Describe(&info);Check(info.Tick==tick&&physics.Raycast({0,2,0},{0,-1,0},4,&hit)==physics::Ok&&std::abs(hit.Normal.X)<.001f,"Editing a paused static surface failed to refresh raycast geometry without stepping");
            batch.Clear(p,&physics);
        }
        {
            PhysicsBatch batch;std::array<PhysicsInput,64> many{};
            for(unsigned i=0;i<many.size();++i){auto& v=many[i];v.Entity={1,1,10+i,1};v.Description=desc;
                v.Description.Position={1.5f*i,10,0};v.Description.GravityFactor=0;}
            const auto first=batch.Step(p,&physics,many,16667,1);
            std::reverse(many.begin(),many.end());const auto reordered=batch.Step(p,&physics,many,16667,1);
            Check(first.size()==64 && reordered.size()==64,"Indexed batch output lost bodies");
            for(unsigned i=0;i<first.size();++i)Check(Key(first[i].Entity)==Key(reordered[i].Entity) &&
                first[i].Body.Handle==reordered[i].Body.Handle,"Reordered input changed mapping or output order");
            physics.Describe(&info);const auto tick=info.Tick;
            many.back().Entity=many.front().Entity;bool rejected=false;
            try{batch.Step(p,&physics,many,16667,1);}catch(const std::runtime_error&){rejected=true;}
            physics.Describe(&info);Check(rejected && info.Tick==tick && info.Count==64,"Duplicate entity rejection mutated the World");
            many.back().Entity={1,1,10,2};many[3].Enabled=false;
            const auto replaced=batch.Step(p,&physics,many,16667,1);physics.Describe(&info);
            Check(replaced.size()==63 && info.Count==63,"Indexed batch did not retire disabled/replaced entities");
            batch.Clear(p,&physics);
        }
        audio::World audio({1,1},{{3,1},1});audio::AudioControlApi a{};
        a.PlayOwnedVoice=[](void* w,audio::ClipHandle c,const audio::VoiceParams* p,module::ClientRetirementToken* t,audio::VoiceHandle* v)noexcept{return static_cast<audio::World*>(w)->PlayOwnedVoice(c,p,t,v);};
        a.UpdateVoice=[](void* w,audio::VoiceHandle v,const audio::VoiceParams* p)noexcept{return static_cast<audio::World*>(w)->UpdateVoice(v,p);};
        a.Stop=[](void* w,audio::VoiceHandle v)noexcept{return static_cast<audio::World*>(w)->Stop(v);};
        a.SetListener=[](void* w,const audio::Listener* l)noexcept{return static_cast<audio::World*>(w)->SetListener(l);};
        a.CollectRetiredClients=[](void* w)noexcept{return static_cast<audio::World*>(w)->CollectRetiredClients();};
        const std::array samples{.5f,.5f,.5f,.5f};audio::ClipHandle clip{};Check(audio.CreateClip(samples.data(),samples.size(),&clip)==audio::Ok,"Create prepared audio clip");
        AudioInput sound{{1,1,2,1},clip,{},1,true};sound.Params.Loop=1;
        {
            AudioBatch batch;
            for(unsigned i=0;i<20;++i)batch.Step(a,&audio,{&sound,1});
            audio::AudioStats stats{};audio.Describe(&stats);Check(stats.Voices==1,"Audio parameter updates must reuse voice");
            sound.Playing=false;batch.Step(a,&audio,{&sound,1});audio.Describe(&stats);Check(stats.Voices==0,"Disabled sound must stop");
            sound.Playing=true;sound.Params.Loop=0;++sound.Playback;batch.Step(a,&audio,{&sound,1});
            std::array<float,32> mixed{};Check(audio.Mix(mixed.data(),mixed.size())==audio::Ok,"Mix adapter voice");
            batch.Step(a,&audio,{&sound,1});audio.Describe(&stats);Check(stats.Voices==0,"Finished one-shot must not restart every frame");
            ++sound.Playback;batch.Step(a,&audio,{&sound,1});
        }
        audio.CollectRetiredClients();audio::AudioStats stats{};audio.Describe(&stats);Check(stats.Voices==0 && stats.Clips==1,"Client retires voices; clip stays with its original owner");
        Check(audio.DestroyClip(clip)==audio::Ok,"Release original prepared clip");
        std::puts("World adapters: body/voice reuse, physics output, entity replacement, stop, one-shot and client retirement=ok");return 0;
    }catch(const std::exception& error){std::fprintf(stderr,"World adapters failed: %s\n",error.what());return 1;}
}
