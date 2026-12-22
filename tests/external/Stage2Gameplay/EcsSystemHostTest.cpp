#include <Ecs/include/Support/tye/ecs/EcsSystemHost.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/coreOnly/tye/world/OwnedSourceSnapshot.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace tye;

constexpr ModuleGenerationOwner Owner{{24, 2}, 7};
constexpr WorldHandle WorldId{3, 5};
constexpr SchedulerScopeId Scope{MakeTypeId("test.ecs.systems.scope"), 1, 1};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Fixture final {
    ecs::EcsControlApi Api{};
    std::array<std::uint32_t, 16> Calls{};
    std::uint32_t Count = 0;
    std::uint32_t Declares = 0;
    std::uint32_t Resolves = 0;
    std::uint32_t Ends = 0;

    Fixture() {
        Api.GetWorld = [](void* instance) noexcept { return instance; };
    }

    abi::ControlAccessHostApi Controls() noexcept {
        return {
            .StructSize = sizeof(abi::ControlAccessHostApi),
            .InterfaceVersion = abi::ControlAccessHostApiVersion,
            .ProviderIdentity = 41,
            .Context = this,
            .Declare = [](void* raw, const abi::ControlAccessRequest* request,
                          abi::ControlAccessToken* token,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                auto& self = *static_cast<Fixture*>(raw);
                if (!request || !token || request->World != WorldId ||
                    request->Access != abi::AccessMode::Write ||
                    request->Type != ecs::EcsControlApi::TyeControlType)
                    return 0;
                ++self.Declares;
                *token = {1, 1};
                return 1;
            },
            .Resolve = [](void* raw, abi::ControlAccessToken token,
                          const abi::ExecutionContextIdentity* execution,
                          abi::ControlAccessView* view,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                auto& self = *static_cast<Fixture*>(raw);
                if (!view || !execution || !execution->IsValid() ||
                    token.Id != 1) return 0;
                ++self.Resolves;
                *view = {
                    .StructSize = sizeof(abi::ControlAccessView),
                    .Token = {2, 1}, .Owner = Owner,
                    .Interface = &self.Api, .Instance = &self,
                    .InterfaceVersion = ecs::EcsControlApi::TyeInterfaceVersion,
                    .InterfaceSize = sizeof(ecs::EcsControlApi),
                    .ContractHash = ecs::EcsControlApi::TyeContractHash};
                return 1;
            },
            .Release = [](void*, abi::ControlAccessToken,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                return 1;
            },
            .QueryOwner = [](void*, abi::ControlAccessToken token,
                             ModuleGenerationOwner* owner,
                             abi::ModuleError*) noexcept -> std::uint32_t {
                if (!token.IsValid() || !owner) return 0;
                *owner = Owner;
                return 1;
            },
            .EndExecution = [](void* raw,
                               const abi::ExecutionContextIdentity*) noexcept {
                ++static_cast<Fixture*>(raw)->Ends;
            },
        };
    }
};

struct SystemState final {
    std::uint32_t Number;
    bool Fail = false;
    bool Throw = false;
};

struct NoopCommand final {
    Result<void> Bind(CommandBindContext&) {
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext&) noexcept {
        return CommandResult::Success();
    }
};

ecs::EcsSystem MakeSystem(std::uint32_t number,
                          std::shared_ptr<SystemState> state) {
    return {
        MakeTypeId(number == 1 ? "test.ecs.system.one" :
                   number == 2 ? "test.ecs.system.two" :
                                 "test.ecs.system.three"),
        "System", Owner, std::move(state),
        [](void* raw, const ecs::EcsRunContext& context) -> CommandResult {
            auto& state = *static_cast<SystemState*>(raw);
            auto& fixture = *static_cast<Fixture*>(context.World());
            if (state.Throw) throw std::runtime_error("callback failure");
            if (fixture.Count >= fixture.Calls.size())
                return CommandResult::Fatal("test.call_overflow", "Too many calls.");
            fixture.Calls[fixture.Count++] = state.Number;
            if (state.Fail)
                return CommandResult::Failure(
                    Severity::RecoverableError, "test.system_failed",
                    "System requested failure.");
            return CommandResult::Success();
        }};
}

