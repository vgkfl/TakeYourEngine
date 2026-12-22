#ifndef TYE_EDITOR_UI_FRAME_API_HPP
#define TYE_EDITOR_UI_FRAME_API_HPP

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

#include <cstdint>

namespace tye::editor {

inline constexpr TypeId UiFrameControlType =
    MakeTypeId("tye.editor.ui_frame.control");
inline constexpr TypeId UiFrameCommandPort =
    MakeTypeId("tye.editor.command.ui_frame");
inline constexpr std::uint32_t UiFramePortContractVersion = 1;
inline constexpr std::uint32_t UiFramePortFormatVersion = 1;
inline constexpr std::uint64_t UiFramePortContractHash = 0x3d3cf9afeb1b6842ull;
inline constexpr std::uint64_t UiFramePortFormatHash = 0x2784c94df5a9b731ull;

struct EditorUiFrameApi final {
    static constexpr TypeId TyeControlType = UiFrameControlType;
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash = 0x8c79d1e35b47a620ull;

    // Selection is permitted only for a WorldLocal registration owned by this
    // Editor generation. The UI does not Bind or traverse foreign Controls.
    std::uint32_t (*SelectWorld)(void*, WorldHandle) noexcept = nullptr;
};

}  // namespace tye::editor

#endif
