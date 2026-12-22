#include <array>
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <thread>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedger.hpp>
#include <Executor/include/coreOnly/tye/executor/ExternalWorkSource.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContextTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <common/include/coreOnly/tye/common/AsyncHostPolicy.hpp>
#include "ModuleManager/service/SharedLibrary.hpp"

using namespace tye;
namespace {
void Require(bool ok, const char* message) {
    if (!ok) { std::cerr << message << '\n'; std::abort(); }
}
struct Control {
    AsyncExecutionRuntime* Runtime = nullptr;
    std::array<std::atomic<bool>, 10> Seen{};
    std::array<std::atomic<bool>, 10> Block{};
    static void Hook(void* opaque, unsigned event) {
        auto& self = *static_cast<Control*>(opaque);
        if (event == 9 && self.Runtime) static_cast<void>(self.Runtime->Snapshot());
        self.Seen[event].store(true, std::memory_order_release);
        while (self.Block[event].load(std::memory_order_acquire)) std::this_thread::yield();
    }
};
template<class Predicate> void Until(Predicate predicate, const char* message) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate()) {
        Require(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::yield();
    }
}
template<class Fn> Fn Symbol(service::SharedLibrary& library, const char* name) {
    auto found = library.FindSymbol(name); Require(found.IsSuccess(), name);
    Fn function; auto pointer = found.Value();
    static_assert(sizeof(function) == sizeof(pointer));
    std::memcpy(&function, &pointer, sizeof(function)); return function;
}
struct Host {
    ModuleGenerationOwner Owner{{1, 1}, 1};
    WorldHandle World{1, 1};
    ExecutionNodeId Producer{{100, 1, 1}, 0};
    AsyncAccessPartition Access{{MakeTypeId("test.c.domain"), 1, 1, MakeTypeId("test.c.value")},
        CommandAccessMode::Write, 0, 100};
    TypeId Trigger = MakeTypeId("test.lifecycle.c.source");
    AsyncRuntimeGrant Grant;
    std::shared_ptr<AsyncAdmissionLedger> Admission;
    AsyncTaskGroupRuntime Arena;
    std::shared_ptr<AsyncExecutionRuntime> Runtime;
    AsyncTaskGroupRuntime* SourceArena;
    explicit Host(std::shared_ptr<AsyncAdmissionLedger> shared = {},
                  AsyncTaskGroupRuntime* arena = nullptr, std::uint64_t provider = 9201, AsyncTaskGroupRuntimeConfig config = {})
        : Admission(shared ? std::move(shared) : std::make_shared<AsyncAdmissionLedger>()),
          Arena(9202, config, Admission),
          Runtime(std::make_shared<AsyncExecutionRuntime>(provider, AsyncRuntimeConfig{},
              std::shared_ptr<AsyncProgressSignal>{}, Admission)), SourceArena(arena ? arena : &Arena) {
        Grant.Scope = AsyncScopeIdentity::World(World);
        Grant.GrantedFeatures = AllAsyncHostFeatures;
        Grant.QueueDepth = 1; Grant.MaxAdmittedTasks = 4; Grant.MaxNestedDepth = 4;
        Grant.MaxExecutingTasks = 4;
        Grant.WorkBudgetBytes = 1 << 20; Grant.ResultBudgetBytes = 1 << 20;
        Grant.PackageRevision = 1; Grant.PolicyRevision = AsyncHostPolicyRevision;
        Grant.DeclarationHash = 11; Grant.ManifestFingerprint = 12; Grant.PlanInputFingerprint = 13;
        TestAttachHostSelection(Grant);
        Grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(Owner, Grant);
    }
    void Pump() {
        const auto start = std::chrono::steady_clock::now();
        Runtime->PumpRetirement(); SourceArena->PumpRetirement();
        Require(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(200),
                "blocked adapter stalled Host pump");
    }
    void RetireReadyWork() {
        auto pin = std::make_shared<int>(1);
        std::weak_ptr<int> weak = pin;
        AsyncWorkRequest request{Owner, World, Producer, 1, 1,
            AsyncWorkKind::ExternalCompletion, false, 0, pin};
        auto work = Runtime->BeginWork(request); Require(work.IsSuccess(), "ready root admission");
        Require(Runtime->StartWork(work.Value()).IsSuccess(), "ready root start");
        Require(Runtime->SignalCompletion(work.Value(), 1).IsSuccess(), "ready root completion");
        request.CodeLifetime.reset(); pin.reset();
        Pump(); Require(Empty() && weak.expired(), "ready root work failed to retire");
    }
    bool Empty() { return !Runtime->HasRetirementBlocker(Owner) && !SourceArena->HasRetirementBlocker(Owner); }
    template<class Consumer> void Invoke(std::shared_ptr<const void> pin, Consumer consume, bool expectLifecycle = true, unsigned missing = 0) {
        AsyncTriggerBindingSpec spec;
        spec.Trigger = Trigger; spec.Owner = Owner; spec.World = World; spec.Producer = Producer;
        spec.ReleaseCheckPoint = {100, MakeTypeId("test.lifecycle.c.release")};
        spec.Targets = {{{{100, 2, 1}, 0}, AsyncTargetActivationPolicy::ObserveTerminal}};
        spec.QueueDepth = 1; spec.CodeLifetime = pin;
        spec.ExecutionSet = 1; spec.PlanGeneration = 1; spec.Partition = 1;
        auto registered = Runtime->RegisterTriggerBinding(spec);
        Require(registered.IsSuccess(), "register compiled Trigger");
        auto context = detail::CommandRunContextHostAccess::Create(Producer.Origin, {},
            abi::ExecutionContextIdentity{1, 1, 100, 1, 1},
            detail::CommandRunContextHostAccess::Metadata{1, 1, Owner, World});
        AsyncCommandInvocationBinding binding;
        binding.Runtime = Runtime; binding.WorkerArena = SourceArena; binding.Node = Producer;
        binding.Owner = Owner; binding.World = World; binding.ExecutionSet = 1;
        binding.PlanGeneration = 1; binding.Partition = 1; binding.Epoch = 1;
        binding.GrantedFeatures = Grant.GrantedFeatures; binding.Grant = Grant; binding.CodeLifetime = pin;
        binding.ParentAccess = {Access};
        binding.Producers.push_back({Trigger, registered.Value(), Owner, World, pin});
        if (missing & 1) binding.Runtime.reset();
        if (missing & 2) binding.WorkerArena = nullptr;
        if (missing & 4) binding.Producers.clear();
        detail::AsyncCommandInvocationScope scope(context, std::move(binding));
        auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        TyeAbiHostExtensionRequest request{};
        request.StructSize = sizeof(request); request.MinimumVersion = 1;
        request.MinimumStructSize = sizeof(TyeWorkSourceHostV1);
        request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
        request.InterfaceId = TYE_WORK_SOURCE_HOST_INTERFACE_ID;
        request.ContractHash = TYE_WORK_SOURCE_HOST_CONTRACT_HASH;
        TyeWorkSourceHostV1 api{}; TyeAbiModuleError error{};
        const auto queried = query.QueryExtension(query.Context, &request, &api, sizeof(api), &error);
        Require((queried != 0) == expectLifecycle, "lifecycle C table did not match operation dependency closure");
        if (queried) {
            struct Prefix { TyeHostTableHeaderV1 Header{}; uint64_t Canary = 0x71826354; } prefix;
            auto prefixRequest = request;
            prefixRequest.MinimumStructSize = sizeof(prefix.Header);
            Require(query.QueryExtension(query.Context, &prefixRequest, &prefix.Header,
                        sizeof(prefix.Header), &error) != 0 && prefix.Canary == 0x71826354 &&
                        prefix.Header.StructSize == sizeof(api) &&
                        prefix.Header.ContractHash == TYE_WORK_SOURCE_HOST_CONTRACT_HASH,
                    "source prefix query overwrote its boundary or changed the contract");
            auto wrongScope = request;
            wrongScope.Scope = TYE_ABI_HOST_SCOPE_OBJECT;
            const auto before = api;
            Require(!query.QueryExtension(query.Context, &wrongScope, &api, sizeof(api), &error) &&
                        std::memcmp(&before, &api, sizeof(api)) == 0,
                    "wrong-scope source query changed output");
        }
        for (const auto id : {TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID,
                              TYE_ABI_WORK_LIFECYCLE_INTERFACE_ID,
                              MakeTypeId("tye.task.structured.v1"), MakeTypeId("tye.access.run.v1")}) {
            auto unavailable = request;
            unavailable.InterfaceId = id;
            unavailable.ContractHash = id == TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID
                ? TYE_ABI_ASYNC_TASK_GROUP_HOST_CONTRACT_HASH :
                id == TYE_ABI_WORK_LIFECYCLE_INTERFACE_ID ? TYE_ABI_WORK_LIFECYCLE_CONTRACT_HASH : 1;
            const auto before = api;
            Require(!query.QueryExtension(query.Context, &unavailable, &api, sizeof(api), &error) &&
                        std::memcmp(&before, &api, sizeof(api)) == 0,
                    "replaced or unimplemented table was exposed");
        }
        if (queried) consume(api, context);
        Require(scope.Finish().IsSuccess(), "finish C invocation");
    }
};
using Create = uint32_t (*)(void (*)(void*, unsigned), void*, TyeWorkSourceV1*);
using Start = uint32_t (*)(void*, const TyeAbiExternalWorkV1*);
using Arm = uint32_t (*)(const TyeWorkSourceHostV1*, uint64_t, const TyeWorkSourceV1*, TyeAbiExternalWorkV1*, TyeAbiModuleError*);
void ExerciseSource(const char* path, unsigned gate) {
    std::cerr << "source gate " << gate << "\n";
    Control control;
    control.Block[1] = true; control.Block[2] = true;
    if (gate) control.Block[gate] = true;
    Host host;
    control.Runtime = host.Runtime.get();
    auto opened = service::SharedLibrary::Open(path); Require(opened.IsSuccess(), "open C DSO");
    auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
    std::weak_ptr<service::SharedLibrary> weak = library;
    auto create = Symbol<Create>(*library, "CreateSource");
    auto start = Symbol<Start>(*library, "StartSource");
    auto arm = Symbol<Arm>(*library, "ArmSource");
    TyeWorkSourceV1 source{}; Require(create(&Control::Hook, &control, &source) != 0, "create C source");
    TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work);
    host.Invoke(library, [&](const auto& api, auto&) {
        TyeAbiModuleError error{};
        const auto before = host.Runtime->Snapshot();
        auto invalid = source; invalid.InterfaceVersion = 99;
        Require(!arm(&api, host.Trigger, &invalid, &work, &error), "invalid source admitted");
        Require(host.Runtime->Snapshot().Revision == before.Revision && !control.Seen[5], "failed source changed state or ownership");
        Require(arm(&api, host.Trigger, &source, &work, &error) != 0, error.Code);
        Require(work.Sequence == 1 && work.Cancellation.Context != nullptr, "failed registration consumed sequence or lost context");
        TyeAbiExternalWorkV1 duplicate{}; duplicate.StructSize = sizeof(duplicate);
        Require(!arm(&api, host.Trigger, &source, &duplicate, &error) && !control.Seen[5], "duplicate Arm took ownership");
        Require(!work.ConfirmExit(work.Completion.Context, work.Work, work.Sequence + 1, &error), "stale sequence declared exit");
        Require(start(source.Context, &work) != 0, "start C source thread");
    });
    library.reset();
    Until([&]{ return control.Seen[1].load(); }, "C execution did not start");
    host.Runtime->BeginQuiesce(host.Owner);
    host.Arena.BeginQuiesce(host.Owner);
    if (gate == 3 || gate == 4) {
        Until([&]{ host.Pump(); return control.Seen[gate].load(); }, "adapter did not reach gate");
        for (unsigned i=0; i<8; ++i) host.Pump();
        Host ready; ready.RetireReadyWork(); Require(ready.Empty(), "independent root did not retire");
        Require(!weak.expired() && !control.Seen[9], "callback gate unloaded DSO");
        control.Block[gate] = false;
    }
    control.Block[1] = false;
    Until([&]{ host.Pump(); return control.Seen[2].load(); }, "executor did not return from ConfirmExit");
    Require(control.Seen[7], "external C executor missed live cancellation");
    for (unsigned i=0; i<8; ++i) host.Pump();
    Require(!weak.expired() && !control.Seen[5] && !control.Seen[9], "exit declaration released live DSO stack");
    control.Block[2] = false;
    if (gate == 5) {
        Until([&]{ host.Pump(); return control.Seen[5].load(); }, "Release did not enter");
        for (unsigned i=0; i<8; ++i) host.Pump();
        Require(!weak.expired() && !control.Seen[9], "Release return lost pin");
        Host ready; ready.RetireReadyWork(); Require(ready.Empty(), "Release blocked independent root");
        control.Block[5] = false;
    }
    Until([&]{ host.Pump(); return host.Empty() && weak.expired(); }, "production source drain did not retire");
    Require(weak.expired() && control.Seen[5] && control.Seen[9], "DSO did not unload after source Release returned");
    TyeAbiModuleError error{};
    Require(!work.ConfirmExit(work.Completion.Context, work.Work, work.Sequence, &error), "retired work accepted exit");
}
constexpr std::uint64_t SourceFeatures = AsyncHostFeatureBit(AsyncHostFeature::WorkToken) |
    AsyncHostFeatureBit(AsyncHostFeature::Trigger) | AsyncHostFeatureBit(AsyncHostFeature::CompletionAdapter);
