#include "ResourcePipelinePrivate.hpp"

namespace tye {
auto ResourceManager::Implementation::CommitPreparedAtEpochBoundary() noexcept -> ResourceCommitReport {
        ResourceCommitReport report;
        const auto recordIssue = [&report](std::string_view code) noexcept {
            if (report.ErrorCode == 0) {
                report.ErrorCode = MakeTypeId(code);
            }
        };
        try {
            std::unique_lock pipelineLock(
                PipelineMutex, std::try_to_lock);
            if (!pipelineLock.owns_lock()) {
                // The pipeline may be mutating its map. Report an opaque busy
                // indication instead of reading the container without a lock.
                report.BusySources = 1;
                recordIssue("resource.pipeline_busy");
                return report;
            }
            for (auto iterator = Pending.begin(); iterator != Pending.end();) {
                auto& candidate = *iterator->second;
                PayloadLockBatchGuard payloadLocks(candidate.Payloads);
                if (Retired.contains(iterator->first)) {
                    ++report.BusySources;
                    recordIssue("resource.retirement_pending");
                    ++iterator;
                    continue;
                }
                const bool locked = payloadLocks.TryLockAll();
                if (!locked) {
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.BusySources;
                    recordIssue("resource.payload_busy");
                    ++iterator;
                    continue;
                }
                const bool dirty = std::any_of(
                    candidate.Payloads.begin(),
                    candidate.Payloads.end(),
                    [](const auto& payload) {
                        return payload.Payload->Dirty.load(
                            std::memory_order_acquire);
                    });
                if (dirty) {
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.DirtyConflicts;
                    recordIssue("resource.dirty_conflict");
                    ++iterator;
                    continue;
                }
                auto resourceLock = ::tye::detail::TryLockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
                if (!resourceLock.owns_lock()) {
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.BusySources;
                    recordIssue("resource.registry_busy");
                    ++iterator;
                    continue;
                }
                if (!Owner.ManagedMembershipGenerationHealthy()) {
                    resourceLock.unlock();
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.FailedSources;
                    recordIssue(
                        "resource.membership_generation_invariant_broken");
                    ++iterator;
                    continue;
                }
                const auto currentMembershipGeneration =
                    Owner.ManagedMembershipGeneration(
                        iterator->first);
                const bool membershipStale =
                    currentMembershipGeneration != candidate.MembershipGeneration;
                const bool reloadReserved = std::any_of(
                    candidate.Payloads.begin(),
                    candidate.Payloads.end(),
                    [&](const auto& payload) {
                        const auto* active = Owner._resources.Get(payload.Handle);
                        return active != nullptr &&
                               active->ReloadReservation != nullptr;
                    });
                if (reloadReserved) {
                    resourceLock.unlock();
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.BusySources;
                    recordIssue("resource.reload_publication_locked");
                    ++iterator;
                    continue;
                }
                const bool stale = membershipStale || std::any_of(
                    candidate.Payloads.begin(),
                    candidate.Payloads.end(),
                    [&](const auto& payload) {
                        const auto* active = Owner._resources.Get(payload.Handle);
                        return active == nullptr ||
                               active->Payload != payload.Payload ||
                               active->Payload->InstanceId != payload.Instance ||
                               active->Payload->SourceDetached.load(
                                   std::memory_order_acquire) ||
                               active->Payload->ContentRevision.load(
                                   std::memory_order_acquire) !=
                                   payload.ContentRevision;
                    });
                if (stale) {
                    candidate.CaptureInvalidated = true;
                    resourceLock.unlock();
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.RetryableSources;
                    recordIssue(
                        membershipStale
                            ? "resource.pending_handle_set_changed"
                            : "resource.pending_capture_stale");
                    ++iterator;
                    continue;
                }

                const auto activeArtifact = ActiveArtifacts.find(iterator->first);
                const auto activeBudget = ActiveBudgets.find(iterator->first);
                if (!candidate.RemoveSource &&
                    (activeArtifact == ActiveArtifacts.end() ||
                     activeBudget == ActiveBudgets.end())) {
                    resourceLock.unlock();
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.RetryableSources;
                    recordIssue("resource.active_artifact_slot_missing");
                    ++iterator;
                    continue;
                }

                const auto restoreLayoutInvalidations = [&]() noexcept {
                    for (auto& payload : candidate.Payloads) {
                        if (!payload.LayoutInvalidationClaimed ||
                            payload.LayoutProof == nullptr) {
                            continue;
                        }
                        payload.LayoutProof->FinishInvalidation(
                            payload.PreviousLayoutRevision);
                        payload.LayoutInvalidationClaimed = false;
                        payload.PreviousLayoutRevision = 0;
                        payload.LayoutProof.reset();
                    }
                };
                bool layoutBusy = false;
                for (auto& payload : candidate.Payloads) {
                    if (!payload.Remove) continue;
                    auto* resource = Owner._resources.Get(payload.Handle);
                    if (resource == nullptr || resource->LayoutProof == nullptr) {
                        layoutBusy = true;
                        break;
                    }
                    payload.LayoutProof = resource->LayoutProof;
                    payload.PreviousLayoutRevision =
                        payload.LayoutProof->Revision.load(
                            std::memory_order_acquire);
                    if (!payload.LayoutProof->TryBeginInvalidation()) {
                        payload.LayoutProof.reset();
                        payload.PreviousLayoutRevision = 0;
                        layoutBusy = true;
                        break;
                    }
                    payload.LayoutInvalidationClaimed = true;
                }
                if (layoutBusy) {
                    restoreLayoutInvalidations();
                    resourceLock.unlock();
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.BusySources;
                    recordIssue("resource.layout_publication_busy");
                    ++iterator;
                    continue;
                }

                // Stage the same owner node before handing maintenance to its
                // worker. Neither a blocked layout nor a failed node transfer
                // may enqueue a file operation for an unpublished candidate.
                auto published = iterator++;
                auto node = Pending.extract(published);
                auto retiredPosition = Retired.end();
                try {
                    auto transferred = Retired.insert(std::move(node));
                    if (!transferred.inserted) std::terminate();
                    retiredPosition = transferred.position;
                } catch (...) {
                    if (!node.empty()) {
                        try {
                            Pending.insert(std::move(node));
                        } catch (...) {
                            Owner._membershipGenerationInvariantBroken = true;
                        }
                    }
                    restoreLayoutInvalidations();
                    resourceLock.unlock();
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.FailedSources;
                    recordIssue("resource.pending_retired_transfer_failed");
                    continue;
                }
                if (candidate.Maintenance.has_value() &&
                    !EnqueueMaintenance(*candidate.Maintenance)) {
                    // Both maps use the same allocator and std::less<string>:
                    // returning this existing node needs no new storage.
                    Pending.insert(Retired.extract(retiredPosition));
                    restoreLayoutInvalidations();
                    resourceLock.unlock();
                    for (auto& payload : candidate.Payloads) {
                        payload.UnlockAfterPublication();
                    }
                    ++report.RetryableSources;
                    ++report.DeferredFileOperations;
                    recordIssue(
                        "resource.cache_maintenance_budget_exhausted");
                    continue;
                }
                // The accepted operation now owns the candidate file through
                // Promote/its stale cleanup. Retirement must not unlink it.
                if (candidate.Maintenance) candidate.CandidateCachePath.clear();
                candidate.Maintenance.reset();
                // Every fallible admission is complete. Only owned swaps and
                // pre-reserved retirement storage remain before publication.
                PendingBytes -= std::min(PendingBytes, candidate.Bytes);
                PendingPackageBytes -= std::min(
                    PendingPackageBytes, candidate.PackageBytes);
                PendingSerializedBytes -= std::min(
                    PendingSerializedBytes, candidate.SerializedPayloadBytes);
                PendingObjectBytes -= std::min(
                    PendingObjectBytes, candidate.ObjectBytes);
                for (auto& payload : candidate.Payloads) {
                    if (!payload.Remove) {
                        auto* resource = Owner._resources.Get(payload.Handle);
                        // Retain the whole old version in the retired candidate.
                        // No object, storage, budget or code lease is moved out
                        // from underneath readers retaining that version.
                        resource->Payload.swap(payload.Replacement);
                        continue;
                    }
                    Owner._managedByAddress.erase(payload.ManagedAddressKey);
                    auto retired = Owner._resources.Extract(payload.Handle);
                    if (retired.has_value()) {
                        candidate.RetiredResources.push_back(
                            std::move(*retired));
                    }
                    payload.LayoutProof->FinishInvalidation(0);
                    payload.LayoutInvalidationClaimed = false;
                    payload.PreviousLayoutRevision = 0;
                    payload.LayoutProof.reset();
                }
                if (candidate.RemoveSource) {
                    // Keep the slot until RetireCommitted() so this path is
                    // also allocation-free and old readers retain the old
                    // Artifact through the retired candidate.
                    if (activeArtifact != ActiveArtifacts.end()) {
                        activeArtifact->second.swap(candidate.Artifact);
                    }
                } else if (candidate.Artifact != nullptr) {
                    activeArtifact->second.swap(candidate.Artifact);
                }
                if (activeBudget != ActiveBudgets.end()) {
                    activeBudget->second.swap(candidate.Budget);
                    candidate.PublishedBudget = activeBudget->second;
                }
                if (candidate.RemoveSource) {
                    ++report.RemovedSources;
                } else {
                    ++report.CommittedSources;
                }
            }
        } catch (...) {
            ++report.FailedSources;
            recordIssue("resource.commit_exception");
        }
        return report;
    }

auto ResourceManager::Implementation::RetireCommitted() noexcept -> void {
        try {
            std::map<std::string, std::unique_ptr<PendingUpdate>> retired;
            PipelineExitRelease cleanup(nullptr, [this, &retired]() noexcept {
                for (auto& [key, candidate] : retired) { static_cast<void>(key); ReleaseUninstalledCandidate(candidate); }
            });
            {
                std::lock_guard lock(PipelineMutex);
                retired.swap(Retired);
            }
            for (auto& [key, candidate] : retired) {
                if (!candidate) continue;
                auto publishedBudget = std::move(candidate->PublishedBudget);
                const auto packageBytes = candidate->PackageBytes;
                if (candidate != nullptr && candidate->RemoveSource) {
                    std::lock_guard lock(PipelineMutex);
                    const auto active = ActiveArtifacts.find(key);
                    const auto observed = Observed.find(key);
                    if (active != ActiveArtifacts.end() &&
                        active->second == nullptr && observed != Observed.end() &&
                        !observed->second.Exists && observed->second.Generation == candidate->Generation &&
                        !Pending.contains(key)) {
                        ActiveArtifacts.erase(active);
                        ActiveBudgets.erase(key);
                    }
                }
                ReleaseUninstalledCandidate(candidate);
                // Candidate metadata/container cleanup has actually returned.
                // The published artifact keeps only its own package charge.
                if (publishedBudget != nullptr) {
                    try { static_cast<void>(publishedBudget->Resize(packageBytes)); }
                    catch (...) { /* Preserve the original token owner on a failed shrink. */ }
                }
            }
        } catch (...) {
        }
    }

auto ResourceManager::Implementation::MemorySnapshot() const noexcept -> ResourceMemorySnapshot {
        ResourceMemorySnapshot snapshot;
        snapshot.CandidateCleanupFailureCount =
            CandidateCleanupFailures.load(std::memory_order_relaxed);
        snapshot.CandidateCleanupLastError =
            CandidateCleanupError.load(std::memory_order_relaxed);
        const auto add = [](std::size_t& total, std::size_t value) noexcept {
            if (value > static_cast<std::size_t>(-1) - total) {
                total = static_cast<std::size_t>(-1);
                return;
            }
            total += value;
        };
        const auto addCapacity = [&add](
                                    std::size_t& total,
                                    std::size_t count,
                                    std::size_t elementSize) noexcept {
            if (elementSize != 0 &&
                count > std::numeric_limits<std::size_t>::max() / elementSize) {
                total = std::numeric_limits<std::size_t>::max();
                return;
            }
            add(total, count * elementSize);
        };
        const auto accountPackage = [&](
                                        const service::ResourcePackage& package,
                                        std::size_t& packageBytes,
                                        std::size_t& serializedBytes) noexcept {
            add(packageBytes, sizeof(service::ResourcePackage));
            add(
                packageBytes,
                package.SourcePath.capacity());
            add(
                packageBytes,
                package.ImporterModuleId.capacity());
            add(
                packageBytes,
                package.ImporterBuildId.capacity());
            add(
                packageBytes,
                package.ImporterVersion.capacity());
            addCapacity(
                packageBytes,
                package.Entries.capacity(),
                sizeof(service::ResourcePackageEntry));
            for (const auto& entry : package.Entries) {
                add(
                    packageBytes,
                    entry.Name.capacity());
                add(
                    packageBytes,
                    entry.CatalogId.capacity());
                add(
                    packageBytes,
                    entry.CatalogBuildId.capacity());
                add(
                    packageBytes,
                    entry.Payload.capacity());
                add(
                    serializedBytes,
                    entry.Payload.size());
            }
        };
        try {
            std::unique_lock resourceLock(Owner._resourceMutex, std::defer_lock);
            if (!::tye::detail::AcquireResourceMutex(resourceLock,
                ::tye::resource_manager_test::ResourceMutex::Registry, true)) {
                snapshot.ManagedComplete = false;
            } else {
                // A retained bundle is owned by its service while it retires;
                // these current-bundle counters must not claim to include it.
                if (Owner._configurationAuthority) snapshot.PreparedComplete = false;
                Owner._resources.ForEach(
                    [&](ResourceSlotHandle, const Resource& resource) {
                        if (resource.Payload == nullptr) return;
                        // The current record retains its payload through this
                        // scalar sample. No temporary O(N) owner array is needed;
                        // Storage() reads only the Host-copied codec metadata.
                        const auto& payload = resource.Payload;
                        std::shared_lock payloadLock(
                            payload->Mutex, std::try_to_lock);
                        if (!payloadLock.owns_lock()) {
                            ++snapshot.BusyPayloads;
                            return;
                        }
                        add(
                            snapshot.ManagedObjectStorageBytes,
                            sizeof(detail::ManagedResourcePayload));
                        add(
                            snapshot.ManagedObjectStorageBytes,
                            payload->Address.capacity());
                        add(
                            snapshot.ManagedKeyStorageBytes,
                            // Address is retained in ManagedObjectStorageBytes for
                            // compatibility with the pre-breakdown counter; include
                            // it here as part of the complete managed-key view.
                            payload->Address.capacity());
                        add(
                            snapshot.ManagedKeyStorageBytes,
                            payload->SourceKey.capacity());
                        add(
                            snapshot.ManagedKeyStorageBytes,
                            payload->ManagedAddressKey.capacity());
                        add(
                            snapshot.ManagedObjectStorageBytes,
                            payload->Value.Storage().Size);
                    });
            }
            if (resourceLock.owns_lock()) resourceLock.unlock();

            std::unique_lock pipelineLock(PipelineMutex, std::defer_lock);
            if (!pipelineLock.try_lock()) {
                snapshot.PreparedComplete = false;
            } else {
                for (const auto& [key, pending] : Pending) {
                    static_cast<void>(key);
                    if (pending == nullptr) continue;
                    add(snapshot.PreparedPackageBytes, pending->PackageBytes);
                    add(
                        snapshot.PreparedSerializedBytes,
                        pending->SerializedPayloadBytes);
                    // Preparation already computed this complete accounting
                    // value, including path/key/container capacities. Reuse
                    // it instead of rebuilding a partial estimate here.
                    add(
                        snapshot.PreparedObjectStorageBytes,
                        pending->ObjectBytes);
                    // Do not touch the filesystem from a diagnostic snapshot.
                    // Candidate bytes are diagnostic estimates only; no file
                    // system access is performed from this snapshot path.
                    add(
                        snapshot.CacheCandidateBytes,
                        pending->SerializedPayloadBytes);
                }
                for (const auto& [key, pending] : Retired) {
                    if (pending == nullptr) continue;
                    const auto retiredAccounting =
                        resource_internal::CalculateRetiredObjectAccounting(
                            *pending);
                    add(
                        snapshot.RetiredObjectStorageBytes,
                        retiredAccounting.TotalBytes);
                    add(
                        snapshot.BusyPayloads,
                        retiredAccounting.BusyPayloads);
                    if (pending->Artifact != nullptr) {
                        add(
                            snapshot.RetiredArtifactPackageBytes,
                            key.capacity());
                        accountPackage(
                            *pending->Artifact,
                            snapshot.RetiredArtifactPackageBytes,
                            snapshot.RetiredArtifactSerializedBytes);
                    }
                }
                for (const auto& [key, artifact] : ActiveArtifacts) {
                    if (artifact == nullptr) continue;
                    add(snapshot.ActiveArtifactPackageBytes, key.capacity());
                    accountPackage(
                        *artifact,
                        snapshot.ActiveArtifactPackageBytes,
                        snapshot.ActiveArtifactSerializedBytes);
                }
            }
            if (pipelineLock.owns_lock()) pipelineLock.unlock();
            snapshot.CacheStagingBytes = snapshot.CacheCandidateBytes;
        } catch (...) {
            snapshot.ManagedComplete = false;
            snapshot.PreparedComplete = false;
        }
        return snapshot;
    }
} // namespace tye
