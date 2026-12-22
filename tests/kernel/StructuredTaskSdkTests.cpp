#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/InstalledModuleFixture.hpp"
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
using namespace tye;
namespace {
void Require(bool ok, std::string_view why) { if (!ok) throw std::runtime_error(std::string(why)); }
template<class T> void Success(const Result<T>& r, const char* why) {
    Require(bool(r), r ? why : std::string(why) + ": " + std::string(r.GetError().Code()) + " " + std::string(r.GetError().Message()));
}
void Run(const std::filesystem::path& binary, const std::filesystem::path& root) {
    std::filesystem::create_directories(root);
    test::StageInstalledModule(binary, root);
    const auto trace = root / "tasks.trace";
    Require(setenv("TYE_TEST_STRUCTURED_TRACE", trace.c_str(), 1) == 0, "trace environment");
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions({.ShadowDirectory = root / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = root / "module.json"});
    const auto* accessMode = std::getenv("TYE_TEST_ACCESS_MODE");
    const bool numeric = accessMode && !std::strncmp(accessMode, "numeric-", 8);
    const bool numericSingle = numeric && !std::strcmp(accessMode, "numeric-single");
    const bool enttMode = accessMode && !std::strncmp(accessMode, "entt-", 5);
    const bool enttReload = enttMode && !std::strcmp(accessMode, "entt-reload");
    if (accessMode && !std::strcmp(accessMode, "unknown-required")) {
        Require(!loaded && loaded.GetError().Code() == "runtime_module.required_host_extension_unavailable",
            "Unknown required capability reached module callbacks"); return;
    }
    Success(loaded, "ModuleManager structured-task negotiation");
    std::weak_ptr<const void> numericCode;
    std::vector<std::weak_ptr<const void>> enttCodes;
    {
        auto definition = modules.AcquireDefinition(loaded.Value()); Success(definition, "definition");
        if (numeric) numericCode = definition.Value().CodeLifetime();
        if (enttMode) enttCodes.push_back(definition.Value().CodeLifetime());
        const auto& grant = definition.Value().Descriptor().Async.Grant;
        const bool accessOnly = accessMode && !std::strcmp(accessMode, "access-only");
        const bool shared = numeric || enttMode || (accessMode && (!std::strcmp(accessMode, "required") || !std::strcmp(accessMode, "optional") || accessOnly));
        Require(bool(grant.GrantedFeatures & TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT) == shared,
            "Loader access grant does not match actual declaration");
        Require(grant.SynchronousFallbackSelected == (accessMode && !std::strcmp(accessMode, "unknown-optional")),
            "Loader fallback differs from declaration availability");
        WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
        auto budget = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
        Success(worlds.BindHostAccessRegistry(991, budget), "Host Access directory");
        Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "capability context");
        auto observation = std::make_shared<async_task_group_runtime_test::CostObservation>();
        async_task_group_runtime_test::ObserveNewRuntimes(observation);
        const std::uint32_t workers = enttMode || (numeric && !numericSingle) ? 4 : 1;
        if (numeric || enttMode) {
            Require(grant.MaxAdmittedTasks == 8 && grant.MaxExecutingTasks == (numericSingle ? 1u : 2u) &&
                grant.MaxNestedDepth == 3 && grant.WorkBudgetBytes == 16384, "numeric effective Host limits differ");
            std::cout << "installed actual WorkerConcurrency=" << workers << " grant admitted=" << grant.MaxAdmittedTasks
                << " executing=" << grant.MaxExecutingTasks << " depth=" << grant.MaxNestedDepth << " work=" << grant.WorkBudgetBytes << '\n';
        }
        Executor executor({.WorkerConcurrency = workers});
        async_task_group_runtime_test::ObserveNewRuntimes({});
        Scheduler scheduler(executor, events);
        RuntimeChangeCoordinator changes(modules, worlds, scheduler);
        Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "root");
        Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "scopes");
        Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "topology");
        Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }}), "boundary");
        auto world = worlds.CreateWorld("installed task", ValidationMode::Safe, WorldModuleMode::Manual); Success(world, "world");
        auto candidate = worlds.PrepareInstall(world.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
            definition.Value().Descriptor(), definition.Value().CodeLifetime()); Success(candidate, "prepare");
        auto plan = worlds.BuildCandidatePlan(candidate.Value()); Success(plan, "Bind");
        Success(worlds.Commit(candidate.Value()), "commit local fixture World"); worlds.Retire(candidate.Value());
        // This runner owns a local World commit, not a RuntimeControl Pending
        // transaction. Publish the genuine resident snapshot after that commit.
        plan = worlds.BuildRuntimePlanSnapshot(); Success(plan, "resident plan");
        auto ticket = scheduler.SubmitPlan(plan.Value()); Success(ticket, "submit immutable plan");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto built = scheduler.QueryBuild(ticket.Value());
        Require(built.State == ExecutionBuildState::Ready, built.Failure ? built.Failure->Code() : "plan not ready");
        Success(scheduler.QueuePublication(ticket.Value()), "publish actual Scheduler plan");
        bool done = false;
        std::optional<RuntimeChangeTicket> enttReplacement;
        const auto cleanupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(enttMode ? 15 : 3);
        while (!done && std::chrono::steady_clock::now() < cleanupDeadline) {
            const SchedulerEpochPreparationHook preparation = enttReload
                ? SchedulerEpochPreparationHook{&changes, [](void* p) noexcept {
                    static_cast<RuntimeChangeCoordinator*>(p)->PrepareControlThread(); return true;
                }} : SchedulerEpochPreparationHook{};
            auto run = scheduler.Run(1, preparation);
            if (!run) for (const auto& event : events.Snapshot())
                std::cerr << event.Code.View() << ": " << event.Message.View() << '\n';
            Success(run, "actual SDK Command and Task callbacks");
            if (run.Value().Failed || run.Value().CoreFatal) {
                using Cost = async_task_group_runtime_test::Cost;
                for (auto cost : {Cost::DispatchCalls, Cost::DispatchQueueNs, Cost::ClaimCalls, Cost::InvokeCalls,
                        Cost::JoinCalls, Cost::JoinWaitNs, Cost::EnqueueNs, Cost::AfterEnqueueNs, Cost::DispatchEntryToLockNs})
                    std::cerr << "cost[" << unsigned(cost) << "]=" << observation->Values[unsigned(cost)].load() << '\n';
                for (const auto& event : events.Snapshot())
                    std::cerr << event.Code.View() << ": " << event.Message.View() << '\n';
            }
            Require(run.Value().Failed == 0 && !run.Value().CoreFatal, "SDK Command failed");
            if (enttMode) {
                if (enttReplacement) changes.CompletePublicationsAtEpochBoundary();
                std::ifstream in(trace); std::string marker; std::uint64_t generation = 0, count = 0;
                unsigned completed = 0, rejected = 0;
                while (in >> marker >> generation >> count) {
                    if (marker == "entt-done" || marker == "entt-cancelled") {
                        ++completed; Require(generation == completed && count == (!std::strcmp(accessMode, "entt-cancel") ? 42 : 41), "EnTT query/generation evidence");
                        Require(marker == (!std::strcmp(accessMode, "entt-cancel") ? "entt-cancelled" : "entt-done"), "EnTT cancellation reported as successful algorithm");
                    } else if (marker == "entt-old-rejected") { Require(generation == 2 && count == 1, "EnTT stale Grant evidence"); ++rejected; }
                    else Require(marker == "entt-drop", "unexpected EnTT evidence");
                }
                Require(in.eof() && completed >= 1, "EnTT batch did not run");
                if (enttReload && !enttReplacement) {
                    auto requested = changes.RequestReload(loaded.Value()); Success(requested, "EnTT real reload request"); enttReplacement = requested.Value();
                    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5); RuntimeChangeStatus status;
                    do {
                        status = changes.Poll(*enttReplacement);
                        if (status.State == RuntimeChangeState::Queued || status.State == RuntimeChangeState::Failed) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    } while (std::chrono::steady_clock::now() < end);
                    Require(status.State == RuntimeChangeState::Queued, status.Failure ? status.Failure->Code() : "EnTT candidate timeout");
                    continue;
                }
                if (enttReload) {
                    const auto replacement = changes.Query(*enttReplacement);
                    Require(replacement.State == RuntimeChangeState::Queued || replacement.State == RuntimeChangeState::Published,
                        replacement.Failure ? replacement.Failure->Code() : "EnTT replacement stopped");
                    // A publication boundary can finish without dispatching the new
                    // plan in that same Run(1). Observe the next bounded Epoch.
                    if (completed == 1) continue;
                    Require(replacement.State == RuntimeChangeState::Published && modules.GetCodeGeneration(loaded.Value()) == 2 &&
                        completed == 2 && rejected == 1, "EnTT candidate/old authority closure");
                    auto current = modules.AcquireDefinition(loaded.Value()); Success(current, "EnTT current generation"); enttCodes.push_back(current.Value().CodeLifetime());
                    changes.DrainRetiredChanges();
                } else Require(completed == 1 && rejected == 0, "EnTT unexpected additional batch");
                done = true; continue;
            }
            if (numeric) {
                std::ifstream in(trace); std::string marker; unsigned refused = 0; std::uint64_t sum = 0;
                Require(bool(in >> marker >> refused >> sum) && marker == "numeric" && refused == 8, "numeric batch evidence missing");
                const bool cancel = !std::strcmp(accessMode, "numeric-cancel");
                const std::uint64_t expected = 3 * (UINT64_C(8192) * 8193 / 2) + 7 * 8192;
                Require(sum == (cancel ? 0 : expected), "numeric independent runner reference mismatch");
                done = true; continue;
            }
            std::ifstream in(trace); std::string marker; unsigned count = 0, ordinal = 0, drops = 0;
            while (in >> marker >> ordinal >> drops) {
                if (marker == "done") {
                    Require(count == 3 && ordinal == 3 && drops == 21, "final cleanup proof"); done = true;
                } else {
                    ++count; Require(marker == "sdk" && ordinal == count &&
                        (drops == count * 7 || drops == count * 7 - 1), "SDK payload lifecycle counts");
                }
            }
            Require(!in.is_open() || in.eof(), "malformed lifecycle trace");
            if (accessOnly) {
                std::ifstream accessIn(trace.string() + ".access"); unsigned count = 0;
                while (accessIn >> marker >> ordinal >> drops) ++count;
                done = count >= 3;
            }
            if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Require(done, "three SDK batches and their physical payload cleanup required within the observation deadline");
        if (accessMode && !numeric && !enttMode) {
            std::ifstream in(trace.string() + ".access"); std::string marker; unsigned count = 0, ordinal = 0; std::uint64_t value = 0;
            while (in >> marker >> ordinal >> value) {
                Require(marker == (shared ? "run" : "denied") && ordinal == ++count && value == (shared ? count * (accessOnly ? 1 : 2) : 0),
                    "Real Access callback evidence differs from negotiated authority");
            }
            Require(count >= 3, "Actual Access callback chain did not run across Epochs");
        }
    }
    if (enttReload) {
        // The local initial definition/plan intentionally pinned generation 1
        // until the scope above ended. Pump the original module retirement now.
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
            modules.DrainCommittedRetirements();
            if (enttCodes.front().expired()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < end);
        Require(enttCodes.front().expired(), "EnTT previous generation still retained");
    }
    Success(modules.UnloadAtEpochBoundary(loaded.Value()), "unload installed SDK consumer");
    if (enttMode) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        auto expired = [&] { return std::all_of(enttCodes.begin(), enttCodes.end(), [](const auto& pin) { return pin.expired(); }); };
        while (!expired() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Require(expired() && enttCodes.size() == (enttReload ? 2u : 1u), "EnTT original code pins not returned");
        std::ifstream in(trace); std::string marker; std::uint64_t generation = 0, count = 0; std::array<unsigned, 3> drops{};
        while (in >> marker >> generation >> count) if (marker == "entt-drop") { Require(generation > 0 && generation <= 2 && count == 0, "EnTT drop identity"); ++drops[generation]; }
        Require(drops[1] == 1 && drops[2] == (enttReload ? 1u : 0u), "EnTT Provider unique retirement");
        std::cout << "EnTT provider drops=" << drops[1] << ',' << drops[2] << " original code pins expired\n";
    }
    if (numeric) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!numericCode.expired() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Require(numericCode.expired(), "numeric task/provider code pin did not retire");
        std::cout << "numeric original CodeLifetime weak pin expired after unload\n";
    }
    if (numeric || (accessMode && (!std::strcmp(accessMode, "required") || !std::strcmp(accessMode, "optional") || !std::strcmp(accessMode, "access-only")))) {
        std::ifstream in(trace.string() + ".access"); std::string marker; unsigned ordinal = 0, drops = 0; std::uint64_t value = 0;
        while (in >> marker >> ordinal >> value) if (marker == (numeric ? "numeric-drop" : "drop")) ++drops;
        Require(drops == 1, "Independent Provider storage did not retire exactly once");
    }
    unsetenv("TYE_TEST_STRUCTURED_TRACE");
}
}
int main(int argc, char** argv) {
    try {
        Require(argc == 2 || argc == 3, "expected installed SDK task module and optional access mode");
        if (argc == 3) Require(setenv("TYE_TEST_ACCESS_MODE", argv[1], 1) == 0, "access mode environment");
        else unsetenv("TYE_TEST_ACCESS_MODE");
        const auto root = std::filesystem::temp_directory_path() / ("t03-sdk-task-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::cout << "evidence-root=" << root << '\n'; Run(std::filesystem::absolute(argv[argc - 1]), root); return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
