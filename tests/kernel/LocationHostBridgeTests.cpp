#include <Executor/include/coreOnly/tye/execution/LocationHostAdapter.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include "../fixtures/LocationBridgeFixture.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <thread>
#include <stdexcept>
#include <system_error>
#include <string_view>
#include <atomic>
#include <utility>
using namespace tye;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::abort(); } } while (0)
namespace {
LocationBridgeEvidence Evidence;
bool FailFactory = false;
using SyncPoint = detail::LocationSynchronizationPoint;
thread_local bool FaultArmed = false;
SyncPoint FaultPoint{};
std::atomic<unsigned> FaultCalls{0};
void ObserveSynchronization(SyncPoint point, const void*) {
    if (point != FaultPoint || !std::exchange(FaultArmed, false)) return;
    const auto calls = FaultCalls.fetch_add(1) + 1;
    std::fprintf(stderr, "original Location synchronization probe point=%u calls=%u\n", unsigned(point), calls);
    throw std::system_error(std::make_error_code(std::errc::io_error), "test original Location synchronization failure");
}
// Instantiated and destroyed in this resident executable, not in either DSO.
struct JointOwner {
    std::shared_ptr<const void> Code;
    BudgetReservation Budget;
    std::shared_ptr<void> Storage;
    JointOwner(std::shared_ptr<const void> code, BudgetReservation budget, std::shared_ptr<void> storage)
        : Code(std::move(code)), Budget(std::move(budget)), Storage(std::move(storage)) {}
    ~JointOwner() { Storage.reset(); ++Evidence.StorageDestroyed; CHECK(!Evidence.HostUnloads); }
};
std::shared_ptr<void> Retain(std::shared_ptr<void> storage, std::shared_ptr<const void> code, BudgetReservation budget) {
    if (FailFactory) throw std::runtime_error("controlled resident owner allocation failure");
    return std::make_shared<JointOwner>(std::move(code), std::move(budget), std::move(storage));
}
const HostCodeOwnerFactory Factory{sizeof(JointOwner), Retain};
template<class F> F Symbol(NativeLibrary& lib, const char* name) {
    auto r = lib.FindSymbol(name); CHECK(r); auto address = r.Value();
    F f; static_assert(sizeof(f) == sizeof(address)); std::memcpy(&f, &address, sizeof(f)); return f;
}
uint64_t Now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
uint32_t TYE_ABI_CALL UnapprovedProbe(void*, uint64_t, uint64_t, uint64_t*, TyeAbiModuleError*) { return 0; }
TyeLocationDriveRequestV1 Request() { return {sizeof(TyeLocationDriveRequestV1),1,TYE_LOCATION_DRIVE_REQUEST_HASH,1,1,0,0,Now()+1000000000}; }
template<class T> struct Output { T Value; unsigned char Canary[16]; };
template<class T> void Fill(Output<T>& value) { std::memset(&value, 0x5a, sizeof(value)); }
template<class T> bool Same(const Output<T>& a, const Output<T>& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }
template<class T> void Canary(const Output<T>& a) { for (auto c : a.Canary) CHECK(c == 0x5a); }
}
int main(int argc, char** argv) {
    CHECK(argc == 3 || argc == 4);
    const auto route = argc == 4 ? std::string_view(argv[3]) : std::string_view{};
    CHECK(route.empty() || route == "adapter" || route == "directory" || route == "wait");
    auto hr = NativeLibrary::Open(argv[1]); auto sr = NativeLibrary::Open(argv[2]); CHECK(hr && sr);
    auto hostLib = std::move(hr).Value(); auto serviceLib = std::move(sr).Value();
    using Create = Result<std::shared_ptr<LocationDirectory>> (*)(std::shared_ptr<BudgetLedger>,std::shared_ptr<const void>,const HostCodeOwnerFactory*,LocationBridgeEvidence*,uint64_t);
    using Bind = Result<LocationHostOwner> (*)(std::shared_ptr<LocationDirectory>,TyeLocationServiceV1,std::shared_ptr<const void>,std::shared_ptr<const void>,const HostCodeOwnerFactory*);
    using Lease = Result<std::shared_ptr<LocationDirectory::Lease>> (*)(std::shared_ptr<LocationDirectory>,TyeAbiOpaqueHandle);
    using Prepare = Result<std::shared_ptr<LocationDirectory::WorkTicket>> (*)(std::shared_ptr<LocationDirectory>,std::shared_ptr<LocationDirectory::Lease>,std::shared_ptr<const void>);
    auto create = Symbol<Create>(hostLib,"CreateHostDirectory"); auto bind = Symbol<Bind>(hostLib,"BindHostService");
    auto leaseFn = Symbol<Lease>(hostLib,"LeaseHostLocation");
    auto prepareFn = Symbol<Prepare>(hostLib,"PrepareHostWork");
    auto setProbe = Symbol<void (*)(location_test::SynchronizationHook)>(hostLib,"SetHostLocationSynchronizationProbe");
    auto waitProgress = Symbol<Result<std::uint64_t> (*)(std::shared_ptr<LocationDirectory>,TyeAbiOpaqueHandle,
        std::uint64_t,std::uint64_t)>(hostLib,"WaitHostLocationProgress");
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLib,"OpenLocationService");
    auto inspectDso = Symbol<uint32_t (*)(const TyeLocationHostV1*,TyeAbiOpaqueHandle,TyeLocationHealthV1*)>(serviceLib,"InspectFromServiceDso");
    auto lr = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(lr);
    std::shared_ptr<BudgetLedger> ledger(std::move(lr).Value()); const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    auto hostCode = hostLib.CodeLifetime(); auto serviceCode = serviceLib.CodeLifetime();
    FailFactory = true; CHECK(!create(ledger,hostCode,&Factory,&Evidence,7000));
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline); FailFactory = false;
    auto dr = create(ledger,hostCode,&Factory,&Evidence,7001); CHECK(dr); auto directory = std::move(dr).Value();
    auto service = open(&Evidence); const auto directoryCharge = ledger->Snapshot().Global.ChargedBytes;
    FailFactory = true; CHECK(!bind(directory,service,serviceCode,hostCode,&Factory)); FailFactory = false;
    CHECK(Evidence.Releases == 0 && ledger->Snapshot().Global.ChargedBytes == directoryCharge);
    auto ar = bind(directory,service,serviceCode,hostCode,&Factory); CHECK(ar); auto owner = std::move(ar).Value();
    CHECK(TyeValidateLocationHostV1(owner.Services)); const auto* table = owner.Services;
    TyeAbiModuleError error{};
    TyeLocationRegistrationV1 registration{sizeof(registration),1,TYE_LOCATION_REGISTRATION_HASH,33,4096,8,2,1000000,service};
    Output<TyeAbiOpaqueHandle> handle; Fill(handle); auto initialHandle = handle;
    CHECK(!table->RegisterCurrent(table->Header.Context,&registration,&handle.Value,sizeof(handle.Value)-1,&error)); CHECK(Same(handle,initialHandle));
    auto altered = registration; altered.Service.PollEvents = nullptr;
    CHECK(!table->RegisterCurrent(table->Header.Context,&altered,&handle.Value,sizeof(handle.Value),&error)); CHECK(Same(handle,initialHandle));
    if (route == "adapter" || route == "directory") {
        FaultPoint = route == "adapter" ? SyncPoint::AdapterLock : SyncPoint::DirectoryLock;
        setProbe(&ObserveSynchronization); FaultArmed = true;
        const auto charged = ledger->Snapshot().Global.ChargedBytes;
        CHECK(!table->RegisterCurrent(table->Header.Context,&registration,&handle.Value,sizeof(handle.Value),&error));
        setProbe(nullptr);
        CHECK(FaultCalls == 1 && Same(handle,initialHandle) &&
            ledger->Snapshot().Global.ChargedBytes == charged && Evidence.Releases == 0);
        CHECK(std::string_view(error.Code) == (route == "adapter" ? "location.host_exception" : "location.allocation_failed"));
        std::cout << "Location synchronization recovered=1 route=" << route << " calls=" << FaultCalls.load()
            << " output_unchanged=1 budget_unchanged=1 code=" << error.Code << '\n';
    }
    altered = registration; altered.Service.Probe = UnapprovedProbe;
    CHECK(!table->RegisterCurrent(table->Header.Context,&altered,&handle.Value,sizeof(handle.Value),&error)); CHECK(Same(handle,initialHandle));
    CHECK(table->RegisterCurrent(table->Header.Context,&registration,&handle.Value,sizeof(handle.Value),&error)); Canary(handle);
    CHECK(handle.Value.Provider == 7001);
    if (route == "wait") {
        TyeLocationHealthV1 status{};
        CHECK(table->Inspect(table->Header.Context,handle.Value,&status,sizeof(status),&error));
        FaultPoint = SyncPoint::ProgressWait; setProbe(&ObserveSynchronization); FaultArmed = true;
        bool escaped = false;
        try { static_cast<void>(waitProgress(directory,handle.Value,status.ProgressRevision,Now()+1000000000)); }
        catch (const std::system_error&) { escaped = true; }
        setProbe(nullptr);
        CHECK(escaped && FaultCalls == 1);
        std::cout << "Location progress synchronization escaped=1 calls=" << FaultCalls.load() << '\n';
    }
    auto duplicate = initialHandle;
    CHECK(!table->RegisterCurrent(table->Header.Context,&registration,&duplicate.Value,sizeof(duplicate.Value),&error)); CHECK(Same(duplicate,initialHandle));
    auto leaseResult = leaseFn(directory,handle.Value); CHECK(leaseResult); auto lease = std::move(leaseResult).Value();
    const auto beforeTicketFailure = ledger->Snapshot().Global.ChargedBytes;
    FailFactory = true; CHECK(!prepareFn(directory,lease,serviceCode)); FailFactory = false;
    CHECK(ledger->Snapshot().Global.ChargedBytes == beforeTicketFailure);
    auto prepared = prepareFn(directory,lease,serviceCode); CHECK(prepared); auto ticket = std::move(prepared).Value();
    CHECK(directory->AcceptWork(ticket)); CHECK(directory->ClaimWorkCurrent(handle.Value).Value() == ticket);
    CHECK(directory->FinishWorkCurrent(ticket,true));
    std::weak_ptr<LocationDirectory::WorkTicket> weakTicket = ticket;
    lease.reset();
    const auto beforeLeaseFailure = ledger->Snapshot().Global.ChargedBytes;
    FailFactory = true; CHECK(!leaseFn(directory,handle.Value)); FailFactory = false;
    CHECK(ledger->Snapshot().Global.ChargedBytes == beforeLeaseFailure);
    Output<TyeLocationHealthV1> health; Fill(health); const auto initialHealth = health;
    CHECK(!table->Inspect(table->Header.Context,handle.Value,&health.Value,sizeof(health.Value)-1,&error)); CHECK(Same(health,initialHealth));
    CHECK(inspectDso(table,handle.Value,&health.Value)); Canary(health);
    Output<TyeLocationDriveReportV1> report; Fill(report); const auto initialReport = report; auto req = Request();
    CHECK(!table->Drive(table->Header.Context,handle.Value,&req,&report.Value,sizeof(report.Value)-1,&error)); CHECK(Same(report,initialReport));
    CHECK(Evidence.Polls == 0);
    CHECK(table->Drive(table->Header.Context,handle.Value,&req,&report.Value,sizeof(report.Value),&error)); Canary(report);
    Fill(report); Evidence.ThrowPoll = true; req = Request();
    CHECK(!table->Drive(table->Header.Context,handle.Value,&req,&report.Value,sizeof(report.Value),&error)); CHECK(Same(report,initialReport)); CHECK(error.Code[0]); Evidence.ThrowPoll = false;
    CHECK(table->Inspect(table->Header.Context,handle.Value,&health.Value,sizeof(health.Value),&error));
    TyeLocationResumeRequestV1 resume{sizeof(resume),1,TYE_LOCATION_RESUME_REQUEST_HASH,health.Value.LastWakeFailureRevision,99,Now()+1000000000};
    std::thread wrong([&] {
        auto r = Request(); Output<TyeLocationDriveReportV1> out; Fill(out);
        CHECK(!table->Drive(table->Header.Context,handle.Value,&r,&out.Value,sizeof(out.Value),&error)); CHECK(Same(out,initialReport));
        CHECK(!table->ResumeCurrent(table->Header.Context,handle.Value,&resume,&error)); CHECK(!table->Unregister(table->Header.Context,handle.Value,&error));
    }); wrong.join();
    CHECK(table->ResumeCurrent(table->Header.Context,handle.Value,&resume,&error));
    // Only weak resident joint-owner references escape; never original DSO control blocks.
    std::weak_ptr<void> weakStorage = owner.Storage; std::weak_ptr<const void> weakCode = owner.CodeLifetime;
    std::weak_ptr<LocationDirectory> weakDirectory = directory;
    hostLib.Release(); serviceLib.Release(); hostCode.reset(); serviceCode.reset(); directory.reset(); owner = {};
    CHECK(!weakStorage.expired() && !weakCode.expired() && Evidence.HostUnloads == 0 && Evidence.ServiceUnloads == 0);
    // Caller reacquires implementation pin BEFORE calling back into the DSO.
    owner.CodeLifetime = weakCode.lock(); owner.Storage = weakStorage.lock(); owner.Services = table;
    CHECK(owner.CodeLifetime && owner.Storage);
    auto leaseAgain = leaseFn(weakDirectory.lock(),handle.Value); CHECK(leaseAgain); lease = std::move(leaseAgain).Value();
    Evidence.FailWake = true; CHECK(table->RequestClose(table->Header.Context,handle.Value,&error)); Evidence.FailWake = false;
    CHECK(table->Inspect(table->Header.Context,handle.Value,&health.Value,sizeof(health.Value),&error));
    resume.ExpectedFailureRevision = health.Value.LastWakeFailureRevision; resume.DeadlineNs = Now()+1000000000;
    CHECK(table->ResumeCurrent(table->Header.Context,handle.Value,&resume,&error));
    req = Request(); CHECK(table->Drive(table->Header.Context,handle.Value,&req,&report.Value,sizeof(report.Value),&error)); CHECK(Evidence.Stops == 0);
    lease.reset(); // resident outer owner destroys Lease/control block under its own code pin
    req = Request(); CHECK(table->Drive(table->Header.Context,handle.Value,&req,&report.Value,sizeof(report.Value),&error)); CHECK(Evidence.Stops == 1);
    CHECK(table->Unregister(table->Header.Context,handle.Value,&error)); CHECK(Evidence.Releases == 1 && Evidence.ServiceUnloads == 0 && Evidence.HostUnloads == 0);
    Fill(health); CHECK(!table->Inspect(table->Header.Context,handle.Value,&health.Value,sizeof(health.Value),&error)); CHECK(Same(health,initialHealth));
    owner = {}; CHECK(weakStorage.expired());
    CHECK(Evidence.ServiceUnloads == 1 && Evidence.HostUnloads == 0);
    // Terminal observer retains only its budget/Host shell, not the service or
    // an object stop prerequisite. Its final control block is resident too.
    ticket.reset(); CHECK(weakTicket.expired() && Evidence.HostUnloads == 1);
    CHECK(Evidence.StorageDestroyed == 5 && weakDirectory.expired());
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
    weakStorage.reset(); weakCode.reset(); weakDirectory.reset(); weakTicket.reset(); // only resident control blocks remain
    std::cout << "Host C bridge and separate DSO code lifetimes passed\n";
    return route.empty() ? 0 : 42;
}
