#include "PhysicsWorld.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include "JoltBackend.hpp"

namespace tye::physics {
namespace {

constexpr float MaxCoordinate = 1'000'000.f;
constexpr float MaxSpeed = 100'000.f;
constexpr float MaxExtent = 100'000.f;
constexpr float MinExtent = .0001f;
std::atomic<std::uint64_t> NextInstance{1};

bool Valid(Vec3 value, float bound) noexcept {
    return std::isfinite(value.X) && std::isfinite(value.Y) &&
           std::isfinite(value.Z) && std::abs(value.X) <= bound &&
           std::abs(value.Y) <= bound && std::abs(value.Z) <= bound;
}

bool Valid(const Shape& shape) noexcept {
    if (shape.Kind == ShapeKind::Sphere)
        return std::isfinite(shape.Radius) && shape.Radius >= MinExtent &&
               shape.Radius <= MaxExtent;
    if (shape.Kind == ShapeKind::Box)
        return Valid(shape.HalfExtents, MaxExtent) &&
               shape.HalfExtents.X >= MinExtent && shape.HalfExtents.Y >= MinExtent &&
               shape.HalfExtents.Z >= MinExtent;
    if (shape.Kind == ShapeKind::Capsule)
        return std::isfinite(shape.Radius) && shape.Radius >= MinExtent && shape.Radius <= MaxExtent &&
               std::isfinite(shape.HalfHeight) && shape.HalfHeight >= MinExtent && shape.HalfHeight <= MaxExtent;
    return false;
}

bool Valid(const BodyDesc* desc) noexcept {
    return desc && Valid(desc->Geometry) &&
           (desc->Motion == MotionKind::Static ||
            desc->Motion == MotionKind::Dynamic || desc->Motion == MotionKind::Kinematic) &&
           Valid(desc->Position, MaxCoordinate) &&
           Valid(desc->Velocity, MaxSpeed) && Valid(desc->AngularVelocity, MaxSpeed) &&
           std::isfinite(desc->Rotation.X) && std::isfinite(desc->Rotation.Y) &&
           std::isfinite(desc->Rotation.Z) && std::isfinite(desc->Rotation.W) &&
           std::abs(desc->Rotation.X) <= 1 && std::abs(desc->Rotation.Y) <= 1 &&
           std::abs(desc->Rotation.Z) <= 1 && std::abs(desc->Rotation.W) <= 1 &&
           (desc->Rotation.X * desc->Rotation.X + desc->Rotation.Y * desc->Rotation.Y +
            desc->Rotation.Z * desc->Rotation.Z + desc->Rotation.W * desc->Rotation.W) > 1e-8f &&
           std::isfinite(desc->Mass) && desc->Mass >= 0.001f && desc->Mass <= 1e6f &&
           std::isfinite(desc->Friction) && desc->Friction >= 0 && desc->Friction <= 1 &&
           std::isfinite(desc->Restitution) && desc->Restitution >= 0 && desc->Restitution <= 1 &&
           std::isfinite(desc->GravityFactor) && std::abs(desc->GravityFactor) <= 10 &&
           desc->Sensor <= 1 && desc->Continuous <= 1;
}

double Component(Vec3 value, int axis) noexcept {
    return axis == 0 ? value.X : axis == 1 ? value.Y : value.Z;
}

bool Overlaps(const Shape& a, Vec3 aPosition,
              const Shape& b, Vec3 bPosition) noexcept {
    if (a.Kind == ShapeKind::Sphere && b.Kind == ShapeKind::Sphere) {
        double distanceSquared = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const auto delta = Component(aPosition, axis) -
                               Component(bPosition, axis);
            distanceSquared += delta * delta;
        }
        const auto radius = static_cast<double>(a.Radius) + b.Radius;
        return distanceSquared <= radius * radius;
    }
    if (a.Kind == ShapeKind::Box && b.Kind == ShapeKind::Box) {
        for (int axis = 0; axis < 3; ++axis) {
            if (std::abs(Component(aPosition, axis) -
                         Component(bPosition, axis)) >
                Component(a.HalfExtents, axis) +
                    Component(b.HalfExtents, axis))
                return false;
        }
        return true;
    }
    const auto& sphere = a.Kind == ShapeKind::Sphere ? a : b;
    const auto& box = a.Kind == ShapeKind::Box ? a : b;
    const auto spherePosition = a.Kind == ShapeKind::Sphere ? aPosition : bPosition;
    const auto boxPosition = a.Kind == ShapeKind::Box ? aPosition : bPosition;
    double distanceSquared = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const auto delta = std::abs(Component(spherePosition, axis) -
                                    Component(boxPosition, axis));
        const auto outside = std::max(0.0, delta -
                                           Component(box.HalfExtents, axis));
        distanceSquared += outside * outside;
    }
    return distanceSquared <= static_cast<double>(sphere.Radius) *
                                  sphere.Radius;
}

}  // namespace

