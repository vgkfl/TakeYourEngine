#include "WindowService.hpp"
#include "PointerSequenceTestHook.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_metal.h>

#include <pthread.h>
#include <unistd.h>

#include <exception>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <limits>

namespace tye::window {
namespace {

// Never recycle a lease across Window Static generations in this process.
std::atomic<std::uint64_t> NextUiLease{1};
constexpr int UiMinimumWidth = 800;
constexpr int UiMinimumHeight = 600;
constexpr std::uint64_t EditorSceneIdentity = 2;

bool IsWorldWorkspaceWindow(SDL_Window* window) noexcept {
    return window && SDL_GetBooleanProperty(SDL_GetWindowProperties(window),
        UiWorldWorkspaceWindowProperty, false);
}

void TraceWindow(const char* action, SDL_Window* window) noexcept {
    const auto* path = std::getenv("TYE_TEST_STAGE2_SDL_WINDOW_TRACE");
    if (!path || !window) return;
    auto* file = std::fopen(path, "a");
    if (!file) return;
    std::fprintf(file, "%s %u\n", action, SDL_GetWindowID(window));
    std::fclose(file);
}

void TraceStartupFocus(const char* action, SDL_Window* window,
                       bool raised = false) noexcept {
    const auto* path = std::getenv("TYE_TEST_STAGE2_SDL_STARTUP_FOCUS_TRACE");
    if (!path || !window) return;
    if (auto* trace = std::fopen(path, "a")) {
        std::fprintf(trace, "%llu pid=%d %s window=%u raised=%u focused=%u\n",
            static_cast<unsigned long long>(SDL_GetTicks()),
            static_cast<int>(getpid()), action, SDL_GetWindowID(window),
            raised ? 1u : 0u, SDL_GetKeyboardFocus() == window ? 1u : 0u);
        std::fclose(trace);
    }
}

void TraceUiLifetime(const char* action, std::uint64_t lease = 0) noexcept {
    const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_LIFETIME_TRACE");
    if (!path) return;
    auto* file = std::fopen(path, "a");
    if (!file) return;
    if (lease)
        std::fprintf(file, "%s %llu\n", action,
            static_cast<unsigned long long>(lease));
    else
        std::fprintf(file, "%s\n", action);
    std::fclose(file);
}

std::uint32_t KeyFor(SDL_Scancode code) noexcept {
    switch (code) {
        case SDL_SCANCODE_W: return KeyForward;
        case SDL_SCANCODE_S: return KeyBackward;
        case SDL_SCANCODE_A: return KeyLeft;
        case SDL_SCANCODE_D: return KeyRight;
        case SDL_SCANCODE_Q: return KeyDescend;
        case SDL_SCANCODE_E: return KeyAscend;
        case SDL_SCANCODE_LSHIFT:
        case SDL_SCANCODE_RSHIFT: return KeyRun;
        case SDL_SCANCODE_ESCAPE: return KeyEscape;
        default: return 0;
    }
}

bool CopyUiEvent(const SDL_Event& source, WindowUiEvent& output) noexcept {
    switch (source.type) {
        case SDL_EVENT_QUIT:
            output.Kind = UiEventKind::Quit;
            return true;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_MOVED:
        case SDL_EVENT_WINDOW_MOUSE_ENTER:
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            output.WindowId = source.window.windowID;
            output.Kind = source.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED
                ? UiEventKind::Close
                : source.type == SDL_EVENT_WINDOW_FOCUS_GAINED
                    ? UiEventKind::FocusGained
                : source.type == SDL_EVENT_WINDOW_FOCUS_LOST
                    ? UiEventKind::FocusLost
                : source.type == SDL_EVENT_WINDOW_MOVED
                    ? UiEventKind::Moved
                : source.type == SDL_EVENT_WINDOW_MOUSE_ENTER
                    ? UiEventKind::MouseEnter
                : source.type == SDL_EVENT_WINDOW_MOUSE_LEAVE
                    ? UiEventKind::MouseLeave : UiEventKind::Resized;
            output.X = static_cast<float>(source.window.data1);
            output.Y = static_cast<float>(source.window.data2);
            return true;
        case SDL_EVENT_DISPLAY_ORIENTATION:
        case SDL_EVENT_DISPLAY_ADDED:
        case SDL_EVENT_DISPLAY_REMOVED:
        case SDL_EVENT_DISPLAY_MOVED:
        case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
            output.Kind = UiEventKind::DisplayChanged;
            return true;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            output.Kind = source.type == SDL_EVENT_KEY_DOWN
                ? UiEventKind::KeyDown : UiEventKind::KeyUp;
            output.WindowId = source.key.windowID;
            output.Scancode = source.key.scancode;
            output.Keycode = source.key.key;
            output.Modifiers = source.key.mod;
            output.Repeat = source.key.repeat ? 1u : 0u;
            return true;
        case SDL_EVENT_MOUSE_MOTION:
            output.Kind = UiEventKind::MouseMove;
            output.WindowId = source.motion.windowID;
            output.X = source.motion.x;
            output.Y = source.motion.y;
            output.DeltaX = source.motion.xrel;
            output.DeltaY = source.motion.yrel;
            return true;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            output.Kind = source.type == SDL_EVENT_MOUSE_BUTTON_DOWN
                ? UiEventKind::MouseDown : UiEventKind::MouseUp;
            output.WindowId = source.button.windowID;
            output.Button = source.button.button;
            output.X = source.button.x;
            output.Y = source.button.y;
            return true;
        case SDL_EVENT_MOUSE_WHEEL:
            output.Kind = UiEventKind::MouseWheel;
            output.WindowId = source.wheel.windowID;
            output.X = source.wheel.mouse_x;
            output.Y = source.wheel.mouse_y;
            output.DeltaX = source.wheel.direction == SDL_MOUSEWHEEL_FLIPPED
                ? -source.wheel.x : source.wheel.x;
            output.DeltaY = source.wheel.direction == SDL_MOUSEWHEEL_FLIPPED
                ? -source.wheel.y : source.wheel.y;
            return true;
        case SDL_EVENT_TEXT_INPUT: {
            output.Kind = UiEventKind::TextInput;
            output.WindowId = source.text.windowID;
            if (!source.text.text) return true;
            const auto length = std::strlen(source.text.text);
            output.TextBytes = static_cast<std::uint32_t>(std::min(
                length, output.Text.size() - 1));
            std::memcpy(output.Text.data(), source.text.text, output.TextBytes);
            output.TextTruncated = length >= output.Text.size() ? 1u : 0u;
            return true;
        }
        default: return false;
    }
}

void CopyMouseTotals(InputSnapshot& destination, const InputSnapshot& source) noexcept {
    destination.MouseTotalX = source.MouseTotalX;
    destination.MouseTotalY = source.MouseTotalY;
    destination.MouseRightDragTotalX = source.MouseRightDragTotalX;
    destination.MouseRightDragTotalY = source.MouseRightDragTotalY;
}

bool AccumulateMouse(InputSnapshot& snapshot, float deltaX,
                     float deltaY, bool rightDrag) noexcept {
    if (!std::isfinite(deltaX) || !std::isfinite(deltaY)) return false;
    const double totalX = snapshot.MouseTotalX + deltaX;
    const double totalY = snapshot.MouseTotalY + deltaY;
    const double frameX = static_cast<double>(snapshot.MouseDeltaX) + deltaX;
    const double frameY = static_cast<double>(snapshot.MouseDeltaY) + deltaY;
    const double dragX = snapshot.MouseRightDragTotalX +
        (rightDrag ? deltaX : 0.0);
    const double dragY = snapshot.MouseRightDragTotalY +
        (rightDrag ? deltaY : 0.0);
    constexpr double floatMax = std::numeric_limits<float>::max();
    if (!std::isfinite(totalX) || !std::isfinite(totalY) ||
        (totalX == snapshot.MouseTotalX && deltaX != 0) ||
        (totalY == snapshot.MouseTotalY && deltaY != 0) ||
        !std::isfinite(dragX) || !std::isfinite(dragY) ||
        (rightDrag && dragX == snapshot.MouseRightDragTotalX && deltaX != 0) ||
        (rightDrag && dragY == snapshot.MouseRightDragTotalY && deltaY != 0) ||
        !std::isfinite(frameX) || !std::isfinite(frameY) ||
        std::abs(frameX) > floatMax || std::abs(frameY) > floatMax) return false;
    snapshot.MouseTotalX = totalX;
    snapshot.MouseTotalY = totalY;
    snapshot.MouseDeltaX = static_cast<float>(frameX);
    snapshot.MouseDeltaY = static_cast<float>(frameY);
    snapshot.MouseRightDragTotalX = dragX;
    snapshot.MouseRightDragTotalY = dragY;
    return true;
}

}  // namespace

WindowService::WindowService(bool visible) : _visible(visible) {
    if (!pthread_main_np())
        throw std::runtime_error("SDL3 window construction requires the process main thread");
    if (const auto* silent = std::getenv("TYE_SILENT_STARTUP"))
        if (std::strcmp(silent, "1") == 0) _visible = false;
    if (!_visible) {
        // SDL can activate the application during video initialization, before
        // there is a window to hide. Establish the process policy first.
        SDL_SetHintWithPriority(SDL_HINT_MAC_BACKGROUND_APP, "1", SDL_HINT_OVERRIDE);
        SDL_SetHintWithPriority(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0", SDL_HINT_OVERRIDE);
        SDL_SetHintWithPriority(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0", SDL_HINT_OVERRIDE);
    }
    if (!SDL_Init(SDL_INIT_VIDEO))
        throw std::runtime_error(SDL_GetError());
    _sdlReady = true;
    _window = SDL_CreateWindow("Take Your Engine", 1280, 720,
        SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE |
            SDL_WINDOW_HIGH_PIXEL_DENSITY |
            (_visible ? 0u : SDL_WINDOW_HIDDEN));
    if (!_window) {
        const auto message = std::string(SDL_GetError());
        Shutdown();
        throw std::runtime_error(message);
    }
    TraceWindow("open", _window);
    _metalView = SDL_Metal_CreateView(_window);
    if (!_metalView) {
        const auto message = std::string(SDL_GetError());
        Shutdown();
        throw std::runtime_error(message);
    }
    RefreshSize();
}

WindowService::~WindowService() {
    // A wrong-thread object Destroy violates the Host's lifecycle contract.
    // Do not silently leak live SDL objects and then unload this DSO.
    if (!Shutdown()) std::terminate();
}

void WindowService::RefreshSize() noexcept {
    if (_window) {
        SDL_GetWindowSize(_window, &_logicalWidth, &_logicalHeight);
        SDL_GetWindowSizeInPixels(_window, &_snapshot.DrawableWidth,
                                  &_snapshot.DrawableHeight);
    }
    for (auto& view : _additional) {
        if (!view.Window) continue;
        SDL_GetWindowSize(view.Window, &view.LogicalWidth, &view.LogicalHeight);
        SDL_GetWindowSizeInPixels(view.Window,
            &view.Snapshot.DrawableWidth, &view.Snapshot.DrawableHeight);
    }
    for (auto& view : _embedded) {
        if (!view.Native.NativeView || !view.LaidOut) continue;
        LayoutEmbeddedMetalView(view.Native, view.X, view.Y, view.Width,
            view.Height, view.Visible, view.Snapshot.DrawableWidth,
            view.Snapshot.DrawableHeight, true);
    }
}

void WindowService::CloseAdditional(AdditionalWindow& view) noexcept {
    if (view.MetalView) SDL_Metal_DestroyView(view.MetalView);
    if (view.Window) {
        TraceWindow("close", view.Window);
        SDL_DestroyWindow(view.Window);
    }
    view.MetalView = nullptr;
    view.Window = nullptr;
    view.Owner = {};
    view.ViewIdentity = 0;
    view.Snapshot = {};
    view.Keys = view.Buttons = 0;
    view.PointerEvents.ResetRoute();
}

void WindowService::CloseEmbedded(EmbeddedView& view) noexcept {
    if(view.Owner==_active && view.ViewIdentity==GameViewIdentity) {
        _gameTextInputWanted=false;
        WindowUiEvent lost{};lost.Kind=UiEventKind::FocusLost;PushGameUiEvent(lost);
    }
    if (_uiLeaseId && view.Owner == _active && view.ViewIdentity == GameViewIdentity)
        CopyMouseTotals(_snapshot, view.Snapshot);
    DestroyEmbeddedMetalView(view.Native);
    view = {};
}

void WindowService::PushPointer(PointerEventKind kind, std::uint32_t button,
                                float x, float y) noexcept {
    if (_active.Generation == 0) return;
    _pointerEvents.Push(kind, button, x, y);
}

void WindowService::PushUiEvent(const WindowUiEvent& event) noexcept {
    if (_uiEventSequence == std::numeric_limits<std::uint64_t>::max()) return;
    const auto slot = (_uiEventHead + _uiEventCount) % MaxUiEvents;
    if (_uiEventCount == MaxUiEvents)
        _uiEventHead = (_uiEventHead + 1) % MaxUiEvents;
    else
        ++_uiEventCount;
    _uiEvents[slot] = event;
    _uiEvents[slot].Sequence = ++_uiEventSequence;
}
void WindowService::PushGameUiEvent(WindowUiEvent event) noexcept {
    if(_gameUiSequence==UINT64_MAX)return;
    event.Sequence=++_gameUiSequence;
    _gameUiEvents[(_gameUiSequence-1)%MaxUiEvents]=event;
    _gameUiCount=std::min(_gameUiCount+1,MaxUiEvents);
}

bool WindowService::Pump() noexcept {
    if (!pthread_main_np()) return false;
    std::lock_guard lock(_mutex);
    // World producers may queue before this Static command in the same Epoch.
    // TakePresentations owns normal consumption; route/lifecycle transitions
    // explicitly discard requests whose target is being retired.
    if (_stopped || !_window) return false;
    if (_paused) return true;
    _snapshot.MouseDeltaX = 0;
    _snapshot.MouseDeltaY = 0;
    for (auto& view : _additional) {
        if (view.Window && !view.Owner.Generation) CloseAdditional(view);
        view.Snapshot.MouseDeltaX = 0;
        view.Snapshot.MouseDeltaY = 0;
    }
    for (auto& view : _embedded) {
        if (view.Native.NativeView && !view.Owner.Generation) CloseEmbedded(view);
        view.Snapshot.MouseDeltaX = 0;
        view.Snapshot.MouseDeltaY = 0;
    }
    const SDL_WindowID windowId = SDL_GetWindowID(_window);
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if ((event.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
             event.type == SDL_EVENT_WINDOW_FOCUS_LOST) &&
            event.window.windowID == windowId)
            TraceStartupFocus(event.type == SDL_EVENT_WINDOW_FOCUS_GAINED
                ? "focus-gained" : "focus-lost", _window);
        WindowUiEvent uiEvent{};
        if (CopyUiEvent(event, uiEvent) &&
            (!uiEvent.WindowId || uiEvent.WindowId == windowId ||
             std::any_of(_uiViewports.begin(), _uiViewports.end(),
                 [&uiEvent](SDL_Window* viewport) {
                     return viewport && SDL_GetWindowID(viewport) ==
                         uiEvent.WindowId;
                 })))
            PushUiEvent(uiEvent);
        if (event.type == SDL_EVENT_QUIT) {
            RequestExitLocked();
            continue;
        }
        SDL_WindowID source = 0;
        if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
            event.type == SDL_EVENT_WINDOW_FOCUS_LOST)
            source = event.window.windowID;
        else if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
            source = event.key.windowID;
        else if(event.type==SDL_EVENT_TEXT_INPUT)source=event.text.windowID;
        else if (event.type == SDL_EVENT_MOUSE_MOTION)
            source = event.motion.windowID;
        else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                 event.type == SDL_EVENT_MOUSE_BUTTON_UP)
            source = event.button.windowID;
        else if (event.type == SDL_EVENT_MOUSE_WHEEL)
            source = event.wheel.windowID;
        auto* additional = static_cast<AdditionalWindow*>(nullptr);
        if (source && source != windowId)
            for (auto& view : _additional)
                if (view.Window && SDL_GetWindowID(view.Window) == source) {
                    additional = &view;
                    break;
                }
        const bool uiSource = source == windowId ||
            std::any_of(_uiViewports.begin(), _uiViewports.end(),
                [source](SDL_Window* viewport) {
                    return viewport && SDL_GetWindowID(viewport) == source;
                });
        if (!uiSource && !additional) continue;
        if (source != windowId && !additional &&
            event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) continue;
        if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            WindowUiEvent lost{};lost.Kind=UiEventKind::FocusLost;PushGameUiEvent(lost);
            if (uiSource) {
                _keys = _buttons = 0;
                _capturedOwner = {};
                _capturedViewIdentity = 0;
                for (auto& view : _embedded) {
                    if (view.WindowId != source) continue;
                    view.Keys = view.Buttons = 0;
                    view.Focused = false;
                    view.PointerEvents.ResetRoute();
                }
            } else {
                additional->Keys = additional->Buttons = 0;
                additional->PointerEvents.ResetRoute();
            }
            continue;
        }
        auto* embedded = static_cast<EmbeddedView*>(nullptr);
        float pointerX = 0, pointerY = 0;
        const bool pointer = event.type == SDL_EVENT_MOUSE_MOTION ||
            event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
            event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
            event.type == SDL_EVENT_MOUSE_WHEEL;
        if (event.type == SDL_EVENT_MOUSE_MOTION) {
            pointerX = event.motion.x;
            pointerY = event.motion.y;
        } else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                   event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
            pointerX = event.button.x;
            pointerY = event.button.y;
        } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
            pointerX = event.wheel.mouse_x;
            pointerY = event.wheel.mouse_y;
        }
        if (uiSource &&
            event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            EmbeddedView* hit = nullptr;
            for (auto& view : _embedded)
                if (view.Native.NativeView && view.Owner == _active &&
                    view.WindowId == source &&
                    view.Visible && pointerX >= view.X && pointerY >= view.Y &&
                    pointerX < view.X + view.Width &&
                    pointerY < view.Y + view.Height &&
                    (!hit || view.LayoutOrder > hit->LayoutOrder))
                    hit = &view;
            for (auto& view : _embedded)
                if (view.ViewIdentity == GameViewIdentity && view.Focused &&
                    &view != hit) {
                    view.Focused = false;
                    view.Keys = view.Snapshot.Keys = 0;
                    view.Buttons = view.Snapshot.MouseButtons = 0;
                    view.Snapshot.MouseDeltaX = view.Snapshot.MouseDeltaY = 0;
                    view.PointerEvents.ResetRoute();
                    if (_capturedOwner == view.Owner &&
                        _capturedViewIdentity == view.ViewIdentity) {
                        _capturedOwner = {};
                        _capturedViewIdentity = 0;
                    }
                }
        }
        if (!additional && uiSource)
            for (auto& view : _embedded) {
                const bool captured = _capturedOwner == view.Owner &&
                    _capturedViewIdentity == view.ViewIdentity;
                if (!view.Native.NativeView || view.Owner != _active ||
                    view.WindowId != source ||
                    (!view.Visible && !captured)) continue;
                if (pointer) {
                    if (captured)
                        embedded = &view;
                    else if (!_capturedViewIdentity &&
                        pointerX >= view.X && pointerY >= view.Y &&
                        pointerX < view.X + view.Width &&
                        pointerY < view.Y + view.Height &&
                        (!embedded || view.LayoutOrder > embedded->LayoutOrder))
                        embedded = &view;
                } else if (view.Focused) embedded = &view;
            }
        if (embedded && embedded->ViewIdentity == GameViewIdentity &&
            pointer && !embedded->Focused) {
            if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
                for (auto& view : _embedded) {
                    view.Focused = false;
                    view.Keys = view.Snapshot.Keys = 0;
                    view.Buttons = view.Snapshot.MouseButtons = 0;
                    view.Snapshot.MouseDeltaX = view.Snapshot.MouseDeltaY = 0;
                    view.PointerEvents.ResetRoute();
                }
            continue;
        }
        if (_uiLeaseId && uiSource && !embedded &&
            (pointer || event.type == SDL_EVENT_KEY_DOWN ||
             event.type == SDL_EVENT_KEY_UP))
            continue;
        auto& snapshot = additional ? additional->Snapshot :
            embedded ? embedded->Snapshot : _snapshot;
        auto& keys = additional ? additional->Keys :
            embedded ? embedded->Keys : _keys;
        auto& buttons = additional ? additional->Buttons :
            embedded ? embedded->Buttons : _buttons;
        if((embedded && embedded->ViewIdentity==GameViewIdentity) || (!_uiLeaseId && !additional && source==windowId)) {
            WindowUiEvent copied{};
            if(CopyUiEvent(event,copied)) {
                if(embedded && pointer){copied.X-=embedded->X;copied.Y-=embedded->Y;}
                PushGameUiEvent(copied);
            }
        }
        if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            if(source==windowId)RequestExitLocked();else snapshot.QuitRequested=1;
        } else if (event.type == SDL_EVENT_KEY_DOWN ||
                   event.type == SDL_EVENT_KEY_UP) {
            const auto key = KeyFor(event.key.scancode);
            if (event.type == SDL_EVENT_KEY_DOWN) keys |= key;
            else keys &= ~key;
        } else if (event.type == SDL_EVENT_MOUSE_MOTION) {
            if (!AccumulateMouse(snapshot, event.motion.xrel, event.motion.yrel,
                                 (buttons & SDL_BUTTON_MASK(SDL_BUTTON_RIGHT)) != 0))
                return false;
            if (additional)
                additional->PointerEvents.Push(PointerEventKind::Move, 0,
                    event.motion.x, event.motion.y);
            else if (embedded)
                embedded->PointerEvents.Push(PointerEventKind::Move, 0,
                    event.motion.x - embedded->X,
                    event.motion.y - embedded->Y);
            else PushPointer(PointerEventKind::Move, 0,
                event.motion.x, event.motion.y);
        } else if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                    event.type == SDL_EVENT_MOUSE_BUTTON_UP)) {
            const auto button = SDL_BUTTON_MASK(event.button.button);
            if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) buttons |= button;
            else buttons &= ~button;
            if (embedded && event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                std::uint32_t heldKeys = _keys;
                for (const auto& view : _embedded)
                    if (view.WindowId == source) heldKeys |= view.Keys;
                _keys = _snapshot.Keys = 0;
                for (auto& view : _embedded) {
                    if (&view != embedded)
                        view.Keys = view.Snapshot.Keys = 0;
                    view.Focused = &view == embedded;
                }
                if (embedded->ViewIdentity != GameViewIdentity)
                    embedded->Keys |= heldKeys &
                        (KeyForward | KeyBackward | KeyLeft | KeyRight |
                         KeyAscend | KeyDescend | KeyRun);
                _capturedOwner = embedded->Owner;
                _capturedViewIdentity = embedded->ViewIdentity;
            } else if (embedded && event.type == SDL_EVENT_MOUSE_BUTTON_UP &&
                       !buttons) {
                _capturedOwner = {};
                _capturedViewIdentity = 0;
            }
            const auto kind = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN
                ? PointerEventKind::Down : PointerEventKind::Up;
            if (additional)
                additional->PointerEvents.Push(kind, event.button.button,
                    event.button.x, event.button.y);
            else if (embedded)
                embedded->PointerEvents.Push(kind, event.button.button,
                    event.button.x - embedded->X,
                    event.button.y - embedded->Y);
            else PushPointer(kind, event.button.button,
                event.button.x, event.button.y);
        }
    }
    if(!UpdateTextInputLocked())return false;
    _snapshot.Keys = _keys;
    _snapshot.MouseButtons = _buttons;
    RefreshSize();
    ++_snapshot.Sequence;
    // Pure Editor/Hub windows have no World presentation to clock the existing
    // native input fixture. Opt in explicitly; ordinary pumps perform no I/O.
    if (std::getenv("TYE_TEST_WINDOW_POINTER_PUMP") &&
        !PushPointerSequenceForTest(_snapshot.Sequence, SDL_GetWindowID(_window))) return false;
    for (auto& view : _additional)
        if (view.Window) {
            view.Snapshot.Keys = view.Keys;
            view.Snapshot.MouseButtons = view.Buttons;
            ++view.Snapshot.Sequence;
        }
    for (auto& view : _embedded)
        if (view.Native.NativeView) {
            view.Snapshot.Keys = view.Keys;
            view.Snapshot.MouseButtons = view.Buttons;
            ++view.Snapshot.Sequence;
            if (_uiLeaseId && view.Owner == _active && view.ViewIdentity == GameViewIdentity)
                CopyMouseTotals(_snapshot, view.Snapshot);
        }
    // PumpEvents runs only after Host startup has assembled and bound the
    // graph. Activate this main window once, rather than during construction
    // or on every frame (which would steal focus back from other windows).
    if (_startupRaisePending) {
        _startupRaisePending = false;
        if (_visible && !_snapshot.QuitRequested) {
            const bool raised = SDL_RaiseWindow(_window);
            if (!raised)
                SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                            "Could not activate the project window: %s", SDL_GetError());
            TraceStartupFocus("raise", _window, raised);
        }
    }
    return true;
}

