#ifndef TYE_CORE_EXECUTION_RUNTIME_PLAN_HPP
#define TYE_CORE_EXECUTION_RUNTIME_PLAN_HPP

// Internal kernel contract. This header is never installed for modules.

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include <Scheduler/include/Interface/tye/system/SchedulerCommand.hpp>
#include <Scheduler/include/Support/tye/system/CommandPackage.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerScope.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncRuntimeTypes.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandAccessGrantSet.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandPlacementGrant.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleGenerationPolicy.hpp>

namespace tye {

// A PlanUnitId is an identity supplied by the owner of a runtime plan. It is
// deliberately independent from SchedulerScopeId: a scope is a run-time
// qualification, not the source of a plan unit's identity.
struct PlanUnitId final {
    TypeId Domain = 0;
    std::uint64_t Provider = 0;
    std::uint64_t Object = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Domain != 0 && Provider != 0 && Object != 0;
    }

    friend constexpr bool operator==(
        const PlanUnitId&,
        const PlanUnitId&) = default;
};

struct PlanUnitIdHash final {
    std::size_t operator()(PlanUnitId value) const noexcept {
        return static_cast<std::size_t>(value.Domain) ^
               (static_cast<std::size_t>(value.Provider) << 1u) ^
               (static_cast<std::size_t>(value.Object) << 7u);
    }
};

struct PlanUnitRevision final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }

    friend constexpr bool operator==(
        const PlanUnitRevision&,
        const PlanUnitRevision&) = default;
};

struct PlanUnitFingerprint final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }

    friend constexpr bool operator==(
        const PlanUnitFingerprint&,
        const PlanUnitFingerprint&) = default;
};

// Version fields describe the complete set of inputs used to construct one
// immutable unit. Fingerprints are for reuse; revisions are for ordering and
// stale-candidate rejection.
struct ExecutionPlanVersion final {
    std::uint64_t TopologyRevision = 0;
    std::uint64_t BindingRevision = 0;
    std::uint64_t CodeRevision = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return TopologyRevision != 0 && BindingRevision != 0 &&
               CodeRevision != 0;
    }

    friend constexpr bool operator==(
        const ExecutionPlanVersion&,
        const ExecutionPlanVersion&) = default;
};

enum class RuntimePlanRelationKind : std::uint8_t {
    Dependency,
    Ordering,
    ResourceConflict,
    PartitionCoupling,
};

// Validation is owned by the World that produced a plan unit. Inherit is
// reserved for Static/Core units, whose policy is supplied by SchedulerConfig.
enum class RuntimePlanValidationMode : std::uint8_t {
    Inherit,
    Release,
    Debug,
    Safe,
};

struct RuntimePlanRelation final {
    PlanUnitId From;
    PlanUnitId To;
    RuntimePlanRelationKind Kind = RuntimePlanRelationKind::Ordering;

    friend constexpr bool operator==(
        const RuntimePlanRelation&,
        const RuntimePlanRelation&) = default;
};

enum class RuntimePlanUnitScopeKind : std::uint8_t {
    Core,
    World,
    Static,
};

struct RuntimePlanModulePin final {
    ModuleGenerationOwner Owner;
    ModuleGenerationPolicy Policy = ModuleGenerationPolicy::MultiGeneration;
    bool SharedStatic = false;
    std::uint64_t AsyncFeatures = 0;
    AsyncRuntimeGrant Async;
    // Synchronous modules also have immutable declaration/plan inputs.
    std::uint64_t DeclarationHash = 0;
    std::uint64_t ManifestFingerprint = 0;
    std::uint64_t PlanInputFingerprint = 0;
    std::uint32_t PackageRevision = 0;
    std::uint64_t PlanPolicyFingerprint = 0;
    std::uint64_t PlacementFingerprint = 0;

    friend constexpr bool operator==(
        const RuntimePlanModulePin&,
        const RuntimePlanModulePin&) = default;
};

inline bool LessRuntimePlanModulePin(const RuntimePlanModulePin& left, const RuntimePlanModulePin& right) noexcept {
    if (left.Owner.Module.Index != right.Owner.Module.Index) return left.Owner.Module.Index < right.Owner.Module.Index;
    if (left.Owner.Module.Generation != right.Owner.Module.Generation) return left.Owner.Module.Generation < right.Owner.Module.Generation;
    if (left.Owner.CodeGeneration != right.Owner.CodeGeneration) return left.Owner.CodeGeneration < right.Owner.CodeGeneration;
    if (left.Policy != right.Policy) return left.Policy < right.Policy;
    if (left.SharedStatic != right.SharedStatic) return left.SharedStatic < right.SharedStatic;
    if (left.AsyncFeatures != right.AsyncFeatures) return left.AsyncFeatures < right.AsyncFeatures;
    if (left.Async.PlanFingerprint != right.Async.PlanFingerprint) return left.Async.PlanFingerprint < right.Async.PlanFingerprint;
    if (left.DeclarationHash != right.DeclarationHash) return left.DeclarationHash < right.DeclarationHash;
    if (left.ManifestFingerprint != right.ManifestFingerprint) return left.ManifestFingerprint < right.ManifestFingerprint;
    if (left.PlanInputFingerprint != right.PlanInputFingerprint) return left.PlanInputFingerprint < right.PlanInputFingerprint;
    if (left.PackageRevision != right.PackageRevision) return left.PackageRevision < right.PackageRevision;
    if (left.PlanPolicyFingerprint != right.PlanPolicyFingerprint) return left.PlanPolicyFingerprint < right.PlanPolicyFingerprint;
    return left.PlacementFingerprint < right.PlacementFingerprint;
}

