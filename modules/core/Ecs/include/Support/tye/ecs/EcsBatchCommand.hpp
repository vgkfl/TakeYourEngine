#ifndef TYE_ECS_BATCH_COMMAND_HPP
#define TYE_ECS_BATCH_COMMAND_HPP

#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsCatalogApi.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

namespace tye::ecs {

struct ComponentBatchAccess final {
    TypeId Type = 0;
    CommandAccessMode Mode = CommandAccessMode::Read;
    std::uint64_t LayoutHash = 0;
    std::uint32_t Version = 0;
    std::uint32_t ElementBytes = 0;
    std::uint32_t ElementAlignment = 0;
    // Zero means a value column; With/Without are read-only presence filters.
    std::uint32_t Filter = 0;
};

template <typename T>
constexpr ComponentBatchAccess ComponentAccess(
    TypeId type, std::uint64_t layoutHash, std::uint32_t version,
    CommandAccessMode mode) noexcept {
    static_assert(sizeof(T) <= std::numeric_limits<std::uint32_t>::max());
    static_assert(alignof(T) <= std::numeric_limits<std::uint32_t>::max());
    static_assert(!std::is_empty_v<T>, "Empty components use With/Without filters.");
    return {type, mode, layoutHash, version,
            static_cast<std::uint32_t>(sizeof(T)),
            static_cast<std::uint32_t>(alignof(T))};
}

template <typename T>
constexpr ComponentBatchAccess ComponentFilter(
    TypeId type, std::uint64_t layoutHash, std::uint32_t version,
    bool absent) noexcept {
    return {type, CommandAccessMode::Read, layoutHash, version,
            std::is_empty_v<T> ? 0u : static_cast<std::uint32_t>(sizeof(T)),
            std::is_empty_v<T> ? 1u : static_cast<std::uint32_t>(alignof(T)),
            absent ? TYE_ECS_QUERY_WITHOUT_V1 : TYE_ECS_QUERY_WITH_V1};
}

// One ECS batch command is one logical DAG node. Its callback may visit many
// pages or joined entity batches under the same Run lease. Current visits
// traverse the whole pool; disjoint ranged partitions need a future ECS API.
struct EcsBatchCommand final {
    static constexpr const char* TyeStableTypeName = "tye.ecs.batch.command";
    static constexpr std::uint32_t TyeCommandFormatVersion = 1;
    static constexpr std::uint64_t TyeCommandFormatHash =
        0xc536318cb9fd0247ull;

    std::string Name;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    CommandScopeSet Scopes;
    ModuleGenerationOwner Owner;
    std::shared_ptr<void> Instance;
    std::shared_ptr<const CommandContextTable> Contexts;
    SchedulerCommandInvoke Invoke = nullptr;
};

using EcsBatchSystemHost = SystemHost<EcsBatchCommand>;

class EcsBatchWorldAdapter final : public WorldCommandSystemHost {
public:
    EcsBatchWorldAdapter(std::string name, ModuleGenerationOwner owner)
        : WorldCommandSystemHost(std::move(name), owner) {
        RegisterInput<EcsBatchCommand>(
            [](const CommandPackage<EcsBatchCommand>& input,
               Builder& output, HostBuildContext&) -> Result<void> {
                return output.TransformFrom(input, [](const EcsBatchCommand& source) {
                    WorldCommand command;
                    command.Name = source.Name;
                    command.Affinity = source.Affinity;
                    command.Scopes = source.Scopes;
                    command.Owner = source.Owner;
                    command.Instance = source.Instance;
                    command.Contexts = source.Contexts;
                    command.Invoke = source.Invoke;
                    return Result<WorldCommand>::Success(std::move(command));
                });
            });
    }

};

class EcsBatchView final {
public:
    EcsBatchView(const EcsBatchView&) = delete;
    EcsBatchView& operator=(const EcsBatchView&) = delete;
    EcsBatchView(EcsBatchView&&) = delete;
    EcsBatchView& operator=(EcsBatchView&&) = delete;

