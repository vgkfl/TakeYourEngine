#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/OneTbbVersionContract.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/RuntimePlanPartitioner.hpp>

#include <oneapi/tbb/version.h>

#include "SystemHostBenchmarkBuildMetadata.hpp"

#ifndef TYE_BENCHMARK_GIT_COMMIT
#define TYE_BENCHMARK_GIT_COMMIT "unknown"
#endif

#ifndef TYE_BENCHMARK_BUILD_CONFIG
#define TYE_BENCHMARK_BUILD_CONFIG "unknown"
#endif

#ifndef TYE_BENCHMARK_COMPILER_ID
#define TYE_BENCHMARK_COMPILER_ID "unknown"
#endif

#ifndef TYE_BENCHMARK_COMPILER_VERSION
#define TYE_BENCHMARK_COMPILER_VERSION "unknown"
#endif

#ifndef TYE_BENCHMARK_SOURCE_DIRTY
#define TYE_BENCHMARK_SOURCE_DIRTY 0
#endif

namespace {

using namespace tye;
using Clock = std::chrono::steady_clock;

struct Scenario final {
    std::size_t Layers = 0;
    std::size_t Commands = 0;
    std::size_t Modules = 0;
    std::string_view Mutation;
};

std::vector<Scenario> MakeScenarios(bool full) {
    const std::vector<std::size_t> layers = full
                                                ? std::vector<std::size_t>{3, 5, 10}
                                                : std::vector<std::size_t>{3};
    const std::vector<std::size_t> commands = full
                                                  ? std::vector<std::size_t>{1000, 10000, 100000}
                                                  : std::vector<std::size_t>{1000};
    struct Variant final {
        std::size_t Modules = 1;
        std::string_view Mutation = "none";
    };
    const std::vector<Variant> variants = full
                                              ? std::vector<Variant>{
                                                    {1, "single_leaf"},
                                                    {2, "single_leaf"},
                                                    {2, "multi_module"}}
                                              : std::vector<Variant>{{1, "none"}};
    std::vector<Scenario> scenarios;
    scenarios.reserve(layers.size() * commands.size() * variants.size());
    for (const auto layer : layers) {
        for (const auto count : commands) {
            for (const auto variant : variants) {
                scenarios.push_back(Scenario{
                    layer, count, variant.Modules, variant.Mutation});
            }
        }
    }
    return scenarios;
}

bool HasUniqueScenarios(const std::vector<Scenario>& scenarios) {
    std::set<std::tuple<std::size_t, std::size_t, std::size_t, std::string_view>>
        keys;
    for (const auto& scenario : scenarios) {
        keys.emplace(
            scenario.Layers,
            scenario.Commands,
            scenario.Modules,
            scenario.Mutation);
    }
    return keys.size() == scenarios.size();
}

std::string JsonEscape(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    constexpr char Hex[] = "0123456789abcdef";
    for (const unsigned char character : value) {
        switch (character) {
            case '\"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (character < 0x20) {
                    result += "\\u00";
                    result.push_back(Hex[(character >> 4u) & 0x0fu]);
                    result.push_back(Hex[character & 0x0fu]);
                } else {
                    result.push_back(static_cast<char>(character));
                }
        }
    }
    return result;
}

std::string StandardLibraryVersion() {
#if defined(_LIBCPP_VERSION)
    return "libc++-" + std::to_string(_LIBCPP_VERSION);
#elif defined(__GLIBCXX__)
    return "libstdc++-" + std::to_string(__GLIBCXX__);
#elif defined(_MSVC_STL_VERSION)
    return "msvc-stl-" + std::to_string(_MSVC_STL_VERSION);
#else
    return "unknown";
#endif
}

struct BenchmarkMetadata final {
    std::string RunId;
    std::uint64_t TimestampUnixNs = 0;
    std::string GitCommit = TYE_BENCHMARK_GIT_COMMIT;
    bool SourceDirty = TYE_BENCHMARK_SOURCE_DIRTY != 0;
    std::string BuildConfig = TYE_BENCHMARK_BUILD_CONFIG;
    std::string CompilerId = TYE_BENCHMARK_COMPILER_ID;
    std::string CompilerVersion = TYE_BENCHMARK_COMPILER_VERSION;
    std::string StandardLibrary = StandardLibraryVersion();
    std::string OneTbbCompiledProduct = TBB_VERSION_STRING;
    int OneTbbCompiledInterface = TBB_INTERFACE_VERSION;
    std::string OneTbbRuntimeProduct =
        ::TBB_runtime_version() == nullptr
            ? "<null>"
            : ::TBB_runtime_version();
    int OneTbbRuntimeInterface = ::TBB_runtime_interface_version();
    std::size_t Warmup = 0;
    std::size_t Samples = 0;
    std::size_t ScenarioCount = 0;
};

