#ifndef TYE_MODULES_ANIMATION_CORE_CLIP_SAMPLER_HPP
#define TYE_MODULES_ANIMATION_CORE_CLIP_SAMPLER_HPP

#include <Animation/include/Interface/tye/animation/AnimationTypes.hpp>

#include <memory>

namespace tye::animation {

class PreparedClip;
using PreparedClipPtr = std::shared_ptr<const PreparedClip>;

// Validates and owns a snapshot of the reader's contents. The reader and its
// Context can be released immediately after this call returns.
PreparedClipPtr PrepareClip(const ClipReader& clip) noexcept;

// Times are unwrapped seconds since this clip began, not modulo clip duration.
// On failure, output is unchanged.
bool SampleMotion(
    const ClipReader& clip,
    double previousSeconds,
    double currentSeconds,
    MotionFrame& output) noexcept;

bool SampleMotion(
    const PreparedClip& clip,
    double previousSeconds,
    double currentSeconds,
    MotionFrame& output) noexcept;

// Both inputs must use the same skeleton and bone order, established by the
// caller. Blends extracted root motion and the already root-consumed poses.
// On failure, output is unchanged, including when it aliases an input pose.
bool BlendMotionFrames(const MotionFrame& source,
                       const MotionFrame& target,
                       float targetWeight,
                       MotionFrame& output) noexcept;

}  // namespace tye::animation

#endif  // TYE_MODULES_ANIMATION_CORE_CLIP_SAMPLER_HPP
