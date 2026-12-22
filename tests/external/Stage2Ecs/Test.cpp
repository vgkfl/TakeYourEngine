#include "TestBridge.h"
#include "TestComponents.hpp"
#include <Ecs/include/Interface/tye/ecs/EcsEntityRefApi.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Library {
    void* Handle = nullptr;
    explicit Library(const char* path) {
        Handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!Handle) throw std::runtime_error(dlerror());
    }
    ~Library() { Close(); }
    void Close() { if (Handle) { dlclose(Handle); Handle = nullptr; } }
    template <typename T>
    T Symbol(const char* name) const {
        auto* value = dlsym(Handle, name);
        if (!value) throw std::runtime_error(name);
        return reinterpret_cast<T>(value);
    }
};

struct TestApi {
    decltype(TyeEcsWriteApiV1::QueueCreate) QueueCreate;
    decltype(TyeEcsWriteApiV1::QueueDestroy) QueueDestroy;
    decltype(TyeEcsWriteApiV1::QueueReparent) QueueReparent;
    decltype(TyeEcsReadApiV1::Alive) Alive;
    decltype(TyeEcsReadApiV1::Parent) Parent;
    decltype(TyeEcsReadApiV1::Children) Children;
    decltype(TyeEcsReadApiV1::Count) Count;
};

struct DomainLibrary {
    Library Binary;
    const TyeEcsReadApiV1& Read;
    const TyeEcsWriteApiV1& Write;
    uint32_t (*ReadEntities)(const void*, TyeEcsEntityV1*, uint32_t, uint32_t*);
    TestApi Api;
    void* (*Create)(uint32_t, uint32_t);
    void* (*CreateEmpty)(uint32_t, uint32_t);
    void* (*CreateUnsafe)(uint32_t, uint32_t);
    void (*Destroy)(void*);
    uint32_t (*Commit)(void*);
    uint32_t (*Capture)(const void*, void*, uint32_t, uint32_t*);
    uint32_t (*Restore)(void*, const void*, uint32_t);
    uint32_t (*SeedRegistryProbe)(void*, uint32_t*);
    uint32_t (*RegistryProbeAlive)(void*, uint32_t);
    uint32_t (*RetireRegistryProbe)(void*, uint32_t);
    uint32_t (*SeedProbeOnPosition)(void*, uint32_t*);
    uint32_t (*RemoveProbeComponent)(void*, uint32_t);
    const void* (*PositionAddress)(void*, uint32_t);

    explicit DomainLibrary(const char* path)
        : Binary(path),
          Read(*Binary.Symbol<const TyeEcsReadApiV1* (*)()>("Stage2GetReadApi")()),
          Write(*Binary.Symbol<const TyeEcsWriteApiV1* (*)()>("Stage2GetWriteApi")()),
          ReadEntities(Binary.Symbol<decltype(ReadEntities)>("Stage2ReadEntities")),
          Api{Write.QueueCreate, Write.QueueDestroy, Write.QueueReparent,
              Read.Alive, Read.Parent, Read.Children, Read.Count},
          Create(Binary.Symbol<void* (*)(uint32_t, uint32_t)>("Stage2CreateWorld")),
          CreateEmpty(Binary.Symbol<void* (*)(uint32_t, uint32_t)>(
              "Stage2CreateEmptyCatalogWorld")),
          CreateUnsafe(Binary.Symbol<void* (*)(uint32_t, uint32_t)>(
              "Stage2CreateUnsafeCatalogWorld")),
          Destroy(Binary.Symbol<void (*)(void*)>("Stage2DestroyWorld")),
          Commit(Binary.Symbol<uint32_t (*)(void*)>("Stage2CommitWorld")),
          Capture(Binary.Symbol<uint32_t (*)(const void*, void*, uint32_t, uint32_t*)>(
              "Stage2CaptureWorld")),
          Restore(Binary.Symbol<uint32_t (*)(void*, const void*, uint32_t)>(
              "Stage2RestoreWorld")),
          SeedRegistryProbe(Binary.Symbol<uint32_t (*)(void*, uint32_t*)>(
              "Stage2SeedRegistryProbe")),
          RegistryProbeAlive(Binary.Symbol<uint32_t (*)(void*, uint32_t)>(
              "Stage2RegistryProbeAlive")),
          RetireRegistryProbe(Binary.Symbol<uint32_t (*)(void*, uint32_t)>(
              "Stage2RetireRegistryProbe")),
          SeedProbeOnPosition(Binary.Symbol<uint32_t (*)(void*, uint32_t*)>(
              "Stage2SeedProbeOnPosition")),
          RemoveProbeComponent(Binary.Symbol<uint32_t (*)(void*, uint32_t)>(
              "Stage2RemoveProbeComponent")),
          PositionAddress(Binary.Symbol<const void* (*)(void*, uint32_t)>(
              "Stage2PositionAddress")) {
        Check(Read.StructSize == sizeof(Read) && Write.StructSize == sizeof(Write) &&
              Read.Version == 1 && Write.Version == 1 &&
              Read.ContractHash != 0 && Write.ContractHash != 0 &&
              ReadEntities != nullptr,
              "production ECS API is incomplete");
    }
};

struct World {
    DomainLibrary& Library;
    void* Instance;
    World(DomainLibrary& library, uint32_t index, uint32_t generation)
        : Library(library), Instance(library.Create(index, generation)) {
        Check(Instance != nullptr, "cannot construct ECS World");
    }
    ~World() { Library.Destroy(Instance); }
    World(const World&) = delete;
    World& operator=(const World&) = delete;
};

struct Consumer {
    Library Binary;
    TyeEcsComponentContractV1 (*Contract)();
    TyeEcsReadPageV1 ReadPage;
    TyeEcsWritePageV1 WritePage;
    TyeEcsReadJoinV1 ReadJoin;
    TyeEcsWriteJoinV1 WriteJoin;
    explicit Consumer(const char* path)
        : Binary(path),
          Contract(Binary.Symbol<TyeEcsComponentContractV1 (*)()>("Stage2GetContract")),
          ReadPage(Binary.Symbol<TyeEcsReadPageV1>("Stage2ReadPage")),
          WritePage(Binary.Symbol<TyeEcsWritePageV1>("Stage2WritePage")),
          ReadJoin(Binary.Symbol<TyeEcsReadJoinV1>("Stage2ReadJoin")),
          WriteJoin(Binary.Symbol<TyeEcsWriteJoinV1>("Stage2WriteJoin")) {}
};

