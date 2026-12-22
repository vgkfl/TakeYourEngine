#ifndef TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MANAGER_HPP
#define TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MANAGER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <ResourceManager/include/Support/tye/resource/NativeResourceTypeToken.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ManagedResource.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceRecord.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/GenerationalSlotMap.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceHostApiProvider.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceReloadMemory.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceMetadataMemory.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceConfiguration.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/ReadOnlyHandle.hpp>

namespace tye {

class ResourceManager;
class BudgetLedger;
namespace detail {
class ResourcePayloadLeaseState;
enum class ResourceHostProviderLifecycle : std::uint8_t {
    Active,
    Draining,
    Retired,
};
struct ResourceHostProviderState final {
    static constexpr std::size_t MaximumReloadTransactions = 64;
    struct ReloadTransactionSlot final {
        ResourceReloadHostTransaction* Retained = nullptr;
        bool Reserved = false;
        bool Claimed = false;
        ModuleGenerationOwner PreviousOwner;
        ModuleGenerationOwner CandidateOwner;
        std::uint32_t LastBlocker = 0;
        std::size_t RemainingResources = 0;
        std::shared_ptr<ReloadMetadataState> Metadata;
    };

    std::mutex Mutex;
    std::condition_variable Wake;
    ResourceManager* Resources = nullptr;
    ResourceHostProviderLifecycle Lifecycle =
        ResourceHostProviderLifecycle::Active;
    std::size_t ActiveCalls = 0;
    ResourceReloadHostTransaction* OwnerLostTransaction = nullptr;
    std::size_t OwnerLostTransactions = 0;
    bool ProcessQuarantined = false;
    std::array<ReloadTransactionSlot, MaximumReloadTransactions>
        ReloadTransactions{};
};
}

// Immutable host-side identity used by Scheduler publication proofs. Content
// revision is deliberately excluded: ordinary runtime writes do not change a
// payload's interpretation. Handle generation and all available schema/layout
// contracts are included.
struct ResourceLayoutIdentity final {
    TypeId StableType = 0;
    ResourceSlotHandle Handle;
    RuntimeTypeKey RuntimeType = 0;
    TypeId InterfaceType = 0;
    std::uint32_t SchemaVersion = 0;
    std::uint32_t SerializationFormatVersion = 0;
    std::uint64_t SchemaLayoutHash = 0;
    std::uint64_t InterfaceLayoutHash = 0;
    std::uint64_t SerializationContractHash = 0;
    std::uint64_t RuntimeLayoutHash = 0;
    std::size_t ObjectSize = 0;
    std::size_t ObjectAlignment = 0;
    ResourceSerializationPortability Portability =
        ResourceSerializationPortability::TargetAbiBound;

    friend constexpr bool operator==(
        const ResourceLayoutIdentity&,
        const ResourceLayoutIdentity&) = default;
};

struct ResourceLayoutProofSnapshot final {
    ResourceLayoutIdentity Identity;
    std::shared_ptr<const detail::ResourceLayoutProofState> Lifetime;
};

struct ResourceDiagnosticRecord final {
    ResourceSlotHandle Handle;
    TypeId Type = 0;
    ModuleGenerationOwner Owner;
    Revision ContentRevision = 0;
    ResourceTransition Transition = ResourceTransition::Unbound;
    std::optional<ResourceBinding> ActiveBinding;
    std::optional<ResourceBinding> CandidateBinding;
    ResourceInstanceId Instance;
    std::uint64_t LayoutRevision = 0;
};

struct ResourceCleanupDiagnosticRecord final {
    std::size_t Slot = 0;
    ModuleGenerationOwner PreviousOwner;
    ModuleGenerationOwner CandidateOwner;
    bool Reserved = false;
    bool Retained = false;
    bool Claimed = false;
    std::uint32_t LastBlocker = 0;
    std::size_t RemainingResources = 0;
    std::uint64_t BudgetBytes = 0;
    std::uint64_t AllocatorBytes = 0;
    std::uint64_t PeakAllocatorBytes = 0;
    bool AccountingFailed = false;
};

struct ResourceManagerDiagnosticSnapshot final {
    std::size_t PendingUpdates = 0;
    std::size_t PendingBytes = 0;
    ResourceMemorySnapshot Memory;
    bool Complete = true;
    std::size_t ActivePayloadBindings = 0;
    std::size_t ActivePayloadLeases = 0;
    std::size_t ActivePayloadOccupations = 0;
    std::vector<ResourceDiagnosticRecord> Resources;
    std::uint8_t ProviderLifecycle = 0;
    std::size_t ActiveHostCalls = 0;
    std::size_t CleanupCapacity = detail::ResourceHostProviderState::MaximumReloadTransactions;
    bool ProcessQuarantined = false;
    std::size_t OwnerLostTransactions = 0;
    // Allocator-requested bytes + a versioned base estimate, not process RSS.
    bool ReloadBudgetAvailable = false;
    bool GlobalMetadataBudgetCovered = false;
    bool GlobalMetadataAccountingFailed = false;
    std::uint64_t GlobalMetadataAllocatorBytes = 0;
    bool CleanupMetadataBytesCovered = true;
    bool CleanupDynamicBytesUnknown = false;
    bool CleanupProcessOverheadUnknown = true;
    std::uint64_t CleanupMetadataUncoveredEstimateBytes = 0;
    std::uint64_t CleanupMetadataBudgetBytes = 0;
    std::uint64_t CleanupAllocatorBytes = 0;
    std::vector<ResourceCleanupDiagnosticRecord> CleanupTransactions;
};

[[nodiscard]] constexpr std::uint64_t MakeResourceLayoutRevision(
    const ResourceLayoutIdentity& identity) noexcept {
    std::uint64_t revision = 1469598103934665603ull;
    const auto append = [&revision](std::uint64_t value) constexpr noexcept {
        revision ^= value;
        revision *= 1099511628211ull;
    };
    append(identity.StableType);
    append(identity.Handle.Index);
    append(identity.Handle.Generation);
    append(identity.RuntimeType);
    append(identity.InterfaceType);
    append(identity.SchemaVersion);
    append(identity.SerializationFormatVersion);
    append(identity.SchemaLayoutHash);
    append(identity.InterfaceLayoutHash);
    append(identity.SerializationContractHash);
    append(identity.RuntimeLayoutHash);
    append(identity.ObjectSize);
    append(identity.ObjectAlignment);
    append(static_cast<std::uint64_t>(identity.Portability));
    return revision == 0 ? 1 : revision;
}

template <typename T>
class LockedResourceRead final {
public:
    LockedResourceRead(LockedResourceRead&&) noexcept = default;
    LockedResourceRead& operator=(LockedResourceRead&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        _lock = std::shared_lock<detail::ResourcePayloadAccess>{};
        _payload.reset();
        _payload = std::move(other._payload);
        _lock = std::move(other._lock);
        return *this;
    }

    LockedResourceRead(const LockedResourceRead&) = delete;
    LockedResourceRead& operator=(const LockedResourceRead&) = delete;

