#include <Animation/core/ClipSampler.hpp>
#include "FbxClipReaderTestAdapter.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

namespace {

using tye::animation::MotionFrame;
using tye::fbx_data::Clip;
using tye::fbx_data::Quat;
using tye::fbx_data::Sample;
using tye::fbx_data::Track;
using tye::fbx_data::Vec3;

bool Near(float actual, float expected, float tolerance = 0.0001f) {
    return std::abs(actual - expected) <= tolerance;
}

bool Check(bool condition, const char* description) {
    if (!condition) std::fprintf(stderr, "FAILED: %s\n", description);
    return condition;
}

bool SampleViaTestAdapter(const Clip& clip, double previous,
                          double current, MotionFrame& frame) {
    tye::animation_test::FbxClipReader adapter(clip);
    return tye::animation::SampleMotion(adapter.Reader(), previous, current, frame);
}

Clip MakeClip() {
    Clip clip;
    clip.DurationSeconds = 1.0f;
    clip.SampleRate = 2.0f;
    clip.BoneCount = 2;
    clip.RootMotionBoneIndex = 1;
    clip.CycleDelta = {2.0f, 1.0f, 0.0f};
    clip.Tracks = {
        Track{0, {
            Sample{0.0f, {0.0f, 0.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f}},
            Sample{1.0f, {0.0f, 2.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f}},
        }},
        Track{1, {
            Sample{0.0f, {10.0f, 1.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f}},
            Sample{0.5f, {11.0f, 1.5f, 0.0f}, {}, {1.0f, 1.0f, 1.0f}},
            Sample{1.0f, {12.0f, 2.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f}},
        }},
    };
    return clip;
}

bool TranslationAndPose() {
    auto clip = MakeClip();
    std::vector<tye::animation::Sample> pose(clip.BoneCount);
    MotionFrame frame{};
    frame.LocalPose = pose.data();
    frame.PoseCapacity = static_cast<std::uint32_t>(pose.size());
    if (!Check(SampleViaTestAdapter(clip, 0.0, 0.25, frame),
               "sample first quarter")) return false;
    return Check(Near(frame.DeltaMeters.X, 0.5f), "first quarter delta") &&
           Check(Near(frame.DeltaMeters.Y, 0.0f), "root Y stays in pose") &&
           Check(Near(frame.LocalPose[0].Translation.Y, 0.5f), "other bone sampled") &&
           Check(Near(frame.LocalPose[1].Translation.X, 10.0f), "visual root X consumed") &&
           Check(Near(frame.LocalPose[1].Translation.Y, 1.25f), "visual root Y preserved");
}

bool WrapAndMultipleCycles() {
    const auto clip = MakeClip();
    std::vector<tye::animation::Sample> pose(clip.BoneCount);
    MotionFrame frame{};
    frame.LocalPose = pose.data();
    frame.PoseCapacity = static_cast<std::uint32_t>(pose.size());
    if (!Check(SampleViaTestAdapter(clip, 0.75, 1.25, frame),
               "sample crossing one cycle")) return false;
    if (!Check(Near(frame.DeltaMeters.X, 1.0f), "one-cycle delta") ||
        !Check(Near(frame.LocalPose[1].Translation.X, 10.0f),
               "wrapped visual root consumed")) return false;
    if (!Check(SampleViaTestAdapter(clip, 0.25, 3.25, frame),
               "sample crossing three cycles")) return false;
    return Check(Near(frame.DeltaMeters.X, 6.0f), "three-cycle delta") &&
           Check(SampleViaTestAdapter(clip, 0.0, 1.0, frame),
                 "sample exact cycle boundary") &&
           Check(Near(frame.DeltaMeters.X, 2.0f), "exact boundary delta");
}

bool RotationAcrossWrap() {
    auto clip = MakeClip();
    constexpr float halfTurn = 0.70710678f;
    clip.Tracks[1].Samples[1].Rotation = Quat{0.0f, halfTurn * 0.5f,
                                               0.0f, 0.93541435f};
    clip.Tracks[1].Samples[2].Rotation = Quat{0.0f, halfTurn,
                                               0.0f, halfTurn};
    std::vector<tye::animation::Sample> pose(clip.BoneCount);
    MotionFrame frame{};
    frame.LocalPose = pose.data();
    frame.PoseCapacity = static_cast<std::uint32_t>(pose.size());
    if (!Check(SampleViaTestAdapter(clip, 0.0, 1.0, frame),
               "sample root rotation cycle")) return false;
    return Check(Near(frame.DeltaRotation.Y, halfTurn, 0.0002f),
                 "cycle rotation extracted") &&
           Check(Near(frame.LocalPose[1].Rotation.W, 1.0f),
                 "visual root rotation consumed");
}

bool RotationAcrossNonCommutingWrap() {
    auto clip = MakeClip();
    constexpr float halfTurn = 0.70710678f;
    clip.Tracks[1].Samples[1].Rotation = Quat{halfTurn, 0.0f,
                                               0.0f, halfTurn};
    clip.Tracks[1].Samples[2].Rotation = Quat{0.0f, halfTurn,
                                               0.0f, halfTurn};
    std::vector<tye::animation::Sample> pose(clip.BoneCount);
    MotionFrame frame{};
    frame.LocalPose = pose.data();
    frame.PoseCapacity = static_cast<std::uint32_t>(pose.size());
    if (!Check(SampleViaTestAdapter(clip, 1.0, 1.5, frame),
               "sample non-commuting rotation after wrap")) return false;
    return Check(Near(frame.DeltaRotation.X, 0.0f, 0.0002f) &&
                 Near(frame.DeltaRotation.Z, -halfTurn, 0.0002f) &&
                 Near(frame.DeltaRotation.W, halfTurn, 0.0002f),
                 "cycle rotation conjugates the phase rotation");
}

bool InvalidLeavesOutputAlone() {
    auto clip = MakeClip();
    std::vector<tye::animation::Sample> pose(clip.BoneCount);
    MotionFrame frame{};
    frame.LocalPose = pose.data();
    frame.PoseCapacity = static_cast<std::uint32_t>(pose.size());
    frame.DeltaMeters = {77.0f, 0.0f, 0.0f};
    frame.PoseCount = 91;
    pose[0].Translation.X = 42.0f;
    if (!Check(!SampleViaTestAdapter(
                   clip, -1.0, 0.0, frame), "reject negative time") ||
        !Check(Near(frame.DeltaMeters.X, 77.0f), "negative time preserves output")) {
        return false;
    }
    if (!Check(!SampleViaTestAdapter(
                   clip, 2.0, 1.0, frame), "reject reversed time") ||
        !Check(!SampleViaTestAdapter(
                   clip, 0.0, std::numeric_limits<double>::infinity(), frame),
               "reject infinite time")) return false;
    clip.Tracks[1].BoneIndex = 0;
    if (!Check(!SampleViaTestAdapter(clip, 0.0, 0.5, frame),
               "reject duplicate bone tracks") ||
        !Check(Near(frame.DeltaMeters.X, 77.0f) && frame.PoseCount == 91 &&
                   Near(pose[0].Translation.X, 42.0f),
               "invalid clip preserves entire output")) return false;
    clip = MakeClip();
    tye::animation_test::FbxClipReader adapter(clip);
    auto reader = adapter.Reader();
    reader.ReadSample = [](void*, std::uint64_t,
                           tye::animation::Sample*) noexcept { return false; };
    return Check(!tye::animation::SampleMotion(reader, 0.0, 0.5, frame),
                 "reject expired sample reader") &&
           Check(Near(frame.DeltaMeters.X, 77.0f) && frame.PoseCount == 91 &&
                     Near(pose[0].Translation.X, 42.0f),
                 "expired reader preserves entire output");
}

bool PreparedClipOwnsValidatedSnapshot() {
    auto source = MakeClip();
    auto adapter = std::make_unique<tye::animation_test::FbxClipReader>(source);
    const auto prepared = tye::animation::PrepareClip(adapter->Reader());
    if (!Check(static_cast<bool>(prepared), "prepare valid clip")) return false;
    std::vector<tye::animation::Sample> livePose(source.BoneCount);
    std::vector<tye::animation::Sample> preparedPose(source.BoneCount);
    MotionFrame live{}, cached{};
    live.LocalPose = livePose.data();
    live.PoseCapacity = source.BoneCount;
    cached.LocalPose = preparedPose.data();
    cached.PoseCapacity = source.BoneCount;
    if (!Check(tye::animation::SampleMotion(adapter->Reader(), 0.25, 1.25, live),
               "sample source clip") ||
        !Check(tye::animation::SampleMotion(*prepared, 0.25, 1.25, cached),
               "sample prepared clip")) return false;
    if (!Check(Near(live.DeltaMeters.X, cached.DeltaMeters.X) &&
                   Near(live.DeltaRotation.W, cached.DeltaRotation.W) &&
                   Near(livePose[0].Translation.Y,
                        preparedPose[0].Translation.Y),
               "prepared and source motion agree")) return false;

    adapter->Samples[0].Translation.Y = 99.0f;
    adapter->Samples[1].TimeSeconds = std::numeric_limits<float>::quiet_NaN();
    if (!Check(!tye::animation::PrepareClip(adapter->Reader()),
               "changed invalid revision requires a new valid snapshot"))
        return false;
    adapter.reset();
    cached.PoseCount = 71;
    cached.DeltaMeters.X = 42.0f;
    preparedPose[0].Translation.Y = 55.0f;
    cached.PoseCapacity = 1;
    if (!Check(!tye::animation::SampleMotion(*prepared, 0.0, 0.5, cached),
               "prepared sample rejects insufficient capacity") ||
        !Check(cached.PoseCount == 71 && Near(cached.DeltaMeters.X, 42.0f) &&
                   Near(preparedPose[0].Translation.Y, 55.0f),
               "capacity failure preserves output")) return false;
    cached.PoseCapacity = source.BoneCount;
    if (!Check(!tye::animation::SampleMotion(*prepared, 0.5, 0.25, cached),
               "prepared sample rejects reversed time") ||
        !Check(cached.PoseCount == 71 && Near(cached.DeltaMeters.X, 42.0f) &&
                   Near(preparedPose[0].Translation.Y, 55.0f),
               "time failure preserves output")) return false;
    return Check(tye::animation::SampleMotion(*prepared, 0.25, 1.25, cached),
                 "prepared sample outlives source revision") &&
           Check(Near(cached.DeltaMeters.X, live.DeltaMeters.X) &&
                     Near(preparedPose[0].Translation.Y,
                          livePose[0].Translation.Y),
                 "source edits do not mutate prepared motion");
}

bool BlendedPoseAndRootMotion() {
    constexpr float halfTurn = 0.70710678f;
    std::vector<tye::animation::Sample> sourcePose(2), targetPose(2), outputPose(2);
    sourcePose[0].Translation = {2.0f, 0.0f, 0.0f};
    sourcePose[1].Scale = {1.0f, 1.0f, 1.0f};
    targetPose[0].Translation = {6.0f, 4.0f, 0.0f};
    targetPose[0].Rotation = {0.0f, halfTurn, 0.0f, halfTurn};
    targetPose[1].Scale = {3.0f, 5.0f, 7.0f};
    MotionFrame source{sourcePose.data(), 2, 2, {2.0f, 0.0f, 0.0f}, {}};
    MotionFrame target{targetPose.data(), 2, 2, {6.0f, 0.0f, 4.0f},
                       {0.0f, halfTurn, 0.0f, halfTurn}};
    MotionFrame output{outputPose.data(), 2, 0, {}, {}};
    if (!Check(tye::animation::BlendMotionFrames(source, target, 0.25f, output),
               "blend compatible motion frames")) return false;
    if (!Check(output.PoseCount == 2 &&
                   Near(outputPose[0].Translation.X, 3.0f) &&
                   Near(outputPose[0].Translation.Y, 1.0f) &&
                   Near(outputPose[1].Scale.X, 1.5f) &&
                   Near(outputPose[1].Scale.Y, 2.0f) &&
                   Near(output.DeltaMeters.X, 3.0f) &&
                   Near(output.DeltaMeters.Z, 1.0f) &&
                   Near(outputPose[0].Rotation.Y, 0.19509032f) &&
                   Near(output.DeltaRotation.W, 0.98078528f),
               "pose, rotation and extracted root motion blend")) return false;
    if (!Check(tye::animation::BlendMotionFrames(source, target, 0.0f, output) &&
                   Near(outputPose[0].Translation.X, 2.0f) &&
                   Near(output.DeltaMeters.X, 2.0f),
               "zero weight keeps source motion")) return false;
    if (!Check(tye::animation::BlendMotionFrames(source, target, 1.0f, output) &&
                   Near(outputPose[0].Translation.X, 6.0f) &&
                   Near(output.DeltaMeters.X, 6.0f),
               "unit weight keeps target motion")) return false;
    return Check(tye::animation::BlendMotionFrames(source, target, 0.5f,
                                                   source) &&
                     Near(sourcePose[0].Translation.X, 4.0f) &&
                     Near(source.DeltaMeters.X, 4.0f),
                 "source pose may alias blend output");
}

bool InvalidBlendLeavesOutputAlone() {
    std::vector<tye::animation::Sample> sourcePose(2), targetPose(2), outputPose(2);
    MotionFrame source{sourcePose.data(), 2, 2, {1.0f, 0.0f, 0.0f}, {}};
    MotionFrame target{targetPose.data(), 2, 2, {3.0f, 0.0f, 0.0f}, {}};
    MotionFrame output{outputPose.data(), 2, 77, {42.0f, 0.0f, 0.0f}, {}};
    outputPose[0].Translation.X = 19.0f;
    auto unchanged = [&] {
        return output.PoseCount == 77 && Near(output.DeltaMeters.X, 42.0f) &&
               Near(outputPose[0].Translation.X, 19.0f);
    };
    targetPose[1].Translation.X = std::numeric_limits<float>::quiet_NaN();
    if (!Check(!tye::animation::BlendMotionFrames(source, target, 0.5f, output) &&
                   unchanged(), "late invalid bone preserves output")) return false;
    targetPose[1] = {};
    if (!Check(!tye::animation::BlendMotionFrames(source, target,
                    std::numeric_limits<float>::quiet_NaN(), output) && unchanged(),
               "nonfinite blend weight preserves output")) return false;
    if (!Check(!tye::animation::BlendMotionFrames(source, target, 1.1f, output) &&
                   unchanged(), "out-of-range weight preserves output")) return false;
    target.PoseCount = 1;
    if (!Check(!tye::animation::BlendMotionFrames(source, target, 0.5f, output) &&
                   unchanged(), "mismatched pose count preserves output")) return false;
    target.PoseCount = 2;
    output.PoseCapacity = 1;
    if (!Check(!tye::animation::BlendMotionFrames(source, target, 0.5f,
                                                  output) && unchanged(),
               "insufficient pose capacity preserves output")) return false;
    output.PoseCapacity = 1'000'001;
    source.PoseCount = source.PoseCapacity = 1'000'001;
    target.PoseCount = target.PoseCapacity = 1'000'001;
    return Check(!tye::animation::BlendMotionFrames(source, target, 0.5f,
                                                     output) && unchanged(),
                 "oversized pose rejects before reading input");
}

bool RotationValidationAndEndpoints() {
    auto clip = MakeClip();
    clip.Tracks[0].Samples[0].Rotation = {0,0,0,0};
    tye::animation_test::FbxClipReader invalid(clip);
    std::vector<tye::animation::Sample> pose(2);
    pose[0].Translation.X=42;
    MotionFrame output{pose.data(),2,77,{19,0,0},{}};
    if (!Check(!tye::animation::PrepareClip(invalid.Reader()) &&
        !tye::animation::SampleMotion(invalid.Reader(),0,0,output) &&
        output.PoseCount==77 && output.DeltaMeters.X==19 && pose[0].Translation.X==42,
        "zero quaternion rejects before publishing any output")) return false;
    clip.Tracks[0].Samples[0].Rotation = {0,1e-20f,0,1e-20f};
    tye::animation_test::FbxClipReader degenerate(clip);
    if (!Check(!tye::animation::PrepareClip(degenerate.Reader()),"near-zero quaternion rejects")) return false;
    clip=MakeClip();
    for (auto& sample:clip.Tracks[0].Samples) sample.Rotation={0,2,0,2};
    tye::animation_test::FbxClipReader valid(clip);
    const auto prepared=tye::animation::PrepareClip(valid.Reader());
    if (!Check(bool(prepared),"non-unit valid rotations normalize during preparation")) return false;
    for (const double phase:{0.,.0001,.5,1.,1.5,7.}) {
        if (!Check(tye::animation::SampleMotion(*prepared,0,phase,output) &&
            Near(pose[0].Rotation.Y,.70710678f) && Near(pose[0].Rotation.W,.70710678f),
            "keyframes, interpolation and repeated cycles keep the same normalized rotation")) return false;
    }
    std::vector<tye::animation::Sample> sourcePose(2),targetPose(2);
    MotionFrame source{sourcePose.data(),2,2,{},{}},target{targetPose.data(),2,2,{},{}};
    targetPose[1].Rotation={0,0,0,0};
    output.PoseCount=77;output.DeltaMeters.X=19;pose[0].Translation.X=42;
    if (!Check(!tye::animation::BlendMotionFrames(source,target,.5f,output) &&
        output.PoseCount==77 && output.DeltaMeters.X==19 && pose[0].Translation.X==42,
        "invalid blend rotation preserves the complete old output")) return false;
    targetPose[1]={};target.DeltaRotation={0,0,0,0};
    return Check(!tye::animation::BlendMotionFrames(source,target,.5f,output),
        "invalid extracted rotation rejects before blending");
}

}  // namespace

