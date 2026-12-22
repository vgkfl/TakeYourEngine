#pragma once

// One pipeline state, shared privately by its implementation files.
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceBoundary.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <common/include/coreOnly/tye/common/WorkLifecycle.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceMemoryAccounting.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <list>
#include <memory>
#include <map>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#if defined(__APPLE__) || defined(__linux__)
#include <sys/stat.h>
#endif

#include "../service/DynamicLibrary.hpp"
#include "../service/ResourceImportPreparation.hpp"
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>


namespace tye::resource_pipeline_detail {
extern std::atomic<resource_manager_test::SourceScanReadHook> SourceScanReadHookForTesting;
// A scan hint, never a publication proof. Content is still checked before
// import publication, on explicit refresh and on periodic watcher audits.
struct InputFileStamp final {
    bool Valid = false,Exists=false;
    std::uint64_t Device = 0, Inode = 0, Bytes = 0;
    std::int64_t ModifiedSeconds = 0, ModifiedNanos = 0, ChangedSeconds = 0, ChangedNanos = 0;
    friend bool operator==(const InputFileStamp&, const InputFileStamp&) = default;
};
inline InputFileStamp CaptureInputFileStamp(const std::filesystem::path& path) noexcept {
    InputFileStamp result;
#if defined(__APPLE__) || defined(__linux__)
    struct stat info{};
    if(::lstat(path.c_str(),&info)!=0)return result;
    result.Exists=true;
    if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) return result;
    result.Valid = true; result.Device = info.st_dev; result.Inode = info.st_ino; result.Bytes = info.st_size;
#if defined(__APPLE__)
    result.ModifiedSeconds = info.st_mtimespec.tv_sec; result.ModifiedNanos = info.st_mtimespec.tv_nsec;
    result.ChangedSeconds = info.st_ctimespec.tv_sec; result.ChangedNanos = info.st_ctimespec.tv_nsec;
#else
    result.ModifiedSeconds = info.st_mtim.tv_sec; result.ModifiedNanos = info.st_mtim.tv_nsec;
    result.ChangedSeconds = info.st_ctim.tv_sec; result.ChangedNanos = info.st_ctim.tv_nsec;
#endif
#endif
    return result;
}
struct SourceFileStamp final {
    bool Valid=false;
    InputFileStamp Source,Metadata;
    friend bool operator==(const SourceFileStamp&,const SourceFileStamp&)=default;
};
inline SourceFileStamp CaptureSourceFileStamp(const std::filesystem::path& path){
    auto metadata=path;metadata+=".tyemeta";SourceFileStamp result;
    result.Source=CaptureInputFileStamp(path);result.Metadata=CaptureInputFileStamp(metadata);
    result.Valid=result.Source.Valid && (!result.Metadata.Exists || result.Metadata.Valid);return result;
}
extern std::atomic<resource_manager_test::PipelineLifecycleHook> PipelineLifecycleHookForTesting;
} // namespace tye::resource_pipeline_detail

namespace tye { using namespace resource_pipeline_detail; }

namespace tye::resource_pipeline_detail {
extern std::atomic<resource_manager_test::PipelineServiceHook> PipelineServiceHookForTesting;

extern std::atomic<resource_manager_test::PipelineServiceHook> ReplacementVersionHookForTesting;
extern std::atomic<resource_manager_test::CandidateRetentionFailureHook> CandidateRetentionFailureHookForTesting;

// Locals may become the final object/code/budget owner on any failure exit.
// Restore the caller's lock state after returning those owners, including
// unwinding from one of the existing off-lock preparation steps. No allocation
// or second deferred queue is needed for an uninstalled candidate.
template <typename Release>
class PipelineExitRelease final {
public:
    PipelineExitRelease(std::unique_lock<std::recursive_mutex>* lock, Release release) noexcept
        : _lock(lock), _release(std::move(release)),
          _restore(lock != nullptr && lock->owns_lock()) {}
    ~PipelineExitRelease() {
        if (_lock != nullptr && _lock->owns_lock()) _lock->unlock();
        _release();
        if (_restore) _lock->lock();
    }
    PipelineExitRelease(const PipelineExitRelease&) = delete;
    PipelineExitRelease& operator=(const PipelineExitRelease&) = delete;
private:
    std::unique_lock<std::recursive_mutex>* _lock;
    Release _release;
    bool _restore;
};

template <typename Owner>
void ReleaseUninstalledCandidate(Owner& owner) noexcept {
    if (!owner) return;
    // Keep charges through the complete object/code-pin destruction even if
    // another caller has already drained the duplicate deferred budget token.
    auto budget = std::move(owner->Budget);
    auto publishedBudget = std::move(owner->PublishedBudget);
    owner.reset();
}
} // namespace tye::resource_pipeline_detail

