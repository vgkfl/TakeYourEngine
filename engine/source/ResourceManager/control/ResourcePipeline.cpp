#include "ResourcePipelinePrivate.hpp"

namespace tye {
auto ResourceManager::Implementation::PrepareUpdates(bool forceContentCheck) -> Result<ResourcePrepareReport> {
        // Reserve the first source before taking PipelineMutex: a saturated
        // importer may be inside that mutex. Later sources admit separately.
        auto firstPreparation = BeginSourcePreparation();
        if (!firstPreparation) return Result<ResourcePrepareReport>::Failure(firstPreparation.GetError());
        // Every actual scan owns its uninstalled/superseded cleanup, whether
        // called by Core or the watcher. Declare before the pipeline lock so
        // object/code/budget returns also run off-lock on exceptional exits.
        PipelineExitRelease release(nullptr, [this]() noexcept {
            DrainDeferredBudgetReleases();
        });
        std::unique_lock lock(PipelineMutex);
        auto configured = RequireConfigured();
        if (!configured) {
            return Result<ResourcePrepareReport>::Failure(configured.GetError());
        }
        ResourcePrepareReport report;
        struct ScanImporter final {
            explicit ScanImporter(std::unique_lock<std::recursive_mutex>* lock) : Owner(lock) {}
            ImporterOwner Owner;
            std::optional<Error> Failure;
        };
        std::unordered_map<ModuleSlot*, ScanImporter> importers;
        std::error_code filesystemError;
        bool scanComplete = true;
        const bool assetRootExists = std::filesystem::exists(
            Config.AssetRoot, filesystemError);
        const bool assetRootDirectory = assetRootExists &&
            std::filesystem::is_directory(Config.AssetRoot, filesystemError);
        if (filesystemError) {
            scanComplete = false;
            RecordIssue(
                report,
                Config.AssetRoot,
                Error{
                    "resource.asset_root_query_failed",
                    filesystemError.message()});
            filesystemError.clear();
        } else if (!assetRootExists || !assetRootDirectory) {
            // A missing/unmounted root is an incomplete observation, never a
            // deletion observation. Only a healthy directory permits the
            // deletion pass below.
            scanComplete = false;
        } else {
            for (std::filesystem::recursive_directory_iterator iterator(
                     Config.AssetRoot,
                     std::filesystem::directory_options::none,
                     filesystemError),
                 end;
                 iterator != end;
                 iterator.increment(filesystemError)) {
                if (filesystemError) {
                    scanComplete = false;
                    report.Issues.push_back(ResourceUpdateIssue{
                        {},
                        "resource.asset_scan_failed",
                        filesystemError.message(),
                    });
                    filesystemError.clear();
                    continue;
                }
                const bool regular = iterator->is_regular_file(filesystemError);
                if (filesystemError) {
                    scanComplete = false;
                    RecordIssue(
                        report,
                        iterator->path(),
                        Error{
                            "resource.asset_entry_query_failed",
                            filesystemError.message()});
                    filesystemError.clear();
                    continue;
                }
                if (!regular) {
                    continue;
                }
                const auto extension =
                    NormalizeExtension(iterator->path().extension().string());
                const auto slot = Slots.find(extension);
                if (slot == Slots.end()) {
                    continue;
                }
                auto preparation = firstPreparation.Value().Owner
                    ? std::move(firstPreparation) : BeginSourcePreparation();
                if (!preparation) {
                    RecordIssue(report, iterator->path(), preparation.GetError());
                    continue;
                }
                PipelineExitRelease releasePreparation(&lock, [this]() noexcept {
                    DrainDeferredBudgetReleases();
                });
                ++report.Observed;
                // Keep the logical alias as the source/cache key. Resolving a
                // symlink must never manufacture ../ components in that key.
                auto relative = iterator->path().lexically_relative(Config.AssetRoot);
                if (SharedAssetFolder(relative)) continue;
                auto approved=SourcePath(relative);
                if (!approved) { RecordIssue(report,iterator->path(),approved.GetError());continue; }
                const auto key = relative.generic_string();
                const auto source = iterator->path();
                const auto selectedSlot = slot->second;
                const auto configuration = ConfigurationGeneration;
                const auto stamp = CaptureSourceFileStamp(source);
                const auto previous = Observed.find(key);
                const auto previousGeneration = previous == Observed.end() ? 0 : previous->second.Generation;
                const auto checkedAt = std::chrono::steady_clock::now();
                const bool reuseHash = !forceContentCheck && stamp.Valid && previous != Observed.end() &&
                    previous->second.Exists && previous->second.ScanStamp == stamp &&
                    checkedAt - previous->second.ContentCheckedAt < std::chrono::seconds(2);
                auto hash = reuseHash ? previous->second.Hash : service::ResourceDigest{};
                std::optional<SourceContents> contents;
                PipelineExitRelease releaseSource(&lock, [&] { contents.reset(); });
                SourceFileStamp afterRead{};
                bool contentChecked = false;
                const auto validateObservation = [&]() -> Result<void> {
                    if (Lifecycle.IsCancellationRequested())
                        return Result<void>::Failure("resource.host_closed", "Host cancellation ended source scanning.");
                    const auto currentSlot = Slots.find(extension);
                    const auto current = Observed.find(key);
                    if (ConfigurationGeneration != configuration || currentSlot == Slots.end() || currentSlot->second != selectedSlot ||
                        (current == Observed.end() ? 0 : current->second.Generation) != previousGeneration)
                        return Result<void>::Failure("resource.prepare_superseded", "A newer source observation replaced this scan.");
                    return Result<void>::Success();
                };
                const auto readSource = [&]() -> Result<void> {
                    auto read = ReadSource(source, configuration, lock, key.c_str());
                    if (read) {
                        hash = read.Value().Hash;
                        afterRead = read.Value().Stamp;
                        contentChecked = true;
                        contents.emplace(std::move(read).Value());
                    }
                    auto current = validateObservation();
                    if (!current) return current;
                    if (!read) return Result<void>::Failure(read.GetError());
                    return Result<void>::Success();
                };
                if (!reuseHash) {
                    // Existing sources need only a bounded streaming audit.
                    // Allocate their full input only if import is actually needed.
                    auto read = [&]() -> Result<void> {
                        if (previous == Observed.end() || !previous->second.Exists) return readSource();
                        auto evidence = HashSource(source, lock, key.c_str());
                        auto current = validateObservation();
                        if (!current) return current;
                        if (!evidence) return Result<void>::Failure(evidence.GetError());
                        hash = evidence.Value().Hash;
                        afterRead = evidence.Value().Stamp;
                        contentChecked = true;
                        return Result<void>::Success();
                    }();
                    if (!read) {
                        RecordIssue(report, source, read.GetError());
                        continue;
                    }
                }
                const auto rememberStamp = [&]() {
                    if (!contentChecked || !stamp.Valid || stamp != afterRead) return;
                    const auto current = Observed.find(key);
                    if (current != Observed.end() && current->second.Hash == hash) {
                        current->second.ScanStamp = afterRead;
                        current->second.ContentCheckedAt = checkedAt;
                    }
                };
                rememberStamp();
                if (!forceContentCheck) {
                    const auto previousFailure = LastErrors.find(key);
                    if (previousFailure != LastErrors.end() &&
                        previousFailure->second.Stage == SourceFailureStage::FixedBudget &&
                        previousFailure->second.SourceHash == hash &&
                        previousFailure->second.Configuration == ConfigurationGeneration &&
                        previousFailure->second.Interpretation == FailureContractFingerprint(*selectedSlot)) {
                        RecordIssue(report, source,
                            Error{previousFailure->second.Code, previousFailure->second.Message});
                        continue;
                    }
                    if (const auto* failure = CachedSourceFailure(key, hash, selectedSlot)) {
                        RecordIssue(report, source, Error{failure->Code, failure->Message});
                        continue;
                    }
                }
                const auto observed = Observed.find(key);
                bool forceRebuild = false;
                if (observed != Observed.end() && observed->second.Exists &&
                    observed->second.Hash == hash) {
                    const auto pending = Pending.find(key);
                    if (pending != Pending.end() &&
                        !pending->second->CaptureInvalidated) {
                        ++report.Reused;
                        continue;
                    }
                    forceRebuild = pending != Pending.end();
                    if (!forceRebuild &&
                        CacheIsCurrent(relative, hash, selectedSlot->Manifest)) {
                        continue;
                    }
                }
                if (!contents) {
                    auto read = readSource();
                    if (!read) { RecordIssue(report, source, read.GetError()); continue; }
                }
                auto observation = ObserveSource(key, hash, true, &report);
                if (!observation) {
                    RecordIssue(report, iterator->path(), observation.GetError());
                    continue;
                }
                rememberStamp();
                if (!forceRebuild &&
                    CacheIsCurrent(relative, hash, selectedSlot->Manifest)) {
                    continue;
                }
                // Keep one importer use per module for this scan, but retain
                // source bytes only until this file's preparation returns.
                auto [entry, inserted] = importers.try_emplace(selectedSlot.get(), &lock);
                auto& importer = entry->second;
                if (inserted) {
                    auto loaded = Load(*selectedSlot, importer.Owner);
                    if (!loaded) importer.Failure = loaded.GetError();
                    else ++report.ModulesLoaded;
                }
                if (importer.Failure) {
                    RecordSourceFailure(relative, Observed.at(key).Generation,
                        *importer.Failure, SourceFailureStage::ImporterSetup, &report);
                    continue;
                }
                const ImportCandidate candidate{source, relative, contents->Bytes,
                    hash, Observed.at(key).Generation,contents->Metadata,contents->MetadataPresent};
                auto imported = PrepareImportedCandidate(
                    *selectedSlot, candidate, report, lock);
                if (!imported) {
                    RecordIssue(report, Config.AssetRoot / candidate.Relative, imported.GetError());
                    continue;
                }
                ++report.Prepared;
                if (IsCurrentSourceObservation(key, candidate.ObservationGeneration)) LastErrors.erase(key);
            }
        }

        if (scanComplete) {
            scanComplete = PrepareDeletedSources(report, lock, firstPreparation);
        }
        report.PendingSources = Pending.size();
        report.PendingBytes = PendingBytes;
        report.PendingPackageBytes = PendingPackageBytes;
        report.PendingSerializedBytes = PendingSerializedBytes;
        report.PendingObjectBytes = PendingObjectBytes;
        return Result<ResourcePrepareReport>::Success(std::move(report));
    }

auto ResourceManager::Implementation::Inspect(const ResourcePath& rawSource) const -> Result<AssetSnapshot> {
        std::optional<service::ResourcePackage> fromDisk;
        std::optional<Error> diskFailure;
        std::unique_lock lock(PipelineMutex);
        auto configured = RequireConfigured();
        if (!configured) {
            return Result<AssetSnapshot>::Failure(configured.GetError());
        }
        ResourceAddress address(rawSource.generic_string());
        auto parsed = ParseAddress(address);
        if (!parsed || !parsed.Value().Subresource.empty()) {
            return Result<AssetSnapshot>::Failure(
                parsed ? "resource.inspect_subresource_not_allowed"
                       : parsed.GetError().Code(),
                parsed ? "InspectAsset accepts a source path without #subresource."
                       : parsed.GetError().Message());
        }
        AssetSnapshot snapshot;
        snapshot.SourcePath = Config.AssetRoot / parsed.Value().RelativeSource;
        auto approvedSource=SourcePath(parsed.Value().RelativeSource);
        auto approvedCache=approvedSource && SharedAssetFolder(parsed.Value().RelativeSource)
            ? SharedAssetPackage(approvedSource.Value()) : CachePath(parsed.Value().RelativeSource);
        if (!approvedSource || !approvedCache)
            return Result<AssetSnapshot>::Failure(!approvedSource?approvedSource.GetError():approvedCache.GetError());
        snapshot.CachePath = std::move(approvedCache).Value();
        const auto key = parsed.Value().RelativeSource.generic_string();
        const auto configuration = ConfigurationGeneration;
        const auto activeBefore = ActiveArtifacts.find(key);
        const auto pendingBefore = Pending.find(key);
        const bool hadMemoryPackage =
            (activeBefore != ActiveArtifacts.end() && activeBefore->second) ||
            (pendingBefore != Pending.end() && pendingBefore->second->Artifact);
        bool sourceExists = false;
        auto hash = [&] {
            {
            PipelineExitRelease relock(&lock, [] {});
            lock.unlock();
            // An in-memory artifact already owns all payloads. Inspect copies
            // only metadata, and reads a disk package only as a fallback.
            if (!hadMemoryPackage) {
                std::error_code cacheError;
                // An absent cache is normal before the first import. Existing
                // but unreadable/invalid caches retain the reader's error.
                if (std::filesystem::exists(snapshot.CachePath, cacheError) || cacheError) {
                    auto read = service::ReadResourcePackage(snapshot.CachePath);
                    if (read) fromDisk.emplace(std::move(read).Value());
                    else diskFailure.emplace(read.GetError());
                }
            }
            std::error_code error;
            sourceExists = std::filesystem::is_regular_file(approvedSource.Value(), error) && !error;
            }
            if(!sourceExists)return Result<service::ResourceDigest>::Failure("resource.file_open_failed", "The resource source is missing.");
            auto evidence=HashSource(snapshot.SourcePath,lock);
            return evidence?Result<service::ResourceDigest>::Success(evidence.Value().Hash):Result<service::ResourceDigest>::Failure(evidence.GetError());
        }();
        if (ConfigurationGeneration != configuration)
            return Result<AssetSnapshot>::Failure("resource.inspect_superseded",
                "Resource configuration changed during inspection; retry.");
        const service::ResourcePackage* package = fromDisk ? &*fromDisk : nullptr;
        const auto lastError =
            LastErrors.find(key);
        const auto pending = Pending.find(
            key);
        const auto activeArtifact = ActiveArtifacts.find(
            key);
        if (activeArtifact != ActiveArtifacts.end() &&
            activeArtifact->second != nullptr) {
            package = activeArtifact->second.get();
        } else if (pending != Pending.end() &&
                   pending->second->Artifact != nullptr) {
            package = pending->second->Artifact.get();
        }
        if (hadMemoryPackage && !package)
            return Result<AssetSnapshot>::Failure("resource.inspect_superseded",
                "The resource artifact changed during inspection; retry.");
        if (!package && diskFailure)
            return Result<AssetSnapshot>::Failure(*diskFailure);
        if (lastError != LastErrors.end()) {
            snapshot.State = AssetState::ImportFailed;
            snapshot.LastErrorCode = lastError->second.Code;
            snapshot.LastErrorMessage = lastError->second.Message;
        }
        if (!sourceExists) {
            snapshot.State = AssetState::Missing;
        } else {
            if (hash) {
                snapshot.SourceHash = hash.Value();
            }
            if (lastError == LastErrors.end() && pending == Pending.end()) {
                const auto extension = NormalizeExtension(
                    parsed.Value().RelativeSource.extension().string());
                const auto slot = Slots.find(extension);
                const bool compatible = package && hash && slot != Slots.end() &&
                    PackageMatchesSource(*package, parsed.Value().RelativeSource,
                                         hash.Value(), slot->second->Manifest);
                snapshot.State = compatible
                                     ? AssetState::Current
                                     : AssetState::Stale;
                if (snapshot.State == AssetState::Current) {
                    auto resourceLock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
                    Owner._resources.ForEach(
                        [&](ResourceSlotHandle,
                            const Resource& resource) {
                            if (resource.Payload != nullptr &&
                                !resource.Payload->SourceDetached.load(
                                    std::memory_order_acquire) &&
                                SourcePart(resource.Payload->Address) ==
                                    parsed.Value().RelativeSource.generic_string() &&
                                resource.Payload->Dirty.load(
                                    std::memory_order_acquire)) {
                                snapshot.State = AssetState::Dirty;
                            }
                        });
                }
            }
        }
        if (lastError == LastErrors.end() && pending != Pending.end()) {
            snapshot.State = AssetState::Pending;
        }
        if (package) {
            snapshot.ImporterModuleId = package->ImporterModuleId;
            snapshot.ImporterBuildId = package->ImporterBuildId;
            for (const auto& entry : package->Entries) {
                snapshot.Subresources.push_back(AssetSubresourceSnapshot{
                    entry.Name,
                    entry.Type,
                    entry.SchemaVersion,
                    static_cast<std::uint64_t>(entry.Payload.size()),
                    entry.CatalogId,
                    entry.CatalogBuildId,
                    entry.SchemaLayoutHash,
                    entry.SerializationContractHash,
                    entry.ProducerRuntimeLayoutHash,
                });
            }
        }
        return Result<AssetSnapshot>::Success(std::move(snapshot));
    }

Result<ResourceSlotHandle> ResourceManager::LoadManagedUntyped(
    ResourceAddress address,
    const DataCatalogEntry& data,
    bool independent) {
    Implementation::Activity activity(*_implementation);
    if (!activity) return Result<ResourceSlotHandle>::Failure("resource.host_closed",
        "Resource pipeline admission is closed for Host shutdown.");
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<ResourceSlotHandle>::Failure(admitted.GetError());
    auto preparation = _implementation->BeginSourcePreparation();
    if (!preparation) return Result<ResourceSlotHandle>::Failure(preparation.GetError());
    auto result = _implementation->LoadManaged(address, data, independent);
    _implementation->DrainDeferredBudgetReleases();
    return result;
}

ResourceManager::ConfigurationOperation::~ConfigurationOperation() {
    if (!_owner) return;
    _owner->_configurationOperations.fetch_sub(1, std::memory_order_release);
}

ResourceManager::ConfigurationAdmission ResourceManager::ClaimConfigurationOperation(
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority, bool tryOnly) const {
    std::unique_lock lock(_resourceMutex, std::defer_lock);
    if (!::tye::detail::AcquireResourceMutex(lock,
        ::tye::resource_manager_test::ResourceMutex::Registry, tryOnly)) return ConfigurationAdmission::Busy;
    if (authority && (authority->_provider != _payloadLeaseProviderId || authority->IsCancellationRequested() ||
        authority->_generation != _implementation->ConfigurationGeneration ||
        (authority->_phase.load(std::memory_order_acquire) != ResourceConfigurationPhase::ActiveForBind &&
         authority->_phase.load(std::memory_order_acquire) != ResourceConfigurationPhase::Committed)))
        return ConfigurationAdmission::Expired;
    if (_configurationAuthority && (!authority || authority != _configurationAuthority))
        return ConfigurationAdmission::Busy;
    if (_configurationOperations == std::numeric_limits<std::size_t>::max())
        return ConfigurationAdmission::Busy;
    ++_configurationOperations;
    return ConfigurationAdmission::Granted;
}

Result<ResourceManager::ConfigurationOperation> ResourceManager::BeginConfigurationOperation(
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority) const {
    const auto admitted = ClaimConfigurationOperation(authority, false);
    if (admitted == ConfigurationAdmission::Expired)
        return Result<ConfigurationOperation>::Failure("resource.configuration_authority_expired",
            "The Host configuration authorization is not valid for this provider and generation.");
    if (admitted != ConfigurationAdmission::Granted)
        return Result<ConfigurationOperation>::Failure("resource.configuration_busy", "A configuration transaction owns Resource admission.");
    return Result<ConfigurationOperation>::Success(ConfigurationOperation(*const_cast<ResourceManager*>(this)));
}

Result<void> ResourceManager::ValidateConfigurationAuthority(
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority) const {
    if (!authority) return Result<void>::Success();
    auto admitted = BeginConfigurationOperation(authority);
    return admitted ? Result<void>::Success()
        : Result<void>::Failure(admitted.GetError());
}

Result<ResourceSlotHandle> ResourceManager::LoadTypedUntyped(RuntimeTypeRequest type,
    ResourceAddress address, bool independent) {
    Implementation::Activity activity(*_implementation);
    if (!activity) return Result<ResourceSlotHandle>::Failure("resource.host_closed", "Resource loading is closed.");
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<ResourceSlotHandle>::Failure(admitted.GetError());
    auto preparation = _implementation->BeginSourcePreparation();
    if (!preparation) return Result<ResourceSlotHandle>::Failure(preparation.GetError());
    auto data = ResolveDataUntyped(type);
    if (!data) return Result<ResourceSlotHandle>::Failure(data.GetError());
    auto result = _implementation->LoadManaged(address, *data.Value(), independent);
    _implementation->DrainDeferredBudgetReleases();
    return result;
}

Result<std::shared_ptr<detail::ManagedResourcePayload>>
ResourceManager::AcquireManagedUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    bool write) const {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<std::shared_ptr<detail::ManagedResourcePayload>>::Failure(
            "resource.invalid_handle",
            "The managed resource Handle is stale, inactive, or has the wrong type.");
    }
    if (resource->Payload == nullptr) {
        return Result<std::shared_ptr<detail::ManagedResourcePayload>>::Failure(
            "resource.payload_missing",
            "The resource identity does not contain a managed payload.");
    }
    if (write && resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly) {
        return Result<std::shared_ptr<detail::ManagedResourcePayload>>::Failure(
            "resource.read_only", "A shared read-only resource cannot grant mutable access.");
    }
    return Result<std::shared_ptr<detail::ManagedResourcePayload>>::Success(
        resource->Payload);
}

