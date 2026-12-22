#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <utility>

#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourceLoadIdentity.hpp>

namespace tye {

namespace detail {

class ResourcePayloadLeaseState final {
public:
    ResourcePayloadLeaseState(
        std::shared_ptr<ManagedResourcePayload> payload,
        abi::AccessMode access,
        Revision revision,
        std::shared_ptr<ResourcePayloadLeaseState> occupation = {})
        : _payload(std::move(payload)),
          _access(access),
          _revision(revision),
          _read(_payload->Mutex, std::defer_lock),
          _write(_payload->Mutex, std::defer_lock), _occupation(std::move(occupation)) {
        if (_occupation) return;
        if (_access == abi::AccessMode::Write) {
            static_cast<void>(_write.try_lock());
        } else {
            static_cast<void>(_read.try_lock());
        }
    }

    ~ResourcePayloadLeaseState() { Finish(); }

    ResourcePayloadLeaseState(const ResourcePayloadLeaseState&) = delete;
    ResourcePayloadLeaseState& operator=(
        const ResourcePayloadLeaseState&) = delete;

    [[nodiscard]] bool OwnsLock() const noexcept {
        if (_occupation) return _occupation->OwnsLock() &&
            (_access == abi::AccessMode::Read || _occupation->Access() == abi::AccessMode::Write);
        return _access == abi::AccessMode::Write
                   ? _write.owns_lock()
                   : _read.owns_lock();
    }

    void Arm() noexcept { _active.store(true, std::memory_order_release); }

    [[nodiscard]] bool IsActive() const noexcept {
        return _active.load(std::memory_order_acquire);
    }

    [[nodiscard]] const std::shared_ptr<ManagedResourcePayload>& Payload()
        const noexcept {
        return _payload;
    }

    [[nodiscard]] abi::AccessMode Access() const noexcept { return _access; }
    [[nodiscard]] Revision RevisionValue() const noexcept { return _revision; }

    Result<void> ExportView(const TyeResourceViewContractV1& contract,
        const std::shared_ptr<ResourceMetadataMemory>& memory) {
        try { _view = std::allocate_shared<ViewRecord>(ResourceMetadataAllocator<ViewRecord>(memory)); }
        catch (...) { return Result<void>::Failure("resource.view_allocation_failed", "The Host cannot retain view descriptors."); }
        _view->Contract = &contract; // Immutable metadata is pinned by _payload.
        _view->Export.StructSize = sizeof(_view->Export);
        TyeResourceError error{};
        const auto success = contract.Export(contract.Context, _payload->Value.Data(), &_view->Export, &error);
        // Save even a failed export's guard. Destruction/Finish returns it once,
        // outside all Host registries, before dropping the read lock or code pin.
        _view->Guard.store(_view->Export.Guard, std::memory_order_release);
        if (!success || !ValidViewExport(contract, _view->Export))
            return Result<void>::Failure("resource.view_export_invalid", "The owner failed export or returned an incompatible array descriptor.");
        return Result<void>::Success();
    }
    [[nodiscard]] const TyeResourceViewExportV1& View() const noexcept { return _view->Export; }

    void Finish() noexcept {
        if (!_active.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        if (_view) _view->Release();
        if (_access == abi::AccessMode::Write) {
            _payload->RuntimeModified.store(true, std::memory_order_release);
            _payload->ContentRevision.fetch_add(1, std::memory_order_acq_rel);
            if (_write.owns_lock()) _write.unlock();
        } else if (_read.owns_lock()) {
            _read.unlock();
        }
    }

    void ReleasePhysical() noexcept {
        if (_write.owns_lock()) _write.unlock();
        if (_read.owns_lock()) _read.unlock();
    }

private:
    struct ViewRecord {
        const TyeResourceViewContractV1* Contract = nullptr;
        TyeResourceViewExportV1 Export{};
        std::atomic<void*> Guard{nullptr};
        void Release() noexcept {
            if (auto* guard = Guard.exchange(nullptr, std::memory_order_acq_rel))
                Contract->ReleaseGuard(Contract->Context, guard);
        }
        ~ViewRecord() { Release(); }
    };
    std::shared_ptr<ManagedResourcePayload> _payload;
    abi::AccessMode _access = abi::AccessMode::Read;
    Revision _revision = 0;
    std::atomic<bool> _active{false};
    std::shared_lock<ResourcePayloadAccess> _read;
    std::unique_lock<ResourcePayloadAccess> _write;
    std::shared_ptr<ResourcePayloadLeaseState> _occupation;
    // Native/non-view leases do not pay for the bounded descriptor array.
    // Declared last so failed, unarmed exports also release before the locks.
    std::shared_ptr<ViewRecord> _view;
};

}  // namespace detail

namespace {

std::atomic<std::uint64_t> NextPayloadLeaseProviderId{1};

enum class ResourceHostLifecycle : std::uint8_t {
    Active,
    CleanupOnly,
    Closed,
};

struct ResourceHostBridge final {
    std::shared_ptr<detail::ResourceHostProviderState> Provider;
    ModuleGenerationOwner Owner;
    std::weak_ptr<ResourceReloadHostTransaction> Reload;
    ResourceHostLifecycle Lifecycle = ResourceHostLifecycle::Active;
    std::size_t ActiveCalls = 0;
    bool RouteChanging = false;
};

}  // namespace

std::uint64_t ResourceManager::AllocatePayloadLeaseProviderId() noexcept {
    return TakeIdentity(NextPayloadLeaseProviderId);
}

bool resource_manager_test::SeedNextPayloadLeaseProviderIdentityForTesting(std::uint64_t value) noexcept {
    if (!value) return false;
    auto current = NextPayloadLeaseProviderId.load(std::memory_order_relaxed);
    while (current && current <= value) {
        if (NextPayloadLeaseProviderId.compare_exchange_weak(current, value, std::memory_order_relaxed)) return true;
    }
    return false;
}

bool resource_manager_test::SeedNextPayloadTokenIdentityForTesting(ResourceManager& resources, std::uint64_t value) noexcept {
    auto lock = ::tye::detail::LockResourceMutex(resources._payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
    if (!value || !resources._nextPayloadToken || value < resources._nextPayloadToken) return false;
    resources._nextPayloadToken = value;
    return true;
}

namespace {

void WritePayloadLeaseError(
    abi::ModuleError* error,
    const Error& source) noexcept {
    if (error == nullptr) return;
    source.WriteToBuffers(error->Code, error->Message);
}

void NotifyRegistryForTest(
    resource_manager_test::RegistryPhase phase) noexcept;

class ResourceProviderCall final {
public:
    ResourceProviderCall() noexcept = default;
    ~ResourceProviderCall() { Reset(); }

    ResourceProviderCall(const ResourceProviderCall&) = delete;
    ResourceProviderCall& operator=(const ResourceProviderCall&) = delete;

    [[nodiscard]] bool Begin(
        std::shared_ptr<detail::ResourceHostProviderState> provider,
        bool allowDraining = false) noexcept {
        if (provider == nullptr) return false;
        if (!Begin(*provider, allowDraining)) return false;
        _providerLifetime = std::move(provider);
        return true;
    }

    [[nodiscard]] bool Begin(
        detail::ResourceHostProviderState& provider,
        bool allowDraining = false) noexcept {
        {
            auto lock = ::tye::detail::LockResourceMutex(provider.Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            const bool available =
                provider.Lifecycle ==
                    detail::ResourceHostProviderLifecycle::Active ||
                (allowDraining &&
                 provider.Lifecycle ==
                     detail::ResourceHostProviderLifecycle::Draining);
            if (!available || provider.Resources == nullptr) return false;
            ++provider.ActiveCalls;
            _resources = provider.Resources;
            _provider = &provider;
        }
        NotifyRegistryForTest(
            resource_manager_test::RegistryPhase::ProviderClaimed);
        return true;
    }

    [[nodiscard]] ResourceManager& Resources() const noexcept {
        return *_resources;
    }

private:
    void Reset() noexcept {
        if (_provider == nullptr) return;
        auto lifetime = std::move(_providerLifetime);
        {
            auto lock = ::tye::detail::LockResourceMutex(_provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            if (_provider->ActiveCalls != 0) --_provider->ActiveCalls;
            _provider->Wake.notify_all();
            _resources = nullptr;
            _provider = nullptr;
        }
        lifetime.reset();
    }

    detail::ResourceHostProviderState* _provider = nullptr;
    std::shared_ptr<detail::ResourceHostProviderState> _providerLifetime;
    ResourceManager* _resources = nullptr;
};

class ResourceHostCall final {
public:
    ResourceHostCall() noexcept = default;
    ~ResourceHostCall() { Reset(); }

    ResourceHostCall(const ResourceHostCall&) = delete;
    ResourceHostCall& operator=(const ResourceHostCall&) = delete;

    [[nodiscard]] bool Begin(
        ResourceHostBridge& bridge,
        bool allowCleanup,
        abi::ModuleError* outError) noexcept {
        auto provider = bridge.Provider;
        if (provider == nullptr) {
            WritePayloadLeaseError(outError, Error{
                "resource.host_closed",
                "The module Resource Host provider is unavailable."});
            return false;
        }
        {
            auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            if (provider->Lifecycle !=
                    detail::ResourceHostProviderLifecycle::Active ||
                provider->Resources == nullptr || bridge.RouteChanging ||
                bridge.Lifecycle == ResourceHostLifecycle::Closed ||
                (!allowCleanup &&
                 bridge.Lifecycle == ResourceHostLifecycle::CleanupOnly)) {
                WritePayloadLeaseError(
                    outError,
                    bridge.Lifecycle == ResourceHostLifecycle::CleanupOnly
                        ? Error{
                              "resource.host_cleanup_only",
                              "The module Resource Host only accepts queries and releases during Destroy."}
                        : Error{
                              "resource.host_closed",
                              "The module Resource Host is closed."});
                return false;
            }
            ++provider->ActiveCalls;
            ++bridge.ActiveCalls;
            _provider = std::move(provider);
            _bridge = &bridge;
            _resources = _provider->Resources;
            if (bridge.Lifecycle != ResourceHostLifecycle::CleanupOnly) {
                _reload = bridge.Reload.lock();
            }
        }
        NotifyRegistryForTest(
            resource_manager_test::RegistryPhase::ResourceHostClaimed);
        return true;
    }

    [[nodiscard]] ResourceManager& Resources() const noexcept {
        return *_resources;
    }
    [[nodiscard]] ResourceReloadHostTransaction* Reload() const noexcept {
        return _reload.get();
    }

private:
    void Reset() noexcept {
        if (_provider == nullptr || _bridge == nullptr) return;
        auto provider = std::move(_provider);
        auto reload = std::move(_reload);
        {
            auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            if (_bridge->ActiveCalls != 0) --_bridge->ActiveCalls;
            _bridge = nullptr;
            _resources = nullptr;
        }
        NotifyRegistryForTest(resource_manager_test::RegistryPhase::ResourceHostReleasing);
        reload.reset();
        {
            auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            if (provider->ActiveCalls != 0) --provider->ActiveCalls;
            provider->Wake.notify_all();
        }
        provider.reset();
    }

    std::shared_ptr<detail::ResourceHostProviderState> _provider;
    ResourceHostBridge* _bridge = nullptr;
    ResourceManager* _resources = nullptr;
    std::shared_ptr<ResourceReloadHostTransaction> _reload;
};

std::size_t ReserveReloadCleanupSlot(
    const std::shared_ptr<detail::ResourceHostProviderState>& provider,
    ModuleGenerationOwner previousOwner, ModuleGenerationOwner candidateOwner,
    const std::shared_ptr<detail::ReloadMetadataState>& metadata)
    noexcept {
    if (provider == nullptr) {
        return detail::ResourceHostProviderState::MaximumReloadTransactions;
    }
    auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
    if (provider->Lifecycle !=
        detail::ResourceHostProviderLifecycle::Active) {
        return detail::ResourceHostProviderState::MaximumReloadTransactions;
    }
    for (std::size_t index = 0;
         index < provider->ReloadTransactions.size(); ++index) {
        auto& slot = provider->ReloadTransactions[index];
        if (slot.Reserved || slot.Retained != nullptr || slot.Claimed) continue;
        slot.Reserved = true;
        slot.PreviousOwner = previousOwner;
        slot.CandidateOwner = candidateOwner;
        slot.Metadata = metadata;
        return index;
    }
    return detail::ResourceHostProviderState::MaximumReloadTransactions;
}

void ReleaseReloadCleanupSlot(
    const std::shared_ptr<detail::ResourceHostProviderState>& provider,
    std::size_t index) noexcept {
    if (provider == nullptr || index >= provider->ReloadTransactions.size()) {
        return;
    }
    auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
    auto& slot = provider->ReloadTransactions[index];
    slot = {};
    provider->Wake.notify_all();
}

void RetainReloadCleanup(
    const std::shared_ptr<detail::ResourceHostProviderState>& provider,
    std::size_t transactionIndex,
    std::size_t reservedIndex,
    ResourceReloadTransaction* transaction,
    const ResourceOwnerCleanupReport& report) noexcept {
    if (provider == nullptr || transaction == nullptr) return;
    auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
    // Rollback may have observed the sealed destructor before final teardown
    // completed. A retired provider has already released all owner resources;
    // its late deleter must not recreate a quarantine entry in cleared slots.
    if (provider->Lifecycle == detail::ResourceHostProviderLifecycle::Retired) {
        lock.unlock();
        ResourceReloadTransaction::Destroy(transaction);
        return;
    }
    const bool reservationMatches =
        reservedIndex < provider->ReloadTransactions.size() &&
        provider->ReloadTransactions[reservedIndex].Reserved &&
        provider->ReloadTransactions[reservedIndex].Retained == nullptr &&
        !provider->ReloadTransactions[reservedIndex].Claimed;
    if (transactionIndex != reservedIndex || !reservationMatches) {
        provider->Lifecycle =
            detail::ResourceHostProviderLifecycle::Draining;
        provider->ProcessQuarantined = true;
        ++provider->OwnerLostTransactions;
        if (!reservationMatches &&
            provider->OwnerLostTransaction == nullptr) {
            provider->OwnerLostTransaction = transaction;
        }
        if (!reservationMatches) {
            provider->Wake.notify_all();
            return;
        }
    }
    auto& slot = provider->ReloadTransactions[reservedIndex];
    slot.Reserved = false;
    slot.Claimed = false;
    slot.Retained = transaction;
    slot.LastBlocker = static_cast<std::uint32_t>(report.Blocker);
    slot.RemainingResources = report.RemainingResources;
    provider->Wake.notify_all();
}

void PumpRetainedReloadCleanup(
    const std::shared_ptr<detail::ResourceHostProviderState>& provider)
    noexcept {
    if (provider == nullptr) return;
    struct Candidate final {
        std::size_t Index =
            detail::ResourceHostProviderState::MaximumReloadTransactions;
        ResourceReloadHostTransaction* Transaction = nullptr;
    };
    std::array<
        Candidate,
        detail::ResourceHostProviderState::MaximumReloadTransactions>
        candidates{};
    std::size_t count = 0;
    {
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        for (std::size_t index = 0;
             index < provider->ReloadTransactions.size(); ++index) {
            auto& slot = provider->ReloadTransactions[index];
            if (slot.Retained == nullptr || slot.Claimed) continue;
            slot.Claimed = true;
            candidates[count++] = Candidate{index, slot.Retained};
        }
    }
    for (std::size_t candidateIndex = 0; candidateIndex < count;
         ++candidateIndex) {
        const auto candidate = candidates[candidateIndex];
        const auto report = candidate.Transaction->Rollback();
        bool retired = false;
        {
            auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            auto& slot = provider->ReloadTransactions[candidate.Index];
            if (slot.Retained != candidate.Transaction || !slot.Claimed) {
                continue;
            }
            if (report.Complete()) {
                slot = {};
                retired = true;
            } else {
                slot.Claimed = false;
                slot.LastBlocker = static_cast<std::uint32_t>(report.Blocker);
                slot.RemainingResources = report.RemainingResources;
            }
            provider->Wake.notify_all();
        }
        if (retired) ResourceReloadTransaction::Destroy(static_cast<ResourceReloadTransaction*>(candidate.Transaction));
    }
}

ResourceSlotHandle ToResourceSlot(abi::ResourceIdentity handle) noexcept {
    return {handle.Index, handle.Generation};
}

abi::ResourceIdentity ToResourceIdentity(ResourceSlotHandle handle) noexcept {
    return {handle.Index, handle.Generation};
}

std::uint32_t AllocateResourceIdentity(
    void* context,
    TypeId type,
    abi::ResourceIdentity* outHandle,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr || outHandle == nullptr) {
        WritePayloadLeaseError(outError, Error{
            "resource.host_context_missing",
            "The module resource allocation context is incomplete."});
        return 0;
    }
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, false, outError)) return 0;
    auto* reload = call.Reload();
    auto result = reload != nullptr
                      ? reload->AllocateUntyped(type)
                      : call.Resources().AllocateUntyped(type, bridge.Owner);
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    *outHandle = ToResourceIdentity(result.Value());
    return 1;
}

std::uint32_t ReleaseResourceIdentity(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr) {
        WritePayloadLeaseError(outError, Error{
            "resource.host_context_missing",
            "The module resource release context is incomplete."});
        return 0;
    }
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, true, outError)) return 0;
    auto* reload = call.Reload();
    auto result = reload != nullptr
                      ? reload->ReleaseUntyped(
                            type, ToResourceSlot(handle))
                      : call.Resources().ReleaseUntyped(
                            type, ToResourceSlot(handle), bridge.Owner);
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    return 1;
}

std::uint32_t RetainResourceIdentityForReload(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr) {
        WritePayloadLeaseError(outError, Error{
            "resource.host_context_missing",
            "The module resource retain context is incomplete."});
        return 0;
    }
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, false, outError)) return 0;
    auto* reload = call.Reload();
    if (reload == nullptr) {
        WritePayloadLeaseError(outError, Error{
            "resource.reload_transaction_required",
            "Retaining a previous-generation Handle requires an active reload transaction."});
        return 0;
    }
    auto result = reload->RetainUntyped(
        type, ToResourceSlot(handle));
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    return 1;
}

std::uint32_t IsResourceIdentityActive(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle) noexcept {
    if (context == nullptr) return 0;
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, true, nullptr)) return 0;
    auto* reload = call.Reload();
    return (reload != nullptr
                ? reload->IsActiveUntyped(
                      type, ToResourceSlot(handle))
                : call.Resources().IsActiveUntyped(
                      type, ToResourceSlot(handle)))
           ? 1u
           : 0u;
}

std::uint32_t PrepareResourceBinding(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle,
    std::uint64_t token,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr) return 0;
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, false, outError)) return 0;
    auto* reload = call.Reload();
    auto result = reload != nullptr
                      ? reload->StageBindingUntyped(
                            type, ToResourceSlot(handle), token)
                      : call.Resources().PrepareBindingUntyped(
                            type,
                            ToResourceSlot(handle),
                            ResourceBinding{token, bridge.Owner},
                            bridge.Owner);
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    return 1;
}

std::uint32_t CommitResourceBinding(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr) return 0;
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, false, outError)) return 0;
    if (call.Reload() != nullptr) {
        WritePayloadLeaseError(outError, Error{
            "resource.reload_commit_forbidden",
            "A module cannot publish a reload resource transaction; only ModuleManager may commit it at a CheckPoint."});
        return 0;
    }
    auto result = call.Resources().CommitBindingUntyped(
        type, ToResourceSlot(handle), bridge.Owner);
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    return 1;
}

std::uint32_t RollbackResourceBinding(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr) return 0;
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, false, outError)) return 0;
    auto* reload = call.Reload();
    auto result = reload != nullptr
                      ? reload->RollbackStagedBindingUntyped(
                            type, ToResourceSlot(handle))
                      : call.Resources().RollbackBindingUntyped(
                            type, ToResourceSlot(handle), bridge.Owner);
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    return 1;
}

std::uint32_t GetResourceRevision(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle,
    std::uint64_t* outRevision,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr || outRevision == nullptr) return 0;
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, true, outError)) return 0;
    auto* reload = call.Reload();
    auto result = reload != nullptr
                      ? reload->GetRevisionUntyped(
                            type, ToResourceSlot(handle))
                      : call.Resources().GetRevisionUntyped(
                            type, ToResourceSlot(handle));
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    *outRevision = result.Value();
    return 1;
}

std::uint32_t ReadResourceBinding(
    void* context,
    TypeId type,
    abi::ResourceIdentity handle,
    abi::ResourceBindingView* outBinding,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr || outBinding == nullptr) return 0;
    auto& bridge = *static_cast<ResourceHostBridge*>(context);
    ResourceHostCall call;
    if (!call.Begin(bridge, true, outError)) return 0;
    auto* reload = call.Reload();
    auto result = reload != nullptr
                      ? reload->ReadBindingUntyped(
                            type, ToResourceSlot(handle))
                      : call.Resources().ReadBindingUntyped(
                            type, ToResourceSlot(handle));
    if (!result) {
        WritePayloadLeaseError(outError, result.GetError());
        return 0;
    }
    *outBinding = {};
    if (result.Value()) {
        outBinding->Token = result.Value()->Token;
        outBinding->Owner = result.Value()->Owner;
        outBinding->Present = 1;
    }
    return 1;
}

ResourceHostApiBinding MakeResourceHostApiBinding(
    ResourceManager& resources,
    std::shared_ptr<detail::ResourceHostProviderState> provider,
    ModuleGenerationOwner owner,
    std::weak_ptr<ResourceReloadHostTransaction> reload,
    detail::ReloadMetadataState* base = nullptr) {
    auto bridge = base ? std::allocate_shared<ResourceHostBridge>(detail::ReloadBaseAllocator<ResourceHostBridge>(base))
        : std::make_shared<ResourceHostBridge>();
    bridge->Provider = std::move(provider);
    bridge->Owner = owner;
    bridge->Reload = reload;
    ResourceHostApiBinding binding;
    binding.Api = abi::ResourceHostApi{
        .StructSize = static_cast<std::uint32_t>(sizeof(abi::ResourceHostApi)),
        .Context = bridge.get(),
        .Allocate = &AllocateResourceIdentity,
        .Release = &ReleaseResourceIdentity,
        .RetainForReload = &RetainResourceIdentityForReload,
        .IsActive = &IsResourceIdentityActive,
        .PrepareBinding = &PrepareResourceBinding,
        .CommitBinding = &CommitResourceBinding,
        .RollbackBinding = &RollbackResourceBinding,
        .GetRevision = &GetResourceRevision,
        .ReadBinding = &ReadResourceBinding,
        .Leases = resources.PayloadLeaseHostApi(),
    };
    binding.ContextLifetime = std::move(bridge);
    binding.BeginCleanup = [](void* context) noexcept {
        auto& bridge = *static_cast<ResourceHostBridge*>(context);
        auto provider = bridge.Provider;
        if (provider == nullptr) return;
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        bridge.Lifecycle = ResourceHostLifecycle::CleanupOnly;
    };
    binding.SealCleanup = [](void* context) noexcept {
        auto& bridge = *static_cast<ResourceHostBridge*>(context);
        auto provider = bridge.Provider;
        if (provider == nullptr) return false;
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        if (provider->Lifecycle ==
            detail::ResourceHostProviderLifecycle::Retired) {
            bridge.Lifecycle = ResourceHostLifecycle::Closed;
            bridge.RouteChanging = true;
            bridge.Reload.reset();
            return true;
        }
        if (provider->Lifecycle !=
                detail::ResourceHostProviderLifecycle::Active ||
            bridge.Lifecycle != ResourceHostLifecycle::CleanupOnly ||
            bridge.ActiveCalls != 0) {
            return false;
        }
        bridge.RouteChanging = true;
        return true;
    };
    binding.CleanupOwner = [](
                               void* context,
                               ModuleGenerationOwner cleanupOwner) noexcept {
        auto& bridge = *static_cast<ResourceHostBridge*>(context);
        auto provider = bridge.Provider;
        if (provider == nullptr) {
            return ResourceOwnerCleanupReport{
                .RemainingResources = 1,
                .Blocker =
                    ResourceOwnerCleanupBlocker::ProviderUnavailable};
        }
        {
            auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            if (provider->Lifecycle ==
                detail::ResourceHostProviderLifecycle::Retired) {
                return ResourceOwnerCleanupReport{};
            }
            if (provider->Lifecycle !=
                    detail::ResourceHostProviderLifecycle::Active ||
                provider->Resources == nullptr) {
                return ResourceOwnerCleanupReport{
                    .RemainingResources = 1,
                    .Blocker =
                        ResourceOwnerCleanupBlocker::ProviderUnavailable};
            }
        }
        {
            auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            if (!bridge.RouteChanging || bridge.ActiveCalls != 0) {
                return ResourceOwnerCleanupReport{
                    .RemainingResources = 1,
                    .Blocker =
                        ResourceOwnerCleanupBlocker::ActiveHostCalls};
            }
        }
        ResourceProviderCall call;
        if (!call.Begin(provider)) {
            return ResourceOwnerCleanupReport{
                .RemainingResources = 1,
                .Blocker =
                    ResourceOwnerCleanupBlocker::ProviderUnavailable};
        }
        return call.Resources().ReleaseOwnerResources(cleanupOwner);
    };
    binding.Close = [](void* context) noexcept {
        auto& bridge = *static_cast<ResourceHostBridge*>(context);
        auto provider = bridge.Provider;
        if (provider == nullptr) return;
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        bridge.RouteChanging = true;
        bridge.Lifecycle = ResourceHostLifecycle::Closed;
        bridge.Reload.reset();
    };
    return binding;
}

void PromoteResourceHostApi(
    const ResourceHostApiBinding& binding) noexcept {
    auto* bridge = static_cast<ResourceHostBridge*>(
        binding.ContextLifetime.get());
    if (bridge == nullptr || bridge->Provider == nullptr) return;
    auto provider = bridge->Provider;
    auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
    bridge->Reload.reset();
}

[[nodiscard]] bool IsBindingResourceLeaseRequest(
    const abi::ResourceLeaseRequest& request) noexcept {
    return request.StructSize >= sizeof(abi::ResourceLeaseRequest) &&
           request.Reserved0 == 0 && request.Reserved1 == 0 &&
           static_cast<std::uint8_t>(request.Access) <=
               static_cast<std::uint8_t>(abi::AccessMode::Write) &&
           request.Type != 0 && request.Resource.IsValid() &&
           request.ExpectedPayloadRevision != 0 &&
           request.PayloadSize != 0 && request.PayloadAlignment != 0 &&
           request.Execution.ExecutionSet == 0 &&
           request.Execution.Epoch == 0 &&
           request.Execution.CommandHost != 0 &&
           request.Execution.CommandGeneration != 0;
}

[[nodiscard]] bool IsBorrowResourceLeaseRequest(
    const abi::ResourceLeaseRequest& request) noexcept {
    return request.StructSize >= sizeof(abi::ResourceLeaseRequest) &&
           request.Reserved0 == 0 && request.Reserved1 == 0 &&
           static_cast<std::uint8_t>(request.Access) <=
               static_cast<std::uint8_t>(abi::AccessMode::Write) &&
           request.Type != 0 && request.Resource.IsValid() &&
           request.ExpectedPayloadRevision != 0 &&
           request.PayloadSize != 0 && request.PayloadAlignment != 0 &&
           request.Execution.IsValid();
}

}  // namespace