World::World(WorldHandle world, ModuleGenerationOwner owner)
    : _world(world), _owner(owner) {
    if (!world.IsValid() || !owner.IsValid())
        throw std::invalid_argument("Physics requires a World and module generation");
    auto next = NextInstance.load(std::memory_order_relaxed);
    for (;;) {
        if (next == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("Physics instance identity exhausted");
        if (NextInstance.compare_exchange_weak(next, next + 1,
                                               std::memory_order_relaxed)) {
            _instance = next;
            break;
        }
    }
    _backend = std::make_unique<Backend>();
}

World::~World() { Reset(); }

bool World::Owns(BodyHandle handle) const noexcept {
    return handle.World == _world && handle.Owner == _owner &&
           handle.Instance == _instance && handle.Serial != 0;
}

void World::RefreshPairs() noexcept {
    struct Candidate { JPH::AABox Bounds; std::uint32_t Index; };
    std::array<Candidate, MaxBodies> candidates;
    for (std::uint32_t i = 0; i < _info.Count; ++i)
        candidates[i] = {_backend->Bounds(_bodies[i].BackendId), i};
    std::sort(candidates.begin(), candidates.begin() + _info.Count,
        [](const auto& a, const auto& b) {
            const auto x = a.Bounds.mMin.GetX(), y = b.Bounds.mMin.GetX();
            return x < y || (x == y && a.Index < b.Index);
        });
    std::uint32_t count = 0;
    for (std::uint32_t first = 0; first < _info.Count; ++first) {
        for (std::uint32_t second = first + 1; second < _info.Count; ++second) {
            if (candidates[second].Bounds.mMin.GetX() > candidates[first].Bounds.mMax.GetX()) break;
            if (!candidates[first].Bounds.Overlaps(candidates[second].Bounds)) continue;
            // Keep the original narrow-phase argument order and static/sensor
            // pairs: this is geometric overlap, not solver contact filtering.
            const auto i = std::min(candidates[first].Index, candidates[second].Index);
            const auto j = std::max(candidates[first].Index, candidates[second].Index);
            const auto& a = _bodies[i].Desc;
            const auto& b = _bodies[j].Desc;
            const bool axisAligned = a.Geometry.Kind != ShapeKind::Capsule && b.Geometry.Kind != ShapeKind::Capsule &&
                a.Rotation.X == 0 && a.Rotation.Y == 0 && a.Rotation.Z == 0 &&
                b.Rotation.X == 0 && b.Rotation.Y == 0 && b.Rotation.Z == 0;
            count += axisAligned ? Overlaps(a.Geometry, a.Position, b.Geometry, b.Position) :
                _backend->Overlap(_bodies[i].BackendId, _bodies[j].BackendId);
        }
    }
    _info.OverlapPairs = count;
}

std::uint32_t World::PairsWith(std::uint32_t index, const BodyDesc& desc) const noexcept {
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        if (i == index) continue;
        const auto& other = _bodies[i].Desc;
        // The candidate already occupies its spare Jolt slot during Update.
        const auto id = _bodies[index].BackendId;
        const bool axisAligned = desc.Geometry.Kind != ShapeKind::Capsule && other.Geometry.Kind != ShapeKind::Capsule &&
            desc.Rotation.X == 0 && desc.Rotation.Y == 0 && desc.Rotation.Z == 0 &&
            other.Rotation.X == 0 && other.Rotation.Y == 0 && other.Rotation.Z == 0;
        count += axisAligned ? Overlaps(desc.Geometry, desc.Position, other.Geometry, other.Position) :
            _backend->Overlap(id, _bodies[i].BackendId);
    }
    return count;
}

