#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include "../../../modules/core/Ecs/control/EcsWorld.hpp"
#include "../../../modules/ordinary/Transform/base/TransformWorld.hpp"

#include <cmath>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void TestQuaternionWritebackIsStable() {
    tye::ecs::World ecs(7, 3);
    tye::transform::World transform(7, 3);
    TyeEcsEntityV1 entity{};
    Check(ecs.QueueCreate({}, &entity) == 0 && ecs.Commit() == 0, "Create normalization fixture");
    const auto& read = tye::ecs::ReadApi();
    TyeTransformTrsV3 value{{0,0,0},
        {std::bit_cast<float>(0xbf0b9f9fu),std::bit_cast<float>(0x3df5d65eu),
         std::bit_cast<float>(0xbf4e9fe8u),std::bit_cast<float>(0xbe441741u)}, {1,1,1}};
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&read,&ecs,entity,&value)==0, "Set normalized rotation");
    TyeTransformTrsV3 stored{};
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transform,&read,&ecs,entity,&stored)==0, "Read normalized rotation");
    for (unsigned i=0;i<100;++i) {
        Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&read,&ecs,entity,&stored)==0, "Replay normalized rotation");
        TyeTransformTrsV3 next{};
        Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transform,&read,&ecs,entity,&next)==0 &&
              std::memcmp(&next.Rotation,&stored.Rotation,sizeof(stored.Rotation))==0,
              "Rotation writeback drifted and would invalidate authoring history");
        stored=next;
    }
    std::mt19937 random(42);
    std::uniform_real_distribution<float> component(-1.f,1.f);
    for (unsigned i=0;i<4096;++i) {
        value.Rotation={component(random),component(random),component(random),component(random)};
        Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&read,&ecs,entity,&value)==0 &&
              tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transform,&read,&ecs,entity,&stored)==0,"Normalize arbitrary rotation");
        Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&read,&ecs,entity,&stored)==0,"Write normalized arbitrary rotation");
        TyeTransformTrsV3 next{};
        Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transform,&read,&ecs,entity,&next)==0 &&
              std::memcmp(&next.Rotation,&stored.Rotation,sizeof(stored.Rotation))==0,
              "Freshly normalized arbitrary rotation changed on writeback");
    }
}

bool Near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
}

TyeTransformTrsV3 Trs(float x = 0, float y = 0, float z = 0) {
    return {{x, y, z}, {0, 0, 0, 1}, {1, 1, 1}};
}

TyeEcsEntityV1 Create(tye::ecs::World& ecs, TyeEcsEntityV1 parent = {}) {
    TyeEcsEntityV1 entity{};
    Check(ecs.QueueCreate(parent, &entity) == TYE_ECS_OK_V1,
          "ECS create queue rejected");
    Check(ecs.Commit() == TYE_ECS_OK_V1, "ECS create commit rejected");
    return entity;
}

void TestPropagationAndKeepLocal() {
    tye::ecs::World ecs(7, 3);
    tye::transform::World transform(7, 3);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto first = Create(ecs);
    const auto second = Create(ecs);
    const auto child = Create(ecs, first);

    auto firstLocal = Trs(10);
    firstLocal.Scale.X = 2;
    auto secondLocal = Trs(20);
    const auto childLocal = Trs(1);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, first, &firstLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, second, &secondLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, child, &childLocal) ==
              TYE_TRANSFORM_OK_V3,
          "Transform Local assignment rejected");
    TyeTransformTrsV3 world{};
    Check(api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_MISSING_V3,
          "Unpropagated World was exposed as current");
    std::uint32_t changed = 0;
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 3,
          "Initial propagation failed");
    Check(api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 12),
          "Parent scale did not affect child World translation");

    Check(ecs.QueueReparent(child, second) == TYE_ECS_OK_V1 &&
              ecs.Commit() == TYE_ECS_OK_V1,
          "KeepLocal ECS reparent rejected");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1,
          "ECS topology change was not observed");
    TyeTransformTrsV3 local{};
    Check(api.GetLocal(&transform, &ecsApi, &ecs, child, &local) ==
              TYE_TRANSFORM_OK_V3 && Near(local.Position.X, 1) &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 21),
          "KeepLocal changed Local or failed to change World");

    secondLocal.Position.X = 30;
    Check(api.SetLocal(&transform, &ecsApi, &ecs, second, &secondLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 21),
          "A Local edit overwrote the previous World snapshot");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 31),
          "Dirty parent did not propagate to ECS child");

    auto invalid = secondLocal;
    invalid.Position.X = std::numeric_limits<float>::infinity();
    Check(api.SetLocal(&transform, &ecsApi, &ecs, second, &invalid) ==
              TYE_TRANSFORM_INVALID_V3,
          "Non-finite Local was accepted");
    auto foreignEntity = child;
    foreignEntity.WorldIndex = 8;
    Check(api.SetLocal(&transform, &ecsApi, &ecs, foreignEntity, &childLocal) ==
              TYE_TRANSFORM_STALE_V3,
          "Foreign World entity was accepted");
    auto overflowing = secondLocal;
    overflowing.Position.X = std::numeric_limits<float>::max();
    overflowing.Scale.X = std::numeric_limits<float>::max();
    Check(api.SetLocal(&transform, &ecsApi, &ecs, second, &overflowing) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_INVALID_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 31),
          "Failed propagation partially published World state");
    Check(api.SetLocal(&transform, &ecsApi, &ecs, second, &secondLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3,
          "Transform did not recover after rejected propagation");

    const auto bridge = Create(ecs, second);
    Check(ecs.QueueReparent(child, bridge) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 31),
          "An ECS ancestor without Transform did not inherit transparently");

    const auto captured = transform.Capture();
    tye::transform::World restored(7, 3);
    Check(restored.Restore(captured.data(), captured.size()) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&restored, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&restored, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 31),
          "Transform snapshot did not restore World state");
    tye::transform::World foreign(8, 3);
    Check(foreign.Restore(captured.data(), captured.size()) ==
              TYE_TRANSFORM_LAYOUT_V3,
          "Snapshot crossed World identity");

    Check(ecs.QueueDestroy(second) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 &&
          ecs.Count() == 3 && ecs.Alive(bridge) && ecs.Alive(child) &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1,
          "Destroying an ECS parent removed descendants or failed propagation");
    TyeEcsEntityV1 parent{};
    Check(ecs.Parent(bridge, &parent) == TYE_ECS_OK_V1 &&
          parent.Slot == 0 &&
          ecs.Parent(child, &parent) == TYE_ECS_OK_V1 &&
          parent.Slot == bridge.Slot &&
          api.GetLocal(&transform, &ecsApi, &ecs, second, &local) ==
              TYE_TRANSFORM_STALE_V3 &&
          api.GetLocal(&transform, &ecsApi, &ecs, child, &local) ==
              TYE_TRANSFORM_OK_V3 && Near(local.Position.X, 1) &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 1),
          "Detached ECS branch lost Local or retained its old World");
    const auto detachedBytes = transform.Capture().size();
    Check(detachedBytes < captured.size(),
          "Destroyed parent's Transform was not retired");

    Check(ecs.QueueDestroy(child) == TYE_ECS_OK_V1 &&
          ecs.QueueDestroy(bridge) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetLocal(&transform, &ecsApi, &ecs, child, &local) ==
              TYE_TRANSFORM_STALE_V3 &&
          ecs.Count() == 1 && transform.Capture().size() < detachedBytes,
          "Explicitly destroyed descendants retained live Transform access");
}

