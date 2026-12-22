#include <array>
#include "ProjectManagerApiV4.hpp"
#include <cstdint>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace {

using LegacyProjectManagerApiV4 = tye::project::abi_v4::ProjectManagerApi;

LegacyProjectManagerApiV4 Provider;

constexpr std::array<tye::abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<tye::abi::StringView, 0> HostServices{};
constexpr std::array<tye::abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array<tye::abi::ControlDescriptor, 0> Controls{};
constexpr std::array<tye::abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<tye::abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    tye::abi::CapabilityDescriptor{
        tye::MakeTypeId("tye.project.manager"),
        {"Legacy ProjectManager v4",
         sizeof("Legacy ProjectManager v4") - 1},
        4,
        sizeof(LegacyProjectManagerApiV4),
        0x831697e210bd84d5ull,
        &Provider,
    },
};

const auto Descriptor = tye::abi::MakeRuntimeModuleDescriptor(
    tye::abi::RuntimeModuleKind::Ordinary,
    {"test.project.manager.v2", sizeof("test.project.manager.v2") - 1},
    {"Legacy ProjectManager v2", sizeof("Legacy ProjectManager v2") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies,
    HostServices,
    DataTypes,
    Controls,
    Launchers,
    ResourceLoaders,
    Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