namespace tye::resource_manager_test {
void SetPipelineLifecycleHook(PipelineLifecycleHook hook) noexcept;

void SetReplacementVersionHook(PipelineServiceHook hook) noexcept;

void SetPipelineServiceHook(PipelineServiceHook hook) noexcept;
} // namespace tye::resource_manager_test

namespace tye::resource_pipeline_detail {
using resource_internal::PackageImportSink;

struct ResourceStartupTiming final {
    const char* Path = std::getenv("TYE_STARTUP_PHASE_TRACE");
    const char* Phase;
    const char* Name;
    std::chrono::steady_clock::time_point Begin;
    ResourceStartupTiming(const char* phase, const char* name) noexcept
        : Phase(phase), Name(name), Begin(Path ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
    ~ResourceStartupTiming() {
        if (!Path) return;
        const auto end = std::chrono::steady_clock::now();
        if (auto* trace = std::fopen(Path, "a")) {
            std::fprintf(trace, "resource.%s\t%s\t%lld\t%lld\n", Phase, Name,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(Begin.time_since_epoch()).count()),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - Begin).count()));
            std::fclose(trace);
        }
    }
};

extern thread_local WorkLifecycle* ScopedLoadCancellation;

extern thread_local const ResourceConfigurationAuthority* ScopedConfigurationCancellation;

struct ConfigurationCancellationGuard final {
    const ResourceConfigurationAuthority* Previous;
    explicit ConfigurationCancellationGuard(const ResourceConfigurationAuthority* authority) noexcept
        : Previous(std::exchange(ScopedConfigurationCancellation, authority)) {}
    ~ConfigurationCancellationGuard() { ScopedConfigurationCancellation = Previous; }
};

extern thread_local decltype(std::chrono::steady_clock::time_point::max()) ScopedLoadDeadline;

struct ScopedLoadCancellationGuard final {
    WorkLifecycle* Previous;
    std::chrono::steady_clock::time_point PreviousDeadline;
    explicit ScopedLoadCancellationGuard(WorkLifecycle& work,
        std::chrono::steady_clock::time_point deadline, bool independentOperation = false) noexcept
        : Previous(std::exchange(ScopedLoadCancellation, &work)),
          PreviousDeadline(std::exchange(ScopedLoadDeadline,
              independentOperation ? deadline : std::min(ScopedLoadDeadline, deadline))) {}
    ~ScopedLoadCancellationGuard() {
        ScopedLoadCancellation = Previous;
        ScopedLoadDeadline = PreviousDeadline;
    }
};

bool InjectResourceConfigurationFailure(std::string_view stage) noexcept;

bool InjectResourceCandidateCleanupFailure(std::string_view stage) noexcept;

std::filesystem::recursive_directory_iterator MakeCandidateIterator(
    const std::filesystem::path& root,
    std::filesystem::directory_options options,
    std::error_code& error);

std::string CandidateCacheName(const std::filesystem::path& path);

bool RemoveCandidate(
    const std::filesystem::path& path,
    std::error_code& error) noexcept;

std::uint64_t FingerprintText(
    std::uint64_t value,
    std::string_view text) noexcept;

class VectorResourceWriter final : public ResourceWriter {
public:
    bool WriteBytes(const void* data, std::size_t size) noexcept override {
        if (size == 0) {
            return true;
        }
        if (data == nullptr) {
            return false;
        }
        try {
            const auto* bytes = static_cast<const std::byte*>(data);
            Bytes.insert(Bytes.end(), bytes, bytes + size);
            return true;
        } catch (...) {
            return false;
        }
    }

    std::vector<std::byte> Bytes;
};

[[nodiscard]] std::string ErrorCode(
    const ResourceModuleError& error,
    std::string fallback);

[[nodiscard]] std::string ErrorMessage(
    const ResourceModuleError& error,
    std::string fallback);

[[nodiscard]] std::string NormalizeExtension(std::string extension);

struct ParsedResourceAddress final {
    std::filesystem::path RelativeSource;
    std::string Subresource;
    std::string Canonical;
};

Result<ParsedResourceAddress> ParseAddress(const ResourceAddress& address);

// Cache paths are emitted below an approved canonical root. Recheck before
// file mutation so a replaced parent symlink cannot redirect a retained path.
bool CanonicalCacheFile(const std::filesystem::path& path, std::error_code& error);

