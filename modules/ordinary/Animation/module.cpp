#include <array>
#include <atomic>
#include <limits>
#include <mutex>
#include <unordered_map>

#include "core/ClipSampler.hpp"
#include <Animation/include/Interface/tye/animation/AnimationControlApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

namespace {

std::atomic<tye::animation::PreparedClipHandle> NextPreparedHandle{1};
constexpr std::size_t MaxPreparedClipsPerControl = 1024;
constexpr std::uint64_t MaxPreparedSamplesPerControl = 16'000'000;

class AnimationControl final {
public:
    explicit AnimationControl(const tye::abi::ObjectHostContext& context)
        : _world(context.World) {}
    ~AnimationControl() { ClearPrepared(); }

    std::uint32_t BindControl(const tye::abi::ControlBindContext& context,
                              tye::abi::ModuleError*) noexcept {
        return context.Scope == tye::abi::ObjectScope::World &&
               context.World == _world && _world.IsValid();
    }

    std::uint32_t PrepareQuiesce(const tye::abi::ObjectQuiesceContext&,
                                 tye::abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(tye::abi::QuiesceTransactionHandle,
                                tye::abi::ModuleError*) noexcept {
        std::lock_guard lock(_mutex);
        ClearPrepared();
        return 1;
    }
    std::uint32_t AbortQuiesce(tye::abi::QuiesceTransactionHandle,
                               tye::abi::ModuleError*) noexcept { return 1; }

    std::uint32_t Prepare(const tye::animation::ClipReader& reader,
                          tye::animation::PreparedClipHandle& output,
                          tye::module::ClientRetirementToken* owner = nullptr) noexcept {
        if (tye::module::IsClientRetirementTokenRetired(owner)) return 0;
        {
            std::lock_guard lock(_mutex);
            SweepRetired();
            if (_prepared.size() >= MaxPreparedClipsPerControl ||
                reader.SampleCount >
                    MaxPreparedSamplesPerControl - _preparedSamples) return 0;
        }
        auto clip = tye::animation::PrepareClip(reader);
        if (!clip) return 0;
        try {
            std::lock_guard lock(_mutex);
            SweepRetired();
            if (tye::module::IsClientRetirementTokenRetired(owner)) return 0;
            if (_prepared.size() >= MaxPreparedClipsPerControl ||
                reader.SampleCount >
                    MaxPreparedSamplesPerControl - _preparedSamples) return 0;
            auto next = NextPreparedHandle.load(std::memory_order_relaxed);
            for (;;) {
                if (next == std::numeric_limits<decltype(next)>::max())
                    return 0;
                if (NextPreparedHandle.compare_exchange_weak(
                        next, next + 1, std::memory_order_relaxed)) break;
            }
            _prepared.emplace(next, PreparedEntry{std::move(clip),
                                                   reader.SampleCount, owner});
            tye::module::RetainClientRetirementToken(owner);
            _preparedSamples += reader.SampleCount;
            output = next;
            return 1;
        } catch (...) {
            return 0;
        }
    }

    std::uint32_t SamplePrepared(
        tye::animation::PreparedClipHandle handle, double previous,
        double current, tye::animation::MotionFrame& output) noexcept {
        tye::animation::PreparedClipPtr clip;
        {
            std::lock_guard lock(_mutex);
            const auto it = _prepared.find(handle);
            if (it == _prepared.end() ||
                tye::module::IsClientRetirementTokenRetired(it->second.Owner))
                return 0;
            clip = it->second.Clip;
        }
        return tye::animation::SampleMotion(*clip, previous, current, output);
    }

    std::uint32_t Release(tye::animation::PreparedClipHandle handle) noexcept {
        std::lock_guard lock(_mutex);
        const auto it = _prepared.find(handle);
        if (it == _prepared.end()) return 0;
        _preparedSamples -= it->second.SampleCount;
        tye::module::ReleaseClientRetirementToken(it->second.Owner);
        _prepared.erase(it);
        return 1;
    }

private:
    struct PreparedEntry final {
        tye::animation::PreparedClipPtr Clip;
        std::uint64_t SampleCount = 0;
        tye::module::ClientRetirementToken* Owner = nullptr;
    };

    void SweepRetired() noexcept {
        for (auto it = _prepared.begin(); it != _prepared.end();) {
            if (!tye::module::IsClientRetirementTokenRetired(it->second.Owner)) {
                ++it;
                continue;
            }
            _preparedSamples -= it->second.SampleCount;
            tye::module::ReleaseClientRetirementToken(it->second.Owner);
            it = _prepared.erase(it);
        }
    }

    void ClearPrepared() noexcept {
        for (auto& [handle, entry] : _prepared)
            tye::module::ReleaseClientRetirementToken(entry.Owner);
        _prepared.clear();
        _preparedSamples = 0;
    }

    tye::WorldHandle _world;
    std::mutex _mutex;
    std::unordered_map<tye::animation::PreparedClipHandle,
                       PreparedEntry> _prepared;
    std::uint64_t _preparedSamples = 0;
};

const tye::animation::AnimationControlApi AnimationInterface{
    [](void* instance, const tye::animation::ClipReader* clip,
       double previous, double current,
       tye::animation::MotionFrame* output) noexcept -> std::uint32_t {
        return instance && clip && output &&
               tye::animation::SampleMotion(*clip, previous, current, *output);
    },
    [](void* instance, const tye::animation::ClipReader* clip,
       tye::animation::PreparedClipHandle* output) noexcept -> std::uint32_t {
        return instance && clip && output &&
               static_cast<AnimationControl*>(instance)->Prepare(*clip, *output);
    },
    [](void* instance, tye::animation::PreparedClipHandle handle,
       double previous, double current,
       tye::animation::MotionFrame* output) noexcept -> std::uint32_t {
        return instance && output &&
               static_cast<AnimationControl*>(instance)->SamplePrepared(
                   handle, previous, current, *output);
    },
    [](void* instance, tye::animation::PreparedClipHandle handle)
        noexcept -> std::uint32_t {
        return instance &&
               static_cast<AnimationControl*>(instance)->Release(handle);
    },
    [](void* instance, const tye::animation::ClipReader* clip,
       tye::module::ClientRetirementToken* owner,
       tye::animation::PreparedClipHandle* output) noexcept -> std::uint32_t {
        return instance && clip && owner && output &&
               static_cast<AnimationControl*>(instance)->Prepare(*clip, *output, owner);
    },
    [](void* instance, const tye::animation::MotionFrame* source,
       const tye::animation::MotionFrame* target, float weight,
       tye::animation::MotionFrame* output) noexcept -> std::uint32_t {
        return instance && source && target && output &&
               tye::animation::BlendMotionFrames(*source, *target, weight, *output);
    },
};

constexpr std::array<tye::abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<tye::abi::StringView, 0> HostServices{};
constexpr std::array<tye::abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    tye::abi::MakeHostInjectedTypedControlDescriptor<AnimationControl>(
        tye::animation::AnimationControlApi::TyeControlType,
        {"Animation World Control", sizeof("Animation World Control") - 1},
        tye::abi::ObjectScope::World,
        tye::abi::ControlAccessRead,
        tye::animation::AnimationControlApi::TyeInterfaceVersion,
        sizeof(tye::animation::AnimationControlApi),
        tye::animation::AnimationControlApi::TyeContractHash,
        &AnimationInterface),
};
constexpr std::array<tye::abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<tye::abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<tye::abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = tye::abi::MakeRuntimeModuleDescriptor(
    tye::abi::RuntimeModuleKind::Ordinary,
    {"tye.animation", sizeof("tye.animation") - 1},
    {"Animation", sizeof("Animation") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
