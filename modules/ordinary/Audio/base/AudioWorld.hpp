#ifndef TYE_AUDIO_PRIVATE_WORLD_HPP
#define TYE_AUDIO_PRIVATE_WORLD_HPP

#include <Audio/include/Interface/tye/audio/AudioControlApi.hpp>

#include <array>
#include <mutex>
#include <vector>

namespace tye::audio {

class World final {
public:
    World(WorldHandle world, ModuleGenerationOwner owner);
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t CreateClip(const float* samples, std::uint32_t frames,
                             ClipHandle* output) noexcept;
    std::uint32_t DestroyClip(ClipHandle handle) noexcept;
    std::uint32_t Play(ClipHandle clip, float gain,
                       VoiceHandle* output) noexcept;
    std::uint32_t Stop(VoiceHandle handle) noexcept;
    std::uint32_t Mix(float* output, std::uint32_t frames) noexcept;
    std::uint32_t Describe(AudioStats* output) const noexcept;
    void Reset() noexcept;
    std::uint32_t CreatePcmClip(const float*, std::uint32_t frames,
                               std::uint32_t channels, std::uint32_t rate, ClipHandle*) noexcept;
    std::uint32_t PlayVoice(ClipHandle, const VoiceParams*, VoiceHandle*,module::ClientRetirementToken* client=nullptr) noexcept;
    std::uint32_t PlayOwnedVoice(ClipHandle,const VoiceParams*,module::ClientRetirementToken*,VoiceHandle*) noexcept;
    std::uint32_t CollectRetiredClients() noexcept;
    std::uint32_t UpdateVoice(VoiceHandle, const VoiceParams*) noexcept;
    std::uint32_t SetListener(const Listener*) noexcept;
    std::uint32_t MixStereo(float*, std::uint32_t frames) noexcept;
    std::uint32_t CreateStream(std::uint32_t channels, std::uint32_t rate, ClipHandle*) noexcept;
    std::uint32_t AppendStream(ClipHandle, const float*, std::uint32_t frames, std::uint32_t end) noexcept;
    std::uint32_t ConfigureOutput(const OutputSettings*) noexcept;
    std::uint32_t OpenDevice() noexcept;
    std::uint32_t Submit(std::uint32_t frames) noexcept;
    std::uint32_t CloseDevice() noexcept;

private:
    struct Clip final {
        ClipHandle Handle{};
        std::vector<float> Samples;
        std::uint32_t Frames = 0;
        bool Active = false;
        std::uint32_t Channels = 1, Rate = SampleRate;
        bool Streaming = false, End = false;
        std::uint64_t Read = 0, Written = 0;
    };
    struct Voice final {
        VoiceHandle Handle{};
        ClipHandle ClipId{};
        std::uint32_t ClipSlot = 0;
        double Cursor = 0;
        VoiceParams Params{};
        float Gain = 1, Pan = 0, SpatialGain = 1;
        std::uint32_t Ramp = 0;
        bool Active = false;
    };
    struct Dsp final {
        float B0 = 1, B1 = 0, B2 = 0, A1 = 0, A2 = 0;
        std::array<float, 2> Z1{}, Z2{};
        float Envelope = 0;
    };

    void SweepClients() noexcept;
    std::array<module::ClientRetirementToken*,MaxVoices> _voiceClients{};

    bool Owns(ClipHandle handle) const noexcept;
    bool Owns(VoiceHandle handle) const noexcept;
    void Render(float*, std::uint32_t frames, std::uint32_t channels) noexcept;
    void RetireStreamFrames() noexcept;
    void CloseDeviceLocked() noexcept;

    WorldHandle _world;
    ModuleGenerationOwner _owner;
    std::uint64_t _instance = 0;
    std::uint64_t _nextClipSerial = 1;
    std::uint64_t _nextVoiceSerial = 1;
    mutable std::mutex _mutex;
    std::array<Clip, MaxClips> _clips;
    std::array<Voice, MaxVoices> _voices;
    std::uint64_t _mixedFrames = 0;
    std::uint64_t _underrunFrames = 0;
    Listener _listener{};
    OutputSettings _output{};
    Dsp _dsp{};
    void* _device = nullptr;
    bool _audioInitialized = false;
    std::array<float, MaxMixFrames * 2> _deviceBlock{};
};

}  // namespace tye::audio

#endif
