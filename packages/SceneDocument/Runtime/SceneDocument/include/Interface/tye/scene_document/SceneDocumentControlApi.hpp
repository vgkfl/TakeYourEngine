#ifndef TYE_SCENE_DOCUMENT_CONTROL_API_HPP
#define TYE_SCENE_DOCUMENT_CONTROL_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::scene_document {

inline constexpr std::uint32_t MaxNodes = 4096;
inline constexpr std::uint32_t MaxRecords = 16384;
inline constexpr std::uint32_t MaxReferences = 16384;
inline constexpr std::uint32_t MaxRecordBytes = 1024 * 1024;
inline constexpr std::uint32_t MaxPayloadBytes = 8 * 1024 * 1024;
inline constexpr std::uint32_t MaxEncodedBytes = 16 * 1024 * 1024;

enum ResultCode : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Full = 3,
    Missing = 4,
    Exhausted = 5,
    NoMemory = 6,
};

enum DocumentKind : std::uint32_t {
    Scene = 1,
    Prefab = 2,
};

struct AuthoredId final {
    std::uint64_t High = 0;
    std::uint64_t Low = 0;

    constexpr bool IsValid() const noexcept { return High || Low; }
    friend bool operator==(const AuthoredId&, const AuthoredId&) = default;
};

struct Node final {
    AuthoredId Id{};
    AuthoredId Parent{}; // Zero means a root.
    char Name[64]{};     // NUL-terminated UTF-8, not a runtime entity ID.
};

struct RecordInput final {
    AuthoredId Owner{};
    std::uint64_t Type = 0;
    std::uint32_t Schema = 0;
    const std::uint8_t* Bytes = nullptr;
    std::uint32_t Size = 0;
};

struct Reference final {
    AuthoredId Source{};
    AuthoredId Target{};
    std::uint32_t Required = 0;
};

struct DocumentInput final {
    AuthoredId Id{};
    DocumentKind Kind = Scene;
    const Node* Nodes = nullptr;
    std::uint32_t NodeCount = 0;
    const RecordInput* Records = nullptr;
    std::uint32_t RecordCount = 0;
    const Reference* References = nullptr;
    std::uint32_t ReferenceCount = 0;
};

struct SnapshotInfo final {
    AuthoredId Id{};
    DocumentKind Kind = Scene;
    std::uint64_t Revision = 0;
    std::uint32_t NodeCount = 0;
    std::uint32_t RecordCount = 0;
    std::uint32_t ReferenceCount = 0;
    std::uint32_t EncodedBytes = 0;
};

struct SceneDocumentControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.scene_document.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash = 0xd43a124c6967f105ull;

    // Whole-document, transactional replacement; no input pointer is retained.
    std::uint32_t (*Replace)(void*, const DocumentInput*) noexcept = nullptr;
    std::uint32_t (*Import)(void*, const std::uint8_t*, std::uint32_t) noexcept = nullptr;
    std::uint32_t (*Describe)(void*, SnapshotInfo*) noexcept = nullptr;
    // Encodes a complete caller-owned copy. Short/invalid buffers remain untouched.
    std::uint32_t (*Export)(void*, std::uint8_t*, std::uint32_t,
                            SnapshotInfo*) noexcept = nullptr;
};

} // namespace tye::scene_document

#endif
