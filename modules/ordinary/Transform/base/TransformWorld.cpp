#include "TransformWorld.hpp"
#include <Transform/include/Support/tye/transform/TrsValidation.hpp>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
#include <set>

namespace tye::transform {
namespace {

constexpr std::uint64_t SnapshotMagic = 0x5459455452533033ull;
constexpr std::uint32_t MaxSlots = 0x000ffffeu;
constexpr double MinimumInvertibleScale = 1e-12;

struct SnapshotHeader {
    std::uint64_t Magic;
    std::uint32_t WorldIndex;
    std::uint32_t WorldGeneration;
    std::uint32_t EntryCount;
    std::uint32_t Reserved;
};

struct SnapshotEntry {
    TyeTransformNodeV4 Entity;
    TyeTransformTrsV3 Local;
    TyeTransformTrsV3 World;
    std::uint32_t HasWorld;
    std::uint32_t Reserved;
};

static_assert(sizeof(TyeTransformTrsV3) == 40 && alignof(TyeTransformTrsV3) == 4);
static_assert(sizeof(SnapshotEntry) == 104);

TyeTransformTrsV3 Identity() noexcept {
    return {{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
}

bool Empty(TyeTransformNodeV4 entity) noexcept {
    return entity.WorldIndex == 0 && entity.WorldGeneration == 0 &&
           entity.Slot == 0 && entity.Generation == 0;
}

bool ValidHierarchy(const TyeTransformHierarchyV1* hierarchy, const void* world) noexcept {
    return hierarchy && world && hierarchy->StructSize >= sizeof(*hierarchy) &&
           hierarchy->Version == 1 && hierarchy->ContractHash == TYE_TRANSFORM_HIERARCHY_HASH_V1 &&
           hierarchy->Alive && hierarchy->Parent && hierarchy->Count;
}

bool Normalize(TyeTransformTrsV3& value) noexcept { return NormalizeTrs(value); }

TyeTransformVec3V3 Add(TyeTransformVec3V3 a,
                       TyeTransformVec3V3 b) noexcept {
    return {a.X + b.X, a.Y + b.Y, a.Z + b.Z};
}

TyeTransformVec3V3 Subtract(TyeTransformVec3V3 a,
                            TyeTransformVec3V3 b) noexcept {
    return {a.X - b.X, a.Y - b.Y, a.Z - b.Z};
}

TyeTransformVec3V3 Multiply(TyeTransformVec3V3 a,
                            TyeTransformVec3V3 b) noexcept {
    return {a.X * b.X, a.Y * b.Y, a.Z * b.Z};
}

TyeTransformVec3V3 Cross(TyeTransformVec3V3 a,
                         TyeTransformVec3V3 b) noexcept {
    return {a.Y * b.Z - a.Z * b.Y,
            a.Z * b.X - a.X * b.Z,
            a.X * b.Y - a.Y * b.X};
}

TyeTransformVec3V3 Rotate(TyeTransformQuatV3 q,
                          TyeTransformVec3V3 value) noexcept {
    const TyeTransformVec3V3 axis{q.X, q.Y, q.Z};
    const auto crossed = Cross(axis, value);
    const TyeTransformVec3V3 twice{2 * crossed.X, 2 * crossed.Y,
                                   2 * crossed.Z};
    const auto twiceCrossed = Cross(axis, twice);
    return {value.X + q.W * twice.X + twiceCrossed.X,
            value.Y + q.W * twice.Y + twiceCrossed.Y,
            value.Z + q.W * twice.Z + twiceCrossed.Z};
}

TyeTransformQuatV3 Multiply(TyeTransformQuatV3 a,
                            TyeTransformQuatV3 b) noexcept {
    return {a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
            a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
            a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W,
            a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z};
}

bool Compose(const TyeTransformTrsV3& parent,
             const TyeTransformTrsV3& local,
             TyeTransformTrsV3& output) noexcept {
    output.Position = Add(parent.Position,
                          Rotate(parent.Rotation,
                                 Multiply(parent.Scale, local.Position)));
    output.Rotation = Multiply(parent.Rotation, local.Rotation);
    output.Scale = Multiply(parent.Scale, local.Scale);
    return Normalize(output);
}

bool Equal(const TyeTransformTrsV3& a,
           const TyeTransformTrsV3& b) noexcept {
    return a.Position.X == b.Position.X &&
           a.Position.Y == b.Position.Y &&
           a.Position.Z == b.Position.Z &&
           a.Rotation.X == b.Rotation.X &&
           a.Rotation.Y == b.Rotation.Y &&
           a.Rotation.Z == b.Rotation.Z &&
           a.Rotation.W == b.Rotation.W &&
           a.Scale.X == b.Scale.X && a.Scale.Y == b.Scale.Y &&
           a.Scale.Z == b.Scale.Z;
}

}  // namespace

World::World(std::uint32_t index, std::uint32_t generation)
    : _worldIndex(index), _worldGeneration(generation) {
    if (generation == 0) throw std::invalid_argument("Transform World generation is zero");
}

bool World::MatchesWorld(TyeTransformNodeV4 entity) const noexcept {
    return entity.WorldIndex == _worldIndex &&
           entity.WorldGeneration == _worldGeneration &&
           entity.Slot != 0 && entity.Generation != 0;
}

std::size_t World::StageNode(TyeTransformNodeV4 entity) {
    if (entity.Slot > MaxSlots)
        throw std::length_error("Transform entity slot exceeds capacity");
    if (entity.Slot >= _solveIndex.size())
        _solveIndex.resize(static_cast<std::size_t>(entity.Slot) + 1);
    const auto stored = _solveIndex[entity.Slot];
    if (stored != 0 && stored <= _solveNodes.size() &&
        _solveNodes[stored - 1].Entity.Slot == entity.Slot)
        return stored - 1;
    // The packed-node check invalidates index entries left by earlier calls.
    const auto index = _solveNodes.size();
    _solveNodes.push_back(SolveNode{.Entity = entity});
    _solveIndex[entity.Slot] = static_cast<std::uint32_t>(index + 1);
    return index;
}

std::uint32_t World::SetLocal(const TyeTransformHierarchyV1* hierarchy,
                              const void* context, TyeTransformNodeV4 entity,
                              const TyeTransformTrsV3* local) noexcept {
    if (_authorCandidate || !ValidHierarchy(hierarchy, context) || !local) return TYE_TRANSFORM_INVALID_V3;
    if (!MatchesWorld(entity) || !hierarchy->Alive(context, entity))
        return TYE_TRANSFORM_STALE_V3;
    auto normalized = *local;
    if (!Normalize(normalized)) return TYE_TRANSFORM_INVALID_V3;
    try {
        const auto found = _entries.find(entity.Slot);
        if (found != _entries.end() &&
            found->second.Entity.Generation == entity.Generation) {
            found->second.Local = normalized;
            found->second.Dirty = true;
        } else {
            _entries.insert_or_assign(entity.Slot,
                Entry{entity, normalized, Identity(), true, false});
        }
        return TYE_TRANSFORM_OK_V3;
    } catch (...) { return TYE_TRANSFORM_EXCEPTION_V3; }
}

std::uint32_t World::GetLocal(const TyeTransformHierarchyV1* hierarchy,
                              const void* context, TyeTransformNodeV4 entity,
                              TyeTransformTrsV3* out) const noexcept {
    if (!ValidHierarchy(hierarchy, context) || !out) return TYE_TRANSFORM_INVALID_V3;
    if (!MatchesWorld(entity) || !hierarchy->Alive(context, entity))
        return TYE_TRANSFORM_STALE_V3;
    const auto found = _entries.find(entity.Slot);
    if (found == _entries.end() || found->second.Entity.Generation != entity.Generation)
        return TYE_TRANSFORM_MISSING_V3;
    *out = found->second.Local;
    return TYE_TRANSFORM_OK_V3;
}

std::uint32_t World::GetWorld(const TyeTransformHierarchyV1* hierarchy,
                              const void* context, TyeTransformNodeV4 entity,
                              TyeTransformTrsV3* out) const noexcept {
    if (!ValidHierarchy(hierarchy, context) || !out) return TYE_TRANSFORM_INVALID_V3;
    if (!MatchesWorld(entity) || !hierarchy->Alive(context, entity))
        return TYE_TRANSFORM_STALE_V3;
    const auto found = _entries.find(entity.Slot);
    if (found == _entries.end() || found->second.Entity.Generation != entity.Generation)
        return TYE_TRANSFORM_MISSING_V3;
    if (!found->second.HasWorld) return TYE_TRANSFORM_MISSING_V3;
    *out = found->second.World;
    return TYE_TRANSFORM_OK_V3;
}

std::uint32_t World::Propagate(const TyeTransformHierarchyV1* hierarchy,
                               const void* context,
                               std::uint32_t* changed) noexcept {
    if (_authorCandidate || !ValidHierarchy(hierarchy, context) || !changed) return TYE_TRANSFORM_INVALID_V3;
    try {
        _solveNodes.clear();
        _solvePath.clear();
        _retired.clear();
        _solveNodes.reserve(_entries.size());
        for (auto it = _entries.begin(); it != _entries.end(); ++it) {
            if (!MatchesWorld(it->second.Entity) ||
                !hierarchy->Alive(context, it->second.Entity)) {
                _retired.push_back(it);
            } else {
                const auto index = StageNode(it->second.Entity);
                _solveNodes[index].Transform = &it->second;
            }
        }
        const auto transformCount = _solveNodes.size();
        const auto maximumDepth = static_cast<std::size_t>(hierarchy->Count(context)) + 1;
        for (std::size_t index = 0; index < transformCount; ++index) {
            auto current = index;
            while (_solveNodes[current].State != SolveState::Complete) {
                if (_solveNodes[current].State == SolveState::Visiting)
                    return TYE_TRANSFORM_INVALID_V3;
                if (_solvePath.size() > maximumDepth) return TYE_TRANSFORM_STALE_V3;
                _solveNodes[current].State = SolveState::Visiting;
                _solvePath.push_back(current);
                TyeTransformNodeV4 parent{};
                if (hierarchy->Parent(context, _solveNodes[current].Entity, &parent) !=
                    TYE_TRANSFORM_OK_V3) return TYE_TRANSFORM_STALE_V3;
                if (Empty(parent)) break;
                if (!MatchesWorld(parent) || !hierarchy->Alive(context, parent))
                    return TYE_TRANSFORM_STALE_V3;
                const auto parentIndex = StageNode(parent);
                if (_solveNodes[parentIndex].Entity.Generation != parent.Generation)
                    return TYE_TRANSFORM_STALE_V3;
                _solveNodes[current].Parent = parentIndex;
                current = parentIndex;
            }
            // Unwind indices, not references: discovering ancestors may grow nodes.
            while (!_solvePath.empty()) {
                auto& node = _solveNodes[_solvePath.back()];
                const auto parentWorld = node.Parent == NoNode
                    ? Identity() : _solveNodes[node.Parent].World;
                const auto local = node.Transform ? node.Transform->Local : Identity();
                if (!Compose(parentWorld, local, node.World))
                    return TYE_TRANSFORM_INVALID_V3;
                // Resolve inherited dirtiness once on the current committed
                // hierarchy, including ancestors with no Transform of their own.
                node.Dirty = (node.Transform && node.Transform->Dirty) ||
                    (node.Parent != NoNode && _solveNodes[node.Parent].Dirty);
                node.State = SolveState::Complete;
                _solvePath.pop_back();
            }
        }
        // No throwing work remains. Publish all results and retire stale entries together.
        std::uint32_t updated = 0;
        for (std::size_t index = 0; index < transformCount; ++index) {
            const auto& node = _solveNodes[index];
            auto& entry = *node.Transform;
            if (node.Dirty || !entry.HasWorld || !Equal(entry.World, node.World))
                ++updated;
            entry.World = node.World;
            entry.Dirty = false;
            entry.HasWorld = true;
        }
        for (const auto entry : _retired) _entries.erase(entry);
        *changed = updated;
        return TYE_TRANSFORM_OK_V3;
    } catch (...) { return TYE_TRANSFORM_EXCEPTION_V3; }
}

std::vector<std::uint8_t> World::Capture() const {
    const SnapshotHeader header{SnapshotMagic, _worldIndex,
                                _worldGeneration,
                                static_cast<std::uint32_t>(_entries.size()), 0};
    std::vector<std::uint8_t> bytes(sizeof(header) +
                                    _entries.size() * sizeof(SnapshotEntry));
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::size_t index = 0;
    for (const auto& [slot, entry] : _entries) {
        static_cast<void>(slot);
        const SnapshotEntry record{entry.Entity, entry.Local, entry.World,
                                   entry.HasWorld ? 1u : 0u, 0};
        std::memcpy(bytes.data() + sizeof(header) + index * sizeof(record),
                    &record, sizeof(record));
        ++index;
    }
    return bytes;
}

std::uint32_t World::Restore(const void* data, std::size_t bytes) noexcept {
    if (_authorCandidate || !data || bytes < sizeof(SnapshotHeader)) return TYE_TRANSFORM_INVALID_V3;
    SnapshotHeader header{};
    std::memcpy(&header, data, sizeof(header));
    if (header.Magic != SnapshotMagic || header.WorldIndex != _worldIndex ||
        header.WorldGeneration != _worldGeneration || header.Reserved != 0 ||
        header.EntryCount > MaxSlots ||
        bytes != sizeof(header) +
                     static_cast<std::size_t>(header.EntryCount) *
                         sizeof(SnapshotEntry))
        return TYE_TRANSFORM_LAYOUT_V3;
    try {
        std::map<std::uint32_t, Entry> next;
        for (std::uint32_t index = 0; index < header.EntryCount; ++index) {
            SnapshotEntry record{};
            std::memcpy(&record,
                        static_cast<const std::uint8_t*>(data) +
                            sizeof(header) + index * sizeof(record),
                        sizeof(record));
            if (!MatchesWorld(record.Entity) ||
                record.Entity.Slot > MaxSlots ||
                record.HasWorld > 1 || record.Reserved != 0 ||
                !Normalize(record.Local) || !Normalize(record.World) ||
                !next.emplace(record.Entity.Slot,
                              Entry{record.Entity, record.Local,
                                    record.World, true,
                                    record.HasWorld != 0}).second)
                return TYE_TRANSFORM_LAYOUT_V3;
        }
        _entries.swap(next);
        return TYE_TRANSFORM_OK_V3;
    } catch (...) { return TYE_TRANSFORM_EXCEPTION_V3; }
}

std::uint32_t ComputeKeepWorldLocal(
    const TyeTransformTrsV3* desiredWorld,
    const TyeTransformTrsV3* newParentWorld,
    TyeTransformTrsV3* outLocal) noexcept {
    if (!desiredWorld || !outLocal) return TYE_TRANSFORM_INVALID_V3;
    auto desired = *desiredWorld;
    auto parent = newParentWorld ? *newParentWorld : Identity();
    if (!Normalize(desired) || !Normalize(parent))
        return TYE_TRANSFORM_INVALID_V3;
    if (std::abs(parent.Scale.X) < MinimumInvertibleScale ||
        std::abs(parent.Scale.Y) < MinimumInvertibleScale ||
        std::abs(parent.Scale.Z) < MinimumInvertibleScale)
        return TYE_TRANSFORM_SINGULAR_V3;
    const TyeTransformQuatV3 inverseRotation{
        -parent.Rotation.X, -parent.Rotation.Y,
        -parent.Rotation.Z, parent.Rotation.W};
    const auto offset = Rotate(inverseRotation,
                               Subtract(desired.Position, parent.Position));
    TyeTransformTrsV3 local{
        {offset.X / parent.Scale.X,
         offset.Y / parent.Scale.Y,
         offset.Z / parent.Scale.Z},
        Multiply(inverseRotation, desired.Rotation),
        {desired.Scale.X / parent.Scale.X,
         desired.Scale.Y / parent.Scale.Y,
         desired.Scale.Z / parent.Scale.Z}};
    if (!Normalize(local)) return TYE_TRANSFORM_INVALID_V3;
    *outLocal = local;
    return TYE_TRANSFORM_OK_V3;
}

std::uint32_t World::PrepareAuthoring(const TyeTransformHierarchyV1* hierarchy,const void* context,
    const TyeTransformAuthoringValueV1* values,std::uint32_t count,
    const TyeTransformNodeV4* removed,std::uint32_t removedCount,TyeTransformAuthoringTokenV1* output) noexcept {
    if(_authorCandidate || !output || !ValidHierarchy(hierarchy,context) || count>MaxSlots || removedCount>MaxSlots ||
        (count && !values) || (removedCount && !removed))return TYE_TRANSFORM_INVALID_V3;
    const auto identity=TakeIdentity(_nextAuthoring);
    if(!identity)return TYE_TRANSFORM_INVALID_V3;
    try {
        auto candidate=std::make_unique<World>(_worldIndex,_worldGeneration);
        candidate->_entries=_entries;
        std::set<std::uint32_t> seen;
        for(std::uint32_t i=0;i<removedCount;++i) {
            const auto node=removed[i];const auto found=candidate->_entries.find(node.Slot);
            if(!MatchesWorld(node) || !seen.insert(node.Slot).second)return TYE_TRANSFORM_INVALID_V3;
            if(found!=candidate->_entries.end()) {
                if(found->second.Entity.Generation!=node.Generation)return TYE_TRANSFORM_STALE_V3;
                candidate->_entries.erase(found);
            }
        }
        for(std::uint32_t i=0;i<count;++i) {
            const auto& value=values[i];
            if(!seen.insert(value.Node.Slot).second)return TYE_TRANSFORM_INVALID_V3;
            const auto result=candidate->SetLocal(hierarchy,context,value.Node,&value.Local);
            if(result!=TYE_TRANSFORM_OK_V3)return result;
        }
        std::uint32_t changed=0;
        const auto propagated=candidate->Propagate(hierarchy,context,&changed);
        if(propagated!=TYE_TRANSFORM_OK_V3)return propagated;
        _authorCandidate=std::move(candidate);_authoring=identity;
        *output={identity,_worldIndex,_worldGeneration};
        return TYE_TRANSFORM_OK_V3;
    }catch(...){return TYE_TRANSFORM_EXCEPTION_V3;}
}
std::uint32_t World::ReadyAuthoring(TyeTransformAuthoringTokenV1 token) const noexcept {
    return _authorCandidate && token.Value==_authoring && token.WorldIndex==_worldIndex &&
        token.WorldGeneration==_worldGeneration?TYE_TRANSFORM_OK_V3:TYE_TRANSFORM_INVALID_V3;
}
std::uint32_t World::AdoptAuthoring(TyeTransformAuthoringTokenV1 token) noexcept {
    if(ReadyAuthoring(token)!=TYE_TRANSFORM_OK_V3)return TYE_TRANSFORM_INVALID_V3;
    auto candidate=std::move(_authorCandidate);
    _solveNodes.clear();_solvePath.clear();_retired.clear();
    _entries.swap(candidate->_entries);_authoring=0;
    return TYE_TRANSFORM_OK_V3;
}
std::uint32_t World::AbortAuthoring(TyeTransformAuthoringTokenV1 token) noexcept {
    if(ReadyAuthoring(token)!=TYE_TRANSFORM_OK_V3)return TYE_TRANSFORM_INVALID_V3;
    _authorCandidate.reset();_authoring=0;return TYE_TRANSFORM_OK_V3;
}
const TyeTransformAuthoringApiV1& AuthoringApi() noexcept {
    static const TyeTransformAuthoringApiV1 api{
        [](void* world,const TyeTransformHierarchyV1* hierarchy,const void* context,const TyeTransformAuthoringValueV1* values,std::uint32_t count,const TyeTransformNodeV4* removed,std::uint32_t removedCount,TyeTransformAuthoringTokenV1* out) {
            return world?static_cast<World*>(world)->PrepareAuthoring(hierarchy,context,values,count,removed,removedCount,out):TYE_TRANSFORM_INVALID_V3;
        },
        [](const void* world,TyeTransformAuthoringTokenV1 token){return world?static_cast<const World*>(world)->ReadyAuthoring(token):TYE_TRANSFORM_INVALID_V3;},
        [](void* world,TyeTransformAuthoringTokenV1 token){return world?static_cast<World*>(world)->AdoptAuthoring(token):TYE_TRANSFORM_INVALID_V3;},
        [](void* world,TyeTransformAuthoringTokenV1 token){return world?static_cast<World*>(world)->AbortAuthoring(token):TYE_TRANSFORM_INVALID_V3;},
    };
    return api;
}

const TyeTransformWorldApiV4& Api() noexcept {
    static const TyeTransformWorldApiV4 api{
        sizeof(TyeTransformWorldApiV4), TYE_TRANSFORM_WORLD_API_VERSION_V4,
        TYE_TRANSFORM_WORLD_API_HASH_V4,
        [](void* world, const TyeTransformHierarchyV1* hierarchy, const void* context,
           TyeTransformNodeV4 entity, const TyeTransformTrsV3* local) -> std::uint32_t {
            return world ? static_cast<World*>(world)->SetLocal(hierarchy, context,
                                                                entity, local)
                         : TYE_TRANSFORM_INVALID_V3;
        },
        [](const void* world, const TyeTransformHierarchyV1* hierarchy,
           const void* context, TyeTransformNodeV4 entity,
           TyeTransformTrsV3* out) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->GetLocal(
                               hierarchy, context, entity, out)
                         : TYE_TRANSFORM_INVALID_V3;
        },
        [](const void* world, const TyeTransformHierarchyV1* hierarchy,
           const void* context, TyeTransformNodeV4 entity,
           TyeTransformTrsV3* out) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->GetWorld(
                               hierarchy, context, entity, out)
                         : TYE_TRANSFORM_INVALID_V3;
        },
        [](void* world, const TyeTransformHierarchyV1* hierarchy,
           const void* context, std::uint32_t* changed) -> std::uint32_t {
            return world ? static_cast<World*>(world)->Propagate(
                               hierarchy, context, changed)
                         : TYE_TRANSFORM_INVALID_V3;
        },
        &ComputeKeepWorldLocal,
    };
    return api;
}

}  // namespace tye::transform
