#include <Bootstrapper/service/HostLocationAssembly.hpp>
#include <Bootstrapper/service/StartMethodLibrary.hpp>
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include <Bootstrapper/service/RetainedHostRootRegistry.hpp>
#include <common/include/coreOnly/tye/common/HostCodeOwnerFactory.hpp>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <new>
#include <array>
#if defined(__APPLE__)
#include <pthread.h>
#include <sys/resource.h>
#endif
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/version.h>
#include "../fixtures/W4CostAttestation.hpp"

#define CHECK(x) do { if (!(x)) { std::cerr << "line " << __LINE__ << ": " #x "\n"; std::abort(); } } while (0)

namespace {
struct Allocation { void* Data = nullptr; std::size_t Bytes = 0; };
thread_local std::array<Allocation, 32> Allocations{};
thread_local bool ObserveAllocations = false, AllocationOverflow = false;
thread_local unsigned FailAllocationCountdown = 0;
const void* WatchedStorage = nullptr;
bool StorageFreed = false, RefundAfterFree = false;
const tye::BudgetLedger* WatchedLedger = nullptr;
std::uint64_t WatchedToken = 0;
unsigned Refunds = 0;
void ObserveRefund(const tye::BudgetLedger* ledger, std::uint64_t token, tye::BudgetReservationState) noexcept {
    if (ledger != WatchedLedger || token != WatchedToken) return;
    ++Refunds; RefundAfterFree = StorageFreed;
}
void FreeObserved(void* pointer) noexcept {
    if (ObserveAllocations)
        for (auto& allocation : Allocations) if (allocation.Data == pointer) allocation = {};
    const bool watched = pointer && pointer == WatchedStorage;
    std::free(pointer);
    if (watched) { StorageFreed = true; WatchedStorage = nullptr; }
}
}
void* operator new(std::size_t bytes) {
    if (FailAllocationCountdown && !--FailAllocationCountdown) throw std::bad_alloc{};
    if (auto* pointer = std::malloc(bytes ? bytes : 1)) {
        if (ObserveAllocations) {
            bool recorded = false;
            for (auto& allocation : Allocations)
                if (!allocation.Data) { allocation = {pointer, bytes}; recorded = true; break; }
            if (!recorded) AllocationOverflow = true;
        }
        return pointer;
    }
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { FreeObserved(pointer); }
void operator delete[](void* pointer) noexcept { FreeObserved(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { FreeObserved(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { FreeObserved(pointer); }

static bool ResidentOwnerStorageBudget() {
    const auto assembly = tye::bootstrap::LocationAssemblyServicesForProcess();
    CHECK(assembly.IsValid() && assembly.Owners);
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults()); CHECK(made);
    auto ledger = std::move(made).Value();
    unsigned observations = 0, early = 0;
    for (bool retainWeak : {false, true}) {
        tye::BudgetReservationRequest request; request.Bytes = assembly.Owners->StorageBytes;
        auto reserved = ledger->Reserve(request); CHECK(reserved && reserved.Value().Commit());
        bool storageDestroyed = false, codeDestroyed = false;
        auto storage = std::shared_ptr<void>(new int, [&](void* pointer) {
            CHECK(!codeDestroyed && ledger->Snapshot().Global.ChargedBytes == request.Bytes);
            storageDestroyed = true; delete static_cast<int*>(pointer);
        });
        auto code = std::shared_ptr<const void>(new int, [&](const void* pointer) {
            CHECK(storageDestroyed && !ledger->Snapshot().Global.ChargedBytes);
            codeDestroyed = true; delete static_cast<const int*>(pointer);
        });
        WatchedLedger = ledger.get(); WatchedToken = reserved.Value().Id();
        Allocations.fill({}); AllocationOverflow = false; ObserveAllocations = true;
        auto owner = assembly.Owners->Create(std::move(storage), std::move(code), std::move(reserved).Value());
        ObserveAllocations = false; CHECK(owner && !AllocationOverflow);
        const auto address = reinterpret_cast<std::uintptr_t>(owner.get());
        WatchedStorage = nullptr;
        for (const auto& allocation : Allocations) {
            const auto base = reinterpret_cast<std::uintptr_t>(allocation.Data);
            if (allocation.Data && address >= base && address - base <= allocation.Bytes &&
                request.Bytes <= allocation.Bytes - (address - base)) {
                CHECK(!WatchedStorage); WatchedStorage = allocation.Data;
            }
        }
        CHECK(WatchedStorage);
        std::weak_ptr<void> weak;
        if (retainWeak) weak = owner;
        StorageFreed = false; RefundAfterFree = false; Refunds = 0;
        tye::budget_ledger_test::SetRetirementHook(&ObserveRefund);
        owner.reset();
        const bool physicalAtStrongEnd = StorageFreed;
        CHECK(storageDestroyed && codeDestroyed && weak.expired() && Refunds == 1);
        weak.reset();
        tye::budget_ledger_test::SetRetirementHook(nullptr);
        CHECK(StorageFreed && !WatchedStorage && !ledger->Snapshot().Global.ChargedBytes &&
            !ledger->Snapshot().Global.ReservedBytes);
        ++observations; early += !RefundAfterFree || !physicalAtStrongEnd;
        WatchedLedger = nullptr; WatchedToken = 0;
    }
    unsigned preparationFailures = 0;
    for (unsigned failAt : {1u, 2u}) {
        tye::BudgetReservationRequest request; request.Bytes = assembly.Owners->StorageBytes;
        auto reserved = ledger->Reserve(request); CHECK(reserved && reserved.Value().Commit());
        bool storageDestroyed = false, codeDestroyed = false;
        auto storage = std::shared_ptr<void>(new int, [&](void* pointer) {
            CHECK(!codeDestroyed && ledger->Snapshot().Global.ChargedBytes == request.Bytes);
            storageDestroyed = true; delete static_cast<int*>(pointer);
        });
        auto code = std::shared_ptr<const void>(new int, [&](const void* pointer) {
            CHECK(storageDestroyed && !ledger->Snapshot().Global.ChargedBytes);
            codeDestroyed = true; delete static_cast<const int*>(pointer);
        });
        Allocations.fill({}); AllocationOverflow = false; ObserveAllocations = true;
        FailAllocationCountdown = failAt;
        try {
            static_cast<void>(assembly.Owners->Create(std::move(storage), std::move(code), std::move(reserved).Value()));
            CHECK(false && "Original owner preparation allocation did not fail");
        } catch (const std::bad_alloc&) { ++preparationFailures; }
        ObserveAllocations = false;
        CHECK(!FailAllocationCountdown && !AllocationOverflow && storageDestroyed && codeDestroyed);
        for (const auto& allocation : Allocations) CHECK(!allocation.Data);
        CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    }
    std::cout << "resident_owner_storage observations=" << observations << " early_refunds=" << early << '\n';
    CHECK(preparationFailures == 2);
    return observations == 2 && early == 0;
}

#if defined(__APPLE__)
static void W4BudgetCapacitySmoke() {
    auto current = tye::BudgetLedgerConfig::Defaults();
    CHECK(current.ReservationSlots == 2048 &&
        current.EmergencyReservationSlots == 512 &&
        current.EmergencyArenaBytes == 512u * 1024u);
    auto old = current;
    old.ReservationSlots = 1024;
    old.EmergencyReservationSlots = 64;
    old.EmergencyArenaBytes = 64u * 1024u;
    auto currentLedger = tye::BudgetLedger::Create(current);
    auto oldLedger = tye::BudgetLedger::Create(old);
    CHECK(currentLedger && oldLedger);
    CHECK(currentLedger.Value()->Config().EmergencyArenaBytes == 512u * 1024u &&
        oldLedger.Value()->Config().EmergencyArenaBytes == 64u * 1024u);
    // Successful Create allocated both backing arenas; these are allocator
    // capacity lower bounds, not resident-set measurements.
    std::cout << "budget_arena_allocated_lower_bound_bytes current="
        << current.EmergencyArenaBytes << " old=" << old.EmergencyArenaBytes << '\n';
}

static void W4CoreOnlyCost(const char* methodPath, unsigned services,
    bool sample, const char* outputPath = nullptr, const char* revision = nullptr,
    bool dirty = false, const w4cost::Attestation* attestation = nullptr) {
    namespace fs = std::filesystem;
    CHECK(services == 0 || services == 2);
    oneapi::tbb::global_control parallelism(oneapi::tbb::global_control::max_allowed_parallelism, 2);
    const auto folder = fs::temp_directory_path() /
        ("tye-w4-core-only-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directory(folder));
    const auto trace = folder / "lifecycle.trace";
    CHECK(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0);
    CHECK(::setenv("TYE_TEST_W4_COST_TRACE", "1", 1) == 0);
    if (sample) CHECK(::setenv("TYE_TEST_W4_COST_SAMPLE", "1", 1) == 0);
    const auto before = tye::bootstrap::RetainedHostRootRegistrySnapshotForTesting();
    const auto wallBegin = sample ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    {
        auto loaded = tye::bootstrap::StartMethodLibrary::Load(methodPath);
        CHECK(loaded);
        auto method = std::move(loaded).Value();
        tye::bootstrap::Bootstrapper bootstrapper;
        const char* args[] = {"w4-core-only", "--epochs", sample ? "1000" : "2"};
        tye::bootstrap::StartMethodRequest request;
        request.Bootstrap = &bootstrapper;
        request.ExecutablePath = args[0];
        request.ArgumentCount = 3;
        request.Arguments = args;
        auto assembly = tye::bootstrap::LocationAssemblyServicesForProcess();
        if (!services) { assembly.ServiceCount = 0; assembly.Services = nullptr; }
        else {
            // C1 compares the original two worker services. The optional
            // process-main service belongs to the separate owner-thread path.
            CHECK(assembly.ServiceCount >= 2 && assembly.Services[0].Role == 9 &&
                assembly.Services[1].Role == 37);
            assembly.ServiceCount = 2;
        }
        CHECK(assembly.IsValid());
        auto ran = method.ExecuteWithLocationAssemblyForTesting(request, assembly);
        if (!ran) std::cerr << ran.GetError().Code() << ": " << ran.GetError().Message() << '\n';
        CHECK(ran);
        CHECK(method.JoinRetainedRoots(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
    }
    const auto wallEnd = sample ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    CHECK(::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE") == 0);
    CHECK(::unsetenv("TYE_TEST_W4_COST_TRACE") == 0);
    if (sample) CHECK(::unsetenv("TYE_TEST_W4_COST_SAMPLE") == 0);
    const auto after = tye::bootstrap::RetainedHostRootRegistrySnapshotForTesting();
    CHECK(after.Resident == before.Resident && after.Reserved == before.Reserved &&
        after.ActiveCallbackWorkers == 0 &&
        after.CodeLifetimesReleased == before.CodeLifetimesReleased);
    std::map<std::string, std::uint64_t> values;
    unsigned destroyed = 0, unloaded = 0;
    std::ifstream input(trace); CHECK(input);
    std::string line;
    while (std::getline(input, line)) {
        if (line == "root-destroyed") ++destroyed;
        else if (line == "dso-unloaded") ++unloaded;
        else if (const auto colon = line.find(':'); colon != std::string::npos)
            values[line.substr(0, colon)] = std::stoull(line.substr(colon + 1));
    }
    CHECK(destroyed == 1 && unloaded <= 1 &&
        values.at("requested_service_count") == services &&
        values.at("opened_service_threads") == services &&
        values.at("completed_epochs") == (sample ? 1000u : 2u) &&
        values.at("budget_reservation_slots") == 2048 &&
        values.at("budget_emergency_slots") == 512 &&
        values.at("budget_emergency_arena_bytes") == 512u * 1024u &&
        values.at("worker_concurrency") == 2 &&
        values.at("process_threads_after_service_open") >= 1 + services);
    if (!sample) W4BudgetCapacitySmoke();
    if (sample) {
        CHECK(outputPath && revision && *revision && TYE_W4_O3 && attestation);
        const std::string_view revisionValue(revision);
        CHECK(revisionValue.size() == 40 &&
            revisionValue.find_first_not_of("0123456789abcdef") == std::string_view::npos);
#if !defined(NDEBUG)
        CHECK(false && "W4 sampling requires NDEBUG");
#endif
        CHECK(values.at("session_begin_ns") <= values.at("startup_complete_ns") &&
            values.at("startup_complete_ns") <= values.at("epochs_begin_ns") &&
            values.at("epochs_begin_ns") <= values.at("epochs_end_ns") &&
            values.at("epochs_end_ns") <= values.at("stop_begin_ns") &&
            values.at("stop_begin_ns") <= values.at("stop_complete_ns"));
        rusage usage{}; CHECK(getrusage(RUSAGE_SELF, &usage) == 0);
        const auto micros = [](const timeval& value) {
            return std::uint64_t(value.tv_sec) * 1000000u + value.tv_usec;
        };
        const fs::path finalOutput(outputPath);
        const fs::path pendingOutput(std::string(outputPath) + ".pending");
        CHECK(!fs::exists(finalOutput) && !fs::exists(pendingOutput));
        CHECK(fs::remove_all(folder) >= 1);
        std::ofstream output(pendingOutput); CHECK(output);
        output << "{\"schema\":\"tye.w4.c1-process.v1\",\"scenario\":\"core-only-default-location-cost\","
            << "\"revision\":\"" << revision << "\",\"dirty\":" << (dirty ? "true" : "false")
            << ",\"head\":\"" << attestation->Head << "\",\"card_sha256\":\""
            << attestation->CardSha256 << "\""
            << ",\"services\":" << services << ",\"opened_service_threads\":" << values.at("opened_service_threads")
            << ",\"worker_concurrency\":2,\"tbb_max_parallelism\":2"
            << ",\"process_threads_after_service_open\":" << values.at("process_threads_after_service_open")
            << ",\"budget\":{\"reservation_slots\":2048,\"emergency_slots\":512,"
            << "\"emergency_arena_bytes\":524288,\"charged_high_water_bytes\":"
            << values.at("budget_high_water_bytes") << "},\"epochs\":1000,"
            << "\"compiler\":\"" << TYE_W4_COMPILER_ID << "\",\"compiler_version\":\""
            << TYE_W4_COMPILER_VERSION << "\",\"cmake_version\":\"" << TYE_W4_CMAKE_VERSION
            << "\",\"onetbb_version\":\"" << TBB_VERSION_MAJOR << '.' << TBB_VERSION_MINOR
            << "\",\"o3\":true,\"ndebug\":true,\"wall_ns\":"
            << std::chrono::duration_cast<std::chrono::nanoseconds>(wallEnd - wallBegin).count()
            << ",\"startup_ns\":" << values.at("startup_complete_ns") - values.at("session_begin_ns")
            << ",\"epochs_ns\":" << values.at("epochs_end_ns") - values.at("epochs_begin_ns")
            << ",\"stop_ns\":" << values.at("stop_complete_ns") - values.at("stop_begin_ns")
            << ",\"user_cpu_us\":" << micros(usage.ru_utime)
            << ",\"sys_cpu_us\":" << micros(usage.ru_stime)
            << ",\"peak_rss_bytes\":" << usage.ru_maxrss
            << ",\"validation\":{\"root_destroyed\":true,\"dso_unload_observed\":"
            << (unloaded == 1 ? "true" : "false") << ","
            << "\"completed_epochs\":1000},\"failure\":null}\n";
        output.close(); CHECK(output);
        fs::rename(pendingOutput, finalOutput);
    } else {
        CHECK(fs::remove_all(folder) >= 1);
    }
}
#endif

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "storage-budget")
        return ResidentOwnerStorageBudget() ? 0 : 1;
#if defined(__APPLE__)
    if ((argc == 4 || argc == 7) &&
        (std::string_view(argv[1]) == "w4-c1-smoke" ||
         std::string_view(argv[1]) == "w4-c1-sample")) {
        const auto kind = std::string_view(argv[2]);
        CHECK(kind == "zero" || kind == "default");
        const bool sample = std::string_view(argv[1]) == "w4-c1-sample";
        CHECK((argc == 7) == sample);
        if (sample) CHECK(std::string_view(argv[6]) == "0" || std::string_view(argv[6]) == "1");
        const auto attestation = sample ? w4cost::FromEnvironment(argv[5],
            std::string_view(argv[6]) == "1") : std::nullopt;
        if (sample && !attestation) {
            std::cerr << "W4 sample requires accepted local preflight\n";
            return 2;
        }
        W4CoreOnlyCost(argv[3], kind == "zero" ? 0u : 2u,
            sample, sample ? argv[4] : nullptr, sample ? argv[5] : nullptr,
            sample && std::string_view(argv[6]) == "1", sample ? &*attestation : nullptr);
        return 0;
    }
#endif
    CHECK(argc == 1);
    const auto services = tye::bootstrap::LocationAssemblyServicesForProcess();
    CHECK(services.IsValid());
#if defined(__APPLE__)
    CHECK(pthread_main_np() != 0 && services.ServiceCount == 3);
    CHECK(services.Services[2].Role == tye::MakeTypeId("tye.location.process_main") &&
        services.Services[2].Factory && services.Services[2].CodeLifetime);
    CHECK(TyeValidateLocationFactoryV1(services.Services[2].Factory));
#else
    CHECK(services.ServiceCount == 2);
#endif
    CHECK(services.Services[0].Role == 9 && services.Services[1].Role == 37);
    std::thread workerAssembly([] {
        const auto worker = tye::bootstrap::LocationAssemblyServicesForProcess();
        CHECK(worker.IsValid() && worker.ServiceCount == 2 &&
            worker.Services[0].Role == 9 && worker.Services[1].Role == 37);
    });
    workerAssembly.join();
    const auto& primary = services.Services[0];
    CHECK(primary.Factory && primary.CodeLifetime && services.Services[1].Factory &&
        services.Services[1].CodeLifetime);
    CHECK(TyeValidateLocationFactoryV1(primary.Factory));
    TyeLocationServiceV1 main{};
    TyeAbiModuleError error{};
    CHECK(primary.Factory->Open(primary.Factory->Header.Context,
        primary.Role, &main, sizeof(main), &error));
    CHECK(TyeValidateLocationServiceV1(&main));
    std::thread wake([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(main.Wake(main.Header.Context, &error));
    });
    const auto deadline = [](std::chrono::milliseconds offset) {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            (std::chrono::steady_clock::now() + offset).time_since_epoch()).count());
    };
    std::uint32_t events = 0;
    CHECK(main.PollEvents(main.Header.Context, 1, deadline(std::chrono::milliseconds(100)),
        &events, &error) && events == 1);
    wake.join();
    CHECK(main.PollEvents(main.Header.Context, 1, deadline(std::chrono::milliseconds(2)),
        &events, &error) && events == 0);
    std::uint32_t exited = 0;
    CHECK(main.BeginStop(main.Header.Context, &error));
    CHECK(main.PollExited(main.Header.Context, &exited, &error) && exited == 1);
    main.Release(main.Header.Context);
    TyeLocationServiceV1 secondary{};
    const auto& other = services.Services[1];
    CHECK(other.Factory->Open(other.Factory->Header.Context,
        other.Role, &secondary, sizeof(secondary), &error));
    CHECK(TyeValidateLocationServiceV1(&secondary));
    CHECK(secondary.BeginStop(secondary.Header.Context, &error));
    CHECK(secondary.PollExited(secondary.Header.Context, &exited, &error) && exited == 1);
    secondary.Release(secondary.Header.Context);
    const auto first = services.TakeProvider();
    CHECK(first != 0 && services.TakeProvider() > first);
    std::atomic<std::uint64_t> last{std::numeric_limits<std::uint64_t>::max()};
    CHECK(tye::bootstrap::TakeLocationProvider(last) == std::numeric_limits<std::uint64_t>::max());
    CHECK(tye::bootstrap::TakeLocationProvider(last) == 0);
    CHECK(tye::bootstrap::TakeLocationProvider(last) == 0);

    auto created = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    CHECK(created);
    auto ledger = std::move(created).Value();
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    tye::BudgetReservationRequest request;
    request.Bytes = services.Owners->StorageBytes;
    CHECK(request.Bytes > 0);
    auto reserved = ledger->Reserve(request);
    CHECK(reserved && reserved.Value().Commit());
    bool storageDestroyed = false, codeDestroyed = false;
    auto code = std::shared_ptr<const void>(new int, [&](const void* p) {
        CHECK(storageDestroyed);
        CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
        codeDestroyed = true;
        delete static_cast<const int*>(p);
    });
    auto storage = std::shared_ptr<void>(new int, [&](void* p) {
        CHECK(!codeDestroyed);
        CHECK(ledger->Snapshot().Global.ChargedBytes == baseline + request.Bytes);
        storageDestroyed = true;
        delete static_cast<int*>(p);
    });
    auto owner = services.Owners->Create(std::move(storage), std::move(code), std::move(reserved).Value());
    CHECK(owner && !storageDestroyed && !codeDestroyed);
    std::weak_ptr<void> weak = owner;
    owner.reset();
    CHECK(storageDestroyed && codeDestroyed && weak.expired());
    // The remaining weak control block is resident Host storage.
    weak.reset();
    CHECK(ledger->Snapshot().Global.ChargedBytes == baseline);
}
