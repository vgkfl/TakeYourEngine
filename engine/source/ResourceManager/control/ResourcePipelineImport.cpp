#include "ResourcePipelinePrivate.hpp"

#include <fstream>
#include <cerrno>
#if defined(__APPLE__) || defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace tye {
namespace {
struct MetadataInput final {
    BudgetReservation Budget;
    std::vector<std::byte> Bytes;
    bool Present=false;
};
Result<MetadataInput> ReadMetadataInput(const std::filesystem::path& path,BudgetLedger* budget,std::uint64_t configuration){
    using Output=Result<MetadataInput>;MetadataInput input;
    const auto reserve=[&](std::uint64_t count)->Result<void>{
        if(budget && count){auto held=budget->Reserve({BudgetSubsystem::Resource,BudgetAdmissionCategory::Ordinary,BudgetValueKind::Known,count,0,
            {MakeTypeId("tye.resource.source_input"),MakeTypeId(path.generic_string()),configuration}});if(!held)return Result<void>::Failure(held.GetError());input.Budget=std::move(held).Value();auto committed=input.Budget.Commit();if(!committed)return committed;}
        input.Bytes.resize(count);return Result<void>::Success();
    };
#if defined(__APPLE__) || defined(__linux__)
    struct File final {int Value=-1;~File(){if(Value>=0)::close(Value);}} file{::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW)};
    if(file.Value<0){if(errno==ENOENT)return Output::Success(std::move(input));return Output::Failure("resource.metadata_open_failed","Could not open the original resource metadata.");}
    struct stat before{},after{};
    if(::fstat(file.Value,&before) || !S_ISREG(before.st_mode) || before.st_size<0 || before.st_size>65536)return Output::Failure("resource.metadata_extent_invalid","Resource metadata requires a regular file of at most 64 KiB.");
    input.Present=true;auto ready=reserve(before.st_size);if(!ready)return Output::Failure(ready.GetError());
    std::size_t offset=0;
    while(offset<input.Bytes.size()){
        const auto read=::read(file.Value,input.Bytes.data()+offset,input.Bytes.size()-offset);
        if(read<0 && errno==EINTR)continue;
        if(read<=0)return Output::Failure("resource.metadata_read_failed","Resource metadata changed or could not be read completely.");offset+=static_cast<std::size_t>(read);
    }
    char excess=0;const auto extra=::read(file.Value,&excess,1);
    if(extra!=0 || ::fstat(file.Value,&after) || before.st_dev!=after.st_dev || before.st_ino!=after.st_ino || before.st_size!=after.st_size || before.st_mode!=after.st_mode
#if defined(__APPLE__)
        || before.st_mtimespec.tv_sec!=after.st_mtimespec.tv_sec || before.st_mtimespec.tv_nsec!=after.st_mtimespec.tv_nsec || before.st_ctimespec.tv_sec!=after.st_ctimespec.tv_sec || before.st_ctimespec.tv_nsec!=after.st_ctimespec.tv_nsec
#else
        || before.st_mtim.tv_sec!=after.st_mtim.tv_sec || before.st_mtim.tv_nsec!=after.st_mtim.tv_nsec || before.st_ctim.tv_sec!=after.st_ctim.tv_sec || before.st_ctim.tv_nsec!=after.st_ctim.tv_nsec
#endif
    )return Output::Failure("resource.metadata_changed_during_read","Resource metadata changed during its original read; retry.");
#else
    std::error_code error;if(!std::filesystem::exists(path,error) && !error)return Output::Success(std::move(input));
    if(error || !std::filesystem::is_regular_file(path,error))return Output::Failure("resource.metadata_extent_invalid","Resource metadata requires a regular file.");
    std::ifstream stream(path,std::ios::binary|std::ios::ate);if(!stream)return Output::Failure("resource.metadata_open_failed","Could not open resource metadata.");
    const auto count=stream.tellg();if(count<0 || count>65536)return Output::Failure("resource.metadata_extent_invalid","Resource metadata exceeds 64 KiB.");
    input.Present=true;auto ready=reserve(static_cast<std::uint64_t>(count));if(!ready)return Output::Failure(ready.GetError());stream.seekg(0);
    if((!input.Bytes.empty() && !stream.read(reinterpret_cast<char*>(input.Bytes.data()),count)) || stream.peek()!=std::char_traits<char>::eof())return Output::Failure("resource.metadata_read_failed","Resource metadata changed during its original read.");
#endif
    return Output::Success(std::move(input));
}
service::ResourceDigest ImportSourceHash(service::ResourceDigest source,std::span<const std::byte> metadata,bool present)noexcept{
    if(!present)return source;const auto meta=service::Sha256(metadata);std::array<std::byte,64> bytes{};
    std::copy(source.begin(),source.end(),bytes.begin());std::copy(meta.begin(),meta.end(),bytes.begin()+source.size());return service::Sha256(bytes);
}
}
auto ResourceManager::Implementation::HashSource(const std::filesystem::path& source,
        std::unique_lock<std::recursive_mutex>& lock, const char* scanKey, bool afterImport) const -> Result<SourceEvidence> {
        PipelineExitRelease relock(&lock, [] {});
        auto approved = SourcePath(source.lexically_relative(Config.AssetRoot));
        if (!approved) return Result<SourceEvidence>::Failure(approved.GetError());
        auto metadataPath=source;metadataPath+=".tyemeta";auto metadata=SourcePath(metadataPath.lexically_relative(Config.AssetRoot));
        if(!metadata)return Result<SourceEvidence>::Failure(metadata.GetError());
        const auto configuration=ConfigurationGeneration;
        const auto stampPath = SharedAssetFolder(source.lexically_relative(Config.AssetRoot))
            ? approved.Value() : source;
        const auto before = CaptureSourceFileStamp(stampPath);
        lock.unlock();
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(afterImport ? resource_manager_test::PipelineLifecyclePhase::SourceImportHashStarted :
                resource_manager_test::PipelineLifecyclePhase::SourceHashStarted);
        auto hash = service::Sha256File(approved.Value());
        if (!hash) return Result<SourceEvidence>::Failure(hash.GetError());
        auto meta=ReadMetadataInput(metadata.Value(),Budget,configuration);if(!meta)return Result<SourceEvidence>::Failure(meta.GetError());
        const auto after = CaptureSourceFileStamp(stampPath);
        if (before.Valid && before != after)
            return Result<SourceEvidence>::Failure("resource.source_changed_during_read",
                "The resource source changed while collecting content evidence; retry.");
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(afterImport ? resource_manager_test::PipelineLifecyclePhase::SourceImportHashRead :
                resource_manager_test::PipelineLifecyclePhase::SourceHashRead);
        if (scanKey)
            if (const auto hook = SourceScanReadHookForTesting.load(std::memory_order_acquire))
                hook(scanKey, 0);
        return Result<SourceEvidence>::Success(SourceEvidence{ImportSourceHash(hash.Value(),meta.Value().Bytes,meta.Value().Present), after});
    }

