#ifndef TYE_WINDOW_SDL3_SCRIPTED_INPUT_TEST_HOOK_HPP
#define TYE_WINDOW_SDL3_SCRIPTED_INPUT_TEST_HOOK_HPP

#include <SDL3/SDL.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include "PointerSequenceTestHook.hpp"

namespace tye::window {

// ImGui probe targets use desktop coordinates; SDL pointer events use window
// coordinates. Convert only these probe-driven events, not the fixed local
// coordinates used by input-routing fixtures.
inline bool PushScreenPointerForTest(SDL_Event event) noexcept {
    const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
    const bool button = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
        event.type == SDL_EVENT_MOUSE_BUTTON_UP;
    if (!motion && !button) return SDL_PushEvent(&event);
    const auto id = motion ? event.motion.windowID : event.button.windowID;
    auto* window = SDL_GetWindowFromID(id);
    int x = 0, y = 0;
    if (!window || !SDL_GetWindowPosition(window, &x, &y)) return false;
    if (motion) { event.motion.x -= x; event.motion.y -= y; }
    else { event.button.x -= x; event.button.y -= y; }
    // Keep ImGui's native cursor polling aligned with the injected SDL event,
    // as the generic pointer-sequence fixture already does for menu hovering.
    if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN)) {
        if (!SDL_RaiseWindow(window)) return false;
        SDL_WarpMouseInWindow(window,motion?event.motion.x:event.button.x,
            motion?event.motion.y:event.button.y);
    }
    return SDL_PushEvent(&event);
}

inline bool PushSimulationControlInputForTest(
    std::uint64_t presented, std::uint64_t windowId,
    const char* statePath) noexcept {
    struct State final {
        unsigned long long Frame = 0;
        unsigned Mode = 0;
        float Point[4][2]{};
    } state;
    auto* input = std::fopen(statePath, "r");
    if (!input) return true;
    const auto read = std::fscanf(input, "%llu %u %f %f %f %f %f %f %f %f",
        &state.Frame, &state.Mode,
        &state.Point[0][0], &state.Point[0][1],
        &state.Point[1][0], &state.Point[1][1],
        &state.Point[2][0], &state.Point[2][1],
        &state.Point[3][0], &state.Point[3][1]);
    std::fclose(input);
    if (read != 10 || presented < 3 || state.Frame < 3) return true;
    struct Action final {
        const char* Name;
        unsigned Point;
        unsigned Before;
        unsigned After;
    };
    constexpr Action actions[] = {
        {"pause", 1, 0, 1},
        {"step", 3, 1, 1},
        {"resume", 1, 1, 0},
        {"stop", 2, 0, 2},
        {"play", 0, 2, 0},
    };
    struct Progress final {
        unsigned Index = 0;
        unsigned Phase = 0;
        bool Awaiting = false;
        unsigned long long ReleasedFrame = 0;
        float X = 0, Y = 0;
    };
    static Progress progress;
    if (progress.Index >= sizeof(actions) / sizeof(actions[0])) return true;
    const auto& action = actions[progress.Index];
    const auto trace = [&](const char* kind, unsigned phase) {
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_SIMULATION_CLICK_TRACE"))
            if (auto* output = std::fopen(path, "a")) {
                std::fprintf(output, "%s %llu %s %u %.1f %.1f %u\n",
                    kind, static_cast<unsigned long long>(presented),
                    action.Name, phase, progress.X, progress.Y, state.Mode);
                std::fclose(output);
            }
    };
    if (progress.Awaiting) {
        if (state.Frame < progress.ReleasedFrame + 2 ||
            state.Mode != action.After) return true;
        trace("confirmed", 3);
        progress.Awaiting = false;
        ++progress.Index;
        progress.Phase = 0;
        return true;
    }
    if (progress.Phase == 0) {
        if (state.Mode != action.Before ||
            state.Frame < progress.ReleasedFrame + 2) return true;
        progress.X = state.Point[action.Point][0];
        progress.Y = state.Point[action.Point][1];
        if (!std::isfinite(progress.X) || !std::isfinite(progress.Y) ||
            progress.X < 0 || progress.Y < 0) return true;
    }
    SDL_Event event{};
    const auto id = static_cast<SDL_WindowID>(windowId);
    if (progress.Phase == 0) {
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = id;
        event.motion.x = progress.X;
        event.motion.y = progress.Y;
    } else {
        event.type = progress.Phase == 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN
                                         : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = id;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = progress.X;
        event.button.y = progress.Y;
    }
    if (!PushScreenPointerForTest(event)) return false;
    trace("event", progress.Phase);
    if (++progress.Phase == 3) {
        progress.Phase = 0;
        progress.Awaiting = true;
        progress.ReleasedFrame = state.Frame;
    }
    return true;
}

inline bool PushEditorWindowLifecycleInputForTest(
    std::uint64_t presented, std::uint64_t windowId,
    const char* statePath) noexcept {
    struct State final {
        unsigned long long Frame = 0;
        unsigned Open = 0;
        unsigned Focused = 0;
        unsigned long long FocusSerial = 0;
        unsigned World = 0;
        unsigned Game = 0;
        float Point[7][2]{};
    } state;
    auto* input = std::fopen(statePath, "r");
    if (!input) return true;
    const auto read = std::fscanf(input,
        "%llu %u %u %llu %u %u %f %f %f %f %f %f %f %f %f %f %f %f %f %f",
        &state.Frame, &state.Open, &state.Focused, &state.FocusSerial,
        &state.World, &state.Game,
        &state.Point[0][0], &state.Point[0][1],
        &state.Point[1][0], &state.Point[1][1],
        &state.Point[2][0], &state.Point[2][1],
        &state.Point[3][0], &state.Point[3][1],
        &state.Point[4][0], &state.Point[4][1],
        &state.Point[5][0], &state.Point[5][1],
        &state.Point[6][0], &state.Point[6][1]);
    std::fclose(input);
    if (read != 20 || !state.World || presented < 3)
        return true;
    struct Action final {
        const char* Name;
        unsigned Point;
        bool HoverOnly;
        bool RightClick;
        unsigned ExpectedOpen;
        unsigned long long ExpectedFocus;
    };
    constexpr Action actions[] = {
        {"menu_focus", 0, false, false, 1, 0},
        {"group_focus", 1, true, false, 1, 0},
        {"focus", 2, false, false, 1, 1},
        {"inspector_tab", 5, false, false, 1, 2},
        {"hierarchy_tab", 4, false, false, 1, 3},
        {"tab_context", 4, false, true, 1, 3},
        {"close_tab", 6, false, false, 0, 3},
        {"menu_reopen", 0, false, false, 0, 3},
        {"group_reopen", 1, true, false, 0, 3},
        {"reopen", 2, false, false, 1, 4},
        {"menu_refocus", 0, false, false, 1, 4},
        {"group_refocus", 1, true, false, 1, 4},
        {"refocus", 2, false, false, 1, 5},
    };
    struct Progress final {
        unsigned Index = 0;
        unsigned Phase = 0;
        bool Awaiting = false;
        float X = 0;
        float Y = 0;
    };
    static Progress progress;
    if (progress.Index >= sizeof(actions) / sizeof(actions[0])) return true;
    const auto& action = actions[progress.Index];
    if (progress.Awaiting) {
        if (state.Open != action.ExpectedOpen ||
            state.FocusSerial < action.ExpectedFocus + 1) return true;
        progress.Awaiting = false;
        ++progress.Index;
        progress.Phase = 0;
        return true;
    }
    if (progress.Phase == 0) {
        progress.X = state.Point[action.Point][0];
        progress.Y = state.Point[action.Point][1];
        if (!std::isfinite(progress.X) || !std::isfinite(progress.Y) ||
            progress.X < 0 || progress.Y < 0) return true;
    }
    SDL_Event event{};
    const auto id = static_cast<SDL_WindowID>(windowId);
    if (progress.Phase == 0) {
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = id;
        event.motion.x = progress.X;
        event.motion.y = progress.Y;
    } else {
        event.type = progress.Phase == 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN
                                         : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = id;
        event.button.button = action.RightClick ? SDL_BUTTON_RIGHT
                                                : SDL_BUTTON_LEFT;
        event.button.x = progress.X;
        event.button.y = progress.Y;
    }
    if (!PushScreenPointerForTest(event)) return false;
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_WINDOW_INPUT_TRACE"))
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "%llu %s %u %.1f %.1f\n",
                static_cast<unsigned long long>(presented), action.Name,
                progress.Phase, progress.X, progress.Y);
            std::fclose(trace);
        }
    if (++progress.Phase == (action.HoverOnly ? 1u : 3u)) {
        progress.Phase = 0;
        progress.Awaiting = true;
    }
    return true;
}

