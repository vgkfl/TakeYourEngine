#include "EcsScriptWorld.hpp"
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <limits>

namespace tye::ecs_script {
namespace {

constexpr std::uint64_t SnapshotMagic = 0x5459455343523033ull;
constexpr std::uint32_t MaxSlots = 0x000ffffeu;

struct Snapshot {
    std::uint64_t Magic;
    std::uint32_t WorldIndex;
    std::uint32_t WorldGeneration;
    std::uint64_t TickIndex;
    std::uint32_t SlotCount;
    std::uint32_t Reserved;
    std::uint64_t ExecutionRevision;
};

bool SameEntity(TyeEcsEntityV1 left, TyeEcsEntityV1 right) noexcept {
    return left.WorldIndex == right.WorldIndex &&
           left.WorldGeneration == right.WorldGeneration &&
           left.Slot == right.Slot && left.Generation == right.Generation;
}

bool ValidEcs(const TyeEcsReadApiV1* api, const void* world) noexcept {
    return api && world && api->StructSize >= sizeof(TyeEcsReadApiV1) &&
           api->Version == 1 && api->ContractHash != 0 && api->Alive;
}

}  // namespace

World::World(std::uint32_t index, std::uint32_t generation)
    : _worldIndex(index), _worldGeneration(generation) {
    if (generation == 0) throw std::invalid_argument("ECS Script World generation is zero");
}

World::~World() {
    if(_authorBatch){CleanupAuthoring(*_authorBatch);_authorBatch.reset();}
    for (std::uint32_t slot = 1; slot < _instances.size(); ++slot)
        if (_instances[slot].State) Retire(slot);
    for (auto& [id, type] : _types) {
        (void)id;
        type.ReleaseCode(type.CodeContext);
    }
}

bool World::Matches(TyeEcsScriptInstanceV1 instance) const noexcept {
    return instance.WorldIndex == _worldIndex &&
           instance.WorldGeneration == _worldGeneration &&
           instance.Slot != 0 && instance.Slot < _instances.size() &&
           instance.Generation != 0 &&
           _instances[instance.Slot].Generation == instance.Generation &&
           _instances[instance.Slot].State != nullptr;
}

void World::Retire(std::uint32_t slot) noexcept {
    auto& instance = _instances[slot];
    auto* state = instance.State;
    if (!state) return;
    const auto type = _types.find(instance.TypeId);
    instance.State = nullptr;
    instance.Type = nullptr;
    instance.Component = nullptr;
    instance.TypeId = 0;
    instance.Entity = {};
    instance.Reference = {};
    instance.Enabled = true;
    _runOrderDirty = true;
    _componentIndexDirty = true;
    _liveSlotsDirty = true;
    _executionCountsDirty = true;
    // Generation zero permanently exhausts a slot instead of reviving an old handle.
    ++instance.Generation;
    if (type != _types.end()) type->second.Destroy(state);
}

std::uint32_t World::RegisterType(const TyeEcsScriptTypeV1* type) noexcept {
    if (_busy || _authorBatch) return TYE_ECS_SCRIPT_BUSY_V1;
    if (!type || type->StructSize < sizeof(TyeEcsScriptTypeV1) ||
        type->Reserved || type->Reserved1 || !type->TypeId ||
        !type->ContractHash || !type->Version ||
        !type->OwnerModuleGeneration || !type->OwnerCodeGeneration ||
        !type->CodeContext || !type->RetainCode || !type->ReleaseCode ||
        !type->Create || !type->Destroy || !type->Tick ||
        (bool(type->ComponentData) != bool(type->ComponentTypeKey)))
        return TYE_ECS_SCRIPT_INVALID_V1;
    if (_types.contains(type->TypeId)) return TYE_ECS_SCRIPT_INVALID_V1;
    if (_types.size() >= 256 || _executionRevision == UINT64_MAX)
        return TYE_ECS_SCRIPT_INVALID_V1;
    if (type->Authoring) {
        const auto& author=*type->Authoring;
        if (author.StructSize < sizeof(author) || author.FieldCount > TYE_SCRIPT_MAX_FIELDS ||
            (author.FieldCount && !author.Fields) || !author.Read || !author.Write ||
            !author.DisplayName || !author.SourcePath ||
            std::strlen(author.DisplayName)>=128 || std::strlen(author.SourcePath)>=256)
            return TYE_ECS_SCRIPT_INVALID_V1;
        for(std::uint32_t i=0;i<author.FieldCount;++i) {
            const auto& field=author.Fields[i];
            if(!field.Id || field.Kind<TYE_SCRIPT_INT32 || field.Kind>TYE_SCRIPT_COMPONENT ||
                ((field.Kind==TYE_SCRIPT_COMPONENT) != (field.ComponentTypeId!=0)) ||
                field.Editable>1 || field.Transient>1 || !std::memchr(field.Name,0,sizeof(field.Name)) || !field.Name[0])
                return TYE_ECS_SCRIPT_INVALID_V1;
            for(std::uint32_t j=0;j<i;++j) if(author.Fields[j].Id==field.Id) return TYE_ECS_SCRIPT_INVALID_V1;
        }
    }
    const auto prior = _contracts.find(type->TypeId);
    if (prior != _contracts.end() &&
        prior->second != std::pair{type->Version, type->ContractHash})
        return TYE_ECS_SCRIPT_LAYOUT_V1;
    try {
        auto order = _executionTypes;
        order.push_back(type->TypeId);
        if (!type->RetainCode(type->CodeContext))
            return TYE_ECS_SCRIPT_CALLBACK_V1;
        try {
            _types.emplace(type->TypeId, *type);
            _contracts.emplace(type->TypeId,
                               std::pair{type->Version, type->ContractHash});
        } catch (...) {
            _types.erase(type->TypeId);
            type->ReleaseCode(type->CodeContext);
            throw;
        }
        _executionTypes.swap(order);
        _executionCountsDirty = true;
        ++_executionRevision;
        _runOrderDirty = true;
        _componentIndexDirty = true;
        return TYE_ECS_SCRIPT_OK_V1;
    } catch (...) { return TYE_ECS_SCRIPT_EXCEPTION_V1; }
}

std::uint32_t World::UnregisterType(std::uint64_t typeId) noexcept {
    if (_busy || _authorBatch) return TYE_ECS_SCRIPT_BUSY_V1;
    const auto type = _types.find(typeId);
    if (type == _types.end()) return TYE_ECS_SCRIPT_INVALID_V1;
    if (_executionRevision == UINT64_MAX) return TYE_ECS_SCRIPT_INVALID_V1;
    for (const auto& instance : _instances)
        if (instance.State && instance.TypeId == typeId)
            return TYE_ECS_SCRIPT_BUSY_V1;
    type->second.ReleaseCode(type->second.CodeContext);
    _types.erase(type);
    _executionCountsDirty = true;
    std::erase(_executionTypes, typeId);
    ++_executionRevision;
    _runOrderDirty = true;
    _componentIndexDirty = true;
    return TYE_ECS_SCRIPT_OK_V1;
}

std::uint32_t World::Attach(const TyeEcsReadApiV1* ecs, const void* ecsWorld,
                            std::uint64_t typeId, TyeEcsEntityV1 entity,
                            TyeEcsScriptInstanceV1* out) noexcept {
    if (_busy || _authorBatch) return TYE_ECS_SCRIPT_BUSY_V1;
    if (!out || !ValidEcs(ecs, ecsWorld)) return TYE_ECS_SCRIPT_INVALID_V1;
    if (entity.WorldIndex != _worldIndex ||
        entity.WorldGeneration != _worldGeneration || !ecs->Alive(ecsWorld, entity))
        return TYE_ECS_SCRIPT_STALE_V1;
    const auto type = _types.find(typeId);
    if (type == _types.end()) return TYE_ECS_SCRIPT_INVALID_V1;
    for (const auto& instance : _instances)
        if (instance.State && instance.TypeId == typeId &&
            SameEntity(instance.Entity, entity))
            return TYE_ECS_SCRIPT_INVALID_V1;
    auto* state = type->second.Create(entity);
    if (!state) return TYE_ECS_SCRIPT_CALLBACK_V1;
    try {
        std::uint32_t slot = 0;
        for (std::uint32_t candidate = 1; candidate < _instances.size(); ++candidate) {
            if (!_instances[candidate].State && _instances[candidate].Generation) { slot = candidate; break; }
        }
        if (!slot) {
            if (_instances.size() > MaxSlots) {
                type->second.Destroy(state);
                return TYE_ECS_SCRIPT_INVALID_V1;
            }
            slot = static_cast<std::uint32_t>(_instances.size());
            _instances.emplace_back();
        }
        auto& instance = _instances[slot];
        auto* component = type->second.ComponentData ? type->second.ComponentData(state) : nullptr;
        if (type->second.ComponentData && !component) throw std::runtime_error("Missing script Data");
        ReserveLiveSlots();
        instance.TypeId = typeId;
        instance.Entity = entity;
        instance.Reference = {};
        instance.Enabled = true;
        instance.State = state;
        instance.Type = &type->second;
        instance.Component = component;
        _runOrderDirty = true;
        _componentIndexDirty = true;
        _liveSlotsDirty = true;
        _executionCountsDirty = true;
        *out = {_worldIndex, _worldGeneration, slot, instance.Generation};
        return TYE_ECS_SCRIPT_OK_V1;
    } catch (...) {
        type->second.Destroy(state);
        return TYE_ECS_SCRIPT_EXCEPTION_V1;
    }
}

std::uint32_t World::Detach(TyeEcsScriptInstanceV1 instance) noexcept {
    if (_busy || _authorBatch) return TYE_ECS_SCRIPT_BUSY_V1;
    if (!Matches(instance)) return TYE_ECS_SCRIPT_STALE_V1;
    Retire(instance.Slot);
    return TYE_ECS_SCRIPT_OK_V1;
}

std::uint32_t World::Alive(TyeEcsScriptInstanceV1 instance) const noexcept {
    return Matches(instance) ? 1u : 0u;
}

std::uint32_t World::Count() const noexcept {
    return static_cast<std::uint32_t>(LiveSlots().size());
}

void World::ReserveLiveSlots() {
    const auto needed=_instances.size()-1;
    if (_liveSlots.capacity()<needed)
        _liveSlots.reserve(std::min<std::size_t>(MaxSlots,
            std::max(needed,std::max<std::size_t>(1,_liveSlots.capacity()*2))));
}

const std::vector<std::uint32_t>& World::LiveSlots() const noexcept {
    // Control Read borrows may run together. Only the first reader rebuilds;
    // the release publishes the prepared vector to the remaining readers.
    if (_liveSlotsDirty.load(std::memory_order_acquire)) {
        std::lock_guard lock(_liveSlotsMutex);
        if (_liveSlotsDirty.load(std::memory_order_relaxed)) {
            _liveSlots.clear();
            for (std::uint32_t slot=1;slot<_instances.size();++slot)
                if (_instances[slot].State) _liveSlots.push_back(slot);
            _liveSlotsDirty.store(false,std::memory_order_release);
        }
    }
    return _liveSlots;
}

struct World::ReferenceRun {
    World* Scripts;
    const TyeEcsReadApiV1* Ecs;
    const TyeEcsEntityRefApiV1* Refs;
    void* Entities;
};

std::uint32_t World::ResolveComponent(void* raw, const TyeScriptComponentRequestV1* request,
        TyeEcsScriptInstanceV1 runtime, void** out) noexcept {
    if (!raw || !request || !out) return TYE_ECS_SCRIPT_INVALID_V1;
    *out = nullptr;
    const auto& run = *static_cast<ReferenceRun*>(raw);
    const auto& world = *run.Scripts;
    if (!world._busy || !world.Matches(runtime)) return TYE_ECS_SCRIPT_STALE_V1;
    const auto& instance = world._instances[runtime.Slot];
    const auto* type = instance.Type;
    if (!type || !request->TypeKey || type->ComponentTypeKey != request->TypeKey)
        return TYE_ECS_SCRIPT_LAYOUT_V1;
    if (!instance.Component || !run.Ecs->Alive(run.Entities, instance.Entity))
        return TYE_ECS_SCRIPT_STALE_V1;
    // Referenced attachment supplies this identity at creation. Plain C callers
    // may attach without it, in which case only that slow path needs Get.
    auto reference = instance.Reference;
    if (!reference.High && (!run.Refs || !run.Refs->Get ||
        run.Refs->Get(run.Entities, instance.Entity, &reference) != TYE_ECS_OK_V1))
        return TYE_ECS_SCRIPT_STALE_V1;
    if (reference.High != request->Entity.High || reference.Low != request->Entity.Low)
        return TYE_ECS_SCRIPT_STALE_V1;
    *out = instance.Component;
    return TYE_ECS_SCRIPT_OK_V1;
}

std::uint32_t World::AcquireComponent(void* raw, const TyeScriptComponentRequestV1* request,
        TyeEcsScriptInstanceV1* runtime, void** out) noexcept {
    if (!raw || !request || !runtime || !out) return TYE_ECS_SCRIPT_INVALID_V1;
    *out = nullptr;
    const auto& run = *static_cast<ReferenceRun*>(raw);
    const auto& world = *run.Scripts;
    TyeEcsEntityV1 entity{};
    if (!world._busy || !run.Refs || !run.Refs->Resolve ||
        run.Refs->Resolve(run.Entities, request->Entity, &entity) != TYE_ECS_OK_V1)
        return TYE_ECS_SCRIPT_STALE_V1;
    const auto targetType = world._componentTypes.find(request->TypeKey);
    if (targetType == world._componentTypes.end()) return TYE_ECS_SCRIPT_LAYOUT_V1;
    const auto found = world._componentIndex.find({targetType->second, entity.Slot});
    if (found == world._componentIndex.end()) return TYE_ECS_SCRIPT_STALE_V1;
    const auto& instance = world._instances[found->second];
    const TyeEcsScriptInstanceV1 candidate{world._worldIndex, world._worldGeneration,
        found->second, instance.Generation};
    const auto result = ResolveComponent(raw, request, candidate, out);
    if (result == TYE_ECS_SCRIPT_OK_V1) *runtime = candidate;
    return result;
}

std::uint32_t World::Tick(const TyeEcsReadApiV1& ecsRead,
                          const TyeEcsWriteApiV1& ecsWrite,
                          void* ecsWorld, const TyeEcsEntityRefApiV1* refs,
                          std::uint64_t group, const TyeScriptServicesV1* services,
                          bool advance) noexcept {
    if (_busy || _authorBatch) return TYE_ECS_SCRIPT_BUSY_V1;
    if (!ValidEcs(&ecsRead, ecsWorld))
        return TYE_ECS_SCRIPT_INVALID_V1;
    if (services && (!services->TypeId || !services->ContractHash || !services->Data))
        return TYE_ECS_SCRIPT_INVALID_V1;
    if (!_pendingDocument.empty()) {
        const auto result=ImportDocument(&ecsRead,refs,ecsWorld,_pendingDocument.data(),_pendingDocument.size());
        if(result!=TYE_ECS_SCRIPT_OK_V1) return result;
        _pendingDocument.clear();
    }
    if (_runOrderDirty) try {
        auto order = PrepareRunOrder(_instances, _executionTypes);
        _runOrder.swap(order);
        _runOrderDirty = false;
    } catch (...) { return TYE_ECS_SCRIPT_EXCEPTION_V1; }
    if (_componentIndexDirty) try {
        decltype(_componentIndex) index;
        decltype(_componentTypes) types;
        for (const auto& [id, type] : _types) if (type.ComponentTypeKey) {
            const auto [entry, inserted] = types.emplace(type.ComponentTypeKey, id);
            // Raw C catalogs can give one callback class multiple identities.
            // Such an alias is ambiguous for typed acquisition, not for Tick.
            if (!inserted) entry->second = 0;
        }
        for (std::uint32_t slot=1; slot<_instances.size(); ++slot) {
            const auto& instance = _instances[slot];
            if (instance.State) index.emplace(std::pair{instance.TypeId, instance.Entity.Slot}, slot);
        }
        _componentIndex.swap(index);
        _componentTypes.swap(types);
        _componentIndexDirty = false;
    } catch (...) { return TYE_ECS_SCRIPT_EXCEPTION_V1; }
    _busy = true;
    ReferenceRun references{this, &ecsRead, refs, ecsWorld};
    const TyeScriptComponentAccessV1 access{&references, AcquireComponent, ResolveComponent};
    if (!group && advance) ++_tickIndex; // Explicit groups do not advance the default clock.
    std::uint32_t result = TYE_ECS_SCRIPT_OK_V1;
    for (const auto slot : _runOrder) {
        auto& instance = _instances[slot];
        if (!instance.State) continue;
        if (!ecsRead.Alive(ecsWorld, instance.Entity)) {
            Retire(slot);
            continue;
        }
        if (!advance || !instance.Enabled) continue;
        const auto* type = instance.Type;
        if (!type) {
            result = TYE_ECS_SCRIPT_INVALID_V1;
            break;
        }
        if (type->ExecutionGroup != group) continue;
        const TyeEcsScriptFrameV1 frame{
            sizeof(TyeEcsScriptFrameV1), 0, _tickIndex,
            instance.Entity, &ecsRead, &ecsWrite, ecsWorld, refs, &access, services};
        if (!type->Tick(instance.State, &frame)) {
            result = TYE_ECS_SCRIPT_CALLBACK_V1;
            // One faulted instance must not starve unrelated entities/types.
            // The author wrapper retains Faulted until removal or replacement.
        }
    }
    _busy = false;
    return result;
}

std::vector<std::uint8_t> World::Capture() const {
    if (_busy || _authorBatch) return {};
    for(const auto& [id,type]:_types) { (void)id;if(!type.Authoring)return {}; }
    const auto document=_pendingDocument.empty()?ExportDocument():_pendingDocument;
    if(document.empty())return {};
    const Snapshot state{SnapshotMagic, _worldIndex, _worldGeneration,
                         _tickIndex, static_cast<std::uint32_t>(_instances.size()), 0, _executionRevision};
    std::vector<std::uint8_t> bytes(sizeof(state) +
                                    _instances.size() * sizeof(std::uint32_t) + document.size());
    std::memcpy(bytes.data(), &state, sizeof(state));
    for (std::size_t index = 0; index < _instances.size(); ++index)
        std::memcpy(bytes.data() + sizeof(state) +
                        index * sizeof(std::uint32_t),
                    &_instances[index].Generation, sizeof(std::uint32_t));
    std::memcpy(bytes.data()+sizeof(state)+_instances.size()*sizeof(std::uint32_t),document.data(),document.size());
    return bytes;
}

std::uint32_t World::Restore(const void* data, std::size_t bytes) noexcept {
    if (!data || bytes < sizeof(Snapshot) || _busy || _authorBatch || !_types.empty())
        return TYE_ECS_SCRIPT_INVALID_V1;
    Snapshot state{};
    std::memcpy(&state, data, sizeof(state));
    if (state.Magic != SnapshotMagic || state.WorldIndex != _worldIndex ||
        state.WorldGeneration != _worldGeneration || state.Reserved != 0 ||
        state.SlotCount == 0 || state.SlotCount > MaxSlots + 1 ||
        !state.ExecutionRevision || state.ExecutionRevision > UINT64_MAX-257 ||
        bytes < sizeof(state) +
                     static_cast<std::size_t>(state.SlotCount) * sizeof(std::uint32_t)+12)
        return TYE_ECS_SCRIPT_LAYOUT_V1;
    try {
        std::vector<Instance> next(state.SlotCount);
        for (std::size_t index = 0; index < next.size(); ++index) {
            std::memcpy(&next[index].Generation,
                        static_cast<const std::uint8_t*>(data) + sizeof(state) +
                            index * sizeof(std::uint32_t),
                        sizeof(std::uint32_t));
        }
        const auto offset=sizeof(state)+next.size()*sizeof(std::uint32_t);
        std::vector<std::uint8_t> document(static_cast<const std::uint8_t*>(data)+offset,static_cast<const std::uint8_t*>(data)+bytes);
        if(!ValidScriptDocument(document.data(),document.size()))return TYE_ECS_SCRIPT_LAYOUT_V1;
        _pendingDocument.swap(document);
        _instances = std::move(next);
        _liveSlots.clear();_liveSlotsDirty=false;
        _executionCountsDirty = true;
        _tickIndex = state.TickIndex;
        _executionRevision = state.ExecutionRevision;
        return TYE_ECS_SCRIPT_OK_V1;
    } catch (...) { return TYE_ECS_SCRIPT_EXCEPTION_V1; }
}

const TyeEcsScriptWorldApiV1& Api() noexcept {
    static const TyeEcsScriptWorldApiV1 api{
        sizeof(TyeEcsScriptWorldApiV1), 7, MakeTypeId("tye.ecs.script.world.v7;recursive-fields-transient"),
        [](void* world, const TyeEcsScriptTypeV1* type) -> std::uint32_t {
            return world ? static_cast<World*>(world)->RegisterType(type)
                         : TYE_ECS_SCRIPT_INVALID_V1;
        },
        [](void* world, std::uint64_t typeId) -> std::uint32_t {
            return world ? static_cast<World*>(world)->UnregisterType(typeId)
                         : TYE_ECS_SCRIPT_INVALID_V1;
        },
        [](void* world, const TyeEcsReadApiV1* ecs, const void* ecsWorld,
           std::uint64_t typeId, TyeEcsEntityV1 entity,
           TyeEcsScriptInstanceV1* out) -> std::uint32_t {
            return world ? static_cast<World*>(world)->Attach(
                               ecs, ecsWorld, typeId, entity, out)
                         : TYE_ECS_SCRIPT_INVALID_V1;
        },
        [](void* world, TyeEcsScriptInstanceV1 instance) -> std::uint32_t {
            return world ? static_cast<World*>(world)->Detach(instance)
                         : TYE_ECS_SCRIPT_INVALID_V1;
        },
        [](const void* world, TyeEcsScriptInstanceV1 instance) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->Alive(instance) : 0u;
        },
        [](const void* world) -> std::uint32_t {
            return world ? static_cast<const World*>(world)->Count() : 0u;
        },
        [](const void* w){return w?static_cast<const World*>(w)->TypeCount():0u;},
        [](const void* w,std::uint32_t i,TyeScriptTypeInfoV1* o){return w?static_cast<const World*>(w)->ReadType(i,o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,std::uint64_t t,std::uint32_t i,TyeScriptFieldV1* o){return w?static_cast<const World*>(w)->ReadField(t,i,o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,std::uint32_t i,TyeScriptInstanceInfoV1* o){return w?static_cast<const World*>(w)->ReadInstance(i,o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,TyeEcsScriptInstanceV1 i,std::uint64_t f,TyeScriptValueV1* o){return w?static_cast<const World*>(w)->ReadValue(i,f,o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,TyeEcsScriptInstanceV1 i,std::uint64_t f,const TyeScriptValueV1* o){return w?static_cast<World*>(w)->WriteValue(i,f,o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,TyeEcsScriptInstanceV1 i,std::uint32_t e){return w?static_cast<World*>(w)->SetEnabled(i,e):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,const TyeEcsReadApiV1* e,const TyeEcsEntityRefApiV1* r,const void* ew,std::uint64_t t,TyeEcsEntityV1 i,TyeEcsScriptInstanceV1* o){return w?static_cast<World*>(w)->AttachReferenced(e,r,ew,t,i,o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,void* out,std::uint32_t capacity,std::uint32_t* size)->std::uint32_t {
            if(!w || !size)return TYE_ECS_SCRIPT_INVALID_V1;
            try {const auto bytes=static_cast<const World*>(w)->ExportDocument();if(bytes.empty())return TYE_ECS_SCRIPT_BUSY_V1;
                *size=bytes.size();if(capacity<bytes.size() || !out)return TYE_ECS_SCRIPT_BUSY_V1;std::memcpy(out,bytes.data(),bytes.size());return TYE_ECS_SCRIPT_OK_V1;}
            catch(...){return TYE_ECS_SCRIPT_EXCEPTION_V1;}},
        [](void* w,const TyeEcsReadApiV1* e,const TyeEcsEntityRefApiV1* r,const void* ew,const void* b,std::uint32_t n){return w?static_cast<World*>(w)->ImportDocument(e,r,ew,b,n):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,TyeScriptExecutionInfoV1* o){return w?static_cast<const World*>(w)->DescribeExecution(o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,std::uint64_t r,std::uint32_t i,TyeScriptExecutionTypeV1* o){return w?static_cast<const World*>(w)->ReadExecutionType(r,i,o):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,std::uint64_t r,const std::uint64_t* t,std::uint32_t n){return w?static_cast<World*>(w)->SetExecutionOrder(r,t,n):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,const TyeEcsReadApiV1* r,const TyeEcsWriteApiV1* a,void* ew,
           const TyeEcsEntityRefApiV1* refs,std::uint64_t group,const TyeScriptServicesV1* services) {
            return w && r && a && group ? static_cast<World*>(w)->Tick(*r,*a,ew,refs,group,services)
                : TYE_ECS_SCRIPT_INVALID_V1;
        }};
    return api;
}

}  // namespace tye::ecs_script
