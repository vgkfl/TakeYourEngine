#pragma once
#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>

namespace tye::editor {
struct ProjectAuthorToken final {
    std::uint64_t Value=0;
    ModuleGenerationOwner Provider;
};
struct ProjectAuthorSelection final {
    std::uint32_t StructSize=sizeof(ProjectAuthorSelection),Reserved=0;
    std::uint64_t Revision=0;
    char Path[4097]{};
};
// Static author transport only. Its frames contain widget windows and copied
// values; viewport/Gizmo declarations and World simulation are unavailable.
struct EditorProjectAuthorApi final {
    static constexpr TypeId TyeControlType=MakeTypeId("tye.editor.project_author.control");
    static constexpr std::uint32_t TyeInterfaceVersion=4;
    static constexpr std::uint64_t TyeContractHash=MakeTypeId("tye.editor.project_author.v4;static-widgets;producer-instance;copied-selection;selection-checked-frame;stamped-events;copied-author-state;original-playback-write-permission;PanelBinding");
    std::uint32_t (*Create)(void*,ModuleGenerationOwner,ProjectAuthorToken*) noexcept=nullptr;
    std::uint32_t (*Selection)(const void*,ProjectAuthorSelection*) noexcept=nullptr;
    std::uint32_t (*Submit)(void*,ProjectAuthorToken,const ProjectAuthorSelection*,const FrameInput*) noexcept=nullptr;
    std::uint32_t (*Pop)(void*,ProjectAuthorToken,ButtonEvent*) noexcept=nullptr;
    std::uint32_t (*Describe)(const void*,ProjectAuthorToken,SnapshotInfo*) noexcept=nullptr;
    std::uint32_t (*SelectFile)(void*,ProjectAuthorToken,const ProjectAuthorSelection*,TextInput) noexcept=nullptr;
    std::uint32_t (*SetAuthorState)(void*,ProjectAuthorToken,const AuthorState*)noexcept=nullptr;
    std::uint32_t (*CanWrite)(const void*,ProjectAuthorToken)noexcept=nullptr;
};
} // namespace tye::editor
