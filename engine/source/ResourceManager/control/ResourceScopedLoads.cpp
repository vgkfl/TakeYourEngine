#include "ResourcePipelinePrivate.hpp"

namespace tye {
Result<std::shared_ptr<detail::ResourceLoadRequest>> ResourceManager::DeclareScopedLoad(
    const TyeAbiResourceLoadRequestV1& request,
    std::shared_ptr<const ResourceConfigurationAuthority> authority) {
    using Request = detail::ResourceLoadRequest;
    if (!_payloadLeaseProviderId)
        return Result<std::shared_ptr<Request>>::Failure("resource.lease_provider_exhausted", "The Host Resource payload provider identity is exhausted.");
    Implementation::Activity activity(*_implementation);
    if (!activity) return Result<std::shared_ptr<Request>>::Failure("resource.host_closed", "Resource loading is closed.");
    auto admitted = BeginConfigurationOperation(authority);
    if (!admitted) return Result<std::shared_ptr<Request>>::Failure(admitted.GetError());
    if (request.StructSize < sizeof(request) || request.StableType == 0 ||
        (request.Policy != TYE_ABI_RESOURCE_LOAD_INDEPENDENT && request.Policy != TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY) ||
        request.Address.Data == nullptr || request.Address.Size == 0 || request.Address.Size > 4096 ||
        std::any_of(std::begin(request.Reserved), std::end(request.Reserved), [](auto value) { return value != 0; }) ||
        std::string_view(request.Address.Data, request.Address.Size).find('\0') != std::string_view::npos) {
        return Result<std::shared_ptr<Request>>::Failure("resource.load_request_invalid", "Invalid scoped resource declaration.");
    }
    auto parsed = ParseAddress(ResourceAddress(std::string(request.Address.Data, request.Address.Size)));
    if (!parsed) return Result<std::shared_ptr<Request>>::Failure(parsed.GetError());
    try {
        auto value = std::allocate_shared<Request>(detail::ResourceMetadataAllocator<Request>(_metadataMemory), _metadataMemory.get());
        value->Address = parsed.Value().Canonical;
        value->StableType = request.StableType;
        value->ConfigurationAuthority = std::move(authority);
        value->Policy = request.Policy == TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY
            ? detail::ResourceLoadPolicy::SharedReadOnly : detail::ResourceLoadPolicy::Independent;
        return Result<std::shared_ptr<Request>>::Success(std::move(value));
    } catch (...) {
        return Result<std::shared_ptr<Request>>::Failure("resource.load_declaration_allocation_failed",
            "Resource declaration metadata could not be reserved before admission.");
    }
}

Result<void> ResourceManager::PrepareScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request) {
    auto deadline = ResourceLoadPreparationDeadline();
    if (!deadline) return Result<void>::Failure(deadline.GetError());
    return PrepareScopedLoad(request, deadline.Value());
}

Result<std::chrono::steady_clock::time_point> ResourceManager::ResourceLoadPreparationDeadline() const {
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    const auto budget = _implementation->LoadPreparation.Budget;
    if (budget.count() <= 0 || budget >= std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now))
        return Result<Clock::time_point>::Failure("resource.load_policy_invalid", "Host preparation requires a positive finite deadline budget.");
    return Result<Clock::time_point>::Success(now + budget);
}