    [[nodiscard]] bool IsValid() const noexcept { return _world != nullptr; }

    std::uint32_t VisitReadPage(std::uint32_t column, bool includeEntities,
                                TyeEcsReadPageV1 callback,
                                void* context) const noexcept {
        if (!IsValid() || !_read.VisitPage || column >= _count || HasFilters())
            return TYE_ECS_INVALID_V1;
        return _read.VisitPage(
            _world, _access[column].Type, includeEntities ? 1u : 0u,
            callback, context);
    }

    std::uint32_t VisitWritePage(std::uint32_t column, bool includeEntities,
                                 TyeEcsWritePageV1 callback,
                                 void* context) const noexcept {
        if (!IsValid() || !_write.VisitPage || column >= _count || HasFilters() ||
            _access[column].Mode != CommandAccessMode::Write)
            return TYE_ECS_INVALID_V1;
        return _write.VisitPage(
            _world, _access[column].Type, includeEntities ? 1u : 0u,
            callback, context);
    }

    std::uint32_t VisitReadJoin(TyeEcsReadJoinV1 callback,
                                void* context) const noexcept {
        if (!IsValid() || !_read.VisitJoin) return TYE_ECS_INVALID_V1;
        if (HasFilters()) {
            if (!_query.VisitRead) return TYE_ECS_INVALID_V1;
            const auto terms = QueryTerms(false);
            return _query.VisitRead(_world, terms.data(), _count, callback, context);
        }
        std::array<std::uint64_t, TYE_ECS_JOIN_TYPES_LIMIT_V1> types{};
        for (std::uint32_t i = 0; i < _count; ++i) types[i] = _access[i].Type;
        return _read.VisitJoin(
            _world, types.data(), _count, callback, context);
    }

    std::uint32_t VisitWriteJoin(TyeEcsWriteJoinV1 callback,
                                 void* context) const noexcept {
        if (!IsValid() || !_write.VisitJoin) return TYE_ECS_INVALID_V1;
        if (HasFilters()) {
            if (!_query.VisitWrite) return TYE_ECS_INVALID_V1;
            const auto terms = QueryTerms(true);
            return _query.VisitWrite(_world, terms.data(), _count, callback, context);
        }
        std::array<std::uint64_t, TYE_ECS_JOIN_TYPES_LIMIT_V1> types{};
        std::array<std::uint8_t, TYE_ECS_JOIN_TYPES_LIMIT_V1> flags{};
        bool anyWrite = false;
        for (std::uint32_t i = 0; i < _count; ++i) {
            types[i] = _access[i].Type;
            const bool write = _access[i].Mode == CommandAccessMode::Write;
            flags[i] = write ? TYE_ECS_ACCESS_WRITE_V1 : TYE_ECS_ACCESS_READ_V1;
            anyWrite |= write;
        }
        if (!anyWrite) return TYE_ECS_INVALID_V1;
        return _write.VisitJoin(
            _world, types.data(), flags.data(), _count, callback, context);
    }

private:
    friend class EcsBatchBinding;

    bool HasFilters() const noexcept {
        for (std::uint32_t i = 0; i < _count; ++i)
            if (_access[i].Filter) return true;
        return false;
    }

    std::array<TyeEcsQueryTermV1, TYE_ECS_JOIN_TYPES_LIMIT_V1>
    QueryTerms(bool writable) const noexcept {
        std::array<TyeEcsQueryTermV1, TYE_ECS_JOIN_TYPES_LIMIT_V1> terms{};
        for (std::uint32_t i = 0; i < _count; ++i)
            terms[i] = {_access[i].Type, _access[i].Filter ? _access[i].Filter :
                (writable && _access[i].Mode == CommandAccessMode::Write
                    ? TYE_ECS_QUERY_WRITE_V1 : TYE_ECS_QUERY_READ_V1)};
        return terms;
    }

