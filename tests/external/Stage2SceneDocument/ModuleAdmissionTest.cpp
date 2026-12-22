#include "../../fixtures/TestHostInterfaceSupport.hpp"

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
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
               ("tye-stage2-scene-document-admission-" + std::to_string(
                   std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(Path);
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr,
                     "usage: ModuleAdmissionTest SCENE_DOCUMENT_DSO "
                     "SCENE_DOCUMENT_SIDECAR SOURCE_MODULE_JSON\n");
        return 2;
    }

    try {
        const std::filesystem::path library(argv[1]);
        const std::filesystem::path sidecar(argv[2]);
        const std::filesystem::path source(argv[3]);
        Check(std::filesystem::is_regular_file(library) &&
                  std::filesystem::is_regular_file(sidecar) &&
                  std::filesystem::is_regular_file(source),
              "SceneDocument DSO, generated sidecar or source template is missing");

        auto manifest = service::LoadModuleManifest(sidecar);
        Check(bool(manifest), manifest ? "" :
              "SceneDocument generated sidecar could not be parsed: " +
                  std::string(manifest.GetError().Code()));
        const auto& value = manifest.Value();
        Check(value.SchemaVersion == 10 && value.AbiId == "tye.runtime.module" &&
                  value.AbiVersion == 15 && value.Id == "tye.scene_document" &&
                  value.Kind == ModuleKind::Ordinary &&
                  value.GenerationPolicy == ModuleGenerationPolicy::MultiGeneration &&
                  value.Binary == library.filename().string() &&
                  value.Dependencies.empty(),
              "SceneDocument generated sidecar identity, ABI or binary changed");

        TempDirectory temp;
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Check(bool(created), "SceneDocument admission budget creation failed");
        std::shared_ptr<BudgetLedger> budget(std::move(created).Value());
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        Check(bool(modules.BindSourceBudgetOwner(budget)),
              "SceneDocument source budget owner binding failed");

        const auto request = [&](const std::filesystem::path& path) {
            return ModuleLoadRequest{
                .Name = "tye.scene_document",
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
        Check(!rejected && !modules.FindById("tye.scene_document").IsValid(),
              "SceneDocument source module.json was admitted or published");

        auto loaded = modules.LoadDefinitions(request(sidecar));
        Check(bool(loaded), loaded ? "" :
              "SceneDocument generated sidecar admission failed: " +
                  std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
        const auto handle = loaded.Value();
        {
            auto lease = modules.AcquireDefinition(handle);
            Check(bool(lease), "SceneDocument admitted definition lease unavailable");
            const auto& descriptor = lease.Value().Descriptor();
            Check(descriptor.Id == "tye.scene_document" &&
                      descriptor.Kind == ModuleKind::Ordinary &&
                      descriptor.GenerationPolicy ==
                          ModuleGenerationPolicy::MultiGeneration &&
                      descriptor.Controls.size() == 1 &&
                      descriptor.Dependencies.empty(),
                  "SceneDocument admitted definition identity or shape changed");
            const auto& control = descriptor.Controls.front();
            Check(control.Type ==
                      scene_document::SceneDocumentControlApi::TyeControlType &&
                      control.Scope == abi::ObjectScope::World &&
                      control.AllowedAccess == abi::ControlAccessWrite &&
                      control.InterfaceVersion ==
                          scene_document::SceneDocumentControlApi::TyeInterfaceVersion &&
                      control.InterfaceSize == sizeof(scene_document::SceneDocumentControlApi) &&
                      control.ContractHash ==
                          scene_document::SceneDocumentControlApi::TyeContractHash,
                  "SceneDocument Control must expose the World write contract");
        }

        auto retired = modules.ShutdownModuleAtEpochBoundary(handle);
        Check(bool(retired), retired ? "" :
              "SceneDocument DSO retirement failed: " + std::string(retired.GetError().Code()) +
                  " " + std::string(retired.GetError().Message()));
        Check(!modules.FindById("tye.scene_document").IsValid(),
              "Retired SceneDocument definition remained active");
        std::puts("SceneDocument ABI 15 sidecar admitted and retired; source template rejected");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "SceneDocument admission: %s\n", error.what());
        return 1;
    }
}