bool WindowService::Pause(bool paused) noexcept {
    std::lock_guard lock(_mutex);
    if (_stopped || (paused && _uiLeaseId)) return false;
    _paused = paused;
    if (paused) _presentations = {};
    return true;
}

bool WindowService::BeginQuiesce() noexcept {
    std::lock_guard lock(_mutex);
    if (_stopped) return false;
    _paused = true;
    _presentations = {};
    return true;
}

bool WindowService::EnsureActive(WorldKey world) noexcept {
    if (world.Generation == 0) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused) return false;
    if (_active.Generation == 0) return ActivateLocked(world);
    return std::any_of(_worlds.begin(), _worlds.end(),
        [world](const auto& entry) { return entry.Key == world; });
}

bool WindowService::ActivateLocked(WorldKey world) noexcept {
    auto incoming = std::find_if(_worlds.begin(), _worlds.end(),
        [world](const auto& entry) { return entry.Key == world; });
    if (incoming == _worlds.end()) return false;
    if (_active != world) {
        _gameUiRouteStart=_gameUiSequence;_gameUiCount=0;_gameTextInputWanted=false;_gameTextOwner={};
        auto outgoing = std::find_if(_worlds.begin(), _worlds.end(),
            [this](const auto& entry) { return entry.Key == _active; });
        if (outgoing != _worlds.end()) {
            outgoing->MouseTotalX = _snapshot.MouseTotalX;
            outgoing->MouseTotalY = _snapshot.MouseTotalY;
            outgoing->MouseRightDragTotalX = _snapshot.MouseRightDragTotalX;
            outgoing->MouseRightDragTotalY = _snapshot.MouseRightDragTotalY;
        }
        _active = world;
        _snapshot.MouseTotalX = incoming->MouseTotalX;
        _snapshot.MouseTotalY = incoming->MouseTotalY;
        _snapshot.MouseRightDragTotalX = incoming->MouseRightDragTotalX;
        _snapshot.MouseRightDragTotalY = incoming->MouseRightDragTotalY;
        _keys = _buttons = 0;
        _snapshot.Keys = _snapshot.MouseButtons = 0;
        _snapshot.MouseDeltaX = _snapshot.MouseDeltaY = 0;
        _capturedOwner = {};
        _capturedViewIdentity = 0;
        for (auto& view : _additional) {
            view.Keys = view.Buttons = 0;
            view.Snapshot.Keys = view.Snapshot.MouseButtons = 0;
            view.Snapshot.MouseDeltaX = view.Snapshot.MouseDeltaY = 0;
            view.PointerEvents.ResetRoute();
        }
        for (auto& view : _embedded) {
            view.Keys = view.Buttons = 0;
            view.Snapshot.Keys = view.Snapshot.MouseButtons = 0;
            view.Snapshot.MouseDeltaX = view.Snapshot.MouseDeltaY = 0;
            view.PointerEvents.ResetRoute();
            if (view.Owner == world && view.ViewIdentity == GameViewIdentity) {
                CopyMouseTotals(view.Snapshot, _snapshot);
                view.Snapshot.Sequence = _snapshot.Sequence;
            }
        }
        _pointerEvents.ResetRoute();
        _presentations = {};
    }
    return true;
}

