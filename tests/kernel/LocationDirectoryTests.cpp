#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>
#include <string_view>
#include <future>
using namespace tye;
#define CHECK(x) do { if (!(x)) { std::cerr << "line " << __LINE__ << ": " #x "\n"; std::abort(); } } while (0)

struct Service {
    std::thread::id Owner = std::this_thread::get_id();
    LocationDirectory* Directory = nullptr;
    TyeAbiOpaqueHandle Handle{};
    std::atomic<bool> WakeFailure{false};
    std::mutex Mutex;
    std::condition_variable Condition;
    bool HoldWake = false, WakeEntered = false, ReleaseWake = false;
    std::shared_ptr<LocationDirectory::WorkTicket>* CompleteDuringWake = nullptr;
    bool FailDuringProbe = false, Stopped = false, Released = false, CodeAlive = true;
    unsigned Events = 0, Stops = 0;
    static Service& From(void* p) { return *static_cast<Service*>(p); }
    static uint32_t TYE_ABI_CALL Wake(void* p, TyeAbiModuleError*) {
        auto& s = From(p);
        std::unique_lock lock(s.Mutex);
        if (s.HoldWake) {
            s.WakeEntered = true; s.Condition.notify_all();
            if (!s.Condition.wait_for(lock, std::chrono::seconds(3), [&] { return s.ReleaseWake; })) return 0;
        }
        if (s.CompleteDuringWake) {
            // The service may complete queued work and release the original
            // caller's field before AcceptWork has returned from its wake.
            auto ticket = std::move(*s.CompleteDuringWake);
            s.CompleteDuringWake = nullptr;
            std::weak_ptr<LocationDirectory::WorkTicket> live = ticket;
            CHECK(s.Directory->ClaimWorkCurrent(s.Handle, ticket));
            CHECK(s.Directory->FinishWorkCurrent(ticket, true));
            ticket.reset();
            CHECK(!live.expired()); // The admitting call still owns its ticket.
        }
        return s.WakeFailure ? 0 : 1;
    }
    static uint32_t TYE_ABI_CALL Poll(void* p, uint32_t max, uint64_t,
        uint32_t* count, TyeAbiModuleError*) {
        auto& s = From(p); CHECK(s.Owner == std::this_thread::get_id() && !s.Released && max);
        // Both observation and rejected nested Drive reenter the directory;
        // callbacks must not run under its mutex.
        CHECK(s.Directory->Inspect(s.Handle));
        TyeLocationDriveRequestV1 r{sizeof(r), 1, TYE_LOCATION_DRIVE_REQUEST_HASH, 1, 1, 0, 0,
            LocationDirectory::NowNs()+100000000};
        CHECK(!s.Directory->Drive(s.Handle, r));
        ++s.Events; *count = 1; return 1;
    }
    static uint32_t TYE_ABI_CALL Probe(void* p, uint64_t nonce, uint64_t,
        uint64_t* echo, TyeAbiModuleError*) {
        auto& s = From(p); CHECK(s.Owner == std::this_thread::get_id());
        if (s.FailDuringProbe) {
            s.WakeFailure = true; CHECK(!s.Directory->Wake(s.Handle)); s.WakeFailure = false;
        }
        *echo = nonce; return 1;
    }
    static uint32_t TYE_ABI_CALL Stop(void* p, TyeAbiModuleError*) {
        auto& s = From(p); CHECK(s.Owner == std::this_thread::get_id() && s.CodeAlive);
        s.Stopped = true; ++s.Stops; return 1;
    }
    static uint32_t TYE_ABI_CALL Exited(void* p, uint32_t* value, TyeAbiModuleError*) {
        auto& s = From(p); CHECK(s.Owner == std::this_thread::get_id());
        *value = s.Stopped; return 1;
    }
    static void TYE_ABI_CALL Release(void* p) {
        auto& s = From(p); CHECK(s.Owner == std::this_thread::get_id() && s.Stopped && s.CodeAlive && !s.Released);
        s.Released = true;
    }
    TyeLocationRegistrationV1 Registration(uint64_t role) {
        TyeLocationServiceV1 service{{sizeof(service), 1, TYE_LOCATION_SERVICE_ID,
            TYE_LOCATION_SERVICE_HASH, TYE_LOCATION_SCOPE_HOST, TYE_LOCATION_LIFETIME_REGISTRATION, this},
            0, 0, &Wake, &Poll, nullptr, &Probe, &Stop, &Exited, &Release};
        return {sizeof(TyeLocationRegistrationV1), 1, TYE_LOCATION_REGISTRATION_HASH, role, 4096, 8, 2, 1000000, service};
    }
    std::shared_ptr<const void> Code() {
        return std::shared_ptr<const void>(this, [this](const void*) { CHECK(Released); CodeAlive = false; });
    }
};

