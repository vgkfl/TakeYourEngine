#include "WorldManagerPrivate.hpp"

namespace tye::worldmanager_detail {
std::atomic<std::uint64_t> NextWorldScopeProviderId{1};

std::atomic<std::uint32_t> NextLauncherBindingIndex{0};

std::atomic<bool> PlanSnapshotFinishFailureForTesting{false};

Result<std::shared_ptr<LocationPreparationInputs>> MakeLocationPreparationInputs(
    const std::shared_ptr<LocationDirectory>& directory, std::uint64_t deadlineNs) {
    auto budget = directory->ReserveHostStorage(sizeof(LocationPreparationInputs) + 64);
    if (!budget) return Result<std::shared_ptr<LocationPreparationInputs>>::Failure(budget.GetError());
    auto charged = budget.Value().Commit();
    if (!charged) return Result<std::shared_ptr<LocationPreparationInputs>>::Failure(charged.GetError());
    auto inputs = std::shared_ptr<LocationPreparationInputs>(
        new LocationPreparationInputs{}, [](LocationPreparationInputs* value) noexcept {
            // The estimate includes this allocation. Keep the original token
            // through delete; a surviving weak control block must not retain it.
            auto storage = std::move(value->Budget);
            delete value;
        });
    // If either allocation above throws, the original outer token still covers
    // destruction of any partially prepared owner and its storage.
    inputs->Budget = std::move(budget).Value();
    auto identity = directory->AllocateTransactionIdentity();
    if (!identity) return Result<std::shared_ptr<LocationPreparationInputs>>::Failure(identity.GetError());
    inputs->Transaction = identity.Value();
    inputs->DeadlineNs = deadlineNs;
    return Result<std::shared_ptr<LocationPreparationInputs>>::Success(std::move(inputs));
}

Result<void> AppendHostPortEdges(std::vector<CommandPackageEdge>& edges,
                                std::span<const CommandPackageEdge> pending,
                                BudgetLedger* budget, BudgetScopeOwner owner) {
    if (pending.empty()) return Result<void>::Success();
    const auto original = edges.size();
    constexpr auto maximum = std::min<std::uintmax_t>(
        std::numeric_limits<std::ptrdiff_t>::max(),
        std::min<std::uintmax_t>(std::numeric_limits<std::size_t>::max(),
            std::numeric_limits<std::uint64_t>::max()) / sizeof(std::size_t));
    if (original > maximum || pending.size() > maximum - original)
        throw std::length_error("World HostPort edge index capacity overflow");
    const auto count = original + pending.size();
    // This local scratch predates Scheduler plan admission. Never borrow a later
    // graph token; the same Host ledger owns this independent live reservation.
    BudgetReservation reservation;
    if (budget != nullptr) {
        auto reserved = budget->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, count * sizeof(std::size_t),
            budget->Config().GraphEstimateVersion, owner});
        if (!reserved) return Result<void>::Failure(reserved.GetError());
        reservation = std::move(reserved).Value();
        auto committed = reservation.Commit();
        if (!committed) return committed;
    }
    // Fixed array payload estimate excludes allocator metadata/RSS. It is
    // destroyed before reservation on every exit; no reallocation or growth.
    auto storage = std::make_unique<std::size_t[]>(count);
    std::span<std::size_t> index(storage.get(), count);
    std::iota(index.begin(), index.end(), std::size_t{0});
    const auto edgeAt = [&](std::size_t ordinal) -> const CommandPackageEdge& {
        return ordinal < original ? edges[ordinal] : pending[ordinal - original];
    };
    const auto key = [](const CommandPackageEdge& edge) {
        return std::tuple{edge.Dependency.Origin.Host, edge.Dependency.Origin.Slot,
            edge.Dependency.Origin.Generation, edge.Dependency.ExpansionIndex,
            edge.Command.Origin.Host, edge.Command.Origin.Slot,
            edge.Command.Origin.Generation, edge.Command.ExpansionIndex, edge.Kind};
    };
    std::sort(index.begin(), index.end(), [&](std::size_t a, std::size_t b) {
        const auto left = key(edgeAt(a)), right = key(edgeAt(b));
        return left < right || (left == right && a < b);
    });
    for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto wanted = key(pending[i]);
        const auto first = std::lower_bound(index.begin(), index.end(), wanted,
            [&](std::size_t ordinal, const auto& value) { return key(edgeAt(ordinal)) < value; });
        // Every pending edge is indexed. Only the first occurrence can append;
        // original duplicates and Kind variants are never removed or upgraded.
        if (*first == original + i) edges.push_back(pending[i]);
    }
    return Result<void>::Success();
}

WorldHandle DecodeWorldScope(SchedulerScopeId scope) noexcept {
    return WorldHandle{
        static_cast<std::uint32_t>(scope.Object >> 32u),
        static_cast<std::uint32_t>(scope.Object),
    };
}

void SetModuleError(
    abi::ModuleError* error,
    const char* code,
    const char* message) noexcept {
    if (error == nullptr) return;
    *error = {};
    const auto copy = [](char* target, std::size_t capacity, const char* value) {
        if (capacity == 0 || value == nullptr) return;
        const auto length = std::min(std::strlen(value), capacity - 1);
        std::memcpy(target, value, length);
        target[length] = '\0';
    };
    copy(error->Code, abi::ModuleErrorCodeCapacity, code);
    copy(error->Message, abi::ModuleErrorMessageCapacity, message);
}

