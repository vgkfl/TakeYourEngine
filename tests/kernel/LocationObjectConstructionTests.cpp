#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/LocationObjectConstruction.hpp>
#include <Bootstrapper/service/HostLocationAssembly.hpp>
#include <Bootstrapper/service/RetainedHostRootRegistry.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include "../fixtures/LocationBridgeFixture.hpp"
#include "../fixtures/LocationObjectFixture.hpp"
#include <cstring>
#include <iostream>
#include <thread>
#include <atomic>
#include <chrono>
using namespace tye;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::abort(); } } while (0)
template<class F> F Symbol(NativeLibrary& lib, const char* name) {
    auto s = lib.FindSymbol(name); CHECK(s); F f; auto p = s.Value(); std::memcpy(&f, &p, sizeof(f)); return f;
}
static TyeLocationDriveRequestV1 Drive() {
    return {sizeof(TyeLocationDriveRequestV1), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
        1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
}
struct HostRoot {
    bootstrap::HostRetainedRootServices Services = bootstrap::RetainedHostRootServicesForProcess();
    bootstrap::HostRetainedRootToken Token;
    std::shared_ptr<const void> Code = std::make_shared<int>(1);
    EventLog Events;
    WorldManager Worlds{Events};
    std::shared_ptr<LocationDirectory> Directory;
    bool Retained = false;
    std::atomic<bool> ReapEnabled{false};
    std::atomic<unsigned> ReapAttempts{0};
    HostRoot() { bootstrap::StartMethodError error{}; CHECK(Services.Reserve(Services.Context, &Token, &error)); }
    ~HostRoot() { if (Token.IsValid()) Services.Release(Services.Context, Token); }
    static bool Custody(const std::shared_ptr<void>& opaque, WorldManager* worlds, LocationDirectory* directory) noexcept {
        auto self = std::static_pointer_cast<HostRoot>(opaque);
        if (&self->Worlds != worlds || self->Directory.get() != directory) return false;
        if (self->Retained) return true;
        bootstrap::StartMethodError error{};
        if (!self->Services.Retain(self->Services.Context, self->Token, self, Reap, nullptr, self->Code, &error)) return false;
        self->Token = {}; self->Retained = true; return true;
    }
    static bool Reap(const std::shared_ptr<void>& opaque) noexcept {
        auto self = std::static_pointer_cast<HostRoot>(opaque);
        if (!self->ReapEnabled.load(std::memory_order_acquire)) return false;
        const auto complete = self->Worlds.PrepareLocationObjectShutdown().IsSuccess();
        self->ReapAttempts.fetch_add(1, std::memory_order_release);
        return complete;
    }
};
template<class Predicate> void Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(predicate());
}
static void Scenario(const char* servicePath, const char* objectPath, unsigned mode, bool local, bool system) {
    LocationBridgeEvidence service; LocationObjectEvidence object;
    object.OwnerThread = std::this_thread::get_id();
    auto sl = NativeLibrary::Open(servicePath), ol = NativeLibrary::Open(objectPath); CHECK(sl && ol);
    auto serviceLib = std::move(sl).Value(), objectLib = std::move(ol).Value();
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLib, "OpenLocationService");
    auto get = Symbol<TyeObjectLifecycleV2 (*)(LocationObjectEvidence*)>(objectLib, "GetLocationObjectLifecycle");
    auto lr = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(lr);
    std::shared_ptr<BudgetLedger> ledger(std::move(lr).Value());
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    auto assembly = bootstrap::LocationAssemblyServicesForProcess();
    auto hostCode = std::make_shared<int>(1); // World implementation is resident in this executable.
    auto dr = LocationDirectory::Create(assembly.TakeProvider(), ledger, 2, nullptr, hostCode, assembly.Owners); CHECK(dr);
    auto directory = std::move(dr).Value();
    TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH,
        9, 4096, 3, 1, 1000000000, open(&service)};
    auto reg = directory->RegisterCurrent(registration, serviceLib.CodeLifetime()); CHECK(reg);
    const auto h = reg.Value();
    const ModuleGenerationOwner owner{{94, 1}, 1};
    const auto releasedBefore = bootstrap::SnapshotRetainedHostRoots().CodeLifetimesReleased;
    auto root = std::make_shared<HostRoot>(); auto& worlds = root->Worlds;
    CHECK(worlds.BindHostAccessRegistry(987, ledger));
    WorldHandle world;
    if (local) { auto made = worlds.CreateWorld("LocationBind", ValidationMode::Safe); CHECK(made); world = made.Value(); }
    const auto kind = system ? LocationObjectConstruction::Kind::System : LocationObjectConstruction::Kind::Control;
    auto make = LocationObjectConstruction::Create(directory, h, owner, kind, 9871, world, hostCode, assembly.Owners); CHECK(make);
    auto controller = std::move(make).Value();
    ControlDescriptorSnapshot descriptor;
    descriptor.Type = 9871; descriptor.Name = "LocationRollback"; descriptor.Scope = local ? abi::ObjectScope::World : abi::ObjectScope::Static;
    descriptor.Size = sizeof(uint64_t); descriptor.Alignment = alignof(uint64_t); descriptor.CAbiLifecycle = get(&object);
    if (!local) { EventLog unboundEvents; WorldManager unbound(unboundEvents);
      auto rejected = unbound.AttachStaticControl({owner, {}, descriptor, objectLib.CodeLifetime(), controller});
      CHECK(!rejected && rejected.GetError().Code() == "world.location_host_required" && object.Constructs == 0); }
    root->Directory = directory;
    ledger->CloseOrdinaryAdmission();
    CHECK(!worlds.BindLocationObjectHost(directory, root, &HostRoot::Custody));
    ledger->OpenOrdinaryAdmission();
    CHECK(!worlds.BindLocationObjectHost(directory, root, &HostRoot::Custody, 0));
    CHECK(!worlds.BindLocationObjectHost(directory, root, &HostRoot::Custody, 65));
    CHECK(worlds.BindLocationObjectHost(directory, root, &HostRoot::Custody, mode == 5 ? 1 : 64));
    if (!local) { WorldManager wrongManager(root->Events);
      CHECK(wrongManager.BindLocationObjectHost(directory, root, &HostRoot::Custody));
      auto denied = wrongManager.AttachStaticControl({owner, {}, descriptor, objectLib.CodeLifetime(), controller});
      CHECK(!denied && denied.GetError().Code() == "world.location_host_custody" && object.Constructs == 0); }
    auto wrongGeneration = owner; ++wrongGeneration.CodeGeneration;
    auto attach = [&](ModuleGenerationOwner who, const std::shared_ptr<LocationObjectConstruction>& candidate) {
        if (system) {
            SystemDescriptorSnapshot sys;
            sys.Type = descriptor.Type; sys.Name = descriptor.Name; sys.Size = descriptor.Size;
            sys.Alignment = descriptor.Alignment; sys.CAbiLifecycle = descriptor.CAbiLifecycle; sys.Plan = descriptor.Plan;
            OpaqueSystemRequest request{who, {}, sys, objectLib.CodeLifetime(), candidate};
            return local ? worlds.AttachLocalSystem(world, std::move(request)) : worlds.AttachStaticSystem(std::move(request));
        }
        OpaqueControlRequest request{who, {}, descriptor, objectLib.CodeLifetime(), candidate};
        return local ? worlds.AttachLocalControl(world, std::move(request)) : worlds.AttachStaticControl(std::move(request));
    };
    auto rejected = attach(wrongGeneration, controller);
    CHECK(!rejected && rejected.GetError().Code() == "world.location_identity" && object.Constructs == 0);
    CHECK(controller->Inspect() == LocationObjectConstruction::Phase::Empty);
    const auto oppositeKind = system ? LocationObjectConstruction::Kind::Control : LocationObjectConstruction::Kind::System;
    auto mismatched = LocationObjectConstruction::Create(directory, h, owner, oppositeKind, descriptor.Type, world, hostCode, assembly.Owners); CHECK(mismatched);
    auto wrongKind = attach(owner, mismatched.Value());
    CHECK(!wrongKind && wrongKind.GetError().Code() == "world.location_identity" && object.Constructs == 0);
    CHECK(mismatched.Value()->Inspect() == LocationObjectConstruction::Phase::Empty && !worlds.HasPendingLocationObjects());
    mismatched.Value().reset();
    auto wrongWorld = world;
    if (local) ++wrongWorld.Generation; else { auto made = worlds.CreateWorld("ForeignScope", ValidationMode::Safe); CHECK(made); wrongWorld = made.Value(); }
    auto scoped = LocationObjectConstruction::Create(directory, h, owner, kind, descriptor.Type, wrongWorld, hostCode, assembly.Owners); CHECK(scoped);
    auto scopeRejected = attach(owner, scoped.Value());
    CHECK(!scopeRejected && scopeRejected.GetError().Code() == "world.location_identity" && object.Constructs == 0);
    scoped.Value().reset();
    using K = LocationDirectory::WorkKind;
    std::shared_ptr<LocationDirectory::Lease> fillerOwner;
    std::shared_ptr<LocationDirectory::WorkTicket> filler1, filler2;
    if (mode == 3 || mode == 12) {
        auto lease = directory->Acquire(h, LocationDirectory::LeaseKind::Object); CHECK(lease); fillerOwner = std::move(lease).Value();
        auto a = directory->PrepareWork(fillerOwner, K::Business, hostCode), b = directory->PrepareWork(fillerOwner, K::Business, hostCode); CHECK(a && b);
        filler1 = std::move(a).Value(); filler2 = std::move(b).Value();
        CHECK(directory->ReserveWorkCapacity(filler1));
        if (mode == 3) CHECK(directory->ReserveWorkCapacity(filler2));
    }
    object.FailConstruct = mode == 1;
    object.FailBind = mode == 6; object.ThrowBind = mode == 7;
    object.CloseConstruct = mode == 8; object.CloseBind = mode == 9;
    struct CloseInput { LocationDirectory* Directory; TyeAbiOpaqueHandle Handle; } close{directory.get(), h};
    object.CloseContext = &close;
    object.Close = [](void* p) { auto& c = *static_cast<CloseInput*>(p); CHECK(c.Directory->RequestClose(c.Handle)); };
    if (mode == 10) descriptor.CAbiLifecycle.Bind = nullptr;
    if (mode == 11) descriptor.Plan.Role = TYE_PLAN_ROLE_PLAN;
    const auto before = ledger->Snapshot().Global.ChargedBytes;
    if (mode == 2) ledger->CloseOrdinaryAdmission();
    auto result = attach(owner, controller);
    CHECK(!result && object.Destroys == 0);
    CHECK(local ? !worlds.HasLocal(world, descriptor.Type) && worlds.GetLocalOpaque(world, descriptor.Type) == nullptr :
        !worlds.HasStatic(descriptor.Type) && worlds.GetStaticOpaque(descriptor.Type) == nullptr);
    CHECK(local ? worlds.GetLocalSystemOpaque(world, descriptor.Type) == nullptr : worlds.GetStaticSystemOpaque(descriptor.Type) == nullptr);
    if (mode == 1 || mode == 2 || mode == 3 || mode == 10 || mode == 11 || mode == 12) {
        CHECK(object.Constructs == (mode == 1 ? 1u : 0u));
        CHECK(object.Binds == 0);
        CHECK(controller->Inspect() == (mode == 10 || mode == 11 ? LocationObjectConstruction::Phase::Empty : LocationObjectConstruction::Phase::Rejected));
        CHECK(ledger->Snapshot().Global.ChargedBytes == before);
        if (mode == 1) CHECK(result.GetError().Code() == "fixture.construct_declined");
        if (mode == 10) CHECK(result.GetError().Code() == "world.location_bind_required");
        if (mode == 11) CHECK(result.GetError().Code() == "world.location_source_unavailable" &&
            result.GetError().Message().find("matching preparation proof") != std::string::npos);
        if (mode == 12) CHECK(result.GetError().Code() == "location.work_capacity");
        CHECK(!worlds.HasPendingLocationObjects());
        objectLib.Release(); CHECK(object.Unloads == 1);
        if (filler1) CHECK(directory->CancelWork(filler1) && directory->CancelWork(filler2));
        filler1.reset(); filler2.reset(); fillerOwner.reset();
    } else {
        CHECK(object.Constructs == 1 && object.Binds == (mode == 8 ? 0u : 1u));
        if (mode == 6) CHECK(result.GetError().Code() == "fixture.bind_declined");
        else if (mode == 7) CHECK(result.GetError().Code() == "world.location_bind_exception");
        else if (mode == 9) CHECK(result.GetError().Code() == "world.location_bind_cancelled");
        else if (mode == 8) CHECK(result.GetError().Code() == "world.location_construct_cancelled");
        else CHECK(result.GetError().Code() == "world.location_publication_unavailable" &&
            result.GetError().Message().find("prepared candidate transaction") != std::string::npos);
        CHECK(object.WindowOpen == object.Binds && object.ControlDenied == object.Binds * 2);
        CHECK(controller->Inspect() == LocationObjectConstruction::Phase::PendingDestroy);
        if (mode == 5) {
            auto extra = LocationObjectConstruction::Create(directory, h, owner, kind, descriptor.Type, world, hostCode, assembly.Owners); CHECK(extra);
            const auto fullCharge = ledger->Snapshot().Global.ChargedBytes;
            auto denied = attach(owner, extra.Value());
            CHECK(!denied && denied.GetError().Code() == "world.location_pending_capacity" && object.Constructs == 1);
            CHECK(ledger->Snapshot().Global.ChargedBytes == fullCharge);
        }
        objectLib.Release(); CHECK(object.Unloads == 0);
        CHECK(worlds.HasPendingLocationObjects());
        std::weak_ptr<HostRoot> weakRoot = root;
        std::weak_ptr<LocationObjectConstruction> weakObject = controller;
        controller.reset(); // The caller no longer owns or manually drives it.
        root->ReapEnabled.store(true, std::memory_order_release);
        root.reset();
        Until([&] { auto held = weakRoot.lock(); return held && held->ReapAttempts.load(std::memory_order_acquire) != 0; });
        root = weakRoot.lock(); CHECK(root && !weakObject.expired());
        CHECK(object.Destroys == 0);
        // Pause background observation while changing fixture service health.
        root->ReapEnabled.store(false, std::memory_order_release);
        ledger->CloseOrdinaryAdmission();
        // Drive now services the admitted cleanup ticket. Inject lost wake
        // before that owner turn, while the original Destroy is still pending.
        if (mode == 4) { service.FailWake = true; CHECK(!directory->Wake(h)); }
        CHECK(directory->RequestClose(h));
        auto driven = directory->Drive(h, Drive());
        if (mode == 4) CHECK(!driven && driven.GetError().Code() == "location.drive_rejected" && object.Destroys == 0);
        else CHECK(driven);
        CHECK(service.Stops == 0);
        if (mode == 4) {
            CHECK(!worlds.PrepareLocationObjectShutdown() && object.Destroys == 0);
            service.FailWake = false;
            auto health = directory->Inspect(h); CHECK(health);
            TyeLocationResumeRequestV1 resume{sizeof(resume), 1, TYE_LOCATION_RESUME_REQUEST_HASH,
                health.Value().LastWakeFailureRevision, 123, LocationDirectory::NowNs() + 1000000000};
            CHECK(directory->ResumeCurrent(h, resume));
        }
        CHECK(worlds.PrepareLocationObjectShutdown());
        const auto expectedDestroys = 1u;
        CHECK(object.Destroys == expectedDestroys && object.Unloads == 1);
        CHECK(object.WindowClosed == 1 && object.WrongThread == 0);
        CHECK(!worlds.HasPendingLocationObjects());
        Until([&] { return weakObject.expired(); }); // a concurrent reaper snapshot may still be returning
        CHECK(worlds.PrepareLocationObjectShutdown() && object.Destroys == expectedDestroys);
    }
    ledger->OpenOrdinaryAdmission();
    CHECK(directory->RequestClose(h) && directory->Drive(h, Drive()));
    CHECK(service.Stops == 1 && directory->Unregister(h));
    CHECK(service.Releases == 1 && service.WrongThreadCalls == 0);
    // Terminal controller observers no longer block physical service retirement.
    controller.reset();
    CHECK(worlds.PrepareLocationObjectShutdown());
    root->ReapEnabled.store(true, std::memory_order_release); root.reset();
    Until([&] { return bootstrap::SnapshotRetainedHostRoots().CodeLifetimesReleased > releasedBefore; });
    directory.reset(); serviceLib.Release();
    CHECK(service.ServiceUnloads == 1 && ledger->Snapshot().Global.ChargedBytes == baseline);
}
int main(int argc, char** argv) {
    CHECK(argc == 3);
    for (bool system : {false, true})
        for (bool local : {false, true})
            for (unsigned mode = 0; mode != 13; ++mode) Scenario(argv[1], argv[2], mode, local, system);
    std::cout << "real Static/Local Control/System factory Bind rollback and original-owner DSO Destroy passed\n";
}
