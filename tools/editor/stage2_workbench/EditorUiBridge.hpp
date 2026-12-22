#ifndef TYE_STAGE2_WORKBENCH_EDITOR_UI_BRIDGE_HPP
#define TYE_STAGE2_WORKBENCH_EDITOR_UI_BRIDGE_HPP

#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Ui/include/Interface/tye/ui/UiControlApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowPointerApi.hpp>

#include <array>
#include <cstdint>

namespace tye::workbench {

enum class EditorUiStepStatus : std::uint32_t {
    Ok,
    Inactive,
    InputOverrun,
    InvalidBinding,
    EditorFailed,
    UiFailed,
};

struct EditorUiStepResult final {
    EditorUiStepStatus Status = EditorUiStepStatus::Ok;
    std::uint32_t ButtonsDispatched = 0;
};

// Workspace-owned routing; Editor owns content, Ui owns geometry/focus, and
// WindowSDL3 owns the pointer journal. A bridge is bound to one World.
class EditorUiBridge final {
public:
    EditorUiBridge(const editor::EditorSnapshotControlApi& snapshot,
                   void* snapshotInstance,
                   const editor::EditorInputControlApi& input,
                   void* inputInstance,
                   const ui::UiControlApi& uiApi, void* uiInstance,
                   const window::WindowPointerApi& pointer,
                   void* pointerInstance,
                   bool workbenchChrome = false) noexcept;

    EditorUiStepResult Step() noexcept;
    bool PublishOverlay(const render::RenderControlApi&, void*,
                        std::uint64_t viewIdentity) noexcept;

private:
    struct WidgetNode final {
        std::uint64_t WindowId = 0;
        std::uint64_t WidgetId = 0;
        editor::WidgetKind Kind = editor::Text;
        bool Enabled = true;
        ui::NodeHandle Node{};
    };

    bool SameLayout(const editor::SnapshotInfo&, std::int32_t,
                    std::int32_t) const noexcept;
    bool Rebuild(const editor::SnapshotInfo&, std::int32_t,
                 std::int32_t) noexcept;

    const editor::EditorSnapshotControlApi& _snapshot;
    void* _snapshotInstance;
    const editor::EditorInputControlApi& _input;
    void* _inputInstance;
    const ui::UiControlApi& _ui;
    void* _uiInstance;
    const window::WindowPointerApi& _pointer;
    void* _pointerInstance;
    bool _workbenchChrome = false;
    std::array<editor::WindowSnapshot, editor::MaxWindows> _windows{};
    std::array<editor::WidgetSnapshot, editor::MaxWidgets> _widgets{};
    std::array<editor::WindowSnapshot, editor::MaxWindows> _layoutWindows{};
    std::array<ui::NodeHandle, editor::MaxWindows> _windowNodes{};
    std::array<WidgetNode, editor::MaxWidgets> _nodes{};
    editor::SnapshotInfo _layoutInfo{};
    ui::NodeHandle _root{};
    std::uint64_t _cursor = 0;
    std::int32_t _width = -1;
    std::int32_t _height = -1;
};

}  // namespace tye::workbench

#endif