auto ResourceManager::Implementation::ReadSource(const std::filesystem::path& source,
        std::uint64_t configuration, std::unique_lock<std::recursive_mutex>& lock,
        const char* scanKey) const -> Result<SourceContents> {
        // Both admission and I/O run outside the pipeline lock. Restore it on
        // every exit, including allocation failures, before importer-use cleanup.
        PipelineExitRelease relock(&lock, [] {});
        auto approved=SourcePath(source.lexically_relative(Config.AssetRoot));
        if (!approved) return Result<SourceContents>::Failure(approved.GetError());
        auto metadataPath=source;metadataPath+=".tyemeta";auto approvedMetadata=SourcePath(metadataPath.lexically_relative(Config.AssetRoot));
        if(!approvedMetadata)return Result<SourceContents>::Failure(approvedMetadata.GetError());
        const auto before=CaptureSourceFileStamp(source);
        lock.unlock();
        std::ifstream input(approved.Value(), std::ios::binary | std::ios::ate);
        if (!input) return Result<SourceContents>::Failure(
            "resource.file_open_failed", "Could not open the resource source.");
        const auto size = input.tellg();
        if (size < 0 || static_cast<std::uint64_t>(size) > 4ull * 1024 * 1024 * 1024)
            return Result<SourceContents>::Failure(
                "resource.file_size_invalid", "The resource source size is invalid.");
        SourceContents contents;
        if (Budget && size != 0) {
            auto reserved = Budget->Reserve(BudgetReservationRequest{
                BudgetSubsystem::Resource, BudgetAdmissionCategory::Ordinary,
                BudgetValueKind::Known, static_cast<std::uint64_t>(size), 0,
                {MakeTypeId("tye.resource.source_input"), MakeTypeId(source.generic_string()), configuration}});
            if (!reserved) return Result<SourceContents>::Failure(reserved.GetError());
            contents.Budget = std::move(reserved).Value();
            auto committed = contents.Budget.Commit();
            if (!committed) return Result<SourceContents>::Failure(committed.GetError());
        }
        contents.Bytes.resize(static_cast<std::size_t>(size));
        input.seekg(0);
        if (!contents.Bytes.empty() &&
            !input.read(reinterpret_cast<char*>(contents.Bytes.data()), size))
            return Result<SourceContents>::Failure(
                "resource.file_read_failed", "Could not read the resource source.");
        contents.Hash = service::Sha256(contents.Bytes);
        auto metadata=ReadMetadataInput(approvedMetadata.Value(),Budget,configuration);if(!metadata)return Result<SourceContents>::Failure(metadata.GetError());
        contents.Hash=ImportSourceHash(contents.Hash,metadata.Value().Bytes,metadata.Value().Present);
        contents.MetadataPresent=metadata.Value().Present;contents.MetadataBudget=std::move(metadata.Value().Budget);contents.Metadata=std::move(metadata.Value().Bytes);
        contents.Stamp = CaptureSourceFileStamp(source);
        if(before.Valid && before!=contents.Stamp)return Result<SourceContents>::Failure("resource.source_changed_during_read","The source or import metadata changed during its original read; retry.");
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(resource_manager_test::PipelineLifecyclePhase::SourceInputRead);
        if (scanKey)
            if (const auto hook = SourceScanReadHookForTesting.load(std::memory_order_acquire))
                hook(scanKey, contents.Bytes.size());
        return Result<SourceContents>::Success(std::move(contents));
    }

