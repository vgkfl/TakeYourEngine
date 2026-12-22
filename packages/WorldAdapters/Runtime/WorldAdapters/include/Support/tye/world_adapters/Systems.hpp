#pragma once
#include <WorldAdapters/include/Data/tye/world_adapters/Components.hpp>
#include <WorldAdapters/include/Support/tye/world_adapters/Batch.hpp>
#include <Ecs/include/Support/tye/ecs/EcsJob.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp>
#include <map>
#include <functional>

namespace tye::world_adapters {
inline constexpr TypeId PhysicsPort=MakeTypeId("tye.adapter.physics.step");
inline constexpr TypeId AudioPort=MakeTypeId("tye.adapter.audio.sync");
using EntityKey=decltype(Key(TyeEcsEntityV1{}));
// Instantiate after the project's generated EcsComponentTraits are included.
// The project exports these commands, selects clocks, and orders input
// Propagate -> Physics -> output Propagate and Audio -> Mix/Submit.
template<class Body=PhysicsBody> class PhysicsSystem final {
    typename decltype(ecs::Job().template Read<Body>())::Binding _components;
    ControlBinding<ecs::EcsControlApi> _ecs;
    ControlBinding<physics::PhysicsControlApi> _physics;
    transform::TransformDataBinding _transform;
    PhysicsBatch _batch;
    struct Config {Body Value;std::uint64_t Revision;};
    std::map<EntityKey,Config> _configs;
    std::uint64_t _revision=1;
    std::uint32_t _micros;float _metres;
public:
    PhysicsSystem(std::uint32_t micros,float metresPerWorldUnit):_micros(micros),_metres(metresPerWorldUnit) {
        if(!micros || micros>physics::MaxFixedDeltaMicros || !std::isfinite(_metres) || _metres<=0)throw std::invalid_argument("Explicit physics clock and unit scale are required");
    }
    std::uint32_t ApplyImpulse(CommandRunContext& context,TyeEcsEntityV1 entity,physics::Vec3 impulse) {
        auto p=context.Write(_physics);
        return p?_batch.ApplyImpulse(p.Value().Api(),p.Value().Instance(),entity,impulse):physics::Invalid;
    }
    bool ResolveBody(physics::BodyHandle body,TyeEcsEntityV1& entity) const noexcept {return _batch.ResolveBody(body,entity);}
    Result<void> Bind(CommandBindContext& context) {
        auto result=ecs::Job("Physics component input").template Read<Body>().Build(context,_components);if(!result)return result;
        auto& world=context.Get<WorldContext>();
        auto e=context.Read(world.Get<ecs::EcsControlApi>());if(!e)return Result<void>::Failure(e.GetError());_ecs=std::move(e).Value();
        auto p=context.Write(world.Get<physics::PhysicsControlApi>());if(!p)return Result<void>::Failure(p.GetError());_physics=std::move(p).Value();
        return _transform.Bind(context,true);
    }
    CommandResult Run(CommandRunContext& context) {
        try {
            std::vector<std::pair<TyeEcsEntityV1,Body>> values;
            auto collected=_components.Each(context,[&](TyeEcsEntityV1 entity,const Body& body){if(values.size()==physics::MaxBodies)throw std::length_error("Physics component capacity");values.emplace_back(entity,body);});
            if(!collected)return CommandResult::Fatal(collected.GetError().Code(),collected.GetError().Message());
            auto e=context.Read(_ecs);auto p=context.Write(_physics);auto t=_transform.Borrow(context);
            if(!e || !p || !t)return CommandResult::Fatal("adapter.lease_stale","Rebuild the physics adapter binding.");
            std::vector<PhysicsInput> input;input.reserve(values.size());
            std::map<EntityKey,TyeTransformTrsV3> poses;
            for(const auto& [entity,body]:values) {
                if(!body.Enabled)continue;
                TyeTransformTrsV3 pose{};Require(t.Value().GetWorld(e.Value(),entity,pose),TYE_TRANSFORM_OK_V3,"Read physics world pose");
                const float x=std::abs(pose.Scale.X),y=std::abs(pose.Scale.Y),z=std::abs(pose.Scale.Z);
                if((body.Shape==1 && (std::abs(x-y)>1e-5f || std::abs(x-z)>1e-5f)) || (body.Shape==3 && std::abs(x-z)>1e-5f))throw std::runtime_error("Sphere/capsule shape scaling cannot represent this Transform");
                auto config=_configs.find(Key(entity));
                if(config==_configs.end() || !(config->second.Value==body)) {
                    if(_revision==UINT64_MAX)throw std::overflow_error("Physics adapter configuration identity exhausted");
                    config=_configs.insert_or_assign(Key(entity),Config{body,_revision++}).first;
                }
                physics::BodyDesc desc{};
                desc.Geometry={physics::ShapeKind(body.Shape),body.Radius*x*_metres,{body.HalfX*x*_metres,body.HalfY*y*_metres,body.HalfZ*z*_metres},body.HalfHeight*y*_metres};
                desc.Motion=physics::MotionKind(body.Motion);desc.Position={pose.Position.X*_metres,pose.Position.Y*_metres,pose.Position.Z*_metres};
                desc.Rotation={pose.Rotation.X,pose.Rotation.Y,pose.Rotation.Z,pose.Rotation.W};desc.Mass=body.Mass;desc.Friction=body.Friction;
                desc.Restitution=body.Restitution;desc.GravityFactor=body.GravityFactor;desc.Sensor=body.Sensor;desc.Continuous=body.Continuous;
                input.push_back({entity,desc,true,body.Motion==2,config->second.Revision});poses.emplace(Key(entity),pose);
            }
            std::erase_if(_configs,[&](const auto& entry){return !poses.contains(entry.first);});
            auto output=_batch.Step(p.Value().Api(),p.Value().Instance(),input,_micros,1);
            for(const auto& value:output) {
                auto& pose=poses.at(Key(value.Entity));const auto& d=value.Body.Description;
                pose.Position={d.Position.X/_metres,d.Position.Y/_metres,d.Position.Z/_metres};pose.Rotation={d.Rotation.X,d.Rotation.Y,d.Rotation.Z,d.Rotation.W};
            }
            // Preflight every world->local conversion before publishing results.
            std::vector<std::pair<TyeEcsEntityV1,TyeTransformTrsV3>> local;
            for(const auto& value:output) {
                TyeEcsEntityV1 parent{};const auto& ecs=e.Value().Api();void* world=ecs.GetWorld(e.Value().Instance());
                Require(ecs.Read.Parent(world,value.Entity,&parent),TYE_ECS_OK_V1,"Read physics parent");
                TyeTransformTrsV3 parentPose{{0,0,0},{0,0,0,1},{1,1,1}};
                for(std::uint32_t depth=0;parent.Generation;++depth) {
                    if(depth==1024)throw std::runtime_error("Physics parent chain exceeds capacity");
                    if(auto found=poses.find(Key(parent));found!=poses.end()){parentPose=found->second;break;}
                    const auto status=t.Value().GetWorld(e.Value(),parent,parentPose);
                    if(status==TYE_TRANSFORM_OK_V3)break;
                    if(status!=TYE_TRANSFORM_MISSING_V3)throw std::runtime_error("Physics parent pose stale");
                    Require(ecs.Read.Parent(world,parent,&parent),TYE_ECS_OK_V1,"Read transparent physics ancestor");
                }
                TyeTransformTrsV3 converted{};
                Require(t.Value().ComputeKeepWorldLocal(poses.at(Key(value.Entity)),parentPose,converted),TYE_TRANSFORM_OK_V3,"Convert physics result to local pose");
                local.emplace_back(value.Entity,converted);
            }
            for(const auto& [entity,pose]:local)Require(t.Value().SetLocal(e.Value(),entity,pose),TYE_TRANSFORM_OK_V3,"Write physics pose");
            return CommandResult::Success();
        }catch(const std::exception& error){return CommandResult::Fatal("adapter.physics_failed",error.what());}
    }
};

template<class Source=AudioSource,class Listener=AudioListener> class AudioSystem final {
    typename decltype(ecs::Job().template Read<Source>())::Binding _sources;
    typename decltype(ecs::Job().template Read<Listener>())::Binding _listeners;
    ControlBinding<ecs::EcsControlApi> _ecs;
    ControlBinding<audio::AudioControlApi> _audio;
    transform::TransformDataBinding _transform;
    AudioBatch _batch;
    std::function<Result<audio::ClipHandle>(std::uint64_t)> _resolve;
    float _metres;
public:
    AudioSystem(float metresPerWorldUnit,std::function<Result<audio::ClipHandle>(std::uint64_t)> resolve)
        :_resolve(std::move(resolve)),_metres(metresPerWorldUnit) {
        if(!_resolve || !std::isfinite(_metres) || _metres<=0)throw std::invalid_argument("Prepared clip resolver and unit scale required");
    }
    Result<void> Bind(CommandBindContext& context) {
        auto r=ecs::Job("Audio sources").template Read<Source>().Build(context,_sources);if(!r)return r;
        r=ecs::Job("Audio listeners").template Read<Listener>().Build(context,_listeners);if(!r)return r;
        auto& world=context.Get<WorldContext>();auto e=context.Read(world.Get<ecs::EcsControlApi>());if(!e)return Result<void>::Failure(e.GetError());_ecs=std::move(e).Value();
        auto a=context.Write(world.Get<audio::AudioControlApi>());if(!a)return Result<void>::Failure(a.GetError());_audio=std::move(a).Value();
        return _transform.Bind(context);
    }
    CommandResult Run(CommandRunContext& context) {
        try {
            std::vector<std::pair<TyeEcsEntityV1,Source>> sources;std::vector<TyeEcsEntityV1> listeners;
            auto r=_sources.Each(context,[&](TyeEcsEntityV1 e,const Source& s){if(s.Enabled){if(sources.size()==audio::MaxVoices)throw std::length_error("Audio source capacity");sources.emplace_back(e,s);}});
            if(!r)return CommandResult::Fatal(r.GetError().Code(),r.GetError().Message());
            r=_listeners.Each(context,[&](TyeEcsEntityV1 e,const Listener& s){if(s.Enabled){if(!listeners.empty())throw std::runtime_error("Select one audio listener per World");listeners.push_back(e);}});
            if(!r)return CommandResult::Fatal(r.GetError().Code(),r.GetError().Message());
            auto e=context.Read(_ecs);auto a=context.Write(_audio);auto t=_transform.Borrow(context);
            if(!e || !a || !t)return CommandResult::Fatal("adapter.lease_stale","Rebuild the audio adapter binding.");
            std::vector<AudioInput> input;input.reserve(sources.size());
            for(const auto& [entity,source]:sources) {
                if(!source.Playing)continue;
                auto clip=_resolve(source.Clip);if(!clip)throw std::runtime_error(std::string(clip.GetError().Message()));
                TyeTransformTrsV3 pose{};Require(t.Value().GetWorld(e.Value(),entity,pose),TYE_TRANSFORM_OK_V3,"Read audio world pose");
                audio::VoiceParams params{};params.Gain=source.Gain;params.Pitch=source.Pitch;params.SpatialBlend=source.SpatialBlend;
                params.Position={pose.Position.X*_metres,pose.Position.Y*_metres,pose.Position.Z*_metres};params.MinDistance=source.MinDistance;params.MaxDistance=source.MaxDistance;params.Loop=source.Loop;
                input.push_back({entity,clip.Value(),params,source.Playback,true});
            }
            audio::Listener listener{};
            if(!listeners.empty()) {
                TyeTransformTrsV3 pose{};Require(t.Value().GetWorld(e.Value(),listeners.front(),pose),TYE_TRANSFORM_OK_V3,"Read listener pose");
                listener.Position={pose.Position.X*_metres,pose.Position.Y*_metres,pose.Position.Z*_metres};
                const auto& q=pose.Rotation;listener.Right={1-2*(q.Y*q.Y+q.Z*q.Z),2*(q.X*q.Y+q.W*q.Z),2*(q.X*q.Z-q.W*q.Y)};
            }
            _batch.Step(a.Value().Api(),a.Value().Instance(),input,&listener);return CommandResult::Success();
        }catch(const std::exception& error){return CommandResult::Fatal("adapter.audio_failed",error.what());}
    }
};
}