constexpr std::size_t SourceCharge = AsyncHostWorkTokenBaseChargeBytes + AsyncHostTaskGroupBaseChargeBytes +
    sizeof(ExternalWorkSource) + sizeof(std::shared_ptr<const void>) + AsyncHostTaskBaseChargeBytes;
void SetGrant(Host& host, std::size_t budget, std::uint32_t concurrency, std::uint64_t features = SourceFeatures) {
    host.Grant.WorkBudgetBytes = budget; host.Grant.MaxAdmittedTasks = concurrency;
    host.Grant.MaxExecutingTasks = concurrency;
    host.Grant.GrantedFeatures = features;
    host.Grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(host.Owner, host.Grant);
}
void ExerciseMinimalFeatures() {
    for (unsigned missing = 1; missing < 8; ++missing) {
        for (auto features : {SourceFeatures, AsyncHostFeatureBit(AsyncHostFeature::TaskGroup)}) {
            Host host; SetGrant(host, 1024, 1, features);
            const bool expected = false;
            host.Invoke(std::make_shared<int>(1), [](const auto&, auto&) {}, expected, missing);
        }
    }
    for (std::uint64_t features = 0; features <= AllAsyncHostFeatures; ++features) {
        Host host; SetGrant(host, 1024, 1, features);
        const bool expected = (features & SourceFeatures) == SourceFeatures;
        host.Invoke(std::make_shared<int>(1), [&](const auto& api, auto&) {
            Require(api.GrantedFeatures == (features & TYE_ABI_ASYNC_WORK_FEATURES),
                    "source table exposed unrelated task authorization");
        }, expected);
        host.Pump(); Require(host.Empty(), "feature matrix retained registrations");
    }
}
void ExerciseSourceBudget(const char* path, bool sufficient) {
    Control control; Host host; control.Runtime = host.Runtime.get();
    SetGrant(host, SourceCharge - (sufficient ? 0 : 1), 1);
    auto opened = service::SharedLibrary::Open(path); Require(opened.IsSuccess(), "open exact-budget C source");
    auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
    auto create = Symbol<Create>(*library, "CreateSource"); auto arm = Symbol<Arm>(*library, "ArmSource");
    auto drained = Symbol<void (*)(void*)>(*library, "MarkUnstartedDrained");
    auto complete = Symbol<uint32_t (*)(const TyeAbiExternalWorkV1*)>(*library, "CompleteUnstarted");
    auto discard = Symbol<void (*)(void*)>(*library, "DiscardUnadmitted");
    TyeWorkSourceV1 source{}; Require(create(&Control::Hook, &control, &source) != 0, "create exact-budget source");
    drained(source.Context);
    host.Invoke(library, [&](const auto& api, auto&) {
        auto before = host.Runtime->Snapshot();
        TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work); TyeAbiModuleError error{};
        const auto accepted = arm(&api, host.Trigger, &source, &work, &error);
        Require((accepted != 0) == sufficient, "source ownership did not include the minimum cleanup budget");
        if (!accepted) {
            Require(error.Code[0] != 0 && !control.Seen[5] && host.Runtime->Snapshot().Work.empty() &&
                host.Runtime->Snapshot().Revision == before.Revision && host.Arena.Snapshot().Groups.empty() &&
                host.Admission->Snapshot().empty(), "rejected source left ownership, work, group or grant reservations");
            discard(source.Context);
        } else {
            auto usage = host.Admission->Snapshot();
            Require(usage.size() == 1 && usage[0].WorkBytes == SourceCharge && usage[0].ConcurrentTasks == 1,
                "successful Arm did not reserve cleanup bytes and concurrency in the shared ledger");
            Require(work.Sequence == 1 && complete(&work), "exact-budget C completion failed");
        }
    });
    library.reset();
    Until([&]{ host.Pump(); return host.Empty() && control.Seen[9].load(); }, "exact-budget source could not retire");
    Require(host.Admission->Snapshot().empty() && host.Arena.Snapshot().BudgetBytes == 0,
        "source cleanup reservations were not returned");
    Require(control.Seen[5].load() == sufficient, "rejected source adapter was released by Host");
}
void ExerciseSharedArenaBudget(const char* path) {
    Control first, second; Host a;
    Host b(a.Admission, &a.Arena, 9203);
    Host ordinary(a.Admission, &a.Arena, 9204);
    const auto budget = SourceCharge * 2 + AsyncHostWorkTokenBaseChargeBytes;
    for (auto* host : {&a, &b, &ordinary}) SetGrant(*host, budget, 2);
    auto opened = service::SharedLibrary::Open(path); Require(opened.IsSuccess(), "open shared-arena C sources");
    auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
    auto create = Symbol<Create>(*library, "CreateSource"); auto arm = Symbol<Arm>(*library, "ArmSource");
    auto drained = Symbol<void (*)(void*)>(*library, "MarkUnstartedDrained");
    auto complete = Symbol<uint32_t (*)(const TyeAbiExternalWorkV1*)>(*library, "CompleteUnstarted");
    auto discard = Symbol<void (*)(void*)>(*library, "DiscardUnadmitted");
    for (auto pair : {std::pair{&a, &first}, std::pair{&b, &second}}) {
        TyeWorkSourceV1 source{}; Require(create(&Control::Hook, pair.second, &source), "create shared source");
        drained(source.Context);
        pair.first->Invoke(library, [&](const auto& api, auto&) {
            TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work); TyeAbiModuleError error{};
            Require(arm(&api, pair.first->Trigger, &source, &work, &error), error.Code);
            Require(complete(&work), "complete shared source");
        });
    }
    // A different runtime spends all remaining ordinary bytes of the SAME
    // owner/grant while both source cleanup concurrency slots are reserved.
    AsyncWorkRequest request;
    request.Owner = a.Owner; request.World = a.World; request.Producer = a.Producer;
    request.OriginEpoch = 1; request.Sequence = 1; request.CodeLifetime = library; request.Grant = a.Grant;
    auto normal = ordinary.Runtime->BeginWork(request); Require(normal.IsSuccess(), "ordinary work did not fill remaining shared bytes");
    auto usage = a.Admission->Snapshot();
    Require(usage.size() == 1 && usage[0].WorkBytes == budget && usage[0].ConcurrentTasks == 2,
        "shared owner did not reach exact byte/concurrency capacity");
    TyeWorkSourceV1 rejected{}; Require(create(&Control::Hook, &second, &rejected), "create excess source");
    ordinary.Invoke(library, [&](const auto& api, auto&) {
        TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work); TyeAbiModuleError error{};
        Require(!arm(&api, ordinary.Trigger, &rejected, &work, &error) && !second.Seen[5],
            "same-owner excess source bypassed admission or transferred ownership");
        discard(rejected.Context);
    });
    Until([&]{ a.Pump(); b.Pump(); return first.Seen[5].load() && second.Seen[5].load() && a.Empty() && b.Empty(); },
        "ordinary full-budget work starved already accepted source cleanup");
    Require(ordinary.Runtime->QueryWork(normal.Value()).IsSuccess(), "cleanup stole ordinary work ownership");
    usage = a.Admission->Snapshot();
    Require(usage.size() == 1 && usage[0].WorkBytes == AsyncHostWorkTokenBaseChargeBytes && usage[0].ConcurrentTasks == 0,
        "source cleanup charged ordinary work or leaked concurrency");
    ordinary.Pump(); request.CodeLifetime.reset(); library.reset();
    Until([&]{ a.Pump(); b.Pump(); ordinary.Pump(); return second.Seen[9].load(); },
        "shared-arena DSO pin did not leave dispatcher before control destruction");
    Require(ordinary.Empty() && a.Admission->Snapshot().empty(), "shared arena retained source reservations");
}
void ExerciseSourceCapacityRollback(const char* path) {
    // One pre-admitted, unstarted source reserves the sole cleanup slot. The
    // second source must fail before Work/source ownership is published.
    AsyncRetainedArenaHostPolicy policy; policy.Capacity = 1;
    Require(AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(policy).IsSuccess(), "configure source retention capacity");
    for (unsigned kind : {0u, 1u, 2u}) {
        Control control;
        AsyncTaskGroupRuntimeConfig config; config.MaxQueuedTasks = kind == 0 ? 1 : 8;
        Host a({}, nullptr, 9201, config);
        Host b(a.Admission, kind == 2 ? nullptr : &a.Arena, 9203);
        for (auto* host : {&a, &b}) SetGrant(*host, SourceCharge * 3, kind == 1 ? 1 : 4);
        auto opened = service::SharedLibrary::Open(path); Require(opened.IsSuccess(), "open capacity source");
        auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
        auto create = Symbol<Create>(*library, "CreateSource"); auto arm = Symbol<Arm>(*library, "ArmSource");
        auto drained = Symbol<void (*)(void*)>(*library, "MarkUnstartedDrained");
        auto complete = Symbol<uint32_t (*)(const TyeAbiExternalWorkV1*)>(*library, "CompleteUnstarted");
        auto discard = Symbol<void (*)(void*)>(*library, "DiscardUnadmitted");
        TyeWorkSourceV1 accepted{}; Require(create(&Control::Hook, &control, &accepted), "create capacity owner");
        TyeAbiExternalWorkV1 first{}; first.StructSize = sizeof(first);
        a.Invoke(library, [&](const auto& api, auto&) {
            TyeAbiModuleError error{}; Require(arm(&api, a.Trigger, &accepted, &first, &error), error.Code);
        });
        TyeWorkSourceV1 rejected{}; Require(create(&Control::Hook, &control, &rejected), "create capacity overflow");
        b.Invoke(library, [&](const auto& api, auto&) {
            const auto before = b.Runtime->Snapshot();
            const auto usage = b.Admission->Snapshot();
            const auto groups = b.SourceArena->Snapshot().Groups.size();
            const auto reserved = AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot().Reserved;
            TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work); TyeAbiModuleError error{};
            Require(!arm(&api, b.Trigger, &rejected, &work, &error), "capacity overflow transferred ownership");
            if (kind == 0) Require(std::strcmp(error.Code, "async.source_cleanup_queue_exhausted") == 0, "wrong source queue error");
            if (kind == 2) Require(std::strcmp(error.Code, "async.source_cleanup_retention_exhausted") == 0, "wrong source retention error");
            const auto after = b.Admission->Snapshot();
            Require(error.Code[0] && !control.Seen[5] && b.Runtime->Snapshot().Work.empty() &&
                b.Runtime->Snapshot().Revision == before.Revision &&
                b.SourceArena->Snapshot().Groups.size() == groups &&
                after.size() == usage.size() && after[0].WorkBytes == usage[0].WorkBytes &&
                after[0].ConcurrentTasks == usage[0].ConcurrentTasks &&
                after[0].ActiveReservations == usage[0].ActiveReservations &&
                AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot().Reserved == reserved,
                "source capacity rejection leaked partial admission");
            discard(rejected.Context);
        });
        drained(accepted.Context); Require(complete(&first), "capacity source did not complete");
        library.reset();
        Until([&]{ a.Pump(); b.Pump(); return a.Empty() && b.Empty() && control.Seen[9].load(); },
            "capacity source did not retire");
        Require(a.Admission->Snapshot().empty(), "capacity source did not refund grant");
    }
    Require(AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy({}).IsSuccess(), "restore retention policy");
}
struct AcceptedGate {
    Host* Root;
    Control* Probe;
    static void Enter(void* opaque) noexcept {
        auto& gate = *static_cast<AcceptedGate*>(opaque);
        async_task_group_runtime_test::FailNextTaskRecordPublish();
        Require(gate.Root->Runtime->BeginQuiesce(gate.Root->Owner).IsSuccess(), "cancel accepted Arm");
        Require(gate.Root->Arena.BeginQuiesce(gate.Root->Owner).IsSuccess(), "quiesce source cleanup arena");
        Require(!gate.Probe->Seen[3] && !gate.Probe->Seen[5], "failed source callback submit ran adapter");
        async_task_group_runtime_test::FailNextTaskDispatcherPublish();
        gate.Root->Pump();
        Require(!gate.Probe->Seen[3] && !gate.Probe->Seen[5], "failed source dispatcher submit ran adapter");
        Until([&]{ gate.Root->Pump(); return gate.Probe->Seen[3].load(); }, "source callback did not recover after submit failure");
        for (unsigned i=0; i<8; ++i) gate.Root->Pump();
        Require(gate.Probe->Seen[4] && !gate.Probe->Seen[5], "Ready released source before Arm output was delivered");
        auto snapshot = gate.Root->Runtime->Snapshot();
        Require(snapshot.Work.size() == 1 && snapshot.Work[0].ActiveExecutors == 1 &&
            !snapshot.Work[0].ExternalExitRequested, "accepted but unpublished endpoint was retired");
    }
};
void ExerciseUnstarted(const char* path) {
    Control control; Host host;
    control.Runtime = host.Runtime.get();
    auto opened = service::SharedLibrary::Open(path); Require(opened.IsSuccess(), "open unstarted C source");
    auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
    auto create = Symbol<Create>(*library, "CreateSource");
    auto arm = Symbol<Arm>(*library, "ArmSource");
    auto drained = Symbol<void (*)(void*)>(*library, "MarkUnstartedDrained");
    auto abandon = Symbol<uint32_t (*)(const TyeAbiExternalWorkV1*)>(*library, "AbandonUnstarted");
    auto discard = Symbol<void (*)(void*)>(*library, "DiscardUnadmitted");
    TyeWorkSourceV1 source{}; Require(create(&Control::Hook, &control, &source) != 0, "create unstarted source");
    TyeWorkSourceV1 rejected{}; Require(create(&Control::Hook, &control, &rejected) != 0, "create rejected source");
    drained(source.Context);
    host.Invoke(library, [&](const auto& api, auto&) {
        TyeAbiExternalWorkV1 output{}; output.StructSize = sizeof(output);
        TyeAbiModuleError error{};
        auto invalid = rejected; invalid.Release = nullptr;
        Require(!arm(&api, host.Trigger, &invalid, &output, &error), "invalid adapter admitted");
        discard(rejected.Context); // Failed Arm retains caller ownership, no thread was created.
        AcceptedGate gate{&host, &control};
        async_command_context_test::SetExternalArmAcceptedHook(&AcceptedGate::Enter, &gate);
        const auto success = arm(&api, host.Trigger, &source, &output, &error);
        async_command_context_test::SetExternalArmAcceptedHook(nullptr, nullptr);
        Require(success != 0 && output.Cancellation.Context != nullptr, "cancel-before-return lost accepted endpoint");
        Require(output.Cancellation.IsCancellationRequested(output.Cancellation.Context) != 0, "unstarted source missed cancellation");
        Require(abandon(&output) != 0, "Arm caller could not declare unstarted source final access");
    });
    library.reset();
    Until([&]{ host.Pump(); return host.Empty() && control.Seen[9].load(); }, "unstarted cancelled source could not drain");
    Require(control.Seen[5] && control.Seen[9] && !control.Seen[1], "unstarted source cleanup required an execution callback");
}
void ExerciseCooperative(const char* path, bool fail = false) {
    Control control; Host host;
    control.Runtime = host.Runtime.get();
    auto opened = service::SharedLibrary::Open(path); Require(opened.IsSuccess(), "open cooperative C source");
    auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
    auto create = Symbol<Create>(*library, "CreateSource");
    auto arm = Symbol<Arm>(*library, "ArmSource");
    auto drained = Symbol<void (*)(void*)>(*library, "MarkUnstartedDrained");
    auto complete = Symbol<uint32_t (*)(const TyeAbiExternalWorkV1*)>(*library, "CompleteUnstarted");
    TyeWorkSourceV1 source{}; Require(create(&Control::Hook, &control, &source) != 0, "create cooperative source");
    if (fail) Symbol<void (*)(void*)>(*library, "FailSource")(source.Context);
    drained(source.Context); // No external execution: callbacks all return without waiting.
    host.Invoke(library, [&](const auto& api, auto&) {
        TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work); TyeAbiModuleError error{};
        Require(arm(&api, host.Trigger, &source, &work, &error) != 0, error.Code);
        Require(complete(&work) != 0, "cooperative C completion failed");
        host.Runtime->DrainCompletions();
        auto snapshot = host.Runtime->Snapshot();
        Require(snapshot.Work.size() == 1 && snapshot.Work[0].State == AsyncWorkState::Completed &&
            snapshot.Work[0].ExternalExitRequested && snapshot.Work[0].ActiveExecutors == 1,
            "result/last-access declaration was mistaken for physical retirement");
    });
    library.reset();
    if (fail) {
        Until([&]{ host.Pump(); auto snapshot = host.Runtime->Snapshot();
            return snapshot.Work.size() == 1 && snapshot.Work[0].ExternalSource == AsyncExternalSourceState::Failed;
        }, "failed source diagnostic missing");
        for (unsigned i=0; i<8; ++i) host.Pump();
        auto snapshot = host.Runtime->Snapshot();
        Require(!host.Empty() && snapshot.Work[0].ActiveExecutors == 1 &&
                snapshot.Work[0].ExternalExitRequested && !control.Seen[5] && !control.Seen[9],
                "failed source declaration was mistaken for trusted drain");
        // Process-isolated permanent source blocker. It creates no thread;
        // the OS reclaims the deliberately retained root when this test exits.
        std::cout << "failed C source retained as blocker\n" << std::flush;
        std::_Exit(0);
    }
    Until([&]{ host.Pump(); return host.Empty() && control.Seen[9].load(); }, "cooperative C source failed to drain");
    Require(control.Seen[5] && control.Seen[9], "cooperative source pin did not retire");
}
void ExerciseInternalTaskCancellation(const char* path) {
    Control control;
    Host host;
    control.Runtime = host.Runtime.get();
    auto opened = service::SharedLibrary::Open(path); Require(opened.IsSuccess(), "open C task DSO");
    auto library = std::make_shared<service::SharedLibrary>(std::move(opened).Value());
    auto create = Symbol<void* (*)(void (*)(void*, unsigned), void*)>(*library, "CreateTask");
    auto destroy = Symbol<void (*)(void*)>(*library, "DestroyTask");
    using Invoke = uint32_t (*)(void*, const TyeWorkCancellationV1*);
    auto invoke = Symbol<Invoke>(*library, "CooperativeTask");
    void* taskContext = create(&Control::Hook, &control);
    Require(taskContext != nullptr, "allocate C task context");
    host.Invoke(library, [&](const auto& api, auto& context) {
        auto group = AsyncCommandContext::BeginTaskGroup(context, {host.Access}, 0);
        Require(group.IsSuccess(), "begin C task group");
        auto handle = group.Value();
        TyeAbiOpaqueHandle cgroup{handle.Index, handle.Generation, handle.Provider};
        TyeAbiModuleError error{};
        TyeAbiWorkLifecycleHostV1 retiredApi{};
        auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        TyeAbiHostExtensionRequest request{};
        request.StructSize = sizeof(request);
        request.MinimumVersion = TYE_ABI_WORK_LIFECYCLE_VERSION;
        request.MinimumStructSize = sizeof(retiredApi);
        request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
        request.InterfaceId = TYE_ABI_WORK_LIFECYCLE_INTERFACE_ID;
        request.ContractHash = TYE_ABI_WORK_LIFECYCLE_CONTRACT_HASH;
        Require(query.QueryExtension(query.Context, &request, &retiredApi,
                    sizeof(retiredApi), &error) == 0,
                "the replaced mixed TaskSubmit contract remained queryable");
        // Keep the unchanged cancellation context/DSO lifetime regression via
        // the internal runtime. This is NOT structured-task public API evidence.
        static_cast<void>(api);
        struct Call { Invoke Function; void* Object; };
        AsyncTaskRequest task;
        task.Instance = std::make_shared<Call>(Call{invoke, taskContext});
        task.Access = {host.Access};
        task.Invoke = [](void* value, const AsyncTaskContext& context) noexcept {
            const auto& call = *static_cast<Call*>(value);
            TyeWorkCancellationV1 cancellation{sizeof(TyeWorkCancellationV1), 1, &context,
                [](const void* value) -> uint32_t {
                    return static_cast<const AsyncTaskContext*>(value)->IsCancellationRequested();
                }};
            return call.Function(call.Object, &cancellation) != 0;
        };
        Require(host.Arena.Submit(handle, std::move(task)).IsSuccess(),
                "internal C cancellation regression could not submit");
        Until([&]{ return control.Seen[6].load(); }, "C task did not enter");
        Require(!control.Seen[7], "C task cancellation was only an entry snapshot");
        Require(host.Arena.Cancel(handle).IsSuccess(), "cancel entered C task");
        auto joined = host.Arena.Join(handle);
        Require(!joined && joined.GetError().Code() == "async.task_group_cancelled" && control.Seen[7],
                "C task missed cancellation after entry");
        auto legacy = MakeCAbiAsyncTaskGroupCommandRunHost(context);
        Require(legacy.TaskGroupRelease(legacy.Context, cgroup, &error) != 0, error.Code);
    });
    destroy(taskContext);
    library.reset();
    Until([&]{ host.Pump(); return host.Empty() && control.Seen[9].load(); }, "C task root did not retire");
    Require(control.Seen[9], "C task DSO did not unload");
}

}
int main(int argc, char** argv) {
    Require(argc == 2 || argc == 3, "expected C fixture path");
    if (argc == 3 && std::string_view(argv[2]) == "--internal-task") {
        ExerciseInternalTaskCancellation(argv[1]);
        std::cout << "internal runtime C cancellation context passed; not public task admission\n";
        return 0;
    }
    if (argc == 3) ExerciseCooperative(argv[1], true);
    for (unsigned gate : {0u, 3u, 4u, 5u}) ExerciseSource(argv[1], gate);
    ExerciseMinimalFeatures();
    ExerciseSourceBudget(argv[1], false);
    ExerciseSourceBudget(argv[1], true);
    ExerciseSharedArenaBudget(argv[1]);
    ExerciseSourceCapacityRollback(argv[1]);
    ExerciseCooperative(argv[1]);
    ExerciseUnstarted(argv[1]);
    std::cout << "C source lifecycle passed\n";
}