auto ResourceManager::Implementation::ObserveSource(const std::string& key, const service::ResourceDigest& hash,
                               bool forceGeneration, ResourcePrepareReport* report) -> Result<void> {
        auto found = Observed.find(key);
        if (!forceGeneration && found != Observed.end() && found->second.Exists &&
            found->second.Hash == hash) return Result<void>::Success();
        if (NextSourceGeneration == 0)
            return Result<void>::Failure("resource.source_generation_exhausted", "Source observation generation cannot wrap.");
        bool inserted = false;
        try {
            if (found == Observed.end()) {
                auto insertion = Observed.try_emplace(key);
                found = insertion.first;
                inserted = insertion.second;
            }
        } catch (...) {
            return Result<void>::Failure("resource.observation_allocation_failed",
                "ResourceManager could not retain the source observation.");
        }
        if (Pending.contains(key)) {
            if (!Supersede(key)) {
                if (inserted) Observed.erase(found);
                return Result<void>::Failure("resource.observation_retirement_failed",
                    "The previous source candidate could not transfer to deferred retirement.");
            }
            if (report != nullptr) ++report->Superseded;
        }
        const bool sourceChanged = !found->second.Exists || found->second.Hash != hash;
        const bool warned = !sourceChanged && found->second.PendingPackageWarningEmitted;
        found->second = ObservedSource{hash, TakeIdentity(NextSourceGeneration), true};
        found->second.PendingPackageWarningEmitted = warned;
        if (sourceChanged) LastErrors.erase(key);
        return Result<void>::Success();
    }

auto ResourceManager::Implementation::AdmitLoadedPackage(service::ResourcePackage package,
                                    const std::filesystem::path& relative,
                                    const service::ResourceDigest& hash,
                                    std::unique_lock<std::recursive_mutex>& pipelineLock,
                                    bool writeCache,
                                    const std::shared_ptr<BudgetReservation>& preparedBudget) -> Result<void> {
        const auto key = relative.generic_string();
        if (HasManagedPayloads(key)) {
            ResourcePrepareReport ignored;
            return StorePreparedCandidate(std::move(package), relative, hash, ignored, &pipelineLock, preparedBudget);
        }
        if (writeCache) {
            auto path=CachePath(relative);
            if (!path) return Result<void>::Failure(path.GetError());
            auto written = service::WriteResourcePackageAtomically(
                path.Value(), package);
            if (!written) return written;
        }
        return InstallActivePackage(std::move(package), key, hash, pipelineLock, preparedBudget);
    }

