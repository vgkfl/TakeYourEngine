#include "FileIconPreferences.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <set>

namespace tye::editor {
namespace {
constexpr std::array<std::string_view, ProjectIconCount> Names{
    "folder", "file", "texture", "model", "text", "readme", "audio", "font",
    "script", "material", "cpp-source", "cpp-header", "c-source", "c-header", "world"};
bool EndsFolded(std::string_view name, std::string_view suffix) noexcept {
    return name.size() >= suffix.size() &&
        std::equal(suffix.rbegin(), suffix.rend(), name.rbegin(),
            [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
}
}

std::string_view FileIconName(ProjectIconKind kind) noexcept {
    const auto index = static_cast<std::size_t>(kind);
    return index < Names.size() ? Names[index] : std::string_view{};
}
std::string_view FileIconLabel(ProjectIconKind kind) noexcept {
    constexpr std::array<std::string_view, ProjectIconCount> labels{
        "文件夹", "通用文件", "贴图", "模型", "文本", "说明文件", "音频", "字体",
        "Python", "材质", "C++ 源文件", "C++ 头文件", "C 源文件", "头文件（.h）", "World"};
    const auto index = static_cast<std::size_t>(kind);
    return index < labels.size() ? labels[index] : std::string_view{};
}

std::vector<FileIconRule> DefaultFileIconRules() {
    return {{"@folder", ProjectIconKind::Folder, {}}, {"@file", ProjectIconKind::File, {}},
        {".png .jpg .jpeg .tga .bmp .webp", ProjectIconKind::Texture, {}},
        {".fbx .obj .gltf .glb", ProjectIconKind::Model, {}},
        {".txt", ProjectIconKind::Text, {}}, {".md", ProjectIconKind::Readme, {}},
        {".wav .mp3 .ogg", ProjectIconKind::Audio, {}},
        {".ttf .otf", ProjectIconKind::Font, {}}, {".py", ProjectIconKind::Script, {}},
        {".mat .material", ProjectIconKind::Material, {}},
        {".cpp .cc .cxx", ProjectIconKind::CppSource, {}},
        {".hpp .hh .hxx .chh", ProjectIconKind::CppHeader, {}},
        {".c", ProjectIconKind::CSource, {}}, {".h", ProjectIconKind::CHeader, {}},
        {".world", ProjectIconKind::World, {}}};
}

bool NormalizeFileIconRules(std::vector<FileIconRule>& rules, std::string& error) {
    if (rules.size() < 2 || rules.size() > 64) { error = "Use between 2 and 64 icon rules."; return false; }
    auto normalized = rules;
    std::set<std::string> suffixes;
    bool folder = false, fallback = false;
    for (auto& rule : normalized) {
        if (FileIconName(rule.Icon).empty()) { error = "Unknown built-in icon."; return false; }
        if (rule.Suffixes == "@folder" || rule.Suffixes == "@file") {
            auto& seen = rule.Suffixes == "@folder" ? folder : fallback;
            if (seen) { error = "Folder and fallback rules must be unique."; return false; }
            seen = true;
        } else {
            if (rule.Suffixes.size() > 256) { error = "Suffix group is too long."; return false; }
            std::string result, token;
            const auto append = [&]() {
                if (token.empty()) return true;
                if (token.starts_with("*.")) token.erase(0, 1);
                if (token.front() != '.') token.insert(token.begin(), '.');
                std::transform(token.begin(), token.end(), token.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (token.size() < 2 || token.size() > 32 ||
                    !std::isalnum(static_cast<unsigned char>(token[1])) ||
                    !std::all_of(token.begin()+1, token.end(), [](unsigned char c) {
                        return c < 128 && (std::isalnum(c) || c == '.' || c == '_' || c == '-');
                    })) { error = "Invalid suffix: " + token; return false; }
                if (!suffixes.insert(token).second) { error = "Duplicate suffix: " + token; return false; }
                if (!result.empty()) result += ' ';
                result += token; token.clear(); return true;
            };
            for (unsigned char c : rule.Suffixes) {
                if (std::isspace(c) || c == ',' || c == ';') { if (!append()) return false; }
                else token += static_cast<char>(c);
            }
            if (!append()) return false;
            if (result.empty()) { error = "Enter a suffix for every added rule."; return false; }
            rule.Suffixes = std::move(result);
        }
        if (!rule.Image.empty()) {
            const std::filesystem::path image(rule.Image);
            if (rule.Image.size() > 512 || image.is_absolute() ||
                !rule.Image.starts_with("icons/") || image.extension() != ".png" ||
                std::any_of(image.begin(), image.end(), [](const auto& part) { return part == ".."; }) ||
                std::any_of(rule.Image.begin(), rule.Image.end(), [](unsigned char c) { return c < 32; })) {
                error = "Custom icons must be PNGs inside the settings icons folder."; return false;
            }
        }
    }
    if (!folder || !fallback) { error = "Keep the folder and fallback rules."; return false; }
    rules = std::move(normalized); error.clear(); return true;
}

const FileIconRule* MatchFileIconRule(const std::vector<FileIconRule>& rules,
                                    const DirectoryPanelEntry& entry) noexcept {
    const FileIconRule* fallback = nullptr;
    const FileIconRule* matched = nullptr;
    std::size_t longest = 0;
    for (const auto& rule : rules) {
        if (rule.Suffixes == "@folder") {
            if (entry.Kind == DirectoryPanelEntryKind::Directory) return &rule;
        } else if (rule.Suffixes == "@file") fallback = &rule;
        else if (entry.Kind == DirectoryPanelEntryKind::File) {
            std::string_view remaining(rule.Suffixes);
            while (!remaining.empty()) {
                const auto end = remaining.find(' ');
                const auto suffix = remaining.substr(0, end);
                if (suffix.size() > longest && EndsFolded(entry.Name, suffix)) {
                    matched = &rule; longest = suffix.size();
                }
                if (end == std::string_view::npos) break;
                remaining.remove_prefix(end + 1);
            }
        }
    }
    return matched ? matched : fallback;
}
} // namespace tye::editor
