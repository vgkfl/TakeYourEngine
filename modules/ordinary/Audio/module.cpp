#include "base/AudioWorld.hpp"

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <array>

namespace {

using namespace tye;

class AudioControl final {
public:
    explicit AudioControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _domain(context.World,
                  ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {}

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept {
        _domain.Reset();
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }

    audio::World& Domain() noexcept { return _domain; }

private:
    WorldHandle _world;
    audio::World _domain;
};

const audio::AudioControlApi AudioInterface{
    [](void* instance, const float* samples, std::uint32_t frames,
       audio::ClipHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().CreateClip(
                              samples, frames, output) : audio::Invalid;
    },
    [](void* instance, audio::ClipHandle handle) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().DestroyClip(
                              handle) : audio::Invalid;
    },
    [](void* instance, audio::ClipHandle clip, float gain,
       audio::VoiceHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().Play(
                              clip, gain, output) : audio::Invalid;
    },
    [](void* instance, audio::VoiceHandle handle) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().Stop(
                              handle) : audio::Invalid;
    },
    [](void* instance, float* output, std::uint32_t frames) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().Mix(
                              output, frames) : audio::Invalid;
    },
    [](void* instance, audio::AudioStats* output) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().Describe(
                              output) : audio::Invalid;
    },
    [](void* instance, const float* samples, std::uint32_t frames, std::uint32_t channels,
       std::uint32_t rate, audio::ClipHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().CreatePcmClip(samples, frames, channels, rate, output) : audio::Invalid;
    },
    [](void* instance, audio::ClipHandle clip, const audio::VoiceParams* params, audio::VoiceHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().PlayVoice(clip, params, output) : audio::Invalid;
    },
    [](void* instance, audio::VoiceHandle voice, const audio::VoiceParams* params) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().UpdateVoice(voice, params) : audio::Invalid;
    },
    [](void* instance, const audio::Listener* listener) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().SetListener(listener) : audio::Invalid;
    },
    [](void* instance, float* output, std::uint32_t frames) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().MixStereo(output, frames) : audio::Invalid;
    },
    [](void* instance, std::uint32_t channels, std::uint32_t rate, audio::ClipHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().CreateStream(channels, rate, output) : audio::Invalid;
    },
    [](void* instance, audio::ClipHandle clip, const float* samples, std::uint32_t frames, std::uint32_t end) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().AppendStream(clip, samples, frames, end) : audio::Invalid;
    },
    [](void* instance, const audio::OutputSettings* settings) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().ConfigureOutput(settings) : audio::Invalid;
    },
    [](void* instance) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().OpenDevice() : audio::Invalid;
    },
    [](void* instance, std::uint32_t frames) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().Submit(frames) : audio::Invalid;
    },
    [](void* instance) noexcept -> std::uint32_t {
        return instance ? static_cast<AudioControl*>(instance)->Domain().CloseDevice() : audio::Invalid;
    },
    [](void* instance,audio::ClipHandle clip,const audio::VoiceParams* params,module::ClientRetirementToken* client,audio::VoiceHandle* output) noexcept -> std::uint32_t {
        return instance?static_cast<AudioControl*>(instance)->Domain().PlayOwnedVoice(clip,params,client,output):audio::Invalid;
    },
    [](void* instance) noexcept -> std::uint32_t {return instance?static_cast<AudioControl*>(instance)->Domain().CollectRetiredClients():audio::Invalid;},
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<AudioControl>(
        audio::AudioControlApi::TyeControlType,
        {"Audio World Control", sizeof("Audio World Control") - 1},
        abi::ObjectScope::World, abi::ControlAccessWrite,
        audio::AudioControlApi::TyeInterfaceVersion,
        sizeof(audio::AudioControlApi), audio::AudioControlApi::TyeContractHash,
        &AudioInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.audio", sizeof("tye.audio") - 1},
    {"Audio", sizeof("Audio") - 1},
    {"0.2.0", sizeof("0.2.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