ResourceManagerDiagnosticSnapshot ResourceManager::DiagnosticSnapshot() const {
    ResourceManagerDiagnosticSnapshot result;
    result.PendingUpdates = PendingResourceUpdateCount();
    result.PendingBytes = PendingResourceUpdateBytes();
    result.Memory = MemorySnapshot();
    result.ReloadBudgetAvailable = _reloadBudget != nullptr;
    result.GlobalMetadataBudgetCovered = _metadataMemory->Covered();
    result.GlobalMetadataAccountingFailed = _metadataMemory->AccountingFailed();
    result.GlobalMetadataAllocatorBytes = _metadataMemory->Bytes();
    try {
        result.CleanupTransactions.reserve(detail::ResourceHostProviderState::MaximumReloadTransactions);
        {
            auto providerLock = ::tye::detail::LockResourceMutex(_hostProviderState->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
            result.ProviderLifecycle = static_cast<std::uint8_t>(_hostProviderState->Lifecycle);
            result.ActiveHostCalls = _hostProviderState->ActiveCalls;
            result.ProcessQuarantined = _hostProviderState->ProcessQuarantined;
            result.OwnerLostTransactions = _hostProviderState->OwnerLostTransactions;
            for (std::size_t index = 0; index < _hostProviderState->ReloadTransactions.size(); ++index) {
                const auto& slot = _hostProviderState->ReloadTransactions[index];
                if (!slot.Reserved && slot.Retained == nullptr && !slot.Claimed) continue;
                result.CleanupTransactions.push_back(ResourceCleanupDiagnosticRecord{
                    index, slot.PreviousOwner, slot.CandidateOwner, slot.Reserved,
                    slot.Retained != nullptr, slot.Claimed, slot.LastBlocker, slot.RemainingResources});
                auto& record = result.CleanupTransactions.back();
                if (slot.Metadata == nullptr) {
                    result.Complete = false;
                    result.CleanupMetadataBytesCovered = false;
                    continue;
                }
                auto metadataLock = ::tye::detail::LockResourceMutex(slot.Metadata->Mutex, ::tye::resource_manager_test::ResourceMutex::ReloadMetadata);
                record.BudgetBytes = slot.Metadata->Budget.Bytes();
                record.AllocatorBytes = slot.Metadata->AllocatorBytes;
                record.PeakAllocatorBytes = slot.Metadata->PeakAllocatorBytes;
                record.AccountingFailed = slot.Metadata->AccountingFailed;
                if (record.AccountingFailed) result.Complete = false;
                const auto add = [&](std::uint64_t& total, std::uint64_t bytes) {
                    if (bytes > std::numeric_limits<std::uint64_t>::max() - total) {
                        result.Complete = false;
                        total = std::numeric_limits<std::uint64_t>::max();
                    } else total += bytes;
                };
                add(result.CleanupMetadataBudgetBytes, record.BudgetBytes);
                add(result.CleanupAllocatorBytes, record.AllocatorBytes);
            }
        }
        auto leaseLock = ::tye::detail::TryLockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        if (!leaseLock.owns_lock()) {
            result.Complete = false;
        } else {
            for (const auto& [id, token] : _payloadTokens) {
                static_cast<void>(id);
                if (token.Kind == PayloadTokenKind::Lease) {
                    ++result.ActivePayloadLeases;
                } else if (token.Kind == PayloadTokenKind::Occupation) {
                    ++result.ActivePayloadOccupations;
                } else {
                    ++result.ActivePayloadBindings;
                }
            }
        }
        auto lock = ::tye::detail::TryLockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (!lock.owns_lock()) {
            result.Complete = false;
            return result;
        }
        _resources.ForEach([&](ResourceSlotHandle handle, const Resource& resource) {
            ResourceDiagnosticRecord record;
            record.Handle = handle;
            record.Type = resource.Type;
            record.Owner = resource.Owner;
            record.ContentRevision = resource.Payload == nullptr
                                         ? resource.ContentRevision
                                         : resource.Payload->ContentRevision.load(
                                               std::memory_order_acquire);
            record.Transition = resource.Transition;
            record.ActiveBinding = resource.ActiveBinding;
            record.CandidateBinding = resource.CandidateBinding;
            if (resource.Payload != nullptr) {
                record.Instance = resource.Payload->InstanceId;
            }
            if (resource.LayoutProof != nullptr) {
                record.LayoutRevision =
                    resource.LayoutProof->Revision.load(
                        std::memory_order_acquire);
            }
            result.Resources.push_back(std::move(record));
        });
        std::sort(
            result.Resources.begin(), result.Resources.end(),
            [](const auto& left, const auto& right) {
                if (left.Handle.Index != right.Handle.Index) {
                    return left.Handle.Index < right.Handle.Index;
                }
                return left.Handle.Generation < right.Handle.Generation;
            });
    } catch (...) {
        result.Complete = false;
        result.Resources.clear();
    }
    return result;
}

namespace {

std::atomic<resource_manager_test::RegistryHook> RegistryHookForTesting{
    nullptr};
std::atomic<resource_manager_test::ViewEvidenceHook> ViewEvidenceHookForTesting{nullptr};
std::atomic<resource_manager_test::TaskLeaseEvidenceHook> TaskLeaseEvidenceForTesting{nullptr};
std::atomic<resource_manager_test::PayloadLeaseMetadataHook> PayloadLeaseMetadataForTesting{nullptr};
void ObserveViewForTest(const char* operation, const TyeAbiResourceViewV1* view = nullptr) noexcept {
    if (const auto hook = ViewEvidenceHookForTesting.load(std::memory_order_relaxed)) hook(operation, view);
}
std::atomic<resource_manager_test::PayloadLeaseHook>
    PayloadLeaseHookForTesting{nullptr};
std::atomic<resource_manager_test::PayloadLeaseAllocationFailure>
    PayloadLeaseAllocationFailureForTesting{
        resource_manager_test::PayloadLeaseAllocationFailure::None};
std::atomic<resource_manager_test::ReloadCleanupFailure>
    ReloadCleanupFailureForTesting{
        resource_manager_test::ReloadCleanupFailure::None};

void NotifyRegistryForTest(
    resource_manager_test::RegistryPhase phase) noexcept {
    if (const auto hook = RegistryHookForTesting.load(std::memory_order_acquire);
        hook != nullptr) {
        hook(phase);
    }
}

void NotifyPayloadLeaseForTest(
    resource_manager_test::PayloadLeasePhase phase) noexcept {
    if (const auto hook =
            PayloadLeaseHookForTesting.load(std::memory_order_acquire);
        hook != nullptr) {
        hook(phase);
    }
}

[[nodiscard]] bool ConsumePayloadLeaseAllocationFailureForTest(
    resource_manager_test::PayloadLeaseAllocationFailure expected) noexcept {
    auto failure = expected;
    return PayloadLeaseAllocationFailureForTesting.compare_exchange_strong(
        failure,
        resource_manager_test::PayloadLeaseAllocationFailure::None,
        std::memory_order_acq_rel,
        std::memory_order_acquire);
}

[[nodiscard]] bool ConsumeReloadCleanupFailureForTest(
    resource_manager_test::ReloadCleanupFailure expected) noexcept {
    auto failure = expected;
    return ReloadCleanupFailureForTesting.compare_exchange_strong(
        failure,
        resource_manager_test::ReloadCleanupFailure::None,
        std::memory_order_acq_rel,
        std::memory_order_acquire);
}

}  // namespace

namespace resource_manager_test {

ReloadBaseStorageAccess::Observation ReloadBaseStorageAccess::Capture(
    const std::shared_ptr<ResourceReloadHostTransaction>& transaction) noexcept {
    const auto* value=static_cast<const ResourceReloadTransaction*>(transaction.get());
    if (!value) return {};
    const auto& metadata=value->_metadataMemory._state;
    return {value,metadata.get(),value->_hostApi.ContextLifetime.get(),metadata->Budget.Id(),metadata};
}

PayloadStorageAccess::Observation PayloadStorageAccess::Capture(
    ResourceManager& resources, ResourceSlotHandle handle) noexcept {
    auto lock = detail::LockResourceMutex(resources._resourceMutex, ResourceMutex::Registry);
    const auto* record = resources._resources.Get(handle);
    if (!record || !record->Payload) return {};
    const auto& payload = record->Payload;
    return {payload.get(), payload->Budget ? payload->Budget->Id() : 0, payload, payload->Value._lease};
}

void SetViewEvidenceHook(ViewEvidenceHook hook) noexcept {
    ViewEvidenceHookForTesting.store(hook, std::memory_order_relaxed);
}
void SetTaskLeaseEvidenceHook(TaskLeaseEvidenceHook hook) noexcept { TaskLeaseEvidenceForTesting.store(hook); }
void SetPayloadLeaseMetadataHook(PayloadLeaseMetadataHook hook) noexcept {
    PayloadLeaseMetadataForTesting.store(hook, std::memory_order_release);
}

bool TryWithPayloadAdmissionMutex(ResourceManager& resources, ResourceSlotHandle handle,
    void (*barrier)(void*, std::size_t, bool) noexcept, void* context) {
    if (!barrier) return false;
    std::shared_ptr<detail::ManagedResourcePayload> payload;
    {
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto* record = resources._resources.Get(handle);
        if (!record || !record->Payload) return false;
        payload = record->Payload;
    }
    auto& access = payload->Mutex;
    std::unique_lock lock(access._mutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    barrier(context, access._readers, access._writer);
    return true;
}

void SetRegistryHook(RegistryHook hook) noexcept {
    RegistryHookForTesting.store(hook, std::memory_order_release);
}

void SetPayloadLeaseHook(PayloadLeaseHook hook) noexcept {
    PayloadLeaseHookForTesting.store(hook, std::memory_order_release);
}

void FailNextPayloadLeaseAllocation(
    PayloadLeaseAllocationFailure failure) noexcept {
    PayloadLeaseAllocationFailureForTesting.store(
        failure, std::memory_order_release);
}

void FailNextReloadCleanup(ReloadCleanupFailure failure) noexcept {
    ReloadCleanupFailureForTesting.store(failure, std::memory_order_release);
}

}  // namespace resource_manager_test

abi::ResourceLeaseHostApi ResourceManager::PayloadLeaseHostApi() noexcept {
    return abi::ResourceLeaseHostApi{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::ResourceLeaseHostApi)),
        .InterfaceVersion = abi::ResourceLeaseHostApiVersion,
        .ProviderIdentity = _payloadLeaseProviderId,
        .Context = _hostProviderState.get(),
        .Declare = &ResourceManager::DeclarePayloadAccessCallback,
        .Borrow = &ResourceManager::BorrowPayloadCallback,
        .Release = &ResourceManager::ReleasePayloadTokenCallback,
        .Query = &ResourceManager::QueryPayloadLeaseCallback,
        .EndExecution = &ResourceManager::EndPayloadExecutionCallback,
    };
}

Result<abi::ResourceAccessBindingView>
ResourceManager::DeclareCompleteBinding(const TyeResourceBindingRequestV1& request,
    LogicalCommandId command, ModuleGenerationOwner consumer, ResourceReloadTransaction* candidate,
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority) {
    using Output = Result<abi::ResourceAccessBindingView>;
    const bool native = request.Representation == TYE_ACCESS_REPRESENTATION_NATIVE;
    const bool view = request.Representation == TYE_ACCESS_REPRESENTATION_STABLE_VIEW;
    const bool capture = request.VersionPolicy == TYE_RESOURCE_VERSION_CAPTURE;
    const bool exact = request.VersionPolicy == TYE_RESOURCE_VERSION_REQUIRE_EXACT;
    const auto& key = request.ViewKey;
    if (request.StructSize != sizeof(request) || request.Provider != _payloadLeaseProviderId ||
        !command.IsValid() || !consumer.IsValid() || !request.StableType || request.Mode > TYE_ABI_ACCESS_WRITE ||
        (!native && !view) || (!capture && !exact) ||
        (capture && (request.ExpectedPayloadRevision || request.ExpectedLayoutRevision)) ||
        (exact && (!request.ExpectedPayloadRevision || !request.ExpectedLayoutRevision)) ||
        (native && (!request.NativeType || !request.PayloadSize || !request.PayloadAlignment ||
            key.ViewId || key.LayoutHash || key.Version || key.Reserved)) ||
        (view && (request.Mode != TYE_ABI_ACCESS_READ || request.NativeType || request.PayloadSize ||
            request.PayloadAlignment || !key.ViewId || !key.LayoutHash || !key.Version || key.Reserved)))
        return Output::Failure("resource.binding_declaration_invalid", "A complete explicit representation and version policy are required.");
    return DeclarePayloadAccess(abi::ResourceLeaseRequest{
        .StructSize = sizeof(abi::ResourceLeaseRequest),
        .Access = request.Mode == TYE_ABI_ACCESS_WRITE ? abi::AccessMode::Write : abi::AccessMode::Read,
        .Type = request.StableType, .Resource = {request.Resource.Index, request.Resource.Generation},
        .ExpectedPayloadRevision = capture ? 1 : request.ExpectedPayloadRevision,
        .PayloadSize = native ? request.PayloadSize : 1,
        .PayloadAlignment = native ? request.PayloadAlignment : 1,
        .Execution = {.CommandHost = command.Host, .CommandSlot = command.Slot, .CommandGeneration = command.Generation}},
        request.NativeType, consumer, candidate, request.ViewKey, authority, &request);
}

Result<abi::ResourceAccessBindingView>
ResourceManager::DeclarePayloadAccess(
    abi::ResourceLeaseRequest request, const void* nativeType,
    ModuleGenerationOwner nativeOwner, ResourceReloadTransaction* candidate, TyeResourceViewKeyV1 view,
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority,
    const TyeResourceBindingRequestV1* complete) {
    if (!_payloadLeaseProviderId)
        return Result<abi::ResourceAccessBindingView>::Failure("resource.lease_provider_exhausted", "The Host Resource payload provider identity is exhausted.");
    auto admitted = BeginConfigurationOperation(authority);
    if (!admitted) return Result<abi::ResourceAccessBindingView>::Failure(admitted.GetError());
    if (!IsBindingResourceLeaseRequest(request)) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.lease_request_invalid",
            "A Resource payload declaration requires a complete Handle, contract, revision, and Command identity.");
    }

    const ResourceSlotHandle handle{
        request.Resource.Index, request.Resource.Generation};
    auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    const auto* candidateIdentity = candidate;
    if (candidate && (candidate->IsCommitted() || !candidate->_codecUpgrade))
        return Result<abi::ResourceAccessBindingView>::Failure("resource.codec_candidate_expired", "The declaration candidate has retired.");
    if (candidate && !candidate->SelectsCodec(request.Type)) candidate = nullptr;
    const auto payload = candidate ? candidate->PreparedPayload(handle)
        : (resource ? resource->Payload : nullptr);
    if (resource == nullptr || resource->Type != request.Type ||
        payload == nullptr || resource->LayoutProof == nullptr) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.lease_stale",
            "The Resource payload declaration references a stale Handle or missing payload.");
    }
    if (request.Access == abi::AccessMode::Write &&
        resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.read_only", "A shared read-only resource cannot declare write access.");
    }
    const auto* interface = payload->Value.Interface();
    const auto revision =
        payload->ContentRevision.load(std::memory_order_acquire);
    const auto layoutRevision =
        resource->LayoutProof->Revision.load(std::memory_order_acquire);
    if (complete && interface) {
        if (complete->VersionPolicy == TYE_RESOURCE_VERSION_CAPTURE)
            request.ExpectedPayloadRevision = revision;
        else if (complete->ExpectedLayoutRevision != layoutRevision)
            return Result<abi::ResourceAccessBindingView>::Failure("resource.lease_stale", "The exact layout revision changed.");
        if (view.ViewId) {
            if (interface->Size() > UINT32_MAX || interface->Alignment() > UINT32_MAX)
                return Result<abi::ResourceAccessBindingView>::Failure("resource.lease_contract_mismatch", "The selected codec payload layout is unsupported.");
            request.PayloadSize = static_cast<std::uint32_t>(interface->Size());
            request.PayloadAlignment = static_cast<std::uint32_t>(interface->Alignment());
        }
    }
    if (interface == nullptr || interface->Type() != request.Type ||
        interface->Size() != request.PayloadSize ||
        interface->Alignment() != request.PayloadAlignment ||
        (nativeType && !interface->AllowsNative(nativeType, nativeOwner)) ||
        (view.ViewId && (request.Access != abi::AccessMode::Read || !interface->View(view)))) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.lease_contract_mismatch",
            "The Resource payload does not match the requested stable type, size, or alignment.");
    }
    if (revision != request.ExpectedPayloadRevision || layoutRevision == 0) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.lease_stale",
            "The Resource payload revision or layout changed before access declaration.");
    }

    std::shared_ptr<BindingPreparation> preparation;
    try {
        preparation = std::allocate_shared<BindingPreparation>(detail::ResourceMetadataAllocator<BindingPreparation>(_metadataMemory));
        preparation->Payload = payload;
        preparation->Revision = revision;
        preparation->Configuration = authority;
        preparation->Candidate = candidateIdentity;
        preparation->Consumer = nativeOwner;
        if (candidate) {
            auto active = candidate->CandidateLoadAuthority(handle);
            if (!active) return Result<abi::ResourceAccessBindingView>::Failure(active.GetError());
            preparation->CandidateAuthority = std::move(active).Value();
        }
    } catch (...) {
        return Result<abi::ResourceAccessBindingView>::Failure("resource.lease_token_allocation_failed", "The declaration could not reserve original version evidence.");
    }
    auto tokenLock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
    const auto id = TakeIdentity(_nextPayloadToken);
    if (!id) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.lease_token_exhausted",
            "The Resource payload token identity space is exhausted.");
    }
    if (ConsumePayloadLeaseAllocationFailureForTest(
            resource_manager_test::PayloadLeaseAllocationFailure::
                BindingToken)) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.lease_token_allocation_failed",
            "ResourceManager could not retain the payload binding token.");
    }
    try {
        _payloadTokens.emplace(
            id,
            PayloadTokenRecord{
                .Kind = PayloadTokenKind::Binding,
                .Command = LogicalCommandId{
                    request.Execution.CommandHost,
                    request.Execution.CommandSlot,
                    request.Execution.CommandGeneration},
                .Access = request.Access,
                .Type = request.Type,
                .Handle = handle,
                .PayloadSize = request.PayloadSize,
                .PayloadAlignment = request.PayloadAlignment,
                .LayoutRevision = layoutRevision,
                .LayoutProof = resource->LayoutProof,
                .NativeType = nativeType,
                .NativeOwner = nativeOwner,
                .ViewKey = view,
                .Preparation = std::move(preparation),
            });
    } catch (...) {
        return Result<abi::ResourceAccessBindingView>::Failure(
            "resource.lease_token_allocation_failed",
            "ResourceManager could not retain the payload binding token.");
    }

    return Result<abi::ResourceAccessBindingView>::Success(
        abi::ResourceAccessBindingView{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ResourceAccessBindingView)),
            .Token = abi::ResourceLeaseToken{id, _payloadLeaseProviderId},
            .LayoutRevision = layoutRevision,
            .LayoutContext = resource->LayoutProof.get(),
            .ValidateLayout = [](const void* context,
                                 std::uint64_t expected) noexcept {
                if (context == nullptr || expected == 0) return 0u;
                const auto* proof = static_cast<
                    const detail::ResourceLayoutProofState*>(context);
                return proof->Revision.load(std::memory_order_acquire) ==
                               expected
                           ? 1u
                           : 0u;
            },
            .TryClaimLayout = [](void* context,
                                 std::uint64_t expected) noexcept {
                if (context == nullptr || expected == 0) return 0u;
                return static_cast<detail::ResourceLayoutProofState*>(context)
                               ->TryClaim(expected)
                           ? 1u
                           : 0u;
            },
            .ReleaseLayoutClaim = [](void* context) noexcept {
                if (context != nullptr) {
                    static_cast<detail::ResourceLayoutProofState*>(context)
                        ->ReleaseClaim();
                }
            },
        });
}

HostAdmissionRoute ResourceAccessProof::NewUseAdmissionRoute() const noexcept {
    if (!_provider) return {};
    return {_provider, &_provider->Mutex, [](const void* context) noexcept {
        const auto& provider = *static_cast<const detail::ResourceHostProviderState*>(context);
        return provider.Resources && provider.Lifecycle == detail::ResourceHostProviderLifecycle::Active;
    }};
}

bool ResourceAccessProof::IsCurrent() const noexcept {
    return (!_sourceScope || (_bindingSource ? _sourceScope->BindingSourceLive(_bindingSource, false)
        : _sourceScope->SourceLive(_acquisition, false))) &&
        _payload && _payload->ContentRevision.load(std::memory_order_acquire) == _revision &&
        _access.Layout.IsValid() &&
        _access.Layout.Validate(_access.Layout.Context, _access.Key, _access.Layout.Revision);
}
bool ResourceAccessProof::PublicationReady() const noexcept {
    return IsCurrent() && (!_sourceScope || (_bindingSource ? _sourceScope->BindingSourceLive(_bindingSource, true)
        : _sourceScope->SourceLive(_acquisition, true)));
}

Result<void> ResourceManager::ValidateAccessProofRuntime(const ResourceAccessProof& proof,
    const abi::ExecutionContextIdentity& execution, CommandAccessMode mode, bool stableView) const {
    if (!execution.IsValid() || proof.Access().Command != LogicalCommandId{
            execution.CommandHost, execution.CommandSlot, execution.CommandGeneration} ||
        !(stableView ? proof.AllowsView(mode) : proof.AllowsNative(mode)) || proof.Access().Key.Provider != _payloadLeaseProviderId)
        return Result<void>::Failure("resource.access_runtime_mismatch", "The current Command and selected representation must match the original proof.");
    const auto& key = proof.Access().Key;
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get({static_cast<std::uint32_t>(key.Object >> 32), static_cast<std::uint32_t>(key.Object)});
    if (!resource || resource->Type != key.Type || resource->Payload != proof._payload ||
        resource->LayoutProof != proof._layout || !proof._layout ||
        proof._layout->Revision.load(std::memory_order_acquire) != proof.Access().Layout.Revision)
        return Result<void>::Failure("resource.access_runtime_stale", "The compiled payload version or layout is no longer current.");
    return Result<void>::Success();
}

Result<abi::ResourcePayloadView> ResourceManager::BorrowAccessProof(const ResourceAccessProof& proof,
    const abi::ExecutionContextIdentity& execution, CommandAccessMode mode, bool stableView) {
    auto valid = ValidateAccessProofRuntime(proof, execution, mode, stableView);
    if (!valid) return Result<abi::ResourcePayloadView>::Failure(valid.GetError());
    const auto& key = proof.Access().Key;
    PayloadTokenRecord record;
    record.Command = proof.Access().Command;
    record.Access = mode == CommandAccessMode::Write ? abi::AccessMode::Write : abi::AccessMode::Read;
    record.Type = key.Type;
    record.Handle = {static_cast<std::uint32_t>(key.Object >> 32), static_cast<std::uint32_t>(key.Object)};
    record.PayloadSize = static_cast<std::uint32_t>(proof._extent);
    record.PayloadAlignment = static_cast<std::uint32_t>(proof._alignment);
    record.LayoutRevision = proof.Access().Layout.Revision; record.LayoutProof = proof._layout;
    record.NativeType = stableView ? nullptr : proof._nativeType; record.NativeOwner = proof._consumer;
    if (stableView) record.ViewKey = proof._view;
    // Explicit representation: never inherit the other simultaneous declaration.
    return BorrowPayloadRecord({}, abi::ResourceLeaseRequest{
        .StructSize = sizeof(abi::ResourceLeaseRequest), .Access = record.Access, .Type = record.Type,
        .Resource = {record.Handle.Index, record.Handle.Generation},
        .ExpectedPayloadRevision = proof._payload->ContentRevision.load(std::memory_order_acquire),
        .PayloadSize = record.PayloadSize, .PayloadAlignment = record.PayloadAlignment, .Execution = execution},
        record, proof._payload);
}

namespace {
class ResourceDelegatedReservation final : public ResourceAccessReservation {
public:
    ResourceProviderCall Call;
    std::shared_ptr<detail::ResourcePayloadLeaseState> Lease;
    HostBorrowIdentity Origin;
    abi::ResourceLeaseToken Token;
    ~ResourceDelegatedReservation() override { ReleasePhysical(); }
    void ReleasePhysical() noexcept override {
        if (Token.IsValid()) {
            static_cast<void>(Call.Resources().ReleaseAccessReservation(Token));
            Token = {};
        }
    }
};
}

Result<std::shared_ptr<ResourceAccessReservation>> ResourceManager::ReserveAccessProof(
    const ResourceAccessProof& proof, CommandAccessMode mode, const HostBorrowIdentity& origin, bool stableView) {
    using Output = Result<std::shared_ptr<ResourceAccessReservation>>;
    if (!(stableView ? proof.AllowsView(mode) : proof.AllowsNative(mode)) || proof.Access().Key.Provider != _payloadLeaseProviderId || origin.IsTask() ||
        !origin.Invocation || !origin.Execution || !origin.Plan || !origin.Partition || !origin.OriginEpoch ||
        origin.OwnerIndex != proof._consumer.Module.Index || origin.OwnerGeneration != proof._consumer.Module.Generation ||
        origin.CodeGeneration != proof._consumer.CodeGeneration || !origin.ScopeKind || !origin.ScopeGeneration ||
        LogicalCommandId{origin.CommandHost, origin.CommandSlot, origin.CommandGeneration} != proof.Access().Command)
        return Output::Failure("resource.access_mode_denied", "The original proof does not cover this occupation.");
    try {
        auto reservation = std::allocate_shared<ResourceDelegatedReservation>(
            detail::ResourceMetadataAllocator<ResourceDelegatedReservation>(proof._memory));
        reservation->Origin = origin;
        if (!reservation->Call.Begin(proof._provider))
            return Output::Failure("resource.host_closed", "New Resource occupations are closed.");
        const auto access = mode == CommandAccessMode::Write ? abi::AccessMode::Write : abi::AccessMode::Read;
        reservation->Lease = std::allocate_shared<detail::ResourcePayloadLeaseState>(
            detail::ResourceMetadataAllocator<detail::ResourcePayloadLeaseState>(proof._memory),
            proof._payload, access, proof._payload->ContentRevision.load());
        if (!reservation->Lease->OwnsLock())
            return Output::Failure("resource.lease_busy", "The original payload has a conflicting physical user.");
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto id = TakeIdentity(_nextPayloadToken);
        if (!id)
            return Output::Failure("resource.lease_token_exhausted", "Resource occupation identities exhausted.");
        PayloadTokenRecord record;
        record.Kind = PayloadTokenKind::Occupation; record.Access = access;
        record.Command = proof.Access().Command; record.NativeOwner = proof._consumer;
        record.Authority = origin; // occupation provenance; no Task or borrowed bytes yet
        record.Lease = reservation->Lease; record.Type = proof.Access().Key.Type;
        record.LayoutProof = proof._layout; record.LayoutRevision = proof.Access().Layout.Revision;
        _payloadTokens.emplace(id, std::move(record));
        reservation->Token = {id, _payloadLeaseProviderId};
        NotifyPayloadLeaseForTest(resource_manager_test::PayloadLeasePhase::OccupationInserted);
        return Output::Success(std::move(reservation));
    } catch (...) { return Output::Failure("resource.access_allocation_failed", "Resource occupation preparation failed."); }
}

Result<void> ResourceManager::ReleaseAccessReservation(abi::ResourceLeaseToken token) {
    PayloadTokenRecord released;
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        auto found = _payloadTokens.find(token.Id);
        if (token.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            found->second.Kind != PayloadTokenKind::Occupation)
            return Result<void>::Failure("resource.occupation_stale", "The original occupation is no longer active.");
        released = std::move(found->second); _payloadTokens.erase(found);
    }
    released.Lease->ReleasePhysical();
    return Result<void>::Success();
}