void TestKeepWorldPreflight() {
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    auto parent = Trs(10);
    parent.Scale = {2, 3, 4};
    parent.Rotation = {0, std::sqrt(0.5f), 0, std::sqrt(0.5f)};
    auto desired = Trs(10, 0, -2);
    desired.Rotation = parent.Rotation;
    desired.Scale = parent.Scale;
    TyeTransformTrsV3 local{};
    // Only quaternion composition needs float rounding tolerance; integer paths stay exact.
    constexpr double rotationTolerance = 8.0 * std::numeric_limits<float>::epsilon();
    Check(api.ComputeKeepWorldLocal(&desired, &parent, &local) ==
              TYE_TRANSFORM_OK_V3 &&
          Near(local.Position.X, 1, rotationTolerance) &&
          Near(local.Position.Y, 0, rotationTolerance) &&
          Near(local.Position.Z, 0, rotationTolerance) && Near(local.Scale.X, 1) &&
          Near(local.Rotation.X, 0, rotationTolerance) &&
          Near(local.Rotation.Y, 0, rotationTolerance) &&
          Near(local.Rotation.Z, 0, rotationTolerance) &&
          Near(local.Rotation.W, 1, rotationTolerance),
          "Rotated nonuniform parent inverse TRS failed");
    auto rootDesired = Trs(4, 5, 6);
    Check(api.ComputeKeepWorldLocal(&rootDesired, nullptr, &local) ==
              TYE_TRANSFORM_OK_V3 && Near(local.Position.X, 4),
          "Root KeepWorld identity inverse failed");
    auto singular = parent;
    singular.Scale.Y = 0;
    const auto unchanged = local;
    Check(api.ComputeKeepWorldLocal(&desired, &singular, &local) ==
              TYE_TRANSFORM_SINGULAR_V3 &&
          Near(local.Position.X, unchanged.Position.X),
          "Singular KeepWorld preflight modified its output");
    auto invalid = Trs();
    invalid.Rotation = {0, 0, 0, 0};
    Check(api.ComputeKeepWorldLocal(&invalid, &parent, &local) ==
              TYE_TRANSFORM_INVALID_V3,
          "Zero quaternion was accepted");
}

void TestRejectedReparentLeavesTransformUntouched() {
    tye::ecs::World ecs(9, 4);
    tye::transform::World transform(9, 4);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto first = Create(ecs);
    const auto second = Create(ecs);
    const auto child = Create(ecs, first);
    const auto firstLocal = Trs(5);
    const auto secondLocal = Trs(20);
    const auto childLocal = Trs(2);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, first, &firstLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, second, &secondLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, child, &childLocal) ==
              TYE_TRANSFORM_OK_V3,
          "Cycle fixture Transform assignment failed");
    std::uint32_t changed = 0;
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3,
          "Cycle fixture propagation failed");
    TyeTransformTrsV3 before{};
    TyeTransformTrsV3 newParentWorld{};
    Check(api.GetWorld(&transform, &ecsApi, &ecs, child, &before) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, second, &newParentWorld) ==
              TYE_TRANSFORM_OK_V3,
          "Cycle fixture World query failed");
    TyeTransformTrsV3 planned{};
    Check(api.ComputeKeepWorldLocal(&before, &newParentWorld, &planned) ==
              TYE_TRANSFORM_OK_V3 &&
          !Near(planned.Position.X, childLocal.Position.X),
          "KeepWorld candidate did not expose a changed Local");
    Check(ecs.QueueReparent(child, second) == TYE_ECS_OK_V1 &&
          ecs.QueueReparent(second, child) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_CYCLE_V1,
          "Queued cycle did not fail at structural commit");
    TyeEcsEntityV1 actualParent{};
    TyeTransformTrsV3 actualLocal{};
    TyeTransformTrsV3 actualWorld{};
    Check(ecs.Parent(child, &actualParent) == TYE_ECS_OK_V1 &&
          actualParent.Slot == first.Slot &&
          api.GetLocal(&transform, &ecsApi, &ecs, child, &actualLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &actualWorld) ==
              TYE_TRANSFORM_OK_V3 &&
          Near(actualLocal.Position.X, 2) &&
          Near(actualWorld.Position.X, before.Position.X),
          "Rejected reparent changed Transform despite pure preflight");
}

