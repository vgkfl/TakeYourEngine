#include <Executor/include/coreOnly/tye/execution/LocationRoot.hpp>
#include <Bootstrapper/service/HostLocationAssembly.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include "../fixtures/LocationBridgeFixture.hpp"
#include <cstring>
#include <iostream>
#include <thread>
#include <condition_variable>
using namespace tye;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::abort(); } } while (0)
static LocationBridgeEvidence Evidence;
struct WakeBarrier {
    std::thread::id Owner = std::this_thread::get_id();
    std::mutex Mutex;
    std::condition_variable Condition;
    bool Entered = false, Released = false;
    static void Wait(void* p) {
        auto& b = *static_cast<WakeBarrier*>(p);
        if (std::this_thread::get_id() == b.Owner) return;
        std::unique_lock lock(b.Mutex); b.Entered = true; b.Condition.notify_all();
        CHECK(b.Condition.wait_for(lock, std::chrono::seconds(5), [&] { return b.Released; }));
    }
};
static TyeLocationDriveRequestV1 Request() {
    return {sizeof(TyeLocationDriveRequestV1), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
        1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
}
int main(int argc, char** argv) {
    CHECK(argc == 2);
    auto loaded = NativeLibrary::Open(argv[1]); CHECK(loaded);
    auto library = std::move(loaded).Value();
    auto symbol = library.FindSymbol("GetLocationFactory"); CHECK(symbol);
    using Getter = TyeLocationFactoryV1 (*)(LocationBridgeEvidence*);
    Getter getter; auto address = symbol.Value(); std::memcpy(&getter, &address, sizeof(getter));
    auto assembly = bootstrap::LocationAssemblyServicesForProcess();
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(budget);
    std::shared_ptr<BudgetLedger> ledger(std::move(budget).Value());
    auto implementation = std::make_shared<int>(1); // Root implementation is this resident executable.
    auto directory = LocationDirectory::Create(assembly.TakeProvider(), ledger, 64, nullptr, implementation, assembly.Owners); CHECK(directory);
    auto made = LocationRoot::Create(std::move(directory).Value(), implementation, assembly.Owners); CHECK(made);
    auto root = std::move(made).Value();
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    LocationRoot::ServiceInput input{getter(&Evidence), library.CodeLifetime(), 7, 4096, 1000000, 8, 2};
    Evidence.FailOpen = true;
    CHECK(!root->OpenCurrent(input));
    CHECK(!root->HasPendingServices() && Evidence.Opens == 0 && Evidence.Releases == 0);
    Evidence.FailOpen = false;
    ledger->CloseOrdinaryAdmission();
    CHECK(!root->OpenCurrent(input)); // Open succeeded; adapter reservation did not.
    ledger->OpenOrdinaryAdmission();
    CHECK(Evidence.Opens == 1 && Evidence.Releases == 1 && !root->HasPendingServices());
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
    auto first = root->OpenCurrent(input); CHECK(first);
    CHECK(!root->OpenCurrent(input)); // Full adapter exists; directory rejects duplicate owner/role.
    CHECK(Evidence.Opens == 3 && Evidence.Releases == 2);
    auto leaseResult = root->Directory()->Acquire(first.Value(), LocationDirectory::LeaseKind::Object); CHECK(leaseResult);
    auto lease = std::move(leaseResult).Value();
    Evidence.ThrowPoll = true;
    CHECK(!root->CloseAndDriveCurrent(first.Value(), Request()));
    CHECK(root->HasPendingServices() && Evidence.Releases == 2);
    Evidence.ThrowPoll = false;
    auto health = root->Directory()->Inspect(first.Value()); CHECK(health);
    TyeLocationResumeRequestV1 resume{sizeof(resume), 1, TYE_LOCATION_RESUME_REQUEST_HASH,
        health.Value().LastWakeFailureRevision, 91, LocationDirectory::NowNs() + 1000000000};
    CHECK(root->Directory()->ResumeCurrent(first.Value(), resume));
    std::thread wrong([&] {
        CHECK(!root->CloseAndDriveCurrent(first.Value(), Request()));
        root->NotifyOwners();
    }); wrong.join();
    CHECK(Evidence.Stops == 0 && Evidence.Releases == 2 && Evidence.WrongThreadCalls == 0);

    // An embedded second owner uses the SAME root, directory and ledger. Its
    // registration stays alive when its caller temporarily drops the root.
    std::mutex mutex; std::condition_variable cv; bool ready = false, finish = false;
    TyeAbiOpaqueHandle second{};
    std::weak_ptr<LocationRoot> weak = root;
    std::thread owner([&] {
        auto held = weak.lock(); CHECK(held);
        auto secondInput = input; secondInput.Role = 8;
        auto result = held->OpenCurrent(secondInput); CHECK(result); second = result.Value();
        CHECK(second.Provider == first.Value().Provider);
        held.reset(); secondInput.CodeLifetime.reset();
        { std::unique_lock lock(mutex); ready = true; cv.notify_all();
          CHECK(cv.wait_for(lock, std::chrono::seconds(5), [&] { return finish; })); }
        held = weak.lock(); CHECK(held);
        CHECK(held->CloseAndDriveCurrent(second, Request()));
        CHECK(held->SealForHostCleanup() && !held->HasPendingServices());
    });
    { std::unique_lock lock(mutex); CHECK(cv.wait_for(lock, std::chrono::seconds(5), [&] { return ready; })); }
    Evidence.OnOpen = [](void* p) { CHECK(!static_cast<LocationRoot*>(p)->SealForHostCleanup()); };
    Evidence.OpenContext = root.get();
    CHECK(!root->OpenCurrent(input)); // Close during Open: no registration, owner Release exactly once.
    Evidence.OnOpen = nullptr; Evidence.OpenContext = nullptr;
    CHECK(Evidence.Opens == 5 && Evidence.Releases == 3 && Evidence.Stops == 0);
    CHECK(root->RequestCloseAll());
    CHECK(!root->OpenCurrent(input));
    CHECK(!root->OpenCurrent(input)); // Seal is sticky, never implicitly reopened.
    CHECK(!root->CloseAndDriveCurrent(first.Value(), Request())); // Business lease prevents BeginStop.
    CHECK(Evidence.Stops == 0 && Evidence.Releases == 3);
    CHECK(!root->CloseAndDriveCurrent(second, Request()));
    lease.reset();
    WakeBarrier wake;
    Evidence.OnWake = WakeBarrier::Wait; Evidence.WakeContext = &wake;
    std::thread notifier([&] { root->NotifyOwners(); });
    { std::unique_lock lock(wake.Mutex);
      CHECK(wake.Condition.wait_for(lock, std::chrono::seconds(5), [&] { return wake.Entered; })); }
    CHECK(!root->CloseAndDriveCurrent(first.Value(), Request()));
    auto exited = root->Directory()->Inspect(first.Value()); CHECK(exited);
    CHECK(exited.Value().State == TYE_LOCATION_EXITED && exited.Value().WakeInFlight == 1);
    CHECK(Evidence.Stops == 1 && Evidence.Releases == 3);
    { std::lock_guard lock(wake.Mutex); wake.Released = true; wake.Condition.notify_all(); }
    notifier.join(); Evidence.OnWake = nullptr; Evidence.WakeContext = nullptr;
    CHECK(root->CloseAndDriveCurrent(first.Value(), Request()));
    root.reset(); input.CodeLifetime.reset(); library = {};
    CHECK(!weak.expired() && Evidence.ServiceUnloads == 0);
    { std::lock_guard lock(mutex); finish = true; cv.notify_all(); }
    owner.join();
    CHECK(weak.expired() && Evidence.Opens == Evidence.Releases && Evidence.WrongThreadCalls == 0);
    CHECK(Evidence.ServiceUnloads == 1 && ledger->Snapshot().Global.ChargedBytes == 0);
    weak.reset();
}