inline bool PushProjectDirectoryInputForTest(std::uint64_t presented,
                                             std::uint64_t windowId,
                                             const char* statePath) noexcept {
    struct ProjectState final {
        unsigned long long Frame = 0;
        unsigned Directory = 0;
        float Points[5][2]{};
        unsigned SelectedDirectory = 0;
        unsigned SelectedFbx = 0;
    } state;
    bool hasState = false;
    if (auto* input = std::fopen(statePath, "r")) {
        const auto read = std::fscanf(input,
            "%llu %u %f %f %f %f %f %f %f %f %f %f %u %u",
            &state.Frame, &state.Directory,
            &state.Points[0][0], &state.Points[0][1],
            &state.Points[1][0], &state.Points[1][1],
            &state.Points[2][0], &state.Points[2][1],
            &state.Points[3][0], &state.Points[3][1],
            &state.Points[4][0], &state.Points[4][1],
            &state.SelectedDirectory,
            &state.SelectedFbx);
        std::fclose(input);
        hasState = read == 14;
    }
    struct Action final {
        const char* Name;
        unsigned Before;
        unsigned After;
        unsigned Point;
        unsigned SelectedDirectory;
        bool SelectsFbx;
    };
    constexpr Action actions[] = {
        {"symlink", 0, 0, 1, 0, false},
        {"assets_select", 0, 0, 0, 1, false},
        {"assets_open", 0, 1, 0, 0, false},
        {"child_select", 1, 1, 2, 2, false},
        {"child_open", 1, 2, 2, 0, false},
        {"ancestor", 2, 1, 3, 0, false},
        {"file", 1, 1, 4, 0, true},
        {"build", 1, 1, 5, 0, true},
    };
    struct Progress final {
        unsigned ActionIndex = 0;
        unsigned Phase = 0;
        unsigned long long StartingFrame = 0;
        unsigned long long ReleasedFrame = 0;
        float X = 0;
        float Y = 0;
    };
    static Progress progress;
    if (progress.ActionIndex >= sizeof(actions) / sizeof(actions[0]))
        return true;
    const auto& action = actions[progress.ActionIndex];
    const auto trace = [&](const char* event) {
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_PROJECT_ACTION_TRACE")) {
            if (auto* output = std::fopen(path, "a")) {
                std::fprintf(output, "%s %llu %s %u %llu %u %u\n", event,
                    static_cast<unsigned long long>(presented), action.Name,
                    state.Directory, state.Frame, state.SelectedDirectory,
                    state.SelectedFbx);
                std::fclose(output);
            }
        }
    };
    if (progress.Phase == 3) {
        if (!hasState || state.Frame < progress.ReleasedFrame + 2 ||
            state.Directory != action.After ||
            state.SelectedDirectory != action.SelectedDirectory ||
            (action.SelectsFbx && !state.SelectedFbx)) return true;
        trace("confirmed");
        ++progress.ActionIndex;
        progress.Phase = 0;
        return true;
    }
    if (progress.Phase == 0) {
        if (!hasState || state.Directory != action.Before ||
            (action.SelectsFbx && progress.ActionIndex == 7 &&
                !state.SelectedFbx)) return true;
        if (action.Point == 5) {
            const auto* path = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_BUILD_CLICK_TARGET");
            if (!path) return true;
            auto* target = std::fopen(path, "r");
            if (!target) return true;
            const auto read = std::fscanf(target, "%f %f", &progress.X,
                                          &progress.Y);
            std::fclose(target);
            if (read != 2 || !std::isfinite(progress.X) ||
                !std::isfinite(progress.Y)) return true;
        } else {
            progress.X = state.Points[action.Point][0];
            progress.Y = state.Points[action.Point][1];
            if (!std::isfinite(progress.X) || !std::isfinite(progress.Y) ||
                progress.X < 0 || progress.Y < 0) return true;
        }
        progress.StartingFrame = state.Frame;
    }
    SDL_Event event{};
    const auto id = static_cast<SDL_WindowID>(windowId);
    if (progress.Phase == 0) {
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = id;
        event.motion.x = progress.X;
        event.motion.y = progress.Y;
    } else {
        event.type = progress.Phase == 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN
                                         : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = id;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = progress.X;
        event.button.y = progress.Y;
    }
    if (!PushScreenPointerForTest(event)) return false;
    if (progress.Phase == 1) trace("down");
    if (progress.Phase == 2)
        progress.ReleasedFrame = hasState ? state.Frame : progress.StartingFrame;
    ++progress.Phase;
    return true;
}

