#include <entt.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
using namespace tye;
static_assert(ENTT_VERSION_MAJOR == 3 && ENTT_VERSION_MINOR == 15 && ENTT_VERSION_PATCH == 0);
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(std::string(why)); }
bool CancelledMode() { return !std::strcmp(std::getenv("TYE_TEST_ACCESS_MODE"), "entt-cancel"); }
template<class Predicate> void Wait(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate()) { Check(std::chrono::steady_clock::now() < end, "EnTT bounded wait"); std::this_thread::sleep_for(std::chrono::microseconds(50)); }
}
std::int64_t Now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
template<class T> bool Query(const TyeAbiHostExtensionQueryApi& q, std::uint64_t id, std::uint64_t hash, T& api, TyeAbiModuleError* e) {
    TyeAbiHostExtensionRequest r{}; r.StructSize = sizeof(r); r.MinimumVersion = 1; r.MinimumStructSize = sizeof(T);
    r.Scope = q.Scope; r.InterfaceId = id; r.ContractHash = hash;
    return q.QueryExtension(q.Context, &r, &api, sizeof(api), e) != 0;
}
void Trace(const char* marker, std::uint64_t a, std::uint64_t b) {
    auto* file = std::fopen(std::getenv("TYE_TEST_STRUCTURED_TRACE"), "ab"); Check(file, "EnTT trace open");
    std::fprintf(file, "%s %llu %llu\n", marker, (unsigned long long)a, (unsigned long long)b); std::fclose(file);
}
constexpr unsigned EntityCount = 128;
struct Position { static constexpr std::size_t page_size = 16; std::int64_t X, Y; };
struct Velocity { static constexpr std::size_t page_size = 16; std::int64_t X; };
using PStorage = entt::registry::storage_for_type<Position>;
using VStorage = entt::registry::storage_for_type<Velocity>;
struct Domain;
// Stable module-private access entries, not a claim that component pages are contiguous.
struct AccessEntries { PStorage* Positions; VStorage* Velocities; Domain* Metadata; };
struct Domain {
    entt::registry Registry;
    std::array<entt::entity, EntityCount> Entities{};
    AccessEntries Entries{};
    TyeAbiGenerationOwner Owner{};
    Domain(TyeAbiGenerationOwner owner) : Owner(owner) {
        // All type/pool creation and capacity preparation happen before publication.
        auto& positions = Registry.storage<Position>(); auto& velocities = Registry.storage<Velocity>();
        positions.reserve(EntityCount); velocities.reserve(EntityCount);
        for (unsigned i = 0; i != EntityCount; ++i) {
            const auto e = Entities[i] = Registry.create();
            if (i % 2 == 0) Registry.emplace<Position>(e, i * 2, 100 - std::int64_t(i));
            if (i % 3 != 0) Registry.emplace<Velocity>(e, i + 1);
        }
        Entries = {&positions, &velocities, this};
        Check(positions.size() == 64 && velocities.size() == 85, "EnTT initial sparse membership");
        Check(positions.size() > Position::page_size && velocities.size() > Velocity::page_size, "EnTT must span component pages");
    }
};
struct Observation {
    std::atomic<unsigned> Entered{0}, Live{0}, Made{0}, Dropped{0};
    std::atomic<bool> Start{false};
    std::array<std::atomic<std::int64_t>, 2> Entry{}, Exit{};
};
struct Job {
    std::shared_ptr<Observation> Seen;
    TyeAccessGrant Grant{};
    unsigned Pool = 0, Updated = 0;
    Job(std::shared_ptr<Observation> seen, TyeAccessGrant grant, unsigned pool) : Seen(std::move(seen)), Grant(grant), Pool(pool) { ++Seen->Live; ++Seen->Made; }
    ~Job() { --Seen->Live; ++Seen->Dropped; }
};
void TYE_ABI_CALL Drop(void* p) { delete static_cast<Job*>(p); }
struct Borrow {
    const TyeAccessRunV1& Api; TyeBatchViewV1 View{};
    Borrow(const TyeAccessRunV1& api, TyeAccessGrant grant) : Api(api) {
        View.StructSize = sizeof(View); TyeAbiModuleError e{}; Check(Api.Borrow(Api.Header.Context, grant, &View, &e), e.Code);
    }
    ~Borrow() { TyeAbiModuleError e{}; Api.ReleaseBorrow(Api.Header.Context, View.Borrow, &e); }
};
std::uint32_t TYE_ABI_CALL Invoke(const TyeTaskInvocationV2* task) noexcept {
    try {
        auto& job = *static_cast<Job*>(task->Payload); auto& seen = *job.Seen;
        Check(task->Access && task->Tasks, "EnTT Task tables");
        auto cancel = [&] { return task->Cancellation.IsCancellationRequested(task->Cancellation.Context) != 0; };
        Wait([&] { return seen.Start.load() || cancel(); });
        if (cancel()) return TYE_TASK_CANCELLED;
        Borrow borrow(*task->Access, job.Grant);
        Check(borrow.View.WriteData && borrow.View.ByteExtent == sizeof(void*), "EnTT pool access entry");
        seen.Entry[job.Pool] = Now(); ++seen.Entered;
        if (CancelledMode()) { Wait(cancel); seen.Exit[job.Pool] = Now(); return TYE_TASK_CANCELLED; }
        Wait([&] { return seen.Entered.load() == 2 || cancel(); });
        if (cancel()) return TYE_TASK_CANCELLED;
        // No registry metadata lookup, allocation, structural mutation, group or
        // signal callback in workers. each() traverses EnTT's paged storage.
        if (job.Pool == 0) {
            auto& pool = **static_cast<PStorage**>(borrow.View.WriteData);
            for (auto [entity, p] : pool.each()) { (void)entity; p.X += 10; p.Y *= 2; ++job.Updated; }
        } else {
            auto& pool = **static_cast<VStorage**>(borrow.View.WriteData);
            for (auto [entity, v] : pool.each()) { (void)entity; v.X = 3 * v.X - 1; ++job.Updated; }
        }
        seen.Exit[job.Pool] = Now(); return TYE_TASK_SUCCESS;
    } catch (const std::exception& e) { std::fprintf(stderr, "EnTT Task: %s\n", e.what()); return TYE_TASK_FAILED; }
}
struct Group {
    const TyeStructuredTaskHostV2& Api; TyeTaskGroup Handle{};
    Group(const TyeStructuredTaskHostV2& api, const TyeGrantUseV1* use, unsigned count) : Api(api) {
        TyeTaskGroupRequestV1 r{}; r.StructSize = sizeof(r); r.AccessMode = TYE_TASK_GRANTED_ACCESS; r.Access = use; r.AccessCount = count;
        TyeAbiModuleError e{}; Check(Api.Begin(Api.Header.Context, &r, &Handle, &e), e.Code);
    }
    bool Submit(std::unique_ptr<Job>& job, TyeGrantUseV1 use, std::uint64_t bytes, TyeAbiTaskHandle& task, TyeAbiModuleError& e) {
        TyeTaskRequestV2 r{}; r.StructSize = sizeof(r); r.AccessMode = TYE_TASK_GRANTED_ACCESS; r.Access = &use; r.AccessCount = 1;
        r.Invoke = &Invoke; r.Payload = {sizeof(TyeTaskPayloadV1), 0, job.get(), &Drop, bytes};
        if (!Api.Submit(Api.Header.Context, Handle, &r, &task, &e)) return false;
        job.release(); return true;
    }
    bool Join() { TyeAbiModuleError e{}; return Api.Join(Api.Header.Context, Handle, UINT64_C(5000000000), &e) != 0; }
    std::unique_ptr<Job> Reclaim(TyeAbiTaskHandle task, unsigned status) {
        TyeTaskReclaimV1 r{}; r.StructSize = sizeof(r); TyeAbiModuleError e{};
        Check(Api.ReclaimPayload(Api.Header.Context, task, &r, &e), e.Code);
        std::unique_ptr<Job> job(static_cast<Job*>(r.Payload.Object)); Check(r.Status == status && r.Payload.Drop == &Drop, "EnTT reclaim outcome"); return job;
    }
    void Close() { TyeAbiModuleError e{}; Check(Api.ReleaseGroup(Api.Header.Context, Handle, &e), e.Code); Handle = {}; }
    ~Group() {
        if (Handle.Generation) { TyeAbiModuleError e{}; Api.Cancel(Api.Header.Context, Handle, TYE_TASK_CANCEL_EXPLICIT, &e); Api.ReleaseGroup(Api.Header.Context, Handle, &e); }
    }
};
// Independent entity-index reference; neither query membership nor expected
// values are generated by replaying the EnTT mutation/iteration implementation.
unsigned Verify(const Domain& domain, bool transformed, bool changed) {
    const auto& registry = domain.Registry;
    std::int64_t reference = 0, observed = 0; unsigned expectedCount = 0, actualCount = 0;
    for (unsigned i = 0; i != EntityCount; ++i) {
        const auto entity = domain.Entities[i]; Check(registry.valid(entity), "live EnTT entity disappeared");
        const bool hasP = changed ? (i % 2 == 0 && i != 4) || i == 7 : i % 2 == 0;
        const bool hasV = i % 3 != 0 && (!changed || i != 10);
        Check(registry.all_of<Position>(entity) == hasP && registry.all_of<Velocity>(entity) == hasV, "EnTT membership differs from reference");
        const auto x = changed && i == 7 ? 700 : std::int64_t(i * 2 + (transformed ? 10 : 0));
        const auto y = changed && i == 7 ? 701 : (100 - std::int64_t(i)) * (transformed ? 2 : 1);
        const auto v = changed && i == 4 ? 999 : (transformed ? std::int64_t(i) * 3 + 2 : i + 1);
        if (hasP) { const auto& p = registry.get<Position>(entity); Check(p.X == x && p.Y == y, "EnTT Position value"); }
        if (hasV) Check(registry.get<Velocity>(entity).X == v, "EnTT Velocity value");
        if (hasP && hasV) { reference += x + y + v; ++expectedCount; }
    }
    for (auto [entity, p, v] : registry.view<const Position, const Velocity>().each()) {
        Check(registry.valid(entity), "query yielded stale entity"); observed += p.X + p.Y + v.X; ++actualCount;
    }
    Check(observed == reference && actualCount == expectedCount && actualCount == (changed ? 41u : 42u), "EnTT intersection query reference");
    return actualCount;
}
class Control {
    TyeAbiGenerationOwner Owner{}; TyeAccessProviderV1 Provider{}; TyeBacking Root{};
    std::array<TyeAccessGrant, 2> Writes{}; std::array<TyeAccessGrant, 3> Reads{};
    TyeAccessGrant Structure{}; TyePlanCommandV2 Command{};
    TyePlanHostV1 PlanHost{}; bool Done = false;
    static std::uint32_t Bind(void* opaque, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* e) noexcept {
        auto& self = *static_cast<Control*>(opaque); TyeAccessBindV1 api{};
        if (!Query(host->Extensions, TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, api, e)) return 0;
        TyeAccessRequestV1 r{}; r.StructSize = sizeof(r); r.Backing = self.Root; r.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
        r.LayoutRevision = self.Owner.CodeGeneration;
        if (self.Owner.CodeGeneration == 2) {
            r.LayoutRevision = 1; TyeAccessGrant rejected{17, 19, 23}; const auto before = rejected;
            if (api.Bind(api.Header.Context, &r, &rejected, e) || std::strcmp(e->Code, "access.stale_layout") || std::memcmp(&rejected, &before, sizeof(before))) return 0;
            r.LayoutRevision = 2;
        }
        for (unsigned i = 0; i != 3; ++i) {
            r.PartitionOrdinal = i; r.Mode = TYE_ABI_ACCESS_READ;
            if (!api.Bind(api.Header.Context, &r, &self.Reads[i], e)) return 0;
            if (i < 2) { r.Mode = TYE_ABI_ACCESS_WRITE; if (!api.Bind(api.Header.Context, &r, &self.Writes[i], e)) return 0; }
        }
        r.PartitionOrdinal = 0; r.Mode = TYE_ACCESS_STRUCTURE_WRITE;
        return api.Bind(api.Header.Context, &r, &self.Structure, e);
    }
    static TyeAbiCommandResult Run(void* opaque, const TyeAbiCommandRunHostApi* host) noexcept {
        auto& self = *static_cast<Control*>(opaque); TyeAbiCommandResult out{}; out.StructSize = sizeof(out); out.Status = TYE_ABI_COMMAND_FAILURE;
        try {
            if (self.Done) { out.Status = TYE_ABI_COMMAND_SUCCESS; return out; }
            TyeAccessRunV1 access{}; TyeStructuredTaskHostV2 tasks{}; TyeAbiModuleError e{};
            Check(Query(host->Extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH, access, &e), e.Code);
            Check(Query(host->Extensions, TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, tasks, &e), e.Code);
            const auto savedPath = std::string(std::getenv("TYE_TEST_STRUCTURED_TRACE")) + ".grant";
            if (self.Owner.CodeGeneration == 2) {
                auto* f = std::fopen(savedPath.c_str(), "rb"); Check(f, "old EnTT Grant evidence");
                TyeAccessGrant old{}; unsigned long long provider = 0;
                const auto fields = std::fscanf(f, "%u %u %llu", &old.Index, &old.Generation, &provider); std::fclose(f); old.Provider = provider;
                Check(fields == 3, "old Grant parse"); TyeBatchViewV1 rejected{}; rejected.StructSize = sizeof(rejected); const auto before = rejected;
                Check(!access.Borrow(access.Header.Context, old, &rejected, &e) && !std::strcmp(e.Code, "access.grant_not_admitted") &&
                    !std::memcmp(&before, &rejected, sizeof(before)), "old EnTT Grant admitted after candidate replacement");
                Trace("entt-old-rejected", 2, 1);
            } else {
                auto* f = std::fopen(savedPath.c_str(), "wb"); Check(f, "save original Grant");
                const auto g = self.Writes[0]; std::fprintf(f, "%u %u %llu\n", g.Index, g.Generation, (unsigned long long)g.Provider); std::fclose(f);
            }
            auto seen = std::make_shared<Observation>(); unsigned refused = 0;
            const std::array<TyeGrantUseV1, 2> uses{{{self.Writes[0], TYE_ABI_ACCESS_WRITE, 0}, {self.Writes[1], TYE_ABI_ACCESS_WRITE, 0}}};
            // Check structure against each individual partition before combining them.
            for (const auto& use : uses) {
                Group one(tasks, &use, 1); TyeBatchViewV1 rejected{}; rejected.StructSize = sizeof(rejected); const auto before = rejected;
                Check(!access.Borrow(access.Header.Context, self.Structure, &rejected, &e) && !std::strcmp(e.Code, "access.range_delegated") &&
                    !std::memcmp(&before, &rejected, sizeof(before)), "EnTT structure overlapped a delegated pool"); ++refused;
                Check(one.Join(), "empty EnTT group Join"); one.Close();
            }
            {
                Group group(tasks, uses.data(), 2); std::array<TyeAbiTaskHandle, 2> handles{};
                std::array<const Job*, 2> originals{};
                for (unsigned i = 0; i != 2; ++i) {
                    auto job = std::make_unique<Job>(seen, self.Writes[i], i); originals[i] = job.get(); TyeAbiTaskHandle denied{};
                    Check(!group.Submit(job, uses[i], UINT64_MAX, denied, e) && job.get() == originals[i] && !denied.Group.Generation, "EnTT rejected payload moved"); ++refused;
                    Check(group.Submit(job, uses[i], sizeof(Job), handles[i], e), e.Code);
                    if (i == 0) {
                        auto duplicate = std::make_unique<Job>(seen, self.Writes[0], 0); auto* owned = duplicate.get();
                        Check(!group.Submit(duplicate, uses[0], sizeof(Job), denied, e) && !std::strcmp(e.Code, "access.range_delegated") && duplicate.get() == owned,
                            "EnTT same-pool conflict accepted"); ++refused;
                    }
                }
                seen->Start = true;
                if (CancelledMode()) {
                    Wait([&] { return seen->Entered.load() >= 1; }); Check(tasks.Cancel(tasks.Header.Context, group.Handle, TYE_TASK_CANCEL_EXPLICIT, &e), e.Code);
                    Check(!group.Join(), "EnTT cancelled batch reported success");
                } else Check(group.Join(), "EnTT pool Join");
                TyeTaskGroupStatusV1 status{}; status.StructSize = sizeof(status);
                Check(tasks.Query(tasks.Header.Context, group.Handle, &status, &e) && status.PhysicallyExited == 2 && !status.Running && !status.Queued, "EnTT users still active");
                for (unsigned i = 0; i != 2; ++i) {
                    auto job = group.Reclaim(handles[i], CancelledMode() ? TYE_TASK_CANCELLED : TYE_TASK_SUCCESS);
                    Check(job.get() == originals[i] && job->Updated == (CancelledMode() ? 0u : i == 0 ? 64u : 85u), "EnTT payload/paged iteration count");
                }
                group.Close();
            }
            Check(seen->Live == 0 && seen->Made == 3 && seen->Dropped == 3, "EnTT job refcount/drop mismatch");
            Check(refused == 5, "EnTT refusal coverage incomplete");
            if (!CancelledMode()) Check(seen->Entry[0] < seen->Exit[1] && seen->Entry[1] < seen->Exit[0], "EnTT independent pools did not overlap");
            unsigned count = 0;
            {
                Borrow p(access, self.Reads[0]), v(access, self.Reads[1]), metadata(access, self.Reads[2]);
                const auto& domain = **static_cast<Domain* const*>(metadata.View.ReadData);
                Check(*static_cast<PStorage* const*>(p.View.ReadData) == domain.Entries.Positions &&
                    *static_cast<VStorage* const*>(v.View.ReadData) == domain.Entries.Velocities, "EnTT query used different storages");
                count = Verify(domain, !CancelledMode(), false);
            }
            if (!CancelledMode()) {
                Borrow structure(access, self.Structure); Check(structure.View.WriteData && structure.View.ByteExtent == sizeof(AccessEntries), "EnTT full structure grant");
                auto& domain = *static_cast<AccessEntries*>(structure.View.WriteData)->Metadata;
                const auto old = domain.Entities[4]; domain.Registry.destroy(old); domain.Entities[4] = domain.Registry.create();
                Check(!domain.Registry.valid(old) && domain.Registry.valid(domain.Entities[4]) && old != domain.Entities[4], "EnTT entity generation not retired");
                domain.Registry.emplace<Velocity>(domain.Entities[4], 999);
                Check(domain.Registry.remove<Velocity>(domain.Entities[10]) == 1, "EnTT remove component");
                domain.Registry.emplace<Position>(domain.Entities[7], 700, 701);
                count = Verify(domain, true, true);
            }
            std::printf("EnTT generation=%llu mode=%s members=64/85 query=%u refusals=%u jobs=3/3 interval0=%lld:%lld interval1=%lld:%lld\n",
                (unsigned long long)self.Owner.CodeGeneration, std::getenv("TYE_TEST_ACCESS_MODE"), count, refused,
                (long long)seen->Entry[0].load(), (long long)seen->Exit[0].load(), (long long)seen->Entry[1].load(), (long long)seen->Exit[1].load());
            Trace(CancelledMode() ? "entt-cancelled" : "entt-done", self.Owner.CodeGeneration, count);
            self.Done = true; out.Status = TYE_ABI_COMMAND_SUCCESS;
        } catch (const std::exception& e) { std::fprintf(stderr, "EnTT Command: %s\n", e.what()); out.Code = {"test.entt.failed", 16}; out.Message = {"EnTT batch failed", 17}; }
        return out;
    }
public:
    // This fixture deliberately rebuilds domain data each generation. Never
    // serialize Host handles, callback pointers, owner identity or Done state.
    std::uint32_t CaptureStateCAbi(TyeAbiStateWriter&, TyeAbiModuleError*) const noexcept { return 1; }
    std::uint32_t RestoreStateCAbi(const TyeAbiStateReader& state, TyeAbiModuleError*) noexcept { return state.Size == 0; }
    explicit Control(const abi::ObjectHostContext& h) : Owner{{h.Owner.Index, h.Owner.Generation}, h.CodeGeneration} {
        Command.StructSize = sizeof(Command); Command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION; Command.ContractHash = TYE_PLAN_COMMAND_HASH;
        Command.Identity = {MakeTypeId("test.entt.command"), 0, 1}; Command.Name = {"EnTT.Run", 8}; Command.Context = this; Command.Bind = &Bind; Command.Run = &Run;
    }
    std::uint32_t BindCAbi(const TyeAbiObjectHostContext& host, TyeAbiModuleError* e) noexcept {
        try {
            if (!Query(host.Extensions, TYE_ACCESS_PROVIDER_INTERFACE_ID, TYE_ACCESS_PROVIDER_CONTRACT_HASH, Provider, e)) return 0;
            auto domain = std::make_unique<Domain>(Owner);
            const std::array<TyeAccessRangeV1, 3> ranges{{{offsetof(AccessEntries, Positions), offsetof(AccessEntries, Positions) + sizeof(void*)},
                {offsetof(AccessEntries, Velocities), offsetof(AccessEntries, Velocities) + sizeof(void*)},
                {offsetof(AccessEntries, Metadata), offsetof(AccessEntries, Metadata) + sizeof(void*)}}};
            TyeNativeBackingV1 b{}; b.StructSize = sizeof(b); b.PartitionCount = 3; b.IndependencePolicy = TYE_ACCESS_INDEPENDENT_ROOT;
            b.LayoutRevision = Owner.CodeGeneration; b.ByteExtent = sizeof(AccessEntries); b.Alignment = alignof(AccessEntries);
            b.Base = &domain->Entries; b.Partitions = ranges.data(); b.StorageOwner = domain.get();
            b.DropStorageOwner = [](void* p) { auto* domain = static_cast<Domain*>(p); const auto generation = domain->Owner.CodeGeneration; delete domain; Trace("entt-drop", generation, 0); };
            b.Authorize = [](const void* p, const TyeAccessConsumerV1* c, std::uint32_t part) -> std::uint32_t {
                return c && part < 3 && !std::memcmp(&static_cast<const Domain*>(p)->Owner, &c->Owner, sizeof(c->Owner));
            };
            if (!Provider.RegisterNative(Provider.Header.Context, &b, &Root, e)) return 0;
            domain.release(); return 1;
        } catch (...) { return 0; }
    }
    std::uint32_t GetPlanSourceCAbi(TyeObjectPlanSourceV1& host, TyeAbiModuleError*) noexcept {
        host = {}; host.Header = {sizeof(host), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, this};
        host.Snapshot = [](void* opaque, std::uint32_t version, std::uint64_t hash, TyePlanViewV1* out, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!out || version != 1 || hash != TYE_PLAN_VIEW_HASH || bytes < sizeof(*out)) return 0;
            auto& self = *static_cast<Control*>(opaque); *out = {}; out->StructSize = sizeof(*out); out->InterfaceVersion = 1;
            out->ContractHash = TYE_PLAN_VIEW_HASH; out->Revision = 1; out->Name = {"EnTT", 4}; self.PlanHost = {sizeof(TyePlanHostV1), 1, TYE_PLAN_HOST_HASH,
                self.Command.Identity.Host, 0, out->Name, TYE_ABI_EXECUTION_ANY_WORKER, 0};
            out->Hosts = &self.PlanHost; out->HostCount = 1;
            out->Commands = &self.Command; out->CommandCount = 1; return 1;
        }; host.ReleaseSnapshot = [](void*, const TyePlanViewV1*) {}; return 1;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};
constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> Services{};
constexpr std::array<abi::DataTypeDescriptor, 0> Data{};
constexpr std::array Controls{abi::MakeHostInjectedControlDescriptor<Control>(MakeTypeId("test.entt.control"), {"EnTT", 4}, UINT64_C(0x761382347451abda))};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> Loaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};
constexpr std::array<abi::StringView, 2> Required{{{"access-grant", 12}, {"structured-task", 15}}};
const auto Descriptor = [] {
    auto d = abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary, {"test.installed.entt", 19}, {"Installed EnTT", 14}, {"1.0.0", 5},
        Dependencies, Services, Data, Controls, Launchers, Loaders, Capabilities);
    d.AsyncPresent = 1; d.Async = abi::MakeDefaultAsyncCapability(); auto& a = d.Async; a.RequiredFeatures = Required.data(); a.RequiredFeatureCount = 2; a.SynchronousFallback = 0;
    a.MaxAdmittedTasks = 8; a.MaxExecutingTasks = 2; a.MaxNestedDepth = 3; a.WorkBudgetBytes = 16384;
    static const auto requests = abi::AuthorHostRequests(d.Async);
    d.HostRequests = requests.data(); d.HostRequestCount = requests.size();
    return d;
}();
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)
