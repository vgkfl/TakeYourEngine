#ifndef TYE_ECS_PRIVATE_WORLD_HPP
#define TYE_ECS_PRIVATE_WORLD_HPP

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsEntityRefApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsAuthoringApi.h>
#include "../base/EcsComponentCatalog.hpp"

#include <entt.hpp>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace tye::ecs {

class World final {
public:
    World(std::uint32_t index, std::uint32_t generation,
          ComponentCatalog catalog = {});
    ~World() = default;
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t QueueCreate(TyeEcsEntityV1 parent, TyeEcsEntityV1* out) noexcept;
    std::uint32_t QueueDestroy(TyeEcsEntityV1 entity) noexcept;
    std::uint32_t QueueReparent(TyeEcsEntityV1 child, TyeEcsEntityV1 parent) noexcept;
    std::uint32_t Commit() noexcept;
    std::uint32_t Alive(TyeEcsEntityV1 entity) const noexcept;
    std::uint32_t Parent(TyeEcsEntityV1 entity, TyeEcsEntityV1* out) const noexcept;
    std::uint32_t Children(TyeEcsEntityV1 entity, TyeEcsEntityV1* out,
                           std::uint32_t capacity, std::uint32_t* count) const noexcept;
    std::uint32_t Count() const noexcept;
    std::uint32_t ReadEntities(TyeEcsEntityV1* output,
                               std::uint32_t capacity,
                               std::uint32_t* count) const noexcept;
    std::uint32_t QueueSetComponent(std::uint64_t type, TyeEcsEntityV1 entity,
                                    const void* value, std::uint32_t bytes) noexcept;
    std::uint32_t QueueRemoveComponent(std::uint64_t type,
                                       TyeEcsEntityV1 entity) noexcept;
    std::uint32_t QueueAddMarker(std::uint64_t type, TyeEcsEntityV1 entity) noexcept;
    std::uint32_t Contains(std::uint64_t type, TyeEcsEntityV1 entity,
                           std::uint32_t* present) const noexcept;
    std::uint32_t ComponentCount(std::uint64_t type) const noexcept;
    std::uint32_t ComponentContract(std::uint64_t type,
                                    TyeEcsComponentContractV1* out) const noexcept;
    std::uint32_t VisitReadPage(std::uint64_t type, bool includeEntities,
                                TyeEcsReadPageV1 callback, void* context) const noexcept;
    std::uint32_t VisitWritePage(std::uint64_t type, bool includeEntities,
                                 TyeEcsWritePageV1 callback, void* context) noexcept;
    std::uint32_t VisitReadJoin(const std::uint64_t* types, std::uint32_t typeCount,
                                TyeEcsReadJoinV1 callback, void* context) const noexcept;
    std::uint32_t VisitWriteJoin(const std::uint64_t* types,
                                 const std::uint8_t* accessFlags,
                                 std::uint32_t typeCount,
                                 TyeEcsWriteJoinV1 callback, void* context) noexcept;
    std::uint32_t VisitReadQuery(const TyeEcsQueryTermV1*, std::uint32_t,
                                 TyeEcsReadJoinV1, void*) const noexcept;
    std::uint32_t VisitWriteQuery(const TyeEcsQueryTermV1*, std::uint32_t,
                                  TyeEcsWriteJoinV1, void*) noexcept;
    std::vector<std::uint8_t> Capture() const;
    std::uint32_t Restore(const void* data, std::size_t bytes) noexcept;
    entt::registry& Registry() noexcept { return _registry; }
    std::uint32_t GetRef(TyeEcsEntityV1, TyeEcsEntityRefV1*) const noexcept;
    std::uint32_t ResolveRef(TyeEcsEntityRefV1, TyeEcsEntityV1*) const noexcept;
    std::uint32_t AssignRef(TyeEcsEntityV1, TyeEcsEntityRefV1) noexcept;
    std::uint32_t BeginAuthoring(TyeEcsAuthoringTokenV1*) noexcept;
    std::uint32_t CreateAuthored(TyeEcsAuthoringTokenV1, TyeEcsEntityV1*) noexcept;
    std::uint32_t AuthorReference(TyeEcsAuthoringTokenV1, TyeEcsEntityV1, TyeEcsEntityRefV1*) const noexcept;
    std::uint32_t SealAuthoring(TyeEcsAuthoringTokenV1) noexcept;
    std::uint32_t ReadyAuthoring(TyeEcsAuthoringTokenV1) const noexcept;
    std::uint32_t AdoptAuthoring(TyeEcsAuthoringTokenV1) noexcept;
    std::uint32_t AbortAuthoring(TyeEcsAuthoringTokenV1) noexcept;
    World* AuthorCandidate(TyeEcsAuthoringTokenV1) noexcept;
    const World* AuthorView(TyeEcsAuthoringTokenV1) const noexcept;

private:
    enum class State : std::uint8_t { Dead, Reserved, Live };
    struct Slot {
        std::uint32_t Generation = 1;
        std::uint32_t Parent = 0;
        State Status = State::Dead;
        entt::entity Internal = entt::null;
        TyeEcsEntityRefV1 Persistent{};
    };
    enum class OperationKind : std::uint8_t {
        Create, Destroy, Reparent, SetComponent, RemoveComponent
    };
    struct Operation {
        OperationKind Kind;
        TyeEcsEntityV1 Entity;
        TyeEcsEntityV1 Parent;
        std::uint64_t Type = 0;
        std::vector<std::uint8_t> Value;
    };
    struct ComponentPool {
        const ComponentType* Type;
        void* Storage;
    };

