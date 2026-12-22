#include "../../fixtures/TestHostInterfaceSupport.hpp"

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ModuleSdk/include/Interface/tye/module/HostExitIntentApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSnapshotApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowPointerApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace {

struct TempDirectory final {
    std::filesystem::path Path;
    explicit TempDirectory(std::filesystem::path path) : Path(std::move(path)) {
        std::filesystem::create_directories(Path);
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
};

void Require(bool condition, std::string_view message) {
    if (condition) return;
    std::fprintf(stderr, "%.*s\n",static_cast<int>(message.size()),message.data());
    std::abort();
}

}  // namespace

int main(int argc, char** argv) {
    using namespace tye;
    Require(argc == 4, "usage: ModuleAdmissionTest DSO SIDECAR SOURCE_MODULE_JSON");
    const std::filesystem::path library(argv[1]);
    const std::filesystem::path sidecar(argv[2]);
    const std::filesystem::path sourceTemplate(argv[3]);
    Require(std::filesystem::is_regular_file(library) &&
            std::filesystem::is_regular_file(sidecar) &&
            std::filesystem::is_regular_file(sourceTemplate),
            "WindowSDL3 admission inputs are missing");

    const auto unique = std::chrono::steady_clock::now()
                            .time_since_epoch().count();
    TempDirectory temp(std::filesystem::temp_directory_path() /
                       ("tye-window-admission-" + std::to_string(unique)));

    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(created), "WindowSDL3 admission budget creation failed");
    std::shared_ptr<BudgetLedger> budget(std::move(created).Value());
    EventLog events;
    ResourceManager resources(events, budget.get());
    ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    Require(bool(modules.BindSourceBudgetOwner(budget)),
            "WindowSDL3 source budget owner binding failed");

    auto request = [&](const std::filesystem::path& manifest) {
        return ModuleLoadRequest{
            .Name = "tye.window.sdl3",
            .SourceLibrary = library,
            .ShadowDirectory = temp.Path / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        };
    };

    auto rejected = modules.LoadDefinitions(request(sourceTemplate));
    Require(!rejected, "Source module.json was incorrectly accepted as a runtime sidecar");

    auto loaded = modules.LoadDefinitions(request(sidecar));
    Require(bool(loaded), loaded ? "" :
            "WindowSDL3 generated sidecar was rejected: " +
                std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
    const auto handle = loaded.Value();
    {
        auto definition = modules.AcquireDefinition(handle);
        Require(bool(definition), "WindowSDL3 definition lease unavailable");
        const auto& descriptor = definition.Value().Descriptor();
        Require(descriptor.Id == "tye.window.sdl3",
                "WindowSDL3 admitted an unexpected ModuleId");
        Require(descriptor.Controls.size() == 4,
                "WindowSDL3 must publish Static UI Host, platform, snapshot and pointer Controls separately");
        const auto find = [&](TypeId type) {
            return std::find_if(descriptor.Controls.begin(), descriptor.Controls.end(),
                [&](const auto& control) { return control.Type == type; });
        };
        const auto uiHost = find(window::WindowUiHostApi::TyeControlType);
        const auto platform = find(window::WindowControlApi::TyeControlType);
        const auto snapshot = find(window::WindowSnapshotApi::TyeControlType);
        const auto pointer = find(window::WindowPointerApi::TyeControlType);
        Require(uiHost != descriptor.Controls.end() &&
                    uiHost->Scope == abi::ObjectScope::Static &&
                    uiHost->AllowedAccess ==
                        (abi::ControlAccessRead | abi::ControlAccessWrite) &&
                    uiHost->InterfaceVersion == window::WindowUiHostApi::TyeInterfaceVersion &&
                    uiHost->InterfaceSize == sizeof(window::WindowUiHostApi) &&
                    uiHost->ContractHash == window::WindowUiHostApi::TyeContractHash &&
                    uiHost->Plan.Role == TYE_PLAN_ROLE_NONE,
                "WindowSDL3 Static UI Host Control contract changed");
        Require(platform != descriptor.Controls.end() &&
                    platform->Scope == abi::ObjectScope::World &&
                    platform->AllowedAccess ==
                        (abi::ControlAccessRead | abi::ControlAccessWrite) &&
                    platform->InterfaceVersion == window::WindowControlApi::TyeInterfaceVersion &&
                    platform->InterfaceSize == sizeof(window::WindowControlApi) &&
                    platform->ContractHash == window::WindowControlApi::TyeContractHash &&
                    platform->Plan.Role == TYE_PLAN_ROLE_PLAN,
                "WindowSDL3 platform Control contract changed");
        Require(snapshot != descriptor.Controls.end() &&
                    snapshot->Scope == abi::ObjectScope::World &&
                    snapshot->AllowedAccess == abi::ControlAccessRead &&
                    snapshot->InterfaceVersion == window::WindowSnapshotApi::TyeInterfaceVersion &&
                    snapshot->InterfaceSize == sizeof(window::WindowSnapshotApi) &&
                    snapshot->ContractHash == window::WindowSnapshotApi::TyeContractHash &&
                    snapshot->Plan.Role == TYE_PLAN_ROLE_NONE,
                "WindowSDL3 snapshot must be read-only and must not publish a plan");
        Require(pointer != descriptor.Controls.end() &&
                    pointer->Scope == abi::ObjectScope::World &&
                    pointer->AllowedAccess == (abi::ControlAccessRead | abi::ControlAccessWrite) &&
                    pointer->InterfaceVersion == window::WindowPointerApi::TyeInterfaceVersion &&
                    pointer->InterfaceSize == sizeof(window::WindowPointerApi) &&
                    pointer->ContractHash == window::WindowPointerApi::TyeContractHash &&
                    pointer->Plan.Role == TYE_PLAN_ROLE_NONE,
                "WindowSDL3 Game UI input/text request Control must have no location plan");
        Require(descriptor.Location && descriptor.Location->Objects.size() == 3 &&
                    descriptor.Location->SourceObjects.size() == 2,
                "WindowSDL3 must locate UI Host, platform Control and Launcher with only two sources");
        const auto& located = descriptor.Location->Objects;
        const auto hasLocation = [&](std::uint32_t kind, TypeId type) {
            return std::any_of(located.begin(), located.end(), [&](const auto& item) {
                return item.ObjectKind == kind && item.ObjectType == type &&
                       item.RoleId == window::ProcessMainLocationRole;
            });
        };
        Require(hasLocation(TYE_PLAN_OBJECT_CONTROL, window::UiHostControlType) &&
                    hasLocation(TYE_PLAN_OBJECT_CONTROL, window::ControlType) &&
                    hasLocation(TYE_PLAN_OBJECT_LAUNCHER, window::LauncherType),
                "WindowSDL3 location roles changed or snapshot inherited a location requirement");
        const auto& sources = descriptor.Location->SourceObjects;
        Require(sources[0].ObjectKind == TYE_PLAN_OBJECT_CONTROL &&
                    sources[0].ObjectType == window::ControlType &&
                    sources[1].ObjectKind == TYE_PLAN_OBJECT_LAUNCHER &&
                    sources[1].ObjectType == window::LauncherType,
                "WindowSDL3 UI Host, snapshot and pointer must not create location sources");
        const auto exitIntent = std::find_if(
            descriptor.Capabilities.begin(), descriptor.Capabilities.end(),
            [](const auto& capability) {
                return capability.Capability == abi::HostExitIntentApi::TyeCapabilityId;
            });
        Require(exitIntent != descriptor.Capabilities.end() &&
                    exitIntent->Version == abi::HostExitIntentApi::TyeCapabilityVersion &&
                    exitIntent->InterfaceSize == sizeof(abi::HostExitIntentApi) &&
                    exitIntent->ContractHash == abi::HostExitIntentApi::TyeCapabilityContractHash,
                "WindowSDL3 Host exit intent contract is unavailable");
    }
    {
        auto exitIntent = modules.AcquireCapability<abi::HostExitIntentApi>();
        Require(bool(exitIntent) && exitIntent.Value()->IsRequested != nullptr &&
                    exitIntent.Value()->IsRequested(exitIntent.Value()->Context) == 0,
                "WindowSDL3 reported exit without a live Static window");
    }
    Require(bool(modules.ShutdownModuleAtEpochBoundary(handle)),
            "WindowSDL3 definition retirement failed");
    std::puts("WindowSDL3 runtime sidecar admitted and retired; source template rejected");
}