TyeEcsEntityV1 Create(const TestApi& api, World& world,
                      TyeEcsEntityV1 parent = {}) {
    TyeEcsEntityV1 entity{};
    Check(api.QueueCreate(world.Instance, parent, &entity) == TYE_ECS_OK_V1,
          "queue create failed");
    return entity;
}

void TestEntityEnumeration(DomainLibrary& domain) {
    World world(domain, 83, 4);
    const auto list = domain.ReadEntities;
    std::uint32_t count = 99;
    Check(list(world.Instance, nullptr, 0, &count) == TYE_ECS_OK_V1 &&
              count == 0,
          "empty World enumeration failed");
    const auto root = Create(domain.Api, world);
    const auto child = Create(domain.Api, world, root);
    const auto empty = Create(domain.Api, world);
    Check(list(world.Instance, nullptr, 0, &count) == TYE_ECS_OK_V1 &&
              count == 0,
          "uncommitted entities leaked into enumeration");
    Check(domain.Commit(world.Instance) == TYE_ECS_OK_V1,
          "entity enumeration setup commit failed");
    TyeEcsEntityV1 sentinel{99, 99, 99, 99};
    Check(list(world.Instance, &sentinel, 1, &count) ==
              TYE_ECS_CAPACITY_V1 && count == 3 && sentinel.Slot == 99,
          "short entity list wrote partial output");
    std::array<TyeEcsEntityV1, 3> entities{};
    Check(list(world.Instance, entities.data(), entities.size(), &count) ==
              TYE_ECS_OK_V1 && count == 3 &&
              entities[0].Slot == root.Slot &&
              entities[1].Slot == child.Slot &&
              entities[2].Slot == empty.Slot &&
              entities[0].WorldIndex == root.WorldIndex &&
              entities[0].WorldGeneration == root.WorldGeneration &&
              entities[0].Generation == root.Generation &&
              domain.Read.ComponentCount(world.Instance, PositionType) == 0,
          "enumeration omitted a root, child, or component-free entity");
    Check(domain.Write.QueueDestroy(world.Instance, root) == TYE_ECS_OK_V1 &&
              domain.Commit(world.Instance) == TYE_ECS_OK_V1 &&
              list(world.Instance, entities.data(), entities.size(), &count) ==
                  TYE_ECS_OK_V1 && count == 2 &&
              entities[0].Slot == child.Slot && entities[1].Slot == empty.Slot &&
              !domain.Read.Alive(world.Instance, root),
          "destroyed entity remained visible in enumeration");
    const auto replacement = Create(domain.Api, world);
    Check(domain.Commit(world.Instance) == TYE_ECS_OK_V1 &&
              replacement.Slot == root.Slot &&
              replacement.Generation != root.Generation &&
              list(world.Instance, entities.data(), entities.size(), &count) ==
                  TYE_ECS_OK_V1 && count == 3 &&
              entities[0].Slot == replacement.Slot &&
              entities[0].Generation == replacement.Generation,
          "reused slot retained a stale entity generation");
    Check(list(nullptr, entities.data(), entities.size(), &count) ==
              TYE_ECS_INVALID_V1 &&
              list(world.Instance, entities.data(), entities.size(), nullptr) ==
                  TYE_ECS_INVALID_V1,
          "invalid entity enumeration arguments were accepted");
}

using ComponentValues = std::map<std::uint32_t, std::vector<std::uint8_t>>;

ComponentValues ReadValues(const DomainLibrary& domain, const void* world,
                           std::uint64_t type, std::uint32_t elementBytes) {
    ComponentValues result;
    struct Context {
        ComponentValues* Values;
        std::uint32_t ElementBytes;
    } context{&result, elementBytes};
    Check(domain.Read.VisitPage(
              world, type, 1,
              [](void* opaque, const TyeEcsEntityV1* entities,
                 const void* values, std::uint32_t count,
                 std::uint32_t stride) -> std::uint32_t {
                  auto& target = *static_cast<Context*>(opaque);
                  if (!entities || stride != target.ElementBytes) return 0;
                  const auto* data = static_cast<const std::uint8_t*>(values);
                  for (std::uint32_t row = 0; row < count; ++row) {
                      auto& copy = (*target.Values)[entities[row].Slot];
                      copy.assign(data + row * stride,
                                  data + (row + 1) * stride);
                  }
                  return 1;
              }, &context) == TYE_ECS_OK_V1,
          "component value read failed");
    return result;
}

