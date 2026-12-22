#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <Editor/base/EditorWorld.hpp>
#include <Ui/base/UiWorld.hpp>
#include <WindowSDL3/base/PointerEventJournal.hpp>
#include <stage2_workbench/EditorUiBridge.hpp>
#include <stage2_workbench/ProjectBuildPanelModel.hpp>
#include <stage2_workbench/ProjectEditorScript.hpp>

#include <Bootstrapper/default/service/ProjectBuildRunner.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include "../../fixtures/ExplicitResourceTestBudget.hpp"

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void Write(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << content;
    Require(static_cast<bool>(output), "Could not write Workbench project fixture.");
}

tye::Result<tye::workbench::ProjectBuildView> ToView(
    tye::Result<tye::service::ProjectBuildSnapshot> source) {
    if (!source)
        return tye::Result<tye::workbench::ProjectBuildView>::Failure(source.GetError());
    auto snapshot = std::move(source).Value();
    return tye::Result<tye::workbench::ProjectBuildView>::Success({
        snapshot.Phase,
        snapshot.ActiveArtifactGeneration,
        snapshot.ActiveArtifact.string(),
        std::move(snapshot.DiagnosticCode),
        std::move(snapshot.DiagnosticMessage),
        snapshot.ExitCode,
    });
}

