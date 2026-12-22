#include "ResourcePipelinePrivate.hpp"

namespace tye::resource_pipeline_detail {
std::atomic<resource_manager_test::SourceScanReadHook> SourceScanReadHookForTesting{nullptr};
std::atomic<resource_manager_test::PipelineLifecycleHook> PipelineLifecycleHookForTesting{nullptr};

std::atomic<resource_manager_test::PipelineServiceHook> PipelineServiceHookForTesting{nullptr};

std::atomic<resource_manager_test::PipelineServiceHook> ReplacementVersionHookForTesting{nullptr};
std::atomic<resource_manager_test::CandidateRetentionFailureHook> CandidateRetentionFailureHookForTesting{nullptr};
} // namespace tye::resource_pipeline_detail
namespace tye::resource_manager_test {
void SetSourceScanReadHook(SourceScanReadHook hook) noexcept {
    SourceScanReadHookForTesting.store(hook, std::memory_order_release);
}
void SetPipelineLifecycleHook(PipelineLifecycleHook hook) noexcept {
    PipelineLifecycleHookForTesting.store(hook, std::memory_order_release);
}

void SetReplacementVersionHook(PipelineServiceHook hook) noexcept {
    ReplacementVersionHookForTesting.store(hook, std::memory_order_release);
}

void SetCandidateRetentionFailureHook(CandidateRetentionFailureHook hook) noexcept {
    CandidateRetentionFailureHookForTesting.store(hook, std::memory_order_release);
}

void SetPipelineServiceHook(PipelineServiceHook hook) noexcept {
    PipelineServiceHookForTesting.store(hook, std::memory_order_release);
}
} // namespace tye::resource_manager_test
namespace tye::resource_pipeline_detail {
thread_local WorkLifecycle* ScopedLoadCancellation = nullptr;

thread_local const ResourceConfigurationAuthority* ScopedConfigurationCancellation = nullptr;

thread_local auto ScopedLoadDeadline = std::chrono::steady_clock::time_point::max();

bool InjectResourceConfigurationFailure(std::string_view stage) noexcept {
    const auto* requested = std::getenv(
        "TYE_TEST_RESOURCE_CONFIGURE_FAILURE");
    return requested != nullptr && std::string_view(requested) == stage;
}

bool InjectResourceCandidateCleanupFailure(std::string_view stage) noexcept {
    const auto* requested = std::getenv(
        "TYE_TEST_RESOURCE_CANDIDATE_CLEANUP_FAILURE");
    return requested != nullptr && std::string_view(requested) == stage;
}

std::filesystem::recursive_directory_iterator MakeCandidateIterator(
    const std::filesystem::path& root,
    std::filesystem::directory_options options,
    std::error_code& error) {
    // Exercise the same error-code branch used for a real iterator failure;
    // returning the end iterator keeps the seam allocation-free.
    if (InjectResourceCandidateCleanupFailure("iterator")) {
        error = std::make_error_code(std::errc::io_error);
        return {};
    }
    return std::filesystem::recursive_directory_iterator(root, options, error);
}

std::string CandidateCacheName(const std::filesystem::path& path) {
    if (InjectResourceCandidateCleanupFailure("path")) {
        throw std::bad_alloc();
    }
    return path.filename().generic_string();
}

bool RemoveCandidate(
    const std::filesystem::path& path,
    std::error_code& error) noexcept {
    if (InjectResourceCandidateCleanupFailure("remove")) {
        error = std::make_error_code(std::errc::permission_denied);
        return false;
    }
    return std::filesystem::remove(path, error);
}

std::uint64_t FingerprintText(
    std::uint64_t value,
    std::string_view text) noexcept {
    for (const auto byte : text) {
        value ^= static_cast<std::uint8_t>(byte);
        value *= 1099511628211ull;
    }
    return value;
}

[[nodiscard]] std::string ErrorCode(
    const ResourceModuleError& error,
    std::string fallback) {
    return resource_boundary::Diagnostic(error.Code, std::move(fallback));
}

[[nodiscard]] std::string ErrorMessage(
    const ResourceModuleError& error,
    std::string fallback) {
    return resource_boundary::Diagnostic(error.Message, std::move(fallback));
}

[[nodiscard]] std::string NormalizeExtension(std::string extension) {
    if (!extension.empty() && extension.front() != '.') {
        extension.insert(extension.begin(), '.');
    }
    std::transform(
        extension.begin(),
        extension.end(),
        extension.begin(),
        [](unsigned char value) {
            return static_cast<char>(std::tolower(value));
        });
    return extension;
}

Result<ParsedResourceAddress> ParseAddress(const ResourceAddress& address) {
    if (address.Value().find('\0') != std::string::npos) {
        return Result<ParsedResourceAddress>::Failure(
            "resource.address_nul",
            "A resource address cannot contain a NUL byte.");
    }
    if (address.Empty()) {
        return Result<ParsedResourceAddress>::Failure(
            "resource.address_empty",
            "A resource address must contain a source path.");
    }
    const auto separator = address.Value().find('#');
    auto sourceText = address.Value().substr(0, separator);
    auto subresource = separator == std::string::npos
                           ? std::string{}
                           : address.Value().substr(separator + 1);
    if (sourceText.empty() ||
        (separator != std::string::npos && subresource.empty())) {
        return Result<ParsedResourceAddress>::Failure(
            "resource.address_invalid",
            "A resource address requires a source path and a non-empty optional subresource.");
    }
    std::filesystem::path source(sourceText);
    if (source.is_absolute()) {
        return Result<ParsedResourceAddress>::Failure(
            "resource.address_absolute",
            "Resource addresses must be relative to AssetRoot.");
    }
    source = source.lexically_normal();
    if (source.empty() || source == ".") {
        return Result<ParsedResourceAddress>::Failure(
            "resource.address_invalid",
            "The resource source path is empty after normalization.");
    }
    for (const auto& part : source) {
        if (part == "..") {
            return Result<ParsedResourceAddress>::Failure(
                "resource.address_escapes_asset_root",
                "A resource address cannot escape AssetRoot.");
        }
    }
    auto canonical = source.generic_string();
    if (!subresource.empty()) {
        canonical += "#" + subresource;
    }
    return Result<ParsedResourceAddress>::Success(ParsedResourceAddress{
        std::move(source), std::move(subresource), std::move(canonical)});
}

bool CanonicalCacheFile(const std::filesystem::path& path, std::error_code& error) {
    error.clear();
    if (path.empty() || !path.is_absolute() || path!=path.lexically_normal() ||
        std::filesystem::weakly_canonical(path,error)!=path || error) {
        if (!error) error=std::make_error_code(std::errc::permission_denied);
        return false;
    }
    return true;
}

Result<detail::ErasedResourceValue> DeserializeEntry(
    const service::ResourcePackageEntry& entry,
    const detail::ResourceCodec& data,
    RuntimeTypeKey runtimeType,
    std::shared_ptr<void> lease) {
    if (entry.Type != data.Type()) {
        return Result<detail::ErasedResourceValue>::Failure(
            "resource.type_mismatch",
            "The cached subresource TypeId does not match the requested Data type.");
    }
    void* object = nullptr;
    ResourceModuleError error{};
    auto pinned = data.PinObject(std::move(lease));
    if (!pinned) return Result<detail::ErasedResourceValue>::Failure(pinned.GetError());
    if (data.Decode({entry.Payload.data(), entry.Payload.size()}, entry.SchemaVersion,
                    &object, &error) == 0 || object == nullptr) {
        return Result<detail::ErasedResourceValue>::Failure(
            ErrorCode(error, "resource.deserialize_failed"),
            ErrorMessage(error, "The Resource Data payload could not be deserialized."));
    }
    return Result<detail::ErasedResourceValue>::Success(
        detail::ErasedResourceValue::Adopt(object, data, runtimeType, std::move(pinned).Value()));
}

const service::ResourcePackageEntry* SelectEntry(
    const service::ResourcePackage& package,
    const ParsedResourceAddress& address,
    TypeId type,
    Error& error) {
    const service::ResourcePackageEntry* match = nullptr;
    for (const auto& entry : package.Entries) {
        if (entry.Type != type ||
            (!address.Subresource.empty() && entry.Name != address.Subresource)) {
            continue;
        }
        if (match != nullptr) {
            error = Error{
                "resource.default_subresource_ambiguous",
                "The source contains multiple outputs of the requested type; use path#subresource."};
            return nullptr;
        }
        match = &entry;
    }
    if (match == nullptr) {
        error = Error{
            "resource.subresource_not_found",
            address.Subresource.empty()
                ? "The source does not contain an output of the requested type."
                : "The requested named subresource and type were not found."};
    }
    return match;
}
} // namespace tye::resource_pipeline_detail
namespace tye {
auto ResourceManager::Implementation::BeginSourcePreparation() noexcept -> Result<SourcePreparation> {
    auto count = ActivePreparations.load(std::memory_order_acquire);
    for (;;) {
        if (Lifecycle.IsCancellationRequested())
            return Result<SourcePreparation>::Failure("resource.host_closed", "Source preparation admission is closed.");
        if (count >= PreparationLimit.load(std::memory_order_acquire))
            return Result<SourcePreparation>::Failure("resource.prepare_busy", "The shared source preparation limit is occupied; retry through the original entry point.");
        if (ActivePreparations.compare_exchange_weak(count, count + 1,
                std::memory_order_acq_rel, std::memory_order_acquire))
            return Result<SourcePreparation>::Success(SourcePreparation(*this));
    }
}

const std::filesystem::path* ResourceManager::Implementation::SharedAssetFolder(
    const std::filesystem::path& relative) const {
    auto part = relative.begin();
    if (part == relative.end() || *part++ != "Shared" || part == relative.end()) return nullptr;
    const auto found = Config.SharedAssetFolders.find(part->string());
    return found == Config.SharedAssetFolders.end() ? nullptr : &found->second;
}

auto ResourceManager::Implementation::SharedAssetPackage(const std::filesystem::path& source) const
    -> Result<std::filesystem::path> {
    auto package = source;
    package += ".tyeasset";
    std::error_code error;
    if (std::filesystem::symlink_status(package, error).type() != std::filesystem::file_type::regular)
        return Result<std::filesystem::path>::Failure("resource.shared_asset_unprepared",
            "The Hub folder needs a prepared resource package beside the source.");
    return Result<std::filesystem::path>::Success(std::move(package));
}

auto ResourceManager::Implementation::SourcePath(const std::filesystem::path& relative) const
    -> Result<std::filesystem::path> {
    auto parsed=ParseAddress(ResourceAddress(relative.generic_string()));
    if (!parsed) return Result<std::filesystem::path>::Failure(parsed.GetError());
    if (!parsed.Value().Subresource.empty() || parsed.Value().RelativeSource!=relative)
        return Result<std::filesystem::path>::Failure("resource.source_path_invalid",
            "A source requires one normalized relative path.");
    const auto* shared = SharedAssetFolder(relative);
    const auto& root = shared ? *shared : Config.AssetRoot;
    auto local = relative;
    if (shared) {
        auto part = relative.begin();
        ++part;
        ++part;
        local.clear();
        for (; part != relative.end(); ++part) local /= *part;
        if (local.empty())
            return Result<std::filesystem::path>::Failure("resource.shared_asset_path_invalid",
                "A shared resource address must identify a file in its Hub folder.");
    }
    std::error_code error;
    auto path=std::filesystem::weakly_canonical(root/local,error);
    if (error) return Result<std::filesystem::path>::Failure("resource.source_query_failed",error.message());
    if (shared && path != root / local)
        return Result<std::filesystem::path>::Failure("resource.shared_asset_path_invalid",
            "A Hub asset path cannot be redirected by a symbolic link.");
    auto rootPart=root.begin();auto pathPart=path.begin();
    for (;rootPart!=root.end();++rootPart,++pathPart)
        if (pathPart==path.end() || *pathPart!=*rootPart)
            return Result<std::filesystem::path>::Failure("resource.source_outside_asset_root",
                "The source resolves outside the configured AssetRoot.");
    return Result<std::filesystem::path>::Success(std::move(path));
}

auto ResourceManager::Implementation::CachePath(const std::filesystem::path& relative) const
    -> Result<std::filesystem::path> {
    auto parsed=ParseAddress(ResourceAddress(relative.generic_string()));
    if (!parsed) return Result<std::filesystem::path>::Failure(parsed.GetError());
    if (!parsed.Value().Subresource.empty() || parsed.Value().RelativeSource!=relative)
        return Result<std::filesystem::path>::Failure("resource.cache_path_invalid",
            "A cache key requires one normalized relative source path.");
    auto path=service::ResourceCachePath(Config.CacheRoot,relative);
    std::error_code error;
    if (!CanonicalCacheFile(path,error))
        return Result<std::filesystem::path>::Failure("resource.cache_path_invalid",
            "A cache path or its parent was redirected; no file was accessed.");
    return Result<std::filesystem::path>::Success(std::move(path));
}

auto ResourceManager::Implementation::RequireConfigured() const -> Result<void> {
        if (ConfigurationError) {
            return Result<void>::Failure(
                ConfigurationError->Code(), ConfigurationError->Message());
        }
        if (Config.AssetRoot.empty() || Config.CacheRoot.empty()) {
            return Result<void>::Failure(
                "resource.not_configured",
                "ResourceManager has not received AssetRoot, CacheRoot and module configuration.");
        }
        return Result<void>::Success();
    }

auto ResourceManager::Implementation::ScopedLoadKey(const detail::ResourceLoadKey& key) -> std::string {
        std::string encoded = "scoped:" + std::to_string(key.Domain) + ":" +
            std::to_string(key.DomainGeneration) + ":" + std::to_string(key.StableType) + ":" +
            std::to_string(key.Representation) + ":" + std::to_string(key.Recipe) + ":";
        for (std::string_view part : {std::string_view(key.Asset), std::string_view(key.Subresource),
                                     std::string_view(key.Parameters)}) {
            encoded += std::to_string(part.size()) + ":";
            encoded.append(part);
        }
        return encoded;
    }

auto ResourceManager::Implementation::IsCurrentSourceObservation(
        const std::string& key, std::uint64_t generation) const -> bool {
        const auto observed = Observed.find(key);
        return observed != Observed.end() && observed->second.Exists &&
               observed->second.Generation == generation;
    }

auto ResourceManager::Implementation::RecordSourceFailure(
        const std::filesystem::path& relative,
        std::uint64_t observationGeneration,
        const Error& error,
        SourceFailureStage stage,
        ResourcePrepareReport* report,
        resource_internal::ImportFailureKind kind) -> void {
        // Cancellation belongs to this invocation, not to the source content.
        // Preserve its diagnostic without poisoning subsequent acquisitions.
        // Lock-external cleanup can let a newer observation complete first.
        // The original caller still receives its own error/report below.
        const auto key = relative.generic_string();
        if (error.Code() != "resource.import_cancelled" &&
            IsCurrentSourceObservation(key, observationGeneration)) {
            LastSourceError failure{std::string(error.Code()), std::string(error.Message()), stage};
            failure.Kind = kind;
            failure.SourceHash = Observed.at(key).Hash;
            failure.Configuration = ConfigurationGeneration;
            if (kind == resource_internal::ImportFailureKind::Deterministic ||
                stage == SourceFailureStage::FixedBudget) {
                const auto importer = Slots.find(NormalizeExtension(relative.extension().string()));
                if (importer != Slots.end()) failure.Interpretation = FailureContractFingerprint(*importer->second);
                else failure.Kind = resource_internal::ImportFailureKind::Retryable;
            }
            if (stage == SourceFailureStage::FixedBudget) {
                const auto previous = LastErrors.find(key);
                if (previous == LastErrors.end() || previous->second.Stage != stage ||
                    previous->second.SourceHash != failure.SourceHash ||
                    previous->second.Configuration != failure.Configuration ||
                    previous->second.Interpretation != failure.Interpretation) {
                    Events.EmitKernel([&] {
                        return Event::Create(
                            Severity::Warning, DiagnosticPhase::Runtime,
                            KernelDiagnosticProducer(MakeTypeId("tye.resource.pipeline")),
                            "resource.import_fixed_budget_exceeded",
                            "Import blocked by the current memory limit. Update the source or its configuration to retry. " +
                                failure.Code + ": " + key,
                            {});
                    });
                }
            }
            LastErrors.insert_or_assign(
                key, std::move(failure));
        }
        if (report != nullptr) RecordIssue(*report, Config.AssetRoot / relative, error);
    }

std::uint64_t ResourceManager::Implementation::FailureContractFingerprint(const ModuleSlot& importer) const {
    auto fingerprint = FingerprintText(1469598103934665603ull, importer.Manifest.ModuleId);
    fingerprint = FingerprintText(fingerprint, importer.Manifest.BuildId);
    fingerprint = FingerprintText(fingerprint, importer.Manifest.Version);
    const auto add = [](std::uint64_t& value, std::uint64_t item) { value = (value ^ item) * 1099511628211ull; };
    // The sum is order-independent: unordered-map rehashing is not a contract
    // change. Only immutable Host metadata is read, never module callbacks.
    std::uint64_t contracts = 0;
    auto resourceLock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    for (const auto& [runtime, entry] : Owner._dataByRuntimeType) {
        if (!entry) continue;
        auto value = FingerprintText(1469598103934665603ull, entry->CatalogId);
        value = FingerprintText(value, entry->CatalogBuildId);
        add(value, runtime); add(value, entry->StableType); add(value, entry->SchemaLayoutHash);
        add(value, entry->Serialization.FormatVersion); add(value, entry->Serialization.ContractHash);
        add(value, entry->Serialization.RuntimeLayoutHash); add(value, static_cast<std::uint32_t>(entry->Serialization.Portability));
        if (entry->Interface) {
            add(value, entry->Interface->Schema().Version);
            const auto owner = entry->Interface->ProviderOwner();
            add(value, owner.Module.Index); add(value, owner.Module.Generation); add(value, owner.CodeGeneration);
        }
        contracts += value;
    }
    add(fingerprint, Owner._dataByRuntimeType.size());
    add(fingerprint, contracts);
    return fingerprint;
}

const ResourceManager::Implementation::LastSourceError*
ResourceManager::Implementation::CachedSourceFailure(const std::string& key,
    const service::ResourceDigest& hash, const std::shared_ptr<ModuleSlot>& importer) const {
    const auto failure = LastErrors.find(key);
    if (failure == LastErrors.end() || !importer ||
        failure->second.Kind != resource_internal::ImportFailureKind::Deterministic ||
        failure->second.SourceHash != hash || failure->second.Configuration != ConfigurationGeneration ||
        failure->second.Interpretation != FailureContractFingerprint(*importer)) return nullptr;
    return &failure->second;
}

auto ResourceManager::Implementation::RecordIssue(
        ResourcePrepareReport& report,
        const std::filesystem::path& source,
        const Error& error) -> void {
        ++report.Failed;
        report.Issues.push_back(
            ResourceUpdateIssue{source, std::string(error.Code()), std::string(error.Message())});
    }

auto ResourceManager::Implementation::SourcePart(std::string_view address) -> std::string {
        const auto separator = address.find('#');
        return std::string(address.substr(0, separator));
    }

bool resource_manager_test::SeedNextPipelineIdentityForTesting(ResourceManager& resources,
    PipelineIdentity kind, std::uint64_t next) noexcept {
    auto& pipeline = *resources._implementation;
    std::lock_guard lock(pipeline.PipelineMutex);
    if (pipeline.ActivePreparations.load(std::memory_order_acquire) != 0) return false;
    auto* counter = kind == PipelineIdentity::SourceObservation ? &pipeline.NextSourceGeneration
        : kind == PipelineIdentity::CandidateFile ? &pipeline.NextCandidateFileId : nullptr;
    if (!counter || next == 0 || *counter == 0 || next < *counter) return false;
    *counter = next;
    return true;
}

bool resource_manager_test::AdvanceConfigurationGeneration(ResourceManager& resources, std::uint64_t value) noexcept {
    auto& pipeline = *resources._implementation;
    std::scoped_lock lock(pipeline.ConfigurationMutex, resources._resourceMutex);
    if (pipeline.Configuration || resources._configurationOperations || value < pipeline.ConfigurationHighWater) return false;
    pipeline.ConfigurationHighWater = value;
    return true;
}

std::uint64_t resource_manager_test::ConfigurationGeneration(ResourceManager& resources) noexcept {
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    return resources._implementation->ConfigurationGeneration;
}

bool resource_manager_test::TryWithCodecPublicationMutex(
    ResourceManager& resources, CodecPublicationMutex target,
    void (*barrier)(void*) noexcept, void* context) {
    if (barrier == nullptr) return false;
    if (target == CodecPublicationMutex::Pipeline) {
        std::unique_lock lock(resources._implementation->PipelineMutex, std::try_to_lock);
        if (!lock.owns_lock()) return false;
        barrier(context);
        return true;
    }
    if (target == CodecPublicationMutex::Loads) {
        std::unique_lock lock(resources._implementation->LoadMutex, std::try_to_lock);
        if (!lock.owns_lock()) return false;
        barrier(context);
        return true;
    }
    if (target == CodecPublicationMutex::Resource) {
        auto lock = ::tye::detail::TryLockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!lock.owns_lock()) return false;
        barrier(context);
        return true;
    }
    if (target == CodecPublicationMutex::PayloadLease) {
        auto lock = ::tye::detail::TryLockResourceMutex(resources._payloadLeaseMutex,
            ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        if (!lock.owns_lock()) return false;
        barrier(context);
        return true;
    }
    return false;
}
} // namespace tye
namespace tye::resource_pipeline_detail {
std::atomic<resource_manager_test::ReloadPublicationHook> ReloadPublicationHookForTesting{nullptr};

std::atomic<resource_manager_test::ReloadLifecycleHook> ReloadLifecycleHookForTesting{nullptr};
} // namespace tye::resource_pipeline_detail