inline bool PushInspectorEditInputForTest(std::uint64_t presented,
                                         std::uint64_t windowId,
                                         const char* statePath) noexcept {
    struct State final {
        unsigned long long Frame = 0;
        float PlayerX = -1, PlayerY = -1;
        unsigned PlayerSelected = 0;
        float EnvironmentX = -1, EnvironmentY = -1;
        unsigned EnvironmentSelected = 0;
        float PositionX = -1, PositionY = -1;
        unsigned Active = 0;
        float Value = 0;
    } state;
    auto* input = std::fopen(statePath, "r");
    if (!input) return true;
    const auto read = std::fscanf(input,
        "%llu %f %f %u %f %f %u %f %f %u %f",
        &state.Frame, &state.PlayerX, &state.PlayerY, &state.PlayerSelected,
        &state.EnvironmentX, &state.EnvironmentY,
        &state.EnvironmentSelected,
        &state.PositionX, &state.PositionY, &state.Active, &state.Value);
    std::fclose(input);
    if (read != 11) return true;
    struct Progress final {
        unsigned Step = 0;
        unsigned long long ReleasedFrame = 0;
        float X = -1, Y = -1;
    };
    static Progress progress;
    if (progress.Step >= 13) return true;
    if (progress.Step == 3) {
        if (!state.EnvironmentSelected || state.PlayerSelected ||
            state.Frame < progress.ReleasedFrame + 2) return true;
        progress.Step = 4;
    }
    if (progress.Step == 7) {
        if (!state.PlayerSelected || state.EnvironmentSelected ||
            state.PositionX < 0 ||
            state.Frame < progress.ReleasedFrame + 2) return true;
        progress.Step = 8;
    }
    if (progress.Step == 12) {
        if (state.Frame < progress.ReleasedFrame + 2 ||
            std::abs(state.Value - 2.f) >= .001f) return true;
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_INSPECTOR_INPUT_TRACE"))
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "%llu confirmed %llu %.6f\n",
                    static_cast<unsigned long long>(presented),
                    state.Frame, state.Value);
                std::fclose(trace);
            }
        progress.Step = 13;
        return true;
    }
    const auto id = static_cast<SDL_WindowID>(windowId);
    int windowX = 0, windowY = 0;
    if (auto* window = SDL_GetWindowFromID(id)) {
        SDL_GetWindowPosition(window, &windowX, &windowY);
        if (progress.Step == 0) SDL_RaiseWindow(window);
    }
    SDL_Event event{};
    const char* name = "";
    if (progress.Step <= 2 || (progress.Step >= 4 && progress.Step <= 6) ||
        progress.Step >= 8) {
        if (progress.Step == 0 || progress.Step == 4 ||
            progress.Step == 8) {
            progress.X = progress.Step == 0 ? state.EnvironmentX :
                progress.Step == 4 ? state.PlayerX : state.PositionX;
            progress.Y = progress.Step == 0 ? state.EnvironmentY :
                progress.Step == 4 ? state.PlayerY : state.PositionY;
            if (!std::isfinite(progress.X) || !std::isfinite(progress.Y) ||
                progress.X < 0 || progress.Y < 0) return true;
        }
        const auto phase = progress.Step <= 2 ? progress.Step :
            progress.Step <= 6 ? progress.Step - 4 : progress.Step - 8;
        name = progress.Step <= 2 ? "environment" :
            progress.Step <= 6 ? "player" : "position";
        if (phase == 0 || (progress.Step >= 8 && phase == 2)) {
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = id;
            event.motion.x = progress.X - windowX +
                (progress.Step >= 8 && phase == 2 ? 40.f : 0.f);
            event.motion.y = progress.Y - windowY;
            if (progress.Step >= 8 && phase == 2) {
                event.motion.xrel = 40.f;
                event.motion.state = SDL_BUTTON_LMASK;
            }
        } else {
            event.type = phase == 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN
                                    : SDL_EVENT_MOUSE_BUTTON_UP;
            event.button.windowID = id;
            event.button.button = SDL_BUTTON_LEFT;
            event.button.x = progress.X - windowX +
                (progress.Step >= 8 && phase == 3 ? 40.f : 0.f);
            event.button.y = progress.Y - windowY;
        }
    }
    if (!SDL_PushEvent(&event)) return false;
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_INSPECTOR_INPUT_TRACE"))
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "%llu %s %u %.1f %.1f\n",
                static_cast<unsigned long long>(presented), name,
                progress.Step, progress.X, progress.Y);
            std::fclose(trace);
        }
    if (progress.Step == 2 || progress.Step == 6 || progress.Step == 11)
        progress.ReleasedFrame = state.Frame;
    ++progress.Step;
    return true;
}

inline bool PushGizmoDragInputForTest(std::uint64_t presented,
                                      std::uint64_t windowId,
                                      const char* statePath,
                                      const char* gizmoPath) noexcept {
    struct InspectorState final {
        unsigned long long Frame = 0;
        float PlayerX = -1, PlayerY = -1;
        unsigned Selected = 0;
        float EnvironmentX = -1, EnvironmentY = -1;
        unsigned EnvironmentSelected = 0;
        float PositionX = -1, PositionY = -1;
        unsigned Active = 0;
        float Value = 0;
    } inspector;
    if (auto* input = std::fopen(statePath, "r")) {
        const auto read = std::fscanf(input,
            "%llu %f %f %u %f %f %u %f %f %u %f",
            &inspector.Frame, &inspector.PlayerX, &inspector.PlayerY,
            &inspector.Selected, &inspector.EnvironmentX,
            &inspector.EnvironmentY, &inspector.EnvironmentSelected,
            &inspector.PositionX, &inspector.PositionY,
            &inspector.Active, &inspector.Value);
        std::fclose(input);
        if (read != 11) return true;
    } else return true;
    struct GizmoState final {
        unsigned long long Frame = 0, TargetLow = 0, TargetHigh = 0;
        float CenterX = -1, CenterY = -1, TipX = -1, TipY = -1;
        float PositionX = 0;
        float Buttons[3][2]{};
        unsigned Mode = 0;
    } gizmo;
    bool hasGizmo = false;
    if (auto* input = std::fopen(gizmoPath, "r")) {
        hasGizmo = std::fscanf(input,
            "%llu %llu %llu %f %f %f %f %f %f %f %f %f %f %f %u",
            &gizmo.Frame, &gizmo.TargetLow, &gizmo.TargetHigh,
            &gizmo.CenterX, &gizmo.CenterY, &gizmo.TipX, &gizmo.TipY,
            &gizmo.PositionX,
            &gizmo.Buttons[0][0], &gizmo.Buttons[0][1],
            &gizmo.Buttons[1][0], &gizmo.Buttons[1][1],
            &gizmo.Buttons[2][0], &gizmo.Buttons[2][1],
            &gizmo.Mode) == 15;
        std::fclose(input);
    }
    struct Progress final {
        unsigned Step = 0;
        unsigned long long ReleasedFrame = 0;
        unsigned long long TargetLow = 0, TargetHigh = 0;
        float X = -1, Y = -1, DragX = -1, DragY = -1;
        float InitialX = 0;
    };
    static Progress progress;
    if (progress.Step >= 21) return true;
    const auto trace = [&](const char* name) {
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_GIZMO_INPUT_TRACE"))
            if (auto* output = std::fopen(path, "a")) {
                std::fprintf(output, "%llu %s %u %llu %llu %.6f %.6f %.1f %.1f\n",
                    static_cast<unsigned long long>(presented), name,
                    progress.Step, progress.TargetLow, progress.TargetHigh,
                    progress.InitialX, hasGizmo ? gizmo.PositionX : 0.f,
                    progress.X, progress.Y);
                std::fclose(output);
            }
    };
    if (progress.Step == 3) {
        if (!inspector.Selected || !hasGizmo || !gizmo.TargetLow ||
            !gizmo.TargetHigh ||
            gizmo.Frame < progress.ReleasedFrame + 2) return true;
        progress.TargetLow = gizmo.TargetLow;
        progress.TargetHigh = gizmo.TargetHigh;
        progress.InitialX = gizmo.PositionX;
        trace("target");
        progress.Step = 4;
    }
    if (progress.Step == 7 || progress.Step == 11 ||
        progress.Step == 15) {
        const unsigned expected = progress.Step == 7 ? 2u :
            progress.Step == 11 ? 3u : 1u;
        if (!hasGizmo || gizmo.TargetLow != progress.TargetLow ||
            gizmo.TargetHigh != progress.TargetHigh ||
            gizmo.Mode != expected) return true;
        trace(progress.Step == 7 ? "rotated" :
              progress.Step == 11 ? "scaled" : "moved");
        ++progress.Step;
    }
    if (progress.Step == 20) {
        if (!hasGizmo || gizmo.TargetLow != progress.TargetLow ||
            gizmo.TargetHigh != progress.TargetHigh ||
            gizmo.Frame < progress.ReleasedFrame + 2 ||
            std::abs(gizmo.PositionX - progress.InitialX) < .1f) return true;
        trace("confirmed");
        progress.Step = 21;
        return true;
    }
    const auto id = static_cast<SDL_WindowID>(windowId);
    int windowX = 0, windowY = 0;
    if (auto* window = SDL_GetWindowFromID(id))
        SDL_GetWindowPosition(window, &windowX, &windowY);
    SDL_Event event{};
    const char* name = progress.Step <= 2 ? "player" :
        progress.Step <= 6 ? "rotate" :
        progress.Step <= 10 ? "scale" :
        progress.Step <= 14 ? "move" : "gizmo";
    if (progress.Step == 0) {
        progress.X = inspector.PlayerX;
        progress.Y = inspector.PlayerY;
        if (!std::isfinite(progress.X) || !std::isfinite(progress.Y) ||
            progress.X < 0 || progress.Y < 0) return true;
    }
    if (progress.Step == 4 || progress.Step == 8 ||
        progress.Step == 12) {
        const unsigned mode = progress.Step == 4 ? 1u :
            progress.Step == 8 ? 2u : 0u;
        progress.X = gizmo.Buttons[mode][0];
        progress.Y = gizmo.Buttons[mode][1];
        if (!std::isfinite(progress.X) || !std::isfinite(progress.Y) ||
            progress.X < 0 || progress.Y < 0) return true;
    }
    if (progress.Step == 16) {
        if (!hasGizmo || gizmo.Mode != 1 ||
            gizmo.TargetLow != progress.TargetLow ||
            gizmo.TargetHigh != progress.TargetHigh) return true;
        const float dx = gizmo.TipX - gizmo.CenterX;
        const float dy = gizmo.TipY - gizmo.CenterY;
        const float length = std::hypot(dx, dy);
        if (!std::isfinite(length) || length < 15.f ||
            !std::isfinite(gizmo.PositionX)) return true;
        progress.InitialX = gizmo.PositionX;
        progress.X = gizmo.CenterX + dx * .75f;
        progress.Y = gizmo.CenterY + dy * .75f;
        progress.DragX = progress.X + dx / length * 40.f;
        progress.DragY = progress.Y + dy / length * 40.f;
    }
    if (progress.Step == 0 || progress.Step == 4 ||
        progress.Step == 8 || progress.Step == 12 ||
        progress.Step == 16 || progress.Step == 18) {
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = id;
        event.motion.x = (progress.Step == 18 ? progress.DragX : progress.X) -
            windowX;
        event.motion.y = (progress.Step == 18 ? progress.DragY : progress.Y) -
            windowY;
        event.motion.state = progress.Step == 18 ? SDL_BUTTON_LMASK : 0;
    } else {
        event.type = progress.Step == 1 || progress.Step == 5 ||
                progress.Step == 9 || progress.Step == 13 ||
                progress.Step == 17
            ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = id;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = (progress.Step == 19 ? progress.DragX : progress.X) -
            windowX;
        event.button.y = (progress.Step == 19 ? progress.DragY : progress.Y) -
            windowY;
    }
    if (!SDL_PushEvent(&event)) return false;
    trace(name);
    if (progress.Step == 2 || progress.Step == 19)
        progress.ReleasedFrame = inspector.Frame;
    ++progress.Step;
    return true;
}