Result<detail::ErasedResourceValue> DeserializeEntry(
    const service::ResourcePackageEntry& entry,
    const detail::ResourceCodec& data,
    RuntimeTypeKey runtimeType,
    std::shared_ptr<void> lease = {});

const service::ResourcePackageEntry* SelectEntry(
    const service::ResourcePackage& package,
    const ParsedResourceAddress& address,
    TypeId type,
    Error& error);
} // namespace tye::resource_pipeline_detail

namespace tye {
struct ResourceManager::Implementation final {
    using CacheMaintenanceKind = resource_internal::CacheMaintenanceKind;
    using CacheMaintenanceOperation =
        resource_internal::CacheMaintenanceOperation;
    using PendingUpdate = resource_internal::PendingUpdate;
    using PreparedPayload = resource_internal::PreparedPayload;
    using PendingMap =
        std::map<std::string, std::unique_ptr<PendingUpdate>>;
    using ArtifactMap = std::map<
        std::string,
        std::shared_ptr<const service::ResourcePackage>>;
    using BudgetMap =
        std::map<std::string, std::shared_ptr<BudgetReservation>>;
    using ImportedPackage = BudgetOwnedValue<service::ResourcePackage>;

    struct PreparedSourceStamp final {
        // The immutable package and its accounting token travel together.
        std::shared_ptr<BudgetReservation> Budget;
        std::shared_ptr<const service::ResourcePackage> Artifact;
        std::uint64_t ObservationGeneration = 0;
        std::uint64_t Configuration = 0;
    };

    struct ModuleSlot final {
        ResourceImporterManifest Manifest;
        std::optional<resource_service::DynamicLibrary> Library;
        TyeResourceImporterV1 Interface{};
        // Actual load scopes share the original instance while budget/decode
        // work temporarily drops PipelineMutex. Import itself stays serialized.
        std::size_t Uses = 0;
    };

    // One load use, or a provisional/detached original importer owner.
    // Record/adopt the result before physical return outside the borrowed lock.
    struct ImporterOwner final {
        explicit ImporterOwner(std::unique_lock<std::recursive_mutex>* lock = nullptr) noexcept : Lock(lock) {}
        void FinishUseLocked() noexcept;
        ~ImporterOwner();
        ImporterOwner(const ImporterOwner&) = delete;
        ImporterOwner& operator=(const ImporterOwner&) = delete;
        ImporterOwner(ImporterOwner&& other) noexcept
            : Library(std::move(other.Library)), Interface(std::exchange(other.Interface, {})),
              UseSlot(std::exchange(other.UseSlot, nullptr)),
              Lock(std::exchange(other.Lock, nullptr)), Events(other.Events), ModuleId(other.ModuleId),
              LogUnload(std::exchange(other.LogUnload, false)) {}
        std::optional<resource_service::DynamicLibrary> Library;
        TyeResourceImporterV1 Interface{};
        ModuleSlot* UseSlot = nullptr;
        std::unique_lock<std::recursive_mutex>* Lock;
        EventLog* Events = nullptr;
        std::string_view ModuleId;
        bool LogUnload = false;
    };

    struct CatalogState final {
        CatalogState(resource_service::DynamicLibrary library, TyeResourceCatalogV1 interface) noexcept
            : Library(std::move(library)), Interface(interface) {}
        ~CatalogState() {
            Codecs.clear();
            if (Interface.Release != nullptr) Interface.Release(Interface.Context);
        }
        resource_service::DynamicLibrary Library;
        TyeResourceCatalogV1 Interface{};
        std::vector<std::unique_ptr<detail::ResourceCodec>> Codecs;
    };

    struct SourceContents final {
        // Return the input charge only after its byte storage is destroyed.
        BudgetReservation Budget;
        std::vector<std::byte> Bytes;
        BudgetReservation MetadataBudget;
        std::vector<std::byte> Metadata;
        bool MetadataPresent=false;
        service::ResourceDigest Hash{};
        SourceFileStamp Stamp{};
    };

    struct SourceEvidence final {
        service::ResourceDigest Hash{};
        SourceFileStamp Stamp{};
    };

    struct ImportCandidate final {
        std::filesystem::path Source;
        std::filesystem::path Relative;
        std::span<const std::byte> Contents;
        service::ResourceDigest Hash{};
        std::uint64_t ObservationGeneration;
        std::span<const std::byte> Metadata;
        bool MetadataPresent=false;
    };

