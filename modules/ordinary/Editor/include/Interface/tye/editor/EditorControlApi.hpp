#ifndef TYE_EDITOR_CONTROL_API_HPP
#define TYE_EDITOR_CONTROL_API_HPP

#include <array>
#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::editor {

inline constexpr std::uint32_t MaxWindows = 32;
inline constexpr std::uint32_t MaxWidgets = 512;
inline constexpr std::uint32_t MaxEvents = 256;
inline constexpr std::uint32_t MaxTextBytes = 256;

enum ResultCode : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Full = 3,
    Missing = 4,
    Exhausted = 5,
};

enum WidgetKind : std::uint32_t {
    Text = 1,
    Button = 2,
    TreeNode = 3,
    Section = 4,
    Property = 5,
    Vec3 = 6,
    TextField = 7,
    Checkbox = 8,
    Preview = 9,
    Heading = 10,
    ToolbarButton = 11,
    Choice = 12,
    Image = 13,
    Option = 14,
    DetailsPane = 15,
    FooterBar = 16,
    // Value carries canonical typed text; edits use SubmitText/EditText.
    FloatField = 17,
    UInt32Field = 18,
    UInt64Field = 19,
    BooleanField = 20,
    VectorField = 21,
    // Compact copied resource reference: Content is its name; Value is an
    // optional local preview image. Resource business identity stays in the project.
    ResourceReference = 22,
    // An action shown only in a tree item's right-click context menu.
    ContextAction = 23,
};

// Explicit presentation metadata, independent of names, ids and project types.
// Select on TextField uses Help for newline-separated choices. An empty
// submitted string restores the project default.
enum class WidgetVisual : std::uint32_t {
    Default, ResourceMain, ResourceField, Number, Float2, Float3, Float4,
    LinearRgb, LinearRgba, Boolean, Select, Note,
    ResourceCompact, LinearRgbBar, LinearRgbaBar, EntityName, RectPreview,
    // Copied TextField choices. MultiSelect lines start with +/- and submit
    // the requested operation (+name, -name, + or - for the complete set).
    MultiSelect, SelectRequired, AssetChoice,
};
enum class LeadingSlot : std::uint32_t { None, Spacer, Unbound, Bound, Unavailable };
// Optional copied row hints. They do not grant authoring permission or carry
// resource identity; the author owns the declaration and navigation target.
struct WidgetRowPresentation final {
    LeadingSlot Slot = LeadingSlot::None;
    bool HasRange = false;
    float Minimum = 0, Maximum = 0;
    friend bool operator==(const WidgetRowPresentation&, const WidgetRowPresentation&) = default;
};
enum class WidgetIcon : std::uint32_t { Cube, Move, File, Info, Link, Material, Camera, Light, Sky, World, Scene, Prefab };
struct WidgetPreview final {
    std::uint64_t Source = 0, CodeGeneration = 0;
    ModuleHandle Module{};
    WorldHandle World{};
    std::uint32_t Kind = 0; // 0 = none, 1 = mesh, 2 = material sphere.
    std::uint32_t MaterialIndex = 0;
    std::array<float,4> Orientation{0,0,0,1};
    friend bool operator==(const WidgetPreview&, const WidgetPreview&) = default;
};

struct TextInput final {
    const char* Bytes = nullptr;
    std::uint32_t Size = 0;
};

struct Rect final {
    float X = 0;
    float Y = 0;
    float Width = 0;
    float Height = 0;
};

struct Vec3Value final {
    float X = 0;
    float Y = 0;
    float Z = 0;
};

struct GizmoInput final {
    bool Enabled = false;
    std::uint64_t ViewIdentity = 0;
    std::uint64_t TargetLow = 0;
    std::uint64_t TargetHigh = 0;
    Vec3Value WorldPosition{};
    Vec3Value Position{};
    Vec3Value RotationDegrees{};
    Vec3Value Scale{};
    // Column-major world displacement for one local position unit per axis.
    float PositionAxisWorld[9]{};
    // Column-major world direction for each Euler rotation handle.
    float RotationAxisWorld[9]{};
    // Column-major world direction for each scale handle.
    float ScaleAxisWorld[9]{};
    float ClipFromWorld[16]{};
};

enum class WindowDockHint : std::uint32_t {
    Default = 0,
    Left = 1,
    Right = 2,
    Bottom = 3,
    Center = 4,
};

