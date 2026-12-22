#include <Editor/base/EditorUiService.hpp>
#include <Editor/base/ConsolePanelRenderer.hpp>
#include <Editor/base/ProjectIconTypes.hpp>

#include <array>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void TestConsolePanel() {
    using namespace tye::editor;
    Check(ConsolePanelRenderer{}.ClearOnPlay(),
          "Console Clear on Play default differs from the fixed upstream baseline");
    constexpr tye::ModuleGenerationOwner owner{{5, 2}, 11};
    UiService service(owner);
    ConsolePanelRequest request{};
    Check(service.ReadConsolePanelRequest(request) &&
              request.FromRevision == 1 &&
              request.MaximumEvents == MaxConsoleBatchEvents,
          "Console did not begin at the Editor generation cursor");
    std::string code = "module.started";
    std::string message = "Module started";
    ConsolePanelEventInput event{
        1, tye::Severity::Info,
        {7, 3},
        {code.data(), code.size()}, {message.data(), message.size()},
    };
    ConsolePanelBatchInput batch{};
    batch.Events = &event;
    batch.EventCount = 1;
    batch.NextRevision = 3;
    batch.ContinuationRevision = 2;
    batch.HasMore = 1;
    Check(service.PublishConsolePanel(batch),
          "Console rejected a complete diagnostic batch");
    code[0] = 'X';
    message[0] = 'X';
    auto snapshot = service.ReadConsolePanel();
    Check(snapshot && snapshot->Events.size() == 1 &&
              snapshot->Events[0].Code == "module.started" &&
              snapshot->Events[0].Message == "Module started" &&
              snapshot->Events[0].World == tye::WorldHandle{7, 3} &&
              snapshot->InfoCount == 1 && snapshot->HasMore &&
              service.ReadConsolePanelRequest(request) &&
              request.FromRevision == 2,
          "Console retained borrowed text or failed to advance its cursor");
    Check(!service.PublishConsolePanel(batch),
          "Console accepted a stale batch after cursor advancement");

    ConsolePanelBatchInput skipped{};
    skipped.FromRevision = 2;
    skipped.NextRevision = 3;
    skipped.ContinuationRevision = 3;
    Check(!service.PublishConsolePanel(skipped) &&
              service.ReadConsolePanelRequest(request) &&
              request.FromRevision == 2,
          "Console accepted an empty batch that silently skipped a revision");

    ConsolePanelBatchInput incomplete{};
    incomplete.FromRevision = 2;
    incomplete.NextRevision = 3;
    incomplete.Complete = 0;
    incomplete.BudgetRejectedCount = 1;
    Check(service.PublishConsolePanel(incomplete) &&
              service.ReadConsolePanelRequest(request) &&
              request.FromRevision == 2 &&
              !service.ReadConsolePanel()->ReaderComplete &&
              service.ReadConsolePanel()->BudgetRejectedCount == 1,
          "Incomplete reader publication advanced the cursor or hid failure");

    const char warningCode[] = "runtime.gap";
    const char warningMessage[] = "One event was lost";
    event = {3, tye::Severity::Warning, {},
             {warningCode, sizeof(warningCode) - 1},
             {warningMessage, sizeof(warningMessage) - 1}};
    batch = {};
    batch.Events = &event;
    batch.EventCount = 1;
    batch.FromRevision = 2;
    batch.OldestRevision = 3;
    batch.NextRevision = 4;
    batch.ContinuationRevision = 4;
    batch.RevisionGap = 1;
    batch.DroppedCount = 1;
    batch.RevisionGap = 0;
    Check(!service.PublishConsolePanel(batch),
          "Console accepted a silent diagnostic revision gap");
    batch.RevisionGap = 1;
    Check(service.PublishConsolePanel(batch) &&
              service.ReadConsolePanelRequest(request) &&
              request.FromRevision == 4,
          "Console did not recover its cursor after a retained-window gap");
    snapshot = service.ReadConsolePanel();
    Check(snapshot && snapshot->HasGap && snapshot->DroppedCount == 1 &&
              snapshot->WarningCount == 1 && snapshot->ReaderComplete,
          "Console hid a diagnostic gap or severity count");

    batch.FromRevision = 4;
    batch.OldestRevision = 4;
    batch.NextRevision = 5;
    batch.ContinuationRevision = 5;
    batch.RevisionGap = 0;
    event.Revision = 4;
    event.Code.Size = MaxConsoleCodeBytes + 1;
    Check(!service.PublishConsolePanel(batch),
          "Console accepted an oversized diagnostic code");
    event.Code.Size = sizeof(warningCode) - 1;
    Check(service.ClearConsolePanel() &&
              service.ReadConsolePanel()->Events.empty() &&
              !service.ReadConsolePanel()->HasGap &&
              service.ReadConsolePanelRequest(request) &&
              request.FromRevision == 4,
          "Console clear changed the Host cursor instead of only the view");

    std::array<ConsolePanelEventInput, MaxConsoleBatchEvents> many{};
    const char bulkCode[] = "runtime.batch";
    const char bulkMessage[] = "Batch event";
    for (std::uint32_t batchIndex = 0; batchIndex < 9; ++batchIndex) {
        const auto firstRevision = static_cast<std::uint64_t>(4) +
            batchIndex * MaxConsoleBatchEvents;
        for (std::uint32_t index = 0; index < many.size(); ++index) {
            many[index] = {
                firstRevision + index, tye::Severity::Info,
                {},
                {bulkCode, sizeof(bulkCode) - 1},
                {bulkMessage, sizeof(bulkMessage) - 1},
            };
        }
        ConsolePanelBatchInput bulk{};
        bulk.Events = many.data();
        bulk.EventCount = static_cast<std::uint32_t>(many.size());
        bulk.FromRevision = firstRevision;
        bulk.NextRevision = firstRevision + many.size();
        bulk.ContinuationRevision = bulk.NextRevision;
        Check(service.PublishConsolePanel(bulk),
              "Console failed a bounded batch publication");
    }
    snapshot = service.ReadConsolePanel();
    Check(snapshot && snapshot->Events.size() == MaxConsoleRetainedEvents &&
              snapshot->Events.front().Revision == 132 &&
              snapshot->DisplayOverwrittenCount == 128 &&
              snapshot->InfoCount == MaxConsoleRetainedEvents,
          "Console did not bound display retention or disclose overwrites");

    UiService replacement({{5, 2}, 12});
    Check(replacement.ReadConsolePanelRequest(request) &&
              request.FromRevision == 1 &&
              !replacement.ReadConsolePanel(),
          "A new Editor generation inherited a retired Console cursor");
    service.Retire();
    Check(!service.ReadConsolePanelRequest(request) &&
              !service.PublishConsolePanel(batch) &&
              !service.ReadConsolePanel() &&
              !service.ClearConsolePanel(),
          "A retired Editor service accepted Console requests");
}

