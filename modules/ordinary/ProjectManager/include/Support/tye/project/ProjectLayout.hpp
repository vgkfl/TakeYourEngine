#pragma once

namespace tye::project::layout {

inline constexpr char Manifest[] = ".tye/project.json";
inline constexpr char Runtime[] = ".tye/runtime.json";
inline constexpr char Profile[] = ".tye/Profiles/Editor.json";
inline constexpr char Assets[] = "Source/Assets";
inline constexpr char Packages[] = "Source/Assets/Packages";
inline constexpr char PackageCatalog[] = ".tye/Packages/installed.json";
inline constexpr char PackageCache[] = ".tye/Cache/Packages";
inline constexpr char PackageRecovery[] = ".tye/Backups/Packages";
inline constexpr char DefaultWorld[] = "Source/Assets/Worlds/Default.world";
inline constexpr char Modules[] = ".tye/Build/Modules";
inline constexpr char Cache[] = ".tye/Cache";
inline constexpr char User[] = ".tye/User";
inline constexpr char HubSettings[] = ".tye/Settings/Hub.json";

} // namespace tye::project::layout