    [[nodiscard]] const T& Get() const noexcept {
        return *static_cast<const T*>(_payload->Value.Data());
    }
    [[nodiscard]] const T& operator*() const noexcept { return Get(); }
    [[nodiscard]] const T* operator->() const noexcept { return &Get(); }
    [[nodiscard]] Revision RevisionValue() const noexcept {
        return _payload->ContentRevision.load(std::memory_order_acquire);
    }

private:
    friend class ResourceManager;

    explicit LockedResourceRead(
        std::shared_ptr<detail::ManagedResourcePayload> payload)
        : _payload(std::move(payload)), _lock(_payload->Mutex) {}

    [[nodiscard]] bool Matches(const detail::ResourceCodec& data) const noexcept {
        const auto* active = _payload->Value.Interface();
        return active != nullptr && active->AllowsNative(
                   resource_detail::NativeTypeToken<T>(), ModuleGenerationOwner{}) &&
               active->Type() == data.Type() &&
               active->Size() == sizeof(T) &&
               active->Alignment() == alignof(T) &&
               active->Schema().Version == data.Schema().Version;
    }

    std::shared_ptr<detail::ManagedResourcePayload> _payload;
    std::shared_lock<detail::ResourcePayloadAccess> _lock;
};

template <typename T>
class LockedResourceWrite final {
public:
    LockedResourceWrite(LockedResourceWrite&& other) noexcept
        : _payload(std::move(other._payload)),
          _lock(std::move(other._lock)),
          _preserveSource(std::exchange(other._preserveSource, false)),
          _active(std::exchange(other._active, false)) {}

    LockedResourceWrite& operator=(LockedResourceWrite&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        PublishRevision();
        _lock = std::unique_lock<detail::ResourcePayloadAccess>{};
        _payload.reset();
        _payload = std::move(other._payload);
        _lock = std::move(other._lock);
        _preserveSource = std::exchange(other._preserveSource, false);
        _active = std::exchange(other._active, false);
        return *this;
    }

    ~LockedResourceWrite() { PublishRevision(); }

    LockedResourceWrite(const LockedResourceWrite&) = delete;
    LockedResourceWrite& operator=(const LockedResourceWrite&) = delete;

    [[nodiscard]] T& Get() noexcept {
        return *static_cast<T*>(_payload->Value.Data());
    }
    [[nodiscard]] T& operator*() noexcept { return Get(); }
    [[nodiscard]] T* operator->() noexcept { return &Get(); }
    [[nodiscard]] Revision RevisionValue() const noexcept {
        return _payload->ContentRevision.load(std::memory_order_acquire);
    }

private:
    friend class ResourceManager;

    explicit LockedResourceWrite(
        std::shared_ptr<detail::ManagedResourcePayload> payload,
        bool preserveSource)
        : _payload(std::move(payload)),
          _lock(_payload->Mutex),
          _preserveSource(preserveSource),
          _active(true) {}

    [[nodiscard]] bool Matches(const detail::ResourceCodec& data) const noexcept {
        const auto* active = _payload->Value.Interface();
        return active != nullptr && active->AllowsNative(
                   resource_detail::NativeTypeToken<T>(), ModuleGenerationOwner{}) &&
               active->Type() == data.Type() &&
               active->Size() == sizeof(T) &&
               active->Alignment() == alignof(T) &&
               active->Schema().Version == data.Schema().Version;
    }

    void PublishRevision() noexcept {
        if (!_active || !_payload) {
            return;
        }
        if (_preserveSource) {
            _payload->Dirty.store(true, std::memory_order_release);
        }
        _payload->RuntimeModified.store(true, std::memory_order_release);
        _payload->ContentRevision.fetch_add(1, std::memory_order_acq_rel);
        _active = false;
    }

    void Cancel() noexcept { _active = false; }

    std::shared_ptr<detail::ManagedResourcePayload> _payload;
    std::unique_lock<detail::ResourcePayloadAccess> _lock;
    bool _preserveSource = false;
    bool _active = false;
};

// A reload transaction is a capability minted only by ModuleManager through
// ResourceManager::BeginReload(). Candidate module code may stage bindings for
// identities owned by the previous generation, but the active Resource records
// remain untouched until Core publishes the transaction at a CheckPoint.
namespace resource_manager_test {
enum class PipelineIdentity : std::uint8_t;
bool SeedNextPipelineIdentityForTesting(ResourceManager&, PipelineIdentity, std::uint64_t) noexcept;
bool ProbeReloadMetadataAllocation(ResourceReloadHostTransaction&, std::size_t, std::size_t) noexcept;
bool AdvanceConfigurationGeneration(ResourceManager&, std::uint64_t) noexcept;
std::uint64_t ConfigurationGeneration(ResourceManager&) noexcept;
enum class CodecPublicationMutex : std::uint8_t;
bool TryWithCodecPublicationMutex(ResourceManager&, CodecPublicationMutex,
                                  void (*)(void*) noexcept, void*);
}

class ResourceReloadTransaction final : public ResourceReloadHostTransaction {
public:
    ~ResourceReloadTransaction() override;
    // All existing shared/retained cleanup exits use the same physical tail.
    static void Destroy(ResourceReloadTransaction*) noexcept;

    ResourceReloadTransaction(const ResourceReloadTransaction&) = delete;
    ResourceReloadTransaction& operator=(const ResourceReloadTransaction&) = delete;
    ResourceReloadTransaction(ResourceReloadTransaction&&) = delete;
    ResourceReloadTransaction& operator=(ResourceReloadTransaction&&) = delete;

    [[nodiscard]] const ResourceHostApiBinding& HostApi()
        const noexcept override {
        return _hostApi;
    }

    Result<ResourceSlotHandle> AllocateUntyped(TypeId type) override;
    Result<void> ReleaseUntyped(
        TypeId type,
        ResourceSlotHandle handle) override;
    Result<void> RetainUntyped(
        TypeId type,
        ResourceSlotHandle handle) override;
    Result<void> StageBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        std::uint64_t token) override;
    Result<void> RollbackStagedBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle) override;

    [[nodiscard]] bool IsActiveUntyped(
        TypeId type,
        ResourceSlotHandle handle) const noexcept override;
    Result<Revision> GetRevisionUntyped(
        TypeId type,
        ResourceSlotHandle handle) const override;
    Result<std::optional<ResourceBinding>> ReadBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle) const override;

    Result<void> Preflight() override;
    Result<void> PrepareCodecs(const ResourceCodeOwnerTicket&) override;
    bool DiscardPreparedCodecs() noexcept override;
    bool RetireCodecVersions() noexcept override;
    Result<void> PrepareCandidateLoad(const std::shared_ptr<detail::ResourceLoadRequest>&,
        std::chrono::steady_clock::time_point);
    Result<CommandAccessDeclaration> PrepareCandidateAccess(
        const std::shared_ptr<detail::ResourceLoadRequest>&, LogicalCommandId, CommandAccessMode);
    [[nodiscard]] ResourceReloadCommitStatus
    CommitAtEpochBoundary() noexcept override;
    [[nodiscard]] ResourceOwnerCleanupReport Rollback() noexcept override;

    [[nodiscard]] ModuleGenerationOwner PreviousOwner() const noexcept {
        return _previousOwner;
    }
    [[nodiscard]] ModuleGenerationOwner CandidateOwner() const noexcept {
        return _candidateOwner;
    }
    [[nodiscard]] bool IsCommitted() const noexcept { return _committed.load(std::memory_order_acquire); }