Result<abi::ResourcePayloadView> ResourceManager::BorrowTaskAccessProof(const ResourceAccessProof& proof,
    const std::shared_ptr<ResourceAccessReservation>& retained, const HostBorrowIdentity& identity, CommandAccessMode mode, bool stableView) {
    using Output = Result<abi::ResourcePayloadView>;
    auto reservation = std::dynamic_pointer_cast<ResourceDelegatedReservation>(retained);
    if (!identity.IsTask() || !identity.Invocation || !identity.GroupProvider || !identity.GroupGeneration || !identity.TaskGeneration ||
        !identity.Execution || !identity.Plan || !identity.Partition || !identity.OriginEpoch ||
        identity.OwnerIndex != proof._consumer.Module.Index || identity.OwnerGeneration != proof._consumer.Module.Generation ||
        identity.CodeGeneration != proof._consumer.CodeGeneration || !identity.ScopeKind || !identity.ScopeGeneration ||
        LogicalCommandId{identity.CommandHost, identity.CommandSlot, identity.CommandGeneration} != proof.Access().Command ||
        !(stableView ? proof.AllowsView(mode) : proof.AllowsNative(mode)) || !reservation || !reservation->Token.IsValid() ||
        identity.Execution != reservation->Origin.Execution || identity.Plan != reservation->Origin.Plan ||
        identity.Partition != reservation->Origin.Partition || identity.OriginEpoch != reservation->Origin.OriginEpoch ||
        identity.ScopeKind != reservation->Origin.ScopeKind || identity.ScopeIdentity != reservation->Origin.ScopeIdentity ||
        identity.ScopeGeneration != reservation->Origin.ScopeGeneration ||
        reservation->Lease->Payload() != proof._payload || !reservation->Lease->OwnsLock() ||
        (mode == CommandAccessMode::Write && reservation->Lease->Access() != abi::AccessMode::Write))
        return Output::Failure("resource.task_authority_mismatch", "Task authority and the original occupation must agree.");
    PayloadTokenRecord record;
    record.Command = proof.Access().Command; // provenance, not current Command authority
    record.Access = mode == CommandAccessMode::Write ? abi::AccessMode::Write : abi::AccessMode::Read;
    record.Type = proof.Access().Key.Type;
    record.Handle = {static_cast<std::uint32_t>(proof.Access().Key.Object >> 32), static_cast<std::uint32_t>(proof.Access().Key.Object)};
    record.PayloadSize = static_cast<std::uint32_t>(proof._extent); record.PayloadAlignment = static_cast<std::uint32_t>(proof._alignment);
    record.LayoutProof = proof._layout; record.LayoutRevision = proof.Access().Layout.Revision;
    record.NativeType = stableView ? nullptr : proof._nativeType; record.NativeOwner = proof._consumer;
    if (stableView) record.ViewKey = proof._view;
    // Execution carries origin provenance solely for the shared validation core;
    // Authority.IsTask is the discriminator used by every release/query/cleanup path.
    return BorrowPayloadRecord({}, abi::ResourceLeaseRequest{
        .StructSize = sizeof(abi::ResourceLeaseRequest), .Access = record.Access, .Type = record.Type,
        .Resource = {record.Handle.Index, record.Handle.Generation},
        .ExpectedPayloadRevision = proof._payload->ContentRevision.load(),
        .PayloadSize = record.PayloadSize, .PayloadAlignment = record.PayloadAlignment,
        .Execution = {identity.Execution, identity.OriginEpoch, identity.CommandHost, identity.CommandSlot, identity.CommandGeneration}},
        record, proof._payload, reservation->Lease, identity);
}

Result<void> ResourceManager::ReleaseTaskPayload(abi::ResourceLeaseToken token, const HostBorrowIdentity& identity) {
    PayloadTokenRecord released;
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        auto found = _payloadTokens.find(token.Id);
        if (!identity.IsTask() || token.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            found->second.Kind != PayloadTokenKind::Lease || found->second.Authority != identity)
            return Result<void>::Failure("resource.task_authority_mismatch", "The lease belongs to another Task invocation.");
        released = std::move(found->second); _payloadTokens.erase(found);
    }
    released.Lease->Finish();
    return Result<void>::Success();
}

Result<std::shared_ptr<ResourceAccessInvocation>> ResourceAccessProof::AdmitAccess(
    std::shared_ptr<const ResourceAccessProof> proof, const abi::ExecutionContextIdentity& execution, CommandAccessMode mode, bool stableView) {
    using Output = Result<std::shared_ptr<ResourceAccessInvocation>>;
    class Invocation final : public ResourceAccessInvocation {
    public:
        ResourceProviderCall Call;
        std::shared_ptr<const ResourceAccessProof> Proof;
        abi::ExecutionContextIdentity Execution;
        CommandAccessMode Mode;
        bool StableView = false;
        bool LayoutClaimed = false;
        ~Invocation() override {
            if (LayoutClaimed) Proof->Access().Layout.ReleaseClaim(Proof->Access().Layout.Context);
        }
        Result<abi::ResourcePayloadView> Borrow(CommandAccessMode mode) override {
            if (StableView) return Result<abi::ResourcePayloadView>::Failure("resource.representation_mismatch", "View cannot expose native bytes.");
            if (mode != CommandAccessMode::Read && mode != Mode)
                return Result<abi::ResourcePayloadView>::Failure("resource.access_mode_denied", "Read authority cannot be promoted.");
            return Call.Resources().BorrowAccessProof(*Proof, Execution, mode);
        }
        Result<void> Release(abi::ResourceLeaseToken token) override {
            return StableView ? Call.Resources().ReleaseViewPayload(token, Execution) : Call.Resources().ReleaseNativePayload(token, Execution);
        }
        Result<abi::ResourcePayloadView> QueryNative(abi::ResourceLeaseToken token) override {
            if (StableView) return Result<abi::ResourcePayloadView>::Failure("resource.representation_mismatch", "View cannot query native bytes.");
            return Call.Resources().QueryNativePayload(token, Execution);
        }
        Result<abi::ResourcePayloadView> QueryTaskNative(abi::ResourceLeaseToken token, const HostBorrowIdentity& identity) override {
            if (StableView || !identity.IsTask()) return Result<abi::ResourcePayloadView>::Failure("resource.representation_mismatch", "Native Task authority is required.");
            return Call.Resources().QueryTaskNativePayload(token, identity);
        }
        Result<TyeAbiResourceViewV1> BorrowView() override {
            using Output = Result<TyeAbiResourceViewV1>;
            if (!StableView) return Output::Failure("resource.representation_mismatch", "Native cannot export a View.");
            auto borrowed = Call.Resources().BorrowAccessProof(*Proof, Execution, CommandAccessMode::Read, true);
            if (!borrowed) return Output::Failure(borrowed.GetError());
            auto view = QueryView(borrowed.Value().Token);
            if (!view) static_cast<void>(Release(borrowed.Value().Token));
            return view;
        }
        Result<TyeAbiResourceViewV1> QueryView(abi::ResourceLeaseToken token) override {
            if (!StableView) return Result<TyeAbiResourceViewV1>::Failure("resource.representation_mismatch", "Native cannot query a View.");
            return Call.Resources().QueryViewPayload(token, Execution);
        }
        Result<std::shared_ptr<ResourceAccessReservation>> Reserve(CommandAccessMode mode, const HostBorrowIdentity& origin) override {
            if (mode != CommandAccessMode::Read && mode != Mode)
                return Result<std::shared_ptr<ResourceAccessReservation>>::Failure("resource.access_mode_denied", "Read authority cannot be promoted.");
            return Call.Resources().ReserveAccessProof(*Proof, mode, origin, StableView);
        }
        Result<abi::ResourcePayloadView> BorrowTask(const std::shared_ptr<ResourceAccessReservation>& reservation,
            const HostBorrowIdentity& identity, CommandAccessMode mode) override {
            if (StableView) return Result<abi::ResourcePayloadView>::Failure("resource.representation_mismatch", "View cannot expose native Task bytes.");
            if (mode != CommandAccessMode::Read && mode != Mode)
                return Result<abi::ResourcePayloadView>::Failure("resource.access_mode_denied", "Read authority cannot be promoted.");
            return Call.Resources().BorrowTaskAccessProof(*Proof, reservation, identity, mode);
        }
        Result<void> ReleaseTask(abi::ResourceLeaseToken token, const HostBorrowIdentity& identity) override {
            return Call.Resources().ReleaseTaskPayload(token, identity);
        }
        Result<TyeAbiResourceViewV1> BorrowTaskView(const std::shared_ptr<ResourceAccessReservation>& reservation,
            const HostBorrowIdentity& identity) override {
            using Output = Result<TyeAbiResourceViewV1>;
            if (!StableView) return Output::Failure("resource.representation_mismatch", "Native cannot export a Task View.");
            auto borrowed = Call.Resources().BorrowTaskAccessProof(*Proof, reservation, identity, CommandAccessMode::Read, true);
            if (!borrowed) return Output::Failure(borrowed.GetError());
            auto view = QueryTaskView(borrowed.Value().Token, identity);
            if (!view) static_cast<void>(ReleaseTask(borrowed.Value().Token, identity));
            return view;
        }
        Result<TyeAbiResourceViewV1> QueryTaskView(abi::ResourceLeaseToken token, const HostBorrowIdentity& identity) override {
            if (!StableView || !identity.IsTask())
                return Result<TyeAbiResourceViewV1>::Failure("resource.representation_mismatch", "Task View requires its original representation and authority.");
            return Call.Resources().QueryViewPayload(token,
                {identity.Execution, identity.OriginEpoch, identity.CommandHost, identity.CommandSlot, identity.CommandGeneration}, identity);
        }
    };
    if (!proof || !proof->_access.Layout.IsValid() ||
        !proof->_access.Layout.Validate(proof->_access.Layout.Context, proof->_access.Key, proof->_access.Layout.Revision))
        return Output::Failure("resource.access_runtime_stale", "The original preparation authority or layout has retired.");
    try {
        auto invocation = std::allocate_shared<Invocation>(detail::ResourceMetadataAllocator<Invocation>(proof->_memory));
        if (!invocation->Call.Begin(proof->_provider))
            return Output::Failure("resource.host_closed", "New Resource invocations are closed.");
        invocation->Proof = proof;
        if (!proof->_access.Layout.TryClaim(proof->_access.Layout.Context, proof->_access.Key, proof->_access.Layout.Revision))
            return Output::Failure("resource.access_runtime_stale", "The compiled layout cannot admit a running Command.");
        invocation->LayoutClaimed = true;
        auto valid = invocation->Call.Resources().ValidateAccessProofRuntime(*proof, execution, mode, stableView);
        if (!valid) return Output::Failure(valid.GetError());
        invocation->Proof = std::move(proof); invocation->Execution = execution; invocation->Mode = mode; invocation->StableView = stableView;
        return Output::Success(std::move(invocation));
    } catch (...) {
        return Output::Failure("resource.access_allocation_failed", "Resource invocation preparation failed before any borrow.");
    }
}

Result<std::shared_ptr<const ResourceAccessProof>> ResourceManager::CaptureAccessProofVersion(
    CommandAccessDeclaration access, ModuleGenerationOwner consumer, const void* nativeType,
    CommandAccessMode nativeMode, TyeResourceViewKeyV1 view, ResourceReloadTransaction* candidate,
    const std::shared_ptr<detail::ManagedResourcePayload>& expectedPayload, std::uint64_t expectedRevision) {
    using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
    if (!consumer.IsValid() || !access.Command.IsValid() || !access.Layout.IsValid())
        return Output::Failure("resource.access_proof_invalid", "An authenticated consumer and layout proof are required.");
    try {
        auto proof = std::allocate_shared<ResourceAccessProof>(detail::ResourceMetadataAllocator<ResourceAccessProof>(_metadataMemory));
        proof->_access = std::move(access); proof->_consumer = consumer;
        proof->_nativeType = nativeType; proof->_nativeMode = nativeMode; proof->_view = view;
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto& key = proof->_access.Key;
        const ResourceSlotHandle handle{static_cast<std::uint32_t>(key.Object >> 32), static_cast<std::uint32_t>(key.Object)};
        const auto* resource = _resources.Get(handle);
        if (candidate && (candidate->IsCommitted() || !candidate->_codecUpgrade))
            return Output::Failure("resource.codec_candidate_expired", "Candidate proof cannot use the published-provider fallback.");
        if (key.Domain != ResourceCommandAccessDomain || key.Provider != _payloadLeaseProviderId ||
            !resource || resource->Type != key.Type || !resource->LayoutProof ||
            !proof->_access.Layout.Validate(proof->_access.Layout.Context, key, proof->_access.Layout.Revision))
            return Output::Failure("resource.access_proof_stale", "The original resource/layout proof is no longer valid.");
        if (candidate && !candidate->SelectsCodec(key.Type)) candidate = nullptr;
        auto payload = candidate ? candidate->PreparedPayload(handle) : resource->Payload;
        // Write Finish advances content outside _resourceMutex. Compare and
        // retain one observation; later changes invalidate publication instead
        // of silently replacing the original Binding preparation revision.
        const auto capturedRevision = payload ? payload->ContentRevision.load(std::memory_order_acquire) : 0;
        if (expectedPayload && (payload != expectedPayload ||
            capturedRevision != expectedRevision))
            return Output::Failure("resource.access_proof_stale", "The original Binding payload/content version changed before proof capture.");
        NotifyPayloadLeaseForTest(resource_manager_test::PayloadLeasePhase::ProofRevisionValidated);
        const auto* codec = payload ? payload->Value.Interface() : nullptr;
        if (!codec || (nativeType && !codec->AllowsNative(nativeType, consumer)) ||
            (view.ViewId && !codec->View(view)) ||
            (proof->_access.Mode == CommandAccessMode::Write && resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly))
            return Output::Failure("resource.access_representation_mismatch", "The original codec declaration does not authorize this representation or mode.");
        proof->_revision = capturedRevision;
        proof->_providerOwner = codec->ProviderOwner();
        proof->_address = reinterpret_cast<std::uintptr_t>(payload->Value.Data());
        proof->_extent = codec->Size(); proof->_alignment = codec->Alignment();
        proof->_payload = std::move(payload);
        proof->_provider = _hostProviderState;
        proof->_layout = resource->LayoutProof;
        proof->_memory = _metadataMemory;
        return Output::Success(std::move(proof));
    } catch (...) {
        return Output::Failure("resource.access_proof_allocation_failed", "The Host could not retain the original resource proof.");
    }
}

Result<std::shared_ptr<const ResourceAccessProof>> ResourceManager::CaptureBindingAccessProof(
    std::uint64_t provider, abi::ResourceLeaseToken token, LogicalCommandId command,
    ModuleGenerationOwner consumer, ResourceReloadTransaction* candidate,
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority) {
    using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
    std::uint64_t layout = 0;
    CommandAccessMode mode;
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (provider != _payloadLeaseProviderId || token.Generation != provider || !token.IsValid() ||
            found == _payloadTokens.end() || found->second.Kind != PayloadTokenKind::Binding ||
            found->second.Command != command)
            return Output::Failure("resource.access_source_mismatch", "Only this Command's original Binding may supply source metadata.");
        layout = found->second.LayoutRevision;
        mode = found->second.Access == abi::AccessMode::Write ? CommandAccessMode::Write : CommandAccessMode::Read;
    }
    // Re-enter the same validator: no captured token metadata bypasses its
    // provider/generation, codec owner, candidate or configuration checks.
    return CaptureBindingAccessProof(provider, token, layout, command, consumer, mode, candidate, authority);
}

Result<std::shared_ptr<const ResourceAccessProof>> ResourceManager::CaptureBindingAccessProof(
    std::uint64_t provider, abi::ResourceLeaseToken token, std::uint64_t layoutRevision,
    LogicalCommandId command, ModuleGenerationOwner consumer, CommandAccessMode mode,
    ResourceReloadTransaction* candidate, const std::shared_ptr<const ResourceConfigurationAuthority>& authority) try {
    using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
    auto admitted = BeginConfigurationOperation(authority);
    if (!admitted) return Output::Failure(admitted.GetError());
    if (candidate && !candidate->DisableNoAction(resource_manager_test::ReloadDisableReason::CaptureBindingAccessProof))
        return Output::Failure("resource.codec_candidate_expired", "Candidate publication has been claimed.");
    if (provider != _payloadLeaseProviderId || token.Generation != provider || !token.IsValid() ||
        !layoutRevision || !command.IsValid() || !consumer.IsValid() ||
        (mode != CommandAccessMode::Read && mode != CommandAccessMode::Write))
        return Output::Failure("resource.access_source_invalid", "Binding proof requires the exact provider, token, layout and consumer.");
    PayloadTokenRecord record;
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (found == _payloadTokens.end() || found->second.Kind != PayloadTokenKind::Binding ||
            found->second.Command != command || found->second.LayoutRevision != layoutRevision ||
            (mode == CommandAccessMode::Write && found->second.Access != abi::AccessMode::Write))
            return Output::Failure("resource.access_source_mismatch", "Only this Command's binding and declared mode may be exported.");
        record = found->second;
    }
    if (!record.Preparation || record.Preparation->Candidate != candidate ||
        record.Preparation->Configuration != authority ||
        (record.Preparation->Consumer.IsValid() && record.Preparation->Consumer != consumer) ||
        (record.Preparation->CandidateAuthority && !record.Preparation->CandidateAuthority->load(std::memory_order_acquire)))
        return Output::Failure("resource.access_source_mismatch", "The original Binding preparation route or consumer does not match.");
    // Reuse the Manager's existing layout claim object; a token is not a root id.
    const CommandAccessKey key{ResourceCommandAccessDomain, provider,
        (std::uint64_t(record.Handle.Index) << 32) | record.Handle.Generation, record.Type};
    struct Evidence final {
        std::shared_ptr<detail::ResourceLayoutProofState> Layout;
        std::shared_ptr<std::atomic<bool>> Candidate;
        std::shared_ptr<const ResourceConfigurationAuthority> Configuration;
        CommandAccessKey Key;
        bool Valid(CommandAccessKey key, std::uint64_t revision) const noexcept {
            return Key == key && Layout && Layout->Revision.load(std::memory_order_acquire) == revision &&
                (!Candidate || Candidate->load(std::memory_order_acquire)) &&
                (!Configuration || !Configuration->IsCancellationRequested());
        }
    };
    std::shared_ptr<Evidence> evidence;
    try { evidence = std::allocate_shared<Evidence>(detail::ResourceMetadataAllocator<Evidence>(_metadataMemory)); }
    catch (...) { return Output::Failure("resource.access_proof_allocation_failed", "The Host cannot retain binding evidence."); }
    evidence->Layout = record.LayoutProof; evidence->Key = key; evidence->Configuration = authority;
    evidence->Candidate = record.Preparation->CandidateAuthority;
    if (candidate) {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        if (candidate->IsCommitted() || !candidate->_codecUpgrade)
            return Output::Failure("resource.codec_candidate_expired", "Candidate proof cannot use the published-provider fallback.");
        if (candidate->SelectsCodec(record.Type)) {
            auto active = candidate->CandidateLoadAuthority(record.Handle);
            if (!active) return Output::Failure(active.GetError());
            evidence->Candidate = std::move(active).Value();
        }
    }
    CommandAccessDeclaration access{command, key, mode, "resource-binding-proof",
        CommandAccessLayoutEvidence{layoutRevision, evidence.get(),
            [](const void* p, CommandAccessKey key, std::uint64_t revision) noexcept {
                return static_cast<const Evidence*>(p)->Valid(key, revision);
            },
            [](const void* p, CommandAccessKey key, std::uint64_t revision) noexcept {
                const auto& e = *static_cast<const Evidence*>(p);
                return e.Valid(key, revision) && e.Layout->TryClaim(revision);
            },
            [](const void* p) noexcept {
                static_cast<const Evidence*>(p)->Layout->ReleaseClaim();
            }, std::move(evidence)}};
    auto proof = CaptureAccessProofVersion(std::move(access), consumer, record.NativeType,
        record.Access == abi::AccessMode::Write ? CommandAccessMode::Write : CommandAccessMode::Read,
        record.ViewKey, candidate, record.Preparation->Payload, record.Preparation->Revision);
    if (!proof) return proof;
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (found == _payloadTokens.end() || found->second.Kind != PayloadTokenKind::Binding ||
            found->second.Command != command || found->second.LayoutProof != record.LayoutProof)
            return Output::Failure("resource.access_source_mismatch", "The binding retired before proof publication.");
    }
    return proof;
} catch (...) {
    return Result<std::shared_ptr<const ResourceAccessProof>>::Failure(
        "resource.access_proof_allocation_failed", "Binding proof preparation failed without publishing an owner.");
}

Result<abi::ResourcePayloadView> ResourceManager::BorrowPayload(
    abi::ResourceLeaseToken binding,
    const abi::ResourceLeaseRequest& request) {
    if (!binding.IsValid() ||
        binding.Generation != _payloadLeaseProviderId ||
        !IsBorrowResourceLeaseRequest(request)) {
        return Result<abi::ResourcePayloadView>::Failure(
            "resource.lease_request_invalid",
            "A Resource payload borrow requires a valid binding token and ExecutionSet identity.");
    }

    PayloadTokenRecord bindingRecord;
    {
        auto tokenLock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(binding.Id);
        if (found == _payloadTokens.end() ||
            found->second.Kind != PayloadTokenKind::Binding) {
            return Result<abi::ResourcePayloadView>::Failure(
                "resource.lease_invalid",
                "The Resource payload binding token is stale or unknown.");
        }
        bindingRecord = found->second;
    }

    return BorrowPayloadRecord(binding, request, bindingRecord);
}

Result<abi::ResourcePayloadView> ResourceManager::BorrowPayloadRecord(
    abi::ResourceLeaseToken binding, const abi::ResourceLeaseRequest& request,
    const PayloadTokenRecord& bindingRecord,
    const std::shared_ptr<detail::ManagedResourcePayload>& expectedPayload,
    const std::shared_ptr<detail::ResourcePayloadLeaseState>& occupation,
    const HostBorrowIdentity& taskAuthority) {
    const LogicalCommandId command{
        request.Execution.CommandHost,
        request.Execution.CommandSlot,
        request.Execution.CommandGeneration};
    const ResourceSlotHandle handle{
        request.Resource.Index, request.Resource.Generation};
    if (bindingRecord.Command != command ||
        bindingRecord.Access != request.Access ||
        bindingRecord.Type != request.Type ||
        bindingRecord.Handle != handle ||
        bindingRecord.PayloadSize != request.PayloadSize ||
        bindingRecord.PayloadAlignment != request.PayloadAlignment) {
        return Result<abi::ResourcePayloadView>::Failure(
            "resource.lease_context_mismatch",
            "The Resource payload binding belongs to another Command, Handle, type, or access mode.");
    }

    std::shared_ptr<detail::ManagedResourcePayload> payload;
    ModuleGenerationOwner owner;
    {
        auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto* resource = _resources.Get(handle);
        if (resource == nullptr || resource->Type != request.Type ||
            resource->Payload == nullptr || (expectedPayload && resource->Payload != expectedPayload) || resource->LayoutProof == nullptr ||
            resource->LayoutProof != bindingRecord.LayoutProof ||
            resource->LayoutProof->Revision.load(std::memory_order_acquire) !=
                bindingRecord.LayoutRevision) {
            return Result<abi::ResourcePayloadView>::Failure(
                "resource.lease_stale",
                "The bound Resource Handle or layout proof has retired.");
        }
        payload = resource->Payload;
        if (request.Access == abi::AccessMode::Write &&
            resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly) {
            return Result<abi::ResourcePayloadView>::Failure(
                "resource.read_only", "A shared read-only resource cannot grant a write lease.");
        }
        owner = resource->Owner;
    }
    std::shared_ptr<detail::ResourcePayloadLeaseState> lease;
    NotifyPayloadLeaseForTest(resource_manager_test::PayloadLeasePhase::BeforeContentAdmission);
    const auto metadataProbe = PayloadLeaseMetadataForTesting.load(std::memory_order_acquire);
    const auto metadataBefore = metadataProbe ? _metadataMemory->Bytes() : 0;
    try {
        lease = std::allocate_shared<detail::ResourcePayloadLeaseState>(
            detail::ResourceMetadataAllocator<detail::ResourcePayloadLeaseState>(_metadataMemory),
            payload, request.Access, request.ExpectedPayloadRevision, occupation);
    } catch (...) {
        return Result<abi::ResourcePayloadView>::Failure(
            "resource.lease_allocation_failed",
            "ResourceManager could not allocate the payload lease record.");
    }
    if (metadataProbe) metadataProbe(metadataBefore, _metadataMemory->Bytes(), sizeof(detail::ResourcePayloadLeaseState));
    if (!lease->OwnsLock()) {
        return Result<abi::ResourcePayloadView>::Failure(
            "resource.lease_busy",
            "The Resource payload is currently held by a conflicting reader or writer.");
    }

    if (bindingRecord.ViewKey.ViewId) {
        const auto* codec = payload->Value.Interface();
        const auto* contract = codec ? codec->View(bindingRecord.ViewKey) : nullptr;
        if (!contract || request.Access != abi::AccessMode::Read)
            return Result<abi::ResourcePayloadView>::Failure("resource.view_unavailable", "The current payload does not provide this readonly view.");
        NotifyPayloadLeaseForTest(resource_manager_test::PayloadLeasePhase::BeforeViewAllocation);
        auto exported = lease->ExportView(*contract, _metadataMemory);
        if (!exported) return Result<abi::ResourcePayloadView>::Failure(exported.GetError());
    }

    {
        auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto* resource = _resources.Get(handle);
        const auto* interface = payload->Value.Interface();
        const auto currentRevision =
            payload->ContentRevision.load(std::memory_order_acquire);
        if (resource == nullptr || resource->Type != request.Type ||
            resource->Payload != payload ||
            resource->LayoutProof != bindingRecord.LayoutProof ||
            resource->LayoutProof->Revision.load(std::memory_order_acquire) !=
                bindingRecord.LayoutRevision ||
            resource->Owner != owner || interface == nullptr ||
            interface->Type() != request.Type ||
            interface->Size() != request.PayloadSize ||
            interface->Alignment() != request.PayloadAlignment ||
            (bindingRecord.NativeType && !interface->AllowsNative(bindingRecord.NativeType, bindingRecord.NativeOwner)) ||
            currentRevision != request.ExpectedPayloadRevision) {
            return Result<abi::ResourcePayloadView>::Failure(
                "resource.lease_stale",
                "The Resource payload changed after its revision was observed.");
        }
        if (request.Access == abi::AccessMode::Write &&
            currentRevision == std::numeric_limits<Revision>::max()) {
            return Result<abi::ResourcePayloadView>::Failure(
                "resource.revision_exhausted",
                "The Resource payload revision is exhausted and cannot accept a write lease.");
        }
        std::uint64_t leaseId = 0;
        {
            auto tokenLock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
            const auto activeBinding = _payloadTokens.find(binding.Id);
            if (!expectedPayload && (activeBinding == _payloadTokens.end() ||
                activeBinding->second.Kind != PayloadTokenKind::Binding ||
                activeBinding->second.Command != bindingRecord.Command ||
                activeBinding->second.LayoutRevision !=
                    bindingRecord.LayoutRevision ||
                activeBinding->second.LayoutProof !=
                    bindingRecord.LayoutProof)) {
                return Result<abi::ResourcePayloadView>::Failure(
                    "resource.lease_invalid",
                    "The Resource payload binding retired while the borrow was being prepared.");
            }
            leaseId = TakeIdentity(_nextPayloadToken);
            if (!leaseId) {
                return Result<abi::ResourcePayloadView>::Failure(
                    "resource.lease_token_exhausted",
                    "The Resource payload token identity space is exhausted.");
            }
            if (ConsumePayloadLeaseAllocationFailureForTest(
                    resource_manager_test::PayloadLeaseAllocationFailure::
                        LeaseToken)) {
                return Result<abi::ResourcePayloadView>::Failure(
                    "resource.lease_token_allocation_failed",
                    "ResourceManager could not retain the active payload lease.");
            }
            try {
                _payloadTokens.emplace(
                    leaseId,
                    PayloadTokenRecord{
                        .Kind = PayloadTokenKind::Lease,
                        .Command = command,
                        .Access = request.Access,
                        .Type = request.Type,
                        .Handle = handle,
                        .PayloadSize = request.PayloadSize,
                        .PayloadAlignment = request.PayloadAlignment,
                        .Lease = lease,
                        .Owner = owner,
                        .Execution = request.Execution,
                        .NativeType = bindingRecord.NativeType,
                        .NativeOwner = bindingRecord.NativeOwner,
                        .ViewKey = bindingRecord.ViewKey,
                        .Authority = taskAuthority,
                    });
            } catch (...) {
                return Result<abi::ResourcePayloadView>::Failure(
                    "resource.lease_token_allocation_failed",
                    "ResourceManager could not retain the active payload lease.");
            }
            NotifyPayloadLeaseForTest(
                resource_manager_test::PayloadLeasePhase::
                    LeaseInsertedBeforeArm);
            if (request.Access == abi::AccessMode::Write) {
                auto detached = DetachManagedSource(handle, payload);
                if (!detached) {
                    auto failed = _payloadTokens.find(leaseId);
                    if (failed != _payloadTokens.end()) {
                        _payloadTokens.erase(failed);
                    }
                    return Result<abi::ResourcePayloadView>::Failure(detached.GetError());
                }
            }
            // EndExecution can own cleanup as soon as this record is visible.
            // Publish the active state before releasing the token registry.
            lease->Arm();
            if (taskAuthority.IsTask())
                if (const auto hook = TaskLeaseEvidenceForTesting.load()) hook(leaseId, _payloadLeaseProviderId);
        }
        return Result<abi::ResourcePayloadView>::Success(
            abi::ResourcePayloadView{
                .StructSize = static_cast<std::uint32_t>(
                    sizeof(abi::ResourcePayloadView)),
                .Access = request.Access,
                .Type = request.Type,
                .Token = abi::ResourceLeaseToken{
                    leaseId, _payloadLeaseProviderId},
                .Resource = request.Resource,
                .Owner = owner,
                .Payload = payload->Value.Data(),
                .PayloadRevision = request.ExpectedPayloadRevision,
                .PayloadSize = request.PayloadSize,
                .PayloadAlignment = request.PayloadAlignment,
            });
    }
}