Result<void> ResourceManager::PrepareScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request,
    std::chrono::steady_clock::time_point deadline, ResourceReloadTransaction* candidateReload) {
    if (candidateReload && !candidateReload->DisableNoAction(resource_manager_test::ReloadDisableReason::ScopedLoad))
        return Result<void>::Failure("resource.codec_candidate_expired", "Candidate publication has been claimed.");
    Implementation::Activity activity(*_implementation);
    if (!activity) return Result<void>::Failure("resource.host_closed", "Resource loading is closed.");
    if (!request) return Result<void>::Failure("resource.load_stale", "The resource declaration is absent.");
    auto admitted = BeginConfigurationOperation(request->ConfigurationAuthority);
    if (!admitted) return Result<void>::Failure(admitted.GetError());
    ConfigurationCancellationGuard configurationCancellation(request->ConfigurationAuthority.get());
    if (deadline == std::chrono::steady_clock::time_point::max() || std::chrono::steady_clock::now() >= deadline)
        return Result<void>::Failure("resource.load_prepare_timeout", "The Host preparation deadline has expired or is not finite.");
    ScopedLoadCancellationGuard requestCancellation(request->Work, deadline);
    auto& pipeline = *_implementation;
    std::shared_ptr<std::atomic<bool>> candidateAuthority;
    if (candidateReload) {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (candidateReload->_committed.load(std::memory_order_acquire) || !candidateReload->_codecUpgrade)
            return Result<void>::Failure("resource.codec_candidate_expired", "Candidate preparation has ended.");
        candidateAuthority = candidateReload->_codecUpgrade->Authority;
    }
    const auto awaitEntry = [&]() -> Result<void> {
        std::unique_lock lock(pipeline.LoadMutex);
        const auto candidateReady = [&] { return candidateAuthority && request->Entry &&
            request->Entry->PreparationAuthority.lock() == candidateAuthority && request->Entry->Work.IsExecutionSettled(); };
        const auto settled = [&] {
            return pipeline.Lifecycle.IsCancellationRequested() || request->Released || !request->Entry ||
                request->Entry->Phase != detail::ResourceLoadPhase::Preparing || candidateReady();
        };
        // A follower waits outside the registry critical section. Timeout
        // rejects only this candidate; its scope returns its own holding.
        if (!pipeline.LoadWake.wait_until(lock, deadline, settled))
            return Result<void>::Failure("resource.load_prepare_timeout", "The shared preparation did not settle before the Host wait bound.");
        if (pipeline.Lifecycle.IsCancellationRequested())
            return Result<void>::Failure("resource.host_closed", "Host cancellation ended shared preparation.");
        if (request->Released) return Result<void>::Failure("resource.load_stale", "The acquisition was released.");
        // wait_until may observe a true predicate after the deadline. A shared
        // success is not evidence that this caller's preparation is in time.
        if (std::chrono::steady_clock::now() >= deadline)
            return Result<void>::Failure("resource.load_prepare_timeout", "This scope exceeded its preparation deadline.");
        if (candidateReady()) {
            auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            auto authority = candidateReload->CandidateLoadAuthority(request->Entry->Resource);
            if (authority && authority.Value() == candidateAuthority && candidateAuthority->load()) return Result<void>::Success();
            return Result<void>::Failure("resource.codec_candidate_expired", "Prepared candidate authority ended.");
        }
        return request->Entry && request->Entry->Phase == detail::ResourceLoadPhase::Live
            ? Result<void>::Success() : Result<void>::Failure("resource.load_prepare_failed", "The shared preparation did not publish.");
    };
    bool alreadyJoined = false;
    {
        std::lock_guard lock(pipeline.LoadMutex);
        if (request->Released) return Result<void>::Failure("resource.load_stale", "The acquisition was released.");
        alreadyJoined = request->Entry != nullptr;
    }
    if (alreadyJoined) return awaitEntry();
    auto preparation = pipeline.BeginSourcePreparation();
    if (!preparation) return Result<void>::Failure(preparation.GetError());
    PumpScopedLoads();
    std::shared_ptr<const DataCatalogEntry> data;
    std::shared_ptr<detail::ResourceLoadEntry> entry;
    Implementation::ScopedLoadList prepared{pipeline.ScopedLoads.get_allocator()};
    ResourceAddress canonical;
    bool candidateCodec = false;
    try {
        entry = std::allocate_shared<detail::ResourceLoadEntry>(
            detail::ResourceMetadataAllocator<detail::ResourceLoadEntry>(_metadataMemory), _metadataMemory.get());
        entry->Policy = request->Policy;
        Implementation::PreparedSourceStamp packagePin;
        std::unique_lock lock(pipeline.PipelineMutex);
        const auto stable = _runtimeTypeByStableType.find(request->StableType);
        if (stable == _runtimeTypeByStableType.end())
            return Result<void>::Failure("resource.data_catalog_type_missing", "No codec is registered for the requested stable type.");
        {
            auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            data = _dataByRuntimeType.at(stable->second);
            if (candidateReload) {
                if (candidateReload->_committed.load(std::memory_order_acquire) || !candidateReload->_codecUpgrade)
                    return Result<void>::Failure("resource.codec_candidate_expired", "The candidate transaction is not preparing.");
                candidateCodec = candidateReload->SelectsCodec(request->StableType);
            }
        }
        const auto selection = std::find_if(pipeline.Config.Representations.begin(), pipeline.Config.Representations.end(),
            [&](const auto& value) { return value.StableType == request->StableType; });
        if (selection == pipeline.Config.Representations.end())
            return Result<void>::Failure("resource.representation_unselected", "The domain has no preselected representation for this type.");
        entry->Key.Domain = _payloadLeaseProviderId;
        entry->Key.DomainGeneration = pipeline.ConfigurationGeneration;
        entry->Key.StableType = request->StableType;
        entry->Key.Representation = selection->Representation;
        entry->Key.Recipe = selection->Recipe;
        auto address = ParseAddress(ResourceAddress(std::string(request->Address)));
        if (!address) return Result<void>::Failure(address.GetError());
        auto package = pipeline.EnsurePackage(address.Value().RelativeSource, false, false, lock);
        if (!package) return Result<void>::Failure(package.GetError());
        packagePin = std::move(package).Value();
        Error error;
        const auto* selected = SelectEntry(*packagePin.Artifact, address.Value(), request->StableType, error);
        if (!selected) return Result<void>::Failure(error);
        entry->Key.Asset = address.Value().RelativeSource.generic_string();
        entry->Key.Subresource = selected->Name;
        canonical = ResourceAddress(std::string(entry->Key.Asset) + "#" + std::string(entry->Key.Subresource));
        lock.unlock();
        prepared.push_back(entry); // capacity/budget prepared before the registry lock
    } catch (...) {
        return Result<void>::Failure("resource.load_preparation_allocation_failed", "Resource preparation metadata admission failed.");
    }
    auto operationDeadline = ResourceLoadPreparationDeadline();
    if (!operationDeadline)
        return Result<void>::Failure(operationDeadline.GetError());
    {
        std::unique_lock lock(pipeline.LoadMutex);
        if (request->Released) return Result<void>::Failure("resource.load_stale", "The acquisition was cancelled before admission.");
        if (std::chrono::steady_clock::now() >= deadline)
            return Result<void>::Failure("resource.load_prepare_timeout", "This scope expired before shared admission.");
        if (request->Entry) { lock.unlock(); return awaitEntry(); }
        if (request->Policy == detail::ResourceLoadPolicy::SharedReadOnly) {
            for (const auto& candidate : pipeline.ScopedLoads) {
                if (candidate->Policy != request->Policy || candidate->Key != entry->Key) continue;
                if (candidate->Phase == detail::ResourceLoadPhase::Retiring)
                    return Result<void>::Failure("resource.load_retiring", "The prior shared identity is still draining.");
                if (candidateCodec && candidate->PreparationAuthority.lock() != candidateAuthority) {
                    auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
                    auto authority = candidateReload->CandidateLoadAuthority(candidate->Resource);
                    if (!authority) return Result<void>::Failure(authority.GetError());
                }
                request->Entry = candidate;
                ++candidate->Holdings;
                lock.unlock();
                if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                    hook(resource_manager_test::PipelineLifecyclePhase::ScopedLoadJoined);
                return awaitEntry();
            }
        }
        if (pipeline.ScopedLoads.size() >= Implementation::MaximumScopedLoads)
            return Result<void>::Failure("resource.load_capacity", "The bounded scoped load registry is full.");
        entry->Holdings = 1;
        if (candidateCodec) entry->PreparationAuthority = candidateAuthority;
        // This is the operation's fixed Host budget, never the first scope's
        // remaining deadline. Joining requests cannot renew it.
        entry->OperationDeadline = entry->Policy == detail::ResourceLoadPolicy::SharedReadOnly
            ? operationDeadline.Value() : deadline;
        request->Entry = entry;
        static_cast<void>(entry->Work.TryBeginExecution());
        pipeline.ScopedLoads.splice(pipeline.ScopedLoads.end(), prepared);
    }
    auto loaded = [&]() -> Result<ResourceSlotHandle> {
        try {
            ScopedLoadCancellationGuard sharedCancellation(entry->Work, entry->OperationDeadline,
                entry->Policy == detail::ResourceLoadPolicy::SharedReadOnly);
            if (candidateCodec) return candidateReload->PrepareNewCodecLoad(*this, entry, canonical);
            return pipeline.LoadManaged(canonical, *data,
                request->Policy == detail::ResourceLoadPolicy::Independent, entry);
        } catch (...) {
            return Result<ResourceSlotHandle>::Failure("resource.load_preparation_failed",
                "Resource preparation failed before publication.");
        }
    }();
    bool requesterReleased = false;
    {
        std::lock_guard lock(pipeline.LoadMutex);
        if (loaded) {
            entry->Resource = loaded.Value();
            auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            const auto* resource = _resources.Get(entry->Resource);
            if (resource != nullptr && resource->Payload) entry->Versions = resource->Payload->LoadLifetime;
        }
        static_cast<void>(entry->Work.TryFinish(loaded ? WorkOutcome::Succeeded : WorkOutcome::Failed));
        static_cast<void>(entry->Work.ConfirmExecutionExited());
        entry->Phase = loaded && !entry->Work.IsCancellationRequested()
            ? (candidateCodec ? detail::ResourceLoadPhase::Preparing : detail::ResourceLoadPhase::Live)
            : detail::ResourceLoadPhase::Retiring;
        requesterReleased = request->Released;
        pipeline.LoadWake.notify_all();
    }
    pipeline.DrainDeferredBudgetReleases();
    if (!loaded) return Result<void>::Failure(loaded.GetError());
    if (requesterReleased) return Result<void>::Failure("resource.load_cancelled", "This acquisition was cancelled while shared preparation completed.");
    if (std::chrono::steady_clock::now() >= deadline)
        return Result<void>::Failure("resource.load_prepare_timeout", "This scope expired while the shared operation completed.");
    if (entry->Work.IsCancellationRequested()) return Result<void>::Failure("resource.load_cancelled", "No holder remains for the prepared resource.");
    return Result<void>::Success();
}

