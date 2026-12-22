#include "base/PhysicsWorld.hpp"

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <Physics/include/Interface/tye/physics/PhysicsControlApi.hpp>

#include <array>
#include <stdexcept>

namespace {

using namespace tye;

class PhysicsControl final {
public:
    explicit PhysicsControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _domain(context.World,
                  ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (!_world.IsValid())
            throw std::invalid_argument("Physics requires a World");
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

    physics::World& Domain() noexcept { return _domain; }

private:
    WorldHandle _world;
    physics::World _domain;
};

const physics::PhysicsControlApi PhysicsInterface{
    [](void* instance, const physics::BodyDesc* desc,
       physics::BodyHandle* output) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Create(
                              desc, output) : physics::Invalid;
    },
    [](void* instance, physics::BodyHandle handle,
       const physics::BodyDesc* desc) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Update(
                              handle, desc) : physics::Invalid;
    },
    [](void* instance, physics::BodyHandle handle) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Destroy(handle)
                        : physics::Invalid;
    },
    [](void* instance, std::uint32_t fixedDeltaMicros,
       std::uint32_t tickCount) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Advance(
                              fixedDeltaMicros, tickCount) : physics::Invalid;
    },
    [](void* instance, physics::SnapshotInfo* info) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Describe(info)
                        : physics::Invalid;
    },
    [](void* instance, physics::BodySnapshot* output, std::uint32_t capacity,
       physics::SnapshotInfo* info) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Read(
                              output, capacity, info) : physics::Invalid;
    },
    [](void* instance, const physics::Shape* shape, physics::Vec3 position,
       physics::BodyHandle* output, std::uint32_t capacity,
       std::uint32_t* count) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Query(
                              shape, position, output, capacity, count)
                        : physics::Invalid;
    },
    [](void* instance, physics::Vec3 gravity) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().SetGravity(gravity) : physics::Invalid;
    },
    [](void* instance, physics::BodyHandle body, physics::Vec3 impulse) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().ApplyImpulse(body, impulse) : physics::Invalid;
    },
    [](void* instance, physics::Vec3 origin, physics::Vec3 direction, float distance,
       physics::RayHit* hit) noexcept -> std::uint32_t {
        return instance ? static_cast<PhysicsControl*>(instance)->Domain().Raycast(origin, direction, distance, hit) : physics::Invalid;
    },
    [](void* instance,const physics::BodyDesc* desc,module::ClientRetirementToken* client,physics::BodyHandle* output) noexcept -> std::uint32_t {
        return instance && client?static_cast<PhysicsControl*>(instance)->Domain().Create(desc,output,client):physics::Invalid;
    },
    [](void* instance) noexcept -> std::uint32_t {return instance?static_cast<PhysicsControl*>(instance)->Domain().CollectRetiredClients():physics::Invalid;},
    [](void* instance,physics::Contact* output,std::uint32_t capacity,physics::ContactInfo* info) noexcept -> std::uint32_t {
        return instance?static_cast<PhysicsControl*>(instance)->Domain().ReadContacts(output,capacity,info):physics::Invalid;},
    [](void* instance,std::uint32_t enabled) noexcept ->std::uint32_t {return instance?static_cast<PhysicsControl*>(instance)->Domain().SetContactReporting(enabled):physics::Invalid;},
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<PhysicsControl>(
        physics::PhysicsControlApi::TyeControlType,
        {"Physics World Control", sizeof("Physics World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessWrite,
        physics::PhysicsControlApi::TyeInterfaceVersion,
        sizeof(physics::PhysicsControlApi),
        physics::PhysicsControlApi::TyeContractHash,
        &PhysicsInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.physics", sizeof("tye.physics") - 1},
    {"Physics", sizeof("Physics") - 1},
    {"0.2.0", sizeof("0.2.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