void Run(const std::filesystem::path& projectManagerLibrary) {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-stage2-workbench-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "Assets");
    Write(root / ".tye/project.json", R"({"schemaVersion":1,"id":"stage2.workbench",
        "name":"Workbench Build","defaultLaunchProfile":"launch_profiles/default.json"})");
    Write(root / "launch_profiles/default.json", R"({
        "schemaVersion":3,"id":"default",
        "resources":{"assetRoot":"Assets","updates":{"watch":false,
        "pollMilliseconds":1,"maxPendingMiB":8,"maxPendingMiBPerSource":4,
        "maxConcurrentPrepares":1,"dirtyPolicy":"reject"},
        "dataCatalogs":[],"importers":[],"representations":[]},
        "modules":[],"staticInstall":[],"worlds":[]})");
    Write(root / "build.json", R"({"schemaVersion":1,"target":"shared_library",
        "sources":["src/gameplay.cpp"],"includeRoots":[],
        "output":"gameplay.dylib"})");
    Write(root / "src/gameplay.cpp",
        "extern \"C\" int Stage2Gameplay() { return 7; }\n");

    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    tye::ModuleManager modules(events, tye::test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    const auto manifest = std::filesystem::path(
        projectManagerLibrary.string() + ".manifest.json");
    tye::service::ProjectSession project;
    auto opened = project.Open(
        {manifest, root, {}, {}, std::chrono::milliseconds(250)}, modules);
    if (!opened) throw std::runtime_error("ProjectManager DSO did not open: " +
        std::string(opened.GetError().Code()) + ": " + std::string(opened.GetError().Message()));
    tye::bootstrap::ProcessService processes;
    tye::service::ProjectBuildRunner runner(project, processes,
        {"/usr/bin/clang++", {}});
    tye::workbench::ProjectBuildPanelModel panel({
        [&](std::string_view description) { return runner.Start(description); },
        [&](tye::project::abi::ProjectBuildHandle handle) {
            return ToView(runner.Poll(handle));
        },
        [&](tye::project::abi::ProjectBuildHandle handle) {
            return ToView(runner.Cancel(handle));
        },
        [&](tye::project::abi::ProjectBuildHandle handle) {
            return project.ReleaseBuild(handle);
        },
    });

    tye::editor::World editor({7, 3}, {{5, 2}, 11});
    tye::ui::World ui({7, 3}, {{6, 1}, 9});
    tye::window::PointerEventJournal pointer;
    pointer.ResetRoute();
    const tye::editor::EditorAuthorControlApi author{
        [](void* instance, const tye::editor::FrameInput* frame) noexcept {
            return static_cast<tye::editor::World*>(instance)->Submit(frame);
        },
        [](void* instance, tye::editor::ButtonEvent* event) noexcept {
            return static_cast<tye::editor::World*>(instance)->PopEvent(event);
        },
    };
    const tye::editor::EditorSnapshotControlApi snapshot{
        [](void* instance, tye::editor::SnapshotInfo* info) noexcept {
            return static_cast<tye::editor::World*>(instance)->Describe(info);
        },
        [](void* instance, tye::editor::WindowSnapshot* windows,
           std::uint32_t windowCapacity, tye::editor::WidgetSnapshot* widgets,
           std::uint32_t widgetCapacity, tye::editor::SnapshotInfo* info) noexcept {
            return static_cast<tye::editor::World*>(instance)->Read(
                windows, windowCapacity, widgets, widgetCapacity, info);
        },
    };
    const tye::editor::EditorInputControlApi input{
        [](void* instance, tye::editor::FrameStamp stamp,
           std::uint64_t window, std::uint64_t widget) noexcept {
            return static_cast<tye::editor::World*>(instance)->SubmitButton(
                stamp, window, widget);
        },
    };
    const tye::ui::UiControlApi uiApi{
        [](void* instance, tye::ui::NodeHandle parent,
           const tye::ui::NodeDesc* desc, tye::ui::NodeHandle* output) noexcept {
            return static_cast<tye::ui::World*>(instance)->Create(parent, desc, output);
        },
        [](void* instance, tye::ui::NodeHandle node,
           const tye::ui::NodeDesc* desc) noexcept {
            return static_cast<tye::ui::World*>(instance)->Update(node, desc);
        },
        [](void* instance, tye::ui::NodeHandle node) noexcept {
            return static_cast<tye::ui::World*>(instance)->Destroy(node);
        },
        [](void* instance, float x, float y, tye::ui::NodeHandle* output) noexcept {
            return static_cast<tye::ui::World*>(instance)->Hit(x, y, output);
        },
        [](void* instance, tye::ui::NodeHandle node) noexcept {
            return static_cast<tye::ui::World*>(instance)->Focus(node);
        },
        [](void* instance, float x, float y, tye::ui::PointerResult* output) noexcept {
            return static_cast<tye::ui::World*>(instance)->PointerDown(x, y, output);
        },
        [](void* instance, tye::ui::SnapshotInfo* info) noexcept {
            return static_cast<tye::ui::World*>(instance)->Describe(info);
        },
        [](void* instance, tye::ui::NodeSnapshot* nodes, std::uint32_t capacity,
           tye::ui::SnapshotInfo* info) noexcept {
            return static_cast<tye::ui::World*>(instance)->Read(nodes, capacity, info);
        },
    };
    const tye::window::WindowPointerApi pointerApi{
        [](void* instance, std::uint64_t after, tye::window::PointerEvent* events,
           std::uint32_t capacity, tye::window::PointerBatchInfo* info) noexcept {
            return static_cast<tye::window::PointerEventJournal*>(instance)->Read(
                after, events, capacity, info, 640, 720);
        },
    };
    tye::workbench::ProjectEditorScript script(author, &editor, panel,
        {{[&](std::string_view directory) {
            auto listed = project.ListDirectory(directory);
            if (!listed)
                return tye::Result<std::vector<tye::workbench::ProjectFileEntry>>::Failure(listed.GetError());
            std::vector<tye::workbench::ProjectFileEntry> entries;
            for (const auto& item : listed.Value())
                entries.push_back({item.Path, item.Name,
                    item.Kind == tye::project::abi::ProjectEntryKind::Directory});
            return tye::Result<std::vector<tye::workbench::ProjectFileEntry>>::Success(
                std::move(entries));
        }}});
    tye::workbench::EditorUiBridge bridge(snapshot, &editor, input, &editor,
        uiApi, &ui, pointerApi, &pointer);
    Require(script.Update("Workbench Build") &&
        bridge.Step().Status == tye::workbench::EditorUiStepStatus::Ok,
        "ProjectManager directory did not reach Editor and Ui.");
    tye::editor::WindowSnapshot window{};
    tye::editor::WidgetSnapshot widgets[17]{};
    tye::editor::SnapshotInfo frameInfo{};
    Require(editor.Read(&window, 1, widgets, 17, &frameInfo) == tye::editor::Ok &&
        frameInfo.WidgetCount >= 9 &&
        std::any_of(widgets, widgets+frameInfo.WidgetCount, [](const auto& widget) {
            return widget.Id >= tye::workbench::ProjectEditorScript::FirstDirectoryButtonId &&
                std::string_view(widget.Content, widget.ContentSize) == "Assets/";
        }),
        "Project directory was not visible in the Editor frame.");
    std::vector<std::string> rendered;
    tye::render::RenderControlApi renderApi{};
    renderApi.PublishOverlay = [](void* context, std::uint64_t,
        const tye::render::OverlayView* overlay) noexcept {
        auto& labels = *static_cast<std::vector<std::string>*>(context);
        labels.clear();
        for (std::uint32_t i = 0; i < overlay->Count; ++i)
            if (overlay->Items[i].Kind == tye::render::OverlayKind::Text)
                labels.emplace_back(overlay->Items[i].Text,
                    overlay->Items[i].TextBytes);
        return tye::render::Status::Ok;
    };
    Require(bridge.PublishOverlay(renderApi, &rendered, 2) &&
        std::find(rendered.begin(), rendered.end(), "Assets/") != rendered.end(),
        "Editor and Ui did not publish the project directory to Render.");

    pointer.Push(tye::window::PointerEventKind::Down, 1, 50, 155);
    Require(bridge.Step().ButtonsDispatched == 1 &&
        script.Update("Workbench Build"),
        "Ui build click did not reach the workspace script.");

    Require(panel.HasPendingBuild(),
        "Workspace script did not start the Host ProjectBuildRunner.");
    auto second = panel.Build();
    Require(!second && second.GetError().Code() == "workbench.build_active",
        "Second click started a concurrent project build.");
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::seconds(10);
    while (panel.HasPendingBuild() &&
           std::chrono::steady_clock::now() < deadline) {
        Require(script.Update("Workbench Build"),
            "Workspace script could not poll the Host build.");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    Require(!panel.HasPendingBuild() && panel.CanBuild() &&
        panel.Snapshot().has_value() &&
        panel.Snapshot()->Phase ==
            tye::project::abi::ProjectBuildPhase::Succeeded &&
        panel.Snapshot()->ActiveArtifactGeneration == 1 &&
        std::filesystem::is_regular_file(panel.Snapshot()->ActiveArtifact),
        "Workbench did not display ProjectManager's published artifact.");
    Require(bridge.Step().Status == tye::workbench::EditorUiStepStatus::Ok &&
        bridge.PublishOverlay(renderApi, &rendered, 2) &&
        std::find(rendered.begin(), rendered.end(), "Succeeded") != rendered.end(),
        "Completed build status did not reach Render.");
    Require(static_cast<bool>(runner.Close()) &&
        static_cast<bool>(project.Close()),
        "Workbench fixture could not retire its Host-owned build path.");
    std::filesystem::remove_all(root);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        Run(argv[1]);
        std::cout << "Workbench real Host build actions passed.\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