Result<TyeAbiResourceLoadResultV1> ResourceManager::ResolveScopedLoad(
    const std::shared_ptr<detail::ResourceLoadRequest>& request) {
    using Output = TyeAbiResourceLoadResultV1;
    if (!request) return Result<Output>::Failure("resource.load_stale", "Missing resource acquisition.");
    auto admitted = BeginConfigurationOperation(request->ConfigurationAuthority);
    if (!admitted) return Result<Output>::Failure(admitted.GetError());
    std::lock_guard lock(_implementation->LoadMutex);
    if (request->Released) return Result<Output>::Failure("resource.load_stale", "The acquisition was released.");
    const auto& entry = request->Entry;
    if (!entry || entry->Phase != detail::ResourceLoadPhase::Live)
        return Result<Output>::Failure("resource.load_not_ready", "Only fully prepared resources may be resolved.");
    auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(entry->Resource);
    if (!resource || !resource->Payload) return Result<Output>::Failure("resource.load_stale", "The prepared resource has retired.");
    Output result{};
    result.StructSize = sizeof(result);
    result.Policy = entry->Policy == detail::ResourceLoadPolicy::SharedReadOnly
        ? TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY : TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
    result.Resource = {entry->Resource.Index, entry->Resource.Generation};
    result.Domain = entry->Key.Domain;
    result.DomainGeneration = entry->Key.DomainGeneration;
    result.Representation = entry->Key.Representation;
    result.Recipe = entry->Key.Recipe;
    result.PayloadRevision = resource->Payload->ContentRevision.load(std::memory_order_acquire);
    return Result<Output>::Success(result);
}

