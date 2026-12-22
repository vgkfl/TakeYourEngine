#include "EcsWorld.hpp"
#include <ProjectComponentTraits.generated.hpp>
#include <Ecs/include/Support/tye/ecs/EcsMarkers.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>

extern "C" std::uint32_t Stage2MarkerCQuery(const TyeEcsQueryApiV1*, void*, std::uint64_t);
namespace marker_test { struct UnregisteredMarker {}; }
namespace tye::ecs {
template<> struct EcsComponentTraits<marker_test::UnregisteredMarker> {
    static constexpr TypeId Type = MakeTypeId("test.unregistered.marker");
    static constexpr std::uint64_t LayoutHash = 91;
    static constexpr std::uint32_t Version = 1;
};
}

namespace {
using namespace tye;
using namespace marker_test;
template<class T> using Def = generated_component_data::Definition<T>;

void Check(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string(message));
}
template<class T> ecs::ComponentType Type() {
    if constexpr (Def<T>::Marker)
        return ecs::MakeMarkerType<T>(Def<T>::Type, Def<T>::Layout, 1,
            Def<T>::Kind, Def<T>::StableName, Def<T>::Name);
    else {
        auto type = ecs::MakeComponentType<T, Def<T>>(Def<T>::Type, Def<T>::Layout, 1,
            ecs::ComponentSnapshotMode::StableFields);
        type.StableName = Def<T>::StableName;
        type.DisplayName = Def<T>::Name;
        return type;
    }
}
const std::array Catalog{Type<Position>(), Type<Player>(), Type<Selected>(),
                         Type<Solid>(), Type<Hidden>()};
bool Has(const ecs::World& world, TypeId type, TyeEcsEntityV1 entity) {
    std::uint32_t present = 55;
    Check(world.Contains(type, entity, &present) == TYE_ECS_OK_V1, "Contains failed");
    return present != 0;
}
std::uint32_t Rows(const ecs::World& world, std::span<const TyeEcsQueryTermV1> terms,
                   std::uint32_t columns = 0) {
    struct State { std::uint32_t Rows = 0; std::uint32_t Columns; } state{0, columns};
    const auto result = world.VisitReadQuery(terms.data(), terms.size(),
        [](void* raw, const TyeEcsEntityV1* entities, const void* const* values,
           std::uint32_t rows, std::uint32_t count) -> std::uint32_t {
            auto& state = *static_cast<State*>(raw);
            Check(entities && rows && rows <= 64 && count == state.Columns,
                  "query shape incorrect");
            Check(count ? values != nullptr : values == nullptr, "marker fabricated data");
            for (std::uint32_t i = 0; i < rows; ++i) {
                Check(entities[i].Generation != 0, "invalid query entity");
                for (std::uint32_t j = 0; j < count; ++j)
                    Check(values[i * count + j] != nullptr, "missing data column");
            }
            state.Rows += rows;
            return 1;
        }, &state);
    Check(result == TYE_ECS_OK_V1, "query failed");
    return state.Rows;
}

