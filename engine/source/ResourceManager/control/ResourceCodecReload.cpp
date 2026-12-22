#include "ResourcePipelinePrivate.hpp"

namespace tye {
namespace {
std::atomic<resource_manager_test::CodecStorageHook> CodecStoragePreparedHook{nullptr};
}
void resource_manager_test::SetCodecStoragePreparedHook(CodecStorageHook hook) noexcept {
    CodecStoragePreparedHook.store(hook, std::memory_order_release);
}
void resource_manager_test::SetReloadLifecycleHook(ReloadLifecycleHook hook) noexcept {
    ReloadLifecycleHookForTesting.store(hook, std::memory_order_release);
}

void resource_manager_test::NotifyReloadLifecycle(ReloadLifecyclePhase phase, ModuleGenerationOwner owner) noexcept {
    if (const auto hook = ReloadLifecycleHookForTesting.load(std::memory_order_acquire)) hook(phase, owner);
}

void resource_manager_test::SetReloadPublicationHook(ReloadPublicationHook hook) noexcept {
    ReloadPublicationHookForTesting.store(hook, std::memory_order_release);
}

void ResourceReloadTransaction::CapturePreflightObservation(ResourceManager& resources) noexcept {
    // Caller holds Pipeline, Load and Resource locks. Write once; later Commit
    // observations (including failed try_lock) read only this immutable copy.
    if (!ReloadPublicationHookForTesting.load(std::memory_order_acquire) ||
        _preflightObservationReady.load(std::memory_order_relaxed)) return;
    auto& value = _preflightObservation;
    value.PreviousOwner = _previousOwner;
    value.CandidateOwner = _candidateOwner;
    value.TransferCount = _transferPlan.size();
    value.CandidateCount = _candidateHandles.size();
    value.StagedCount = _stagedBindings.size();
    value.RetainedPreviousCount = _retainedPreviousHandles.size();
    value.CodecMappings = _codecUpgrade ? _codecUpgrade->Mappings.size() : 0;
    value.CodecVersions = _codecUpgrade ? _codecUpgrade->Versions.size() : 0;
    resources._resources.ForEach([&](ResourceSlotHandle, const Resource& resource) {
        if (resource.Owner == _previousOwner) ++value.PreviousOwnedResources;
    });
    value.HasPreflightCounts = true;
    _preflightObservationReady.store(true, std::memory_order_release);
}

void ResourceReloadTransaction::ObservePublication(
    resource_manager_test::ReloadPublicationPhase phase,
    resource_manager_test::ReloadBusyMutex busy) const noexcept {
    const auto hook = ReloadPublicationHookForTesting.load(std::memory_order_acquire);
    if (!hook) return;
    resource_manager_test::ReloadPublicationObservation value;
    if (_preflightObservationReady.load(std::memory_order_acquire)) value = _preflightObservation;
    else {
        value.PreviousOwner = _previousOwner;
        value.CandidateOwner = _candidateOwner;
    }
    value.Phase = phase;
    value.BusyMutex = busy;
    value.CurrentNoAction = _noAction.load(std::memory_order_acquire);
    const auto disabled = _firstNoActionDisable.load(std::memory_order_acquire);
    value.FirstDisableReason = static_cast<resource_manager_test::ReloadDisableReason>(disabled & 0xff);
    value.FirstDisableFrom = static_cast<NoActionState>((disabled >> 8) & 0xff);
    hook(value);
}

ResourceReloadTransaction::CodecPublicationLocks ResourceReloadTransaction::LockCodecPublication(ResourceManager& resources) const {
    CodecPublicationLocks locks;
    locks.Pipeline = std::unique_lock<std::recursive_mutex>(resources._implementation->PipelineMutex, std::try_to_lock);
    if (locks.Pipeline.owns_lock()) locks.Loads = std::unique_lock<std::mutex>(resources._implementation->LoadMutex, std::try_to_lock);
    return locks;
}

bool ResourceReloadTransaction::DisableNoAction(resource_manager_test::ReloadDisableReason reason) noexcept {
    // At most two strong CAS operations: the only concurrent transition from
    // Unclassified that can still permit admission is Preflight's Armed.
    auto state = NoActionState::Unclassified;
    const auto record = [&](NoActionState previous) noexcept {
        if (ReloadPublicationHookForTesting.load(std::memory_order_acquire))
            _firstNoActionDisable.store(static_cast<std::uint32_t>(reason) |
                (static_cast<std::uint32_t>(previous) << 8), std::memory_order_release);
        return true;
    };
    if (_noAction.compare_exchange_strong(state, NoActionState::Disabled,
            std::memory_order_acq_rel, std::memory_order_acquire)) return record(NoActionState::Unclassified);
    if (state == NoActionState::Armed && _noAction.compare_exchange_strong(state, NoActionState::Disabled,
            std::memory_order_acq_rel, std::memory_order_acquire)) return record(NoActionState::Armed);
    return state == NoActionState::Disabled;
}

void ResourceReloadTransaction::ClassifyPublication(ResourceManager& resources) noexcept {
    // Called once after successful Preflight under P/L/R and terminal ownership.
    const bool noAction = _transferPlan.empty() && _candidateHandles.empty() &&
        _stagedBindings.empty() && _retainedPreviousHandles.empty() &&
        _codecPreparationsInFlight == 0 && resources._codecReloadReservation != this &&
        (!_codecUpgrade || (_codecUpgrade->Mappings.empty() && _codecUpgrade->Versions.empty() &&
            _codecUpgrade->Authority->load(std::memory_order_acquire)));
    auto expected = NoActionState::Unclassified;
    const bool changed = _noAction.compare_exchange_strong(expected,
        noAction ? NoActionState::Armed : NoActionState::Disabled,
        std::memory_order_release, std::memory_order_relaxed);
    if (ReloadPublicationHookForTesting.load(std::memory_order_acquire)) {
        auto& value = _preflightObservation;
        value.ClassificationBefore = expected;
        value.ClassificationAfter = changed ? (noAction ? NoActionState::Armed : NoActionState::Disabled) : expected;
        value.NoActionPredicate = noAction;
        value.CodecPreparationsInFlight = _codecPreparationsInFlight;
        value.OwnCodecReservation = resources._codecReloadReservation == this;
        value.HasCodecUpgrade = bool(_codecUpgrade);
        value.CodecAuthority = _codecUpgrade && _codecUpgrade->Authority->load(std::memory_order_acquire);
    }
}

Result<ResourceSlotHandle> ResourceReloadTransaction::PrepareNewCodecLoad(ResourceManager& resources,
    const std::shared_ptr<detail::ResourceLoadEntry>& entry, const ResourceAddress& address) try {
    if (!DisableNoAction(resource_manager_test::ReloadDisableReason::NewCodecLoad)) return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_expired", "Candidate publication has been claimed.");
    auto& pipeline = *resources._implementation;
    std::shared_ptr<CodecUpgrade> state;
    std::shared_ptr<const ResourceManager::DataCatalogEntry> binding;
    {
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        state = _codecUpgrade;
        if (_committed.load(std::memory_order_acquire) || _preflighted || !state || !state->Authority->load())
            return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_expired", "Candidate admission is closed.");
        for (const auto& mapping : state->Mappings)
            if (mapping.Candidate->StableType == entry->Key.StableType) binding = mapping.Candidate;
    }
    if (!binding) return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_missing", "Candidate has no selected provider.");
    auto handle = AllocateUntyped(binding->StableType);
    if (!handle) return handle;
    {
        std::lock_guard loadLock(pipeline.LoadMutex);
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (_codecUpgrade != state || _committed.load(std::memory_order_acquire) || _preflighted || !state->Authority->load())
            return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_expired", "Candidate ended before slot preparation.");
        state->Versions.push_back({handle.Value(), {}, {}, {}, binding, 0, entry});
        entry->PreparationAuthority = state->Authority;
        entry->Resource = handle.Value();
        resources._resources.Get(handle.Value())->ReloadReservation = this;
    }
    ResourceManager::Implementation::PreparedSourceStamp stamp;
    resource_manager_test::NotifyReloadLifecycle(resource_manager_test::ReloadLifecyclePhase::CandidateBeforeDecode, _candidateOwner);
    auto decoded = pipeline.LoadObject(address, *binding, entry->Policy == detail::ResourceLoadPolicy::SharedReadOnly, &stamp);
    if (!decoded) return Result<ResourceSlotHandle>::Failure(decoded.GetError());
    const auto source = std::string(entry->Key.Asset);
    const auto key = entry->Policy == detail::ResourceLoadPolicy::SharedReadOnly
        ? ResourceManager::Implementation::ScopedLoadKey(entry->Key) : std::string{};
    auto budget = pipeline.ReserveManagedPayloadBudget(decoded.Value(), address.Value(), source, key, 0);
    if (!budget) return Result<ResourceSlotHandle>::Failure(budget.GetError());
    auto payload = detail::ManagedResourcePayload::Create(std::move(decoded).Value(), address.Value(),
        source, key, binding->CatalogLease, std::move(budget).Value());
    payload->InstanceId = ResourceInstanceId{(std::uint64_t(handle.Value().Generation) << 32) | (std::uint64_t(handle.Value().Index) + 1)};
    payload->LoadLifetime = std::allocate_shared<detail::ResourceLoadLifetime>(
        detail::ResourceMetadataAllocator<detail::ResourceLoadLifetime>(resources._metadataMemory));
    payload->SourceDetached.store(entry->Policy == detail::ResourceLoadPolicy::Independent);
    std::uint64_t bytes = sizeof(detail::ManagedResourcePayload);
    for (const auto count : {payload->Value.Storage().Size, payload->Address.capacity(),
         payload->SourceKey.capacity(), payload->ManagedAddressKey.capacity()}) {
        if (count > std::numeric_limits<std::uint64_t>::max() - bytes)
            return Result<ResourceSlotHandle>::Failure("resource.budget_charge_overflow", "Candidate payload exceeds the budget range.");
        bytes += count;
    }
    auto charged = payload->Budget->Resize(bytes);
    if (!charged) return Result<ResourceSlotHandle>::Failure(charged.GetError());
    {
        std::lock_guard pipelineLock(pipeline.PipelineMutex);
        std::lock_guard loadLock(pipeline.LoadMutex);
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (_codecUpgrade != state || _committed.load(std::memory_order_acquire) || _preflighted || !state->Authority->load() ||
            entry->Phase != detail::ResourceLoadPhase::Preparing || entry->Work.IsCancellationRequested())
            return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_expired", "Candidate ended while its object was prepared.");
        const auto version = std::find_if(state->Versions.begin(), state->Versions.end(),
            [&](const auto& value) { return value.Handle == handle.Value(); });
        if (version == state->Versions.end()) return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_expired", "Candidate slot retired.");
        auto* resource = resources._resources.Get(handle.Value());
        if (!resource || resource->Owner != _candidateOwner)
            return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_expired", "Candidate resource retired.");
        auto membership = resources.EnsureManagedMembershipGeneration(source);
        if (!membership) return Result<ResourceSlotHandle>::Failure(membership.GetError());
        if (!key.empty()) {
            if (!resources._managedByAddress.emplace(key, handle.Value()).second)
                return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_conflict", "Shared identity was claimed during preparation.");
        }
        resource->LoadPolicy = entry->Policy;
        resource->ScopedAcquisition = true;
        if (!resources.RefreshLayoutProofLocked(binding->StableType, handle.Value(), *resource))
            return Result<ResourceSlotHandle>::Failure("resource.layout_proof_initialization_failed", "Candidate layout cannot be prepared.");
        version->Candidate = std::move(payload);
        version->Package = std::move(stamp.Artifact);
        entry->Versions = version->Candidate->LoadLifetime;
    }
    return handle;
} catch (...) {
    return Result<ResourceSlotHandle>::Failure("resource.codec_candidate_allocation_failed", "Candidate resource preparation failed without publication.");
}

bool ResourceReloadTransaction::SelectsCodec(TypeId type) const noexcept {
    return _codecUpgrade && std::any_of(_codecUpgrade->Mappings.begin(), _codecUpgrade->Mappings.end(),
        [&](const auto& mapping) { return mapping.Previous->StableType == type; });
}

std::shared_ptr<detail::ManagedResourcePayload> ResourceReloadTransaction::PreparedPayload(ResourceSlotHandle handle) const {
    if (!_codecUpgrade || !_codecUpgrade->Authority->load(std::memory_order_acquire) || _committed.load(std::memory_order_acquire)) return {};
    for (const auto& version : _codecUpgrade->Versions)
        if (version.Handle == handle) return version.Candidate;
    return {};
}

Result<std::shared_ptr<std::atomic<bool>>> ResourceReloadTransaction::CandidateLoadAuthority(ResourceSlotHandle handle) const {
    if (!_codecUpgrade || !_codecUpgrade->Authority->load(std::memory_order_acquire))
        return Result<std::shared_ptr<std::atomic<bool>>>::Failure("resource.codec_candidate_expired", "Candidate codec authority has ended.");
    const auto version = std::find_if(_codecUpgrade->Versions.begin(), _codecUpgrade->Versions.end(),
        [&](const auto& item) { return item.Handle == handle && item.Candidate != nullptr; });
    if (version == _codecUpgrade->Versions.end())
        return Result<std::shared_ptr<std::atomic<bool>>>::Failure("resource.codec_candidate_not_ready", "This resource has no prepared version in the candidate transaction.");
    return Result<std::shared_ptr<std::atomic<bool>>>::Success(_codecUpgrade->Authority);
}

Result<void> ResourceReloadTransaction::PrepareCodecUpgrade(
    ResourceManager& resources, const ResourceCodeOwnerTicket& ticket) try {
    auto admitted = resources.BeginConfigurationOperation();
    if (!admitted) return Result<void>::Failure(admitted.GetError());
    if (ticket.Owner != _candidateOwner || ticket.CandidateAdmission.expired())
        return Result<void>::Failure("resource.codec_candidate_invalid", "Codec preparation requires the actual candidate transaction.");
    std::uint64_t serial = 0;
    {
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (_committed.load(std::memory_order_acquire) || _preflighted || _codecUpgrade ||
            _codecPreparationSerial == 0 || _codecPreparationsInFlight != 0)
            return Result<void>::Failure("resource.codec_candidate_invalid", "Codec preparation is sealed or already in flight.");
        serial = _codecPreparationSerial;
        ++_codecPreparationsInFlight; // Exclusive preparation, bounded to one.
    }
    // Declared before prepared: even failed payload/code destruction finishes
    // before returning the in-flight admission. No terminal owner during decode.
    struct PreparationExit {
        std::recursive_mutex& Mutex;
        std::size_t& Count;
        ~PreparationExit() {
            auto lock = ::tye::detail::LockResourceMutex(Mutex,
                ::tye::resource_manager_test::ResourceMutex::Registry);
            --Count;
        }
    } preparationExit{resources._resourceMutex, _codecPreparationsInFlight};
    auto prepared = std::allocate_shared<CodecUpgrade>(
        detail::ResourceMetadataAllocator<CodecUpgrade>(resources._metadataMemory), &_metadataMemory);
    auto& pipeline = *resources._implementation;
    {
        std::lock_guard pipelineLock(pipeline.PipelineMutex);
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (_committed.load(std::memory_order_acquire) || _preflighted || _codecUpgrade)
            return Result<void>::Failure("resource.codec_candidate_invalid", "Codec preparation is already sealed.");
        for (const auto& selection : pipeline.Config.Representations) {
            const auto stable = resources._runtimeTypeByStableType.find(selection.StableType);
            if (stable == resources._runtimeTypeByStableType.end()) continue;
            const auto previous = resources._dataByRuntimeType.at(stable->second);
            const auto oldProvider = std::find_if(resources._moduleCodecs.begin(), resources._moduleCodecs.end(),
                [&](const auto& value) { return value->Owner.Owner == _previousOwner &&
                    value->ModuleId == selection.ProviderModuleId && value->CodecId == selection.CodecId; });
            if (oldProvider == resources._moduleCodecs.end()) continue;
            const auto next = std::find_if(resources._moduleCodecs.begin(), resources._moduleCodecs.end(),
                [&](const auto& value) { return value->Owner.Owner == _candidateOwner &&
                    value->ModuleId == selection.ProviderModuleId && value->CodecId == selection.CodecId; });
            if (next == resources._moduleCodecs.end() || (*next)->Representation != selection.Representation ||
                (*next)->Recipe != selection.Recipe)
                return Result<void>::Failure("resource.codec_candidate_missing", "Replacement omits the selected representation provider.");
            const auto& codec = *(*next)->Codec;
            const auto schema = codec.Schema();
            const auto oldSchema = previous->Interface->Schema();
            if (codec.Type() != selection.StableType || (*next)->Runtime.Key != previous->RuntimeType ||
                codec.Size() != previous->Size || codec.Alignment() != previous->Alignment ||
                schema.Version != oldSchema.Version || schema.LayoutHash != oldSchema.LayoutHash ||
                schema.Serialization.FormatVersion != oldSchema.Serialization.FormatVersion ||
                schema.Serialization.ContractHash != oldSchema.Serialization.ContractHash ||
                schema.Serialization.Portability != oldSchema.Serialization.Portability ||
                schema.Serialization.RuntimeLayoutHash != oldSchema.Serialization.RuntimeLayoutHash)
                return Result<void>::Failure("resource.codec_candidate_incompatible", "Replacement does not preserve the selected representation and access layout.");
            if (!codec.PreservesViews(*(*oldProvider)->Codec))
                return Result<void>::Failure("resource.codec_view_incompatible", "Replacement must preserve every registered view version and array layout.");
            // Admit the distinct Host metadata copy before constructing it.
            // This is the same Resource-to-ledger order used by metadata
            // allocators; no codec callback or generation Pin runs here.
            auto metadata = resources._reloadBudget->Reserve(BudgetReservationRequest{
                BudgetSubsystem::Resource, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
                64u * 1024u, 1, BudgetScopeOwner{MakeTypeId("tye.resource.codec_metadata"),
                    (*next)->CodecId, ticket.Owner.CodeGeneration}});
            if (!metadata) return Result<void>::Failure(metadata.GetError());
            auto metadataBudget = std::make_shared<BudgetReservation>(std::move(metadata).Value());
            auto charged = metadataBudget->Commit();
            if (!charged) return charged;
            auto owner = ResourceManager::ModuleCodecState::Create(next->get());
            owner->Budget = std::move(metadataBudget);
            owner->Owner = ticket;
            owner->Codec = codec.ForCandidate(ticket);
            if (const auto hook = CodecStoragePreparedHook.load(std::memory_order_acquire))
                hook(true, owner.get(), owner->Codec.get(), owner->Budget->Id(), owner, owner->Codec);
            auto binding = std::make_shared<ResourceManager::DataCatalogEntry>(*previous);
            binding->Interface = owner->Codec.get();
            binding->CatalogLease = std::move(owner);
            prepared->Mappings.push_back({previous, std::move(binding)});
        }
        std::optional<Error> failure;
        resources._resources.ForEach([&](ResourceSlotHandle handle, const Resource& resource) {
            if (failure || !resource.Payload || resource.LoadPolicy != detail::ResourceLoadPolicy::SharedReadOnly) return;
            const auto mapping = std::find_if(prepared->Mappings.begin(), prepared->Mappings.end(),
                [&](const auto& value) { return value.Previous->Interface == resource.Payload->Value.Interface(); });
            if (mapping == prepared->Mappings.end()) return;
            const auto artifact = pipeline.ActiveArtifacts.find(resource.Payload->SourceKey);
            if (artifact == pipeline.ActiveArtifacts.end() || !artifact->second) {
                failure = Error{"resource.codec_source_unavailable", "The current shared payload has no immutable source package."};
                return;
            }
            prepared->Versions.push_back({handle, resource.Payload, {}, artifact->second, mapping->Candidate,
                resource.Payload->ContentRevision.load(std::memory_order_acquire)});
        });
        if (failure) return Result<void>::Failure(failure->Code(), failure->Message());
    }
    std::shared_ptr<const void> authority;
    if (!prepared->Mappings.empty()) {
        auto pinned = ticket.Pin(ResourceCodeUse::Snapshot);
        if (!pinned) return Result<void>::Failure(pinned.GetError());
        authority = std::move(pinned).Value();
    }
    for (auto& version : prepared->Versions) {
        if (version.RevisionValue == std::numeric_limits<Revision>::max())
            return Result<void>::Failure("resource.revision_exhausted", "Codec upgrade cannot wrap payload revision.");
        auto address = ParseAddress(ResourceAddress(version.Previous->Address));
        if (!address) return Result<void>::Failure(address.GetError());
        Error error;
        const auto* entry = SelectEntry(*version.Package, address.Value(), version.Provider->StableType, error);
        if (!entry) return Result<void>::Failure(error);
        auto decoded = DeserializeEntry(*entry, *version.Provider->Interface,
            version.Provider->RuntimeType, version.Provider->CatalogLease);
        if (!decoded) return Result<void>::Failure(decoded.GetError());
        auto budget = pipeline.ReserveManagedPayloadBudget(decoded.Value(), version.Previous->Address,
            version.Previous->SourceKey, version.Previous->ManagedAddressKey, 0);
        if (!budget) return Result<void>::Failure(budget.GetError());
        version.Candidate = detail::ManagedResourcePayload::Create(std::move(decoded).Value(),
            version.Previous->Address, version.Previous->SourceKey, version.Previous->ManagedAddressKey,
            version.Provider->CatalogLease, std::move(budget).Value());
        version.Candidate->InstanceId = version.Previous->InstanceId;
        version.Candidate->LoadLifetime = version.Previous->LoadLifetime;
        version.Candidate->ContentRevision.store(version.RevisionValue + 1, std::memory_order_relaxed);
        std::uint64_t bytes = sizeof(detail::ManagedResourcePayload);
        for (const auto count : {version.Candidate->Value.Storage().Size, version.Candidate->Address.capacity(),
             version.Candidate->SourceKey.capacity(), version.Candidate->ManagedAddressKey.capacity()}) {
            if (count > std::numeric_limits<std::uint64_t>::max() - bytes)
                return Result<void>::Failure("resource.budget_charge_overflow", "Codec payload storage exceeds the budget range.");
            bytes += count;
        }
        auto resized = version.Candidate->Budget->Resize(bytes);
        if (!resized) return resized;
    }
    resource_manager_test::NotifyReloadLifecycle(resource_manager_test::ReloadLifecyclePhase::CodecPreparedBeforeSeal, _candidateOwner);
    {
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (_codecPreparationSerial != serial || _committed.load(std::memory_order_acquire) ||
            _preflighted || _codecUpgrade)
            return Result<void>::Failure("resource.codec_candidate_invalid", "Codec preparation ended before sealing.");
        _codecUpgrade = std::move(prepared);
    }
    return Result<void>::Success();
} catch (...) {
    return Result<void>::Failure("resource.codec_preparation_failed", "Codec candidate preparation failed without publication.");
}

bool ResourceReloadTransaction::ValidateCodecUpgrade(ResourceManager& resources) const noexcept {
    if (!_codecUpgrade) return true;
    if (resources._codecReloadReservation && resources._codecReloadReservation != this) return false;
    for (const auto& mapping : _codecUpgrade->Mappings) {
        const auto current = resources._dataByRuntimeType.find(mapping.Previous->RuntimeType);
        if (current == resources._dataByRuntimeType.end() || current->second != mapping.Previous) return false;
    }
    std::size_t newCount = 0;
    for (const auto& version : _codecUpgrade->Versions) {
        if (!version.NewEntry) continue;
        ++newCount;
        const auto* resource = resources._resources.Get(version.Handle);
        if (!resource || resource->Owner != _candidateOwner || resource->Payload || !version.Candidate ||
            resource->ReloadReservation != this || version.NewEntry->Phase != detail::ResourceLoadPhase::Preparing ||
            version.NewEntry->Holdings == 0 || !version.NewEntry->Work.IsExecutionSettled() ||
            version.NewEntry->PreparationAuthority.lock() != _codecUpgrade->Authority ||
            resources.ManagedMembershipGeneration(version.Candidate->SourceKey) == std::numeric_limits<std::uint64_t>::max()) return false;
        const auto additions = std::count_if(_codecUpgrade->Versions.begin(), _codecUpgrade->Versions.end(),
            [&](const auto& value) { return value.NewEntry && value.Candidate &&
                value.Candidate->SourceKey == version.Candidate->SourceKey; });
        if (static_cast<std::uint64_t>(additions) > std::numeric_limits<std::uint64_t>::max() -
            resources.ManagedMembershipGeneration(version.Candidate->SourceKey)) return false;
        if (version.NewEntry->Policy == detail::ResourceLoadPolicy::SharedReadOnly) {
            const auto active = resources._implementation->ActiveArtifacts.find(version.Candidate->SourceKey);
            if (!version.Package || active == resources._implementation->ActiveArtifacts.end() || active->second != version.Package) return false;
        }
    }
    bool valid = true;
    std::size_t count = 0;
    resources._resources.ForEach([&](ResourceSlotHandle handle, const Resource& resource) {
        if (!resource.Payload || resource.LoadPolicy != detail::ResourceLoadPolicy::SharedReadOnly) return;
        const auto mapping = std::find_if(_codecUpgrade->Mappings.begin(), _codecUpgrade->Mappings.end(),
            [&](const auto& value) { return value.Previous->Interface == resource.Payload->Value.Interface(); });
        if (mapping == _codecUpgrade->Mappings.end()) return;
        ++count;
        const auto version = std::find_if(_codecUpgrade->Versions.begin(), _codecUpgrade->Versions.end(),
            [&](const auto& value) { return value.Handle == handle && value.Previous == resource.Payload; });
        valid = valid && version != _codecUpgrade->Versions.end() &&
            (!resource.ReloadReservation || resource.ReloadReservation == this) &&
            version->RevisionValue == resource.Payload->ContentRevision.load(std::memory_order_acquire);
    });
    return valid && count + newCount == _codecUpgrade->Versions.size();
}

ModuleGenerationOwner resource_manager_test::CodecReservationOwner(ResourceManager& resources) noexcept {
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    return resources._codecReloadReservation ? resources._codecReloadReservation->CandidateOwner() : ModuleGenerationOwner{};
}

Result<void> ResourceReloadTransaction::PreflightCodecUpgrade(ResourceManager& resources) {
    if (!ValidateCodecUpgrade(resources))
        return Result<void>::Failure("resource.codec_preparation_stale", "Codec mapping or shared payload changed during preparation.");
    if (!_codecUpgrade || _codecUpgrade->Mappings.empty()) return Result<void>::Success();
    resources._codecReloadReservation = this;
    for (const auto& version : _codecUpgrade->Versions)
        resources._resources.Get(version.Handle)->ReloadReservation = this;
    return Result<void>::Success();
}

void ResourceReloadTransaction::CommitCodecUpgrade(ResourceManager& resources) noexcept {
    if (!_codecUpgrade) return;
    for (auto& mapping : _codecUpgrade->Mappings)
        resources._dataByRuntimeType.at(mapping.Previous->RuntimeType).swap(mapping.Candidate);
    for (auto& version : _codecUpgrade->Versions) {
        auto* resource = resources._resources.Get(version.Handle);
        resource->Payload.swap(version.Candidate);
        resource->ReloadReservation = nullptr;
        if (version.NewEntry) {
            resource->Owner = {};
            version.NewEntry->Phase = detail::ResourceLoadPhase::Live;
            version.NewEntry->PreparationAuthority.reset();
            static_cast<void>(resources.BumpManagedMembershipGeneration(resource->Payload->SourceKey));
        }
    }
    resources._implementation->LoadWake.notify_all();
    if (resources._codecReloadReservation == this) resources._codecReloadReservation = nullptr;
}

bool ResourceReloadTransaction::DiscardCodecUpgrade(ResourceManager& resources) noexcept {
    std::shared_ptr<CodecUpgrade> released;
    {
        std::unique_lock loadLock(resources._implementation->LoadMutex, std::try_to_lock);
        if (!loadLock.owns_lock()) return false;
        auto lock = ::tye::detail::TryLockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!lock.owns_lock()) return false;
        if (_codecPreparationSerial != 0)
            _codecPreparationSerial = _codecPreparationSerial == std::numeric_limits<std::uint64_t>::max()
                ? 0 : _codecPreparationSerial + 1;
        released = std::move(_codecUpgrade);
        if (released && !_committed.load(std::memory_order_acquire)) released->Authority->store(false, std::memory_order_release);
        if (resources._codecReloadReservation == this) resources._codecReloadReservation = nullptr;
        if (released) for (const auto& version : released->Versions) {
            auto* resource = resources._resources.Get(version.Handle);
            if (resource && resource->ReloadReservation == this) resource->ReloadReservation = nullptr;
            if (!_committed.load(std::memory_order_acquire) && version.NewEntry) {
                version.NewEntry->Phase = detail::ResourceLoadPhase::Retiring;
                version.NewEntry->Work.RequestCancellation();
                const auto found = std::find_if(resources._managedByAddress.begin(), resources._managedByAddress.end(),
                    [&](const auto& item) { return item.second == version.Handle; });
                if (found != resources._managedByAddress.end())
                    resources._managedByAddress.erase(found);
            }
        }
        resources._implementation->LoadWake.notify_all();
    }
    // Decode/Destroy and final generation-pin release never occur under the
    // registry lock. External borrows retain their own old payload version.
    return true;
}