Result<void> ResourceManager::ReadPreparedView(const std::shared_ptr<detail::ResourceLoadRequest>& request,
    TyeResourceViewKeyV1 key,void* context,PreparedViewCapture capture){
    if(!request || !capture || !key.ViewId || !key.LayoutHash || !key.Version || key.Reserved)
        return Result<void>::Failure("resource.prepared_view_invalid","Host preparation needs its original acquisition, complete View key and lexical capture callback.");
    ResourceProviderCall provider;
    if(!provider.Begin(_hostProviderState))return Result<void>::Failure("resource.host_closed","Resource preparation view admission is closed.");
    auto admitted=BeginConfigurationOperation(request->ConfigurationAuthority);if(!admitted)return Result<void>::Failure(admitted.GetError());
    auto resolved=ResolveScopedLoad(request);if(!resolved)return Result<void>::Failure(resolved.GetError());
    auto acquired=AcquireManagedUntyped(request->StableType,{resolved.Value().Resource.Index,resolved.Value().Resource.Generation});
    if(!acquired)return Result<void>::Failure(acquired.GetError());
    const auto* codec=acquired.Value()->Value.Interface();const auto* contract=codec?codec->View(key):nullptr;
    if(!contract)return Result<void>::Failure("resource.prepared_view_contract_missing","The original payload provider has no matching preparation View contract.");
    detail::ResourcePayloadLeaseState lease(acquired.Value(),abi::AccessMode::Read,acquired.Value()->ContentRevision.load(std::memory_order_acquire));
    if(!lease.OwnsLock())return Result<void>::Failure("resource.lease_busy","The prepared payload has a conflicting physical user.");
    lease.Arm();auto exported=lease.ExportView(*contract,_metadataMemory);if(!exported)return exported;
    try{return capture(context,lease.View(),acquired.Value()->ContentRevision.load(std::memory_order_acquire));}
    catch(const std::exception& error){return Result<void>::Failure("resource.prepared_view_capture_failed",error.what());}
    catch(...){return Result<void>::Failure("resource.prepared_view_capture_failed","The Host preparation capture rejected its lexical resource view.");}
}

Result<abi::ResourcePayloadView> ResourceManager::BorrowNativePayload(
    abi::ResourceLeaseToken binding, const abi::ExecutionContextIdentity& execution,
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority) {
    auto admitted = BeginConfigurationOperation(authority);
    if (!admitted) return Result<abi::ResourcePayloadView>::Failure(admitted.GetError());
    return BorrowPreparedPayload(binding, execution, false);
}

Result<abi::ResourcePayloadView> ResourceManager::BorrowPreparedPayload(
    abi::ResourceLeaseToken binding, const abi::ExecutionContextIdentity& execution, bool stableView) {
    PayloadTokenRecord record;
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(binding.Id);
        if (binding.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            found->second.Kind != PayloadTokenKind::Binding ||
            (stableView ? !found->second.ViewKey.ViewId : !found->second.NativeType))
            return Result<abi::ResourcePayloadView>::Failure("resource.native_binding_stale", "The prepared native binding has retired.");
        record = found->second;
    }
    Revision revision = 0;
    {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        const auto* resource = _resources.Get(record.Handle);
        if (!resource || !resource->Payload)
            return Result<abi::ResourcePayloadView>::Failure("resource.lease_stale", "The prepared payload is unavailable.");
        revision = resource->Payload->ContentRevision.load(std::memory_order_acquire);
    }
    return BorrowPayload(binding, abi::ResourceLeaseRequest{
        .StructSize = sizeof(abi::ResourceLeaseRequest), .Access = record.Access, .Type = record.Type,
        .Resource = {record.Handle.Index, record.Handle.Generation}, .ExpectedPayloadRevision = revision,
        .PayloadSize = record.PayloadSize, .PayloadAlignment = record.PayloadAlignment, .Execution = execution});
}

Result<TyeAbiResourceViewV1> ResourceManager::BorrowViewPayload(
    abi::ResourceLeaseToken binding, const abi::ExecutionContextIdentity& execution,
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority) {
    auto admitted = BeginConfigurationOperation(authority);
    if (!admitted) return Result<TyeAbiResourceViewV1>::Failure(admitted.GetError());
    auto borrowed = BorrowPreparedPayload(binding, execution, true);
    if (!borrowed) return Result<TyeAbiResourceViewV1>::Failure(borrowed.GetError());
    auto result = QueryViewPayload(borrowed.Value().Token, execution);
    if (!result) static_cast<void>(ReleasePayloadToken(borrowed.Value().Token));
    return result;
}

Result<TyeAbiResourceViewV1> ResourceManager::QueryViewPayload(
    abi::ResourceLeaseToken token, const abi::ExecutionContextIdentity& execution, const HostBorrowIdentity& identity) const {
    PayloadTokenRecord record;
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (!execution.IsValid() || token.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            (identity.IsTask() ? found->second.Authority != identity : found->second.Authority.IsTask()) ||
            found->second.Kind != PayloadTokenKind::Lease || !found->second.ViewKey.ViewId || found->second.Execution != execution)
            return Result<TyeAbiResourceViewV1>::Failure("resource.view_scope_mismatch", "The stable view belongs to another callback or has ended.");
        record = found->second;
    }
    auto active = QueryPayloadLeaseIdentity(token, identity);
    if (!active) return Result<TyeAbiResourceViewV1>::Failure(active.GetError());
    TyeAbiResourceViewV1 result{};
    result.StructSize = sizeof(result); result.Key = record.ViewKey;
    result.Token = {token.Id, token.Generation};
    result.Resource = {record.Handle.Index, record.Handle.Generation}; result.StableType = record.Type;
    result.PayloadRevision = record.Lease->RevisionValue();
    const auto& view = record.Lease->View(); result.ArrayCount = view.ArrayCount;
    std::copy_n(view.Arrays, view.ArrayCount, result.Arrays);
    ObserveViewForTest("array-descriptor-copy", &result);
    return Result<TyeAbiResourceViewV1>::Success(result);
}

Result<void> ResourceManager::ReleaseViewPayload(abi::ResourceLeaseToken token,
    const abi::ExecutionContextIdentity& execution) {
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (!execution.IsValid() || token.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            found->second.Authority.IsTask() || found->second.Kind != PayloadTokenKind::Lease || !found->second.ViewKey.ViewId || found->second.Execution != execution)
            return Result<void>::Failure("resource.view_scope_mismatch", "The stable view belongs to another callback or has ended.");
    }
    return ReleasePayloadToken(token);
}

Result<abi::ResourcePayloadView> ResourceManager::QueryNativePayload(
    abi::ResourceLeaseToken token, const abi::ExecutionContextIdentity& execution) const {
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (!execution.IsValid() || token.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            found->second.Authority.IsTask() || !found->second.NativeType || found->second.Execution != execution)
            return Result<abi::ResourcePayloadView>::Failure("resource.native_scope_mismatch", "The native lease belongs to another callback.");
    }
    return QueryPayloadLease(token);
}

Result<abi::ResourcePayloadView> ResourceManager::QueryTaskNativePayload(
    abi::ResourceLeaseToken token, const HostBorrowIdentity& identity) const {
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (!identity.IsTask() || token.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            found->second.Authority != identity || !found->second.NativeType || found->second.ViewKey.ViewId)
            return Result<abi::ResourcePayloadView>::Failure("resource.native_scope_mismatch", "The original native lease belongs to another Task.");
    }
    return QueryPayloadLeaseIdentity(token, identity);
}

Result<void> ResourceManager::ReleasePayloadToken(
    abi::ResourceLeaseToken token) {
    if (!token.IsValid() || token.Generation != _payloadLeaseProviderId) {
        return Result<void>::Failure(
            "resource.lease_invalid",
            "The Resource payload token belongs to another Host or is invalid.");
    }
    PayloadTokenRecord released;
    {
        auto tokenLock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (found == _payloadTokens.end()) {
            return Result<void>::Failure(
                "resource.lease_already_released",
                "The Resource payload token was already released or is stale.");
        }
        if (found->second.Authority.IsTask() || found->second.Kind == PayloadTokenKind::Occupation)
            return Result<void>::Failure("resource.task_authority_mismatch", "Command release cannot return a Task lease or occupation.");
        released = std::move(found->second);
        _payloadTokens.erase(found);
    }
    if (released.Lease != nullptr) released.Lease->Finish();
    return Result<void>::Success();
}

Result<void> ResourceManager::ReleaseNativePayload(abi::ResourceLeaseToken token,
    const abi::ExecutionContextIdentity& execution) {
    {
        auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (!execution.IsValid() || token.Generation != _payloadLeaseProviderId || found == _payloadTokens.end() ||
            found->second.Authority.IsTask() || found->second.Kind != PayloadTokenKind::Lease || !found->second.NativeType || found->second.Execution != execution)
            return Result<void>::Failure("resource.native_scope_mismatch", "The native lease belongs to another callback or has ended.");
    }
    // Release checks authority, not whether current resource state remains
    // queryable. Revocation must never prevent returning an admitted lease.
    return ReleasePayloadToken(token);
}

Result<abi::ResourcePayloadView> ResourceManager::QueryPayloadLease(
    abi::ResourceLeaseToken token) const {
    return QueryPayloadLeaseIdentity(token, {});
}

Result<abi::ResourcePayloadView> ResourceManager::QueryPayloadLeaseIdentity(
    abi::ResourceLeaseToken token, const HostBorrowIdentity& identity) const {
    if (!token.IsValid() || token.Generation != _payloadLeaseProviderId) {
        return Result<abi::ResourcePayloadView>::Failure(
            "resource.lease_invalid",
            "The Resource payload lease belongs to another Host or is invalid.");
    }
    PayloadTokenRecord record;
    {
        auto tokenLock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
        const auto found = _payloadTokens.find(token.Id);
        if (found == _payloadTokens.end() ||
            (identity.IsTask() ? found->second.Authority != identity : found->second.Authority.IsTask()) ||
            found->second.Kind != PayloadTokenKind::Lease ||
            found->second.Lease == nullptr) {
            return Result<abi::ResourcePayloadView>::Failure(
                "resource.lease_stale",
                "The Resource payload lease is no longer active.");
        }
        record = found->second;
    }
    if (!record.Lease->IsActive()) {
        return Result<abi::ResourcePayloadView>::Failure(
            "resource.lease_stale",
            "The Resource payload lease has left its Command callback.");
    }
    const auto& payload = record.Lease->Payload();
    auto resourceLock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(record.Handle);
    const bool retainedSharedVersion = resource && resource->Payload &&
        resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly &&
        payload->LoadLifetime && resource->Payload->LoadLifetime == payload->LoadLifetime &&
        resource->Payload->InstanceId == payload->InstanceId;
    if (resource == nullptr || resource->Type != record.Type ||
        (resource->Payload != payload && !retainedSharedVersion) || resource->Owner != record.Owner ||
        payload->ContentRevision.load(std::memory_order_acquire) !=
            record.Lease->RevisionValue()) {
        return Result<abi::ResourcePayloadView>::Failure(
            "resource.lease_stale",
            "The Resource payload record retired or changed after the borrow.");
    }
    return Result<abi::ResourcePayloadView>::Success(
        abi::ResourcePayloadView{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ResourcePayloadView)),
            .Access = record.Access,
            .Type = record.Type,
            .Token = token,
            .Resource = abi::ResourceIdentity{
                record.Handle.Index, record.Handle.Generation},
            .Owner = record.Owner,
            .Payload = payload->Value.Data(),
            .PayloadRevision = record.Lease->RevisionValue(),
            .PayloadSize = record.PayloadSize,
            .PayloadAlignment = record.PayloadAlignment,
        });
}

void ResourceManager::EndPayloadExecution(
    const abi::ExecutionContextIdentity& execution) noexcept {
    NotifyPayloadLeaseForTest(
        resource_manager_test::PayloadLeasePhase::EndExecutionBeforeTokenLock);
    for (;;) {
        PayloadTokenRecord released;
        bool foundLease = false;
        {
            auto tokenLock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
            const auto found = std::find_if(
                _payloadTokens.begin(),
                _payloadTokens.end(),
                [&](const auto& entry) {
                    return entry.second.Kind == PayloadTokenKind::Lease &&
                           !entry.second.Authority.IsTask() &&
                           entry.second.Execution == execution;
                });
            if (found == _payloadTokens.end()) return;
            released = std::move(found->second);
            _payloadTokens.erase(found);
            foundLease = true;
        }
        if (foundLease && released.Lease != nullptr) {
            released.Lease->Finish();
        }
    }
}

std::uint32_t ResourceManager::DeclarePayloadAccessCallback(
    void* context,
    const abi::ResourceLeaseRequest* request,
    abi::ResourceAccessBindingView* outBinding,
    abi::ModuleError* outError) noexcept {
    const auto outputSize = outBinding == nullptr ? 0 : outBinding->StructSize;
    if (outBinding != nullptr) {
        *outBinding = {};
        outBinding->StructSize = outputSize;
    }
    if (context == nullptr || request == nullptr || outBinding == nullptr ||
        outputSize < sizeof(abi::ResourceAccessBindingView)) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_context_invalid",
                "The Resource payload declaration host context or output view is incomplete."});
        return 0;
    }
    try {
        ResourceProviderCall call;
        if (!call.Begin(
                *static_cast<detail::ResourceHostProviderState*>(context))) {
            WritePayloadLeaseError(
                outError,
                Error{"resource.host_closed",
                      "The Resource payload provider is unavailable."});
            return 0;
        }
        auto declared = call.Resources().DeclarePayloadAccess(*request);
        if (!declared) {
            WritePayloadLeaseError(outError, declared.GetError());
            return 0;
        }
        *outBinding = std::move(declared).Value();
        if (outError != nullptr) *outError = {};
        return 1;
    } catch (...) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_declare_failed",
                "ResourceManager could not declare the payload access."});
        return 0;
    }
}

std::uint32_t ResourceManager::BorrowPayloadCallback(
    void* context,
    abi::ResourceLeaseToken binding,
    const abi::ResourceLeaseRequest* request,
    abi::ResourcePayloadView* outView,
    abi::ModuleError* outError) noexcept {
    const auto outputSize = outView == nullptr ? 0 : outView->StructSize;
    if (outView != nullptr) {
        *outView = {};
        outView->StructSize = outputSize;
    }
    if (context == nullptr || request == nullptr || outView == nullptr ||
        outputSize < sizeof(abi::ResourcePayloadView)) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_context_invalid",
                "The Resource payload borrow host context or output view is incomplete."});
        return 0;
    }
    try {
        ResourceProviderCall call;
        if (!call.Begin(
                *static_cast<detail::ResourceHostProviderState*>(context))) {
            WritePayloadLeaseError(
                outError,
                Error{"resource.host_closed",
                      "The Resource payload provider is unavailable."});
            return 0;
        }
        auto borrowed = call.Resources().BorrowPayload(binding, *request);
        if (!borrowed) {
            WritePayloadLeaseError(outError, borrowed.GetError());
            return 0;
        }
        *outView = std::move(borrowed).Value();
        if (outError != nullptr) *outError = {};
        return 1;
    } catch (...) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_borrow_failed",
                "ResourceManager could not borrow the payload."});
        return 0;
    }
}

std::uint32_t ResourceManager::ReleasePayloadTokenCallback(
    void* context,
    abi::ResourceLeaseToken token,
    abi::ModuleError* outError) noexcept {
    if (context == nullptr) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_context_invalid",
                "The Resource payload release host context is incomplete."});
        return 0;
    }
    try {
        ResourceProviderCall call;
        // Shutdown closes admission, not the return of already admitted tokens.
        if (!call.Begin(
                *static_cast<detail::ResourceHostProviderState*>(context), true)) {
            WritePayloadLeaseError(
                outError,
                Error{"resource.host_closed",
                      "The Resource payload provider is unavailable."});
            return 0;
        }
        auto released = call.Resources().ReleasePayloadToken(token);
        if (!released) {
            WritePayloadLeaseError(outError, released.GetError());
            return 0;
        }
        if (outError != nullptr) *outError = {};
        return 1;
    } catch (...) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_release_failed",
                "ResourceManager could not release the payload token."});
        return 0;
    }
}

std::uint32_t ResourceManager::QueryPayloadLeaseCallback(
    void* context,
    abi::ResourceLeaseToken token,
    abi::ResourcePayloadView* outView,
    abi::ModuleError* outError) noexcept {
    const auto outputSize = outView == nullptr ? 0 : outView->StructSize;
    if (outView != nullptr) {
        *outView = {};
        outView->StructSize = outputSize;
    }
    if (context == nullptr || outView == nullptr ||
        outputSize < sizeof(abi::ResourcePayloadView)) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_context_invalid",
                "The Resource payload query host context or output view is incomplete."});
        return 0;
    }
    try {
        ResourceProviderCall call;
        if (!call.Begin(
                *static_cast<detail::ResourceHostProviderState*>(context))) {
            WritePayloadLeaseError(
                outError,
                Error{"resource.host_closed",
                      "The Resource payload provider is unavailable."});
            return 0;
        }
        auto queried = call.Resources().QueryPayloadLease(token);
        if (!queried) {
            WritePayloadLeaseError(outError, queried.GetError());
            return 0;
        }
        *outView = std::move(queried).Value();
        if (outError != nullptr) *outError = {};
        return 1;
    } catch (...) {
        WritePayloadLeaseError(
            outError,
            Error{
                "resource.lease_query_failed",
                "ResourceManager could not query the payload lease."});
        return 0;
    }
}

void ResourceManager::EndPayloadExecutionCallback(
    void* context,
    const abi::ExecutionContextIdentity* execution) noexcept {
    if (context == nullptr || execution == nullptr || !execution->IsValid()) {
        return;
    }
    ResourceProviderCall call;
    if (!call.Begin(
            *static_cast<detail::ResourceHostProviderState*>(context), true)) {
        return;
    }
    call.Resources().EndPayloadExecution(*execution);
}

void ResourceManager::DrainPayloadTokens() noexcept {
    for (;;) {
        PayloadTokenRecord released;
        {
            auto lock = ::tye::detail::LockResourceMutex(_payloadLeaseMutex, ::tye::resource_manager_test::ResourceMutex::PayloadLease);
            if (_payloadTokens.empty()) break;
            auto found = _payloadTokens.begin();
            released = std::move(found->second);
            _payloadTokens.erase(found);
        }
        if (released.Lease != nullptr) released.Lease->Finish();
    }
}

const char* detail::ReloadMetadataMemory::FailureCode() const noexcept {
    switch (_failure) {
        case Failure::Budget: return "resource.reload_metadata_budget_exhausted";
        case Failure::Invalid: return "resource.reload_metadata_alignment_invalid";
        case Failure::Overflow: return "resource.reload_metadata_size_overflow";
        default: return "resource.reload_metadata_allocation_failed";
    }
}

void* detail::ReloadMetadataMemory::do_allocate(std::size_t bytes, std::size_t alignment) {
    _failure = Failure::Allocation;
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        _failure = Failure::Invalid;
        throw std::bad_alloc{};
    }
    const auto charged = std::max<std::size_t>(bytes, 1);
    auto lock = ::tye::detail::LockResourceMutex(_state->Mutex, ::tye::resource_manager_test::ResourceMutex::ReloadMetadata);
    if (_state->AccountingFailed) throw std::bad_alloc{};
    if (_state->AllocatorBytes > std::numeric_limits<std::uint64_t>::max() - ReloadMetadataBaseCharge ||
        charged > std::numeric_limits<std::uint64_t>::max() - ReloadMetadataBaseCharge - _state->AllocatorBytes) {
        _failure = Failure::Overflow;
        throw std::bad_alloc{};
    }
    const auto previous = ReloadMetadataBaseCharge + _state->AllocatorBytes;
    const auto next = previous + static_cast<std::uint64_t>(charged);
    if (!_state->Budget.Resize(next)) {
        _failure = Failure::Budget;
        throw std::bad_alloc{};
    }
    try {
        if (ConsumeReloadCleanupFailureForTest(resource_manager_test::ReloadCleanupFailure::MetadataAllocator)) {
            throw std::bad_alloc{};
        }
        auto* address = std::pmr::new_delete_resource()->allocate(charged, alignment);
        _state->AllocatorBytes += static_cast<std::uint64_t>(charged);
        _state->PeakAllocatorBytes = std::max(_state->PeakAllocatorBytes, _state->AllocatorBytes);
        return address;
    } catch (...) {
        // A failed allocation has no owned storage. Restore the reservation,
        // including when another owner has entered emergency budget space.
        if (!_state->Budget.Resize(previous)) _state->AccountingFailed = true;
        throw;
    }
}

void detail::ReloadMetadataMemory::do_deallocate(void* address, std::size_t bytes, std::size_t alignment) {
    const auto charged = std::max<std::size_t>(bytes, 1);
    auto lock = ::tye::detail::LockResourceMutex(_state->Mutex, ::tye::resource_manager_test::ResourceMutex::ReloadMetadata);
    if (charged > _state->AllocatorBytes) {
        _state->AccountingFailed = true;
        return;
    }
    std::pmr::new_delete_resource()->deallocate(address, charged, alignment);
    _state->AllocatorBytes -= static_cast<std::uint64_t>(charged);
    if (!_state->Budget.Resize(ReloadMetadataBaseCharge + _state->AllocatorBytes)) {
        // Never report a refund which the ledger did not accept.
        _state->AccountingFailed = true;
    }
}

bool resource_manager_test::ProbeReloadMetadataAllocation(
    ResourceReloadHostTransaction& transaction, std::size_t bytes, std::size_t alignment) noexcept {
    auto& memory = static_cast<ResourceReloadTransaction&>(transaction)._metadataMemory;
    try {
        auto* address = memory.allocate(bytes, alignment);
        const auto aligned = reinterpret_cast<std::uintptr_t>(address) % alignment == 0;
        memory.deallocate(address, bytes, alignment);
        return aligned;
    } catch (...) { return false; }
}

ResourceReloadTransaction::ResourceReloadTransaction(
    std::shared_ptr<detail::ResourceHostProviderState> providerState,
    std::size_t cleanupSlot,
    ModuleGenerationOwner previousOwner,
    ModuleGenerationOwner candidateOwner,
    std::shared_ptr<detail::ReloadMetadataState> metadata)
    : _providerState(std::move(providerState)),
      _cleanupSlot(cleanupSlot),
      _previousOwner(previousOwner),
      _candidateOwner(candidateOwner),
      _metadataMemory(std::move(metadata)),
      _stagedBindings(HandleLess{}, &_metadataMemory),
      _candidateHandles(&_metadataMemory),
      _retainedPreviousHandles(HandleLess{}, &_metadataMemory),
      _transferPlan(&_metadataMemory) {}

ResourceReloadTransaction::~ResourceReloadTransaction() = default;
void ResourceReloadTransaction::Destroy(ResourceReloadTransaction* value) noexcept {
    if (!value) return;
    detail::ReloadBaseReference metadata(value->_metadataMemory._state.get());
    delete value;
}

Result<void> ResourceReloadTransaction::PrepareCodecs(const ResourceCodeOwnerTicket& ticket) {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) return Result<void>::Failure("resource.host_closed", "Codec preparation is closed.");
    return PrepareCodecUpgrade(provider.Resources(), ticket);
}

bool ResourceReloadTransaction::DiscardPreparedCodecs() noexcept {
    static_cast<void>(DisableNoAction(resource_manager_test::ReloadDisableReason::DiscardPreparedCodecs));
    TerminalClaim terminal(*this);
    if (!terminal) return false;
    resource_manager_test::NotifyReloadLifecycle(resource_manager_test::ReloadLifecyclePhase::TerminalClaimed, _candidateOwner);
    return DiscardPreparedCodecsAlreadyClaimed();
}

bool ResourceReloadTransaction::DiscardPreparedCodecsAlreadyClaimed() noexcept {
    static_cast<void>(DisableNoAction(resource_manager_test::ReloadDisableReason::DiscardAlreadyClaimed));
    ResourceProviderCall provider;
    if (provider.Begin(_providerState, true)) return DiscardCodecUpgrade(provider.Resources());
    bool retired = false;
    if (_providerState) {
        auto lock = ::tye::detail::LockResourceMutex(_providerState->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        retired = _providerState->Lifecycle == detail::ResourceHostProviderLifecycle::Retired;
    }
    if (retired) _codecUpgrade.reset();
    return retired;
}

bool ResourceReloadTransaction::RetireCodecVersions() noexcept {
    TerminalClaim terminal(*this);
    if (!terminal) return false;
    return _committed.load(std::memory_order_acquire) && DiscardPreparedCodecsAlreadyClaimed();
}

Result<void> ResourceReloadTransaction::PrepareCandidateLoad(
    const std::shared_ptr<detail::ResourceLoadRequest>& request, std::chrono::steady_clock::time_point deadline) {
    if (!DisableNoAction(resource_manager_test::ReloadDisableReason::CandidateLoad)) return Result<void>::Failure("resource.codec_candidate_expired", "Candidate publication has been claimed.");
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) return Result<void>::Failure("resource.host_closed", "Candidate loading is closed.");
    return provider.Resources().PrepareScopedLoad(request, deadline, this);
}

Result<CommandAccessDeclaration> ResourceReloadTransaction::PrepareCandidateAccess(
    const std::shared_ptr<detail::ResourceLoadRequest>& request, LogicalCommandId command, CommandAccessMode mode) {
    if (!DisableNoAction(resource_manager_test::ReloadDisableReason::CandidateAccess)) return Result<CommandAccessDeclaration>::Failure("resource.codec_candidate_expired", "Candidate publication has been claimed.");
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) return Result<CommandAccessDeclaration>::Failure("resource.host_closed", "Candidate access is closed.");
    return provider.Resources().PrepareScopedLoadAccess(request, command, mode, this);
}

Result<ResourceSlotHandle> ResourceReloadTransaction::AllocateUntyped(
    TypeId type) {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<ResourceSlotHandle>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    auto& resources = provider.Resources();
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_committed.load(std::memory_order_acquire) || _preflighted) {
        return Result<ResourceSlotHandle>::Failure(
            "resource.reload_transaction_closed",
            "The reload resource transaction no longer accepts allocations.");
    }
    std::pmr::vector<ResourceSlotHandle> grown{&_metadataMemory};
    auto* tracking = &_candidateHandles;
    try {
        if (ConsumeReloadCleanupFailureForTest(resource_manager_test::ReloadCleanupFailure::CandidateTrackingAllocation)) {
            throw std::bad_alloc{};
        }
        if (_candidateHandles.size() == _candidateHandles.capacity()) {
            const auto maximum = _candidateHandles.max_size();
            if (_candidateHandles.size() == maximum) throw std::bad_alloc{};
            const auto capacity = _candidateHandles.capacity();
            const auto next = capacity > maximum / 2 ? maximum : std::max<std::size_t>(1, capacity * 2);
            grown.reserve(next);
            grown.assign(_candidateHandles.begin(), _candidateHandles.end());
            tracking = &grown;
        }
        tracking->emplace_back();
    } catch (...) {
        return Result<ResourceSlotHandle>::Failure(_metadataMemory.FailureCode(),
            "The reload transaction could not reserve candidate tracking before Handle admission.");
    }
    auto allocated = resources.AllocateUntypedLocked(type, _candidateOwner);
    if (!allocated) {
        tracking->pop_back();
        return allocated;
    }
    tracking->back() = allocated.Value();
    if (tracking == &grown) _candidateHandles.swap(grown);
    return allocated;
}

