#pragma once
#include "EntityPanels.hpp"

namespace workspace {
using WorldWindow = tye::editor::defaults::WorldWindow<EntityPanelModel>;

inline std::uint32_t RegisterWorldWindows(tye::editor::EditorWindowRegistry& windows,
                                         EntityPanelModel& entities) {
    return WorldWindow(entities).RegisterInto(windows);
}
} // namespace workspace
