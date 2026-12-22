#ifndef TYE_STAGE2_WORKBENCH_PROJECT_EDITOR_SCRIPT_HPP
#define TYE_STAGE2_WORKBENCH_PROJECT_EDITOR_SCRIPT_HPP

#include "ProjectBuildPanelModel.hpp"

#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace tye::workbench {

struct ProjectFileEntry final {
    std::string Path;
    std::string Name;
    bool Directory = false;
};

struct ProjectDirectoryActions final {
    std::function<Result<std::vector<ProjectFileEntry>>(std::string_view)> List;
};

// Workspace logic: the Editor module knows nothing about project builds.
class ProjectEditorScript final {
public:
    static constexpr std::uint64_t WindowId = 1;
    static constexpr std::uint64_t BuildButtonId = 3;
    static constexpr std::uint64_t CancelButtonId = 4;
    static constexpr std::uint64_t ParentButtonId = 6;
    static constexpr std::uint64_t RefreshButtonId = 7;
    static constexpr std::uint64_t PreviousPageButtonId = 10;
    static constexpr std::uint64_t NextPageButtonId = 11;
    static constexpr std::uint64_t FirstDirectoryButtonId = 100;

    ProjectEditorScript(const editor::EditorAuthorControlApi& editorApi,
                        void* editorInstance,
                        ProjectBuildPanelModel& model,
                        ProjectDirectoryActions directory = {}) noexcept
        : _editor(editorApi), _instance(editorInstance), _model(model),
          _directoryActions(std::move(directory)) {}

    // One call per workspace update. False indicates an Editor interface error;
    // Host build errors remain visible through ProjectBuildPanelModel.
    bool Update(std::string_view projectName);

private:
    bool ReadDirectory(std::string_view path);
    const editor::EditorAuthorControlApi& _editor;
    void* _instance = nullptr;
    ProjectBuildPanelModel& _model;
    ProjectDirectoryActions _directoryActions;
    std::string _currentDirectory;
    std::vector<ProjectFileEntry> _entries;
    std::string _directoryError;
    std::size_t _page = 0;
    bool _directoryLoaded = false;
};

}  // namespace tye::workbench

#endif