struct RuntimePlanResourceLayout final {
    CommandAccessKey Owner;
    std::uint64_t LayoutRevision = 0;
    const void* ValidationContext = nullptr;
    CommandAccessLayoutValidator Validate = nullptr;
    CommandAccessLayoutClaim TryClaim = nullptr;
    CommandAccessLayoutClaimRelease ReleaseClaim = nullptr;
    std::shared_ptr<const void> ValidationLifetime;

    friend bool operator==(
        const RuntimePlanResourceLayout&,
        const RuntimePlanResourceLayout&) = default;
};

inline bool LessRuntimePlanResourceLayout(
    const RuntimePlanResourceLayout& left, const RuntimePlanResourceLayout& right) noexcept {
    return std::tie(left.Owner.Domain, left.Owner.Provider, left.Owner.Object, left.Owner.Type, left.LayoutRevision) <
           std::tie(right.Owner.Domain, right.Owner.Provider, right.Owner.Object, right.Owner.Type, right.LayoutRevision);
}

struct RuntimePlanCapabilityBinding final {
    TypeId Capability = 0;
    ModuleGenerationOwner Provider;
    std::uint64_t Revision = 0;
    LogicalCommandId Command;

    friend constexpr bool operator==(
        const RuntimePlanCapabilityBinding&,
        const RuntimePlanCapabilityBinding&) = default;
};

inline bool LessRuntimePlanCapabilityBinding(
    const RuntimePlanCapabilityBinding& left, const RuntimePlanCapabilityBinding& right) noexcept {
    return std::tie(left.Capability, left.Provider.Module.Index, left.Provider.Module.Generation,
                    left.Provider.CodeGeneration, left.Revision, left.Command.Host, left.Command.Slot, left.Command.Generation) <
           std::tie(right.Capability, right.Provider.Module.Index, right.Provider.Module.Generation,
                    right.Provider.CodeGeneration, right.Revision, right.Command.Host, right.Command.Slot, right.Command.Generation);
}

struct RuntimePlanHostPortBinding final {
    std::uint64_t PortIdentity = 0;
    std::uint64_t ConnectionIdentity = 0;
    TypeId Port = 0;
    ModuleGenerationOwner Provider;
    ModuleGenerationOwner Consumer;
    PlanUnitId ProviderUnit;
    PlanUnitId ConsumerUnit;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
    std::uint64_t ScopeRevision = 0;
    std::shared_ptr<const void> ProviderLifetime;
    std::shared_ptr<const void> ConsumerLifetime;

    friend bool operator==(
        const RuntimePlanHostPortBinding&,
        const RuntimePlanHostPortBinding&) = default;
};

struct RuntimePlanLauncherBinding final {
    std::uint64_t BindingIdentity = 0;
    std::uint64_t Revision = 0;
    WorldHandle World;
    TypeId Launcher = 0;
    TypeId Control = 0;
    ModuleGenerationOwner Owner;
    std::uint64_t PortIdentity = 0;
    PlanUnitId LauncherUnit;
    PlanUnitId WorldUnit;
    abi::LauncherActivation Activation = abi::LauncherActivation::OnDemand;
    std::shared_ptr<const void> CodeLifetime;

    friend bool operator==(
        const RuntimePlanLauncherBinding&,
        const RuntimePlanLauncherBinding&) = default;
};

// Immutable, kernel-only publication evidence. Modules never see this layout;
// it accompanies a plan unit only while Scheduler proves an independent swap.
struct RuntimePlanPublicationMetadata final {
    RuntimePlanUnitScopeKind Scope = RuntimePlanUnitScopeKind::Core;
    WorldHandle World;
    AsyncScopeIdentity AsyncScope;
    bool ProofComplete = true;
    bool AccessGrantsValid = true;
    std::vector<RuntimePlanModulePin> ModulePins;
    std::vector<RuntimePlanResourceLayout> ResourceLayouts;
    std::vector<RuntimePlanCapabilityBinding> Capabilities;
    std::vector<RuntimePlanHostPortBinding> HostPorts;
    std::vector<RuntimePlanLauncherBinding> LauncherBindings;
    std::vector<AsyncTriggerBindingSpec> AsyncTriggers;

    friend bool operator==(
        const RuntimePlanPublicationMetadata&,
        const RuntimePlanPublicationMetadata&) = default;
};

