#include <Physics/include/Interface/tye/physics/PhysicsControlApi.hpp>
#include <Audio/include/Interface/tye/audio/AudioControlApi.hpp>
#include <WAV/include/Data/tye/wav/PcmData.hpp>
#include <WAV/include/Support/tye/wav/PcmDataCatalog.hpp>
#include <WavView/include/Interface/tye/wav/PcmView.h>
#include <type_traits>

static_assert(tye::physics::PhysicsControlApi::TyeInterfaceVersion == 4);
static_assert(tye::audio::AudioControlApi::TyeInterfaceVersion == 3);
static_assert(std::is_trivially_copyable_v<tye::physics::BodyDesc>);
static_assert(sizeof(TyeWavPcmInfoV1)==16 && TYE_WAV_VIEW_VERSION==1);
static_assert(std::is_trivially_copyable_v<tye::audio::VoiceParams>);
int main() {
    const tye::physics::BodyDesc body{};
    const tye::audio::VoiceParams voice{};
    const tye::wav::Pcm pcm{};
    return body.Mass == 1 && voice.Pitch == 1 && pcm.Rate == 48000 ? 0 : 1;
}
