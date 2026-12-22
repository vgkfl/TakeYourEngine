#ifndef TYE_EDITOR_LIVE_VIEWPORT_STATE_HPP
#define TYE_EDITOR_LIVE_VIEWPORT_STATE_HPP

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace tye::editor {

enum class LiveView : std::uint32_t { World, Game };

struct ViewportBounds final {
    float X = 0;
    float Y = 0;
    float Width = 0;
    float Height = 0;
};

struct ViewportRoute final {
    WorldHandle World{};
    LiveView View = LiveView::World;
    std::uint64_t ViewIdentity = 0;
    float LocalX = 0;
    float LocalY = 0;
};

struct ViewportPanel final {
    WorldHandle World{};
    LiveView View = LiveView::World;
    std::uint64_t ViewIdentity = 0;
    ViewportBounds Bounds{};
    bool Visible = false;
    bool Focused = false;
    std::uint64_t WindowId = 0;
};

enum class SimulationAction : std::uint32_t { Play, Pause, Stop, Step };

struct SimulationRequest final {
    WorldHandle World{};
    SimulationAction Action = SimulationAction::Play;
};

// Workspace UI state only. Window owns targets and input; Render owns cameras,
// snapshots and GPU lifetime. A new World invalidates all previous routes.
class LiveViewportState final {
public:
    bool Bind(WorldHandle world, std::uint64_t worldViewIdentity,
              std::uint64_t gameViewIdentity) noexcept {
        if (!world.IsValid() || !worldViewIdentity || !gameViewIdentity ||
            worldViewIdentity == gameViewIdentity) return false;
        if (_world == world && _identities ==
                std::array{worldViewIdentity, gameViewIdentity}) return true;
        Reset();
        _world = world;
        _identities = {worldViewIdentity, gameViewIdentity};
        return true;
    }

    void Reset() noexcept {
        _world = {};
        _identities = {};
        _bounds = {};
        _visible = {};
        _windowIds = {};
        _focused.reset();
        _front = LiveView::Game;
    }

    bool SetViewport(LiveView view, ViewportBounds bounds,
                     bool visible, std::uint64_t windowId = 0) noexcept {
        if (!_world.IsValid() || !Valid(view) || !Valid(bounds)) return false;
        const auto index = Index(view);
        _bounds[index] = bounds;
        _visible[index] = visible;
        if (windowId) _windowIds[index] = windowId;
        if (!visible && _focused == view) _focused.reset();
        return true;
    }

    std::optional<ViewportRoute> RoutePointer(float x, float y) noexcept {
        if (!_world.IsValid() || !std::isfinite(x) || !std::isfinite(y))
            return std::nullopt;
        if (auto route = Hit(_front, x, y)) return route;
        return Hit(_front == LiveView::World ? LiveView::Game : LiveView::World,
                   x, y);
    }

    void SetFront(LiveView view) noexcept {
        if (Valid(view)) _front = view;
    }

    std::optional<ViewportRoute> FocusPointer(float x, float y) noexcept {
        auto route = RoutePointer(x, y);
        _focused = route ? std::optional{route->View} : std::nullopt;
        return route;
    }

    std::optional<ViewportRoute> KeyboardTarget() const noexcept {
        if (!_focused || !_visible[Index(*_focused)]) return std::nullopt;
        return Route(*_focused, 0, 0);
    }

    std::optional<ViewportRoute> Target(LiveView view) const noexcept {
        if (!Valid(view) || !_visible[Index(view)]) return std::nullopt;
        return Route(view, 0, 0);
    }

    std::optional<ViewportPanel> Panel(LiveView view) const noexcept {
        if (!_world.IsValid() || !Valid(view)) return std::nullopt;
        const auto index = Index(view);
        return ViewportPanel{_world, view, _identities[index], _bounds[index],
                             _visible[index], _focused == view,
                             _windowIds[index]};
    }

    std::optional<SimulationRequest> RequestSimulation(
        SimulationAction action) const noexcept {
        if (!_world.IsValid() || (action != SimulationAction::Play &&
            action != SimulationAction::Pause &&
            action != SimulationAction::Stop &&
            action != SimulationAction::Step)) return std::nullopt;
        return SimulationRequest{_world, action};
    }

    WorldHandle World() const noexcept { return _world; }

private:
    static constexpr std::size_t Index(LiveView view) noexcept {
        return static_cast<std::size_t>(view);
    }

    static constexpr bool Valid(LiveView view) noexcept {
        return view == LiveView::World || view == LiveView::Game;
    }

    static bool Valid(ViewportBounds bounds) noexcept {
        return std::isfinite(bounds.X) && std::isfinite(bounds.Y) &&
            std::isfinite(bounds.Width) && std::isfinite(bounds.Height) &&
            std::isfinite(bounds.X + bounds.Width) &&
            std::isfinite(bounds.Y + bounds.Height) &&
            bounds.Width > 0 && bounds.Height > 0;
    }

    std::optional<ViewportRoute> Route(LiveView view, float x,
                                       float y) const noexcept {
        if (!_world.IsValid()) return std::nullopt;
        return ViewportRoute{_world, view, _identities[Index(view)], x, y};
    }

    std::optional<ViewportRoute> Hit(LiveView view, float x,
                                     float y) const noexcept {
        const auto index = Index(view);
        if (!_visible[index]) return std::nullopt;
        const auto& bounds = _bounds[index];
        if (x < bounds.X || y < bounds.Y ||
            x >= bounds.X + bounds.Width ||
            y >= bounds.Y + bounds.Height) return std::nullopt;
        return Route(view, x - bounds.X, y - bounds.Y);
    }

    WorldHandle _world{};
    std::array<std::uint64_t, 2> _identities{};
    std::array<ViewportBounds, 2> _bounds{};
    std::array<bool, 2> _visible{};
    std::array<std::uint64_t, 2> _windowIds{};
    std::optional<LiveView> _focused;
    LiveView _front = LiveView::Game;
};

}  // namespace tye::editor

#endif
