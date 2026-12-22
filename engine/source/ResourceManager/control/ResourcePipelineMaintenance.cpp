#include "ResourcePipelinePrivate.hpp"

namespace tye {
auto ResourceManager::Implementation::RequestRefresh() noexcept -> void {
        const auto Services = std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire);
        Services->RefreshRequested.store(true, std::memory_order_release);
        Services->WatchWake.notify_all();
    }

auto ResourceManager::Implementation::WaitForServiceActivation(
        const std::shared_ptr<ServiceActivation>& activation,
        std::stop_token stop) noexcept -> bool {
        try {
            std::unique_lock lock(activation->Mutex);
            activation->Wake.wait(
                lock, stop, [&activation] { return activation->Active; });
            return activation->Active && !stop.stop_requested();
        } catch (...) {
            return false;
        }
    }

auto ResourceManager::Implementation::ActivateServices(
        const std::shared_ptr<ServiceActivation>& activation) noexcept -> void {
        try {
            std::lock_guard lock(activation->Mutex);
            activation->Active = true;
            activation->Wake.notify_all();
        } catch (...) {
        }
    }

auto ResourceManager::Implementation::RunWatcher(std::stop_token stop, const std::shared_ptr<ServiceState>& Services) noexcept -> void {
        try {
            std::unique_lock lock(Services->WatchMutex);
            while (!stop.stop_requested() && !Lifecycle.IsCancellationRequested()) {
                bool forceContentCheck = false;
                Services->WatchWake.wait_for(
                    lock,
                    stop,
                    std::chrono::milliseconds(
                        Services->PollMilliseconds),
                    [this, &Services, &forceContentCheck] {
                        return Lifecycle.IsCancellationRequested() || Services->WatchPauseRequested ||
                               (forceContentCheck = Services->RefreshRequested.exchange(
                                   false, std::memory_order_acq_rel));
                    });
                if (stop.stop_requested() || Lifecycle.IsCancellationRequested()) break;
                if (Services->WatchPauseRequested) {
                    Services->WatchPaused = true;
                    Services->WatchWake.notify_all();
                    Services->WatchWake.wait(
                        lock,
                        stop,
                        [this, &Services] { return Lifecycle.IsCancellationRequested() || !Services->WatchPauseRequested; });
                    Services->WatchPaused = false;
                    Services->WatchWake.notify_all();
                    continue;
                }
                lock.unlock();
                bool deferred = false;
                bool preparationAttempted = false;
                try {
                    auto admitted = Owner.BeginConfigurationOperation();
                    if (admitted) {
                        preparationAttempted = true;
                        static_cast<void>(PrepareUpdates(forceContentCheck));
                    }
                    else {
                        Services->RefreshRequested.store(true, std::memory_order_release);
                        deferred = true;
                    }
                } catch (...) {
                }
                if (preparationAttempted)
                    if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                        hook(resource_manager_test::PipelineLifecyclePhase::WatcherPreparationReturned);
                lock.lock();
                if (deferred) Services->WatchWake.wait_for(lock, stop,
                    std::chrono::milliseconds(Services->PollMilliseconds), [this, &Services] {
                        return Lifecycle.IsCancellationRequested() || Services->WatchPauseRequested;
                    });
            }
        } catch (...) {
        }
        try {
            std::lock_guard lock(Services->WatchMutex);
            Services->WatchPaused = false;
            Services->WatcherExited = true;
            Services->WatchWake.notify_all();
        } catch (...) {
        }
    }

auto ResourceManager::Implementation::PauseWatcher(std::chrono::steady_clock::time_point deadline) noexcept -> bool {
        const auto Services = std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire);
        if (!Services->Watcher.joinable()) return true;
        try {
            std::unique_lock lock(Services->WatchMutex, std::try_to_lock);
            if (!lock.owns_lock()) return false;
            Services->WatchPauseRequested = true;
            Services->WatchWake.notify_all();
            return Services->WatchWake.wait_until(lock, deadline, [&Services] {
                return Services->WatchPaused || Services->WatcherExited || !Services->Watcher.joinable();
            });
        } catch (...) {
            return false;
        }
    }

