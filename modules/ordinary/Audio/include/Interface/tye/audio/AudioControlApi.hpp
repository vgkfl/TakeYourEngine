#ifndef TYE_AUDIO_CONTROL_API_HPP
#define TYE_AUDIO_CONTROL_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/module/ClientRetirementToken.hpp>

namespace tye::audio {

inline constexpr std::uint32_t SampleRate = 48'000;
inline constexpr std::uint32_t MaxClips = 16;
inline constexpr std::uint32_t MaxClipFrames = 48'000;
inline constexpr std::uint32_t MaxVoices = 64;
inline constexpr std::uint32_t MaxMixFrames = 4096;
inline constexpr std::uint32_t MaxQueuedFrames = 3 * MaxMixFrames;

enum ResultCode : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Full = 3,
    Missing = 4,
    Exhausted = 5,
    Unavailable = 6,
    DeviceError = 7,
};

struct Vec3 final { float X = 0, Y = 0, Z = 0; };

struct VoiceParams final {
    float Gain = 1;
    float Pitch = 1; // rate multiplier, [0.125,4]
    float Pan = 0;  // [-1,1], used by the spatial side of the blend
    float SpatialBlend = 0;
    Vec3 Position{};
    float MinDistance = 1;
    float MaxDistance = 100;
    std::uint32_t Loop = 0;
    std::uint32_t RampFrames = 128; // gain, pan and distance gain; pitch/loop/blend change immediately
};

struct Listener final {
    Vec3 Position{};
    Vec3 Right{1, 0, 0};
};

struct OutputSettings final {
    float Gain = 1;
    float LowPassHz = 0; // 0 bypasses the biquad low-pass filter
    float ThresholdDb = 0;
    float Ratio = 1;     // 1 bypasses compression
    float AttackMillis = 10;
    float ReleaseMillis = 100;
};

struct ClipHandle final {
    WorldHandle World{};
    ModuleGenerationOwner Owner{};
    std::uint64_t Instance = 0;
    std::uint64_t Serial = 0;

    friend bool operator==(const ClipHandle&, const ClipHandle&) = default;
};

struct VoiceHandle final {
    WorldHandle World{};
    ModuleGenerationOwner Owner{};
    std::uint64_t Instance = 0;
    std::uint64_t Serial = 0;

    friend bool operator==(const VoiceHandle&, const VoiceHandle&) = default;
};

struct AudioStats final {
    std::uint32_t Clips = 0;
    std::uint32_t Voices = 0;
    std::uint64_t MixedFrames = 0;
    std::uint64_t UnderrunFrames = 0;
    std::uint32_t DeviceOpen = 0;
    std::uint32_t QueuedFrames = 0;
};

struct AudioControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.audio.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 3;
    static constexpr std::uint64_t TyeContractHash = 0xa0759ec2f080d903ull;

    // Samples are copied; clip data and returned handles remain World-owned.
    std::uint32_t (*CreateClip)(void*, const float*, std::uint32_t,
                                ClipHandle*) noexcept = nullptr;
    std::uint32_t (*DestroyClip)(void*, ClipHandle) noexcept = nullptr;
    std::uint32_t (*Play)(void*, ClipHandle, float, VoiceHandle*) noexcept = nullptr;
    std::uint32_t (*Stop)(void*, VoiceHandle) noexcept = nullptr;
    // Deterministic offline mono output at SampleRate. No device is opened.
    std::uint32_t (*Mix)(void*, float*, std::uint32_t) noexcept = nullptr;
    std::uint32_t (*Describe)(void*, AudioStats*) noexcept = nullptr;
    // PCM is interleaved mono/stereo, 8--192 kHz; copied into a bounded slot.
    std::uint32_t (*CreatePcmClip)(void*, const float*, std::uint32_t frames,
                                  std::uint32_t channels, std::uint32_t rate,
                                  ClipHandle*) noexcept = nullptr;
    std::uint32_t (*PlayVoice)(void*, ClipHandle, const VoiceParams*, VoiceHandle*) noexcept = nullptr;
    std::uint32_t (*UpdateVoice)(void*, VoiceHandle, const VoiceParams*) noexcept = nullptr;
    std::uint32_t (*SetListener)(void*, const Listener*) noexcept = nullptr;
    // Writes exactly frames*2 floats at 48 kHz.
    std::uint32_t (*MixStereo)(void*, float*, std::uint32_t frames) noexcept = nullptr;
    // A stream uses one PCM ring slot and at most one active, non-looping voice.
    // Caller owns source IO/decoding/scheduling; input pointers are never retained.
    std::uint32_t (*CreateStream)(void*, std::uint32_t channels, std::uint32_t rate,
                                 ClipHandle*) noexcept = nullptr;
    std::uint32_t (*AppendStream)(void*, ClipHandle, const float*, std::uint32_t frames,
                                 std::uint32_t endOfStream) noexcept = nullptr;
    std::uint32_t (*ConfigureOutput)(void*, const OutputSettings*) noexcept = nullptr;
    // Explicit opt-in SDL device. Submit copies a stereo block, with bounded
    // backpressure and no module callback or worker. Failure preserves cursors.
    std::uint32_t (*OpenDevice)(void*) noexcept = nullptr;
    std::uint32_t (*Submit)(void*, std::uint32_t frames) noexcept = nullptr;
    std::uint32_t (*CloseDevice)(void*) noexcept = nullptr;
    std::uint32_t (*PlayOwnedVoice)(void*,ClipHandle,const VoiceParams*,module::ClientRetirementToken*,VoiceHandle*) noexcept=nullptr;
    std::uint32_t (*CollectRetiredClients)(void*) noexcept=nullptr;
};

}  // namespace tye::audio

#endif
