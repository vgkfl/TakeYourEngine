#pragma once

#include <Editor/include/Support/tye/editor/EditorScript.hpp>

namespace workspace {

// Bind project editor scripts here with tye::editor::BindEditorScript.
// Their runtime counterparts use the ECS script catalog.
inline void RegisterEditorScripts(tye::EditorHost&) {}

} // namespace workspace
