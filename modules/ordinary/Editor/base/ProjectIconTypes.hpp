#ifndef TYE_EDITOR_PROJECT_ICON_TYPES_HPP
#define TYE_EDITOR_PROJECT_ICON_TYPES_HPP

#include "EditorUiService.hpp"

#include <cstddef>
#include <cstdint>

namespace tye::editor {

enum class ProjectIconKind : std::uint8_t {
    Folder,
    File,
    Texture,
    Model,
    Text,
    Readme,
    Audio,
    Font,
    Script,
    Material,
    CppSource,
    CppHeader,
    CSource,
    CHeader,
    World,
    Count
};

inline constexpr std::size_t ProjectIconCount =
    static_cast<std::size_t>(ProjectIconKind::Count);

ProjectIconKind ProjectIconFor(const DirectoryPanelEntry& entry) noexcept;
float ProjectIconExtent(float cellWidth, float dpi) noexcept;

}  // namespace tye::editor

#endif