void TestReverseSlotDeepHierarchy() {
    tye::ecs::World ecs(10, 5);
    tye::transform::World transform(10, 5);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    constexpr std::uint32_t depth = 32768;
    std::vector<TyeEcsEntityV1> entities(depth);
    for (auto& entity : entities) {
        Check(ecs.QueueCreate({}, &entity) == TYE_ECS_OK_V1,
              "Deep hierarchy create queue rejected");
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1,
          "Deep hierarchy create commit rejected");

    // Assign while every entity is a root so fixture setup does not walk subtrees.
    const auto local = Trs(1);
    for (const auto entity : entities) {
        Check(api.SetLocal(&transform, &ecsApi, &ecs, entity, &local) ==
                  TYE_TRANSFORM_OK_V3,
              "Deep hierarchy Local assignment rejected");
    }
    for (std::uint32_t index = 0; index + 1 < depth; ++index) {
        Check(entities[index].Slot < entities[index + 1].Slot &&
              ecs.QueueReparent(entities[index], entities[index + 1]) ==
                  TYE_ECS_OK_V1,
              "Deep hierarchy did not put each parent after its child slot");
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1,
          "Deep hierarchy reparent commit rejected");

    std::uint32_t changed = 0;
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == depth,
          "Reverse-slot deep hierarchy propagation failed");
    TyeTransformTrsV3 world{};
    for (std::uint32_t index = 0; index < depth; ++index) {
        Check(api.GetWorld(&transform, &ecsApi, &ecs, entities[index], &world) ==
                  TYE_TRANSFORM_OK_V3 &&
              Near(world.Position.X, static_cast<double>(depth - index)),
              "Deep hierarchy used slot order instead of parent-before-child order");
    }
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Static deep hierarchy reported changed transforms");
    const auto rootLocal = Trs(2);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, entities.back(), &rootLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == depth &&
          api.GetWorld(&transform, &ecsApi, &ecs, entities.front(), &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, depth + 1.0),
          "Deep hierarchy root edit did not reach its last descendant");
}

void TestTransparentAncestorsAndDirtyCounts() {
    tye::ecs::World ecs(11, 6);
    tye::transform::World transform(11, 6);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto child = Create(ecs);
    const auto firstBridge = Create(ecs);
    const auto secondBridge = Create(ecs);
    const auto parent = Create(ecs);
    const auto transparentRoot = Create(ecs);
    const auto otherParent = Create(ecs);
    Check(ecs.QueueReparent(child, firstBridge) == TYE_ECS_OK_V1 &&
          ecs.QueueReparent(firstBridge, secondBridge) == TYE_ECS_OK_V1 &&
          ecs.QueueReparent(secondBridge, parent) == TYE_ECS_OK_V1 &&
          ecs.QueueReparent(parent, transparentRoot) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1,
          "Transparent ancestor fixture reparent rejected");
    const auto childLocal = Trs(1);
    auto parentLocal = Trs(10);
    parentLocal.Scale.X = 2;
    auto otherLocal = Trs(40);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, child, &childLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, parent, &parentLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, otherParent, &otherLocal) ==
              TYE_TRANSFORM_OK_V3,
          "Transparent ancestor fixture Local assignment rejected");
    std::uint32_t changed = 0;
    TyeTransformTrsV3 world{};
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 12),
          "Multiple transparent ancestors did not preserve inherited TRS");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Static transparent hierarchy reported changed transforms");
    Check(api.SetLocal(&transform, &ecsApi, &ecs, parent, &parentLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 12),
          "Same-value SetLocal lost dirty counts across transparent ancestors");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Successful propagation did not clear same-value dirty state");

    Check(ecs.QueueReparent(secondBridge, otherParent) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 41),
          "Reparenting a transparent bridge did not update its Transform descendant");
    otherLocal.Position.X = 50;
    Check(api.SetLocal(&transform, &ecsApi, &ecs, otherParent, &otherLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 51),
          "Reparented transparent branch retained its old parent's dependency");
    const TyeEcsEntityV1 transparent[]{firstBridge, secondBridge, transparentRoot};
    for (const auto entity : transparent) {
        Check(api.GetLocal(&transform, &ecsApi, &ecs, entity, &world) ==
                  TYE_TRANSFORM_MISSING_V3 &&
              api.GetWorld(&transform, &ecsApi, &ecs, entity, &world) ==
                  TYE_TRANSFORM_MISSING_V3,
              "Propagation materialized Transform entries for transparent ancestors");
    }
}

std::uint64_t ChildQueries=0;
std::uint32_t CountedChildren(const void* world,TyeEcsEntityV1 entity,TyeEcsEntityV1* output,
    std::uint32_t capacity,std::uint32_t* count) {
    ++ChildQueries;return tye::ecs::ReadApi().Children(world,entity,output,capacity,count);
}