void TestComponentSnapshot(DomainLibrary& domain, World& source,
                           TyeEcsEntityV1 root, TyeEcsEntityV1 child,
                           TyeEcsEntityV1 grandchild) {
    struct Header {
        std::uint64_t Magic;
        std::uint32_t WorldIndex, WorldGeneration, SlotCount, ComponentCount;
        std::uint64_t CatalogHash;
        std::uint64_t IdentityNamespace, NextIdentity;
    };
    struct Slot {
        std::uint32_t Generation, Parent;
        std::uint8_t Live, Reserved[3];
        std::uint32_t Reserved1;
        TyeEcsEntityRefV1 Persistent;
    };
    struct Component {
        std::uint64_t TypeId, LayoutHash;
        std::uint32_t Version, ElementBytes, Count, Reserved;
    };
    struct Value { std::uint32_t Slot, Generation; };
    static_assert(sizeof(Header) == 48 && sizeof(Slot) == 32 &&
                  sizeof(Component) == 32 && sizeof(Value) == 8);

    const auto positions = ReadValues(domain, source.Instance, PositionType,
                                      sizeof(Position));
    const auto velocities = ReadValues(domain, source.Instance, VelocityType,
                                       sizeof(Velocity));
    Check(positions.size() == 100 && velocities.size() == 133,
          "component snapshot fixture has wrong sparse pools");
    std::uint32_t needed = 0;
    Check(domain.Capture(source.Instance, nullptr, 0, &needed) ==
              TYE_ECS_CAPACITY_V1 && needed > sizeof(Header),
          "component-bearing World snapshot size probe failed");
    std::vector<std::uint8_t> snapshot(needed);
    Check(domain.Capture(source.Instance, snapshot.data(), needed, &needed) ==
              TYE_ECS_OK_V1,
          "component-bearing World capture failed");
    World restored(domain, root.WorldIndex, root.WorldGeneration);
    Check(domain.Restore(restored.Instance, snapshot.data(), needed) ==
              TYE_ECS_OK_V1 &&
              domain.Api.Alive(restored.Instance, root) &&
              domain.Api.Alive(restored.Instance, child) &&
              domain.Api.Alive(restored.Instance, grandchild) &&
              ReadValues(domain, restored.Instance, PositionType,
                         sizeof(Position)) == positions &&
              ReadValues(domain, restored.Instance, VelocityType,
                         sizeof(Velocity)) == velocities,
          "component restore lost identity or sparse values");
    TyeEcsEntityV1 parent{};
    Check(domain.Api.Parent(restored.Instance, grandchild, &parent) ==
              TYE_ECS_OK_V1 && parent.Slot == root.Slot,
          "component restore lost the published tree");

    const Position changed{9001, 9002};
    const auto changedSlot = positions.begin()->first;
    Slot changedRecord{};
    std::memcpy(&changedRecord,
                snapshot.data() + sizeof(Header) + changedSlot * sizeof(Slot),
                sizeof(changedRecord));
    const TyeEcsEntityV1 changedEntity{
        root.WorldIndex, root.WorldGeneration, changedSlot,
        changedRecord.Generation};
    Check(domain.Write.QueueSetComponent(restored.Instance, PositionType,
                                         changedEntity, &changed,
                                         sizeof(changed)) == TYE_ECS_OK_V1 &&
              domain.Commit(restored.Instance) == TYE_ECS_OK_V1,
          "restored component could not be changed independently");
    const auto retained = ReadValues(domain, restored.Instance, PositionType,
                                     sizeof(Position));
    Check(retained != positions &&
              ReadValues(domain, source.Instance, PositionType,
                         sizeof(Position)) == positions,
          "restored component shares storage with captured World");

    Header header{};
    std::memcpy(&header, snapshot.data(), sizeof(header));
    Check(header.ComponentCount == 2 && header.SlotCount > changedSlot,
          "component snapshot header has wrong catalog or slots");
    const auto componentOffset = sizeof(Header) +
                                 header.SlotCount * sizeof(Slot);
    Component first{};
    std::memcpy(&first, snapshot.data() + componentOffset, sizeof(first));
    Check(first.TypeId == PositionType && first.Count >= 2,
          "component snapshot fixture has wrong first pool");
    const auto firstValueOffset = componentOffset + sizeof(Component);
    const auto secondValueOffset = firstValueOffset +
                                   sizeof(Value) + first.ElementBytes;
    const auto reject = [&](const std::vector<std::uint8_t>& invalid,
                            const char* message) {
        Check(domain.Restore(restored.Instance, invalid.data(),
                             static_cast<std::uint32_t>(invalid.size())) ==
                  TYE_ECS_LAYOUT_V1 &&
                  domain.Api.Alive(restored.Instance, grandchild) &&
                  domain.Api.Parent(restored.Instance, grandchild, &parent) ==
                      TYE_ECS_OK_V1 && parent.Slot == root.Slot &&
                  ReadValues(domain, restored.Instance, PositionType,
                             sizeof(Position)) == retained &&
                  ReadValues(domain, restored.Instance, VelocityType,
                             sizeof(Velocity)) == velocities,
              message);
    };
    auto malformed = snapshot;
    ++malformed[componentOffset + offsetof(Component, Version)];
    reject(malformed, "version mismatch changed existing World");
    malformed = snapshot;
    ++malformed[componentOffset + offsetof(Component, LayoutHash)];
    reject(malformed, "layout mismatch changed existing World");
    malformed = snapshot;
    std::memcpy(malformed.data() + secondValueOffset,
                snapshot.data() + firstValueOffset, sizeof(Value));
    reject(malformed, "duplicate component owner changed existing World");
    malformed = snapshot;
    Value wrongGeneration{};
    std::memcpy(&wrongGeneration,
                malformed.data() + firstValueOffset, sizeof(wrongGeneration));
    ++wrongGeneration.Generation;
    std::memcpy(malformed.data() + firstValueOffset,
                &wrongGeneration, sizeof(wrongGeneration));
    reject(malformed, "stale component generation changed existing World");
    malformed = snapshot;
    const Value dead{0, 1};
    std::memcpy(malformed.data() + firstValueOffset, &dead, sizeof(dead));
    reject(malformed, "invalid component owner changed existing World");
    malformed = snapshot;
    malformed.pop_back();
    reject(malformed, "truncated component value changed existing World");
    malformed = snapshot;
    malformed.push_back(0);
    reject(malformed, "trailing component bytes changed existing World");
    auto* wrongCatalog = domain.CreateEmpty(root.WorldIndex,
                                             root.WorldGeneration);
    Check(wrongCatalog &&
              domain.Restore(wrongCatalog, snapshot.data(), needed) ==
                  TYE_ECS_LAYOUT_V1,
          "component snapshot crossed an incompatible project catalog");
    domain.Destroy(wrongCatalog);
    Check(domain.Restore(restored.Instance, snapshot.data(), needed) ==
              TYE_ECS_OK_V1 &&
              ReadValues(domain, restored.Instance, PositionType,
                         sizeof(Position)) == positions,
          "valid restore could not replace existing components");
}

