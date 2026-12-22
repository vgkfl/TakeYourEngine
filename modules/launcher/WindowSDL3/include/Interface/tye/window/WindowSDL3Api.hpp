#ifndef TYE_WINDOW_SDL3_API_HPP
#define TYE_WINDOW_SDL3_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::window {

inline constexpr TypeId LauncherType = MakeTypeId("tye.window.sdl3.launcher");
inline constexpr TypeId ControlType = MakeTypeId("tye.window.sdl3.control");
inline constexpr TypeId EventPortType = MakeTypeId("tye.window.sdl3.event_port");
inline constexpr TypeId PresentationPortType =
    MakeTypeId("tye.window.sdl3.presentation_port");
inline constexpr TypeId PresentCommandPort =
    MakeTypeId("tye.window.sdl3.command.present");
inline constexpr std::uint64_t ProcessMainLocationRole =
    MakeTypeId("tye.location.process_main");
inline constexpr std::uint64_t GameViewIdentity = 1;
inline constexpr std::uint32_t MaxAdditionalWindows = 7;

struct EventPort final {
    static constexpr const char* TyeStableTypeName = "tye.window.sdl3.event_port";
};

inline constexpr std::uint32_t EventContractVersion = 1;
inline constexpr std::uint32_t EventFormatVersion = 1;
inline constexpr std::uint64_t EventContractHash = 0x8077262ac7819d54ull;
inline constexpr std::uint64_t EventFormatHash = 0x52c6d594ae39761bull;
inline constexpr std::uint32_t PresentationContractVersion = 1;
inline constexpr std::uint32_t PresentationFormatVersion = 1;
inline constexpr std::uint64_t PresentationContractHash = 0x5a91e873cd642b0full;
inline constexpr std::uint64_t PresentationFormatHash = 0x8d7461b2f09ca35eull;

enum KeyMask : std::uint32_t {
    KeyForward = 1u << 0,
    KeyBackward = 1u << 1,
    KeyLeft = 1u << 2,
    KeyRight = 1u << 3,
    KeyRun = 1u << 4,
    KeyEscape = 1u << 5,
    KeyDescend = 1u << 6,
    KeyAscend = 1u << 7,
};

inline constexpr std::uint32_t MouseRightButton = 1u << 2;

struct InputSnapshot final {
    std::uint32_t StructSize = sizeof(InputSnapshot);
    std::uint32_t Keys = 0;
    std::uint32_t MouseButtons = 0;
    std::uint32_t QuitRequested = 0;
    // Relative motion routed during the latest Pump only.
    float MouseDeltaX = 0;
    float MouseDeltaY = 0;
    std::int32_t DrawableWidth = 0;
    std::int32_t DrawableHeight = 0;
    std::uint64_t Sequence = 0;
    // Cumulative routed motion survives skipped Pump snapshots. Consumers
    // retain their own cursor; reads never consume motion for another reader.
    // Main-window totals belong to its active World; view totals belong to
    // their view and reset on view replacement.
    double MouseTotalX = 0;
    double MouseTotalY = 0;
    // Only motion routed while the right button is down contributes. These
    // totals retain a down/move/up gesture even when it fits in one Pump.
    double MouseRightDragTotalX = 0;
    double MouseRightDragTotalY = 0;
};

enum class SurfacePlatform : std::uint32_t {
    MacOS = 1,
};

struct PresentationTarget final {
    std::uint32_t StructSize = sizeof(PresentationTarget);
    SurfacePlatform Platform = SurfacePlatform::MacOS;
    void* NativeSurface = nullptr;
    std::uint64_t WindowId = 0;
    std::uint64_t SurfaceIdentity = 0;
    std::int32_t DrawableWidth = 0;
    std::int32_t DrawableHeight = 0;
    std::uint64_t Sequence = 0;
    std::uint32_t Visible = 1;
};

struct WindowControlApi final {
    static constexpr TypeId TyeControlType = ControlType;
    static constexpr std::uint32_t TyeInterfaceVersion = 7;
    static constexpr std::uint64_t TyeContractHash = 0xa761df3459c08eb2ull;

    // A snapshot belongs to the World whose Control is borrowed. No SDL object
    // or pointer is retained by the caller after this call.
    std::uint32_t (*ReadInput)(void*, InputSnapshot*) noexcept = nullptr;
    std::uint32_t (*SetActive)(void*) noexcept = nullptr;
    // NativeSurface is borrowed until the next Pump or launcher quiesce. Call
    // only on the process main thread; GPU in-flight ownership belongs to Render.
    std::uint32_t (*ReadPresentationTarget)(void*, PresentationTarget*) noexcept = nullptr;
    // Additional view windows belong to this World and the Static SDL owner.
    // Only the process-main thread may open, close, or borrow a target. Title
    // bytes are copied during OpenView; no SDL pointer escapes this contract.
    std::uint32_t (*OpenView)(void*, std::uint64_t viewIdentity,
                              const char* title, std::uint32_t titleBytes,
                              std::uint32_t width, std::uint32_t height) noexcept = nullptr;
    std::uint32_t (*ReadViewInput)(void*, std::uint64_t viewIdentity,
                                   InputSnapshot*) noexcept = nullptr;
    std::uint32_t (*ReadViewTarget)(void*, std::uint64_t viewIdentity,
                                    PresentationTarget*) noexcept = nullptr;
    std::uint32_t (*CloseView)(void*, std::uint64_t viewIdentity) noexcept = nullptr;
    // Each WorldLocal Command contributes a bounded, copied source token.
    // The Static Launcher consumes requests after the fixed DAG's upload edges.
    std::uint32_t (*QueuePresentation)(void*, std::uint64_t viewIdentity,
                                       std::uint32_t closeView, const void* source,
                                       std::uint32_t sourceBytes) noexcept = nullptr;
    // WorldLocal requests a child Metal surface in the Static SDL window.
    // Layout and visibility are supplied separately by the Static UI owner.
    std::uint32_t (*OpenEmbeddedView)(void*, std::uint64_t viewIdentity) noexcept = nullptr;
};

}  // namespace tye::window

#endif
