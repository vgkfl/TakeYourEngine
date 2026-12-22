#include "ResourcePipelinePrivate.hpp"

namespace tye {
ResourceManager::Implementation::Implementation(
        ResourceManager& owner,
        EventLog& events,
        BudgetLedger* budget)
        : Owner(owner), Events(events), Budget(budget),
          ScopedLoads(detail::ResourceMetadataAllocator<std::shared_ptr<detail::ResourceLoadEntry>>(owner._metadataMemory)),
          InitialServices(owner._metadataMemory),
          CurrentServices(std::shared_ptr<ServiceState>{}, &InitialServices) {}

auto ResourceManager::Implementation::ReserveManagedPayloadBudget(
        const detail::ErasedResourceValue& value,
        std::string_view address,
        std::string_view source,
        std::string_view key,
        std::uint64_t generation) -> Result<std::shared_ptr<BudgetReservation>> {
        if (Budget == nullptr) {
            return Result<std::shared_ptr<BudgetReservation>>::Success({});
        }
        std::uint64_t bytes = sizeof(detail::ManagedResourcePayload);
        const auto add = [&](std::size_t valueBytes) noexcept {
            if (valueBytes >
                std::numeric_limits<std::uint64_t>::max() - bytes) {
                return false;
            }
            bytes += static_cast<std::uint64_t>(valueBytes);
            return true;
        };
        if (!add(value.Storage().Size) || !add(address.size() + 1) ||
            !add(source.size() + 1) || !add(key.size() + 1)) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(
                "resource.budget_charge_overflow",
                "Managed payload storage exceeded the budget value range.");
        }
        auto reserved = Budget->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Resource,
            BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Known,
            bytes,
            0,
            BudgetScopeOwner{
                MakeTypeId("tye.resource.managed_payload"),
                MakeTypeId(key),
                generation},
        });
        if (!reserved) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(reserved.GetError());
        }
        try {
            auto token = std::make_shared<BudgetReservation>(
                std::move(reserved).Value());
            auto committed = token->Commit();
            if (!committed) {
                return Result<std::shared_ptr<BudgetReservation>>::Failure(committed.GetError());
            }
            return Result<std::shared_ptr<BudgetReservation>>::Success(
                std::move(token));
        } catch (...) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(
                "resource.budget_token_allocation_failed",
                "ResourceManager could not retain the managed payload budget token.");
        }
    }

auto ResourceManager::Implementation::ReservePackageBudget(
        const service::ResourcePackage& package,
        std::uint64_t generation,
        const std::shared_ptr<BudgetReservation>& preparedBudget) -> Result<std::shared_ptr<BudgetReservation>> {
        if (Budget == nullptr) {
            return Result<std::shared_ptr<BudgetReservation>>::Success({});
        }
        std::uint64_t bytes = sizeof(service::ResourcePackage);
        const auto add = [&](std::size_t valueBytes) noexcept {
            if (valueBytes >
                std::numeric_limits<std::uint64_t>::max() - bytes) {
                return false;
            }
            bytes += static_cast<std::uint64_t>(valueBytes);
            return true;
        };
        if (!add(package.SourcePath.capacity()) ||
            !add(package.ImporterModuleId.capacity()) ||
            !add(package.ImporterBuildId.capacity()) ||
            !add(package.ImporterVersion.capacity()) ||
            package.Entries.capacity() >
                std::numeric_limits<std::uint64_t>::max() /
                    sizeof(service::ResourcePackageEntry) ||
            !add(package.Entries.capacity() *
                 sizeof(service::ResourcePackageEntry))) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(
                "resource.budget_charge_overflow",
                "Active resource package storage exceeded the budget value range.");
        }
        for (const auto& entry : package.Entries) {
            if (!add(entry.Name.capacity()) ||
                !add(entry.CatalogId.capacity()) ||
                !add(entry.CatalogBuildId.capacity()) ||
                !add(entry.Payload.capacity())) {
                return Result<std::shared_ptr<BudgetReservation>>::Failure(
                    "resource.budget_charge_overflow",
                    "Active resource package storage exceeded the budget value range.");
            }
        }
        if (preparedBudget) {
            auto resized = preparedBudget->Resize(bytes);
            if (!resized) return Result<std::shared_ptr<BudgetReservation>>::Failure(resized.GetError());
            auto known = preparedBudget->ReclassifyValue(BudgetValueKind::Known);
            if (!known) return Result<std::shared_ptr<BudgetReservation>>::Failure(known.GetError());
            return Result<std::shared_ptr<BudgetReservation>>::Success(preparedBudget);
        }
        auto reserved = Budget->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Resource,
            BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Known,
            bytes,
            0,
            BudgetScopeOwner{
                MakeTypeId("tye.resource.active_package"),
                MakeTypeId(package.SourcePath),
                generation},
        });
        if (!reserved) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(reserved.GetError());
        }
        try {
            auto token = std::make_shared<BudgetReservation>(
                std::move(reserved).Value());
            auto committed = token->Commit();
            if (!committed) {
                return Result<std::shared_ptr<BudgetReservation>>::Failure(committed.GetError());
            }
            return Result<std::shared_ptr<BudgetReservation>>::Success(
                std::move(token));
        } catch (...) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(
                "resource.budget_token_allocation_failed",
                "ResourceManager could not retain the active package budget token.");
        }
    }