inline bool PushGameFocusInputForTest(std::uint64_t presented,
                                     std::uint64_t windowId,
                                     const char* statePath) noexcept {
    struct State final {
        unsigned long long Frame = 0;
        float GameX = -1, GameY = -1;
        float WorldX = -1, WorldY = -1;
        unsigned GameFocused = 0, WorldFocused = 0;
    } state;
    auto* input = std::fopen(statePath, "r");
    if (!input) return true;
    const auto read = std::fscanf(input, "%llu %f %f %f %f %u %u",
        &state.Frame, &state.GameX, &state.GameY,
        &state.WorldX, &state.WorldY,
        &state.GameFocused, &state.WorldFocused);
    std::fclose(input);
    if (read != 7 || state.Frame < 3 ||
        !std::isfinite(state.GameX) || !std::isfinite(state.GameY) ||
        !std::isfinite(state.WorldX) || !std::isfinite(state.WorldY) ||
        state.GameX < 0 || state.GameY < 0 ||
        state.WorldX < 0 || state.WorldY < 0) return true;

    enum class Kind {
        WorldMove, GameMove, WorldDown, WorldUp, GameDown, GameUp,
        KeyDown, KeyUp, NoFocus, WorldFocus, GameFocus, Idle,
    };
    struct Action final {
        const char* Name;
        Kind Type;
        float DeltaX = 0, DeltaY = 0;
    };
    constexpr Action actions[] = {
        {"initial_unfocused", Kind::NoFocus},
        {"initial_w_down", Kind::KeyDown},
        {"initial_mouse", Kind::WorldMove, 11, -2},
        {"initial_held_1", Kind::Idle},
        {"initial_held_2", Kind::Idle},
        {"initial_w_up", Kind::KeyUp},
        {"world_enter", Kind::WorldMove},
        {"world_down", Kind::WorldDown},
        {"world_up", Kind::WorldUp},
        {"world_confirmed", Kind::WorldFocus},
        {"outside_w_down", Kind::KeyDown},
        {"outside_mouse", Kind::WorldMove, 17, -4},
        {"outside_held_1", Kind::Idle},
        {"outside_held_2", Kind::Idle},
        {"outside_held_3", Kind::Idle},
        {"outside_held_4", Kind::Idle},
        {"outside_w_up", Kind::KeyUp},
        {"game_enter", Kind::GameMove},
        {"game_down", Kind::GameDown},
        {"game_up", Kind::GameUp},
        {"game_confirmed", Kind::GameFocus},
        {"game_w_down", Kind::KeyDown},
        {"game_mouse", Kind::GameMove, 20, -5},
        {"game_held_1", Kind::Idle},
        {"game_held_2", Kind::Idle},
        {"game_held_3", Kind::Idle},
        {"game_held_4", Kind::Idle},
        {"world_reenter", Kind::WorldMove},
        {"world_redown", Kind::WorldDown},
        {"world_reup", Kind::WorldUp},
        {"world_reconfirmed", Kind::WorldFocus},
        {"lost_focus_mouse", Kind::WorldMove, -13, 3},
        {"lost_focus_held_1", Kind::Idle},
        {"lost_focus_held_2", Kind::Idle},
        {"lost_focus_held_3", Kind::Idle},
        {"lost_focus_w_up", Kind::KeyUp},
        {"game_reenter", Kind::GameMove},
        {"game_redown", Kind::GameDown},
        {"game_reup", Kind::GameUp},
        {"game_reconfirmed", Kind::GameFocus},
        {"game_w_redown", Kind::KeyDown},
        {"game_mouse_again", Kind::GameMove, -9, 2},
        {"game_reheld_1", Kind::Idle},
        {"game_reheld_2", Kind::Idle},
        {"game_reheld_3", Kind::Idle},
        {"game_w_reup", Kind::KeyUp},
    };
    static std::size_t step = 0;
    if (step >= sizeof(actions) / sizeof(actions[0])) return true;
    const auto& action = actions[step];
    if (action.Type == Kind::NoFocus &&
        (state.WorldFocused || state.GameFocused)) return true;
    if (action.Type == Kind::WorldFocus &&
        (!state.WorldFocused || state.GameFocused)) return true;
    if (action.Type == Kind::GameFocus &&
        (!state.GameFocused || state.WorldFocused)) return true;

    SDL_Event event{};
    const auto id = static_cast<SDL_WindowID>(windowId);
    switch (action.Type) {
    case Kind::WorldMove:
    case Kind::GameMove:
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = id;
        event.motion.x = action.Type == Kind::WorldMove ? state.WorldX : state.GameX;
        event.motion.y = action.Type == Kind::WorldMove ? state.WorldY : state.GameY;
        event.motion.xrel = action.DeltaX;
        event.motion.yrel = action.DeltaY;
        break;
    case Kind::WorldDown:
    case Kind::WorldUp:
    case Kind::GameDown:
    case Kind::GameUp:
        event.type = action.Type == Kind::WorldDown || action.Type == Kind::GameDown
            ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = id;
        // Focus the editor camera without also issuing a viewport entity pick.
        // The test's Inspector identity assertions remain unchanged.
        event.button.button = action.Type == Kind::WorldDown || action.Type == Kind::WorldUp
            ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
        event.button.x = action.Type == Kind::WorldDown || action.Type == Kind::WorldUp
            ? state.WorldX : state.GameX;
        event.button.y = action.Type == Kind::WorldDown || action.Type == Kind::WorldUp
            ? state.WorldY : state.GameY;
        break;
    case Kind::KeyDown:
    case Kind::KeyUp:
        event.type = action.Type == Kind::KeyDown
            ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        event.key.windowID = id;
        event.key.scancode = SDL_SCANCODE_W;
        break;
    case Kind::NoFocus:
    case Kind::WorldFocus:
    case Kind::GameFocus:
    case Kind::Idle:
        break;
    }
    if (event.type && !SDL_PushEvent(&event)) return false;
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_GAME_FOCUS_INPUT_TRACE")) {
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "%llu %s %u %u\n",
                static_cast<unsigned long long>(presented), action.Name,
                state.GameFocused, state.WorldFocused);
            std::fclose(trace);
        }
    }
    ++step;
    return true;
}