CommandResult RunNode(const CommandPackage<WorldCommand>& package,
                      std::uint64_t epoch) {
    const auto found = std::find_if(
        package.Nodes.begin(), package.Nodes.end(), [](const auto& node) {
            return node.Command.Name == "Ecs.Systems";
        });
    Check(found != package.Nodes.end(), "Missing aggregate DAG node.");
    const auto& node = *found;
    const abi::ExecutionContextIdentity execution{
        .ExecutionSet = 1, .Epoch = epoch,
        .CommandHost = node.Id.Origin.Host,
        .CommandSlot = node.Id.Origin.Slot,
        .CommandGeneration = node.Id.Origin.Generation};
    auto run = detail::CommandRunContextHostAccess::Create(
        node.Id.Origin, node.Command.Contexts, execution,
        {1, 1, Owner, WorldId});
    auto result = node.Command.Invoke(node.Command.Instance.get(), run);
    detail::CommandRunContextHostAccess::EndControls(run);
    return result;
}

void TestAggregate() {
    Fixture fixture;
    int manager = 1;
    StaticContext statics(
        &manager, [](void*, WorldHandle world) noexcept {
            return world == WorldId;
        }, [](void*, WorldHandle) noexcept { return Scope; },
        fixture.Controls());
    WorldContext world(statics, WorldId);
    WorldSystemHost root("Test.Ecs.Root", world, Scope);
    ecs::EcsSystemHost systems("Test.Ecs.Systems", Owner);
    Check(static_cast<bool>(systems.Connect(root)) &&
          static_cast<bool>(systems.ProvideContext(world)),
          "ECS aggregate host could not connect to World graph.");
    auto first = std::make_shared<SystemState>(SystemState{1});
    auto second = std::make_shared<SystemState>(SystemState{2});
    Check(static_cast<bool>(systems.Publish(
              {MakeSystem(1, first), MakeSystem(2, second)})),
          "Initial ECS system publication failed.");
    auto anchors = systems.BeginUpdate();
    auto before = anchors.Bind<NoopCommand>(
        CommandSpec{.Name = "Before.Ecs.Systems",
                    .Before = {ecs::SystemsEntryCheckPoint}});
    auto after = anchors.Bind<NoopCommand>(
        CommandSpec{.Name = "After.Ecs.Systems",
                    .After = {ecs::SystemsExitCheckPoint}});
    Check(before && after && anchors.Commit(),
          "CheckPoint boundary fixture could not publish.");
    HostBuildContext unpinnedBuild;
    const auto unpinned = root.BuildErased(unpinnedBuild);
    Check(!unpinned && unpinned.GetError().Code() ==
              "ecs.system_host_lifetime_missing",
          "Unpinned callback code entered the DAG.");
    HostBuildContext deferredBuild;
    deferredBuild.DeferCommandBindingsForAbiExport();
    auto deferred = systems.BuildCAbiPackage(deferredBuild);
    Check(static_cast<bool>(deferred),
          "Module-side deferred snapshot required a loader pin too early.");

    auto lifetime = std::make_shared<int>(1);
    systems.SetCodeLifetime(lifetime);
    HostBuildContext build;
    auto built = root.BuildErased(build);
    Check(built && built.Value().As<WorldCommand>(),
          "Pinned ECS aggregate could not build.");
    const auto old = *built.Value().As<WorldCommand>();
    const auto scopedEntry = ScopedCheckPoint{
        systems.Id(), ecs::SystemsEntryCheckPoint.Id};
    const auto scopedExit = ScopedCheckPoint{
        systems.Id(), ecs::SystemsExitCheckPoint.Id};
    Check(old.Nodes.size() == 3 && old.CheckPoints.size() == 2 &&
          std::any_of(old.CheckPoints.begin(), old.CheckPoints.end(),
              [&](const auto& point) { return point.Point == scopedEntry; }) &&
          std::any_of(old.CheckPoints.begin(), old.CheckPoints.end(),
              [&](const auto& point) { return point.Point == scopedExit; }),
          "ECS aggregate CheckPoints were not host-scoped.");
    HostBuildContext abiBuild;
    auto abiPackage = root.BuildCAbiPackage(abiBuild);
    Check(static_cast<bool>(abiPackage),
          "ECS aggregate could not normalize into a Scheduler package.");
    Executor executor;
    auto compiled = executor.Compile(abiPackage.Value(),
                                     AmbiguousAccessPolicy::Reject, false,
                                     ExecutionMode::StrictStable);
    Check(static_cast<bool>(compiled),
          "ECS aggregate CheckPoint interval did not compile.");
    const auto order = compiled.Value().StrictOrder();
    const auto findOrder = [&](LogicalCommandId id) {
        const auto found = std::find_if(order.begin(), order.end(),
            [&](const auto& node) { return node.Origin == id; });
        return static_cast<std::size_t>(found - order.begin());
    };
    const auto aggregate = std::find_if(old.Nodes.begin(), old.Nodes.end(),
        [](const auto& node) { return node.Command.Name == "Ecs.Systems"; });
    Check(aggregate != old.Nodes.end() &&
          findOrder(before.Value().Id) < findOrder(aggregate->Id.Origin) &&
          findOrder(aggregate->Id.Origin) < findOrder(after.Value().Id),
          "Entry/Exit did not order the aggregate between boundary nodes.");
    Check(old.Accesses.size() == 1 && fixture.Declares == 1 &&
          old.Accesses.front().Mode == CommandAccessMode::Write,
          "Aggregate did not bind one ECS Control exclusive access.");
    Check(RunNode(old, 1).Succeeded && RunNode(old, 2).Succeeded &&
          fixture.Count == 4 && fixture.Calls[0] == 1 &&
          fixture.Calls[1] == 2 && fixture.Calls[2] == 1 &&
          fixture.Calls[3] == 2 && fixture.Resolves == 2 &&
          fixture.Ends == 2,
          "Published order or multi-Epoch lease reuse failed.");

    const auto duplicate = systems.Publish(
        {MakeSystem(1, first), MakeSystem(1, first)});
    Check(!duplicate && duplicate.GetError().Code() ==
              "ecs.system_registration_invalid" &&
          RunNode(old, 3).Succeeded && fixture.Calls[4] == 1 &&
          fixture.Calls[5] == 2,
          "Rejected candidate changed the old graph.");
    auto foreign = MakeSystem(3, std::make_shared<SystemState>(SystemState{3}));
    foreign.Owner.CodeGeneration++;
    Check(!systems.Publish({std::move(foreign)}),
          "Foreign-generation callback entered the aggregate.");

    second->Fail = true;
    Check(!RunNode(old, 4).Succeeded && fixture.Count == 8,
          "Internal failure did not terminate the aggregate.");
    second->Fail = false;
    first->Throw = true;
    const auto thrown = RunNode(old, 5);
    Check(!thrown.Succeeded && thrown.Code() == "ecs.system_callback_failed" &&
          fixture.Count == 8,
          "Callback exception escaped or later system still ran.");
    first->Throw = false;

    auto third = std::make_shared<SystemState>(SystemState{3});
    Check(static_cast<bool>(systems.Publish({MakeSystem(3, third)})),
          "Replacement ECS system snapshot failed.");
    HostBuildContext replacementBuild;
    auto replacement = root.BuildErased(replacementBuild);
    Check(replacement && replacement.Value().As<WorldCommand>() &&
          RunNode(*replacement.Value().As<WorldCommand>(), 6).Succeeded &&
          fixture.Calls[8] == 3 &&
          RunNode(old, 7).Succeeded && fixture.Calls[9] == 1 &&
          fixture.Calls[10] == 2,
          "Candidate publication did not preserve the old immutable snapshot.");

    ecs::EcsSystemHost sibling("Test.Ecs.Sibling", Owner);
    Check(static_cast<bool>(sibling.Connect(root)) &&
          static_cast<bool>(sibling.ProvideContext(world)) &&
          static_cast<bool>(sibling.Publish({})),
          "Second ECS aggregate in the same World failed to publish.");
    sibling.SetCodeLifetime(lifetime);
    HostBuildContext siblingBuild;
    auto twoHosts = root.BuildErased(siblingBuild);
    Check(twoHosts && twoHosts.Value().As<WorldCommand>(),
          "Same-named CheckPoints from two Hosts collided.");
    const auto& points = twoHosts.Value().As<WorldCommand>()->CheckPoints;
    Check(std::any_of(points.begin(), points.end(), [&](const auto& point) {
              return point.Point == ScopedCheckPoint{
                  sibling.Id(), ecs::SystemsEntryCheckPoint.Id};
          }) &&
          std::any_of(points.begin(), points.end(), [&](const auto& point) {
              return point.Point == scopedEntry;
          }),
          "CheckPoint identities lost their source Host scope.");

    std::atomic_uint32_t rejectedPublishes{0};
    const auto publishRepeatedly = [&](std::uint32_t number) {
        auto state = std::make_shared<SystemState>(SystemState{number});
        for (std::uint32_t index = 0; index < 32; ++index) {
            if (!systems.Publish({MakeSystem(number, state)}))
                rejectedPublishes.fetch_add(1, std::memory_order_relaxed);
        }
    };
    std::thread firstPublisher(publishRepeatedly, 1);
    std::thread secondPublisher(publishRepeatedly, 2);
    firstPublisher.join();
    secondPublisher.join();
    HostBuildContext concurrentBuild;
    auto afterConcurrentPublish = root.BuildErased(concurrentBuild);
    Check(rejectedPublishes.load(std::memory_order_relaxed) == 0 &&
          afterConcurrentPublish &&
          afterConcurrentPublish.Value().As<WorldCommand>() &&
          afterConcurrentPublish.Value().As<WorldCommand>()->Nodes.size() == 4,
          "Concurrent candidate publication lost the aggregate Command.");
}

