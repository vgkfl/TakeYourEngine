#pragma once
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
namespace workspace {
inline constexpr tye::TypeId EditorApplyEditsCommandPort =
    tye::MakeTypeId("tye.project.workspace.editor.apply_edits");
inline constexpr tye::TypeId EditorPublishCommandPort =
    tye::MakeTypeId("tye.project.workspace.editor.publish");
void RegisterWorldEditorCommands(tye::WorldCommandSystemHost&);
}
