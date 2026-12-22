#include "../../fixtures/TestHostInterfaceSupport.hpp"

#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectAuthorApi.hpp>
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorUiFrameApi.hpp>
#endif
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
using namespace tye;

void Check(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct TempDirectory final {
    std::filesystem::path Path;
    TempDirectory()
        : Path(std::filesystem::temp_directory_path() /
               ("tye-stage2-editor-host-" + std::to_string(getpid()) + "-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch().count()))) {
        std::filesystem::create_directories(Path);
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
};

struct Runtime final {
    std::shared_ptr<BudgetLedger> Budget;
    EventLog Events;
    ResourceManager Resources;
    ModuleManager Modules;
    WorldManager Worlds;
    Executor Work;
    Scheduler Scheduling;
    RuntimeChangeCoordinator Changes;
    int Boundary = 0;

    Runtime()
        : Budget([] {
              auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
              if (!created) throw std::runtime_error("Could not create Editor Host budget");
              return std::shared_ptr<BudgetLedger>(std::move(created).Value());
          }()),
          Resources(Events, Budget.get()),
          Modules(Events, Budget.get(), TestHostInterfaceSupport()),
          Worlds(Events), Scheduling(Work, Events),
          Changes(Modules, Worlds, Scheduling) {
        Modules.BindResourceManager(Resources);
        Check(bool(Modules.BindSourceBudgetOwner(Budget)),
              "Could not bind Editor Source budget owner");
        Check(bool(Worlds.GetStaticSystemHost().ProvideContext(
                  Modules.Capabilities())), "Could not publish capabilities");
        Check(Scheduling.RegisterRootSystemHost(Worlds.GetStaticSystemHost()) &&
                  Scheduling.RegisterScopeProvider(Worlds.ScopeProvider()),
              "Could not connect Scheduler topology");
        Check(bool(Scheduling.SetEpochBoundaryHandler(
                  SchedulerEpochBoundaryHandler{
                      &Boundary, [](void*) noexcept {}, [](void*) noexcept {},
                      {}, [](void*) noexcept { return true; }})),
              "Could not configure Epoch boundary");
    }
};

void RunEpoch(Runtime& runtime) {
    auto result = runtime.Scheduling.Run(
        1, SchedulerEpochPreparationHook{
               &runtime.Changes,
               [](void* context) noexcept {
                   static_cast<RuntimeChangeCoordinator*>(context)
                       ->PrepareControlThread();
                   return true;
               }});
    Check(result && !result.Value().CoreFatal, "Editor Host Epoch failed");
    static_cast<void>(runtime.Changes.CompletePublicationsAtEpochBoundary());
    runtime.Changes.PrepareControlThread();
}

void Drive(Runtime& runtime, RuntimeChangeTicket ticket, const char* operation) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        runtime.Changes.PrepareControlThread();
        const auto status = runtime.Changes.Query(ticket);
        if (status.State == RuntimeChangeState::Published) return;
        if (status.State == RuntimeChangeState::Failed) {
            throw std::runtime_error(std::string(operation) + ": " +
                (status.Failure ? std::string(status.Failure->Code()) + " " +
                                      std::string(status.Failure->Message()) : "unknown"));
        }
        if (status.State == RuntimeChangeState::Queued) RunEpoch(runtime);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error(std::string(operation) + " timed out");
}

template <TypedControlApi TApi>
void CheckControl(const ModuleDescriptorSnapshot& descriptor,
                  abi::ObjectScope scope, std::uint8_t access) {
    const auto found = std::find_if(
        descriptor.Controls.begin(), descriptor.Controls.end(),
        [](const auto& control) { return control.Type == TApi::TyeControlType; });
    Check(found != descriptor.Controls.end() &&
              found->Scope == scope &&
              found->AllowedAccess == access &&
              found->InterfaceVersion == TApi::TyeInterfaceVersion &&
              found->InterfaceSize == sizeof(TApi) &&
              found->ContractHash == TApi::TyeContractHash &&
              found->Interface != nullptr,
          "Editor typed Control descriptor does not match its public API");
}

struct EditorRoundTripCommand final {
    ControlBinding<editor::EditorAuthorControlApi> Author;
    ControlBinding<editor::EditorSnapshotControlApi> Snapshot;
    ControlBinding<editor::EditorInputControlApi> Input;
    bool* Completed = nullptr;
    int* Phase = nullptr;

    Result<void> Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        auto author = context.Write(world.Get<editor::EditorAuthorControlApi>());
        if (!author) return Result<void>::Failure(author.GetError());
        auto snapshot = context.Read(world.Get<editor::EditorSnapshotControlApi>());
        if (!snapshot) return Result<void>::Failure(snapshot.GetError());
        auto input = context.Write(world.Get<editor::EditorInputControlApi>());
        if (!input) return Result<void>::Failure(input.GetError());
        Author = std::move(author).Value();
        Snapshot = std::move(snapshot).Value();
        Input = std::move(input).Value();
        *Phase = 1;
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        try {
            if (*Completed) return CommandResult::Success();
            *Phase = 2;
            auto author = context.Write(Author);
            auto snapshot = context.Read(Snapshot);
            auto input = context.Write(Input);
            if (!author || !snapshot || !input)
                return CommandResult::Fatal("editor.lease", "Typed Control lease failed.");
            auto authorLease = std::move(author).Value();
            auto snapshotLease = std::move(snapshot).Value();
            auto inputLease = std::move(input).Value();
            *Phase = 3;

            const editor::WindowInput window{1, {"Project", 7},
                                              {24, 24, 320, 180}};
            const editor::WidgetInput widgets[]{
                {1, 2, editor::Text, {"Sample Project", 14}},
                {1, 3, editor::Button, {"Build", 5}},
            };
            const editor::FrameInput frame{&window, 1, widgets, 2};
            if (authorLease.Api().SubmitFrame(authorLease.Instance(), &frame) !=
                editor::Ok)
                return CommandResult::Fatal("editor.frame", "Frame submission failed.");
            *Phase = 4;

            editor::SnapshotInfo described{};
            editor::SnapshotInfo read{};
            editor::WindowSnapshot windowOut{};
            editor::WidgetSnapshot widgetOut[2]{};
            if (snapshotLease.Api().DescribeSnapshot(snapshotLease.Instance(),
                                                     &described) != editor::Ok ||
                snapshotLease.Api().ReadSnapshot(snapshotLease.Instance(),
                    &windowOut, 1, widgetOut, 2, &read) != editor::Ok ||
                read.Stamp != described.Stamp || read.WindowCount != 1 ||
                read.WidgetCount != 2 ||
                std::strcmp(windowOut.Title, "Project") != 0 ||
                std::strcmp(widgetOut[0].Content, "Sample Project") != 0 ||
                widgetOut[1].Kind != editor::Button ||
                std::strcmp(widgetOut[1].Content, "Build") != 0)
                return CommandResult::Fatal("editor.snapshot", "Frame snapshot differs.");
            *Phase = 5;

            if (inputLease.Api().SubmitButton(inputLease.Instance(), read.Stamp,
                                              1, 2) != editor::Invalid ||
                inputLease.Api().SubmitButton(inputLease.Instance(), read.Stamp,
                                              1, 3) != editor::Ok)
                return CommandResult::Fatal("editor.input", "Button dispatch failed.");
            *Phase = 6;
            editor::ButtonEvent event{};
            if (authorLease.Api().PopEvent(authorLease.Instance(), &event) !=
                    editor::Ok ||
                event.Stamp != read.Stamp || event.WindowId != 1 ||
                event.WidgetId != 3 ||
                authorLease.Api().PopEvent(authorLease.Instance(), &event) !=
                    editor::Missing)
                return CommandResult::Fatal("editor.event", "Button event differs.");
            *Phase = 7;
            *Completed = true;
            return CommandResult::Success();
        } catch (...) {
            return CommandResult::Fatal("editor.exception", "Editor command threw.");
        }
    }
};

void Test(const std::filesystem::path& manifest) {
    TempDirectory temp;
    Runtime runtime;
    Check(std::filesystem::is_regular_file(manifest),
          "Generated Editor sidecar is missing");
    auto loaded = runtime.Modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = temp.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest});
    Check(bool(loaded), loaded ? "" : "Editor definition load failed: " +
        std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
    const auto module = loaded.Value();
    const auto* descriptor = runtime.Modules.GetDescriptor(module);
    Check(descriptor && descriptor->Controls.size() ==
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
              8,
#else
              4,
#endif
          "Editor definition typed Control count changed");
    CheckControl<editor::EditorProjectAuthorApi>(
        *descriptor, abi::ObjectScope::Static, abi::ControlAccessRead | abi::ControlAccessWrite);
    CheckControl<editor::EditorAuthorControlApi>(
        *descriptor, abi::ObjectScope::World, abi::ControlAccessWrite);
    CheckControl<editor::EditorSnapshotControlApi>(
        *descriptor, abi::ObjectScope::World, abi::ControlAccessRead);
    CheckControl<editor::EditorInputControlApi>(
        *descriptor, abi::ObjectScope::World, abi::ControlAccessWrite);
#if defined(TYE_EDITOR_LIVE_UI_ENABLED)
    CheckControl<editor::EditorSimulationStateApi>(
        *descriptor, abi::ObjectScope::World, abi::ControlAccessRead);
    CheckControl<editor::EditorSimulationRequestApi>(
        *descriptor, abi::ObjectScope::World, abi::ControlAccessWrite);
    CheckControl<editor::EditorSimulationControlApi>(
        *descriptor, abi::ObjectScope::World, abi::ControlAccessWrite);
    CheckControl<editor::EditorUiFrameApi>(
        *descriptor, abi::ObjectScope::Static, abi::ControlAccessWrite);
#endif

    auto created = runtime.Worlds.CreateWorld(
        "Stage2EditorHost", ValidationMode::Safe, WorldModuleMode::Manual);
    Check(bool(created), "Could not create Editor test World");
    const auto world = created.Value();
    Check(bool(runtime.Scheduling.Prepare()), "Could not prepare Scheduler");
    auto installed = runtime.Changes.Install(world, module);
    Check(bool(installed), installed ? "" :
          "Editor install could not be staged: " +
              std::string(installed.GetError().Code()) + " " + std::string(installed.GetError().Message()));
    Drive(runtime, installed.Value(), "Editor install");
    Check(runtime.Worlds.HasModuleBinding(world, module),
          "Editor install did not bind its World");

    bool completed = false;
    int phase = 0;
    {
        WorldCommandSystemHost host("Stage2.EditorRoundTrip",
                                    runtime.Worlds.ModuleBindingOwner(world, module));
        Check(bool(host.Connect(*runtime.Worlds.GetWorldSystemHost(world))),
              "Could not connect Editor test Command");
        auto update = host.BeginUpdate();
        Check(bool(update.Bind<EditorRoundTripCommand>(
                  CommandSpec{.Name = "Stage2.EditorRoundTrip.Authorized"},
                  EditorRoundTripCommand{.Completed = &completed,
                                         .Phase = &phase})) &&
                  bool(update.Commit()),
              "Could not bind Editor test Command");
        auto unit = runtime.Worlds.BuildWorldPlanUnit(world);
        Check(bool(unit), unit ? "" : "Editor World plan failed: " +
              std::string(unit.GetError().Code()) + " " + std::string(unit.GetError().Message()));
        Check(!unit.Value()->Commands().Nodes.empty(),
              "Editor World plan omitted test Command");
        auto republished = runtime.Changes.RequestValidationMode(
            world, ValidationMode::Debug);
        Check(bool(republished), republished ? "" :
              "Editor Command plan could not be staged: " +
              std::string(republished.GetError().Code()) + " " +
              std::string(republished.GetError().Message()));
        Drive(runtime, republished.Value(), "Editor Command plan publication");
        RunEpoch(runtime);
        Check(completed, "Authorized Editor Command did not complete round trip; phase " +
                             std::to_string(phase));
        host.Disconnect();
    }

    auto uninstalled = runtime.Changes.Uninstall(world, module);
    Check(bool(uninstalled), "Editor uninstall could not be staged");
    Drive(runtime, uninstalled.Value(), "Editor uninstall");
    Check(!runtime.Worlds.HasModuleBinding(world, module) &&
              runtime.Worlds.GetLocalOpaque(
                  world, editor::EditorAuthorControlApi::TyeControlType) == nullptr &&
              runtime.Worlds.GetLocalOpaque(
                  world, editor::EditorSnapshotControlApi::TyeControlType) == nullptr &&
              runtime.Worlds.GetLocalOpaque(
                  world, editor::EditorInputControlApi::TyeControlType) == nullptr,
          "Uninstalled Editor Control remained visible in World");
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();
    auto unloaded = runtime.Changes.RequestUnload(module);
    Check(bool(unloaded), "Editor unload could not be staged");
    Drive(runtime, unloaded.Value(), "Editor unload");
    Check(!runtime.Modules.IsLoaded(module),
          "Retired Editor generation remains loaded");
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: HostInstallTest EDITOR_SIDECAR\n");
        return 2;
    }
    try {
        Test(argv[1]);
        std::puts("Editor Host install, authorized Command round trip and retirement passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Editor Host install: %s\n", error.what());
        return 1;
    }
}
