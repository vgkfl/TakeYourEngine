#pragma once
#include <Animation/include/Interface/tye/animation/AnimationTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <span>
#include <vector>

namespace tye::animation {
// Same-image SDK algorithms. These owning C++ values never cross a module API.
// The caller owns the binding and publishes one immutable final pose; neither
// this helper nor an exposed bone entity owns a second copy of live pose state.
inline constexpr std::size_t MaxPoseBones=4096,MaxPoseStages=64;
using BoneId=std::uint64_t;
using PoseMatrix=std::array<float,16>;
namespace pose_math {
inline Vec3 Add(Vec3 a,Vec3 b){return {a.X+b.X,a.Y+b.Y,a.Z+b.Z};}
inline Vec3 Sub(Vec3 a,Vec3 b){return {a.X-b.X,a.Y-b.Y,a.Z-b.Z};}
inline Vec3 Mul(Vec3 a,float b){return {a.X*b,a.Y*b,a.Z*b};}
inline float Dot(Vec3 a,Vec3 b){return a.X*b.X+a.Y*b.Y+a.Z*b.Z;}
inline Vec3 Cross(Vec3 a,Vec3 b){return {a.Y*b.Z-a.Z*b.Y,a.Z*b.X-a.X*b.Z,a.X*b.Y-a.Y*b.X};}
inline float Length(Vec3 a){return std::sqrt(Dot(a,a));}
inline bool Finite(Vec3 v){return std::isfinite(v.X)&&std::isfinite(v.Y)&&std::isfinite(v.Z);}
inline bool Unit(Vec3 v,Vec3& out){const auto n=Length(v);if(!Finite(v)||!std::isfinite(n)||n<1e-8f)return false;out=Mul(v,1/n);return true;}
inline Quat Conjugate(Quat q){return {-q.X,-q.Y,-q.Z,q.W};}
inline Quat Multiply(Quat a,Quat b){return {a.W*b.X+a.X*b.W+a.Y*b.Z-a.Z*b.Y,a.W*b.Y-a.X*b.Z+a.Y*b.W+a.Z*b.X,a.W*b.Z+a.X*b.Y-a.Y*b.X+a.Z*b.W,a.W*b.W-a.X*b.X-a.Y*b.Y-a.Z*b.Z};}
inline bool Normalize(Quat value,Quat& out){const double n=double(value.X)*value.X+double(value.Y)*value.Y+double(value.Z)*value.Z+double(value.W)*value.W;if(!std::isfinite(n)||n<1e-24)return false;const auto s=static_cast<float>(1/std::sqrt(n));out={value.X*s,value.Y*s,value.Z*s,value.W*s};return true;}
inline Vec3 Rotate(Quat q,Vec3 p){const Vec3 v{q.X,q.Y,q.Z};const auto t=Mul(Cross(v,p),2);return Add(p,Add(Mul(t,q.W),Cross(v,t)));}
inline Quat Slerp(Quat a,Quat b,float t){float dot=a.X*b.X+a.Y*b.Y+a.Z*b.Z+a.W*b.W;if(dot<0){b={-b.X,-b.Y,-b.Z,-b.W};dot=-dot;}Quat q;
    if(dot>.9995f)q={a.X+(b.X-a.X)*t,a.Y+(b.Y-a.Y)*t,a.Z+(b.Z-a.Z)*t,a.W+(b.W-a.W)*t};
    else{const auto angle=std::acos(std::clamp(dot,-1.0f,1.0f));const auto d=std::sin(angle);const auto x=std::sin((1-t)*angle)/d,y=std::sin(t*angle)/d;q={a.X*x+b.X*y,a.Y*x+b.Y*y,a.Z*x+b.Z*y,a.W*x+b.W*y};}
    Quat result;return Normalize(q,result)?result:Quat{};}
inline Quat FromTo(Vec3 from,Vec3 to){Vec3 a,b;if(!Unit(from,a)||!Unit(to,b))return {};const auto dot=std::clamp(Dot(a,b),-1.0f,1.0f);if(dot>.999999f)return {};
    if(dot<-.999999f){Vec3 axis;Unit(Cross(a,std::abs(a.X)<.8f?Vec3{1,0,0}:Vec3{0,1,0}),axis);return {axis.X,axis.Y,axis.Z,0};}
    const auto cross=Cross(a,b);Quat q;Normalize({cross.X,cross.Y,cross.Z,1+dot},q);return q;}
inline bool Valid(Sample& value){Quat rotation;if(!std::isfinite(value.TimeSeconds)||!Finite(value.Translation)||!Finite(value.Scale)||!Normalize(value.Rotation,rotation))return false;value.Rotation=rotation;return true;}
inline PoseMatrix Matrix(const Sample& p){const auto q=p.Rotation;const float x=q.X,y=q.Y,z=q.Z,w=q.W;return {
    (1-2*(y*y+z*z))*p.Scale.X,2*(x*y+w*z)*p.Scale.X,2*(x*z-w*y)*p.Scale.X,0,
    2*(x*y-w*z)*p.Scale.Y,(1-2*(x*x+z*z))*p.Scale.Y,2*(y*z+w*x)*p.Scale.Y,0,
    2*(x*z+w*y)*p.Scale.Z,2*(y*z-w*x)*p.Scale.Z,(1-2*(x*x+y*y))*p.Scale.Z,0,
    p.Translation.X,p.Translation.Y,p.Translation.Z,1};}
inline PoseMatrix Multiply(const PoseMatrix& a,const PoseMatrix& b){PoseMatrix out{};for(unsigned c=0;c<4;++c)for(unsigned r=0;r<4;++r)for(unsigned k=0;k<4;++k)out[c*4+r]+=a[k*4+r]*b[c*4+k];return out;}
inline Vec3 Position(const PoseMatrix& m){return {m[12],m[13],m[14]};}
inline Vec3 Point(const PoseMatrix& m,Vec3 p){return {m[0]*p.X+m[4]*p.Y+m[8]*p.Z+m[12],m[1]*p.X+m[5]*p.Y+m[9]*p.Z+m[13],m[2]*p.X+m[6]*p.Y+m[10]*p.Z+m[14]};}
inline bool UniformPositive(const Sample& p){return p.Scale.X>1e-8f&&std::abs(p.Scale.X-p.Scale.Y)<1e-5f*std::max(1.0f,p.Scale.X)&&std::abs(p.Scale.X-p.Scale.Z)<1e-5f*std::max(1.0f,p.Scale.X);}
}
struct PoseSkeleton final {
    std::uint64_t Identity=0,Revision=0;
    std::vector<BoneId> Bones;
    std::vector<std::int32_t> Parents;
    std::vector<Sample> Reference;
    std::map<BoneId,std::uint32_t> Indices;
    static Result<std::shared_ptr<const PoseSkeleton>> Prepare(std::uint64_t identity,std::uint64_t revision,
        std::span<const BoneId> ids,std::span<const std::int32_t> parents,std::span<const Sample> reference){
        using Out=Result<std::shared_ptr<const PoseSkeleton>>;
        if(!identity||!revision||ids.empty()||ids.size()>MaxPoseBones||parents.size()!=ids.size()||reference.size()!=ids.size())return Out::Failure("animation.rig_extent","A pose rig requires its complete bounded identity, topology and reference pose.");
        try{auto rig=std::make_shared<PoseSkeleton>();rig->Identity=identity;rig->Revision=revision;rig->Bones.assign(ids.begin(),ids.end());rig->Parents.assign(parents.begin(),parents.end());rig->Reference.assign(reference.begin(),reference.end());
            for(std::size_t i=0;i<ids.size();++i)if(!ids[i]||!rig->Indices.emplace(ids[i],static_cast<std::uint32_t>(i)).second||parents[i]<-1||parents[i]>=static_cast<std::int64_t>(i)||!pose_math::Valid(rig->Reference[i]))return Out::Failure("animation.rig_contract","Bone identities, parent order or reference transforms are invalid.");
            return Out::Success(std::move(rig));}catch(...){return Out::Failure("animation.rig_allocation","Could not retain the complete prepared pose rig.");}
    }
};
enum class PoseStageKind:std::uint32_t {Blend,Additive,OverrideLocal,TwoBoneIK};
struct PoseStage final {
    PoseStageKind Kind=PoseStageKind::Blend;
    std::uint32_t Input=0;
    BoneId Root=0,Middle=0,Tip=0;
    std::vector<float> Mask;
};
// Dynamic values only. Bone keys, topology and masks are resolved at Prepare.
// IK target/pole/rotation use model space; entity/world conversion is external.
struct PoseStageInput final {
    float Weight=1;
    std::span<const Sample> Pose;
    Sample Local{};
    Vec3 Target{},Pole{};
    Quat Rotation{};
    bool SetTipRotation=false;
};
struct ProcessedPose final {
    std::uint64_t SkeletonIdentity=0,SkeletonRevision=0,Tick=0;
    std::vector<Sample> Local;
    std::vector<PoseMatrix> Model;
    std::vector<Quat> ModelRotations;
};
class PosePipeline final {
    struct Operation {PoseStageKind Kind;std::uint32_t Input,Root=0,Middle=0,Tip=0;std::vector<float> Mask;};
    std::shared_ptr<const PoseSkeleton> _rig;
    std::vector<Operation> _operations;
    static bool Forward(const PoseSkeleton& rig,ProcessedPose& value){
        value.Model.resize(value.Local.size());value.ModelRotations.resize(value.Local.size());
        for(std::size_t i=0;i<value.Local.size();++i){if(!pose_math::Valid(value.Local[i]))return false;const auto parent=rig.Parents[i];const auto local=pose_math::Matrix(value.Local[i]);
            value.Model[i]=parent<0?local:pose_math::Multiply(value.Model[parent],local);
            value.ModelRotations[i]=parent<0?value.Local[i].Rotation:pose_math::Multiply(value.ModelRotations[parent],value.Local[i].Rotation);
            if(!std::all_of(value.Model[i].begin(),value.Model[i].end(),[](float n){return std::isfinite(n);}))return false;}
        return true;
    }
    static bool Solve(const PoseSkeleton& rig,const Operation& op,const PoseStageInput& input,ProcessedPose& pose){
        using namespace pose_math;
        if(!Finite(input.Target)||!Finite(input.Pole)||!Forward(rig,pose))return false;
        for(auto bone=static_cast<std::int32_t>(op.Tip);bone>=0;bone=rig.Parents[bone])if(!UniformPositive(pose.Local[bone]))return false;
        const auto a=Position(pose.Model[op.Root]),b=Position(pose.Model[op.Middle]),c=Position(pose.Model[op.Tip]);
        const auto first=Length(Sub(b,a)),second=Length(Sub(c,b));if(first<1e-7f||second<1e-7f)return false;
        Vec3 direction;if(!Unit(Sub(input.Target,a),direction))return false;
        const float epsilon=std::min(first,second)*1e-4f;
        const auto distance=std::clamp(Length(Sub(input.Target,a)),std::abs(first-second)+epsilon,first+second-epsilon);
        const auto reachable=Add(a,Mul(direction,distance));
        const auto reject=[&](Vec3 v){return Sub(v,Mul(direction,Dot(v,direction)));};
        Vec3 bend;if(!Unit(reject(Sub(input.Pole,a)),bend)&&!Unit(reject(Sub(b,a)),bend)){
            const auto axis=std::abs(direction.Y)<.8f?Vec3{0,1,0}:Vec3{1,0,0};if(!Unit(Cross(direction,axis),bend))return false;}
        const auto along=(first*first-second*second+distance*distance)/(2*distance);
        const auto height=std::sqrt(std::max(0.0f,first*first-along*along));const auto elbow=Add(a,Add(Mul(direction,along),Mul(bend,height)));
        const auto rootBefore=pose.Local[op.Root].Rotation,midBefore=pose.Local[op.Middle].Rotation,tipBefore=pose.Local[op.Tip].Rotation;
        auto global=Multiply(FromTo(Sub(b,a),Sub(elbow,a)),pose.ModelRotations[op.Root]);const auto parent=rig.Parents[op.Root];
        pose.Local[op.Root].Rotation=parent<0?global:Multiply(Conjugate(pose.ModelRotations[parent]),global);
        if(!Forward(rig,pose))return false;
        const auto middle=Position(pose.Model[op.Middle]),tip=Position(pose.Model[op.Tip]);
        global=Multiply(FromTo(Sub(tip,middle),Sub(reachable,middle)),pose.ModelRotations[op.Middle]);
        pose.Local[op.Middle].Rotation=Multiply(Conjugate(pose.ModelRotations[rig.Parents[op.Middle]]),global);
        if(!Forward(rig,pose))return false;
        auto tipRotation=tipBefore;
        if(input.SetTipRotation){Quat rotation;if(!Normalize(input.Rotation,rotation))return false;tipRotation=Multiply(Conjugate(pose.ModelRotations[rig.Parents[op.Tip]]),rotation);}
        pose.Local[op.Root].Rotation=Slerp(rootBefore,pose.Local[op.Root].Rotation,input.Weight);
        pose.Local[op.Middle].Rotation=Slerp(midBefore,pose.Local[op.Middle].Rotation,input.Weight);
        if(input.SetTipRotation)pose.Local[op.Tip].Rotation=Slerp(tipBefore,tipRotation,input.Weight);
        return Forward(rig,pose);
    }
public:
    const std::shared_ptr<const PoseSkeleton>& Skeleton()const noexcept{return _rig;}
    static Result<PosePipeline> Prepare(std::shared_ptr<const PoseSkeleton> rig,std::span<const PoseStage> stages){
        using Out=Result<PosePipeline>;if(!rig||stages.size()>MaxPoseStages)return Out::Failure("animation.pose_plan_extent","A pose plan requires a prepared rig and bounded stage count.");
        try{PosePipeline plan;plan._rig=std::move(rig);
            for(const auto& stage:stages){if(static_cast<unsigned>(stage.Kind)>static_cast<unsigned>(PoseStageKind::TwoBoneIK)||stage.Input>=MaxPoseStages)return Out::Failure("animation.pose_stage_invalid","The pose stage kind or input is invalid.");Operation op{stage.Kind,stage.Input,0,0,0,stage.Mask};
                if(!op.Mask.empty()){if(op.Mask.size()!=plan._rig->Bones.size()||!std::all_of(op.Mask.begin(),op.Mask.end(),[](float n){return std::isfinite(n)&&n>=0&&n<=1;}))return Out::Failure("animation.pose_mask_invalid","A pose mask must match the bound skeleton and contain finite weights.");}
                if(stage.Kind==PoseStageKind::TwoBoneIK||stage.Kind==PoseStageKind::OverrideLocal){const auto tip=plan._rig->Indices.find(stage.Tip);if(tip==plan._rig->Indices.end())return Out::Failure("animation.bone_missing","The bound bone identity is absent from this skeleton.");op.Tip=tip->second;}
                if(stage.Kind==PoseStageKind::TwoBoneIK){const auto root=plan._rig->Indices.find(stage.Root),middle=plan._rig->Indices.find(stage.Middle);
                    if(root==plan._rig->Indices.end()||middle==plan._rig->Indices.end()||plan._rig->Parents[op.Tip]!=static_cast<std::int32_t>(middle->second)||plan._rig->Parents[middle->second]!=static_cast<std::int32_t>(root->second))return Out::Failure("animation.ik_chain_invalid","A two-bone IK stage requires its exact parent-connected root, middle and tip.");op.Root=root->second;op.Middle=middle->second;}
                plan._operations.push_back(std::move(op));}return Out::Success(std::move(plan));
        }catch(...){return Out::Failure("animation.pose_plan_allocation","Could not retain the complete pose plan.");}
    }
    Result<void> Evaluate(std::uint64_t identity,std::uint64_t revision,std::uint64_t tick,std::span<const Sample> source,
        std::span<const PoseStageInput> inputs,ProcessedPose& output)const{
        if(!_rig||identity!=_rig->Identity||revision!=_rig->Revision||!tick||source.size()!=_rig->Bones.size())return Result<void>::Failure("animation.pose_binding_stale","The pose no longer belongs to the original skeleton identity, revision or extent.");
        try{ProcessedPose candidate;candidate.SkeletonIdentity=identity;candidate.SkeletonRevision=revision;candidate.Tick=tick;candidate.Local.assign(source.begin(),source.end());
            if(!Forward(*_rig,candidate))return Result<void>::Failure("animation.pose_invalid","The input pose contains invalid transforms.");
            for(const auto& op:_operations){if(op.Input>=inputs.size())return Result<void>::Failure("animation.pose_input_missing","A prepared pose stage has no complete input.");const auto& input=inputs[op.Input];
                if(!std::isfinite(input.Weight)||input.Weight<0||input.Weight>1)return Result<void>::Failure("animation.pose_weight_invalid","Pose weights must be finite values in [0,1].");if(input.Weight==0)continue;
                if(op.Kind==PoseStageKind::TwoBoneIK){if(!Solve(*_rig,op,input,candidate))return Result<void>::Failure("animation.ik_input_invalid","IK requires a finite reachable direction and a nonsingular uniformly scaled chain.");continue;}
                if(op.Kind==PoseStageKind::OverrideLocal){auto value=input.Local;if(!pose_math::Valid(value))return Result<void>::Failure("animation.pose_override_invalid","The local pose override is invalid.");auto& old=candidate.Local[op.Tip];old.Translation=pose_math::Add(old.Translation,pose_math::Mul(pose_math::Sub(value.Translation,old.Translation),input.Weight));old.Scale=pose_math::Add(old.Scale,pose_math::Mul(pose_math::Sub(value.Scale,old.Scale),input.Weight));old.Rotation=pose_math::Slerp(old.Rotation,value.Rotation,input.Weight);continue;}
                if(input.Pose.size()!=candidate.Local.size())return Result<void>::Failure("animation.pose_layer_extent","A pose layer must match the bound bone order and count.");
                for(std::size_t i=0;i<candidate.Local.size();++i){auto value=input.Pose[i];if(!pose_math::Valid(value))return Result<void>::Failure("animation.pose_layer_invalid","A pose layer contains invalid transforms.");const auto weight=input.Weight*(op.Mask.empty()?1:op.Mask[i]);auto& old=candidate.Local[i];const auto& reference=_rig->Reference[i];
                    if(op.Kind==PoseStageKind::Blend){old.Translation=pose_math::Add(old.Translation,pose_math::Mul(pose_math::Sub(value.Translation,old.Translation),weight));old.Scale=pose_math::Add(old.Scale,pose_math::Mul(pose_math::Sub(value.Scale,old.Scale),weight));old.Rotation=pose_math::Slerp(old.Rotation,value.Rotation,weight);}
                    else{if(std::abs(reference.Scale.X)<1e-8f||std::abs(reference.Scale.Y)<1e-8f||std::abs(reference.Scale.Z)<1e-8f)return Result<void>::Failure("animation.additive_reference_invalid","An additive reference scale is singular.");old.Translation=pose_math::Add(old.Translation,pose_math::Mul(pose_math::Sub(value.Translation,reference.Translation),weight));old.Rotation=pose_math::Multiply(pose_math::Slerp({},pose_math::Multiply(value.Rotation,pose_math::Conjugate(reference.Rotation)),weight),old.Rotation);old.Scale={old.Scale.X*(1+weight*(value.Scale.X/reference.Scale.X-1)),old.Scale.Y*(1+weight*(value.Scale.Y/reference.Scale.Y-1)),old.Scale.Z*(1+weight*(value.Scale.Z/reference.Scale.Z-1))};}
                }
            }
            if(!Forward(*_rig,candidate))return Result<void>::Failure("animation.pose_result_invalid","The completed pose is invalid.");output=std::move(candidate);return Result<void>::Success();
        }catch(...){return Result<void>::Failure("animation.pose_evaluation_allocation","Pose evaluation could not prepare its complete candidate; the published pose is unchanged.");}
    }
};
}