enum class WindowContentKind : std::uint32_t {
    Widgets = 0,
    Viewport = 1,
};

enum class WindowPresentation : std::uint32_t {
    Dockable = 0,
    Native = 1,
};

enum class WindowLayout : std::uint32_t {
    Flow = 0,
    ListDetail = 1,
    Inspector = 2,
    Hierarchy = 3,
    // Project-owned widgets plus Editor-owned presentation preferences.
    Settings = 4,
};

enum class EditorDataSpace : std::uint32_t { None, World, Blueprint };
enum class PanelBindingTrigger : std::uint32_t { None, EntitySelection, NodeSelection };

// The panel author describes its source. The host copies this value and
// finds a matching provider in the chosen data space.
struct PanelBinding final {
    EditorDataSpace Space = EditorDataSpace::None;
    PanelBindingTrigger Trigger = PanelBindingTrigger::None;
    friend constexpr bool operator==(PanelBinding, PanelBinding) noexcept = default;
};

inline constexpr bool ValidPanelBinding(PanelBinding binding) noexcept {
    return binding == PanelBinding{} ||
           binding == PanelBinding{EditorDataSpace::World, PanelBindingTrigger::EntitySelection} ||
           binding == PanelBinding{EditorDataSpace::Blueprint, PanelBindingTrigger::NodeSelection};
}

struct WindowInput final {
    std::uint64_t Id = 0;
    TextInput Title{};
    Rect Bounds{};
    // Stable singleton window declaration; visibility belongs to EditorWorld.
    TextInput MenuPath{};
    bool Closable = false;
    WindowDockHint Dock = WindowDockHint::Default;
    WindowContentKind Content = WindowContentKind::Widgets;
    // WindowSDL3 currently publishes Game=1 and World=2 presentation targets.
    std::uint64_t ViewIdentity = 0;
    // Optional author-owned target lock. Editor only routes the toggle intent.
    bool Lockable = false;
    bool LockEnabled = false;
    bool Locked = false;
    WindowPresentation Presentation = WindowPresentation::Dockable;
    bool InitiallyOpen = true;
    float MinWidth = 0;
    float MinHeight = 0;
    WindowLayout Layout = WindowLayout::Flow;
    // A new author request reveals/focuses this stable singleton. Repeating
    // the same serial preserves a user's later close and dock/float layout.
    std::uint64_t RevealSerial = 0;
    ModuleGenerationOwner RevealOwner{};
    std::uint64_t ContentIdentity = 0;
    PanelBinding Binding{};
};

enum HierarchySceneFlag : std::uint32_t {
    SceneControls = 1u,
    SceneHidden = 2u,
    SceneUnpickable = 4u,
    // Presentation warning: ECS relationship exists, but this entity has no local Transform.
    HierarchyWithoutTransform = 8u,
};

struct WidgetInput final {
    std::uint64_t WindowId = 0;
    std::uint64_t Id = 0;
    WidgetKind Kind = Text;
    TextInput Content{};
    bool Enabled = true;
    TextInput Value{};
    std::uint64_t Identity = 0;
    std::uint32_t Depth = 0;
    bool Selected = false;
    bool HasChildren = false;
    bool Expanded = true;
    Vec3Value Numeric{};
    // Opaque project-owned target identity, copied into accepted edit events.
    std::uint64_t TargetLow = 0;
    std::uint64_t TargetHigh = 0;
    std::uint32_t SceneFlags = 0;
    std::uint32_t DragKind = 0;
    std::uint32_t DropKinds = 0;
    std::uint64_t DragLow = 0;
    std::uint64_t DragHigh = 0;
    WidgetVisual Visual = WidgetVisual::Default;
    WidgetIcon Icon = WidgetIcon::Cube;
    WidgetPreview AssetPreview{};
    WidgetRowPresentation Row{};
    TextInput Help{};
};

struct FrameInput final {
    const WindowInput* Windows = nullptr;
    std::uint32_t WindowCount = 0;
    const WidgetInput* Widgets = nullptr;
    std::uint32_t WidgetCount = 0;
    GizmoInput Gizmo{};
};