Result<abi::ResourceAccessBindingView> ResourceManager::DeclareScopedNativeAccess(
    const std::shared_ptr<detail::ResourceLoadRequest>& request, LogicalCommandId command,
    const TyeAbiResourceNativeRequestV1& native, ModuleGenerationOwner owner,
    ResourceReloadTransaction* candidate) {
    auto admitted = BeginConfigurationOperation(request ? request->ConfigurationAuthority : nullptr);
    if (!admitted) return Result<abi::ResourceAccessBindingView>::Failure(admitted.GetError());
    auto* declarationCandidate = candidate;
    ResourceSlotHandle handle;
    Revision revision = 0;
    {
        std::lock_guard loadLock(_implementation->LoadMutex);
        auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!request || request->Released || !request->Entry || request->StableType != native.StableType ||
            (request->Entry->Phase != detail::ResourceLoadPhase::Live && !candidate))
            return Result<abi::ResourceAccessBindingView>::Failure("resource.native_not_ready", "Native binding requires a prepared acquisition.");
        handle = request->Entry->Resource;
        // An unrelated codec in the same module transaction still uses its
        // published payload. A selected replacement never falls back to old native data.
        if (candidate && !candidate->SelectsCodec(native.StableType)) candidate = nullptr;
        const auto* resource = _resources.Get(handle);
        const auto payload = candidate ? candidate->PreparedPayload(handle) : (resource ? resource->Payload : nullptr);
        if (!payload || !payload->Value.Interface() || !payload->Value.Interface()->AllowsNative(native.NativeType, owner))
            return Result<abi::ResourceAccessBindingView>::Failure("resource.native_owner_mismatch", "Only the actual codec owner and registered local type may borrow native data.");
        revision = payload->ContentRevision.load(std::memory_order_acquire);
    }
    return DeclarePayloadAccess(abi::ResourceLeaseRequest{
        .StructSize = sizeof(abi::ResourceLeaseRequest),
        .Access = native.Access == TYE_ABI_ACCESS_WRITE ? abi::AccessMode::Write : abi::AccessMode::Read,
        .Type = native.StableType, .Resource = {handle.Index, handle.Generation},
        .ExpectedPayloadRevision = revision, .PayloadSize = native.PayloadSize, .PayloadAlignment = native.PayloadAlignment,
        .Execution = {.CommandHost = command.Host, .CommandSlot = command.Slot, .CommandGeneration = command.Generation}},
        native.NativeType, owner, declarationCandidate, {}, request->ConfigurationAuthority);
}

