#ifndef TYE_WINDOW_SDL3_POINTER_API_HPP
#define TYE_WINDOW_SDL3_POINTER_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>

namespace tye::window {

inline constexpr std::uint32_t MaxPointerEvents = 256;

enum class PointerEventKind : std::uint32_t {
    Move = 1,
    Down = 2,
    Up = 3,
};

enum class PointerReadResult : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Inactive = 3,
    Overrun = 4,
    Full = 5,
};

struct PointerEvent final {
    std::uint64_t Sequence = 0;
    PointerEventKind Kind = PointerEventKind::Move;
    std::uint32_t Button = 0;
    float X = 0;
    float Y = 0;
};

struct PointerBatchInfo final {
    std::uint64_t LatestSequence = 0;
    std::uint32_t EventCount = 0;
    std::int32_t ViewportWidth = 0;
    std::int32_t ViewportHeight = 0;
};

struct WindowPointerApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.window.sdl3.pointer.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 2;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId("tye.window.pointer.v2;GameUiEvents;TextInput");

    // AfterSequence=0 starts at this World's current activation. Reading does
    // not consume events; each reader keeps its own cursor. Overrun means an
    // event was evicted and must be handled explicitly. Full and Overrun leave
    // the caller's event array untouched; Info reports current capacity needs.
    PointerReadResult (*ReadEvents)(void*, std::uint64_t afterSequence,
                                    PointerEvent*, std::uint32_t capacity,
                                    PointerBatchInfo*) noexcept = nullptr;
    // ProcessMain only. Events already belong to the active World's Game
    // surface; pointer coordinates are local logical pixels. No Editor input
    // or other World events are exposed. Info uses the same cursor rules.
    PointerReadResult (*ReadGameUiEvents)(void*,std::uint64_t after,
        WindowUiEvent*,std::uint32_t capacity,PointerBatchInfo*,std::uint32_t* focused) noexcept = nullptr;
    std::uint32_t (*SetGameTextInput)(void*,std::uint32_t enabled) noexcept = nullptr;
};

}  // namespace tye::window

#endif
