#include <atomic>
#include <chrono>
#include <thread>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

namespace {
using namespace tye;
bool IsNumeric() { const auto* m = std::getenv("TYE_TEST_ACCESS_MODE"); return m && !std::strncmp(m, "numeric-", 8); }
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(std::string(why)); }
template<class T> T Take(Result<T> result) {
    if (!result) throw std::runtime_error(std::string(std::string(result.GetError().Code()) + ": " + std::string(result.GetError().Message())));
    return std::move(result).Value();
}
static_assert(!std::is_copy_constructible_v<StructuredTaskGroup>);
static_assert(std::is_nothrow_move_constructible_v<StructuredTaskGroup>);
static_assert(!std::is_constructible_v<StructuredTask<int>, TyeAbiTaskHandle>);
// Observational lifecycle instrumentation, never domain data used by a Task.
std::atomic<unsigned> Drops{0};
struct Payload {
    int Value = 40;
    unsigned Shape = 0;
    std::optional<StructuredTaskContext> Foreign, Escaped;
    ~Payload() noexcept { ++Drops; }
};
TaskOutcome Work(StructuredTaskContext& context, Payload& payload) {
    try {
    Check(!context.IsCancellationRequested(), "new task cancelled unexpectedly");
    payload.Escaped = context;
    if (payload.Foreign) Check(!payload.Foreign->BeginPrivate(), "child reused parent authority");
    if (payload.Shape == 2) throw std::runtime_error("expected SDK business exception");
    if (payload.Shape == 1 || payload.Shape == 3) {
        auto group = Take(context.BeginPrivate());
        auto child = std::make_unique<Payload>(); child->Foreign = context;
        const auto* original = child.get();
        auto task = Take(group.Submit<Payload, Work>(child, sizeof(Payload)));
        Check(!child, "nested Submit did not move owner");
        if (payload.Shape == 3) {
            Check(bool(group.Cancel()), "nested cancel");
            Check(!group.Join(0), "cancelled child reported joined success");
        } else {
            auto joined = group.Join(0);
            if (!joined) throw std::runtime_error(std::string("nested Join: " + std::string(joined.GetError().Code()) + ": " + std::string(joined.GetError().Message())));
        }
        auto result = Take(group.Reclaim(task));
        Check(result.Payload.get() == original, "nested reclaim copied output");
        Check(result.Outcome == (payload.Shape == 3 ? TaskOutcome::Cancelled : TaskOutcome::Success), "nested terminal changed");
        if (payload.Shape == 1) Check(result.Payload->Value == 41 && result.Payload->Escaped &&
            !result.Payload->Escaped->IsLive(), "Task wrapper extended Invoke lifetime");
        Check(!group.Reclaim(task), "nested reclaimed twice");
        Check(bool(group.Release()), "nested release");
    }
    ++payload.Value;
    return TaskOutcome::Success;
    } catch (const std::exception& error) {
        if (payload.Shape != 2) std::fprintf(stderr, "task shape=%u: %s\n", payload.Shape, error.what());
        throw;
    }
}

