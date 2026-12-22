#include <Ecs/include/Support/tye/ecs/EcsBatchCommand.hpp>
#include <Ecs/include/Support/tye/ecs/EcsJob.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>

struct JobPosition final { std::int32_t Value = 0; };
struct JobVelocity final { std::int32_t Value = 0; };
struct JobBadPosition final { std::int32_t Value = 0; };

namespace tye::ecs {
template <>
struct EcsComponentTraits<JobPosition> {
    static constexpr TypeId Type = MakeTypeId("stage2.batch.position");
    static constexpr std::uint64_t LayoutHash = 0x11ec51b87a5d6034ull;
    static constexpr std::uint32_t Version = 1;
};

template <>
struct EcsComponentTraits<JobVelocity> {
    static constexpr TypeId Type = MakeTypeId("stage2.batch.velocity");
    static constexpr std::uint64_t LayoutHash = 0x75b01c620fac93e8ull;
    static constexpr std::uint32_t Version = 1;
};

template <>
struct EcsComponentTraits<JobBadPosition> {
    static constexpr TypeId Type = MakeTypeId("stage2.batch.position");
    static constexpr std::uint64_t LayoutHash = 0x11ec51b87a5d6035ull;
    static constexpr std::uint32_t Version = 1;
};
}  // namespace tye::ecs

