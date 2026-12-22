#include "../../fixtures/TestHostInterfaceSupport.hpp"

#include <Audio/include/Interface/tye/audio/AudioControlApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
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
               ("tye-stage2-audio-admission-" + std::to_string(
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
                     "usage: ModuleAdmissionTest AUDIO_DSO AUDIO_SIDECAR "
                     "AUDIO_SOURCE_MODULE_JSON\n");
        return 2;
    }
    try {
        const std::filesystem::path library(argv[1]);
        const std::filesystem::path sidecar(argv[2]);
        const std::filesystem::path source(argv[3]);
        Check(std::filesystem::is_regular_file(library) &&
                  std::filesystem::is_regular_file(sidecar) &&
                  std::filesystem::is_regular_file(source),
              "Audio DSO, sidecar or source template is missing");
        auto manifest = service::LoadModuleManifest(sidecar);
        Check(bool(manifest), manifest ? "" :
              "Audio sidecar parse failed: " + std::string(manifest.GetError().Code()));
        const auto& value = manifest.Value();
        Check(value.SchemaVersion == 10 && value.AbiId == "tye.runtime.module" &&
                  value.AbiVersion == 15 && value.Id == "tye.audio" &&
                  value.Kind == ModuleKind::Ordinary &&
                  value.GenerationPolicy == ModuleGenerationPolicy::MultiGeneration &&
                  value.Binary == library.filename().string() &&
                  value.Dependencies.empty(),
              "Audio generated sidecar identity changed");

        TempDirectory temp;
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Check(bool(created), "Audio admission budget creation failed");
        std::shared_ptr<BudgetLedger> budget(std::move(created).Value());
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        Check(bool(modules.BindSourceBudgetOwner(budget)),
              "Audio source budget binding failed");
        const auto request = [&](const std::filesystem::path& path) {
            return ModuleLoadRequest{
                .Name = "tye.audio",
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
        Check(!rejected && !modules.FindById("tye.audio").IsValid(),
              "Audio source template was admitted");
        auto loaded = modules.LoadDefinitions(request(sidecar));
        Check(bool(loaded), loaded ? "" :
              "Audio admission failed: " + std::string(loaded.GetError().Code()) + " " +
                  std::string(loaded.GetError().Message()));
        const auto handle = loaded.Value();
        {
            auto lease = modules.AcquireDefinition(handle);
            Check(bool(lease), "Audio definition lease unavailable");
            const auto& descriptor = lease.Value().Descriptor();
            Check(descriptor.Id == "tye.audio" &&
                      descriptor.Kind == ModuleKind::Ordinary &&
                      descriptor.Controls.size() == 1 &&
                      descriptor.Dependencies.empty(),
                  "Audio admitted descriptor shape changed");
            const auto& control = descriptor.Controls.front();
            Check(control.Type == audio::AudioControlApi::TyeControlType &&
                      control.Scope == abi::ObjectScope::World &&
                      control.AllowedAccess == abi::ControlAccessWrite &&
                      control.InterfaceVersion == audio::AudioControlApi::TyeInterfaceVersion &&
                      control.InterfaceSize == sizeof(audio::AudioControlApi) &&
                      control.ContractHash == audio::AudioControlApi::TyeContractHash,
                  "Audio World write contract changed");
        }
        auto retired = modules.ShutdownModuleAtEpochBoundary(handle);
        Check(bool(retired) && !modules.FindById("tye.audio").IsValid(),
              retired ? "Audio remained active after retirement" :
                  "Audio retirement failed: " + std::string(retired.GetError().Code()));
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Audio admission: %s\n", error.what());
        return 1;
    }
}
