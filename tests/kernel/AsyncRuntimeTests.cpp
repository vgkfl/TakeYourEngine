#include <common/include/coreOnly/tye/common/IdentityTestAccess.hpp>
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <latch>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntime.hpp>
#include <Executor/include/coreOnly/tye/executor/GraphCompileTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntimeTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedger.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedgerTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCAbiValidation.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContextTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncHostExtensionRegistry.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntime.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/ExternalWorkSource.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include "ModuleManager/service/SharedLibrary.hpp"
#include "ModuleManager/service/ModuleLoadHostBridge.hpp"
#include "Bootstrapper/default/service/FailureDiagnostics.hpp"
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/AsyncHostPolicy.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/RuntimePlanPartitioner.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeStartupComposer.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include "WorldManager/control/WorldCAbiCommandPrivate.hpp"
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>

#include <oneapi/tbb/global_control.h>

extern "C" std::uint32_t TyeFrozenAbi13AsyncV1Exercise(
    const void* extensions,
    const void* execution,
    const void* parentAccess,
    char* errorCode,
    std::uint32_t errorCodeCapacity);

namespace async_stop_allocation_probe {

thread_local bool Reject = false;
thread_local std::size_t Attempts = 0;
thread_local int RejectAfter = -1;
thread_local void (*BeforeAllocation)(void*) = nullptr;
thread_local void* BeforeAllocationContext = nullptr;
thread_local void* WatchedDeallocation = nullptr;
thread_local void (*BeforeDeallocation)(void*) noexcept = nullptr;
thread_local void* BeforeDeallocationContext = nullptr;

void ObserveDeallocation(void* storage) noexcept {
    if (!storage || storage != WatchedDeallocation) return;
    WatchedDeallocation = nullptr;
    if (auto hook = std::exchange(BeforeDeallocation, nullptr))
        hook(BeforeDeallocationContext);
}

}  // namespace async_stop_allocation_probe

void* operator new(std::size_t size) {
    if (auto hook = std::exchange(async_stop_allocation_probe::BeforeAllocation, nullptr))
        hook(async_stop_allocation_probe::BeforeAllocationContext);
    if (async_stop_allocation_probe::RejectAfter == 0) {
        async_stop_allocation_probe::RejectAfter = -1;
        throw std::bad_alloc{};
    }
    if (async_stop_allocation_probe::RejectAfter > 0)
        --async_stop_allocation_probe::RejectAfter;
    if (async_stop_allocation_probe::Reject) {
        ++async_stop_allocation_probe::Attempts;
        throw std::bad_alloc{};
    }
    if (void* storage = std::malloc(std::max<std::size_t>(size, 1))) {
        return storage;
    }
    throw std::bad_alloc{};
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void operator delete(void* storage) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

void operator delete[](void* storage) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

void operator delete(void* storage, std::size_t) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

void operator delete[](void* storage, std::size_t) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

void* operator new(std::size_t size, std::align_val_t alignment) {
    if (async_stop_allocation_probe::Reject) {
        ++async_stop_allocation_probe::Attempts;
        throw std::bad_alloc{};
    }
    void* storage = nullptr;
    if (posix_memalign(
            &storage, static_cast<std::size_t>(alignment),
            std::max<std::size_t>(size, 1)) == 0) {
        return storage;
    }
    throw std::bad_alloc{};
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}

void operator delete(void* storage, std::align_val_t) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

void operator delete[](void* storage, std::align_val_t) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

void operator delete(
    void* storage, std::size_t, std::align_val_t) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

void operator delete[](
    void* storage, std::size_t, std::align_val_t) noexcept {
    async_stop_allocation_probe::ObserveDeallocation(storage);
    std::free(storage);
}

namespace {

using namespace tye;

inline constexpr std::uint64_t SimulatedNextExtensionInterfaceId =
    UINT64_C(0x934f127adc68e501);
inline constexpr std::uint64_t SimulatedNextExtensionContractHash =
    UINT64_C(0x6de083b5142fa9c7);

struct SimulatedNextExtensionApi final {
    std::uint32_t StructSize = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint64_t InterfaceId = 0;
    std::uint64_t ContractHash = 0;
    std::uint32_t Scope = 0;
    std::uint32_t Lifetime = 0;
    void* Context = nullptr;
    std::uint64_t (*RoundTrip)(void*, std::uint64_t) = nullptr;
    std::uint64_t Reserved[2]{};
};

bool TestExtensionAvailable(const void*, std::uint64_t) noexcept {
    return true;
}

std::uint64_t TestExtensionRoundTrip(
    void*, std::uint64_t value) noexcept {
    return value;
}

void WriteTestTaskGroupExtension(
    void* context,
    std::uint64_t,
    void* output,
    std::uint32_t outputSize) noexcept {
    auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, context, true);
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request); request.MinimumVersion = TYE_STRUCTURED_TASK_VERSION;
    request.MinimumStructSize = sizeof(TyeStructuredTaskHostV2);
    request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    request.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID;
    request.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    TyeStructuredTaskHostV2 api{}; TyeAbiModuleError error{};
    static_cast<void>(query.QueryExtension(query.Context, &request, &api, sizeof(api), &error));
    std::memcpy(output, &api, std::min<std::size_t>(outputSize, sizeof(api)));
}

void WriteSimulatedNextExtension(
    void* context,
    std::uint64_t,
    void* output,
    std::uint32_t outputSize) noexcept {
    SimulatedNextExtensionApi api{};
    api.StructSize = sizeof(api);
    api.InterfaceVersion = 1;
    api.InterfaceId = SimulatedNextExtensionInterfaceId;
    api.ContractHash = SimulatedNextExtensionContractHash;
    api.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    api.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
    api.Context = context;
    api.RoundTrip = &TestExtensionRoundTrip;
    std::memcpy(output, &api, std::min<std::size_t>(outputSize, sizeof(api)));
}

void Require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

class RejectHeapAllocations final {
public:
    RejectHeapAllocations() noexcept {
        async_stop_allocation_probe::Attempts = 0;
        async_stop_allocation_probe::Reject = true;
    }

    ~RejectHeapAllocations() {
        async_stop_allocation_probe::Reject = false;
    }

    RejectHeapAllocations(const RejectHeapAllocations&) = delete;
    RejectHeapAllocations& operator=(const RejectHeapAllocations&) = delete;

    [[nodiscard]] std::size_t Attempts() const noexcept {
        return async_stop_allocation_probe::Attempts;
    }
};

template <typename T>
void RequireError(const Result<T>& result, const char* code) {
    Require(!result.IsSuccess(), std::string{"expected failure: "} + code);
    Require(result.GetError().Code() == code,
            std::string{"unexpected error: "} + std::string(result.GetError().Code()));
}

ModuleGenerationOwner Owner(
    std::uint32_t index = 1,
    std::uint32_t generation = 1,
    std::uint64_t codeGeneration = 1) {
    return ModuleGenerationOwner{{index, generation}, codeGeneration};
}

WorldHandle World(
    std::uint32_t index = 1,
    std::uint32_t generation = 1) {
    return WorldHandle{index, generation};
}

AsyncRuntimeGrant Grant(
    std::uint64_t features = AllAsyncHostFeatures,
    AsyncScopeIdentity scope = AsyncScopeIdentity::World(World()),
    ModuleGenerationOwner owner = Owner(),
    std::uint32_t concurrency = 4,
    std::uint32_t nesting = 4,
    std::uint64_t workBudgetBytes = 1024,
    std::uint64_t resultBudgetBytes = 1024) {
    AsyncRuntimeGrant result;
    result.Scope = scope;
    result.GrantedFeatures = features;
    result.QueueDepth = 1;
    result.MaxAdmittedTasks = concurrency;
    result.MaxExecutingTasks = concurrency;
    result.MaxNestedDepth = nesting;
    result.WorkBudgetBytes = workBudgetBytes;
    result.ResultBudgetBytes = resultBudgetBytes;
    result.PackageRevision = 1;
    result.PolicyRevision = AsyncHostPolicyRevision;
    result.DeclarationHash = 11;
    result.ManifestFingerprint = 12;
    result.PlanInputFingerprint = 13;
    TestAttachHostSelection(result);
    result.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, result);
    return result;
}

ExecutionNodeId Node(
    std::uint64_t host,
    std::uint32_t slot,
    std::uint32_t expansion = 0) {
    return ExecutionNodeId{LogicalCommandId{host, slot, 1}, expansion};
}

AsyncWorkRequest WorkRequest(
    const std::shared_ptr<const void>& lifetime,
    ModuleGenerationOwner owner = Owner(),
    WorldHandle world = World(),
    std::uint64_t sequence = 1,
    std::size_t budget = 8) {
    return AsyncWorkRequest{
        owner,
        world,
        Node(100, 1),
        1,
        sequence,
        AsyncWorkKind::ExternalCompletion,
        false,
        budget,
        lifetime,
    };
}

AsyncTriggerBindingSpec TriggerBinding(
    const std::shared_ptr<const void>& lifetime,
    ModuleGenerationOwner owner = Owner(),
    WorldHandle world = World()) {
    return AsyncTriggerBindingSpec{
        MakeTypeId("test.async.trigger"),
        7,
        owner,
        world,
        Node(100, 1),
        ScopedCheckPoint{100, MakeTypeId("test.async.release")},
        {
            {Node(100, 2), AsyncTargetActivationPolicy::RequireSuccess},
            {Node(100, 3), AsyncTargetActivationPolicy::ObserveTerminal},
        },
        1,
        lifetime,
    };
}

AsyncArmRequest ArmRequest(
    ModuleGenerationOwner owner = Owner(),
    WorldHandle world = World(),
    std::uint64_t epoch = 1) {
    return AsyncArmRequest{
        owner,
        world,
        Node(100, 1),
        epoch,
        AsyncWorkKind::ExternalCompletion,
        false,
        8,
    };
}

bool HasDiagnostic(
    const AsyncRuntimeSnapshot& snapshot,
    AsyncDiagnosticKind kind) {
    return std::any_of(
        snapshot.Diagnostics.begin(), snapshot.Diagnostics.end(),
        [&](const auto& value) { return value.Kind == kind; });
}

bool HasTaskDiagnostic(
    const AsyncTaskGroupRuntimeSnapshot& snapshot,
    AsyncTaskDiagnosticKind kind) {
    return std::any_of(
        snapshot.Diagnostics.begin(), snapshot.Diagnostics.end(),
        [&](const auto& value) { return value.Kind == kind; });
}

void TestCAbiValidationMatrix() {
    AsyncCommandInvocationBinding binding;
    binding.Node = Node(501, 7);
    binding.Owner = Owner(3, 4, 5);
    binding.World = World(6, 7);
    binding.ExecutionSet = 8;
    binding.PlanGeneration = 9;
    binding.Partition = 10;
    binding.Epoch = 11;

    const TyeAbiExecutionIdentity identity{
        binding.ExecutionSet,
        binding.PlanGeneration,
        binding.Partition,
        binding.Epoch,
        binding.Node.Origin.Host,
        binding.Node.Origin.Slot,
        binding.Node.Origin.Generation,
        {{binding.Owner.Module.Index, binding.Owner.Module.Generation},
         binding.Owner.CodeGeneration},
        {static_cast<std::uint32_t>(binding.World.Identity),
         static_cast<std::uint32_t>(binding.World.Generation)},
        {TYE_ABI_ASYNC_SCOPE_WORLD, 0, binding.World.Identity,
         binding.World.Generation, {0}}};

    using IdentityMutation = void (*)(TyeAbiExecutionIdentity&);
    const std::array<IdentityMutation, 16> identityMutations{
        +[](TyeAbiExecutionIdentity& value) { ++value.ExecutionSet; },
        +[](TyeAbiExecutionIdentity& value) { ++value.PlanGeneration; },
        +[](TyeAbiExecutionIdentity& value) { ++value.Partition; },
        +[](TyeAbiExecutionIdentity& value) { ++value.Epoch; },
        +[](TyeAbiExecutionIdentity& value) { ++value.CommandHost; },
        +[](TyeAbiExecutionIdentity& value) { ++value.CommandSlot; },
        +[](TyeAbiExecutionIdentity& value) { ++value.CommandGeneration; },
        +[](TyeAbiExecutionIdentity& value) { ++value.Owner.Module.Index; },
        +[](TyeAbiExecutionIdentity& value) {
            ++value.Owner.Module.Generation;
        },
        +[](TyeAbiExecutionIdentity& value) {
            ++value.Owner.CodeGeneration;
        },
        +[](TyeAbiExecutionIdentity& value) { ++value.World.Index; },
        +[](TyeAbiExecutionIdentity& value) { ++value.World.Generation; },
        +[](TyeAbiExecutionIdentity& value) { ++value.AsyncScope.Kind; },
        +[](TyeAbiExecutionIdentity& value) { ++value.AsyncScope.Identity; },
        +[](TyeAbiExecutionIdentity& value) { ++value.AsyncScope.Generation; },
        +[](TyeAbiExecutionIdentity& value) {
            value.AsyncScope.Reserved[0] = 1;
        },
    };
    Require(detail::AsyncCAbiValidator::Execution(binding, identity).IsSuccess(),
            "valid C ABI execution identity was rejected");
    for (const auto mutate : identityMutations) {
        auto changed = identity;
        mutate(changed);
        Require(!detail::AsyncCAbiValidator::Execution(binding, changed),
                "a mutated C ABI execution identity was accepted");
    }
    TyeAbiAsyncWorkRequest work{};
    work.StructSize = sizeof(work);
    work.Kind = TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION;
    work.BudgetBytes = 64;
    work.DrainBeforeCommit = 1;
    Require(detail::AsyncCAbiValidator::WorkRequest(&work).IsSuccess(),
            "valid C ABI WorkRequest was rejected");
    const auto requireWorkRejected = [&](TyeAbiAsyncWorkRequest changed) {
        Require(!detail::AsyncCAbiValidator::WorkRequest(&changed),
                "invalid C ABI WorkRequest was accepted");
    };
    auto invalidWork = work;
    invalidWork.StructSize = sizeof(work) - 1;
    requireWorkRejected(invalidWork);
    invalidWork = work;
    invalidWork.Kind = 99;
    requireWorkRejected(invalidWork);
    invalidWork = work;
    invalidWork.DrainBeforeCommit = 2;
    requireWorkRejected(invalidWork);
    invalidWork = work;
    invalidWork.Reserved0 = 1;
    requireWorkRejected(invalidWork);
    for (std::size_t index = 0; index < std::size(work.Reserved); ++index) {
        invalidWork = work;
        invalidWork.Reserved[index] = 1;
        requireWorkRejected(invalidWork);
    }

    TyeAbiAsyncLocalStateRequest local{};
    local.StructSize = sizeof(local);
    local.Execution = identity;
    local.StateType = MakeTypeId("test.c_abi.validator.local");
    local.BudgetBytes = 8;
    Require(detail::AsyncCAbiValidator::LocalStateRequest(binding, &local)
                .IsSuccess(),
            "valid C ABI LocalStateRequest was rejected");
    auto invalidLocal = local;
    invalidLocal.StructSize = sizeof(local) - 1;
    Require(!detail::AsyncCAbiValidator::LocalStateRequest(
                binding, &invalidLocal),
            "short LocalState record was accepted");
    invalidLocal = local;
    invalidLocal.Reserved0 = 1;
    Require(!detail::AsyncCAbiValidator::LocalStateRequest(
                binding, &invalidLocal),
            "LocalState Reserved0 was accepted");
    for (std::size_t index = 0; index < std::size(local.Reserved); ++index) {
        invalidLocal = local;
        invalidLocal.Reserved[index] = 1;
        Require(!detail::AsyncCAbiValidator::LocalStateRequest(
                    binding, &invalidLocal),
                "LocalState Reserved field was accepted");
    }
    invalidLocal = local;
    invalidLocal.StateType = 0;
    Require(!detail::AsyncCAbiValidator::LocalStateRequest(
                binding, &invalidLocal),
            "zero LocalState type was accepted");
    for (const auto mutate : identityMutations) {
        invalidLocal = local;
        mutate(invalidLocal.Execution);
        Require(!detail::AsyncCAbiValidator::LocalStateRequest(
                    binding, &invalidLocal),
                "LocalState mutated execution identity was accepted");
    }

    TyeAbiAsyncAccessPartition access{};
    access.StructSize = sizeof(access);
    access.Mode = TYE_ABI_ACCESS_WRITE;
    access.Domain = 1;
    access.Provider = 2;
    access.Object = 3;
    access.Type = 4;
    access.Begin = 5;
    access.End = 6;
    Require(detail::AsyncCAbiValidator::AccessPartition(access).IsSuccess(),
            "valid C ABI access partition was rejected");
    auto invalidAccess = access;
    invalidAccess.StructSize = sizeof(access) - 1;
    Require(!detail::AsyncCAbiValidator::AccessPartition(invalidAccess),
            "short C ABI access partition was accepted");
    invalidAccess = access;
    invalidAccess.Mode = 2;
    Require(!detail::AsyncCAbiValidator::AccessPartition(invalidAccess),
            "unknown C ABI access mode was accepted");
    for (std::size_t index = 0; index < std::size(access.Reserved); ++index) {
        invalidAccess = access;
        invalidAccess.Reserved[index] = 1;
        Require(!detail::AsyncCAbiValidator::AccessPartition(invalidAccess),
                "access partition Reserved field was accepted");
    }
    invalidAccess = access;
    invalidAccess.End = invalidAccess.Begin;
    Require(!detail::AsyncCAbiValidator::AccessPartition(invalidAccess),
            "empty C ABI access range was accepted");

    TyeAbiAsyncTaskGroupRequest group{};
    group.StructSize = sizeof(group);
    group.Execution = identity;
    group.ParentAccess = &access;
    group.ParentAccessCount = 1;
    group.BudgetBytes = 8;
    Require(detail::AsyncCAbiValidator::TaskGroupRequest(binding, &group)
                .IsSuccess(),
            "valid C ABI TaskGroupRequest was rejected");
    auto invalidGroup = group;
    invalidGroup.StructSize = sizeof(group) - 1;
    Require(!detail::AsyncCAbiValidator::TaskGroupRequest(
                binding, &invalidGroup),
            "short TaskGroup record was accepted");
    invalidGroup = group;
    invalidGroup.Reserved0 = 1;
    Require(!detail::AsyncCAbiValidator::TaskGroupRequest(
                binding, &invalidGroup),
            "TaskGroup Reserved0 was accepted");
    invalidGroup = group;
    invalidGroup.Reserved1 = 1;
    Require(!detail::AsyncCAbiValidator::TaskGroupRequest(
                binding, &invalidGroup),
            "TaskGroup Reserved1 was accepted");
    for (std::size_t index = 0; index < std::size(group.Reserved); ++index) {
        invalidGroup = group;
        invalidGroup.Reserved[index] = 1;
        Require(!detail::AsyncCAbiValidator::TaskGroupRequest(
                    binding, &invalidGroup),
                "TaskGroup Reserved field was accepted");
    }
    invalidGroup = group;
    invalidGroup.ParentWork.Generation = 1;
    Require(!detail::AsyncCAbiValidator::TaskGroupRequest(
                binding, &invalidGroup),
            "partially-null ParentWork was accepted");
    invalidGroup = group;
    invalidGroup.ParentGroup.Provider = 1;
    Require(!detail::AsyncCAbiValidator::TaskGroupRequest(
                binding, &invalidGroup),
            "partially-null ParentGroup was accepted");
    for (const auto mutate : identityMutations) {
        invalidGroup = group;
        mutate(invalidGroup.Execution);
        Require(!detail::AsyncCAbiValidator::TaskGroupRequest(
                    binding, &invalidGroup),
                "TaskGroup mutated execution identity was accepted");
    }

    TyeAbiAsyncTaskRequest task{};
    task.StructSize = sizeof(task);
    task.Invoke = [](void*, std::uint32_t) -> std::uint32_t { return 1; };
    task.Access = &access;
    task.AccessCount = 1;
    task.BudgetBytes = 1;
    Require(detail::AsyncCAbiValidator::TaskRequest(&task).IsSuccess(),
            "valid C ABI TaskRequest was rejected");
    auto invalidTask = task;
    invalidTask.StructSize = sizeof(task) - 1;
    Require(!detail::AsyncCAbiValidator::TaskRequest(&invalidTask),
            "short Task record was accepted");
    invalidTask = task;
    invalidTask.Invoke = nullptr;
    Require(!detail::AsyncCAbiValidator::TaskRequest(&invalidTask),
            "Task record without Invoke was accepted");
    invalidTask = task;
    invalidTask.Flags = TYE_ABI_ASYNC_TASK_FLAG_ALL << 1;
    Require(!detail::AsyncCAbiValidator::TaskRequest(&invalidTask),
            "unknown C ABI Task flags were accepted");
    invalidTask = task;
    invalidTask.Reserved0 = 1;
    Require(!detail::AsyncCAbiValidator::TaskRequest(&invalidTask),
            "Task Reserved0 was accepted");
    for (std::size_t index = 0; index < std::size(task.Reserved); ++index) {
        invalidTask = task;
        invalidTask.Reserved[index] = 1;
        Require(!detail::AsyncCAbiValidator::TaskRequest(&invalidTask),
                "Task Reserved field was accepted");
    }

    const TyeAbiAsyncTriggerClaim claim{
        {0, 1, 2}, binding.Node.Origin.Host, binding.Node.Origin.Slot,
        binding.Node.Origin.Generation, 1, 2};
    Require(detail::AsyncCAbiValidator::TriggerClaim(claim).IsSuccess(),
            "valid C ABI TriggerClaim was rejected");
    auto invalidClaim = claim;
    invalidClaim.Trigger.Generation = 0;
    Require(!detail::AsyncCAbiValidator::TriggerClaim(invalidClaim),
            "partial TriggerClaim handle was accepted");
    invalidClaim = claim;
    invalidClaim.TargetHost = 0;
    Require(!detail::AsyncCAbiValidator::TriggerClaim(invalidClaim),
            "zero TriggerClaim target Host was accepted");
    invalidClaim = claim;
    invalidClaim.TargetGeneration = 0;
    Require(!detail::AsyncCAbiValidator::TriggerClaim(invalidClaim),
            "zero TriggerClaim target generation was accepted");
    invalidClaim = claim;
    invalidClaim.Sequence = 0;
    Require(!detail::AsyncCAbiValidator::TriggerClaim(invalidClaim),
            "zero TriggerClaim sequence was accepted");
    invalidClaim = claim;
    invalidClaim.ClaimRevision = 0;
    Require(!detail::AsyncCAbiValidator::TriggerClaim(invalidClaim),
            "zero C ABI TriggerClaim revision was accepted");

    for (std::uint32_t reason = TYE_ABI_ASYNC_CANCEL_EXPLICIT;
         reason <= TYE_ABI_ASYNC_CANCEL_NO_PROGRESS; ++reason) {
        Require(detail::AsyncCAbiValidator::CancelReason(reason).IsSuccess(),
                "known C ABI cancel reason was rejected");
    }
    Require(!detail::AsyncCAbiValidator::CancelReason(
                TYE_ABI_ASYNC_CANCEL_NO_PROGRESS + 1),
            "unknown C ABI cancel reason was accepted");

    TyeAbiAsyncResultView resultView{};
    resultView.StructSize = sizeof(resultView);
    Require(detail::AsyncCAbiValidator::ResultBorrow(
                binding, {0, 1, 2}, &identity, &resultView)
                .IsSuccess(),
            "valid C ABI ResultBorrow input was rejected");
    Require(!detail::AsyncCAbiValidator::ResultBorrow(
                binding, {0, 0, 2}, &identity, &resultView),
            "ResultBorrow accepted a partial Result handle");
    Require(!detail::AsyncCAbiValidator::ResultBorrow(
                binding, {0, 1, 2}, nullptr, &resultView),
            "ResultBorrow accepted a null execution identity");
    for (const auto mutate : identityMutations) {
        auto changed = identity;
        mutate(changed);
        Require(!detail::AsyncCAbiValidator::ResultBorrow(
                    binding, {0, 1, 2}, &changed, &resultView),
                "ResultBorrow accepted a mutated execution identity");
    }
    resultView.StructSize = sizeof(resultView) - 1;
    Require(!detail::AsyncCAbiValidator::ResultBorrow(
                binding, {0, 1, 2}, &identity, &resultView),
            "ResultBorrow accepted a short output record");
}

CommandAccessKey TaskAccessKey() {
    return CommandAccessKey{
        MakeTypeId("test.async.task.domain"),
        1,
        1,
        MakeTypeId("test.async.task.value")};
}

AsyncTaskGroupRequest TaskGroupRequest(
    const std::shared_ptr<const void>& lifetime,
    AsyncTaskGroupHandle parent = {},
    WorldHandle world = World()) {
    AsyncTaskGroupRequest request;
    request.Owner = parent.IsValid() ? ModuleGenerationOwner{} : Owner();
    request.World = parent.IsValid() ? WorldHandle{} : world;
    request.ParentCommand =
        parent.IsValid() ? LogicalCommandId{} : LogicalCommandId{300, 1, 1};
    request.ParentGroup = parent;
    request.ParentAccess.push_back(AsyncAccessPartition{
        TaskAccessKey(), CommandAccessMode::Write, 0, 100});
    request.BudgetBytes = 8;
    request.CodeLifetime = parent.IsValid() ? nullptr : lifetime;
    if (!parent.IsValid()) {
        request.ExecutionSet = 1;
        request.PlanGeneration = 1;
        request.Partition = 1;
        request.OriginEpoch = 7;
    }
    return request;
}

TyeAbiExecutionIdentity CAbiExecutionIdentity(CommandRunContext& context) noexcept;

struct ResultReviewFixture {
    std::shared_ptr<int> Code = std::make_shared<int>(5505);
    std::shared_ptr<AsyncAdmissionLedger> Ledger = std::make_shared<AsyncAdmissionLedger>();
    std::shared_ptr<AsyncExecutionRuntime> Runtime = std::make_shared<AsyncExecutionRuntime>(550501,
        AsyncRuntimeConfig{}, std::shared_ptr<AsyncProgressSignal>{}, Ledger);
    AsyncTriggerBindingSpec Spec = TriggerBinding(Code);
    AsyncTriggerBindingHandle Trigger;
    AsyncArmRequest Request = ArmRequest();
    ResultReviewFixture() {
        Spec.Targets = {{Node(100, 2), AsyncTargetActivationPolicy::RequireSuccess}};
        Spec.ExecutionSet = 71; Spec.Partition = 19;
        auto registered = Runtime->RegisterTriggerBinding(Spec);
        Require(registered.IsSuccess(), "Result review static Trigger registration failed."); Trigger = registered.Value();
        Request.ExecutionSet = 71; Request.PlanGeneration = 7; Request.Partition = 19;
        Request.ParentCommand = Spec.Producer.Origin; Request.Grant = Grant();
    }
    AsyncArmResult Open(bool typed) {
        auto armed = Runtime->ArmTrigger(Trigger, Request);
        Require(armed.IsSuccess(), "Result review original producer Arm failed.");
        AsyncResultPayload payload;
        if (typed) { payload.Type = MakeTypeId("test.result.review"); payload.Version = 1; payload.Bytes = {std::byte{0x55}}; }
        Require(Runtime->SignalCompletion(armed.Value().Token, armed.Value().Sequence, std::move(payload)).IsSuccess(),
            "Result review completion failed.");
        Require(Runtime->DrainCompletions().Completed == 1, "Result review completion did not publish.");
        return armed.Value();
    }
    auto Context() {
        const auto node = Spec.Targets.front().Target;
        return detail::CommandRunContextHostAccess::Create(node.Origin, {},
            {71, 2, node.Origin.Host, node.Origin.Slot, node.Origin.Generation}, {7, 19, Owner(), World()});
    }
    AsyncCommandInvocationBinding Binding(const AsyncTriggerSnapshot& selected) {
        AsyncCommandInvocationBinding binding;
        binding.Runtime = Runtime; binding.Node = Spec.Targets.front().Target; binding.Owner = Owner(); binding.World = World();
        binding.ExecutionSet = 71; binding.PlanGeneration = 7; binding.Partition = 19; binding.Epoch = 2;
        binding.Grant = Grant(); binding.GrantedFeatures = AllAsyncHostFeatures; binding.CodeLifetime = Code;
        binding.Targets.push_back({Spec.Trigger, Trigger, binding.Node, AsyncTargetActivationPolicy::RequireSuccess, selected, false});
        return binding;
    }
};

void TestResultSelectedOccurrence(std::string_view path) {
    ResultReviewFixture f;
    const auto first = f.Open(false);
    const auto selected = f.Runtime->QueryTrigger(f.Trigger); Require(selected.IsSuccess(), "Result selection was not captured.");
    auto context = f.Context(); detail::AsyncCommandInvocationScope invocation(context, f.Binding(selected.Value()));
    invocation.BeginCallback(nullptr);
    auto api = MakeCAbiAsyncCommandRunHost(context); TyeAbiModuleError error{};
    const auto consume = [&](std::uint64_t sequence) {
        if (path == "core") return AsyncCommandContext::AcceptTarget(context).IsSuccess();
        TyeAbiAsyncTriggerClaim claim{};
        const bool claimed = api.TriggerClaim(api.Context, f.Spec.Trigger, sequence, &claim, &error) != 0;
        if (claimed) Require(api.TriggerCommit(api.Context, claim, &error), "Result review actual C Commit failed.");
        return claimed;
    };
    Require(path == "core" || path == "c", "Unknown result selection path.");
    Require(consume(first.Sequence) && f.Runtime->ReapWork(first.Token), "Original selected occurrence was not consumable/reapable.");
    ++f.Request.OriginEpoch;
    const auto next = f.Open(false);
    Require(next.Sequence != first.Sequence, "Result review producer did not publish another occurrence.");
    const bool replayed = consume(next.Sequence);
    if (!replayed) Require(f.Runtime->ConsumeTrigger(f.Trigger, f.Spec.Targets.front().Target, next.Sequence).IsSuccess(),
        "Result review Host cleanup did not consume the independently new occurrence.");
    Require(invocation.Finish() && f.Runtime->ReapWork(next.Token) && f.Runtime->ReleaseTriggerBinding(f.Trigger),
        "Result selection fixture lost physical cleanup.");
    Require(f.Runtime->Snapshot().Work.empty() && f.Ledger->Snapshot().empty(), "Result selection fixture leaked fees or Work.");
    std::cout << "Result selected occurrence: path=" << path << " selected=" << first.Sequence << " next=" << next.Sequence
        << " replayed=" << replayed << '\n';
    Require(!replayed, "A callback consumed a later occurrence after its original selection was already committed.");
}

void TestResultAcceptCommitFailurePreservesBorrow() {
    for (const bool priorBorrow : {false, true}) {
    ResultReviewFixture f;
    const auto armed = f.Open(true);
    const auto selected = f.Runtime->QueryTrigger(f.Trigger); Require(selected && selected.Value().Result.IsValid(), "Result fixture has no payload.");
    auto context = f.Context(); detail::AsyncCommandInvocationScope invocation(context, f.Binding(selected.Value()));
    invocation.BeginCallback(nullptr);
    auto api = MakeCAbiAsyncCommandRunHost(context); TyeAbiModuleError error{}; TyeAbiAsyncTriggerClaim claim{};
    TyeAbiAsyncResultView borrowed{}; borrowed.StructSize = sizeof(borrowed);
    const auto result = selected.Value().Result;
    const TyeAbiOpaqueHandle handle{result.Index, result.Generation, result.Provider};
    const auto identity = CAbiExecutionIdentity(context);
    if (priorBorrow) Require(api.TriggerClaim(api.Context, f.Spec.Trigger, armed.Sequence, &claim, &error) &&
        api.ResultBorrow(api.Context, handle, &identity, MakeTypeId("test.result.review"), 1, &borrowed, &error) &&
        api.TriggerAbort(api.Context, claim, &error), "Result fixture could not preserve a legitimate original borrow.");
    struct Interleave { AsyncExecutionRuntime* Runtime; bool Fired = false; } interleave{f.Runtime.get()};
    async_stop_allocation_probe::BeforeAllocationContext = &interleave;
    async_stop_allocation_probe::BeforeAllocation = [](void* value) {
        auto& i = *static_cast<Interleave*>(value); i.Fired = true;
        // Real Host retirement interleaves after Claim and before the new
        // Borrow owner allocation. An existing borrow must prevent its reset.
        static_cast<void>(i.Runtime->PumpRetirement({}, {}, 0, true));
    };
    const auto accepted = AsyncCommandContext::AcceptTarget(context, MakeTypeId("test.result.review"), 1);
    async_stop_allocation_probe::BeforeAllocation = nullptr;
    async_stop_allocation_probe::BeforeAllocationContext = nullptr;
    const auto snapshot = f.Runtime->Snapshot();
    const auto retained = snapshot.Results.empty() ? 0 : snapshot.Results.front().Borrows;
    const auto reaped = f.Runtime->ReapWork(armed.Token);
    const bool released = priorBorrow && api.ResultRelease(api.Context, handle, &error) != 0;
    Require(invocation.Finish().IsSuccess(), "Result retirement interleave did not Finish its callback.");
    if (!reaped) Require(f.Runtime->ReapWork(armed.Token).IsSuccess(), "Last legitimate result borrow did not unblock Work retirement.");
    if (priorBorrow) Require(f.Runtime->ReleaseTriggerBinding(f.Trigger).IsSuccess(), "Result prior-borrow Trigger did not release.");
    Require(interleave.Fired &&
        f.Runtime->Snapshot().Work.empty() && f.Ledger->Snapshot().empty(), "Result commit interleave did not reach intended failure and cleanup.");
    std::cout << "Result Accept retirement: prior=" << priorBorrow << " accepted=" << bool(accepted)
        << " retained_borrows=" << retained << " reaped_before_release=" << bool(reaped)
        << " original_release=" << released << '\n';
    if (priorBorrow) Require(accepted && retained == 2 && !reaped && released,
        "Original legal borrow did not preserve its record/claim through Host retirement and callback return.");
    else Require(!accepted && accepted.GetError().Code() == "async.trigger_claim_stale" && retained == 0 && reaped,
        "Commit failure did not release only its newly prepared Result borrow.");
    }
}

void TestResultSelectedWorkScope() {
    ResultReviewFixture f;
    const auto first = f.Open(false);
    const auto selected = f.Runtime->QueryTrigger(f.Trigger); Require(selected.IsSuccess(), "Work scope selection missing.");
    auto context = f.Context(); detail::AsyncCommandInvocationScope invocation(context, f.Binding(selected.Value()));
    invocation.BeginCallback(nullptr);
    auto api = MakeCAbiAsyncCommandRunHost(context); TyeAbiModuleError error{}; TyeAbiAsyncTriggerClaim claim{};
    Require(api.TriggerClaim(api.Context, f.Spec.Trigger, first.Sequence, &claim, &error) &&
        api.TriggerCommit(api.Context, claim, &error) && f.Runtime->ReapWork(first.Token), "Work scope original selected occurrence failed.");
    ++f.Request.OriginEpoch;
    const auto next = f.Runtime->ArmTrigger(f.Trigger, f.Request);
    Require(next.IsSuccess(), "Work scope independently new producer did not arm.");
    const auto token = next.Value().Token;
    const TyeAbiOpaqueHandle handle{token.Index, token.Generation, token.Provider};
    TyeAbiAsyncWorkView view{}; view.StructSize = sizeof(view); const auto before = view;
    const bool queried = api.WorkQuery(api.Context, handle, &view, &error) != 0;
    const bool cancelled = api.WorkCancel(api.Context, handle, TYE_ABI_ASYNC_CANCEL_EXPLICIT, &error) != 0;
    const auto after = f.Runtime->QueryWork(token);
    if (!cancelled) Require(f.Runtime->CancelWork(token, AsyncCancelReason::Explicit).IsSuccess(), "Work scope Host cleanup cancellation failed.");
    Require(f.Runtime->ConsumeTrigger(f.Trigger, f.Spec.Targets.front().Target, next.Value().Sequence) &&
        invocation.Finish() && f.Runtime->ReapWork(token) && f.Runtime->ReleaseTriggerBinding(f.Trigger),
        "Work scope cleanup did not close original resources.");
    std::cout << "Selected Work scope: old=" << first.Sequence << " next=" << next.Value().Sequence
        << " queried=" << queried << " cancelled=" << cancelled << " next_state=" << static_cast<unsigned>(after.Value().State) << '\n';
    Require(after && f.Runtime->Snapshot().Work.empty() && f.Ledger->Snapshot().empty(), "Work scope fixture lost cleanup.");
    Require(!queried && !cancelled && !std::memcmp(&view, &before, sizeof(view)) && after.Value().State == AsyncWorkState::Running,
        "A callback used its previous Target selection to query or cancel a later Work sequence.");
}

void TestResultInheritedPublicationIdentity() {
    ResultReviewFixture f;
    f.Request.ExecutionSet = f.Request.PlanGeneration = f.Request.Partition = 0;
    const auto armed = f.Runtime->ArmTrigger(f.Trigger, f.Request);
    Require(armed.IsSuccess(), "Inherited publication identity fixture Arm failed.");
    const auto work = f.Runtime->QueryWork(armed.Value().Token);
    const auto trigger = f.Runtime->QueryTrigger(f.Trigger);
    const auto retired = f.Runtime->PumpRetirement(Owner(), World(), 16, true, 71, 7, 19);
    const auto remaining = f.Runtime->Snapshot();
    static_cast<void>(f.Runtime->PumpRetirement(Owner(), World(), 16, true));
    Require(work && trigger && f.Runtime->Snapshot().Work.empty() && f.Ledger->Snapshot().empty(),
        "Inherited identity positive controls or broad fixture cleanup failed.");
    std::cout << "Inherited Result publication identity: work_plan=" << work.Value().PlanGeneration
        << " trigger_plan=" << trigger.Value().PlanGeneration << " exact_reaped=" << retired.WorkReaped
        << " exact_triggers=" << retired.TriggersReleased << " remaining=" << remaining.Work.size() << '\n';
    Require(work.Value().ExecutionSet == 71 && work.Value().PlanGeneration == 7 && work.Value().Partition == 19 &&
        trigger.Value().PlanGeneration == 7 && retired.WorkReaped == 1 && retired.TriggersReleased == 1 && remaining.Work.empty(),
        "Arm reset the original inherited publication identity and escaped exact scope retirement.");
}

void TestTriggerRegistrationOwnerReturn(unsigned allocation) {
    Require(allocation < 2, "Unknown Trigger target-array allocation.");
    AsyncRuntimeConfig config;
    config.MaxTriggerBindings = 1;
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    AsyncExecutionRuntime runtime(560601, config, {}, admission);
    const auto initial = runtime.Snapshot();
    unsigned destroyed = 0;
    bool queriedFromDestructor = false;
    auto code = std::shared_ptr<int>(new int(5606), [&](int* value) noexcept {
        ++destroyed;
        std::cerr << "Code owner destructor entered; querying original runtime\n" << std::flush;
        const auto during = runtime.Snapshot();
        queriedFromDestructor = during.Triggers.empty() && during.Work.empty() && during.BudgetBytes == 0;
        std::cerr << "Code owner destructor returned\n" << std::flush;
        delete value;
    });
    std::weak_ptr<int> weak = code;
    auto binding = TriggerBinding(code);
    code.reset();
    async_stop_allocation_probe::RejectAfter = static_cast<int>(allocation);
    const auto rejected = runtime.RegisterTriggerBinding(std::move(binding));
    async_stop_allocation_probe::RejectAfter = -1;
    RequireError(rejected, "async.trigger_allocation_failed");
    const auto after = runtime.Snapshot();
    Require(destroyed == 1 && queriedFromDestructor && weak.expired() &&
        after.Triggers.empty() && after.Work.empty() && after.BudgetBytes == 0 &&
        after.Revision == initial.Revision && admission->Snapshot().empty(),
        "Trigger allocation rejection changed state or destroyed its code owner under the runtime lock.");

    auto nextCode = std::make_shared<int>(5607);
    const auto next = runtime.RegisterTriggerBinding(TriggerBinding(nextCode));
    Require(next && next.Value().Index == 0 && next.Value().Generation == 1,
        "Rejected Trigger registration consumed its sole slot or generation.");
    auto request = ArmRequest();
    request.ExecutionSet = 71; request.PlanGeneration = 7; request.Partition = 19;
    request.ParentCommand = Node(100, 1).Origin; request.Grant = Grant();
    const auto armed = runtime.ArmTrigger(next.Value(), std::move(request));
    Require(armed && armed.Value().Sequence == 1 && runtime.SignalCompletion(armed.Value().Token, armed.Value().Sequence) &&
        runtime.DrainCompletions().Completed == 1, "Trigger retry lost original legal admission/completion.");
    for (const auto target : {Node(100, 2), Node(100, 3)})
        Require(runtime.ConsumeTrigger(next.Value(), target, armed.Value().Sequence).IsSuccess(),
            "Trigger retry could not drain its original targets.");
    Require(runtime.ReapWork(armed.Value().Token) && runtime.ReleaseTriggerBinding(next.Value()) &&
        admission->Snapshot().empty() && runtime.Snapshot().BudgetBytes == 0,
        "Trigger registration retry retained a Work, Result, fee or code owner.");
    std::cout << "Trigger registration owner: allocation=" << allocation << " destructor_queries=1 once=1 no_partial_state=1 retry=1\n";
}

void TestLocalStateOwnerAndClaimCleanup() {
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    AsyncRuntimeConfig config; config.MaxLocalStates = 1;
    AsyncExecutionRuntime runtime(560602, config, {}, admission);
    const auto owner = Owner(); const auto scope = AsyncScopeIdentity::World(World());
    const auto command = Node(5606, 1).Origin;
    unsigned destroyed = 0; bool queriedOnRelease = false;
    auto code = std::shared_ptr<int>(new int(5606), [&](int* value) noexcept {
        ++destroyed; queriedOnRelease = runtime.Snapshot().LocalStates.empty(); delete value;
    });
    const auto grant = Grant(AllAsyncHostFeatures, scope, owner);
    AsyncLocalStateBinding binding{owner, scope, command, MakeTypeId("test.e06.local"), 17, 8,
        std::move(code), 71, 7, 19, grant};
    const auto local = runtime.BindLocalState(std::move(binding));
    Require(local.IsSuccess(), "E06 actual LocalState admission failed.");
    const auto first = runtime.ObserveLocalState(local.Value(), owner, scope, command);
    Require(first && first.Value().Value == 17 && first.Value().ExecutionSet == 71 &&
        first.Value().PlanGeneration == 7 && first.Value().Partition == 19 &&
        admission->Snapshot().size() == 1 && admission->Snapshot()[0].WorkBytes == 40,
        "E06 LocalState lost publication identity or checked base-plus-payload charge.");
    Require(!runtime.ObserveLocalState(local.Value(), Owner(9, 2, 9), scope, command) &&
        !runtime.ObserveLocalState(local.Value(), owner, AsyncScopeIdentity::Static(91, 1), command) &&
        !runtime.ClaimLocalState(local.Value(), owner, scope, Node(5606, 2).Origin, first.Value().StateRevision),
        "E06 LocalState crossed an owner, scope or Command boundary.");
    std::array<std::optional<AsyncLocalStateClaim>, 2> claims;
    std::latch start(1);
    const auto compete = [&](unsigned index) {
        start.wait();
        auto claimed = runtime.ClaimLocalState(local.Value(), owner, scope, command, first.Value().StateRevision);
        if (claimed) claims[index] = claimed.Value();
    };
    std::thread a(compete, 0), b(compete, 1); start.count_down(); a.join(); b.join();
    Require(bool(claims[0]) != bool(claims[1]), "E06 concurrent claims did not have exactly one winner.");
    const auto claim = claims[0] ? *claims[0] : *claims[1];
    Require(!runtime.ReleaseLocalState(local.Value()) && runtime.CancelLocalStateClaim(claim) &&
        !runtime.CommitLocalState(claim, 99), "E06 original claim release/Cancel/single-use rules failed.");
    const auto unchanged = runtime.ObserveLocalState(local.Value(), owner, scope, command);
    Require(unchanged && unchanged.Value().StateRevision == first.Value().StateRevision && unchanged.Value().Value == 17,
        "E06 rejected identities or cancelled claim changed state value or revision.");
    const auto next = runtime.ClaimLocalState(local.Value(), owner, scope, command, unchanged.Value().StateRevision);
    Require(next && runtime.CommitLocalState(next.Value(), 23), "E06 next legitimate claim/Commit failed.");
    const auto changed = runtime.ObserveLocalState(local.Value(), owner, scope, command);
    Require(changed && changed.Value().Value == 23 && changed.Value().StateRevision == unchanged.Value().StateRevision + 1 &&
        !runtime.ClaimLocalState(local.Value(), owner, scope, command, first.Value().StateRevision),
        "E06 revision failed to advance once or accepted an old observation.");
    const auto held = runtime.ClaimLocalState(local.Value(), owner, scope, command, changed.Value().StateRevision);
    const auto prepared = runtime.PrepareQuiesce(owner, scope);
    Require(held && prepared && runtime.CommitQuiesce(prepared.Value()) &&
        runtime.HasRetirementBlocker(owner, scope, 71, 7, 19) && destroyed == 0 &&
        admission->Snapshot().size() == 1, "E06 active claim lost its code/fee/retirement owner during Quiesce.");
    Require(runtime.CancelLocalStateClaim(held.Value()) &&
        runtime.PumpRetirement(owner, scope, 1, true, 71, 7, 19).RemainingBlockers == 0 &&
        destroyed == 1 && queriedOnRelease && admission->Snapshot().empty() &&
        !runtime.ObserveLocalState(local.Value(), owner, scope, command),
        "E06 last claim cancellation did not retire code/data/fees outside the original lock.");
    std::cout << "LocalState E06: exact_identity=1 claim_winners=1 cancel_no_commit=1 revision=1 claimed_quiesce_retained=1 last_return=1\n";
}

void TestE07ValidationWithoutAllocation(std::string_view path) {
    std::set_terminate([] {
        std::fputs("E07 validation terminated while reporting rejection\n", stderr);
        std::fflush(stderr);
        std::_Exit(86);
    });
    const auto node = Node(5707, 1);
    auto context = detail::CommandRunContextHostAccess::Create(node.Origin, {},
        {77, 1, node.Origin.Host, node.Origin.Slot, node.Origin.Generation}, {7, 3, Owner(), World()});
    AsyncCommandInvocationBinding binding;
    binding.Runtime = std::make_shared<AsyncExecutionRuntime>(570701);
    binding.Node = node; binding.Owner = Owner(); binding.World = World();
    binding.ExecutionSet = 77; binding.PlanGeneration = 7; binding.Partition = 3; binding.Epoch = 1;
    binding.Grant = Grant(); binding.GrantedFeatures = AllAsyncHostFeatures; binding.CodeLifetime = std::make_shared<int>(5707);
    const auto runtime = binding.Runtime;
    detail::AsyncCommandInvocationScope invocation(context, binding); invocation.BeginCallback(nullptr);
    const auto api = MakeCAbiAsyncCommandRunHost(context);
    const auto before = runtime->Snapshot();
    TyeAbiModuleError error{};
    TyeAbiAsyncWorkRequest request{}; // Invalid size, still a valid buffer.
    TyeAbiOpaqueHandle output{57, 7, 57}; const auto untouched = output;
    TyeAbiAsyncCompletionAdapter completion{}; const auto untouchedCompletion = completion;
    std::uint64_t sequence = 571; const auto untouchedSequence = sequence;
    TyeAbiExecutionIdentity execution{};
    TyeAbiAsyncLocalStateRequest local{};
    TyeAbiAsyncAccessPartition access{};
    TyeAbiAsyncAccessPartition validAccess{};
    validAccess.StructSize = sizeof(validAccess); validAccess.Mode = TYE_ABI_ACCESS_READ;
    validAccess.Domain = 1; validAccess.Provider = 1; validAccess.Object = 1; validAccess.Type = 1; validAccess.End = 8;
    TyeAbiAsyncTaskGroupRequest group{};
    TyeAbiAsyncTaskRequest task{};
    TyeAbiAsyncTriggerClaim claim{};
    TyeAbiAsyncResultView result{};
    bool rejected = false;
    async_stop_allocation_probe::Attempts = 0;
    async_stop_allocation_probe::Reject = true;
    try {
        if (path == "bridge") rejected = !api.TriggerArm(api.Context, 1, &request, &output, &sequence, &completion, &error);
        else if (path == "execution") rejected = !detail::AsyncCAbiValidator::Execution(binding, execution);
        else if (path == "work") rejected = !detail::AsyncCAbiValidator::WorkRequest(&request);
        else if (path == "local") rejected = !detail::AsyncCAbiValidator::LocalStateRequest(binding, &local);
        else if (path == "partition") rejected = !detail::AsyncCAbiValidator::AccessPartition(access);
        else if (path == "access") rejected = !detail::AsyncCAbiValidator::AccessTable(nullptr, 0);
        else if (path == "vector") rejected = !detail::AsyncCAbiValidator::AccessTable(&validAccess, 1);
        else if (path == "group") rejected = !detail::AsyncCAbiValidator::TaskGroupRequest(binding, &group);
        else if (path == "task") rejected = !detail::AsyncCAbiValidator::TaskRequest(&task);
        else if (path == "claim") rejected = !detail::AsyncCAbiValidator::TriggerClaim(claim);
        else if (path == "cancel") rejected = !detail::AsyncCAbiValidator::CancelReason(UINT32_MAX);
        else if (path == "result") rejected = !detail::AsyncCAbiValidator::ResultBorrow(binding, output, &execution, &result);
    } catch (...) { rejected = false; }
    async_stop_allocation_probe::Reject = false;
    const auto attempted = async_stop_allocation_probe::Attempts;
    Require(rejected && attempted == (path == "vector" ? 1u : 0u) && !std::memcmp(&output, &untouched, sizeof(output)) && sequence == untouchedSequence &&
        !std::memcmp(&completion, &untouchedCompletion, sizeof(completion)) && runtime->Snapshot().Revision == before.Revision,
        "E07 malformed input did not reject without allocation, output changes or runtime side effects.");
    if (path == "bridge") Require(std::string_view(error.Code) == "async.c_abi_struct_invalid",
        "E07 C rejection lost its original fixed error code.");
    Require(invocation.Finish().IsSuccess(), "E07 rejection lost invocation cleanup.");
    std::cout << "E07 validator: path=" << path << " rejected=1 allocations=" << attempted << " output_unchanged=1 state_unchanged=1\n";
}

void TestE07RuntimeErrorBoundary(std::string_view path) {
    std::set_terminate([] {
        std::fputs("E07 runtime rejection terminated inside a C boundary\n", stderr);
        std::fflush(stderr); std::_Exit(86);
    });
    const auto node = Node(5708, 1);
    auto context = detail::CommandRunContextHostAccess::Create(node.Origin, {},
        {78, 1, node.Origin.Host, node.Origin.Slot, node.Origin.Generation}, {7, 3, Owner(), World()});
    AsyncTaskGroupRuntime arena(570802);
    auto runtime = std::make_shared<AsyncExecutionRuntime>(570801);
    AsyncCommandInvocationBinding binding;
    binding.Runtime = runtime; binding.WorkerArena = &arena;
    binding.Node = node; binding.Owner = Owner(); binding.World = World();
    binding.ExecutionSet = 78; binding.PlanGeneration = 7; binding.Partition = 3; binding.Epoch = 1;
    binding.Grant = Grant(); binding.GrantedFeatures = AllAsyncHostFeatures; binding.CodeLifetime = std::make_shared<int>(5708);
    detail::AsyncCommandInvocationScope invocation(context, std::move(binding)); invocation.BeginCallback(nullptr);
    const auto api = MakeCAbiAsyncCommandRunHost(context); TyeAbiModuleError error{};
    TyeAbiOpaqueHandle local{}; TyeAbiAsyncLocalStateView claim{}; claim.StructSize = sizeof(claim);
    TyeStructuredTaskHostV2 tasks{}; TyeTaskGroup group{};
    if (path == "local") {
        TyeAbiAsyncLocalStateRequest request{}; request.StructSize = sizeof(request);
        request.Execution = CAbiExecutionIdentity(context); request.StateType = MakeTypeId("test.e07.boundary");
        Require(api.LocalBind(api.Context, &request, &local, &error), "E07 boundary Local admission failed.");
        TyeAbiAsyncLocalStateView observed{}; observed.StructSize = sizeof(observed);
        Require(api.LocalQuery(api.Context, local, &observed, &error) &&
            api.LocalClaim(api.Context, local, observed.StateRevision, &claim, &error), "E07 boundary Local claim failed.");
    } else if (path == "task" || path == "join") {
        const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        TyeAbiHostExtensionRequest request{}; request.StructSize = sizeof(request);
        request.MinimumVersion = TYE_STRUCTURED_TASK_VERSION; request.MinimumStructSize = sizeof(tasks);
        request.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; request.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
        request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
        Require(query.QueryExtension(query.Context, &request, &tasks, sizeof(tasks), &error), "E07 boundary Task table failed.");
        TyeTaskGroupRequestV1 begun{}; begun.StructSize = sizeof(begun); begun.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        Require(tasks.Begin(tasks.Header.Context, &begun, &group, &error), "E07 boundary Task group failed.");
    } else Require(path == "work", "Unknown E07 runtime boundary path.");
    TyeAbiAsyncWorkView output{}; output.StructSize = sizeof(output); const auto before = output;
    bool rejected = false, escaped = false;
    if (path == "join") Require(tasks.Join(tasks.Header.Context, group, 0, &error),
        "E07 initial Join failed before duplicate rejection.");
    async_stop_allocation_probe::Attempts = 0;
    async_stop_allocation_probe::Reject = true;
    try {
        if (path == "work") rejected = !api.WorkQuery(api.Context, {17, 1, 570801}, &output, &error);
        else if (path == "local") rejected = !api.LocalRelease(api.Context, local, &error);
        else if (path == "join") rejected = !tasks.Join(tasks.Header.Context, group, 0, &error);
        else rejected = !tasks.ReleaseGroup(tasks.Header.Context, group, &error);
    } catch (...) { escaped = true; }
    async_stop_allocation_probe::Reject = false;
    if (path == "local") Require(api.LocalCancelClaim(api.Context, local, claim.StateRevision, claim.ClaimRevision, &error) &&
        api.LocalRelease(api.Context, local, &error), "E07 boundary Local recovery failed.");
    if (path == "join") Require(std::string_view(error.Code) == "async.task_group_already_joined" &&
        async_stop_allocation_probe::Attempts == 0, "C duplicate Join rejection allocated or lost its original cause.");
    if (path == "join") Require(tasks.ReleaseGroup(tasks.Header.Context, group, &error), "E07 joined group release failed.");
    if (path == "task") Require(tasks.Join(tasks.Header.Context, group, 0, &error) &&
        tasks.ReleaseGroup(tasks.Header.Context, group, &error), "E07 boundary Task recovery failed.");
    Require(invocation.Finish().IsSuccess(), "E07 runtime boundary lost its original cleanup.");
    Require(arena.Snapshot().Groups.empty() && arena.Snapshot().BudgetBytes == 0,
        "C rejection recovery retained a group or budget.");
    std::cout << "E07 runtime boundary: path=" << path << " rejected=" << rejected << " escaped=" << escaped << '\n';
    Require(rejected && !escaped && !std::memcmp(&output, &before, sizeof(output)),
        "An internal error allocation escaped or terminated the actual C error boundary.");
}

namespace legacy_lane_wake_probe {
std::atomic<bool> HoldRefund{false}, RefundEntered{false}, ReleaseRefund{false};
std::atomic<unsigned> IdleCalls{0};
void Refund() noexcept {
    if (!HoldRefund.exchange(false)) return;
    RefundEntered = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!ReleaseRefund && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
}
void Idle() noexcept { IdleCalls.fetch_add(1); }
}

void TestLegacyLaneWakeUsesHostLimit() {
    using namespace legacy_lane_wake_probe;
    HoldRefund = true; RefundEntered = false; ReleaseRefund = false; IdleCalls = 0;
    struct Restore {
        ~Restore() {
            ReleaseRefund = true;
            async_task_group_runtime_test::SetTaskDispatcherRefundHook(nullptr);
            async_task_group_runtime_test::SetTaskDispatcherIdleHook(nullptr);
        }
    } restore;
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntime arena(571903, {.WorkerConcurrency = 1}, ledger);
    auto code = std::make_shared<int>(5719);
    auto starter = arena.BeginTaskGroup(TaskGroupRequest(code));
    Require(bool(starter), "Lane wake starter group failed.");
    AsyncTaskRequest initial;
    initial.Instance = code;
    initial.Invoke = +[](void*, const AsyncTaskContext&) noexcept { return true; };
    async_task_group_runtime_test::SetTaskDispatcherRefundHook(&Refund);
    Require(bool(arena.Submit(starter.Value(), std::move(initial))), "Lane wake starter Submit failed.");
    const auto refundDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!RefundEntered && std::chrono::steady_clock::now() < refundDeadline) std::this_thread::yield();
    Require(RefundEntered, "Lane wake missed the original dispatcher refund.");

    const auto node = Node(5719, 1);
    auto context = detail::CommandRunContextHostAccess::Create(node.Origin, {},
        {80, 1, node.Origin.Host, node.Origin.Slot, node.Origin.Generation}, {7, 3, Owner(), World()});
    AsyncCommandInvocationBinding binding;
    binding.WorkerArena = &arena; binding.Node = node; binding.Owner = Owner(); binding.World = World();
    binding.ExecutionSet = 80; binding.PlanGeneration = 7; binding.Partition = 3; binding.Epoch = 1;
    binding.Affinity = ExecutionAffinity::AnyWorker; binding.GrantedFeatures = AllAsyncHostFeatures;
    binding.Grant = Grant(AllAsyncHostFeatures, World(), Owner(), 4, 4, 65536);
    binding.CodeLifetime = code;
    detail::AsyncCommandInvocationScope invocation(context, std::move(binding));
    invocation.BeginCallback(nullptr);
    const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
    TyeAbiHostExtensionRequest extension{}; extension.StructSize = sizeof(extension);
    extension.MinimumVersion = TYE_STRUCTURED_TASK_VERSION; extension.MinimumStructSize = sizeof(TyeStructuredTaskHostV2);
    extension.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; extension.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    extension.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    TyeStructuredTaskHostV2 tasks{}; TyeAbiModuleError error{};
    Require(query.QueryExtension(query.Context, &extension, &tasks, sizeof(tasks), &error), "Lane wake C table failed.");
    TyeTaskGroupRequestV1 groupRequest{}; groupRequest.StructSize = sizeof(groupRequest);
    groupRequest.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
    TyeTaskGroup helped{};
    Require(tasks.Begin(tasks.Header.Context, &groupRequest, &helped, &error), "Lane wake C Begin failed.");
    struct Probe {
        std::thread::id Creator = std::this_thread::get_id();
        bool Helped = false, SawBothDispatchers = false;
        std::atomic<unsigned> LegacyCalls{0};
    };
    auto probe = std::make_shared<Probe>();
    auto payload = std::make_unique<std::shared_ptr<Probe>>(probe);
    TyeTaskRequestV2 task{}; task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
    task.Payload = {sizeof(TyeTaskPayloadV1), 0, payload.get(),
        +[](void* p) { delete static_cast<std::shared_ptr<Probe>*>(p); }, sizeof(Probe)};
    task.Invoke = +[](const TyeTaskInvocationV2* current) -> std::uint32_t {
        auto& p = **static_cast<std::shared_ptr<Probe>*>(current->Payload);
        p.Helped = std::this_thread::get_id() == p.Creator;
        async_task_group_runtime_test::SetTaskDispatcherIdleHook(&Idle);
        ReleaseRefund = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (IdleCalls < 2 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        p.SawBothDispatchers = IdleCalls >= 2;
        return p.SawBothDispatchers ? TYE_TASK_SUCCESS : TYE_TASK_FAILED;
    };
    TyeAbiTaskHandle submitted{};
    Require(tasks.Submit(tasks.Header.Context, helped, &task, &submitted, &error), "Lane wake C Submit failed.");
    payload.release();
    auto legacy = arena.BeginTaskGroup(TaskGroupRequest(code));
    Require(bool(legacy), "Lane wake legacy group failed.");
    AsyncTaskRequest queued;
    queued.Instance = probe;
    queued.Invoke = +[](void* p, const AsyncTaskContext&) noexcept {
        static_cast<Probe*>(p)->LegacyCalls.fetch_add(1); return true;
    };
    Require(bool(arena.Submit(legacy.Value(), std::move(queued))), "Lane wake legacy Submit failed.");
    Require(tasks.Join(tasks.Header.Context, helped, 0, &error), "Lane wake helped Join failed.");
    async_task_group_runtime_test::SetTaskDispatcherIdleHook(nullptr);
    async_task_group_runtime_test::SetTaskDispatcherRefundHook(nullptr);
    const auto wakeDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!probe->LegacyCalls && std::chrono::steady_clock::now() < wakeDeadline) std::this_thread::yield();
    const bool resumed = probe->LegacyCalls == 1;
    if (!resumed) static_cast<void>(arena.Cancel(legacy.Value()));
    static_cast<void>(arena.Join(legacy.Value()));
    Require(bool(arena.ReleaseTaskGroup(legacy.Value())), "Lane wake legacy cleanup failed.");
    Require(bool(arena.Join(starter.Value())) && bool(arena.ReleaseTaskGroup(starter.Value())), "Lane wake starter cleanup failed.");
    TyeTaskReclaimV1 reclaimed{}; reclaimed.StructSize = sizeof(reclaimed);
    Require(tasks.ReclaimPayload(tasks.Header.Context, submitted, &reclaimed, &error), "Lane wake original payload reclaim failed.");
    reclaimed.Payload.Drop(reclaimed.Payload.Object);
    Require(tasks.ReleaseGroup(tasks.Header.Context, helped, &error) && invocation.Finish(), "Lane wake original C group cleanup failed.");
    Require(probe->Helped && probe->SawBothDispatchers && arena.Snapshot().Groups.empty() &&
        arena.Snapshot().BudgetBytes == 0 && ledger->Snapshot().empty(), "Lane wake original helping/cleanup controls failed.");
    std::cout << "legacy lane wake: helped=1 idle=" << IdleCalls.load() << " legacy_calls=" << probe->LegacyCalls.load()
        << " final_groups=0 final_bytes=0\n";
    Require(resumed, "A Host group without a grant was stranded after its original invocation lane became available.");
}

void TestStructuredJoinLifecycle(std::string_view mode) {
    const bool capacity = mode == "capacity";
    AsyncTaskGroupRuntimeConfig config;
    config.MaxGroups = capacity ? 257 : 4;
    config.MaxTasksPerGroup = 1;
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntime arena(571002, config, ledger);
    const auto node = Node(5710, 1);
    auto context = detail::CommandRunContextHostAccess::Create(node.Origin, {},
        {80, 1, node.Origin.Host, node.Origin.Slot, node.Origin.Generation}, {7, 3, Owner(), World()});
    AsyncCommandInvocationBinding binding;
    binding.WorkerArena = &arena; binding.Node = node; binding.Owner = Owner(); binding.World = World();
    binding.ExecutionSet = 80; binding.PlanGeneration = 7; binding.Partition = 3; binding.Epoch = 1;
    binding.Affinity = ExecutionAffinity::SchedulerThread;
    binding.GrantedFeatures = AllAsyncHostFeatures;
    binding.Grant = Grant(AllAsyncHostFeatures, World(), Owner(), 4, 4, 65536);
    binding.CodeLifetime = std::make_shared<int>(5710);
    detail::AsyncCommandInvocationScope invocation(context, std::move(binding));
    invocation.BeginCallback(nullptr);
    const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
    TyeAbiHostExtensionRequest extension{}; extension.StructSize = sizeof(extension);
    extension.MinimumVersion = TYE_STRUCTURED_TASK_VERSION; extension.MinimumStructSize = sizeof(TyeStructuredTaskHostV2);
    extension.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; extension.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    extension.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    TyeStructuredTaskHostV2 tasks{}; TyeAbiModuleError error{};
    Require(query.QueryExtension(query.Context, &extension, &tasks, sizeof(tasks), &error), "Join lifecycle table failed.");
    const auto begin = [&] {
        TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        TyeTaskGroup group{};
        Require(tasks.Begin(tasks.Header.Context, &request, &group, &error), "Join lifecycle Begin failed.");
        return group;
    };
    const auto rejectDuplicate = [&](TyeTaskGroup group) {
        const auto before = arena.Snapshot();
        bool rejected = false; std::size_t allocations = 0;
        {
            RejectHeapAllocations heap;
            for (unsigned repeat = 0; repeat != 300; ++repeat) {
                if (tasks.Join(tasks.Header.Context, group, 0, &error) ||
                    std::string_view(error.Code) != "async.task_group_already_joined") break;
                rejected = repeat == 299;
            }
            allocations = heap.Attempts();
        }
        const auto after = arena.Snapshot();
        Require(rejected && allocations == 0 && after.Revision == before.Revision &&
            after.Groups.size() == before.Groups.size() && after.BudgetBytes == before.BudgetBytes,
            "Duplicate Join allocated, changed state or consumed another group's capacity.");
    };

    if (capacity) {
        std::vector<TyeTaskGroup> groups;
        for (unsigned i = 0; i != 257; ++i) groups.push_back(begin());
        TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        TyeTaskGroup output{17, 23, 29}; const auto unchanged = output;
        const auto before = arena.Snapshot();
        Require(!tasks.Begin(tasks.Header.Context, &request, &output, &error) &&
            !std::memcmp(&output, &unchanged, sizeof(output)) && arena.Snapshot().BudgetBytes == before.BudgetBytes,
            "Full group capacity changed output or retained a rejected reservation.");
        for (const auto group : groups) {
            Require(tasks.Join(tasks.Header.Context, group, 0, &error), "Configured capacity Join failed.");
            Require(tasks.ReleaseGroup(tasks.Header.Context, group, &error), "Configured capacity Release failed.");
        }
        // Capacity limits live groups; more than 256 lifetime admissions must reuse it.
        for (unsigned i = 0; i != 300; ++i) {
            const auto group = begin();
            Require(tasks.Join(tasks.Header.Context, group, 0, &error) &&
                tasks.ReleaseGroup(tasks.Header.Context, group, &error), "Released group capacity did not recover.");
        }
    } else {
        auto group = begin();
        if (mode == "success") {
            const auto other = begin();
            bool joined = false;
            {
                RejectHeapAllocations heap;
                joined = tasks.Join(tasks.Header.Context, group, 0, &error) != 0;
                Require(heap.Attempts() == 0, "Empty Join allocated after group admission.");
            }
            Require(joined, "First Join failed.");
            rejectDuplicate(group);
            Require(tasks.Join(tasks.Header.Context, other, 0, &error) &&
                tasks.ReleaseGroup(tasks.Header.Context, other, &error), "Duplicate Join blocked another group.");
        } else if (mode == "failed" || mode == "cancelled") {
            TyeTaskRequestV2 task{}; task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
            task.Payload.StructSize = sizeof(task.Payload);
            task.Invoke = mode == "failed"
                ? +[](const TyeTaskInvocationV2*) -> std::uint32_t { return TYE_TASK_FAILED; }
                : +[](const TyeTaskInvocationV2*) -> std::uint32_t { return TYE_TASK_CANCELLED; };
            TyeAbiTaskHandle submitted{};
            Require(tasks.Submit(tasks.Header.Context, group, &task, &submitted, &error), "Outcome Task Submit failed.");
            Require(!tasks.Join(tasks.Header.Context, group, 0, &error) &&
                std::string_view(error.Code) == (mode == "failed" ? "async.task_group_failed" : "async.task_group_cancelled"),
                "Join did not preserve the Task outcome.");
            rejectDuplicate(group);
        } else if (mode == "timeout") {
            struct Blocker { std::atomic<bool> Entered{false}, Release{false}; };
            auto blocker = std::make_shared<Blocker>();
            struct Unblock { std::shared_ptr<Blocker> B; ~Unblock() { B->Release = true; } } unblock{blocker};
            auto payload = std::make_unique<std::shared_ptr<Blocker>>(blocker);
            TyeTaskRequestV2 task{}; task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
            task.Payload = {sizeof(TyeTaskPayloadV1), 0, payload.get(),
                +[](void* value) { delete static_cast<std::shared_ptr<Blocker>*>(value); }, sizeof(Blocker) + sizeof(payload)};
            task.Invoke = +[](const TyeTaskInvocationV2* current) -> std::uint32_t {
                auto& state = **static_cast<std::shared_ptr<Blocker>*>(current->Payload); state.Entered = true;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!state.Release && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                return TYE_TASK_SUCCESS;
            };
            TyeAbiTaskHandle submitted{};
            Require(tasks.Submit(tasks.Header.Context, group, &task, &submitted, &error), "Timeout Task Submit failed.");
            const auto originalPayload = payload.release();
            const auto enteredDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!blocker->Entered && std::chrono::steady_clock::now() < enteredDeadline) std::this_thread::yield();
            Require(blocker->Entered, "Timeout Task did not enter.");
            for (unsigned attempt = 0; attempt != 2; ++attempt)
                Require(!tasks.Join(tasks.Header.Context, group, 1, &error) &&
                    std::string_view(error.Code) == "async.task_group_join_budget_exceeded",
                    "Unfinished Join was treated as a completed or still-owned attempt.");
            blocker->Release = true;
            Require(!tasks.Join(tasks.Header.Context, group, 0, &error) &&
                std::string_view(error.Code) == "async.task_group_cancelled", "Timed-out Join did not resume to physical exit.");
            rejectDuplicate(group);
            TyeTaskReclaimV1 reclaimed{}; reclaimed.StructSize = sizeof(reclaimed);
            Require(tasks.ReclaimPayload(tasks.Header.Context, submitted, &reclaimed, &error) &&
                reclaimed.Payload.Object == originalPayload, "Timeout payload was not returned to its original owner.");
            reclaimed.Payload.Drop(reclaimed.Payload.Object);
        } else Require(false, "Unknown structured Join lifecycle mode.");
        // Successful wait with a failed/cancelled task is still explicit Join.
        // Finish must release it rather than report an abandoned group.
    }
    Require(invocation.Finish().IsSuccess(), "Finished wait was mistaken for an abandoned group.");
    // Finish can hand final Drop ownership to the existing asynchronous cleanup
    // lane. It must retire autonomously, including failed/cancelled outcomes.
    const auto cleanupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((!arena.Snapshot().Groups.empty() || !ledger->Snapshot().empty()) &&
           std::chrono::steady_clock::now() < cleanupDeadline) std::this_thread::yield();
    Require(arena.Snapshot().Groups.empty() && arena.Snapshot().BudgetBytes == 0 && ledger->Snapshot().empty(),
        "Join lifecycle retained a group or admission budget.");
    std::cout << "structured Join: " << mode << " state_and_budget=clean\n";
}

void TestE07CompletionPreparationUnwind() {
    const auto node = Node(5709, 1);
    const auto code = std::make_shared<int>(5709);
    auto runtime = std::make_shared<AsyncExecutionRuntime>(570901);
    auto spec = TriggerBinding(code); spec.Producer = node; spec.ExecutionSet = 79; spec.Partition = 3;
    const auto trigger = runtime->RegisterTriggerBinding(spec); Require(trigger.IsSuccess(), "E07 completion Trigger failed.");
    auto request = ArmRequest(); request.Producer = node; request.ParentCommand = node.Origin;
    request.ExecutionSet = 79; request.PlanGeneration = 7; request.Partition = 3; request.OriginEpoch = 1; request.Grant = Grant();
    const auto arm = runtime->ArmTrigger(trigger.Value(), request); Require(arm.IsSuccess(), "E07 completion Arm failed.");
    auto context = detail::CommandRunContextHostAccess::Create(node.Origin, {},
        {79, 1, node.Origin.Host, node.Origin.Slot, node.Origin.Generation}, {7, 3, Owner(), World()});
    AsyncCommandInvocationBinding binding;
    binding.Runtime = runtime; binding.Node = node; binding.Owner = Owner(); binding.World = World();
    binding.ExecutionSet = 79; binding.PlanGeneration = 7; binding.Partition = 3; binding.Epoch = 1;
    binding.Grant = Grant(); binding.GrantedFeatures = AllAsyncHostFeatures; binding.CodeLifetime = code;
    binding.Producers.push_back({spec.Trigger, trigger.Value(), Owner(), World(), code});
    detail::AsyncCommandInvocationScope invocation(context, std::move(binding)); invocation.BeginCallback(nullptr);
    const auto api = MakeCAbiAsyncCommandRunHost(context); TyeAbiModuleError error{};
    const char payload = 'x'; bool rejected = false, escaped = false;
    async_stop_allocation_probe::Reject = true;
    try { rejected = !api.WorkComplete(api.Context, {arm.Value().Token.Index, arm.Value().Token.Generation, arm.Value().Token.Provider},
        arm.Value().Sequence, MakeTypeId("test.e07.payload"), 1, &payload, 1, &error); }
    catch (...) { escaped = true; }
    async_stop_allocation_probe::Reject = false;
    const auto after = runtime->QueryWork(arm.Value().Token);
    const auto pending = runtime->Snapshot().PendingCompletions;
    Require(rejected && !escaped && after && after.Value().State == AsyncWorkState::Running && pending == 0,
        "E07 C error containment stranded a successful completion preparation.");
    Require(runtime->SignalCompletion(arm.Value().Token, arm.Value().Sequence) && runtime->DrainCompletions().Completed == 1,
        "E07 failed C copy did not restore the original producer completion.");
    for (const auto target : {Node(100, 2), Node(100, 3)})
        Require(runtime->ConsumeTrigger(trigger.Value(), target, arm.Value().Sequence).IsSuccess(), "E07 completion recovery target failed.");
    Require(invocation.Finish() && runtime->ReapWork(arm.Value().Token) && runtime->ReleaseTriggerBinding(trigger.Value()),
        "E07 completion exception recovery lost final cleanup.");
    std::cout << "E07 completion preparation: rejected=1 escaped=0 pending=0 original_running=1 retry=1\n";
}

void TestTaskRejectedInstanceRetainsCode(std::string_view path) {
    AsyncTaskGroupRuntime runtime(540401, {.WorkerConcurrency = 1});
    auto code = std::make_shared<int>(5404);
    std::weak_ptr<int> weakCode = code;
    auto request = TaskGroupRequest(code);
    auto group = runtime.BeginTaskGroup(std::move(request));
    Require(group.IsSuccess(), "Rejected-instance group setup failed.");
    code.reset();
    if (path == "closed") Require(runtime.Join(group.Value()).IsSuccess(), "Rejected-instance closed-group setup failed.");
    bool enteredWithCode = false, keptCodeThroughRelease = false, released = false;
    unsigned destroyed = 0, invoked = 0;
    struct Instance { unsigned* Invoked; };
    AsyncTaskRequest task;
    task.Instance = std::shared_ptr<void>(new Instance{&invoked}, [&](void* value) noexcept {
        ++destroyed;
        enteredWithCode = !weakCode.expired();
        // Foreign instance/control-block destruction may reenter original
        // Host retirement. Observe the pin through that real nested return;
        // this is not a DSO-unmap counterexample or an invented body fence.
        static_cast<void>(runtime.Cancel(group.Value()));
        static_cast<void>(runtime.Join(group.Value()));
        released = runtime.ReleaseTaskGroup(group.Value()).IsSuccess();
        keptCodeThroughRelease = !weakCode.expired();
        delete static_cast<Instance*>(value);
    });
    task.Invoke = [](void* value, const AsyncTaskContext&) noexcept { ++*static_cast<Instance*>(value)->Invoked; return true; };
    if (path == "scheduler") task.RequiresSchedulerThread = true;
    else if (path == "record") async_task_group_runtime_test::FailNextTaskRecordPublish();
    else if (path == "dispatcher") async_task_group_runtime_test::FailNextTaskDispatcherPublish();
    else Require(path == "closed", "Unknown rejected-instance path.");
    const auto result = runtime.Submit(group.Value(), std::move(task));
    const auto expected = path == "scheduler" ? "async.task_scheduler_thread_dependency" :
        path == "closed" ? "async.task_group_admission_closed" : "async.task_allocation_failed";
    std::cout << "Rejected Task instance: path=" << path << " destroyed=" << destroyed
        << " entered_with_code=" << enteredWithCode << " release=" << released
        << " code_during_release=" << keptCodeThroughRelease << " expired_after=" << weakCode.expired()
        << " error=" << (result ? "none" : result.GetError().Code()) << '\n';
    Require(!result && result.GetError().Code() == expected && destroyed == 1 && released &&
        runtime.Snapshot().Groups.empty() && runtime.Snapshot().BudgetBytes == 0,
        "Rejected-instance fixture lost original failure/once cleanup/budget retirement.");
    Require(enteredWithCode && keptCodeThroughRelease && weakCode.expired() && invoked == 0,
        "Submit released its group code pin before the rejected callable destructor returned from Host retirement.");
}

void TestTaskActualFrame(std::string_view kind) {
    struct Observation { bool Before = false, Hidden = false, OperationHidden = false, Unchanged = false, Restored = false; unsigned Drops = 0; };
    struct Payload { std::shared_ptr<Observation> Seen; };
    auto seen = std::make_shared<Observation>();
    AsyncTaskGroupRuntime runtime(540402, {.WorkerConcurrency = 1});
    auto groupRequest = TaskGroupRequest(std::make_shared<int>(5404));
    AsyncTaskRequest task;
    if (kind == "native") {
        task.Instance = seen;
        task.Invoke = [](void* value, const AsyncTaskContext& context) noexcept {
            auto& s = *static_cast<Observation*>(value);
            s.Before = AsyncTaskGroupRuntime::IsCurrentTaskInvocation(context);
            {
                ResourceLoadInvocation other{};
                HostCallbackContext<ResourceLoadInvocation> callback(other, AllocateHostInvocationIdentity());
                s.Hidden = !AsyncTaskGroupRuntime::IsCurrentTaskInvocation(context);
            }
            {
                HostCallbackExecutionScope otherExecution;
                s.Hidden = s.Hidden && !AsyncTaskGroupRuntime::IsCurrentTaskInvocation(context);
            }
            s.Restored = AsyncTaskGroupRuntime::IsCurrentTaskInvocation(context);
            return true;
        };
    } else {
        Require(kind == "c", "Unknown Task actual-frame selector.");
        groupRequest.StructuredPayloads = true; groupRequest.CommandInvocation = AllocateHostInvocationIdentity();
        groupRequest.Grant = Grant();
        task.Payload = {new Payload{seen}, [](void* value) { auto* p = static_cast<Payload*>(value); ++p->Seen->Drops; delete p; }, sizeof(Payload)};
        task.CInvoke = [](const TyeTaskInvocationV2* invocation) -> std::uint32_t {
            auto& s = *static_cast<Payload*>(invocation->Payload)->Seen;
            TyeAbiModuleError error{};
            TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request);
            request.AccessMode = TYE_TASK_NO_SHARED_ACCESS; request.Parent = invocation->Self.Group;
            TyeTaskGroup child{};
            if (!invocation->Tasks->Begin(invocation->Tasks->Header.Context, &request, &child, &error)) return TYE_TASK_FAILED;
            TyeTaskGroupStatusV1 status{}; status.StructSize = sizeof(status);
            TyeAbiHostExtensionRequest query{}; query.StructSize = sizeof(query); query.MinimumVersion = TYE_STRUCTURED_TASK_VERSION;
            query.MinimumStructSize = sizeof(TyeStructuredTaskHostV2); query.Scope = TYE_ABI_HOST_SCOPE_TASK_RUN;
            query.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; query.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
            TyeStructuredTaskHostV2 table{};
            s.Before = invocation->Extensions.QueryExtension(invocation->Extensions.Context, &query, &table, sizeof(table), &error) &&
                invocation->Tasks->Query(invocation->Tasks->Header.Context, child, &status, &error);
            {
                ResourceLoadInvocation other{};
                HostCallbackContext<ResourceLoadInvocation> callback(other, AllocateHostInvocationIdentity());
                TyeStructuredTaskHostV2 output{}; const auto before = output;
                TyeTaskGroupStatusV1 childOutput{}; childOutput.StructSize = sizeof(childOutput); const auto childBefore = childOutput;
                s.Hidden = !invocation->Extensions.QueryExtension(invocation->Extensions.Context, &query, &output, sizeof(output), &error);
                s.OperationHidden = !invocation->Tasks->Query(invocation->Tasks->Header.Context, child, &childOutput, &error);
                s.Unchanged = !std::memcmp(&output, &before, sizeof(output)) && !std::memcmp(&childOutput, &childBefore, sizeof(childOutput));
            }
            s.Restored = invocation->Extensions.QueryExtension(invocation->Extensions.Context, &query, &table, sizeof(table), &error) &&
                invocation->Tasks->Query(invocation->Tasks->Header.Context, child, &status, &error);
            const auto joined = invocation->Tasks->Join(invocation->Tasks->Header.Context, child, 0, &error);
            const auto released = invocation->Tasks->ReleaseGroup(invocation->Tasks->Header.Context, child, &error);
            return joined && released ? TYE_TASK_SUCCESS : TYE_TASK_FAILED;
        };
    }
    auto group = runtime.BeginTaskGroup(std::move(groupRequest));
    Require(group.IsSuccess(), "Actual-frame Task group failed.");
    auto submitted = runtime.Submit(group.Value(), std::move(task));
    Require(submitted.IsSuccess(), "Actual-frame Task Submit failed.");
    Require(runtime.Join(group.Value()).IsSuccess(), "Actual-frame Task did not complete its legitimate child cleanup.");
    static_cast<void>(runtime.ReleaseTaskGroup(group.Value()));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (runtime.HasRetirementBlocker(Owner(), World()) && std::chrono::steady_clock::now() < until) {
        runtime.PumpRetirement(Owner(), World()); std::this_thread::yield();
    }
    std::cout << "Actual Task frame: kind=" << kind << " before=" << seen->Before << " hidden=" << seen->Hidden
        << " signed_operation_hidden=" << seen->OperationHidden << " unchanged=" << seen->Unchanged
        << " restored=" << seen->Restored << " drops=" << seen->Drops << '\n';
    Require(seen->Before && seen->Restored && !runtime.HasRetirementBlocker(Owner(), World()) &&
        (kind == "native" || seen->Drops == 1), "Actual-frame Task positive control or physical cleanup failed.");
    Require(seen->Hidden && (kind == "native" || (seen->OperationHidden && seen->Unchanged)),
        "A different actual callback frame inherited the parent Task's native or signed C table authority.");
}

void TestCommandActualFrame() {
    const auto node = Node(540404, 1);
    AsyncTaskGroupRuntime arena(540404);
    auto context = detail::CommandRunContextHostAccess::Create(node.Origin, {},
        {1, 7, node.Origin.Host, node.Origin.Slot, node.Origin.Generation}, {1, 1, Owner(), World()});
    AsyncCommandInvocationBinding binding;
    binding.WorkerArena = &arena; binding.Node = node; binding.Owner = Owner(); binding.World = World();
    binding.ExecutionSet = 1; binding.PlanGeneration = 1; binding.Partition = 1; binding.Epoch = 7;
    binding.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
    binding.Grant = Grant(binding.GrantedFeatures); binding.CodeLifetime = std::make_shared<int>(5404);
    detail::AsyncCommandInvocationScope scope(context, std::move(binding));
    scope.BeginCallback(nullptr);
    const auto extensions = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
    TyeAbiHostExtensionRequest query{}; query.StructSize = sizeof(query); query.MinimumVersion = TYE_STRUCTURED_TASK_VERSION;
    query.MinimumStructSize = sizeof(TyeStructuredTaskHostV2); query.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    query.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; query.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    TyeStructuredTaskHostV2 table{}; TyeAbiModuleError error{};
    Require(extensions.QueryExtension(extensions.Context, &query, &table, sizeof(table), &error),
        std::string("Command-frame legitimate query: ") + error.Code);
    TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
    TyeTaskGroup group{};
    Require(table.Begin(table.Header.Context, &request, &group, &error), "Command-frame legitimate group Begin failed.");
    {
        ResourceLoadInvocation original{};
        HostCallbackContext<ResourceLoadInvocation> wrapper(original, HostCallbackExecutionScope::CurrentIdentity());
        TyeTaskGroupStatusV1 status{}; status.StructSize = sizeof(status);
        Require(extensions.QueryExtension(extensions.Context, &query, &table, sizeof(table), &error) &&
            table.Query(table.Header.Context, group, &status, &error),
            "Wrappers of the same actual Command callback lost original authority.");
    }
    const auto probe = [&] {
        TyeStructuredTaskHostV2 output{}; const auto before = output;
        TyeTaskGroupStatusV1 status{}; status.StructSize = sizeof(status); const auto statusBefore = status;
        const bool hiddenQuery = !extensions.QueryExtension(extensions.Context, &query, &output, sizeof(output), &error);
        const bool hiddenTable = !table.Query(table.Header.Context, group, &status, &error);
        return hiddenQuery && hiddenTable && !std::memcmp(&output, &before, sizeof(output)) &&
            !std::memcmp(&status, &statusBefore, sizeof(status));
    };
    bool wrapperHidden = false, zeroHidden = false;
    {
        ResourceLoadInvocation other{};
        HostCallbackContext<ResourceLoadInvocation> callback(other, AllocateHostInvocationIdentity());
        wrapperHidden = probe();
    }
    { HostCallbackExecutionScope otherExecution; zeroHidden = probe(); }
    TyeTaskGroupStatusV1 status{}; status.StructSize = sizeof(status);
    const bool restored = extensions.QueryExtension(extensions.Context, &query, &table, sizeof(table), &error) &&
        table.Query(table.Header.Context, group, &status, &error);
    Require(table.Join(table.Header.Context, group, 0, &error) &&
        table.ReleaseGroup(table.Header.Context, group, &error) && scope.Finish(),
        "Command-frame legitimate Join/Release/Finish failed.");
    std::cout << "Actual Command frame: wrapper_hidden=" << wrapperHidden << " zero_hidden=" << zeroHidden
        << " restored=" << restored << '\n';
    Require(restored && arena.Snapshot().Groups.empty() && arena.Snapshot().BudgetBytes == 0,
        "Command-frame restoration or cleanup failed.");
    Require(wrapperHidden && zeroHidden, "Another actual callback inherited the parent Command's extension or signed Task table.");
}

void TestTaskRetentionReleaseAdmission() {
    AsyncTaskGroupRuntime runtime(540403);
    auto lifetime = std::make_shared<int>(5404);
    const auto before = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    std::latch start(1);
    std::atomic<unsigned> failures{0}, completed{0};
    std::string firstError;
    std::mutex errorMutex;
    auto run = [&] {
        start.wait();
        for (unsigned i = 0; i < 512; ++i) {
            auto request = TaskGroupRequest(lifetime);
            request.StructuredPayloads = true;
            request.CommandInvocation = AllocateHostInvocationIdentity();
            request.Grant = Grant();
            auto group = runtime.BeginTaskGroup(std::move(request));
            if (!group) {
                ++failures;
                std::scoped_lock lock(errorMutex);
                if (firstError.empty()) firstError = group.GetError().Code();
                continue;
            }
            if (!runtime.Join(group.Value()) || !runtime.ReleaseTaskGroup(group.Value())) {
                ++failures;
                std::scoped_lock lock(errorMutex);
                if (firstError.empty()) firstError = "join_or_release_failed";
            } else ++completed;
        }
    };
    std::thread first(run), second(run);
    start.count_down(); first.join(); second.join();
    const auto after = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    const auto snapshot = runtime.Snapshot();
    std::cout << "Retention release/admission: completed=" << completed << " failures=" << failures
        << " error=" << firstError << " logical_failure_delta=" << after.LogicalCapacityFailures - before.LogicalCapacityFailures
        << " reserved=" << after.Reserved << " resident=" << after.Resident << '\n';
    Require(snapshot.Groups.empty() && snapshot.BudgetBytes == 0 && after.Reserved == before.Reserved &&
        after.Resident == before.Resident, "Empty TaskGroup retirement left physical or budget owners.");
    Require(completed != 0 && (firstError.empty() || firstError == "async.source_cleanup_retention_exhausted"),
        "Retention concurrency fixture did not reach its intended admission and retirement paths.");
    Require(failures == 0 && completed == 1024 && after.LogicalCapacityFailures == before.LogicalCapacityFailures,
        "Concurrent empty groups observed a taken-but-not-refunded retention reservation.");
}

void TestExecutorCallbackReentry() {
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        Executor executor;
        struct Probe {
            Executor* Host;
            CompiledExecutionGraph* Graph = nullptr;
            ActiveExecutionSet* Execution = nullptr;
            std::atomic<unsigned> Calls{0};
            std::uint64_t Epochs[2]{};
            std::uint64_t CallerEpoch = 0;
            std::uint64_t PreparedIdentity = 0;
            bool Check() {
                const auto graph = Host->Execute(*Graph, {});
                const auto set = Host->Execute(*Execution, {});
                return graph.CoreFatal && set.CoreFatal &&
                    graph.StopReason == ExecutionStopReason::CallbackReentryRejected &&
                    set.StopReason == ExecutionStopReason::CallbackReentryRejected &&
                    graph.Executed == 0 && set.Executed == 0 &&
                    Execution->CurrentOperation() == ActiveExecutionOperation::Idle &&
                    Execution->ExecutionIdentity == PreparedIdentity;
            }
        };
        auto probe = std::make_shared<Probe>(); probe->Host = &executor;
        CommandPackage<SchedulerCommand> package;
        package.SourceHost = 19391; package.SourceRevision = 1;
        SchedulerCommand leaf; leaf.Name = "Reentry.Target"; leaf.Owner = Owner(); leaf.Instance = probe;
        leaf.Invoke = [](void* p, CommandRunContext& context) noexcept {
            auto& probe = *static_cast<Probe*>(p);
            const auto index = probe.Calls.fetch_add(1);
            if (index < 2) probe.Epochs[index] = context.Execution().Epoch;
            return CommandResult::Success();
        };
        package.Nodes.push_back({Node(19391, 1), leaf});
        auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
        Require(graph.IsSuccess(), "reentry target graph compile");
        ExecutionPartitionPlan partition; partition.Id = {19391}; partition.Fingerprint = {19391};
        partition.Commands = package; partition.Mode = mode;
        const PlanUnitId unitId{19391, 1, 1};
        const PlanUnitRevision revision{1};
        const ExecutionPlanVersion version{1, 1, 1};
        auto unit = RuntimePlanUnit::Create(unitId, revision,
            MakePlanUnitFingerprint(unitId, revision, version, package, RuntimePlanValidationMode::Inherit),
            version, std::nullopt, package);
        Require(unit.IsSuccess(), "reentry target unit");
        partition.Units.push_back(unit.Value());
        auto compiled = executor.Compile(partition);
        Require(compiled.IsSuccess(), "reentry target partition compile");
        ActiveExecutionSet execution; execution.PlanGeneration = 1; execution.Mode = mode;
        execution.Partitions.push_back(compiled.Value());
        Require(executor.PrepareExecutionOrder(execution).IsSuccess(), "reentry execution order");
        probe->Graph = &graph.Value(); probe->Execution = &execution;
        probe->PreparedIdentity = execution.ExecutionIdentity;
        Require(probe->PreparedIdentity != 0, "reentry target must have its E01 preparation identity");
        auto caller = package;
        caller.Nodes.front().Command.Invoke = [](void* p, CommandRunContext& context) noexcept {
            static_cast<Probe*>(p)->CallerEpoch = context.Execution().Epoch;
            return static_cast<Probe*>(p)->Check() ? CommandResult::Success() :
                CommandResult::Failure(Severity::RecoverableError, "test.reentry", "Command reentry was not state-free");
        };
        auto callerGraph = executor.Compile(caller, AmbiguousAccessPolicy::Reject, false, mode);
        Require(callerGraph.IsSuccess(), "reentry caller compile");
        const auto called = executor.Execute(callerGraph.Value(), {});
        Require(called.Executed == 1 && !called.Failed && !probe->Calls, "actual Command reentry refusal");
        AsyncTaskGroupRuntime tasks(19391, {.WorkerConcurrency = 1});
        auto group = tasks.BeginTaskGroup(TaskGroupRequest(probe));
        Require(group.IsSuccess(), "reentry Task group");
        AsyncTaskRequest task; task.Instance = probe;
        task.Invoke = [](void* p, const AsyncTaskContext&) noexcept {
            return AsyncTaskGroupRuntime::HasActiveTaskInvocation() && static_cast<Probe*>(p)->Check();
        };
        Require(tasks.Submit(group.Value(), std::move(task)).IsSuccess(), "reentry Task submit");
        Require(tasks.Join(group.Value(), 1000000000).IsSuccess(), "single-worker reentry Task join");
        Require(tasks.ReleaseTaskGroup(group.Value()).IsSuccess(), "reentry Task release");
        Require(!probe->Calls, "rejected entry invoked target");
        const auto topGraph = executor.Execute(graph.Value(), {});
        const auto topSet = executor.Execute(execution, {});
        Require(topGraph.Executed == 1 && !topGraph.CoreFatal && topSet.Executed == 1 &&
            !topSet.CoreFatal && probe->Calls == 2 && probe->Epochs[0] == probe->CallerEpoch + 1 &&
            probe->Epochs[1] == probe->CallerEpoch + 2,
            "reentry refusal changed epoch or poisoned later top-level execution");
    }
}

struct CounterTask final {
    std::atomic<std::size_t>* Runs = nullptr;
    bool Success = true;
};

bool RunCounterTask(void* storage, const AsyncTaskContext& context) noexcept {
    auto& task = *static_cast<CounterTask*>(storage);
    if (context.IsCancellationRequested()) return true;
    task.Runs->fetch_add(1, std::memory_order_relaxed);
    return task.Success;
}

AsyncTaskRequest CounterTaskRequest(
    std::atomic<std::size_t>& runs,
    std::uint64_t begin,
    std::uint64_t end,
    CommandAccessMode mode = CommandAccessMode::Write,
    bool success = true) {
    AsyncTaskRequest request;
    request.Instance =
        std::make_shared<CounterTask>(CounterTask{&runs, success});
    request.Invoke = &RunCounterTask;
    request.Access.push_back(
        AsyncAccessPartition{TaskAccessKey(), mode, begin, end});
    request.BudgetBytes = 1;
    return request;
}

std::atomic<bool> GroupIdleEntered{false}, GroupIdleRelease{false}, GroupIdleExited{false};

void PauseFirstGroupIdle() noexcept {
    if (GroupIdleEntered.exchange(true)) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!GroupIdleRelease.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    GroupIdleExited.store(true);
}

void TestBoundedGroupDispatchers() {
    auto lifetime = std::make_shared<int>(1);
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntime workers(88001, {.WorkerConcurrency = 2}, ledger);
    auto request = TaskGroupRequest(lifetime);
    request.Grant = Grant(AllAsyncHostFeatures, request.World, request.Owner, 4);
    const auto wait = [](auto ready, const char* message) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        Require(ready(), message);
    };
    {
        auto group = workers.BeginTaskGroup(request);
        Require(group.IsSuccess(), "idle dispatcher group failed");
        auto runs = std::make_shared<std::atomic<std::size_t>>(0);
        const auto idleTask = [&](std::uint64_t begin) {
            AsyncTaskRequest task;
            task.Instance = runs;
            task.Access = {{TaskAccessKey(), CommandAccessMode::Write, begin, begin + 10}};
            task.Invoke = [](void* data, const AsyncTaskContext&) noexcept {
                static_cast<std::atomic<std::size_t>*>(data)->fetch_add(1);
                return true;
            };
            return task;
        };
        GroupIdleEntered = false; GroupIdleRelease = false; GroupIdleExited = false;
        async_task_group_runtime_test::SetTaskDispatcherIdleHook(&PauseFirstGroupIdle);
        struct Cleanup {
            ~Cleanup() { GroupIdleRelease = true; async_task_group_runtime_test::SetTaskDispatcherIdleHook(nullptr); }
        } cleanup;
        Require(workers.Submit(group.Value(), idleTask(0)).IsSuccess(), "idle first submit failed");
        wait([] { return GroupIdleEntered.load(); }, "dispatcher never entered idle epilogue");
        Require(workers.Query(group.Value()).Value().Dispatchers == 0, "idle owner did not return its slot");
        auto interleaved = workers.Submit(group.Value(), idleTask(10));
        Require(interleaved.IsSuccess(), interleaved ? "" : "idle interleaved submit failed: " + std::string(interleaved.GetError().Code()));
        wait([&] { return *runs == 2; }, "new Submit lost wakeup during old dispatcher epilogue");
        GroupIdleRelease = true;
        wait([] { return GroupIdleExited.load(); }, "old dispatcher epilogue did not finish");
        Require(workers.Join(group.Value()).IsSuccess() && workers.ReleaseTaskGroup(group.Value()).IsSuccess(), "idle group release failed");
    }
    struct Probe {
        std::atomic<unsigned> Entered{0}, Running{0}, Maximum{0}, Completed{0};
        std::atomic<bool> Release{false};
    };
    const auto task = [](const std::shared_ptr<Probe>& probe) {
        AsyncTaskRequest result;
        result.Instance = probe;
        result.Access = {{TaskAccessKey(), CommandAccessMode::Read, 0, 100}};
        result.Invoke = [](void* data, const AsyncTaskContext& context) noexcept {
            auto& state = *static_cast<Probe*>(data);
            const auto running = state.Running.fetch_add(1) + 1;
            auto maximum = state.Maximum.load();
            while (maximum < running && !state.Maximum.compare_exchange_weak(maximum, running)) {}
            state.Entered.fetch_add(1);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!state.Release && !context.IsCancellationRequested() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            state.Running.fetch_sub(1); state.Completed.fetch_add(1);
            return state.Release.load();
        };
        return result;
    };
    {
        auto probe = std::make_shared<Probe>();
        auto group = workers.BeginTaskGroup(request);
        Require(group.IsSuccess(), "bounded dispatcher group failed");
        for (unsigned i=0; i<3; ++i) Require(workers.Submit(group.Value(), task(probe)).IsSuccess(), "bounded dispatcher submit failed");
        wait([&] { return probe->Entered >= 2; }, "same group did not run without Host Join");
        auto other = workers.BeginTaskGroup(request);
        Require(other.IsSuccess() && workers.Submit(other.Value(), task(probe)).IsSuccess(), "cross-group dispatch failed");
        const auto active = workers.Query(group.Value());
        Require(active && active.Value().Dispatchers == 2 && probe->Entered == 2 && ledger->Snapshot().front().ConcurrentTasks == 4,
            "dispatcher slots exceeded worker bound or lost shared grant charge");
        Require(!workers.Submit(other.Value(), task(probe)), "cross-group owner grant exceeded its limit");
        probe->Release = true;
        wait([&] { return probe->Completed == 4; }, "background tasks needed Host Join to progress");
        Require(probe->Maximum == 2 && workers.Join(group.Value()).IsSuccess() && workers.ReleaseTaskGroup(group.Value()).IsSuccess() &&
            workers.Join(other.Value()).IsSuccess() && workers.ReleaseTaskGroup(other.Value()).IsSuccess(), "bounded group completion/release failed");
    }
    {
        auto probe = std::make_shared<Probe>();
        auto group = workers.BeginTaskGroup(request);
        Require(group.IsSuccess() && workers.Submit(group.Value(), task(probe)).IsSuccess(), "extra lane fault fixture failed");
        wait([&] { return probe->Entered == 1; }, "first lane did not start");
        const auto before = workers.Snapshot();
        const auto charged = ledger->Snapshot();
        async_task_group_runtime_test::FailNextTaskDispatcherPublish();
        Require(!workers.Submit(group.Value(), task(probe)), "extra lane enqueue failure accepted task");
        const auto after = workers.Snapshot();
        const auto refunded = ledger->Snapshot();
        Require(after.Revision == before.Revision && after.BudgetBytes == before.BudgetBytes && after.QueuedTasks == before.QueuedTasks &&
            after.Groups.front().Tasks.size() == before.Groups.front().Tasks.size() && after.Groups.front().Dispatchers == 1 &&
            refunded.front().ConcurrentTasks == charged.front().ConcurrentTasks && refunded.front().WorkBytes == charged.front().WorkBytes &&
            probe->Entered == 1, "extra lane failure modified existing task, slots or reservations");
        probe->Release = true;
        Require(workers.Join(group.Value()).IsSuccess() && workers.ReleaseTaskGroup(group.Value()).IsSuccess(), "fault fixture release failed");
    }
    Require(ledger->Snapshot().empty(), "drain tests retained grant reservations");
}

void TestTaskSubmissionFailuresAreStateFree() {
    auto lifetime = std::make_shared<int>(1);
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntimeConfig config;
    config.MaxGroups = 1;
    config.MaxTasksPerGroup = 4;
    config.MaxQueuedTasks = 4;
    AsyncTaskGroupRuntime runtime(4'901, config, admission);
    auto groupRequest = TaskGroupRequest(lifetime);
    groupRequest.Grant = Grant(
        AsyncHostFeatureBit(AsyncHostFeature::TaskGroup),
        groupRequest.World, groupRequest.Owner);
    const auto group = runtime.BeginTaskGroup(std::move(groupRequest));
    Require(group.IsSuccess(), "fault-injection TaskGroup did not begin");

    const auto baseline = runtime.Snapshot();
    const auto baselineAdmission = admission->Snapshot();
    const auto baselineRetained =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(baseline.Groups.size() == 1 &&
                baseline.Groups.front().Tasks.empty() &&
                baselineAdmission.size() == 1,
            "fault-injection TaskGroup baseline was not stable");

    std::atomic<std::size_t> runs{0};
    const auto requireUnchanged = [&](std::string_view phase) {
        const auto snapshot = runtime.Snapshot();
        const auto ledger = admission->Snapshot();
        const auto retained =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        Require(
            snapshot.Revision == baseline.Revision &&
                snapshot.BudgetBytes == baseline.BudgetBytes &&
                snapshot.QueuedTasks == baseline.QueuedTasks &&
                snapshot.Groups.size() == 1 &&
                snapshot.Groups.front().PendingTasks == 0 &&
                snapshot.Groups.front().Dispatchers == 0 &&
                snapshot.PhysicalShells == 0 && snapshot.PhysicalOwners == 0 &&
                snapshot.Groups.front().Tasks.empty() &&
                ledger.size() == baselineAdmission.size() &&
                ledger.front().WorkBytes == baselineAdmission.front().WorkBytes &&
                ledger.front().ConcurrentTasks ==
                    baselineAdmission.front().ConcurrentTasks &&
                ledger.front().ActiveReservations ==
                    baselineAdmission.front().ActiveReservations &&
                retained.Reserved == baselineRetained.Reserved &&
                retained.Resident == baselineRetained.Resident &&
                runs.load(std::memory_order_acquire) == 0,
            "failed Task admission changed Host state during " +
                std::string(phase));
    };

    async_task_group_runtime_test::FailNextTaskRecordPublish();
    Require(!runtime.Submit(
                 group.Value(), CounterTaskRequest(runs, 0, 10)),
            "faulted Task record publication unexpectedly succeeded");
    requireUnchanged("record publication");

    async_task_group_runtime_test::FailNextTaskDispatcherPublish();
    Require(!runtime.Submit(
                 group.Value(), CounterTaskRequest(runs, 0, 10)),
            "faulted Task dispatcher publication unexpectedly succeeded");
    requireUnchanged("dispatcher publication");

    Require(runtime.Submit(
                group.Value(), CounterTaskRequest(runs, 0, 10)).IsSuccess(),
            "Task admission did not recover after injected failures");
    Require(runtime.Join(group.Value()).IsSuccess() &&
                runs.load(std::memory_order_acquire) == 1,
            "group dispatchers did not execute the committed Task once");
    Require(runtime.ReleaseTaskGroup(group.Value()).IsSuccess(),
            "fault-injection TaskGroup did not release");
    Require(admission->Snapshot().empty(),
            "Task admission reservations survived terminal release");
}

void TestTaskGroupStopPathsDoNotAllocate() {
    AsyncTaskGroupRuntimeConfig config;
    config.MaxGroups = 4;
    config.MaxTasksPerGroup = 2;
    config.MaxNestingDepth = 4;
    config.MaxDiagnostics = 8;
    config.MaxJoinNanoseconds = 1'000'000;

    auto lifetime = std::make_shared<int>(101);
    std::weak_ptr<int> lifetimeProbe = lifetime;
    AsyncTaskGroupRuntime runtime(4'902, config);
    auto parent = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(parent.IsSuccess(),
            "allocation-free cancellation parent did not begin");
    auto child =
        runtime.BeginTaskGroup(TaskGroupRequest(lifetime, parent.Value()));
    Require(child.IsSuccess(),
            "allocation-free cancellation groups did not begin");
    lifetime.reset();

    bool cancelled = false;
    std::size_t cancelAllocations = 0;
    {
        RejectHeapAllocations guard;
        cancelled = runtime.Cancel(
            parent.Value(), AsyncCancelReason::Quiesce).IsSuccess();
        cancelAllocations = guard.Attempts();
    }
    Require(cancelled && cancelAllocations == 0,
            "TaskGroup cancellation allocated while walking fixed slots");

    AsyncRetirementPumpReport cancelledRetirement;
    std::size_t retirementAllocations = 0;
    {
        RejectHeapAllocations guard;
        cancelledRetirement = runtime.PumpRetirement(Owner(), World());
        retirementAllocations = guard.Attempts();
    }
    Require(
        retirementAllocations == 0 &&
            cancelledRetirement.WorkReaped == 2 &&
            cancelledRetirement.RemainingBlockers == 0 &&
            lifetimeProbe.expired(),
        "allocation-free retirement did not release nested groups child-first");

    auto quiesceLifetime = std::make_shared<int>(102);
    std::weak_ptr<int> quiesceLifetimeProbe = quiesceLifetime;
    auto quiescedGroup =
        runtime.BeginTaskGroup(TaskGroupRequest(quiesceLifetime));
    Require(quiescedGroup.IsSuccess(),
            "allocation-free quiesce group did not begin");
    quiesceLifetime.reset();

    AsyncQuiesceToken token;
    bool prepared = false;
    std::size_t prepareAllocations = 0;
    {
        RejectHeapAllocations guard;
        const auto result = runtime.PrepareQuiesce(
            Owner(), World(), AsyncCancelReason::Quiesce);
        prepared = result.IsSuccess();
        if (prepared) token = result.Value();
        prepareAllocations = guard.Attempts();
    }
    Require(prepared && prepareAllocations == 0,
            "TaskGroup quiesce Prepare grew its bounded registry");

    bool aborted = false;
    std::size_t abortAllocations = 0;
    {
        RejectHeapAllocations guard;
        aborted = runtime.AbortQuiesce(token).IsSuccess();
        abortAllocations = guard.Attempts();
    }
    Require(aborted && abortAllocations == 0,
            "TaskGroup quiesce Abort allocated while reopening admission");

    {
        RejectHeapAllocations guard;
        const auto result = runtime.PrepareQuiesce(
            Owner(), World(), AsyncCancelReason::Quiesce);
        prepared = result.IsSuccess();
        if (prepared) token = result.Value();
        prepareAllocations = guard.Attempts();
    }
    Require(prepared && prepareAllocations == 0,
            "TaskGroup quiesce Prepare did not reuse reserved storage");

    bool committed = false;
    std::size_t commitAllocations = 0;
    {
        RejectHeapAllocations guard;
        const auto result = runtime.CommitQuiesce(token);
        committed = result.IsSuccess() && result.Value().AdmissionClosed;
        commitAllocations = guard.Attempts();
    }
    Require(committed && commitAllocations == 0,
            "TaskGroup quiesce Commit allocated while cancelling its scope");

    AsyncRetirementPumpReport quiescedRetirement;
    {
        RejectHeapAllocations guard;
        quiescedRetirement = runtime.PumpRetirement(Owner(), World());
        retirementAllocations = guard.Attempts();
    }
    const auto settled = runtime.Snapshot();
    Require(
        retirementAllocations == 0 &&
            quiescedRetirement.WorkReaped == 1 &&
            quiescedRetirement.RemainingBlockers == 0 &&
            settled.Groups.empty() && quiesceLifetimeProbe.expired(),
        "allocation-free quiesce retirement retained group ownership");

    auto shutdownLifetime = std::make_shared<int>(103);
    std::weak_ptr<int> shutdownLifetimeProbe = shutdownLifetime;
    auto shutdownRuntime =
        std::make_unique<AsyncTaskGroupRuntime>(4'903, config);
    Require(shutdownRuntime
                ->BeginTaskGroup(TaskGroupRequest(shutdownLifetime))
                .IsSuccess(),
            "allocation-free shutdown group did not begin");
    shutdownLifetime.reset();
    std::size_t shutdownAllocations = 0;
    {
        RejectHeapAllocations guard;
        shutdownRuntime.reset();
        shutdownAllocations = guard.Attempts();
    }
    Require(shutdownAllocations == 0 && shutdownLifetimeProbe.expired(),
            "WorkerArena shutdown allocated or retained module lifetime");
}

TyeAbiExecutionIdentity CAbiExecutionIdentity(
    CommandRunContext& context) noexcept {
    const auto execution = context.Execution();
    const auto metadata =
        detail::CommandRunContextHostAccess::Inspect(context);
    TyeAbiExecutionIdentity result{};
    result.ExecutionSet = execution.ExecutionSet;
    result.PlanGeneration = metadata.PlanGeneration;
    result.Partition = metadata.Partition;
    result.Epoch = execution.Epoch;
    result.CommandHost = context.Command().Host;
    result.CommandSlot = context.Command().Slot;
    result.CommandGeneration = context.Command().Generation;
    result.Owner = TyeAbiGenerationOwner{
        {metadata.Owner.Module.Index, metadata.Owner.Module.Generation},
        metadata.Owner.CodeGeneration};
    FillCAbiAsyncExecutionScope(context, result);
    return result;
}

TyeAbiAsyncWorkHostApi ResolveCAbiWorkApi(
    CommandRunContext& context,
    bool query,
    TyeAbiModuleError& error) noexcept {
    if (!query) return MakeCAbiAsyncCommandRunHost(context);
    const auto extensions = MakeCAbiHostExtensionQuery(
        TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request);
    request.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    request.MinimumStructSize = sizeof(TyeAbiAsyncWorkHostApi);
    request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    request.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    request.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    TyeAbiAsyncWorkHostApi api{};
    static_cast<void>(extensions.QueryExtension(
        extensions.Context, &request, &api, sizeof(api), &error));
    return api;
}

TyeStructuredTaskHostV2 ResolveCAbiTaskGroupApi(
    CommandRunContext& context,
    bool query,
    TyeAbiModuleError& error) noexcept {
    (void)query; // Structured authority is always resolved through the public query.
    const auto extensions = MakeCAbiHostExtensionQuery(
        TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request);
    request.MinimumVersion = TYE_STRUCTURED_TASK_VERSION;
    request.MinimumStructSize = sizeof(TyeStructuredTaskHostV2);
    request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    request.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID;
    request.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    TyeStructuredTaskHostV2 api{};
    static_cast<void>(extensions.QueryExtension(
        extensions.Context, &request, &api, sizeof(api), &error));
    return api;
}

std::shared_ptr<service::SharedLibrary> LoadStructuredConsumer() {
    auto opened = service::SharedLibrary::Open(TYE_STRUCTURED_TASK_C_CONSUMER_PATH);
    Require(opened.IsSuccess(), "structured consumer library did not open");
    return std::make_shared<service::SharedLibrary>(std::move(opened).Value());
}

bool ExerciseCurrentStructuredConsumer(CommandRunContext& context,
    const service::SharedLibrary& library, TyeAbiModuleError& error) noexcept {
    try {
        auto symbol = library.FindSymbol("ExerciseStructuredTask");
        if (!symbol) return false;
        std::uint32_t (*run)(const TyeAbiHostExtensionQueryApi*, TyeAbiModuleError*) = nullptr;
        auto pointer = symbol.Value(); std::memcpy(&run, &pointer, sizeof(pointer));
        const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        return run(&query, &error) != 0;
    } catch (...) { return false; }
}

void RequireStructuredConsumerPinReleased(const std::weak_ptr<const void>& pin) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!pin.expired() && std::chrono::steady_clock::now() < deadline) {
        AsyncTaskGroupRuntime::PumpRetainedArenaRegistry();
        std::this_thread::yield();
    }
    Require(pin.expired(), "Structured consumer plan pin survived normal retirement");
}

void TestCallbackOperationLedgerFailuresAreStateFree() {
    const auto owner = Owner(49, 3, 7);
    const auto world = World(9, 4);
    const auto scopeIdentity = AsyncScopeIdentity::World(world);
    const auto grant = Grant(AllAsyncHostFeatures, scopeIdentity, owner);
    const auto producer = Node(100, 1);
    const auto target = Node(100, 2);
    constexpr std::uint64_t executionSet = 71;
    constexpr std::uint64_t planGeneration = 7;
    constexpr std::uint64_t partition = 19;
    auto lifetime = std::make_shared<int>(49);
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    auto runtime = std::make_shared<AsyncExecutionRuntime>(4'902,
        AsyncRuntimeConfig{}, std::shared_ptr<AsyncProgressSignal>{},
        admission);

    auto triggerSpec = TriggerBinding(lifetime, owner, world);
    triggerSpec.Producer = producer;
    triggerSpec.Targets = {
        {target, AsyncTargetActivationPolicy::RequireSuccess}};
    triggerSpec.ExecutionSet = executionSet;
    triggerSpec.PlanGeneration = planGeneration;
    triggerSpec.Partition = partition;
    const auto trigger = runtime->RegisterTriggerBinding(triggerSpec);
    Require(trigger.IsSuccess(), "callback-ledger Trigger did not bind");
    auto armRequest = ArmRequest(owner, world, 1);
    armRequest.ExecutionSet = executionSet;
    armRequest.PlanGeneration = planGeneration;
    armRequest.Partition = partition;
    armRequest.ParentCommand = producer.Origin;
    armRequest.Grant = grant;
    const auto armed = runtime->ArmTrigger(trigger.Value(), armRequest);
    Require(armed.IsSuccess(), "callback-ledger Trigger did not arm");
    AsyncResultPayload payload;
    payload.Type = MakeTypeId("test.async.callback_ledger.result");
    payload.Version = 1;
    payload.Bytes = {std::byte{0x49}};
    Require(runtime->SignalCompletion(
                armed.Value().Token, armed.Value().Sequence,
                std::move(payload)).IsSuccess() &&
                runtime->DrainCompletions().Completed == 1,
            "callback-ledger Result did not complete");

    const auto local = runtime->BindLocalState(AsyncLocalStateBinding{
        owner,
        scopeIdentity,
        target.Origin,
        MakeTypeId("test.async.callback_ledger.local"),
        7,
        0,
        lifetime,
        executionSet,
        planGeneration,
        partition,
        grant,
    });
    Require(local.IsSuccess(), "callback-ledger LocalState did not bind");

    AsyncTaskGroupRuntime arena(4'903, AsyncTaskGroupRuntimeConfig{}, admission);
    const auto access = AsyncAccessPartition{
        TaskAccessKey(), CommandAccessMode::Write, 0, 100};
    auto context = detail::CommandRunContextHostAccess::Create(
        target.Origin,
        {},
        abi::ExecutionContextIdentity{
            executionSet,
            2,
            target.Origin.Host,
            target.Origin.Slot,
            target.Origin.Generation,
        },
        detail::CommandRunContextHostAccess::Metadata{
            planGeneration,
            partition,
            owner,
            world,
        });
    AsyncCommandInvocationBinding binding;
    binding.Runtime = runtime;
    binding.WorkerArena = &arena;
    binding.Node = target;
    binding.Owner = owner;
    binding.World = scopeIdentity;
    binding.ExecutionSet = executionSet;
    binding.PlanGeneration = planGeneration;
    binding.Partition = partition;
    binding.Epoch = 2;
    binding.GrantedFeatures = AllAsyncHostFeatures;
    binding.Grant = grant;
    binding.CodeLifetime = lifetime;
    binding.ParentAccess = {access};
    binding.Targets.push_back(AsyncCommandTargetBinding{
        triggerSpec.Trigger,
        trigger.Value(),
        target,
        AsyncTargetActivationPolicy::RequireSuccess,
        runtime->QueryTrigger(trigger.Value(), target).Value(),
        false,
    });

    detail::AsyncCommandInvocationScope invocation(
        context, std::move(binding));
    auto workApi = MakeCAbiAsyncCommandRunHost(context);
    TyeAbiModuleError error{};
    TyeAbiAsyncTriggerClaim claim{};
    const auto beforeTriggerFault = runtime->Snapshot();
    async_command_context_test::FailNextTriggerClaimLedgerPublish();
    Require(workApi.TriggerClaim(
                workApi.Context, triggerSpec.Trigger, armed.Value().Sequence,
                &claim, &error) == 0 && error.Code[0] != '\0',
            "faulted callback Trigger claim unexpectedly succeeded");
    const auto afterTriggerFault = runtime->Snapshot();
    Require(afterTriggerFault.Revision == beforeTriggerFault.Revision,
            "failed callback Trigger claim changed runtime revision");

    error = {};
    Require(workApi.TriggerClaim(
                workApi.Context, triggerSpec.Trigger, armed.Value().Sequence,
                &claim, &error) != 0,
            "callback Trigger claim did not recover");
    const auto work = runtime->QueryWork(armed.Value().Token);
    Require(work.IsSuccess() && work.Value().Result.IsValid(),
            "callback-ledger Work lost its Result");
    const TyeAbiOpaqueHandle result{
        work.Value().Result.Index,
        work.Value().Result.Generation,
        work.Value().Result.Provider,
    };
    const auto identity = CAbiExecutionIdentity(context);
    TyeAbiAsyncResultView resultView{};
    resultView.StructSize = sizeof(resultView);
    const auto beforeBorrowFault = runtime->Snapshot();
    async_command_context_test::FailNextResultBorrowLedgerPublish();
    error = {};
    Require(workApi.ResultBorrow(
                workApi.Context, result, &identity, payload.Type, 1,
                &resultView, &error) == 0 && error.Code[0] != '\0',
            "faulted callback Result borrow unexpectedly succeeded");
    const auto afterBorrowFault = runtime->Snapshot();
    Require(afterBorrowFault.Revision == beforeBorrowFault.Revision &&
                afterBorrowFault.Results.size() == 1 &&
                afterBorrowFault.Results.front().Borrows == 0,
            "failed callback Result borrow retained state");
    for (int allocation : {0, 1}) {
        async_stop_allocation_probe::RejectAfter = allocation;
        auto borrowed = workApi.ResultBorrow(
            workApi.Context, result, &identity, payload.Type, 1, &resultView, &error);
        async_stop_allocation_probe::RejectAfter = -1;
        Require(borrowed == 0 && runtime->Snapshot().Results.front().Borrows == 0 &&
                    runtime->Snapshot().Revision == beforeBorrowFault.Revision,
                "C borrow owner/control-block failure changed runtime state");
    }
    Require(workApi.TriggerAbort(workApi.Context, claim, &error) != 0,
            "callback Trigger claim did not abort after borrow fault");
    for (int allocation : {0, 1}) {
        async_stop_allocation_probe::RejectAfter = allocation;
        auto accepted = AsyncCommandContext::AcceptTarget(context, payload.Type, 1);
        async_stop_allocation_probe::RejectAfter = -1;
        Require(!accepted && runtime->Snapshot().Results.front().Borrows == 0,
                "internal Target borrow failure retained a borrow/claim");
    }
    Require(AsyncCommandContext::AcceptTarget(context, payload.Type, 1).IsSuccess(),
            "internal Target did not recover after allocation failures");

    const TyeAbiOpaqueHandle localHandle{
        local.Value().Index, local.Value().Generation, local.Value().Provider};
    TyeAbiAsyncLocalStateView localView{};
    localView.StructSize = sizeof(localView);
    Require(workApi.LocalQuery(
                workApi.Context, localHandle, &localView, &error) != 0,
            "callback-ledger LocalState did not query");
    const auto beforeLocalFault = runtime->Snapshot();
    async_command_context_test::FailNextLocalClaimLedgerPublish();
    error = {};
    Require(workApi.LocalClaim(
                workApi.Context, localHandle, localView.StateRevision,
                &localView, &error) == 0 && error.Code[0] != '\0',
            "faulted callback LocalState claim unexpectedly succeeded");
    const auto afterLocalFault = runtime->Snapshot();
    Require(afterLocalFault.Revision == beforeLocalFault.Revision &&
                afterLocalFault.LocalStates.size() == 1 &&
                !afterLocalFault.LocalStates.front().Claimed,
            "failed callback LocalState claim retained state");

    const auto beforeGroupFault = arena.Snapshot();
    async_command_context_test::FailNextChildGroupLedgerPublish();
    Require(!AsyncCommandContext::BeginTaskGroup(context, {access}, 0),
            "faulted callback child-group ledger unexpectedly succeeded");
    const auto afterGroupFault = arena.Snapshot();
    Require(afterGroupFault.Revision == beforeGroupFault.Revision &&
                afterGroupFault.Groups.empty(),
            "failed callback child-group ledger retained a group");

    const auto group = AsyncCommandContext::BeginTaskGroup(
        context, {access}, 0);
    Require(group.IsSuccess(), "callback child group did not recover");
    Require(AsyncCommandContext::Join(context, group.Value()).IsSuccess(),
            "callback Join did not complete");
    const auto beforeDuplicateJoin = arena.Query(group.Value());
    RequireError(AsyncCommandContext::Join(context, group.Value()), "async.task_group_already_joined");
    const auto afterDuplicateJoin = arena.Query(group.Value());
    Require(beforeDuplicateJoin && afterDuplicateJoin &&
                afterDuplicateJoin.Value().StateRevision == beforeDuplicateJoin.Value().StateRevision,
            "duplicate callback Join changed TaskGroup state");
    Require(invocation.Finish().IsSuccess(),
            "callback ledger fixture did not finish cleanly");
    Require(runtime->Snapshot().Results.front().Borrows == 0,
            "callback finish did not release its recovered borrow");
    Require(runtime->ReleaseLocalState(local.Value()).IsSuccess(),
            "callback-ledger LocalState did not release");
}

struct AsyncPlanProbe final {
    std::array<std::atomic<std::size_t>, 3> Runs{};
    std::atomic<std::size_t> ChildRuns{0};
    bool LeaveChildUnjoined = false;
    bool CompleteInProducer = false;
    std::optional<AsyncCompletionAdapter> Completion;
    std::array<AsyncTerminalState, 2> Terminal{};
    std::array<std::uint64_t, 2> Sequence{};
    std::array<std::array<std::byte, 8>, 2> ResultBytes{};
    std::array<std::size_t, 2> ResultSizes{};
    std::array<std::atomic<std::uint64_t>, 3> ExecutionSets{};
    std::array<std::atomic<std::uint64_t>, 3> PlanGenerations{};
    std::array<std::atomic<std::uint64_t>, 3> Partitions{};
    std::atomic<bool> ProducerEntered{false};
    std::atomic<bool> ReleaseProducer{false};
    bool IdentityOnly = false;
    bool BlockProducer = false;
    bool ExerciseCAbiLocal = false;
    bool CAbiLocalSucceeded = false;
    bool ExerciseCAbiLocalClaimCleanup = false;
    TyeAbiOpaqueHandle CAbiLocalState{};
    std::atomic<std::size_t> CAbiLocalClaimRuns{0};
    bool CAbiLocalClaimCleanupSucceeded = false;
    bool ExerciseCAbiTasks = false;
    std::shared_ptr<service::SharedLibrary> StructuredLibrary;
    bool CAbiTasksSucceeded = false;
    bool ExerciseCAbiCompletion = false;
    bool CAbiTypedEmptyResult = false;
    TyeAbiAsyncCompletionAdapter CAbiCompletion{};
    TyeAbiOpaqueHandle CAbiWork{};
    std::uint64_t CAbiSequence = 0;
    bool CAbiCompletionArmed = false;
    bool ExerciseCAbiViews = false;
    std::array<bool, 2> CAbiViewsSucceeded{};
    bool ExerciseCAbiTriggerClaimCleanup = false;
    std::atomic<std::size_t> CAbiTriggerClaimRuns{0};
    bool CAbiTriggerClaimCleanupSucceeded = false;
    bool UseExtensionQuery = false;
    AsyncScopeKind ExpectedScope = AsyncScopeKind::World;
    std::atomic<bool> CAbiScopeSucceeded{true};
};

struct AsyncPlanCommand final {
    AsyncPlanProbe* Probe = nullptr;
    std::size_t Index = 0;
};

struct AsyncPlanFixture final {
    std::shared_ptr<AsyncPlanProbe> Probe;
    std::shared_ptr<const void> Lifetime;
    CommandPackage<SchedulerCommand> Commands;
    RuntimePlanPublicationMetadata Publication;
    PlanUnitId Id{MakeTypeId("test.async.plan.unit"), 1, 1};
    PlanUnitRevision Revision{1};
    ExecutionPlanVersion Version{1, 1, 1};
};

AsyncPlanFixture MakeAsyncPlanFixture(
    std::uint64_t planGeneration = 7,
    bool leaveChildUnjoined = false) {
    AsyncPlanFixture fixture;
    fixture.Probe = std::make_shared<AsyncPlanProbe>();
    fixture.Probe->LeaveChildUnjoined = leaveChildUnjoined;
    fixture.Lifetime = std::make_shared<int>(11);
    fixture.Commands.SourceHost = 100;
    fixture.Commands.SourceRevision = 1;
    for (std::size_t index = 0; index < 3; ++index) {
        SchedulerCommand command;
        command.Name = "Async.Plan.Command";
        command.Owner = Owner();
        command.Instance = std::make_shared<AsyncPlanCommand>(
            AsyncPlanCommand{fixture.Probe.get(), index});
        command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
            auto& probe = *static_cast<AsyncPlanCommand*>(storage);
            const auto execution = context.Execution();
            const auto metadata =
                detail::CommandRunContextHostAccess::Inspect(context);
            probe.Probe->ExecutionSets[probe.Index].store(
                execution.ExecutionSet, std::memory_order_release);
            probe.Probe->PlanGenerations[probe.Index].store(
                metadata.PlanGeneration, std::memory_order_release);
            probe.Probe->Partitions[probe.Index].store(
                metadata.Partition, std::memory_order_release);
            probe.Probe->Runs[probe.Index].fetch_add(
                1, std::memory_order_relaxed);
            if (probe.Probe->UseExtensionQuery) {
                const auto identity = CAbiExecutionIdentity(context);
                const auto expectedKind =
                    probe.Probe->ExpectedScope == AsyncScopeKind::Static
                        ? TYE_ABI_ASYNC_SCOPE_STATIC
                        : probe.Probe->ExpectedScope == AsyncScopeKind::Core
                              ? TYE_ABI_ASYNC_SCOPE_CORE
                              : TYE_ABI_ASYNC_SCOPE_WORLD;
                const bool worldMatches =
                    probe.Probe->ExpectedScope == AsyncScopeKind::World
                        ? identity.World.Index == metadata.World.Index &&
                            identity.World.Generation ==
                                metadata.World.Generation
                        : identity.World.Index == 0 &&
                            identity.World.Generation == 0;
                if (identity.AsyncScope.Kind != expectedKind ||
                    identity.AsyncScope.Identity == 0 ||
                    identity.AsyncScope.Generation == 0 || !worldMatches) {
                    probe.Probe->CAbiScopeSucceeded.store(
                        false, std::memory_order_release);
                }
            }
            if (probe.Probe->IdentityOnly) {
                if (probe.Index == 0 && probe.Probe->BlockProducer) {
                    probe.Probe->ProducerEntered.store(
                        true, std::memory_order_release);
                    while (!probe.Probe->ReleaseProducer.load(
                        std::memory_order_acquire)) {
                        std::this_thread::yield();
                    }
                }
                return CommandResult::Success();
            }
            if (probe.Index == 0) {
                if (probe.Probe->ExerciseCAbiCompletion) {
                    TyeAbiModuleError error{};
                    auto api = ResolveCAbiWorkApi(
                        context, probe.Probe->UseExtensionQuery, error);
                    if (api.Context == nullptr) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            error.Code[0] == '\0'
                                ? "test.c_abi_work_query_failed"
                                : error.Code,
                            "The C ABI Work extension query failed.");
                    }
                    TyeAbiAsyncWorkRequest request{};
                    request.StructSize = sizeof(request);
                    request.Kind = 1;
                    request.BudgetBytes = 8;
                    if (api.TriggerArm(
                            api.Context,
                            MakeTypeId("test.async.plan.trigger"),
                            &request, &probe.Probe->CAbiWork,
                            &probe.Probe->CAbiSequence,
                            &probe.Probe->CAbiCompletion, &error) == 0) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_completion_arm_failed",
                            "The C ABI producer could not arm external work.");
                    }
                    probe.Probe->CAbiCompletionArmed = true;
                    return CommandResult::Success();
                }
                if (probe.Probe->ExerciseCAbiLocalClaimCleanup) {
                    TyeAbiModuleError error{};
                    auto api = ResolveCAbiWorkApi(
                        context, probe.Probe->UseExtensionQuery, error);
                    if (api.Context == nullptr) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            error.Code[0] == '\0'
                                ? "test.c_abi_work_query_failed"
                                : error.Code,
                            "The C ABI Work extension query failed.");
                    }
                    const auto phase =
                        probe.Probe->CAbiLocalClaimRuns.fetch_add(
                            1, std::memory_order_acq_rel);
                    if (phase == 0) {
                        TyeAbiAsyncLocalStateRequest request{};
                        request.StructSize = sizeof(request);
                        request.Execution = CAbiExecutionIdentity(context);
                        request.StateType =
                            MakeTypeId("test.async.c_abi.cleanup_local");
                        request.InitialValue = 17;
                        request.BudgetBytes = 1;
                        TyeAbiAsyncLocalStateView observed{};
                        observed.StructSize = sizeof(observed);
                        TyeAbiAsyncLocalStateView claim{};
                        claim.StructSize = sizeof(claim);
                        if (api.LocalBind(
                                api.Context, &request,
                                &probe.Probe->CAbiLocalState, &error) == 0 ||
                            api.LocalQuery(
                                api.Context, probe.Probe->CAbiLocalState,
                                &observed, &error) == 0 ||
                            api.LocalClaim(
                                api.Context, probe.Probe->CAbiLocalState,
                                observed.StateRevision, &claim, &error) == 0) {
                            return CommandResult::Failure(
                                Severity::RecoverableError,
                                error.Code[0] == '\0'
                                    ? "test.c_abi_local_cleanup_setup_failed"
                                    : error.Code,
                                "The LocalState cleanup fixture could not leave a callback-scoped claim.");
                        }
                        return CommandResult::Success();
                    }
                    TyeAbiAsyncLocalStateView observed{};
                    observed.StructSize = sizeof(observed);
                    TyeAbiAsyncLocalStateView claim{};
                    claim.StructSize = sizeof(claim);
                    if (api.LocalQuery(
                            api.Context, probe.Probe->CAbiLocalState,
                            &observed, &error) == 0 ||
                        api.LocalClaim(
                            api.Context, probe.Probe->CAbiLocalState,
                            observed.StateRevision, &claim, &error) == 0 ||
                        api.LocalCancelClaim(
                            api.Context, probe.Probe->CAbiLocalState,
                            claim.StateRevision, claim.ClaimRevision,
                            &error) == 0 ||
                        api.LocalRelease(
                            api.Context, probe.Probe->CAbiLocalState,
                            &error) == 0) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            error.Code[0] == '\0'
                                ? "test.c_abi_local_cleanup_failed"
                                : error.Code,
                            "The callback cleanup did not cancel and re-admit the LocalState claim.");
                    }
                    probe.Probe->CAbiLocalClaimCleanupSucceeded = true;
                    return CommandResult::Success();
                }
                if (probe.Probe->ExerciseCAbiLocal) {
                    TyeAbiModuleError error{};
                    auto api = ResolveCAbiWorkApi(
                        context, probe.Probe->UseExtensionQuery, error);
                    if (api.Context == nullptr) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            error.Code[0] == '\0'
                                ? "test.c_abi_work_query_failed"
                                : error.Code,
                            "The C ABI Work extension query failed.");
                    }
                    TyeAbiAsyncLocalStateRequest request{};
                    request.StructSize = sizeof(request);
                    request.Execution = CAbiExecutionIdentity(context);
                    request.StateType = MakeTypeId("test.async.c_abi.local");
                    request.InitialValue = 7;
                    request.BudgetBytes = 8;
                    TyeAbiOpaqueHandle state{};
                    const auto rejectsBinding = [&](auto mutate) {
                        auto invalid = request;
                        mutate(invalid.Execution);
                        TyeAbiOpaqueHandle rejected{};
                        TyeAbiModuleError rejectedError{};
                        return api.LocalBind(
                                   api.Context, &invalid, &rejected,
                                   &rejectedError) == 0 &&
                               rejectedError.Code[0] != '\0';
                    };
                    if (!rejectsBinding([](auto& identity) {
                            ++identity.Owner.CodeGeneration;
                        }) ||
                        !rejectsBinding([](auto& identity) {
                            ++identity.World.Generation;
                        }) ||
                        !rejectsBinding([](auto& identity) {
                            ++identity.CommandGeneration;
                        })) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_local_identity_not_rejected",
                            "The C ABI LocalState accepted a foreign callback identity.");
                    }
                    TyeAbiAsyncLocalStateView observed{};
                    observed.StructSize = sizeof(observed);
                    if (api.LocalBind(
                            api.Context, &request, &state, &error) == 0 ||
                        api.LocalQuery(
                            api.Context, state, &observed, &error) == 0 ||
                        observed.Value != 7) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_local_bind_failed",
                            "The C ABI LocalState did not preserve its initial value.");
                    }
                    auto staleHandle = state;
                    ++staleHandle.Generation;
                    TyeAbiAsyncLocalStateView staleHandleView{};
                    staleHandleView.StructSize = sizeof(staleHandleView);
                    TyeAbiModuleError staleHandleError{};
                    if (api.LocalQuery(
                            api.Context, staleHandle, &staleHandleView,
                            &staleHandleError) != 0 ||
                        staleHandleError.Code[0] == '\0') {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_local_stale_handle_not_rejected",
                            "The C ABI LocalState accepted a stale handle.");
                    }
                    TyeAbiAsyncLocalStateView claim{};
                    claim.StructSize = sizeof(claim);
                    if (api.LocalClaim(
                            api.Context, state, observed.StateRevision,
                            &claim, &error) == 0 ||
                        api.LocalCommit(
                            api.Context, state, claim.StateRevision,
                            claim.ClaimRevision, 37, &error) == 0) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_local_commit_failed",
                            "The C ABI LocalState could not commit a non-zero value.");
                    }
                    TyeAbiAsyncLocalStateView updated{};
                    updated.StructSize = sizeof(updated);
                    TyeAbiAsyncLocalStateView staleClaim{};
                    staleClaim.StructSize = sizeof(staleClaim);
                    TyeAbiModuleError staleError{};
                    TyeAbiModuleError duplicateError{};
                    if (api.LocalQuery(
                            api.Context, state, &updated, &error) == 0 ||
                        updated.Value != 37 || updated.StateRevision ==
                                                   observed.StateRevision ||
                        api.LocalCommit(
                            api.Context, state, claim.StateRevision,
                            claim.ClaimRevision, 41, &duplicateError) != 0 ||
                        duplicateError.Code[0] == '\0' ||
                        api.LocalClaim(
                            api.Context, state, observed.StateRevision,
                            &staleClaim, &staleError) != 0 ||
                        staleError.Code[0] == '\0' ||
                        api.LocalRelease(api.Context, state, &error) == 0) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_local_round_trip_failed",
                            "The C ABI LocalState revision or release contract failed.");
                    }
                    TyeAbiAsyncLocalStateView released{};
                    released.StructSize = sizeof(released);
                    TyeAbiModuleError releasedError{};
                    probe.Probe->CAbiLocalSucceeded =
                        api.LocalQuery(
                            api.Context, state, &released,
                            &releasedError) == 0 &&
                        releasedError.Code[0] != '\0';
                    return probe.Probe->CAbiLocalSucceeded
                               ? CommandResult::Success()
                               : CommandResult::Failure(
                                     Severity::RecoverableError,
                                     "test.c_abi_local_release_failed",
                                     "Released C ABI LocalState remained observable.");
                }
                if (probe.Probe->ExerciseCAbiTasks) {
                    TyeAbiModuleError error{};
                    auto api = ResolveCAbiTaskGroupApi(context, true, error);
                    auto workApi = ResolveCAbiWorkApi(context, probe.Probe->UseExtensionQuery, error);
                    if (!api.Header.Context || !workApi.Context)
                        return CommandResult::Failure(Severity::RecoverableError,
                            "test.structured_query_failed", error.Code);
                    TyeAbiOpaqueHandle parentWork{};
                    TyeAbiAsyncWorkRequest workRequest{};
                    workRequest.StructSize = sizeof(workRequest);
                    workRequest.Kind = TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION;
                    workRequest.BudgetBytes = 8;
                    std::uint64_t parentSequence = 0;
                    TyeAbiAsyncCompletionAdapter parentCompletion{};
                    auto invalidWorkRequest = workRequest;
                    invalidWorkRequest.Kind = 99;
                    TyeAbiOpaqueHandle invalidWork{};
                    std::uint64_t invalidSequence = 0;
                    TyeAbiAsyncCompletionAdapter invalidCompletion{};
                    TyeAbiModuleError invalidWorkError{};
                    if (workApi.TriggerArm(
                            workApi.Context,
                            MakeTypeId("test.async.plan.trigger"),
                            &invalidWorkRequest, &invalidWork, &invalidSequence,
                            &invalidCompletion, &invalidWorkError) != 0 ||
                        invalidWorkError.Code[0] == '\0') {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_unknown_work_kind_not_rejected",
                            "The C ABI TriggerArm accepted an unknown WorkKind.");
                    }
                    if (workApi.TriggerArm(
                            workApi.Context,
                            MakeTypeId("test.async.plan.trigger"),
                            &workRequest, &parentWork, &parentSequence,
                            &parentCompletion, &error) == 0) {
                        return CommandResult::Failure(
                            Severity::RecoverableError,
                            "test.c_abi_task_parent_work_arm_failed",
                            "The C ABI TaskGroup test could not arm its parent WorkToken.");
                    }
                    TyeTaskGroupRequestV1 request{};
                    request.StructSize = sizeof(request);
                    request.AccessMode = TYE_TASK_GRANTED_ACCESS;
                    TyeTaskGroup rejected{};
                    if (api.Begin(api.Header.Context, &request, &rejected, &error) ||
                        std::string_view(error.Code) != "access.task_grant_invalid" ||
                        rejected.Provider || rejected.Generation || rejected.Index)
                        return CommandResult::Failure(Severity::RecoverableError,
                            "test.shared_without_grant", "Shared Task accepted no grant.");
                    request.AccessMode = TYE_TASK_NO_SHARED_ACCESS; request.Flags = 1;
                    if (api.Begin(api.Header.Context, &request, &rejected, &error) ||
                        std::string_view(error.Code) != "async.task_group_request_invalid" ||
                        rejected.Provider || rejected.Generation || rejected.Index)
                        return CommandResult::Failure(Severity::RecoverableError,
                            "test.structured_flags", "Unknown group flags were accepted.");
                    probe.Probe->CAbiTasksSucceeded =
                        ExerciseCurrentStructuredConsumer(context, *probe.Probe->StructuredLibrary, error) &&
                        workApi.WorkComplete(workApi.Context, parentWork, parentSequence,
                            0, 0, nullptr, 0, &error) != 0;
                    return probe.Probe->CAbiTasksSucceeded ? CommandResult::Success() :
                        CommandResult::Failure(Severity::RecoverableError,
                            "test.structured_work_round_trip", error.Code);
                }
                if (probe.Probe->LeaveChildUnjoined) {
                    auto child = AsyncCommandContext::BeginTaskGroup(
                        context,
                        {AsyncAccessPartition{
                            TaskAccessKey(), CommandAccessMode::Write, 0, 100}},
                        1);
                    if (!child) {
                        return CommandResult::Failure(
                            Severity::RecoverableError, child.GetError());
                    }
                    auto submitted = AsyncCommandContext::Submit(
                        context,
                        child.Value(),
                        CounterTaskRequest(probe.Probe->ChildRuns, 0, 8));
                    if (!submitted) {
                        return CommandResult::Failure(
                            Severity::RecoverableError, submitted.GetError());
                    }
                    return CommandResult::Success();
                }
                auto armed = AsyncCommandContext::ArmExternal(
                    context, MakeTypeId("test.async.plan.trigger"), 8);
                if (!armed) {
                    return CommandResult::Failure(
                        Severity::RecoverableError, armed.GetError());
                }
                probe.Probe->Completion.emplace(std::move(armed).Value());
                if (probe.Probe->CompleteInProducer) {
                    auto signalled = probe.Probe->Completion->Signal();
                    if (!signalled) return CommandResult::Failure(Severity::RecoverableError, signalled.GetError());
                }
                return CommandResult::Success();
            }
            if (probe.Probe->ExerciseCAbiTriggerClaimCleanup) {
                TyeAbiModuleError error{};
                auto api = ResolveCAbiWorkApi(
                    context, probe.Probe->UseExtensionQuery, error);
                if (api.Context == nullptr) {
                    return CommandResult::Failure(
                        Severity::RecoverableError,
                        error.Code[0] == '\0'
                            ? "test.c_abi_work_query_failed"
                            : error.Code,
                        "The C ABI Work extension query failed.");
                }
                TyeAbiAsyncWorkView work{};
                work.StructSize = sizeof(work);
                TyeAbiAsyncTriggerClaim claim{};
                if (api.WorkQuery(
                        api.Context, probe.Probe->CAbiWork,
                        &work, &error) == 0 ||
                    api.TriggerClaim(
                        api.Context, MakeTypeId("test.async.plan.trigger"),
                        work.Sequence, &claim, &error) == 0) {
                    return CommandResult::Failure(
                        Severity::RecoverableError,
                        error.Code[0] == '\0'
                            ? "test.c_abi_trigger_cleanup_claim_failed"
                            : error.Code,
                        "The Trigger cleanup fixture could not claim the current occurrence.");
                }
                const auto phase =
                    probe.Probe->CAbiTriggerClaimRuns.fetch_add(
                        1, std::memory_order_acq_rel);
                if (phase == 0) return CommandResult::Success();
                if (api.TriggerCommit(api.Context, claim, &error) == 0) {
                    return CommandResult::Failure(
                        Severity::RecoverableError,
                        error.Code[0] == '\0'
                            ? "test.c_abi_trigger_cleanup_commit_failed"
                            : error.Code,
                        "The auto-aborted Trigger occurrence could not be reclaimed.");
                }
                probe.Probe->CAbiTriggerClaimCleanupSucceeded = true;
                return CommandResult::Success();
            }
            if (probe.Probe->ExerciseCAbiViews) {
                TyeAbiModuleError error{};
                auto api = ResolveCAbiWorkApi(
                    context, probe.Probe->UseExtensionQuery, error);
                if (api.Context == nullptr) {
                    return CommandResult::Failure(
                        Severity::RecoverableError,
                        error.Code[0] == '\0'
                            ? "test.c_abi_work_query_failed"
                            : error.Code,
                        "The C ABI Work extension query failed.");
                }
                TyeAbiAsyncWorkView work{};
                work.StructSize = sizeof(work);
                TyeAbiAsyncResultView result{};
                result.StructSize = sizeof(result);
                TyeAbiAsyncResultView rejectedResult{};
                rejectedResult.StructSize = sizeof(rejectedResult);
                TyeAbiAsyncTriggerClaim claim{};
                TyeAbiAsyncTriggerClaim rejectedClaim{};
                const auto identity = CAbiExecutionIdentity(context);
                const bool queried =
                    api.WorkQuery(
                        api.Context, probe.Probe->CAbiWork, &work, &error) != 0;
                TyeAbiModuleError noClaimError{};
                const bool noClaimRejected =
                    queried && work.Result.Provider != 0 &&
                    api.ResultBorrow(
                        api.Context, work.Result, &identity,
                        MakeTypeId("test.async.plan.result"), 1,
                        &rejectedResult, &noClaimError) == 0 &&
                    noClaimError.Code[0] != '\0';
                TyeAbiModuleError wrongTriggerError{};
                const bool wrongTriggerRejected =
                    queried && api.TriggerClaim(
                                   api.Context,
                                   MakeTypeId("test.async.plan.wrong_trigger"),
                                   work.Sequence, &rejectedClaim,
                                   &wrongTriggerError) == 0 &&
                    wrongTriggerError.Code[0] != '\0';
                const bool claimed =
                    queried && api.TriggerClaim(
                                   api.Context,
                                   MakeTypeId("test.async.plan.trigger"),
                                   work.Sequence, &claim, &error) != 0;
                auto foreignClaim = claim;
                ++foreignClaim.TargetSlot;
                TyeAbiModuleError foreignCommitError{};
                TyeAbiModuleError foreignAbortError{};
                const bool foreignClaimRejected =
                    claimed && api.TriggerCommit(
                                   api.Context, foreignClaim,
                                   &foreignCommitError) == 0 &&
                    foreignCommitError.Code[0] != '\0' &&
                    api.TriggerAbort(
                        api.Context, foreignClaim, &foreignAbortError) == 0 &&
                    foreignAbortError.Code[0] != '\0';
                const bool borrowed =
                    noClaimRejected && wrongTriggerRejected &&
                    foreignClaimRejected && work.Result.Provider != 0 &&
                    api.ResultBorrow(
                        api.Context, work.Result, &identity,
                        MakeTypeId("test.async.plan.result"), 1,
                        &result, &error) != 0;
                const auto* bytes =
                    static_cast<const std::byte*>(result.Data);
                const auto targetIndex = probe.Index - 1;
                const auto expectedResultBytes =
                    probe.Probe->CAbiTypedEmptyResult ? 0u : 2u;
                const bool payloadMatches =
                    probe.Probe->CAbiTypedEmptyResult
                        ? result.Data == nullptr
                        : bytes != nullptr &&
                            bytes[0] == std::byte{0x31} &&
                            bytes[1] == std::byte{0x32};
                const bool metadataMatches =
                    borrowed &&
                    work.Trigger == MakeTypeId("test.async.plan.trigger") &&
                    work.Sequence == probe.Probe->CAbiSequence &&
                    work.ResultBytes == expectedResultBytes &&
                    result.Sequence == work.Sequence &&
                    result.Type == MakeTypeId("test.async.plan.result") &&
                    result.Version == 1 &&
                    result.Size == expectedResultBytes && payloadMatches;
                if (metadataMatches) {
                    probe.Probe->ResultSizes[targetIndex] = result.Size;
                    std::copy_n(
                        bytes,
                        probe.Probe->ResultSizes[targetIndex],
                        probe.Probe->ResultBytes[targetIndex].begin());
                }
                const bool released =
                    borrowed && api.ResultRelease(
                                    api.Context, result.Borrow, &error) != 0;
                const bool committed =
                    released && api.TriggerCommit(
                                    api.Context, claim, &error) != 0;
                TyeAbiModuleError duplicateReleaseError{};
                probe.Probe->CAbiViewsSucceeded[targetIndex] =
                    metadataMatches && committed &&
                    api.ResultRelease(
                        api.Context, result.Borrow,
                        &duplicateReleaseError) == 0 &&
                    duplicateReleaseError.Code[0] != '\0';
                if (!probe.Probe->CAbiViewsSucceeded[targetIndex]) {
                    return CommandResult::Failure(
                        Severity::RecoverableError,
                        "test.c_abi_async_view_incomplete",
                        "The C ABI Work/Result view omitted Host metadata.");
                }
                probe.Probe->Terminal[targetIndex] =
                    AsyncTerminalState::Completed;
                probe.Probe->Sequence[targetIndex] = work.Sequence;
                return CommandResult::Success();
            }
            auto accepted = AsyncCommandContext::AcceptTarget(context);
            if (!accepted) {
                return CommandResult::Failure(
                    Severity::RecoverableError, accepted.GetError());
            }
            const auto targetIndex = probe.Index - 1;
            probe.Probe->Terminal[targetIndex] = accepted.Value().Terminal;
            probe.Probe->Sequence[targetIndex] = accepted.Value().Sequence;
            probe.Probe->ResultSizes[targetIndex] =
                std::min(
                    accepted.Value().Bytes.size(),
                    probe.Probe->ResultBytes[targetIndex].size());
            std::copy_n(
                accepted.Value().Bytes.begin(),
                probe.Probe->ResultSizes[targetIndex],
                probe.Probe->ResultBytes[targetIndex].begin());
            return CommandResult::Success();
        };
        fixture.Commands.Nodes.push_back(
            CommandPackageNode<SchedulerCommand>{
                Node(100, static_cast<std::uint32_t>(index + 1)),
                std::move(command)});
    }
    const auto release =
        ScopedCheckPoint{100, MakeTypeId("test.async.plan.release")};
    fixture.Commands.CheckPoints.push_back(ScopedCheckPointDefinition{
        release, "async-plan-release", {}, {}});
    fixture.Commands.Placements.push_back(CommandCheckPointPlacement{
        {{Node(100, 1)}, {Node(100, 1)}}, {release}, {}});
    fixture.Commands.Placements.push_back(CommandCheckPointPlacement{
        {{Node(100, 2)}, {Node(100, 2)}}, {}, {release}});
    fixture.Commands.Placements.push_back(CommandCheckPointPlacement{
        {{Node(100, 3)}, {Node(100, 3)}}, {}, {release}});
    fixture.Commands.Accesses.push_back(CommandAccessBoundary{
        Node(100, 1).Origin,
        TaskAccessKey(),
        CommandAccessMode::Write,
        "async-task-parent-domain",
        {{Node(100, 1)}, {Node(100, 1)}},
        100,
        {}});
    fixture.Commands.CodeLifetimes.push_back(fixture.Lifetime);
    fixture.Publication.ModulePins.push_back(RuntimePlanModulePin{
        Owner(), ModuleGenerationPolicy::MultiGeneration, false,
        AllAsyncHostFeatures, Grant()});
    fixture.Publication.Scope = RuntimePlanUnitScopeKind::World;
    fixture.Publication.World = World();
    fixture.Publication.AsyncScope = AsyncScopeIdentity::World(World());
    fixture.Publication.AsyncTriggers.push_back(AsyncTriggerBindingSpec{
        MakeTypeId("test.async.plan.trigger"),
        planGeneration,
        Owner(),
        World(),
        Node(100, 1),
        release,
        {
            {Node(100, 2), AsyncTargetActivationPolicy::RequireSuccess},
            {Node(100, 3), AsyncTargetActivationPolicy::ObserveTerminal},
        },
        1,
        fixture.Lifetime,
    });
    return fixture;
}

void ConfigureStaticAsyncFixture(
    AsyncPlanFixture& fixture,
    std::uint64_t identity = 0x535441544943ull,
    std::uint64_t generation = 1) {
    const auto scope = AsyncScopeIdentity::Static(identity, generation);
    fixture.Id = PlanUnitId{MakeTypeId("test.async.static.unit"), 1, 1};
    fixture.Probe->UseExtensionQuery = true;
    fixture.Probe->ExpectedScope = AsyncScopeKind::Static;
    fixture.Publication.Scope = RuntimePlanUnitScopeKind::Static;
    fixture.Publication.World = WorldHandle{};
    fixture.Publication.AsyncScope = scope;
    auto& pin = fixture.Publication.ModulePins.front();
    pin.SharedStatic = true;
    pin.Async = Grant(pin.AsyncFeatures, scope, pin.Owner);
    fixture.Publication.AsyncTriggers.front().World = scope;
}

Result<std::shared_ptr<const RuntimePlanUnit>> BuildAsyncUnit(
    const AsyncPlanFixture& fixture) {
    return RuntimePlanUnit::Create(
        fixture.Id,
        fixture.Revision,
        MakePlanUnitFingerprint(
            fixture.Id,
            fixture.Revision,
            fixture.Version,
            fixture.Commands,
            RuntimePlanValidationMode::Inherit,
            fixture.Publication),
        fixture.Version,
        std::nullopt,
        fixture.Commands,
        RuntimePlanValidationMode::Inherit,
        fixture.Publication);
}

Result<std::shared_ptr<const RuntimePlanSnapshot>> BuildAsyncPlan(
    std::shared_ptr<const RuntimePlanUnit> unit,
    std::uint64_t generation = 7) {
    RuntimePlanSnapshotBuilder builder;
    auto added = builder.AddUnit(std::move(unit));
    if (!added) {
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(added.GetError());
    }
    return builder.Finish(generation, ExecutionPlanVersion{1, 1, 1});
}

// Captured against 8f0966b before either partition scan changes. Exact ordered
// semantic output, not a partition-count-only check or a post-change golden.
// Only the async-unit fingerprints were recomputed for approved policy 4,
// admitted/executing split and features 0xff; see ValidationLedger 138.
// All 64 fingerprints were subsequently recomputed independently for ABI 15
// plan inputs/Trigger declarations, expanded module pins, scoped Trigger source,
// Host contract selection, features 0x1ff and policy 6. The 416 other lines and
// all exact-content checks below are unchanged; see KernelStructuralFollowupReview20261017.
std::string PartitionScanReference() {
    std::ostringstream out;
    const auto node = [&](ExecutionNodeId id) {
        out << id.Origin.Host << ',' << id.Origin.Slot << ',' << id.Origin.Generation << ',' << id.ExpansionIndex;
    };
    for (const auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        for (const int writer : {-1, 0, 2, 4}) for (bool relations : {false, true}) {
            std::vector<std::shared_ptr<const RuntimePlanUnit>> units;
            for (std::uint32_t i = 0; i < 9; ++i) {
                AsyncPlanFixture fixture;
                fixture.Id = {MakeTypeId("test.partition.scan"), 1, i + 1};
                fixture.Commands.SourceHost = 930 + i;
                fixture.Commands.SourceRevision = 1;
                auto id = Node(930 + i, 1);
                SchedulerCommand command;
                command.Name = "Scan.Command";
                command.Instance = std::make_shared<int>(i);
                command.Invoke = [](void*, CommandRunContext&) noexcept { return CommandResult::Success(); };
                fixture.Commands.Nodes.push_back({id, command});
                auto key = TaskAccessKey();
                key.Domain = MakeTypeId("test.partition.scan.resource");
                // Each remaining full-key field must keep independent groups.
                if (i == 5) ++key.Domain;
                if (i == 6) ++key.Provider;
                if (i == 7) ++key.Object;
                if (i == 8) ++key.Type;
                auto access = CommandAccessBoundary{id.Origin, key,
                    static_cast<int>(i) == writer ? CommandAccessMode::Write : CommandAccessMode::Read,
                    "scan-access", {{id}, {id}}, 1, {}};
                fixture.Commands.Accesses = {access, access}; // Same-unit repetitions.
                if (i == 7 || i == 8) {
                    fixture.Commands.Placements.push_back({{{id}, {id}}, {{999, 33}}, {}});
                    fixture.Commands.CheckPoints.push_back({{999, 33}, "scan-point", {}, {}});
                }
                if (i == 6) fixture.Commands.Edges.push_back({Node(935, 1), id, ExecutionEdgeKind::Ordering});
                auto unit = BuildAsyncUnit(fixture);
                Require(unit.IsSuccess(), "scan reference unit failed");
                units.push_back(unit.Value());
            }
            auto asyncFixture = MakeAsyncPlanFixture();
            auto asyncUnit = BuildAsyncUnit(asyncFixture);
            Require(asyncUnit.IsSuccess(), "scan reference Trigger unit failed");
            units.push_back(asyncUnit.Value());
            RuntimePlanSnapshotBuilder builder;
            for (auto it = units.rbegin(); it != units.rend(); ++it)
                Require(builder.AddUnit(*it).IsSuccess(), "scan reference unit add failed");
            if (relations) {
                Require(builder.AddRelation({units[6]->Id(), units[8]->Id(), RuntimePlanRelationKind::PartitionCoupling}).IsSuccess(), "scan relation failed");
                Require(builder.AddRelation({units[0]->Id(), units[5]->Id(), RuntimePlanRelationKind::Dependency}).IsSuccess(), "scan relation failed");
            }
            auto snapshot = builder.Finish(7, {1, 1, 1});
            Require(snapshot.IsSuccess(), "scan snapshot failed");
            auto result = RuntimePlanPartitioner::Build(*snapshot.Value(), {.Mode = mode});
            Require(result.IsSuccess(), "scan partition failed");
            out << "case " << static_cast<int>(mode) << ' ' << writer << ' ' << relations << '\n';
            for (const auto& p : result.Value()) {
                out << "partition " << p.Id.Value << ' ' << p.Fingerprint.Value << " units";
                for (const auto& u : p.Units) out << ' ' << u->Id().Domain << ',' << u->Id().Provider << ',' << u->Id().Object;
                out << "\nnodes";
                for (const auto& n : p.Commands.Nodes) {
                    bool exact = false;
                    for (const auto& u : p.Units) for (const auto& original : u->Commands().Nodes) {
                        if (original.Id != n.Id) continue;
                        const auto& a = original.Command;
                        const auto& b = n.Command;
                        exact = a.Name == b.Name && a.Affinity == b.Affinity && a.Owner == b.Owner &&
                            a.Instance == b.Instance && a.Contexts == b.Contexts && a.Invoke == b.Invoke &&
                            a.Scopes.Primary == b.Scopes.Primary && a.Scopes.All == b.Scopes.All;
                    }
                    Require(exact, "merged command content or lifetime changed");
                    out << ' '; node(n.Id); out << ':' << n.Command.Name;
                }
                out << "\nedges";
                for (const auto& e : p.Commands.Edges) { out << ' '; node(e.Dependency); out << '>'; node(e.Command); out << ':' << static_cast<int>(e.Kind); }
                out << "\naccess";
                for (const auto& a : p.Commands.Accesses) {
                    out << ' '; node({a.Command, 0}); out << ':' << a.Key.Domain << ',' << a.Key.Provider << ',' << a.Key.Object << ',' << a.Key.Type << ':' << static_cast<int>(a.Mode);
                    for (auto n : a.Boundary.Entries) { out << '<'; node(n); }
                    for (auto n : a.Boundary.Exits) { out << '>'; node(n); }
                }
                out << "\npoints";
                for (const auto& point : p.Commands.CheckPoints) out << ' ' << point.Point.Host << ',' << point.Point.Point << ':' << point.StableName;
                out << "\nplacements";
                for (const auto& placement : p.Commands.Placements) {
                    for (auto n : placement.Boundary.Entries) { out << '<'; node(n); }
                    for (auto n : placement.Boundary.Exits) { out << '>'; node(n); }
                    for (auto point : placement.Before) out << " B" << point.Host << ',' << point.Point;
                    for (auto point : placement.After) out << " A" << point.Host << ',' << point.Point;
                }
                out << "\ntriggers";
                for (const auto& t : p.AsyncTriggers) {
                    bool pinned = false;
                    for (const auto& u : p.Units) for (const auto& original : u->Publication().AsyncTriggers)
                        if (original.Trigger == t.Trigger && original.CodeLifetime == t.CodeLifetime) pinned = true;
                    Require(pinned, "merged Trigger lifetime changed");
                    out << ' ' << t.Trigger << ':' << t.PlanGeneration << ':' << t.Owner.Module.Index << ',' << t.Owner.Module.Generation << ',' << t.Owner.CodeGeneration
                        << ':' << t.World.Identity << ',' << t.World.Generation << ':'; node(t.Producer);
                    out << ':' << t.ReleaseCheckPoint.Host << ',' << t.ReleaseCheckPoint.Point << ':' << t.QueueDepth;
                    for (const auto& target : t.Targets) { out << '>'; node(target.Target); out << ':' << static_cast<int>(target.Activation); }
                }
                out << '\n';
            }
            auto staleFixture = MakeAsyncPlanFixture(8);
            auto staleUnit = BuildAsyncUnit(staleFixture);
            Require(staleUnit.IsSuccess(), "stale reference unit failed");
            auto stale = BuildAsyncPlan(staleUnit.Value(), 7);
            Require(stale.IsSuccess(), "stale reference snapshot failed");
            auto rejected = RuntimePlanPartitioner::Build(*stale.Value(), {.Mode = mode});
            RequireError(rejected, "scheduler.partition_async_trigger_generation_stale");
            out << "error " << rejected.GetError().Code() << '\n';
        }
    }
    return out.str();
}

void TestAccessOriginExpansionIndex(Executor& executor) {
    struct Probe {
        CommandAccessKey Key;
        bool Write = false;
        bool Seen = false;
        AsyncTaskGroupRuntime* Arena = nullptr;
        AsyncTaskGroupHandle Group;
    };
    AsyncPlanFixture fixture;
    fixture.Id = {MakeTypeId("test.access.origin.index"), 1, 1};
    fixture.Commands.SourceHost = 920;
    fixture.Commands.SourceRevision = 1;
    const auto feature = AsyncHostFeatureBit(AsyncHostFeature::TaskGroup);
    fixture.Publication.Scope = RuntimePlanUnitScopeKind::World;
    fixture.Publication.World = World(90, 2);
    fixture.Publication.AsyncScope = AsyncScopeIdentity::World(fixture.Publication.World);
    fixture.Publication.ModulePins.push_back({Owner(90), ModuleGenerationPolicy::MultiGeneration,
        false, feature, Grant(feature, fixture.Publication.AsyncScope, Owner(90), 256, 4, 1024 * 1024)});
    std::vector<std::shared_ptr<Probe>> probes;
    for (std::uint32_t origin = 0; origin < 64; ++origin) {
        const LogicalCommandId logical{920, origin / 2, origin % 2 + 1};
        auto key = TaskAccessKey();
        key.Object = origin + 1;
        CommandBoundary boundary;
        for (std::uint32_t expansion = 0; expansion < 4; ++expansion) {
            const ExecutionNodeId id{logical, expansion};
            boundary.Entries.push_back(id);
            boundary.Exits.push_back(id);
            auto probe = std::make_shared<Probe>(Probe{key, origin % 2 == 0, false});
            probes.push_back(probe);
            SchedulerCommand command;
            command.Name = "Access.AllExpansions";
            command.Owner = Owner(90);
            command.Instance = probe;
            command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
                try {
                    auto& p = *static_cast<Probe*>(storage);
                    AsyncAccessPartition access{p.Key, CommandAccessMode::Write, 0, 1};
                    const auto reject = [&] {
                        const auto began = AsyncCommandContext::BeginTaskGroup(context, {access}, 0);
                        Require(!began && began.GetError().Code() == "async.task_group_command_partition_invalid",
                            "Expansion admitted foreign access");
                    };
                    if (!p.Write) reject(); // A different generation's write must not leak.
                    access.Mode = CommandAccessMode::Read;
                    access.Key.Object = p.Key.Object % 64 + 1;
                    reject(); // A valid neighboring key is not this Origin's domain.
                    access.Key.Object = p.Key.Object;
                    access.Mode = p.Write ? CommandAccessMode::Write : CommandAccessMode::Read;
                    auto began = AsyncCommandContext::BeginTaskGroup(context, {access}, 0);
                    Require(began.IsSuccess(), began ? "Expansion" : began.GetError().Message());
                    Require(AsyncCommandContext::Join(context, began.Value(), 1'000'000).IsSuccess(), "Expansion Join failed");
                    p.Group = began.Value(); // Finish owns release and its callback ledger.
                    p.Seen = true;
                    return CommandResult::Success();
                } catch (const std::exception& error) {
                    return CommandResult::Failure(Severity::RecoverableError, "test.access_expansion", error.what());
                }
            };
            fixture.Commands.Nodes.push_back({id, command});
            fixture.Commands.CodeLifetimes.push_back(probe);
        }
        fixture.Commands.Accesses.push_back({logical, key, CommandAccessMode::Read,
            "origin-read", boundary, 1, {}});
        if (origin % 2 == 0) {
            fixture.Commands.Accesses.push_back({logical, key, CommandAccessMode::Write,
                "origin-write", boundary, 1, {}});
            fixture.Commands.Accesses.push_back({logical, key, CommandAccessMode::Read,
                "origin-read-again", boundary, 1, {}});
        }
    }
    std::reverse(fixture.Commands.Nodes.begin(), fixture.Commands.Nodes.end());
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "Expansion unit failed");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "Expansion plan failed");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions && partitions.Value().size() == 1, "Expansion partition failed");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "Expansion compile failed");
    for (auto& probe : probes) probe->Arena = compiled.Value()->TaskGroups();
    ActiveExecutionSet execution;
    execution.PlanGeneration = 7;
    execution.Partitions = {compiled.Value()};
    const auto report = executor.Execute(execution, {});
    Require(!report.CoreFatal && report.Failed == 0 && report.Executed == 256,
        std::string("Expansion callback failed") + (report.Issues.empty() ? "" : ": " + std::string(report.Issues.front().Result.Message())));
    for (const auto& probe : probes) {
        Require(probe->Seen, "Expansion callback omitted");
        Require(!probe->Arena->Query(probe->Group), "Expansion Finish did not release its group");
    }

    auto invalid = fixture.Commands;
    invalid.Accesses.front().Command.Generation = 99;
    invalid.CheckPoints.push_back({});
    RequireError(executor.Compile(invalid, AmbiguousAccessPolicy::Reject), "scheduler.async_command_access_unbound");
    invalid.Nodes.push_back(invalid.Nodes.front());
    RequireError(executor.Compile(invalid, AmbiguousAccessPolicy::Reject), "scheduler.duplicate_execution_node");
    invalid.Accesses.front().Consumer = 0;
    RequireError(executor.Compile(invalid, AmbiguousAccessPolicy::Reject), "scheduler.unconsumed_access_domain");
    invalid = fixture.Commands;
    invalid.CheckPoints.push_back({});
    RequireError(executor.Compile(invalid, AmbiguousAccessPolicy::Reject), "scheduler.invalid_check_point");
}

void TestPartitionGrantOwnershipIndex(Executor& executor) {
    struct Probe {
        AsyncScopeIdentity Scope;
        ModuleGenerationOwner Owner;
        std::uint64_t Budget = 0;
        bool Seen = false;
    };
    const auto feature = TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
    std::vector<std::shared_ptr<Probe>> probes;
    ExecutionPartitionPlan partition;
    partition.Id = ExecutionPartitionId{991};
    partition.Fingerprint = ExecutionPartitionFingerprint{992};
    // Shared Origin with different expansion, then independent Origin generation.
    const std::array ids{Node(810, 7, 2), Node(810, 7, 0),
        ExecutionNodeId{{810, 7, 2}, 0}, Node(811, 7), Node(810, 8), Node(812, 1)};
    const std::array owners{Owner(), Owner(), Owner(1, 2), Owner(1, 2, 3), Owner(2), Owner(3)};
    for (std::size_t i = 0; i < ids.size(); ++i) {
        auto probe = std::make_shared<Probe>();
        probe->Owner = owners[i];
        const auto scope = i % 2 ? AsyncScopeIdentity::Static(200 + i, 3) :
            AsyncScopeIdentity::World(World(static_cast<std::uint32_t>(20 + i), 2));
        probe->Scope = i == 4 ? AsyncScopeIdentity{} : scope;
        probe->Budget = i == 4 ? 0 : 256 + i * 64;
        probes.push_back(probe);
        SchedulerCommand command;
        command.Name = "Grant.Ownership";
        command.Owner = owners[i];
        command.Instance = probe;
        command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
            try {
            auto& p = *static_cast<Probe*>(storage);
            const auto identity = CAbiExecutionIdentity(context);
            Require(detail::CommandRunContextHostAccess::Inspect(context).Owner == p.Owner,
                "grant ownership changed the callback owner");
            const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
            TyeAbiHostExtensionRequest request{};
            request.StructSize = sizeof(request);
            request.MinimumVersion = TYE_STRUCTURED_TASK_VERSION;
            request.MinimumStructSize = sizeof(TyeStructuredTaskHostV2);
            request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
            request.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID;
            request.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
            TyeStructuredTaskHostV2 api{};
            TyeAbiModuleError error{};
            const bool available = query.QueryExtension(query.Context, &request, &api, sizeof(api), &error);
            if (p.Budget == 0) {
                Require(!available && identity.AsyncScope.Kind == 0,
                    "missing owning pin borrowed another unit's grant or scope");
            } else {
                Require(available && api.Header.InterfaceId == TYE_STRUCTURED_TASK_INTERFACE_ID,
                    "exact node ownership lost its TaskGroup grant");
                Require(identity.AsyncScope.Kind == static_cast<std::uint32_t>(p.Scope.Kind) &&
                    identity.AsyncScope.Identity == p.Scope.Identity &&
                    identity.AsyncScope.Generation == p.Scope.Generation,
                    "exact node ownership used another unit's scope");
                TyeTaskGroupRequestV1 groupRequest{};
                groupRequest.StructSize = sizeof(groupRequest);
                groupRequest.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
                groupRequest.ExtraBudgetBytes = p.Budget - AsyncHostTaskGroupBaseChargeBytes + 1;
                TyeAbiOpaqueHandle group{};
                const bool oversized = api.Begin(api.Header.Context, &groupRequest, &group, &error);
                Require(!oversized && std::string_view(error.Code) == "async.admission_work_budget_exhausted" &&
                    group.Provider == 0 && group.Generation == 0,
                    std::string("ownership upper bound: ") + error.Code);
                --groupRequest.ExtraBudgetBytes;
                const bool began = api.Begin(api.Header.Context, &groupRequest, &group, &error);
                const auto retention = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
                Require(began, std::string("ownership exact-budget Begin: ") + error.Code + " " + error.Message +
                    " provider=" + std::to_string(group.Provider) +
                    " reserved=" + std::to_string(retention.Reserved) + " resident=" + std::to_string(retention.Resident) +
                    " logicalFailures=" + std::to_string(retention.LogicalCapacityFailures) +
                    " capacityFailures=" + std::to_string(retention.CapacityFailures) +
                    " serviceFailures=" + std::to_string(retention.ServiceFailures));
                const bool joined = api.Join(api.Header.Context, group, 1'000'000, &error);
                Require(joined, std::string("ownership Join: ") + error.Code);
                const bool released = api.ReleaseGroup(api.Header.Context, group, &error);
                Require(released, std::string("ownership Release: ") + error.Code);
            }
            p.Seen = true;
            return CommandResult::Success();
            } catch (const std::exception& error) {
                return CommandResult::Failure(Severity::RecoverableError,
                    "test.grant_ownership", error.what());
            }
        };
        AsyncPlanFixture fixture;
        fixture.Id = {MakeTypeId("test.grant.ownership"), 1, i + 1};
        fixture.Commands.SourceHost = ids[i].Origin.Host;
        fixture.Commands.SourceRevision = 1;
        fixture.Commands.Nodes.push_back({ids[i], command});
        fixture.Commands.Accesses.push_back(CommandAccessBoundary{
            ids[i].Origin, TaskAccessKey(), CommandAccessMode::Read,
            "ownership-parent", {{ids[i]}, {ids[i]}}, 1, {}});
        fixture.Commands.CodeLifetimes.push_back(probe);
        fixture.Publication.Scope = i % 2 ? RuntimePlanUnitScopeKind::Static : RuntimePlanUnitScopeKind::World;
        fixture.Publication.World = scope.AsLegacyWorld();
        fixture.Publication.AsyncScope = scope;
        // A real but wrong owner pin must not confer authorization.
        const auto pinOwner = i == 4 ? Owner(77) : owners[i];
        fixture.Publication.ModulePins.push_back({pinOwner, ModuleGenerationPolicy::MultiGeneration,
            i % 2 != 0, feature, Grant(feature, scope, pinOwner, 4, 4, 256 + i * 64)});
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "ownership fixture unit rejected");
        partition.Units.push_back(unit.Value());
        partition.Commands.Nodes.insert(partition.Commands.Nodes.begin(), {ids[i], command});
        partition.Commands.Accesses.push_back(fixture.Commands.Accesses.front());
        partition.Commands.CodeLifetimes.push_back(probe);
    }
    // Later units claiming an existing node must not override the first unit,
    // including when the first has no matching pin. Preserve unit order explicitly.
    for (const auto index : {0u, 4u}) {
        AsyncPlanFixture fixture;
        fixture.Id = {MakeTypeId("test.grant.shadow"), 1, index + 1};
        fixture.Commands = partition.Units[index]->Commands();
        fixture.Publication = partition.Units[1]->Publication();
        fixture.Publication.ModulePins = {{owners[index], ModuleGenerationPolicy::MultiGeneration,
            true, feature, Grant(feature, fixture.Publication.AsyncScope, owners[index], 4, 4, 4096)}};
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "shadow ownership fixture rejected");
        partition.Units.push_back(unit.Value());
    }
    auto compiled = executor.Compile(partition);
    Require(compiled.IsSuccess(), "ownership partition compile rejected");
    ActiveExecutionSet execution;
    execution.PlanGeneration = 7;
    execution.Partitions = {compiled.Value()};
    const auto report = executor.Execute(execution, {});
    Require(!report.CoreFatal && report.Failed == 0 && report.Executed == ids.size(),
        std::string("ownership callback proof failed") +
        (report.Issues.empty() ? "" : ": " + std::string(report.Issues.front().Result.Message())));
    for (const auto& probe : probes) Require(probe->Seen, "ownership callback was omitted");
    partition.Commands.Nodes.push_back(partition.Commands.Nodes.front());
    RequireError(executor.Compile(partition), "scheduler.duplicate_execution_node");
}

// Exercise the production capability negotiator, plan compiler, invocation
// binding and retirement owner with an installed-header-only C DSO.
void TestCompiledCSourceMinimumGrant(Executor& executor) {
    struct Probe {
        using Create = uint32_t (*)(void (*)(void*, unsigned), void*, TyeWorkSourceV1*);
        using Arm = uint32_t (*)(const TyeWorkSourceHostV1*, uint64_t,
            const TyeWorkSourceV1*, TyeAbiExternalWorkV1*, TyeAbiModuleError*);
        Create CreateSource = nullptr;
        Arm ArmSource = nullptr;
        void (*Drained)(void*) = nullptr;
        void (*Discard)(void*) = nullptr;
        uint32_t (*Complete)(const TyeAbiExternalWorkV1*) = nullptr;
        std::array<std::atomic<bool>, 10> Seen{};
        bool Accepted = false;
        bool ShouldAccept = false;
        std::uint32_t Scope = 0;
    };
    constexpr auto charge = AsyncHostWorkTokenBaseChargeBytes + AsyncHostTaskGroupBaseChargeBytes +
        sizeof(ExternalWorkSource) + sizeof(std::shared_ptr<const void>) + AsyncHostTaskBaseChargeBytes;
    const std::vector<std::string> required{"work-token", "trigger", "completion-adapter"};
    for (bool isStatic : {false, true}) for (bool sufficient : {false, true}) {
        auto probe = std::make_shared<Probe>();
        probe->ShouldAccept = sufficient;
        probe->Scope = isStatic ? TYE_ABI_ASYNC_SCOPE_STATIC : TYE_ABI_ASYNC_SCOPE_WORLD;
        {
            auto opened = service::SharedLibrary::Open(TYE_WORK_LIFECYCLE_C_CONSUMER_PATH);
            Require(opened.IsSuccess(), "compiled C source library did not open");
            auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
            auto symbol = [&](auto& out, const char* name) {
                auto found = library->FindSymbol(name); Require(found.IsSuccess(), name);
                auto pointer = found.Value(); static_assert(sizeof(out) == sizeof(pointer));
                std::memcpy(&out, &pointer, sizeof(out));
            };
            symbol(probe->CreateSource, "CreateSource"); symbol(probe->ArmSource, "ArmSource");
            symbol(probe->Drained, "MarkUnstartedDrained"); symbol(probe->Complete, "CompleteUnstarted");
            symbol(probe->Discard, "DiscardUnadmitted");
            auto fixture = MakeAsyncPlanFixture();
            if (isStatic) ConfigureStaticAsyncFixture(fixture);
            fixture.Probe->IdentityOnly = true;
            fixture.Lifetime = library;
            fixture.Commands.CodeLifetimes = {library};
            fixture.Publication.AsyncTriggers.front().CodeLifetime = library;
            auto negotiated = service::NegotiateAsyncCapability(required, {}, false, 1, 1, 1, 1,
                static_cast<std::uint32_t>(charge - (sufficient ? 0 : 1)), 64);
            Require(negotiated.IsSuccess(), "minimal source declaration did not negotiate");
            const auto& limits = negotiated.Value();
            auto& pin = fixture.Publication.ModulePins.front();
            pin.AsyncFeatures = limits.GrantedFeatures;
            pin.Async = Grant(limits.GrantedFeatures, fixture.Publication.AsyncScope, pin.Owner,
                limits.MaxAdmittedTasks, limits.MaxNestedDepth, limits.WorkBudgetBytes, limits.ResultBudgetBytes);
            auto& command = fixture.Commands.Nodes.front().Command;
            command.Instance = probe;
            command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
                auto& p = *static_cast<Probe*>(storage);
                Require(CAbiExecutionIdentity(context).AsyncScope.Kind == p.Scope,
                    "compiled C source lost its negotiated scope");
                auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
                TyeAbiHostExtensionRequest request{};
                request.StructSize = sizeof(request); request.MinimumVersion = 1;
                request.MinimumStructSize = sizeof(TyeWorkSourceHostV1);
                request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
                request.InterfaceId = TYE_WORK_SOURCE_HOST_INTERFACE_ID;
                request.ContractHash = TYE_WORK_SOURCE_HOST_CONTRACT_HASH;
                TyeWorkSourceHostV1 api{}; TyeAbiModuleError error{};
                Require(query.QueryExtension(query.Context, &request, &api, sizeof(api), &error),
                    "compiled minimum-grant source extension unavailable");
                Require(api.GrantedFeatures == AsyncWorkCompletionFeatureMask,
                    "compiled lifecycle table broadened its grant");
                TyeWorkSourceV1 source{};
                Require(p.CreateSource([](void* control, unsigned event) {
                    static_cast<Probe*>(control)->Seen[event].store(true, std::memory_order_release);
                }, &p, &source), "compiled C source creation failed");
                p.Drained(source.Context);
                TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work);
                p.Accepted = p.ArmSource(&api, MakeTypeId("test.async.plan.trigger"), &source, &work, &error) != 0;
                Require(p.Accepted == p.ShouldAccept, "compiled source did not enforce complete cleanup charge");
                if (p.Accepted) Require(p.Complete(&work), "compiled C source completion failed");
                else {
                    Require(error.Code[0] && !p.Seen[5].load(), "compiled rejection transferred source ownership");
                    p.Discard(source.Context);
                }
                return CommandResult::Success();
            };
            auto unit = BuildAsyncUnit(fixture); Require(unit.IsSuccess(), "minimal C source unit failed");
            auto plan = BuildAsyncPlan(unit.Value()); Require(plan.IsSuccess(), "minimal C source plan failed");
            auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
            Require(partitions && partitions.Value().size() == 1, "minimal C source partition failed");
            auto compiled = executor.Compile(partitions.Value().front());
            Require(compiled.IsSuccess(), "minimal C source compile failed");
            ActiveExecutionSet execution; execution.PlanGeneration = 7;
            execution.Partitions.push_back(compiled.Value());
            const auto executed = executor.Execute(execution, {});
            Require(!executed.CoreFatal && executed.Failed == 0, "minimal C source execution failed");
            auto* runtime = compiled.Value()->AsyncState();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            do {
                runtime->PumpRetirement();
                Require(std::chrono::steady_clock::now() < deadline, "compiled source retirement stalled");
                std::this_thread::yield();
            } while (runtime->HasRetirementBlocker(Owner()));
            Require(probe->Seen[5].load() == sufficient && runtime->Snapshot().Work.empty(),
                "compiled source ownership did not settle");
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!probe->Seen[9].load(std::memory_order_acquire)) {
            Require(std::chrono::steady_clock::now() < deadline, "compiled source DSO pin remained");
            std::this_thread::yield();
        }
    }
}

void TestCallbackLedgerReservationPrecedesInvocation(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    auto runs = std::make_shared<std::atomic<std::size_t>>(0);
    fixture.Commands.Nodes.front().Command.Instance = runs;
    fixture.Commands.Nodes.front().Command.Invoke = [](
        void* storage, CommandRunContext&) noexcept {
        static_cast<std::atomic<std::size_t>*>(storage)->fetch_add(
            1, std::memory_order_release);
        return CommandResult::Success();
    };
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "callback-ledger unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "callback-ledger plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions && partitions.Value().size() == 1,
            "callback-ledger plan did not partition");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "callback-ledger partition did not compile");
    auto* async = compiled.Value()->AsyncState();
    Require(async != nullptr, "callback-ledger runtime was not constructed");
    const auto before = async->Snapshot();

    ActiveExecutionSet execution;
    execution.PlanGeneration = 7;
    execution.Partitions.push_back(compiled.Value());
    async_command_context_test::FailNextCallbackLedgerReservation();
    const auto rejected = executor.Execute(execution, {});
    const auto after = async->Snapshot();
    Require(
        rejected.Failed == 1 && rejected.CoreFatal &&
            rejected.StopReason == ExecutionStopReason::None && !rejected.Issues.empty() &&
            runs->load(std::memory_order_acquire) == 0 &&
            after.Revision == before.Revision &&
            after.BudgetBytes == before.BudgetBytes &&
            after.PendingCompletions == before.PendingCompletions &&
            after.Work.size() == before.Work.size() &&
            after.Results.size() == before.Results.size() &&
            after.LocalStates.size() == before.LocalStates.size(),
        "callback ledger allocation failure entered module code or mutated async state");

    const auto recovered = executor.Execute(execution, {});
    Require(!recovered.CoreFatal && recovered.Failed == 0 &&
                runs->load(std::memory_order_acquire) == 1,
            "callback admission did not recover after ledger allocation failure");
}

void TestImmutableGrantFingerprintAndPlanValidation() {
    const auto owner = Owner(41, 3, 9);
    const auto baseline = Grant(
        AllAsyncHostFeatures,
        AsyncScopeIdentity::Static(700, 2),
        owner, 7, 5, 2048, 4096);
    const auto expected = baseline.PlanFingerprint;
    const auto changed = [&](auto mutate, std::string_view field) {
        auto value = baseline;
        mutate(value);
        value.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, value);
        Require(
            value.PlanFingerprint != expected,
            "Host async plan fingerprint ignored field " +
                std::string(field) + ".");
    };
    changed([](auto& value) { value.Scope = AsyncScopeIdentity::World(World()); },
            "scopeKind");
    changed([](auto& value) { ++value.Scope.Identity; }, "scopeIdentity");
    changed([](auto& value) { ++value.Scope.Generation; }, "scopeGeneration");
    changed([](auto& value) {
        value.GrantedFeatures ^=
            AsyncHostFeatureBit(AsyncHostFeature::TaskGroup);
    }, "grantedFeatures");
    changed([](auto& value) { ++value.QueueDepth; }, "queueDepth");
    changed([](auto& value) { ++value.MaxAdmittedTasks; }, "maxAdmittedTasks");
    changed([](auto& value) { --value.MaxExecutingTasks; }, "maxExecutingTasks");
    changed([](auto& value) { ++value.MaxNestedDepth; }, "maxNestedDepth");
    changed([](auto& value) { ++value.WorkBudgetBytes; }, "workBudgetBytes");
    changed([](auto& value) { ++value.ResultBudgetBytes; }, "resultBudgetBytes");
    changed([](auto& value) {
        value.SynchronousFallbackSelected =
            !value.SynchronousFallbackSelected;
    }, "synchronousFallback");
    changed([](auto& value) { ++value.PackageRevision; }, "packageRevision");
    changed([](auto& value) { ++value.PolicyRevision; }, "policyRevision");
    auto priorPolicy = baseline;
    priorPolicy.PolicyRevision = 2;
    priorPolicy.PlanFingerprint =
        ComputeAsyncRuntimePlanFingerprint(owner, priorPolicy);
    Require(
        priorPolicy.PlanFingerprint != expected && !priorPolicy.IsValid(),
        "A grant from the previous Host charge policy revision remained valid.");
    changed([](auto& value) { ++value.DeclarationHash; }, "declarationHash");
    changed([](auto& value) { ++value.ManifestFingerprint; },
            "manifestFingerprint");
    changed([](auto& value) { ++value.PlanInputFingerprint; },
            "planInputFingerprint");

    auto fixture = MakeAsyncPlanFixture();
    fixture.Publication.ModulePins[0].Async.MaxAdmittedTasks++;
    RequireError(
        BuildAsyncUnit(fixture),
        "scheduler.plan_async_fingerprint_invalid");

    fixture = MakeAsyncPlanFixture();
    fixture.Publication.ModulePins[0].Async = {};
    RequireError(
        BuildAsyncUnit(fixture),
        "scheduler.plan_async_grant_invalid");
}

#if defined(__unix__) || defined(__APPLE__)
void TestExtensionQueryShortRecord(std::string_view route) {
    const auto pageSize = ::sysconf(_SC_PAGESIZE);
    Require(pageSize > 0, "Extension query guard page size.");
    struct Mapping {
        void* Address;
        std::size_t Size;
        ~Mapping() { if (Address != MAP_FAILED) ::munmap(Address, Size); }
    } mapping{::mmap(nullptr, 2 * static_cast<std::size_t>(pageSize), PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANON, -1, 0), 2 * static_cast<std::size_t>(pageSize)};
    Require(mapping.Address != MAP_FAILED, "Extension query guard mapping.");
    auto* end = static_cast<std::byte*>(mapping.Address) + pageSize;
    Require(::mprotect(end, pageSize, PROT_NONE) == 0, "Extension query guard protection.");
    static_assert(alignof(TyeAbiHostExtensionRequest) <= 8);
    const auto check = [&](const TyeAbiHostExtensionQueryApi& query, TyeAbiHostExtensionRequest valid) {
        alignas(std::max_align_t) std::array<std::byte, 256> output;
        for (const std::uint32_t declared : {0u, 4u, 8u, 16u, 24u, 32u, 40u, 47u}) {
            // Only an aligned prefix is accessible; even reading InterfaceId on
            // the smallest record crosses into the protected page.
            const auto accessible = std::max(8u, (declared + 7u) & ~7u);
            auto* prefix = end - accessible;
            std::memset(prefix, 0, accessible);
            std::memcpy(prefix, &declared, sizeof(declared));
            output.fill(std::byte{0xa5}); const auto before = output;
            TyeAbiModuleError error{};
            Require(!query.QueryExtension(query.Context,
                reinterpret_cast<const TyeAbiHostExtensionRequest*>(prefix), output.data(), output.size(), &error) &&
                std::string_view(error.Code) == "host.extension_query_rejected" && output == before,
                "An incomplete extension request was read, forwarded, or changed output.");
            Require(query.QueryExtension(query.Context, &valid, output.data(), output.size(), &error),
                "Short-record rejection damaged the live callback query.");
        }
        // These dispatchers have always accepted a complete extensible prefix.
        struct Extended { TyeAbiHostExtensionRequest Request; std::byte Tail[8]{}; } extended{valid};
        extended.Request.StructSize = sizeof(extended);
        TyeAbiModuleError error{};
        Require(query.QueryExtension(query.Context, &extended.Request, output.data(), output.size(), &error),
            "Extension query lost its existing larger-record compatibility.");
    };
    const auto request = [](std::uint64_t id, std::uint64_t hash, std::uint32_t scope, std::uint32_t size) {
        TyeAbiHostExtensionRequest r{}; r.StructSize = sizeof(r); r.MinimumVersion = 1;
        r.InterfaceId = id; r.ContractHash = hash; r.Scope = scope; r.MinimumStructSize = size; return r;
    };
    if (route == "command") {
        const auto owner = Owner(885, 1, 1); const auto command = Node(88501, 1);
        const auto world = World(885, 1); const auto scope = AsyncScopeIdentity::World(world);
        auto runtime = std::make_shared<AsyncExecutionRuntime>(885001);
        auto context = detail::CommandRunContextHostAccess::Create(command.Origin, {},
            {1, 2, command.Origin.Host, command.Origin.Slot, command.Origin.Generation}, {7, 1, owner, world});
        AsyncCommandInvocationBinding binding;
        binding.Runtime = runtime; binding.Node = command; binding.Owner = owner; binding.World = scope;
        binding.ExecutionSet = 1; binding.PlanGeneration = 7; binding.Partition = 1; binding.Epoch = 2;
        binding.GrantedFeatures = AllAsyncHostFeatures; binding.Grant = Grant(AllAsyncHostFeatures, scope, owner);
        binding.CodeLifetime = std::make_shared<int>(885);
        detail::AsyncCommandInvocationScope invocation(context, std::move(binding));
        check(MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true),
            request(TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID, TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH,
                TYE_ABI_HOST_SCOPE_COMMAND_RUN, sizeof(TyeAbiAsyncWorkHostApi)));
        Require(invocation.Finish().IsSuccess(), "Short-record Command cleanup.");
    } else if (route == "resource" || route == "access") {
        EventLog events; ResourceManager resources(events); const auto owner = Owner(885, 1, 1);
        auto host = resources.CreateResourceHostApi(owner); Require(host.IsSuccess(), "Short-record Resource route.");
        auto pin = std::make_shared<int>(885);
        auto scope = CreateResourceLoadScope(host.Value().Api, owner, {88501, 1, 1}, pin);
        Require(scope.IsSuccess(), "Short-record Resource scope.");
        ResourceLoadInvocation invocation{scope.Value().get(), TYE_ABI_HOST_SCOPE_COMMAND_BIND, {}, nullptr,
            host.Value().Api, owner, {88501, 1, 1}, pin};
        invocation.Fallback = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_BIND, nullptr, false);
        {
            HostCallbackContext<ResourceLoadInvocation> callback(invocation, AllocateHostInvocationIdentity());
            const auto resourceQuery = MakeResourceLoadExtensionQuery(invocation);
            if (route == "resource") {
                check(resourceQuery, request(TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH,
                    TYE_ABI_HOST_SCOPE_COMMAND_BIND, sizeof(TyeAbiResourceLoadHostV1)));
            } else {
                auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
                Require(budget.IsSuccess(), "Short-record Access budget.");
                auto directory = AccessRegistry::Create(885, std::move(budget).Value());
                Require(directory.IsSuccess(), "Short-record Access directory.");
                auto binding = std::make_shared<CommandBindingState>();
                CommandBindContext command({88501, 1, 1}, {}, binding);
                const auto grant = Grant(AllAsyncHostFeatures, AsyncScopeIdentity::World(World(885, 1)), owner);
                AccessBindInvocation access(directory.Value().get(), command, invocation, owner, grant, resourceQuery);
                check(access.QueryApi(), request(TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH,
                    TYE_ABI_HOST_SCOPE_COMMAND_BIND, sizeof(TyeAccessBindV1)));
            }
        }
        scope.Value()->Cancel();
    } else {
        Require(route == "codec", "Unknown short-record query route.");
        ResourceCodecRegistrationInvocation invocation{}; invocation.ModuleId = "test.short.record.codec";
        invocation.Fallback = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_MODULE_LOAD, nullptr, false);
        HostCallbackContext<ResourceCodecRegistrationInvocation> callback(invocation, AllocateHostInvocationIdentity());
        check(MakeResourceCodecRegistrationQuery(invocation), request(TYE_ABI_RESOURCE_CODEC_PROVIDER_ID,
            TYE_ABI_RESOURCE_CODEC_PROVIDER_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD, sizeof(TyeAbiResourceCodecProviderHostV1)));
    }
    std::cout << "Short extension record rejected before routing: " << route << '\n';
}
#endif

void TestCallbackHostTablesDoNotReviveOnContextReuse() {
    const auto owner = Owner(881, 1, 1);
    const auto command = Node(88101, 1);
    const auto world = World(881, 1);
    const auto scope = AsyncScopeIdentity::World(world);
    auto lifetime = std::make_shared<int>(881);
    auto runtime = std::make_shared<AsyncExecutionRuntime>(881001);
    auto context = detail::CommandRunContextHostAccess::Create(command.Origin, {},
        {1, 2, command.Origin.Host, command.Origin.Slot, command.Origin.Generation}, {7, 1, owner, world});
    const auto binding = [&] {
        AsyncCommandInvocationBinding value;
        value.Runtime = runtime; value.Node = command; value.Owner = owner; value.World = scope;
        value.ExecutionSet = 1; value.PlanGeneration = 7; value.Partition = 1; value.Epoch = 2;
        value.GrantedFeatures = AllAsyncHostFeatures; value.Grant = Grant(AllAsyncHostFeatures, scope, owner);
        value.CodeLifetime = lifetime;
        return value;
    };
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request); request.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    request.MinimumStructSize = sizeof(TyeAbiAsyncWorkHostApi); request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    request.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID; request.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    TyeAbiHostExtensionQueryApi savedQuery{}; TyeAbiAsyncWorkHostApi savedWork{};
    ResourceLoadInvocation outer{}; outer.CallbackScope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    TyeAbiHostExtensionQueryApi savedOuter{};
    TyeAbiOpaqueHandle local{};
    {
        detail::AsyncCommandInvocationScope original(context, binding());
        savedQuery = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        TyeAbiModuleError error{};
        Require(savedQuery.QueryExtension(savedQuery.Context, &request, &savedWork, sizeof(savedWork), &error),
            "Could not acquire the original callback Work table.");
        TyeAbiAsyncLocalStateRequest state{};
        state.StructSize = sizeof(state); state.Execution = CAbiExecutionIdentity(context);
        state.StateType = MakeTypeId("test.async.callback.identity.local"); state.InitialValue = 881; state.BudgetBytes = 0;
        Require(savedWork.LocalBind(savedWork.Context, &state, &local, &error),
            "Could not bind a legitimate callback LocalState.");
        {
        outer.Fallback = savedQuery;
        HostCallbackContext<ResourceLoadInvocation> loadCallback(outer, HostCallbackExecutionScope::CurrentIdentity());
        savedOuter = MakeResourceLoadExtensionQuery(outer);
        TyeAbiAsyncWorkHostApi wrapped{};
        Require(savedOuter.QueryExtension(savedOuter.Context, &request, &wrapped, sizeof(wrapped), &error),
            "The original production Resource wrapper did not forward the live Work query.");
        }
        Require(original.Finish().IsSuccess(), "Original callback did not finish normally.");
    }
    bool staleQueryRejected = false, staleWorkRejected = false, staleOuterRejected = false;
    {
        detail::AsyncCommandInvocationScope next(context, binding());
        const auto freshQuery = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        TyeAbiAsyncWorkHostApi freshWork{}, rejected{}; TyeAbiModuleError error{};
        Require(freshQuery.QueryExtension(freshQuery.Context, &request, &freshWork, sizeof(freshWork), &error),
            "A new live callback could not acquire its own Work table.");
        TyeAbiAsyncLocalStateView current{}; current.StructSize = sizeof(current);
        Require(freshWork.LocalQuery(freshWork.Context, local, &current, &error) && current.Value == 881,
            "A valid new callback could not query its original plan LocalState.");
        {
        outer.Fallback = freshQuery;
        HostCallbackContext<ResourceLoadInvocation> loadCallback(outer, HostCallbackExecutionScope::CurrentIdentity());
        const auto freshOuter = MakeResourceLoadExtensionQuery(outer);
        TyeAbiAsyncWorkHostApi wrapped{};
        Require(freshOuter.QueryExtension(freshOuter.Context, &request, &wrapped, sizeof(wrapped), &error) &&
            wrapped.LocalQuery(wrapped.Context, local, &current, &error) && current.Value == 881,
            "A live production Resource wrapper lost its original Work consumer.");
        TyeAbiAsyncWorkHostApi expired{}; const auto unchanged = expired;
        staleOuterRejected = !savedOuter.QueryExtension(savedOuter.Context, &request, &expired, sizeof(expired), &error) &&
            std::memcmp(&expired, &unchanged, sizeof(expired)) == 0;
        std::thread foreign([&] {
            TyeAbiModuleError threadError{}; auto output = unchanged;
            Require(!freshOuter.QueryExtension(freshOuter.Context, &request, &output, sizeof(output), &threadError) &&
                !std::memcmp(&output, &unchanged, sizeof(output)), "Resource wrapper crossed its original callback thread.");
        });
        foreign.join();
        const auto before = rejected;
        staleQueryRejected = !savedQuery.QueryExtension(savedQuery.Context, &request, &rejected, sizeof(rejected), &error) &&
            std::memcmp(&rejected, &before, sizeof(before)) == 0;
        TyeAbiAsyncLocalStateView stale{}; stale.StructSize = sizeof(stale);
        const auto untouched = stale;
        staleWorkRejected = !savedWork.LocalQuery(savedWork.Context, local, &stale, &error) &&
            std::memcmp(&stale, &untouched, sizeof(stale)) == 0;
        }
        Require(next.Finish().IsSuccess(), "Reused live Command context did not finish normally.");
    }
    auto stopped = runtime->PrepareQuiesce(owner, scope, AsyncCancelReason::Quiesce);
    Require(stopped && runtime->CommitQuiesce(stopped.Value()), "Callback identity fixture did not quiesce normally.");
    static_cast<void>(runtime->PumpRetirement(owner, scope));
    Require(staleQueryRejected && staleWorkRejected,
        "Expired callback Host tables revived when the same live Command context was reused.");
    Require(staleOuterRejected,
        "Expired production ResourceLoad outer query revived into the next callback.");
}

void TestBaseCommandHostDoesNotRevive(ExecutionMode mode, bool bindOnly = false) {
    struct Probe {
        TyeAbiCommandRunHostApi Saved{};
        TyeAbiCommandBindHostApi SavedBind{};
        TyeAbiHandle ExpectedWorld{};
        unsigned Calls = 0, Resolves = 0, Releases = 0;
        unsigned Binds = 0;
        bool Legal = true, StaleResolveRejected = false, StaleReleaseRejected = false;
        bool StaleBindRejected = false, ForeignRejected = true;
        static TyeAbiCommandResult TYE_ABI_CALL Run(void* opaque, const TyeAbiCommandRunHostApi* host) {
            auto& p = *static_cast<Probe*>(opaque); ++p.Calls;
            TyeAbiModuleError error{};
            const TyeAbiOpaqueHandle token{7, 0, 88402};
            TyeAbiControlAccessView view{};
            if (p.Calls == 2) {
                p.StaleResolveRejected = !p.Saved.ResolveControl(p.Saved.Context, token, &view, &error);
                p.StaleReleaseRejected = !p.Saved.ReleaseBorrow(p.Saved.Context, token, &error);
            }
            p.Legal = p.Legal && host->ResolveControl(host->Context, token, &view, &error) &&
                host->ReleaseBorrow(host->Context, view.Borrow, &error);
            std::thread other([&] {
                TyeAbiControlAccessView foreign{}; TyeAbiModuleError error{};
                p.ForeignRejected = p.ForeignRejected && !host->ResolveControl(host->Context, token, &foreign, &error) &&
                    !host->ReleaseBorrow(host->Context, token, &error);
            });
            other.join();
            if (p.Calls == 1) p.Saved = *host;
            TyeAbiCommandResult result{}; result.StructSize = sizeof(result); result.Status = TYE_ABI_COMMAND_SUCCESS;
            return result;
        }
    };
    auto probe = std::make_shared<Probe>();
    auto persistent = std::make_shared<CAbiPersistentCommand>();
    persistent->Context = probe.get(); persistent->RunCallback = &Probe::Run;
    persistent->CodeLifetime = probe; persistent->ObjectLifetime = std::make_shared<CAbiObjectLifetimeCell>(probe);
    probe->ExpectedWorld = {persistent->World.Index, persistent->World.Generation};
    persistent->Controls.Context = probe.get();
    persistent->Controls.Resolve = [](void* opaque, abi::ControlAccessToken token, const abi::ExecutionContextIdentity*,
        abi::ControlAccessView* output, abi::ModuleError*) noexcept {
        auto& p = *static_cast<Probe*>(opaque); ++p.Resolves;
        *output = {}; output->StructSize = sizeof(*output); output->Token = token; output->Instance = &p;
        return 1u;
    };
    persistent->Controls.Release = [](void* opaque, abi::ControlAccessToken, abi::ModuleError*) noexcept {
        ++static_cast<Probe*>(opaque)->Releases; return 1u;
    };
    persistent->BindCallback = [](void* opaque, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError*) {
        auto& p = *static_cast<Probe*>(opaque); ++p.Binds;
        TyeAbiModuleError error{};
        if (p.Binds == 2) p.StaleBindRejected =
            !p.SavedBind.AssociateWorld(p.SavedBind.Context, p.ExpectedWorld, &error) &&
            !p.SavedBind.DeclareAccess(p.SavedBind.Context, 1, 1, 1, 1, TYE_ABI_ACCESS_READ, &error);
        p.Legal = p.Legal && host->AssociateWorld(host->Context, p.ExpectedWorld, &error) &&
            host->DeclareAccess(host->Context, 1, 1, 1, 1, TYE_ABI_ACCESS_READ, &error);
        if (p.Binds == 1) p.SavedBind = *host;
        return 1u;
    };
    if (bindOnly) {
        auto binding = std::make_shared<CommandBindingState>();
        CommandBindContext bind(Node(88402,1).Origin, {}, binding);
        persistent->BindCurrent(bind); persistent->BindCurrent(bind);
        std::cout << "Base Bind Host window: calls=" << probe->Binds << " legal=" << probe->Legal
            << " stale_rejected=" << probe->StaleBindRejected << '\n';
        Require(bind.Diagnostics().empty() && probe->Legal && probe->Binds == 2 && probe->StaleBindRejected,
            "A base Bind table revived or a legal Bind operation was lost.");
        return;
    }
    CommandPackage<SchedulerCommand> package;
    package.SourceHost = 88402; package.SourceRevision = 1; package.CodeLifetimes = {probe};
    SchedulerCommand command; command.Instance = persistent; command.Affinity = ExecutionAffinity::SchedulerThread;
    command.Invoke = [](void* p, CommandRunContext& context) noexcept { return static_cast<CAbiPersistentCommand*>(p)->Run(context); };
    package.Nodes.push_back({Node(88402,1), command});
    Executor executor;
    auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
    Require(graph.IsSuccess(), "Base Run Host graph did not compile.");
    for (unsigned epoch = 1; epoch <= 2; ++epoch) {
        auto report = executor.Execute(graph.Value(), {});
        Require(report.Executed == 1 && !report.CoreFatal && probe->Legal, "Live base Run Host lost legal control operations.");
    }
    std::cout << "Base Run Host window: mode=" << ExecutionModeName(mode) << " calls=" << probe->Calls
        << " resolves=" << probe->Resolves << " releases=" << probe->Releases
        << " stale_resolve_rejected=" << probe->StaleResolveRejected << " stale_release_rejected=" << probe->StaleReleaseRejected << '\n';
    Require(probe->StaleResolveRejected && probe->StaleReleaseRejected && probe->ForeignRejected && probe->Resolves == 2 && probe->Releases == 2,
        "A saved base Command Run Host revived in the next callback.");
}

void TestBindV2Environment() {
    struct Probe {
        TyeAbiCommandBindHostApi Saved{};
        LogicalCommandId Actual{88403, 3, 7};
        std::shared_ptr<const CommandContextTable> Expected, Copied;
        std::array<ModuleGenerationOwner, 2> Providers{Owner(31,2,1), Owner(32,1,4)};
        std::shared_ptr<const void> Code = std::make_shared<int>(5);
        std::shared_ptr<CommandBindingState> Recorder;
        AsyncTaskGroupRuntime* Tasks = nullptr;
        AsyncTaskGroupHandle ParentGroup{};
        TyeAbiCommandBindHostApi Current{};
        std::thread::id Parent = std::this_thread::get_id();
        std::atomic<bool> Helped{false}, TaskRefused{true};
        unsigned Calls = 0;
        bool CopiedAfterEndRejected = false;
        static bool Validate(const void* p, CommandAccessKey key, std::uint64_t revision) noexcept {
            return p && key.Domain == MakeTypeId("test.bind.v2.layout") && revision == 1;
        }
        static bool Claim(const void*, CommandAccessKey, std::uint64_t) noexcept { return true; }
        static void Release(const void*) noexcept {}
        CommandAccessDeclaration Access() const {
            return {Actual, {MakeTypeId("test.bind.v2.layout"),1,1,1}, CommandAccessMode::Read,
                "Bind v2 native proof", {1,this,&Validate,&Claim,&Release,Code}};
        }
    };
    auto p = std::make_shared<Probe>();
    AsyncTaskGroupRuntime tasks(8840301, {.WorkerConcurrency=1}); p->Tasks=&tasks;
    auto contexts = std::make_shared<CommandContextTable>();
    contexts->Entries[MakeTypeId("test.bind.v2.ancestor")] = {p.get(),p.get()}; p->Expected = contexts;
    CAbiPersistentCommand command;
    command.Context = p.get(); command.Owner = Owner(); command.CodeLifetime = p;
    command.ObjectLifetime = std::make_shared<CAbiObjectLifetimeCell>(p);
    command.BindCallback = [](void* opaque, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* failure) {
        auto& p = *static_cast<Probe*>(opaque); ++p.Calls;
        try {
        TyeAbiModuleError error{};
        TyeAbiCommandBindEnvironmentV2 environment{}; environment.StructSize = sizeof(environment);
        const auto empty = environment;
        if (p.Calls == 2) {
            Require(!p.Saved.GetEnvironment(p.Saved.Context, &environment, &error) &&
                !std::memcmp(&environment,&empty,sizeof(empty)), "Old Bind environment revived.");
            std::shared_ptr<const CommandContextTable> copied;
            Require(!p.Saved.CopyNativeContexts(p.Saved.Context,abi::CommandBindNativeContractHash,&copied,
                sizeof(copied),alignof(decltype(copied)),&error) && !copied, "Old Bind native context copy revived.");
            auto access = p.Access();
            Require(!p.Saved.DeclareNativeAccess(p.Saved.Context,abi::CommandBindNativeContractHash,&access,
                sizeof(access),alignof(decltype(access)),&error), "Old native declaration revived.");
        }
        Require(host->InterfaceVersion == 2 && host->ContractHash == TYE_ABI_COMMAND_BIND_HOST_CONTRACT_HASH,
            "Bind v2 was not delivered.");
        for (unsigned repeat=0; repeat<2; ++repeat) {
            Require(host->GetEnvironment(host->Context,&environment,&error) &&
                environment.Command.Host == p.Actual.Host && environment.Command.Slot == p.Actual.Slot &&
                environment.Command.Generation == p.Actual.Generation && environment.Owner.Module.Index == Owner().Module.Index &&
                environment.CapabilityProviderCount == 2 && environment.CapabilityProviderScopeSpecified == 1 &&
                environment.NativeContractHash == abi::CommandBindNativeContractHash,
                "Actual Bind identity/complete provider scope was lost.");
        }
        std::array<TyeAbiGenerationOwner,2> providers{};
        std::uint32_t written=99;
        Require(host->CopyCapabilityProviders(host->Context,providers.data(),providers.size(),&written,&error) && written==2 &&
            providers[0].Module.Index==31 && providers[1].Module.Index==32 && providers[1].CodeGeneration==4,
            "Complete provider values were not copied.");
        const auto beforeProviders=providers;written=99;
        Require(!host->CopyCapabilityProviders(host->Context,providers.data(),1,&written,&error) && written==99 &&
            !std::memcmp(providers.data(),beforeProviders.data(),sizeof(providers)), "Partial provider copy changed output.");
        std::shared_ptr<const CommandContextTable> copied;
        Require(!host->CopyNativeContexts(host->Context,abi::CommandBindNativeContractHash^1,&copied,
            sizeof(copied),alignof(decltype(copied)),&error) && !copied, "Wrong native representation was accepted.");
        Require(host->CopyNativeContexts(host->Context,abi::CommandBindNativeContractHash,&copied,
            sizeof(copied),alignof(decltype(copied)),&error) && copied==p.Expected,
            "SDK context owner changed or used a cache.");
        p.Copied=copied;
        std::shared_ptr<const CommandContextTable> alias(p.Code, nullptr);
        const auto aliasOwner=alias;
        Require(!host->CopyNativeContexts(host->Context,abi::CommandBindNativeContractHash,&alias,
            sizeof(alias),alignof(decltype(alias)),&error) && !alias.owner_before(aliasOwner) && !aliasOwner.owner_before(alias),
            "An alias-null owner was treated as a constructed empty output.");
        auto access=p.Access();
        Require(host->DeclareNativeAccess(host->Context,abi::CommandBindNativeContractHash,&access,
            sizeof(access),alignof(decltype(access)),&error), "Valid layout evidence was lost.");
        auto wrong=access;wrong.Command.Generation++;
        Require(!host->DeclareNativeAccess(host->Context,abi::CommandBindNativeContractHash,&wrong,
            sizeof(wrong),alignof(decltype(wrong)),&error), "Wrong Command acquired declaration authority.");
        {
            ResourceLoadInvocation nested{};
            HostCallbackContext<ResourceLoadInvocation> foreign(nested, AllocateHostInvocationIdentity());
            environment=empty;
            Require(!host->GetEnvironment(host->Context,&environment,&error) &&
                !std::memcmp(&environment,&empty,sizeof(empty)), "Another callback inherited Bind environment authority.");
            Require(!host->DeclareNativeAccess(host->Context,abi::CommandBindNativeContractHash,&access,
                sizeof(access),alignof(decltype(access)),&error), "Another callback inherited layout authority.");
        }
        Require(host->GetEnvironment(host->Context,&environment,&error), "Parent Bind did not restore.");
        bool foreignRejected=false;
        std::thread foreign([&] {
            auto output=empty;TyeAbiModuleError error{};
            foreignRejected=!host->GetEnvironment(host->Context,&output,&error) &&
                !std::memcmp(&output,&empty,sizeof(empty));
        });foreign.join();Require(foreignRejected,"Bind environment crossed its actual thread.");
        p.Current=*host;p.Helped=false;p.TaskRefused=true;
        auto group=p.Tasks->BeginTaskGroup(TaskGroupRequest(p.Code,p.ParentGroup));
        Require(group.IsSuccess(),"Bind helping task group was not admitted.");
        for (unsigned i=0;i!=16;++i) {
            AsyncTaskRequest task;task.Instance=std::shared_ptr<void>(&p,[](void*){});
            task.Invoke=[](void* value,const AsyncTaskContext&) noexcept {
                auto& p=*static_cast<Probe*>(value);
                if(std::this_thread::get_id()!=p.Parent) {
                    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
                    while(!p.Helped.load()&&std::chrono::steady_clock::now()<until)std::this_thread::yield();
                    return true;
                }
                p.Helped=true;
                TyeAbiCommandBindEnvironmentV2 view{};view.StructSize=sizeof(view);const auto before=view;TyeAbiModuleError error{};
                if(p.Current.GetEnvironment(p.Current.Context,&view,&error)||std::memcmp(&view,&before,sizeof(view)))p.TaskRefused=false;
                return true;
            };
            Require(p.Tasks->Submit(group.Value(),std::move(task)).IsSuccess(),"Bind helping task was not submitted.");
        }
        Require(p.Tasks->Join(group.Value(),1000000000).IsSuccess()&&p.Tasks->ReleaseTaskGroup(group.Value()).IsSuccess(),
            "Bind helping tasks did not physically return.");
        Require(p.Helped&&p.TaskRefused&&host->GetEnvironment(host->Context,&environment,&error),
            "Task helping used the parent Bind window or did not restore it.");
        copied.reset();
        async_stop_allocation_probe::Reject=true;
        bool safe=false;
        try { safe=host->GetEnvironment(host->Context,&environment,&error) &&
            host->CopyNativeContexts(host->Context,abi::CommandBindNativeContractHash,&copied,
                sizeof(copied),alignof(decltype(copied)),&error); }
        catch (...) {}
        async_stop_allocation_probe::Reject=false;
        Require(safe && copied==p.Expected,"Read-only Bind environment allocated or lost its owner.");
        const auto beforeAccesses=p.Recorder->Accesses.size();
        auto additional=access;additional.Key.Object++;
        bool declarationRejected=false;
        async_stop_allocation_probe::Reject=true;
        try { declarationRejected=!host->DeclareNativeAccess(host->Context,abi::CommandBindNativeContractHash,&additional,
            sizeof(additional),alignof(decltype(additional)),&error); } catch (...) {}
        async_stop_allocation_probe::Reject=false;
        Require(declarationRejected&&p.Recorder->Accesses.size()==beforeAccesses,
            "Native declaration allocation rejection changed the recorder or escaped C.");
        p.Saved=*host;return 1u;
        } catch (const std::exception& exception) {
            async_stop_allocation_probe::Reject=false;
            SetCAbiModuleError(failure,"test.bind_v2_failed",exception.what()); return 0u;
        }
    };
    // Ordinary external Join deliberately does not lend its thread to Tasks.
    // Execute Bind inside a real native parent Task so its nested Join uses the
    // already-supported helping path and inherited execution permit.
    struct Outer { std::shared_ptr<Probe> P; CAbiPersistentCommand* Command; std::shared_ptr<const CommandContextTable> Contexts; std::string Error; };
    auto outer=std::make_shared<Outer>(Outer{p,&command,contexts,{}});
    auto parent=tasks.BeginTaskGroup(TaskGroupRequest(p->Code));Require(parent.IsSuccess(),"Bind parent TaskGroup failed.");
    p->ParentGroup=parent.Value();
    AsyncTaskRequest parentTask;parentTask.Instance=outer;
    parentTask.Invoke=[](void* value,const AsyncTaskContext&) noexcept {
        auto& outer=*static_cast<Outer*>(value);auto& p=outer.P;p->Parent=std::this_thread::get_id();
        try {
            for(unsigned round=0;round<2;++round) {
                auto record=std::make_shared<CommandBindingState>();p->Recorder=record;
                CommandBindContext bind(p->Actual,outer.Contexts,record,Owner(),p->Providers,true);
                outer.Command->BindCurrent(bind);
                Require(bind.Diagnostics().empty(),bind.Diagnostics().empty()?"":"Bind v2 failure: "+std::string(bind.Diagnostics().front().Message()));
                Require(record->Accesses.size()==1&&record->Accesses.front().Command==p->Actual&&record->Accesses.front().Layout.IsValid(),
                    "Controlled declaration did not reach the original recorder.");
                TyeAbiCommandBindEnvironmentV2 output{};output.StructSize=sizeof(output);const auto before=output;TyeAbiModuleError error{};
                Require(!p->Saved.GetEnvironment(p->Saved.Context,&output,&error)&&!std::memcmp(&output,&before,sizeof(output)),
                    "Bind environment survived callback return.");
            }
            return true;
        }catch(const std::exception& error){outer.Error=error.what();return false;}
    };
    Require(tasks.Submit(parent.Value(),std::move(parentTask)).IsSuccess(),"Bind parent Task submit failed.");
    const auto joined=tasks.Join(parent.Value(),1000000000);const auto released=tasks.ReleaseTaskGroup(parent.Value());
    Require(joined&&released&&outer->Error.empty(),"Bind parent Task: "+outer->Error);
    contexts.reset();p->Expected.reset();
    Require(p->Copied && p->Copied->Entries.contains(MakeTypeId("test.bind.v2.ancestor")), "Copied environment lost actual ancestor data ownership.");
    TyeAbiCommandBindEnvironmentV2 after{};after.StructSize=sizeof(after);TyeAbiModuleError error{};
    Require(!p->Saved.GetEnvironment(p->Saved.Context,&after,&error),"Environment ownership granted callable authority.");
    p->Copied.reset();
    std::cout << "Bind v2 environment: calls=" << p->Calls << " actual-context-provider-layout=1 stale-thread-nested-ended=refused parent-restored=1 noalloc-read=1\n";
}

void TestCommandCleanupClosesHostRequests(ExecutionMode mode, bool allocationFailure = false) {
    struct Probe {
        TyeAbiHostExtensionQueryApi Query{};
        TyeAbiAsyncWorkHostApi Work{};
        TyeStructuredTaskHostV2 Tasks{};
        TyeTaskGroup Group{};
        TyeAbiHostExtensionRequest Request{};
        TyeAbiOpaqueHandle Local{};
        unsigned Bodies = 0, Cleanup = 0;
        bool BodyValid = false, QueryRejected = false, CopiedRejected = false, OutputUnchanged = false;
        bool StructuredRejected = false, ReentryRejected = false;
        bool AllocationFailure = false, DenialThrew = false;
        Executor* Host = nullptr;
        ActiveExecutionSet* Execution = nullptr;
    };
    auto probe = std::make_shared<Probe>();
    probe->AllocationFailure = allocationFailure;
    AsyncPlanFixture fixture;
    fixture.Lifetime = probe;
    fixture.Commands.SourceHost = 88401; fixture.Commands.SourceRevision = 1;
    SchedulerCommand command;
    command.Owner = Owner(); command.Instance = probe; command.Affinity = ExecutionAffinity::SchedulerThread;
    command.Invoke = [](void* value, CommandRunContext& context) noexcept {
        auto& p = *static_cast<Probe*>(value); ++p.Bodies;
        p.Query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        p.Request = {};
        p.Request.StructSize = sizeof(p.Request); p.Request.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
        p.Request.MinimumStructSize = sizeof(p.Work); p.Request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
        p.Request.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID; p.Request.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
        TyeAbiModuleError error{};
        TyeAbiAsyncLocalStateRequest bind{}; bind.StructSize = sizeof(bind); bind.Execution = CAbiExecutionIdentity(context);
        bind.StateType = MakeTypeId("test.command.cleanup.window"); bind.InitialValue = 884;
        p.BodyValid = p.Query.QueryExtension(p.Query.Context, &p.Request, &p.Work, sizeof(p.Work), &error) &&
            p.Work.LocalBind(p.Work.Context, &bind, &p.Local, &error);
        auto taskRequest = p.Request;
        taskRequest.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; taskRequest.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
        taskRequest.MinimumVersion = TYE_STRUCTURED_TASK_VERSION; taskRequest.MinimumStructSize = sizeof(p.Tasks);
        TyeTaskGroupRequestV1 group{}; group.StructSize = sizeof(group); group.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        p.BodyValid = p.BodyValid && p.Query.QueryExtension(p.Query.Context, &taskRequest, &p.Tasks, sizeof(p.Tasks), &error) &&
            p.Tasks.Begin(p.Tasks.Header.Context, &group, &p.Group, &error) &&
            p.Tasks.Join(p.Tasks.Header.Context, p.Group, 0, &error);
        abi::ControlAccessHostApi controls{};
        controls.ProviderIdentity = 88401; controls.Context = &p;
        controls.EndExecution = [](void* value, const abi::ExecutionContextIdentity*) noexcept {
            auto& p = *static_cast<Probe*>(value); ++p.Cleanup;
            TyeAbiModuleError error{};
            TyeAbiAsyncWorkHostApi table{}; const auto beforeTable = table;
            TyeAbiAsyncLocalStateView view{}; view.StructSize = sizeof(view); const auto beforeView = view;
            TyeTaskGroupStatusV1 group{}; group.StructSize = sizeof(group); const auto beforeGroup = group;
            async_stop_allocation_probe::Reject = p.AllocationFailure;
            try {
                p.QueryRejected = !p.Query.QueryExtension(p.Query.Context, &p.Request, &table, sizeof(table), &error);
                p.CopiedRejected = !p.Work.LocalQuery(p.Work.Context, p.Local, &view, &error);
                p.StructuredRejected = !p.Tasks.Query(p.Tasks.Header.Context, p.Group, &group, &error);
            } catch (...) { p.DenialThrew = true; }
            async_stop_allocation_probe::Reject = false;
            const auto reentry = p.Host->Execute(*p.Execution, {});
            p.ReentryRejected = reentry.CoreFatal && reentry.Executed == 0 &&
                reentry.StopReason == ExecutionStopReason::CallbackReentryRejected;
            p.OutputUnchanged = !std::memcmp(&table, &beforeTable, sizeof(table)) &&
                !std::memcmp(&view, &beforeView, sizeof(view)) && !std::memcmp(&group, &beforeGroup, sizeof(group));
        };
        if (!p.BodyValid || !detail::CommandRunContextHostAccess::TrackControlHost(context, controls))
            return CommandResult::Fatal("test.cleanup.setup_failed", "Cleanup window positive control failed.");
        return CommandResult::Success();
    };
    fixture.Commands.Nodes.push_back({Node(88401,1), command});
    fixture.Commands.CodeLifetimes.push_back(probe);
    fixture.Publication.Scope = RuntimePlanUnitScopeKind::World;
    fixture.Publication.World = World(); fixture.Publication.AsyncScope = AsyncScopeIdentity::World(World());
    fixture.Publication.ModulePins.push_back({Owner(), ModuleGenerationPolicy::MultiGeneration, false,
        AllAsyncHostFeatures, Grant(AllAsyncHostFeatures, AsyncScopeIdentity::World(World()), Owner(), 4,4,8192)});
    auto unit = BuildAsyncUnit(fixture); Require(unit.IsSuccess(), "Cleanup frame unit failed.");
    auto plan = BuildAsyncPlan(unit.Value()); Require(plan.IsSuccess(), "Cleanup frame plan failed.");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value(), {AmbiguousAccessPolicy::Reject, Executor::TyeExecutionContractVersion, mode});
    Require(partitions && partitions.Value().size() == 1, "Cleanup frame partition failed.");
    Executor executor;
    auto compiled = executor.Compile(partitions.Value().front()); Require(compiled.IsSuccess(), "Cleanup frame compile failed.");
    ActiveExecutionSet execution; execution.PlanGeneration = 7; execution.Mode = mode; execution.Partitions = {compiled.Value()};
    probe->Host = &executor; probe->Execution = &execution;
    Require(executor.PrepareExecutionOrder(execution).IsSuccess(), "Cleanup frame execution preparation failed.");
    for (unsigned epoch = 1; epoch <= 2; ++epoch) {
        const auto report = executor.Execute(execution, {});
        std::cout << "Command cleanup window: mode=" << ExecutionModeName(mode) << " epoch=" << epoch
            << " body=" << probe->Bodies << " cleanup=" << probe->Cleanup << " valid=" << probe->BodyValid
            << " query_rejected=" << probe->QueryRejected << " copied_rejected=" << probe->CopiedRejected
            << " structured_rejected=" << probe->StructuredRejected << " reentry_rejected=" << probe->ReentryRejected
            << " denial_threw=" << probe->DenialThrew
            << " output_unchanged=" << probe->OutputUnchanged << '\n';
        Require(report.Executed == 1 && !report.CoreFatal && probe->BodyValid && probe->Bodies == epoch && probe->Cleanup == epoch,
            "Cleanup frame lost actual callbacks or next legitimate Epoch.");
        Require(probe->QueryRejected && probe->CopiedRejected && probe->StructuredRejected && probe->ReentryRejected && probe->OutputUnchanged && !probe->DenialThrew,
            "An ending Command accepted its saved Host query or copied Work table during EndControls.");
    }
}

void TestResourceAndModuleLoadCallbackWindows() {
    EventLog events; ResourceManager resources(events);
    const auto owner = Owner(882, 1, 1);
    auto host = resources.CreateResourceHostApi(owner);
    Require(host.IsSuccess(), "Resource callback regression Host route.");
    auto pin = std::make_shared<int>(882);
    auto scope = CreateResourceLoadScope(host.Value().Api, owner, {88201, 1, 1}, pin);
    Require(scope.IsSuccess(), "Resource callback regression original load scope.");
    ResourceLoadInvocation invocation{scope.Value().get(), TYE_ABI_HOST_SCOPE_COMMAND_BIND, {}, nullptr,
        host.Value().Api, owner, {88201, 1, 1}, pin};
    invocation.Fallback = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_BIND, nullptr, false);
    const auto request = [](std::uint64_t id, std::uint64_t hash, std::uint32_t scopeKind, std::uint32_t size) {
        TyeAbiHostExtensionRequest r{}; r.StructSize = sizeof(r); r.MinimumVersion = 1;
        r.InterfaceId = id; r.ContractHash = hash; r.Scope = scopeKind; r.MinimumStructSize = size; return r;
    };
    const auto loadRequest = request(TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH,
        TYE_ABI_HOST_SCOPE_COMMAND_BIND, sizeof(TyeAbiResourceLoadHostV1));
    const auto nativeRequest = request(TYE_ABI_RESOURCE_NATIVE_ID, TYE_ABI_RESOURCE_NATIVE_HASH,
        TYE_ABI_HOST_SCOPE_COMMAND_BIND, sizeof(TyeAbiResourceNativeHostV1));
    const auto viewRequest = request(TYE_ABI_RESOURCE_VIEW_ID, TYE_ABI_RESOURCE_VIEW_HASH,
        TYE_ABI_HOST_SCOPE_COMMAND_BIND, sizeof(TyeAbiResourceViewHostV1));
    TyeAbiModuleError error{}; TyeAbiHostExtensionQueryApi old{}; TyeAbiResourceLoadHostV1 oldLoad{};
    TyeAbiOpaqueHandle acquisition{};
    {
        HostCallbackContext<ResourceLoadInvocation> callback(invocation, AllocateHostInvocationIdentity());
        old = MakeResourceLoadExtensionQuery(invocation);
        Require(old.QueryExtension(old.Context, &loadRequest, &oldLoad, sizeof(oldLoad), &error), "Initial Bind Load query.");
        TyeAbiResourceLoadRequestV1 r{}; r.StructSize = sizeof(r); r.StableType = MakeTypeId("test.resource.callback");
        r.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; r.Address = {"callback.asset", 14};
        Require(oldLoad.Declare(oldLoad.Context, &r, &acquisition, &error), "Initial Bind declaration.");
    }
    {
        HostCallbackContext<ResourceLoadInvocation> callback(invocation, AllocateHostInvocationIdentity());
        const auto live = MakeResourceLoadExtensionQuery(invocation);
        TyeAbiResourceLoadHostV1 load{}; TyeAbiResourceNativeHostV1 native{}; TyeAbiResourceViewHostV1 view{};
        Require(live.QueryExtension(live.Context, &loadRequest, &load, sizeof(load), &error) &&
            live.QueryExtension(live.Context, &nativeRequest, &native, sizeof(native), &error) &&
            live.QueryExtension(live.Context, &viewRequest, &view, sizeof(view), &error), "Live Bind resource tables.");
        const auto beforeLoad = load; const auto beforeNative = native; const auto beforeView = view;
        Require(!old.QueryExtension(old.Context, &loadRequest, &load, sizeof(load), &error) &&
            !old.QueryExtension(old.Context, &nativeRequest, &native, sizeof(native), &error) &&
            !old.QueryExtension(old.Context, &viewRequest, &view, sizeof(view), &error) &&
            !std::memcmp(&load, &beforeLoad, sizeof(load)) && !std::memcmp(&native, &beforeNative, sizeof(native)) &&
            !std::memcmp(&view, &beforeView, sizeof(view)), "Old Bind query minted fresh resource tables.");
        Require(!oldLoad.Release(oldLoad.Context, acquisition, &error) && load.Release(load.Context, acquisition, &error),
            "Expired Resource table released the new callback's original acquisition, or fresh cleanup failed.");
        {
            HostCallbackContext<ResourceLoadInvocation> nested(invocation, AllocateHostInvocationIdentity());
            Require(!live.QueryExtension(live.Context, &loadRequest, &load, sizeof(load), &error) &&
                !std::memcmp(&load, &beforeLoad, sizeof(load)), "Nested resource callback revived parent query.");
        }
        Require(live.QueryExtension(live.Context, &loadRequest, &load, sizeof(load), &error), "Resource callback parent was not restored.");
    }
    scope.Value()->Cancel();
    detail::ModuleLoadHostServices services;
    services.Codecs.ModuleId = "test.callback.module";
    services.Codecs.Fallback = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_MODULE_LOAD, nullptr, false);
    services.Protocol = {{sizeof(TyeModuleLoadServicesV1), 1, TYE_MODULE_LOAD_SERVICES_ID, TYE_MODULE_LOAD_SERVICES_HASH,
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, &services}, &services.Host};
    const auto moduleRequest = request(TYE_MODULE_LOAD_SERVICES_ID, TYE_MODULE_LOAD_SERVICES_HASH,
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, sizeof(TyeModuleLoadServicesV1));
    const auto codecRequest = request(TYE_ABI_RESOURCE_CODEC_PROVIDER_ID, TYE_ABI_RESOURCE_CODEC_PROVIDER_HASH,
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, sizeof(TyeAbiResourceCodecProviderHostV1));
    void* oldBootstrap = nullptr; TyeAbiHostExtensionQueryApi oldCodec{};
    {
        const auto identity = AllocateHostInvocationIdentity();
        HostCallbackContext<detail::ModuleLoadHostServices> bootstrap(services, identity);
        HostCallbackContext<ResourceCodecRegistrationInvocation> codec(services.Codecs, identity);
        oldBootstrap = bootstrap.Context(); oldCodec = MakeResourceCodecRegistrationQuery(services.Codecs);
        TyeModuleLoadServicesV1 protocol{}; TyeAbiResourceCodecProviderHostV1 table{};
        Require(detail::ModuleLoadHostServices::QueryProtocol(oldBootstrap, &moduleRequest, &protocol, sizeof(protocol), &error) &&
            oldCodec.QueryExtension(oldCodec.Context, &codecRequest, &table, sizeof(table), &error), "Original ModuleLoad tables.");
    }
    {
        const auto identity = AllocateHostInvocationIdentity();
        HostCallbackContext<detail::ModuleLoadHostServices> bootstrap(services, identity);
        HostCallbackContext<ResourceCodecRegistrationInvocation> codec(services.Codecs, identity);
        const auto live = MakeResourceCodecRegistrationQuery(services.Codecs);
        TyeModuleLoadServicesV1 protocol{}; TyeAbiResourceCodecProviderHostV1 table{};
        Require(detail::ModuleLoadHostServices::QueryProtocol(bootstrap.Context(), &moduleRequest, &protocol, sizeof(protocol), &error) &&
            live.QueryExtension(live.Context, &codecRequest, &table, sizeof(table), &error), "Fresh ModuleLoad tables.");
        const auto beforeProtocol = protocol; const auto beforeTable = table;
        Require(!detail::ModuleLoadHostServices::QueryProtocol(oldBootstrap, &moduleRequest, &protocol, sizeof(protocol), &error) &&
            !oldCodec.QueryExtension(oldCodec.Context, &codecRequest, &table, sizeof(table), &error) &&
            !std::memcmp(&protocol, &beforeProtocol, sizeof(protocol)) && !std::memcmp(&table, &beforeTable, sizeof(table)),
            "Old ModuleLoad/codec query revived with the reused Host service owner.");
        {
            HostCallbackContext<ResourceLoadInvocation> otherType(invocation, AllocateHostInvocationIdentity());
            Require(!detail::ModuleLoadHostServices::QueryProtocol(bootstrap.Context(), &moduleRequest, &protocol, sizeof(protocol), &error) &&
                !live.QueryExtension(live.Context, &codecRequest, &table, sizeof(table), &error) &&
                !std::memcmp(&protocol, &beforeProtocol, sizeof(protocol)) && !std::memcmp(&table, &beforeTable, sizeof(table)),
                "A different callback type inherited the ModuleLoad service/codec query.");
        }
        Require(detail::ModuleLoadHostServices::QueryProtocol(bootstrap.Context(), &moduleRequest, &protocol, sizeof(protocol), &error) &&
            live.QueryExtension(live.Context, &codecRequest, &table, sizeof(table), &error), "ModuleLoad shared callback frame did not restore.");
    }
}

void TestPrivateTaskHelpingCannotUseParentResourceWindow() {
    struct Observation {
        const std::thread::id Parent = std::this_thread::get_id();
        TyeAbiHostExtensionQueryApi Inner{}, Outer{};
        TyeAbiResourceLoadHostV1 Load{};
        TyeAbiResourceNativeHostV1 Native{};
        TyeAbiResourceViewHostV1 View{};
        TyeAbiOpaqueHandle Acquisition{};
        std::atomic<bool> Helped{false}, Private{false}, OwnTask{false}, OwnResourceRejected{false};
        std::atomic<bool> InnerRejected{false}, OuterRejected{false}, FallbackRejected{false};
        std::atomic<bool> LoadRejected{false}, NativeRejected{false}, ViewRejected{false};
        std::atomic<unsigned> Drops{0};
        static TyeAbiHostExtensionRequest Request(std::uint64_t id, std::uint64_t hash,
            std::uint32_t version, std::uint32_t bytes, std::uint32_t scope) {
            TyeAbiHostExtensionRequest r{}; r.StructSize = sizeof(r); r.MinimumVersion = version;
            r.MinimumStructSize = bytes; r.Scope = scope; r.InterfaceId = id; r.ContractHash = hash; return r;
        }
    } seen;
    struct Payload {
        Observation* Seen;
        static void TYE_ABI_CALL Drop(void* value) {
            auto* payload = static_cast<Payload*>(value); ++payload->Seen->Drops; delete payload;
        }
        static std::uint32_t TYE_ABI_CALL Invoke(const TyeTaskInvocationV2* task) {
            auto& s = *static_cast<Payload*>(task->Payload)->Seen;
            if (std::this_thread::get_id() != s.Parent) {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!s.Helped.load() && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                return TYE_TASK_SUCCESS;
            }
            if (s.Helped.exchange(true)) return TYE_TASK_SUCCESS;
            s.Private = !task->Access && AsyncTaskGroupRuntime::HasActiveTaskInvocation();
            TyeAbiModuleError error{};
            auto request = Observation::Request(TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH,
                TYE_STRUCTURED_TASK_VERSION, sizeof(TyeStructuredTaskHostV2), TYE_ABI_HOST_SCOPE_TASK_RUN);
            TyeStructuredTaskHostV2 own{};
            s.OwnTask = task->Extensions.QueryExtension(task->Extensions.Context, &request, &own, sizeof(own), &error) &&
                own.Header.Context == task->Tasks->Header.Context;
            request = Observation::Request(TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH,
                1, sizeof(TyeAbiResourceLoadHostV1), TYE_ABI_HOST_SCOPE_TASK_RUN);
            TyeAbiResourceLoadHostV1 load{}; const auto beforeLoad = load;
            s.OwnResourceRejected = !task->Extensions.QueryExtension(task->Extensions.Context, &request, &load, sizeof(load), &error) &&
                !std::memcmp(&load, &beforeLoad, sizeof(load));
            request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
            s.InnerRejected = !s.Inner.QueryExtension(s.Inner.Context, &request, &load, sizeof(load), &error) &&
                !std::memcmp(&load, &beforeLoad, sizeof(load));
            s.OuterRejected = !s.Outer.QueryExtension(s.Outer.Context, &request, &load, sizeof(load), &error) &&
                !std::memcmp(&load, &beforeLoad, sizeof(load));
            auto fallbackRequest = Observation::Request(TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH,
                TYE_STRUCTURED_TASK_VERSION, sizeof(TyeStructuredTaskHostV2), TYE_ABI_HOST_SCOPE_COMMAND_RUN);
            TyeStructuredTaskHostV2 fallback{}; const auto beforeFallback = fallback;
            s.FallbackRejected = !s.Outer.QueryExtension(s.Outer.Context, &fallbackRequest, &fallback, sizeof(fallback), &error) &&
                !std::memcmp(&fallback, &beforeFallback, sizeof(fallback));
            s.LoadRejected = !s.Load.Release(s.Load.Context, s.Acquisition, &error) &&
                std::string_view(error.Code) == "resource.load_scope_invalid";
            TyeAbiResourceNativeViewV1 native{}; native.StructSize = sizeof(native); const auto beforeNative = native;
            s.NativeRejected = !s.Native.Query(s.Native.Context, {}, &native, &error) &&
                std::string_view(error.Code) == "resource.native_scope_invalid" && !std::memcmp(&native, &beforeNative, sizeof(native));
            TyeAbiResourceViewV1 view{}; view.StructSize = sizeof(view); const auto beforeView = view;
            s.ViewRejected = !s.View.Query(s.View.Context, {}, &view, &error) &&
                std::string_view(error.Code) == "resource.view_scope_invalid" && !std::memcmp(&view, &beforeView, sizeof(view));
            return TYE_TASK_SUCCESS;
        }
    };
    const auto owner = Owner(883, 1, 1); const auto command = Node(88301, 1);
    const auto world = World(883, 1); const auto scopeIdentity = AsyncScopeIdentity::World(world);
    auto code = std::make_shared<int>(883); EventLog events; ResourceManager resources(events);
    auto route = resources.CreateResourceHostApi(owner); Require(route.IsSuccess(), "Helping original Resource route.");
    auto loads = CreateResourceLoadScope(route.Value().Api, owner, command.Origin, code);
    Require(loads.IsSuccess(), "Helping original Command load scope.");
    TyeAbiResourceLoadRequestV1 loadRequest{}; loadRequest.StructSize = sizeof(loadRequest);
    loadRequest.StableType = MakeTypeId("test.async.task.resource.window");
    loadRequest.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; loadRequest.Address = {"window.asset", 12};
    auto acquired = loads.Value()->Declare(loadRequest); Require(acquired.IsSuccess(), "Helping legitimate Resource acquisition.");
    seen.Acquisition = acquired.Value();
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntimeConfig config; config.WorkerConcurrency = 64;
    AsyncTaskGroupRuntime arena(883002, config, admission);
    auto runtime = std::make_shared<AsyncExecutionRuntime>(883001, AsyncRuntimeConfig{}, std::shared_ptr<AsyncProgressSignal>{}, admission);
    auto context = detail::CommandRunContextHostAccess::Create(command.Origin, {},
        {1, 2, command.Origin.Host, command.Origin.Slot, command.Origin.Generation}, {7, 1, owner, world});
    auto grant = Grant(AllAsyncHostFeatures, scopeIdentity, owner);
    grant.MaxAdmittedTasks = grant.MaxExecutingTasks = 64; grant.WorkBudgetBytes = 1 << 20;
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    AsyncCommandInvocationBinding binding; binding.Runtime = runtime; binding.WorkerArena = &arena;
    binding.Node = command; binding.Owner = owner; binding.World = scopeIdentity;
    binding.ExecutionSet = 1; binding.PlanGeneration = 7; binding.Partition = 1; binding.Epoch = 2;
    binding.Grant = grant; binding.GrantedFeatures = AllAsyncHostFeatures; binding.CodeLifetime = code;
    bool parentRestored = false, parentReleased = false;
    {
        detail::AsyncCommandInvocationScope invocation(context, std::move(binding)); invocation.BeginCallback(nullptr);
        {
            seen.Inner = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
            ResourceLoadInvocation load{loads.Value().get(), TYE_ABI_HOST_SCOPE_COMMAND_RUN, seen.Inner, nullptr,
                route.Value().Api, owner, command.Origin, code, context.Execution()};
            HostCallbackContext<ResourceLoadInvocation> window(load, HostCallbackExecutionScope::CurrentIdentity());
            seen.Outer = MakeResourceLoadExtensionQuery(load);
            TyeAbiModuleError error{};
            const auto query = [&](std::uint64_t id, std::uint64_t hash, std::uint32_t version, auto& output) {
                auto request = Observation::Request(id, hash, version, sizeof(output), TYE_ABI_HOST_SCOPE_COMMAND_RUN);
                return seen.Outer.QueryExtension(seen.Outer.Context, &request, &output, sizeof(output), &error) != 0;
            };
            Require(query(TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH, 1, seen.Load) &&
                query(TYE_ABI_RESOURCE_NATIVE_ID, TYE_ABI_RESOURCE_NATIVE_HASH, 1, seen.Native) &&
                query(TYE_ABI_RESOURCE_VIEW_ID, TYE_ABI_RESOURCE_VIEW_HASH, 1, seen.View), "Helping parent Resource tables.");
            TyeStructuredTaskHostV2 tasks{};
            Require(query(TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, TYE_STRUCTURED_TASK_VERSION, tasks),
                "Helping parent structured table.");
            TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
            TyeTaskGroup group{}; Require(tasks.Begin(tasks.Header.Context, &request, &group, &error), "Helping private group admission.");
            std::array<TyeAbiTaskHandle, 64> handles{};
            for (auto& handle : handles) {
                auto payload = std::make_unique<Payload>(Payload{&seen});
                TyeTaskRequestV2 task{}; task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
                task.Payload = {sizeof(TyeTaskPayloadV1), 0, payload.get(), &Payload::Drop, sizeof(Payload)}; task.Invoke = &Payload::Invoke;
                Require(tasks.Submit(tasks.Header.Context, group, &task, &handle, &error), "Helping private Task Submit.");
                payload.release();
            }
            Require(tasks.Join(tasks.Header.Context, group, 0, &error), "Helping parent Join.");
            for (auto handle : handles) {
                TyeTaskReclaimV1 reclaim{}; reclaim.StructSize = sizeof(reclaim);
                Require(tasks.ReclaimPayload(tasks.Header.Context, handle, &reclaim, &error), "Helping original payload reclaim.");
                if (reclaim.Payload.Object) reclaim.Payload.Drop(reclaim.Payload.Object);
            }
            Require(tasks.ReleaseGroup(tasks.Header.Context, group, &error), "Helping original group release.");
            TyeAbiResourceLoadHostV1 restored{}; TyeAbiAsyncWorkHostApi inner{};
            const auto requestInner = Observation::Request(TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID, TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH,
                1, sizeof(inner), TYE_ABI_HOST_SCOPE_COMMAND_RUN);
            parentRestored = query(TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH, 1, restored) &&
                seen.Inner.QueryExtension(seen.Inner.Context, &requestInner, &inner, sizeof(inner), &error);
            parentReleased = restored.Release && restored.Release(restored.Context, seen.Acquisition, &error);
        }
        Require(invocation.Finish().IsSuccess(), "Helping original callback Finish.");
    }
    loads.Value()->Cancel(); loads.Value().reset();
    auto stopped = runtime->PrepareQuiesce(owner, scopeIdentity, AsyncCancelReason::Quiesce);
    Require(stopped && runtime->CommitQuiesce(stopped.Value()), "Helping original async quiesce.");
    static_cast<void>(runtime->PumpRetirement(owner, scopeIdentity));
    Require(arena.BeginQuiesce(owner, scopeIdentity).IsSuccess(), "Helping original task quiesce.");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (arena.HasRetirementBlocker(owner, scopeIdentity) && std::chrono::steady_clock::now() < until) {
        arena.PumpRetirement(); std::this_thread::yield();
    }
    Require(seen.Helped && seen.Private && seen.OwnTask && seen.OwnResourceRejected && seen.InnerRejected &&
        seen.Drops == 64 && !arena.HasRetirementBlocker(owner, scopeIdentity), "Helping positive controls or64 payload physical cleanup failed.");
    Require(seen.OuterRejected && seen.FallbackRejected && seen.LoadRejected && seen.NativeRejected && seen.ViewRejected &&
        parentRestored && parentReleased, "Private Task helping used the parent callback Resource window or lost parent return authority.");
}

void TestCAbiTaskGroupWithoutTrigger(Executor& executor) {
    std::weak_ptr<const void> consumerPin;
    const auto exercise = [&] {
    struct Probe final {
        bool Admitted = false;
        std::string Error;
        std::shared_ptr<service::SharedLibrary> Library;
    };

    auto probe = std::make_shared<Probe>();
    probe->Library = LoadStructuredConsumer();
    consumerPin = probe->Library->CodeLifetime();
    auto lifetime = std::make_shared<int>(101);
    CommandPackage<SchedulerCommand> commands;
    commands.SourceHost = 101;
    commands.SourceRevision = 1;
    SchedulerCommand command;
    command.Name = "Async.TaskGroup.Only";
    command.Owner = Owner();
    command.Instance = probe;
    command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
        auto& probe = *static_cast<Probe*>(storage);
        const auto extensions = MakeCAbiHostExtensionQuery(
            TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        TyeAbiHostExtensionRequest taskRequest{};
        taskRequest.StructSize = sizeof(taskRequest);
        taskRequest.MinimumVersion = TYE_STRUCTURED_TASK_VERSION;
        taskRequest.MinimumStructSize = sizeof(TyeStructuredTaskHostV2);
        taskRequest.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
        taskRequest.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID;
        taskRequest.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
        TyeStructuredTaskHostV2 api{};
        TyeAbiModuleError error{};
        if (extensions.QueryExtension(
                extensions.Context, &taskRequest, &api, sizeof(api),
                &error) == 0 ||
            api.Header.InterfaceId != TYE_STRUCTURED_TASK_INTERFACE_ID) {
            probe.Error = error.Code;
            return CommandResult::Failure(
                Severity::RecoverableError,
                error.Code[0] == '\0' ? "test.task_group_query_rejected"
                                      : error.Code,
                "A declared TaskGroup extension was not granted.");
        }
        const auto originalApi = api;
        const detail::CommandRunHostExtensionDescriptor taskGroupDescriptor{
            TYE_STRUCTURED_TASK_INTERFACE_ID,
            TYE_STRUCTURED_TASK_CONTRACT_HASH,
            TYE_STRUCTURED_TASK_VERSION,
            sizeof(TyeHostTableHeaderV1),
            sizeof(TyeStructuredTaskHostV2),
            &TestExtensionAvailable,
            &WriteTestTaskGroupExtension};
        const detail::CommandRunHostExtensionDescriptor nextDescriptor{
            SimulatedNextExtensionInterfaceId,
            SimulatedNextExtensionContractHash,
            1,
            static_cast<std::uint32_t>(
                offsetof(SimulatedNextExtensionApi, RoundTrip)),
            sizeof(SimulatedNextExtensionApi),
            &TestExtensionAvailable,
            &WriteSimulatedNextExtension};
        const std::array baselineRegistry{taskGroupDescriptor};
        const std::array appendedRegistry{taskGroupDescriptor, nextDescriptor};
        TyeAbiHostExtensionRequest nextRequest{};
        nextRequest.StructSize = sizeof(nextRequest);
        nextRequest.MinimumVersion = 1;
        nextRequest.MinimumStructSize = sizeof(SimulatedNextExtensionApi);
        nextRequest.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
        nextRequest.InterfaceId = SimulatedNextExtensionInterfaceId;
        nextRequest.ContractHash = SimulatedNextExtensionContractHash;
        SimulatedNextExtensionApi nextApi{};
        if (detail::ResolveCommandRunHostExtension(
                baselineRegistry, &nextRequest, &context, &context,
                TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK, &nextApi, sizeof(nextApi))) {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.unregistered_next_extension_accepted",
                "The Host accepted an extension that was not registered.");
        }
        if (!detail::ResolveCommandRunHostExtension(
                appendedRegistry, &nextRequest, &context, &context,
                TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK, &nextApi, sizeof(nextApi)) ||
            nextApi.RoundTrip == nullptr ||
            nextApi.RoundTrip(nextApi.Context, UINT64_C(0x123456789abcdef0)) !=
                UINT64_C(0x123456789abcdef0)) {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.registered_next_extension_rejected",
                "The Host did not expose the independently registered interface.");
        }
        TyeStructuredTaskHostV2 unchangedApi{};
        error = {};
        if (!detail::ResolveCommandRunHostExtension(
                appendedRegistry, &taskRequest, &context, &context,
                TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK, &unchangedApi, sizeof(unchangedApi)) ||
            std::memcmp(&unchangedApi, &originalApi, sizeof(originalApi)) != 0) {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.extension_registry_changed_v1",
                "Registering another interface changed the published v1 table.");
        }
        constexpr auto prefixSize =
            sizeof(TyeHostTableHeaderV1);
        alignas(TyeStructuredTaskHostV2)
            std::array<std::byte, prefixSize + sizeof(std::uint64_t)>
                prefixStorage{};
        std::fill(
            prefixStorage.begin() + prefixSize, prefixStorage.end(),
            std::byte{0xa5});
        auto* prefix = reinterpret_cast<TyeStructuredTaskHostV2*>(
            prefixStorage.data());
        taskRequest.MinimumStructSize = prefixSize;
        if (!detail::ResolveCommandRunHostExtension(
                appendedRegistry, &taskRequest, &context, &context,
                TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK, prefix, prefixSize) ||
            prefix->Header.StructSize != sizeof(TyeStructuredTaskHostV2) ||
            prefix->Header.InterfaceVersion !=
                TYE_STRUCTURED_TASK_VERSION ||
            !std::all_of(
                prefixStorage.begin() + prefixSize, prefixStorage.end(),
                [](std::byte value) { return value == std::byte{0xa5}; })) {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.task_group_prefix_query_failed",
                "The Host extension query did not preserve the caller prefix boundary.");
        }
        auto invalidTaskRequest = taskRequest;
        invalidTaskRequest.MinimumVersion =
            TYE_STRUCTURED_TASK_VERSION + 1;
        TyeAbiModuleError rejectedPrefix{};
        if (extensions.QueryExtension(
                extensions.Context, &invalidTaskRequest, prefix, prefixSize,
                &rejectedPrefix) != 0 ||
            rejectedPrefix.Code[0] == '\0') {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.task_group_prefix_version_accepted",
                "The Host extension query accepted an incompatible version.");
        }
        invalidTaskRequest = taskRequest;
        invalidTaskRequest.ContractHash ^= 1;
        rejectedPrefix = {};
        if (extensions.QueryExtension(
                extensions.Context, &invalidTaskRequest, prefix, prefixSize,
                &rejectedPrefix) != 0 ||
            rejectedPrefix.Code[0] == '\0') {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.task_group_prefix_hash_accepted",
                "The Host extension query accepted an incompatible contract hash.");
        }
        invalidTaskRequest = taskRequest;
        invalidTaskRequest.MinimumStructSize = sizeof(api) + 1;
        rejectedPrefix = {};
        if (extensions.QueryExtension(
                extensions.Context, &invalidTaskRequest, prefix, prefixSize,
                &rejectedPrefix) != 0 ||
            rejectedPrefix.Code[0] == '\0') {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.task_group_prefix_size_accepted",
                "The Host extension query accepted an incompatible prefix size.");
        }
        taskRequest.MinimumStructSize = sizeof(api);
        TyeAbiHostExtensionRequest workRequest{};
        workRequest.StructSize = sizeof(workRequest);
        workRequest.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
        workRequest.MinimumStructSize = sizeof(TyeAbiAsyncWorkHostApi);
        workRequest.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
        workRequest.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
        workRequest.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
        TyeAbiAsyncWorkHostApi workApi{};
        TyeAbiModuleError workError{};
        if (extensions.QueryExtension(
                extensions.Context, &workRequest, &workApi, sizeof(workApi),
                &workError) != 0 ||
            workError.Code[0] == '\0') {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "test.undeclared_work_extension_granted",
                "TaskGroup-only admission exposed an undeclared Work extension.");
        }
        TyeTaskGroupRequestV1 request{};
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        TyeTaskGroup group{};
        if (!api.Begin(api.Header.Context, &request, &group, &error) ||
            !api.Join(api.Header.Context, group, 1'000'000, &error) ||
            !api.ReleaseGroup(api.Header.Context, group, &error) ||
            !ExerciseCurrentStructuredConsumer(context, *probe.Library, error)) {
            probe.Error = error.Code;
            return CommandResult::Failure(Severity::RecoverableError,
                "test.structured_without_trigger", error.Code);
        }
        // The immutable ABI 13 consumer remains a rejection fixture. Its old
        // Task table must not be revived to keep a former positive test green.
        const auto identity = CAbiExecutionIdentity(context);
        TyeAbiAsyncAccessPartition access{};
        access.StructSize = sizeof(access); access.Mode = TYE_ABI_ACCESS_WRITE;
        access.Domain = TaskAccessKey().Domain; access.Provider = TaskAccessKey().Provider;
        access.Object = TaskAccessKey().Object; access.Type = TaskAccessKey().Type; access.End = 1;
        std::array<char, TYE_ABI_MODULE_ERROR_CODE_CAPACITY> frozenError{};
        if (TyeFrozenAbi13AsyncV1Exercise(&extensions, &identity, &access,
                frozenError.data(), frozenError.size()) != 0 ||
            std::string_view(frozenError.data()) != "host.extension_query_rejected") {
            probe.Error = frozenError.data();
            return CommandResult::Failure(Severity::RecoverableError,
                "test.legacy_consumer_admitted", frozenError.data());
        }
        probe.Admitted = true;
        return CommandResult::Success();
    };
    commands.Nodes.push_back(CommandPackageNode<SchedulerCommand>{
        Node(101, 1), std::move(command)});
    commands.Accesses.push_back(CommandAccessBoundary{
        Node(101, 1).Origin,
        TaskAccessKey(),
        CommandAccessMode::Write,
        "task-group-only-parent",
        {{Node(101, 1)}, {Node(101, 1)}},
        1,
        {}});
    commands.CodeLifetimes.push_back(lifetime);
    commands.CodeLifetimes.push_back(probe->Library->CodeLifetime());
    AsyncPlanFixture fixture;
    fixture.Probe = std::make_shared<AsyncPlanProbe>();
    fixture.Lifetime = lifetime;
    fixture.Commands = std::move(commands);
    fixture.Id = {MakeTypeId("test.async.task_group_only"), 1, 1};
    fixture.Publication.ModulePins.push_back(RuntimePlanModulePin{
        Owner(), ModuleGenerationPolicy::MultiGeneration, false,
        TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK,
        Grant(TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK)});
    fixture.Publication.ModulePins.front().Async.MaxExecutingTasks = 1;
    fixture.Publication.ModulePins.front().Async.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(
        Owner(), fixture.Publication.ModulePins.front().Async);
    fixture.Publication.Scope = RuntimePlanUnitScopeKind::World;
    fixture.Publication.World = World();
    fixture.Publication.AsyncScope = AsyncScopeIdentity::World(World());
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "TaskGroup-only plan unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "TaskGroup-only plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "TaskGroup-only plan did not partition");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "TaskGroup-only partition did not compile");
    ActiveExecutionSet executionSet;
    executionSet.PlanGeneration = 7;
    executionSet.Partitions.push_back(compiled.Value());
    const auto report = executor.Execute(executionSet, {});
    Require(report.Executed == 1 && report.Failed == 0 && probe->Admitted,
            "TaskGroup-only C admission failed: " + probe->Error);
    };
    exercise();
    RequireStructuredConsumerPinReleased(consumerPin);
}

thread_local bool FaultTaskGroupMutex = false;
std::atomic<unsigned> TaskGroupMutexCalls{0};
void ObserveTaskGroupMutex(const void*) {
    if (!std::exchange(FaultTaskGroupMutex, false)) return;
    const auto calls = TaskGroupMutexCalls.fetch_add(1, std::memory_order_relaxed) + 1;
    std::fprintf(stderr, "original TaskGroup mutex probe calls=%u\n", calls);
    throw std::system_error(std::make_error_code(std::errc::io_error), "test original TaskGroup mutex failure");
}

void TestCStructuredPrivate(Executor& executor, std::string_view faultRoute = {}) {
    auto opened = service::SharedLibrary::Open(TYE_STRUCTURED_TASK_C_CONSUMER_PATH);
    Require(opened.IsSuccess(), "structured C library did not open");
    auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
    struct Probe {
        std::uint32_t (*Run)(const TyeAbiHostExtensionQueryApi*, TyeAbiModuleError*) = nullptr;
        std::string Error;
        unsigned Calls = 0;
        bool FaultMutex = false;
    };
    auto probe = std::make_shared<Probe>();
    probe->FaultMutex = !faultRoute.empty();
    auto symbol = library->FindSymbol("ExerciseStructuredTask");
    Require(symbol.IsSuccess(), "structured C consumer symbol missing");
    auto pointer = symbol.Value(); std::memcpy(&probe->Run, &pointer, sizeof(pointer));
    const std::vector<std::string> required{"structured-task"};
    auto capability = service::NegotiateAsyncCapability(required, {}, false, 1, 2, 1, 2, 4096, 64);
    Require(capability.IsSuccess() && capability.Value().GrantedFeatures == TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK,
        "private structured feature did not negotiate independently");
    Require(!service::NegotiateAsyncCapability(required, {}, false, 1, 2, 1, 2, 95, 64),
        "required structured minimum budget was not enforced");
    auto fallback = service::NegotiateAsyncCapability({}, required, true, 1, 2, 1, 2, 95, 64);
    Require(fallback && fallback.Value().GrantedFeatures == 0 && fallback.Value().SynchronousFallbackSelected,
        "optional structured minimum exposed a half-chain");
    const std::vector<std::string> old{"task-group"};
    Require(!service::NegotiateAsyncCapability({}, old, true, 1, 2, 1, 2, 4096, 64), "old task name was accepted");
    AsyncPlanFixture fixture;
    fixture.Probe = std::make_shared<AsyncPlanProbe>(); fixture.Lifetime = library;
    fixture.Id = {MakeTypeId("test.structured.private.c"), 1, 1};
    fixture.Commands.SourceHost = 101; fixture.Commands.SourceRevision = 1;
    SchedulerCommand command; command.Name = "Structured.Private.C"; command.Owner = Owner(); command.Instance = probe;
    command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
        auto& p = *static_cast<Probe*>(storage);
        const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        TyeAbiModuleError error{};
        FaultTaskGroupMutex = p.FaultMutex;
        if (!p.Run(&query, &error)) {
            p.Error = error.Code;
            return CommandResult::Failure(Severity::RecoverableError, "test.structured.c_failed", error.Code);
        }
        ++p.Calls; return CommandResult::Success();
    };
    fixture.Commands.Nodes.push_back({Node(101, 1), std::move(command)});
    fixture.Commands.CodeLifetimes.push_back(library->CodeLifetime());
    fixture.Publication.Scope = RuntimePlanUnitScopeKind::World;
    fixture.Publication.World = World(); fixture.Publication.AsyncScope = AsyncScopeIdentity::World(World());
    auto grant = Grant(capability.Value().GrantedFeatures, fixture.Publication.AsyncScope, Owner(), 2, 2, 4096, 64);
    grant.MaxExecutingTasks = 1; grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(Owner(), grant);
    fixture.Publication.ModulePins.push_back({Owner(), ModuleGenerationPolicy::MultiGeneration, false, grant.GrantedFeatures, grant});
    auto unit = BuildAsyncUnit(fixture); Require(unit.IsSuccess(), "private C unit failed");
    auto plan = BuildAsyncPlan(unit.Value()); Require(plan.IsSuccess(), "private C plan failed");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value()); Require(partitions.IsSuccess(), "private C partition failed");
    auto compiled = executor.Compile(partitions.Value().front()); Require(compiled.IsSuccess(), "private C compile failed");
    ActiveExecutionSet execution; execution.PlanGeneration = 7; execution.Partitions.push_back(compiled.Value());
    // The compiled plan/code pins, not the library wrapper used to find the symbol,
    // keep this real DSO's Invoke/Drop code alive across both callbacks.
    fixture.Lifetime.reset(); fixture.Commands.CodeLifetimes.clear(); library.reset();
    for (unsigned epoch = 0; epoch < 2; ++epoch) {
        const auto report = executor.Execute(execution, {});
        if (!faultRoute.empty()) {
            std::cout << "task_group mutex observation calls=" << TaskGroupMutexCalls.load() << " failed=" << report.Failed
                << " code=" << probe->Error << '\n';
            const auto expectedCode = faultRoute == "arena" ? "async.task_bridge_failed" : "async.admission_ledger_allocation_failed";
            Require(TaskGroupMutexCalls == 1 && report.Failed == 1 && probe->Error == expectedCode,
                "TaskGroup facility probe missed the actual C Begin recovery.");
            std::cout << "task_group mutex facility recovered=1 original_calls=" << TaskGroupMutexCalls.load()
                << " code=" << probe->Error << '\n';
            return;
        }
        Require(report.Failed == 0 && report.Executed == 1 && probe->Calls == epoch + 1,
            "private C callback failed: " + probe->Error);
    }
    // The same C DSO must also progress when the real Scheduler runs the root
    // Command on a flow-graph worker. Direct Executor entry is not equivalent.
    EventLog events;
    Scheduler scheduler(executor, events);
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler({&scheduler,
        [](void*) noexcept {}, [](void*) noexcept {}, {}, [](void*) noexcept { return true; }})), "C task Scheduler boundary");
    auto ticket = scheduler.SubmitPlan(plan.Value()); Require(ticket.IsSuccess(), "C task Scheduler submit");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending &&
        std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Ready &&
        scheduler.QueuePublication(ticket.Value()), "C task Scheduler publication");
    auto run = scheduler.Run(2);
    Require(run && !run.Value().CoreFatal && run.Value().Failed == 0 && run.Value().Executed == 2 && probe->Calls == 4,
        "private C Scheduler callback failed: " + probe->Error);
}

void TestCAbiLocalStateRoundTrip(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    fixture.Probe->ExerciseCAbiLocal = true;
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "C ABI LocalState unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "C ABI LocalState plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "C ABI LocalState partition did not build");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "C ABI LocalState partition did not compile");
    ActiveExecutionSet execution;
    execution.PlanGeneration = 7;
    execution.Partitions.push_back(compiled.Value());
    const auto report = executor.Execute(execution, {});
    Require(!report.CoreFatal && report.Executed == 1 &&
                fixture.Probe->CAbiLocalSucceeded,
            "C ABI LocalState non-zero round-trip did not complete");
}

void TestCAbiCallbackClaimCleanup(Executor& executor) {
    auto localFixture = MakeAsyncPlanFixture();
    localFixture.Probe->ExerciseCAbiLocalClaimCleanup = true;
    auto localUnit = BuildAsyncUnit(localFixture);
    Require(localUnit.IsSuccess(), "C ABI LocalState cleanup unit did not build");
    auto localPlan = BuildAsyncPlan(localUnit.Value());
    Require(localPlan.IsSuccess(), "C ABI LocalState cleanup plan did not build");
    auto localPartitions = RuntimePlanPartitioner::Build(*localPlan.Value());
    Require(localPartitions && localPartitions.Value().size() == 1,
            "C ABI LocalState cleanup plan did not partition");
    auto localCompiled = executor.Compile(localPartitions.Value().front());
    Require(localCompiled.IsSuccess(),
            "C ABI LocalState cleanup partition did not compile");
    ActiveExecutionSet localExecution;
    localExecution.PlanGeneration = 7;
    localExecution.Partitions.push_back(localCompiled.Value());
    const auto localFirst = executor.Execute(localExecution, {});
    const auto localSecond = executor.Execute(localExecution, {});
    const auto localClaimRuns =
        localFixture.Probe->CAbiLocalClaimRuns.load(std::memory_order_acquire);
    const auto localCleanupDetail =
        std::string{"Finish did not auto-cancel an unfinished callback LocalState claim: first="} +
        std::to_string(localFirst.Executed) + "/" +
        std::to_string(localFirst.Failed) + "/" +
        std::to_string(localFirst.Waiting) + ", second=" +
        std::to_string(localSecond.Executed) + "/" +
        std::to_string(localSecond.Failed) + "/" +
        std::to_string(localSecond.Waiting) + ", runs=" +
        std::to_string(localClaimRuns) + ", cleaned=" +
        std::to_string(localFixture.Probe->CAbiLocalClaimCleanupSucceeded) +
        (localSecond.Issues.empty()
             ? std::string{}
             : ", issue=" + std::string(localSecond.Issues.front().Result.Code()));
    Require(
        !localFirst.CoreFatal && !localSecond.CoreFatal &&
            localFirst.Executed == 1 && localFirst.Failed == 0 &&
            localSecond.Executed == 1 && localSecond.Failed == 0 &&
            localClaimRuns == 2 &&
            localFixture.Probe->CAbiLocalClaimCleanupSucceeded,
        localCleanupDetail);

    auto triggerFixture = MakeAsyncPlanFixture();
    triggerFixture.Probe->ExerciseCAbiCompletion = true;
    triggerFixture.Probe->ExerciseCAbiTriggerClaimCleanup = true;
    triggerFixture.Commands.Nodes.resize(2);
    triggerFixture.Commands.Placements.resize(2);
    triggerFixture.Publication.AsyncTriggers.front().Targets.resize(1);
    auto triggerUnit = BuildAsyncUnit(triggerFixture);
    Require(triggerUnit.IsSuccess(), "C ABI Trigger cleanup unit did not build");
    auto triggerPlan = BuildAsyncPlan(triggerUnit.Value());
    Require(triggerPlan.IsSuccess(), "C ABI Trigger cleanup plan did not build");
    auto triggerPartitions = RuntimePlanPartitioner::Build(*triggerPlan.Value());
    Require(triggerPartitions && triggerPartitions.Value().size() == 1,
            "C ABI Trigger cleanup plan did not partition");
    auto triggerCompiled = executor.Compile(triggerPartitions.Value().front());
    Require(triggerCompiled.IsSuccess(),
            "C ABI Trigger cleanup partition did not compile");
    ActiveExecutionSet triggerExecution;
    triggerExecution.PlanGeneration = 7;
    triggerExecution.Partitions.push_back(triggerCompiled.Value());
    const auto armed = executor.Execute(triggerExecution, {});
    TyeAbiModuleError completionError{};
    Require(
        armed.Executed == 1 && armed.Waiting == 1 &&
            triggerFixture.Probe->CAbiCompletion.Complete(
                triggerFixture.Probe->CAbiCompletion.Context,
                triggerFixture.Probe->CAbiWork,
                triggerFixture.Probe->CAbiSequence,
                0, 0, nullptr, 0, &completionError) != 0,
        "C ABI Trigger cleanup fixture did not arm and complete");
    const auto triggerFirst = executor.Execute(triggerExecution, {});
    const auto triggerSecond = executor.Execute(triggerExecution, {});
    Require(
        !triggerFirst.CoreFatal && !triggerSecond.CoreFatal &&
            triggerFirst.Executed == 1 && triggerFirst.Failed == 0 &&
            triggerSecond.Executed == 1 && triggerSecond.Failed == 0 &&
            triggerFixture.Probe->CAbiTriggerClaimRuns.load(
                std::memory_order_acquire) == 2 &&
            triggerFixture.Probe->CAbiTriggerClaimCleanupSucceeded,
        "Finish did not auto-abort and re-admit an unfinished Trigger claim");
}

void TestTaskGroupParallelismAndFinish(Executor& executor,
    ExecutionMode mode = ExecutionMode::Parallel,
    void (*prepare)(Executor&, ActiveExecutionSet&) = nullptr) {
    struct Probe : std::enable_shared_from_this<Probe> {
        std::atomic<unsigned> Entered{0}, Completed{0};
        AsyncTaskGroupHandle Group;
        AsyncTaskGroupRuntime* Arena = nullptr;
        bool NextObservedRelease = false;
    };
    auto probe = std::make_shared<Probe>();
    auto fixture = MakeAsyncPlanFixture();
    fixture.Publication.AsyncTriggers.clear();
    fixture.Commands.CheckPoints.clear();
    fixture.Commands.Placements.clear();
    fixture.Commands.Nodes.resize(2);
    fixture.Commands.Edges.push_back({Node(100, 1), Node(100, 2), ExecutionEdgeKind::Ordering});
    fixture.Commands.Nodes[0].Command.Instance = probe;
    fixture.Commands.Nodes[0].Command.Invoke = [](void* data, CommandRunContext& context) noexcept {
        auto& value = *static_cast<Probe*>(data);
        auto group = AsyncCommandContext::BeginTaskGroup(context,
            {{TaskAccessKey(), CommandAccessMode::Write, 0, 100}}, 1);
        if (!group) return CommandResult::Failure(Severity::RecoverableError, group.GetError());
        value.Group = group.Value();
        for (unsigned task = 0; task < 2; ++task) {
            AsyncTaskRequest request;
            request.Instance = value.shared_from_this();
            request.Access = {{TaskAccessKey(), CommandAccessMode::Read, 0, 100}};
            request.Invoke = [](void* storage, const AsyncTaskContext& taskContext) noexcept {
                auto& state = *static_cast<Probe*>(storage);
                state.Entered.fetch_add(1);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (state.Entered.load() != 2) {
                    if (taskContext.IsCancellationRequested() || std::chrono::steady_clock::now() > deadline) return false;
                    std::this_thread::yield();
                }
                state.Completed.fetch_add(1);
                return true;
            };
            auto submitted = AsyncCommandContext::Submit(context, group.Value(), std::move(request));
            if (!submitted) return CommandResult::Failure(Severity::RecoverableError, submitted.GetError());
        }
        auto joined = AsyncCommandContext::Join(context, group.Value(), 3'000'000'000);
        return joined ? CommandResult::Success() :
            CommandResult::Failure(Severity::RecoverableError, joined.GetError());
    };
    fixture.Commands.Nodes[1].Command.Instance = probe;
    fixture.Commands.Nodes[1].Command.Invoke = [](void* data, CommandRunContext&) noexcept {
        auto& value = *static_cast<Probe*>(data);
        // Join alone does not release the record. This observes the previous
        // invocation's Host Finish before the next callback starts.
        value.NextObservedRelease = value.Completed == 2 && !value.Arena->Query(value.Group);
        return CommandResult::Success();
    };
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "strict TaskGroup unit failed");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "strict TaskGroup plan failed");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value(), {.Mode = mode});
    Require(partitions.IsSuccess(), "strict TaskGroup partition failed");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "strict TaskGroup compile failed");
    probe->Arena = compiled.Value()->TaskGroups();
    ActiveExecutionSet execution;
    execution.PlanGeneration = 7;
    execution.Partitions = {compiled.Value()};
    if (prepare != nullptr) prepare(executor, execution);
    auto result = executor.Execute(execution, {});
    Require(!result.CoreFatal && result.Executed == 2 && result.Failed == 0 && probe->NextObservedRelease,
        std::string("strict TaskGroup proof failed: executed=") + std::to_string(result.Executed) +
        " failed=" + std::to_string(result.Failed) + " entered=" + std::to_string(probe->Entered.load()) +
        " completed=" + std::to_string(probe->Completed.load()) + " released=" + std::to_string(probe->NextObservedRelease) +
        (result.Issues.empty() ? "" : " issue=" + std::string(result.Issues.front().Result.Code())));
}

void TestCAbiTaskGroupRoundTrip(Executor& executor, ExecutionMode mode = ExecutionMode::Parallel) {
    std::weak_ptr<const void> consumerPin;
    const auto exercise = [&] {
    auto fixture = MakeAsyncPlanFixture();
    fixture.Probe->ExerciseCAbiTasks = true;
    fixture.Probe->StructuredLibrary = LoadStructuredConsumer();
    consumerPin = fixture.Probe->StructuredLibrary->CodeLifetime();
    fixture.Commands.CodeLifetimes.push_back(fixture.Probe->StructuredLibrary->CodeLifetime());
    auto& taskPin = fixture.Publication.ModulePins.front();
    taskPin.AsyncFeatures = AsyncWorkHostFeatures | TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
    taskPin.Async = Grant(taskPin.AsyncFeatures, fixture.Publication.AsyncScope, taskPin.Owner);
    taskPin.Async.MaxExecutingTasks = 1;
    taskPin.Async.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(taskPin.Owner, taskPin.Async);
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "C ABI TaskGroup unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "C ABI TaskGroup plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value(), {.Mode = mode});
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "C ABI TaskGroup partition did not build");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "C ABI TaskGroup partition did not compile");
    ActiveExecutionSet execution;
    execution.Mode = mode;
    execution.PlanGeneration = 7;
    execution.Partitions.push_back(compiled.Value());
    Require(executor.PrepareExecutionOrder(execution).IsSuccess(), "TaskGroup execution order failed");
    const auto first = executor.Execute(execution, {});
    const auto second = executor.Execute(execution, {});
    const auto failureDetail =
        std::string{"C ABI TaskGroup identity/access/release round-trip did not complete: executed="} +
        std::to_string(first.Executed) + "/" +
        std::to_string(second.Executed) + ", failed=" +
        std::to_string(first.Failed + second.Failed) + ", waiting=" +
        std::to_string(first.Waiting) + "/" +
        std::to_string(second.Waiting) +
        (first.Issues.empty()
             ? std::string{}
             : ", issue=" + std::string(first.Issues.front().Result.Code()) + ": " + std::string(first.Issues.front().Result.Message()));
    Require(!first.CoreFatal && !second.CoreFatal && first.Executed == 1 &&
                first.Waiting == 2 && second.Executed == 2 &&
                second.Waiting == 1 &&
                fixture.Probe->CAbiTasksSucceeded,
            failureDetail);
    };
    exercise();
    RequireStructuredConsumerPinReleased(consumerPin);
}

void TestCAbiCompletionCrossesCallbackAndEpoch(Executor& executor, ExecutionMode mode = ExecutionMode::Parallel) {
    auto fixture = MakeAsyncPlanFixture();
    fixture.Probe->ExerciseCAbiCompletion = true;
    fixture.Probe->ExerciseCAbiViews = true;
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "C ABI completion unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "C ABI completion plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value(), {.Mode = mode});
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "C ABI completion partition did not build");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "C ABI completion partition did not compile");
    ActiveExecutionSet execution;
    execution.Mode = mode;
    execution.PlanGeneration = 7;
    execution.Partitions.push_back(compiled.Value());
    Require(executor.PrepareExecutionOrder(execution).IsSuccess(), "completion execution order failed");
    const auto armed = executor.Execute(execution, {});
    Require(!armed.CoreFatal && armed.Executed == 1 && armed.Waiting == 2 &&
                fixture.Probe->CAbiCompletionArmed,
            "C ABI completion producer did not arm in its callback");

    std::atomic<std::uint32_t> wrongAccepted{0};
    std::atomic<std::uint32_t> completed{0};
    TyeAbiModuleError wrongError{};
    TyeAbiModuleError completionError{};
    const std::array<std::byte, 2> payload{
        std::byte{0x31}, std::byte{0x32}};
    TyeAbiModuleError budgetError{};
    TyeAbiModuleError allocationError{};
    async_command_context_test::FailNextCompletionPayloadCopy();
    Require(fixture.Probe->CAbiCompletion.Complete(
                fixture.Probe->CAbiCompletion.Context,
                fixture.Probe->CAbiWork,
                fixture.Probe->CAbiSequence,
                MakeTypeId("test.async.plan.result"),
                1,
                payload.data(), AsyncHostSingleResultLimitBytes + 1,
                &budgetError) == 0 &&
                std::string{budgetError.Code} ==
                    "async.result_size_limit_exceeded",
            "C ABI payload was copied before Host result-size admission");
    Require(fixture.Probe->CAbiCompletion.Complete(
                fixture.Probe->CAbiCompletion.Context,
                fixture.Probe->CAbiWork,
                fixture.Probe->CAbiSequence,
                MakeTypeId("test.async.plan.result"),
                1,
                payload.data(), payload.size(), &allocationError) == 0 &&
                allocationError.Code[0] != '\0',
            "C ABI payload allocation failure did not Abort its reservation");
    std::thread external([&] {
        wrongAccepted.store(
            fixture.Probe->CAbiCompletion.Complete(
                fixture.Probe->CAbiCompletion.Context,
                fixture.Probe->CAbiWork,
                fixture.Probe->CAbiSequence + 1,
                MakeTypeId("test.async.plan.result"),
                1,
                payload.data(), payload.size(), &wrongError),
            std::memory_order_release);
        completed.store(
            fixture.Probe->CAbiCompletion.Complete(
                fixture.Probe->CAbiCompletion.Context,
                fixture.Probe->CAbiWork,
                fixture.Probe->CAbiSequence,
                MakeTypeId("test.async.plan.result"),
                1,
                payload.data(), payload.size(), &completionError),
            std::memory_order_release);
    });
    external.join();
    Require(wrongAccepted.load(std::memory_order_acquire) == 0 &&
                wrongError.Code[0] != '\0' &&
                completed.load(std::memory_order_acquire) != 0,
            "C ABI external completion did not survive callback scope");
    TyeAbiModuleError duplicateError{};
    Require(fixture.Probe->CAbiCompletion.Complete(
                fixture.Probe->CAbiCompletion.Context,
                fixture.Probe->CAbiWork,
                fixture.Probe->CAbiSequence,
                MakeTypeId("test.async.plan.result"),
                1,
                payload.data(), payload.size(), &duplicateError) == 0 &&
                duplicateError.Code[0] != '\0',
            "C ABI external completion accepted a duplicate signal");

    const auto drained = executor.Execute(execution, {});
    Require(!drained.CoreFatal && drained.Executed == 2 &&
                drained.Waiting == 1 &&
                fixture.Probe->Terminal[0] == AsyncTerminalState::Completed &&
                fixture.Probe->Terminal[1] == AsyncTerminalState::Completed &&
                fixture.Probe->Sequence[0] == fixture.Probe->CAbiSequence &&
                fixture.Probe->Sequence[1] == fixture.Probe->CAbiSequence &&
                fixture.Probe->ResultSizes[0] == payload.size() &&
                fixture.Probe->ResultSizes[1] == payload.size() &&
                fixture.Probe->ResultBytes[0][0] == payload[0] &&
                fixture.Probe->ResultBytes[1][1] == payload[1] &&
                fixture.Probe->CAbiViewsSucceeded[0] &&
                fixture.Probe->CAbiViewsSucceeded[1],
            "C ABI external completion did not drain in the following Epoch");
}

void TestStaticCAbiAsyncEndToEndAndScopeIsolation(Executor& executor) {
    std::weak_ptr<const void> consumerPin;
    const auto exercise = [&] {
    const auto compile = [&](AsyncPlanFixture& fixture) {
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "Static async RuntimePlanUnit did not build");
        auto plan = BuildAsyncPlan(unit.Value());
        Require(plan.IsSuccess(), "Static async RuntimePlan did not build");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
        Require(partitions && partitions.Value().size() == 1,
                "Static async RuntimePlan did not produce one partition");
        auto compiled = executor.Compile(partitions.Value().front());
        Require(compiled.IsSuccess(),
                "Static async partition did not compile");
        return compiled.Value();
    };

    auto localFixture = MakeAsyncPlanFixture();
    ConfigureStaticAsyncFixture(localFixture, 0x53544154494301ull);
    localFixture.Probe->ExerciseCAbiLocal = true;
    ActiveExecutionSet localExecution;
    localExecution.PlanGeneration = 7;
    localExecution.Partitions.push_back(compile(localFixture));
    const auto localReport = executor.Execute(localExecution, {});
    Require(
        !localReport.CoreFatal && localReport.Executed == 1 &&
            localFixture.Probe->CAbiLocalSucceeded &&
            localFixture.Probe->CAbiScopeSucceeded.load(
                std::memory_order_acquire),
        "Static C ABI LocalState or QueryExtension path failed");

    auto taskFixture = MakeAsyncPlanFixture();
    ConfigureStaticAsyncFixture(taskFixture, 0x53544154494302ull);
    taskFixture.Probe->ExerciseCAbiTasks = true;
    taskFixture.Probe->StructuredLibrary = LoadStructuredConsumer();
    consumerPin = taskFixture.Probe->StructuredLibrary->CodeLifetime();
    taskFixture.Commands.CodeLifetimes.push_back(taskFixture.Probe->StructuredLibrary->CodeLifetime());
    auto& taskPin = taskFixture.Publication.ModulePins.front();
    taskPin.AsyncFeatures = AsyncWorkHostFeatures | TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
    taskPin.Async = Grant(taskPin.AsyncFeatures, taskFixture.Publication.AsyncScope, taskPin.Owner);
    taskPin.Async.MaxExecutingTasks = 1;
    taskPin.Async.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(taskPin.Owner, taskPin.Async);
    ActiveExecutionSet taskExecution;
    taskExecution.PlanGeneration = 7;
    taskExecution.Partitions.push_back(compile(taskFixture));
    const auto taskFirst = executor.Execute(taskExecution, {});
    const auto taskSecond = executor.Execute(taskExecution, {});
    Require(
        !taskFirst.CoreFatal && !taskSecond.CoreFatal &&
            taskFirst.Executed == 1 && taskSecond.Executed == 2 &&
            taskFixture.Probe->CAbiTasksSucceeded &&
            taskFixture.Probe->CAbiScopeSucceeded.load(
                std::memory_order_acquire),
        "Static C ABI TaskGroup or QueryExtension path failed");

    auto completionFixture = MakeAsyncPlanFixture();
    ConfigureStaticAsyncFixture(completionFixture, 0x53544154494303ull);
    completionFixture.Probe->ExerciseCAbiCompletion = true;
    completionFixture.Probe->ExerciseCAbiViews = true;
    ActiveExecutionSet completionExecution;
    completionExecution.PlanGeneration = 7;
    completionExecution.Partitions.push_back(compile(completionFixture));
    const auto armed = executor.Execute(completionExecution, {});
    Require(
        !armed.CoreFatal && armed.Executed == 1 && armed.Waiting == 2 &&
            completionFixture.Probe->CAbiCompletionArmed,
        "Static C ABI producer did not arm through QueryExtension");
    const std::array<std::byte, 2> payload{
        std::byte{0x31}, std::byte{0x32}};
    TyeAbiModuleError completionError{};
    Require(
        completionFixture.Probe->CAbiCompletion.Complete(
            completionFixture.Probe->CAbiCompletion.Context,
            completionFixture.Probe->CAbiWork,
            completionFixture.Probe->CAbiSequence,
            MakeTypeId("test.async.plan.result"), 1,
            payload.data(), payload.size(), &completionError) != 0,
        "Static C ABI completion adapter rejected its WorkToken");
    const auto completed = executor.Execute(completionExecution, {});
    Require(
        !completed.CoreFatal && completed.Executed == 2 &&
            completionFixture.Probe->CAbiViewsSucceeded[0] &&
            completionFixture.Probe->CAbiViewsSucceeded[1] &&
            completionFixture.Probe->CAbiScopeSucceeded.load(
                std::memory_order_acquire),
        "Static Work/Trigger/Result chain did not cross an Epoch");

    auto typedEmptyFixture = MakeAsyncPlanFixture();
    ConfigureStaticAsyncFixture(typedEmptyFixture, 0x53544154494304ull);
    typedEmptyFixture.Probe->ExerciseCAbiCompletion = true;
    typedEmptyFixture.Probe->ExerciseCAbiViews = true;
    typedEmptyFixture.Probe->CAbiTypedEmptyResult = true;
    ActiveExecutionSet typedEmptyExecution;
    typedEmptyExecution.PlanGeneration = 7;
    typedEmptyExecution.Partitions.push_back(compile(typedEmptyFixture));
    const auto typedEmptyArmed = executor.Execute(typedEmptyExecution, {});
    Require(
        !typedEmptyArmed.CoreFatal && typedEmptyArmed.Executed == 1 &&
            typedEmptyFixture.Probe->CAbiCompletionArmed,
        "Static C ABI typed-empty producer did not arm");
    TyeAbiModuleError typedEmptyError{};
    Require(
        typedEmptyFixture.Probe->CAbiCompletion.Complete(
            typedEmptyFixture.Probe->CAbiCompletion.Context,
            typedEmptyFixture.Probe->CAbiWork,
            typedEmptyFixture.Probe->CAbiSequence,
            MakeTypeId("test.async.plan.result"), 1,
            nullptr, 0, &typedEmptyError) != 0,
        "Static C ABI completion adapter rejected a typed-empty Result");
    const auto typedEmptyCompleted =
        executor.Execute(typedEmptyExecution, {});
    Require(
        !typedEmptyCompleted.CoreFatal &&
            typedEmptyCompleted.Executed == 2 &&
            typedEmptyFixture.Probe->CAbiViewsSucceeded[0] &&
            typedEmptyFixture.Probe->CAbiViewsSucceeded[1],
        "Static typed-empty Result did not complete its callback-scoped borrows");

    const auto owner = Owner(82, 1, 1);
    const auto staticScope = AsyncScopeIdentity::Static(82, 1);
    const auto worldScope = AsyncScopeIdentity::World(World(82, 1));
    const auto staticGrant = Grant(
        AllAsyncHostFeatures, staticScope, owner, 2, 2, 128, 64);
    const auto worldGrant = Grant(
        AllAsyncHostFeatures, worldScope, owner, 2, 2, 128, 64);
    auto lifetime = std::make_shared<int>(82);
    AsyncExecutionRuntime runtime(82'001);
    const auto beginWork = [&](AsyncScopeIdentity scope,
                               const AsyncRuntimeGrant& grant,
                               std::uint64_t executionSet,
                               std::uint64_t sequence) {
        auto request = WorkRequest(lifetime, owner, World(), sequence, 4);
        request.World = scope;
        request.ExecutionSet = executionSet;
        request.PlanGeneration = 7;
        request.Partition = 1;
        request.ParentCommand = LogicalCommandId{820, 1, 1};
        request.Grant = grant;
        auto work = runtime.BeginWork(std::move(request));
        Require(work && runtime.StartWork(work.Value()),
                "scope-isolation WorkToken did not start");
        return work.Value();
    };
    const auto staticWork = beginWork(staticScope, staticGrant, 1, 1);
    const auto worldWork = beginWork(worldScope, worldGrant, 2, 2);
    auto prepared = runtime.PrepareQuiesce(
        owner, staticScope, AsyncCancelReason::Quiesce);
    Require(prepared && runtime.CommitQuiesce(prepared.Value()),
            "Static runtime quiesce did not commit");
    static_cast<void>(runtime.PumpRetirement(owner, staticScope));
    Require(
        !runtime.QueryWork(staticWork) &&
            runtime.QueryWork(worldWork).IsSuccess() &&
            runtime.QueryWork(worldWork).Value().State ==
                AsyncWorkState::Running &&
            runtime.HasRetirementBlocker(owner, worldScope),
        "Static runtime retirement crossed into World scope");
    Require(runtime.CancelWork(worldWork, AsyncCancelReason::Stop) &&
                runtime.PumpRetirement(owner, worldScope).WorkReaped == 1,
            "World scope cleanup failed after Static retirement");

    auto admission = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntime workers(82'002, {}, admission);
    const auto groupRequest = [&](AsyncScopeIdentity scope,
                                  const AsyncRuntimeGrant& grant,
                                  std::uint64_t executionSet) {
        AsyncTaskGroupRequest request;
        request.Owner = owner;
        request.World = scope;
        request.ParentCommand = LogicalCommandId{820, 2, 1};
        request.ParentAccess.push_back(AsyncAccessPartition{
            TaskAccessKey(), CommandAccessMode::Write, 0, 10});
        request.BudgetBytes = 1;
        request.CodeLifetime = lifetime;
        request.ExecutionSet = executionSet;
        request.PlanGeneration = 7;
        request.Partition = 1;
        request.OriginEpoch = 1;
        request.Grant = grant;
        return request;
    };
    auto staticGroup = workers.BeginTaskGroup(
        groupRequest(staticScope, staticGrant, 3));
    auto worldGroup = workers.BeginTaskGroup(
        groupRequest(worldScope, worldGrant, 4));
    Require(staticGroup && worldGroup,
            "Static and World TaskGroups did not share WorkerArena admission");
    auto workerPrepared = workers.PrepareQuiesce(
        owner, staticScope, AsyncCancelReason::Quiesce);
    Require(workerPrepared && workers.CommitQuiesce(workerPrepared.Value()),
            "Static WorkerArena quiesce did not commit");
    static_cast<void>(workers.PumpRetirement(owner, staticScope));
    Require(
        !workers.Query(staticGroup.Value()) &&
            workers.Query(worldGroup.Value()).IsSuccess() &&
            workers.Query(worldGroup.Value()).Value().State ==
                AsyncTaskGroupState::Open,
        "Static TaskGroup retirement crossed into World scope");
    auto worldPrepared = workers.PrepareQuiesce(
        owner, worldScope, AsyncCancelReason::Stop);
    Require(worldPrepared && workers.CommitQuiesce(worldPrepared.Value()),
            "World WorkerArena cleanup quiesce failed");
    static_cast<void>(workers.PumpRetirement(owner, worldScope));
    Require(admission->Snapshot().empty(),
            "scope-isolation TaskGroups retained grant reservations");
    };
    exercise();
    RequireStructuredConsumerPinReleased(consumerPin);
}

void TestCAbiCompletionFailureAndLateIsolation(Executor& executor) {
    auto failureFixture = MakeAsyncPlanFixture();
    failureFixture.Probe->ExerciseCAbiCompletion = true;
    auto failureUnit = BuildAsyncUnit(failureFixture);
    Require(failureUnit.IsSuccess(), "C ABI failure unit did not build");
    auto failurePlan = BuildAsyncPlan(failureUnit.Value());
    Require(failurePlan.IsSuccess(), "C ABI failure plan did not build");
    auto failurePartitions = RuntimePlanPartitioner::Build(*failurePlan.Value());
    Require(failurePartitions.IsSuccess() &&
                failurePartitions.Value().size() == 1,
            "C ABI failure partition did not build");
    auto failureCompiled = executor.Compile(failurePartitions.Value().front());
    Require(failureCompiled.IsSuccess(),
            "C ABI failure partition did not compile");
    ActiveExecutionSet failureExecution;
    failureExecution.PlanGeneration = 7;
    failureExecution.Partitions.push_back(failureCompiled.Value());
    const auto armedFailure = executor.Execute(failureExecution, {});
    Require(armedFailure.Executed == 1 && armedFailure.Waiting == 2,
            "C ABI failure producer did not arm");
    std::atomic<std::uint32_t> failed{0};
    TyeAbiModuleError failureError{};
    std::thread externalFailure([&] {
        failed.store(
            failureFixture.Probe->CAbiCompletion.Fail(
                failureFixture.Probe->CAbiCompletion.Context,
                failureFixture.Probe->CAbiWork,
                failureFixture.Probe->CAbiSequence,
                &failureError),
            std::memory_order_release);
    });
    externalFailure.join();
    Require(failed.load(std::memory_order_acquire) != 0,
            "C ABI external failure was rejected after callback return");
    const auto failureDrain = executor.Execute(failureExecution, {});
    Require(!failureDrain.CoreFatal &&
                failureFixture.Probe->Runs[1].load(
                    std::memory_order_acquire) == 0 &&
                failureFixture.Probe->Runs[2].load(
                    std::memory_order_acquire) == 1 &&
                failureFixture.Probe->Terminal[1] ==
                    AsyncTerminalState::Failed,
            "C ABI external failure did not honor Trigger failure policy");

    TyeAbiAsyncCompletionAdapter retiredCompletion{};
    TyeAbiOpaqueHandle retiredWork{};
    std::uint64_t retiredSequence = 0;
    {
        auto lateFixture = MakeAsyncPlanFixture();
        lateFixture.Probe->ExerciseCAbiCompletion = true;
        auto lateUnit = BuildAsyncUnit(lateFixture);
        Require(lateUnit.IsSuccess(),
                "C ABI late-completion unit did not build");
        auto latePlan = BuildAsyncPlan(lateUnit.Value());
        Require(latePlan.IsSuccess(),
                "C ABI late-completion plan did not build");
        auto latePartitions = RuntimePlanPartitioner::Build(*latePlan.Value());
        Require(latePartitions.IsSuccess() &&
                    latePartitions.Value().size() == 1,
                "C ABI late-completion partition did not build");
        auto lateCompiled = executor.Compile(latePartitions.Value().front());
        Require(lateCompiled.IsSuccess(),
                "C ABI late-completion partition did not compile");
        ActiveExecutionSet lateExecution;
        lateExecution.PlanGeneration = 7;
        lateExecution.Partitions.push_back(lateCompiled.Value());
        Require(executor.Execute(lateExecution, {}).Executed == 1,
                "C ABI late-completion producer did not arm");
        auto prepared = lateExecution.PrepareAsyncQuiesce(
            Owner(), World(), AsyncCancelReason::WorldDestroy);
        Require(
            prepared.IsSuccess() &&
                lateExecution.CommitAsyncQuiesce(prepared.Value()).IsSuccess(),
            "C ABI completion World quiesce did not commit");
        TyeAbiModuleError lateError{};
        Require(lateFixture.Probe->CAbiCompletion.Complete(
                    lateFixture.Probe->CAbiCompletion.Context,
                    lateFixture.Probe->CAbiWork,
                    lateFixture.Probe->CAbiSequence,
                    0, 0, nullptr, 0, &lateError) == 0 &&
                    lateError.Code[0] != '\0',
                "C ABI completion mutated work after World retirement");
        const auto retirement = lateExecution.PumpAsyncRetirement();
        Require(retirement.RemainingBlockers == 0 &&
                    !lateExecution.HasAsyncRetirementBlocker(),
                "C ABI completion runtime did not finish retirement");
        retiredCompletion = lateFixture.Probe->CAbiCompletion;
        retiredWork = lateFixture.Probe->CAbiWork;
        retiredSequence = lateFixture.Probe->CAbiSequence;
    }

    auto nextFixture = MakeAsyncPlanFixture(8);
    nextFixture.Id = PlanUnitId{MakeTypeId("test.async.plan.unit"), 2, 1};
    nextFixture.Probe->ExerciseCAbiCompletion = true;
    auto nextUnit = BuildAsyncUnit(nextFixture);
    Require(nextUnit.IsSuccess(), "next-generation C ABI unit did not build");
    auto nextPlan = BuildAsyncPlan(nextUnit.Value(), 8);
    Require(nextPlan.IsSuccess(), "next-generation C ABI plan did not build");
    auto nextPartitions = RuntimePlanPartitioner::Build(*nextPlan.Value());
    Require(nextPartitions.IsSuccess() && nextPartitions.Value().size() == 1,
            "next-generation C ABI partition did not build");
    auto nextCompiled = executor.Compile(nextPartitions.Value().front());
    Require(nextCompiled.IsSuccess(),
            "next-generation C ABI partition did not compile");
    ActiveExecutionSet nextExecution;
    nextExecution.PlanGeneration = 8;
    nextExecution.Partitions.push_back(nextCompiled.Value());
    const auto nextArmed = executor.Execute(nextExecution, {});
    Require(nextArmed.Executed == 1 && nextArmed.Waiting == 2 &&
                nextFixture.Probe->CAbiCompletionArmed,
            "old C ABI completion prevented next-generation admission");
    TyeAbiModuleError lateError{};
    Require(retiredCompletion.Fail(
                retiredCompletion.Context,
                retiredWork,
                retiredSequence,
                &lateError) == 0 &&
                lateError.Code[0] != '\0' &&
                nextFixture.Probe->Runs[0].load(
                    std::memory_order_acquire) == 1,
            "retired C ABI completion affected a new plan generation");
    TyeAbiModuleError nextError{};
    Require(nextFixture.Probe->CAbiCompletion.Fail(
                nextFixture.Probe->CAbiCompletion.Context,
                nextFixture.Probe->CAbiWork,
                nextFixture.Probe->CAbiSequence,
                &nextError) != 0,
            "next-generation C ABI completion did not remain independent");
    static_cast<void>(executor.Execute(nextExecution, {}));
}

void TestFailedArmDoesNotConsumeSequenceOrRevision() {
    AsyncRuntimeConfig config;
    config.MaxBudgetBytes = AsyncHostWorkTokenBaseChargeBytes + 1;
    AsyncExecutionRuntime runtime(4'904, config);
    auto lifetime = std::make_shared<int>(50);
    const auto binding = runtime.RegisterTriggerBinding(
        TriggerBinding(lifetime));
    Require(binding.IsSuccess(), "failure-atomic Trigger did not bind");
    const auto before = runtime.Snapshot();

    auto rejectedRequest = ArmRequest();
    rejectedRequest.BudgetBytes = 2;
    const auto rejected = runtime.ArmTrigger(
        binding.Value(), rejectedRequest);
    const auto after = runtime.Snapshot();
    RequireError(rejected, "async.work_budget_exhausted");
    Require(after.Revision == before.Revision && after.Work.empty() &&
                after.Triggers.size() == 1 &&
                after.Triggers.front().State == AsyncTriggerState::Idle &&
                after.Triggers.front().Sequence == 0,
            "failed Trigger Arm changed runtime state");

    auto acceptedRequest = ArmRequest();
    acceptedRequest.BudgetBytes = 1;
    const auto accepted = runtime.ArmTrigger(
        binding.Value(), acceptedRequest);
    Require(accepted.IsSuccess() && accepted.Value().Sequence == 1,
            "failed Trigger Arm consumed the next Sequence");
}

void TestWorkStateAndGeneration() {
    AsyncExecutionRuntime runtime(41);
    auto lifetime = std::make_shared<int>(7);
    std::weak_ptr<int> weakLifetime = lifetime;
    auto begun = runtime.BeginWork(WorkRequest(lifetime));
    Require(begun.IsSuccess(), "work registration failed");
    const auto token = begun.Value();
    lifetime.reset();
    Require(!weakLifetime.expired(), "WorkToken did not pin code lifetime");

    auto registered = runtime.QueryWork(token);
    Require(registered.IsSuccess() &&
                registered.Value().State == AsyncWorkState::Registered,
            "new work was not Registered");
    Require(runtime.StartWork(token).IsSuccess(), "work did not start");

    RequireError(
        runtime.SignalCompletion(token, 2),
        "async.completion_sequence_mismatch");
    Require(runtime.SignalCompletion(token, 1).IsSuccess(),
            "valid completion was not accepted");
    auto completing = runtime.QueryWork(token);
    Require(completing.IsSuccess() &&
                completing.Value().State == AsyncWorkState::Completing,
            "accepted completion did not own the terminal race");
    RequireError(
        runtime.SignalCompletion(token, 1), "async.completion_duplicate");
    RequireError(runtime.CancelWork(token), "async.cancel_settled");

    const auto drained = runtime.DrainCompletions();
    Require(drained.Consumed == 1 && drained.Completed == 1 &&
                drained.Rejected == 0 && drained.MadeProgress,
            "completion drain report was incorrect");
    auto completed = runtime.QueryWork(token);
    Require(completed.IsSuccess() &&
                completed.Value().State == AsyncWorkState::Completed,
            "work did not reach Completed");
    Require(runtime.PumpRetirement(Owner(), World()).WorkReaped == 1,
            "Host pump did not reap terminal work");
    Require(weakLifetime.expired(), "reaped work retained code lifetime");
    RequireError(runtime.QueryWork(token), "async.work_token_stale");

    auto replacementLifetime = std::make_shared<int>(8);
    auto replacement = runtime.BeginWork(WorkRequest(replacementLifetime));
    Require(replacement.IsSuccess(), "replacement work registration failed");
    Require(replacement.Value().Index == token.Index &&
                replacement.Value().Generation != token.Generation,
            "reused WorkToken slot did not advance generation");
    RequireError(runtime.StartWork(token), "async.work_token_stale");
}

void TestRetiredWorkTombstonesAreBounded() {
    AsyncRuntimeConfig config;
    config.MaxWorkTokens = 1;
    config.MaxBudgetBytes = AsyncHostWorkTokenBaseChargeBytes + 1;
    AsyncExecutionRuntime runtime(76, config);
    auto lifetime = std::make_shared<int>(31);
    AsyncWorkToken oldest;
    AsyncWorkToken newest;
    for (std::uint64_t sequence = 1; sequence <= 17; ++sequence) {
        auto work = runtime.BeginWork(
            WorkRequest(lifetime, Owner(), World(), sequence, 1));
        Require(work && runtime.StartWork(work.Value()) &&
                    runtime.CancelWork(work.Value()) &&
                    runtime.PumpRetirement(Owner(), World()).WorkReaped == 1,
                "Host pump did not create a retired WorkToken tombstone");
        if (sequence == 1) oldest = work.Value();
        newest = work.Value();
    }
    RequireError(
        runtime.SignalCompletion(oldest, 1),
        "async.completion_token_stale");
    RequireError(
        runtime.SignalCompletion(newest, 17),
        "async.completion_late");
    Require(runtime.Snapshot().Work.empty() &&
                !runtime.HasRetirementBlocker(Owner(), World()),
            "bounded tombstones retained a complete runtime record");
}

void TestResultBudgetFollowsByteDestruction() {
    struct Observation {
        AsyncAdmissionLedger* Ledger = nullptr;
        AsyncRuntimeGrant Grant;
        bool Seen = false;
        bool Charged = false;
        bool ReplacementRejected = false;
        static void BeforeFree(void* context) noexcept {
            auto& self = *static_cast<Observation*>(context);
            self.Seen = true;
            try {
                const auto usage = self.Ledger->Snapshot();
                self.Charged = usage.size() == 1 &&
                    usage[0].ResultBytes == self.Grant.ResultBudgetBytes;
                auto replacement = self.Ledger->Reserve(Owner(), self.Grant,
                    AsyncAdmissionResource::ResultBytes, self.Grant.ResultBudgetBytes);
                self.ReplacementRejected = !replacement &&
                    replacement.GetError().Code() == "async.admission_result_budget_exhausted";
            } catch (...) {}
        }
    };
    struct Watch {
        Watch(void* bytes, Observation& observation) {
            async_stop_allocation_probe::WatchedDeallocation = bytes;
            async_stop_allocation_probe::BeforeDeallocation = &Observation::BeforeFree;
            async_stop_allocation_probe::BeforeDeallocationContext = &observation;
        }
        ~Watch() {
            async_stop_allocation_probe::WatchedDeallocation = nullptr;
            async_stop_allocation_probe::BeforeDeallocation = nullptr;
            async_stop_allocation_probe::BeforeDeallocationContext = nullptr;
            async_stop_allocation_probe::RejectAfter = -1;
        }
    };
    // Reap, pump, queued quiescence/destruction and failed preparations must
    // all keep the old charge until actual byte deallocation completes.
    for (unsigned path = 0; path < 6; ++path) {
        auto ledger = std::make_shared<AsyncAdmissionLedger>();
        auto grant = Grant(AllAsyncHostFeatures, World(), Owner(), 4, 4, 4096, 1024);
        auto runtime = std::make_unique<AsyncExecutionRuntime>(4500 + path, AsyncRuntimeConfig{}, nullptr, ledger);
        auto request = WorkRequest(std::make_shared<int>(1));
        request.Grant = grant;
        const auto work = runtime->BeginWork(request);
        Require(work && runtime->StartWork(work.Value()), "result lifetime Work fixture failed");
        Observation observation{ledger.get(), grant};
        auto payload = AsyncResultPayload{MakeTypeId("test.result.lifetime"), 1,
            std::vector<std::byte>(1024, std::byte{7})};
        Watch watch(payload.Bytes.data(), observation);
        if (path >= 4) {
            auto reservation = runtime->ReserveCompletion(work.Value(), 1, payload.Type, 1, payload.Bytes.size());
            Require(reservation.IsSuccess(), "result lifetime reservation failed");
            if (path == 4) payload.Version = 2;
            else async_stop_allocation_probe::RejectAfter = 0;
            auto rejected = runtime->CommitCompletion(std::move(reservation).Value(), std::move(payload));
            async_stop_allocation_probe::RejectAfter = -1;
            RequireError(rejected, path == 4 ? "async.completion_reservation_payload_mismatch"
                                            : "async.completion_queue_allocation_failed");
            Require(observation.Seen && observation.Charged && observation.ReplacementRejected,
                    "rejected completion refunded before its transferred bytes were freed");
            Require(runtime->SignalCompletion(work.Value(), 1,
                {MakeTypeId("test.result.lifetime"), 1, std::vector<std::byte>(1024)}).IsSuccess() &&
                runtime->DrainCompletions().Completed == 1 && runtime->ReapWork(work.Value()).IsSuccess(),
                "rejected completion failed to refund capacity or retry");
        } else {
            Require(runtime->SignalCompletion(work.Value(), 1, std::move(payload)).IsSuccess(),
                    "result lifetime completion failed");
            if (path < 2) {
                Require(runtime->DrainCompletions().Completed == 1, "result lifetime drain failed");
                if (path == 0) {
                    const auto result = runtime->QueryWork(work.Value()).Value().Result;
                    auto borrowed = runtime->BorrowResult(result, Owner(), World(), 0, 0);
                    Require(borrowed.IsSuccess(), "result lifetime borrow failed");
                    RequireError(runtime->ReapWork(work.Value()), "async.result_borrow_outstanding");
                    borrowed = Result<AsyncResultBorrow>::Success({});
                    Require(runtime->ReapWork(work.Value()).IsSuccess(), "result lifetime reap failed");
                } else {
                    Require(runtime->PumpRetirement(Owner(), World(), 8, true).WorkReaped == 1,
                            "result lifetime pump failed");
                }
            } else if (path == 2) {
                Require(runtime->BeginQuiesce(Owner(), World()).IsSuccess(), "queued quiesce failed");
            } else runtime.reset();
            Require(observation.Seen && observation.Charged && observation.ReplacementRejected,
                    "result storage returned its charge before actual byte deallocation");
        }
        auto replacement = ledger->Reserve(Owner(), grant, AsyncAdmissionResource::ResultBytes, 1024);
        Require(replacement.IsSuccess(), "result bytes were freed without refunding their charge");
    }
}

void TestResultBorrowDirectTriggerRelease() {
    AsyncRuntimeConfig config;
    config.MaxTriggerBindings = 513;
    AsyncExecutionRuntime runtime(4580, config);
    auto lifetime = std::make_shared<int>(1);
    std::vector<AsyncTriggerBindingHandle> bindings;
    for (std::size_t index = 0; index < config.MaxTriggerBindings; ++index) {
        auto spec = TriggerBinding(lifetime);
        spec.Trigger += index;
        auto registered = runtime.RegisterTriggerBinding(std::move(spec));
        Require(registered.IsSuccess(), "dense trigger registration failed");
        bindings.push_back(registered.Value());
    }
    const auto unrelated = runtime.ArmTrigger(bindings.front(), ArmRequest());
    auto selected = runtime.ArmTrigger(bindings.back(), ArmRequest());
    Require(unrelated && selected, "dense trigger arm failed");
    const auto finish = [&](AsyncTriggerBindingHandle binding, AsyncArmResult armed) {
        Require(runtime.SignalCompletion(armed.Token, armed.Sequence,
            {MakeTypeId("test.direct.borrow"), 1, {std::byte{9}}}).IsSuccess() &&
            runtime.DrainCompletions().Completed == 1, "dense trigger completion failed");
        const auto result = runtime.QueryTrigger(binding).Value().Result;
        auto first = runtime.BorrowResult(result, Owner(), World(), 0, 0);
        auto second = runtime.BorrowResult(result, Owner(), World(), 0, 0);
        Require(first && second && runtime.ConsumeTrigger(binding, Node(100, 2), armed.Sequence) &&
            runtime.ConsumeTrigger(binding, Node(100, 3), armed.Sequence), "dense trigger fan-out failed");
        first = Result<AsyncResultBorrow>::Success({});
        Require(runtime.QueryTrigger(binding).Value().State == AsyncTriggerState::Open,
                "first borrow released a trigger with another live borrower");
        second = Result<AsyncResultBorrow>::Success({});
        Require(runtime.QueryTrigger(binding).Value().State == AsyncTriggerState::Idle &&
            runtime.QueryTrigger(bindings.front()).Value().State == AsyncTriggerState::Armed &&
            runtime.ReapWork(armed.Token).IsSuccess(), "borrow release reset an unrelated occurrence");
        return result;
    };
    const auto previousResult = finish(bindings.back(), selected.Value());
    const auto oldBinding = bindings.back();
    Require(runtime.ReleaseTriggerBinding(oldBinding).IsSuccess(), "dense trigger release failed");
    auto replacement = TriggerBinding(lifetime);
    replacement.Trigger += 1000;
    const auto registered = runtime.RegisterTriggerBinding(std::move(replacement));
    Require(registered && registered.Value().Index == oldBinding.Index && registered.Value() != oldBinding,
            "trigger reuse did not advance its identity");
    selected = runtime.ArmTrigger(registered.Value(), ArmRequest());
    Require(selected.IsSuccess(), "reused trigger arm failed");
    finish(registered.Value(), selected.Value());
    RequireError(runtime.BorrowResult(previousResult, Owner(), World(), 0, 0), "async.result_handle_stale");
    Require(runtime.BeginQuiesce(Owner(), World()).IsSuccess() && runtime.Snapshot().Work.empty() &&
            runtime.Snapshot().Triggers.empty() && runtime.Snapshot().Results.empty(),
            "dense trigger release or generation reuse retained records");
}

void TestResultBorrowAllocationFailures() {
    AsyncExecutionRuntime runtime(4242);
    auto lifetime = std::make_shared<int>(9);
    std::weak_ptr<int> weak = lifetime;
    auto work = runtime.BeginWork(WorkRequest(lifetime));
    lifetime.reset();
    Require(work && runtime.StartWork(work.Value()), "borrow fault Work did not start");
    AsyncResultPayload payload;
    payload.Type = MakeTypeId("test.borrow.fault");
    payload.Version = 1;
    payload.Bytes = {std::byte{9}};
    Require(runtime.SignalCompletion(work.Value(), 1, std::move(payload)).IsSuccess(),
            "borrow fault completion failed");
    Require(runtime.DrainCompletions().Completed == 1, "borrow fault drain failed");
    auto result = runtime.QueryWork(work.Value()).Value().Result;
    for (int allocation : {0, 1}) {
        auto before = runtime.Snapshot();
        async_stop_allocation_probe::RejectAfter = allocation;
        auto rejected = runtime.BorrowResult(result, Owner(), World(), 0, 0);
        async_stop_allocation_probe::RejectAfter = -1;
        RequireError(rejected, "async.result_borrow_allocation_failed");
        auto after = runtime.Snapshot();
        Require(after.Revision == before.Revision && after.Results.front().Borrows == 0,
                "failed borrow changed runtime state");
        auto retry = runtime.BorrowResult(result, Owner(), World(), 0, 0);
        Require(retry && retry.Value().Bytes().front() == std::byte{9},
                "borrow did not recover from failed ownership allocation");
    }
    Require(runtime.Snapshot().Results.front().Borrows == 0,
            "borrow recovery leaked a release duty");
    Require(runtime.BeginQuiesce(Owner(), World()).IsSuccess(),
            "quiesce blocked after failed borrow");
    runtime.DrainCompletions();
    runtime.PumpRetirement(Owner(), World());
    Require(runtime.Snapshot().Work.empty() && runtime.Snapshot().Results.empty() && weak.expired(),
            "borrow failure/recovery retained Work, Result or CodeLifetime");
}

void TestTriggerResultAndCancellation() {
    AsyncExecutionRuntime runtime(42);
    auto lifetime = std::make_shared<int>(9);

    auto invalid = TriggerBinding(lifetime);
    invalid.Targets[0].Target = invalid.Producer;
    RequireError(
        runtime.RegisterTriggerBinding(std::move(invalid)),
        "async.trigger_target_invalid");

    auto registered = runtime.RegisterTriggerBinding(TriggerBinding(lifetime));
    Require(registered.IsSuccess(), "trigger registration failed");
    const auto binding = registered.Value();
    RequireError(
        runtime.ArmTrigger(binding, ArmRequest(Owner(1, 1, 2))),
        "async.trigger_owner_mismatch");
    RequireError(
        runtime.ArmTrigger(binding, ArmRequest(Owner(), World(2, 1))),
        "async.trigger_world_mismatch");
    auto wrongProducer = ArmRequest();
    wrongProducer.Producer = Node(100, 9);
    RequireError(
        runtime.ArmTrigger(binding, wrongProducer),
        "async.trigger_producer_mismatch");

    auto armed = runtime.ArmTrigger(binding, ArmRequest());
    Require(armed.IsSuccess() && armed.Value().Sequence == 1,
            "first trigger arm failed");
    RequireError(
        runtime.ArmTrigger(binding, ArmRequest()),
        "async.trigger_single_flight_busy");

    AsyncResultPayload payload;
    payload.Type = MakeTypeId("test.async.result");
    payload.Version = 3;
    payload.Bytes = {std::byte{0x11}, std::byte{0x22}};
    Require(runtime.SignalCompletion(
                armed.Value().Token, armed.Value().Sequence, std::move(payload))
                .IsSuccess(),
            "trigger completion was not accepted");
    RequireError(
        runtime.SignalCompletion(armed.Value().Token, armed.Value().Sequence),
        "async.completion_duplicate");
    Require(runtime.DrainCompletions().Completed == 1,
            "trigger completion was not drained");
    auto open = runtime.QueryTrigger(binding);
    Require(open.IsSuccess() && open.Value().State == AsyncTriggerState::Open &&
                open.Value().Terminal == AsyncTerminalState::Completed &&
                open.Value().PendingTargets == 2,
            "completed trigger did not open its fixed targets");

    RequireError(
        runtime.ConsumeTrigger(binding, Node(100, 8), 1),
        "async.trigger_target_unbound");
    RequireError(
        runtime.ConsumeTrigger(binding, Node(100, 2), 2),
        "async.trigger_sequence_mismatch");
    auto borrowed = runtime.BorrowResult(
        open.Value().Result,
        Owner(),
        World(),
        MakeTypeId("test.async.result"),
        3);
    Require(borrowed.IsSuccess() && borrowed.Value().Bytes().size() == 2,
            "result borrow failed");
    auto firstTarget = runtime.ConsumeTrigger(binding, Node(100, 2), 1);
    auto observer = runtime.ConsumeTrigger(binding, Node(100, 3), 1);
    Require(firstTarget.IsSuccess() && firstTarget.Value().Activated &&
                observer.IsSuccess() && observer.Value().Activated,
            "completed trigger did not activate fixed fan-out");
    RequireError(
        runtime.ReleaseTriggerBinding(binding),
        "async.trigger_binding_active");
    RequireError(
        runtime.ReapWork(armed.Value().Token),
        "async.work_trigger_not_drained");
    borrowed = Result<AsyncResultBorrow>::Success(AsyncResultBorrow{});
    Require(runtime.QueryTrigger(binding).Value().State ==
                AsyncTriggerState::Idle,
            "released result borrow did not drain trigger");
    const auto oldResult = open.Value().Result;
    Require(runtime.PumpRetirement(
                Owner(), World(), static_cast<std::size_t>(-1), false)
                .WorkReaped == 1,
            "Host pump did not reap drained trigger work");
    RequireError(
        runtime.BorrowResult(
            oldResult,
            Owner(),
            World(),
            MakeTypeId("test.async.result"),
            3),
        "async.result_handle_stale");

    auto failed = runtime.ArmTrigger(binding, ArmRequest(Owner(), World(), 2));
    Require(
        failed.IsSuccess(),
        failed.IsSuccess()
            ? "unreachable"
            : std::string{"second trigger arm failed: "} +
                  std::string(failed.GetError().Code()));
    Require(failed.Value().Sequence == 2,
            "second trigger arm did not advance sequence");
    Require(runtime.SignalFailure(failed.Value().Token, 2).IsSuccess(),
            "failure completion was not accepted");
    Require(runtime.DrainCompletions().Failed == 1,
            "failure completion was not drained");
    auto blocked = runtime.ConsumeTrigger(binding, Node(100, 2), 2);
    auto observed = runtime.ConsumeTrigger(binding, Node(100, 3), 2);
    Require(blocked.IsSuccess() && !blocked.Value().Activated &&
                observed.IsSuccess() && observed.Value().Activated,
            "failure activation policy was not enforced");
    Require(runtime.PumpRetirement(
                Owner(), World(), static_cast<std::size_t>(-1), false)
                .WorkReaped == 1,
            "Host pump did not reap failed trigger work");

    auto cancelled = runtime.ArmTrigger(binding, ArmRequest(Owner(), World(), 3));
    Require(cancelled.IsSuccess(), "third trigger arm failed");
    Require(runtime.CancelWork(
                cancelled.Value().Token, AsyncCancelReason::Quiesce)
                .IsSuccess(),
            "trigger cancellation failed");
    RequireError(
        runtime.CancelWork(cancelled.Value().Token), "async.cancel_duplicate");
    RequireError(
        runtime.SignalCompletion(cancelled.Value().Token, 3),
        "async.completion_late");
    auto cancelledWork = runtime.QueryWork(cancelled.Value().Token);
    Require(cancelledWork.IsSuccess() &&
                cancelledWork.Value().State == AsyncWorkState::Cancelled &&
                cancelledWork.Value().CancelReason == AsyncCancelReason::Quiesce,
            "cancel reason was not retained");
    Require(!runtime.ConsumeTrigger(binding, Node(100, 2), 3).Value().Activated,
            "cancelled trigger activated a success-only target");
    Require(runtime.ConsumeTrigger(binding, Node(100, 3), 3).Value().Activated,
            "cancelled trigger did not activate terminal observer");
    Require(runtime.PumpRetirement(
                Owner(), World(), static_cast<std::size_t>(-1), false)
                .WorkReaped == 1,
            "Host pump did not reap cancelled trigger work");

    const auto snapshot = runtime.Snapshot();
    Require(HasDiagnostic(snapshot, AsyncDiagnosticKind::WrongGeneration),
            "WrongGeneration diagnostic was not retained");
    Require(HasDiagnostic(snapshot, AsyncDiagnosticKind::WrongWorld),
            "WrongWorld diagnostic was not retained");
    Require(HasDiagnostic(snapshot, AsyncDiagnosticKind::WrongSequence),
            "WrongSequence diagnostic was not retained");
    Require(HasDiagnostic(snapshot, AsyncDiagnosticKind::DuplicateCompletion),
            "DuplicateCompletion diagnostic was not retained");
    Require(HasDiagnostic(snapshot, AsyncDiagnosticKind::DuplicateCancel),
            "DuplicateCancel diagnostic was not retained");
    Require(HasDiagnostic(snapshot, AsyncDiagnosticKind::LateCompletion),
            "LateCompletion diagnostic was not retained");
}

void TestLocalStateClaimAndBudget() {
    AsyncRuntimeConfig config;
    config.MaxWorkTokens = 1;
    config.MaxLocalStates = 2;
    config.MaxBudgetBytes = AsyncHostWorkTokenBaseChargeBytes + 16;
    AsyncExecutionRuntime runtime(43, config);
    auto lifetime = std::make_shared<int>(10);
    const LogicalCommandId command{200, 1, 1};
    auto bound = runtime.BindLocalState(AsyncLocalStateBinding{
        Owner(), World(), command, MakeTypeId("test.async.state"), 5, 8,
        lifetime});
    Require(bound.IsSuccess(), "local state binding failed");
    const auto handle = bound.Value();
    auto observed = runtime.ObserveLocalState(handle, Owner(), World(), command);
    Require(observed.IsSuccess() && observed.Value().Value == 5,
            "local state initial value was not retained");
    RequireError(
        runtime.ObserveLocalState(handle, Owner(), World(2, 1), command),
        "async.local_state_identity_mismatch");

    auto claim = runtime.ClaimLocalState(
        handle, Owner(), World(), command, observed.Value().StateRevision);
    Require(claim.IsSuccess(), "local state claim failed");
    RequireError(
        runtime.ClaimLocalState(
            handle, Owner(), World(), command, observed.Value().StateRevision),
        "async.local_state_already_claimed");
    RequireError(
        runtime.ReleaseLocalState(handle), "async.local_state_claim_active");
    Require(runtime.CommitLocalState(claim.Value(), 9).IsSuccess(),
            "local state commit failed");
    RequireError(
        runtime.CommitLocalState(claim.Value(), 10),
        "async.local_state_claim_stale");
    auto updated = runtime.ObserveLocalState(handle, Owner(), World(), command);
    Require(updated.IsSuccess() && updated.Value().Value == 9 &&
                updated.Value().StateRevision != observed.Value().StateRevision,
            "local state revision did not advance");
    RequireError(
        runtime.ClaimLocalState(
            handle, Owner(), World(), command, observed.Value().StateRevision),
        "async.local_state_revision_stale");

    auto cancelledClaim = runtime.ClaimLocalState(
        handle, Owner(), World(), command, updated.Value().StateRevision);
    Require(cancelledClaim.IsSuccess() &&
                runtime.CancelLocalStateClaim(cancelledClaim.Value()).IsSuccess(),
            "local state claim cancellation failed");
    Require(runtime.ReleaseLocalState(handle).IsSuccess(),
            "local state release failed");
    RequireError(
        runtime.ObserveLocalState(handle, Owner(), World(), command),
        "async.local_state_handle_stale");

    auto work = runtime.BeginWork(WorkRequest(lifetime, Owner(), World(), 1, 16));
    Require(work.IsSuccess(), "bounded work registration failed");
    RequireError(
        runtime.BeginWork(WorkRequest(lifetime, Owner(), World(), 2, 1)),
        "async.work_budget_exhausted");
    Require(runtime.HasRetirementBlocker(Owner(), World()),
            "live work did not block generation retirement");
    Require(runtime.CancelWork(work.Value(), AsyncCancelReason::Stop).IsSuccess(),
            "bounded work cancellation failed");
    Require(runtime.PumpRetirement(Owner(), World()).WorkReaped == 1,
            "Host pump did not reap bounded work");
    Require(!runtime.HasRetirementBlocker(Owner(), World()),
            "reaped work still blocked generation retirement");
    Require(HasDiagnostic(runtime.Snapshot(), AsyncDiagnosticKind::Backpressure),
            "budget rejection did not produce backpressure diagnostic");
}

void TestSelectedTriggerOccurrence(Executor& executor) {
    for (bool resultGrant : {false, true}) {
        auto fixture = MakeAsyncPlanFixture();
        auto features = AllAsyncHostFeatures;
        if (!resultGrant) features &= ~TYE_ABI_ASYNC_FEATURE_RESULT_BORROW;
        fixture.Publication.ModulePins.front().AsyncFeatures = features;
        fixture.Publication.ModulePins.front().Async = Grant(features);
        struct TargetProbe { unsigned Runs = 0; bool Defer = false; bool ResultGrant = false; };
        std::array<std::shared_ptr<TargetProbe>, 2> probes;
        for (unsigned i = 0; i < 2; ++i) {
            probes[i] = std::make_shared<TargetProbe>();
            probes[i]->Defer = i == 1; probes[i]->ResultGrant = resultGrant;
            auto& command = fixture.Commands.Nodes[i + 1].Command;
            command.Instance = probes[i];
            command.Invoke = [](void* storage, CommandRunContext& context) noexcept {
                try {
                    auto& p = *static_cast<TargetProbe*>(storage); ++p.Runs;
                    const auto extensions = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
                    TyeAbiHostExtensionRequest request{};
                    request.StructSize = sizeof(request); request.MinimumVersion = TYE_TRIGGER_OCCURRENCE_VERSION;
                    request.MinimumStructSize = sizeof(TyeTriggerOccurrenceHostV1); request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
                    request.InterfaceId = TYE_TRIGGER_OCCURRENCE_INTERFACE_ID; request.ContractHash = TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH;
                    struct TableStorage { TyeTriggerOccurrenceHostV1 Table; std::uint64_t Tail; } table{};
                    table.Tail = 0xa55a;
                    TyeAbiModuleError error{};
                    for (unsigned invalid = 0; invalid < 4; ++invalid) {
                        auto bad = request;
                        if (invalid == 0) bad.MinimumStructSize = sizeof(TyeHostTableHeaderV1);
                        if (invalid == 1) ++bad.MinimumVersion;
                        if (invalid == 2) ++bad.ContractHash;
                        if (invalid == 3) bad.Scope = TYE_ABI_HOST_SCOPE_OBJECT;
                        const auto before = table;
                        Require(!extensions.QueryExtension(extensions.Context, &bad, &table, sizeof(table), &error) &&
                            std::memcmp(&before, &table, sizeof(table)) == 0, "occurrence bad contract changed output");
                    }
                    Require(extensions.QueryExtension(extensions.Context, &request, &table, sizeof(table), &error) &&
                        table.Table.Query && table.Tail == 0xa55a, "occurrence table prefix/tail");
                    const auto& api = table.Table;
                    const auto trigger = MakeTypeId("test.async.plan.trigger");
                    struct ViewStorage { TyeAbiAsyncTriggerView View; std::uint64_t Tail; } view{};
                    view.View.StructSize = sizeof(view.View); view.Tail = 0x5aa5;
                    const auto untouched = view;
                    Require(!api.Query(api.Header.Context, trigger + 1, &view.View, &error) &&
                        std::memcmp(&view, &untouched, sizeof(view)) == 0, "wrong Trigger changed output");
                    view.View.StructSize = sizeof(view);
                    const auto oversized = view;
                    Require(!api.Query(api.Header.Context, trigger, &view.View, &error) &&
                        std::memcmp(&view, &oversized, sizeof(view)) == 0, "occurrence accepted wrong view size");
                    view.View.StructSize = sizeof(view.View);
                    Require(api.Query(api.Header.Context, trigger, &view.View, &error) && view.View.Sequence &&
                        view.Tail == 0x5aa5, "selected occurrence missing or overwrote tail");
                    Require(p.ResultGrant ? view.View.Result.Provider != 0 :
                        (!view.View.Result.Index && !view.View.Result.Generation && !view.View.Result.Provider), "Result identity permission");
                    const auto selected = view;
                    Require(api.Query(api.Header.Context, trigger, &view.View, &error) &&
                        std::memcmp(&view, &selected, sizeof(view)) == 0, "selection was not stable");
                    bool wrongThreadRejected = false;
                    std::thread other([&] {
                        auto output = selected;
                        TyeAbiModuleError threadError{};
                        wrongThreadRejected = !api.Query(api.Header.Context, trigger, &output.View, &threadError) &&
                            std::memcmp(&output, &selected, sizeof(output)) == 0;
                    });
                    other.join(); Require(wrongThreadRejected, "occurrence escaped callback thread");
                    auto work = ResolveCAbiWorkApi(context, true, error);
                    TyeAbiAsyncTriggerClaim claim{};
                    Require(work.TriggerClaim(work.Context, trigger, selected.View.Sequence, &claim, &error) &&
                        work.TriggerAbort(work.Context, claim, &error), "exact occurrence abort");
                    Require(api.Query(api.Header.Context, trigger, &view.View, &error) &&
                        std::memcmp(&view, &selected, sizeof(view)) == 0, "abort changed selected occurrence");
                    if (p.Defer && p.Runs == 1) return CommandResult::Success();
                    Require(work.TriggerClaim(work.Context, trigger, selected.View.Sequence, &claim, &error) &&
                        work.TriggerCommit(work.Context, claim, &error), "exact occurrence commit");
                    Require(!api.Query(api.Header.Context, trigger, &view.View, &error) &&
                        std::memcmp(&view, &selected, sizeof(view)) == 0, "committed selection remained queryable");
                    return CommandResult::Success();
                } catch (const std::exception& error) {
                    return CommandResult::Failure(Severity::RecoverableError, "test.selected_occurrence", error.what());
                }
            };
        }
        auto unit = BuildAsyncUnit(fixture); Require(bool(unit), "occurrence unit");
        auto plan = BuildAsyncPlan(unit.Value()); Require(bool(plan), "occurrence plan");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value()); Require(bool(partitions), "occurrence partitions");
        auto compiled = executor.Compile(partitions.Value().front()); Require(bool(compiled), "occurrence compile");
        ActiveExecutionSet execution; execution.PlanGeneration = 7; execution.Partitions.push_back(compiled.Value());
        Require(bool(executor.PrepareExecutionOrder(execution)), "occurrence order");
        ScopeExecutionSnapshot scopes;
        auto first = executor.Execute(execution, scopes);
        Require(!first.CoreFatal && !first.Failed && fixture.Probe->Completion.has_value(), "occurrence Producer");
        AsyncResultPayload payload; payload.Type = MakeTypeId("test.occurrence.result"); payload.Version = 1;
        payload.Bytes = {std::byte{42}};
        Require(bool(fixture.Probe->Completion->Signal(std::move(payload))), "occurrence completion");
        auto targets = executor.Execute(execution, scopes);
        Require(!targets.CoreFatal && !targets.Failed && targets.Executed == 2 && probes[0]->Runs == 1 && probes[1]->Runs == 1,
            "occurrence target callback contract failed");
        auto deferred = executor.Execute(execution, scopes);
        Require(!deferred.CoreFatal && !deferred.Failed && deferred.Executed == 1 && probes[0]->Runs == 1 && probes[1]->Runs == 2,
            "already committed Target was replayed while another Target remained pending");
    }
}

void TestStaticTriggerCompilationAndEpochGating(Executor& executor, ExecutionMode mode = ExecutionMode::Parallel) {
    auto fixture = MakeAsyncPlanFixture();
    const auto fingerprintWithTrigger = MakePlanUnitFingerprint(
        fixture.Id,
        fixture.Revision,
        fixture.Version,
        fixture.Commands,
        RuntimePlanValidationMode::Inherit,
        fixture.Publication);
    auto withoutTrigger = fixture.Publication;
    withoutTrigger.AsyncTriggers.clear();
    Require(
        fingerprintWithTrigger != MakePlanUnitFingerprint(
                                      fixture.Id,
                                      fixture.Revision,
                                      fixture.Version,
                                      fixture.Commands,
                                      RuntimePlanValidationMode::Inherit,
                                      withoutTrigger),
        "Trigger metadata did not participate in plan fingerprinting");

    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "async RuntimePlanUnit did not compile");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "async RuntimePlanSnapshot did not build");
    auto planned = RuntimePlanPartitioner::Build(*plan.Value(), {.Mode = mode});
    Require(planned.IsSuccess() && planned.Value().size() == 1 &&
                planned.Value()[0].AsyncTriggers.size() == 1,
            "partitioner did not retain the fixed Trigger binding");

    auto compiled = executor.Compile(planned.Value()[0]);
    Require(compiled.IsSuccess(), "Executor did not compile async partition");
    auto partition = compiled.Value();
    Require(partition->NodeCount() == 3 && partition->CheckPointCount() == 1,
            "Trigger compilation created a synthetic graph node");

    ActiveExecutionSet execution;
    execution.Mode = mode;
    execution.PlanGeneration = 7;
    execution.Partitions.push_back(partition);
    Require(executor.PrepareExecutionOrder(execution).IsSuccess(), "Trigger execution order failed");
    ScopeExecutionSnapshot scopes;
    auto idleEpoch = executor.Execute(execution, scopes);
    Require(!idleEpoch.CoreFatal && idleEpoch.Executed == 1 &&
                idleEpoch.Waiting == 2 && idleEpoch.Skipped == 0,
            "Producer did not Arm through its callback-scoped Host binding");
    Require(fixture.Probe->Runs[0].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Runs[1].load(std::memory_order_relaxed) == 0 &&
                fixture.Probe->Runs[2].load(std::memory_order_relaxed) == 0 &&
                fixture.Probe->Completion.has_value() &&
                fixture.Probe->Completion->IsValid(),
            "Producer callback did not retain a live completion adapter");

    for (std::size_t epoch = 0; epoch < 4; ++epoch) {
        const auto armedEpoch = executor.Execute(execution, scopes);
        Require(!armedEpoch.CoreFatal && armedEpoch.Executed == 0 &&
                    armedEpoch.Waiting == 3,
                "Armed Trigger did not produce a bounded Waiting Epoch");
    }
    Require(fixture.Probe->Runs[0].load(std::memory_order_relaxed) == 1,
            "EdgeTriggered Producer ran again while its Trigger was Armed");

    AsyncResultPayload payload;
    payload.Type = MakeTypeId("test.async.plan.result");
    payload.Version = 1;
    payload.Bytes = {std::byte{0x11}, std::byte{0x22}};
    Require(fixture.Probe->Completion->Signal(std::move(payload)).IsSuccess() &&
                !fixture.Probe->Completion->IsValid(),
            "completion adapter did not accept exactly one completion");
    auto completionEpoch = executor.Execute(execution, scopes);
    Require(!completionEpoch.CoreFatal && completionEpoch.Executed == 2 &&
                completionEpoch.Waiting == 1 &&
                completionEpoch.Skipped == 0,
            "completion did not activate fixed target fan-out");
    const auto afterCallbacks = partition->AsyncState()->Snapshot();
    Require(fixture.Probe->Runs[0].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Runs[1].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Runs[2].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Terminal[0] == AsyncTerminalState::Completed &&
                fixture.Probe->Terminal[1] == AsyncTerminalState::Completed &&
                fixture.Probe->Sequence[0] == fixture.Probe->Sequence[1] &&
                fixture.Probe->ResultSizes[0] == 2 &&
                fixture.Probe->ResultSizes[1] == 2 &&
                fixture.Probe->ResultBytes[0][0] == std::byte{0x11} &&
                fixture.Probe->ResultBytes[1][1] == std::byte{0x22},
            "Targets did not consume the matching typed Result in callback scope");
    Require(afterCallbacks.Results.size() == 1 &&
                afterCallbacks.Results.front().Borrows == 0 &&
                afterCallbacks.Results.front().Type ==
                    MakeTypeId("test.async.plan.result") &&
                afterCallbacks.Results.front().Version == 1,
            "callback-scoped Result borrows were not automatically released");

    auto repeatedEpoch = executor.Execute(execution, scopes);
    Require(repeatedEpoch.Executed == 1 && repeatedEpoch.Waiting == 2 &&
                fixture.Probe->Runs[0].load(std::memory_order_relaxed) == 2 &&
                fixture.Probe->Runs[1].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Runs[2].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Completion.has_value() &&
                fixture.Probe->Completion->IsValid(),
            "drained activation did not admit exactly one new Producer run");

    Require(fixture.Probe->Completion->Fail().IsSuccess(),
            "compiled Trigger failure was not accepted");
    auto failureEpoch = executor.Execute(execution, scopes);
    Require(!failureEpoch.CoreFatal && failureEpoch.Executed == 1 &&
                failureEpoch.Skipped == 1 && failureEpoch.Waiting == 1,
            "failure activation policy did not block only success target");
    Require(fixture.Probe->Runs[1].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Runs[2].load(std::memory_order_relaxed) == 2 &&
                fixture.Probe->Terminal[1] == AsyncTerminalState::Failed,
            "terminal observer policy was not enforced by fixed gate");
    const auto retired = execution.PumpAsyncRetirement();
    Require(retired.MadeProgress && retired.TriggersReleased == 1 &&
                !execution.HasAsyncRetirementBlocker(),
            "Host retirement pump did not retire terminal Work and idle Trigger");
}

void TestStrictTriggerObservation(Executor& executor) {
    for (const auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
    for (const bool immediate : {false, true}) {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Probe->CompleteInProducer = immediate;
        auto independentRuns = std::make_shared<std::atomic<unsigned>>(0);
        SchedulerCommand independent;
        independent.Instance = independentRuns;
        independent.Invoke = [](void* data, CommandRunContext&) noexcept {
            static_cast<std::atomic<unsigned>*>(data)->fetch_add(1);
            return CommandResult::Success();
        };
        // No Dependency edge: this node must run after inactive targets too.
        fixture.Commands.Nodes.push_back({Node(100, 4), std::move(independent)});
        fixture.Commands.Placements.push_back({{{Node(100, 4)}, {Node(100, 4)}}, {},
            {ScopedCheckPoint{100, MakeTypeId("test.async.plan.release")}}});
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "strict observation unit failed");
        auto plan = BuildAsyncPlan(unit.Value());
        Require(plan.IsSuccess(), "strict observation plan failed");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value(), {.Mode = mode});
        Require(partitions && partitions.Value().size() == 1, "strict observation partition failed");
        auto compiled = executor.Compile(partitions.Value().front());
        Require(compiled.IsSuccess(), "strict observation compile failed");
        ActiveExecutionSet execution;
        execution.Mode = mode;
        execution.PlanGeneration = 7;
        execution.Partitions = {compiled.Value()};
        Require(executor.PrepareExecutionOrder(execution).IsSuccess(), "strict observation order failed");
        const auto result = executor.Execute(execution, {});
        Require(!result.CoreFatal && result.Failed == 0 && *independentRuns == 1 &&
            result.Executed == 2 && result.Waiting == 2,
            "strict observation immediate=" + std::to_string(immediate) +
            " executed=" + std::to_string(result.Executed) + " waiting=" + std::to_string(result.Waiting) +
            " failed=" + std::to_string(result.Failed) + " independent=" + std::to_string(independentRuns->load()));
        if (!immediate) {
            const auto pending = executor.Execute(execution, {});
            Require(!pending.CoreFatal && pending.Executed == 1 && pending.Waiting == 3 && *independentRuns == 2,
                "cross-Epoch pending blocked independent command");
            Require(fixture.Probe->Completion->Fail().IsSuccess(), "strict pending cleanup failed");
            const auto terminal = executor.Execute(execution, {});
            Require(!terminal.CoreFatal && terminal.Executed == 2 && terminal.Skipped == 1,
                "strict terminal observer did not preserve activation policy");
        } else {
            // Signal queues completion; both modes keep the existing PrepareEpoch
            // observation point instead of pumping between strict callbacks.
            const auto completion = executor.Execute(execution, {});
            Require(!completion.CoreFatal && completion.Executed == 3 && completion.Waiting == 1 &&
                *independentRuns == 2, "queued producer completion was not observed at the next Epoch");
            Require(fixture.Probe->Terminal[0] == AsyncTerminalState::Completed &&
                fixture.Probe->Terminal[1] == AsyncTerminalState::Completed,
                "queued completion not observed by both target callbacks");
        }
        static_cast<void>(execution.PumpAsyncRetirement());
    }
    }
}

std::size_t DeclaredPathQueries = 0, DeclaredPathEdges = 0, DeclaredPathTotal = 0;
void ObserveDeclaredPath(const graph_compile_test::PathQueryObservation& observation) noexcept {
    if (observation.Kind != graph_compile_test::PathQueryKind::Declared) return;
    ++DeclaredPathQueries; DeclaredPathEdges += observation.EnumeratedEdges;
    DeclaredPathTotal = observation.TotalEdges;
}
void TestTriggerPathBaseline(Executor& executor) {
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        for (unsigned shape = 0; shape < 4; ++shape) {
            auto fixture = MakeAsyncPlanFixture();
            if (shape == 3) {
                fixture.Commands.Placements.erase(fixture.Commands.Placements.begin());
                for (std::uint32_t node = 4; node <= 36; ++node) {
                    SchedulerCommand command;
                    command.Instance = std::make_shared<int>(0);
                    command.Invoke = [](void*, CommandRunContext&) noexcept { return CommandResult::Success(); };
                    fixture.Commands.Nodes.push_back({Node(100, node), std::move(command)});
                    if (node > 6) fixture.Commands.Edges.push_back({Node(100, node-1), Node(100, node), ExecutionEdgeKind::Ordering});
                }
                for (auto node : {5u, 4u}) {
                    fixture.Commands.Edges.push_back({Node(100, 1), Node(100, node), ExecutionEdgeKind::Ordering});
                    fixture.Commands.Placements.push_back({{{Node(100, node)}, {Node(100, node)}},
                        {fixture.Publication.AsyncTriggers[0].ReleaseCheckPoint}, {}});
                }
            }
            if (shape == 1) {
                fixture.Commands.Placements.erase(fixture.Commands.Placements.begin());
                SchedulerCommand independent;
                independent.Instance = std::make_shared<int>(0);
                independent.Invoke = [](void*, CommandRunContext&) noexcept { return CommandResult::Success(); };
                fixture.Commands.Nodes.push_back({Node(100, 4), std::move(independent)});
                fixture.Commands.Placements.push_back({{{Node(100, 4)}, {Node(100, 4)}},
                    {fixture.Publication.AsyncTriggers[0].ReleaseCheckPoint}, {}});
                // Later StableSerialize would add producer 1 -> node 4 -> release.
                // It must not rescue a missing static producer path.
                fixture.Commands.Accesses.push_back({Node(100, 4).Origin, TaskAccessKey(), CommandAccessMode::Write,
                    "late-path", {{Node(100, 4)}, {Node(100, 4)}}, 100, {}});
            } else if (shape == 2) fixture.Commands.Placements.erase(fixture.Commands.Placements.begin() + 1);
            auto unit = BuildAsyncUnit(fixture);
            Require(unit.IsSuccess(), "Trigger path unit failed");
            auto plan = BuildAsyncPlan(unit.Value());
            Require(plan.IsSuccess(), "Trigger path plan failed");
            auto partitions = RuntimePlanPartitioner::Build(*plan.Value(), {AmbiguousAccessPolicy::StableSerialize,
                Executor::TyeExecutionContractVersion, mode});
            Require(partitions && partitions.Value().size() == 1, "Trigger path partition failed");
            if (shape == 3) {
                DeclaredPathQueries = DeclaredPathEdges = DeclaredPathTotal = 0;
                graph_compile_test::SetPathQueryObserver(&ObserveDeclaredPath);
            }
            struct Restore { ~Restore() { graph_compile_test::SetPathQueryObserver(nullptr); } } restore;
            auto compiled = executor.Compile(partitions.Value()[0]);
            if (shape == 3) Require(DeclaredPathQueries == 3 && DeclaredPathEdges == 7 && DeclaredPathTotal == 36,
                "Trigger path queries enumerated unrelated graph edges");
            if (shape == 1) RequireError(compiled, "executor.async_trigger_producer_placement_missing");
            else if (shape == 2) RequireError(compiled, "executor.async_trigger_target_placement_missing");
            else {
                Require(compiled && compiled.Value()->Diagnostics().empty(), "legal Trigger paths failed");
                if (mode == ExecutionMode::StrictStable) {
                    if (shape == 0) Require(compiled.Value()->OrderFingerprint() == 12210989304345514714ull,
                        "fixed old Trigger fingerprint changed");
                    else Require(compiled.Value()->OrderFingerprint() == 8121784062988343303ull,
                        "fixed old multipath fingerprint changed");
                }
            }
        }
    }
}

void TestStaticTriggerValidation(Executor& executor) {
    {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Publication.AsyncTriggers[0].Producer = Node(100, 9);
        RequireError(
            BuildAsyncUnit(fixture),
            "scheduler.plan_async_trigger_producer_missing");
    }
    {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Publication.AsyncTriggers[0].Targets[0].Target = Node(100, 9);
        RequireError(
            BuildAsyncUnit(fixture),
            "scheduler.plan_async_trigger_target_invalid");
    }
    {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Publication.AsyncTriggers[0].ReleaseCheckPoint =
            ScopedCheckPoint{100, MakeTypeId("test.async.missing")};
        RequireError(
            BuildAsyncUnit(fixture),
            "scheduler.plan_async_trigger_checkpoint_missing");
    }
    {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Publication.AsyncTriggers[0].Targets[0].Target = Node(100, 1);
        RequireError(
            BuildAsyncUnit(fixture),
            "scheduler.plan_async_trigger_target_invalid");
    }
    {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Commands.Placements.clear();
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "missing-placement unit did not build");
        auto plan = BuildAsyncPlan(unit.Value());
        Require(plan.IsSuccess(), "missing-placement plan did not build");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
        Require(partitions.IsSuccess(), "missing-placement plan did not partition");
        RequireError(
            executor.Compile(partitions.Value()[0]),
            "executor.async_trigger_producer_placement_missing");
    }
    {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Publication.AsyncTriggers.push_back(AsyncTriggerBindingSpec{
            MakeTypeId("test.async.plan.second_trigger"),
            7,
            Owner(),
            World(),
            Node(100, 3),
            ScopedCheckPoint{100, MakeTypeId("test.async.plan.release")},
            {{Node(100, 2), AsyncTargetActivationPolicy::RequireSuccess}},
            1,
            fixture.Lifetime,
        });
        RequireError(
            BuildAsyncUnit(fixture),
            "scheduler.plan_async_composite_trigger_unsupported");
    }
    {
        auto fixture = MakeAsyncPlanFixture(6);
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "stale generation unit should remain immutable");
        auto plan = BuildAsyncPlan(unit.Value(), 7);
        Require(plan.IsSuccess(), "stale generation plan fixture did not build");
        RequireError(
            RuntimePlanPartitioner::Build(*plan.Value()),
            "scheduler.partition_async_trigger_generation_stale");
    }
    {
        auto fixture = MakeAsyncPlanFixture();
        fixture.Commands.Edges.push_back(CommandPackageEdge{
            Node(100, 2), Node(100, 1), ExecutionEdgeKind::Dependency});
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "cycle fixture unit did not build");
        auto plan = BuildAsyncPlan(unit.Value());
        Require(plan.IsSuccess(), "cycle fixture plan did not build");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
        Require(partitions.IsSuccess(), "cycle fixture did not partition");
        RequireError(
            executor.Compile(partitions.Value()[0]),
            "scheduler.command_cycle");
    }
}

void TestQuiesceTransactionParticipantRollback(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "quiesce rollback unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "quiesce rollback plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "quiesce rollback plan did not partition");
    auto first = executor.Compile(partitions.Value()[0]);
    auto second = executor.Compile(partitions.Value()[0]);
    Require(first && second,
            "quiesce rollback partitions did not compile");

    auto duplicate = first.Value()->AsyncState()->PrepareQuiesce(
        Owner(), World());
    Require(duplicate.IsSuccess(),
            "duplicate-Prepare fixture did not prepare");
    RequireError(
        first.Value()->AsyncState()->PrepareQuiesce(Owner(), World()),
        "async.quiesce_transaction_conflict");
    Require(first.Value()->AsyncState()
                ->AbortQuiesce(duplicate.Value())
                .IsSuccess(),
            "duplicate-Prepare fixture did not restore admission");

    std::vector<AsyncQuiesceToken> occupiedExecutionScopes;
    const auto executionCapacity = AsyncRuntimeConfig{}.MaxQuiescedScopes;
    occupiedExecutionScopes.reserve(executionCapacity);
    for (std::size_t index = 0; index < executionCapacity; ++index) {
        auto prepared = second.Value()->AsyncState()->PrepareQuiesce(
            Owner(static_cast<std::uint32_t>(index + 10), 1, index + 10),
            World());
        Require(prepared.IsSuccess(),
                "execution participant capacity fixture did not prepare");
        occupiedExecutionScopes.push_back(prepared.Value());
    }
    ActiveExecutionSet execution{
        7, {first.Value(), second.Value()}};
    RequireError(
        execution.PrepareAsyncQuiesce(Owner(), World()),
        "async.quiesce_scope_capacity_exhausted");
    Require(first.Value()->AsyncState()->Snapshot().QuiescedScopes.empty(),
            "failed execution participant did not roll back prior admission");
    for (const auto token : occupiedExecutionScopes) {
        Require(second.Value()->AsyncState()->AbortQuiesce(token).IsSuccess(),
                "execution participant fixture did not abort");
    }

    std::vector<AsyncQuiesceToken> occupiedWorkerScopes;
    const auto workerCapacity = AsyncTaskGroupRuntimeConfig{}.MaxGroups;
    occupiedWorkerScopes.reserve(workerCapacity);
    for (std::size_t index = 0; index < workerCapacity; ++index) {
        auto prepared = first.Value()->TaskGroups()->PrepareQuiesce(
            Owner(static_cast<std::uint32_t>(index + 100), 1, index + 100),
            World());
        Require(prepared.IsSuccess(),
                "WorkerArena participant capacity fixture did not prepare");
        occupiedWorkerScopes.push_back(prepared.Value());
    }
    ActiveExecutionSet workerExecution{7, {first.Value()}};
    RequireError(
        workerExecution.PrepareAsyncQuiesce(Owner(), World()),
        "async.task_group_quiesce_capacity_exhausted");
    Require(first.Value()->AsyncState()->Snapshot().QuiescedScopes.empty(),
            "failed WorkerArena participant did not roll back execution admission");
    for (const auto token : occupiedWorkerScopes) {
        Require(first.Value()->TaskGroups()->AbortQuiesce(token).IsSuccess(),
                "WorkerArena participant fixture did not abort");
    }

    auto work = first.Value()->AsyncState()->BeginWork(
        WorkRequest(fixture.Lifetime));
    Require(work && first.Value()->AsyncState()->StartWork(work.Value()) &&
                first.Value()->AsyncState()->CancelWork(work.Value()) &&
                first.Value()->AsyncState()
                        ->PumpRetirement(Owner(), World())
                        .WorkReaped == 1,
            "participant rollback did not restore old execution admission");
}

void TestQuiescePreparationDiagnosticAllocationFailure(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "quiesce allocation unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "quiesce allocation plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions && partitions.Value().size() == 1,
            "quiesce allocation plan did not partition");

    // Retain the actual preparation failures. The conflict and its forwarding
    // now use fixed Error storage: after preparation there is no fifth heap
    // request to reject. This replaces the six removed string-copy probes.
    for (const int rejectedAllocation : {0, 1, 2, 3, 4}) {
        auto first = executor.Compile(partitions.Value()[0]);
        auto second = executor.Compile(partitions.Value()[0]);
        Require(first && second, "quiesce allocation partitions did not compile");
        auto occupied = second.Value()->AsyncState()->PrepareQuiesce(Owner(), World());
        Require(occupied.IsSuccess(), "quiesce allocation conflict did not prepare");
        ActiveExecutionSet execution{7, {first.Value(), second.Value()}};
        bool threw = false;
        std::optional<Result<std::shared_ptr<AsyncQuiesceTransaction>>> returned;
        async_stop_allocation_probe::RejectAfter = rejectedAllocation;
        try {
            returned.emplace(execution.PrepareAsyncQuiesce(Owner(), World()));
        } catch (const std::bad_alloc&) {
            threw = true;
        } catch (...) {
            async_stop_allocation_probe::RejectAfter = -1;
            throw;
        }
        const bool rejected = async_stop_allocation_probe::RejectAfter == -1;
        async_stop_allocation_probe::RejectAfter = -1;
        const bool runtimeRestored = first.Value()->AsyncState()->Snapshot().QuiescedScopes.empty();
        const bool claimRestored = execution.CurrentOperation() == ActiveExecutionOperation::Idle;
        auto workerProbe = first.Value()->TaskGroups()->PrepareQuiesce(Owner(), World());
        const bool workerRestored = workerProbe.IsSuccess();
        if (workerProbe) {
            Require(first.Value()->TaskGroups()->AbortQuiesce(workerProbe.Value()).IsSuccess(),
                    "quiesce allocation worker probe did not abort");
        }
        Require(second.Value()->AsyncState()->Snapshot().QuiescedScopes.size() == 1 &&
                    second.Value()->AsyncState()->AbortQuiesce(occupied.Value()).IsSuccess(),
                "quiesce allocation rollback changed the unrelated transaction");
        Require(rejectedAllocation < 4 ? rejected && (threw || (returned && !*returned)) :
                    !rejected && !threw && returned && !*returned &&
                    returned->GetError().Code() == "async.quiesce_transaction_conflict",
                "quiesce preparation or fixed diagnostic contract changed: offset=" +
                    std::to_string(rejectedAllocation) + ", threw=" + std::to_string(threw) +
                    ", rejected=" + std::to_string(rejected) + ", returned=" +
                    (returned ? (*returned ? std::string("success") : std::string(returned->GetError().Code())) : std::string("none")));
        Require(runtimeRestored && workerRestored && claimRestored,
                "Quiesce diagnostic allocation stranded prepared participants or the operation claim: offset=" +
                    std::to_string(rejectedAllocation) + ", runtime=" + std::to_string(runtimeRestored) +
                    ", worker=" + std::to_string(workerRestored) + ", claim=" + std::to_string(claimRestored));
        auto retry = execution.PrepareAsyncQuiesce(Owner(), World());
        Require(retry && execution.AbortAsyncQuiesce(retry.Value()),
                "quiesce diagnostic allocation rollback did not permit an exact retry");
        auto work = first.Value()->AsyncState()->BeginWork(WorkRequest(fixture.Lifetime));
        Require(work && first.Value()->AsyncState()->StartWork(work.Value()) &&
                    first.Value()->AsyncState()->CancelWork(work.Value()) &&
                    first.Value()->AsyncState()->PumpRetirement(Owner(), World()).WorkReaped == 1,
                "quiesce diagnostic allocation rollback did not restore old work admission");
    }
}

void TestAsyncQuiesceCommitRollsForward(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "async Commit roll-forward unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "async Commit roll-forward plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "async Commit roll-forward plan did not partition");
    auto compiled = executor.Compile(partitions.Value()[0]);
    Require(compiled.IsSuccess(),
            "async Commit roll-forward partition did not compile");

    ActiveExecutionSet execution{7, {compiled.Value()}};
    auto prepared = execution.PrepareAsyncQuiesce(Owner(), World());
    Require(prepared.IsSuccess(),
            "async Commit roll-forward transaction did not Prepare");
    async_execution_runtime_test::FailNextQuiesceCommit();
    auto blocked = execution.CommitAsyncQuiesce(prepared.Value());
    auto rejectedWork = compiled.Value()->AsyncState()->BeginWork(
        WorkRequest(fixture.Lifetime));
    const bool blockedCorrectly =
        blocked.IsSuccess() && blocked.Value().BlockerCount == 1 &&
                blocked.Value().DroppedBlockers == 0 &&
                std::string_view(blocked.Value().Blockers[0].Error.Code) ==
                    "async.test_quiesce_commit_blocked" &&
                prepared.Value()->Phase.load(std::memory_order_acquire) ==
                    AsyncQuiesceTransactionPhase::ResidentRetiring &&
                !rejectedWork &&
                rejectedWork.GetError().Code() == "async.work_quiesced";
    Require(
        blockedCorrectly,
        "an async Commit failure rolled back admission or lost blocker evidence: success=" +
            std::to_string(blocked.IsSuccess()) + ", blockers=" +
            std::to_string(blocked.IsSuccess()
                               ? blocked.Value().BlockerCount
                               : 0) +
            ", phase=" +
            std::to_string(static_cast<unsigned>(
                prepared.Value()->Phase.load(std::memory_order_acquire))) +
            ", work=" +
            (rejectedWork.IsSuccess() ? std::string{"accepted"}
                                      : std::string(rejectedWork.GetError().Code())));

    auto retired = execution.CommitAsyncQuiesce(prepared.Value());
    Require(retired.IsSuccess() && retired.Value().BlockerCount == 0 &&
                prepared.Value()->Phase.load(std::memory_order_acquire) !=
                    AsyncQuiesceTransactionPhase::ResidentRetiring,
            "the Host retirement retry did not finish the async Commit transaction");
}

void TestRuntimeStopRetainsAsyncQuiesce(Executor& executor) {
    bool passed = true;
    for (unsigned mode = 0; mode != 3; ++mode) {
        EventLog events;
        ResourceManager resources(events);
        ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events);
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                    scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                    worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
                "Stop retry fixture did not register its original owners");
        Require(runtime.Start(RuntimeAssemblyPlan{}).IsSuccess(),
                "Stop retry fixture did not start");
        int boundary = 0;
        Require(scheduler.SetEpochBoundaryHandler({&boundary,
                    [](void*) noexcept {}, [](void*) noexcept {}, {},
                    [](void*) noexcept { return true; }}).IsSuccess(),
                "Stop retry fixture did not install its publication boundary");
        auto fixture = MakeAsyncPlanFixture();
        fixture.Probe->IdentityOnly = true;
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "Stop retry unit did not build");
        auto plan = BuildAsyncPlan(unit.Value());
        Require(plan.IsSuccess(), "Stop retry plan did not build");
        auto ticket = scheduler.SubmitPlan(plan.Value());
        Require(ticket.IsSuccess(), "Stop retry plan did not submit");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        auto status = scheduler.QueryBuild(ticket.Value());
        while (status.State == ExecutionBuildState::Pending &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            status = scheduler.QueryBuild(ticket.Value());
        }
        Require(status.State == ExecutionBuildState::Ready &&
                    scheduler.QueuePublication(ticket.Value()) && scheduler.Run(1) && scheduler.Run(1),
                "Stop retry plan did not publish and execute");
        auto observed = scheduler.PrepareAsyncQuiesce();
        Require(observed && observed.Value()->ExecutionOwner &&
                    observed.Value()->ExecutionOwner->Partitions.size() == 1,
                "Stop retry fixture did not observe the active execution");
        auto execution = observed.Value()->ExecutionOwner;
        Require(scheduler.AbortAsyncQuiesce(observed.Value()).IsSuccess(),
                "Stop retry fixture did not return its observation claim");
        observed.Value().reset();
        auto* async = execution->Partitions.front()->AsyncState();
        const auto publication = scheduler.PublicationRevision();
        scheduler.PumpAsyncRetirements();
        Require(async->Snapshot().Triggers.size() == 1 &&
                    execution->CurrentOperation() == ActiveExecutionOperation::Idle,
                "retirement pump changed an ordinary active execution");

        AsyncResultBorrow borrow;
        std::weak_ptr<const void> workPin;
        AsyncWorkToken work;
        if (mode == 0) {
            auto lifetime = std::make_shared<int>(77);
            workPin = lifetime;
            auto request = WorkRequest(lifetime);
            request.ExecutionSet = execution->ExecutionIdentity;
            request.PlanGeneration = execution->PlanGeneration;
            request.Partition = execution->Partitions.front()->Id().Value;
            auto started = async->BeginWork(std::move(request));
            Require(started && async->StartWork(started.Value()),
                    "Stop retry borrow Work did not start");
            work = started.Value();
            const AsyncResultPayload payload{MakeTypeId("test.stop.retry.result"), 1,
                {std::byte{7}}};
            Require(async->SignalCompletion(work, 1, payload) &&
                        async->DrainCompletions().Completed == 1,
                    "Stop retry borrow result did not complete");
            auto result = async->QueryWork(work);
            Require(result.IsSuccess(), "Stop retry Work result did not query");
            auto borrowed = async->BorrowResult(result.Value().Result, Owner(), World(), payload.Type, 1);
            Require(borrowed.IsSuccess(), "Stop retry result did not borrow");
            borrow = std::move(borrowed).Value();
        } else if (mode == 1) {
            async_execution_runtime_test::FailNextQuiesceCommit();
        } else {
            async_task_group_runtime_test::FailNextQuiesceCommit();
        }
        const auto first = runtime.Stop();
        const bool retained = !first &&
            first.GetError().Code() == "runtime.stop_async_retirement_blocked" &&
            runtime.Snapshot().State == RuntimeControlState::StoppingBlocked &&
            scheduler.PublicationRevision() == publication &&
            execution->CurrentOperation() == ActiveExecutionOperation::CommittedRetiring &&
            (mode != 0 || (!workPin.expired() && async->QueryWork(work)));
        borrow = {};
        const auto retried = runtime.Stop();
        auto* arena = execution->Partitions.front()->TaskGroups();
        auto arenaRetry = arena->PrepareQuiesce(Owner(), World());
        const bool arenaRestored = arenaRetry && arena->AbortQuiesce(arenaRetry.Value());
        const bool completed = retried && runtime.Stop() &&
            runtime.Snapshot().State == RuntimeControlState::Stopped &&
            !scheduler.HasAsyncRetirementBlocker() &&
            async->Snapshot().QuiescedScopes.empty() &&
            arenaRestored &&
            (mode != 0 || workPin.expired());
        std::cerr << "Stop retry mode=" << mode << " retained=" << retained
                  << " completed=" << completed << " first="
                  << (first ? "success" : first.GetError().Code()) << " retry="
                  << (retried ? "success" : retried.GetError().Code()) << '\n';
        // Release valid fixture storage before reporting an original-implementation
        // failure. The observed Stop result above remains the regression evidence.
        if (!retried) {
            static_cast<void>(execution->PumpAsyncRetirement());
            worlds.UnbindSchedulerTopology(&scheduler);
            Require(scheduler.UnregisterRootSystemHost(worlds.GetStaticSystemHost()).IsSuccess(),
                    "Stop retry fixture root cleanup failed");
            Require(runtime.Stop().IsSuccess(), "Stop retry fixture cleanup failed");
        }
        Require(scheduler.ClearEpochBoundaryHandler(&boundary).IsSuccess(),
                "Stop retry fixture did not clear its boundary");
        worlds.UnbindSchedulerTopology(&scheduler);
        passed = retained && completed && passed;
    }
    Require(passed, "Stop lost the original async Commit/retirement retry");
}

struct alignas(std::max_align_t) StopHandoffControl final {
    explicit StopHandoffControl(const abi::ObjectHostContext&) noexcept {}
    ~StopHandoffControl() { ++Destroys; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError* error) noexcept {
        ++Commits;
        if (!RejectCommit) return 1;
        abi::SetModuleError(error, "test.stop_handoff_commit_pending",
                           "The original World participant has not retired.");
        return 0;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                              abi::ModuleError*) noexcept { return 1; }
    static inline bool RejectCommit = false;
    static inline unsigned Commits = 0, Destroys = 0;
};

// Synchronous objects own no background work. A rejected old implementation
// can therefore return all ordinary fixture storage before reporting failure.
struct alignas(std::max_align_t) StopAbortControl final {
    explicit StopAbortControl(const abi::ObjectHostContext&) noexcept : Id(Instances++) {}
    ~StopAbortControl() { ++Destroys; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context,
                                abi::ModuleError* error) noexcept {
        ++Prepares;
        if (!FailSecondPrepare || Prepares != 2) { Tokens[Id] = context.Transaction; return 1; }
        abi::SetModuleError(error, "test.stop_abort_prepare", "Finite Prepare veto.");
        return 0;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle token,
                               abi::ModuleError* error) noexcept {
        TokenMismatch |= !Tokens[Id].IsValid() || token != Tokens[Id];
        ++Commits[Id];
        if (Id != 0 || !BlockCommit) { Tokens[Id] = {}; return 1; }
        abi::SetModuleError(error, "test.stop_abort_commit", "Finite Commit blocker.");
        return 0;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle token,
                              abi::ModuleError* error) noexcept {
        TokenMismatch |= !Tokens[Id].IsValid() || token != Tokens[Id];
        ++Aborts;
        if (Id == 1 && AcceptSecondAbort) { Tokens[Id] = {}; return 1; }
        abi::SetModuleError(error, "test.stop_abort_rejected", "Cannot restore production.");
        return 0;
    }
    static void Reset(bool failPrepare = false) {
        Instances = Prepares = Aborts = Destroys = 0;
        Commits = {}; Tokens = {};
        FailSecondPrepare = failPrepare; BlockCommit = true; TokenMismatch = false; AcceptSecondAbort = false;
    }
    unsigned Id;
    static inline unsigned Instances = 0, Prepares = 0, Aborts = 0, Destroys = 0;
    static inline std::array<unsigned, 4> Commits{};
    static inline std::array<abi::QuiesceTransactionHandle, 4> Tokens{};
    static inline bool FailSecondPrepare = false, BlockCommit = true, TokenMismatch = false, AcceptSecondAbort = false;
};

ControlDescriptorSnapshot StopAbortDescriptor(TypeId type) {
    const auto raw = abi::MakeHostInjectedControlDescriptor<StopAbortControl>(
        type, {"StopAbort", 9}, 0x7715u);
    ControlDescriptorSnapshot descriptor{
        .Type = raw.Type, .Name = "StopAbort", .Construction = raw.Construction,
        .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
        .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost,
        .Destroy = raw.Destroy, .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
    descriptor.PrepareQuiesce = raw.PrepareQuiesce;
    descriptor.CommitQuiesce = raw.CommitQuiesce;
    descriptor.AbortQuiesce = raw.AbortQuiesce;
    descriptor.Scope = abi::ObjectScope::World;
    return descriptor;
}

void TestWorldShutdownAfterFailedAbort() {
    bool passed = true;
    for (unsigned scenario = 0; scenario != 5; ++scenario) {
        const bool failPrepare = scenario == 1;
        StopAbortControl::Reset(failPrepare);
        StopAbortControl::AcceptSecondAbort = scenario == 4;
        EventLog events;
        ResourceManager resources(events);
        ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        WorldManager worlds(events);
        RuntimeStartupComposer composer(modules, worlds, events);
        RuntimeAssemblyPlan plan;
        plan.Worlds.push_back({.Key = "abort-shutdown", .Name = "Abort shutdown", .StartActive = true});
        RuntimeStartupState unresolved;
        auto startup = composer.Apply(plan, &unresolved);
        Require(startup && startup.Value().Worlds.size() == 1, "Abort shutdown startup failed");
        const auto world = startup.Value().Worlds.front();
        auto host = resources.CreateResourceHostApi(Owner());
        auto code = std::make_shared<int>(89);
        std::weak_ptr<const void> codePin = code;
        Require(host.IsSuccess(), "Abort shutdown owners failed");
        for (unsigned i = 0; i != 2; ++i)
            Require(worlds.AttachLocalControl(world, {Owner(), host.Value().Api,
                StopAbortDescriptor(0x771500u + i), code}).IsSuccess(), "Abort shutdown attachment failed");
        auto otherHost = resources.CreateResourceHostApi(Owner(2));
        Require(otherHost.IsSuccess(), "Abort shutdown other owner failed");
        if (scenario == 2 || scenario == 3)
            Require(worlds.AttachLocalControl(world, {Owner(2), otherHost.Value().Api,
                StopAbortDescriptor(0x771502u), code}).IsSuccess(), "Abort shutdown remainder failed");
        if (scenario == 2) {
            auto descriptor = StopAbortDescriptor(0x771503u);
            descriptor.Scope = abi::ObjectScope::Static;
            Require(worlds.AttachStaticControl({Owner(), host.Value().Api, descriptor, code}).IsSuccess(),
                    "Abort shutdown shared Static owner failed");
        }
        code.reset();
        Require(worlds.RequestPause(world, "test.abort_shutdown", "Prepare destruction").IsSuccess(),
                "Abort shutdown pause failed");
        worlds.FinalizePauses();
        WorldQuiesceTransaction original;
        if (scenario >= 2) {
            Require(worlds.InstallModuleBinding(world, Owner()).IsSuccess(), "Abort shutdown owner binding failed");
            auto prepared = scenario == 2 ? worlds.PrepareInstanceQuiescence(Owner()) :
                worlds.PrepareInstanceQuiescence(world, Owner());
            Require(prepared.IsSuccess(), "Abort shutdown owner Prepare failed");
            original = std::move(prepared).Value();
            Require(!worlds.AbortInstanceQuiescence(original), "Owner Abort failure was hidden");
        } else {
            auto candidate = worlds.PrepareDestroy(world);
            if (failPrepare) Require(!candidate && StopAbortControl::Aborts == 1,
                    "Prepare failure did not reverse Abort the accepted participant");
            else {
                Require(candidate.IsSuccess(), "Abort shutdown candidate failed");
                worlds.Cancel(candidate.Value());
                Require(StopAbortControl::Aborts == 2, "Candidate cancellation did not Abort both participants");
            }
        }
        const auto first = composer.ShutdownWorlds(startup.Value());
        const auto second = composer.ShutdownWorlds(startup.Value());
        const unsigned originalPrepares = scenario == 2 ? 3 : 2;
        const bool blocked = !first && !second && worlds.IsActive(world) &&
            StopAbortControl::Destroys == 0 && !codePin.expired() &&
            StopAbortControl::Prepares == originalPrepares && StopAbortControl::Commits[0] == 2 &&
            StopAbortControl::Commits[1] == (failPrepare || scenario == 4 ? 0u : 1u) && !StopAbortControl::TokenMismatch;
        StopAbortControl::BlockCommit = false;
        const auto completed = composer.ShutdownWorlds(startup.Value());
        const bool staticRetained = scenario != 2 || (completed && !codePin.expired() &&
            original.Phase() == WorldQuiescePhase::CommittedRetiring && StopAbortControl::Destroys == 3 &&
            StopAbortControl::Commits[3] == 1);
        const auto staticRemoved = scenario == 2 ? worlds.RemoveStaticModuleAtEpochBoundary(Owner().Module) :
            Result<std::size_t>::Success(0);
        const unsigned total = scenario == 2 ? 4 : scenario == 3 ? 3 : 2;
        const bool retired = completed && !worlds.IsActive(world) &&
            staticRetained && staticRemoved && StopAbortControl::Destroys == total && codePin.expired() &&
            StopAbortControl::Commits[0] == 3 && StopAbortControl::Commits[1] == 1 &&
            ((scenario != 2 && scenario != 3) || StopAbortControl::Commits[2] == 1) &&
            StopAbortControl::Prepares == total + (failPrepare || scenario == 4 ? 1u : 0u) && !StopAbortControl::TokenMismatch &&
            (!original.IsValid() || original.Phase() == WorldQuiescePhase::Retired);
        std::cerr << "Stop Abort handoff scenario=" << scenario
                  << " blocked=" << blocked << " retired=" << retired
                  << " commits=" << StopAbortControl::Commits[0] << ',' << StopAbortControl::Commits[1]
                  << " result=" << (completed ? "success" : completed.GetError().Code()) << '\n';
        passed &= blocked && retired;
    }
    Require(passed, "Shutdown lost a cancelled/failed preparation's original object transaction");
}

void TestStaticShutdownAfterFailedAbort() {
    StopAbortControl::Reset(true);
    EventLog events;
    ResourceManager resources(events);
    WorldManager worlds(events);
    auto host = resources.CreateResourceHostApi(Owner());
    auto code = std::make_shared<int>(90);
    std::weak_ptr<const void> codePin = code;
    Require(host.IsSuccess(), "Static Abort owners failed");
    for (unsigned i = 0; i != 2; ++i) {
        auto descriptor = StopAbortDescriptor(0x771600u + i);
        descriptor.Scope = abi::ObjectScope::Static;
        Require(worlds.AttachStaticControl({Owner(), host.Value().Api, descriptor, code}).IsSuccess(),
                "Static Abort attachment failed");
    }
    code.reset();
    const auto rejected = worlds.RemoveStaticModuleAtEpochBoundary(Owner().Module);
    const auto first = worlds.RemoveStaticModuleAtEpochBoundary(Owner().Module);
    const auto second = worlds.RemoveStaticModuleAtEpochBoundary(Owner().Module);
    const bool blocked = !rejected && !first && !second && StopAbortControl::Aborts == 1 &&
        StopAbortControl::Destroys == 0 && !codePin.expired() && StopAbortControl::Prepares == 2 &&
        StopAbortControl::Commits[0] == 2 && StopAbortControl::Commits[1] == 0;
    StopAbortControl::BlockCommit = false;
    const auto completed = worlds.RemoveStaticModuleAtEpochBoundary(Owner().Module);
    Require(blocked && completed && completed.Value() == 2 && codePin.expired() &&
        StopAbortControl::Destroys == 2 && StopAbortControl::Prepares == 3 &&
        StopAbortControl::Commits[0] == 3 && StopAbortControl::Commits[1] == 1 &&
        !StopAbortControl::TokenMismatch && worlds.RemoveStaticModuleAtEpochBoundary(Owner().Module),
        "Static shutdown lost Prepare-failure Abort-failure retirement progress");
}

void TestRuntimeStopAfterFailedAbort(Executor& executor) {
    struct Fixture {
        EventLog Events;
        ResourceManager Resources{Events};
        ModuleManager Modules{Events, nullptr, TestHostInterfaceSupport()};
        WorldManager Worlds{Events};
        Scheduler Scheduling;
        RuntimeControl Runtime;
        explicit Fixture(Executor& executor) : Scheduling(executor, Events),
            Runtime(Resources, Modules, Worlds, Scheduling, Events) {
            Modules.BindResourceManager(Resources);
        }
    };
    auto fixture = std::make_unique<Fixture>(executor);
    auto& worlds = fixture->Worlds;
    auto& scheduler = fixture->Scheduling;
    auto& runtime = fixture->Runtime;
    StopAbortControl::Reset();
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()) && worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
        "Runtime Abort owners failed");
    RuntimeAssemblyPlan plan;
    plan.Worlds.push_back({.Key = "runtime-abort-stop", .Name = "Runtime Abort Stop", .StartActive = true});
    auto started = runtime.Start(plan);
    Require(started && started.Value().Worlds.size() == 1, "Runtime Abort startup failed");
    Require(scheduler.SetEpochBoundaryHandler({&runtime,
        [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}).IsSuccess(), "Runtime Abort boundary registration failed");
    const auto world = started.Value().Worlds.front();
    auto host = fixture->Resources.CreateResourceHostApi(Owner());
    auto code = std::make_shared<int>(91);
    std::weak_ptr<const void> codePin = code;
    Require(host.IsSuccess(), "Runtime Abort Resource host failed");
    for (unsigned i = 0; i != 2; ++i)
        Require(worlds.AttachLocalControl(world, {Owner(), host.Value().Api,
            StopAbortDescriptor(0x771700u + i), code}).IsSuccess(), "Runtime Abort attachment failed");
    code.reset();
    Require(worlds.RequestPause(world, "test.runtime_abort", "Prepare destruction").IsSuccess(),
            "Runtime Abort pause failed");
    worlds.FinalizePauses();
    auto destroy = runtime.DestroyWorld(world);
    Require(destroy && runtime.PrepareForEpoch().ErrorCode == 0 && StopAbortControl::Prepares == 2,
            "Runtime Abort did not prepare its unpublished candidate");
    const auto publication = scheduler.PublicationRevision();
    const auto observeStop = [&](const char* step, const Result<void>& result) {
        const auto status = runtime.Query(destroy.Value());
        std::cerr << "Runtime Abort observation step=" << step
                  << " result=" << (result ? "success" : result.GetError().Code())
                  << " ticket=" << unsigned(status.State)
                  << " failure=" << (status.Failure ? status.Failure->Code() : "none")
                  << " runtime=" << unsigned(runtime.Snapshot().State)
                  << " active=" << worlds.IsActive(world)
                  << " publication=" << scheduler.PublicationRevision() << '/' << publication
                  << " pin=" << !codePin.expired() << " destroys=" << StopAbortControl::Destroys
                  << " prepares=" << StopAbortControl::Prepares << " aborts=" << StopAbortControl::Aborts
                  << " commits=" << StopAbortControl::Commits[0] << ',' << StopAbortControl::Commits[1]
                  << " token_mismatch=" << StopAbortControl::TokenMismatch << '\n';
    };
    observeStop("prepared", Result<void>::Success());
    const auto first = runtime.Stop();
    observeStop("first", first);
    const auto terminal = runtime.Query(destroy.Value()).State;
    const auto second = runtime.Stop();
    observeStop("second", second);
    const bool blocked = !first && !second && terminal == RuntimeChangeState::Cancelled &&
        runtime.Query(destroy.Value()).State == terminal && worlds.IsActive(world) &&
        runtime.Snapshot().State == RuntimeControlState::StoppingBlocked &&
        scheduler.PublicationRevision() == publication && !codePin.expired() && StopAbortControl::Destroys == 0 &&
        StopAbortControl::Aborts == 2 && StopAbortControl::Prepares == 2 &&
        StopAbortControl::Commits[0] == 2 && StopAbortControl::Commits[1] == 1;
    StopAbortControl::BlockCommit = false;
    const auto completed = runtime.Stop();
    const bool retired = completed && runtime.Stop() && runtime.Snapshot().State == RuntimeControlState::Stopped &&
        runtime.Query(destroy.Value()).State == terminal && scheduler.PublicationRevision() == publication &&
        !worlds.IsActive(world) && codePin.expired() && StopAbortControl::Destroys == 2 &&
        StopAbortControl::Prepares == 2 && StopAbortControl::Commits[0] == 3 &&
        StopAbortControl::Commits[1] == 1 && !StopAbortControl::TokenMismatch;
    std::cerr << "Runtime Abort Stop blocked=" << blocked << " retired=" << retired << '\n';
    // Preserve the complete root on an unexpected blocked result; no destructor
    // is allowed to free its dependencies or turn an assertion into terminate.
    if (!completed) static_cast<void>(fixture.release());
    else {
        Require(scheduler.ClearEpochBoundaryHandler(&runtime).IsSuccess(), "Runtime Abort boundary cleanup failed");
        worlds.UnbindSchedulerTopology(&scheduler);
    }
    Require(blocked && retired, "Runtime Stop did not continue its cancelled candidate's exact transaction");
}

struct alignas(std::max_align_t) ShutdownCapacityControl final {
    explicit ShutdownCapacityControl(const abi::ObjectHostContext&) noexcept : Id(Created++) {}
    ~ShutdownCapacityControl() { ++Destroyed; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext& context, abi::ModuleError*) noexcept {
        ++Prepared;
        if (Id == RejectPrepare) return 0;
        Tokens[Id] = context.Transaction;
        return 1;
    }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle token, abi::ModuleError* error) noexcept {
        TokenMismatch |= token != Tokens[Id];
        ++Commits[Id];
        if (Id == Blocked && BlockCommit) {
            abi::SetModuleError(error, "test.capacity_commit_pending", "Finite shutdown retry boundary.");
            return 0;
        }
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle token, abi::ModuleError* error) noexcept {
        TokenMismatch |= token != Tokens[Id];
        ++Aborted;
        abi::SetModuleError(error, "test.capacity_abort_declined", "Original token must roll forward.");
        return 0;
    }
    unsigned Id;
    static inline unsigned Created = 0, Prepared = 0, Aborted = 0, Destroyed = 0, Blocked = 65;
    static inline bool BlockCommit = false, TokenMismatch = false;
    static inline unsigned RejectPrepare = 66;
    static inline std::array<abi::QuiesceTransactionHandle, 66> Tokens{};
    static inline std::array<unsigned, 66> Commits{};
    static void Reset(unsigned blocked, unsigned rejectPrepare = 66) {
        Created = Prepared = Aborted = Destroyed = 0;
        Blocked = blocked; BlockCommit = blocked != 65; TokenMismatch = false;
        Tokens = {}; Commits = {};
        RejectPrepare = rejectPrepare;
    }
};

void TestShutdownAtQuiescenceCapacity() {
    struct Fixture {
        EventLog Events;
        ResourceManager Resources{Events};
        ModuleManager Modules{Events, nullptr, TestHostInterfaceSupport()};
        WorldManager Worlds{Events};
        RuntimeStartupComposer Composer{Modules, Worlds, Events};
        RuntimeStartupState Startup;
        Fixture() { Modules.BindResourceManager(Resources); }
    };
    for (unsigned count : {63u, 64u}) for (unsigned shape = 0; shape != 4; ++shape) {
        const bool staticRemoval = shape >= 2, remainder = shape % 2 != 0;
        ShutdownCapacityControl::Reset(remainder ? (staticRemoval ? 0u : count) : 65u);
        auto fixture = std::make_unique<Fixture>();
        auto& worlds = fixture->Worlds;
        RuntimeAssemblyPlan plan;
        plan.Worlds.push_back({.Key = "capacity-shutdown", .Name = "Capacity shutdown", .StartActive = true});
        auto startup = fixture->Composer.Apply(plan, &fixture->Startup);
        Require(startup.IsSuccess(), "Capacity shutdown Apply failed");
        fixture->Startup = std::move(startup).Value();
        const auto world = fixture->Startup.Worlds.front();
        Require(worlds.RequestPause(world, "test.capacity", "Finite capacity boundary").IsSuccess(), "Capacity pause failed");
        worlds.FinalizePauses();
        auto code = std::make_shared<int>(64);
        std::weak_ptr<const void> codePin = code;
        const auto ownerAt = [](unsigned i) { return ModuleGenerationOwner{{i + 1, 1}, 1}; };
        const auto attach = [&](unsigned i, bool isStatic, TypeId type) {
            const auto raw = abi::MakeHostInjectedControlDescriptor<ShutdownCapacityControl>(
                type, {"ShutdownCapacity", 16}, 0x7719u);
            ControlDescriptorSnapshot descriptor{
                .Type = raw.Type, .Name = "ShutdownCapacity", .Construction = raw.Construction,
                .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
                .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost,
                .Destroy = raw.Destroy, .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
            descriptor.PrepareQuiesce = raw.PrepareQuiesce;
            descriptor.CommitQuiesce = raw.CommitQuiesce;
            descriptor.AbortQuiesce = raw.AbortQuiesce;
            descriptor.Scope = isStatic ? abi::ObjectScope::Static : abi::ObjectScope::World;
            auto host = fixture->Resources.CreateResourceHostApi(ownerAt(i));
            Require(host.IsSuccess(), "Capacity resource host failed");
            const auto result = isStatic ? worlds.AttachStaticControl({ownerAt(i), host.Value().Api, descriptor, code}) :
                worlds.AttachLocalControl(world, {ownerAt(i), host.Value().Api, descriptor, code});
            Require(result.IsSuccess(), "Capacity attachment failed");
            Require((isStatic ? worlds.InstallStaticModuleBinding(ownerAt(i)) :
                worlds.InstallModuleBinding(world, ownerAt(i))).IsSuccess(), "Capacity binding failed");
        };
        for (unsigned i = 0; i != count; ++i) attach(i, staticRemoval, 0x771900u + i);
        // The extra Static object belongs to an owner whose original transaction
        // covers only its World. The extra World object has a distinct owner.
        if (remainder) attach(staticRemoval ? 0u : count, false, 0x771a00u);
        std::array<WorldQuiesceTransaction, 64> original;
        for (unsigned i = 0; i != count; ++i) {
            auto prepared = staticRemoval && remainder && i == 0 ?
                worlds.PrepareInstanceQuiescence(world, ownerAt(i)) :
                (staticRemoval ? worlds.PrepareInstanceQuiescence(ownerAt(i)) :
                    worlds.PrepareInstanceQuiescence(world, ownerAt(i)));
            Require(prepared.IsSuccess(), "Capacity rejected a legal original transaction");
            original[i] = std::move(prepared).Value();
            Require(!worlds.AbortInstanceQuiescence(original[i]) &&
                original[i].Phase() == WorldQuiescePhase::ResidentRetiring, "Capacity original Abort was lost");
        }
        auto ordinary = worlds.PrepareInstanceQuiescence(ownerAt(100));
        bool ordinaryBound = count == 64 ? (!ordinary &&
            ordinary.GetError().Code() == "world.quiescence_transaction_capacity_exhausted") : ordinary.IsSuccess();
        // At 63 the remaining ordinary slot is still available and abortable.
        if (ordinary) {
            auto transaction = std::move(ordinary).Value();
            ordinaryBound &= worlds.AbortInstanceQuiescence(transaction).IsSuccess();
        }
        code.reset();
        const auto shutdown = [&]() -> Result<void> {
            if (!staticRemoval) return fixture->Composer.ShutdownWorlds(fixture->Startup);
            const auto removed = worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(0).Module);
            return removed ? Result<void>::Success() : Result<void>::Failure(removed.GetError());
        };
        auto completed = shutdown();
        bool retained = true;
        if (remainder) {
            retained = !completed && !codePin.expired() && ShutdownCapacityControl::Destroyed == 0 &&
                ShutdownCapacityControl::Prepared == count + 1 && !ShutdownCapacityControl::TokenMismatch;
            worlds.PumpLocationObjectRetirement();
            const auto repeated = shutdown();
            const auto extraOrdinary = worlds.PrepareInstanceQuiescence(ownerAt(100));
            retained &= !repeated && !extraOrdinary &&
                extraOrdinary.GetError().Code() == "world.quiescence_transaction_capacity_exhausted" &&
                ShutdownCapacityControl::Commits[ShutdownCapacityControl::Blocked] == 2;
            ShutdownCapacityControl::BlockCommit = false;
            completed = shutdown();
        }
        if (staticRemoval && completed) {
            for (unsigned i = 1; i != count; ++i)
                retained &= worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(i).Module).IsSuccess();
            if (remainder) retained &= original[0].Phase() == WorldQuiescePhase::CommittedRetiring && !codePin.expired();
            completed = fixture->Composer.ShutdownWorlds(fixture->Startup);
        }
        const unsigned total = count + unsigned(remainder);
        bool passed = ordinaryBound && retained && completed && !worlds.IsActive(world) && codePin.expired() &&
            ShutdownCapacityControl::Destroyed == total && ShutdownCapacityControl::Prepared == total &&
            ShutdownCapacityControl::Aborted == count && !ShutdownCapacityControl::TokenMismatch;
        for (unsigned i = 0; i != total; ++i)
            passed &= ShutdownCapacityControl::Commits[i] == (i == ShutdownCapacityControl::Blocked ? 3u : 1u);
        for (unsigned i = 0; i != count; ++i) passed &= original[i].Phase() == WorldQuiescePhase::Retired;
        std::cerr << "Shutdown capacity count=" << count << " shape=" << shape << " passed=" << passed
                  << " result=" << (completed ? "success" : completed.GetError().Code())
                  << " prepared=" << ShutdownCapacityControl::Prepared << " destroyed=" << ShutdownCapacityControl::Destroyed << '\n';
        if (!completed) static_cast<void>(fixture.release());
        Require(passed, "Cooperative shutdown requires an extra ordinary Quiesce slot");
    }
}

void TestStaticShutdownPrepareFailureAtCapacity() {
    struct Fixture {
        EventLog Events;
        ResourceManager Resources{Events};
        ModuleManager Modules{Events, nullptr, TestHostInterfaceSupport()};
        WorldManager Worlds{Events};
        RuntimeStartupComposer Composer{Modules, Worlds, Events};
        RuntimeStartupState Startup;
        Fixture() { Modules.BindResourceManager(Resources); }
    };
    for (unsigned count : {63u, 64u}) {
        ShutdownCapacityControl::Reset(65, count + 1);
        auto fixture = std::make_unique<Fixture>();
        auto& worlds = fixture->Worlds;
        RuntimeAssemblyPlan plan;
        plan.Worlds.push_back({.Key = "static-prepare-capacity", .Name = "Static Prepare", .StartActive = true});
        auto startup = fixture->Composer.Apply(plan, &fixture->Startup);
        Require(startup.IsSuccess(), "Static Prepare capacity Apply failed");
        fixture->Startup = std::move(startup).Value();
        auto code = std::make_shared<int>(66);
        std::weak_ptr<const void> codePin = code;
        const auto ownerAt = [](unsigned i) { return ModuleGenerationOwner{{i + 1, 1}, 1}; };
        for (unsigned i = 0; i != count + 2; ++i) {
            const auto owner = ownerAt(std::min(i, count));
            auto host = fixture->Resources.CreateResourceHostApi(owner);
            Require(host.IsSuccess(), "Static Prepare capacity host failed");
            const auto raw = abi::MakeHostInjectedControlDescriptor<ShutdownCapacityControl>(
                0x771b00u + i, {"StaticPrepare", 13}, 0x771bu);
            ControlDescriptorSnapshot descriptor{
                .Type = raw.Type, .Name = "StaticPrepare", .Construction = raw.Construction,
                .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
                .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost,
                .Destroy = raw.Destroy, .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
            descriptor.PrepareQuiesce = raw.PrepareQuiesce;
            descriptor.CommitQuiesce = raw.CommitQuiesce;
            descriptor.AbortQuiesce = raw.AbortQuiesce;
            descriptor.Scope = abi::ObjectScope::Static;
            Require(worlds.AttachStaticControl({owner, host.Value().Api, descriptor, code}).IsSuccess() &&
                worlds.InstallStaticModuleBinding(owner).IsSuccess(), "Static Prepare capacity attachment failed");
        }
        std::array<WorldQuiesceTransaction, 64> original;
        for (unsigned i = 0; i != count; ++i) {
            auto prepared = worlds.PrepareInstanceQuiescence(ownerAt(i));
            Require(prepared.IsSuccess(), "Static Prepare capacity original rejected");
            original[i] = std::move(prepared).Value();
            Require(!worlds.AbortInstanceQuiescence(original[i]), "Static Prepare capacity Abort unexpectedly restored");
        }
        code.reset();
        Require(fixture->Composer.ShutdownWorlds(fixture->Startup).IsSuccess(), "Static Prepare must follow World shutdown");
        const auto first = worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(count).Module);
        bool retained = !first && first.GetError().Code() == "world.quiescence_prepare_rollback_failed" &&
            ShutdownCapacityControl::Destroyed == 0 && ShutdownCapacityControl::Prepared == count + 2 &&
            ShutdownCapacityControl::Aborted == count + 1 && !codePin.expired();
        const auto second = worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(count).Module);
        const auto third = worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(count).Module);
        std::cerr << "static remainder diagnostic count=" << count << " prepared=" << ShutdownCapacityControl::Prepared
                  << " commits=" << ShutdownCapacityControl::Commits[count] << "," << ShutdownCapacityControl::Commits[count + 1]
                  << " second=" << (second ? std::string_view("success") : second.GetError().Code())
                  << " third=" << (third ? std::string_view("success") : third.GetError().Code()) << '\n';
        Require(!second && !third && ShutdownCapacityControl::Destroyed == 0 &&
                    ShutdownCapacityControl::Prepared == count + 4 && ShutdownCapacityControl::Commits[count] == 1 &&
                    ShutdownCapacityControl::Commits[count + 1] == 0 && !codePin.expired(),
                "Repeated Prepare veto created another root slot or replayed a committed participant.");
        ShutdownCapacityControl::RejectPrepare = 66;
        const auto accepted = worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(count).Module);
        const auto repeated = worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(count).Module);
        bool completed = accepted && accepted.Value() == 2 && repeated && repeated.Value() == 0;
        for (unsigned i = 0; i != count; ++i)
            completed &= worlds.RemoveStaticModuleAtEpochBoundary(ownerAt(i).Module).IsSuccess();
        bool passed = retained && completed && ShutdownCapacityControl::Destroyed == count + 2 &&
            ShutdownCapacityControl::Prepared == count + 5 && codePin.expired() && !ShutdownCapacityControl::TokenMismatch;
        for (unsigned i = 0; i != count + 2; ++i) passed &= ShutdownCapacityControl::Commits[i] == 1;
        for (unsigned i = 0; i != count; ++i) passed &= original[i].Phase() == WorldQuiescePhase::Retired;
        std::cerr << "Static Prepare capacity count=" << count << " passed=" << passed
                  << " first=" << (first ? "success" : first.GetError().Code())
                  << " second=" << (second ? "success" : second.GetError().Code())
                  << " prepared=" << ShutdownCapacityControl::Prepared << " destroyed=" << ShutdownCapacityControl::Destroyed << '\n';
        if (!completed) static_cast<void>(fixture.release());
        Require(passed, "Static shutdown lost its no-handle failed preparation at capacity");
    }
}

void TestRuntimeStopCoordinatorHandoff(Executor& executor) {
    bool cancelledBeforeStop = false;
    {
        EventLog events;
        ResourceManager resources(events);
        ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events);
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                    scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                    worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
                "Stop handoff owner registration failed");
        RuntimeAssemblyPlan assembly;
        assembly.Worlds.push_back({.Key = "stop-handoff", .Name = "Stop handoff",
                                  .StartActive = true});
        auto started = runtime.Start(assembly);
        Require(started && started.Value().Worlds.size() == 1,
                "Stop handoff startup failed: " + (started
                    ? std::to_string(started.Value().Worlds.size())
                    : std::string(started.GetError().Code()) + ": " + std::string(started.GetError().Message())));
        Require(scheduler.SetEpochBoundaryHandler({&runtime,
                    [](void*) noexcept {}, [](void*) noexcept {}, {},
                    [](void*) noexcept { return true; }}).IsSuccess(),
                "Stop handoff boundary registration failed");
        Require(worlds.RequestPause(started.Value().Worlds.front(), "test.stop_handoff", "Prepare destruction").IsSuccess(),
                "Stop handoff could not request its World pause");
        worlds.FinalizePauses();
        auto destroy = runtime.DestroyWorld(started.Value().Worlds.front());
        Require(destroy && runtime.PrepareForEpoch().ErrorCode == 0 &&
                    runtime.Query(destroy.Value()).State != RuntimeChangeState::Failed,
                "Stop handoff did not prepare a real World destruction");
        const auto publication = scheduler.PublicationRevision();
        const auto stopped = runtime.Stop();
        cancelledBeforeStop = stopped && runtime.Stop() &&
            runtime.Snapshot().State == RuntimeControlState::Stopped &&
            scheduler.PublicationRevision() == publication &&
            worlds.Get(started.Value().Worlds.front()) == nullptr;
        std::cerr << "Stop prepared handoff completed=" << cancelledBeforeStop
                  << " result=" << (stopped ? "success" : stopped.GetError().Code()) << '\n';
        // The original implementation blocks before it can cancel its pending
        // candidate. Return the valid root through the public idle teardown path.
        if (!stopped) {
            worlds.UnbindSchedulerTopology(&scheduler);
            Require(scheduler.UnregisterRootSystemHost(worlds.GetStaticSystemHost()).IsSuccess() &&
                        runtime.Stop().IsSuccess(), "Stop handoff fixture cleanup failed");
        }
        Require(scheduler.ClearEpochBoundaryHandler(&runtime).IsSuccess(),
                "Stop handoff boundary cleanup failed");
        worlds.UnbindSchedulerTopology(&scheduler);
    }

    bool retainedRetirement = false;
    {
        StopHandoffControl::RejectCommit = true;
        StopHandoffControl::Commits = StopHandoffControl::Destroys = 0;
        EventLog events;
        ResourceManager resources(events);
        ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Scheduler scheduler(executor, events);
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                    scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                    worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
                "Coordinator Stop handoff owner registration failed");
        RuntimeChangeCoordinator changes(modules, worlds, scheduler);
        Require(scheduler.SetEpochBoundaryHandler({&changes,
                    [](void*) noexcept {},
                    [](void* value) noexcept {
                        static_cast<RuntimeChangeCoordinator*>(value)->CompletePublicationsAtEpochBoundary();
                    }, {}, [](void*) noexcept { return true; }}).IsSuccess(),
                "Coordinator Stop handoff boundary registration failed");
        auto world = worlds.CreateWorld("retiring-stop-handoff", ValidationMode::Safe);
        auto resourceHost = resources.CreateResourceHostApi(Owner());
        const auto raw = abi::MakeHostInjectedControlDescriptor<StopHandoffControl>(
            MakeTypeId("test.stop.handoff.control"), {"StopHandoff", 11}, 0x7714u);
        ControlDescriptorSnapshot descriptor{
            .Type = raw.Type, .Name = "StopHandoff", .Construction = raw.Construction,
            .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
            .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost,
            .Destroy = raw.Destroy, .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
        descriptor.PrepareQuiesce = raw.PrepareQuiesce;
        descriptor.CommitQuiesce = raw.CommitQuiesce;
        descriptor.AbortQuiesce = raw.AbortQuiesce;
        descriptor.Scope = abi::ObjectScope::World;
        auto code = std::make_shared<int>(88);
        std::weak_ptr<const void> codePin = code;
        Require(world && resourceHost, "Coordinator Stop handoff Control owners failed");
        auto attached = worlds.AttachLocalControl(world.Value(),
                    {Owner(), resourceHost.Value().Api, descriptor, code});
        Require(attached.IsSuccess(), "Coordinator Stop handoff Control attachment failed: " +
            (attached ? std::string{} : std::string(attached.GetError().Code())));
        code.reset();
        Require(worlds.RequestPause(world.Value(), "test.stop_handoff", "Prepare destruction").IsSuccess(),
                "Coordinator Stop handoff could not request its World pause");
        worlds.FinalizePauses();
        auto destroy = changes.DestroyWorld(world.Value());
        Require(destroy.IsSuccess(), "Coordinator Stop handoff destruction failed");
        auto status = changes.Poll(destroy.Value());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (status.State != RuntimeChangeState::Queued &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            status = changes.Poll(destroy.Value());
        }
        Require(status.State == RuntimeChangeState::Queued && scheduler.Run(1) &&
                    changes.Query(destroy.Value()).State == RuntimeChangeState::Published,
                "Coordinator Stop handoff did not publish");
        const auto publication = scheduler.PublicationRevision();
        const bool ready = changes.PrepareStop();
        const bool retryReady = changes.PrepareStop();
        retainedRetirement = !ready && !retryReady && !codePin.expired() &&
            StopHandoffControl::Destroys == 0 &&
            changes.Query(destroy.Value()).State == RuntimeChangeState::Published &&
            changes.Query(destroy.Value()).RetirementBlocked &&
            scheduler.PublicationRevision() == publication;
        std::cerr << "Stop published handoff retained=" << retainedRetirement
                  << " ready=" << ready << " retry=" << retryReady << '\n';
        StopHandoffControl::RejectCommit = false;
        Require(changes.PrepareStop() && changes.PrepareStop() &&
                    StopHandoffControl::Destroys == 1 && codePin.expired() &&
                    !changes.Query(destroy.Value()).RetirementBlocked &&
                    changes.Query(destroy.Value()).State == RuntimeChangeState::Published &&
                    scheduler.PublicationRevision() == publication,
                "Coordinator Stop handoff did not retire the original participant");
        Require(scheduler.ClearEpochBoundaryHandler(&changes).IsSuccess(),
                "Coordinator Stop handoff boundary cleanup failed");
        worlds.UnbindSchedulerTopology(&scheduler);
    }
    Require(cancelledBeforeStop && retainedRetirement,
            "Stop did not reconcile its original Coordinator transactions");
}

void TestTriggerScopeDefersActivation(Executor& executor, ExecutionMode mode = ExecutionMode::Parallel) {
    auto fixture = MakeAsyncPlanFixture();
    const SchedulerScopeId scope{
        MakeTypeId("test.async.scope"), 1, 1};
    fixture.Commands.Nodes[1].Command.Scopes.Primary = scope;
    fixture.Commands.Nodes[1].Command.Scopes.Add(scope);
    fixture.Commands.Nodes[2].Command.Scopes.Primary = scope;
    fixture.Commands.Nodes[2].Command.Scopes.Add(scope);

    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "scoped async plan unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "scoped async plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value(), {.Mode = mode});
    Require(partitions.IsSuccess(), "scoped async plan did not partition");
    auto compiled = executor.Compile(partitions.Value()[0]);
    Require(compiled.IsSuccess(), "scoped async plan did not compile");

    ActiveExecutionSet execution;
    execution.Mode = mode;
    execution.PlanGeneration = 7;
    execution.Partitions.push_back(compiled.Value());
    Require(executor.PrepareExecutionOrder(execution).IsSuccess(), "scoped Trigger execution order failed");
    Require(executor.Execute(execution, ScopeExecutionSnapshot{}).Executed == 1,
            "scoped Producer did not arm through its callback");
    Require(fixture.Probe->Completion->Signal().IsSuccess(),
            "scoped completion adapter did not signal");

    const ScopeExecutionSnapshot suspended({
        ScopeExecutionEntry{scope, SchedulerScopeState::Suspended}});
    const auto paused = executor.Execute(execution, suspended);
    Require(paused.Waiting == 1 && paused.Skipped == 2 &&
                fixture.Probe->Runs[1].load(std::memory_order_relaxed) == 0 &&
                fixture.Probe->Runs[2].load(std::memory_order_relaxed) == 0,
            "a suspended scope consumed a Trigger occurrence");

    const ScopeExecutionSnapshot runnable({
        ScopeExecutionEntry{scope, SchedulerScopeState::Runnable}});
    const auto resumed = executor.Execute(execution, runnable);
    Require(resumed.Executed == 2 && resumed.Waiting == 1 &&
                fixture.Probe->Runs[1].load(std::memory_order_relaxed) == 1 &&
                fixture.Probe->Runs[2].load(std::memory_order_relaxed) == 1,
            "a deferred Trigger activation did not execute once after resume");
    static_cast<void>(execution.PumpAsyncRetirement());
}

void TestSchedulerWaitingDoesNotHotSpin(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "Scheduler Waiting unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "Scheduler Waiting plan did not build");

    EventLog events;
    int boundaryContext = 0;
    Scheduler scheduler(executor, events);
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &boundaryContext,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                })),
            "Scheduler Waiting fixture did not install its publication boundary");
    auto ticket = scheduler.SubmitPlan(plan.Value());
    Require(ticket.IsSuccess(), "Scheduler Waiting plan did not submit");
    const auto buildDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto status = scheduler.QueryBuild(ticket.Value());
    while (status.State == ExecutionBuildState::Pending &&
           std::chrono::steady_clock::now() < buildDeadline) {
        std::this_thread::yield();
        status = scheduler.QueryBuild(ticket.Value());
    }
    Require(
        status.State == ExecutionBuildState::Ready,
        status.Failure.has_value()
            ? std::string{"Scheduler Waiting build failed: "} +
                  std::string(status.Failure->Code())
            : "Scheduler Waiting build did not become Ready");
    const ExecutionPublicationHooks hooks{
        nullptr,
        [](void*) noexcept {},
        [](void*) noexcept {},
        [](void*) noexcept {},
        fixture.Lifetime,
        [](void*) noexcept { return true; },
    };
    auto queued = scheduler.QueuePublication(ticket.Value(), hooks);
    Require(
        queued.IsSuccess(),
        queued.IsSuccess()
            ? "unreachable"
            : std::string{"Scheduler Waiting publication failed: "} +
                  std::string(queued.GetError().Code()));

    const auto started = std::chrono::steady_clock::now();
    auto waiting = scheduler.Run(20);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    Require(waiting.IsSuccess() && waiting.Value().Epochs == 20 &&
                waiting.Value().Executed == 1 &&
                waiting.Value().Waiting >= 2 + 19 * 3 &&
                fixture.Probe->Runs[0].load(std::memory_order_relaxed) == 1,
            "Scheduler did not retain structured Waiting evidence");
    Require(elapsed >= std::chrono::milliseconds(10) &&
                elapsed < std::chrono::seconds(2),
            "all-Waiting Scheduler Epochs did not use bounded stall waits");

    {
        auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(budget.IsSuccess(), "cold admission test budget");
        ResourceManager resources(events, budget.Value().get());
        ModuleManager modules(events, nullptr, TestHostInterfaceSupport()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events);
        const auto revision = scheduler.PublicationRevision();
        const auto cold = runtime.Start(RuntimeAssemblyPlan{});
        Require(!cold && cold.GetError().Code() == "scheduler.cold_startup_async_blocked" &&
                scheduler.PublicationRevision() == revision && scheduler.HasAsyncRetirementBlocker(Owner(), World()),
            "cold Start must retain external cross-Epoch work as an admission blocker");
        Require(runtime.Stop().IsSuccess() && scheduler.HasAsyncRetirementBlocker(Owner(), World()),
            "failed cold Stop must not cancel external cross-Epoch work");
    }

    Require(fixture.Probe->Completion.has_value() &&
                fixture.Probe->Completion->Signal().IsSuccess(),
            "Scheduler Waiting completion did not wake the runtime");
    auto completed = scheduler.Run(1);
    Require(completed.IsSuccess() && completed.Value().Executed == 2,
            "Scheduler did not resume targets after completion wakeup");
    auto quiesced = scheduler.BeginAsyncQuiesce(Owner(), World());
    Require(quiesced.IsSuccess() && quiesced.Value().AdmissionClosed &&
                !scheduler.HasAsyncRetirementBlocker(Owner(), World()),
            "Scheduler Waiting fixture did not retire");
    Require(static_cast<bool>(
                scheduler.ClearEpochBoundaryHandler(&boundaryContext)),
            "Scheduler Waiting fixture did not clear its publication boundary");
}

template <unsigned Index>
struct alignas(std::max_align_t) QuiescePreparationAllocationProbe final {
    explicit QuiescePreparationAllocationProbe(const abi::ObjectHostContext&) noexcept {}

    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                abi::ModuleError* error) noexcept {
        ++Prepares;
        if (RejectAfter >= 0) {
            const int rejectedAllocation = RejectAfter;
            RejectAfter = -1;
            abi::SetModuleError(error,
                "test.quiesce.preparation.rejected.with.long.diagnostic.code",
                "The second valid participant rejects preparation before diagnostic text allocation.");
            if (RejectAll) async_stop_allocation_probe::Reject = true;
            else async_stop_allocation_probe::RejectAfter = rejectedAllocation;
            return 0;
        }
        Open = false;
        return 1;
    }

    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                              abi::ModuleError*) noexcept {
        ++Aborts;
        Open = true;
        return 1;
    }

    static inline int Prepares = 0, Aborts = 0, RejectAfter = -1;
    static inline bool RejectAll = false;
    static inline bool Open = true;
};

void TestWorldQuiescePreparationAllocationFailure() {
    using First = QuiescePreparationAllocationProbe<0>;
    using Second = QuiescePreparationAllocationProbe<1>;
    // Neither constructing nor forwarding the rejection may depend on a heap.
    // Optional EventLog detail may fail, while the same transaction rolls back.
    for (const int rejectedAllocation : {0}) {
        First::Prepares = First::Aborts = Second::Prepares = Second::Aborts = 0;
        First::RejectAfter = -1;
        Second::RejectAfter = rejectedAllocation;
        Second::RejectAll = true;
        First::Open = Second::Open = true;
        EventLog events;
        ResourceManager resources(events);
        auto resourceHost = resources.CreateResourceHostApi(Owner());
        Require(resourceHost.IsSuccess(), "Could not create the participant's resource Host API");
        WorldManager worlds(events);
        const auto attach = [&]<class T>(TypeId type) {
            const auto raw = abi::MakeHostInjectedControlDescriptor<T>(
                type, {"QuiesceAllocation", 17}, 0x7713u);
            ControlDescriptorSnapshot descriptor{
                .Type = raw.Type, .Name = "QuiesceAllocation", .Construction = raw.Construction,
                .Size = raw.Size, .Alignment = raw.Alignment, .ContractHash = raw.ContractHash,
                .Construct = raw.Construct, .ConstructWithHost = raw.ConstructWithHost,
                .Destroy = raw.Destroy, .BindControl = raw.BindControl, .RestoreState = raw.RestoreState};
            descriptor.PrepareQuiesce = raw.PrepareQuiesce;
            descriptor.CommitQuiesce = raw.CommitQuiesce;
            descriptor.AbortQuiesce = raw.AbortQuiesce;
            descriptor.Scope = abi::ObjectScope::Static;
            auto attached = worlds.AttachStaticControl(
                {Owner(), resourceHost.Value().Api, descriptor, std::make_shared<int>(1)});
            Require(attached.IsSuccess(), attached.IsSuccess() ? "unreachable" :
                "Could not attach the valid quiescence allocation participant: " +
                    std::string(attached.GetError().Code()) + ": " + std::string(attached.GetError().Message()));
        };
        constexpr auto a = MakeTypeId("test.quiesce.allocation.first");
        constexpr auto b = MakeTypeId("test.quiesce.allocation.second");
        attach.template operator()<First>(std::min(a, b));
        attach.template operator()<Second>(std::max(a, b));

        bool allocationFailed = false;
        std::optional<Result<WorldQuiesceTransaction>> rejected;
        try {
            rejected.emplace(worlds.PrepareInstanceQuiescence(Owner()));
        } catch (const std::bad_alloc&) {
            allocationFailed = true;
        }
        async_stop_allocation_probe::Reject = false;
        async_stop_allocation_probe::RejectAfter = -1;
        Second::RejectAll = false;
        Require(!allocationFailed && rejected && !*rejected &&
                    rejected->GetError().Code() == "test.quiesce.preparation.rejected.with.long.diagnostic.code" &&
                    First::Prepares == 1 && Second::Prepares == 1,
                "The fixed rejection did not return after the first valid Prepare under OOM");
        Require(First::Open && First::Aborts == 1 && Second::Open && Second::Aborts == 0,
                "Diagnostic allocation failure stranded a prepared participant without Abort");

        Second::RejectAfter = -1;
        auto retry = worlds.PrepareInstanceQuiescence(Owner());
        Require(retry.IsSuccess() && First::Prepares == 2 && Second::Prepares == 2,
                "Diagnostic failure left an unreachable transaction blocking the same owner");
        Require(worlds.AbortInstanceQuiescence(retry.Value()).IsSuccess() &&
                    First::Open && Second::Open && First::Aborts == 2 && Second::Aborts == 1,
                "Recovered preparation did not Abort each accepted participant exactly once");
    }
}

void TestSchedulerRetirementAllocationFailure(Executor& executor) {
    EventLog events;
    Scheduler scheduler(executor, events);
    auto boundaryReady = std::make_shared<std::atomic<bool>>(true);
    Require(scheduler.SetEpochBoundaryHandler(SchedulerEpochBoundaryHandler{
        boundaryReady.get(), [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void* context) noexcept {
            return static_cast<std::atomic<bool>*>(context)->load(std::memory_order_acquire);
        }}).IsSuccess(), "Retirement allocation fixture could not bind its boundary.");
    std::weak_ptr<const void> retiredPin;
    std::weak_ptr<const void> replacementPin;
    const auto queue = [&](std::shared_ptr<const RuntimePlanSnapshot> plan) {
        auto ticket = scheduler.SubmitPlan(std::move(plan));
        Require(ticket.IsSuccess(), "Retirement allocation fixture could not submit a plan.");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        auto status = scheduler.QueryBuild(ticket.Value());
        while (status.State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
            status = scheduler.QueryBuild(ticket.Value());
        }
        Require(status.State == ExecutionBuildState::Ready && scheduler.QueuePublication(ticket.Value()).IsSuccess(),
            "Retirement allocation fixture could not queue a ready plan.");
    };
    const auto build = [&](std::uint64_t generation) {
        auto fixture = MakeAsyncPlanFixture(generation);
        fixture.Revision = PlanUnitRevision{generation};
        fixture.Commands.SourceRevision = generation;
        fixture.Publication.AsyncTriggers.clear();
        fixture.Commands.CheckPoints.clear();
        fixture.Commands.Placements.clear();
        fixture.Commands.Nodes.resize(1);
        fixture.Commands.Nodes.front().Command.Instance = boundaryReady;
        fixture.Commands.Nodes.front().Command.Invoke = [](void* context, CommandRunContext&) noexcept {
            static_cast<std::atomic<bool>*>(context)->store(true, std::memory_order_release);
            return CommandResult::Success();
        };
        if (generation == 7) retiredPin = fixture.Lifetime;
        if (generation == 8) replacementPin = fixture.Lifetime;
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(), "Retirement allocation fixture unit did not build.");
        return BuildAsyncPlan(unit.Value(), generation);
    };
    {
        auto plan = build(7);
        Require(plan.IsSuccess(), "Retirement allocation fixture plan did not build.");
        queue(plan.Value());
        Require(scheduler.Run(1).IsSuccess(), "Retirement allocation fixture did not publish its first plan.");
        auto replacement = build(8);
        Require(replacement.IsSuccess(), "Retirement allocation fixture replacement did not build.");
        queue(replacement.Value());
        // An existing execution runs one Epoch before the queued swap. The
        // end-of-Epoch finalization retains its old execution for our pump.
        const auto previousRevision = scheduler.PublicationRevision();
        Require(scheduler.Run(1).IsSuccess() && scheduler.PublicationRevision() == previousRevision + 1,
            "Retirement allocation fixture did not replace its plan.");
    }
    Require(!retiredPin.expired(), "Retirement allocation fixture lost the deferred execution owner.");
    const auto revision = scheduler.PublicationRevision();
    std::size_t attempts = 0;
    {
        RejectHeapAllocations reject;
        scheduler.PumpAsyncRetirements();
        attempts = reject.Attempts();
    }
    Require(attempts == 1 && !retiredPin.expired() && scheduler.PublicationRevision() == revision,
        "Failed retirement gathering must preserve the original owner and publication identity.");
    scheduler.DrainRetiredPublications();
    Require(retiredPin.expired() && !scheduler.HasAsyncRetirementBlocker(),
        "Retirement did not recover after temporary allocation failure.");
    Require(scheduler.DiagnosticSnapshot().Complete,
        "Retirement allocation fixture did not retain its normal diagnostic history.");
    {
        auto plan = build(9);
        Require(plan.IsSuccess(), "Retirement diagnostic fixture plan did not build.");
        queue(plan.Value());
        Require(scheduler.Run(1).IsSuccess(), "Retirement diagnostic fixture did not replace its plan.");
    }
    Require(!replacementPin.expired(), "Retirement diagnostic fixture lost its deferred owner.");
    const auto diagnosticRevision = scheduler.PublicationRevision();
    {
        RejectHeapAllocations reject;
        scheduler.DrainRetiredPublications();
        attempts = reject.Attempts();
    }
    Require(attempts >= 2 && replacementPin.expired() &&
                scheduler.PublicationRevision() == diagnosticRevision &&
                !scheduler.HasAsyncRetirementBlocker() && !scheduler.DiagnosticSnapshot().Complete,
        "Optional retirement diagnostic allocation failure interrupted cleanup or lost its incomplete marker.");
    auto resumed = scheduler.Run(1);
    Require(resumed && resumed.Value().Executed == 1 && resumed.Value().Failed == 0,
        "Retirement diagnostic failure damaged the active execution.");
    Require(scheduler.ClearEpochBoundaryHandler(boundaryReady.get()).IsSuccess(),
        "Retirement allocation fixture could not clear its boundary.");
}

void TestHostRetirementIdentityAndUnjoinedChild(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture(7, true);
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "unjoined-child plan unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "unjoined-child plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess(), "unjoined-child plan did not partition");
    auto compiled = executor.Compile(partitions.Value()[0]);
    Require(compiled.IsSuccess(), "unjoined-child plan did not compile");
    ActiveExecutionSet execution;
    execution.PlanGeneration = 7;
    execution.Partitions.push_back(compiled.Value());
    const auto report = executor.Execute(execution, ScopeExecutionSnapshot{});
    Require(
        report.Failed == 1 && !report.Issues.empty() &&
            report.Issues.front().Result.Code() == "async.task_group_unjoined" &&
            fixture.Probe->ChildRuns.load(std::memory_order_relaxed) <= 1,
        "a Command silently left a module-private child TaskGroup running: " +
            (report.Issues.empty() ? std::string{"no issue"}
                                   : std::string(report.Issues.front().Result.Code())));
    Require(compiled.Value()->TaskGroups()->Snapshot().Groups.empty(),
            "unjoined child cleanup left a live Host TaskGroup record");

    auto lifetime = std::make_shared<int>(27);
    AsyncTaskGroupRuntime arena(71);
    auto oldRequest = TaskGroupRequest(lifetime, {}, World());
    oldRequest.ExecutionSet = 11;
    oldRequest.PlanGeneration = 1;
    oldRequest.Partition = 1;
    auto old = arena.BeginTaskGroup(std::move(oldRequest));
    auto newRequest = TaskGroupRequest(lifetime, {}, World(2, 1));
    newRequest.ExecutionSet = 12;
    newRequest.PlanGeneration = 2;
    newRequest.Partition = 2;
    auto newer = arena.BeginTaskGroup(std::move(newRequest));
    Require(old && newer, "shared WorkerArena identity probes did not begin");
    const auto oldRetired = arena.PumpRetirement(
        Owner(), World(), static_cast<std::size_t>(-1), 11, 1, 1);
    Require(oldRetired.WorkReaped == 1 &&
                !arena.Query(old.Value()).IsSuccess() &&
                arena.Query(newer.Value()).IsSuccess(),
            "an unrelated World or generation blocked old execution retirement");
    Require(arena.PumpRetirement(
                Owner(), World(2, 1), static_cast<std::size_t>(-1), 12, 2, 2)
                    .WorkReaped == 1,
            "new execution identity did not retire independently");
}

void TestAsyncRetirementIdentityIsolation() {
    AsyncExecutionRuntime runtime(73);
    auto lifetime = std::make_shared<int>(33);
    constexpr std::uint64_t OldExecution = 101;
    constexpr std::uint64_t NewExecution = 202;
    constexpr std::uint64_t OldPlan = 11;
    constexpr std::uint64_t NewPlan = 22;
    constexpr std::uint64_t Partition = 7;

    auto oldWork = WorkRequest(lifetime);
    oldWork.ExecutionSet = OldExecution;
    oldWork.PlanGeneration = OldPlan;
    oldWork.Partition = Partition;
    auto newWork = WorkRequest(lifetime);
    newWork.ExecutionSet = NewExecution;
    newWork.PlanGeneration = NewPlan;
    newWork.Partition = Partition;
    auto oldToken = runtime.BeginWork(std::move(oldWork));
    auto newToken = runtime.BeginWork(std::move(newWork));
    Require(oldToken && newToken && runtime.StartWork(oldToken.Value()) &&
                runtime.StartWork(newToken.Value()) &&
                runtime.SignalCompletion(oldToken.Value(), 1) &&
                runtime.SignalCompletion(newToken.Value(), 1) &&
                runtime.DrainCompletions(2).Completed == 2,
            "shared-partition Work identity probes did not complete");

    auto oldLocal = runtime.BindLocalState(AsyncLocalStateBinding{
        Owner(),
        World(),
        LogicalCommandId{400, 1, 1},
        MakeTypeId("test.async.old.local"),
        1,
        1,
        lifetime,
        OldExecution,
        OldPlan,
        Partition,
    });
    auto newLocal = runtime.BindLocalState(AsyncLocalStateBinding{
        Owner(),
        World(),
        LogicalCommandId{400, 2, 1},
        MakeTypeId("test.async.new.local"),
        2,
        1,
        lifetime,
        NewExecution,
        NewPlan,
        Partition,
    });
    Require(oldLocal && newLocal,
            "shared-partition LocalState identity probes did not bind");

    auto oldBinding = TriggerBinding(lifetime);
    oldBinding.Trigger = MakeTypeId("test.async.old.trigger");
    oldBinding.ExecutionSet = OldExecution;
    oldBinding.Partition = Partition;
    auto newBinding = TriggerBinding(lifetime);
    newBinding.Trigger = MakeTypeId("test.async.new.trigger");
    newBinding.ExecutionSet = NewExecution;
    newBinding.Partition = Partition;
    auto oldHandle = runtime.RegisterTriggerBinding(std::move(oldBinding));
    auto newHandle = runtime.RegisterTriggerBinding(std::move(newBinding));
    Require(oldHandle && newHandle, "shared-partition Trigger probes did not bind");
    auto oldArm = ArmRequest(Owner(), World(), 1);
    oldArm.ExecutionSet = OldExecution;
    oldArm.PlanGeneration = OldPlan;
    oldArm.Partition = Partition;
    auto newArm = ArmRequest(Owner(), World(), 1);
    newArm.ExecutionSet = NewExecution;
    newArm.PlanGeneration = NewPlan;
    newArm.Partition = Partition;
    Require(runtime.ArmTrigger(oldHandle.Value(), std::move(oldArm)) &&
                runtime.ArmTrigger(newHandle.Value(), std::move(newArm)),
            "shared-partition Trigger identity probes did not arm");

    Require(runtime.HasRetirementBlocker(
                Owner(),
                World(),
                OldExecution,
                OldPlan,
                Partition) &&
                runtime.HasRetirementBlocker(
                    Owner(),
                    World(),
                    NewExecution,
                    NewPlan,
                    Partition),
            "execution-scoped retirement blocker probes were not visible");
    const auto oldRetired = runtime.PumpRetirement(
        Owner(),
        World(),
        static_cast<std::size_t>(-1),
        true,
        OldExecution,
        OldPlan,
        Partition);
    Require(oldRetired.WorkReaped == 2 && oldRetired.TriggersReleased == 1 &&
                oldRetired.LocalStatesReleased == 1 &&
                !runtime.HasRetirementBlocker(
                    Owner(), World(), OldExecution, OldPlan, Partition) &&
                runtime.QueryWork(newToken.Value()).IsSuccess() &&
                runtime.ObserveLocalState(
                    newLocal.Value(),
                    Owner(),
                    World(),
                    LogicalCommandId{400, 2, 1})
                    .IsSuccess() &&
                runtime.QueryTrigger(newHandle.Value()).IsSuccess() &&
                runtime.QueryTrigger(newHandle.Value()).Value().State ==
                    AsyncTriggerState::Armed,
            "old execution retirement crossed a shared partition identity");

    static_cast<void>(runtime.CancelWork(
        newToken.Value(), AsyncCancelReason::Stop));
    static_cast<void>(runtime.PumpRetirement(
        Owner(), World(), static_cast<std::size_t>(-1), true,
        NewExecution, NewPlan, Partition));
}

struct NonCooperativeTask final {
    std::atomic<bool>* Started = nullptr;
    std::atomic<bool>* Release = nullptr;
    std::atomic<bool>* Returned = nullptr;
};

bool RunNonCooperativeTask(
    void* storage, const AsyncTaskContext&) noexcept {
    auto& task = *static_cast<NonCooperativeTask*>(storage);
    task.Started->store(true, std::memory_order_release);
    while (!task.Release->load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    if (task.Returned != nullptr) {
        task.Returned->store(true, std::memory_order_release);
    }
    return true;
}

void TestSharedAdmissionLedgerGenerationIsolationAndBackpressure() {
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntimeConfig workerConfig;
    workerConfig.WorkerConcurrency = 4;
    workerConfig.MaxBudgetBytes = 4096;
    AsyncTaskGroupRuntime workers(80'001, workerConfig, admission);
    const auto scope = AsyncScopeIdentity::World(World(8, 2));
    const auto firstOwner = Owner(8, 1, 101);
    const auto secondOwner = Owner(8, 2, 102);
    const auto firstGrant = Grant(
        AllAsyncHostFeatures, scope, firstOwner, 1, 1, 138, 2);
    const auto secondGrant = Grant(
        AllAsyncHostFeatures, scope, secondOwner, 2, 3, 512, 16);
    auto lifetime = std::make_shared<int>(80);

    const auto groupRequest = [&](ModuleGenerationOwner owner,
                                  const AsyncRuntimeGrant& grant,
                                  std::uint64_t executionSet) {
        AsyncTaskGroupRequest request;
        request.Owner = owner;
        request.World = scope;
        request.ParentCommand = LogicalCommandId{800, 1, 1};
        request.ParentAccess.push_back(AsyncAccessPartition{
            TaskAccessKey(), CommandAccessMode::Write, 0, 100});
        request.BudgetBytes = 4;
        request.CodeLifetime = lifetime;
        request.ExecutionSet = executionSet;
        request.PlanGeneration = executionSet;
        request.Partition = 1;
        request.OriginEpoch = 1;
        request.Grant = grant;
        return request;
    };
    auto firstGroup = workers.BeginTaskGroup(
        groupRequest(firstOwner, firstGrant, 11));
    auto secondGroup = workers.BeginTaskGroup(
        groupRequest(secondOwner, secondGrant, 12));
    Require(firstGroup && secondGroup,
            "two generations could not reserve the shared WorkerArena");

    std::atomic<bool> firstStarted{false};
    std::atomic<bool> firstRelease{false};
    std::atomic<bool> secondStarted{false};
    std::atomic<bool> secondRelease{false};
    const auto blockingTask = [](std::atomic<bool>& started,
                                 std::atomic<bool>& release,
                                 std::size_t bytes) {
        AsyncTaskRequest request;
        request.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&started, &release});
        request.Invoke = &RunNonCooperativeTask;
        request.Access.push_back(AsyncAccessPartition{
            TaskAccessKey(), CommandAccessMode::Write, 0, 10});
        request.BudgetBytes = bytes;
        return request;
    };
    Require(workers.Submit(
                firstGroup.Value(),
                blockingTask(firstStarted, firstRelease, 4)).IsSuccess(),
            "first generation task was not admitted");
    Require(workers.Submit(
                secondGroup.Value(),
                blockingTask(secondStarted, secondRelease, 4)).IsSuccess(),
            "second generation was charged against the first generation");

    std::atomic<std::size_t> concurrencyRuns{0};
    auto concurrencyProbe = CounterTaskRequest(concurrencyRuns, 20, 21);
    concurrencyProbe.BudgetBytes = 1;
    RequireError(
        workers.Submit(firstGroup.Value(), std::move(concurrencyProbe)),
        "async.admission_concurrency_exhausted");

    std::atomic<std::size_t> workRuns{0};
    auto workProbe = CounterTaskRequest(workRuns, 20, 21);
    workProbe.BudgetBytes = 3;
    RequireError(
        workers.Submit(firstGroup.Value(), std::move(workProbe)),
        "async.admission_work_budget_exhausted");

    auto nested = TaskGroupRequest(lifetime, firstGroup.Value());
    RequireError(
        workers.BeginTaskGroup(std::move(nested)),
        "async.admission_nesting_exhausted");

    const auto taskSnapshot = workers.Snapshot();
    const auto hasBackpressure = [&](AsyncAdmissionResource resource,
                                     std::uint64_t limit,
                                     std::uint64_t observed,
                                     std::uint64_t requested) {
        return std::any_of(
            taskSnapshot.Diagnostics.begin(),
            taskSnapshot.Diagnostics.end(),
            [&](const auto& diagnostic) {
                return diagnostic.Kind == AsyncTaskDiagnosticKind::Backpressure &&
                    diagnostic.Admission.Owner == firstOwner &&
                    diagnostic.Admission.Scope == scope &&
                    diagnostic.Admission.Resource == resource &&
                    diagnostic.Admission.Limit == limit &&
                    diagnostic.Admission.Observed == observed &&
                    diagnostic.Admission.Requested == requested &&
                    diagnostic.Admission.PlanFingerprint ==
                        firstGrant.PlanFingerprint;
            });
    };
    Require(
        hasBackpressure(AsyncAdmissionResource::Concurrency, 1, 1, 1) &&
            hasBackpressure(
                AsyncAdmissionResource::WorkBytes, 138,
                AsyncHostTaskGroupBaseChargeBytes + 4 +
                    AsyncHostTaskBaseChargeBytes + 4,
                AsyncHostTaskBaseChargeBytes + 3) &&
            hasBackpressure(AsyncAdmissionResource::Nesting, 1, 1, 1),
        "TaskGroup backpressure omitted generation, scope, or usage evidence");

    const auto activeUsage = admission->Snapshot();
    const auto hasUsage = [&](ModuleGenerationOwner owner,
                              std::uint64_t workBytes,
                              std::uint32_t tasks) {
        return std::any_of(
            activeUsage.begin(), activeUsage.end(), [&](const auto& usage) {
                return usage.Owner == owner && usage.Scope == scope &&
                    usage.WorkBytes == workBytes &&
                    usage.ConcurrentTasks == tasks;
            });
    };
    const auto activeTaskBytes = AsyncHostTaskGroupBaseChargeBytes + 4 +
        AsyncHostTaskBaseChargeBytes + 4;
    Require(hasUsage(firstOwner, activeTaskBytes, 1) &&
                hasUsage(secondOwner, activeTaskBytes, 1),
            "shared admission usage was not isolated by generation");

    firstRelease.store(true, std::memory_order_release);
    secondRelease.store(true, std::memory_order_release);
    Require(workers.Join(firstGroup.Value(), 1'000'000'000) &&
                workers.Join(secondGroup.Value(), 1'000'000'000) &&
                workers.ReleaseTaskGroup(firstGroup.Value()) &&
                workers.ReleaseTaskGroup(secondGroup.Value()),
            "shared WorkerArena test did not release TaskGroup reservations");
    Require(admission->Snapshot().empty(),
            "TaskGroup Release returned before grant capacity was released");

    AsyncExecutionRuntime firstRuntime(80'011, {}, {}, admission);
    AsyncExecutionRuntime secondRuntime(80'012, {}, {}, admission);
    const auto beginWork = [&](AsyncExecutionRuntime& runtime,
                               ModuleGenerationOwner owner,
                               const AsyncRuntimeGrant& grant,
                               std::uint64_t sequence) {
        auto request = WorkRequest(
            lifetime, owner, scope.AsLegacyWorld(), sequence, 4);
        request.ExecutionSet = owner.CodeGeneration;
        request.PlanGeneration = owner.CodeGeneration;
        request.Partition = 1;
        request.ParentCommand = LogicalCommandId{800, 2, 1};
        request.Grant = grant;
        auto work = runtime.BeginWork(std::move(request));
        Require(work && runtime.StartWork(work.Value()),
                "grant-bound WorkToken did not start");
        return work.Value();
    };
    const auto firstWork = beginWork(
        firstRuntime, firstOwner, firstGrant, 1);
    const auto competingWork = beginWork(
        firstRuntime, firstOwner, firstGrant, 2);
    const auto secondWork = beginWork(
        secondRuntime, secondOwner, secondGrant, 1);
    auto firstResult = firstRuntime.ReserveCompletion(
        firstWork, 1, MakeTypeId("test.async.ledger.result"), 1, 2);
    Require(firstResult.IsSuccess(),
            "first generation result reservation failed");
    RequireError(
        firstRuntime.ReserveCompletion(
            competingWork, 2, MakeTypeId("test.async.ledger.result"), 1, 1),
        "async.admission_result_budget_exhausted");
    auto secondResult = secondRuntime.ReserveCompletion(
        secondWork, 1, MakeTypeId("test.async.ledger.result"), 1, 16);
    Require(secondResult.IsSuccess(),
            "ResultBudgetBytes was coupled to the WorkToken declared payload");
    const auto runtimeSnapshot = firstRuntime.Snapshot();
    const auto resultDiagnostic = std::find_if(
        runtimeSnapshot.Diagnostics.begin(),
        runtimeSnapshot.Diagnostics.end(),
        [&](const auto& diagnostic) {
            return diagnostic.Kind == AsyncDiagnosticKind::Backpressure &&
                diagnostic.Admission.Owner == firstOwner &&
                diagnostic.Admission.Scope == scope &&
                diagnostic.Admission.Resource ==
                    AsyncAdmissionResource::ResultBytes &&
                diagnostic.Admission.Limit == 2 &&
                diagnostic.Admission.Observed == 2 &&
                diagnostic.Admission.Requested == 1;
        });
    Require(resultDiagnostic != runtimeSnapshot.Diagnostics.end(),
            "result backpressure omitted owner, scope, or byte usage");

    Require(firstRuntime.AbortCompletion(std::move(firstResult).Value()) &&
                secondRuntime.AbortCompletion(std::move(secondResult).Value()),
            "result reservations did not Abort cleanly");
    Require(firstRuntime.CancelWork(firstWork, AsyncCancelReason::Stop) &&
                firstRuntime.CancelWork(competingWork, AsyncCancelReason::Stop) &&
                secondRuntime.CancelWork(secondWork, AsyncCancelReason::Stop),
            "grant-bound WorkToken cleanup failed");
    static_cast<void>(firstRuntime.PumpRetirement(firstOwner, scope));
    static_cast<void>(secondRuntime.PumpRetirement(secondOwner, scope));
    Require(admission->Snapshot().empty(),
            "terminal async records retained shared grant reservations");
}

void TestHostAsyncBaseChargesAndOverflow() {
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    const auto owner = Owner(81, 2, 301);
    const auto scope = AsyncScopeIdentity::World(World(81, 4));
    const auto totalCharge = AsyncHostWorkTokenBaseChargeBytes +
        AsyncHostLocalStateBaseChargeBytes +
        AsyncHostTaskGroupBaseChargeBytes + AsyncHostTaskBaseChargeBytes;
    const auto grant = Grant(
        AllAsyncHostFeatures, scope, owner, 1, 2, totalCharge, 32);
    auto lifetime = std::make_shared<int>(81);

    AsyncRuntimeConfig workConfig;
    workConfig.MaxBudgetBytes = totalCharge;
    AsyncExecutionRuntime workRuntime(81'001, workConfig, {}, admission);
    AsyncRuntimeConfig localConfig = workConfig;
    localConfig.MaxLocalStates = 1;
    AsyncExecutionRuntime localRuntime(81'002, localConfig, {}, admission);

    auto workRequest = WorkRequest(
        lifetime, owner, scope.AsLegacyWorld(), 1, 0);
    workRequest.ExecutionSet = 301;
    workRequest.PlanGeneration = 301;
    workRequest.Partition = 1;
    workRequest.ParentCommand = LogicalCommandId{810, 1, 1};
    workRequest.Grant = grant;
    auto work = workRuntime.BeginWork(std::move(workRequest));
    Require(work && workRuntime.StartWork(work.Value()),
            "zero-payload WorkToken did not consume its Host base charge");

    AsyncLocalStateBinding localRequest;
    localRequest.Owner = owner;
    localRequest.World = scope;
    localRequest.Command = LogicalCommandId{810, 2, 1};
    localRequest.StateType = MakeTypeId("test.async.base.local");
    localRequest.CodeLifetime = lifetime;
    localRequest.ExecutionSet = 301;
    localRequest.PlanGeneration = 301;
    localRequest.Partition = 2;
    localRequest.Grant = grant;
    auto local = localRuntime.BindLocalState(localRequest);
    Require(local.IsSuccess(),
            "zero-payload LocalState did not consume its Host base charge");
    const auto usageBeforeLocalCapacityFailure = admission->Snapshot();
    localRequest.StateType = MakeTypeId("test.async.base.local.overflow");
    RequireError(
        localRuntime.BindLocalState(localRequest),
        "async.local_state_capacity_exhausted");
    const auto usageAfterLocalCapacityFailure = admission->Snapshot();
    Require(usageBeforeLocalCapacityFailure.size() == 1 &&
                usageAfterLocalCapacityFailure.size() == 1 &&
                usageBeforeLocalCapacityFailure[0].WorkBytes ==
                    usageAfterLocalCapacityFailure[0].WorkBytes &&
                usageBeforeLocalCapacityFailure[0].ActiveReservations ==
                    usageAfterLocalCapacityFailure[0].ActiveReservations,
            "local registry failure leaked a shared admission reservation");

    AsyncTaskGroupRuntimeConfig workerConfig;
    workerConfig.WorkerConcurrency = 1;
    workerConfig.MaxBudgetBytes = totalCharge;
    AsyncTaskGroupRuntime workers(81'003, workerConfig, admission);
    AsyncTaskGroupRequest groupRequest;
    groupRequest.Owner = owner;
    groupRequest.World = scope;
    groupRequest.ParentCommand = LogicalCommandId{810, 3, 1};
    groupRequest.ParentAccess.push_back(AsyncAccessPartition{
        TaskAccessKey(), CommandAccessMode::Write, 0, 10});
    groupRequest.CodeLifetime = lifetime;
    groupRequest.ExecutionSet = 301;
    groupRequest.PlanGeneration = 301;
    groupRequest.Partition = 3;
    groupRequest.OriginEpoch = 1;
    groupRequest.Grant = grant;
    auto group = workers.BeginTaskGroup(std::move(groupRequest));
    Require(group.IsSuccess(),
            "zero-payload TaskGroup did not consume its Host base charge");

    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    AsyncTaskRequest task;
    task.Instance = std::make_shared<NonCooperativeTask>(
        NonCooperativeTask{&started, &release});
    task.Invoke = &RunNonCooperativeTask;
    task.Access.push_back(AsyncAccessPartition{
        TaskAccessKey(), CommandAccessMode::Write, 0, 10});
    auto submitted = workers.Submit(group.Value(), std::move(task));
    Require(submitted.IsSuccess(),
            "zero-payload Task did not consume its Host base charge");
    for (std::size_t attempt = 0;
         attempt < 100'000 && !started.load(std::memory_order_acquire);
         ++attempt) {
        std::this_thread::yield();
    }
    Require(started.load(std::memory_order_acquire),
            "base-charge Task did not start");

    const auto usage = admission->Snapshot();
    Require(usage.size() == 1 && usage[0].Owner == owner &&
                usage[0].Scope == scope &&
                usage[0].WorkBytes == totalCharge &&
                usage[0].ConcurrentTasks == 1 &&
                workRuntime.Snapshot().BudgetBytes ==
                    AsyncHostWorkTokenBaseChargeBytes &&
                localRuntime.Snapshot().BudgetBytes ==
                    AsyncHostLocalStateBaseChargeBytes &&
                workers.Snapshot().BudgetBytes ==
                    AsyncHostTaskGroupBaseChargeBytes +
                        AsyncHostTaskBaseChargeBytes,
            "Host base charges were not shared across runtimes and WorkerArena");

    auto overBudget = WorkRequest(
        lifetime, owner, scope.AsLegacyWorld(), 2, 0);
    overBudget.ExecutionSet = 301;
    overBudget.PlanGeneration = 301;
    overBudget.Partition = 1;
    overBudget.ParentCommand = LogicalCommandId{810, 1, 1};
    overBudget.Grant = grant;
    RequireError(
        workRuntime.BeginWork(std::move(overBudget)),
        "async.admission_work_budget_exhausted");
    const auto backpressure = workRuntime.Snapshot().Diagnostics.back().Admission;
    Require(backpressure.Owner == owner && backpressure.Scope == scope &&
                backpressure.Resource == AsyncAdmissionResource::WorkBytes &&
                backpressure.Limit == totalCharge &&
                backpressure.Observed == totalCharge &&
                backpressure.Requested == AsyncHostWorkTokenBaseChargeBytes &&
                backpressure.PlanFingerprint == grant.PlanFingerprint,
            "base-charge backpressure omitted actual charged byte evidence");

    auto overflow = WorkRequest(
        lifetime, owner, scope.AsLegacyWorld(), 3,
        std::numeric_limits<std::size_t>::max());
    overflow.ExecutionSet = 301;
    overflow.PlanGeneration = 301;
    overflow.Partition = 1;
    overflow.ParentCommand = LogicalCommandId{810, 1, 1};
    overflow.Grant = grant;
    RequireError(
        workRuntime.BeginWork(std::move(overflow)),
        "async.work_charge_overflow");
    Require(admission->Snapshot()[0].WorkBytes == totalCharge,
            "base-charge overflow changed shared admission usage");

    release.store(true, std::memory_order_release);
    Require(workers.Join(group.Value(), 1'000'000'000) &&
                workers.ReleaseTaskGroup(group.Value()) &&
                localRuntime.ReleaseLocalState(local.Value()) &&
                workRuntime.CancelWork(work.Value(), AsyncCancelReason::Stop) &&
                workRuntime.ReapWork(work.Value()),
            "base-charge records did not release cleanly");
    Require(admission->Snapshot().empty() &&
                workRuntime.Snapshot().BudgetBytes == 0 &&
                localRuntime.Snapshot().BudgetBytes == 0 &&
                workers.Snapshot().BudgetBytes == 0,
            "base-charge release retained shared or local usage");
}

void TestAsyncAdmissionLedgerFailuresAreStateFree() {
    AsyncAdmissionLedger ledger(1);
    const auto firstOwner = Owner(91, 1, 401);
    const auto firstScope = AsyncScopeIdentity::Static(91, 1);
    const auto firstGrant = Grant(
        AllAsyncHostFeatures, firstScope, firstOwner, 1, 1, 10, 10);

    AsyncAdmissionBackpressure overLimitEvidence;
    RequireError(
        ledger.Reserve(
            firstOwner, firstGrant, AsyncAdmissionResource::WorkBytes, 11,
            &overLimitEvidence),
        "async.admission_work_budget_exhausted");
    Require(ledger.Snapshot().empty() &&
                overLimitEvidence.Owner == firstOwner &&
                overLimitEvidence.Scope == firstScope &&
                overLimitEvidence.Resource ==
                    AsyncAdmissionResource::WorkBytes &&
                overLimitEvidence.Limit == 10 &&
                overLimitEvidence.Observed == 0 &&
                overLimitEvidence.Requested == 11 &&
                overLimitEvidence.PlanFingerprint ==
                    firstGrant.PlanFingerprint,
            "first over-limit admission retained state or lost evidence");
    RequireError(
        ledger.Reserve(
            firstOwner, firstGrant, AsyncAdmissionResource::Nesting, 1),
        "async.admission_resource_invalid");
    RequireError(
        ledger.Reserve(
            firstOwner, firstGrant, AsyncAdmissionResource::WorkBytes, 0),
        "async.admission_amount_invalid");
    Require(ledger.Snapshot().empty(),
            "invalid resource or amount created a ledger entry");

    async_admission_ledger_test::FailNextEntryAllocation();
    RequireError(
        ledger.Reserve(
            firstOwner, firstGrant, AsyncAdmissionResource::WorkBytes, 1),
        "async.admission_ledger_allocation_failed");
    Require(ledger.Snapshot().empty(),
            "entry allocation failure changed the ledger snapshot");

    const auto secondOwner = Owner(92, 1, 402);
    const auto secondScope = AsyncScopeIdentity::World(World(92, 1));
    const auto secondGrant = Grant(
        AllAsyncHostFeatures, secondScope, secondOwner, 1, 1, 20, 20);
    auto reserved = ledger.Reserve(
        secondOwner, secondGrant, AsyncAdmissionResource::WorkBytes, 5);
    Require(reserved.IsSuccess(),
            "failed first admission exhausted MaximumGrants capacity");
    const auto baseline = ledger.Snapshot();
    Require(baseline.size() == 1 && baseline[0].Owner == secondOwner &&
                baseline[0].WorkBytes == 5 &&
                baseline[0].ActiveReservations == 1,
            "valid admission snapshot did not record charged usage");

    auto conflictGrant = secondGrant;
    ++conflictGrant.WorkBudgetBytes;
    conflictGrant.PlanFingerprint =
        ComputeAsyncRuntimePlanFingerprint(secondOwner, conflictGrant);
    RequireError(
        ledger.Reserve(
            secondOwner, conflictGrant,
            AsyncAdmissionResource::WorkBytes, 1),
        "async.admission_grant_conflict");
    const auto thirdOwner = Owner(93, 1, 403);
    const auto thirdScope = AsyncScopeIdentity::Core(93, 1);
    const auto thirdGrant = Grant(
        AllAsyncHostFeatures, thirdScope, thirdOwner, 1, 1, 20, 20);
    RequireError(
        ledger.Reserve(
            thirdOwner, thirdGrant, AsyncAdmissionResource::WorkBytes, 1),
        "async.admission_grant_capacity_exhausted");
    const auto afterFailures = ledger.Snapshot();
    Require(afterFailures.size() == 1 &&
                afterFailures[0].Owner == baseline[0].Owner &&
                afterFailures[0].Scope == baseline[0].Scope &&
                afterFailures[0].WorkBytes == baseline[0].WorkBytes &&
                afterFailures[0].ActiveReservations ==
                    baseline[0].ActiveReservations,
            "grant conflict or capacity failure changed existing usage");

    std::move(reserved).Value().Reset();
    Require(ledger.Snapshot().empty(),
            "successful reservation did not remove its empty grant entry");
}

void TestSeparateExecutionPermitAccounting() {
    AsyncAdmissionLedger ledger;
    const auto owner = Owner(94, 1, 404);
    const auto scope = AsyncScopeIdentity::Static(94, 1);
    auto grant = Grant(AllAsyncHostFeatures, scope, owner, 4, 4, 1024, 1024);
    grant.MaxAdmittedTasks = 4;
    grant.MaxExecutingTasks = 1;
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    auto admitted = ledger.Reserve(owner, grant, AsyncAdmissionResource::Concurrency, 4);
    Require(admitted.IsSuccess(), "execution limit incorrectly reduced admission capacity");
    auto permit = ledger.Reserve(owner, grant, AsyncAdmissionResource::Execution, 1);
    Require(permit.IsSuccess(), "first execution permit failed");
    AsyncAdmissionBackpressure blocked;
    RequireError(ledger.Reserve(owner, grant, AsyncAdmissionResource::Execution, 1, &blocked),
                 "async.execution_permit_unavailable");
    auto snapshot = ledger.Snapshot();
    Require(snapshot.size() == 1 && snapshot[0].ConcurrentTasks == 4 &&
                snapshot[0].ReservedExecutionPermits == 1 && snapshot[0].MaxExecutingTasks == 1 &&
                snapshot[0].ActiveReservations == 2 && blocked.Limit == 1 &&
                blocked.Observed == 1 && blocked.Resource == AsyncAdmissionResource::Execution,
            "permit pressure changed admission or lost execution evidence");
    auto movedPermit = std::move(permit).Value();
    movedPermit.Reset();
    snapshot = ledger.Snapshot();
    Require(snapshot.size() == 1 && snapshot[0].ConcurrentTasks == 4 &&
                snapshot[0].ReservedExecutionPermits == 0,
            "execution release also refunded admitted tasks");
    auto replacement = ledger.Reserve(owner, grant, AsyncAdmissionResource::Execution, 1);
    Require(replacement.IsSuccess(), "released execution capacity was not reusable");
    std::move(admitted).Value().Reset();
    snapshot = ledger.Snapshot();
    Require(snapshot.size() == 1 && snapshot[0].ConcurrentTasks == 0 &&
                snapshot[0].ReservedExecutionPermits == 1,
            "admission release lost an outstanding execution permit");
    const auto nextOwner = Owner(94, 2, 405);
    auto nextGrant = grant;
    nextGrant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(nextOwner, nextGrant);
    auto nextPermit = ledger.Reserve(nextOwner, nextGrant, AsyncAdmissionResource::Execution, 1);
    Require(nextPermit.IsSuccess() && ledger.Snapshot().size() == 2,
            "old-generation execution permit blocked a new generation");
    std::move(replacement).Value().Reset();
    std::move(nextPermit).Value().Reset();
    Require(ledger.Snapshot().empty(), "execution permits retained ledger records after release");
}

void TestSharedExecutionPermitScheduling() {
    const auto countTask = [](const std::shared_ptr<std::atomic<std::size_t>>& count) {
        AsyncTaskRequest task;
        task.Instance = count;
        task.Invoke = [](void* value, const AsyncTaskContext&) noexcept {
            ++*static_cast<std::atomic<std::size_t>*>(value);
            return true;
        };
        return task;
    };
    const auto until = [](auto&& predicate, const char* message) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        Require(predicate(), message);
    };
    for (unsigned outcome = 0; outcome != 7; ++outcome) {
        auto ledger = std::make_shared<AsyncAdmissionLedger>();
        AsyncTaskGroupRuntimeConfig config;
        config.WorkerConcurrency = 1;
        AsyncTaskGroupRuntime first(96001, config, ledger);
        auto second = std::make_unique<AsyncTaskGroupRuntime>(96002, config, ledger);
        auto request = TaskGroupRequest(std::make_shared<int>(1));
        request.Grant = Grant(AllAsyncHostFeatures, request.World, request.Owner, 4);
        request.Grant.MaxExecutingTasks = 1;
        request.Grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(request.Owner, request.Grant);
        auto a = first.BeginTaskGroup(request);
        auto b = second->BeginTaskGroup(request);
        Require(a && b, "shared execution test could not begin two arenas");
        struct Probe { std::atomic<bool> Started{false}, Release{false}; };
        auto probe = std::make_shared<Probe>();
        struct ReleaseOnExit { std::shared_ptr<Probe> Value; ~ReleaseOnExit() { Value->Release = true; } } guard{probe};
        AsyncTaskRequest task;
        task.Instance = probe;
        task.Invoke = [](void* value, const AsyncTaskContext&) noexcept {
            auto& probe = *static_cast<Probe*>(value);
            probe.Started = true;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!probe.Release && std::chrono::steady_clock::now() < end) std::this_thread::yield();
            return probe.Release.load();
        };
        Require(first.Submit(a.Value(), std::move(task)).IsSuccess(), "first arena task admission failed");
        until([&] { return probe->Started.load(); }, "first arena never acquired its permit");
        auto runs = std::make_shared<std::atomic<std::size_t>>(0);
        Require(second->Submit(b.Value(), countTask(runs)).IsSuccess(),
                "execution pressure incorrectly rejected task admission");
        until([&] {
            const auto usage = ledger->Snapshot();
            return usage.size() == 1 && usage[0].WaitingExecutionGroups == 1;
        }, "second arena did not subscribe while queued");
        auto queued = second->Query(b.Value());
        const auto usage = ledger->Snapshot();
        Require(queued && queued.Value().Tasks.front().State == AsyncTaskState::Queued && *runs == 0 &&
                    usage[0].ConcurrentTasks == 2 && usage[0].ReservedExecutionPermits == 1,
                "same-owner arenas exceeded the shared execution limit");
        auto independent = request;
        independent.Owner = Owner(95, 1, 406);
        independent.Grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(independent.Owner, independent.Grant);
        auto independentGroup = second->BeginTaskGroup(independent);
        Require(independentGroup.IsSuccess(), "independent owner could not begin while another grant waited");
        auto independentRuns = std::make_shared<std::atomic<std::size_t>>(0);
        Require(second->Submit(independentGroup.Value(), countTask(independentRuns)).IsSuccess(),
                "independent owner could not submit while another grant waited");
        until([&] { return independentRuns->load() == 1; }, "permit waiter blocked the only worker");
        Require(second->Join(independentGroup.Value()).IsSuccess() &&
                    second->ReleaseTaskGroup(independentGroup.Value()).IsSuccess(),
                "independent owner did not retire");
        if (outcome == 1) {
            Require(second->Cancel(b.Value()).IsSuccess(), "queued cancellation failed");
        } else if (outcome == 2) {
            auto prepared = second->PrepareQuiesce(request.Owner, request.World);
            Require(prepared && second->CommitQuiesce(prepared.Value()), "queued quiesce failed");
        } else if (outcome == 3) {
            second.reset();
        } else if (outcome == 4) {
            RequireError(second->Join(b.Value(), 1), "async.task_group_join_budget_exceeded");
        } else if (outcome >= 5) {
            auto prepared = second->PrepareQuiesce(request.Owner, request.World);
            Require(prepared.IsSuccess(), "prepare rejected existing queued work");
            if (outcome == 5) Require(second->AbortQuiesce(prepared.Value()).IsSuccess(), "abort failed");
        }
        if (outcome != 0 && outcome < 5) {
            const auto cancelled = ledger->Snapshot();
            if (cancelled.size() != 1 || cancelled[0].WaitingExecutionGroups != 0) {
                std::cerr << "cancel outcome=" << outcome << " entries=" << cancelled.size();
                for (const auto& item : cancelled) std::cerr << " waiters=" << item.WaitingExecutionGroups;
                std::cerr << '\n';
            }
            Require(cancelled.size() == 1 && cancelled[0].WaitingExecutionGroups == 0,
                    "cancel/retirement retained a permit waiter");
        }
        probe->Release = true;
        Require(first.Join(a.Value()).IsSuccess(), "first arena did not finish");
        if (second) {
            if (outcome == 0 || outcome >= 5) {
                Require(second->Join(b.Value()).IsSuccess() && *runs == 1,
                        "cross-arena release lost its queued wakeup");
            } else {
                RequireError(second->Join(b.Value()), "async.task_group_cancelled");
                Require(*runs == 0, "cancelled waiter invoked after a permit release");
            }
            Require(second->ReleaseTaskGroup(b.Value()).IsSuccess(), "second group did not retire");
        }
        Require(first.ReleaseTaskGroup(a.Value()).IsSuccess(), "first group did not retire");
        until([&] { return ledger->Snapshot().empty(); }, "shared execution ledger did not drain");
    }
}

void TestAdmissionReservationReentry() {
    AsyncAdmissionLedger ledger;
    auto grant = Grant();
    grant.MaxExecutingTasks = 1;
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(Owner(), grant);
    struct RefillWake final : AsyncAdmissionLedger::ExecutionWake {
        AsyncAdmissionLedger& Ledger;
        AsyncAdmissionReservation& Target;
        AsyncRuntimeGrant Grant;
        bool Acquired = false;
        RefillWake(AsyncAdmissionLedger& ledger, AsyncAdmissionReservation& target, AsyncRuntimeGrant grant)
            : Ledger(ledger), Target(target), Grant(grant) {}
        void Ready() noexcept override {
            auto acquired = Ledger.Reserve(Owner(), Grant, AsyncAdmissionResource::Execution, 1);
            Acquired = bool(acquired);
            if (acquired) Target = std::move(acquired).Value();
        }
    };
    for (const bool assignment : {false, true}) {
        auto held = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1);
        Require(bool(held), "reserve reentrant release permit");
        auto target = std::move(held).Value();
        auto wake = std::make_shared<RefillWake>(ledger, target, grant);
        RequireError(ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1, nullptr, wake),
            "async.execution_permit_unavailable");
        if (assignment) {
            auto incoming = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::WorkBytes, 1);
            Require(bool(incoming), "reserve move-assignment replacement");
            target = std::move(incoming).Value();
        } else target.Reset();
        const auto current = ledger.Snapshot();
        Require(wake->Acquired && target.IsValid() && current.size() == 1 &&
            current[0].ReservedExecutionPermits == 1 && current[0].WorkBytes == 0 && current[0].ActiveReservations == 1,
            "wake-installed reservation lost identity or displaced token accounting");
        target.Reset();
        Require(ledger.Snapshot().empty(), "wake-installed permit did not refund through the same holder");
    }
    struct Holder final {
        AsyncAdmissionReservation Reservation;
        bool& Destroyed;
        explicit Holder(bool& destroyed) : Destroyed(destroyed) {}
        ~Holder() { Destroyed = true; }
    };
    struct DestroyWake final : AsyncAdmissionLedger::ExecutionWake {
        std::unique_ptr<Holder>& Target;
        explicit DestroyWake(std::unique_ptr<Holder>& target) : Target(target) {}
        void Ready() noexcept override { Target.reset(); }
    };
    for (const bool assignment : {false, true}) {
        bool destroyed = false;
        auto target = std::make_unique<Holder>(destroyed);
        auto held = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1);
        Require(bool(held), "reserve owner-destruction permit");
        target->Reservation = std::move(held).Value();
        auto wake = std::make_shared<DestroyWake>(target);
        RequireError(ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1, nullptr, wake),
            "async.execution_permit_unavailable");
        if (assignment) {
            auto incoming = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::WorkBytes, 1);
            Require(bool(incoming), "reserve owner-destruction move replacement");
            target->Reservation = std::move(incoming).Value();
        } else target->Reservation.Reset();
        Require(destroyed && !target && ledger.Snapshot().empty(),
            "wake destruction of the releasing holder accessed freed state or retained capacity");
    }
    {
        bool destroyed = false;
        auto source = std::make_unique<Holder>(destroyed);
        auto work = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::WorkBytes, 1);
        auto held = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1);
        Require(work && held, "reserve source-holder destruction tokens");
        source->Reservation = std::move(work).Value();
        auto target = std::move(held).Value();
        auto wake = std::make_shared<DestroyWake>(source);
        RequireError(ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1, nullptr, wake),
            "async.execution_permit_unavailable");
        target = std::move(source->Reservation);
        Require(destroyed && !source && target.IsValid(), "old release accessed its moved-from source after a wake destroyed it");
        target.Reset();
        Require(ledger.Snapshot().empty(), "destroyed move source lost the transferred reservation");
    }
}

void TestExecutionPermitWakeRaces() {
    AsyncAdmissionLedger ledger;
    auto grant = Grant();
    grant.MaxExecutingTasks = 1;
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(Owner(), grant);
    struct Wake final : AsyncAdmissionLedger::ExecutionWake {
        AsyncAdmissionLedger* Ledger;
        std::atomic<unsigned> Calls{0};
        explicit Wake(AsyncAdmissionLedger& ledger) : Ledger(&ledger) {}
        void Ready() noexcept override {
            // Re-entering the ledger is intentional: notifications must have
            // released its mutex. This callback contains no module code.
            static_cast<void>(Ledger->Snapshot());
            ++Calls;
        }
    };
    for (unsigned i = 0; i != 32; ++i) {
        auto held = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1);
        Require(held.IsSuccess(), "wake race initial permit failed");
        auto wake = std::make_shared<Wake>(ledger);
        std::atomic<bool> start{false}, acquired{false}, waiting{false};
        std::thread subscriber([&] {
            while (!start.load()) std::this_thread::yield();
            auto attempt = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1, nullptr, wake);
            acquired = attempt.IsSuccess();
            waiting = !attempt && attempt.GetError().Code() == "async.execution_permit_unavailable";
        });
        start = true;
        std::move(held).Value().Reset();
        subscriber.join();
        Require(acquired || (waiting && wake->Calls == 1), "release/subscription race lost wakeup");
        Require(ledger.Snapshot().empty(), "wake race retained state");
    }
    auto held = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1);
    auto wake = std::make_shared<Wake>(ledger);
    RequireError(ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1, nullptr, wake),
                 "async.execution_permit_unavailable");
    ledger.CancelExecutionWait(Owner(), grant, wake.get());
    std::move(held).Value().Reset();
    Require(wake->Calls == 0 && ledger.Snapshot().empty(), "removed waiter was notified");
    struct ReplaceEntryWake final : AsyncAdmissionLedger::ExecutionWake {
        AsyncAdmissionLedger& Ledger;
        AsyncRuntimeGrant Grant;
        std::shared_ptr<Wake> Next;
        AsyncAdmissionReservation Held;
        bool Valid = false;
        ReplaceEntryWake(AsyncAdmissionLedger& ledger, AsyncRuntimeGrant grant)
            : Ledger(ledger), Grant(grant), Next(std::make_shared<Wake>(ledger)) {}
        void Ready() noexcept override {
            Ledger.CancelExecutionWait(Owner(), Grant, this); // retire the empty entry
            auto acquired = Ledger.Reserve(Owner(), Grant, AsyncAdmissionResource::Execution, 1);
            if (!acquired) return;
            Held = std::move(acquired).Value();
            auto waiting = Ledger.Reserve(Owner(), Grant, AsyncAdmissionResource::Execution, 1, nullptr, Next);
            Valid = !waiting && waiting.GetError().Code() == "async.execution_permit_unavailable";
        }
    };
    auto replacementWake = std::make_shared<ReplaceEntryWake>(ledger, grant);
    held = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1);
    RequireError(ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1, nullptr, replacementWake),
                 "async.execution_permit_unavailable");
    std::move(held).Value().Reset();
    Require(replacementWake->Valid && replacementWake->Next->Calls == 0,
            "old release consumed a subscription from a recreated ledger entry");
    replacementWake->Held.Reset();
    Require(replacementWake->Next->Calls == 1 && ledger.Snapshot().empty(),
            "recreated entry failed to notify its own subscription");

    struct LastOwnerWake final : AsyncAdmissionLedger::ExecutionWake {
        AsyncAdmissionLedger& Ledger;
        std::shared_ptr<ExecutionWake>& Owner;
        bool& Destroyed;
        LastOwnerWake(AsyncAdmissionLedger& ledger, std::shared_ptr<ExecutionWake>& owner, bool& destroyed)
            : Ledger(ledger), Owner(owner), Destroyed(destroyed) {}
        void Ready() noexcept override { Owner.reset(); }
        ~LastOwnerWake() override {
            // The notification's temporary becomes the final owner. Reentry
            // must remain safe through the complete destructor return.
            static_cast<void>(Ledger.Snapshot());
            Destroyed = true;
        }
    };
    bool destroyed = false;
    std::shared_ptr<AsyncAdmissionLedger::ExecutionWake> lastOwner;
    lastOwner = std::make_shared<LastOwnerWake>(ledger, lastOwner, destroyed);
    held = ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1);
    Require(held.IsSuccess(), "last wake owner permit failed");
    RequireError(ledger.Reserve(Owner(), grant, AsyncAdmissionResource::Execution, 1, nullptr, lastOwner),
        "async.execution_permit_unavailable");
    held.Value().Reset();
    Require(destroyed && !lastOwner && ledger.Snapshot().empty(),
        "last wake destructor did not return outside the admission lock");
}

void RequireOwnedTaskGroupRelease(AsyncTaskGroupRuntime& runtime, AsyncTaskGroupHandle group) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < end) {
        auto released = runtime.ReleaseTaskGroup(group);
        if (released) return;
        RequireError(released, "async.task_payload_retirement_pending");
        std::this_thread::yield();
    }
    Require(false, "pre-admitted payload cleanup did not return to Host");
}

void TestOwnedTaskPayloadAccounting() {
    struct Payload {
        std::shared_ptr<std::atomic<unsigned>> Drops;
        unsigned Value = 1;
        static void Drop(void* value) {
            auto* payload = static_cast<Payload*>(value);
            ++*payload->Drops;
            delete payload;
        }
    };
    const auto until = [](auto&& predicate) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        Require(predicate(), "owned payload state did not settle");
    };
    for (unsigned outcome = 0; outcome != 5; ++outcome) {
        auto ledger = std::make_shared<AsyncAdmissionLedger>();
        AsyncTaskGroupRuntime runtime(97001, {}, ledger);
        auto request = TaskGroupRequest(std::make_shared<int>(1));
        request.ParentAccess.clear(); request.BudgetBytes = 0;
        request.StructuredPayloads = true; request.CommandInvocation = 81;
        request.Grant = Grant(AllAsyncHostFeatures, request.World, request.Owner, 2);
        request.Grant.MaxExecutingTasks = 1;
        request.Grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(request.Owner, request.Grant);
        auto group = runtime.BeginTaskGroup(request);
        if (!group) {
            const auto retained = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
            std::cerr << "owned admission outcome=" << outcome << " code=" << group.GetError().Code()
                << " reserved=" << retained.Reserved << " resident=" << retained.Resident
                << " logicalFailures=" << retained.LogicalCapacityFailures
                << " serviceFailures=" << retained.ServiceFailures << " policyFailures=" << retained.PolicyFailures
                << " live=" << retained.LiveRuntimes << " retiring=" << retained.RetiringRuntimes << '\n';
        }
        Require(group.IsSuccess(), "owned group admission failed at outcome=" + std::to_string(outcome) +
            (group ? std::string{} : " code=" + std::string(group.GetError().Code()) + " message=" + std::string(group.GetError().Message())));
        auto drops = std::make_shared<std::atomic<unsigned>>(0);
        auto caller = std::make_unique<Payload>(Payload{drops});
        AsyncTaskRequest work;
        work.Payload = {caller.get(), &Payload::Drop, sizeof(Payload)};
        work.OwnedInvoke = [](void* value, const AsyncTaskContext&) noexcept {
            ++static_cast<Payload*>(value)->Value;
            return AsyncTaskOutcome::Succeeded;
        };
        if (outcome == 1) work.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Failed; };
        if (outcome == 4) work.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Cancelled; };
        AsyncAdmissionReservation blocker;
        if (outcome == 2) {
            auto reserved = ledger->Reserve(request.Owner, request.Grant, AsyncAdmissionResource::Execution, 1);
            Require(reserved.IsSuccess(), "queued payload fixture permit failed");
            blocker = std::move(reserved).Value();
        }
        const auto raw = caller.get();
        auto task = runtime.Submit(group.Value(), work);
        Require(task.IsSuccess(), "owned payload submission failed");
        static_cast<void>(caller.release()); // successful Submit transfers the only owning reference
        RequireError(runtime.Submit(group.Value(), work), "async.task_payload_already_owned");
        if (outcome == 2) {
            until([&] { const auto usage = ledger->Snapshot(); return usage[0].WaitingExecutionGroups == 1; });
            Require(runtime.Cancel(group.Value()).IsSuccess(), "owned queued cancellation failed");
            blocker.Reset();
        }
        const auto joined = runtime.Join(group.Value());
        if (outcome == 1) RequireError(joined, "async.task_group_failed");
        else if (outcome == 2 || outcome == 4) RequireError(joined, "async.task_group_cancelled");
        else Require(joined.IsSuccess(), "owned Task failed to join");
        until([&] { return ledger->Snapshot()[0].ReservedExecutionPermits == 0; });
        auto usage = ledger->Snapshot();
        Require(usage.size() == 1 && usage[0].ConcurrentTasks == 0 &&
                    usage[0].WorkBytes == 96 + sizeof(Payload) && *drops == 0 &&
                    runtime.Snapshot().BudgetBytes == 96 + sizeof(Payload),
                "logical completion refunded base/payload or destroyed the payload");
        RequireError(runtime.ReclaimPayload(task.Value(), {82, {}}), "async.task_reclaim_unauthorized");
        if (outcome != 3) {
            auto reclaimed = runtime.ReclaimPayload(task.Value(), {81, {}});
            Require(reclaimed && reclaimed.Value().Payload.Object == raw &&
                        reclaimed.Value().Outcome == (outcome == 1 ? AsyncTaskOutcome::Failed :
                            (outcome == 2 || outcome == 4) ? AsyncTaskOutcome::Cancelled : AsyncTaskOutcome::Succeeded),
                    "reclaim changed owner identity or terminal outcome");
            Require(ledger->Snapshot()[0].WorkBytes == 96 && runtime.Snapshot().BudgetBytes == 96,
                    "reclaim did not refund only payload bytes");
            RequireError(runtime.ReclaimPayload(task.Value(), {81, {}}), "async.task_payload_already_reclaimed");
            reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
        }
        RequireOwnedTaskGroupRelease(runtime, group.Value());
        until([&] { return *drops == 1 && ledger->Snapshot().empty() && runtime.Snapshot().BudgetBytes == 0; });
        Require(runtime.Snapshot().BudgetBytes == 0, "payload Drop or record release retained bytes");
        // This fixture reuses provider 97001. Logical refunds do not retire a
        // dispatcher's final physical owner; observe that exit before reuse.
        until([&] { return runtime.Snapshot().PhysicalOwners == 0; });
    }
    // A failed publication must retain the caller's object and every budget.
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntime runtime(97002, {}, ledger);
    auto request = TaskGroupRequest(std::make_shared<int>(2));
    request.ParentAccess.clear(); request.BudgetBytes = 0;
    request.StructuredPayloads = true; request.CommandInvocation = 83;
    request.Grant = Grant();
    auto group = runtime.BeginTaskGroup(request);
    Require(group.IsSuccess(), "failure ownership group failed");
    auto drops = std::make_shared<std::atomic<unsigned>>(0);
    auto caller = std::make_unique<Payload>(Payload{drops});
    AsyncTaskRequest work;
    work.Payload = {caller.get(), &Payload::Drop, sizeof(Payload)};
    work.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Succeeded; };
    async_task_group_runtime_test::FailNextTaskRecordPublish();
    RequireError(runtime.Submit(group.Value(), work), "async.task_allocation_failed");
    Require(*drops == 0 && caller->Value == 1 && ledger->Snapshot()[0].WorkBytes == 64 &&
                ledger->Snapshot()[0].ConcurrentTasks == 0 && runtime.Query(group.Value()).Value().Tasks.empty(),
            "failed submission transferred payload or left admission state");
    Require(runtime.Join(group.Value()).IsSuccess() && runtime.ReleaseTaskGroup(group.Value()).IsSuccess(),
            "failed submission group did not retire");
}

void TestUnifiedInvokeLane() {
    struct Counts {
        std::atomic<unsigned> Active{0}, Peak{0}, RootRuns{0}, Drops{0}, Ready{0};
        std::atomic<bool> Entered{false}, Release{false};
        void Enter() {
            const auto current = ++Active; auto peak = Peak.load();
            while (peak < current && !Peak.compare_exchange_weak(peak, current)) {}
        }
    };
    struct Payload {
        Counts* C;
        bool HoldInvoke = false, HoldDrop = false, Root = false, CountDrop = false;
        static void Hold(Counts& c) {
            c.Entered = true;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!c.Release && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        }
        static AsyncTaskOutcome Invoke(void* object, const AsyncTaskContext&) noexcept {
            auto& p = *static_cast<Payload*>(object); p.C->Enter();
            if (p.Root) ++p.C->RootRuns;
            if (p.HoldInvoke) Hold(*p.C);
            --p.C->Active;
            return (!p.HoldInvoke || p.C->Release) ? AsyncTaskOutcome::Succeeded : AsyncTaskOutcome::Failed;
        }
        static void Drop(void* object) {
            auto* p = static_cast<Payload*>(object);
            if (p->HoldDrop || p->CountDrop) {
                p->C->Enter();
                if (p->HoldDrop) Hold(*p->C);
                --p->C->Active;
            }
            ++p->C->Drops; delete p;
        }
    };
    const auto until = [](auto&& condition, const char* why) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!condition() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        Require(condition(), why);
    };
    for (const bool holdDrop : {false, true}) {
        Counts counts;
        auto ledger = std::make_shared<AsyncAdmissionLedger>();
        AsyncTaskGroupRuntime runtime(97200 + holdDrop, {.WorkerConcurrency = 1}, ledger);
        auto lifetime = std::make_shared<int>(1);
        auto request = TaskGroupRequest(lifetime);
        request.Owner = Owner(99); request.ParentAccess.clear(); request.BudgetBytes = 0;
        request.StructuredPayloads = true; request.CommandInvocation = 900;
        request.Grant = Grant(TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK, request.World, request.Owner, 8);
        auto cleanupRequest = request;
        cleanupRequest.Owner = Owner(98); cleanupRequest.CommandInvocation = 901;
        cleanupRequest.Grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(cleanupRequest.Owner, cleanupRequest.Grant);
        auto cleanup = runtime.BeginTaskGroup(cleanupRequest); Require(cleanup.IsSuccess(), "queued cleanup group");
        auto cleanupOwner = std::make_unique<Payload>(Payload{&counts, false, false, false, true});
        AsyncTaskRequest cleanupWork; cleanupWork.Payload = {cleanupOwner.get(), &Payload::Drop, sizeof(Payload)};
        cleanupWork.OwnedInvoke = &Payload::Invoke;
        Require(runtime.Submit(cleanup.Value(), cleanupWork).IsSuccess(), "queued cleanup task"); cleanupOwner.release();
        Require(runtime.Join(cleanup.Value()).IsSuccess(), "queued cleanup use exit");
        auto occupied = runtime.BeginTaskGroup(request); Require(occupied.IsSuccess(), "lane held group");
        auto owner = std::make_unique<Payload>(Payload{&counts, !holdDrop, holdDrop, false});
        AsyncTaskRequest work; work.Payload = {owner.get(), &Payload::Drop, sizeof(Payload)};
        work.OwnedInvoke = &Payload::Invoke;
        auto heldTask = runtime.Submit(occupied.Value(), work); Require(heldTask.IsSuccess(), "lane held task"); owner.release();
        if (holdDrop) {
            Require(runtime.Join(occupied.Value()).IsSuccess(), "pre-Drop Join");
            RequireError(runtime.ReleaseTaskGroup(occupied.Value()), "async.task_payload_retirement_pending");
        }
        until([&] { return counts.Entered.load(); }, "physical lane did not enter");
        RequireError(runtime.ReleaseTaskGroup(cleanup.Value()), "async.task_payload_retirement_pending");
        Require(counts.Drops == 0 && runtime.Query(cleanup.Value()).Value().PayloadCleanupPending,
            "cleanup bypassed the occupied physical lane");
        std::array<AsyncTaskGroupHandle, 3> groups{};
        std::array<std::string, 3> errors{};
        std::array<std::jthread, 3> threads;
        struct ReleaseOnExit { Counts& C; ~ReleaseOnExit() { C.Release = true; } } release{counts};
        for (unsigned i = 0; i != threads.size(); ++i) threads[i] = std::jthread([&, i] {
            try {
                const auto module = Owner(100 + i);
                const auto command = Node(97201 + i, 1);
                auto context = detail::CommandRunContextHostAccess::Create(command.Origin, {},
                    {17, 2, command.Origin.Host, command.Origin.Slot, command.Origin.Generation},
                    {7, 3, module, World()});
                AsyncCommandInvocationBinding binding;
                binding.WorkerArena = &runtime; binding.Node = command; binding.Owner = module;
                binding.World = AsyncScopeIdentity::World(World()); binding.ExecutionSet = 17;
                binding.PlanGeneration = 7; binding.Partition = 3; binding.Epoch = 2;
                binding.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
                binding.Grant = Grant(binding.GrantedFeatures, binding.World, module, 8);
                binding.CodeLifetime = lifetime;
                detail::AsyncCommandInvocationScope invocation(context, std::move(binding));
                auto group = AsyncCommandContext::BeginNativeTaskGroup(context, {});
                Require(group.IsSuccess(), "root lane group"); groups[i] = group.Value();
                auto payload = std::make_unique<Payload>(Payload{&counts, false, false, true});
                AsyncTaskRequest task; task.Payload = {payload.get(), &Payload::Drop, sizeof(Payload)};
                task.OwnedInvoke = &Payload::Invoke;
                auto submitted = runtime.Submit(group.Value(), task); Require(submitted.IsSuccess(), "root lane task"); payload.release();
                ++counts.Ready;
                auto joined = AsyncCommandContext::Join(context, group.Value(), i == 2 ? 1 : 0);
                if (i == 0) Require(joined.IsSuccess(), "root lane resume");
                else RequireError(joined, i == 1 ? "async.task_group_cancelled" : "async.task_group_join_budget_exceeded");
                if (i == 2) RequireError(AsyncCommandContext::Join(context, group.Value()), "async.task_group_cancelled");
                auto reclaimed = AsyncCommandContext::ReclaimNativePayload(context, submitted.Value());
                Require(reclaimed && reclaimed.Value().Outcome == (i == 0 ? AsyncTaskOutcome::Succeeded : AsyncTaskOutcome::Cancelled),
                    "queued cancel/deadline invoked work or lost payload");
                reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
                const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
                TyeAbiHostExtensionRequest extension{};
                extension.StructSize = sizeof(extension); extension.MinimumVersion = 1;
                extension.MinimumStructSize = sizeof(TyeStructuredTaskHostV2); extension.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
                extension.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; extension.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
                TyeStructuredTaskHostV2 api{}; TyeAbiModuleError error{};
                Require(query.QueryExtension(query.Context, &extension, &api, sizeof(api), &error) != 0, "lane callback query");
                Require(api.ReleaseGroup(api.Header.Context, {group.Value().Index, group.Value().Generation, group.Value().Provider}, &error) != 0,
                    std::string("lane callback Release: ") + error.Code);
                Require(invocation.Finish().IsSuccess(), "lane callback Finish");
            } catch (const std::exception& error) { errors[i] = error.what(); }
        });
        until([&] { return counts.Ready == 3; }, "root contenders did not submit");
        Require(counts.Active == 1 && counts.RootRuns == 0, "root helping bypassed occupied physical lane");
        Require(runtime.Cancel(groups[1]).IsSuccess(), "cancel physical lane waiter");
        threads[1].join(); threads[2].join();
        Require(counts.Active == 1 && counts.RootRuns == 0, "cancel/deadline waiter ran business code");
        counts.Release = true;
        threads[0].join();
        for (const auto& error : errors) Require(error.empty(), error);
        if (!holdDrop) {
            Require(runtime.Join(occupied.Value()).IsSuccess(), "held Invoke exit");
            auto reclaimed = runtime.ReclaimPayload(heldTask.Value(), {900, {}}); Require(reclaimed.IsSuccess(), "held Invoke reclaim");
            reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
        }
        RequireOwnedTaskGroupRelease(runtime, occupied.Value());
        RequireOwnedTaskGroupRelease(runtime, cleanup.Value());
        until([&] { return ledger->Snapshot().empty(); }, "lane budget did not refund");
        Require(counts.RootRuns == 1 && counts.Drops == 5 && counts.Peak == 1 && counts.Active == 0,
            "cross-owner dispatcher/helper/Drop exceeded lane or duplicated ownership");
    }
}

void TestNamedCommandJoinDoesNotHelp() {
    AsyncTaskGroupRuntime runtime(97901, {.WorkerConcurrency = 1});
    auto pin = std::make_shared<int>(1);
    struct Probe { std::atomic<bool> Entered{false}, Release{false}, WrongThread{false}; std::thread::id Owner; };
    auto probe = std::make_shared<Probe>(); probe->Owner = std::this_thread::get_id();
    struct ReleaseGuard { std::shared_ptr<Probe> P; ~ReleaseGuard() { P->Release = true; } } guard{probe};
    auto busy = runtime.BeginTaskGroup(TaskGroupRequest(pin)); Require(busy.IsSuccess(), "Named Join blocker group");
    AsyncTaskRequest blocker; blocker.Instance = probe;
    blocker.Invoke = [](void* p, const AsyncTaskContext&) noexcept {
        auto& probe = *static_cast<Probe*>(p); probe.Entered = true;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!probe.Release && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        return probe.Release.load();
    };
    Require(runtime.Submit(busy.Value(), blocker).IsSuccess(), "Named Join blocker submit");
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!probe->Entered && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    Require(probe->Entered, "Named Join blocker entered");
    const auto command = Node(97901, 1);
    auto context = detail::CommandRunContextHostAccess::Create(command.Origin, {},
        {19, 2, command.Origin.Host, command.Origin.Slot, command.Origin.Generation}, {8, 4, Owner(), World()});
    AsyncCommandInvocationBinding binding;
    binding.WorkerArena = &runtime; binding.Node = command; binding.Owner = Owner();
    binding.World = AsyncScopeIdentity::World(World()); binding.ExecutionSet = 19;
    binding.PlanGeneration = 8; binding.Partition = 4; binding.Epoch = 2;
    binding.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
    binding.Grant = Grant(binding.GrantedFeatures); binding.CodeLifetime = pin;
    binding.Placement = EffectiveInvocationPlacement::Named;
    detail::AsyncCommandInvocationScope invocation(context, std::move(binding));
    auto group = AsyncCommandContext::BeginNativeTaskGroup(context, {}); Require(group.IsSuccess(), "Named Join group");
    struct Payload { std::shared_ptr<Probe> P; };
    auto payload = std::make_unique<Payload>(Payload{probe});
    AsyncTaskRequest task;
    task.Payload = {payload.get(), [](void* p) { delete static_cast<Payload*>(p); }, sizeof(Payload)};
    task.OwnedInvoke = [](void* p, const AsyncTaskContext&) noexcept {
        auto& probe = *static_cast<Payload*>(p)->P;
        probe.WrongThread = std::this_thread::get_id() == probe.Owner;
        return AsyncTaskOutcome::Succeeded;
    };
    Require(runtime.Submit(group.Value(), task).IsSuccess(), "Named Join payload submit"); payload.release();
    std::jthread release([probe] { std::this_thread::sleep_for(std::chrono::milliseconds(30)); probe->Release = true; });
    Require(AsyncCommandContext::Join(context, group.Value()).IsSuccess(), "Named Join bounded completion");
    Require(!probe->WrongThread, "Named Command helped a CPU payload on its owner");
    Require(invocation.Finish().IsSuccess(), "Named invocation physical Finish");
    Require(runtime.Join(busy.Value()).IsSuccess() && runtime.ReleaseTaskGroup(busy.Value()).IsSuccess(), "Named blocker retirement");
}

void TestDeferredCommandFinish() {
    struct Probe {
        std::atomic<bool> Entered{false}, Release{false};
        std::atomic<unsigned> Drops{0};
    };
    struct Payload {
        std::shared_ptr<Probe> P;
        static void Drop(void* object) {
            auto* payload = static_cast<Payload*>(object); auto p = payload->P;
            p->Entered = true;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!p->Release && std::chrono::steady_clock::now() < end) std::this_thread::yield();
            ++p->Drops; delete payload;
        }
    };
    for (unsigned mode = 0; mode != 5; ++mode) {
        auto ledger = std::make_shared<AsyncAdmissionLedger>();
        AsyncTaskGroupRuntime runtime(97300 + mode, {.WorkerConcurrency = 1}, ledger);
        auto pin = std::make_shared<int>(1); std::weak_ptr<int> weak = pin;
        auto probe = std::make_shared<Probe>(); probe->Release = mode >= 2;
        struct Guard { std::shared_ptr<Probe> P; ~Guard() { P->Release = true; } } guard{probe};
        AsyncTaskGroupHandle handle;
        {
            const auto command = Node(97300 + mode, 1);
            auto context = detail::CommandRunContextHostAccess::Create(command.Origin, {},
                {18, 2, command.Origin.Host, command.Origin.Slot, command.Origin.Generation}, {8, 4, Owner(), World()});
            AsyncCommandInvocationBinding binding;
            binding.WorkerArena = &runtime; binding.Node = command; binding.Owner = Owner();
            binding.World = AsyncScopeIdentity::World(World()); binding.ExecutionSet = 18;
            binding.PlanGeneration = 8; binding.Partition = 4; binding.Epoch = 2;
            binding.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
            binding.Grant = Grant(binding.GrantedFeatures); binding.CodeLifetime = pin;
            detail::AsyncCommandInvocationScope invocation(context, std::move(binding));
            auto group = AsyncCommandContext::BeginNativeTaskGroup(context, {}); Require(group.IsSuccess(), "Finish group");
            handle = group.Value();
            auto payload = std::make_unique<Payload>(Payload{probe});
            AsyncTaskRequest task; task.Payload = {payload.get(), &Payload::Drop, sizeof(Payload)};
            task.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Succeeded; };
            Require(runtime.Submit(handle, task).IsSuccess(), "Finish Submit"); payload.release();
            // A direct runtime Join is deliberately not the Command ledger proof.
            auto joined = mode == 3 ? runtime.Join(handle) : AsyncCommandContext::Join(context, handle);
            Require(joined.IsSuccess(), "Finish business use exit");
            if (mode == 1) RequireError(runtime.ReleaseTaskGroup(handle), "async.task_payload_retirement_pending");
            if (mode == 4) async_task_group_runtime_test::FailNextTaskDispatcherPublish();
            auto finished = invocation.Finish();
            if (mode <= 2) Require(finished.IsSuccess(), "deferred cleanup changed Command outcome");
            else if (mode == 3) Require(!finished, "Finish manufactured explicit Join proof");
            else RequireError(finished, "async.task_payload_cleanup_dispatch_failed");
        }
        pin.reset();
        if (mode < 2) {
            const auto view = runtime.Query(handle);
            Require(view && view.Value().PayloadCleanupPending && !weak.expired() &&
                    !ledger->Snapshot().empty() && probe->Drops == 0,
                "Finish lost deferred owner, pin or budget before Drop returned");
        }
        probe->Release = true;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while ((!weak.expired() || probe->Drops != 1 || !ledger->Snapshot().empty()) && std::chrono::steady_clock::now() < end) {
            // Only the rejected handoff requires the existing error retirement
            // route. Accepted Finish ownership must settle autonomously.
            if (mode == 4) static_cast<void>(runtime.PumpRetirement());
            std::this_thread::yield();
        }
        Require(weak.expired() && probe->Drops == 1 && ledger->Snapshot().empty(), "Finish cleanup did not retire once");
    }
}

void TestOwnedProviderReusePhysicalExit() {
    const auto until = [](auto&& predicate, const char* message) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        Require(predicate(), message);
    };
    const auto before = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    auto old = std::make_unique<AsyncTaskGroupRuntime>(97090, AsyncTaskGroupRuntimeConfig{}, ledger);
    auto request = TaskGroupRequest(std::make_shared<int>(1));
    request.ParentAccess.clear(); request.BudgetBytes = 0;
    request.StructuredPayloads = true; request.CommandInvocation = 90;
    request.Grant = Grant();
    auto group = old->BeginTaskGroup(request);
    Require(group.IsSuccess(), "provider exit reference group failed");
    GroupIdleEntered = false; GroupIdleRelease = false; GroupIdleExited = false;
    struct Cleanup { ~Cleanup() {
        GroupIdleRelease = true;
        async_task_group_runtime_test::SetTaskDispatcherRefundHook(nullptr);
    } } cleanup;
    async_task_group_runtime_test::SetTaskDispatcherRefundHook(&PauseFirstGroupIdle);
    AsyncTaskRequest work;
    work.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Succeeded; };
    auto task = old->Submit(group.Value(), work);
    Require(task.IsSuccess(), "provider exit reference Submit failed");
    until([] { return GroupIdleEntered.load(); }, "provider exit reference did not reach physical epilogue");
    Require(old->Join(group.Value()).IsSuccess() && old->ReclaimPayload(task.Value(), {90, {}}) &&
                old->ReleaseTaskGroup(group.Value()), "provider exit reference logical release failed");
    Require(ledger->Snapshot().empty() && old->Snapshot().BudgetBytes == 0 &&
                old->Snapshot().PhysicalOwners == 1, "logical release unexpectedly retired physical owner");
    old.reset();
    const auto retained = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(retained.Resident == before.Resident + 1, "physical epilogue was not retained");
    AsyncTaskGroupRuntime next(97090, {}, ledger); // deliberate same-provider capacity probe
    auto rejected = next.BeginTaskGroup(request);
    const auto blocked = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    RequireError(rejected, "async.source_cleanup_retention_exhausted");
    Require(blocked.LogicalCapacityFailures == retained.LogicalCapacityFailures + 1 &&
                blocked.ServiceFailures == retained.ServiceFailures && ledger->Snapshot().empty() &&
                next.Snapshot().Groups.empty() && next.Snapshot().BudgetBytes == 0 &&
                next.Snapshot().PhysicalOwners == 0,
            "same-provider rejection was not state-free logical retained-capacity admission");
    std::cout << "owned provider reuse reference: code=" << rejected.GetError().Code()
              << " resident=" << blocked.Resident << " logicalFailures=" << blocked.LogicalCapacityFailures
              << " serviceFailures=" << blocked.ServiceFailures << '\n';
    GroupIdleRelease = true;
    until([&] {
        const auto state = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        return GroupIdleExited && state.Resident == before.Resident && state.RetiringRuntimes == before.RetiringRuntimes;
    }, "same-provider physical owner did not autonomously retire");
    auto admitted = next.BeginTaskGroup(request);
    Require(admitted && next.Join(admitted.Value()) && next.ReleaseTaskGroup(admitted.Value()),
            "same-provider admission did not recover after physical exit");
}

void TestOwnedTaskDescendantExit() {
    struct State {
        AsyncTaskGroupRuntime* Runtime = nullptr;
        AsyncTaskGroupHandle Child;
        std::atomic<bool> ChildStarted{false}, ReleaseChild{false}, ParentReturned{false};
        std::atomic<unsigned> Drops{0};
    };
    struct Payload {
        std::shared_ptr<State> Probe;
        static void Drop(void* value) {
            auto* payload = static_cast<Payload*>(value);
            ++payload->Probe->Drops;
            delete payload;
        }
    };
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntime runtime(97003, {}, ledger);
    auto probe = std::make_shared<State>();
    probe->Runtime = &runtime;
    struct ReleaseOnExit { std::shared_ptr<State> Probe; ~ReleaseOnExit() { Probe->ReleaseChild = true; } } guard{probe};
    auto request = TaskGroupRequest(std::make_shared<int>(3));
    request.ParentAccess.clear(); request.BudgetBytes = 0;
    request.StructuredPayloads = true; request.CommandInvocation = 84;
    request.Grant = Grant(AllAsyncHostFeatures, request.World, request.Owner, 2);
    auto root = runtime.BeginTaskGroup(request);
    Require(root.IsSuccess(), "descendant ownership root failed");
    auto caller = std::make_unique<Payload>(Payload{probe});
    AsyncTaskRequest parent;
    parent.Payload = {caller.get(), &Payload::Drop, sizeof(Payload)};
    parent.OwnedInvoke = [](void* value, const AsyncTaskContext& context) noexcept {
        auto state = static_cast<Payload*>(value)->Probe;
        auto request = TaskGroupRequest({}, context.Self.Group);
        request.ParentAccess.clear(); request.BudgetBytes = 0;
        auto child = state->Runtime->BeginTaskGroup(request);
        if (!child) return AsyncTaskOutcome::Failed;
        state->Child = child.Value();
        auto caller = std::make_unique<Payload>(Payload{state});
        AsyncTaskRequest work;
        work.Payload = {caller.get(), &Payload::Drop, sizeof(Payload)};
        work.OwnedInvoke = [](void* value, const AsyncTaskContext&) noexcept {
            auto probe = static_cast<Payload*>(value)->Probe;
            probe->ChildStarted = true;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!probe->ReleaseChild && std::chrono::steady_clock::now() < end) std::this_thread::yield();
            return AsyncTaskOutcome::Succeeded;
        };
        auto submitted = state->Runtime->Submit(child.Value(), work);
        if (!submitted) return AsyncTaskOutcome::Failed;
        static_cast<void>(caller.release());
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!state->ChildStarted && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        state->ParentReturned = true;
        return state->ChildStarted ? AsyncTaskOutcome::Succeeded : AsyncTaskOutcome::Failed;
    };
    auto task = runtime.Submit(root.Value(), parent);
    Require(task.IsSuccess(), "owned parent did not submit");
    static_cast<void>(caller.release());
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    bool returned = false;
    while (std::chrono::steady_clock::now() < end) {
        const auto state = runtime.Query(root.Value());
        if (state && state.Value().Tasks[0].CallbackReturned && probe->ParentReturned) { returned = true; break; }
        std::this_thread::yield();
    }
    Require(returned && probe->ChildStarted, "parent callback did not return with a live child");
    const auto view = runtime.Query(root.Value());
    const auto usage = ledger->Snapshot();
    Require(view && !view.Value().Tasks[0].UseExited && view.Value().Tasks[0].PendingChildren == 1 &&
                usage.size() == 1 && usage[0].ConcurrentTasks == 2 && probe->Drops == 0,
            "parent callback return prematurely released descendant ownership/admission");
    RequireError(runtime.ReclaimPayload(task.Value(), {84, {}}), "async.task_use_not_exited");
    probe->ReleaseChild = true;
    RequireError(runtime.Join(probe->Child), "async.task_group_cancelled");
    RequireOwnedTaskGroupRelease(runtime, probe->Child);
    RequireError(runtime.Join(root.Value()), "async.task_group_failed");
    auto reclaimed = runtime.ReclaimPayload(task.Value(), {84, {}});
    Require(reclaimed && reclaimed.Value().Outcome == AsyncTaskOutcome::Failed,
            "abandoned child allowed parent to publish a successful payload");
    reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
    Require(runtime.ReleaseTaskGroup(root.Value()).IsSuccess(), "parent group did not release");
    const auto retirementEnd = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((!ledger->Snapshot().empty() || probe->Drops != 2) && std::chrono::steady_clock::now() < retirementEnd)
        std::this_thread::yield();
    Require(ledger->Snapshot().empty() && probe->Drops == 2, "descendant payloads did not retire exactly once");
}

void TestOwnedPayloadReclaimReleaseRace() {
    struct Payload {
        std::atomic<unsigned>* Drops;
        static void Drop(void* value) {
            auto* payload = static_cast<Payload*>(value);
            ++*payload->Drops;
            delete payload;
        }
    };
    // Internal authority harness: the real callback Finish/C bridge is a later
    // integration unit. Here both competitors enter the same owner sequence.
    for (unsigned iteration = 0; iteration != 12; ++iteration) {
        std::atomic<unsigned> drops{0};
        auto ledger = std::make_shared<AsyncAdmissionLedger>();
        AsyncTaskGroupRuntime runtime(97100 + iteration, {}, ledger);
        auto request = TaskGroupRequest(std::make_shared<int>(1));
        request.ParentAccess.clear(); request.BudgetBytes = 0;
        request.StructuredPayloads = true; request.CommandInvocation = 86;
        request.Grant = Grant();
        auto group = runtime.BeginTaskGroup(request);
        Require(group.IsSuccess(), "reclaim race group failed");
        auto caller = std::make_unique<Payload>(Payload{&drops});
        AsyncTaskRequest work;
        work.Payload = {caller.get(), &Payload::Drop, sizeof(Payload)};
        work.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Succeeded; };
        auto task = runtime.Submit(group.Value(), work);
        Require(task.IsSuccess(), "reclaim race submission failed");
        static_cast<void>(caller.release());
        Require(runtime.Join(group.Value()).IsSuccess(), "reclaim race task failed");
        std::atomic<bool> start{false};
        bool released = false, releasePending = false, reclaimed = false, reclaimRejected = false;
        std::jthread releaseThread([&] {
            while (!start.load()) std::this_thread::yield();
            auto result = runtime.ReleaseTaskGroup(group.Value());
            released = result.IsSuccess();
            releasePending = !result && result.GetError().Code() == "async.task_payload_retirement_pending";
        });
        std::jthread reclaimThread([&] {
            while (!start.load()) std::this_thread::yield();
            auto result = runtime.ReclaimPayload(task.Value(), {86, {}});
            reclaimed = result.IsSuccess();
            reclaimRejected = !result && result.GetError().Code() == "async.task_reclaim_unauthorized";
            if (result) result.Value().Payload.Drop(result.Value().Payload.Object);
        });
        start = true;
        releaseThread.join(); reclaimThread.join();
        Require((released || releasePending) && (reclaimed || reclaimRejected),
                "concurrent release/reclaim produced an invalid outcome");
        if (!released) RequireOwnedTaskGroupRelease(runtime, group.Value());
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while ((!ledger->Snapshot().empty() || drops != 1) && std::chrono::steady_clock::now() < end)
            std::this_thread::yield();
        Require(drops == 1 && ledger->Snapshot().empty(), "release/reclaim duplicated or lost the payload owner");
    }
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntime runtime(97120, {}, ledger);
    auto request = TaskGroupRequest(std::make_shared<int>(1));
    request.ParentAccess.clear(); request.BudgetBytes = 0;
    request.StructuredPayloads = true; request.CommandInvocation = 87;
    request.Grant = Grant();
    auto group = runtime.BeginTaskGroup(request);
    Require(group.IsSuccess(), "zero payload group failed");
    AsyncTaskRequest empty;
    empty.OwnedInvoke = [](void* value, const AsyncTaskContext&) noexcept {
        return value ? AsyncTaskOutcome::Failed : AsyncTaskOutcome::Succeeded;
    };
    auto task = runtime.Submit(group.Value(), empty);
    Require(task && runtime.Join(group.Value()), "zero payload task failed");
    Require(ledger->Snapshot()[0].WorkBytes == 96, "zero payload escaped Task base charge");
    auto reclaimed = runtime.ReclaimPayload(task.Value(), {87, {}});
    Require(reclaimed && !reclaimed.Value().Payload.Object && !reclaimed.Value().Payload.Drop &&
                ledger->Snapshot()[0].WorkBytes == 96, "zero payload reclaim changed base accounting");
    Require(runtime.ReleaseTaskGroup(group.Value()).IsSuccess(), "zero payload group failed to retire");
}

void TestOwnedTaskJoinObligation() {
    struct Probe {
        AsyncTaskGroupRuntime* Runtime;
        AsyncTaskGroupHandle Child;
        unsigned Mode;
    };
    for (unsigned mode = 0; mode != 4; ++mode) {
        AsyncTaskGroupRuntime runtime(97130 + mode);
        auto request = TaskGroupRequest(std::make_shared<int>(1));
        request.ParentAccess.clear(); request.BudgetBytes = 0;
        request.StructuredPayloads = true; request.CommandInvocation = 88;
        request.Grant = Grant(AllAsyncHostFeatures, request.World, request.Owner, 2);
        auto root = runtime.BeginTaskGroup(request);
        Require(root.IsSuccess(), "Join obligation root failed");
        auto caller = std::make_unique<Probe>(Probe{&runtime, {}, mode});
        AsyncTaskRequest parent;
        parent.Payload = {caller.get(), [](void* value) { delete static_cast<Probe*>(value); }, sizeof(Probe)};
        parent.OwnedInvoke = [](void* value, const AsyncTaskContext& context) noexcept {
            auto& probe = *static_cast<Probe*>(value);
            auto childRequest = TaskGroupRequest({}, context.Self.Group);
            childRequest.ParentAccess.clear(); childRequest.BudgetBytes = 0;
            auto child = probe.Runtime->BeginTaskGroup(childRequest);
            if (!child) return AsyncTaskOutcome::Failed;
            probe.Child = child.Value();
            if (probe.Mode & 1u) {
                AsyncTaskRequest work;
                work.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Succeeded; };
                if (!probe.Runtime->Submit(child.Value(), work)) return AsyncTaskOutcome::Failed;
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                bool exited = false;
                while (std::chrono::steady_clock::now() < end) {
                    auto view = probe.Runtime->Query(child.Value());
                    if (view && view.Value().Tasks[0].UseExited) { exited = true; break; }
                    std::this_thread::yield();
                }
                if (!exited) return AsyncTaskOutcome::Failed;
            }
            if (probe.Mode >= 2 && !probe.Runtime->Join(child.Value())) return AsyncTaskOutcome::Failed;
            // Joined-but-unreleased is a cleanup obligation, not an omitted Join.
            return AsyncTaskOutcome::Succeeded;
        };
        auto task = runtime.Submit(root.Value(), parent);
        Require(task.IsSuccess(), "Join obligation parent failed");
        static_cast<void>(caller.release());
        auto joined = runtime.Join(root.Value());
        if (mode < 2) RequireError(joined, "async.task_group_failed");
        else Require(joined.IsSuccess(), "completed explicit Join was mistaken for abandonment");
        auto reclaimed = runtime.ReclaimPayload(task.Value(), {88, {}});
        Require(reclaimed && reclaimed.Value().Outcome ==
                    (mode < 2 ? AsyncTaskOutcome::Failed : AsyncTaskOutcome::Succeeded),
                "parent Reclaim disagrees with structured Join obligation");
        auto* probe = static_cast<Probe*>(reclaimed.Value().Payload.Object);
        auto childJoin = runtime.Join(probe->Child);
        if (mode < 2) RequireError(childJoin, "async.task_group_cancelled");
        else Require(childJoin.IsSuccess(), "already joined child result changed");
        RequireOwnedTaskGroupRelease(runtime, probe->Child);
        reclaimed.Value().Payload.Drop(probe);
        Require(runtime.ReleaseTaskGroup(root.Value()).IsSuccess(), "Join obligation root release failed");
    }
}

void TestOwnedPayloadDropRetirement() {
    struct Probe {
        std::atomic<bool> Entered{false}, Release{false};
        std::atomic<unsigned> Drops{0};
        std::thread::id Thread;
    };
    struct Payload {
        std::shared_ptr<Probe> State;
        static void Drop(void* value) {
            auto* payload = static_cast<Payload*>(value);
            auto probe = payload->State;
            probe->Thread = std::this_thread::get_id();
            probe->Entered = true;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!probe->Release && std::chrono::steady_clock::now() < end) std::this_thread::yield();
            ++probe->Drops;
            delete payload;
        }
    };
    const auto until = [](auto&& predicate, const char* message) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        Require(predicate(), message);
    };
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    auto runtime = std::make_unique<AsyncTaskGroupRuntime>(97004, AsyncTaskGroupRuntimeConfig{}, ledger);
    auto probe = std::make_shared<Probe>();
    struct ReleaseOnExit { std::shared_ptr<Probe> State; ~ReleaseOnExit() { State->Release = true; } } guard{probe};
    auto pin = std::make_shared<int>(4);
    std::weak_ptr<int> weakPin = pin;
    auto request = TaskGroupRequest(pin);
    request.ParentAccess.clear(); request.BudgetBytes = 0;
    request.StructuredPayloads = true; request.CommandInvocation = 85;
    request.Grant = Grant();
    auto group = runtime->BeginTaskGroup(request);
    Require(group.IsSuccess(), "Drop retirement group failed");
    request.CodeLifetime.reset(); pin.reset();
    auto caller = std::make_unique<Payload>(Payload{probe});
    AsyncTaskRequest task;
    task.Payload = {caller.get(), &Payload::Drop, sizeof(Payload)};
    task.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Succeeded; };
    auto submitted = runtime->Submit(group.Value(), task);
    Require(submitted.IsSuccess(), "Drop retirement payload failed");
    static_cast<void>(caller.release());
    Require(runtime->Join(group.Value()).IsSuccess(), "Drop retirement business use failed");
    const auto start = std::chrono::steady_clock::now();
    RequireError(runtime->ReleaseTaskGroup(group.Value()), "async.task_payload_retirement_pending");
    Require(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "Release ran module Drop synchronously");
    until([&] { return probe->Entered.load(); }, "reserved cleanup did not run Drop");
    Require(probe->Thread != std::this_thread::get_id() && !weakPin.expired(), "Drop lost its worker or code pin");
    auto visible = runtime->Query(group.Value());
    Require(visible && visible.Value().PayloadCleanupPending && visible.Value().Owner == request.Owner &&
                visible.Value().ExecutionSet == request.ExecutionSet && visible.Value().PlanGeneration == request.PlanGeneration &&
                visible.Value().Partition == request.Partition && visible.Value().World == request.World,
            "running Drop disappeared from its full retirement identity");
    RequireError(runtime->ReclaimPayload(submitted.Value(), {85, {}}), "async.task_reclaim_unauthorized");
    RequireError(runtime->ReleaseTaskGroup(group.Value()), "async.task_payload_retirement_pending");
    auto prepare = runtime->PrepareQuiesce(request.Owner, request.World);
    Require(prepare && runtime->CommitQuiesce(prepare.Value()), "quiesce lost the Drop owner");
    auto pumped = runtime->PumpRetirement(request.Owner, request.World);
    Require(pumped.RemainingBlockers != 0 && runtime->HasRetirementBlocker(request.Owner, request.World) &&
                ledger->Snapshot()[0].WorkBytes == 96 + sizeof(Payload) && probe->Drops == 0,
            "pump lost in-flight Drop or refunded payload/base early");
    runtime.reset(); // must retain, not synchronously execute/wait for Drop
    Require(!weakPin.expired() && probe->Drops == 0, "Shutdown bypassed Drop physical lifetime");
    {
        AsyncTaskGroupRuntime independent(97005);
        auto group = independent.BeginTaskGroup(TaskGroupRequest(std::make_shared<int>(5)));
        Require(group && independent.Join(group.Value()).IsSuccess(), "independent owner was blocked by retained Drop");
        Require(independent.PumpRetirement().RemainingBlockers == 0, "independent owner could not pump");
    }
    probe->Release = true;
    until([&] { return probe->Drops == 1 && weakPin.expired() && ledger->Snapshot().empty(); },
          "returned Drop did not autonomously retire exactly once");
}

struct BlockingCommand final {
    std::atomic<bool>* Started = nullptr;
    std::atomic<bool>* Release = nullptr;
};

struct ReleaseAndJoin final {
    std::atomic<bool>& Release;
    std::thread& Thread;
    ~ReleaseAndJoin() {
        Release.store(true, std::memory_order_release);
        if (Thread.joinable()) Thread.join();
    }
};

CommandResult RunBlockingCommand(
    void* storage, CommandRunContext&) noexcept {
    auto& command = *static_cast<BlockingCommand*>(storage);
    command.Started->store(true, std::memory_order_release);
    while (!command.Release->load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    return CommandResult::Success();
}

void TestActiveExecutionSetConcurrentExecuteFailsClosed(Executor& executor) {
    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    auto fixture = MakeAsyncPlanFixture();
    fixture.Commands.Nodes[0].Command.Name =
        "Async.OperationGate.Blocking";
    fixture.Commands.Nodes[0].Command.Instance =
        std::make_shared<BlockingCommand>(
        BlockingCommand{&started, &release});
    fixture.Commands.Nodes[0].Command.Invoke = &RunBlockingCommand;
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "operation-gate unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "operation-gate plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "operation-gate plan did not partition");
    auto partition = executor.Compile(partitions.Value().front());
    Require(partition.IsSuccess(), "operation-gate graph did not compile");
    ActiveExecutionSet execution{7, {std::move(partition).Value()}};

    ExecutionReport first;
    std::thread executing([&] {
        first = executor.Execute(execution, ScopeExecutionSnapshot{});
    });
    ReleaseAndJoin cleanup{release, executing};
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!started.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    Require(started.load(std::memory_order_acquire),
            "operation-gate command did not enter Run");
    const auto rejected = executor.Execute(execution, ScopeExecutionSnapshot{});
    Require(rejected.CoreFatal && rejected.ConcurrentOperationRejected &&
                rejected.Executed == 0 && rejected.Issues.empty() &&
                rejected.StopReason == ExecutionStopReason::OperationClaimRejected,
            "concurrent ActiveExecutionSet Execute did not fail closed");
    release.store(true, std::memory_order_release);
    executing.join();
    Require(!first.CoreFatal && first.Executed == 1 &&
                execution.CurrentOperation() == ActiveExecutionOperation::Idle,
            "the owning Execute did not release the operation gate");
    Require(!executor.Execute(execution, {}).CoreFatal,
            "operation claim rejection prevented later execution");
}

void TestSharedPartitionExecutionIdentityClaim(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    fixture.Probe->IdentityOnly = true;
    fixture.Probe->BlockProducer = true;
    fixture.Publication.AsyncTriggers.clear();
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "shared-partition identity unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "shared-partition identity plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess() && partitions.Value().size() == 1,
            "shared-partition identity plan did not partition");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "shared-partition identity graph did not compile");
    auto partition = compiled.Value();
    ActiveExecutionSet oldExecution{7, {partition}};
    ActiveExecutionSet replacement{9, {partition}};

    ExecutionReport first;
    std::thread executing([&] {
        first = executor.Execute(oldExecution, ScopeExecutionSnapshot{});
    });
    ReleaseAndJoin cleanup{fixture.Probe->ReleaseProducer, executing};
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!fixture.Probe->ProducerEntered.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    Require(fixture.Probe->ProducerEntered.load(std::memory_order_acquire),
            "shared-partition producer did not enter its callback");

    const auto rejected =
        executor.Execute(replacement, ScopeExecutionSnapshot{});
    Require(rejected.CoreFatal && rejected.ConcurrentOperationRejected &&
                rejected.Issues.empty() &&
                rejected.StopReason == ExecutionStopReason::PartitionClaimRejected &&
                rejected.Executed == 0 && replacement.ExecutionIdentity != 0 &&
                replacement.ExecutionIdentity != oldExecution.ExecutionIdentity,
            "shared-partition replacement execution did not fail closed");
    fixture.Probe->ReleaseProducer.store(true, std::memory_order_release);
    executing.join();

    Require(!first.CoreFatal && first.Executed == 3,
            "owning shared-partition execution did not complete");
    for (std::size_t index = 0; index < 3; ++index) {
        Require(
            fixture.Probe->ExecutionSets[index].load(
                std::memory_order_acquire) == oldExecution.ExecutionIdentity &&
                fixture.Probe->PlanGenerations[index].load(
                    std::memory_order_acquire) == oldExecution.PlanGeneration &&
                fixture.Probe->Partitions[index].load(
                    std::memory_order_acquire) == partition->Id().Value,
            "a rejected shared-partition execution overwrote the owning Epoch identity");
    }
    Require(!executor.Execute(replacement, {}).CoreFatal,
            "shared partition rejection prevented later execution");
}

void TestFixedExecutionStopReasons(Executor& executor) {
    const auto check = [&](ActiveExecutionSet& execution, ExecutionStopReason reason) {
        const auto report = executor.Execute(execution, {});
        Require(report.CoreFatal && report.Issues.empty() &&
                    !report.ConcurrentOperationRejected && report.StopReason == reason,
                "invalid execution lost its precise no-issue structural reason");
        Require(execution.CurrentOperation() == ActiveExecutionOperation::Idle,
                "invalid execution retained its operation claim");
    };
    ActiveExecutionSet invalid;
    check(invalid, ExecutionStopReason::PlanGenerationUnavailable);
    invalid.PlanGeneration = 1;
    check(invalid, ExecutionStopReason::EmptyPartitions);
    invalid.Partitions.push_back(nullptr);
    check(invalid, ExecutionStopReason::NullPartition);

    auto fixture = MakeAsyncPlanFixture();
    fixture.Probe->IdentityOnly = true;
    fixture.Publication.AsyncTriggers.clear();
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "structural reason unit did not build");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "structural reason plan did not build");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions && partitions.Value().size() == 1, "structural reason partition missing");
    auto compiled = executor.Compile(partitions.Value().front());
    Require(compiled.IsSuccess(), "structural reason partition did not compile");
    invalid.Partitions = {compiled.Value(), compiled.Value()};
    check(invalid, ExecutionStopReason::DuplicatePartition);
    invalid.Partitions.pop_back();
    Require(!executor.Execute(invalid, {}).CoreFatal, "valid partition did not recover");

    auto graph = executor.Compile(fixture.Commands, AmbiguousAccessPolicy::Reject);
    Require(graph.IsSuccess(), "structural reason graph did not compile");
    auto retained = std::move(graph.Value());
    const auto emptyGraph = executor.Execute(graph.Value(), {});
    Require(emptyGraph.CoreFatal && emptyGraph.Issues.empty() &&
                emptyGraph.StopReason == ExecutionStopReason::GraphUnavailable,
            "moved-from graph lost its no-issue reason");
}

template<class Write>
std::string CaptureHostFailure(Write&& write) {
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(std::tmpfile(), &std::fclose);
    Require(file != nullptr, "could not capture Host diagnostic output");
    write(file.get());
    std::rewind(file.get());
    std::string output;
    std::array<char, 1024> buffer{};
    for (auto count = std::fread(buffer.data(), 1, buffer.size(), file.get()); count;
         count = std::fread(buffer.data(), 1, buffer.size(), file.get()))
        output.append(buffer.data(), count);
    return output;
}

void TestHostFailurePagination() {
    const auto emit = [](EventLog& events, Severity level, const char* code) {
        Require(events.EmitKernel([&] {
            return Event::Create(level, DiagnosticPhase::Execute,
                KernelDiagnosticProducer(MakeTypeId("test.host.failure")), code, "diagnostic", {});
        }), "could not create Host pagination event");
    };
    const auto format = [](EventLog& events) {
        return CaptureHostFailure([&](std::FILE* file) {
            bootstrap::detail::WriteFailureEvents(file, 1, nullptr,
                [&] { return events.Stats(); },
                [&](auto cursor, auto count) { return events.Reader().Snapshot(cursor, count); });
        });
    };
    {
        EventLog events;
        for (int i = 0; i < 64; ++i) emit(events, Severity::Info, "test.info");
        emit(events, Severity::CoreFatal, "test.second_page");
        const auto output = format(events);
        Require(output.find("event=65 test.second_page") != std::string::npos &&
                    output.find("complete=1 gap=0 more=0") != std::string::npos &&
                    output.find("pages=2 read=65 printed=1") != std::string::npos,
                "Host lost an error after the first 64 informational events");
    }
    {
        EventLog events;
        for (int i = 0; i < 513; ++i) emit(events, Severity::Info, "test.info");
        emit(events, Severity::CoreFatal, "test.after_read_limit");
        const auto output = format(events);
        Require(output.find("pages=8 read=512 printed=0") != std::string::npos &&
                    output.find("complete=0 gap=0 more=1") != std::string::npos,
                "Host did not bound total reads or acknowledge an unread tail");
    }
    {
        EventLog events;
        for (int i = 0; i < 65; ++i) emit(events, Severity::RecoverableError, "test.error");
        const auto output = format(events);
        Require(output.find("pages=2 read=65 printed=64") != std::string::npos &&
                    output.find("outputLimited=1") != std::string::npos &&
                    output.find("complete=0") != std::string::npos,
                "Host output limit was unbounded or presented as complete");
    }
    for (int failure = 0; failure < 3; ++failure) {
        SchedulerRunReport fatal;
        fatal.CoreFatal = true;
        fatal.StopReason = ExecutionStopReason::OperationClaimRejected;
        fatal.FatalEpoch = 9;
        const auto output = CaptureHostFailure([&](std::FILE* file) {
            bootstrap::detail::WriteFailureEvents(file, 1, &fatal,
                [] { EventLogStats stats; stats.NextRevision = 2; return stats; },
                [&](auto, auto) -> DiagnosticSnapshot {
                    if (failure == 1) throw std::bad_alloc();
                    DiagnosticSnapshot page;
                    page.Complete = failure != 2;
                    page.BudgetRejectedCount = failure == 2 ? 1 : 0;
                    return page; // cursor remains 1: no progress
                });
        });
        Require(output.find("reason=operation_claim_rejected fatalEpoch=9") != std::string::npos &&
                    output.find("pages=1 read=0 printed=0") != std::string::npos &&
                    output.find("complete=0") != std::string::npos &&
                    output.find(failure == 0 ? "stalled=1" : "snapshotFailed=1") != std::string::npos,
                "Host lost fixed reason or did not bound failed/no-progress snapshots");
    }
    {
        const auto output = CaptureHostFailure([&](std::FILE* file) {
            bootstrap::detail::WriteFailureEvents(file, 1, nullptr,
                [] { EventLogStats stats; stats.NextRevision = 3; return stats; },
                [](auto, auto) {
                    DiagnosticSnapshot page;
                    page.RevisionGap = true;
                    page.ContinuationRevision = 3;
                    return page;
                });
        });
        Require(output.find("complete=0 gap=1 more=0") != std::string::npos,
                "reaching window end hid missing revisions");
    }
    {
        EventLog events;
        emit(events, Severity::CoreFatal, "test.original");
        const auto output = CaptureHostFailure([&](std::FILE* file) {
            bootstrap::detail::WriteFailureEvents(file, 1, nullptr,
                [&] { return events.Stats(); },
                [&](auto cursor, auto count) {
                    emit(events, Severity::CoreFatal, "test.after_window");
                    return events.Reader().Snapshot(cursor, count);
                });
        });
        Require(output.find("test.original") != std::string::npos &&
                    output.find("test.after_window") == std::string::npos &&
                    output.find("end=2 complete=1 gap=0 more=0") != std::string::npos,
                "Host chased or printed events beyond the fixed revision window");
    }
}

void TestSchedulerFixedFailureReachesHost(Executor& executor) {
    auto fixture = MakeAsyncPlanFixture();
    fixture.Probe->IdentityOnly = true;
    fixture.Publication.AsyncTriggers.clear();
    auto unit = BuildAsyncUnit(fixture);
    Require(unit.IsSuccess(), "Host failure chain unit failed");
    auto plan = BuildAsyncPlan(unit.Value());
    Require(plan.IsSuccess(), "Host failure chain plan failed");
    EventLog events;
    Scheduler scheduler(executor, events);
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(SchedulerEpochBoundaryHandler{
        &scheduler, [](void*) noexcept {}, [](void*) noexcept {}, {}, [](void*) noexcept { return true; }})),
        "Host failure chain boundary failed");
    auto ticket = scheduler.SubmitPlan(plan.Value());
    Require(ticket.IsSuccess(), "Host failure chain submission failed");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Ready &&
                scheduler.QueuePublication(ticket.Value()), "Host failure chain publication failed");
    auto initial = scheduler.Run(1);
    Require(initial && !initial.Value().CoreFatal, "Host failure chain initial run failed");
    auto quiesce = scheduler.PrepareAsyncQuiesce();
    Require(quiesce && quiesce.Value()->ExecutionOwner, "Host failure chain missing execution owner");
    auto execution = quiesce.Value()->ExecutionOwner;
    Require(static_cast<bool>(scheduler.AbortAsyncQuiesce(quiesce.Value())), "Host failure chain abort failed");
    Require(execution->TryBeginOperation(ActiveExecutionOperation::Executing), "could not hold operation gate");
    // No other thread mutates execution here. Reject real event recording to
    // prove the real Scheduler report, not a synthetic event, reaches Host.
    const auto failed = [&] {
        struct Restore final {
            ActiveExecutionSet& Execution;
            ~Restore() {
                event_log_test::SetStorageFailureHook(nullptr);
                Execution.EndOperation(ActiveExecutionOperation::Executing);
            }
        } restore{*execution};
        event_log_test::SetStorageFailureHook(+[]() noexcept { return true; });
        return scheduler.Run(1);
    }();
    Require(failed && failed.Value().CoreFatal &&
                failed.Value().StopReason == ExecutionStopReason::OperationClaimRejected &&
                failed.Value().FatalEpoch == 2 && events.Stats().FailedEmitCount != 0,
            "real Scheduler lost its fixed reason/Epoch when EventLog rejected storage");
    const auto output = CaptureHostFailure([&](std::FILE* file) {
        bootstrap::detail::WriteFailureEvents(file, 1, &failed.Value(),
            [&] { return events.Stats(); },
            [&](auto cursor, auto count) { return events.Reader().Snapshot(cursor, count); });
    });
    Require(output.find("reason=operation_claim_rejected fatalEpoch=2") != std::string::npos &&
                output.find("complete=0") != std::string::npos,
            "Host formatter lost actual Scheduler reason after event failure");
    const auto recovered = scheduler.Run(1);
    Require(recovered && !recovered.Value().CoreFatal &&
                recovered.Value().StopReason == ExecutionStopReason::None && recovered.Value().FatalEpoch == 0,
            "diagnostic failure changed Scheduler recovery");
}

struct TaskRetirementObservation final {
    std::size_t Attempts = 0, WorkReaped = 0;
    AsyncRetirementPumpReport First, Last;
    AsyncTaskGroupRuntimeSnapshot FirstPhysical, LastPhysical;
    bool HasBlocker = true;
};

template<class Pump, class Blocker, class Physical, class Tail>
TaskRetirementObservation ObserveReleasedTaskRetirement(
    std::size_t expected, Pump pump, Blocker blocker, Physical physical, Tail tail) {
    TaskRetirementObservation observed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    do {
        observed.Last = pump(); // Each call keeps its original runtime Join bound.
        ++observed.Attempts;
        observed.WorkReaped += observed.Last.WorkReaped;
        observed.HasBlocker = blocker();
        if (observed.Attempts == 1) {
            observed.First = observed.Last;
            observed.FirstPhysical = physical();
        }
        if (observed.WorkReaped > expected ||
            (observed.WorkReaped == expected && observed.Last.RemainingBlockers == 0 &&
             !observed.HasBlocker && tail())) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    observed.LastPhysical = physical();
    return observed;
}

std::string DescribeTaskRetirement(const TaskRetirementObservation& observed) {
    std::ostringstream out;
    out << "window_ms=1000 attempts=" << observed.Attempts
        << " cumulative_reaped=" << observed.WorkReaped
        << " first=" << observed.First.WorkReaped << ',' << observed.First.BorrowBlocked
        << ',' << observed.First.RemainingBlockers
        << " last=" << observed.Last.WorkReaped << ',' << observed.Last.BorrowBlocked
        << ',' << observed.Last.RemainingBlockers
        << " has_blocker=" << observed.HasBlocker
        << " physical_first=" << observed.FirstPhysical.Groups.size() << ','
        << observed.FirstPhysical.PhysicalShells << ',' << observed.FirstPhysical.PhysicalOwners
        << ',' << observed.FirstPhysical.ActiveDispatchers
        << " physical_last=" << observed.LastPhysical.Groups.size() << ','
        << observed.LastPhysical.PhysicalShells << ',' << observed.LastPhysical.PhysicalOwners
        << ',' << observed.LastPhysical.ActiveDispatchers;
    return out.str();
}

void TestSharedWorkerArenaRetiresEveryPartition(Executor& executor) {
    auto left = MakeAsyncPlanFixture();
    auto right = MakeAsyncPlanFixture();
    right.Id = PlanUnitId{MakeTypeId("test.async.plan.unit"), 1, 2};
    right.Commands.SourceHost = 200;
    for (auto& node : right.Commands.Nodes) {
        node.Id = Node(200, node.Id.Origin.Slot);
        node.Command.Owner = Owner();
    }
    for (auto& access : right.Commands.Accesses) {
        access.Command = Node(200, 1).Origin;
        access.Key.Provider = 2;
        access.Boundary = {{Node(200, 1)}, {Node(200, 1)}};
        access.Consumer = 200;
    }
    right.Commands.CheckPoints.clear();
    right.Commands.Placements.clear();
    const auto rightRelease =
        ScopedCheckPoint{200, MakeTypeId("test.async.plan.release")};
    right.Commands.CheckPoints.push_back(ScopedCheckPointDefinition{
        rightRelease, "async-plan-release-right", {}, {}});
    right.Commands.Placements.push_back(CommandCheckPointPlacement{
        {{Node(200, 1)}, {Node(200, 1)}}, {rightRelease}, {}});
    right.Commands.Placements.push_back(CommandCheckPointPlacement{
        {{Node(200, 2)}, {Node(200, 2)}}, {}, {rightRelease}});
    right.Commands.Placements.push_back(CommandCheckPointPlacement{
        {{Node(200, 3)}, {Node(200, 3)}}, {}, {rightRelease}});
    right.Publication.AsyncTriggers.front().Producer = Node(200, 1);
    right.Publication.AsyncTriggers.front().ReleaseCheckPoint = rightRelease;
    for (auto& target : right.Publication.AsyncTriggers.front().Targets) {
        target.Target = Node(200, target.Target.Origin.Slot);
    }
    right.Publication.ModulePins.front().Owner = Owner();

    auto leftUnit = BuildAsyncUnit(left);
    auto rightUnit = BuildAsyncUnit(right);
    Require(leftUnit.IsSuccess() && rightUnit.IsSuccess(),
            "shared WorkerArena partition units did not build");
    RuntimePlanSnapshotBuilder builder;
    Require(builder.AddUnit(leftUnit.Value()).IsSuccess() &&
                builder.AddUnit(rightUnit.Value()).IsSuccess(),
            "shared WorkerArena partition units did not enter the snapshot");
    auto plan = builder.Finish(7, ExecutionPlanVersion{1, 1, 1});
    Require(plan.IsSuccess(), "shared WorkerArena partition snapshot failed");
    auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
    Require(partitions.IsSuccess() && partitions.Value().size() == 2,
            "shared WorkerArena probe did not produce two partitions");
    auto leftCompiled = executor.Compile(partitions.Value()[0]);
    auto rightCompiled = executor.Compile(partitions.Value()[1]);
    Require(leftCompiled.IsSuccess() && rightCompiled.IsSuccess(),
            "shared WorkerArena partitions did not compile");
    auto leftPartition = leftCompiled.Value();
    auto rightPartition = rightCompiled.Value();
    Require(leftPartition->TaskGroups() == rightPartition->TaskGroups(),
            "compiled partitions did not share the Executor WorkerArena");

    // The original group code owner also retains this fixture's callback data.
    // A failed finite observation cannot leave a task pointing into its stack.
    auto runs = std::make_shared<std::atomic<std::size_t>>(0);
    const auto makeRequest = [runs](std::uint64_t partition) {
        auto request = TaskGroupRequest(runs);
        request.ParentCommand = LogicalCommandId{500, 1, 1};
        request.ExecutionSet = 44;
        request.PlanGeneration = 7;
        request.Partition = partition;
        return request;
    };
    auto leftGroup = leftPartition->TaskGroups()->BeginTaskGroup(
        makeRequest(leftPartition->Id().Value));
    auto rightGroup = rightPartition->TaskGroups()->BeginTaskGroup(
        makeRequest(rightPartition->Id().Value));
    Require(leftGroup.IsSuccess() && rightGroup.IsSuccess(),
            "both shared WorkerArena TaskGroups did not begin");
    Require(leftPartition->TaskGroups()
                ->Submit(leftGroup.Value(), CounterTaskRequest(*runs, 0, 8))
                .IsSuccess() &&
                rightPartition->TaskGroups()
                    ->Submit(rightGroup.Value(),
                             CounterTaskRequest(*runs, 8, 16))
                    .IsSuccess(),
            "both shared WorkerArena TaskGroups did not submit");
    const auto taskDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (runs->load(std::memory_order_relaxed) != 2 &&
           std::chrono::steady_clock::now() < taskDeadline) {
        std::this_thread::yield();
    }
    Require(runs->load(std::memory_order_relaxed) == 2,
            "both shared WorkerArena tasks did not execute");

    ActiveExecutionSet execution{7, {leftPartition, rightPartition}};
    execution.ExecutionIdentity = 44;
    const auto retired = ObserveReleasedTaskRetirement(2,
        [&] { return execution.PumpAsyncRetirement(Owner(), World()); },
        [&] { return execution.HasAsyncRetirementBlocker(Owner(), World()); },
        [&] { return leftPartition->TaskGroups()->Snapshot(); }, [] { return true; });
    const auto detail = DescribeTaskRetirement(retired);
    std::cout << "Shared arena retirement: execution=44 plan=7 left=" << leftPartition->Id().Value
              << " right=" << rightPartition->Id().Value << ' ' << detail << '\n';
    Require(runs->load(std::memory_order_relaxed) == 2 &&
                retired.WorkReaped == 2 && retired.Last.RemainingBlockers == 0 &&
                !retired.HasBlocker &&
                !execution.HasAsyncRetirementBlocker(Owner(), World()),
            "shared WorkerArena retirement skipped a later partition: runs=" +
                std::to_string(runs->load(std::memory_order_relaxed)) + ", " + detail);
}

void TestBoundedRetirementForNonCooperativeTask() {
    struct State {
        std::atomic<bool> Started{false}, Release{false}, Returned{false}, PayloadSawCode{false};
        std::atomic<std::size_t> Calls{0}, PayloadDestroyed{0}, CodeDestroyed{0};
        std::weak_ptr<const void> Code;
    };
    struct Storage {
        explicit Storage(std::shared_ptr<State> state) : Flags(std::move(state)),
            Task{&Flags->Started, &Flags->Release, &Flags->Returned} {}
        ~Storage() {
            Flags->PayloadSawCode.store(!Flags->Code.expired(), std::memory_order_release);
            Flags->PayloadDestroyed.fetch_add(1, std::memory_order_release);
        }
        std::shared_ptr<State> Flags;
        NonCooperativeTask Task;
    };
    auto flags = std::make_shared<State>();
    AsyncTaskGroupRuntimeConfig config;
    config.MaxJoinNanoseconds = 2'000'000;
    config.WorkerConcurrency = 1;
    AsyncTaskGroupRuntime runtime(72, config);
    struct ReleaseOnExit {
        std::shared_ptr<State> Flags;
        ~ReleaseOnExit() { Flags->Release.store(true, std::memory_order_release); }
    } releaseOnExit{flags};
    auto lifetime = std::shared_ptr<const void>(new int(28), [flags](const void* value) {
        delete static_cast<const int*>(value);
        flags->CodeDestroyed.fetch_add(1, std::memory_order_release);
    });
    flags->Code = lifetime;
    auto group = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(group.IsSuccess(), "non-cooperative group did not begin");
    AsyncTaskRequest task;
    task.Instance = std::make_shared<Storage>(flags);
    task.Invoke = [](void* storage, const AsyncTaskContext& context) noexcept {
        auto& value = *static_cast<Storage*>(storage);
        value.Flags->Calls.fetch_add(1, std::memory_order_relaxed);
        return RunNonCooperativeTask(&value.Task, context);
    };
    Require(runtime.Submit(group.Value(), std::move(task)).IsSuccess(),
            "non-cooperative task did not submit");
    const auto start = std::chrono::steady_clock::now();
    while (!flags->Started.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() - start <
               std::chrono::milliseconds(100)) {
        std::this_thread::yield();
    }
    Require(flags->Started.load(std::memory_order_acquire),
            "non-cooperative task did not start");
    const auto retirementStart = std::chrono::steady_clock::now();
    const auto blocked = runtime.PumpRetirement(Owner(), World());
    const auto elapsed = std::chrono::steady_clock::now() - retirementStart;
    Require(blocked.BorrowBlocked != 0 && blocked.RemainingBlockers != 0 &&
                runtime.HasRetirementBlocker(Owner(), World()) &&
                elapsed < std::chrono::milliseconds(100),
            "non-cooperative retirement exceeded its bounded Join budget: reaped=" +
                std::to_string(blocked.WorkReaped) + ", borrowed=" + std::to_string(blocked.BorrowBlocked) +
                ", remaining=" + std::to_string(blocked.RemainingBlockers));
    auto prepared = runtime.PrepareQuiesce(Owner(), World());
    Require(prepared.IsSuccess(),
            "non-cooperative retirement Quiesce did not prepare");
    auto committed = runtime.CommitQuiesce(prepared.Value());
    Require(committed.IsSuccess() && committed.Value().AdmissionClosed &&
                committed.Value().RemainingBlockers != 0,
            "non-cooperative Quiesce did not enter CommittedRetiring");
    RequireError(
        runtime.BeginTaskGroup(TaskGroupRequest(lifetime)),
        "async.task_group_quiesced");
    RequireError(runtime.AbortQuiesce(prepared.Value()), "async.task_group_quiesce_token_stale");
    const auto identity = runtime.Query(group.Value());
    Require(identity.IsSuccess(), "blocked original group lost its identity before release");
    lifetime.reset();
    Require(!flags->Code.expired() && flags->PayloadDestroyed == 0 && flags->Calls == 1,
            "blocked original task lost its payload/code owner or replayed its callback");
    flags->Release.store(true, std::memory_order_release);
    const auto settled = ObserveReleasedTaskRetirement(1,
        [&] { return runtime.PumpRetirement(Owner(), World()); },
        [&] { return runtime.HasRetirementBlocker(Owner(), World()); },
        [&] { return runtime.Snapshot(); },
        [&] { return flags->PayloadDestroyed == 1 && flags->CodeDestroyed == 1 &&
                     runtime.Snapshot().PhysicalOwners == 0; });
    const auto detail = DescribeTaskRetirement(settled);
    std::cout << "Bounded retirement observation: join_ns=" << config.MaxJoinNanoseconds
              << " provider=" << settled.LastPhysical.Provider << " group=" << group.Value().Index
              << ':' << group.Value().Generation << " owner=" << identity.Value().Owner.Module.Index
              << ':' << identity.Value().Owner.Module.Generation << ':' << identity.Value().Owner.CodeGeneration
              << " scope=" << static_cast<unsigned>(identity.Value().World.Kind) << ':'
              << identity.Value().World.Identity << ':' << identity.Value().World.Generation
              << " execution=" << identity.Value().ExecutionSet << " plan=" << identity.Value().PlanGeneration
              << " partition=" << identity.Value().Partition << ' ' << detail
              << " calls=" << flags->Calls.load() << " body_returned=" << flags->Returned.load()
              << " payload_destroyed=" << flags->PayloadDestroyed.load()
              << " code_destroyed=" << flags->CodeDestroyed.load() << '\n';
    Require(blocked.WorkReaped + settled.WorkReaped == 1 && settled.Last.RemainingBlockers == 0 &&
                !settled.HasBlocker && !runtime.HasRetirementBlocker(Owner(), World()) &&
                settled.LastPhysical.PhysicalShells == 0 && settled.LastPhysical.PhysicalOwners == 0 &&
                !runtime.Query(group.Value()) && flags->Calls == 1 && flags->Returned &&
                flags->PayloadDestroyed == 1 && flags->PayloadSawCode && flags->CodeDestroyed == 1 &&
                flags->Code.expired(),
            "bounded retirement blocker did not settle after actual physical exit: " + detail);
}

void TestRetainedArenaHostPolicyConfiguration() {
    AsyncRetainedArenaHostPolicy policy;
    policy.Capacity = 128;
    policy.ServicePollNanoseconds = 1'000'000;
    policy.MaxFinalizeAttempts = 64;
    policy.ServiceEnabled = true;
    auto configured =
        AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(policy);
    Require(configured.IsSuccess(),
            "retained arena Host policy did not configure");
    const auto snapshot =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(snapshot.Capacity == policy.Capacity && snapshot.Capacity > 64 &&
                snapshot.PolicyRevision != 0 &&
                snapshot.ServicePollNanoseconds ==
                    policy.ServicePollNanoseconds &&
                snapshot.MaxFinalizeAttempts == policy.MaxFinalizeAttempts &&
                snapshot.ServiceEnabled,
            "retained arena Host policy was not observable");

    auto invalid = policy;
    invalid.Capacity = 0;
    RequireError(
        AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(invalid),
        "async.retained_arena_policy_invalid");
    invalid = policy;
    invalid.Capacity = 65'537;
    RequireError(
        AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(invalid),
        "async.retained_arena_policy_invalid");
    invalid = policy;
    invalid.MaxFinalizeAttempts = 0;
    RequireError(
        AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(invalid),
        "async.retained_arena_policy_invalid");
    invalid = policy;
    invalid.ServicePollNanoseconds = 100'000'001;
    RequireError(
        AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(invalid),
        "async.retained_arena_policy_invalid");
    {
        AsyncTaskGroupRuntime runtime(7);
        const auto idleBefore =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto idleAfter =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        Require(idleAfter.PumpPasses == idleBefore.PumpPasses,
                "idle retained service scanned without resident work");
        auto busy = policy;
        ++busy.Capacity;
        RequireError(
            AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(busy),
            "async.retained_arena_policy_busy");
    }
    const auto settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(settled.LiveRuntimes == 0 && settled.RetiringRuntimes == 0 &&
                settled.BackgroundWorkers == 1 &&
                !settled.ServiceJoinInProgress && !settled.FinalizeInProgress &&
                !settled.OneTbbFinalized,
            "retained arena Host policy did not preserve its sleeping service "
            "owner");
}

AsyncRetainedArenaRegistrySnapshot WaitForRetainedHostIdle() {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    AsyncRetainedArenaRegistrySnapshot snapshot;
    do {
        snapshot = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        if (snapshot.LiveRuntimes == 0 && snapshot.RetiringRuntimes == 0 &&
            snapshot.Reserved == 0 && snapshot.Resident == 0) {
            return snapshot;
        }
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error(
        "retained Host did not autonomously reach idle: live=" +
        std::to_string(snapshot.LiveRuntimes) +
        ", retiring=" + std::to_string(snapshot.RetiringRuntimes) +
        ", reserved=" + std::to_string(snapshot.Reserved) +
        ", resident=" + std::to_string(snapshot.Resident));
}

void TestRetainedWorkerArenaEventuallyReaps() {
    const auto before = WaitForRetainedHostIdle();
    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    {
        AsyncTaskGroupRuntimeConfig config;
        config.MaxJoinNanoseconds = 2'000'000;
        config.WorkerConcurrency = 1;
        auto runtime = std::make_unique<AsyncTaskGroupRuntime>(79, config);
        auto lifetime = std::make_shared<int>(32);
        auto group = runtime->BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(), "retained arena group did not begin");
        AsyncTaskRequest task;
        task.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&started, &release});
        task.Invoke = &RunNonCooperativeTask;
        Require(runtime->Submit(group.Value(), std::move(task)).IsSuccess(),
                "retained arena task did not submit");
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (!started.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        Require(started.load(std::memory_order_acquire),
                "retained arena task did not enter its callback");
    }
    const auto retained =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(retained.Resident == before.Resident + 1 &&
                retained.Retained == before.Retained + 1 &&
                retained.CapacityFailures == before.CapacityFailures &&
                retained.BackgroundWorkers == 1 && retained.WorkerStarts >= 1,
            "WorkerArena timeout was not retained in the bounded registry: "
            "resident=" +
                std::to_string(retained.Resident) +
                ", before=" + std::to_string(before.Resident) +
                ", workers=" + std::to_string(retained.BackgroundWorkers) +
                ", starts=" + std::to_string(retained.WorkerStarts));

    release.store(true, std::memory_order_release);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    AsyncRetainedArenaRegistrySnapshot settled;
    do {
        settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        if (settled.Resident == before.Resident &&
            settled.LiveRuntimes == before.LiveRuntimes) {
            break;
        }
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(settled.Resident == before.Resident &&
                settled.Reserved == before.Reserved &&
                settled.BackgroundWorkers == 1 &&
                settled.WorkerStops == before.WorkerStops &&
                settled.ServiceFailures == before.ServiceFailures &&
                settled.Reaped >= before.Reaped + 1,
            "service-thread WorkerArena reap did not preserve Host ownership");
}

void TestRetainedArenaConcurrentReservationAndRecovery() {
    constexpr std::size_t RuntimeCount = 24;
    const auto before = WaitForRetainedHostIdle();
    Require(before.Capacity >= RuntimeCount,
            "retained arena Host policy is too small for concurrency test");
    oneapi::tbb::global_control parallelism(
        oneapi::tbb::global_control::max_allowed_parallelism, RuntimeCount + 1);
    auto started = std::make_unique<std::atomic<bool>[]>(RuntimeCount);
    auto release = std::make_unique<std::atomic<bool>[]>(RuntimeCount);
    auto lifetime = std::make_shared<int>(73);
    std::vector<std::unique_ptr<AsyncTaskGroupRuntime>> runtimes;
    std::vector<AsyncTaskGroupHandle> groups;
    runtimes.reserve(RuntimeCount);
    groups.reserve(RuntimeCount);
    for (std::size_t index = 0; index < RuntimeCount; ++index) {
        started[index].store(false, std::memory_order_relaxed);
        release[index].store(false, std::memory_order_relaxed);
        AsyncTaskGroupRuntimeConfig config;
        config.MaxJoinNanoseconds = 1'000'000;
        config.WorkerConcurrency = 1;
        auto runtime =
            std::make_unique<AsyncTaskGroupRuntime>(20'000 + index, config);
        auto request = TaskGroupRequest(
            lifetime, {},
            WorldHandle{static_cast<std::uint32_t>(index + 1), 3});
        request.Owner.Module.Generation = static_cast<std::uint32_t>(index + 1);
        request.Owner.CodeGeneration = index + 11;
        request.ExecutionSet = 30'000 + index;
        request.PlanGeneration = 40'000 + index;
        request.Partition = 50'000 + index;
        auto group = runtime->BeginTaskGroup(std::move(request));
        Require(group.IsSuccess(),
                "concurrent retained TaskGroup did not begin");
        groups.push_back(group.Value());
        runtimes.push_back(std::move(runtime));
    }

    std::latch ready(RuntimeCount);
    std::latch startSubmissions(1);
    std::atomic<std::size_t> accepted{0};
    std::vector<std::thread> submitters;
    submitters.reserve(RuntimeCount);
    for (std::size_t index = 0; index < RuntimeCount; ++index) {
        submitters.emplace_back([&, index] {
            ready.count_down();
            startSubmissions.wait();
            AsyncTaskRequest task;
            task.Instance = std::make_shared<NonCooperativeTask>(
                NonCooperativeTask{&started[index], &release[index]});
            task.Invoke = &RunNonCooperativeTask;
            if (runtimes[index]->Submit(groups[index], std::move(task))) {
                accepted.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    ready.wait();
    startSubmissions.count_down();
    for (auto &thread : submitters)
        thread.join();
    Require(accepted.load(std::memory_order_acquire) == RuntimeCount,
            "concurrent retained reservations lost an accepted task");

    const auto startDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (;;) {
        std::size_t count = 0;
        for (std::size_t index = 0; index < RuntimeCount; ++index) {
            if (started[index].load(std::memory_order_acquire))
                ++count;
        }
        if (count == RuntimeCount ||
            std::chrono::steady_clock::now() >= startDeadline) {
            if (count != RuntimeCount) {
                for (std::size_t index = 0; index < RuntimeCount; ++index) {
                    release[index].store(true, std::memory_order_release);
                }
            }
            Require(count == RuntimeCount,
                    "concurrent retained callbacks did not all start");
            break;
        }
        std::this_thread::yield();
    }

    std::vector<std::thread> destroyers;
    destroyers.reserve(RuntimeCount);
    for (std::size_t index = 0; index < RuntimeCount; ++index) {
        destroyers.emplace_back([&, index] { runtimes[index].reset(); });
    }
    for (auto &thread : destroyers)
        thread.join();
    const auto retained =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(retained.Resident == before.Resident + RuntimeCount &&
                retained.Reserved == before.Reserved &&
                retained.BackgroundWorkers == 1,
            "concurrent reservation-to-resident transfer was not atomic");

    for (std::size_t index = 0; index < RuntimeCount; ++index) {
        release[index].store(true, std::memory_order_release);
    }
    const auto settleDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < settleDeadline) {
        const auto current =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        if (current.Resident == before.Resident &&
            current.LiveRuntimes == before.LiveRuntimes) {
            break;
        }
        std::this_thread::yield();
    }
    const auto settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(settled.Resident == before.Resident &&
                settled.Reserved == before.Reserved &&
                settled.LiveRuntimes == before.LiveRuntimes &&
                settled.RetiringRuntimes == before.RetiringRuntimes &&
                settled.BackgroundWorkers == 1 &&
                settled.Reaped >= before.Reaped + RuntimeCount,
            "concurrent retained callbacks did not recover Host capacity");
}

void TestRetainedArenaReapDoesNotWaitBehindBlockedCallback() {
    const auto before = WaitForRetainedHostIdle();
    std::atomic<bool> firstStarted{false};
    std::atomic<bool> secondStarted{false};
    std::atomic<bool> firstRelease{false};
    std::atomic<bool> secondRelease{false};
    bool secondReapedPromptly = false;
    AsyncRetainedArenaRegistrySnapshot promptSnapshot;

    {
        oneapi::tbb::global_control parallelism(
            oneapi::tbb::global_control::max_allowed_parallelism, 3);
        AsyncTaskGroupRuntimeConfig firstConfig;
        firstConfig.MaxJoinNanoseconds = 150'000'000;
        firstConfig.WorkerConcurrency = 1;
        AsyncTaskGroupRuntimeConfig secondConfig = firstConfig;
        secondConfig.MaxJoinNanoseconds = 1'000'000;

        auto lifetime = std::make_shared<int>(77);
        auto first =
            std::make_unique<AsyncTaskGroupRuntime>(50'001, firstConfig);
        auto second =
            std::make_unique<AsyncTaskGroupRuntime>(50'002, secondConfig);
        auto firstGroup = first->BeginTaskGroup(TaskGroupRequest(lifetime));
        auto secondGroup = second->BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(firstGroup.IsSuccess() && secondGroup.IsSuccess(),
                "retained head-of-line TaskGroups did not begin");

        AsyncTaskRequest firstTask;
        firstTask.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&firstStarted, &firstRelease});
        firstTask.Invoke = &RunNonCooperativeTask;
        AsyncTaskRequest secondTask;
        secondTask.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&secondStarted, &secondRelease});
        secondTask.Invoke = &RunNonCooperativeTask;
        Require(first->Submit(firstGroup.Value(), std::move(firstTask)) &&
                    second->Submit(secondGroup.Value(), std::move(secondTask)),
                "retained head-of-line Tasks did not submit");

        const auto startDeadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while ((!firstStarted.load(std::memory_order_acquire) ||
                !secondStarted.load(std::memory_order_acquire)) &&
               std::chrono::steady_clock::now() < startDeadline) {
            std::this_thread::yield();
        }
        if (!firstStarted.load(std::memory_order_acquire) ||
            !secondStarted.load(std::memory_order_acquire)) {
            firstRelease.store(true, std::memory_order_release);
            secondRelease.store(true, std::memory_order_release);
        }
        Require(firstStarted.load(std::memory_order_acquire) &&
                    secondStarted.load(std::memory_order_acquire),
                "retained head-of-line callbacks did not both start");

        first.reset();
        second.reset();
        const auto transferred =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        const bool bothRetained =
            transferred.Resident == before.Resident + 2 &&
            transferred.RetiringRuntimes == before.RetiringRuntimes + 2;

        secondRelease.store(true, std::memory_order_release);
        const auto promptDeadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
        do {
            promptSnapshot =
                AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
            if (promptSnapshot.Resident == before.Resident + 1) {
                secondReapedPromptly = true;
                break;
            }
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < promptDeadline);

        firstRelease.store(true, std::memory_order_release);
        const auto settleDeadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < settleDeadline) {
            const auto current =
                AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
            if (current.Resident == before.Resident &&
                current.LiveRuntimes == before.LiveRuntimes) {
                break;
            }
            std::this_thread::yield();
        }
        Require(bothRetained, "retained head-of-line runtimes did not both "
                              "transfer to Host service");
    }

    const auto settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(
        secondReapedPromptly,
        "a blocked retained runtime delayed a later ready runtime: resident=" +
            std::to_string(promptSnapshot.Resident) +
            ", live=" + std::to_string(promptSnapshot.LiveRuntimes) +
            ", retiring=" + std::to_string(promptSnapshot.RetiringRuntimes) +
            ", pump_passes=" + std::to_string(promptSnapshot.PumpPasses));
    Require(settled.Resident == before.Resident &&
                settled.Reserved == before.Reserved &&
                settled.LiveRuntimes == before.LiveRuntimes &&
                settled.RetiringRuntimes == before.RetiringRuntimes &&
                settled.BackgroundWorkers == 1 &&
                settled.Reaped >= before.Reaped + 2,
            "retained head-of-line test left Host service state behind");
}

std::string RetainedPolicyState(const char* label,
    const AsyncRetainedArenaRegistrySnapshot& snapshot) {
    return std::string(label) + "{Reserved=" + std::to_string(snapshot.Reserved) +
        ",Resident=" + std::to_string(snapshot.Resident) +
        ",Live=" + std::to_string(snapshot.LiveRuntimes) +
        ",Retiring=" + std::to_string(snapshot.RetiringRuntimes) +
        ",BackgroundWorkers=" + std::to_string(snapshot.BackgroundWorkers) +
        ",WorkerStarts=" + std::to_string(snapshot.WorkerStarts) +
        ",WorkerStops=" + std::to_string(snapshot.WorkerStops) + "}";
}

void TestRetainedPolicyResumePhysicalOwnerReference() {
    const auto before = WaitForRetainedHostIdle();
    AsyncRetainedArenaHostPolicy policy;
    policy.Capacity = before.Capacity;
    policy.ServicePollNanoseconds = before.ServicePollNanoseconds;
    policy.MaxFinalizeAttempts = before.MaxFinalizeAttempts;
    policy.ServiceEnabled = false;
    Require(AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(policy).IsSuccess(),
        "policy epilogue reference could not disable service");
    policy.ServiceEnabled = true;
    Require(AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(policy).IsSuccess(),
        "policy epilogue reference could not resume service");
    auto lifetime = std::make_shared<int>(74);
    std::atomic<std::size_t> runs{0};
    auto runtime = std::make_unique<AsyncTaskGroupRuntime>(30'003);
    auto group = runtime->BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(group.IsSuccess(), "policy epilogue reference group failed");
    GroupIdleEntered = false; GroupIdleRelease = false; GroupIdleExited = false;
    struct Cleanup {
        ~Cleanup() {
            GroupIdleRelease = true;
            async_task_group_runtime_test::SetTaskDispatcherRefundHook(nullptr);
        }
    } cleanup;
    async_task_group_runtime_test::SetTaskDispatcherRefundHook(&PauseFirstGroupIdle);
    Require(runtime->Submit(group.Value(), CounterTaskRequest(runs, 0, 8)) &&
        runtime->Join(group.Value()) && runtime->ReleaseTaskGroup(group.Value()),
        "policy epilogue reference logical completion failed");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!GroupIdleEntered && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    Require(GroupIdleEntered && !GroupIdleExited,
        "policy epilogue reference did not hold the refund barrier");
    const auto physical = runtime->Snapshot();
    Require(runs == 1 && physical.Groups.empty() && physical.PhysicalShells == 0 &&
        physical.PhysicalOwners == 1,
        "policy epilogue reference lost the physical owner after logical release");
    runtime.reset();
    const auto retained = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    const auto sameWorker = [&](const auto& snapshot) {
        return snapshot.BackgroundWorkers == 1 &&
            snapshot.WorkerStarts == before.WorkerStarts &&
            snapshot.WorkerStops == before.WorkerStops;
    };
    Require(!GroupIdleExited && retained.Resident == before.Resident + 1 &&
        retained.LiveRuntimes == before.LiveRuntimes + 1 &&
        retained.RetiringRuntimes == before.RetiringRuntimes + 1 && sameWorker(retained),
        "policy epilogue reference did not retain on the same worker: " +
        RetainedPolicyState("before", before) + RetainedPolicyState("retained", retained));
    GroupIdleRelease = true;
    const auto settled = WaitForRetainedHostIdle(); // Only the service may pump.
    Require(GroupIdleExited && runs == 1 && settled.Reserved == before.Reserved &&
        settled.Resident == before.Resident && settled.LiveRuntimes == before.LiveRuntimes &&
        settled.RetiringRuntimes == before.RetiringRuntimes && sameWorker(settled),
        "policy epilogue reference did not autonomously settle: " +
        RetainedPolicyState("before", before) + RetainedPolicyState("settled", settled));
    std::cout << "retained policy epilogue reference: logical release, retained owner, autonomous idle; "
              << RetainedPolicyState("before", before) << RetainedPolicyState("retained", retained)
              << RetainedPolicyState("settled", settled) << '\n';
}

void TestRetainedArenaServicePolicyDisableAndResume() {
    const auto before = WaitForRetainedHostIdle();
    AsyncRetainedArenaHostPolicy disabled;
    disabled.Capacity = before.Capacity;
    disabled.ServicePollNanoseconds = before.ServicePollNanoseconds;
    disabled.MaxFinalizeAttempts = before.MaxFinalizeAttempts;
    disabled.ServiceEnabled = false;
    Require(AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(disabled)
                .IsSuccess(),
            "retained service could not enter disabled Host policy");
    auto lifetime = std::make_shared<int>(74);
    {
        AsyncTaskGroupRuntime runtime(30'001);
        auto group = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(),
                "service-unavailable TaskGroup did not begin");
        std::atomic<std::size_t> runs{0};
        auto rejected =
            runtime.Submit(group.Value(), CounterTaskRequest(runs, 0, 8));
        RequireError(rejected, "async.retained_arena_service_unavailable");
        Require(runtime.Join(group.Value()).IsSuccess() &&
                    runtime.ReleaseTaskGroup(group.Value()).IsSuccess(),
                "service-unavailable rejection left TaskGroup state behind");
    }
    const auto unavailable =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(unavailable.Reserved == 0 && unavailable.Resident == 0 &&
                unavailable.BackgroundWorkers == 1 &&
                unavailable.ServiceFailures >= before.ServiceFailures + 1,
            "service-unavailable admission changed retained ownership");

    disabled.ServiceEnabled = true;
    Require(AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(disabled)
                .IsSuccess(),
            "retained service could not restart after disabled policy");
    std::atomic<std::size_t> runs{0};
    {
        AsyncTaskGroupRuntime runtime(30'002);
        auto group = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(), "restarted service TaskGroup did not begin");
        Require(runtime.Submit(group.Value(), CounterTaskRequest(runs, 0, 8)) &&
                    runtime.Join(group.Value()) &&
                    runtime.ReleaseTaskGroup(group.Value()),
                "restarted retained service did not execute a TaskGroup");
    }
    const auto immediatelyAfterRelease =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(runs.load(std::memory_order_acquire) == 1 &&
                immediatelyAfterRelease.BackgroundWorkers == 1 &&
                immediatelyAfterRelease.WorkerStarts == unavailable.WorkerStarts &&
                immediatelyAfterRelease.WorkerStops == unavailable.WorkerStops,
            "retained policy changed worker during physical retirement: runs=" +
                std::to_string(runs.load(std::memory_order_acquire)) + " " +
                RetainedPolicyState("before", before) +
                RetainedPolicyState("unavailable", unavailable) +
                RetainedPolicyState("immediate", immediatelyAfterRelease));
    // Join/Release settle logical work; a legal dispatcher epilogue may still
    // own the arena. The reference above fixes that interleaving explicitly.
    const auto restarted = WaitForRetainedHostIdle();
    Require(runs.load(std::memory_order_acquire) == 1 &&
                restarted.Reserved == 0 && restarted.Resident == 0 &&
                restarted.LiveRuntimes == 0 && restarted.RetiringRuntimes == 0 &&
                restarted.BackgroundWorkers == 1 &&
                restarted.WorkerStarts == unavailable.WorkerStarts &&
                restarted.WorkerStops == unavailable.WorkerStops,
            "retained service policy resume replaced the Host worker: runs=" +
                std::to_string(runs.load(std::memory_order_acquire)) + " " +
                RetainedPolicyState("before", before) +
                RetainedPolicyState("unavailable", unavailable) +
                RetainedPolicyState("immediate", immediatelyAfterRelease) +
                RetainedPolicyState("restarted", restarted));
}

void TestRetainedArenaPumpReserveRace() {
    constexpr std::size_t RoundCount = 64;
    const auto before = WaitForRetainedHostIdle();
    auto lifetime = std::make_shared<int>(75);
    std::atomic<std::size_t> runs{0};
    for (std::size_t round = 0; round < RoundCount; ++round) {
        AsyncTaskGroupRuntime runtime(40'000 + round);
        auto group = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(), "join/reserve race group did not begin");
        std::latch start(1);
        std::thread pumper([&] {
            start.wait();
            for (std::size_t attempt = 0; attempt < 4; ++attempt) {
                AsyncTaskGroupRuntime::PumpRetainedArenaRegistry();
            }
        });
        start.count_down();
        const auto submitted =
            runtime.Submit(group.Value(), CounterTaskRequest(runs, 0, 8));
        pumper.join();
        Require(submitted.IsSuccess() && runtime.Join(group.Value()) &&
                    runtime.ReleaseTaskGroup(group.Value()),
                "join/reserve race lost TaskGroup service ownership");
    }
    const auto settled = WaitForRetainedHostIdle();
    Require(
        runs.load(std::memory_order_acquire) == RoundCount &&
            settled.Reserved == before.Reserved &&
            settled.Resident == before.Resident &&
            settled.BackgroundWorkers == 1 &&
            settled.LiveRuntimes == before.LiveRuntimes &&
            settled.RetiringRuntimes == before.RetiringRuntimes &&
            !settled.ServiceJoinInProgress && !settled.FinalizeInProgress &&
            settled.ServiceFailures == before.ServiceFailures,
        "join/reserve race left retained service state behind: runs=" +
            std::to_string(runs.load(std::memory_order_acquire)) +
            ", reserved=" + std::to_string(settled.Reserved) +
            ", resident=" + std::to_string(settled.Resident) +
            ", workers=" + std::to_string(settled.BackgroundWorkers) +
            ", live=" + std::to_string(settled.LiveRuntimes) +
            ", before_live=" + std::to_string(before.LiveRuntimes) +
            ", retiring=" + std::to_string(settled.RetiringRuntimes) +
            ", before_retiring=" + std::to_string(before.RetiringRuntimes) +
            ", join=" + std::to_string(settled.ServiceJoinInProgress) +
            ", finalize=" + std::to_string(settled.FinalizeInProgress) +
            ", service_failures=" + std::to_string(settled.ServiceFailures) +
            ", before_service_failures=" +
            std::to_string(before.ServiceFailures) +
            ", slot_reuses=" + std::to_string(settled.SlotReuses) +
            ", before_slot_reuses=" + std::to_string(before.SlotReuses));

    // The race permits overlapping physical epilogues, so an admission may
    // choose a fresh slot rather than reuse one. Prove reuse separately without
    // serializing any of the 64 pump/admission rounds above.
    std::atomic<std::size_t> reuseRuns{0};
    const auto runReuseStep = [&](std::uint64_t provider) {
        AsyncTaskGroupRuntime runtime(provider);
        auto group = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(), "sequential reuse group did not begin");
        Require(runtime.Submit(group.Value(), CounterTaskRequest(reuseRuns, 0, 8)) &&
                    runtime.Join(group.Value()) &&
                    runtime.ReleaseTaskGroup(group.Value()),
                "sequential reuse did not complete its admitted task");
    };
    runReuseStep(41'000); // Warm the first eligible slot, even if it was fresh.
    const auto reuseBefore = WaitForRetainedHostIdle();
    runReuseStep(41'001); // No physical owner remains to displace this reservation.
    const auto reuseAfter = WaitForRetainedHostIdle();
    Require(reuseRuns.load(std::memory_order_acquire) == 2 &&
                reuseAfter.SlotReuses == reuseBefore.SlotReuses + 1 &&
                reuseAfter.Reserved == settled.Reserved &&
                reuseAfter.Resident == settled.Resident &&
                reuseAfter.LiveRuntimes == settled.LiveRuntimes &&
                reuseAfter.RetiringRuntimes == settled.RetiringRuntimes &&
                reuseAfter.BackgroundWorkers == 1 &&
                !reuseAfter.ServiceJoinInProgress && !reuseAfter.FinalizeInProgress &&
                reuseAfter.ServiceFailures == settled.ServiceFailures,
            "sequential physical retirement did not preserve slot reuse: before=" +
                std::to_string(reuseBefore.SlotReuses) + ", after=" +
                std::to_string(reuseAfter.SlotReuses) + " " +
                RetainedPolicyState("settled", settled) +
                RetainedPolicyState("reuseAfter", reuseAfter));
    std::cout << "retained sequential reuse before=" << reuseBefore.SlotReuses
              << " after=" << reuseAfter.SlotReuses << " runs="
              << reuseRuns.load(std::memory_order_acquire) << '\n';
}

void TestExecutorShutdownOwnsRetainedArena() {
    const auto before = WaitForRetainedHostIdle();
    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    {
        AsyncTaskGroupRuntimeConfig config;
        config.MaxJoinNanoseconds = 2'000'000;
        config.WorkerConcurrency = 1;
        Executor executor(config);
        auto fixture = MakeAsyncPlanFixture();
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(),
                "Executor shutdown retained-arena unit did not build");
        auto plan = BuildAsyncPlan(unit.Value());
        Require(plan.IsSuccess(),
                "Executor shutdown retained-arena plan did not build");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
        Require(partitions.IsSuccess() && partitions.Value().size() == 1,
                "Executor shutdown retained-arena partition did not build");
        auto compiled = executor.Compile(partitions.Value().front());
        Require(compiled.IsSuccess(),
                "Executor shutdown retained-arena partition did not compile");
        auto partition = std::move(compiled).Value();
        Require(partition->TaskGroups() != nullptr,
                "Executor shutdown retained-arena WorkerArena was missing");

        auto lifetime = std::make_shared<int>(36);
        auto request = TaskGroupRequest(lifetime);
        request.ExecutionSet = 55;
        request.PlanGeneration = 7;
        request.Partition = partition->Id().Value;
        auto group = partition->TaskGroups()->BeginTaskGroup(request);
        Require(group.IsSuccess(),
                "Executor shutdown retained-arena group did not begin");
        AsyncTaskRequest task;
        task.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&started, &release});
        task.Invoke = &RunNonCooperativeTask;
        task.Access.push_back(
            AsyncAccessPartition{TaskAccessKey(), CommandAccessMode::Write, 0, 8});
        task.BudgetBytes = 1;
        Require(partition->TaskGroups()
                    ->Submit(group.Value(), std::move(task))
                    .IsSuccess(),
                "Executor shutdown retained-arena task did not submit");
        const auto startDeadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (!started.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < startDeadline) {
            std::this_thread::yield();
        }
        Require(started.load(std::memory_order_acquire),
                "Executor shutdown retained-arena task did not start");
        partition.reset();
    }

    const auto retained =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    const bool transferred =
        retained.Resident == before.Resident + 1 &&
        retained.LiveRuntimes >= before.LiveRuntimes + 1 &&
        retained.BackgroundWorkers == 1 &&
        retained.WorkerStarts == before.WorkerStarts &&
        retained.FinalizeAttempts == before.FinalizeAttempts;
    Require(
        transferred,
        "Executor shutdown did not transfer the last WorkerArena owner to the retained service: resident=" +
            std::to_string(retained.Resident) +
            ", before_resident=" + std::to_string(before.Resident) +
            ", live=" + std::to_string(retained.LiveRuntimes) +
            ", before_live=" + std::to_string(before.LiveRuntimes) +
            ", workers=" + std::to_string(retained.BackgroundWorkers) +
            ", starts=" + std::to_string(retained.WorkerStarts) +
            ", before_starts=" + std::to_string(before.WorkerStarts) +
            ", finalize_attempts=" +
            std::to_string(retained.FinalizeAttempts) +
            ", before_finalize_attempts=" +
            std::to_string(before.FinalizeAttempts));
    release.store(true, std::memory_order_release);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        if (current.Resident == before.Resident &&
            current.LiveRuntimes == before.LiveRuntimes) {
            break;
        }
        std::this_thread::yield();
    }
    const auto settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(settled.Resident == before.Resident &&
                settled.Reserved == before.Reserved &&
                settled.LiveRuntimes == before.LiveRuntimes &&
                settled.BackgroundWorkers == 1 &&
                settled.FinalizeAttempts == before.FinalizeAttempts &&
                !settled.OneTbbFinalized,
            "Executor shutdown retained service did not reap after callback release");
}

void TestExecutorDefersFinalizeUntilCompiledGraphRelease() {
    const auto before = WaitForRetainedHostIdle();
    std::shared_ptr<CompiledExecutionPartition> retainedPartition;
    {
        Executor executor;
        auto fixture = MakeAsyncPlanFixture();
        auto unit = BuildAsyncUnit(fixture);
        Require(unit.IsSuccess(),
                "late graph owner async plan unit did not build");
        auto plan = BuildAsyncPlan(unit.Value());
        Require(plan.IsSuccess(), "late graph owner async plan did not build");
        auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
        Require(partitions.IsSuccess() && partitions.Value().size() == 1,
                "late graph owner async partition did not build");
        auto compiled = executor.Compile(partitions.Value().front());
        Require(compiled.IsSuccess(),
                "late graph owner async partition did not compile");
        retainedPartition = compiled.Value();
    }

    const auto afterExecutor =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(afterExecutor.LiveRuntimes == before.LiveRuntimes + 1 &&
                afterExecutor.FinalizeAttempts == before.FinalizeAttempts,
            "Executor finalized oneTBB while a compiled graph still owned its WorkerArena");

    std::thread schedulerRelease(
        [&] { retainedPartition.reset(); });
    schedulerRelease.join();
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot().LiveRuntimes !=
               before.LiveRuntimes &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    const auto settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    const bool closed =
        settled.LiveRuntimes == before.LiveRuntimes &&
        settled.Resident == before.Resident &&
        settled.BackgroundWorkers == 1 &&
        settled.FinalizeAttempts == before.FinalizeAttempts &&
        !settled.OneTbbFinalized;
    Require(
        closed,
        "the Scheduler-thread graph release did not close its runtime owner: live=" +
            std::to_string(settled.LiveRuntimes) +
            ", before_live=" + std::to_string(before.LiveRuntimes) +
            ", resident=" + std::to_string(settled.Resident) +
            ", attempts=" + std::to_string(settled.FinalizeAttempts) +
            ", before_attempts=" + std::to_string(before.FinalizeAttempts) +
            ", failures=" + std::to_string(settled.FinalizeFailures) +
            ", before_failures=" + std::to_string(before.FinalizeFailures) +
            ", successes=" + std::to_string(settled.FinalizeSuccesses) +
            ", before_successes=" +
            std::to_string(before.FinalizeSuccesses) +
            ", exhaustions=" +
            std::to_string(settled.FinalizeRetryExhaustions) +
            ", workers=" + std::to_string(settled.BackgroundWorkers) +
            ", join=" + std::to_string(settled.ServiceJoinInProgress));
}

void TestMultipleExecutorsShareRetainedFinalizerOwner() {
    const auto before = WaitForRetainedHostIdle();
    {
        auto first = std::make_unique<Executor>();
        auto second = std::make_unique<Executor>();
        first.reset();
        const auto afterFirst =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        Require(afterFirst.LiveRuntimes == before.LiveRuntimes + 1 &&
                    afterFirst.FinalizeAttempts == before.FinalizeAttempts,
                "the first Executor finalized shared oneTBB state owned by the second");
        second.reset();
    }
    const auto settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(settled.LiveRuntimes == before.LiveRuntimes &&
                settled.BackgroundWorkers == 1 &&
                settled.FinalizeAttempts == before.FinalizeAttempts &&
                !settled.OneTbbFinalized,
            "Executor destruction performed Host-owned oneTBB finalization");
}

void TestConcurrentExecutorsCreateSubmitAndDestroy() {
    constexpr std::size_t ExecutorCount = 8;
    const auto before = WaitForRetainedHostIdle();
    std::atomic<std::size_t> runs{0};
    std::latch start(1);
    std::latch readyToDestroy(ExecutorCount);
    std::vector<std::exception_ptr> failures(ExecutorCount);
    std::vector<std::thread> threads;
    threads.reserve(ExecutorCount);

    for (std::size_t index = 0; index < ExecutorCount; ++index) {
        threads.emplace_back([&, index] {
            start.wait();
            try {
                AsyncTaskGroupRuntimeConfig config;
                config.WorkerConcurrency = 1;
                auto executor = std::make_unique<Executor>(config);
                auto fixture = MakeAsyncPlanFixture(70 + index);
                auto unit = BuildAsyncUnit(fixture);
                Require(unit.IsSuccess(),
                        "concurrent Executor plan unit did not build");
                auto plan = BuildAsyncPlan(unit.Value(), 70 + index);
                Require(plan.IsSuccess(),
                        "concurrent Executor plan did not build");
                auto partitions = RuntimePlanPartitioner::Build(*plan.Value());
                Require(partitions.IsSuccess() &&
                            partitions.Value().size() == 1,
                        "concurrent Executor partition did not build");
                auto compiled = executor->Compile(partitions.Value().front());
                Require(compiled.IsSuccess(),
                        "concurrent Executor partition did not compile");
                auto partition = std::move(compiled).Value();

                auto lifetime = std::make_shared<int>(76);
                auto request = TaskGroupRequest(
                    lifetime,
                    {},
                    WorldHandle{static_cast<std::uint32_t>(index + 1), 5});
                request.Owner.Module.Generation =
                    static_cast<std::uint32_t>(index + 1);
                request.Owner.CodeGeneration = 80 + index;
                request.ExecutionSet = 90 + index;
                request.PlanGeneration = 70 + index;
                request.Partition = partition->Id().Value;
                auto group = partition->TaskGroups()->BeginTaskGroup(request);
                Require(group.IsSuccess(),
                        "concurrent Executor TaskGroup did not begin");
                Require(partition->TaskGroups()
                            ->Submit(
                                group.Value(), CounterTaskRequest(runs, 0, 8))
                            .IsSuccess(),
                        "concurrent Executor Task did not submit");
                Require(partition->TaskGroups()->Join(group.Value()).IsSuccess() &&
                            partition->TaskGroups()
                                ->ReleaseTaskGroup(group.Value())
                                .IsSuccess(),
                        "concurrent Executor TaskGroup did not close");

                partition.reset();
                readyToDestroy.count_down();
                readyToDestroy.wait();
                executor.reset();
            } catch (...) {
                failures[index] = std::current_exception();
                readyToDestroy.count_down();
                readyToDestroy.wait();
            }
        });
    }

    start.count_down();
    for (auto& thread : threads) thread.join();
    for (const auto& failure : failures) {
        if (failure != nullptr) std::rethrow_exception(failure);
    }
    const auto settled =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    const bool closed =
        runs.load(std::memory_order_acquire) == ExecutorCount &&
        settled.LiveRuntimes == before.LiveRuntimes &&
        settled.RetiringRuntimes == before.RetiringRuntimes &&
        settled.Reserved == before.Reserved &&
        settled.Resident == before.Resident &&
        settled.BackgroundWorkers == 1 &&
        !settled.ServiceJoinInProgress && !settled.FinalizeInProgress &&
        settled.FinalizeSuccesses == before.FinalizeSuccesses &&
        settled.FinalizeRetryExhaustions == before.FinalizeRetryExhaustions &&
        !settled.OneTbbFinalized;
    Require(
        closed,
        "concurrent Executors did not close retained and finalizer ownership: runs=" +
            std::to_string(runs.load(std::memory_order_acquire)) +
            ", live=" + std::to_string(settled.LiveRuntimes) +
            ", reserved=" + std::to_string(settled.Reserved) +
            ", resident=" + std::to_string(settled.Resident) +
            ", workers=" + std::to_string(settled.BackgroundWorkers) +
            ", join=" + std::to_string(settled.ServiceJoinInProgress) +
            ", finalize=" + std::to_string(settled.FinalizeInProgress) +
            ", finalize_failures=" +
            std::to_string(settled.FinalizeFailures) +
            ", before_finalize_failures=" +
            std::to_string(before.FinalizeFailures) +
            ", finalize_successes=" +
            std::to_string(settled.FinalizeSuccesses) +
            ", before_finalize_successes=" +
            std::to_string(before.FinalizeSuccesses) +
            ", retry_exhaustions=" +
            std::to_string(settled.FinalizeRetryExhaustions));
}

void TestRetainedArenaProviderBudgetAndConfigurationBoundary() {
    const auto before = WaitForRetainedHostIdle();
    AsyncTaskGroupRuntimeConfig config;
    config.MaxJoinNanoseconds = 2'000'000;
    config.WorkerConcurrency = 1;
    config.MaxRetainedArenas = 1;
    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    auto lifetime = std::make_shared<int>(37);
    auto first = std::make_unique<AsyncTaskGroupRuntime>(9100, config);
    auto firstGroup = first->BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(firstGroup.IsSuccess(), "provider budget first group did not begin");
    AsyncTaskRequest firstTask;
    firstTask.Instance = std::make_shared<NonCooperativeTask>(
        NonCooperativeTask{&started, &release});
    firstTask.Invoke = &RunNonCooperativeTask;
    firstTask.Access.push_back(
        AsyncAccessPartition{TaskAccessKey(), CommandAccessMode::Write, 0, 8});
    Require(first->Submit(firstGroup.Value(), std::move(firstTask)).IsSuccess(),
            "provider budget first task did not submit");
    const auto startDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!started.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < startDeadline) {
        std::this_thread::yield();
    }
    Require(started.load(std::memory_order_acquire),
            "provider budget first task did not start");
    first.reset();

    auto second = std::make_unique<AsyncTaskGroupRuntime>(9100, config);
    auto secondGroup = second->BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(secondGroup.IsSuccess(), "provider budget second group did not begin");
    AsyncTaskRequest secondTask;
    secondTask.Instance = std::make_shared<NonCooperativeTask>(
        NonCooperativeTask{&started, &release});
    secondTask.Invoke = &RunNonCooperativeTask;
    secondTask.Access.push_back(
        AsyncAccessPartition{TaskAccessKey(), CommandAccessMode::Write, 0, 8});
    const auto rejected =
        second->Submit(secondGroup.Value(), std::move(secondTask));
    RequireError(
        rejected, "async.retained_arena_logical_capacity_exhausted");

    const auto blocked =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(blocked.Resident == before.Resident + 1 &&
                blocked.LogicalCapacityFailures >=
                    before.LogicalCapacityFailures + 1,
            "retained arena provider budget was not enforced structurally");

    second.reset();
    release.store(true, std::memory_order_release);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        if (current.Resident == before.Resident &&
            current.LiveRuntimes == before.LiveRuntimes) {
            break;
        }
        std::this_thread::yield();
    }
    const auto released = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(released.Resident == before.Resident &&
                released.Reserved == before.Reserved &&
                released.BackgroundWorkers == 1,
            "retained arena provider slot did not return after callback release");

    AsyncTaskGroupRuntimeConfig invalid = config;
    invalid.MaxRetainedArenas = released.Capacity + 1;
    {
        AsyncTaskGroupRuntime invalidRuntime(9101, invalid);
        RequireError(
            invalidRuntime.BeginTaskGroup(TaskGroupRequest(lifetime)),
            "async.task_group_runtime_config_invalid");
    }
}

void TestRetainedArenaConfiguredCapacityAndRecovery() {
    const auto before = WaitForRetainedHostIdle();
    const auto capacity = before.Capacity;
    const std::size_t RetainedCount = capacity;
    oneapi::tbb::global_control parallelism(
        oneapi::tbb::global_control::max_allowed_parallelism,
        RetainedCount + 1);
    auto started = std::make_unique<std::atomic<bool>[]>(RetainedCount);
    auto release = std::make_unique<std::atomic<bool>[]>(RetainedCount);
    for (std::size_t index = 0; index < RetainedCount; ++index) {
        started[index].store(false, std::memory_order_relaxed);
        release[index].store(false, std::memory_order_relaxed);
    }
    auto lifetime = std::make_shared<int>(34);
    std::vector<std::unique_ptr<AsyncTaskGroupRuntime>> runtimes;
    runtimes.reserve(RetainedCount);
    for (std::size_t index = 0; index < RetainedCount; ++index) {
        AsyncTaskGroupRuntimeConfig config;
        config.MaxJoinNanoseconds = 1'000'000;
        config.WorkerConcurrency = 1;
        auto runtime = std::make_unique<AsyncTaskGroupRuntime>(
            800 + index, config);
        auto group = runtime->BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(), "retained capacity group did not begin");
        AsyncTaskRequest task;
        task.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&started[index], &release[index]});
        task.Invoke = &RunNonCooperativeTask;
        Require(runtime->Submit(group.Value(), std::move(task)).IsSuccess(),
                "retained capacity task did not submit");
        runtimes.push_back(std::move(runtime));
    }
    const auto startDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        std::size_t count = 0;
        for (std::size_t index = 0; index < RetainedCount; ++index) {
            if (started[index].load(std::memory_order_acquire)) ++count;
        }
        if (count == RetainedCount ||
            std::chrono::steady_clock::now() >= startDeadline) {
            if (count != RetainedCount) {
                for (std::size_t index = 0; index < RetainedCount; ++index) {
                    release[index].store(true, std::memory_order_release);
                }
            }
            Require(count == RetainedCount,
                    "configured retained capacity callbacks did not all start");
            break;
        }
        std::this_thread::yield();
    }
    for (auto& runtime : runtimes) {
        runtime.reset();
    }
    {
        auto admission = std::make_shared<AsyncAdmissionLedger>();
        AsyncTaskGroupRuntime overflowRuntime(9000, {}, admission);
        auto overflowGroupRequest = TaskGroupRequest(lifetime);
        overflowGroupRequest.Grant = Grant();
        auto overflowGroup = overflowRuntime.BeginTaskGroup(
            std::move(overflowGroupRequest));
        Require(overflowGroup.IsSuccess(),
                "retained capacity overflow group did not begin");
        AsyncTaskRequest overflowTask;
        overflowTask.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&started[0], &release[0]});
        overflowTask.Invoke = &RunNonCooperativeTask;
        overflowTask.Access.push_back(
            AsyncAccessPartition{TaskAccessKey(), CommandAccessMode::Write, 0, 8});
        overflowTask.BudgetBytes = 1;
        const auto overflow = overflowRuntime.Submit(
            overflowGroup.Value(), std::move(overflowTask));
        if (overflow.IsSuccess()) {
            const auto diagnostic =
                AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
            throw std::runtime_error(
                "retained capacity overflow was accepted: resident=" +
                std::to_string(diagnostic.Resident) + ", reserved=" +
                std::to_string(diagnostic.Reserved) + ", capacity=" +
                std::to_string(diagnostic.Capacity) + ", live=" +
                std::to_string(diagnostic.LiveRuntimes));
        }
        Require(
            overflow.GetError().Code() ==
                "async.retained_arena_capacity_exhausted",
            "retained capacity overflow returned " +
                std::string(overflow.GetError().Code()));
        const auto admissionAfterFailure = admission->Snapshot();
        Require(admissionAfterFailure.size() == 1 &&
                    admissionAfterFailure[0].WorkBytes ==
                        AsyncHostTaskGroupBaseChargeBytes + 8 &&
                    admissionAfterFailure[0].ConcurrentTasks == 0 &&
                    admissionAfterFailure[0].ActiveReservations == 1,
                "retained reservation failure leaked Task or concurrency admission");
    }
    const auto retained =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(retained.Resident == before.Resident + RetainedCount &&
                retained.Reserved == before.Reserved &&
                retained.Capacity == capacity &&
                retained.CapacityFailures == before.CapacityFailures + 1,
            "retained arena registry did not enforce its configured Host capacity");
    for (std::size_t index = 0; index < RetainedCount; ++index) {
        release[index].store(true, std::memory_order_release);
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current =
            AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        if (current.Resident == before.Resident &&
            current.LiveRuntimes == before.LiveRuntimes) {
            break;
        }
        std::this_thread::yield();
    }
    const auto settled = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(
        settled.Resident == before.Resident &&
            settled.Reserved == before.Reserved &&
            settled.LiveRuntimes == before.LiveRuntimes &&
            settled.BackgroundWorkers == 1,
        "retained arena registry did not release all bounded slots");
}

struct NestedBudgetJoinTask final {
    AsyncTaskGroupRuntime* Runtime = nullptr;
    AsyncTaskGroupHandle Child;
    std::atomic<bool>* BudgetExceeded = nullptr;
    std::atomic<bool>* Entered = nullptr;
    std::atomic<bool>* Exited = nullptr;
};

bool RunNestedBudgetJoinTask(
    void* storage, const AsyncTaskContext&) noexcept {
    auto& task = *static_cast<NestedBudgetJoinTask*>(storage);
    task.Entered->store(true, std::memory_order_release);
    const auto joined = task.Runtime->Join(task.Child);
    task.BudgetExceeded->store(
        !joined &&
            joined.GetError().Code() == "async.task_group_join_budget_exceeded",
        std::memory_order_release);
    task.Exited->store(true, std::memory_order_release);
    return true;
}

// A group may outlive Release through a dispatcher closure. Its task destructors
// must still have the original code pin, even after public admission is refunded.
void TestTaskInstanceDestructionKeepsCodePin(bool controlled = false) {
    struct Probe {
        std::atomic<bool> Destroyed{false}, PinnedAtDestruction{false};
    };
    auto probe = std::make_shared<Probe>();
    auto lifetime = std::make_shared<int>(1);
    std::weak_ptr<const void> weak = lifetime;
    const auto describe = [&] {
        return "destroyed=" + std::to_string(probe->Destroyed.load()) +
            ",pinnedAtDestruction=" + std::to_string(probe->PinnedAtDestruction.load()) +
            ",weakExpired=" + std::to_string(weak.expired());
    };
    const auto before = controlled ? WaitForRetainedHostIdle() : AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    struct ReleasePause {
        bool Enabled;
        ~ReleasePause() {
            if (!Enabled) return;
            GroupIdleRelease = true;
            async_task_group_runtime_test::SetTaskDispatcherIdleHook(nullptr);
        }
    } releasePause{controlled};
    if (controlled) {
        GroupIdleEntered = false; GroupIdleRelease = false; GroupIdleExited = false;
        async_task_group_runtime_test::SetTaskDispatcherIdleHook(&PauseFirstGroupIdle);
    }
    {
        AsyncTaskGroupRuntime runtime(890);
        auto group = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(), "pin-order group admission failed");
        lifetime.reset();
        AsyncTaskRequest task;
        // The deleter may run after a failed assertion has unwound this test.
        task.Instance = std::shared_ptr<void>(new int(1), [probe, weak](void* p) {
            probe->PinnedAtDestruction.store(!weak.expired(), std::memory_order_release);
            delete static_cast<int*>(p);
            probe->Destroyed.store(true, std::memory_order_release);
        });
        task.Invoke = [](void*, const AsyncTaskContext&) noexcept { return true; };
        Require(runtime.Submit(group.Value(), std::move(task)).IsSuccess(), "pin-order task failed");
        Require(runtime.Join(group.Value()).IsSuccess(), "pin-order Join failed");
        Require(runtime.ReleaseTaskGroup(group.Value()).IsSuccess(), "pin-order Release failed");
        if (controlled) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!GroupIdleEntered && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            const auto physical = runtime.Snapshot();
            Require(GroupIdleEntered && !GroupIdleExited && physical.Groups.empty() && physical.PhysicalOwners != 0 &&
                !probe->Destroyed && !weak.expired(), "pin-order idle reference missing: " + describe());
        }
    }
    const auto initial = describe();
    if (controlled) {
        const auto retained = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
        Require(!GroupIdleExited && !probe->Destroyed && !weak.expired() &&
            retained.Resident == before.Resident + 1 && retained.RetiringRuntimes == before.RetiringRuntimes + 1,
            "pin-order Host did not retain paused dispatcher: " + initial + RetainedPolicyState("retained", retained));
        std::cout << "pin-order controlled logical release: " << initial << RetainedPolicyState("retained", retained) << '\n';
        GroupIdleRelease = true;
        static_cast<void>(WaitForRetainedHostIdle()); // Autonomous service only.
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((!probe->Destroyed || !weak.expired()) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    Require(probe->Destroyed && probe->PinnedAtDestruction && weak.expired(),
        "task instance/code pin physical retirement failed: initial{" + initial + "},final{" + describe() + "}");
    std::cout << "pin-order physical observation: initial{" << initial << "},final{" << describe() << "}\n";
}

void TestTaskGroupDeadline(std::string_view path, std::string_view budget) {
    struct Probe {
        std::atomic<bool> Entered{false}, Release{false}, Returned{false};
        static bool Run(void* opaque, const AsyncTaskContext&) noexcept {
            auto& probe = *static_cast<Probe*>(opaque);
            probe.Entered = true;
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!probe.Release && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
            probe.Returned = true;
            return true;
        }
    };
    auto probe = std::make_shared<Probe>();
    struct ReleaseTask { std::shared_ptr<Probe> Task; ~ReleaseTask() { Task->Release = true; } } releaseTask{probe};
    auto ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntimeConfig config;
    config.WorkerConcurrency = 1;
    Require(budget == "normal" || budget == "signed" || budget == "unsigned", "Unknown Join deadline budget.");
    config.MaxJoinNanoseconds = path == "cap" ? 1'000'000 : budget == "normal" ? 250'000'000 :
        budget == "signed" ? static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) :
        std::numeric_limits<std::uint64_t>::max();
    auto runtime = std::make_unique<AsyncTaskGroupRuntime>(620501, config, ledger);
    auto lifetime = std::make_shared<int>(6205);
    std::weak_ptr<int> code = lifetime;
    auto request = TaskGroupRequest(lifetime); request.Grant = Grant();
    auto group = runtime->BeginTaskGroup(std::move(request));
    Require(group.IsSuccess(), "Join deadline group admission failed.");
    lifetime.reset();
    AsyncTaskRequest task; task.Instance = probe; task.Invoke = &Probe::Run;
    Require(runtime->Submit(group.Value(), std::move(task)).IsSuccess(), "Join deadline Task admission failed.");
    const auto enteredLimit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!probe->Entered && std::chrono::steady_clock::now() < enteredLimit) std::this_thread::yield();
    Require(probe->Entered, "Join deadline Task did not enter.");

    bool expectedOutcome = false, returnedBeforeExit = false;
    if (path == "cap") {
        auto joined = runtime->Join(group.Value(), std::numeric_limits<std::uint64_t>::max());
        expectedOutcome = !joined && joined.GetError().Code() == "async.task_group_join_budget_exceeded";
        returnedBeforeExit = !probe->Returned;
        probe->Release = true;
    } else {
        // Keep the actual callback live while the original owner constructs
        // and waits on its deadline. No mock clock or duplicate date algorithm.
        std::jthread releaser([probe] {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            probe->Release = true;
        });
        if (path == "join") {
            auto joined = runtime->Join(group.Value());
            expectedOutcome = joined.IsSuccess();
        } else if (path == "retirement") {
            Require(runtime->BeginQuiesce(Owner(), World()).IsSuccess(), "Join deadline Quiesce failed.");
            const auto pumped = runtime->PumpRetirement(Owner(), World());
            expectedOutcome = pumped.WorkReaped == 1 && pumped.BorrowBlocked == 0;
        } else {
            Require(path == "shutdown", "Unknown Join deadline owner path.");
            runtime.reset();
            expectedOutcome = true;
        }
        returnedBeforeExit = !probe->Returned;
    }
    // Even the pre-fix immediate timeout must let the original execution and
    // retained owner finish before the assertion reports the deadline failure.
    const auto exitLimit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    if (runtime) {
        bool released = false;
        while (!released && std::chrono::steady_clock::now() < exitLimit) {
            auto joined = runtime->Join(group.Value(), 1'000'000);
            static_cast<void>(joined);
            auto result = runtime->ReleaseTaskGroup(group.Value());
            released = result.IsSuccess() || result.GetError().Code() == "async.task_group_handle_stale";
            std::this_thread::yield();
        }
        Require(released && ledger->Snapshot().empty(), "Join deadline cleanup retained a group or fee.");
        runtime.reset();
    }
    const auto settled = WaitForRetainedHostIdle();
    Require(probe->Returned && code.expired() && ledger->Snapshot().empty() &&
        settled.Reserved == 0 && settled.Resident == 0, "Join deadline lost physical cleanup, code or admission ownership.");
    Require(expectedOutcome && (path == "cap" ? returnedBeforeExit : !returnedBeforeExit),
        "Join deadline overflowed, shortened an accepted budget, or bypassed the Host request cap.");
    std::cout << "Join deadline path=" << path << " budget=" << budget
        << " waited_for_exit=" << !returnedBeforeExit << " cleanup=1 fees=0 code_retired=1\n";
}

void TestNestedJoinBudgetIsEnforcedDuringWaiting() {
    AsyncTaskGroupRuntimeConfig config;
    config.MaxJoinNanoseconds = 20'000'000;
    config.WorkerConcurrency = 4;
    AsyncTaskGroupRuntime runtime(75, config);
    auto lifetime = std::make_shared<int>(30);
    auto parent = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(parent.IsSuccess(), "nested budget parent group did not begin");
    auto child = runtime.BeginTaskGroup(
        TaskGroupRequest(lifetime, parent.Value()));
    Require(child.IsSuccess(), "nested budget child group did not begin");

    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    AsyncTaskRequest childTask;
    childTask.Instance = std::make_shared<NonCooperativeTask>(
        NonCooperativeTask{&started, &release});
    childTask.Invoke = &RunNonCooperativeTask;
    Require(runtime.Submit(child.Value(), std::move(childTask)).IsSuccess(),
            "nested budget child task did not submit");
    const auto startWait = std::chrono::steady_clock::now();
    while (!started.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() - startWait <
               std::chrono::milliseconds(100)) {
        std::this_thread::yield();
    }
    Require(started.load(std::memory_order_acquire),
            "nested budget child task did not start");

    std::atomic<bool> budgetExceeded{false};
    std::atomic<bool> entered{false};
    std::atomic<bool> exited{false};
    AsyncTaskRequest parentTask;
    parentTask.Instance = std::make_shared<NestedBudgetJoinTask>(
        NestedBudgetJoinTask{
            &runtime, child.Value(), &budgetExceeded, &entered, &exited});
    parentTask.Invoke = &RunNestedBudgetJoinTask;
    Require(runtime.Submit(parent.Value(), std::move(parentTask)).IsSuccess(),
            "nested budget parent task did not submit");
    const auto joinStart = std::chrono::steady_clock::now();
    while (!exited.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() - joinStart <
               std::chrono::milliseconds(500)) {
        std::this_thread::yield();
    }
    const auto elapsed = std::chrono::steady_clock::now() - joinStart;
    release.store(true, std::memory_order_release);
    Require(entered.load(std::memory_order_acquire),
            "nested budget parent task did not enter callback");
    Require(exited.load(std::memory_order_acquire),
            "nested budget parent task did not leave callback");
    Require(budgetExceeded.load(std::memory_order_acquire),
            "nested Join did not return budget_exceeded");
    Require(elapsed < std::chrono::milliseconds(500),
            "nested Join exceeded its bounded duration");
    Require(runtime.Join(parent.Value()).IsSuccess(),
            "nested budget parent group did not settle after callback exit");

    const auto joinedChild = runtime.Join(child.Value());
    RequireError(joinedChild, "async.task_group_cancelled");
    Require(runtime.ReleaseTaskGroup(child.Value()).IsSuccess(),
            "nested budget child group did not release");
    Require(runtime.ReleaseTaskGroup(parent.Value()).IsSuccess(),
            "nested budget parent group did not release");
    Require(HasTaskDiagnostic(
                runtime.Snapshot(), AsyncTaskDiagnosticKind::JoinBudgetExceeded),
            "nested Join budget diagnostic was not retained");
}

void TestQuiesceScopeChurnDoesNotAccumulate() {
    AsyncRuntimeConfig config;
    config.MaxQuiescedScopes = 2;
    AsyncExecutionRuntime runtime(73, config);
    for (std::size_t index = 0; index < 128; ++index) {
        const auto owner = Owner(
            static_cast<std::uint32_t>(index + 1), 1, index + 1);
        auto first = runtime.PrepareQuiesce(owner, World());
        Require(first.IsSuccess(), "quiesce churn Prepare failed");
        auto second = runtime.PrepareQuiesce(owner, World(2, 1));
        Require(second.IsSuccess(), "second quiesce scope did not fit capacity");
        RequireError(
            runtime.PrepareQuiesce(owner, World(3, 1)),
            "async.quiesce_scope_capacity_exhausted");
        Require(runtime.AbortQuiesce(first.Value()).IsSuccess() &&
                    runtime.CommitQuiesce(second.Value()).IsSuccess(),
                "quiesce churn did not clear both transaction scopes");
    }
    Require(runtime.Snapshot().QuiescedScopes.empty(),
            "repeated reload/destroy scopes accumulated after Commit/Abort");

    AsyncTaskGroupRuntimeConfig groupConfig;
    groupConfig.MaxGroups = 2;
    AsyncTaskGroupRuntime arena(74, groupConfig);
    auto lifetime = std::make_shared<int>(29);
    for (std::size_t index = 0; index < 128; ++index) {
        auto prepared = arena.PrepareQuiesce(Owner(), World());
        Require(prepared.IsSuccess(), "WorkerArena quiesce churn Prepare failed");
        Require(arena.AbortQuiesce(prepared.Value()).IsSuccess(),
                "WorkerArena quiesce churn Abort failed");
        auto commit = arena.PrepareQuiesce(Owner(), World());
        Require(commit.IsSuccess() && arena.CommitQuiesce(commit.Value()),
                "WorkerArena quiesce churn Commit failed");
    }
    static_cast<void>(lifetime);
    Require(arena.Snapshot().Groups.empty(),
            "WorkerArena quiesce churn retained live TaskGroups");
}

void TestTaskGroupStateBudgetAndPartitions() {
    AsyncTaskGroupRuntimeConfig config;
    config.MaxGroups = 4;
    config.MaxTasksPerGroup = 2;
    config.MaxQueuedTasks = 4;
    config.MaxBudgetBytes = 256;
    config.WorkerConcurrency = 2;
    AsyncTaskGroupRuntime runtime(51, config);
    auto lifetime = std::make_shared<int>(12);
    std::weak_ptr<int> weakLifetime = lifetime;
    auto missingExecutionIdentity = TaskGroupRequest(lifetime);
    missingExecutionIdentity.ExecutionSet = 0;
    RequireError(
        runtime.BeginTaskGroup(std::move(missingExecutionIdentity)),
        "async.task_group_identity_invalid");
    auto missingOriginEpoch = TaskGroupRequest(lifetime);
    missingOriginEpoch.OriginEpoch = 0;
    RequireError(
        runtime.BeginTaskGroup(std::move(missingOriginEpoch)),
        "async.task_group_identity_invalid");
    auto begun = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(begun.IsSuccess(), "TaskGroup registration failed");
    const auto group = begun.Value();
    auto rootSnapshot = runtime.Query(group);
    Require(rootSnapshot.IsSuccess() &&
                rootSnapshot.Value().ExecutionSet == 1 &&
                rootSnapshot.Value().PlanGeneration == 1 &&
                rootSnapshot.Value().Partition == 1 &&
                rootSnapshot.Value().OriginEpoch == 7 &&
                rootSnapshot.Value().Owner == Owner() &&
                rootSnapshot.Value().World == World() &&
                rootSnapshot.Value().ParentCommand ==
                    LogicalCommandId{300, 1, 1},
            "TaskGroup snapshot lost its full execution identity");
    auto foreignChild = TaskGroupRequest(lifetime, group);
    foreignChild.PlanGeneration = 2;
    RequireError(
        runtime.BeginTaskGroup(std::move(foreignChild)),
        "async.task_group_parent_identity_mismatch");
    auto foreignEpochChild = TaskGroupRequest(lifetime, group);
    foreignEpochChild.OriginEpoch = 8;
    RequireError(
        runtime.BeginTaskGroup(std::move(foreignEpochChild)),
        "async.task_group_parent_identity_mismatch");
    auto nested = runtime.BeginTaskGroup(TaskGroupRequest(lifetime, group));
    Require(nested.IsSuccess(), "nested TaskGroup registration failed");
    auto nestedSnapshot = runtime.Query(nested.Value());
    Require(nestedSnapshot.IsSuccess() &&
                nestedSnapshot.Value().OriginEpoch == 7,
            "nested TaskGroup did not inherit its root OriginEpoch");
    Require(runtime.Join(nested.Value()).IsSuccess() &&
                runtime.ReleaseTaskGroup(nested.Value()).IsSuccess(),
            "nested TaskGroup identity fixture did not retire");
    lifetime.reset();
    Require(!weakLifetime.expired(), "TaskGroup did not pin code lifetime");
    Require(runtime.HasRetirementBlocker(Owner(), World()),
            "live TaskGroup did not block retirement");

    std::atomic<std::size_t> runs{0};
    auto schedulerTask = CounterTaskRequest(runs, 80, 90);
    schedulerTask.RequiresSchedulerThread = true;
    RequireError(
        runtime.Submit(group, std::move(schedulerTask)),
        "async.task_scheduler_thread_dependency");
    Require(runtime.Submit(group, CounterTaskRequest(runs, 0, 40)).IsSuccess(),
            "first partitioned Task submission failed");
    RequireError(
        runtime.Submit(
            group,
            CounterTaskRequest(runs, 30, 50, CommandAccessMode::Read)),
        "async.task_partition_conflict");
    RequireError(
        runtime.Submit(group, CounterTaskRequest(runs, 90, 110)),
        "async.task_partition_outside_parent");
    Require(runtime.Submit(group, CounterTaskRequest(runs, 40, 80)).IsSuccess(),
            "second disjoint Task submission failed");
    RequireError(
        runtime.Submit(group, CounterTaskRequest(runs, 80, 90)),
        "async.task_backpressure");
    Require(runtime.Join(group).IsSuccess(), "TaskGroup Join failed");
    auto joined = runtime.Query(group);
    Require(joined.IsSuccess() &&
                joined.Value().State == AsyncTaskGroupState::Completed &&
                joined.Value().PendingTasks == 0 &&
                joined.Value().Tasks.size() == 2 &&
                runs.load(std::memory_order_relaxed) == 2,
            "TaskGroup terminal state or task count was incorrect");
    RequireError(
        runtime.Submit(group, CounterTaskRequest(runs, 80, 90)),
        "async.task_group_admission_closed");
    Require(runtime.ReleaseTaskGroup(group).IsSuccess(),
            "completed TaskGroup did not release");
    // Release removes admission immediately, but a returning Host dispatcher
    // may still own the record and its plugin instances until its closure exits.
    const auto pinDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!weakLifetime.expired() && std::chrono::steady_clock::now() < pinDeadline)
        std::this_thread::yield();
    Require(weakLifetime.expired(), "released TaskGroup retained code lifetime");
    // The physical shell is refunded after the final code reference; observing
    // that destructor does not prove the following Host refund already ran.
    while (runtime.HasRetirementBlocker(Owner(), World()) && std::chrono::steady_clock::now() < pinDeadline)
        std::this_thread::yield();
    Require(!runtime.HasRetirementBlocker(Owner(), World()),
            "released TaskGroup still blocked retirement");
    RequireError(runtime.Query(group), "async.task_group_handle_stale");
    const auto snapshot = runtime.Snapshot();
    Require(HasTaskDiagnostic(
                snapshot, AsyncTaskDiagnosticKind::PartitionConflict) &&
                HasTaskDiagnostic(
                    snapshot,
                    AsyncTaskDiagnosticKind::PartitionOutsideParent) &&
                HasTaskDiagnostic(
                    snapshot, AsyncTaskDiagnosticKind::Backpressure),
            "TaskGroup partition or budget diagnostics were not retained");
}

struct JoinCycleTask final {
    AsyncTaskGroupRuntime* Runtime = nullptr;
    AsyncTaskGroupHandle Group;
    std::atomic<bool>* Detected = nullptr;
};

bool RunJoinCycleTask(
    void* storage,
    const AsyncTaskContext&) noexcept {
    auto& task = *static_cast<JoinCycleTask*>(storage);
    auto joined = task.Runtime->Join(task.Group);
    task.Detected->store(
        !joined && joined.GetError().Code() == "async.task_group_join_cycle",
        std::memory_order_release);
    return true;
}

struct NestedHelpingTask final {
    AsyncTaskGroupRuntime* Runtime = nullptr;
    AsyncTaskGroupHandle Parent;
    std::shared_ptr<const void> Lifetime;
    std::atomic<std::size_t>* ChildRuns = nullptr;
    std::atomic<bool>* Completed = nullptr;
};

bool RunNestedHelpingTask(
    void* storage,
    const AsyncTaskContext&) noexcept {
    auto& task = *static_cast<NestedHelpingTask*>(storage);
    auto childRequest = TaskGroupRequest(task.Lifetime, task.Parent);
    childRequest.ParentAccess.clear();
    auto child = task.Runtime->BeginTaskGroup(std::move(childRequest));
    if (!child) return false;
    auto submitted = task.Runtime->Submit(
        child.Value(), CounterTaskRequest(*task.ChildRuns, 0, 50));
    auto joined = submitted ? task.Runtime->Join(child.Value())
                            : Result<void>::Failure(submitted.GetError());
    auto released = joined ? task.Runtime->ReleaseTaskGroup(child.Value())
                           : Result<void>::Failure(joined.GetError());
    const bool completed = submitted && joined && released;
    task.Completed->store(completed, std::memory_order_release);
    return completed;
}

void TestTaskGroupHelpingAndCycleDetection() {
    AsyncTaskGroupRuntimeConfig config;
    config.WorkerConcurrency = 1;
    AsyncTaskGroupRuntime runtime(52, config);
    auto lifetime = std::make_shared<int>(13);

    auto cycleGroup = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(cycleGroup.IsSuccess(), "cycle TaskGroup did not begin");
    std::atomic<bool> cycleDetected{false};
    AsyncTaskRequest cycleTask;
    cycleTask.Instance = std::make_shared<JoinCycleTask>(JoinCycleTask{
        &runtime, cycleGroup.Value(), &cycleDetected});
    cycleTask.Invoke = &RunJoinCycleTask;
    Require(runtime.Submit(cycleGroup.Value(), std::move(cycleTask)).IsSuccess(),
            "cycle probe task did not submit");
    Require(runtime.Join(cycleGroup.Value()).IsSuccess() &&
                cycleDetected.load(std::memory_order_acquire),
            "same-group Join did not fail fast without deadlock");
    Require(runtime.ReleaseTaskGroup(cycleGroup.Value()).IsSuccess(),
            "cycle probe group did not release");

    auto parentRequest = TaskGroupRequest(lifetime);
    parentRequest.Grant = Grant(AllAsyncHostFeatures, parentRequest.World, parentRequest.Owner, 2);
    parentRequest.Grant.MaxExecutingTasks = 1;
    parentRequest.Grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(parentRequest.Owner, parentRequest.Grant);
    auto parent = runtime.BeginTaskGroup(std::move(parentRequest));
    Require(parent.IsSuccess(), "helping parent TaskGroup did not begin");
    std::atomic<std::size_t> childRuns{0};
    std::atomic<bool> nestedCompleted{false};
    AsyncTaskRequest nestedTask;
    nestedTask.Instance = std::make_shared<NestedHelpingTask>(
        NestedHelpingTask{
            &runtime,
            parent.Value(),
            lifetime,
            &childRuns,
            &nestedCompleted});
    nestedTask.Invoke = &RunNestedHelpingTask;
    Require(runtime.Submit(parent.Value(), std::move(nestedTask)).IsSuccess(),
            "nested helping task did not submit");
    Require(runtime.Join(parent.Value()).IsSuccess() &&
                childRuns.load(std::memory_order_relaxed) == 1 &&
                nestedCompleted.load(std::memory_order_acquire),
            "single-worker nested Join did not help child execution");
    Require(runtime.ReleaseTaskGroup(parent.Value()).IsSuccess(),
            "helping parent TaskGroup did not release");
    Require(HasTaskDiagnostic(
                runtime.Snapshot(), AsyncTaskDiagnosticKind::JoinCycle),
            "Join cycle diagnostic was not retained");
}

void TestNestedHelpingShellBound() {
    struct State : std::enable_shared_from_this<State> {
        AsyncTaskGroupRuntime* Runtime = nullptr;
        AsyncTaskGroupHandle Parent;
        std::shared_ptr<AsyncAdmissionLedger> Ledger;
        std::atomic<unsigned> Live{0}, Runs{0};
        unsigned Accepted = 0;
        bool Rejected = false;
        std::shared_ptr<ExternalWorkSource> Cleanup;
        std::shared_ptr<std::atomic<unsigned>> CleanupRuns = std::make_shared<std::atomic<unsigned>>(0);
    };
    struct Child {
        std::shared_ptr<State> Owner;
        explicit Child(std::shared_ptr<State> owner) : Owner(std::move(owner)) { ++Owner->Live; }
        ~Child() { --Owner->Live; }
    };
    auto state = std::make_shared<State>();
    state->Ledger = std::make_shared<AsyncAdmissionLedger>();
    AsyncTaskGroupRuntimeConfig config;
    config.WorkerConcurrency = 1;
    config.MaxGroups = 2;
    config.MaxQueuedTasks = 2;
    AsyncTaskGroupRuntime runtime(88002, config, state->Ledger);
    state->Runtime = &runtime;
    auto lifetime = std::make_shared<int>(1);
    auto request = TaskGroupRequest(lifetime);
    request.Grant = Grant(AllAsyncHostFeatures, request.World, request.Owner, 2);
    auto parent = runtime.BeginTaskGroup(request);
    Require(parent.IsSuccess(), "shell diagnostic parent failed");
    state->Parent = parent.Value();
    AsyncTaskRequest task;
    task.Instance = state;
    task.Access = {{TaskAccessKey(), CommandAccessMode::Write, 0, 100}};
    task.Invoke = [](void* data, const AsyncTaskContext& context) noexcept {
        auto& state = *static_cast<State*>(data);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        for (unsigned i = 0; i < 32; ++i) {
            if (context.IsCancellationRequested() || std::chrono::steady_clock::now() > deadline) return false;
            auto request = TaskGroupRequest({}, state.Parent);
            request.ParentAccess.clear();
            auto child = state.Runtime->BeginTaskGroup(std::move(request));
            if (!child) return false;
            AsyncTaskRequest work;
            // The diagnostic keeps no strong reference to this child instance.
            work.Instance = std::make_shared<Child>(state.shared_from_this());
            work.Access = {{TaskAccessKey(), CommandAccessMode::Write, 0, 50}};
            work.Invoke = [](void* storage, const AsyncTaskContext&) noexcept {
                ++static_cast<Child*>(storage)->Owner->Runs;
                return true;
            };
            const auto before = state.Runtime->Snapshot();
            const auto beforeLedger = state.Ledger->Snapshot();
            auto submitted = state.Runtime->Submit(child.Value(), std::move(work));
            if (!submitted) {
                const auto after = state.Runtime->Snapshot();
                const auto afterLedger = state.Ledger->Snapshot();
                state.Rejected = submitted.GetError().Code() == "async.task_shell_backpressure" &&
                    after.Revision == before.Revision && after.BudgetBytes == before.BudgetBytes &&
                    after.QueuedTasks == before.QueuedTasks && after.PhysicalShells == before.PhysicalShells &&
                    afterLedger.size() == beforeLedger.size() && !afterLedger.empty() &&
                    afterLedger.front().WorkBytes == beforeLedger.front().WorkBytes &&
                    afterLedger.front().ConcurrentTasks == beforeLedger.front().ConcurrentTasks;
                if (!state.Runtime->Join(child.Value()) || !state.Runtime->ReleaseTaskGroup(child.Value())) return false;
                const auto remaining = state.Runtime->Snapshot();
                std::cout << "nested-shell bounded accepted=" << state.Accepted << " live=" << state.Live
                    << " groups=" << remaining.Groups.size() << " shells=" << remaining.PhysicalShells
                    << " capacity=" << remaining.PhysicalShellCapacity << '\n';
                if (!state.Rejected || state.Accepted != 2 || state.Live != 2 || remaining.PhysicalShells != 3) return false;
                TyeWorkSourceV1 api{};
                api.StructSize = sizeof(api); api.InterfaceVersion = 1; api.Context = state.CleanupRuns.get();
                api.RequestCancel = [](void*) {};
                api.PollDrained = [](void*) -> std::uint32_t { return TYE_WORK_SOURCE_DRAINED; };
                api.Release = [](void* data) { ++*static_cast<std::atomic<unsigned>*>(data); };
                auto source = ExternalWorkSource::Prepare(api, state.Runtime, TaskGroupRequest(state.CleanupRuns));
                if (!source) return false;
                state.Cleanup = std::move(source).Value();
                state.Cleanup->Activate();
                if (state.Cleanup->Poll(false, true)) return false;
                const auto cleanup = state.Runtime->Snapshot();
                return cleanup.PhysicalShells == 4 && cleanup.CleanupShellReservations == 1;
            }
            if (!state.Runtime->Join(child.Value()) || !state.Runtime->ReleaseTaskGroup(child.Value())) return false;
            ++state.Accepted;
        }
        return false; // Small physical capacity must reject before the fixed loop limit.
    };
    Require(runtime.Submit(parent.Value(), std::move(task)).IsSuccess() && runtime.Join(parent.Value()).IsSuccess(),
        "bounded nested helping shell diagnostic failed");
    Require(runtime.ReleaseTaskGroup(parent.Value()).IsSuccess(), "shell diagnostic parent release failed");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool cleanupDrained = false;
    while (!cleanupDrained && std::chrono::steady_clock::now() < deadline) {
        cleanupDrained = state->Cleanup->Poll(false, true);
        std::this_thread::yield();
    }
    Require(cleanupDrained && *state->CleanupRuns == 1, "ordinary saturation consumed reserved cleanup capacity");
    state->Cleanup.reset();
    while (state->Live != 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    std::cout << "nested-shell after-parent live=" << state->Live << " runs=" << state->Runs << '\n';
    Require(state->Live == 0 && state->Runs == 2 && state->Ledger->Snapshot().empty(),
        "nested child instances did not drain after parent returned");
    while (runtime.Snapshot().PhysicalOwners != 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(runtime.Snapshot().PhysicalOwners == 0 && runtime.Snapshot().PhysicalShells == 0,
        "physical owners did not settle after parent return");
    auto recovered = runtime.BeginTaskGroup(request);
    Require(recovered.IsSuccess(), "shell capacity did not re-admit a group");
    AsyncTaskRequest again;
    again.Instance = std::make_shared<int>(1);
    again.Invoke = [](void*, const AsyncTaskContext&) noexcept { return true; };
    auto accepted = runtime.Submit(recovered.Value(), std::move(again));
    Require(accepted && accepted.Value().Index == 0 && runtime.Join(recovered.Value()) &&
        runtime.ReleaseTaskGroup(recovered.Value()), "shell capacity did not recover without lost task index");
}

void TestPhysicalShellLastOwner() {
    const auto before = WaitForRetainedHostIdle();
    auto runtime = std::make_unique<AsyncTaskGroupRuntime>(88003,
        AsyncTaskGroupRuntimeConfig{.MaxJoinNanoseconds = 1'000'000});
    auto lifetime = std::make_shared<int>(1);
    auto group = runtime->BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(group.IsSuccess(), "physical epilogue group failed");
    GroupIdleEntered = false; GroupIdleRelease = false; GroupIdleExited = false;
    async_task_group_runtime_test::SetTaskDispatcherRefundHook(&PauseFirstGroupIdle);
    struct Cleanup { ~Cleanup() {
        GroupIdleRelease = true;
        async_task_group_runtime_test::SetTaskDispatcherRefundHook(nullptr);
    } } cleanup;
    AsyncTaskRequest task;
    task.Instance = std::make_shared<int>(1);
    task.Invoke = [](void*, const AsyncTaskContext&) noexcept { return true; };
    Require(runtime->Submit(group.Value(), std::move(task)) && runtime->Join(group.Value()) &&
        runtime->ReleaseTaskGroup(group.Value()), "physical epilogue task failed");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!GroupIdleEntered && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(GroupIdleEntered, "refund/state-release barrier not reached");
    const auto during = runtime->Snapshot();
    Require(during.Groups.empty() && during.PhysicalShells == 0 && during.PhysicalOwners == 1,
        "quota refund incorrectly ended physical state ownership");
    runtime.reset();
    AsyncTaskGroupRuntime::PumpRetainedArenaRegistry();
    const auto retained = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(retained.Resident == before.Resident + 1 && retained.LiveRuntimes == before.LiveRuntimes + 1,
        "pump released the last state owner before its epilogue exited");
    GroupIdleRelease = true;
    const auto after = WaitForRetainedHostIdle();
    Require(after.Resident == before.Resident && after.LiveRuntimes == before.LiveRuntimes,
        "last physical owner did not autonomously reap");
}

void TestCleanupPhysicalReservation() {
    struct Source {
        std::atomic<unsigned> Polls{0}, Cancels{0}, Releases{0};
        std::atomic<bool> Ready{false};
    };
    auto sourceState = std::make_shared<Source>();
    TyeWorkSourceV1 api{};
    api.StructSize = sizeof(api); api.InterfaceVersion = 1; api.Context = sourceState.get();
    api.RequestCancel = [](void* data) { ++static_cast<Source*>(data)->Cancels; };
    api.PollDrained = [](void* data) -> std::uint32_t {
        auto& state = *static_cast<Source*>(data); ++state.Polls;
        return state.Ready ? TYE_WORK_SOURCE_DRAINED : TYE_WORK_SOURCE_PENDING;
    };
    api.Release = [](void* data) { ++static_cast<Source*>(data)->Releases; };
    AsyncTaskGroupRuntimeConfig config;
    config.MaxGroups = 1; config.WorkerConcurrency = 1;
    AsyncTaskGroupRuntime runtime(88004, config);
    auto prepared = ExternalWorkSource::Prepare(api, &runtime, TaskGroupRequest(sourceState));
    Require(prepared.IsSuccess(), "cleanup physical source admission failed");
    auto source = std::move(prepared).Value();
    source->Activate();
    GroupIdleEntered = false; GroupIdleRelease = false; GroupIdleExited = false;
    async_task_group_runtime_test::SetTaskDispatcherIdleHook(&PauseFirstGroupIdle);
    struct Cleanup { ~Cleanup() {
        GroupIdleRelease = true; async_task_group_runtime_test::SetTaskDispatcherIdleHook(nullptr);
    } } cleanup;
    Require(!source->Poll(false, false), "first cleanup poll unexpectedly drained");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!GroupIdleEntered && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(GroupIdleEntered && sourceState->Polls == 1, "cleanup did not reach idle epilogue");
    const auto before = runtime.Snapshot();
    sourceState->Ready = true;
    Require(!source->Poll(true, true) && source->State() == AsyncExternalSourceState::Pending,
        "cleanup old shell did not produce retryable Pending");
    const auto blocked = runtime.Snapshot();
    Require(blocked.PhysicalShells == 1 && blocked.CleanupShellReservations == 1 &&
        blocked.Revision == before.Revision && sourceState->Cancels == 0 && sourceState->Releases == 0,
        "cleanup shell backpressure lost ownership or changed logical state");
    GroupIdleRelease = true;
    bool drained = false;
    while (!drained && std::chrono::steady_clock::now() < deadline) {
        drained = source->Poll(false, false);
        std::this_thread::yield();
    }
    Require(drained && sourceState->Cancels == 1 && sourceState->Releases == 1,
        "cleanup retry lost cancellation/last-access or duplicated release");
    while (runtime.Snapshot().PhysicalOwners != 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    Require(runtime.Snapshot().CleanupShellReservations == 0, "cleanup pool reservation did not retire");
    // Reuse the logical group slot while its old physical callback is retained.
    source.reset();
    auto old = ExternalWorkSource::Prepare(api, &runtime, TaskGroupRequest(sourceState));
    Require(old.IsSuccess(), "cleanup generation fixture failed");
    source = std::move(old).Value(); source->Activate();
    GroupIdleEntered = false; GroupIdleRelease = false; GroupIdleExited = false;
    Require(!source->Poll(false, true), "cleanup generation unexpectedly drained inline");
    const auto generationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!GroupIdleEntered && std::chrono::steady_clock::now() < generationDeadline) std::this_thread::yield();
    Require(GroupIdleEntered && source->Poll(false, true), "old cleanup logical slot did not release");
    auto denied = ExternalWorkSource::Prepare(api, &runtime, TaskGroupRequest(sourceState));
    RequireError(denied, "async.source_cleanup_shell_exhausted");
    Require(runtime.Snapshot().Groups.empty() && runtime.Snapshot().CleanupShellReservations == 1,
        "new cleanup generation reused the old shell reservation");
    GroupIdleRelease = true;
    while (runtime.Snapshot().PhysicalOwners != 0 && std::chrono::steady_clock::now() < generationDeadline) std::this_thread::yield();
    auto reused = ExternalWorkSource::Prepare(api, &runtime, TaskGroupRequest(sourceState));
    Require(reused.IsSuccess(), "cleanup physical capacity did not recover after old generation exited");
}

void TestTaskGroupQuiesceCancellationAndAffinity() {
    AsyncTaskGroupRuntime runtime(53);
    auto lifetime = std::make_shared<int>(14);
    auto parent = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(parent.IsSuccess(), "quiesce parent group did not begin");
    auto child = runtime.BeginTaskGroup(
        TaskGroupRequest(lifetime, parent.Value()));
    Require(child.IsSuccess(), "quiesce child group did not begin");

    auto prepared = runtime.PrepareQuiesce(Owner(), World());
    Require(prepared.IsSuccess(), "TaskGroup quiesce Prepare failed");
    RequireError(
        runtime.BeginTaskGroup(TaskGroupRequest(lifetime)),
        "async.task_group_quiesced");
    Require(runtime.Query(parent.Value()).IsSuccess() &&
                runtime.Query(child.Value()).IsSuccess(),
            "TaskGroup Prepare irreversibly removed live groups");
    Require(runtime.AbortQuiesce(prepared.Value()).IsSuccess(),
            "TaskGroup quiesce Abort failed");
    auto resumed = runtime.BeginTaskGroup(TaskGroupRequest(lifetime));
    Require(resumed.IsSuccess(),
            "TaskGroup admission did not recover after Abort");

    auto commitPrepare = runtime.PrepareQuiesce(Owner(), World());
    Require(commitPrepare.IsSuccess() &&
                commitPrepare.Value() != prepared.Value(),
            "TaskGroup quiesce token identity was reused");
    auto committed = runtime.CommitQuiesce(commitPrepare.Value());
    Require(committed.IsSuccess() && committed.Value().AdmissionClosed &&
                committed.Value().RemainingBlockers == 3,
            "TaskGroup quiesce Commit did not cancel its exact scope");
    const auto retired = runtime.PumpRetirement(Owner(), World());
    Require(retired.WorkReaped == 3 && retired.RemainingBlockers == 0 &&
                !runtime.HasRetirementBlocker(Owner(), World()),
            "Host pump did not release committed TaskGroups child-first");
    RequireError(runtime.Query(parent.Value()), "async.task_group_handle_stale");
    RequireError(runtime.Query(child.Value()), "async.task_group_handle_stale");
    RequireError(runtime.Query(resumed.Value()), "async.task_group_handle_stale");

    auto otherWorldRequest = TaskGroupRequest(lifetime, {}, World(2, 1));
    otherWorldRequest.ParentAffinity = ExecutionAffinity::SchedulerThread;
    auto otherWorld = runtime.BeginTaskGroup(std::move(otherWorldRequest));
    Require(otherWorld.IsSuccess(),
            "World-scoped Quiesce closed another World");
    std::atomic<std::size_t> runs{0};
    auto schedulerTask = CounterTaskRequest(runs, 0, 10);
    schedulerTask.RequiresSchedulerThread = true;
    RequireError(
        runtime.Submit(otherWorld.Value(), std::move(schedulerTask)),
        "async.task_scheduler_thread_dependency");
    Require(runtime.Cancel(otherWorld.Value(), AsyncCancelReason::Stop).IsSuccess(),
            "other World group did not cancel");
    RequireError(
        runtime.BeginTaskGroup(
            TaskGroupRequest(lifetime, otherWorld.Value(), World(2, 1))),
        "async.task_group_parent_stale");
    RequireError(
        runtime.Cancel(otherWorld.Value()),
        "async.task_group_cancel_duplicate");
    RequireError(runtime.Join(otherWorld.Value()), "async.task_group_cancelled");
    Require(runtime.PumpRetirement(Owner(), World(2, 1)).WorkReaped == 1,
            "Host pump did not release the unrelated World group");
    Require(HasTaskDiagnostic(
                runtime.Snapshot(), AsyncTaskDiagnosticKind::Quiesced),
            "Quiesce diagnostic was not retained");
}

void TestExecutionQuiesceAndRetirement() {
    AsyncExecutionRuntime runtime(61);
    auto lifetime = std::make_shared<int>(17);
    std::weak_ptr<int> weakLifetime = lifetime;
    auto trigger = runtime.RegisterTriggerBinding(TriggerBinding(lifetime));
    Require(trigger.IsSuccess(), "quiesce Trigger did not register");
    auto local = runtime.BindLocalState(AsyncLocalStateBinding{
        Owner(),
        World(),
        LogicalCommandId{100, 1, 1},
        MakeTypeId("test.async.quiesce.state"),
        1,
        8,
        lifetime,
    });
    Require(local.IsSuccess(), "quiesce LocalState did not bind");
    auto prepared = runtime.PrepareQuiesce(
        Owner(), World(), AsyncCancelReason::WorldDestroy);
    Require(prepared.IsSuccess(), "World quiesce Prepare failed");
    RequireError(
        runtime.BeginWork(WorkRequest(std::make_shared<int>(18))),
        "async.work_quiesced");
    RequireError(
        runtime.RegisterTriggerBinding(
            TriggerBinding(std::make_shared<int>(19))),
        "async.trigger_quiesced");
    Require(runtime.QueryTrigger(trigger.Value()).IsSuccess() &&
                runtime.ObserveLocalState(
                    local.Value(), Owner(), World(),
                    LogicalCommandId{100, 1, 1}).IsSuccess(),
            "Prepare irreversibly removed Trigger or LocalState");
    Require(runtime.AbortQuiesce(prepared.Value()).IsSuccess(),
            "World quiesce Abort failed");
    auto armed = runtime.ArmTrigger(trigger.Value(), ArmRequest());
    Require(armed.IsSuccess(), "Abort did not restore Trigger Arm admission");
    lifetime.reset();
    Require(runtime.HasRetirementBlocker(Owner(), World()),
            "active async records did not block retirement");

    auto commitPrepare = runtime.PrepareQuiesce(
        Owner(), World(), AsyncCancelReason::WorldDestroy);
    Require(commitPrepare.IsSuccess() &&
                commitPrepare.Value() != prepared.Value(),
            "World quiesce transaction token was reused");
    auto quiesced = runtime.CommitQuiesce(commitPrepare.Value());
    Require(quiesced.IsSuccess() && quiesced.Value().AdmissionClosed &&
                quiesced.Value().CancelledWork == 1 &&
                quiesced.Value().ReleasedTriggers == 1 &&
                quiesced.Value().ReleasedLocalStates == 1 &&
                quiesced.Value().RemainingBlockers == 0,
            "World quiesce Commit did not retire plan-owned state");
    RequireError(
        runtime.QueryTrigger(trigger.Value()), "async.trigger_binding_stale");
    RequireError(
        runtime.ObserveLocalState(
            local.Value(), Owner(), World(), LogicalCommandId{100, 1, 1}),
        "async.local_state_handle_stale");
    RequireError(
        runtime.SignalCompletion(
            armed.Value().Token, armed.Value().Sequence),
        "async.completion_late");
    RequireError(runtime.QueryWork(armed.Value().Token), "async.work_token_stale");

    auto otherWorldLifetime = std::make_shared<int>(20);
    auto otherWorld = runtime.BeginWork(
        WorkRequest(otherWorldLifetime, Owner(), World(2, 1)));
    Require(otherWorld.IsSuccess() &&
                runtime.StartWork(otherWorld.Value()).IsSuccess(),
            "World-scoped quiesce closed an unrelated World");
    Require(runtime.CancelWork(otherWorld.Value()).IsSuccess() &&
                runtime.PumpRetirement(Owner(), World(2, 1)).WorkReaped == 1,
            "unrelated World work did not cleanly retire");

    Require(!runtime.HasRetirementBlocker(Owner(), World()) &&
                weakLifetime.expired(),
            "quiesced owner retained state after Host retirement pump");
    const auto snapshot = runtime.Snapshot();
    Require(snapshot.QuiescedScopes.empty() &&
                HasDiagnostic(snapshot, AsyncDiagnosticKind::Quiesced) &&
                HasDiagnostic(
                    snapshot, AsyncDiagnosticKind::RetirementBlocked),
            "quiesce diagnostics or transaction cleanup evidence was lost");
}

void TestCompletionQuiesceLinearizationAndGenerationIsolation() {
    AsyncExecutionRuntime oldRuntime(62);
    auto lifetime = std::make_shared<int>(21);
    auto binding = oldRuntime.RegisterTriggerBinding(TriggerBinding(lifetime));
    Require(binding.IsSuccess(), "completion race Trigger did not register");
    auto armed = oldRuntime.ArmTrigger(binding.Value(), ArmRequest());
    Require(armed.IsSuccess(), "completion race Trigger did not arm");
    Require(oldRuntime.SignalCompletion(
                armed.Value().Token, armed.Value().Sequence)
                .IsSuccess(),
            "completion race event was not accepted");
    auto quiesced = oldRuntime.BeginQuiesce(Owner(), World());
    Require(quiesced.IsSuccess() &&
                quiesced.Value().CompletionOwnedWork == 1 &&
                quiesced.Value().CompletionDrain.Completed == 1 &&
                quiesced.Value().ReleasedTriggers == 1 &&
                quiesced.Value().RemainingBlockers == 0,
            "accepted completion did not win quiesce linearization");
    RequireError(
        oldRuntime.QueryWork(armed.Value().Token), "async.work_token_stale");

    AsyncExecutionRuntime newRuntime(63);
    const auto newOwner = Owner(1, 1, 2);
    auto newBinding = newRuntime.RegisterTriggerBinding(
        TriggerBinding(std::make_shared<int>(22), newOwner));
    Require(newBinding.IsSuccess(), "new generation Trigger did not register");
    RequireError(
        newRuntime.SignalCompletion(
            armed.Value().Token, armed.Value().Sequence),
        "async.completion_token_stale");
    const auto newState = newRuntime.QueryTrigger(newBinding.Value());
    Require(newState.IsSuccess() &&
                newState.Value().State == AsyncTriggerState::Idle &&
                newState.Value().Sequence == 0,
            "old generation completion changed new Trigger state");
    Require(!oldRuntime.HasRetirementBlocker(Owner(), World()),
            "completion-owned old generation work did not auto-reap");
    Require(newRuntime.ReleaseTriggerBinding(newBinding.Value()).IsSuccess(),
            "new generation Trigger did not release");
}

void TestCompletionCancelRace() {
    constexpr std::size_t WorkCount = 64;
    AsyncRuntimeConfig config;
    config.MaxWorkTokens = WorkCount;
    config.MaxCompletionQueue = WorkCount;
    config.MaxBudgetBytes =
        WorkCount * (AsyncHostWorkTokenBaseChargeBytes + 1);
    AsyncExecutionRuntime runtime(64, config);
    auto lifetime = std::make_shared<int>(23);
    std::vector<AsyncWorkToken> tokens;
    tokens.reserve(WorkCount);
    for (std::size_t index = 0; index < WorkCount; ++index) {
        auto work = runtime.BeginWork(
            WorkRequest(lifetime, Owner(), World(), index + 1, 1));
        Require(work.IsSuccess() && runtime.StartWork(work.Value()).IsSuccess(),
                "race WorkToken did not start");
        tokens.push_back(work.Value());
    }

    std::atomic<bool> start{false};
    std::atomic<std::size_t> accepted{0};
    std::atomic<std::size_t> rejected{0};
    std::thread completion([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        for (std::size_t index = 0; index < tokens.size(); ++index) {
            if (runtime.SignalCompletion(tokens[index], index + 1)) {
                accepted.fetch_add(1, std::memory_order_relaxed);
            } else {
                rejected.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    start.store(true, std::memory_order_release);
    auto quiesced = runtime.BeginQuiesce(
        Owner(), World(), AsyncCancelReason::Stop);
    completion.join();
    Require(quiesced.IsSuccess(), "racing Stop quiesce failed");
    const auto retired =
        runtime.PumpRetirement(Owner(), World(), WorkCount, true);

    Require(accepted.load(std::memory_order_relaxed) +
                    rejected.load(std::memory_order_relaxed) ==
                WorkCount &&
                retired.RemainingBlockers == 0 &&
                !runtime.HasRetirementBlocker(Owner(), World()),
            "completion/cancel race did not retire exactly one outcome per token");
}

void TestTriggerCompletionReservationOwner(std::string_view path, bool abort) {
    AsyncRuntimeConfig config;
    config.MaxWorkTokens = config.MaxTriggerBindings = config.MaxResults = config.MaxCompletionQueue = 1;
    config.DeadlineEpochs = 3; config.StallBudget = 1;
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    AsyncExecutionRuntime runtime(620301, config, {}, admission);
    auto lifetime = std::make_shared<int>(6203);
    auto binding = TriggerBinding(lifetime);
    binding.ExecutionSet = 52; binding.Partition = 3;
    auto registered = runtime.RegisterTriggerBinding(std::move(binding));
    Require(registered.IsSuccess(), "Completion-owner Trigger registration failed.");
    auto request = ArmRequest();
    request.ExecutionSet = 52; request.PlanGeneration = 7; request.Partition = 3;
    request.ParentCommand = Node(100,1).Origin; request.Grant = Grant();
    auto arm = runtime.ArmTrigger(registered.Value(), std::move(request));
    Require(arm.IsSuccess(), "Completion-owner Trigger did not arm.");
    const auto type = MakeTypeId("test.work.completion.owner");
    auto reservation = runtime.ReserveCompletion(arm.Value().Token, arm.Value().Sequence, type, 1, 4);
    Require(reservation.IsSuccess(), "Completion-owner reservation failed.");
    const auto checkUsage = [&] {
        const auto usage = admission->Snapshot();
        return usage.size() == 1 && usage[0].WorkBytes == AsyncHostWorkTokenBaseChargeBytes + 8 &&
            usage[0].ResultBytes == 4;
    };
    Require(checkUsage(), "Completion-owner initial budget admission failed.");
    std::optional<AsyncQuiesceToken> quiesce;
    if (path == "quiesce") {
        auto prepared = runtime.PrepareQuiesce(Owner(), World(), AsyncCancelReason::WorldDestroy);
        Require(prepared.IsSuccess(), "Completion-owner quiesce Prepare failed."); quiesce = prepared.Value();
        auto committed = runtime.CommitQuiesce(*quiesce);
        Require(committed && committed.Value().CompletionOwnedWork == 1, "Quiesce did not count the completion owner.");
    } else if (path == "pump") {
        static_cast<void>(runtime.PumpRetirement(Owner(), World(), 1, true, 52, 7, 3));
    } else if (path == "deadline") {
        auto progress = runtime.InspectProgress(4);
        Require(progress && progress.Value().Inspected == 1 && progress.Value().RemainingActive == 1 &&
            progress.Value().CancelledDeadline == 0, "Completion-owner deadline inspection lost its active owner/count.");
    } else {
        Require(path == "stall" && runtime.InspectProgress(1),
            "Completion-owner no-progress inspection failed.");
        auto progress = runtime.InspectProgress(2);
        Require(progress && progress.Value().Inspected == 1 && progress.Value().RemainingActive == 1 &&
            progress.Value().CancelledNoProgress == 0, "Completion-owner stall inspection lost its active owner/count.");
    }
    const auto work = runtime.QueryWork(arm.Value().Token);
    const bool held = work && work.Value().State == AsyncWorkState::Completing &&
        runtime.Snapshot().PendingCompletions == 1 && checkUsage() &&
        runtime.HasRetirementBlocker(Owner(), World(), 52, 7, 3);
    std::cout << "Work completion owner: path=" << path << " finish=" << (abort ? "abort" : "commit")
        << " retained=" << bool(work) << " completing=" << bool(work && work.Value().State == AsyncWorkState::Completing)
        << " pending=" << runtime.Snapshot().PendingCompletions << " budget_held=" << checkUsage()
        << " owner_preserved=" << held << '\n';
    Require(held, "A retirement/progress path cancelled or reaped the original reserved completion owner.");
    if (abort) {
        Require(runtime.AbortCompletion(std::move(reservation).Value()).IsSuccess(), "Original completion Abort was invalidated.");
        const auto after = runtime.QueryWork(arm.Value().Token);
        Require(after && after.Value().State == (quiesce ? AsyncWorkState::Cancelled : AsyncWorkState::Running) &&
            runtime.Snapshot().PendingCompletions == 0, "Completion Abort lost scope cancellation or restored wrong state.");
    } else {
        AsyncResultPayload payload; payload.Type = type; payload.Version = 1;
        payload.Bytes = {std::byte{1},std::byte{2},std::byte{3},std::byte{4}};
        Require(runtime.CommitCompletion(std::move(reservation).Value(), std::move(payload)).IsSuccess(),
            "Original completion Commit was invalidated.");
        Require(runtime.DrainCompletions().Completed == 1 &&
            runtime.QueryWork(arm.Value().Token).Value().State == AsyncWorkState::Completed,
            "Original completion failed to win its terminal transition.");
    }
    const auto retired = runtime.PumpRetirement(Owner(), World(), 1, true, 52, 7, 3);
    Require(retired.RemainingBlockers == 0 && admission->Snapshot().empty() &&
        runtime.Snapshot().PendingCompletions == 0, "Completion-owner cleanup leaked budget, reservation or retirement state.");
    auto nextBinding = runtime.RegisterTriggerBinding(TriggerBinding(lifetime));
    Require(nextBinding.IsSuccess(), "Completion-owner cleanup stranded the single Trigger slot.");
    auto nextRequest = ArmRequest();
    nextRequest.ExecutionSet = 52; nextRequest.PlanGeneration = 7; nextRequest.Partition = 3;
    nextRequest.ParentCommand = Node(100,1).Origin; nextRequest.Grant = Grant();
    auto next = runtime.ArmTrigger(nextBinding.Value(), std::move(nextRequest));
    Require(next && runtime.SignalCompletion(next.Value().Token, next.Value().Sequence) &&
        runtime.BeginQuiesce(Owner(), World()).IsSuccess() && admission->Snapshot().empty(),
        "Completion-owner cleanup did not restore the next legitimate admission/completion/quiesce.");
}

void TestPreparedQuiesceCompletionAbort(std::string_view failure) {
    for (bool prepareFirst : {false, true}) {
        auto admission = std::make_shared<AsyncAdmissionLedger>();
        AsyncRuntimeConfig config;
        config.MaxWorkTokens = config.MaxTriggerBindings = config.MaxResults = config.MaxCompletionQueue = 1;
        AsyncExecutionRuntime runtime(620401, config, {}, admission);
        auto lifetime = std::make_shared<int>(6204);
        auto binding = runtime.RegisterTriggerBinding(TriggerBinding(lifetime));
        Require(binding.IsSuccess(), "Prepared completion Trigger registration failed.");
        auto request = ArmRequest();
        request.ExecutionSet = 52; request.PlanGeneration = 7; request.Partition = 3;
        request.ParentCommand = Node(100, 1).Origin; request.Grant = Grant();
        auto arm = runtime.ArmTrigger(binding.Value(), std::move(request));
        Require(arm.IsSuccess(), "Prepared completion Work admission failed.");
        std::optional<AsyncQuiesceToken> quiesce;
        const auto prepare = [&] {
            auto prepared = runtime.PrepareQuiesce(Owner(), World(), AsyncCancelReason::WorldDestroy);
            Require(prepared.IsSuccess(), "Prepared completion Quiesce failed.");
            quiesce = prepared.Value();
        };
        if (prepareFirst) prepare();
        const auto type = MakeTypeId("test.prepared.completion");
        auto reservation = runtime.ReserveCompletion(arm.Value().Token, arm.Value().Sequence, type, 1, 4);
        Require(reservation.IsSuccess(), "Prepared completion result reservation failed.");
        if (!prepareFirst) prepare();
        RequireError(runtime.BeginWork(WorkRequest(lifetime)), "async.work_quiesced");
        if (failure == "abort") {
            Require(runtime.AbortCompletion(std::move(reservation).Value()).IsSuccess(),
                "Prepared completion explicit Abort failed.");
        } else {
            AsyncResultPayload payload{type, failure == "payload" ? 2u : 1u,
                std::vector<std::byte>(4, std::byte{7})};
            Require(failure == "payload" || failure == "owner-oom", "Unknown prepared completion failure.");
            if (failure == "owner-oom") async_stop_allocation_probe::RejectAfter = 0;
            auto rejected = runtime.CommitCompletion(std::move(reservation).Value(), std::move(payload));
            async_stop_allocation_probe::RejectAfter = -1;
            RequireError(rejected, failure == "payload" ? "async.completion_reservation_payload_mismatch" :
                "async.completion_queue_allocation_failed");
        }
        const auto work = runtime.QueryWork(arm.Value().Token);
        const auto trigger = runtime.QueryTrigger(binding.Value());
        const auto usage = admission->Snapshot();
        Require(work && work.Value().State == AsyncWorkState::Running &&
            trigger && trigger.Value().State == AsyncTriggerState::Armed &&
            trigger.Value().Work == arm.Value().Token && trigger.Value().Sequence == arm.Value().Sequence &&
            runtime.Snapshot().PendingCompletions == 0 && usage.size() == 1 &&
            usage[0].ResultBytes == 0 && usage[0].WorkBytes == AsyncHostWorkTokenBaseChargeBytes + 8,
            "Completion failure during Prepare cancelled the original Work or lost its reservation refund.");
        RequireError(runtime.BeginWork(WorkRequest(lifetime)), "async.work_quiesced");
        Require(runtime.AbortQuiesce(*quiesce).IsSuccess(), "Prepared completion Quiesce Abort failed.");
        Require(runtime.SignalCompletion(arm.Value().Token, arm.Value().Sequence,
            {type, 1, std::vector<std::byte>(4, std::byte{9})}).IsSuccess() &&
            runtime.DrainCompletions().Completed == 1,
            "Quiesce Abort did not preserve completion of the original Work and Sequence.");
        for (const auto target : {Node(100, 2), Node(100, 3)})
            Require(runtime.ConsumeTrigger(binding.Value(), target, arm.Value().Sequence).IsSuccess(),
                "Prepared completion retry could not drain its original Target.");
        Require(runtime.ReapWork(arm.Value().Token) && runtime.ReleaseTriggerBinding(binding.Value()) &&
            admission->Snapshot().empty() && runtime.Snapshot().BudgetBytes == 0 &&
            runtime.Snapshot().QuiescedScopes.empty(), "Prepared completion cleanup retained original state or fees.");
        auto next = runtime.BeginWork(WorkRequest(lifetime));
        Require(next && runtime.CancelWork(next.Value()) && runtime.ReapWork(next.Value()),
            "Prepared completion Abort failed to restore the original one-slot capacity.");
        std::cout << "Prepared completion failure=" << failure << " prepare_first=" << prepareFirst
            << " original_running=1 same_work_retry=1 refund=1 cleanup=1\n";
    }
}

void TestCompletionReservationAdmission() {
    AsyncRuntimeConfig config;
    config.MaxWorkTokens = 4;
    config.MaxCompletionQueue = 2;
    config.MaxResults = 1;
    config.MaxBudgetBytes =
        4 * (AsyncHostWorkTokenBaseChargeBytes + 8);
    AsyncExecutionRuntime runtime(83, config);
    auto lifetime = std::make_shared<int>(41);
    auto first = runtime.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 1, 8));
    auto second = runtime.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 2, 8));
    auto third = runtime.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 3, 8));
    auto fourth = runtime.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 4, 8));
    Require(first && second && third && fourth &&
                runtime.StartWork(first.Value()) &&
                runtime.StartWork(second.Value()) &&
                runtime.StartWork(third.Value()) &&
                runtime.StartWork(fourth.Value()),
            "completion reservation work setup failed");

    auto independentResultBudget = runtime.ReserveCompletion(
        first.Value(), 1, MakeTypeId("test.async.reserved"), 1, 9);
    Require(independentResultBudget &&
                runtime.AbortCompletion(
                    std::move(independentResultBudget).Value()),
            "Result payload remained coupled to WorkToken declared bytes");
    auto reserved = runtime.ReserveCompletion(
        first.Value(), 1, MakeTypeId("test.async.reserved"), 1, 4);
    Require(reserved.IsSuccess() &&
                runtime.QueryWork(first.Value()).Value().State ==
                    AsyncWorkState::Completing &&
                runtime.Snapshot().PendingCompletions == 1,
            "completion Prepare did not publish its bounded reservation");
    RequireError(
        runtime.ReserveCompletion(
            first.Value(), 1, MakeTypeId("test.async.reserved"), 1, 4),
        "async.completion_duplicate");
    RequireError(
        runtime.ReserveCompletion(
            second.Value(), 2, MakeTypeId("test.async.reserved"), 1, 1),
        "async.result_capacity_exhausted");
    RequireError(
        runtime.CancelWork(first.Value(), AsyncCancelReason::Stop),
        "async.cancel_settled");
    Require(runtime.AbortCompletion(std::move(reserved).Value()).IsSuccess() &&
                runtime.QueryWork(first.Value()).Value().State ==
                    AsyncWorkState::Running &&
                runtime.Snapshot().PendingCompletions == 0,
            "completion Abort did not restore Work admission and capacity");

    auto copyFailure = runtime.ReserveCompletion(
        first.Value(), 1, MakeTypeId("test.async.reserved"), 1, 2);
    Require(copyFailure &&
                runtime.AbortCompletion(std::move(copyFailure).Value()),
            "simulated payload allocation failure did not Abort reservation");

    auto mismatched = runtime.ReserveCompletion(
        first.Value(), 1, MakeTypeId("test.async.reserved"), 1, 2);
    AsyncResultPayload wrongPayload;
    wrongPayload.Type = MakeTypeId("test.async.reserved");
    wrongPayload.Version = 1;
    wrongPayload.Bytes = {std::byte{1}};
    RequireError(
        runtime.CommitCompletion(
            std::move(mismatched).Value(), std::move(wrongPayload)),
        "async.completion_reservation_payload_mismatch");
    Require(runtime.QueryWork(first.Value()).Value().State ==
                AsyncWorkState::Running &&
                runtime.Snapshot().PendingCompletions == 0,
            "failed completion Commit leaked its reservation");

    auto firstCommit = runtime.ReserveCompletion(
        first.Value(), 1, MakeTypeId("test.async.reserved"), 1, 2);
    AsyncResultPayload firstPayload;
    firstPayload.Type = MakeTypeId("test.async.reserved");
    firstPayload.Version = 1;
    firstPayload.Bytes = {std::byte{1}, std::byte{2}};
    Require(firstCommit && runtime.CommitCompletion(
                std::move(firstCommit).Value(), std::move(firstPayload)),
            "reserved completion did not Commit");
    auto secondCommit = runtime.ReserveCompletion(
        second.Value(), 2, 0, 0, 0);
    Require(secondCommit && runtime.CommitCompletion(
                std::move(secondCommit).Value(), {}),
            "empty reserved completion did not Commit");
    RequireError(
        runtime.ReserveCompletion(third.Value(), 3, 0, 0, 0),
        "async.completion_queue_backpressure");
    const auto drained = runtime.DrainCompletions();
    Require(drained.Completed == 2 &&
                runtime.Snapshot().PendingCompletions == 0,
            "reserved completion queue did not drain exactly once");

    Require(runtime.CancelWork(third.Value(), AsyncCancelReason::Stop)
                .IsSuccess(),
            "late completion fixture did not cancel");
    RequireError(
        runtime.ReserveCompletion(third.Value(), 3, 0, 0, 0),
        "async.completion_late");
    auto quiescing = runtime.ReserveCompletion(fourth.Value(), 4, 0, 0, 0);
    auto prepared = runtime.PrepareQuiesce(
        Owner(), World(), AsyncCancelReason::WorldDestroy);
    Require(prepared.IsSuccess(),
            "completion reservation Quiesce Prepare failed");
    auto committed = runtime.CommitQuiesce(prepared.Value());
    Require(quiescing && committed && committed.Value().CompletionOwnedWork >= 1,
            "Quiesce did not preserve the completion reservation owner");
    Require(runtime.AbortCompletion(std::move(quiescing).Value()).IsSuccess() &&
                runtime.QueryWork(fourth.Value()).Value().State ==
                    AsyncWorkState::Cancelled &&
                runtime.QueryWork(fourth.Value()).Value().CancelReason ==
                    AsyncCancelReason::WorldDestroy &&
                runtime.Snapshot().PendingCompletions == 0,
            "completion Abort reopened Work inside a committed Quiesce scope");
    const auto retired = runtime.PumpRetirement(Owner(), World());
    Require(retired.RemainingBlockers == 0 &&
                !runtime.HasRetirementBlocker(Owner(), World()),
            "completion reservation fixture did not retire");

    AsyncRuntimeConfig raceConfig;
    raceConfig.MaxWorkTokens = 2;
    raceConfig.MaxCompletionQueue = 1;
    raceConfig.MaxResults = 2;
    raceConfig.MaxBudgetBytes =
        2 * (AsyncHostWorkTokenBaseChargeBytes + 8);
    AsyncExecutionRuntime race(84, raceConfig);
    auto left = race.BeginWork(WorkRequest(lifetime, Owner(), World(), 1, 8));
    auto right = race.BeginWork(WorkRequest(lifetime, Owner(), World(), 2, 8));
    Require(left && right && race.StartWork(left.Value()) &&
                race.StartWork(right.Value()),
            "completion capacity race setup failed");
    std::latch ready{2};
    std::latch start{1};
    std::optional<AsyncCompletionReservation> leftReservation;
    std::optional<AsyncCompletionReservation> rightReservation;
    std::string leftError;
    std::string rightError;
    std::thread leftThread([&] {
        ready.count_down();
        start.wait();
        auto result = race.ReserveCompletion(left.Value(), 1, 0, 0, 0);
        if (result) {
            leftReservation.emplace(std::move(result).Value());
        } else {
            leftError = result.GetError().Code();
        }
    });
    std::thread rightThread([&] {
        ready.count_down();
        start.wait();
        auto result = race.ReserveCompletion(right.Value(), 2, 0, 0, 0);
        if (result) {
            rightReservation.emplace(std::move(result).Value());
        } else {
            rightError = result.GetError().Code();
        }
    });
    ready.wait();
    start.count_down();
    leftThread.join();
    rightThread.join();
    Require(leftReservation.has_value() != rightReservation.has_value() &&
                (leftError == "async.completion_queue_backpressure" ||
                 rightError == "async.completion_queue_backpressure") &&
                race.Snapshot().PendingCompletions == 1,
            "concurrent completion reservations exceeded queue capacity");
    auto aborted = leftReservation
        ? race.AbortCompletion(std::move(*leftReservation))
        : race.AbortCompletion(std::move(*rightReservation));
    Require(aborted && race.Snapshot().PendingCompletions == 0,
            "capacity-race winner did not return its reservation");
    Require(race.CancelWork(left.Value(), AsyncCancelReason::Stop) &&
                race.CancelWork(right.Value(), AsyncCancelReason::Stop),
            "completion capacity race cleanup failed");
    static_cast<void>(race.PumpRetirement(Owner(), World()));
}

void TestTypedEmptyResultLifecycle() {
    auto admission = std::make_shared<AsyncAdmissionLedger>();
    const auto owner = Owner(84, 3, 901);
    const auto scope = AsyncScopeIdentity::World(World(84, 7));
    const auto grant = Grant(
        AllAsyncHostFeatures, scope, owner, 1, 1,
        AsyncHostWorkTokenBaseChargeBytes, 1);
    auto lifetime = std::make_shared<int>(84);

    AsyncRuntimeConfig config;
    config.MaxWorkTokens = 1;
    config.MaxTriggerBindings = 1;
    config.MaxResults = 1;
    config.MaxCompletionQueue = 1;
    config.MaxBudgetBytes = AsyncHostWorkTokenBaseChargeBytes;
    AsyncExecutionRuntime runtime(84'100, config, {}, admission);

    auto bindingRequest = TriggerBinding(lifetime, owner, scope.AsLegacyWorld());
    bindingRequest.World = scope;
    bindingRequest.ExecutionSet = 901;
    bindingRequest.Partition = 4;
    auto binding = runtime.RegisterTriggerBinding(std::move(bindingRequest));
    Require(binding.IsSuccess(), "typed-empty Trigger binding failed");

    auto armRequest = ArmRequest(owner, scope.AsLegacyWorld(), 19);
    armRequest.World = scope;
    armRequest.BudgetBytes = 0;
    armRequest.ExecutionSet = 901;
    armRequest.PlanGeneration = 7;
    armRequest.Partition = 4;
    armRequest.ParentCommand = Node(100, 1).Origin;
    armRequest.Grant = grant;
    auto armed = runtime.ArmTrigger(binding.Value(), std::move(armRequest));
    Require(armed.IsSuccess(), "typed-empty WorkToken did not arm");

    const auto resultType = MakeTypeId("test.async.typed_empty");
    auto reserved = runtime.ReserveCompletion(
        armed.Value().Token, armed.Value().Sequence, resultType, 1, 0);
    auto reservedUsage = admission->Snapshot();
    Require(reserved.IsSuccess() && reservedUsage.size() == 1 &&
                reservedUsage[0].WorkBytes ==
                    AsyncHostWorkTokenBaseChargeBytes &&
                reservedUsage[0].ResultBytes == 0,
            "typed-empty Result did not reserve bounded ResultRecord capacity");
    AsyncResultPayload payload;
    payload.Type = resultType;
    payload.Version = 1;
    Require(runtime.CommitCompletion(
                std::move(reserved).Value(), std::move(payload)).IsSuccess(),
            "typed-empty Result reservation did not Commit");
    const auto drained = runtime.DrainCompletions();
    auto work = runtime.QueryWork(armed.Value().Token);
    const auto drainedUsage = admission->Snapshot();
    Require(
        drained.Completed == 1 && work &&
            work.Value().State == AsyncWorkState::Completed &&
            work.Value().Result.IsValid() && work.Value().ResultBytes == 0 &&
            drainedUsage.size() == 1 && drainedUsage[0].ResultBytes == 0,
        "typed-empty completion did not create a typed ResultRecord");

    auto firstClaim = runtime.ClaimTrigger(
        binding.Value(), Node(100, 2), armed.Value().Sequence);
    Require(firstClaim && firstClaim.Value().second.Result ==
                              work.Value().Result,
            "typed-empty ResultHandle was not published with its Trigger");
    RequireError(
        runtime.BorrowResult(
            work.Value().Result, Owner(84, 4, 901), scope,
            resultType, 1),
        "async.result_owner_mismatch");
    {
        auto borrowed = runtime.BorrowResult(
            work.Value().Result, owner, scope, resultType, 1);
        Require(
            borrowed && borrowed.Value().Type() == resultType &&
                borrowed.Value().Version() == 1 &&
                borrowed.Value().Sequence() == armed.Value().Sequence &&
                borrowed.Value().Bytes().empty(),
            "typed-empty Result borrow lost identity or exposed payload bytes");
    }
    Require(runtime.CommitTrigger(firstClaim.Value().first).IsSuccess(),
            "typed-empty first Trigger claim did not Commit");
    auto secondClaim = runtime.ClaimTrigger(
        binding.Value(), Node(100, 3), armed.Value().Sequence);
    Require(secondClaim &&
                runtime.CommitTrigger(secondClaim.Value().first),
            "typed-empty second Trigger claim did not drain");
    Require(runtime.ReapWork(armed.Value().Token) &&
                runtime.ReleaseTriggerBinding(binding.Value()) &&
                admission->Snapshot().empty(),
            "typed-empty Result lifecycle retained Host state or budget");
}

void TestProgressBudgetsAndCompletionBackpressure() {
    AsyncRuntimeConfig progressConfig;
    progressConfig.MaxWorkTokens = 4;
    progressConfig.MaxCompletionQueue = 2;
    progressConfig.MaxBudgetBytes = AsyncHostWorkTokenBaseChargeBytes + 1;
    progressConfig.StallBudget = 2;
    progressConfig.DeadlineEpochs = 3;
    AsyncExecutionRuntime progress(65, progressConfig);
    auto lifetime = std::make_shared<int>(24);

    auto stalled = progress.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 1, 1));
    Require(stalled && progress.StartWork(stalled.Value()),
            "no-progress WorkToken did not start");
    RequireError(progress.InspectProgress(0), "async.progress_epoch_invalid");
    RequireError(progress.InspectProgress(0), "async.progress_epoch_invalid");
    Require(progress.InspectProgress(1) && progress.InspectProgress(2),
            "bounded no-progress inspection failed");
    auto stalledReport = progress.InspectProgress(3);
    Require(stalledReport &&
                stalledReport.Value().CancelledNoProgress == 1 &&
                progress.QueryWork(stalled.Value()).Value().CancelReason ==
                    AsyncCancelReason::NoProgress,
            "StallBudget did not cancel work without progress");
    Require(progress.PumpRetirement(Owner(), World()).WorkReaped == 1,
            "Host pump did not reap no-progress WorkToken");

    auto deadlineRequest = WorkRequest(
        lifetime, Owner(), World(), 2, 1);
    deadlineRequest.OriginEpoch = 10;
    auto deadline = progress.BeginWork(std::move(deadlineRequest));
    Require(deadline && progress.StartWork(deadline.Value()),
            "deadline WorkToken did not start");
    RequireError(
        progress.InspectProgress(9), "async.progress_epoch_regressed");
    auto deadlineReport = progress.InspectProgress(13);
    Require(deadlineReport &&
                deadlineReport.Value().CancelledDeadline == 1 &&
                progress.QueryWork(deadline.Value()).Value().CancelReason ==
                    AsyncCancelReason::Deadline,
            "Deadline budget did not cancel overdue work");
    Require(progress.PumpRetirement(Owner(), World()).WorkReaped == 1,
            "Host pump did not reap deadline WorkToken");
    const auto progressSnapshot = progress.Snapshot();
    Require(HasDiagnostic(
                progressSnapshot, AsyncDiagnosticKind::NoProgress) &&
                HasDiagnostic(
                    progressSnapshot, AsyncDiagnosticKind::DeadlineExceeded),
            "progress diagnostics did not retain stall and deadline evidence");

    AsyncRuntimeConfig queueConfig;
    queueConfig.MaxWorkTokens = 2;
    queueConfig.MaxCompletionQueue = 1;
    queueConfig.MaxBudgetBytes =
        2 * (AsyncHostWorkTokenBaseChargeBytes + 1);
    AsyncExecutionRuntime queue(66, queueConfig);
    auto first = queue.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 1, 1));
    auto second = queue.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 2, 1));
    Require(first && second && queue.StartWork(first.Value()) &&
                queue.StartWork(second.Value()),
            "completion queue probes did not start");
    Require(queue.SignalCompletion(first.Value(), 1).IsSuccess(),
            "first bounded completion did not enqueue");
    RequireError(
        queue.SignalCompletion(second.Value(), 2),
        "async.completion_queue_backpressure");
    Require(queue.DrainCompletions(1).Completed == 1 &&
                queue.SignalCompletion(second.Value(), 2) &&
                queue.DrainCompletions(1).Completed == 1,
            "completion queue did not recover after one bounded drain");
    Require(queue.PumpRetirement(Owner(), World()).WorkReaped == 2 &&
                HasDiagnostic(
                    queue.Snapshot(), AsyncDiagnosticKind::Backpressure),
            "completion backpressure cleanup or diagnostic failed");

    auto payloadWork = queue.BeginWork(
        WorkRequest(lifetime, Owner(), World(), 3, 1));
    Require(payloadWork && queue.StartWork(payloadWork.Value()),
            "result budget probe did not start");
    RequireError(
        queue.ReserveCompletion(
            payloadWork.Value(), 3,
            MakeTypeId("test.async.oversized_result"), 1,
            AsyncHostSingleResultLimitBytes + 1),
        "async.result_size_limit_exceeded");
    Require(queue.QueryWork(payloadWork.Value()).Value().State ==
                AsyncWorkState::Running &&
                queue.SignalCompletion(payloadWork.Value(), 3) &&
                queue.DrainCompletions(1).Completed == 1 &&
                queue.PumpRetirement(Owner(), World()).WorkReaped == 1,
            "result budget rejection consumed or stranded its WorkToken");
}

void TestMultiWorldAndGenerationQuiesceIsolation() {
    AsyncExecutionRuntime runtime(67);
    auto lifetime = std::make_shared<int>(25);
    const auto oldOwner = Owner();
    const auto newOwner = Owner(1, 1, 2);
    auto oldWorldOne = runtime.BeginWork(
        WorkRequest(lifetime, oldOwner, World(), 1));
    auto oldWorldTwo = runtime.BeginWork(
        WorkRequest(lifetime, oldOwner, World(2, 1), 2));
    auto newWorldOne = runtime.BeginWork(
        WorkRequest(lifetime, newOwner, World(), 3));
    Require(oldWorldOne && oldWorldTwo && newWorldOne &&
                runtime.StartWork(oldWorldOne.Value()) &&
                runtime.StartWork(oldWorldTwo.Value()) &&
                runtime.StartWork(newWorldOne.Value()),
            "multi-World generation probes did not start");

    auto scoped = runtime.BeginQuiesce(
        oldOwner, World(), AsyncCancelReason::WorldDestroy);
    Require(scoped && scoped.Value().CancelledWork == 1 &&
                !runtime.QueryWork(oldWorldOne.Value()).IsSuccess() &&
                runtime.QueryWork(oldWorldTwo.Value()).Value().State ==
                    AsyncWorkState::Running &&
                runtime.QueryWork(newWorldOne.Value()).Value().State ==
                    AsyncWorkState::Running,
            "World-scoped quiesce crossed owner or World identity");
    auto ownerWide = runtime.BeginQuiesce(
        oldOwner, {}, AsyncCancelReason::Quiesce);
    Require(ownerWide && ownerWide.Value().CancelledWork == 1 &&
                !runtime.QueryWork(oldWorldTwo.Value()).IsSuccess() &&
                runtime.QueryWork(newWorldOne.Value()).Value().State ==
                    AsyncWorkState::Running,
            "owner-wide quiesce crossed module generation identity");
    Require(runtime.CancelWork(
                newWorldOne.Value(), AsyncCancelReason::Stop) &&
                runtime.PumpRetirement(newOwner, World()).WorkReaped == 1,
            "multi-World generation cleanup failed");
}

void TestTenThousandEpochActivationRun() {
    constexpr std::uint64_t EpochCount = 10'000;
    AsyncExecutionRuntime runtime(68);
    auto lifetime = std::make_shared<int>(26);
    auto binding = runtime.RegisterTriggerBinding(TriggerBinding(lifetime));
    Require(binding.IsSuccess(), "long-run Trigger did not register");
    for (std::uint64_t epoch = 1; epoch <= EpochCount; ++epoch) {
        auto armed = runtime.ArmTrigger(
            binding.Value(), ArmRequest(Owner(), World(), epoch));
        Require(armed && armed.Value().Sequence == epoch,
                "long-run Trigger sequence drifted");
        Require(runtime.SignalCompletion(
                    armed.Value().Token, armed.Value().Sequence)
                    .IsSuccess(),
                "long-run completion was rejected");
        auto progress = runtime.InspectProgress(epoch);
        Require(progress && progress.Value().CompletionDrain.Completed == 1,
                "long-run completion did not drain at one Epoch boundary");
        Require(runtime.ConsumeTrigger(binding.Value(), Node(100, 2),
                                       armed.Value().Sequence) &&
                    runtime.ConsumeTrigger(binding.Value(), Node(100, 3),
                                           armed.Value().Sequence) &&
                    runtime.PumpRetirement(Owner(), World(),
                                           static_cast<std::size_t>(-1), false)
                            .WorkReaped == 1,
                "long-run Trigger activation did not consume and reap");
    }
    Require(runtime.QueryTrigger(binding.Value()).Value().State ==
                    AsyncTriggerState::Idle &&
                runtime.ReleaseTriggerBinding(binding.Value()) &&
                !runtime.HasRetirementBlocker(Owner(), World()),
            "10,000-Epoch run left Trigger or retirement state behind");
}

void TestIdentityExhaustion() {
    constexpr auto max32 = std::numeric_limits<std::uint32_t>::max();
    constexpr auto max64 = std::numeric_limits<std::uint64_t>::max();
    auto lifetime = std::make_shared<int>(1);
    AsyncRuntimeConfig config;
    config.MaxWorkTokens = config.MaxTriggerBindings = config.MaxResults = config.MaxLocalStates = 1;
    AsyncExecutionRuntime runtime(918, config);
    identity_test::Access::Seed(runtime, max32 - 1, 1);
    AsyncWorkToken oldWork;
    AsyncResultHandle oldResult;
    AsyncTriggerBindingHandle oldTrigger;
    AsyncLocalStateHandle oldLocal;
    const LogicalCommandId command{200, 1, 1};
    for (auto generation : {max32 - 1, max32}) {
        auto binding = runtime.RegisterTriggerBinding(TriggerBinding(lifetime));
        auto local = runtime.BindLocalState({Owner(), World(), command,
            MakeTypeId("test.identity.local"), 0, 0, lifetime});
        Require(binding && local && binding.Value().Generation == generation &&
                    local.Value().Generation == generation, "slot generation boundary was not issued");
        auto armed = runtime.ArmTrigger(binding.Value(), ArmRequest());
        Require(armed && armed.Value().Token.Generation == generation, "Work generation boundary failed");
        AsyncResultPayload payload;
        payload.Type = MakeTypeId("test.identity.result"); payload.Version = 1;
        Require(runtime.SignalCompletion(armed.Value().Token, armed.Value().Sequence, payload).IsSuccess(),
                "identity completion failed");
        runtime.DrainCompletions();
        auto work = runtime.QueryWork(armed.Value().Token);
        Require(work && work.Value().Result.Generation == generation, "Result generation boundary failed");
        {
            auto borrow = runtime.BorrowResult(work.Value().Result, Owner(), World(), payload.Type, 1);
            Require(borrow.IsSuccess(), "last-generation borrow failed");
            for (auto target : {Node(100, 2), Node(100, 3)}) {
                auto claim = runtime.ClaimTrigger(binding.Value(), target, armed.Value().Sequence);
                Require(claim && runtime.CommitTrigger(claim.Value().first), "last-generation target failed");
            }
            Require(!runtime.ReapWork(armed.Value().Token), "live borrow was reaped at identity boundary");
        }
        Require(runtime.ReapWork(armed.Value().Token) && runtime.ReleaseTriggerBinding(binding.Value()) &&
                    runtime.ReleaseLocalState(local.Value()), "identity boundary did not refund/release");
        oldWork = armed.Value().Token; oldResult = work.Value().Result;
        oldTrigger = binding.Value(); oldLocal = local.Value();
        Require(!runtime.QueryWork(oldWork) && !runtime.BorrowResult(oldResult, Owner(), World(), payload.Type, 1) &&
                    !runtime.ReleaseTriggerBinding(oldTrigger) && !runtime.ReleaseLocalState(oldLocal),
                "retired identity remained usable");
    }
    for (int attempt = 0; attempt != 2; ++attempt) {
        RequireError(runtime.BeginWork(WorkRequest(lifetime)), "async.work_capacity_exhausted");
        RequireError(runtime.RegisterTriggerBinding(TriggerBinding(lifetime)), "async.trigger_capacity_exhausted");
        Require(!runtime.BindLocalState({Owner(), World(), command, MakeTypeId("test.identity.local"), 0, 0, lifetime}),
                "burned LocalState slot revived");
    }
    Require(runtime.Snapshot().BudgetBytes == 0, "burned slots leaked budget");

    AsyncExecutionRuntime sequences(919, config);
    auto binding = sequences.RegisterTriggerBinding(TriggerBinding(lifetime));
    auto local = sequences.BindLocalState({Owner(), World(), command, MakeTypeId("test.identity.local"), 0, 0, lifetime});
    Require(binding && local, "sequence fixture failed");
    identity_test::Access::Seed(sequences, 1, max64 - 1);
    for (auto expected : {max64 - 1, max64}) {
        auto observed = sequences.ObserveLocalState(local.Value(), Owner(), World(), command);
        auto claim = sequences.ClaimLocalState(local.Value(), Owner(), World(), command, observed.Value().StateRevision);
        Require(claim && claim.Value().ClaimRevision == expected && sequences.CommitLocalState(claim.Value(), expected),
                "last local claim failed");
        Require(!sequences.CommitLocalState(claim.Value(), 0), "old local claim revived");
    }
    auto observed = sequences.ObserveLocalState(local.Value(), Owner(), World(), command);
    RequireError(sequences.ClaimLocalState(local.Value(), Owner(), World(), command, observed.Value().StateRevision),
                 "async.local_claim_exhausted");
    for (auto expected : {max64 - 1, max64}) {
        auto armed = sequences.ArmTrigger(binding.Value(), ArmRequest());
        Require(armed && armed.Value().Sequence == expected, "last sequence failed");
        auto reservation = sequences.ReserveCompletion(armed.Value().Token, expected, 0, 0, 0);
        Require(reservation && sequences.CommitCompletion(std::move(reservation).Value(), {}), "last completion id failed");
        sequences.DrainCompletions();
        // The first activation uses the final two claim identities. Later work
        // is cleaned by quiesce even though no new claim identity can be issued.
        if (expected == max64 - 1) {
            for (auto target : {Node(100, 2), Node(100, 3)}) {
                auto claim = sequences.ClaimTrigger(binding.Value(), target, expected);
                Require(claim && sequences.CommitTrigger(claim.Value().first), "last trigger claim failed");
                Require(!sequences.CommitTrigger(claim.Value().first), "old trigger claim revived");
            }
            Require(sequences.ReapWork(armed.Value().Token).IsSuccess(), "last sequence did not reap");
        } else {
            RequireError(sequences.ClaimTrigger(binding.Value(), Node(100, 2), expected), "async.trigger_claim_exhausted");
        }
    }
    auto quiesce = sequences.PrepareQuiesce(Owner(), World());
    Require(quiesce && sequences.CommitQuiesce(quiesce.Value()), "exhaustion prevented cleanup");
    sequences.PumpRetirement(Owner(), World());

    AsyncExecutionRuntime sequenceOnly(922, config);
    auto single = TriggerBinding(lifetime); single.Targets.resize(1);
    auto singleBinding = sequenceOnly.RegisterTriggerBinding(std::move(single));
    Require(singleBinding.IsSuccess(), "single target sequence fixture failed");
    identity_test::Access::Seed(sequenceOnly, 1, max64 - 1);
    for (auto expected : {max64 - 1, max64}) {
        auto armed = sequenceOnly.ArmTrigger(singleBinding.Value(), ArmRequest());
        Require(armed && armed.Value().Sequence == expected &&
                    sequenceOnly.SignalCompletion(armed.Value().Token, expected), "sequence edge failed");
        sequenceOnly.DrainCompletions();
        auto claim = sequenceOnly.ClaimTrigger(singleBinding.Value(), Node(100, 2), expected);
        Require(claim && sequenceOnly.CommitTrigger(claim.Value().first) &&
                    sequenceOnly.ReapWork(armed.Value().Token), "sequence edge did not finish");
    }
    for (int i = 0; i != 2; ++i)
        RequireError(sequenceOnly.ArmTrigger(singleBinding.Value(), ArmRequest()), "async.trigger_sequence_exhausted");
    Require(sequenceOnly.ReleaseTriggerBinding(singleBinding.Value()).IsSuccess(), "sequence exhausted binding did not release");

    AsyncExecutionRuntime completion(920, config);
    auto active = completion.BeginWork(WorkRequest(lifetime));
    Require(active && completion.StartWork(active.Value()), "completion identity fixture failed");
    identity_test::Access::Seed(completion, max32, max64);
    auto last = completion.ReserveCompletion(active.Value(), 1, 0, 0, 0);
    Require(last && completion.AbortCompletion(std::move(last).Value()), "last completion abort failed");
    for (int i = 0; i != 2; ++i)
        RequireError(completion.ReserveCompletion(active.Value(), 1, 0, 0, 0), "async.completion_identity_exhausted");
    Require(completion.CancelWork(active.Value(), AsyncCancelReason::Stop) && completion.ReapWork(active.Value()),
            "exhausted completion prevented cancel/refund");
    for (int i = 0; i != 2; ++i) {
        auto q = completion.PrepareQuiesce(Owner(), World());
        Require(q && completion.AbortQuiesce(q.Value()), "last quiesce identity failed");
    }
    RequireError(completion.PrepareQuiesce(Owner(), World()), "async.quiesce_identity_exhausted");

    AsyncTaskGroupRuntimeConfig groups; groups.MaxGroups = 1;
    AsyncTaskGroupRuntime arena(921, groups);
    identity_test::Access::Seed(arena, max32 - 1);
    for (auto generation : {max32 - 1, max32}) {
        auto group = arena.BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group && group.Value().Generation == generation && arena.Join(group.Value()) && arena.ReleaseTaskGroup(group.Value()),
                "last TaskGroup generation did not release");
        Require(!arena.Query(group.Value()), "old TaskGroup handle revived");
    }
    for (int i = 0; i != 2; ++i)
        RequireError(arena.BeginTaskGroup(TaskGroupRequest(lifetime)), "async.task_group_capacity_exhausted");
    identity_test::Access::Seed(arena, max32);
    for (int i = 0; i != 2; ++i) {
        auto q = arena.PrepareQuiesce(Owner(), World());
        Require(q && arena.AbortQuiesce(q.Value()), "last group quiesce identity failed");
    }
    RequireError(arena.PrepareQuiesce(Owner(), World()), "async.quiesce_identity_exhausted");
}

void TestHostLifecycleOwnsFinalShutdown() {
    const auto before = WaitForRetainedHostIdle();
    Require(before.LiveRuntimes == 0 && before.Reserved == 0 &&
                before.Resident == 0 && before.BackgroundWorkers == 1 &&
                !before.OneTbbFinalized,
            "Host shutdown precondition retained live ownership");
    std::string wrongThreadError;
    std::thread wrongThread([&] {
        const auto rejected = AsyncTaskGroupRuntime::ShutdownHostLifecycle();
        if (!rejected)
            wrongThreadError = rejected.GetError().Code();
    });
    wrongThread.join();
    const auto afterWrongThread =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    Require(wrongThreadError == "async.host_shutdown_wrong_thread" &&
                !afterWrongThread.HostStopping &&
                afterWrongThread.BackgroundWorkers == 1,
            "off-thread Host shutdown changed lifecycle admission");

    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    std::atomic<bool> returned{false};
    auto lifetime = std::make_shared<int>(94);
    std::weak_ptr<int> lifetimeProbe = lifetime;
    {
        AsyncTaskGroupRuntimeConfig config;
        config.WorkerConcurrency = 1;
        config.MaxJoinNanoseconds = 1'000'000;
        auto runtime = std::make_unique<AsyncTaskGroupRuntime>(91'001, config);
        auto group = runtime->BeginTaskGroup(TaskGroupRequest(lifetime));
        Require(group.IsSuccess(),
                "Host shutdown blocker TaskGroup did not begin");
        AsyncTaskRequest task;
        task.Instance = std::make_shared<NonCooperativeTask>(
            NonCooperativeTask{&started, &release, &returned});
        task.Invoke = &RunNonCooperativeTask;
        Require(runtime->Submit(group.Value(), std::move(task)).IsSuccess(),
                "Host shutdown blocker Task did not submit");
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (!started.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        Require(started.load(std::memory_order_acquire),
                "Host shutdown blocker Task did not start");
    }
    lifetime.reset();
    const auto blocked = AsyncTaskGroupRuntime::ShutdownHostLifecycle();
    const auto blockedSnapshot =
        AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    RequireError(blocked, "async.retirement_blocked");
    Require(
        blockedSnapshot.BackgroundWorkers == 0 &&
            !blockedSnapshot.ServiceJoinInProgress &&
            blockedSnapshot.RetirementBlockers != 0 &&
            !blockedSnapshot.OneTbbFinalized && !lifetimeProbe.expired(),
        "blocked Host shutdown did not join service and preserve CodeLifetime");

    release.store(true, std::memory_order_release);
    const auto returnDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!returned.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < returnDeadline) {
        std::this_thread::yield();
    }
    Require(returned.load(std::memory_order_acquire),
            "Host shutdown blocker did not return after release");
    const auto shutdown = AsyncTaskGroupRuntime::ShutdownHostLifecycle();
    std::atomic<std::size_t> shutdownSuccesses{0};
    std::array<std::string, 2> shutdownErrors;
    std::array<std::thread, 2> shutdownThreads;
    for (std::size_t index = 0; index < shutdownThreads.size(); ++index) {
        shutdownThreads[index] = std::thread([&, index] {
            const auto result = AsyncTaskGroupRuntime::ShutdownHostLifecycle();
            if (result) {
                shutdownSuccesses.fetch_add(1, std::memory_order_relaxed);
            } else {
                shutdownErrors[index] = result.GetError().Code();
            }
        });
    }
    for (auto &thread : shutdownThreads)
        thread.join();
    const auto after = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
    const bool closed =
        shutdown.IsSuccess() &&
        shutdownSuccesses.load(std::memory_order_acquire) == 2 &&
        shutdownErrors[0].empty() && shutdownErrors[1].empty() &&
        after.LiveRuntimes == 0 && after.Reserved == 0 && after.Resident == 0 &&
        after.BackgroundWorkers == 0 && !after.ServiceJoinInProgress &&
        !after.FinalizeInProgress &&
        after.FinalizeSuccesses == before.FinalizeSuccesses + 1 &&
        after.OneTbbFinalized && lifetimeProbe.expired();
    Require(
        closed,
        "Host shutdown did not stop, reap, join, and finalize exactly once: "
        "successes=" +
            std::to_string(shutdownSuccesses.load(std::memory_order_acquire)) +
            ", error0=" + shutdownErrors[0] + ", error1=" + shutdownErrors[1] +
            ", live=" + std::to_string(after.LiveRuntimes) +
            ", reserved=" + std::to_string(after.Reserved) +
            ", resident=" + std::to_string(after.Resident) +
            ", workers=" + std::to_string(after.BackgroundWorkers) +
            ", join=" + std::to_string(after.ServiceJoinInProgress) +
            ", finalize=" + std::to_string(after.FinalizeInProgress) +
            ", successes_after=" + std::to_string(after.FinalizeSuccesses) +
            ", successes_before=" + std::to_string(before.FinalizeSuccesses) +
            ", finalized=" + std::to_string(after.OneTbbFinalized) +
            ", lifetime=" + std::to_string(!lifetimeProbe.expired()));
}

} // namespace

int RunRetainedStaticFallbackProcess() {
    std::string error;
    std::thread creator([&] {
        try {
            AsyncTaskGroupRuntime runtime(91'002);
            const auto snapshot =
                AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot();
            Require(snapshot.BackgroundWorkers == 1,
                    "background lifecycle thread did not start retained service");
        } catch (const std::exception& exception) {
            error = exception.what();
        }
    });
    creator.join();
    Require(error.empty(), error);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "--join-deadline") {
        try { TestTaskGroupDeadline(argv[2], argv[3]); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
#if defined(__unix__) || defined(__APPLE__)
    if (argc == 3 && std::string_view(argv[1]) == "--extension-short-record") {
        try { TestExtensionQueryShortRecord(argv[2]); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
#endif
    if (argc == 3 && std::string_view(argv[1]) == "--structured-join-lifecycle") {
        try { TestStructuredJoinLifecycle(argv[2]); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--legacy-lane-wakeup") {
        try { TestLegacyLaneWakeUsesHostLimit(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--source-callback-retirement") {
        try { Executor executor; TestCompiledCSourceMinimumGrant(executor); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--e07-completion-unwind") {
        try { TestE07CompletionPreparationUnwind(); return 0; }
        catch (const std::exception& error) { async_stop_allocation_probe::Reject = false; std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--result-budget-lifetime") {
        try { TestResultBudgetFollowsByteDestruction(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--result-direct-release") {
        try { TestResultBorrowDirectTriggerRelease(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--e07-runtime-boundary") {
        try { TestE07RuntimeErrorBoundary(argv[2]); return 0; }
        catch (const std::exception& error) { async_stop_allocation_probe::Reject = false; std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--e07-validation-noalloc") {
        try { TestE07ValidationWithoutAllocation(argv[2]); return 0; }
        catch (const std::exception& error) { async_stop_allocation_probe::Reject = false; std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--e06-local-owner") {
        try { TestLocalStateOwnerAndClaimCleanup(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--trigger-register-owner-return") {
        try { TestTriggerRegistrationOwnerReturn(std::string_view(argv[2]) == "0" ? 0 : 1); return 0; }
        catch (const std::exception& error) { async_stop_allocation_probe::RejectAfter = -1; std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--result-review") {
        try {
            const std::string_view path = argv[2];
            if (path == "commit") TestResultAcceptCommitFailurePreservesBorrow();
            else if (path == "work") TestResultSelectedWorkScope();
            else if (path == "identity") TestResultInheritedPublicationIdentity();
            else TestResultSelectedOccurrence(path);
            return 0;
        } catch (const std::exception& error) {
            async_stop_allocation_probe::BeforeAllocation = nullptr;
            std::cerr << error.what() << '\n'; return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--task-retention-release") {
        try { TestTaskRetentionReleaseAdmission(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--task-actual-frame") {
        try { if (std::string_view(argv[2]) == "command") TestCommandActualFrame(); else TestTaskActualFrame(argv[2]); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--task-rejected-instance-code") {
        try { TestTaskRejectedInstanceRetainsCode(argv[2]); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 4 && std::string_view(argv[1]) == "--work-completion-owner") {
        try { TestTriggerCompletionReservationOwner(argv[2], std::string_view(argv[3]) == "abort"); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--prepared-completion-abort") {
        try { TestPreparedQuiesceCompletionAbort(argv[2]); return 0; }
        catch (const std::exception& error) { async_stop_allocation_probe::RejectAfter = -1; std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--bind-v2-environment") {
        try { TestBindV2Environment(); return 0; }
        catch (const std::exception& error) { async_stop_allocation_probe::Reject=false; std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--command-cleanup-window-fault") {
        try { TestCommandCleanupClosesHostRequests(std::string_view(argv[2]) == "strict"
            ? ExecutionMode::StrictStable : ExecutionMode::Parallel, true); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--base-bind-window") {
        try { TestBaseCommandHostDoesNotRevive(ExecutionMode::Parallel, true); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--base-command-window") {
        try { TestBaseCommandHostDoesNotRevive(std::string_view(argv[2]) == "strict"
            ? ExecutionMode::StrictStable : ExecutionMode::Parallel); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--command-cleanup-window") {
        try { TestCommandCleanupClosesHostRequests(std::string_view(argv[2]) == "strict"
            ? ExecutionMode::StrictStable : ExecutionMode::Parallel); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--bounded-retirement-observation") {
        try { Executor executor; TestSharedWorkerArenaRetiresEveryPartition(executor);
            TestBoundedRetirementForNonCooperativeTask(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--static-shutdown-prepare-capacity") {
        try { TestStaticShutdownPrepareFailureAtCapacity(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--runtime-stop-abort-diagnostics") {
        try { Executor executor; for (unsigned i = 0; i != 8; ++i) TestRuntimeStopAfterFailedAbort(executor); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--runtime-stop-coordinator-handoff") {
        try { Executor executor; TestRuntimeStopCoordinatorHandoff(executor);
            TestWorldShutdownAfterFailedAbort(); TestStaticShutdownAfterFailedAbort();
            TestRuntimeStopAfterFailedAbort(executor); TestShutdownAtQuiescenceCapacity();
            TestStaticShutdownPrepareFailureAtCapacity(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--runtime-stop-quiesce-retry") {
        try { Executor executor; TestRuntimeStopRetainsAsyncQuiesce(executor); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--quiesce-preparation-allocation") {
        try { Executor executor; TestQuiescePreparationDiagnosticAllocationFailure(executor); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--world-quiesce-preparation-allocation") {
        try { TestWorldQuiescePreparationAllocationFailure(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--scheduler-retirement-allocation") {
        try {
            Executor executor;
            TestSchedulerRetirementAllocationFailure(executor);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "Scheduler retirement allocation test failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--structured-c-private") {
        try { Executor executor({.WorkerConcurrency = 1}); TestCStructuredPrivate(executor); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--task-group-facility") {
        try {
            Executor executor({.WorkerConcurrency = 1});
            const auto route = std::string_view(argv[2]);
            Require(route == "arena" || route == "admission", "Unknown TaskGroup facility owner.");
            if (route == "arena") async_task_group_runtime_test::SetMutexAcquireHook(&ObserveTaskGroupMutex);
            else async_admission_ledger_test::SetMutexAcquireHook(&ObserveTaskGroupMutex);
            TestCStructuredPrivate(executor, route);
            async_task_group_runtime_test::SetMutexAcquireHook(nullptr);
            async_admission_ledger_test::SetMutexAcquireHook(nullptr);
            return 42;
        } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--owned-task-payload") {
        try { TestOwnedTaskPayloadAccounting(); TestOwnedProviderReusePhysicalExit(); TestOwnedTaskDescendantExit(); TestOwnedPayloadReclaimReleaseRace(); TestOwnedTaskJoinObligation(); TestOwnedPayloadDropRetirement(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--admission-ledger") {
        try {
            TestAsyncAdmissionLedgerFailuresAreStateFree();
            TestAdmissionReservationReentry();
            TestSeparateExecutionPermitAccounting();
            TestSharedExecutionPermitScheduling();
            TestExecutionPermitWakeRaces();
            TestTaskGroupHelpingAndCycleDetection();
            TestUnifiedInvokeLane();
            TestDeferredCommandFinish();
            TestNamedCommandJoinDoesNotHelp();
            return 0;
        } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--reservation-reentry") {
        try { TestAdmissionReservationReentry(); return 0; }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--task-pin-retirement") {
        try {
            TestTaskInstanceDestructionKeepsCodePin(true);
            TestTaskInstanceDestructionKeepsCodePin();
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--execution-trace") {
        try {
            auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
            Require(made.IsSuccess(), "trace ledger create failed");
            auto ledger = std::move(made).Value();
            Executor executor;
            Require(executor.ConfigureCompiledDiagnostics(*ledger).IsSuccess(), "async trace graph setup failed");
            for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                Require(executor.StartExecutionTrace(*ledger, 1024).IsSuccess(), "async trace start failed");
                TestStaticTriggerCompilationAndEpochGating(executor, mode);
                executor.StopExecutionTrace();
                const auto read = executor.ReadExecutionTrace();
                Require(read.IsSuccess() && read.Value()->Complete && read.Value()->Graphs.size() == 1,
                    "cross-Epoch trace incomplete or graph lost on retirement");
                const auto& graph = *read.Value()->Graphs.front().Value;
                Require(graph.Triggers.size() == 1 && graph.Triggers[0].Targets.size() == 2,
                    "static Trigger target policy missing");
                unsigned arms = 0, terminals = 0, claims = 0, commits = 0, resets = 0, observations = 0, waits = 0;
                bool laterEpoch = false;
                for (const auto& event : read.Value()->Records) {
                    waits += event.Kind == ExecutionTraceKind::Waiting;
                    if (!event.HasTrigger) continue;
                    Require(event.Trigger.Binding == graph.Triggers[0].Binding &&
                        event.Trigger.Owner == graph.Triggers[0].Owner && event.Trigger.World == graph.Triggers[0].Scope,
                        "runtime Trigger evidence linked to wrong static binding");
                    if (event.Trigger.Sequence != 0) Require(event.Trigger.OriginEpoch != 0 && event.Trigger.Work.IsValid(),
                        "Trigger occurrence work/origin identity missing");
                    if (event.Kind == ExecutionTraceKind::TriggerObservation) {
                        ++observations;
                        laterEpoch |= event.Trigger.Sequence != 0 && event.Epoch > event.Trigger.OriginEpoch;
                    } else Require(!event.HasEpoch && !event.HasNode, "runtime transition invented observation Epoch/node");
                    arms += event.Kind == ExecutionTraceKind::TriggerArmed;
                    terminals += event.Kind == ExecutionTraceKind::TriggerTerminal;
                    claims += event.Kind == ExecutionTraceKind::TriggerClaim;
                    commits += event.Kind == ExecutionTraceKind::TriggerCommit;
                    resets += event.Kind == ExecutionTraceKind::TriggerReset;
                }
                Require(arms == 2 && terminals == 2 && claims == 4 && commits == 4 && resets == 2 &&
                    observations > 0 && waits > 0 && laterEpoch,
                    "actual Trigger transitions/query observations/cross-Epoch waits not represented");
                if (argc == 3) {
                    HostDiagnosticSnapshot host;
                    host.Scheduler.CompiledCaptureEnabled = true;
                    host.Scheduler.TraceAvailability = GraphDiagnosticAvailability::Available;
                    host.Scheduler.TraceReason = "available";
                    host.Scheduler.Trace = read.Value();
                    auto json = FormatHostDiagnosticSnapshotJson(host);
                    Require(json.IsSuccess(), "async Host JSON formatting failed");
                    std::ofstream file(std::string(argv[2]) + (mode == ExecutionMode::Parallel ? "-parallel.json" : "-strict.json"));
                    file << json.Value();
                    Require(static_cast<bool>(file), "async Host JSON write failed");
                }
            }
            auto fixture = MakeAsyncPlanFixture();
            auto unit = BuildAsyncUnit(fixture);
            Require(unit.IsSuccess(), "cut-window unit failed");
            auto plan = BuildAsyncPlan(unit.Value());
            Require(plan.IsSuccess(), "cut-window plan failed");
            auto parts = RuntimePlanPartitioner::Build(*plan.Value());
            Require(parts.IsSuccess(), "cut-window partition failed");
            auto compiled = executor.Compile(parts.Value().front());
            Require(compiled.IsSuccess(), "cut-window compile failed");
            ActiveExecutionSet execution;
            execution.PlanGeneration = 7; execution.Partitions.push_back(compiled.Value());
            Require(executor.PrepareExecutionOrder(execution).IsSuccess() &&
                executor.StartExecutionTrace(*ledger, 128).IsSuccess(), "cut-window setup failed");
            Require(executor.Execute(execution, {}).Executed == 1, "cut-window Producer failed");
            executor.StopExecutionTrace();
            auto stopped = executor.ReadExecutionTrace();
            Require(stopped.IsSuccess() && stopped.Value()->WindowComplete && !stopped.Value()->OccurrencesComplete &&
                !stopped.Value()->Complete && stopped.Value()->Occurrences.size() == 1 &&
                stopped.Value()->Occurrences.front().ArmObserved && !stopped.Value()->Occurrences.front().TerminalObserved,
                "between-Epoch stop falsely completed a running external occurrence");
            Require(fixture.Probe->Completion->Signal().IsSuccess(), "cut-window completion failed");
            auto late = executor.ReadExecutionTrace();
            Require(late.IsSuccess() && late.Value()->Records.size() == stopped.Value()->Records.size() && !late.Value()->Complete,
                "late completion rewrote closed evidence");
            Require(executor.StartExecutionTrace(*ledger, 128).IsSuccess(), "continuation window failed");
            Require(executor.Execute(execution, {}).Executed == 2, "continuation targets failed");
            executor.StopExecutionTrace();
            auto continuation = executor.ReadExecutionTrace();
            Require(continuation.IsSuccess() && continuation.Value()->Window != stopped.Value()->Window &&
                continuation.Value()->WindowComplete && !continuation.Value()->OccurrencesComplete &&
                continuation.Value()->Occurrences.size() == 1 && continuation.Value()->Occurrences.front().StartCoverage == TraceStartCoverage::Unknown &&
                !continuation.Value()->Occurrences.front().ArmObserved,
                "new window fabricated an Arm for an old occurrence");
            static_cast<void>(execution.PumpAsyncRetirement());
            return 0;
        } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--path-baseline") {
        try {
            Executor executor;
            TestTriggerPathBaseline(executor);
            TestStaticTriggerCompilationAndEpochGating(executor);
            return 0;
        } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--partition-scan-reference") {
        try {
            const auto actual = PartitionScanReference();
            if (argc == 2) std::cout << actual;
            else {
                std::ifstream input(argv[2]);
                Require(input.is_open(), "partition reference file missing");
                const std::string expected{std::istreambuf_iterator<char>(input), {}};
                Require(actual == expected, "partition semantic output differs from pre-change reference");
            }
            return 0;
        } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--task-parallelism") {
        try {
            TestBoundedGroupDispatchers();
            TestNestedHelpingShellBound();
            TestPhysicalShellLastOwner();
            TestCleanupPhysicalReservation();
            TestTaskSubmissionFailuresAreStateFree();
            Executor executor;
            TestTaskGroupParallelismAndFinish(executor);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "TaskGroup parallelism test failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--strict-execution") {
        try {
            Executor executor;
            TestTaskGroupParallelismAndFinish(executor, ExecutionMode::StrictStable,
                [](Executor& owner, ActiveExecutionSet& execution) {
                    execution.Mode = ExecutionMode::StrictStable;
                    Require(owner.PrepareExecutionOrder(execution).IsSuccess(), "strict TaskGroup order failed");
                });
            TestCAbiTaskGroupRoundTrip(executor, ExecutionMode::StrictStable);
            TestCAbiCompletionCrossesCallbackAndEpoch(executor, ExecutionMode::StrictStable);
            TestStaticTriggerCompilationAndEpochGating(executor, ExecutionMode::StrictStable);
            TestTriggerScopeDefersActivation(executor, ExecutionMode::StrictStable);
            TestStrictTriggerObservation(executor);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "Strict async test failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--failure-diagnostics") {
        try {
            Executor executor;
            TestFixedExecutionStopReasons(executor);
            TestCallbackLedgerReservationPrecedesInvocation(executor);
            TestActiveExecutionSetConcurrentExecuteFailsClosed(executor);
            TestSharedPartitionExecutionIdentityClaim(executor);
            TestHostFailurePagination();
            TestSchedulerFixedFailureReachesHost(executor);
            std::cout << "Host failure diagnostic tests passed.\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << "Host failure diagnostic tests failed: " << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 &&
        std::string_view(argv[1]) == "--retained-static-fallback") {
        try {
            return RunRetainedStaticFallbackProcess();
        } catch (const std::exception& exception) {
            std::cerr << exception.what() << '\n';
            return 1;
        }
    }
    try {
        TestRetainedArenaHostPolicyConfiguration();
        TestIdentityExhaustion();
        TestImmutableGrantFingerprintAndPlanValidation();
        TestExecutorShutdownOwnsRetainedArena();
        TestExecutorDefersFinalizeUntilCompiledGraphRelease();
        TestMultipleExecutorsShareRetainedFinalizerOwner();
        TestConcurrentExecutorsCreateSubmitAndDestroy();
        TestRetainedArenaProviderBudgetAndConfigurationBoundary();
        TestRetainedWorkerArenaEventuallyReaps();
        TestRetainedArenaConfiguredCapacityAndRecovery();
        TestRetainedArenaConcurrentReservationAndRecovery();
        TestRetainedArenaReapDoesNotWaitBehindBlockedCallback();
        TestRetainedPolicyResumePhysicalOwnerReference();
        TestRetainedArenaServicePolicyDisableAndResume();
        TestRetainedArenaPumpReserveRace();
        TestCAbiValidationMatrix();
        TestCallbackHostTablesDoNotReviveOnContextReuse();
        TestResourceAndModuleLoadCallbackWindows();
        TestPrivateTaskHelpingCannotUseParentResourceWindow();
        TestExecutorCallbackReentry();
        TestTaskSubmissionFailuresAreStateFree();
        TestTaskGroupStopPathsDoNotAllocate();
        TestCallbackOperationLedgerFailuresAreStateFree();
        for (const auto path : {"join", "retirement", "shutdown"})
            for (const auto budget : {"normal", "signed", "unsigned"}) TestTaskGroupDeadline(path, budget);
        TestTaskGroupDeadline("cap", "unsigned");
        {
            Executor executor;
            TestCallbackLedgerReservationPrecedesInvocation(executor);
            TestFailedArmDoesNotConsumeSequenceOrRevision();
            TestWorkStateAndGeneration();
            TestRetiredWorkTombstonesAreBounded();
            TestTriggerResultAndCancellation();
            TestResultBorrowAllocationFailures();
            TestResultBudgetFollowsByteDestruction();
            TestResultBorrowDirectTriggerRelease();
            TestLocalStateClaimAndBudget();
            TestCStructuredPrivate(executor);
            TestCAbiTaskGroupWithoutTrigger(executor);
            TestPartitionGrantOwnershipIndex(executor);
            TestAccessOriginExpansionIndex(executor);
            TestCAbiLocalStateRoundTrip(executor);
            TestCAbiCallbackClaimCleanup(executor);
            TestCAbiTaskGroupRoundTrip(executor);
            TestCompiledCSourceMinimumGrant(executor);
            TestCAbiCompletionCrossesCallbackAndEpoch(executor);
            TestStaticCAbiAsyncEndToEndAndScopeIsolation(executor);
            TestCAbiCompletionFailureAndLateIsolation(executor);
            TestStaticTriggerCompilationAndEpochGating(executor);
            TestStaticTriggerValidation(executor);
            TestSelectedTriggerOccurrence(executor);
            TestTriggerPathBaseline(executor);
            TestQuiesceTransactionParticipantRollback(executor);
            TestQuiescePreparationDiagnosticAllocationFailure(executor);
            TestAsyncQuiesceCommitRollsForward(executor);
            TestRuntimeStopRetainsAsyncQuiesce(executor);
            TestRuntimeStopCoordinatorHandoff(executor);
            TestTriggerScopeDefersActivation(executor);
            TestSchedulerWaitingDoesNotHotSpin(executor);
            TestWorldQuiescePreparationAllocationFailure();
            TestSchedulerRetirementAllocationFailure(executor);
            TestHostRetirementIdentityAndUnjoinedChild(executor);
            TestAsyncRetirementIdentityIsolation();
            TestSharedAdmissionLedgerGenerationIsolationAndBackpressure();
            TestHostAsyncBaseChargesAndOverflow();
            TestAsyncAdmissionLedgerFailuresAreStateFree();
            TestAdmissionReservationReentry();
            TestSeparateExecutionPermitAccounting();
            TestSharedExecutionPermitScheduling();
            TestExecutionPermitWakeRaces();
            TestActiveExecutionSetConcurrentExecuteFailsClosed(executor);
            TestOwnedTaskPayloadAccounting();
            TestOwnedProviderReusePhysicalExit();
            TestOwnedTaskDescendantExit();
            TestOwnedPayloadReclaimReleaseRace();
            TestOwnedTaskJoinObligation();
            TestOwnedPayloadDropRetirement();
            TestSharedPartitionExecutionIdentityClaim(executor);
            TestSharedWorkerArenaRetiresEveryPartition(executor);
            TestBoundedRetirementForNonCooperativeTask();
            TestTaskInstanceDestructionKeepsCodePin();
            TestNestedJoinBudgetIsEnforcedDuringWaiting();
            TestQuiesceScopeChurnDoesNotAccumulate();
            TestTaskGroupStateBudgetAndPartitions();
            TestTaskGroupHelpingAndCycleDetection();
            TestTaskGroupQuiesceCancellationAndAffinity();
            TestExecutionQuiesceAndRetirement();
            TestCompletionQuiesceLinearizationAndGenerationIsolation();
            TestCompletionCancelRace();
            TestCompletionReservationAdmission();
            for (const auto failure : {"abort", "payload", "owner-oom"})
                TestPreparedQuiesceCompletionAbort(failure);
            TestTypedEmptyResultLifecycle();
            TestProgressBudgetsAndCompletionBackpressure();
            TestMultiWorldAndGenerationQuiesceIsolation();
            TestTenThousandEpochActivationRun();
        }
        TestHostLifecycleOwnsFinalShutdown();
        std::cout << "Async runtime state tests passed.\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "Async runtime state tests failed: " << error.what()
                  << '\n';
        return 1;
    }
}