Result<void> ResourceReloadTransaction::ReleaseUntyped(
    TypeId type,
    ResourceSlotHandle handle) {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<void>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    auto& resources = provider.Resources();
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_committed.load(std::memory_order_acquire) || _preflighted) {
        return Result<void>::Failure(
            "resource.reload_transaction_closed",
            "The reload resource transaction no longer accepts releases.");
    }
    auto* resource = resources._resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "Cannot release a stale resource Handle or a different type.");
    }
    if (resource->Owner == _previousOwner) {
        return Result<void>::Failure(
            "resource.reload_release_requires_explicit_contract",
            "A candidate generation cannot delete a previous-generation Handle during state restore.");
    }
    if (resource->Owner != _candidateOwner) {
        return Result<void>::Failure(
            "resource.owner_generation_mismatch",
            "The reload candidate may release only resources it allocated.");
    }
    const auto iterator = std::find(
        _candidateHandles.begin(), _candidateHandles.end(), handle);
    if (iterator == _candidateHandles.end()) {
        return Result<void>::Failure(
            "resource.reload_untracked_candidate_handle",
            "The candidate resource was not allocated by this reload transaction.");
    }
    _stagedBindings.erase(handle);
    ModuleGenerationOwner owner;
    std::optional<Resource> retired;
    const auto released =
        resources.ReleaseSlotLocked(handle, owner, retired);
    if (released) {
        _candidateHandles.erase(iterator);
        lock.unlock();
        resources.FinishReleasedResource(owner, std::move(retired));
    }
    return released;
}

Result<void> ResourceReloadTransaction::RetainUntyped(
    TypeId type,
    ResourceSlotHandle handle) {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<void>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    auto& resources = provider.Resources();
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_committed.load(std::memory_order_acquire) || _preflighted) {
        return Result<void>::Failure(
            "resource.reload_transaction_closed",
            "The reload resource transaction no longer accepts retained identities.");
    }
    const auto* resource = resources._resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    if (resource->Owner == _candidateOwner) {
        return Result<void>::Success();
    }
    if (resource->Owner != _previousOwner) {
        return Result<void>::Failure(
            "resource.reload_owner_not_authorized",
            "The reload transaction cannot retain a resource owned by another module generation.");
    }
    try {
        _retainedPreviousHandles.insert(handle);
    } catch (...) {
        return Result<void>::Failure(_metadataMemory.FailureCode(),
            "The reload transaction could not retain the previous Handle.");
    }
    return Result<void>::Success();
}

Result<void> ResourceReloadTransaction::StageBindingUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    std::uint64_t token) {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<void>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    auto& resources = provider.Resources();
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_committed.load(std::memory_order_acquire) || _preflighted) {
        return Result<void>::Failure(
            "resource.reload_transaction_closed",
            "The reload resource transaction no longer accepts staged bindings.");
    }
    if (token == 0) {
        return Result<void>::Failure(
            "resource.invalid_binding",
            "A candidate binding requires a non-zero token.");
    }
    const auto* resource = resources._resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    if (resource->Owner != _previousOwner &&
        resource->Owner != _candidateOwner) {
        return Result<void>::Failure(
            "resource.reload_owner_not_authorized",
            "The reload transaction is not authorized for this resource owner.");
    }
    bool insertedRetained = false;
    try {
        if (resource->Owner == _previousOwner) {
            insertedRetained = _retainedPreviousHandles.insert(handle).second;
        }
        if (ConsumeReloadCleanupFailureForTest(resource_manager_test::ReloadCleanupFailure::StagedBindingAllocation)) {
            throw std::bad_alloc{};
        }
        _stagedBindings.insert_or_assign(handle, StagedBinding{type, token});
    } catch (...) {
        if (insertedRetained) _retainedPreviousHandles.erase(handle);
        return Result<void>::Failure(_metadataMemory.FailureCode(),
            "The reload transaction could not atomically stage the binding and retained Handle.");
    }
    return Result<void>::Success();
}

Result<void> ResourceReloadTransaction::RollbackStagedBindingUntyped(
    TypeId type,
    ResourceSlotHandle handle) {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<void>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    auto& resources = provider.Resources();
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_committed.load(std::memory_order_acquire) || _preflighted) {
        return Result<void>::Failure(
            "resource.reload_transaction_closed",
            "The reload resource transaction no longer accepts rollback requests.");
    }
    const auto* resource = resources._resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    _stagedBindings.erase(handle);
    return Result<void>::Success();
}

bool ResourceReloadTransaction::IsActiveUntyped(
    TypeId type,
    ResourceSlotHandle handle) const noexcept {
    ResourceProviderCall provider;
    return provider.Begin(_providerState) &&
           provider.Resources().IsActiveUntyped(type, handle);
}

Result<Revision> ResourceReloadTransaction::GetRevisionUntyped(
    TypeId type,
    ResourceSlotHandle handle) const {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<Revision>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    return provider.Resources().GetRevisionUntyped(type, handle);
}

Result<std::optional<ResourceBinding>>
ResourceReloadTransaction::ReadBindingUntyped(
    TypeId type,
    ResourceSlotHandle handle) const {
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<std::optional<ResourceBinding>>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    return provider.Resources().ReadBindingUntyped(type, handle);
}

Result<void> ResourceReloadTransaction::Preflight() {
    TerminalClaim terminal(*this);
    if (!terminal) return Result<void>::Failure("resource.codec_publication_busy", "Resource transaction termination is busy.");
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return Result<void>::Failure(
            "resource.host_closed",
            "The reload Resource provider is unavailable.");
    }
    auto& resources = provider.Resources();
    auto codecLock = LockCodecPublication(resources);
    if (!codecLock.owns_lock()) return Result<void>::Failure("resource.codec_publication_busy", "Scoped admission is busy.");
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_committed.load(std::memory_order_acquire)) {
        return Result<void>::Failure(
            "resource.reload_transaction_committed",
            "The reload resource transaction was already committed.");
    }
    if (_preflighted) {
        return Result<void>::Success();
    }

    std::pmr::vector<ResourceSlotHandle> transferPlan{&_metadataMemory};
    try {
        transferPlan.reserve(_retainedPreviousHandles.size());
    } catch (...) {
        return Result<void>::Failure(
            _metadataMemory.FailureCode(),
            "ResourceManager could not freeze the reload transfer plan.");
    }
    for (const auto handle : _retainedPreviousHandles) {
        const auto* resource = resources._resources.Get(handle);
        if (resource == nullptr || resource->Owner != _previousOwner) {
            return Result<void>::Failure(
                "resource.reload_retained_handle_lost",
                "A retained previous-generation resource disappeared before publication.");
        }
        if (resource->ReloadReservation != nullptr &&
            resource->ReloadReservation != this) {
            return Result<void>::Failure(
                "resource.reload_reservation_conflict",
                "Another reload transaction already reserved a retained resource.");
        }
        transferPlan.push_back(handle);
    }

    for (const auto& [handle, staged] : _stagedBindings) {
        const auto* resource = resources._resources.Get(handle);
        if (resource == nullptr || resource->Type != staged.Type) {
            return Result<void>::Failure(
                "resource.reload_preflight_stale_handle",
                "A staged reload binding references a stale or mismatched Handle.");
        }
        if (resource->Owner != _previousOwner &&
            resource->Owner != _candidateOwner) {
            return Result<void>::Failure(
                "resource.reload_preflight_owner_changed",
                "A staged resource changed owner before the reload CheckPoint.");
        }
        if (resource->ReloadReservation != nullptr &&
            resource->ReloadReservation != this) {
            return Result<void>::Failure(
                "resource.reload_reservation_conflict",
                "Another reload transaction already reserved a staged resource.");
        }
    }
    for (const auto handle : _candidateHandles) {
        const auto* resource = resources._resources.Get(handle);
        if (resource == nullptr || resource->Owner != _candidateOwner) {
            return Result<void>::Failure(
                "resource.reload_candidate_handle_lost",
                "A candidate resource disappeared before reload publication.");
        }
        if (resource->ReloadReservation != nullptr &&
            resource->ReloadReservation != this) {
            return Result<void>::Failure(
                "resource.reload_reservation_conflict",
                "Another reload transaction already reserved a candidate resource.");
        }
    }

    auto codecs = PreflightCodecUpgrade(resources);
    if (!codecs) return codecs;
    _transferPlan.swap(transferPlan);
    for (const auto handle : _transferPlan) {
        resources._resources.Get(handle)->ReloadReservation = this;
    }
    for (const auto handle : _candidateHandles) {
        resources._resources.Get(handle)->ReloadReservation = this;
    }

    _preflighted = true;
    ClassifyPublication(resources);
    CapturePreflightObservation(resources);
    ObservePublication(resource_manager_test::ReloadPublicationPhase::Preflighted);
    return Result<void>::Success();
}

ResourceReloadCommitStatus
ResourceReloadTransaction::CommitAtEpochBoundary() noexcept {
    TerminalClaim terminal(*this);
    if (!terminal) return ResourceReloadCommitStatus::Busy;
    resource_manager_test::NotifyReloadLifecycle(resource_manager_test::ReloadLifecyclePhase::TerminalClaimed, _candidateOwner);
    using Phase = resource_manager_test::ReloadPublicationPhase;
    using BusyMutex = resource_manager_test::ReloadBusyMutex;
    ObservePublication(Phase::CommitBegin);
    const auto invalid = [&] {
        ObservePublication(Phase::Invalid);
        return ResourceReloadCommitStatus::Invalid;
    };
    ResourceProviderCall provider;
    if (!provider.Begin(_providerState)) {
        return invalid();
    }
    if (_committed.load(std::memory_order_acquire)) return invalid();
    auto classification = NoActionState::Armed;
    if (_noAction.compare_exchange_strong(classification, NoActionState::Claimed,
            std::memory_order_acq_rel, std::memory_order_acquire)) {
        // Immutable no-action proof. No shared Resource/codec state is read or
        // changed here, including another transaction's codec reservation.
        _committed.store(true, std::memory_order_release);
        resource_manager_test::NotifyReloadLifecycle(resource_manager_test::ReloadLifecyclePhase::BeforeHostPromotion, _candidateOwner);
        PromoteResourceHostApi(_hostApi);
        _noAction.store(NoActionState::Finished, std::memory_order_release);
        ObservePublication(Phase::Committed);
        return ResourceReloadCommitStatus::Committed;
    }
    if (classification == NoActionState::Claimed || classification == NoActionState::Finished)
        return invalid();
    auto& resources = provider.Resources();
    auto codecLock = LockCodecPublication(resources);
    if (!codecLock.owns_lock()) {
        ObservePublication(Phase::Busy, codecLock.Pipeline.owns_lock() ? BusyMutex::Loads : BusyMutex::Pipeline);
        return ResourceReloadCommitStatus::Busy;
    }
    auto lock = ::tye::detail::TryLockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (!lock.owns_lock()) {
        ObservePublication(Phase::Busy, BusyMutex::Resource);
        return ResourceReloadCommitStatus::Busy;
    }
    if (_committed.load(std::memory_order_acquire) || !_preflighted) {
        return invalid();
    }

    for (const auto handle : _transferPlan) {
        const auto* resource = resources._resources.Get(handle);
        if (resource == nullptr || resource->Owner != _previousOwner ||
            resource->ReloadReservation != this) {
            return invalid();
        }
    }
    for (const auto handle : _candidateHandles) {
        const auto* resource = resources._resources.Get(handle);
        if (resource == nullptr || resource->Owner != _candidateOwner ||
            resource->ReloadReservation != this) {
            return invalid();
        }
    }

    if (!ValidateCodecUpgrade(resources)) return invalid();
    CommitCodecUpgrade(resources);
    for (const auto handle : _transferPlan) {
        auto* resource = resources._resources.Get(handle);
        resource->Owner = _candidateOwner;
        if (resource->ActiveBinding &&
            resource->ActiveBinding->Owner == _previousOwner) {
            resource->ActiveBinding->Owner = _candidateOwner;
        }
        const auto staged = _stagedBindings.find(handle);
        if (staged != _stagedBindings.end()) {
            resource->ActiveBinding = ResourceBinding{
                staged->second.Token, _candidateOwner};
            ++resource->ContentRevision;
        }
        resource->CandidateBinding.reset();
        resource->Transition = resource->ActiveBinding
                                   ? ResourceTransition::Ready
                                   : ResourceTransition::Unbound;
        resource->ReloadReservation = nullptr;
    }

    for (const auto handle : _candidateHandles) {
        auto* resource = resources._resources.Get(handle);
        const auto staged = _stagedBindings.find(handle);
        if (staged != _stagedBindings.end()) {
            resource->ActiveBinding = ResourceBinding{
                staged->second.Token, _candidateOwner};
            ++resource->ContentRevision;
        }
        resource->CandidateBinding.reset();
        resource->Transition = resource->ActiveBinding
                                   ? ResourceTransition::Ready
                                   : ResourceTransition::Unbound;
        resource->ReloadReservation = nullptr;
    }

    _committed.store(true, std::memory_order_release);
    lock.unlock();
    resource_manager_test::NotifyReloadLifecycle(resource_manager_test::ReloadLifecyclePhase::BeforeHostPromotion, _candidateOwner);
    PromoteResourceHostApi(_hostApi);
    ObservePublication(Phase::Committed);
    return ResourceReloadCommitStatus::Committed;
}

ResourceOwnerCleanupReport ResourceReloadTransaction::Rollback() noexcept {
    ResourceOwnerCleanupReport report;
    static_cast<void>(DisableNoAction(resource_manager_test::ReloadDisableReason::Rollback));
    TerminalClaim terminal(*this);
    if (!terminal) {
        report.RemainingResources = 1;
        report.Blocker = ResourceOwnerCleanupBlocker::ActiveHostCalls;
        return report;
    }
    resource_manager_test::NotifyReloadLifecycle(resource_manager_test::ReloadLifecyclePhase::TerminalClaimed, _candidateOwner);
    static_cast<void>(DisableNoAction(resource_manager_test::ReloadDisableReason::Rollback));
    if (_committed.load(std::memory_order_acquire)) return report;
    if (!DiscardPreparedCodecsAlreadyClaimed()) {
        report.RemainingResources = 1;
        report.Blocker = ResourceOwnerCleanupBlocker::ActiveHostCalls;
        return report;
    }

    ResourceProviderCall provider;
    if (!provider.Begin(_providerState, true)) {
        auto state = _providerState;
        if (state != nullptr) {
            auto lock = detail::LockResourceMutex(state->Mutex, resource_manager_test::ResourceMutex::Provider);
            if (state->Lifecycle ==
                detail::ResourceHostProviderLifecycle::Retired) {
                _candidateHandles.clear();
                _stagedBindings.clear();
                _retainedPreviousHandles.clear();
                _transferPlan.clear();
                _preflighted = false;
                _committed.store(true, std::memory_order_release);
                return report;
            }
        }
        report.RemainingResources =
            std::max<std::size_t>(_candidateHandles.size(), 1);
        report.Blocker = ResourceOwnerCleanupBlocker::ProviderUnavailable;
        return report;
    }

    auto& resources = provider.Resources();
    auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    for (const auto handle : _transferPlan) {
        auto* resource = resources._resources.Get(handle);
        if (resource != nullptr && resource->ReloadReservation == this) {
            resource->ReloadReservation = nullptr;
        }
    }
    _transferPlan.clear();
    _retainedPreviousHandles.clear();
    _stagedBindings.clear();

    std::size_t index = 0;
    while (index < _candidateHandles.size()) {
        const auto handle = _candidateHandles[index];
        auto* resource = resources._resources.Get(handle);
        if (resource == nullptr || resource->Owner != _candidateOwner) {
            _candidateHandles.erase(_candidateHandles.begin() + index);
            continue;
        }
        if (resource->ReloadReservation == this) {
            resource->ReloadReservation = nullptr;
        } else if (resource->ReloadReservation != nullptr) {
            if (report.Blocker == ResourceOwnerCleanupBlocker::None) {
                report.Blocker =
                    ResourceOwnerCleanupBlocker::ReloadReservation;
                report.FirstBlockedResource = handle;
            }
            ++index;
            continue;
        }

        try {
            ModuleGenerationOwner releasedOwner;
            std::optional<Resource> retired;
            auto released = resources.ReleaseSlotLocked(
                handle, releasedOwner, retired);
            if (released) {
                ++report.ReleasedResources;
                _candidateHandles.erase(_candidateHandles.begin() + index);
                lock.unlock();
                resources.FinishReleasedResource(
                    releasedOwner, std::move(retired));
                static_cast<void>(detail::AcquireResourceMutex(lock, resource_manager_test::ResourceMutex::Registry, false));
                continue;
            }
            if (report.Blocker == ResourceOwnerCleanupBlocker::None) {
                report.FirstBlockedResource = handle;
                const auto& code = released.GetError().Code();
                report.Blocker =
                    code == "resource.layout_publication_busy"
                        ? ResourceOwnerCleanupBlocker::LayoutPublication
                    : code ==
                              "resource.membership_generation_invariant_broken"
                        ? ResourceOwnerCleanupBlocker::MembershipInvariant
                        : ResourceOwnerCleanupBlocker::RegistryInvariant;
            }
        } catch (...) {
            if (report.Blocker == ResourceOwnerCleanupBlocker::None) {
                report.Blocker = ResourceOwnerCleanupBlocker::Exception;
                report.FirstBlockedResource = handle;
            }
        }
        ++index;
    }

    report.RemainingResources = _candidateHandles.size();
    _preflighted = false;
    if (report.RemainingResources == 0) {
        _committed.store(true, std::memory_order_release);
        lock.unlock();
        PromoteResourceHostApi(_hostApi);
    }
    return report;
}

ResourceConfigurationTransaction::ResourceConfigurationTransaction(ResourceConfigurationTransaction&& other) noexcept
    : _provider(std::move(other._provider)), _authority(std::move(other._authority)) {}

ResourceConfigurationTransaction& ResourceConfigurationTransaction::operator=(ResourceConfigurationTransaction&& other) noexcept {
    if (this != &other) {
        Abandon();
        _provider = std::move(other._provider);
        _authority = std::move(other._authority);
    }
    return *this;
}

ResourceConfigurationTransaction::~ResourceConfigurationTransaction() { Abandon(); }

void ResourceConfigurationTransaction::Abandon() noexcept {
    if (!_authority) return;
    auto phase = _authority->_phase.load(std::memory_order_acquire);
    while (phase == ResourceConfigurationPhase::Prepared || phase == ResourceConfigurationPhase::ActiveForBind) {
        if (_authority->_phase.compare_exchange_weak(phase, ResourceConfigurationPhase::Aborting, std::memory_order_acq_rel)) {
            _authority->_cancelled.store(true, std::memory_order_release);
            break;
        }
    }
    _authority->_controllerPresent.store(false, std::memory_order_release);
    _authority.reset();
    _provider.reset();
}

Result<void> ResourceConfigurationTransaction::ActivateForBind(std::chrono::steady_clock::time_point deadline) {
    ResourceProviderCall call;
    if (!_authority || !call.Begin(_provider))
        return Result<void>::Failure("resource.host_closed", "Configuration control no longer has a live Host provider.");
    return call.Resources().ActivateConfiguration(_authority, deadline);
}

Result<ResourceConfigurationProgress> ResourceConfigurationTransaction::TryCommit(std::chrono::steady_clock::time_point deadline) {
    ResourceProviderCall call;
    if (!_authority || !call.Begin(_provider))
        return Result<ResourceConfigurationProgress>::Failure("resource.host_closed", "Configuration control no longer has a live Host provider.");
    return call.Resources().FinishConfiguration(_authority, true, deadline);
}

Result<ResourceConfigurationProgress> ResourceConfigurationTransaction::TryAbort(std::chrono::steady_clock::time_point deadline) {
    ResourceProviderCall call;
    if (!_authority || !call.Begin(_provider, true))
        return Result<ResourceConfigurationProgress>::Failure("resource.host_closed", "Configuration control no longer has a live Host provider.");
    return call.Resources().FinishConfiguration(_authority, false, deadline);
}

Result<std::shared_ptr<ResourceReloadHostTransaction>>
ResourceManager::BeginReload(
    ModuleGenerationOwner previousOwner,
    ModuleGenerationOwner candidateOwner) {
    if (!_payloadLeaseProviderId)
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure("resource.lease_provider_exhausted", "The Host Resource payload provider identity is exhausted.");
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(admitted.GetError());
    if (_reloadBudget == nullptr) {
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(
            "resource.reload_budget_required", "Resource reload requires an explicitly supplied live BudgetLedger.");
    }
    if (!previousOwner.IsValid() || !candidateOwner.IsValid() ||
        previousOwner.Module != candidateOwner.Module ||
        candidateOwner.CodeGeneration <= previousOwner.CodeGeneration) {
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(
            "resource.invalid_reload_transaction",
            "A resource reload transaction requires consecutive owners for the same module.");
    }
    auto reserved = _reloadBudget->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Resource, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
        detail::ReloadMetadataBaseCharge, detail::ReloadMetadataEstimateVersion,
        BudgetScopeOwner{MakeTypeId("tye.resource.reload.metadata"),
            (static_cast<std::uint64_t>(candidateOwner.Module.Generation) << 32u) | candidateOwner.Module.Index,
            candidateOwner.CodeGeneration},
    });
    if (!reserved) {
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(reserved.GetError());
    }
    auto token = std::move(reserved).Value();
    auto committed = token.Commit();
    if (!committed) {
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(committed.GetError());
    }
    std::shared_ptr<detail::ReloadMetadataState> metadata;
    try {
        metadata = detail::ReloadMetadataState::Create(std::move(token));
    } catch (...) {
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(
            "resource.reload_metadata_allocation_failed", "Could not allocate the budgeted reload metadata owner.");
    }
    const auto cleanupSlot = ReserveReloadCleanupSlot(_hostProviderState, previousOwner, candidateOwner, metadata);
    if (cleanupSlot ==
        detail::ResourceHostProviderState::MaximumReloadTransactions) {
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(
            "resource.reload_capacity_exhausted",
            "The bounded Resource reload cleanup ledger has no free slot.");
    }
    auto provider = _hostProviderState;
    ResourceReloadTransaction* rawTransaction = nullptr;
    try {
        rawTransaction = new ResourceReloadTransaction(
            provider, cleanupSlot, previousOwner, candidateOwner, metadata);
    } catch (...) {
        ReleaseReloadCleanupSlot(provider, cleanupSlot);
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(
            "resource.host_context_allocation_failed",
            "ResourceManager could not allocate a reload Host API context.");
    }
    try {
        auto transaction = std::shared_ptr<ResourceReloadTransaction>(
            rawTransaction,
            [provider, cleanupSlot](
                ResourceReloadTransaction* value) noexcept {
                if (value == nullptr) return;
                const auto transactionSlot = value->_cleanupSlot;
                const auto cleanup = value->Rollback();
                if (cleanup.Complete()) {
                    ReleaseReloadCleanupSlot(provider, cleanupSlot);
                    ResourceReloadTransaction::Destroy(value);
                    return;
                }
                RetainReloadCleanup(
                    provider, transactionSlot, cleanupSlot, value, cleanup);
            },detail::ReloadBaseAllocator<ResourceReloadTransaction>(metadata.get()));
        if (ConsumeReloadCleanupFailureForTest(
                resource_manager_test::ReloadCleanupFailure::
                    CorruptReservationToken)) {
            transaction->_cleanupSlot =
                detail::ResourceHostProviderState::MaximumReloadTransactions;
        }
        transaction->_hostApi = MakeResourceHostApiBinding(
            *this, _hostProviderState, candidateOwner, transaction, metadata.get());
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Success(
            std::move(transaction));
    } catch (...) {
        return Result<std::shared_ptr<ResourceReloadHostTransaction>>::Failure(
            "resource.host_context_allocation_failed",
            "ResourceManager could not allocate a reload Host API context.");
    }
}

Result<void> ResourceManager::PrepareHostShutdown(
    std::chrono::steady_clock::time_point deadline) {
    const auto provider = _hostProviderState;
    if (provider == nullptr) return Result<void>::Success();
    const auto quarantined = [] {
        return Result<void>::Failure(
            "resource.host_process_quarantined",
            "Resource Host shutdown preserved an owner-lost reload transaction after its reserved cleanup token failed validation.");
    };
    {
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        if (provider->Lifecycle ==
            detail::ResourceHostProviderLifecycle::Retired) {
            return Result<void>::Success();
        }
        provider->Lifecycle =
            detail::ResourceHostProviderLifecycle::Draining;
        if (provider->ProcessQuarantined) {
            return quarantined();
        }
    }

    auto pipeline = PreparePipelineShutdown(deadline);
    if (!pipeline) return pipeline;

    while (true) {
        PumpRetainedReloadCleanup(provider);
        auto lock = ::tye::detail::LockResourceMutex(provider->Mutex, ::tye::resource_manager_test::ResourceMutex::Provider);
        // Last-reference rollback can quarantine the provider after the entry
        // check. Draining its retained slot does not revoke that sticky fault.
        if (provider->ProcessQuarantined) return quarantined();
        const bool transactionOwnerPresent = std::any_of(
            provider->ReloadTransactions.begin(),
            provider->ReloadTransactions.end(),
            [](const auto& slot) {
                return slot.Reserved || slot.Retained != nullptr ||
                       slot.Claimed;
            });
        if (provider->ActiveCalls == 0 && !transactionOwnerPresent) {
            return Result<void>::Success();
        }
        if (provider->ActiveCalls == 0 ||
            std::chrono::steady_clock::now() >= deadline) {
            return Result<void>::Failure(
                "resource.host_shutdown_blocked",
                transactionOwnerPresent
                    ? "Resource Host shutdown retained an unfinished reload transaction."
                    : "Resource Host shutdown reached its deadline while a provider call remained active.");
        }
        try {
            if (const auto hook = resource_manager_test::ResourceProviderWaitHookForTesting.load(std::memory_order_acquire))
                hook(&provider->Wake);
            provider->Wake.wait_until(lock, deadline, [&] {
                return provider->ActiveCalls == 0;
            });
        } catch (const std::system_error&) {
            detail::FailResourceSynchronization();
        }
    }
}

namespace {
std::atomic<std::uint64_t> NextResourceLoadScope{1};
}

bool resource_manager_test::SeedNextResourceLoadScopeIdentityForTesting(std::uint64_t value) noexcept {
    if (!value) return false;
    auto current = NextResourceLoadScope.load(std::memory_order_relaxed);
    while (current && current <= value) {
        if (NextResourceLoadScope.compare_exchange_weak(current, value, std::memory_order_relaxed)) return true;
    }
    return false;
}

class ResourceLoadScopeImpl final : public ResourceLoadScope {
    using AccessList = std::vector<CommandAccessDeclaration,
        detail::ResourceMetadataAllocator<CommandAccessDeclaration>>;
public:
    ResourceLoadScopeImpl(std::shared_ptr<detail::ResourceHostProviderState> provider,
        ModuleGenerationOwner owner, LogicalCommandId command, std::shared_ptr<const void> pin,
        std::uint64_t identity, std::shared_ptr<detail::ResourceMetadataMemory> memory,
        std::weak_ptr<ResourceReloadTransaction> reload,
        std::shared_ptr<const ResourceConfigurationAuthority> configuration)
        : _provider(std::move(provider)), _owner(owner), _command(command),
          _pin(std::move(pin)), _identity(identity), _memory(std::move(memory)),
          _accesses(detail::ResourceMetadataAllocator<CommandAccessDeclaration>(_memory)),
          _reload(std::move(reload)), _candidateRoute(!_reload.expired()),
          _configuration(std::move(configuration)) {}
    ~ResourceLoadScopeImpl() override { Cancel(); }
    LogicalCommandId Command() const noexcept override { return _command; }
    std::span<const CommandAccessDeclaration> Accesses() const noexcept override { return _accesses; }