bool WindowService::Activate(WorldKey world) noexcept {
    if (world.Generation == 0) return false;
    std::lock_guard lock(_mutex);
    return !_stopped && !_paused && ActivateLocked(world);
}

bool WindowService::SelectUiWorld(std::uint64_t leaseId, WorldKey world) noexcept {
    if (!pthread_main_np() || !leaseId || !world.Generation) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _uiLeaseId != leaseId ||
        std::none_of(_worlds.begin(), _worlds.end(),
            [world](const auto& entry) { return entry.Key == world; })) return false;
    if (_active != world) {
        // Document windows retain their last scene while another World has input.
        // A scene in the shared host and the Game target follow the active route.
        for (auto& view : _embedded) {
            if (!view.Native.NativeView) continue;
            if (view.ViewIdentity != EditorSceneIdentity || !IsWorldWorkspaceWindow(
                    SDL_GetWindowFromID(static_cast<SDL_WindowID>(view.WindowId)))) CloseEmbedded(view);
            else view.Focused = false;
        }
    }
    return ActivateLocked(world);
}

bool WindowService::RegisterWorld(WorldKey world) noexcept {
    if (!world.Generation) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused) return false;
    auto found = std::find_if(_worlds.begin(), _worlds.end(),
        [world](const auto& entry) { return entry.Key == world; });
    if (found != _worlds.end()) {
        if (found->References == std::numeric_limits<std::uint32_t>::max())
            return false;
        ++found->References;
    } else {
        try {
            _worlds.push_back({world, 1});
        } catch (...) { return false; }
    }
    if (!_active.Generation) return ActivateLocked(world);
    return true;
}

