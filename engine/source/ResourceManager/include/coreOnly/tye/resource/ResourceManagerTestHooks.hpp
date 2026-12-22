#ifndef TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MANAGER_TEST_HOOKS_HPP
#define TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MANAGER_TEST_HOOKS_HPP

// Internal test contract. This header is never installed for modules.

#include <cstdint>
#include <cstddef>
#include <memory>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceIdentity.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye { class ResourceReloadHostTransaction; class ResourceManager; }

namespace tye::resource_manager_test {
// Passive original payload allocation/reservation and owner observation.
struct PayloadStorageAccess {
    struct Observation {
        const void* Storage = nullptr;
        std::uint64_t Reservation = 0;
        std::weak_ptr<const void> Owner, ValueOwner;
    };
    static Observation Capture(ResourceManager&, ResourceSlotHandle) noexcept;
};
struct ReloadBaseStorageAccess {
    struct Observation {
        const void* Transaction = nullptr;
        const void* Metadata = nullptr;
        const void* Bridge = nullptr;
        std::uint64_t Reservation = 0;
        std::weak_ptr<const void> MetadataOwner;
    };
    static Observation Capture(const std::shared_ptr<ResourceReloadHostTransaction>&) noexcept;
};
using CodecStorageHook = void (*)(bool candidate, const void* state, const void* codec,
    std::uint64_t reservation, std::weak_ptr<const void>, std::weak_ptr<const void>) noexcept;
// Passive original registered/candidate metadata observation before publication.
void SetCodecStoragePreparedHook(CodecStorageHook) noexcept;
enum class ResourceMutex : std::uint8_t { Provider, ReloadMetadata, PayloadLease, Registry, GlobalMetadata, PayloadAccess, LoadScope, BindingPreparation, LoadCancellation };
using ResourceProviderWaitHook = void (*)(const void* condition);
// Original shutdown CV boundary, only when a real provider call remains active.
void SetResourceProviderWaitHook(ResourceProviderWaitHook hook) noexcept;
using ResourcePayloadWaitHook = void (*)(const void* condition);
// Facility probes only, immediately before an actual blocked payload wait.
void SetResourcePayloadWaitHook(ResourcePayloadWaitHook) noexcept;
using PayloadLeaseMetadataHook = void (*)(std::uint64_t before, std::uint64_t after, std::size_t required) noexcept;
// Numeric evidence at the original lease owner creation, before token insertion.
void SetPayloadLeaseMetadataHook(PayloadLeaseMetadataHook) noexcept;
// Original mutex identity and acquisition mode. Default null; isolated Host
// facility probes only, never a module callback or replacement lock.
using ResourceMutexHook = void (*)(ResourceMutex, const void*, bool tryOnly);
void SetResourceMutexHook(ResourceMutexHook hook) noexcept;
// Passive source-scan I/O evidence. Resident byte count is zero for a streaming
// hash, otherwise the full admitted source buffer. Called without PipelineMutex; copy evidence
// only, do not enter the runtime. Never installed for ordinary operation.
using SourceScanReadHook = void (*)(const char*, std::size_t) noexcept;
void SetSourceScanReadHook(SourceScanReadHook) noexcept;
using ImportOutputAllocationFailureHook = bool (*)() noexcept;
void SetImportOutputAllocationFailureHook(ImportOutputAllocationFailureHook) noexcept;

// Passive boundary observation, never installed or enabled by default. The
// callback must not enter the runtime; view pointers are valid only in this call.
using ViewEvidenceHook = void (*)(const char*, const TyeAbiResourceViewV1*) noexcept;
void SetViewEvidenceHook(ViewEvidenceHook hook) noexcept;
// Passive original-token evidence for native Task isolation tests. Called under
// the token registry: copy numeric values only, never reenter or block.
using TaskLeaseEvidenceHook = void (*)(std::uint64_t, std::uint64_t) noexcept;
void SetTaskLeaseEvidenceHook(TaskLeaseEvidenceHook) noexcept;
// Isolated boundary fixtures only: advance the original identity owner,
// never reset/rewind an exhausted counter or create a second namespace.
bool SeedNextPayloadLeaseProviderIdentityForTesting(std::uint64_t) noexcept;
bool SeedNextPayloadTokenIdentityForTesting(ResourceManager&, std::uint64_t) noexcept;
bool SeedNextResourceLoadScopeIdentityForTesting(std::uint64_t) noexcept;
enum class PipelineIdentity : std::uint8_t { SourceObservation, CandidateFile };
bool SeedNextPipelineIdentityForTesting(ResourceManager&, PipelineIdentity, std::uint64_t) noexcept;

// Host-side service registration seam; no public/plugin ABI.
enum class PipelineLifecyclePhase : std::uint8_t {
    BeforeReturn, ShutdownObserve, ActivePackagePrepared, SourceFollowerPrepared,
    ScopedLoadJoined, ServiceStorageReleasing, CandidateCleanupStarted,
    CandidateCleanupEnumerated, CandidateFileWritten, CandidateCleanupBeforeFileOperation,
    ConfigurationCommittedReady, CacheMaintenanceFailed, CacheMaintenanceRetryFinished,
    CacheMaintenanceFinished, ConfigurationAbortedReady, CatalogOwnerReleasing, ImporterOwnerReleasing,
    WatcherPreparationReturned, SourceHashStarted, SourceHashRead, SourceInstancePrepared, SourceInputRead,
    SourceImportHashStarted, SourceImportHashRead
};
using PipelineLifecycleHook = void (*)(PipelineLifecyclePhase) noexcept;
void SetPipelineLifecycleHook(PipelineLifecycleHook hook) noexcept;
using PipelineServiceHook = void (*)() noexcept;
void SetPipelineServiceHook(PipelineServiceHook hook) noexcept;
void SetReplacementVersionHook(PipelineServiceHook hook) noexcept;
// Default-null allocation-failure seam immediately before retaining a prepared
// candidate. Return true to reject that allocation; never enter runtime APIs.
using CandidateRetentionFailureHook = bool (*)() noexcept;
void SetCandidateRetentionFailureHook(CandidateRetentionFailureHook hook) noexcept;
bool AdvanceConfigurationGeneration(ResourceManager&, std::uint64_t) noexcept;
std::uint64_t ConfigurationGeneration(ResourceManager&) noexcept;

enum class CodecPublicationMutex : std::uint8_t { Pipeline, Loads, Resource, PayloadLease };

enum class ReloadPublicationPhase : std::uint8_t { Preflighted, CommitBegin, Busy, Invalid, Committed };
enum class ReloadBusyMutex : std::uint8_t { None, Pipeline, Loads, Resource };
enum class ReloadNoActionState : std::uint8_t { Unclassified, Disabled, Armed, Claimed, Finished };
enum class ReloadDisableReason : std::uint8_t {
    None, CaptureBindingAccessProof, DiscardPreparedCodecs, DiscardAlreadyClaimed,
    CandidateLoad, CandidateAccess, Rollback, NewCodecLoad, ScopedLoad, ScopedLoadAccess
};
// Pure values captured at the first successful Preflight, not live container
// state at Commit. No pointer, borrow or plugin-owned storage crosses this hook.
struct ReloadPublicationObservation final {
    ModuleGenerationOwner PreviousOwner;
    ModuleGenerationOwner CandidateOwner;
    std::size_t TransferCount = 0;
    std::size_t CandidateCount = 0;
    std::size_t StagedCount = 0;
    std::size_t RetainedPreviousCount = 0;
    std::size_t CodecMappings = 0;
    std::size_t CodecVersions = 0;
    std::size_t PreviousOwnedResources = 0;
    bool HasPreflightCounts = false;
    ReloadNoActionState ClassificationBefore = ReloadNoActionState::Unclassified;
    ReloadNoActionState ClassificationAfter = ReloadNoActionState::Unclassified;
    bool NoActionPredicate = false;
    std::size_t CodecPreparationsInFlight = 0;
    bool OwnCodecReservation = false;
    bool HasCodecUpgrade = false;
    bool CodecAuthority = false;
    // Separate sampling times: immutable preflight above, current atomics below.
    ReloadNoActionState CurrentNoAction = ReloadNoActionState::Unclassified;
    // None means uncollected/not yet published, not proof of no transition.
    ReloadDisableReason FirstDisableReason = ReloadDisableReason::None;
    ReloadNoActionState FirstDisableFrom = ReloadNoActionState::Unclassified;
    ReloadPublicationPhase Phase = ReloadPublicationPhase::Preflighted;
    ReloadBusyMutex BusyMutex = ReloadBusyMutex::None;
};
// Default null. Receiver must be noexcept, bounded, allocation-free and must
// not wait, print, enter runtime APIs or retain any runtime object.
using ReloadPublicationHook = void (*)(const ReloadPublicationObservation&) noexcept;
void SetReloadPublicationHook(ReloadPublicationHook hook) noexcept;
// Default-null bounded test barrier. No runtime calls in this hook; the test's
// other thread owns any competing operation. No public ABI or retained pointer.
enum class ReloadLifecyclePhase : std::uint8_t {
    CodecPreparedBeforeSeal, TerminalClaimed, BeforeHostPromotion, CandidateBeforeDecode
};
using ReloadLifecycleHook = void (*)(ReloadLifecyclePhase, ModuleGenerationOwner) noexcept;
void SetReloadLifecycleHook(ReloadLifecycleHook) noexcept;
void NotifyReloadLifecycle(ReloadLifecyclePhase, ModuleGenerationOwner) noexcept;
// Attach a test-owned destructor to the actual layout-proof lifetime without
// changing its identity, revision or claims. The original proof remains owned.
bool ObserveResourceRetirement(ResourceManager&, ResourceSlotHandle, std::shared_ptr<void>) noexcept;
ModuleGenerationOwner CodecReservationOwner(ResourceManager&) noexcept;
// Invoke the test-owned barrier while holding one actual publication mutex.
// Never blocks acquiring the mutex; no test callback is stored in the Manager.
bool TryWithCodecPublicationMutex(ResourceManager&, CodecPublicationMutex,
                                  void (*)(void*) noexcept, void*);

// Snapshot/pin one payload, release the registry, then try its actual state
// mutex. The test-owned bounded barrier observes counts without changing them.
// No callback is stored and no provider/module code may run in the barrier.
bool TryWithPayloadAdmissionMutex(ResourceManager&, ResourceSlotHandle,
    void (*)(void*, std::size_t readers, bool writer) noexcept, void*);

enum class RegistryPhase : std::uint8_t {
    ReleaseLocked,
    ResourceHostClaimed,
    ResourceHostReleasing,
    ProviderClaimed,
};

enum class PayloadLeasePhase : std::uint8_t {
    OccupationInserted,
    LeaseInsertedBeforeArm,
    EndExecutionBeforeTokenLock,
    BeforeContentAdmission,
    ProofRevisionValidated,
    BeforeViewAllocation,
};

enum class PayloadLeaseAllocationFailure : std::uint8_t {
    None,
    BindingToken,
    LeaseToken,
};

enum class ReloadCleanupFailure : std::uint8_t {
    None,
    CorruptReservationToken,
    CandidateTrackingAllocation,
    StagedBindingAllocation,
    MetadataAllocator,
};

using RegistryHook = void (*)(RegistryPhase) noexcept;
using PayloadLeaseHook = void (*)(PayloadLeasePhase) noexcept;

void SetRegistryHook(RegistryHook hook) noexcept;
void SetPayloadLeaseHook(PayloadLeaseHook hook) noexcept;
void FailNextPayloadLeaseAllocation(
    PayloadLeaseAllocationFailure failure) noexcept;
void FailNextReloadCleanup(ReloadCleanupFailure failure) noexcept;
bool ProbeReloadMetadataAllocation(ResourceReloadHostTransaction& transaction,
                                   std::size_t bytes, std::size_t alignment) noexcept;

}  // namespace tye::resource_manager_test

#endif  // TYE_CORE_RESOURCE_MANAGER_CONTROL_RESOURCE_MANAGER_TEST_HOOKS_HPP
