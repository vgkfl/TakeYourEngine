#ifndef TYE_UI_CONTROL_API_HPP
#define TYE_UI_CONTROL_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::ui {

inline constexpr std::uint32_t MaxNodes = 512;
inline constexpr std::uint32_t MaxDepth = 32;

enum ResultCode : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Full = 3,
    Missing = 4,
    Exhausted = 5,
};

struct Rect final {
    float X = 0;
    float Y = 0;
    float Width = 0;
    float Height = 0;
};

struct NodeHandle final {
    WorldHandle World{};
    ModuleGenerationOwner Owner{};
    std::uint64_t Instance = 0;
    std::uint64_t Serial = 0;

    friend bool operator==(const NodeHandle&, const NodeHandle&) = default;
};

struct NodeDesc final {
    Rect Local{};
    bool Visible = true;
    bool Enabled = true;
    bool Focusable = false;
};

struct NodeSnapshot final {
    NodeHandle Handle{};
    NodeHandle Parent{};
    Rect Absolute{};
    Rect Clip{};
    bool Visible = false;
    bool Enabled = false;
    bool Focusable = false;
};

struct SnapshotInfo final {
    std::uint64_t Revision = 0;
    std::uint32_t Count = 0;
    NodeHandle Focus{};
};

struct PointerResult final {
    NodeHandle Hit{};
    NodeHandle Focus{};
    std::uint64_t Revision = 0;
};

struct UiControlApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.ui.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash = 0x948c391ae17703b2ull;

    // A default parent creates a root. Descriptors are copied, never borrowed.
    std::uint32_t (*CreateNode)(void*, NodeHandle, const NodeDesc*,
                                NodeHandle*) noexcept = nullptr;
    std::uint32_t (*UpdateNode)(void*, NodeHandle,
                                const NodeDesc*) noexcept = nullptr;
    // Removes the whole subtree and clears its focus if necessary.
    std::uint32_t (*DestroyNode)(void*, NodeHandle) noexcept = nullptr;
    // Coordinates are in the same space as root-node rectangles.
    std::uint32_t (*HitTest)(void*, float, float, NodeHandle*) noexcept = nullptr;
    std::uint32_t (*SetFocus)(void*, NodeHandle) noexcept = nullptr;
    // The caller routes an input intent; Ui never owns an input callback.
    std::uint32_t (*PointerDown)(void*, float, float,
                                 PointerResult*) noexcept = nullptr;
    std::uint32_t (*DescribeSnapshot)(void*, SnapshotInfo*) noexcept = nullptr;
    // A complete caller-owned copy; short buffers leave both outputs untouched.
    std::uint32_t (*ReadSnapshot)(void*, NodeSnapshot*, std::uint32_t,
                                  SnapshotInfo*) noexcept = nullptr;
};

}  // namespace tye::ui

#endif