Result<void> ResourceManager::ValidatePayloadWriteAccess(TypeId type, ResourceSlotHandle handle) const {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (!resource || resource->Type != type)
        return Result<void>::Failure("resource.invalid_handle", "The resource identity is stale or has another type.");
    return resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly
        ? Result<void>::Failure("resource.read_only", "A shared read-only resource cannot declare write access.")
        : Result<void>::Success();
}

Result<detail::ErasedResourceValue> ResourceManager::CopyManagedUntyped(
    const DataCatalogEntry& binding,
    ResourceSlotHandle handle) const {
    if (binding.Interface == nullptr || !binding.CatalogLease) {
        return Result<detail::ErasedResourceValue>::Failure(
            "resource.catalog_entry_unavailable",
            "The requested Data Catalog entry is unavailable.");
    }
    const auto& data = *binding.Interface;
    auto payload = AcquireManagedUntyped(binding.StableType, handle);
    if (!payload) {
        return Result<detail::ErasedResourceValue>::Failure(payload.GetError());
    }
    std::shared_lock lock(payload.Value()->Mutex);
    const auto* active = payload.Value()->Value.Interface();
    if (active != &data || active->Type() != data.Type() ||
        payload.Value()->Value.RuntimeType() != binding.RuntimeType ||
        active->Size() != data.Size() ||
        active->Alignment() != data.Alignment()) {
        return Result<detail::ErasedResourceValue>::Failure(
            "resource.data_schema_mismatch",
            "The managed payload layout does not match the requested Data type.");
    }
    void* object = nullptr;
    ResourceModuleError error{};
    auto pinned = data.PinObject(binding.CatalogLease);
    if (!pinned) return Result<detail::ErasedResourceValue>::Failure(pinned.GetError());
    if (data.Clone(payload.Value()->Value.Data(), &object, &error) == 0 || object == nullptr) {
        return Result<detail::ErasedResourceValue>::Failure(
            ErrorCode(error, "resource.copy_failed"),
            ErrorMessage(error, "The Resource Data owner could not copy the payload."));
    }
    return Result<detail::ErasedResourceValue>::Success(
        detail::ErasedResourceValue::Adopt(object, data, binding.RuntimeType, std::move(pinned).Value()));
}