Result<abi::ResourceAccessBindingView> ResourceManager::DeclareScopedViewAccess(
    const std::shared_ptr<detail::ResourceLoadRequest>& request, LogicalCommandId command,
    const TyeAbiResourceViewRequestV1& view, ResourceReloadTransaction* candidate) {
    auto admitted = BeginConfigurationOperation(request ? request->ConfigurationAuthority : nullptr);
    if (!admitted) return Result<abi::ResourceAccessBindingView>::Failure(admitted.GetError());
    auto* declarationCandidate = candidate;
    ResourceSlotHandle handle;
    Revision revision = 0;
    std::uint32_t size = 0, alignment = 0;
    {
        std::lock_guard loadLock(_implementation->LoadMutex);
        auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!request || request->Released || !request->Entry || request->StableType != view.StableType ||
            (request->Entry->Phase != detail::ResourceLoadPhase::Live && !candidate))
            return Result<abi::ResourceAccessBindingView>::Failure("resource.view_not_ready", "View binding requires a prepared acquisition.");
        handle = request->Entry->Resource;
        if (candidate && !candidate->SelectsCodec(view.StableType)) candidate = nullptr;
        const auto* resource = _resources.Get(handle);
        const auto payload = candidate ? candidate->PreparedPayload(handle) : (resource ? resource->Payload : nullptr);
        const auto* codec = payload ? payload->Value.Interface() : nullptr;
        if (!codec || !codec->View(view.Key) || codec->Size() > UINT32_MAX || codec->Alignment() > UINT32_MAX)
            return Result<abi::ResourceAccessBindingView>::Failure("resource.view_unavailable", "The selected representation does not provide this stable view contract.");
        revision = payload->ContentRevision.load(std::memory_order_acquire);
        size = static_cast<std::uint32_t>(codec->Size()); alignment = static_cast<std::uint32_t>(codec->Alignment());
    }
    return DeclarePayloadAccess(abi::ResourceLeaseRequest{
        .StructSize = sizeof(abi::ResourceLeaseRequest), .Access = abi::AccessMode::Read,
        .Type = view.StableType, .Resource = {handle.Index, handle.Generation}, .ExpectedPayloadRevision = revision,
        .PayloadSize = size, .PayloadAlignment = alignment,
        .Execution = {.CommandHost = command.Host, .CommandSlot = command.Slot, .CommandGeneration = command.Generation}},
        nullptr, {}, declarationCandidate, view.Key, request->ConfigurationAuthority);
}