std::string MakeRunId(std::uint64_t timestampUnixNs) {
    const auto steady = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
    return std::to_string(timestampUnixNs) + "-" + std::to_string(steady);
}

std::optional<std::filesystem::path> ReserveOutputDirectory(
    const std::filesystem::path& root,
    std::string& runId) {
    std::error_code error;
    std::filesystem::create_directories(root, error);
    if (error) return std::nullopt;
    const auto base = runId;
    for (std::size_t suffix = 0; suffix < 1024; ++suffix) {
        runId = suffix == 0
                    ? base
                    : base + "-" + std::to_string(suffix);
        const auto directory = root / runId;
        error.clear();
        if (std::filesystem::create_directory(directory, error)) {
            return directory;
        }
        if (error && error != std::errc::file_exists) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

struct BenchCommand final {
    static constexpr const char* TyeStableTypeName =
        "test.benchmark.command";
    static constexpr std::uint32_t TyeCommandFormatVersion = 1;
    static constexpr std::uint64_t TyeCommandFormatHash = 0x9e2d41a7ull;

    std::string Name;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    CommandScopeSet Scopes;
    ModuleGenerationOwner Owner;
    std::shared_ptr<void> Instance;
    std::shared_ptr<const CommandContextTable> Contexts;
    SchedulerCommandInvoke Invoke = nullptr;
};

struct Noop final {
    void Bind(CommandBindContext&) noexcept {}

    CommandResult Run(CommandRunContext&) noexcept {
        return CommandResult::Success();
    }
};

class BenchHost final : public SystemHost<BenchCommand> {
public:
    BenchHost(std::string name, EventLog& events)
        : SystemHost(std::move(name), ModuleHandle{}) {
        static_cast<void>(events);
    }
};

struct Probe final {
    Clock::time_point BoundaryStart{};
    std::vector<std::uint64_t> BoundaryNs;
};

std::uint64_t Ns(Clock::duration value) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(value).count());
}

std::uint64_t Percentile(std::vector<std::uint64_t> values, double fraction) {
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    const auto index = static_cast<std::size_t>(
        std::max(0.0, std::ceil(fraction * values.size()) - 1.0));
    return values[std::min(index, values.size() - 1)];
}

struct ScenarioResult final {
    bool Valid = false;
    std::uint64_t BuildP50 = 0;
    std::uint64_t BuildP95 = 0;
    std::uint64_t BuildP99 = 0;
    std::uint64_t PartitionP50 = 0;
    std::uint64_t PartitionP95 = 0;
    std::uint64_t PartitionP99 = 0;
    std::uint64_t CompileP50 = 0;
    std::uint64_t CompileP95 = 0;
    std::uint64_t CompileP99 = 0;
    std::uint64_t ZeroEpochP50 = 0;
    std::uint64_t ZeroEpochP95 = 0;
    std::uint64_t ZeroEpochP99 = 0;
    std::uint64_t BoundaryP99 = 0;
    std::size_t PlannedPartitions = 0;
    std::size_t CompiledPartitions = 0;
    std::size_t ReusedPartitions = 0;
    double CacheHitRatio = 0.0;
    struct ExecutionComparison final {
        std::size_t EpochsPerWindow = 0;
        std::array<std::vector<std::uint64_t>, 3> WindowNsPerEpoch;
    };
    std::optional<ExecutionComparison> Comparison;
};

// Explicit stderr side channel. Summary JSON/schema 2 stays unchanged.
struct PhaseTrace final {
    bool Enabled = false;
    std::size_t ExecutionIndex = 0;
    std::optional<std::size_t> MatrixIndex;
    std::size_t Iteration = 0;
    std::string_view IterationKind = "setup";
    Clock::time_point Started{};

    void Write(std::string_view phase, std::string_view state,
               std::uint64_t elapsed = 0) const {
        if (!Enabled) return;
        std::cerr << "{\"trace_schema\":1,\"execution_index\":" << ExecutionIndex
                  << ",\"matrix_scenario_index\":";
        if (MatrixIndex) std::cerr << *MatrixIndex; else std::cerr << "null";
        std::cerr << ",\"iteration\":" << Iteration
                  << ",\"iteration_kind\":\"" << IterationKind
                  << "\",\"phase\":\"" << phase << "\",\"state\":\"" << state
                  << "\",\"elapsed_ns\":" << elapsed << "}\n" << std::flush;
    }
    void Begin(std::string_view phase) {
        Write(phase, "start");
        Started = Clock::now();
    }
    void End(std::string_view phase) const {
        const auto elapsed = Ns(Clock::now() - Started);
        Write(phase, "complete", elapsed);
    }
};