void TestBatchedDirtyPropagation() {
    tye::ecs::World ecs(22,5);tye::transform::World transform(22,5);
    auto api=tye::ecs::ReadApi();api.Children=CountedChildren;
    std::vector<TyeEcsEntityV1> chain(128);
    for(std::size_t i=0;i<chain.size();++i)
        Check(ecs.QueueCreate(i?chain[i-1]:TyeEcsEntityV1{},&chain[i])==0,"queue batch hierarchy");
    Check(ecs.Commit()==0,"commit batch hierarchy");
    ChildQueries=0;auto local=Trs();
    for(auto entity:chain)Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,entity,&local)==0,"set batch Local");
    std::uint32_t changed=0;
    Check(ChildQueries==0 && tye::transform_ecs::WorldApi(tye::transform::Api()).Propagate(&transform,&api,&ecs,&changed)==0 && changed==chain.size(),
        "batch setters must defer inherited dirtiness to a single propagation");
    for(auto it=chain.rbegin();it!=chain.rend();++it)
        Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,*it,&local)==0,"set reversed batch Local");
    Check(ChildQueries==0 && tye::transform_ecs::WorldApi(tye::transform::Api()).Propagate(&transform,&api,&ecs,&changed)==0 && changed==chain.size() &&
        tye::transform_ecs::WorldApi(tye::transform::Api()).Propagate(&transform,&api,&ecs,&changed)==0 && changed==0,
        "same-value batch lost dirty counts or did repeated descendant queries");
    // Dirty ancestry follows the committed tree used by this propagation.
    const auto other=Create(ecs);
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,other,&local)==0 && tye::transform_ecs::WorldApi(tye::transform::Api()).Propagate(&transform,&api,&ecs,&changed)==0,"prepare another root");
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,other,&local)==0 && ecs.QueueReparent(chain[1],other)==0 && ecs.Commit()==0 &&
        tye::transform_ecs::WorldApi(tye::transform::Api()).Propagate(&transform,&api,&ecs,&changed)==0 && changed==chain.size(),
        "reparented branch did not inherit dirtiness on the current committed hierarchy");
    local.Position.X=std::numeric_limits<float>::max();
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,other,&local)==0,"prepare overflow retry");
    auto childLocal=Trs(std::numeric_limits<float>::max());
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,chain[1],&childLocal)==0,"prepare overflow child");
    changed=777;TyeTransformTrsV3 before{},after{};
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetWorld(&transform,&api,&ecs,chain.back(),&before)==0 &&
        tye::transform_ecs::WorldApi(tye::transform::Api()).Propagate(&transform,&api,&ecs,&changed)==TYE_TRANSFORM_INVALID_V3 && changed==777 &&
        tye::transform_ecs::WorldApi(tye::transform::Api()).GetWorld(&transform,&api,&ecs,chain.back(),&after)==0 &&
        std::memcmp(&before,&after,sizeof(before))==0,"failed batch propagation changed the accepted snapshot");
    local=Trs();
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,other,&local)==0 && tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transform,&api,&ecs,chain[1],&local)==0 &&
        tye::transform_ecs::WorldApi(tye::transform::Api()).Propagate(&transform,&api,&ecs,&changed)==0 && changed==chain.size(),"batch retry lost inherited dirty state");
}

void TestGenerationReuseDoesNotInheritTransform() {
    tye::ecs::World ecs(12, 7);
    tye::transform::World transform(12, 7);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto original = Create(ecs);
    const auto child = Create(ecs, original);
    const auto originalLocal = Trs(100);
    const auto childLocal = Trs(1);
    std::uint32_t changed = 0;
    TyeTransformTrsV3 value{};
    Check(api.SetLocal(&transform, &ecsApi, &ecs, original, &originalLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, child, &childLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 101),
          "Generation reuse fixture propagation failed");
    Check(ecs.QueueDestroy(original) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1,
          "Generation reuse fixture destroy rejected");
    const auto replacement = Create(ecs);
    Check(replacement.Slot == original.Slot &&
          replacement.Generation != original.Generation,
          "ECS did not reuse the fixture slot with a new generation");
    Check(api.GetLocal(&transform, &ecsApi, &ecs, replacement, &value) ==
              TYE_TRANSFORM_MISSING_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, replacement, &value) ==
              TYE_TRANSFORM_MISSING_V3 &&
          api.GetLocal(&transform, &ecsApi, &ecs, original, &value) ==
              TYE_TRANSFORM_STALE_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, original, &value) ==
              TYE_TRANSFORM_STALE_V3,
          "Reused slot exposed the old generation's Local or World");
    Check(ecs.QueueReparent(child, replacement) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 1) &&
          api.GetLocal(&transform, &ecsApi, &ecs, replacement, &value) ==
              TYE_TRANSFORM_MISSING_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, replacement, &value) ==
              TYE_TRANSFORM_MISSING_V3,
          "Transparent replacement inherited a retired generation's Transform");
    const auto replacementLocal = Trs(7);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, replacement, &replacementLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, replacement, &value) ==
              TYE_TRANSFORM_MISSING_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 8),
          "Replacement Transform did not start with an unpublished World");

    Check(ecs.QueueDestroy(replacement) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1,
          "Second generation reuse destroy rejected");
    const auto next = Create(ecs);
    Check(next.Slot == replacement.Slot && next.Generation != replacement.Generation,
          "Second generation reuse did not retain the same slot");
    const auto nextLocal = Trs(9);
    // Replace before Propagate has had a chance to retire the previous entry.
    Check(api.SetLocal(&transform, &ecsApi, &ecs, next, &nextLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetLocal(&transform, &ecsApi, &ecs, next, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 9) &&
          api.GetWorld(&transform, &ecsApi, &ecs, next, &value) ==
              TYE_TRANSFORM_MISSING_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, replacement, &value) ==
              TYE_TRANSFORM_STALE_V3,
          "SetLocal on a reused slot retained the previous generation's World");
    Check(ecs.QueueReparent(child, next) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 10),
          "Second generation replacement did not update its descendant");
}

