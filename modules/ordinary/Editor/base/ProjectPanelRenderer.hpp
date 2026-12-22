#ifndef TYE_EDITOR_PROJECT_PANEL_RENDERER_HPP
#define TYE_EDITOR_PROJECT_PANEL_RENDERER_HPP

#include "EditorUiService.hpp"
#include "ProjectIconTypes.hpp"
#include "ProjectIconCache.hpp"
#include "FileIconPreferences.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <array>
#include <list>
#include <set>
#include <string>
#include <vector>

namespace tye::editor {

struct ProjectPanelHitTargets final {
    ImVec2 Assets{};
    ImVec2 Symlink{};
    ImVec2 Child{};
    ImVec2 Ancestor{};
    ImVec2 File{};
    bool HasAssets = false;
    bool HasSymlink = false;
    bool HasChild = false;
    bool HasAncestor = false;
    bool HasFile = false;
    unsigned SelectedDirectory = 0;
};

// Draws inside an already-open Project ImGui window. Navigation remains owned
// by the ProjectManager directory request path, not by this view.
class ProjectPanelRenderer final {
public:
    ProjectPanelHitTargets Draw(const std::shared_ptr<const DirectoryPanelSnapshot>& listing,
                                UiService& service,
                                ProjectIconCache& icons,
                                const FileIconPreferences& preferences,
                                SDL_GPUDevice* device,
                                float dpi);

private:
    enum class FolderDisclosure { Unknown, Leaf, Branch, Unavailable };
    struct FolderChild final {
        std::string Path;
        std::string Name;
        FolderDisclosure Disclosure = FolderDisclosure::Unknown;
    };
    struct FolderBranch final {
        std::string Directory;
        std::vector<FolderChild> Children;
        std::string Error;
    };
    void RememberBranch(const DirectoryPanelSnapshot& listing, bool keepContents);
    void DrawFolderTree(UiService& service, std::string_view directory, float dpi,
                        ProjectPanelHitTargets& targets);

    std::string _passType,_passFolder;
    char _passName[96]{};
    bool _listView = false;
    char _search[256]{};
    std::string _currentDirectory;
    std::string _selectedDirectoryEntry;
    std::vector<const DirectoryPanelEntry*> _visible;
    std::string _projectHeading;
    std::shared_ptr<const DirectoryPanelSnapshot> _lastListing;
    std::shared_ptr<const DirectoryPanelSnapshot> _lastBranch;
    std::list<FolderBranch> _folderBranches;
    std::set<std::string, std::less<>> _expandedFolders{std::string{}};
};

}  // namespace tye::editor

#endif
