#ifndef TYE_WINDOW_SDL3_SNAPSHOT_API_HPP
#define TYE_WINDOW_SDL3_SNAPSHOT_API_HPP

#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>

namespace tye::window {

struct WindowSnapshotApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.window.sdl3.snapshot.read_control");
    static constexpr std::uint32_t TyeInterfaceVersion = 3;
    static constexpr std::uint64_t TyeContractHash = 0x51cd9b8e76a204f3ull;

    // A value copy of latest input, cumulative motion and drawable dimensions. This
    // read-only World Control has no execution-location restriction and never
    // returns native platform objects. Order after the Window event port when
    // the consumer requires the current Epoch's snapshot.
    std::uint32_t (*ReadInput)(void*, InputSnapshot*) noexcept = nullptr;
};

}  // namespace tye::window

#endif
