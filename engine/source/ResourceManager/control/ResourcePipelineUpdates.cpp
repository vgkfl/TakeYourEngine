#include "ResourcePipelinePrivate.hpp"

namespace tye {
auto ResourceManager::Implementation::PrepareManagedPayloads(
        const service::ResourcePackage& package,
        std::unique_lock<std::recursive_mutex>* pipelineLock) -> Result<std::vector<PreparedPayload>> {
        const auto membershipGeneration =
            Owner.ManagedMembershipGeneration(package.SourcePath);
        struct ActivePayload final {
            ResourceSlotHandle Handle;
            std::shared_ptr<detail::ManagedResourcePayload> Payload;
            bool Immutable;
        };
        std::vector<ActivePayload> active;
        std::vector<PreparedPayload> prepared;
        PipelineExitRelease release(pipelineLock, [&]() noexcept {
            prepared.clear();
            active.clear();
        });
        {
            auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            Owner._resources.ForEach(
                [&](ResourceSlotHandle handle, const Resource& resource) {
                    if (resource.Payload != nullptr &&
                        !resource.Payload->SourceDetached.load(
                            std::memory_order_acquire) &&
                        SourcePart(resource.Payload->Address) == package.SourcePath) {
                        active.push_back({handle, resource.Payload,
                            resource.LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly});
                    }
                });
        }
        // Allocate metadata before Decode, then move its complete value into
        // an already retained slot without any further throwing operation.
        prepared.reserve(active.size());
        for (auto& [handle, payload, immutable] : active) {
            const auto* data = payload->Value.Interface();
            if (data == nullptr) {
                continue;
            }
            ResourceAddress address(payload->Address);
            auto parsed = ParseAddress(address);
            if (!parsed) {
                continue;
            }
            Error selectionError;
            const auto* entry = SelectEntry(
                package, parsed.Value(), data->Type(), selectionError);
            prepared.push_back(PreparedPayload{
                handle,
                payload,
                {},
                payload->ManagedAddressKey,
                std::unique_lock<detail::ResourcePayloadAccess>(
                    payload->Mutex, std::defer_lock),
                entry == nullptr,
                payload->InstanceId,
                payload->ContentRevision.load(std::memory_order_acquire),
                membershipGeneration,
                entry == nullptr ? PreparedPayload::CaptureState::Retired
                                 : PreparedPayload::CaptureState::Captured,
                {},
                0,
                false,
                {},
                entry != nullptr && immutable});
            if (entry == nullptr) continue;
            auto value = DeserializeEntry(
                *entry,
                *data,
                payload->Value.RuntimeType(),
                payload->CatalogLease);
            if (!value) {
                return Result<std::vector<PreparedPayload>>::Failure(value.GetError());
            }
            prepared.back().Value = std::move(value.Value());
        }
        return Result<std::vector<PreparedPayload>>::Success(
            std::move(prepared));
    }

auto ResourceManager::Implementation::PrepareDeletedSources(
        ResourcePrepareReport& report,
        std::unique_lock<std::recursive_mutex>& pipelineLock,
        Result<SourcePreparation>& firstPreparation) -> bool {
        // Revalidate the root immediately before deriving deletions.  A root
        // that disappeared after the directory walk is an incomplete
        // observation, not evidence that every observed source was deleted.
        std::error_code rootError;
        const bool rootExists = std::filesystem::exists(
            Config.AssetRoot, rootError);
        const bool rootDirectory = rootExists &&
            std::filesystem::is_directory(Config.AssetRoot, rootError);
        if (rootError || !rootExists || !rootDirectory) {
            if (rootError) {
                RecordIssue(
                    report,
                    Config.AssetRoot,
                    Error{
                        "resource.asset_root_query_failed",
                        rootError.message()});
            }
            return false;
        }

        // Deletion discovery is driven by sources observed by this manager,
        // rather than by whatever cache files happen to remain on disk.  A
        // cache may be removed independently and must not prevent a known
        // source from being retired later.
        struct MissingSource final {
            std::filesystem::path CachePath;
            std::string Key;
            std::uint64_t ObservedGeneration = 0;
        };
        std::vector<MissingSource> missing;
        for (const auto& [key, observed] : Observed) {
            if (SharedAssetFolder(std::filesystem::path(key))) continue;
            if (!observed.Exists || Pending.contains(key)) {
                continue;
            }
            const auto source = Config.AssetRoot / std::filesystem::path(key);
            std::error_code filesystemError;
            const bool sourceExists = std::filesystem::exists(
                source, filesystemError);
            if (filesystemError) {
                RecordIssue(
                    report,
                    source,
                    Error{
                        "resource.source_query_failed",
                        filesystemError.message()});
                return false;
            }
            if (sourceExists) {
                continue;
            }
            auto path=CachePath(std::filesystem::path(key));
            if (!path) { RecordIssue(report,source,path.GetError());return false; }
            missing.push_back(MissingSource{
                std::move(path).Value(),
                key,
                observed.Generation});
        }

        // Do not commit a deletion set if the root became unavailable during
        // per-source probing.  This closes the whole-root move/unmount race
        // for the observable scan boundary.
        rootError.clear();
        const bool rootStillExists = std::filesystem::exists(
            Config.AssetRoot, rootError);
        const bool rootStillDirectory = rootStillExists &&
            std::filesystem::is_directory(Config.AssetRoot, rootError);
        if (rootError || !rootStillExists || !rootStillDirectory) {
            if (rootError) {
                RecordIssue(
                    report,
                    Config.AssetRoot,
                    Error{
                        "resource.asset_root_query_failed",
                        rootError.message()});
            }
            return false;
        }

        // Do not mutate Observed/Pending until the complete cache scan has
        // succeeded. A partial directory view is not evidence that a source
        // was deleted.
        for (const auto& entry : missing) {
            auto preparation = firstPreparation.Value().Owner
                ? std::move(firstPreparation) : BeginSourcePreparation();
            if (!preparation) { RecordIssue(report, Config.AssetRoot / entry.Key, preparation.GetError()); continue; }
            PipelineExitRelease releasePreparation(&pipelineLock, [this]() noexcept {
                DrainDeferredBudgetReleases();
            });
            const auto& key = entry.Key;
            if (NextSourceGeneration == 0) {
                RecordIssue(report, Config.AssetRoot / key, Error{
                    "resource.source_generation_exhausted", "Source observation generation cannot wrap."});
                return false;
            }
            const auto sourceGeneration = TakeIdentity(NextSourceGeneration);
            std::optional<PendingUpdate> candidateOwner(std::in_place);
            auto& candidate = *candidateOwner;
            std::unique_ptr<PendingUpdate> retained;
            PipelineExitRelease release(&pipelineLock, [&]() noexcept {
                ReleaseUninstalledCandidate(retained);
                ReleaseUninstalledCandidate(candidateOwner);
            });
            candidate.Generation = sourceGeneration;
            candidate.Relative = std::filesystem::path(key);
            candidate.PublishedCachePath = entry.CachePath;
            candidate.CandidateCachePath.clear();
            candidate.RemoveSource = true;
            candidate.Maintenance = CacheMaintenanceOperation{
                CacheMaintenanceKind::Remove,
                {},
                candidate.PublishedCachePath,
                0,
                0,
                {},
            };
            try {
                candidate.Maintenance->SourceKey = key;
                candidate.Maintenance->SourceGeneration = sourceGeneration;
                candidate.Maintenance->ConfigurationGeneration = ConfigurationGeneration;
                auto generationReady = Owner.EnsureManagedMembershipGeneration(key);
                if (!generationReady) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        Error{
                            generationReady.GetError().Code(),
                            generationReady.GetError().Message()});
                    continue;
                }
                auto membershipGeneration =
                    Owner.RequireManagedMembershipGeneration(key);
                if (!membershipGeneration) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        Error{
                            membershipGeneration.GetError().Code(),
                            membershipGeneration.GetError().Message()});
                    continue;
                }
                candidate.MembershipGeneration = membershipGeneration.Value();
                ActiveBudgets.try_emplace(key, nullptr);
                {
                    auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
                    Owner._resources.ForEach(
                        [&](ResourceSlotHandle handle, const Resource& resource) {
                            if (resource.Payload != nullptr &&
                                !resource.Payload->SourceDetached.load(
                                    std::memory_order_acquire) &&
                                resource.Payload->SourceKey == key) {
                                candidate.Payloads.push_back(PreparedPayload{
                                    handle,
                                    resource.Payload,
                                    {},
                                    resource.Payload->ManagedAddressKey,
                                    std::unique_lock<detail::ResourcePayloadAccess>(
                                        resource.Payload->Mutex,
                                        std::defer_lock),
                                    true,
                                    resource.Payload->InstanceId,
                                    resource.Payload->ContentRevision.load(
                                        std::memory_order_acquire),
                                    candidate.MembershipGeneration,
                                    PreparedPayload::CaptureState::Retired,
                                    {},
                                    0,
                                    false,
                                    {},
                                });
                            }
                        });
                    candidate.RetiredResources.reserve(candidate.Payloads.size());
                    Owner._resources.ReserveErases(candidate.Payloads.size());
                }
                auto objectAccounting =
                    resource_internal::CalculatePendingObjectAccounting(candidate);
                if (!objectAccounting) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        objectAccounting.GetError());
                    continue;
                }
                const auto objectBytes = objectAccounting.Value().TotalBytes;
                const auto previous = Pending.find(key);
                const auto reclaimable = previous == Pending.end()
                                             ? 0
                                             : previous->second->ObjectBytes;
                const auto retainedPending = PendingObjectBytes -
                    std::min(PendingObjectBytes, reclaimable);
                if (objectBytes >
                        Config.Updates.MaxPendingObjectBytesPerSource ||
                    objectBytes > Config.Updates.MaxPendingObjectBytes -
                                      std::min(
                                          retainedPending,
                                          Config.Updates.MaxPendingObjectBytes)) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        Error{
                            "resource.pending_object_budget_exhausted",
                            "The source deletion candidate exceeds the pending object budget."});
                    continue;
                }
                candidate.ObjectBytes = objectBytes;
                auto candidateBudget = ReserveCandidateBudget(
                    candidate, &pipelineLock);
                if (!candidateBudget) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        candidateBudget.GetError());
                    continue;
                }
                candidate.Budget = std::move(candidateBudget).Value();
                if (!DeferBudgetRelease(candidate.Budget)) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        Error{
                            "resource.budget_release_queue_full",
                            "ResourceManager could not preserve lock-free candidate budget release ownership."});
                    continue;
                }
                const auto currentObserved = Observed.find(key);
                if (currentObserved == Observed.end() ||
                    currentObserved->second.Generation !=
                        entry.ObservedGeneration ||
                    !currentObserved->second.Exists) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        Error{
                            "resource.prepare_superseded",
                            "The deleted source baseline changed while unified budget admission was in progress."});
                    continue;
                }
                const auto currentPending = Pending.find(key);
                const auto currentReclaimable = currentPending == Pending.end()
                                                    ? 0
                                                    : currentPending->second
                                                          ->ObjectBytes;
                const auto currentRetainedPending = PendingObjectBytes -
                    std::min(PendingObjectBytes, currentReclaimable);
                if (objectBytes >
                        Config.Updates.MaxPendingObjectBytesPerSource ||
                    objectBytes > Config.Updates.MaxPendingObjectBytes -
                                      std::min(
                                          currentRetainedPending,
                                          Config.Updates.MaxPendingObjectBytes)) {
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        Error{
                            "resource.pending_object_budget_exhausted",
                            "Concurrent deletion preparation exhausted the pending object budget."});
                    continue;
                }
                // Construct the replacement before touching the existing map
                // node. Replacing an existing unique_ptr is allocation-free;
                // inserting a new node can fail but has no prior candidate to
                // preserve.
                retained = std::make_unique<PendingUpdate>(
                    std::move(candidate));
                auto previousCandidate = Pending.find(key);
                if (previousCandidate == Pending.end()) {
                    auto node = Pending.try_emplace(key).first;
                    node->second = std::move(retained);
                } else {
                    const auto previousBytes = previousCandidate->second->Bytes;
                    const auto previousPackageBytes =
                        previousCandidate->second->PackageBytes;
                    const auto previousSerializedBytes =
                        previousCandidate->second->SerializedPayloadBytes;
                    const auto previousObjectBytes =
                        previousCandidate->second->ObjectBytes;
                    if (!DeferCandidateRelease(
                            previousCandidate->second)) {
                        RecordIssue(
                            report,
                            Config.AssetRoot / std::filesystem::path(key),
                            Error{
                                "resource.budget_release_queue_full",
                                "ResourceManager could not preserve lock-free superseded budget ownership."});
                        continue;
                    }
                    previousCandidate->second = std::move(retained);
                    PendingBytes -= std::min(
                        PendingBytes, previousBytes);
                    PendingPackageBytes -= std::min(
                        PendingPackageBytes, previousPackageBytes);
                    PendingSerializedBytes -= std::min(
                        PendingSerializedBytes,
                        previousSerializedBytes);
                    PendingObjectBytes -= std::min(
                        PendingObjectBytes, previousObjectBytes);
                    ++report.Superseded;
                }
                PendingObjectBytes += objectBytes;
                // The key came from Observed, so this is an in-place value
                // update and cannot allocate.  Keep the source generation
                // change in the same logical transaction as Pending.
                const auto observedEntry = Observed.find(key);
                if (observedEntry == Observed.end()) {
                    static_cast<void>(Supersede(key));
                    RecordIssue(
                        report,
                        Config.AssetRoot / std::filesystem::path(key),
                        Error{
                            "resource.observation_invariant_broken",
                            "A known source disappeared from the observation table."});
                    continue;
                }
                observedEntry->second = ObservedSource{{}, sourceGeneration, false};
                LastErrors.erase(key);
                ++report.Prepared;
            } catch (...) {
                RecordIssue(
                    report,
                    Config.AssetRoot / std::filesystem::path(key),
                    Error{
                        "resource.pending_allocation_failed",
                        "ResourceManager could not retain a source deletion candidate."});
            }
        }
        return true;
    }