void TestSnapshotEligibility(DomainLibrary& domain) {
    struct SnapshotComponent {
        std::uint64_t TypeId, LayoutHash;
        std::uint32_t Version, ElementBytes, Count, Reserved;
    };
    struct SnapshotValue { std::uint32_t Slot, Generation; };
    static_assert(sizeof(SnapshotComponent) == 32 && sizeof(SnapshotValue) == 8);
    std::unique_ptr<void, decltype(domain.Destroy)> unsafe(
        domain.CreateUnsafe(12, 1), domain.Destroy);
    Check(unsafe != nullptr, "unsafe snapshot fixture could not create World");
    TyeEcsEntityV1 entity{};
    Check(domain.Write.QueueCreate(unsafe.get(), {}, &entity) == TYE_ECS_OK_V1 &&
              domain.Commit(unsafe.get()) == TYE_ECS_OK_V1,
          "unsafe snapshot fixture could not create entity");
    uint32_t needed = 0;
    Check(domain.Capture(unsafe.get(), nullptr, 0, &needed) ==
              TYE_ECS_CAPACITY_V1 && needed != 0,
          "empty non-opted component pool blocked tree capture");
    std::vector<std::uint8_t> fabricated(needed);
    Check(domain.Capture(unsafe.get(), fabricated.data(), needed, &needed) ==
              TYE_ECS_OK_V1,
          "empty non-opted component pool could not capture tree");
    uint32_t marker = 1;
    const PointerComponent value{&marker};
    Check(domain.Write.QueueSetComponent(unsafe.get(), PointerType, entity,
                                         &value, sizeof(value)) == TYE_ECS_OK_V1 &&
              domain.Commit(unsafe.get()) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(unsafe.get(), PointerType) == 1 &&
              domain.Capture(unsafe.get(), nullptr, 0, &needed) ==
                  TYE_ECS_INVALID_V1 &&
              domain.Read.Alive(unsafe.get(), entity) == 1,
          "non-opted pointer component was captured as native bytes");
    const std::uint32_t count = 1;
    std::memcpy(fabricated.data() + fabricated.size() -
                    sizeof(SnapshotComponent) + offsetof(SnapshotComponent, Count),
                &count, sizeof(count));
    const auto valueOffset = fabricated.size();
    fabricated.resize(valueOffset + sizeof(SnapshotValue) + sizeof(value));
    const SnapshotValue owner{entity.Slot, entity.Generation};
    std::memcpy(fabricated.data() + valueOffset, &owner, sizeof(owner));
    std::memcpy(fabricated.data() + valueOffset + sizeof(owner), &value,
                sizeof(value));
    Check(domain.Restore(unsafe.get(), fabricated.data(), fabricated.size()) ==
              TYE_ECS_LAYOUT_V1 &&
              domain.Read.ComponentCount(unsafe.get(), PointerType) == 1 &&
              domain.Read.Alive(unsafe.get(), entity) == 1,
          "non-opted pointer component was restored from native bytes");
}

void TestFreeSlotReuse(DomainLibrary& domain) {
    const auto& api = domain.Api;
    World world(domain, 9, 1);
    const auto first = Create(api, world);
    const auto second = Create(api, world);
    const auto third = Create(api, world);
    const auto fourth = Create(api, world);
    Check(domain.Commit(world.Instance) == TYE_ECS_OK_V1,
          "free-slot fixture commit failed");

    const auto transient = Create(api, world);
    Check(api.QueueDestroy(world.Instance, transient) == TYE_ECS_OK_V1 &&
              domain.Commit(world.Instance) == TYE_ECS_OK_V1 &&
              !api.Alive(world.Instance, transient),
          "create/destroy in one batch did not leave a free slot");
    const auto afterTransient = Create(api, world);
    Check(afterTransient.Slot == transient.Slot &&
              afterTransient.Generation != transient.Generation &&
              domain.Commit(world.Instance) == TYE_ECS_OK_V1,
          "create/destroy in one batch lost slot reuse or generation");

    Check(api.QueueDestroy(world.Instance, third) == TYE_ECS_OK_V1 &&
              api.QueueDestroy(world.Instance, first) == TYE_ECS_OK_V1 &&
              domain.Commit(world.Instance) == TYE_ECS_OK_V1,
          "free-slot fixture destroy failed");
    const auto reservedFirst = Create(api, world);
    const auto reservedThird = Create(api, world);
    Check(reservedFirst.Slot == first.Slot &&
              reservedThird.Slot == third.Slot &&
              reservedFirst.Generation != first.Generation &&
              reservedThird.Generation != third.Generation,
          "free slots were not reused in ascending order");
    Check(api.QueueDestroy(world.Instance, second) == TYE_ECS_OK_V1 &&
              api.QueueDestroy(world.Instance, second) == TYE_ECS_OK_V1 &&
              domain.Commit(world.Instance) == TYE_ECS_STALE_V1 &&
              !api.Alive(world.Instance, reservedFirst) &&
              !api.Alive(world.Instance, reservedThird) &&
              api.Alive(world.Instance, second),
          "rejected batch published reserved slots or changed live entities");
    const auto retriedFirst = Create(api, world);
    const auto retriedThird = Create(api, world);
    Check(retriedFirst.Slot == first.Slot &&
              retriedThird.Slot == third.Slot &&
              retriedFirst.Generation != reservedFirst.Generation &&
              retriedThird.Generation != reservedThird.Generation &&
              domain.Commit(world.Instance) == TYE_ECS_OK_V1,
          "rejected create did not return slots with fresh generations");

    Check(api.QueueDestroy(world.Instance, retriedThird) == TYE_ECS_OK_V1 &&
              api.QueueDestroy(world.Instance, retriedFirst) == TYE_ECS_OK_V1 &&
              domain.Commit(world.Instance) == TYE_ECS_OK_V1,
          "pre-restore free-slot fixture destroy failed");
    uint32_t snapshotBytes = 0;
    Check(domain.Capture(world.Instance, nullptr, 0, &snapshotBytes) ==
              TYE_ECS_CAPACITY_V1 && snapshotBytes != 0,
          "free-slot snapshot size probe failed");
    std::vector<uint8_t> snapshot(snapshotBytes);
    Check(domain.Capture(world.Instance, snapshot.data(), snapshotBytes,
                         &snapshotBytes) == TYE_ECS_OK_V1,
          "free-slot snapshot capture failed");
    World restored(domain, 9, 1);
    Check(domain.Restore(restored.Instance, snapshot.data(), snapshotBytes) ==
              TYE_ECS_OK_V1 && api.Alive(restored.Instance, second) &&
              api.Alive(restored.Instance, fourth),
          "free-slot restore changed live entities");
    const auto restoredFirst = Create(api, restored);
    const auto restoredThird = Create(api, restored);
    Check(restoredFirst.Slot == first.Slot &&
              restoredThird.Slot == third.Slot &&
              restoredFirst.Generation != retriedFirst.Generation &&
              restoredThird.Generation != retriedThird.Generation &&
              domain.Commit(restored.Instance) == TYE_ECS_OK_V1 &&
              api.Alive(restored.Instance, restoredFirst) &&
              api.Alive(restored.Instance, restoredThird),
          "restored free slots were not reused with fresh generations");
    const Position restoredValue{441, 882};
    Check(domain.Write.QueueSetComponent(restored.Instance, PositionType,
                                         restoredFirst, &restoredValue,
                                         sizeof(restoredValue)) == TYE_ECS_OK_V1 &&
              domain.Commit(restored.Instance) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(restored.Instance, PositionType) == 1,
          "restored World lost its compiled storage pointer");
    uint32_t restoredRows = 0;
    Check(domain.Read.VisitPage(
              restored.Instance, PositionType, 0,
              [](void* context, const TyeEcsEntityV1*, const void* values,
                 uint32_t count, uint32_t stride) -> uint32_t {
                  if (count != 1 || stride != sizeof(Position) ||
                      static_cast<const Position*>(values)->X != 441) return 0;
                  *static_cast<uint32_t*>(context) += count;
                  return 1;
              }, &restoredRows) == TYE_ECS_OK_V1 && restoredRows == 1,
          "restored typed storage could not be borrowed");
}