    enum class SourceFailureStage { ImporterSetup, Import, CandidateAdmission, FixedBudget };

    struct LastSourceError final {
        std::string Code;
        std::string Message;
        SourceFailureStage Stage;
        resource_internal::ImportFailureKind Kind = resource_internal::ImportFailureKind::Retryable;
        service::ResourceDigest SourceHash{};
        std::uint64_t Configuration = 0;
        std::uint64_t Interpretation = 0;
    };

    class PayloadLockBatchGuard final {
    public:
        explicit PayloadLockBatchGuard(
            std::vector<PreparedPayload>& payloads) noexcept
            : _payloads(&payloads) {}

        ~PayloadLockBatchGuard() { Unlock(); }

        PayloadLockBatchGuard(const PayloadLockBatchGuard&) = delete;
        PayloadLockBatchGuard& operator=(const PayloadLockBatchGuard&) = delete;

        bool TryLockAll() {
            for (auto& payload : *_payloads) {
                if (!payload.TryLockForPublication()) {
                    return false;
                }
            }
            return true;
        }

        void Unlock() noexcept {
            if (_payloads == nullptr) return;
            for (auto& payload : *_payloads) {
                payload.UnlockAfterPublication();
            }
            _payloads = nullptr;
        }

    private:
        std::vector<PreparedPayload>* _payloads = nullptr;
    };

    struct ObservedSource final {
        service::ResourceDigest Hash{};
        std::uint64_t Generation = 0;
        bool Exists = false;
        SourceFileStamp ScanStamp{};
        std::chrono::steady_clock::time_point ContentCheckedAt{};
        bool PendingPackageWarningEmitted = false;
    };

    struct ServiceActivation final {
        std::mutex Mutex;
        std::condition_variable_any Wake;
        bool Active = false;
    };

    // Each service captures stable control/queue storage, rather than looking
    // up whichever service happens to be current after configuration changes.
    struct PreparedConfiguration;
    struct ServiceState final {
        explicit ServiceState(const std::shared_ptr<detail::ResourceMetadataMemory>& memory)
            : MaintenanceRing(detail::ResourceMetadataAllocator<CacheMaintenanceOperation>(memory)) {}
        ~ServiceState() {
            if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                hook(resource_manager_test::PipelineLifecyclePhase::ServiceStorageReleasing);
        }
        std::atomic<bool> RefreshRequested{false};
        std::mutex MaintenanceMutex;
        std::condition_variable MaintenanceWake;
        std::vector<CacheMaintenanceOperation,
            detail::ResourceMetadataAllocator<CacheMaintenanceOperation>> MaintenanceRing;
        std::size_t MaintenanceHead = 0;
        std::size_t MaintenanceTail = 0;
        std::size_t MaintenanceCount = 0;
        std::size_t MaintenanceBytes = 0;
        std::size_t MaxMaintenanceBytes = 0;
        std::size_t MaxMaintenanceRetries = 0;
        bool MaintenanceStopping = false;
        bool MaintenancePauseRequested = false;
        bool MaintenancePaused = false;
        std::atomic<bool> MaintenanceReturned{true};
        bool RetirementControlled = false;
        PreparedConfiguration* Retirement = nullptr;
        std::uint64_t ReleaseGeneration = 0;
        bool ReleasePumpComplete = false;
        bool StartupRequested = false;
        std::atomic<bool> StartupComplete{false};
        std::jthread MaintenanceWorker;
        std::mutex WatchMutex;
        std::condition_variable_any WatchWake;
        std::jthread Watcher;
        bool WatchPauseRequested = false;
        bool WatchPaused = false;
        bool WatcherExited = true;
        std::atomic<bool> WatcherReturned{true};
        std::uint32_t PollMilliseconds = 0;
        std::shared_ptr<ServiceActivation> Activation;
    };

    explicit Implementation(
        ResourceManager& owner,
        EventLog& events,
        BudgetLedger* budget);

    Result<std::shared_ptr<BudgetReservation>> ReserveManagedPayloadBudget(
        const detail::ErasedResourceValue& value,
        std::string_view address,
        std::string_view source,
        std::string_view key,
        std::uint64_t generation);

    Result<std::shared_ptr<BudgetReservation>> ReservePackageBudget(
        const service::ResourcePackage& package,
        std::uint64_t generation,
        const std::shared_ptr<BudgetReservation>& preparedBudget = {});

    Result<void> InstallActivePackage(
        service::ResourcePackage package,
        const std::string& key,
        const service::ResourceDigest& hash,
        std::unique_lock<std::recursive_mutex>& pipelineLock,
        const std::shared_ptr<BudgetReservation>& preparedBudget = {});

