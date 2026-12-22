#include <Editor/base/EditorWorld.hpp>
#include <stage2_workbench/ProjectEditorScript.hpp>

#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace editor = tye::editor;
namespace workbench = tye::workbench;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

const editor::EditorAuthorControlApi AuthorApi{
    [](void* instance, const editor::FrameInput* frame) noexcept {
        return static_cast<editor::World*>(instance)->Submit(frame);
    },
    [](void* instance, editor::ButtonEvent* event) noexcept {
        return static_cast<editor::World*>(instance)->PopEvent(event);
    },
};

struct HostProbe final {
    int Starts = 0;
    int Polls = 0;
    int Cancels = 0;
    int Releases = 0;

    workbench::ProjectBuildActions Actions() {
        return {
            [this](std::string_view) {
                ++Starts;
                return tye::Result<tye::project::abi::ProjectBuildHandle>::Success(
                    {42});
            },
            [this](tye::project::abi::ProjectBuildHandle handle) {
                Check(handle.Value == 42, "wrong build handle polled");
                ++Polls;
                workbench::ProjectBuildView snapshot{};
                snapshot.Phase = tye::project::abi::ProjectBuildPhase::Running;
                return tye::Result<workbench::ProjectBuildView>::Success(
                    std::move(snapshot));
            },
            [this](tye::project::abi::ProjectBuildHandle handle) {
                Check(handle.Value == 42, "wrong build handle cancelled");
                ++Cancels;
                workbench::ProjectBuildView snapshot{};
                snapshot.Phase = tye::project::abi::ProjectBuildPhase::Cancelled;
                return tye::Result<workbench::ProjectBuildView>::Success(
                    std::move(snapshot));
            },
            [this](tye::project::abi::ProjectBuildHandle handle) {
                Check(handle.Value == 42, "wrong build handle released");
                ++Releases;
                return tye::Result<void>::Success();
            },
        };
    }
};

void Run() {
    editor::World world({7, 3}, {{5, 2}, 11});
    HostProbe host;
    workbench::ProjectBuildPanelModel model(host.Actions());
    workbench::ProjectEditorScript script(AuthorApi, &world, model);
    Check(script.Update("Demo") && host.Starts == 0,
          "initial workspace panel was not published");
    editor::WindowSnapshot window{};
    editor::WidgetSnapshot widgets[5]{};
    editor::SnapshotInfo info{};
    Check(world.Read(&window, 1, widgets, 5, &info) == editor::Ok &&
              info.WidgetCount == 5 &&
              std::strcmp(widgets[0].Content, "Demo") == 0 &&
              std::strcmp(widgets[1].Content, "Ready") == 0 &&
              widgets[2].Enabled && !widgets[3].Enabled,
          "ready panel did not publish build availability");

    Check(world.SubmitButton(info.Stamp, 1,
                             workbench::ProjectEditorScript::CancelButtonId) ==
              editor::Invalid &&
              world.SubmitButton(info.Stamp, 1,
                                workbench::ProjectEditorScript::BuildButtonId) ==
                  editor::Ok &&
              script.Update("Demo") && host.Starts == 1 && host.Polls == 1,
          "Build event did not reach the Host model exactly once");
    Check(world.Read(&window, 1, widgets, 5, &info) == editor::Ok &&
              std::strcmp(widgets[1].Content, "Building") == 0 &&
              !widgets[2].Enabled && widgets[3].Enabled &&
              world.SubmitButton(info.Stamp, 1,
                                 workbench::ProjectEditorScript::BuildButtonId) ==
                  editor::Invalid,
          "running panel left Build enabled");

    Check(world.SubmitButton(info.Stamp, 1,
                             workbench::ProjectEditorScript::CancelButtonId) ==
              editor::Ok &&
              script.Update("Demo") && host.Starts == 1 && host.Cancels == 1 &&
              host.Releases == 1 &&
              world.Read(&window, 1, widgets, 5, &info) == editor::Ok &&
              std::strcmp(widgets[1].Content, "Cancelled") == 0 &&
              widgets[2].Enabled && !widgets[3].Enabled,
          "Cancel event did not release the Host build and restore Build");
}

