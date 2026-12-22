#ifndef TYE_EDITOR_DIRECTORY_PANEL_API_HPP
#define TYE_EDITOR_DIRECTORY_PANEL_API_HPP

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

#include <cstddef>
#include <cstdint>

namespace tye::editor {

inline constexpr std::size_t MaxDirectoryPanelPathBytes = 4096;
inline constexpr std::uint32_t MaxDirectoryPanelEntries = 8192;

struct DirectoryPanelText final {
    const char* Data = nullptr;
    std::size_t Size = 0;
};

enum class DirectoryPanelEntryKind : std::uint8_t {
    File = 0,
    Directory = 1,
    Symlink = 2,
    Other = 3,
};

struct DirectoryPanelEntryInput final {
    DirectoryPanelText Path;
    DirectoryPanelText Name;
    DirectoryPanelEntryKind Kind = DirectoryPanelEntryKind::Other;
};

struct DirectoryPanelInput final {
    std::uint32_t StructSize = sizeof(DirectoryPanelInput);
    DirectoryPanelText Heading;
    DirectoryPanelText Directory;
    const DirectoryPanelEntryInput* Entries = nullptr;
    std::uint32_t EntryCount = 0;
    DirectoryPanelText Error;
};

struct DirectoryPanelRequest final {
    std::uint32_t StructSize = sizeof(DirectoryPanelRequest);
    std::uint32_t Size = 0;
    char Directory[MaxDirectoryPanelPathBytes + 1]{};
};

struct ProjectFileOpenRequest final {
    std::uint32_t StructSize = sizeof(ProjectFileOpenRequest);
    std::uint32_t PathSize = 0;
    std::uint64_t RequestId = 0;
    char Path[MaxDirectoryPanelPathBytes + 1]{};
};

struct ProjectFileOpenOutcome final {
    std::uint32_t StructSize = sizeof(ProjectFileOpenOutcome);
    std::uint64_t RequestId = 0;
    std::uint32_t Opened = 0;
    WorldHandle World;
    DirectoryPanelText Error;
};

// Directory data is copied before Publish returns. The provider interprets
// relative directory requests; an empty path selects its root.
struct EditorDirectoryPanelApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.editor.directory_panel");
    static constexpr std::uint32_t TyeCapabilityVersion = 2;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        MakeTypeId("tye.editor.directory_panel.v2;copied-open-intent;one-in-flight;world-panel-focus");

    std::uint32_t StructSize = sizeof(EditorDirectoryPanelApi);
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*TakeRequest)(void*, DirectoryPanelRequest*) noexcept = nullptr;
    std::uint32_t (*Publish)(void*, const DirectoryPanelInput*) noexcept = nullptr;
    // One bounded open intent. Success selects the already registered World
    // and reopens/focuses its project-authored World viewport. Returning zero
    // keeps the outcome pending until that viewport frame is available.
    std::uint32_t (*TakeOpen)(void*, ProjectFileOpenRequest*) noexcept = nullptr;
    std::uint32_t (*PublishOpen)(void*, const ProjectFileOpenOutcome*) noexcept = nullptr;
};

// Optional bridge. The editor only owns copied menu entries and preview bytes.
// Project authoring owns source transactions. The view command owns graph adoption.
// Optional, polled by the Scene view command. State follows the World generation.
struct LocalProbe {
    float Position[3]{}, Lower[3]{}, Upper[3]{}, Strength=1;
    std::uint32_t ForwardLayers=0, CasterLayers=0;
    std::uint32_t Map[256]{};
};
enum class ProbeAction : std::uint32_t { None, Preview, Save, Restore };
struct ProbeRequest {
    ProbeAction Action{};
    LocalProbe Value{};
};
struct SceneProbeApi {
    static constexpr auto Id=MakeTypeId("tye.editor.scene-probe");
    static constexpr auto Contract=MakeTypeId("tye.editor.scene-probe.v1;RGBE8;4x8x8");
    bool (*Poll)(WorldHandle,const LocalProbe*,ProbeRequest*) noexcept;
    void (*Report)(WorldHandle,const LocalProbe*,DirectoryPanelText,bool dirty) noexcept;
};

struct ProbeRegion {
    LocalProbe Data{};
    float Fade=0, Parallax=0;
    float Tint[3]{1,1,1};
    std::uint32_t MeshLayers=0;
};
struct ProbeSet {
    ProbeRegion Regions[3]{};
    std::uint32_t Count=1;
};
struct ProbeSetRequest {
    ProbeAction Action{};
    ProbeSet Value{};
};
struct SceneProbeSetApi {
    static constexpr auto Id=MakeTypeId("tye.editor.scene-probe-set");
    static constexpr auto Contract=MakeTypeId("tye.editor.scene-probe-set.v1;3xRGBE8;4x8x8;tint");
    bool (*Poll)(WorldHandle,const ProbeSet*,ProbeSetRequest*) noexcept;
    void (*Report)(WorldHandle,const ProbeSet*,DirectoryPanelText,bool dirty) noexcept;
};

struct SceneChannelsApi {
    static constexpr auto Id=MakeTypeId("tye.editor.scene-channels");
    static constexpr auto Contract=MakeTypeId("tye.editor.scene-channels.v1;world;forward");
    std::uint32_t (*Read)(WorldHandle) noexcept;
};
struct PassRequest {
    char Type[96]{}, Path[1024]{};
};
struct PassSource {
    DirectoryPanelText Name,Bytes;
};
struct PassAuthorApi {
    static constexpr auto Id=MakeTypeId("tye.editor.pass-author");
    static constexpr auto Contract=MakeTypeId("tye.editor.pass-author.v1");
    std::uint32_t (*Menu)(const DirectoryPanelText*,std::uint32_t) noexcept;
    std::uint32_t (*Take)(PassRequest*) noexcept;
    void (*Report)(DirectoryPanelText) noexcept;
    std::uint32_t (*Preview)(DirectoryPanelText,const PassSource*,std::uint32_t) noexcept;
    std::uint64_t (*Read)(DirectoryPanelText,std::uint64_t,void*,
        void (*)(void*,const PassSource*,std::uint32_t) noexcept) noexcept;
};
}  // namespace tye::editor

#endif
