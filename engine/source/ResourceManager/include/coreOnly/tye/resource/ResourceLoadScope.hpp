#ifndef TYE_CORE_RESOURCE_LOAD_SCOPE_HPP
#define TYE_CORE_RESOURCE_LOAD_SCOPE_HPP

#include <memory>
#include <chrono>
#include <span>
#include <functional>
#include <mutex>
#include <common/include/coreOnly/tye/common/HostBorrowIdentity.hpp>
#include <common/include/coreOnly/tye/common/HostAdmissionGuard.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceLoadCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceNativeCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <Scheduler/include/Interface/tye/system/CommandAccess.hpp>

namespace tye {
class ResourceConfigurationAuthority;
class ResourceManager;
class AccessRegistry;
class ResourceLoadScope;
namespace detail { struct ManagedResourcePayload; struct ResourceHostProviderState; struct ResourceLayoutProofState; class ResourceMetadataMemory; }
class ResourceAccessInvocation;
class ResourceAccessReservation {
public:
    virtual ~ResourceAccessReservation() = default;
    virtual void ReleasePhysical() noexcept = 0;
};

// Internal immutable provenance, not a runtime borrow or a native-byte grant.
// Only ResourceManager fills it, retaining the original payload and access proof.
class ResourceAccessProof final {
public:
    const CommandAccessDeclaration& Access() const noexcept { return _access; }
    ModuleGenerationOwner ConsumerOwner() const noexcept { return _consumer; }
    std::uint64_t PayloadRevision() const noexcept { return _revision; }
    TyeResourceViewKeyV1 View() const noexcept { return _view; }
    bool HasNativeDeclaration() const noexcept { return _nativeType != nullptr; }
    // Version/layout/preparation evidence only, not invocation or module admission.
    bool IsCurrent() const noexcept;
    bool PublicationReady() const noexcept;
    HostAdmissionRoute NewUseAdmissionRoute() const noexcept;
    CommandAccessMode NativeDeclarationMode() const noexcept { return _nativeMode; }
    // Declaration permission only; runtime authority and physical borrow are separate.
    bool AllowsNative(CommandAccessMode mode) const noexcept {
        return HasNativeDeclaration() && AllowsSource(mode) &&
            (mode == CommandAccessMode::Read || (mode == CommandAccessMode::Write &&
                _nativeMode == CommandAccessMode::Write));
    }
    bool AllowsView(CommandAccessMode mode) const noexcept {
        return _view.ViewId != 0 && AllowsSource(mode) && mode == CommandAccessMode::Read;
    }
    bool SameVersion(const ResourceAccessProof& other) const noexcept {
        return _payload && _payload == other._payload && _revision == other._revision &&
            _access.Key == other._access.Key && _access.Layout.Revision == other._access.Layout.Revision;
    }
    static Result<std::shared_ptr<ResourceAccessInvocation>> AdmitAccess(
        std::shared_ptr<const ResourceAccessProof>, const abi::ExecutionContextIdentity&, CommandAccessMode, bool stableView = false);
private:
    friend class ResourceManager;
    friend class AccessRegistry;
    friend class ResourceLoadScopeImpl;
    bool AllowsSource(CommandAccessMode mode) const noexcept {
        return (mode == CommandAccessMode::Read &&
            (_access.Mode == CommandAccessMode::Read || _access.Mode == CommandAccessMode::Write)) ||
            (mode == CommandAccessMode::Write && _access.Mode == CommandAccessMode::Write);
    }
    CommandAccessDeclaration _access;
    std::shared_ptr<detail::ManagedResourcePayload> _payload;
    std::shared_ptr<detail::ResourceHostProviderState> _provider;
    std::shared_ptr<detail::ResourceLayoutProofState> _layout;
    std::shared_ptr<detail::ResourceMetadataMemory> _memory;
    ModuleGenerationOwner _consumer;
    ModuleGenerationOwner _providerOwner;
    std::uintptr_t _address = 0;
    std::uint64_t _extent = 0, _alignment = 0;
    std::uint64_t _revision = 0;
    const void* _nativeType = nullptr;
    CommandAccessMode _nativeMode = CommandAccessMode::Read;
    TyeResourceViewKeyV1 _view{};
    // Original preparation owner, not an alternate token registry. The scope
    // owns no proofs or grants, so this reference cannot form an owner cycle.
    std::shared_ptr<ResourceLoadScope> _sourceScope;
    TyeAbiOpaqueHandle _acquisition{};
    std::uint64_t _bindingSource = 0;
    // Only Host mode-free capture sets this before exporting the immutable
    // source. Explicit-mode captures and LEASE retain their original ceiling.
    bool _refreshSourceMode = false;
};

// One admitted Command's route into the ORIGINAL Manager lease registry.
// This owns no resource copy, conflict counter, or alternate token namespace.
class ResourceAccessInvocation {
public:
    virtual ~ResourceAccessInvocation() = default;
    virtual Result<abi::ResourcePayloadView> Borrow(CommandAccessMode) = 0;
    virtual Result<abi::ResourcePayloadView> QueryNative(abi::ResourceLeaseToken) = 0;
    virtual Result<abi::ResourcePayloadView> QueryTaskNative(abi::ResourceLeaseToken, const HostBorrowIdentity&) = 0;
    virtual Result<void> Release(abi::ResourceLeaseToken) = 0;
    virtual Result<TyeAbiResourceViewV1> BorrowView() = 0;
    virtual Result<TyeAbiResourceViewV1> QueryView(abi::ResourceLeaseToken) = 0;
    virtual Result<std::shared_ptr<ResourceAccessReservation>> Reserve(CommandAccessMode, const HostBorrowIdentity&) = 0;
    virtual Result<abi::ResourcePayloadView> BorrowTask(const std::shared_ptr<ResourceAccessReservation>&,
        const HostBorrowIdentity&, CommandAccessMode) = 0;
    virtual Result<TyeAbiResourceViewV1> BorrowTaskView(const std::shared_ptr<ResourceAccessReservation>&, const HostBorrowIdentity&) = 0;
    virtual Result<TyeAbiResourceViewV1> QueryTaskView(abi::ResourceLeaseToken, const HostBorrowIdentity&) = 0;
    virtual Result<void> ReleaseTask(abi::ResourceLeaseToken, const HostBorrowIdentity&) = 0;
};

// Host construction policy, not a C ABI or resource identity limit. One
// absolute deadline is shared by all requirements of a candidate Bind scope.
struct ResourceLoadPreparationPolicy final {
    std::chrono::milliseconds Budget{30'000};
};

// Host-owned candidate/graph holding. The C extension only exposes callback
// operations against this owner; no shared_ptr or virtual interface crosses it.
class ResourceLoadScope : public std::enable_shared_from_this<ResourceLoadScope> {
public:
    virtual ~ResourceLoadScope() = default;
    virtual Result<TyeAbiOpaqueHandle> Declare(const TyeAbiResourceLoadRequestV1&) = 0;
    virtual Result<void> DeclareAccess(TyeAbiOpaqueHandle, CommandAccessMode) = 0;
    virtual Result<void> Prepare() = 0;
    // Prepare only this acquisition, preserving the open declaration scope.
    virtual Result<void> PrepareAcquisition(TyeAbiOpaqueHandle) = 0;
    virtual Result<void> RetainInheritedSelection(TyeAbiOpaqueHandle, bool stableView) = 0;
    virtual void ReleaseInheritedSelection(TyeAbiOpaqueHandle) noexcept = 0;
    virtual bool SourceLive(TyeAbiOpaqueHandle, bool requireFinalPreparation) const noexcept = 0;
    [[nodiscard]] virtual std::span<const CommandAccessDeclaration> Accesses() const noexcept = 0;
    virtual Result<TyeAbiResourceLoadResultV1> Resolve(TyeAbiOpaqueHandle) = 0;
    virtual Result<void> Release(TyeAbiOpaqueHandle) = 0;
    // Host preparation only: LOAD validates this scope's acquisition; LEASE
    // validates a Binding token, never a runtime Lease, from the same Command.
    virtual Result<std::shared_ptr<const ResourceAccessProof>> CaptureAcquisitionProof(
        TyeAbiOpaqueHandle, CommandAccessMode) = 0;
    virtual Result<std::shared_ptr<const ResourceAccessProof>> CaptureAcquisitionProof(TyeAbiOpaqueHandle) = 0;
    virtual Result<std::shared_ptr<const ResourceAccessProof>> CaptureBindingProof(
        std::uint64_t provider, abi::ResourceLeaseToken, std::uint64_t layoutRevision,
        CommandAccessMode) = 0;
    virtual Result<std::shared_ptr<const ResourceAccessProof>> CaptureBindingProof(
        std::uint64_t provider, abi::ResourceLeaseToken) = 0;
    // Host-only transaction callback; never invokes module code. Original scope
    // owns the Binding, while its caller commits the existing Command grant set.
    virtual Result<TyeAccessGrant> DeclareCompleteBinding(const TyeResourceBindingRequestV1&,
        const std::function<Result<TyeAccessGrant>(std::shared_ptr<const ResourceAccessProof>)>&) = 0;
    virtual bool BindingSourceLive(std::uint64_t, bool requireFinalPreparation) const noexcept = 0;
    virtual Result<void> DeclareNative(const TyeAbiResourceNativeRequestV1&) = 0;
    virtual Result<abi::ResourcePayloadView> BorrowNative(TyeAbiOpaqueHandle, const abi::ExecutionContextIdentity&) = 0;
    virtual Result<abi::ResourcePayloadView> QueryNative(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&) = 0;
    virtual Result<void> ReleaseNative(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&) = 0;
    virtual Result<void> DeclareView(const TyeAbiResourceViewRequestV1&) = 0;
    virtual Result<TyeAbiResourceViewV1> BorrowView(TyeAbiOpaqueHandle, const abi::ExecutionContextIdentity&) = 0;
    virtual Result<TyeAbiResourceViewV1> QueryView(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&) = 0;
    virtual Result<void> ReleaseView(abi::ResourceLeaseToken, const abi::ExecutionContextIdentity&) = 0;
    virtual void EndExecution(const abi::ExecutionContextIdentity&) noexcept = 0;
    // Revoke preparation and signal original requests without running payload
    // cleanup or waiting for author code. Physical cleanup remains Cancel's job.
    virtual void RequestCancellation() noexcept = 0;
    virtual void Cancel() noexcept = 0;
    [[nodiscard]] virtual LogicalCommandId Command() const noexcept = 0;
};

// One invocation's cancellation connection to its lazily created scope. This
// retains no resource authority and never accesses the callback's ScopeOwner.
class ResourceLoadCancellation final {
public:
    void Attach(const std::shared_ptr<ResourceLoadScope>&) noexcept;
    void Request() noexcept;
private:
    std::mutex _mutex;
    std::weak_ptr<ResourceLoadScope> _scope;
    bool _requested = false;
};

// source is the original trusted Host resource route, never a module-supplied
// table. The bridge validates actualOwner against the route's bound generation.
Result<std::shared_ptr<ResourceLoadScope>> CreateResourceLoadScope(
    const abi::ResourceHostApi& source, ModuleGenerationOwner actualOwner,
    LogicalCommandId command, std::shared_ptr<const void> codeLifetime,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration = {});

struct ResourceLoadInvocation final {
    ResourceLoadScope* Scope = nullptr;
    std::uint32_t CallbackScope = 0;
    TyeAbiHostExtensionQueryApi Fallback{};
    std::shared_ptr<ResourceLoadScope>* ScopeOwner = nullptr;
    abi::ResourceHostApi TrustedResources{};
    ModuleGenerationOwner Owner;
    LogicalCommandId Command;
    std::shared_ptr<const void> CodeLifetime;
    abi::ExecutionContextIdentity Execution;
    std::shared_ptr<const ResourceConfigurationAuthority> ConfigurationAuthority;
    ResourceLoadCancellation* Cancellation = nullptr;
    // Borrowed from the actual command callback owner, never retained. Other
    // original Resource wrappers are bounded by their own callback windows.
    const HostCallbackRequestWindow* CallbackRequests = nullptr;
    bool RequestsOpen() const noexcept { return !CallbackRequests || CallbackRequests->IsOpen(); }
    static ResourceLoadInvocation* Resolve(void* opaque) noexcept {
        auto* value = HostCallbackContext<ResourceLoadInvocation>::Resolve(opaque);
        return value && value->RequestsOpen() ? value : nullptr;
    }
    ~ResourceLoadInvocation() {
        if (Scope && CallbackScope == TYE_ABI_HOST_SCOPE_COMMAND_RUN && Execution.IsValid()) Scope->EndExecution(Execution);
    }
};
TyeAbiHostExtensionQueryApi MakeResourceLoadExtensionQuery(ResourceLoadInvocation&) noexcept;
Result<ResourceLoadScope*> EnsureResourceLoadScope(ResourceLoadInvocation&);

} // namespace tye
#endif
