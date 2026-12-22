// Included by the existing Resource fixture runner: reuse its real DSO setup,
// Bind helpers and fail-closed assertions. This is coreOnly evidence, not SDK API.
namespace access_cost {
#if defined(_MSC_VER)
#define TYE_COST_NOINLINE __declspec(noinline)
#else
#define TYE_COST_NOINLINE __attribute__((noinline))
#endif
using Clock = std::chrono::steady_clock;
double Ns(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double, std::nano>(b - a).count();
}
constexpr unsigned Warmup = 8, Samples = 21;
unsigned CompletedCases = 0;
unsigned Option(const char* key, unsigned fallback) {
    const auto* value = std::getenv(key);
    if (!value) return fallback;
    std::size_t end = 0;
    const auto parsed = std::stoul(value, &end);
    Require(end == std::string_view(value).size() && parsed > 0 && parsed <= 65536, "cost option outside bounded range");
    return static_cast<unsigned>(parsed);
}
TYE_COST_NOINLINE std::uint64_t Sum(const std::uint64_t* data, std::size_t count, std::uint64_t salt) {
    std::atomic_signal_fence(std::memory_order_seq_cst);
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < count; ++i) sum += data[i] + salt;
    return sum;
}
TYE_COST_NOINLINE std::uint64_t Vertices(const void* data, std::size_t count, std::size_t stride) {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < count; ++i) {
        TestViewVertex v; std::memcpy(&v, static_cast<const std::byte*>(data) + i * stride, sizeof(v));
        sum += static_cast<std::uint64_t>(v.X + v.Y + v.Z);
    }
    return sum;
}
std::uint64_t Mesh(const fake_data::Mesh& mesh) {
    return Vertices(mesh.Vertices.data(), mesh.Vertices.size(), sizeof(fake_data::Vertex)) + mesh.Indices[0] + mesh.Indices[2];
}
std::uint64_t View(const TyeAbiResourceViewV1& v) {
    Require(v.ArrayCount == 3 && v.Arrays[2].Count == 0, "benchmark requires v2 multiarray/empty shape");
    auto sum = Vertices(v.Arrays[0].Data, v.Arrays[0].Count, v.Arrays[0].StrideBytes);
    for (std::size_t i = 0; i < v.Arrays[1].Count; ++i) {
        std::uint32_t value; std::memcpy(&value, static_cast<const std::byte*>(v.Arrays[1].Data) + i * v.Arrays[1].StrideBytes, sizeof(value));
        sum += value;
    }
    return sum;
}
struct State {
    std::string Mode;
    unsigned Count = 0, Groups = 1, Workers = 1, Capacity = 32;
    bool Task = false, Resource = false, Observe = false;
    std::shared_ptr<std::vector<std::uint64_t>> Data;
    std::shared_ptr<const AccessRegistry::Grant> Grant;
    std::shared_ptr<ResourceGrantCommandState> R;
    AccessBackingHandle Backing;
    AsyncTaskGroupRuntime* Runtime = nullptr;
    std::uint64_t Salt = 0, Checksum = 0, Calls = 0, SampledMetadata = 0, SampledArenaBytes = 0;
    std::vector<std::thread::id> Threads;
    double BeginNs = 0, SubmitNs = 0, JoinNs = 0, ReclaimNs = 0, CallbackNs = 0;
    bool Probe = false;
    std::atomic<std::uint64_t> KernelNs{0};
    std::vector<HostNativeGrantUse> Uses() const {
        if (Mode == "task_owned") return {};
        if (Mode == "task_empty") return {{Grant, CommandAccessMode::Read}};
        if (!Resource) return {{Grant, CommandAccessMode::Read}};
        if (Mode == "resource_alias_task") return {{R->View, CommandAccessMode::Read}, {R->Read, CommandAccessMode::Read}};
        return {{Mode.find("view") != std::string::npos ? R->View : R->Read, CommandAccessMode::Read}};
    }
    void ObserveBudget() {
        if (!Observe) return;
        SampledMetadata = std::max(SampledMetadata, R->Resources->DiagnosticSnapshot().GlobalMetadataAllocatorBytes);
        if (Runtime) SampledArenaBytes = std::max<std::uint64_t>(SampledArenaBytes, Runtime->Snapshot().BudgetBytes);
    }
};
struct Payload {
    State* S; std::uint64_t Salt; bool Leaf = false;
    std::uint64_t Sum = 0; std::thread::id Thread;
    std::vector<std::uint64_t> OwnedData;
    static void Drop(void* p) { delete static_cast<Payload*>(p); }
    static AsyncTaskOutcome Invoke(void* p, const AsyncTaskContext& context) noexcept {
        auto& self = *static_cast<Payload*>(p); auto& s = *self.S;
        try {
            if (s.Observe) self.Thread = std::this_thread::get_id();
            if (s.Mode == "task_nested" && !self.Leaf) {
                AsyncTaskGroupRequest child; child.ParentGroup = context.Self.Group; child.NativeAccess = s.Uses();
                auto group = s.Runtime->BeginTaskGroup(child); Success(group, "cost nested Begin");
                auto payload = std::make_unique<Payload>(Payload{&s, self.Salt, true});
                AsyncTaskRequest request; request.NativeAccess = child.NativeAccess;
                request.Payload = {payload.get(), &Drop, sizeof(Payload)}; request.OwnedInvoke = &Invoke;
                auto task = s.Runtime->Submit(group.Value(), request); Success(task, "cost nested Submit"); payload.release();
                Success(s.Runtime->Join(group.Value()), "cost nested Join");
                auto owned = s.Runtime->ReclaimPayload(task.Value(), {0, context.Self}); Success(owned, "cost nested reclaim");
                self.Sum = static_cast<Payload*>(owned.Value().Payload.Object)->Sum;
                owned.Value().Payload.Drop(owned.Value().Payload.Object);
                Success(s.Runtime->ReleaseTaskGroup(group.Value()), "cost nested Release");
            } else if (s.Mode == "task_owned") {
                const auto kernel = s.Probe ? Clock::now() : Clock::time_point{};
                self.Sum = access_cost::Sum(self.OwnedData.data(), self.OwnedData.size(), self.Salt);
                if (s.Probe) s.KernelNs.fetch_add(static_cast<std::uint64_t>(Ns(kernel, Clock::now())), std::memory_order_relaxed);
            } else if (s.Mode == "task_empty") self.Sum = 0;
            else if (!s.Resource) {
                auto view = s.Runtime->BorrowNative(context, s.Grant, 0, s.Count * sizeof(std::uint64_t), CommandAccessMode::Read);
                Success(view, "cost Task native Borrow");
                const auto kernel = s.Probe ? Clock::now() : Clock::time_point{};
                self.Sum = access_cost::Sum(reinterpret_cast<const std::uint64_t*>(view.Value().ReadData), s.Count, self.Salt);
                if (s.Probe) s.KernelNs.fetch_add(static_cast<std::uint64_t>(Ns(kernel, Clock::now())), std::memory_order_relaxed);
                Success(s.Runtime->ReleaseNative(context, view.Value().Token), "cost Task native Release");
            } else {
                if (s.Mode != "resource_native_task") {
                    auto view = s.Runtime->BorrowView(context, s.R->View); Success(view, "cost Task View Borrow");
                    self.Sum = View(view.Value());
                    Success(s.Runtime->ReleaseView(context, view.Value().Token), "cost Task View Release");
                }
                if (s.Mode != "resource_view_task") {
                    auto view = s.Runtime->BorrowNative(context, s.R->Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read);
                    Success(view, "cost Task Resource Borrow");
                    self.Sum += Mesh(*reinterpret_cast<const fake_data::Mesh*>(view.Value().ReadData));
                    Success(s.Runtime->ReleaseNative(context, view.Value().Token), "cost Task Resource Release");
                }
            }
            return AsyncTaskOutcome::Succeeded;
        } catch (const std::exception& e) { std::cerr << "cost Task: " << e.what() << '\n'; return AsyncTaskOutcome::Failed; }
    }
};
struct Command {
    std::shared_ptr<State> S;
    Result<void> Bind(CommandBindContext& context) {
        if (S->Resource) return ResourceGrantCommand{S->R}.Bind(context);
        if (S->Mode == "persistent_direct") return Result<void>::Success();
        auto grant = S->R->Directory->BindNativeCommand(context, MakeStaticAsyncScopeIdentity(S->R->Owner), S->Backing, 1, 0, AccessMode::Read);
        if (!grant) return Result<void>::Failure(grant.GetError().Code(), grant.GetError().Message());
        S->Grant = grant.Value(); return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) {
        auto& s = *S; const auto callback = Clock::now(); const auto salt = ++s.Salt;
        std::uint64_t sum = 0;
        if (s.Task) {
            std::vector<AsyncTaskGroupHandle> groups; groups.reserve(s.Groups);
            std::vector<AsyncTaskHandle> tasks; tasks.reserve(s.Groups);
            auto start = Clock::now();
            for (unsigned i = 0; i < s.Groups; ++i) {
                auto group = AsyncCommandContext::BeginNativeTaskGroup(context, s.Uses()); Success(group, "cost Begin"); groups.push_back(group.Value());
            }
            s.BeginNs += Ns(start, Clock::now()); start = Clock::now();
            for (auto group : groups) {
                auto payload = std::make_unique<Payload>(Payload{&s, salt});
                if (s.Mode == "task_owned") payload->OwnedData = *s.Data;
                AsyncTaskRequest request; if (s.Mode != "task_empty") request.NativeAccess = s.Uses();
                request.Payload = {payload.get(), &Payload::Drop, sizeof(Payload) + payload->OwnedData.size() * sizeof(std::uint64_t)}; request.OwnedInvoke = &Payload::Invoke;
                auto task = AsyncCommandContext::Submit(context, group, request); Success(task, "cost Submit"); payload.release(); tasks.push_back(task.Value());
            }
            s.SubmitNs += Ns(start, Clock::now()); s.ObserveBudget(); start = Clock::now();
            for (auto group : groups) Success(AsyncCommandContext::Join(context, group), "cost Join");
            s.JoinNs += Ns(start, Clock::now()); start = Clock::now();
            for (auto task : tasks) {
                auto owned = AsyncCommandContext::ReclaimNativePayload(context, task); Success(owned, "cost reclaim");
                auto* payload = static_cast<Payload*>(owned.Value().Payload.Object); sum += payload->Sum;
                if (s.Observe && std::find(s.Threads.begin(), s.Threads.end(), payload->Thread) == s.Threads.end()) s.Threads.push_back(payload->Thread);
                owned.Value().Payload.Drop(owned.Value().Payload.Object);
            }
            s.ReclaimNs += Ns(start, Clock::now()); // Command Finish owns group Release.
        } else if (s.Mode == "persistent_direct") sum = Sum(s.Data->data(), s.Count, salt);
        else if (!s.Resource) {
            auto view = AsyncCommandContext::BorrowNative(context, s.Grant, 0, s.Count * sizeof(std::uint64_t), CommandAccessMode::Read);
            Success(view, "cost Command Borrow"); sum = Sum(reinterpret_cast<const std::uint64_t*>(view.Value().ReadData), s.Count, salt);
            Success(AsyncCommandContext::ReleaseNative(context, view.Value().Token), "cost Command Release");
        } else if (s.Mode == "resource_native_command") {
            auto view = AsyncCommandContext::BorrowNative(context, s.R->Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read);
            Success(view, "cost Resource Borrow"); sum = Mesh(*reinterpret_cast<const fake_data::Mesh*>(view.Value().ReadData)); s.ObserveBudget();
            Success(AsyncCommandContext::ReleaseNative(context, view.Value().Token), "cost Resource Release");
        } else {
            auto view = AsyncCommandContext::BorrowView(context, s.R->View); Success(view, "cost View Borrow"); sum = View(view.Value()); s.ObserveBudget();
            Success(AsyncCommandContext::ReleaseView(context, view.Value().Token), "cost View Release");
        }
        const std::uint64_t expected = s.Mode == "task_empty" ? 0 : s.Resource ?
            (3ull * s.Count * (s.Count - 1) + 2) * (s.Mode == "resource_alias_task" ? 2 : 1) :
            s.Count * (s.Count - 1ull) / 2 + salt * s.Count;
        Require(sum == expected * (s.Task ? s.Groups : 1), "cost checksum mismatch");
        s.Checksum += sum; ++s.Calls; s.CallbackNs += Ns(callback, Clock::now());
        return CommandResult::Success();
    }
};
AsyncRuntimeGrant CostGrant(ModuleGenerationOwner owner, unsigned workers) {
    AsyncRuntimeGrant grant; grant.Scope = MakeStaticAsyncScopeIdentity(owner);
    grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::TaskGroup); grant.QueueDepth = 1;
    grant.MaxAdmittedTasks = 64; grant.MaxExecutingTasks = workers; grant.MaxNestedDepth = 4;
    grant.WorkBudgetBytes = 1u << 20; grant.ResultBudgetBytes = 1024; grant.PackageRevision = 1;
    grant.PolicyRevision = AsyncHostPolicyRevision; grant.DeclarationHash = 11; grant.ManifestFingerprint = 12; grant.PlanInputFingerprint = 13;
    TestAttachHostSelection(grant);
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    return grant;
}
// Host-only control: original TaskGroup/ledger/permit/WorkerArena, no graph and
// no shared access. Its privately owned payload is identical to task_owned.
void HostCase(ModuleGenerationOwner owner, std::shared_ptr<const void> pin, unsigned n, unsigned workers, bool backend = false) {
    if (workers != Option("TYE_ACCESS_COST_WORKERS", workers)) return;
    using namespace async_task_group_runtime_test;
    auto state = std::make_shared<State>(); state->Mode = "task_owned"; state->Count = n;
    state->Probe = std::getenv("TYE_ACCESS_COST_PROBE") != nullptr;
    auto observation = state->Probe ? std::make_shared<CostObservation>() : nullptr;
    ObserveNewRuntimes(observation);
    std::vector<std::uint64_t> data(n); for (unsigned i = 0; i < n; ++i) data[i] = i;
    std::vector<double> times;
    double submitNs = 0, joinNs = 0;
    {
        AsyncTaskGroupRuntimeConfig config; config.MaxGroups = 32; config.WorkerConcurrency = workers;
        AsyncTaskGroupRuntime runtime(1234, config);
        AsyncTaskGroupRequest groupRequest;
        groupRequest.Owner = owner; groupRequest.World = MakeStaticAsyncScopeIdentity(owner);
        groupRequest.ParentCommand = {1234, 1, 1}; groupRequest.CodeLifetime = pin;
        groupRequest.StructuredPayloads = true; groupRequest.CommandInvocation = 12345;
        groupRequest.ExecutionSet = 1; groupRequest.PlanGeneration = 1; groupRequest.Partition = 1234;
        groupRequest.Grant = CostGrant(owner, workers);
        const auto once = [&] {
            groupRequest.OriginEpoch = ++state->Salt;
            auto group = runtime.BeginTaskGroup(groupRequest); Success(group, "Host cost Begin");
            auto payload = std::make_unique<Payload>(Payload{state.get(), state->Salt}); payload->OwnedData = data;
            AsyncTaskRequest request; request.Payload = {payload.get(), &Payload::Drop, sizeof(Payload) + n * sizeof(std::uint64_t)};
            request.OwnedInvoke = &Payload::Invoke;
            auto start = Clock::now(); auto task = runtime.Submit(group.Value(), request); Success(task, "Host cost Submit"); payload.release();
            submitNs += Ns(start, Clock::now()); start = Clock::now();
            Success(runtime.Join(group.Value()), "Host cost Join"); joinNs += Ns(start, Clock::now());
            auto owned = runtime.ReclaimPayload(task.Value(), {12345, {}}); Success(owned, "Host cost Reclaim");
            auto* result = static_cast<Payload*>(owned.Value().Payload.Object);
            Require(result->Sum == n * (n - 1ull) / 2 + state->Salt * n, "Host cost checksum");
            state->Checksum += result->Sum; ++state->Calls;
            owned.Value().Payload.Drop(owned.Value().Payload.Object);
            Success(runtime.ReleaseTaskGroup(group.Value()), "Host cost Release");
        };
        for (unsigned i = 0; i < Warmup; ++i) once();
        submitNs = joinNs = 0;
        for (unsigned i = 0; i < Samples; ++i) {
            auto start = Clock::now(); for (unsigned j = 0; j < 4; ++j) once();
            times.push_back(Ns(start, Clock::now()) / 4);
        }
    }
    ObserveNewRuntimes({});
    const auto* mode = backend ? "backend_host_task_owned" : "host_task_owned";
    std::cout << "host_samples," << mode << ',' << n << ',' << workers; for (auto value : times) std::cout << ',' << value; std::cout << '\n';
    std::sort(times.begin(), times.end());
    std::cout << "host_cost," << mode << ',' << n << ',' << workers << ',' << times[10] << ',' << times[19] << ',' << submitNs / (Samples * 4) << ',' << joinNs / (Samples * 4) << ',' << state->Checksum << '\n';
    if (observation) {
        std::cout << "probe," << mode << ',' << n << ",32,1," << workers << ',' << state->Calls;
        for (const auto& counter : observation->Values) std::cout << ',' << counter.load(std::memory_order_relaxed);
        std::cout << ',' << state->KernelNs.load(std::memory_order_relaxed) << '\n';
    }
    ++CompletedCases;
}
void Case(ResourceManager& resources, const abi::ResourceHostApi& api, ModuleGenerationOwner owner,
    std::shared_ptr<const void> pin, const void* nativeType, unsigned n, const std::string& mode,
    unsigned capacity = 32, unsigned groups = 1, unsigned workers = 1) {
    const auto* selected = std::getenv("TYE_ACCESS_COST_MODE");
    if (selected && mode != selected) return;
    if (capacity != Option("TYE_ACCESS_COST_CAPACITY", capacity) || groups != Option("TYE_ACCESS_COST_GROUPS", groups) ||
        workers != Option("TYE_ACCESS_COST_WORKERS", workers)) return;
    auto s = std::make_shared<State>(); s->Mode = mode; s->Count = n; s->Capacity = capacity; s->Groups = groups; s->Workers = workers;
    using namespace async_task_group_runtime_test;
    s->Probe = std::getenv("TYE_ACCESS_COST_PROBE") != nullptr;
    auto observation = s->Probe ? std::make_shared<CostObservation>() : nullptr;
    ObserveNewRuntimes(observation);
    s->Task = mode.find("task") != std::string::npos; s->Resource = mode.find("resource") != std::string::npos;
    s->Data = std::make_shared<std::vector<std::uint64_t>>(n); for (unsigned i = 0; i < n; ++i) (*s->Data)[i] = i;
    std::vector<double> times; times.reserve(Samples); double construct = 0, bind = 0, compile = 0, execute = 0;
    std::uint64_t budgetHigh = 0; Clock::time_point retire;
    const auto run = [&] {
        const auto creation = Clock::now();
        EventLog events; WorldManager worlds(events); ModuleManager modules(events);
        AsyncTaskGroupRuntimeConfig config; config.MaxGroups = capacity; config.WorkerConcurrency = workers;
        Executor executor(config); Scheduler scheduler(executor, events);
        auto ledgerResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Success(ledgerResult, "cost ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(ledgerResult).Value();
        Success(worlds.BindHostAccessRegistry(1234, ledger), "cost directory"); Success(worlds.InstallStaticModuleBinding(owner), "cost owner");
        RuntimeChangeCoordinator changes(modules, worlds, scheduler);
        s->R = std::make_shared<ResourceGrantCommandState>(); s->R->Resources = &resources; s->R->Directory = worlds.Accesses();
        s->R->Host = api; s->R->Owner = owner; s->R->Pin = pin; s->R->NativeType = nativeType; s->R->ViewVersion = 2;
        if (!s->Resource && mode != "persistent_direct") {
            const std::array<AccessRange, 1> ranges{{{0, n * sizeof(std::uint64_t)}}};
            auto root = worlds.Accesses()->RegisterNative({owner, MakeStaticAsyncScopeIdentity(owner), s->Data->data(),
                n * sizeof(std::uint64_t), alignof(std::uint64_t), 1, ranges, pin, s->Data,
                [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }});
            Success(root, "cost backing"); s->Backing = root.Value();
        }
        construct = Ns(creation, Clock::now()); const auto binding = Clock::now();
        SchedulerSystemHost host("Access.Cost", owner); Success(host.Connect(worlds.GetStaticSystemHost()), "cost host");
        auto update = host.BeginUpdate(); Success(update.Bind<Command>({.Name = "Access.Cost"}, Command{s}), "cost registration"); Success(update.Commit(), "cost update");
        HostBuildContext build; const std::array providers{owner}; Success(build.SetCapabilityProviderScope(providers), "cost closure");
        auto package = worlds.GetStaticSystemHost().BuildPlanChild(host, build); Success(package, "cost Bind"); bind = Ns(binding, Clock::now());
        const auto compiling = Clock::now();
        const auto grant = CostGrant(owner, workers);
        RuntimePlanPublicationMetadata publication; publication.Scope = RuntimePlanUnitScopeKind::Static; publication.AsyncScope = grant.Scope;
        if (s->Task) publication.ModulePins = {{owner, ModuleGenerationPolicy::MultiGeneration, true, grant.GrantedFeatures, grant}};
        else publication.ModulePins = {{owner, ModuleGenerationPolicy::MultiGeneration, true}};
        const PlanUnitId id{MakeTypeId("test.access.cost"), 1234, 1}; const PlanUnitRevision revision{1}; const ExecutionPlanVersion version{1, 1, 1};
        auto unit = RuntimePlanUnit::Create(id, revision, MakePlanUnitFingerprint(id, revision, version, package.Value(),
            RuntimePlanValidationMode::Inherit, publication), version, std::nullopt, package.Value(), RuntimePlanValidationMode::Inherit, publication);
        Success(unit, "cost unit"); ExecutionPartitionPlan plan; plan.Id = {1234}; plan.Fingerprint = {1235}; plan.Commands = package.Value(); plan.Units = {unit.Value()};
        auto compiled = executor.Compile(plan); Success(compiled, "cost compile"); s->Runtime = compiled.Value()->TaskGroups();
        ActiveExecutionSet execution; execution.PlanGeneration = 1; execution.Partitions = {compiled.Value()}; compile = Ns(compiling, Clock::now());
        const auto once = [&] {
            auto r = executor.Execute(execution, {});
            if (r.Failed) for (const auto& issue : r.Issues) std::cerr << issue.Result.Code() << ": " << issue.Result.Message() << '\n';
            Require(!r.Failed, "cost execution failed");
        };
        for (unsigned i = 0; i < Warmup; ++i) once();
        const unsigned batches = s->Task ? 4 : 32;
        s->BeginNs = s->SubmitNs = s->JoinNs = s->ReclaimNs = s->CallbackNs = 0;
        for (unsigned i = 0; i < Samples; ++i) {
            const auto begin = Clock::now(); for (unsigned j = 0; j < batches; ++j) once();
            const auto ns = Ns(begin, Clock::now()); times.push_back(ns / batches); execute += ns;
        }
        std::cout << "samples," << mode << ',' << n << ',' << capacity << ',' << groups << ',' << workers;
        for (auto value : times) std::cout << ',' << value; std::cout << '\n';
        std::sort(times.begin(), times.end());
        const double epochs = Samples * batches;
        const double elements = mode == "task_empty" ? 0 : n * (s->Task ? groups : 1) * (mode == "resource_alias_task" ? 2 : 1);
        std::cout << "cost," << mode << ',' << n << ',' << capacity << ',' << groups << ',' << workers << ',' << batches
            << ',' << times[Samples / 2] << ',' << times[19] << ',' << (elements ? times[Samples / 2] / elements : 0)
            << ',' << s->BeginNs / epochs << ',' << s->SubmitNs / epochs << ',' << s->JoinNs / epochs << ',' << s->ReclaimNs / epochs
            << ',' << (execute - s->CallbackNs) / epochs << ',' << s->Checksum << '\n';
        // A separate untimed calibration observes budget, never polls in measured callbacks.
        s->Observe = true; once(); s->Observe = false; budgetHigh = ledger->Snapshot().Global.HighWaterBytes;
        retire = Clock::now();
        if (s->Backing.IsValid()) Success(worlds.Accesses()->Release(owner, s->Backing), "cost backing retire");
        s->Grant.reset(); s->R.reset();
    };
    run();
    const auto retireNs = Ns(retire, Clock::now());
    ++CompletedCases;
    ObserveNewRuntimes({});
    if (observation) {
        std::cout << "probe," << mode << ',' << n << ',' << capacity << ',' << groups << ',' << workers << ',' << s->Calls;
        for (const auto& counter : observation->Values) std::cout << ',' << counter.load(std::memory_order_relaxed);
        std::cout << ',' << s->KernelNs.load(std::memory_order_relaxed) << '\n';
    }
    std::cout << "setup," << mode << ',' << n << ',' << capacity << ',' << groups << ',' << workers << ',' << construct << ',' << bind << ',' << compile
        << ',' << retireNs << ',' << budgetHigh << ',' << s->SampledMetadata << ',' << s->SampledArenaBytes << ',' << s->Threads.size() << '\n';
}
void Run(const std::filesystem::path& root, char** argv) {
    CompletedCases = 0;
    Require(std::string_view(TYE_RESOURCE_TEST_BUILD_CONFIG) == "Release", "access cost requires Release");
    for (const char* key : {"TYE_TEST_CODEC_TRACE", "TYE_TEST_VIEW_CONSUMER_TRACE", "TYE_TEST_VIEW_EVIDENCE", "TYE_TEST_VIEW_EXPORT_FAULT",
        "TYE_TEST_VIEW_EXPORT_ENTERED", "TYE_TEST_VIEW_EXPORT_RELEASE", "TYE_TEST_VIEW_RETURN_ENTERED", "TYE_TEST_VIEW_RETURN_RELEASE",
        "TYE_TEST_CODEC_RELEASE", "TYE_TEST_CODEC_FAIL_DECODE", "TYE_TEST_VIEW_BAD_INDEX"}) Environment(key, nullptr);
    Environment("TYE_TEST_STABLE_VIEW", "1"); Environment("TYE_TEST_VIEW_SHAPE", nullptr);
    Environment("TYE_TEST_VIEW_BENCHMARK", "1"); // Existing importer permits bounded arrays up to 65536.
    std::cout << std::fixed << std::setprecision(3) << "method,warmup=" << Warmup << ",samples=" << Samples << ",p95=nearest_rank_20_of_21,units=ns\n";
    std::cout << "cost,mode,n,capacity,groups,workers,batches_per_sample,p50_epoch_ns,p95_epoch_ns,p50_element_ns,begin_mean_ns,submit_mean_ns,join_mean_ns,reclaim_mean_ns,execute_minus_callback_mean_ns,checksum\n";
    std::cout << "setup,mode,n,capacity,groups,workers,construct_ns,bind_ns,compile_ns,retire_ns,graph_ledger_highwater_bytes,resource_metadata_sampled_bytes,arena_budget_sampled_bytes,calibration_thread_count\n";
    std::cout << "probe,mode,n,capacity,groups,workers,epochs_including_warmup_calibration,delegated_calls,delegated_slots,delegated_ns,complete_calls,complete_slots,complete_ns,settle_calls,settle_rounds,settle_slots,settle_locks,settle_ns,parent_calls,parent_slots,parent_ns,dispatch_calls,enqueue_to_dispatch_ns,claim_calls,publish_to_claim_ns,invoke_calls,invoke_ns,epilogue_ns,root_join_calls,root_join_wait_ns,ready_to_join_ns,enqueue_ns,return_to_dispatch_ns,dispatch_before_return,dispatch_entry_to_lock_ns,kernel_ns\n";
    std::vector<unsigned> sizes = std::getenv("TYE_ACCESS_COST_N") ?
        std::vector<unsigned>{Option("TYE_ACCESS_COST_N", 16384)} : std::vector<unsigned>{256, 16384};
    if (std::getenv("TYE_ACCESS_COST_REVERSE")) std::reverse(sizes.begin(), sizes.end());
    for (unsigned n : sizes) {
        auto directory = root / std::to_string(n); std::filesystem::create_directories(directory / "Assets");
        std::ofstream(directory / "Assets/shared.fbx") << n << '\n';
        auto binary = directory / std::filesystem::path(argv[1]).filename(); std::filesystem::copy_file(argv[1], binary); Manifest(binary, directory / "provider.json");
        EventLog events; ResourceManager resources(events, test::ExplicitResourceBudget()); ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
        Environment("TYE_TEST_VIEW_CONTRACT_MODE", "additional");
        auto provider = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = directory / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion, .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
            .ManifestPath = directory / "provider.json"}); Environment("TYE_TEST_VIEW_CONTRACT_MODE", nullptr); Success(provider, "cost provider");
        ResourceManagerConfig config; config.AssetRoot = directory / "Assets"; config.CacheRoot = directory / "Cache"; config.Updates.Watch = false;
        config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]}, {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
        config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
        config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"), MakeTypeId("test.mesh.recipe"),
            "tye.fake.primary_data", "test.abi13.c_fixture", MakeTypeId("test.mesh.codec")}); Success(resources.Configure(config), "cost Resource config");
        auto definition = modules.AcquireDefinition(provider.Value()); Success(definition, "cost definition");
        for (const auto& file : std::filesystem::directory_iterator(directory / "shadow")) {
            if (!file.is_regular_file() || file.path().extension() != binary.extension()) continue;
            auto image = NativeLibrary::Open(file.path()); Success(image, "cost provider image"); auto symbol = image.Value().FindSymbol("TestResourceCodecNativeType"); if (!symbol) continue;
            using Entry = const void* (TYE_ABI_CALL*)(); Entry entry{}; auto address = symbol.Value(); std::memcpy(&entry, &address, sizeof(entry));
            std::vector<std::uint64_t> data(n); for (unsigned i = 0; i < n; ++i) data[i] = i;
            std::uint64_t checksum = 0, salt = 0; std::vector<double> direct;
            for (unsigned i = 0; i < Warmup + Samples; ++i) {
                const auto start = Clock::now(); for (unsigned b = 0; b < 32; ++b) { ++salt; auto sum = Sum(data.data(), n, salt);
                    Require(sum == n * (n - 1ull) / 2 + salt * n, "direct checksum"); checksum += sum; }
                if (i >= Warmup) direct.push_back(Ns(start, Clock::now()) / 32);
            }
            std::cout << "direct_samples," << n; for (auto value : direct) std::cout << ',' << value; std::cout << '\n';
            std::sort(direct.begin(), direct.end()); std::cout << "direct," << n << ',' << direct[10] << ',' << direct[19] << ',' << direct[10] / n << ',' << checksum << '\n';
            const auto* selected = std::getenv("TYE_ACCESS_COST_MODE");
            if (selected && (std::string_view(selected) == "host_task_owned" || std::string_view(selected) == "task_owned" || std::string_view(selected) == "backend_host_task_owned")) {
                std::vector<unsigned> workers{1, 4};
                if (std::getenv("TYE_ACCESS_COST_REVERSE")) std::reverse(workers.begin(), workers.end());
                for (auto count : workers) {
                    if (std::string_view(selected) == "backend_host_task_owned") {
                        auto body = [&] { HostCase(definition.Value().Owner(), definition.Value().CodeLifetime(), n, count, true); };
                        async_task_group_runtime_test::RunCostControlInBackendGraph(
                            [](void* context) { (*static_cast<decltype(body)*>(context))(); }, &body);
                    } else if (std::string_view(selected) == "host_task_owned") HostCase(definition.Value().Owner(), definition.Value().CodeLifetime(), n, count);
                    else Case(resources, definition.Value().ResourceHost(), definition.Value().Owner(), definition.Value().CodeLifetime(), entry(), n, "task_owned", 32, 1, count);
                }
                continue;
            }
            for (const std::string mode : {"persistent_direct", "native_command", "resource_native_command", "resource_view_command", "resource_native_task", "resource_view_task", "resource_alias_task", "task_nested"})
                Case(resources, definition.Value().ResourceHost(), definition.Value().Owner(), definition.Value().CodeLifetime(), entry(), n, mode,
                    mode.find("task") != std::string::npos ? 256 : 32);
            std::vector<unsigned> capacities{32, 256}, groupCounts{1, 8}, workerCounts{1, 4};
            if (std::getenv("TYE_ACCESS_COST_REVERSE")) {
                std::reverse(capacities.begin(), capacities.end()); std::reverse(groupCounts.begin(), groupCounts.end());
                std::reverse(workerCounts.begin(), workerCounts.end());
            }
            for (unsigned capacity : capacities) for (unsigned groups : groupCounts) for (unsigned workers : workerCounts)
                for (const std::string mode : {"task_empty", "task_native"})
                    Case(resources, definition.Value().ResourceHost(), definition.Value().Owner(), definition.Value().CodeLifetime(), entry(), n, mode, capacity, groups, workers);
        }
    }
    Require(CompletedCases != 0, "cost selection matched no case/provider");
}
} // namespace access_cost
#undef TYE_COST_NOINLINE
