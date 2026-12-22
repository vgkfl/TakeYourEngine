#include "../../fixtures/TestHostInterfaceSupport.hpp"

#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectAuthorApi.hpp>
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
#include <Editor/include/Interface/tye/editor/EditorPlaybackHostApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectBuildPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorConsolePanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorUiFrameApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>
#endif
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using namespace tye;

void Check(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct TempDirectory final {
    std::filesystem::path Path;

    TempDirectory()
        : Path(std::filesystem::temp_directory_path() /
               ("tye-stage2-editor-admission-" + std::to_string(
                   std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(Path);
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr,
                     "usage: ModuleAdmissionTest EDITOR_DSO EDITOR_SIDECAR EDITOR_SOURCE_MODULE_JSON\n");
        return 2;
    }

    try {
        const std::filesystem::path library(argv[1]);
        const std::filesystem::path sidecar(argv[2]);
        const std::filesystem::path source(argv[3]);
        Check(std::filesystem::is_regular_file(library) &&
                  std::filesystem::is_regular_file(sidecar) &&
                  std::filesystem::is_regular_file(source),
              "Editor DSO, generated sidecar or source template is missing");

        auto manifest = service::LoadModuleManifest(sidecar);
        Check(bool(manifest), manifest ? "" :
              "Editor sidecar could not be parsed: " + std::string(manifest.GetError().Code()));
        const auto& value = manifest.Value();
        Check(value.SchemaVersion == 10 && value.AbiId == "tye.runtime.module" &&
                  value.AbiVersion == 15 && value.Id == "tye.editor" &&
                  value.Kind == ModuleKind::Ordinary &&
                  value.GenerationPolicy == ModuleGenerationPolicy::MultiGeneration &&
                  value.Binary == library.filename().string() &&
                  value.Dependencies.empty(),
              "Editor sidecar identity, ABI or binary changed");

        TempDirectory temp;
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Check(bool(created), "Editor admission budget creation failed");
        std::shared_ptr<BudgetLedger> budget(std::move(created).Value());
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        Check(bool(modules.BindSourceBudgetOwner(budget)),
              "Editor source budget owner binding failed");

        const auto request = [&](const std::filesystem::path& path) {
            return ModuleLoadRequest{
                .Name = "tye.editor",
                .SourceLibrary = library,
                .ShadowDirectory = temp.Path / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId,
                .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
                .WatchSource = false,
                .ManifestPath = path,
            };
        };

        auto rejected = modules.LoadDefinitions(request(source));
        Check(!rejected && !modules.FindById("tye.editor").IsValid(),
              "Editor source module.json was admitted or published");

        auto loaded = modules.LoadDefinitions(request(sidecar));
        Check(bool(loaded), loaded ? "" :
              "Editor sidecar admission failed: " +
                  std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
        const auto handle = loaded.Value();
        {
            auto lease = modules.AcquireDefinition(handle);
            Check(bool(lease), "Editor admitted definition lease unavailable");
            const auto& descriptor = lease.Value().Descriptor();
            Check(descriptor.Id == "tye.editor" &&
                      descriptor.Kind == ModuleKind::Ordinary &&
                      descriptor.GenerationPolicy ==
                          ModuleGenerationPolicy::MultiGeneration &&
                      descriptor.Controls.size() ==
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
                          8 &&
#else
                          4 &&
#endif
                      descriptor.Dependencies.empty(),
                  "Editor admitted definition identity or shape changed");
            const auto checkControl = [&](TypeId type, abi::ObjectScope scope,
                                          std::uint32_t access,
                                          std::uint32_t version,
                                          std::size_t size, std::uint64_t hash) {
                const auto found = std::find_if(
                    descriptor.Controls.begin(), descriptor.Controls.end(),
                    [type](const auto& control) { return control.Type == type; });
                Check(found != descriptor.Controls.end() &&
                          found->Scope == scope &&
                          found->AllowedAccess == access &&
                          found->InterfaceVersion == version &&
                          found->InterfaceSize == size &&
                          found->ContractHash == hash,
                      "Editor Control contract changed");
            };
            checkControl(editor::EditorProjectAuthorApi::TyeControlType,
                         abi::ObjectScope::Static,
                         abi::ControlAccessRead | abi::ControlAccessWrite,
                         editor::EditorProjectAuthorApi::TyeInterfaceVersion,
                         sizeof(editor::EditorProjectAuthorApi),
                         editor::EditorProjectAuthorApi::TyeContractHash);
            checkControl(editor::EditorAuthorControlApi::TyeControlType,
                         abi::ObjectScope::World,
                         abi::ControlAccessWrite,
                         editor::EditorAuthorControlApi::TyeInterfaceVersion,
                         sizeof(editor::EditorAuthorControlApi),
                         editor::EditorAuthorControlApi::TyeContractHash);
            checkControl(editor::EditorSnapshotControlApi::TyeControlType,
                         abi::ObjectScope::World,
                         abi::ControlAccessRead,
                         editor::EditorSnapshotControlApi::TyeInterfaceVersion,
                         sizeof(editor::EditorSnapshotControlApi),
                         editor::EditorSnapshotControlApi::TyeContractHash);
            checkControl(editor::EditorInputControlApi::TyeControlType,
                         abi::ObjectScope::World,
                         abi::ControlAccessWrite,
                         editor::EditorInputControlApi::TyeInterfaceVersion,
                         sizeof(editor::EditorInputControlApi),
                         editor::EditorInputControlApi::TyeContractHash);
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
            checkControl(editor::EditorSimulationStateApi::TyeControlType,
                         abi::ObjectScope::World, abi::ControlAccessRead,
                         editor::EditorSimulationStateApi::TyeInterfaceVersion,
                         sizeof(editor::EditorSimulationStateApi),
                         editor::EditorSimulationStateApi::TyeContractHash);
            checkControl(editor::EditorSimulationRequestApi::TyeControlType,
                         abi::ObjectScope::World, abi::ControlAccessWrite,
                         editor::EditorSimulationRequestApi::TyeInterfaceVersion,
                         sizeof(editor::EditorSimulationRequestApi),
                         editor::EditorSimulationRequestApi::TyeContractHash);
            checkControl(editor::EditorSimulationControlApi::TyeControlType,
                         abi::ObjectScope::World, abi::ControlAccessWrite,
                         editor::EditorSimulationControlApi::TyeInterfaceVersion,
                         sizeof(editor::EditorSimulationControlApi),
                         editor::EditorSimulationControlApi::TyeContractHash);
            checkControl(editor::EditorUiFrameApi::TyeControlType,
                         abi::ObjectScope::Static, abi::ControlAccessWrite,
                         editor::EditorUiFrameApi::TyeInterfaceVersion,
                         sizeof(editor::EditorUiFrameApi),
                         editor::EditorUiFrameApi::TyeContractHash);
            Check(descriptor.HostPorts.size() == 1 &&
                      descriptor.RequiredHostPorts.size() == 2,
                  "Editor Static UI relay Port shape changed");
            const auto& provider = descriptor.HostPorts.front();
            const auto uiConsumer = std::find_if(descriptor.RequiredHostPorts.begin(),
                descriptor.RequiredHostPorts.end(), [](const auto& port) {
                    return port.Port == editor::UiFrameCommandPort;
                });
            const auto presentation = std::find_if(descriptor.RequiredHostPorts.begin(),
                descriptor.RequiredHostPorts.end(), [](const auto& port) {
                    return port.Port == window::PresentationPortType;
                });
            Check(uiConsumer != descriptor.RequiredHostPorts.end() &&
                      presentation != descriptor.RequiredHostPorts.end(),
                  "Editor requires UI relay and Window presentation Ports");
            const auto& consumer = *uiConsumer;
            Check(presentation->ConsumerObject == editor::UiFrameControlType &&
                      presentation->Scope == abi::ObjectScope::Static &&
                      presentation->Policy == abi::LauncherBindingPolicy::Required &&
                      presentation->ContractVersion == window::PresentationContractVersion &&
                      presentation->CommandFormatVersion == window::PresentationFormatVersion &&
                      presentation->ContractHash == window::PresentationContractHash &&
                      presentation->CommandFormatHash == window::PresentationFormatHash,
                  "Editor UI must finish before Static presentation");
            Check(provider.Port == editor::UiFrameCommandPort &&
                      provider.ProviderObject == editor::UiFrameControlType &&
                      provider.Scope == abi::ObjectScope::Static &&
                      provider.Multiplicity == abi::HostPortMultiplicity::Multiple &&
                      provider.ContractVersion == editor::UiFramePortContractVersion &&
                      provider.CommandFormatVersion == editor::UiFramePortFormatVersion &&
                      provider.ContractHash == editor::UiFramePortContractHash &&
                      provider.CommandFormatHash == editor::UiFramePortFormatHash &&
                      consumer.Port == editor::UiFrameCommandPort &&
                      consumer.ConsumerObject == editor::SimulationControlType &&
                      consumer.Scope == abi::ObjectScope::Static &&
                      consumer.Policy == abi::LauncherBindingPolicy::Required &&
                      consumer.ContractVersion == editor::UiFramePortContractVersion &&
                      consumer.CommandFormatVersion == editor::UiFramePortFormatVersion &&
                      consumer.ContractHash == editor::UiFramePortContractHash &&
                      consumer.CommandFormatHash == editor::UiFramePortFormatHash,
                  "Editor Static-to-World UI relay contract changed");
            Check(descriptor.Location && descriptor.Location->Source &&
                      descriptor.Location->Objects.size() == 1 &&
                      descriptor.Location->SourceObjects.size() == 1 &&
                      descriptor.Location->Objects.front().ObjectKind ==
                          TYE_PLAN_OBJECT_CONTROL &&
                      descriptor.Location->Objects.front().ObjectType ==
                          editor::UiFrameControlType &&
                      descriptor.Location->Objects.front().RoleId ==
                          window::ProcessMainLocationRole &&
                      descriptor.Location->SourceObjects.front().ObjectKind ==
                          TYE_PLAN_OBJECT_CONTROL &&
                      descriptor.Location->SourceObjects.front().ObjectType ==
                          editor::UiFrameControlType,
                  "Only Editor Static UI frame may require ProcessMain location");
            const auto hasCapability = [&]<class Api> {
                return std::any_of(descriptor.Capabilities.begin(), descriptor.Capabilities.end(),
                    [](const auto& capability) {
                        if (capability.InterfaceSize != sizeof(Api)) return false;
                        if constexpr (requires { Api::TyeCapabilityId; })
                            return capability.Capability == Api::TyeCapabilityId &&
                                capability.Version == Api::TyeCapabilityVersion &&
                                capability.ContractHash == Api::TyeCapabilityContractHash;
                        else
                            return capability.Capability == Api::Id && capability.Version == 1 &&
                                capability.ContractHash == Api::Contract;
                    });
            };
            Check(descriptor.Capabilities.size() == 8 &&
                      hasCapability.operator()<editor::SceneProbeSetApi>() &&
                      hasCapability.operator()<editor::SceneProbeApi>() &&
                      hasCapability.operator()<editor::SceneChannelsApi>() &&
                      hasCapability.operator()<editor::PassAuthorApi>() &&
                      hasCapability.operator()<editor::EditorPlaybackHostApi>() &&
                      hasCapability.operator()<editor::EditorDirectoryPanelApi>() &&
                      hasCapability.operator()<editor::EditorProjectBuildPanelApi>() &&
                      hasCapability.operator()<editor::EditorConsolePanelApi>(),
                  "Editor capabilities were not admitted");
#else
            Check(descriptor.HostPorts.empty() &&
                      descriptor.RequiredHostPorts.empty() && !descriptor.Location,
                  "Headless Editor unexpectedly declared live UI routing");
#endif
        }

#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
        {
            auto directory = modules.AcquireCapability<
                editor::EditorDirectoryPanelApi>();
            Check(bool(directory) && directory.Value()->TakeRequest &&
                      directory.Value()->Publish,
                  "Editor project directory capability is unavailable");
            auto build = modules.AcquireCapability<
                editor::EditorProjectBuildPanelApi>();
            Check(bool(build) && build.Value()->TakeAction &&
                      build.Value()->Publish && build.Value()->Request && build.Value()->Read &&
                      build.Value()->IsWorldStopped,
                  "Editor project build capability is unavailable");
            auto console = modules.AcquireCapability<
                editor::EditorConsolePanelApi>();
            Check(bool(console) && console.Value()->ReadRequest &&
                      console.Value()->Publish,
                  "Editor console panel capability is unavailable");
        }
#endif

        auto retired = modules.ShutdownModuleAtEpochBoundary(handle);
        Check(bool(retired), retired ? "" :
              "Editor DSO retirement failed: " + std::string(retired.GetError().Code()) +
                  " " + std::string(retired.GetError().Message()));
        Check(!modules.FindById("tye.editor").IsValid(),
              "Retired Editor definition remained active");
        std::puts("Editor ABI 15 sidecar admitted and retired; source template rejected");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Editor admission: %s\n", error.what());
        return 1;
    }
}