inline PlanUnitFingerprint MakePlanUnitFingerprint(
    PlanUnitId id,
    PlanUnitRevision revision,
    ExecutionPlanVersion version,
    const CommandPackage<SchedulerCommand>& commands,
    RuntimePlanValidationMode validation =
        RuntimePlanValidationMode::Inherit,
    const RuntimePlanPublicationMetadata& publication = {}) noexcept {
    std::uint64_t value = 1469598103934665603ull;
    auto append = [&](std::uint64_t part) {
        value ^= part;
        value *= 1099511628211ull;
    };
    append(id.Domain);
    append(id.Provider);
    append(id.Object);
    append(revision.Value);
    append(version.TopologyRevision);
    append(version.BindingRevision);
    append(version.CodeRevision);
    append(commands.SourceHost);
    append(commands.SourceRevision);
    append(commands.SourcePlanInputs.size());
    for (const auto& input : commands.SourcePlanInputs) { append(input.first); append(input.second); }
    if (!commands.HostPlacements().empty()) {
        append(MakeTypeId("tye.host.command-placement.v1"));
        append(commands.HostPlacements().size());
        for (const auto& placement : commands.HostPlacements()) {
            append(placement.Node.Origin.Host); append(placement.Node.Origin.Slot);
            append(placement.Node.Origin.Generation);
            append(placement.Node.ExpansionIndex);
            append(placement.Declaration.Kind); append(placement.Declaration.Role);
            append(placement.Grant ? 1 : 0);
            if (placement.Grant) placement.Grant->AppendIdentity(append);
        }
    }
    append(commands.Nodes.size());
    append(commands.Edges.size());
    append(commands.CheckPoints.size());
    append(commands.Placements.size());
    append(commands.Accesses.size());
    append(commands.Exports.size());
    append(commands.CodeLifetimes.size());
    append(static_cast<std::uint64_t>(validation));
    append(static_cast<std::uint64_t>(publication.Scope));
    append(publication.World.Index);
    append(publication.World.Generation);
    append(static_cast<std::uint64_t>(publication.AsyncScope.Kind));
    append(publication.AsyncScope.Identity);
    append(publication.AsyncScope.Generation);
    append(publication.ProofComplete ? 1 : 0);
    if (!commands.HostAccessGrants().empty()) {
        append(CanonicalAccessDomain);
        append(publication.AccessGrantsValid ? 1 : 0);
        append(commands.HostAccessGrants().size());
    }
    for (const auto& set : commands.HostAccessGrants()) {
        if (!set) { append(0); continue; }
        append(set->Directory()); append(set->Command().Host); append(set->Command().Slot); append(set->Command().Generation);
        append(set->Owner().Module.Index); append(set->Owner().Module.Generation); append(set->Owner().CodeGeneration);
        append(static_cast<std::uint64_t>(set->Scope().Kind)); append(set->Scope().Identity); append(set->Scope().Generation);
        append(set->Entries().size());
        for (const auto& entry : set->Entries()) {
            append(entry.Provider.Module.Index); append(entry.Provider.Module.Generation); append(entry.Provider.CodeGeneration);
            append(static_cast<std::uint64_t>(entry.ProviderScope.Kind)); append(entry.ProviderScope.Identity); append(entry.ProviderScope.Generation);
            append(entry.Begin); append(entry.End); append(entry.LayoutRevision);
            for (std::size_t i = 0; i < entry.AccessCount; ++i) {
                const auto& access = entry.Accesses[i];
                append(access.Key.Domain); append(access.Key.Provider); append(access.Key.Object); append(access.Key.Type);
                append(static_cast<std::uint64_t>(access.Mode));
            }
        }
    }
    const auto appendUnordered = [&](const auto& values, auto hashValue) {
        std::uint64_t xorValue = 0;
        std::uint64_t sumValue = 0;
        for (const auto& item : values) {
            const auto itemHash = hashValue(item);
            xorValue ^= itemHash;
            sumValue += itemHash;
        }
        append(values.size());
        append(xorValue);
        append(sumValue);
    };
    const auto mix = [](std::initializer_list<std::uint64_t> parts) noexcept {
        std::uint64_t hash = 1469598103934665603ull;
        for (const auto part : parts) {
            hash ^= part;
            hash *= 1099511628211ull;
        }
        return hash;
    };
    appendUnordered(commands.Triggers, [&](const auto& trigger) {
        auto hash = mix({trigger.Host, trigger.Trigger, trigger.Producer.Origin.Host,
            trigger.Producer.Origin.Slot, trigger.Producer.Origin.Generation, trigger.Producer.ExpansionIndex,
            trigger.ReleasePoint.Host, trigger.ReleasePoint.Point, trigger.QueueDepth, trigger.Targets.size()});
        for (const auto& target : trigger.Targets) hash ^= mix({target.Command.Origin.Host,
            target.Command.Origin.Slot, target.Command.Origin.Generation, target.Command.ExpansionIndex,
            static_cast<std::uint64_t>(target.Policy)});
        return hash;
    });
    appendUnordered(publication.ModulePins, [&](const auto& pin) {
        return mix({
            pin.Owner.Module.Index,
            pin.Owner.Module.Generation,
            pin.Owner.CodeGeneration,
            static_cast<std::uint64_t>(pin.Policy),
            pin.SharedStatic ? 1ull : 0ull,
            pin.AsyncFeatures,
            pin.Async.PlanFingerprint,
            pin.DeclarationHash, pin.ManifestFingerprint,
            pin.PlanInputFingerprint, pin.PackageRevision, pin.PlanPolicyFingerprint, pin.PlacementFingerprint,
        });
    });
    appendUnordered(publication.ResourceLayouts, [&](const auto& layout) {
        return mix({
            layout.Owner.Domain,
            layout.Owner.Provider,
            layout.Owner.Object,
            layout.Owner.Type,
            layout.LayoutRevision,
        });
    });
    appendUnordered(publication.Capabilities, [&](const auto& capability) {
        return mix({
            capability.Capability,
            capability.Provider.Module.Index,
            capability.Provider.Module.Generation,
            capability.Provider.CodeGeneration,
            capability.Revision,
            capability.Command.Host,
            capability.Command.Slot,
            capability.Command.Generation,
        });
    });
    appendUnordered(publication.HostPorts, [&](const auto& port) {
        return mix({
            port.PortIdentity,
            port.ConnectionIdentity,
            port.Port,
            port.Provider.Module.Index,
            port.Provider.Module.Generation,
            port.Provider.CodeGeneration,
            port.Consumer.Module.Index,
            port.Consumer.Module.Generation,
            port.Consumer.CodeGeneration,
            port.ProviderUnit.Domain,
            port.ProviderUnit.Provider,
            port.ProviderUnit.Object,
            port.ConsumerUnit.Domain,
            port.ConsumerUnit.Provider,
            port.ConsumerUnit.Object,
            port.ContractVersion,
            port.CommandFormatVersion,
            port.ContractHash,
            port.CommandFormatHash,
            port.ScopeRevision,
        });
    });
    appendUnordered(publication.LauncherBindings, [&](const auto& binding) {
        return mix({
            binding.BindingIdentity,
            binding.Revision,
            binding.World.Index,
            binding.World.Generation,
            binding.Launcher,
            binding.Control,
            binding.Owner.Module.Index,
            binding.Owner.Module.Generation,
            binding.Owner.CodeGeneration,
            binding.PortIdentity,
            binding.LauncherUnit.Domain,
            binding.LauncherUnit.Provider,
            binding.LauncherUnit.Object,
            binding.WorldUnit.Domain,
            binding.WorldUnit.Provider,
            binding.WorldUnit.Object,
            static_cast<std::uint64_t>(binding.Activation),
        });
    });
    appendUnordered(publication.AsyncTriggers, [&](const auto& binding) {
        std::uint64_t targetXor = 0;
        std::uint64_t targetSum = 0;
        for (const auto& target : binding.Targets) {
            const auto targetHash = mix({
                target.Target.Origin.Host,
                target.Target.Origin.Slot,
                target.Target.Origin.Generation,
                target.Target.ExpansionIndex,
                static_cast<std::uint64_t>(target.Activation),
            });
            targetXor ^= targetHash;
            targetSum += targetHash;
        }
        return mix({
            binding.Trigger,
            binding.SourceHost,
            binding.PlanGeneration,
            binding.Owner.Module.Index,
            binding.Owner.Module.Generation,
            binding.Owner.CodeGeneration,
            binding.World.Identity,
            binding.World.Generation,
            binding.Producer.Origin.Host,
            binding.Producer.Origin.Slot,
            binding.Producer.Origin.Generation,
            binding.Producer.ExpansionIndex,
            binding.ReleaseCheckPoint.Host,
            binding.ReleaseCheckPoint.Point,
            binding.QueueDepth,
            binding.Targets.size(),
            targetXor,
            targetSum,
        });
    });
    return PlanUnitFingerprint{value == 0 ? 1 : value};
}