auto ResourceManager::Implementation::RefreshCachedSchemas(
        service::ResourcePackage& package,
        std::unique_lock<std::recursive_mutex>& pipelineLock) -> Result<bool> {
        bool changed = false;
        for (auto& entry : package.Entries) {
            ResourceManager::DataCatalogEntry provider;
            {
                auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
                const auto runtime =
                    Owner._runtimeTypeByStableType.find(entry.Type);
                if (runtime == Owner._runtimeTypeByStableType.end()) {
                    continue;
                }
                const auto found = Owner._dataByRuntimeType.find(
                    runtime->second);
                if (found == Owner._dataByRuntimeType.end() ||
                    found->second == nullptr ||
                    found->second->Interface == nullptr ||
                    found->second->Interface->Schema().Version ==
                        entry.SchemaVersion) {
                    continue;
                }
                provider = *found->second;
            }
            detail::ErasedResourceValue migrated;
            // Keep a complete converted object and its metadata/code owner
            // until both success and rejection can destroy them off-lock.
            PipelineExitRelease release(&pipelineLock, [&]() noexcept {
                migrated.Reset();
                provider.CatalogLease.reset();
            });
            auto decoded = DeserializeEntry(
                entry,
                *provider.Interface,
                provider.RuntimeType,
                provider.CatalogLease);
            if (!decoded) {
                return Result<bool>::Success(false);
            }
            migrated = std::move(decoded).Value();
            VectorResourceWriter writer;
            ResourceModuleError error{};
            if (provider.Interface->Serialize(
                    migrated.Data(), writer, &error) == 0) {
                return Result<bool>::Failure(
                    ErrorCode(error, "resource.schema_migration_serialize_failed"),
                    ErrorMessage(error, "A converted cache payload could not be serialized."));
            }
            entry.SchemaVersion = provider.Interface->Schema().Version;
            entry.Payload = std::move(writer.Bytes);
            entry.Checksum = service::Sha256(entry.Payload);
            changed = true;
        }
        if (!changed) {
            return Result<bool>::Success(true);
        }
        Events.EmitKernel([&] {
            return Event::Create(
                Severity::Info,
                DiagnosticPhase::Runtime,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.resource.pipeline")),
                "resource.cache_schema_migrated",
                "ResourceManager converted compatible cached Data schemas in the active Artifact.",
                {});
        });
        return Result<bool>::Success(true);
    }

