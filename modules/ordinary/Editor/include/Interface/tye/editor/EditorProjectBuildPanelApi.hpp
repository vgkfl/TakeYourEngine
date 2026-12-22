#ifndef TYE_EDITOR_PROJECT_BUILD_PANEL_API_HPP
#define TYE_EDITOR_PROJECT_BUILD_PANEL_API_HPP

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

#include <cstddef>
#include <cstdint>

namespace tye::editor {

inline constexpr std::size_t MaxBuildPanelTextBytes = 4096;

struct BuildPanelText final {
    const char* Data = nullptr;
    std::size_t Size = 0;
};

enum class BuildPanelActionKind : std::uint8_t {
    Start = 0,
    Cancel = 1,
    WorldFocus = 2,
    WorldBuild = 3,
};

struct BuildPanelAction final {
    std::uint32_t StructSize = sizeof(BuildPanelAction);
    BuildPanelActionKind Kind = BuildPanelActionKind::Start;
    // Copied workspace-relative build description. Empty uses build.json.
    char Description[1024]{};
    WorldHandle World{};
};

enum class BuildPanelPhase : std::uint8_t {
    Idle = 0,
    Prepared = 1,
    Running = 2,
    CancelRequested = 3,
    Succeeded = 4,
    Failed = 5,
    Cancelled = 6,
};

struct BuildPanelInput final {
    std::uint32_t StructSize = sizeof(BuildPanelInput);
    std::uint32_t CanStart = 0;
    std::uint32_t CanCancel = 0;
    BuildPanelPhase Phase = BuildPanelPhase::Idle;
    BuildPanelText ActiveArtifact;
    BuildPanelText DiagnosticCode;
    BuildPanelText DiagnosticMessage;
    BuildPanelText ErrorCode;
    BuildPanelText ErrorMessage;
    std::int32_t ExitCode = 0;
    std::uint32_t HasExitCode = 0;
};

// Text views are valid only during SetSnapshot. Consumers copy the fields they
// need; no Editor object or string ownership crosses the module boundary.
struct BuildPanelSnapshotSink final {
    std::uint32_t StructSize = sizeof(BuildPanelSnapshotSink);
    void* Context = nullptr;
    std::uint32_t (*SetSnapshot)(void*, const BuildPanelInput*) noexcept = nullptr;
};

// The Editor owns only UI requests and a copied snapshot. The Host owns the
// build handle, process, project authorization, and terminal release.
struct EditorProjectBuildPanelApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.editor.project_build_panel");
    static constexpr std::uint32_t TyeCapabilityVersion = 4;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.editor.project_build_panel.v4.world_reload_timing");

    std::uint32_t StructSize = sizeof(EditorProjectBuildPanelApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*TakeAction)(void*, BuildPanelAction*) noexcept = nullptr;
    std::uint32_t (*Publish)(void*, const BuildPanelInput*) noexcept = nullptr;
    // UI planning uses this copied request entry, never spawns a compiler.
    std::uint32_t (*Request)(void*, const BuildPanelAction*) noexcept = nullptr;
    std::uint32_t (*Read)(void*, BuildPanelSnapshotSink*) noexcept = nullptr;
    // True only after simulation and its pending Play/Stop requests are settled.
    std::uint32_t (*IsWorldStopped)(void*, WorldHandle) noexcept = nullptr;
};

}  // namespace tye::editor

#endif