namespace {
using namespace tye;

constexpr TypeId PositionType = MakeTypeId("stage2.batch.position");
constexpr TypeId VelocityType = MakeTypeId("stage2.batch.velocity");
constexpr TypeId MassType = MakeTypeId("stage2.batch.mass");
constexpr std::uint64_t PositionLayout = 0x11ec51b87a5d6034ull;
constexpr std::uint64_t VelocityLayout = 0x75b01c620fac93e8ull;
constexpr std::uint64_t MassLayout = 0x5a37ec9082d147bbull;
constexpr ModuleGenerationOwner EcsOwner{{17, 3}, 9};
constexpr ModuleGenerationOwner NewEcsOwner{{17, 3}, 10};
constexpr ModuleGenerationOwner GameplayOwner{{19, 2}, 5};
constexpr WorldHandle WorldId{4, 7};
constexpr SchedulerScopeId WorldScope{MakeTypeId("stage2.batch.scope"), 1, 1};
static_assert(!std::is_copy_constructible_v<ecs::EcsBatchView> &&
              !std::is_move_constructible_v<ecs::EcsBatchView>);

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Fixture final {
    struct Storage final {
        std::array<std::int32_t, 128> Position{};
        std::array<std::int32_t, 128> Velocity{};
        std::size_t ActiveRows = 128;
        std::uint32_t VisitStatus = TYE_ECS_OK_V1;
        bool InvalidSecondBatch = false;
    } Data;
    ecs::EcsControlApi Api{};
    std::uint32_t Declares = 0;
    std::uint32_t Resolves = 0;
    std::uint32_t OwnerQueries = 0;
    std::uint32_t Ends = 0;
    bool CatalogAvailable = true;
    bool ReturnWrongCatalogOwner = false;
    std::uint32_t PreferredCatalogAcquires = 0;
    std::uint32_t ExactCatalogAcquires = 0;
    ecs::EcsCatalogApi Catalog{
        sizeof(ecs::EcsCatalogApi),
        [](TypeId type, ecs::EcsCatalogEntry* output) noexcept -> std::uint32_t {
            if (!output) return TYE_ECS_INVALID_V1;
            const auto layout = type == PositionType ? PositionLayout
                              : type == VelocityType ? VelocityLayout
                              : type == MassType ? MassLayout : 0;
            if (layout == 0) return TYE_ECS_INVALID_V1;
            *output = {{type, layout, 1, sizeof(std::int32_t)},
                       alignof(std::int32_t)};
            return TYE_ECS_OK_V1;
        }};
    ecs::EcsCatalogApi NewCatalog{
        sizeof(ecs::EcsCatalogApi),
        [](TypeId, ecs::EcsCatalogEntry*) noexcept -> std::uint32_t {
            return TYE_ECS_LAYOUT_V1;
        }};
    std::shared_ptr<const void> CatalogLifetime = std::make_shared<int>(1);
    std::shared_ptr<const void> ResolverLifetime = std::make_shared<int>(2);
    CapabilityContext Capabilities{CapabilityResolver{
        this,
        [](void* raw, const CapabilityRequirement& requirement) {
            auto& fixture = *static_cast<Fixture*>(raw);
            ++fixture.PreferredCatalogAcquires;
            return fixture.ResolveCatalog(requirement, NewEcsOwner);
        },
        ResolverLifetime,
        [](void* raw, const CapabilityRequirement& requirement,
           ModuleGenerationOwner owner) {
            auto& fixture = *static_cast<Fixture*>(raw);
            ++fixture.ExactCatalogAcquires;
            return fixture.ResolveCatalog(requirement, owner);
        }}};

    Result<CapabilityLeaseData> ResolveCatalog(
        const CapabilityRequirement& requirement,
        ModuleGenerationOwner owner) {
        if (!CatalogAvailable ||
            (owner != EcsOwner && owner != NewEcsOwner) ||
            requirement.Capability != ecs::EcsCatalogApi::TyeCapabilityId)
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_not_provided_by_generation",
                "The requested provider has no ECS catalog.");
        if (requirement.MinimumVersion > ecs::EcsCatalogApi::TyeCapabilityVersion ||
            requirement.InterfaceSize > sizeof(ecs::EcsCatalogApi) ||
            requirement.ContractHash != ecs::EcsCatalogApi::TyeCapabilityContractHash)
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_contract_mismatch",
                "The ECS catalog contract does not match.");
        return Result<CapabilityLeaseData>::Success(CapabilityLeaseData{
            CatalogLifetime,
            owner == NewEcsOwner ? static_cast<const void*>(&NewCatalog)
                                 : static_cast<const void*>(&Catalog),
            ReturnWrongCatalogOwner ? NewEcsOwner : owner,
            ecs::EcsCatalogApi::TyeCapabilityVersion,
            static_cast<std::uint32_t>(sizeof(ecs::EcsCatalogApi)),
            ecs::EcsCatalogApi::TyeCapabilityContractHash,
            MakeCapabilityContractRevision(requirement)});
    }

    Fixture() {
        Data.Velocity.fill(2);
        Api.GetWorld = [](void* instance) noexcept { return instance; };
        Api.Read.VisitJoin = [](
            const void* raw, const std::uint64_t* types,
            std::uint32_t count, TyeEcsReadJoinV1 callback,
            void* context) -> std::uint32_t {
            if (!raw || !types || count != 1 || !callback ||
                types[0] != PositionType)
                return TYE_ECS_INVALID_V1;
            const auto& data = *static_cast<const Storage*>(raw);
            if (data.VisitStatus != TYE_ECS_OK_V1) return data.VisitStatus;
            std::array<TyeEcsEntityV1, TYE_ECS_BATCH_LIMIT_V1> entities{};
            std::array<const void*, TYE_ECS_BATCH_LIMIT_V1> values{};
            for (std::size_t offset = 0; offset < data.ActiveRows;
                 offset += TYE_ECS_BATCH_LIMIT_V1) {
                const auto rows = static_cast<std::uint32_t>(std::min<std::size_t>(
                    TYE_ECS_BATCH_LIMIT_V1, data.ActiveRows - offset));
                for (std::uint32_t row = 0; row < rows; ++row) {
                    const auto index = offset + row;
                    entities[row] = {WorldId.Index, WorldId.Generation,
                                     static_cast<std::uint32_t>(index + 1), 1};
                    values[row] = &data.Position[index];
                }
                if (data.InvalidSecondBatch && offset != 0)
                    values[0] = nullptr;
                if (!callback(context, entities.data(), values.data(), rows, 1))
                    return TYE_ECS_ABORTED_V1;
            }
            return TYE_ECS_OK_V1;
        };
        Api.Write.VisitJoin = [](
            void* raw, const std::uint64_t* types, const std::uint8_t* flags,
            std::uint32_t count, TyeEcsWriteJoinV1 callback,
            void* context) -> std::uint32_t {
            if (!raw || !types || !flags || count != 2 || !callback ||
                types[0] != PositionType || types[1] != VelocityType ||
                flags[0] != TYE_ECS_ACCESS_WRITE_V1 ||
                flags[1] != TYE_ECS_ACCESS_READ_V1)
                return TYE_ECS_INVALID_V1;
            auto& data = *static_cast<Storage*>(raw);
            if (data.VisitStatus != TYE_ECS_OK_V1) return data.VisitStatus;
            std::array<TyeEcsEntityV1, TYE_ECS_BATCH_LIMIT_V1> entities{};
            std::array<const void*, TYE_ECS_BATCH_LIMIT_V1 * 2> values{};
            std::array<void*, TYE_ECS_BATCH_LIMIT_V1 * 2> writable{};
            for (std::size_t offset = 0; offset < data.ActiveRows;
                 offset += TYE_ECS_BATCH_LIMIT_V1) {
                const auto rows = static_cast<std::uint32_t>(std::min<std::size_t>(
                    TYE_ECS_BATCH_LIMIT_V1, data.ActiveRows - offset));
                for (std::uint32_t row = 0; row < rows; ++row) {
                    const auto index = offset + row;
                    entities[row] = {WorldId.Index, WorldId.Generation,
                                     static_cast<std::uint32_t>(index + 1), 1};
                    values[row * 2] = &data.Position[index];
                    values[row * 2 + 1] = &data.Velocity[index];
                    writable[row * 2] = &data.Position[index];
                }
                if (!callback(context, entities.data(), values.data(),
                              writable.data(), rows, 2))
                    return TYE_ECS_ABORTED_V1;
            }
            return TYE_ECS_OK_V1;
        };
    }

    abi::ControlAccessHostApi Host() noexcept {
        return {
            .StructSize = sizeof(abi::ControlAccessHostApi),
            .InterfaceVersion = abi::ControlAccessHostApiVersion,
            .ProviderIdentity = 88,
            .Context = this,
            .Declare = [](void* raw, const abi::ControlAccessRequest* request,
                          abi::ControlAccessToken* token,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                auto& fixture = *static_cast<Fixture*>(raw);
                if (!request || !token || request->World != WorldId ||
                    request->Type != ecs::EcsControlApi::TyeControlType)
                    return 0;
                ++fixture.Declares;
                *token = {1, 1};
                return 1;
            },
            .Resolve = [](void* raw, abi::ControlAccessToken token,
                          const abi::ExecutionContextIdentity* execution,
                          abi::ControlAccessView* view,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                auto& fixture = *static_cast<Fixture*>(raw);
                if (!execution || !execution->IsValid() || !view ||
                    token.Id != 1) return 0;
                ++fixture.Resolves;
                *view = {
                    .StructSize = sizeof(abi::ControlAccessView),
                    .Token = {2, 1}, .Owner = EcsOwner,
                    .Interface = &fixture.Api, .Instance = &fixture.Data,
                    .InterfaceVersion = ecs::EcsControlApi::TyeInterfaceVersion,
                    .InterfaceSize = sizeof(ecs::EcsControlApi),
                    .ContractHash = ecs::EcsControlApi::TyeContractHash};
                return 1;
            },
            .Release = [](void*, abi::ControlAccessToken,
                          abi::ModuleError*) noexcept -> std::uint32_t {
                return 1;
            },
            .QueryOwner = [](void* raw, abi::ControlAccessToken token,
                             ModuleGenerationOwner* owner,
                             abi::ModuleError*) noexcept -> std::uint32_t {
                auto& fixture = *static_cast<Fixture*>(raw);
                if (!token.IsValid() || !owner) return 0;
                ++fixture.OwnerQueries;
                *owner = EcsOwner;
                return 1;
            },
            .EndExecution = [](void* raw,
                               const abi::ExecutionContextIdentity*) noexcept {
                ++static_cast<Fixture*>(raw)->Ends;
            },
        };
    }
};

