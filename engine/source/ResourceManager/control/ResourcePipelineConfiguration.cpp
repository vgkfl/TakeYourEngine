#include "ResourcePipelinePrivate.hpp"

namespace tye {
auto ResourceManager::Implementation::SameCatalogConfiguration(
        const std::vector<ResourceDataCatalogManifest>& left,
        const std::vector<ResourceDataCatalogManifest>& right) -> bool {
        if (left.size() != right.size()) {
            return false;
        }
        for (std::size_t index = 0; index < left.size(); ++index) {
            if (left[index].CatalogId != right[index].CatalogId ||
                left[index].BuildId != right[index].BuildId ||
                left[index].LibraryPath != right[index].LibraryPath) {
                return false;
            }
        }
        return true;
    }

auto ResourceManager::Implementation::LoadCatalog(
        const ResourceDataCatalogManifest& manifest) -> Result<std::shared_ptr<CatalogState>> {
        auto library = resource_service::DynamicLibrary::Open(
            manifest.LibraryPath);
        if (!library) {
            return Result<std::shared_ptr<CatalogState>>::Failure(
                "resource.catalog_open_failed", library.GetError().Message());
        }
        auto symbol = library.Value().FindSymbol(
            ResourceDataCatalogEntryPoint);
        if (!symbol) {
            return Result<std::shared_ptr<CatalogState>>::Failure(
                "resource.catalog_entry_missing", symbol.GetError().Message());
        }
        TyeGetResourceCatalogV1 entry = nullptr;
        void* rawSymbol = symbol.Value();
        static_assert(sizeof(entry) == sizeof(rawSymbol));
        std::memcpy(&entry, &rawSymbol, sizeof(entry));
        if (entry == nullptr) {
            return Result<std::shared_ptr<CatalogState>>::Failure(
                "resource.catalog_entry_invalid",
                "The Data Catalog entry point resolved to null.");
        }
        TyeResourceCatalogV1 interface{};
        interface.StructSize = sizeof(interface);
        ResourceModuleError error{};
        if (entry(&interface, &error) == 0) {
            return Result<std::shared_ptr<CatalogState>>::Failure(
                ErrorCode(error, "resource.catalog_entry_failed"),
                ErrorMessage(error, "The Data Catalog entry point failed."));
        }
        if (interface.StructSize < sizeof(interface) || interface.InterfaceVersion != TYE_RESOURCE_CATALOG_VERSION ||
            interface.ContractHash != TYE_RESOURCE_CATALOG_HASH || interface.Reserved != 0 || interface.Release == nullptr) {
            return Result<std::shared_ptr<CatalogState>>::Failure("resource.catalog_contract_invalid",
                "The catalog returned an unnegotiated C ownership table.");
        }
        struct PendingCatalog final {
            TyeResourceCatalogV1& Api;
            ~PendingCatalog() {
                if (Api.Release != nullptr) {
                    if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                        hook(resource_manager_test::PipelineLifecyclePhase::CatalogOwnerReleasing);
                    Api.Release(Api.Context);
                }
            }
        } pending{interface};
        try {
            if (InjectResourceConfigurationFailure("catalog_metadata")) throw std::bad_alloc();
            if (!resource_boundary::Text(interface.CatalogId) || !resource_boundary::Text(interface.BuildId) ||
                !resource_boundary::Array(interface.Entries, interface.EntryCount)) {
                return Result<std::shared_ptr<CatalogState>>::Failure("resource.catalog_metadata_invalid",
                    "The catalog returned an invalid metadata range.");
            }
            if (resource_boundary::View(interface.CatalogId) != manifest.CatalogId ||
                resource_boundary::View(interface.BuildId) != manifest.BuildId || interface.EntryCount == 0) {
                return Result<std::shared_ptr<CatalogState>>::Failure("resource.catalog_manifest_mismatch",
                    "The catalog identity does not match its manifest or has no entries.");
            }
            auto state = std::make_shared<CatalogState>(std::move(library.Value()), interface);
            interface = {};
            return Result<std::shared_ptr<CatalogState>>::Success(std::move(state));
        } catch (...) {
            return Result<std::shared_ptr<CatalogState>>::Failure("resource.catalog_allocation_failed",
                "ResourceManager could not retain the loaded Data Catalog.");
        }
    }

auto ResourceManager::Implementation::LoadObject(
        const ResourceAddress& rawAddress,
        const ResourceManager::DataCatalogEntry& binding,
        bool managedView,
        PreparedSourceStamp* preparedSource) -> Result<detail::ErasedResourceValue> {
        PreparedSourceStamp previousStamp;
        // Borrowed packages may outlive a replacement made while decoding.
        // Release their final Artifact/budget owners after the pipeline lock.
        PreparedSourceStamp packagePin;
        PreparedSourceStamp replacementPin;
        std::unique_lock lock(PipelineMutex);
        if (binding.Interface == nullptr || !binding.CatalogLease) {
            return Result<detail::ErasedResourceValue>::Failure(
                "resource.catalog_entry_unavailable",
                "The requested Data Catalog entry is unavailable.");
        }
        const auto& data = *binding.Interface;
        auto parsed = ParseAddress(rawAddress);
        if (!parsed) {
            return Result<detail::ErasedResourceValue>::Failure(parsed.GetError());
        }
        const auto captureSource = [&](const PreparedSourceStamp& selected) {
            if (preparedSource == nullptr) return true;
            const auto& key = selected.Artifact->SourcePath;
            const auto observed = Observed.find(key);
            const auto published = ActiveArtifacts.find(key);
            const auto budget = ActiveBudgets.find(key);
            if (observed == Observed.end() || !observed->second.Exists ||
                observed->second.Hash != selected.Artifact->SourceHash || published == ActiveArtifacts.end() ||
                published->second != selected.Artifact || budget == ActiveBudgets.end() ||
                budget->second != selected.Budget || observed->second.Generation != selected.ObservationGeneration ||
                ConfigurationGeneration != selected.Configuration)
                return false;
            previousStamp = std::move(*preparedSource);
            *preparedSource = selected;
            return true;
        };
        auto package = EnsurePackage(
            parsed.Value().RelativeSource, false, managedView, lock);
        if (!package) {
            return Result<detail::ErasedResourceValue>::Failure(package.GetError());
        }
        packagePin = std::move(package).Value();
        Error selectionError;
        const auto* entry = SelectEntry(
            *packagePin.Artifact, parsed.Value(), binding.StableType, selectionError);
        if (entry == nullptr) {
            return Result<detail::ErasedResourceValue>::Failure(selectionError);
        }
        if (!captureSource(packagePin)) {
            return Result<detail::ErasedResourceValue>::Failure("resource.prepare_superseded",
                "The selected source package no longer matches the published source version.");
        }
        lock.unlock();
        auto value = [&] {
            ResourceStartupTiming timing("decode", entry->Name.c_str());
            return DeserializeEntry(*entry, data, binding.RuntimeType, binding.CatalogLease);
        }();
        if (value || entry->SchemaVersion == data.Schema().Version) {
            return value;
        }

        lock.lock();
        auto reimported = EnsurePackage(
            parsed.Value().RelativeSource, true, managedView, lock);
        if (!reimported) {
            return Result<detail::ErasedResourceValue>::Failure(reimported.GetError());
        }
        replacementPin = std::move(reimported).Value();
        entry = SelectEntry(
            *replacementPin.Artifact, parsed.Value(), binding.StableType, selectionError);
        if (entry == nullptr) {
            return Result<detail::ErasedResourceValue>::Failure(selectionError);
        }
        if (!captureSource(replacementPin)) {
            return Result<detail::ErasedResourceValue>::Failure("resource.prepare_superseded",
                "The selected replacement package no longer matches the published source version.");
        }
        lock.unlock();
        return DeserializeEntry(
            *entry, data, binding.RuntimeType, binding.CatalogLease);
    }

auto ResourceManager::Implementation::LoadManaged(
        const ResourceAddress& rawAddress,
        const ResourceManager::DataCatalogEntry& data,
        bool independent,
        const std::shared_ptr<detail::ResourceLoadEntry>& scoped) -> Result<ResourceSlotHandle> {
        auto parsed = ParseAddress(rawAddress);
        if (!parsed) {
            return Result<ResourceSlotHandle>::Failure(parsed.GetError());
        }
        const auto key = independent ? std::string{} : scoped != nullptr
            ? ScopedLoadKey(scoped->Key)
            : ResourceManager::ManagedKey(parsed.Value().Canonical, data.StableType);
        PreparedSourceStamp preparedSource;
        // Keep the prepared object and its charge alive until both admission
        // locks have left scope, including duplicate and rollback exits.
        std::shared_ptr<BudgetReservation> preparedPayloadBudget;
        std::shared_ptr<detail::ManagedResourcePayload> payload;
        std::unique_lock pipelineLock(PipelineMutex);
        const auto configurationGeneration = ConfigurationGeneration;
        if (scoped != nullptr && scoped->Key.DomainGeneration != configurationGeneration)
            return Result<ResourceSlotHandle>::Failure("resource.configuration_changed",
                "The scoped requirement belongs to a superseded resource domain.");
        const auto sourceKey = parsed.Value().RelativeSource.generic_string();
        {
            auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            const auto existing = Owner._managedByAddress.find(key);
            if (!independent && existing != Owner._managedByAddress.end()) {
                const auto* resource = Owner._resources.Get(existing->second);
                if (resource != nullptr && resource->Type == data.StableType &&
                    resource->Payload != nullptr) {
                    return Result<ResourceSlotHandle>::Success(existing->second);
                }
                Owner._managedByAddress.erase(existing);
            }
        }

        // A pending source has no single managed view until its package and
        // captured Handle set are published together. Existing Handles above
        // continue to point at the old view; new Handles must wait.
        if (!independent && Pending.contains(sourceKey)) {
            return Result<ResourceSlotHandle>::Failure(
                "resource.source_update_pending",
                "The source has a pending update and cannot create a new managed Handle.");
        }

        std::uint64_t membershipGeneration = 0;
        if (!independent) {
            auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            auto generationReady = Owner.EnsureManagedMembershipGeneration(
                sourceKey);
            if (!generationReady) {
                return Result<ResourceSlotHandle>::Failure(generationReady.GetError());
            }
            auto generation = Owner.RequireManagedMembershipGeneration(
                sourceKey);
            if (!generation) {
                return Result<ResourceSlotHandle>::Failure(generation.GetError());
            }
            membershipGeneration = generation.Value();
        }

        pipelineLock.unlock();
        auto value = LoadObject(rawAddress, data, !independent, independent ? nullptr : &preparedSource);
        if (!value) {
            return Result<ResourceSlotHandle>::Failure(value.GetError());
        }
        auto payloadBudget = ReserveManagedPayloadBudget(
            value.Value(),
            parsed.Value().Canonical,
            sourceKey,
            key,
            membershipGeneration);
        if (!payloadBudget) {
            return Result<ResourceSlotHandle>::Failure(payloadBudget.GetError());
        }
        preparedPayloadBudget = std::move(payloadBudget).Value();
        try {
            payload = detail::ManagedResourcePayload::Create(
                std::move(value.Value()),
                parsed.Value().Canonical,
                sourceKey,
                key,
                data.CatalogLease,
                preparedPayloadBudget);
        } catch (...) {
            return Result<ResourceSlotHandle>::Failure(
                "resource.managed_handle_allocation_failed",
                "ResourceManager could not retain the managed payload.");
        }
        if (payload->Budget != nullptr) {
            std::uint64_t actualBytes =
                sizeof(detail::ManagedResourcePayload);
            const auto addActual = [&](std::size_t bytes) noexcept {
                if (bytes >
                    std::numeric_limits<std::uint64_t>::max() - actualBytes) {
                    return false;
                }
                actualBytes += static_cast<std::uint64_t>(bytes);
                return true;
            };
            if (!addActual(payload->Value.Storage().Size) ||
                !addActual(payload->Address.capacity()) ||
                !addActual(payload->SourceKey.capacity()) ||
                !addActual(payload->ManagedAddressKey.capacity())) {
                return Result<ResourceSlotHandle>::Failure(
                    "resource.budget_charge_overflow",
                    "Managed payload storage exceeded the budget value range.");
            }
            auto resized = payload->Budget->Resize(actualBytes);
            if (!resized) {
                return Result<ResourceSlotHandle>::Failure(resized.GetError());
            }
        }
        payload->SourceDetached.store(independent, std::memory_order_relaxed);
        if (scoped != nullptr) {
            try {
                payload->LoadLifetime = std::allocate_shared<detail::ResourceLoadLifetime>(
                    detail::ResourceMetadataAllocator<detail::ResourceLoadLifetime>(Owner._metadataMemory));
            } catch (...) {
                return Result<ResourceSlotHandle>::Failure("resource.load_lifetime_allocation_failed",
                    "The resource version lifetime could not be prepared.");
            }
        }
        if (!independent) {
            if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
                hook(resource_manager_test::PipelineLifecyclePhase::SourceFollowerPrepared);
        }
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(resource_manager_test::PipelineLifecyclePhase::SourceInstancePrepared);
        pipelineLock.lock();
        if (scoped != nullptr && (Lifecycle.IsCancellationRequested() || scoped->Work.IsCancellationRequested() ||
            std::chrono::steady_clock::now() >= ScopedLoadDeadline)) {
            pipelineLock.unlock();
            return Result<ResourceSlotHandle>::Failure("resource.load_cancelled",
                "Scoped preparation cancelled or exceeded its Host deadline before instance admission.");
        }
        if (configurationGeneration != ConfigurationGeneration) {
            return Result<ResourceSlotHandle>::Failure("resource.configuration_changed",
                "The resource domain changed while the instance was being prepared.");
        }
        if (!independent && Pending.contains(sourceKey)) {
            return Result<ResourceSlotHandle>::Failure(
                "resource.source_update_pending",
                "The source acquired a pending update while its managed Handle was prepared.");
        }
        if (!independent) {
            const auto observed = Observed.find(sourceKey);
            const auto published = ActiveArtifacts.find(sourceKey);
            if (!preparedSource.Artifact || preparedSource.Configuration != ConfigurationGeneration ||
                observed == Observed.end() || !observed->second.Exists ||
                observed->second.Generation != preparedSource.ObservationGeneration ||
                published == ActiveArtifacts.end() || published->second != preparedSource.Artifact) {
                pipelineLock.unlock();
                return Result<ResourceSlotHandle>::Failure("resource.prepare_superseded",
                    "The decoded source version changed before source-following registration.");
            }
        }
        auto lock = ::tye::detail::LockResourceMutex(Owner._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto currentBinding = Owner._dataByRuntimeType.find(data.RuntimeType);
        if (Owner._codecReloadReservation)
            return Result<ResourceSlotHandle>::Failure("resource.reload_publication_locked", "Codec publication owns instance admission.");
        if (currentBinding == Owner._dataByRuntimeType.end() || currentBinding->second.get() != &data) {
            return Result<ResourceSlotHandle>::Failure("resource.prepare_superseded",
                "The selected codec owner changed before resource registration.");
        }
        const auto repeated = Owner._managedByAddress.find(key);
        if (!independent && repeated != Owner._managedByAddress.end() &&
            Owner._resources.Get(repeated->second) != nullptr &&
            Owner._resources.Get(repeated->second)->Payload != nullptr) {
            return Result<ResourceSlotHandle>::Success(repeated->second);
        }
        ResourceSlotHandle handle;
        try {
            // Emplace prepares the retirement capacity transactionally.
            auto layoutProof =
                std::allocate_shared<detail::ResourceLayoutProofState>(
                    detail::ResourceMetadataAllocator<detail::ResourceLayoutProofState>(
                        Owner._metadataMemory));
            // Retain the local owner across Emplace failure and Erase rollback.
            handle = Owner._resources.Emplace(Resource{
                data.StableType,
                {},
                1,
                ResourceTransition::Ready,
                std::nullopt,
                std::nullopt,
                payload,
                std::move(layoutProof),
            });
        } catch (const detail::ResourceMetadataBudgetExceeded&) {
            return Result<ResourceSlotHandle>::Failure(
                "resource.metadata_budget_exhausted",
                "Managed Resource metadata exceeded the shared Resource budget before allocation.");
        } catch (...) {
            return Result<ResourceSlotHandle>::Failure(
                "resource.managed_handle_allocation_failed",
                "ResourceManager could not retain the managed Handle index.");
        }
        if (auto* installed = Owner._resources.Get(handle);
            installed != nullptr && installed->Payload != nullptr) {
            installed->ScopedAcquisition = scoped != nullptr;
            installed->LoadPolicy = scoped == nullptr ? detail::ResourceLoadPolicy::Independent : scoped->Policy;
            installed->Payload->InstanceId = ResourceInstanceId{
                (static_cast<std::uint64_t>(handle.Generation) << 32u) |
                static_cast<std::uint64_t>(handle.Index) + 1u};
            installed->Payload->Origin = ResourceInstanceOrigin::Source;
            if (!Owner.RefreshLayoutProofLocked(
                    data.StableType, handle, *installed)) {
                static_cast<void>(Owner._resources.Erase(handle));
                return Result<ResourceSlotHandle>::Failure(
                    "resource.layout_proof_initialization_failed",
                    "ResourceManager could not initialize the managed Handle layout proof.");
            }
        }
        try {
            if (!independent) Owner._managedByAddress.insert_or_assign(key, handle);
        } catch (...) {
            static_cast<void>(Owner._resources.Erase(handle));
            return Result<ResourceSlotHandle>::Failure(
                "resource.managed_handle_allocation_failed",
                "ResourceManager could not retain the managed Handle index.");
        }
        if (!independent && !Owner.BumpManagedMembershipGeneration(sourceKey)) {
            Owner._managedByAddress.erase(key);
            static_cast<void>(Owner._resources.Erase(handle));
            return Result<ResourceSlotHandle>::Failure(
                "resource.membership_generation_invariant_broken",
                "The managed source generation table is inconsistent.");
        }
        Events.EmitKernel([&] {
            return Event::Create(
                Severity::Info,
                DiagnosticPhase::Construct,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.resource.pipeline")),
                "resource.managed_loaded",
                "ResourceManager installed a managed runtime payload.",
                {});
        });
        return Result<ResourceSlotHandle>::Success(handle);
    }

ResourceManager::ResourceManager(EventLog& events, BudgetLedger* budget,
    ResourceLoadPreparationPolicy loadPreparation)
    : _events(events),
      _reloadBudget(budget),
      _metadataMemory(std::make_shared<detail::ResourceMetadataMemory>(budget)),
      _hostProviderState(
          std::make_shared<detail::ResourceHostProviderState>()),
      _payloadLeaseProviderId(AllocatePayloadLeaseProviderId()),
      _resources(_metadataMemory.get()),
      _implementation(std::make_unique<Implementation>(*this, events, budget)) {
    _hostProviderState->Resources = this;
    _implementation->LoadPreparation = loadPreparation;
}

ResourceManager::ResourceManager(
    EventLog& events,
    ResourceManagerConfig config,
    BudgetLedger* budget,
    std::span<const LocalCodecSelection> localCodecs,
    ResourceLoadPreparationPolicy loadPreparation)
    : ResourceManager(events, budget, loadPreparation) {
    for (const auto& selection : localCodecs) {
        if (!selection.Data || selection.StableType == 0 || selection.Data->Type() != selection.StableType) {
            _implementation->ConfigurationError = Error{"resource.native_codec_invalid",
                "The local codec does not describe the registered stable type."};
            return;
        }
        auto registered = RegisterLocalCodecUntyped(selection.Data, selection.Runtime, selection.NativeType);
        if (!registered) {
            _implementation->ConfigurationError = registered.GetError();
            return;
        }
    }
    auto configured = Configure(std::move(config));
    if (!configured) {
        _implementation->ConfigurationError = configured.GetError();
        _events.EmitKernel([&] {
            return Event::Create(
                Severity::RecoverableError,
                DiagnosticPhase::Load,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.resource.pipeline")),
                configured.GetError().Code(),
                configured.GetError().Message(),
                {});
        });
    }
}

ResourceManager::~ResourceManager() {
    auto provider = _hostProviderState;
    std::array<
        ResourceReloadHostTransaction*,
        detail::ResourceHostProviderState::MaximumReloadTransactions>
        retainedTransactions{};
    std::size_t retainedCount = 0;
    ResourceReloadHostTransaction* ownerLostTransaction = nullptr;
    if (provider != nullptr) {
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        provider->Lifecycle =
            detail::ResourceHostProviderLifecycle::Draining;
        provider->Wake.notify_all();
        provider->Wake.wait(
            lock, [&] { return provider->ActiveCalls == 0; });
        // Seal cleanup admission at the same linearization point as the last
        // active call. Draining is not Retired: keep reservations until actual
        // resource destruction finishes, including late rollback handoffs.
        provider->Resources = nullptr;
    }
    _implementation.reset();
    DrainPayloadTokens();
    {
        // Detach the original owners without destroying external payloads or
        // catalog leases beneath the registry mutex. The provider is sealed;
        // no new call can observe or replace these closing records.
        decltype(_resources) resourcesRelease(_metadataMemory.get());
        decltype(_managedByAddress) managedRelease;
        decltype(_managedMembershipGenerations) membershipRelease;
        decltype(_dataByRuntimeType) runtimeRelease;
        decltype(_runtimeTypeByStableType) stableRelease;
        {
            auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            resourcesRelease = std::move(_resources);
            managedRelease.swap(_managedByAddress);
            membershipRelease.swap(_managedMembershipGenerations);
            runtimeRelease.swap(_dataByRuntimeType);
            stableRelease.swap(_runtimeTypeByStableType);
        }
        // Objects return before the last catalog owner. Container capacity and
        // metadata charges then return when this complete local scope exits.
        resourcesRelease = {};
        runtimeRelease.clear();
    }
    if (provider != nullptr) {
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        for (auto& slot : provider->ReloadTransactions) {
            if (slot.Retained != nullptr) {
                retainedTransactions[retainedCount++] = slot.Retained;
            }
            slot = {};
        }
        ownerLostTransaction = provider->OwnerLostTransaction;
        provider->OwnerLostTransaction = nullptr;
        provider->Lifecycle =
            detail::ResourceHostProviderLifecycle::Retired;
        provider->Wake.notify_all();
    }
    for (std::size_t index = 0; index < retainedCount; ++index) {
        ResourceReloadTransaction::Destroy(static_cast<ResourceReloadTransaction*>(retainedTransactions[index]));
    }
    ResourceReloadTransaction::Destroy(static_cast<ResourceReloadTransaction*>(ownerLostTransaction));
}

Result<void> ResourceManager::PreparePipelineShutdown(
    std::chrono::steady_clock::time_point deadline) {
    return _implementation->PrepareShutdown(deadline);
}

Result<void> ResourceManager::Configure(ResourceManagerConfig config) {
    auto prepared = PrepareStartupConfiguration(std::move(config));
    if (!prepared) return Result<void>::Failure(prepared.GetError());
    auto transaction = std::move(prepared).Value();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    auto activated = transaction.ActivateForBind(deadline);
    if (!activated) {
        const auto abortDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        auto aborted = transaction.TryAbort(abortDeadline);
        while (aborted && aborted.Value().RetirementPending && std::chrono::steady_clock::now() < abortDeadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            aborted = transaction.TryAbort(abortDeadline);
        }
        return activated;
    }
    auto committed = transaction.TryCommit(deadline);
    if (!committed) {
        static_cast<void>(transaction.TryAbort(deadline));
        return Result<void>::Failure(committed.GetError());
    }
    while (committed.Value().RetirementPending && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        committed = transaction.TryCommit(deadline);
        if (!committed) break; // The commit is irreversible; retirement is Host-owned.
    }
    return Result<void>::Success();
}

Result<ResourceConfigurationTransaction> ResourceManager::PrepareStartupConfiguration(ResourceManagerConfig config) {
    using Output = Result<ResourceConfigurationTransaction>;
    auto& pipeline = *_implementation;
    Implementation::Activity activity(pipeline);
    if (!activity) return Output::Failure("resource.host_closed", "Resource configuration admission is closed.");
    PumpConfiguration();
    std::shared_ptr<Implementation::ConfigurationSlot> slot;
    std::unique_lock configurationLock(pipeline.ConfigurationMutex, std::try_to_lock);
    if (!configurationLock.owns_lock()) return Output::Failure("resource.configuration_busy", "Another configuration operation is preparing.");
    try {
        slot = std::allocate_shared<Implementation::ConfigurationSlot>(
            detail::ResourceMetadataAllocator<Implementation::ConfigurationSlot>(_metadataMemory));
        std::unique_lock pipelineLock(pipeline.PipelineMutex, std::defer_lock);
        auto resourceLock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!resourceLock.owns_lock()) return Output::Failure("resource.configuration_busy", "Resource admission is busy.");
        if (pipeline.Configuration || _configurationAuthority || _configurationOperations != 0 || _codecReloadReservation)
            return Output::Failure("resource.configuration_busy", "Configuration or admitted Resource work is still in flight.");
        {
            auto providerLock = ::tye::detail::LockResourceMutex(_hostProviderState->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            if (std::any_of(_hostProviderState->ReloadTransactions.begin(), _hostProviderState->ReloadTransactions.end(),
                [](const auto& value) { return value.Reserved || value.Retained || value.Claimed; }))
                return Output::Failure("resource.configuration_busy", "A Resource reload still owns a preparation record.");
        }
        if (pipeline.ConfigurationHighWater > std::numeric_limits<std::uint64_t>::max() - 2)
            return Output::Failure("resource.configuration_generation_exhausted", "Candidate and recovery generations cannot be reserved.");
        const auto generation = pipeline.ConfigurationHighWater + 1;
        slot->RecoveryGeneration = pipeline.ConfigurationHighWater + 2;
        pipeline.ConfigurationHighWater = slot->RecoveryGeneration;
        slot->Authority = std::allocate_shared<ResourceConfigurationAuthority>(
            detail::ResourceMetadataAllocator<ResourceConfigurationAuthority>(_metadataMemory),
            ResourceConfigurationAuthority::ConstructionKey{}, _payloadLeaseProviderId, generation);
        slot->Other.Config = std::move(config);
        slot->OriginalServices = std::atomic_load_explicit(&pipeline.CurrentServices, std::memory_order_acquire);
        _configurationAuthority = slot->Authority;
        pipeline.Configuration = slot;
        // Seal admission before waiting for any pipeline state. An importer
        // already holding PipelineMutex is observed by the operation count
        // above and must receive busy, never cancellation or a blocking wait.
        resourceLock.unlock();
        const bool claimedPipeline = pipelineLock.try_lock();
        static_cast<void>(::tye::detail::AcquireResourceMutex(resourceLock,
            ::tye::resource_manager_test::ResourceMutex::Registry, false));
        if (!claimedPipeline) {
            _configurationAuthority.reset();
            pipeline.Configuration.reset();
            return Output::Failure("resource.configuration_busy", "Pipeline state is busy.");
        }
        auto prepared = pipeline.PrepareConfigurationCandidate(slot->Other.Config, slot->Other,
            pipelineLock, resourceLock);
        if (!prepared || pipeline.Lifecycle.IsCancellationRequested()) {
            _configurationAuthority.reset();
            pipeline.Configuration.reset();
            return prepared ? Output::Failure("resource.host_closed", "Host shutdown ended configuration preparation.")
                : Output::Failure(prepared.GetError());
        }
        auto& services = slot->Other.Services;
        services->MaintenanceWorker = std::move(slot->Other.MaintenanceWorker);
        services->WatcherExited = !slot->Other.Watcher.joinable();
        services->Watcher = std::move(slot->Other.Watcher);
        services->RefreshRequested.store(slot->Other.Config.Updates.Watch, std::memory_order_release);
        slot->CandidateServices = services;
        { std::lock_guard lock(services->MaintenanceMutex); services->RetirementControlled = true; }
        { std::lock_guard lock(slot->OriginalServices->MaintenanceMutex); slot->OriginalServices->RetirementControlled = true; }
        return Output::Success(ResourceConfigurationTransaction(_hostProviderState, slot->Authority));
    } catch (...) {
        // The local slot retains all candidate owners until these Manager locks
        // and the preparation claim are released; no partially usable token.
        auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (slot && pipeline.Configuration == slot) {
            _configurationAuthority.reset();
            pipeline.Configuration.reset();
        }
        return Output::Failure("resource.configure_allocation_failed", "Configuration preparation could not retain its state.");
    }
}

Result<void> ResourceManager::ActivateConfiguration(
    const std::shared_ptr<ResourceConfigurationAuthority>& authority,
    std::chrono::steady_clock::time_point deadline) {
    auto& pipeline = *_implementation;
    Implementation::Activity activity(pipeline);
    if (!activity) return Result<void>::Failure("resource.host_closed", "Resource configuration admission is closed.");
    Implementation::ConfigurationLayouts layouts{detail::ResourceMetadataAllocator<Implementation::ConfigurationLayout>(_metadataMemory)};
    std::unique_lock configurationLock(pipeline.ConfigurationMutex, std::try_to_lock);
    if (!configurationLock.owns_lock() || std::chrono::steady_clock::now() >= deadline)
        return Result<void>::Failure("resource.configuration_busy", "Configuration activation could not acquire its bounded claim.");
    auto slot = pipeline.Configuration;
    if (!slot || slot->Authority != authority || authority->IsCancellationRequested() ||
        authority->_phase.load(std::memory_order_acquire) != ResourceConfigurationPhase::Prepared)
        return Result<void>::Failure("resource.configuration_authority_expired", "The configuration is not prepared for activation.");
    bool activated = false;
    struct Resume final {
        Implementation& Pipeline;
        std::shared_ptr<Implementation::ServiceState> Services;
        bool& Activated;
        ~Resume() { if (!Activated) { Implementation::ResumeMaintenance(Services); Pipeline.ResumeWatcher(); } }
    } resume{pipeline, slot->OriginalServices, activated};
    const auto pauseDeadline = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(50));
    if (!pipeline.PauseWatcher(pauseDeadline) || !Implementation::PauseMaintenance(slot->OriginalServices, pauseDeadline))
        return Result<void>::Failure("resource.configuration_busy", "The old services have not reached their configuration pause.");
    try {
        std::unique_lock pipelineLock(pipeline.PipelineMutex, std::try_to_lock);
        std::unique_lock loadLock(pipeline.LoadMutex, std::try_to_lock);
        auto resourceLock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!pipelineLock.owns_lock() || !loadLock.owns_lock() || !resourceLock.owns_lock() ||
            _configurationOperations || _codecReloadReservation || !pipeline.ScopedLoads.empty())
            return Result<void>::Failure("resource.configuration_busy", "Admitted work or old scoped versions have not retired.");
        bool payloads = false;
        _resources.ForEach([&](ResourceSlotHandle, const Resource& resource) { payloads = payloads || resource.Payload != nullptr; });
        if (payloads) return Result<void>::Failure("resource.configure_managed_payloads_active", "Old managed payloads still exist.");
        if (!pipeline.ClaimConfigurationLayouts(layouts))
            return Result<void>::Failure("resource.layout_publication_busy", "A publication still claims a configuration layout.");
        pipeline.ExchangeConfiguration(slot->Other);
        pipeline.ConfigurationGeneration = authority->_generation;
        pipeline.FinishConfigurationLayouts(layouts);
        authority->_phase.store(ResourceConfigurationPhase::ActiveForBind, std::memory_order_release);
        slot->Activated = true;
        activated = true;
        return Result<void>::Success();
    } catch (...) {
        return Result<void>::Failure("resource.configure_allocation_failed", "Configuration activation could not prepare its layout claims.");
    }
}

