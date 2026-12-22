#include "base/ParticlesWorld.hpp"

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <Particles/include/Interface/tye/particles/ParticlesControlApi.hpp>

#include <array>
#include <stdexcept>

namespace {

using namespace tye;

class ParticlesControl final {
public:
    explicit ParticlesControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _domain(context.World,
                  ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (!_world.IsValid())
            throw std::invalid_argument("Particles requires a World");
    }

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

    particles::World& Domain() noexcept { return _domain; }

private:
    WorldHandle _world;
    particles::World _domain;
};

const particles::ParticlesControlApi ParticlesInterface{
    [](void* instance, const particles::EmitterDesc* desc,
       particles::EmitterHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<ParticlesControl*>(instance)->Domain().Create(
                              desc, output) : particles::Invalid;
    },
    [](void* instance, particles::EmitterHandle handle,
       const particles::EmitterDesc* desc) noexcept -> std::uint32_t {
        return instance ? static_cast<ParticlesControl*>(instance)->Domain().Update(
                              handle, desc) : particles::Invalid;
    },
    [](void* instance, particles::EmitterHandle handle) noexcept -> std::uint32_t {
        return instance ? static_cast<ParticlesControl*>(instance)->Domain().DestroyEmitter(handle)
                        : particles::Invalid;
    },
    [](void* instance, std::uint32_t fixedDeltaMicros,
       std::uint32_t tickCount) noexcept -> std::uint32_t {
        return instance ? static_cast<ParticlesControl*>(instance)->Domain().Advance(
                              fixedDeltaMicros, tickCount) : particles::Invalid;
    },
    [](void* instance, particles::SnapshotInfo* info) noexcept -> std::uint32_t {
        return instance ? static_cast<ParticlesControl*>(instance)->Domain().Describe(info)
                        : particles::Invalid;
    },
    [](void* instance, particles::Particle* output, std::uint32_t capacity,
       particles::SnapshotInfo* info) noexcept -> std::uint32_t {
        return instance ? static_cast<ParticlesControl*>(instance)->Domain().Read(
                              output, capacity, info) : particles::Invalid;
    },
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<ParticlesControl>(
        particles::ParticlesControlApi::TyeControlType,
        {"Particles World Control", sizeof("Particles World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessWrite,
        particles::ParticlesControlApi::TyeInterfaceVersion,
        sizeof(particles::ParticlesControlApi),
        particles::ParticlesControlApi::TyeContractHash,
        &ParticlesInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.particles", sizeof("tye.particles") - 1},
    {"Particles", sizeof("Particles") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
