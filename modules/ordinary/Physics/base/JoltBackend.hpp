#pragma once

// Private Jolt implementation. No Jolt type crosses the module interface.
#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorder.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/TransformedShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>

#include <cstring>
#include <cstdio>
#include <cmath>
#include <limits>

namespace tye::physics {
namespace {
JPH::Vec3 ToJolt(Vec3 v) { return {v.X, v.Y, v.Z}; }
Vec3 FromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
JPH::Quat ToJolt(Quaternion q) {
    return JPH::Quat(q.X, q.Y, q.Z, q.W).Normalized();
}
JPH::RefConst<JPH::Shape> MakeShape(const Shape& shape) {
    if (shape.Kind == ShapeKind::Sphere) return new JPH::SphereShape(shape.Radius);
    if (shape.Kind == ShapeKind::Capsule)
        return new JPH::CapsuleShape(shape.HalfHeight, shape.Radius);
    return new JPH::BoxShape(ToJolt(shape.HalfExtents), 0.f);
}

// One registry per hidden, statically linked module image. Its lifetime covers
// every World in that generation, and it is released on physical DSO unload.
struct JoltRuntime final {
    JoltRuntime() {
        JPH::RegisterDefaultAllocator();
#if defined(JPH_ENABLE_ASSERTS)
        JPH::AssertFailed = [](const char* expression, const char* message, const char* file, JPH::uint line) {
            std::fprintf(stderr, "Jolt assertion: %s (%s), %s:%u\n", expression,
                message ? message : "", file, line);
            // Jolt's Debug build also asserts on its documented Update error
            // return. Capacity is a recoverable TYE result: let Update return
            // its error bits so Advance restores the saved state. Keep all
            // other vendor assertions active; never infer the result from text.
            if (std::strcmp(expression, "errors == EPhysicsUpdateError::None") == 0) return false;
            return true;
        };
#endif
        JPH::Factory::sInstance = new JPH::Factory;
        JPH::RegisterTypes();
    }
    ~JoltRuntime() {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
};
JoltRuntime& Runtime() { static JoltRuntime runtime; return runtime; }

struct Layers final : JPH::BroadPhaseLayerInterface,
                      JPH::ObjectVsBroadPhaseLayerFilter,
                      JPH::ObjectLayerPairFilter {
    JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return JPH::BroadPhaseLayer(static_cast<JPH::uint8>(layer));
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return layer.GetValue() == 0 ? "static" : "moving";
    }
#endif
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a != 0 || b != 0;
    }
    bool ShouldCollide(JPH::ObjectLayer a, JPH::BroadPhaseLayer b) const override {
        return a != 0 || b.GetValue() != 0;
    }
};

// A fixed checkpoint preserves bodies, sleeping/contact caches and the solver
// clock if any tick in a requested batch fails. No per-step snapshot allocation.
class Checkpoint final : public JPH::StateRecorder {
public:
    std::array<std::byte, 4 * 1024 * 1024> Bytes{};
    std::size_t Size = 0, Cursor = 0;
    bool Failed = false;
    void WriteBytes(const void* data, std::size_t size) override {
        if (size > Bytes.size() - Size) { Failed = true; return; }
        std::memcpy(Bytes.data() + Size, data, size);
        Size += size;
    }
    void ReadBytes(void* data, std::size_t size) override {
        if (size > Size - Cursor) { Failed = true; return; }
        std::memcpy(data, Bytes.data() + Cursor, size);
        Cursor += size;
    }
    bool IsFailed() const override { return Failed; }
    bool IsEOF() const override { return Failed; }
};
} // namespace

struct World::Backend final : JPH::ContactListener {
    struct Observation {std::uint64_t First=0,Second=0;Vec3 Position{},Normal{};float Speed=0;std::uint32_t Added=0,Sensor=0;};
    std::array<Observation,MaxContactRecords> Observations{};
    std::uint32_t ContactCount=0,Dropped=0;
    void Observe(const JPH::Body& a,const JPH::Body& b,const JPH::ContactManifold& m,bool added) noexcept {
        if(m.mRelativeContactPointsOn1.empty())return;
        const auto point=m.GetWorldSpaceContactPointOn1(0);
        auto normal=m.mWorldSpaceNormal;
        auto first=a.GetUserData(),second=b.GetUserData();
        const float speed=std::max(0.f,(a.GetPointVelocity(point)-b.GetPointVelocity(point)).Dot(normal));
        if(first>second){std::swap(first,second);normal=-normal;}
        Observation value{first,second,FromJolt(point),FromJolt(normal),speed,std::uint32_t(added),std::uint32_t(a.IsSensor()||b.IsSensor())};
        for(unsigned i=0;i<ContactCount;++i)if(Observations[i].First==first&&Observations[i].Second==second){
            const auto wasAdded=Observations[i].Added|value.Added;
            if(value.Speed>Observations[i].Speed)Observations[i]=value;
            Observations[i].Added=wasAdded;return;
        }
        if(ContactCount==Observations.size()){++Dropped;return;}
        Observations[ContactCount++]=value;
    }
    void OnContactAdded(const JPH::Body& a,const JPH::Body& b,const JPH::ContactManifold& m,JPH::ContactSettings&) override {Observe(a,b,m,true);}
    void OnContactPersisted(const JPH::Body& a,const JPH::Body& b,const JPH::ContactManifold& m,JPH::ContactSettings&) override {Observe(a,b,m,false);}
    JoltRuntime& Registry = Runtime();
    Layers Filters;
    JPH::PhysicsSystem System;
    JPH::TempAllocatorImpl Temporary{8 * 1024 * 1024};
    JPH::JobSystemSingleThreaded Jobs{JPH::cMaxPhysicsJobs};
    Checkpoint Saved;