Result<std::shared_ptr<const ResourceManager::DataCatalogEntry>>
ResourceManager::ResolveDataUntyped(
    RuntimeTypeRequest type) const {
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<std::shared_ptr<const DataCatalogEntry>>::Failure(admitted.GetError());
    if (type.Key == 0 || type.CompilerTypeName.View().empty() ||
        type.Size == 0 || type.Alignment == 0) {
        return Result<std::shared_ptr<const DataCatalogEntry>>::Failure(
            "resource.runtime_type_invalid",
            "The requested runtime Data type is incomplete.");
    }
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto found = _dataByRuntimeType.find(type.Key);
    if (found == _dataByRuntimeType.end()) {
        return Result<std::shared_ptr<const DataCatalogEntry>>::Failure(
            "resource.data_type_not_registered",
            "No configured Data Catalog provides runtime type " +
                std::string(type.CompilerTypeName.View()) + ".");
    }
    const auto& entry = found->second;
    if (entry == nullptr ||
        entry->CompilerTypeName != type.CompilerTypeName.View() ||
        entry->Size != type.Size || entry->Alignment != type.Alignment) {
        return Result<std::shared_ptr<const DataCatalogEntry>>::Failure(
            "resource.runtime_type_layout_mismatch",
            "The caller's runtime Data type does not match its Catalog entry.");
    }
    return Result<std::shared_ptr<const DataCatalogEntry>>::Success(entry);
}