bool WindowService::UnregisterWorld(WorldKey world) noexcept {
    std::lock_guard lock(_mutex);
    auto found = std::find_if(_worlds.begin(), _worlds.end(),
        [world](const auto& entry) { return entry.Key == world; });
    if (found == _worlds.end()) return false;
    if (--found->References == 0) {
        _worlds.erase(found);
        ForgetLocked(world);
    }
    return true;
}

std::vector<WorldKey> WindowService::BoundWorlds() const {
    std::lock_guard lock(_mutex);
    std::vector<WorldKey> worlds;
    worlds.reserve(_worlds.size());
    for (const auto& entry : _worlds) worlds.push_back(entry.Key);
    return worlds;
}

void WindowService::RemovePresentations(WorldKey world,
                                        std::uint64_t viewIdentity) noexcept {
    std::uint32_t remaining = 0;
    for (std::uint32_t i = 0; i < _presentations.Count; ++i) {
        const auto& request = _presentations.Requests[i];
        if (request.Owner == world &&
            (!viewIdentity || request.ViewIdentity == viewIdentity)) continue;
        _presentations.Requests[remaining++] = request;
    }
    for (std::uint32_t i = remaining; i < _presentations.Count; ++i)
        _presentations.Requests[i] = {};
    _presentations.Count = remaining;
}

void WindowService::ForgetLocked(WorldKey world) noexcept {
    RemovePresentations(world, 0);
    if (_active == world) {
        _gameTextInputWanted=false;_gameTextOwner={};_gameUiRouteStart=_gameUiSequence;_gameUiCount=0;
        _active = {};
        _keys = _buttons = 0;
        _snapshot.Keys = _snapshot.MouseButtons = 0;
        _snapshot.MouseDeltaX = _snapshot.MouseDeltaY = 0;
        _snapshot.MouseTotalX = _snapshot.MouseTotalY = 0;
        _snapshot.MouseRightDragTotalX =
            _snapshot.MouseRightDragTotalY = 0;
        _capturedOwner = {};
        _capturedViewIdentity = 0;
        _pointerEvents.ResetRoute();
    }
    for (auto& view : _additional)
        if (view.Owner == world) view.Owner = {};
    for (auto& view : _embedded)
        if (view.Owner == world) view.Owner = {};
    if (_capturedOwner == world) {
        _capturedOwner = {};
        _capturedViewIdentity = 0;
    }
}

void WindowService::Forget(WorldKey world) noexcept {
    std::lock_guard lock(_mutex);
    _worlds.erase(std::remove_if(_worlds.begin(), _worlds.end(),
        [world](const auto& entry) { return entry.Key == world; }), _worlds.end());
    ForgetLocked(world);
}

bool WindowService::QueuePresentation(WorldKey world, std::uint64_t viewIdentity,
                                      PresentationAction action, const void* source,
                                      std::uint32_t bytes) noexcept {
    if (!pthread_main_np() || !world.Generation || !viewIdentity ||
        !source || !bytes || bytes > _presentations.Requests[0].Source.size() ||
        (action != PresentationAction::Present &&
         action != PresentationAction::Close)) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _active != world) return false;
    if (std::none_of(_worlds.begin(), _worlds.end(),
            [world](const auto& entry) { return entry.Key == world; }))
        return false;
    const bool exists = viewIdentity == GameViewIdentity
        ? _window && _metalView
        : std::any_of(_additional.begin(), _additional.end(),
            [world, viewIdentity](const auto& view) {
                return view.Window && view.MetalView &&
                       view.Owner == world && view.ViewIdentity == viewIdentity;
            });
    const bool embedded = std::any_of(_embedded.begin(), _embedded.end(),
        [world, viewIdentity](const auto& view) {
            return view.Native.NativeView && view.Owner == world &&
                   view.ViewIdentity == viewIdentity;
        });
    if (action == PresentationAction::Close &&
        viewIdentity == GameViewIdentity && !embedded) return false;
    if (!exists && !embedded) return false;
    PresentationRequest request{world, viewIdentity, action};
    std::memcpy(request.Source.data(), source, bytes);
    request.SourceBytes = bytes;
    auto& requests = _presentations.Requests;
    const auto end = requests.begin() + _presentations.Count;
    const auto existing = std::find_if(requests.begin(), end, [&](const auto& queued) {
        return queued.Owner == world && queued.ViewIdentity == viewIdentity;
    });
    if (existing != end) {
        if (!existing->DeferredSurface) return false;
        *existing = request;
        return true;
    }
    if (end == requests.end()) return false;
    requests[_presentations.Count++] = request;
    return true;
}