    Result<std::shared_ptr<const ResourceAccessProof>> CaptureAcquisitionProof(TyeAbiOpaqueHandle token) override {
        CommandAccessMode mode;
        {
            auto lock = LockScope();
            if (_cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count ||
                _modes[token.Index] == 0)
                return Result<std::shared_ptr<const ResourceAccessProof>>::Failure(
                    "resource.access_source_mismatch", "Only this acquisition's declared access may be exported.");
            mode = _modes[token.Index] == 2 ? CommandAccessMode::Write : CommandAccessMode::Read;
        }
        auto proof = CaptureAcquisitionProof(token, mode);
        if (proof) std::const_pointer_cast<ResourceAccessProof>(proof.Value())->_refreshSourceMode = true;
        return proof;
    }
    Result<std::shared_ptr<const ResourceAccessProof>> CaptureAcquisitionProof(
        TyeAbiOpaqueHandle token, CommandAccessMode mode) override {
        using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
        {
            auto lock = LockScope();
            if (_cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count ||
                (mode != CommandAccessMode::Read && mode != CommandAccessMode::Write) ||
                _modes[token.Index] == 0 || (mode == CommandAccessMode::Write && _modes[token.Index] != 2))
                return Output::Failure("resource.access_source_mismatch", "Only this acquisition's declared access may be exported.");
        }
        auto prepared = PrepareAcquisition(token);
        if (!prepared) return Output::Failure(prepared.GetError());
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Output::Failure("resource.host_closed", "The original resource provider is closed.");
        std::shared_ptr<detail::ResourceLoadRequest> request;
        TyeAbiResourceNativeRequestV1 native{};
        TyeAbiResourceViewRequestV1 view{};
        std::optional<CommandAccessDeclaration> existingAccess;
        {
            auto lock = LockScope();
            if (_cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count ||
                !_payloadPrepared[token.Index] || _modes[token.Index] == 0 ||
                (mode == CommandAccessMode::Write && _modes[token.Index] != 2))
                return Output::Failure("resource.access_source_mismatch", "Only a prepared acquisition's declared access may be exported.");
            request = _requests[token.Index]; native = _native[token.Index]; view = _views[token.Index];
            if (const auto slot = _acquisitionLayouts[token.Index]) existingAccess = _layoutAccesses[slot - 1];
        }
        auto reload = _reload.lock();
        if (_candidateRoute && !reload) return Output::Failure("resource.codec_candidate_expired", "Candidate proof cannot fall back to published storage.");
        auto captured = call.Resources().CaptureScopedAccessProof(request, _command, _owner, mode, native, view,
            reload.get(), shared_from_this(), token, existingAccess ? &*existingAccess : nullptr);
        if (captured) {
            auto lock = LockScope();
            if (_cancelled) return Output::Failure("resource.load_cancelled", "Source preparation was cancelled.");
            // Still unpublished: keep this acquisition/representation/version,
            // sharing only original scope-local canonical layout evidence.
            auto proof = std::const_pointer_cast<ResourceAccessProof>(captured.Value());
            auto canonical = CanonicalizeAccess(proof->_access, &_acquisitionLayouts[token.Index]);
            if (!canonical) return Output::Failure(canonical.GetError());
        }
        return captured;
    }

    Result<std::shared_ptr<const ResourceAccessProof>> CaptureBindingProof(
        std::uint64_t provider, abi::ResourceLeaseToken token) override {
        using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Output::Failure("resource.host_closed", "The original resource provider is closed.");
        { auto lock = LockScope();
          if (_cancelled) return Output::Failure("resource.access_source_mismatch", "The consumer preparation scope is closed."); }
        auto reload = _reload.lock();
        if (_candidateRoute && !reload) return Output::Failure("resource.codec_candidate_expired", "Candidate proof cannot fall back to published storage.");
        auto proof = call.Resources().CaptureBindingAccessProof(provider, token, _command, _owner, reload.get(), _configuration);
        return CanonicalizeBindingProof(std::move(proof));
    }

    Result<std::shared_ptr<const ResourceAccessProof>> CaptureBindingProof(
        std::uint64_t provider, abi::ResourceLeaseToken token, std::uint64_t layout,
        CommandAccessMode mode) override {
        using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Output::Failure("resource.host_closed", "The original resource provider is closed.");
        { auto lock = LockScope();
          if (_cancelled) return Output::Failure("resource.access_source_mismatch", "The consumer preparation scope is closed."); }
        auto reload = _reload.lock();
        if (_candidateRoute && !reload) return Output::Failure("resource.codec_candidate_expired", "Candidate proof cannot fall back to published storage.");
        return CanonicalizeBindingProof(call.Resources().CaptureBindingAccessProof(
            provider, token, layout, _command, _owner, mode, reload.get(), _configuration));
    }

    Result<TyeAccessGrant> DeclareCompleteBinding(const TyeResourceBindingRequestV1& request,
        const std::function<Result<TyeAccessGrant>(std::shared_ptr<const ResourceAccessProof>)>& commit) override {
        using Output = Result<TyeAccessGrant>;
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Output::Failure("resource.host_closed", "The resource provider is closed.");
        struct Pending final {
            abi::ResourceLeaseHostApi Api;
            abi::ResourceLeaseToken Token{};
            ~Pending() { if (Token.IsValid()) { abi::ModuleError e{}; Api.Release(Api.Context, Token, &e); } }
        } pending{call.Resources().PayloadLeaseHostApi()};
        std::shared_ptr<ResourceAccessProof> proof;
        auto self = shared_from_this();
        auto reload = _reload.lock();
        if (_candidateRoute && !reload) return Output::Failure("resource.codec_candidate_expired", "The candidate cannot fall back to published storage.");
        // Serialize complete-declaration commit with seal/cancel, but do not
        // hold the scope data mutex across validation of earlier same-scope
        // grants. Their SourceLive checks legitimately take that data mutex.
        auto preparationLock = LockBindingPreparation();
        auto lock = LockScope();
        if (_sealed || _cancelled || _handleBindingCount == _handleBindings.size())
            return Output::Failure("resource.load_scope_closed", "The bounded declaration scope is closed or full.");
        auto binding = call.Resources().DeclareCompleteBinding(request, _command, _owner, reload.get(), _configuration);
        if (!binding) return Output::Failure(binding.GetError());
        pending.Token = binding.Value().Token;
        auto captured = call.Resources().CaptureBindingAccessProof(pending.Api.ProviderIdentity,
            pending.Token, _command, _owner, reload.get(), _configuration);
        if (!captured) return Output::Failure(captured.GetError());
        proof = std::const_pointer_cast<ResourceAccessProof>(std::move(captured).Value());
        const auto key = proof->Access().Key;
        const bool existed = std::any_of(_layoutAccesses.begin(), _layoutAccesses.end(),
            [&](const auto& a) { return a && a->Key == key; });
        std::uint16_t slot = 0;
        auto canonical = CanonicalizeAccess(proof->_access, &slot);
        if (!canonical) return Output::Failure(canonical.GetError());
        lock.unlock();
        auto rollbackLayout = [&] {
            auto dataLock = LockScope();
            if (!existed && slot) _layoutAccesses[slot - 1].reset();
        };
        try {
            auto result = commit(proof);
            if (!result) { rollbackLayout(); return result; }
            RelockScope(lock);
            if (_cancelled) return Output::Failure("resource.load_cancelled", "The preparation was cancelled before Binding publication.");
            _handleBindings[_handleBindingCount++] = pending.Token;
            proof->_bindingSource = pending.Token.Id;
            proof->_sourceScope = std::move(self);
            pending.Token = {};
            return result;
        } catch (...) {
            rollbackLayout();
            return Output::Failure("resource.binding_declaration_failed", "Declaration failed before publishing a Command grant.");
        }
    }
    bool BindingSourceLive(std::uint64_t id, bool final) const noexcept override {
        auto lock = LockScope();
        return !_cancelled && (!final || _prepared) && std::any_of(_handleBindings.begin(),
            _handleBindings.begin() + _handleBindingCount, [&](auto token) { return token.Id == id; });
    }

    Result<void> DeclareView(const TyeAbiResourceViewRequestV1& request) override {
        auto lock = LockScope();
        const auto token = request.Acquisition;
        if (request.StructSize < sizeof(request) || request.Access != TYE_ABI_ACCESS_READ ||
            !detail::ValidViewKey(request.Key) || !request.StableType ||
            std::any_of(std::begin(request.Reserved), std::end(request.Reserved), [](auto v) { return v != 0; }) ||
            _sealed || _cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count ||
            _requests[token.Index]->StableType != request.StableType)
            return Result<void>::Failure("resource.view_declaration_invalid", "Stable views require a complete readonly Bind declaration.");
        auto& previous = _views[token.Index];
        if (previous.Key.ViewId && !detail::SameViewKey(previous.Key, request.Key))
            return Result<void>::Failure("resource.view_declaration_conflict", "An acquisition cannot change its declared view contract.");
        previous = request;
        _modes[token.Index] = std::max(_modes[token.Index], 1u);
        return Result<void>::Success();
    }

    Result<void> DeclareNative(const TyeAbiResourceNativeRequestV1& request) override {
        auto lock = LockScope();
        const auto token = request.Acquisition;
        if (request.StructSize < sizeof(request) || request.Access > TYE_ABI_ACCESS_WRITE ||
            !request.NativeType || !request.StableType || !request.PayloadSize || !request.PayloadAlignment ||
            (request.PayloadAlignment & (request.PayloadAlignment - 1)) ||
            std::any_of(std::begin(request.Reserved), std::end(request.Reserved), [](auto v) { return v != 0; }) ||
            _sealed || _cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count ||
            _requests[token.Index]->StableType != request.StableType)
            return Result<void>::Failure("resource.native_declaration_invalid", "Native access requires a complete owner-local Bind declaration.");
        if (request.Access == TYE_ABI_ACCESS_WRITE && _requests[token.Index]->Policy == detail::ResourceLoadPolicy::SharedReadOnly)
            return Result<void>::Failure("resource.read_only", "Shared resources cannot grant native write access.");
        auto& previous = _native[token.Index];
        if (previous.NativeType && (previous.NativeType != request.NativeType || previous.Access != request.Access ||
            previous.PayloadSize != request.PayloadSize || previous.PayloadAlignment != request.PayloadAlignment))
            return Result<void>::Failure("resource.native_declaration_conflict", "One acquisition cannot change its native contract.");
        previous = request;
        _modes[token.Index] = std::max(_modes[token.Index], request.Access == TYE_ABI_ACCESS_WRITE ? 2u : 1u);
        return Result<void>::Success();
    }

    Result<void> DeclareAccess(TyeAbiOpaqueHandle token, CommandAccessMode access) override {
        auto lock = LockScope();
        if (_sealed || _cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count)
            return Result<void>::Failure("resource.load_scope_closed", "Only this live Bind scope may declare resource access.");
        if (access == CommandAccessMode::Write && _requests[token.Index]->Policy == detail::ResourceLoadPolicy::SharedReadOnly)
            return Result<void>::Failure("resource.read_only", "Readonly declarations do not support write access.");
        _modes[token.Index] = std::max(_modes[token.Index], access == CommandAccessMode::Write ? 2u : 1u);
        return Result<void>::Success();
    }

    Result<TyeAbiOpaqueHandle> Declare(const TyeAbiResourceLoadRequestV1& request) override {
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Result<TyeAbiOpaqueHandle>::Failure("resource.host_closed", "Resource loading is closed.");
        auto declared = call.Resources().DeclareScopedLoad(request, _configuration);
        if (!declared) return Result<TyeAbiOpaqueHandle>::Failure(declared.GetError());
        auto lock = LockScope();
        if (_sealed || _cancelled || _count == _requests.size())
            return Result<TyeAbiOpaqueHandle>::Failure("resource.load_scope_closed", "The declaration scope is closed or full.");
        const auto index = static_cast<std::uint32_t>(_count++);
        _requests[index] = std::move(declared).Value();
        return Result<TyeAbiOpaqueHandle>::Success(TyeAbiOpaqueHandle{index, 1, _identity});
    }

    Result<void> Prepare() override {
        std::array<std::shared_ptr<detail::ResourceLoadRequest>, 128> requests;
        std::array<unsigned, 128> modes;
        std::size_t count;
        std::optional<std::size_t> ambiguous;
        {
            auto preparationLock = LockBindingPreparation();
            auto lock = LockScope();
            if (_cancelled) return Result<void>::Failure("resource.load_cancelled", "The candidate was cancelled.");
            if (_sealed) return _prepared ? Result<void>::Success()
                : Result<void>::Failure("resource.load_scope_busy", "The scope is already preparing.");
            _sealed = true;
            count = _count;
            requests = _requests;
            modes = _modes;
            for (std::size_t i = 0; i < count; ++i)
                if (_inheritedSelections[i] && _native[i].NativeType && _views[i].Key.ViewId) { ambiguous = i; break; }
        }
        if (ambiguous) {
            Cancel();
            return Result<void>::Failure("access.representation_ambiguous", "INHERIT acquired another representation before final preparation: Command " +
                std::to_string(_command.Host) + "/" + std::to_string(_command.Slot) + "/" + std::to_string(_command.Generation) +
                ", acquisition " + std::to_string(_identity) + "/" + std::to_string(*ambiguous) + "/1.");
        }
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Result<void>::Failure("resource.host_closed", "Resource loading is closed.");
        AccessList accesses{detail::ResourceMetadataAllocator<CommandAccessDeclaration>(_memory)};
        try { accesses.reserve(count); }
        catch (...) {
            Cancel();
            return Result<void>::Failure("resource.load_access_allocation_failed", "The candidate cannot reserve its final resource access records.");
        }
        for (std::size_t i = 0; i < count; ++i) {
            auto result = PrepareAcquisition({static_cast<std::uint32_t>(i), 1, _identity});
            if (!result) { Cancel(); return result; }
            auto reload = _reload.lock();
            if (_candidateRoute && !reload) {
                Cancel();
                return Result<void>::Failure("resource.codec_candidate_expired", "Candidate preparation cannot fall back to the published provider.");
            }
            if (modes[i] != 0) {
                const auto mode = modes[i] == 2 ? CommandAccessMode::Write : CommandAccessMode::Read;
                std::optional<CommandAccessDeclaration> original;
                { auto lock = LockScope();
                  if (const auto slot = _acquisitionLayouts[i]) original = _layoutAccesses[slot - 1]; }
                auto proof = call.Resources().PrepareScopedLoadAccess(requests[i], _command, mode,
                    reload.get(), original ? &*original : nullptr);
                if (!proof) { Cancel(); return Result<void>::Failure(proof.GetError()); }
                proof.Value().Mode = mode;
                if (!proof.Value().Layout.Validate(proof.Value().Layout.Context, proof.Value().Key, proof.Value().Layout.Revision)) {
                    Cancel();
                    return Result<void>::Failure("resource.layout_changed", "Original source layout changed before final preparation.");
                }
                auto canonical = [&] {
                    auto lock = LockScope();
                    return CanonicalizeAccess(proof.Value(), &_acquisitionLayouts[i]);
                }();
                if (!canonical) { Cancel(); return canonical; }
                const auto existing = std::find_if(accesses.begin(), accesses.end(), [&](const auto& access) {
                    return access.Key == proof.Value().Key;
                });
                if (existing == accesses.end()) {
                    accesses.push_back(std::move(proof).Value());
                } else {
                    // Multiple acquisition tokens may name one resource. The
                    // graph owns one access proof; the scope still returns
                    // each acquisition independently on release/rollback.
                    if (existing->Layout.Revision != proof.Value().Layout.Revision) {
                        Cancel();
                        return Result<void>::Failure("resource.layout_changed", "The shared resource layout changed during candidate preparation.");
                    }
                    if (modes[i] == 2) existing->Mode = CommandAccessMode::Write;
                }
            }
        }
        auto lock = LockScope();
        if (!_cancelled) { _accesses = std::move(accesses); _prepared = true; }
        return _cancelled ? Result<void>::Failure("resource.load_cancelled", "The candidate was cancelled.") : Result<void>::Success();
    }

    Result<void> RetainInheritedSelection(TyeAbiOpaqueHandle token, bool stableView) override {
        auto lock = LockScope();
        if (_cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count)
            return Result<void>::Failure("resource.access_source_mismatch", "The original acquisition has retired.");
        const bool native = _native[token.Index].NativeType != nullptr, view = _views[token.Index].Key.ViewId != 0;
        if (native && view) return Result<void>::Failure("access.representation_ambiguous", "INHERIT requires one current declaration.");
        if ((stableView ? !view : !native) || _inheritedSelections[token.Index] == UINT32_MAX)
            return Result<void>::Failure("access.representation_denied", "The inherited declaration is unavailable.");
        ++_inheritedSelections[token.Index];
        return Result<void>::Success();
    }
    void ReleaseInheritedSelection(TyeAbiOpaqueHandle token) noexcept override {
        auto lock = LockScope();
        if (token.Provider == _identity && token.Generation == 1 && token.Index < _count && _inheritedSelections[token.Index])
            --_inheritedSelections[token.Index];
    }
    bool SourceLive(TyeAbiOpaqueHandle token, bool requireFinalPreparation) const noexcept override {
        auto lock = LockScope();
        return !_cancelled && (!requireFinalPreparation || _prepared) && token.Provider == _identity &&
            token.Generation == 1 && token.Index < _count && _payloadPrepared[token.Index];
    }

    Result<void> PrepareAcquisition(TyeAbiOpaqueHandle token) override {
        std::shared_ptr<detail::ResourceLoadRequest> request;
        TyeAbiResourceNativeRequestV1 native{};
        TyeAbiResourceViewRequestV1 view{};
        bool preparePayload = false;
        const auto index = token.Index;
        {
            auto lock = LockScope();
            if (_cancelled || token.Provider != _identity || token.Generation != 1 || index >= _count)
                return Result<void>::Failure("resource.access_source_mismatch", "Only this live acquisition may prepare.");
            if (_preparing[index]) return Result<void>::Failure("resource.load_scope_busy", "This acquisition is already preparing.");
            preparePayload = !_payloadPrepared[index];
            if (!_nativeBindings[index].IsValid()) native = _native[index];
            if (!_viewBindings[index].IsValid()) view = _views[index];
            if (!preparePayload && !native.NativeType && !view.Key.ViewId) return Result<void>::Success();
            request = _requests[index]; _preparing[index] = true;
        }
        const auto prepared = [&]() -> Result<void> {
          try {
            ResourceProviderCall call;
            if (!call.Begin(_provider)) return Result<void>::Failure("resource.host_closed", "Resource preparation is closed.");
            std::optional<std::chrono::steady_clock::time_point> deadline;
            {
                auto lock = LockScope(); deadline = _preparationDeadline;
            }
            if (!deadline) {
                auto candidate = call.Resources().ResourceLoadPreparationDeadline();
                if (!candidate) return Result<void>::Failure(candidate.GetError());
                auto lock = LockScope();
                if (!_preparationDeadline) _preparationDeadline = candidate.Value();
                deadline = _preparationDeadline;
            }
            auto reload = _reload.lock();
            if (_candidateRoute && !reload)
                return Result<void>::Failure("resource.codec_candidate_expired", "Candidate preparation cannot fall back to published storage.");
            if (preparePayload) {
                auto value = reload ? reload->PrepareCandidateLoad(request, *deadline) : call.Resources().PrepareScopedLoad(request, *deadline);
                if (!value) return value;
            }
            const auto publishBinding = [&](auto& preparedBinding, bool stableView) -> Result<void> {
                if (!preparedBinding) return Result<void>::Failure(preparedBinding.GetError());
                {
                    auto lock = LockScope();
                    if (!_cancelled) {
                        (stableView ? _viewBindings[index] : _nativeBindings[index]) = preparedBinding.Value().Token;
                        return Result<void>::Success();
                    }
                }
                const auto host = call.Resources().PayloadLeaseHostApi();
                abi::ModuleError error{};
                host.Release(host.Context, preparedBinding.Value().Token, &error);
                return Result<void>::Failure("resource.load_cancelled", "Candidate cancelled before binding publication.");
            };
            if (native.NativeType) {
                auto binding = call.Resources().DeclareScopedNativeAccess(request, _command, native, _owner, reload.get());
                auto published = publishBinding(binding, false); if (!published) return published;
            }
            if (view.Key.ViewId) {
                auto binding = call.Resources().DeclareScopedViewAccess(request, _command, view, reload.get());
                auto published = publishBinding(binding, true); if (!published) return published;
            }
            auto lock = LockScope();
            if (_cancelled) return Result<void>::Failure("resource.load_cancelled", "Candidate cancelled before acquisition publication.");
            _payloadPrepared[index] = true;
            return Result<void>::Success();
          } catch (...) {
            return Result<void>::Failure("resource.load_preparation_failed", "Acquisition preparation could not complete.");
          }
        }();
        { auto lock = LockScope(); _preparing[index] = false; }
        if (!prepared) Cancel();
        return prepared;
    }

    Result<TyeAbiResourceLoadResultV1> Resolve(TyeAbiOpaqueHandle token) override {
        auto request = Find(token);
        if (!request) return Result<TyeAbiResourceLoadResultV1>::Failure("resource.load_stale", "The acquisition belongs to another scope or has retired.");
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Result<TyeAbiResourceLoadResultV1>::Failure("resource.host_closed", "The resource provider is closed.");
        return call.Resources().ResolveScopedLoad(request);
    }

    Result<void> Release(TyeAbiOpaqueHandle token) override {
        auto request = Find(token);
        if (!request) return Result<void>::Failure("resource.load_stale", "The acquisition belongs to another scope or has retired.");
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return Result<void>::Failure("resource.host_closed", "The resource provider is closed.");
        return call.Resources().ReleaseScopedLoad(request);
    }

    Result<abi::ResourcePayloadView> BorrowNative(TyeAbiOpaqueHandle token, const abi::ExecutionContextIdentity& execution) override {
        abi::ResourceLeaseToken binding;
        {
            auto lock = LockScope();
            if (!_prepared || _cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count ||
                !execution.IsValid() || LogicalCommandId{execution.CommandHost, execution.CommandSlot, execution.CommandGeneration} != _command)
                return Result<abi::ResourcePayloadView>::Failure("resource.native_scope_mismatch", "Borrow requires this prepared Command callback.");
            binding = _nativeBindings[token.Index];
        }
        auto resolved = Resolve(token);
        if (!resolved) return Result<abi::ResourcePayloadView>::Failure(resolved.GetError());
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Result<abi::ResourcePayloadView>::Failure("resource.host_closed", "Native borrowing is closed.");
        return call.Resources().BorrowNativePayload(binding, execution, _configuration);
    }
    Result<abi::ResourcePayloadView> QueryNative(abi::ResourceLeaseToken token, const abi::ExecutionContextIdentity& execution) override {
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return Result<abi::ResourcePayloadView>::Failure("resource.host_closed", "Native borrowing is closed.");
        if (LogicalCommandId{execution.CommandHost, execution.CommandSlot, execution.CommandGeneration} != _command)
            return Result<abi::ResourcePayloadView>::Failure("resource.native_scope_mismatch", "Lease belongs to another Command.");
        return call.Resources().QueryNativePayload(token, execution);
    }
    Result<void> ReleaseNative(abi::ResourceLeaseToken token, const abi::ExecutionContextIdentity& execution) override {
        if (LogicalCommandId{execution.CommandHost, execution.CommandSlot, execution.CommandGeneration} != _command)
            return Result<void>::Failure("resource.native_scope_mismatch", "Lease belongs to another Command.");
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return Result<void>::Failure("resource.host_closed", "Native borrowing is closed.");
        return call.Resources().ReleaseNativePayload(token, execution);
    }
    Result<TyeAbiResourceViewV1> BorrowView(TyeAbiOpaqueHandle token, const abi::ExecutionContextIdentity& execution) override {
        abi::ResourceLeaseToken binding;
        {
            auto lock = LockScope();
            if (!_prepared || _cancelled || token.Provider != _identity || token.Generation != 1 || token.Index >= _count ||
                !execution.IsValid() || LogicalCommandId{execution.CommandHost, execution.CommandSlot, execution.CommandGeneration} != _command)
                return Result<TyeAbiResourceViewV1>::Failure("resource.view_scope_mismatch", "Borrow requires this prepared Command callback.");
            binding = _viewBindings[token.Index];
        }
        auto resolved = Resolve(token);
        if (!resolved) return Result<TyeAbiResourceViewV1>::Failure(resolved.GetError());
        ResourceProviderCall call;
        if (!call.Begin(_provider)) return Result<TyeAbiResourceViewV1>::Failure("resource.host_closed", "View borrowing is closed.");
        return call.Resources().BorrowViewPayload(binding, execution, _configuration);
    }
    Result<TyeAbiResourceViewV1> QueryView(abi::ResourceLeaseToken token, const abi::ExecutionContextIdentity& execution) override {
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return Result<TyeAbiResourceViewV1>::Failure("resource.host_closed", "View borrowing is closed.");
        if (LogicalCommandId{execution.CommandHost, execution.CommandSlot, execution.CommandGeneration} != _command)
            return Result<TyeAbiResourceViewV1>::Failure("resource.view_scope_mismatch", "Lease belongs to another Command.");
        return call.Resources().QueryViewPayload(token, execution);
    }
    Result<void> ReleaseView(abi::ResourceLeaseToken token, const abi::ExecutionContextIdentity& execution) override {
        if (LogicalCommandId{execution.CommandHost, execution.CommandSlot, execution.CommandGeneration} != _command)
            return Result<void>::Failure("resource.view_scope_mismatch", "Lease belongs to another Command.");
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return Result<void>::Failure("resource.host_closed", "View borrowing is closed.");
        return call.Resources().ReleaseViewPayload(token, execution);
    }
    void EndExecution(const abi::ExecutionContextIdentity& execution) noexcept override {
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return;
        const auto api = call.Resources().PayloadLeaseHostApi();
        api.EndExecution(api.Context, &execution);
    }

    void RequestCancellation() noexcept override {
        std::array<std::shared_ptr<detail::ResourceLoadRequest>, 128> requests;
        std::size_t count;
        {
            auto lock = LockScope();
            _cancelled = true;
            requests = _requests;
            count = _count;
        }
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return;
        for (std::size_t i = 0; i < count; ++i)
            static_cast<void>(call.Resources().CancelScopedLoad(requests[i]));
    }

