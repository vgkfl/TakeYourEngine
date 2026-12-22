#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include <ModuleManager/service/ModuleShadowCache.hpp>
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <latch>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <optional>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleLifecycleTestHooks.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleManager/include/coreOnly/tye/module/RuntimeModuleDescriptorReader.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntime.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceRecord.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/RuntimePlanPartitioner.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/control/WorldObjectHostPrivate.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeStartupComposer.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeAssemblyPlan.hpp>
#include "tests/fixtures/RuntimeModuleFixtureApi.hpp"

// Historical input-sensitivity checks only. Production declaration and manifest
// identities use the versioned canonical helpers, never these legacy probes.
namespace tye::service {
inline std::uint64_t ComputeAsyncDeclarationHash(
    std::string_view moduleId,
    std::span<const std::string> required,
    std::span<const std::string> optional,
    bool synchronousFallback,
    std::uint32_t queueDepth,
    std::uint32_t maxAdmittedTasks,
    std::uint32_t maxExecutingTasks,
    std::uint32_t maxNestedDepth,
    std::uint32_t workBudgetBytes,
    std::uint32_t resultBudgetBytes,
    std::uint32_t packageRevision) noexcept {
    std::uint64_t hash = HashAsyncText(moduleId);
    AppendAsyncHash(hash, TYE_MODULE_ABI_VERSION);
    AppendAsyncHash(hash, TYE_ABI_RUNTIME_MODULE_CONTRACT_HASH);
    AppendAsyncHash(hash, required.size());
    for (const auto& feature : required) {
        AppendAsyncHash(hash, HashAsyncText(feature));
    }
    AppendAsyncHash(hash, optional.size());
    for (const auto& feature : optional) {
        AppendAsyncHash(hash, HashAsyncText(feature));
    }
    AppendAsyncHash(hash, synchronousFallback ? 1 : 0);
    AppendAsyncHash(hash, queueDepth);
    AppendAsyncHash(hash, maxAdmittedTasks);
    AppendAsyncHash(hash, maxExecutingTasks);
    AppendAsyncHash(hash, maxNestedDepth);
    AppendAsyncHash(hash, workBudgetBytes);
    AppendAsyncHash(hash, resultBudgetBytes);
    AppendAsyncHash(hash, packageRevision);
    return hash == 0 ? 1 : hash;
}

inline std::uint64_t ComputeAsyncPlanInputFingerprint(
    std::uint64_t declarationHash,
    const abi::RuntimeContractSummary& contracts) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    AppendAsyncHash(hash, declarationHash);
    AppendAsyncHash(hash, contracts.ExportedControlCount);
    AppendAsyncHash(hash, contracts.ExportedControlHash);
    AppendAsyncHash(hash, contracts.ExportedSystemCount);
    AppendAsyncHash(hash, contracts.ExportedSystemHash);
    AppendAsyncHash(hash, contracts.ExportedHostPortCount);
    AppendAsyncHash(hash, contracts.ExportedHostPortHash);
    AppendAsyncHash(hash, contracts.RequiredHostPortCount);
    AppendAsyncHash(hash, contracts.RequiredHostPortHash);
    AppendAsyncHash(hash, contracts.LauncherPairingCount);
    AppendAsyncHash(hash, contracts.LauncherPairingHash);
    return hash == 0 ? 1 : hash;
}

inline void AppendAsyncStrings(
    std::uint64_t& hash,
    std::span<const std::string> values) noexcept {
    AppendAsyncHash(hash, values.size());
    for (const auto& value : values) {
        AppendAsyncHash(hash, HashAsyncText(value));
    }
}

struct AsyncManifestDependencyInput final {
    std::string Id;
    std::string MinInclusive;
    std::string MaxExclusive;
};

inline void AppendAsyncDependencies(
    std::uint64_t& hash,
    std::span<const AsyncManifestDependencyInput> values) noexcept {
    AppendAsyncHash(hash, values.size());
    for (const auto& value : values) {
        AppendAsyncHash(hash, HashAsyncText(value.Id));
        AppendAsyncHash(hash, HashAsyncText(value.MinInclusive));
        AppendAsyncHash(hash, HashAsyncText(value.MaxExclusive));
    }
}

inline std::uint64_t ComputeAsyncManifestFingerprint(
    std::uint32_t schemaVersion,
    std::string_view moduleId,
    std::string_view name,
    std::string_view version,
    std::uint8_t kind,
    std::uint8_t generationPolicy,
    std::string_view binary,
    std::string_view abiId,
    std::uint32_t abiVersion,
    std::span<const AsyncManifestDependencyInput> dependencies,
    std::span<const std::string> hostServices,
    std::span<const std::string> tags,
    std::uint64_t declarationHash,
    std::uint64_t planInputFingerprint) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    AppendAsyncHash(hash, schemaVersion);
    AppendAsyncHash(hash, HashAsyncText(moduleId));
    AppendAsyncHash(hash, HashAsyncText(name));
    AppendAsyncHash(hash, HashAsyncText(version));
    AppendAsyncHash(hash, kind);
    AppendAsyncHash(hash, generationPolicy);
    AppendAsyncHash(hash, HashAsyncText(binary));
    AppendAsyncHash(hash, HashAsyncText(abiId));
    AppendAsyncHash(hash, abiVersion);
    AppendAsyncDependencies(hash, dependencies);
    AppendAsyncStrings(hash, hostServices);
    AppendAsyncStrings(hash, tags);
    AppendAsyncHash(hash, declarationHash);
    AppendAsyncHash(hash, planInputFingerprint);
    return hash == 0 ? 1 : hash;
}
}

namespace {

using namespace tye;

struct ReloadCommitProbe final {
    static constexpr const char* TyeStableTypeName =
        "test.module.reload_commit_probe";
};

class ScopedResourceLayoutClaim final {
public:
    ScopedResourceLayoutClaim(
        ResourceManager& resources,
        const ResourceDiagnosticRecord& resource) {
        auto proof = resources.CaptureLayoutProofUntyped(
            resource.Type, resource.Handle);
        if (!proof) {
            throw std::runtime_error(
                "Could not capture the Resource layout proof blocker.");
        }
        _proof = std::move(proof).Value().Lifetime;
        auto* state = const_cast<detail::ResourceLayoutProofState*>(
            _proof.get());
        if (state == nullptr ||
            !state->TryClaim(
                state->Revision.load(std::memory_order_acquire))) {
            throw std::runtime_error(
                "Could not claim the Resource layout proof blocker.");
        }
    }

    ~ScopedResourceLayoutClaim() { Release(); }

    ScopedResourceLayoutClaim(const ScopedResourceLayoutClaim&) = delete;
    ScopedResourceLayoutClaim& operator=(
        const ScopedResourceLayoutClaim&) = delete;

    void Release() noexcept {
        if (_proof == nullptr) return;
        const_cast<detail::ResourceLayoutProofState*>(_proof.get())
            ->ReleaseClaim();
        _proof.reset();
    }

private:
    std::shared_ptr<const detail::ResourceLayoutProofState> _proof;
};

void Require(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}


namespace capability_lifetime_tests {
using namespace tye;
struct Api final {
    static constexpr TypeId TyeCapabilityId = 0x937105;
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash = 0x935871;
    unsigned Value = 17;
};
constexpr ModuleGenerationOwner Owner{{71, 1}, 3};
constexpr CapabilityRequirement Requirement{Api::TyeCapabilityId, 1, sizeof(Api), Api::TyeCapabilityContractHash};
void Check(bool accepted, const char* message) {
    if (!accepted) throw std::runtime_error(std::string(message));
}
struct Native final {
    Api Table;
    std::shared_ptr<const void> Generation = std::make_shared<unsigned>(3);
    static Result<CapabilityLeaseData> Acquire(void* context, const CapabilityRequirement& request) {
        auto& self = *static_cast<Native*>(context);
        if (request.Capability != Requirement.Capability || request.MinimumVersion != 1 ||
            request.InterfaceSize != sizeof(Api) || request.ContractHash != Requirement.ContractHash)
            return Result<CapabilityLeaseData>::Failure("test.contract", "Wrong capability contract");
        return Result<CapabilityLeaseData>::Success({self.Generation, &self.Table, Owner,
            1, sizeof(Api), Api::TyeCapabilityContractHash, MakeCapabilityContractRevision(Requirement)});
    }
    static Result<CapabilityLeaseData> Exact(void* context, const CapabilityRequirement& request, ModuleGenerationOwner owner) {
        if (owner != Owner) return Result<CapabilityLeaseData>::Failure("test.owner", "Wrong owner");
        return Acquire(context, request);
    }
};
struct HandleOwner final {
    TyeAbiCapabilityHostApi Api{};
    TyeAbiOpaqueHandle Handle{};
    ~HandleOwner() {
        if (Handle.Provider && Api.Release) {
            TyeAbiModuleError error{};
            Api.Release(Api.Context, Handle, &error);
        }
    }
};
void NativeHost(bool exact) {
    Native provider;
    std::weak_ptr<const void> lifetime = provider.Generation;
    CapabilityContext capabilities(CapabilityResolver{&provider, Native::Acquire,
        std::make_shared<unsigned>(1), Native::Exact});
    auto madeBudget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Check(bool(madeBudget), "Could not create the ordinary Host ledger");
    std::shared_ptr<BudgetLedger> budget = std::move(madeBudget).Value();
    auto directory = AccessRegistry::Create(99157, budget);
    Check(bool(directory), "Could not create the ordinary Host directory");
    const ModuleGenerationOwner consumer{{72, 1}, 4};
    auto session = directory.Value()->CreateProviderSession(consumer,
        {AsyncScopeKind::Static, 1, 1}, nullptr, std::make_shared<unsigned>(4));
    Check(bool(session), "Could not create the ordinary object session");
    auto services = CreateCAbiObjectHostServices(consumer, {}, {}, {}, {}, nullptr, nullptr,
        &capabilities, session.Value());
    const auto baseline = budget->Snapshot().Global;
    std::weak_ptr<CAbiObjectHostServices> hostLifetime = services;
    HandleOwner owned{ObjectHostContext(*services).Capabilities, {}};
    TyeAbiCapabilityRequest request{};
    request.StructSize = sizeof(request);
    request.MinimumVersion = 1;
    request.InterfaceSize = sizeof(Api);
    request.Capability = Api::TyeCapabilityId;
    request.ContractHash = Api::TyeCapabilityContractHash;
    const void* table = nullptr;
    std::uint32_t version = 0;
    TyeAbiGenerationOwner owner{};
    std::uint64_t revision = 0;
    TyeAbiModuleError error{};
    {
        auto full = budget->Reserve(BudgetReservationRequest{BudgetSubsystem::Module,
            BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
            budget->Config().Subsystems[static_cast<std::size_t>(BudgetSubsystem::Module)].AdmissionLimit,
            0, {MakeTypeId("test.capability.full"), 1, 1}});
        Check(bool(full), "Could not occupy the ordinary Module admission budget");
        Check(owned.Api.Acquire(owned.Api.Context, &request, &owned.Handle,
            &table, &version, &owner, &revision, &error) == 0 &&
            !owned.Handle.Provider && table == nullptr && version == 0 && revision == 0,
            "Capability handle acquisition ignored an exhausted Host budget");
    }
    const auto accepted = exact
        ? owned.Api.AcquireForOwner(owned.Api.Context, &request, ToCAbi(Owner), &owned.Handle,
            &table, &version, &owner, &revision, &error)
        : owned.Api.Acquire(owned.Api.Context, &request, &owned.Handle,
            &table, &version, &owner, &revision, &error);
    Check(accepted && table == &provider.Table && version == 1 && revision && owned.Handle.Provider,
        "The ordinary C capability acquisition was rejected or incomplete");
    Check(budget->Snapshot().Global.ChargedBytes > baseline.ChargedBytes,
        "C Capability ownership storage bypassed the original Host budget");
    HandleOwner second{owned.Api, {}};
    Check(second.Api.Acquire(second.Api.Context, &request, &second.Handle,
        &table, &version, &owner, &revision, &error) != 0 &&
        second.Handle.Provider != owned.Handle.Provider,
        "Distinct C Capability acquisitions reused one release identity");
    auto foreign = CreateCAbiObjectHostServices(consumer, {}, {}, {}, {}, nullptr, nullptr,
        &capabilities, session.Value());
    const auto foreignApi = ObjectHostContext(*foreign).Capabilities;
    Check(foreignApi.Release(foreignApi.Context, owned.Handle, &error) == 0,
        "A different Object Host released a foreign Capability handle");
    BeginObjectHostRetire(*services);
    TyeAbiOpaqueHandle rejected{};
    Check(owned.Api.Acquire(owned.Api.Context, &request, &rejected,
        &table, &version, &owner, &revision, &error) == 0 && !rejected.Provider,
        "A retiring Object Host admitted a new Capability handle");
    capabilities = {};
    Check(owned.Api.Acquire(owned.Api.Context, &request, &rejected,
        &table, &version, &owner, &revision, &error) == 0 &&
        std::string_view(error.Code) == "module.capability_host_retired",
        "Retired acquisition consulted a registry needed only by an active Object Host");
    provider.Generation.reset();
    // The table remains valid test storage; no expired object is dereferenced.
    Check(!lifetime.expired(), "C capability acquisition discarded the native generation lifetime before Release");
    services.reset();
    Check(!hostLifetime.expired(), "The C Capability release context died before its last handle");
    const auto stale = owned.Handle;
    Check(owned.Api.Release(owned.Api.Context, owned.Handle, &error) != 0, "C capability release failed");
    owned.Handle = {};
    Check(owned.Api.Release(owned.Api.Context, stale, &error) == 0 && !lifetime.expired(),
        "A duplicate release consumed another live Capability handle");
    Check(second.Api.Release(second.Api.Context, second.Handle, &error) != 0,
        "The last C Capability release failed after Object Host retirement");
    second.Handle = {};
    Check(lifetime.expired(), "C capability release did not return its last native lifetime");
    Check(hostLifetime.expired(), "The last C Capability release retained its Object Host cycle");
    const auto released = budget->Snapshot().Global;
    Check(released.ChargedBytes == baseline.ChargedBytes && released.ReservedBytes == baseline.ReservedBytes,
        "C Capability release failed to return its original ownership reservation");
}
struct CProvider final {
    Api Table;
    unsigned Releases = 0;
    static std::uint32_t TYE_ABI_CALL Acquire(void* context, const TyeAbiCapabilityRequest*,
        TyeAbiOpaqueHandle* handle, const void** table, std::uint32_t* version,
        TyeAbiGenerationOwner* owner, std::uint64_t* revision, TyeAbiModuleError*) {
        auto& self = *static_cast<CProvider*>(context);
        *handle = {1, 1, 51}; *table = &self.Table; *version = 1;
        *owner = ToCAbi(Owner); *revision = MakeCapabilityContractRevision(Requirement);
        return 1;
    }
    static std::uint32_t TYE_ABI_CALL Exact(void* context, const TyeAbiCapabilityRequest* request,
        TyeAbiGenerationOwner, TyeAbiOpaqueHandle* handle, const void** table,
        std::uint32_t* version, TyeAbiGenerationOwner* owner, std::uint64_t* revision, TyeAbiModuleError* error) {
        return Acquire(context, request, handle, table, version, owner, revision, error);
    }
    static std::uint32_t TYE_ABI_CALL Release(void* context, TyeAbiOpaqueHandle, TyeAbiModuleError*) {
        ++static_cast<CProvider*>(context)->Releases;
        return 1;
    }
};
void SdkBridge(bool exact) {
    CProvider provider;
    TyeAbiCapabilityHostApi api{};
    api.StructSize = sizeof(api); api.InterfaceVersion = TYE_ABI_CAPABILITY_HOST_VERSION;
    api.ContractHash = TYE_ABI_CAPABILITY_HOST_CONTRACT_HASH; api.Context = &provider;
    api.Acquire = CProvider::Acquire; api.AcquireForOwner = CProvider::Exact; api.Release = CProvider::Release;
    CapabilityLeaseData retained;
    {
        abi::CAbiCapabilityBridge bridge(api);
        auto* context = bridge.Context(); Check(context != nullptr, "SDK rejected an ordinary valid capability table");
        auto lease = exact ? context->AcquireDataForOwner(Requirement, Owner) : context->AcquireData(Requirement);
        Check(bool(lease), "SDK capability acquisition failed");
        retained = lease.Value();
        Check(provider.Releases == 0, "SDK released its C capability handle before the last native copy");
    }
    Check(provider.Releases == 0, "SDK bridge destruction released a still-live Capability credential");
    retained = {};
    Check(provider.Releases == 1, "SDK capability lifetime never released its successful C handle");
    if (exact) {
        std::array<ModuleGenerationOwner, 3> differentOwners{Owner, Owner, Owner};
        ++differentOwners[0].Module.Index;
        ++differentOwners[1].Module.Generation;
        ++differentOwners[2].CodeGeneration;
        abi::CAbiCapabilityBridge bridge(api);
        for (const auto requestedOwner : differentOwners) {
            const auto before = provider.Releases;
            const auto rejected = bridge.Context()->AcquireDataForOwner(Requirement, requestedOwner);
            Check(!rejected && rejected.GetError().Code() == "module.capability_acquire_invalid" &&
                    provider.Releases == before + 1,
                "SDK exact Capability lookup accepted another provider identity or lost its rejected C handle");
        }
    }
}

void SdkRegistryRetirement() {
    struct ObjectTag {};
    using Registry = abi::CAbiCppObjectHostRegistry<ObjectTag>;
    using Bridge = abi::CAbiCppObjectHostBridge;
    struct ResourceHost {
        std::uint64_t Next = 1;
        unsigned Released = 0;
    } resourceHost;
    TyeAbiObjectHostContext host{};
    host.StructSize = sizeof(host);
    host.Owner = ToCAbi(Owner);
    auto& api = host.Resources;
    api.StructSize = sizeof(api); api.InterfaceVersion = 1;
    api.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    api.ProviderIdentity = 99159; api.Context = &resourceHost;
    api.Allocate = [](void*, std::uint64_t, TyeAbiHandle*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
    api.Release = [](void*, std::uint64_t, TyeAbiHandle, TyeAbiModuleError*) -> std::uint32_t { return 0; };
    api.RetainForReload = api.Release;
    api.IsActive = [](void*, std::uint64_t, TyeAbiHandle) -> std::uint32_t { return 0; };
    api.Declare = [](void* context, const TyeAbiResourceRequest* request,
        TyeAbiOpaqueHandle* output, TyeAbiModuleError*) -> std::uint32_t {
        if (!request || request->StructSize < sizeof(*request) ||
            !request->Type || !request->ExpectedPayloadRevision || !output) return 0;
        auto& state = *static_cast<ResourceHost*>(context);
        *output = {1, 1, state.Next++};
        return 1;
    };
    api.Borrow = [](void*, TyeAbiOpaqueHandle, const TyeAbiResourceRequest*,
        TyeAbiResourceView*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
    api.ReleaseBorrow = [](void* context, TyeAbiOpaqueHandle token,
        TyeAbiModuleError*) -> std::uint32_t {
        if (!token.Provider) return 0;
        ++static_cast<ResourceHost*>(context)->Released;
        return 1;
    };
    api.QueryBorrow = [](void*, TyeAbiOpaqueHandle, TyeAbiResourceView*,
        TyeAbiModuleError*) -> std::uint32_t { return 0; };
    api.EndExecution = [](void*, const TyeAbiExecutionIdentity*) {};

    // Hold ordinary callback credentials and Resource bindings in both final
    // release orders. Old/new objects share storage, never retirement identity.
    for (const bool resourceFirst : {false, true}) {
        ObjectTag storage;
        auto original = std::make_shared<Bridge>(host);
        std::weak_ptr<Bridge> oldLifetime = original;
        auto* oldContext = original.get();
        Check(Registry::Add(&storage, original), "SDK registry refused the original object");
        auto callback = original->Retirement();
        const auto oldId = callback->Id;
        const auto leases = original->Context().Resources.Leases;
        abi::ResourceLeaseRequest request{};
        request.StructSize = sizeof(request); request.Access = abi::AccessMode::Read;
        request.Type = MakeTypeId("test.registry.resource");
        request.Resource = {1, 1}; request.ExpectedPayloadRevision = 1;
        request.PayloadSize = sizeof(unsigned); request.PayloadAlignment = alignof(unsigned);
        request.Execution = {.CommandHost = 99159, .CommandSlot = 1, .CommandGeneration = 1};
        abi::ResourceAccessBindingView binding{};
        binding.StructSize = sizeof(binding);
        abi::ModuleError error{};
        Check(leases.Declare && leases.Declare(leases.Context, &request, &binding, &error),
            "SDK registry fixture could not declare an ordinary Resource binding");
        auto retired = Registry::Take(&storage);
        Check(retired == original && !Registry::Find(&storage), "SDK active owner was not retired");
        original.reset(); retired.reset();
        Check(!oldLifetime.expired(), "SDK retirement lost its callback/Resource owner");

        auto replacement = std::make_shared<Bridge>(host);
        std::weak_ptr<Bridge> replacementLifetime = replacement;
        Check(Registry::Add(&storage, replacement), "SDK registry blocked valid storage reuse");
        auto nextCallback = replacement->Retirement();
        Check(nextCallback->Id && nextCallback->Id != oldId && Registry::Find(&storage) == replacement.get(),
            "Reused storage confused the active and old retirement identities");
        auto duplicate = std::make_shared<Bridge>(host);
        Check(!Registry::Add(&storage, duplicate) && Registry::Find(&storage) == replacement.get() &&
            !tye::detail::ResourceHostLifetimeRegistry::Acquire(duplicate.get()),
            "Refused duplicate preparation replaced an owner or retained its weak registration");

        if (resourceFirst) {
            Check(leases.Release(leases.Context, binding.Token, &error) && !oldLifetime.expired(),
                "Last Resource release reaped a bridge with a live callback credential");
            callback.reset();
        } else {
            callback.reset();
            Check(!oldLifetime.expired(), "Last callback release reaped a live Resource binding");
            Check(leases.Release(leases.Context, binding.Token, &error), "Final SDK Resource return failed");
        }
        Check(oldLifetime.expired() && !tye::detail::ResourceHostLifetimeRegistry::Acquire(oldContext) &&
            Registry::Find(&storage) == replacement.get(), "Old SDK reaping affected reused storage or retained its owner");
        retired = Registry::Take(&storage);
        replacement.reset(); retired.reset();
        Check(!replacementLifetime.expired(), "Replacement callback credential lost its bridge");
        nextCallback.reset();
        Check(replacementLifetime.expired() && !Registry::Find(&storage),
            "Replacement SDK retirement did not return its final owner");
    }
    Check(resourceHost.Released == 2, "SDK registry did not return each original Resource binding exactly once");
}
} // namespace capability_lifetime_tests

void TestCAbiCapabilityLifetimes() {
    capability_lifetime_tests::SdkRegistryRetirement();
    for (const bool exact : {false, true}) {
        capability_lifetime_tests::NativeHost(exact);
        capability_lifetime_tests::SdkBridge(exact);
    }
    using namespace capability_lifetime_tests;
    Native provider;
    CapabilityContext context(CapabilityResolver{
        &provider, Native::Acquire, provider.Generation,
        [](void* state, const CapabilityRequirement& requirement, ModuleGenerationOwner) {
            return Native::Acquire(state, requirement);
        }});
    const auto references = provider.Generation.use_count();
    std::array<ModuleGenerationOwner, 3> differentOwners{Owner, Owner, Owner};
    ++differentOwners[0].Module.Index;
    ++differentOwners[1].Module.Generation;
    ++differentOwners[2].CodeGeneration;
    for (const auto requestedOwner : differentOwners) {
        const auto rejected = context.AcquireDataForOwner(Requirement, requestedOwner);
        Check(!rejected && rejected.GetError().Code() == "module.capability_acquire_invalid" &&
                provider.Generation.use_count() == references,
            "Native exact Capability lookup accepted another owner or retained its rejected lease");
    }
}

void TestAsyncCapabilityPolicy() {
    const std::vector<std::string> workChain{
        "completion-adapter", "trigger", "work-token"};
    const std::vector<std::string> resultChain{
        "completion-adapter", "result-borrow", "trigger", "work-token"};
    const std::vector<std::string> incomplete{"trigger"};
    const std::vector<std::string> unknown{"future-async"};
    const std::vector<std::string> independentFeatures{
        "local-state", "structured-task"};
    const std::vector<std::string> localState{"local-state"};
    const std::vector<std::string> taskGroup{"structured-task"};
    const std::vector<std::string> none;
    const std::vector<std::string> occurrence{"trigger-occurrence"};
    Require(!service::NegotiateAsyncCapability(occurrence, none, false, 1, 1, 1, 1, 4096, 64),
        "required occurrence accepted an incomplete Work chain");
    const auto occurrenceFallback = service::NegotiateAsyncCapability(none, occurrence, true, 1, 1, 1, 1, 4096, 64);
    Require(occurrenceFallback && occurrenceFallback.Value().GrantedFeatures == 0 &&
        occurrenceFallback.Value().SynchronousFallbackSelected, "optional occurrence lost dependency closure");
    auto completeOccurrence = workChain; completeOccurrence.push_back("trigger-occurrence");
    const auto occurrenceGrant = service::NegotiateAsyncCapability(completeOccurrence, none, false, 1, 1, 1, 1, 4096, 64);
    Require(occurrenceGrant && (occurrenceGrant.Value().GrantedFeatures & TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE),
        "complete occurrence declaration was not granted");
    const auto lowOccurrenceBudget = service::NegotiateAsyncCapability(none, completeOccurrence, true, 1, 1, 1, 1, 63, 64);
    Require(lowOccurrenceBudget && lowOccurrenceBudget.Value().GrantedFeatures == 0 &&
        lowOccurrenceBudget.Value().SynchronousFallbackSelected, "optional occurrence survived missing Work budget");

    struct RequiredBudgetCase final {
        const std::vector<std::string>* Features = nullptr;
        std::uint32_t Minimum = 0;
        std::uint64_t ExpectedMask = 0;
    };
    const std::array requiredBudgetCases{
        RequiredBudgetCase{
            &localState, 32, TYE_ABI_ASYNC_FEATURE_LOCAL_STATE},
        RequiredBudgetCase{
            &workChain, 64,
            TYE_ABI_ASYNC_FEATURE_WORK_TOKEN |
                TYE_ABI_ASYNC_FEATURE_TRIGGER |
                TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER},
        RequiredBudgetCase{
            &taskGroup, 96, TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK},
    };
    for (const auto& test : requiredBudgetCases) {
        const auto rejected = service::NegotiateAsyncCapability(
            *test.Features, none, false, 1, 1, 1, 1,
            test.Minimum - 1, 1);
        Require(
            !rejected && rejected.GetError().Code() ==
                             "runtime_module.required_async_budget_insufficient",
            "A required async feature was granted below its minimum Host work budget.");
        const auto accepted = service::NegotiateAsyncCapability(
            *test.Features, none, false, 1, 1, 1, 1,
            test.Minimum, 1);
        Require(
            accepted && accepted.Value().GrantedFeatures == test.ExpectedMask &&
                accepted.Value().WorkBudgetBytes == test.Minimum,
            "A required async feature was rejected at its exact minimum Host work budget.");
    }
    const auto combinedMinimum = service::NegotiateAsyncCapability(
        independentFeatures, none, false, 1, 1, 1, 1, 96, 1);
    Require(
        combinedMinimum && combinedMinimum.Value().GrantedFeatures ==
                               (TYE_ABI_ASYNC_FEATURE_LOCAL_STATE |
                                TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK),
        "Independent capability minima were summed instead of taking their maximum.");

    const auto optionalBudgetFallback = service::NegotiateAsyncCapability(
        none, taskGroup, true, 1, 1, 1, 1, 95, 1);
    Require(
        optionalBudgetFallback &&
            optionalBudgetFallback.Value().GrantedFeatures == 0 &&
            optionalBudgetFallback.Value().SynchronousFallbackSelected,
        "An optional TaskGroup below its runnable budget did not select fallback.");
    const auto optionalBudgetRejected = service::NegotiateAsyncCapability(
        none, taskGroup, false, 1, 1, 1, 1, 95, 1);
    Require(
        !optionalBudgetRejected &&
            optionalBudgetRejected.GetError().Code() ==
                "runtime_module.optional_async_fallback_missing",
        "An optional TaskGroup below its runnable budget was accepted without fallback.");
    const auto optionalBudgetAccepted = service::NegotiateAsyncCapability(
        none, taskGroup, false, 1, 1, 1, 1, 96, 1);
    Require(
        optionalBudgetAccepted &&
            optionalBudgetAccepted.Value().GrantedFeatures ==
                TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK &&
            !optionalBudgetAccepted.Value().SynchronousFallbackSelected,
        "An optional TaskGroup was not granted at its exact runnable budget.");
    for (const auto& test : std::array{
             RequiredBudgetCase{
                 &localState, 32, TYE_ABI_ASYNC_FEATURE_LOCAL_STATE},
             RequiredBudgetCase{
                 &workChain, 64,
                 TYE_ABI_ASYNC_FEATURE_WORK_TOKEN |
                     TYE_ABI_ASYNC_FEATURE_TRIGGER |
                     TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER}}) {
        const auto degraded = service::NegotiateAsyncCapability(
            none, *test.Features, true, 1, 1, 1, 1,
            test.Minimum - 1, 1);
        Require(
            degraded && degraded.Value().GrantedFeatures == 0 &&
                degraded.Value().SynchronousFallbackSelected,
            "An optional async operation chain below its minimum budget was not degraded.");
        const auto admitted = service::NegotiateAsyncCapability(
            none, *test.Features, false, 1, 1, 1, 1,
            test.Minimum, 1);
        Require(
            admitted && admitted.Value().GrantedFeatures == test.ExpectedMask,
            "An optional async operation chain was rejected at its minimum budget.");
    }

    const auto missingRequired = service::NegotiateAsyncCapability(
        incomplete, none, false, 1, 8, 8, 4, 64, 64);
    Require(
        !missingRequired && missingRequired.GetError().Code() ==
            "runtime_module.required_async_feature_dependency_missing",
        "An incomplete required Work/Trigger dependency chain was granted.");
    const auto optionalWithoutFallback = service::NegotiateAsyncCapability(
        none, incomplete, false, 1, 8, 8, 4, 64, 64);
    Require(
        !optionalWithoutFallback && optionalWithoutFallback.GetError().Code() ==
            "runtime_module.optional_async_fallback_missing",
        "An unusable optional async feature was accepted without fallback.");
    const auto optionalFallback = service::NegotiateAsyncCapability(
        none, unknown, true, 1, 8, 8, 4, 64, 64);
    Require(optionalFallback &&
                optionalFallback.Value().GrantedFeatures == 0 &&
                optionalFallback.Value().SynchronousFallbackSelected,
            "Optional capability degradation did not select the declared synchronous fallback.");
    const auto independent = service::NegotiateAsyncCapability(
        independentFeatures, none,
        false, 1, 100, 100, 100, 2u << 20u, 2u << 20u);
    Require(independent &&
                independent.Value().GrantedFeatures ==
                    (TYE_ABI_ASYNC_FEATURE_LOCAL_STATE |
                     TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK) &&
                independent.Value().MaxAdmittedTasks ==
                    AsyncHostMaxAdmittedTasks &&
                independent.Value().MaxExecutingTasks ==
                    AsyncHostMaxExecutingTasks &&
                independent.Value().MaxNestedDepth ==
                    AsyncHostNestedDepthLimit &&
                independent.Value().WorkBudgetBytes ==
                    AsyncHostWorkBudgetBytes &&
                independent.Value().ResultBudgetBytes ==
                    AsyncHostResultBudgetBytes,
            "Independent features or Host-clamped effective limits were not negotiated correctly.");
    const auto singleExecuting = service::NegotiateAsyncCapability(
        none, none, true, 1, 2, 1, 2, 192, 64);
    Require(singleExecuting && singleExecuting.Value().MaxAdmittedTasks == 2 &&
                singleExecuting.Value().MaxExecutingTasks == 1,
            "The Host conflated admitted capacity with execution capacity.");
    const auto boundedExecuting = service::NegotiateAsyncCapability(
        none, none, true, 1, 2, 100, 2, 192, 64);
    Require(boundedExecuting && boundedExecuting.Value().MaxExecutingTasks == 2,
            "Execution capacity exceeded effective admitted capacity.");
    for (const auto limits : std::array{std::pair{0u, 1u}, std::pair{1u, 0u}}) {
        const auto invalid = service::NegotiateAsyncCapability(
            none, none, true, 1, limits.first, limits.second, 2, 192, 64);
        Require(!invalid && invalid.GetError().Code() ==
                    "runtime_module.async_limits_invalid",
                "A zero admitted or executing limit was accepted.");
    }
    const auto complete = service::NegotiateAsyncCapability(
        resultChain, none, false, 1, 8, 8, 4, 64, 1);
    Require(complete &&
                complete.Value().PolicyRevision == AsyncHostPolicyRevision &&
                (complete.Value().GrantedFeatures &
                 TYE_ABI_ASYNC_WORK_FEATURES) ==
                    (TYE_ABI_ASYNC_FEATURE_WORK_TOKEN |
                     TYE_ABI_ASYNC_FEATURE_TRIGGER |
                     TYE_ABI_ASYNC_FEATURE_RESULT_BORROW |
                     TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER),
            "A complete required Work/Trigger/Result chain was not granted under Host policy revision 5.");

    struct HashInput final {
        std::vector<std::string> Required;
        std::vector<std::string> Optional{"local-state"};
        bool Fallback = true;
        std::uint32_t Queue = 1;
        std::uint32_t Concurrency = 8;
        std::uint32_t Executing = 8;
        std::uint32_t Nested = 4;
        std::uint32_t WorkBytes = 64;
        std::uint32_t ResultBytes = 64;
        std::uint32_t Package = 1;
    } baseline;
    baseline.Required = workChain;
    const auto hash = [](const HashInput& input) {
        return service::ComputeAsyncDeclarationHash(
            "test.async.hash", input.Required, input.Optional,
            input.Fallback, input.Queue, input.Concurrency, input.Executing, input.Nested,
            input.WorkBytes, input.ResultBytes, input.Package);
    };
    const auto expected = hash(baseline);
    const auto changed = [&](auto mutate, std::string_view field) {
        auto value = baseline;
        mutate(value);
        Require(hash(value) != expected,
                "Async declaration hash ignored field " +
                    std::string(field) + ".");
    };
    changed([](auto& value) { value.Required.push_back("result-borrow"); },
            "requiredFeatures");
    changed([](auto& value) { value.Optional.push_back("task-group"); },
            "optionalFeatures");
    changed([](auto& value) { value.Fallback = false; },
            "synchronousFallback");
    changed([](auto& value) { value.Queue = 2; }, "queueDepth");
    changed([](auto& value) { ++value.Concurrency; }, "maxAdmittedTasks");
    changed([](auto& value) { ++value.Executing; }, "maxExecutingTasks");
    changed([](auto& value) { ++value.Nested; }, "maxNestedDepth");
    changed([](auto& value) { ++value.WorkBytes; }, "workBudgetBytes");
    changed([](auto& value) { ++value.ResultBytes; }, "resultBudgetBytes");
    changed([](auto& value) { ++value.Package; }, "packageRevision");

    abi::RuntimeContractSummary contracts{};
    contracts.ExportedControlCount = 1;
    contracts.ExportedSystemCount = 2;
    contracts.ExportedHostPortCount = 3;
    contracts.RequiredHostPortCount = 4;
    contracts.LauncherPairingCount = 5;
    contracts.ExportedControlHash = 6;
    contracts.ExportedSystemHash = 7;
    contracts.ExportedHostPortHash = 8;
    contracts.RequiredHostPortHash = 9;
    contracts.LauncherPairingHash = 10;
    const auto plan = service::ComputeAsyncPlanInputFingerprint(
        expected, contracts);
    Require(
        service::ComputeAsyncPlanInputFingerprint(expected + 1, contracts) !=
            plan,
        "Plan-input fingerprint ignored the async declaration.");
    const auto changedContract = [&](auto mutate, std::string_view field) {
        auto value = contracts;
        mutate(value);
        Require(
            service::ComputeAsyncPlanInputFingerprint(expected, value) != plan,
            "Plan-input fingerprint ignored contract field " +
                std::string(field) + ".");
    };
    changedContract([](auto& value) { ++value.ExportedControlCount; },
                    "exportedControlCount");
    changedContract([](auto& value) { ++value.ExportedSystemCount; },
                    "exportedSystemCount");
    changedContract([](auto& value) { ++value.ExportedHostPortCount; },
                    "exportedHostPortCount");
    changedContract([](auto& value) { ++value.RequiredHostPortCount; },
                    "requiredHostPortCount");
    changedContract([](auto& value) { ++value.LauncherPairingCount; },
                    "launcherPairingCount");
    changedContract([](auto& value) { ++value.ExportedControlHash; },
                    "exportedControlHash");
    changedContract([](auto& value) { ++value.ExportedSystemHash; },
                    "exportedSystemHash");
    changedContract([](auto& value) { ++value.ExportedHostPortHash; },
                    "exportedHostPortHash");
    changedContract([](auto& value) { ++value.RequiredHostPortHash; },
                    "requiredHostPortHash");
    changedContract([](auto& value) { ++value.LauncherPairingHash; },
                    "launcherPairingHash");

    struct ManifestInput final {
        std::uint32_t Schema = 6;
        std::string ModuleId = "test.async.manifest";
        std::string Name = "Async Manifest";
        std::string Version = "1.0.0";
        std::uint8_t Kind = 1;
        std::uint8_t GenerationPolicy = 2;
        std::string Binary = "libAsyncManifest.dylib";
        std::string AbiId = "tye.runtime.module";
        std::uint32_t AbiVersion = TYE_MODULE_ABI_VERSION;
        std::vector<service::AsyncManifestDependencyInput> Dependencies{
            {"base", "1.0.0", "2.0.0"}};
        std::vector<std::string> HostServices{"diagnostics"};
        std::vector<std::string> Tags{"async"};
        std::uint64_t Declaration = 11;
        std::uint64_t PlanInput = 12;
    } manifest;
    const auto manifestHash = [](const ManifestInput& value) {
        return service::ComputeAsyncManifestFingerprint(
            value.Schema, value.ModuleId, value.Name, value.Version,
            value.Kind, value.GenerationPolicy, value.Binary, value.AbiId,
            value.AbiVersion, value.Dependencies, value.HostServices,
            value.Tags, value.Declaration, value.PlanInput);
    };
    const auto expectedManifest = manifestHash(manifest);
    const auto changedManifest = [&](auto mutate, std::string_view field) {
        auto value = manifest;
        mutate(value);
        Require(
            manifestHash(value) != expectedManifest,
            "Manifest fingerprint ignored field " + std::string(field) + ".");
    };
    changedManifest([](auto& value) { ++value.Schema; }, "schemaVersion");
    changedManifest([](auto& value) { value.ModuleId += ".changed"; },
                    "moduleId");
    changedManifest([](auto& value) { value.Name += " Changed"; }, "name");
    changedManifest([](auto& value) { value.Version = "1.0.1"; }, "version");
    changedManifest([](auto& value) { ++value.Kind; }, "kind");
    changedManifest([](auto& value) { ++value.GenerationPolicy; },
                    "generationPolicy");
    changedManifest([](auto& value) { value.Binary += ".changed"; }, "binary");
    changedManifest([](auto& value) { value.AbiId += ".changed"; }, "abiId");
    changedManifest([](auto& value) { ++value.AbiVersion; }, "abiVersion");
    changedManifest([](auto& value) {
        value.Dependencies.push_back({"extra", "1.0.0", "2.0.0"});
    },
                    "dependencies");
    changedManifest([](auto& value) {
        value.Dependencies.front().MinInclusive = "1.0.1";
    },
                    "dependency.minInclusive");
    changedManifest([](auto& value) {
        value.Dependencies.front().MaxExclusive = "3.0.0";
    },
                    "dependency.maxExclusive");
    changedManifest([](auto& value) { value.HostServices.push_back("async"); },
                    "hostServices");
    changedManifest([](auto& value) { value.Tags.push_back("changed"); },
                    "tags");
    changedManifest([](auto& value) { ++value.Declaration; },
                    "declarationHash");
    changedManifest([](auto& value) { ++value.PlanInput; },
                    "planInputFingerprint");
}

bool RejectDiagnosticStorage() noexcept {
    return true;
}

std::uint32_t StubHostConstruct(
    void*,
    std::size_t,
    const abi::ObjectHostContext*,
    abi::ModuleError*) noexcept {
    return 1;
}

void StubDestroy(void*) noexcept {}

ISystemHost* StubSystemHost(void*) noexcept {
    return nullptr;
}

std::uint32_t StubPrepareQuiesce(
    void*,
    const abi::ObjectQuiesceContext*,
    abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t StubFinishQuiesce(
    void*,
    abi::QuiesceTransactionHandle,
    abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t StubCapture(
    const void*,
    abi::ObjectStateWriter*,
    abi::ModuleError*) noexcept {
    return 1;
}

std::uint32_t StubRestore(
    void*,
    const abi::ObjectStateReader*,
    abi::ModuleError*) noexcept {
    return 1;
}

class ScopedDirectory final {
public:
    explicit ScopedDirectory(std::filesystem::path path)
        : Path(std::move(path)) {
        std::filesystem::create_directories(Path);
    }

    ~ScopedDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }

    std::filesystem::path Path;
};

struct RetirementClaimBarrier final {
    std::latch Claimed{1};
    std::latch Release{1};
};

RetirementClaimBarrier* ActiveRetirementClaimBarrier = nullptr;

struct ResourceRegistryBarrier final {
    std::latch Locked{1};
    std::latch Release{1};
};

ResourceRegistryBarrier* ActiveResourceRegistryBarrier = nullptr;
ResourceRegistryBarrier* ActiveResourceHostClaimBarrier = nullptr;

struct RetainedCleanupClaimBarrier final {
    std::latch Claimed{1};
    std::latch Release{1};
    std::atomic<std::size_t> Entries{0};
};

RetainedCleanupClaimBarrier* ActiveRetainedCleanupClaimBarrier = nullptr;

void BlockClaimedRetainedCleanup(
    std::size_t,
    std::uint64_t) noexcept {
    auto* barrier = ActiveRetainedCleanupClaimBarrier;
    if (barrier == nullptr) return;
    barrier->Entries.fetch_add(1, std::memory_order_acq_rel);
    barrier->Claimed.count_down();
    barrier->Release.wait();
}

class ScopedRetainedCleanupClaimBarrier final {
public:
    ScopedRetainedCleanupClaimBarrier() {
        ActiveRetainedCleanupClaimBarrier = &_barrier;
        module_manager_test::SetRetainedCleanupClaimHook(
            &BlockClaimedRetainedCleanup);
    }

    ~ScopedRetainedCleanupClaimBarrier() {
        Release();
        module_manager_test::SetRetainedCleanupClaimHook(nullptr);
        ActiveRetainedCleanupClaimBarrier = nullptr;
    }

    void WaitUntilClaimed() { _barrier.Claimed.wait(); }
    void Release() noexcept {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }
    [[nodiscard]] std::size_t Entries() const noexcept {
        return _barrier.Entries.load(std::memory_order_acquire);
    }

private:
    RetainedCleanupClaimBarrier _barrier;
    bool _released = false;
};

struct ModuleDestroyProbe final {
    std::thread::id ExpectedThread;
    ModuleGenerationOwner ExpectedOwner;
    std::atomic<std::size_t> Calls{0};
    std::atomic<bool> Mismatch{false};
};

ModuleDestroyProbe* ActiveModuleDestroyProbe = nullptr;

void RecordModuleDestroy(ModuleGenerationOwner owner) noexcept {
    auto* probe = ActiveModuleDestroyProbe;
    if (probe == nullptr) return;
    if (probe->ExpectedThread != std::this_thread::get_id() ||
        probe->ExpectedOwner != owner) {
        probe->Mismatch.store(true, std::memory_order_release);
    }
    probe->Calls.fetch_add(1, std::memory_order_acq_rel);
}

class ScopedModuleDestroyProbe final {
public:
    explicit ScopedModuleDestroyProbe(ModuleDestroyProbe& probe) {
        ActiveModuleDestroyProbe = &probe;
        module_manager_test::SetModuleDestroyHook(&RecordModuleDestroy);
    }

    ~ScopedModuleDestroyProbe() {
        module_manager_test::SetModuleDestroyHook(nullptr);
        ActiveModuleDestroyProbe = nullptr;
    }
};

void NotifySchedulerControlWork(void* context) noexcept {
    auto* scheduler = static_cast<Scheduler*>(context);
    if (scheduler != nullptr) scheduler->NotifyControlWork();
}

struct LifecycleWakeProbe final {
    std::atomic<std::size_t> Calls{0};
};

struct LifecycleWakeBarrier final {
    std::latch Entered{1};
    std::latch Release{1};
    std::atomic<std::size_t> Calls{0};
};

std::latch* LifecycleWakeRebindWaitLatch = nullptr;

void RecordLifecycleWakeRebindWait() noexcept {
    if (LifecycleWakeRebindWaitLatch != nullptr) {
        LifecycleWakeRebindWaitLatch->count_down();
    }
}

void RecordLifecycleWake(void* context) noexcept {
    auto* probe = static_cast<LifecycleWakeProbe*>(context);
    if (probe != nullptr) {
        probe->Calls.fetch_add(1, std::memory_order_acq_rel);
    }
}

void BlockLifecycleWake(void* context) noexcept {
    auto* barrier = static_cast<LifecycleWakeBarrier*>(context);
    if (barrier == nullptr) return;
    barrier->Calls.fetch_add(1, std::memory_order_acq_rel);
    barrier->Entered.count_down();
    barrier->Release.wait();
}

class LifecycleRetirementPump final {
public:
    explicit LifecycleRetirementPump(ModuleManager& modules)
        : _modules(modules), _worker([this] { Run(); }) {}

    ~LifecycleRetirementPump() {
        {
            std::lock_guard lock(_mutex);
            _stopping = true;
            _pending = true;
        }
        _wake.notify_all();
        _worker.join();
    }

    LifecycleRetirementPump(const LifecycleRetirementPump&) = delete;
    LifecycleRetirementPump& operator=(const LifecycleRetirementPump&) = delete;

    static void Notify(void* context) noexcept {
        auto* pump = static_cast<LifecycleRetirementPump*>(context);
        if (pump == nullptr) return;
        {
            std::lock_guard lock(pump->_mutex);
            pump->_pending = true;
        }
        pump->_wake.notify_all();
    }

    bool WaitForPass(
        std::size_t previous,
        std::chrono::steady_clock::time_point deadline) {
        std::unique_lock lock(_mutex);
        return _completed.wait_until(lock, deadline, [&] {
            return _passes > previous;
        });
    }

    std::size_t Passes() const noexcept {
        std::lock_guard lock(_mutex);
        return _passes;
    }

private:
    void Run() noexcept {
        std::unique_lock lock(_mutex);
        while (true) {
            _wake.wait(lock, [&] { return _pending; });
            if (_stopping) return;
            _pending = false;
            lock.unlock();
            _modules.DrainCommittedRetirements();
            lock.lock();
            ++_passes;
            _completed.notify_all();
        }
    }

    ModuleManager& _modules;
    mutable std::mutex _mutex;
    std::condition_variable _wake;
    std::condition_variable _completed;
    bool _pending = false;
    bool _stopping = false;
    std::size_t _passes = 0;
    std::thread _worker;
};

void BlockLockedResourceRegistry(
    resource_manager_test::RegistryPhase phase) noexcept {
    if (phase != resource_manager_test::RegistryPhase::ReleaseLocked ||
        ActiveResourceRegistryBarrier == nullptr) {
        return;
    }
    ActiveResourceRegistryBarrier->Locked.count_down();
    ActiveResourceRegistryBarrier->Release.wait();
}

class ScopedResourceRegistryBarrier final {
public:
    ScopedResourceRegistryBarrier() {
        ActiveResourceRegistryBarrier = &_barrier;
        resource_manager_test::SetRegistryHook(
            &BlockLockedResourceRegistry);
    }

    ~ScopedResourceRegistryBarrier() {
        Release();
        resource_manager_test::SetRegistryHook(nullptr);
        ActiveResourceRegistryBarrier = nullptr;
    }

    void WaitUntilLocked() { _barrier.Locked.wait(); }
    void Release() {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }

private:
    ResourceRegistryBarrier _barrier;
    bool _released = false;
};

void BlockClaimedResourceHost(
    resource_manager_test::RegistryPhase phase) noexcept {
    if (phase !=
            resource_manager_test::RegistryPhase::ResourceHostClaimed ||
        ActiveResourceHostClaimBarrier == nullptr) {
        return;
    }
    ActiveResourceHostClaimBarrier->Locked.count_down();
    ActiveResourceHostClaimBarrier->Release.wait();
}

class ScopedResourceHostClaimBarrier final {
public:
    ScopedResourceHostClaimBarrier() {
        ActiveResourceHostClaimBarrier = &_barrier;
        resource_manager_test::SetRegistryHook(&BlockClaimedResourceHost);
    }

    ~ScopedResourceHostClaimBarrier() {
        Release();
        resource_manager_test::SetRegistryHook(nullptr);
        ActiveResourceHostClaimBarrier = nullptr;
    }

    void WaitUntilClaimed() { _barrier.Locked.wait(); }
    void Release() {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }

private:
    ResourceRegistryBarrier _barrier;
    bool _released = false;
};

void BlockClaimedReloadRetirement(
    module_manager_test::RetirementKind kind) noexcept {
    if (kind != module_manager_test::RetirementKind::Reload ||
        ActiveRetirementClaimBarrier == nullptr) {
        return;
    }
    ActiveRetirementClaimBarrier->Claimed.count_down();
    ActiveRetirementClaimBarrier->Release.wait();
}

class ScopedRetirementClaimBarrier final {
public:
    ScopedRetirementClaimBarrier() {
        ActiveRetirementClaimBarrier = &_barrier;
        module_manager_test::SetRetirementClaimHook(
            &BlockClaimedReloadRetirement);
    }

    ~ScopedRetirementClaimBarrier() {
        Release();
        module_manager_test::SetRetirementClaimHook(nullptr);
        ActiveRetirementClaimBarrier = nullptr;
    }

    ScopedRetirementClaimBarrier(const ScopedRetirementClaimBarrier&) = delete;
    ScopedRetirementClaimBarrier& operator=(
        const ScopedRetirementClaimBarrier&) = delete;

    void WaitUntilClaimed() { _barrier.Claimed.wait(); }
    void Release() {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }

private:
    RetirementClaimBarrier _barrier;
    bool _released = false;
};

void CopyModule(
    const std::filesystem::path& source,
    const std::filesystem::path& destination) {
    std::error_code error;
    std::filesystem::copy_file(
        source,
        destination,
        std::filesystem::copy_options::overwrite_existing,
        error);
    Require(!error, "Could not replace the runtime module source fixture.");
    const auto metadata = std::filesystem::path(source.string() + ".manifest.json");
    if (std::filesystem::exists(metadata)) {
        std::filesystem::copy_file(metadata, destination.string() + ".manifest.json",
            std::filesystem::copy_options::overwrite_existing, error);
        Require(!error, "Could not copy build-time fixture metadata.");
    }
}


void WriteManifest(
    const std::filesystem::path& path,
    const std::string& binary,
    const std::string& id = "test.runtime.fixture",
    const std::vector<service::AsyncManifestDependencyInput>& dependencies = {},
    bool metadataFreeNegativeFixture = false) {
    const auto sidecar = std::filesystem::path((path.parent_path() / binary).string() + ".manifest.json");
    abi::ModuleManifestAuthorV10 input;
    if (std::filesystem::exists(sidecar)) {
        auto parsed = service::LoadModuleManifest(sidecar);
        Require(bool(parsed), parsed ? "" : parsed.GetError().Code());
        input = test::CopyManifestInput(parsed.Value());
    } else {
        Require(metadataFreeNegativeFixture, "A positive fixture is missing its authored schema10 sidecar.");
        // Explicit negative fixtures stop before reading a descriptor.
        abi::RuntimeModuleDescriptor descriptor{};
        descriptor.StructSize = sizeof(descriptor);
        descriptor.ModuleId = {id.data(), id.size()};
        descriptor.DisplayName = {"Runtime fixture", 15};
        descriptor.Version = {"1.0.0", 5};
        abi::RuntimeModuleCExportState exported(descriptor);
        input = abi::MakeModuleManifestAuthorV10(exported.Descriptor(), exported.Protocols(),
            exported.ProtocolCount(), nullptr, binary);
    }
    input.Binary = binary; input.Id = id;
    input.Dependencies.clear();
    for (const auto& d : dependencies) input.Dependencies.push_back({d.Id, d.MinInclusive, d.MaxExclusive});
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << abi::WriteModuleManifestV10(input);
    Require(bool(stream), "Could not write schema10 module manifest.");
}

void WriteAbi13CManifest(
    const std::filesystem::path& path, const std::string& binary,
    bool diagnosticOnly = false, bool structuredTask = false) {
    abi::ModuleManifestAuthorV10 input;
    if (diagnosticOnly || structuredTask) {
        auto library = NativeLibrary::Open(path.parent_path() / binary);
        Require(bool(library), "Could not open C metadata fixture");
        auto symbol = library.Value().FindSymbol(TYE_MODULE_BOOTSTRAP_ENTRY);
        Require(bool(symbol), "Could not find C bootstrap");
        TyeModuleBootstrapFunctionV1 entry{};
        auto pointer = symbol.Value(); std::memcpy(&entry, &pointer, sizeof(entry));
        TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host);
        host.AbiVersion = TYE_MODULE_ABI_VERSION; host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
        const auto bootstrap = test::ModuleBootstrap(host);
        TyeModuleRootV15 root{}; TyeAbiModuleError error{};
        Require(entry(&bootstrap, &root, sizeof(root), &error), "Could not author C metadata");
        Require(!root.Instance && !root.Destroy, "C metadata fixture unexpectedly owns an Instance");
        input = test::ModuleManifestInput(root, binary);
    } else {
        // Historical task-group feature rejection needs no executable DSO.
        abi::RuntimeModuleDescriptor descriptor{}; descriptor.StructSize = sizeof(descriptor);
        descriptor.ModuleId = {"test.abi13.c_fixture", 20};
        descriptor.DisplayName = {"ABI 13 C Fixture", 16}; descriptor.Version = {"1.0.0", 5};
        abi::RuntimeModuleCExportState exported(descriptor);
        input = abi::MakeModuleManifestAuthorV10(exported.Descriptor(), exported.Protocols(),
            exported.ProtocolCount(), nullptr, binary);
        input.AsyncPresent = true; input.Async.RequiredFeatures = {"completion-adapter", "local-state",
            "result-borrow", "task-group", "trigger", "work-token"};
        input.Async.QueueDepth = 1; input.Async.MaxAdmittedTasks = input.Async.MaxExecutingTasks = 8;
        input.Async.MaxNestedDepth = 2; input.Async.WorkBudgetBytes = 256; input.Async.ResultBudgetBytes = 8;
        input.HostRequests = TestDeclaredHostRequests(
            {"completion-adapter", "local-state", "result-borrow", "trigger", "work-token"}, {});
        input.HostRequests.push_back({"task-group", TYE_PROTOCOL_REQUIRED, 4, 0x123456789abcdef0ull,
            0xfedcba9876543210ull, 1, 48, 1});
    }
    std::ofstream stream(path); stream << abi::WriteModuleManifestV10(input);
    Require(bool(stream), "Could not write the schema10 C fixture manifest.");
}

void TestModuleSourcePreparation(const std::filesystem::path& fixture) {
    struct Environment {
        ~Environment() { unsetenv("TYE_TEST_LOCATION_PREFLIGHT"); }
    } environment;
    Require(setenv("TYE_TEST_LOCATION_PREFLIGHT", "1", 1) == 0, "Source preparation fixture mode");
    struct RootReleaseObservation {
        std::shared_ptr<BudgetLedger> Ledger;
        std::uint64_t Charged = 0;
        unsigned Calls = 0;
    } rootRelease;
    struct RootOwner {
        NativeLibrary Library;
        TyeModuleRootV15 Root{};
        RootReleaseObservation* Release = nullptr;
        ~RootOwner() {
            if (Release) {
                Release->Charged = Release->Ledger->Snapshot().Subsystems[
                    static_cast<std::size_t>(BudgetSubsystem::Module)].ChargedBytes;
                ++Release->Calls;
            }
            if (Root.Destroy) Root.Destroy(Root.Instance);
        }
    };
    auto root = std::make_shared<RootOwner>();
    auto opened = NativeLibrary::Open(fixture); Require(bool(opened), "Source preparation DSO");
    root->Library = std::move(opened).Value();
    auto symbol = root->Library.FindSymbol(TYE_MODULE_BOOTSTRAP_ENTRY); Require(bool(symbol), "Source preparation bootstrap");
    TyeModuleBootstrapFunctionV1 entry{}; auto pointer = symbol.Value(); std::memcpy(&entry, &pointer, sizeof(entry));
    TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host);
    host.AbiVersion = TYE_MODULE_ABI_VERSION; host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    const auto bootstrap = test::ModuleBootstrap(host); TyeAbiModuleError error{};
    Require(entry(&bootstrap, &root->Root, sizeof(root->Root), &error) && TyeValidateModuleRootV15(&root->Root), "Actual Source preparation root");
    // This existing DSO has generation-static tables and no root instance. The
    // RAII owner still owns the actual output and would Destroy before closing.
    Require(!root->Root.Instance && !root->Root.Destroy, "Source proof fixture root contract changed");
    ScopedDirectory directory(std::filesystem::temp_directory_path() /
        ("tye-source-preparation-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())));
    const auto path = directory.Path / "module.json";
    const auto originalManifest = abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root, fixture.filename().string()));
    { std::ofstream out(path); out << originalManifest;
      Require(bool(out), "Source preparation manifest write"); }
    auto manifest = service::LoadModuleManifest(path); Require(bool(manifest), "Source preparation real Manifest");
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Source preparation ledger");
    std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
    const ModuleGenerationOwner owner{{57, 3}, 8};
    const auto before = ledger->Snapshot().Global;
    std::uint64_t preflightBytes = 0;
    {
        auto proof = service::PreflightModuleSources(root->Root, *ledger, owner);
        Require(bool(proof), "Actual root preflight");
        preflightBytes = proof.Value().MetadataReservation.Bytes();
    }
    auto limitedConfig = BudgetLedgerConfig::Defaults();
    limitedConfig.ModuleMetadataBytes = preflightBytes;
    auto limitedMade = BudgetLedger::Create(limitedConfig); Require(bool(limitedMade), "Bounded preparation config");
    std::shared_ptr<BudgetLedger> limited = std::move(limitedMade).Value();
    auto capacity = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner, limited, root);
    Require(!capacity && capacity.GetError().Code() == "module.metadata_capacity", "Wrapper exceeded preflight-only capacity");
    Require(limited->Snapshot().Global.ChargedBytes == 0 && limited->Snapshot().Global.ReservedBytes == 0,
        "Wrapper refusal leaked metadata or floor");
    auto mismatched = manifest.Value(); mismatched.Name += " mismatch";
    Require(!service::ModuleSourcePreparation::Create(root->Root, mismatched, owner, ledger, root), "Mismatched Manifest prepared");
    Require(!service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner, ledger, {}), "Missing root owner prepared");
    Require(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes &&
        ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes, "Rejected preparation leaked budget");
    // Host-owned canonical variants of the actual DSO input. Future OPTIONAL
    // tables have fully valid backing storage; skipping them is a negotiation
    // property, not an invalid-memory experiment.
    for (unsigned variant = 0; variant != 2; ++variant) {
        struct FutureRootOwner {
            std::shared_ptr<RootOwner> Original;
            TyeRuntimeMetadataV2 Metadata{};
            TyeMetadataProtocolV2 MetadataTable{};
            TyeObjectPlanProtocolV1 Future{};
            std::array<TyeModuleProtocolEntryV1, 3> Entries{};
            TyeModuleRootV15 Root{};
        };
        auto future = std::make_shared<FutureRootOwner>(); future->Original = root;
        Require(root->Root.ProtocolCount == 2, "Expected new-only DSO directory");
        future->Root = root->Root;
        std::copy_n(root->Root.Protocols, 2, future->Entries.begin());
        for (auto& protocol : future->Entries) if (protocol.InterfaceId == TYE_MODULE_METADATA_ID) {
            future->MetadataTable = *static_cast<const TyeMetadataProtocolV2*>(protocol.Table);
            future->Metadata = *future->MetadataTable.Descriptor;
            future->MetadataTable.Descriptor = &future->Metadata;
            protocol.Table = &future->MetadataTable;
        }
        const auto version = variant == 0 ? 2u : 1u;
        const auto hash = variant == 1 ? TYE_MODULE_PLAN_HASH ^ UINT64_C(1) : TYE_MODULE_PLAN_HASH;
        future->Future.Header = {sizeof(TyeObjectPlanProtocolV1), version, TYE_MODULE_PLAN_ID, hash,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, nullptr};
        future->Entries[2] = {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_OPTIONAL, TYE_MODULE_PLAN_ID, hash,
            version, sizeof(TyeObjectPlanProtocolV1), sizeof(TyeObjectPlanProtocolV1),
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &future->Future};
        future->Root.Protocols = future->Entries.data(); future->Root.ProtocolCount = 3;
        std::size_t scratchBytes = 0;
        Require(TyeModuleDeclarationScratchBytesV2(&future->Metadata, 3, &scratchBytes), "Future optional canonical capacity");
        std::vector<std::uint32_t> scratch(scratchBytes / sizeof(std::uint32_t));
        Require(TyeComputeModuleDeclarationV2(&future->Metadata, future->Entries.data(), 3, nullptr,
            scratch.data(), scratchBytes, &future->Metadata.DeclarationHash), "Future optional canonical identity");
        future->Metadata.PlanInputFingerprint = TyeComputeModulePlanInputV2(future->Metadata.DeclarationHash);
        { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(future->Root, fixture.filename().string()));
          Require(bool(out), "Future optional Manifest write"); }
        auto futureManifest = service::LoadModuleManifest(path); Require(bool(futureManifest), "Future optional Manifest parse");
        auto accepted = service::ModuleSourcePreparation::Create(future->Root, futureManifest.Value(), owner, ledger, future, TestHostInterfaceSupport());
        Require(bool(accepted), accepted ? "" : accepted.GetError().Message());
        Require(!accepted.Value()->OldSource() && accepted.Value()->LocationSource(), "Future OPTIONAL Plan was retained as supported OldSource");
        Require(accepted.Value()->Descriptor().Systems.size() == 1, "Future optional Plan changed System count");
        const auto type = accepted.Value()->Descriptor().Systems.front().Type;
        const auto* selected = accepted.Value()->Selection(TYE_PLAN_OBJECT_SYSTEM, type);
        Require(selected && selected->Source == TYE_LOCATION_SOURCE_PLACEMENT1,
            "Future optional Plan changed the selected Source");
        accepted.Value().reset();
        future->Entries[2].Flags = TYE_PROTOCOL_REQUIRED;
        auto required = service::ModuleSourcePreparation::Create(future->Root, futureManifest.Value(), owner, ledger, future);
        Require(!required && required.GetError().Code() == "module.source_directory_invalid", "Unsupported REQUIRED Plan was accepted");
        Require(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes &&
            ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes, "Future protocol preparation leaked budget");
    }
    auto prepared = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner, ledger, root, TestHostInterfaceSupport());
    Require(bool(prepared), prepared ? "" : prepared.GetError().Message());
    const auto& descriptor = prepared.Value()->Descriptor();
    Require(descriptor.Systems.size() == 1 && descriptor.Systems.front().Plan.Role == TYE_PLAN_ROLE_PLAN, "Proof lost valid System role");
    const auto* selection = prepared.Value()->Selection(TYE_PLAN_OBJECT_SYSTEM, descriptor.Systems.front().Type);
    Require(selection && selection->Source == TYE_LOCATION_SOURCE_PLACEMENT1 && !prepared.Value()->OldSource() &&
        prepared.Value()->LocationSource(), "Proof changed unique Source selection");
    Require(!prepared.Value()->Selection(TYE_PLAN_OBJECT_CONTROL, descriptor.Systems.front().Type) &&
        prepared.Value()->Owner() == owner && descriptor.Systems.front().Plan.Budget == prepared.Value()->Budget(), "Proof lost object/budget identity");
    Require(ledger->Snapshot().Global.ChargedBytes > before.ChargedBytes &&
        ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes, "Proof did not own committed metadata and floor");
    {
        std::shared_ptr<const service::ModuleSourcePreparation> bound;
        std::weak_ptr<BudgetLedger> weakLedger;
        {
            auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
            Require(bool(created), "Binding last-ledger owner");
            std::shared_ptr<BudgetLedger> originalLedger = std::move(created).Value();
            weakLedger = originalLedger;
            auto proof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner,
                originalLedger, root, TestHostInterfaceSupport());
            Require(bool(proof), "Binding last-ledger proof");
            auto binding = service::ModuleSourcePreparation::BindRootLifetime(proof.Value(), root);
            Require(bool(binding), "Binding last-ledger admission");
            bound = std::move(binding).Value();
        }
        Require(!weakLedger.expired(), "Source binding lost the original ledger");
        bound.reset();
        Require(weakLedger.expired(), "Source binding retained its ledger after final refund");
    }
    const auto metadataBytes = ledger->Snapshot().Subsystems[
        static_cast<std::size_t>(BudgetSubsystem::Module)].ChargedBytes;
    rootRelease.Ledger = ledger;
    root->Release = &rootRelease;
    std::weak_ptr<RootOwner> weakRoot = root;
    std::weak_ptr<const void> weakCode = root->Library.CodeLifetime();
    {
        const auto charged = ledger->Snapshot().Global;
        Require(!service::ModuleSourcePreparation::PrepareObject({}, TYE_PLAN_OBJECT_SYSTEM, descriptor.Systems.front().Type), "Missing object proof accepted");
        Require(!service::ModuleSourcePreparation::PrepareObject(prepared.Value(), TYE_PLAN_OBJECT_LAUNCHER, descriptor.Systems.front().Type), "Launcher entered System Source path");
        Require(!service::ModuleSourcePreparation::PrepareObject(prepared.Value(), TYE_PLAN_OBJECT_CONTROL, descriptor.Systems.front().Type), "Wrong kind derived object request");
        Require(!service::ModuleSourcePreparation::PrepareObject(prepared.Value(), TYE_PLAN_OBJECT_SYSTEM, 0), "Unknown type derived object request");
        auto object = service::ModuleSourcePreparation::PrepareObject(prepared.Value(), TYE_PLAN_OBJECT_SYSTEM, descriptor.Systems.front().Type);
        Require(bool(object), "Valid PLAN object request rejected");
        Require(object.Value().System() == &descriptor.Systems.front() && !object.Value().Control() &&
            object.Value().Selected() == selection && object.Value().Preparation()->Owner() == owner &&
            object.Value().System()->Plan.Budget == prepared.Value()->Budget(), "Object request lost proof-bound identity");
        Require(ledger->Snapshot().Global.ChargedBytes == charged.ChargedBytes &&
            ledger->Snapshot().Global.ReservedBytes == charged.ReservedBytes, "Value request duplicated generation admission");
        root.reset();
        Require(!weakRoot.expired() && !weakCode.expired(), "Proof dropped actual root/DSO owner");
        prepared.Value().reset();
        Require(!weakRoot.expired() && !weakCode.expired() && object.Value().System(), "Object request dropped its original proof");
    }
    Require(weakRoot.expired() && weakCode.expired(), "Proof retained actual root after last owner");
    Require(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes &&
        ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes, "Last proof owner leaked budget");

    // Use the real manager's bound proof and original last-pin wake. Refunding
    // the wrapper before that pin's deleter returns exposes uncharged live
    // source storage to the control owner awakened by the release.
    CopyModule(fixture, directory.Path / fixture.filename());
    { std::ofstream out(path); out << originalManifest; Require(bool(out), "Binding lifetime manifest write"); }
    {
        EventLog events;
        ResourceManager resources(events, ledger.get());
        ModuleManager modules(events, ledger.get(), TestHostInterfaceSupport());
        Require(bool(modules.BindSourceBudgetOwner(ledger)), "Binding lifetime ledger owner");
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "binding-shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = path,
        });
        Require(bool(loaded), loaded ? "" : loaded.GetError().Message());
        struct WakeObservation {
            BudgetLedger* Ledger;
            std::uint64_t Charged = 0;
            unsigned Calls = 0;
            bool Armed = false;
        } observation{ledger.get()};
        modules.BindLifecycleRetirementWake(&observation, [](void* context) noexcept {
            auto& value = *static_cast<WakeObservation*>(context);
            if (!value.Armed) return;
            value.Charged = value.Ledger->Snapshot().Global.ChargedBytes;
            ++value.Calls;
        });
        bool chargedThroughWake = true;
        for (bool rebind : {false, true}) {
            const auto baseline = ledger->Snapshot().Global;
            std::shared_ptr<const service::ModuleSourcePreparation> bound;
            {
                auto definition = modules.AcquireDefinition(loaded.Value());
                Require(bool(definition) && definition.Value().SourcePreparation(), "Binding lifetime definition");
                bound = definition.Value().SourcePreparation();
                if (rebind) {
                    auto rebound = service::ModuleSourcePreparation::BindRootLifetime(bound, definition.Value().CodeLifetime());
                    Require(bool(rebound), "Binding lifetime rebind");
                    bound = std::move(rebound).Value();
                }
            }
            const auto charged = ledger->Snapshot().Global;
            Require(charged.ChargedBytes > baseline.ChargedBytes, "Binding lifetime wrapper admission");
            observation.Calls = 0;
            observation.Armed = true;
            {
                const auto type = bound->Descriptor().Systems.front().Type;
                auto object = service::ModuleSourcePreparation::PrepareObject(bound, TYE_PLAN_OBJECT_SYSTEM, type);
                Require(bool(object), "Binding lifetime object request");
                bound.reset();
                Require(observation.Calls == 0 && object.Value().System() &&
                    ledger->Snapshot().Global.ChargedBytes == charged.ChargedBytes,
                    "Object request lost the original source binding");
            }
            observation.Armed = false;
            if (observation.Calls != 1 || observation.Charged != charged.ChargedBytes)
                std::cerr << "source binding at wake rebind=" << rebind << " expected=" << charged.ChargedBytes
                          << " actual=" << observation.Charged << " calls=" << observation.Calls << '\n';
            chargedThroughWake &= observation.Calls == 1 && observation.Charged == charged.ChargedBytes;
            const auto released = ledger->Snapshot().Global;
            Require(released.ChargedBytes == baseline.ChargedBytes &&
                released.ReservedBytes == baseline.ReservedBytes, "Binding wrapper did not refund exactly once");
        }
        modules.BindLifecycleRetirementWake(nullptr, nullptr);
        Require(bool(modules.ShutdownModuleAtEpochBoundary(loaded.Value())), "Binding lifetime physical cleanup");
        if (rootRelease.Calls != 1 || rootRelease.Charged != metadataBytes)
            std::cerr << "source metadata at root release expected=" << metadataBytes << " actual="
                      << rootRelease.Charged << " calls=" << rootRelease.Calls << '\n';
        Require(rootRelease.Calls == 1 && rootRelease.Charged == metadataBytes,
            "Source metadata refunded before its original root and value cleanup returned");
        Require(chargedThroughWake, "Source binding refunded before its last code pin and lifecycle wake returned");
    }
    Require(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes &&
        ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes, "Binding lifetime final budget");
}

void TestCAbiDiagnosticMalformedMatrix(
    const std::filesystem::path& fixture) {
    const std::array cases{
        "event-size", "null-subjects", "subject-limit", "event-reserved0",
        "event-reserved", "severity", "code-zero", "code-null",
        "code-limit", "message-null", "message-limit", "subject-size",
        "subject-kind", "subject-reserved", "valid"};
    for (const auto* testCase : cases) {
        const auto serial = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(
            std::filesystem::temp_directory_path() /
            ("tye-c-diagnostic-" + std::string(testCase) + "-" + serial));
        const auto binary = directory.Path / fixture.filename();
        CopyModule(fixture, binary);
        const auto manifest = directory.Path / "module.json";
        WriteAbi13CManifest(manifest, binary.filename().string(), true);
        Require(::setenv("TYE_TEST_C_DIAGNOSTIC_CASE", testCase, 1) == 0,
                "Could not select the C diagnostic malformed case.");
        EventLog events;
        ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        const auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
        Require(
            static_cast<bool>(loaded),
            "The pure-C diagnostic fixture failed case " +
                std::string(testCase) + ": " + std::string(loaded.GetError().Code()));
        Require(events.Count("test.abi14.c_fixture.diagnostic_case_reached") == 1,
                "The original C diagnostic branch was not reached exactly once.");
        bool matchingReceipt = false;
        for (const auto& event : events.Snapshot()) {
            if (event.Code.View() == "test.abi14.c_fixture.diagnostic_case_reached")
                matchingReceipt = event.Message.View() == testCase;
        }
        Require(matchingReceipt, "The diagnostic receipt identifies a different case.");
        if (std::string_view(testCase) == "valid") {
            Require(events.Count("test.abi13.c_fixture.load") == 1,
                    "A valid pure-C load diagnostic was not retained once.");
        } else {
            Require(events.Count("test.abi13.c_fixture.load") == 0,
                    "A malformed pure-C diagnostic was partially retained.");
        }
        std::cout << "C diagnostic case reached: " << testCase << '\n';
        Require(::unsetenv("TYE_TEST_C_DIAGNOSTIC_CASE") == 0,
            "Could not clear the C diagnostic malformed case.");
    }
}

void TestCStructuredModuleAdmission(const std::filesystem::path& fixture) {
    // Simulated deficient Host snapshots, not historical Host binaries.
    for (unsigned deficiency = 0; deficiency < 4; ++deficiency) {
        for (bool optional : {false, true}) {
            auto interfaces = TestHostInterfaceSupport();
            auto entry = std::find_if(interfaces.begin(), interfaces.end(), [](const auto& e) {
                return e.Id == TYE_TRIGGER_OCCURRENCE_INTERFACE_ID;
            });
            Require(entry != interfaces.end(), "Executor did not advertise occurrence support");
            if (deficiency == 0) interfaces.erase(entry);
            if (deficiency == 1) entry->Version = 0;
            if (deficiency == 2) ++entry->Hash;
            if (deficiency == 3) entry->Size = sizeof(TyeHostTableHeaderV1);
            EventLog events; ModuleManager modules(events, nullptr, interfaces);
            auto module = modules.RegisterModule("test.occurrence.support"); Require(bool(module), "occurrence module");
            ModuleDescriptorSnapshot descriptor; descriptor.Id = "test.occurrence.support"; descriptor.AsyncPresent = true;
            descriptor.Async.RequiredFeatures = {"work-token", "trigger", "completion-adapter"};
            (optional ? descriptor.Async.OptionalFeatures : descriptor.Async.RequiredFeatures).push_back("trigger-occurrence");
            descriptor.Async.SynchronousFallback = optional;
            descriptor.Async.HostRequests = TestDeclaredHostRequests(descriptor.Async.RequiredFeatures, descriptor.Async.OptionalFeatures);
            auto grant = service::NegotiateAsyncCapability(descriptor.Async.RequiredFeatures, descriptor.Async.OptionalFeatures,
                optional, 1, 2, 1, 2, 4096, 64);
            Require(bool(grant), "occurrence capability negotiation"); descriptor.Async.Grant = grant.Value();
            auto installed = modules.InstallDescriptor(module.Value(), descriptor);
            if (optional) Require(installed && !(modules.GetDescriptor(module.Value())->Async.Grant.GrantedFeatures &
                TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE) && modules.GetDescriptor(module.Value())->Async.Grant.SynchronousFallbackSelected,
                "deficient occurrence Host did not select fallback");
            else Require(!installed && installed.GetError().Code() == "runtime_module.required_host_extension_unavailable" &&
                !modules.GetDescriptor(module.Value()), "deficient occurrence Host published required descriptor");
        }
    }
    for (const auto missingId : {TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID,
                                TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID}) {
        for (bool optional : {false, true}) {
            auto interfaces = TestHostInterfaceSupport();
            std::erase_if(interfaces, [&](const auto& entry) { return entry.Id == missingId; });
            EventLog checkedEvents;
            ModuleManager checked(checkedEvents, nullptr, interfaces);
            interfaces = TestHostInterfaceSupport(); // Must not mutate the manager's copied snapshot.
            auto handle = checked.RegisterModule("test.support.snapshot");
            Require(handle.IsSuccess(), "register support snapshot test");
            ModuleDescriptorSnapshot candidate; candidate.Id = "test.support.snapshot";
            candidate.AsyncPresent = true;
            const std::vector<std::string> features{missingId == TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID ? "access-grant" : "structured-task"};
            candidate.Async.RequiredFeatures = optional ? std::vector<std::string>{} : features;
            candidate.Async.OptionalFeatures = optional ? features : std::vector<std::string>{};
            candidate.Async.SynchronousFallback = optional;
            candidate.Async.HostRequests = TestDeclaredHostRequests(candidate.Async.RequiredFeatures, candidate.Async.OptionalFeatures);
            auto grant = service::NegotiateAsyncCapability(candidate.Async.RequiredFeatures, candidate.Async.OptionalFeatures,
                optional, 1, 2, 1, 2, 4096, 64);
            Require(grant.IsSuccess(), "declaration must be independent of missing Host support");
            candidate.Async.Grant = grant.Value();
            const auto before = checked.CapabilityRevision();
            auto installed = checked.InstallDescriptor(handle.Value(), candidate);
            if (!optional) Require(!installed && installed.GetError().Code() == "runtime_module.required_host_extension_unavailable" &&
                !checked.GetDescriptor(handle.Value()) && checked.CapabilityRevision() == before,
                "missing required interface published a descriptor or changed capability state");
            else Require(installed && checked.GetDescriptor(handle.Value())->Async.Grant.GrantedFeatures == 0 &&
                checked.GetDescriptor(handle.Value())->Async.Grant.SynchronousFallbackSelected,
                "missing optional interface did not select the declared fallback");
        }
    }
    std::cout << "Host support snapshot: missing Task v2/discovery/Resource Query required and optional cases reached\n";
    const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-c-task-admission-" + serial));
    const auto binary = directory.Path / fixture.filename();
    CopyModule(fixture, binary);
    const auto manifest = directory.Path / "module.json";
    WriteAbi13CManifest(manifest, binary.filename().string(), false, true);
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false, .ManifestPath = manifest});
    Require(loaded.IsSuccess(), loaded ? "C Task admission" : loaded.GetError().Code());
    const auto* descriptor = modules.GetDescriptor(loaded.Value());
    Require(descriptor && descriptor->Async.Grant.GrantedFeatures ==
        (TYE_ABI_ASYNC_WORK_FEATURES | TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK),
        "Default C descriptor/Manifest did not negotiate the complete requested chain.");
}

struct ScopedPlanCommand {
    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};

struct SdkScopedPlan final : SystemHost<SchedulerCommand> {
    SystemHost<SchedulerCommand> First;
    SystemHost<SchedulerCommand> Second;
    abi::CAbiCppSystemHostBridge Bridge;
    bool WithExports;
    SdkScopedPlan(ModuleGenerationOwner owner, unsigned mode)
        : SystemHost("sdk-scoped-root", owner, mode == 25 ? ExecutionAffinity::SchedulerThread : ExecutionAffinity::AnyWorker),
          First("sdk-scoped-first-host", owner, mode == 24 ? ExecutionAffinity::SchedulerThread : ExecutionAffinity::AnyWorker),
          Second("sdk-scoped-second-host", owner), WithExports(mode == 26) {
        Require(bool(First.Connect(*this)) && bool(Second.Connect(*this)), "SDK child connections");
        if (mode == 44) {
            for (auto* host : {&First, &Second}) {
                const auto release = CheckPoint::Named("scoped-trigger-release");
                auto update = host->BeginUpdate();
                Require(bool(update.DeclareCheckPoint({release, {}, {}})), "SDK Trigger release point");
                auto producer = update.Bind<ScopedPlanCommand>({"trigger-producer", ExecutionAffinity::AnyWorker, {release}, {}});
                auto target = update.Bind<ScopedPlanCommand>({"trigger-target", ExecutionAffinity::AnyWorker, {}, {release}});
                Require(bool(producer) && bool(target), "SDK Trigger Commands");
                Require(bool(update.DeclareTrigger({505, producer.Value(), release,
                    {{target.Value(), TriggerTargetPolicy::ObserveTerminal}}, 1})), "SDK typed Trigger");
                Require(bool(update.Commit()), "SDK Trigger commit");
                auto unchanged = host->BeginUpdate();
                Require(bool(unchanged.Commit()), "SDK unchanged update must retain Trigger declarations");
            }
            return;
        }
        auto first = First.BeginUpdate();
        const auto before = CheckPoint::Named("scoped-before");
        const auto after = CheckPoint::Named("scoped-after");
        if (mode == 27) {
            Require(bool(first.DeclareCheckPoint({before, {}, {}})), "SDK named first point");
            const std::array previous{before};
            Require(bool(first.DeclareCheckPoint({after, {}, previous})), "SDK named second point relation");
        }
        auto a = first.Bind<ScopedPlanCommand>({"scoped-first", ExecutionAffinity::AnyWorker,
            mode == 27 ? std::vector<CheckPoint>{after} : std::vector<CheckPoint>{},
            mode == 27 ? std::vector<CheckPoint>{before} : std::vector<CheckPoint>{}});
        Require(bool(a), "SDK first command");
        if (WithExports) Require(bool(first.Export(12345, a.Value())), "SDK first export");
        Require(bool(first.Commit()), "SDK first commit");
        if (WithExports) {
            auto root = BeginUpdate();
            auto r = root.Bind<ScopedPlanCommand>({"scoped-root", ExecutionAffinity::AnyWorker, {}, {}});
            Require(bool(r) && bool(root.Export(12345, r.Value())) && bool(root.Commit()), "SDK root export");
            auto second = Second.BeginUpdate();
            auto b = second.Bind<ScopedPlanCommand>({"scoped-second", ExecutionAffinity::AnyWorker, {}, {}});
            Require(bool(b) && bool(second.Export(12345, b.Value())) && bool(second.Commit()), "SDK second export");
        }
    }
    Result<void> TranslateLocal(HostBuildContext& context, Builder& output) const override {
        auto local = SystemHost::TranslateLocal(context, output);
        if (!local || !WithExports) return local;
        return output.DependsOn(Second.Id(), 12345, First.Id(), 12345);
    }
};

void CheckScopedPackage(const RuntimePlanSnapshot& snapshot, unsigned mode) {
    if (mode >= 34) {
        auto partitions = RuntimePlanPartitioner::Build(snapshot);
        Require(bool(partitions), partitions ? "Trigger partitions" : partitions.GetError().Code());
        Executor executor;
        std::size_t count = 0;
        for (const auto& partition : partitions.Value()) {
            auto compiled = executor.Compile(partition);
            Require(bool(compiled), compiled ? "Trigger compiled" : compiled.GetError().Code());
            if (partition.AsyncTriggers.empty()) continue;
            const auto* runtime = compiled.Value()->AsyncState();
            Require(runtime, "Public Trigger did not reach original runtime");
            const auto diagnostic = runtime->Snapshot();
            for (const auto& trigger : diagnostic.Triggers) {
                const auto found = std::find_if(partition.AsyncTriggers.begin(), partition.AsyncTriggers.end(),
                    [&](const auto& binding) { return binding.SourceHost == trigger.SourceHost && binding.Trigger == trigger.Trigger; });
                Require(found != partition.AsyncTriggers.end() && trigger.PlanGeneration == snapshot.Generation(),
                    "Trigger runtime lost declaration scope or candidate generation");
                ++count;
            }
        }
        Require(count == 2, "Scoped same-number Triggers were merged or dropped");
        return;
    }
    std::size_t commands = 0, exports = 0, edges = 0;
    for (const auto& unit : snapshot.Units()) {
        const auto& package = unit->Commands();
        if (package.Nodes.empty()) {
            Require(package.Exports.empty() && package.Edges.empty(), "Empty unit retained scoped work");
            continue;
        }
        auto diagnostic = CaptureSchedulerPlanUnitDiagnostic(*unit, true);
        if (mode == 27 || mode == 28 || mode == 32) {
            Executor executor;
            auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject);
            Require(mode == 32 ? (!compiled && compiled.GetError().Code() == "scheduler.command_cycle") : bool(compiled), compiled ? "Point cycle was accepted" :
                "Point static compile: " + std::string(compiled.GetError().Code()));
            Require(package.CheckPoints.size() == 2 && package.Placements.size() == 1,
                "Public CheckPoint graph was dropped");
            const auto& placement = package.Placements.front();
            Require(placement.Before.size() == 1 && placement.After.size() == 1 &&
                placement.Boundary.Entries.front() == package.Nodes.front().Id,
                "Public Command placement identity was lost");
            const auto pointExists = [&](ScopedCheckPoint ref) {
                return std::any_of(package.CheckPoints.begin(), package.CheckPoints.end(),
                    [&](const auto& point) { return point.Point == ref; });
            };
            Require(pointExists(placement.Before.front()) && pointExists(placement.After.front()),
                "Point and Command references used different source mappings");
            if (mode >= 28) Require(package.CheckPoints[0].Point.Point == package.CheckPoints[1].Point.Point &&
                package.CheckPoints[0].Point.Host != package.CheckPoints[1].Point.Host,
                "Same point ID in distinct source Hosts must remain isolated");
        }
        Require(bool(diagnostic) && diagnostic.Value().SourceHosts == package.Hosts,
            "Detailed plan diagnostics lost the source Host mapping");
        auto summary = CaptureSchedulerPlanUnitDiagnostic(*unit, false);
        Require(bool(summary) && summary.Value().SourceHosts.empty(), "Summary diagnostics copied detailed source tables");
        CommandPackageBuilder<SchedulerCommand> lookup(package.SourceHost, package.SourceRevision);
        for (const auto& exported : package.Exports) {
            Require(bool(lookup.ExportFrom(exported.SourceHost, exported.Port, exported.Name, exported.Boundary)),
                "Scoped exports collided in the final package");
            const auto* found = lookup.FindExport(exported.SourceHost, exported.Port);
            Require(found && found->Boundary.Entries == exported.Boundary.Entries, "Scoped export lookup changed target");
            Require(exported.Boundary.Entries.size() == 1 &&
                exported.Boundary.Entries[0].Origin.Host == exported.SourceHost,
                "Final export and Command lost their shared source Host mapping");
            ++exports;
        }
        for (const auto& node : package.Nodes) {
            ++commands;
            const auto source = std::find_if(package.Hosts.begin(), package.Hosts.end(),
                [&](const auto& host) { return host.Host == node.Id.Origin.Host; });
            Require(source != package.Hosts.end() && source->Parent &&
                source->Name.find("[source Host ") != std::string::npos,
                "Final Command cannot be associated with its original source Host");
            Require(std::any_of(package.Hosts.begin(), package.Hosts.end(),
                [&](const auto& host) { return host.Host == source->Parent; }), "Source Host ancestry was dropped");
            const auto expected = mode == 20 || mode == 24 ? ExecutionAffinity::SchedulerThread : ExecutionAffinity::AnyWorker;
            Require(node.Command.Affinity == expected, "Final Command affinity differs from owning Host OR Spec, mode=" + std::to_string(mode));
        }
        if (mode == 22 || mode == 26) {
            Require(!lookup.FindExport(0, 12345) && !lookup.FindExport(package.SourceHost, 12345),
                "Export lookup fell back to a global Port or carrier Host");
            Require(package.Nodes.size() == 3 && package.Exports.size() == 3 &&
                package.Exports[0].SourceHost != package.Exports[1].SourceHost,
                "Root and two child exports were not independently retained");
            for (const auto& edge : package.Edges) {
                const auto first = std::find_if(package.Nodes.begin(), package.Nodes.end(), [](const auto& n) { return n.Command.Name == "scoped-first"; });
                const auto second = std::find_if(package.Nodes.begin(), package.Nodes.end(), [](const auto& n) { return n.Command.Name == "scoped-second"; });
                Require(first != package.Nodes.end() && second != package.Nodes.end() &&
                    edge.Dependency == first->Id && edge.Command == second->Id, "Cross-child dependency changed direction or identity");
                ++edges;
            }
        }
    }
    Require(commands == ((mode == 22 || mode == 26) ? 3u : 1u), "Scoped final Command count");
    if (mode == 22 || mode == 26) Require(exports == 3 && edges == 1, "Scoped final export/dependency count");
}

void TestPublicPlanAdmission(const std::filesystem::path& fixture, int selected = -1) {
    for (unsigned mode = selected < 0 ? 0u : unsigned(selected); mode != (selected < 0 ? 20u : unsigned(selected + 1)); ++mode) {
        const bool sdk = (mode >= 24 && mode <= 27) || mode == 44;
        const bool locationPreflight = mode == 45 || mode == 46;
        const bool control = mode >= 7 && mode <= 10;
        const bool noPlan = mode == 8 || mode == 10;
        const bool emptyPlan = mode == 6 || mode == 7 || mode == 9;
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-public-plan-" + serial));
        const auto binary = directory.Path / fixture.filename();
        CopyModule(fixture, binary);
        const auto manifest = directory.Path / "module.json";
        const auto trace = directory.Path / "plan.trace";
        struct EnvironmentOwner {
            ~EnvironmentOwner() {
                unsetenv("TYE_TEST_PLAN_LIFETIME_TRACE"); unsetenv("TYE_TEST_PLAN_SNAPSHOT_FAIL");
                unsetenv("TYE_TEST_PLAN_SNAPSHOT_INVALID");
                unsetenv("TYE_TEST_PLAN_EMPTY");
                unsetenv("TYE_TEST_PLAN_CONTROL"); unsetenv("TYE_TEST_PLAN_NONE");
                unsetenv("TYE_TEST_PLAN_TREE");
                unsetenv("TYE_TEST_PLAN_POINTS");
                unsetenv("TYE_TEST_LOCATION_PREFLIGHT");
            }
        } environment;
        if (control) Require(setenv("TYE_TEST_PLAN_CONTROL", "1", 1) == 0, "Control setup");
        if (noPlan) Require(setenv("TYE_TEST_PLAN_NONE", "1", 1) == 0, "RoleNone setup");
        if (locationPreflight) Require(setenv("TYE_TEST_LOCATION_PREFLIGHT", "1", 1) == 0, "Location author setup");
        WriteAbi13CManifest(manifest, binary.filename().string(), false, true);
        if (mode == 46) {
            auto parsed = service::LoadModuleManifest(manifest); Require(bool(parsed), "Location Manifest authoring failed");
            auto changed = test::CopyManifestInput(parsed.Value());
            ++changed.Location->Source->MinGenerationPlanBytes;
            changed.Location->DeclarationFingerprint = changed.Location->Fingerprint();
            { std::ofstream out(manifest); out << abi::WriteModuleManifestV10(changed); }
            Require(bool(service::LoadModuleManifest(manifest)), "Recomputed Manifest is not independently valid");
        }
        Require(setenv("TYE_TEST_PLAN_LIFETIME_TRACE", trace.c_str(), 1) == 0, "Plan trace setup");
        if (mode == 4) Require(setenv("TYE_TEST_PLAN_SNAPSHOT_FAIL", "1", 1) == 0, "Snapshot failure setup");
        if (mode == 5) Require(setenv("TYE_TEST_PLAN_SNAPSHOT_INVALID", "1", 1) == 0, "Snapshot rejection setup");
        if (emptyPlan) Require(setenv("TYE_TEST_PLAN_EMPTY", "1", 1) == 0, "Empty Plan setup");
        if (mode >= 28 && !locationPreflight) Require(setenv("TYE_TEST_PLAN_POINTS", std::to_string(mode).c_str(), 1) == 0, "Point setup");
        if (mode >= 11 && mode <= 23) {
            const char* shapes[] = {"chain", "cycle", "missing", "duplicate", "roots",
                "noroot", "self", "shared", "command", "child-affinity", "root-affinity", "exports", "duplicate-export"};
            Require(setenv("TYE_TEST_PLAN_TREE", shapes[mode - 11], 1) == 0, "Plan tree setup");
        }
        const auto readTrace = [&] {
            std::ifstream in(trace); return std::string(std::istreambuf_iterator<char>(in), {});
        };
        auto config = BudgetLedgerConfig::Defaults();
        if (mode == 1) config.ModuleProtocolRecords = 1;
        if (mode == 2) config.PlanSourceRecords = 1;
        if (mode == 33) config.PlanSourceRecords = 6;
        auto made = BudgetLedger::Create(config); Require(bool(made), "Public Plan budget config");
        std::shared_ptr<BudgetLedger> budget = std::move(made).Value();
        EventLog events;
        {
            ResourceManager resources(events, budget.get());
            ModuleManager modules(events, mode ? budget.get() : nullptr, TestHostInterfaceSupport());
            if (locationPreflight)
                Require(bool(modules.BindSourceBudgetOwner(budget)), "Location Source ledger owner");
            modules.BindResourceManager(resources);
            const auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = directory.Path / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
            if (locationPreflight) {
                if (mode == 45) {
                    Require(bool(loaded), loaded ? "Location definition" : loaded.GetError().Code());
                    {
                        auto definition = modules.AcquireDefinition(loaded.Value());
                        Require(bool(definition) && definition.Value().SourcePreparation() &&
                            &definition.Value().Descriptor() == &definition.Value().SourcePreparation()->Descriptor(),
                            "Location definition lost its original Source proof");
                    }
                    Require(readTrace() == "L", "Location admission called object or Source lifecycle");
                    Require(bool(modules.ShutdownModuleAtEpochBoundary(loaded.Value())), "Location definition retirement");
                } else {
                    Require(!loaded && loaded.GetError().Code() == "runtime_module.location_manifest_mismatch",
                        loaded ? "Mismatched Location Load escaped refusal" : loaded.GetError().Code().data());
                }
                if (mode != 45) Require(readTrace() == "L", "Location preflight called object or Source lifecycle");
            } else if (mode <= 1) {
                Require(!loaded && loaded.GetError().Code() == (mode ? "module.protocol_directory_capacity" :
                    "module.protocol_budget_required"), "Public loader did not reject missing budget/directory capacity");
                Require(readTrace() == (mode ? "L" : ""), "Budget refusal crossed the wrong Load boundary");
            } else {
                Require(bool(loaded), loaded ? "loaded" : loaded.GetError().Message());
                {
                    auto definition = modules.AcquireDefinition(loaded.Value()); Require(bool(definition), "Plan definition");
                    const auto state = control ? definition.Value().Descriptor().Controls.front().Plan.Budget :
                        definition.Value().Descriptor().Systems.front().Plan.Budget;
                    std::unique_ptr<SdkScopedPlan> sdkPlan;
                    auto descriptor = definition.Value().Descriptor();
                    if (sdk) {
                        sdkPlan = std::make_unique<SdkScopedPlan>(definition.Value().Owner(), mode);
                        auto& protocol = descriptor.Systems.front().Plan.Protocol;
                        protocol.Header.Context = sdkPlan.get();
                        protocol.GetSource = [](void* context, std::uint32_t, std::uint64_t, void*,
                            const TyeAbiHostExtensionRequest* request, void* output, std::uint32_t capacity,
                            TyeAbiModuleError* error) -> std::uint32_t {
                            if (!TyeValidatePlanSourceRequestV1(request, output, capacity)) return 0;
                            auto& source = *static_cast<SdkScopedPlan*>(context);
                            return source.Bridge.Export(source, *static_cast<TyeObjectPlanSourceV1*>(output), error);
                        };
                    }
                    Require(state && state->Ledger == budget.get(), "Loaded source lost the original Host ledger");
                    Require(mode >= 34 && mode != 43 ? definition.Value().Descriptor().AsyncPresent : (!definition.Value().Descriptor().AsyncPresent &&
                        !definition.Value().Descriptor().Async.Grant.GrantedFeatures &&
                        !definition.Value().Descriptor().Async.WorkBudgetBytes),
                        "Pure synchronous Plan fabricated Async admission");
                    std::shared_ptr<const RuntimePlanSnapshot> retainedPlan;
                    {
                        WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
                        Require(bool(worlds.BindHostAccessRegistry(800 + mode, budget)), "Plan Access Host");
                        auto world = worlds.CreateWorld("plan-admission", ValidationMode::Safe);
                        Require(bool(world), "Plan World");
                        if (mode == 9 || mode == 10) {
                            auto attached = worlds.AttachLocalControl(world.Value(), {
                                definition.Value().Owner(), definition.Value().ResourceHost(),
                                definition.Value().Descriptor().Controls.front(), definition.Value().CodeLifetime()});
                            Require(bool(attached), attached ? "attached" : attached.GetError().Message());
                            Require(readTrace() == (noPlan ? "LCB" : "LCBGSR"),
                                "Direct Control attachment skipped Bind or queried RoleNone");
                            if (emptyPlan) {
                                auto built = worlds.BuildRuntimePlanSnapshot();
                                Require(bool(built), built ? "direct Plan" : built.GetError().Message());
                                retainedPlan = std::move(built).Value();
                            } else Require(!state->Bytes && !state->Records, "RoleNone charged Plan storage");
                        } else {
                        auto candidate = worlds.PrepareInstall(world.Value(), definition.Value().Owner(),
                            definition.Value().ResourceHost(), descriptor, definition.Value().CodeLifetime());
                        if (mode >= 20) {
                            if (mode == 23 || (mode >= 29 && mode <= 31) || mode == 33 || mode == 38 || mode == 39 || mode == 43) {
                                const auto code = mode == 23 ? "system_host.duplicate_command_export" :
                                    mode == 29 ? "module.plan_point_duplicate" : mode == 33 ? "module.plan_capacity" :
                                    mode == 38 ? "module.plan_trigger_producer_missing" : mode == 39 ? "module.plan_trigger_target_invalid" :
                                    mode == 43 ? "module.plan_trigger_ungranted" : "module.plan_point_missing";
                                Require(!candidate && candidate.GetError().Code() == code &&
                                    state->Bytes == 0 && state->Records == 0, "Invalid source graph did not reject and refund at its expected boundary");
                            } else if (mode == 35 || mode == 36 || mode == 37 || mode == 40 || mode == 42) {
                                Require(bool(candidate), candidate ? "Trigger candidate" : candidate.GetError().Code());
                                auto built = worlds.BuildCandidatePlan(candidate.Value());
                                const auto code = mode == 35 || mode == 42 ? "system_host.duplicate_trigger" :
                                    mode == 40 ? "scheduler.plan_async_composite_trigger_unsupported" : "system_host.ambiguous_trigger_producer";
                                Require(!built && built.GetError().Code() == code, built ? "Ambiguous Trigger graph was admitted" : built.GetError().Code());
                            } else {
                                Require(bool(candidate), candidate ? "scoped candidate" : std::string(candidate.GetError().Code()) + ": " + std::string(candidate.GetError().Message()));
                                auto built = worlds.BuildCandidatePlan(candidate.Value());
                                Require(bool(built), built ? "scoped build" : std::string(built.GetError().Code()) + ": " + std::string(built.GetError().Message()));
                                CheckScopedPackage(*built.Value(), mode);
                                auto otherWorld = worlds.CreateWorld("scoped-plan-other-object", ValidationMode::Safe);
                                Require(bool(otherWorld), "Second scoped World");
                                auto other = worlds.PrepareInstall(otherWorld.Value(), definition.Value().Owner(),
                                    definition.Value().ResourceHost(), descriptor, definition.Value().CodeLifetime());
                                Require(bool(other), other ? "second scoped candidate" : other.GetError().Message());
                                auto otherBuilt = worlds.BuildCandidatePlan(other.Value());
                                Require(bool(otherBuilt), otherBuilt ? "second scoped build" : otherBuilt.GetError().Message());
                                CheckScopedPackage(*otherBuilt.Value(), mode);
                                for (const auto& a : built.Value()->Units()) for (const auto& b : otherBuilt.Value()->Units())
                                    for (const auto& left : a->Commands().Nodes) for (const auto& right : b->Commands().Nodes)
                                        Require(left.Id.Origin.Host != right.Id.Origin.Host,
                                            "Two objects with the same source-local Host IDs collided");
                            }
                        } else
                        if (mode == 8) {
                            Require(bool(candidate) && !state->Bytes && !state->Records,
                                "RoleNone Control created a Plan or failed its lifecycle");
                            Require(readTrace() == "LCB", "RoleNone invoked GetSource/Snapshot or skipped Bind");
                        } else if (mode == 3 || emptyPlan || mode == 11 || mode == 18) {
                            Require(bool(candidate) && state->Bytes != 0 && state->Records == (emptyPlan ? 1u : mode >= 11 ? 4u : 2u),
                                "Public GetSource did not admit its actual snapshot");
                            Require(readTrace() == (mode == 7 ? "LCGSRB" : "LCBGSR"), "Successful source trace mode=" +
                                std::to_string(mode) + ": " + readTrace());
                            if (mode == 6 || mode == 7) {
                                auto built = worlds.BuildCandidatePlan(candidate.Value());
                                Require(bool(built), built ? "empty Plan" : built.GetError().Message());
                                retainedPlan = std::move(built).Value();
                            }
                        } else {
                            Require(!candidate && state->Bytes == 0 && state->Records == 0,
                                "Failed public source retained generation budget");
                            if (mode >= 12) Require(candidate.GetError().Code() == (mode <= 13 || mode == 17 ?
                                "module.plan_host_parent_invalid" : mode == 14 ? "module.plan_host_duplicate" :
                                mode == 15 ? "module.plan_host_root_duplicate" : mode == 16 ?
                                "module.plan_host_root_missing" : "module.c_system_command_invalid"),
                                "Plan tree rejected at an unrelated boundary");
                            Require(readTrace() == (mode == 4 ? "LCBGSD" : "LCBGSRD"),
                                "Source cleanup mode=" + std::to_string(mode) + " trace=" + readTrace() +
                                " error=" + std::string(candidate.GetError().Code()) + ": " + std::string(candidate.GetError().Message()));
                        }
                        }
                    }
                    if (emptyPlan) {
                        Require(state->Bytes != 0 && state->Records == 1,
                            "Empty compiled source lost its budget owner with the World");
                        retainedPlan.reset();
                    }
                    Require(state->Bytes == 0 && state->Records == 0, "Source destruction did not refund Plan accounting");
                }
                Require(bool(modules.ShutdownModuleAtEpochBoundary(loaded.Value())), "Public Plan module retirement");
                const auto expectedTrace = mode >= 20 && mode != 23 && !(mode >= 29 && mode <= 31) && mode != 33 &&
                    (mode < 34 || mode == 34 || mode == 41 || mode == 44) ?
                    (sdk ? "LCBCBDD" : "LCBGSRCBGSRDD") :
                    (noPlan ? "LCBD" : mode == 7 ? "LCGSRBD" : mode == 4 ? "LCBGSD" : "LCBGSRD");
                Require(readTrace() == expectedTrace, "Public Plan owner trace: " + readTrace());
            }
        }
        const auto released = budget->Snapshot();
        Require(released.Global.ChargedBytes == 0 && released.Global.ReservedBytes == 0,
            "Public loader/source failure or retirement retained Host budget");
    }
}

std::size_t CountRegularFiles(const std::filesystem::path& root);

void TestReloadCancellationKeepsOriginalAdmissionOwner(
    const std::filesystem::path& first, const std::filesystem::path& other) {
    bool preserved = true;
    for (unsigned mode = 0; mode != 3; ++mode) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-cancel-admission-" + serial));
        const auto aRoot = directory.Path / "a";
        const auto bRoot = directory.Path / "b";
        std::filesystem::create_directories(aRoot);
        std::filesystem::create_directories(bRoot);
        CopyModule(first, aRoot / first.filename());
        CopyModule(other, bRoot / other.filename());
        WriteManifest(aRoot / "module.json", first.filename().string());
        WriteManifest(bRoot / "module.json", other.filename().string(), "test.runtime.fixture.other");
        EventLog events;
        ResourceManager resources(events, test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        const auto load = [&](const std::filesystem::path& root) {
            return modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
                .ManifestPath = root / "module.json"});
        };
        auto a = load(aRoot); auto b = load(bRoot);
        Require(a && b, "Could not load independent admission fixtures.");
        auto left = modules.PrepareReload(a.Value()); auto right = modules.PrepareReload(b.Value());
        Require(left && right && modules.PreflightReload(left.Value()), "Could not claim the first reload admission gate.");
        const auto observeClosed = [&](ModuleHandle module) {
            auto probe = modules.AcquireGeneration(module);
            const bool closed = !probe && probe.GetError().Code() == "module.generation_draining";
            if (!closed) std::cerr << "reload cancel opened another admission owner, mode=" << mode << '\n';
            preserved &= closed;
        };
        if (mode != 2) {
            if (mode == 0) modules.CancelReload(right.Value());
            else {
                std::thread foreign([candidate = std::move(right).Value()]() mutable {});
                foreign.join();
                modules.DrainCommittedRetirements();
            }
            observeClosed(b.Value());
            modules.CancelReload(left.Value());
        } else {
            auto callbackPin = left.Value().CodeLifetime();
            modules.CancelReload(left.Value());
            Require(static_cast<bool>(modules.PreflightReload(right.Value())), "Could not hand admission to the next reload.");
            modules.DrainCommittedRetirements();
            observeClosed(a.Value());
            callbackPin.reset();
            modules.DrainCommittedRetirements();
            observeClosed(a.Value());
            modules.CancelReload(right.Value());
        }
        modules.DrainCommittedRetirements();
        {
            auto recovered = modules.AcquireGeneration(a.Value());
            Require(static_cast<bool>(recovered), "Cancellation did not return its own admission gate.");
        }
        Require(static_cast<bool>(modules.ShutdownAtEpochBoundary()), "Admission cancellation did not return its generations.");
    }
    Require(preserved, "A cancelled reload released another candidate's publication admission gate.");
}

void TestReloadUnloadAdmissionHandoff(
    const std::filesystem::path& first, const std::filesystem::path& other) {
    bool preserved = true;
    for (unsigned mode = 0; mode != 5; ++mode) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-cross-kind-admission-" + serial));
        const auto aRoot = directory.Path / "a";
        const auto bRoot = directory.Path / "b";
        std::filesystem::create_directories(aRoot);
        std::filesystem::create_directories(bRoot);
        CopyModule(first, aRoot / first.filename());
        CopyModule(other, bRoot / other.filename());
        WriteManifest(aRoot / "module.json", first.filename().string());
        WriteManifest(bRoot / "module.json", other.filename().string(), "test.runtime.fixture.other");
        EventLog events;
        ResourceManager resources(events, test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        const auto load = [&](const std::filesystem::path& root) {
            return modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
                .ManifestPath = root / "module.json"});
        };
        auto a = load(aRoot); auto b = load(bRoot);
        Require(a && b, "Could not load cross-kind admission fixtures.");
        const auto observeClosed = [&](ModuleHandle handle) {
            auto generation = modules.AcquireGeneration(handle);
            auto module = modules.Acquire(handle);
            const bool closed = !generation && generation.GetError().Code() == "module.generation_draining" &&
                !module && module.GetError().Code() == "module.generation_draining";
            if (!closed) std::cerr << "cross-kind unload opened another admission owner, mode=" << mode << '\n';
            preserved &= closed;
        };
        if (mode < 2) {
            auto reload = modules.PrepareReload(a.Value());
            Require(reload && modules.PreflightReload(reload.Value()), "Could not preflight the cross-kind reload.");
            auto unload = modules.PrepareUnload(b.Value());
            preserved &= !unload && unload.GetError().Code() == "module.publication_gate_busy";
            if (unload) modules.CancelUnload(unload.Value());
            observeClosed(b.Value());
            if (mode == 0) modules.CancelReload(reload.Value());
            else Require(modules.CommitReload(reload.Value()), "Could not commit the cross-kind reload.");
            modules.DrainCommittedRetirements();
            Require(static_cast<bool>(modules.AcquireGeneration(b.Value())), "Reload did not restore cross-kind admission.");
            auto successor = modules.PrepareUnload(b.Value());
            Require(static_cast<bool>(successor), "Could not hand reload admission to an unload.");
            modules.CancelReload(reload.Value());
            modules.DrainCommittedRetirements();
            observeClosed(a.Value());
            modules.CancelUnload(successor.Value());
        } else if (mode < 4) {
            auto unload = modules.PrepareUnload(a.Value());
            Require(static_cast<bool>(unload), "Could not claim the unload admission gate.");
            auto rejected = modules.PrepareUnload(b.Value());
            preserved &= !rejected && rejected.GetError().Code() == "module.publication_gate_busy";
            if (rejected) modules.CancelUnload(rejected.Value());
            observeClosed(b.Value());
            if (mode == 2) modules.CancelUnload(unload.Value());
            else Require(modules.CommitUnloadAtEpochBoundary(unload.Value()), "Could not commit the admission-owner unload.");
            modules.DrainCommittedRetirements();
            Require(static_cast<bool>(modules.AcquireGeneration(b.Value())), "Unload did not restore admission.");
            if (mode == 3) {
                a = load(aRoot);
                Require(static_cast<bool>(a), "Could not reload the retired admission observer.");
            }
            auto successor = modules.PrepareReload(b.Value());
            Require(successor && modules.PreflightReload(successor.Value()), "Could not hand unload admission to a reload.");
            modules.CancelUnload(unload.Value());
            Require(!modules.CommitUnloadAtEpochBoundary(unload.Value()), "A completed unload committed twice.");
            modules.RetireUnload(unload.Value());
            modules.DrainCommittedRetirements();
            observeClosed(a.Value());
            modules.CancelReload(successor.Value());
        } else {
            {
                auto lease = modules.AcquireGeneration(a.Value());
                Require(static_cast<bool>(lease), "Could not retain the unload refusal lease.");
                auto refused = modules.PrepareUnload(a.Value());
                Require(!refused && refused.GetError().Code() == "module.generation_busy",
                    "Unload must return its acquired admission when an external generation lease remains.");
                Require(static_cast<bool>(modules.AcquireGeneration(b.Value())), "Refused unload did not return its own gate.");
            }
            auto successor = modules.PrepareReload(b.Value());
            Require(successor && modules.PreflightReload(successor.Value()), "Could not reuse refused unload admission.");
            modules.DrainCommittedRetirements();
            observeClosed(a.Value());
            modules.CancelReload(successor.Value());
        }
        modules.DrainCommittedRetirements();
        Require(static_cast<bool>(modules.AcquireGeneration(b.Value())), "Cross-kind owner did not return admission.");
        Require(static_cast<bool>(modules.ShutdownAtEpochBoundary()), "Cross-kind admission did not return its generations.");
    }
    Require(preserved, "A cross-kind unload released another publication admission gate.");
}

void TestIndependentRetirementProgress(
    const std::filesystem::path& first,
    const std::filesystem::path& second,
    const std::filesystem::path& other) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-independent-retirement-" + serial));
    const auto firstRoot = directory.Path / "first";
    const auto otherRoot = directory.Path / "other";
    const auto firstShadow = firstRoot / "shadow";
    const auto otherShadow = otherRoot / "shadow";
    std::filesystem::create_directories(firstRoot);
    std::filesystem::create_directories(otherRoot);
    const auto firstSource = firstRoot / first.filename();
    const auto otherSource = otherRoot / other.filename();
    CopyModule(first, firstSource);
    CopyModule(other, otherSource);
    WriteManifest(firstRoot / "module.json", firstSource.filename().string());
    WriteManifest(
        otherRoot / "module.json",
        otherSource.filename().string(),
        "test.runtime.fixture.other");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    const auto load = [&](const std::filesystem::path& manifest,
                          const std::filesystem::path& shadow) {
        return modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
    };
    auto firstModule = load(firstRoot / "module.json", firstShadow);
    auto otherModule = load(otherRoot / "module.json", otherShadow);
    Require(firstModule && otherModule,
            "Could not load independent retirement fixtures.");

    auto retainedDefinition = modules.AcquireDefinition(firstModule.Value());
    {
        auto another = modules.AcquireDefinition(firstModule.Value());
        Require(retainedDefinition && another &&
            &retainedDefinition.Value().Descriptor() == &another.Value().Descriptor(),
            "Definition leases duplicated budgeted immutable metadata storage.");
    }
    CopyModule(second, firstSource);
    auto reload = modules.PrepareReload(firstModule.Value());
    Require(retainedDefinition && reload &&
                modules.PreflightReload(reload.Value()) &&
                modules.CommitReload(reload.Value()),
            "Could not commit the blocked retirement fixture.");
    {
        auto currentDefinition = modules.AcquireDefinition(firstModule.Value());
        Require(currentDefinition && currentDefinition.Value().Descriptor().Id == "test.runtime.fixture" &&
            &currentDefinition.Value().Descriptor() == &reload.Value().Descriptor() &&
            currentDefinition.Value().Descriptor().Async.DeclarationHash != 0 &&
            retainedDefinition.Value().Descriptor().Id == "test.runtime.fixture",
            "Publication moved out the immutable resident or old generation metadata.");
    }
    auto unload = modules.PrepareUnload(otherModule.Value());
    Require(unload && modules.CommitUnloadAtEpochBoundary(unload.Value()),
            "Could not commit the independent unload fixture.");

    modules.DrainCommittedRetirements();
    Require(modules.IsLoaded(firstModule.Value()) &&
                CountRegularFiles(firstShadow) == 2 &&
                !modules.IsLoaded(otherModule.Value()) &&
                CountRegularFiles(otherShadow) == 0,
            "A busy generation retirement blocked an unrelated physical unload.");

    retainedDefinition = decltype(retainedDefinition)::Failure(
        "released", "released");
    modules.DrainCommittedRetirements();
    Require(CountRegularFiles(firstShadow) == 1 &&
                reload.Value().State() == ModuleChangeState::Retired,
            "The blocked generation did not retire after its final reference drained.");
    const auto retiredEvents = events.Count("module.generation_retired");
    Require(modules.RetireReload(reload.Value()) &&
                !modules.RetireReload(reload.Value()) &&
                reload.Value().State() == ModuleChangeState::Retired &&
                events.Count("module.generation_retired") == retiredEvents,
            "A public reload candidate could not acknowledge an orphan-drained retirement exactly once.");
}

void TestCancelledRetirementProgress(
    const std::filesystem::path& stateful,
    const std::filesystem::path& independent) {
    // Exercise both insertion orders: progress must not depend on the private
    // candidate container's iteration order.
    const auto runCase = [&](bool slowFirst) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-cancelled-retirement-" + serial));
        const auto slowRoot = directory.Path / "slow";
        const auto readyRoot = directory.Path / "ready";
        std::filesystem::create_directories(slowRoot);
        std::filesystem::create_directories(readyRoot);
        CopyModule(stateful, slowRoot / stateful.filename());
        CopyModule(independent, readyRoot / independent.filename());
        WriteManifest(slowRoot / "module.json", stateful.filename().string(), "test.runtime.fixture.state");
        WriteManifest(readyRoot / "module.json", independent.filename().string());
        EventLog events;
        ResourceManager resources(events, test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        const auto load = [&](const std::filesystem::path& root) {
            return modules.LoadDefinitions(ModuleLoadRequest{
                .ShadowDirectory = root / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId,
                .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
                .WatchSource = false, .ManifestPath = root / "module.json"});
        };
        auto slowModule = load(slowRoot);
        auto readyModule = load(readyRoot);
        Require(slowModule && readyModule, "Could not load cancelled retirement fixtures.");
        auto first = modules.PrepareReload(slowFirst ? slowModule.Value() : readyModule.Value());
        auto second = modules.PrepareReload(slowFirst ? readyModule.Value() : slowModule.Value());
        auto& slow = slowFirst ? first : second;
        auto& ready = slowFirst ? second : first;
        Require(slow && ready && modules.PreflightReload(slow.Value()),
            "Could not prepare ordered cancellation fixtures.");
        // Keep the ready candidate pending until both have been cancelled, so the
        // real lifecycle pump must pass an in-flight migration to clean it.
        auto readyPin = ready.Value().CodeLifetime();
        const auto trace = directory.Path / "capture.trace";
        const auto release = directory.Path / "capture.release";
        Require(::setenv("TYE_TEST_MODULE_STATE_TRACE", trace.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_MODULE_STATE_RELEASE_FILE", release.c_str(), 1) == 0,
            "Could not configure the bounded capture barrier.");
        std::atomic<bool> returned{false};
        auto result = Result<std::size_t>::Failure("test.pending", "pending");
        std::jthread migration([&] {
            result = modules.MigratePreparedState(slow.Value(), 64);
            returned.store(true, std::memory_order_release);
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        bool entered = false;
        do {
            std::ifstream stream(trace);
            entered = stream.get() == 'C';
            if (!entered) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (!entered && std::chrono::steady_clock::now() < deadline);
        const bool held = entered && !returned.load(std::memory_order_acquire);
        modules.CancelReload(slow.Value());
        modules.CancelReload(ready.Value());
        readyPin.reset();
        modules.DrainCommittedRetirements();
        const auto readyShadows = CountRegularFiles(readyRoot / "shadow");
        const auto slowShadows = CountRegularFiles(slowRoot / "shadow");
        const bool remainedInFlight = !returned.load(std::memory_order_acquire);
        auto refusedUnload = modules.PrepareUnload(readyModule.Value());
        const bool unloadRefused = !refusedUnload && refusedUnload.GetError().Code() == "module.publication_gate_busy";
        if (refusedUnload) modules.CancelUnload(refusedUnload.Value());
        const bool otherCaptureAdmissionClosed = [&] {
            auto generation = modules.AcquireGeneration(readyModule.Value());
            auto module = modules.Acquire(readyModule.Value());
            return !generation && generation.GetError().Code() == "module.generation_draining" &&
                !module && module.GetError().Code() == "module.generation_draining";
        }();
        const bool captureAdmissionClosed = [&] {
            auto lease = modules.AcquireGeneration(slowModule.Value());
            return !lease && lease.GetError().Code() == "module.generation_draining";
        }();
        std::ofstream(release).put('1');
        migration.join();
        const bool environmentCleared = ::unsetenv("TYE_TEST_MODULE_STATE_TRACE") == 0 &&
            ::unsetenv("TYE_TEST_MODULE_STATE_RELEASE_FILE") == 0;
        modules.DrainCommittedRetirements();
        Require(held && remainedInFlight && readyShadows == 1 && slowShadows == 2,
            "An in-flight cancelled migration blocked an unrelated ready cancellation (ready shadows=" +
                std::to_string(readyShadows) + ", slow shadows=" + std::to_string(slowShadows) +
                ", slow prepared first=" + std::to_string(slowFirst) + ").");
        Require(environmentCleared && !result && result.GetError().Code() == "module.instance_state_migration_superseded" &&
            CountRegularFiles(slowRoot / "shadow") == 1 && CountRegularFiles(readyRoot / "shadow") == 1,
            "Cancelled migrations must retain code until callback return and then retire exactly once.");
        Require(captureAdmissionClosed,
            "Cancellation reopened module-instance admission before its original capture returned.");
        Require(unloadRefused && otherCaptureAdmissionClosed,
            "A refused unload reopened admission while another module's cancelled capture was still running.");
        Require(static_cast<bool>(modules.AcquireGeneration(slowModule.Value())),
            "The completed cancelled capture did not return its admission gate.");
        Require(static_cast<bool>(modules.Acquire(readyModule.Value())),
            "The completed cancelled capture did not restore independent module admission.");
    };
    runCase(true);
    runCase(false);
}

std::size_t CountRegularFiles(const std::filesystem::path& root) {
    std::error_code error;
    if (!std::filesystem::exists(root, error) || error) return 0;
    std::size_t count = 0;
    for (std::filesystem::recursive_directory_iterator iterator(root, error),
         end;
         !error && iterator != end;
         iterator.increment(error)) {
        if (iterator->is_regular_file(error) && !error) ++count;
    }
    Require(!error, "Could not inspect the module shadow directory.");
    return count;
}

void TestModuleKindIdentity() {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-kind-" + serial));
    const auto invalidManifest = directory.Path / "module.json";
    {
        std::ofstream stream(invalidManifest, std::ios::binary | std::ios::trunc);
        stream << R"({
  "schemaVersion": 10,
  "id": "test.runtime.kind",
  "name": "Runtime kind fixture",
  "version": "1.0.0",
  "kind": "invalid",
  "generationPolicy": "multi_generation",
  "binary": "fixture.dylib",
  "abi": {"id": "tye.runtime.module", "version": 15},
  "dependencies": [],
  "hostServices": [],
  "contracts": []
})";
        Require(static_cast<bool>(stream),
                "Could not write the invalid-kind manifest fixture.");
    }
    auto loaded = service::LoadModuleManifest(invalidManifest);
    Require(!loaded &&
                loaded.GetError().Code() == "module_manifest.invalid_kind",
            "ManifestLoader accepted an unsupported module kind.");

    const auto schemaFourManifest = directory.Path / "schema-four.json";
    {
        std::ofstream stream(schemaFourManifest, std::ios::binary | std::ios::trunc);
        stream << R"({
  "schemaVersion": 4,
  "id": "test.runtime.schema_four"
})";
    }
    auto schemaFour = service::LoadModuleManifest(schemaFourManifest);
    Require(!schemaFour &&
                schemaFour.GetError().Code() ==
                    "module_manifest.schema_version_unsupported",
            "ManifestLoader did not explicitly reject schemaVersion 4.");

    const auto missingKindManifest = directory.Path / "missing-kind.json";
    {
        std::ofstream stream(missingKindManifest, std::ios::binary | std::ios::trunc);
        stream << R"({
  "schemaVersion": 10,
  "id": "test.runtime.missing_kind",
  "name": "Missing kind fixture",
  "version": "1.0.0",
  "generationPolicy": "multi_generation",
  "binary": "fixture.dylib",
  "abi": {"id": "tye.runtime.module", "version": 15},
  "dependencies": [],
  "hostServices": [],
  "contracts": []
})";
    }
    auto missingKind = service::LoadModuleManifest(missingKindManifest);
    Require(!missingKind &&
                missingKind.GetError().Code() == "module_manifest.kind_missing",
            "ManifestLoader did not explicitly reject a missing kind.");

    const auto missingPolicyManifest = directory.Path / "missing-policy.json";
    {
        std::ofstream stream(
            missingPolicyManifest, std::ios::binary | std::ios::trunc);
        stream << R"({
  "schemaVersion": 10,
  "id": "test.runtime.missing_policy",
  "name": "Missing policy fixture",
  "version": "1.0.0",
  "kind": "ordinary",
  "binary": "fixture.dylib",
  "abi": {"id": "tye.runtime.module", "version": 15},
  "dependencies": [],
  "hostServices": [],
  "contracts": []
})";
    }
    auto missingPolicy = service::LoadModuleManifest(missingPolicyManifest);
    Require(!missingPolicy &&
                missingPolicy.GetError().Code() ==
                    "module_manifest.generation_policy_missing",
            "ManifestLoader accepted a missing generation policy.");

    const auto invalidPolicyManifest = directory.Path / "invalid-policy.json";
    {
        std::ofstream stream(
            invalidPolicyManifest, std::ios::binary | std::ios::trunc);
        stream << R"({
  "schemaVersion": 10,
  "id": "test.runtime.invalid_policy",
  "name": "Invalid policy fixture",
  "version": "1.0.0",
  "kind": "ordinary",
  "generationPolicy": "implicit",
  "binary": "fixture.dylib",
  "abi": {"id": "tye.runtime.module", "version": 15},
  "dependencies": [],
  "hostServices": [],
  "contracts": []
})";
    }
    auto invalidPolicy = service::LoadModuleManifest(invalidPolicyManifest);
    Require(!invalidPolicy &&
                invalidPolicy.GetError().Code() ==
                    "module_manifest.invalid_generation_policy",
            "ManifestLoader accepted an unknown generation policy.");

    const auto abiTwelveManifest = directory.Path / "abi-twelve.json";
    {
        std::ofstream stream(abiTwelveManifest, std::ios::binary | std::ios::trunc);
        stream << R"({
  "schemaVersion": 10,
  "id": "test.runtime.abi_twelve",
  "name": "ABI twelve fixture",
  "version": "1.0.0",
  "kind": "ordinary",
  "generationPolicy": "multi_generation",
  "binary": "fixture.dylib",
  "abi": {"id": "tye.runtime.module", "version": 12},
  "dependencies": [],
  "hostServices": [],
  "contracts": [],
  "capabilities": {"async": null},
  "tags": []
})";
    }
    auto abiTwelve = service::LoadModuleManifest(abiTwelveManifest);
    Require(!abiTwelve &&
                abiTwelve.GetError().Code() == "module_manifest.abi_unsupported",
            "ManifestLoader did not explicitly reject manifest ABI 12.");

    const auto staleFingerprintManifest =
        directory.Path / "stale-fingerprint.json";
    {
        abi::RuntimeModuleDescriptor descriptor{};
        descriptor.StructSize = sizeof(descriptor);
        constexpr char id[] = "test.runtime.stale_manifest";
        descriptor.ModuleId = {id, sizeof(id) - 1};
        descriptor.DisplayName = {"Stale manifest fixture", 22};
        descriptor.Version = {"1.0.0", 5};
        abi::RuntimeModuleCExportState exported(descriptor);
        auto input = abi::MakeModuleManifestAuthorV10(exported.Descriptor(),
            exported.Protocols(), exported.ProtocolCount(), nullptr, "fixture.dylib");
        auto json = abi::WriteModuleManifestV10(input);
        const auto binary = json.find("fixture.dylib");
        Require(binary != std::string::npos, "Manifest author omitted binary");
        json.replace(binary, std::string("fixture.dylib").size(), "changed.dylib");
        std::ofstream stream(staleFingerprintManifest, std::ios::binary | std::ios::trunc);
        stream << json;
    }
    auto staleFingerprint =
        service::LoadModuleManifest(staleFingerprintManifest);
    Require(
        !staleFingerprint &&
            staleFingerprint.GetError().Code() ==
                "module_manifest.fingerprint_mismatch",
        "ManifestLoader accepted a binary change with a stale fingerprint.");

    ModuleManifest manifest;
    manifest.SchemaVersion = 10;
    manifest.Id = "test.runtime.kind";
    manifest.Name = "Runtime kind fixture";
    manifest.Version = "1.0.0";
    manifest.Kind = ModuleKind::Core;
    manifest.Binary = "fixture.dylib";
    manifest.AbiId = "tye.runtime.module";
    manifest.AbiVersion = abi::ModuleAbiVersion;
    manifest.Protocols.push_back({sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
        TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH, TYE_MODULE_METADATA_VERSION, sizeof(TyeMetadataProtocolV2),
        sizeof(TyeMetadataProtocolV2), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
        TYE_PROTOCOL_LIFETIME_GENERATION, 0, nullptr});
    manifest.AsyncPresent = true;
    manifest.Async.QueueDepth = 2;
    manifest.Async.MaxAdmittedTasks = 1;
    manifest.Async.MaxExecutingTasks = 1;
    manifest.Async.MaxNestedDepth = 1;
    manifest.Async.WorkBudgetBytes = 1;
    manifest.Async.ResultBudgetBytes = 1;
    manifest.Async.PackageRevision = 1;
    manifest.Async.DeclarationHash = 1;
    manifest.Async.ManifestFingerprint = 1;
    manifest.Async.PlanInputFingerprint = 1;
    const auto unsupportedQueueDepth =
        service::ValidateModuleManifest(manifest);
    Require(
        !unsupportedQueueDepth &&
            unsupportedQueueDepth.GetError().Code() ==
                "module_manifest.async_capability_invalid",
        "ManifestLoader accepted async queueDepth greater than the supported single-flight value.");
    manifest.Async.QueueDepth = 1;
    auto insufficientRequiredBudget = manifest;
    insufficientRequiredBudget.Async.RequiredFeatures = {"local-state"};
    insufficientRequiredBudget.Async.WorkBudgetBytes = 31;
    insufficientRequiredBudget.HostRequests = TestDeclaredHostRequests(insufficientRequiredBudget.Async.RequiredFeatures, {});
    const auto rejectedRequiredPublication =
        service::ValidateModuleManifest(insufficientRequiredBudget);
    Require(
        !rejectedRequiredPublication &&
            rejectedRequiredPublication.GetError().Code() ==
                "runtime_module.required_async_budget_insufficient",
        "Manifest validation admitted a required capability that cannot complete one minimum round-trip.");

    ModuleDescriptorSnapshot descriptor;
    descriptor.Id = manifest.Id;
    descriptor.DisplayName = manifest.Name;
    descriptor.Version = manifest.Version;
    descriptor.Kind = ModuleKind::Ordinary;
    auto matched = service::ValidateRuntimeDescriptorMatchesManifest(
        descriptor, manifest);
    Require(!matched &&
                matched.GetError().Code() == "runtime_module.identity_mismatch",
            "ModuleManager accepted a descriptor kind that disagrees with module.json.");

    const auto missingContractsManifest = directory.Path / "missing-contracts.json";
    {
        std::ofstream stream(
            missingContractsManifest, std::ios::binary | std::ios::trunc);
        stream << R"({
  "schemaVersion": 10,
  "id": "test.runtime.contracts",
  "name": "Missing contracts fixture",
  "version": "1.0.0",
  "kind": "ordinary",
  "generationPolicy": "multi_generation",
  "binary": "fixture.dylib",
  "abi": {"id": "tye.runtime.module", "version": 15},
  "dependencies": [],
  "hostServices": []
})";
    }
    auto missingContracts =
        service::LoadModuleManifest(missingContractsManifest);
    Require(
        !missingContracts &&
            missingContracts.GetError().Code() ==
                "module_manifest.contracts_missing",
        "ManifestLoader accepted schema 6 without contract summaries.");

    descriptor.Kind = manifest.Kind;
    manifest.Contracts.ExportedControlCount = 1;
    manifest.Contracts.ExportedControlHash = 1;
    auto contractMismatch = service::ValidateRuntimeDescriptorMatchesManifest(
        descriptor, manifest);
    Require(
        !contractMismatch &&
            contractMismatch.GetError().Code() ==
                "runtime_module.contract_manifest_mismatch",
        "ModuleManager accepted a manifest/descriptor contract summary mismatch.");

    constexpr TypeId launcherOne = MakeTypeId("test.descriptor.launcher.one");
    constexpr TypeId launcherTwo = MakeTypeId("test.descriptor.launcher.two");
    constexpr TypeId controlOne = MakeTypeId("test.descriptor.control.one");
    constexpr TypeId controlTwo = MakeTypeId("test.descriptor.control.two");
    constexpr TypeId portOne = MakeTypeId("test.descriptor.port.one");
    constexpr TypeId portTwo = MakeTypeId("test.descriptor.port.two");
    const std::array controls{
        abi::ControlDescriptor{
            .Type = controlOne,
            .Name = {"ControlOne", sizeof("ControlOne") - 1},
            .Construction = abi::ObjectConstructionKind::HostInjected,
            .Scope = abi::ObjectScope::World,
            .Size = 1,
            .Alignment = 1,
            .ContractHash = 0x1001,
            .ConstructWithHost = &StubHostConstruct,
            .Destroy = &StubDestroy,
            .CaptureState = &StubCapture,
            .RestoreState = &StubRestore,
        },
        abi::ControlDescriptor{
            .Type = controlTwo,
            .Name = {"ControlTwo", sizeof("ControlTwo") - 1},
            .Construction = abi::ObjectConstructionKind::HostInjected,
            .Scope = abi::ObjectScope::World,
            .Size = 1,
            .Alignment = 1,
            .ContractHash = 0x1002,
            .ConstructWithHost = &StubHostConstruct,
            .Destroy = &StubDestroy,
            .CaptureState = &StubCapture,
            .RestoreState = &StubRestore,
        },
    };
    const std::array ports{
        abi::HostPortDescriptor{
            .Port = portOne,
            .Name = {"PortOne", sizeof("PortOne") - 1},
            .ProviderObject = launcherOne,
            .Scope = abi::ObjectScope::Static,
            .Multiplicity = abi::HostPortMultiplicity::Multiple,
            .ContractVersion = 1,
            .CommandFormatVersion = 1,
            .ContractHash = 0x2001,
            .CommandFormatHash = 0x3001,
        },
        abi::HostPortDescriptor{
            .Port = portTwo,
            .Name = {"PortTwo", sizeof("PortTwo") - 1},
            .ProviderObject = launcherTwo,
            .Scope = abi::ObjectScope::Static,
            .Multiplicity = abi::HostPortMultiplicity::Multiple,
            .ContractVersion = 1,
            .CommandFormatVersion = 1,
            .ContractHash = 0x2002,
            .CommandFormatHash = 0x3002,
        },
    };
    const std::array requirements{
        abi::HostPortRequirementDescriptor{
            .Port = portOne,
            .Name = {"PortOne", sizeof("PortOne") - 1},
            .ConsumerObject = controlOne,
            .Scope = abi::ObjectScope::Static,
            .Policy = abi::LauncherBindingPolicy::Required,
            .ContractVersion = 1,
            .CommandFormatVersion = 1,
            .ContractHash = 0x2001,
            .CommandFormatHash = 0x3001,
        },
        abi::HostPortRequirementDescriptor{
            .Port = portTwo,
            .Name = {"PortTwo", sizeof("PortTwo") - 1},
            .ConsumerObject = controlTwo,
            .Scope = abi::ObjectScope::Static,
            .Policy = abi::LauncherBindingPolicy::Required,
            .ContractVersion = 1,
            .CommandFormatVersion = 1,
            .ContractHash = 0x2002,
            .CommandFormatHash = 0x3002,
        },
    };
    std::array launchers{
        abi::LauncherDescriptor{
            .Launcher = launcherOne,
            .Control = controlOne,
            .Name = {"LauncherOne", sizeof("LauncherOne") - 1},
            .DescriptorVersion = 1,
            .BindingContractVersion = 1,
            .DescriptorHash = 0x4001,
            .BindingContractHash = 0x5001,
            .RequiredPort = portOne,
            .Execution = abi::LauncherExecutionKind::InProcess,
            .Activation = abi::LauncherActivation::OnDemand,
            .Construction = abi::ObjectConstructionKind::HostInjected,
            .Size = 1,
            .Alignment = 1,
            .ConstructWithHost = &StubHostConstruct,
            .Destroy = &StubDestroy,
            .GetSystemHost = &StubSystemHost,
            .PrepareQuiesce = &StubPrepareQuiesce,
            .CommitQuiesce = &StubFinishQuiesce,
            .AbortQuiesce = &StubFinishQuiesce,
            .CaptureState = &StubCapture,
            .RestoreState = &StubRestore,
        },
        abi::LauncherDescriptor{
            .Launcher = launcherTwo,
            .Control = controlTwo,
            .Name = {"LauncherTwo", sizeof("LauncherTwo") - 1},
            .DescriptorVersion = 1,
            .BindingContractVersion = 1,
            .DescriptorHash = 0x4002,
            .BindingContractHash = 0x5002,
            .RequiredPort = portTwo,
            .Execution = abi::LauncherExecutionKind::InProcess,
            .Activation = abi::LauncherActivation::AlwaysActive,
            .Construction = abi::ObjectConstructionKind::HostInjected,
            .Size = 1,
            .Alignment = 1,
            .ConstructWithHost = &StubHostConstruct,
            .Destroy = &StubDestroy,
            .GetSystemHost = &StubSystemHost,
            .PrepareQuiesce = &StubPrepareQuiesce,
            .CommitQuiesce = &StubFinishQuiesce,
            .AbortQuiesce = &StubFinishQuiesce,
            .CaptureState = &StubCapture,
            .RestoreState = &StubRestore,
        },
    };
    constexpr std::array<abi::ModuleDependencyDescriptor, 0> noDependencies{};
    constexpr std::array<abi::StringView, 0> noServices{};
    constexpr std::array<abi::DataTypeDescriptor, 0> noDataTypes{};
    constexpr std::array<abi::SystemDescriptor, 0> noSystems{};
    constexpr std::array<abi::ResourceLoaderDescriptor, 0> noLoaders{};
    constexpr std::array<abi::CapabilityDescriptor, 0> noCapabilities{};
    auto launcherDescriptor = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Launcher,
        {"test.descriptor.launcher", sizeof("test.descriptor.launcher") - 1},
        {"Descriptor Launcher", sizeof("Descriptor Launcher") - 1},
        {"1.0.0", sizeof("1.0.0") - 1},
        noDependencies,
        noServices,
        noDataTypes,
        controls,
        ports,
        requirements,
        launchers,
        noLoaders,
        noCapabilities);
    const auto copiedLaunchers =
        service::CopyRuntimeModuleDescriptor(launcherDescriptor);
    Require(copiedLaunchers && copiedLaunchers.Value().Launchers.size() == 2 &&
                launcherDescriptor.ReservedManifestFingerprint == 0 &&
                copiedLaunchers.Value().Async.ManifestFingerprint == 0,
            "A valid module descriptor retained a module-owned Manifest fingerprint.");
    {
        auto invalid = launcherDescriptor;
        invalid.ReservedManifestFingerprint = 1;
        const auto rejected = service::CopyRuntimeModuleDescriptor(invalid);
        Require(
            !rejected && rejected.GetError().Code() ==
                             "runtime_module.async_declaration_invalid",
            "The C++ descriptor accepted a module-owned Manifest fingerprint.");
    }
    {
        auto cSource = launcherDescriptor;
        cSource.Kind = abi::RuntimeModuleKind::Ordinary;
        cSource.Controls = nullptr;
        cSource.ControlCount = 0;
        cSource.HostPorts = nullptr;
        cSource.HostPortCount = 0;
        cSource.RequiredHostPorts = nullptr;
        cSource.RequiredHostPortCount = 0;
        cSource.Launchers = nullptr;
        cSource.LauncherCount = 0;
        cSource.Contracts = {};
        abi::RuntimeModuleCExportState exported(cSource);
        auto cDescriptor = exported.Descriptor();
        Require(cDescriptor.ReservedManifestFingerprint == 0,
                "The C export synthesized a module-owned Manifest fingerprint.");
        cDescriptor.ReservedManifestFingerprint = 1;
        const auto rejected =
            service::CopyRuntimeModuleDescriptor(cDescriptor,
                {exported.Protocols(), exported.ProtocolCount()}, nullptr);
        Require(
            !rejected && rejected.GetError().Code() ==
                             "runtime_module.c_descriptor_reserved_nonzero",
            "The C descriptor did not reject a non-zero reserved Manifest slot: " +
                (rejected ? std::string{"success"}
                          : std::string(rejected.GetError().Code())));
    }

    constexpr abi::StringView unsupportedExtension{
        "test.unsupported.host-extension",
        sizeof("test.unsupported.host-extension") - 1};
    launcherDescriptor.Async = abi::MakeDefaultAsyncCapability();
    launcherDescriptor.Async.RequiredFeatures = &unsupportedExtension;
    launcherDescriptor.AsyncPresent = 1;
    launcherDescriptor.Async.RequiredFeatureCount = 1;
    TyeHostRequestV1 unsupportedRequest{sizeof(TyeHostRequestV1), 1, TYE_HOST_REQUEST_HASH,
        {unsupportedExtension.Data, unsupportedExtension.Size}, TYE_PROTOCOL_REQUIRED, 4,
        0x123456789abcdef0ull, 0xfedcba9876543210ull, 1, 48, 1, 0};
    launcherDescriptor.HostRequests = &unsupportedRequest; launcherDescriptor.HostRequestCount = 1;
    const auto missingRequiredExtension =
        service::CopyRuntimeModuleDescriptor(launcherDescriptor);
    Require(
        !missingRequiredExtension &&
            missingRequiredExtension.GetError().Code() ==
                "runtime_module.required_host_extension_unavailable",
        "A descriptor requiring an unavailable Host extension was accepted.");
    launcherDescriptor.Async.RequiredFeatures = nullptr;
    launcherDescriptor.Async.RequiredFeatureCount = 0;
    launcherDescriptor.Async.OptionalFeatures = &unsupportedExtension;
    launcherDescriptor.Async.OptionalFeatureCount = 1;
    unsupportedRequest.Flags = TYE_PROTOCOL_OPTIONAL;
    const auto missingOptionalExtension =
        service::CopyRuntimeModuleDescriptor(launcherDescriptor);
    Require(
        missingOptionalExtension.IsSuccess(),
        "An unavailable optional Host extension did not permit declared degradation.");
    launcherDescriptor.Async.OptionalFeatures = nullptr;
    launcherDescriptor.Async.OptionalFeatureCount = 0;
    launcherDescriptor.HostRequests = nullptr; launcherDescriptor.HostRequestCount = 0;
    launcherDescriptor.Async.QueueDepth = 2;
    const auto unsupportedDescriptorQueue =
        service::CopyRuntimeModuleDescriptor(launcherDescriptor);
    Require(
        !unsupportedDescriptorQueue &&
            unsupportedDescriptorQueue.GetError().Code() ==
                "runtime_module.async_declaration_invalid",
        "The runtime descriptor accepted async QueueDepth greater than one.");
    launcherDescriptor.Async.QueueDepth = 1;

    launcherDescriptor.Kind = abi::RuntimeModuleKind::Ordinary;
    const auto wrongLauncherKind =
        service::CopyRuntimeModuleDescriptor(launcherDescriptor);
    Require(!wrongLauncherKind &&
                wrongLauncherKind.GetError().Code() ==
                    "runtime_module.launcher_kind_mismatch",
            "A non-Launcher module registered a Launcher pairing.");

    launcherDescriptor.Kind = abi::RuntimeModuleKind::Launcher;
    launchers[1].Control = controlOne;
    launcherDescriptor.Contracts = abi::MakeRuntimeContractSummary(
        controls, noSystems, ports, requirements, launchers);
    const auto duplicateControlPairing =
        service::CopyRuntimeModuleDescriptor(launcherDescriptor);
    Require(!duplicateControlPairing &&
                duplicateControlPairing.GetError().Code() ==
                    "runtime_module.duplicate_launcher_control_pairing",
            "Two Launcher descriptors paired the same Control TypeId.");

    launchers[1].Control = controlTwo;
    const auto makeDescriptor = [&](const auto& descriptorControls,
                                    const auto& descriptorPorts,
                                    const auto& descriptorRequirements,
                                    const auto& descriptorLaunchers) {
        return abi::MakeRuntimeModuleDescriptor(
            descriptorLaunchers.empty()
                ? abi::RuntimeModuleKind::Ordinary
                : abi::RuntimeModuleKind::Launcher,
            {"test.descriptor.validation",
             sizeof("test.descriptor.validation") - 1},
            {"Descriptor validation",
             sizeof("Descriptor validation") - 1},
            {"1.0.0", sizeof("1.0.0") - 1},
            noDependencies,
            noServices,
            noDataTypes,
            descriptorControls,
            descriptorPorts,
            descriptorRequirements,
            descriptorLaunchers,
            noLoaders,
            noCapabilities);
    };
    const auto expectRejected = [](const auto& copied,
                                   std::string_view code,
                                   std::string_view message) {
        Require(!copied && copied.GetError().Code() == code, std::string(message));
    };

    {
        auto invalid = makeDescriptor(controls, ports, requirements, launchers);
        invalid.Kind = static_cast<abi::RuntimeModuleKind>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(invalid),
            "runtime_module.invalid_kind",
            "An unknown runtime module kind reached descriptor staging.");
    }
    for (const auto field : {0u, 1u}) {
        auto invalid = makeDescriptor(controls, ports, requirements, launchers);
        if (field == 0) invalid.Reserved0 = 1;
        else invalid.Reserved1 = 1;
        expectRejected(
            service::CopyRuntimeModuleDescriptor(invalid),
            "runtime_module.descriptor_reserved_nonzero",
            "A non-zero runtime descriptor Reserved field was accepted.");
    }
    {
        auto invalid = makeDescriptor(controls, ports, requirements, launchers);
        constexpr abi::ModuleDependencyDescriptor dummyDependency{
            .ModuleId = {"dummy", sizeof("dummy") - 1},
            .MinInclusive = {"1.0.0", sizeof("1.0.0") - 1},
            .MaxExclusive = {"2.0.0", sizeof("2.0.0") - 1},
        };
        invalid.Dependencies = &dummyDependency;
        invalid.DependencyCount = 0;
        expectRejected(
            service::CopyRuntimeModuleDescriptor(invalid),
            "runtime_module.invalid_array",
            "A zero-count descriptor array retained a non-null pointer.");
    }

    for (const auto invalidConstruction : {
             static_cast<abi::ObjectConstructionKind>(0xff)}) {
        auto invalidControls = controls;
        invalidControls[0].Construction = invalidConstruction;
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                invalidControls, ports, requirements, launchers)),
            "runtime_module.invalid_control_registration",
            "A Control with an unknown construction kind was accepted.");
    }
    {
        auto invalidControls = controls;
        invalidControls[0].Scope = static_cast<abi::ObjectScope>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                invalidControls, ports, requirements, launchers)),
            "runtime_module.invalid_control_registration",
            "A Control with an unknown scope was accepted.");
    }
    for (const auto field : {0u, 1u}) {
        auto invalidControls = controls;
        if (field == 0) invalidControls[0].Reserved0 = 1;
        else invalidControls[0].Reserved1 = 1;
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                invalidControls, ports, requirements, launchers)),
            "runtime_module.invalid_control_registration",
            "A Control with a non-zero Reserved field was accepted.");
    }

    {
        auto invalidPorts = ports;
        invalidPorts[0].Scope = static_cast<abi::ObjectScope>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, invalidPorts, requirements, launchers)),
            "runtime_module.invalid_host_port_registration",
            "A Host Port with an unknown scope was accepted.");
        invalidPorts = ports;
        invalidPorts[0].Multiplicity =
            static_cast<abi::HostPortMultiplicity>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, invalidPorts, requirements, launchers)),
            "runtime_module.invalid_host_port_registration",
            "A Host Port with an unknown multiplicity was accepted.");
        invalidPorts = ports;
        invalidPorts[0].Reserved0 = 1;
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, invalidPorts, requirements, launchers)),
            "runtime_module.invalid_host_port_registration",
            "A Host Port with a non-zero Reserved field was accepted.");
    }

    {
        auto invalidRequirements = requirements;
        invalidRequirements[0].Scope = static_cast<abi::ObjectScope>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, ports, invalidRequirements, launchers)),
            "runtime_module.invalid_host_port_requirement",
            "A Host Port requirement with an unknown scope was accepted.");
        invalidRequirements = requirements;
        invalidRequirements[0].Policy =
            static_cast<abi::LauncherBindingPolicy>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, ports, invalidRequirements, launchers)),
            "runtime_module.invalid_host_port_requirement",
            "A Host Port requirement with an unknown policy was accepted.");
        invalidRequirements = requirements;
        invalidRequirements[0].Reserved0 = 1;
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, ports, invalidRequirements, launchers)),
            "runtime_module.invalid_host_port_requirement",
            "A Host Port requirement with a non-zero Reserved field was accepted.");
    }

    {
        auto invalidLaunchers = launchers;
        invalidLaunchers[0].Execution =
            static_cast<abi::LauncherExecutionKind>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, ports, requirements, invalidLaunchers)),
            "runtime_module.invalid_launcher_registration",
            "A Launcher with an unknown execution kind was accepted.");
        invalidLaunchers = launchers;
        invalidLaunchers[0].Activation =
            static_cast<abi::LauncherActivation>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, ports, requirements, invalidLaunchers)),
            "runtime_module.invalid_launcher_registration",
            "A Launcher with an unknown activation was accepted.");
        invalidLaunchers = launchers;
        invalidLaunchers[0].Construction =
            static_cast<abi::ObjectConstructionKind>(0xff);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, ports, requirements, invalidLaunchers)),
            "runtime_module.invalid_launcher_registration",
            "A Launcher with an unknown construction kind was accepted.");
        invalidLaunchers = launchers;
        invalidLaunchers[0].Reserved0 = 1;
        expectRejected(
            service::CopyRuntimeModuleDescriptor(makeDescriptor(
                controls, ports, requirements, invalidLaunchers)),
            "runtime_module.invalid_launcher_registration",
            "A Launcher with a non-zero Reserved field was accepted.");
    }

    constexpr std::array<abi::ControlDescriptor, 0> noControls{};
    constexpr std::array<abi::HostPortDescriptor, 0> noPorts{};
    constexpr std::array<abi::HostPortRequirementDescriptor, 0>
        noRequirements{};
    constexpr std::array<abi::LauncherDescriptor, 0> noLaunchers{};
    {
        auto projectFactoryControls = controls;
        projectFactoryControls[0].Construction =
            abi::ObjectConstructionKind::ProjectFactory;
        projectFactoryControls[0].ConstructWithHost = nullptr;
        const auto valid = makeDescriptor(
            projectFactoryControls, noPorts, noRequirements, noLaunchers);
        const auto copied = service::CopyRuntimeModuleDescriptor(valid);
        Require(
            copied && copied.Value().Controls.size() == 2 &&
                copied.Value().Controls[0].Construction ==
                    abi::ObjectConstructionKind::ProjectFactory,
            "A valid ProjectFactory Control descriptor was rejected.");
    }
    {
        const std::array invalidDataTypes{
            abi::DataTypeDescriptor{
                .Type = MakeTypeId("test.descriptor.invalid_flags"),
                .Name = {"InvalidFlags", sizeof("InvalidFlags") - 1},
                .SchemaVersion = 1,
                .Size = 4,
                .Alignment = 4,
                .Flags = abi::DataTypeStandardLayout |
                         abi::DataTypeTriviallyCopyable |
                         abi::DataTypeTriviallyDestructible | (1u << 31u),
                .LayoutHash = 1,
            },
        };
        const auto invalid = abi::MakeRuntimeModuleDescriptor(
            abi::RuntimeModuleKind::Ordinary,
            {"test.descriptor.data", sizeof("test.descriptor.data") - 1},
            {"Descriptor data", sizeof("Descriptor data") - 1},
            {"1.0.0", sizeof("1.0.0") - 1},
            noDependencies,
            noServices,
            invalidDataTypes,
            noControls,
            noPorts,
            noRequirements,
            noLaunchers,
            noLoaders,
            noCapabilities);
        expectRejected(
            service::CopyRuntimeModuleDescriptor(invalid),
            "runtime_module.data_type_not_trivial",
            "A Data type with unknown flag bits was accepted.");
    }

    std::array duplicateRequirements{requirements[0], requirements[0]};
    duplicateRequirements[1].Name = {
        "DuplicatePort", sizeof("DuplicatePort") - 1};
    duplicateRequirements[1].Policy = abi::LauncherBindingPolicy::Optional;
    const auto duplicateForward = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Ordinary,
        {"test.descriptor.duplicate", sizeof("test.descriptor.duplicate") - 1},
        {"Descriptor duplicate", sizeof("Descriptor duplicate") - 1},
        {"1.0.0", sizeof("1.0.0") - 1},
        noDependencies,
        noServices,
        noDataTypes,
        noControls,
        noPorts,
        duplicateRequirements,
        noLaunchers,
        noLoaders,
        noCapabilities);
    auto reverseRequirements = duplicateRequirements;
    std::reverse(reverseRequirements.begin(), reverseRequirements.end());
    const auto duplicateReverse = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Ordinary,
        {"test.descriptor.duplicate", sizeof("test.descriptor.duplicate") - 1},
        {"Descriptor duplicate", sizeof("Descriptor duplicate") - 1},
        {"1.0.0", sizeof("1.0.0") - 1},
        noDependencies,
        noServices,
        noDataTypes,
        noControls,
        noPorts,
        reverseRequirements,
        noLaunchers,
        noLoaders,
        noCapabilities);
    for (const auto* duplicate : {&duplicateForward, &duplicateReverse}) {
        expectRejected(
            service::CopyRuntimeModuleDescriptor(*duplicate),
            "runtime_module.duplicate_host_port_requirement",
            "Duplicate Required Host Ports produced order-dependent semantics.");
    }
}

void TestInitialImageCacheIsolation(const std::filesystem::path& first,
                                    const std::filesystem::path& second) {
#if defined(__APPLE__)
    const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-image-cache-" + serial));
    const auto source = directory.Path / ("runtime" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    const auto cache = directory.Path / "shadow.immutable";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager a(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    ModuleManager b(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    a.BindResourceManager(resources); b.BindResourceManager(resources);
    const auto load = [&](ModuleManager& manager, const std::filesystem::path& root) {
        return manager.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root,
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
    };
    auto left = load(a, shadow); auto right = load(b, shadow);
    Require(left && right && CountRegularFiles(shadow) == 2, "Two managers must retain independent live shadows.");
    std::vector<std::filesystem::path> live;
    for (const auto& item : std::filesystem::directory_iterator(shadow)) if (item.is_regular_file()) live.push_back(item.path());
    Require(!std::filesystem::equivalent(live[0], live[1]), "Identical live generations must not alias one cached image inode.");
    std::vector<std::filesystem::path> previous;
    for (const auto& item : std::filesystem::directory_iterator(cache)) if (item.path().extension() == first.extension()) previous.push_back(item.path());
    Require(previous.size() == 2, "Independent generations must hold separate immutable cache slots.");
    Require(a.ShutdownModuleAtEpochBoundary(left.Value()) && b.ShutdownModuleAtEpochBoundary(right.Value()) &&
            CountRegularFiles(shadow) == 0, "Cache ownership must not prevent complete live shadow retirement.");
    for (const auto& old : previous)
        Require(!std::filesystem::exists(old), "Retirement must remove each released cache image.");
    auto again = load(a, shadow);
    Require(bool(again), "Initial loading must continue after complete retirement.");
    for (const auto& old : previous)
        Require(!std::filesystem::exists(old), "A retired image slot must never be reissued in the same process.");
    const auto current = std::find_if(std::filesystem::directory_iterator(cache),
        std::filesystem::directory_iterator{}, [&](const auto& item) {
            return item.path().extension() == first.extension();
        });
    Require(current != std::filesystem::directory_iterator{} && CountRegularFiles(shadow) == 1 &&
                std::filesystem::equivalent(std::filesystem::directory_iterator(shadow)->path(), current->path()),
            "The next generation must use a fresh cache slot linked to its live shadow.");
    Require(bool(a.ShutdownModuleAtEpochBoundary(again.Value())), "Repeated initial generation must retire.");
    CopyModule(second, source);
    WriteManifest(manifest, source.filename().string());
    auto changed = load(a, shadow);
    Require(bool(changed), "A changed source must load its own content version.");
    const auto expected = service::Sha256File(source);
    for (const auto& item : std::filesystem::directory_iterator(shadow)) if (item.is_regular_file()) {
        const auto actual = service::Sha256File(item.path());
        Require(expected && actual && expected.Value() == actual.Value(), "A new source must not select an old cached image.");
    }
    Require(bool(a.ShutdownModuleAtEpochBoundary(changed.Value())), "Changed initial generation must retire.");

    const auto mismatched = directory.Path / "mismatched";
    const auto mismatchedCache = directory.Path / "mismatched.immutable";
    std::filesystem::create_directories(mismatchedCache);
    const auto initialSlot = std::find_if(previous.begin(), previous.end(), [&](const auto& path) {
        return path.filename().string().ends_with(".0" + first.extension().string());
    });
    Require(initialSlot != previous.end(), "Initial cache admission must include slot zero.");
    const auto incorrectImage = mismatchedCache / initialSlot->filename();
    CopyModule(second, incorrectImage);
    CopyModule(first, source);
    const auto firstDigest = service::Sha256File(source);
    const auto wrongDigest = service::Sha256File(incorrectImage);
    Require(firstDigest && wrongDigest && firstDigest.Value() != wrongDigest.Value(),
        "The cache mismatch fixture must contain a different valid source image.");
    auto validated = load(a, mismatched);
    Require(bool(validated), "A mismatched cache slot must not block valid initial loading.");
    for (const auto& item : std::filesystem::directory_iterator(mismatched)) if (item.is_regular_file()) {
        const auto actual = service::Sha256File(item.path());
        Require(actual && actual.Value() == firstDigest.Value() &&
                !std::filesystem::equivalent(item.path(), incorrectImage),
            "Initial loading must reject a cache file whose content does not match its version name.");
    }
    const auto unchangedIncorrect = service::Sha256File(incorrectImage);
    Require(unchangedIncorrect && unchangedIncorrect.Value() == wrongDigest.Value(),
        "Cache validation must never overwrite an existing image in place.");
    Require(bool(a.ShutdownModuleAtEpochBoundary(validated.Value())) && CountRegularFiles(mismatched) == 0,
        "Validated cache loading must retain the complete live shadow retirement path.");

    const auto limited = directory.Path / "limited";
    const auto limitedCache = directory.Path / "limited.immutable";
    std::filesystem::create_directories(limitedCache);
    for (unsigned i = 0; i != 128; ++i) { std::ofstream placeholder(limitedCache / (std::to_string(i) + first.extension().string())); }
    auto fallback = load(a, limited);
    Require(fallback && CountRegularFiles(limited) == 1 && CountRegularFiles(limitedCache) == 129,
        "A full disk cache must fall back to a unique image without adding cached content.");
    Require(bool(a.ShutdownModuleAtEpochBoundary(fallback.Value())) && CountRegularFiles(limited) == 0,
        "Uncached fallback must use the original complete retirement path.");
#else
    static_cast<void>(first); static_cast<void>(second);
#endif
}

void TestMalformedDescriptorDso(
    const std::filesystem::path& malformedLibrary) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-malformed-descriptor-" + serial));
    const auto binary = directory.Path / malformedLibrary.filename();
    CopyModule(malformedLibrary, binary);
    const auto manifest = directory.Path / "module.json";
    WriteManifest(
        manifest, binary.filename().string(),
        "test.runtime.fixture.malformed");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    const auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(
        !loaded &&
            loaded.GetError().Code() ==
                "runtime_module.invalid_c_control" &&
            modules.DiagnosticSnapshot().Modules.empty(),
        "A DSO with an unknown descriptor enum reached the active module registry.");
}

struct GenerationBudgetObservation final {
    const BudgetLedger* Ledger = nullptr;
    std::weak_ptr<const void> Services;
    std::atomic<std::uint64_t> HostId{0};
    std::atomic<unsigned> Refunds{0};
    std::atomic<bool> LiveServicesAtRefund{false};
};
std::atomic<GenerationBudgetObservation*> ActiveGenerationBudgetObservation{nullptr};

void ObserveGenerationServices(ModuleGenerationOwner, std::uint64_t id,
    const std::weak_ptr<const void>& services) noexcept {
    auto* observation = ActiveGenerationBudgetObservation.load(std::memory_order_acquire);
    if (!observation) return;
    observation->Services = services;
    observation->HostId.store(id, std::memory_order_release);
}

void ObserveGenerationBudgetRefund(const BudgetLedger* ledger, std::uint64_t id,
    BudgetReservationState state) noexcept {
    auto* observation = ActiveGenerationBudgetObservation.load(std::memory_order_acquire);
    if (!observation || observation->Ledger != ledger ||
        observation->HostId.load(std::memory_order_acquire) != id ||
        state != BudgetReservationState::Released) return;
    observation->LiveServicesAtRefund.store(!observation->Services.expired(), std::memory_order_relaxed);
    observation->Refunds.fetch_add(1, std::memory_order_release);
}

void TestGenerationBudgetValueLifetime(const std::filesystem::path& sourceLibrary) {
    bool complete = true;
    for (unsigned scenario = 0; scenario != 3; ++scenario) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-generation-budget-" + serial));
        const auto source = directory.Path / sourceLibrary.filename();
        CopyModule(sourceLibrary, source);
        const auto manifest = directory.Path / "module.json";
        WriteManifest(manifest, source.filename().string());
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(made.IsSuccess(), "Generation value budget could not be created");
        auto budget = std::move(made).Value();
        GenerationBudgetObservation observation;
        observation.Ledger = budget.get();
        ActiveGenerationBudgetObservation.store(&observation, std::memory_order_release);
        module_manager_test::SetServicesLifetimeHook(&ObserveGenerationServices);
        budget_ledger_test::SetRetirementHook(&ObserveGenerationBudgetRefund);
        struct RestoreHooks {
            ~RestoreHooks() {
                module_manager_test::SetServicesLifetimeHook(nullptr);
                budget_ledger_test::SetRetirementHook(nullptr);
                ActiveGenerationBudgetObservation.store(nullptr, std::memory_order_release);
            }
        } restore;
        {
            EventLog events;
            ResourceManager resources(events, budget.get());
            auto modules = std::make_unique<ModuleManager>(events, budget.get(), TestHostInterfaceSupport());
            modules->BindResourceManager(resources);
            if (scenario == 1) Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE", "load_record", 1) == 0,
                "Could not enable original initial registration failure");
            auto loaded = modules->LoadDefinitions(ModuleLoadRequest{
                .ShadowDirectory = directory.Path / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId,
                .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
                .WatchSource = false, .ManifestPath = manifest});
            if (scenario == 1) {
                Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
                    "Could not clear original registration failure");
                Require(!loaded && loaded.GetError().Code() == "module.lifecycle_registration_allocation_failed",
                    "Initial registration did not fail at the original recovery point");
                modules.reset();
            } else {
                Require(loaded.IsSuccess(), "Generation lifetime fixture did not load the real module");
                if (scenario == 0) {
                    Require(modules->UnloadAtEpochBoundary(loaded.Value()).IsSuccess(), "Generation lifetime unload failed");
                    modules.reset();
                } else {
                    Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE", "retire_shadow", 1) == 0,
                        "Could not block original physical shadow retirement");
                    const auto stopped = modules->ShutdownModuleAtEpochBoundary(loaded.Value());
                    Require(!stopped, "Physical retirement fault did not retain the original generation");
                    modules.reset();
                    Require(observation.Refunds.load(std::memory_order_acquire) == 0 && !observation.Services.expired(),
                        "Manager destruction lost the generation's original charge or services before physical retirement");
                    Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
                        "Could not clear original physical retirement fault");
                    ModuleManager pump(events);
                    pump.DrainCommittedRetirements();
                }
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (observation.Refunds.load(std::memory_order_acquire) == 0 && std::chrono::steady_clock::now() < deadline) {
                module_manager_test::NotifyRetainedModuleCleanupForTesting();
                std::this_thread::yield();
            }
        }
        const auto settled = budget->Snapshot();
        const bool valid = observation.HostId.load(std::memory_order_acquire) != 0 &&
            observation.Refunds.load(std::memory_order_acquire) == 1 &&
            !observation.LiveServicesAtRefund.load(std::memory_order_relaxed) && observation.Services.expired() &&
            settled.Global.ChargedBytes == 0 && settled.Global.ReservedBytes == 0;
        std::cout << "generation_budget_scenario=" << scenario << " services_live_at_refund="
            << observation.LiveServicesAtRefund.load() << " refunds=" << observation.Refunds.load()
            << " settled_bytes=" << settled.Global.ChargedBytes + settled.Global.ReservedBytes << '\n';
        complete = complete && valid;
    }
    Require(complete, "Generation Host budget was refunded before its charged services value retired");
}

void TestInitialLoadStrongExceptionSafety(
    const std::filesystem::path& sourceLibrary) {
    struct FaultCase final {
        const char* Stage = nullptr;
        const char* ErrorCode = nullptr;
    };
    const std::array faultCases{
        FaultCase{
            "load_wrapper", "module.generation_wrapper_allocation_failed"},
        FaultCase{
            "load_services", "module.generation_services_allocation_failed"},
        FaultCase{
            "load_resident", "module.lifecycle_registration_allocation_failed"},
        FaultCase{
            "load_record", "module.lifecycle_registration_allocation_failed"},
    };
    for (const auto& fault : faultCases) {
        const auto serial = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(
            std::filesystem::temp_directory_path() /
            (std::string("tye-module-initial-load-rollback-") + fault.Stage +
             "-" + serial));
        const auto source = directory.Path / sourceLibrary.filename();
        const auto manifest = directory.Path / "module.json";
        const auto shadow = directory.Path / "shadow";
        CopyModule(sourceLibrary, source);
        WriteManifest(manifest, source.filename().string());

        EventLog events;
        ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        const auto load = [&] {
            return modules.LoadDefinitions(ModuleLoadRequest{
                .ShadowDirectory = shadow,
                .InterfaceId = abi::RuntimeModuleInterfaceId,
                .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
                .WatchSource = false,
                .ManifestPath = manifest,
            });
        };

        Require(::setenv(
                    "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                    fault.Stage,
                    1) == 0,
                "Could not enable initial-load allocation injection.");
        auto rejected = load();
        Require(::unsetenv(
                    "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
                "Could not disable initial-load allocation injection.");
        const auto capabilityAfterFailure =
            modules.AcquireCapability<RuntimeModuleFixtureApi>();
        Require(
            !rejected && rejected.GetError().Code() == fault.ErrorCode &&
                modules.DiagnosticSnapshot().Modules.empty() &&
                modules.CapabilityRevision() == 0 && !capabilityAfterFailure &&
                CountRegularFiles(shadow) == 0,
            "An initial-load allocation failure left a published module, capability, or shadow copy.");

        auto loaded = load();
        auto capability = modules.AcquireCapability<RuntimeModuleFixtureApi>();
        Require(loaded && capability && capability.Value()->Value == 1 &&
                    CountRegularFiles(shadow) == 1,
                "Module loading could not retry after provisional publication rollback.");
        capability = decltype(capability)::Failure("released", "released");
        const auto unloaded = modules.UnloadAtEpochBoundary(loaded.Value());
        Require(unloaded && modules.DiagnosticSnapshot().Modules.empty() &&
                    CountRegularFiles(shadow) == 0,
                "The retry generation did not unload after initial-load rollback.");
    }
}

void TestLocationLoadAllocationRollback(
    const std::filesystem::path& sourceLibrary) {
    struct FaultCase final {
        const char* Stage;
        const char* ErrorCode;
    };
    constexpr std::array cases{
        FaultCase{"load_location_protocol_filter", "module.protocol_copy_allocation_failed"},
        FaultCase{"load_location_protocol_copy", "module.protocol_copy_allocation_failed"},
        FaultCase{"load_source_descriptor", "module.source_descriptor_allocation_failed"},
        FaultCase{"load_source_manifest_validation", "module.source_descriptor_allocation_failed"},
        FaultCase{"load_source_support", "module.source_descriptor_allocation_failed"},
    };
    for (const auto& fault : cases) {
        const auto serial = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() /
            (std::string("tye-location-load-rollback-") + fault.Stage + "-" + serial));
        const auto binary = directory.Path / sourceLibrary.filename();
        const auto manifest = directory.Path / "module.json";
        const auto shadow = directory.Path / "shadow";
        CopyModule(sourceLibrary, binary);
        Require(::setenv("TYE_TEST_LOCATION_PREFLIGHT", "1", 1) == 0,
            "Could not enable the location Source fixture.");
        WriteAbi13CManifest(manifest, binary.filename().string(), false, true);

        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(bool(created), "Could not create the location rollback ledger.");
        std::shared_ptr<BudgetLedger> budget = std::move(created).Value();
        EventLog events;
        {
            ResourceManager resources(events, budget.get());
            ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
            Require(bool(modules.BindSourceBudgetOwner(budget)),
                "Could not bind the location Source ledger.");
            modules.BindResourceManager(resources);
            const auto load = [&] {
                return modules.LoadDefinitions(ModuleLoadRequest{
                    .ShadowDirectory = shadow,
                    .InterfaceId = abi::RuntimeModuleInterfaceId,
                    .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                    .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
                    .WatchSource = false,
                    .ManifestPath = manifest});
            };
            const auto before = budget->Snapshot().Global;
            const auto retainedBefore =
                module_manager_test::RetainedModuleCleanupSnapshotForTesting();
            Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                fault.Stage, 1) == 0, "Could not enable location allocation injection.");
            auto rejected = load();
            Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
                "Could not clear location allocation injection.");
            const auto after = budget->Snapshot().Global;
            const auto retainedAfter =
                module_manager_test::RetainedModuleCleanupSnapshotForTesting();
            Require(!rejected && rejected.GetError().Code() == fault.ErrorCode &&
                modules.DiagnosticSnapshot().Modules.empty() &&
                resources.DiagnosticSnapshot().Resources.empty() &&
                CountRegularFiles(shadow) == 0 &&
                after.ChargedBytes == before.ChargedBytes &&
                after.ReservedBytes == before.ReservedBytes &&
                retainedAfter.Resident == retainedBefore.Resident &&
                retainedAfter.Reserved == retainedBefore.Reserved,
                std::string("Location load allocation failure leaked state at ") + fault.Stage);

            auto loaded = load();
            Require(bool(loaded), loaded ? "Location retry loaded" : loaded.GetError().Code());
            auto definition = modules.AcquireDefinition(loaded.Value());
            Require(bool(definition) && definition.Value().SourcePreparation(),
                "Location retry lost its Source proof.");
            definition = decltype(definition)::Failure("test.release", "Release Source proof.");
            Require(bool(modules.ShutdownModuleAtEpochBoundary(loaded.Value())) &&
                CountRegularFiles(shadow) == 0,
                "Location retry did not retire its DSO.");
        }
        const auto final = budget->Snapshot().Global;
        Require(final.ChargedBytes == 0 && final.ReservedBytes == 0,
            "Location load retry retained Host budget.");
        Require(::unsetenv("TYE_TEST_LOCATION_PREFLIGHT") == 0,
            "Could not clear the location Source fixture.");
    }
}

void TestShadowCleanupReservationIsFailClosed(
    const std::filesystem::path& sourceLibrary) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-shadow-transfer-" + serial));
    const auto source = directory.Path / sourceLibrary.filename();
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(sourceLibrary, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    const auto before =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    Require(::setenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                "load_services,retire_shadow",
                1) == 0,
            "Could not configure the shadow transfer failure fixture.");
    const auto rejected = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not clear the shadow transfer failure fixture.");
    const auto retained =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    Require(
        !rejected && rejected.GetError().Code() ==
                         "module.generation_services_allocation_failed" &&
            CountRegularFiles(shadow) == 1 &&
            retained.Resident == before.Resident + 1 &&
            retained.Reserved == before.Reserved,
        "A failed shadow cleanup did not transfer its generation into the pre-reserved cleanup slot.");

    modules.DrainCommittedRetirements();
    const auto reaped =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    Require(
        CountRegularFiles(shadow) == 0 &&
            reaped.Resident == before.Resident &&
            reaped.Reaped == before.Reaped + 1,
        "The lifecycle owner did not retry a retained shadow cleanup.");

    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(loaded && modules.UnloadAtEpochBoundary(loaded.Value()) &&
                CountRegularFiles(shadow) == 0,
            "Module loading did not recover after retained shadow cleanup.");
}

void TestAbiTenBinaryRejection(
    const std::filesystem::path& abiTenLibrary) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-abi-ten-" + serial));
    const auto binary = directory.Path / abiTenLibrary.filename();
    CopyModule(abiTenLibrary, binary);
    const auto manifest = directory.Path / "module.json";
    WriteManifest(manifest, binary.filename().string(), "test.runtime.fixture", {}, true);

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(!loaded &&
                loaded.GetError().Code() == "module.module_abi_mismatch" &&
                loaded.GetError().Message().find("stable module bootstrap") != std::string::npos,
            "ModuleManager called or accepted a legacy entry point without the stable bootstrap.");
}

void TestAbi14Foundation(const std::filesystem::path& oldEntry) {
    TestAbiTenBinaryRejection(oldEntry);
    const std::vector<std::string> none;
    const std::vector<std::string> replaced{"task-group"};
    for (const bool required : {false, true}) {
        const auto result = service::NegotiateAsyncCapability(
            required ? replaced : none, required ? none : replaced,
            true, 1, 8, 1, 4, 1024, 1024);
        Require(!result && result.GetError().Code() == "runtime_module.async_feature_replaced",
                "A replaced required/optional task feature was accepted.");
    }
    for (const std::string feature : {"test-unavailable-access-chain"}) {
        const std::vector<std::string> required{feature};
        const auto result = service::NegotiateAsyncCapability(
            required, none, false, 1, 8, 1, 4, 1024, 1024);
        Require(!result && result.GetError().Code() == "runtime_module.required_host_extension_unavailable",
                "An unimplemented required operation chain was granted.");
        const auto optional = service::NegotiateAsyncCapability(
            none, required, true, 1, 8, 1, 4, 1024, 1024);
        Require(optional && optional.Value().GrantedFeatures == 0 &&
                    optional.Value().SynchronousFallbackSelected,
                "An unimplemented optional chain exposed callable capability instead of fallback.");
    }
    const std::vector<std::string> access{"access-grant"};
    const auto accessOnly = service::NegotiateAsyncCapability(access, none, false, 1, 8, 1, 4, 1, 1);
    Require(accessOnly && accessOnly.Value().GrantedFeatures == TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT,
            "Synchronous access incorrectly depends on Task admission.");
    const std::vector<std::string> task{"structured-task"};
    const auto optionalTask = service::NegotiateAsyncCapability(access, task, true, 1, 8, 1, 4, 1, 1);
    Require(optionalTask && optionalTask.Value().GrantedFeatures == TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT &&
            optionalTask.Value().SynchronousFallbackSelected, "Unavailable Task expanded the synchronous Access grant.");
    const auto limits = service::NegotiateAsyncCapability(
        none, none, true, 1, 2, 1, 4, 1024, 1024);
    Require(limits && limits.Value().MaxAdmittedTasks == 2 &&
                limits.Value().MaxExecutingTasks == 1,
            "The new declaration merged the two independent capacities.");
    const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-abi14-foundation-" + serial));
    const auto oldSchema = directory.Path / "old-schema.json";
    { std::ofstream stream(oldSchema); stream << R"({"schemaVersion":6})"; }
    const auto rejected = service::LoadModuleManifest(oldSchema);
    Require(!rejected && rejected.GetError().Code() == "module_manifest.schema_version_unsupported",
            "Manifest schema 6 reached the new loader.");
    const auto legacy = directory.Path / "legacy-feature.json";
    WriteAbi13CManifest(legacy, oldEntry.filename().string());
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    const auto requiredLegacy = modules.LoadDefinitions(ModuleLoadRequest{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false, .ManifestPath = legacy});
    Require(!requiredLegacy && requiredLegacy.GetError().Code() == "runtime_module.async_feature_replaced",
            "A real required-Task manifest did not reject the retired feature.");
}

void TestModuleBinaryBoundary(const std::filesystem::path& sourceLibrary) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-path-" + serial));
    const auto moduleRoot = directory.Path / "module";
    const auto outsideRoot = directory.Path / "outside";
    std::filesystem::create_directories(moduleRoot);
    std::filesystem::create_directories(outsideRoot);
    const auto validBinary = moduleRoot / sourceLibrary.filename();
    const auto outsideBinary = outsideRoot / sourceLibrary.filename();
    CopyModule(sourceLibrary, validBinary);
    CopyModule(sourceLibrary, outsideBinary);

    const auto reservedShadow = directory.Path / "reserved-shadow";
    bool ownsShadow = false;
    std::error_code copyError;
    Require(!service::CopyModuleShadowFile(directory.Path / "missing-source", reservedShadow,
                ownsShadow, copyError) && copyError && ownsShadow &&
                std::filesystem::is_regular_file(reservedShadow),
            "A copy failure discarded ownership of its exclusively created destination.");
    bool foreignOwner = false;
    Require(!service::CopyModuleShadowFile(validBinary, reservedShadow, foreignOwner, copyError) &&
                copyError == std::errc::file_exists && !foreignOwner &&
                std::filesystem::file_size(reservedShadow) == 0,
            "An existing destination was overwritten or adopted by another owner.");
    Require(std::filesystem::remove(reservedShadow), "The rejected copy owner could not remove its destination.");
    ownsShadow = false;
    Require(service::CopyModuleShadowFile(validBinary, reservedShadow, ownsShadow, copyError) &&
                !copyError && ownsShadow &&
                std::filesystem::status(validBinary).permissions() == std::filesystem::status(reservedShadow).permissions() &&
                service::Sha256File(validBinary).Value() == service::Sha256File(reservedShadow).Value(),
            "An exclusive retry failed to preserve the original image content or permissions.");
    Require(std::filesystem::remove(reservedShadow), "The successful copy owner could not retire its destination.");

    const auto validManifest = moduleRoot / "module.json";
    WriteManifest(validManifest, validBinary.filename().string());
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    const auto nulPath = [](const std::filesystem::path& path) {
        auto text = path.native();
        text.push_back(std::filesystem::path::value_type{});
        text += std::filesystem::path(".different-image").native();
        return std::filesystem::path(text);
    };
    ModuleLoadRequest request{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false, .ManifestPath = nulPath(validManifest)};
    const auto badManifest = modules.LoadDefinitions(request);
    request.ManifestPath = validManifest;
    request.ShadowDirectory = nulPath(directory.Path / "shadow");
    const auto badShadow = modules.LoadDefinitions(request);
    request.Name = "test.raw-source-path";
    request.InterfaceId = MakeTypeId("test.raw-source-path");
    request.SourceLibrary = nulPath(validBinary);
    request.ShadowDirectory.clear();
    request.ManifestPath.clear();
    const auto badSource = modules.LoadDefinitions(request);
    const auto nulBinaryManifest = moduleRoot / "nul-binary.json";
    auto parsedManifest = service::LoadModuleManifest(validManifest);
    Require(bool(parsedManifest), "Could not read the valid manifest before constructing a NUL input.");
    auto malformedManifest = test::CopyManifestInput(parsedManifest.Value());
    malformedManifest.Binary = validBinary.filename().string() + std::string(1, '\0') + ".different-image";
    {
        std::ofstream stream(nulBinaryManifest, std::ios::binary | std::ios::trunc);
        stream << abi::WriteModuleManifestV10(malformedManifest);
        Require(bool(stream), "Could not write the escaped NUL binary fixture.");
    }
    request.Name.clear();
    request.InterfaceId = abi::RuntimeModuleInterfaceId;
    request.ManifestPath = nulBinaryManifest;
    const auto badBinary = modules.LoadDefinitions(request);
    Require(!badManifest && badManifest.GetError().Code() == "module.manifest_path_invalid" &&
                !badShadow && badShadow.GetError().Code() == "module.shadow_absolute_failed" &&
                !badSource && badSource.GetError().Code() == "module.canonical_path_failed" &&
                !badBinary && badBinary.GetError().Code() == "module_manifest.binary_path_invalid" &&
                modules.DiagnosticSnapshot().Modules.empty(),
            "An embedded NUL path selected a different module input or published an owner.");
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = validManifest,
    });
    Require(
        loaded && modules.IsLoaded(loaded.Value()),
        loaded
            ? "A valid module-root-relative binary was not active."
            : "A valid module-root-relative binary did not load: " +
                  std::string(loaded.GetError().Code()) + " - " +
                  std::string(loaded.GetError().Message()));
    const auto installedManifest = modules.GetInstalledManifest(loaded.Value());
    const auto* descriptor = modules.GetDescriptor(loaded.Value());
    Require(installedManifest && descriptor != nullptr &&
                installedManifest.Value().GenerationPolicy ==
                    ModuleGenerationPolicy::MultiGeneration &&
                descriptor->GenerationPolicy ==
                    ModuleGenerationPolicy::MultiGeneration &&
                descriptor->Async.ManifestFingerprint != 0 &&
                descriptor->Async.ManifestFingerprint ==
                    installedManifest.Value().Async.ManifestFingerprint,
            "The loader-owned Manifest identity did not reach the Host descriptor snapshot.");

    std::error_code linkError;
    std::filesystem::create_symlink(
        outsideBinary, moduleRoot / "escaped.dylib", linkError);
    Require(!linkError, "Could not create the module binary escape fixture.");
    const auto escapedManifest = moduleRoot / "escaped.module.json";
    WriteManifest(escapedManifest, "escaped.dylib", "test.runtime.fixture", {}, true);
    auto escaped = modules.LoadDefinitions(ModuleLoadRequest{
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = escapedManifest,
    });
    Require(!escaped &&
                escaped.GetError().Code() == "module.manifest_binary_invalid" &&
                modules.IsLoaded(loaded.Value()),
            "A binary symlink escape was accepted or disturbed the active module.");
    Require(static_cast<bool>(
                modules.UnloadAtEpochBoundary(loaded.Value())),
            "The valid module did not unload after the path rejection.");
}

void TestCommittedRetirementOwnership(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-retirement-" + serial));
    const auto source =
        directory.Path / ("runtime_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(loaded && CountRegularFiles(shadow) == 1,
            "The retirement fixture did not load one shadow generation.");

    CopyModule(second, source);
    {
        auto prepared = modules.PrepareReload(loaded.Value());
        Require(prepared && modules.PreflightReload(prepared.Value()),
                "Could not prepare the retirement ownership reload.");
        Require(modules.CommitReload(prepared.Value()),
                "Could not commit the retirement ownership reload.");
        Require(!prepared.Value().IsValid() &&
                    prepared.Value().State() ==
                        ModuleChangeState::Committed,
                "Commit did not transfer reload retirement ownership.");
    }
    Require(CountRegularFiles(shadow) == 2,
            "Dropping a committed reload candidate retired the old generation inline.");
    bool drainBlockedPrepare = false;
    {
        ScopedRetirementClaimBarrier retirementBarrier;
        std::thread drain([&]() { modules.DrainCommittedRetirements(); });
        retirementBarrier.WaitUntilClaimed();
        auto prepareDuringDrain = modules.PrepareReload(loaded.Value());
        retirementBarrier.Release();
        drain.join();
        drainBlockedPrepare =
            !prepareDuringDrain &&
            prepareDuringDrain.GetError().Code() == "module.retirement_pending";
        if (prepareDuringDrain) {
            modules.CancelReload(prepareDuringDrain.Value());
        }
    }
    Require(drainBlockedPrepare,
            "Drain exposed a module before physical retirement completed.");
    Require(CountRegularFiles(shadow) == 1,
            "The committed reload was not retired by the control-thread drain.");

    const auto unloadEvents = events.Count("module.module_unloaded");
    {
        auto prepared = modules.PrepareUnload(loaded.Value());
        Require(prepared &&
                    modules.CommitUnloadAtEpochBoundary(prepared.Value()) &&
                    !prepared.Value().IsValid() &&
                    prepared.Value().State() == ModuleUnloadState::Committed,
                "Commit did not transfer unload retirement ownership.");
    }
    Require(CountRegularFiles(shadow) == 1 &&
                events.Count("module.module_unloaded") == unloadEvents,
            "Dropping a committed unload candidate performed physical retirement inline.");
    modules.DrainCommittedRetirements();
    Require(CountRegularFiles(shadow) == 0 &&
                events.Count("module.module_unloaded") == unloadEvents + 1,
            "The committed unload did not retire exactly once during drain.");
    const auto retirementDiagnostics = events.Reader().Snapshot();
    const auto retired = std::find_if(
        retirementDiagnostics.Events.rbegin(),
        retirementDiagnostics.Events.rend(),
        [](const Event& event) {
            return event.Code == "module.module_unloaded";
        });
    Require(retired != retirementDiagnostics.Events.rend() &&
                retired->Producer.Origin == DiagnosticOrigin::Kernel &&
                retired->Producer.Module ==
                    ModuleGenerationOwner{loaded.Value(), 2} &&
                retired->Phase == DiagnosticPhase::Retire &&
                retired->Subjects.size() == 1 &&
                retired->Subjects.front().Kind ==
                    abi::DiagnosticSubjectKind::Module &&
                retired->Subjects.front().Trust ==
                    DiagnosticSubjectTrust::HostVerified &&
                retired->Subjects.front().Values[1] == 2,
            "Physical module retirement lost its exact generation evidence.");
    modules.DrainCommittedRetirements();
    Require(events.Count("module.module_unloaded") == unloadEvents + 1,
            "A repeated retirement drain retired the unload twice.");
}

void TestPhysicalRetirementFailureIsRetryable(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-physical-retirement-" + serial));
    const auto source = directory.Path / first.filename();
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(loaded && CountRegularFiles(shadow) == 1,
            "Could not load the physical-retirement fixture.");

    CopyModule(second, source);
    auto reload = modules.PrepareReload(loaded.Value());
    Require(reload && modules.PreflightReload(reload.Value()) &&
                modules.CommitReload(reload.Value()),
            "Could not commit the physical-retirement reload fixture.");
    Require(::setenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                "retire_close",
                1) == 0,
            "Could not enable library-close failure injection.");
    const auto firstRetire = modules.RetireReload(reload.Value());
    const auto firstBlockedEvents =
        events.Count("module.generation_physical_retirement_blocked");
    const auto secondRetire = modules.RetireReload(reload.Value());
    const CapabilityRequirement exactRetiredCapability{RuntimeModuleFixtureApi::TyeCapabilityId,
        RuntimeModuleFixtureApi::TyeCapabilityVersion, sizeof(RuntimeModuleFixtureApi),
        RuntimeModuleFixtureApi::TyeCapabilityContractHash};
    auto afterDestroy = modules.Capabilities().AcquireDataForOwner(exactRetiredCapability, reload.Value().PreviousOwner());
    const bool admissionStayedClosed = !afterDestroy && afterDestroy.GetError().Code() == "module.capability_generation_stale";
    afterDestroy = Result<CapabilityLeaseData>::Failure("released", "released");
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not disable library-close failure injection.");
    const auto blockedResidents =
        modules.SnapshotResidentGenerations(loaded.Value());
    Require(!firstRetire && !secondRetire &&
                reload.Value().State() == ModuleChangeState::Committed &&
                blockedResidents.size() == 2 &&
                CountRegularFiles(shadow) == 2 && firstBlockedEvents == 1 &&
                events.Count("module.generation_physical_retirement_blocked") ==
                    firstBlockedEvents,
            "A failed library close dropped its resident owner or emitted unbounded diagnostics.");
    Require(modules.RetireReload(reload.Value()) &&
                reload.Value().State() == ModuleChangeState::Retired &&
                modules.SnapshotResidentGenerations(loaded.Value()).size() == 1 &&
                CountRegularFiles(shadow) == 1,
            "A physically blocked reload retirement could not retry.");

    auto unload = modules.PrepareUnload(loaded.Value());
    Require(unload && modules.CommitUnloadAtEpochBoundary(unload.Value()),
            "Could not commit the physical-retirement unload fixture.");
    const auto unloadEvents = events.Count("module.module_unloaded");
    Require(::setenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                "retire_shadow",
                1) == 0,
            "Could not enable shadow-delete failure injection.");
    modules.RetireUnload(unload.Value());
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not disable shadow-delete failure injection.");
    Require(unload.Value().State() == ModuleUnloadState::Committed &&
                CountRegularFiles(shadow) == 1 &&
                events.Count("module.module_unloaded") == unloadEvents,
            "A failed shadow delete was reported as a completed unload.");
    modules.DrainCommittedRetirements();
    Require(unload.Value().State() == ModuleUnloadState::Retired &&
                CountRegularFiles(shadow) == 0 &&
                events.Count("module.module_unloaded") == unloadEvents + 1,
            "A shadow-delete blocker could not retire on the next Host pump.");
    Require(admissionStayedClosed,
        "A blocked physical close reopened exact capability admission after instance Destroy.");
}

void TestStartupStages(const std::filesystem::path& first,
                       const std::filesystem::path& stateful) {
    const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-startup-stages-" + serial));
    CopyModule(first, directory.Path / first.filename());
    CopyModule(stateful, directory.Path / stateful.filename());
    const auto a = directory.Path / "a.json";
    const auto b = directory.Path / "b.json";
    const auto bad = directory.Path / "bad.json";
    const auto resetManifests = [&] {
        WriteManifest(a, first.filename().string());
        WriteManifest(b, stateful.filename().string(), "test.runtime.fixture.state");
        WriteManifest(bad, first.filename().string(), "test.runtime.unmatched");
    };
    resetManifests();
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    RuntimeStartupComposer composer(modules, worlds, events);
    RuntimeAssemblyPlan plan;
    plan.Storage.ModuleShadowRoot = directory.Path / "shadow";
    plan.Modules = {{a, false}, {b, false}};
    plan.Worlds = {{"main", "Main", ValidationMode::Safe,
                    {"test.runtime.fixture", "test.runtime.fixture.state"}, {}, true}};
    const auto rejectedPrepare = [&](const RuntimeAssemblyPlan& invalid, const char* code) {
        auto result = composer.Prepare(invalid);
        Require(!result && result.GetError().Code() == code &&
                    modules.DiagnosticSnapshot().Modules.empty() &&
                    resources.DiagnosticSnapshot().Resources.empty(),
                "Prepare did not reject before acquiring module/resource ownership.");
    };
    auto duplicate = plan;
    duplicate.Modules.push_back({a, false});
    rejectedPrepare(duplicate, "runtime_config.duplicate_module");
    WriteManifest(a, first.filename().string(), "test.runtime.fixture",
                  {{"test.missing", "1.0.0", "2.0.0"}, {"test.missing", "1.0.0", "2.0.0"}});
    rejectedPrepare(plan, "module_manifest.duplicate_dependency");
    WriteManifest(a, first.filename().string(), "test.runtime.fixture",
                  {{"test.missing", "1.0.0", "2.0.0"}});
    rejectedPrepare(plan, "runtime_config.module_dependency_missing");
    WriteManifest(a, first.filename().string(), "test.runtime.fixture",
                  {{"test.runtime.fixture.state", "1.0.0", "2.0.0"}});
    WriteManifest(b, stateful.filename().string(), "test.runtime.fixture.state",
                  {{"test.runtime.fixture", "1.0.0", "2.0.0"}});
    rejectedPrepare(plan, "runtime_config.module_dependency_cycle");
    resetManifests();
    auto staleInput = composer.Prepare(plan);
    Require(static_cast<bool>(staleInput), "Authoritative loader input did not prepare.");
    WriteManifest(a, first.filename().string(), "test.changed.after_prepare");
    RuntimeStartupState staleState;
    auto staleLoad = composer.LoadDefinitions(staleInput.Value(), staleState);
    Require(!staleLoad && staleLoad.GetError().Code() == "module.manifest_identity_mismatch" &&
                modules.DiagnosticSnapshot().Modules.empty() && composer.Shutdown(staleState),
            "Split startup bypassed the loader's authoritative manifest validation.");
    resetManifests();
    Require(!composer.Apply(plan, nullptr) && modules.DiagnosticSnapshot().Modules.empty(),
            "Apply acquired ownership without a rollback destination.");
    Require(::setenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE", "1", 1) == 0,
            "Could not enable real module-load resource allocation.");
    auto partialPlan = plan;
    partialPlan.Modules.push_back({bad, false});
    auto partial = composer.Prepare(partialPlan);
    Require(static_cast<bool>(partial), "Partial load input did not prepare.");
    RuntimeStartupState partialState;
    auto failedLoad = composer.LoadDefinitions(partial.Value(), partialState);
    Require(!failedLoad && partialState.Modules.size() == 2 && partialState.Worlds.empty() &&
                resources.DiagnosticSnapshot().Resources.size() == 2,
            "Mid-load failure lost acquired definitions or real pre-Bind resource handles.");
    const auto originalLoadError = failedLoad.GetError();
    Require(!composer.LoadDefinitions(partial.Value(), partialState) &&
                !composer.BindInstallations(partial.Value(), partialState),
            "Failed load was allowed to repeat or Bind.");
    auto pin = modules.AcquireGeneration(partialState.Modules.front());
    const auto firstHandle = partialState.Modules.front();
    Require(pin && !composer.Shutdown(partialState) && partialState.Modules.size() == 1 &&
                partialState.Modules.front() == firstHandle &&
                resources.DiagnosticSnapshot().Resources.empty() &&
                failedLoad.GetError().Code() == originalLoadError.Code() &&
                failedLoad.GetError().Message() == originalLoadError.Message(),
            "Reverse cleanup lost the blocker or changed the original load error.");
    pin = decltype(pin)::Failure("released", "released");
    Require(composer.Shutdown(partialState) && partialState.Empty(), "Partial load cleanup did not resume.");

    auto prepared = composer.Prepare(plan);
    RuntimeStartupState state;
    Require(prepared && !composer.BindInstallations(prepared.Value(), state) &&
                composer.LoadDefinitions(prepared.Value(), state) && state.Modules.size() == 2 &&
                state.Worlds.empty() && resources.DiagnosticSnapshot().Resources.size() == 2,
            "Definitions-only stage did not retain actual module-load resources before Bind.");
    auto snapshot = state;
    Require(!composer.Shutdown(snapshot) && !composer.ShutdownWorlds(snapshot) &&
                !composer.ShutdownStaticInstallations(snapshot) &&
                !composer.BindInstallations(prepared.Value(), snapshot) &&
                modules.IsLoaded(state.Modules.front()),
            "A copied response acquired cleanup or Bind authority.");
    Require(!composer.LoadDefinitions(prepared.Value(), state) &&
                composer.BindInstallations(prepared.Value(), state) &&
                !composer.BindInstallations(prepared.Value(), state) && state.Worlds.size() == 1 &&
                worlds.HasModuleBinding(state.Worlds.front(), state.Modules.back()),
            "Split startup did not install once.");
    const auto moduleCount = state.Modules.size();
    const auto worldCount = state.Worlds.size();
    Require(composer.Shutdown(state) && state.Empty(), "Split startup shutdown failed.");
    RuntimeStartupState unresolved;
    auto applied = composer.Apply(plan, &unresolved);
    Require(applied && applied.Value().Modules.size() == moduleCount &&
                applied.Value().Worlds.size() == worldCount &&
                worlds.HasModuleBinding(applied.Value().Worlds.front(), applied.Value().Modules.back()),
            "Apply diverged from split startup.");
    Require(static_cast<bool>(composer.Shutdown(applied.Value())), "Apply shutdown failed.");

    auto bindingPlan = plan;
    bindingPlan.Worlds.push_back({"rejected", "", ValidationMode::Safe, {}, {}, true});
    auto binding = composer.Prepare(bindingPlan);
    RuntimeStartupState bindingState;
    Require(binding && composer.LoadDefinitions(binding.Value(), bindingState), "Bind failure input did not load.");
    auto bindingPin = modules.AcquireGeneration(bindingState.Modules.front());
    auto failedBind = composer.BindInstallations(binding.Value(), bindingState);
    Require(!failedBind && failedBind.GetError().Code() == "world.empty_name" &&
                bindingState.Modules.size() == 2 && bindingState.Worlds.size() == 1,
            "Bind failure dropped already acquired ownership.");
    Require(!composer.Shutdown(bindingState) && bindingState.Modules.size() == 1 && bindingState.Worlds.empty(),
            "Bind cleanup lost its retained generation blocker.");
    bindingPin = decltype(bindingPin)::Failure("released", "released");
    Require(composer.Shutdown(bindingState) && bindingState.Empty(), "Bind cleanup did not resume.");
    Require(::unsetenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE") == 0, "Could not restore resource fixture environment.");
}

void TestStartupShutdownWaitsForPhysicalRetirement(
    const std::filesystem::path& first) {
    for (const char* fault : {"retire_close", "retire_shadow"}) {
        const auto serial = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() /
                                  ("tye-stop-physical-" + serial));
        const auto source = directory.Path / first.filename();
        CopyModule(first, source);
        WriteManifest(directory.Path / "module.json", source.filename().string());
        EventLog events;
        ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        WorldManager worlds(events);
        RuntimeStartupComposer composer(modules, worlds, events);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = directory.Path / "module.json",
        });
        Require(static_cast<bool>(loaded), "Could not load Stop closure fixture.");
        RuntimeStartupState state;
        state.Modules.push_back(loaded.Value());
        state.ModulesById.emplace("fixture", loaded.Value());
        Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE", fault, 1) == 0,
                "Could not inject Stop physical blocker.");
        const auto stopped = composer.Shutdown(state);
        const auto retried = composer.Shutdown(state);
        Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
                "Could not clear Stop physical blocker.");
        Require(!stopped && !retried && !modules.IsLoaded(loaded.Value()) &&
                    state.Modules.size() == 1 && state.ModulesById.size() == 1 &&
                    events.Count("module.module_unloaded") == 0,
                "Stop discarded its root ownership before physical retirement completed.");
        Require(composer.Shutdown(state) && state.Empty() &&
                    events.Count("module.module_unloaded") == 1 &&
                    CountRegularFiles(directory.Path / "shadow") == 0,
                "Stop did not resume the committed physical retirement exactly once.");
        Require(composer.Shutdown(state) && events.Count("module.module_unloaded") == 1,
                "Repeated Stop duplicated physical retirement.");
    }
}

void TestLifecycleIdentityExhaustion(const std::filesystem::path& first) {
    using module_manager_test::LifecycleIdentity;
    for (const auto kind : {LifecycleIdentity::Change, LifecycleIdentity::UnloadPreflight,
                            LifecycleIdentity::Retirement}) {
        const auto serial = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() /
                                  ("tye-lifecycle-identity-" + serial));
        CopyModule(first, directory.Path / first.filename());
        WriteManifest(directory.Path / "module.json", first.filename().string());
        EventLog events;
        ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false, .ManifestPath = directory.Path / "module.json",
        });
        constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
        Require(loaded && module_manager_test::SetNextLifecycleIdentityForTest(
                    modules, loaded.Value(), kind, maximum - 1),
                "Could not seed lifecycle identity exhaustion.");
        for (std::uint64_t index = 0; index < 4; ++index) {
            if (kind == LifecycleIdentity::Change) {
                auto request = modules.PrepareReload(loaded.Value());
                if (index < 2) {
                    Require(request && request.Value().RequestGeneration() == maximum - 1 + index,
                            "Change identity did not issue its last two values.");
                    modules.CancelReload(request.Value());
                } else {
                    Require(!request && modules.IsActive(loaded.Value()),
                            "Exhausted change identity resurrected or changed active state.");
                }
            } else {
                auto request = modules.PrepareUnload(loaded.Value());
                if (index < 2) {
                    Require(static_cast<bool>(request), "Final unload identity was not issued.");
                    if (kind == LifecycleIdentity::UnloadPreflight)
                        Require(request.Value().PreflightGeneration() == maximum - 1 + index,
                                "Unload preflight identity wrapped early.");
                    modules.CancelUnload(request.Value());
                } else {
                    Require(!request && modules.IsActive(loaded.Value()),
                            "Exhausted unload identity resurrected or closed admission.");
                }
            }
        }
    }
}

void MeasureCleanupRegistryScans() {
    using Clock = std::chrono::steady_clock;
    constexpr std::size_t iterations = 1000;
    for (const std::size_t population : {1u, 16u, 64u, 256u}) {
        auto ready = std::make_shared<bool>(false);
        const auto reap = +[](const std::shared_ptr<void>& state) noexcept {
            return *static_cast<const bool*>(state.get());
        };
        for (std::size_t index = 0; index < population; ++index) {
            auto reservation = module_manager_test::ReserveCleanupSlotForTesting();
            Require(module_manager_test::TransferCleanupSlotForTesting(reservation, ready, reap),
                    "Measurement could not reserve its bounded population.");
        }
        std::uint64_t snapshotTotal = 0, snapshotMax = 0, pumpTotal = 0, pumpMax = 0;
        for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
            const auto begin = Clock::now();
            const auto snapshot = ModuleManager::ProcessCleanupDiagnosticSnapshot();
            const auto middle = Clock::now();
            module_manager_test::NotifyRetainedModuleCleanupForTesting();
            const auto end = Clock::now();
            Require(snapshot.Retained == population, "Measurement changed retained population.");
            const auto snapshotNs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(middle - begin).count());
            const auto pumpNs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - middle).count());
            snapshotTotal += snapshotNs;
            pumpTotal += pumpNs;
            snapshotMax = std::max(snapshotMax, snapshotNs);
            pumpMax = std::max(pumpMax, pumpNs);
        }
        *ready = true;
        module_manager_test::NotifyRetainedModuleCleanupForTesting();
        Require(ModuleManager::ProcessCleanupDiagnosticSnapshot().Entries.empty(), "Measurement did not release its slots.");
        std::cout << "cleanup_scan population=" << population << " iterations=" << iterations
                  << " snapshot_mean_ns=" << snapshotTotal / iterations << " snapshot_max_ns=" << snapshotMax
                  << " pump_mean_ns=" << pumpTotal / iterations << " pump_max_ns=" << pumpMax << '\n';
    }
}

void TestCleanupCapacityAndGeneration(const std::filesystem::path& first) {
    const auto initial = ModuleManager::ProcessCleanupDiagnosticSnapshot();
    Require(initial.Capacity == 256 && initial.Entries.empty() && initial.Burned == 0,
            "Capacity test requires its isolated process registry.");
    std::vector<std::shared_ptr<void>> reservations;
    for (std::size_t index = 0; index < 255; ++index) {
        reservations.push_back(module_manager_test::ReserveCleanupSlotForTesting());
        Require(reservations.back() != nullptr, "A legal cleanup reservation was refused before capacity.");
    }
    const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-cleanup-capacity-" + serial));
    CopyModule(first, directory.Path / first.filename());
    WriteManifest(directory.Path / "module.json", first.filename().string());
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto request = ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false, .ManifestPath = directory.Path / "module.json",
    };
    auto loaded = modules.LoadDefinitions(request);
    Require(loaded && ModuleManager::ProcessCleanupDiagnosticSnapshot().Reserved == 256,
            "The final available cleanup slot did not admit a real DSO.");
    const auto full = modules.DiagnosticSnapshot();
    const auto& covered = full.ProcessCleanup.Entries.back();
    Require(covered.EstimatedBytes > 0 && covered.UncoveredEstimatedBytes == 0 &&
                covered.CoveredEstimatedBytes >= covered.EstimatedBytes,
            "The admitted ABI15 generation lost its required Host budget coverage.");
    auto budgetResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(budgetResult), "Could not create rejected admission budget.");
    auto budget = std::move(budgetResult).Value();
    ModuleManager rejectedModules(events, budget.get());
    rejectedModules.BindResourceManager(resources);
    request.ShadowDirectory = directory.Path / "rejected-shadow";
    Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE", "load_wrapper", 1) == 0,
            "Could not arm pre-DSO boundary probe.");
    const auto rejected = rejectedModules.LoadDefinitions(request);
    Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0, "Could not clear pre-DSO probe.");
    const auto after = ModuleManager::ProcessCleanupDiagnosticSnapshot();
    Require(!rejected && rejected.GetError().Code() == "module.retained_cleanup_capacity_exhausted" &&
                after.Reserved == 256 && after.CapacityFailures == full.ProcessCleanup.CapacityFailures + 1 &&
                CountRegularFiles(request.ShadowDirectory) == 0 &&
                rejectedModules.DiagnosticSnapshot().Modules.empty() &&
                budget->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Module)].ChargedBytes == 0,
            "257th generation crossed the wrapper/DSO boundary or retained partial admission state.");
    reservations.pop_back();
    auto retry = rejectedModules.LoadDefinitions(request);
    Require(retry && rejectedModules.ShutdownModuleAtEpochBoundary(retry.Value()),
            "Capacity recovery failed to admit and physically retire a real DSO.");
    Require(static_cast<bool>(modules.ShutdownModuleAtEpochBoundary(loaded.Value())), "Capacity fixture failed to retire.");
    reservations.clear();
    Require(ModuleManager::ProcessCleanupDiagnosticSnapshot().Entries.empty(), "Capacity test leaked a reservation.");

    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    Require(module_manager_test::SetFreeCleanupSlotGenerationForTesting(0, maximum - 1), "Could not seed slot exhaustion.");
    auto penultimate = module_manager_test::ReserveCleanupSlotForTesting();
    Require(penultimate && ModuleManager::ProcessCleanupDiagnosticSnapshot().Entries.front().SlotGeneration == maximum - 1,
            "Slot skipped its penultimate generation.");
    penultimate.reset();
    auto last = module_manager_test::ReserveCleanupSlotForTesting();
    const auto finalSlot = ModuleManager::ProcessCleanupDiagnosticSnapshot();
    Require(last && finalSlot.Entries.front().SlotGeneration == maximum, "Final slot generation was not admitted.");
    auto state = std::make_shared<int>(7);
    std::weak_ptr<int> lifetime = state;
    const auto reap = +[](const std::shared_ptr<void>&) noexcept { return true; };
    Require(module_manager_test::TransferCleanupSlotForTesting(last, state, reap) &&
                !module_manager_test::TransferCleanupSlotForTesting(last, state, reap),
            "Cleanup transfer was not exactly once.");
    state.reset();
    modules.DrainCommittedRetirements();
    Require(lifetime.expired() && ModuleManager::ProcessCleanupDiagnosticSnapshot().Burned == 1,
            "Final generation did not reap and permanently burn its slot.");
    auto next = module_manager_test::ReserveCleanupSlotForTesting();
    last.reset(); // Stale observer cannot release a new owner's reservation.
    const auto nextSnapshot = ModuleManager::ProcessCleanupDiagnosticSnapshot();
    Require(next && nextSnapshot.Reserved == 1 && nextSnapshot.Entries.front().Slot != 0 &&
                !module_manager_test::SetFreeCleanupSlotGenerationForTesting(0, maximum),
            "Exhausted slot revived or a stale observer released another owner.");
    next.reset();
}

void TestRetainedCleanupProductionDiagnostics(const std::filesystem::path& first) {
    for (const auto* failure : {"retire_close", "retire_shadow"}) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-cleanup-diagnostic-" + serial));
        CopyModule(first, directory.Path / first.filename());
        WriteManifest(directory.Path / "module.json", first.filename().string());
        auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(static_cast<bool>(created), "Could not create cleanup diagnostic budget.");
        auto budget = std::move(created).Value();
        EventLog events;
        ResourceManager resources(events, budget.get());
        auto modules = std::make_unique<ModuleManager>(events, budget.get());
        modules->BindResourceManager(resources);
        const auto before = ModuleManager::ProcessCleanupDiagnosticSnapshot();
        auto loaded = modules->LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false, .ManifestPath = directory.Path / "module.json",
        });
        Require(static_cast<bool>(loaded), "Could not load cleanup diagnostic module.");
        const auto owner = ModuleGenerationOwner{loaded.Value(), 1};
        const auto active = modules->DiagnosticSnapshot();
        const auto found = std::find_if(active.ProcessCleanup.Entries.begin(), active.ProcessCleanup.Entries.end(),
            [&](const auto& entry) { return entry.Owner == owner && entry.LastPhase == ModuleCleanupPhase::Loaded; });
        Require(found != active.ProcessCleanup.Entries.end(), "Production diagnostic omitted generation cleanup reservation.");
        const auto slot = found->Slot;
        const auto generation = found->SlotGeneration;
        Require(found->EstimatedBytes > 0 && found->CoveredEstimatedBytes == found->EstimatedBytes &&
                    found->UncoveredEstimatedBytes == 0 && found->OpaqueAdmissionBytes > 0 && found->ExternalBytesUnknown,
                "Cleanup diagnostic misreported budget coverage as measured external memory.");
        Require(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE", failure, 1) == 0,
                "Could not inject cleanup diagnostic blocker.");
        const auto stopped = modules->ShutdownModuleAtEpochBoundary(loaded.Value());
        const auto blocked = modules->DiagnosticSnapshot();
        Require(!stopped && blocked.Modules.empty(), "Physical cleanup blocker changed logical publication retirement.");
        modules.reset();
        const auto retained = ModuleManager::ProcessCleanupDiagnosticSnapshot();
        const auto entry = std::find_if(retained.Entries.begin(), retained.Entries.end(), [&](const auto& record) {
            return record.Slot == slot && record.SlotGeneration == generation;
        });
        Require(entry != retained.Entries.end() && entry->Owner == owner && entry->Retained &&
                    retained.Retained == before.Retained + 1 &&
                    entry->LastPhase == (std::string_view(failure) == "retire_close"
                        ? ModuleCleanupPhase::LibraryClose : ModuleCleanupPhase::ShadowRemoval) &&
                    entry->CoveredEstimatedBytes == found->CoveredEstimatedBytes,
                "Retained handoff lost exact slot owner, physical phase, or budget evidence.");
        Require(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0, "Could not clear diagnostic blocker.");
        ModuleManager pump(events);
        pump.DrainCommittedRetirements();
        const auto reaped = ModuleManager::ProcessCleanupDiagnosticSnapshot();
        Require(reaped.Retained == before.Retained &&
                    std::none_of(reaped.Entries.begin(), reaped.Entries.end(), [&](const auto& record) {
                        return record.Slot == slot && record.SlotGeneration == generation;
                    }) && budget->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Module)].ChargedBytes == 0,
                "Production pump retained reaped slot evidence or its budget reservation.");
    }
}

void TestModuleGenerationBudgetLifetime(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-budget-" + serial));
    const auto source = directory.Path / first.filename();
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(created),
            "Could not create the Module budget fixture.");
    auto budget = std::move(created).Value();
    const auto moduleBudget = BudgetSubsystemIndex(BudgetSubsystem::Module);
    EventLog events;
    ResourceManager resources(events, budget.get());
    ModuleManager modules(events, budget.get());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded),
            "The budgeted runtime module did not load.");
    const auto initialCharge =
        budget->Snapshot().Subsystems[moduleBudget].ChargedBytes;
    Require(initialCharge > 0,
            "A resident module generation did not retain its budget charge.");

    auto oldGeneration = modules.AcquireGeneration(
        ModuleGenerationOwner{loaded.Value(), 1});
    CopyModule(second, source);
    auto reload = modules.PrepareReload(loaded.Value());
    Require(reload && modules.PreflightReload(reload.Value()) &&
                modules.CommitReload(reload.Value()),
            "The budgeted module reload could not commit.");
    const auto peakCharge =
        budget->Snapshot().Subsystems[moduleBudget].ChargedBytes;
    Require(peakCharge > initialCharge,
            "Candidate and retiring module generations did not retain their peak charge.");
    modules.DrainCommittedRetirements();
    Require(budget->Snapshot().Subsystems[moduleBudget].ChargedBytes ==
                peakCharge,
            "A retained old-generation lease released the module budget before physical retirement.");

    oldGeneration = decltype(oldGeneration)::Failure("released", "released");
    modules.DrainCommittedRetirements();
    const auto preferredCharge =
        budget->Snapshot().Subsystems[moduleBudget].ChargedBytes;
    Require(preferredCharge > 0 && preferredCharge < peakCharge,
            "Physical generation retirement did not release exactly the old resident charge.");
    Require(modules.RetireReload(reload.Value()),
            "The public reload handle did not acknowledge completed retirement.");

    auto unload = modules.PrepareUnload(loaded.Value());
    Require(unload && modules.CommitUnloadAtEpochBoundary(unload.Value()),
            "The budgeted module unload could not commit.");
    modules.DrainCommittedRetirements();
    Require(CountRegularFiles(shadow) == 0 &&
        budget->Snapshot().Subsystems[moduleBudget].ChargedBytes > 0 &&
        budget->Snapshot().Subsystems[moduleBudget].ChargedBytes < preferredCharge,
        "Retained immutable metadata must stay charged after physical DSO retirement.");
    reload = decltype(reload)::Failure("released", "released");
    Require(budget->Snapshot().Subsystems[moduleBudget].ChargedBytes == 0,
            "Module budget charge survived the final immutable metadata owner.");

    auto rejectingConfig = BudgetLedgerConfig::Defaults();
    rejectingConfig.OpaqueModuleAdmissionCharge =
        rejectingConfig.Subsystems[moduleBudget].AdmissionLimit + 1;
    auto rejectingBudget = BudgetLedger::Create(rejectingConfig);
    Require(static_cast<bool>(rejectingBudget),
            "Could not create the rejecting Module budget fixture.");
    ResourceManager rejectedResources(events, rejectingBudget.Value().get());
    ModuleManager rejectedModules(events, rejectingBudget.Value().get());
    rejectedModules.BindResourceManager(rejectedResources);
    CopyModule(first, source);
    auto rejected = rejectedModules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "rejected-shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "budget.admission_limit_exceeded" &&
                rejectingBudget.Value()
                        ->Snapshot()
                        .Subsystems[moduleBudget]
                        .ChargedBytes == 0,
            "Module budget rejection retained a partial charge or loaded the DSO.");
}

void TestRetainedCleanupClaimIsolationAndDestroyOwnership(
    const std::filesystem::path& statefulLibrary) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-retained-cleanup-claim-" + serial));
    const auto source = directory.Path / statefulLibrary.filename();
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(statefulLibrary, source);
    WriteManifest(
        manifest, source.filename().string(),
        "test.runtime.fixture.state");

    const auto before =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleDestroyProbe destroyProbe{
        .ExpectedThread = std::this_thread::get_id(),
        .ExpectedOwner = ModuleGenerationOwner{{0, 0}, 0},
    };
    ScopedModuleDestroyProbe observeDestroy(destroyProbe);

    Require(::setenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                "retire_close", 1) == 0,
            "Could not enable retained-generation close failure.");
    {
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
        Require(static_cast<bool>(loaded),
                "Could not load the retained cleanup claim fixture.");
        destroyProbe.ExpectedOwner = ModuleGenerationOwner{loaded.Value(), 1};
    }
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not disable retained-generation close failure.");

    const auto retained =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    Require(
        retained.Resident == before.Resident + 1 &&
            retained.Retained == before.Retained + 1 &&
            retained.Reserved == before.Reserved &&
            retained.Claimed == before.Claimed &&
            CountRegularFiles(shadow) == 1 &&
            destroyProbe.Calls.load(std::memory_order_acquire) == 1 &&
            !destroyProbe.Mismatch.load(std::memory_order_acquire),
        "Lifecycle-owner shutdown did not retain one physically blocked generation after exactly one owner-thread Destroy.");

    bool secondReturnedBeforeRelease = false;
    std::size_t claimEntries = 0;
    module_manager_test::RetainedModuleCleanupSnapshot duringClaim;
    {
        ScopedRetainedCleanupClaimBarrier barrier;
        std::thread first([] {
            module_manager_test::NotifyRetainedModuleCleanupForTesting();
        });
        barrier.WaitUntilClaimed();

        std::atomic<bool> secondReturned{false};
        std::thread second([&] {
            module_manager_test::NotifyRetainedModuleCleanupForTesting();
            secondReturned.store(true, std::memory_order_release);
        });
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        while (!secondReturned.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        secondReturnedBeforeRelease =
            secondReturned.load(std::memory_order_acquire);
        claimEntries = barrier.Entries();
        duringClaim =
            module_manager_test::RetainedModuleCleanupSnapshotForTesting();
        barrier.Release();
        first.join();
        second.join();
    }

    const auto reaped =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    Require(
        secondReturnedBeforeRelease && claimEntries == 1 &&
            duringClaim.Claimed == before.Claimed + 1 &&
            reaped.Resident == before.Resident &&
            reaped.Reaped == before.Reaped + 1 &&
            reaped.Claimed == before.Claimed &&
            CountRegularFiles(shadow) == 0 &&
            destroyProbe.Calls.load(std::memory_order_acquire) == 1 &&
            !destroyProbe.Mismatch.load(std::memory_order_acquire),
        "Concurrent retained cleanup pumps entered one generation twice or reran module Destroy outside its lifecycle owner.");
}

void TestCandidateOwnerLifetime(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-owner-gate-" + serial));
    const auto source =
        directory.Path / ("runtime_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    std::optional<ModuleChangeCandidate> escapedReload;
    {
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "reload-shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
        Require(static_cast<bool>(loaded),
                "Could not load the escaped reload fixture.");
        CopyModule(second, source);
        auto prepared = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(prepared),
                "Could not create the escaped reload candidate.");
        escapedReload.emplace(std::move(prepared).Value());
    }
    Require(escapedReload->State() == ModuleChangeState::Cancelled,
            "ModuleManager destruction did not cancel an escaped prepared reload.");
    escapedReload.reset();

    CopyModule(first, source);
    std::optional<ModuleUnloadCandidate> escapedUnload;
    {
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "unload-shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
        Require(static_cast<bool>(loaded),
                "Could not load the escaped unload fixture.");
        auto prepared = modules.PrepareUnload(loaded.Value());
        Require(static_cast<bool>(prepared),
                "Could not create the escaped unload candidate.");
        escapedUnload.emplace(std::move(prepared).Value());
    }
    Require(escapedUnload->State() == ModuleUnloadState::Cancelled,
            "ModuleManager destruction did not cancel an escaped prepared unload.");
    escapedUnload.reset();

    CopyModule(first, source);
    const auto reloadShadow = directory.Path / "committed-reload-shadow";
    const auto retainedBeforeEscapedReload =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    std::optional<ModuleChangeCandidate> escapedCommittedReload;
    {
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = reloadShadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
        Require(static_cast<bool>(loaded),
                "Could not load the escaped committed reload fixture.");
        CopyModule(second, source);
        auto prepared = modules.PrepareReload(loaded.Value());
        Require(prepared && modules.PreflightReload(prepared.Value()) &&
                    modules.CommitReload(prepared.Value()),
                "Could not commit the escaped reload candidate.");
        escapedCommittedReload.emplace(std::move(prepared).Value());
    }
    const auto retainedEscapedReload =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    Require(escapedCommittedReload->State() == ModuleChangeState::Retired &&
                CountRegularFiles(reloadShadow) == 1 &&
                retainedEscapedReload.Resident ==
                    retainedBeforeEscapedReload.Resident + 1,
            "ModuleManager destruction did not retire the escaped committed reload registry record.");
    escapedCommittedReload.reset();
    module_manager_test::NotifyRetainedModuleCleanupForTesting();
    const auto retainedAfterRelease =
        module_manager_test::RetainedModuleCleanupSnapshotForTesting();
    Require(
        CountRegularFiles(reloadShadow) == 1 &&
            retainedAfterRelease.Resident == retainedEscapedReload.Resident &&
            retainedAfterRelease.Reaped == retainedEscapedReload.Reaped,
        "A last-owner release without a lifecycle owner did not remain an explicit process-retained blocker.");

    CopyModule(first, source);
    const auto unloadShadow = directory.Path / "committed-unload-shadow";
    const auto unloadEvents = events.Count("module.module_unloaded");
    std::optional<ModuleUnloadCandidate> escapedCommittedUnload;
    {
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = unloadShadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
        Require(static_cast<bool>(loaded),
                "Could not load the escaped committed unload fixture.");
        auto prepared = modules.PrepareUnload(loaded.Value());
        Require(prepared &&
                    modules.CommitUnloadAtEpochBoundary(prepared.Value()),
                "Could not commit the escaped unload candidate.");
        escapedCommittedUnload.emplace(std::move(prepared).Value());
    }
    Require(escapedCommittedUnload->State() == ModuleUnloadState::Retired &&
                CountRegularFiles(unloadShadow) == 0 &&
                events.Count("module.module_unloaded") == unloadEvents + 1,
            "ModuleManager destruction did not retire the escaped committed unload exactly once.");
    escapedCommittedUnload.reset();
    Require(events.Count("module.module_unloaded") == unloadEvents + 1,
            "Releasing an escaped committed unload retired it twice.");
}

void TestCandidateDestructionDefersToLifecycleOwner(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-candidate-owner-thread-" + serial));
    const auto source = directory.Path / first.filename();
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(first, source);
    WriteManifest(
        manifest, source.filename().string(), "test.runtime.fixture.state");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded),
            "Could not load the candidate owner-thread fixture.");
    CopyModule(second, source);
    auto prepared = modules.PrepareReload(loaded.Value());
    Require(static_cast<bool>(prepared),
            "Could not prepare the candidate owner-thread fixture.");

    ModuleDestroyProbe probe{
        .ExpectedThread = std::this_thread::get_id(),
        .ExpectedOwner = prepared.Value().CandidateOwner(),
    };
    {
        ScopedModuleDestroyProbe observeDestroy(probe);
        std::thread releaser(
            [candidate = std::move(prepared).Value()]() mutable {});
        releaser.join();
        Require(
            probe.Calls.load(std::memory_order_acquire) == 0 &&
                CountRegularFiles(shadow) == 2,
            "A candidate destructor ran module Destroy on its release thread.");
        modules.DrainCommittedRetirements();
        Require(
            probe.Calls.load(std::memory_order_acquire) == 1 &&
                !probe.Mismatch.load(std::memory_order_acquire) &&
                !modules.HasPendingReload(loaded.Value()) &&
                CountRegularFiles(shadow) == 1,
            "The lifecycle owner did not consume the abandoned candidate signal exactly once.");
    }
    Require(static_cast<bool>(modules.UnloadAtEpochBoundary(loaded.Value())),
            "Could not unload after the candidate owner-thread regression.");
}

void TestGenerationPinReleaseSignalsLifecycleOwner(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    {
        EventLog events;
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        auto registered = modules.RegisterHostGeneration(
            "test.module.host_generation_pin");
        auto retained = registered
                            ? modules.AcquireGeneration(registered.Value())
                            : Result<ModuleGenerationLease>::Failure(
                                  "not_registered", "not registered");
        Require(registered && retained,
                "A Host-generated module without a DSO generation could not issue a lifetime lease.");
    }
    const auto requirement = CapabilityRequirement{
        RuntimeModuleFixtureApi::TyeCapabilityId,
        RuntimeModuleFixtureApi::TyeCapabilityVersion,
        sizeof(RuntimeModuleFixtureApi),
        RuntimeModuleFixtureApi::TyeCapabilityContractHash,
    };
    const auto exercise = [&]<typename Acquire, typename Release>(
                              std::string_view label,
                              std::size_t expectedExternalLeases,
                              Acquire acquire,
                              Release release) {
        const auto serial = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(
            std::filesystem::temp_directory_path() /
            ("tye-module-generation-pin-" + std::string(label) + "-" +
             serial));
        const auto source = directory.Path / first.filename();
        const auto manifest = directory.Path / "module.json";
        const auto shadow = directory.Path / "shadow";
        CopyModule(first, source);
        WriteManifest(manifest, source.filename().string());

        EventLog events;
        ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        LifecycleWakeProbe wake;
        modules.BindLifecycleRetirementWake(&wake, &RecordLifecycleWake);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
        Require(static_cast<bool>(loaded),
                "Could not load generation pin fixture " +
                    std::string(label) + ".");
        const ModuleGenerationOwner oldOwner{loaded.Value(), 1};
        auto pin = acquire(modules, loaded.Value(), oldOwner);
        Require(static_cast<bool>(pin),
                "Could not acquire generation pin " + std::string(label) +
                    ".");

        CopyModule(second, source);
        auto prepared = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(prepared),
                "Could not prepare generation pin fixture " +
                    std::string(label) + ".");
        Require(static_cast<bool>(modules.PreflightReload(prepared.Value())),
                "Could not preflight generation pin fixture " +
                    std::string(label) + ".");
        Require(
            static_cast<bool>(
                modules.MigratePreparedState(prepared.Value(), 64)),
            "Could not migrate generation pin fixture " +
                std::string(label) + ".");
        Require(modules.CommitReload(prepared.Value()),
                "Could not commit generation pin fixture " +
                    std::string(label) + ".");
        Require(
            !modules.RetireReload(prepared.Value()),
            "A live generation pin did not block physical retirement for " +
                std::string(label) + ".");
        const auto pinnedResidents =
            modules.SnapshotResidentGenerations(loaded.Value());
        Require(
            pinnedResidents.size() == 2 &&
                pinnedResidents.front().ExternalLeases ==
                    expectedExternalLeases,
            "Generation pin " + std::string(label) + " reported " +
                std::to_string(
                    pinnedResidents.empty()
                        ? std::numeric_limits<std::size_t>::max()
                        : pinnedResidents.front().ExternalLeases) +
                " external lease(s), expected " +
                std::to_string(expectedExternalLeases) + ".");

        std::thread releaser([&] { release(pin); });
        releaser.join();
        Require(
            wake.Calls.load(std::memory_order_acquire) != 0 &&
                CountRegularFiles(shadow) == 2,
            "Final pin release failed to signal or retired module code on its release thread for " +
                std::string(label) + ".");
        const auto releasedResidents =
            modules.SnapshotResidentGenerations(loaded.Value());
        Require(
            releasedResidents.size() == 2 &&
                releasedResidents.front().ExternalLeases == 0 &&
                releasedResidents.front().StrongReferences <= 2,
            "Final pin release preserved " +
                std::to_string(
                    releasedResidents.empty()
                        ? std::numeric_limits<std::size_t>::max()
                        : releasedResidents.front().ExternalLeases) +
                " external lease(s) and " +
                std::to_string(
                    releasedResidents.empty()
                        ? std::numeric_limits<std::size_t>::max()
                        : releasedResidents.front().StrongReferences) +
                " strong reference(s) for " + std::string(label) + ".");
        modules.DrainCommittedRetirements();
        Require(
            prepared.Value().State() == ModuleChangeState::Retired &&
                CountRegularFiles(shadow) == 1,
            "The lifecycle owner did not retire the final released pin for " +
                std::string(label) + ".");
        Require(modules.RetireReload(prepared.Value()) &&
                    modules.UnloadAtEpochBoundary(loaded.Value()),
                "Could not finish generation pin fixture " +
                    std::string(label) + ".");
        modules.BindLifecycleRetirementWake(nullptr, nullptr);
    };

    exercise(
        "external",
        1,
        [](ModuleManager& modules, ModuleHandle module, ModuleGenerationOwner) {
            return modules.AcquireGeneration(module);
        },
        [](auto& pin) {
            pin = std::remove_reference_t<decltype(pin)>::Failure(
                "released", "released");
        });
    exercise(
        "definition",
        0,
        [](ModuleManager& modules, ModuleHandle module, ModuleGenerationOwner) {
            return modules.AcquireDefinition(module);
        },
        [](auto& pin) {
            pin = std::remove_reference_t<decltype(pin)>::Failure(
                "released", "released");
        });
    exercise(
        "owner-capability",
        0,
        [&](ModuleManager& modules, ModuleHandle, ModuleGenerationOwner owner) {
            return modules.Capabilities().AcquireDataForOwner(
                requirement, owner);
        },
        [](auto& pin) {
            pin = std::remove_reference_t<decltype(pin)>::Failure(
                "released", "released");
        });
    exercise(
        "installed",
        0,
        [](ModuleManager& modules, ModuleHandle module, ModuleGenerationOwner) {
            return module_manager_test::RetainInstalledGenerationForTesting(
                modules, module);
        },
        [](auto& pin) { pin.reset(); });
}

void TestUnloadWaitsForInternalGenerationPins(
    const std::filesystem::path& first, const std::filesystem::path& stateful) {
    bool preserved = true;
    const auto requirement = CapabilityRequirement{
        RuntimeModuleFixtureApi::TyeCapabilityId, RuntimeModuleFixtureApi::TyeCapabilityVersion,
        sizeof(RuntimeModuleFixtureApi), RuntimeModuleFixtureApi::TyeCapabilityContractHash};
    const auto exercise = [&]<typename Acquire, typename Release>(std::string_view label, Acquire acquire, Release release) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-unload-internal-pin-" + std::string(label) + "-" + serial));
        const bool hasInstance = label != "owner-capability";
        const auto& library = hasInstance ? stateful : first;
        const auto source = directory.Path / library.filename();
        const auto manifest = directory.Path / "module.json";
        const auto shadow = directory.Path / "shadow";
        CopyModule(library, source);
        WriteManifest(manifest, source.filename().string(), hasInstance ? "test.runtime.fixture.state" : "test.runtime.fixture");
        EventLog events;
        ResourceManager resources(events, test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
        Require(static_cast<bool>(loaded), "Could not load internal unload pin fixture.");
        const ModuleGenerationOwner owner{loaded.Value(), 1};
        ModuleDestroyProbe probe{std::this_thread::get_id(), owner};
        ScopedModuleDestroyProbe observe(probe);
        auto pin = acquire(modules, loaded.Value(), owner);
        Require(static_cast<bool>(pin), "Could not acquire internal unload pin " + std::string(label));
        const auto residents = modules.SnapshotResidentGenerations(loaded.Value());
        Require(residents.size() == 1 && residents.front().ExternalLeases == 0,
            "Internal unload pin must exercise zero external lease accounting.");
        auto candidate = modules.PrepareUnload(loaded.Value());
        Require(candidate && modules.CommitUnloadAtEpochBoundary(candidate.Value()), "Could not commit pinned unload.");
        modules.RetireUnload(candidate.Value());
        modules.DrainCommittedRetirements();
        const auto blocked = modules.ShutdownModuleAtEpochBoundary(loaded.Value());
        const bool held = candidate.Value().State() == ModuleUnloadState::Committed &&
            CountRegularFiles(shadow) == 1 && probe.Calls.load(std::memory_order_acquire) == 0 &&
            !blocked && blocked.GetError().Code() == "module.shutdown_retirement_blocked";
        if (!held) std::cerr << "unload retired a live internal generation pin, kind=" << label << '\n';
        preserved &= held;
        std::thread releaser([&] { release(pin); });
        releaser.join();
        preserved &= probe.Calls.load(std::memory_order_acquire) == 0;
        modules.DrainCommittedRetirements();
        Require(candidate.Value().State() == ModuleUnloadState::Retired && CountRegularFiles(shadow) == 0 &&
            probe.Calls.load(std::memory_order_acquire) == static_cast<std::size_t>(hasInstance) && !probe.Mismatch.load(std::memory_order_acquire) &&
            modules.ShutdownModuleAtEpochBoundary(loaded.Value()),
            "Last internal pin must retire its unload exactly once on the original lifecycle owner.");
        modules.RetireUnload(candidate.Value());
        modules.DrainCommittedRetirements();
        Require(probe.Calls.load(std::memory_order_acquire) == static_cast<std::size_t>(hasInstance), "Pinned unload repeated instance Destroy.");
    };
    const auto releaseResult = [](auto& pin) { pin = std::remove_reference_t<decltype(pin)>::Failure("released", "released"); };
    exercise("definition", [](ModuleManager& modules, ModuleHandle module, ModuleGenerationOwner) {
        return modules.AcquireDefinition(module);
    }, releaseResult);
    exercise("owner-capability", [&](ModuleManager& modules, ModuleHandle, ModuleGenerationOwner owner) {
        return modules.Capabilities().AcquireDataForOwner(requirement, owner);
    }, releaseResult);
    exercise("resource-snapshot", [](ModuleManager& modules, ModuleHandle, ModuleGenerationOwner owner) {
        return modules.ResourceCodeOwner(owner).Pin(ResourceCodeUse::Snapshot);
    }, releaseResult);
    exercise("installed", [](ModuleManager& modules, ModuleHandle module, ModuleGenerationOwner) {
        return module_manager_test::RetainInstalledGenerationForTesting(modules, module);
    }, [](auto& pin) { pin.reset(); });
    Require(preserved, "Unload ignored a live internal generation pin or destroyed on its foreign last release.");
}

void TestCancelledCandidateKeepsExactCapabilityPin(const std::filesystem::path& first) {
    const CapabilityRequirement requirement{RuntimeModuleFixtureApi::TyeCapabilityId,
        RuntimeModuleFixtureApi::TyeCapabilityVersion, sizeof(RuntimeModuleFixtureApi),
        RuntimeModuleFixtureApi::TyeCapabilityContractHash};
    bool preserved = true;
    for (unsigned mode = 0; mode != 4; ++mode) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-cancelled-exact-pin-" + serial));
        const auto source = directory.Path / first.filename();
        const auto shadow = directory.Path / "shadow";
        const auto manifest = directory.Path / "module.json";
        CopyModule(first, source);
        WriteManifest(manifest, source.filename().string());
        EventLog events;
        ResourceManager resources(events, test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
        Require(static_cast<bool>(loaded), "Could not load exact candidate pin fixture.");
        auto candidate = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(candidate), "Could not prepare exact candidate pin fixture.");
        const auto owner = candidate.Value().CandidateOwner();
        auto pin = modules.Capabilities().AcquireDataForOwner(requirement, owner);
        Require(pin && pin.Value().Owner == owner && pin.Value().Lifetime,
            "An exact prepared Candidate capability must remain available.");
        std::shared_ptr<const void> external;
        if (mode == 3) external = candidate.Value().CodeLifetime();
        if (mode == 1) {
            auto successor = modules.PrepareReload(loaded.Value());
            Require(successor && candidate.Value().State() == ModuleChangeState::Superseded,
                "Could not supersede the exact candidate fixture.");
            modules.CancelReload(successor.Value());
            candidate = Result<ModuleChangeCandidate>::Failure("released", "released");
        } else modules.CancelReload(candidate.Value());
        modules.DrainCommittedRetirements();
        modules.DrainCommittedRetirements();
        const bool held = CountRegularFiles(shadow) == 2;
        auto late = modules.Capabilities().AcquireDataForOwner(requirement, owner);
        const bool stillResident = late && late.Value().Owner == owner && late.Value().Lifetime;
        if (!held || !stillResident) std::cerr << "cancelled candidate lost its internal credential, mode=" << mode << '\n';
        preserved &= held && stillResident;
        if (mode >= 2) {
            Require(static_cast<bool>(modules.UnloadAtEpochBoundary(loaded.Value())),
                "Cancelled candidate pin must not prevent the unrelated Preferred unload.");
            auto blocked = modules.ShutdownModuleAtEpochBoundary(loaded.Value());
            const bool rootHeld = !blocked && blocked.GetError().Code() == "module.shutdown_retirement_blocked" &&
                CountRegularFiles(shadow) == 1;
            if (!rootHeld) std::cerr << "root shutdown lost cancelled candidate cleanup, mode=" << mode << '\n';
            preserved &= rootHeld;
        }
        // Inspect ownership only; never call or dereference a cancelled table.
        std::thread releaser([&] {
            pin = Result<CapabilityLeaseData>::Failure("released", "released");
            late = Result<CapabilityLeaseData>::Failure("released", "released");
            external.reset();
        });
        releaser.join();
        preserved &= CountRegularFiles(shadow) == (mode < 2 ? 2u : 1u);
        modules.DrainCommittedRetirements();
        modules.DrainCommittedRetirements();
        Require(CountRegularFiles(shadow) == (mode < 2 ? 1u : 0u),
            "Original owner did not retire the cancelled candidate after its last exact credential returned.");
        Require(!modules.Capabilities().AcquireDataForOwner(requirement, owner),
            "Retired candidate registry accepted another exact credential.");
        Require(static_cast<bool>(modules.ShutdownModuleAtEpochBoundary(loaded.Value())),
            "Exact candidate cleanup did not return its module root.");
        Require(CountRegularFiles(shadow) == 0, "Exact candidate cleanup left a generation shadow after shutdown.");
    }
    Require(preserved, "Cancelled candidate did not preserve its exact internal credential or original cleanup owner.");
}

void TestClaimedRetirementClosesExactCapabilityAdmission(const std::filesystem::path& first) {
    bool protectedRetirement = true;
    const CapabilityRequirement requirement{RuntimeModuleFixtureApi::TyeCapabilityId,
        RuntimeModuleFixtureApi::TyeCapabilityVersion, sizeof(RuntimeModuleFixtureApi),
        RuntimeModuleFixtureApi::TyeCapabilityContractHash};
    for (bool usePump : {false, true}) {
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-claimed-exact-pin-" + serial));
        const auto source = directory.Path / first.filename();
        const auto shadow = directory.Path / "shadow";
        const auto manifest = directory.Path / "module.json";
        CopyModule(first, source); WriteManifest(manifest, source.filename().string());
        EventLog events;
        ResourceManager resources(events, test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
        Require(static_cast<bool>(loaded), "Could not load claimed exact capability fixture.");
        auto candidate = modules.PrepareReload(loaded.Value());
        Require(candidate && modules.PreflightReload(candidate.Value()) && modules.CommitReload(candidate.Value()),
            "Could not publish claimed exact capability fixture.");
        auto late = Result<CapabilityLeaseData>::Failure("not_queried", "not queried");
        bool retired = false;
        {
            ScopedRetirementClaimBarrier barrier;
            std::thread retirement([&] {
                if (usePump) modules.DrainCommittedRetirements();
                else retired = modules.RetireReload(candidate.Value());
            });
            barrier.WaitUntilClaimed();
            late = modules.Capabilities().AcquireDataForOwner(requirement, candidate.Value().PreviousOwner());
            barrier.Release();
            retirement.join();
        }
        if (usePump) retired = candidate.Value().State() == ModuleChangeState::Retired;
        const bool safe = late ? !retired && CountRegularFiles(shadow) == 2
            : late.GetError().Code() == "module.capability_generation_stale" && retired && CountRegularFiles(shadow) == 1;
        if (!safe) std::cerr << "late exact credential crossed a retirement claim, pump=" << usePump << '\n';
        protectedRetirement &= safe;
        // Do not call or dereference a table whose lifetime the old code violated.
        late = Result<CapabilityLeaseData>::Failure("released", "released");
        modules.DrainCommittedRetirements();
        static_cast<void>(modules.RetireReload(candidate.Value()));
        Require(modules.ShutdownModuleAtEpochBoundary(loaded.Value()) && CountRegularFiles(shadow) == 0,
            "Claimed exact credential fixture did not clean up normally.");
    }
    Require(protectedRetirement, "A late exact capability crossed the physical retirement claim.");
}

void TestWorldCaptureChecksChangeLimitBeforeWriting(const std::filesystem::path& first) {
    struct Value { std::array<std::uint8_t, 2> Bytes{17, 23}; };
    static bool accepted = false;
    const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-world-capture-limit-" + serial));
    const auto source = directory.Path / first.filename();
    const auto manifest = directory.Path / "module.json";
    CopyModule(first, source); WriteManifest(manifest, source.filename().string());
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    WorldManager worlds(events);
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    Executor executor; Scheduler scheduler(executor, events);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) && scheduler.RegisterScopeProvider(worlds.ScopeProvider()),
        "Could not connect state-limit Scheduler.");
    RuntimeControlConfig config; config.MaxStateBytesPerChange = 1; config.MaxStateBytes = 8;
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler, config);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = manifest});
    Require(static_cast<bool>(loaded), "Could not load state-limit module.");
    auto definition = modules.AcquireDefinition(loaded.Value());
    Require(static_cast<bool>(definition), "Could not acquire state-limit definition.");
    ControlDescriptorSnapshot descriptor;
    descriptor.Type = MakeTypeId("test.capture.budget.control"); descriptor.Name = "Capture budget";
    descriptor.Scope = abi::ObjectScope::Static; descriptor.Construction = abi::ObjectConstructionKind::HostInjected;
    descriptor.Size = sizeof(Value); descriptor.Alignment = alignof(Value); descriptor.ContractHash = 0x7713u;
    descriptor.ConstructWithHost = [](void* storage, std::size_t size, const abi::ObjectHostContext*, abi::ModuleError*) noexcept -> std::uint32_t {
        if (size < sizeof(Value)) return 0; ::new (storage) Value{}; return 1;
    };
    descriptor.Destroy = [](void* storage) noexcept { static_cast<Value*>(storage)->~Value(); };
    descriptor.BindControl = [](void*, const abi::ControlBindContext*, abi::ModuleError*) noexcept -> std::uint32_t { return 1; };
    descriptor.RestoreState = &StubRestore;
    descriptor.CaptureState = [](const void* storage, abi::ObjectStateWriter* writer, abi::ModuleError*) noexcept -> std::uint32_t {
        const auto& value = *static_cast<const Value*>(storage);
        accepted = writer->Write(writer->UserData, value.Bytes.data(), value.Bytes.size()) != 0;
        return 1;
    };
    Require(worlds.AttachStaticControl({{loaded.Value(), 1}, definition.Value().ResourceHost(), descriptor,
                definition.Value().CodeLifetime()}).IsSuccess(), "Could not attach bounded capture object.");
    accepted = false;
    auto request = runtime.RequestReload(loaded.Value());
    Require(!request && request.GetError().Code() == "runtime.change_state_budget_exhausted" && modules.IsActive(loaded.Value()) &&
        static_cast<const Value*>(worlds.GetStaticOpaque(descriptor.Type))->Bytes == std::array<std::uint8_t, 2>{17, 23},
        "State limit refusal changed the original module/object or failure reason.");
    Require(worlds.RemoveStaticModuleAtEpochBoundary(loaded.Value()).IsSuccess(), "Could not remove bounded capture fixture.");
    definition = Result<ModuleDefinitionLease>::Failure("released", "released");
    Require(modules.ShutdownModuleAtEpochBoundary(loaded.Value()).IsSuccess(), "Bounded capture fixture did not return its root.");
    Require(!accepted, "World state limit was checked only after the writer accepted an oversized payload.");
}

void TestStateCapturePreservesBudgetPriority(
    const std::filesystem::path& first, const std::filesystem::path& other) {
    struct Value { std::array<std::uint8_t, 4> Bytes{1, 2, 3, 4}; std::size_t Count = 0, FirstChunk = 0; };
    struct Scenario { std::size_t Per, Total, First, Second, Chunk; const char* ErrorCode; };
    static std::size_t nextCount = 0, nextChunk = 0, attempted = 0, accepted = 0;
    const std::array scenarios{
        Scenario{2, 8, 2, 3, 0, "runtime.change_state_budget_exhausted"},
        Scenario{3, 4, 3, 2, 0, "runtime.total_state_budget_exhausted"},
        Scenario{2, 3, 2, 3, 0, "runtime.change_state_budget_exhausted"},
        Scenario{2, 4, 2, 2, 0, ""},
        Scenario{2, 3, 2, 3, 1, "runtime.change_state_budget_exhausted"},
        Scenario{2, 3, 2, 3, 2, "runtime.total_state_budget_exhausted"}};
    bool classified = true;
    for (std::size_t mode = 0; mode != scenarios.size(); ++mode) {
        const auto testCase = scenarios[mode];
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-state-budget-priority-" + serial));
        EventLog events;
        ResourceManager resources(events, test::ExplicitResourceBudget());
        WorldManager worlds(events);
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        Executor executor; Scheduler scheduler(executor, events);
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) && scheduler.RegisterScopeProvider(worlds.ScopeProvider()),
            "Could not connect state budget priority Scheduler.");
        RuntimeControlConfig config; config.MaxStateBytesPerChange = testCase.Per; config.MaxStateBytes = testCase.Total;
        RuntimeChangeCoordinator runtime(modules, worlds, scheduler, config);
        const auto load = [&](const std::filesystem::path& library, const char* id, const char* name) {
            const auto root = directory.Path / name; std::filesystem::create_directories(root);
            CopyModule(library, root / library.filename()); WriteManifest(root / "module.json", library.filename().string(), id);
            return modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = root / "module.json"});
        };
        auto a = load(first, "test.runtime.fixture", "a"); auto b = load(other, "test.runtime.fixture.other", "b");
        Require(a && b, "Could not load budget priority modules.");
        auto da = modules.AcquireDefinition(a.Value()); auto db = modules.AcquireDefinition(b.Value());
        Require(da && db, "Could not acquire budget priority definitions.");
        const auto attach = [&](ModuleHandle module, const ModuleDefinitionLease& definition, TypeId type) {
            Require(worlds.InstallStaticModuleBinding({module, 1}, definition.Descriptor(), definition.CodeLifetime()).IsSuccess(),
                "Could not establish budget priority binding.");
            ControlDescriptorSnapshot descriptor;
            descriptor.Type = type; descriptor.Name = "Budget priority"; descriptor.Scope = abi::ObjectScope::Static;
            descriptor.Construction = abi::ObjectConstructionKind::HostInjected;
            descriptor.Size = sizeof(Value); descriptor.Alignment = alignof(Value); descriptor.ContractHash = 0x7718u;
            descriptor.ConstructWithHost = [](void* storage, std::size_t size, const abi::ObjectHostContext*, abi::ModuleError*) noexcept -> std::uint32_t {
                if (size < sizeof(Value)) return 0; auto* value = ::new (storage) Value{}; value->Count = nextCount; value->FirstChunk = nextChunk; return 1;
            };
            descriptor.Destroy = [](void* storage) noexcept { static_cast<Value*>(storage)->~Value(); };
            descriptor.BindControl = [](void*, const abi::ControlBindContext*, abi::ModuleError*) noexcept -> std::uint32_t { return 1; };
            descriptor.RestoreState = &StubRestore;
            descriptor.CaptureState = [](const void* storage, abi::ObjectStateWriter* writer, abi::ModuleError*) noexcept -> std::uint32_t {
                const auto& value = *static_cast<const Value*>(storage);
                const auto write = [&](std::size_t offset, std::size_t count) {
                    attempted += count;
                    const auto result = writer->Write(writer->UserData, value.Bytes.data() + offset, count);
                    if (result) accepted += count;
                    return result;
                };
                if (!value.FirstChunk) return write(0, value.Count);
                if (!write(0, value.FirstChunk)) return 0;
                return write(value.FirstChunk, value.Count - value.FirstChunk);
            };
            Require(worlds.AttachStaticControl({{module, 1}, definition.ResourceHost(), descriptor, definition.CodeLifetime()}).IsSuccess(),
                "Could not attach budget priority object.");
        };
        const auto ta = MakeTypeId("test.budget.priority.a"), tb = MakeTypeId("test.budget.priority.b");
        nextCount = testCase.First; nextChunk = 0; attach(a.Value(), da.Value(), ta);
        nextCount = testCase.Second; nextChunk = testCase.Chunk; attach(b.Value(), db.Value(), tb);
        auto pending = runtime.RequestReload(a.Value());
        Require(pending.IsSuccess(), "Could not retain the first ordinary pending capture.");
        attempted = accepted = 0;
        auto second = runtime.RequestReload(b.Value());
        const auto code = second ? std::string_view{} : second.GetError().Code();
        const auto expectedAttempt = testCase.Chunk == 2 ? testCase.Chunk : testCase.Second;
        const bool correct = code == testCase.ErrorCode && attempted == expectedAttempt &&
            accepted == (code.empty() ? testCase.Second : testCase.Chunk == 1 ? 1u : 0u);
        if (!correct) std::cerr << "state budget priority mismatch, mode=" << mode << " code=" << code << '\n';
        classified &= correct;
        Require(static_cast<const Value*>(worlds.GetStaticOpaque(ta))->Count == testCase.First &&
            static_cast<const Value*>(worlds.GetStaticOpaque(tb))->Count == testCase.Second && modules.IsActive(a.Value()) && modules.IsActive(b.Value()),
            "State quota refusal changed the old objects or module identity.");
        if (second) static_cast<void>(runtime.Cancel(second.Value()));
        static_cast<void>(runtime.Cancel(pending.Value()));
        da = Result<ModuleDefinitionLease>::Failure("released", "released"); db = Result<ModuleDefinitionLease>::Failure("released", "released");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool cleaned = false;
        do {
            static_cast<void>(worlds.RemoveStaticModuleAtEpochBoundary(a.Value()));
            static_cast<void>(worlds.RemoveStaticModuleAtEpochBoundary(b.Value()));
            modules.DrainCommittedRetirements();
            cleaned = modules.ShutdownModuleAtEpochBoundary(a.Value()).IsSuccess() && modules.ShutdownModuleAtEpochBoundary(b.Value()).IsSuccess();
            if (!cleaned) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (!cleaned && std::chrono::steady_clock::now() < deadline);
        Require(cleaned, "Budget priority fixture did not clean up through the original owners.");
    }
    Require(classified, "Known state write lost its original per-change/total failure priority.");
}

void TestLifecycleWakeTargetHandoff(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-wake-handoff-" + serial));
    const auto source = directory.Path / first.filename();
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded),
            "Could not load the lifecycle wake handoff fixture.");
    CopyModule(second, source);

    const auto abandonCandidate = [&]() {
        auto prepared = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(prepared),
                "Could not prepare a wake handoff candidate.");
        std::thread releaser(
            [candidate = std::move(prepared).Value()]() mutable {});
        releaser.join();
    };
    const auto finishRollback = [&]() {
        modules.DrainCommittedRetirements();
        Require(!modules.HasPendingReload(loaded.Value()) &&
                    CountRegularFiles(shadow) == 1,
                "A wake handoff lost its pending rollback work.");
    };

    LifecycleWakeProbe activeBefore;
    LifecycleWakeProbe retainedBefore;
    modules.BindLifecycleRetirementWake(
        &activeBefore, &RecordLifecycleWake);
    abandonCandidate();
    modules.BindLifecycleRetirementWake(
        &retainedBefore, &RecordLifecycleWake);
    Require(activeBefore.Calls.load(std::memory_order_acquire) != 0 &&
                retainedBefore.Calls.load(std::memory_order_acquire) != 0,
            "Dirty lifecycle work was not replayed when the wake target switched after release.");
    finishRollback();

    LifecycleWakeProbe activeDuring;
    LifecycleWakeProbe retainedDuring;
    modules.BindLifecycleRetirementWake(
        &activeDuring, &RecordLifecycleWake);
    modules.BindLifecycleRetirementWake(nullptr, nullptr);
    abandonCandidate();
    modules.BindLifecycleRetirementWake(
        &retainedDuring, &RecordLifecycleWake);
    Require(activeDuring.Calls.load(std::memory_order_acquire) == 0 &&
                retainedDuring.Calls.load(std::memory_order_acquire) != 0,
            "Dirty lifecycle work was lost while no wake target was bound.");
    finishRollback();

    LifecycleWakeProbe retainedAfter;
    modules.BindLifecycleRetirementWake(
        &retainedAfter, &RecordLifecycleWake);
    abandonCandidate();
    Require(retainedAfter.Calls.load(std::memory_order_acquire) != 0,
            "The replacement lifecycle wake target did not observe a later release.");
    finishRollback();

    LifecycleWakeBarrier concurrentActive;
    LifecycleWakeProbe concurrentRetained;
    modules.BindLifecycleRetirementWake(
        &concurrentActive, &BlockLifecycleWake);
    auto concurrentCandidate = modules.PrepareReload(loaded.Value());
    Require(static_cast<bool>(concurrentCandidate),
            "Could not prepare a concurrent wake handoff candidate.");
    std::thread concurrentRelease(
        [candidate = std::move(concurrentCandidate).Value()]() mutable {});
    concurrentActive.Entered.wait();
    std::latch rebindWaiting{1};
    LifecycleWakeRebindWaitLatch = &rebindWaiting;
    module_manager_test::SetLifecycleWakeRebindWaitHook(
        &RecordLifecycleWakeRebindWait);
    std::atomic<bool> rebindReturned{false};
    std::thread concurrentRebind([&] {
        modules.BindLifecycleRetirementWake(
            &concurrentRetained, &RecordLifecycleWake);
        rebindReturned.store(true, std::memory_order_release);
    });
    rebindWaiting.wait();
    Require(!rebindReturned.load(std::memory_order_acquire),
            "Wake target rebinding returned while the old callback still owned its context.");
    concurrentActive.Release.count_down();
    concurrentRelease.join();
    concurrentRebind.join();
    module_manager_test::SetLifecycleWakeRebindWaitHook(nullptr);
    LifecycleWakeRebindWaitLatch = nullptr;
    Require(
        concurrentActive.Calls.load(std::memory_order_acquire) == 1 &&
            rebindReturned.load(std::memory_order_acquire) &&
            concurrentRetained.Calls.load(std::memory_order_acquire) != 0,
        "Concurrent wake target handoff lost dirty work or reused an active callback context.");
    finishRollback();

    LifecycleRetirementPump retainedOwner(modules);
    const auto beforeRetainedPump = retainedOwner.Passes();
    modules.BindLifecycleRetirementWake(
        &retainedOwner, &LifecycleRetirementPump::Notify);
    abandonCandidate();
    Require(
        retainedOwner.WaitForPass(
            beforeRetainedPump,
            std::chrono::steady_clock::now() + std::chrono::seconds(2)) &&
            !modules.HasPendingReload(loaded.Value()) &&
            CountRegularFiles(shadow) == 1,
        "The retained lifecycle owner wake did not autonomously pump pending module retirement.");

    modules.BindLifecycleRetirementWake(nullptr, nullptr);
    Require(static_cast<bool>(modules.UnloadAtEpochBoundary(loaded.Value())),
            "Could not unload after lifecycle wake handoff coverage.");
}

void TestPreparedReload(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-candidate-" + serial));
    const auto source =
        directory.Path / ("runtime_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    WorldManager worlds(events);
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded),
            "Could not load the initial runtime module definition.");
    auto initial = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    Require(initial && initial.Value()->Value == 1,
            "The initial capability generation was not active.");

    CopyModule(second, source);
    Require(::setenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                "reload",
                1) == 0,
            "Could not enable reload registry allocation injection.");
    auto allocationFailure = modules.PrepareReload(loaded.Value());
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not disable reload registry allocation injection.");
    Require(!allocationFailure &&
                allocationFailure.GetError().Code() ==
                    "module.reload_candidate_allocation_failed" &&
                !modules.HasPendingReload(loaded.Value()) &&
                modules.IsActive(loaded.Value()),
            "Reload registry allocation failure left a partial transaction.");

    CopyModule(second, source);
    auto prepared = modules.PrepareReload(loaded.Value());
    Require(prepared && prepared.Value().IsValid() &&
                prepared.Value().PreviousOwner().CodeGeneration == 1 &&
                prepared.Value().CandidateOwner().CodeGeneration == 3,
            "ModuleManager did not prepare a distinct candidate generation.");
    const auto preparedResidents =
        modules.SnapshotResidentGenerations(loaded.Value());
    const auto candidateLease = modules.AcquireGeneration(
        prepared.Value().CandidateOwner());
    Require(preparedResidents.size() == 2 &&
                preparedResidents[0].Owner.CodeGeneration == 1 &&
                preparedResidents[0].State ==
                    ModuleGenerationResidenceState::Preferred &&
                preparedResidents[1].Owner.CodeGeneration == 3 &&
                preparedResidents[1].State ==
                    ModuleGenerationResidenceState::Candidate &&
                !candidateLease &&
                candidateLease.GetError().Code() ==
                    "module.generation_not_active",
            "The resident registry did not isolate the prepared generation.");
    auto beforeCommit = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    Require(beforeCommit && beforeCommit.Value()->Value == 1,
            "PrepareReload changed the active capability before publication.");
    auto retainedDefinition = modules.AcquireDefinition(loaded.Value());
    Require(static_cast<bool>(retainedDefinition),
            "Could not retain the old generation Definition lifetime.");
    AsyncExecutionRuntime asyncRuntime(701);
    auto asyncWork = asyncRuntime.BeginWork(AsyncWorkRequest{
        retainedDefinition.Value().Owner(),
        WorldHandle{1, 1},
        ExecutionNodeId{LogicalCommandId{701, 1, 1}, 0},
        1,
        1,
        AsyncWorkKind::ExternalCompletion,
        false,
        1,
        retainedDefinition.Value().CodeLifetime(),
    });
    Require(asyncWork && asyncRuntime.StartWork(asyncWork.Value()),
            "Could not pin real DSO code lifetime in a Host WorkToken.");
    // This remains the nonempty Busy regression. Empty transactions now have
    // their separately approved no-action publication path (748c06c reference).
    abi::ResourceIdentity candidateResource{};
    const auto& candidateResourceHost = prepared.Value().ResourceHost();
    Require(candidateResourceHost.Allocate(candidateResourceHost.Context,
                StableTypeIdOf<ReloadCommitProbe>(), &candidateResource, nullptr) != 0,
            "Could not create actual candidate mutation for the Busy regression.");
    Require(static_cast<bool>(modules.PreflightReload(prepared.Value())),
            "The prepared module generation failed preflight.");
    auto lockedPrepare = modules.PrepareReload(loaded.Value());
    Require(!lockedPrepare &&
                lockedPrepare.GetError().Code() ==
                    "module.reload_publication_locked",
            "A preflighted module candidate was superseded before publication.");
    auto frozen = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    Require(!frozen &&
                frozen.GetError().Code() ==
                    "module.capability_generation_stale",
            "Preflight did not close the old generation's capability gate.");
    auto unrelated = resources.Allocate<ReloadCommitProbe>(
        ModuleGenerationOwner{loaded.Value(), 1});
    Require(static_cast<bool>(unrelated),
            "Could not allocate the reload commit contention resource.");
    Result<void> unrelatedRelease = Result<void>::Failure(
        "test.not_started", "release did not start");
    bool busyCommitRejected = false;
    bool oldGenerationPreserved = false;
    {
        ScopedResourceRegistryBarrier registryBarrier;
        std::thread blocker([&]() {
            unrelatedRelease = resources.Release(unrelated.Value());
        });
        registryBarrier.WaitUntilLocked();
        busyCommitRejected = !modules.CommitReload(prepared.Value());
        oldGenerationPreserved =
            modules.GetCodeGeneration(loaded.Value()) == 1 &&
            prepared.Value().State() == ModuleChangeState::Prepared;
        registryBarrier.Release();
        blocker.join();
    }
    Require(
        busyCommitRejected && oldGenerationPreserved && unrelatedRelease,
        "A busy resource registry allowed a partial module generation publication.");
    Require(
        module_manager_test::LastReloadCommitStatus(prepared.Value()) ==
            ModuleReloadCommitStatus::Busy,
        "A busy resource registry was not preserved as a retryable reload reason.");
    Require(modules.CommitReload(prepared.Value()),
            "CommitReload rejected a preflighted candidate.");
    Require(candidateResourceHost.Release(candidateResourceHost.Context,
                StableTypeIdOf<ReloadCommitProbe>(), candidateResource, nullptr) != 0,
            "Could not return the nonempty Busy regression resource after commit.");
    Require(prepared.Value().State() == ModuleChangeState::Committed &&
                modules.GetCodeGeneration(loaded.Value()) == 3 &&
                initial.Value()->Value == 1 &&
                beforeCommit.Value()->Value == 1,
            "CommitReload did not publish the candidate while preserving existing old-generation leases.");
    const auto committedResidents =
        modules.SnapshotResidentGenerations(loaded.Value());
    const auto retiredLease = modules.AcquireGeneration(
        ModuleGenerationOwner{loaded.Value(), 1});
    Require(committedResidents.size() == 2 &&
                committedResidents[0].State ==
                    ModuleGenerationResidenceState::Retiring &&
                committedResidents[1].State ==
                    ModuleGenerationResidenceState::Preferred &&
                modules.GetPreferredGeneration(loaded.Value()) ==
                    ModuleGenerationOwner{loaded.Value(), 3} &&
                !retiredLease &&
                retiredLease.GetError().Code() ==
                    "module.generation_retiring",
            "Publication did not atomically flip preferred and retiring residents.");
    auto afterCommit = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    Require(afterCommit && afterCommit.Value()->Value == 2,
            "The committed capability generation was not visible.");
    afterCommit = decltype(afterCommit)::Failure("released", "released");

    const auto busyRetirementEvents =
        events.Count("module.generation_retirement_busy");
    Require(!modules.RetireReload(prepared.Value()),
            "Physical retirement ignored a retained old-generation Definition.");
    const auto busyResidents =
        modules.SnapshotResidentGenerations(loaded.Value());
    Require(prepared.Value().State() == ModuleChangeState::Committed &&
                busyResidents.size() == 2 &&
                busyResidents.front().Owner ==
                    ModuleGenerationOwner{loaded.Value(), 1} &&
                busyResidents.front().State ==
                    ModuleGenerationResidenceState::Retiring &&
                busyResidents.front().StrongReferences >= 5 &&
                busyResidents.front().ExternalLeases == 2 &&
                events.Count("module.generation_retirement_busy") ==
                    busyRetirementEvents + 1,
            "A busy physical retirement did not preserve external leases, the internal Definition pin and exact resident state.");
    Require(!modules.RetireReload(prepared.Value()) &&
                events.Count("module.generation_retirement_busy") ==
                    busyRetirementEvents + 1,
            "Repeated busy retirement emitted duplicate evidence.");
    initial = decltype(initial)::Failure("released", "released");
    beforeCommit = decltype(beforeCommit)::Failure("released", "released");
    retainedDefinition = decltype(retainedDefinition)::Failure(
        "released", "released");
    Require(asyncRuntime.HasRetirementBlocker(
                prepared.Value().PreviousOwner(), WorldHandle{1, 1}) &&
                !modules.RetireReload(prepared.Value()),
            "Physical retirement ignored the real DSO WorkToken lifetime pin.");
    auto asyncQuiesced = asyncRuntime.BeginQuiesce(
        prepared.Value().PreviousOwner(),
        WorldHandle{1, 1},
        AsyncCancelReason::Quiesce);
    Require(asyncQuiesced && asyncQuiesced.Value().CancelledWork == 1,
            "Real DSO WorkToken did not cancel during generation quiesce.");
    auto lateCompletion = asyncRuntime.SignalCompletion(
        asyncWork.Value(), 1);
    const auto lateCompletionAccepted =
        !lateCompletion &&
        lateCompletion.GetError().Code() == "async.completion_late";
    const auto pumped = asyncRuntime.PumpRetirement(
        prepared.Value().PreviousOwner(), WorldHandle{1, 1});
    Require(lateCompletionAccepted &&
                (pumped.WorkReaped != 0 ||
                 !asyncRuntime.HasRetirementBlocker(
                     prepared.Value().PreviousOwner(), WorldHandle{1, 1})),
            "Real DSO WorkToken did not reject late completion and retire.");
    Require(!asyncRuntime.HasRetirementBlocker(
                prepared.Value().PreviousOwner(), WorldHandle{1, 1}),
            "Real DSO lifetime pin survived explicit terminal reap.");

    CopyModule(first, source);
    auto reloadBeforeRetirement = modules.PrepareReload(loaded.Value());
    Require(!reloadBeforeRetirement &&
                reloadBeforeRetirement.GetError().Code() ==
                    "module.retirement_pending",
            "ModuleManager allowed another reload before physical retirement.");
    auto unloadBeforeRetirement = modules.PrepareUnload(loaded.Value());
    Require(!unloadBeforeRetirement &&
                unloadBeforeRetirement.GetError().Code() ==
                    "module.retirement_pending",
            "ModuleManager allowed an unload before physical retirement.");
    bool retirementBlockedPrepare = false;
    {
        ScopedRetirementClaimBarrier retirementBarrier;
        std::thread retirement(
            [&]() { modules.RetireReload(prepared.Value()); });
        retirementBarrier.WaitUntilClaimed();
        auto prepareDuringRetirement = modules.PrepareReload(loaded.Value());
        retirementBarrier.Release();
        retirement.join();
        retirementBlockedPrepare =
            !prepareDuringRetirement &&
            prepareDuringRetirement.GetError().Code() ==
                "module.retirement_pending";
        if (prepareDuringRetirement) {
            modules.CancelReload(prepareDuringRetirement.Value());
        }
    }
    Require(retirementBlockedPrepare,
            "Explicit retirement exposed the module before dlclose completed.");
    Require(prepared.Value().State() == ModuleChangeState::Retired,
            "Explicit reload retirement did not preserve its terminal state.");
    const auto retiredResidents =
        modules.SnapshotResidentGenerations(loaded.Value());
    Require(retiredResidents.size() == 1 &&
                retiredResidents.front().Owner.CodeGeneration == 3 &&
                retiredResidents.front().State ==
                    ModuleGenerationResidenceState::Preferred &&
                events.Count("module.generation_retired") == 1,
            "Physical retirement left the old generation resident.");

    auto cancelled = modules.PrepareReload(loaded.Value());
    Require(cancelled && cancelled.Value().IsValid(),
            "Could not prepare a cancellation candidate.");
    Require(static_cast<bool>(modules.PreflightReload(cancelled.Value())),
            "Could not preflight a cancellation candidate.");
    modules.CancelReload(cancelled.Value());
    Require(cancelled.Value().State() == ModuleChangeState::Cancelled &&
                modules.GetCodeGeneration(loaded.Value()) == 3,
            "Cancelling a candidate changed the active generation.");
    auto afterCancel = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    Require(afterCancel && afterCancel.Value()->Value == 2,
            "Cancelling a preflighted candidate did not reopen the active generation.");
    afterCancel = decltype(afterCancel)::Failure("released", "released");

    auto superseded = modules.PrepareReload(loaded.Value());
    Require(static_cast<bool>(superseded),
            "Could not prepare the first supersede candidate.");
    CopyModule(second, source);
    auto latest = modules.PrepareReload(loaded.Value());
    Require(latest &&
                superseded.Value().State() ==
                    ModuleChangeState::Superseded &&
                latest.Value().RequestGeneration() >
                    superseded.Value().RequestGeneration(),
            "A newer prepare request did not supersede the older candidate.");
    modules.CancelReload(latest.Value());

    std::uint64_t abandonedGeneration = 0;
    {
        auto abandoned = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(abandoned),
                "Could not prepare an internally retained candidate.");
        abandonedGeneration = abandoned.Value().RequestGeneration();
    }
    modules.DrainCommittedRetirements();
    Require(!modules.HasPendingReload(loaded.Value()) &&
                static_cast<bool>(modules.AcquireGeneration(loaded.Value())),
            "Dropping a prepared candidate did not roll back its pending generation.");
    auto replacement = modules.PrepareReload(loaded.Value());
    Require(replacement &&
                replacement.Value().RequestGeneration() >
                    abandonedGeneration,
            "The RAII-cancelled candidate prevented a later generation.");
    modules.CancelReload(replacement.Value());
    Require(!modules.HasPendingReload(loaded.Value()),
            "Cancelling the final candidate left a pending reload behind.");

    Require(module_manager_test::SetNextCodeGenerationForTest(
                modules,
                loaded.Value(),
                std::numeric_limits<std::uint64_t>::max()),
            "Could not arm the generation exhaustion fixture.");
    auto finalGeneration = modules.PrepareReload(loaded.Value());
    Require(finalGeneration &&
                finalGeneration.Value().CandidateOwner().CodeGeneration ==
                    std::numeric_limits<std::uint64_t>::max(),
            "The final representable generation was not issued exactly once.");
    modules.CancelReload(finalGeneration.Value());
    auto exhaustedGeneration = modules.PrepareReload(loaded.Value());
    Require(!exhaustedGeneration &&
                exhaustedGeneration.GetError().Code() ==
                    "module.generation_exhausted",
            "The module generation counter wrapped after exhaustion.");

    Require(::setenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                "unload",
                1) == 0,
            "Could not enable unload registry allocation injection.");
    auto unloadAllocationFailure = modules.PrepareUnload(loaded.Value());
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not disable unload registry allocation injection.");
    Require(!unloadAllocationFailure &&
                unloadAllocationFailure.GetError().Code() ==
                    "module.unload_candidate_allocation_failed" &&
                modules.IsActive(loaded.Value()) &&
                static_cast<bool>(modules.AcquireGeneration(loaded.Value())),
            "Unload registry allocation failure closed the active generation.");
    auto retryUnload = modules.PrepareUnload(loaded.Value());
    Require(static_cast<bool>(retryUnload),
            "Unload could not retry after registry allocation failure.");
    Require(modules.CommitUnloadAtEpochBoundary(retryUnload.Value()),
            "The explicit unload candidate could not commit.");
    modules.RetireUnload(retryUnload.Value());
    Require(retryUnload.Value().State() == ModuleUnloadState::Retired,
            "Explicit unload retirement did not preserve its terminal state.");
}

void TestCoordinatedReload(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-runtime-change-" + serial));
    const auto source =
        directory.Path / ("runtime_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    WorldManager worlds(events);
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    Executor executor;
    Scheduler scheduler(executor, events);
    modules.BindLifecycleRetirementWake(
        &scheduler, &NotifySchedulerControlWork);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()),
            "Could not connect the coordinated runtime Scheduler.");
    Require(
        static_cast<bool>(scheduler.SetEpochBoundaryHandler(
            SchedulerEpochBoundaryHandler{
                &scheduler,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            })),
        "Could not install the coordinated runtime boundary policy.");
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler);

    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded),
            "Could not load the coordinated runtime module definition.");
    auto retained = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    Require(retained && retained.Value()->Value == 1,
            "Could not retain the active capability before coordinated reload.");
    CopyModule(second, source);
    auto change = runtime.RequestReload(loaded.Value());
    Require(static_cast<bool>(change),
            "RuntimeChangeCoordinator rejected a valid module change.");

    RuntimeChangeStatus status;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        status = runtime.Poll(change.Value());
        if (status.State == RuntimeChangeState::Queued ||
            status.State == RuntimeChangeState::Failed) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    Require(status.State == RuntimeChangeState::Queued,
            "An existing generation lease blocked logical publication.");

    auto run = scheduler.Run(1);
    runtime.CompletePublicationsAtEpochBoundary();
    status = runtime.Query(change.Value());
    auto capability = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    const auto* publishedCapability =
        capability ? capability.Value().Get() : nullptr;
    const auto* retainedCapability = retained ? retained.Value().Get() : nullptr;
    Require(run && status.State == RuntimeChangeState::Published &&
                modules.GetCodeGeneration(loaded.Value()) == 2 &&
                publishedCapability != nullptr &&
                publishedCapability->Value == 2 &&
                retainedCapability != nullptr &&
                retainedCapability->Value == 1,
            "The coordinated publication did not atomically activate generation 2 while preserving the old lease.");
    runtime.PrepareControlThread();
    const auto retainedResidents =
        modules.SnapshotResidentGenerations(loaded.Value());
    Require(retainedResidents.size() == 2 &&
                retainedResidents.front().State ==
                    ModuleGenerationResidenceState::Retiring &&
                retainedResidents.front().ExternalLeases == 1,
            "Logical publication physically retired an old generation with a live lease.");

    const auto wakeBeforeRelease = scheduler.Snapshot();
    std::thread releaseOldGeneration([&] {
        retained = decltype(retained)::Failure("released", "released");
    });
    releaseOldGeneration.join();
    const auto wakeAfterRelease = scheduler.Snapshot();
    auto retirementEpoch = scheduler.Run(
        1,
        SchedulerEpochPreparationHook{
            &runtime,
            [](void* context) noexcept {
                static_cast<RuntimeChangeCoordinator*>(context)
                    ->PrepareControlThread();
                return true;
            },
        });
    const auto wakeAfterConsume = scheduler.Snapshot();
    capability = decltype(capability)::Failure("released", "released");
    Require(
        wakeAfterRelease.ControlWorkRevision >
                wakeBeforeRelease.ControlWorkRevision &&
            retirementEpoch &&
            wakeAfterConsume.ConsumedControlWorkRevision >=
                wakeAfterRelease.ControlWorkRevision &&
            modules.SnapshotResidentGenerations(loaded.Value()).size() == 1,
        "The Scheduler control-work wake did not route final pin release to the Epoch lifecycle owner.");
    CopyModule(first, source);
    auto cancelled = runtime.RequestReload(loaded.Value());
    Require(cancelled &&
                runtime.CancelPendingChange(loaded.Value()) &&
                runtime.Query(cancelled.Value()).State ==
                    RuntimeChangeState::Cancelled &&
                modules.GetCodeGeneration(loaded.Value()) == 2,
            "Cancelling a coordinated change disturbed the published generation.");
    auto afterCancel = modules.AcquireCapability<RuntimeModuleFixtureApi>();
    Require(afterCancel && afterCancel.Value()->Value == 2,
            "Cancelling a coordinated change replaced the published capability.");
    afterCancel = decltype(afterCancel)::Failure("released", "released");
    modules.BindLifecycleRetirementWake(nullptr, nullptr);
}

void TestResourceCodeOwnerAdmission(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(std::filesystem::temp_directory_path() / ("tye-codec-owner-" + serial));
    const auto source = directory.Path / ("owner" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string(), "test.runtime.fixture.state");
    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ResourceCodeOwnerTicket expiredTicket;
    {
        ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
        modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false, .ManifestPath = manifest});
        Require(static_cast<bool>(loaded), "Resource owner fixture could not load.");
        const ModuleGenerationOwner oldOwner{loaded.Value(), 1};
        const auto ticket = modules.ResourceCodeOwner(oldOwner);
        const auto before = modules.SnapshotResidentGenerations(loaded.Value());
        Require(before.size() == 1 && before.front().ExternalLeases == 0,
                "A weak codec ticket retained an external generation lease.");
        auto object = ticket.Pin(ResourceCodeUse::Object);
        auto callback = ticket.Pin(ResourceCodeUse::Callback);
        Require(object && callback, "A preferred resource owner did not admit actual use.");
        Require(modules.SnapshotResidentGenerations(loaded.Value()).front().ExternalLeases == 2,
                "Codec object/callback use did not protect module-instance migration.");
        callback.Value().reset();
        CopyModule(second, source);
        auto blocked = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(blocked), "Could not prepare codec migration blocker.");
        auto preflight = modules.PreflightReload(blocked.Value());
        Require(!preflight && preflight.GetError().Code() == "module.generation_busy" &&
                    !ticket.Pin(ResourceCodeUse::Object),
                "A live codec object did not block state capture and new admission.");
        modules.CancelReload(blocked.Value());
        Require(static_cast<bool>(ticket.Pin(ResourceCodeUse::Callback)) &&
                    modules.GetCodeGeneration(loaded.Value()) == 1,
                "Cancelling busy codec migration did not restore the old generation.");
        object.Value().reset();

        // Metadata snapshots keep Context/code alive but are not active instance
        // use. No codec callbacks may run through a snapshot without admission.
        auto snapshot = ticket.Pin(ResourceCodeUse::Snapshot);
        Require(snapshot && modules.SnapshotResidentGenerations(loaded.Value()).front().ExternalLeases == 0,
                "A metadata snapshot became an instance-migration activity.");
        auto replacement = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(replacement), "Could not prepare codec owner publication.");
        const auto publishedOwner = replacement.Value().CandidateOwner();
        const auto preparedTicket = modules.ResourceCodeOwnerForCandidate(replacement.Value());
        Require(replacement && modules.PreflightReload(replacement.Value()) &&
                    modules.MigratePreparedState(replacement.Value(), 64) &&
                    modules.CommitReload(replacement.Value()),
                "Migration did not retry after actual resource use drained.");
        Require(preparedTicket.Pin(ResourceCodeUse::Object) &&
                    modules.ResourceCodeOwner(publishedOwner).Pin(ResourceCodeUse::Object),
                "Committed candidate must admit new ordinary use as the Preferred generation.");
        Require(!ticket.Pin(ResourceCodeUse::Snapshot) && !modules.RetireReload(replacement.Value()),
                "Retiring codec owner admitted new work or lost its old Context pin.");
        snapshot.Value().reset();
        Require(modules.RetireReload(replacement.Value()), "Last codec snapshot did not permit retirement.");

        auto candidate = modules.PrepareReload(loaded.Value());
        Require(static_cast<bool>(candidate), "Could not prepare resource owner cancellation fixture.");
        Require(!modules.ResourceCodeOwner(candidate.Value().CandidateOwner()).Pin(ResourceCodeUse::Snapshot),
                "Ordinary registration ticket must not authorize unpublished candidate use.");
        auto candidateTicket = modules.ResourceCodeOwnerForCandidate(candidate.Value());
        auto foreignTransaction = std::make_shared<std::uint8_t>(0);
        auto wrongTicket = candidateTicket;
        wrongTicket.CandidateAdmission = foreignTransaction;
        Require(!wrongTicket.Pin(ResourceCodeUse::Snapshot),
                "A live but unrelated transaction must not authorize the same candidate generation.");
        auto candidateSnapshot = candidateTicket.Pin(ResourceCodeUse::Snapshot);
        Require(static_cast<bool>(candidateSnapshot), "The actual candidate did not admit a preparation snapshot.");
        ModuleDestroyProbe probe{std::this_thread::get_id(), candidate.Value().CandidateOwner()};
        {
            ScopedModuleDestroyProbe observe(probe);
            modules.CancelReload(candidate.Value());
            Require(probe.Calls.load() == 0 && !candidateTicket.Pin(ResourceCodeUse::Object),
                    "Candidate cancellation destroyed a pinned codec Context or reopened admission.");
            candidateSnapshot.Value().reset();
            modules.DrainCommittedRetirements();
            Require(probe.Calls.load() == 1 && !probe.Mismatch.load(),
                    "Candidate Context did not retire exactly once after its final snapshot.");
        }
        expiredTicket = modules.ResourceCodeOwner({loaded.Value(), modules.GetCodeGeneration(loaded.Value())});
        Require(static_cast<bool>(modules.UnloadAtEpochBoundary(loaded.Value())),
                "A registration-only ticket prevented owner unload.");
        Require(!expiredTicket.Pin(ResourceCodeUse::Object), "An unloaded owner ticket admitted codec work.");
    }
    Require(!expiredTicket.Pin(ResourceCodeUse::Snapshot), "A weak ticket outlived its manager admission gate.");
}

void TestModuleInstanceMigrationConsistentCut(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-state-migration-" + serial));
    const auto source =
        directory.Path / ("state_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    const auto trace = directory.Path / "trace.log";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string(),
                  "test.runtime.fixture.state");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(
        static_cast<bool>(loaded),
        "Could not load the stateful module fixture: " +
            (loaded ? std::string{} : std::string(loaded.GetError().Code()) + ": " +
                                          std::string(loaded.GetError().Message())));
    auto oldLease = modules.AcquireGeneration(loaded.Value());
    Require(oldLease && oldLease.Value().Instance() != nullptr &&
                *static_cast<const std::uint64_t*>(oldLease.Value().Instance()) ==
                    11,
            "The stateful fixture did not expose its initial module instance.");

    Require(::setenv("TYE_TEST_MODULE_STATE_TRACE", trace.c_str(), 1) == 0,
            "Could not configure the state migration trace.");
    CopyModule(second, source);
    auto blocked = modules.PrepareReload(loaded.Value());
    Require(blocked && !std::filesystem::exists(trace),
            "PrepareReload invoked module-instance migration before Host quiesce.");
    auto preflight = modules.PreflightReload(blocked.Value());
    Require(!preflight && preflight.GetError().Code() == "module.generation_busy" &&
                !modules.AcquireGeneration(loaded.Value()),
            "Preflight did not hold the lease gate while draining the old generation.");
    oldLease = decltype(oldLease)::Failure("released", "released");
    Require(static_cast<bool>(modules.PreflightReload(blocked.Value())),
            "Preflight did not resume after the old generation lease drained.");

    Require(::setenv(
                "TYE_TEST_MODULE_STATE_MODE", "ignore_writer_failure", 1) == 0,
            "Could not configure sticky writer failure.");
    auto overBudget = modules.MigratePreparedState(blocked.Value(), 4);
    Require(!overBudget &&
                overBudget.GetError().Code() ==
                    "module.instance_state_budget_exceeded" &&
                blocked.Value().State() == ModuleChangeState::Prepared,
            "An ignored writer failure accepted partial module-instance state.");
    Require(::unsetenv("TYE_TEST_MODULE_STATE_MODE") == 0 &&
                ::setenv(
                    "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                    "state_writer",
                    1) == 0,
            "Could not configure state writer allocation failure.");
    auto allocationFailure = modules.MigratePreparedState(blocked.Value(), 64);
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not clear state writer allocation failure.");
    Require(!allocationFailure &&
                allocationFailure.GetError().Code() ==
                    "module.instance_state_allocation_failed" &&
                blocked.Value().State() == ModuleChangeState::Prepared,
            "State writer allocation failure left partial migration state.");
    modules.CancelReload(blocked.Value());
    Require(static_cast<bool>(modules.AcquireGeneration(loaded.Value())),
            "Cancelling failed state migration did not reopen old admission.");

    std::filesystem::remove(trace);
    auto replacement = modules.PrepareReload(loaded.Value());
    Require(replacement &&
                static_cast<bool>(modules.PreflightReload(replacement.Value())),
            "Could not prepare the successful state migration retry.");
    Require(::setenv("TYE_TEST_MODULE_STATE_DELAY_MS", "100", 1) == 0,
            "Could not configure the migration delay.");
    Result<std::size_t> migrated = Result<std::size_t>::Failure(
        "test.pending", "pending");
    std::thread migration([&] {
        migrated = modules.MigratePreparedState(replacement.Value(), 64);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto snapshotStart = std::chrono::steady_clock::now();
    static_cast<void>(modules.DiagnosticSnapshot());
    const auto snapshotElapsed =
        std::chrono::steady_clock::now() - snapshotStart;
    migration.join();
    Require(::unsetenv("TYE_TEST_MODULE_STATE_DELAY_MS") == 0,
            "Could not clear the migration delay.");
    Require(migrated && migrated.Value() == sizeof(std::uint64_t) &&
                snapshotElapsed < std::chrono::milliseconds(50),
            "Module-instance callbacks ran under the ModuleManager mutex.");
    auto duplicate = modules.MigratePreparedState(replacement.Value(), 64);
    Require(duplicate && duplicate.Value() == sizeof(std::uint64_t),
            "A completed module-instance migration was not idempotent.");
    Require(modules.CommitReload(replacement.Value()),
            "A completed module-instance migration could not commit.");
    auto current = modules.AcquireGeneration(loaded.Value());
    Require(current && current.Value().Instance() != nullptr &&
                *static_cast<const std::uint64_t*>(current.Value().Instance()) ==
                    11,
            "The replacement did not restore captured module-instance state.");
    std::ifstream traceStream(trace, std::ios::binary);
    const std::string traceText{
        std::istreambuf_iterator<char>{traceStream},
        std::istreambuf_iterator<char>{}};
    Require(traceText == "CR",
            "Module-instance migration callbacks did not execute exactly once.");
    Require(::unsetenv("TYE_TEST_MODULE_STATE_TRACE") == 0,
            "Could not clear the state migration trace.");
}

void TestModuleDestroyUsesCleanupOnlyResourceHost(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-destroy-resources-" + serial));
    const auto source =
        directory.Path / ("state_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    const auto trace = directory.Path / "resource-trace.log";
    const auto readTrace = [&]() {
        std::ifstream stream(trace, std::ios::binary);
        return std::string{
            std::istreambuf_iterator<char>{stream},
            std::istreambuf_iterator<char>{}};
    };
    const auto clearTrace = [&]() {
        std::error_code error;
        std::filesystem::remove(trace, error);
    };
    const auto load = [&](ModuleManager& modules) {
        return modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
    };

    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string(),
                  "test.runtime.fixture.state");
    Require(
        ::setenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE", "1", 1) == 0 &&
            ::setenv(
                "TYE_TEST_MODULE_RESOURCE_TRACE", trace.c_str(), 1) == 0,
        "Could not configure the module resource cleanup probe.");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);

    Require(::setenv("TYE_TEST_MODULE_RESOURCE_LOAD_FAIL", "1", 1) == 0,
            "Could not configure rejected module loading.");
    const auto rejected = load(modules);
    Require(::unsetenv("TYE_TEST_MODULE_RESOURCE_LOAD_FAIL") == 0,
            "Could not clear rejected module loading.");
    Require(
        !rejected && resources.DiagnosticSnapshot().Resources.empty() &&
            readTrace() == "F",
        "Load returning zero did not clean its own products exactly once.");

    clearTrace();
    Require(::setenv("TYE_TEST_MODULE_DIRECTORY_FAIL", "1", 1) == 0,
            "Could not configure post-transfer directory rejection.");
    const auto rejectedDirectory = load(modules);
    Require(::unsetenv("TYE_TEST_MODULE_DIRECTORY_FAIL") == 0,
            "Could not clear post-transfer directory rejection.");
    Require(!rejectedDirectory && rejectedDirectory.GetError().Code() == "module.protocol_directory_capacity" &&
            resources.DiagnosticSnapshot().Resources.empty() && readTrace() == "QATRD",
            "Post-transfer directory failure did not use unique cleanup-only Destroy ordering.");

    clearTrace();
    auto loaded = load(modules);
    Require(loaded && resources.DiagnosticSnapshot().Resources.size() == 2,
            "The resource cleanup fixture did not retain its initial resources.");
    CopyModule(second, source);
    auto cancelled = modules.PrepareReload(loaded.Value());
    Require(cancelled && resources.DiagnosticSnapshot().Resources.size() == 4,
            "The reload resource cleanup fixture did not create a candidate generation.");
    modules.CancelReload(cancelled.Value());
    Require(
        cancelled.Value().State() == ModuleChangeState::Cancelled &&
            resources.DiagnosticSnapshot().Resources.size() == 2 &&
            readTrace() == "QATRD",
        "Reload rollback did not run candidate Destroy in cleanup-only mode.");

    clearTrace();
    auto unload = modules.PrepareUnload(loaded.Value());
    Require(unload && modules.CommitUnloadAtEpochBoundary(unload.Value()),
            "Could not commit the resource cleanup unload fixture.");
    Require(::setenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
                "retire_close", 1) == 0,
            "Could not configure physical close retry.");
    modules.RetireUnload(unload.Value());
    const auto traceAfterFirstRetire = readTrace();
    modules.RetireUnload(unload.Value());
    Require(
        unload.Value().State() == ModuleUnloadState::Committed &&
            resources.DiagnosticSnapshot().Resources.empty() &&
            traceAfterFirstRetire == "QATRD" &&
            readTrace() == traceAfterFirstRetire,
        "A blocked physical retirement reran Destroy or retained owner resources.");
    Require(::unsetenv(
                "TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0,
            "Could not clear physical close retry.");
    modules.RetireUnload(unload.Value());
    Require(
        unload.Value().State() == ModuleUnloadState::Retired &&
            readTrace() == traceAfterFirstRetire,
        "A successful physical retirement reran module Destroy.");

    Require(
        ::unsetenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE") == 0 &&
            ::unsetenv("TYE_TEST_MODULE_RESOURCE_TRACE") == 0,
        "Could not clear the module resource cleanup probe.");
}

void TestModuleResourceCleanupRetriesAfterLayoutClaim(
    const std::filesystem::path& first,
    const std::filesystem::path& second,
    const std::filesystem::path& other) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-module-resource-cleanup-retry-" + serial));
    const auto source =
        directory.Path / ("state_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    const auto trace = directory.Path / "resource-trace.log";
    const auto shadow = directory.Path / "shadow";
    const auto readTrace = [&]() {
        std::ifstream stream(trace, std::ios::binary);
        return std::string{
            std::istreambuf_iterator<char>{stream},
            std::istreambuf_iterator<char>{}};
    };
    const auto clearTrace = [&]() {
        std::error_code error;
        std::filesystem::remove(trace, error);
    };
    const auto load = [&](ModuleManager& modules) {
        return modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
    };

    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string(),
                  "test.runtime.fixture.state");
    Require(
        ::setenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE", "1", 1) == 0 &&
            ::setenv(
                "TYE_TEST_MODULE_RESOURCE_TRACE", trace.c_str(), 1) == 0,
        "Could not configure the retryable module resource cleanup probe.");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);

    auto loaded = load(modules);
    auto initial = resources.DiagnosticSnapshot();
    Require(loaded && initial.Resources.size() == 2,
            "Could not load the unload cleanup retry fixture.");
    const ModuleGenerationOwner initialOwner{loaded.Value(), 1};
    auto extra = resources.AllocateUntyped(
        initial.Resources.front().Type, initialOwner);
    Require(static_cast<bool>(extra),
            "Could not allocate the partial cleanup evidence resource.");
    {
        ScopedResourceLayoutClaim claim(resources, initial.Resources.back());
        CopyModule(other, directory.Path / other.filename());
        WriteManifest(directory.Path / "other.json", other.filename().string());
        const auto unrelated = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = directory.Path / "other-shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = directory.Path / "other.json",
        });
        Require(static_cast<bool>(unrelated), "Could not load independent physical retirement.");
        auto readyUnload = modules.PrepareUnload(unrelated.Value());
        Require(readyUnload && modules.CommitUnloadAtEpochBoundary(readyUnload.Value()),
                "Could not commit independent physical retirement.");
        auto unload = modules.PrepareUnload(loaded.Value());
        Require(unload && modules.CommitUnloadAtEpochBoundary(unload.Value()),
                "Could not commit the held-layout unload fixture.");
        modules.RetireUnload(unload.Value());
        Require(
            unload.Value().State() == ModuleUnloadState::Committed &&
                resources.CountOwnedBy(initialOwner) == 1 &&
                CountRegularFiles(shadow) == 1 && readTrace() == "QATRD",
            "A held Resource layout claim did not retain exactly the blocked owner record and DSO.");
        WorldManager worlds(events);
        RuntimeStartupComposer composer(modules, worlds, events);
        RuntimeStartupState state;
        state.Modules.push_back(loaded.Value());
        state.ModulesById.emplace("fixture", loaded.Value());
        Require(!composer.Shutdown(state) && state.Modules.size() == 1 &&
                    resources.CountOwnedBy(initialOwner) == 1,
                "Stop lost ownership of an already committed layout-blocked unload.");
        modules.DrainCommittedRetirements();
        Require(readyUnload.Value().State() == ModuleUnloadState::Retired &&
                    unload.Value().State() == ModuleUnloadState::Committed,
                "A physical blocker prevented another generation from retiring in the same pump.");
        Require(static_cast<bool>(modules.ShutdownModuleAtEpochBoundary(unrelated.Value())),
                "Another owner's layout blocker prevented independent root cleanup.");
        claim.Release();
        Require(composer.Shutdown(state) && state.Empty(),
                "Stop did not resume layout-blocked physical retirement.");
        Require(
            unload.Value().State() == ModuleUnloadState::Retired &&
                resources.CountOwnedBy(initialOwner) == 0 &&
                CountRegularFiles(shadow) == 0 && readTrace() == "QATRD",
            "A released Resource layout claim did not resume cleanup without rerunning Destroy.");
    }

    clearTrace();
    CopyModule(first, source);
    loaded = load(modules);
    Require(static_cast<bool>(loaded),
            "Could not load the candidate rollback retry fixture.");
    CopyModule(second, source);
    auto candidate = modules.PrepareReload(loaded.Value());
    Require(candidate && modules.PreflightReload(candidate.Value()),
            "Could not preflight the candidate rollback retry fixture.");
    const auto candidateOwner = candidate.Value().CandidateOwner();
    const auto candidateResources = resources.DiagnosticSnapshot();
    const auto candidateRecord = std::find_if(
        candidateResources.Resources.begin(), candidateResources.Resources.end(),
        [&](const auto& record) { return record.Owner == candidateOwner; });
    Require(candidateRecord != candidateResources.Resources.end(),
            "The preflighted candidate did not own a Resource record.");
    {
        ScopedResourceLayoutClaim claim(resources, *candidateRecord);
        modules.CancelReload(candidate.Value());
        Require(
            candidate.Value().State() == ModuleChangeState::Cancelled &&
                resources.CountOwnedBy(candidateOwner) == 1 &&
                CountRegularFiles(shadow) == 2,
            "A blocked candidate rollback discarded its generation or exact cleanup ledger.");
        const auto destroyTrace = readTrace();
        claim.Release();
        modules.DrainCommittedRetirements();
        Require(
            resources.CountOwnedBy(candidateOwner) == 0 &&
                CountRegularFiles(shadow) == 1 &&
                readTrace() == destroyTrace,
            "The Host retirement pump did not retry candidate cleanup without rerunning Destroy.");
    }
    Require(static_cast<bool>(modules.UnloadAtEpochBoundary(loaded.Value())),
            "Could not unload the active generation after rollback retry.");

    Require(
        ::unsetenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE") == 0 &&
            ::unsetenv("TYE_TEST_MODULE_RESOURCE_TRACE") == 0,
        "Could not clear the retryable module resource cleanup probe.");
}

void TestResourceHostRoutePromotionAndProviderLifetime(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-resource-host-route-lifetime-" + serial));
    const auto source =
        directory.Path / ("state_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    const auto load = [&](ModuleManager& modules) {
        return modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = shadow,
            .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
            .WatchSource = false,
            .ManifestPath = manifest,
        });
    };

    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string(),
                  "test.runtime.fixture.state");
    Require(::setenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE", "1", 1) == 0,
            "Could not configure the ResourceHost route fixture.");

    EventLog events;
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    {
        ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        modules.BindResourceManager(resources);
        auto loaded = load(modules);
        Require(static_cast<bool>(loaded),
                "Could not load the ResourceHost route fixture.");
        CopyModule(second, source);
        auto candidate = modules.PrepareReload(loaded.Value());
        Require(candidate && modules.PreflightReload(candidate.Value()) &&
                    modules.MigratePreparedState(candidate.Value(), 64),
                "Could not prepare the ResourceHost route promotion fixture.");
        const auto snapshot = resources.DiagnosticSnapshot();
        const auto owned = std::find_if(
            snapshot.Resources.begin(), snapshot.Resources.end(),
            [&](const auto& record) {
                return record.Owner == candidate.Value().CandidateOwner();
            });
        Require(owned != snapshot.Resources.end(),
                "The candidate route fixture did not own a Resource.");
        const auto api = candidate.Value().ResourceHost();
        std::uint32_t queryResult = 0;
        std::uint64_t revision = 0;
        abi::ModuleError queryError{};
        std::thread query;
        {
            ScopedResourceHostClaimBarrier barrier;
            query = std::thread([&] {
                queryResult = api.GetRevision(
                    api.Context, owned->Type,
                    abi::ResourceIdentity{
                        owned->Handle.Index, owned->Handle.Generation},
                    &revision, &queryError);
            });
            barrier.WaitUntilClaimed();
            const auto started = std::chrono::steady_clock::now();
            const auto committed = modules.CommitReload(candidate.Value());
            const auto elapsed = std::chrono::steady_clock::now() - started;
            Require(
                committed && elapsed < std::chrono::milliseconds(50),
                "EpochBoundary waited for an in-flight ResourceHost route claim.");
            barrier.Release();
            query.join();
        }
        Require(queryResult != 0,
                "An in-flight old ResourceHost route did not retain its reload transaction.");
        Require(modules.RetireReload(candidate.Value()),
                "Could not retire the old generation after route promotion.");
    }

    Require(
        static_cast<bool>(modules.UnloadAtEpochBoundary(
            modules.FindById("test.runtime.fixture.state"))),
        "ResourceManager-first destruction left a dangling ResourceHost provider.");
    Require(CountRegularFiles(shadow) == 0,
            "Provider-first destruction retained the module shadow unexpectedly.");
    Require(::unsetenv("TYE_TEST_MODULE_RESOURCE_LIFECYCLE") == 0,
            "Could not clear the ResourceHost route fixture.");
}

// Owns the worker and its bounded barrier, including on assertion failure.
class ScopedCodecPublicationLock final {
public:
    ScopedCodecPublicationLock(ResourceManager& resources,
                               resource_manager_test::CodecPublicationMutex target)
        : _worker([&, target] {
              const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
              do {
                  if (resource_manager_test::TryWithCodecPublicationMutex(
                          resources, target, &Hold, this)) return;
                  std::this_thread::yield();
              } while (std::chrono::steady_clock::now() < deadline);
          }) {}

    ~ScopedCodecPublicationLock() { Release(); }

    bool WaitUntilLocked() {
        std::unique_lock lock(_mutex);
        return _changed.wait_for(lock, std::chrono::seconds(5), [&] { return _locked; });
    }

    void Release() noexcept {
        {
            std::lock_guard lock(_mutex);
            _released = true;
        }
        _changed.notify_all();
        if (_worker.joinable()) _worker.join();
    }

    bool TimedOut() const noexcept { return _timedOut.load(); }

private:
    static void Hold(void* context) noexcept {
        auto& self = *static_cast<ScopedCodecPublicationLock*>(context);
        std::unique_lock lock(self._mutex);
        self._locked = true;
        self._changed.notify_all();
        if (!self._changed.wait_for(lock, std::chrono::seconds(5),
                                   [&] { return self._released; })) {
            self._timedOut.store(true);
        }
    }
    std::mutex _mutex;
    std::condition_variable _changed;
    bool _locked = false;
    bool _released = false;
    std::atomic<bool> _timedOut{false};
    std::thread _worker;
};

void TestCoordinatedResourcePreflightBusy(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    using Mutex = resource_manager_test::CodecPublicationMutex;
    enum class Outcome { Publish, Cancel, StateBudgetFailure };
    for (const auto target : {Mutex::Pipeline, Mutex::Loads}) {
        for (const auto outcome : {Outcome::Publish, Outcome::Cancel, Outcome::StateBudgetFailure}) {
            const auto serial = std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count());
            ScopedDirectory directory(std::filesystem::temp_directory_path() /
                                      ("tye-preflight-busy-" + serial));
            const auto source = directory.Path / ("fixture" + first.extension().string());
            const auto manifest = directory.Path / "module.json";
            CopyModule(first, source);
            WriteManifest(manifest, source.filename().string(), "test.runtime.fixture.state");
            EventLog events;
            ResourceManager resources(events, tye::test::ExplicitResourceBudget());
            WorldManager worlds(events);
            ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
            modules.BindResourceManager(resources);
            Executor executor;
            Scheduler scheduler(executor, events);
            Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                        scheduler.RegisterScopeProvider(worlds.ScopeProvider()),
                    "Could not connect preflight test Scheduler.");
            Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                        SchedulerEpochBoundaryHandler{
                            &scheduler, [](void*) noexcept {}, [](void*) noexcept {},
                            {}, [](void*) noexcept { return true; }})),
                    "Could not install preflight test boundary.");
            RuntimeControlConfig config;
            config.MaxStateBytesPerChange = outcome == Outcome::StateBudgetFailure ? 1 : 64;
            config.MaxStateBytes = 128;
            RuntimeChangeCoordinator runtime(modules, worlds, scheduler, config);
            const auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
                .ShadowDirectory = directory.Path / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId,
                .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
                .WatchSource = false,
                .ManifestPath = manifest,
            });
            Require(static_cast<bool>(loaded), "Could not load preflight test module.");
            const auto module = loaded.Value();
            const auto world = worlds.CreateWorld("preflight", ValidationMode::Safe);
            Require(static_cast<bool>(world), "Could not create preflight test World.");
            const auto pollUntil = [&](RuntimeChangeTicket ticket, RuntimeChangeState desired) {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                RuntimeChangeStatus status;
                do {
                    status = runtime.Poll(ticket);
                    if (status.State == desired || status.State == RuntimeChangeState::Failed ||
                        status.State == RuntimeChangeState::Cancelled) return status;
                    std::this_thread::yield();
                } while (std::chrono::steady_clock::now() < deadline);
                return status;
            };
            const auto install = runtime.Install(world.Value(), module);
            Require(install && pollUntil(install.Value(), RuntimeChangeState::Queued).State ==
                                   RuntimeChangeState::Queued,
                    "Could not queue preflight test World binding.");
            Require(static_cast<bool>(scheduler.Run(1)), "Could not publish preflight test binding.");
            runtime.CompletePublicationsAtEpochBoundary();
            runtime.PrepareControlThread();
            const auto previous = worlds.ModuleBindingOwner(world.Value(), module);
            Require(previous.IsValid(), "Missing original World binding.");
            CopyModule(second, source);
            const auto change = runtime.RequestReload(module);
            Require(static_cast<bool>(change), "Could not request preflight test reload.");
            const auto initial = runtime.Query(change.Value());
            Require(initial.Owner.IsValid() && initial.BuildTicket.IsValid(),
                    "Reload has no candidate/build identity.");
            {
                ScopedCodecPublicationLock blocker(resources, target);
                Require(blocker.WaitUntilLocked(), "Could not acquire actual resource publication lock.");
                auto waiting = pollUntil(change.Value(), RuntimeChangeState::WaitingForLeases);
                Require(waiting.State == RuntimeChangeState::WaitingForLeases && !waiting.Failure,
                        "Preflight contention must wait, not fail or queue publication.");
                // A second controlled Poll must release/reacquire the Scheduler reservation
                // without rebuilding or closing the old generation's lease gate.
                waiting = runtime.Poll(change.Value());
                Require(waiting.State == RuntimeChangeState::WaitingForLeases &&
                            waiting.Owner == initial.Owner &&
                            waiting.BuildTicket.RequestGeneration == initial.BuildTicket.RequestGeneration &&
                            waiting.RebaseSequence == 0 && runtime.PendingCount() == 1 &&
                            modules.GetCodeGeneration(module) == previous.CodeGeneration &&
                            worlds.ModuleBindingOwner(world.Value(), module) == previous,
                        "Preflight retry changed candidate/build, old binding, or pending count.");
                const auto residents = modules.SnapshotResidentGenerations(module);
                Require(residents.size() == 2, "Preflight retry duplicated or discarded the candidate.");
                {
                    auto lease = modules.AcquireGeneration(previous);
                    Require(static_cast<bool>(lease), "Preflight Busy left the module lease gate closed.");
                }
                {
                    auto reservation = scheduler.ReservePublication(initial.BuildTicket);
                    Require(static_cast<bool>(reservation),
                            "Preflight Busy leaked its Scheduler publication reservation.");
                }
                if (outcome == Outcome::Cancel) {
                    Require(static_cast<bool>(runtime.Cancel(change.Value())),
                            "Could not cancel reload while preflight is waiting.");
                    Require(runtime.Query(change.Value()).State == RuntimeChangeState::Cancelled,
                            "Waiting cancellation did not settle the original Ticket.");
                }
                blocker.Release();
                Require(!blocker.TimedOut(), "Resource lock barrier timed out rather than being released.");
            }
            if (outcome == Outcome::Publish) {
                const auto ready = pollUntil(change.Value(), RuntimeChangeState::Queued);
                Require(ready.State == RuntimeChangeState::Queued && ready.Owner == initial.Owner &&
                            ready.BuildTicket.RequestGeneration == initial.BuildTicket.RequestGeneration,
                        "Released contention did not queue the original candidate/build.");
                Require(static_cast<bool>(scheduler.Run(1)), "Could not publish released preflight.");
                runtime.CompletePublicationsAtEpochBoundary();
                Require(runtime.Query(change.Value()).State == RuntimeChangeState::Published &&
                            modules.GetCodeGeneration(module) == initial.Owner.CodeGeneration &&
                            worlds.ModuleBindingOwner(world.Value(), module) == initial.Owner,
                        "Released preflight did not atomically publish the original candidate.");
                const auto publishedPlan = runtime.Query(change.Value()).PlanGeneration;
                runtime.Poll(change.Value());
                Require(static_cast<bool>(scheduler.Run(1)), "Repeated post-publication Epoch failed.");
                runtime.CompletePublicationsAtEpochBoundary();
                Require(runtime.Query(change.Value()).PlanGeneration == publishedPlan &&
                            modules.GetCodeGeneration(module) == initial.Owner.CodeGeneration,
                        "The same Ticket published more than once.");
            } else if (outcome == Outcome::StateBudgetFailure) {
                const auto failed = pollUntil(change.Value(), RuntimeChangeState::Failed);
                Require(failed.State == RuntimeChangeState::Failed && failed.Failure &&
                            failed.Failure->Code() == "module.instance_state_budget_exceeded",
                        "Preflight retry swallowed a genuine module state capture failure.");
            }
            runtime.PrepareControlThread();
            Require(runtime.PendingCount() == 0 && modules.SnapshotResidentGenerations(module).size() == 1,
                    "Settled preflight left a pending transaction or candidate residence.");
            if (outcome != Outcome::Publish) {
                Require(modules.GetCodeGeneration(module) == previous.CodeGeneration &&
                            worlds.ModuleBindingOwner(world.Value(), module) == previous &&
                            modules.AcquireGeneration(previous),
                        "Cancelled/failed preflight changed the old generation or closed its lease gate.");
            }
            std::cout << "preflight lock=" << (target == Mutex::Pipeline ? "pipeline" : "loads")
                      << " outcome=" << static_cast<unsigned>(outcome) << " passed\n";
        }
    }
}

void TestCoordinatedModuleInstanceMigration(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-coordinated-state-migration-" + serial));
    const auto source =
        directory.Path / ("state_fixture" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    const auto trace = directory.Path / "trace.log";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string(),
                  "test.runtime.fixture.state");
    Require(::setenv("TYE_TEST_MODULE_STATE_TRACE", trace.c_str(), 1) == 0,
            "Could not configure coordinated state migration tracing.");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    WorldManager worlds(events);
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    Executor executor;
    Scheduler scheduler(executor, events);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()),
            "Could not connect the coordinated state migration Scheduler.");
    Require(
        static_cast<bool>(scheduler.SetEpochBoundaryHandler(
            SchedulerEpochBoundaryHandler{
                &scheduler,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; },
            })),
        "Could not install the coordinated state migration boundary.");
    RuntimeControlConfig config;
    config.MaxStateBytesPerChange = 64;
    config.MaxStateBytes = 128;
    RuntimeChangeCoordinator runtime(modules, worlds, scheduler, config);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded),
            "Could not load the coordinated stateful fixture.");
    auto oldLease = modules.AcquireGeneration(loaded.Value());
    CopyModule(second, source);
    auto change = runtime.RequestReload(loaded.Value());
    Require(change && !std::filesystem::exists(trace),
            "RequestReload captured module state before the Host cut.");

    RuntimeChangeStatus status;
    const auto waitingDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        status = runtime.Poll(change.Value());
        if (status.State == RuntimeChangeState::WaitingForLeases ||
            status.State == RuntimeChangeState::Failed) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < waitingDeadline);
    Require(status.State == RuntimeChangeState::WaitingForLeases &&
                !std::filesystem::exists(trace) &&
                !modules.AcquireGeneration(loaded.Value()),
            "Coordinator did not hold the consistent cut while a generation lease remained.");

    oldLease = decltype(oldLease)::Failure("released", "released");
    const auto readyDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        status = runtime.Poll(change.Value());
        if (status.State == RuntimeChangeState::Queued ||
            status.State == RuntimeChangeState::Failed) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < readyDeadline);
    Require(status.State == RuntimeChangeState::Queued,
            "Coordinator did not migrate state after the old lease drained.");
    auto run = scheduler.Run(1);
    runtime.CompletePublicationsAtEpochBoundary();
    auto current = modules.AcquireGeneration(loaded.Value());
    Require(run &&
                runtime.Query(change.Value()).State ==
                    RuntimeChangeState::Published &&
                current && current.Value().Instance() != nullptr &&
                *static_cast<const std::uint64_t*>(current.Value().Instance()) ==
                    11,
            "Coordinated publication did not preserve module-instance state.");
    std::ifstream traceStream(trace, std::ios::binary);
    const std::string traceText{
        std::istreambuf_iterator<char>{traceStream},
        std::istreambuf_iterator<char>{}};
    Require(traceText == "CR",
            "Coordinator executed module-instance migration more than once.");
    Require(::unsetenv("TYE_TEST_MODULE_STATE_TRACE") == 0,
            "Could not clear coordinated state migration tracing.");
}

void TestCAbiCapabilityGeneration(const std::filesystem::path& fixture) {
    ScopedDirectory directory(std::filesystem::temp_directory_path() /
        ("tye-capability-generation-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count())));
    const auto source = directory.Path / fixture.filename();
    const auto manifest = directory.Path / "module.json";
    const auto shadow = directory.Path / "shadow";
    CopyModule(fixture, source);
    WriteManifest(manifest, source.filename().string());
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(created), "Capability generation Host ledger");
    std::shared_ptr<BudgetLedger> budget = std::move(created).Value();
    EventLog events;
    ResourceManager resources(events, budget.get());
    ModuleManager modules(events, budget.get(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(bool(loaded), "Capability generation real DSO load");
    const auto owner = modules.GetPreferredGeneration(loaded.Value());
    const auto before = modules.SnapshotResidentGenerations(loaded.Value());
    Require(before.size() == 1 && before.front().ExternalLeases == 0,
        "Capability generation initial resident identity");
    auto madeDirectory = AccessRegistry::Create(99158, budget);
    Require(bool(madeDirectory), "Capability generation Object Host directory");
    const ModuleGenerationOwner consumer{{72, 1}, 4};
    auto session = madeDirectory.Value()->CreateProviderSession(consumer,
        {AsyncScopeKind::Static, 1, 1}, nullptr, std::make_shared<unsigned>(4));
    Require(bool(session), "Capability generation Object Host session");
    const CapabilityRequirement requirement{RuntimeModuleFixtureApi::TyeCapabilityId,
        RuntimeModuleFixtureApi::TyeCapabilityVersion, sizeof(RuntimeModuleFixtureApi),
        RuntimeModuleFixtureApi::TyeCapabilityContractHash};
    CapabilityLeaseData directCopy, exactCopy;
    std::weak_ptr<CAbiObjectHostServices> retiredHost;
    {
        auto services = CreateCAbiObjectHostServices(consumer, {}, {}, {}, {}, nullptr,
            nullptr, &modules.Capabilities(), session.Value());
        retiredHost = services;
        abi::CAbiCapabilityBridge bridge(ObjectHostContext(*services).Capabilities);
        Require(bridge.Context() != nullptr, "Capability generation SDK bridge");
        auto direct = bridge.Context()->AcquireData(requirement);
        auto exact = bridge.Context()->AcquireDataForOwner(requirement, owner);
        Require(direct && exact && direct.Value().Owner == owner && exact.Value().Owner == owner &&
            static_cast<const RuntimeModuleFixtureApi*>(direct.Value().Interface)->Value == 1 &&
            static_cast<const RuntimeModuleFixtureApi*>(exact.Value().Interface)->Value == 1,
            "Real DSO Capability credentials lost their exact provider");
        directCopy = direct.Value();
        exactCopy = exact.Value();
        const auto retained = modules.SnapshotResidentGenerations(loaded.Value());
        Require(retained.size() == 1 && retained.front().ExternalLeases == 1 &&
            retained.front().StrongReferences == before.front().StrongReferences + 2,
            "C/SDK translation lost or duplicated native preferred/exact generation pins");
        auto refused = modules.PreflightUnload(loaded.Value());
        Require(!refused && refused.GetError().Code() == "module.generation_busy",
            "A live preferred C/SDK credential did not block unload admission");
        BeginObjectHostRetire(*services);
    }
    Require(!retiredHost.expired(), "Real Capability copies lost their retired C release context");
    directCopy = {};
    const auto exactOnly = modules.SnapshotResidentGenerations(loaded.Value());
    Require(exactOnly.size() == 1 && exactOnly.front().ExternalLeases == 0 &&
        exactOnly.front().StrongReferences == before.front().StrongReferences + 1,
        "The last preferred copy did not release exactly its original native lease");
    exactCopy = {};
    const auto released = modules.SnapshotResidentGenerations(loaded.Value());
    Require(retiredHost.expired() && released.size() == 1 &&
        released.front().ExternalLeases == 0 &&
        released.front().StrongReferences == before.front().StrongReferences,
        "The final exact credential retained native code or its Object Host");
    Require(modules.ShutdownModuleAtEpochBoundary(loaded.Value()) &&
        modules.SnapshotResidentGenerations(loaded.Value()).empty() && CountRegularFiles(shadow) == 0,
        "Capability generation failed physical shutdown after final C/SDK release");
}

void TestDiagnosticFailureDoesNotChangeUnloadResult() {
    EventLog events;
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    const auto module = modules.RegisterModule(
        "test.module.diagnostic_failure");
    Require(static_cast<bool>(module),
            "Could not register the diagnostic failure module.");
    const auto before = events.Stats();

    event_log_test::SetStorageFailureHook(&RejectDiagnosticStorage);
    const auto unloading = modules.BeginUnload(module.Value());
    event_log_test::SetStorageFailureHook(nullptr);

    const auto* record = modules.Get(module.Value());
    const auto after = events.Stats();
    Require(unloading && record != nullptr &&
                record->State == ModuleState::Draining &&
                after.NextRevision == before.NextRevision &&
                after.FailedEmitCount == before.FailedEmitCount + 1,
            "A failed diagnostic changed or escaped the unload transaction.");
}

}  // namespace

void TestProjectedReplacementDependencies() {
    auto events = std::make_unique<EventLog>();
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "dependency graph budget creation failed");
    auto budget = std::move(created).Value();
    ModuleManager modules(*events, budget.get());
    const auto descriptor = [](const std::string& id) {
        ModuleDescriptorSnapshot result; result.Id = id; result.Version = "1.0.0"; return result;
    };
    auto a = modules.RegisterModule("test.replace.a");
    auto b = modules.RegisterModule("test.replace.b");
    auto c = modules.RegisterModule("test.replace.c");
    Require(a && b && c, "replacement dependency registration failed");
    auto original = descriptor("test.replace.a");
    auto second = descriptor("test.replace.b");
    auto third = descriptor("test.replace.c");
    second.Dependencies.push_back({original.Id, "1.0.0", "2.0.0"});
    third.Dependencies.push_back({second.Id, "1.0.0", "2.0.0"});
    Require(modules.InstallDescriptor(a.Value(), original) && modules.InstallDescriptor(b.Value(), second) &&
            modules.InstallDescriptor(c.Value(), third), "replacement dependency fixture install failed");
    const auto revision = modules.CapabilityRevision();
    for (unsigned failure = 0; failure < 4; ++failure) {
        auto candidate = original;
        if (failure == 0) candidate.Version = "2.0.0";
        if (failure == 1) candidate.Dependencies.push_back({second.Id, "1.0.0", "2.0.0"});
        if (failure == 2) candidate.Dependencies.push_back({third.Id, "1.0.0", "2.0.0"});
        if (failure == 3) candidate.Dependencies.push_back({original.Id, "1.0.0", "2.0.0"});
        const auto rejected = modules.ReplaceDescriptorAtEpochBoundary(a.Value(), std::move(candidate), 2);
        Require(!rejected && rejected.GetError().Code() == (failure == 0 ? "module.dependent_version_mismatch" : "module.dependency_cycle") &&
                modules.GetCodeGeneration(a.Value()) == 1 && modules.GetDescriptor(a.Value())->Version == "1.0.0" &&
                modules.CapabilityRevision() == revision, "invalid projected dependency graph changed the original generation");
    }
    auto compatible = original; compatible.Version = "1.9.9";
    const auto before = budget->Snapshot().Global.ChargedBytes;
    budget_ledger_test::SetAdmissionHook([](BudgetSubsystem subsystem) noexcept { return subsystem != BudgetSubsystem::Module; });
    auto denied = modules.ReplaceDescriptorAtEpochBoundary(a.Value(), compatible, 2);
    budget_ledger_test::SetAdmissionHook(nullptr);
    Require(!denied && denied.GetError().Code() == "budget.admission_injected_failure" &&
            modules.GetCodeGeneration(a.Value()) == 1 && budget->Snapshot().Global.ChargedBytes == before,
            "dependency graph scratch rejection changed original generation or leaked its charge");
    Require(modules.ReplaceDescriptorAtEpochBoundary(a.Value(), compatible, 2) &&
            modules.GetCodeGeneration(a.Value()) == 2, "compatible replacement did not recover after rejections");
    // A diamond shares dependencies; it is not a cycle.
    compatible = third;
    compatible.Dependencies.push_back({original.Id, "1.0.0", "2.0.0"});
    Require(modules.ReplaceDescriptorAtEpochBoundary(c.Value(), compatible, 2).IsSuccess(),
            "shared dependency DAG was mistaken for a cycle");
    Require(modules.BeginUnload(c.Value()) && modules.InvalidateAtEpochBoundary(c.Value()) &&
            modules.BeginUnload(b.Value()) && modules.InvalidateAtEpochBoundary(b.Value()) &&
            modules.BeginUnload(a.Value()) && modules.InvalidateAtEpochBoundary(a.Value()),
            "valid replacement graph no longer allowed dependency-order unload");
}

struct SourceObservationProbe {
    std::atomic<unsigned> Hashes{0};
    std::atomic<bool> BlockRead{false};
    std::latch ReadArrived{1}, Continue{1};
    static inline SourceObservationProbe* Active = nullptr;
    static void Observe(ModuleHandle, module_manager_test::SourceObservationStage stage) noexcept {
        auto* self = Active;
        if (!self) return;
        if (stage == module_manager_test::SourceObservationStage::Hashed) ++self->Hashes;
        if (stage == module_manager_test::SourceObservationStage::Read && self->BlockRead.exchange(false)) {
            self->ReadArrived.count_down(); self->Continue.wait();
        }
    }
    SourceObservationProbe() { Active = this; module_manager_test::SetSourceObservationHook(Observe); }
    ~SourceObservationProbe() { module_manager_test::SetSourceObservationHook(nullptr); Active = nullptr; }
};

void TestPreservedTimestampAndUnlockedSourceObservation(const std::filesystem::path& v1,
                                                      const std::filesystem::path& v2) {
    ScopedDirectory directory(std::filesystem::temp_directory_path() /
        ("tye-source-observation-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())));
    const auto source = directory.Path / "module.dylib";
    CopyModule(v1, source);
    const auto manifest = directory.Path / "module.json";
    WriteManifest(manifest, source.filename().string(), "test.runtime.fixture");
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "source observation budget failed");
    auto budget = std::move(created).Value();
    auto events = std::make_unique<EventLog>();
    ResourceManager resources(*events, budget.get());
    ModuleManager modules(*events, budget.get(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions({.ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = true, .ManifestPath = manifest});
    Require(loaded.IsSuccess(), "source observation fixture failed to load");
    const auto handle = loaded.Value();
    const auto stamp = std::filesystem::last_write_time(source);
    Require(std::filesystem::file_size(v1) == std::filesystem::file_size(v2), "source observation requires equal-length module fixtures");
    const auto replace = [&](const std::filesystem::path& input, bool atomic) {
        if (atomic) {
            const auto next = directory.Path / "next.dylib";
            CopyModule(input, next); std::filesystem::last_write_time(next, stamp);
            std::filesystem::rename(next, source);
        } else {
            CopyModule(input, source); std::filesystem::last_write_time(source, stamp);
        }
    };
    const auto reload = [&] {
        auto prepared = modules.PrepareReload(handle);
        Require(prepared && modules.PreflightReload(prepared.Value()) && modules.CommitReload(prepared.Value()) &&
                modules.RetireReload(prepared.Value()), "source observation reload/retire failed");
    };
    SourceObservationProbe observation;
    Require(modules.PollForChanges(handle).IsSuccess(), "initial observation failed");
    const auto initialHashes = observation.Hashes.load();
    for (unsigned index = 0; index < 8; ++index) Require(!modules.PollForChanges(handle).Value(), "unchanged module requested reload");
    Require(observation.Hashes == initialHashes, "unchanged observations repeatedly read module contents");
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    Require(!modules.PollForChanges(handle).Value() && observation.Hashes == initialHashes + 1,
            "periodic audit failed to recheck unchanged file metadata");
    replace(v2, true);
    Require(!modules.PollForChanges(handle).Value() && modules.PollForChanges(handle).Value(),
            "atomic equal-length preserved-time replacement was not detected after stable observation");
    reload();
    Require(modules.GetBuildId(handle) == 202, "atomic source update did not adopt v2");
    replace(v1, false);
    Require(!modules.PollForChanges(handle).Value() && modules.PollForChanges(handle).Value(),
            "in-place equal-length preserved-time rewrite was not detected");
    reload();
    Require(modules.GetBuildId(handle) == 101, "in-place source update did not adopt v1");

    // Exercise the full-directory polling entry too: its handle snapshot must
    // release the lifecycle mutex before any source observation. Acquire and
    // a newer observation must proceed while the old read is held.
    observation.BlockRead = true;
    std::size_t oldRequests = 1;
    std::thread reader([&] { oldRequests = modules.PollForChanges(); });
    observation.ReadArrived.wait();
    std::atomic<bool> acquired{false};
    std::thread lease([&] { acquired = modules.AcquireDefinition(handle).IsSuccess(); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!acquired && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    const bool unlocked = acquired;
    replace(v2, true);
    auto newest = modules.PollForChanges(handle);
    auto stable = modules.PollForChanges(handle);
    observation.Continue.count_down(); reader.join(); lease.join();
    Require(unlocked && newest && !newest.Value() && stable && stable.Value() && oldRequests == 0,
            "source read held the lifecycle mutex or old observation overwrote newer evidence");
    reload();
    Require(modules.GetBuildId(handle) == 202, "concurrent source update did not adopt v2");
    {
        SourceObservationProbe generation;
        generation.BlockRead = true;
        Result<bool> stale = Result<bool>::Failure("test.pending", "pending");
        std::thread earlier([&] { stale = modules.PollForChanges(handle); });
        generation.ReadArrived.wait();
        replace(v1, true);
        Require(modules.RequestReload(handle).IsSuccess(), "generation race explicit reload failed");
        reload(); // No newer Poll: the code generation check must reject the old read.
        generation.Continue.count_down(); earlier.join();
        Require(stale && !stale.Value() && modules.GetBuildId(handle) == 101 && !modules.HasPendingReload(handle),
                "observation of a retired generation resurrected reload state");
    }
    // A source can change again while its earlier image is waiting to publish.
    // Publishing that image must not manufacture a second identity for the
    // newer observation already consumed by the RuntimeControl watcher.
    replace(v2, true);
    auto earlierImage = modules.PrepareReload(handle);
    Require(bool(earlierImage), "could not prepare the earlier source image");
    replace(v1, true);
    const auto firstNewer = modules.PollSourceChange(handle);
    const auto stableNewer = modules.PollSourceChange(handle);
    Require(firstNewer && !firstNewer.Value().ReloadRequested && stableNewer &&
            stableNewer.Value().ReloadRequested && stableNewer.Value().Revision != 0,
            "newer source observation did not stabilize before earlier publication");
    const auto newerRevision = stableNewer.Value().Revision;
    Require(modules.PreflightReload(earlierImage.Value()) && modules.CommitReload(earlierImage.Value()),
            "could not publish the prepared earlier image");
    const auto afterEarlierCommit = modules.PollSourceChange(handle);
    Require(afterEarlierCommit && afterEarlierCommit.Value().Revision == newerRevision &&
            afterEarlierCommit.Value().ReloadRequested,
            "earlier image publication replaced an already observed newer source identity");
    Require(modules.RetireReload(earlierImage.Value()), "earlier source image did not retire");
    reload();
    const auto afterNewerCommit = modules.PollSourceChange(handle);
    Require(modules.GetBuildId(handle) == 101 && afterNewerCommit &&
            afterNewerCommit.Value().Revision == newerRevision && !afterNewerCommit.Value().ReloadRequested,
            "newer source publication did not consume its original observation");
    const auto missing = directory.Path / "missing.dylib";
    std::filesystem::rename(source, missing);
    auto refused = modules.PollForChanges(handle);
    Require(!refused && refused.GetError().Code() == "module.source_missing" && modules.GetBuildId(handle) == 101,
            "missing source observation damaged the installed generation");
    std::filesystem::rename(missing, source);
    Require(modules.PollForChanges(handle).IsSuccess() && modules.UnloadAtEpochBoundary(handle),
            "source observation did not recover after concurrent reads");
}

void TestSdkControlRequestHeader() {
    struct Sink {
        unsigned Calls = 0, Released = 0;
        TyeAbiControlAccessRequest Last{};
    } sink;
    TyeAbiObjectHostContext host{};
    host.StructSize = sizeof(host); host.InterfaceVersion = 1;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    host.Owner = {{82, 1}, 1}; host.World = {83, 1};
    auto& c = host.Controls;
    c.StructSize = sizeof(c); c.InterfaceVersion = 1;
    c.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH; c.ProviderIdentity = 6201; c.Context = &sink;
    c.Declare = [](void* p, const TyeAbiControlAccessRequest* request,
        TyeAbiOpaqueHandle* output, TyeAbiModuleError*) -> std::uint32_t {
        auto& value = *static_cast<Sink*>(p); ++value.Calls;
        value.Last = *request; *output = {value.Calls, 6201, 6201}; return 1;
    };
    c.Resolve = [](void*, TyeAbiOpaqueHandle, const TyeAbiExecutionIdentity*,
        TyeAbiControlAccessView*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
    c.Release = [](void* p, TyeAbiOpaqueHandle handle, TyeAbiModuleError*) -> std::uint32_t {
        if (!handle.Index || handle.Provider != 6201) return 0;
        ++static_cast<Sink*>(p)->Released; return 1;
    };
    c.QueryOwner = [](void*, TyeAbiOpaqueHandle, TyeAbiGenerationOwner*, TyeAbiModuleError*) -> std::uint32_t { return 0; };
    c.EndExecution = [](void*, const TyeAbiExecutionIdentity*) {};
    abi::CAbiCppObjectHostBridge bridge(host);
    const auto& api = bridge.Context().Controls;
    Require(api.Declare && api.Release, "Original SDK Control table unavailable");
    abi::ControlAccessRequest valid{};
    valid.StructSize = sizeof(valid); valid.Scope = abi::ObjectScope::World; valid.Access = abi::AccessMode::Read;
    valid.Type = MakeTypeId("test.sdk.control.header"); valid.World = {83, 1};
    valid.InterfaceVersion = 1; valid.InterfaceSize = sizeof(unsigned); valid.ContractHash = 0x73415;
    valid.Execution = {0, 0, 8311, 1, 1};
    unsigned rejected = 0, forwarded = 0, guarded = 0;
    const auto reject = [&](const abi::ControlAccessRequest* request) {
        const auto before = sink.Calls;
        abi::ControlAccessToken token{991, 992}; abi::ModuleError error{};
        const bool accepted = api.Declare(api.Context, request, &token, &error) != 0;
        const bool refused = !accepted && !token.Id && !token.Generation &&
            std::string_view(error.Code) == "control.access_request_invalid" && sink.Calls == before;
        if (accepted) Require(api.Release(api.Context, token, &error) != 0, "Reclaim original Control regression token");
        forwarded += sink.Calls - before;
        if (refused) ++rejected;
        return refused;
    };
    bool boundedRejected = true;
    for (auto size : {0u, 4u, 8u, 16u, static_cast<std::uint32_t>(sizeof(valid) - 1)}) {
        auto request = valid; request.StructSize = size; boundedRejected &= reject(&request);
    }
    for (unsigned field = 0; field != 3; ++field) {
        auto request = valid;
        if (field == 0) request.Reserved0 = 1;
        if (field == 1) request.Scope = static_cast<abi::ObjectScope>(255);
        if (field == 2) request.Access = static_cast<abi::AccessMode>(255);
        boundedRejected &= reject(&request);
    }
#if defined(__unix__) || defined(__APPLE__)
    if (boundedRejected) {
        const auto page = ::sysconf(_SC_PAGESIZE); Require(page > 0, "Control header page size");
        struct Mapping {
            void* Address; std::size_t Size;
            ~Mapping() { if (Address != MAP_FAILED) ::munmap(Address, Size); }
        } mapping{::mmap(nullptr, 2 * static_cast<std::size_t>(page), PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANON, -1, 0), 2 * static_cast<std::size_t>(page)};
        Require(mapping.Address != MAP_FAILED, "Control header guard mapping");
        auto* end = static_cast<std::byte*>(mapping.Address) + page;
        Require(::mprotect(end, page, PROT_NONE) == 0, "Control header guard protection");
        for (const auto size : {0u, 4u, 8u, 16u, 32u, static_cast<std::uint32_t>(sizeof(valid) - 1)}) {
            const auto accessible = std::max(8u, (size + 7u) & ~7u);
            auto* prefix = end - accessible;
            std::memset(prefix, 0, accessible); std::memcpy(prefix, &size, sizeof(size));
            Require(reject(reinterpret_cast<const abi::ControlAccessRequest*>(prefix)), "Guarded Control prefix was read or forwarded");
            ++guarded;
        }
    }
#endif
    const auto accept = [&](const abi::ControlAccessRequest& request) {
        const auto before = sink.Calls;
        abi::ControlAccessToken token{}; abi::ModuleError error{};
        Require(api.Declare(api.Context, &request, &token, &error) && sink.Calls == before + 1,
            "Complete SDK Control request must reach the original C provider");
        Require(sink.Last.StructSize == sizeof(sink.Last) && sink.Last.Type == valid.Type &&
            sink.Last.Scope == TYE_ABI_OBJECT_SCOPE_WORLD && sink.Last.Access == TYE_ABI_ACCESS_READ &&
            sink.Last.World.Index == valid.World.Index && sink.Last.World.Generation == valid.World.Generation &&
            sink.Last.InterfaceVersion == valid.InterfaceVersion && sink.Last.InterfaceSize == valid.InterfaceSize &&
            sink.Last.ContractHash == valid.ContractHash && sink.Last.Execution.CommandHost == valid.Execution.CommandHost &&
            sink.Last.Execution.CommandSlot == valid.Execution.CommandSlot &&
            sink.Last.Execution.CommandGeneration == valid.Execution.CommandGeneration,
            "Original complete Control fields must survive the adapter");
        Require(api.Release(api.Context, token, &error), "Complete Control exact release");
    };
    accept(valid);
    struct Extended { abi::ControlAccessRequest Request; std::byte Tail[8]{}; } extended{valid};
    extended.Request.StructSize = sizeof(extended); accept(extended.Request);
    Require(sink.Released == sink.Calls, "Every original Control transport token must return");
    std::cout << "sdk_control_header rejected=" << rejected << " forwarded_invalid=" << forwarded
        << " guarded=" << guarded << " calls=" << sink.Calls << " released=" << sink.Released << '\n';
    Require(boundedRejected && rejected == 14 && !forwarded && guarded == 6,
        "SDK Control request header was converted/forwarded before validation");
}

int main(int argumentCount, char** arguments) {
    try {
        if (argumentCount == 2 && std::string_view(arguments[1]) == "--sdk-control-request-header") {
            TestSdkControlRequestHeader(); return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--generation-budget-lifetime") {
            TestGenerationBudgetValueLifetime(arguments[2]); return 0;
        }
        if (argumentCount == 2 && std::string_view(arguments[1]) == "--replacement-dependencies") {
            TestProjectedReplacementDependencies(); return 0;
        }
        if (argumentCount == 4 && std::string_view(arguments[1]) == "--source-observation") {
            TestPreservedTimestampAndUnlockedSourceObservation(arguments[2], arguments[3]); return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--source-preparation") {
            TestModuleSourcePreparation(arguments[2]);
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--c-task-admission") {
            TestCStructuredModuleAdmission(arguments[2]);
            return 0;
        }
        if (argumentCount == 4 && std::string_view(arguments[1]) == "--scoped-plan") {
            const auto mode = std::stoi(arguments[3]);
            Require(mode >= 20 && mode <= 44, "Scoped Plan mode out of range");
            TestPublicPlanAdmission(arguments[2], mode);
            std::cout << "scoped Plan mode " << mode << " passed\n";
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--c-plan-admission") {
            TestPublicPlanAdmission(arguments[2]);
            TestPublicPlanAdmission(arguments[2], 45);
            TestPublicPlanAdmission(arguments[2], 46);
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--location-load-failures") {
            TestLocationLoadAllocationRollback(arguments[2]);
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--abi14-foundation") {
            TestAbi14Foundation(arguments[2]);
            std::cout << "ABI 14 fail-closed foundation passed; structured tasks unavailable\n";
            return 0;
        }
        if (argumentCount == 4 && std::string_view(arguments[1]) == "--preflight-busy") {
            TestCoordinatedResourcePreflightBusy(arguments[2], arguments[3]);
            return 0;
        }
        if (argumentCount == 2 && std::string_view(arguments[1]) == "--cleanup-measurement") {
            MeasureCleanupRegistryScans();
            return 0;
        }
        if (argumentCount == 4 && std::string_view(arguments[1]) == "--cancelled-retirement-progress") {
            TestCancelledRetirementProgress(arguments[2], arguments[3]);
            return 0;
        }
        if (argumentCount == 3 && std::string_view(arguments[1]) == "--cleanup-capacity") {
            TestCleanupCapacityAndGeneration(arguments[2]);
            std::cout << "cleanup capacity and generation tests passed\n";
            return 0;
        }
        if (argumentCount == 5 && std::string_view(arguments[1]) == "--lifecycle-closure") {
            TestStartupStages(arguments[2], arguments[3]);
            TestStartupShutdownWaitsForPhysicalRetirement(arguments[2]);
            TestLifecycleIdentityExhaustion(arguments[2]);
            TestRetainedCleanupProductionDiagnostics(arguments[2]);
            TestModuleResourceCleanupRetriesAfterLayoutClaim(arguments[3], arguments[4], arguments[2]);
            TestCancelledRetirementProgress(arguments[3], arguments[2]);
            std::cout << "module lifecycle closure tests passed\n";
            return 0;
        }
        Require(argumentCount == 9,
                "module_manager_tests requires v1, v2, ABI 11, other, malformed and stateful module paths.");
        TestAsyncCapabilityPolicy();
        TestCAbiCapabilityLifetimes();
        TestCAbiCapabilityGeneration(arguments[1]);
        TestModuleKindIdentity();
        TestMalformedDescriptorDso(arguments[5]);
        TestInitialLoadStrongExceptionSafety(arguments[1]);
        TestReloadCancellationKeepsOriginalAdmissionOwner(arguments[1], arguments[4]);
        TestReloadUnloadAdmissionHandoff(arguments[1], arguments[4]);
        TestUnloadWaitsForInternalGenerationPins(arguments[1], arguments[6]);
        TestCancelledCandidateKeepsExactCapabilityPin(arguments[1]);
        TestClaimedRetirementClosesExactCapabilityAdmission(arguments[1]);
        TestWorldCaptureChecksChangeLimitBeforeWriting(arguments[1]);
        TestStateCapturePreservesBudgetPriority(arguments[1], arguments[4]);
        TestInitialImageCacheIsolation(arguments[1], arguments[2]);
        TestShadowCleanupReservationIsFailClosed(arguments[1]);
        TestAbiTenBinaryRejection(arguments[3]);
        TestModuleBinaryBoundary(arguments[1]);
        TestCommittedRetirementOwnership(arguments[1], arguments[2]);
        TestPhysicalRetirementFailureIsRetryable(arguments[1], arguments[2]);
        TestStartupShutdownWaitsForPhysicalRetirement(arguments[1]);
        TestStartupStages(arguments[1], arguments[6]);
        TestLifecycleIdentityExhaustion(arguments[1]);
        TestRetainedCleanupProductionDiagnostics(arguments[1]);
        TestModuleGenerationBudgetLifetime(arguments[1], arguments[2]);
        TestRetainedCleanupClaimIsolationAndDestroyOwnership(arguments[6]);
        TestCandidateOwnerLifetime(arguments[1], arguments[2]);
        TestCandidateDestructionDefersToLifecycleOwner(
            arguments[6], arguments[7]);
        TestGenerationPinReleaseSignalsLifecycleOwner(
            arguments[1], arguments[2]);
        TestLifecycleWakeTargetHandoff(arguments[1], arguments[2]);
        TestPreparedReload(arguments[1], arguments[2]);
        TestIndependentRetirementProgress(
            arguments[1], arguments[2], arguments[4]);
        TestCancelledRetirementProgress(arguments[6], arguments[1]);
        TestCoordinatedReload(arguments[1], arguments[2]);
        TestModuleInstanceMigrationConsistentCut(arguments[6], arguments[7]);
        TestResourceCodeOwnerAdmission(arguments[6], arguments[7]);
        TestModuleDestroyUsesCleanupOnlyResourceHost(
            arguments[6], arguments[7]);
        TestModuleResourceCleanupRetriesAfterLayoutClaim(
            arguments[6], arguments[7], arguments[1]);
        TestResourceHostRoutePromotionAndProviderLifetime(
            arguments[6], arguments[7]);
        TestCoordinatedModuleInstanceMigration(arguments[6], arguments[7]);
        TestDiagnosticFailureDoesNotChangeUnloadResult();
        TestCAbiDiagnosticMalformedMatrix(arguments[8]);
        std::cout << "module manager tests passed\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "module manager test failed: " << exception.what()
                  << '\n';
        return 1;
    }
}