bool ValidRun(const Result<SchedulerRunReport>& run, std::size_t epochs,
              std::size_t commands) {
    if (run && !run.Value().CoreFatal && run.Value().Failed == 0 &&
        run.Value().StopReason == ExecutionStopReason::None &&
        run.Value().Epochs == epochs && run.Value().Executed == epochs * commands)
        return true;
    if (run) {
        const auto& report = run.Value();
        std::cerr << "benchmark invalid Run: epochs=" << report.Epochs
                  << " expected=" << epochs << " coreFatal=" << report.CoreFatal
                  << " failed=" << report.Failed << " executed=" << report.Executed
                  << " expectedExecuted=" << epochs * commands
                  << " reason=" << ExecutionStopReasonName(report.StopReason)
                  << " fatalEpoch=" << report.FatalEpoch << '\n' << std::flush;
    } else {
        std::cerr << "benchmark Run rejected: " << run.GetError().Code() << ' '
                  << run.GetError().Message() << '\n' << std::flush;
    }
    return false;
}

std::shared_ptr<const RuntimePlanSnapshot> MakeSnapshot(
    const std::vector<CommandPackage<SchedulerCommand>>& packages,
    std::uint64_t generation,
    std::uint64_t revision = 1) {
    RuntimePlanSnapshotBuilder builder;
    const ExecutionPlanVersion version{revision, revision, revision};
    for (std::size_t index = 0; index < packages.size(); ++index) {
        const PlanUnitId id{
            MakeTypeId("test.benchmark.unit"),
            1,
            static_cast<std::uint64_t>(index + 1)};
        auto unit = RuntimePlanUnit::Create(
            id,
            PlanUnitRevision{revision},
            MakePlanUnitFingerprint(
                id,
                PlanUnitRevision{revision},
                version,
                packages[index]),
            version,
            std::nullopt,
            packages[index]);
        if (!unit || !builder.AddUnit(unit.Value())) return {};
    }
    auto snapshot = builder.Finish(generation, version);
    return snapshot ? snapshot.Value() : nullptr;
}

Result<CommandPackage<SchedulerCommand>> TranslateModulePackage(
    const CommandPackage<BenchCommand>& package) {
    CommandPackageBuilder<SchedulerCommand> output(
        package.SourceHost, package.SourceRevision);
    auto translated = output.TransformFrom(
        package,
        [](const BenchCommand& source) {
            SchedulerCommand command;
            command.Name = source.Name;
            command.Affinity = source.Affinity;
            command.Scopes = source.Scopes;
            command.Owner = source.Owner;
            command.Instance = source.Instance;
            command.Contexts = source.Contexts;
            command.Invoke = source.Invoke;
            return Result<SchedulerCommand>::Success(std::move(command));
        });
    if (!translated) {
        return Result<CommandPackage<SchedulerCommand>>::Failure(translated.GetError());
    }
    return Result<CommandPackage<SchedulerCommand>>::Success(
        std::move(output).Finish());
}