auto ResourceManager::Implementation::ResumeWatcher() noexcept -> void {
        const auto Services = std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire);
        try {
            std::lock_guard lock(Services->WatchMutex);
            Services->WatchPauseRequested = false;
            Services->WatchWake.notify_all();
        } catch (...) {
        }
    }

auto ResourceManager::Implementation::StopWatcher() noexcept -> void {
        const auto Services = std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire);
        if (!Services->Watcher.joinable()) return;
        Services->Watcher.request_stop();
        ResumeWatcher();
        Services->WatchWake.notify_all();
        Services->Watcher.join();
        Services->WatchPaused = false;
        Services->WatcherExited = true;
    }

auto ResourceManager::Implementation::EnqueueMaintenance(CacheMaintenanceOperation& operation,
        std::shared_ptr<ServiceState> Services) noexcept -> bool {
        if (!Services) Services = std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire);
        if (!Services) return false; // Abort has detached the candidate bundle.
        try {
            std::unique_lock lock(Services->MaintenanceMutex, std::try_to_lock);
            if (!lock.owns_lock()) {
                return false;
            }
            if (Lifecycle.IsCancellationRequested() || Services->MaintenanceStopping ||
                Services->MaintenanceRing.empty() ||
                Services->MaintenanceCount >= Services->MaintenanceRing.size() ||
                operation.Bytes >
                    Services->MaxMaintenanceBytes -
                        std::min(
                            Services->MaintenanceBytes,
                            Services->MaxMaintenanceBytes)) {
                return false;
            }
            Services->MaintenanceBytes += operation.Bytes;
            Services->MaintenanceRing[Services->MaintenanceTail] = std::move(operation);
            Services->MaintenanceTail = (Services->MaintenanceTail + 1) % Services->MaintenanceRing.size();
            ++Services->MaintenanceCount;
            Services->MaintenanceWake.notify_one();
            return true;
        } catch (...) {
            return false;
        }
    }

auto ResourceManager::Implementation::PauseMaintenance(const std::shared_ptr<ServiceState>& services,
        std::chrono::steady_clock::time_point deadline) noexcept -> bool {
        try {
            std::unique_lock lock(services->MaintenanceMutex, std::try_to_lock);
            if (!lock.owns_lock()) return false;
            if (!services->MaintenanceWorker.joinable() || services->MaintenanceReturned.load(std::memory_order_acquire))
                return true;
            services->MaintenancePauseRequested = true;
            services->MaintenanceWake.notify_all();
            return services->MaintenanceWake.wait_until(lock, deadline, [&] {
                return services->MaintenancePaused || services->MaintenanceReturned.load(std::memory_order_acquire);
            });
        } catch (...) { return false; }
    }

auto ResourceManager::Implementation::ServicesReturned(const std::shared_ptr<ServiceState>& services) noexcept -> bool {
        return !services ||
            ((!services->Watcher.joinable() || services->WatcherReturned.load(std::memory_order_acquire)) &&
             (!services->MaintenanceWorker.joinable() || services->MaintenanceReturned.load(std::memory_order_acquire)));
    }

auto ResourceManager::Implementation::JoinReturnedServices(const std::shared_ptr<ServiceState>& services) -> void {
        if (!services) return;
        if (services->Watcher.joinable()) services->Watcher.join();
        if (services->MaintenanceWorker.joinable()) services->MaintenanceWorker.join();
    }

auto ResourceManager::Implementation::RetireServices(const std::shared_ptr<ServiceState>& services,
        PreparedConfiguration& storage) noexcept -> void {
        if (!services || !services->MaintenanceWorker.joinable()) return;
        {
            std::lock_guard lock(services->MaintenanceMutex);
            services->Retirement = &storage;
            services->RetirementControlled = true;
            services->MaintenanceStopping = true;
        }
        services->MaintenanceWorker.request_stop();
        services->Watcher.request_stop();
        { std::lock_guard lock(services->MaintenanceMutex); services->MaintenanceWake.notify_all(); }
        { std::lock_guard lock(services->WatchMutex); services->WatchWake.notify_all(); }
    }