    bool Matches(TyeEcsEntityV1 entity, const std::vector<Slot>& slots) const noexcept;
    TyeEcsEntityV1 Id(std::uint32_t slot) const noexcept;
    static std::vector<std::vector<std::uint32_t>> BuildChildren(
        const std::vector<Slot>& slots);
    void IndexDeadSlot(std::uint32_t slot) noexcept;
    void DiscardPending() noexcept;
    bool ManagedStorageOnly() const noexcept;
    TyeEcsEntityV1 PublicId(entt::entity entity) const noexcept;
    const ComponentPool* Component(std::uint64_t type) const noexcept;
    std::uint32_t VisitQuery(const TyeEcsQueryTermV1*, std::uint32_t,
                             TyeEcsReadJoinV1, TyeEcsWriteJoinV1,
                             void*) const noexcept;

    std::uint32_t _worldIndex;
    std::uint32_t _worldGeneration;
    std::uint64_t _identityNamespace = 0;
    std::uint64_t _nextIdentity = 1;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint32_t> _refSlots;
    std::uint64_t _catalogHash = 14695981039346656037ull;
    entt::registry _registry;
    std::vector<Slot> _slots;
    std::vector<std::uint32_t> _freeSlots;
    std::vector<std::vector<std::uint32_t>> _children;
    std::vector<Operation> _pending;
    std::map<std::uint64_t, ComponentPool> _components;
    std::unordered_map<entt::entity, std::uint32_t> _entitySlots;
    mutable std::atomic_uint32_t _visitDepth{0};
    std::unique_ptr<World> _authorCandidate;
    std::uint64_t _nextAuthoring = 1, _authoring = 0;
    bool _authorSealed = false,_authorFailed=false;
};

const TyeEcsReadApiV1& ReadApi() noexcept;
const TyeEcsWriteApiV1& WriteApi() noexcept;
const TyeEcsQueryApiV1& QueryApi() noexcept;
const TyeEcsEntityRefApiV1& EntityRefApi() noexcept;
const TyeEcsAuthoringApiV1& AuthoringApi() noexcept;
std::uint32_t ReadEntities(const void* world, TyeEcsEntityV1* output,
                           std::uint32_t capacity,
                           std::uint32_t* count) noexcept;

}  // namespace tye::ecs

#endif
