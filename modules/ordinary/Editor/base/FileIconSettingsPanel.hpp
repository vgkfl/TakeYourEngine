#ifndef TYE_EDITOR_FILE_ICON_SETTINGS_PANEL_HPP
#define TYE_EDITOR_FILE_ICON_SETTINGS_PANEL_HPP
#include "FileIconPreferences.hpp"
#include "ProjectIconCache.hpp"
#include <memory>
#include <mutex>

namespace tye::editor {
class FileIconSettingsPanel final {
public:
    void Configure(const char* layoutPath);
    bool Navigation(float scale);
    void Draw(ProjectIconCache& icons, SDL_GPUDevice* device, SDL_Window* window);
    const FileIconPreferences& Preferences() const noexcept { return _preferences; }
private:
    struct Dialog final {
        std::mutex Mutex;
        bool Pending = false;
        bool Completed = false;
        std::size_t Row = 0;
        std::string Path;
        std::string Error;
    };
    FileIconPreferences _preferences;
    std::vector<FileIconRule> _draft;
    std::shared_ptr<Dialog> _dialog = std::make_shared<Dialog>();
    std::string _message;
    char _search[128]{};
    bool _showIcons = false;
    bool _error = false;
    bool _forceSave = false;
};
} // namespace tye::editor
#endif