auto ResourceManager::Implementation::ResumeMaintenance(const std::shared_ptr<ServiceState>& services) noexcept -> void {
        try {
            std::lock_guard lock(services->MaintenanceMutex);
            services->MaintenancePauseRequested = false;
            services->MaintenanceWake.notify_all();
        } catch (...) {}
    }

auto ResourceManager::Implementation::IsCandidateCacheName(std::string_view name) noexcept -> bool {
        constexpr std::string_view marker = ".tyeasset.candidate.";
        const auto markerPosition = name.rfind(marker);
        if (markerPosition == std::string_view::npos) return false;
        const auto generation = name.substr(
            markerPosition + marker.size());
        if (generation.empty()) return false;
        return std::all_of(
            generation.begin(), generation.end(), [](char value) noexcept {
                return value >= '0' && value <= '9';
            });
    }

void ResourceManager::Implementation::CleanupUninstalledCandidateFile(
        const std::filesystem::path& path) noexcept {
        // The original uninstalled candidate retains this exact path until
        // release outside PipelineMutex/EpochBoundary. Queue backpressure is
        // not permission to drop it; no second cleanup queue is needed.
        try {
            std::error_code error;
            if (CanonicalCacheFile(path, error) && (RemoveCandidate(path, error) || !error)) return;
        } catch (...) {}
        CandidateCleanupFailures.fetch_add(1, std::memory_order_relaxed);
        CandidateCleanupError.store(MakeTypeId("resource.candidate_cleanup_failed"), std::memory_order_relaxed);
        Events.EmitKernel([&] {
            return Event::Create(Severity::RecoverableError, DiagnosticPhase::Retire,
                KernelDiagnosticProducer(MakeTypeId("tye.resource.pipeline")),
                "resource.candidate_cleanup_failed",
                "An uninstalled candidate file could not be removed; the original startup/configuration cleanup will retry it.", {});
        });
    }