Result<std::shared_ptr<const ResourceAccessProof>> ResourceManager::CaptureScopedAccessProof(
    const std::shared_ptr<detail::ResourceLoadRequest>& request, LogicalCommandId command,
    ModuleGenerationOwner consumer, CommandAccessMode mode, const TyeAbiResourceNativeRequestV1& native,
    const TyeAbiResourceViewRequestV1& view, ResourceReloadTransaction* candidate,
    std::shared_ptr<ResourceLoadScope> scope, TyeAbiOpaqueHandle acquisition,
    const CommandAccessDeclaration* preparedAccess) try {
    using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
    if (!command.IsValid() || !consumer.IsValid() ||
        (mode != CommandAccessMode::Read && mode != CommandAccessMode::Write))
        return Output::Failure("resource.access_source_invalid", "A real Command and declared access mode are required.");
    auto access = PrepareScopedLoadAccess(request, command, mode, candidate, preparedAccess);
    if (!access) return Output::Failure(access.GetError());
    access.Value().Mode = mode;
    auto captured = CaptureAccessProofVersion(std::move(access).Value(), consumer, native.NativeType,
        native.Access == TYE_ABI_ACCESS_WRITE ? CommandAccessMode::Write : CommandAccessMode::Read,
        view.Key, candidate);
    if (captured) {
        // CaptureAccessProofVersion has just allocated this unpublished proof.
        auto proof = std::const_pointer_cast<ResourceAccessProof>(captured.Value());
        proof->_sourceScope = std::move(scope); proof->_acquisition = acquisition;
    }
    return captured;
} catch (...) {
    return Result<std::shared_ptr<const ResourceAccessProof>>::Failure(
        "resource.access_proof_allocation_failed", "Acquisition proof preparation failed without publishing an owner.");
}

