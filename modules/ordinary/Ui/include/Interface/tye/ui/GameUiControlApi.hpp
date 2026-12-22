#pragma once
#include <Ui/include/Interface/tye/ui/UiControlApi.hpp>
#include <Render/include/Interface/tye/render/UiDrawData.hpp>

namespace tye::ui {
enum class GameUiResult : std::uint32_t {
    Ok = 1, Invalid = 2, Full = 3, Missing = 4, Exhausted = 5,
    Failed = 6, Unsupported = 7, Overrun = 8,
};
struct DocumentHandle final {
    WorldHandle World{};
    ModuleGenerationOwner Owner{};
    std::uint64_t Instance = 0, Serial = 0;
    friend bool operator==(const DocumentHandle&, const DocumentHandle&) = default;
};
struct UiBytes final { const char* Data = nullptr; std::uint32_t Size = 0; };
struct UiFile final { UiBytes Path{}, Data{}; };
struct UiFont final {
    UiBytes Family{}, Data{};
    // Families are immutable within one loaded Ui DSO. Reuse requires identical
    // bytes. Fonts remain owned until its last World Control is destroyed.
};
struct UiImage final {
    UiBytes Path{};
    std::uint32_t Width = 0, Height = 0;
    const std::uint8_t* Pixels = nullptr; // tightly packed, straight RGBA8
};
struct DocumentDesc final {
    std::uint32_t StructSize = sizeof(DocumentDesc);
    UiBytes Rml{}, SourcePath{};
    const UiFile* Files = nullptr; std::uint32_t FileCount = 0;
    const UiFont* Fonts = nullptr; std::uint32_t FontCount = 0;
    const UiImage* Images = nullptr; std::uint32_t ImageCount = 0;
    std::uint32_t Width = 0, Height = 0;
    float DpRatio = 1;
    std::uint32_t Modal = 0;
};
enum class UiInputKind : std::uint32_t {
    Move = 1, Down, Up, Wheel, KeyDown, KeyUp, Text, FocusLost,
};
enum class UiKey : std::uint32_t {
    Unknown, Tab, Enter, Escape, Backspace, Delete, Left, Right, Up, Down,
    Home, End, PageUp, PageDown, Space, A, C, V, X, Y, Z,
};
enum UiModifier : std::uint32_t { UiShift = 1, UiControl = 2, UiAlt = 4, UiMeta = 8 };
struct UiInput final {
    UiInputKind Kind = UiInputKind::Move;
    float X = 0, Y = 0; // context pixels; wheel uses signed scroll deltas
    std::uint32_t Button = 0, Modifiers = 0; // left=0, right=1, middle=2
    UiKey Key = UiKey::Unknown;
    UiBytes Text{}; // committed UTF-8 text
};
struct UiUpdate final {
    std::uint32_t StructSize = sizeof(UiUpdate);
    std::uint32_t Width = 0, Height = 0;
    float DpRatio = 1;
    double ElapsedSeconds = 0; // nonnegative UI time step, independent of simulation pause
    const UiInput* Inputs = nullptr;
    std::uint32_t InputCount = 0;
};
struct UiFrameInfo final {
    std::uint64_t Revision = 0, LatestEvent = 0;
    std::uint32_t Width = 0, Height = 0;
    std::uint32_t Vertices = 0, Indices = 0, Batches = 0, Textures = 0, PixelBytes = 0;
    std::uint32_t CapturePointer = 0, CaptureKeyboard = 0, TextInput = 0;
};
struct UiFrameBuffer final {
    render::UiVertex* Vertices = nullptr; std::uint32_t VertexCapacity = 0;
    std::uint32_t* Indices = nullptr; std::uint32_t IndexCapacity = 0;
    render::UiBatch* Batches = nullptr; std::uint32_t BatchCapacity = 0;
    render::UiTexture* Textures = nullptr; std::uint32_t TextureCapacity = 0;
    std::uint8_t* Pixels = nullptr; std::uint32_t PixelCapacity = 0;
};
enum class UiActionKind : std::uint32_t { Click = 1, Change = 2, Submit = 3 };
struct UiAction final {
    std::uint64_t Sequence = 0;
    DocumentHandle Document{};
    UiActionKind Kind = UiActionKind::Click;
    char Element[96]{}; std::uint32_t ElementBytes = 0;
    char Value[256]{}; std::uint32_t ValueBytes = 0;
    std::uint32_t Truncated = 0;
};
struct GameUiControlApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.ui.game.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 2;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId("tye.ui.game.control.v2;RmlUi63;CopiedAssets;Document;UiDrawData;Actions;Attributes");
    // One current document per World Control. Prepare/validate/render the full
    // candidate before replacing the old document; failure keeps old output.
    GameUiResult (*Load)(void*, const DocumentDesc*, DocumentHandle*) noexcept = nullptr;
    GameUiResult (*Close)(void*, DocumentHandle) noexcept = nullptr;
    GameUiResult (*Update)(void*, DocumentHandle, const UiUpdate*) noexcept = nullptr;
    // Text is literal UTF-8, never parsed as markup. Property values use RCSS.
    GameUiResult (*SetText)(void*, DocumentHandle, UiBytes id, UiBytes text) noexcept = nullptr;
    GameUiResult (*SetProperty)(void*, DocumentHandle, UiBytes id, UiBytes name, UiBytes value) noexcept = nullptr;
    GameUiResult (*DescribeFrame)(void*, DocumentHandle, UiFrameInfo*) noexcept = nullptr;
    // expectedRevision prevents Describe/Read races. Short buffers and stale
    // revisions leave every caller buffer and info unchanged.
    GameUiResult (*ReadFrame)(void*, DocumentHandle, std::uint64_t expectedRevision,
        const UiFrameBuffer*, UiFrameInfo*) noexcept = nullptr;
    GameUiResult (*ReadActions)(void*, DocumentHandle, std::uint64_t after,
        UiAction*, std::uint32_t capacity, std::uint32_t* count,
        std::uint64_t* latest) noexcept = nullptr;
    // Empty value removes an optional attribute; SetText edits form values.
    GameUiResult (*SetAttribute)(void*,DocumentHandle,UiBytes id,UiBytes name,UiBytes value) noexcept = nullptr;
};
} // namespace tye::ui
