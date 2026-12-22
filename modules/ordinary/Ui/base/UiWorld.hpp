#ifndef TYE_UI_PRIVATE_WORLD_HPP
#define TYE_UI_PRIVATE_WORLD_HPP

#include <Ui/include/Interface/tye/ui/UiControlApi.hpp>

#include <mutex>
#include <vector>

namespace tye::ui {

class World final {
public:
    World(WorldHandle world, ModuleGenerationOwner owner);
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t Create(NodeHandle parent, const NodeDesc* desc,
                         NodeHandle* output) noexcept;
    std::uint32_t Update(NodeHandle handle, const NodeDesc* desc) noexcept;
    std::uint32_t Destroy(NodeHandle handle) noexcept;
    std::uint32_t Hit(float x, float y, NodeHandle* output) const noexcept;
    std::uint32_t Focus(NodeHandle handle) noexcept;
    std::uint32_t PointerDown(float x, float y,
                              PointerResult* output) noexcept;
    std::uint32_t Describe(SnapshotInfo* info) const noexcept;
    std::uint32_t Read(NodeSnapshot* output, std::uint32_t capacity,
                       SnapshotInfo* info) const noexcept;
    void Reset() noexcept;

private:
    struct Node final {
        NodeHandle Handle{};
        NodeHandle Parent{};
        NodeDesc Desc{};
        std::uint32_t Depth = 1;
        // Derived from Parent in the creation-ordered dense array. Parents
        // precede children; subtree compaction remaps this index in one pass.
        std::uint32_t ParentIndex = MaxNodes;
    };

    bool Owns(NodeHandle handle) const noexcept;
    const Node* Find(NodeHandle handle) const noexcept;
    const NodeSnapshot* FindSnapshot(NodeHandle handle) const noexcept;
    NodeHandle HitUnlocked(float x, float y) const noexcept;
    void Publish() noexcept;

    WorldHandle _world;
    ModuleGenerationOwner _owner;
    std::uint64_t _instance = 0;
    std::uint64_t _nextSerial = 1;
    mutable std::mutex _mutex;
    std::vector<Node> _nodes;
    std::vector<NodeSnapshot> _published;
    SnapshotInfo _info{};
};

}  // namespace tye::ui

#endif