void TestWorld() {
    ecs::World world(4, 7, Catalog);
    std::array<TyeEcsEntityV1, 130> entities{};
    for (std::size_t i = 0; i < entities.size(); ++i) {
        Check(world.QueueCreate({}, &entities[i]) == 0, "create failed");
        const Position value{static_cast<std::uint32_t>(i)};
        Check(world.QueueSetComponent(Def<Position>::Type, entities[i], &value, sizeof(value)) == 0,
              "set data failed");
        Check(world.QueueAddMarker(Def<Player>::Type, entities[i]) == 0, "add tag failed");
        if (i % 2 == 0) Check(world.QueueAddMarker(Def<Solid>::Type, entities[i]) == 0, "layer failed");
        if (i % 3 == 0) Check(world.QueueAddMarker(Def<Hidden>::Type, entities[i]) == 0, "marker failed");
    }
    Check(world.Count() == 0 && world.ComponentCount(Def<Player>::Type) == 0 &&
          world.Capture().empty(), "pending structure became visible");
    Check(world.Commit() == 0 && world.Count() == 130, "commit failed");
    Check(Stage2MarkerCQuery(&ecs::QueryApi(), &world, Def<Player>::Type) == 130,
          "pure C query consumer failed");
    const auto& pool = world.Registry().storage<Player>();
    static_assert(entt::component_traits<Player>::page_size == 0);
    Check(pool.size() == 130 && Catalog[1].ReadAt == nullptr &&
          Catalog[1].Contract.ElementBytes == 0 && Catalog[1].PageSize == 0,
          "empty marker has a payload");
    const std::array markers{TyeEcsQueryTermV1{Def<Player>::Type, TYE_ECS_QUERY_WITH_V1}};
    Check(Rows(world, markers) == 130, "marker-only partial batches lost rows");
    const std::array mixed{TyeEcsQueryTermV1{Def<Position>::Type, TYE_ECS_QUERY_READ_V1},
        TyeEcsQueryTermV1{Def<Solid>::Type, TYE_ECS_QUERY_WITH_V1},
        TyeEcsQueryTermV1{Def<Hidden>::Type, TYE_ECS_QUERY_WITHOUT_V1}};
    Check(Rows(world, mixed, 1) == 43, "mixed filter incorrect");
    const std::array absent{TyeEcsQueryTermV1{Def<Hidden>::Type, TYE_ECS_QUERY_WITHOUT_V1}};
    Check(Rows(world, absent) == 86, "all-negative query incorrect");
    Check(world.VisitReadPage(Def<Player>::Type, true,
        [](void*, const TyeEcsEntityV1*, const void*, std::uint32_t, std::uint32_t) { return 1u; },
        nullptr) == TYE_ECS_INVALID_V1, "value page accepted marker");
    Check(world.QueueSetComponent(Def<Player>::Type, entities[0], &entities[0], 0) ==
          TYE_ECS_INVALID_V1 && world.QueueAddMarker(Def<Position>::Type, entities[0]) ==
          TYE_ECS_INVALID_V1, "marker/value operation mixed");
    const auto readCallback = [](void*, const TyeEcsEntityV1*, const void* const*,
                                 std::uint32_t, std::uint32_t) { return 1u; };
    const std::array invalidValue{TyeEcsQueryTermV1{Def<Player>::Type, TYE_ECS_QUERY_READ_V1}};
    const std::array duplicates{markers[0], markers[0]};
    const std::array wrongRead{TyeEcsQueryTermV1{Def<Position>::Type, TYE_ECS_QUERY_WRITE_V1}};
    Check(world.VisitReadQuery(invalidValue.data(), 1, readCallback, nullptr) == TYE_ECS_INVALID_V1 &&
          world.VisitReadQuery(duplicates.data(), 2, readCallback, nullptr) == TYE_ECS_INVALID_V1 &&
          world.VisitReadQuery(wrongRead.data(), 1, readCallback, nullptr) == TYE_ECS_INVALID_V1,
          "invalid query terms accepted");
    Check(world.VisitWriteQuery(markers.data(), 1,
        [](void*, const TyeEcsEntityV1*, const void* const* values, void* const* writable,
           std::uint32_t rows, std::uint32_t columns) {
            Check(rows && columns == 0 && !values && !writable, "marker query fabricated write pointer");
            return 1u;
        }, nullptr) == 0, "marker write-table query failed");

    Check(world.QueueRemoveComponent(Def<Player>::Type, entities[0]) == 0 &&
          world.QueueAddMarker(Def<Selected>::Type, entities[0]) == 0 &&
          Has(world, Def<Player>::Type, entities[0]) &&
          !Has(world, Def<Selected>::Type, entities[0]), "switch published early");
    Check(world.Commit() == 0 && !Has(world, Def<Player>::Type, entities[0]) &&
          Has(world, Def<Selected>::Type, entities[0]), "switch failed");
    Check(world.QueueAddMarker(Def<Selected>::Type, entities[0]) == 0 && world.Commit() == 0 &&
          world.ComponentCount(Def<Selected>::Type) == 1, "duplicate add not idempotent");

    auto snapshot = world.Capture();
    Check(!snapshot.empty(), "marker snapshot empty");
    Check(world.QueueRemoveComponent(Def<Selected>::Type, entities[0]) == 0 && world.Commit() == 0,
          "remove failed");
    Check(world.Restore(snapshot.data(), snapshot.size()) == 0 &&
          Has(world, Def<Selected>::Type, entities[0]), "marker snapshot roundtrip failed");
    auto truncated = snapshot;
    truncated.pop_back();
    Check(world.Restore(truncated.data(), truncated.size()) != 0 &&
          world.Capture() == snapshot, "truncated restore changed old state");
    auto trailing = snapshot;
    trailing.push_back(0);
    Check(world.Restore(trailing.data(), trailing.size()) != 0 && world.Capture() == snapshot,
          "trailing restore changed old state");
    auto reversed = Catalog;
    std::reverse(reversed.begin(), reversed.end());
    ecs::World reordered(4, 7, reversed);
    Check(reordered.Restore(snapshot.data(), snapshot.size()) == 0,
          "catalog order changed persistent identity");
    ecs::World changedCatalog(4, 7, std::span(Catalog).first(4));
    Check(changedCatalog.Restore(snapshot.data(), snapshot.size()) == TYE_ECS_LAYOUT_V1,
          "deleted type accepted old catalog");
    auto alias = Catalog[1];
    alias.Contract.TypeId = MakeTypeId("test.marker.alias");
    alias.StableName = "test.marker.alias";
    const std::array aliases{Catalog[1], alias};
    bool refused = false;
    try { ecs::World invalid(4, 7, aliases); } catch (const std::invalid_argument&) { refused = true; }
    Check(refused, "one storage published under multiple identities");
    ecs::World other(5, 7, Catalog);
    Check(other.QueueAddMarker(Def<Player>::Type, entities[0]) == TYE_ECS_STALE_V1 &&
          other.Restore(snapshot.data(), snapshot.size()) == TYE_ECS_LAYOUT_V1,
          "cross-World identity accepted");

    struct Mutation { ecs::World* World; TyeEcsEntityV1 Entity; } mutation{&world, entities[0]};
    Check(world.VisitReadQuery(markers.data(), markers.size(),
        [](void* raw, const TyeEcsEntityV1*, const void* const*, std::uint32_t, std::uint32_t) {
            auto& mutation = *static_cast<Mutation*>(raw);
            Check(mutation.World->QueueAddMarker(Def<Player>::Type, mutation.Entity) ==
                  TYE_ECS_INVALID_V1 && mutation.World->Commit() == TYE_ECS_INVALID_V1,
                  "structural mutation accepted during traversal");
            return 0u;
        }, &mutation) == TYE_ECS_ABORTED_V1, "early stop failed");
    Check(world.QueueDestroy(entities[0]) == 0 && world.Commit() == 0 &&
          world.QueueAddMarker(Def<Player>::Type, entities[0]) == TYE_ECS_STALE_V1,
          "stale entity accepted");
    TyeEcsEntityV1 replacement{};
    Check(world.QueueCreate({}, &replacement) == 0 && world.Commit() == 0 &&
          replacement.Slot == entities[0].Slot && replacement.Generation != entities[0].Generation &&
          !Has(world, Def<Selected>::Type, replacement), "slot reuse retained marker");
}

