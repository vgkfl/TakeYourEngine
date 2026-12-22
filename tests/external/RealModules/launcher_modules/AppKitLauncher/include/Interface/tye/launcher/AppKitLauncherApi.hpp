#ifndef TYE_REAL_APPKIT_LAUNCHER_API_HPP
#define TYE_REAL_APPKIT_LAUNCHER_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::real {

struct PlatformEventPort final {
    static constexpr const char* TyeStableTypeName =
        "tye.real.launcher.platform_event_port";
};

struct MirrorPlatformEventPort final {
    static constexpr const char* TyeStableTypeName =
        "tye.real.launcher.mirror_platform_event_port";
};

inline constexpr TypeId AppKitLauncherType =
    MakeTypeId("tye.real.launcher.appkit");
inline constexpr TypeId AppKitLauncherControlType =
    MakeTypeId("tye.real.launcher.appkit_control");
inline constexpr TypeId AppKitMirrorLauncherType =
    MakeTypeId("tye.real.launcher.appkit_mirror");
inline constexpr TypeId AppKitMirrorLauncherControlType =
    MakeTypeId("tye.real.launcher.appkit_mirror_control");
inline constexpr TypeId PlatformEventPortType =
    MakeTypeId(PlatformEventPort::TyeStableTypeName);
inline constexpr TypeId MirrorPlatformEventPortType =
    MakeTypeId(MirrorPlatformEventPort::TyeStableTypeName);
inline constexpr std::uint32_t PlatformEventContractVersion = 1;
inline constexpr std::uint32_t PlatformEventFormatVersion = 1;
inline constexpr std::uint64_t PlatformEventContractHash =
    0x4cca5f26fe18d579ull;
inline constexpr std::uint64_t PlatformEventFormatHash =
    0x9bd68ff32ddcf447ull;

struct LauncherTelemetryApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.real.launcher.telemetry");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0xa4c8ce69e9fc5b5bull;

    std::uint32_t StructSize = sizeof(LauncherTelemetryApi);
    std::uint32_t Generation = 0;
    std::uint64_t (*BackendProbes)() noexcept = nullptr;
};

}  // namespace tye::real

#endif  // TYE_REAL_APPKIT_LAUNCHER_API_HPP
