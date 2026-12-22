#include "WorldObjectHostPrivate.hpp"

#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>
#include <common/include/coreOnly/tye/common/CAbiDiagnosticAdapter.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>

#include <atomic>
#include <map>
#include <mutex>
#include <utility>

namespace tye {
namespace {
std::atomic<std::uint64_t> NextCapabilityLeaseIdentity{1};
std::atomic<world_test::CapabilityNodeHook> CapabilityNodePreparedHook{nullptr};

std::uint64_t TakeCapabilityLeaseIdentity() noexcept {
    return TakeIdentity(NextCapabilityLeaseIdentity);
}
} // namespace

class CAbiObjectHostServices final
    : public std::enable_shared_from_this<CAbiObjectHostServices> {
public:
    CAbiObjectHostServices(
        ModuleGenerationOwner owner,
        WorldHandle world,
        abi::ResourceHostApi resources,
        abi::ControlAccessHostApi controls,
        abi::HostPortHostApi ports,
        const abi::LauncherBindingContext* launcherBinding,
        DiagnosticBridge* diagnostics,
        CapabilityContext* capabilities,
        std::shared_ptr<AccessProviderSession> accessSession = {},
        bool locationCandidate = false) noexcept
        : _locationCandidate(locationCandidate), _resources(resources),
          _accessSession(std::move(accessSession)),
          _controls(controls),
          _ports(ports),
          _capabilities(capabilities) {
        _host.StructSize = sizeof(_host);
        _host.InterfaceVersion = 1;
        _host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
        _host.Owner = ToCAbi(owner);
        _host.World = ToCAbi(world);
        _host.Diagnostics = MakeCAbiObjectDiagnosticHost(diagnostics);
        _host.Extensions = MakeCAbiHostExtensionQuery(
            TYE_ABI_HOST_SCOPE_OBJECT, nullptr, false);
        _host.Extensions.QueryExtension = &QueryExtensions;
        _host.Resources.StructSize = sizeof(_host.Resources);
        _host.Resources.InterfaceVersion = 1;
        _host.Resources.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
        _host.Resources.ProviderIdentity = resources.Leases.ProviderIdentity;
        _host.Resources.Context = this;
        _host.Resources.Allocate = &AllocateResource;
        _host.Resources.Release = &ReleaseResource;
        _host.Resources.RetainForReload = &RetainResourceForReload;
        _host.Resources.IsActive = &IsResourceActive;
        _host.Resources.Declare = &DeclareResourceLease;
        _host.Resources.Borrow = &BorrowResourceLease;
        _host.Resources.ReleaseBorrow = &ReleaseResourceLease;
        _host.Resources.QueryBorrow = &QueryResourceLease;
        _host.Resources.EndExecution = &EndResourceExecution;
        _host.Controls.StructSize = sizeof(_host.Controls);
        _host.Controls.InterfaceVersion = 1;
        _host.Controls.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
        _host.Controls.ProviderIdentity = controls.ProviderIdentity;
        _host.Controls.Context = this;
        _host.Controls.Declare = &DeclareControl;
        _host.Controls.Resolve = &ResolveControl;
        _host.Controls.Release = &ReleaseControl;
        _host.Controls.QueryOwner = &QueryControlOwner;
        _host.Controls.EndExecution = &EndControlExecution;
        if (!_locationCandidate && _capabilities != nullptr && _capabilities->IsValid()) {
            _host.Capabilities.StructSize = sizeof(_host.Capabilities);
            _host.Capabilities.InterfaceVersion =
                TYE_ABI_CAPABILITY_HOST_VERSION;
            _host.Capabilities.ContractHash =
                TYE_ABI_CAPABILITY_HOST_CONTRACT_HASH;
            _host.Capabilities.Context = this;
            _host.Capabilities.Acquire = &AcquireCapability;
            _host.Capabilities.AcquireForOwner = &AcquireCapabilityForOwner;
            _host.Capabilities.Release = &ReleaseCapability;
        }
        if (_ports.Context != nullptr && _ports.Register != nullptr &&
            _ports.Unregister != nullptr && _ports.Connect != nullptr &&
            _ports.Disconnect != nullptr) {
            _host.Ports.StructSize = sizeof(_host.Ports);
            _host.Ports.InterfaceVersion = abi::HostPortHostApiVersion;
            _host.Ports.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
            _host.Ports.Context = this;
            _host.Ports.Register = &RegisterPort;
            _host.Ports.Unregister = &UnregisterPort;
            _host.Ports.Connect = &ConnectPort;
            _host.Ports.Disconnect = &DisconnectPort;
        }
        if (launcherBinding != nullptr) {
            _launcher.StructSize = sizeof(_launcher);
            _launcher.InterfaceVersion =
                abi::LauncherBindingContextVersion;
            _launcher.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
            _launcher.Binding.StructSize = sizeof(_launcher.Binding);
            _launcher.Binding.Activation = static_cast<std::uint8_t>(
                launcherBinding->Binding.Activation);
            _launcher.Binding.Policy = static_cast<std::uint8_t>(
                launcherBinding->Binding.Policy);
            _launcher.Binding.State = static_cast<std::uint8_t>(
                launcherBinding->Binding.State);
            _launcher.Binding.Binding = {
                launcherBinding->Binding.Binding.Index,
                launcherBinding->Binding.Binding.Generation};
            _launcher.Binding.Revision = launcherBinding->Binding.Revision;
            _launcher.Binding.World = ToCAbi(launcherBinding->Binding.World);
            _launcher.Binding.Launcher = launcherBinding->Binding.Launcher;
            _launcher.Binding.Control = launcherBinding->Binding.Control;
            _launcher.Binding.Owner = ToCAbi(launcherBinding->Binding.Owner);
            _launcher.Binding.Port = {
                launcherBinding->Binding.Port.Index,
                launcherBinding->Binding.Port.Generation};
            _launcher.Ports = _host.Ports;
            _host.LauncherBinding = &_launcher;
        }
    }

    [[nodiscard]] const TyeAbiObjectHostContext& Context() const noexcept {
        return _host;
    }

    ~CAbiObjectHostServices() {
        if (_accessSession) _accessSession->Retire();
    }

    void BeginRetire() noexcept {
        if (_accessSession) _accessSession->Retire();
        std::lock_guard lock(_leaseMutex);
        _retiring = true;
        EnsureRetirementHoldLocked();
    }

    [[nodiscard]] std::size_t ActiveLeaseUsesForTesting() const noexcept {
        std::lock_guard lock(_leaseMutex);
        return _resourceMints.Size() + _capabilityLeases.size();
    }

    std::shared_ptr<AccessProviderSession> AccessSession() const noexcept { return _accessSession; }

private:
    friend class ObjectHostBindWindow;
    static std::uint32_t TYE_ABI_CALL QueryExtensions(void* context, const TyeAbiHostExtensionRequest* request,
        void* output, std::uint32_t size, TyeAbiModuleError* error) {
        auto* services = HostCallbackContext<CAbiObjectHostServices>::Resolve(context);
        if (!services || !services->_accessSession) {
            SetCAbiModuleError(error, "host.extension_unavailable", "Provider queries require the actual Object Bind session.");
            return 0;
        }
        return QueryAccessProviderExtension(services->_accessSession->Context(), request, output, size, error);
    }
    // D1 invocation/location proofs are not connected for unpublished candidates.
    const bool _locationCandidate;
    void EnsureRetirementHoldLocked() noexcept {
        if ((!_retiring || _resourceMints.Empty()) && _capabilityLeases.empty()) {
            return;
        }
        if (_retirementHold != nullptr) {
            return;
        }
        try {
            _retirementHold = shared_from_this();
        } catch (...) {
        }
    }

    [[nodiscard]] std::shared_ptr<CAbiObjectHostServices>
    TakeRetirementHoldIfIdleLocked() noexcept {
        if (_capabilityLeases.empty() && (!_retiring || _resourceMints.Empty())) {
            return std::move(_retirementHold);
        }
        return {};
    }

    void TrackRetirementAfterMintLocked() noexcept {
        if (_retiring && _retirementHold == nullptr) {
            EnsureRetirementHoldLocked();
        }
    }
    static abi::ExecutionContextIdentity ToExecution(
        const TyeAbiExecutionIdentity& source) noexcept {
        return abi::ExecutionContextIdentity{
            source.ExecutionSet,
            source.Epoch,
            source.CommandHost,
            source.CommandSlot,
            source.CommandGeneration};
    }

    static abi::ControlAccessToken ToControlToken(
        TyeAbiOpaqueHandle source) noexcept {
        return abi::ControlAccessToken{
            source.Index,
            source.Provider != 0 ? source.Provider : source.Generation};
    }

    static TyeAbiOpaqueHandle ToCAbiToken(
        abi::ControlAccessToken source) noexcept {
        return EncodeControlToken(source);
    }

    static abi::ResourceLeaseToken ToResourceToken(
        TyeAbiOpaqueHandle source) noexcept {
        return abi::DecodeResourceLeaseToken(source);
    }

    static TyeAbiOpaqueHandle ToCAbiToken(
        abi::ResourceLeaseToken source) noexcept {
        return abi::EncodeResourceLeaseToken(source);
    }

    static abi::ResourceLeaseRequest ToResourceRequest(
        const TyeAbiResourceRequest& source) noexcept {
        return abi::ResourceLeaseRequest{
            .StructSize = sizeof(abi::ResourceLeaseRequest),
            .Access = static_cast<abi::AccessMode>(source.Access),
            .Type = source.Type,
            .Resource = abi::ResourceIdentity{
                source.Resource.Index, source.Resource.Generation},
            .ExpectedPayloadRevision = source.ExpectedPayloadRevision,
            .PayloadSize = source.PayloadSize,
            .PayloadAlignment = source.PayloadAlignment,
            .Execution = ToExecution(source.Execution),
        };
    }

    static std::uint32_t TYE_ABI_CALL AllocateResource(
        void* opaque,
        std::uint64_t type,
        TyeAbiHandle* output,
        TyeAbiModuleError* error) {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || output == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ResourceIdentity identity{};
        abi::ModuleError converted{};
        const auto accepted = self._resources.Allocate(
            self._resources.Context, type, &identity, &converted);
        if (accepted != 0) {
            *output = TyeAbiHandle{identity.Index, identity.Generation};
        } else {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL ReleaseResource(
        void* opaque,
        std::uint64_t type,
        TyeAbiHandle handle,
        TyeAbiModuleError* error) {
        if (opaque == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ModuleError converted{};
        const auto accepted = self._resources.Release(
            self._resources.Context,
            type,
            abi::ResourceIdentity{handle.Index, handle.Generation},
            &converted);
        if (accepted == 0) {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL RetainResourceForReload(
        void* opaque,
        std::uint64_t type,
        TyeAbiHandle handle,
        TyeAbiModuleError* error) {
        if (opaque == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ModuleError converted{};
        const auto accepted = self._resources.RetainForReload(
            self._resources.Context,
            type,
            abi::ResourceIdentity{handle.Index, handle.Generation},
            &converted);
        if (accepted == 0) {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL IsResourceActive(
        void* opaque,
        std::uint64_t type,
        TyeAbiHandle handle) {
        if (opaque == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        return self._resources.IsActive(
            self._resources.Context,
            type,
            abi::ResourceIdentity{handle.Index, handle.Generation});
    }

    static std::uint32_t TYE_ABI_CALL DeclareResourceLease(
        void* opaque,
        const TyeAbiResourceRequest* request,
        TyeAbiOpaqueHandle* output,
        TyeAbiModuleError* error) {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || request == nullptr || output == nullptr) {
            return 0;
        }
        if (!abi::HasValidResourceLeaseRequestHeader(request)) {
            SetCAbiModuleError(error, "resource.lease_request_invalid",
                "Resource declaration requires a complete supported request header.");
            return 0;
        }
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        const auto convertedRequest = ToResourceRequest(*request);
        if (convertedRequest.ExpectedPayloadRevision == 0) {
            std::uint64_t revision = 0;
            abi::ModuleError converted{};
            const auto accepted = self._resources.GetRevision(
                self._resources.Context,
                convertedRequest.Type,
                convertedRequest.Resource,
                &revision,
                &converted);
            if (accepted != 0) {
                *output = TyeAbiOpaqueHandle{
                    0,
                    static_cast<std::uint32_t>(revision),
                    revision};
            } else {
                SetCAbiModuleError(error, converted.Code, converted.Message);
            }
            return accepted;
        }
        abi::ResourceAccessBindingView binding{};
        binding.StructSize = sizeof(binding);
        abi::ModuleError converted{};
        std::lock_guard lock(self._leaseMutex);
        const auto accepted = self._resources.Leases.Declare(
            self._resources.Leases.Context,
            &convertedRequest,
            &binding,
            &converted);
        if (accepted != 0) {
            if (!self._resourceMints.Track(
                    abi::detail::ResourceMintKind::Binding,
                    binding.Token,
                    convertedRequest.Execution)) {
                abi::ModuleError ignored{};
                static_cast<void>(self._resources.Leases.Release(
                    self._resources.Leases.Context,
                    binding.Token,
                    &ignored));
                SetCAbiModuleError(
                    error,
                    "resource.lease_tracking_failed",
                    "The Host could not retain the exact Resource binding mint.");
                return 0;
            }
            self.TrackRetirementAfterMintLocked();
            *output = ToCAbiToken(binding.Token);
        } else {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL BorrowResourceLease(
        void*, TyeAbiOpaqueHandle, const TyeAbiResourceRequest*,
        TyeAbiResourceView*, TyeAbiModuleError* error) {
        SetCAbiModuleError(error, "resource.representation_required",
            "Public Resource borrowing requires an explicit native or stable-view Grant.");
        return 0;
    }

    static std::uint32_t TYE_ABI_CALL ReleaseResourceLease(
        void* opaque,
        TyeAbiOpaqueHandle token,
        TyeAbiModuleError* error) {
        if (opaque == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ModuleError converted{};
        std::shared_ptr<CAbiObjectHostServices> retirementHold;
        std::uint32_t accepted = 0;
        {
            std::lock_guard lock(self._leaseMutex);
            const auto convertedToken = ToResourceToken(token);
            if (!self._resourceMints.Contains(convertedToken)) {
                SetCAbiModuleError(
                    error,
                    "resource.lease_not_minted",
                    "The Resource token was not minted by this Object Host bridge.");
                return 0;
            }
            accepted = self._resources.Leases.Release(
                self._resources.Leases.Context,
                convertedToken,
                &converted);
            if (accepted != 0) {
                static_cast<void>(
                    self._resourceMints.Release(convertedToken));
                retirementHold = self.TakeRetirementHoldIfIdleLocked();
            }
        }
        if (accepted == 0) {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL QueryResourceLease(
        void* opaque,
        TyeAbiOpaqueHandle token,
        TyeAbiResourceView* output,
        TyeAbiModuleError* error) {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || output == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ResourcePayloadView view{};
        view.StructSize = sizeof(view);
        abi::ModuleError converted{};
        const auto accepted = self._resources.Leases.Query(
            self._resources.Leases.Context,
            ToResourceToken(token),
            &view,
            &converted);
        if (accepted != 0) {
            *output = TyeAbiResourceView{
                .StructSize = sizeof(TyeAbiResourceView),
                .Access = static_cast<std::uint8_t>(view.Access),
                .Type = view.Type,
                .Borrow = ToCAbiToken(view.Token),
                .Resource = TyeAbiHandle{
                    view.Resource.Index, view.Resource.Generation},
                .Owner = ToCAbi(view.Owner),
                .Payload = view.Payload,
                .PayloadRevision = view.PayloadRevision,
                .PayloadSize = view.PayloadSize,
                .PayloadAlignment = view.PayloadAlignment,
            };
        } else {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static void TYE_ABI_CALL EndResourceExecution(
        void* opaque,
        const TyeAbiExecutionIdentity* execution) {
        if (opaque == nullptr || execution == nullptr) return;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        const auto convertedExecution = ToExecution(*execution);
        std::shared_ptr<CAbiObjectHostServices> retirementHold;
        {
            std::lock_guard lock(self._leaseMutex);
            self._resources.Leases.EndExecution(
                self._resources.Leases.Context, &convertedExecution);
            static_cast<void>(
                self._resourceMints.ReleaseExecution(convertedExecution));
            retirementHold = self.TakeRetirementHoldIfIdleLocked();
        }
    }

    static std::uint32_t TYE_ABI_CALL DeclareControl(
        void* opaque,
        const TyeAbiControlAccessRequest* request,
        TyeAbiOpaqueHandle* output,
        TyeAbiModuleError* error) {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || request == nullptr || output == nullptr) {
            return 0;
        }
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        const ModuleGenerationOwner owner{{self._host.Owner.Module.Index, self._host.Owner.Module.Generation},
            self._host.Owner.CodeGeneration};
        const WorldHandle world{self._host.World.Index, self._host.World.Generation};
        if (self._locationCandidate && !CurrentControlBindWindowPlaced()) {
            SetCAbiModuleError(error, "control.location_binding_mismatch", "A valid Control request in the actual Command Bind window is required.");
            return 0;
        }
        if (!MatchesCurrentControlBindWindow(self._controls, owner, world)) {
            SetCAbiModuleError(error, "control.binding_identity_mismatch",
                "Control declarations require this Object's actual Command Bind window.");
            return 0;
        }
        abi::ControlAccessRequest convertedRequest{};
        if (!NormalizeControlBindRequest(*request, convertedRequest, error)) return 0;
        abi::ControlAccessToken token{};
        abi::ModuleError converted{};
        const auto accepted = self._controls.Declare(
            self._controls.Context,
            &convertedRequest,
            &token,
            &converted);
        if (accepted != 0) {
            *output = ToCAbiToken(token);
        } else {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL ResolveControl(
        void* opaque,
        TyeAbiOpaqueHandle token,
        const TyeAbiExecutionIdentity* execution,
        TyeAbiControlAccessView* output,
        TyeAbiModuleError* error) {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || execution == nullptr || output == nullptr) {
            return 0;
        }
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        if (self._locationCandidate && !CurrentCommandCallbackEvidence().Placement) {
            SetCAbiModuleError(error, "control.location_execution_mismatch", "An actual placed Command callback is required.");
            return 0;
        }
        abi::ControlAccessView view{};
        view.StructSize = sizeof(view);
        abi::ModuleError converted{};
        const auto convertedExecution = ToExecution(*execution);
        const auto accepted = self._controls.Resolve(
            self._controls.Context,
            ToControlToken(token),
            &convertedExecution,
            &view,
            &converted);
        if (accepted != 0) {
            *output = TyeAbiControlAccessView{
                .StructSize = sizeof(TyeAbiControlAccessView),
                .Borrow = ToCAbiToken(view.Token),
                .Owner = ToCAbi(view.Owner),
                .Interface = view.Interface,
                .Instance = view.Instance,
                .InterfaceVersion = view.InterfaceVersion,
                .InterfaceSize = view.InterfaceSize,
                .ContractHash = view.ContractHash,
            };
        } else {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL ReleaseControl(
        void* opaque,
        TyeAbiOpaqueHandle token,
        TyeAbiModuleError* error) {
        if (opaque == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ModuleError converted{};
        const auto accepted = self._controls.Release(
            self._controls.Context,
            ToControlToken(token),
            &converted);
        if (accepted == 0) {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL QueryControlOwner(
        void* opaque,
        TyeAbiOpaqueHandle token,
        TyeAbiGenerationOwner* output,
        TyeAbiModuleError* error) {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || output == nullptr) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        ModuleGenerationOwner owner{};
        abi::ModuleError converted{};
        const auto accepted = self._controls.QueryOwner(
            self._controls.Context,
            ToControlToken(token),
            &owner,
            &converted);
        if (accepted != 0) {
            *output = ToCAbi(owner);
        } else {
            SetCAbiModuleError(error, converted.Code, converted.Message);
        }
        return accepted;
    }

    static void TYE_ABI_CALL EndControlExecution(
        void* opaque,
        const TyeAbiExecutionIdentity* execution) {
        if (opaque == nullptr || execution == nullptr) return;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        const auto convertedExecution = ToExecution(*execution);
        self._controls.EndExecution(
            self._controls.Context, &convertedExecution);
    }

    static std::uint32_t TYE_ABI_CALL AcquireCapability(
        void* opaque,
        const TyeAbiCapabilityRequest* request,
        TyeAbiOpaqueHandle* output,
        const void** interfaceValue,
        std::uint32_t* version,
        TyeAbiGenerationOwner* owner,
        std::uint64_t* contractRevision,
        TyeAbiModuleError* error) {
        return AcquireCapabilityImpl(
            opaque,
            request,
            {},
            false,
            output,
            interfaceValue,
            version,
            owner,
            contractRevision,
            error);
    }

    static std::uint32_t TYE_ABI_CALL AcquireCapabilityForOwner(
        void* opaque,
        const TyeAbiCapabilityRequest* request,
        TyeAbiGenerationOwner requestedOwner,
        TyeAbiOpaqueHandle* output,
        const void** interfaceValue,
        std::uint32_t* version,
        TyeAbiGenerationOwner* owner,
        std::uint64_t* contractRevision,
        TyeAbiModuleError* error) {
        return AcquireCapabilityImpl(
            opaque,
            request,
            ModuleGenerationOwner{
                ModuleHandle{
                    requestedOwner.Module.Index,
                    requestedOwner.Module.Generation},
                requestedOwner.CodeGeneration},
            true,
            output,
            interfaceValue,
            version,
            owner,
            contractRevision,
            error);
    }

    static std::uint32_t AcquireCapabilityImpl(
        void* opaque,
        const TyeAbiCapabilityRequest* request,
        ModuleGenerationOwner requestedOwner,
        bool exactOwner,
        TyeAbiOpaqueHandle* output,
        const void** interfaceValue,
        std::uint32_t* version,
        TyeAbiGenerationOwner* owner,
        std::uint64_t* contractRevision,
        TyeAbiModuleError* error) {
        if (output != nullptr) *output = {};
        if (interfaceValue != nullptr) *interfaceValue = nullptr;
        if (version != nullptr) *version = 0;
        if (owner != nullptr) *owner = {};
        if (contractRevision != nullptr) *contractRevision = 0;
        if (opaque == nullptr || request == nullptr || output == nullptr ||
            request->StructSize < sizeof(*request) ||
            request->Capability == 0 || request->MinimumVersion == 0 ||
            request->InterfaceSize == 0 || request->ContractHash == 0 ||
            request->Reserved0 != 0 || !AllZero(request->Reserved)) {
            SetCAbiModuleError(
                error,
                "module.capability_request_invalid",
                "The ABI 13 Capability request is incomplete.");
            return 0;
        }
        auto& services = *static_cast<CAbiObjectHostServices*>(opaque);
        if (services._accessSession == nullptr || !services._accessSession->_ledger) {
            SetCAbiModuleError(error, "module.capability_budget_unavailable",
                "Capability handle ownership requires the original Object Host ledger.");
            return 0;
        }
        try {
            {
                std::scoped_lock lock(services._leaseMutex, services._accessSession->_mutex);
                if (services._retiring || services._accessSession->_prepared || services._accessSession->_retired) {
                    SetCAbiModuleError(error, "module.capability_host_retired",
                        "The Object Host no longer admits Capability handles.");
                    return 0;
                }
            }
            // A retained release context can outlive the registry. Reject retired
            // acquisition before consulting that borrowed registry; recheck at publish.
            if (services._capabilities == nullptr || !services._capabilities->IsValid()) {
                SetCAbiModuleError(error, "module.capability_context_unavailable",
                    "The Host did not provide a Capability registry.");
                return 0;
            }
            // This C handle owns the original native lease, not a second provider registry.
            // A tree node is released with its reservation; no uncharged bucket capacity remains.
            constexpr std::uint64_t handleBytes = sizeof(CapabilityLeaseRecord) + 5 * sizeof(void*);
            auto reserved = services._accessSession->_ledger->Reserve(BudgetReservationRequest{
                BudgetSubsystem::Module, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
                handleBytes, 1, {MakeTypeId("tye.world.capability_lease"),
                    services._accessSession->Instance(), services._accessSession->Owner().CodeGeneration}});
            if (!reserved) {
                SetCAbiModuleError(error, reserved.GetError().Code().data(), reserved.GetError().Message().data());
                return 0;
            }
            const CapabilityRequirement requirement{
                request->Capability,
                request->MinimumVersion,
                request->InterfaceSize,
                request->ContractHash,
            };
            auto acquired = exactOwner
                                ? services._capabilities->AcquireDataForOwner(
                                      requirement, requestedOwner)
                                : services._capabilities->AcquireData(requirement);
            if (!acquired) {
                SetCAbiModuleError(
                    error,
                    acquired.GetError().Code().data(),
                    acquired.GetError().Message().data());
                return 0;
            }
            auto value = std::move(acquired).Value();
            if (value.Interface == nullptr || !value.Lifetime ||
                value.Version < request->MinimumVersion ||
                value.InterfaceSize < request->InterfaceSize ||
                value.ContractHash != request->ContractHash ||
                !value.Owner.IsValid() || value.ContractRevision == 0) {
                SetCAbiModuleError(
                    error,
                    "module.capability_evidence_invalid",
                    "The Host Capability registry returned inconsistent evidence.");
                return 0;
            }
            const auto identity = TakeCapabilityLeaseIdentity();
            if (!identity) {
                SetCAbiModuleError(error, "module.capability_identity_exhausted",
                    "Capability handle identities are exhausted.");
                return 0;
            }
            const auto selectedInterface = value.Interface;
            const auto selectedVersion = value.Version;
            const auto selectedOwner = value.Owner;
            const auto selectedRevision = value.ContractRevision;
            CapabilityLeaseMap prepared;
            prepared.emplace(identity, CapabilityLeaseRecord{std::move(reserved).Value(), std::move(value)});
            CapabilityLeaseNode retained{prepared.extract(identity)};
            if (const auto hook = CapabilityNodePreparedHook.load(std::memory_order_acquire))
                hook(&retained.Node.mapped(), retained.Node.mapped().Budget.Id());
            auto committed = retained.Node.mapped().Budget.Commit();
            if (!committed) {
                SetCAbiModuleError(error, committed.GetError().Code().data(), committed.GetError().Message().data());
                return 0;
            }
            auto hostLifetime = services.shared_from_this();
            {
                std::scoped_lock lock(services._leaseMutex, services._accessSession->_mutex);
                if (services._retiring || services._accessSession->_prepared || services._accessSession->_retired) {
                    SetCAbiModuleError(error, "module.capability_host_retired",
                        "The Object Host no longer admits Capability handles.");
                    return 0;
                }
                services._capabilityLeases.insert(std::move(retained.Node));
                if (!services._retirementHold) services._retirementHold = std::move(hostLifetime);
            }
            *output = {1, 1, identity};
            if (interfaceValue != nullptr) *interfaceValue = selectedInterface;
            if (version != nullptr) *version = selectedVersion;
            if (owner != nullptr) *owner = ToCAbi(selectedOwner);
            if (contractRevision != nullptr) *contractRevision = selectedRevision;
            return 1;
        } catch (...) {
            SetCAbiModuleError(error, "module.capability_acquire_failed",
                "The Object Host could not retain Capability handle ownership.");
            return 0;
        }
    }

    static std::uint32_t TYE_ABI_CALL ReleaseCapability(
        void* opaque,
        TyeAbiOpaqueHandle handle,
        TyeAbiModuleError* error) {
        if (!opaque || handle.Index != 1 || handle.Generation != 1 || !handle.Provider) {
            SetCAbiModuleError(error, "module.capability_handle_invalid", "Invalid Capability handle.");
            return 0;
        }
        auto& services = *static_cast<CAbiObjectHostServices*>(opaque);
        std::shared_ptr<CAbiObjectHostServices> hostLifetime;
        CapabilityLeaseNode released;
        {
            std::lock_guard lock(services._leaseMutex);
            released.Node = services._capabilityLeases.extract(handle.Provider);
            if (released.Node.empty()) {
                SetCAbiModuleError(error, "module.capability_handle_stale",
                    "The Capability handle is foreign or already released.");
                return 0;
            }
            hostLifetime = services.TakeRetirementHoldIfIdleLocked();
        }
        // Return the generation lease and budget outside the Object Host mutex.
        return 1;
    }

    static void CopyError(
        const abi::ModuleError& source,
        TyeAbiModuleError* target) noexcept {
        SetCAbiModuleError(target, source.Code, source.Message);
    }

    static std::uint32_t TYE_ABI_CALL RegisterPort(
        void* opaque,
        const TyeAbiHostPortRegistration* request,
        TyeAbiOpaqueHandle* output,
        TyeAbiModuleError* error) {
        if (opaque == nullptr || request == nullptr || output == nullptr ||
            request->StructSize < sizeof(*request) ||
            request->Reserved0 != 0 || !AllZero(request->Reserved)) {
            SetCAbiModuleError(
                error,
                "module.c_host_port_registration_invalid",
                "The C ABI module supplied an invalid Host Port registration.");
            return 0;
        }
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        const abi::HostPortRegistrationRequest converted{
            .StructSize = static_cast<std::uint32_t>(sizeof(converted)),
            .Scope = static_cast<abi::ObjectScope>(request->Scope),
            .Port = request->Port,
            .ProviderObject = request->ProviderObject,
            .World = WorldHandle{
                request->World.Index, request->World.Generation},
            .ContractVersion = request->ContractVersion,
            .CommandFormatVersion = request->CommandFormatVersion,
            .ContractHash = request->ContractHash,
            .CommandFormatHash = request->CommandFormatHash,
            .ProviderOwner = ModuleGenerationOwner{
                ModuleHandle{
                    request->Owner.Module.Index,
                    request->Owner.Module.Generation},
                request->Owner.CodeGeneration},
        };
        abi::HostPortIdentity identity;
        abi::ModuleError convertedError{};
        const auto accepted = self._ports.Register(
            self._ports.Context, &converted, &identity, &convertedError);
        if (accepted != 0) {
            *output = {identity.Index, identity.Generation, 1};
        } else {
            CopyError(convertedError, error);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL UnregisterPort(
        void* opaque,
        TyeAbiOpaqueHandle port,
        TyeAbiModuleError* error) {
        if (opaque == nullptr || port.Provider != 1) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ModuleError convertedError{};
        const auto accepted = self._ports.Unregister(
            self._ports.Context,
            abi::HostPortIdentity{port.Index, port.Generation},
            &convertedError);
        if (accepted == 0) CopyError(convertedError, error);
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL ConnectPort(
        void* opaque,
        const TyeAbiHostPortConnection* request,
        TyeAbiOpaqueHandle* output,
        TyeAbiModuleError* error) {
        if (opaque == nullptr || request == nullptr || output == nullptr ||
            request->StructSize < sizeof(*request) ||
            request->Reserved0 != 0 || !AllZero(request->Reserved)) {
            SetCAbiModuleError(
                error,
                "module.c_host_port_connection_invalid",
                "The C ABI module supplied an invalid Host Port connection.");
            return 0;
        }
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        const abi::HostPortConnectionRequest converted{
            .StructSize = static_cast<std::uint32_t>(sizeof(converted)),
            .Port = request->Port,
            .Scope = static_cast<abi::ObjectScope>(request->Scope),
            .World = WorldHandle{
                request->World.Index, request->World.Generation},
            .ContractVersion = request->ContractVersion,
            .CommandFormatVersion = request->CommandFormatVersion,
            .ContractHash = request->ContractHash,
            .CommandFormatHash = request->CommandFormatHash,
            .ConsumerOwner = ModuleGenerationOwner{
                ModuleHandle{
                    request->Owner.Module.Index,
                    request->Owner.Module.Generation},
                request->Owner.CodeGeneration},
        };
        abi::HostPortConnectionIdentity identity;
        abi::ModuleError convertedError{};
        const auto accepted = self._ports.Connect(
            self._ports.Context, &converted, &identity, &convertedError);
        if (accepted != 0) {
            *output = {identity.Index, identity.Generation, 1};
        } else {
            CopyError(convertedError, error);
        }
        return accepted;
    }

    static std::uint32_t TYE_ABI_CALL DisconnectPort(
        void* opaque,
        TyeAbiOpaqueHandle connection,
        TyeAbiModuleError* error) {
        if (opaque == nullptr || connection.Provider != 1) return 0;
        auto& self = *static_cast<CAbiObjectHostServices*>(opaque);
        abi::ModuleError convertedError{};
        const auto accepted = self._ports.Disconnect(
            self._ports.Context,
            abi::HostPortConnectionIdentity{
                connection.Index, connection.Generation},
            &convertedError);
        if (accepted == 0) CopyError(convertedError, error);
        return accepted;
    }

    abi::ResourceHostApi _resources;
    std::shared_ptr<AccessProviderSession> _accessSession;
    abi::ControlAccessHostApi _controls;
    abi::HostPortHostApi _ports;
    CapabilityContext* _capabilities = nullptr;
    TyeAbiObjectHostContext _host{};
    TyeAbiLauncherBindingContext _launcher{};
    mutable std::mutex _leaseMutex;
    struct CapabilityLeaseRecord final {
        BudgetReservation Budget;
        CapabilityLeaseData Value;
    };
    using CapabilityLeaseMap = std::map<std::uint64_t, CapabilityLeaseRecord>;
    struct CapabilityLeaseNode {
        CapabilityLeaseMap::node_type Node;
        ~CapabilityLeaseNode() {
            if (Node.empty()) return;
            // The estimate includes the tree node. Keep its original token
            // until native lease destruction and actual node deallocation end.
            auto budget = std::move(Node.mapped().Budget);
            Node = {};
        }
    };
    CapabilityLeaseMap _capabilityLeases;
    abi::detail::ResourceMintLedger _resourceMints;
    bool _retiring = false;
    std::shared_ptr<CAbiObjectHostServices> _retirementHold;
};

std::shared_ptr<CAbiObjectHostServices> CreateCAbiObjectHostServices(
    ModuleGenerationOwner owner, WorldHandle world, abi::ResourceHostApi resources,
    abi::ControlAccessHostApi controls, abi::HostPortHostApi ports,
    const abi::LauncherBindingContext* launcherBinding, DiagnosticBridge* diagnostics,
    CapabilityContext* capabilities, std::shared_ptr<AccessProviderSession> accessSession,
    bool locationCandidate) {
    return std::make_shared<CAbiObjectHostServices>(owner, world, resources, controls,
        ports, launcherBinding, diagnostics, capabilities, std::move(accessSession),
        locationCandidate);
}

const TyeAbiObjectHostContext& ObjectHostContext(const CAbiObjectHostServices& services) noexcept {
    return services.Context();
}

void BeginObjectHostRetire(CAbiObjectHostServices& services) noexcept {
    services.BeginRetire();
}

std::shared_ptr<AccessProviderSession> ObjectHostAccessSession(
    const CAbiObjectHostServices& services) noexcept {
    return services.AccessSession();
}

std::size_t ObjectHostActiveLeaseUsesForTesting(const CAbiObjectHostServices& services) noexcept {
    return services.ActiveLeaseUsesForTesting();
}

ObjectHostBindWindow::ObjectHostBindWindow(const TyeAbiObjectHostContext* host) noexcept {
    if (host && host->Extensions.QueryExtension == &CAbiObjectHostServices::QueryExtensions) {
        _services = static_cast<CAbiObjectHostServices*>(host->Resources.Context);
        _previousContext = _services->_host.Extensions.Context;
        _callback.emplace(*_services, AllocateHostInvocationIdentity());
        _services->_host.Extensions.Context = _callback->Context();
    }
}

ObjectHostBindWindow::~ObjectHostBindWindow() {
    if (_services) _services->_host.Extensions.Context = _previousContext;
}

namespace world_test {
void SetCapabilityNodePreparedHook(CapabilityNodeHook hook) noexcept {
    CapabilityNodePreparedHook.store(hook, std::memory_order_release);
}
} // namespace world_test

} // namespace tye