static TyeLocationDriveRequestV1 Request() {
    return {sizeof(TyeLocationDriveRequestV1), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
        2, 2, 0, 0, LocationDirectory::NowNs()+100000000};
}
static TyeLocationResumeRequestV1 Resume(LocationDirectory& directory, TyeAbiOpaqueHandle h) {
    auto health = directory.Inspect(h); CHECK(health);
    return {sizeof(TyeLocationResumeRequestV1), 1, TYE_LOCATION_RESUME_REQUEST_HASH,
        health.Value().LastWakeFailureRevision, 123, LocationDirectory::NowNs()+100000000};
}
// Single-thread deterministic OS-storage fault adapter. It issues no identities;
// the production authority still owns token allocation and burning.
struct FaultStorage {
    static inline bool CreateFails = false, WriteFails = false;
    static inline std::uintptr_t Value = 0, LastWrite = 0;
    static inline unsigned Destroyed = 0;
    static bool Create(std::uintptr_t* key) noexcept { *key = 1; Value = 0; return !CreateFails; }
    static void Destroy(std::uintptr_t) noexcept { Value = 0; ++Destroyed; }
    static std::uintptr_t Read(std::uintptr_t) noexcept { return Value; }
    static bool Write(std::uintptr_t, std::uintptr_t value) noexcept {
        LastWrite = value; if (WriteFails) return false; Value = value; return true;
    }
    static inline const ThreadLifetimeIdentity::Storage Table{Create, Destroy, Read, Write};
};
static void CheckIdentities() {
    ThreadLifetimeIdentity ids(2); CHECK(ids.IsValid() && ids.Current() == 0);
    std::uintptr_t first = 0, second = 0;
    std::thread a([&] { first = ids.AcquireCurrent(); CHECK(first && ids.AcquireCurrent() == first); }); a.join();
    std::thread b([&] { CHECK(ids.Current() == 0); second = ids.AcquireCurrent(); }); b.join();
    CHECK(first == 1 && second == 2);
    std::thread c([&] { CHECK(ids.Current() == 0 && ids.AcquireCurrent() == 0 && ids.AcquireCurrent() == 0); }); c.join();
    CHECK(ids.AcquireCurrent() == 0); // sticky even in another lifetime
    {
        ThreadLifetimeIdentity failed(2, &FaultStorage::Table);
        FaultStorage::WriteFails = true;
        CHECK(!failed.AcquireCurrent() && FaultStorage::LastWrite == 1 && !failed.Current());
        FaultStorage::WriteFails = false;
        CHECK(failed.AcquireCurrent() == 2); // failed token burned, not reused
    }
    const auto destroyed = FaultStorage::Destroyed;
    { ThreadLifetimeIdentity temporary(2, &FaultStorage::Table); CHECK(temporary.AcquireCurrent() == 1); }
    CHECK(FaultStorage::Destroyed == destroyed + 1);
    // Native key deletion/recreation must start empty on this same live thread.
    for (unsigned i = 0; i < 3; ++i) {
        ThreadLifetimeIdentity temporary; CHECK(temporary.IsValid() && !temporary.Current());
        CHECK(temporary.AcquireCurrent() == 1);
    }
}
static void CheckAbandonedOwner(bool exited) {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(created);
    std::shared_ptr<BudgetLedger> ledger(std::move(created).Value());
    auto result = LocationDirectory::Create(9002, ledger, 2); CHECK(result);
    auto directory = std::move(result).Value();
    // Intentionally process-lived service context: never a departed stack address.
    auto* service = new Service; service->Directory = directory.get();
    std::thread original([&] {
        service->Owner = std::this_thread::get_id();
        auto r = directory->RegisterCurrent(service->Registration(50), service->Code()); CHECK(r);
        service->Handle = r.Value();
        CHECK(directory->Drive(service->Handle, Request()));
        if (exited) { CHECK(directory->RequestClose(service->Handle)); CHECK(directory->Drive(service->Handle, Request())); }
    }); original.join();
    const auto charge = ledger->Snapshot().Global.ChargedBytes;
    std::thread later([&] {
        CHECK(!directory->Drive(service->Handle, Request()));
        service->WakeFailure = true; CHECK(!directory->Wake(service->Handle)); service->WakeFailure = false;
        CHECK(!directory->ResumeCurrent(service->Handle, Resume(*directory, service->Handle)));
        CHECK(!directory->Unregister(service->Handle));
        Service fresh; fresh.Directory = directory.get();
        auto r = directory->RegisterCurrent(fresh.Registration(51), fresh.Code()); CHECK(r); fresh.Handle = r.Value();
        CHECK(!directory->Drive(service->Handle, Request())); // even after acquiring a new token
        CHECK(!directory->ResumeCurrent(service->Handle, Resume(*directory, service->Handle)));
        CHECK(!directory->Unregister(service->Handle));
        CHECK(directory->RequestClose(fresh.Handle)); CHECK(directory->Drive(fresh.Handle, Request()));
        CHECK(directory->Unregister(fresh.Handle));
    }); later.join();
    std::weak_ptr<LocationDirectory> retained = directory;
    directory.reset();
    CHECK(!retained.expired() && !service->Released && service->CodeAlive);
    auto health = retained.lock()->Inspect(service->Handle); CHECK(health);
    CHECK(health.Value().Health == TYE_LOCATION_BLOCKED);
    CHECK(ledger->Snapshot().Global.ChargedBytes == charge);
    // Finite CTest process owns this deliberately unreclaimable registration;
    // no test-only cross-thread cleanup authority is added.
    std::cout << "departed owner retained; later lifetime rejected\n";
}
static void CheckWorkTickets() {
    using Kind = LocationDirectory::WorkKind;
    using Phase = LocationDirectory::WorkState;
    auto lr = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(lr);
    std::shared_ptr<BudgetLedger> ledger(std::move(lr).Value());
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    {
        auto made = LocationDirectory::Create(9050, ledger, 2); CHECK(made);
        auto d = std::move(made).Value(); Service service; service.Directory = d.get();
        auto reg = service.Registration(90); reg.QueueEntries = 3; reg.CleanupEntries = 1;
        reg.MaxIdleSliceNs = 100000000;
        auto tooSmall = reg; tooSmall.QueueBytes = 1;
        const auto before = ledger->Snapshot().Global.ChargedBytes;
        CHECK(!d->RegisterCurrent(tooSmall, std::make_shared<int>(1)));
        CHECK(ledger->Snapshot().Global.ChargedBytes == before);
        auto r = d->RegisterCurrent(reg, service.Code()); CHECK(r); service.Handle = r.Value();
        auto l = d->Acquire(service.Handle, LocationDirectory::LeaseKind::Object); CHECK(l);
        auto object = std::move(l).Value();
        auto other = LocationDirectory::Create(9051, ledger, 1); CHECK(other);
        CHECK(!other.Value()->PrepareWork(object, Kind::Business, std::make_shared<int>(1)));
        auto plan = d->Acquire(service.Handle, LocationDirectory::LeaseKind::Plan); CHECK(plan);
        CHECK(!d->PrepareWork(plan.Value(), Kind::Business, std::make_shared<int>(1))); plan.Value().reset();
        const auto emptyCharge = ledger->Snapshot().Global.ChargedBytes;
        {
            auto abandoned = d->PrepareWork(object, Kind::Business, std::make_shared<int>(1)); CHECK(abandoned);
            CHECK(d->InspectWork(abandoned.Value()).Value().Phase == Phase::Prepared);
        }
        CHECK(ledger->Snapshot().Global.ChargedBytes == emptyCharge);
        ledger->CloseOrdinaryAdmission(); CHECK(!d->PrepareWork(object, Kind::Business, std::make_shared<int>(1)));
        ledger->OpenOrdinaryAdmission(); CHECK(ledger->Snapshot().Global.ChargedBytes == emptyCharge);
        auto make = [&](Kind kind) {
            auto t = d->PrepareWork(object, kind, std::make_shared<int>(1)); CHECK(t); return std::move(t).Value();
        };
        {
            struct ResetCaller final : LocationDirectory::HostDispatch {
                std::shared_ptr<LocationDirectory::WorkTicket>& Caller;
                explicit ResetCaller(std::shared_ptr<LocationDirectory::WorkTicket>& caller) : Caller(caller) {}
                bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>&) noexcept override { return true; }
                void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool invoked) noexcept override {
                    CHECK(!invoked && ticket == Caller);
                    Caller.reset();
                    CHECK(ticket); // The completing call must not alias Caller.
                }
            };
            const auto before = ledger->Snapshot().Global.ChargedBytes;
            auto cancelled = make(Kind::Cleanup);
            std::weak_ptr<LocationDirectory::WorkTicket> weak = cancelled;
            auto dispatch = std::make_shared<ResetCaller>(cancelled);
            auto storage = d->ReserveHostStorage(256); CHECK(storage);
            CHECK(d->AttachDispatch(cancelled, dispatch, std::move(storage).Value()));
            CHECK(d->CancelWork(cancelled) && !cancelled && weak.expired());
            dispatch.reset();
            CHECK(d->Inspect(service.Handle).Value().Queued == 0 &&
                  ledger->Snapshot().Global.ChargedBytes == before);
        }
        {
            auto inlineCompletion = make(Kind::Cleanup);
            std::weak_ptr<LocationDirectory::WorkTicket> live = inlineCompletion;
            service.CompleteDuringWake = &inlineCompletion;
            CHECK(d->AcceptWork(inlineCompletion));
            CHECK(!inlineCompletion && live.expired());
            CHECK(d->Inspect(service.Handle).Value().Queued == 0);
        }
        {
            const auto reservedBaseline = ledger->Snapshot().Global.ChargedBytes;
            auto destroy = make(Kind::Cleanup), op1 = make(Kind::Business), op2 = make(Kind::Business);
            auto extra = make(Kind::Business);
            CHECK(d->ReserveWorkCapacity(destroy) && d->ReserveWorkCapacity(op1) && d->ReserveWorkCapacity(op2));
            CHECK(d->Inspect(service.Handle).Value().Queued == 0 && !d->ClaimWorkCurrent(service.Handle));
            CHECK(!d->ReserveWorkCapacity(extra) && !d->AcceptWork(extra));
            CHECK(d->InspectWork(destroy).Value().CapacityReserved);
            op1.reset(); CHECK(d->ReserveWorkCapacity(extra));
            CHECK(d->CancelWork(op2)); auto reused = make(Kind::Business); CHECK(d->ReserveWorkCapacity(reused));
            CHECK(d->CancelWork(op2)); CHECK(d->InspectWork(reused).Value().CapacityReserved);
            CHECK(d->AcceptWork(extra) && d->AcceptWork(reused));
            ledger->CloseOrdinaryAdmission(); CHECK(d->AcceptWork(destroy));
            CHECK(!d->InspectWork(destroy).Value().CapacityReserved && d->Inspect(service.Handle).Value().Queued == 3);
            CHECK(d->CancelWork(extra) && d->CancelWork(reused));
            CHECK(d->ClaimWorkCurrent(service.Handle).Value() == destroy && d->FinishWorkCurrent(destroy, true));
            destroy.reset(); op2.reset(); extra.reset(); reused.reset();
            ledger->OpenOrdinaryAdmission(); CHECK(ledger->Snapshot().Global.ChargedBytes == reservedBaseline);
        }
        auto firstCode = std::shared_ptr<const void>(new int(1), [&](const void* p) {
            CHECK(d->Inspect(service.Handle)); delete static_cast<const int*>(p);
        });
        std::weak_ptr<const void> runningCode = firstCode;
        auto firstResult = d->PrepareWork(object, Kind::Business, firstCode); CHECK(firstResult);
        auto first = std::move(firstResult).Value(); firstCode.reset();
        auto second = make(Kind::Business), overflow = make(Kind::Business);
        auto cleanup = make(Kind::Cleanup), full = make(Kind::Cleanup);
        const auto progress = d->Inspect(service.Handle).Value().ProgressRevision;
        auto a = d->AcceptWork(first), b = d->AcceptWork(second); CHECK(a && b && a.Value() < b.Value());
        CHECK(!d->AcceptWork(first) && !other.Value()->AcceptWork(first));
        CHECK(!d->AcceptWork(overflow)); CHECK(d->InspectWork(overflow).Value().Phase == Phase::Prepared);
        CHECK(d->AcceptWork(cleanup) && !d->AcceptWork(full));
        auto health = d->Inspect(service.Handle); CHECK(health && health.Value().Queued == 3 && health.Value().CleanupPending == 1);
        auto changed = d->WaitForProgress(service.Handle, progress, LocationDirectory::NowNs()+1000000000);
        CHECK(changed && changed.Value() != progress); // enqueue before waiter cannot be lost
        CHECK(!d->WaitForProgress(service.Handle, changed.Value(), LocationDirectory::NowNs()));
        std::thread wrong([&] { CHECK(!d->ClaimWorkCurrent(service.Handle)); }); wrong.join();
        CHECK(!d->ClaimWorkCurrent(service.Handle, second));
        CHECK(d->InspectWork(first).Value().Phase == Phase::Accepted);
        auto claim = d->ClaimWorkCurrent(service.Handle); CHECK(claim && claim.Value() == first);
        CHECK(!d->ClaimWorkCurrent(service.Handle) && !d->Drive(service.Handle, Request()));
        CHECK(!d->WaitForProgress(service.Handle, changed.Value(), LocationDirectory::NowNs()+1000000000));
        std::thread cancel([&] { CHECK(d->CancelWork(first)); CHECK(!d->FinishWorkCurrent(first, true)); }); cancel.join();
        auto running = d->InspectWork(first); CHECK(running && running.Value().Phase == Phase::Running && running.Value().CancellationRequested);
        CHECK(d->Inspect(service.Handle).Value().Running == 1);
        CHECK(!runningCode.expired()); // cancellation cannot unload a running callback
        CHECK(d->FinishWorkCurrent(first, true)); CHECK(!d->FinishWorkCurrent(first, true));
        CHECK(runningCode.expired());
        CHECK(d->InspectWork(first).Value().Phase == Phase::Cancelled);
        CHECK(d->CancelWork(second)); CHECK(d->Inspect(service.Handle).Value().Queued == 1);
        CHECK(d->ClaimWorkCurrent(service.Handle).Value() == cleanup); CHECK(d->FinishWorkCurrent(cleanup, true));
        CHECK(d->InspectWork(cleanup).Value().Phase == Phase::Completed);
        CHECK(d->CancelWork(overflow) && d->CancelWork(full));

        auto wakeFailure = make(Kind::Business);
        service.WakeFailure = true; auto accepted = d->AcceptWork(wakeFailure); CHECK(accepted);
        CHECK(d->InspectWork(wakeFailure).Value().Phase == Phase::Cancelled);
        CHECK(d->InspectWork(wakeFailure).Value().Sequence == accepted.Value());
        CHECK(!d->AcceptWork(wakeFailure) && !d->Acquire(service.Handle, LocationDirectory::LeaseKind::Object));
        auto blockedCleanup = make(Kind::Cleanup); CHECK(d->AcceptWork(blockedCleanup));
        CHECK(!d->ClaimWorkCurrent(service.Handle)); service.WakeFailure = false;
        CHECK(d->ResumeCurrent(service.Handle, Resume(*d, service.Handle)));
        CHECK(d->ClaimWorkCurrent(service.Handle).Value() == blockedCleanup);
        CHECK(d->FinishWorkCurrent(blockedCleanup, false));
        CHECK(d->InspectWork(blockedCleanup).Value().Phase == Phase::Failed);

        auto orphan = make(Kind::Business); std::weak_ptr<LocationDirectory::WorkTicket> weakWork = orphan;
        CHECK(d->AcceptWork(orphan)); orphan.reset(); CHECK(!weakWork.expired());
        {
            auto owned = d->ClaimWorkCurrent(service.Handle); CHECK(owned);
            CHECK(d->FinishWorkCurrent(owned.Value(), true));
        }
        CHECK(weakWork.expired()); // queue owns admitted work after caller drops it

        auto queued = make(Kind::Business);
        const auto observed = d->Inspect(service.Handle).Value().ProgressRevision;
        std::atomic<bool> waiterReady{false}; std::uint64_t seen = 0;
        std::thread waiter([&] {
            waiterReady = true;
            auto v = d->WaitForProgress(service.Handle, observed, LocationDirectory::NowNs()+1000000000);
            CHECK(v); seen = v.Value();
        });
        CHECK(d->AcceptWork(queued)); waiter.join(); CHECK(waiterReady && seen != observed);
        CHECK(d->RequestClose(service.Handle)); CHECK(d->InspectWork(queued).Value().Phase == Phase::Cancelled);
        CHECK(!d->PrepareWork(object, Kind::Business, std::make_shared<int>(1)));
        auto closingCleanup = make(Kind::Cleanup);
        ledger->CloseOrdinaryAdmission(); CHECK(d->AcceptWork(closingCleanup));
        CHECK(d->Drive(service.Handle, Request())); CHECK(service.Stops == 0);
        CHECK(d->ClaimWorkCurrent(service.Handle).Value() == closingCleanup);
        CHECK(d->FinishWorkCurrent(closingCleanup, true)); object.reset();
        // All terminal shells remain live, but no business lease remains in them.
        CHECK(d->Drive(service.Handle, Request())); CHECK(service.Stops == 1);
        CHECK(d->Unregister(service.Handle)); CHECK(service.Released && !service.CodeAlive);
        ledger->OpenOrdinaryAdmission();
        CHECK(d->InspectWork(closingCleanup).Value().Phase == Phase::Completed);
        CHECK(!d->ClaimWorkCurrent(service.Handle));
    }
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
    std::cout << "bounded location tickets, reserved cleanup, cancellation and terminal shell refund passed\n";
}
static void CheckCleanupAttempts() {
    using Kind = LocationDirectory::WorkKind;
    using Phase = LocationDirectory::WorkState;
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(created);
    std::shared_ptr<BudgetLedger> ledger = std::move(created).Value();
    {
        auto result = LocationDirectory::Create(9711, ledger, 1); CHECK(result);
        auto d = std::move(result).Value();
        Service service; service.Directory = d.get();
        auto registration = service.Registration(70); registration.QueueEntries = 3; registration.CleanupEntries = 1;
        auto h = d->RegisterCurrent(registration, service.Code()); CHECK(h); service.Handle = h.Value();
        auto lease = d->Acquire(h.Value(), LocationDirectory::LeaseKind::Object); CHECK(lease);
        auto object = std::move(lease).Value();
        auto code = std::make_shared<int>(7); std::weak_ptr<const void> pin = code;
        const auto make = [&](Kind kind) {
            auto work = d->PrepareWork(object, kind, code); CHECK(work); return std::move(work).Value();
        };
        auto business = make(Kind::Business), retry = make(Kind::Cleanup), peer = make(Kind::Cleanup);
        auto reserved = make(Kind::Cleanup), extra = make(Kind::Cleanup);
        auto businessSequence = d->AcceptWork(business); CHECK(businessSequence && d->ClaimWorkCurrent(h.Value(), business));
        CHECK(!d->YieldCleanupWorkCurrent(business, businessSequence.Value()));
        CHECK(d->InspectWork(business).Value().Phase == Phase::Running);
        CHECK(d->FinishWorkCurrent(business, true, businessSequence.Value()));
        CHECK(d->ReserveWorkCapacity(retry) && d->ReserveWorkCapacity(peer) && d->ReserveWorkCapacity(reserved));
        const auto charged = ledger->Snapshot().Global.ChargedBytes;
        auto first = d->AcceptWork(retry); CHECK(first && d->ClaimWorkCurrent(h.Value(), retry));
        CHECK(d->AcceptWork(peer));
        CHECK(!d->YieldCleanupWorkCurrent(retry, first.Value() + 1));
        std::thread foreign([&] { CHECK(!d->YieldCleanupWorkCurrent(retry, first.Value())); }); foreign.join();
        ledger->CloseOrdinaryAdmission();
        CHECK(d->YieldCleanupWorkCurrent(retry, first.Value()));
        auto observed = d->InspectWork(retry); CHECK(observed && observed.Value().Phase == Phase::Prepared &&
            observed.Value().RetryPending && observed.Value().CapacityReserved && observed.Value().Sequence == first.Value());
        CHECK(d->Inspect(h.Value()).Value().Running == 0 && d->Inspect(h.Value()).Value().CleanupPending == 2);
        CHECK(!d->ReserveWorkCapacity(extra) && !d->AcceptWork(extra));
        CHECK(ledger->Snapshot().Global.ChargedBytes == charged && !pin.expired());
        CHECK(d->ClaimWorkCurrent(h.Value(), peer) && d->FinishWorkCurrent(peer, true));
        CHECK(d->RequestClose(h.Value()) && !d->Unregister(h.Value()));
        auto second = d->AcceptWork(retry); CHECK(second && second.Value() > first.Value());
        CHECK(d->ClaimWorkCurrent(h.Value(), retry));
        CHECK(!d->FinishWorkCurrent(retry, true, first.Value()) && !d->FinishWorkCurrent(retry, true));
        CHECK(!d->YieldCleanupWorkCurrent(retry, first.Value()));
        service.WakeFailure = true;
        CHECK(d->YieldCleanupWorkCurrent(retry, second.Value()));
        auto third = d->AcceptWork(retry); CHECK(third && third.Value() > second.Value());
        CHECK(!d->ClaimWorkCurrent(h.Value(), retry));
        service.WakeFailure = false; CHECK(d->ResumeCurrent(h.Value(), Resume(*d, h.Value())));
        CHECK(d->ClaimWorkCurrent(h.Value(), retry));
        CHECK(d->FinishWorkCurrent(retry, true, third.Value()));
        CHECK(!d->YieldCleanupWorkCurrent(retry, third.Value()) && !d->AcceptWork(retry));
        CHECK(d->CancelWork(reserved));
        auto cancelled = d->AcceptWork(extra); CHECK(cancelled && d->ClaimWorkCurrent(h.Value(), extra));
        CHECK(d->CancelWork(extra) && !d->YieldCleanupWorkCurrent(extra, cancelled.Value()));
        CHECK(d->InspectWork(extra).Value().Phase == Phase::Running);
        CHECK(d->FinishWorkCurrent(extra, false, cancelled.Value()));
        CHECK(d->InspectWork(extra).Value().Phase == Phase::Cancelled && !d->AcceptWork(extra));
        code.reset(); object.reset();
        CHECK(pin.expired() && d->Inspect(h.Value()).Value().CleanupPending == 0);
        CHECK(d->Drive(h.Value(), Request()) && d->Unregister(h.Value()) && service.Released);
    }
    CHECK(ledger->Snapshot().Global.ChargedBytes == 0);
    std::cout << "cleanup attempt sequence, retained capacity, closing and final refund passed\n";
}
struct DispatchEvidence {
    std::atomic<unsigned> Runs{0}, Completions{0}, Cancellations{0};
    std::atomic<bool> Entered{false}, Leave{false};
    bool Hold = false;
    bool Fail = false;
    unsigned YieldCount = 0;
    bool HoldYield = false, HoldComplete = false;
    std::atomic<bool> TailEntered{false}, TailLeave{false};
    std::thread::id Owner;
};
struct TestHostDispatch final : LocationDirectory::HostDispatch {
    std::shared_ptr<LocationDirectory> Directory;
    TyeAbiOpaqueHandle Location;
    DispatchEvidence& Evidence;
    TestHostDispatch(std::shared_ptr<LocationDirectory> d, TyeAbiOpaqueHandle h, DispatchEvidence& e)
        : Directory(std::move(d)), Location(h), Evidence(e) {}
    void RequestCancellation() noexcept override {
        CHECK(Directory->Inspect(Location)); // notification never holds directory mutex
        ++Evidence.Cancellations;
    }
    void HoldTail() noexcept {
        Evidence.TailEntered = true;
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!Evidence.TailLeave.load() && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(Evidence.TailLeave);
    }
    bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
        CHECK(std::this_thread::get_id() == Evidence.Owner);
        CHECK(!Directory->Drive(Location, Request()));
        auto forbidden = Directory->DispatchAndWait(ticket, LocationDirectory::WaitMode::InCallbackJoin,
            LocationDirectory::NowNs() + 1000000);
        CHECK(!forbidden && forbidden.GetError().Code() == "location.wait_permissions");
        ++Evidence.Runs; Evidence.Entered = true;
        if (Evidence.Hold) {
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!Evidence.Leave.load() && std::chrono::steady_clock::now() < limit)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(Evidence.Leave);
        }
        if (Evidence.YieldCount) {
            --Evidence.YieldCount;
            const auto observed = Directory->InspectWork(ticket); CHECK(observed);
            CHECK(Directory->YieldCleanupWorkCurrent(ticket, observed.Value().Sequence));
            if (Evidence.HoldYield) HoldTail();
            return false;
        }
        return !Evidence.Fail;
    }
    void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool invoked) noexcept override {
        auto observed = Directory->InspectWork(ticket); CHECK(observed);
        CHECK(observed.Value().Phase != LocationDirectory::WorkState::Running);
        if (invoked) CHECK(!Directory->Drive(Location, Request())); // Host epilogue remains non-reentrant
        if (Evidence.HoldComplete && Evidence.Runs == 1) HoldTail();
        ++Evidence.Completions;
    }
};
static std::shared_ptr<LocationDirectory::WorkTicket> PrepareDispatch(
    const std::shared_ptr<LocationDirectory>& directory, TyeAbiOpaqueHandle location,
    const std::shared_ptr<LocationDirectory::Lease>& object, DispatchEvidence& evidence,
    const LocationDirectory::DispatchDependencies& dependencies = {}) {
    auto ticket = directory->PrepareWork(object, LocationDirectory::WorkKind::Business, std::make_shared<int>(1)); CHECK(ticket);
    CHECK(directory->ReserveWorkCapacity(ticket.Value()));
    auto storage = directory->ReserveHostStorage(sizeof(TestHostDispatch) + 64); CHECK(storage);
    auto dispatch = std::make_shared<TestHostDispatch>(directory, location, evidence);
    CHECK(directory->AttachDispatch(ticket.Value(), dispatch, std::move(storage).Value(), dependencies));
    return std::move(ticket).Value();
}
static void CheckPreparedCancellationPhysicalTail() {
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(madeLedger).Value();
    {
        auto made = LocationDirectory::Create(9768, ledger, 1); CHECK(made);
        auto directory = std::move(made).Value();
        Service service; service.Directory = directory.get();
        auto registered = directory->RegisterCurrent(service.Registration(1), service.Code()); CHECK(registered);
        service.Handle = registered.Value();
        auto object = directory->Acquire(service.Handle, LocationDirectory::LeaseKind::Object); CHECK(object);
        auto invocation = directory->Acquire(service.Handle, LocationDirectory::LeaseKind::Invocation); CHECK(invocation);
        std::atomic<bool> entered{false}, leave{false};
        auto value = std::shared_ptr<int>(new int(7), [&](int* p) {
            CHECK(directory->Inspect(service.Handle)); // original pin return stays outside the queue mutex
            entered = true;
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!leave && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
            CHECK(leave); delete p;
        });
        auto prepared = directory->PrepareWork(object.Value(), LocationDirectory::WorkKind::Business,
            std::make_shared<int>(1), value, invocation.Value()); CHECK(prepared);
        auto ticket = std::move(prepared).Value(); value.reset(); invocation.Value().reset();
        DispatchEvidence evidence; evidence.Owner = std::this_thread::get_id();
        auto storage = directory->ReserveHostStorage(sizeof(TestHostDispatch) + 64); CHECK(storage);
        CHECK(directory->ReserveWorkCapacity(ticket) && directory->AttachDispatch(ticket,
            std::make_shared<TestHostDispatch>(directory, service.Handle, evidence), std::move(storage).Value()));
        std::thread cancel([&] { CHECK(directory->CancelWork(ticket)); });
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!entered && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
        const bool observed = entered.load();
        auto during = directory->InspectWork(ticket); CHECK(during);
        leave = true; cancel.join();
        const auto after = directory->InspectWork(ticket); CHECK(after);
        std::cout << "Prepared cancellation physical tail: pending=" << during.Value().DispatchPending << '\n';
        CHECK(observed && during.Value().Phase == LocationDirectory::WorkState::Cancelled &&
            during.Value().DispatchPending && !after.Value().DispatchPending && evidence.Completions == 1 && !evidence.Runs);
        ticket.reset(); object.Value().reset();
        CHECK(directory->RequestClose(service.Handle) && directory->Drive(service.Handle, Request()) &&
            directory->Unregister(service.Handle));
    }
    CHECK(ledger->Snapshot().Global.ChargedBytes == 0);
}