void WindowService::DeferPresentation(const PresentationRequest& request,
                                      std::uint64_t surface) noexcept {
    if (!pthread_main_np() || !surface || request.Action != PresentationAction::Present)
        return;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || !_uiLeaseId || _active != request.Owner) return;
    if (std::none_of(_embedded.begin(), _embedded.end(), [&](const auto& view) {
        return view.Native.NativeView && view.Owner == request.Owner &&
               view.ViewIdentity == request.ViewIdentity && view.SurfaceIdentity == surface;
    })) return;
    const auto end = _presentations.Requests.begin() + _presentations.Count;
    if (end == _presentations.Requests.end()) return;
    // Any fresh request or close already in the queue takes precedence.
    if (std::any_of(_presentations.Requests.begin(), end, [&](const auto& queued) {
        return queued.Owner == request.Owner && queued.ViewIdentity == request.ViewIdentity;
    })) return;
    auto& queued = _presentations.Requests[_presentations.Count++];
    queued = request;
    queued.DeferredSurface = surface;
    queued.Background = false;
}

PresentationRequestBatch WindowService::TakePresentations() noexcept {
    if (!pthread_main_np()) return {};
    std::lock_guard lock(_mutex);
    if (_stopped || _paused) return {};
    auto requests = _presentations;
    _presentations = {};
    if (!_uiLeaseId || requests.Count < 2) return requests;
    const auto begin = requests.Requests.begin();
    const auto end = begin + requests.Count;
    if (std::any_of(begin, end, [](const auto& request) {
        return request.Action == PresentationAction::Close;
    })) return requests;

    auto foreground = end;
    bool foregroundFocused = false;
    for (auto request = begin; request != end; ++request) {
        const auto view = std::find_if(_embedded.begin(), _embedded.end(), [&](const auto& embedded) {
            return embedded.Native.NativeView && embedded.Owner == request->Owner &&
                   embedded.ViewIdentity == request->ViewIdentity && embedded.LaidOut &&
                   embedded.Visible && embedded.Snapshot.DrawableWidth > 0 &&
                   embedded.Snapshot.DrawableHeight > 0 &&
                   (!request->DeferredSurface || request->DeferredSurface == embedded.SurfaceIdentity);
        });
        if (view == _embedded.end()) continue;
        request->Background = true;
        if (foreground == end || (!foregroundFocused &&
            (view->Focused || request->ViewIdentity == GameViewIdentity))) {
            foreground = request;
            foregroundFocused = view->Focused;
        }
    }
    if (foreground != end) {
        foreground->Background = false;
        std::rotate(begin, foreground, foreground + 1);
    }
    return requests;
}

bool WindowService::Read(WorldKey world, InputSnapshot& output) const noexcept {
    return ReadView(world, GameViewIdentity, output);
}

bool WindowService::ExitRequested() const noexcept {
    std::lock_guard lock(_mutex);
    return _snapshot.QuitRequested != 0;
}
void WindowService::ConfirmExitLocked()noexcept{
    _snapshot.QuitRequested=1;_exitRequest=0;
    for(auto& view:_additional)if(view.Window)view.Snapshot.QuitRequested=1;
    for(auto& view:_embedded)if(view.Native.NativeView)view.Snapshot.QuitRequested=1;
}
void WindowService::RequestExitLocked()noexcept{
    if(_snapshot.QuitRequested || _exitRequest)return;
    if(!_uiLeaseId){ConfirmExitLocked();return;}
    if(!_nextExitRequest)return;
    _exitRequest=_nextExitRequest;
    _nextExitRequest=_nextExitRequest==UINT64_MAX?0:_nextExitRequest+1;
}
bool WindowService::ReadExitRequest(std::uint64_t lease,std::uint64_t& request)const noexcept{
    if(!pthread_main_np() || !lease)return false;
    std::lock_guard lock(_mutex);
    if(_stopped || lease!=_uiLeaseId)return false;
    request=_exitRequest;return true;
}
bool WindowService::ResolveExitRequest(std::uint64_t lease,std::uint64_t request,bool confirm)noexcept{
    if(!pthread_main_np() || !lease || !request)return false;
    std::lock_guard lock(_mutex);
    if(_stopped || lease!=_uiLeaseId || request!=_exitRequest)return false;
    if(confirm)ConfirmExitLocked();else _exitRequest=0;
    return true;
}

PointerReadResult WindowService::ReadPointerEvents(
    WorldKey world, std::uint64_t after, PointerEvent* output,
    std::uint32_t capacity, PointerBatchInfo* info) const noexcept {
    if (!info || (capacity && !output)) return PointerReadResult::Invalid;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _active != world)
        return PointerReadResult::Inactive;
    for (const auto& view : _embedded)
        if (_uiLeaseId && view.Native.NativeView && view.Owner == world &&
            view.ViewIdentity == GameViewIdentity)
            return view.PointerEvents.Read(after, output, capacity, info,
                static_cast<std::int32_t>(view.Width),
                static_cast<std::int32_t>(view.Height));
    return _pointerEvents.Read(after, output, capacity, info,
                               _logicalWidth, _logicalHeight);
}

bool WindowService::ReadTarget(WorldKey world,
                               PresentationTarget& output) const noexcept {
    return ReadViewTarget(world, GameViewIdentity, output);
}

PointerReadResult WindowService::ReadGameUiEvents(WorldKey world,std::uint64_t after,WindowUiEvent* out,
    std::uint32_t capacity,PointerBatchInfo* info,std::uint32_t* focused) const noexcept {
    if(!pthread_main_np() || !info || !focused || (capacity && !out))return PointerReadResult::Invalid;
    std::lock_guard lock(_mutex);
    if(_stopped || _paused || _active!=world)return PointerReadResult::Inactive;
    PointerBatchInfo batch{};batch.LatestSequence=_gameUiSequence;
    batch.ViewportWidth=_logicalWidth;batch.ViewportHeight=_logicalHeight;
    std::uint32_t focus=_uiLeaseId?0:1;
    for(const auto& v:_embedded)if(v.Native.NativeView && v.Owner==world && v.ViewIdentity==GameViewIdentity) {
        batch.ViewportWidth=v.Width;batch.ViewportHeight=v.Height;focus=v.Focused && v.Visible;
    }
    if(after>_gameUiSequence)return PointerReadResult::Invalid;
    const auto cursor=after?after:_gameUiRouteStart;
    const auto oldest=_gameUiSequence-_gameUiCount;
    if(cursor<_gameUiRouteStart || cursor<oldest || _gameUiSequence==UINT64_MAX) {
        *info=batch;*focused=focus;return PointerReadResult::Overrun;
    }
    batch.EventCount=static_cast<std::uint32_t>(_gameUiSequence-cursor);
    *info=batch;*focused=focus;
    if(batch.EventCount>capacity)return PointerReadResult::Full;
    for(std::uint32_t i=0;i<batch.EventCount;++i)out[i]=_gameUiEvents[(cursor+i)%MaxUiEvents];
    return PointerReadResult::Ok;
}
bool WindowService::SetGameTextInput(WorldKey world,bool enabled) noexcept {
    if(!pthread_main_np())return false;
    std::lock_guard lock(_mutex);
    if(_stopped || _active!=world || (_paused && enabled))return false;
    _gameTextInputWanted=enabled;_gameTextOwner=world;return UpdateTextInputLocked();
}

