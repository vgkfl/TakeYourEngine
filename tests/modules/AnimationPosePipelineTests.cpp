#include <Animation/include/Support/tye/animation/PosePipeline.hpp>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace tye;using namespace tye::animation;
namespace {
void Check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
Sample Local(Vec3 p){Sample value;value.Translation=p;value.Scale={1,1,1};return value;}
bool Near(Vec3 a,Vec3 b,float epsilon=1e-4f){return pose_math::Length(pose_math::Sub(a,b))<epsilon;}
}
int main(){try{
    const std::array<BoneId,4> ids{10,11,12,13};const std::array<std::int32_t,4> parents{-1,0,1,0};
    std::array reference{Local({0,0,0}),Local({0,-1,0}),Local({0,-1,0}),Local({0,1,0})};
    auto rig=PoseSkeleton::Prepare(101,7,ids,parents,reference);Check(bool(rig),"prepare the exact rig topology and reference pose");
    PoseStage ik;ik.Kind=PoseStageKind::TwoBoneIK;ik.Root=10;ik.Middle=11;ik.Tip=12;
    auto plan=PosePipeline::Prepare(rig.Value(),std::span(&ik,1));Check(bool(plan),"prepare an IK stage against original bone identities");
    PoseStageInput target;target.Target={.5f,-1.5f,0};target.Pole={0,-1,1};
    ProcessedPose output;Check(bool(plan.Value().Evaluate(101,7,1,reference,std::span(&target,1),output)),"evaluate a reachable two-bone IK target");
    const auto root=pose_math::Position(output.Model[0]),mid=pose_math::Position(output.Model[1]),tip=pose_math::Position(output.Model[2]);
    Check(Near(tip,target.Target)&&mid.Z>0&&std::abs(pose_math::Length(pose_math::Sub(mid,root))-1)<1e-4f&&std::abs(pose_math::Length(pose_math::Sub(tip,mid))-1)<1e-4f,"IK missed the target, ignored its pole or changed bone lengths");
    const auto retained=output;target.Target={0,-8,0};Check(bool(plan.Value().Evaluate(101,7,2,reference,std::span(&target,1),output))&&std::abs(pose_math::Length(pose_math::Position(output.Model[2]))-2)<.001f,"unreachable target stretched the rig instead of clamping");
    target.Weight=0;Check(plan.Value().Evaluate(101,7,3,reference,std::span(&target,1),output)&&Near(pose_math::Position(output.Model[2]),{0,-2,0}),"zero IK weight changed the input pose");
    target.Weight=1;target.Target={.5f,-1.5f,0};target.SetTipRotation=true;target.Rotation=pose_math::FromTo({0,1,0},{.2f,1,0});
    Check(plan.Value().Evaluate(101,7,4,reference,std::span(&target,1),output)&&Near(pose_math::Rotate(output.ModelRotations[2],{0,1,0}),pose_math::Rotate(target.Rotation,{0,1,0})),"IK did not preserve the explicitly requested tip orientation");
    const auto before=output;target.Target.X=std::numeric_limits<float>::quiet_NaN();
    Check(!plan.Value().Evaluate(101,7,5,reference,std::span(&target,1),output)&&output.Tick==before.Tick&&output.Model==before.Model,"invalid IK published a partial pose");
    Check(!plan.Value().Evaluate(101,8,5,reference,std::span(&target,1),output)&&output.Model==before.Model,"stale rig revision published through an old binding");
    auto singular=reference;singular[0].Scale={1,2,1};target.Target={.5f,-1.5f,0};Check(!plan.Value().Evaluate(101,7,5,singular,std::span(&target,1),output)&&output.Model==before.Model,"unsupported sheared IK chain changed the previous output");
    auto bad=parents;bad[0]=1;Check(!PoseSkeleton::Prepare(101,7,ids,bad,reference),"cyclic/non-topological rig was accepted");
    auto duplicate=ids;duplicate[3]=10;Check(!PoseSkeleton::Prepare(101,7,duplicate,parents,reference),"duplicate bone identity was accepted");
    auto disconnected=ik;disconnected.Middle=13;Check(!PosePipeline::Prepare(rig.Value(),std::span(&disconnected,1)),"disconnected two-bone chain was accepted");
    auto layer=reference;layer[3].Translation={2,1,0};
    PoseStage blend;blend.Kind=PoseStageKind::Blend;blend.Mask={0,0,0,1};PoseStage additive=blend;additive.Kind=PoseStageKind::Additive;additive.Input=1;
    const std::array stages{blend,additive};auto layered=PosePipeline::Prepare(rig.Value(),stages);Check(bool(layered),"prepare masked and additive layers");
    std::array<PoseStageInput,2> inputs;inputs[0].Weight=.5f;inputs[0].Pose=layer;inputs[1].Weight=.25f;inputs[1].Pose=layer;
    Check(layered.Value().Evaluate(101,7,6,reference,inputs,output)&&Near(output.Local[3].Translation,{1.5f,1,0})&&Near(output.Local[1].Translation,reference[1].Translation),"masked/additive layers changed unrelated bones or used the wrong reference pose");
    auto isolated=output;inputs[0].Pose=output.Local;inputs[1].Weight=0;
    Check(layered.Value().Evaluate(101,7,7,output.Local,inputs,output)&&output.Tick==7&&isolated.Tick==6,"aliased pose evaluation mutated a retained prior snapshot");
    Check(retained.Tick==1&&Near(pose_math::Position(retained.Model[2]),{.5f,-1.5f,0}),"later evaluation mutated the original retained pose");
    std::cout<<"Pose pipeline: prepared identity/topology, masked/additive layers, weighted IK/pole/tip orientation, reach clamp, stale/invalid refusal and immutable publication=ok\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