auto ResourceManager::Implementation::EnsurePackage(
        const std::filesystem::path& relative,
        bool force,
        bool managedView,
        std::unique_lock<std::recursive_mutex>& pipelineLock) -> Result<PreparedSourceStamp> {
        using PackageResult = Result<PreparedSourceStamp>;
        auto configured = RequireConfigured();
        if (!configured) {
            return PackageResult::Failure(configured.GetError());
        }
        const auto extension = NormalizeExtension(relative.extension().string());
        const auto slotIterator = Slots.find(extension);
        if (slotIterator == Slots.end()) {
            return PackageResult::Failure(
                "resource.importer_not_configured",
                "No resource module is configured for extension " + extension + ".");
        }
        auto approvedSource=SourcePath(relative);
        if (!approvedSource) return PackageResult::Failure(approvedSource.GetError());
        const auto source = std::move(approvedSource).Value();
        const bool shared = SharedAssetFolder(relative) != nullptr;
        if (shared && force)
            return PackageResult::Failure("resource.shared_asset_read_only",
                "Reimport this asset in Hub to publish a new shared folder.");
        const auto logicalSource=Config.AssetRoot/relative;
        const auto key = relative.generic_string();
        const auto selectedSlot = slotIterator->second;
        const auto configuration = ConfigurationGeneration;
        const auto observedBefore = Observed.find(key);
        const auto generationBefore = observedBefore == Observed.end() ? 0 : observedBefore->second.Generation;
        ResourceStartupTiming timing("prepare", key.c_str());
        const auto pin = [&](std::shared_ptr<const service::ResourcePackage> artifact,
                             std::shared_ptr<BudgetReservation> budget) {
            const auto observed = Observed.find(key);
            return PackageResult::Success(PreparedSourceStamp{std::move(budget),
                std::move(artifact), observed == Observed.end() ? 0 : observed->second.Generation,
                ConfigurationGeneration});
        };
        auto sourceHash = [&] {
            ResourceStartupTiming timing("source_hash", key.c_str());
            return HashSource(logicalSource, pipelineLock);
        }();
        const auto currentSlot = Slots.find(extension);
        const auto currentObservation = Observed.find(key);
        auto currentSource = SourcePath(relative);
        if (Lifecycle.IsCancellationRequested() || ConfigurationGeneration != configuration ||
            currentSlot == Slots.end() || currentSlot->second != selectedSlot ||
            !currentSource || currentSource.Value() != source ||
            ((currentObservation == Observed.end() ? 0 : currentObservation->second.Generation) != generationBefore &&
             (!sourceHash || currentObservation == Observed.end() || !currentObservation->second.Exists ||
              currentObservation->second.Hash != sourceHash.Value().Hash)))
            return PackageResult::Failure("resource.prepare_superseded", "Source acquisition changed while hashing; retry.");
        if (!sourceHash) {
            // An already published in-memory Artifact remains authoritative
            // while the source mount is temporarily unavailable.  The
            // watcher will decide later whether this is a real deletion; a
            // synchronous read must not make the active runtime unusable.
            const auto activeArtifact = ActiveArtifacts.find(key);
            if (!force && !managedView &&
                activeArtifact != ActiveArtifacts.end() &&
                activeArtifact->second != nullptr) {
                return pin(activeArtifact->second, ActiveBudgets.at(key));
            }
            return PackageResult::Failure(sourceHash.GetError());
        }
        const auto hash = sourceHash.Value().Hash;
        const auto pinPrepared = [&]() {
            if (const auto current = Pending.find(key); current != Pending.end() && current->second->Artifact &&
                current->second->Artifact->SourceHash == hash)
                return pin(current->second->Artifact, current->second->Budget);
            if (const auto active = ActiveArtifacts.find(key); active != ActiveArtifacts.end() &&
                active->second && active->second->SourceHash == hash)
                return pin(active->second, ActiveBudgets.at(key));
            return PackageResult::Failure("resource.prepare_superseded", "The prepared package lost its owning source version.");
        };
        auto pending = Pending.find(key);
        if (pending != Pending.end() && !pending->second->RemoveSource) {
            const auto observed = Observed.find(key);
            if (observed != Observed.end() && observed->second.Exists &&
                observed->second.Hash == hash &&
                (!pending->second->CandidateCachePath.empty() ||
                 !pending->second->PublishedCachePath.empty())) {
                if (managedView) {
                    // A source with a pending managed update has no single
                    // published view until the EpochBoundary swaps both the
                    // cache and all managed payloads. Do not expose a new
                    // managed subresource alongside old handles.
                    return PackageResult::Failure(
                        "resource.source_update_pending",
                        "The source has a pending managed update; retry after the next EpochBoundary.");
                }
                if (pending->second->Artifact != nullptr) {
                    return pin(pending->second->Artifact, pending->second->Budget);
                }
                const auto& preparedPath =
                    pending->second->CandidateCachePath.empty()
                        ? pending->second->PublishedCachePath
                        : pending->second->CandidateCachePath;
                std::error_code pathError;
                if (!CanonicalCacheFile(preparedPath,pathError))
                    return PackageResult::Failure("resource.cache_path_invalid","The prepared cache path was redirected.");
                auto candidate = service::ReadResourcePackage(preparedPath);
                if (candidate) {
                    auto budget = ReservePackageBudget(candidate.Value(), observed->second.Generation);
                    if (!budget) return PackageResult::Failure(budget.GetError());
                    auto artifact = std::make_shared<const service::ResourcePackage>(std::move(candidate).Value());
                    return pin(std::move(artifact), std::move(budget).Value());
                }
            }
        }
        // Direct loads also establish a source observation.  Deletion
        // discovery is intentionally based on this known-source table, so a
        // source loaded before the first watcher scan remains discoverable.
        auto observation = ObserveSource(key, hash, force || pending != Pending.end());
        if (!observation) {
            return PackageResult::Failure(observation.GetError());
        }
        const auto observationGeneration = Observed.at(key).Generation;
        if (!force) {
            const auto active = ActiveArtifacts.find(key);
            if (active != ActiveArtifacts.end() &&
                active->second != nullptr &&
                active->second->SourceHash == hash) {
                return pin(active->second, ActiveBudgets.at(key));
            }
        }
        if (!force) {
            // Diagnostics do not imply a persistent content failure. Only a
            // Host-verified failure for these exact source/contracts may block.
            if (const auto* previousFailure = CachedSourceFailure(key, hash, selectedSlot)) {
                return PackageResult::Failure(
                    previousFailure->Code,
                    previousFailure->Message);
            }
            auto cached = [&]() -> Result<service::ResourcePackage> {
                ResourceStartupTiming timing("cache_read", key.c_str());
                auto path=shared ? SharedAssetPackage(source) : CachePath(relative);
                if (!path) return Result<service::ResourcePackage>::Failure(path.GetError());
                return service::ReadResourcePackage(path.Value());
            }();
            if (cached && PackageMatchesSource(cached.Value(), relative, hash, selectedSlot->Manifest)) {
                auto migrated = RefreshCachedSchemas(
                    cached.Value(), pipelineLock);
                if (!migrated) {
                    return PackageResult::Failure(migrated.GetError());
                }
                if (migrated.Value()) {
                    auto installed = AdmitLoadedPackage(
                        std::move(cached).Value(), relative, hash, pipelineLock, false);
                    if (!installed) {
                        return PackageResult::Failure(installed.GetError());
                    }
                    if (IsCurrentSourceObservation(key, observationGeneration)) LastErrors.erase(key);
                    return pinPrepared();
                }
            }
            if (shared)
                return PackageResult::Failure("resource.shared_asset_unprepared",
                    "The prepared Hub resource is missing, stale, or incompatible. Reimport and publish the folder in Hub.");
        }
        ImporterOwner provisional(&pipelineLock);
        auto loaded = Load(*selectedSlot, provisional);
        if (!loaded) {
            RecordSourceFailure(relative, observationGeneration, loaded.GetError(), SourceFailureStage::ImporterSetup);
            return PackageResult::Failure(loaded.GetError());
        }
        auto contents = ReadSource(logicalSource, configuration, pipelineLock);
        PipelineExitRelease releaseSource(&pipelineLock, [&] {
            if (contents) {
                std::vector<std::byte>().swap(contents.Value().Metadata);
                contents.Value().MetadataBudget = {};
                std::vector<std::byte>().swap(contents.Value().Bytes);
                contents.Value().Budget = {};
            }
        });
        if (!contents) {
            return PackageResult::Failure(contents.GetError());
        }
        if (ConfigurationGeneration != configuration ||
            !IsCurrentSourceObservation(key, observationGeneration) ||
            contents.Value().Hash != hash) {
            return PackageResult::Failure("resource.prepare_superseded", "The source changed before import preparation.");
        }
        if (!force) {
            // A peer may have published this exact source while its bytes were
            // read. Adopt that artifact instead of staging an unchanged update
            // against the managed Handle the peer is about to publish.
            const auto active = ActiveArtifacts.find(key);
            if (active != ActiveArtifacts.end() && active->second && active->second->SourceHash == hash)
                return pin(active->second, ActiveBudgets.at(key));
        }
        ImportCandidate candidate{source, relative, contents.Value().Bytes, hash, observationGeneration,contents.Value().Metadata,contents.Value().MetadataPresent};
        auto failureStage = SourceFailureStage::Import;
        auto failureKind = resource_internal::ImportFailureKind::Retryable;
        auto imported = ImportPackage(*selectedSlot, candidate, failureStage, failureKind, pipelineLock);
        // Package admission may drop the lock or throw. End this actual use
        // while still locked; detached last-owner state stays on this stack.
        provisional.FinishUseLocked();
        if (!imported) {
            RecordSourceFailure(relative, observationGeneration, imported.GetError(), failureStage, nullptr, failureKind);
            return PackageResult::Failure(imported.GetError());
        }
        if (!force) {
            const auto active = ActiveArtifacts.find(key);
            if (active != ActiveArtifacts.end() && active->second && active->second->SourceHash == hash) {
                // Final validation also releases PipelineMutex. A peer may
                // have completed this exact source while its hash was read.
                std::optional<ImportedPackage> redundant(std::move(imported).Value());
                PipelineExitRelease releaseRedundant(&pipelineLock, [&] { redundant.reset(); });
                return pin(active->second, ActiveBudgets.at(key));
            }
        }
        auto installed = AdmitLoadedPackage(std::move(imported.Value().Value), relative, hash,
            pipelineLock, true, imported.Value().Budget);
        if (!installed) {
            return PackageResult::Failure(installed.GetError());
        }
        if (IsCurrentSourceObservation(key, observationGeneration)) LastErrors.erase(key);
        return pinPrepared();
    }