    // Covers the entire Host operation, including deferred destructors after an
    // importer callback returns. Service loops also hold a registration until
    // their last access to this Implementation. No pipeline lock in preflight.
    struct Activity final {
        Implementation* Owner = nullptr;
        explicit Activity(Implementation& owner) noexcept {
            if (owner.Lifecycle.TryBeginExecution()) Owner = &owner;
        }
        Activity(const Activity&) = delete;
        Activity& operator=(const Activity&) = delete;
        Activity(Activity&& other) noexcept : Owner(std::exchange(other.Owner, nullptr)) {}
        ~Activity() { Finish(); }
        void Finish() noexcept {
            if (Owner == nullptr) return;
            auto* owner = std::exchange(Owner, nullptr);
            if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                hook(resource_manager_test::PipelineLifecyclePhase::BeforeReturn);
            // LAST access to Owner. Host may destroy it immediately after the
            // release CAS becomes visible. No notification, logging or hook here.
            static_cast<void>(owner->Lifecycle.ConfirmExecutionExited());
        }
        explicit operator bool() const noexcept { return Owner != nullptr; }
    };

    struct SourcePreparation final {
        Implementation* Owner = nullptr;
        explicit SourcePreparation(Implementation& owner) noexcept : Owner(&owner) {}
        SourcePreparation(const SourcePreparation&) = delete;
        SourcePreparation& operator=(const SourcePreparation&) = delete;
        SourcePreparation(SourcePreparation&& other) noexcept : Owner(std::exchange(other.Owner, nullptr)) {}
        ~SourcePreparation() {
            if (Owner) Owner->ActivePreparations.fetch_sub(1, std::memory_order_release);
        }
    };
    Result<SourcePreparation> BeginSourcePreparation() noexcept;

    Result<void> PrepareShutdown(std::chrono::steady_clock::time_point deadline);

    ~Implementation();

    // Stack-owned during ordinary Configure; the transaction slot can retain
    // this same prepared object without running an alternate builder.
    // Owners precede locks at the call site so rejected preparation releases
    // catalogs, native metadata and service charges after those locks unwind.
    struct PreparedConfiguration final {
        ResourceManagerConfig Config;
        std::unordered_map<std::string, std::shared_ptr<ModuleSlot>> Slots;
        std::vector<std::shared_ptr<CatalogState>> Catalogs;
        std::unordered_map<RuntimeTypeKey, std::shared_ptr<const ResourceManager::DataCatalogEntry>> Runtime;
        std::unordered_map<TypeId, RuntimeTypeKey> Stable;
        std::shared_ptr<ServiceState> Services;
        std::shared_ptr<ServiceActivation> Activation;
        std::jthread MaintenanceWorker;
        std::jthread Watcher;
        std::unordered_map<std::string, LastSourceError> LastErrors;
        std::map<std::string, ObservedSource> Observed;
        PendingMap Pending;
        PendingMap Retired;
        ArtifactMap ActiveArtifacts;
        BudgetMap ActiveBudgets;
        std::vector<std::shared_ptr<BudgetReservation>> DeferredBudgetReleases;
        std::vector<std::unique_ptr<PendingUpdate>> DeferredCandidateReleases;
        std::optional<Error> ConfigurationError;
        std::size_t PendingBytes = 0, PendingPackageBytes = 0, PendingSerializedBytes = 0, PendingObjectBytes = 0;
    };

    struct ConfigurationSlot final {
        std::shared_ptr<ResourceConfigurationAuthority> Authority;
        PreparedConfiguration Other;
        PreparedConfiguration Discarded;
        std::shared_ptr<ServiceState> OriginalServices;
        std::shared_ptr<ServiceState> CandidateServices;
        std::uint64_t RecoveryGeneration = 0;
        bool CleanupStarted = false;
        bool CandidateDetached = false;
        bool Activated = false;
        bool ReleasePumpStarted = false;
    };

    struct ConfigurationLayout final {
        ResourceSlotHandle Handle;
        TypeId Type = 0;
        std::shared_ptr<detail::ResourceLayoutProofState> Proof;
        std::uint64_t PreviousRevision = 0;
    };

    using ConfigurationLayouts = std::vector<ConfigurationLayout,
        detail::ResourceMetadataAllocator<ConfigurationLayout>>;

    bool ClaimConfigurationLayouts(ConfigurationLayouts& layouts);

