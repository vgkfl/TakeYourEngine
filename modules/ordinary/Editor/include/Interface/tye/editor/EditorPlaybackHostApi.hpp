#pragma once
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>

namespace tye::editor {
enum class PlaybackHostAction:std::uint32_t {Play,Stop};
struct PlaybackHostRequest final {
    std::uint32_t StructSize=sizeof(PlaybackHostRequest),Cancelled=0;
    std::uint64_t Request=0;
    WorldHandle AuthorWorld,RuntimeWorld;
    PlaybackHostAction Action=PlaybackHostAction::Play;
    std::uint32_t Reserved=0;
};
struct PlaybackHostOutcome final {
    std::uint32_t StructSize=sizeof(PlaybackHostOutcome),Completed=0;
    PlaybackHostRequest Expected;
    WorldHandle RuntimeWorld;
    char Name[257]{};
    abi::ModuleError Error{};
};
// Copied transport between the original Editor owner and Host control safe
// point. No project/ECS callback or manager pointer crosses this table.
struct EditorPlaybackHostApi final {
    static constexpr TypeId TyeCapabilityId=MakeTypeId("tye.editor.playback.host");
    static constexpr std::uint32_t TyeCapabilityVersion=1;
    static constexpr std::uint64_t TyeCapabilityContractHash=MakeTypeId("tye.editor.playback.host.v1;copied-world-intents;acknowledged-original-request;transient-runtime-selection;cancel-before-completion");
    std::uint32_t StructSize=sizeof(EditorPlaybackHostApi),Reserved=0;
    void* Context=nullptr;
    std::uint32_t (*Enable)(void*)noexcept=nullptr;
    std::uint32_t (*Take)(void*,PlaybackHostRequest*)noexcept=nullptr;
    std::uint32_t (*Read)(void*,const PlaybackHostRequest*,PlaybackHostRequest*)noexcept=nullptr;
    std::uint32_t (*Publish)(void*,const PlaybackHostOutcome*)noexcept=nullptr;
};
}