auto ResourceManager::Implementation::InstallActivePackage(
        service::ResourcePackage package,
        const std::string& key,
        const service::ResourceDigest& hash,
        std::unique_lock<std::recursive_mutex>& pipelineLock,
        const std::shared_ptr<BudgetReservation>& preparedBudget) -> Result<void> {
        const auto observed = Observed.find(key);
        if (observed == Observed.end() || !observed->second.Exists ||
            observed->second.Hash != hash) {
            return Result<void>::Failure(
                "resource.observation_missing",
                "ResourceManager lost the source generation before active package admission.");
        }
        const auto generation = observed->second.Generation;
        const auto configuration = ConfigurationGeneration;
        try {
            ActiveArtifacts.try_emplace(key, nullptr);
            ActiveBudgets.try_emplace(key, nullptr);
        } catch (...) {
            return Result<void>::Failure(
                "resource.artifact_allocation_failed",
                "ResourceManager could not retain active package registry slots.");
        }

        pipelineLock.unlock();
        auto packageBudget = ReservePackageBudget(package, generation, preparedBudget);
        std::shared_ptr<const service::ResourcePackage> artifact;
        if (packageBudget) {
            try {
                artifact =
                    std::make_shared<const service::ResourcePackage>(std::move(package));
            } catch (...) {
                packageBudget =
                    Result<std::shared_ptr<BudgetReservation>>::Failure(
                        "resource.artifact_allocation_failed",
                        "ResourceManager could not retain the active cache Artifact.");
            }
        }
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(resource_manager_test::PipelineLifecyclePhase::ActivePackagePrepared);
        pipelineLock.lock();
        if (!packageBudget) {
            return Result<void>::Failure(packageBudget.GetError());
        }
        auto token = std::move(packageBudget).Value();
        const auto currentObserved = Observed.find(key);
        if (currentObserved == Observed.end() ||
            !currentObserved->second.Exists ||
            currentObserved->second.Hash != hash ||
            currentObserved->second.Generation != generation ||
            ConfigurationGeneration != configuration) {
            pipelineLock.unlock();
            artifact.reset();
            token.reset();
            pipelineLock.lock();
            return Result<void>::Failure(
                "resource.prepare_superseded",
                "The source, domain or source-following membership changed during active package admission.");
        }
        const auto published = ActiveArtifacts.find(key);
        const bool samePublishedVersion = published != ActiveArtifacts.end() &&
            published->second != nullptr && *published->second == *artifact;
        if (samePublishedVersion || HasManagedPayloads(key)) {
            pipelineLock.unlock();
            artifact.reset();
            token.reset();
            pipelineLock.lock();
            if (samePublishedVersion) return Result<void>::Success();
            return Result<void>::Failure("resource.prepare_superseded",
                "A source-following instance appeared before the new artifact could be published.");
        }

        std::shared_ptr<const service::ResourcePackage> oldArtifact;
        std::shared_ptr<BudgetReservation> oldBudget;
        ActiveArtifacts[key].swap(oldArtifact);
        ActiveArtifacts[key].swap(artifact);
        ActiveBudgets[key].swap(oldBudget);
        ActiveBudgets[key].swap(token);
        pipelineLock.unlock();
        oldArtifact.reset();
        oldBudget.reset();
        pipelineLock.lock();
        return Result<void>::Success();
    }