struct BatchCommand final {
    ecs::EcsBatchBinding Batch;
    Fixture* State = nullptr;
    TypeId Type = 0;
    CommandAccessMode Mode = CommandAccessMode::Read;
    bool Execute = false;
    bool BadLayout = false;
    std::uint32_t Callbacks = 0;
    std::uint32_t Rows = 0;
    std::uint32_t FirstVisitOwnerQueries = 0;

    BatchCommand(Fixture* fixture, TypeId type,
                 CommandAccessMode mode, bool execute,
                 bool badLayout = false)
        : State(fixture), Type(type), Mode(mode), Execute(execute),
          BadLayout(badLayout) {}

    Result<void> Bind(CommandBindContext& context) {
        if (Execute) {
            const std::array accesses{
                ecs::ComponentAccess<std::int32_t>(
                    PositionType, PositionLayout, 1, CommandAccessMode::Write),
                ecs::ComponentAccess<std::int32_t>(
                    VelocityType, VelocityLayout, 1, CommandAccessMode::Read)};
            return Batch.Bind(context, accesses);
        }
        const auto layout = Type == PositionType ? PositionLayout
                          : Type == VelocityType ? VelocityLayout : MassLayout;
        const std::array accesses{ecs::ComponentAccess<std::int32_t>(
            Type, BadLayout ? layout + 1 : layout, 1, Mode)};
        return Batch.Bind(context, accesses);
    }

    CommandResult Run(CommandRunContext& context) {
        std::uint32_t result = TYE_ECS_OK_V1;
        auto borrowed = Batch.WithBatch(context, [&](ecs::EcsBatchView& batch) {
            if (!Execute) return;
            result = batch.VisitWriteJoin(
            [](void* raw, const TyeEcsEntityV1*, const void* const* values,
               void* const* writable, std::uint32_t rows,
               std::uint32_t columns) -> std::uint32_t {
                auto& command = *static_cast<BatchCommand*>(raw);
                if (columns != 2 || rows != TYE_ECS_BATCH_LIMIT_V1)
                    return 0;
                if (command.Callbacks == 0)
                    command.FirstVisitOwnerQueries = command.State->OwnerQueries;
                if (command.State->OwnerQueries !=
                    command.FirstVisitOwnerQueries) return 0;
                ++command.Callbacks;
                command.Rows += rows;
                for (std::uint32_t row = 0; row < rows; ++row)
                    *static_cast<std::int32_t*>(writable[row * 2]) +=
                        *static_cast<const std::int32_t*>(values[row * 2 + 1]);
                return 1;
            }, this);
        });
        if (!borrowed)
            return CommandResult::Fatal(borrowed.GetError().Code(),
                                        borrowed.GetError().Message());
        return result == TYE_ECS_OK_V1
                   ? CommandResult::Success()
                   : CommandResult::Fatal("test.batch_failed",
                                          "The fake ECS batch failed.");
    }
};

using MoveJobBuilder = decltype(ecs::Job()
    .Read<JobPosition>().Write<JobPosition>().Read<JobVelocity>());