Result<CommandAccessDeclaration> ResourceManager::PrepareScopedLoadAccess(
    const std::shared_ptr<detail::ResourceLoadRequest>& request, LogicalCommandId command, CommandAccessMode access,
    ResourceReloadTransaction* candidateReload, const CommandAccessDeclaration* preparedAccess) {
    if (candidateReload && !candidateReload->DisableNoAction(resource_manager_test::ReloadDisableReason::ScopedLoadAccess))
        return Result<CommandAccessDeclaration>::Failure("resource.codec_candidate_expired", "Candidate publication has been claimed.");
    auto admitted = BeginConfigurationOperation(request ? request->ConfigurationAuthority : nullptr);
    if (!admitted) return Result<CommandAccessDeclaration>::Failure(admitted.GetError());
    std::shared_ptr<detail::ResourceLoadEntry> entry;
    const auto ready = [&](const std::shared_ptr<detail::ResourceLoadEntry>& value) {
        if (!value) return false;
        if (value->Phase == detail::ResourceLoadPhase::Live) return true;
        if (!candidateReload || value->Phase != detail::ResourceLoadPhase::Preparing) return false;
        auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        auto authority = candidateReload->CandidateLoadAuthority(value->Resource);
        return authority && value->PreparationAuthority.lock() == authority.Value();
    };
    {
        std::lock_guard lock(_implementation->LoadMutex);
        if (!request || request->Released || !ready(request->Entry))
            return Result<CommandAccessDeclaration>::Failure("resource.load_not_ready", "Access requires a prepared acquisition.");
        entry = request->Entry;
        if (access == CommandAccessMode::Write && entry->Policy == detail::ResourceLoadPolicy::SharedReadOnly)
            return Result<CommandAccessDeclaration>::Failure("resource.read_only", "A readonly acquisition cannot declare write access.");
        if (preparedAccess) {
            const CommandAccessKey key{ResourceCommandAccessDomain, _payloadLeaseProviderId,
                (std::uint64_t(entry->Resource.Index) << 32) | entry->Resource.Generation, request->StableType};
            if (preparedAccess->Command != command || preparedAccess->Key != key || !preparedAccess->Layout.IsValid() ||
                !preparedAccess->Layout.Validate(preparedAccess->Layout.Context, key, preparedAccess->Layout.Revision))
                return Result<CommandAccessDeclaration>::Failure("resource.layout_changed", "The original source access proof is no longer current.");
            auto reused = *preparedAccess; reused.Mode = access;
            return Result<CommandAccessDeclaration>::Success(std::move(reused));
        }
    }
    struct EvidenceLifetime final {
        std::shared_ptr<detail::ResourceLoadBindingPin> Holding;
        std::shared_ptr<const detail::ResourceLayoutProofState> Proof;
        std::shared_ptr<std::atomic<bool>> CandidateAuthority;
        std::shared_ptr<const ResourceConfigurationAuthority> ConfigurationAuthority;
        CommandAccessKey Key;
    };
    auto pin = std::allocate_shared<detail::ResourceLoadBindingPin>(
        detail::ResourceMetadataAllocator<detail::ResourceLoadBindingPin>(_metadataMemory), entry);
    auto lifetime = std::allocate_shared<EvidenceLifetime>(detail::ResourceMetadataAllocator<EvidenceLifetime>(_metadataMemory));
    {
        std::lock_guard lock(_implementation->LoadMutex);
        if (request->Released || !ready(entry))
            return Result<CommandAccessDeclaration>::Failure("resource.load_stale", "The acquisition retired while its proof was prepared.");
        pin->Arm();
    }
    auto proof = CaptureLayoutProofUntyped(request->StableType, entry->Resource, request->ConfigurationAuthority);
    if (!proof) return Result<CommandAccessDeclaration>::Failure(proof.GetError());
    lifetime->Holding = std::move(pin);
    lifetime->Proof = proof.Value().Lifetime;
    lifetime->ConfigurationAuthority = request->ConfigurationAuthority;
    if (candidateReload) {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (candidateReload->_committed.load(std::memory_order_acquire) || !candidateReload->_codecUpgrade)
            return Result<CommandAccessDeclaration>::Failure("resource.codec_candidate_expired", "Candidate access cannot use published-provider fallback.");
        if (candidateReload->SelectsCodec(request->StableType)) {
            auto authority = candidateReload->CandidateLoadAuthority(entry->Resource);
            if (!authority) return Result<CommandAccessDeclaration>::Failure(authority.GetError());
            lifetime->CandidateAuthority = std::move(authority).Value();
        }
    }
    const auto key = CommandAccessKey{ResourceCommandAccessDomain, _payloadLeaseProviderId,
        (std::uint64_t(entry->Resource.Index) << 32) | entry->Resource.Generation, request->StableType};
    lifetime->Key = key;
    return Result<CommandAccessDeclaration>::Success({command, key, access, "prepared-resource",
        CommandAccessLayoutEvidence{
            MakeResourceLayoutRevision(proof.Value().Identity), lifetime.get(),
            [](const void* context, CommandAccessKey expected, std::uint64_t revision) noexcept {
                const auto* evidence = static_cast<const EvidenceLifetime*>(context);
                return evidence && evidence->Key == expected &&
                    (!evidence->ConfigurationAuthority || !evidence->ConfigurationAuthority->IsCancellationRequested()) &&
                    (!evidence->CandidateAuthority || evidence->CandidateAuthority->load(std::memory_order_acquire)) &&
                    evidence->Proof->Revision.load(std::memory_order_acquire) == revision;
            },
            [](const void* context, CommandAccessKey expected, std::uint64_t revision) noexcept {
                const auto* evidence = static_cast<const EvidenceLifetime*>(context);
                return evidence && evidence->Key == expected &&
                    (!evidence->ConfigurationAuthority || !evidence->ConfigurationAuthority->IsCancellationRequested()) &&
                    (!evidence->CandidateAuthority || evidence->CandidateAuthority->load(std::memory_order_acquire)) &&
                    const_cast<detail::ResourceLayoutProofState*>(evidence->Proof.get())->TryClaim(revision);
            },
            [](const void* context) noexcept {
                const auto* evidence = static_cast<const EvidenceLifetime*>(context);
                const_cast<detail::ResourceLayoutProofState*>(evidence->Proof.get())->ReleaseClaim();
            }, std::move(lifetime)}});
}

