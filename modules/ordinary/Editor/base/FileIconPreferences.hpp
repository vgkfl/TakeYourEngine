#ifndef TYE_EDITOR_FILE_ICON_PREFERENCES_HPP
#define TYE_EDITOR_FILE_ICON_PREFERENCES_HPP

#include "ProjectIconTypes.hpp"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tye::editor {

struct FileIconRule final {
    std::string Suffixes;
    ProjectIconKind Icon = ProjectIconKind::File;
    // Relative to the settings directory; imported images are owned by the Editor.
    std::string Image;
    bool operator==(const FileIconRule&) const = default;
};

std::string_view FileIconName(ProjectIconKind kind) noexcept;
std::string_view FileIconLabel(ProjectIconKind kind) noexcept;
std::vector<FileIconRule> DefaultFileIconRules();
bool NormalizeFileIconRules(std::vector<FileIconRule>& rules, std::string& error);
const FileIconRule* MatchFileIconRule(const std::vector<FileIconRule>& rules,
                                    const DirectoryPanelEntry& entry) noexcept;

class FileIconPreferences final {
public:
    bool Load(const std::filesystem::path& path, std::string& error);
    bool Save(std::vector<FileIconRule> rules, std::string& error);
    bool ImportImage(const std::filesystem::path& source, std::string& image,
                     std::string& error) const;
    const std::vector<FileIconRule>& Rules() const noexcept { return _rules; }
    const std::filesystem::path& Path() const noexcept { return _path; }
    std::filesystem::path ImagePath(const FileIconRule& rule) const {
        return _path.parent_path() / rule.Image;
    }
private:
    std::filesystem::path _path;
    std::vector<FileIconRule> _rules = DefaultFileIconRules();
    std::string _observed;
    bool _observedExists = false;
};

} // namespace tye::editor
#endif