inline bool PushSceneControlsInputForTest(std::uint64_t presented,
    std::uint64_t windowId, const char* statePath) noexcept {
    struct State { unsigned long long Frame = 0; float Points[5][2]{};
        unsigned Flags = 0, Player = 0, Environment = 0; } state;
    auto* input = std::fopen(statePath, "r");
    if (!input) return true;
    const int read = std::fscanf(input, "%llu %f %f %f %f %f %f %f %f %f %f %u %u %u",
        &state.Frame, &state.Points[0][0], &state.Points[0][1],
        &state.Points[1][0], &state.Points[1][1], &state.Points[2][0], &state.Points[2][1],
        &state.Points[3][0], &state.Points[3][1], &state.Points[4][0], &state.Points[4][1],
        &state.Flags, &state.Player, &state.Environment);
    std::fclose(input);
    if (read != 14 || state.Frame < 8 || presented < 8) return true;
    struct Action { const char* Name; unsigned Point, Flags, Player; };
    constexpr Action actions[]{{"hide",0,3,1},{"block_pick",1,7,1},
        {"select_environment",3,7,0},{"select_hidden_player",2,7,1},
        {"pick_world_floor",4,7,0},{"select_hidden_player_again",2,7,1},{"show",0,5,1},{"allow_pick",1,1,1}};
    static unsigned action = 0, phase = 0;
    static unsigned long long releasedFrame = 0;
    static float x = -1, y = -1;
    if (action >= std::size(actions)) return true;
    const auto& next = actions[action];
    if (action == 0 && phase == 0)
        if (auto* window = SDL_GetWindowFromID(static_cast<SDL_WindowID>(windowId)))
            SDL_RaiseWindow(window);
    if (phase == 3) {
        if (state.Frame < releasedFrame + 4 || state.Flags != next.Flags || state.Player != next.Player)
            return true;
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_SCENE_CONTROLS_TRACE"))
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "confirmed %s %llu %u %u\n", next.Name, state.Frame, state.Flags, state.Player);
                std::fclose(trace);
            }
        ++action; phase = 0; return true;
    }
    if (phase == 0) {
        x = state.Points[next.Point][0]; y = state.Points[next.Point][1];
        if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0) return true;
        // The multi-viewport backend also reads native mouse focus. Keep the
        // native pointer aligned with the synthetic events for this own-window test.
        if (auto* window = SDL_GetWindowFromID(static_cast<SDL_WindowID>(windowId))) {
            int windowX = 0, windowY = 0;
            if (SDL_GetWindowPosition(window, &windowX, &windowY))
                if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN))
                    SDL_WarpMouseInWindow(window, x-windowX, y-windowY);
        }
    }
    SDL_Event event{};
    if (!phase) {
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = static_cast<SDL_WindowID>(windowId);
        event.motion.x = x; event.motion.y = y;
    } else {
        event.type = phase == 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = static_cast<SDL_WindowID>(windowId);
        event.button.button = SDL_BUTTON_LEFT; event.button.x = x; event.button.y = y;
    }
    if (!PushScreenPointerForTest(event)) return false;
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_SCENE_CONTROLS_TRACE"))
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "input %s %u %llu %.1f %.1f\n", next.Name, phase,
                static_cast<unsigned long long>(presented), x, y);
            std::fclose(trace);
        }
    if (phase == 2) releasedFrame = state.Frame;
    ++phase;
    return true;
}

