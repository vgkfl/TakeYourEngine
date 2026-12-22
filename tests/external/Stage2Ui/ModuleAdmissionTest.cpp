#include "../../fixtures/TestHostInterfaceSupport.hpp"

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Ui/include/Interface/tye/ui/UiControlApi.hpp>
#include <Ui/include/Interface/tye/ui/GameUiControlApi.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include <chrono>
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
               ("tye-stage2-ui-admission-" + std::to_string(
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
                     "usage: ModuleAdmissionTest UI_DSO UI_SIDECAR UI_SOURCE_MODULE_JSON\n");
        return 2;
    }

    try {
        const std::filesystem::path library(argv[1]);
        const std::filesystem::path sidecar(argv[2]);
        const std::filesystem::path source(argv[3]);
        Check(std::filesystem::is_regular_file(library) &&
                  std::filesystem::is_regular_file(sidecar) &&
                  std::filesystem::is_regular_file(source),
              "Ui DSO, generated sidecar or source template is missing");

        auto manifest = service::LoadModuleManifest(sidecar);
        Check(bool(manifest), manifest ? "" :
              "Ui generated sidecar could not be parsed: " +
                  std::string(manifest.GetError().Code()));
        const auto& value = manifest.Value();
        Check(value.SchemaVersion == 10 && value.AbiId == "tye.runtime.module" &&
                  value.AbiVersion == 15 && value.Id == "tye.ui" &&
                  value.Kind == ModuleKind::Ordinary &&
                  value.GenerationPolicy == ModuleGenerationPolicy::MultiGeneration &&
                  value.Binary == library.filename().string() &&
                  value.Dependencies.empty(),
              "Ui generated sidecar identity, ABI or binary changed");

        TempDirectory temp;
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Check(bool(created), "Ui admission budget creation failed");
        std::shared_ptr<BudgetLedger> budget(std::move(created).Value());
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        Check(bool(modules.BindSourceBudgetOwner(budget)),
              "Ui source budget owner binding failed");

        const auto request = [&](const std::filesystem::path& path) {
            return ModuleLoadRequest{
                .Name = "tye.ui",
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
        Check(!rejected && !modules.FindById("tye.ui").IsValid(),
              "Ui source module.json was admitted or published");

        auto loaded = modules.LoadDefinitions(request(sidecar));
        Check(bool(loaded), loaded ? "" :
              "Ui generated sidecar admission failed: " +
                  std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
        const auto handle = loaded.Value();
        {
            auto lease = modules.AcquireDefinition(handle);
            Check(bool(lease), "Ui admitted definition lease unavailable");
            const auto& descriptor = lease.Value().Descriptor();
            Check(descriptor.Id == "tye.ui" &&
                      descriptor.Kind == ModuleKind::Ordinary &&
                      descriptor.GenerationPolicy ==
                          ModuleGenerationPolicy::MultiGeneration &&
                      descriptor.Controls.size() == 2 &&
                      descriptor.Dependencies.empty(),
                  "Ui admitted definition identity or shape changed");
            const auto& control = descriptor.Controls.front();
            Check(control.Type == ui::UiControlApi::TyeControlType &&
                      control.Scope == abi::ObjectScope::World &&
                      control.AllowedAccess == abi::ControlAccessWrite &&
                      control.InterfaceVersion ==
                          ui::UiControlApi::TyeInterfaceVersion &&
                      control.InterfaceSize == sizeof(ui::UiControlApi) &&
                      control.ContractHash == ui::UiControlApi::TyeContractHash,
                  "Ui Control contract changed");
            const auto& game=descriptor.Controls[1];
            Check(game.Type==ui::GameUiControlApi::TyeControlType &&
                  game.Scope==abi::ObjectScope::World && game.AllowedAccess==abi::ControlAccessWrite &&
                  game.InterfaceVersion==ui::GameUiControlApi::TyeInterfaceVersion &&
                  game.InterfaceSize==sizeof(ui::GameUiControlApi) && game.ContractHash==ui::GameUiControlApi::TyeContractHash,
                  "Game UI Control contract changed");
        }

        auto retired = modules.ShutdownModuleAtEpochBoundary(handle);
        Check(bool(retired), retired ? "" :
              "Ui DSO retirement failed: " + std::string(retired.GetError().Code()) +
                  " " + std::string(retired.GetError().Message()));
        Check(!modules.FindById("tye.ui").IsValid(),
              "Retired Ui definition remained active");
        std::puts("Ui ABI 15 sidecar admitted and retired; source template rejected");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Ui admission: %s\n", error.what());
        return 1;
    }
}