private:
    friend class ResourceManager;
    friend struct resource_manager_test::ReloadBaseStorageAccess;
    friend bool resource_manager_test::ProbeReloadMetadataAllocation(
        ResourceReloadHostTransaction&, std::size_t, std::size_t) noexcept;

    struct StagedBinding final {
        TypeId Type = 0;
        std::uint64_t Token = 0;
    };

    struct CodecUpgrade;
    // Logical ownership only: never hold a mutex across payload/code destructors.
    class TerminalClaim final {
    public:
        explicit TerminalClaim(ResourceReloadTransaction& value) noexcept
            : _owner(value._terminalOwner.test_and_set(std::memory_order_acquire) ? nullptr : &value) {}
        ~TerminalClaim() { if (_owner) _owner->_terminalOwner.clear(std::memory_order_release); }
        explicit operator bool() const noexcept { return _owner != nullptr; }
        TerminalClaim(const TerminalClaim&) = delete;
        TerminalClaim& operator=(const TerminalClaim&) = delete;
    private:
        ResourceReloadTransaction* _owner;
    };
    bool DiscardPreparedCodecsAlreadyClaimed() noexcept;
    using NoActionState = resource_manager_test::ReloadNoActionState;
    bool DisableNoAction(resource_manager_test::ReloadDisableReason) noexcept;
    void ClassifyPublication(ResourceManager&) noexcept;
    Result<void> PrepareCodecUpgrade(ResourceManager&, const ResourceCodeOwnerTicket&);
    Result<void> PreflightCodecUpgrade(ResourceManager&);
    bool ValidateCodecUpgrade(ResourceManager&) const noexcept;
    void CommitCodecUpgrade(ResourceManager&) noexcept;
    bool DiscardCodecUpgrade(ResourceManager&) noexcept;
    bool SelectsCodec(TypeId) const noexcept;
    Result<std::shared_ptr<std::atomic<bool>>> CandidateLoadAuthority(ResourceSlotHandle) const;
    Result<ResourceSlotHandle> PrepareNewCodecLoad(ResourceManager&,
        const std::shared_ptr<detail::ResourceLoadEntry>&, const ResourceAddress&);
    std::shared_ptr<detail::ManagedResourcePayload> PreparedPayload(ResourceSlotHandle) const;
    struct CodecPublicationLocks {
        std::unique_lock<std::recursive_mutex> Pipeline;
        std::unique_lock<std::mutex> Loads;
        bool owns_lock() const noexcept { return Pipeline.owns_lock() && Loads.owns_lock(); }
    };
    CodecPublicationLocks LockCodecPublication(ResourceManager&) const;
    void CapturePreflightObservation(ResourceManager&) noexcept;
    void ObservePublication(resource_manager_test::ReloadPublicationPhase,
        resource_manager_test::ReloadBusyMutex = resource_manager_test::ReloadBusyMutex::None) const noexcept;

    struct HandleLess final {
        bool operator()(ResourceSlotHandle left, ResourceSlotHandle right) const noexcept {
            if (left.Generation != right.Generation) return left.Generation < right.Generation;
            return left.Index < right.Index;
        }
    };

    ResourceReloadTransaction(
        std::shared_ptr<detail::ResourceHostProviderState> providerState,
        std::size_t cleanupSlot,
        ModuleGenerationOwner previousOwner,
        ModuleGenerationOwner candidateOwner,
        std::shared_ptr<detail::ReloadMetadataState> metadata);

    std::shared_ptr<detail::ResourceHostProviderState> _providerState;
    std::size_t _cleanupSlot =
        detail::ResourceHostProviderState::MaximumReloadTransactions;
    ResourceHostApiBinding _hostApi;
    ModuleGenerationOwner _previousOwner;
    ModuleGenerationOwner _candidateOwner;
    // Declared before its containers so all memory is freed before this owner.
    detail::ReloadMetadataMemory _metadataMemory;
    // Node containers permit exact rollback of one insertion without retaining
    // a newly allocated hash bucket array after failed multi-container admission.
    std::pmr::map<
        ResourceSlotHandle,
        StagedBinding,
        HandleLess> _stagedBindings;
    std::pmr::vector<ResourceSlotHandle> _candidateHandles;
    std::pmr::set<
        ResourceSlotHandle,
        HandleLess> _retainedPreviousHandles;
    std::pmr::vector<ResourceSlotHandle> _transferPlan;
    std::shared_ptr<CodecUpgrade> _codecUpgrade;
    resource_manager_test::ReloadPublicationObservation _preflightObservation;
    std::atomic<bool> _preflightObservationReady{false};
    std::atomic_flag _terminalOwner = ATOMIC_FLAG_INIT;
    std::atomic<NoActionState> _noAction{NoActionState::Unclassified};
    // Packed reason + prior state, written only by the successful disabling CAS.
    std::atomic<std::uint32_t> _firstNoActionDisable{0};
    // Protected by _resourceMutex, including all failure/late-completion paths.
    std::uint64_t _codecPreparationSerial = 1;
    std::size_t _codecPreparationsInFlight = 0;
    bool _preflighted = false;
    std::atomic<bool> _committed{false};
};

class ResourceManager final : public ResourceHostApiProvider {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.core.resource_manager";

    explicit ResourceManager(
        EventLog& events,
        BudgetLedger* budget = nullptr,
        ResourceLoadPreparationPolicy loadPreparation = {});
    struct LocalCodecSelection final {
        std::shared_ptr<const IResourceData> Data;
        RuntimeTypeRequest Runtime;
        const void* NativeType = nullptr;
        TypeId StableType = 0;

        template <typename T>
        static LocalCodecSelection For(std::shared_ptr<const IResourceData> data) {
            static_assert(HasStableTypeId<T>);
            return {std::move(data), RuntimeTypeRequestOf<T>(),
                    resource_detail::NativeTypeToken<T>(), StableTypeIdOf<T>()};
        }
    };
    ResourceManager(
        EventLog& events,
        ResourceManagerConfig config,
        BudgetLedger* budget = nullptr,
        std::span<const LocalCodecSelection> localCodecs = {},
        ResourceLoadPreparationPolicy loadPreparation = {});
    ~ResourceManager();

    ResourceManager(const ResourceManager&) = delete;
    ResourceManager& operator=(const ResourceManager&) = delete;

    Result<void> Configure(ResourceManagerConfig config);
    Result<ResourceConfigurationTransaction> PrepareStartupConfiguration(ResourceManagerConfig config);
    Result<void> ValidateConfigurationAuthority(
        const std::shared_ptr<const ResourceConfigurationAuthority>& authority) const;