auto ResourceManager::Implementation::CleanupOrphanCandidates(const std::shared_ptr<ServiceState>& services) noexcept -> void {
        const auto recordFailure = [this]() noexcept {
            CandidateCleanupFailures.fetch_add(
                1, std::memory_order_relaxed);
            CandidateCleanupError.store(
                MakeTypeId("resource.candidate_cleanup_failed"),
                std::memory_order_relaxed);
            Events.EmitKernel([&] {
                return Event::Create(
                    Severity::RecoverableError,
                    DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.resource.pipeline")),
                    "resource.candidate_cleanup_failed",
                    "Resource cache candidate cleanup failed; the uncertain file was retained for a later retry.",
                    {});
            });
        };
        try {
            std::filesystem::path root;
            std::uint64_t generation = 0;
            {
                std::lock_guard lock(PipelineMutex);
                if (std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire) != services) return;
                root = Config.CacheRoot;
                generation = ConfigurationGeneration;
            }
            if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                hook(resource_manager_test::PipelineLifecyclePhase::CandidateCleanupStarted);
            std::error_code error;
            if (root.empty()) return;
            if (!std::filesystem::is_directory(root, error)) {
                // A fresh project or cleared cache has no candidates to clean.
                // libc++ reports ENOENT through this overload for that case.
                if (error && error != std::errc::no_such_file_or_directory)
                    recordFailure();
                return;
            }
            auto iterator = MakeCandidateIterator(
                root,
                std::filesystem::directory_options::skip_permission_denied,
                error);
            const std::filesystem::recursive_directory_iterator end;
            for (; iterator != end; iterator.increment(error)) {
                if (error) {
                    recordFailure();
                    return;
                }
                const auto name = CandidateCacheName(iterator->path());
                if (!IsCandidateCacheName(name)) continue;
                const auto path = iterator->path().lexically_normal();
                if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                    hook(resource_manager_test::PipelineLifecyclePhase::CandidateCleanupEnumerated);
                // Enumeration is only a hint. A same-authority Committed
                // load can write this path and install its Pending meanwhile.
                // StorePreparedCandidate holds PipelineMutex continuously
                // from the file write through Pending insertion; keep that
                // same lock from the live-owner check through unlink.
                std::unique_lock pipelineLock(PipelineMutex);
                if (generation != ConfigurationGeneration ||
                    std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire) != services) return;
                const auto owns = [&](const auto& candidate) {
                    return candidate && (candidate->CandidateCachePath == path ||
                        (candidate->Maintenance && candidate->Maintenance->Kind == CacheMaintenanceKind::Promote &&
                         candidate->Maintenance->Source == path));
                };
                const auto mapOwns = [&](const auto& candidates) {
                    return std::any_of(candidates.begin(), candidates.end(),
                        [&](const auto& entry) { return owns(entry.second); });
                };
                if (mapOwns(Pending) || mapOwns(Retired) ||
                    std::any_of(DeferredCandidateReleases.begin(), DeferredCandidateReleases.end(), owns)) continue;
                // Honor queued ownership as well as retained candidates.
                // Startup runs on this service's sole
                // maintenance worker before MaintainCache, so it cannot have
                // a popped/in-flight Promote here. The original service has
                // returned and been joined before startup is activated; its
                // retained bundle is already disposed. No second owner table
                // or cross-service snapshot is needed at this entry point.
                bool queued = false;
                {
                    std::lock_guard maintenanceLock(services->MaintenanceMutex);
                    for (std::size_t i = 0; i < services->MaintenanceCount; ++i) {
                        const auto& operation = services->MaintenanceRing[
                            (services->MaintenanceHead + i) % services->MaintenanceRing.size()];
                        if (operation.Kind == CacheMaintenanceKind::Promote && operation.Source == path) {
                            queued = true;
                            break;
                        }
                    }
                }
                if (queued) continue;
                // New Promote admission takes PipelineMutex at Epoch commit;
                // this worker cannot concurrently retry/pop during startup.
                // PipelineMutex therefore protects ownership through unlink.
                // Do not hold the service control mutex over I/O or diagnostics:
                // Commit and Host shutdown need it to return pending/blocker.
                if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                    hook(resource_manager_test::PipelineLifecyclePhase::CandidateCleanupBeforeFileOperation);
                std::error_code removeError;
                if (!CanonicalCacheFile(path,removeError)) {
                    recordFailure();
                    return;
                }
                const auto regular = iterator->is_regular_file(removeError);
                if (removeError) {
                    recordFailure();
                    return;
                }
                if (regular &&
                    !RemoveCandidate(path, removeError) &&
                    removeError) {
                    recordFailure();
                    return;
                }
            }
            if (error) recordFailure();
        } catch (...) {
            // This is best-effort startup/configuration hygiene. A failed
            // scan leaves every uncertain file untouched and is retried by
            // the next configuration/startup pass.
            recordFailure();
        }
    }

auto ResourceManager::Implementation::PerformCacheMaintenance(CacheMaintenanceOperation& operation, std::error_code& error) -> bool {
        std::unique_lock pipelineLock(PipelineMutex, std::defer_lock);
        if (operation.SourceGeneration != 0) {
            // A retry may follow a newer publication or a direct cache write.
            // Use the existing observation authority, including deletion
            // tombstones, and keep its lock through the actual file mutation.
            pipelineLock.lock();
            const auto observed = Observed.find(operation.SourceKey);
            if (operation.ConfigurationGeneration != ConfigurationGeneration ||
                observed == Observed.end() ||
                observed->second.Generation != operation.SourceGeneration) {
                if (operation.Kind == CacheMaintenanceKind::Remove) return true;
                // The stale Promote still owns its unique candidate. Retire
                // that file without ever touching the newer published target.
                operation.Kind = CacheMaintenanceKind::Remove;
                operation.Destination.swap(operation.Source);
                operation.Source.clear();
                operation.SourceKey.clear();
                operation.SourceGeneration = 0;
                operation.ConfigurationGeneration = 0;
            }
        }
        if (operation.Kind == CacheMaintenanceKind::Promote) {
            if (!CanonicalCacheFile(operation.Source,error) || !CanonicalCacheFile(operation.Destination,error)) return false;
            return !operation.Source.empty() && !operation.Destination.empty() &&
                service::ReplaceFileAtomically(operation.Source, operation.Destination, error);
        }
        if (!CanonicalCacheFile(operation.Destination,error)) return false;
        const bool exists = std::filesystem::exists(operation.Destination, error);
        return !error && (!exists || std::filesystem::remove(operation.Destination, error)) && !error;
    }