// Valid local tables supplement real module execution with exact wrapper call
// counts. They neither admit work nor replace Host identity/lifetime coverage.
void CheckWrapperOwnership() {
    struct Fake {
        unsigned Begins = 0, Cancels = 0, Releases = 0;
        TyeAbiHostExtensionQueryApi Query() {
            TyeAbiHostExtensionQueryApi query{}; query.Context = this; query.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
            query.StructSize = sizeof(query); query.InterfaceVersion = TYE_ABI_HOST_EXTENSION_QUERY_VERSION;
            query.InterfaceId = TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID;
            query.ContractHash = TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH;
            query.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
            query.QueryExtension = [](void* p, const TyeAbiHostExtensionRequest* request, void* out,
                std::uint32_t size, TyeAbiModuleError*) -> std::uint32_t {
                if (request->InterfaceId != TYE_STRUCTURED_TASK_INTERFACE_ID || size < sizeof(TyeStructuredTaskHostV2)) return 0;
                TyeStructuredTaskHostV2 api{};
                api.Header = {sizeof(api), TYE_STRUCTURED_TASK_VERSION, TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH,
                    TYE_ABI_HOST_SCOPE_COMMAND_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, p};
                api.Begin = [](void* p, const TyeTaskGroupRequestV1*, TyeTaskGroup* out, TyeAbiModuleError*) -> std::uint32_t {
                    auto& f = *static_cast<Fake*>(p); *out = {++f.Begins, 1, 1}; return 1;
                };
                api.Cancel = [](void* p, TyeTaskGroup, std::uint32_t, TyeAbiModuleError*) -> std::uint32_t { ++static_cast<Fake*>(p)->Cancels; return 1; };
                api.ReleaseGroup = [](void* p, TyeTaskGroup, TyeAbiModuleError*) -> std::uint32_t { ++static_cast<Fake*>(p)->Releases; return 1; };
                api.Submit = [](void*, TyeTaskGroup, const TyeTaskRequestV2*, TyeAbiTaskHandle*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
                api.Join = [](void*, TyeTaskGroup, std::uint64_t, TyeAbiModuleError*) -> std::uint32_t { return 0; };
                api.Query = [](void*, TyeTaskGroup, TyeTaskGroupStatusV1*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
                api.ReclaimPayload = [](void*, TyeAbiTaskHandle, TyeTaskReclaimV1*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
                std::memcpy(out, &api, sizeof(api)); return 1;
            }; return query;
        }
    } fake;
    std::optional<StructuredTaskGroup> escaped;
    {
        auto command = abi::CAbiCommandContextAccess::Create({1, 1, 1}, {}, {});
        abi::CAbiCommandContextAccess::BindResourceLoads(command, fake.Query());
        auto context = Take(command.Tasks());
        {
            auto a = Take(context.BeginPrivate()); auto b = Take(context.BeginPrivate());
            b = std::move(a);
            Check(fake.Cancels == 1 && fake.Releases == 1, "move assignment did not retire only its previous group");
        }
        Check(fake.Cancels == 2 && fake.Releases == 2, "move source or destructor cleaned twice");
        escaped.emplace(Take(context.BeginPrivate()));
    }
    Check(!escaped->Cancel() && !escaped->Release(), "escaped SDK group called old table");
    escaped.reset();
    Check(fake.Cancels == 2 && fake.Releases == 2, "expired group destructor called old table");
}

struct TaskCommand {
    unsigned Runs = 0;
    std::optional<StructuredTaskContext> Escaped;
    std::optional<StructuredTaskGroup> Empty;
    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext& command) {
        if (Escaped) Check(!Escaped->IsLive() && !Escaped->BeginPrivate(), "Command wrapper extended prior callback");
        if (Empty) { Check(!Empty->Query(), "old group became live"); Empty.reset(); }
        CheckWrapperOwnership();
        auto context = Take(command.Tasks());
        const auto completedDrops = Drops.load();
        Check(completedDrops <= Runs * 7, "previous callback payload was dropped more than once");
        // Finish accepts deferred Host cleanup; the next Epoch need not wait
        // for Drop. Do not start another batch until its owner has exited.
        if (completedDrops != Runs * 7) return CommandResult::Success();
        // The fourth callback observes cleanup of all three previous invocations.
        // It creates no new unclaimed payload requiring another observation.
        if (Runs >= 3) {
            if (Runs == 3) {
                auto* file = std::fopen(std::getenv("TYE_TEST_STRUCTURED_TRACE"), "ab");
                Check(file != nullptr, "final trace"); std::fprintf(file, "done 3 %u\n", Drops.load()); std::fclose(file);
            }
            return CommandResult::Success();
        }
        for (unsigned shape = 0; shape != 5; ++shape) {
            const auto before = Drops.load();
            auto group = Take(context.BeginPrivate());
            auto payload = std::make_unique<Payload>(); payload->Shape = shape;
            payload->Foreign = context;
            auto* original = payload.get();
            // Real Host budget rejection, not only SDK argument validation.
            Check(!group.Submit<Payload, Work>(payload, UINT64_MAX) && payload.get() == original && Drops == before,
                "Submit failure transferred or dropped caller owner");
            auto task = Take(group.Submit<Payload, Work>(payload, sizeof(Payload)));
            Check(!payload, "successful Submit retained caller ownership");
            const auto beforeJoin = Take(group.Query());
            const auto joined = group.Join(0);
            if (bool(joined) != (shape != 2)) {
                const auto afterJoin = Take(group.Query());
                std::fprintf(stderr, "Command run=%u shape=%u Join=%s %s; before queued=%llu running=%llu exited=%llu; after queued=%llu running=%llu exited=%llu\n", Runs, shape,
                    joined ? "success" : joined.GetError().Code().data(), joined ? "" : joined.GetError().Message().data(),
                    (unsigned long long)beforeJoin.Queued, (unsigned long long)beforeJoin.Running, (unsigned long long)beforeJoin.PhysicallyExited,
                    (unsigned long long)afterJoin.Queued, (unsigned long long)afterJoin.Running, (unsigned long long)afterJoin.PhysicallyExited);
            }
            Check(bool(joined) == (shape != 2), "business exception did not preserve failed outcome");
            if (shape != 4) {
                auto result = Take(group.Reclaim(task));
                Check(result.Payload.get() == original && result.Outcome == (shape == 2 ? TaskOutcome::Failed : TaskOutcome::Success),
                    "Reclaim copied payload or rewrote terminal status");
                Check(result.Payload->Escaped && !result.Payload->Escaped->IsLive(), "task callback marker escaped");
                Check(!group.Reclaim(task), "Reclaim succeeded twice");
            }
            // shape4 deliberately leaves the same owner for Host Drop.
            auto released = group.Release();
            if (shape == 4) {
                // Unclaimed owner destruction is dispatched by the pre-admitted
                // cleanup lane, not performed synchronously on this callback.
                Check(!released && released.GetError().Code() == "async.task_payload_retirement_pending",
                    "unclaimed payload did not enter original cleanup lane");
            } else {
                if (!released) throw std::runtime_error(std::string(std::string(released.GetError().Code()) + ": " + std::string(released.GetError().Message())));
                Check(Drops == before + (shape == 1 || shape == 3 ? 2u : 1u), "payload Drop was omitted or duplicated");
            }
        }
        Empty.emplace(Take(context.BeginPrivate())); Check(bool(Empty->Join(0)), "empty escaped group Join");
        Escaped = context;
        ++Runs;
        if (const auto* path = std::getenv("TYE_TEST_STRUCTURED_TRACE")) {
            auto* file = std::fopen(path, "ab"); Check(file != nullptr, "task trace");
            std::fprintf(file, "sdk %u %u\n", Runs, Drops.load()); std::fclose(file);
        }
        return CommandResult::Success();
    }
};
class TaskControl {
    SystemHost<WorldCommand> Host;
public:
    explicit TaskControl(const abi::ObjectHostContext& context) : Host("InstalledTask", {context.Owner, context.CodeGeneration}) {
        if (IsNumeric()) return;
        if (const auto* mode = std::getenv("TYE_TEST_ACCESS_MODE"); mode && !std::strcmp(mode, "access-only")) return;
        auto update = Host.BeginUpdate();
        Check(bool(update.Bind<TaskCommand>({.Name = "InstalledTask.Run"}, TaskCommand{})) && bool(update.Commit()), "task command bind");
    }
    ISystemHost& GetSystemHost() noexcept { return Host; }
    std::uint32_t BindControl(const abi::ControlBindContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};
// This consumer intentionally uses the public C tables, not a shared-access SDK.
const char* AccessMode() { return std::getenv("TYE_TEST_ACCESS_MODE"); }
bool WantsAccess() {
    const auto* mode = AccessMode();
    return IsNumeric() || (mode && (!std::strcmp(mode, "required") || !std::strcmp(mode, "optional") || !std::strcmp(mode, "access-only")));
}
template<class Table> bool QueryTable(const TyeAbiHostExtensionQueryApi& query,
    std::uint64_t id, std::uint64_t hash, Table& table, TyeAbiModuleError* error) {
    TyeAbiHostExtensionRequest request{}; request.StructSize = sizeof(request);
    request.MinimumVersion = 1; request.MinimumStructSize = sizeof(Table);
    request.Scope = query.Scope; request.InterfaceId = id; request.ContractHash = hash;
    return query.QueryExtension(query.Context, &request, &table, sizeof(table), error) != 0;
}
void AccessTrace(const char* kind, unsigned count, std::uint64_t value) {
    const std::string path = std::string(std::getenv("TYE_TEST_STRUCTURED_TRACE")) + ".access";
    auto* file = std::fopen(path.c_str(), "ab"); Check(file, "Access trace");
    std::fprintf(file, "%s %u %llu\n", kind, count, (unsigned long long)value); std::fclose(file);
}
class AccessControl {
    struct Storage { std::uint64_t Value = 0; TyeAbiGenerationOwner Owner{}; };
    struct WorkPayload { TyeAccessGrant Grant{}; TyeAccessRunV1 Foreign{}; };
    TyeAbiGenerationOwner Owner{};
    TyeAccessProviderV1 Provider{};
    TyeBacking Root{}, Alias{};
    TyeAccessGrant Grant{}, ReadGrant{};
    TyeAccessRunV1 Previous{};
    TyePlanCommandV2 Command{};
    TyePlanHostV1 PlanHost{};
    unsigned Runs = 0;
    static void TYE_ABI_CALL DropWork(void* p) { delete static_cast<WorkPayload*>(p); }
    static std::uint32_t TYE_ABI_CALL Work(const TyeTaskInvocationV2* task) {
        auto* p = static_cast<WorkPayload*>(task->Payload); TyeAbiModuleError error{};
        if (!task->Access || !task->Tasks) return TYE_TASK_FAILED;
        TyeBatchViewV1 view{}; view.StructSize = sizeof(view); const auto unchanged = view;
        if (p->Foreign.Borrow(p->Foreign.Header.Context, p->Grant, &view, &error) ||
            std::memcmp(&view, &unchanged, sizeof(view))) return TYE_TASK_FAILED;
        if (!task->Access->Borrow(task->Access->Header.Context, p->Grant, &view, &error) ||
            view.Mode != TYE_ABI_ACCESS_WRITE || !view.WriteData || view.ByteExtent != sizeof(std::uint64_t)) return TYE_TASK_FAILED;
        ++*static_cast<std::uint64_t*>(view.WriteData);
        return task->Access->ReleaseBorrow(task->Access->Header.Context, view.Borrow, &error) ? TYE_TASK_SUCCESS : TYE_TASK_FAILED;
    }
    static std::uint32_t BindCommand(void* opaque, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) noexcept {
        auto& self = *static_cast<AccessControl*>(opaque);
        TyeAccessBindV1 api{}; const auto original = api;
        const bool found = QueryTable(host->Extensions, TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, api, error);
        if (!WantsAccess()) return !found && !std::memcmp(&api, &original, sizeof(api));
        if (!found) return 0;
        TyeAccessRequestV1 request{}; request.StructSize = sizeof(request); request.Backing = self.Alias;
        request.Mode = TYE_ABI_ACCESS_WRITE; request.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
        TyeAccessGrant rejected{17, 19, 23}; const auto saved = rejected;
        if (api.Bind(api.Header.Context, &request, &rejected, error) || std::memcmp(&saved, &rejected, sizeof(saved))) return 0;
        request.LayoutRevision = 1;
        if (!api.Bind(api.Header.Context, &request, &self.Grant, error)) return 0;
        request.Backing = self.Root; request.Mode = TYE_ABI_ACCESS_READ;
        return api.Bind(api.Header.Context, &request, &self.ReadGrant, error);
    }
    static TyeAbiCommandResult RunCommand(void* opaque, const TyeAbiCommandRunHostApi* host) noexcept {
        auto& self = *static_cast<AccessControl*>(opaque);
        TyeAbiCommandResult result{}; result.StructSize = sizeof(result); result.Status = TYE_ABI_COMMAND_FAILURE;
        try {
            TyeAbiModuleError error{}; TyeAccessRunV1 access{}; const auto unchanged = access;
            const bool found = QueryTable(host->Extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH, access, &error);
            if (!WantsAccess()) {
                Check(!found && !std::memcmp(&access, &unchanged, sizeof(access)), "ungranted Access Query changed output");
                AccessTrace("denied", ++self.Runs, 0); result.Status = TYE_ABI_COMMAND_SUCCESS; return result;
            }
            Check(found, error.Code);
            TyeBatchViewV1 view{}; view.StructSize = sizeof(view);
            if (self.Previous.Header.Context) {
                const auto original = view;
                Check(!self.Previous.Borrow(self.Previous.Header.Context, self.Grant, &view, &error) &&
                    !std::memcmp(&view, &original, sizeof(view)), "old Run table retained authority");
            }
            self.Previous = access;
            Check(access.Borrow(access.Header.Context, self.ReadGrant, &view, &error), error.Code);
            Check(view.ReadData && !view.WriteData && view.Mode == TYE_ABI_ACCESS_READ, "Read grant acquired write data");
            Check(access.ReleaseBorrow(access.Header.Context, view.Borrow, &error), error.Code);
            view = {}; view.StructSize = sizeof(view);
            Check(access.Borrow(access.Header.Context, self.Grant, &view, &error), error.Code);
            Check(view.WriteData && view.ReadData && view.LayoutRevision == 1 && view.ByteExtent == 8, "native layout changed");
            const auto directValue = ++*static_cast<std::uint64_t*>(view.WriteData);
            Check(access.ReleaseBorrow(access.Header.Context, view.Borrow, &error), error.Code);
            TyeStructuredTaskHostV2 tasks{};
            if (!std::strcmp(AccessMode(), "access-only")) {
                const auto original = tasks;
                Check(!QueryTable(host->Extensions, TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, tasks, &error) &&
                    !std::memcmp(&tasks, &original, sizeof(tasks)), "Access-only module acquired Task capability");
                Check(directValue == self.Runs + 1, "synchronous Access did not update native backing");
                ++self.Runs;
                AccessTrace("run", self.Runs, directValue); result.Status = TYE_ABI_COMMAND_SUCCESS; return result;
            }
            Check(QueryTable(host->Extensions, TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, tasks, &error), error.Code);
            TyeGrantUseV1 use{self.Grant, TYE_ABI_ACCESS_WRITE, 0};
            TyeTaskGroupRequestV1 groupRequest{}; groupRequest.StructSize = sizeof(groupRequest);
            groupRequest.AccessMode = TYE_TASK_GRANTED_ACCESS; groupRequest.Access = &use; groupRequest.AccessCount = 1;
            TyeTaskGroup group{};
            TyeGrantUseV1 escalated{self.ReadGrant, TYE_ABI_ACCESS_WRITE, 0}; groupRequest.Access = &escalated;
            const auto originalGroup = group;
            Check(!tasks.Begin(tasks.Header.Context, &groupRequest, &group, &error) &&
                !std::strcmp(error.Code, "access.mode_denied") && !std::memcmp(&group, &originalGroup, sizeof(group)),
                "Read-only grant expanded during Task delegation");
            groupRequest.Access = &use;
            Check(tasks.Begin(tasks.Header.Context, &groupRequest, &group, &error), error.Code);
            view = {}; view.StructSize = sizeof(view); const auto saved = view;
            Check(!access.Borrow(access.Header.Context, self.Grant, &view, &error) &&
                !std::memcmp(&view, &saved, sizeof(view)), "delegated parent retained write authority");
            auto payload = std::make_unique<WorkPayload>(WorkPayload{self.Grant, access}); auto* pointer = payload.get();
            TyeTaskRequestV2 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_GRANTED_ACCESS;
            request.Access = &use; request.AccessCount = 1; request.Invoke = &Work;
            request.Payload = {sizeof(TyeTaskPayloadV1), 0, pointer, &DropWork, sizeof(WorkPayload)};
            TyeAbiTaskHandle task{};
            Check(tasks.Submit(tasks.Header.Context, group, &request, &task, &error), error.Code); payload.release();
            Check(tasks.Join(tasks.Header.Context, group, 0, &error), error.Code);
            TyeTaskReclaimV1 reclaimed{}; reclaimed.StructSize = sizeof(reclaimed);
            Check(tasks.ReclaimPayload(tasks.Header.Context, task, &reclaimed, &error), error.Code);
            const bool correct = reclaimed.Payload.Object == pointer && reclaimed.Status == TYE_TASK_SUCCESS;
            reclaimed.Payload.Drop(reclaimed.Payload.Object); Check(correct, "shared Task owner or terminal changed");
            Check(tasks.ReleaseGroup(tasks.Header.Context, group, &error), error.Code);
            view = {}; view.StructSize = sizeof(view);
            Check(access.Borrow(access.Header.Context, self.Grant, &view, &error), error.Code);
            const auto value = *static_cast<const std::uint64_t*>(view.ReadData);
            Check(value == (self.Runs + 1) * 2, "shared Task did not update original native backing");
            Check(access.ReleaseBorrow(access.Header.Context, view.Borrow, &error), error.Code);
            AccessTrace("run", ++self.Runs, value); result.Status = TYE_ABI_COMMAND_SUCCESS;
        } catch (const std::exception& e) { std::fprintf(stderr, "Access consumer: %s\n", e.what()); }
        return result;
    }
public:
    explicit AccessControl(const abi::ObjectHostContext& host) : Owner{{host.Owner.Index, host.Owner.Generation}, host.CodeGeneration} {
        Command.StructSize = sizeof(Command); Command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
        Command.ContractHash = TYE_PLAN_COMMAND_HASH; Command.Identity = {MakeTypeId("test.installed.access.command"), 0, 1};
        Command.Name = {"Access.Run", 10}; Command.Context = this; Command.Bind = &BindCommand; Command.Run = &RunCommand;
    }
    std::uint32_t BindCAbi(const TyeAbiObjectHostContext& host, TyeAbiModuleError* error) noexcept {
        if (IsNumeric()) return 1;
        try {
            const auto original = Provider;
            const bool found = QueryTable(host.Extensions, TYE_ACCESS_PROVIDER_INTERFACE_ID, TYE_ACCESS_PROVIDER_CONTRACT_HASH, Provider, error);
            if (!WantsAccess()) return !found && !std::memcmp(&Provider, &original, sizeof(Provider));
            if (!found) return 0;
            auto storage = std::make_unique<Storage>(); storage->Owner = Owner;
            TyeAccessRangeV1 range{0, 8}; TyeNativeBackingV1 backing{};
            backing.StructSize = sizeof(backing); backing.PartitionCount = 1; backing.IndependencePolicy = TYE_ACCESS_INDEPENDENT_ROOT;
            backing.LayoutRevision = 1; backing.ByteExtent = 8; backing.Alignment = alignof(std::uint64_t);
            backing.Base = &storage->Value; backing.Partitions = &range; backing.StorageOwner = storage.get();
            backing.DropStorageOwner = [](void* p) { delete static_cast<Storage*>(p); AccessTrace("drop", 1, 0); };
            backing.Authorize = [](const void* p, const TyeAccessConsumerV1* consumer, std::uint32_t partition) -> std::uint32_t {
                const auto& owner = static_cast<const Storage*>(p)->Owner;
                return consumer && partition == 0 && !std::memcmp(&owner, &consumer->Owner, sizeof(owner));
            };
            if (!Provider.RegisterNative(Provider.Header.Context, &backing, &Root, error)) return 0;
            storage.release();
            return Provider.Alias(Provider.Header.Context, Root, 0, 8, &Alias, error);
        } catch (...) { return 0; }
    }
    std::uint32_t GetPlanSourceCAbi(TyeObjectPlanSourceV1& host, TyeAbiModuleError*) noexcept {
        host = {}; host.Header = {sizeof(host), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, this};

        host.Snapshot = [](void* p, std::uint32_t version, std::uint64_t hash, TyePlanViewV1* out, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!out || version != 1 || hash != TYE_PLAN_VIEW_HASH || bytes < sizeof(*out)) return 0;
            auto& self = *static_cast<AccessControl*>(p); *out = {}; out->StructSize = sizeof(*out);
            out->InterfaceVersion = 1; out->ContractHash = TYE_PLAN_VIEW_HASH;
            out->Revision = 1; out->Name = {"InstalledAccess", 15}; self.PlanHost = {sizeof(TyePlanHostV1), 1, TYE_PLAN_HOST_HASH,
                self.Command.Identity.Host, 0, out->Name, TYE_ABI_EXECUTION_ANY_WORKER, 0};
            out->Hosts = &self.PlanHost; out->HostCount = 1;
            out->Commands = &self.Command; out->CommandCount = AccessMode() && !IsNumeric() ? 1 : 0;
            return 1;
        };
        host.ReleaseSnapshot = [](void*, const TyePlanViewV1*) {}; return 1;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};
#include "NumericChain.hpp"
constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array Controls{abi::MakeHostInjectedControlDescriptor<TaskControl>(
    MakeTypeId("test.installed.task.control"), {"Installed task", 14}, UINT64_C(0x761382347451abcd)),
    abi::MakeHostInjectedControlDescriptor<AccessControl>(MakeTypeId("test.installed.access.control"),
        {"Installed access", 16}, UINT64_C(0x761382347451abce)),
    abi::MakeHostInjectedControlDescriptor<numeric::Control>(MakeTypeId("test.numeric.control"),
        {"Numeric", 7}, UINT64_C(0x761382347451abcf))};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> Loaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};
constexpr std::array<abi::StringView, 1> Required{{{"structured-task", 15}}};
constexpr std::array<abi::StringView, 2> SharedRequired{{{"access-grant", 12}, {"structured-task", 15}}};
constexpr std::array<abi::StringView, 2> UnknownRequired{{{"structured-task", 15}, {"test-unavailable", 16}}};
constexpr abi::StringView AccessOptional{"access-grant", 12}, UnknownOptional{"test-unavailable", 16};
const auto Descriptor = [] {
    auto d = abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,
        {"test.installed.task", 19}, {"Installed task", 14}, {"1.0.0", 5},
        Dependencies, HostServices, DataTypes, Controls, Launchers, Loaders, Capabilities);
    d.AsyncPresent = 1; d.Async = abi::MakeDefaultAsyncCapability(); auto& a = d.Async; a.RequiredFeatures = Required.data(); a.RequiredFeatureCount = 1; a.SynchronousFallback = 0;
    const auto* mode = AccessMode();
    if (IsNumeric() || (mode && !std::strcmp(mode, "required"))) { a.RequiredFeatures = SharedRequired.data(); a.RequiredFeatureCount = 2; }
    if (mode && !std::strcmp(mode, "access-only")) { a.RequiredFeatures = &AccessOptional; a.RequiredFeatureCount = 1; }
    if (mode && !std::strcmp(mode, "optional")) { a.OptionalFeatures = &AccessOptional; a.OptionalFeatureCount = 1; }
    if (mode && !std::strcmp(mode, "unknown-required")) { a.RequiredFeatures = UnknownRequired.data(); a.RequiredFeatureCount = 2; }
    if (mode && !std::strcmp(mode, "unknown-optional")) {
        a.OptionalFeatures = &UnknownOptional; a.OptionalFeatureCount = 1; a.SynchronousFallback = 1;
    }
    a.MaxAdmittedTasks = 8; a.MaxExecutingTasks = 1; a.MaxNestedDepth = 3; a.WorkBudgetBytes = 4096;
    if (IsNumeric()) { a.MaxExecutingTasks = numeric::Single() ? 1 : 2; a.WorkBudgetBytes = 16384; }
    static const auto requests = [&] {
        std::vector<TyeHostRequestV1> rows;
        const auto append = [&](const abi::StringView* features, uint32_t count, uint32_t flags) {
            for (uint32_t i = 0; i < count; ++i) {
                TyeHostRequestV1 values[7];
                const auto n = TyeAuthorHostRequestsV1({features[i].Data, features[i].Size}, flags, values, 7);
                if (n) rows.insert(rows.end(), values, values + n);
                else rows.push_back({sizeof(TyeHostRequestV1), 1, TYE_HOST_REQUEST_HASH,
                    {features[i].Data, features[i].Size}, flags, 4, UINT64_C(0xabcdef123456789),
                    UINT64_C(0x123456789abcdef), 1, 48, 1, 0});
            }
        };
        append(a.RequiredFeatures, a.RequiredFeatureCount, TYE_PROTOCOL_REQUIRED);
        append(a.OptionalFeatures, a.OptionalFeatureCount, TYE_PROTOCOL_OPTIONAL);
        return rows;
    }();
    d.HostRequests = requests.data(); d.HostRequestCount = requests.size();
    return d;
}();
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)
