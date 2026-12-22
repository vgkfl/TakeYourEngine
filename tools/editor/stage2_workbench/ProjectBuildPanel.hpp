#ifndef TYE_STAGE2_WORKBENCH_PROJECT_BUILD_PANEL_HPP
#define TYE_STAGE2_WORKBENCH_PROJECT_BUILD_PANEL_HPP

#include <string_view>

#include "ProjectBuildPanelModel.hpp"

namespace tye::workbench {

// Call from the Workbench's ImGui frame on its UI owner thread.
void DrawProjectBuildPanel(ProjectBuildPanelModel& model,
                           std::string_view projectName);

}  // namespace tye::workbench

#endif