auto ResourceManager::Implementation::PumpServiceLoadRetirement(const std::shared_ptr<ServiceState>& services) noexcept -> void {
        std::uint64_t generation = 0;
        { std::lock_guard lock(services->MaintenanceMutex); generation = services->ReleaseGeneration; }
        if (!generation) return;
        for (;;) {
            try { Owner.PumpScopedLoads(); } catch (...) {}
            std::unique_lock lock(LoadMutex);
            const bool pending = std::any_of(ScopedLoads.begin(), ScopedLoads.end(), [&](const auto& entry) {
                return entry->Key.DomainGeneration == generation;
            });
            if (!pending) break;
            LoadWake.wait_for(lock, std::chrono::milliseconds(1));
        }
        std::unique_lock lock(services->MaintenanceMutex);
        services->ReleasePumpComplete = true;
        services->MaintenanceWake.notify_all();
        // The same retained worker awaits the caller's layout/detach step.
        // It cannot exit while its configuration still requires callbacks.
        services->MaintenanceWake.wait(lock, [&] { return services->Retirement != nullptr; });
    }

auto ResourceManager::Implementation::CompleteServiceRetirement(const std::shared_ptr<ServiceState>& services) noexcept -> void {
        PreparedConfiguration* retired = nullptr;
        {
            std::lock_guard lock(services->MaintenanceMutex);
            retired = services->Retirement;
        }
        if (!retired) return;
        // This runs on the original maintenance worker, inside its retained
        // Host Activity. No TryCommit/TryAbort caller performs these file or
        // module callbacks, and no new retirement queue/thread is introduced.
        const auto cleanCandidate = [&](auto& pending) noexcept {
            ReleaseUninstalledCandidate(pending);
        };
        for (auto& [key, pending] : retired->Pending) { static_cast<void>(key); cleanCandidate(pending); }
        for (auto& [key, pending] : retired->Retired) { static_cast<void>(key); cleanCandidate(pending); }
        for (auto& pending : retired->DeferredCandidateReleases) cleanCandidate(pending);
        for (auto& [key, slot] : retired->Slots) {
            static_cast<void>(key);
            static_cast<void>(Unload(*slot, nullptr));
        }
        *retired = PreparedConfiguration{};
        {
            std::lock_guard lock(services->MaintenanceMutex);
            services->Retirement = nullptr;
        }
    }

auto ResourceManager::Implementation::StopMaintenance() noexcept -> void {
        const auto Services = std::atomic_load_explicit(&CurrentServices, std::memory_order_acquire);
        if (!Services->MaintenanceWorker.joinable()) return;
        {
            std::lock_guard lock(Services->MaintenanceMutex);
            Services->MaintenanceStopping = true;
        }
        Services->MaintenanceWake.notify_all();
        Services->MaintenanceWorker.request_stop();
        Services->MaintenanceWorker.join();
    }