bool WindowService::OpenView(WorldKey world, std::uint64_t viewIdentity,
                             const char* title, std::uint32_t titleBytes,
                             std::uint32_t width, std::uint32_t height) noexcept {
    if (!pthread_main_np() || !world.Generation ||
        viewIdentity <= GameViewIdentity || !title || !titleBytes || titleBytes > 128 ||
        std::memchr(title, '\0', titleBytes) || !width || !height ||
        width > 8192 || height > 8192) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _active != world) return false;
    if (std::any_of(_embedded.begin(), _embedded.end(),
            [viewIdentity](const auto& view) {
                return view.Native.NativeView && view.ViewIdentity == viewIdentity;
            })) return false;
    for (auto& view : _additional) {
        if (view.Window && !view.Owner.Generation) CloseAdditional(view);
        if (view.Window && view.ViewIdentity == viewIdentity)
            return view.Owner == world;
    }
    auto slot = std::find_if(_additional.begin(), _additional.end(),
        [](const auto& view) { return !view.Window; });
    if (slot == _additional.end()) return false;
    try {
        const std::string name(title, titleBytes);
        auto* window = SDL_CreateWindow(name.c_str(), static_cast<int>(width),
            static_cast<int>(height), SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE |
                SDL_WINDOW_HIGH_PIXEL_DENSITY |
                (_visible ? 0u : SDL_WINDOW_HIDDEN));
        if (!window) return false;
        TraceWindow("open", window);
        auto* metalView = SDL_Metal_CreateView(window);
        if (!metalView) {
            TraceWindow("close", window);
            SDL_DestroyWindow(window);
            return false;
        }
        slot->Owner = world;
        slot->ViewIdentity = viewIdentity;
        slot->Window = window;
        slot->MetalView = metalView;
        slot->Snapshot.Sequence = _snapshot.Sequence;
        SDL_GetWindowSize(window, &slot->LogicalWidth, &slot->LogicalHeight);
        SDL_GetWindowSizeInPixels(window, &slot->Snapshot.DrawableWidth,
                                  &slot->Snapshot.DrawableHeight);
        slot->PointerEvents.ResetRoute();
        return true;
    } catch (...) { return false; }
}

bool WindowService::OpenEmbeddedView(WorldKey world,
                                     std::uint64_t viewIdentity) noexcept {
    if (!pthread_main_np() || !world.Generation || !viewIdentity) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _active != world || !_window ||
        std::none_of(_worlds.begin(), _worlds.end(),
            [world](const auto& entry) { return entry.Key == world; })) return false;
    // World Quiesce can retire its route after the last Static event pump.
    // Reuse the original native cleanup here on ProcessMain so the next
    // producer is not blocked by an orphaned target's old view identity.
    for(auto& view:_additional)if(view.Window && !view.Owner.Generation)CloseAdditional(view);
    for(auto& view:_embedded)if(view.Native.NativeView && !view.Owner.Generation)CloseEmbedded(view);
    for (const auto& view : _additional)
        if (view.Window && view.ViewIdentity == viewIdentity) return false;
    for (const auto& view : _embedded)
        if (view.Native.NativeView && view.ViewIdentity == viewIdentity && view.Owner == world)
            return true;
    if (std::any_of(_embedded.begin(), _embedded.end(),
            [viewIdentity](const auto& view) {
                return view.Native.NativeView && view.ViewIdentity == viewIdentity &&
                    (viewIdentity != EditorSceneIdentity || !IsWorldWorkspaceWindow(
                        SDL_GetWindowFromID(static_cast<SDL_WindowID>(view.WindowId))));
            })) return false;
    auto slot = std::find_if(_embedded.begin(), _embedded.end(),
        [](const auto& view) { return !view.Native.NativeView; });
    if (slot == _embedded.end() || !_nextEmbeddedIdentity ||
        _nextEmbeddedIdentity >= (std::uint64_t{1} << 63)) return false;
    EmbeddedMetalView native{};
    if (!CreateEmbeddedMetalView(_window, native)) return false;
    slot->Owner = world;
    slot->ViewIdentity = viewIdentity;
    slot->SurfaceIdentity = (std::uint64_t{1} << 63) | _nextEmbeddedIdentity++;
    slot->WindowId = SDL_GetWindowID(_window);
    slot->Native = native;
    slot->Snapshot.Sequence = _snapshot.Sequence;
    if (viewIdentity == GameViewIdentity) CopyMouseTotals(slot->Snapshot, _snapshot);
    return true;
}

bool WindowService::SetPanelLayout(WorldKey world, std::uint64_t viewIdentity,
                                   std::int32_t x, std::int32_t y,
                                   std::uint32_t width, std::uint32_t height,
                                   bool visible, bool focused,
                                   std::uint64_t windowId) noexcept {
    if (!pthread_main_np() || x < 0 || y < 0 || !width || !height ||
        width > 8192 || height > 8192 ||
        (focused && !visible)) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || !_uiLeaseId || _active != world || !_window)
        return false;
    SDL_Window* target = _window;
    if (windowId && windowId != SDL_GetWindowID(_window)) {
        const auto slot = std::find_if(_uiViewports.begin(), _uiViewports.end(),
            [windowId](SDL_Window* candidate) {
                return candidate && SDL_GetWindowID(candidate) == windowId;
            });
        if (slot == _uiViewports.end()) return false;
        target = *slot;
    }
    int logicalWidth = 0, logicalHeight = 0;
    if (!SDL_GetWindowSize(target, &logicalWidth, &logicalHeight) ||
        std::uint64_t{static_cast<std::uint32_t>(x)} + width >
            static_cast<std::uint32_t>(logicalWidth) ||
        std::uint64_t{static_cast<std::uint32_t>(y)} + height >
            static_cast<std::uint32_t>(logicalHeight)) return false;
    auto found = std::find_if(_embedded.begin(), _embedded.end(),
        [world, viewIdentity](const auto& view) {
            return view.Native.NativeView && view.Owner == world &&
                   view.ViewIdentity == viewIdentity;
        });
    if (found == _embedded.end()) return false;
    if (_nextLayoutOrder == std::numeric_limits<std::uint64_t>::max())
        return false;
    if (found->WindowId != SDL_GetWindowID(target)) {
        if (!MoveEmbeddedMetalView(found->Native, target, IsWorldWorkspaceWindow(target))) return false;
        found->WindowId = SDL_GetWindowID(target);
        found->Keys = found->Snapshot.Keys = 0;
        found->Buttons = found->Snapshot.MouseButtons = 0;
        found->PointerEvents.ResetRoute();
        if (_capturedOwner == world && _capturedViewIdentity == viewIdentity) {
            _capturedOwner = {};
            _capturedViewIdentity = 0;
        }
    }
    if (visible && viewIdentity == EditorSceneIdentity && IsWorldWorkspaceWindow(target)) {
        // The author and Play Worlds can use the same document window.
        // Their scene layers may both exist, but only one may be visible there.
        for (auto& view : _embedded) {
            if (&view == &*found || !view.Native.NativeView || !view.Visible ||
                view.ViewIdentity != viewIdentity || view.WindowId != found->WindowId) continue;
            std::int32_t oldWidth = 0, oldHeight = 0;
            if (!LayoutEmbeddedMetalView(view.Native, view.X, view.Y,
                    view.Width, view.Height, false, oldWidth, oldHeight)) return false;
            view.Visible = view.Focused = false;
        }
    }
    std::int32_t pixelWidth = 0, pixelHeight = 0;
    if (!LayoutEmbeddedMetalView(found->Native, x, y, width, height,
                                 visible, pixelWidth, pixelHeight)) return false;
    if (focused)
        for (auto& view : _embedded) {
            if (&view != &*found) {
                view.Keys = view.Snapshot.Keys = 0;
                view.Buttons = view.Snapshot.MouseButtons = 0;
                view.Snapshot.MouseDeltaX = view.Snapshot.MouseDeltaY = 0;
                view.PointerEvents.ResetRoute();
                if (_capturedOwner == view.Owner &&
                    _capturedViewIdentity == view.ViewIdentity) {
                    _capturedOwner = {};
                    _capturedViewIdentity = 0;
                }
            }
            view.Focused = false;
        }
    found->X = x;
    found->Y = y;
    found->Width = width;
    found->Height = height;
    found->LayoutOrder = ++_nextLayoutOrder;
    found->LaidOut = true;
    if(found->ViewIdentity==GameViewIdentity && found->Focused && (!focused || !visible)) {
        WindowUiEvent lost{};lost.Kind=UiEventKind::FocusLost;PushGameUiEvent(lost);
    }
    found->Visible = visible;
    found->Focused = focused;
    if (!focused) {
        found->Keys = found->Snapshot.Keys = 0;
        found->Buttons = found->Snapshot.MouseButtons = 0;
        found->Snapshot.MouseDeltaX = found->Snapshot.MouseDeltaY = 0;
        found->PointerEvents.ResetRoute();
    }
    if ((!visible || !focused) && _capturedOwner == world &&
        _capturedViewIdentity == viewIdentity) {
        _capturedOwner = {};
        _capturedViewIdentity = 0;
    }
    found->Snapshot.DrawableWidth = pixelWidth;
    found->Snapshot.DrawableHeight = pixelHeight;
    return true;
}