auto ResourceManager::Implementation::CacheIsCurrent(
        const std::filesystem::path& relative,
        const service::ResourceDigest& hash,
        const ResourceImporterManifest& manifest) -> bool {
        const auto failure = LastErrors.find(relative.generic_string());
        if (failure != LastErrors.end()) {
            return false;
        }
        const auto active = ActiveArtifacts.find(relative.generic_string());
        std::optional<service::ResourcePackage> fromDisk;
        const service::ResourcePackage* package = nullptr;
        if (active != ActiveArtifacts.end() && active->second) {
            // This immutable artifact is already owned by the current pipeline.
            // Avoid reading its disk copy and cloning every payload per scan.
            package = active->second.get();
        } else {
            auto path=CachePath(relative);
            if (!path) return false;
            auto read = service::ReadResourcePackage(path.Value());
            if (!read) return false;
            fromDisk.emplace(std::move(read).Value());
            package = &*fromDisk;
        }
        return package && PackageMatchesSource(*package, relative, hash, manifest);
    }

std::uint64_t ResourceManager::Implementation::CatalogSetFingerprint() const {
        std::uint64_t fingerprint = 1469598103934665603ull;
        for (const auto& catalog : Config.DataCatalogs) {
            fingerprint = FingerprintText(fingerprint, catalog.CatalogId);
            fingerprint = FingerprintText(fingerprint, catalog.BuildId);
        }
        return fingerprint;
    }

