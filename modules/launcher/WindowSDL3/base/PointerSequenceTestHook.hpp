#pragma once
#include <SDL3/SDL.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>

namespace tye::window {
// Offline native integration fixture. A request is consumed once, on the
// presentation thread; normal runs have no request path and pay no file I/O.
inline bool PushPointerSequenceForTest(std::uint64_t frame, std::uint64_t windowId) noexcept {
    const auto* path = std::getenv("TYE_TEST_EDITOR_POINTER_REQUEST");
    if (!path) return true;
    static unsigned long long consumed = 0;
    static std::uint64_t queuedFrame = 0;
    // Acknowledge after subsequent presentation/pump cycles, rather than merely
    // after SDL_PushEvent. The test must not outrun the actual input consumer.
    if (consumed && frame >= queuedFrame + 2)
        if (const auto* ack = std::getenv("TYE_TEST_EDITOR_POINTER_ACK"))
            if (auto* output = std::fopen(ack, "w")) {
                std::fprintf(output, "%llu %llu\n", consumed, static_cast<unsigned long long>(frame));
                std::fclose(output);
            }
    auto* input = std::fopen(path, "r");
    if (!input) return true;
    unsigned long long serial = 0;
    unsigned kind = 0, value = 0, modifiers = 0, targetWindow = 0;
    float x = 0, y = 0;
    // SDL text events retain their UTF-8 pointer until the next pump cycle.
    static char text[256]{};
    char wire[513]{};
    const auto fields = std::fscanf(input, "%llu %u %f %f %u %u %512s %u",
        &serial, &kind, &x, &y, &value, &modifiers, wire, &targetWindow);
    std::fclose(input);
    if (fields < 6 || !serial || serial <= consumed) return true;
    if(fields==8 && targetWindow)windowId=targetWindow;
    auto* window = SDL_GetWindowFromID(static_cast<SDL_WindowID>(windowId));
    int originX = 0, originY = 0;
    if (!window || !SDL_GetWindowPosition(window, &originX, &originY)) return false;
    // Native ImGui may poll the real global cursor between injected events.
    // Keep hover (including submenu delays) at the requested position. This
    // hook is entered only with the explicit offline test request path.
    if ((kind >= 1 && kind <= 4) || kind==11) {
        // Focus regressions must move/click without repairing native activation
        // on each request. The high bit is unused by pointer motion/buttons.
        const bool keepFocus = kind <= 3 && (value & 0x80000000u);
        if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN)) {
            if (!keepFocus && !SDL_RaiseWindow(window))return false;
            SDL_WarpMouseInWindow(window,x-originX,y-originY);
        }
    }
    SDL_Event event{};
    switch (kind) {
    case 11:
        event.type=SDL_EVENT_MOUSE_MOTION;event.motion.windowID=windowId;event.motion.x=x-originX;event.motion.y=y-originY;
        if(!SDL_PushEvent(&event))return false;
        for(unsigned i=0;i<4;++i){
            event={};event.type=i%2?SDL_EVENT_MOUSE_BUTTON_UP:SDL_EVENT_MOUSE_BUTTON_DOWN;
            event.button.windowID=windowId;event.button.button=SDL_BUTTON_LEFT;event.button.down=i%2==0;event.button.clicks=i/2+1;
            event.button.x=x-originX;event.button.y=y-originY;if(!SDL_PushEvent(&event))return false;
        }
        consumed=serial;queuedFrame=frame;return true;
    case 1:
        event.type = SDL_EVENT_MOUSE_MOTION; event.motion.windowID = windowId;
        event.motion.x = x - originX; event.motion.y = y - originY; break;
    case 13: {
        // The existing text column carries both motion deltas. The x/y
        // columns still determine which embedded view receives the event.
        float dx = 0, dy = 0;
        char extra = 0;
        if (fields < 7 || std::sscanf(wire,"%f,%f%c",&dx,&dy,&extra) != 2 ||
            !std::isfinite(dx) || !std::isfinite(dy) ||
            std::abs(dx) > 4096 || std::abs(dy) > 4096) return false;
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = windowId;
        event.motion.x = x - originX;
        event.motion.y = y - originY;
        event.motion.xrel = dx;
        event.motion.yrel = dy;
        break;
    }
    case 2: case 3:
        event.type = kind == 2 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = windowId; event.button.button = (value & 0x7fffffffu)==3 ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
        event.button.down = kind == 2; event.button.x = x - originX; event.button.y = y - originY; break;
    case 4:
        event.type = SDL_EVENT_MOUSE_WHEEL; event.wheel.windowID = windowId;
        event.wheel.mouse_x = x - originX; event.wheel.mouse_y = y - originY;
        event.wheel.y = static_cast<int>(value) - 100; break;
    case 5: case 6:
        event.type = kind == 5 ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        event.key.windowID = windowId; event.key.scancode = static_cast<SDL_Scancode>(value);
        event.key.key = SDL_GetKeyFromScancode(event.key.scancode,
            static_cast<SDL_Keymod>(modifiers), false);
        event.key.mod = static_cast<SDL_Keymod>(modifiers); event.key.down = kind == 5; break;
    case 7: case 10:
        if (fields < 7) return false;
        if(kind==7){if(std::strlen(wire)>=sizeof(text))return false;std::strcpy(text,wire);}
        else{
            const auto count=std::strlen(wire);if(count%2 || count/2>=sizeof(text))return false;
            const auto hex=[](char c){return c>='0' && c<='9'?c-'0':c>='a' && c<='f'?c-'a'+10:-1;};
            for(std::size_t i=0;i<count;i+=2){const auto high=hex(wire[i]),low=hex(wire[i+1]);if(high<0 || low<0)return false;text[i/2]=static_cast<char>((high<<4)|low);if(!text[i/2])return false;}
            text[count/2]=0;
        }
        event.type = SDL_EVENT_TEXT_INPUT; event.text.windowID = windowId; event.text.text = text; break;
    case 8:
        event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
        event.window.windowID = windowId;
        break;
    case 9:
        event.type = SDL_EVENT_QUIT;
        break;
    case 12:
        event.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
        event.window.windowID = windowId;
        break;
    default: return false;
    }
    if (!SDL_PushEvent(&event)) return false;
    consumed = serial;
    queuedFrame = frame;
    return true;
}
}
