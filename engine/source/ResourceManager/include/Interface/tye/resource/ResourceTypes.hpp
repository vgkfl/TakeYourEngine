#ifndef TYE_RESOURCE_RESOURCE_TYPES_HPP
#define TYE_RESOURCE_RESOURCE_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ResourceManager/include/Interface/tye/resource/Revision.hpp>

namespace tye {

class ResourceAddress final {
public:
    ResourceAddress() = default;
    ResourceAddress(const char* value) : _value(value == nullptr ? "" : value) {}
    ResourceAddress(std::string value) : _value(std::move(value)) {}

    [[nodiscard]] const std::string& Value() const noexcept { return _value; }
    [[nodiscard]] bool Empty() const noexcept { return _value.empty(); }

private:
    std::string _value;
};

using ResourcePath = std::filesystem::path;

struct ResourceInstanceId final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }

    friend constexpr bool operator==(
        const ResourceInstanceId&,
        const ResourceInstanceId&) = default;
};

enum class ResourceInstanceOrigin : std::uint8_t {
    Source,
    RuntimeAllocated,
    DetachedRuntimeCopy,
};

struct ResourceInstanceSnapshot final {
    ResourceInstanceId Id;
    Revision ContentRevision = 0;
    ResourceInstanceOrigin Origin = ResourceInstanceOrigin::Source;
    bool RuntimeModified = false;
    bool SourceDetached = false;
    std::string SourceAddress;
};

struct ResourceImporterManifest final {
    std::string ModuleId;
    std::string BuildId;
    std::string Version;
    std::filesystem::path LibraryPath;
    std::vector<std::string> Extensions;

    friend bool operator==(
        const ResourceImporterManifest&,
        const ResourceImporterManifest&) = default;
};

struct ResourceDataCatalogManifest final {
    std::string CatalogId;
    std::string BuildId;
    std::filesystem::path LibraryPath;

    friend bool operator==(
        const ResourceDataCatalogManifest&,
        const ResourceDataCatalogManifest&) = default;
};

enum class ResourceDirtyPolicy : std::uint8_t {
    Reject,
};

// Controls whether a write remains associated with its source package.
// RuntimeOnly is the legacy detached-copy behavior; PreserveSource keeps the
// managed binding and makes a subsequent source update a visible dirty
// conflict instead of silently replacing user edits.
enum class ResourceWriteIntent : std::uint8_t {
    RuntimeOnly,
    PreserveSource,
};

struct ResourceUpdateConfig final {
    bool Watch = false;
    std::uint32_t PollMilliseconds = 250;
    // Advisory thresholds for retained import packages. The Host ledger
    // controls memory admission independently.
    std::size_t MaxPendingBytes = 256u * 1024u * 1024u;
    std::size_t MaxPendingBytesPerSource = 64u * 1024u * 1024u;
    // Shared in-flight source preparations across watcher/direct/scoped loads.
    // Includes I/O, import, decode and admission; prepared pending values use
    // the pending budgets instead. Saturation returns a retryable busy result.
    std::size_t MaxConcurrentPrepares = 2;
    ResourceDirtyPolicy DirtyPolicy = ResourceDirtyPolicy::Reject;
    // Decoded objects have independent admission limits.
    std::size_t MaxPendingObjectBytes = 256u * 1024u * 1024u;
    std::size_t MaxPendingObjectBytesPerSource = 64u * 1024u * 1024u;
    std::size_t MaxCacheMaintenanceOperations = 128;
    std::size_t MaxCacheMaintenanceBytes = 256u * 1024u * 1024u;
    std::size_t MaxCacheMaintenanceRetries = 8;

    friend bool operator==(
        const ResourceUpdateConfig&,
        const ResourceUpdateConfig&) = default;
};

// Stable domain representation, selected before any scoped loading request.
// Code generation/build paths belong to the provider lifetime, not this key.
struct ResourceRepresentationSelection final {
    TypeId StableType = 0;
    TypeId Representation = 0;
    TypeId Recipe = 0;
    std::string CatalogId;
    // Empty selects the configured catalog/local Host codec. Otherwise this
    // stable module and codec select the sole canonical native provider.
    std::string ProviderModuleId;
    std::uint64_t CodecId = 0;

    friend bool operator==(
        const ResourceRepresentationSelection&,
        const ResourceRepresentationSelection&) = default;
};

struct ResourceManagerConfig final {
    std::filesystem::path AssetRoot;
    std::filesystem::path CacheRoot;
    std::vector<ResourceDataCatalogManifest> DataCatalogs;
    std::vector<ResourceImporterManifest> Importers;
    ResourceUpdateConfig Updates;
    std::vector<ResourceRepresentationSelection> Representations;
    // Explicit folder bindings from the Host's immutable Hub release. Resource
    // addresses use Shared/<folder>/..., with preimported files beside sources.
    std::map<std::string, std::filesystem::path, std::less<>> SharedAssetFolders;

    friend bool operator==(
        const ResourceManagerConfig&,
        const ResourceManagerConfig&) = default;
};