Result<ResourcePrepareReport> ResourceManager::PrepareResourceUpdates() {
    Implementation::Activity activity(*_implementation);
    if (!activity) return Result<ResourcePrepareReport>::Failure("resource.host_closed",
        "Resource pipeline admission is closed for Host shutdown.");
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<ResourcePrepareReport>::Failure(admitted.GetError());
    auto result = _implementation->PrepareUpdates();
    return result;
}

void ResourceManager::RequestResourceRefresh() noexcept {
    Implementation::Activity activity(*_implementation);
    if (!activity) return;
    if (ClaimConfigurationOperation({}, true) != ConfigurationAdmission::Granted) {
        _implementation->DeferredConfigurationRefresh.store(true, std::memory_order_release);
        return;
    }
    ConfigurationOperation admitted(*this);
    _implementation->RequestRefresh();
}

ResourceCommitReport
ResourceManager::TryCommitResourceUpdatesAtEpochBoundary() noexcept {
    Implementation::Activity activity(*_implementation);
    if (!activity) {
        ResourceCommitReport report;
        report.ErrorCode = MakeTypeId("resource.host_closed");
        return report;
    }
    if (ClaimConfigurationOperation({}, true) != ConfigurationAdmission::Granted) {
        ResourceCommitReport report;
        report.ErrorCode = MakeTypeId("resource.configuration_busy");
        return report;
    }
    ConfigurationOperation admitted(*this);
    return _implementation->CommitPreparedAtEpochBoundary();
}

