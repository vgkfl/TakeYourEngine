#ifndef TYE_SCENE_DOCUMENT_PRIVATE_WORLD_HPP
#define TYE_SCENE_DOCUMENT_PRIVATE_WORLD_HPP

#include <SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp>

#include <mutex>
#include <vector>

namespace tye::scene_document {

class World final {
public:
    World() = default;
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t Replace(const DocumentInput* input) noexcept;
    std::uint32_t Import(const std::uint8_t* bytes, std::uint32_t size) noexcept;
    std::uint32_t Describe(SnapshotInfo* info) const noexcept;
    std::uint32_t Export(std::uint8_t* bytes, std::uint32_t capacity,
                         SnapshotInfo* info) const noexcept;
    void Reset() noexcept;

private:
    struct Record final {
        AuthoredId Owner{};
        std::uint64_t Type = 0;
        std::uint32_t Schema = 0;
        std::vector<std::uint8_t> Bytes;
    };
    struct Document final {
        AuthoredId Id{};
        DocumentKind Kind = Scene;
        std::vector<Node> Nodes;
        std::vector<Record> Records;
        std::vector<Reference> References;
        std::uint32_t EncodedBytes = 0;
    };

    static std::uint32_t Validate(Document& document);
    std::uint32_t Commit(Document&& document) noexcept;
    SnapshotInfo Info() const noexcept;

    mutable std::mutex _mutex;
    Document _document{};
    std::uint64_t _revision = 0;
};

} // namespace tye::scene_document

#endif