    void FinishConfigurationLayouts(const ConfigurationLayouts& layouts) noexcept;

    void ExchangeConfiguration(PreparedConfiguration& other) noexcept;

    Result<void> PrepareConfigurationCandidate(ResourceManagerConfig& config,
        PreparedConfiguration& candidate,
        std::unique_lock<std::recursive_mutex>& pipelineLock,
        std::unique_lock<std::recursive_mutex>& resourceLock);


    static bool SameCatalogConfiguration(
        const std::vector<ResourceDataCatalogManifest>& left,
        const std::vector<ResourceDataCatalogManifest>& right);

    Result<std::shared_ptr<CatalogState>> LoadCatalog(
        const ResourceDataCatalogManifest& manifest);

    Result<detail::ErasedResourceValue> LoadObject(
        const ResourceAddress& rawAddress,
        const ResourceManager::DataCatalogEntry& binding,
        bool managedView = false,
        PreparedSourceStamp* preparedSource = nullptr);

    Result<ResourceSlotHandle> LoadManaged(
        const ResourceAddress& rawAddress,
        const ResourceManager::DataCatalogEntry& data,
        bool independent,
        const std::shared_ptr<detail::ResourceLoadEntry>& scoped = {});

    Result<ResourcePrepareReport> PrepareUpdates(bool forceContentCheck = true);

    Result<SourceContents> ReadSource(const std::filesystem::path& source,
        std::uint64_t configuration, std::unique_lock<std::recursive_mutex>& lock,
        const char* scanKey = nullptr) const;
    Result<SourceEvidence> HashSource(const std::filesystem::path& source,
        std::unique_lock<std::recursive_mutex>& lock, const char* scanKey = nullptr,
        bool afterImport = false) const;

    Result<AssetSnapshot> Inspect(const ResourcePath& rawSource) const;
    Result<std::filesystem::path> SourcePath(const std::filesystem::path& relative) const;
    const std::filesystem::path* SharedAssetFolder(const std::filesystem::path& relative) const;
    Result<std::filesystem::path> SharedAssetPackage(const std::filesystem::path& source) const;
    Result<std::filesystem::path> CachePath(const std::filesystem::path& relative) const;

    // PipelineMutex owns observations for both watcher and direct-load paths.
    // Reserve the map node before invalidating an old candidate; failure leaves
    // the prior observation/candidate intact. Repeated reads do not consume IDs.
    Result<void> ObserveSource(const std::string& key, const service::ResourceDigest& hash,
                               bool forceGeneration = false, ResourcePrepareReport* report = nullptr);

    Result<void> AdmitLoadedPackage(service::ResourcePackage package,
                                    const std::filesystem::path& relative,
                                    const service::ResourceDigest& hash,
                                    std::unique_lock<std::recursive_mutex>& pipelineLock,
                                    bool writeCache,
                                    const std::shared_ptr<BudgetReservation>& preparedBudget = {});

    Result<PreparedSourceStamp> EnsurePackage(
        const std::filesystem::path& relative,
        bool force,
        bool managedView,
        std::unique_lock<std::recursive_mutex>& pipelineLock);

    Result<void> Load(ModuleSlot& slot, ImporterOwner& provisional);

    ImporterOwner Unload(ModuleSlot& slot, std::unique_lock<std::recursive_mutex>* lock) noexcept;

    Result<ImportedPackage> ImportPackage(
        ModuleSlot& slot,
        const ImportCandidate& candidate,
        SourceFailureStage& failureStage,
        resource_internal::ImportFailureKind& failureKind,
        std::unique_lock<std::recursive_mutex>& pipelineLock);

    Result<void> PrepareImportedCandidate(
        ModuleSlot& slot,
        const ImportCandidate& source,
        ResourcePrepareReport& report,
        std::unique_lock<std::recursive_mutex>& pipelineLock);

    Result<void> StorePreparedCandidate(
        service::ResourcePackage package,
        const std::filesystem::path& relative,
        const service::ResourceDigest& hash,
        ResourcePrepareReport& report,
        std::unique_lock<std::recursive_mutex>* pipelineLock,
        const std::shared_ptr<BudgetReservation>& preparedBudget = {});

    [[nodiscard]] bool HasManagedPayloads(
        std::string_view source) const;

    Result<std::vector<PreparedPayload>> PrepareManagedPayloads(
        const service::ResourcePackage& package,
        std::unique_lock<std::recursive_mutex>* pipelineLock);

    bool PrepareDeletedSources(
        ResourcePrepareReport& report,
        std::unique_lock<std::recursive_mutex>& pipelineLock,
        Result<SourcePreparation>& firstPreparation);

