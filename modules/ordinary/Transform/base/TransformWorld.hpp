#ifndef TYE_TRANSFORM_PRIVATE_WORLD_HPP
#define TYE_TRANSFORM_PRIVATE_WORLD_HPP

#include <Transform/include/Interface/tye/transform/TransformApi.h>
#include <Transform/include/Interface/tye/transform/TransformAuthoringApi.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <vector>

namespace tye::transform {

class World final {
public:
    World(std::uint32_t index, std::uint32_t generation);

    std::uint32_t SetLocal(const TyeTransformHierarchyV1* hierarchy, const void* context,
                           TyeTransformNodeV4 entity,
                           const TyeTransformTrsV3* local) noexcept;
    std::uint32_t GetLocal(const TyeTransformHierarchyV1* hierarchy, const void* context,
                           TyeTransformNodeV4 entity,
                           TyeTransformTrsV3* out) const noexcept;
    std::uint32_t GetWorld(const TyeTransformHierarchyV1* hierarchy, const void* context,
                           TyeTransformNodeV4 entity,
                           TyeTransformTrsV3* out) const noexcept;
    std::uint32_t Propagate(const TyeTransformHierarchyV1* hierarchy, const void* context,
                            std::uint32_t* changed) noexcept;
    std::vector<std::uint8_t> Capture() const;
    std::uint32_t Restore(const void* data, std::size_t bytes) noexcept;
    std::uint32_t PrepareAuthoring(const TyeTransformHierarchyV1*,const void*,
        const TyeTransformAuthoringValueV1*,std::uint32_t,const TyeTransformNodeV4*,std::uint32_t,
        TyeTransformAuthoringTokenV1*) noexcept;
    std::uint32_t ReadyAuthoring(TyeTransformAuthoringTokenV1) const noexcept;
    std::uint32_t AdoptAuthoring(TyeTransformAuthoringTokenV1) noexcept;
    std::uint32_t AbortAuthoring(TyeTransformAuthoringTokenV1) noexcept;

private:
    struct Entry {
        TyeTransformNodeV4 Entity{};
        TyeTransformTrsV3 Local{};
        TyeTransformTrsV3 World{};
        bool Dirty = true;
        bool HasWorld = false;
    };

    using Entries = std::map<std::uint32_t, Entry>;
    static constexpr auto NoNode = std::numeric_limits<std::size_t>::max();
    enum class SolveState : std::uint8_t { Pending, Visiting, Complete };
    struct SolveNode {
        TyeTransformNodeV4 Entity{};
        Entry* Transform = nullptr;
        TyeTransformTrsV3 World{};
        std::size_t Parent = NoNode;
        SolveState State = SolveState::Pending;
        bool Dirty = false;
    };

    bool MatchesWorld(TyeTransformNodeV4 entity) const noexcept;
    std::size_t StageNode(TyeTransformNodeV4 entity);

    std::uint32_t _worldIndex;
    std::uint32_t _worldGeneration;
    Entries _entries;
    // Storage is reused, but topology and solve state are rebuilt for each call.
    std::vector<SolveNode> _solveNodes;
    std::vector<std::uint32_t> _solveIndex;
    std::vector<std::size_t> _solvePath;
    std::vector<Entries::iterator> _retired;
    std::unique_ptr<World> _authorCandidate;
    std::uint64_t _nextAuthoring=1,_authoring=0;
};

std::uint32_t ComputeKeepWorldLocal(
    const TyeTransformTrsV3* desiredWorld,
    const TyeTransformTrsV3* newParentWorld,
    TyeTransformTrsV3* outLocal) noexcept;
const TyeTransformWorldApiV4& Api() noexcept;
const TyeTransformAuthoringApiV1& AuthoringApi() noexcept;

}  // namespace tye::transform

#endif