struct FailureData { std::uint32_t Value; };
bool FailSet = false;
void (*OriginalSet)(void*, entt::entity, const void*);
void TestRollback() {
    auto failing = ecs::MakeComponentType<FailureData>(std::numeric_limits<TypeId>::max(), 17, 1,
        ecs::ComponentSnapshotMode::NativeBytes);
    OriginalSet = failing.Set;
    failing.Set = [](void* pool, entt::entity entity, const void* bytes) {
        if (FailSet) throw std::runtime_error("controlled component preparation failure");
        OriginalSet(pool, entity, bytes);
    };
    const std::array catalog{Type<Player>(), Type<Selected>(), failing};
    ecs::World world(4, 7, catalog);
    TyeEcsEntityV1 entity{};
    Check(world.QueueCreate({}, &entity) == 0 &&
          world.QueueAddMarker(Def<Player>::Type, entity) == 0 && world.Commit() == 0, "setup failed");
    const auto before = world.Capture();
    FailureData value{42};
    Check(world.QueueRemoveComponent(Def<Player>::Type, entity) == 0 &&
          world.QueueAddMarker(Def<Selected>::Type, entity) == 0 &&
          world.QueueSetComponent(failing.Contract.TypeId, entity, &value, sizeof(value)) == 0,
          "rollback queue failed");
    FailSet = true;
    Check(world.Commit() == TYE_ECS_EXCEPTION_V1 && Has(world, Def<Player>::Type, entity) &&
          !Has(world, Def<Selected>::Type, entity), "failed switch changed membership");
    FailSet = false;
    Check(world.Commit() == 0 && !Has(world, Def<Player>::Type, entity) &&
          Has(world, Def<Selected>::Type, entity), "failed batch could not be retried");
    Check(world.Restore(before.data(), before.size()) == 0 && Has(world, Def<Player>::Type, entity),
          "restore after retry failed");
    // Invalid operations discard the batch without publishing earlier membership changes.
    Check(world.QueueAddMarker(Def<Selected>::Type, entity) == 0 &&
          world.QueueDestroy(entity) == 0 && world.QueueAddMarker(Def<Player>::Type, entity) == 0 &&
          world.Commit() == TYE_ECS_STALE_V1 && world.Capture() == before,
          "invalid structural batch partially published");
}

