#include "Source.h"
#include <array>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

namespace {
using namespace tye;
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(std::string(message)); }
template<class T> T Take(Result<T> result) {
    if (!result) throw std::runtime_error(std::string(std::string(result.GetError().Code()) + ": " + std::string(result.GetError().Message())));
    return std::move(result).Value();
}
struct Producer {
    unsigned Lane; bool Submitted = false;
    std::optional<AsyncWorkContext> Escaped;
    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext& command) {
        if (Escaped) Check(!Escaped->IsLive() && !Escaped->Occurrence(TEST_TRIGGER), "SDK callback escaped");
        if (Submitted) return CommandResult::Success();
        auto context = Take(command.Work());
        Check(!context.Occurrence(TEST_TRIGGER), "Producer acquired Target-only table");
        TyeWorkSourceV1 source{}; Check(TriggerSourceCreate(Lane, &source), "source create");
        // Failed Arm retains the exact module owner; it must not call Release.
        auto rejected = context.ArmSource(TEST_TRIGGER, source, UINT64_MAX);
        Check(!rejected, "overflow work budget accepted");
        auto armed = context.ArmSource(TEST_TRIGGER, source, 256);
        if (!armed) { TriggerSourceDiscard(source.Context); Take(std::move(armed)); }
        Submitted = true; Escaped = context;
        TriggerTrace("armed", Lane, armed.Value().Sequence);
        Check(TriggerSourceStart(source.Context, &armed.Value()), "source start");
        return CommandResult::Success();
    }
};
struct Target {
    unsigned Lane;
    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext& command) {
        auto context = Take(command.Work());
        auto occurrence = Take(context.Occurrence(TEST_TRIGGER));
        const auto again = Take(context.Occurrence(TEST_TRIGGER));
        Check(!std::memcmp(&occurrence, &again, sizeof(again)), "Target occurrence changed");
        auto claim = Take(context.Claim(TEST_TRIGGER, occurrence.Sequence));
        Check(bool(context.Abort(claim)), "abort");
        Check(Take(context.Occurrence(TEST_TRIGGER)).Sequence == occurrence.Sequence, "abort changed sequence");
        claim = Take(context.Claim(TEST_TRIGGER, occurrence.Sequence));
        if (occurrence.Terminal == TYE_ABI_ASYNC_TERMINAL_COMPLETED) {
            auto result = Take(context.BorrowResult(occurrence.Result, TEST_RESULT, 1));
            uint64_t value = 0;
            Check(result.Size == sizeof(value) && result.Sequence == occurrence.Sequence, "Result identity");
            std::memcpy(&value, result.Data, sizeof(value));
            Check(value == 40 + Lane, "cross-lane Result");
            Check(bool(context.ReleaseResult(result.Borrow)), "Result release");
        }
        Check(bool(context.Commit(claim)), "commit");
        Check(!context.Occurrence(TEST_TRIGGER), "committed occurrence query");
        TriggerTrace("target", Lane, occurrence.Terminal);
        return CommandResult::Success();
    }
};
class Control {
    SystemHost<WorldCommand> Root, First, Second;
public:
    explicit Control(const abi::ObjectHostContext& context)
        : Root("TriggerRoot", {context.Owner, context.CodeGeneration}),
          First("TriggerFirst", {context.Owner, context.CodeGeneration}),
          Second("TriggerSecond", {context.Owner, context.CodeGeneration}) {
        TriggerTrace("construct", 0, 1);
        Check(bool(First.Connect(Root)) && bool(Second.Connect(Root)), "source topology");
        unsigned lane = 0;
        for (auto* host : {&First, &Second}) {
            ++lane; const auto release = CheckPoint::Named("installed.trigger.release");
            auto update = host->BeginUpdate();
            Check(bool(update.DeclareCheckPoint({release, {}, {}})), "release point");
            const auto producer = Take(update.Bind<Producer>({"Producer", ExecutionAffinity::AnyWorker, {release}, {}}, Producer{lane, false, {}}));
            const auto target = Take(update.Bind<Target>({"Target", ExecutionAffinity::AnyWorker, {}, {release}}, Target{lane}));
            Check(bool(update.DeclareTrigger({TEST_TRIGGER, producer, release, {{target, TriggerTargetPolicy::ObserveTerminal}}, 1})), "Trigger declaration");
            Check(bool(update.Commit()), "Plan commit");
        }
    }
    ISystemHost& GetSystemHost() noexcept { return Root; }
    uint32_t BindControl(const abi::ControlBindContext&, abi::ModuleError*) noexcept { return 1; }
    uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&, abi::ModuleError*) noexcept { return 1; }
    uint32_t CommitQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
    uint32_t AbortQuiesce(abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept { return 1; }
};
constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> Services{};
constexpr std::array<abi::DataTypeDescriptor, 0> Data{};
constexpr std::array Controls{abi::MakeHostInjectedControlDescriptor<Control>(MakeTypeId("test.trigger.sdk.control"),
    {"Trigger", 7}, UINT64_C(0x763485))};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array Loaders{abi::ResourceLoaderDescriptor{0x4141, 0x4242,
    {"User loader", 11}, 3, TEST_LOADER_CONTRACT}};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};
constexpr std::array<abi::StringView, 5> Required{{{"work-token", 10}, {"trigger", 7}, {"completion-adapter", 18},
    {"trigger-occurrence", 18}, {"result-borrow", 13}}};
const auto Descriptor = [] {
    auto d = abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,
        {"test.trigger.sdk", 16}, {"Trigger SDK", 11}, {"1.0.0", 5}, Dependencies, Services, Data, Controls, Launchers, Loaders, Capabilities);
    d.AsyncPresent = 1; d.Async = abi::MakeDefaultAsyncCapability();
    d.Async.RequiredFeatures = Required.data(); d.Async.RequiredFeatureCount = Required.size(); d.Async.SynchronousFallback = 0;
    d.Async.MaxAdmittedTasks = 8; d.Async.MaxExecutingTasks = 2; d.Async.MaxNestedDepth = 2;
    d.Async.WorkBudgetBytes = 4096; d.Async.ResultBudgetBytes = 128;
    static const auto requests = abi::AuthorHostRequests(d.Async);
    d.HostRequests = requests.data(); d.HostRequestCount = requests.size();
    return d;
}();
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)