    void Cancel() noexcept override {
        std::array<std::shared_ptr<detail::ResourceLoadRequest>, 128> requests;
        std::array<abi::ResourceLeaseToken, 128> bindings;
        std::array<abi::ResourceLeaseToken, 128> viewBindings;
        std::array<abi::ResourceLeaseToken, 64> handleBindings;
        std::size_t count;
        {
            auto preparationLock = LockBindingPreparation();
            auto lock = LockScope();
            if (_cleanupStarted) return;
            _cleanupStarted = true;
            _cancelled = true;
            count = _count;
            requests = _requests;
            bindings = _nativeBindings;
            _nativeBindings = {};
            viewBindings = _viewBindings;
            _viewBindings = {};
            handleBindings = _handleBindings;
            _handleBindings = {};
            _handleBindingCount = 0;
        }
        ResourceProviderCall call;
        if (!call.Begin(_provider, true)) return;
        for (auto token : handleBindings) if (token.IsValid()) {
            const auto api = call.Resources().PayloadLeaseHostApi();
            abi::ModuleError error{};
            api.Release(api.Context, token, &error);
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (viewBindings[i].IsValid()) {
                const auto api = call.Resources().PayloadLeaseHostApi();
                abi::ModuleError error{};
                api.Release(api.Context, viewBindings[i], &error);
            }
            if (bindings[i].IsValid()) {
                const auto api = call.Resources().PayloadLeaseHostApi();
                abi::ModuleError error{};
                api.Release(api.Context, bindings[i], &error);
            }
            static_cast<void>(call.Resources().CancelScopedLoad(requests[i]));
        }
        try { call.Resources().PumpScopedLoads(); }
        catch (...) { /* Scope destruction cannot propagate an exception. */ }
    }
private:
    Result<std::shared_ptr<const ResourceAccessProof>> CanonicalizeBindingProof(
        Result<std::shared_ptr<const ResourceAccessProof>> captured) {
        using Output = Result<std::shared_ptr<const ResourceAccessProof>>;
        if (!captured) return captured;
        auto lock = LockScope();
        if (_cancelled) return Output::Failure("resource.load_cancelled", "The consumer preparation scope was cancelled.");
        // The Manager has just validated this independent, unpublished proof.
        // Only structural evidence is shared; never source ownership or mode.
        auto proof = std::const_pointer_cast<ResourceAccessProof>(captured.Value());
        auto canonical = CanonicalizeAccess(proof->_access);
        if (!canonical) return Output::Failure(canonical.GetError());
        return captured;
    }
    // All entries belong to this immutable scope's configuration/candidate and
    // Command. Reuse structural evidence only; each proof still captures and
    // validates its actual payload/content revision in ResourceManager.
    Result<void> CanonicalizeAccess(CommandAccessDeclaration& access, std::uint16_t* acquisitionSlot = nullptr) {
        if (access.Command != _command || !access.Layout.IsValid() ||
            !access.Layout.Validate(access.Layout.Context, access.Key, access.Layout.Revision))
            return Result<void>::Failure("resource.layout_changed", "The source must retain its original live Command and layout authority.");
        for (std::size_t i = 0; i < _layoutAccesses.size(); ++i) {
            const auto& original = _layoutAccesses[i];
            if (!original || original->Key != access.Key) continue;
            if (original->Command != access.Command || original->Layout.Revision != access.Layout.Revision ||
                !original->Layout.IsValid() || !original->Layout.Validate(original->Layout.Context, original->Key, original->Layout.Revision))
                return Result<void>::Failure("resource.layout_changed", "Scope aliases disagree on original canonical layout evidence.");
            access.Layout = original->Layout;
            if (acquisitionSlot) *acquisitionSlot = static_cast<std::uint16_t>(i + 1);
            return Result<void>::Success();
        }
        for (std::size_t i = 0; i < _layoutAccesses.size(); ++i) {
            if (_layoutAccesses[i]) continue;
            _layoutAccesses[i] = access;
            if (acquisitionSlot) *acquisitionSlot = static_cast<std::uint16_t>(i + 1);
            return Result<void>::Success();
        }
        return Result<void>::Failure("resource.layout_capacity_exhausted", "The scope's bounded canonical layout cache is full.");
    }
    std::shared_ptr<detail::ResourceLoadRequest> Find(TyeAbiOpaqueHandle token) {
        auto lock = LockScope();
        return token.Provider == _identity && token.Generation == 1 && token.Index < _count && !_cancelled
            ? _requests[token.Index] : nullptr;
    }
    std::shared_ptr<detail::ResourceHostProviderState> _provider;
    ModuleGenerationOwner _owner;
    LogicalCommandId _command;
    std::shared_ptr<const void> _pin;
    std::uint64_t _identity;
    std::unique_lock<std::mutex> LockScope() const {
        return detail::LockResourceMutex(_mutex, resource_manager_test::ResourceMutex::LoadScope);
    }
    std::unique_lock<std::mutex> LockBindingPreparation() {
        return detail::LockResourceMutex(_bindingPreparationMutex, resource_manager_test::ResourceMutex::BindingPreparation);
    }
    void RelockScope(std::unique_lock<std::mutex>& lock) {
        static_cast<void>(detail::AcquireResourceMutex(lock, resource_manager_test::ResourceMutex::LoadScope, false));
    }
    const std::shared_ptr<detail::ResourceMetadataMemory> _memory;
    mutable std::mutex _mutex;
    std::mutex _bindingPreparationMutex;
    std::array<std::shared_ptr<detail::ResourceLoadRequest>, 128> _requests;
    std::array<unsigned, 128> _modes{};
    std::array<TyeAbiResourceNativeRequestV1, 128> _native{};
    std::array<abi::ResourceLeaseToken, 128> _nativeBindings{};
    std::array<TyeAbiResourceViewRequestV1, 128> _views{};
    std::array<abi::ResourceLeaseToken, 128> _viewBindings{};
    std::array<abi::ResourceLeaseToken, 64> _handleBindings{};
    std::size_t _handleBindingCount = 0;
    std::array<bool, 128> _payloadPrepared{}, _preparing{};
    std::array<std::uint32_t, 128> _inheritedSelections{};
    std::array<std::optional<CommandAccessDeclaration>, 128> _layoutAccesses;
    // One cache for LOAD and LEASE, including LEASE-only scopes. Acquisition
    // entries retain indices, not a parallel set of layout authorities.
    std::array<std::uint16_t, 128> _acquisitionLayouts{};
    std::optional<std::chrono::steady_clock::time_point> _preparationDeadline;
    AccessList _accesses;
    std::weak_ptr<ResourceReloadTransaction> _reload;
    bool _candidateRoute = false;
    std::shared_ptr<const ResourceConfigurationAuthority> _configuration;
    std::size_t _count = 0;
    bool _sealed = false;
    bool _prepared = false;
    bool _cancelled = false;
    bool _cleanupStarted = false;
};

Result<std::shared_ptr<ResourceLoadScope>> CreateResourceLoadScope(
    const abi::ResourceHostApi& source, ModuleGenerationOwner actualOwner,
    LogicalCommandId command, std::shared_ptr<const void> codeLifetime,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration) {
    if (source.Context == nullptr || !actualOwner.IsValid() || !command.IsValid() || !codeLifetime)
        return Result<std::shared_ptr<ResourceLoadScope>>::Failure("resource.load_scope_invalid", "A load scope requires a real Command and generation pin.");
    auto& bridge = *static_cast<ResourceHostBridge*>(source.Context);
    ResourceHostCall call;
    abi::ModuleError error{};
    if (bridge.Owner != actualOwner || !call.Begin(bridge, false, &error))
        return Result<std::shared_ptr<ResourceLoadScope>>::Failure("resource.load_owner_mismatch", "The resource route does not authorize this generation.");
    auto authorized = call.Resources().ValidateConfigurationAuthority(configuration);
    if (!authorized) return Result<std::shared_ptr<ResourceLoadScope>>::Failure(authorized.GetError());
    if (configuration && !bridge.Reload.expired())
        return Result<std::shared_ptr<ResourceLoadScope>>::Failure("resource.configuration_busy",
            "A load scope cannot combine configuration and codec replacement authority.");
    const auto id = TakeIdentity(NextResourceLoadScope);
    if (!id)
        return Result<std::shared_ptr<ResourceLoadScope>>::Failure("resource.load_scope_exhausted", "Load scope identity cannot wrap.");
    try {
        return Result<std::shared_ptr<ResourceLoadScope>>::Success(std::allocate_shared<ResourceLoadScopeImpl>(
            detail::ResourceMetadataAllocator<ResourceLoadScopeImpl>(call.Resources()._metadataMemory),
            bridge.Provider, actualOwner, command, std::move(codeLifetime), id, call.Resources()._metadataMemory,
            std::dynamic_pointer_cast<ResourceReloadTransaction>(bridge.Reload.lock()), std::move(configuration)));
    } catch (...) {
        return Result<std::shared_ptr<ResourceLoadScope>>::Failure("resource.load_scope_allocation_failed", "The Host could not retain the load scope.");
    }
}

namespace {
void SetLoadError(TyeAbiModuleError* output, std::string_view code, std::string_view message) noexcept {
    if (!output) return;
    *output = {};
    const auto copy = [](auto& destination, std::string_view text) {
        std::memcpy(destination, text.data(), std::min(sizeof(destination) - 1, text.size()));
    };
    copy(output->Code, code); copy(output->Message, message);
}
template<class Operation> std::uint32_t LoadCallback(TyeAbiModuleError* error, Operation&& operation) noexcept {
    if (error) *error = {};
    return detail::InvokeCAbi(error, "resource.load_host_failure", "The resource operation failed without publication.", [&]() -> std::uint32_t {
        auto result = operation();
        if (result) return 1;
        if (error) result.GetError().WriteToBuffers(error->Code, error->Message);
        return 0;
    });
}
std::uint32_t TYE_ABI_CALL DeclareLoad(void* context, const TyeAbiResourceLoadRequestV1* request,
    TyeAbiOpaqueHandle* output, TyeAbiModuleError* error) {
    ObserveViewForTest("host-DeclareLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        const auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_BIND || !request || !output)
            return Result<void>::Failure("resource.load_scope_invalid", "Resource declarations require a live Bind callback.");
        auto declared = invocation->Scope->Declare(*request);
        if (!declared) return Result<void>::Failure(declared.GetError());
        *output = declared.Value();
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL DeclareLoadAccess(void* context, TyeAbiOpaqueHandle token, std::uint32_t access, TyeAbiModuleError* error) {
    ObserveViewForTest("host-DeclareLoadAccess");
    return LoadCallback(error, [&]() -> Result<void> {
        const auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_BIND || access > TYE_ABI_ACCESS_WRITE)
            return Result<void>::Failure("resource.load_scope_invalid", "Resource access declarations require a live Bind callback.");
        return invocation->Scope->DeclareAccess(token, access == TYE_ABI_ACCESS_WRITE ? CommandAccessMode::Write : CommandAccessMode::Read);
    });
}
std::uint32_t TYE_ABI_CALL ResolveLoad(void* context, TyeAbiOpaqueHandle token,
    TyeAbiResourceLoadResultV1* output, TyeAbiModuleError* error) {
    ObserveViewForTest("host-ResolveLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        const auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
            !output || output->StructSize < sizeof(*output))
            return Result<void>::Failure("resource.load_scope_invalid", "Resolve requires a Run callback and a complete output record.");
        auto resolved = invocation->Scope->Resolve(token);
        if (!resolved) return Result<void>::Failure(resolved.GetError());
        *output = resolved.Value();
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL ReleaseLoad(void* context, TyeAbiOpaqueHandle token, TyeAbiModuleError* error) {
    ObserveViewForTest("host-ReleaseLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        const auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope ||
            (invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_BIND && invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN))
            return Result<void>::Failure("resource.load_scope_invalid", "Release requires a live resource callback scope.");
        return invocation->Scope->Release(token);
    });
}
TyeAbiResourceNativeViewV1 NativeView(const abi::ResourcePayloadView& value) {
    TyeAbiResourceNativeViewV1 result{};
    result.StructSize = sizeof(result); result.Access = static_cast<std::uint32_t>(value.Access);
    result.Token = {value.Token.Id, value.Token.Generation};
    result.Resource = {value.Resource.Index, value.Resource.Generation}; result.StableType = value.Type;
    result.PayloadRevision = value.PayloadRevision; result.Payload = value.Payload;
    result.PayloadSize = value.PayloadSize; result.PayloadAlignment = value.PayloadAlignment;
    return result;
}
std::uint32_t TYE_ABI_CALL DeclareNativeLoad(void* context, const TyeAbiResourceNativeRequestV1* request, TyeAbiModuleError* error) {
    ObserveViewForTest("host-DeclareNativeLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || !request || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_BIND)
            return Result<void>::Failure("resource.native_scope_invalid", "Native declarations require Bind.");
        return invocation->Scope->DeclareNative(*request);
    });
}
std::uint32_t TYE_ABI_CALL BorrowNativeLoad(void* context, TyeAbiOpaqueHandle token,
    TyeAbiResourceNativeViewV1* output, TyeAbiModuleError* error) {
    ObserveViewForTest("host-BorrowNativeLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
            !output || output->StructSize < sizeof(*output))
            return Result<void>::Failure("resource.native_scope_invalid", "Native borrowing requires Run and a complete output.");
        auto value = invocation->Scope->BorrowNative(token, invocation->Execution);
        if (!value) return Result<void>::Failure(value.GetError());
        *output = NativeView(value.Value());
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL QueryNativeLoad(void* context, TyeAbiResourceNativeTokenV1 token,
    TyeAbiResourceNativeViewV1* output, TyeAbiModuleError* error) {
    ObserveViewForTest("host-QueryNativeLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
            !output || output->StructSize < sizeof(*output))
            return Result<void>::Failure("resource.native_scope_invalid", "Native query requires Run.");
        auto value = invocation->Scope->QueryNative({token.Id, token.Provider}, invocation->Execution);
        if (!value) return Result<void>::Failure(value.GetError());
        *output = NativeView(value.Value());
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL ReleaseNativeLoad(void* context, TyeAbiResourceNativeTokenV1 token, TyeAbiModuleError* error) {
    ObserveViewForTest("host-ReleaseNativeLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN)
            return Result<void>::Failure("resource.native_scope_invalid", "Native release requires Run.");
        return invocation->Scope->ReleaseNative({token.Id, token.Provider}, invocation->Execution);
    });
}
std::uint32_t TYE_ABI_CALL DeclareViewLoad(void* context, const TyeAbiResourceViewRequestV1* request, TyeAbiModuleError* error) {
    ObserveViewForTest("host-DeclareViewLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || !request || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_BIND)
            return Result<void>::Failure("resource.view_scope_invalid", "View declarations require Bind.");
        return invocation->Scope->DeclareView(*request);
    });
}
std::uint32_t TYE_ABI_CALL BorrowViewLoad(void* context, TyeAbiOpaqueHandle token,
    TyeAbiResourceViewV1* output, TyeAbiModuleError* error) {
    ObserveViewForTest("host-BorrowViewLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
            !output || output->StructSize < sizeof(*output))
            return Result<void>::Failure("resource.view_scope_invalid", "View borrowing requires Run and complete output storage.");
        auto value = invocation->Scope->BorrowView(token, invocation->Execution);
        if (!value) return Result<void>::Failure(value.GetError());
        *output = value.Value();
        ObserveViewForTest("output-descriptor-copy", output);
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL QueryViewLoad(void* context, TyeAbiResourceViewTokenV1 token,
    TyeAbiResourceViewV1* output, TyeAbiModuleError* error) {
    ObserveViewForTest("host-QueryViewLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
            !output || output->StructSize < sizeof(*output))
            return Result<void>::Failure("resource.view_scope_invalid", "View query requires Run and complete output storage.");
        auto value = invocation->Scope->QueryView({token.Id, token.Provider}, invocation->Execution);
        if (!value) return Result<void>::Failure(value.GetError());
        *output = value.Value();
        ObserveViewForTest("output-descriptor-copy", output);
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL ReleaseViewLoad(void* context, TyeAbiResourceViewTokenV1 token, TyeAbiModuleError* error) {
    ObserveViewForTest("host-ReleaseViewLoad");
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = ResourceLoadInvocation::Resolve(context);
        if (!invocation || !invocation->Scope || invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN)
            return Result<void>::Failure("resource.view_scope_invalid", "View release requires Run.");
        return invocation->Scope->ReleaseView({token.Id, token.Provider}, invocation->Execution);
    });
}
std::uint32_t TYE_ABI_CALL QueryLoadExtension(void* context, const TyeAbiHostExtensionRequest* request,
    void* output, std::uint32_t size, TyeAbiModuleError* error) {
    ObserveViewForTest("host-QueryLoadExtension");
    auto* invocation = ResourceLoadInvocation::Resolve(context);
    const bool completeRequest = request && request->StructSize >= sizeof(*request);
    if (invocation && completeRequest && request->InterfaceId != TYE_ABI_RESOURCE_LOAD_INTERFACE_ID &&
        request->InterfaceId != TYE_ABI_RESOURCE_NATIVE_ID && request->InterfaceId != TYE_ABI_RESOURCE_VIEW_ID && invocation->Fallback.QueryExtension)
        return invocation->Fallback.QueryExtension(invocation->Fallback.Context, request, output, size, error);
    return LoadCallback(error, [&]() -> Result<void> {
        const bool native = completeRequest && request->InterfaceId == TYE_ABI_RESOURCE_NATIVE_ID;
        const bool view = completeRequest && request->InterfaceId == TYE_ABI_RESOURCE_VIEW_ID;
        if (!invocation || !completeRequest ||
            (!native && !view && request->InterfaceId != TYE_ABI_RESOURCE_LOAD_INTERFACE_ID) ||
            request->ContractHash != (view ? TYE_ABI_RESOURCE_VIEW_HASH : native ? TYE_ABI_RESOURCE_NATIVE_HASH : TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH) ||
            request->MinimumVersion == 0 || request->MinimumVersion > TYE_ABI_RESOURCE_LOAD_VERSION ||
            request->MinimumStructSize < (view ? TYE_ABI_RESOURCE_VIEW_PREFIX_SIZE : native ? TYE_ABI_RESOURCE_NATIVE_PREFIX_SIZE : TYE_ABI_RESOURCE_LOAD_V1_PREFIX_SIZE) ||
            request->MinimumStructSize > (view ? sizeof(TyeAbiResourceViewHostV1) : native ? sizeof(TyeAbiResourceNativeHostV1) : sizeof(TyeAbiResourceLoadHostV1)) ||
            request->Scope != invocation->CallbackScope || !output || size < request->MinimumStructSize ||
            std::any_of(std::begin(request->Reserved), std::end(request->Reserved), [](auto v) { return v != 0; }))
            return Result<void>::Failure("host.extension_query_rejected", "The ResourceLoad extension request is incompatible.");
        auto scope = EnsureResourceLoadScope(*invocation);
        if (!scope) return Result<void>::Failure(scope.GetError());
        if (view) {
            if (invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_BIND &&
                (invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN || !invocation->Execution.IsValid()))
                return Result<void>::Failure("host.extension_unavailable", "Stable views require an actual callback execution.");
            const TyeAbiResourceViewHostV1 api{sizeof(api), TYE_ABI_RESOURCE_VIEW_VERSION,
                TYE_ABI_RESOURCE_VIEW_ID, TYE_ABI_RESOURCE_VIEW_HASH, invocation->CallbackScope,
                TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context, &DeclareViewLoad, &BorrowViewLoad, &QueryViewLoad, &ReleaseViewLoad};
            std::memcpy(output, &api, std::min<std::size_t>(size, sizeof(api)));
            return Result<void>::Success();
        }
        if (native) {
            if (invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_BIND &&
                (invocation->CallbackScope != TYE_ABI_HOST_SCOPE_COMMAND_RUN || !invocation->Execution.IsValid()))
                return Result<void>::Failure("host.extension_unavailable", "Native borrowing requires an actual callback execution.");
            const TyeAbiResourceNativeHostV1 api{sizeof(api), TYE_ABI_RESOURCE_NATIVE_VERSION,
                TYE_ABI_RESOURCE_NATIVE_ID, TYE_ABI_RESOURCE_NATIVE_HASH, invocation->CallbackScope,
                TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context, &DeclareNativeLoad, &BorrowNativeLoad, &QueryNativeLoad, &ReleaseNativeLoad};
            std::memcpy(output, &api, std::min<std::size_t>(size, sizeof(api)));
            return Result<void>::Success();
        }
        const TyeAbiResourceLoadHostV1 api{sizeof(TyeAbiResourceLoadHostV1), TYE_ABI_RESOURCE_LOAD_VERSION,
            TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH, invocation->CallbackScope,
            TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context, &DeclareLoad, &DeclareLoadAccess, &ResolveLoad, &ReleaseLoad};
        std::memcpy(output, &api, std::min<std::size_t>(size, sizeof(api)));
        return Result<void>::Success();
    });
}
}

Result<ResourceLoadScope*> EnsureResourceLoadScope(ResourceLoadInvocation& invocation) {
    if (!invocation.Scope && invocation.ScopeOwner && invocation.CallbackScope == TYE_ABI_HOST_SCOPE_COMMAND_BIND) {
        auto created = CreateResourceLoadScope(invocation.TrustedResources, invocation.Owner,
            invocation.Command, invocation.CodeLifetime, invocation.ConfigurationAuthority);
        if (!created) return Result<ResourceLoadScope*>::Failure(created.GetError());
        *invocation.ScopeOwner = std::move(created).Value();
        invocation.Scope = invocation.ScopeOwner->get();
        if (invocation.Cancellation) invocation.Cancellation->Attach(*invocation.ScopeOwner);
    }
    if (!invocation.Scope || invocation.Scope->Command() != invocation.Command)
        return Result<ResourceLoadScope*>::Failure("host.extension_unavailable", "This Command has no authorized resource load scope.");
    return Result<ResourceLoadScope*>::Success(invocation.Scope);
}

void ResourceLoadCancellation::Attach(const std::shared_ptr<ResourceLoadScope>& scope) noexcept {
    bool requested;
    {
        auto lock = detail::LockResourceMutex(_mutex, resource_manager_test::ResourceMutex::LoadCancellation);
        _scope = scope;
        requested = _requested;
    }
    if (requested) scope->RequestCancellation();
}

void ResourceLoadCancellation::Request() noexcept {
    std::shared_ptr<ResourceLoadScope> scope;
    {
        auto lock = detail::LockResourceMutex(_mutex, resource_manager_test::ResourceMutex::LoadCancellation);
        _requested = true;
        scope = _scope.lock();
    }
    if (scope) scope->RequestCancellation();
}

TyeAbiHostExtensionQueryApi MakeResourceLoadExtensionQuery(ResourceLoadInvocation& invocation) noexcept {
    auto result = invocation.Fallback;
    result.Context = invocation.RequestsOpen() ? HostCallbackContext<ResourceLoadInvocation>::Context(invocation) : nullptr;
    result.QueryExtension = &QueryLoadExtension;
    return result;
}

namespace {
std::uint32_t TYE_ABI_CALL RegisterCodec(void* context,
    const TyeAbiResourceCodecRegistrationV1* registration, TyeAbiModuleError* error) {
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = HostCallbackContext<ResourceCodecRegistrationInvocation>::Resolve(context);
        if (!invocation || !registration ||
            !invocation->TrustedResources.Context)
            return Result<void>::Failure("resource.codec_registration_scope", "Registration requires the active module-load callback.");
        auto& bridge = *static_cast<ResourceHostBridge*>(invocation->TrustedResources.Context);
        ResourceHostCall call;
        abi::ModuleError bridgeError{};
        if (bridge.Owner != invocation->Owner.Owner || !call.Begin(bridge, false, &bridgeError))
            return Result<void>::Failure("resource.codec_owner_unavailable", "The trusted owner route is closed.");
        return call.Resources().RegisterModuleCodec(invocation->Owner, invocation->ModuleId, *registration);
    });
}
std::uint32_t TYE_ABI_CALL RegisterViewCodec(void* context,
    const TyeAbiResourceViewRegistrationV1* registration, TyeAbiModuleError* error) {
    return LoadCallback(error, [&]() -> Result<void> {
        auto* invocation = HostCallbackContext<ResourceCodecRegistrationInvocation>::Resolve(context);
        if (!invocation || !registration ||
            !invocation->TrustedResources.Context || registration->StructSize < sizeof(*registration) ||
            !registration->ContractCount || registration->ContractCount > TYE_ABI_RESOURCE_VIEW_MAX_CONTRACTS || !registration->Contracts ||
            std::any_of(std::begin(registration->Reserved), std::end(registration->Reserved), [](auto v) { return v != 0; }))
            return Result<void>::Failure("resource.view_registration_invalid", "View codec registration requires bounded contracts in module-load.");
        auto& bridge = *static_cast<ResourceHostBridge*>(invocation->TrustedResources.Context);
        ResourceHostCall call;
        abi::ModuleError bridgeError{};
        if (bridge.Owner != invocation->Owner.Owner || !call.Begin(bridge, false, &bridgeError))
            return Result<void>::Failure("resource.codec_owner_unavailable", "The trusted owner route is closed.");
        return call.Resources().RegisterModuleCodec(invocation->Owner, invocation->ModuleId, registration->Codec,
            {registration->Contracts, registration->ContractCount});
    });
}
std::uint32_t TYE_ABI_CALL QueryCodecRegistration(void* context, const TyeAbiHostExtensionRequest* request,
    void* output, std::uint32_t size, TyeAbiModuleError* error) {
    auto* invocation = HostCallbackContext<ResourceCodecRegistrationInvocation>::Resolve(context);
    const bool completeRequest = request && request->StructSize >= sizeof(*request);
    if (invocation && completeRequest && request->InterfaceId != TYE_ABI_RESOURCE_CODEC_PROVIDER_ID &&
        request->InterfaceId != TYE_ABI_RESOURCE_VIEW_PROVIDER_ID && invocation->Fallback.QueryExtension)
        return invocation->Fallback.QueryExtension(invocation->Fallback.Context, request, output, size, error);
    return LoadCallback(error, [&]() -> Result<void> {
        const bool view = completeRequest && request->InterfaceId == TYE_ABI_RESOURCE_VIEW_PROVIDER_ID;
        if (!invocation || invocation->ModuleId.empty() ||
            !completeRequest ||
            (!view && request->InterfaceId != TYE_ABI_RESOURCE_CODEC_PROVIDER_ID) ||
            request->ContractHash != (view ? TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH : TYE_ABI_RESOURCE_CODEC_PROVIDER_HASH) ||
            request->MinimumVersion == 0 || request->MinimumVersion > TYE_ABI_RESOURCE_CODEC_PROVIDER_VERSION ||
            request->MinimumStructSize < (view ? TYE_ABI_RESOURCE_VIEW_PROVIDER_PREFIX_SIZE : TYE_ABI_RESOURCE_CODEC_PROVIDER_PREFIX_SIZE) ||
            request->MinimumStructSize > (view ? sizeof(TyeAbiResourceViewProviderHostV1) : sizeof(TyeAbiResourceCodecProviderHostV1)) ||
            request->Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD || !output || size < request->MinimumStructSize ||
            std::any_of(std::begin(request->Reserved), std::end(request->Reserved), [](auto v) { return v != 0; }))
            return Result<void>::Failure("host.extension_query_rejected", "The codec registration extension request is incompatible.");
        if (view) {
            const TyeAbiResourceViewProviderHostV1 api{sizeof(api), TYE_ABI_RESOURCE_VIEW_VERSION,
                TYE_ABI_RESOURCE_VIEW_PROVIDER_ID, TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
                TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context, &RegisterViewCodec};
            std::memcpy(output, &api, std::min<std::size_t>(size, sizeof(api)));
            return Result<void>::Success();
        }
        const TyeAbiResourceCodecProviderHostV1 api{sizeof(api), TYE_ABI_RESOURCE_CODEC_PROVIDER_VERSION,
            TYE_ABI_RESOURCE_CODEC_PROVIDER_ID, TYE_ABI_RESOURCE_CODEC_PROVIDER_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
            TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context, &RegisterCodec};
        std::memcpy(output, &api, std::min<std::size_t>(size, sizeof(api)));
        return Result<void>::Success();
    });
}
}

TyeAbiHostExtensionQueryApi MakeResourceCodecRegistrationQuery(ResourceCodecRegistrationInvocation& invocation) noexcept {
    auto result = invocation.Fallback;
    result.Context = HostCallbackContext<ResourceCodecRegistrationInvocation>::Context(invocation);
    result.QueryExtension = &QueryCodecRegistration;
    return result;
}

Result<ResourceHostApiBinding> ResourceManager::CreateResourceHostApi(
    ModuleGenerationOwner owner) {
    if (!owner.IsValid()) {
        return Result<ResourceHostApiBinding>::Failure(
            "resource.invalid_owner",
            "A resource Host API requires a valid module generation owner.");
    }
    if (!_payloadLeaseProviderId)
        return Result<ResourceHostApiBinding>::Failure("resource.lease_provider_exhausted", "The Host Resource payload provider identity is exhausted.");
    try {
        return Result<ResourceHostApiBinding>::Success(
            MakeResourceHostApiBinding(
                *this, _hostProviderState, owner, {}));
    } catch (...) {
        return Result<ResourceHostApiBinding>::Failure(
            "resource.host_context_allocation_failed",
            "ResourceManager could not allocate a Host API context.");
    }
}

ResourceOwnerCleanupReport ResourceManager::ReleaseOwnerResources(
    ModuleGenerationOwner owner) noexcept {
    PumpRetainedReloadCleanup(_hostProviderState);
    ResourceOwnerCleanupReport report;
    ReleaseBindingsOwnedBy(owner, report);
    ReleaseOwnedBy(owner, report);
    std::array<std::shared_ptr<ModuleCodecState>, 256> retiredCodecs;
    std::size_t count = 0;
    {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        for (auto it = _moduleCodecs.begin(); it != _moduleCodecs.end();) {
            if ((*it)->Owner.Owner != owner) { ++it; continue; }
            retiredCodecs[count++] = std::move(*it);
            it = _moduleCodecs.erase(it);
        }
    }
    return report;
}

