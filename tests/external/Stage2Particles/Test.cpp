#include <Particles/base/ParticlesWorld.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {

using namespace tye::particles;

constexpr tye::WorldHandle WorldId{7, 3};
constexpr tye::ModuleGenerationOwner ModuleId{{5, 2}, 11};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

EmitterDesc Emitter() {
    EmitterDesc result{};
    result.Seed = 72;
    result.RatePerSecond = 50;
    result.LifetimeTicks = 50;
    result.Position = {1, 2, 3};
    result.Velocity = {2, 0, 0};
    result.VelocityJitter = {1, 2, 3};
    return result;
}

std::vector<Particle> Read(World& world, SnapshotInfo& info) {
    Check(world.Describe(&info) == Ok, "snapshot description failed");
    std::vector<Particle> output(info.Count);
    Check(world.Read(output.data(), static_cast<std::uint32_t>(output.size()),
                     &info) == Ok,
          "snapshot copy failed");
    return output;
}

bool SameMotion(const Particle& a, const Particle& b) {
    return a.Emitter.Serial == b.Emitter.Serial &&
           a.SpawnOrdinal == b.SpawnOrdinal &&
           a.Position.X == b.Position.X && a.Position.Y == b.Position.Y &&
           a.Position.Z == b.Position.Z && a.Velocity.X == b.Velocity.X &&
           a.Velocity.Y == b.Velocity.Y && a.Velocity.Z == b.Velocity.Z &&
           a.AgeTicks == b.AgeTicks && a.LifetimeTicks == b.LifetimeTicks;
}