Result<void> ResourceManager::RegisterModuleCodec(
    const ResourceCodeOwnerTicket& owner, std::string_view moduleId,
    const TyeAbiResourceCodecRegistrationV1& registration, std::span<const TyeResourceViewContractV1> views) {
    Implementation::Activity activity(*_implementation);
    if (!activity) return Result<void>::Failure("resource.host_closed", "Resource registration is closed.");
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<void>::Failure(admitted.GetError());
    const auto& api = registration.Codec;
    if (!detail::ValidViewContracts(views))
        return Result<void>::Failure("resource.view_contract_invalid", "Stable view metadata must be complete, bounded and immutable.");
    const auto text = [](TyeResourceString value) {
        return resource_boundary::Text(value) && value.Size != 0 && value.Size <= 256 &&
            resource_boundary::View(value).find('\0') == std::string_view::npos;
    };
    if (!owner.Owner.IsValid() || !owner.Acquire || owner.Gate.expired() || moduleId.empty() || moduleId.size() > 256 ||
        registration.StructSize < sizeof(registration) || registration.Reserved || !registration.CodecId ||
        !registration.Representation || !registration.Recipe ||
        std::any_of(std::begin(registration.ReservedTail), std::end(registration.ReservedTail), [](auto v) { return v != 0; }) ||
        api.StructSize < sizeof(api) || api.Reserved || api.Reserved2 || !text(api.RuntimeName) || !text(api.StableName) ||
        !api.NativeSize || api.NativeSize > static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()) ||
        !api.NativeAlignment || api.NativeAlignment > static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()) ||
        (api.NativeAlignment & (api.NativeAlignment - 1)) || api.Encoding.StructSize < sizeof(api.Encoding) ||
        !api.Encoding.SchemaVersion || api.Encoding.Portability > 1 || api.FieldCount > 128 ||
        !resource_boundary::Array(api.Fields, api.FieldCount) || !api.Decode || !api.Clone || !api.Encode || !api.Destroy ||
        api.RuntimeType != MakeTypeId(resource_boundary::View(api.RuntimeName)) ||
        api.Encoding.StableType != MakeTypeId(resource_boundary::View(api.StableName))) {
        return Result<void>::Failure("resource.codec_registration_invalid", "The native provider registration is incomplete or incompatible.");
    }
    for (std::uint32_t i = 0; i < api.FieldCount; ++i)
        if (!text(api.Fields[i].Name)) return Result<void>::Failure("resource.codec_registration_invalid", "Invalid codec field metadata.");
    if (!_reloadBudget) return Result<void>::Failure("resource.codec_budget_required", "Native provider registration requires the Host BudgetLedger.");
    auto reservation = _reloadBudget->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Resource, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
        64u * 1024u, 1, BudgetScopeOwner{MakeTypeId("tye.resource.codec_metadata"),
            registration.CodecId, owner.Owner.CodeGeneration}});
    if (!reservation) return Result<void>::Failure(reservation.GetError());
    try {
        auto state = ModuleCodecState::Create();
        state->Budget = std::make_shared<BudgetReservation>(std::move(reservation).Value());
        auto committed = state->Budget->Commit();
        if (!committed) return committed;
        state->ModuleId = moduleId;
        state->CodecId = registration.CodecId;
        state->Representation = registration.Representation;
        state->Recipe = registration.Recipe;
        state->Owner = owner;
        state->Codec = detail::ResourceCodec::Create(api, registration.NativeType, owner.Owner, owner, views);
        state->RuntimeName = resource_boundary::View(api.RuntimeName);
        state->Runtime = {api.RuntimeType, {state->RuntimeName.data(), state->RuntimeName.size()},
            static_cast<std::size_t>(api.NativeSize), static_cast<std::size_t>(api.NativeAlignment)};
        if (const auto hook = CodecStoragePreparedHook.load(std::memory_order_acquire))
            hook(false, state.get(), state->Codec.get(), state->Budget->Id(), state, state->Codec);
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (_moduleCodecs.size() >= 256) return Result<void>::Failure("resource.codec_capacity", "The native provider registry is full.");
        for (const auto& existing : _moduleCodecs) {
            if (existing->Owner.Owner == owner.Owner && existing->CodecId == registration.CodecId)
                return Result<void>::Failure("resource.codec_duplicate", "This generation has already registered the codec identity.");
        }
        _moduleCodecs.push_back(std::move(state));
        return Result<void>::Success();
    } catch (...) {
        return Result<void>::Failure("resource.codec_registration_allocation_failed", "Native provider metadata could not be retained.");
    }
}