struct WindowSnapshot final {
    std::uint64_t Id = 0;
    char Title[MaxTextBytes + 1]{};
    std::uint32_t TitleSize = 0;
    Rect Bounds{};
    char MenuPath[MaxTextBytes + 1]{};
    std::uint32_t MenuPathSize = 0;
    bool Closable = false;
    // Retained by EditorWorld across frame replacement for the same Id.
    bool Open = true;
    // Last focused workspace window; viewport input focus is routed by Window.
    bool Focused = false;
    // Changes only for an explicit reopen/focus action, not frame publication.
    std::uint64_t FocusSerial = 0;
    WindowDockHint Dock = WindowDockHint::Default;
    WindowContentKind Content = WindowContentKind::Widgets;
    std::uint64_t ViewIdentity = 0;
    bool Lockable = false;
    bool LockEnabled = false;
    bool Locked = false;
    WindowPresentation Presentation = WindowPresentation::Dockable;
    float MinWidth = 0;
    float MinHeight = 0;
    WindowLayout Layout = WindowLayout::Flow;
    std::uint64_t RevealSerial = 0;
    ModuleGenerationOwner RevealOwner{};
    std::uint64_t ContentIdentity = 0;
    PanelBinding Binding{};
};

struct WidgetSnapshot final {
    std::uint64_t WindowId = 0;
    std::uint64_t Id = 0;
    WidgetKind Kind = Text;
    char Content[MaxTextBytes + 1]{};
    std::uint32_t ContentSize = 0;
    bool Enabled = true;
    char Value[MaxTextBytes + 1]{};
    std::uint32_t ValueSize = 0;
    std::uint64_t Identity = 0;
    std::uint32_t Depth = 0;
    bool Selected = false;
    bool HasChildren = false;
    bool Expanded = true;
    Vec3Value Numeric{};
    std::uint64_t TargetLow = 0;
    std::uint64_t TargetHigh = 0;
    std::uint32_t SceneFlags = 0;
    std::uint32_t DragKind = 0;
    std::uint32_t DropKinds = 0;
    std::uint64_t DragLow = 0;
    std::uint64_t DragHigh = 0;
    WidgetVisual Visual = WidgetVisual::Default;
    WidgetIcon Icon = WidgetIcon::Cube;
    WidgetPreview AssetPreview{};
    WidgetRowPresentation Row{};
    char Help[MaxTextBytes + 1]{};
    std::uint32_t HelpSize = 0;
};

struct FrameStamp final {
    WorldHandle World{};
    ModuleGenerationOwner Owner{};
    std::uint64_t Instance = 0;
    std::uint64_t Revision = 0;

    friend bool operator==(const FrameStamp&, const FrameStamp&) = default;
};

struct SnapshotInfo final {
    FrameStamp Stamp{};
    std::uint32_t WindowCount = 0;
    std::uint32_t WidgetCount = 0;
    GizmoInput Gizmo{};
};

enum DragKind : std::uint32_t { DragScript = 1, DragEntity = 2, DragProjectFile = 4 };
struct DragPayload final {
    std::uint32_t Kind = 0;
    FrameStamp Source{};
    std::uint64_t Low = 0;
    std::uint64_t High = 0;
    char Text[MaxTextBytes+1]{};
    std::uint32_t TextSize = 0;
};

struct ButtonEvent final {
    FrameStamp Stamp{};
    std::uint64_t WindowId = 0;
    std::uint64_t WidgetId = 0;
    enum class Action : std::uint32_t {
        Activate = 1,
        ToggleExpanded = 2,
        CloseWindow = 3,
        ReopenWindow = 4,
        FocusWindow = 5,
        EditVec3 = 6,
        EditGizmoVec3 = 7,
        ToggleWindowLock = 8,
        EditText = 9,
        ToggleSceneVisibility = 10,
        ToggleScenePicking = 11,
        PickViewport = 12,
        Drop = 13,
        Undo = 14,
        Redo = 15,
        EndEdit = 16,
        SelectProjectFile = 17,
    };
    Action Kind = Action::Activate;
    // Window actions change the snapshot revision; widget actions do not.
    FrameStamp ResultStamp{};
    Vec3Value Numeric{};
    std::uint64_t TargetLow = 0;
    std::uint64_t TargetHigh = 0;
    std::uint32_t GizmoOperation = 0;
    std::uint32_t GizmoAxis = 0;
    char Text[MaxTextBytes + 1]{};
    std::uint32_t TextSize = 0;
    DragPayload Payload{};
};