    // Internal scoped preparation operations. The public C callbacks obtain
    // these records only through a Host-owned scope bound to a real Command.
    Result<std::shared_ptr<detail::ResourceLoadRequest>> DeclareScopedLoad(
        const TyeAbiResourceLoadRequestV1& request,
        std::shared_ptr<const ResourceConfigurationAuthority> authority = {});
    Result<void> PrepareScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request);
    Result<void> PrepareScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request,
        std::chrono::steady_clock::time_point deadline, ResourceReloadTransaction* candidate = nullptr);
    Result<std::chrono::steady_clock::time_point> ResourceLoadPreparationDeadline() const;
    Result<TyeAbiResourceLoadResultV1> ResolveScopedLoad(
        const std::shared_ptr<detail::ResourceLoadRequest>& request);
    // Host author preparation only. Uses the original prepared acquisition,
    // payload read admission and provider export. Arrays/guard expire at the
    // callback's return; no execution token or module Run grant is created.
    using PreparedViewCapture=Result<void>(*)(void*,const TyeResourceViewExportV1&,Revision);
    Result<void> ReadPreparedView(const std::shared_ptr<detail::ResourceLoadRequest>&,
        TyeResourceViewKeyV1,void*,PreparedViewCapture);
    Result<void> ReleaseScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request);
    // Logical withdrawal only: no payload destructor, importer or retirement pump.
    bool CancelScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request) noexcept;
    Result<CommandAccessDeclaration> PrepareScopedLoadAccess(
        const std::shared_ptr<detail::ResourceLoadRequest>& request,
        LogicalCommandId command, CommandAccessMode access, ResourceReloadTransaction* candidate = nullptr,
        const CommandAccessDeclaration* preparedAccess = nullptr);
    void PumpScopedLoads();
    Result<abi::ResourceAccessBindingView> DeclareCompleteBinding(
        const TyeResourceBindingRequestV1&, LogicalCommandId, ModuleGenerationOwner,
        ResourceReloadTransaction* = nullptr,
        const std::shared_ptr<const ResourceConfigurationAuthority>& = {});
    Result<abi::ResourceAccessBindingView> DeclareScopedNativeAccess(
        const std::shared_ptr<detail::ResourceLoadRequest>&, LogicalCommandId,
        const TyeAbiResourceNativeRequestV1&, ModuleGenerationOwner, ResourceReloadTransaction* = nullptr);
    Result<abi::ResourcePayloadView> BorrowNativePayload(abi::ResourceLeaseToken,
        const abi::ExecutionContextIdentity&, const std::shared_ptr<const ResourceConfigurationAuthority>& = {});
    Result<abi::ResourcePayloadView> QueryNativePayload(abi::ResourceLeaseToken,
        const abi::ExecutionContextIdentity&) const;
    Result<abi::ResourcePayloadView> QueryTaskNativePayload(abi::ResourceLeaseToken, const HostBorrowIdentity&) const;
    Result<void> ReleaseNativePayload(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&);
    Result<void> ValidatePayloadWriteAccess(TypeId type, ResourceSlotHandle handle) const;
    Result<void> ValidateAccessProofRuntime(const ResourceAccessProof&, const abi::ExecutionContextIdentity&, CommandAccessMode, bool stableView = false) const;
    Result<abi::ResourcePayloadView> BorrowAccessProof(const ResourceAccessProof&,
        const abi::ExecutionContextIdentity&, CommandAccessMode, bool stableView = false);
    Result<std::shared_ptr<ResourceAccessReservation>> ReserveAccessProof(const ResourceAccessProof&, CommandAccessMode, const HostBorrowIdentity&, bool stableView = false);
    Result<abi::ResourcePayloadView> BorrowTaskAccessProof(const ResourceAccessProof&,
        const std::shared_ptr<ResourceAccessReservation>&, const HostBorrowIdentity&, CommandAccessMode, bool stableView = false);
    Result<void> ReleaseTaskPayload(abi::ResourceLeaseToken, const HostBorrowIdentity&);
    Result<void> ReleaseAccessReservation(abi::ResourceLeaseToken);
    Result<std::shared_ptr<const ResourceAccessProof>> CaptureScopedAccessProof(
        const std::shared_ptr<detail::ResourceLoadRequest>&, LogicalCommandId, ModuleGenerationOwner,
        CommandAccessMode, const TyeAbiResourceNativeRequestV1&, const TyeAbiResourceViewRequestV1&,
        ResourceReloadTransaction* = nullptr, std::shared_ptr<ResourceLoadScope> = {}, TyeAbiOpaqueHandle = {},
        const CommandAccessDeclaration* = nullptr);
    Result<std::shared_ptr<const ResourceAccessProof>> CaptureBindingAccessProof(
        std::uint64_t provider, abi::ResourceLeaseToken, LogicalCommandId, ModuleGenerationOwner,
        ResourceReloadTransaction* = nullptr, const std::shared_ptr<const ResourceConfigurationAuthority>& = {});
    Result<std::shared_ptr<const ResourceAccessProof>> CaptureBindingAccessProof(
        std::uint64_t provider, abi::ResourceLeaseToken, std::uint64_t layoutRevision,
        LogicalCommandId, ModuleGenerationOwner, CommandAccessMode,
        ResourceReloadTransaction* = nullptr,
        const std::shared_ptr<const ResourceConfigurationAuthority>& = {});

    // Host-local canonical owner registration. This is a coreOnly preparation
    // API, not a way for runtime modules to assert an arbitrary native owner.
    // It must precede catalog configuration and any resource admission.
    template <typename T>
    Result<void> RegisterLocalCodec(std::shared_ptr<const IResourceData> data) {
        static_assert(HasStableTypeId<T>);
        if (data == nullptr || data->Type() != StableTypeIdOf<T>() ||
            data->Size() != sizeof(T) || data->Alignment() != alignof(T)) {
            return Result<void>::Failure("resource.native_codec_invalid",
                "The local codec does not describe the registered native type.");
        }
        return RegisterLocalCodecUntyped(std::move(data), RuntimeTypeRequestOf<T>(),
            resource_detail::NativeTypeToken<T>());
    }

    template <typename T>
    Result<Handle<T>> Load(ResourceAddress address) {
        auto loaded = LoadTypedUntyped(RuntimeTypeRequestOf<T>(), std::move(address), true);
        if (!loaded) {
            return Result<Handle<T>>::Failure(loaded.GetError());
        }
        return Result<Handle<T>>::Success(ToTyped<T>(loaded.Value()));
    }

    template <typename T>
    Result<Handle<T>> LoadManaged(ResourceAddress address) {
        auto loaded = LoadTypedUntyped(RuntimeTypeRequestOf<T>(), std::move(address), false);
        if (!loaded) {
            return Result<Handle<T>>::Failure(loaded.GetError());
        }
        return Result<Handle<T>>::Success(ToTyped<T>(loaded.Value()));
    }

    template <typename T>
    Result<LockedResourceRead<T>> Read(Handle<T> handle) {
        auto data = ResolveDataUntyped(RuntimeTypeRequestOf<T>());
        if (!data) {
            return Result<LockedResourceRead<T>>::Failure(data.GetError());
        }
        auto payload = AcquireManagedUntyped(
            data.Value()->StableType, ToSlot(handle));
        if (!payload) {
            return Result<LockedResourceRead<T>>::Failure(payload.GetError());
        }
        LockedResourceRead<T> guard(std::move(payload.Value()));
        if (!guard.Matches(*data.Value()->Interface)) {
            return Result<LockedResourceRead<T>>::Failure(
                "resource.data_schema_mismatch",
                "The managed payload schema does not match the requested Data type.");
        }
        return Result<LockedResourceRead<T>>::Success(std::move(guard));
    }

    template <typename T>
    Result<LockedResourceRead<T>> Read(ReadOnlyHandle<T> handle) {
        // Internal routing only; there is no public readonly-to-mutable
        // conversion. All writes still check the authoritative Host record.
        return Read(Handle<T>{handle.Index, handle.Generation});
    }

    template <typename T>
    Result<LockedResourceWrite<T>> Write(
        Handle<T> handle,
        ResourceWriteIntent intent = ResourceWriteIntent::RuntimeOnly) {
        auto data = ResolveDataUntyped(RuntimeTypeRequestOf<T>());
        if (!data) {
            return Result<LockedResourceWrite<T>>::Failure(data.GetError());
        }
        auto payload = AcquireManagedUntyped(
            data.Value()->StableType, ToSlot(handle), true);
        if (!payload) {
            return Result<LockedResourceWrite<T>>::Failure(payload.GetError());
        }
        auto payloadOwner = payload.Value();
        LockedResourceWrite<T> guard(
            std::move(payload.Value()),
            intent == ResourceWriteIntent::PreserveSource);
        if (!guard.Matches(*data.Value()->Interface)) {
            guard.Cancel();
            return Result<LockedResourceWrite<T>>::Failure(
                "resource.data_schema_mismatch",
                "The managed payload schema does not match the requested Data type.");
        }
        if (intent == ResourceWriteIntent::RuntimeOnly) {
            auto detached = DetachManagedSource(ToSlot(handle), payloadOwner);
            if (!detached) {
                guard.Cancel();
                return Result<LockedResourceWrite<T>>::Failure(detached.GetError());
            }
        }
        return Result<LockedResourceWrite<T>>::Success(std::move(guard));
    }

    template <typename T>
    [[nodiscard]] ResourceInstanceId GetResourceInstanceId(
        Handle<T> handle) const noexcept {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto* resource = _resources.Get(ToSlot(handle));
        return resource == nullptr || resource->Payload == nullptr
                   ? ResourceInstanceId{}
                   : resource->Payload->InstanceId;
    }

    template <typename T>
    Result<ResourceLayoutIdentity> CaptureLayout(Handle<T> handle) const {
        auto type = RequestedTypeId<T>();
        if (!type) {
            return Result<ResourceLayoutIdentity>::Failure(type.GetError());
        }
        return CaptureLayoutUntyped(type.Value(), ToSlot(handle));
    }

    template <typename T>
    Result<ResourceLayoutProofSnapshot> CaptureLayoutProof(
        Handle<T> handle) const {
        auto type = RequestedTypeId<T>();
        if (!type) {
            return Result<ResourceLayoutProofSnapshot>::Failure(type.GetError());
        }
        return CaptureLayoutProofUntyped(type.Value(), ToSlot(handle));
    }

    template <typename T>
    Result<ResourceInstanceSnapshot> InspectInstance(
        Handle<T> handle) const {
        auto requested = RequestedTypeId<T>();
        if (!requested) {
            return Result<ResourceInstanceSnapshot>::Failure(requested.GetError());
        }
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto* resource = _resources.Get(ToSlot(handle));
        if (resource == nullptr || resource->Payload == nullptr ||
            resource->Type != requested.Value()) {
            return Result<ResourceInstanceSnapshot>::Failure(
                "resource.invalid_handle",
                "The managed resource Handle is stale or has the wrong type.");
        }
        const auto& payload = *resource->Payload;
        return Result<ResourceInstanceSnapshot>::Success(
            ResourceInstanceSnapshot{
                payload.InstanceId,
                payload.ContentRevision.load(std::memory_order_acquire),
                payload.Origin,
                payload.RuntimeModified.load(std::memory_order_acquire),
                payload.SourceDetached.load(std::memory_order_acquire),
                payload.Address,
            });
    }

    template <typename T>
    Result<T> Copy(Handle<T> handle) {
        const auto runtimeType = RuntimeTypeRequestOf<T>();
        auto data = ResolveDataUntyped(runtimeType);
        if (!data) {
            return Result<T>::Failure(data.GetError());
        }
        if (!data.Value()->Interface->AllowsNative(resource_detail::NativeTypeToken<T>(), {})) {
            return Result<T>::Failure("resource.native_owner_mismatch",
                "A native value can only be copied within its preselected code owner.");
        }
        auto copied = CopyManagedUntyped(*data.Value(), ToSlot(handle));
        if (!copied) {
            return Result<T>::Failure(copied.GetError());
        }
        return copied.Value().template Take<T>(runtimeType.Key);
    }

    Result<ResourcePrepareReport> PrepareResourceUpdates();
    void RequestResourceRefresh() noexcept;
    [[nodiscard]] ResourceCommitReport
    TryCommitResourceUpdatesAtEpochBoundary() noexcept;
    void RetireCommittedResourceUpdates() noexcept;
    [[nodiscard]] std::size_t PendingResourceUpdateCount() const noexcept;
    [[nodiscard]] std::size_t PendingResourceUpdateBytes() const noexcept;
    [[nodiscard]] ResourceMemorySnapshot MemorySnapshot() const noexcept;
    [[nodiscard]] ResourceManagerDiagnosticSnapshot DiagnosticSnapshot() const;
    [[nodiscard]] abi::ResourceLeaseHostApi PayloadLeaseHostApi() noexcept;
    Result<void> PrepareHostShutdown(
        std::chrono::steady_clock::time_point deadline);
    // Settle update producers and their candidates before module retirement;
    // the Host provider remains available for original-owner cleanup calls.
    Result<void> PreparePipelineShutdown(std::chrono::steady_clock::time_point deadline);
    Result<ResourceHostApiBinding> CreateResourceHostApi(
        ModuleGenerationOwner owner) override;
    [[nodiscard]] ResourceOwnerCleanupReport ReleaseOwnerResources(
        ModuleGenerationOwner owner) noexcept override;
    [[nodiscard]] ResourceHostProviderBinding BindProvider()
        noexcept override;
    Result<AssetSnapshot> InspectAsset(ResourcePath source) const;

    template <typename T>
    Result<Handle<T>> Allocate(ModuleGenerationOwner owner) {
        static_assert(
            HasStableTypeId<T>,
            "A public resource type must declare TyeStableTypeName.");
        auto allocated = AllocateUntyped(StableTypeIdOf<T>(), owner);
        if (!allocated) {
            return Result<Handle<T>>::Failure(allocated.GetError());
        }
        return Result<Handle<T>>::Success(ToTyped<T>(allocated.Value()));
    }

    template <typename T>
    [[nodiscard]] bool IsActive(Handle<T> handle) const {
        const auto type = RequestedTypeId<T>();
        return type && IsActiveUntyped(type.Value(), ToSlot(handle));
    }

    template <typename T>
    Result<Revision> GetRevision(Handle<T> handle) const {
        auto type = RequestedTypeId<T>();
        if (!type) {
            return Result<Revision>::Failure(type.GetError());
        }
        return GetRevisionUntyped(type.Value(), ToSlot(handle));
    }

    template <typename T>
    Result<ModuleGenerationOwner> GetOwner(Handle<T> handle) const {
        auto type = RequestedTypeId<T>();
        if (!type) {
            return Result<ModuleGenerationOwner>::Failure(type.GetError());
        }
        return GetOwnerUntyped(type.Value(), ToSlot(handle));
    }

    template <typename T>
    Result<std::optional<ResourceBinding>> ReadBinding(
        Handle<T> handle) const {
        auto type = RequestedTypeId<T>();
        if (!type) {
            return Result<std::optional<ResourceBinding>>::Failure(type.GetError());
        }
        return ReadBindingUntyped(type.Value(), ToSlot(handle));
    }

    // These typed operations are Core-side primitives. Dynamic modules use the
    // owner-checked ABI bridge below and cannot publish a reload transaction.
    template <typename T>
    Result<void> PrepareBinding(
        Handle<T> handle,
        ResourceBinding candidate) {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        auto record = RequireMutable(handle);
        if (!record) {
            return Result<void>::Failure(record.GetError());
        }
        if (record.Value()->ReloadReservation != nullptr) {
            return Result<void>::Failure(
                "resource.reload_publication_locked",
                "A preflighted reload transaction reserved this resource.");
        }
        return PrepareBindingRecord(*record.Value(), candidate);
    }

    template <typename T>
    Result<void> CommitBindingAtEpochBoundary(Handle<T> handle) {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        auto record = RequireMutable(handle);
        if (!record) {
            return Result<void>::Failure(record.GetError());
        }
        if (record.Value()->ReloadReservation != nullptr) {
            return Result<void>::Failure(
                "resource.reload_publication_locked",
                "A preflighted reload transaction reserved this resource.");
        }
        return CommitBindingRecord(*record.Value());
    }

    template <typename T>
    Result<void> RollbackBinding(Handle<T> handle) {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        auto record = RequireMutable(handle);
        if (!record) {
            return Result<void>::Failure(record.GetError());
        }
        if (record.Value()->ReloadReservation != nullptr) {
            return Result<void>::Failure(
                "resource.reload_publication_locked",
                "A preflighted reload transaction reserved this resource.");
        }
        RollbackBindingRecord(*record.Value());
        return Result<void>::Success();
    }

    template <typename T>
    Result<void> Release(Handle<T> handle) {
        auto type = RequestedTypeId<T>();
        if (!type) {
            return Result<void>::Failure(type.GetError());
        }
        return ReleaseTypedUntyped(type.Value(), ToSlot(handle));
    }

    Result<std::shared_ptr<ResourceReloadHostTransaction>> BeginReload(
        ModuleGenerationOwner previousOwner,
        ModuleGenerationOwner candidateOwner) override;

    Result<ResourceSlotHandle> AllocateUntyped(
        TypeId type,
        ModuleGenerationOwner owner);
    [[nodiscard]] bool IsActiveUntyped(
        TypeId type,
        ResourceSlotHandle handle) const noexcept;
    Result<Revision> GetRevisionUntyped(
        TypeId type,
        ResourceSlotHandle handle) const;
    Result<ModuleGenerationOwner> GetOwnerUntyped(
        TypeId type,
        ResourceSlotHandle handle) const;
    Result<std::optional<ResourceBinding>> ReadBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle) const;
    Result<ResourceLayoutIdentity> CaptureLayoutUntyped(
        TypeId type,
        ResourceSlotHandle handle) const;
    Result<ResourceLayoutProofSnapshot> CaptureLayoutProofUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        const std::shared_ptr<const ResourceConfigurationAuthority>& authority = {}) const;
    [[nodiscard]] bool ValidateLayoutUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        std::uint64_t revision) const noexcept;

    // ABI-facing owner-checked operations for an installed generation.
    Result<void> PrepareBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        ResourceBinding candidate,
        ModuleGenerationOwner requester);
    Result<void> CommitBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        ModuleGenerationOwner requester);
    Result<void> RollbackBindingUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        ModuleGenerationOwner requester);
    Result<void> ReleaseUntyped(
        TypeId type,
        ResourceSlotHandle handle,
        ModuleGenerationOwner requester);

    void ReleaseOwnedBy(
        ModuleGenerationOwner owner,
        ResourceOwnerCleanupReport& report) noexcept;
    void ReleaseBindingsOwnedBy(
        ModuleGenerationOwner owner,
        ResourceOwnerCleanupReport& report) noexcept;
    [[nodiscard]] std::size_t CountActive() const noexcept;
    [[nodiscard]] std::size_t CountOwnedBy(
        ModuleGenerationOwner owner) const noexcept;