std::uint32_t World::Create(const BodyDesc* desc, BodyHandle* output,module::ClientRetirementToken* client) noexcept {
    if (!Valid(desc) || !output) return Invalid;
    std::lock_guard lock(_mutex);
    SweepClients();
    if(module::IsClientRetirementTokenRetired(client))return Invalid;
    if (_info.Count == MaxBodies) return Full;
    if (_nextSerial == std::numeric_limits<std::uint64_t>::max())
        return Exhausted;
    const BodyHandle handle{_world, _owner, _instance, _nextSerial++};
    std::uint32_t backendId;
    try { backendId = _backend->Create(*desc,handle.Serial); }
    catch (const std::bad_alloc&) { return Full; }
    if (backendId == JPH::BodyID::cInvalidBodyID) return Full;
    _bodies[_info.Count].BackendId = backendId;
    _info.OverlapPairs += PairsWith(_info.Count, *desc);
    module::RetainClientRetirementToken(client);
    _bodies[_info.Count++] = Body{handle, *desc, backendId,client};
    *output = handle;
    return Ok;
}

std::uint32_t World::Update(BodyHandle handle,
                            const BodyDesc* desc) noexcept {
    if (!Owns(handle) || !Valid(desc)) return Invalid;
    std::lock_guard lock(_mutex);
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        if (_bodies[i].Handle != handle) continue;
        std::uint32_t replacement;
        try { replacement = _backend->Create(*desc,handle.Serial); }
        catch (const std::bad_alloc&) { return Full; }
        if (replacement == JPH::BodyID::cInvalidBodyID) return Full;
        _info.OverlapPairs -= PairsWith(i, _bodies[i].Desc);
        _backend->Destroy(_bodies[i].BackendId);
        _bodies[i].BackendId = replacement;
        _info.OverlapPairs += PairsWith(i, *desc);
        _bodies[i].Desc = *desc;
        return Ok;
    }
    return Missing;
}

std::uint32_t World::Destroy(BodyHandle handle) noexcept {
    if (!Owns(handle)) return Invalid;
    std::lock_guard lock(_mutex);
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        if (_bodies[i].Handle != handle) continue;
        _info.OverlapPairs -= PairsWith(i, _bodies[i].Desc);
        _backend->Destroy(_bodies[i].BackendId);
        module::ReleaseClientRetirementToken(_bodies[i].Client);
        for (auto j = i + 1; j < _info.Count; ++j)
            _bodies[j - 1] = _bodies[j];
        _bodies[--_info.Count] = {};
        return Ok;
    }
    return Missing;
}