ScenarioResult RunScenario(
    std::size_t layers,
    std::size_t commands,
    std::size_t modules,
    std::string_view mutation,
    std::size_t warmup,
    std::size_t samples,
    std::size_t comparisonEpochs,
    PhaseTrace& trace) {
    const auto fail = [&] { trace.Begin("owners_exit"); return ScenarioResult{}; };
    trace.Begin("initial_bind_commit");
    EventLog events;
    SchedulerSystemHost root("BenchmarkRoot", ModuleHandle{});
    root.RegisterInput<BenchCommand>(
        [](const CommandPackage<BenchCommand>& input,
           SchedulerSystemHost::Builder& output,
           HostBuildContext&) -> Result<void> {
            return output.TransformFrom(
                input,
                [](const BenchCommand& source) {
                    SchedulerCommand command;
                    command.Name = source.Name;
                    command.Affinity = source.Affinity;
                    command.Scopes = source.Scopes;
                    command.Owner = source.Owner;
                    command.Instance = source.Instance;
                    command.Contexts = source.Contexts;
                    command.Invoke = source.Invoke;
                    return Result<SchedulerCommand>::Success(
                        std::move(command));
                });
        });

    std::vector<std::unique_ptr<BenchHost>> hosts;
    hosts.reserve(layers * modules);
    for (std::size_t module = 0; module < modules; ++module) {
        ISystemHost* parent = &root;
        for (std::size_t layer = 0; layer < layers; ++layer) {
            auto host = std::make_unique<BenchHost>(
                "BenchmarkModule" + std::to_string(module) +
                    ".Layer" + std::to_string(layer),
                events);
            if (!host->Connect(*parent)) return fail();
            parent = host.get();
            hosts.push_back(std::move(host));
        }
        auto update = static_cast<BenchHost*>(parent)->BeginUpdate();
        const auto first = commands * module / modules;
        const auto last = commands * (module + 1) / modules;
        for (std::size_t index = first; index < last; ++index) {
            auto added = update.Bind<Noop>(CommandSpec{
                "Benchmark.Command" + std::to_string(index),
                ExecutionAffinity::AnyWorker,
                {},
                {},
            });
            if (!added) return fail();
        }
        if (!update.Commit()) return fail();
    }

    trace.End("initial_bind_commit");

    HostBuildContext context;
    std::vector<std::uint64_t> build;
    std::vector<std::uint64_t> partition;
    std::vector<std::uint64_t> compile;
    std::size_t cacheHits = 0;
    std::shared_ptr<const void> previousStorage;
    CommandPackage<SchedulerCommand> package;
    std::vector<CommandPackage<SchedulerCommand>> modulePackages;
    std::vector<CommandPackage<SchedulerCommand>> baselineModulePackages;
    Executor compiler;
    for (std::size_t index = 0; index < warmup + samples; ++index) {
        trace.Iteration = index;
        trace.IterationKind = index < warmup ? "warmup" :
            index == warmup && mutation != "none" ? "mutation_sample" : "unchanged_sample";
        trace.Begin("mutation");
        if (index == warmup && mutation != "none") {
            const auto mutateModule = [&](std::size_t module) {
                const auto leafIndex = module * layers + layers - 1;
                auto update = hosts[leafIndex]->BeginUpdate();
                return update.Bind<Noop>(CommandSpec{
                           "Benchmark.Mutation." + std::to_string(module),
                           ExecutionAffinity::AnyWorker,
                           {},
                           {}}) &&
                       update.Commit();
            };
            if (mutation == "single_leaf") {
                if (!mutateModule(0)) return fail();
            } else if (mutation == "multi_module") {
                for (std::size_t module = 0; module < modules; ++module) {
                    if (!mutateModule(module)) return fail();
                }
            }
        }
        trace.End("mutation");
        context = {};
        trace.Begin("build");
        const auto begin = Clock::now();
        auto erased = root.BuildErased(context);
        const auto end = Clock::now();
        trace.Write("build", "complete", Ns(end - begin));
        trace.Begin("package_conversion");
        if (!erased) return fail();
        const auto* typed = erased.Value().As<SchedulerCommand>();
        if (typed == nullptr) return fail();
        package = *typed;
        if (previousStorage == erased.Value().Storage) ++cacheHits;
        previousStorage = erased.Value().Storage;
        if (index >= warmup) build.push_back(Ns(end - begin));

        modulePackages.clear();
        modulePackages.reserve(modules);
        for (std::size_t module = 0; module < modules; ++module) {
            const auto leafIndex = module * layers + layers - 1;
            HostBuildContext moduleContext;
            auto moduleErased = hosts[leafIndex]->BuildErased(moduleContext);
            if (!moduleErased) return fail();
            const auto* moduleTyped = moduleErased.Value().As<BenchCommand>();
            if (moduleTyped == nullptr) return fail();
            auto modulePackage = TranslateModulePackage(*moduleTyped);
            if (!modulePackage) return fail();
            modulePackages.push_back(std::move(modulePackage).Value());
        }
        if (index + 1 == warmup) {
            baselineModulePackages = modulePackages;
        }

        trace.End("package_conversion");
        trace.Begin("snapshot_partition");
        const auto partitionBegin = Clock::now();
        auto snapshot = MakeSnapshot(modulePackages, index + 1);
        if (!snapshot) return fail();
        auto planned = RuntimePlanPartitioner::Build(*snapshot);
        const auto partitionEnd = Clock::now();
        trace.Write("snapshot_partition", "complete", Ns(partitionEnd - partitionBegin));
        if (!planned) return fail();
        if (index >= warmup) partition.push_back(Ns(partitionEnd - partitionBegin));

        trace.Begin("compile");
        const auto compileBegin = Clock::now();
        for (const auto& entry : planned.Value()) {
            auto compiled = compiler.Compile(entry);
            if (!compiled) return fail();
        }
        const auto compileEnd = Clock::now();
        trace.Write("compile", "complete", Ns(compileEnd - compileBegin));
        if (index >= warmup) compile.push_back(Ns(compileEnd - compileBegin));
    }

    trace.IterationKind = "scheduler";
    trace.Begin("scheduler_setup_submit");
    Probe probe;
    Executor executor;
    Scheduler scheduler(executor, events);
    const auto boundaryHandler = comparisonEpochs != 0 ? SchedulerEpochBoundaryHandler{
            &probe,
            [](void*) noexcept {},
            [](void*) noexcept {},
            {},
            [](void*) noexcept { return true; },
        } : SchedulerEpochBoundaryHandler{
            &probe,
            [](void* value) noexcept {
                static_cast<Probe*>(value)->BoundaryStart = Clock::now();
            },
            [](void* value) noexcept {
                auto& target = *static_cast<Probe*>(value);
                target.BoundaryNs.push_back(Ns(Clock::now() - target.BoundaryStart));
            },
            {},
            [](void*) noexcept { return true; },
        };
    if (!scheduler.SetEpochBoundaryHandler(boundaryHandler)) return fail();
    // Submit an initial plan so the benchmark exercises the same immutable
    // RuntimePlan/Scheduler path used by RuntimeControl.  The scheduler does
    // not need a legacy SystemHost graph for this plan-driven measurement.
    if (baselineModulePackages.empty()) return fail();
    auto firstPlan = MakeSnapshot(baselineModulePackages, 1, 1);
    auto firstTicket = firstPlan ? scheduler.SubmitPlan(firstPlan)
                                 : Result<ExecutionBuildTicket>::Failure(
                                       "benchmark.plan_creation_failed",
                                       "Could not create the benchmark plan.");
    if (!firstTicket) return fail();
    const auto waitForBuild = [&](ExecutionBuildTicket ticket) {
        const auto deadline = Clock::now() + std::chrono::seconds(30);
        while (Clock::now() < deadline) {
            const auto status = scheduler.QueryBuild(ticket);
            if (status.State != ExecutionBuildState::Pending) return status;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return scheduler.QueryBuild(ticket);
    };
    trace.End("scheduler_setup_submit");
    trace.Begin("scheduler_wait");
    const auto firstStatus = waitForBuild(firstTicket.Value());
    trace.End("scheduler_wait");
    trace.Begin("scheduler_queue");
    if (firstStatus.State != ExecutionBuildState::Ready ||
        !scheduler.QueuePublication(firstTicket.Value())) return fail();
    trace.End("scheduler_queue");
    std::vector<std::uint64_t> zeroEpoch;
    for (std::size_t index = 0; index < samples; ++index) {
        trace.Iteration = index;
        trace.Begin("scheduler_run");
        const auto begin = Clock::now();
        auto run = scheduler.Run(1);
        const auto end = Clock::now();
        trace.Write("scheduler_run", "complete", Ns(end - begin));
        if (!ValidRun(run, 1, commands)) return fail();
        if (index >= std::min<std::size_t>(5, samples / 2)) {
            zeroEpoch.push_back(Ns(end - begin));
        }
    }

    ScenarioResult result;
    result.BuildP50 = Percentile(build, .50);
    result.BuildP95 = Percentile(build, .95);
    result.BuildP99 = Percentile(build, .99);
    result.PartitionP50 = Percentile(partition, .50);
    result.PartitionP95 = Percentile(partition, .95);
    result.PartitionP99 = Percentile(partition, .99);
    result.CompileP50 = Percentile(compile, .50);
    result.CompileP95 = Percentile(compile, .95);
    result.CompileP99 = Percentile(compile, .99);
    result.ZeroEpochP50 = Percentile(zeroEpoch, .50);
    result.ZeroEpochP95 = Percentile(zeroEpoch, .95);
    result.ZeroEpochP99 = Percentile(zeroEpoch, .99);
    result.BoundaryP99 = Percentile(probe.BoundaryNs, .99);
    result.CacheHitRatio = static_cast<double>(cacheHits) /
                           static_cast<double>(warmup + samples);

    if (comparisonEpochs != 0) {
        auto directSnapshot = MakeSnapshot(baselineModulePackages, 3, 1);
        if (!directSnapshot) {
            std::cerr << "comparison direct snapshot failed\n";
            return fail();
        }
        const SchedulerConfig schedulerConfig;
        auto directPlans = RuntimePlanPartitioner::Build(*directSnapshot,
            RuntimePlanPartitionerConfig{
                schedulerConfig.AccessPolicy,
                Executor::TyeExecutionContractVersion,
                schedulerConfig.Mode,
            });
        if (!directPlans) {
            std::cerr << "comparison direct partition failed: "
                      << directPlans.GetError().Code() << '\n';
            return fail();
        }
        ActiveExecutionSet directExecution;
        directExecution.PlanGeneration = 3;
        for (const auto& plan : directPlans.Value()) {
            auto compiled = executor.Compile(plan);
            if (!compiled) {
                std::cerr << "comparison direct compile failed: "
                          << compiled.GetError().Code() << '\n';
                return fail();
            }
            directExecution.Partitions.push_back(compiled.Value());
        }
        auto directOrder = executor.PrepareExecutionOrder(directExecution);
        if (!directOrder) {
            std::cerr << "comparison direct order preparation failed: "
                      << directOrder.GetError().Code() << '\n';
            return fail();
        }
        const auto directOnce = [&] {
            auto report = executor.Execute(directExecution, {});
            const bool valid = !report.CoreFatal && report.Failed == 0 &&
                report.Executed == commands && report.StopReason == ExecutionStopReason::None;
            if (!valid) {
                std::cerr << "comparison direct Execute invalid: executed=" << report.Executed
                          << " expected=" << commands << " failed=" << report.Failed
                          << " coreFatal=" << report.CoreFatal << " reason="
                          << ExecutionStopReasonName(report.StopReason) << '\n';
            }
            return valid;
        };
        for (std::size_t index = 0; index < 5; ++index) {
            if (!directOnce()) return fail();
        }
        if (!ValidRun(scheduler.Run(5), 5, commands)) return fail();

        ScenarioResult::ExecutionComparison comparison;
        comparison.EpochsPerWindow = comparisonEpochs;
        for (std::size_t window = 0; window < 3; ++window) {
            for (std::size_t step = 0; step < 3; ++step) {
                const auto arm = (window + step) % 3;
                const auto begin = Clock::now();
                if (arm == 0) {
                    for (std::size_t epoch = 0; epoch < comparisonEpochs; ++epoch) {
                        if (!ValidRun(scheduler.Run(1), 1, commands)) return fail();
                    }
                } else if (arm == 1) {
                    if (!ValidRun(scheduler.Run(comparisonEpochs), comparisonEpochs, commands)) return fail();
                } else {
                    for (std::size_t epoch = 0; epoch < comparisonEpochs; ++epoch) {
                        if (!directOnce()) return fail();
                    }
                }
                comparison.WindowNsPerEpoch[arm].push_back(
                    Ns(Clock::now() - begin) / comparisonEpochs);
            }
        }
        result.Comparison = std::move(comparison);
    }

    trace.Begin("reuse_submit");
    auto secondPlan = MakeSnapshot(modulePackages, 2, 1);
    auto secondTicket = secondPlan ? scheduler.SubmitPlan(secondPlan)
                                   : Result<ExecutionBuildTicket>::Failure(
                                       "benchmark.plan_creation_failed",
                                       "Could not create the benchmark reuse plan.");
    if (!secondTicket) {
        std::cerr << "comparison reuse submit failed: "
                  << secondTicket.GetError().Code() << '\n';
        return fail();
    }
    trace.End("reuse_submit");
    trace.Begin("reuse_wait");
    const auto secondStatus = waitForBuild(secondTicket.Value());
    trace.End("reuse_wait");
    if (secondStatus.State != ExecutionBuildState::Ready) {
        std::cerr << "comparison reuse build was not ready\n";
        return fail();
    }
    result.PlannedPartitions = secondStatus.PlannedPartitions;
    result.CompiledPartitions = secondStatus.CompiledPartitions;
    result.ReusedPartitions = secondStatus.ReusedPartitions;
    trace.Begin("reuse_cancel");
    scheduler.CancelBuild(secondTicket.Value());
    trace.End("reuse_cancel");
    result.Valid = true;
    trace.Begin("owners_exit");
    return result;
}

void Emit(
    std::ostream& output,
    const BenchmarkMetadata& metadata,
    std::size_t scenarioIndex,
    const Scenario& scenario,
    const ScenarioResult& result) {
    output << "{\"schema_version\":2"
           << ",\"run_id\":\"" << JsonEscape(metadata.RunId) << '"'
           << ",\"timestamp_unix_ns\":" << metadata.TimestampUnixNs
           << ",\"git_commit\":\"" << JsonEscape(metadata.GitCommit) << '"'
           << ",\"source_dirty\":"
           << (metadata.SourceDirty ? "true" : "false")
           << ",\"build_config\":\""
           << JsonEscape(metadata.BuildConfig) << '"'
           << ",\"compiler_id\":\""
           << JsonEscape(metadata.CompilerId) << '"'
           << ",\"compiler_version\":\""
           << JsonEscape(metadata.CompilerVersion) << '"'
           << ",\"standard_library\":\""
           << JsonEscape(metadata.StandardLibrary) << '"'
           << ",\"onetbb_compiled_product\":\""
           << JsonEscape(metadata.OneTbbCompiledProduct) << '"'
           << ",\"onetbb_compiled_interface\":"
           << metadata.OneTbbCompiledInterface
           << ",\"onetbb_runtime_product\":\""
           << JsonEscape(metadata.OneTbbRuntimeProduct) << '"'
           << ",\"onetbb_runtime_interface\":"
           << metadata.OneTbbRuntimeInterface
           << ",\"warmup\":" << metadata.Warmup
           << ",\"samples\":" << metadata.Samples
           << ",\"scenario_index\":" << scenarioIndex
           << ",\"scenario_count\":" << metadata.ScenarioCount
           << ",\"layers\":" << scenario.Layers
           << ",\"commands\":" << scenario.Commands
           << ",\"modules\":" << scenario.Modules
           << ",\"mutation\":\"" << scenario.Mutation << '"'
           << ",\"build_ns_p50\":" << result.BuildP50
           << ",\"build_ns_p95\":" << result.BuildP95
           << ",\"build_ns_p99\":" << result.BuildP99
           << ",\"partition_ns_p50\":" << result.PartitionP50
           << ",\"partition_ns_p95\":" << result.PartitionP95
           << ",\"partition_ns_p99\":" << result.PartitionP99
           << ",\"compile_ns_p50\":" << result.CompileP50
           << ",\"compile_ns_p95\":" << result.CompileP95
           << ",\"compile_ns_p99\":" << result.CompileP99
           << ",\"cache_hit_ratio\":" << std::fixed
           << std::setprecision(4) << result.CacheHitRatio
           << ",\"planned_partitions\":" << result.PlannedPartitions
           << ",\"compiled_partitions\":" << result.CompiledPartitions
           << ",\"reused_partitions\":" << result.ReusedPartitions
           << ",\"zero_update_epoch_ns_p50\":" << result.ZeroEpochP50
           << ",\"zero_update_epoch_ns_p95\":" << result.ZeroEpochP95
           << ",\"zero_update_epoch_ns_p99\":" << result.ZeroEpochP99
           << ",\"epoch_boundary_ns_p99\":" << result.BoundaryP99;
    if (result.Comparison) {
        output << ",\"execution_comparison\":{\"epochs_per_window\":"
               << result.Comparison->EpochsPerWindow;
        const std::array<std::string_view, 3> names{
            "repeated_run1", "continuous_run_n", "direct_executor"};
        for (std::size_t arm = 0; arm < names.size(); ++arm) {
            output << ",\"" << names[arm] << "_window_ns_per_epoch\":[";
            const auto& windows = result.Comparison->WindowNsPerEpoch[arm];
            for (std::size_t index = 0; index < windows.size(); ++index) {
                if (index != 0) output << ',';
                output << windows[index];
            }
            output << ']';
        }
        output << '}';
    }
    output << "}\n" << std::flush;
}

void EmitScenarioDescription(
    std::ostream& output,
    std::size_t index,
    std::size_t count,
    const Scenario& scenario) {
    output << "{\"schema_version\":1"
           << ",\"scenario_index\":" << index
           << ",\"scenario_count\":" << count
           << ",\"layers\":" << scenario.Layers
           << ",\"commands\":" << scenario.Commands
           << ",\"modules\":" << scenario.Modules
           << ",\"mutation\":\"" << scenario.Mutation << "\"}\n";
}

}  // namespace