Result<void> ResourceManager::ReleaseScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request) {
    auto cancelled = CancelScopedLoad(request);
    if (!cancelled) return Result<void>::Failure("resource.load_stale", "The acquisition is absent or was already released.");
    PumpScopedLoads();
    return Result<void>::Success();
}

bool ResourceManager::CancelScopedLoad(const std::shared_ptr<detail::ResourceLoadRequest>& request) noexcept {
    if (!request) return false;
    {
        std::lock_guard lock(_implementation->LoadMutex);
        if (request->Released) return false;
        request->Released = true;
        request->Work.RequestCancellation();
        if (request->Entry && --request->Entry->Holdings == 0) {
            request->Entry->Phase = detail::ResourceLoadPhase::Retiring;
            request->Entry->Work.RequestCancellation();
        }
        _implementation->LoadWake.notify_all();
    }
    return true;
}

void ResourceManager::PumpScopedLoads() {
    auto& pipeline = *_implementation;
    Implementation::ScopedLoadList retired{pipeline.ScopedLoads.get_allocator()};
    std::unique_lock lock(pipeline.LoadMutex);
    for (auto it = pipeline.ScopedLoads.begin(); it != pipeline.ScopedLoads.end();) {
        const auto entry = *it;
        if (entry->Phase != detail::ResourceLoadPhase::Retiring || entry->Holdings != 0 ||
            entry->Bindings != 0 || entry->RemovalInProgress || !entry->Work.IsExecutionSettled()) { ++it; continue; }
        if (!entry->IdentityReleased) {
            // Reserve physical removal under the registry owner; callbacks and
            // payload/code-pin destructors run after dropping that lock.
            entry->RemovalInProgress = true;
            lock.unlock();
            auto released = entry->Resource.IsValid() ? ReleaseSlot(entry->Resource, true) : Result<void>::Success();
            lock.lock();
            entry->RemovalInProgress = false;
            if (!released) { ++it; continue; }
            entry->IdentityReleased = true;
        }
        if (!entry->Versions.expired()) { ++it; continue; }
        auto completed = it++;
        retired.splice(retired.end(), pipeline.ScopedLoads, completed);
    }
    lock.unlock();
}
} // namespace tye