class RuntimePlanUnit final {
public:
    RuntimePlanUnit(const RuntimePlanUnit&) = delete;
    RuntimePlanUnit& operator=(const RuntimePlanUnit&) = delete;

    [[nodiscard]] PlanUnitId Id() const noexcept { return _id; }
    [[nodiscard]] PlanUnitRevision Revision() const noexcept {
        return _revision;
    }
    [[nodiscard]] PlanUnitFingerprint Fingerprint() const noexcept {
        return _fingerprint;
    }
    [[nodiscard]] ExecutionPlanVersion Version() const noexcept {
        return _version;
    }
    [[nodiscard]] const std::optional<SchedulerScopeId>& PrimaryScope()
        const noexcept {
        return _primaryScope;
    }
    [[nodiscard]] const CommandPackage<SchedulerCommand>& Commands()
        const noexcept {
        return _commands;
    }
    [[nodiscard]] RuntimePlanValidationMode Validation() const noexcept {
        return _validation;
    }
    [[nodiscard]] const RuntimePlanPublicationMetadata& Publication()
        const noexcept {
        return _publication;
    }

    static Result<std::shared_ptr<const RuntimePlanUnit>> Create(
        PlanUnitId id,
        PlanUnitRevision revision,
        PlanUnitFingerprint fingerprint,
        ExecutionPlanVersion version,
        std::optional<SchedulerScopeId> primaryScope,
        CommandPackage<SchedulerCommand> commands,
        RuntimePlanValidationMode validation =
            RuntimePlanValidationMode::Inherit,
        RuntimePlanPublicationMetadata publication = {}) {
        const auto grants = ValidateHostGrantDeclarations(commands);
        if (!grants) return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(grants.GetError());
        auto locations = HostCommandPlacementAccess::Validate(commands);
        if (!locations) return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(locations.GetError());
        for (const auto& placement : commands.HostPlacements()) if (placement.Grant) {
            if (placement.Grant->Scope() != publication.AsyncScope ||
                std::none_of(publication.ModulePins.begin(), publication.ModulePins.end(),
                    [&](const auto& pin) { return pin.Owner == placement.Grant->Owner(); }))
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure("location.plan_scope_mismatch", "Plan scope and module closure must match original location authority.");
        }
        if (!publication.AccessGrantsValid)
            return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure("access.publication_closure_invalid", "The current Host scope or provider closure rejected the grant set.");
        for (const auto& set : commands.HostAccessGrants()) {
            if (set->Scope() != publication.AsyncScope || !set->PreparationValid())
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure("access.publication_grant_stale", "A prepared grant no longer matches this publication scope.");
            for (const auto& entry : set->Entries()) {
                if (std::none_of(publication.ModulePins.begin(), publication.ModulePins.end(), [&](const auto& pin) { return pin.Owner == entry.Provider; }))
                    return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure("access.provider_outside_closure", "A grant provider is absent from the Host publication closure.");
            }
        }
        if (static_cast<std::uint8_t>(validation) >
            static_cast<std::uint8_t>(RuntimePlanValidationMode::Safe)) {
            return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                "scheduler.plan_validation_mode_invalid",
                "A runtime plan unit contains an unknown validation mode.");
        }
        if (static_cast<std::uint8_t>(publication.Scope) >
            static_cast<std::uint8_t>(RuntimePlanUnitScopeKind::Static)) {
            return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                "scheduler.plan_publication_scope_invalid",
                "A runtime plan unit contains an unknown publication scope.");
        }
        const auto lessModulePin = LessRuntimePlanModulePin;
        for (const auto& pin : publication.ModulePins) {
            if (!pin.Owner.IsValid() ||
                static_cast<std::uint8_t>(pin.Policy) >
                    static_cast<std::uint8_t>(
                        ModuleGenerationPolicy::SingleGenerationOnly) ||
                (pin.AsyncFeatures & ~AllAsyncHostFeatures) != 0) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_module_pin_invalid",
                    "A runtime plan unit contains an invalid module generation pin.");
            }
            if (pin.Async.IsValid() &&
                pin.Async.GrantedFeatures != pin.AsyncFeatures) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_grant_mismatch",
                    "A runtime plan pin async feature mask disagrees with its immutable grant.");
            }
            if (pin.AsyncFeatures != 0 && !pin.Async.IsValid()) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_grant_invalid",
                    "A runtime plan cannot grant async features without a complete Host-owned grant.");
            }
            if (pin.Async.IsValid() &&
                pin.Async.PlanFingerprint !=
                    ComputeAsyncRuntimePlanFingerprint(pin.Owner, pin.Async)) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_fingerprint_invalid",
                    "A runtime plan async grant fingerprint does not match its Host-owned inputs.");
            }
            if (pin.Async.IsValid() &&
                (!publication.AsyncScope.IsValid() ||
                 pin.Async.Scope != publication.AsyncScope)) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_scope_mismatch",
                    "A runtime plan pin async grant disagrees with the publication scope identity.");
            }
        }
        std::sort(
            publication.ModulePins.begin(), publication.ModulePins.end(),
            lessModulePin);
        for (std::size_t index = 1;
             index < publication.ModulePins.size(); ++index) {
            const auto& previous = publication.ModulePins[index - 1];
            const auto& current = publication.ModulePins[index];
            if (previous.Owner.Module == current.Owner.Module &&
                previous != current) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_module_owner_ambiguous",
                    "One runtime plan unit cannot pin two generations of the same logical module.");
            }
        }
        publication.ModulePins.erase(
            std::unique(
                publication.ModulePins.begin(), publication.ModulePins.end()),
            publication.ModulePins.end());
        for (const auto& access : commands.Accesses) {
            if (access.Key.Domain != ResourceCommandAccessDomain) continue;
            if (access.Key.Type == 0 || !access.Layout.IsValid()) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_resource_layout_unproven",
                    "A Resource command access must carry a typed host-verified layout proof.");
            }
            const auto found = std::find_if(
                publication.ResourceLayouts.begin(),
                publication.ResourceLayouts.end(),
                [&](const auto& layout) {
                    return layout.Owner == access.Key;
                });
            if (found == publication.ResourceLayouts.end()) {
                publication.ResourceLayouts.push_back(
                    RuntimePlanResourceLayout{
                        access.Key,
                        access.Layout.Revision,
                        access.Layout.Context,
                        access.Layout.Validate,
                        access.Layout.TryClaim,
                        access.Layout.ReleaseClaim,
                        access.Layout.Lifetime});
            } else if (
                found->LayoutRevision != access.Layout.Revision ||
                found->ValidationContext != access.Layout.Context ||
                found->Validate != access.Layout.Validate ||
                found->TryClaim != access.Layout.TryClaim ||
                found->ReleaseClaim != access.Layout.ReleaseClaim ||
                found->ValidationLifetime != access.Layout.Lifetime) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_resource_layout_conflict",
                    "A Resource access disagrees with its publication layout metadata.");
            }
        }
        for (const auto& layout : publication.ResourceLayouts) {
            if (!layout.Owner.IsValid() || layout.Owner.Type == 0 ||
                layout.LayoutRevision == 0 ||
                layout.ValidationContext == nullptr ||
                layout.Validate == nullptr || layout.TryClaim == nullptr ||
                layout.ReleaseClaim == nullptr ||
                !layout.ValidationLifetime) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_resource_layout_invalid",
                    "A runtime plan unit contains an invalid resource layout owner or revision.");
            }
        }
        std::sort(
            publication.ResourceLayouts.begin(),
            publication.ResourceLayouts.end(), LessRuntimePlanResourceLayout);
        publication.ResourceLayouts.erase(
            std::unique(
                publication.ResourceLayouts.begin(),
                publication.ResourceLayouts.end()),
            publication.ResourceLayouts.end());
        for (const auto& capability : publication.Capabilities) {
            if (capability.Capability == 0 ||
                !capability.Provider.IsValid() || capability.Revision == 0 ||
                !capability.Command.IsValid()) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_capability_binding_invalid",
                    "A runtime plan unit contains an invalid Capability provider or revision.");
            }
        }
        std::sort(
            publication.Capabilities.begin(), publication.Capabilities.end(),
            LessRuntimePlanCapabilityBinding);
        publication.Capabilities.erase(
            std::unique(
                publication.Capabilities.begin(),
                publication.Capabilities.end()),
            publication.Capabilities.end());
        const auto lessHostPort = [](const auto& left, const auto& right) {
            if (left.ConnectionIdentity != right.ConnectionIdentity) {
                return left.ConnectionIdentity < right.ConnectionIdentity;
            }
            if (left.PortIdentity != right.PortIdentity) {
                return left.PortIdentity < right.PortIdentity;
            }
            return left.Port < right.Port;
        };
        for (const auto& port : publication.HostPorts) {
            if (port.PortIdentity == 0 || port.ConnectionIdentity == 0 ||
                port.Port == 0 || !port.Provider.IsValid() ||
                !port.Consumer.IsValid() || !port.ProviderUnit.IsValid() ||
                !port.ConsumerUnit.IsValid() || port.ContractVersion == 0 ||
                port.CommandFormatVersion == 0 || port.ContractHash == 0 ||
                port.CommandFormatHash == 0 || port.ScopeRevision == 0 ||
                !port.ProviderLifetime || !port.ConsumerLifetime) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_host_port_binding_invalid",
                    "A runtime plan unit contains incomplete Host Port publication evidence.");
            }
        }
        std::sort(
            publication.HostPorts.begin(), publication.HostPorts.end(),
            lessHostPort);
        publication.HostPorts.erase(
            std::unique(
                publication.HostPorts.begin(), publication.HostPorts.end()),
            publication.HostPorts.end());
        const auto lessLauncherBinding = [](const auto& left, const auto& right) {
            return left.BindingIdentity < right.BindingIdentity;
        };
        for (const auto& binding : publication.LauncherBindings) {
            if (binding.BindingIdentity == 0 || binding.Revision == 0 ||
                !binding.World.IsValid() || binding.Launcher == 0 ||
                binding.Control == 0 || !binding.Owner.IsValid() ||
                binding.PortIdentity == 0 || !binding.LauncherUnit.IsValid() ||
                !binding.WorldUnit.IsValid() || !binding.CodeLifetime ||
                static_cast<std::uint8_t>(binding.Activation) >
                    static_cast<std::uint8_t>(
                        abi::LauncherActivation::AlwaysActive)) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_launcher_binding_invalid",
                    "A runtime plan unit contains incomplete Launcher Binding publication evidence.");
            }
        }
        std::sort(
            publication.LauncherBindings.begin(),
            publication.LauncherBindings.end(),
            lessLauncherBinding);
        for (std::size_t index = 1;
             index < publication.LauncherBindings.size(); ++index) {
            const auto& previous = publication.LauncherBindings[index - 1];
            const auto& current = publication.LauncherBindings[index];
            if (previous.BindingIdentity == current.BindingIdentity &&
                previous != current) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_launcher_binding_conflict",
                    "One runtime plan unit contains conflicting evidence for the same Launcher Binding identity.");
            }
        }
        publication.LauncherBindings.erase(
            std::unique(
                publication.LauncherBindings.begin(),
                publication.LauncherBindings.end()),
            publication.LauncherBindings.end());
        const auto nodeLess = [](ExecutionNodeId left, ExecutionNodeId right) {
            if (left.Origin.Host != right.Origin.Host) {
                return left.Origin.Host < right.Origin.Host;
            }
            if (left.Origin.Slot != right.Origin.Slot) {
                return left.Origin.Slot < right.Origin.Slot;
            }
            if (left.Origin.Generation != right.Origin.Generation) {
                return left.Origin.Generation < right.Origin.Generation;
            }
            return left.ExpansionIndex < right.ExpansionIndex;
        };
        const auto hasNode = [&](ExecutionNodeId id) {
            return std::any_of(
                commands.Nodes.begin(), commands.Nodes.end(),
                [&](const auto& node) { return node.Id == id; });
        };
        const auto hasCheckPoint = [&](ScopedCheckPoint point) {
            return std::any_of(
                commands.CheckPoints.begin(), commands.CheckPoints.end(),
                [&](const auto& definition) {
                    return definition.Point == point;
                });
        };
        const auto hasOwnerPin = [&](ModuleGenerationOwner owner) {
            return std::any_of(
                publication.ModulePins.begin(), publication.ModulePins.end(),
                [&](const auto& pin) { return pin.Owner == owner; });
        };
        for (auto& binding : publication.AsyncTriggers) {
            if (binding.Trigger == 0 || binding.PlanGeneration == 0 ||
                !binding.Owner.IsValid() || !binding.World.IsValid() ||
                !binding.Producer.IsValid() ||
                !binding.ReleaseCheckPoint.IsValid() ||
                binding.Targets.empty() || binding.QueueDepth != 1 ||
                !binding.CodeLifetime || !hasOwnerPin(binding.Owner)) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_trigger_invalid",
                    "A plan Trigger requires exact owner, World, producer, CheckPoint, target, lifetime, pin, and single-flight depth.");
            }
            const auto producer = std::find_if(
                commands.Nodes.begin(), commands.Nodes.end(),
                [&](const auto& node) { return node.Id == binding.Producer; });
            if (producer == commands.Nodes.end() ||
                producer->Command.Owner != binding.Owner) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_trigger_producer_missing",
                    "A plan Trigger producer must be a command owned by the exact module generation.");
            }
            if (!hasCheckPoint(binding.ReleaseCheckPoint)) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_trigger_checkpoint_missing",
                    "A plan Trigger must reference an existing scoped CheckPoint.");
            }
            for (const auto& target : binding.Targets) {
                if (!target.Target.IsValid() ||
                    target.Target == binding.Producer ||
                    !hasNode(target.Target) ||
                    static_cast<std::uint8_t>(target.Activation) >
                        static_cast<std::uint8_t>(
                            AsyncTargetActivationPolicy::ObserveTerminal)) {
                    return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                        "scheduler.plan_async_trigger_target_invalid",
                        "A plan Trigger target must be a distinct compiled command with a known activation policy.");
                }
            }
            std::sort(
                binding.Targets.begin(), binding.Targets.end(),
                [&](const auto& left, const auto& right) {
                    return nodeLess(left.Target, right.Target);
                });
            for (std::size_t index = 1;
                 index < binding.Targets.size(); ++index) {
                if (binding.Targets[index - 1].Target ==
                    binding.Targets[index].Target) {
                    return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                        "scheduler.plan_async_trigger_target_duplicate",
                        "A plan Trigger cannot bind one target occurrence twice.");
                }
            }
        }
        for (std::size_t index = 0;
             index < publication.AsyncTriggers.size(); ++index) {
            const auto& current = publication.AsyncTriggers[index];
            for (std::size_t previous = 0; previous < index; ++previous) {
                const auto& other = publication.AsyncTriggers[previous];
                if (current.Trigger == other.Trigger && current.PlanGeneration == other.PlanGeneration &&
                    current.World == other.World && current.Producer == other.Producer)
                    return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                        "scheduler.plan_async_trigger_producer_ambiguous", "Arm cannot select two same-number Triggers for one Producer.");
            }
            for (const auto& target : publication.AsyncTriggers[index].Targets) {
                for (std::size_t previous = 0; previous < index; ++previous) {
                    const auto& previousTargets =
                        publication.AsyncTriggers[previous].Targets;
                    if (std::any_of(
                            previousTargets.begin(), previousTargets.end(),
                            [&](const auto& candidate) {
                                return candidate.Target == target.Target;
                            })) {
                        return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                            "scheduler.plan_async_composite_trigger_unsupported",
                            "Multiple Trigger bindings for one Target require an explicit CompositeTrigger policy.");
                    }
                }
            }
        }
        std::sort(
            publication.AsyncTriggers.begin(), publication.AsyncTriggers.end(),
            [&](const auto& left, const auto& right) {
                return std::tie(left.SourceHost, left.Trigger, left.PlanGeneration, left.World.Kind, left.World.Identity, left.World.Generation) <
                    std::tie(right.SourceHost, right.Trigger, right.PlanGeneration, right.World.Kind, right.World.Identity, right.World.Generation);
            });
        for (std::size_t index = 1;
             index < publication.AsyncTriggers.size(); ++index) {
            const auto& previous = publication.AsyncTriggers[index - 1];
            const auto& current = publication.AsyncTriggers[index];
            if (previous.SourceHost == current.SourceHost && previous.Trigger == current.Trigger &&
                previous.PlanGeneration == current.PlanGeneration &&
                previous.World == current.World) {
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_trigger_duplicate",
                    "A published plan cannot contain duplicate World Trigger identities.");
            }
        }
        if (!id.IsValid() || !revision.IsValid() ||
            !fingerprint.IsValid() || !version.IsValid() ||
            commands.SourceHost == 0 || commands.SourceRevision == 0 ||
            (primaryScope && !primaryScope->IsValid())) {
            return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                "scheduler.invalid_plan_unit",
                "A RuntimePlanUnit requires stable identity, complete input versions, and a versioned command package.");
        }
        return Result<std::shared_ptr<const RuntimePlanUnit>>::Success(
            std::shared_ptr<const RuntimePlanUnit>(new RuntimePlanUnit(
                id,
                revision,
                fingerprint,
                version,
                std::move(primaryScope),
                std::move(commands),
                validation,
                std::move(publication))));
    }

    // Source declarations have no Host execution generation. Bind that identity
    // only when the original snapshot builder has selected its generation.
    // Cached source units remain immutable; no published binding is rewritten.
    static Result<std::shared_ptr<const RuntimePlanUnit>> BindDeclaredTriggers(
        const std::shared_ptr<const RuntimePlanUnit>& unit, std::uint64_t generation) {
        if (unit->_commands.Triggers.empty()) return Result<std::shared_ptr<const RuntimePlanUnit>>::Success(unit);
        auto publication = unit->_publication;
        if (std::any_of(publication.AsyncTriggers.begin(), publication.AsyncTriggers.end(),
            [](const auto& binding) { return binding.SourceHost == 0; }))
            return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                "scheduler.plan_trigger_source_mixed", "A declared graph cannot also inject kernel-only Trigger bindings.");
        publication.AsyncTriggers.clear();
        auto lifetime = std::make_shared<const std::vector<std::shared_ptr<const void>>>(unit->_commands.CodeLifetimes);
        for (const auto& source : unit->_commands.Triggers) {
            const auto producer = std::find_if(unit->_commands.Nodes.begin(), unit->_commands.Nodes.end(),
                [&](const auto& node) { return node.Id == source.Producer; });
            if (producer == unit->_commands.Nodes.end())
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_async_trigger_producer_missing", "The declared Producer is outside the prepared graph.");
            const auto pin = std::find_if(publication.ModulePins.begin(), publication.ModulePins.end(),
                [&](const auto& entry) { return entry.Owner == producer->Command.Owner; });
            constexpr auto required = AsyncHostFeatureBit(AsyncHostFeature::WorkToken) |
                AsyncHostFeatureBit(AsyncHostFeature::Trigger) | AsyncHostFeatureBit(AsyncHostFeature::CompletionAdapter);
            if (!source.Host || pin == publication.ModulePins.end() || !pin->Async.IsValid() ||
                (pin->Async.GrantedFeatures & required) != required || !publication.AsyncScope.IsValid() || lifetime->empty())
                return Result<std::shared_ptr<const RuntimePlanUnit>>::Failure(
                    "scheduler.plan_trigger_ungranted", "A declared Trigger needs the exact Host grant, scope and code owner.");
            AsyncTriggerBindingSpec binding;
            binding.Trigger = source.Trigger; binding.SourceHost = source.Host;
            binding.PlanGeneration = generation; binding.Owner = producer->Command.Owner;
            binding.World = publication.AsyncScope; binding.Producer = source.Producer;
            binding.ReleaseCheckPoint = source.ReleasePoint; binding.QueueDepth = source.QueueDepth;
            binding.CodeLifetime = lifetime;
            for (const auto& target : source.Targets)
                binding.Targets.push_back({target.Command, static_cast<AsyncTargetActivationPolicy>(target.Policy)});
            publication.AsyncTriggers.push_back(std::move(binding));
        }
        const auto fingerprint = MakePlanUnitFingerprint(unit->_id, unit->_revision, unit->_version,
            unit->_commands, unit->_validation, publication);
        return Create(unit->_id, unit->_revision, fingerprint, unit->_version, unit->_primaryScope,
            unit->_commands, unit->_validation, std::move(publication));
    }