void TestLatePropagationFailureIsAtomicAndRetryable() {
    tye::ecs::World ecs(13, 8);
    tye::transform::World transform(13, 8);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto first = Create(ecs);
    const auto firstChild = Create(ecs, first);
    const auto sameValue = Create(ecs);
    const auto last = Create(ecs);
    const auto lastChild = Create(ecs, last);
    const auto retired = Create(ecs);
    const TyeEcsEntityV1 entities[]{first, firstChild, sameValue, last, lastChild};
    const TyeTransformTrsV3 locals[]{Trs(10), Trs(1), Trs(7), Trs(30), Trs(2)};
    for (std::size_t index = 0; index < 5; ++index) {
        Check(api.SetLocal(&transform, &ecsApi, &ecs, entities[index], &locals[index]) ==
                  TYE_TRANSFORM_OK_V3,
              "Late failure fixture Local assignment rejected");
    }
    const auto liveOnlyBytes = transform.Capture().size();
    const auto retiredLocal = Trs(99);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, retired, &retiredLocal) ==
              TYE_TRANSFORM_OK_V3,
          "Late failure fixture retired Local assignment rejected");
    std::uint32_t changed = 0;
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 6,
          "Late failure fixture propagation failed");
    const auto beforeDestroy = transform.Capture();
    Check(ecs.QueueDestroy(retired) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 && !ecs.Alive(retired) &&
          ecs.Count() == 5 && transform.Capture() == beforeDestroy,
          "ECS destruction prematurely retired a Transform entry");
    const auto firstLocal = Trs(20);
    auto overflowing = locals[3];
    overflowing.Scale.X = std::numeric_limits<float>::max();
    Check(api.SetLocal(&transform, &ecsApi, &ecs, first, &firstLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, sameValue, &locals[2]) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, last, &overflowing) ==
              TYE_TRANSFORM_OK_V3,
          "Late failure fixture edits rejected finite Local values");
    const auto beforeFailure = transform.Capture();
    changed = 77;
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_INVALID_V3 && changed == 77 &&
          transform.Capture() == beforeFailure,
          "Late failure partially published World state or changed output");
    const double previousWorldX[]{10, 11, 7, 30, 32};
    TyeTransformTrsV3 world{};
    for (std::size_t index = 0; index < 5; ++index) {
        Check(api.GetWorld(&transform, &ecsApi, &ecs, entities[index], &world) ==
                  TYE_TRANSFORM_OK_V3 &&
              Near(world.Position.X, previousWorldX[index]),
              "Late failure exposed a partially updated World snapshot");
    }
    Check(api.SetLocal(&transform, &ecsApi, &ecs, last, &locals[3]) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 5 &&
          transform.Capture().size() == liveOnlyBytes &&
          transform.Capture().size() < beforeFailure.size(),
          "Retry lost earlier pending Local edits or same-value dirty state");
    const double nextWorldX[]{20, 21, 7, 30, 32};
    for (std::size_t index = 0; index < 5; ++index) {
        Check(api.GetWorld(&transform, &ecsApi, &ecs, entities[index], &world) ==
                  TYE_TRANSFORM_OK_V3 &&
              Near(world.Position.X, nextWorldX[index]),
              "Retry did not publish the complete recovered World snapshot");
    }
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Recovered hierarchy did not become clean after successful publication");
}

