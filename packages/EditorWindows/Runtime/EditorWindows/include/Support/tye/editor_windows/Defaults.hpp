#pragma once

#include <Editor/include/Support/tye/editor/EditorWindow.hpp>
#include <array>

namespace tye::editor::defaults {

// One presentation policy for the native host and the project-side templates.
// Keep the persisted dock keys independent of translated captions.
struct WorldLayout {
    static constexpr const char* Subtitle = "World 工作台";
    static constexpr const char* DocumentKey = "###tye_world_workspace_";
    static constexpr float SideWidth = 385.f;
    static constexpr float MaxSideFraction = .38f;
    static constexpr float GameFraction = .44f;
    static constexpr float HierarchyFraction = .40f;
    static constexpr EditorWindowMetadata Hierarchy{
        .Id=1, .Title="Hierarchy", .MenuPath="Window/Hierarchy",
        .Closable=true, .Dock=WindowDockHint::Right, .Layout=WindowLayout::Hierarchy};
    static constexpr EditorWindowMetadata Inspector{
        .Id=2, .Title="Inspector", .MenuPath="Window/Inspector",
        .Closable=true, .Dock=WindowDockHint::Right, .Layout=WindowLayout::Inspector};
    static constexpr const char* Caption(const WindowSnapshot& pane) noexcept {
        if (pane.Layout == WindowLayout::Hierarchy) return "大纲";
        if (pane.Layout == WindowLayout::Inspector && std::string_view(pane.Title) == Inspector.Title)
            return "细节";
        return pane.Title;
    }
};

class SceneWindow : public EditorSmallWindow {
public:
    static constexpr const char* Caption = "Scene";
    static constexpr EditorWindowMetadata TyeEditorWindow{
        .Id=3, .Title="World", .MenuPath="Window/World", .Closable=true,
        .Dock=WindowDockHint::Center, .Content=WindowContentKind::Viewport,
        .ViewIdentity=static_cast<std::uint64_t>(EditorViewport::World)};
};

class GameWindow : public EditorSmallWindow {
public:
    static constexpr const char* Caption = "Game";
    static constexpr EditorWindowMetadata TyeEditorWindow{
        .Id=4, .Title="Game", .MenuPath="Window/Game", .Closable=true,
        .Dock=WindowDockHint::Center, .Content=WindowContentKind::Viewport,
        .ViewIdentity=static_cast<std::uint64_t>(EditorViewport::Game)};
};

class ProjectWindow : public EditorBottomBarWindow {
public:
    static constexpr Definition Spec{0x7fff0010, "Project", "Project###tye_project", "项目内容"};
    ProjectWindow() : EditorBottomBarWindow(Spec) {}
};

class ConsoleWindow : public EditorBottomBarWindow {
public:
    static constexpr Definition Spec{0x7fff0011, "Console", "Console###tye_console", "控制台"};
    ConsoleWindow() : EditorBottomBarWindow(Spec) {}
};

struct BottomBar {
    static constexpr float Height = 292.f;
    static constexpr float RestoreFraction = .24f;
    static constexpr std::array Entries{ProjectWindow::Spec, ConsoleWindow::Spec};
    ProjectWindow Project;
    ConsoleWindow Console;
    auto Windows() noexcept {
        return std::array<EditorBottomBarWindow*, 2>{&Project, &Console};
    }
};

} // namespace tye::editor::defaults