    Backend() {
        // One spare body permits preparing Update before retiring its old body.
        System.Init(MaxBodies + 1, 0, MaxBodyPairs, MaxContactConstraints, Filters, Filters, Filters);
        System.SetGravity({0, -9.81f, 0});
    }
    std::uint32_t Create(const BodyDesc& desc,std::uint64_t serial) {
        const auto shape = MakeShape(desc.Geometry);
        const auto motion = desc.Motion == MotionKind::Static ? JPH::EMotionType::Static :
            desc.Motion == MotionKind::Dynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Kinematic;
        JPH::BodyCreationSettings settings(shape, ToJolt(desc.Position), ToJolt(desc.Rotation),
            motion, motion == JPH::EMotionType::Static ? 0 : 1);
        settings.mLinearVelocity = ToJolt(desc.Velocity);
        settings.mUserData = serial;
        settings.mAngularVelocity = ToJolt(desc.AngularVelocity);
        settings.mLinearDamping = 0;
        settings.mAngularDamping = 0;
        settings.mMaxLinearVelocity = 173206.f;
        settings.mMaxAngularVelocity = 173206.f;
        settings.mFriction = desc.Friction;
        settings.mRestitution = desc.Restitution;
        settings.mGravityFactor = desc.GravityFactor;
        settings.mIsSensor = desc.Sensor != 0;
        settings.mMotionQuality = desc.Continuous ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = desc.Mass;
        auto& bodies = System.GetBodyInterface();
        auto* body = bodies.CreateBody(settings);
        if (!body) return JPH::BodyID::cInvalidBodyID;
        const auto id = body->GetID();
        bodies.AddBody(id, motion == JPH::EMotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
        return id.GetIndexAndSequenceNumber();
    }
    void Destroy(std::uint32_t id) noexcept {
        auto& bodies = System.GetBodyInterface();
        bodies.RemoveBody(JPH::BodyID(id));
        bodies.DestroyBody(JPH::BodyID(id));
    }
    bool Overlap(const JPH::Shape* shape, JPH::RMat44Arg transform, std::uint32_t id) const noexcept {
        const auto& bodies = System.GetBodyInterface();
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collector;
        JPH::CollideShapeSettings settings;
        settings.mMaxSeparationDistance = 0;
        JPH::CollisionDispatch::sCollideShapeVsShape(shape, bodies.GetShape(JPH::BodyID(id)),
            JPH::Vec3::sReplicate(1), JPH::Vec3::sReplicate(1), transform,
            bodies.GetCenterOfMassTransform(JPH::BodyID(id)), {}, {}, settings, collector);
        return collector.HadHit();
    }
    bool Overlap(std::uint32_t a, std::uint32_t b) const noexcept {
        const auto& bodies = System.GetBodyInterface();
        return Overlap(bodies.GetShape(JPH::BodyID(a)),
            bodies.GetCenterOfMassTransform(JPH::BodyID(a)), b);
    }
    JPH::AABox Bounds(std::uint32_t id) const noexcept {
        auto bounds = System.GetBodyInterface().GetTransformedShape(JPH::BodyID(id)).GetWorldSpaceBounds();
        // Only reject definitely separated pairs. Expand outwards by an ULP
        // so exact touches survive floating point rounding of rotated bounds.
        const auto infinity = std::numeric_limits<float>::infinity();
        bounds.mMin = JPH::Vec3(std::nextafter(bounds.mMin.GetX(), -infinity),
            std::nextafter(bounds.mMin.GetY(), -infinity), std::nextafter(bounds.mMin.GetZ(), -infinity));
        bounds.mMax = JPH::Vec3(std::nextafter(bounds.mMax.GetX(), infinity),
            std::nextafter(bounds.mMax.GetY(), infinity), std::nextafter(bounds.mMax.GetZ(), infinity));
        return bounds;
    }
    void Read(std::uint32_t id, BodyDesc& desc) const noexcept {
        const auto& bodies = System.GetBodyInterface();
        const auto position = bodies.GetPosition(JPH::BodyID(id));
        desc.Position = FromJolt(position);
        desc.Velocity = FromJolt(bodies.GetLinearVelocity(JPH::BodyID(id)));
        desc.AngularVelocity = FromJolt(bodies.GetAngularVelocity(JPH::BodyID(id)));
        const auto rotation = bodies.GetRotation(JPH::BodyID(id));
        desc.Rotation = {rotation.GetX(), rotation.GetY(), rotation.GetZ(), rotation.GetW()};
    }
};
} // namespace tye::physics