void TestReadTableCycleRejectionAndRetry() {
    tye::ecs::World ecs(14, 9);
    tye::transform::World transform(14, 9);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto unaffected = Create(ecs);
    const auto first = Create(ecs);
    const auto second = Create(ecs, first);
    const auto unaffectedLocal = Trs(3);
    const auto firstLocal = Trs(10);
    const auto secondLocal = Trs(1);
    std::uint32_t changed = 0;
    Check(api.SetLocal(&transform, &ecsApi, &ecs, unaffected, &unaffectedLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, first, &firstLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, second, &secondLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 3,
          "Read-table cycle fixture propagation failed");

    struct ParentFixture {
        const tye::ecs::World* Ecs;
        TyeEcsEntityV1 First;
        TyeEcsEntityV1 Second;
        bool InjectCycle;
    } fixture{&ecs, first, second, true};
    TyeEcsReadApiV1 read{};
    read.StructSize = sizeof(read);
    read.Version = ecsApi.Version;
    read.ContractHash = ecsApi.ContractHash;
    read.Alive = [](const void* context, TyeEcsEntityV1 entity) -> std::uint32_t {
        return static_cast<const ParentFixture*>(context)->Ecs->Alive(entity);
    };
    read.Parent = [](const void* context, TyeEcsEntityV1 entity,
                     TyeEcsEntityV1* out) -> std::uint32_t {
        const auto& state = *static_cast<const ParentFixture*>(context);
        const auto result = state.Ecs->Parent(entity, out);
        if (result == TYE_ECS_OK_V1 && state.InjectCycle) {
            if (entity.Slot == state.First.Slot) *out = state.Second;
            else if (entity.Slot == state.Second.Slot) *out = state.First;
        }
        return result;
    };
    read.Children = [](const void* context, TyeEcsEntityV1 entity,
                       TyeEcsEntityV1* out, std::uint32_t capacity,
                       std::uint32_t* count) -> std::uint32_t {
        return static_cast<const ParentFixture*>(context)->Ecs->Children(
            entity, out, capacity, count);
    };
    read.Count = [](const void* context) -> std::uint32_t {
        return static_cast<const ParentFixture*>(context)->Ecs->Count();
    };

    const auto editedLocal = Trs(4);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, unaffected, &editedLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, first, &firstLocal) ==
              TYE_TRANSFORM_OK_V3,
          "Read-table cycle fixture edits rejected");
    const auto beforeCycle = transform.Capture();
    changed = 91;
    Check(api.Propagate(&transform, &read, &fixture, &changed) ==
              TYE_TRANSFORM_INVALID_V3 && changed == 91 &&
          transform.Capture() == beforeCycle,
          "Read-table cycle was not rejected atomically");
    TyeTransformTrsV3 world{};
    TyeEcsEntityV1 parent{};
    Check(api.GetWorld(&transform, &ecsApi, &ecs, unaffected, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 3) &&
          api.GetWorld(&transform, &ecsApi, &ecs, second, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 11) &&
          ecs.Parent(first, &parent) == TYE_ECS_OK_V1 && parent.Slot == 0 &&
          ecs.Parent(second, &parent) == TYE_ECS_OK_V1 &&
          parent.Slot == first.Slot && parent.Generation == first.Generation,
          "Cycle injection changed committed Transform state or the real ECS tree");
    fixture.InjectCycle = false;
    Check(api.Propagate(&transform, &read, &fixture, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, unaffected, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 4) &&
          api.GetWorld(&transform, &ecsApi, &ecs, second, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 11),
          "Cycle rejection left visiting state or lost pending dirty transforms");
    Check(api.Propagate(&transform, &read, &fixture, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Cycle recovery retained transient solve state");
}

void TestSparseHighSlotsAndSolveIndexReuse() {
    tye::ecs::World ecs(15, 10);
    tye::transform::World transform(15, 10);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    constexpr std::uint32_t slotCount = 4096;
    std::vector<TyeEcsEntityV1> entities(slotCount);
    for (auto& entity : entities) {
        Check(ecs.QueueCreate({}, &entity) == TYE_ECS_OK_V1,
              "Sparse-slot fixture create queue rejected");
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1,
          "Sparse-slot fixture create commit rejected");
    for (std::uint32_t index = 1; index < slotCount - 3; ++index) {
        Check(ecs.QueueDestroy(entities[index]) == TYE_ECS_OK_V1,
              "Sparse-slot fixture destroy queue rejected");
    }
    const auto child = entities.front();
    const auto firstBridge = entities[slotCount - 3];
    const auto secondBridge = entities[slotCount - 2];
    const auto root = entities.back();
    Check(ecs.QueueReparent(child, firstBridge) == TYE_ECS_OK_V1 &&
          ecs.QueueReparent(firstBridge, secondBridge) == TYE_ECS_OK_V1 &&
          ecs.QueueReparent(secondBridge, root) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 && ecs.Count() == 4 &&
          firstBridge.Slot > ecs.Count() && root.Slot == slotCount,
          "Sparse-slot fixture did not retain high-slot ancestors");
    const auto childLocal = Trs(2);
    std::uint32_t changed = 0;
    TyeTransformTrsV3 world{};
    // Only the child is stored; resolving ancestors grows the packed solve nodes.
    Check(api.SetLocal(&transform, &ecsApi, &ecs, child, &childLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 2) &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &world) ==
              TYE_TRANSFORM_MISSING_V3,
          "Sparse high-slot transparent ancestors were indexed by live entity count");
    auto rootLocal = Trs(10);
    rootLocal.Scale.X = 3;
    Check(api.SetLocal(&transform, &ecsApi, &ecs, root, &rootLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 16),
          "Adding a high-slot Transform reused its old transparent solve node");
    Check(ecs.QueueDestroy(secondBridge) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 && ecs.Count() == 3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 2),
          "Removing a sparse transparent ancestor retained its old World dependency");
    const auto newParent = Create(ecs);
    Check(newParent.Slot < firstBridge.Slot && newParent.Slot != child.Slot &&
          ecs.Count() == 4,
          "Sparse-slot fixture did not allocate a low-slot replacement parent");
    const auto newParentLocal = Trs(7);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, newParent, &newParentLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          ecs.QueueReparent(firstBridge, newParent) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 9) &&
          api.GetWorld(&transform, &ecsApi, &ecs, newParent, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 7) &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 10),
          "Changed packed-node order reused a solve index belonging to another slot");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Sparse hierarchy did not settle after packed-node reordering");
}

void TestFloatAbiContract() {
    static_assert(sizeof(TyeTransformVec3V3) == 12 && alignof(TyeTransformVec3V3) == 4);
    static_assert(sizeof(TyeTransformQuatV3) == 16 && alignof(TyeTransformQuatV3) == 4);
    static_assert(sizeof(TyeTransformTrsV3) == 40 && alignof(TyeTransformTrsV3) == 4);
    static_assert(offsetof(TyeTransformTrsV3, Position) == 0);
    static_assert(offsetof(TyeTransformTrsV3, Rotation) == 12);
    static_assert(offsetof(TyeTransformTrsV3, Scale) == 28);
    static_assert(std::is_same_v<decltype(TyeTransformVec3V3::X), float>);
    static_assert(std::is_same_v<decltype(TyeTransformQuatV3::W), float>);
    static_assert(std::is_standard_layout_v<TyeTransformTrsV3>);
    static_assert(std::is_trivially_copyable_v<TyeTransformTrsV3>);
    static_assert(TYE_TRANSFORM_WORLD_API_VERSION_V4 == 4);
    static_assert(TYE_TRANSFORM_WORLD_API_HASH_V4 == UINT64_C(0x2fb94be3d9a12504));
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    Check(api.StructSize == sizeof(tye::transform_ecs::WorldApi) &&
          api.Version == TYE_TRANSFORM_WORLD_API_VERSION_V4 &&
          api.ContractHash == TYE_TRANSFORM_WORLD_API_HASH_V4 &&
          api.SetLocal && api.GetLocal && api.GetWorld && api.Propagate &&
          api.ComputeKeepWorldLocal,
          "Float Transform API did not publish its V3 layout contract");
}