static_assert(MoveJobBuilder::AccessCount == 2);

struct TypedJobCommand final {
    MoveJobBuilder::Binding Move;
    std::uint32_t EachRows = 0;
    std::uint32_t BatchRows = 0;
    std::uint32_t Batches = 0;
    bool ThrowOnNextRun = false;
    bool ThrowOnNextBatch = false;

    Result<void> Bind(CommandBindContext& context) {
        auto bound = ecs::EcsJobBindContext(context).Job("Move128")
            .Read<JobPosition>().Write<JobPosition>()
            .Read<JobVelocity>().Build();
        if (!bound)
            return Result<void>::Failure(bound.GetError());
        Move = std::move(bound).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) {
        auto visited = Move.Each(context, [&](TyeEcsEntityV1 entity,
                                              JobPosition& position,
                                              const JobVelocity& velocity) {
            if (ThrowOnNextRun) throw std::runtime_error("job callback failed");
            Check(entity.Slot == EachRows + 1,
                  "Typed Job observed the wrong entity order.");
            position.Value += velocity.Value;
            ++EachRows;
        });
        if (!visited)
            return CommandResult::Fatal(visited.GetError().Code(),
                                        visited.GetError().Message());
        auto batched = Move.ForEachBatch(context, [&](auto& batch) {
            if (ThrowOnNextBatch)
                throw std::runtime_error("job batch callback failed");
            ++Batches;
            for (auto row : batch.Rows()) {
                Check(batch.template Read<JobPosition>(row).Value == 2 &&
                      batch.template Read<JobVelocity>(row).Value == 2 &&
                      batch.template Write<JobPosition>(row).Value == 2,
                      "Typed Job batch observed the wrong component columns.");
                ++BatchRows;
            }
        });
        return batched ? CommandResult::Success()
                       : CommandResult::Fatal(batched.GetError().Code(),
                                              batched.GetError().Message());
    }
};

struct ReadOnlyJobCommand final {
    decltype(ecs::Job().Read<JobPosition>())::Binding Query;
    std::uint32_t EachRows = 0;
    std::uint32_t BatchRows = 0;
    std::uint32_t Batches = 0;
    bool ThrowOnSecondBatch = false;

    Result<void> Bind(CommandBindContext& context) {
        auto bound = ecs::EcsJobBindContext(context).Job("ReadPosition")
            .Read<JobPosition>().Build();
        if (!bound)
            return Result<void>::Failure(bound.GetError());
        Query = std::move(bound).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) {
        std::uint32_t runRows = 0;
        std::uint32_t runBatches = 0;
        auto visited = Query.Each(context, [&](auto& row) {
            if (ThrowOnSecondBatch && runRows == TYE_ECS_BATCH_LIMIT_V1)
                throw std::runtime_error("read-only callback failed");
            Check(row.Entity().Slot == runRows + 1 &&
                  row.template Read<JobPosition>().Value == 0,
                  "Read-only Job observed the wrong row.");
            ++runRows;
            ++EachRows;
        });
        if (!visited)
            return CommandResult::Fatal(visited.GetError().Code(),
                                        visited.GetError().Message());
        auto batched = Query.ForEachBatch(context, [&](auto& batch) {
            Check(batch.Size() == (runBatches == 0 ? 64u : 1u),
                  "Read-only Job lost its partial tail batch.");
            ++runBatches;
            ++Batches;
            for (auto row : batch.Rows()) {
                Check(batch.template Read<JobPosition>(row).Value == 0,
                      "Read-only Job batch observed the wrong component.");
                ++BatchRows;
            }
        });
        return batched ? CommandResult::Success()
                       : CommandResult::Fatal(batched.GetError().Code(),
                                              batched.GetError().Message());
    }
};

struct BadLayoutJobCommand final {
    decltype(ecs::Job().Read<JobBadPosition>())::Binding Query;

    Result<void> Bind(CommandBindContext& context) {
        auto bound = ecs::EcsJobBindContext(context).Job("BadLayout")
            .Read<JobBadPosition>().Build();
        if (!bound)
            return Result<void>::Failure(bound.GetError());
        Query = std::move(bound).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};

struct StructuralCommand final {
    ControlBinding<ecs::EcsControlApi> Ecs;