void TestConsoleErrorWatermark() {
    using namespace tye::editor;
    constexpr tye::ModuleGenerationOwner owner{{5, 2}, 11};
    constexpr tye::WorldHandle first{7, 3};
    constexpr tye::WorldHandle second{8, 1};
    UiService service(owner);
    auto firstDomain = std::make_shared<World>(first, owner);
    auto secondDomain = std::make_shared<World>(second, owner);
    Check(service.Register(first, owner, firstDomain) &&
              service.Register(second, owner, secondDomain),
          "Console watermark worlds could not be registered");
    std::uint64_t revision = 99;
    Check(service.ReadRecentErrorRevision(first, revision) && revision == 0,
          "A new World inherited a Console error watermark");

    const char code[] = "runtime.error";
    const char message[] = "Error before a burst";
    ConsolePanelEventInput error{1, tye::Severity::RecoverableError, first,
        {code, sizeof(code) - 1}, {message, sizeof(message) - 1}};
    ConsolePanelBatchInput batch{};
    batch.Events = &error;
    batch.EventCount = 1;
    batch.NextRevision = 2;
    batch.ContinuationRevision = 2;
    Check(service.PublishConsolePanel(batch),
          "Console rejected the first World error");

    std::array<ConsolePanelEventInput, MaxConsoleBatchEvents> infos{};
    for (std::uint32_t batchIndex = 0; batchIndex < 9; ++batchIndex) {
        const auto firstRevision = static_cast<std::uint64_t>(2) +
            batchIndex * MaxConsoleBatchEvents;
        for (std::uint32_t index = 0; index < infos.size(); ++index)
            infos[index] = {firstRevision + index, tye::Severity::Info,
                first, {code, sizeof(code) - 1},
                {message, sizeof(message) - 1}};
        batch = {};
        batch.Events = infos.data();
        batch.EventCount = static_cast<std::uint32_t>(infos.size());
        batch.FromRevision = firstRevision;
        batch.NextRevision = firstRevision + infos.size();
        batch.ContinuationRevision = batch.NextRevision;
        Check(service.PublishConsolePanel(batch),
              "Console rejected a valid burst batch");
    }
    const auto snapshot = service.ReadConsolePanel();
    Check(snapshot && snapshot->Events.size() == MaxConsoleRetainedEvents &&
              snapshot->Events.front().Revision == 130 &&
              service.ReadRecentErrorRevision(first, revision) &&
              revision == 1,
          "Console lost an error watermark when display retention trimmed it");
    Check(service.ReadRecentErrorRevision(second, revision) && revision == 0,
          "Console leaked an error watermark into another World");

    error.Revision = 1154;
    error.World = second;
    batch = {};
    batch.Events = &error;
    batch.EventCount = 1;
    batch.FromRevision = 1154;
    batch.NextRevision = 1155;
    batch.ContinuationRevision = 1155;
    Check(service.PublishConsolePanel(batch) &&
              service.ReadRecentErrorRevision(second, revision) &&
              revision == 1154,
          "Console did not track the second World independently");
    service.Unregister(first, owner);
    Check(!service.ReadRecentErrorRevision(first, revision),
          "Unregistered World retained a Console error watermark");
    service.Retire();
    Check(!service.ReadRecentErrorRevision(second, revision),
          "Retired Editor service exposed a Console error watermark");
}

