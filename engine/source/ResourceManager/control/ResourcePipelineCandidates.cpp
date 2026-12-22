#include "ResourcePipelinePrivate.hpp"

namespace tye {
auto ResourceManager::Implementation::StorePreparedCandidate(
        service::ResourcePackage package,
        const std::filesystem::path& relative,
        const service::ResourceDigest& hash,
        ResourcePrepareReport& report,
        std::unique_lock<std::recursive_mutex>* pipelineLock,
        const std::shared_ptr<BudgetReservation>& preparedBudget) -> Result<void> {
        auto generationReady = Owner.EnsureManagedMembershipGeneration(
            package.SourcePath);
        if (!generationReady) {
            return generationReady;
        }
        auto generation = Owner.RequireManagedMembershipGeneration(
            package.SourcePath);
        if (!generation) {
            return Result<void>::Failure(generation.GetError());
        }
        std::size_t serializedPayloadBytes = 0;
        std::size_t retainedPackageBytes = sizeof(service::ResourcePackage);
        const auto addBytes = [](std::size_t& total, std::size_t value) {
            if (value > static_cast<std::size_t>(-1) - total) {
                return false;
            }
            total += value;
            return true;
        };
        if (!addBytes(retainedPackageBytes, package.SourcePath.capacity()) ||
            !addBytes(retainedPackageBytes, package.ImporterModuleId.capacity()) ||
            !addBytes(retainedPackageBytes, package.ImporterBuildId.capacity()) ||
            !addBytes(retainedPackageBytes, package.ImporterVersion.capacity()) ||
            package.Entries.capacity() >
                static_cast<std::size_t>(-1) /
                    sizeof(service::ResourcePackageEntry) ||
            !addBytes(
                retainedPackageBytes,
                package.Entries.capacity() *
                    sizeof(service::ResourcePackageEntry))) {
            return Result<void>::Failure(
                "resource.pending_size_overflow",
                "A prepared resource package exceeds the addressable size.");
        }
        for (const auto& entry : package.Entries) {
            if (entry.Payload.size() >
                static_cast<std::size_t>(-1) - serializedPayloadBytes) {
                return Result<void>::Failure(
                    "resource.pending_size_overflow",
                    "A prepared resource package exceeds the addressable size.");
            }
            serializedPayloadBytes += entry.Payload.size();
            if (!addBytes(retainedPackageBytes, entry.Name.capacity()) ||
                !addBytes(retainedPackageBytes, entry.CatalogId.capacity()) ||
                !addBytes(retainedPackageBytes, entry.CatalogBuildId.capacity()) ||
                !addBytes(retainedPackageBytes, entry.Payload.capacity())) {
                return Result<void>::Failure(
                    "resource.pending_size_overflow",
                    "A prepared resource package exceeds the addressable size.");
            }
        }
        if (serializedPayloadBytes >
            static_cast<std::size_t>(-1) - PendingSerializedBytes) {
            return Result<void>::Failure(
                "resource.pending_size_overflow",
                "Serialized resource payload accounting overflowed.");
        }
        std::optional<PendingUpdate> candidateOwner(std::in_place);
        auto& candidate = *candidateOwner;
        std::unique_ptr<PendingUpdate> retained;
        std::shared_ptr<BudgetReservation> failedPayloadBudget;
        PipelineExitRelease release(pipelineLock, [&]() noexcept {
            ReleaseUninstalledCandidate(retained);
            ReleaseUninstalledCandidate(candidateOwner);
            failedPayloadBudget.reset();
        });
        auto payloads = PrepareManagedPayloads(package, pipelineLock);
        if (!payloads) {
            return Result<void>::Failure(payloads.GetError());
        }
        // Move immediately: all later validation/allocation failures are
        // covered by the same lock-external candidate owner above.
        candidate.Payloads = std::move(payloads.Value());
        const auto key = relative.generic_string();
        const auto observed = Observed.find(key);
        if (observed == Observed.end() || !observed->second.Exists ||
            observed->second.Hash != hash) {
            return Result<void>::Failure(
                "resource.prepare_superseded",
                "The source changed while its resource candidate was prepared.");
        }
        candidate.Generation = observed->second.Generation;
        candidate.Relative = relative;
        auto path=CachePath(relative);
        if (!path) return Result<void>::Failure(path.GetError());
        candidate.PublishedCachePath = std::move(path).Value();
        if (NextCandidateFileId == 0) {
            return Result<void>::Failure(
                "resource.candidate_file_id_exhausted",
                "Candidate file ownership identifiers cannot wrap.");
        }
        candidate.CandidateCachePath = candidate.PublishedCachePath;
        candidate.CandidateCachePath +=
            ".candidate." + std::to_string(TakeIdentity(NextCandidateFileId));
        candidate.MembershipGeneration = generation.Value();
        for (auto& payload : candidate.Payloads) {
            if (payload.Remove) continue;
            if (pipelineLock != nullptr) pipelineLock->unlock();
            auto replacement = ReserveManagedPayloadBudget(
                payload.Value,
                payload.Payload->Address,
                payload.Payload->SourceKey,
                payload.ManagedAddressKey,
                candidate.MembershipGeneration);
            std::shared_ptr<BudgetReservation> token;
            std::optional<Error> replacementFailure;
            if (!replacement) {
                replacementFailure = replacement.GetError();
            } else {
                token = std::move(replacement).Value();
            }
            if (!replacementFailure.has_value()) {
                if (payload.ContentRevision ==
                    std::numeric_limits<Revision>::max()) {
                    replacementFailure = Error{
                        "resource.revision_exhausted",
                        "The payload revision cannot advance for source publication."};
                } else {
                    try {
                        if (const auto hook = ReplacementVersionHookForTesting.load(std::memory_order_acquire)) hook();
                        payload.Replacement =
                            detail::ManagedResourcePayload::Create(
                                std::move(payload.Value),
                                payload.Payload->Address,
                                payload.Payload->SourceKey,
                                payload.Payload->ManagedAddressKey,
                                payload.Payload->CatalogLease,
                                token);
                        payload.Replacement->InstanceId = payload.Instance;
                        payload.Replacement->LoadLifetime = payload.Payload->LoadLifetime;
                        // Only source versions enter this preparation path.
                        // Origin is mutable during RuntimeOnly detach: never
                        // read it off-lock. Publication revalidates membership.
                        payload.Replacement->Origin = ResourceInstanceOrigin::Source;
                        payload.Replacement->ContentRevision.store(
                            payload.ContentRevision + 1,
                            std::memory_order_relaxed);
                    } catch (...) {
                        replacementFailure = Error{
                            "resource.payload_version_allocation_failed",
                            "ResourceManager could not prepare the complete replacement version."};
                    }
                }
            }
            if (!replacementFailure.has_value() && token != nullptr) {
                std::uint64_t actualBytes =
                    sizeof(detail::ManagedResourcePayload);
                const auto addActual = [&](std::size_t bytes) noexcept {
                    if (bytes >
                        std::numeric_limits<std::uint64_t>::max() -
                            actualBytes) {
                        return false;
                    }
                    actualBytes += static_cast<std::uint64_t>(bytes);
                    return true;
                };
                if (!addActual(payload.Replacement->Value.Storage().Size) ||
                    !addActual(payload.Replacement->Address.capacity()) ||
                    !addActual(payload.Replacement->SourceKey.capacity()) ||
                    !addActual(
                        payload.Replacement->ManagedAddressKey.capacity())) {
                    replacementFailure = Error{
                        "resource.budget_charge_overflow",
                        "Replacement payload storage exceeded the budget value range."};
                } else {
                    auto resized = token->Resize(actualBytes);
                    if (!resized) {
                        replacementFailure = resized.GetError();
                    }
                }
            }
            if (pipelineLock != nullptr) pipelineLock->lock();
            if (replacementFailure.has_value()) {
                failedPayloadBudget = std::move(token);
                return Result<void>::Failure(
                    replacementFailure->Code(),
                    replacementFailure->Message());
            }
            if (!DeferBudgetRelease(token)) {
                if (pipelineLock != nullptr) pipelineLock->unlock();
                token.reset();
                if (pipelineLock != nullptr) pipelineLock->lock();
                return Result<void>::Failure(
                    "resource.budget_release_queue_full",
                    "ResourceManager could not preserve replacement payload budget ownership.");
            }
        }
        try {
            candidate.Artifact =
                std::make_shared<const service::ResourcePackage>(std::move(package));
            // Reserve the map node before publication.  The EpochBoundary
            // path must only swap an already-owned Artifact pointer and may
            // not allocate a new ActiveArtifacts entry.
            ActiveArtifacts.try_emplace(key, nullptr);
            ActiveBudgets.try_emplace(key, nullptr);
            candidate.Maintenance = CacheMaintenanceOperation{
                CacheMaintenanceKind::Promote,
                candidate.CandidateCachePath,
                candidate.PublishedCachePath,
                serializedPayloadBytes,
                0,
                {},
                key,
                candidate.Generation,
                ConfigurationGeneration,
            };
        } catch (...) {
            return Result<void>::Failure(
                "resource.artifact_allocation_failed",
                "ResourceManager could not retain the immutable cache Artifact.");
        }
        candidate.Bytes = retainedPackageBytes;
        candidate.PackageBytes = retainedPackageBytes;
        candidate.SerializedPayloadBytes = serializedPayloadBytes;
        const auto removed = static_cast<std::size_t>(std::count_if(
            candidate.Payloads.begin(),
            candidate.Payloads.end(),
            [](const auto& payload) { return payload.Remove; }));
        candidate.RetiredResources.reserve(removed);
        {
            auto resourceLock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            Owner._resources.ReserveErases(removed);
        }
        auto objectAccounting = resource_internal::CalculatePendingObjectAccounting(
            candidate);
        if (!objectAccounting) {
            return Result<void>::Failure(objectAccounting.GetError());
        }
        const auto objectBytes = objectAccounting.Value().TotalBytes;
        if (objectBytes > Config.Updates.MaxPendingObjectBytesPerSource ||
            objectBytes > Config.Updates.MaxPendingObjectBytes -
                                std::min(
                                    PendingObjectBytes,
                                    Config.Updates.MaxPendingObjectBytes)) {
            return Result<void>::Failure(
                "resource.pending_object_budget_exhausted",
                "Decoded resource objects and candidate metadata exceed the pending object budget.");
        }
        candidate.ObjectBytes = objectBytes;
        auto candidateBudget = ReserveCandidateBudget(candidate, pipelineLock, preparedBudget);
        if (!candidateBudget) {
            return Result<void>::Failure(candidateBudget.GetError());
        }
        candidate.Budget = std::move(candidateBudget).Value();
        if (!DeferBudgetRelease(candidate.Budget)) {
            return Result<void>::Failure(
                "resource.budget_release_queue_full",
                "ResourceManager could not preserve lock-free candidate budget release ownership.");
        }
        const auto currentObserved = Observed.find(key);
        if (currentObserved == Observed.end() ||
            !currentObserved->second.Exists ||
            currentObserved->second.Hash != hash ||
            currentObserved->second.Generation != candidate.Generation) {
            return Result<void>::Failure(
                "resource.prepare_superseded",
                "The source changed while unified budget admission was in progress.");
        }
        const auto currentPending = Pending.find(key);
        const auto reclaimBytes = currentPending == Pending.end()
                                      ? 0
                                      : currentPending->second->Bytes;
        const auto reclaimSerialized = currentPending == Pending.end()
                                           ? 0
                                           : currentPending->second
                                                 ->SerializedPayloadBytes;
        const auto reclaimPackage = currentPending == Pending.end()
                                      ? 0
                                      : currentPending->second->PackageBytes;
        const auto reclaimObjects = currentPending == Pending.end()
                                        ? 0
                                        : currentPending->second->ObjectBytes;
        const auto retainedBytes = PendingBytes -
            std::min(PendingBytes, reclaimBytes);
        const auto retainedSerialized = PendingSerializedBytes -
            std::min(PendingSerializedBytes, reclaimSerialized);
        const auto retainedObjects = PendingObjectBytes -
            std::min(PendingObjectBytes, reclaimObjects);
        constexpr auto maxBytes = std::numeric_limits<std::size_t>::max();
        if (retainedPackageBytes > maxBytes - retainedBytes ||
            retainedPackageBytes > maxBytes - (PendingPackageBytes - std::min(PendingPackageBytes, reclaimPackage)) ||
            serializedPayloadBytes > maxBytes - retainedSerialized) {
            return Result<void>::Failure(
                "resource.pending_size_overflow",
                "Concurrent resource package accounting overflowed.");
        }
        const auto totalPackageBytes = retainedBytes + retainedPackageBytes;
        const bool abovePackageThreshold =
            retainedPackageBytes > Config.Updates.MaxPendingBytesPerSource ||
            totalPackageBytes > Config.Updates.MaxPendingBytes;
        if (objectBytes > Config.Updates.MaxPendingObjectBytesPerSource ||
            objectBytes > Config.Updates.MaxPendingObjectBytes -
                              std::min(
                                  retainedObjects,
                                  Config.Updates.MaxPendingObjectBytes)) {
            return Result<void>::Failure(
                "resource.pending_object_budget_exhausted",
                "Concurrent resource preparation exhausted the pending object budget.");
        }
        // Own the failure-cleanup path before creating the file. No throwing
        // path copy may strand a written candidate outside the admission try.
        auto cleanup = CacheMaintenanceOperation{
            CacheMaintenanceKind::Remove,
            {},
            candidate.CandidateCachePath,
            serializedPayloadBytes,
            0,
            {},
        };
        std::error_code pathError;
        if (!CanonicalCacheFile(candidate.CandidateCachePath,pathError))
            return Result<void>::Failure("resource.cache_path_invalid","The prepared cache directory was redirected.");
        auto written = service::WriteResourcePackageAtomically(
            candidate.CandidateCachePath, *candidate.Artifact);
        if (!written) {
            return written;
        }
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(resource_manager_test::PipelineLifecyclePhase::CandidateFileWritten);
        const auto previousPending = Pending.find(key);
        const bool replacesPending = previousPending != Pending.end();
        const auto previousBytes = previousPending == Pending.end()
                                       ? 0
                                       : previousPending->second->Bytes;
        const auto previousPackageBytes = previousPending == Pending.end()
                                              ? 0
                                              : previousPending->second
                                                    ->PackageBytes;
        const auto previousSerializedBytes = previousPending == Pending.end()
                                                 ? 0
                                                 : previousPending->second
                                                       ->SerializedPayloadBytes;
        const auto previousObjectBytes = previousPending == Pending.end()
                                             ? 0
                                             : previousPending->second
                                                   ->ObjectBytes;
        try {
            if (const auto hook = CandidateRetentionFailureHookForTesting.load(std::memory_order_acquire))
                if (hook()) throw std::bad_alloc();
            retained = std::make_unique<PendingUpdate>(
                std::move(candidate));
            // Reuse an existing map node after moving its complete owner to
            // the lock-free deferred release queue. A new key may allocate,
            // but failure leaves all previously installed state untouched.
            const auto previous = Pending.find(key);
            if (previous == Pending.end()) {
                // Allocate the node before handing it the final owner: a
                // throwing map insertion must not destroy that owner in-lock.
                auto node = Pending.try_emplace(key).first;
                node->second = std::move(retained);
            } else {
                if (!DeferCandidateRelease(previous->second)) {
                    throw std::bad_alloc();
                }
                previous->second = std::move(retained);
                auto& superseded = *DeferredCandidateReleases.back();
                if (!superseded.CandidateCachePath.empty()) {
                    CacheMaintenanceOperation previousCleanup;
                    previousCleanup.Kind = CacheMaintenanceKind::Remove;
                    previousCleanup.Destination.swap(superseded.CandidateCachePath);
                    previousCleanup.Bytes = superseded.SerializedPayloadBytes;
                    if (!EnqueueMaintenance(previousCleanup))
                        superseded.CandidateCachePath.swap(previousCleanup.Destination);
                }
            }
            PendingBytes = PendingBytes - std::min(PendingBytes, previousBytes) + retainedPackageBytes;
            PendingPackageBytes = PendingPackageBytes - std::min(PendingPackageBytes, previousPackageBytes) +
                retainedPackageBytes;
            PendingSerializedBytes = PendingSerializedBytes - std::min(PendingSerializedBytes, previousSerializedBytes) +
                serializedPayloadBytes;
            PendingObjectBytes = PendingObjectBytes - std::min(PendingObjectBytes, previousObjectBytes) + objectBytes;
            if (replacesPending) ++report.Superseded;
        } catch (...) {
            if (EnqueueMaintenance(cleanup)) {
                candidate.CandidateCachePath.clear();
                if (retained) retained->CandidateCachePath.clear();
            }
            return Result<void>::Failure(
                "resource.pending_allocation_failed",
                "ResourceManager could not retain the prepared candidate.");
        }
        if (abovePackageThreshold && !currentObserved->second.PendingPackageWarningEmitted) {
            currentObserved->second.PendingPackageWarningEmitted = Events.EmitKernel([&] {
                return Event::Create(
                    Severity::Warning, DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(MakeTypeId("tye.resource.pipeline")),
                    "resource.pending_package_threshold_exceeded",
                    "Import admitted with " + std::to_string(retainedPackageBytes) +
                        " bytes for the source (threshold " +
                        std::to_string(Config.Updates.MaxPendingBytesPerSource) +
                        ") and " + std::to_string(totalPackageBytes) +
                        " bytes pending (threshold " +
                        std::to_string(Config.Updates.MaxPendingBytes) + "): " + key,
                    {});
            });
        }
        return Result<void>::Success();
    }

auto ResourceManager::Implementation::HasManagedPayloads(
        std::string_view source) const -> bool {
        auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        bool found = false;
            Owner._resources.ForEach([&](ResourceSlotHandle, const Resource& resource) {
            found = found ||
                    (resource.Payload != nullptr &&
                     !resource.Payload->SourceDetached.load(
                         std::memory_order_acquire) &&
                     SourcePart(resource.Payload->Address) == source);
        });
        return found;
    }

auto ResourceManager::Implementation::ReserveCandidateBudget(
        const PendingUpdate& candidate,
        std::unique_lock<std::recursive_mutex>* pipelineLock,
        const std::shared_ptr<BudgetReservation>& preparedBudget) -> Result<std::shared_ptr<BudgetReservation>> {
        if (Budget == nullptr) {
            return Result<std::shared_ptr<BudgetReservation>>::Success({});
        }
        auto charge = resource_internal::CalculateResourceBudgetCharge(candidate);
        if (!charge) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(charge.GetError());
        }
        BudgetReservationRequest request;
        request.Subsystem = BudgetSubsystem::Resource;
        request.Category = BudgetAdmissionCategory::Ordinary;
        request.ValueKind = BudgetValueKind::Known;
        request.Bytes = charge.Value().TotalBytes;
        request.Owner = BudgetScopeOwner{
            MakeTypeId("tye.resource.source"),
            MakeTypeId(candidate.Relative.generic_string()),
            candidate.Generation};
        if (pipelineLock != nullptr) pipelineLock->unlock();
        auto result = [&]() -> Result<std::shared_ptr<BudgetReservation>> {
            if (preparedBudget) {
                auto resized = preparedBudget->Resize(request.Bytes);
                if (!resized) return Result<std::shared_ptr<BudgetReservation>>::Failure(resized.GetError());
                auto known = preparedBudget->ReclassifyValue(BudgetValueKind::Known);
                if (!known) return Result<std::shared_ptr<BudgetReservation>>::Failure(known.GetError());
                return Result<std::shared_ptr<BudgetReservation>>::Success(preparedBudget);
            }
            auto reserved = Budget->Reserve(request);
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
                    "ResourceManager could not retain the candidate budget token.");
            }
        }();
        if (pipelineLock != nullptr) pipelineLock->lock();
        return result;
    }