void TestDeterministicFixedStepAndSnapshot() {
    World batched(WorldId, ModuleId);
    World individual(WorldId, ModuleId);
    const auto desc = Emitter();
    EmitterHandle first{};
    EmitterHandle second{};
    Check(batched.Create(&desc, &first) == Ok &&
          individual.Create(&desc, &second) == Ok && first != second &&
          first.Serial == second.Serial,
          "module-assigned handles were not instance-scoped");
    Check(batched.Advance(20'000, 20) == Ok, "batch advance failed");
    for (int tick = 0; tick < 20; ++tick)
        Check(individual.Advance(20'000, 1) == Ok,
              "individual advance failed");
    SnapshotInfo batchedInfo{};
    SnapshotInfo individualInfo{};
    auto a = Read(batched, batchedInfo);
    auto b = Read(individual, individualInfo);
    Check(a.size() == 20 && b.size() == a.size() &&
          batchedInfo.Tick == 20 && individualInfo.Tick == 20 &&
          batchedInfo.Dropped == individualInfo.Dropped,
          "fixed-step spawn count or tick mismatch");
    for (std::size_t index = 0; index < a.size(); ++index)
        Check(SameMotion(a[index], b[index]),
              "same seed and inputs changed particle output");
    Check(a.front().AgeTicks == 19 &&
          std::abs(a.front().Position.X - 1.76f) < 0.4f,
          "particle motion did not use caller-provided duration");
    Check(a.back().AgeTicks == 0 && a.back().Position.X == 1,
          "new particles must appear at their initial position");

    SnapshotInfo unchanged{101, 102, 103};
    Particle sentinel{};
    sentinel.SpawnOrdinal = 999;
    Check(batched.Read(&sentinel, 1, &unchanged) == Full &&
          unchanged.Tick == 101 && unchanged.Dropped == 102 &&
          unchanged.Count == 103 && sentinel.SpawnOrdinal == 999,
          "short snapshot read changed caller output");
    Check(batched.Read(nullptr, 20, &unchanged) == Invalid &&
          unchanged.Tick == 101,
          "invalid snapshot read changed caller output");
    Check(batched.Advance(0, 1) == Invalid &&
          batched.Advance(MaxFixedDeltaMicros + 1, 1) == Invalid &&
          batched.Advance(20'000, MaxAdvanceBatch + 1) == Invalid,
          "unbounded or invalid advance accepted");
    SnapshotInfo after{};
    Check(batched.Describe(&after) == Ok && after.Tick == 20,
          "rejected advance modified the frame");
}

void TestScopedHandles() {
    World world(WorldId, ModuleId);
    World otherInstance(WorldId, ModuleId);
    World otherWorld({8, 3}, ModuleId);
    World nextWorldGeneration({7, 4}, ModuleId);
    World nextModuleGeneration(WorldId, {{5, 2}, 12});
    const auto desc = Emitter();
    EmitterHandle handle{};
    Check(world.Create(&desc, &handle) == Ok,
          "scoped emitter fixture failed");
    Check(otherInstance.Update(handle, &desc) == Invalid &&
          otherWorld.DestroyEmitter(handle) == Invalid &&
          nextWorldGeneration.Update(handle, &desc) == Invalid &&
          nextModuleGeneration.DestroyEmitter(handle) == Invalid &&
          world.Update({}, &desc) == Invalid,
          "foreign, stale or invalid handle was accepted");
    auto forged = handle;
    ++forged.Serial;
    Check(world.Update(forged, &desc) == Missing &&
          world.DestroyEmitter(forged) == Missing,
          "unknown scoped handle was accepted");
    SnapshotInfo info{};
    Check(Read(world, info).empty() && info.Tick == 0,
          "rejected handle changed World state");
    Check(world.Advance(20'000, 2) == Ok &&
          Read(world, info).size() == 2,
          "rejected handle damaged a live emitter");
    auto updated = desc;
    updated.Position.X = 10;
    Check(world.Update(handle, &updated) == Ok &&
          Read(world, info).empty() &&
          world.Advance(20'000, 1) == Ok &&
          Read(world, info).front().Position.X == 10,
          "update did not replace descriptor and clear old particles");
    Check(world.DestroyEmitter(handle) == Ok &&
          Read(world, info).empty() &&
          world.DestroyEmitter(handle) == Missing,
          "destroy did not clear the emitter and particles");
    world.Reset();
    EmitterHandle newHandle{};
    Check(world.Create(&desc, &newHandle) == Ok &&
          newHandle.Serial > handle.Serial &&
          world.Update(handle, &desc) == Missing,
          "quiesce reset reused a stale handle");
}

void TestAdmissionAndDeterministicDrop() {
    World first(WorldId, ModuleId);
    World replay(WorldId, ModuleId);
    auto desc = Emitter();
    desc.RatePerSecond = 3600;
    desc.LifetimeTicks = 100;
    for (auto* world : {&first, &replay}) {
        EmitterHandle a{};
        EmitterHandle b{};
        Check(world->Create(&desc, &a) == Ok &&
              world->Create(&desc, &b) == Ok &&
              world->Advance(100'000, 6) == Ok,
              "capacity fixture failed");
    }
    SnapshotInfo firstInfo{};
    SnapshotInfo replayInfo{};
    const auto a = Read(first, firstInfo);
    const auto b = Read(replay, replayInfo);
    Check(a.size() == MaxParticles && firstInfo.Dropped == 224 &&
          firstInfo.Tick == 6 && replayInfo.Dropped == firstInfo.Dropped,
          "particle cap or drop accounting failed");
    Check(std::count_if(a.begin(), a.end(), [](const Particle& particle) {
              return particle.Emitter.Serial == 1;
          }) == 2160,
          "registration-order admission policy changed");
    for (std::size_t index = 0; index < a.size(); ++index)
        Check(SameMotion(a[index], b[index]),
              "same capacity pressure changed deterministic output");

    first.Reset();
    EmitterHandle handle{};
    for (std::uint32_t index = 0; index < MaxEmitters; ++index)
        Check(first.Create(&desc, &handle) == Ok,
              "emitter cap under-admitted");
    const auto unchanged = handle;
    Check(first.Create(&desc, &handle) == Full && handle == unchanged,
          "emitter cap over-admitted or changed failed output");
}

void TestBulkDropsAndFailureBoundary() {
    World world(WorldId, ModuleId);
    auto desc = Emitter();
    desc.RatePerSecond = 3600;
    desc.LifetimeTicks = 1000;
    EmitterHandle handle{};
    Check(world.Create(&desc, &handle) == Ok &&
          world.Advance(100'000, MaxAdvanceBatch) == Ok,
          "large full-pool batch failed");
    SnapshotInfo beforeInfo{};
    const auto before = Read(world, beforeInfo);
    Check(beforeInfo.Tick == MaxAdvanceBatch &&
          beforeInfo.Count == MaxParticles &&
          beforeInfo.Dropped == 216'000 - MaxParticles &&
          before.front().SpawnOrdinal == 0 &&
          before.back().SpawnOrdinal == MaxParticles - 1,
          "bulk drop count or admission boundary changed");

    Check(world.Advance(100'000, MaxAdvanceBatch + 1) == Invalid &&
          world.Advance(MaxFixedDeltaMicros + 1, 1) == Invalid &&
          world.Update({}, &desc) == Invalid,
          "invalid operation was admitted after a large batch");
    SnapshotInfo afterInfo{};
    const auto after = Read(world, afterInfo);
    Check(afterInfo.Tick == beforeInfo.Tick &&
          afterInfo.Dropped == beforeInfo.Dropped &&
          afterInfo.Count == beforeInfo.Count &&
          after.size() == before.size(),
          "rejected operation changed snapshot metadata");
    for (std::size_t index = 0; index < before.size(); ++index)
        Check(SameMotion(before[index], after[index]),
              "rejected operation changed snapshot particles");

    World reopening(WorldId, ModuleId);
    desc.LifetimeTicks = 20;
    Check(reopening.Create(&desc, &handle) == Ok &&
          reopening.Advance(100'000, 21) == Ok,
          "reopening capacity fixture failed");
    SnapshotInfo reopenedInfo{};
    const auto reopened = Read(reopening, reopenedInfo);
    Check(reopenedInfo.Count == MaxParticles &&
          reopenedInfo.Dropped == 3104 &&
          std::any_of(reopened.begin(), reopened.end(),
                      [](const Particle& particle) {
                          return particle.SpawnOrdinal == 7200 &&
                                 particle.AgeTicks == 0;
                      }),
          "bulk-dropped ordinals were reused after capacity reopened");
}

void TestValidationAndLifetime() {
    World world(WorldId, ModuleId);
    auto desc = Emitter();
    EmitterHandle handle{};
    desc.Position.X = std::numeric_limits<float>::infinity();
    Check(world.Create(&desc, &handle) == Invalid && handle.Serial == 0,
          "non-finite emitter value accepted");
    desc = Emitter();
    desc.LifetimeTicks = 1;
    Check(world.Create(&desc, &handle) == Ok &&
          world.Advance(20'000, 1) == Ok,
          "lifetime fixture failed");
    SnapshotInfo info{};
    const auto before = Read(world, info);
    Check(before.size() == 1 && before.front().SpawnOrdinal == 0 &&
          world.Advance(20'000, 1) == Ok,
          "first lifetime tick failed");
    const auto after = Read(world, info);
    Check(after.size() == 1 && after.front().SpawnOrdinal == 1 &&
          after.front().AgeTicks == 0,
          "expired particle was not retired before the next spawn");
}

}  // namespace

int main() {
    TestDeterministicFixedStepAndSnapshot();
    TestScopedHandles();
    TestAdmissionAndDeterministicDrop();
    TestBulkDropsAndFailureBoundary();
    TestValidationAndLifetime();
}