std::uint32_t World::Advance(std::uint32_t fixedDeltaMicros,
                              std::uint32_t tickCount) noexcept {
    if (!fixedDeltaMicros || fixedDeltaMicros > MaxFixedDeltaMicros ||
        !tickCount || tickCount > MaxStepBatch)
        return Invalid;
    std::lock_guard lock(_mutex);
    SweepClients();
    if (_info.Tick > std::numeric_limits<std::uint64_t>::max() - tickCount)
        return Exhausted;
    auto& saved = _backend->Saved;
    saved.Size = saved.Cursor = 0;
    saved.Failed = false;
    _backend->System.SaveState(saved);
    if (saved.IsFailed()) return Full;
    const auto seconds = static_cast<float>(fixedDeltaMicros) / 1'000'000.f;
    auto candidate = _bodies;
    std::uint32_t failure = Ok;
    for (std::uint32_t tick = 0; tick < tickCount; ++tick) {
        _backend->ContactCount=_backend->Dropped=0;
        if (_backend->System.Update(seconds, 1, &_backend->Temporary, &_backend->Jobs) != JPH::EPhysicsUpdateError::None) {
            failure = Full;
            break;
        }
        for (std::uint32_t i = 0; i < _info.Count; ++i) {
            _backend->Read(candidate[i].BackendId, candidate[i].Desc);
            if (!Valid(&candidate[i].Desc)) { failure = Exhausted; break; }
        }
        if (failure != Ok) break;
    }
    if (failure != Ok) {
        saved.Cursor = 0;
        if (!_backend->System.RestoreState(saved)) std::terminate();
        return failure;
    }
    _bodies = candidate;
    _info.Tick += tickCount;
    _contactInfo={_info.Tick,_backend->ContactCount,_backend->Dropped};
    for(unsigned i=0;i<_contactInfo.Count;++i){const auto& v=_backend->Observations[i];
        _contacts[i]={{_world,_owner,_instance,v.First},{_world,_owner,_instance,v.Second},v.Position,v.Normal,v.Speed,v.Added,v.Sensor};}
    std::sort(_contacts.begin(),_contacts.begin()+_contactInfo.Count,[](const auto& a,const auto& b){
        return a.First.Serial<b.First.Serial||(a.First.Serial==b.First.Serial&&a.Second.Serial<b.Second.Serial);});
    RefreshPairs();
    return Ok;
}

void World::SweepClients() noexcept {
    bool changed=false;
    for(std::uint32_t i=0;i<_info.Count;) {
        if(!module::IsClientRetirementTokenRetired(_bodies[i].Client)){++i;continue;}
        _backend->Destroy(_bodies[i].BackendId);
        module::ReleaseClientRetirementToken(_bodies[i].Client);
        for(auto j=i+1;j<_info.Count;++j)_bodies[j-1]=_bodies[j];
        _bodies[--_info.Count]={};changed=true;
    }
    if(changed)RefreshPairs();
}
std::uint32_t World::CollectRetiredClients() noexcept {std::lock_guard lock(_mutex);SweepClients();return Ok;}

std::uint32_t World::Describe(SnapshotInfo* info) const noexcept {
    if (!info) return Invalid;
    std::lock_guard lock(_mutex);
    *info = _info;
    return Ok;
}

std::uint32_t World::ReadContacts(Contact* output,std::uint32_t capacity,ContactInfo* info) const noexcept {
    if(!info||(capacity&&!output))return Invalid;
    std::lock_guard lock(_mutex);
    if(capacity<_contactInfo.Count)return Full;
    std::copy_n(_contacts.begin(),_contactInfo.Count,output);*info=_contactInfo;return Ok;
}
std::uint32_t World::SetContactReporting(std::uint32_t enabled) noexcept {
    if(enabled>1)return Invalid;std::lock_guard lock(_mutex);
    auto* listener=enabled?static_cast<JPH::ContactListener*>(_backend.get()):nullptr;
    if(_backend->System.GetContactListener()!=listener){_backend->System.SetContactListener(listener);_contactInfo={_info.Tick,0,0};}
    return Ok;
}

std::uint32_t World::Read(BodySnapshot* output, std::uint32_t capacity,
                          SnapshotInfo* info) const noexcept {
    if (!info || (capacity && !output)) return Invalid;
    std::lock_guard lock(_mutex);
    if (capacity < _info.Count) return Full;
    for (std::uint32_t i = 0; i < _info.Count; ++i)
        output[i] = BodySnapshot{_bodies[i].Handle, _bodies[i].Desc};
    *info = _info;
    return Ok;
}