auto ResourceManager::Implementation::PrepareShutdown(std::chrono::steady_clock::time_point deadline) -> Result<void> {
        std::array<std::shared_ptr<ServiceState>, 3> services;
        {
            std::unique_lock configurationLock(ConfigurationMutex, std::try_to_lock);
            if (!configurationLock.owns_lock()) return Result<void>::Failure("resource.host_shutdown_blocked",
                "Resource configuration preparation still owns its lifecycle claim.");
            services[0] = std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire);
            if (Configuration) {
                services[1] = Configuration->OriginalServices;
                services[2] = Configuration->CandidateServices;
                const auto& authority = Configuration->Authority;
                auto phase = authority->_phase.load(std::memory_order_acquire);
                while (phase == ResourceConfigurationPhase::Prepared || phase == ResourceConfigurationPhase::ActiveForBind) {
                    if (authority->_phase.compare_exchange_weak(phase, ResourceConfigurationPhase::Aborting, std::memory_order_acq_rel)) {
                        authority->_cancelled.store(true, std::memory_order_release);
                        break;
                    }
                }
            }
            Lifecycle.RequestCancellation();
            static_cast<void>(Lifecycle.TryFinish(WorkOutcome::Cancelled));
        }
        // Pair notification with the service wait mutex: cancellation cannot
        // land between its predicate check and sleep and lose the wakeup.
        for (const auto& service : services) {
            if (!service) continue;
            { std::lock_guard lock(service->WatchMutex); service->WatchWake.notify_all(); }
            { std::lock_guard lock(service->MaintenanceMutex); service->MaintenanceWake.notify_all(); }
        }
        { std::lock_guard lock(LoadMutex); LoadWake.notify_all(); }
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(resource_manager_test::PipelineLifecyclePhase::ShutdownObserve);
        while (!Lifecycle.IsExecutionSettled()) {
            Owner.PumpConfiguration();
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                // Recheck at the deadline so a completed final return is not
                // converted into a false blocker by a stale earlier observation.
                if (Lifecycle.IsExecutionSettled()) break;
                return Result<void>::Failure("resource.host_shutdown_blocked",
                    "Resource pipeline still owns an import, configuration, watcher or maintenance execution.");
            }
            std::this_thread::sleep_until(std::min(deadline, now + std::chrono::milliseconds(1)));
        }
        Owner.PumpConfiguration();
        {
            std::unique_lock lock(ConfigurationMutex, std::try_to_lock);
            if (!lock.owns_lock() || Configuration) return Result<void>::Failure("resource.host_shutdown_blocked",
                "Resource shutdown retains a configuration transaction until its services and versions retire.");
        }
        // No producer can prepare or publish after the original lifecycle has
        // settled. Return unpublished and last-published candidate payloads
        // before ModuleManager tests their provider generation's code leases.
        PendingMap pendingRelease,retiredRelease;
        std::vector<std::unique_ptr<PendingUpdate>> deferredCandidates;
        std::vector<std::shared_ptr<BudgetReservation>> deferredBudgets;
        {
            std::lock_guard lock(PipelineMutex);
            pendingRelease.swap(Pending);retiredRelease.swap(Retired);
            deferredCandidates.swap(DeferredCandidateReleases);
            deferredBudgets.swap(DeferredBudgetReleases);
            PendingBytes=PendingPackageBytes=PendingSerializedBytes=PendingObjectBytes=0;
        }
        for(auto& [key,candidate]:pendingRelease){static_cast<void>(key);ReleaseUninstalledCandidate(candidate);}
        for(auto& [key,candidate]:retiredRelease){static_cast<void>(key);ReleaseUninstalledCandidate(candidate);}
        for(auto& candidate:deferredCandidates)ReleaseUninstalledCandidate(candidate);
        return Result<void>::Success();
    }

ResourceManager::Implementation::~Implementation() {
        StopWatcher();
        PendingMap pendingRelease;
        PendingMap retiredRelease;
        BudgetMap budgetRelease;
        ArtifactMap artifactRelease;
        std::vector<std::shared_ptr<BudgetReservation>> deferredBudgetRelease;
        std::vector<std::unique_ptr<PendingUpdate>> deferredCandidateRelease;
        std::unordered_map<std::string, std::shared_ptr<ModuleSlot>> slotsRelease;
        {
            std::lock_guard lock(PipelineMutex);
            ClearPending(pendingRelease, retiredRelease);
            artifactRelease.swap(ActiveArtifacts);
            budgetRelease.swap(ActiveBudgets);
            deferredBudgetRelease.swap(DeferredBudgetReleases);
            deferredCandidateRelease.swap(DeferredCandidateReleases);
            slotsRelease.swap(Slots);
        }
        for (auto& [extension, slot] : slotsRelease) {
            static_cast<void>(extension);
            static_cast<void>(Unload(*slot, nullptr));
        }
        // Candidate cleanup is queued before the maintenance worker stops;
        // anything left after the bounded drain is safe to remove on startup.
        StopMaintenance();
        for (auto& candidate : deferredCandidateRelease) ReleaseUninstalledCandidate(candidate);
        for (auto& [key, candidate] : retiredRelease) { static_cast<void>(key); ReleaseUninstalledCandidate(candidate); }
        for (auto& [key, candidate] : pendingRelease) { static_cast<void>(key); ReleaseUninstalledCandidate(candidate); }
    }