void TestBulkDelete(DomainLibrary& domain) {
    const auto& api = domain.Api;
    World world(domain, 10, 1);
    const auto root = Create(api, world);
    const auto survivor = Create(api, world);
    const auto retained = Create(api, world, root);
    std::vector<TyeEcsEntityV1> doomed;
    doomed.reserve(10000);
    for (uint32_t index = 0; index < 10000; ++index)
        doomed.push_back(Create(api, world, root));
    Check(domain.Commit(world.Instance) == TYE_ECS_OK_V1 &&
              api.Count(world.Instance) == doomed.size() + 3,
          "bulk delete fixture could not publish its tree");

    Check(api.QueueReparent(world.Instance, retained, survivor) == TYE_ECS_OK_V1 &&
              api.QueueDestroy(world.Instance, root) == TYE_ECS_OK_V1,
          "bulk delete fixture could not stage ordered tree changes");
    for (const auto entity : doomed)
        Check(api.QueueDestroy(world.Instance, entity) == TYE_ECS_OK_V1,
              "bulk delete fixture could not stage entity retirement");
    TyeEcsEntityV1 parent{};
    uint32_t children = 0;
    Check(domain.Commit(world.Instance) == TYE_ECS_OK_V1 &&
              api.Count(world.Instance) == 2 &&
              !api.Alive(world.Instance, root) &&
              !api.Alive(world.Instance, doomed.front()) &&
              !api.Alive(world.Instance, doomed.back()) &&
              api.Parent(world.Instance, retained, &parent) == TYE_ECS_OK_V1 &&
              parent.Slot == survivor.Slot &&
              api.Children(world.Instance, survivor, nullptr, 0, &children) ==
                  TYE_ECS_CAPACITY_V1 && children == 1,
          "batch deletion lost ordered reparent or retained descendants");
}

void TestPhysicalPage(DomainLibrary& domain, const Consumer& position) {
    World world(domain, 11, 1);
    std::vector<TyeEcsEntityV1> entities;
    entities.reserve(1031);
    for (uint32_t index = 0; index < 1031; ++index) {
        const auto entity = Create(domain.Api, world);
        entities.push_back(entity);
        const Position value{static_cast<int32_t>(index), 0};
        Check(domain.Write.QueueSetComponent(world.Instance, PositionType,
                                             entity, &value, sizeof(value)) ==
                  TYE_ECS_OK_V1,
              "physical page fixture could not stage component");
    }
    Check(domain.Commit(world.Instance) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(world.Instance, PositionType) ==
                  entities.size(),
          "physical page fixture could not publish components");
    VisitStats stats{.ExpectedEntities = entities.data(),
                     .ExpectedEntityCount = static_cast<uint32_t>(entities.size())};
    Check(domain.Read.VisitPage(world.Instance, PositionType, 1,
                                position.ReadPage, &stats) == TYE_ECS_OK_V1 &&
              stats.Rows == entities.size() && stats.Calls == 17 &&
              stats.Sum == 1030ll * 1031 / 2,
          "DSO page visitor lost values or public IDs across a physical page");
}