std::uint32_t World::Query(const Shape* shape, Vec3 position,
                           BodyHandle* output, std::uint32_t capacity,
                           std::uint32_t* count) const noexcept {
    if (!shape || !Valid(*shape) || !Valid(position, MaxCoordinate) ||
        !count || (capacity && !output))
        return Invalid;
    std::lock_guard lock(_mutex);
    JPH::RefConst<JPH::Shape> query;
    try { query = MakeShape(*shape); }
    catch (const std::bad_alloc&) { return Full; }
    const auto transform = JPH::RMat44::sTranslation(ToJolt(position));
    std::array<bool, MaxBodies> matches{};
    std::uint32_t found = 0;
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        const auto& body = _bodies[i].Desc;
        const bool axisAligned = shape->Kind != ShapeKind::Capsule && body.Geometry.Kind != ShapeKind::Capsule &&
            body.Rotation.X == 0 && body.Rotation.Y == 0 && body.Rotation.Z == 0;
        matches[i] = axisAligned ? Overlaps(*shape, position, body.Geometry, body.Position) :
            _backend->Overlap(query, transform, _bodies[i].BackendId);
        found += matches[i];
    }
    if (found > capacity) return Full;
    std::uint32_t written = 0;
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        if (matches[i])
            output[written++] = _bodies[i].Handle;
    }
    *count = found;
    return Ok;
}

void World::Reset() noexcept {
    std::lock_guard lock(_mutex);
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        _backend->Destroy(_bodies[i].BackendId);
        module::ReleaseClientRetirementToken(_bodies[i].Client);
        _bodies[i] = {};
    }
    _info = {};
    _contactInfo={};
    _backend->System.SetGravity({0, -9.81f, 0});
}

std::uint32_t World::SetGravity(Vec3 gravity) noexcept {
    if (!Valid(gravity, 1000)) return Invalid;
    std::lock_guard lock(_mutex);
    _backend->System.SetGravity(ToJolt(gravity));
    for (std::uint32_t i = 0; i < _info.Count; ++i)
        if (_bodies[i].Desc.Motion == MotionKind::Dynamic)
            _backend->System.GetBodyInterface().ActivateBody(JPH::BodyID(_bodies[i].BackendId));
    return Ok;
}

std::uint32_t World::ApplyImpulse(BodyHandle handle, Vec3 impulse) noexcept {
    if (!Owns(handle) || !Valid(impulse, MaxSpeed)) return Invalid;
    std::lock_guard lock(_mutex);
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        auto& body = _bodies[i];
        if (body.Handle != handle) continue;
        if (body.Desc.Motion != MotionKind::Dynamic) return Invalid;
        const auto delta = 1.f / body.Desc.Mass;
        if (!Valid({body.Desc.Velocity.X + impulse.X * delta,
                    body.Desc.Velocity.Y + impulse.Y * delta,
                    body.Desc.Velocity.Z + impulse.Z * delta}, MaxSpeed)) return Exhausted;
        _backend->System.GetBodyInterface().AddImpulse(JPH::BodyID(body.BackendId), ToJolt(impulse));
        _backend->Read(body.BackendId, body.Desc);
        return Ok;
    }
    return Missing;
}

std::uint32_t World::Raycast(Vec3 origin, Vec3 direction, float distance, RayHit* output) const noexcept {
    if (!output || !Valid(origin, MaxCoordinate) || !Valid(direction, MaxCoordinate) ||
        !std::isfinite(distance) || distance <= 0 || distance > MaxCoordinate) return Invalid;
    const auto length = ToJolt(direction).Length();
    if (length < 1e-8f) return Invalid;
    const auto travel = ToJolt(direction) * (distance / length);
    std::lock_guard lock(_mutex);
    JPH::RRayCast ray(ToJolt(origin), travel);
    JPH::RayCastResult hit;
    if (!_backend->System.GetNarrowPhaseQuery().CastRay(ray, hit)) return Missing;
    for (std::uint32_t i = 0; i < _info.Count; ++i) {
        if (_bodies[i].BackendId != hit.mBodyID.GetIndexAndSequenceNumber()) continue;
        const auto point = ray.GetPointOnRay(hit.mFraction);
        JPH::BodyLockRead body(_backend->System.GetBodyLockInterface(), hit.mBodyID);
        if (!body.Succeeded()) return Missing;
        const auto normal = hit.mFraction == 0 ? -ToJolt(direction) / length :
            body.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point);
        *output = {_bodies[i].Handle, FromJolt(point), FromJolt(normal), distance * hit.mFraction};
        return Ok;
    }
    return Missing;
}

}  // namespace tye::physics