private:
    RuntimePlanUnit(
        PlanUnitId id,
        PlanUnitRevision revision,
        PlanUnitFingerprint fingerprint,
        ExecutionPlanVersion version,
        std::optional<SchedulerScopeId> primaryScope,
        CommandPackage<SchedulerCommand> commands,
        RuntimePlanValidationMode validation,
        RuntimePlanPublicationMetadata publication)
        : _id(id),
          _revision(revision),
          _fingerprint(fingerprint),
          _version(version),
          _primaryScope(std::move(primaryScope)),
          _commands(std::move(commands)),
          _validation(validation),
          _publication(std::move(publication)) {}

    const PlanUnitId _id;
    const PlanUnitRevision _revision;
    const PlanUnitFingerprint _fingerprint;
    const ExecutionPlanVersion _version;
    const std::optional<SchedulerScopeId> _primaryScope;
    const CommandPackage<SchedulerCommand> _commands;
    const RuntimePlanValidationMode _validation;
    const RuntimePlanPublicationMetadata _publication;
};

class RuntimePlanSnapshot final {
public:
    RuntimePlanSnapshot(const RuntimePlanSnapshot&) = delete;
    RuntimePlanSnapshot& operator=(const RuntimePlanSnapshot&) = delete;

    [[nodiscard]] std::uint64_t Generation() const noexcept {
        return _generation;
    }
    [[nodiscard]] ExecutionPlanVersion Version() const noexcept {
        return _version;
    }
    [[nodiscard]] const std::vector<std::shared_ptr<const RuntimePlanUnit>>&
    Units() const noexcept {
        return _units;
    }
    [[nodiscard]] const std::vector<RuntimePlanRelation>& Relations()
        const noexcept {
        return _relations;
    }

private:
    friend class RuntimePlanSnapshotBuilder;
    RuntimePlanSnapshot(
        std::uint64_t generation,
        ExecutionPlanVersion version,
        std::vector<std::shared_ptr<const RuntimePlanUnit>> units,
        std::vector<RuntimePlanRelation> relations)
        : _generation(generation),
          _version(version),
          _units(std::move(units)),
          _relations(std::move(relations)) {}