constexpr ModuleGenerationOwner EcsOwner{{17, 3}, 9}, UserOwner{{19, 2}, 5};
constexpr WorldHandle WorldId{4, 7};
constexpr SchedulerScopeId WorldScope{MakeTypeId("test.marker.scope"), 1, 1};
ecs::EcsCatalogApi CatalogApi{
    sizeof(ecs::EcsCatalogApi),
    [](TypeId type, ecs::EcsCatalogEntry* output) noexcept -> std::uint32_t {
        if (!output) return TYE_ECS_INVALID_V1;
        for (const auto& component : Catalog)
            if (component.Contract.TypeId == type)
                return ecs::DescribeComponent(component, *output) ? TYE_ECS_OK_V1 : TYE_ECS_LAYOUT_V1;
        return TYE_ECS_INVALID_V1;
    },
    []() noexcept { return static_cast<std::uint32_t>(Catalog.size()); },
    [](std::uint32_t index, ecs::EcsCatalogEntry* output) noexcept -> std::uint32_t {
        if (!output || index >= Catalog.size()) return TYE_ECS_INVALID_V1;
        return ecs::DescribeComponent(Catalog[index], *output) ? TYE_ECS_OK_V1 : TYE_ECS_LAYOUT_V1;
    }};
struct Fixture {
    ecs::World World{4, 7, Catalog};
    ecs::EcsControlApi Api{ecs::ReadApi(), ecs::WriteApi(),
        [](void* world) noexcept { return world; }, &ecs::ReadEntities, ecs::QueryApi()};
    std::uint32_t Resolves = 0;
    std::shared_ptr<const void> Lifetime = std::make_shared<int>(1);
    CapabilityContext Capabilities{CapabilityResolver{this,
        [](void*, const CapabilityRequirement&) {
            return Result<CapabilityLeaseData>::Failure("test.exact_owner_required", "use exact owner");
        }, Lifetime,
        [](void* raw, const CapabilityRequirement& requirement, ModuleGenerationOwner owner) {
            auto& fixture = *static_cast<Fixture*>(raw);
            if (owner != EcsOwner || requirement.ContractHash != ecs::EcsCatalogApi::TyeCapabilityContractHash)
                return Result<CapabilityLeaseData>::Failure("test.catalog_mismatch", "incorrect owner");
            return Result<CapabilityLeaseData>::Success({fixture.Lifetime, &CatalogApi, EcsOwner,
                ecs::EcsCatalogApi::TyeCapabilityVersion, sizeof(CatalogApi),
                ecs::EcsCatalogApi::TyeCapabilityContractHash, MakeCapabilityContractRevision(requirement)});
        }}};
    abi::ControlAccessHostApi Host() {
        return {.StructSize = sizeof(abi::ControlAccessHostApi),
            .InterfaceVersion = abi::ControlAccessHostApiVersion, .ProviderIdentity = 88, .Context = this,
            .Declare = [](void*, const abi::ControlAccessRequest* request, abi::ControlAccessToken* token,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                if (!request || !token || request->World != WorldId ||
                    request->Type != ecs::EcsControlApi::TyeControlType) return 0;
                *token = {1, 1}; return 1;
            },
            .Resolve = [](void* raw, abi::ControlAccessToken token,
                          const abi::ExecutionContextIdentity* execution, abi::ControlAccessView* view,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                auto& fixture = *static_cast<Fixture*>(raw);
                if (!view || !execution || !execution->IsValid() || token.Id != 1) return 0;
                ++fixture.Resolves;
                *view = {.StructSize = sizeof(abi::ControlAccessView), .Token = {2, 1}, .Owner = EcsOwner,
                    .Interface = &fixture.Api, .Instance = &fixture.World,
                    .InterfaceVersion = ecs::EcsControlApi::TyeInterfaceVersion,
                    .InterfaceSize = sizeof(fixture.Api), .ContractHash = ecs::EcsControlApi::TyeContractHash};
                return 1;
            },
            .Release = [](void*, abi::ControlAccessToken, abi::ModuleError*) noexcept { return 1u; },
            .QueryOwner = [](void*, abi::ControlAccessToken, ModuleGenerationOwner* owner,
                             abi::ModuleError*) noexcept { *owner = EcsOwner; return 1u; },
            .EndExecution = [](void*, const abi::ExecutionContextIdentity*) noexcept {}};
    }
};
struct QueryCommand {
    decltype(ecs::Job().With<Player>().Without<Hidden>().Write<Position>())::Binding Move;
    ecs::EcsJobBuilder<>::Binding Markers;
    std::uint32_t Rows = 0, MarkerRows = 0;
    ecs::EcsMarkerBinding<Selected> Membership;
    std::uint32_t Runs = 0;
    Result<void> Bind(CommandBindContext& context) {
        auto move = ecs::Job("Move").With<Player>().Without<Hidden>().Write<Position>().Build(context, Move);
        if (!move) return move;
        auto markers = ecs::Job("Markers").With<Player>().Build(context, Markers);
        if (!markers) return markers;
        return Membership.Bind(context);
    }
    CommandResult Run(CommandRunContext& run) {
        auto result = Move.Each(run, [&](TyeEcsEntityV1, Position& value) { ++value.Value; ++Rows; });
        if (!result) return CommandResult::Fatal(result.GetError().Code(), result.GetError().Message());
        result = Markers.ForEachBatch(run, [&](auto& batch) {
            for (auto row : batch.Rows()) { Check(batch.At(row).Entity().Generation != 0, "bad marker row"); ++MarkerRows; }
        });
        if (!result) return CommandResult::Fatal(result.GetError().Code(), result.GetError().Message());
        result = Markers.Each(run, [&](TyeEcsEntityV1) { ++MarkerRows; });
        if (!result) return CommandResult::Fatal(result.GetError().Code(), result.GetError().Message());
        result = Membership.WithMarkers(run, [&](auto& markers) {
            const TyeEcsEntityV1 entity{4, 7, 1, 1};
            auto present = markers.template Has<Selected>(entity);
            Check(present && present.Value() == (Runs != 0), "typed Has lost committed membership");
            Check((Runs ? markers.template Remove<Selected>(entity) :
                          markers.template Add<Selected>(entity)) == TYE_ECS_OK_V1,
                  "typed marker mutation failed");
            auto stale = entity; ++stale.Generation;
            Check(!markers.template Has<Selected>(stale) &&
                  markers.template Add<Selected>(stale) == TYE_ECS_STALE_V1,
                  "typed marker accepted stale identity");
            ++Runs;
        });
        return result ? CommandResult::Success() : CommandResult::Fatal(result.GetError().Code(), result.GetError().Message());
    }
};
struct BadFilterCommand {
    ecs::EcsBatchBinding Binding;
    Result<void> Bind(CommandBindContext& context) {
        auto access = ecs::ComponentFilter<Player>(Def<Player>::Type, Def<Player>::Layout + 1, 1, false);
        return Binding.Bind(context, {&access, 1});
    }
    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};