void RunDirectory() {
    editor::World world({7, 3}, {{5, 2}, 12});
    HostProbe host;
    workbench::ProjectBuildPanelModel model(host.Actions());
    std::vector<std::string> requests;
    workbench::ProjectEditorScript script(AuthorApi, &world, model,
        {{[&](std::string_view path) {
            requests.emplace_back(path);
            if (path == "Assets") {
                return tye::Result<std::vector<workbench::ProjectFileEntry>>::Success(
                    {{"Assets/character.fbx", "character.fbx", false}});
            }
            if (path.empty()) {
                return tye::Result<std::vector<workbench::ProjectFileEntry>>::Success(
                    {{"Assets", "Assets", true},
                     {".tye/project.json", ".tye/project.json", false}});
            }
            return tye::Result<std::vector<workbench::ProjectFileEntry>>::Failure(
                "project.directory_missing", "Directory unavailable");
        }}});
    editor::WindowSnapshot window{};
    editor::WidgetSnapshot widgets[17]{};
    editor::SnapshotInfo info{};
    Check(script.Update("Demo") && requests == std::vector<std::string>{""} &&
              world.Read(&window, 1, widgets, 17, &info) == editor::Ok &&
              info.WidgetCount == 10 &&
              widgets[8].Kind == editor::Button &&
              std::strcmp(widgets[8].Content, "Assets/") == 0 &&
              widgets[9].Kind == editor::Text,
          "workspace did not display the ProjectManager directory result");
    Check(world.SubmitButton(info.Stamp, 1,
              workbench::ProjectEditorScript::FirstDirectoryButtonId + 1) ==
              editor::Invalid &&
          world.SubmitButton(info.Stamp, 1,
              workbench::ProjectEditorScript::FirstDirectoryButtonId) ==
              editor::Ok && script.Update("Demo") &&
          requests == std::vector<std::string>{"", "Assets"} &&
          world.Read(&window, 1, widgets, 17, &info) == editor::Ok &&
          std::strcmp(widgets[5].Content, "Assets") == 0 &&
          std::strcmp(widgets[8].Content, "character.fbx") == 0,
          "directory button did not navigate while file remained read-only");
    Check(world.SubmitButton(info.Stamp, 1,
              workbench::ProjectEditorScript::RefreshButtonId) == editor::Ok &&
          script.Update("Demo") && requests.back() == "Assets",
          "Refresh did not re-read the current directory");
    Check(world.Read(&window, 1, widgets, 17, &info) == editor::Ok &&
          world.SubmitButton(info.Stamp, 1,
              workbench::ProjectEditorScript::ParentButtonId) == editor::Ok &&
          script.Update("Demo") && requests.back().empty(),
          "Up did not return to the project root");
}

void RunPages() {
    editor::World world({7, 3}, {{5, 2}, 13});
    HostProbe host;
    workbench::ProjectBuildPanelModel model(host.Actions());
    std::vector<std::string> requests;
    workbench::ProjectEditorScript script(AuthorApi, &world, model,
        {{[&](std::string_view path) {
            requests.emplace_back(path);
            if (!path.empty())
                return tye::Result<std::vector<workbench::ProjectFileEntry>>::Success({});
            std::vector<workbench::ProjectFileEntry> entries;
            for (int i = 0; i < 8; ++i)
                entries.push_back({"file" + std::to_string(i),
                    "file" + std::to_string(i), false});
            entries.push_back({"Assets", "Assets", true});
            return tye::Result<std::vector<workbench::ProjectFileEntry>>::Success(
                std::move(entries));
        }}});
    editor::WindowSnapshot window{};
    editor::WidgetSnapshot widgets[20]{};
    editor::SnapshotInfo info{};
    Check(script.Update("Demo") &&
        world.Read(&window, 1, widgets, 20, &info) == editor::Ok &&
        info.WidgetCount == 19 &&
        std::strcmp(widgets[16].Content, "1 / 2") == 0 &&
        !widgets[17].Enabled && widgets[18].Enabled,
        "first directory page did not expose navigation");
    Check(world.SubmitButton(info.Stamp, 1,
              workbench::ProjectEditorScript::NextPageButtonId) == editor::Ok &&
        script.Update("Demo") &&
        world.Read(&window, 1, widgets, 20, &info) == editor::Ok &&
        info.WidgetCount == 12 &&
        std::strcmp(widgets[8].Content, "Assets/") == 0 &&
        std::strcmp(widgets[9].Content, "2 / 2") == 0 &&
        widgets[10].Enabled && !widgets[11].Enabled,
        "second directory page did not retain its entry identity");
    Check(world.SubmitButton(info.Stamp, 1,
              workbench::ProjectEditorScript::FirstDirectoryButtonId) == editor::Ok &&
        script.Update("Demo") && requests.back() == "Assets",
        "paged directory entry did not navigate to its real path");
}

}  // namespace

int main() { Run(); RunDirectory(); RunPages(); }
