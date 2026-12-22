#include <Physics/base/PhysicsWorld.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <atomic>
#include <thread>

namespace {

using namespace tye::physics;

constexpr tye::WorldHandle WorldId{7, 3};
constexpr tye::ModuleGenerationOwner ModuleId{{5, 2}, 11};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

BodyDesc Sphere(float x, MotionKind motion = MotionKind::Static) {
    BodyDesc desc{};
    desc.Geometry.Kind = ShapeKind::Sphere;
    desc.Geometry.Radius = 1;
    desc.Motion = motion;
    desc.Position.X = x;
    return desc;
}

BodyDesc Box(float x) {
    BodyDesc desc{};
    desc.Geometry.Kind = ShapeKind::Box;
    desc.Geometry.HalfExtents = {1, 1, 1};
    desc.Position.X = x;
    return desc;
}

void TestFixedStepAndGeometry() {
    World batch(WorldId, ModuleId);
    World singles(WorldId, ModuleId);
    auto moving = Sphere(0, MotionKind::Dynamic);
    // This fixture tests overlap-only integration; solver response is exercised
    // separately by the falling/stacking and CCD scenarios below.
    moving.Sensor = 1;
    moving.GravityFactor = 0;
    moving.Velocity.X = 10;
    auto wall = Box(3);
    BodyHandle batchHandle{};
    BodyHandle singleHandle{};
    BodyHandle wallHandle{};
    Check(batch.Create(&moving, &batchHandle) == Ok &&
          singles.Create(&moving, &singleHandle) == Ok &&
          batch.Create(&wall, &wallHandle) == Ok,
          "fixed-step fixture failed");
    Check(batchHandle != singleHandle &&
          batchHandle.Serial == singleHandle.Serial,
          "body identity was not scoped to the control instance");
    Check(batch.Advance(100'000, 1) == Ok &&
          singles.Advance(100'000, 1) == Ok,
          "fixed step failed");
    SnapshotInfo info{};
    BodySnapshot snapshots[2]{};
    Check(batch.Read(snapshots, 2, &info) == Ok &&
          info.Tick == 1 && info.Count == 2 &&
          info.OverlapPairs == 1 && snapshots[0].Description.Position.X == 1,
          "sphere-box touch was not reported after fixed-step integration");

    auto target = Sphere(2).Geometry;
    BodyHandle hits[2]{};
    std::uint32_t count = 0;
    Check(batch.Query(&target, {2, 0, 0}, hits, 2, &count) == Ok &&
          count == 2 && hits[0] == batchHandle && hits[1] == wallHandle,
          "sphere-box query or deterministic insertion order failed");
    auto boxTarget = Box(2).Geometry;
    Check(batch.Query(&boxTarget, {2, 0, 0}, hits, 2, &count) == Ok &&
          count == 2,
          "box-sphere and box-box query failed");
    Check(batch.Advance(100'000, 9) == Ok,
          "batched fixed-step advance failed");
    for (int i = 0; i < 9; ++i)
        Check(singles.Advance(100'000, 1) == Ok,
              "individual fixed-step advance failed");
    BodySnapshot single{};
    SnapshotInfo singleInfo{};
    Check(batch.Read(snapshots, 2, &info) == Ok &&
          singles.Read(&single, 1, &singleInfo) == Ok &&
          snapshots[0].Description.Position.X ==
              single.Description.Position.X &&
          info.Tick == singleInfo.Tick && info.Tick == 10 &&
          std::abs(snapshots[0].Description.Position.X - 10.f) < 0.001f,
          "batched and individual steps diverged");
}

void TestFailureHasNoStateAndNoOutput() {
    World world(WorldId, ModuleId);
    auto desc = Sphere(0);
    BodyHandle handle{};
    Check(world.Create(&desc, &handle) == Ok,
          "failure fixture failed");
    BodySnapshot sentinel{};
    sentinel.Handle.Serial = 12345;
    SnapshotInfo info{99, 77, 55};
    Check(world.Read(&sentinel, 0, &info) == Full &&
          sentinel.Handle.Serial == 12345 && info.Tick == 99 &&
          info.Count == 77 && info.OverlapPairs == 55,
          "short snapshot modified caller output");
    auto target = Sphere(0).Geometry;
    BodyHandle output{};
    output.Serial = 555;
    std::uint32_t count = 777;
    Check(world.Query(&target, {}, &output, 0, &count) == Full &&
          output.Serial == 555 && count == 777,
          "short query modified caller output");
    Check(world.Query(nullptr, {}, &output, 1, &count) == Invalid &&
          output.Serial == 555 && count == 777,
          "invalid query modified caller output");
    auto invalid = desc;
    invalid.Geometry.Radius = std::numeric_limits<float>::infinity();
    Check(world.Update(handle, &invalid) == Invalid &&
          world.Advance(0, 1) == Invalid &&
          world.Advance(100'001, 1) == Invalid &&
          world.Advance(1, MaxStepBatch + 1) == Invalid,
          "invalid shape or step was accepted");
    invalid = desc; invalid.Geometry.Radius = 1e-12f;
    Check(world.Update(handle, &invalid) == Invalid, "numerically degenerate shape reached Jolt");
    invalid = desc; invalid.Rotation = {0, 0, 0, 0};
    Check(world.Update(handle, &invalid) == Invalid, "degenerate rotation reached Jolt");
    invalid = desc; invalid.Mass = 0;
    Check(world.Update(handle, &invalid) == Invalid, "zero body mass reached Jolt");
    Check(world.Describe(&info) == Ok && info.Tick == 0 &&
          info.Count == 1 && info.OverlapPairs == 0,
          "rejected operation changed World state");

    invalid = Sphere(999'999, MotionKind::Dynamic);
    invalid.Velocity.X = 100'000;
    Check(world.Update(handle, &invalid) == Ok &&
          world.Advance(100'000, 1) == Exhausted &&
          world.Read(&sentinel, 1, &info) == Ok &&
          sentinel.Description.Position.X == 999'999 && info.Tick == 0,
          "coordinate exhaustion partially advanced the World");
}

void TestIdentityCapacityAndRetirement() {
    World world(WorldId, ModuleId);
    World otherInstance(WorldId, ModuleId);
    World otherWorld({8, 3}, ModuleId);
    World otherModule(WorldId, {{5, 2}, 12});
    auto desc = Sphere(0);
    BodyHandle handle{};
    Check(world.Create(&desc, &handle) == Ok,
          "identity fixture failed");
    Check(otherInstance.Update(handle, &desc) == Invalid &&
          otherWorld.Destroy(handle) == Invalid &&
          otherModule.Update(handle, &desc) == Invalid,
          "foreign World or generation accepted a body handle");
    auto forged = handle;
    ++forged.Serial;
    Check(world.Update(forged, &desc) == Missing &&
          world.Destroy(forged) == Missing,
          "unknown handle was accepted");
    for (std::uint32_t i = 1; i < MaxBodies; ++i) {
        desc.Position.X = 1000.f + static_cast<float>(i) * 3.f;
        Check(world.Create(&desc, &handle) == Ok,
              "body admission underfilled the pool");
    }
    const auto unchanged = handle;
    Check(world.Create(&desc, &handle) == Full && handle == unchanged,
          "full pool admitted a body or changed failed output");
    SnapshotInfo info{};
    Check(world.Describe(&info) == Ok && info.Count == MaxBodies,
          "full pool changed snapshot size");
    world.Reset();
    Check(world.Describe(&info) == Ok && info.Count == 0 && info.Tick == 0 &&
          info.OverlapPairs == 0 &&
          world.Update(unchanged, &desc) == Missing,
          "quiesce reset kept bodies or accepted stale handle");
    BodyHandle fresh{};
    Check(world.Create(&desc, &fresh) == Ok &&
          fresh.Serial > unchanged.Serial,
          "quiesce reset reused a retired serial");
}

void TestIncrementalPairCounts() {
    World world(WorldId,ModuleId);
    BodyHandle handles[64]{};
    const auto verify=[&] {
        BodySnapshot bodies[MaxBodies]{};SnapshotInfo info{};
        Check(world.Read(bodies,MaxBodies,&info)==Ok,"Read pair-count fixture");
        std::uint32_t total=0;
        for(unsigned i=0;i<info.Count;++i) {
            BodyHandle hits[MaxBodies]{};std::uint32_t count=0;
            const auto& body=bodies[i].Description;
            Check(world.Query(&body.Geometry,body.Position,hits,MaxBodies,&count)==Ok && count>0,"Query pair-count fixture");
            total+=count-1; // Query includes the body itself.
        }
        Check(total==2*info.OverlapPairs,"Incremental pair count disagrees with independent overlap queries");
    };
    for(unsigned i=0;i<64;++i) {
        auto body=i%2?Sphere(float(i%11)):Box(float(i%7));
        Check(world.Create(&body,&handles[i])==Ok,"Create pair-count fixture");verify();
    }
    for(unsigned i=0;i<64;i+=3) {
        auto body=Sphere(float(i));body.Geometry.Radius=3;
        Check(world.Update(handles[i],&body)==Ok,"Update pair-count fixture");verify();
    }
    for(unsigned i=0;i<64;i+=2) {
        Check(world.Destroy(handles[i])==Ok,"Destroy pair-count fixture");verify();
    }
}

}  // namespace

namespace {
void TestRigidBodiesQueriesAndMaterials() {
    World world(WorldId, ModuleId);
    auto ground = Box(0);
    ground.Geometry.HalfExtents = {20, .5f, 20};
    ground.Position = {0, -.5f, 0};
    ground.Friction = 1;
    BodyHandle floor{}, box{}, capsule{};
    Check(world.Create(&ground, &floor) == Ok, "ground creation failed");
    auto falling = Box(0);
    falling.Geometry.HalfExtents = {.5f, .5f, .5f};
    falling.Position.Y = 3;
    falling.Motion = MotionKind::Dynamic;
    falling.Mass = 2;
    falling.Friction = 1;
    Check(world.Create(&falling, &box) == Ok && world.Advance(10'000, 400) == Ok,
          "falling box step failed");
    BodySnapshot state[3]{};
    SnapshotInfo info{};
    Check(world.Read(state, 3, &info) == Ok &&
          std::abs(state[1].Description.Position.Y - .5f) < .04f &&
          std::abs(state[1].Description.Velocity.Y) < .05f,
          "box did not land and settle on ground");
    RayHit hit{};
    Check(world.Raycast({0, 5, 0}, {0, -7, 0}, 10, &hit) == Ok &&
          hit.Body == box && hit.Normal.Y > .9f && std::abs(hit.Distance - 4) < .05f,
          "raycast closest hit, normalization or normal failed");
    const auto oldHit = hit;
    Check(world.Raycast({100, 5, 0}, {0, -1, 0}, 10, &hit) == Missing && hit.Body == oldHit.Body &&
          hit.Distance == oldHit.Distance && world.Raycast({}, {}, 1, &hit) == Invalid,
          "miss or invalid ray modified output");
    Check(world.Raycast({0, .5f, 0}, {1, 0, 0}, 2, &hit) == Ok && hit.Body == box &&
          hit.Distance == 0 && hit.Normal.X == -1 && hit.Normal.Y == 0,
          "ray starting inside a body produced an invalid surface normal");
    Check(world.ApplyImpulse(box, {0, 2, 0}) == Ok && world.Read(state, 3, &info) == Ok &&
          std::abs(state[1].Description.Velocity.Y - 1) < .05f &&
          world.ApplyImpulse(floor, {1, 0, 0}) == Invalid,
          "impulse did not respect body mass/motion");
    auto cap = Sphere(5, MotionKind::Dynamic);
    cap.Geometry.Kind = ShapeKind::Capsule;
    cap.Geometry.Radius = .5f;
    cap.Geometry.HalfHeight = .5f;
    cap.Position.Y = 3;
    Check(world.Create(&cap, &capsule) == Ok && world.Advance(10'000, 400) == Ok &&
          world.Read(state, 3, &info) == Ok &&
          std::abs(state[2].Description.Position.Y - 1) < .05f,
          "capsule did not settle at the correct height");

    falling.Position = {-5, .51f, 0};
    falling.Velocity = {3, 0, 0};
    Check(world.Update(box, &falling) == Ok && world.Advance(10'000, 200) == Ok &&
          world.Read(state, 3, &info) == Ok && std::abs(state[1].Description.Velocity.X) < .1f,
          "surface friction did not stop a sliding box");
    auto bounce = Sphere(-10, MotionKind::Dynamic);
    bounce.Geometry.Radius = .5f;
    bounce.Position.Y = 2;
    bounce.Restitution = 1;
    ground.Restitution = 1;
    Check(world.Update(floor, &ground) == Ok && world.Update(box, &bounce) == Ok,
          "restitution fixture failed");
    bool bounced = false;
    for (int i = 0; i < 150; ++i) {
        Check(world.Advance(10'000, 1) == Ok && world.Read(state, 3, &info) == Ok,
              "restitution step failed");
        bounced |= state[1].Description.Velocity.Y > 2;
    }
    Check(bounced, "restitution did not produce a bounce");
}

void TestCcdRotationSensorAndRollback() {
    World world(WorldId, ModuleId);
    Check(world.SetGravity({0, 0, 0}) == Ok, "disable gravity failed");
    auto wall = Box(0);
    wall.Geometry.HalfExtents = {.05f, 5, 5};
    BodyHandle wallId{}, bulletId{};
    auto bullet = Sphere(-5, MotionKind::Dynamic);
    bullet.Geometry.Radius = .25f;
    bullet.Velocity.X = 1000;
    bullet.Continuous = 1;
    Check(world.Create(&wall, &wallId) == Ok && world.Create(&bullet, &bulletId) == Ok &&
          world.Advance(10'000, 1) == Ok, "CCD fixture failed");
    BodySnapshot states[2]{};
    SnapshotInfo info{};
    Check(world.Read(states, 2, &info) == Ok && states[1].Description.Position.X < 0,
          "fast body tunneled through thin wall");
    bullet.Sensor = 1;
    Check(world.Update(bulletId, &bullet) == Ok && world.Advance(10'000, 1) == Ok &&
          world.Read(states, 2, &info) == Ok && states[1].Description.Position.X > 4,
          "sensor received solid-body collision response");
    wall.Geometry.HalfExtents = {2, .1f, .1f};
    wall.Rotation = {0, 0, .70710677f, .70710677f};
    Check(world.Update(wallId, &wall) == Ok, "rotated box update failed");
    RayHit hit{};
    Check(world.Raycast({-3, 1, 0}, {1, 0, 0}, 6, &hit) == Ok && hit.Body == wallId &&
          std::abs(hit.Position.X + .1f) < .02f, "rotated box shape was treated as an AABB");
    const auto before = info.Tick;
    bullet.Position = {999'999, 0, 0};
    bullet.Velocity = {100'000, 0, 0};
    Check(world.Update(bulletId, &bullet) == Ok && world.Advance(100'000, 3) == Exhausted &&
          world.Read(states, 2, &info) == Ok && info.Tick == before &&
          states[1].Description.Position.X == 999'999,
          "failed solver batch did not restore its checkpoint");
    bullet.Position = {-5, 0, 0};
    bullet.Velocity = {1, 0, 0};
    Check(world.Update(bulletId, &bullet) == Ok && world.Advance(10'000, 1) == Ok,
          "World could not continue after failed solver batch");
    bullet.Motion = MotionKind::Kinematic;
    bullet.Position = {-10, 0, 0};
    bullet.Velocity = {2, 0, 0};
    bullet.AngularVelocity = {0, 1, 0};
    Check(world.Update(bulletId, &bullet) == Ok && world.Advance(100'000, 1) == Ok &&
          world.Read(states, 2, &info) == Ok &&
          std::abs(states[1].Description.Position.X + 9.8f) < .001f &&
          states[1].Description.Rotation.Y > .04f,
          "kinematic linear/angular velocity did not advance its pose");
}

void TestConcurrentWorldSteppingAndMutation() {
    World world(WorldId, ModuleId), independent({8, 3}, ModuleId);
    auto desc = Sphere(0, MotionKind::Dynamic);
    desc.Sensor = 1;
    desc.GravityFactor = 0;
    BodyHandle handle{}, other{};
    Check(world.Create(&desc, &handle) == Ok && independent.Create(&desc, &other) == Ok,
          "concurrent physics fixture failed");
    std::atomic<bool> valid{true};
    std::thread stepper([&] {
        for (int i = 0; i < 128; ++i)
            if (world.Advance(1000, 1) != Ok) valid.store(false);
    });
    std::thread editor([&] {
        for (int i = 0; i < 128; ++i) {
            auto changed = desc;
            changed.Position.X = float(i % 7);
            changed.Velocity.X = 1;
            BodySnapshot body{}; SnapshotInfo info{};
            if (world.Update(handle, &changed) != Ok || world.Read(&body, 1, &info) != Ok ||
                body.Handle != handle || info.Count != 1) valid.store(false);
        }
    });
    std::thread peer([&] {
        for (int i = 0; i < 128; ++i)
            if (independent.Advance(1000, 1) != Ok) valid.store(false);
    });
    stepper.join(); editor.join(); peer.join();
    SnapshotInfo info{}, otherInfo{};
    Check(valid.load() && world.Describe(&info) == Ok && independent.Describe(&otherInfo) == Ok &&
          info.Tick == 128 && otherInfo.Tick == 128, "concurrent physics mutation or World isolation failed");
}

void TestSolverCapacityPreservesWorld() {
    World world(WorldId, ModuleId);
    std::array<BodyHandle, 64> handles{};
    auto body = Sphere(0, MotionKind::Dynamic);
    body.GravityFactor = 0;
    for (auto& handle : handles)
        Check(world.Create(&body, &handle) == Ok, "dense solver fixture failed");
    Check(world.Advance(1000, 1) == Full, "solver contact capacity did not reject a dense frame");
    std::array<BodySnapshot, 64> states{};
    SnapshotInfo info{};
    Check(world.Read(states.data(), states.size(), &info) == Ok && info.Tick == 0 &&
          info.Count == 64 && info.OverlapPairs == 2016,
          "capacity failure changed published body/tick/pair state");
    for (const auto& state : states)
        Check(state.Description.Position.X == 0 && state.Description.Position.Y == 0 &&
              state.Description.Position.Z == 0 && state.Description.Velocity.X == 0 &&
              state.Description.Velocity.Y == 0, "capacity failure partially simulated a body");
    for (std::size_t i = 1; i < handles.size(); ++i)
        Check(world.Destroy(handles[i]) == Ok, "dense solver recovery could not retire a body");
    Check(world.Advance(1000, 1) == Ok && world.Describe(&info) == Ok && info.Tick == 1 && info.Count == 1,
          "solver could not resume after capacity refusal");
}

void TestPairPruningPreservesGeometry() {
    World world(WorldId, ModuleId);
    std::array<BodyHandle, MaxBodies> handles{};
    std::array<BodyDesc, MaxBodies> descriptions{};
    for (unsigned i=0;i<MaxBodies;++i) {
        const auto group=i/4;
        auto& d=descriptions[i];d=Sphere(0);
        d.Position={float(group%8)*8+float(i%4)*.35f,float(group/8)*5,0};
        d.Geometry.Kind=ShapeKind(1+i%3);d.Geometry.HalfExtents={.7f,.4f,.6f};
        d.Geometry.Radius=.5f;d.Geometry.HalfHeight=.6f;
        const float angle=.13f*float(i%7);d.Rotation={0,0,std::sin(angle),std::cos(angle)};
        d.Sensor=1;d.Motion=MotionKind(1+(i/3)%3);d.GravityFactor=0;
        Check(world.Create(&d,&handles[i])==Ok,"pair pruning fixture failed");
    }
    // Creation/Update count pairs by the original unpruned exact path. With
    // motion disabled a successful step must report precisely the same count.
    for(unsigned round=0;round<3;++round) {
        SnapshotInfo before{},after{};world.Describe(&before);
        Check(before.OverlapPairs>0 && world.Advance(1000,1)==Ok &&
            world.Describe(&after)==Ok && after.OverlapPairs==before.OverlapPairs,
            "pair pruning lost a rotated/static/sensor overlap");
        for(unsigned i=round;i<MaxBodies;i+=11) {
            descriptions[i].Position.Z+=2.7f;
            Check(world.Update(handles[i],&descriptions[i])==Ok,"pair pruning update failed");
        }
    }
    world.Reset();auto a=Sphere(-1),b=Sphere(1);BodyHandle first{},second{};
    Check(world.Create(&a,&first)==Ok && world.Create(&b,&second)==Ok && world.Advance(1000,1)==Ok,
        "touching pair pruning fixture failed");
    SnapshotInfo info{};world.Describe(&info);Check(info.OverlapPairs==1,"pair pruning removed an exact touch");
    world.Reset();
    World reference(WorldId,ModuleId);unsigned expectedPairs=0;
    for(unsigned pair=0;pair<32;++pair) {
        const float angle=.1f+.035f*pair;
        auto capsule=Sphere(0);capsule.Geometry.Kind=ShapeKind::Capsule;capsule.Geometry.Radius=.5f;capsule.Geometry.HalfHeight=.6f;
        capsule.Rotation={0,0,std::sin(angle/2),std::cos(angle/2)};capsule.Position.Z=4.f*pair;
        auto sphere=Sphere(.6f*std::sin(angle)+1+float(int(pair%8)-4)*2e-7f);sphere.Geometry.Radius=.5f;
        sphere.Position.Y=-.6f*std::cos(angle);sphere.Position.Z=capsule.Position.Z;
        Check(world.Create(&capsule,&first)==Ok && world.Create(&sphere,&second)==Ok,"near-touch pruning fixture failed");
        // Create counts candidate vs existing, whereas RefreshPairs uses
        // original insertion order. Reverse reference creation to exercise
        // exactly the old refresh argument order at floating point boundaries.
        reference.Reset();BodyHandle referenceA{},referenceB{};SnapshotInfo pairInfo{};
        Check(reference.Create(&sphere,&referenceB)==Ok && reference.Create(&capsule,&referenceA)==Ok &&
            reference.Describe(&pairInfo)==Ok,"near-touch reference fixture failed");
        expectedPairs+=pairInfo.OverlapPairs;
    }
    SnapshotInfo after{};
    Check(world.Advance(1000,1)==Ok && world.Describe(&after)==Ok && expectedPairs==after.OverlapPairs,
        "pair pruning changed near-touch narrow-phase results");
}
} // namespace

void TestContactSnapshots() {
    World world(WorldId,ModuleId);auto floor=Box(0);floor.Geometry.HalfExtents={10,1,10};floor.Position.Y=-1;
    Check(world.SetContactReporting(1)==Ok&&world.SetContactReporting(2)==Invalid,"contact reporting policy");
    auto ball=Sphere(0,MotionKind::Dynamic);ball.Geometry.Radius=.5f;ball.Position.Y=3;ball.Restitution=.6f;
    BodyHandle ground{},moving{};Check(world.Create(&floor,&ground)==Ok&&world.Create(&ball,&moving)==Ok,"contact fixture");
    bool hit=false;
    for(unsigned tick=1;tick<=90;++tick){
        Check(world.Advance(16667,1)==Ok,"contact advance");
        std::array<Contact,MaxContactRecords> contacts{};ContactInfo info{};
        Check(world.ReadContacts(contacts.data(),contacts.size(),&info)==Ok&&info.Tick==tick&&!info.Dropped,"contact tick identity");
        if(!info.Count)continue;
        const auto& contact=contacts[0];
        Check(contact.First==ground&&contact.Second==moving&&contact.Normal.Y>.99f&&
            std::abs(contact.Position.Y)<.08f&&!contact.Sensor,"contact handle/point/normal");
        if(contact.Added&&contact.ClosingSpeed>3)hit=true;
        Contact sentinel{};sentinel.ClosingSpeed=123;ContactInfo before{999,888,777};
        Check(world.ReadContacts(&sentinel,0,&before)==Full&&sentinel.ClosingSpeed==123&&before.Tick==999&&before.Count==888,"short contact output modified");
        Check(world.Advance(0,1)==Invalid,"invalid contact step");
        ContactInfo again{};Check(world.ReadContacts(contacts.data(),contacts.size(),&again)==Ok&&again.Tick==info.Tick&&again.Count==info.Count,"failed step changed contacts");
        if(hit)break;
    }
    Check(hit,"real impact approach speed missing");
    std::array<Contact,MaxContactRecords> retained{};ContactInfo published{};world.ReadContacts(retained.data(),retained.size(),&published);
    auto denseBody=Sphere(0,MotionKind::Dynamic);denseBody.GravityFactor=0;denseBody.Position.Y=4;
    for(unsigned i=0;i<64;++i)Check(world.Create(&denseBody,&moving)==Ok,"contact rollback fixture");
    Check(world.Advance(1000,1)==Full,"contact solver rollback fixture did not fail");
    std::array<Contact,MaxContactRecords> restored{};ContactInfo restoredInfo{};
    Check(world.ReadContacts(restored.data(),restored.size(),&restoredInfo)==Ok&&restoredInfo.Tick==published.Tick&&
        restoredInfo.Count==published.Count&&restored[0].ClosingSpeed==retained[0].ClosingSpeed&&restored[0].First==retained[0].First,
        "failed solver step published partial contact observations");
    world.Reset();ContactInfo cleared{99,99,99};
    Check(world.ReadContacts(nullptr,0,&cleared)==Ok&&!cleared.Tick&&!cleared.Count,"contact reset");
    floor.Position={0,0,0};floor.Geometry.HalfExtents={.025f,4,4};
    ball.Position={-4,0,0};ball.Velocity={200,0,0};ball.Continuous=1;ball.GravityFactor=0;
    Check(world.Create(&floor,&ground)==Ok&&world.Create(&ball,&moving)==Ok,"CCD contact fixture");hit=false;
    for(unsigned i=0;i<5;++i){world.Advance(16667,1);std::array<Contact,MaxContactRecords> contacts{};ContactInfo info{};
        Check(world.ReadContacts(contacts.data(),contacts.size(),&info)==Ok,"CCD contacts read");
        for(unsigned j=0;j<info.Count;++j)if(contacts[j].ClosingSpeed>100&&contacts[j].First==ground&&contacts[j].Second==moving)hit=true;}
    Check(hit,"CCD impact observation missing");
    world.Reset();ball=Sphere(0,MotionKind::Dynamic);ball.GravityFactor=0;ball.Sensor=1;
    for(unsigned i=0;i<50;++i)Check(world.Create(&ball,&moving)==Ok,"contact overflow fixture");
    Check(world.Advance(1000,1)==Ok,"sensor contacts must not exhaust solver constraints");
    std::array<Contact,MaxContactRecords> dense{};ContactInfo overflow{};
    Check(world.ReadContacts(dense.data(),dense.size(),&overflow)==Ok&&overflow.Count==MaxContactRecords&&overflow.Dropped>0,
        "contact observation truncation must be explicit");
}

int main() {
    TestFixedStepAndGeometry();
    TestFailureHasNoStateAndNoOutput();
    TestIdentityCapacityAndRetirement();
    TestIncrementalPairCounts();
    TestRigidBodiesQueriesAndMaterials();
    TestCcdRotationSensorAndRollback();
    TestConcurrentWorldSteppingAndMutation();
    TestSolverCapacityPreservesWorld();
    TestPairPruningPreservesGeometry();
    TestContactSnapshots();
}
