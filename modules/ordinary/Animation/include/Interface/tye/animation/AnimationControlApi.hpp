#ifndef TYE_ANIMATION_CONTROL_API_HPP
#define TYE_ANIMATION_CONTROL_API_HPP

#include <Animation/include/Interface/tye/animation/AnimationTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/module/ClientRetirementToken.hpp>

namespace tye::animation {

using PreparedClipHandle = std::uint64_t;

struct AnimationControlApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.animation.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 4;
    static constexpr std::uint64_t TyeContractHash = 0x55e6c9a013b7f42dull;

    std::uint32_t (*Sample)(void*, const ClipReader*, double, double,
                            MotionFrame*) noexcept = nullptr;
    // Prepare copies and validates all borrowed data. Handles belong to this
    // Control instance. Release replaced handles; Control destruction also
    // reclaims any handles that remain.
    std::uint32_t (*PrepareClip)(void*, const ClipReader*,
                                 PreparedClipHandle*) noexcept = nullptr;
    std::uint32_t (*SamplePrepared)(void*, PreparedClipHandle, double, double,
                                    MotionFrame*) noexcept = nullptr;
    std::uint32_t (*ReleasePrepared)(void*, PreparedClipHandle) noexcept = nullptr;
    // The client owns one marker reference until CommitQuiesce or destruction.
    // The provider retains another until release, retirement sweep, or teardown.
    std::uint32_t (*PrepareClipTagged)(
        void*, const ClipReader*, tye::module::ClientRetirementToken*,
        PreparedClipHandle*) noexcept = nullptr;
    // The caller must establish matching skeleton identity, bone order and
    // coordinate convention before blending frames from different clips.
    // A failed call leaves the output frame and its pose array unchanged.
    std::uint32_t (*BlendFrames)(void*, const MotionFrame*, const MotionFrame*,
                                  float, MotionFrame*) noexcept = nullptr;
};

}  // namespace tye::animation

#endif