struct AuthorState final {
    std::uint32_t StructSize=sizeof(AuthorState),Unsaved=0,Pending=0,Reserved=0;
};
struct EditorAuthorControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.editor.author.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 22;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId(
        "tye.editor.author.control.v22;CopiedRowPresentation;BoundedHelp;RevealSerial.OwnerGeneration;ContentIdentity.ResetView;ResourceNavigation;ProjectFileSelection;CopiedPresentation;SourcePreview.BasisQuaternion;CopiedDragDrop;SettingsLayout;AuthorHistoryIntents;NestedProperties;ResourceReference;CopiedAuthorState;PanelBinding");

    // Whole-frame replacement. Input text and arrays are copied before return.
    std::uint32_t (*SubmitFrame)(void*, const FrameInput*) noexcept = nullptr;
    // FIFO delivery to workspace script. Missing leaves output untouched.
    std::uint32_t (*PopEvent)(void*, ButtonEvent*) noexcept = nullptr;
    // Publishes completion of this author's consumed input as well as its
    // current unsaved/in-flight status. A new edit is pending until this call.
    std::uint32_t (*SetAuthorState)(void*,const AuthorState*)noexcept=nullptr;
};

struct EditorSnapshotControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.editor.snapshot.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 20;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId(
        "tye.editor.snapshot.control.v20;CopiedRowPresentation;BoundedHelp;RevealSerial.OwnerGeneration;ContentIdentity.ResetView;ResourceNavigation;CopiedPresentation;SourcePreview.BasisQuaternion;CopiedDragDrop;SettingsLayout;NestedProperties;ResourceReference;PanelBinding");

    std::uint32_t (*DescribeSnapshot)(void*, SnapshotInfo*) noexcept = nullptr;
    // Reads one complete version; short buffers leave all outputs untouched.
    std::uint32_t (*ReadSnapshot)(void*, WindowSnapshot*, std::uint32_t,
                                  WidgetSnapshot*, std::uint32_t,
                                  SnapshotInfo*) noexcept = nullptr;
};

struct EditorInputControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.editor.input.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 19;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId(
        "tye.editor.input.control.v19;CopiedRowPresentation;BoundedHelp;RevealSerial.OwnerGeneration;ContentIdentity.ResetView;ResourceNavigation;CopiedPresentation;SourcePreview.BasisQuaternion;CopiedDragDrop;SettingsLayout;NestedProperties;ResourceReference");

    // Only an enabled button or tree node in the current frame may issue an event.
    std::uint32_t (*SubmitButton)(void*, FrameStamp, std::uint64_t,
                                  std::uint64_t) noexcept = nullptr;
    std::uint32_t (*SubmitTreeToggle)(void*, FrameStamp, std::uint64_t,
                                      std::uint64_t) noexcept = nullptr;
    std::uint32_t (*SubmitVec3)(void*, FrameStamp, std::uint64_t,
                                std::uint64_t, Vec3Value) noexcept = nullptr;
    // Window actions have WidgetId=0 in the author event queue. A prior
    // revision from the same World/owner/instance is allowed; the current
    // window state is rechecked before the action is committed.
    std::uint32_t (*SubmitWindowAction)(void*, FrameStamp, std::uint64_t,
        ButtonEvent::Action) noexcept = nullptr;
    // Values are absolute local Position, RotationDegrees or Scale, not deltas.
    std::uint32_t (*SubmitGizmoVec3)(void*, FrameStamp, std::uint64_t,
        std::uint64_t, std::uint32_t, std::uint32_t,
        Vec3Value) noexcept = nullptr;
    std::uint32_t (*SubmitText)(void*, FrameStamp, std::uint64_t,
        std::uint64_t, TextInput) noexcept = nullptr;
    std::uint32_t (*SubmitTreeSceneAction)(void*, FrameStamp, std::uint64_t,
        std::uint64_t, ButtonEvent::Action) noexcept = nullptr;
    std::uint32_t (*SubmitViewportPick)(void*, FrameStamp, std::uint64_t,
        Vec3Value) noexcept = nullptr;
    std::uint32_t (*SubmitDrop)(void*, FrameStamp, std::uint64_t, std::uint64_t, const DragPayload*) noexcept = nullptr;
};

}  // namespace tye::editor

#endif