Result<ResourceConfigurationProgress> ResourceManager::FinishConfiguration(
    const std::shared_ptr<ResourceConfigurationAuthority>& authority, bool commit,
    std::chrono::steady_clock::time_point deadline) {
    using Output = Result<ResourceConfigurationProgress>;
    auto& pipeline = *_implementation;
    // A provider call or the existing Host retirement pump protects the Manager.
    // Shutdown may have closed new Activity admission, so cleanup never tries
    // to mint an unrelated execution registration here.
    std::shared_ptr<Implementation::ConfigurationSlot> slot;
    Implementation::ConfigurationLayouts layouts{detail::ResourceMetadataAllocator<Implementation::ConfigurationLayout>(_metadataMemory)};
    std::unique_lock configurationLock(pipeline.ConfigurationMutex, std::try_to_lock);
    if (!configurationLock.owns_lock()) return Output::Failure("resource.configuration_busy", "Configuration control is already advancing.");
    slot = pipeline.Configuration;
    auto phase = authority ? authority->_phase.load(std::memory_order_acquire) : ResourceConfigurationPhase::Aborted;
    if (!slot || slot->Authority != authority) {
        if (authority && (phase == ResourceConfigurationPhase::Committed || phase == ResourceConfigurationPhase::Aborted))
            return Output::Success({phase, false});
        return Output::Failure("resource.configuration_authority_expired", "The configuration control record has retired.");
    }
    if (commit && phase != ResourceConfigurationPhase::Committed) {
        if (std::chrono::steady_clock::now() >= deadline)
            return Output::Failure("resource.configuration_busy", "The commit admission deadline has expired.");
        auto resourceLock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!resourceLock.owns_lock() || _configurationOperations)
            return Output::Failure("resource.configuration_busy", "Admitted candidate operations must return before commit.");
        if (phase != ResourceConfigurationPhase::ActiveForBind || authority->IsCancellationRequested())
            return Output::Failure("resource.configuration_state", "Only a live activated configuration can commit.");
        if (!authority->_phase.compare_exchange_strong(phase, ResourceConfigurationPhase::Committed, std::memory_order_acq_rel))
            return Output::Failure("resource.configuration_state", "Configuration cancellation won the commit claim.");
        phase = ResourceConfigurationPhase::Committed;
        // Irreversible from this point. No subsequent retirement blocker is
        // reported as a failed configuration or permission to restore old state.
    }
    if (phase == ResourceConfigurationPhase::Committed) {
        if (!slot->CleanupStarted) {
            slot->CleanupStarted = true;
            Implementation::RetireServices(slot->OriginalServices, slot->Other);
        }
        if (!Implementation::ServicesReturned(slot->OriginalServices))
            return Output::Success({ResourceConfigurationPhase::Committed, true});
        Implementation::JoinReturnedServices(slot->OriginalServices);
        {
            std::lock_guard lock(slot->CandidateServices->MaintenanceMutex);
            slot->CandidateServices->StartupRequested = true;
            slot->CandidateServices->RetirementControlled = false;
        }
        Implementation::ActivateServices(slot->CandidateServices->Activation);
        if (!slot->CandidateServices->StartupComplete.load(std::memory_order_acquire))
            return Output::Success({ResourceConfigurationPhase::Committed, true});
        if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
            hook(resource_manager_test::PipelineLifecyclePhase::ConfigurationCommittedReady);
        {
            auto lock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            if (!lock.owns_lock()) return Output::Success({ResourceConfigurationPhase::Committed, true});
            _configurationAuthority.reset();
            pipeline.Configuration.reset();
            if (pipeline.DeferredConfigurationRefresh.exchange(false, std::memory_order_acq_rel))
                pipeline.RequestRefresh();
        }
        return Output::Success({ResourceConfigurationPhase::Committed, false});
    }
    if (commit) return Output::Failure("resource.configuration_state", "The configuration cannot commit after cancellation.");
    while (phase == ResourceConfigurationPhase::Prepared || phase == ResourceConfigurationPhase::ActiveForBind) {
        if (authority->_phase.compare_exchange_weak(phase, ResourceConfigurationPhase::Aborting, std::memory_order_acq_rel)) {
            phase = ResourceConfigurationPhase::Aborting;
            break;
        }
    }
    if (phase == ResourceConfigurationPhase::Committed) return Output::Success({phase, true});
    authority->_cancelled.store(true, std::memory_order_release);
    const auto pending = [&] { return Output::Success(ResourceConfigurationProgress{ResourceConfigurationPhase::Aborting, true}); };
    {
        auto resourceLock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!resourceLock.owns_lock() || _configurationOperations) return pending();
    }
    if (slot->Activated && !slot->CandidateDetached) {
        {
            std::unique_lock loadLock(pipeline.LoadMutex, std::try_to_lock);
            if (!loadLock.owns_lock()) return pending();
            for (const auto& entry : pipeline.ScopedLoads) {
                if (entry->Key.DomainGeneration != authority->_generation) continue;
                entry->Work.RequestCancellation();
                entry->Phase = detail::ResourceLoadPhase::Retiring;
            }
            pipeline.LoadWake.notify_all();
        }
        if (!slot->ReleasePumpStarted) {
            {
                std::lock_guard lock(slot->CandidateServices->MaintenanceMutex);
                slot->CandidateServices->ReleaseGeneration = authority->_generation;
            }
            slot->CandidateServices->Watcher.request_stop();
            slot->ReleasePumpStarted = true;
            Implementation::ActivateServices(slot->CandidateServices->Activation);
        }
        {
            std::lock_guard lock(slot->CandidateServices->MaintenanceMutex);
            if (!slot->CandidateServices->ReleasePumpComplete) return pending();
        }
        if (std::chrono::steady_clock::now() >= deadline) return pending();
        try {
            std::unique_lock pipelineLock(pipeline.PipelineMutex, std::try_to_lock);
            auto resourceLock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            if (!pipelineLock.owns_lock() || !resourceLock.owns_lock()) return pending();
            if (!pipeline.ClaimConfigurationLayouts(layouts)) return pending();
            pipeline.ExchangeConfiguration(slot->Discarded);
            pipeline.FinishConfigurationLayouts(layouts);
            slot->CandidateDetached = true;
        } catch (...) { return pending(); }
        Implementation::RetireServices(slot->CandidateServices, slot->Discarded);
        slot->CleanupStarted = true;
        return pending();
    }
    if (!slot->CleanupStarted) {
        Implementation::RetireServices(slot->CandidateServices, slot->Other);
        slot->CleanupStarted = true;
    }
    if (!Implementation::ServicesReturned(slot->CandidateServices)) return pending();
    Implementation::JoinReturnedServices(slot->CandidateServices);
    if (slot->Activated) {
        if (std::chrono::steady_clock::now() >= deadline) return pending();
        try {
            std::unique_lock pipelineLock(pipeline.PipelineMutex, std::try_to_lock);
            auto resourceLock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            if (!pipelineLock.owns_lock() || !resourceLock.owns_lock() || !pipeline.ClaimConfigurationLayouts(layouts))
                return pending();
            pipeline.ExchangeConfiguration(slot->Other);
            pipeline.ConfigurationGeneration = slot->RecoveryGeneration;
            pipeline.FinishConfigurationLayouts(layouts);
            // Recovery has already restored the original bundle. A contended
            // final registry claim must retry only the remaining handoff.
            slot->Activated = false;
        } catch (...) { return pending(); }
    }
    {
        std::lock_guard lock(slot->OriginalServices->MaintenanceMutex);
        slot->OriginalServices->RetirementControlled = false;
    }
    Implementation::ResumeMaintenance(slot->OriginalServices);
    pipeline.ResumeWatcher();
    if (const auto hook = PipelineLifecycleHookForTesting.load(std::memory_order_acquire))
        hook(resource_manager_test::PipelineLifecyclePhase::ConfigurationAbortedReady);
    {
        auto lock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!lock.owns_lock()) return pending();
        authority->_phase.store(ResourceConfigurationPhase::Aborted, std::memory_order_release);
        _configurationAuthority.reset();
        pipeline.Configuration.reset();
        if (pipeline.DeferredConfigurationRefresh.exchange(false, std::memory_order_acq_rel))
            pipeline.RequestRefresh();
    }
    return Output::Success({ResourceConfigurationPhase::Aborted, false});
}

void ResourceManager::PumpConfiguration() noexcept {
    std::shared_ptr<ResourceConfigurationAuthority> authority;
    try {
        {
            auto lock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            if (!lock.owns_lock()) return;
            authority = _configurationAuthority;
        }
        if (!authority) return;
        const auto phase = authority->_phase.load(std::memory_order_acquire);
        if (phase == ResourceConfigurationPhase::Committed)
            static_cast<void>(FinishConfiguration(authority, true, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));
        else if (!authority->_controllerPresent.load(std::memory_order_acquire) || authority->IsCancellationRequested() ||
                 phase == ResourceConfigurationPhase::Aborting)
            static_cast<void>(FinishConfiguration(authority, false, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));
    } catch (...) {}
}
} // namespace tye
