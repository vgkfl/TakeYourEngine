#ifndef TYE_ANIMATION_ANIMATION_TYPES_HPP
#define TYE_ANIMATION_ANIMATION_TYPES_HPP

#include <cstdint>
#include <type_traits>

namespace tye::animation {

struct Vec3 final { float X = 0.0f, Y = 0.0f, Z = 0.0f; };
struct Quat final { float X = 0.0f, Y = 0.0f, Z = 0.0f, W = 1.0f; };

struct ClipInfo final {
    float DurationSeconds = 0.0f;
    std::uint32_t BoneCount = 0;
    std::int32_t RootMotionBoneIndex = -1;
    Vec3 CycleDelta;
};

struct Track final {
    std::uint32_t BoneIndex = 0;
    std::uint32_t FirstSample = 0;
    std::uint32_t SampleCount = 0;
};

struct Sample final {
    float TimeSeconds = 0.0f;
    Vec3 Translation;
    Quat Rotation;
    Vec3 Scale{1.0f, 1.0f, 1.0f};
};

// Read callbacks must return false for an unavailable index. They are called
// synchronously and their Context is never retained by Animation.
struct ClipReader final {
    ClipInfo Info;
    std::uint64_t TrackCount = 0;
    std::uint64_t SampleCount = 0;
    void* Context = nullptr;
    bool (*ReadTrack)(void*, std::uint64_t, Track*) noexcept = nullptr;
    bool (*ReadSample)(void*, std::uint64_t, Sample*) noexcept = nullptr;
};

// The caller owns LocalPose and must provide at least Info.BoneCount entries.
// On failure the whole MotionFrame, including its pose array, is unchanged.
struct MotionFrame final {
    Sample* LocalPose = nullptr;
    std::uint32_t PoseCapacity = 0;
    std::uint32_t PoseCount = 0;
    Vec3 DeltaMeters;
    Quat DeltaRotation;
};

static_assert(std::is_standard_layout_v<Track> && std::is_trivially_copyable_v<Track>);
static_assert(std::is_standard_layout_v<Sample> && std::is_trivially_copyable_v<Sample>);

}  // namespace tye::animation

#endif  // TYE_ANIMATION_ANIMATION_TYPES_HPP