bool ResourceManager::Implementation::PackageMatchesSource(
        const service::ResourcePackage& package,
        const std::filesystem::path& relative,
        const service::ResourceDigest& hash,
        const ResourceImporterManifest& manifest) const {
        // Hub and project catalogs may differ. Every entry must still match
        // the consuming project's registered codec and layout.
        if (package.SourcePath != relative.generic_string() ||
            package.SourceHash != hash ||
            package.ImporterModuleId != manifest.ModuleId ||
            package.ImporterBuildId != manifest.BuildId ||
            package.TargetAbiFingerprint != service::CurrentResourceTargetAbiFingerprint() ||
            (!SharedAssetFolder(relative) && package.CatalogSetFingerprint != CatalogSetFingerprint())) {
            return false;
        }
        {
            auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            for (const auto& entry : package.Entries) {
                const auto runtime = Owner._runtimeTypeByStableType.find(
                    entry.Type);
                if (runtime == Owner._runtimeTypeByStableType.end()) {
                    return false;
                }
                const auto found = Owner._dataByRuntimeType.find(runtime->second);
                if (found == Owner._dataByRuntimeType.end() ||
                    found->second == nullptr) {
                    return false;
                }
                const auto& current = *found->second;
                if (entry.CatalogId != current.CatalogId ||
                    entry.CatalogBuildId != current.CatalogBuildId ||
                    entry.SchemaLayoutHash != current.SchemaLayoutHash ||
                    entry.SerializationFormatVersion !=
                        current.Serialization.FormatVersion ||
                    entry.SerializationContractHash !=
                        current.Serialization.ContractHash ||
                    entry.ProducerRuntimeLayoutHash !=
                        current.Serialization.RuntimeLayoutHash ||
                    entry.Portability != current.Serialization.Portability) {
                    return false;
                }
            }
        }
        return true;
    }
} // namespace tye
