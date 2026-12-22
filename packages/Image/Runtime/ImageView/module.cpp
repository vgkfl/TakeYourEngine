#include "base/ImageViewCodec.hpp"

#include <array>
#include <memory>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>

namespace {

using namespace tye;

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array<abi::ControlDescriptor, 0> Controls{};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.image.view", sizeof("tye.image.view") - 1},
    {"Image View", sizeof("Image View") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

struct ModuleState final {
    image_view::ImageViewData Data;
    resource_author::CatalogCodec Codec{
        Data, RuntimeTypeRequestOf<image_view::Payload>(), Data.Schema().Name};
    TyeResourceViewContractV1 View = image_view::ImageViewContract();

    TyeAbiResourceViewRegistrationV1 Registration() noexcept {
        TyeAbiResourceViewRegistrationV1 registration{};
        registration.StructSize = sizeof(registration);
        registration.ContractCount = 1;
        registration.Codec.StructSize = sizeof(registration.Codec);
        registration.Codec.CodecId = TYE_IMAGE_CODEC_ID;
        registration.Codec.Representation = TYE_IMAGE_REPRESENTATION;
        registration.Codec.Recipe = TYE_IMAGE_RECIPE;
        registration.Codec.Codec = Codec.Api();
        registration.Contracts = &View;
        return registration;
    }
};

}  // namespace

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* module,
    std::uint32_t outputBytes, TyeAbiModuleError* error) {
    if (!TyeValidateModuleBootstrapV1(bootstrap, module, outputBytes) ||
        !tye::abi::ExportRuntimeModuleC(bootstrap, module, outputBytes, error,
                                        Descriptor, TYE_RUNTIME_MODULE_BUILD_ID))
        return 0;
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, error);
    if (!host) {
        *module = {};
        return 0;
    }
    try {
        auto state = std::make_unique<ModuleState>();
        const auto registration = state->Registration();
        TyeAbiResourceViewProviderHostV1 provider{};
        TyeAbiHostExtensionRequest request{};
        request.StructSize = sizeof(request);
        request.MinimumVersion = TYE_ABI_RESOURCE_VIEW_VERSION;
        request.MinimumStructSize = sizeof(provider);
        request.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
        request.InterfaceId = TYE_ABI_RESOURCE_VIEW_PROVIDER_ID;
        request.ContractHash = TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH;
        if (!host->Extensions.QueryExtension ||
            !host->Extensions.QueryExtension(host->Extensions.Context,
                                             &request, &provider,
                                             sizeof(provider), error) ||
            provider.StructSize < sizeof(provider) ||
            provider.InterfaceVersion != TYE_ABI_RESOURCE_VIEW_VERSION ||
            provider.InterfaceId != TYE_ABI_RESOURCE_VIEW_PROVIDER_ID ||
            provider.ContractHash != TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH ||
            provider.Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD ||
            provider.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK ||
            !provider.Context || !provider.Register ||
            !provider.Register(provider.Context, &registration, error)) {
            *module = {};
            return 0;
        }
        module->Instance = state.release();
        module->Destroy = [](void* instance) {
            delete static_cast<ModuleState*>(instance);
        };
        return 1;
    } catch (...) {
        *module = {};
        tye::abi::SetCAbiModuleError(error, "image.view_allocation_failed",
                                     "Image View owner allocation failed.");
        return 0;
    }
}