enum class AssetState : std::uint8_t {
    Missing,
    Current,
    Stale,
    ImportFailed,
    Pending,
    Busy,
    Dirty,
};

struct AssetSubresourceSnapshot final {
    std::string Name;
    TypeId Type = 0;
    std::uint32_t SchemaVersion = 0;
    std::uint64_t PayloadSize = 0;
    std::string CatalogId;
    std::string CatalogBuildId;
    std::uint64_t SchemaLayoutHash = 0;
    std::uint64_t SerializationContractHash = 0;
    std::uint64_t RuntimeLayoutHash = 0;
};

struct AssetSnapshot final {
    std::filesystem::path SourcePath;
    std::filesystem::path CachePath;
    AssetState State = AssetState::Missing;
    std::array<std::byte, 32> SourceHash{};
    std::string ImporterModuleId;
    std::string ImporterBuildId;
    std::vector<AssetSubresourceSnapshot> Subresources;
    std::optional<std::string> LastErrorCode;
    std::optional<std::string> LastErrorMessage;
};

struct ResourceUpdateIssue final {
    std::filesystem::path SourcePath;
    std::string Code;
    std::string Message;
};

struct ResourcePrepareReport final {
    std::size_t Observed = 0;
    std::size_t Prepared = 0;
    std::size_t Reused = 0;
    std::size_t Superseded = 0;
    std::size_t Failed = 0;
    std::size_t ModulesLoaded = 0;
    std::size_t PendingSources = 0;
    std::size_t PendingBytes = 0;
    std::size_t PendingPackageBytes = 0;
    // Serialized candidate bytes are reported separately from retained
    // in-memory package residency. PendingBytes remains the retained-package
    // compatibility alias.
    std::size_t PendingSerializedBytes = 0;
    std::size_t PendingObjectBytes = 0;
    std::vector<ResourceUpdateIssue> Issues;
};

struct ResourceCommitReport final {
    std::size_t CommittedSources = 0;
    std::size_t RemovedSources = 0;
    std::size_t BusySources = 0;
    std::size_t DirtyConflicts = 0;
    std::size_t FailedSources = 0;
    std::size_t RetryableSources = 0;
    std::size_t DeferredFileOperations = 0;
    std::size_t CleanupFailures = 0;
    // The first Busy, Dirty, retryable, or failed source in deterministic
    // source-key traversal order. Zero means every visited source committed.
    // Category counters remain authoritative when more than one issue occurs.
    std::uint64_t ErrorCode = 0;
};

// This snapshot reports allocations whose size is known to ResourceManager.
// It is an advisory, non-blocking observation: payloads busy with a writer are
// counted in BusyPayloads and omitted from exact totals for that observation.
// Allocator overhead and memory owned by importer/catalog dynamic libraries
// are intentionally excluded from the exact counters below.
struct ResourceMemorySnapshot final {
    std::size_t ManagedObjectStorageBytes = 0;
    std::size_t PreparedObjectStorageBytes = 0;
    // Known serialized/object sizes retained by ResourceManager. These are
    // advisory estimates and intentionally exclude allocator/module heaps.
    std::size_t PreparedSerializedBytes = 0;
    std::size_t PreparedPackageBytes = 0;
    std::size_t RetiredObjectStorageBytes = 0;
    std::size_t CacheStagingBytes = 0;
    std::size_t CacheCandidateBytes = 0;
    std::size_t BusyPayloads = 0;
    bool ManagedComplete = true;
    bool PreparedComplete = true;
    // Zero means "not measurable", not that external modules allocate none.
    std::size_t ExternalUnknownBytes = 0;
    // Additive diagnostic fields are kept at the end so existing aggregate
    // initializers retain their positional meaning.
    // Dynamic key storage retained by managed payloads. This is a diagnostic
    // breakdown, not an additive total: Address is intentionally included
    // here and remains included in ManagedObjectStorageBytes for compatibility.
    std::size_t ManagedKeyStorageBytes = 0;
    // Active immutable artifacts remain resident after publication.  These
    // counters are advisory and exclude allocator/module-owned overhead.
    std::size_t ActiveArtifactPackageBytes = 0;
    std::size_t ActiveArtifactSerializedBytes = 0;
    // Old immutable artifacts remain resident until the commit retirement
    // pass releases them. These counters expose that peak-memory interval.
    std::size_t RetiredArtifactPackageBytes = 0;
    std::size_t RetiredArtifactSerializedBytes = 0;
    // ManagedKeyStorageBytes and ManagedObjectStorageBytes are overlapping
    // category fields; callers must not add them to form a total.
    // Candidate cleanup is best-effort. These counters are cumulative for
    // the ResourceManager lifetime and do not make Configure() fail.
    std::size_t CandidateCleanupFailureCount = 0;
    TypeId CandidateCleanupLastError = 0;
};

}  // namespace tye

#endif  // TYE_RESOURCE_RESOURCE_TYPES_HPP
