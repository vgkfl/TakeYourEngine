#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

#include <Foundation/include/Interface/tye/foundation/FoundationApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#ifndef TYE_REAL_MODULE_GENERATION
#define TYE_REAL_MODULE_GENERATION 1
#endif

namespace {

using namespace tye;

std::atomic<std::uint64_t> GlobalTicks{0};

struct FoundationControl final {
    std::uint64_t Ticks = 0;

    std::uint32_t BindControl(
        const abi::ControlBindContext& context,
        abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::Static &&
                       !context.World.IsValid()
                   ? 1u
                   : 0u;
    }

    std::uint32_t CaptureState(
        abi::ObjectStateWriter& writer,
        abi::ModuleError*) const noexcept {
        return writer.Write(writer.UserData, &Ticks, sizeof(Ticks));
    }

    std::uint32_t RestoreState(
        const abi::ObjectStateReader& reader,
        abi::ModuleError* error) noexcept {
        if (reader.Data == nullptr || reader.Size != sizeof(Ticks)) {
            abi::SetModuleError(
                error,
                "real.foundation.state_incompatible",
                "Foundation state does not match the frozen schema.");
            return 0;
        }
        std::memcpy(&Ticks, reader.Data, sizeof(Ticks));
        GlobalTicks.store(Ticks, std::memory_order_release);
        return 1;
    }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
};

constexpr real::FoundationControlApi FoundationControlInterface{
    .Generation = [](const void*) noexcept {
        return static_cast<std::uint32_t>(TYE_REAL_MODULE_GENERATION);
    },
    .Ticks = [](const void* instance) noexcept {
        return static_cast<const FoundationControl*>(instance)->Ticks;
    },
};

const real::FoundationCapabilityApi FoundationCapability{
    sizeof(real::FoundationCapabilityApi),
    TYE_REAL_MODULE_GENERATION,
    []() noexcept { return GlobalTicks.load(std::memory_order_acquire); },
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array Controls{
    abi::MakeTypedControlDescriptor<FoundationControl>(
        real::FoundationControlApi::TyeControlType,
        {"Foundation Control", sizeof("Foundation Control") - 1},
        abi::ObjectScope::Static,
        abi::ControlAccessRead,
        real::FoundationControlApi::TyeInterfaceVersion,
        sizeof(real::FoundationControlApi),
        real::FoundationControlApi::TyeContractHash,
        &FoundationControlInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    abi::CapabilityDescriptor{
        real::FoundationCapabilityApi::TyeCapabilityId,
        {"Foundation Capability", sizeof("Foundation Capability") - 1},
        real::FoundationCapabilityApi::TyeCapabilityVersion,
        sizeof(real::FoundationCapabilityApi),
        real::FoundationCapabilityApi::TyeCapabilityContractHash,
        &FoundationCapability,
    },
};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Core,
    {"tye.real.foundation", sizeof("tye.real.foundation") - 1},
    {"Real Foundation", sizeof("Real Foundation") - 1},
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
