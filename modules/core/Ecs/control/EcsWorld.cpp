#include "EcsWorld.hpp"
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <utility>
#include <unordered_set>

namespace tye::ecs {
namespace {

constexpr std::uint32_t MaxSlots = 0x000ffffeu;
constexpr std::uint64_t SnapshotMagic = 0x5459454543533034ull;

struct SnapshotHeader {
    std::uint64_t Magic;
    std::uint32_t WorldIndex;
    std::uint32_t WorldGeneration;
    std::uint32_t SlotCount;
    std::uint32_t ComponentCount;
    std::uint64_t CatalogHash;
    std::uint64_t IdentityNamespace;
    std::uint64_t NextIdentity;
};

struct SnapshotSlot {
    std::uint32_t Generation;
    std::uint32_t Parent;
    std::uint8_t Live;
    std::uint8_t Reserved[3];
    std::uint32_t Reserved1;
    TyeEcsEntityRefV1 Persistent;
};

struct SnapshotComponent {
    std::uint64_t TypeId;
    std::uint64_t LayoutHash;
    std::uint32_t Version;
    std::uint32_t ElementBytes;
    std::uint32_t Count;
    std::uint32_t Reserved;
};

struct SnapshotValue {
    std::uint32_t Slot;
    std::uint32_t Generation;
};

bool Fits(std::size_t remaining, std::size_t count, std::size_t stride) noexcept {
    return stride != 0 && count <= remaining / stride;
}

bool Empty(TyeEcsEntityV1 entity) noexcept {
    return entity.WorldIndex == 0 && entity.WorldGeneration == 0 &&
           entity.Slot == 0 && entity.Generation == 0;
}

struct VisitScope {
    std::atomic_uint32_t& Depth;
    explicit VisitScope(std::atomic_uint32_t& depth) : Depth(depth) {
        Depth.fetch_add(1, std::memory_order_acq_rel);
    }
    ~VisitScope() { Depth.fetch_sub(1, std::memory_order_acq_rel); }
};

}  // namespace

World::World(std::uint32_t index, std::uint32_t generation,
             ComponentCatalog catalog)
    : _worldIndex(index), _worldGeneration(generation), _slots(1), _children(1) {
    if (generation == 0) throw std::invalid_argument("ECS World generation is zero");
    std::random_device random;
    do { _identityNamespace = (std::uint64_t(random()) << 32) ^ random(); }
    while (!_identityNamespace);
    std::unordered_set<const void*> storages;
    for (const auto& component : catalog) {
        EcsCatalogEntry metadata{};
        if (!DescribeComponent(component, metadata) ||
            !component.Prepare || !component.Set || !component.Remove ||
            !component.Contains || !component.Count || !component.EntityAt ||
            (!IsMarker(component) &&
             (!component.PageSize || !component.ReadAt || !component.WriteAt ||
              !component.ReadPage || !component.WritePage)) ||
            (component.SnapshotMode == ComponentSnapshotMode::StableFields &&
             (!component.Encode || !component.DecodeSet)) ||
            !_components.emplace(component.Contract.TypeId,
                                 ComponentPool{&component, component.Prepare(_registry)}).second)
            throw std::invalid_argument("ECS component catalog is invalid");
        if (!storages.insert(_components.at(component.Contract.TypeId).Storage).second)
            throw std::invalid_argument("ECS component storage has multiple type identities");
    }
    for (const auto& [type, component] : _components) {
        const auto& contract = component.Type->Contract;
        const std::array<std::uint64_t, 7> fields{
            type, contract.LayoutHash, contract.Version, contract.ElementBytes,
            component.Type->ElementAlignment,
            static_cast<std::uint64_t>(component.Type->SnapshotMode),
            component.Type->Kind};
        for (const auto field : fields) {
            _catalogHash ^= field;
            _catalogHash *= 1099511628211ull;
        }
    }
}

bool World::Matches(TyeEcsEntityV1 entity, const std::vector<Slot>& slots) const noexcept {
    return entity.WorldIndex == _worldIndex &&
           entity.WorldGeneration == _worldGeneration && entity.Slot != 0 &&
           entity.Slot < slots.size() && entity.Generation != 0 &&
           slots[entity.Slot].Generation == entity.Generation &&
           slots[entity.Slot].Status != State::Dead;
}

TyeEcsEntityV1 World::Id(std::uint32_t slot) const noexcept {
    return {_worldIndex, _worldGeneration, slot, _slots[slot].Generation};
}

std::vector<std::vector<std::uint32_t>> World::BuildChildren(
    const std::vector<Slot>& slots) {
    std::vector<std::vector<std::uint32_t>> children(slots.size());
    for (std::uint32_t index = 1; index < slots.size(); ++index) {
        if (slots[index].Status == State::Live && slots[index].Parent != 0)
            children[slots[index].Parent].push_back(index);
    }
    return children;
}

void World::IndexDeadSlot(std::uint32_t slot) noexcept {
    // MAX is a terminal generation. It is preserved in native snapshots, but
    // a dead slot at this boundary is never offered to another entity.
    if (_slots[slot].Generation == UINT32_MAX) return;
    // Capacity covers every non-sentinel slot, including pending creations.
    _freeSlots.push_back(slot);
    std::push_heap(_freeSlots.begin(), _freeSlots.end(),
                   std::greater<std::uint32_t>{});
}

std::uint32_t World::QueueCreate(TyeEcsEntityV1 parent, TyeEcsEntityV1* out) noexcept {
    if (_visitDepth || _authorCandidate) return TYE_ECS_INVALID_V1;
    if (!out || (!Empty(parent) && !Matches(parent, _slots))) return TYE_ECS_INVALID_V1;
    if (!_nextIdentity) return TYE_ECS_CAPACITY_V1;
    const auto previous = *out;
    try {
        const bool appended = _freeSlots.empty();
        std::uint32_t index = 0;
        if (appended) {
            if (_slots.size() > MaxSlots) return TYE_ECS_CAPACITY_V1;
            if (_freeSlots.capacity() < _slots.size()) {
                const auto capacity = std::max<std::size_t>(
                    _slots.size(), std::max<std::size_t>(1, _freeSlots.capacity() * 2));
                _freeSlots.reserve(std::min<std::size_t>(MaxSlots, capacity));
            }
            index = static_cast<std::uint32_t>(_slots.size());
            _slots.emplace_back();
        } else {
            std::pop_heap(_freeSlots.begin(), _freeSlots.end(),
                          std::greater<std::uint32_t>{});
            index = _freeSlots.back();
            _freeSlots.pop_back();
        }
        auto& slot = _slots[index];
        slot.Status = State::Reserved;
        slot.Persistent = {_identityNamespace, _nextIdentity++};
        const auto entity = Id(index);
        try {
            _pending.push_back({OperationKind::Create, entity, parent, 0, {}});
        } catch (...) {
            slot.Status = State::Dead;
            if (appended) _slots.pop_back();
            else IndexDeadSlot(index);
            throw;
        }
        *out = entity;
        return TYE_ECS_OK_V1;
    } catch (...) {
        *out = previous;
        return TYE_ECS_EXCEPTION_V1;
    }
}

std::uint32_t World::QueueDestroy(TyeEcsEntityV1 entity) noexcept {
    if (_visitDepth || _authorCandidate) return TYE_ECS_INVALID_V1;
    if (!Matches(entity, _slots)) return TYE_ECS_STALE_V1;
    try { _pending.push_back({OperationKind::Destroy, entity, {}, 0, {}}); }
    catch (...) { return TYE_ECS_EXCEPTION_V1; }
    return TYE_ECS_OK_V1;
}

std::uint32_t World::QueueReparent(TyeEcsEntityV1 child,
                                   TyeEcsEntityV1 parent) noexcept {
    if (_visitDepth || _authorCandidate) return TYE_ECS_INVALID_V1;
    if (!Matches(child, _slots) || (!Empty(parent) && !Matches(parent, _slots)))
        return TYE_ECS_STALE_V1;
    if (child.WorldIndex == parent.WorldIndex &&
        child.WorldGeneration == parent.WorldGeneration &&
        child.Slot == parent.Slot && child.Generation == parent.Generation)
        return TYE_ECS_CYCLE_V1;
    try { _pending.push_back({OperationKind::Reparent, child, parent, 0, {}}); }
    catch (...) { return TYE_ECS_EXCEPTION_V1; }
    return TYE_ECS_OK_V1;
}

std::uint32_t World::Commit() noexcept {
    if (_visitDepth || _authorCandidate) return TYE_ECS_INVALID_V1;
    if (_pending.empty()) return TYE_ECS_OK_V1;
    try {
        auto next = _slots;
        auto stagedChildren = _children;
        stagedChildren.resize(next.size());
        const auto reject = [this](std::uint32_t reason) {
            DiscardPending();
            return reason;
        };
        for (const auto& op : _pending) {
            if (!Matches(op.Entity, next)) return reject(TYE_ECS_STALE_V1);
            auto& slot = next[op.Entity.Slot];
            if (op.Kind == OperationKind::Create) {
                if (slot.Status != State::Reserved) return reject(TYE_ECS_STALE_V1);
                if (!Empty(op.Parent) &&
                    (!Matches(op.Parent, next) ||
                     next[op.Parent.Slot].Status != State::Live))
                    return reject(TYE_ECS_STALE_V1);
                slot.Parent = Empty(op.Parent) ? 0 : op.Parent.Slot;
                slot.Status = State::Live;
                if (slot.Parent) stagedChildren[slot.Parent].push_back(op.Entity.Slot);
            } else if (op.Kind == OperationKind::Reparent) {
                if (slot.Status != State::Live) return reject(TYE_ECS_STALE_V1);
                if (!Empty(op.Parent) &&
                    (!Matches(op.Parent, next) ||
                     next[op.Parent.Slot].Status != State::Live))
                    return reject(TYE_ECS_STALE_V1);
                auto ancestor = Empty(op.Parent) ? 0 : op.Parent.Slot;
                for (std::size_t depth = 0; ancestor != 0; ++depth) {
                    if (ancestor == op.Entity.Slot || depth >= next.size())
                        return reject(TYE_ECS_CYCLE_V1);
                    ancestor = next[ancestor].Parent;
                }
                slot.Parent = Empty(op.Parent) ? 0 : op.Parent.Slot;
                if (slot.Parent) stagedChildren[slot.Parent].push_back(op.Entity.Slot);
            } else if (op.Kind == OperationKind::Destroy) {
                if (slot.Status != State::Live) return reject(TYE_ECS_STALE_V1);
                for (const auto candidate : stagedChildren[op.Entity.Slot]) {
                    if (next[candidate].Status == State::Live &&
                        next[candidate].Parent == op.Entity.Slot)
                        next[candidate].Parent = 0;
                }
                slot.Status = State::Dead;
                slot.Parent = 0;
                slot.Internal = entt::null;
                if (slot.Generation != UINT32_MAX) ++slot.Generation;
            } else {
                if (slot.Status != State::Live || !Component(op.Type))
                    return reject(TYE_ECS_STALE_V1);
            }
        }

        auto nextChildren = BuildChildren(next);
        std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint32_t> nextRefs;
        for (std::uint32_t i = 1; i < next.size(); ++i)
            if (next[i].Status == State::Live)
                nextRefs.emplace(std::pair{next[i].Persistent.High, next[i].Persistent.Low}, i);
        std::map<std::pair<std::uint32_t, std::uint64_t>, const Operation*> changes;
        for (const auto& op : _pending) {
            if (op.Kind == OperationKind::SetComponent ||
                op.Kind == OperationKind::RemoveComponent)
                changes[{op.Entity.Slot, op.Type}] = &op;
        }
        struct Undo {
            const ComponentPool* Pool;
            entt::entity Entity;
            std::vector<std::uint8_t> OldValue;
            bool HadValue;
        };
        std::vector<Undo> undo;
        undo.reserve(changes.size());
        std::vector<std::pair<std::uint32_t, entt::entity>> created;
        std::size_t birthCount = 0;
        for (std::uint32_t index = 1; index < next.size(); ++index) {
            if (next[index].Status == State::Live &&
                (index >= _slots.size() || _slots[index].Status != State::Live))
                ++birthCount;
        }
        created.reserve(birthCount);
        _entitySlots.reserve(_entitySlots.size() + birthCount);
        try {
            for (std::uint32_t index = 1; index < next.size(); ++index) {
                if (next[index].Status == State::Live &&
                    (index >= _slots.size() || _slots[index].Status != State::Live)) {
                    const auto internal = _registry.create();
                    created.emplace_back(index, internal);
                    _entitySlots.emplace(internal, index);
                    next[index].Internal = internal;
                }
            }
            for (const auto& [key, operation] : changes) {
                const auto slot = key.first;
                if (next[slot].Status != State::Live) continue;
                const auto* pool = Component(key.second);
                const auto internal = next[slot].Internal;
                const bool existed = pool->Type->Contains(pool->Storage, internal);
                Undo record{pool, internal, {}, existed};
                if (existed && !IsMarker(*pool->Type)) {
                    const auto* old = pool->Type->ReadAt(pool->Storage, internal);
                    record.OldValue.resize(pool->Type->Contract.ElementBytes);
                    std::memcpy(record.OldValue.data(), old,
                                record.OldValue.size());
                }
                undo.push_back(std::move(record));
                if (operation->Kind == OperationKind::SetComponent)
                    pool->Type->Set(pool->Storage, internal, operation->Value.data());
            }
        } catch (...) {
            for (auto it = undo.rbegin(); it != undo.rend(); ++it) {
                if (it->HadValue && !IsMarker(*it->Pool->Type)) {
                    auto* value = it->Pool->Type->WriteAt(it->Pool->Storage, it->Entity);
                    if (value) std::memcpy(value, it->OldValue.data(),
                                           it->OldValue.size());
                } else if (!it->HadValue) {
                    it->Pool->Type->Remove(it->Pool->Storage, it->Entity);
                }
            }
            for (const auto& [slot, internal] : created) {
                (void)slot;
                _entitySlots.erase(internal);
                _registry.destroy(internal);
            }
            throw;
        }
        for (const auto& [key, operation] : changes) {
            if (operation->Kind == OperationKind::RemoveComponent &&
                next[key.first].Status == State::Live)
                Component(key.second)->Type->Remove(
                    Component(key.second)->Storage, next[key.first].Internal);
        }
        for (std::uint32_t index = 1; index < _slots.size(); ++index) {
            if (_slots[index].Status != State::Live || next[index].Status == State::Live)
                continue;
            _entitySlots.erase(_slots[index].Internal);
            _registry.destroy(_slots[index].Internal);
        }
        for (std::uint32_t index = 1; index < next.size(); ++index) {
            if (next[index].Status == State::Dead &&
                _slots[index].Status != State::Dead && next[index].Generation != UINT32_MAX)
                IndexDeadSlot(index);
        }
        _slots = std::move(next);
        _refSlots.swap(nextRefs);
        _children = std::move(nextChildren);
        _pending.clear();
        return TYE_ECS_OK_V1;
    } catch (...) {
        return TYE_ECS_EXCEPTION_V1;
    }
}

void World::DiscardPending() noexcept {
    for (std::uint32_t index = 1; index < _slots.size(); ++index) {
        auto& slot = _slots[index];
        if (slot.Status != State::Reserved) continue;
        slot.Status = State::Dead;
        slot.Parent = 0;
        if (slot.Generation != UINT32_MAX) ++slot.Generation;
        IndexDeadSlot(index);
    }
    _pending.clear();
}

std::uint32_t World::Alive(TyeEcsEntityV1 entity) const noexcept {
    return Matches(entity, _slots) &&
           _slots[entity.Slot].Status == State::Live ? 1u : 0u;
}

std::uint32_t World::GetRef(TyeEcsEntityV1 entity, TyeEcsEntityRefV1* out) const noexcept {
    if (!out) return TYE_ECS_INVALID_V1;
    if (!Alive(entity)) return TYE_ECS_STALE_V1;
    *out = _slots[entity.Slot].Persistent;
    return TYE_ECS_OK_V1;
}
std::uint32_t World::ResolveRef(TyeEcsEntityRefV1 ref, TyeEcsEntityV1* out) const noexcept {
    if (!out || !ref.High || !ref.Low) return TYE_ECS_INVALID_V1;
    const auto found = _refSlots.find({ref.High, ref.Low});
    if (found == _refSlots.end()) return TYE_ECS_STALE_V1;
    *out = Id(found->second);
    return TYE_ECS_OK_V1;
}
std::uint32_t World::AssignRef(TyeEcsEntityV1 entity, TyeEcsEntityRefV1 ref) noexcept {
    if (_authorCandidate) return TYE_ECS_INVALID_V1;
    if (_visitDepth || !_pending.empty() || !ref.High || !ref.Low) return TYE_ECS_INVALID_V1;
    if (!Alive(entity)) return TYE_ECS_STALE_V1;
    const auto key = std::pair{ref.High, ref.Low};
    const auto found = _refSlots.find(key);
    if (found != _refSlots.end()) return found->second == entity.Slot ? TYE_ECS_OK_V1 : TYE_ECS_INVALID_V1;
    if (ref.High == _identityNamespace && ref.Low >= _nextIdentity) return TYE_ECS_INVALID_V1;
    try {
        _refSlots.emplace(key, entity.Slot);
        const auto old = _slots[entity.Slot].Persistent;
        _refSlots.erase({old.High, old.Low});
        _slots[entity.Slot].Persistent = ref;
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

std::uint32_t World::Parent(TyeEcsEntityV1 entity,
                            TyeEcsEntityV1* out) const noexcept {
    if (!out || !Alive(entity)) return TYE_ECS_STALE_V1;
    const auto parent = _slots[entity.Slot].Parent;
    *out = parent == 0 ? TyeEcsEntityV1{} : Id(parent);
    return TYE_ECS_OK_V1;
}

std::uint32_t World::Children(TyeEcsEntityV1 entity, TyeEcsEntityV1* out,
                              std::uint32_t capacity,
                              std::uint32_t* count) const noexcept {
    if (!count || !Alive(entity) || (capacity != 0 && !out)) return TYE_ECS_INVALID_V1;
    const auto& children = _children[entity.Slot];
    const auto needed = static_cast<std::uint32_t>(children.size());
    *count = needed;
    if (capacity < needed) return TYE_ECS_CAPACITY_V1;
    for (std::uint32_t index = 0; index < needed; ++index)
        out[index] = Id(children[index]);
    return TYE_ECS_OK_V1;
}

std::uint32_t World::Count() const noexcept {
    return static_cast<std::uint32_t>(std::count_if(
        _slots.begin(), _slots.end(),
        [](const Slot& slot) { return slot.Status == State::Live; }));
}

std::uint32_t World::ReadEntities(TyeEcsEntityV1* output,
                                  std::uint32_t capacity,
                                  std::uint32_t* count) const noexcept {
    if (!count || (capacity != 0 && !output)) return TYE_ECS_INVALID_V1;
    const auto needed = Count();
    *count = needed;
    if (capacity < needed) return TYE_ECS_CAPACITY_V1;
    for (std::uint32_t slot = 1, index = 0; slot < _slots.size(); ++slot) {
        if (_slots[slot].Status == State::Live) output[index++] = Id(slot);
    }
    return TYE_ECS_OK_V1;
}

std::uint32_t World::QueueSetComponent(std::uint64_t type,
                                       TyeEcsEntityV1 entity, const void* value,
                                       std::uint32_t bytes) noexcept {
    if (_visitDepth || _authorCandidate) return TYE_ECS_INVALID_V1;
    if (!Matches(entity, _slots)) return TYE_ECS_STALE_V1;
    const auto* component = Component(type);
    if (!component || IsMarker(*component->Type) || !value ||
        bytes != component->Type->Contract.ElementBytes)
        return TYE_ECS_INVALID_V1;
    try {
        Operation operation{OperationKind::SetComponent, entity, {}, type, {}};
        operation.Value.resize(bytes);
        std::memcpy(operation.Value.data(), value, bytes);
        _pending.push_back(std::move(operation));
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

std::uint32_t World::QueueAddMarker(std::uint64_t type,
                                    TyeEcsEntityV1 entity) noexcept {
    if (_visitDepth || _authorCandidate) return TYE_ECS_INVALID_V1;
    if (!Matches(entity, _slots)) return TYE_ECS_STALE_V1;
    const auto* component = Component(type);
    if (!component || !IsMarker(*component->Type)) return TYE_ECS_INVALID_V1;
    try {
        _pending.push_back({OperationKind::SetComponent, entity, {}, type, {}});
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

std::uint32_t World::Contains(std::uint64_t type, TyeEcsEntityV1 entity,
                              std::uint32_t* present) const noexcept {
    if (!present || !Component(type)) return TYE_ECS_INVALID_V1;
    if (!Alive(entity)) return TYE_ECS_STALE_V1;
    const auto* pool = Component(type);
    *present = pool->Type->Contains(pool->Storage, _slots[entity.Slot].Internal) ? 1u : 0u;
    return TYE_ECS_OK_V1;
}

std::uint32_t World::QueueRemoveComponent(std::uint64_t type,
                                          TyeEcsEntityV1 entity) noexcept {
    if (_visitDepth || _authorCandidate) return TYE_ECS_INVALID_V1;
    if (!Matches(entity, _slots)) return TYE_ECS_STALE_V1;
    if (!Component(type)) return TYE_ECS_INVALID_V1;
    try {
        _pending.push_back({OperationKind::RemoveComponent, entity, {}, type, {}});
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

const World::ComponentPool* World::Component(std::uint64_t type) const noexcept {
    const auto found = _components.find(type);
    return found == _components.end() ? nullptr : &found->second;
}

std::uint32_t World::ComponentCount(std::uint64_t type) const noexcept {
    const auto* component = Component(type);
    return component ? static_cast<std::uint32_t>(
                           component->Type->Count(component->Storage)) : 0;
}

std::uint32_t World::ComponentContract(
    std::uint64_t type, TyeEcsComponentContractV1* out) const noexcept {
    const auto* component = Component(type);
    if (!component || !out) return TYE_ECS_INVALID_V1;
    *out = component->Type->Contract;
    return TYE_ECS_OK_V1;
}

TyeEcsEntityV1 World::PublicId(entt::entity entity) const noexcept {
    const auto found = _entitySlots.find(entity);
    return found == _entitySlots.end() ? TyeEcsEntityV1{} : Id(found->second);
}

std::uint32_t World::VisitReadPage(std::uint64_t type, bool includeEntities,
                                   TyeEcsReadPageV1 callback,
                                   void* context) const noexcept {
    const auto* component = Component(type);
    if (!component || IsMarker(*component->Type) || !callback) return TYE_ECS_INVALID_V1;
    VisitScope scope{_visitDepth};
    const auto* ops = component->Type;
    const auto size = ops->Count(component->Storage);
    std::array<TyeEcsEntityV1, TYE_ECS_BATCH_LIMIT_V1> entities{};
    try {
        for (std::size_t offset = 0; offset < size;) {
            const auto page = offset / ops->PageSize;
            const auto within = offset % ops->PageSize;
            const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(
                {size - offset, ops->PageSize - within, TYE_ECS_BATCH_LIMIT_V1}));
            if (includeEntities) {
                for (std::uint32_t row = 0; row < count; ++row)
                    entities[row] = PublicId(ops->EntityAt(component->Storage, offset + row));
            }
            const auto* values = static_cast<const std::byte*>(
                ops->ReadPage(component->Storage, page)) +
                within * ops->Contract.ElementBytes;
            if (!callback(context, includeEntities ? entities.data() : nullptr,
                          values, count, ops->Contract.ElementBytes))
                return TYE_ECS_ABORTED_V1;
            offset += count;
        }
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

std::uint32_t World::VisitWritePage(std::uint64_t type, bool includeEntities,
                                    TyeEcsWritePageV1 callback,
                                    void* context) noexcept {
    if (_authorCandidate) return TYE_ECS_INVALID_V1;
    const auto* component = Component(type);
    if (!component || IsMarker(*component->Type) || !callback) return TYE_ECS_INVALID_V1;
    VisitScope scope{_visitDepth};
    const auto* ops = component->Type;
    const auto size = ops->Count(component->Storage);
    std::array<TyeEcsEntityV1, TYE_ECS_BATCH_LIMIT_V1> entities{};
    try {
        for (std::size_t offset = 0; offset < size;) {
            const auto page = offset / ops->PageSize;
            const auto within = offset % ops->PageSize;
            const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(
                {size - offset, ops->PageSize - within, TYE_ECS_BATCH_LIMIT_V1}));
            if (includeEntities) {
                for (std::uint32_t row = 0; row < count; ++row)
                    entities[row] = PublicId(ops->EntityAt(component->Storage, offset + row));
            }
            auto* values = static_cast<std::byte*>(
                ops->WritePage(component->Storage, page)) +
                within * ops->Contract.ElementBytes;
            if (!callback(context, includeEntities ? entities.data() : nullptr,
                          values, count, ops->Contract.ElementBytes))
                return TYE_ECS_ABORTED_V1;
            offset += count;
        }
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

std::uint32_t World::VisitReadJoin(const std::uint64_t* types,
                                   std::uint32_t typeCount,
                                   TyeEcsReadJoinV1 callback,
                                   void* context) const noexcept {
    if (!types || !typeCount ||
        typeCount > TYE_ECS_JOIN_TYPES_LIMIT_V1) return TYE_ECS_INVALID_V1;
    std::array<TyeEcsQueryTermV1, TYE_ECS_JOIN_TYPES_LIMIT_V1> terms{};
    for (std::uint32_t i = 0; i < typeCount; ++i)
        terms[i] = {types[i], TYE_ECS_QUERY_READ_V1};
    return VisitReadQuery(terms.data(), typeCount, callback, context);
}

std::uint32_t World::VisitWriteJoin(const std::uint64_t* types,
                                    const std::uint8_t* accessFlags,
                                    std::uint32_t typeCount,
                                    TyeEcsWriteJoinV1 callback,
                                    void* context) noexcept {
    if (!types || !accessFlags || !typeCount ||
        typeCount > TYE_ECS_JOIN_TYPES_LIMIT_V1) return TYE_ECS_INVALID_V1;
    std::array<TyeEcsQueryTermV1, TYE_ECS_JOIN_TYPES_LIMIT_V1> terms{};
    for (std::uint32_t i = 0; i < typeCount; ++i) {
        if (accessFlags[i] != TYE_ECS_ACCESS_READ_V1 &&
            accessFlags[i] != TYE_ECS_ACCESS_WRITE_V1)
            return TYE_ECS_INVALID_V1;
        terms[i] = {types[i], static_cast<std::uint32_t>(
                                 accessFlags[i] == TYE_ECS_ACCESS_WRITE_V1
                                     ? TYE_ECS_QUERY_WRITE_V1 : TYE_ECS_QUERY_READ_V1)};
    }
    return VisitWriteQuery(terms.data(), typeCount, callback, context);
}

std::uint32_t World::VisitReadQuery(const TyeEcsQueryTermV1* terms,
    std::uint32_t count, TyeEcsReadJoinV1 callback, void* context) const noexcept {
    if (!callback) return TYE_ECS_INVALID_V1;
    return VisitQuery(terms, count, callback, nullptr, context);
}

std::uint32_t World::VisitWriteQuery(const TyeEcsQueryTermV1* terms,
    std::uint32_t count, TyeEcsWriteJoinV1 callback, void* context) noexcept {
    if (_authorCandidate) return TYE_ECS_INVALID_V1;
    if (!callback) return TYE_ECS_INVALID_V1;
    return VisitQuery(terms, count, nullptr, callback, context);
}

std::uint32_t World::VisitQuery(const TyeEcsQueryTermV1* terms,
    std::uint32_t count, TyeEcsReadJoinV1 read, TyeEcsWriteJoinV1 write,
    void* context) const noexcept {
    if (!terms || !count || count > TYE_ECS_JOIN_TYPES_LIMIT_V1)
        return TYE_ECS_INVALID_V1;
    std::array<const ComponentPool*, TYE_ECS_JOIN_TYPES_LIMIT_V1> pools{};
    const ComponentPool* driver = nullptr;
    std::uint32_t columns = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        pools[i] = Component(terms[i].TypeId);
        const auto role = terms[i].Role;
        if (!pools[i] || role < TYE_ECS_QUERY_READ_V1 ||
            role > TYE_ECS_QUERY_WITHOUT_V1 ||
            (read && role == TYE_ECS_QUERY_WRITE_V1) ||
            (role <= TYE_ECS_QUERY_WRITE_V1 && IsMarker(*pools[i]->Type)))
            return TYE_ECS_INVALID_V1;
        for (std::uint32_t prior = 0; prior < i; ++prior)
            if (terms[prior].TypeId == terms[i].TypeId) return TYE_ECS_INVALID_V1;
        if (role <= TYE_ECS_QUERY_WRITE_V1) ++columns;
        if (role != TYE_ECS_QUERY_WITHOUT_V1 &&
            (!driver || pools[i]->Type->Count(pools[i]->Storage) <
                        driver->Type->Count(driver->Storage))) driver = pools[i];
    }
    VisitScope scope{_visitDepth};
    std::array<TyeEcsEntityV1, TYE_ECS_BATCH_LIMIT_V1> entities{};
    std::array<const void*, TYE_ECS_BATCH_LIMIT_V1 * TYE_ECS_JOIN_TYPES_LIMIT_V1> values{};
    std::array<void*, TYE_ECS_BATCH_LIMIT_V1 * TYE_ECS_JOIN_TYPES_LIMIT_V1> writable{};
    std::uint32_t rows = 0;
    try {
        const auto flush = [&]() {
            const auto* data = columns ? values.data() : nullptr;
            return read ? read(context, entities.data(), data, rows, columns) :
                write(context, entities.data(), data,
                      columns ? writable.data() : nullptr, rows, columns);
        };
        const auto size = driver ? driver->Type->Count(driver->Storage) : _slots.size();
        for (std::size_t index = 0; index < size; ++index) {
            if (!driver && _slots[index].Status != State::Live) continue;
            const auto entity = driver ? driver->Type->EntityAt(driver->Storage, index) :
                                         _slots[index].Internal;
            std::uint32_t column = 0;
            bool matches = true;
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto* pool = pools[i];
                const auto role = terms[i].Role;
                if (role <= TYE_ECS_QUERY_WRITE_V1) {
                    const auto* value = pool->Type->ReadAt(pool->Storage, entity);
                    if (!value) { matches = false; break; }
                    values[rows * columns + column] = value;
                    writable[rows * columns + column] = role == TYE_ECS_QUERY_WRITE_V1
                        ? pool->Type->WriteAt(pool->Storage, entity) : nullptr;
                    ++column;
                } else if (pool->Type->Contains(pool->Storage, entity) ==
                           (role == TYE_ECS_QUERY_WITHOUT_V1)) {
                    matches = false;
                    break;
                }
            }
            if (!matches) continue;
            entities[rows++] = PublicId(entity);
            if (rows == TYE_ECS_BATCH_LIMIT_V1) {
                if (!flush()) return TYE_ECS_ABORTED_V1;
                rows = 0;
            }
        }
        if (rows && !flush()) return TYE_ECS_ABORTED_V1;
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

bool World::ManagedStorageOnly() const noexcept {
    if (_registry.storage<entt::entity>()->free_list() != _entitySlots.size() ||
        _entitySlots.size() != Count())
        return false;
    for (const auto& [entity, slot] : _entitySlots) {
        if (slot == 0 || slot >= _slots.size() ||
            _slots[slot].Status != State::Live ||
            _slots[slot].Internal != entity || !_registry.valid(entity))
            return false;
    }
    for (const auto& [id, storage] : _registry.storage()) {
        (void)id;
        const auto known = std::any_of(
            _components.begin(), _components.end(),
            [&storage](const auto& entry) {
                return static_cast<const void*>(&storage) == entry.second.Storage;
            });
        if (!known) return false;
    }
    return true;
}

std::vector<std::uint8_t> World::Capture() const {
    if (!_pending.empty() || _visitDepth || _authorCandidate || !ManagedStorageOnly() ||
        !Fits(std::numeric_limits<std::uint32_t>::max() - sizeof(SnapshotHeader),
              _slots.size(), sizeof(SnapshotSlot)) ||
        _components.size() > std::numeric_limits<std::uint32_t>::max()) return {};
    std::size_t total = sizeof(SnapshotHeader) + _slots.size() * sizeof(SnapshotSlot);
    std::map<std::uint64_t, std::vector<std::vector<std::uint8_t>>> encoded;
    for (const auto& [type, component] : _components) {
        const auto* ops = component.Type;
        const auto count = ops->Count(component.Storage);
        if (count > std::numeric_limits<std::uint32_t>::max()) return {};
        if (count && ops->SnapshotMode == ComponentSnapshotMode::Unsupported)
            return {};
        if (total > std::numeric_limits<std::uint32_t>::max() -
                        sizeof(SnapshotComponent))
            return {};
        total += sizeof(SnapshotComponent);
        if (ops->SnapshotMode == ComponentSnapshotMode::StableFields) {
            auto& values = encoded[type];
            values.reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                const auto entity = ops->EntityAt(component.Storage, index);
                const auto* source = ops->ReadAt(component.Storage, entity);
                std::vector<std::uint8_t> value;
                if (!source || !ops->Encode || !ops->Encode(source, value) ||
                    value.empty() ||
                    value.size() > std::numeric_limits<std::uint32_t>::max() ||
                    sizeof(SnapshotValue) + sizeof(std::uint32_t) + value.size() >
                        std::numeric_limits<std::uint32_t>::max() - total)
                    return {};
                total += sizeof(SnapshotValue) + sizeof(std::uint32_t) +
                         value.size();
                values.push_back(std::move(value));
            }
        } else {
            const auto stride = sizeof(SnapshotValue) +
                                ops->Contract.ElementBytes;
            if (!Fits(std::numeric_limits<std::uint32_t>::max() - total,
                      count, stride)) return {};
            total += count * stride;
        }
    }
    std::vector<std::uint8_t> bytes(total);
    const SnapshotHeader header{SnapshotMagic, _worldIndex, _worldGeneration,
                                static_cast<std::uint32_t>(_slots.size()),
                                static_cast<std::uint32_t>(_components.size()),
                                _catalogHash, _identityNamespace, _nextIdentity};
    std::memcpy(bytes.data(), &header, sizeof(header));
    for (std::size_t index = 0; index < _slots.size(); ++index) {
        const auto& slot = _slots[index];
        const SnapshotSlot record{slot.Generation, slot.Parent,
                                  static_cast<std::uint8_t>(slot.Status == State::Live), {}, 0, slot.Persistent};
        std::memcpy(bytes.data() + sizeof(header) + index * sizeof(record),
                    &record, sizeof(record));
    }
    std::size_t offset = sizeof(header) + _slots.size() * sizeof(SnapshotSlot);
    for (const auto& [type, component] : _components) {
        const auto* ops = component.Type;
        const auto count = ops->Count(component.Storage);
        const SnapshotComponent record{type, ops->Contract.LayoutHash,
                                       ops->Contract.Version,
                                       ops->Contract.ElementBytes,
                                       static_cast<std::uint32_t>(count),
                                       ops->SnapshotMode ==
                                           ComponentSnapshotMode::StableFields ? 1u :
                                           (IsMarker(*ops) ? 2u : 0u)};
        std::memcpy(bytes.data() + offset, &record, sizeof(record));
        offset += sizeof(record);
        for (std::size_t index = 0; index < count; ++index) {
            const auto entity = ops->EntityAt(component.Storage, index);
            const auto found = _entitySlots.find(entity);
            if (found == _entitySlots.end() ||
                _slots[found->second].Status != State::Live) return {};
            const SnapshotValue value{found->second,
                                      _slots[found->second].Generation};
            std::memcpy(bytes.data() + offset, &value, sizeof(value));
            offset += sizeof(value);
            if (ops->SnapshotMode == ComponentSnapshotMode::StableFields) {
                const auto& payload = encoded.at(type)[index];
                const auto payloadBytes = static_cast<std::uint32_t>(payload.size());
                std::memcpy(bytes.data() + offset, &payloadBytes,
                            sizeof(payloadBytes));
                offset += sizeof(payloadBytes);
                std::memcpy(bytes.data() + offset, payload.data(), payload.size());
                offset += payload.size();
            } else if (!IsMarker(*ops)) {
                const auto* source = ops->ReadAt(component.Storage, entity);
                if (!source) return {};
                std::memcpy(bytes.data() + offset, source, record.ElementBytes);
                offset += record.ElementBytes;
            }
        }
    }
    return bytes;
}

std::uint32_t World::Restore(const void* data, std::size_t bytes) noexcept {
    if (_authorCandidate) return TYE_ECS_INVALID_V1;
    if (!data || bytes < sizeof(SnapshotHeader) || !_pending.empty() ||
        _visitDepth) return TYE_ECS_INVALID_V1;
    SnapshotHeader header{};
    std::memcpy(&header, data, sizeof(header));
    if (header.Magic != SnapshotMagic || header.WorldIndex != _worldIndex ||
        !header.IdentityNamespace || !header.NextIdentity ||
        header.WorldGeneration != _worldGeneration ||
        header.CatalogHash != _catalogHash ||
        header.ComponentCount != _components.size() ||
        header.SlotCount == 0 || header.SlotCount > MaxSlots + 1 ||
        !Fits(bytes - sizeof(header), header.SlotCount, sizeof(SnapshotSlot)))
        return TYE_ECS_LAYOUT_V1;
    try {
        std::vector<Slot> next(header.SlotCount);
        std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint32_t> nextRefs;
        entt::registry rebuilt;
        auto nextComponents = _components;
        for (auto& [type, component] : nextComponents) {
            (void)type;
            component.Storage = component.Type->Prepare(rebuilt);
        }
        std::unordered_map<entt::entity, std::uint32_t> nextEntitySlots;
        nextEntitySlots.reserve(header.SlotCount);
        for (std::uint32_t index = 0; index < header.SlotCount; ++index) {
            SnapshotSlot record{};
            std::memcpy(&record,
                        static_cast<const std::uint8_t*>(data) + sizeof(header) +
                            index * sizeof(record), sizeof(record));
            if (record.Generation == 0 || record.Live > 1 ||
                record.Parent >= header.SlotCount ||
                record.Reserved[0] || record.Reserved[1] || record.Reserved[2] || record.Reserved1 ||
                (index == 0 && (record.Live || record.Parent)) ||
                (record.Live && record.Parent == index))
                return TYE_ECS_LAYOUT_V1;
            next[index].Generation = record.Generation;
            next[index].Parent = record.Parent;
            next[index].Status = record.Live ? State::Live : State::Dead;
            next[index].Persistent = record.Persistent;
            if (record.Live) {
                if (!record.Persistent.High || !record.Persistent.Low ||
                    (record.Persistent.High == header.IdentityNamespace && record.Persistent.Low >= header.NextIdentity) ||
                    !nextRefs.emplace(std::pair{record.Persistent.High, record.Persistent.Low}, index).second)
                    return TYE_ECS_LAYOUT_V1;
                next[index].Internal = rebuilt.create();
                nextEntitySlots.emplace(next[index].Internal, index);
            }
        }
        for (std::uint32_t index = 1; index < header.SlotCount; ++index) {
            if (next[index].Status != State::Live) {
                if (next[index].Parent) return TYE_ECS_LAYOUT_V1;
                continue;
            }
            auto ancestor = next[index].Parent;
            for (std::size_t depth = 0; ancestor != 0; ++depth) {
                if (depth >= next.size() || next[ancestor].Status != State::Live ||
                    ancestor == index) return TYE_ECS_LAYOUT_V1;
                ancestor = next[ancestor].Parent;
            }
        }
        std::size_t offset = sizeof(header) +
                             static_cast<std::size_t>(header.SlotCount) *
                                 sizeof(SnapshotSlot);
        for (const auto& [type, component] : nextComponents) {
            if (sizeof(SnapshotComponent) > bytes - offset)
                return TYE_ECS_LAYOUT_V1;
            SnapshotComponent record{};
            std::memcpy(&record, static_cast<const std::uint8_t*>(data) + offset,
                        sizeof(record));
            offset += sizeof(record);
            const auto& contract = component.Type->Contract;
            if (record.TypeId != type ||
                record.LayoutHash != contract.LayoutHash ||
                record.Version != contract.Version ||
                record.ElementBytes != contract.ElementBytes ||
                record.Reserved != (component.Type->SnapshotMode ==
                    ComponentSnapshotMode::StableFields ? 1u :
                    (IsMarker(*component.Type) ? 2u : 0u)) ||
                record.Count > header.SlotCount - 1 ||
                !Fits(bytes - offset, record.Count,
                      sizeof(SnapshotValue) +
                      (record.Reserved == 1u ? sizeof(std::uint32_t) :
                                         record.ElementBytes)))
                return TYE_ECS_LAYOUT_V1;
            if (record.Count && component.Type->SnapshotMode ==
                                    ComponentSnapshotMode::Unsupported)
                return TYE_ECS_LAYOUT_V1;
            std::vector<std::uint8_t> seen(header.SlotCount, 0);
            for (std::uint32_t index = 0; index < record.Count; ++index) {
                const auto prefix = sizeof(SnapshotValue) +
                    (record.Reserved == 1u ? sizeof(std::uint32_t) : record.ElementBytes);
                if (prefix > bytes - offset) return TYE_ECS_LAYOUT_V1;
                SnapshotValue value{};
                std::memcpy(&value,
                            static_cast<const std::uint8_t*>(data) + offset,
                            sizeof(value));
                offset += sizeof(value);
                if (value.Slot == 0 || value.Slot >= header.SlotCount ||
                    seen[value.Slot] ||
                    next[value.Slot].Status != State::Live ||
                    next[value.Slot].Generation != value.Generation)
                    return TYE_ECS_LAYOUT_V1;
                seen[value.Slot] = 1;
                if (record.Reserved == 1u) {
                    std::uint32_t payloadBytes = 0;
                    std::memcpy(&payloadBytes,
                                static_cast<const std::uint8_t*>(data) + offset,
                                sizeof(payloadBytes));
                    offset += sizeof(payloadBytes);
                    if (!payloadBytes || payloadBytes > bytes - offset ||
                        !component.Type->DecodeSet(component.Storage,
                            next[value.Slot].Internal,
                            {static_cast<const std::uint8_t*>(data) + offset,
                             payloadBytes}))
                        return TYE_ECS_LAYOUT_V1;
                    offset += payloadBytes;
                } else {
                    component.Type->Set(component.Storage,
                                        next[value.Slot].Internal,
                                        IsMarker(*component.Type) ? nullptr :
                                            static_cast<const std::uint8_t*>(data) + offset);
                    offset += record.ElementBytes;
                }
            }
        }
        if (offset != bytes) return TYE_ECS_LAYOUT_V1;
        auto nextChildren = BuildChildren(next);
        std::vector<std::uint32_t> nextFree;
        nextFree.reserve(next.size() - 1);
        for (std::uint32_t index = 1; index < next.size(); ++index) {
            if (next[index].Status == State::Dead && next[index].Generation != UINT32_MAX)
                nextFree.push_back(index);
        }
        std::make_heap(nextFree.begin(), nextFree.end(),
                       std::greater<std::uint32_t>{});
        _registry = std::move(rebuilt);
        _refSlots.swap(nextRefs);
        _identityNamespace = header.IdentityNamespace;
        _nextIdentity = header.NextIdentity;
        _components = std::move(nextComponents);
        _entitySlots = std::move(nextEntitySlots);
        _slots = std::move(next);
        _freeSlots = std::move(nextFree);
        _children = std::move(nextChildren);
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

std::uint32_t World::BeginAuthoring(TyeEcsAuthoringTokenV1* output) noexcept {
    if (!output || _authorCandidate || _visitDepth || !_pending.empty() || !ManagedStorageOnly()) return TYE_ECS_INVALID_V1;
    const auto identity = TakeIdentity(_nextAuthoring);
    if (!identity) return TYE_ECS_CAPACITY_V1;
    try {
        std::vector<ComponentType> catalog;
        catalog.reserve(_components.size());
        for (const auto& [type, pool] : _components) { (void)type; catalog.push_back(*pool.Type); }
        auto candidate = std::make_unique<World>(_worldIndex, _worldGeneration, catalog);
        candidate->_identityNamespace = _identityNamespace;
        candidate->_nextIdentity = _nextIdentity;
        candidate->_slots = _slots;
        candidate->_freeSlots = _freeSlots;
        candidate->_children = _children;
        candidate->_catalogHash = _catalogHash;
        // The operation descriptors belong to the immutable module catalog,
        // not the local vector used to construct the candidate's storages.
        for (auto& [type, pool] : candidate->_components) pool.Type = _components.at(type).Type;
        for (std::uint32_t i = 1; i < _slots.size(); ++i) {
            const auto& slot = _slots[i];
            if (slot.Status != State::Live) continue;
            const auto internal = candidate->_registry.create(slot.Internal);
            if (internal != slot.Internal) return TYE_ECS_INVALID_V1;
            candidate->_entitySlots.emplace(internal, i);
            for (const auto& [type, pool] : _components) if (pool.Type->Contains(pool.Storage, slot.Internal)) {
                auto& next = candidate->_components.at(type);
                next.Type->Set(next.Storage, internal, IsMarker(*pool.Type) ? nullptr : pool.Type->ReadAt(pool.Storage, slot.Internal));
            }
        }
        candidate->_refSlots = _refSlots;
        _authorCandidate = std::move(candidate);
        _authoring = identity; _authorSealed = false;_authorFailed=false;
        *output = {identity, _worldIndex, _worldGeneration};
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

World* World::AuthorCandidate(TyeEcsAuthoringTokenV1 token) noexcept {
    return _authorCandidate && !_authorSealed && !_authorFailed && token.Value == _authoring &&
        token.WorldIndex == _worldIndex && token.WorldGeneration == _worldGeneration ? _authorCandidate.get() : nullptr;
}

std::uint32_t World::CreateAuthored(TyeEcsAuthoringTokenV1 token, TyeEcsEntityV1* output) noexcept {
    auto* candidate = AuthorCandidate(token);
    if (!candidate || !output) return TYE_ECS_INVALID_V1;
    TyeEcsEntityV1 entity{};
    const auto result = candidate->QueueCreate({}, &entity);
    if (result != TYE_ECS_OK_V1) return result;
    // Burn candidate identities on abort. Live data remains untouched while
    // dead-slot generations prevent a leaked prepared handle from reviving.
    _nextIdentity = candidate->_nextIdentity;
    try {
        const auto previousSize = _slots.size();
        _freeSlots.reserve(std::max(_freeSlots.capacity(), std::size_t(entity.Slot) + 1));
        _children.resize(std::max(_children.size(), std::size_t(entity.Slot) + 1));
        _slots.resize(std::max(_slots.size(), std::size_t(entity.Slot) + 1));
        auto& slot = _slots[entity.Slot];
        if (slot.Status != State::Dead){_authorFailed=true;return TYE_ECS_INVALID_V1;}
        slot.Generation = entity.Generation == UINT32_MAX ? UINT32_MAX : entity.Generation + 1;
        if (entity.Generation == UINT32_MAX) {
            const auto found = std::find(_freeSlots.begin(), _freeSlots.end(), entity.Slot);
            if (found != _freeSlots.end()) { _freeSlots.erase(found); std::make_heap(_freeSlots.begin(), _freeSlots.end(), std::greater<std::uint32_t>{}); }
        } else if (entity.Slot >= previousSize) IndexDeadSlot(entity.Slot);
        *output = entity;
        return TYE_ECS_OK_V1;
    } catch (...) { _authorFailed=true;return TYE_ECS_EXCEPTION_V1; }
}

const World* World::AuthorView(TyeEcsAuthoringTokenV1 token) const noexcept {
    return ReadyAuthoring(token)==TYE_ECS_OK_V1 ? _authorCandidate.get() : nullptr;
}

std::uint32_t World::AuthorReference(TyeEcsAuthoringTokenV1 token, TyeEcsEntityV1 entity,
                                    TyeEcsEntityRefV1* output) const noexcept {
    if (!output || !_authorCandidate || token.Value != _authoring || token.WorldIndex != _worldIndex ||
        token.WorldGeneration != _worldGeneration || !_authorCandidate->Matches(entity, _authorCandidate->_slots)) return TYE_ECS_INVALID_V1;
    *output = _authorCandidate->_slots[entity.Slot].Persistent;
    return TYE_ECS_OK_V1;
}

std::uint32_t World::SealAuthoring(TyeEcsAuthoringTokenV1 token) noexcept {
    auto* candidate = AuthorCandidate(token);
    if (!candidate) return TYE_ECS_INVALID_V1;
    const auto result = candidate->Commit();
    if (result == TYE_ECS_OK_V1) _authorSealed = true;
    else _authorFailed=true;
    return result;
}
std::uint32_t World::ReadyAuthoring(TyeEcsAuthoringTokenV1 token) const noexcept {
    return _authorCandidate && _authorSealed && token.Value == _authoring &&
        token.WorldIndex == _worldIndex && token.WorldGeneration == _worldGeneration ? TYE_ECS_OK_V1 : TYE_ECS_INVALID_V1;
}
std::uint32_t World::AdoptAuthoring(TyeEcsAuthoringTokenV1 token) noexcept {
    if (ReadyAuthoring(token) != TYE_ECS_OK_V1) return TYE_ECS_INVALID_V1;
    auto candidate = std::move(_authorCandidate);
    _registry.swap(candidate->_registry);
    _slots.swap(candidate->_slots);
    _freeSlots.swap(candidate->_freeSlots);
    _children.swap(candidate->_children);
    _components.swap(candidate->_components);
    _entitySlots.swap(candidate->_entitySlots);
    _refSlots.swap(candidate->_refSlots);
    _nextIdentity = candidate->_nextIdentity;
    _authoring = 0; _authorSealed = false;
    return TYE_ECS_OK_V1;
}
std::uint32_t World::AbortAuthoring(TyeEcsAuthoringTokenV1 token) noexcept {
    if (!_authorCandidate || token.Value != _authoring || token.WorldIndex != _worldIndex ||
        token.WorldGeneration != _worldGeneration) return TYE_ECS_INVALID_V1;
    _authorCandidate.reset(); _authoring = 0; _authorSealed = false;
    return TYE_ECS_OK_V1;
}

const TyeEcsAuthoringApiV1& AuthoringApi() noexcept {
    static const TyeEcsAuthoringApiV1 api{
        [](void* w, TyeEcsAuthoringTokenV1* out) { return w ? static_cast<World*>(w)->BeginAuthoring(out) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t, TyeEcsEntityV1* out) { return w ? static_cast<World*>(w)->CreateAuthored(t,out) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t, TyeEcsEntityV1 e) { auto* c = w ? static_cast<World*>(w)->AuthorCandidate(t) : nullptr; return c ? c->QueueDestroy(e) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t, TyeEcsEntityV1 e, TyeEcsEntityV1 p) { auto* c = w ? static_cast<World*>(w)->AuthorCandidate(t) : nullptr; return c ? c->QueueReparent(e,p) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t, std::uint64_t type, TyeEcsEntityV1 e, const void* value, std::uint32_t bytes) { auto* c = w ? static_cast<World*>(w)->AuthorCandidate(t) : nullptr; return c ? c->QueueSetComponent(type,e,value,bytes) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t, std::uint64_t type, TyeEcsEntityV1 e) { auto* c = w ? static_cast<World*>(w)->AuthorCandidate(t) : nullptr; return c ? c->QueueAddMarker(type,e) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t, std::uint64_t type, TyeEcsEntityV1 e) { auto* c = w ? static_cast<World*>(w)->AuthorCandidate(t) : nullptr; return c ? c->QueueRemoveComponent(type,e) : TYE_ECS_INVALID_V1; },
        [](const void* w, TyeEcsAuthoringTokenV1 t, TyeEcsEntityV1 e, TyeEcsEntityRefV1* out) { return w ? static_cast<const World*>(w)->AuthorReference(t,e,out) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t) { return w ? static_cast<World*>(w)->SealAuthoring(t) : TYE_ECS_INVALID_V1; },
        [](const void* w, TyeEcsAuthoringTokenV1 t) { return w ? static_cast<const World*>(w)->ReadyAuthoring(t) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t) { return w ? static_cast<World*>(w)->AdoptAuthoring(t) : TYE_ECS_INVALID_V1; },
        [](void* w, TyeEcsAuthoringTokenV1 t) { return w ? static_cast<World*>(w)->AbortAuthoring(t) : TYE_ECS_INVALID_V1; },
        [](const void* w,TyeEcsAuthoringTokenV1 t,TyeEcsEntityV1 e) {const auto* c=w?static_cast<const World*>(w)->AuthorView(t):nullptr;return c?c->Alive(e):0u;},
        [](const void* w,TyeEcsAuthoringTokenV1 t,TyeEcsEntityV1 e,TyeEcsEntityV1* out) {const auto* c=w?static_cast<const World*>(w)->AuthorView(t):nullptr;return c?c->Parent(e,out):TYE_ECS_INVALID_V1;},
        [](const void* w,TyeEcsAuthoringTokenV1 t) {const auto* c=w?static_cast<const World*>(w)->AuthorView(t):nullptr;return c?c->Count():0u;},
    };
    return api;
}

const TyeEcsReadApiV1& ReadApi() noexcept {
    static const TyeEcsReadApiV1 api{
        sizeof(TyeEcsReadApiV1), 1, 0x6f2563c9a18e4d72ull,
        [](const void* world, TyeEcsEntityV1 entity) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->Alive(entity) : 0;
        },
        [](const void* world, TyeEcsEntityV1 entity, TyeEcsEntityV1* out) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->Parent(entity, out) : TYE_ECS_INVALID_V1;
        },
        [](const void* world, TyeEcsEntityV1 entity, TyeEcsEntityV1* out,
           std::uint32_t capacity, std::uint32_t* count) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->Children(entity, out, capacity, count)
                         : TYE_ECS_INVALID_V1;
        },
        [](const void* world) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->Count() : 0;
        },
        [](const void* world, std::uint64_t type) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->ComponentCount(type) : 0;
        },
        [](const void* world, std::uint64_t type,
           TyeEcsComponentContractV1* out) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->ComponentContract(type, out)
                         : TYE_ECS_INVALID_V1;
        },
        [](const void* world, std::uint64_t type, std::uint32_t ids,
           TyeEcsReadPageV1 callback, void* context) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->VisitReadPage(
                               type, ids != 0, callback, context) : TYE_ECS_INVALID_V1;
        },
        [](const void* world, const std::uint64_t* types, std::uint32_t count,
           TyeEcsReadJoinV1 callback, void* context) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->VisitReadJoin(
                               types, count, callback, context) : TYE_ECS_INVALID_V1;
        }};
    return api;
}

const TyeEcsEntityRefApiV1& EntityRefApi() noexcept {
    static const TyeEcsEntityRefApiV1 api{
        [](const void* world, TyeEcsEntityV1 entity, TyeEcsEntityRefV1* out) { return world ? static_cast<const World*>(world)->GetRef(entity, out) : TYE_ECS_INVALID_V1; },
        [](const void* world, TyeEcsEntityRefV1 ref, TyeEcsEntityV1* out) { return world ? static_cast<const World*>(world)->ResolveRef(ref, out) : TYE_ECS_INVALID_V1; },
        [](void* world, TyeEcsEntityV1 entity, TyeEcsEntityRefV1 ref) { return world ? static_cast<World*>(world)->AssignRef(entity, ref) : TYE_ECS_INVALID_V1; }};
    return api;
}

const TyeEcsWriteApiV1& WriteApi() noexcept {
    static const TyeEcsWriteApiV1 api{
        sizeof(TyeEcsWriteApiV1), 1, 0x8d7c3b60e214a95full,
        [](void* world, TyeEcsEntityV1 parent, TyeEcsEntityV1* out) -> std::uint32_t {
            return world ? static_cast<World*>(world)->QueueCreate(parent, out) : TYE_ECS_INVALID_V1;
        },
        [](void* world, TyeEcsEntityV1 entity) -> std::uint32_t {
            return world ? static_cast<World*>(world)->QueueDestroy(entity) : TYE_ECS_INVALID_V1;
        },
        [](void* world, TyeEcsEntityV1 child, TyeEcsEntityV1 parent) -> std::uint32_t {
            return world ? static_cast<World*>(world)->QueueReparent(child, parent) : TYE_ECS_INVALID_V1;
        },
        [](void* world, std::uint64_t type, TyeEcsEntityV1 entity,
           const void* value, std::uint32_t bytes) -> std::uint32_t {
            return world ? static_cast<World*>(world)->QueueSetComponent(type, entity, value, bytes)
                         : TYE_ECS_INVALID_V1;
        },
        [](void* world, std::uint64_t type, TyeEcsEntityV1 entity) -> std::uint32_t {
            return world ? static_cast<World*>(world)->QueueRemoveComponent(type, entity)
                         : TYE_ECS_INVALID_V1;
        },
        [](void* world, std::uint64_t type, std::uint32_t ids,
           TyeEcsWritePageV1 callback, void* context) -> std::uint32_t {
            return world ? static_cast<World*>(world)->VisitWritePage(
                               type, ids != 0, callback, context) : TYE_ECS_INVALID_V1;
        },
        [](void* world, const std::uint64_t* types, const std::uint8_t* access,
           std::uint32_t count,
           TyeEcsWriteJoinV1 callback, void* context) -> std::uint32_t {
            return world ? static_cast<World*>(world)->VisitWriteJoin(
                               types, access, count, callback, context) : TYE_ECS_INVALID_V1;
        }};
    return api;
}

const TyeEcsQueryApiV1& QueryApi() noexcept {
    static const TyeEcsQueryApiV1 api{
        sizeof(TyeEcsQueryApiV1), 1, 0xe2bf6da1987c5604ull,
        [](const void* world, std::uint64_t type, TyeEcsEntityV1 entity,
           std::uint32_t* present) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->Contains(type, entity, present)
                         : TYE_ECS_INVALID_V1;
        },
        [](void* world, std::uint64_t type, TyeEcsEntityV1 entity) -> std::uint32_t {
            return world ? static_cast<World*>(world)->QueueAddMarker(type, entity)
                         : TYE_ECS_INVALID_V1;
        },
        [](const void* world, const TyeEcsQueryTermV1* terms, std::uint32_t count,
           TyeEcsReadJoinV1 callback, void* context) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->VisitReadQuery(terms, count, callback, context)
                         : TYE_ECS_INVALID_V1;
        },
        [](void* world, const TyeEcsQueryTermV1* terms, std::uint32_t count,
           TyeEcsWriteJoinV1 callback, void* context) -> std::uint32_t {
            return world ? static_cast<World*>(world)->VisitWriteQuery(terms, count, callback, context)
                         : TYE_ECS_INVALID_V1;
        }};
    return api;
}

std::uint32_t ReadEntities(const void* world, TyeEcsEntityV1* output,
                           std::uint32_t capacity,
                           std::uint32_t* count) noexcept {
    return world ? static_cast<const World*>(world)->ReadEntities(
                       output, capacity, count) : TYE_ECS_INVALID_V1;
}

}  // namespace tye::ecs
