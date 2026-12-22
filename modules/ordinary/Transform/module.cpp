#include "base/TransformWorld.hpp"

#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <array>
#include <stdexcept>
#include <utility>

namespace {

using namespace tye;

class TransformControl final {
public:
    explicit TransformControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _domain(context.World.Index, context.World.Generation) {
        if (!_world.IsValid()) throw std::invalid_argument("Transform requires a World");
    }

    transform::World& Domain() noexcept { return _domain; }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }

    std::uint32_t CaptureState(abi::ObjectStateWriter& writer,
                               abi::ModuleError* error) const noexcept {
        try {
            const auto state = _domain.Capture();
            return writer.Write(writer.UserData, state.data(), state.size());
        } catch (...) {
            abi::SetModuleError(error, "transform.capture_failed",
                                "Transform state capture failed.");
            return 0;
        }
    }

    std::uint32_t RestoreState(const abi::ObjectStateReader& reader,
                               abi::ModuleError* error) noexcept {
        if (_domain.Restore(reader.Data, reader.Size) != TYE_TRANSFORM_OK_V3) {
            abi::SetModuleError(error, "transform.restore_rejected",
                                "Transform state is incompatible with this World.");
            return 0;
        }
        return 1;
    }

private:
    WorldHandle _world;
    transform::World _domain;
};

const transform::TransformControlApi TransformInterface{
    transform::Api(),
    [](void* instance) noexcept -> void* {
        return &static_cast<TransformControl*>(instance)->Domain();
    },
    transform::AuthoringApi(),
};

constexpr std::array<abi::ModuleDependencyDescriptor,0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<TransformControl>(
        transform::TransformControlApi::TyeControlType,
        {"Transform World Control", sizeof("Transform World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        transform::TransformControlApi::TyeInterfaceVersion,
        sizeof(transform::TransformControlApi),
        transform::TransformControlApi::TyeContractHash,
        &TransformInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    abi::CapabilityDescriptor{DataLayoutCatalogApi::TyeCapabilityId,
        {"Transform data layouts",sizeof("Transform data layouts")-1},
        DataLayoutCatalogApi::TyeCapabilityVersion,sizeof(DataLayoutCatalogApi),
        DataLayoutCatalogApi::TyeCapabilityContractHash,&generated_data_layout::TransformTrsCatalog},
};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.transform", sizeof("tye.transform") - 1},
    {"Transform", sizeof("Transform") - 1},
    {"4.0.0", sizeof("4.0.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