    Result<bool> RefreshCachedSchemas(
        service::ResourcePackage& package,
        std::unique_lock<std::recursive_mutex>& pipelineLock);

    [[nodiscard]] std::uint64_t CatalogSetFingerprint() const;
    [[nodiscard]] bool PackageMatchesSource(
        const service::ResourcePackage& package,
        const std::filesystem::path& relative,
        const service::ResourceDigest& hash,
        const ResourceImporterManifest& manifest) const;

    [[nodiscard]] bool CacheIsCurrent(
        const std::filesystem::path& relative,
        const service::ResourceDigest& hash,
        const ResourceImporterManifest& manifest);

    Result<std::shared_ptr<BudgetReservation>> ReserveCandidateBudget(
        const PendingUpdate& candidate,
        std::unique_lock<std::recursive_mutex>* pipelineLock,
        const std::shared_ptr<BudgetReservation>& preparedBudget = {});

    void CleanupUninstalledCandidateFile(const std::filesystem::path& path) noexcept;

    template<class OwnerType>
    void ReleaseUninstalledCandidate(OwnerType& owner) noexcept {
        if (owner && !owner->CandidateCachePath.empty())
            CleanupUninstalledCandidateFile(owner->CandidateCachePath);
        resource_pipeline_detail::ReleaseUninstalledCandidate(owner);
    }

    bool DeferBudgetRelease(
        const std::shared_ptr<BudgetReservation>& budget) noexcept;

    bool DeferCandidateRelease(
        std::unique_ptr<PendingUpdate>& candidate) noexcept;

    void DrainDeferredBudgetReleases() noexcept;

    bool Supersede(const std::string& key) noexcept;

    void Supersede(
        const std::string& key,
        ResourcePrepareReport& report) noexcept;

    void ClearPending(
        PendingMap& pendingRelease,
        PendingMap& retiredRelease) noexcept;

    ResourceCommitReport CommitPreparedAtEpochBoundary() noexcept;

    void RetireCommitted() noexcept;

    ResourceMemorySnapshot MemorySnapshot() const noexcept;

    void RequestRefresh() noexcept;

    static bool WaitForServiceActivation(
        const std::shared_ptr<ServiceActivation>& activation,
        std::stop_token stop) noexcept;

    static void ActivateServices(
        const std::shared_ptr<ServiceActivation>& activation) noexcept;

    void RunWatcher(std::stop_token stop, const std::shared_ptr<ServiceState>& Services) noexcept;


    bool PauseWatcher(std::chrono::steady_clock::time_point deadline) noexcept;

    void ResumeWatcher() noexcept;

    void StopWatcher() noexcept;

    bool EnqueueMaintenance(CacheMaintenanceOperation& operation,
        std::shared_ptr<ServiceState> Services = {}) noexcept;


    static bool PauseMaintenance(const std::shared_ptr<ServiceState>& services,
        std::chrono::steady_clock::time_point deadline) noexcept;

    static bool ServicesReturned(const std::shared_ptr<ServiceState>& services) noexcept;

    static void JoinReturnedServices(const std::shared_ptr<ServiceState>& services);

    static void RetireServices(const std::shared_ptr<ServiceState>& services,
        PreparedConfiguration& storage) noexcept;

    static void ResumeMaintenance(const std::shared_ptr<ServiceState>& services) noexcept;

    static bool IsCandidateCacheName(std::string_view name) noexcept;

    void CleanupOrphanCandidates(const std::shared_ptr<ServiceState>& services) noexcept;

    bool PerformCacheMaintenance(CacheMaintenanceOperation& operation, std::error_code& error);

    void PumpServiceLoadRetirement(const std::shared_ptr<ServiceState>& services) noexcept;

    void CompleteServiceRetirement(const std::shared_ptr<ServiceState>& services) noexcept;

    void StopMaintenance() noexcept;

    void MaintainCache(std::stop_token stop, const std::shared_ptr<ServiceState>& Services) noexcept;

    Result<void> RequireConfigured() const;

    static std::string ScopedLoadKey(const detail::ResourceLoadKey& key);

    bool IsCurrentSourceObservation(const std::string& key, std::uint64_t generation) const;

    void RecordSourceFailure(
        const std::filesystem::path& relative,
        std::uint64_t observationGeneration,
        const Error& error,
        SourceFailureStage stage,
        ResourcePrepareReport* report = nullptr,
        resource_internal::ImportFailureKind kind = resource_internal::ImportFailureKind::Retryable);