private:
    friend class ResourceReloadTransaction;
    friend struct resource_manager_test::PayloadStorageAccess;
    friend class ResourceConfigurationTransaction;
    friend bool resource_manager_test::SeedNextPayloadTokenIdentityForTesting(ResourceManager&, std::uint64_t) noexcept;
    friend bool resource_manager_test::SeedNextPipelineIdentityForTesting(ResourceManager&, resource_manager_test::PipelineIdentity, std::uint64_t) noexcept;
    friend bool resource_manager_test::AdvanceConfigurationGeneration(ResourceManager&, std::uint64_t) noexcept;
    friend std::uint64_t resource_manager_test::ConfigurationGeneration(ResourceManager&) noexcept;
    friend bool resource_manager_test::ObserveResourceRetirement(ResourceManager&, ResourceSlotHandle, std::shared_ptr<void>) noexcept;
    friend ModuleGenerationOwner resource_manager_test::CodecReservationOwner(ResourceManager&) noexcept;
    friend bool resource_manager_test::TryWithCodecPublicationMutex(
        ResourceManager&, resource_manager_test::CodecPublicationMutex,
        void (*)(void*) noexcept, void*);
    friend bool resource_manager_test::TryWithPayloadAdmissionMutex(
        ResourceManager&, ResourceSlotHandle,
        void (*)(void*, std::size_t, bool) noexcept, void*);
    friend Result<std::shared_ptr<ResourceLoadScope>> CreateResourceLoadScope(
        const abi::ResourceHostApi&, ModuleGenerationOwner, LogicalCommandId,
        std::shared_ptr<const void>, std::shared_ptr<const ResourceConfigurationAuthority>);

    struct Implementation;
    class ConfigurationOperation final {
    public:
        explicit ConfigurationOperation(ResourceManager& owner) noexcept : _owner(&owner) {}
        ConfigurationOperation(const ConfigurationOperation&) = delete;
        ConfigurationOperation& operator=(const ConfigurationOperation&) = delete;
        ConfigurationOperation(ConfigurationOperation&& other) noexcept
            : _owner(std::exchange(other._owner, nullptr)) {}
        ~ConfigurationOperation();
    private:
        ResourceManager* _owner;
    };
    Result<ConfigurationOperation> BeginConfigurationOperation(
        const std::shared_ptr<const ResourceConfigurationAuthority>& authority = {}) const;
    enum class ConfigurationAdmission : std::uint8_t { Granted, Busy, Expired };
    ConfigurationAdmission ClaimConfigurationOperation(
        const std::shared_ptr<const ResourceConfigurationAuthority>& authority, bool tryOnly) const;
    Result<void> ActivateConfiguration(const std::shared_ptr<ResourceConfigurationAuthority>&,
        std::chrono::steady_clock::time_point deadline);
    Result<ResourceConfigurationProgress> FinishConfiguration(
        const std::shared_ptr<ResourceConfigurationAuthority>&, bool commit,
        std::chrono::steady_clock::time_point deadline);
    void PumpConfiguration() noexcept;

    struct LocalCodecState final {
        LocalCodecState(std::shared_ptr<const IResourceData> data,
                        RuntimeTypeRequest runtime, const void* nativeType)
            : Data(std::move(data)), Author(*Data, runtime, Data->Schema().Name),
              Codec(Author.Api(), nativeType) {}
        std::shared_ptr<const IResourceData> Data;
        resource_author::CatalogCodec Author;
        detail::ResourceCodec Codec;
    };
    struct ModuleCodecState final {
        static std::shared_ptr<ModuleCodecState> Create(const ModuleCodecState* source = nullptr) {
            return std::shared_ptr<ModuleCodecState>(
                source ? new ModuleCodecState(*source) : new ModuleCodecState{},
                [](ModuleCodecState* value) noexcept {
                    auto budget = std::move(value->Budget);
                    delete value;
                });
        }
        std::shared_ptr<BudgetReservation> Budget;
        std::string ModuleId;
        std::uint64_t CodecId = 0;
        TypeId Representation = 0;
        TypeId Recipe = 0;
        ResourceCodeOwnerTicket Owner;
        std::shared_ptr<detail::ResourceCodec> Codec;
        std::string RuntimeName;
        RuntimeTypeRequest Runtime;
    };