inline bool PushScriptedInputForTest(std::uint64_t presented,
                                     std::uint64_t windowId) noexcept {
    if (std::getenv("TYE_TEST_EDITOR_POINTER_REQUEST"))
        return PushPointerSequenceForTest(presented, windowId);
    if (const auto* state = std::getenv("TYE_TEST_STAGE2_SCENE_CONTROLS_STATE"))
        return PushSceneControlsInputForTest(presented, windowId, state);
    if (const auto* state = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_SIMULATION_CLICK_TARGET"))
        return PushSimulationControlInputForTest(presented, windowId, state);
    if (const auto* state = std::getenv(
            "TYE_TEST_STAGE2_GAME_FOCUS_TARGET"))
        return PushGameFocusInputForTest(presented, windowId, state);
    if (const auto* state = std::getenv(
            "TYE_TEST_STAGE2_INSPECTOR_INPUT_STATE")) {
        if (const auto* gizmo = std::getenv(
                "TYE_TEST_STAGE2_GIZMO_TARGET"))
            return PushGizmoDragInputForTest(presented, windowId,
                                             state, gizmo);
        return PushInspectorEditInputForTest(presented, windowId, state);
    }
    if (const auto* state = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_WINDOW_UI_STATE"))
        return PushEditorWindowLifecycleInputForTest(presented, windowId, state);
    if (const auto* state = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_PROJECT_STATE_PATH"))
        return PushProjectDirectoryInputForTest(presented, windowId, state);
    const auto* buildClick = std::getenv(
        "TYE_TEST_STAGE2_EDITOR_BUILD_CLICK_TARGET");
    if (buildClick && presented >= 70 && presented <= 72) {
        auto* target = std::fopen(buildClick, "r");
        if (!target) return false;
        float x = 0, y = 0;
        const auto read = std::fscanf(target, "%f %f", &x, &y);
        std::fclose(target);
        if (read != 2) return false;
        SDL_Event event{};
        if (presented == 70) {
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = static_cast<SDL_WindowID>(windowId);
            event.motion.x = x;
            event.motion.y = y;
        } else {
            event.type = presented == 71
                ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            event.button.windowID = static_cast<SDL_WindowID>(windowId);
            event.button.button = SDL_BUTTON_LEFT;
            event.button.x = x;
            event.button.y = y;
        }
        return PushScreenPointerForTest(event);
    }
    const auto* fileClick = std::getenv(
        "TYE_TEST_STAGE2_EDITOR_FILE_CLICK_TARGET");
    if (fileClick && presented >= 52 && presented <= 54) {
        auto* target = std::fopen(fileClick, "r");
        if (!target) return false;
        float x = 0, y = 0;
        const auto read = std::fscanf(target, "%f %f", &x, &y);
        std::fclose(target);
        if (read != 2) return false;
        SDL_Event event{};
        if (presented == 52) {
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = static_cast<SDL_WindowID>(windowId);
            event.motion.x = x;
            event.motion.y = y;
        } else {
            event.type = presented == 53
                ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            event.button.windowID = static_cast<SDL_WindowID>(windowId);
            event.button.button = SDL_BUTTON_LEFT;
            event.button.x = x;
            event.button.y = y;
        }
        return PushScreenPointerForTest(event);
    }
    const auto* projectClick = std::getenv(
        "TYE_TEST_STAGE2_EDITOR_DIRECTORY_CLICK_TARGET");
    if (projectClick && ((presented >= 4 && presented <= 6) ||
                         (presented >= 8 && presented <= 10) ||
                         (presented >= 12 && presented <= 14) ||
                         (presented >= 18 && presented <= 20) ||
                         (presented >= 22 && presented <= 24) ||
                         (presented >= 40 && presented <= 42))) {
        auto* target = std::fopen(projectClick, "r");
        if (!target) return false;
        float assetsX = 0, assetsY = 0, symlinkX = 0, symlinkY = 0;
        const bool root = presented <= 14;
        const auto read = root
            ? std::fscanf(target, "%f %f %f %f",
                &assetsX, &assetsY, &symlinkX, &symlinkY)
            : std::fscanf(target, "%f %f", &assetsX, &assetsY);
        std::fclose(target);
        if (read != (root ? 4 : 2)) return false;
        const bool symlink = presented <= 6;
        const float x = symlink ? symlinkX : assetsX;
        const float y = symlink ? symlinkY : assetsY;
        SDL_Event event{};
        const auto id = static_cast<SDL_WindowID>(windowId);
        if (presented == 4 || presented == 8 || presented == 12 ||
            presented == 18 || presented == 22 || presented == 40) {
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = id;
            event.motion.x = x;
            event.motion.y = y;
        } else {
            event.type = presented == 5 || presented == 9 ||
                    presented == 13 || presented == 19 ||
                    presented == 23 || presented == 41
                ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            event.button.windowID = id;
            event.button.button = SDL_BUTTON_LEFT;
            event.button.x = x;
            event.button.y = y;
        }
        return SDL_PushEvent(&event);
    }
    if (const auto* autoHide = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_INPUT");
        autoHide && std::string_view(autoHide) == "1") {
        const bool singleClick = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_SINGLE_CLICK") != nullptr;
        const bool restore = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_RESTORE") != nullptr;
        const bool externalDock = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_EXTERNAL_DOCK") != nullptr;
        auto* main = SDL_GetWindowFromID(
            static_cast<SDL_WindowID>(windowId));
        if (!main) return false;
        int originX = 0, originY = 0;
        SDL_GetWindowPosition(main, &originX, &originY);
        const auto point = [originX, originY](const char* name,
                                              int pair, float& x, float& y) {
            const auto* path = std::getenv(name);
            if (!path) return false;
            auto* target = std::fopen(path, "r");
            if (!target) return false;
            float values[4]{};
            const int count = std::fscanf(target, "%f %f %f %f",
                &values[0], &values[1], &values[2], &values[3]);
            std::fclose(target);
            if (count < pair * 2 + 2) return false;
            x = values[pair * 2] - static_cast<float>(originX);
            y = values[pair * 2 + 1] - static_cast<float>(originY);
            return true;
        };
        const auto send = [windowId](Uint32 type, float x, float y) {
            SDL_Event event{};
            if (type == SDL_EVENT_MOUSE_MOTION) {
                event.type = type;
                event.motion.windowID = static_cast<SDL_WindowID>(windowId);
                event.motion.x = x;
                event.motion.y = y;
            } else {
                event.type = type;
                event.button.windowID = static_cast<SDL_WindowID>(windowId);
                event.button.button = SDL_BUTTON_LEFT;
                event.button.x = x;
                event.button.y = y;
            }
            return SDL_PushEvent(&event);
        };
        const char* target = nullptr;
        int pair = 0;
        Uint32 type = SDL_EVENT_MOUSE_MOTION;
        if (restore && presented >= 10 && presented <= 12) return true;
        switch (presented) {
        case 3: case 10:
            target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_PIN_TARGET";
            break;
        case 4: case 11:
            target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_PIN_TARGET";
            type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            break;
        case 5: case 12:
            target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_PIN_TARGET";
            type = SDL_EVENT_MOUSE_BUTTON_UP;
            break;
        case 6: case 7: case 8:
        case 13: case 14: case 15:
            if (restore && presented >= 13) return true;
            target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_ACTION_TARGET";
            if (presented == 7 || presented == 14) type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            if (presented == 8 || presented == 15) type = SDL_EVENT_MOUSE_BUTTON_UP;
            break;
        case 17: case 19: case 20: case 21:
            target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_TAB_TARGET";
            if (restore && presented >= 20) {
                target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_PIN_TARGET";
                type = presented == 21 ? SDL_EVENT_MOUSE_BUTTON_DOWN
                    : SDL_EVENT_MOUSE_MOTION;
                break;
            }
            if (singleClick && presented >= 19) return true;
            pair = presented == 17 ? 0 : 1;
            type = presented == 20 ? SDL_EVENT_MOUSE_BUTTON_DOWN :
                   presented == 21 ? SDL_EVENT_MOUSE_BUTTON_UP :
                   SDL_EVENT_MOUSE_MOTION;
            break;
        case 18:
            if (!singleClick) return true;
            target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_TAB_TARGET";
            type = SDL_EVENT_MOUSE_BUTTON_UP;
            break;
        case 16:
            SDL_Delay(250);
            return send(SDL_EVENT_MOUSE_MOTION, 700.f, 400.f);
        case 22: case 23: case 24:
            if (restore && presented == 22) {
                target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_PIN_TARGET";
                type = SDL_EVENT_MOUSE_BUTTON_UP;
                break;
            }
            if (restore) {
                target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_ACTION_TARGET";
                if (presented == 24) type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                break;
            }
            target = externalDock
                ? "TYE_TEST_STAGE2_EDITOR_DOCK_CLICK_TARGET"
                : "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_DRAG_TARGET";
            type = externalDock
                ? (presented == 23 ? SDL_EVENT_MOUSE_BUTTON_DOWN
                    : SDL_EVENT_MOUSE_MOTION)
                : (presented == 24 ? SDL_EVENT_MOUSE_BUTTON_DOWN
                    : SDL_EVENT_MOUSE_MOTION);
            break;
        case 25:
            if (restore) {
                target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_ACTION_TARGET";
                type = SDL_EVENT_MOUSE_BUTTON_UP;
                break;
            }
            if (externalDock) {
                target = "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_OVERLAY_TARGET";
                break;
            }
            return send(SDL_EVENT_MOUSE_MOTION, 700.f, 400.f);
        case 26: case 27: case 28: case 29:
            if (!externalDock && presented >= 28) return true;
            target = externalDock
                ? "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_OVERLAY_TARGET"
                : "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_EDGE_TARGET";
            type = presented == (externalDock ? 29 : 27)
                ? SDL_EVENT_MOUSE_BUTTON_UP :
                   SDL_EVENT_MOUSE_MOTION;
            break;
        default: return true;
        }
        if (singleClick && presented == 17)
            type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        float x = 0, y = 0;
        return point(target, pair, x, y) && send(type, x, y);
    }
    const auto* dockDrag = std::getenv("TYE_TEST_STAGE2_EDITOR_DOCK_DRAG");
    const bool nativeGame = dockDrag &&
        std::string_view(dockDrag) == "game_native";
    const bool nativeClose = dockDrag &&
        std::string_view(dockDrag) == "project_native_close";
    const bool nativeRedock = dockDrag &&
        std::string_view(dockDrag) == "project_native_redock";
    const bool nativeAutoHide = dockDrag &&
        std::string_view(dockDrag) == "project_native_auto_hide";
    const bool nativePanel = dockDrag &&
        (std::string_view(dockDrag) == "project_native" ||
         nativeClose || nativeRedock || nativeAutoHide || nativeGame);
    if (dockDrag && (std::string_view(dockDrag) == "1" || nativePanel)) {
        float sourceX = 220.0f;
        float sourceY = 56.0f;
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_DOCK_CLICK_TARGET");
                path && (presented == 3 || presented == 4)) {
            auto* target = std::fopen(path, "r");
            if (!target) return false;
            const auto read = std::fscanf(target, "%f %f", &sourceX, &sourceY);
            std::fclose(target);
            if (read != 2) return false;
            int windowX = 0, windowY = 0;
            auto* sourceWindow = SDL_GetWindowFromID(
                static_cast<SDL_WindowID>(windowId));
            if (!sourceWindow ||
                !SDL_GetWindowPosition(sourceWindow, &windowX, &windowY))
                return false;
            sourceX -= static_cast<float>(windowX);
            sourceY -= static_cast<float>(windowY);
        }
        const auto id = static_cast<SDL_WindowID>(windowId);
        const auto motion = [id](float x, float y, float dx, float dy) {
            SDL_Event event{};
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = id;
            event.motion.x = x;
            event.motion.y = y;
            event.motion.xrel = dx;
            event.motion.yrel = dy;
            return SDL_PushEvent(&event);
        };
        const auto button = [id](Uint32 type, float x, float y) {
            SDL_Event event{};
            event.type = type;
            event.button.windowID = id;
            event.button.button = SDL_BUTTON_LEFT;
            event.button.x = x;
            event.button.y = y;
            return SDL_PushEvent(&event);
        };
        const auto childWindow = [id]() -> SDL_Window* {
            if (const auto* path = std::getenv(
                    "TYE_TEST_STAGE2_EDITOR_NATIVE_PROJECT_WINDOW_ID")) {
                if (auto* identity = std::fopen(path, "r")) {
                    unsigned long long value = 0;
                    const int read = std::fscanf(identity, "%llu", &value);
                    std::fclose(identity);
                    if (read == 1 && value)
                        if (auto* selected = SDL_GetWindowFromID(
                                static_cast<SDL_WindowID>(value)))
                            return selected;
                }
            }
            int count = 0;
            SDL_Window** windows = SDL_GetWindows(&count);
            SDL_Window* child = nullptr;
            for (int index = 0; windows && index < count; ++index)
                if (SDL_GetWindowID(windows[index]) != id) {
                    child = windows[index];
                    break;
                }
            SDL_free(windows);
            return child;
        };
        const auto childPoint = [&childWindow](const char* key, int pair,
                                               float& x, float& y) {
            auto* child = childWindow();
            const auto* path = std::getenv(key);
            if (!child || !path) return false;
            auto* target = std::fopen(path, "r");
            if (!target) return false;
            float values[4]{};
            const int count = std::fscanf(target, "%f %f %f %f",
                &values[0], &values[1], &values[2], &values[3]);
            std::fclose(target);
            if (count < pair * 2 + 2) return false;
            int originX = 0, originY = 0;
            SDL_GetWindowPosition(child, &originX, &originY);
            x = values[pair * 2] - originX;
            y = values[pair * 2 + 1] - originY;
            return true;
        };
        const auto sendChild = [&childWindow, &childPoint](Uint32 type,
                const char* key, int pair) {
            auto* child = childWindow();
            float x = 0, y = 0;
            if (!child || !childPoint(key, pair, x, y)) return false;
            SDL_Event event{};
            event.type = type;
            if (type == SDL_EVENT_MOUSE_MOTION) {
                event.motion.windowID = SDL_GetWindowID(child);
                event.motion.x = x;
                event.motion.y = y;
            } else {
                event.button.windowID = SDL_GetWindowID(child);
                event.button.button = SDL_BUTTON_LEFT;
                event.button.x = x;
                event.button.y = y;
            }
            return SDL_PushEvent(&event);
        };
        if (nativeGame && presented >= 12) {
            auto* child = SDL_GetWindowFromID(id);
            if (!child) return false;
            const auto childId = SDL_GetWindowID(child);
            const auto sendGame = [child, childId](Uint32 type) {
                SDL_Event event{};
                event.type = type;
                if (type == SDL_EVENT_KEY_DOWN || type == SDL_EVENT_KEY_UP) {
                    event.key.windowID = childId;
                    event.key.scancode = SDL_SCANCODE_W;
                } else {
                    const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_NATIVE_GAME_TARGET");
                    if (!path) return false;
                    auto* target = std::fopen(path, "r");
                    if (!target) return false;
                    unsigned long long frame = 0;
                    float x = 0, y = 0;
                    const int read = std::fscanf(target, "%llu %f %f",
                        &frame, &x, &y);
                    std::fclose(target);
                    if (read != 3) return false;
                    int originX = 0, originY = 0;
                    SDL_GetWindowPosition(child, &originX, &originY);
                    event.button.windowID = childId;
                    event.button.button = SDL_BUTTON_LEFT;
                    event.button.x = x - originX;
                    event.button.y = y - originY;
                }
                return SDL_PushEvent(&event);
            };
            switch (presented) {
            case 12: return SDL_RaiseWindow(child);
            case 13: return sendGame(SDL_EVENT_MOUSE_BUTTON_DOWN);
            case 14: return sendGame(SDL_EVENT_MOUSE_BUTTON_UP);
            case 23: {
                int width = 0, height = 0;
                return SDL_GetWindowSize(child, &width, &height) &&
                    SDL_SetWindowSize(child, width + 120, height + 60);
            }
            case 27: return SDL_RaiseWindow(child);
            case 28: return sendGame(SDL_EVENT_MOUSE_BUTTON_DOWN);
            case 29: return sendGame(SDL_EVENT_MOUSE_BUTTON_UP);
            case 33: case 34: case 35:
                return sendGame(SDL_EVENT_KEY_DOWN);
            case 42: return sendGame(SDL_EVENT_KEY_UP);
            default: return true;
            }
        }
        if (nativeAutoHide && presented >= 20) {
            constexpr const char* pin =
                "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_PIN_TARGET";
            constexpr const char* action =
                "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_ACTION_TARGET";
            constexpr const char* tab =
                "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_TAB_TARGET";
            switch (presented) {
            case 20: {
                auto* child = childWindow();
                return child && SDL_RaiseWindow(child);
            }
            case 21: return sendChild(SDL_EVENT_MOUSE_MOTION, pin, 0);
            case 22: return sendChild(SDL_EVENT_MOUSE_BUTTON_DOWN, pin, 0);
            case 23: return sendChild(SDL_EVENT_MOUSE_BUTTON_UP, pin, 0);
            case 24: return sendChild(SDL_EVENT_MOUSE_MOTION, action, 0);
            case 25: return sendChild(SDL_EVENT_MOUSE_BUTTON_DOWN, action, 0);
            case 26: return sendChild(SDL_EVENT_MOUSE_BUTTON_UP, action, 0);
            case 27: return motion(700.f, 400.f, 0.f, 0.f);
            case 28: SDL_Delay(500); return true;
            case 29: return sendChild(SDL_EVENT_MOUSE_MOTION, tab, 0);
            case 30: return sendChild(SDL_EVENT_MOUSE_MOTION, tab, 1);
            case 31: return sendChild(SDL_EVENT_MOUSE_BUTTON_DOWN, tab, 1);
            case 32: return sendChild(SDL_EVENT_MOUSE_BUTTON_UP, tab, 1);
            default: return true;
            }
        }
        switch (presented) {
            case 2: {
                auto* main = SDL_GetWindowFromID(id);
                return main && SDL_RaiseWindow(main);
            }
            case 3: return motion(sourceX, sourceY, 0, 0);
            case 4: return button(SDL_EVENT_MOUSE_BUTTON_DOWN, sourceX, sourceY);
            case 5: return nativePanel
                ? motion(600, 450, 380, -80)
                : motion(600, 130, 380, 74);
            case 6: return nativePanel
                ? motion(1310, 230, 710, -220)
                : motion(1000, 230, 400, 100);
            case 7: return motion(nativePanel ? 1430 : 1100, 250, 120, 20);
            case 8: return button(SDL_EVENT_MOUSE_BUTTON_UP,
                                  nativePanel ? 1430 : 1100, 250);
            case 11:
                if (nativeRedock) {
                    auto* child = childWindow();
                    return child && SDL_RaiseWindow(child);
                }
                return true;
            case 12:
                if (nativeClose) {
                    auto* window = childWindow();
                    const auto child = window ? SDL_GetWindowID(window) : 0;
                    if (!child) return false;
                    SDL_Event close{};
                    close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
                    close.window.windowID = child;
                    return SDL_PushEvent(&close);
                }
                if (nativeRedock) {
                    auto* child = childWindow();
                    int width = 0, height = 0;
                    if (!child || !SDL_GetWindowSize(child, &width, &height))
                        return false;
                    SDL_Event event{};
                    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                    event.button.windowID = SDL_GetWindowID(child);
                    event.button.button = SDL_BUTTON_LEFT;
                    event.button.x = width * .5f;
                    event.button.y = height * .5f;
                    return SDL_PushEvent(&event);
                }
                if (dockDrag && std::string_view(dockDrag) == "project_native") {
                    auto* child = childWindow();
                    auto* main = SDL_GetWindowFromID(id);
                    int mainX = 0, mainY = 0;
                    return child && main &&
                        SDL_GetWindowPosition(main, &mainX, &mainY) &&
                        SDL_SetWindowPosition(child, mainX + 120, mainY + 120);
                }
                return true;
            case 13: case 20:
                if (presented == 20 && !nativeRedock) return true;
                if (dockDrag && std::string_view(dockDrag) == "project_native") {
                    auto* child = childWindow();
                    int width = 0, height = 0;
                    return child && SDL_GetWindowSize(child, &width, &height) &&
                        SDL_SetWindowSize(child, width + 80, height + 40);
                }
                if (nativeRedock) {
                    auto* child = childWindow();
                    if (!child) return false;
                    int childX = 0, childY = 0;
                    int mainX = 0, mainY = 0;
                    SDL_GetWindowPosition(child, &childX, &childY);
                    if (auto* main = SDL_GetWindowFromID(id))
                        SDL_GetWindowPosition(main, &mainX, &mainY);
                    SDL_Event event{};
                    event.type = SDL_EVENT_MOUSE_MOTION;
                    event.motion.windowID = SDL_GetWindowID(child);
                    event.motion.x = static_cast<float>(mainX + 700 - childX);
                    event.motion.y = static_cast<float>(mainY + 450 - childY);
                    event.motion.xrel = -700;
                    event.motion.yrel = 200;
                    return SDL_PushEvent(&event);
                }
                return true;
            case 14: case 21:
                return nativeRedock ? motion(320, 575, -380, 125) : true;
            case 15: case 22:
                return nativeRedock
                    ? button(SDL_EVENT_MOUSE_BUTTON_UP, 320, 575) : true;
            case 19:
                if (nativeRedock) {
                    auto* child = childWindow();
                    const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_DOCK_CLICK_TARGET");
                    if (!child || !path) return false;
                    auto* target = std::fopen(path, "r");
                    if (!target) return false;
                    float x = 0, y = 0;
                    const int read = std::fscanf(target, "%f %f", &x, &y);
                    std::fclose(target);
                    if (read != 2) return false;
                    int childX = 0, childY = 0;
                    SDL_GetWindowPosition(child, &childX, &childY);
                    SDL_Event event{};
                    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                    event.button.windowID = SDL_GetWindowID(child);
                    event.button.button = SDL_BUTTON_LEFT;
                    event.button.x = x - childX;
                    event.button.y = y - childY;
                    return SDL_PushEvent(&event);
                }
                return true;
            default: return true;
        }
    }
    const auto* worldCamera = std::getenv("TYE_TEST_STAGE2_WORLD_CAMERA_INPUT");
    if (worldCamera && std::string_view(worldCamera) == "1") {
        const auto id = static_cast<SDL_WindowID>(windowId);
        const auto key = [id](Uint32 type, SDL_Scancode scancode) {
            SDL_Event event{};
            event.type = type;
            event.key.windowID = id;
            event.key.scancode = scancode;
            return SDL_PushEvent(&event);
        };
        const auto button = [id](Uint32 type) {
            SDL_Event event{};
            event.type = type;
            event.button.windowID = id;
            event.button.button = SDL_BUTTON_RIGHT;
            event.button.x = 300.0f;
            event.button.y = 120.0f;
            return SDL_PushEvent(&event);
        };
        switch (presented) {
            case 4: {
                SDL_Event motion{};
                motion.type = SDL_EVENT_MOUSE_MOTION;
                motion.motion.windowID = id;
                motion.motion.x = 312.0f;
                motion.motion.y = 114.0f;
                motion.motion.xrel = 12.0f;
                motion.motion.yrel = -6.0f;
                return button(SDL_EVENT_MOUSE_BUTTON_DOWN) &&
                       key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_W) &&
                       key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_E) &&
                       SDL_PushEvent(&motion);
            }
            case 9:
                return key(SDL_EVENT_KEY_UP, SDL_SCANCODE_W) &&
                       key(SDL_EVENT_KEY_UP, SDL_SCANCODE_E) &&
                       button(SDL_EVENT_MOUSE_BUTTON_UP);
            default: return true;
        }
    }
    const auto* enabled = std::getenv("TYE_TEST_STAGE2_SCRIPTED_INPUT");
    if (!enabled || std::string_view(enabled) != "1") return true;
    const auto id = static_cast<SDL_WindowID>(windowId);
    const auto key = [id](Uint32 type, SDL_Scancode scancode) {
        SDL_Event event{};
        event.type = type;
        event.key.windowID = id;
        event.key.scancode = scancode;
        return SDL_PushEvent(&event);
    };
    switch (presented) {
        case 1: return key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_W);
        case 27: return key(SDL_EVENT_KEY_UP, SDL_SCANCODE_W) &&
                        key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_A);
        case 53: return key(SDL_EVENT_KEY_UP, SDL_SCANCODE_A) &&
                        key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_S);
        case 79: return key(SDL_EVENT_KEY_UP, SDL_SCANCODE_S) &&
                        key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_D);
        case 105: return key(SDL_EVENT_KEY_UP, SDL_SCANCODE_D);
        case 110: return key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_W) &&
                         key(SDL_EVENT_KEY_DOWN, SDL_SCANCODE_LSHIFT);
        case 140: {
            SDL_Event event{};
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.windowID = id;
            event.motion.xrel = 20.0f;
            event.motion.yrel = -4.0f;
            return SDL_PushEvent(&event);
        }
        case 150: return key(SDL_EVENT_KEY_UP, SDL_SCANCODE_W) &&
                         key(SDL_EVENT_KEY_UP, SDL_SCANCODE_LSHIFT);
        default: return true;
    }
}

}  // namespace tye::window

#endif