    const LastSourceError* CachedSourceFailure(const std::string& key,
        const service::ResourceDigest& hash, const std::shared_ptr<ModuleSlot>& importer) const;
    std::uint64_t FailureContractFingerprint(const ModuleSlot& importer) const;

    static void RecordIssue(
        ResourcePrepareReport& report,
        const std::filesystem::path& source,
        const Error& error);

    [[nodiscard]] static std::string SourcePart(std::string_view address);

    WorkLifecycle Lifecycle;
    std::atomic<std::size_t> ActivePreparations{0};
    std::atomic<std::size_t> PreparationLimit{2};
    ResourceManager& Owner;
    EventLog& Events;
    BudgetLedger* Budget = nullptr;
    std::mutex LoadMutex;
    std::condition_variable LoadWake;
    using ScopedLoadList = std::list<std::shared_ptr<detail::ResourceLoadEntry>,
        detail::ResourceMetadataAllocator<std::shared_ptr<detail::ResourceLoadEntry>>>;
    ScopedLoadList ScopedLoads;
    static constexpr std::size_t MaximumScopedLoads = 4096;
    ResourceLoadPreparationPolicy LoadPreparation;
    mutable std::recursive_mutex PipelineMutex;
    ResourceManagerConfig Config;
    std::unordered_map<std::string, std::shared_ptr<ModuleSlot>> Slots;
    std::vector<std::shared_ptr<CatalogState>> Catalogs;
    std::unordered_map<std::string, LastSourceError> LastErrors;
    std::map<std::string, ObservedSource> Observed;
        PendingMap Pending;
        PendingMap Retired;
        ArtifactMap ActiveArtifacts;
    BudgetMap ActiveBudgets;
    std::vector<std::shared_ptr<BudgetReservation>> DeferredBudgetReleases;
    std::vector<std::unique_ptr<PendingUpdate>> DeferredCandidateReleases;
    std::size_t PendingBytes = 0;
    std::size_t PendingPackageBytes = 0;
    std::size_t PendingSerializedBytes = 0;
    std::size_t PendingObjectBytes = 0;
    // Nonzero identities include MAX once, then stay exhausted at zero.
    std::uint64_t NextSourceGeneration = 1;
    // File ownership is per preparation attempt, independent of the observed
    // source generation. Never reset this sequence during reconfiguration.
    std::uint64_t NextCandidateFileId = 1;
    std::mutex ConfigurationMutex;
    // The never-started initial state remains embedded, just as before this
    // extraction. Configured states are allocator-accounted owning objects.
    ServiceState InitialServices;
    std::shared_ptr<ServiceState> CurrentServices;
    std::optional<Error> ConfigurationError;
    std::uint64_t ConfigurationGeneration = 1;
    std::uint64_t ConfigurationHighWater = 1;
    std::atomic<bool> DeferredConfigurationRefresh{false};
    std::shared_ptr<ConfigurationSlot> Configuration;
    std::atomic<std::size_t> CandidateCleanupFailures{0};
    std::atomic<std::uint64_t> CandidateCleanupError{0};
};

struct ResourceReloadTransaction::CodecUpgrade final {
    struct Mapping {
        std::shared_ptr<const ResourceManager::DataCatalogEntry> Previous;
        std::shared_ptr<const ResourceManager::DataCatalogEntry> Candidate;
    };
    struct Version {
        ResourceSlotHandle Handle;
        std::shared_ptr<detail::ManagedResourcePayload> Previous;
        std::shared_ptr<detail::ManagedResourcePayload> Candidate;
        std::shared_ptr<const service::ResourcePackage> Package;
        std::shared_ptr<const ResourceManager::DataCatalogEntry> Provider;
        Revision RevisionValue = 0;
        std::shared_ptr<detail::ResourceLoadEntry> NewEntry;
    };
    explicit CodecUpgrade(std::pmr::memory_resource* memory) : Mappings(memory), Versions(memory) {}
    std::pmr::vector<Mapping> Mappings;
    std::pmr::vector<Version> Versions;
    std::shared_ptr<std::atomic<bool>> Authority = std::make_shared<std::atomic<bool>>(true);
};
} // namespace tye

namespace tye::resource_pipeline_detail {
extern std::atomic<resource_manager_test::ReloadPublicationHook> ReloadPublicationHookForTesting;

extern std::atomic<resource_manager_test::ReloadLifecycleHook> ReloadLifecycleHookForTesting;
} // namespace tye::resource_pipeline_detail