void Test(const char* domainPath, const char* positionPath,
          const char* velocityPath, const char* incompatiblePath) {
    DomainLibrary domain(domainPath);
    TestEntityEnumeration(domain);
    TestSnapshotEligibility(domain);
    TestFreeSlotReuse(domain);
    const auto& api = domain.Api;
    World one(domain, 7, 1);
    World two(domain, 8, 1);
    auto root = Create(api, one);
    auto child = Create(api, one, root);
    auto grandchild = Create(api, one, child);
    auto other = Create(api, two);
    Check(!api.Alive(one.Instance, root) && !api.Alive(two.Instance, other),
          "queued entities became visible before structural commit");
    Check(domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              domain.Commit(two.Instance) == TYE_ECS_OK_V1 &&
              api.Count(one.Instance) == 3 && api.Count(two.Instance) == 1,
          "multi-World structural commit failed");
    Check(!api.Alive(two.Instance, root) &&
              api.QueueReparent(one.Instance, child, other) == TYE_ECS_STALE_V1,
          "cross-World entity identity was accepted");
    TyeEcsEntityV1 parent{};
    Check(api.Parent(one.Instance, grandchild, &parent) == TYE_ECS_OK_V1 &&
              parent.Slot == child.Slot,
          "single entity tree lost its parent");
    uint32_t needed = 0;
    Check(api.Children(one.Instance, root, nullptr, 0, &needed) ==
              TYE_ECS_CAPACITY_V1 && needed == 1,
          "children capacity probe failed");
    TyeEcsEntityV1 onlyChild{};
    Check(api.Children(one.Instance, root, &onlyChild, 1, &needed) ==
              TYE_ECS_OK_V1 && onlyChild.Slot == child.Slot,
          "children query differs from tree");

    Check(api.QueueReparent(one.Instance, root, grandchild) == TYE_ECS_OK_V1 &&
              domain.Commit(one.Instance) == TYE_ECS_CYCLE_V1 &&
              api.Parent(one.Instance, grandchild, &parent) == TYE_ECS_OK_V1 &&
              parent.Slot == child.Slot,
          "cycle rejection changed the published tree");
    Check(api.QueueReparent(one.Instance, grandchild, root) == TYE_ECS_OK_V1 &&
              domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              api.Parent(one.Instance, grandchild, &parent) == TYE_ECS_OK_V1 &&
              parent.Slot == root.Slot,
          "valid reparent did not recover after rejected batch");

    uint32_t snapshotBytes = 0;
    Check(domain.Capture(one.Instance, nullptr, 0, &snapshotBytes) ==
              TYE_ECS_CAPACITY_V1 && snapshotBytes > 0,
          "ECS snapshot size probe failed");
    std::vector<uint8_t> snapshot(snapshotBytes);
    Check(domain.Capture(one.Instance, snapshot.data(), snapshotBytes,
                         &snapshotBytes) == TYE_ECS_OK_V1,
          "ECS tree capture failed");
    World restored(domain, 7, 1);
    Check(domain.Restore(restored.Instance, snapshot.data(), snapshotBytes) ==
              TYE_ECS_OK_V1 && api.Count(restored.Instance) == 3 &&
              api.Alive(restored.Instance, grandchild),
          "ECS tree restore did not preserve entity generation");
    Check(api.Children(restored.Instance, root, nullptr, 0, &needed) ==
              TYE_ECS_CAPACITY_V1 && needed == 2,
          "restored tree did not rebuild its child index");
    Check(domain.Restore(two.Instance, snapshot.data(), snapshotBytes) ==
              TYE_ECS_LAYOUT_V1,
          "snapshot crossed a World identity boundary");
    auto* wrongCatalog = domain.CreateEmpty(7, 1);
    Check(wrongCatalog != nullptr &&
              domain.Restore(wrongCatalog, snapshot.data(), snapshotBytes) ==
                  TYE_ECS_LAYOUT_V1,
          "snapshot crossed an incompatible compiled catalog");
    domain.Destroy(wrongCatalog);

    uint32_t registryProbe = 0;
    Check(domain.SeedRegistryProbe(one.Instance, &registryProbe) != 0 &&
              domain.RegistryProbeAlive(one.Instance, registryProbe) != 0,
          "registry probe could not be installed");
    const auto rejectedChild = Create(api, one, root);
    Check(api.QueueReparent(one.Instance, root, rejectedChild) == TYE_ECS_OK_V1 &&
              domain.Commit(one.Instance) == TYE_ECS_CYCLE_V1 &&
              !api.Alive(one.Instance, rejectedChild) &&
              api.Children(one.Instance, root, nullptr, 0, &needed) ==
                  TYE_ECS_CAPACITY_V1 && needed == 2 &&
              domain.RegistryProbeAlive(one.Instance, registryProbe) != 0,
          "rejected create/reparent batch changed the tree or registry");

    std::vector<TyeEcsEntityV1> entities;
    for (uint32_t index = 0; index < 200; ++index)
        entities.push_back(Create(api, one, root));
    Check(domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              api.Count(one.Instance) == 203 &&
              domain.RegistryProbeAlive(one.Instance, registryProbe) != 0,
          "bulk structural commit replaced the World registry");

    Consumer position(positionPath);
    Consumer velocity(velocityPath);
    Consumer incompatible(incompatiblePath);
    TestBulkDelete(domain);
    TestPhysicalPage(domain, position);
    TyeEcsComponentContractV1 compiled{};
    Check(domain.Read.ComponentContract(one.Instance, PositionType, &compiled) ==
              TYE_ECS_OK_V1 &&
              compiled.LayoutHash == position.Contract().LayoutHash &&
              compiled.ElementBytes == sizeof(Position) &&
              incompatible.Contract().LayoutHash != compiled.LayoutHash &&
              domain.Read.ComponentContract(one.Instance, VelocityType, &compiled) ==
                  TYE_ECS_OK_V1 &&
              compiled.LayoutHash == velocity.Contract().LayoutHash,
          "project-compiled catalog contract differs from DSO data declaration");
    const auto initial = Create(api, two);
    const Position initialValue{713, 29};
    Check(domain.Write.QueueSetComponent(two.Instance, PositionType, initial,
                                         &initialValue, sizeof(initialValue)) ==
              TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(two.Instance, PositionType) == 0 &&
              !api.Alive(two.Instance, initial) &&
              domain.Commit(two.Instance) == TYE_ECS_OK_V1 &&
              api.Alive(two.Instance, initial) &&
              domain.Read.ComponentCount(two.Instance, PositionType) == 1,
          "new entity and its initial component were published separately");
    uint32_t expectedCount = 0;
    int64_t expectedSum = 0;
    int64_t joinedVelocitySum = 0;
    for (uint32_t index = 0; index < entities.size(); ++index) {
        if (index % 2 == 0) {
            Position value{static_cast<int32_t>(index),
                           static_cast<int32_t>(index * 2)};
            Check(domain.Write.QueueSetComponent(one.Instance, PositionType,
                        entities[index], &value, sizeof(value)) == TYE_ECS_OK_V1,
                  "position queue set failed");
        }
        if (index % 3 != 0) {
            Velocity value{static_cast<int32_t>(index + 5)};
            Check(domain.Write.QueueSetComponent(one.Instance, VelocityType,
                        entities[index], &value, sizeof(value)) == TYE_ECS_OK_V1,
                  "velocity queue set failed");
        }
        if (index % 2 == 0 && index % 3 != 0) {
            ++expectedCount;
            expectedSum += index + index * 2 + index + 5;
            joinedVelocitySum += index + 5;
        }
    }
    Check(domain.Read.ComponentCount(one.Instance, PositionType) == 0 &&
              domain.Read.ComponentCount(one.Instance, VelocityType) == 0 &&
              domain.Write.QueueSetComponent(one.Instance, PositionType, other,
                                            &initialValue, sizeof(initialValue)) ==
                  TYE_ECS_STALE_V1 &&
              domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(one.Instance, PositionType) == 100 &&
              domain.Read.ComponentCount(one.Instance, VelocityType) == 133 &&
              domain.Read.ComponentCount(two.Instance, PositionType) == 1,
          "queued component publication or World isolation failed");
    VisitStats page{.World = one.Instance, .Write = &domain.Write,
                    .Commit = domain.Commit,
                    .Entity = entities[0]};
    Check(domain.Read.VisitPage(one.Instance, PositionType, 1,
                                position.ReadPage, &page) == TYE_ECS_OK_V1 &&
              page.Rows == 100 && page.Calls == 2 &&
              page.MutationStatus == TYE_ECS_INVALID_V1 &&
              page.SetStatus == TYE_ECS_INVALID_V1 &&
              page.RemoveStatus == TYE_ECS_INVALID_V1 &&
              page.CommitStatus == TYE_ECS_INVALID_V1 &&
              page.FirstAddress == domain.PositionAddress(one.Instance, 0),
          "DSO read page copied values or allowed mutation during visitor");
    VisitStats aborted{.StopAfterFirst = 1};
    Check(domain.Read.VisitPage(one.Instance, PositionType, 0,
                                position.ReadPage, &aborted) == TYE_ECS_ABORTED_V1 &&
              aborted.Calls == 1 && aborted.Rows == TYE_ECS_BATCH_LIMIT_V1,
          "callback stop did not end traversal at the batch boundary");
    VisitStats velocityPage{};
    Check(domain.Read.VisitPage(one.Instance, VelocityType, 0,
                                velocity.ReadPage, &velocityPage) == TYE_ECS_OK_V1 &&
              velocityPage.Rows == 133 && velocityPage.Calls == 3,
          "velocity DSO page batching differs from bounded storage pages");
    const std::array types{PositionType, VelocityType};
    VisitStats joined{};
    Check(domain.Read.VisitJoin(one.Instance, types.data(), types.size(),
                                position.ReadJoin, &joined) == TYE_ECS_OK_V1 &&
              joined.Rows == expectedCount && joined.Calls == 2 &&
              joined.Sum == expectedSum,
          "sparse DSO join did not preserve values or batch count");
    const std::array<std::uint8_t, 2> mixedAccess{
        TYE_ECS_ACCESS_WRITE_V1, TYE_ECS_ACCESS_READ_V1};
    VisitStats updated{};
    Check(domain.Write.VisitJoin(one.Instance, types.data(), mixedAccess.data(),
                                 types.size(), position.WriteJoin, &updated) ==
              TYE_ECS_OK_V1 && updated.Rows == expectedCount &&
              updated.Calls == 2 && updated.MixedAccessOk == 1 &&
              page.FirstAddress == domain.PositionAddress(one.Instance, 0),
          "mixed read/write DSO join lost pool address or exposed read-only column");
    VisitStats written{};
    Check(domain.Write.VisitPage(one.Instance, VelocityType, 0,
                                 velocity.WritePage, &written) == TYE_ECS_OK_V1 &&
              written.Rows == 133 && written.Calls == 3,
          "DSO page write did not visit all velocity values");
    VisitStats verified{};
    Check(domain.Read.VisitJoin(one.Instance, types.data(), types.size(),
                                position.ReadJoin, &verified) == TYE_ECS_OK_V1 &&
              verified.Rows == expectedCount &&
              verified.Sum == expectedSum + joinedVelocitySum + expectedCount,
          "borrowed DSO writes were not visible to a later read");
    VisitStats concurrentPosition{};
    VisitStats concurrentVelocity{};
    VisitBarrier barrier{};
    concurrentPosition.Barrier = &barrier;
    concurrentVelocity.Barrier = &barrier;
    std::uint32_t positionResult = TYE_ECS_INVALID_V1;
    std::uint32_t velocityResult = TYE_ECS_INVALID_V1;
    std::thread firstWriter([&] {
        positionResult = domain.Write.VisitPage(
            one.Instance, PositionType, 0, position.WritePage,
            &concurrentPosition);
    });
    std::thread secondWriter([&] {
        velocityResult = domain.Write.VisitPage(
            one.Instance, VelocityType, 0, velocity.WritePage,
            &concurrentVelocity);
    });
    firstWriter.join();
    secondWriter.join();
    Check(positionResult == TYE_ECS_OK_V1 && velocityResult == TYE_ECS_OK_V1 &&
              concurrentPosition.Rows == 100 && concurrentVelocity.Rows == 133 &&
              barrier.Arrived.load(std::memory_order_acquire) == 2,
          "independent component pools failed concurrent DSO writes");
    const std::array<std::uint8_t, 2> invalidAccess{
        TYE_ECS_ACCESS_WRITE_V1, 3};
    VisitStats invalidVisit{};
    Check(domain.Write.VisitJoin(one.Instance, types.data(), invalidAccess.data(),
                                 types.size(), position.WriteJoin,
                                 &invalidVisit) == TYE_ECS_INVALID_V1 &&
              invalidVisit.Calls == 0 &&
              domain.Read.VisitJoin(one.Instance, types.data(), 0,
                                    position.ReadJoin, &invalidVisit) ==
                  TYE_ECS_INVALID_V1,
          "invalid join declaration reached a DSO callback");
    VisitStats beforeRejected{};
    Check(domain.Read.VisitPage(one.Instance, PositionType, 0,
                                position.ReadPage, &beforeRejected) == TYE_ECS_OK_V1,
          "could not establish pre-rejection component state");
    const Position rejectedValue{999, 999};
    Check(domain.Write.QueueSetComponent(one.Instance, PositionType, entities[0],
                                         &rejectedValue, sizeof(rejectedValue)) ==
              TYE_ECS_OK_V1 &&
              api.QueueReparent(one.Instance, root, grandchild) == TYE_ECS_OK_V1 &&
              domain.Commit(one.Instance) == TYE_ECS_CYCLE_V1,
          "invalid structural batch with component update was accepted");
    VisitStats afterRejected{};
    Check(domain.Read.VisitPage(one.Instance, PositionType, 0,
                                position.ReadPage, &afterRejected) == TYE_ECS_OK_V1 &&
              afterRejected.Sum == beforeRejected.Sum,
          "rejected structural batch changed published component values");
    Check(domain.Write.QueueRemoveComponent(one.Instance, PositionType,
                                            entities[4]) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(one.Instance, PositionType) == 100 &&
              domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(one.Instance, PositionType) == 99,
          "queued component removal became visible before commit");
    const Position replacementValue{4, 8};
    Check(domain.Write.QueueSetComponent(one.Instance, PositionType, entities[4],
                                         &replacementValue, sizeof(replacementValue)) ==
              TYE_ECS_OK_V1 && domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(one.Instance, PositionType) == 100,
          "removed component could not be restored by structural queue");
    Check(domain.Capture(one.Instance, nullptr, 0, &snapshotBytes) ==
              TYE_ECS_INVALID_V1 &&
              domain.RegistryProbeAlive(one.Instance, registryProbe) != 0 &&
              domain.RetireRegistryProbe(one.Instance, registryProbe) != 0,
          "uncatalogued registry entity was silently captured");
    uint32_t mappedProbe = 0;
    Check(domain.SeedProbeOnPosition(one.Instance, &mappedProbe) != 0 &&
              domain.Capture(one.Instance, nullptr, 0, &snapshotBytes) ==
                  TYE_ECS_INVALID_V1 &&
              domain.RegistryProbeAlive(one.Instance, mappedProbe) != 0 &&
              domain.RemoveProbeComponent(one.Instance, mappedProbe) != 0,
          "uncatalogued component on an ECS entity was silently captured");
    TestComponentSnapshot(domain, one, root, child, grandchild);
    Check(domain.SeedRegistryProbe(one.Instance, &registryProbe) != 0 &&
              domain.RegistryProbeAlive(one.Instance, registryProbe) != 0,
          "registry probe could not be restored for structural checks");

    Check(api.QueueDestroy(one.Instance, root) == TYE_ECS_OK_V1 &&
              domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              api.Count(one.Instance) == 202 &&
              domain.Read.ComponentCount(one.Instance, PositionType) == 100 &&
              domain.Read.ComponentCount(one.Instance, VelocityType) == 133 &&
              api.Alive(one.Instance, child) && api.Alive(one.Instance, grandchild) &&
              domain.RegistryProbeAlive(one.Instance, registryProbe) != 0,
          "destroying a parent also retired its children, components, or registry");
    Check(api.Parent(one.Instance, child, &parent) == TYE_ECS_OK_V1 &&
              parent.Slot == 0 &&
              api.Parent(one.Instance, grandchild, &parent) == TYE_ECS_OK_V1 &&
              parent.Slot == 0 &&
              api.Parent(one.Instance, entities[0], &parent) == TYE_ECS_OK_V1 &&
              parent.Slot == 0,
          "children of a destroyed entity did not become roots");
    Check(api.QueueDestroy(one.Instance, entities[2]) == TYE_ECS_OK_V1 &&
              domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              domain.Read.ComponentCount(one.Instance, PositionType) == 99 &&
              domain.Read.ComponentCount(one.Instance, VelocityType) == 132 &&
              !api.Alive(one.Instance, entities[2]),
          "destroying one component-bearing entity removed unrelated components");
    Check(domain.Write.QueueRemoveComponent(one.Instance, PositionType,
                                             entities[2]) == TYE_ECS_STALE_V1,
          "stale entity was accepted for component removal");
    for (uint32_t index = 0; index < entities.size(); ++index) {
        if (index != 2)
            Check(api.QueueDestroy(one.Instance, entities[index]) == TYE_ECS_OK_V1,
                  "queue remaining entity destroy failed");
    }
    Check(domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              api.Count(one.Instance) == 2 &&
              domain.Read.ComponentCount(one.Instance, PositionType) == 0 &&
              domain.Read.ComponentCount(one.Instance, VelocityType) == 0 &&
              domain.RegistryProbeAlive(one.Instance, registryProbe) != 0,
          "retiring remaining entities left component state or replaced registry");
    Check(domain.RetireRegistryProbe(one.Instance, registryProbe) != 0,
          "registry probe cleanup failed before final capture");
    Check(domain.Capture(one.Instance, nullptr, 0, &snapshotBytes) ==
              TYE_ECS_CAPACITY_V1,
          "empty compiled pools still blocked tree capture");
    const auto replacement = Create(api, one);
    Check(replacement.Slot == root.Slot && replacement.Generation != root.Generation &&
              domain.Commit(one.Instance) == TYE_ECS_OK_V1 &&
              !api.Alive(one.Instance, root) && api.Alive(one.Instance, replacement),
          "retired entity generation was reused without invalidation");
    std::printf("stage2_ecs: worlds=2 tree=ok snapshot=ok free_slots=ok catalog=2 page_calls=%u join_calls=%u matches=%u sum=%lld cleanup=ok\n",
                page.Calls, joined.Calls, joined.Rows,
                static_cast<long long>(joined.Sum));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    try { Test(argv[1], argv[2], argv[3], argv[4]); return 0; }
    catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_ecs: %s\n", error.what());
        return 1;
    }
}
