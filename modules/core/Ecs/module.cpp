#include "control/EcsControl.hpp"

#include <Ecs/include/Interface/tye/ecs/EcsCatalogApi.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <array>
#include <bit>

namespace {

using namespace tye;

const ecs::EcsControlApi EcsInterface{
    ecs::ReadApi(),
    ecs::WriteApi(),
    [](void* instance) noexcept -> void* {
        return &static_cast<ecs::EcsControl*>(instance)->Domain();
    },
    &ecs::ReadEntities,
    ecs::QueryApi(),
    ecs::EntityRefApi(),
    ecs::AuthoringApi(),
};

std::uint32_t LookupComponentContract(
    TypeId type, ecs::EcsCatalogEntry* output) noexcept {
    if (type == 0 || output == nullptr) return TYE_ECS_INVALID_V1;
    const ecs::ComponentType* found = nullptr;
    for (const auto& component : ecs::ProjectCatalog()) {
        if (component.Contract.TypeId != type) continue;
        ecs::EcsCatalogEntry metadata{};
        if (found != nullptr || !ecs::DescribeComponent(component, metadata))
            return TYE_ECS_LAYOUT_V1;
        found = &component;
    }
    if (found == nullptr) return TYE_ECS_INVALID_V1;
    ecs::DescribeComponent(*found, *output);
    return TYE_ECS_OK_V1;
}

const ecs::EcsCatalogApi EcsCatalogInterface{
    sizeof(ecs::EcsCatalogApi), &LookupComponentContract,
    []() noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(ecs::ProjectCatalog().size());
    },
    [](std::uint32_t index, ecs::EcsCatalogEntry* output) noexcept -> std::uint32_t {
        const auto catalog = ecs::ProjectCatalog();
        if (!output || index >= catalog.size()) return TYE_ECS_INVALID_V1;
        return LookupComponentContract(catalog[index].Contract.TypeId, output);
    }};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<ecs::EcsControl>(
        ecs::EcsControlApi::TyeControlType,
        {"ECS World Control", sizeof("ECS World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        ecs::EcsControlApi::TyeInterfaceVersion,
        sizeof(ecs::EcsControlApi),
        ecs::EcsControlApi::TyeContractHash,
        &EcsInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    abi::CapabilityDescriptor{
        ecs::EcsCatalogApi::TyeCapabilityId,
        {"ECS Component Catalog", sizeof("ECS Component Catalog") - 1},
        ecs::EcsCatalogApi::TyeCapabilityVersion,
        sizeof(ecs::EcsCatalogApi),
        ecs::EcsCatalogApi::TyeCapabilityContractHash,
        &EcsCatalogInterface,
    },
};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Core,
    {"tye.ecs", sizeof("tye.ecs") - 1},
    {"ECS", sizeof("ECS") - 1},
    {"2.0.0", sizeof("2.0.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