auto ResourceManager::Implementation::MaintainCache(std::stop_token stop, const std::shared_ptr<ServiceState>& Services) noexcept -> void {
        // Dormant candidates entering retirement never began normal service.
        if (!stop.stop_requested())
            if (const auto hook = PipelineServiceHookForTesting.load(std::memory_order_acquire)) hook();
        for (;;) {
            CacheMaintenanceOperation operation;
            {
                std::unique_lock lock(Services->MaintenanceMutex);
                Services->MaintenanceWake.wait(lock, [this, &stop, &Services] {
                    return (Lifecycle.IsCancellationRequested() && !Services->RetirementControlled) || stop.stop_requested() || Services->MaintenanceCount != 0 ||
                           Services->MaintenanceStopping || Services->MaintenancePauseRequested;
                });
                if (Lifecycle.IsCancellationRequested() && !Services->RetirementControlled) return;
                // Acknowledgement is only at the operation boundary. In-flight
                // file I/O and a popped retry never masquerade as a paused ring.
                if (Services->MaintenancePauseRequested && !stop.stop_requested() && !Services->MaintenanceStopping) {
                    Services->MaintenancePaused = true;
                    Services->MaintenanceWake.notify_all();
                    Services->MaintenanceWake.wait(lock, [this, &stop, &Services] {
                        return !Services->MaintenancePauseRequested || stop.stop_requested() ||
                            Services->MaintenanceStopping || (Lifecycle.IsCancellationRequested() && !Services->RetirementControlled);
                    });
                    Services->MaintenancePaused = false;
                    Services->MaintenanceWake.notify_all();
                    continue;
                }
                if (Services->MaintenanceCount == 0 &&
                    (stop.stop_requested() || Services->MaintenanceStopping)) {
                    return;
                }
                operation = std::move(Services->MaintenanceRing[Services->MaintenanceHead]);
                Services->MaintenanceRing[Services->MaintenanceHead] = CacheMaintenanceOperation{};
                Services->MaintenanceHead =
                    (Services->MaintenanceHead + 1) % Services->MaintenanceRing.size();
                --Services->MaintenanceCount;
                Services->MaintenanceBytes -= std::min(
                    Services->MaintenanceBytes, operation.Bytes);
            }

            std::error_code error;
            const bool retry = operation.Attempts != 0;
            const bool success = PerformCacheMaintenance(operation, error);
            if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                hook(resource_manager_test::PipelineLifecyclePhase::CacheMaintenanceFinished);
            if (retry)
                if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                    hook(resource_manager_test::PipelineLifecyclePhase::CacheMaintenanceRetryFinished);
            if (success) continue;

            if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                hook(resource_manager_test::PipelineLifecyclePhase::CacheMaintenanceFailed);

            if (operation.Attempts < Services->MaxMaintenanceRetries) {
                ++operation.Attempts;
                operation.ReadyAt = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(
                        25u * (1u << std::min<std::size_t>(
                            operation.Attempts, 6)));
                {
                    std::unique_lock lock(Services->MaintenanceMutex);
                    Services->MaintenanceWake.wait_until(
                        lock,
                        operation.ReadyAt,
                        [this, &stop, &Services] {
                            return Lifecycle.IsCancellationRequested() || stop.stop_requested() ||
                                   Services->MaintenanceStopping;
                        });
                    if (Lifecycle.IsCancellationRequested() || stop.stop_requested() || Services->MaintenanceStopping) {
                        continue;
                    }
                }
                if (!EnqueueMaintenance(operation, Services)) {
                    Events.EmitKernel([&] {
                        return Event::Create(
                            Severity::RecoverableError,
                            DiagnosticPhase::Runtime,
                            KernelDiagnosticProducer(
                                MakeTypeId("tye.resource.pipeline")),
                            "resource.cache_maintenance_dropped",
                            std::string{"Resource cache maintenance retry could not be queued; cache files may remain. "} +
                                (error ? error.message() : "The previous file operation failed without a system error."),
                            {});
                    });
                }
                continue;
            }
            Events.EmitKernel([&] {
                return Event::Create(
                    Severity::RecoverableError,
                    DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.resource.pipeline")),
                    "resource.cache_maintenance_failed",
                    error ? error.message()
                          : "Resource cache maintenance exceeded its retry budget.",
                    {});
            });
        }
    }
} // namespace tye