std::uint64_t TakeControlIdentity(std::uint64_t& next) noexcept {
    if (!next || next > std::numeric_limits<std::uint32_t>::max()) return 0;
    return next++;
}

std::uint64_t AsyncFeatureMask(
    const AsyncCapabilitySnapshot& capability) noexcept {
    return capability.Grant.GrantedFeatures;
}

AsyncRuntimeGrant MakeRuntimeAsyncGrant(
    ModuleGenerationOwner owner,
    AsyncScopeIdentity scope,
    const AsyncCapabilitySnapshot& capability) noexcept {
    AsyncRuntimeGrant result;
    result.Scope = scope;
    result.GrantedFeatures = capability.Grant.GrantedFeatures;
    result.Selection = capability.Grant.Selection;
    result.SelectionFingerprint = capability.Grant.SelectionFingerprint;
    result.QueueDepth = capability.Grant.QueueDepth;
    result.MaxAdmittedTasks = capability.Grant.MaxAdmittedTasks;
    result.MaxExecutingTasks = capability.Grant.MaxExecutingTasks;
    result.MaxNestedDepth = capability.Grant.MaxNestedDepth;
    result.WorkBudgetBytes = capability.Grant.WorkBudgetBytes;
    result.ResultBudgetBytes = capability.Grant.ResultBudgetBytes;
    result.SynchronousFallbackSelected =
        capability.Grant.SynchronousFallbackSelected;
    result.PackageRevision = capability.PackageRevision;
    result.PolicyRevision = capability.Grant.PolicyRevision;
    result.DeclarationHash = capability.DeclarationHash;
    result.ManifestFingerprint = capability.ManifestFingerprint;
    result.PlanInputFingerprint = capability.PlanInputFingerprint;
    result.PlanFingerprint =
        ComputeAsyncRuntimePlanFingerprint(owner, result);
    return result;
}
} // namespace tye::worldmanager_detail

namespace tye::world_test {
bool SeedNextScopeProviderIdentityForTesting(std::uint64_t next) noexcept {
    if (!next) return false;
    auto& counter = worldmanager_detail::NextWorldScopeProviderId;
    auto current = counter.load(std::memory_order_relaxed);
    while (current && next >= current) {
        if (counter.compare_exchange_weak(current, next,
                std::memory_order_relaxed)) return true;
    }
    return false;
}
} // namespace tye::world_test
namespace tye::world_test {
TyeAbiOpaqueHandle TakeControlIdentityForTesting(std::uint64_t& next, std::uint64_t provider) noexcept {
    return EncodeControlToken({TakeControlIdentity(next), provider});
}

std::shared_ptr<AccessProviderSession> AccessSessionFromHost(
    const TyeAbiObjectHostContext& host) noexcept {
    return host.Resources.Context
        ? ObjectHostAccessSession(*static_cast<CAbiObjectHostServices*>(host.Resources.Context)) : nullptr;
}

CAbiResourceBridgeProbe MakeCAbiResourceBridgeProbe(
    ModuleGenerationOwner owner,
    WorldHandle world,
    abi::ResourceHostApi resources) noexcept {
    try {
        auto lifetime = CreateCAbiObjectHostServices(
            owner,
            world,
            resources,
            abi::ControlAccessHostApi{},
            abi::HostPortHostApi{},
            nullptr,
            nullptr,
            nullptr);
        const auto* host = &ObjectHostContext(*lifetime);
        return CAbiResourceBridgeProbe{std::move(lifetime), host};
    } catch (...) {
        return {};
    }
}

void BeginCAbiResourceBridgeRetirement(
    const std::shared_ptr<void>& lifetime) noexcept {
    if (lifetime != nullptr) {
        BeginObjectHostRetire(*static_cast<CAbiObjectHostServices*>(lifetime.get()));
    }
}

std::size_t CAbiResourceBridgeMintCount(
    const std::shared_ptr<void>& lifetime) noexcept {
    return lifetime == nullptr
               ? 0
               : ObjectHostActiveLeaseUsesForTesting(
                     *static_cast<CAbiObjectHostServices*>(lifetime.get()));
}
} // namespace tye::world_test
namespace tye::worldmanager_detail {
TyeAbiObjectHostContext MakeCAbiObjectHostContext(
    ModuleGenerationOwner owner,
    WorldHandle world,
    DiagnosticBridge* diagnostics) noexcept {
    TyeAbiObjectHostContext host{};
    host.StructSize = sizeof(host);
    host.InterfaceVersion = 1;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    host.Owner = ToCAbi(owner);
    host.World = ToCAbi(world);
    host.Extensions = MakeCAbiHostExtensionQuery(
        TYE_ABI_HOST_SCOPE_OBJECT, diagnostics, false);
    host.Diagnostics = MakeCAbiObjectDiagnosticHost(diagnostics);
    return host;
}

std::uint64_t EncodeIdentity(std::uint32_t index, std::uint32_t generation) {
    return (static_cast<std::uint64_t>(generation) << 32u) |
           static_cast<std::uint64_t>(index);
}
} // namespace tye::worldmanager_detail