auto ResourceManager::Implementation::ClaimConfigurationLayouts(ConfigurationLayouts& layouts) -> bool {
        Owner._resources.ForEach([&](ResourceSlotHandle handle, Resource& resource) {
            if (resource.LayoutProof) layouts.push_back({handle, resource.Type, resource.LayoutProof,
                resource.LayoutProof->Revision.load(std::memory_order_acquire)});
        });
        for (auto it = layouts.begin(); it != layouts.end(); ++it) {
            if (it->Proof->TryBeginInvalidation()) continue;
            for (auto previous = layouts.begin(); previous != it; ++previous)
                previous->Proof->FinishInvalidation(previous->PreviousRevision);
            return false;
        }
        return true;
    }

auto ResourceManager::Implementation::FinishConfigurationLayouts(const ConfigurationLayouts& layouts) noexcept -> void {
        // Claims were collected under the still-held Resource mutex. Every
        // Handle remains valid and CaptureLayoutLocked reads cached codec
        // metadata only; this success path neither allocates nor calls modules.
        for (const auto& claim : layouts) {
            auto identity = Owner.CaptureLayoutLocked(claim.Type, claim.Handle);
            claim.Proof->FinishInvalidation(identity ? MakeResourceLayoutRevision(identity.Value()) : 0);
        }
    }

auto ResourceManager::Implementation::ExchangeConfiguration(PreparedConfiguration& other) noexcept -> void {
        using std::swap;
        swap(Config, other.Config);
        PreparationLimit.store(Config.Updates.MaxConcurrentPrepares, std::memory_order_release);
        Slots.swap(other.Slots);
        Catalogs.swap(other.Catalogs);
        Owner._dataByRuntimeType.swap(other.Runtime);
        Owner._runtimeTypeByStableType.swap(other.Stable);
        LastErrors.swap(other.LastErrors);
        Observed.swap(other.Observed);
        Pending.swap(other.Pending);
        Retired.swap(other.Retired);
        ActiveArtifacts.swap(other.ActiveArtifacts);
        ActiveBudgets.swap(other.ActiveBudgets);
        DeferredBudgetReleases.swap(other.DeferredBudgetReleases);
        DeferredCandidateReleases.swap(other.DeferredCandidateReleases);
        ConfigurationError.swap(other.ConfigurationError);
        swap(PendingBytes, other.PendingBytes);
        swap(PendingPackageBytes, other.PendingPackageBytes);
        swap(PendingSerializedBytes, other.PendingSerializedBytes);
        swap(PendingObjectBytes, other.PendingObjectBytes);
        other.Services = std::atomic_exchange_explicit(&CurrentServices, other.Services, std::memory_order_acq_rel);
    }