auto ResourceManager::Implementation::Load(ModuleSlot& slot, ImporterOwner& provisional) -> Result<void> {
        if (provisional.UseSlot || provisional.Library || provisional.Interface.Release) std::terminate();
        if (slot.Uses == std::numeric_limits<std::size_t>::max())
            return Result<void>::Failure("resource.importer_use_exhausted", "Importer use identity count cannot wrap.");
        const auto retainUse = [&]() noexcept {
            ++slot.Uses;
            provisional.UseSlot = &slot;
            provisional.Events = &Events;
            provisional.ModuleId = slot.Manifest.ModuleId;
        };
        if (slot.Interface.Import != nullptr && slot.Library.has_value()) {
            retainUse();
            return Result<void>::Success();
        }
        auto library = resource_service::DynamicLibrary::Open(
            slot.Manifest.LibraryPath);
        if (!library) {
            return Result<void>::Failure(
                "resource.importer_open_failed",
                library.GetError().Message());
        }
        provisional.Library.emplace(std::move(library).Value());
        auto symbol = provisional.Library->FindSymbol(ResourceImporterEntryPoint);
        if (!symbol) {
            return Result<void>::Failure(
                "resource.importer_entry_missing",
                symbol.GetError().Message());
        }
        TyeGetResourceImporterV1 entry = nullptr;
        void* rawSymbol = symbol.Value();
        static_assert(sizeof(entry) == sizeof(rawSymbol));
        std::memcpy(&entry, &rawSymbol, sizeof(entry));
        if (entry == nullptr) {
            return Result<void>::Failure(
                "resource.importer_entry_invalid",
                "The resource importer entry point resolved to null.");
        }
        TyeResourceImporterV1 interface{};
        interface.StructSize = sizeof(interface);
        ResourceModuleError error{};
        if (entry(&interface, &error) == 0) {
            return Result<void>::Failure(
                ErrorCode(error, "resource.importer_entry_failed"),
                ErrorMessage(error, "The resource importer entry point failed."));
        }
        const auto text = [](TyeResourceString value) {
            return resource_boundary::View(value);
        };
        if (interface.StructSize < sizeof(interface) ||
            interface.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION ||
            interface.ContractHash != TYE_RESOURCE_IMPORTER_HASH ||
            interface.Reserved != 0 || interface.Import == nullptr ||
            interface.Release == nullptr) {
            // A malformed table is not a callable ownership contract.
            return Result<void>::Failure("resource.importer_contract_invalid",
                "The importer returned an incomplete stable C operation table.");
        }
        provisional.Interface = std::exchange(interface, {});
        try {
            if (InjectResourceConfigurationFailure("importer_metadata")) throw std::bad_alloc();
            const auto& view = provisional.Interface;
            if (!resource_boundary::Text(view.ModuleId) ||
                !resource_boundary::Text(view.BuildId) ||
                !resource_boundary::Text(view.Version) ||
                !resource_boundary::Array(view.Extensions, view.ExtensionCount)) {
                return Result<void>::Failure("resource.importer_metadata_invalid",
                    "The importer metadata contains an invalid text or array range.");
            }
            if (text(view.ModuleId) != slot.Manifest.ModuleId ||
                text(view.BuildId) != slot.Manifest.BuildId) {
                return Result<void>::Failure("resource.importer_manifest_mismatch",
                    "The loaded resource importer does not match its configured ModuleId or BuildId.");
            }
            std::unordered_set<std::string> describedExtensions;
            for (std::uint32_t index = 0; index < view.ExtensionCount; ++index) {
                if (!resource_boundary::Text(view.Extensions[index])) {
                    return Result<void>::Failure("resource.importer_metadata_invalid",
                        "The importer extension contains an invalid text range.");
                }
                describedExtensions.insert(NormalizeExtension(
                    std::string(text(view.Extensions[index]))));
            }
            for (const auto& configuredExtension : slot.Manifest.Extensions) {
                if (!describedExtensions.contains(
                        NormalizeExtension(configuredExtension))) {
                    return Result<void>::Failure(
                        "resource.importer_extension_mismatch",
                        "The loaded resource importer does not describe every configured extension.");
                }
            }
            slot.Library = std::move(provisional.Library);
            provisional.Library.reset();
            slot.Interface = std::exchange(provisional.Interface, {});
            retainUse();
            Events.EmitKernel([&] {
                return Event::Create(
                    Severity::Info,
                    DiagnosticPhase::Load,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.resource.pipeline")),
                    "resource.importer_loaded",
                    "ResourceManager loaded importer " +
                        slot.Manifest.ModuleId + ".",
                    {});
            });
            return Result<void>::Success();
        } catch (...) {
            return Result<void>::Failure("resource.importer_metadata_allocation_failed",
                "Importer metadata admission failed after acquiring the owner.");
        }
    }