Result<void> ResourceManager::RegisterLocalCodecUntyped(
    std::shared_ptr<const IResourceData> data, RuntimeTypeRequest runtime,
    const void* nativeType) {
    Implementation::Activity activity(*_implementation);
    if (!activity) return Result<void>::Failure("resource.host_closed",
        "Resource pipeline admission is closed for Host shutdown.");
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<void>::Failure(admitted.GetError());
    if (data == nullptr || nativeType == nullptr || runtime.Key == 0 ||
        data->Size() != runtime.Size || data->Alignment() != runtime.Alignment) {
        return Result<void>::Failure("resource.native_codec_invalid",
            "The local native codec selection is incomplete or has a different layout.");
    }
    try {
        auto selected = std::make_shared<LocalCodecState>(std::move(data), runtime, nativeType);
        std::lock_guard pipelineLock(_implementation->PipelineMutex);
        auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!_dataByRuntimeType.empty() || !_localCodecs.emplace(selected->Codec.Type(), selected).second) {
            return Result<void>::Failure("resource.native_codec_registration_conflict",
                "A canonical native owner must be selected once, before catalog configuration.");
        }
        return Result<void>::Success();
    } catch (...) {
        return Result<void>::Failure("resource.native_codec_allocation_failed",
            "The Host could not retain the native codec registration.");
    }
}
} // namespace tye