auto ResourceManager::Implementation::DeferBudgetRelease(
        const std::shared_ptr<BudgetReservation>& budget) noexcept -> bool {
        if (budget == nullptr) return true;
        try {
            DeferredBudgetReleases.push_back(budget);
            return true;
        } catch (...) {
            return false;
        }
    }

auto ResourceManager::Implementation::DeferCandidateRelease(
        std::unique_ptr<PendingUpdate>& candidate) noexcept -> bool {
        if (candidate == nullptr) return true;
        try {
            DeferredCandidateReleases.push_back(nullptr);
            DeferredCandidateReleases.back().swap(candidate);
            return true;
        } catch (...) {
            return false;
        }
    }

auto ResourceManager::Implementation::DrainDeferredBudgetReleases() noexcept -> void {
        std::vector<std::shared_ptr<BudgetReservation>> release;
        std::vector<std::unique_ptr<PendingUpdate>> candidateRelease;
        try {
            std::lock_guard lock(PipelineMutex);
            release.swap(DeferredBudgetReleases);
            candidateRelease.swap(DeferredCandidateReleases);
        } catch (...) {
        }
        for (auto& candidate : candidateRelease) {
            ReleaseUninstalledCandidate(candidate);
        }
    }

auto ResourceManager::Implementation::Supersede(const std::string& key) noexcept -> bool {
        const auto pending = Pending.find(key);
        if (pending == Pending.end()) return false;
        if (!DeferCandidateRelease(pending->second)) return false;
        const auto& retired = DeferredCandidateReleases.back();
        PendingBytes -= std::min(PendingBytes, retired->Bytes);
        PendingPackageBytes -= std::min(
            PendingPackageBytes, retired->PackageBytes);
        PendingSerializedBytes -= std::min(
            PendingSerializedBytes, retired->SerializedPayloadBytes);
        PendingObjectBytes -= std::min(
            PendingObjectBytes, retired->ObjectBytes);
        if (!retired->CandidateCachePath.empty()) {
            // The deferred owner no longer needs this path. Transfer it
            // without a potentially throwing copy in this noexcept cleanup.
            CacheMaintenanceOperation cleanup;
            cleanup.Kind = CacheMaintenanceKind::Remove;
            cleanup.Destination.swap(retired->CandidateCachePath);
            cleanup.Bytes = retired->SerializedPayloadBytes;
            if (!EnqueueMaintenance(cleanup))
                retired->CandidateCachePath.swap(cleanup.Destination);
        }
        Pending.erase(pending);
        return true;
    }

auto ResourceManager::Implementation::Supersede(
        const std::string& key,
        ResourcePrepareReport& report) noexcept -> void {
        if (Supersede(key)) ++report.Superseded;
    }

auto ResourceManager::Implementation::ClearPending(
        PendingMap& pendingRelease,
        PendingMap& retiredRelease) noexcept -> void {
        for (const auto& [key, candidate] : Pending) {
            static_cast<void>(key);
            if (candidate != nullptr &&
                !candidate->CandidateCachePath.empty()) {
                CacheMaintenanceOperation cleanup;
                cleanup.Kind = CacheMaintenanceKind::Remove;
                cleanup.Destination.swap(candidate->CandidateCachePath);
                cleanup.Bytes = candidate->SerializedPayloadBytes;
                if (!EnqueueMaintenance(cleanup))
                    candidate->CandidateCachePath.swap(cleanup.Destination);
            }
        }
        pendingRelease.swap(Pending);
        retiredRelease.swap(Retired);
        PendingBytes = 0;
        PendingPackageBytes = 0;
        PendingSerializedBytes = 0;
        PendingObjectBytes = 0;
    }
} // namespace tye