auto ResourceManager::Implementation::PrepareConfigurationCandidate(ResourceManagerConfig& config,
        PreparedConfiguration& candidate,
        std::unique_lock<std::recursive_mutex>& pipelineLock,
        std::unique_lock<std::recursive_mutex>& resourceLock) -> Result<void> {
        auto& candidateSlots = candidate.Slots;
        auto& candidateCatalogs = candidate.Catalogs;
        auto& candidateRuntime = candidate.Runtime;
        auto& candidateStable = candidate.Stable;
        auto& candidateServices = candidate.Services;
        auto& activation = candidate.Activation;
        auto& candidateMaintenanceWorker = candidate.MaintenanceWorker;
        auto& candidateWatcher = candidate.Watcher;
        if (config.AssetRoot.empty() || config.CacheRoot.empty()) {
            return Result<void>::Failure(
                "resource.configure_roots_missing",
                "ResourceManager requires neutral AssetRoot and CacheRoot paths.");
        }
        const auto containsNul = [](const std::filesystem::path& path) noexcept {
            return path.native().find(std::filesystem::path::value_type{}) !=
                std::filesystem::path::string_type::npos;
        };
        if (containsNul(config.AssetRoot))
            return Result<void>::Failure("resource.asset_root_invalid", "AssetRoot cannot contain embedded NUL characters.");
        if (containsNul(config.CacheRoot))
            return Result<void>::Failure("resource.engine_root_invalid", "CacheRoot cannot contain embedded NUL characters.");
        for (const auto& importer : config.Importers)
            if (containsNul(importer.LibraryPath))
                return Result<void>::Failure("resource.importer_path_invalid", "Importer library paths cannot contain embedded NUL characters.");
        for (const auto& catalog : config.DataCatalogs)
            if (containsNul(catalog.LibraryPath))
                return Result<void>::Failure("resource.catalog_path_invalid", "Catalog library paths cannot contain embedded NUL characters.");
        if (config.Updates.MaxPendingBytes == 0 ||
            config.Updates.MaxPendingBytesPerSource == 0 ||
            config.Updates.MaxPendingBytesPerSource >
                config.Updates.MaxPendingBytes ||
            config.Updates.MaxPendingObjectBytes == 0 ||
            config.Updates.MaxPendingObjectBytesPerSource == 0 ||
            config.Updates.MaxPendingObjectBytesPerSource >
                config.Updates.MaxPendingObjectBytes ||
            config.Updates.MaxConcurrentPrepares == 0 ||
            config.Updates.MaxCacheMaintenanceOperations == 0 ||
            config.Updates.MaxCacheMaintenanceBytes == 0 ||
            (config.Updates.Watch &&
             config.Updates.PollMilliseconds == 0)) {
            return Result<void>::Failure(
                "resource.update_config_invalid",
                "Resource update budgets, concurrency and watch interval must be positive and internally consistent.");
        }

        std::error_code filesystemError;
        auto assetRoot = std::filesystem::weakly_canonical(
            std::filesystem::absolute(config.AssetRoot, filesystemError),filesystemError);
        if (filesystemError) {
            return Result<void>::Failure(
                "resource.asset_root_invalid",
                "AssetRoot could not be normalized: " + filesystemError.message());
        }
        filesystemError.clear();
        auto cacheRoot = std::filesystem::weakly_canonical(
            std::filesystem::absolute(config.CacheRoot, filesystemError),filesystemError);
        if (filesystemError) {
            return Result<void>::Failure(
                "resource.engine_root_invalid",
                "CacheRoot could not be normalized: " + filesystemError.message());
        }

        for (auto& manifest : config.Importers) {
            if (manifest.ModuleId.empty() || manifest.BuildId.empty() ||
                manifest.LibraryPath.empty() || manifest.Extensions.empty()) {
                return Result<void>::Failure(
                    "resource.importer_manifest_invalid",
                    "Every resource importer requires ModuleId, BuildId, library path and extensions.");
            }
            manifest.LibraryPath =
                std::filesystem::absolute(manifest.LibraryPath, filesystemError);
            if (filesystemError) {
                return Result<void>::Failure(
                    "resource.importer_path_invalid",
                    "A resource importer path could not be normalized: " +
                        filesystemError.message());
            }
            auto moduleSlot = std::make_shared<ModuleSlot>();
            moduleSlot->Manifest = manifest;
            for (auto extension : manifest.Extensions) {
                extension = NormalizeExtension(std::move(extension));
                if (extension.empty()) {
                    return Result<void>::Failure(
                        "resource.importer_extension_invalid",
                        "A resource importer extension must not be empty.");
                }
                if (candidateSlots.contains(extension)) {
                    return Result<void>::Failure(
                        "resource.importer_extension_duplicate",
                        "More than one resource importer claims extension " + extension + ".");
                }
                candidateSlots.emplace(extension, moduleSlot);
            }
        }

        for (auto& manifest : config.DataCatalogs) {
            if (manifest.CatalogId.empty() || manifest.BuildId.empty() ||
                manifest.LibraryPath.empty()) {
                return Result<void>::Failure(
                    "resource.catalog_manifest_invalid",
                    "Every Data Catalog requires CatalogId, BuildId and a library path.");
            }
            filesystemError.clear();
            manifest.LibraryPath =
                std::filesystem::absolute(manifest.LibraryPath, filesystemError)
                    .lexically_normal();
            if (filesystemError) {
                return Result<void>::Failure(
                    "resource.catalog_path_invalid",
                    "A Data Catalog path could not be normalized: " +
                        filesystemError.message());
            }
        }

        if (!Catalogs.empty() && !SameCatalogConfiguration(
                Config.DataCatalogs, config.DataCatalogs)) {
            return Result<void>::Failure(
                "resource.catalog_reconfiguration_unsupported",
                "Installed Data Catalogs remain fixed until ResourceManager destruction.");
        }

        // Resolve the complete configuration from catalog/local authority, not
        // from the last published mapping (which may select a module provider).
        {
            candidateCatalogs.reserve(config.DataCatalogs.size());
            std::unordered_set<std::string> catalogIds;
            for (const auto& manifest : config.DataCatalogs) {
                if (!catalogIds.insert(manifest.CatalogId).second) {
                    return Result<void>::Failure(
                        "resource.catalog_id_duplicate",
                        "More than one configured Data Catalog uses CatalogId " +
                            manifest.CatalogId + ".");
                }
                const auto loadOutsideLocks = [&] {
                    // The existing ConfigurationMutex/slot and Activity retain
                    // exclusive preparation and Host lifetime. Entry, rejected
                    // Context Release and library finalizers may call Host code.
                    resourceLock.unlock();
                    pipelineLock.unlock();
                    struct Relock final {
                        std::unique_lock<std::recursive_mutex>& Pipeline;
                        std::unique_lock<std::recursive_mutex>& Resources;
                        ~Relock() { Pipeline.lock(); Resources.lock(); }
                    } relock{pipelineLock, resourceLock};
                    return LoadCatalog(manifest);
                };
                auto loaded = Catalogs.empty() ? loadOutsideLocks() :
                    Result<std::shared_ptr<CatalogState>>::Success(Catalogs[candidateCatalogs.size()]);
                if (!loaded) {
                    return Result<void>::Failure(loaded.GetError());
                }
                const auto state = loaded.Value();
                // Retain the library before validating individual entries:
                // an early invalid-entry return must not release its callback
                // context while the caller's Manager locks are held.
                candidateCatalogs.push_back(state);
                const auto& view = state->Interface;
                for (std::uint32_t index = 0; index < view.EntryCount; ++index) {
                    const auto& source = view.Entries[index];
                    if (source.StructSize < sizeof(source) || source.Reserved != 0 || source.Reserved2 != 0 ||
                        !resource_boundary::Text(source.RuntimeName) || !resource_boundary::Text(source.StableName) ||
                        source.RuntimeName.Size == 0 || source.StableName.Size == 0 ||
                        source.RuntimeType == 0 || source.NativeSize == 0 || source.NativeAlignment == 0 ||
                        source.NativeSize > static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()) ||
                        source.NativeAlignment > static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()) ||
                        (source.NativeAlignment & (source.NativeAlignment - 1)) != 0 ||
                        source.Encoding.StructSize < sizeof(source.Encoding) || source.Encoding.StableType == 0 ||
                        source.Encoding.SchemaVersion == 0 || source.Encoding.Portability > 1 ||
                        !resource_boundary::Array(source.Fields, source.FieldCount) ||
                        source.Decode == nullptr || source.Clone == nullptr || source.Encode == nullptr || source.Destroy == nullptr) {
                        return Result<void>::Failure("resource.catalog_entry_invalid",
                            "The C catalog contains incomplete metadata or native operations.");
                    }
                    for (std::uint32_t field = 0; field < source.FieldCount; ++field) {
                        if (!resource_boundary::Text(source.Fields[field].Name)) {
                            return Result<void>::Failure("resource.catalog_entry_invalid", "Invalid catalog field name range.");
                        }
                    }
                    const auto runtimeName = std::string(resource_boundary::View(source.RuntimeName));
                    const auto stableName = std::string(resource_boundary::View(source.StableName));
                    if (source.RuntimeType != MakeTypeId(runtimeName) || source.Encoding.StableType != MakeTypeId(stableName)) {
                        return Result<void>::Failure("resource.catalog_entry_invalid", "Catalog names and stable identities disagree.");
                    }
                    if (Catalogs.empty()) {
                        state->Codecs.push_back(std::make_unique<detail::ResourceCodec>(source));
                    }
                    const auto* data = state->Codecs[index].get();
                    if (candidateRuntime.contains(source.RuntimeType)) {
                        return Result<void>::Failure(
                            "resource.catalog_runtime_type_collision",
                            "Multiple Data Catalogs register runtime type " +
                                runtimeName + ".");
                    }
                    if (candidateStable.contains(source.Encoding.StableType)) {
                        return Result<void>::Failure(
                            "resource.catalog_stable_type_collision",
                            "Multiple Data Catalogs register stable TypeId " +
                                stableName + ".");
                    }
                    std::shared_ptr<void> nativeLifetime = state;
                    const auto local = Owner._localCodecs.find(source.Encoding.StableType);
                    if (local != Owner._localCodecs.end()) {
                        const auto& selected = local->second->Codec;
                        const auto schema = selected.Schema();
                        if (selected.Type() != data->Type() ||
                            selected.Size() != data->Size() ||
                            selected.Alignment() != data->Alignment() ||
                            schema.Version != source.Encoding.SchemaVersion ||
                            schema.LayoutHash != source.Encoding.SchemaLayoutHash ||
                            schema.Serialization.FormatVersion != source.Encoding.SerializationVersion ||
                            schema.Serialization.ContractHash != source.Encoding.SerializationHash ||
                            schema.Serialization.RuntimeLayoutHash != source.Encoding.ProducerLayoutHash ||
                            static_cast<std::uint32_t>(schema.Serialization.Portability) != source.Encoding.Portability) {
                            return Result<void>::Failure("resource.native_codec_incompatible",
                                "The preselected native owner does not support this catalog representation.");
                        }
                        data = &selected;
                        nativeLifetime = local->second;
                    }
                    candidateRuntime.emplace(
                        source.RuntimeType,
                        std::make_shared<ResourceManager::DataCatalogEntry>(
                    ResourceManager::DataCatalogEntry{
                            source.RuntimeType,
                            runtimeName,
                            source.NativeSize,
                            source.NativeAlignment,
                            stableName,
                            source.Encoding.StableType,
                            manifest.CatalogId,
                            manifest.BuildId,
                            data->Schema().LayoutHash,
                            data->Schema().Serialization,
                            data,
                            std::move(nativeLifetime),
                        }));
                    candidateStable.emplace(
                        source.Encoding.StableType, source.RuntimeType);
                }
            }
        }

        std::unordered_set<TypeId> representationTypes;
        for (const auto& selection : config.Representations) {
            const auto stable = candidateStable.find(selection.StableType);
            if (selection.StableType == 0 || selection.Representation == 0 || selection.Recipe == 0 ||
                selection.CatalogId.empty() || !representationTypes.insert(selection.StableType).second ||
                stable == candidateStable.end() ||
                candidateRuntime.at(stable->second)->CatalogId != selection.CatalogId) {
                return Result<void>::Failure("resource.representation_selection_invalid",
                    "A resource domain must select one available codec and stable representation/recipe per type.");
            }
            if (selection.ProviderModuleId.empty() != (selection.CodecId == 0))
                return Result<void>::Failure("resource.codec_selection_invalid", "Module and codec must be selected together.");
            if (!selection.ProviderModuleId.empty()) {
                std::shared_ptr<ResourceManager::ModuleCodecState> provider;
                for (const auto& entry : Owner._moduleCodecs) {
                    if (entry->ModuleId != selection.ProviderModuleId || entry->CodecId != selection.CodecId) continue;
                    if (provider) return Result<void>::Failure("resource.codec_selection_ambiguous", "More than one generation matches the provider selection.");
                    provider = entry;
                }
                if (!provider || provider->Codec->Type() != selection.StableType ||
                    provider->Representation != selection.Representation || provider->Recipe != selection.Recipe)
                    return Result<void>::Failure("resource.codec_selection_unavailable", "The selected provider/representation/recipe is unavailable.");
                const auto original = candidateRuntime.at(stable->second);
                const auto oldSchema = original->Interface->Schema();
                const auto schema = provider->Codec->Schema();
                if (schema.Version != oldSchema.Version || schema.LayoutHash != oldSchema.LayoutHash ||
                    schema.Serialization.FormatVersion != oldSchema.Serialization.FormatVersion ||
                    schema.Serialization.ContractHash != oldSchema.Serialization.ContractHash ||
                    schema.Serialization.Portability != oldSchema.Serialization.Portability ||
                    schema.Serialization.RuntimeLayoutHash != oldSchema.Serialization.RuntimeLayoutHash)
                    return Result<void>::Failure("resource.native_codec_incompatible", "The selected native provider does not support the catalog encoding.");
                if (provider->Runtime.Key != stable->second && candidateRuntime.contains(provider->Runtime.Key))
                    return Result<void>::Failure("resource.codec_runtime_collision", "The native provider runtime type is already selected for another resource.");
                auto selected = std::make_shared<ResourceManager::DataCatalogEntry>(*original);
                selected->RuntimeType = provider->Runtime.Key;
                selected->CompilerTypeName = provider->RuntimeName;
                selected->Size = provider->Runtime.Size;
                selected->Alignment = provider->Runtime.Alignment;
                selected->Interface = provider->Codec.get();
                selected->CatalogLease = provider;
                candidateRuntime.erase(stable->second);
                candidateRuntime.emplace(provider->Runtime.Key, std::move(selected));
                stable->second = provider->Runtime.Key;
            }
        }
        config.AssetRoot = assetRoot.lexically_normal();
        config.CacheRoot = cacheRoot.lexically_normal();
        for (auto& [name, folder] : config.SharedAssetFolders) {
            const auto alias = std::filesystem::path(name);
            if (name.empty() || name.front() == '.' || containsNul(alias) ||
                alias.has_root_path() || alias.has_parent_path() || containsNul(folder))
                return Result<void>::Failure("resource.shared_asset_folder_invalid",
                    "A shared asset folder requires a path-safe alias and an existing directory.");
            std::error_code sharedError;
            auto canonical = std::filesystem::canonical(folder, sharedError);
            if (sharedError || !std::filesystem::is_directory(canonical, sharedError) || sharedError ||
                canonical == config.AssetRoot || canonical == config.CacheRoot)
                return Result<void>::Failure("resource.shared_asset_folder_invalid",
                    "The Hub asset folder is unavailable or overlaps a project root.");
            folder = std::move(canonical);
        }

        if (InjectResourceConfigurationFailure("maintenance-ring")) {
            return Result<void>::Failure(
                "resource.maintenance_allocation_failed",
                "ResourceManager could not allocate the candidate cache maintenance queue.");
        }
        try {
            candidateServices = std::allocate_shared<ServiceState>(
                detail::ResourceMetadataAllocator<ServiceState>(Owner._metadataMemory),
                Owner._metadataMemory);
            candidateServices->MaintenanceRing.assign(
                config.Updates.MaxCacheMaintenanceOperations,
                CacheMaintenanceOperation{});
            candidateServices->MaxMaintenanceBytes = config.Updates.MaxCacheMaintenanceBytes;
            candidateServices->MaxMaintenanceRetries = config.Updates.MaxCacheMaintenanceRetries;
            candidateServices->PollMilliseconds = config.Updates.PollMilliseconds;
        } catch (...) {
            return Result<void>::Failure(
                "resource.maintenance_allocation_failed",
                "ResourceManager could not allocate the candidate cache maintenance queue.");
        }

        if (InjectResourceConfigurationFailure("maintenance-thread")) {
            return Result<void>::Failure(
                "resource.maintenance_start_failed",
                "ResourceManager could not start the candidate cache maintenance service.");
        }
        try {
            activation = std::allocate_shared<ServiceActivation>(
                detail::ResourceMetadataAllocator<ServiceActivation>(Owner._metadataMemory));
            candidateServices->Activation = activation;
            Activity serviceLifetime(*this);
            if (!serviceLifetime) return Result<void>::Failure("resource.host_closed", "Resource service admission is closed.");
            candidateServices->MaintenanceReturned.store(false, std::memory_order_relaxed);
            candidateMaintenanceWorker = std::jthread(
                [this, activation, candidateServices, lifetime = std::move(serviceLifetime)](std::stop_token stop) mutable {
                    const bool activated = WaitForServiceActivation(activation, stop);
                    PumpServiceLoadRetirement(candidateServices);
                    bool retiring = false;
                    {
                        std::lock_guard lock(candidateServices->MaintenanceMutex);
                        retiring = candidateServices->Retirement != nullptr;
                    }
                    if (activated || retiring) {
                        bool startup = false;
                        { std::lock_guard lock(candidateServices->MaintenanceMutex); startup = candidateServices->StartupRequested; }
                        if (startup) {
                            CleanupOrphanCandidates(candidateServices);
                            candidateServices->StartupComplete.store(true, std::memory_order_release);
                            std::lock_guard lock(activation->Mutex);
                            activation->Wake.notify_all();
                        }
                        MaintainCache(stop, candidateServices);
                    }
                    CompleteServiceRetirement(candidateServices);
                    lifetime.Finish();
                    // No Owner access after the operation's Activity exited.
                    candidateServices->MaintenanceReturned.store(true, std::memory_order_release);
                });
        } catch (...) {
            return Result<void>::Failure(
                "resource.maintenance_start_failed",
                "ResourceManager could not start the candidate cache maintenance service.");
        }
        if (config.Updates.Watch) {
            if (InjectResourceConfigurationFailure("watcher-thread")) {
                return Result<void>::Failure(
                    "resource.watcher_start_failed",
                    "ResourceManager could not start the candidate source watcher.");
            }
            try {
                Activity serviceLifetime(*this);
                if (!serviceLifetime) return Result<void>::Failure("resource.host_closed", "Resource service admission is closed.");
                candidateServices->WatcherReturned.store(false, std::memory_order_relaxed);
                candidateWatcher = std::jthread(
                    [this, activation, candidateServices, lifetime = std::move(serviceLifetime)](std::stop_token stop) mutable {
                        if (WaitForServiceActivation(activation, stop)) {
                            std::unique_lock lock(activation->Mutex);
                            activation->Wake.wait(lock, stop, [&] { return candidateServices->StartupComplete.load(std::memory_order_acquire); });
                            lock.unlock();
                            if (!stop.stop_requested()) RunWatcher(stop, candidateServices);
                        }
                        lifetime.Finish();
                        candidateServices->WatcherReturned.store(true, std::memory_order_release);
                    });
            } catch (...) {
                return Result<void>::Failure(
                    "resource.watcher_start_failed",
                    "ResourceManager could not start the candidate source watcher.");
            }
        }

        return Result<void>::Success();
    }
} // namespace tye