struct BadMarkerCommand {
    ecs::EcsMarkerBinding<UnregisteredMarker> Binding;
    Result<void> Bind(CommandBindContext& context) { return Binding.Bind(context); }
    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};
void TestJob() {
    Fixture fixture;
    for (int i = 0; i < 65; ++i) {
        TyeEcsEntityV1 entity{};
        const Position value{0};
        Check(fixture.World.QueueCreate({}, &entity) == 0 &&
              fixture.World.QueueAddMarker(Def<Player>::Type, entity) == 0 &&
              fixture.World.QueueSetComponent(Def<Position>::Type, entity, &value, sizeof(value)) == 0,
              "job setup failed");
        if (i == 0) Check(fixture.World.QueueAddMarker(Def<Hidden>::Type, entity) == 0, "hide failed");
    }
    Check(fixture.World.Commit() == 0, "job commit failed");
    auto host = fixture.Host();
    StaticContext statics(&fixture, [](void*, WorldHandle id) noexcept { return id == WorldId; },
        [](void*, WorldHandle) noexcept { return WorldScope; }, host);
    WorldContext world(statics, WorldId);
    WorldSystemHost root("Marker.World", world, WorldScope);
    ecs::EcsBatchWorldAdapter adapter("Marker.Adapter", UserOwner);
    ecs::EcsBatchSystemHost jobs("Marker.Jobs", UserOwner);
    Check(adapter.Connect(root) && jobs.Connect(adapter) && jobs.ProvideContext(world) &&
          jobs.ProvideContext(fixture.Capabilities), "job connect failed");
    auto update = jobs.BeginUpdate();
    auto command = update.Bind<QueryCommand>({.Name = "Marker.Query"});
    Check(command && update.Commit(), "job publication failed");
    HostBuildContext build;
    auto built = root.BuildErased(build);
    if (!built) throw std::runtime_error(std::string(std::string(built.GetError().Code()) + ": " + std::string(built.GetError().Message())));
    Check(built && built.Value().As<WorldCommand>(), "job bind failed");
    const auto& package = *built.Value().As<WorldCommand>();
    const auto& node = package.Nodes.front();
    bool playerRead = false, hiddenRead = false, positionWrite = false;
    for (const auto& access : package.Accesses) {
        playerRead |= access.Key.Type == Def<Player>::Type && access.Mode == CommandAccessMode::Read;
        hiddenRead |= access.Key.Type == Def<Hidden>::Type && access.Mode == CommandAccessMode::Read;
        positionWrite |= access.Key.Type == Def<Position>::Type && access.Mode == CommandAccessMode::Write;
    }
    Check(playerRead && hiddenRead && positionWrite, "filter pool access not declared");
    for (std::uint64_t epoch = 1; epoch <= 2; ++epoch) {
        abi::ExecutionContextIdentity execution{.ExecutionSet = 3, .Epoch = epoch,
            .CommandHost = node.Id.Origin.Host, .CommandSlot = node.Id.Origin.Slot,
            .CommandGeneration = node.Id.Origin.Generation};
        auto run = detail::CommandRunContextHostAccess::Create(node.Id.Origin, node.Command.Contexts,
            execution, {1, 1, UserOwner, WorldId});
        Check(node.Command.Invoke(node.Command.Instance.get(), run).Succeeded, "job Run failed");
        Check(fixture.World.Commit() == 0, "typed queued marker did not commit");
    }
    const auto* instance = static_cast<QueryCommand*>(node.Command.Instance.get());
    Check(instance->Rows == 128 && instance->MarkerRows == 260 && fixture.Resolves == 8 &&
          fixture.World.ComponentCount(Def<Selected>::Type) == 0,
          "bound query not reused or per-entity Host resolve occurred");
    Check(fixture.World.VisitReadPage(Def<Position>::Type, true,
        [](void*, const TyeEcsEntityV1* entities, const void* values,
           std::uint32_t rows, std::uint32_t stride) {
            Check(stride == sizeof(Position), "Position stride changed");
            const auto* positions = static_cast<const Position*>(values);
            for (std::uint32_t row = 0; row < rows; ++row)
                Check(positions[row].Value == (entities[row].Slot == 1 ? 0u : 2u),
                      "filter updated an excluded row or lost value writes");
            return 1u;
        }, nullptr) == 0, "filtered values could not be verified");
    for (bool badMarker : {false, true}) {
    WorldSystemHost invalidRoot("Marker.Bad.World", world, WorldScope);
    ecs::EcsBatchWorldAdapter invalidAdapter("Marker.Bad.Adapter", UserOwner);
    ecs::EcsBatchSystemHost invalidJobs("Marker.Bad.Jobs", UserOwner);
    Check(invalidAdapter.Connect(invalidRoot) && invalidJobs.Connect(invalidAdapter) &&
          invalidJobs.ProvideContext(world) && invalidJobs.ProvideContext(fixture.Capabilities),
          "invalid fixture connection failed");
    auto invalidUpdate = invalidJobs.BeginUpdate();
    if (badMarker)
        Check(static_cast<bool>(invalidUpdate.Bind<BadMarkerCommand>({.Name = "Marker.Bad.Contract"})),
              "invalid marker fixture publication failed");
    else
        Check(static_cast<bool>(invalidUpdate.Bind<BadFilterCommand>({.Name = "Marker.Bad.Contract"})),
              "invalid filter fixture publication failed");
    Check(static_cast<bool>(invalidUpdate.Commit()), "invalid fixture publication failed");
    HostBuildContext invalidBuild;
    auto rejected = invalidRoot.BuildErased(invalidBuild);
    const auto rejection = rejected ? std::string_view{} :
        (invalidBuild.Diagnostics.empty() ? rejected.GetError().Code() : invalidBuild.Diagnostics.front().Code());
    Check(rejection == (badMarker ? "ecs.marker_contract_mismatch" : "ecs.batch_component_contract_mismatch"),
          "marker Bind accepted a forged layout");
    }
    for (std::uint32_t index = 0; index < CatalogApi.Count(); ++index) {
        ecs::EcsCatalogEntry entry{}, lookup{};
        Check(CatalogApi.ReadEntry(index, &entry) == 0 &&
              CatalogApi.Lookup(entry.Contract.TypeId, &lookup) == 0 &&
              std::strcmp(entry.StableName, lookup.StableName) == 0 &&
              (entry.Kind == TYE_ECS_COMPONENT_DATA_V1 || entry.Contract.ElementBytes == 0),
              "catalog enumeration incorrect");
    }
}
}

int main() {
    try {
        TestWorld(); TestRollback(); TestJob();
        std::puts("ecs markers: generated catalog, empty storage, query, commit, rollback, snapshot, bound Job passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what()); return 1;
    }
}