void ResourceManager::Implementation::ImporterOwner::FinishUseLocked() noexcept {
        if (UseSlot) {
            // Every load use returns with the caller's original pipeline lock.
            // The final user detaches before Release, so reentry may only load
            // a new instance while the old code/context completes its return.
            if (!Lock || !Lock->owns_lock() || UseSlot->Uses == 0) std::terminate();
            auto& slot = *std::exchange(UseSlot, nullptr);
            if (--slot.Uses != 0) return;
            Library = std::move(slot.Library);
            slot.Library.reset();
            Interface = std::exchange(slot.Interface, {});
            LogUnload = true;
        }
}

ResourceManager::Implementation::ImporterOwner::~ImporterOwner() {
        FinishUseLocked();
        if (!Interface.Release && !Library) return;
        PipelineExitRelease release(Lock, [&] {
        if (Interface.Release != nullptr) {
            if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                hook(resource_manager_test::PipelineLifecyclePhase::ImporterOwnerReleasing);
            Interface.Release(Interface.Context);
            Interface = {};
            if (LogUnload) Events->EmitKernel([&] {
                return Event::Create(
                    Severity::Info,
                    DiagnosticPhase::Retire,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.resource.pipeline")),
                    "resource.importer_unloaded",
                    "ResourceManager unloaded importer " +
                        std::string(ModuleId) + ".",
                    {});
            });
        }
        Library.reset();
        });
}

auto ResourceManager::Implementation::Unload(ModuleSlot& slot,
        std::unique_lock<std::recursive_mutex>* lock) noexcept -> ImporterOwner {
        if (slot.Uses != 0) std::terminate(); // Teardown requires all actual users to have returned.
        ImporterOwner retired(lock);
        retired.Library = std::move(slot.Library);
        slot.Library.reset();
        retired.Interface = std::exchange(slot.Interface, {});
        retired.Events = &Events;
        retired.ModuleId = slot.Manifest.ModuleId;
        retired.LogUnload = true;
        return retired;
}