int main() {
    for (const auto count : {256u,257u}) {
        auto clip=MakeClip();const auto samples=clip.Tracks[0].Samples;
        clip.BoneCount=count;clip.Tracks.resize(count);
        for(unsigned i=0;i<count;++i){clip.Tracks[i].BoneIndex=i;clip.Tracks[i].Samples=samples;}
        tye::animation_test::FbxClipReader reader(clip);
        const auto prepared=tye::animation::PrepareClip(reader.Reader());
        std::vector<tye::animation::Sample> pose(count);
        MotionFrame frame{pose.data(),count,0,{},{}};
        if(!Check(prepared && tye::animation::SampleMotion(*prepared,0,.25,frame) && frame.PoseCount==count,
                  "stack and large-skeleton scratch boundaries sample successfully") ||
           !Check(tye::animation::BlendMotionFrames(frame,frame,.5,frame) && Near(pose.back().Translation.Y,.5f),
                  "stack and large-skeleton blend preserve aliased input"))return 1;
    }
    return RotationValidationAndEndpoints() && TranslationAndPose() && WrapAndMultipleCycles() &&
           RotationAcrossWrap() && RotationAcrossNonCommutingWrap() &&
           InvalidLeavesOutputAlone() &&
           PreparedClipOwnsValidatedSnapshot() &&
           BlendedPoseAndRootMotion() &&
           InvalidBlendLeavesOutputAlone() ? 0 : 1;
}