static void CheckHostDispatch() {
    CheckPreparedCancellationPhysicalTail();
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(madeLedger).Value();
    {
        auto made = LocationDirectory::Create(9760, ledger, 2); CHECK(made);
        auto directory = std::move(made).Value();
        const auto firstTransaction = directory->AllocateTransactionIdentity();
        const auto secondTransaction = directory->AllocateTransactionIdentity();
        CHECK(firstTransaction && secondTransaction);
        CHECK(firstTransaction.Value().Valid() && secondTransaction.Value().Valid());
        CHECK(firstTransaction.Value().Owner == secondTransaction.Value().Owner);
        CHECK(firstTransaction.Value().Id != secondTransaction.Value().Id);
        Service service; service.Directory = directory.get();
        auto registered = directory->RegisterCurrent(service.Registration(1), service.Code()); CHECK(registered);
        service.Handle = registered.Value();
        auto acquired = directory->Acquire(service.Handle, LocationDirectory::LeaseKind::Object); CHECK(acquired);
        auto object = std::move(acquired).Value();
        for (unsigned mode = 0; mode != 4; ++mode) {
            DispatchEvidence evidence; evidence.Owner = std::this_thread::get_id(); evidence.Hold = mode == 2;
            auto ticket = PrepareDispatch(directory, service.Handle, object, evidence);
            if (mode == 3) service.WakeFailure = true;
            std::thread producer([&] { CHECK(directory->AcceptWork(ticket)); CHECK(!directory->AcceptWork(ticket)); });
            producer.join();
            if (mode == 1) { std::thread cancel([&] { CHECK(directory->CancelWork(ticket)); }); cancel.join(); }
            if (mode == 3) { service.WakeFailure = false; CHECK(directory->ResumeCurrent(service.Handle, Resume(*directory, service.Handle))); }
            std::thread cancelRunning;
            if (mode == 2) cancelRunning = std::thread([&] {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!evidence.Entered.load() && std::chrono::steady_clock::now() < until)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(evidence.Entered && directory->CancelWork(ticket));
                auto running = directory->InspectWork(ticket); CHECK(running && running.Value().Phase == LocationDirectory::WorkState::Running);
                CHECK(!evidence.Completions); evidence.Leave = true;
            });
            CHECK(directory->Drive(service.Handle, Request()));
            if (cancelRunning.joinable()) cancelRunning.join();
            auto observed = directory->InspectWork(ticket); CHECK(observed && !observed.Value().DispatchPending);
            CHECK(evidence.Completions == 1 && evidence.Runs == (mode == 0 || mode == 2 ? 1u : 0u));
            CHECK(observed.Value().Phase == (mode == 0 ? LocationDirectory::WorkState::Completed : LocationDirectory::WorkState::Cancelled));
        }
        // A precise retirement caller must not poll or help the earlier FIFO
        // work. Top-level service may later drain both through the same path.
        {
            DispatchEvidence firstEvidence, secondEvidence;
            firstEvidence.Owner = secondEvidence.Owner = std::this_thread::get_id();
            auto firstTicket = PrepareDispatch(directory, service.Handle, object, firstEvidence);
            auto secondTicket = PrepareDispatch(directory, service.Handle, object, secondEvidence);
            CHECK(directory->AcceptWork(firstTicket) && directory->AcceptWork(secondTicket));
            const auto events = service.Events;
            auto blocked = directory->DispatchWorkCurrent(secondTicket);
            CHECK(!blocked && blocked.GetError().Code() == "location.work_not_next");
            CHECK(service.Events == events && !firstEvidence.Runs && !secondEvidence.Runs);
            CHECK(directory->Drive(service.Handle, Request()));
            CHECK(firstEvidence.Runs == 1 && secondEvidence.Runs == 1);
        }
        for (bool cancel : {false, true}) {
            // A manager consuming the owned result may retain the payload after
            // the directory drops its reference. Its allocation stays charged.
            DispatchEvidence evidence; evidence.Owner = std::this_thread::get_id();
            auto prepared = directory->PrepareWork(object, LocationDirectory::WorkKind::Business, std::make_shared<int>(1)); CHECK(prepared);
            auto ticket = std::move(prepared).Value();
            auto held = std::make_shared<TestHostDispatch>(directory, service.Handle, evidence);
            constexpr auto bytes = sizeof(TestHostDispatch) + 64;
            auto storage = directory->ReserveHostStorage(bytes); CHECK(storage);
            CHECK(directory->AttachDispatch(ticket, held, std::move(storage).Value()));
            CHECK(directory->AcceptWork(ticket));
            if (cancel) CHECK(directory->CancelWork(ticket));
            else CHECK(directory->DispatchWorkCurrent(ticket));
            CHECK(!directory->InspectWork(ticket).Value().DispatchPending && evidence.Completions == 1);
            CHECK(evidence.Cancellations == (cancel ? 1u : 0u));
            const auto charged = ledger->Snapshot().Global.ChargedBytes;
            held.reset();
            CHECK(ledger->Snapshot().Global.ChargedBytes == charged - bytes);
        }
        {
            DispatchEvidence evidence; evidence.Owner = std::this_thread::get_id(); evidence.YieldCount = 1;
            auto prepared = directory->PrepareWork(object, LocationDirectory::WorkKind::Cleanup, std::make_shared<int>(1)); CHECK(prepared);
            auto ticket = std::move(prepared).Value();
            CHECK(directory->ReserveWorkCapacity(ticket));
            auto storage = directory->ReserveHostStorage(sizeof(TestHostDispatch) + 64); CHECK(storage);
            CHECK(directory->AttachDispatch(ticket, std::make_shared<TestHostDispatch>(directory, service.Handle, evidence), std::move(storage).Value()));
            auto first = directory->DispatchAndWait(ticket, LocationDirectory::WaitMode::TopLevel, LocationDirectory::NowNs() + 100000000);
            CHECK(!first && first.GetError().Code() == "location.dispatch_retry_pending");
            auto yielded = directory->InspectWork(ticket); CHECK(yielded);
            CHECK(yielded.Value().RetryPending && yielded.Value().CapacityReserved && !yielded.Value().DispatchPending);
            CHECK(evidence.Runs == 1 && evidence.Completions == 1);
            ledger->CloseOrdinaryAdmission();
            auto accepted = directory->AcceptWork(ticket); CHECK(accepted && accepted.Value() != yielded.Value().Sequence);
            CHECK(directory->InspectWork(ticket).Value().DispatchPending);
            CHECK(directory->DispatchWorkCurrent(ticket));
            auto done = directory->InspectWork(ticket); CHECK(done);
            CHECK(done.Value().Phase == LocationDirectory::WorkState::Completed && !done.Value().DispatchPending);
            CHECK(evidence.Runs == 2 && evidence.Completions == 2);
            ledger->OpenOrdinaryAdmission();
        }
        for (unsigned mode = 0; mode != 3; ++mode) {
            DispatchEvidence evidence; evidence.Owner = std::this_thread::get_id(); evidence.YieldCount = 1;
            evidence.HoldYield = mode != 2; evidence.HoldComplete = mode == 2;
            auto prepared = directory->PrepareWork(object, LocationDirectory::WorkKind::Cleanup, std::make_shared<int>(1)); CHECK(prepared);
            auto ticket = std::move(prepared).Value();
            CHECK(directory->ReserveWorkCapacity(ticket));
            auto storage = directory->ReserveHostStorage(sizeof(TestHostDispatch) + 64); CHECK(storage);
            CHECK(directory->AttachDispatch(ticket, std::make_shared<TestHostDispatch>(directory, service.Handle, evidence), std::move(storage).Value()));
            auto accepted = directory->AcceptWork(ticket); CHECK(accepted);
            std::thread observer([&] {
                const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!evidence.TailEntered.load() && std::chrono::steady_clock::now() < limit)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(evidence.TailEntered);
                const auto charged = ledger->Snapshot().Global.ChargedBytes;
                auto again = directory->AcceptWork(ticket);
                CHECK(!again && again.GetError().Code() == "location.work_attempt_pending");
                CHECK(directory->InspectWork(ticket).Value().Sequence == accepted.Value());
                if (mode) {
                    CHECK(directory->CancelWork(ticket));
                    CHECK(evidence.Cancellations == 1);
                    CHECK(evidence.Completions == 0);
                    CHECK(directory->InspectWork(ticket).Value().Phase == LocationDirectory::WorkState::Prepared);
                    CHECK(ledger->Snapshot().Global.ChargedBytes == charged);
                }
                CHECK(directory->InspectWork(ticket).Value().DispatchPending);
                evidence.TailLeave = true;
            });
            CHECK(directory->DispatchWorkCurrent(ticket)); observer.join();
            CHECK(evidence.Runs == 1 && evidence.Completions == 1);
            CHECK(!directory->InspectWork(ticket).Value().DispatchPending);
            if (!mode) {
                CHECK(directory->AcceptWork(ticket));
                CHECK(directory->DispatchWorkCurrent(ticket));
                CHECK(evidence.Runs == 2 && evidence.Completions == 2);
            } else {
                CHECK(directory->InspectWork(ticket).Value().Phase == LocationDirectory::WorkState::Cancelled);
                CHECK(!directory->AcceptWork(ticket));
                DispatchEvidence next; next.Owner = evidence.Owner;
                auto independent = PrepareDispatch(directory, service.Handle, object, next);
                CHECK(directory->AcceptWork(independent) && directory->DispatchWorkCurrent(independent));
                CHECK(next.Runs == 1 && next.Completions == 1);
            }
        }
        {
            DispatchEvidence evidence; evidence.Owner = std::this_thread::get_id();
            auto ticket = PrepareDispatch(directory, service.Handle, object, evidence);
            auto denied = directory->DispatchAndWait(ticket, LocationDirectory::WaitMode::HostTransactionWait,
                LocationDirectory::NowNs() + 100000000);
            CHECK(!denied && denied.GetError().Code() == "location.wait_dependencies_required");
            CHECK(directory->InspectWork(ticket).Value().Sequence == 0);
            CHECK(directory->CancelWork(ticket));
        }
        {
            // The same exact owner is legal when the target has no unfinished
            // predecessor. A predecessor queued behind it would create a FIFO
            // cycle; reject before assigning the target an admission sequence.
            DispatchEvidence beforeEvidence, afterEvidence;
            beforeEvidence.Owner = afterEvidence.Owner = std::this_thread::get_id();
            auto before = PrepareDispatch(directory, service.Handle, object, beforeEvidence);
            auto after = PrepareDispatch(directory, service.Handle, object, afterEvidence,
                {{9760, 7, 1}, std::span{&object, 1}, std::span{&before, 1}});
            CHECK(directory->AcceptWork(after));
            auto premature = directory->DispatchWorkCurrent(after);
            CHECK(!premature && premature.GetError().Code() == "location.work_prerequisite_pending");
            // Before cannot be waited behind its own dependent already in FIFO.
            auto cycle = directory->DispatchAndWait(before, LocationDirectory::WaitMode::TopLevel,
                LocationDirectory::NowNs() + 100000000);
            CHECK(!cycle && cycle.GetError().Code() == "location.wait_cycle");
            CHECK(directory->InspectWork(before).Value().Sequence == 0);
            CHECK(directory->CancelWork(after) && directory->CancelWork(before));
            auto independent = PrepareDispatch(directory, service.Handle, object, beforeEvidence,
                {{9760, 8, 1}, std::span{&object, 1}, {}});
            CHECK(directory->DispatchAndWait(independent, LocationDirectory::WaitMode::HostTransactionWait,
                LocationDirectory::NowNs() + 100000000));
            CHECK(beforeEvidence.Runs == 1 && !afterEvidence.Runs);
        }
        for (bool cancel : {false, true}) {
            // Dependents are already admitted when their predecessor fails.
            // Their callbacks must never run. This directory-only case omits
            // owner cancellation to prove local FIFO terminal handling; the
            // transaction owner still owes cancellation and full rollback.
            DispatchEvidence beforeEvidence, afterEvidence, leafEvidence, independentEvidence;
            beforeEvidence.Owner = afterEvidence.Owner = leafEvidence.Owner = independentEvidence.Owner = std::this_thread::get_id();
            beforeEvidence.Fail = !cancel;
            auto before = PrepareDispatch(directory, service.Handle, object, beforeEvidence);
            auto after = PrepareDispatch(directory, service.Handle, object, afterEvidence,
                {secondTransaction.Value(), std::span{&object, 1}, std::span{&before, 1}});
            auto leaf = PrepareDispatch(directory, service.Handle, object, leafEvidence,
                {secondTransaction.Value(), std::span{&object, 1}, std::span{&after, 1}});
            auto independent = PrepareDispatch(directory, service.Handle, object, independentEvidence);
            CHECK(directory->AcceptWork(before) && directory->AcceptWork(after) &&
                directory->AcceptWork(leaf) && directory->AcceptWork(independent));
            if (cancel) CHECK(directory->CancelWork(before));
            auto drive = Request(); drive.MaxCallbacks = 4;
            const auto report = directory->Drive(service.Handle, drive); CHECK(report);
            CHECK(report.Value().Callbacks == (cancel ? 1u : 2u));
            CHECK(directory->InspectWork(before).Value().Phase == (cancel ?
                LocationDirectory::WorkState::Cancelled : LocationDirectory::WorkState::Failed));
            for (const auto& ticket : {after, leaf}) {
                const auto observed = directory->InspectWork(ticket); CHECK(observed);
                CHECK(observed.Value().Phase == LocationDirectory::WorkState::Cancelled &&
                    !observed.Value().DispatchPending && !observed.Value().CapacityReserved);
            }
            CHECK(beforeEvidence.Runs == (cancel ? 0u : 1u) && beforeEvidence.Completions == 1);
            CHECK(!afterEvidence.Runs && afterEvidence.Completions == 1 && !leafEvidence.Runs && leafEvidence.Completions == 1);
            CHECK(independentEvidence.Runs == 1 && independentEvidence.Completions == 1);
        }
        {
            // Logical failure is insufficient while the remote completion
            // epilogue still owns the original frame.
            DispatchEvidence beforeEvidence, afterEvidence, independentEvidence;
            beforeEvidence.Fail = true; beforeEvidence.HoldComplete = true;
            afterEvidence.Owner = independentEvidence.Owner = std::this_thread::get_id();
            std::promise<std::shared_ptr<LocationDirectory::WorkTicket>> published;
            std::atomic<bool> admitted{false};
            std::thread owner([&] {
                Service remote; remote.Directory = directory.get();
                auto registeredRemote = directory->RegisterCurrent(remote.Registration(3), remote.Code()); CHECK(registeredRemote);
                remote.Handle = registeredRemote.Value(); beforeEvidence.Owner = std::this_thread::get_id();
                auto lease = directory->Acquire(remote.Handle, LocationDirectory::LeaseKind::Object); CHECK(lease);
                auto before = PrepareDispatch(directory, remote.Handle, lease.Value(), beforeEvidence);
                published.set_value(before);
                const auto deadline = LocationDirectory::NowNs() + 2000000000;
                while (!admitted && LocationDirectory::NowNs() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(admitted && directory->DispatchWorkCurrent(before));
                before.reset(); lease.Value().reset();
                CHECK(directory->RequestClose(remote.Handle));
                CHECK(directory->Drive(remote.Handle, Request()) && directory->Unregister(remote.Handle));
            });
            auto before = published.get_future().get();
            auto after = PrepareDispatch(directory, service.Handle, object, afterEvidence,
                {secondTransaction.Value(), std::span{&object, 1}, std::span{&before, 1}});
            auto independent = PrepareDispatch(directory, service.Handle, object, independentEvidence);
            CHECK(directory->AcceptWork(before) && directory->AcceptWork(after) && directory->AcceptWork(independent));
            admitted = true;
            const auto deadline = LocationDirectory::NowNs() + 2000000000;
            while (!beforeEvidence.TailEntered && LocationDirectory::NowNs() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(beforeEvidence.TailEntered);
            CHECK(directory->InspectWork(before).Value().Phase == LocationDirectory::WorkState::Failed);
            CHECK(directory->InspectWork(before).Value().DispatchPending);
            auto pending = directory->DispatchWorkCurrent(after);
            CHECK(!pending && pending.GetError().Code() == "location.work_prerequisite_pending");
            CHECK(!afterEvidence.Runs && !afterEvidence.Completions && !independentEvidence.Runs);
            beforeEvidence.TailLeave = true; owner.join();
            auto cancelled = directory->DispatchWorkCurrent(after);
            CHECK(!cancelled && cancelled.GetError().Code() == "location.work_prerequisite_failed");
            CHECK(!afterEvidence.Runs && afterEvidence.Completions == 1);
            CHECK(directory->DispatchWorkCurrent(independent));
            CHECK(independentEvidence.Runs == 1 && independentEvidence.Completions == 1);
        }
        {
            // Terminal tickets can retain strong predecessor edges. Cancelling
            // B does not permit a later A->B attachment to close B->A's cycle.
            DispatchEvidence aEvidence, bEvidence;
            aEvidence.Owner = bEvidence.Owner = std::this_thread::get_id();
            auto prepared = directory->PrepareWork(object, LocationDirectory::WorkKind::Business, std::make_shared<int>(1)); CHECK(prepared);
            auto a = std::move(prepared).Value();
            auto b = PrepareDispatch(directory, service.Handle, object, bEvidence,
                {secondTransaction.Value(), std::span{&object, 1}, std::span{&a, 1}});
            CHECK(directory->CancelWork(b));
            auto budget = directory->ReserveHostStorage(sizeof(TestHostDispatch) + 64); CHECK(budget);
            auto attached = directory->AttachDispatch(a, std::make_shared<TestHostDispatch>(directory, service.Handle, aEvidence),
                std::move(budget).Value(), {secondTransaction.Value(), std::span{&object, 1}, std::span{&b, 1}});
            CHECK(!attached && attached.GetError().Code() == "location.dispatch_dependency_cycle");
            CHECK(!aEvidence.Runs && !aEvidence.Completions && !bEvidence.Runs && bEvidence.Completions == 1);
            CHECK(directory->CancelWork(a));
        }
        {
            // The ownership cycle guard stays bounded even for long successful
            // preparation histories: completed tickets actually release edges.
            DispatchEvidence evidence; evidence.Owner = std::this_thread::get_id();
            std::shared_ptr<LocationDirectory::WorkTicket> previous;
            for (unsigned step = 0; step != 80; ++step) {
                auto ticket = PrepareDispatch(directory, service.Handle, object, evidence,
                    {secondTransaction.Value(), std::span{&object, 1}, previous ? std::span(&previous, 1) :
                        std::span<const std::shared_ptr<LocationDirectory::WorkTicket>>{}});
                std::weak_ptr<LocationDirectory::WorkTicket> old = previous;
                CHECK(directory->AcceptWork(ticket) && directory->DispatchWorkCurrent(ticket));
                previous.reset(); CHECK(old.expired());
                previous = std::move(ticket);
            }
            CHECK(evidence.Runs == 80 && evidence.Completions == 80);
        }
        // Real two-owner wait cycle: install A->B before B attempts B->A.
        auto independentObject = directory->Acquire(service.Handle, LocationDirectory::LeaseKind::Object); CHECK(independentObject);
        DispatchEvidence independentEvidence; independentEvidence.Owner = std::this_thread::get_id();
        auto independentWork = PrepareDispatch(directory, service.Handle, independentObject.Value(), independentEvidence);
        CHECK(directory->AcceptWork(independentWork));
        std::promise<void> ready;
        std::promise<std::shared_ptr<LocationDirectory::WorkTicket>> forward;
        std::atomic<bool> cycleChecked{false}, forwardFinished{false}, reverseFinished{false};
        DispatchEvidence first, rejected, reverse;
        std::thread other([&] {
            Service remote; remote.Directory = directory.get();
            auto registeredRemote = directory->RegisterCurrent(remote.Registration(2), remote.Code()); CHECK(registeredRemote);
            remote.Handle = registeredRemote.Value();
            auto lease = directory->Acquire(remote.Handle, LocationDirectory::LeaseKind::Object); CHECK(lease);
            first.Owner = std::this_thread::get_id(); rejected.Owner = service.Owner; reverse.Owner = service.Owner;
            auto incoming = PrepareDispatch(directory, remote.Handle, lease.Value(), first, {{9760, 1, 1}, std::span{&object, 1}, {}});
            forward.set_value(incoming); ready.set_value();
            auto reverseRejected = PrepareDispatch(directory, service.Handle, object, rejected, {{9760, 2, 1}, std::span{&lease.Value(), 1}, {}});
            const auto deadline = LocationDirectory::NowNs() + 2000000000;
            while (directory->InspectWork(incoming).Value().Phase == LocationDirectory::WorkState::Prepared && LocationDirectory::NowNs() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            auto cycle = directory->DispatchAndWait(reverseRejected, LocationDirectory::WaitMode::HostTransactionWait, deadline);
            CHECK(!cycle && cycle.GetError().Code() == "location.wait_cycle");
            CHECK(directory->InspectWork(reverseRejected).Value().Sequence == 0 && !rejected.Runs);
            CHECK(directory->CancelWork(reverseRejected)); cycleChecked = true;
            CHECK(directory->Drive(remote.Handle, Request()));
            while (!forwardFinished.load() && LocationDirectory::NowNs() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(forwardFinished);
            auto back = PrepareDispatch(directory, service.Handle, object, reverse, {{9760, 2, 1}, std::span{&lease.Value(), 1}, {}});
            CHECK(directory->DispatchAndWait(back, LocationDirectory::WaitMode::HostTransactionWait, deadline));
            reverseFinished = true;
            incoming.reset(); reverseRejected.reset(); back.reset(); lease.Value().reset();
            CHECK(directory->RequestClose(remote.Handle)); CHECK(directory->Drive(remote.Handle, Request()));
            CHECK(directory->Unregister(remote.Handle));
        });
        ready.get_future().get();
        auto incoming = forward.get_future().get();
        CHECK(directory->DispatchAndWait(incoming, LocationDirectory::WaitMode::HostTransactionWait, LocationDirectory::NowNs() + 2000000000));
        CHECK(cycleChecked && first.Runs == 1 && first.Completions == 1 && !rejected.Runs);
        CHECK(independentEvidence.Runs == 1 && independentEvidence.Completions == 1);
        independentWork.reset(); independentObject.Value().reset();
        forwardFinished = true;
        const auto deadline = LocationDirectory::NowNs() + 2000000000;
        while (!reverseFinished.load() && LocationDirectory::NowNs() < deadline) {
            directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(reverseFinished); incoming.reset(); other.join();
        CHECK(reverse.Runs == 1 && reverse.Completions == 1);
        object.reset();
        CHECK(directory->RequestClose(service.Handle)); CHECK(directory->Drive(service.Handle, Request()));
        CHECK(directory->Unregister(service.Handle));
    }
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
}
static void CheckReadyQueueIndexes() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(created);
    std::shared_ptr<BudgetLedger> ledger(std::move(created).Value());
    auto made = LocationDirectory::Create(99881, ledger, 1); CHECK(made);
    auto directory = std::move(made).Value();
    Service service; service.Directory = directory.get();
    auto registration = service.Registration(99881);
    registration.QueueEntries = 257; registration.CleanupEntries = 1; registration.QueueBytes = 257 * 32;
    auto registered = directory->RegisterCurrent(registration, service.Code()); CHECK(registered);
    service.Handle = registered.Value();
    auto object = directory->Acquire(service.Handle, LocationDirectory::LeaseKind::Object); CHECK(object);
    auto code = std::make_shared<int>(1);
    for (unsigned round = 0; round < 6; ++round) {
        std::vector<std::shared_ptr<LocationDirectory::WorkTicket>> original, replacement;
        for (unsigned index = 0; index < 256; ++index) {
            auto prepared = directory->PrepareWork(object.Value(), LocationDirectory::WorkKind::Business, code); CHECK(prepared);
            original.push_back(std::move(prepared).Value()); CHECK(directory->AcceptWork(original.back()));
        }
        for (unsigned index = 0; index < original.size(); index += 3) CHECK(directory->CancelWork(original[index]));
        // New sequences fill physical holes at the head/middle/tail of the cell
        // array, but must stay behind every older surviving Accepted ticket.
        for (unsigned index = 0; index < original.size(); index += 3) {
            auto prepared = directory->PrepareWork(object.Value(), LocationDirectory::WorkKind::Business, code); CHECK(prepared);
            replacement.push_back(std::move(prepared).Value()); CHECK(directory->AcceptWork(replacement.back()));
        }
        CHECK(!directory->ClaimWorkCurrent(service.Handle, replacement.back()));
        for (unsigned index = 0; index < original.size(); ++index) {
            if (index % 3 == 0) continue;
            auto claimed = directory->ClaimWorkCurrent(service.Handle); CHECK(claimed && claimed.Value() == original[index]);
            CHECK(directory->FinishWorkCurrent(claimed.Value(), true));
            CHECK(!directory->FinishWorkCurrent(claimed.Value(), true));
        }
        for (const auto& ticket : replacement) {
            auto claimed = directory->ClaimWorkCurrent(service.Handle, ticket); CHECK(claimed && claimed.Value() == ticket);
            CHECK(directory->FinishWorkCurrent(ticket, true));
        }
        CHECK(!directory->ClaimWorkCurrent(service.Handle));
        const auto health = directory->Inspect(service.Handle); CHECK(health);
        CHECK(health.Value().Queued == 0 && health.Value().Running == 0);
    }
    object.Value().reset();
    CHECK(directory->RequestClose(service.Handle) && directory->Drive(service.Handle, Request()) &&
          directory->Unregister(service.Handle));
}

static void CheckProgressDeadlines() {
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger(std::move(madeLedger).Value());
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    for (const auto maximum : {static_cast<std::uint64_t>(INT64_MAX), UINT64_MAX}) {
        for (const auto deadline : {static_cast<std::uint64_t>(INT64_MAX), UINT64_MAX}) {
            auto made = LocationDirectory::Create(9060, ledger, 1); CHECK(made);
            auto directory = std::move(made).Value();
            Service service; service.Directory = directory.get();
            auto registration = service.Registration(9060); registration.MaxIdleSliceNs = maximum;
            auto registered = directory->RegisterCurrent(registration, service.Code()); CHECK(registered);
            service.Handle = registered.Value();
            const auto observed = directory->Inspect(service.Handle).Value().ProgressRevision;
            const auto charge = ledger->Snapshot().Global.ChargedBytes;
            // A predicate already satisfied must not overflow while evaluating
            // the wait arguments, and observing progress cannot pump events.
            auto ready = directory->WaitForProgress(service.Handle, 0, deadline);
            CHECK(ready && ready.Value() == observed && service.Events == 0);
            std::thread signal([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                auto lease = directory->Acquire(service.Handle, LocationDirectory::LeaseKind::Plan);
                CHECK(lease);
            });
            auto waited = directory->WaitForProgress(service.Handle, observed, deadline);
            signal.join();
            CHECK(waited && waited.Value() != observed && service.Events == 0);
            CHECK(ledger->Snapshot().Global.ChargedBytes == charge);
            CHECK(!directory->WaitForProgress(service.Handle, waited.Value(), LocationDirectory::NowNs()));
            CHECK(directory->RequestClose(service.Handle) && directory->Drive(service.Handle, Request()) &&
                directory->Unregister(service.Handle));
            CHECK(!directory->WaitForProgress(service.Handle, 0, deadline));
            directory.reset();
            CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
        }
    }
    // The registration's finite slice still caps a much later caller deadline.
    auto made = LocationDirectory::Create(9061, ledger, 1); CHECK(made);
    auto directory = std::move(made).Value();
    Service service; service.Directory = directory.get();
    auto registration = service.Registration(9061); registration.MaxIdleSliceNs = 1;
    auto registered = directory->RegisterCurrent(registration, service.Code()); CHECK(registered);
    service.Handle = registered.Value();
    const auto observed = directory->Inspect(service.Handle).Value().ProgressRevision;
    auto capped = directory->WaitForProgress(service.Handle, observed, UINT64_MAX);
    CHECK(capped && capped.Value() == observed && service.Events == 0);
    CHECK(directory->RequestClose(service.Handle) && directory->Drive(service.Handle, Request()) &&
        directory->Unregister(service.Handle));
    directory.reset();
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
    std::cout << "location absolute wait deadlines preserve progress, slice cap and final refund\n";
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "wait-deadline") { CheckProgressDeadlines(); return 0; }
    if (argc == 2 && std::string_view(argv[1]) == "work-tickets") { CheckWorkTickets(); CheckCleanupAttempts(); CheckHostDispatch(); CheckReadyQueueIndexes(); return 0; }
    if (argc == 2 && std::string_view(argv[1]) == "abandoned-owner") { CheckAbandonedOwner(false); return 0; }
    if (argc == 2 && std::string_view(argv[1]) == "abandoned-exited-owner") { CheckAbandonedOwner(true); return 0; }
    CheckIdentities();
    CheckProgressDeadlines();
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(created);
    std::shared_ptr<BudgetLedger> ledger(std::move(created).Value());
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    FaultStorage::CreateFails = true;
    CHECK(!LocationDirectory::Create(9000, ledger, 2, &FaultStorage::Table));
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
    FaultStorage::CreateFails = false;
    {
        auto faultResult = LocationDirectory::Create(9000, ledger, 2, &FaultStorage::Table); CHECK(faultResult);
        auto faultDirectory = std::move(faultResult).Value();
        const auto before = ledger->Snapshot().Global.ChargedBytes;
        Service untouched;
        FaultStorage::WriteFails = true;
        CHECK(!faultDirectory->RegisterCurrent(untouched.Registration(60), std::make_shared<int>(1)));
        CHECK(!untouched.Released && ledger->Snapshot().Global.ChargedBytes == before && !FaultStorage::Value);
        FaultStorage::WriteFails = false;
    }
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
    auto result = LocationDirectory::Create(9001, ledger, 2); CHECK(result);
    auto directory = std::move(result).Value();
    Service first; first.Directory = directory.get();
    auto registered = directory->RegisterCurrent(first.Registration(10), first.Code()); CHECK(registered);
    first.Handle = registered.Value();
    CHECK(ledger->Snapshot().Global.ChargedBytes > baseline);
    auto stableCharge = ledger->Snapshot().Global.ChargedBytes;
    auto callerOwnedCode = std::make_shared<int>(1);
    CHECK(!directory->RegisterCurrent(first.Registration(11), callerOwnedCode));
    CHECK(!first.Released && ledger->Snapshot().Global.ChargedBytes == stableCharge);
    ledger->CloseOrdinaryAdmission();
    CHECK(!directory->Acquire(first.Handle, LocationDirectory::LeaseKind::Object));
    CHECK(!directory->RegisterCurrent(first.Registration(12), callerOwnedCode));
    CHECK(!first.Released && ledger->Snapshot().Global.ChargedBytes == stableCharge);
    ledger->OpenOrdinaryAdmission();
    auto lease = directory->Acquire(first.Handle, LocationDirectory::LeaseKind::Object); CHECK(lease);
    CHECK(directory->Drive(first.Handle, Request()));
    std::thread second([&] {
        CHECK(!directory->Drive(first.Handle, Request()));
        CHECK(!directory->Unregister(first.Handle));
        Service own; own.Directory = directory.get();
        auto reg = directory->RegisterCurrent(own.Registration(20), own.Code()); CHECK(reg); own.Handle = reg.Value();
        CHECK(directory->Drive(own.Handle, Request()));
        CHECK(directory->RequestClose(own.Handle)); CHECK(directory->Drive(own.Handle, Request()));
        CHECK(directory->Unregister(own.Handle)); CHECK(own.Released && !own.CodeAlive);
    }); second.join();
    first.WakeFailure = true;
    CHECK(!directory->Wake(first.Handle));
    CHECK(!directory->Acquire(first.Handle, LocationDirectory::LeaseKind::Plan));
    first.WakeFailure = false;
    first.FailDuringProbe = true;
    auto recovery = Resume(*directory, first.Handle);
    CHECK(!directory->ResumeCurrent(first.Handle, recovery)); // new failure during Probe
    first.FailDuringProbe = false;
    CHECK(directory->ResumeCurrent(first.Handle, Resume(*directory, first.Handle)));
    CHECK(directory->RequestClose(first.Handle));
    CHECK(directory->Drive(first.Handle, Request())); CHECK(first.Stops == 0); // object pin still live
    lease.Value().reset();
    CHECK(directory->Drive(first.Handle, Request())); CHECK(first.Stops == 1);
    {
        std::lock_guard lock(first.Mutex); first.HoldWake = true;
    }
    std::thread waker([&] { CHECK(directory->Wake(first.Handle)); });
    bool wakeObserved;
    {
        std::unique_lock lock(first.Mutex);
        wakeObserved = first.Condition.wait_for(lock, std::chrono::seconds(2), [&] { return first.WakeEntered; });
    }
    auto refused = directory->Unregister(first.Handle);
    {
        std::lock_guard lock(first.Mutex); first.ReleaseWake = true; first.Condition.notify_all();
    }
    waker.join();
    CHECK(wakeObserved && !refused && !first.Released && first.CodeAlive);
    CHECK(directory->Unregister(first.Handle)); CHECK(first.Released && !first.CodeAlive);
    CHECK(!directory->Inspect(first.Handle));
    Service replacement; replacement.Directory = directory.get();
    auto next = directory->RegisterCurrent(replacement.Registration(10), replacement.Code()); CHECK(next);
    replacement.Handle = next.Value();
    CHECK(replacement.Handle.Index == first.Handle.Index && replacement.Handle.Generation != first.Handle.Generation);
    CHECK(directory->RequestClose(replacement.Handle));
    replacement.WakeFailure = true; CHECK(!directory->Wake(replacement.Handle)); replacement.WakeFailure = false;
    CHECK(directory->ResumeCurrent(replacement.Handle, Resume(*directory, replacement.Handle)));
    CHECK(!directory->Acquire(replacement.Handle, LocationDirectory::LeaseKind::Invocation)); // Closing never reopens
    std::weak_ptr<LocationDirectory> retained = directory;
    directory.reset();
    CHECK(!retained.expired() && replacement.CodeAlive); // registration keeps its own cleanup owner alive
    directory = retained.lock();
    CHECK(directory->Drive(replacement.Handle, Request())); CHECK(directory->Unregister(replacement.Handle));
    directory.reset();
    CHECK(retained.expired());
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
    std::cout << "location owner, budget, recovery and in-flight release passed\n";
}
