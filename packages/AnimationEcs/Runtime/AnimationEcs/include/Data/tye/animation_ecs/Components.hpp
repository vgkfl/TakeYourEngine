#pragma once
#include <cstdint>
namespace tye::animation_ecs {
// Stable author binding only. The actor's original pose owner retains arrays,
// immutable output and evaluation lifetime; no pose/GPU pointers are stored here.
struct SkeletonInstance final {
    std::uint64_t AssetHigh=0,AssetLow=0;
    std::uint32_t Enabled=1,Reserved=0;
};
enum class BoneBindingMode:std::uint32_t {Follow=0,TwoBoneIK=1,OverrideLocal=2};
// The nearest ancestor with SkeletonInstance supplies the original owner.
// Bone keys are resolved against that owner's skeleton identity/revision once.
// Follow is output-only; control modes are inputs to the pose pipeline.
struct BoneBinding final {
    std::uint64_t Bone=0,Root=0,Middle=0;
    std::uint32_t Mode=0,Enabled=1;
    float Weight=1;
};
}
