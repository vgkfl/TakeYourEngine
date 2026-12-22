#pragma once
#include <cstdint>
#include <vector>

namespace tye::wav {
// Interleaved normalized float32 PCM. The portable codec writes IEEE754 LE;
// this native representation is selected only with matching build identity.
struct Pcm final {
    static constexpr const char* TyeStableTypeName = "tye.audio.pcm";
    std::uint32_t Rate = 48000;
    std::uint32_t Channels = 1;
    std::uint32_t Frames = 0;
    std::vector<float> Samples;
};
inline constexpr std::uint32_t MaxPcmFrames = 2'880'000;
} // namespace tye::wav
