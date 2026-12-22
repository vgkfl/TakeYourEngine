#include "ProjectIconTypes.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>

namespace tye::editor {
namespace {

bool EqualsFolded(std::string_view left, std::string_view right) noexcept {
    return left.size() == right.size() &&
        std::equal(left.begin(), left.end(), right.begin(),
            [](unsigned char a, unsigned char b) {
                return std::tolower(a) == std::tolower(b);
            });
}

}  // namespace

ProjectIconKind ProjectIconFor(const DirectoryPanelEntry& entry) noexcept {
    if (entry.Kind == DirectoryPanelEntryKind::Directory)
        return ProjectIconKind::Folder;
    if (entry.Kind != DirectoryPanelEntryKind::File)
        return ProjectIconKind::File;
    const auto dot = entry.Name.find_last_of('.');
    if (dot == std::string::npos) return ProjectIconKind::File;
    const std::string_view extension(entry.Name.data() + dot,
                                     entry.Name.size() - dot);
    if (EqualsFolded(extension, ".world")) return ProjectIconKind::World;
    if (EqualsFolded(extension, ".png") || EqualsFolded(extension, ".jpg") ||
        EqualsFolded(extension, ".jpeg") || EqualsFolded(extension, ".tga") ||
        EqualsFolded(extension, ".bmp") || EqualsFolded(extension, ".webp"))
        return ProjectIconKind::Texture;
    if (EqualsFolded(extension, ".fbx") || EqualsFolded(extension, ".obj") ||
        EqualsFolded(extension, ".gltf") || EqualsFolded(extension, ".glb"))
        return ProjectIconKind::Model;
    if (EqualsFolded(extension, ".mat") || EqualsFolded(extension, ".material"))
        return ProjectIconKind::Material;
    if (EqualsFolded(extension, ".cpp") || EqualsFolded(extension, ".cc") ||
        EqualsFolded(extension, ".cxx")) return ProjectIconKind::CppSource;
    if (EqualsFolded(extension, ".hpp") || EqualsFolded(extension, ".hh") ||
        EqualsFolded(extension, ".hxx") || EqualsFolded(extension, ".chh"))
        return ProjectIconKind::CppHeader;
    if (EqualsFolded(extension, ".c")) return ProjectIconKind::CSource;
    if (EqualsFolded(extension, ".h")) return ProjectIconKind::CHeader;
    if (EqualsFolded(extension, ".md")) return ProjectIconKind::Readme;
    if (EqualsFolded(extension, ".txt")) return ProjectIconKind::Text;
    if (EqualsFolded(extension, ".wav") || EqualsFolded(extension, ".mp3") ||
        EqualsFolded(extension, ".ogg")) return ProjectIconKind::Audio;
    if (EqualsFolded(extension, ".ttf") || EqualsFolded(extension, ".otf"))
        return ProjectIconKind::Font;
    if (EqualsFolded(extension, ".py")) return ProjectIconKind::Script;
    return ProjectIconKind::File;
}

float ProjectIconExtent(float cellWidth, float dpi) noexcept {
    if (!std::isfinite(cellWidth) || !std::isfinite(dpi) || dpi <= 0.f)
        return 0.f;
    return std::max(0.f, std::min(64.f * dpi, cellWidth - 8.f * dpi));
}

}  // namespace tye::editor