    Result<void> Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        auto control = context.Write(world.Get<ecs::EcsControlApi>());
        if (!control)
            return Result<void>::Failure(control.GetError());
        Ecs = std::move(control).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};

const CommandAccessBoundary& ComponentAccess(
    const CommandPackage<WorldCommand>& package, LogicalCommandId command,
    TypeId type) {
    for (const auto& access : package.Accesses)
        if (access.Command == command &&
            access.Key.Domain == ControlCommandAccessDomain &&
            access.Key.Type == type) return access;
    throw std::runtime_error("Missing component access declaration.");
}

void TestBatchCommand() {
    Fixture fixture;
    auto host = fixture.Host();
    int manager = 1;
    StaticContext statics(
        &manager, [](void*, WorldHandle world) noexcept {
            return world == WorldId;
        }, [](void*, WorldHandle) noexcept { return WorldScope; }, host);
    WorldContext world(statics, WorldId);
    WorldSystemHost root("Stage2.Batch.World", world, WorldScope);
    ecs::EcsBatchWorldAdapter adapter("Stage2.Batch.Adapter", GameplayOwner);
    ecs::EcsBatchSystemHost batches("Stage2.Batch.Commands", GameplayOwner);
    auto codeLifetime = std::make_shared<int>(9);
    batches.SetCodeLifetime(codeLifetime);
    Check(static_cast<bool>(adapter.Connect(root)), "Adapter connection failed.");
    Check(static_cast<bool>(batches.Connect(adapter)), "Batch connection failed.");
    Check(static_cast<bool>(batches.ProvideContext(world)),
          "WorldContext provision failed.");
    Check(static_cast<bool>(batches.ProvideContext(fixture.Capabilities)),
          "ECS catalog capability context provision failed.");
    auto update = batches.BeginUpdate();
    auto writePosition = update.Bind<BatchCommand>(
        {.Name = "Stage2.Batch.Move128"}, &fixture, PositionType,
        CommandAccessMode::Write, true);
    auto readPosition = update.Bind<BatchCommand>(
        {.Name = "Stage2.Batch.ReadPosition"}, &fixture, PositionType,
        CommandAccessMode::Read, false);
    auto writeVelocity = update.Bind<BatchCommand>(
        {.Name = "Stage2.Batch.WriteMass"}, &fixture, MassType,
        CommandAccessMode::Write, false);
    auto structure = update.Bind<StructuralCommand>(
        {.Name = "Stage2.Batch.StructuralCommit"});
    Check(writePosition && readPosition && writeVelocity && structure &&
          update.DependsOn(writeVelocity.Value(), writePosition.Value()) &&
          update.Commit(),
          "Batch Command publication failed.");

    HostBuildContext build;
    auto built = root.BuildErased(build);
    Check(static_cast<bool>(built), "World batch format translation failed.");
    const auto* package = built.Value().As<WorldCommand>();
    Check(package && package->Nodes.size() == 4,
          "Batch translation changed the number of logical Commands.");
    Check(std::find_if(package->Edges.begin(), package->Edges.end(),
          [&](const auto& edge) {
              return edge.Dependency.Origin == writePosition.Value().Id &&
                     edge.Command.Origin == writeVelocity.Value().Id &&
                     edge.Kind == ExecutionEdgeKind::Dependency;
          }) != package->Edges.end(),
          "Batch adapter dropped an explicit logical Command dependency.");
    const auto& write = ComponentAccess(*package, writePosition.Value().Id,
                                        PositionType);
    const auto& read = ComponentAccess(*package, readPosition.Value().Id,
                                       PositionType);
    const auto& separate = ComponentAccess(*package, writeVelocity.Value().Id,
                                           MassType);
    Check(write.Key == read.Key && write.Key != separate.Key &&
          write.Mode == CommandAccessMode::Write &&
          read.Mode == CommandAccessMode::Read &&
          write.Consumer == root.Id() &&
          read.Consumer == root.Id() &&
          separate.Consumer == root.Id(),
          "Component-pool access identities were not preserved.");
    Check(package->Accesses.size() == 8 && fixture.Declares == 4,
          "Bind did not declare one Control and its component set per Command.");
    Check(fixture.ExactCatalogAcquires == 3 &&
          fixture.PreferredCatalogAcquires == 0,
          "Bind selected the newer ECS generation instead of the World Control owner.");
    Check(std::find(package->CodeLifetimes.begin(),
                    package->CodeLifetimes.end(), codeLifetime) !=
              package->CodeLifetimes.end(),
          "Batch translation dropped the business callback code lifetime.");

    HostBuildContext abiBuild;
    auto abiPackage = root.BuildCAbiPackage(abiBuild);
    Check(static_cast<bool>(abiPackage), "Batch C ABI normalization failed.");
    Executor executor;
    auto conflict = executor.Compile(abiPackage.Value(),
                                     AmbiguousAccessPolicy::Reject);
    Check(!conflict && conflict.GetError().Code() ==
              "scheduler.ambiguous_access_order",
          "Same-pool read/write was not recognized as a conflict.");
    auto disjoint = abiPackage.Value();
    std::erase_if(disjoint.Nodes, [&](const auto& node) {
        return node.Id.Origin == readPosition.Value().Id ||
               node.Id.Origin == structure.Value().Id;
    });
    std::erase_if(disjoint.Accesses, [&](const auto& access) {
        return access.Command == readPosition.Value().Id ||
               access.Command == structure.Value().Id;
    });
    auto compiled = executor.Compile(disjoint, AmbiguousAccessPolicy::Reject);
    Check(static_cast<bool>(compiled),
          "Disjoint component-pool accesses were coupled.");
    auto structuralConflict = abiPackage.Value();
    std::erase_if(structuralConflict.Nodes, [&](const auto& node) {
        return node.Id.Origin == readPosition.Value().Id ||
               node.Id.Origin == writeVelocity.Value().Id;
    });
    std::erase_if(structuralConflict.Accesses, [&](const auto& access) {
        return access.Command == readPosition.Value().Id ||
               access.Command == writeVelocity.Value().Id;
    });
    std::erase_if(structuralConflict.Edges, [&](const auto& edge) {
        return edge.Dependency.Origin == writeVelocity.Value().Id ||
               edge.Command.Origin == writeVelocity.Value().Id;
    });
    auto structuralRejected = executor.Compile(
        structuralConflict, AmbiguousAccessPolicy::Reject);
    Check(!structuralRejected && structuralRejected.GetError().Code() ==
              "scheduler.ambiguous_access_order",
          "ECS structural write did not conflict with batch Control Read.");

    for (const auto& node : package->Nodes) {
        if (node.Id.Origin != writePosition.Value().Id) continue;
        Check(node.Command.Owner == GameplayOwner,
              "Batch adapter changed the business Command owner.");
        abi::ExecutionContextIdentity execution{
            .ExecutionSet = 1, .Epoch = 1,
            .CommandHost = node.Id.Origin.Host,
            .CommandSlot = node.Id.Origin.Slot,
            .CommandGeneration = node.Id.Origin.Generation};
        auto run = detail::CommandRunContextHostAccess::Create(
            node.Id.Origin, node.Command.Contexts, execution,
            {1, 1, GameplayOwner, WorldId});
        const auto result = node.Command.Invoke(node.Command.Instance.get(), run);
        Check(result.Succeeded, "Batch Command Run failed.");
    }
    Check(fixture.Resolves == 1 && fixture.Ends == 1 &&
          fixture.Data.Position.front() == 2 &&
          fixture.Data.Position.back() == 2,
          "One Run did not update every component through one lease.");
    for (const auto& node : package->Nodes) {
        if (node.Id.Origin != writePosition.Value().Id) continue;
        auto* command = static_cast<BatchCommand*>(node.Command.Instance.get());
        Check(command->Callbacks == 2 && command->Rows == 128 &&
              command->FirstVisitOwnerQueries == fixture.OwnerQueries,
              "Batch traversal made Host calls or produced the wrong pages.");
    }

    const auto bindFailure = [&](const std::string& name, bool badLayout) {
        WorldSystemHost invalidRoot(name + ".Root", world, WorldScope);
        ecs::EcsBatchWorldAdapter invalidAdapter(name + ".Adapter",
                                                  GameplayOwner);
        ecs::EcsBatchSystemHost invalidBatch(name + ".Batch", GameplayOwner);
        Check(static_cast<bool>(invalidAdapter.Connect(invalidRoot)) &&
              static_cast<bool>(invalidBatch.Connect(invalidAdapter)),
              "Invalid contract fixture connection failed.");
        Check(static_cast<bool>(invalidBatch.ProvideContext(world)),
              "Invalid contract fixture WorldContext failed.");
        Check(static_cast<bool>(invalidBatch.ProvideContext(fixture.Capabilities)),
              "Invalid contract fixture CapabilityContext failed.");
        auto invalidUpdate = invalidBatch.BeginUpdate();
        Check(static_cast<bool>(invalidUpdate.Bind<BatchCommand>(
                  {.Name = name}, &fixture, PositionType,
                  CommandAccessMode::Read, false, badLayout)) &&
              invalidUpdate.Commit(),
              "Invalid contract fixture publication failed.");
        HostBuildContext invalidBuild;
        const auto result = invalidRoot.BuildErased(invalidBuild);
        if (result) return std::string{};
        return std::string(invalidBuild.Diagnostics.empty()
                   ? result.GetError().Code()
                   : invalidBuild.Diagnostics.front().Code());
    };
    Check(bindFailure("Stage2.Batch.BadLayout", true) ==
          "ecs.batch_component_contract_mismatch",
          "Bind accepted a component compiled against the wrong layout.");
    fixture.CatalogAvailable = false;
    Check(bindFailure("Stage2.Batch.MissingCatalog", false) ==
          "module.capability_not_provided_by_generation",
          "Bind accepted an unavailable ECS catalog.");
    fixture.CatalogAvailable = true;
    fixture.ReturnWrongCatalogOwner = true;
    Check(bindFailure("Stage2.Batch.ForeignCatalog", false) ==
          "module.capability_acquire_invalid",
          "Bind accepted a catalog from another module generation.");
    fixture.ReturnWrongCatalogOwner = false;
}

void TestTypedJob() {
    auto unscoped = ecs::Job("Unscoped").Read<JobPosition>().Build();
    Check(!unscoped && unscoped.GetError().Code() ==
          "ecs.job_bind_context_missing",
          "A Job without a Bind context was allowed to bypass admission.");
    Fixture fixture;
    auto host = fixture.Host();
    int manager = 1;
    StaticContext statics(
        &manager, [](void*, WorldHandle world) noexcept {
            return world == WorldId;
        }, [](void*, WorldHandle) noexcept { return WorldScope; }, host);
    WorldContext world(statics, WorldId);
    WorldSystemHost root("Stage2.Job.World", world, WorldScope);
    ecs::EcsBatchWorldAdapter adapter("Stage2.Job.Adapter", GameplayOwner);
    ecs::EcsBatchSystemHost jobs("Stage2.Job.Commands", GameplayOwner);
    Check(static_cast<bool>(adapter.Connect(root)) &&
          static_cast<bool>(jobs.Connect(adapter)) &&
          static_cast<bool>(jobs.ProvideContext(world)) &&
          static_cast<bool>(jobs.ProvideContext(fixture.Capabilities)),
          "Typed Job fixture connection failed.");
    auto update = jobs.BeginUpdate();
    auto command = update.Bind<TypedJobCommand>({.Name = "Stage2.Job.Move128"});
    Check(command && update.Commit(), "Typed Job publication failed.");

    HostBuildContext build;
    auto built = root.BuildErased(build);
    Check(built && built.Value().As<WorldCommand>() &&
          built.Value().As<WorldCommand>()->Nodes.size() == 1,
          "Typed Job did not produce exactly one outer Command.");
    const auto& package = *built.Value().As<WorldCommand>();
    const auto& position = ComponentAccess(package, command.Value().Id,
                                           PositionType);
    const auto& velocity = ComponentAccess(package, command.Value().Id,
                                           VelocityType);
    Check(position.Mode == CommandAccessMode::Write &&
          velocity.Mode == CommandAccessMode::Read &&
          package.Accesses.size() == 3 &&
          fixture.ExactCatalogAcquires == 1 &&
          fixture.PreferredCatalogAcquires == 0,
          "Typed Job did not normalize access or use the exact ECS catalog.");

    const auto& node = package.Nodes.front();
    abi::ExecutionContextIdentity execution{
        .ExecutionSet = 3, .Epoch = 1,
        .CommandHost = node.Id.Origin.Host,
        .CommandSlot = node.Id.Origin.Slot,
        .CommandGeneration = node.Id.Origin.Generation};
    auto run = detail::CommandRunContextHostAccess::Create(
        node.Id.Origin, node.Command.Contexts, execution,
        {1, 1, GameplayOwner, WorldId});
    const auto result = node.Command.Invoke(node.Command.Instance.get(), run);
    Check(result.Succeeded, "Typed Job Run failed.");
    auto* instance = static_cast<TypedJobCommand*>(node.Command.Instance.get());
    Check(instance->Move.Name() == "Move128" &&
          instance->EachRows == 128 && instance->BatchRows == 128 &&
          instance->Batches == 2 && fixture.Resolves == 2 &&
          fixture.Data.Position.front() == 2 &&
          fixture.Data.Position.back() == 2,
          "Typed Job did not traverse two borrowed 64-row batches.");

    instance->ThrowOnNextRun = true;
    execution.Epoch = 2;
    auto failedRun = detail::CommandRunContextHostAccess::Create(
        node.Id.Origin, node.Command.Contexts, execution,
        {1, 1, GameplayOwner, WorldId});
    const auto failure = node.Command.Invoke(node.Command.Instance.get(),
                                             failedRun);
    Check(!failure.Succeeded && failure.Code() == "ecs.job_callback_failed" &&
          instance->EachRows == 128 && instance->BatchRows == 128,
          "Typed Job callback exception crossed the C boundary or was swallowed.");

    instance->ThrowOnNextRun = false;
    fixture.Data.VisitStatus = TYE_ECS_ABORTED_V1;
    execution.Epoch = 3;
    auto abortedRun = detail::CommandRunContextHostAccess::Create(
        node.Id.Origin, node.Command.Contexts, execution,
        {1, 1, GameplayOwner, WorldId});
    const auto aborted = node.Command.Invoke(node.Command.Instance.get(),
                                             abortedRun);
    Check(!aborted.Succeeded && aborted.Code() == "ecs.job_visit_failed" &&
          instance->EachRows == 128,
          "Typed Job swallowed an ECS provider failure.");

    fixture.Data.VisitStatus = TYE_ECS_OK_V1;
    instance->ThrowOnNextBatch = true;
    execution.Epoch = 4;
    auto failedBatchRun = detail::CommandRunContextHostAccess::Create(
        node.Id.Origin, node.Command.Contexts, execution,
        {1, 1, GameplayOwner, WorldId});
    const auto batchFailure = node.Command.Invoke(node.Command.Instance.get(),
                                                   failedBatchRun);
    Check(!batchFailure.Succeeded &&
          batchFailure.Code() == "ecs.job_callback_failed" &&
          instance->Batches == 2,
          "Typed Job batch callback failure crossed the C boundary or was swallowed.");

    WorldSystemHost invalidRoot("Stage2.Job.BadLayout.World", world,
                                WorldScope);
    ecs::EcsBatchWorldAdapter invalidAdapter("Stage2.Job.BadLayout.Adapter",
                                             GameplayOwner);
    ecs::EcsBatchSystemHost invalidJobs("Stage2.Job.BadLayout.Commands",
                                        GameplayOwner);
    Check(invalidAdapter.Connect(invalidRoot) &&
          invalidJobs.Connect(invalidAdapter) &&
          invalidJobs.ProvideContext(world) &&
          invalidJobs.ProvideContext(fixture.Capabilities),
          "Invalid typed Job fixture connection failed.");
    auto invalidUpdate = invalidJobs.BeginUpdate();
    auto invalidCommand = invalidUpdate.Bind<BadLayoutJobCommand>(
        {.Name = "Stage2.Job.BadLayout"});
    Check(invalidCommand && invalidUpdate.Commit(),
          "Invalid typed Job fixture publication failed.");
    HostBuildContext invalidBuild;
    auto rejected = invalidRoot.BuildErased(invalidBuild);
    const auto rejection = rejected ? std::string_view{} :
        (invalidBuild.Diagnostics.empty() ? rejected.GetError().Code() :
         invalidBuild.Diagnostics.front().Code());
    Check(rejection == "ecs.batch_component_contract_mismatch",
          "Typed Job Bind accepted an incompatible component layout.");
}

void TestReadOnlyJob() {
    Fixture fixture;
    fixture.Data.ActiveRows = 65;
    auto host = fixture.Host();
    int manager = 1;
    StaticContext statics(
        &manager, [](void*, WorldHandle world) noexcept {
            return world == WorldId;
        }, [](void*, WorldHandle) noexcept { return WorldScope; }, host);
    WorldContext world(statics, WorldId);
    WorldSystemHost root("Stage2.ReadJob.World", world, WorldScope);
    ecs::EcsBatchWorldAdapter adapter("Stage2.ReadJob.Adapter", GameplayOwner);
    ecs::EcsBatchSystemHost jobs("Stage2.ReadJob.Commands", GameplayOwner);
    Check(static_cast<bool>(adapter.Connect(root)) &&
          static_cast<bool>(jobs.Connect(adapter)) &&
          static_cast<bool>(jobs.ProvideContext(world)) &&
          static_cast<bool>(jobs.ProvideContext(fixture.Capabilities)),
          "Read-only Job fixture connection failed.");
    auto update = jobs.BeginUpdate();
    auto command = update.Bind<ReadOnlyJobCommand>(
        {.Name = "Stage2.ReadJob.Visit65"});
    Check(command && update.Commit(), "Read-only Job publication failed.");
    HostBuildContext build;
    auto built = root.BuildErased(build);
    Check(built && built.Value().As<WorldCommand>() &&
          built.Value().As<WorldCommand>()->Nodes.size() == 1,
          "Read-only Job did not produce one outer Command.");
    const auto& node = built.Value().As<WorldCommand>()->Nodes.front();
    auto* instance = static_cast<ReadOnlyJobCommand*>(node.Command.Instance.get());
    auto invoke = [&](std::uint64_t epoch) {
        abi::ExecutionContextIdentity execution{
            .ExecutionSet = 4, .Epoch = epoch,
            .CommandHost = node.Id.Origin.Host,
            .CommandSlot = node.Id.Origin.Slot,
            .CommandGeneration = node.Id.Origin.Generation};
        auto run = detail::CommandRunContextHostAccess::Create(
            node.Id.Origin, node.Command.Contexts, execution,
            {1, 1, GameplayOwner, WorldId});
        return node.Command.Invoke(node.Command.Instance.get(), run);
    };
    Check(invoke(1).Succeeded && instance->EachRows == 65 &&
          instance->BatchRows == 65 && instance->Batches == 2 &&
          fixture.Resolves == 2,
          "Read-only Job did not traverse 64 rows and a one-row tail.");
    Check(invoke(2).Succeeded && instance->EachRows == 130 &&
          instance->BatchRows == 130 && instance->Batches == 4 &&
          fixture.Resolves == 4,
          "Read-only Job did not reuse its bound graph on the next Epoch.");

    fixture.Data.ActiveRows = 0;
    Check(invoke(3).Succeeded && instance->EachRows == 130 &&
          instance->BatchRows == 130 && instance->Batches == 4,
          "Empty read-only Job invoked a callback.");

    fixture.Data.ActiveRows = 65;
    instance->ThrowOnSecondBatch = true;
    const auto thrown = invoke(4);
    Check(!thrown.Succeeded && thrown.Code() == "ecs.job_callback_failed" &&
          instance->EachRows == 194,
          "Read-only Job swallowed a second-batch callback exception.");

    instance->ThrowOnSecondBatch = false;
    fixture.Data.InvalidSecondBatch = true;
    const auto invalid = invoke(5);
    Check(!invalid.Succeeded && invalid.Code() == "ecs.job_batch_invalid" &&
          instance->EachRows == 258,
          "Read-only Job accepted a malformed provider batch.");
}
}  // namespace

int main() {
    try {
        TestBatchCommand();
        TestTypedJob();
        TestReadOnlyJob();
        std::puts("stage2_ecs_batch_command: batch and typed Job paths passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_ecs_batch_command: %s\n", error.what());
        return 1;
    }
}