void TestBridgeCaptureRequiresHostOwners() {
    ecs::EcsSystemHost systems("Test.Ecs.Bridge", Owner);
    auto state = std::make_shared<SystemState>(SystemState{1});
    Check(static_cast<bool>(systems.Publish({MakeSystem(1, state)})),
          "Bridge source did not publish its ECS system.");
    abi::CAbiCppSystemHostBridge bridge;
    TyeObjectPlanSourceV1 source{};
    TyeAbiModuleError error{};
    Check(bridge.Export(systems, source, &error) != 0,
          "ECS Host could not export its real C ABI plan source.");
    TyePlanViewV1 borrowed{};
    Check(source.Snapshot(source.Header.Context, 1, TYE_PLAN_VIEW_HASH,
                          &borrowed, sizeof(borrowed), &error) != 0,
          "ECS C ABI bridge could not snapshot before loader pin injection.");

    auto policy = BudgetLedgerConfig::Defaults();
    auto ledger = BudgetLedger::Create(policy);
    Check(static_cast<bool>(ledger), "Host budget fixture was unavailable.");
    auto budget = std::make_shared<ModulePlanBudgetState>();
    budget->Ledger = ledger.Value().get();
    budget->Policy = policy;
    budget->Owner = {MakeTypeId("test.ecs.bridge.budget"), 1, 1};
    auto object = std::make_shared<int>(2);
    auto code = std::make_shared<int>(3);
    const auto missingCode = OwnedSourceSnapshot<TyePlanViewV1>::Copy(
        borrowed, budget, object, {});
    Check(!missingCode && missingCode.GetError().Code() ==
              "module.plan_budget_required",
          "Host capture accepted an ABI snapshot without its DSO code owner.");
    budget->Policy.PlanSourceBytes = 1;
    const auto undersized = OwnedSourceSnapshot<TyePlanViewV1>::Copy(
        borrowed, budget, object, code);
    Check(!undersized && undersized.GetError().Code() == "module.plan_capacity",
          "Host capture accepted an ABI snapshot without sufficient budget.");
    source.ReleaseSnapshot(source.Header.Context, &borrowed);
}

}  // namespace

int main() {
    try {
        TestAggregate();
        TestBridgeCaptureRequiresHostOwners();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_ecs_system_host: %s\n", error.what());
        return 1;
    }
}
