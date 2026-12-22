#include "../../fixtures/TestHostInterfaceSupport.hpp"

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <Render/include/Interface/tye/render/RenderSourceAuthorApi.hpp>

#include <chrono>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using namespace tye;

struct ModuleInput final {
    std::filesystem::path Library;
    std::filesystem::path Sidecar;
    std::filesystem::path Source;
    std::string Id;
    ModuleKind Kind;
    ModuleGenerationPolicy Policy;
};

struct TempDirectory final {
    std::filesystem::path Path;

    TempDirectory()
        : Path(std::filesystem::temp_directory_path() /
               ("tye-stage2-module-admission-" + std::to_string(
                   std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(Path);
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
};

void Check(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void CheckInput(const ModuleInput& input) {
    Check(std::filesystem::is_regular_file(input.Library) &&
              std::filesystem::is_regular_file(input.Sidecar) &&
              std::filesystem::is_regular_file(input.Source),
          input.Id + ": DSO, generated sidecar or source module.json is missing");

    auto manifest = service::LoadModuleManifest(input.Sidecar);
    Check(bool(manifest), manifest ? "" : input.Id +
          ": generated sidecar could not be parsed: " + std::string(manifest.GetError().Code()));
    const auto& value = manifest.Value();
    Check(value.SchemaVersion == 10 && value.AbiId == "tye.runtime.module" &&
              value.AbiVersion == 15 && value.Id == input.Id &&
              value.Kind == input.Kind && value.GenerationPolicy == input.Policy &&
              value.Binary == input.Library.filename().string(),
          input.Id + ": generated sidecar has an unexpected ABI, identity, policy or binary");
}

ModuleLoadRequest Request(const ModuleInput& input,
                          const std::filesystem::path& manifest,
                          const TempDirectory& temp) {
    return ModuleLoadRequest{
        .Name = input.Id,
        .SourceLibrary = input.Library,
        .ShadowDirectory = temp.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    };
}

ModuleHandle Load(ModuleManager& modules, const ModuleInput& input,
                  const TempDirectory& temp) {
    auto loaded = modules.LoadDefinitions(Request(input, input.Sidecar, temp));
    Check(bool(loaded), loaded ? "" : input.Id +
          ": generated sidecar admission failed: " +
          std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
    const auto handle = loaded.Value();
    {
        auto lease = modules.AcquireDefinition(handle);
        Check(bool(lease), input.Id + ": admitted definition lease unavailable");
        const auto& descriptor = lease.Value().Descriptor();
        Check(descriptor.Id == input.Id && descriptor.Kind == input.Kind &&
                  descriptor.GenerationPolicy == input.Policy,
              input.Id + ": admitted descriptor identity, kind or policy changed");
        if(input.Id=="tye.render"){
            const auto control=std::find_if(descriptor.Controls.begin(),descriptor.Controls.end(),[](const auto& row){return row.Type==render::RenderControlApi::TyeControlType;});
            Check(control!=descriptor.Controls.end() && control->Interface && control->InterfaceVersion==render::RenderControlApi::TyeInterfaceVersion &&
                control->InterfaceSize==sizeof(render::RenderControlApi) && control->ContractHash==render::RenderControlApi::TyeContractHash,"Render Control did not expose its paired source author contract");
            const auto& api=*static_cast<const render::RenderControlApi*>(control->Interface);const auto* author=api.SourceAuthoring;
            Check(author && author->StructSize==sizeof(*author) && author->InterfaceVersion==render::RenderSourceAuthorApi::Version && author->ContractHash==render::RenderSourceAuthorApi::Contract &&
                author->Prepare && author->Ready && author->Adopt && author->Abort && author->Finish,"Render source author provider has an incomplete or mismatched public table");
            render::SourceAuthorToken token{17,{}};const auto original=token;
            Check(author->Prepare(nullptr,nullptr,nullptr,{},&token)==render::Status::Invalid && token==original && !author->Ready(nullptr,token) &&
                !author->Adopt(nullptr,token) && !author->Abort(nullptr,token) && !author->Finish(nullptr,token),"Render source author invalid transport input changed output or accepted absent original owner");
        }
    }
    return handle;
}

void Retire(ModuleManager& modules, ModuleHandle handle, const std::string& id) {
    auto retired = modules.ShutdownModuleAtEpochBoundary(handle);
    Check(bool(retired), retired ? "" : id + ": DSO retirement failed: " +
          std::string(retired.GetError().Code()) + " " + std::string(retired.GetError().Message()));
    Check(!modules.FindById(id).IsValid(), id + ": retired module remained active");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 13) {
        std::fprintf(stderr,
            "usage: Test RENDER_DSO RENDER_SIDECAR RENDER_SOURCE "
            "INPUT_DSO INPUT_SIDECAR INPUT_SOURCE "
            "WINDOW_DSO WINDOW_SIDECAR WINDOW_SOURCE ADAPTER_DSO ADAPTER_SIDECAR ADAPTER_SOURCE\n");
        return 2;
    }

    try {
        const ModuleInput render{
            argv[1], argv[2], argv[3], "tye.render", ModuleKind::Core,
            ModuleGenerationPolicy::MultiGeneration};
        const ModuleInput input{
            argv[4], argv[5], argv[6], "tye.input", ModuleKind::Ordinary,
            ModuleGenerationPolicy::MultiGeneration};
        const ModuleInput window{
            argv[7], argv[8], argv[9], "tye.window.sdl3", ModuleKind::Launcher,
            ModuleGenerationPolicy::SingleGenerationOnly};
        CheckInput(render);
        CheckInput(input);
        CheckInput(window);
        const ModuleInput adapter{argv[10], argv[11], argv[12],
            "tye.input.window",ModuleKind::Ordinary,ModuleGenerationPolicy::MultiGeneration};
        CheckInput(adapter);

        const auto inputManifest = service::LoadModuleManifest(input.Sidecar);
        Check(inputManifest.Value().Dependencies.empty(),
              "Input must remain independent of WindowSDL3");

        TempDirectory temp;
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Check(bool(created), "module admission budget creation failed");
        std::shared_ptr<BudgetLedger> budget(std::move(created).Value());
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        Check(bool(modules.BindSourceBudgetOwner(budget)),
              "module admission source budget owner binding failed");

        for (const auto* module : {&render, &input}) {
            auto rejected = modules.LoadDefinitions(
                Request(*module, module->Source, temp));
            Check(!rejected, module->Id +
                  ": source module.json was accepted as a runtime sidecar");
            Check(!modules.FindById(module->Id).IsValid(),
                  module->Id + ": source template rejection published a module");
        }

        const auto renderHandle = Load(modules, render, temp);
        const auto inputHandle = Load(modules, input, temp);
        auto missingWindow = modules.LoadDefinitions(
            Request(adapter, adapter.Sidecar, temp));
        Check(!missingWindow &&
                  missingWindow.GetError().Code() == "module.dependency_unavailable" &&
                  !modules.FindById(adapter.Id).IsValid(),
              "Window input adapter without WindowSDL3 was not rejected");

        const auto windowHandle = Load(modules, window, temp);
        const auto adapterHandle = Load(modules, adapter, temp);
        {
            auto inputLease = modules.AcquireDefinition(adapterHandle);
            Check(bool(inputLease) &&
                      inputLease.Value().Descriptor().Dependencies.size() == 2,
                  "Window input adapter lost its two capability dependencies");
        }

        auto blockedWindow = modules.ShutdownModuleAtEpochBoundary(windowHandle);
        Check(!blockedWindow &&
                  blockedWindow.GetError().Code() == "module.dependents_active" &&
                  modules.FindById(window.Id).IsValid(),
              "WindowSDL3 retired while its input adapter still depended on it");

        Retire(modules, adapterHandle, adapter.Id);
        Retire(modules, inputHandle, input.Id);
        Retire(modules, windowHandle, window.Id);
        Retire(modules, renderHandle, render.Id);
        std::puts("Render and Input ABI 15 sidecars admitted and retired; "
                  "source templates and missing dependency rejected");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
