#include "ParticlesWorld.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>

namespace tye::particles {
namespace {

std::atomic<std::uint64_t> NextInstance{1};

bool Valid(Vec3 value) noexcept {
    return std::isfinite(value.X) && std::isfinite(value.Y) &&
           std::isfinite(value.Z) &&
           std::abs(value.X) <= 1'000'000.f &&
           std::abs(value.Y) <= 1'000'000.f &&
           std::abs(value.Z) <= 1'000'000.f;
}

bool Valid(const EmitterDesc* desc) noexcept {
    return desc && desc->RatePerSecond > 0 &&
           desc->RatePerSecond <= 3600 && desc->LifetimeTicks > 0 &&
           desc->LifetimeTicks <= 3600 && Valid(desc->Position) &&
           Valid(desc->Velocity) && Valid(desc->VelocityJitter);
}

std::uint32_t Mix(std::uint32_t value) noexcept {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

float Jitter(std::uint32_t seed, std::uint64_t serial,
             std::uint64_t ordinal, std::uint32_t axis) noexcept {
    const auto hash = Mix(seed ^ Mix(static_cast<std::uint32_t>(serial)) ^
                          Mix(static_cast<std::uint32_t>(serial >> 32)) ^
                          Mix(static_cast<std::uint32_t>(ordinal)) ^
                          Mix(static_cast<std::uint32_t>(ordinal >> 32)) ^
                          Mix(axis));
    return static_cast<float>(hash >> 8) * (2.f / 16'777'215.f) - 1.f;
}

}  // namespace

World::World(WorldHandle world, ModuleGenerationOwner owner)
    : _world(world), _owner(owner) {
    if (!world.IsValid() || !owner.IsValid())
        throw std::invalid_argument("Particles requires a valid World and module generation");
    auto next = NextInstance.load(std::memory_order_relaxed);
    for (;;) {
        if (next == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("Particles instance identity exhausted");
        if (NextInstance.compare_exchange_weak(next, next + 1,
                                               std::memory_order_relaxed)) {
            _instance = next;
            break;
        }
    }
    _emitters.reserve(MaxEmitters);
    _live.reserve(MaxParticles);
    _published.reserve(MaxParticles);
}

bool World::Owns(EmitterHandle handle) const noexcept {
    return handle.World == _world && handle.Owner == _owner &&
           handle.Instance == _instance && handle.Serial != 0;
}

void World::EraseEmitter(std::size_t index) noexcept {
    const auto handle = _emitters[index].Handle;
    _emitters.erase(_emitters.begin() + static_cast<std::ptrdiff_t>(index));
    std::erase_if(_live, [handle](const Particle& particle) {
        return particle.Emitter == handle;
    });
}

void World::Publish() noexcept {
    _published.assign(_live.begin(), _live.end());
    _info.Count = static_cast<std::uint32_t>(_published.size());
}

std::uint32_t World::Create(const EmitterDesc* desc,
                            EmitterHandle* output) noexcept {
    if (!Valid(desc) || !output) return Invalid;
    std::lock_guard lock(_mutex);
    if (_emitters.size() == MaxEmitters) return Full;
    if (_nextSerial == std::numeric_limits<std::uint64_t>::max())
        return Exhausted;
    const EmitterHandle handle{_world, _owner, _instance, _nextSerial++};
    _emitters.push_back(Emitter{handle, *desc});
    *output = handle;
    return Ok;
}

std::uint32_t World::Update(EmitterHandle handle,
                            const EmitterDesc* desc) noexcept {
    if (!Owns(handle) || !Valid(desc)) return Invalid;
    std::lock_guard lock(_mutex);
    const auto found = std::find_if(_emitters.begin(), _emitters.end(),
                                    [handle](const Emitter& emitter) {
                                        return emitter.Handle == handle;
                                    });
    if (found == _emitters.end()) return Missing;
    *found = Emitter{handle, *desc};
    std::erase_if(_live, [handle](const Particle& particle) {
        return particle.Emitter == handle;
    });
    Publish();
    return Ok;
}

std::uint32_t World::DestroyEmitter(EmitterHandle handle) noexcept {
    if (!Owns(handle)) return Invalid;
    std::lock_guard lock(_mutex);
    for (std::size_t index = 0; index < _emitters.size(); ++index) {
        if (_emitters[index].Handle != handle) continue;
        EraseEmitter(index);
        Publish();
        return Ok;
    }
    return Missing;
}

std::uint32_t World::Advance(std::uint32_t fixedDeltaMicros,
                              std::uint32_t tickCount) noexcept {
    if (!fixedDeltaMicros || fixedDeltaMicros > MaxFixedDeltaMicros ||
        !tickCount || tickCount > MaxAdvanceBatch)
        return Invalid;
    std::lock_guard lock(_mutex);
    if (_info.Tick > std::numeric_limits<std::uint64_t>::max() - tickCount)
        return Exhausted;
    for (const auto& emitter : _emitters) {
        const auto spawns =
            (emitter.Remainder +
             static_cast<std::uint64_t>(emitter.Desc.RatePerSecond) *
                 fixedDeltaMicros * tickCount) / 1'000'000u;
        if (emitter.NextOrdinal >
            std::numeric_limits<std::uint64_t>::max() - spawns)
            return Exhausted;
    }
    const auto stepSeconds = static_cast<float>(fixedDeltaMicros) / 1'000'000.f;
    for (std::uint32_t tick = 0; tick < tickCount; ++tick) {
        std::erase_if(_live, [stepSeconds](Particle& particle) {
            ++particle.AgeTicks;
            if (particle.AgeTicks >= particle.LifetimeTicks) return true;
            particle.Position.X += particle.Velocity.X * stepSeconds;
            particle.Position.Y += particle.Velocity.Y * stepSeconds;
            particle.Position.Z += particle.Velocity.Z * stepSeconds;
            return false;
        });
        for (auto& emitter : _emitters) {
            const auto quota = emitter.Remainder +
                               static_cast<std::uint64_t>(emitter.Desc.RatePerSecond) *
                                   fixedDeltaMicros;
            const auto count = quota / 1'000'000u;
            emitter.Remainder = quota % 1'000'000u;
            for (std::uint64_t index = 0; index < count; ++index) {
                // Earlier emitter registrations and lower ordinals win when full.
                if (_live.size() == MaxParticles) {
                    const auto skipped = count - index;
                    emitter.NextOrdinal += skipped;
                    const auto room = std::numeric_limits<std::uint64_t>::max() -
                                      _info.Dropped;
                    _info.Dropped += std::min(room, skipped);
                    break;
                }
                const auto ordinal = emitter.NextOrdinal++;
                const auto& desc = emitter.Desc;
                _live.push_back(Particle{
                    emitter.Handle, ordinal, desc.Position,
                    {desc.Velocity.X + desc.VelocityJitter.X *
                         Jitter(desc.Seed, emitter.Handle.Serial, ordinal, 0),
                     desc.Velocity.Y + desc.VelocityJitter.Y *
                         Jitter(desc.Seed, emitter.Handle.Serial, ordinal, 1),
                     desc.Velocity.Z + desc.VelocityJitter.Z *
                         Jitter(desc.Seed, emitter.Handle.Serial, ordinal, 2)},
                    0, desc.LifetimeTicks});
            }
        }
        ++_info.Tick;
    }
    Publish();
    return Ok;
}

std::uint32_t World::Describe(SnapshotInfo* info) const noexcept {
    if (!info) return Invalid;
    std::lock_guard lock(_mutex);
    *info = _info;
    return Ok;
}

std::uint32_t World::Read(Particle* output, std::uint32_t capacity,
                          SnapshotInfo* info) const noexcept {
    if (!info || (capacity && !output)) return Invalid;
    std::lock_guard lock(_mutex);
    if (capacity < _info.Count) return Full;
    if (_info.Count) std::copy(_published.begin(), _published.end(), output);
    *info = _info;
    return Ok;
}

void World::Reset() noexcept {
    std::lock_guard lock(_mutex);
    _emitters.clear();
    _live.clear();
    _info = {};
    Publish();
}

}  // namespace tye::particles