    EcsBatchView(ControlLease<EcsControlApi> control,
                  std::array<ComponentBatchAccess, TYE_ECS_JOIN_TYPES_LIMIT_V1> access,
                  std::uint32_t count)
        : _control(std::move(control)), _access(access), _count(count) {
        const auto& api = _control.Api();
        _read = api.Read;
        _write = api.Write;
        _query = api.Query;
        _world = api.GetWorld ? api.GetWorld(_control.Instance()) : nullptr;
    }

    ControlLease<EcsControlApi> _control;
    TyeEcsReadApiV1 _read{};
    TyeEcsWriteApiV1 _write{};
    TyeEcsQueryApiV1 _query{};
    std::array<ComponentBatchAccess, TYE_ECS_JOIN_TYPES_LIMIT_V1> _access{};
    std::uint32_t _count = 0;
    void* _world = nullptr;
};

class EcsBatchBinding final {
public:
    Result<void> Bind(CommandBindContext& context,
                      std::span<const ComponentBatchAccess> access) {
        if (access.empty() || access.size() > TYE_ECS_JOIN_TYPES_LIMIT_V1)
            return Result<void>::Failure(
                "ecs.batch_access_count_invalid",
                "An ECS batch needs one to eight component access declarations.");
        for (std::size_t i = 0; i < access.size(); ++i) {
            if (access[i].Type == 0 || access[i].LayoutHash == 0 ||
                access[i].Version == 0 ||
                (!access[i].Filter && access[i].ElementBytes == 0) ||
                (access[i].Filter &&
                 (access[i].Mode != CommandAccessMode::Read ||
                  (access[i].Filter != TYE_ECS_QUERY_WITH_V1 &&
                   access[i].Filter != TYE_ECS_QUERY_WITHOUT_V1))) ||
                !std::has_single_bit(access[i].ElementAlignment) ||
                (access[i].Mode != CommandAccessMode::Read &&
                 access[i].Mode != CommandAccessMode::Write))
                return Result<void>::Failure(
                    "ecs.batch_access_invalid",
                    "An ECS batch requires a complete component contract.");
            for (std::size_t prior = 0; prior < i; ++prior)
                if (access[prior].Type == access[i].Type)
                    return Result<void>::Failure(
                        "ecs.batch_access_duplicate",
                        "An ECS batch may declare a component only once.");
        }
        auto& world = context.Get<WorldContext>();
        auto control = context.Read(world.Get<EcsControlApi>());
        if (!control)
            return Result<void>::Failure(control.GetError());
        const auto owner = control.Value().Owner();
        const auto worldId = world.GetWorld();
        if (!owner.IsValid() || !worldId.IsValid())
            return Result<void>::Failure(
                "ecs.batch_identity_invalid",
                "An ECS batch requires an exact ECS provider and World.");

        auto* capabilities = static_cast<CapabilityContext*>(
            context.Resolve(StableTypeIdOf<CapabilityContext>()));
        if (capabilities == nullptr)
            return Result<void>::Failure(
                "ecs.batch_catalog_unavailable",
                "The ECS catalog capability context is unavailable.");
        const CapabilityRequirement requirement{
            EcsCatalogApi::TyeCapabilityId,
            EcsCatalogApi::TyeCapabilityVersion,
            static_cast<std::uint32_t>(sizeof(EcsCatalogApi)),
            EcsCatalogApi::TyeCapabilityContractHash};
        auto catalog = capabilities->AcquireDataForOwner(requirement, owner);
        if (!catalog)
            return Result<void>::Failure(catalog.GetError());
        const auto& proof = catalog.Value();
        // The recorded World Control binding fixes the provider generation in
        // the plan. Its Run token revalidates that generation. The catalog is
        // immutable within the same module generation, so this capability
        // lease is only needed while checking layouts at Bind.
        if (proof.Owner != owner)
            return Result<void>::Failure(
                "ecs.batch_catalog_owner_mismatch",
                "The ECS catalog and World Control must share a module generation.");
        if (!proof.Lifetime || proof.Interface == nullptr ||
            proof.InterfaceSize < sizeof(EcsCatalogApi) ||
            proof.Version < EcsCatalogApi::TyeCapabilityVersion ||
            proof.ContractHash != EcsCatalogApi::TyeCapabilityContractHash)
            return Result<void>::Failure(
                "ecs.batch_catalog_invalid",
                "The exact ECS catalog capability has an invalid contract.");
        const auto& api = *static_cast<const EcsCatalogApi*>(proof.Interface);
        if (api.StructSize < sizeof(EcsCatalogApi) || api.Lookup == nullptr)
            return Result<void>::Failure(
                "ecs.batch_catalog_invalid",
                "The ECS catalog lookup interface is incomplete.");
        for (const auto& expected : access) {
            EcsCatalogEntry actual{};
            if (api.Lookup(expected.Type, &actual) != TYE_ECS_OK_V1 ||
                actual.Contract.TypeId != expected.Type ||
                actual.Contract.LayoutHash != expected.LayoutHash ||
                actual.Contract.Version != expected.Version ||
                actual.Contract.ElementBytes != expected.ElementBytes ||
                actual.ElementAlignment != expected.ElementAlignment ||
                (expected.ElementBytes == 0
                    ? (actual.Kind < TYE_ECS_COMPONENT_MARKER_V1 ||
                       actual.Kind > TYE_ECS_COMPONENT_LAYER_V1)
                    : actual.Kind != TYE_ECS_COMPONENT_DATA_V1))
                return Result<void>::Failure(
                    "ecs.batch_component_contract_mismatch",
                    "The ECS provider does not expose the requested component layout.");
        }

        // The packed module and World identities are exact. Mixing in the code
        // generation can only merge unrelated access keys on a hash collision,
        // which is conservative for scheduling.
        std::uint64_t provider =
            (static_cast<std::uint64_t>(owner.Module.Index) << 32u) |
            owner.Module.Generation;
        provider ^= owner.CodeGeneration + 0x9e3779b97f4a7c15ull +
                    (provider << 6u) + (provider >> 2u);
        if (provider == 0) provider = 1;
        const std::uint64_t object =
            (static_cast<std::uint64_t>(worldId.Index) << 32u) |
            worldId.Generation;
        std::array<ComponentBatchAccess, TYE_ECS_JOIN_TYPES_LIMIT_V1>
            candidateAccess{};
        for (std::size_t i = 0; i < access.size(); ++i) {
            auto declared = context.DeclareAccess(
                {ControlCommandAccessDomain, provider, object, access[i].Type},
                access[i].Mode, "ecs-component-batch");
            if (!declared) return declared;
            candidateAccess[i] = access[i];
        }
        _access = candidateAccess;
        _count = static_cast<std::uint32_t>(access.size());
        _control = std::move(control).Value();
        return Result<void>::Success();
    }

    template <typename Callback>
    Result<void> WithBatch(CommandRunContext& context, Callback&& callback) {
        static_assert(std::is_void_v<std::invoke_result_t<Callback&, EcsBatchView&>>,
                      "An ECS batch callback must complete synchronously.");
        if (!_control.IsValid() || _count == 0)
            return Result<void>::Failure(
                "ecs.batch_unbound", "The ECS batch was not bound.");
        auto lease = context.Read(_control);
        if (!lease)
            return Result<void>::Failure(lease.GetError());
        try {
            EcsBatchView batch(std::move(lease).Value(), _access, _count);
            if (!batch.IsValid())
                return Result<void>::Failure(
                    "ecs.batch_world_missing", "The ECS Control has no World.");
            std::forward<Callback>(callback)(batch);
            return Result<void>::Success();
        } catch (...) {
            return Result<void>::Failure(
                "ecs.batch_callback_failed",
                "The ECS batch callback or Control lease failed.");
        }
    }

private:
    ControlBinding<EcsControlApi> _control;
    std::array<ComponentBatchAccess, TYE_ECS_JOIN_TYPES_LIMIT_V1> _access{};
    std::uint32_t _count = 0;
};

}  // namespace tye::ecs

#endif