int main(int argc, char** argv) {
    bool full = false;
    bool minimal = false;
    bool listScenarios = false;
    bool overwrite = false;
    bool tracePhases = false;
    bool compareExecution = false;
    bool comparisonEpochsSpecified = false;
    std::size_t comparisonEpochs = 128;
    std::optional<std::size_t> selectedScenario;
    std::string outputPath;
    std::size_t warmup = 5;
    std::size_t samples = 30;
    const auto parseCount = [](std::string_view value, std::size_t& output) {
        if (value.empty()) return false;
        const auto* first = value.data();
        const auto* last = first + value.size();
        const auto parsed = std::from_chars(first, last, output);
        return parsed.ec == std::errc{} && parsed.ptr == last && output != 0;
    };
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--full") {
            full = true;
        } else if (argument == "--minimal") {
            minimal = true;
        } else if (argument == "--trace-phases") {
            tracePhases = true;
        } else if (argument == "--compare-execution") {
            compareExecution = true;
        } else if (argument == "--compare-epochs" && index + 1 < argc) {
            if (!parseCount(argv[++index], comparisonEpochs)) {
                std::cerr << "--compare-epochs requires a positive integer\n";
                return 2;
            }
            comparisonEpochsSpecified = true;
        } else if (argument == "--scenario-index" && index + 1 < argc) {
            const std::string_view value(argv[++index]);
            std::size_t selected = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), selected);
            if (selectedScenario || value.empty() || parsed.ec != std::errc{} ||
                parsed.ptr != value.data() + value.size()) {
                std::cerr << "--scenario-index requires one nonnegative integer\n";
                return 2;
            }
            selectedScenario = selected;
        } else if (argument == "--list-scenarios") {
            listScenarios = true;
        } else if (argument == "--overwrite") {
            overwrite = true;
        } else if (argument == "--output" && index + 1 < argc) {
            outputPath = argv[++index];
        } else if (argument == "--warmup" && index + 1 < argc) {
            if (!parseCount(argv[++index], warmup)) {
                std::cerr << "--warmup requires a positive integer\n";
                return 2;
            }
        } else if (argument == "--samples" && index + 1 < argc) {
            if (!parseCount(argv[++index], samples)) {
                std::cerr << "--samples requires a positive integer\n";
                return 2;
            }
        } else {
            std::cerr << "usage: system_host_benchmark [--full|--minimal] [--output path]"
                         " [--overwrite] [--warmup count] [--samples count]"
                         " [--list-scenarios] [--scenario-index index] [--trace-phases]"
                         " [--compare-execution [--compare-epochs count]]\n";
            return 2;
        }
    }

    const auto contractScenarios = MakeScenarios(true);
    if ((full && minimal) || (minimal && (selectedScenario || listScenarios)) ||
        (compareExecution && (full || listScenarios || tracePhases || comparisonEpochs > 10000)) ||
        (!compareExecution && comparisonEpochsSpecified) ||
        (selectedScenario && (full || listScenarios || *selectedScenario >= contractScenarios.size())) ||
        samples > std::numeric_limits<std::size_t>::max() - warmup) {
        std::cerr << "invalid scenario selection or iteration count\n";
        return 2;
    }
    if (contractScenarios.size() != 27 ||
        !HasUniqueScenarios(contractScenarios)) {
        std::cerr << "benchmark scenario contract is not the expected unique 27-case matrix\n";
        return 2;
    }
    if (listScenarios) {
        for (std::size_t index = 0; index < contractScenarios.size(); ++index) {
            EmitScenarioDescription(
                std::cout,
                index,
                contractScenarios.size(),
                contractScenarios[index]);
        }
        return 0;
    }

    const auto timestampUnixNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    BenchmarkMetadata metadata;
    metadata.TimestampUnixNs = timestampUnixNs;
    metadata.RunId = MakeRunId(timestampUnixNs);
    metadata.Warmup = warmup;
    metadata.Samples = samples;
    const auto scenarios = minimal ? std::vector<Scenario>{{1, 1, 1, "none"}} :
        selectedScenario ? std::vector<Scenario>{contractScenarios[*selectedScenario]} :
        full ? contractScenarios : MakeScenarios(false);
    metadata.ScenarioCount = scenarios.size();

    if (full && outputPath.empty()) {
        const auto executable = std::filesystem::absolute(argv[0]);
        auto directory = ReserveOutputDirectory(
            executable.parent_path().parent_path() / "benchmarks",
            metadata.RunId);
        if (!directory.has_value()) {
            std::cerr << "could not reserve a unique benchmark output directory\n";
            return 2;
        }
        outputPath = (*directory / "system_host.jsonl").string();
    }
    std::ofstream file;
    std::ostream* output = &std::cout;
    if (!outputPath.empty()) {
        const auto path = std::filesystem::path(outputPath);
        if (!overwrite && std::filesystem::exists(path)) {
            std::cerr << "benchmark output already exists; pass --overwrite to replace it\n";
            return 2;
        }
        if (!path.parent_path().empty()) {
            std::filesystem::create_directories(path.parent_path());
        }
        file.open(outputPath, std::ios::trunc);
        if (!file) return 2;
        output = &file;
        std::cerr << "benchmark_output="
                  << std::filesystem::absolute(outputPath).string() << '\n';
    }
    for (std::size_t index = 0; index < scenarios.size(); ++index) {
        const auto& scenario = scenarios[index];
        PhaseTrace trace{tracePhases, index, selectedScenario ? selectedScenario :
            full ? std::optional<std::size_t>{index} : std::nullopt};
        trace.Write("scenario", "start");
        const auto result = RunScenario(
            scenario.Layers,
            scenario.Commands,
            scenario.Modules,
            scenario.Mutation,
            warmup,
            samples,
            compareExecution ? comparisonEpochs : 0,
            trace);
        // RunScenario has returned, so all of its local owners are destroyed.
        trace.End("owners_exit");
        trace.Write("scenario", result.Valid ? "complete" : "failed");
        if (!result.Valid) {
            std::cerr << "benchmark scenario failed: layers="
                      << scenario.Layers
                      << " commands=" << scenario.Commands
                      << " modules=" << scenario.Modules
                      << " mutation=" << scenario.Mutation << '\n';
            return 1;
        }
        Emit(*output, metadata, index, scenario, result);
    }
    return 0;
}