void TestLegacyDoubleSnapshotsRejected() {
    struct LegacyVec3 { double X, Y, Z; };
    struct LegacyQuat { double X, Y, Z, W; };
    struct LegacyTrs {
        LegacyVec3 Position;
        LegacyQuat Rotation;
        LegacyVec3 Scale;
    };
    struct SnapshotHeader {
        std::uint64_t Magic;
        std::uint32_t WorldIndex;
        std::uint32_t WorldGeneration;
        std::uint32_t EntryCount;
        std::uint32_t Reserved;
    };
    struct LegacyEntry {
        TyeEcsEntityV1 Entity;
        LegacyTrs Local;
        LegacyTrs World;
        std::uint32_t HasWorld;
        std::uint32_t Reserved;
    };
    static_assert(sizeof(LegacyTrs) == 80 && sizeof(LegacyEntry) == 184);
    static_assert(sizeof(SnapshotHeader) == 24);
    constexpr std::uint64_t oldMagic = UINT64_C(0x5459455452533031);
    constexpr std::uint64_t newMagic = UINT64_C(0x5459455452533033);
    tye::ecs::World ecs(16, 11);
    tye::transform::World transform(16, 11);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto entity = Create(ecs);
    const auto local = Trs(4);
    std::uint32_t changed = 0;
    Check(api.SetLocal(&transform, &ecsApi, &ecs, entity, &local) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1,
          "Legacy snapshot rejection fixture propagation failed");
    const auto before = transform.Capture();
    SnapshotHeader currentHeader{};
    Check(before.size() >= sizeof(currentHeader),
          "Float snapshot omitted its header");
    std::memcpy(&currentHeader, before.data(), sizeof(currentHeader));
    Check(currentHeader.Magic == newMagic && currentHeader.EntryCount == 1 &&
          before.size() == sizeof(SnapshotHeader) + sizeof(TyeEcsEntityV1) +
                               2 * sizeof(TyeTransformTrsV3) +
                               2 * sizeof(std::uint32_t),
          "Float snapshot retained the old magic or double-sized payload");

    SnapshotHeader legacyHeader{oldMagic, 16, 11, 1, 0};
    const LegacyTrs legacyLocal{{123, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    const LegacyEntry legacyEntry{entity, legacyLocal, legacyLocal, 1, 0};
    std::vector<std::uint8_t> legacy(sizeof(legacyHeader) + sizeof(legacyEntry));
    std::memcpy(legacy.data(), &legacyHeader, sizeof(legacyHeader));
    std::memcpy(legacy.data() + sizeof(legacyHeader), &legacyEntry, sizeof(legacyEntry));
    Check(transform.Restore(legacy.data(), legacy.size()) ==
              TYE_TRANSFORM_LAYOUT_V3 && transform.Capture() == before,
          "Legacy double snapshot was accepted or changed the current state");
    const SnapshotHeader legacyEmpty{oldMagic, 16, 11, 0, 0};
    Check(transform.Restore(&legacyEmpty, sizeof(legacyEmpty)) ==
              TYE_TRANSFORM_LAYOUT_V3 && transform.Capture() == before,
          "Empty legacy snapshot bypassed the format boundary or cleared current state");
    legacyHeader.Magic = newMagic;
    std::memcpy(legacy.data(), &legacyHeader, sizeof(legacyHeader));
    Check(transform.Restore(legacy.data(), legacy.size()) ==
              TYE_TRANSFORM_LAYOUT_V3 && transform.Capture() == before,
          "Double snapshot payload was accepted with a forged float format marker");
    TyeTransformTrsV3 value{};
    Check(api.GetLocal(&transform, &ecsApi, &ecs, entity, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 4) &&
          api.GetWorld(&transform, &ecsApi, &ecs, entity, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 4) &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Rejected legacy snapshots changed Local, World or clean state");
}

void TestRestoreWithWarmScratchAndRetry() {
    tye::ecs::World ecs(17, 12);
    tye::transform::World transform(17, 12);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto child = Create(ecs);
    const auto bridge = Create(ecs);
    const auto root = Create(ecs);
    const auto spare = Create(ecs);
    Check(ecs.QueueReparent(child, bridge) == TYE_ECS_OK_V1 &&
          ecs.QueueReparent(bridge, root) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1,
          "Warm Restore fixture reparent rejected");
    const auto childLocal = Trs(2);
    auto rootLocal = Trs(10);
    rootLocal.Scale.X = 2;
    std::uint32_t changed = 0;
    Check(api.SetLocal(&transform, &ecsApi, &ecs, child, &childLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, root, &rootLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2,
          "Warm Restore fixture initial propagation failed");
    const auto first = transform.Capture();
    rootLocal.Position.X = 20;
    const auto spareLocal = Trs(7);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, root, &rootLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.SetLocal(&transform, &ecsApi, &ecs, spare, &spareLocal) ==
              TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 3,
          "Warm Restore fixture did not change its packed solve-node layout");
    const auto second = transform.Capture();
    TyeTransformTrsV3 world{};
    Check(transform.Restore(first.data(), first.size()) == TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 14) &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 10) &&
          api.GetLocal(&transform, &ecsApi, &ecs, spare, &world) ==
              TYE_TRANSFORM_MISSING_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, spare, &world) ==
              TYE_TRANSFORM_MISSING_V3,
          "Restore with warm scratch retained entries from the replaced snapshot");
    auto overflowing = Trs(10);
    overflowing.Scale.X = std::numeric_limits<float>::max();
    Check(api.SetLocal(&transform, &ecsApi, &ecs, root, &overflowing) ==
              TYE_TRANSFORM_OK_V3,
          "Warm Restore overflow fixture rejected finite float Local");
    const auto beforeFailure = transform.Capture();
    changed = 93;
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_INVALID_V3 && changed == 93 &&
          transform.Capture() == beforeFailure,
          "Propagation after warm Restore partially published its failed solve");
    Check(transform.Restore(first.data(), first.size()) == TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 2 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 14) &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 10),
          "Restore retry reused stale entry pointers or visiting solve nodes");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Successful Restore retry did not clear dirty state");
    Check(transform.Restore(second.data(), second.size()) == TYE_TRANSFORM_OK_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, child, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 24) &&
          api.GetWorld(&transform, &ecsApi, &ecs, spare, &world) ==
              TYE_TRANSFORM_OK_V3 && Near(world.Position.X, 7),
          "Restoring a larger snapshot reused the wrong packed solve index");
}