    const std::uint64_t _generation;
    const ExecutionPlanVersion _version;
    const std::vector<std::shared_ptr<const RuntimePlanUnit>> _units;
    const std::vector<RuntimePlanRelation> _relations;
};

// Collects immutable units for one candidate snapshot. Once Finish succeeds,
// later builder changes cannot mutate the published snapshot or its units.
class RuntimePlanSnapshotBuilder final {
public:
    Result<void> AddUnit(std::shared_ptr<const RuntimePlanUnit> unit) {
        if (unit == nullptr || !unit->Id().IsValid() ||
            !unit->Revision().IsValid() || !unit->Fingerprint().IsValid() ||
            !unit->Version().IsValid()) {
            return Result<void>::Failure(
                "scheduler.invalid_plan_unit",
                "A RuntimePlanUnit requires stable identity, revision, and fingerprint.");
        }
        for (const auto& existing : _units) {
            if (existing->Id() == unit->Id()) {
                return Result<void>::Failure(
                    "scheduler.duplicate_plan_unit",
                    "A candidate RuntimePlanSnapshot contains a duplicate PlanUnitId.");
            }
        }
        _units.push_back(std::move(unit));
        return Result<void>::Success();
    }

    Result<void> AddRelation(RuntimePlanRelation relation) {
        if (!relation.From.IsValid() || !relation.To.IsValid() ||
            relation.From == relation.To) {
            return Result<void>::Failure(
                "scheduler.invalid_plan_relation",
                "A RuntimePlan relation requires two distinct stable unit identities.");
        }
        for (const auto& existing : _relations) {
            if (existing == relation) {
                return Result<void>::Success();
            }
        }
        _relations.push_back(std::move(relation));
        return Result<void>::Success();
    }