void ResourceManager::RetireCommittedResourceUpdates() noexcept {
    Implementation::Activity activity(*_implementation);
    if (!activity) return;
    PumpConfiguration();
    if (ClaimConfigurationOperation({}, true) != ConfigurationAdmission::Granted) return;
    ConfigurationOperation admitted(*this);
    if (_implementation->DeferredConfigurationRefresh.exchange(false, std::memory_order_acq_rel))
        _implementation->RequestRefresh();
    _implementation->RetireCommitted();
    try { PumpScopedLoads(); } catch (...) { /* Retain records for the next owner pump. */ }
}

std::size_t ResourceManager::PendingResourceUpdateCount() const noexcept {
    std::lock_guard lock(_implementation->PipelineMutex);
    return _implementation->Pending.size();
}

std::size_t ResourceManager::PendingResourceUpdateBytes() const noexcept {
    std::lock_guard lock(_implementation->PipelineMutex);
    return _implementation->PendingBytes;
}

ResourceMemorySnapshot ResourceManager::MemorySnapshot() const noexcept {
    return _implementation->MemorySnapshot();
}

Result<AssetSnapshot> ResourceManager::InspectAsset(
    ResourcePath source) const {
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<AssetSnapshot>::Failure(admitted.GetError());
    return _implementation->Inspect(source);
}

Result<void> ResourceManager::ReleaseTypedUntyped(
    TypeId type,
    ResourceSlotHandle handle) {
    {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto* resource = _resources.Get(handle);
        if (resource == nullptr || resource->Type != type) {
            return Result<void>::Failure(
                "resource.invalid_handle",
                "Cannot release a stale resource Handle or a different type.");
        }
        if (resource->ScopedAcquisition) return Result<void>::Failure("resource.acquisition_required",
            "A scoped resource must be released through its own acquisition token.");
    }
    return ReleaseSlot(handle);
}

std::string ResourceManager::ManagedKey(
    std::string_view address,
    TypeId type) {
    return std::string(address) + "\n" + std::to_string(type);
}
} // namespace tye