auto ResourceManager::Implementation::ImportPackage(
        ModuleSlot& slot,
        const ImportCandidate& candidate,
        SourceFailureStage& failureStage,
        resource_internal::ImportFailureKind& failureKind,
        std::unique_lock<std::recursive_mutex>& pipelineLock) -> Result<ImportedPackage> {
        using Output = Result<ImportedPackage>;
        failureStage = SourceFailureStage::Import;
        failureKind = resource_internal::ImportFailureKind::Retryable;
        if (slot.Interface.Import == nullptr) {
            return Output::Failure(
                "resource.importer_not_loaded",
                "The resource importer interface is not loaded.");
        }
        const auto configuration = ConfigurationGeneration;
        const auto sourceKey = candidate.Relative.generic_string();
        const auto interpretation = FailureContractFingerprint(slot);
        ImportedPackage owned;
        auto& package = owned.Value;
        package.SourcePath = candidate.Relative.generic_string();
        package.SourceHash = candidate.Hash;
        package.ImporterModuleId = slot.Manifest.ModuleId;
        package.ImporterBuildId = slot.Manifest.BuildId;
        package.ImporterVersion = slot.Manifest.Version;
        package.CatalogSetFingerprint = CatalogSetFingerprint();
        package.TargetAbiFingerprint =
            service::CurrentResourceTargetAbiFingerprint();
        PackageImportSink sink(
            package,
            [this](TypeId type) {
                std::shared_ptr<const ResourceManager::DataCatalogEntry> registered;
                {
                    auto resourceLock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
                    const auto runtime = Owner._runtimeTypeByStableType.find(type);
                    if (runtime == Owner._runtimeTypeByStableType.end()) {
                        return Result<PackageImportSink::ResolvedData>::Failure(
                            "resource.data_catalog_type_missing", "No schema is registered for the imported stable type.");
                    }
                    const auto found = Owner._dataByRuntimeType.find(runtime->second);
                    if (found == Owner._dataByRuntimeType.end()) {
                        return Result<PackageImportSink::ResolvedData>::Failure(
                            "resource.data_catalog_type_missing", "The registered schema has retired.");
                    }
                    registered = found->second;
                }
                auto resolved = Result<std::shared_ptr<const ResourceManager::DataCatalogEntry>>::Success(std::move(registered));
                if (!resolved) {
                    return Result<PackageImportSink::ResolvedData>::Failure(resolved.GetError());
                }
                return Result<PackageImportSink::ResolvedData>::Success(
                    PackageImportSink::ResolvedData{
                        resolved.Value()->Interface,
                        resolved.Value()->CatalogLease,
                        resolved.Value()->CatalogId,
                        resolved.Value()->CatalogBuildId,
                        resolved.Value()->SchemaLayoutHash,
                        resolved.Value()->Serialization,
                    });
            },
            [&](std::uint64_t bytes) -> Result<void> {
                if (!Budget) return Result<void>::Success();
                const auto classifyRejection = [&] {
                    const auto& limits = Budget->Config();
                    const auto& resource = limits.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)];
                    failureStage = bytes > std::min(limits.Global.AdmissionLimit, resource.AdmissionLimit)
                        ? SourceFailureStage::FixedBudget : SourceFailureStage::CandidateAdmission;
                };
                if (!owned.Budget) {
                    auto reserved = Budget->Reserve({BudgetSubsystem::Resource,
                        BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
                        bytes, 1, {MakeTypeId("tye.resource.source"),
                            MakeTypeId(package.SourcePath), candidate.ObservationGeneration}});
                    if (!reserved) {
                        classifyRejection();
                        return Result<void>::Failure(reserved.GetError());
                    }
                    auto token = std::make_shared<BudgetReservation>(std::move(reserved).Value());
                    auto committed = token->Commit();
                    if (!committed) {
                        failureStage = SourceFailureStage::CandidateAdmission;
                        return committed;
                    }
                    owned.Budget = std::move(token);
                    return Result<void>::Success();
                }
                auto resized = owned.Budget->Resize(bytes);
                if (!resized) classifyRejection();
                return resized;
            });
        const auto sourceText = candidate.Source.generic_string();
        const auto relativeText = candidate.Relative.generic_string();
        struct ImportCancellation final {
            WorkLifecycle& Host;
            WorkLifecycle* Load;
            std::chrono::steady_clock::time_point Deadline;
            const ResourceConfigurationAuthority* Configuration;
            bool Requested() const noexcept {
                return Host.IsCancellationRequested() || (Load != nullptr && Load->IsCancellationRequested()) ||
                    (Configuration && Configuration->IsCancellationRequested()) ||
                    std::chrono::steady_clock::now() >= Deadline;
            }
        } cancellation{Lifecycle, ScopedLoadCancellation, ScopedLoadDeadline, ScopedConfigurationCancellation};
        const TyeResourceImportRequestV1 request{
            sizeof(TyeResourceImportRequestV1), TYE_RESOURCE_IMPORTER_VERSION,
            {sourceText.data(), sourceText.size()},
            {relativeText.data(), relativeText.size()},
            {candidate.Contents.data(), candidate.Contents.size()},
            &cancellation, [](void* context) -> std::uint32_t {
                return static_cast<ImportCancellation*>(context)->Requested() ? 1u : 0u;
            },{candidate.MetadataPresent?candidate.Metadata.data():nullptr,candidate.Metadata.size()},candidate.MetadataPresent?1u:0u,0};
        ResourceModuleError error{};
        if (cancellation.Requested()) {
            return Output::Failure(
                "resource.import_cancelled", "The import was cancelled before entering owner code.");
        }
        const auto identity = AllocateHostInvocationIdentity();
        if (!identity) return Output::Failure(
            "resource.import_identity_exhausted", "Import callback identities are exhausted.");
        const auto imported = [&] {
            HostCallbackContext<PackageImportSink> callback(sink, identity);
            const auto sinkApi = sink.Api();
            return slot.Interface.Import(slot.Interface.Context, &request, &sinkApi, &error);
        }();
        if (cancellation.Requested()) {
            return Output::Failure(
                "resource.import_cancelled", "The import was cancelled and cannot publish outputs.");
        }
        if (imported == 0 || sink.Failed) {
            if (sink.Failed) failureKind = sink.FailureKind;
            return Output::Failure(
                ErrorCode(error, "resource.import_failed"),
                ErrorMessage(error, "The resource importer failed without a diagnostic."));
        }
        if (package.Entries.empty()) {
            return Output::Failure(
                "resource.import_no_outputs",
                "The resource importer succeeded without producing outputs.");
        }

        // Re-resolve the logical key: candidate.Source may be the old target
        // of an in-root symlink that changed while owner code was importing.
        // Preserve the existing path-denial diagnostic before the shared hash
        // operation independently validates its own file access.
        auto approved = SourcePath(candidate.Relative);
        if (!approved) return Output::Failure(approved.GetError());
        const auto finalSource = Config.AssetRoot / candidate.Relative;
        auto sourceAfterImport = HashSource(finalSource, pipelineLock, nullptr, true);
        if (ConfigurationGeneration != configuration ||
            !IsCurrentSourceObservation(sourceKey, candidate.ObservationGeneration) ||
            FailureContractFingerprint(slot) != interpretation) {
            return Output::Failure("resource.prepare_superseded",
                "The source, configuration or interpretation changed during final import validation.");
        }
        if (cancellation.Requested()) {
            return Output::Failure("resource.import_cancelled",
                "The import was cancelled during final source validation.");
        }
        if (!sourceAfterImport || sourceAfterImport.Value().Hash != candidate.Hash) {
            return Output::Failure(
                "resource.source_changed_during_import",
                "The source changed while the importer was running.");
        }

        return Output::Success(std::move(owned));
    }