void Run() {
    TestConsolePanel();
    TestConsoleErrorWatermark();
    constexpr tye::ModuleGenerationOwner owner{{5, 2}, 11};
    constexpr tye::WorldHandle first{7, 3};
    constexpr tye::WorldHandle second{8, 1};
    auto firstDomain = std::make_shared<tye::editor::World>(first, owner);
    auto secondDomain = std::make_shared<tye::editor::World>(second, owner);
    tye::editor::UiService service(owner);
    using namespace tye::editor;
    Check(ProjectIconFor({"Assets", "Assets", DirectoryPanelEntryKind::Directory}) ==
              ProjectIconKind::Folder &&
          ProjectIconFor({"asset.FBX", "asset.FBX", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Model &&
          ProjectIconFor({"note.md", "note.md", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Readme &&
          ProjectIconFor({"note.txt", "note.txt", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Text &&
          ProjectIconFor({"sound.ogg", "sound.ogg", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Audio &&
          ProjectIconFor({"font.ttf", "font.ttf", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Font &&
          ProjectIconFor({"tool.py", "tool.py", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Script &&
          ProjectIconFor({"image.png", "image.png", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Texture &&
          ProjectIconFor({"image.TGA", "image.TGA", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Texture &&
          ProjectIconFor({"image.jpg", "image.jpg", DirectoryPanelEntryKind::File}) ==
              ProjectIconKind::Texture &&
          ProjectIconFor({"escape", "asset.FBX", DirectoryPanelEntryKind::Symlink}) ==
              ProjectIconKind::File,
          "project icons did not preserve existing type mappings and fallback");
    const std::pair<const char*, ProjectIconKind> fileTypes[] = {
        {"Body.mat", ProjectIconKind::Material},
        {"Body.MATERIAL", ProjectIconKind::Material},
        {"Module.cpp", ProjectIconKind::CppSource},
        {"Module.CC", ProjectIconKind::CppSource},
        {"Module.cxx", ProjectIconKind::CppSource},
        {"Module.hpp", ProjectIconKind::CppHeader},
        {"Module.HH", ProjectIconKind::CppHeader},
        {"Module.hxx", ProjectIconKind::CppHeader},
        {"Module.chh", ProjectIconKind::CppHeader},
        {"codec.C", ProjectIconKind::CSource},
        {"codec.h", ProjectIconKind::CHeader},
        {"codec.h.backup", ProjectIconKind::File},
        {"unknown", ProjectIconKind::File}
        ,{"Default.world", ProjectIconKind::World}
        ,{"Default.WORLD", ProjectIconKind::World}
        ,{"Default.world.json", ProjectIconKind::File}
    };
    for (const auto& [name, kind] : fileTypes)
        Check(ProjectIconFor({name, name, DirectoryPanelEntryKind::File}) == kind,
              "material or source/header icon classification was incorrect");
    Check(ProjectIconFor({"linked.cpp", "linked.cpp", DirectoryPanelEntryKind::Symlink}) ==
              ProjectIconKind::File &&
          ProjectIconFor({"Folder.hpp", "Folder.hpp", DirectoryPanelEntryKind::Directory}) ==
              ProjectIconKind::Folder,
          "file extensions overrode directory or symlink semantics");
    Check(ProjectIconExtent(160.f, 2.f) == 128.f &&
              ProjectIconExtent(32.f, 2.f) == 16.f &&
              ProjectIconExtent(8.f, 1.f) == 0.f &&
              ProjectIconExtent(-1.f, 1.f) == 0.f,
          "project icon exceeded its narrow dock cell");
    DirectoryPanelRequest directoryRequest{};
    Check(service.TakeDirectoryPanelRequest(directoryRequest) &&
              directoryRequest.Size == 0 &&
              !service.TakeDirectoryPanelRequest(directoryRequest),
          "project directory did not request its root exactly once");
    std::string projectName = "Example Project";
    std::string folder = "Assets";
    std::string filename = "scene.json";
    std::string filePath = "Assets/scene.json";
    const DirectoryPanelEntryInput rootEntries[]{
        {{folder.data(), folder.size()}, {folder.data(), folder.size()},
         DirectoryPanelEntryKind::Directory},
    };
    const DirectoryPanelInput rootInput{
        sizeof(DirectoryPanelInput), {projectName.data(), projectName.size()},
        {}, rootEntries, 1, {},
    };
    Check(service.PublishDirectoryPanel(rootInput),
          "project directory root publication failed");
    projectName[0] = 'X';
    folder[0] = 'X';
    const auto rootDirectory = service.ReadDirectoryPanel();
    Check(rootDirectory && rootDirectory->Heading == "Example Project" &&
              rootDirectory->Directory.empty() && rootDirectory->Entries.size() == 1 &&
              rootDirectory->Entries[0].Path == "Assets" &&
              rootDirectory->Entries[0].Kind == DirectoryPanelEntryKind::Directory,
          "project directory retained borrowed input text");
    Check(service.RequestDirectoryPanel("Assets") &&
              service.TakeDirectoryPanelRequest(directoryRequest) &&
              directoryRequest.Size == 6 &&
              std::strcmp(directoryRequest.Directory, "Assets") == 0,
          "project directory did not emit a folder navigation request");
    const DirectoryPanelEntryInput fileEntries[]{
        {{filePath.data(), filePath.size()},
         {filename.data(), filename.size()}, DirectoryPanelEntryKind::File},
    };
    const DirectoryPanelInput fileInput{
        sizeof(DirectoryPanelInput), {}, {"Assets", 6}, fileEntries, 1, {},
    };
    Check(service.PublishDirectoryPanel(fileInput) &&
              service.ReadDirectoryPanel()->Entries[0].Name == "scene.json" &&
              !service.SelectProjectFile("Assets/missing.json") &&
              service.SelectProjectFile("Assets/scene.json") &&
              service.ReadSelectedProjectFile() &&
              service.ReadSelectedProjectFile()->Path == "Assets/scene.json" &&
              service.PublishDirectoryPanel(fileInput) &&
              service.ReadSelectedProjectFile() &&
              service.RequestDirectoryPanel({}) &&
              !service.ReadSelectedProjectFile() &&
              service.TakeDirectoryPanelRequest(directoryRequest) &&
              directoryRequest.Size == 0,
          "project file selection did not survive refresh or clear on navigation");
    Check(service.PublishDirectoryPanel(fileInput) &&
              service.SelectProjectFile("Assets/scene.json"),
          "project file could not be selected after returning to its folder");
    const DirectoryPanelInput branchInput{
        sizeof(DirectoryPanelInput), {}, {"Assets/Textures", 15}, nullptr, 0, {},
    };
    const auto activeListing = service.ReadDirectoryPanel();
    Check(service.RequestDirectoryTree("Assets/Textures") &&
              service.TakeDirectoryPanelRequest(directoryRequest) &&
              std::string_view(directoryRequest.Directory, directoryRequest.Size) == "Assets/Textures" &&
              !service.TakeDirectoryPanelRequest(directoryRequest) &&
              service.PublishDirectoryPanel(branchInput) &&
              service.ReadDirectoryTree()->Directory == "Assets/Textures" &&
              service.ReadDirectoryPanel() == activeListing &&
              service.ReadSelectedProjectFile()->Path == "Assets/scene.json",
          "expanding a directory changed the active asset list or selection");
    Check(service.RequestDirectoryTree("Assets/Textures") &&
              service.TakeDirectoryPanelRequest(directoryRequest) &&
              service.RequestDirectoryPanel({}) &&
              !service.TakeDirectoryPanelRequest(directoryRequest) &&
              service.PublishDirectoryPanel(branchInput) &&
              service.TakeDirectoryPanelRequest(directoryRequest) && directoryRequest.Size == 0 &&
              service.PublishDirectoryPanel(rootInput) && service.ReadDirectoryPanel()->Directory.empty(),
          "navigation was lost or published into the tree during an expansion read");
    Check(service.PublishDirectoryPanel(fileInput) && service.SelectProjectFile("Assets/scene.json"),
          "could not restore file selection after the tree navigation check");
    const DirectoryPanelEntryInput symlinkEntries[]{
        {{filePath.data(), filePath.size()},
         {filename.data(), filename.size()}, DirectoryPanelEntryKind::Symlink},
    };
    const DirectoryPanelInput symlinkInput{
        sizeof(DirectoryPanelInput), {}, {"Assets", 6}, symlinkEntries, 1, {},
    };
    Check(service.PublishDirectoryPanel(symlinkInput) &&
              !service.ReadSelectedProjectFile() &&
              !service.SelectProjectFile("Assets/scene.json"),
          "a replaced file or symlink kept an authorized selection");
    BuildPanelAction buildAction{};
    Check(!service.RequestProjectBuild() &&
              !service.TakeProjectBuildAction(buildAction),
          "Editor accepted a build before Host authorization");
    std::string artifact = "Cache/Game.dylib";
    BuildPanelInput buildInput{};
    buildInput.CanStart = 1;
    buildInput.ActiveArtifact = {artifact.data(), artifact.size()};
    std::string copiedArtifact;
    BuildPanelSnapshotSink buildSink{};
    buildSink.Context = &copiedArtifact;
    buildSink.SetSnapshot = [](void* context, const BuildPanelInput* input) noexcept {
        try {
            *static_cast<std::string*>(context) =
                std::string(input->ActiveArtifact.Data, input->ActiveArtifact.Size);
            return input->StructSize == sizeof(*input) && input->CanStart == 1 ? 1u : 0u;
        } catch (...) { return 0u; }
    };
    Check(!service.ReadProjectBuildPanel(buildSink), "Build snapshot available before Host publication");
    Check(service.PublishProjectBuildPanel(buildInput) && service.ReadProjectBuildPanel(buildSink) &&
              copiedArtifact == artifact, "public Build snapshot did not copy Host state");
    BuildPanelSnapshotSink invalidSink{};
    Check(!service.ReadProjectBuildPanel(invalidSink), "Build accepted an incomplete snapshot sink");
    Check(service.PublishProjectBuildPanel(buildInput) &&
              service.ReadProjectBuildPanel() &&
              service.ReadProjectBuildPanel()->CanStart &&
              service.RequestProjectBuild("Build/Runtime.json") &&
              !service.RequestProjectBuild() &&
              !service.ReadProjectBuildPanel()->CanStart &&
              service.TakeProjectBuildAction(buildAction) &&
              buildAction.Kind == BuildPanelActionKind::Start &&
              std::string_view(buildAction.Description) == "Build/Runtime.json" &&
              !service.TakeProjectBuildAction(buildAction),
          "Build request did not remain single-flight until Host publication");
    buildInput.CanStart = 0;
    buildInput.CanCancel = 1;
    buildInput.Phase = BuildPanelPhase::Running;
    Check(service.PublishProjectBuildPanel(buildInput) &&
              service.ReadProjectBuildPanel()->Phase == BuildPanelPhase::Running &&
              service.ReadProjectBuildPanel()->ActiveArtifact ==
                  "Cache/Game.dylib" &&
              service.RequestProjectBuildCancel() &&
              !service.RequestProjectBuildCancel() &&
              !service.ReadProjectBuildPanel()->CanCancel &&
              service.ReadProjectBuildPanel()->Phase ==
                  BuildPanelPhase::Running &&
              service.TakeProjectBuildAction(buildAction) &&
              buildAction.Kind == BuildPanelActionKind::Cancel,
          "Cancel request was lost or displayed as completed prematurely");
    buildInput.Phase = BuildPanelPhase::CancelRequested;
    buildInput.CanCancel = 0;
    Check(service.PublishProjectBuildPanel(buildInput) &&
              service.ReadProjectBuildPanel()->Phase ==
                  BuildPanelPhase::CancelRequested &&
              !service.RequestProjectBuildCancel(),
          "Host cancellation intent was not preserved");
    std::string diagnostic = "The compiler was cancelled.";
    buildInput.Phase = BuildPanelPhase::Cancelled;
    buildInput.CanStart = 1;
    buildInput.DiagnosticMessage = {diagnostic.data(), diagnostic.size()};
    Check(service.PublishProjectBuildPanel(buildInput),
          "terminal build publication failed");
    diagnostic[0] = 'X';
    artifact[0] = 'X';
    Check(service.ReadProjectBuildPanel()->Phase == BuildPanelPhase::Cancelled &&
              service.ReadProjectBuildPanel()->DiagnosticMessage ==
                  "The compiler was cancelled." &&
              service.ReadProjectBuildPanel()->ActiveArtifact ==
                  "Cache/Game.dylib",
          "Editor retained borrowed Host build status text");
    buildInput.CanStart = 2;
    Check(!service.PublishProjectBuildPanel(buildInput),
          "Editor accepted an invalid Host build status");
    buildInput.CanStart = 1;
    service.ClearProjectSelection();
    Check(!service.Register(first, {{5, 2}, 12}, firstDomain) &&
              service.Register(first, owner, firstDomain) &&
              service.Register(first, owner, firstDomain) &&
              service.Register(second, owner, secondDomain) &&
              service.IsRegistered(first) && service.IsRegistered(second),
          "World registration did not enforce the Static service generation");

    tye::WorldHandle selected{};
    tye::editor::SimulationMode mode{};
    Check(service.Active(selected, mode) == firstDomain &&
              selected == first && mode == tye::editor::SimulationMode::Running,
          "WorldLocal registration did not select a live World");
    tye::editor::SimulationTickGate gate{};
    Check(service.ReadTickGate(first, gate) && gate.Advance == 1 &&
              gate.TransitionRevision == 1,
          "running World was not advanced by default");
    Check(service.SetAction(first, tye::editor::SimulationAction::Pause) &&
              service.ReadTickGate(first, gate) && gate.Advance == 0 &&
              gate.Mode == tye::editor::SimulationMode::Paused &&
              gate.TransitionRevision == 2,
          "Pause did not gate only the selected World simulation");
    Check(service.SetAction(first, tye::editor::SimulationAction::Step) &&
              service.ReadTickGate(first, gate) && gate.Advance == 1 &&
              service.ReadTickGate(first, gate) && gate.Advance == 0 &&
              gate.Mode == tye::editor::SimulationMode::Paused,
          "Step did not allow exactly one paused simulation Epoch");
    Check(service.SetAction(first, tye::editor::SimulationAction::Stop) &&
              service.ReadTickGate(first, gate) && gate.Advance == 0 &&
              gate.TransitionRevision == 3 &&
              service.ReadTickGate(second, gate) && gate.Advance == 1,
          "Stop affected another World or failed to publish its transition");
    tye::editor::SimulationState state{};
    Check(service.ReadSimulationState(first, state) && state.Selected == 1 &&
              state.Mode == tye::editor::SimulationMode::Stopped &&
              !service.RequestSimulation(first, tye::editor::SimulationIntent::Pause, 2) &&
              service.RequestSimulation(first, tye::editor::SimulationIntent::Pause, state.TransitionRevision) &&
              service.ReadSimulationState(first, state) &&
              service.RequestSimulation(first, tye::editor::SimulationIntent::Step, state.TransitionRevision) &&
              service.ReadSimulationState(first, state) && state.StepPending == 1 &&
              service.ReadSimulationState(first, state) && state.StepPending == 1 &&
              !service.RequestSimulation(first, tye::editor::SimulationIntent::Step, state.TransitionRevision) &&
              !service.RequestSimulation(second, tye::editor::SimulationIntent::Pause, 1) &&
              service.ReadTickGate(first, gate) && gate.Advance == 1 &&
              service.ReadTickGate(first, gate) && gate.Advance == 0 &&
              service.ReadSimulationState(first, state) && state.StepPending == 0,
          "Automation intents lost revision/selection or consumed/merged a step");
    Check(!service.SetAction(second, tye::editor::SimulationAction::Pause) &&
              service.Select(second) &&
              service.SetAction(second, tye::editor::SimulationAction::Pause) &&
              service.Active(selected, mode) == secondDomain &&
              selected == second && mode == tye::editor::SimulationMode::Paused,
          "UI action was not restricted to the selected World");
    service.Unregister(second, owner);
    Check(!service.IsRegistered(second) && service.IsRegistered(first) &&
              service.Active(selected, mode) == firstDomain && selected == first,
          "retiring the selected World did not move focus to a live World");
    service.Unregister(first, owner);
    Check(service.ReadTickGate(first, gate),
          "one Control retirement removed another live registration");
    service.Unregister(first, owner);
    Check(!service.IsRegistered(first) && !service.Active(selected, mode) &&
              !service.ReadTickGate(first, gate),
          "last Control retirement left a stale World in Static service");
    service.Retire();
    Check(!service.IsRegistered(first) &&
              !service.Register(first, owner, firstDomain) &&
              !service.SetAction(first, tye::editor::SimulationAction::Play),
          "retired Static service accepted a WorldLocal request");
    Check(!service.RequestDirectoryPanel("Assets") &&
              !service.TakeDirectoryPanelRequest(directoryRequest) &&
              !service.PublishDirectoryPanel(rootInput) &&
              !service.ReadDirectoryPanel() &&
              !service.ReadSelectedProjectFile() &&
              !service.SelectProjectFile("Assets/scene.json") &&
              !service.RequestProjectBuild() &&
              !service.TakeProjectBuildAction(buildAction) &&
              !service.PublishProjectBuildPanel(buildInput) &&
              !service.ReadProjectBuildPanel(),
          "retired Static service retained a project directory lease");
}

void TestRegisteredWorldDirectory() {
    using namespace tye::editor;
    constexpr tye::ModuleGenerationOwner owner{{5, 2}, 11};
    constexpr tye::WorldHandle first{7, 3}, second{8, 1};
    UiService service(owner);
    auto one = std::make_shared<World>(first, owner);
    auto two = std::make_shared<World>(second, owner);
    Check(service.Register(first, owner, one) && service.Register(second, owner, two),
          "World directory fixture failed");
    const auto copied = service.RegisteredWorlds();
    Check(copied == std::vector<tye::WorldHandle>{first, second} && service.Select(second),
          "accepted Worlds missing from directory or could not be selected");
    two.reset();
    Check(service.RegisteredWorlds() == std::vector<tye::WorldHandle>{first} &&
          !service.Select(second) && !service.Select({99, 1}) &&
          copied.size() == 2 && service.Select(first),
          "World directory retained dead targets, fabricated worlds or borrowed storage");
    tye::WorldHandle selected{};
    SimulationMode mode{};
    Check(!service.Select(second) && service.Active(selected, mode) == one && selected == first,
          "rejected World switch changed current context");
    service.Unregister(first, owner);
    Check(service.RegisteredWorlds().empty(), "unregistered World remained selectable");
    service.Retire();
    Check(service.RegisteredWorlds().empty(), "retired Editor retained World directory");
}

}  // namespace

void TestDiscoverStartupWorldDocuments() {
    using namespace tye;
    using namespace tye::editor;
    const ModuleGenerationOwner owner{{5, 2}, 11};
    const WorldHandle first{7, 3}, second{8, 1}, widgetOnly{9, 1};
    UiService service(owner);
    auto one = std::make_shared<World>(first, owner);
    auto two = std::make_shared<World>(second, owner);
    auto tools = std::make_shared<World>(widgetOnly, owner);
    const WindowInput scene{3, {"Scene", 5}, {}, {"Window/Scene", 12}, true,
        WindowDockHint::Center, WindowContentKind::Viewport, 2};
    const WindowInput tool{.Id=4, .Title={"Project tool", 12}, .Closable=false};
    const FrameInput sceneFrame{&scene, 1, nullptr, 0};
    const FrameInput toolFrame{&tool, 1, nullptr, 0};
    Check(service.Register(first, owner, one) && service.Register(second, owner, two) &&
        service.Register(widgetOnly, owner, tools) && one->Submit(&sceneFrame) == Ok &&
        tools->Submit(&toolFrame) == Ok, "startup document fixture failed");
    service.DiscoverOpenWorldDocuments();
    Check(service.WorldDocuments().size() == 1, "a tool-only World produced a scene tab");
    Check(two->Submit(&sceneFrame) == Ok, "second World did not publish its viewport");
    service.DiscoverOpenWorldDocuments();
    const auto documents = service.WorldDocuments();
    WorldHandle active;
    SimulationMode mode;
    Check(documents.size() == 2 && documents[0].World == first && documents[1].World == second &&
        service.Active(active, mode) == one && active == first,
        "late viewport publication lost its tab or stole the active selection");
    Check(service.CloseWorldDocument(first), "could not close the startup tab");
    service.DiscoverOpenWorldDocuments();
    Check(!service.WorldDocuments()[0].Open, "discovery reopened a closed tab");
}

void TestWorldFileOpen() {
    using namespace tye;
    using namespace tye::editor;
    const ModuleGenerationOwner owner{{5, 2}, 11};
    UiService service(owner);
    constexpr std::string_view path = "Source/Assets/Worlds/Default.world";
    const DirectoryPanelEntryInput entries[]{
        {{path.data(), path.size()}, {"Default.world", 13}, DirectoryPanelEntryKind::File},
        {{"Other.world", 11}, {"Other.world", 11}, DirectoryPanelEntryKind::File},
        {{"linked.world", 12}, {"linked.world", 12}, DirectoryPanelEntryKind::Symlink}};
    const DirectoryPanelInput directory{sizeof(directory), {}, {}, entries, 3, {}};
    Check(service.PublishDirectoryPanel(directory) &&
        !service.RequestOpenProjectFile("missing.world") &&
        !service.RequestOpenProjectFile("linked.world") && service.RequestOpenProjectFile(path),
        "open admission did not use the current authorized file list");
    ProjectFileOpenRequest request;
    Check(service.TakeProjectFileOpen(request) && request.RequestId &&
        std::string_view(request.Path, request.PathSize) == path &&
        !service.TakeProjectFileOpen(request) && !service.RequestOpenProjectFile(path),
        "World open request was not copied, single delivery and bounded");
    ProjectFileOpenOutcome outcome{sizeof(outcome), request.RequestId + 1, 0, {}, {"Denied", 6}};
    Check(!service.PublishProjectFileOpen(outcome) && service.ReadProjectFileOpenStatus()->Pending,
        "a mismatched outcome completed the request");
    outcome.RequestId = request.RequestId;
    Check(service.PublishProjectFileOpen(outcome) && !service.ReadProjectFileOpenStatus()->Pending &&
        service.ReadProjectFileOpenStatus()->Error == "Denied" && service.RequestOpenProjectFile(path) &&
        service.TakeProjectFileOpen(request), "failed open did not allow a clean retry");
    outcome = {sizeof(outcome), request.RequestId, 1, {7, 3}, {}};
    Check(!service.PublishProjectFileOpen(outcome), "missing World was reported as an opened viewport");
    auto domain = std::make_shared<World>(outcome.World, owner);
    Check(service.Register(outcome.World, owner, domain) && !service.PublishProjectFileOpen(outcome),
        "a registered domain without a project-authored viewport completed an open");
    const WindowInput window{3, {"World", 5}, {}, {"Window/World", 12}, true,
        WindowDockHint::Center, WindowContentKind::Viewport, 2};
    const FrameInput frame{&window, 1, nullptr, 0};
    Check(domain->Submit(&frame) == Ok, "World viewport declaration failed");
    Check(service.RecordWorldDocument(outcome.World, "Existing World") &&
        service.WorldDocuments().size() == 1 && service.WorldDocuments()[0].Path.empty(),
        "an already visible World could not retain a document before file selection");
    SnapshotInfo info;
    Check(domain->Describe(&info) == Ok &&
        domain->SubmitWindowAction(info.Stamp, 3, ButtonEvent::Action::CloseWindow) == Ok,
        "could not close the test World viewport");
    Check(service.PublishProjectFileOpen(outcome) && !service.ReadProjectFileOpenStatus()->Pending,
        "World open failed to reopen/focus the project viewport");
    WindowSnapshot result;
    Check(domain->Read(&result, 1, nullptr, 0, &info) == Ok && result.Open && result.Focused,
        "successful open did not reopen and focus the World panel");
    WorldHandle active;
    SimulationMode mode;
    Check(service.Active(active, mode) == domain && active == outcome.World,
        "World open did not select the matching registered domain");
    ButtonEvent event;
    while (domain->PopEvent(&event) == Ok) {}
    Check(service.RequestOpenProjectFile(path) && service.TakeProjectFileOpen(request),
        "an already open World could not be selected again");
    outcome.RequestId = request.RequestId;
    Check(service.PublishProjectFileOpen(outcome) &&
        domain->PopEvent(&event) == Ok && event.Kind == ButtonEvent::Action::FocusWindow &&
        domain->PopEvent(&event) == Missing,
        "opening an existing World did not issue exactly one focus action");
    auto documents = service.WorldDocuments();
    Check(documents.size() == 1 && documents[0].World == outcome.World &&
        documents[0].Name == "Default.world" && documents[0].Open,
        "repeated open duplicated or lost the file document identity");
    const WorldHandle second{8, 3};
    auto other = std::make_shared<World>(second, owner);
    Check(other->Submit(&frame) == Ok && service.Register(second, owner, other) &&
        service.RequestOpenProjectFile("Other.world") && service.TakeProjectFileOpen(request),
        "second World document could not be prepared");
    outcome = {sizeof(outcome), request.RequestId, 1, second, {}};
    Check(service.PublishProjectFileOpen(outcome) && service.WorldDocuments().size() == 2 &&
        service.Active(active, mode) == other && active == second,
        "second file did not create and select an independent document");
    BuildPanelAction build;
    Check(!service.RequestWorldBuild({7, 4}, BuildPanelActionKind::WorldFocus) &&
        service.RequestWorldBuild({7, 3}, BuildPanelActionKind::WorldFocus) &&
        service.RequestWorldBuild(second, BuildPanelActionKind::WorldBuild) &&
        !service.RequestWorldBuild({7, 3}, BuildPanelActionKind::WorldFocus) &&
        service.TakeProjectBuildAction(build) &&
        build.Kind == BuildPanelActionKind::WorldBuild && build.World == second &&
        !service.TakeProjectBuildAction(build),
        "manual build must supersede pending focus and retain the exact World");
    Check(service.SelectWorldDocument({7, 3}) && service.Active(active, mode) == domain &&
        service.CloseWorldDocument({7, 3}) && service.Active(active, mode) == other,
        "document switch/close did not preserve and select the other World");
    documents = service.WorldDocuments();
    Check(!documents[0].Open && documents[1].Open && service.SelectWorldDocument({7, 3}),
        "a closed document could not reopen without creating a new World");
    service.Unregister(second, owner);
    Check(service.WorldDocuments().size() == 1 && !service.SelectWorldDocument(second),
        "retired World document remained selectable");
    service.Retire();
    Check(!service.RequestOpenProjectFile(path) && !service.PublishProjectFileOpen(outcome) &&
        !service.ReadProjectFileOpenStatus(), "retired UI retained open state");
}

void TestHierarchyMenuAction() {
    using namespace tye::editor;
    constexpr tye::ModuleGenerationOwner owner{{5, 2}, 11};
    World world({7, 3}, owner);
    const WindowInput window{1, {"Hierarchy", 9}, {}};
    const WidgetInput actions[]{
        {1, 21, ContextAction, {"Create", 6}, 1},
        {1, 22, ContextAction, {"Disabled", 8}, 0},
    };
    const FrameInput frame{&window, 1, actions, 2};
    SnapshotInfo info{};
    Check(world.Submit(&frame) == Ok && world.Describe(&info) == Ok,
        "hierarchy menu actions must publish in the current frame");
    Check(world.SubmitButton(info.Stamp, 1, 22) == Invalid &&
        world.SubmitButton(info.Stamp, 1, 21) == Ok,
        "hierarchy menu must route enabled actions only");
    ButtonEvent event{};
    Check(world.PopEvent(&event) == Ok && event.WidgetId == 21 &&
        event.Kind == ButtonEvent::Action::Activate && event.TargetLow == 0 &&
        event.TargetHigh == 0 && world.PopEvent(&event) == Missing,
        "hierarchy menu must preserve the original action identity and scope");
    const WidgetInput replacement[]{{1, 21, ContextAction, {"Create new", 10}, true}};
    const FrameInput updated{&window, 1, replacement, 1};
    Check(world.Submit(&updated) == Ok && world.SubmitButton(info.Stamp, 1, 21) == Invalid,
        "a replaced frame must reject its old hierarchy menu action");
}

void TestCopiedProjectSelection() {
    using namespace tye::editor;
    constexpr tye::ModuleGenerationOwner owner{{5,2},11};
    UiService service(owner);
    auto world=std::make_shared<World>(tye::WorldHandle{7,3},owner);
    const WindowInput window{1,{"Hierarchy",9},{}};
    const FrameInput frame{&window,1,nullptr,0};
    Check(world->Submit(&frame)==Ok && service.Register({7,3},owner,world),"selection World fixture failed");
    char path[]="Assets/Materials/Test.material";
    const DirectoryPanelEntryInput entry{{path,sizeof(path)-1},{"Test.material",13},DirectoryPanelEntryKind::File};
    const DirectoryPanelInput input{sizeof(input),{}, {}, &entry,1,{}};
    Check(service.PublishDirectoryPanel(input) && service.SelectProjectFile(path),"directory material selection failed");
    path[0]='X';
    ButtonEvent event;
    Check(world->PopEvent(&event)==Ok && event.Kind==ButtonEvent::Action::SelectProjectFile &&
        event.Stamp.World==tye::WorldHandle{7,3} && event.WindowId==0 &&
        std::string_view(event.Text,event.TextSize)=="Assets/Materials/Test.material" && world->PopEvent(&event)==Missing,
        "file selection must copy the path and route once to active World");
    Check(!service.SelectProjectFile("Assets/missing.material") && world->PopEvent(&event)==Missing,
        "unlisted paths cannot produce selection events");
    world->Reset();
    Check(!service.SelectProjectFile("Assets/Materials/Test.material"),"retired World must reject selection delivery");
}

void TestProjectAuthorWithoutWorld(){
    using namespace tye::editor;
    constexpr tye::ModuleGenerationOwner provider{{5,2},11},producer{{8,3},21};UiService service(provider);
    const DirectoryPanelEntryInput entries[]{
        {{"Assets/A.scene",14},{"A.scene",7},DirectoryPanelEntryKind::File},
        {{"Assets/B.scene",14},{"B.scene",7},DirectoryPanelEntryKind::File}};
    const DirectoryPanelInput directory{sizeof(directory),{}, {},entries,2,{}};
    Check(service.PublishDirectoryPanel(directory) && service.SelectProjectFile("Assets/A.scene"),"Static author selection required a World");
    ProjectAuthorSelection a;Check(service.ReadProjectAuthorSelection(a),"read Static author selection");
    auto domain=std::make_shared<World>(tye::WorldHandle{},producer,AuthorScope::Project);
    WindowInput window;window.Id=1;window.Title={"Inspector",9};window.Layout=WindowLayout::Inspector;
    WidgetInput widget;widget.WindowId=1;widget.Id=10;widget.Kind=TextField;widget.Content={"Name",4};widget.Value={"A",1};
    const FrameInput frame{&window,1,&widget,1,{}};
    Check(domain->Submit(&frame)==Ok && service.PublishProjectAuthor(a,domain) && service.ReadProjectAuthor()==domain && service.RegisteredWorlds().empty(),"Static source author created a fake World or failed its copied frame");
    Check(service.RegisterProjectAuthorState(domain),"Static author status registration required a World");
    AuthorState author;author.Unsaved=1;Check(domain->SetAuthorState(&author)==Ok && service.ReadAuthorState().Unsaved,"Hidden source author changes were not retained");
    Check(service.SelectProjectFile("Assets/B.scene") && !service.ReadProjectAuthor() && !service.PublishProjectAuthor(a,domain),"late A source frame replaced selection B");
    ProjectAuthorSelection b;Check(service.ReadProjectAuthorSelection(b) && b.Revision!=a.Revision && std::string_view(b.Path)=="Assets/B.scene","source selection revision was reused");
    Check(service.PublishProjectAuthor(b,domain) && service.ReadProjectAuthor()==domain,"current source frame was rejected");
    Check(!service.SelectAuthorFile(a,"Assets/New.scene") && service.SelectAuthorFile(b,"Assets/New.scene"),"newly-created source navigation ignored current selection identity");
    ProjectAuthorSelection created;Check(service.ReadProjectAuthorSelection(created) && std::string_view(created.Path)=="Assets/New.scene" && !service.ReadProjectAuthor(),"new-file selection reused old source presentation");
    service.ClearProjectSelection();Check(!service.ReadProjectAuthor() && service.RegisteredWorlds().empty(),"clearing content selection invented or retained a World");
    Check(service.ReadAuthorState().Unsaved,"Changing selection hid a modified source from exit negotiation");
    author.Unsaved=0;Check(domain->SetAuthorState(&author)==Ok,"clear source author status");
    SnapshotInfo current;Check(domain->Describe(&current)==Ok && domain->SubmitText(current.Stamp,1,10,{"B",1})==Ok && service.ReadAuthorState().Pending,
        "An accepted, unconsumed author edit was treated as safe to discard");
    ButtonEvent event;while(domain->PopEvent(&event)==Ok){}
    Check(service.ReadAuthorState().Pending,"Exit raced between event dispatch and author completion");
    Check(domain->SetAuthorState(&author)==Ok && !service.ReadAuthorState().Pending,"Completed author dispatch remained pending");
    const tye::WorldHandle inactive{41,1},active{42,1};
    auto first=std::make_shared<World>(inactive,provider),second=std::make_shared<World>(active,provider);
    Check(service.Register(inactive,provider,first) && service.Register(active,provider,second) && service.Select(active),"World author exit fixture registration failed");
    author.Unsaved=1;Check(first->SetAuthorState(&author)==Ok && service.ReadAuthorState().Unsaved,"Inactive World changes were omitted from exit negotiation");
    service.Unregister(inactive,provider);Check(!service.ReadAuthorState().Unsaved,"Retired World changes kept a later project hostage");
}
void TestCopiedPlaybackIntents(){
    using namespace tye;using namespace tye::editor;
    const ModuleGenerationOwner owner{{9,2},7};const WorldHandle author{60,1},running{61,1},other{62,1};
    UiService service(owner);auto edit=std::make_shared<World>(author,owner),play=std::make_shared<World>(running,owner),background=std::make_shared<World>(other,owner);
    Check(service.Register(author,owner,edit) && service.Register(running,owner,play) && service.Register(other,owner,background) && service.Select(author) &&
        service.SetAction(author,SimulationAction::Stop) && service.EnablePlaybackHost(),"prepare original playback intent owner");
    Check(service.SetAction(author,SimulationAction::Play) && service.ReadAuthorState().Pending,"play intent did not retain original pending exit responsibility");
    PlaybackHostRequest first;
    Check(service.TakePlayback(first) && first.AuthorWorld==author && !first.RuntimeWorld.IsValid() && first.Action==PlaybackHostAction::Play &&
        !service.TakePlayback(first),"play request was duplicated or lost its original author World");
    SimulationState state;SimulationTickGate gate;
    Check(service.ReadSimulationState(author,state) && state.Mode==SimulationMode::Stopped && state.AuthoringBlocked && !state.StepPending &&
        service.ReadTickGate(author,gate) && !gate.Advance,"pending play advanced the author simulation or reinterpreted a pending step");
    Check(service.ReadTickGate(running,gate) && !gate.Advance && !service.SetAction(author,SimulationAction::Step),
        "an unadopted execution World or an author World advanced the simulation");
    Check(service.SetAction(author,SimulationAction::Stop),"cancel original queued play intent");
    PlaybackHostRequest cancelled;
    Check(service.ReadPlayback(first,cancelled) && cancelled.Cancelled,"original cancellation did not target its exact play request");
    PlaybackHostOutcome done;done.Expected=first;done.Completed=1;done.RuntimeWorld=running;std::strcpy(done.Name,"Main");
    Check(!service.PublishPlayback(done),"a late play success ignored cancellation and selected a runtime World");
    done.Completed=0;Check(service.PublishPlayback(done) && !service.ReadAuthorState().Pending && service.PlaybackRetirementReady(),"cancelled play request lost its release responsibility");
    Check(service.SetAction(author,SimulationAction::Play) && service.TakePlayback(first),"queue next original play intent");
    done.Expected=first;done.Completed=1;
    Check(service.Select(other) && service.PublishPlayback(done),"adopt prepared play World beside a changed selection");
    Check(service.ReadSimulationState(running,state) && state.AuthoringBlocked && state.Mode==SimulationMode::Running &&
        service.ReadTickGate(running,gate) && gate.Advance && service.ReadTickGate(author,gate) && !gate.Advance,
        "play did not isolate the running gate and author write prohibition");
    WorldHandle selected;SimulationMode mode;
    Check(service.Active(selected,mode)==background && selected==other && !service.PlaybackRetirementReady() && !service.ReadAuthorState().Pending,
        "late play completion overwrote another selection or remained falsely pending");
    Check(service.Select(running) && service.SetAction(running,SimulationAction::Stop) && service.TakePlayback(first) && first.AuthorWorld==author && first.RuntimeWorld==running &&
        first.Action==PlaybackHostAction::Stop,"stop did not target the original independent runtime World");
    Check(service.Active(selected,mode)==edit && selected==author && service.PlaybackPending(author),
        "Stop did not restore the author presentation route before runtime Window membership could retire");
    service.Unregister(running,owner);done.Expected=first;done.Completed=1;
    Check(service.PublishPlayback(done) && service.PlaybackRetirementReady() && !service.ReadAuthorState().Pending && service.Select(author),
        "runtime World retirement left the author view or pending request hostage");
    Check(!service.PublishPlayback(done),"a stale play completion was adopted twice");
    const WorldHandle later{63,1};auto late=std::make_shared<World>(later,owner);
    Check(service.Register(later,owner,late) && service.ReadTickGate(later,gate) && gate.Mode==SimulationMode::Stopped && !gate.Advance,
        "a later author World started simulating after the playback host was enabled");
    Check(service.Select(later) && service.SetAction(later,SimulationAction::Play) && service.TakePlayback(first),"queue disappearing author fixture");
    service.Unregister(later,owner);Check(service.ReadPlayback(first,cancelled) && cancelled.Cancelled,"retiring an author did not cancel its in-flight Play request");
    done.Expected=first;done.Completed=0;Check(service.PublishPlayback(done) && !service.ReadAuthorState().Pending,"retired author stranded its cancelled Play receipt");
    const WorldHandle detached{64,1};auto detachedDomain=std::make_shared<World>(detached,owner);
    Check(service.Register(detached,owner,detachedDomain) && service.Select(author) && service.SetAction(author,SimulationAction::Play) && service.TakePlayback(first),"queue adopted author retirement fixture");
    done.Expected=first;done.Completed=1;done.RuntimeWorld=detached;Check(service.PublishPlayback(done),"adopt original runtime before author retirement");
    service.Unregister(author,owner);Check(service.TakePlayback(first) && first.Action==PlaybackHostAction::Stop && first.RuntimeWorld==detached && first.AuthorWorld==author,
        "retiring an author did not retain cleanup responsibility for its independent runtime World");
    service.Unregister(detached,owner);done.Expected=first;done.Completed=1;
    Check(service.PublishPlayback(done) && service.PlaybackRetirementReady(),"author/runtime retirement stranded playback state");
}
int main() { TestProjectAuthorWithoutWorld(); TestCopiedProjectSelection(); TestHierarchyMenuAction(); Run(); TestRegisteredWorldDirectory(); TestDiscoverStartupWorldDocuments(); TestWorldFileOpen();TestCopiedPlaybackIntents(); }