void TestRootWorldKeepsLastPublishedValue() {
    tye::ecs::World ecs(18, 13);
    tye::transform::World transform(18, 13);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto root = Create(ecs);
    const auto first = Trs(5);
    TyeEcsEntityV1 parent{};
    TyeTransformTrsV3 value{};
    std::uint32_t changed = 0;
    Check(ecs.Parent(root, &parent) == TYE_ECS_OK_V1 && parent.Slot == 0 &&
          api.SetLocal(&transform, &ecsApi, &ecs, root, &first) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &value) ==
              TYE_TRANSFORM_MISSING_V3 &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1 &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 5),
          "Root World was exposed before its first successful propagation");
    const auto edited = Trs(9);
    Check(api.SetLocal(&transform, &ecsApi, &ecs, root, &edited) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetLocal(&transform, &ecsApi, &ecs, root, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 9) &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 5),
          "Parentless entity's World aliased unpublished Local state");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1 &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &value) ==
              TYE_TRANSFORM_OK_V3 && Near(value.Position.X, 9) &&
          api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Root World did not publish and settle independently of Local edits");
}

void TestLargeFiniteQuaternionNormalizes() {
    tye::ecs::World ecs(19, 14);
    tye::transform::World transform(19, 14);
    const auto& ecsApi = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    const auto root = Create(ecs);
    auto local = Trs(4, -2, 1);
    const auto maximum = std::numeric_limits<float>::max();
    local.Rotation = {maximum, maximum, maximum, maximum};
    TyeTransformTrsV3 value{};
    Check(api.SetLocal(&transform, &ecsApi, &ecs, root, &local) ==
              TYE_TRANSFORM_OK_V3 &&
          api.GetLocal(&transform, &ecsApi, &ecs, root, &value) ==
              TYE_TRANSFORM_OK_V3 &&
          Near(value.Rotation.X, 0.5) && Near(value.Rotation.Y, 0.5) &&
          Near(value.Rotation.Z, 0.5) && Near(value.Rotation.W, 0.5),
          "Finite float-max quaternion overflowed during normalization");
    std::uint32_t changed = 0;
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1 &&
          api.GetWorld(&transform, &ecsApi, &ecs, root, &value) ==
              TYE_TRANSFORM_OK_V3 &&
          Near(value.Position.X, 4) && Near(value.Position.Y, -2) &&
          Near(value.Position.Z, 1) &&
          Near(value.Rotation.X, 0.5) && Near(value.Rotation.Y, 0.5) &&
          Near(value.Rotation.Z, 0.5) && Near(value.Rotation.W, 0.5),
          "Normalized float-max quaternion did not publish a finite World");
    Check(api.Propagate(&transform, &ecsApi, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 0,
          "Float-max quaternion did not settle after normalization");
}

void TestNeutralHierarchyWithoutEcs() {
    tye::transform::World transform(7,3);
    const TyeTransformHierarchyV1 hierarchy{sizeof(TyeTransformHierarchyV1),1,TYE_TRANSFORM_HIERARCHY_HASH_V1,
        [](const void*,TyeTransformNodeV4 n)->std::uint32_t{return n.WorldIndex==7 && n.WorldGeneration==3 && n.Generation==1 && n.Slot>=1 && n.Slot<=2;},
        [](const void*,TyeTransformNodeV4 n,TyeTransformNodeV4* out)->std::uint32_t{*out=n.Slot==2?TyeTransformNodeV4{7,3,1,1}:TyeTransformNodeV4{};return 0;},
        [](const void*)->std::uint32_t{return 2;}};
    const int context=0;const auto& api=tye::transform::Api();
    const auto root=Trs(10),child=Trs(2);TyeTransformTrsV3 result{};std::uint32_t changed=0;
    Check(api.SetLocal(&transform,&hierarchy,&context,{7,3,1,1},&root)==0 &&
        api.SetLocal(&transform,&hierarchy,&context,{7,3,2,1},&child)==0 &&
        api.Propagate(&transform,&hierarchy,&context,&changed)==0 && changed==2 &&
        api.GetWorld(&transform,&hierarchy,&context,{7,3,2,1},&result)==0 && result.Position.X==12,
        "Non-ECS hierarchy could not use Transform");
    auto invalid=hierarchy;invalid.ContractHash^=1;changed=99;
    Check(api.Propagate(&transform,&invalid,&context,&changed)==TYE_TRANSFORM_INVALID_V3 && changed==99,
        "Invalid neutral hierarchy contract changed the output");
}
}  // namespace

int main() {
    try {
        TestFloatAbiContract();
        TestNeutralHierarchyWithoutEcs();
        TestQuaternionWritebackIsStable();
        TestPropagationAndKeepLocal();
        TestKeepWorldPreflight();
        TestRejectedReparentLeavesTransformUntouched();
        TestReverseSlotDeepHierarchy();
        TestTransparentAncestorsAndDirtyCounts();
        TestBatchedDirtyPropagation();
        TestGenerationReuseDoesNotInheritTransform();
        TestLatePropagationFailureIsAtomicAndRetryable();
        TestReadTableCycleRejectionAndRetry();
        TestSparseHighSlotsAndSolveIndexReuse();
        TestLegacyDoubleSnapshotsRejected();
        TestRestoreWithWarmScratchAndRetry();
        TestRootWorldKeepsLastPublishedValue();
        TestLargeFiniteQuaternionNormalizes();
        std::puts("stage2_transform: propagation keep_local keep_world_preflight "
                  "deep_hierarchy generation_reuse atomic_retry cycle sparse_slots "
                  "float_abi legacy_snapshot_rejection warm_restore root_snapshot "
                  "large_quaternion passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_transform: %s\n", error.what());
        return 1;
    }
}