bool WindowService::ReadView(WorldKey world, std::uint64_t viewIdentity,
                              InputSnapshot& output) const noexcept {
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _active != world) return false;
    for (const auto& view : _embedded)
        if ((_uiLeaseId || viewIdentity != GameViewIdentity) &&
            view.Native.NativeView && view.Owner == world &&
            view.ViewIdentity == viewIdentity) {
            output = view.Snapshot;
            return true;
        }
    if (viewIdentity == GameViewIdentity) {
        if (_uiLeaseId) {
            output = InputSnapshot{};
            // The game input stream keeps its cursor across standalone,
            // embedded and temporarily absent surfaces in this World.
            CopyMouseTotals(output, _snapshot);
            output.Sequence = _snapshot.Sequence;
            output.QuitRequested = _snapshot.QuitRequested;
            return true;
        }
        output = _snapshot;
        return true;
    }
    for (const auto& view : _additional)
        if (view.Window && view.Owner == world && view.ViewIdentity == viewIdentity) {
            output = view.Snapshot;
            return true;
        }
    return false;
}

bool WindowService::ReadActiveTarget(PresentationTarget& output) const noexcept {
    if (!pthread_main_np()) return false;
    WorldKey world;
    {
        std::lock_guard lock(_mutex);
        world = _active;
    }
    return ReadTarget(world, output);
}

bool WindowService::ReadViewTarget(WorldKey world, std::uint64_t viewIdentity,
                                    PresentationTarget& output) const noexcept {
    if (!pthread_main_np()) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _active != world) return false;
    for (const auto& view : _embedded)
        if ((_uiLeaseId || viewIdentity != GameViewIdentity) &&
            view.Native.NativeView && view.Owner == world &&
            view.ViewIdentity == viewIdentity) {
            output = PresentationTarget{
                .NativeSurface = view.LaidOut && view.Visible
                    ? view.Native.NativeLayer : nullptr,
                .WindowId = view.WindowId,
                .SurfaceIdentity = view.SurfaceIdentity,
                .DrawableWidth = view.LaidOut && view.Visible
                    ? view.Snapshot.DrawableWidth : 0,
                .DrawableHeight = view.LaidOut && view.Visible
                    ? view.Snapshot.DrawableHeight : 0,
                .Sequence = view.Snapshot.Sequence,
                .Visible = view.LaidOut && view.Visible ? 1u : 0u,
            };
            return true;
        }
    if (viewIdentity == GameViewIdentity) {
        if (_uiLeaseId) return false;
        if (!_metalView || !_window) return false;
        output = PresentationTarget{
            .NativeSurface = SDL_Metal_GetLayer(_metalView),
            .WindowId = SDL_GetWindowID(_window),
            .SurfaceIdentity = SDL_GetWindowID(_window),
            .DrawableWidth = _snapshot.DrawableWidth,
            .DrawableHeight = _snapshot.DrawableHeight,
            .Sequence = _snapshot.Sequence,
        };
        return output.NativeSurface != nullptr;
    }
    for (const auto& view : _additional)
        if (view.Window && view.Owner == world && view.ViewIdentity == viewIdentity) {
            output = PresentationTarget{
                .NativeSurface = SDL_Metal_GetLayer(view.MetalView),
                .WindowId = SDL_GetWindowID(view.Window),
                .SurfaceIdentity = SDL_GetWindowID(view.Window),
                .DrawableWidth = view.Snapshot.DrawableWidth,
                .DrawableHeight = view.Snapshot.DrawableHeight,
                .Sequence = view.Snapshot.Sequence,
            };
            return output.NativeSurface != nullptr;
        }
    return false;
}

bool WindowService::CloseView(WorldKey world, std::uint64_t viewIdentity) noexcept {
    if (!pthread_main_np()) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused) return false;
    for (auto& view : _embedded)
        if (view.Native.NativeView && view.Owner == world &&
            view.ViewIdentity == viewIdentity) {
            RemovePresentations(world, viewIdentity);
            if (_capturedOwner == world &&
                _capturedViewIdentity == viewIdentity) {
                _capturedOwner = {};
                _capturedViewIdentity = 0;
            }
            CloseEmbedded(view);
            return true;
        }
    if (viewIdentity == GameViewIdentity) return false;
    for (auto& view : _additional)
        if (view.Window && view.Owner == world && view.ViewIdentity == viewIdentity) {
            RemovePresentations(world, viewIdentity);
            CloseAdditional(view);
            return true;
        }
    return false;
}

bool WindowService::BorrowMainWindow(void*& window,
                                     std::uint64_t& windowId) const noexcept {
    window = nullptr;
    windowId = 0;
    if (!pthread_main_np()) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || !_window || !_uiLeaseId) return false;
    window = _window;
    windowId = SDL_GetWindowID(_window);
    return windowId != 0;
}

bool WindowService::AttachUi(void*& window, std::uint64_t& windowId,
                             std::uint64_t& leaseId) noexcept {
    window = nullptr;
    windowId = leaseId = 0;
    if (!pthread_main_np()) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || !_window || _uiLeaseId) return false;
    const auto id = SDL_GetWindowID(_window);
    if (!id) return false;
    auto next = NextUiLease.load(std::memory_order_relaxed);
    while (next != std::numeric_limits<std::uint64_t>::max() &&
           !NextUiLease.compare_exchange_weak(next, next + 1,
               std::memory_order_relaxed)) {}
    if (!next || next == std::numeric_limits<std::uint64_t>::max()) return false;
    int priorWidth = 0, priorHeight = 0;
    if (!SDL_GetWindowMinimumSize(_window, &priorWidth, &priorHeight))
        return false;
    const int minimumWidth = std::max(priorWidth, UiMinimumWidth);
    const int minimumHeight = std::max(priorHeight, UiMinimumHeight);
    if (!SDL_SetWindowMinimumSize(_window, minimumWidth, minimumHeight))
        return false;
    int actualWidth = 0, actualHeight = 0;
    if (!SDL_GetWindowSize(_window, &actualWidth, &actualHeight) ||
        ((actualWidth < minimumWidth || actualHeight < minimumHeight) &&
         !SDL_SetWindowSize(_window, std::max(actualWidth, minimumWidth),
                            std::max(actualHeight, minimumHeight))) ||
        !SDL_GetWindowSize(_window, &actualWidth, &actualHeight) ||
        actualWidth < minimumWidth || actualHeight < minimumHeight) {
        SDL_SetWindowMinimumSize(_window, priorWidth, priorHeight);
        return false;
    }
    _minimumBeforeUiWidth = priorWidth;
    _minimumBeforeUiHeight = priorHeight;
    _uiMinimumWidth = minimumWidth;
    _uiMinimumHeight = minimumHeight;
    RefreshSize();
    if (!SetRootMetalViewVisible(_metalView, false)) {
        SDL_SetWindowMinimumSize(_window, priorWidth, priorHeight);
        _minimumBeforeUiWidth = _minimumBeforeUiHeight = 0;
        _uiMinimumWidth = _uiMinimumHeight = 0;
        return false;
    }
    RemovePresentations(_active, GameViewIdentity);
    for (auto& view : _embedded)
        if (view.Native.NativeView && view.Owner == _active && view.ViewIdentity == GameViewIdentity) {
            CopyMouseTotals(view.Snapshot, _snapshot);
            view.Snapshot.Sequence = _snapshot.Sequence;
        }
    _keys = _snapshot.Keys = 0;
    _buttons = _snapshot.MouseButtons = 0;
    _snapshot.MouseDeltaX = _snapshot.MouseDeltaY = 0;
    _pointerEvents.ResetRoute();
    _uiLeaseId = next;
    window = _window;
    windowId = id;
    leaseId = next;
    TraceUiLifetime("attach", next);
    return true;
}

bool WindowService::IsUiAttached() const noexcept {
    std::lock_guard lock(_mutex);
    return _uiLeaseId != 0;
}