ResourceHostProviderBinding ResourceManager::BindProvider() noexcept {
    return ResourceHostProviderBinding{
        .ContextLifetime = _hostProviderState,
        .Create = [](void* context, ModuleGenerationOwner owner) {
            auto& state =
                *static_cast<detail::ResourceHostProviderState*>(context);
            ResourceProviderCall call;
            if (!call.Begin(state)) {
                return Result<ResourceHostApiBinding>::Failure(
                    "resource.host_provider_unavailable",
                    "The Resource Host provider is no longer active.");
            }
            return call.Resources().CreateResourceHostApi(owner);
        },
        .BeginReload = [](
                           void* context,
                           ModuleGenerationOwner previous,
                           ModuleGenerationOwner candidate) {
            auto& state =
                *static_cast<detail::ResourceHostProviderState*>(context);
            ResourceProviderCall call;
            if (!call.Begin(state)) {
                return Result<
                    std::shared_ptr<ResourceReloadHostTransaction>>::Failure(
                    "resource.host_provider_unavailable",
                    "The Resource Host provider is no longer active.");
            }
            return call.Resources().BeginReload(previous, candidate);
        },
        .CleanupOwner = [](
                            void* context,
                            ModuleGenerationOwner owner) noexcept {
            auto& state =
                *static_cast<detail::ResourceHostProviderState*>(context);
            ResourceProviderCall call;
            if (!call.Begin(state)) {
                auto lock = detail::LockResourceMutex(state.Mutex, resource_manager_test::ResourceMutex::Provider);
                if (state.Lifecycle ==
                    detail::ResourceHostProviderLifecycle::Retired) {
                    return ResourceOwnerCleanupReport{};
                }
                return ResourceOwnerCleanupReport{
                    .RemainingResources = 1,
                    .Blocker =
                        ResourceOwnerCleanupBlocker::ProviderUnavailable};
            }
            return call.Resources().ReleaseOwnerResources(owner);
        },
    };
}

Result<ResourceSlotHandle> ResourceManager::AllocateUntyped(
    TypeId type,
    ModuleGenerationOwner owner) {
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<ResourceSlotHandle>::Failure(admitted.GetError());
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    return AllocateUntypedLocked(type, owner);
}

Result<ResourceSlotHandle> ResourceManager::AllocateUntypedLocked(
    TypeId type,
    ModuleGenerationOwner owner) {
    if (type == 0 || !owner.IsValid()) {
        return Result<ResourceSlotHandle>::Failure(
            "resource.invalid_allocation",
            "A resource requires a stable type and owner generation.");
    }
    ResourceSlotHandle handle;
    try {
        auto layoutProof =
            std::allocate_shared<detail::ResourceLayoutProofState>(
                detail::ResourceMetadataAllocator<detail::ResourceLayoutProofState>(
                    _metadataMemory));
        handle = _resources.Emplace(Resource{
            type,
            owner,
            0,
            ResourceTransition::Unbound,
            std::nullopt,
            std::nullopt,
            nullptr,
            std::move(layoutProof),
        });
    } catch (const detail::ResourceMetadataBudgetExceeded&) {
        return Result<ResourceSlotHandle>::Failure(
            "resource.metadata_budget_exhausted",
            "Resource metadata exceeded the shared Resource budget before allocation.");
    } catch (...) {
        return Result<ResourceSlotHandle>::Failure(
            "resource.handle_allocation_failed",
            "ResourceManager could not allocate the Resource Handle and layout proof.");
    }
    auto* resource = _resources.Get(handle);
    if (resource == nullptr ||
        !RefreshLayoutProofLocked(type, handle, *resource)) {
        static_cast<void>(_resources.Erase(handle));
        return Result<ResourceSlotHandle>::Failure(
            "resource.layout_proof_initialization_failed",
            "ResourceManager could not initialize the Handle layout proof.");
    }
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Construct,
            KernelDiagnosticProducer(
                MakeTypeId("tye.resource.manager"), owner),
            "resource.allocated",
            "Core allocated a typed resource identity.",
            {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(owner))});
    });
    return Result<ResourceSlotHandle>::Success(handle);
}

Result<void> ResourceManager::DetachManagedSource(
    ResourceSlotHandle handle,
    const std::shared_ptr<detail::ManagedResourcePayload>& payload) {
    if (payload == nullptr || payload->Address.empty() ||
        payload->SourceKey.empty()) {
        return Result<void>::Failure(
            "resource.managed_source_metadata_missing",
            "The managed payload does not retain its source identity.");
    }
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Payload != payload) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The managed source cannot be detached from a stale Handle.");
    }
    if (payload->SourceDetached.load(std::memory_order_acquire)) {
        return Result<void>::Success();
    }
    if (resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly) {
        return Result<void>::Failure("resource.read_only",
            "A shared read-only instance cannot detach into a mutable instance.");
    }
    if (payload->ManagedAddressKey.empty()) {
        return Result<void>::Failure("resource.managed_source_metadata_missing",
            "A source-following payload must retain its managed identity.");
    }
    const auto indexed = _managedByAddress.find(payload->ManagedAddressKey);
    if (indexed == _managedByAddress.end() || indexed->second != handle) {
        _membershipGenerationInvariantBroken = true;
        return Result<void>::Failure(
            "resource.managed_source_index_invariant_broken",
            "The managed source address index is inconsistent.");
    }
    if (!BumpManagedMembershipGeneration(payload->SourceKey)) {
        return Result<void>::Failure(
            "resource.membership_generation_invariant_broken",
            "The managed source generation table is inconsistent.");
    }
    _managedByAddress.erase(indexed);
    payload->Origin = ResourceInstanceOrigin::DetachedRuntimeCopy;
    payload->SourceDetached.store(true, std::memory_order_release);
    return Result<void>::Success();
}

Result<void> ResourceManager::ReleaseSlot(ResourceSlotHandle handle, bool allowAlreadyRetired,
    ModuleGenerationOwner expectedOwner) {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    // Only the scoped retirement owner uses this idempotent observation.
    // Source/subresource deletion can have extracted the exact generation
    // already; the caller still waits for its version marker before reusing
    // the key. Other release failures and public duplicate releases stay errors.
    if (allowAlreadyRetired && _resources.Get(handle) == nullptr)
        return Result<void>::Success();
    const auto* record = _resources.Get(handle);
    if (record && expectedOwner.IsValid() && record->Owner != expectedOwner)
        return Result<void>::Failure("resource.owner_generation_mismatch",
            "The resource changed owner before its owning generation could release it.");
    ModuleGenerationOwner owner;
    std::optional<Resource> retired;
    auto released = ReleaseSlotLocked(handle, owner, retired);
    if (!released) return released;
    lock.unlock();
    FinishReleasedResource(owner, std::move(retired));
    return Result<void>::Success();
}

Result<void> ResourceManager::ReleaseSlotLocked(
    ResourceSlotHandle handle,
    ModuleGenerationOwner& owner,
    std::optional<Resource>& retired) {
    NotifyRegistryForTest(
        resource_manager_test::RegistryPhase::ReleaseLocked);
    const auto* record = _resources.Get(handle);
    if (record == nullptr) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "Cannot release a stale resource Handle.");
    }
    if (record->ReloadReservation != nullptr) {
        return Result<void>::Failure(
            "resource.reload_publication_locked",
            "A preflighted reload transaction reserved this resource.");
    }
    owner = record->Owner;
    const auto layoutProof = record->LayoutProof;
    const auto layoutRevision =
        layoutProof == nullptr
            ? 0
            : layoutProof->Revision.load(std::memory_order_acquire);
    if (layoutProof != nullptr && !layoutProof->TryBeginInvalidation()) {
        return Result<void>::Failure(
            "resource.layout_publication_busy",
            "A Scheduler publication is claiming this Resource layout.");
    }
    if (record->Payload != nullptr) {
        const bool followsSource = !record->Payload->SourceDetached.load(std::memory_order_acquire);
        if (followsSource && (record->Payload->SourceKey.empty() ||
            record->Payload->ManagedAddressKey.empty() ||
            !BumpManagedMembershipGeneration(record->Payload->SourceKey))) {
            if (layoutProof != nullptr) {
                layoutProof->FinishInvalidation(layoutRevision);
            }
            return Result<void>::Failure(
                "resource.membership_generation_invariant_broken",
                "The managed source generation table is inconsistent.");
        }
        const auto indexed = _managedByAddress.find(record->Payload->ManagedAddressKey);
        if (indexed != _managedByAddress.end() && indexed->second == handle)
            _managedByAddress.erase(indexed);
    }
    retired = _resources.Extract(handle);
    if (!retired.has_value()) {
        if (layoutProof != nullptr) {
            layoutProof->FinishInvalidation(layoutRevision);
        }
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The resource Handle changed before physical release.");
    }
    if (layoutProof != nullptr) layoutProof->FinishInvalidation(0);
    return Result<void>::Success();
}

void ResourceManager::FinishReleasedResource(
    ModuleGenerationOwner owner,
    std::optional<Resource> retired) noexcept {
    retired.reset();
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Destroy,
            KernelDiagnosticProducer(
                MakeTypeId("tye.resource.manager"), owner),
            "resource.released",
            "Core released a typed resource identity.",
            owner.IsValid()
                ? std::vector<DiagnosticSubject>{HostVerifiedDiagnosticSubject(
                      abi::MakeModuleSubject(owner))}
                : std::vector<DiagnosticSubject>{});
    });
}

bool resource_manager_test::ObserveResourceRetirement(ResourceManager& resources,
    ResourceSlotHandle handle, std::shared_ptr<void> observer) noexcept {
    struct Lifetime {
        std::shared_ptr<detail::ResourceLayoutProofState> Proof;
        std::shared_ptr<void> Observer;
    };
    try {
        auto lock = ::tye::detail::LockResourceMutex(resources._resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        auto* resource = resources._resources.Get(handle);
        if (!resource || !resource->LayoutProof) return false;
        auto lifetime = std::make_shared<Lifetime>();
        lifetime->Proof = resource->LayoutProof;
        lifetime->Observer = std::move(observer);
        resource->LayoutProof = {lifetime, lifetime->Proof.get()};
        return true;
    } catch (...) { return false; }
}

bool ResourceManager::IsActiveUntyped(
    TypeId type,
    ResourceSlotHandle handle) const noexcept {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    return resource != nullptr && resource->Type == type;
}

Result<Revision> ResourceManager::GetRevisionUntyped(
    TypeId type,
    ResourceSlotHandle handle) const {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<Revision>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    return Result<Revision>::Success(
        resource->Payload == nullptr
            ? resource->ContentRevision
            : resource->Payload->ContentRevision.load(std::memory_order_acquire));
}

Result<ModuleGenerationOwner> ResourceManager::GetOwnerUntyped(
    TypeId type,
    ResourceSlotHandle handle) const {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<ModuleGenerationOwner>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    return Result<ModuleGenerationOwner>::Success(resource->Owner);
}

Result<std::optional<ResourceBinding>> ResourceManager::ReadBindingUntyped(
    TypeId type,
    ResourceSlotHandle handle) const {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<std::optional<ResourceBinding>>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    return Result<std::optional<ResourceBinding>>::Success(
        resource->ActiveBinding);
}

Result<ResourceLayoutIdentity> ResourceManager::CaptureLayoutLocked(
    TypeId type,
    ResourceSlotHandle handle) const {
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<ResourceLayoutIdentity>::Failure(
            "resource.invalid_handle",
            "The resource layout proof references a stale Handle or a different stable type.");
    }

    const DataCatalogEntry* catalog = nullptr;
    if (const auto runtime = _runtimeTypeByStableType.find(type);
        runtime != _runtimeTypeByStableType.end()) {
        const auto found = _dataByRuntimeType.find(runtime->second);
        if (found != _dataByRuntimeType.end() && found->second != nullptr) {
            catalog = found->second.get();
        }
    }
    const detail::ResourceCodec* interface =
        resource->Payload == nullptr
            ? (catalog == nullptr ? nullptr : catalog->Interface)
            : resource->Payload->Value.Interface();

    ResourceLayoutIdentity identity;
    identity.StableType = type;
    identity.Handle = handle;
    if (catalog != nullptr) {
        identity.RuntimeType = catalog->RuntimeType;
        identity.SchemaLayoutHash = catalog->SchemaLayoutHash;
        identity.ObjectSize = catalog->Size;
        identity.ObjectAlignment = catalog->Alignment;
        identity.SerializationFormatVersion =
            catalog->Serialization.FormatVersion;
        identity.SerializationContractHash =
            catalog->Serialization.ContractHash;
        identity.RuntimeLayoutHash =
            catalog->Serialization.RuntimeLayoutHash;
        identity.Portability = catalog->Serialization.Portability;
    }
    if (resource->Payload != nullptr) {
        identity.RuntimeType = resource->Payload->Value.RuntimeType();
    }
    if (interface != nullptr) {
        const auto schema = interface->Schema();
        identity.InterfaceType = interface->Type();
        identity.SchemaVersion = schema.Version;
        identity.InterfaceLayoutHash = schema.LayoutHash;
        identity.ObjectSize = interface->Size();
        identity.ObjectAlignment = interface->Alignment();
        identity.SerializationFormatVersion =
            schema.Serialization.FormatVersion;
        identity.SerializationContractHash =
            schema.Serialization.ContractHash;
        identity.RuntimeLayoutHash =
            schema.Serialization.RuntimeLayoutHash;
        identity.Portability = schema.Serialization.Portability;
    }
    return Result<ResourceLayoutIdentity>::Success(identity);
}

Result<ResourceLayoutIdentity> ResourceManager::CaptureLayoutUntyped(
    TypeId type,
    ResourceSlotHandle handle) const {
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<ResourceLayoutIdentity>::Failure(admitted.GetError());
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    return CaptureLayoutLocked(type, handle);
}

Result<ResourceLayoutProofSnapshot>
ResourceManager::CaptureLayoutProofUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    const std::shared_ptr<const ResourceConfigurationAuthority>& authority) const {
    auto admitted = BeginConfigurationOperation(authority);
    if (!admitted) return Result<ResourceLayoutProofSnapshot>::Failure(admitted.GetError());
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type ||
        resource->LayoutProof == nullptr) {
        return Result<ResourceLayoutProofSnapshot>::Failure(
            "resource.layout_proof_unavailable",
            "The resource layout proof references a stale Handle or missing proof state.");
    }
    auto identity = CaptureLayoutLocked(type, handle);
    if (!identity) {
        return Result<ResourceLayoutProofSnapshot>::Failure(identity.GetError());
    }
    const auto revision = MakeResourceLayoutRevision(identity.Value());
    if (resource->LayoutProof->Revision.load(std::memory_order_acquire) !=
        revision) {
        return Result<ResourceLayoutProofSnapshot>::Failure(
            "resource.layout_proof_stale",
            "The Resource Handle layout proof does not match its current schema identity.");
    }
    return Result<ResourceLayoutProofSnapshot>::Success(
        ResourceLayoutProofSnapshot{
            std::move(identity).Value(), resource->LayoutProof});
}

bool ResourceManager::RefreshLayoutProofLocked(
    TypeId type,
    ResourceSlotHandle handle,
    Resource& resource) noexcept {
    if (resource.Type != type || resource.LayoutProof == nullptr) {
        return false;
    }
    try {
        auto identity = CaptureLayoutLocked(type, handle);
        if (!identity) {
            resource.LayoutProof->Revision.store(0, std::memory_order_release);
            return false;
        }
        resource.LayoutProof->Revision.store(
            MakeResourceLayoutRevision(identity.Value()),
            std::memory_order_release);
        return true;
    } catch (...) {
        resource.LayoutProof->Revision.store(0, std::memory_order_release);
        return false;
    }
}

bool ResourceManager::ValidateLayoutUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    std::uint64_t revision) const noexcept {
    if (revision == 0) return false;
    try {
        auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
        auto current = CaptureLayoutLocked(type, handle);
        return current &&
               MakeResourceLayoutRevision(current.Value()) == revision;
    } catch (...) {
        return false;
    }
}

Result<void> ResourceManager::PrepareBindingRecord(
    Resource& resource,
    ResourceBinding candidate) {
    if (candidate.Token == 0 || !candidate.Owner.IsValid()) {
        return Result<void>::Failure(
            "resource.invalid_binding",
            "A candidate binding requires a token and owner generation.");
    }
    if (resource.Transition == ResourceTransition::Updating) {
        return Result<void>::Failure(
            "resource.update_in_progress",
            "Only one candidate binding may be prepared at a time.");
    }
    resource.CandidateBinding = candidate;
    resource.Transition = ResourceTransition::Updating;
    return Result<void>::Success();
}

Result<void> ResourceManager::CommitBindingRecord(Resource& resource) {
    if (resource.Transition != ResourceTransition::Updating ||
        !resource.CandidateBinding) {
        return Result<void>::Failure(
            "resource.no_candidate",
            "No candidate resource binding is ready to publish.");
    }
    resource.ActiveBinding = resource.CandidateBinding;
    resource.CandidateBinding.reset();
    ++resource.ContentRevision;
    resource.Transition = ResourceTransition::Ready;
    return Result<void>::Success();
}

void ResourceManager::RollbackBindingRecord(Resource& resource) noexcept {
    resource.CandidateBinding.reset();
    resource.Transition = resource.ActiveBinding
                              ? ResourceTransition::Ready
                              : ResourceTransition::Unbound;
}

Result<void> ResourceManager::PrepareBindingUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    ResourceBinding candidate,
    ModuleGenerationOwner requester) {
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<void>::Failure(admitted.GetError());
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    if (resource->LoadPolicy == detail::ResourceLoadPolicy::SharedReadOnly)
        return Result<void>::Failure("resource.read_only", "A shared read-only resource cannot stage a mutable binding.");
    if (resource->Owner != requester || candidate.Owner != requester) {
        return Result<void>::Failure(
            "resource.owner_generation_mismatch",
            "Only the current owning generation may stage a normal binding.");
    }
    if (resource->ReloadReservation != nullptr) {
        return Result<void>::Failure(
            "resource.reload_publication_locked",
            "A preflighted reload transaction reserved this resource.");
    }
    return PrepareBindingRecord(*resource, candidate);
}

Result<void> ResourceManager::CommitBindingUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    ModuleGenerationOwner requester) {
    auto admitted = BeginConfigurationOperation();
    if (!admitted) return Result<void>::Failure(admitted.GetError());
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    if (resource->Owner != requester) {
        return Result<void>::Failure(
            "resource.owner_generation_mismatch",
            "Only the current owning generation may publish its normal binding.");
    }
    if (resource->ReloadReservation != nullptr) {
        return Result<void>::Failure(
            "resource.reload_publication_locked",
            "A preflighted reload transaction reserved this resource.");
    }
    if (resource->CandidateBinding &&
        resource->CandidateBinding->Owner != requester) {
        return Result<void>::Failure(
            "resource.binding_owner_mismatch",
            "The staged binding belongs to a different generation.");
    }
    return CommitBindingRecord(*resource);
}

Result<void> ResourceManager::RollbackBindingUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    ModuleGenerationOwner requester) {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "The resource Handle is stale, inactive, or has the wrong type.");
    }
    if (resource->Owner != requester) {
        return Result<void>::Failure(
            "resource.owner_generation_mismatch",
            "Only the current owning generation may roll back its normal binding.");
    }
    if (resource->ReloadReservation != nullptr) {
        return Result<void>::Failure(
            "resource.reload_publication_locked",
            "A preflighted reload transaction reserved this resource.");
    }
    RollbackBindingRecord(*resource);
    return Result<void>::Success();
}

Result<void> ResourceManager::ReleaseUntyped(
    TypeId type,
    ResourceSlotHandle handle,
    ModuleGenerationOwner requester) {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto* resource = _resources.Get(handle);
    if (resource == nullptr || resource->Type != type) {
        return Result<void>::Failure(
            "resource.invalid_handle",
            "Cannot release a stale resource Handle or a different type.");
    }
    if (resource->ScopedAcquisition) return Result<void>::Failure("resource.acquisition_required",
        "A scoped resource must be released through its own acquisition token.");
    if (resource->Owner != requester) {
        return Result<void>::Failure(
            "resource.owner_generation_mismatch",
            "Only the owning module code generation may release a resource identity.");
    }
    ModuleGenerationOwner owner;
    std::optional<Resource> retired;
    auto released = ReleaseSlotLocked(handle, owner, retired);
    if (!released) return released;
    lock.unlock();
    FinishReleasedResource(owner, std::move(retired));
    return Result<void>::Success();
}

void ResourceManager::ReleaseOwnedBy(
    ModuleGenerationOwner owner,
    ResourceOwnerCleanupReport& report) noexcept {
    const auto noteBlocker = [&](
                                 ResourceSlotHandle handle,
                                 ResourceOwnerCleanupBlocker blocker) noexcept {
        if (report.Blocker == ResourceOwnerCleanupBlocker::None) {
            report.Blocker = blocker;
            report.FirstBlockedResource = handle;
        }
    };
    std::uint64_t cursor = 0;
    for (;;) {
        std::array<ResourceSlotHandle, 64> batch{};
        std::size_t count = 0;
        {
            auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
            _resources.ForEach(
                [&](ResourceSlotHandle handle, const Resource& record) {
                    if (count == batch.size() || handle.Index < cursor ||
                        record.Owner != owner) {
                        return;
                    }
                    batch[count++] = handle;
                });
        }
        if (count == 0) break;
        cursor = static_cast<std::uint64_t>(batch[count - 1].Index) + 1u;
        for (std::size_t index = 0; index < count; ++index) {
            try {
                auto released = ReleaseSlot(batch[index], false, owner);
                if (released) {
                    ++report.ReleasedResources;
                    continue;
                }
                const auto& code = released.GetError().Code();
                if (code == "resource.reload_publication_locked") {
                    noteBlocker(
                        batch[index],
                        ResourceOwnerCleanupBlocker::ReloadReservation);
                } else if (code == "resource.layout_publication_busy") {
                    noteBlocker(
                        batch[index],
                        ResourceOwnerCleanupBlocker::LayoutPublication);
                } else if (
                    code == "resource.membership_generation_invariant_broken" ||
                    code == "resource.managed_source_index_invariant_broken") {
                    noteBlocker(
                        batch[index],
                        ResourceOwnerCleanupBlocker::MembershipInvariant);
                } else if (code != "resource.invalid_handle" && code != "resource.owner_generation_mismatch") {
                    noteBlocker(
                        batch[index],
                        ResourceOwnerCleanupBlocker::RegistryInvariant);
                }
            } catch (...) {
                noteBlocker(
                    batch[index], ResourceOwnerCleanupBlocker::Exception);
            }
        }
        if (cursor > std::numeric_limits<std::uint32_t>::max()) break;
    }

    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    _resources.ForEach(
        [&](ResourceSlotHandle handle, const Resource& record) {
            if (record.Owner != owner) return;
            ++report.RemainingResources;
            if (record.ReloadReservation != nullptr) {
                noteBlocker(
                    handle, ResourceOwnerCleanupBlocker::ReloadReservation);
            } else if (record.LayoutProof != nullptr &&
                       record.LayoutProof->Claims.load(
                           std::memory_order_acquire) != 0) {
                noteBlocker(
                    handle, ResourceOwnerCleanupBlocker::LayoutPublication);
            } else {
                noteBlocker(
                    handle, ResourceOwnerCleanupBlocker::RegistryInvariant);
            }
        });
}

void ResourceManager::ReleaseBindingsOwnedBy(
    ModuleGenerationOwner owner,
    ResourceOwnerCleanupReport& report) noexcept {
    const auto noteBlocker = [&](
                                 ResourceSlotHandle handle,
                                 ResourceOwnerCleanupBlocker blocker) noexcept {
        if (report.Blocker == ResourceOwnerCleanupBlocker::None) {
            report.Blocker = blocker;
            report.FirstBlockedResource = handle;
        }
    };
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    _resources.ForEach(
        [&](ResourceSlotHandle handle, Resource& record) {
            const bool candidateOwned =
                record.CandidateBinding &&
                record.CandidateBinding->Owner == owner;
            const bool activeOwned =
                record.ActiveBinding && record.ActiveBinding->Owner == owner;
            if (!candidateOwned && !activeOwned) return;
            if (record.ReloadReservation != nullptr) {
                report.RemainingBindings +=
                    static_cast<std::size_t>(candidateOwned) +
                    static_cast<std::size_t>(activeOwned);
                noteBlocker(
                    handle, ResourceOwnerCleanupBlocker::ReloadReservation);
                return;
            }
            if (candidateOwned) {
                record.CandidateBinding.reset();
                ++report.ReleasedBindings;
            }
            if (activeOwned) {
                record.ActiveBinding.reset();
                ++record.ContentRevision;
                ++report.ReleasedBindings;
            }
            record.Transition = record.ActiveBinding
                                    ? ResourceTransition::Ready
                                    : ResourceTransition::Unbound;
        });
}

std::size_t ResourceManager::CountActive() const noexcept {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    std::size_t count = 0;
    _resources.ForEach(
        [&](ResourceSlotHandle, const Resource&) { ++count; });
    return count;
}

std::size_t ResourceManager::CountOwnedBy(
    ModuleGenerationOwner owner) const noexcept {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    std::size_t count = 0;
    _resources.ForEach(
        [&](ResourceSlotHandle, const Resource& resource) {
            if (resource.Owner == owner) {
                ++count;
            }
        });
    return count;
}

std::uint64_t ResourceManager::ManagedMembershipGeneration(
    std::string_view source) const noexcept {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    const auto found = std::find_if(
        _managedMembershipGenerations.begin(),
        _managedMembershipGenerations.end(),
        [&](const auto& entry) { return entry.first == source; });
    return found == _managedMembershipGenerations.end() ? 0 : found->second;
}

Result<std::uint64_t> ResourceManager::RequireManagedMembershipGeneration(
    std::string_view source) const {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_membershipGenerationInvariantBroken) {
        return Result<std::uint64_t>::Failure(
            "resource.membership_generation_invariant_broken",
            "The managed source generation table is inconsistent.");
    }
    const auto found = std::find_if(
        _managedMembershipGenerations.begin(),
        _managedMembershipGenerations.end(),
        [&](const auto& entry) { return entry.first == source; });
    if (found == _managedMembershipGenerations.end()) {
        const auto hasManagedMember = std::any_of(
            _managedByAddress.begin(),
            _managedByAddress.end(),
            [&](const auto& entry) {
                const auto separator = entry.first.rfind('\n');
                return separator != std::string::npos &&
                       separator == source.size() &&
                       entry.first.compare(0, separator, source) == 0;
            });
        if (hasManagedMember) {
            return Result<std::uint64_t>::Failure(
                "resource.membership_generation_invariant_broken",
                "The managed source generation node is missing for an active Handle.");
        }
        return Result<std::uint64_t>::Failure(
            "resource.membership_generation_invariant_broken",
            "The managed source generation node is missing.");
    }
    return Result<std::uint64_t>::Success(found->second);
}

Result<void> ResourceManager::EnsureManagedMembershipGeneration(
    std::string_view source) {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_membershipGenerationInvariantBroken) {
        return Result<void>::Failure(
            "resource.membership_generation_invariant_broken",
            "The managed source generation table is inconsistent.");
    }
    const auto existing = std::find_if(
        _managedMembershipGenerations.begin(),
        _managedMembershipGenerations.end(),
        [&](const auto& entry) { return entry.first == source; });
    if (existing != _managedMembershipGenerations.end()) {
        return Result<void>::Success();
    }
    const auto hasManagedMember = std::any_of(
        _managedByAddress.begin(),
        _managedByAddress.end(),
        [&](const auto& entry) {
            const auto separator = entry.first.rfind('\n');
            return separator != std::string::npos &&
                   separator == source.size() &&
                   entry.first.compare(0, separator, source) == 0;
        });
    if (hasManagedMember) {
        _membershipGenerationInvariantBroken = true;
        return Result<void>::Failure(
            "resource.membership_generation_invariant_broken",
            "The managed source generation node is missing for an active Handle.");
    }
    try {
        _managedMembershipGenerations.emplace(std::string(source), 0);
    } catch (...) {
        return Result<void>::Failure(
            "resource.membership_generation_allocation_failed",
            "ResourceManager could not retain the managed source generation.");
    }
    return Result<void>::Success();
}

bool ResourceManager::BumpManagedMembershipGeneration(
    std::string_view source) noexcept {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    if (_membershipGenerationInvariantBroken) {
        return false;
    }
    const auto found = std::find_if(
        _managedMembershipGenerations.begin(),
        _managedMembershipGenerations.end(),
        [&](const auto& entry) { return entry.first == source; });
    if (found == _managedMembershipGenerations.end() ||
        found->second == std::numeric_limits<std::uint64_t>::max()) {
        _membershipGenerationInvariantBroken = true;
        return false;
    }
    ++found->second;
    return true;
}

bool ResourceManager::ManagedMembershipGenerationHealthy() const noexcept {
    auto lock = ::tye::detail::LockResourceMutex(_resourceMutex, ::tye::resource_manager_test::ResourceMutex::Registry);
    return !_membershipGenerationInvariantBroken;
}

}  // namespace tye