public:
    // Called only by the trusted module-load bridge, not by a consumer-supplied
    // resource table. Registration never invokes codec callbacks.
    Result<void> RegisterModuleCodec(const ResourceCodeOwnerTicket&, std::string_view moduleId,
        const TyeAbiResourceCodecRegistrationV1&, std::span<const TyeResourceViewContractV1> views = {});
    Result<abi::ResourceAccessBindingView> DeclareScopedViewAccess(
        const std::shared_ptr<detail::ResourceLoadRequest>&, LogicalCommandId,
        const TyeAbiResourceViewRequestV1&, ResourceReloadTransaction*);
    Result<TyeAbiResourceViewV1> BorrowViewPayload(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&,
        const std::shared_ptr<const ResourceConfigurationAuthority>& = {});
    Result<TyeAbiResourceViewV1> QueryViewPayload(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&,
        const HostBorrowIdentity& = {}) const;
    Result<void> ReleaseViewPayload(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&);
private:
    Result<abi::ResourcePayloadView> QueryPayloadLeaseIdentity(abi::ResourceLeaseToken, const HostBorrowIdentity&) const;
    Result<void> RegisterLocalCodecUntyped(std::shared_ptr<const IResourceData>,
                                         RuntimeTypeRequest, const void*);
    Result<std::shared_ptr<const ResourceAccessProof>> CaptureAccessProofVersion(
        CommandAccessDeclaration, ModuleGenerationOwner, const void* nativeType,
        CommandAccessMode nativeMode, TyeResourceViewKeyV1, ResourceReloadTransaction*,
        const std::shared_ptr<detail::ManagedResourcePayload>& expectedPayload = {},
        std::uint64_t expectedRevision = 0);

    struct DataCatalogEntry final {
        RuntimeTypeKey RuntimeType = 0;
        std::string CompilerTypeName;
        std::size_t Size = 0;
        std::size_t Alignment = 0;
        std::string StableTypeName;
        TypeId StableType = 0;
        std::string CatalogId;
        std::string CatalogBuildId;
        std::uint64_t SchemaLayoutHash = 0;
        ResourceSerializationContract Serialization;
        const detail::ResourceCodec* Interface = nullptr;
        std::shared_ptr<void> CatalogLease;
    };

    enum class PayloadTokenKind : std::uint8_t {
        Binding,
        Lease,
        Occupation,
    };

    struct BindingPreparation final {
        std::shared_ptr<detail::ManagedResourcePayload> Payload;
        std::uint64_t Revision = 0;
        std::shared_ptr<const ResourceConfigurationAuthority> Configuration;
        std::shared_ptr<std::atomic<bool>> CandidateAuthority;
        const ResourceReloadTransaction* Candidate = nullptr; // identity only; never dereferenced
        ModuleGenerationOwner Consumer;
    };
    struct PayloadTokenRecord final {
        PayloadTokenKind Kind = PayloadTokenKind::Binding;
        LogicalCommandId Command;
        abi::AccessMode Access = abi::AccessMode::Read;
        TypeId Type = 0;
        ResourceSlotHandle Handle;
        std::uint32_t PayloadSize = 0;
        std::uint32_t PayloadAlignment = 0;
        std::uint64_t LayoutRevision = 0;
        std::shared_ptr<detail::ResourceLayoutProofState> LayoutProof;
        std::shared_ptr<detail::ResourcePayloadLeaseState> Lease;
        ModuleGenerationOwner Owner;
        abi::ExecutionContextIdentity Execution;
        const void* NativeType = nullptr;
        ModuleGenerationOwner NativeOwner;
        TyeResourceViewKeyV1 ViewKey{};
        std::shared_ptr<const BindingPreparation> Preparation;
        HostBorrowIdentity Authority; // zero for legacy Command; root occupation or Task provenance otherwise
    };
    Result<abi::ResourcePayloadView> BorrowPayloadRecord(abi::ResourceLeaseToken,
        const abi::ResourceLeaseRequest&, const PayloadTokenRecord&,
        const std::shared_ptr<detail::ManagedResourcePayload>& expectedPayload = {},
        const std::shared_ptr<detail::ResourcePayloadLeaseState>& occupation = {},
        const HostBorrowIdentity& taskAuthority = {});

    template <typename T>
    [[nodiscard]] static ResourceSlotHandle ToSlot(Handle<T> handle) noexcept {
        return ResourceSlotHandle{handle.Index, handle.Generation};
    }

    template <typename T>
    [[nodiscard]] static Handle<T> ToTyped(
        ResourceSlotHandle handle) noexcept {
        return Handle<T>{handle.Index, handle.Generation};
    }

    template <typename T>
    [[nodiscard]] Result<TypeId> RequestedTypeId() const {
        auto data = ResolveDataUntyped(RuntimeTypeRequestOf<T>());
        if (data) {
            return Result<TypeId>::Success(data.Value()->StableType);
        }
        if constexpr (HasStableTypeId<T>) {
            return Result<TypeId>::Success(StableTypeIdOf<T>());
        }
        return Result<TypeId>::Failure(data.GetError());
    }

    template <typename T>
    Result<const Resource*> Require(Handle<T> handle) const {
        const auto* resource = _resources.Get(ToSlot(handle));
        if (resource == nullptr) {
            return Result<const Resource*>::Failure(
                "resource.invalid_handle",
                "The resource Handle is stale or inactive.");
        }
        if (resource->Type != StableTypeIdOf<T>()) {
            return Result<const Resource*>::Failure(
                "resource.type_mismatch",
                "The resource Handle type does not match its Core record.");
        }
        return Result<const Resource*>::Success(resource);
    }

    template <typename T>
    Result<Resource*> RequireMutable(Handle<T> handle) {
        auto* resource = _resources.Get(ToSlot(handle));
        if (resource == nullptr) {
            return Result<Resource*>::Failure(
                "resource.invalid_handle",
                "The resource Handle is stale or inactive.");
        }
        if (resource->Type != StableTypeIdOf<T>()) {
            return Result<Resource*>::Failure(
                "resource.type_mismatch",
                "The resource Handle type does not match its Core record.");
        }
        return Result<Resource*>::Success(resource);
    }

    static Result<void> PrepareBindingRecord(
        Resource& resource,
        ResourceBinding candidate);
    [[nodiscard]] static std::uint64_t
    AllocatePayloadLeaseProviderId() noexcept;
    static Result<void> CommitBindingRecord(Resource& resource);
    static void RollbackBindingRecord(Resource& resource) noexcept;
    Result<ResourceSlotHandle> AllocateUntypedLocked(
        TypeId type,
        ModuleGenerationOwner owner);
    Result<void> ReleaseSlotLocked(
        ResourceSlotHandle handle,
        ModuleGenerationOwner& owner,
        std::optional<Resource>& retired);
    void FinishReleasedResource(
        ModuleGenerationOwner owner,
        std::optional<Resource> retired) noexcept;
    Result<void> ReleaseSlot(ResourceSlotHandle handle, bool allowAlreadyRetired = false,
        ModuleGenerationOwner expectedOwner = {});
    Result<void> ReleaseTypedUntyped(
        TypeId type,
        ResourceSlotHandle handle);
    Result<ResourceSlotHandle> LoadManagedUntyped(
        ResourceAddress address,
        const DataCatalogEntry& data,
        bool independent = false);
    Result<ResourceSlotHandle> LoadTypedUntyped(RuntimeTypeRequest type,
        ResourceAddress address, bool independent);
    Result<std::shared_ptr<detail::ManagedResourcePayload>>
    AcquireManagedUntyped(TypeId type, ResourceSlotHandle handle, bool write = false) const;
    Result<abi::ResourceAccessBindingView> DeclarePayloadAccess(
        abi::ResourceLeaseRequest request, const void* nativeType = nullptr,
        ModuleGenerationOwner nativeOwner = {}, ResourceReloadTransaction* candidate = nullptr,
        TyeResourceViewKeyV1 view = {},
        const std::shared_ptr<const ResourceConfigurationAuthority>& authority = {},
        const TyeResourceBindingRequestV1* complete = nullptr);
    Result<abi::ResourcePayloadView> BorrowPreparedPayload(abi::ResourceLeaseToken,
        const abi::ExecutionContextIdentity&, bool stableView);
    Result<abi::ResourcePayloadView> BorrowPayload(
        abi::ResourceLeaseToken binding,
        const abi::ResourceLeaseRequest& request);
    Result<void> ReleasePayloadToken(abi::ResourceLeaseToken token);
    Result<abi::ResourcePayloadView> QueryPayloadLease(
        abi::ResourceLeaseToken token) const;
    void EndPayloadExecution(
        const abi::ExecutionContextIdentity& execution) noexcept;
    void DrainPayloadTokens() noexcept;
    static std::uint32_t DeclarePayloadAccessCallback(
        void* context,
        const abi::ResourceLeaseRequest* request,
        abi::ResourceAccessBindingView* outBinding,
        abi::ModuleError* outError) noexcept;
    static std::uint32_t BorrowPayloadCallback(
        void* context,
        abi::ResourceLeaseToken binding,
        const abi::ResourceLeaseRequest* request,
        abi::ResourcePayloadView* outView,
        abi::ModuleError* outError) noexcept;
    static std::uint32_t ReleasePayloadTokenCallback(
        void* context,
        abi::ResourceLeaseToken token,
        abi::ModuleError* outError) noexcept;
    static std::uint32_t QueryPayloadLeaseCallback(
        void* context,
        abi::ResourceLeaseToken token,
        abi::ResourcePayloadView* outView,
        abi::ModuleError* outError) noexcept;
    static void EndPayloadExecutionCallback(
        void* context,
        const abi::ExecutionContextIdentity* execution) noexcept;
    Result<void> DetachManagedSource(
        ResourceSlotHandle handle,
        const std::shared_ptr<detail::ManagedResourcePayload>& payload);
    Result<detail::ErasedResourceValue> CopyManagedUntyped(
        const DataCatalogEntry& data,
        ResourceSlotHandle handle) const;
    Result<std::shared_ptr<const DataCatalogEntry>> ResolveDataUntyped(
        RuntimeTypeRequest type) const;
    Result<ResourceLayoutIdentity> CaptureLayoutLocked(
        TypeId type,
        ResourceSlotHandle handle) const;
    [[nodiscard]] bool RefreshLayoutProofLocked(
        TypeId type,
        ResourceSlotHandle handle,
        Resource& resource) noexcept;

    [[nodiscard]] static std::string ManagedKey(
        std::string_view address,
        TypeId type);
    [[nodiscard]] std::uint64_t ManagedMembershipGeneration(
        std::string_view source) const noexcept;
    [[nodiscard]] Result<std::uint64_t>
    RequireManagedMembershipGeneration(std::string_view source) const;
    [[nodiscard]] Result<void> EnsureManagedMembershipGeneration(
        std::string_view source);
    [[nodiscard]] bool BumpManagedMembershipGeneration(
        std::string_view source) noexcept;
    [[nodiscard]] bool ManagedMembershipGenerationHealthy() const noexcept;

    EventLog& _events;
    BudgetLedger* _reloadBudget = nullptr;
    std::shared_ptr<detail::ResourceMetadataMemory> _metadataMemory;
    std::shared_ptr<detail::ResourceHostProviderState> _hostProviderState;
    std::uint64_t _payloadLeaseProviderId = 0;
    mutable std::mutex _payloadLeaseMutex;
    std::unordered_map<std::uint64_t, PayloadTokenRecord> _payloadTokens;
    std::uint64_t _nextPayloadToken = 1;
    mutable std::recursive_mutex _resourceMutex;
    mutable std::atomic<std::size_t> _configurationOperations{0};
    std::shared_ptr<ResourceConfigurationAuthority> _configurationAuthority;
    GenerationalSlotMap<Resource, ResourceSlotHandle> _resources;
    std::unordered_map<std::string, ResourceSlotHandle> _managedByAddress;
    std::unordered_map<std::string, std::uint64_t>
        _managedMembershipGenerations;
    bool _membershipGenerationInvariantBroken = false;
    std::unordered_map<
        RuntimeTypeKey,
        std::shared_ptr<const DataCatalogEntry>> _dataByRuntimeType;
    std::unordered_map<TypeId, RuntimeTypeKey> _runtimeTypeByStableType;
    std::unordered_map<TypeId, std::shared_ptr<LocalCodecState>> _localCodecs;
    std::vector<std::shared_ptr<ModuleCodecState>> _moduleCodecs;
    const ResourceReloadTransaction* _codecReloadReservation = nullptr;
    std::unique_ptr<Implementation> _implementation;
};

static_assert(sizeof(Handle<struct TypedHandleSizeProbe>) == 8);

}  // namespace tye

#endif  // TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MANAGER_HPP