bool WindowService::DetachUi(std::uint64_t leaseId) noexcept {
    if (!pthread_main_np() || !leaseId) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _uiLeaseId != leaseId ||
        std::any_of(_uiViewports.begin(), _uiViewports.end(),
            [](SDL_Window* viewport) { return viewport != nullptr; }))
        return false;
    if (_uiTextInputEnabled) {
        if (!SDL_StopTextInput(_uiTextInputWindow)) return false;
        _uiTextInputEnabled = false;
        _uiTextInputWindow = nullptr;
    }
    _editorTextInputWanted=false;
    for (auto& view : _embedded) {
        if (!view.Native.NativeView) continue;
        RemovePresentations(view.Owner, view.ViewIdentity);
        if (view.LaidOut) {
            std::int32_t pixelWidth = 0, pixelHeight = 0;
            if (!LayoutEmbeddedMetalView(view.Native, view.X, view.Y,
                    view.Width, view.Height, false, pixelWidth, pixelHeight))
                return false;
        }
        view.Visible = false;
        view.Focused = false;
        view.Keys = view.Snapshot.Keys = 0;
        view.Buttons = view.Snapshot.MouseButtons = 0;
        view.PointerEvents.ResetRoute();
    }
    _capturedOwner = {};
    _capturedViewIdentity = 0;
    if (!SetRootMetalViewVisible(_metalView, true)) return false;
    _keys = _snapshot.Keys = 0;
    _buttons = _snapshot.MouseButtons = 0;
    _snapshot.MouseDeltaX = _snapshot.MouseDeltaY = 0;
    _pointerEvents.ResetRoute();
    int currentWidth = 0, currentHeight = 0;
    if (_window && SDL_GetWindowMinimumSize(_window, &currentWidth,
                                             &currentHeight) &&
        currentWidth == _uiMinimumWidth &&
        currentHeight == _uiMinimumHeight)
        SDL_SetWindowMinimumSize(_window, _minimumBeforeUiWidth,
                                 _minimumBeforeUiHeight);
    _uiLeaseId = 0;
    _exitRequest=0;
    _minimumBeforeUiWidth = _minimumBeforeUiHeight = 0;
    _uiMinimumWidth = _uiMinimumHeight = 0;
    TraceUiLifetime("detach", leaseId);
    return true;
}

bool WindowService::SetTextInputEnabled(std::uint64_t leaseId,
                                        bool enabled) noexcept {
    if (!pthread_main_np() || !leaseId) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || !_window || _uiLeaseId != leaseId ||
        (_paused && enabled)) return false;
    _editorTextInputWanted=enabled;
    return UpdateTextInputLocked();
}
bool WindowService::UpdateTextInputLocked() noexcept {
    bool gameFocused=!_uiLeaseId;
    for(const auto& v:_embedded)if(v.Native.NativeView && v.Owner==_active && v.ViewIdentity==GameViewIdentity)
        gameFocused=v.Focused && v.Visible;
    const bool enabled=(_editorTextInputWanted && _uiLeaseId) ||
        (_gameTextInputWanted && _gameTextOwner==_active && gameFocused);
    SDL_Window* target = SDL_GetKeyboardFocus();
    if (!target || (target != _window &&
        std::find(_uiViewports.begin(), _uiViewports.end(), target) ==
            _uiViewports.end()))
        target = _window;
    if (_uiTextInputEnabled && (!enabled || _uiTextInputWindow != target)) {
        if (!SDL_StopTextInput(_uiTextInputWindow)) return false;
        _uiTextInputEnabled = false;
        _uiTextInputWindow = nullptr;
    }
    if (enabled && !_uiTextInputEnabled) {
        if (!SDL_StartTextInput(target)) return false;
        _uiTextInputWindow = target;
        _uiTextInputEnabled = true;
    }
    return true;
}

bool WindowService::OpenUiViewport(std::uint64_t leaseId, const char* title,
                                    std::uint32_t titleBytes,
                                    std::uint32_t width, std::uint32_t height,
                                    std::uint32_t flags, void*& window,
                                    std::uint64_t& windowId) noexcept {
    window = nullptr;
    windowId = 0;
    constexpr std::uint32_t knownFlags = UiViewportBorderless |
        UiViewportUtility | UiViewportTopMost;
    if (!pthread_main_np() || !leaseId || !title || !titleBytes ||
        titleBytes > 128 || std::memchr(title, '\0', titleBytes) ||
        !width || !height || width > 8192 || height > 8192 ||
        (flags & ~knownFlags)) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || _uiLeaseId != leaseId) return false;
    auto slot = std::find(_uiViewports.begin(), _uiViewports.end(), nullptr);
    if (slot == _uiViewports.end()) return false;
    try {
        const std::string name(title, titleBytes);
        SDL_WindowFlags sdlFlags = SDL_WINDOW_METAL | SDL_WINDOW_HIDDEN |
            SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE;
        if (flags & UiViewportBorderless) sdlFlags |= SDL_WINDOW_BORDERLESS;
        if (flags & UiViewportUtility) sdlFlags |= SDL_WINDOW_UTILITY;
        if (flags & UiViewportTopMost) sdlFlags |= SDL_WINDOW_ALWAYS_ON_TOP;
        auto* created = SDL_CreateWindow(name.c_str(),
            static_cast<int>(width), static_cast<int>(height), sdlFlags);
        if (!created) return false;
        const auto id = SDL_GetWindowID(created);
        if (!id) {
            SDL_DestroyWindow(created);
            return false;
        }
        *slot = created;
        window = created;
        windowId = id;
        TraceWindow("open_ui", created);
        return true;
    } catch (...) { return false; }
}

bool WindowService::CloseUiViewport(std::uint64_t leaseId,
                                     std::uint64_t windowId) noexcept {
    if (!pthread_main_np() || !leaseId || !windowId) return false;
    std::lock_guard lock(_mutex);
    if (_stopped || _uiLeaseId != leaseId) return false;
    auto slot = std::find_if(_uiViewports.begin(), _uiViewports.end(),
        [windowId](SDL_Window* viewport) {
            return viewport && SDL_GetWindowID(viewport) == windowId;
        });
    if (slot == _uiViewports.end()) return false;
    for (auto& view : _embedded) {
        if (!view.Native.NativeView || view.WindowId != windowId) continue;
        if (!MoveEmbeddedMetalView(view.Native, _window)) return false;
        view.WindowId = SDL_GetWindowID(_window);
        view.LaidOut = view.Visible = view.Focused = false;
        view.Keys = view.Snapshot.Keys = 0;
        view.Buttons = view.Snapshot.MouseButtons = 0;
        view.PointerEvents.ResetRoute();
        if (_capturedOwner == view.Owner &&
            _capturedViewIdentity == view.ViewIdentity) {
            _capturedOwner = {};
            _capturedViewIdentity = 0;
        }
        std::int32_t pixelWidth = 0, pixelHeight = 0;
        if (!LayoutEmbeddedMetalView(view.Native, 0, 0, 1, 1, false,
                                     pixelWidth, pixelHeight)) return false;
    }
    if (_uiTextInputWindow == *slot) {
        if (!SDL_StopTextInput(*slot)) return false;
        _uiTextInputWindow = nullptr;
        _uiTextInputEnabled = false;
    }
    TraceWindow("close_ui", *slot);
    SDL_DestroyWindow(*slot);
    *slot = nullptr;
    return true;
}

UiEventReadResult WindowService::ReadUiEvents(
    std::uint64_t after, WindowUiEvent* output, std::uint32_t capacity,
    WindowUiEventBatch& info) const noexcept {
    if (!pthread_main_np() || (capacity && !output) || capacity > MaxUiEvents)
        return UiEventReadResult::Invalid;
    std::lock_guard lock(_mutex);
    if (_stopped || _paused || !_uiLeaseId) return UiEventReadResult::Inactive;
    if (after > _uiEventSequence) return UiEventReadResult::Invalid;
    info = {.LatestSequence = _uiEventSequence};
    const auto oldest = _uiEventCount
        ? _uiEvents[_uiEventHead].Sequence : _uiEventSequence + 1;
    if (after && after < oldest - 1) {
        info.EventCount = _uiEventCount;
        return UiEventReadResult::Overrun;
    }
    for (std::uint32_t i = 0; i < _uiEventCount; ++i)
        if (_uiEvents[(_uiEventHead + i) % MaxUiEvents].Sequence > after)
            ++info.EventCount;
    if (info.EventCount > capacity) return UiEventReadResult::Full;
    std::uint32_t written = 0;
    for (std::uint32_t i = 0; i < _uiEventCount; ++i) {
        const auto& event = _uiEvents[(_uiEventHead + i) % MaxUiEvents];
        if (event.Sequence > after) output[written++] = event;
    }
    return UiEventReadResult::Ok;
}

bool WindowService::Shutdown() noexcept {
    std::lock_guard lock(_mutex);
    if (_stopped) return true;
    if (!pthread_main_np() || _uiLeaseId) return false;
    _stopped = true;
    TraceUiLifetime("close");
    _presentations = {};
    _worlds.clear();
    _active = {};
    _capturedOwner = {};
    _capturedViewIdentity = 0;
    _pointerEvents.ResetRoute();
    for (auto& view : _additional) CloseAdditional(view);
    for (auto& view : _embedded) CloseEmbedded(view);
    if (_metalView) {
        SDL_Metal_DestroyView(_metalView);
        _metalView = nullptr;
    }
    if (_window) {
        TraceWindow("close", _window);
        SDL_DestroyWindow(_window);
        _window = nullptr;
    }
    if (_sdlReady) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        _sdlReady = false;
    }
    return true;
}

}  // namespace tye::window