auto ResourceManager::Implementation::PrepareImportedCandidate(
        ModuleSlot& slot,
        const ImportCandidate& source,
        ResourcePrepareReport& report,
        std::unique_lock<std::recursive_mutex>& pipelineLock) -> Result<void> {
        auto failureStage = SourceFailureStage::Import;
        auto failureKind = resource_internal::ImportFailureKind::Retryable;
        auto imported = ImportPackage(slot, source, failureStage, failureKind, pipelineLock);
        if (!imported) {
            RecordSourceFailure(source.Relative, source.ObservationGeneration,
                imported.GetError(), failureStage, nullptr, failureKind);
            return Result<void>::Failure(imported.GetError());
        }
        const auto key = source.Relative.generic_string();
        // Admission releases PipelineMutex. Another preparation of this same
        // observation may install or publish a usable package before we return.
        // A weak owner identity survives retirement without pinning the old
        // package/budget or confusing an allocation at a reused address.
        std::weak_ptr<const service::ResourcePackage> publishedBefore;
        if (const auto active = ActiveArtifacts.find(key); active != ActiveArtifacts.end())
            publishedBefore = active->second;
        auto admitted = StorePreparedCandidate(
            std::move(imported.Value().Value), source.Relative, source.Hash, report,
            &pipelineLock, imported.Value().Budget);
        if (!admitted) {
            const auto pending = Pending.find(key);
            const bool peerPrepared = pending != Pending.end() && pending->second &&
                pending->second->Generation == source.ObservationGeneration &&
                !pending->second->CaptureInvalidated && pending->second->Artifact &&
                pending->second->Artifact->SourceHash == source.Hash;
            const auto active = ActiveArtifacts.find(key);
            const bool peerPublished = active != ActiveArtifacts.end() && active->second &&
                active->second->SourceHash == source.Hash &&
                (publishedBefore.owner_before(active->second) || active->second.owner_before(publishedBefore));
            // Keep this invocation's error, but do not turn a successful peer
            // into ImportFailed. An unchanged older publication is no recovery.
            if (!peerPrepared && !peerPublished)
                RecordSourceFailure(source.Relative, source.ObservationGeneration,
                    admitted.GetError(), SourceFailureStage::CandidateAdmission);
        }
        return admitted;
    }
} // namespace tye