    Result<std::shared_ptr<const RuntimePlanSnapshot>> Finish(
        std::uint64_t generation,
        ExecutionPlanVersion version) const {
        if (generation == 0 || !version.IsValid() || _units.empty()) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                "scheduler.invalid_plan_snapshot",
                "A RuntimePlanSnapshot requires a generation, version, and at least one unit.");
        }
        for (const auto& relation : _relations) {
            bool fromFound = false;
            bool toFound = false;
            for (const auto& unit : _units) {
                fromFound = fromFound || unit->Id() == relation.From;
                toFound = toFound || unit->Id() == relation.To;
            }
            if (!fromFound || !toFound) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "scheduler.plan_relation_unit_missing",
                    "A RuntimePlan relation references a unit outside its snapshot.");
            }
        }
        std::vector<std::shared_ptr<const RuntimePlanUnit>> units;
        units.reserve(_units.size());
        for (const auto& unit : _units) {
            auto bound = RuntimePlanUnit::BindDeclaredTriggers(unit, generation);
            if (!bound) return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(bound.GetError());
            units.push_back(std::move(bound).Value());
        }
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Success(
            std::shared_ptr<const RuntimePlanSnapshot>(
                new RuntimePlanSnapshot(
                    generation,
                    version,
                    std::move(units),
                    _relations)));
    }

private:
    std::vector<std::shared_ptr<const RuntimePlanUnit>> _units;
    std::vector<RuntimePlanRelation> _relations;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTION_RUNTIME_PLAN_HPP
