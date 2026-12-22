#include "control/ProjectControl.hpp"
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <array>

namespace {
using namespace tye;
struct ProjectApi final { std::uint32_t StructSize = sizeof(ProjectApi); };
constexpr ProjectApi Interface{};
constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeTypedControlDescriptor<ProjectControl>(
        MakeTypeId("tye.project.workspace.control"), {"Project workspace", 17},
        abi::ObjectScope::Static, abi::ControlAccessRead, 1, sizeof(ProjectApi),
        MakeTypeId("tye.project.workspace.control.v1"), &Interface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};
const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary, {"tye.project.workspace", 21},
    {"Project workspace", 17}, {"1.0.0", 5}, Dependencies, HostServices,
    DataTypes, Controls, Launchers, ResourceLoaders, Capabilities);
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)
