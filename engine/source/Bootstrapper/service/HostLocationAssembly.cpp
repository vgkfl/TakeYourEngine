#include "HostLocationAssembly.hpp"
#include <common/include/coreOnly/tye/common/HostCodeOwnerFactory.hpp>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <array>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <new>
#if defined(__APPLE__)
#include <pthread.h>
#endif
namespace tye::bootstrap {
std::uint64_t TakeLocationProvider(std::atomic<std::uint64_t>& next) noexcept {
    auto current = next.load(std::memory_order_relaxed);
    while (current) {
        const auto following = current == std::numeric_limits<std::uint64_t>::max() ? 0 : current + 1;
        if (next.compare_exchange_weak(current, following, std::memory_order_relaxed)) return current;
    }
    return 0;
}
namespace {
std::atomic<std::uint64_t> NextProvider{1};
std::uint64_t Provider() noexcept { return TakeLocationProvider(NextProvider); }
struct JointOwner {
    // This control block and all destruction run in the resident Host.
    std::shared_ptr<const void> Code;
    BudgetReservation Budget;
    std::shared_ptr<void> Storage;
    JointOwner(std::shared_ptr<const void> code, BudgetReservation budget, std::shared_ptr<void> storage)
        : Code(std::move(code)), Budget(std::move(budget)), Storage(std::move(storage)) {}
};
std::shared_ptr<void> Retain(std::shared_ptr<void> storage, std::shared_ptr<const void> code, BudgetReservation budget) {
    // Keep failure destruction ordered even if allocating JointOwner itself
    // fails before constructor arguments can take ownership.
    JointOwner prepared(std::move(code), std::move(budget), std::move(storage));
    return std::shared_ptr<JointOwner>(
        new JointOwner(std::move(prepared.Code), std::move(prepared.Budget), std::move(prepared.Storage)),
        [](JointOwner* owner) noexcept {
            auto code = std::move(owner->Code);
            auto budget = std::move(owner->Budget);
            // Storage and its control block die before this outer allocation;
            // the same fee/code owners cover the complete delete, not a weak block.
            delete owner;
        });
}
const HostCodeOwnerFactory Owners{sizeof(JointOwner), Retain};
struct MainEventService {
    std::mutex Mutex;
    std::condition_variable WakeCondition;
    bool Pending = false;
    bool Stopped = false;
};
std::uint32_t TYE_ABI_CALL WakeMain(void* context, TyeAbiModuleError*) {
    auto& service = *static_cast<MainEventService*>(context);
    { std::lock_guard lock(service.Mutex); service.Pending = true; }
    service.WakeCondition.notify_one();
    return 1;
}
std::uint32_t TYE_ABI_CALL PollMain(void* context, std::uint32_t maxEvents,
    std::uint64_t deadlineNs, std::uint32_t* events, TyeAbiModuleError*) {
    if (!events || !maxEvents) return 0;
    auto& service = *static_cast<MainEventService*>(context);
    const auto deadline = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadlineNs));
    std::unique_lock lock(service.Mutex);
    service.WakeCondition.wait_until(lock, deadline, [&] { return service.Pending || service.Stopped; });
    *events = service.Pending ? 1u : 0u;
    service.Pending = false;
    return 1;
}
std::uint32_t TYE_ABI_CALL ProbeMain(void*, std::uint64_t nonce,
    std::uint64_t, std::uint64_t* echo, TyeAbiModuleError*) {
    if (!echo) return 0;
    *echo = nonce;
    return 1;
}
std::uint32_t TYE_ABI_CALL StopMain(void* context, TyeAbiModuleError*) {
    auto& service = *static_cast<MainEventService*>(context);
    { std::lock_guard lock(service.Mutex); service.Stopped = true; }
    service.WakeCondition.notify_all();
    return 1;
}
std::uint32_t TYE_ABI_CALL ExitedMain(void* context, std::uint32_t* exited, TyeAbiModuleError*) {
    if (!exited) return 0;
    auto& service = *static_cast<MainEventService*>(context);
    std::lock_guard lock(service.Mutex);
    *exited = service.Stopped ? 1u : 0u;
    return 1;
}
void TYE_ABI_CALL ReleaseMain(void* context) { delete static_cast<MainEventService*>(context); }
std::uint32_t TYE_ABI_CALL OpenMain(void*, std::uint64_t role, TyeLocationServiceV1* out,
    std::uint32_t bytes, TyeAbiModuleError*) {
    if (!role || !out || bytes < sizeof(*out)) return 0;
    auto* service = new (std::nothrow) MainEventService();
    if (!service) return 0;
    *out = {{sizeof(*out), 1, TYE_LOCATION_SERVICE_ID, TYE_LOCATION_SERVICE_HASH,
        TYE_LOCATION_SCOPE_HOST, TYE_LOCATION_LIFETIME_REGISTRATION, service},
        0, 0, WakeMain, PollMain, nullptr, ProbeMain, StopMain, ExitedMain, ReleaseMain};
    return 1;
}
int MainFactoryIdentity;
const TyeLocationFactoryV1 MainFactory{{sizeof(MainFactory), 1, TYE_LOCATION_FACTORY_ID,
    TYE_LOCATION_FACTORY_HASH, TYE_LOCATION_SCOPE_HOST, TYE_PROTOCOL_LIFETIME_GENERATION,
    &MainFactoryIdentity}, OpenMain};
}
HostLocationAssemblyServices LocationAssemblyServicesForProcess() noexcept {
    // These roles are this Host assembly's explicit convention, not kernel
    // fallbacks for arbitrary module-declared roles.
    static const std::shared_ptr<const void> code(&MainFactory, [](const void*) {});
    static const std::array<HostLocationServiceSpec, 3> services{{
        {&MainFactory, code, 9, 4096, 1000000, 16, 8},
        {&MainFactory, code, 37, 4096, 1000000, 16, 8},
        {&MainFactory, code, MakeTypeId("tye.location.process_main"),
            4096, 1000000, 32, 16},
    }};
#if defined(__APPLE__)
    const auto count = pthread_main_np() != 0
        ? static_cast<std::uint32_t>(services.size())
        : static_cast<std::uint32_t>(services.size() - 1);
#else
    const auto count = static_cast<std::uint32_t>(services.size() - 1);
#endif
    return {&Owners, Provider, services.data(),
        count};
}
}
