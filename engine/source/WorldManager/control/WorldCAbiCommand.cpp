#include "WorldCAbiCommandPrivate.hpp"
#include "WorldSourcePlanPrivate.hpp"

#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/HostBuildContextAccess.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_map>
#include <utility>

namespace tye {
namespace {

class CAbiObjectLifetimeRegistry final {
    struct Registration final {
        std::weak_ptr<CAbiObjectLifetimeCell> Cell;
        std::weak_ptr<void> Object;
        const void* Address = nullptr;
    };
    using WorldCells = std::unordered_map<
        WorldHandle,
        std::vector<Registration>,
        HandleHash<WorldHandle>>;
    using OwnerCells = std::unordered_map<
        ModuleGenerationOwner, WorldCells, ModuleGenerationOwnerHash>;

public:
    static CAbiObjectLifetimeRegistry& Instance() noexcept {
        static CAbiObjectLifetimeRegistry registry;
        return registry;
    }

    void Register(
        ModuleGenerationOwner owner,
        WorldHandle world,
        const std::shared_ptr<CAbiObjectLifetimeCell>& cell) {
        if (!owner.IsValid() || cell == nullptr) return;
        // Capture immutable object identity outside the registry lock. The
        // strong value also prevents a final module destructor during Register.
        const auto object = cell->Acquire();
        if (!object) return;
        std::scoped_lock lock(Mutex);
        if (!ExpirationNotice) ExpirationNotice = std::make_shared<std::atomic_bool>(true);
        cell->ExpirationNotice = ExpirationNotice;
        // Also reclaim empty buckets if a subsequent registration allocation
        // fails. Register is preparation work; the management pump does cleanup.
        ExpirationNotice->store(true, std::memory_order_release);
        Cells[owner][world].push_back({cell, object, object.get()});
    }

    void Prune() noexcept {
        std::array<Registration, 64> retired;
        bool first = true;
        for (;;) {
            std::size_t count = 0;
            bool more = false;
            {
                std::scoped_lock lock(Mutex);
                if (first && (!ExpirationNotice || !ExpirationNotice->exchange(false, std::memory_order_acq_rel))) return;
                first = false;
                for (auto owner = Cells.begin(); owner != Cells.end();) {
                    auto& worlds = owner->second;
                    for (auto world = worlds.begin(); world != worlds.end();) {
                        // Move only expired registrations into bounded stack
                        // storage. Releasing an object's last weak control block
                        // can destroy a code-lifetime owner in its deleter.
                        std::erase_if(world->second, [&](Registration& entry) {
                            if (!entry.Cell.expired()) return false;
                            if (count == retired.size()) { more = true; return false; }
                            retired[count++] = std::move(entry);
                            return true;
                        });
                        if (world->second.empty()) world = worlds.erase(world);
                        else ++world;
                    }
                    if (worlds.empty()) owner = Cells.erase(owner);
                    else ++owner;
                }
            }
            for (std::size_t i = 0; i < count; ++i) retired[i] = {};
            if (!more) return;
        }
    }

    void Release(
        ModuleGenerationOwner owner,
        WorldHandle world = {}) noexcept {
        if (!owner.IsValid()) return;
        OwnerCells::node_type retiredOwner;
        WorldCells::node_type retiredWorld;
        {
            std::scoped_lock lock(Mutex);
            const auto found = Cells.find(owner);
            if (found == Cells.end()) return;
            // Detach the complete matching registration set before invoking any
            // deleter. Node transfer allocates nothing, and reentrant Register
            // calls belong to a later release, as in the original snapshot.
            if (!world.IsValid()) {
                retiredOwner = Cells.extract(found);
            } else {
                const auto local = found->second.find(world);
                if (local == found->second.end()) return;
                retiredWorld = found->second.extract(local);
                if (found->second.empty()) Cells.erase(found);
            }
        }
        const auto release = [](const auto& cells) noexcept {
            for (const auto& entry : cells) {
                if (auto cell = entry.Cell.lock()) cell->Release();
            }
        };
        if (!retiredOwner.empty()) {
            for (const auto& [world, cells] : retiredOwner.mapped()) {
                static_cast<void>(world);
                release(cells);
            }
        } else if (!retiredWorld.empty()) {
            release(retiredWorld.mapped());
        }
    }

    void ReleaseObject(ModuleGenerationOwner owner, WorldHandle world,
        const std::shared_ptr<void>& object) noexcept {
        if (!owner.IsValid() || !object) return;
        std::scoped_lock lock(Mutex);
        const auto found = Cells.find(owner);
        if (found == Cells.end()) return;
        const auto scope = found->second.find(world);
        if (scope == found->second.end()) return;
        std::erase_if(scope->second, [&](const Registration& entry) {
            if (entry.Address != object.get() || entry.Object.owner_before(object) ||
                object.owner_before(entry.Object)) return false;
            // The exact object argument keeps the same control block alive for
            // this entire call. Clearing matching cells cannot run its module
            // destructor under Mutex; unselected cells are never acquired.
            if (auto cell = entry.Cell.lock()) cell->Release();
            return true;
        });
        if (scope->second.empty()) found->second.erase(scope);
        if (found->second.empty()) Cells.erase(found);
    }

private:
    std::mutex Mutex;
    OwnerCells Cells;
    std::shared_ptr<std::atomic_bool> ExpirationNotice;
};

TyeAbiExecutionIdentity ToCAbi(const CommandRunContext& context) noexcept {
    const auto execution = context.Execution();
    const auto metadata = detail::CommandRunContextHostAccess::Inspect(context);
    TyeAbiExecutionIdentity result{
        execution.ExecutionSet,
        metadata.PlanGeneration,
        metadata.Partition,
        execution.Epoch,
        execution.CommandHost,
        execution.CommandSlot,
        execution.CommandGeneration,
        ToCAbi(metadata.Owner),
        ToCAbi(metadata.World),
        {},
    };
    FillCAbiAsyncExecutionScope(context, result);
    return result;
}

CommandBindInvocation* ResolveCommandBind(void* opaque) noexcept {
    auto* invocation = HostCallbackContext<CommandBindInvocation>::Resolve(opaque);
    return invocation && invocation->Requests.IsOpen() ? invocation : nullptr;
}

std::uint32_t TYE_ABI_CALL GetBindEnvironment(void* opaque,
    TyeAbiCommandBindEnvironmentV2* output, TyeAbiModuleError* error) noexcept {
    auto* invocation = ResolveCommandBind(opaque);
    if (!invocation || !output || output->StructSize != sizeof(*output) || !AllZero(output->Reserved)) {
        SetCAbiModuleError(error, "module.command_bind_environment_invalid", "A current Bind and complete environment output are required."); return 0;
    }
    const auto providers = invocation->CapabilityProviderScope();
    if (providers.size() > std::numeric_limits<std::uint32_t>::max()) {
        SetCAbiModuleError(error, "module.command_bind_provider_overflow", "The provider scope exceeds the wire count."); return 0;
    }
    const auto command = invocation->Context->Command();
    TyeAbiCommandBindEnvironmentV2 value{};
    value.StructSize = sizeof(value); value.InterfaceVersion = TYE_ABI_COMMAND_BIND_ENVIRONMENT_VERSION;
    value.ContractHash = TYE_ABI_COMMAND_BIND_ENVIRONMENT_CONTRACT_HASH;
    value.Command = {command.Host, command.Slot, command.Generation}; value.Owner = ToCAbi(invocation->Owner);
    value.CapabilityProviderCount = static_cast<std::uint32_t>(providers.size());
    value.CapabilityProviderScopeSpecified = invocation->CapabilityProviderScopeSpecified() ? 1u : 0u;
    value.NativeContractHash = abi::CommandBindNativeContractHash;
    value.NativeContextsSize = sizeof(abi::CommandBindContextOwner); value.NativeContextsAlignment = alignof(abi::CommandBindContextOwner);
    value.NativeAccessSize = sizeof(CommandAccessDeclaration); value.NativeAccessAlignment = alignof(CommandAccessDeclaration);
    *output = value; return 1;
}

std::uint32_t TYE_ABI_CALL CopyBindProviders(void* opaque, TyeAbiGenerationOwner* output,
    std::uint32_t capacity, std::uint32_t* written, TyeAbiModuleError* error) noexcept {
    auto* invocation = ResolveCommandBind(opaque);
    if (!invocation || !written) {
        SetCAbiModuleError(error, "module.command_bind_environment_invalid", "The original current Bind is required."); return 0;
    }
    const auto providers = invocation->CapabilityProviderScope();
    if (providers.size() > capacity || (providers.size() && (!output || reinterpret_cast<std::uintptr_t>(output) % alignof(TyeAbiGenerationOwner)))) {
        SetCAbiModuleError(error, "module.command_bind_provider_output_invalid", "The caller must provide the complete provider output."); return 0;
    }
    for (std::size_t i = 0; i != providers.size(); ++i) output[i] = ToCAbi(providers[i]);
    *written = static_cast<std::uint32_t>(providers.size()); return 1;
}

std::uint32_t TYE_ABI_CALL CopyBindContexts(void* opaque, std::uint64_t contract, void* output,
    std::uint32_t bytes, std::uint32_t alignment, TyeAbiModuleError* error) noexcept {
    auto* invocation = ResolveCommandBind(opaque);
    if (!invocation || contract != abi::CommandBindNativeContractHash || !output ||
        bytes != sizeof(abi::CommandBindContextOwner) || alignment != alignof(abi::CommandBindContextOwner) ||
        reinterpret_cast<std::uintptr_t>(output) % alignof(abi::CommandBindContextOwner)) {
        SetCAbiModuleError(error, "module.command_bind_native_contract_invalid", "Native output must match this current Bind's exact C++ representation."); return 0;
    }
    auto& owner = *static_cast<abi::CommandBindContextOwner*>(output);
    if (owner || owner.use_count() != 0) { SetCAbiModuleError(error, "module.command_bind_native_output_not_empty", "A constructed empty context owner is required."); return 0; }
    owner = invocation->Contexts; return 1;
}

std::uint32_t TYE_ABI_CALL DeclareBindNativeAccess(void* opaque, std::uint64_t contract,
    const void* declaration, std::uint32_t bytes, std::uint32_t alignment, TyeAbiModuleError* error) noexcept {
    auto* invocation = ResolveCommandBind(opaque);
    if (contract == abi::CommandBindNativeCapabilityHash && invocation && declaration &&
        bytes == sizeof(CommandCapabilityDeclaration) &&
        alignment == alignof(CommandCapabilityDeclaration) &&
        reinterpret_cast<std::uintptr_t>(declaration) % alignment == 0) {
        try {
            auto result = detail::HostBuildContextAccess::DeclareCapabilityProvider(
                *invocation->Context, *static_cast<const CommandCapabilityDeclaration*>(declaration));
            if (result) return 1;
            SetCAbiModuleError(error, result.GetError().Code().data(), result.GetError().Message().data());
        } catch (...) {
            SetCAbiModuleError(error, "module.command_bind_allocation_failed",
                "The capability declaration could not be retained.");
        }
        return 0;
    }
    if (!invocation || contract != abi::CommandBindNativeContractHash || !declaration ||
        bytes != sizeof(CommandAccessDeclaration) || alignment != alignof(CommandAccessDeclaration) ||
        reinterpret_cast<std::uintptr_t>(declaration) % alignof(CommandAccessDeclaration)) {
        SetCAbiModuleError(error, "module.command_bind_native_contract_invalid", "A current Bind and exact native declaration are required."); return 0;
    }
    try {
        const auto& access = *static_cast<const CommandAccessDeclaration*>(declaration);
        if (access.Command != invocation->Context->Command() || !access.Key.IsValid() ||
            (access.Mode != CommandAccessMode::Read && access.Mode != CommandAccessMode::Write) ||
            !access.Layout.IsValid() || !access.Layout.Validate(access.Layout.Context, access.Key, access.Layout.Revision)) {
            SetCAbiModuleError(error, "module.command_bind_layout_invalid", "Layout evidence must match the original current Command and provider."); return 0;
        }
        auto declared = invocation->DeclareHostVerifiedAccess(access.Key, access.Mode, access.DebugName, access.Layout);
        if (!declared) { SetCAbiModuleError(error, declared.GetError().Code().data(), declared.GetError().Message().data()); return 0; }
        return 1;
    } catch (...) {
        SetCAbiModuleError(error, "module.command_bind_allocation_failed", "The declaration could not be retained."); return 0;
    }
}

std::uint32_t TYE_ABI_CALL CAbiDeclareCommandAccess(
    void* context,
    std::uint64_t domain,
    std::uint64_t provider,
    std::uint64_t object,
    std::uint64_t type,
    std::uint32_t mode,
    TyeAbiModuleError* error) {
    if (error != nullptr) *error = {};
    auto* invocation = ResolveCommandBind(context);
    if (invocation == nullptr || invocation->Context == nullptr || domain == 0 ||
        provider == 0 || object == 0 || type == 0 || mode > 1) {
        SetCAbiModuleError(
            error,
            "module.c_command_access_invalid",
            "The C Command supplied an invalid access declaration.");
        return 0;
    }
    try {
    auto declared = invocation->Context->DeclareAccess(
        CommandAccessKey{domain, provider, object, type},
        mode == TYE_ABI_ACCESS_WRITE ? CommandAccessMode::Write
                                     : CommandAccessMode::Read,
        "abi13-c-command");
    if (!declared) {
        SetCAbiModuleError(
            error,
            declared.GetError().Code().data(),
            declared.GetError().Message().data());
        return 0;
    }
    return 1;
    } catch (...) {
        SetCAbiModuleError(error, "module.command_bind_allocation_failed", "The declaration could not be retained."); return 0;
    }
}

std::uint32_t TYE_ABI_CALL CAbiAssociateCommandWorld(
    void* context,
    TyeAbiHandle world,
    TyeAbiModuleError* error) {
    if (error != nullptr) *error = {};
    auto* invocation = ResolveCommandBind(context);
    if (invocation == nullptr || invocation->Context == nullptr ||
        invocation->World.Index != world.Index ||
        invocation->World.Generation != world.Generation) {
        SetCAbiModuleError(
            error,
            "module.c_command_world_mismatch",
            "The C Command attempted to associate a different World.");
        return 0;
    }
    return 1;
}

} // namespace

CommandControlBindings::~CommandControlBindings() {
    for (auto token : Tokens) {
        abi::ModuleError error{};
        Host.Release(Host.Context, token, &error);
    }
}

thread_local ControlBindWindow* ControlBindWindow::Current = nullptr;

ControlBindWindow::ControlBindWindow(CommandBindInvocation& invocation,
    const HostCommandPlacementGrant* placement, CommandControlBindings& bindings)
    : Invocation(invocation), Placement(placement), Bindings(bindings),
      Declarations(detail::HostBuildContextAccess::ControlDeclarations(*invocation.Context)),
      ExecutionIdentity(HostCallbackExecutionScope::CurrentIdentity()),
      Previous(Current) {
    Current = bindings.Host.Declare ? this : nullptr;
}

ControlBindWindow::~ControlBindWindow() { Current = Previous; }

const abi::ControlAccessHostApi& ControlBindWindow::DeclarationHost() const noexcept {
    return Declarations && Declarations->ProviderIdentity == Bindings.Host.ProviderIdentity
        ? *Declarations : Bindings.Host;
}

bool CurrentControlBindWindowPlaced() noexcept {
    return ControlBindWindow::Current && ControlBindWindow::Current->IsCurrent() && ControlBindWindow::Current->Placement;
}

bool MatchesCurrentControlBindWindow(const abi::ControlAccessHostApi& host,
    ModuleGenerationOwner owner, WorldHandle world) noexcept {
    const auto* window = ControlBindWindow::Current;
    return window && window->IsCurrent() && window->Invocation.Context &&
        window->Bindings.Host.Context == host.Context &&
        window->Bindings.Host.ProviderIdentity == host.ProviderIdentity &&
        window->Invocation.Owner == owner && window->Invocation.World == world;
}

// Both C bridges normalize the bind identity before narrowing it to the
// internal identity. Plan/partition are runtime facts, never bind credentials.
bool NormalizeControlBindRequest(const TyeAbiControlAccessRequest& request,
    abi::ControlAccessRequest& output, TyeAbiModuleError* error) noexcept {
    if (request.StructSize < sizeof(request) || request.Reserved0 || !AllZero(request.Reserved) ||
        request.Scope > TYE_ABI_OBJECT_SCOPE_STATIC || request.Access > TYE_ABI_ACCESS_WRITE) {
        SetCAbiModuleError(error, "control.access_request_invalid", "A complete Control Bind request with valid scope and access is required.");
        return false;
    }
    const auto& execution = request.Execution;
    auto command = LogicalCommandId{execution.CommandHost, execution.CommandSlot, execution.CommandGeneration};
    const auto* window = ControlBindWindow::Current;
    const bool omitted = !command.Host && !command.Slot && !command.Generation;
    if (window && !window->IsCurrent()) {
        SetCAbiModuleError(error, "control.binding_identity_mismatch", "The original Command Bind execution window is not current.");
        return false;
    }
    if (execution.ExecutionSet || execution.Epoch || execution.PlanGeneration || execution.Partition ||
        (window && !omitted && command != window->Invocation.Context->Command())) {
        SetCAbiModuleError(error, "control.binding_identity_mismatch", "Command identity must match the actual Host Bind window and contain no runtime identity.");
        return false;
    }
    if (window && omitted) command = window->Invocation.Context->Command();
    if (!command.IsValid()) {
        SetCAbiModuleError(error, "control.binding_identity_mismatch", "A Control declaration requires a complete Command binding identity.");
        return false;
    }
    output = {sizeof(output), static_cast<abi::ObjectScope>(request.Scope),
        static_cast<abi::AccessMode>(request.Access), 0, request.Type,
        {request.World.Index, request.World.Generation}, request.InterfaceVersion, request.InterfaceSize,
        request.ContractHash, {0, 0, command.Host, command.Slot, command.Generation}};
    return true;
}

namespace {

std::uint32_t TYE_ABI_CALL CAbiBindControl(
    void* context,
    const TyeAbiControlAccessRequest* request,
    TyeAbiOpaqueHandle* output,
    TyeAbiGenerationOwner* owner,
    TyeAbiModuleError* error) {
    if (output) *output = {}; if (owner) *owner = {};
    auto* window = ControlBindWindow::Current;
    if (!window || !window->IsCurrent() || ResolveCommandBind(context) != &window->Invocation || !request || !output || !owner || !window->Bindings.Host.Declare) return 0;
    abi::ControlAccessRequest value{};
    if (!NormalizeControlBindRequest(*request, value, error)) return 0;
    abi::ControlAccessToken token{}; abi::ModuleError converted{}; ModuleGenerationOwner provider{};
    auto& host = window->Bindings.Host;
    if (!host.Declare(host.Context, &value, &token, &converted)) {
        SetCAbiModuleError(error, converted.Code, converted.Message); return 0;
    }
    if (!host.QueryOwner(host.Context, token, &provider, &converted)) {
        host.Release(host.Context, token, &converted); return 0;
    }
    *output = EncodeControlToken(token);
    *owner = ToCAbi(provider); return 1;
}

std::uint32_t TYE_ABI_CALL CAbiBindResourceUnavailable(
    void*,
    const TyeAbiResourceRequest*,
    TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    SetCAbiModuleError(
        error,
        "module.c_command_resource_bridge_unavailable",
        "The C Command Resource bridge is not available for this host.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CAbiBindCapabilityUnavailable(
    void*,
    std::uint64_t,
    std::uint32_t,
    std::uint32_t,
    std::uint64_t,
    TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    SetCAbiModuleError(
        error,
        "module.c_command_capability_bridge_unavailable",
        "The C Command Capability bridge is not available for this host.");
    return 0;
}

struct CAbiCommandRunInvocation final {
    CommandRunContext* Context = nullptr;
    abi::ControlAccessHostApi Controls{};
    HostCallbackRequestWindow Requests;
};

CAbiCommandRunInvocation* ResolveCommandRun(void* opaque) noexcept {
    auto* callback = HostCallbackContext<CAbiCommandRunInvocation>::Resolve(opaque);
    return callback && callback->Requests.IsOpen() ? callback : nullptr;
}

std::uint32_t TYE_ABI_CALL CAbiResolveControl(
    void* opaque,
    TyeAbiOpaqueHandle token,
    TyeAbiControlAccessView* output,
    TyeAbiModuleError* error) {
    if (output) *output = {};
    auto* invocation = ResolveCommandRun(opaque);
    if (!invocation || !invocation->Context || !output || !invocation->Controls.Resolve) return 0;
    auto execution = invocation->Context->Execution(); abi::ModuleError converted{};
    abi::ControlAccessView view{}; view.StructSize = sizeof(view);
    if (!invocation->Controls.Resolve(invocation->Controls.Context,
        {token.Index, token.Provider}, &execution, &view, &converted)) {
        SetCAbiModuleError(error, converted.Code, converted.Message); return 0;
    }
    *output = {sizeof(*output), 0, EncodeControlToken(view.Token), ToCAbi(view.Owner),
        view.Interface, view.Instance, view.InterfaceVersion, view.InterfaceSize, view.ContractHash};
    return 1;
}

std::uint32_t TYE_ABI_CALL CAbiResolveResourceUnavailable(
    void*,
    TyeAbiOpaqueHandle,
    TyeAbiResourceView*,
    TyeAbiModuleError* error) {
    SetCAbiModuleError(
        error,
        "module.c_command_resource_bridge_unavailable",
        "The C Command Resource bridge is not available for this host.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CAbiResolveCapabilityUnavailable(
    void*,
    TyeAbiOpaqueHandle,
    const void**,
    std::uint32_t*,
    std::uint64_t*,
    TyeAbiModuleError* error) {
    SetCAbiModuleError(
        error,
        "module.c_command_capability_bridge_unavailable",
        "The C Command Capability bridge is not available for this host.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CAbiReleaseBorrow(
    void* opaque, TyeAbiOpaqueHandle token, TyeAbiModuleError* error) {
    auto* invocation = ResolveCommandRun(opaque);
    if (!invocation || !invocation->Controls.Release) return 0;
    abi::ModuleError converted{};
    auto accepted = invocation->Controls.Release(invocation->Controls.Context, {token.Index, token.Provider}, &converted);
    if (!accepted) SetCAbiModuleError(error, converted.Code, converted.Message);
    return accepted;
}

} // namespace

void CAbiPersistentCommand::Bind(CommandBindContext& context) noexcept {
    if (!BindCallback) return;
    if (Placement && !Placement->CurrentOwner()) {
        DispatchLocationCommandBind(*this, context);
        return;
    }
    std::shared_ptr<LocationDirectory::WorkTicket> ticket;
    if (Placement) {
        auto admitted = Placement->Begin();
        if (!admitted) { context.Reject(admitted.GetError().Code(), admitted.GetError().Message()); return; }
        ticket = std::move(admitted).Value();
    }
    BindCurrent(context);
    if (Placement) {
        auto finished = Placement->Finish(ticket, context.Diagnostics().empty());
        if (!finished) context.Reject(finished.GetError().Code(), finished.GetError().Message());
    }
}

void CAbiPersistentCommand::BindCurrent(CommandBindContext& context, ResourceLoadCancellation* cancellation) noexcept {
    if (BindCallback == nullptr) return;
    const auto object = ObjectLifetime == nullptr
                            ? std::shared_ptr<void>{}
                            : ObjectLifetime->Acquire();
    if (object == nullptr) {
        context.Reject(
            "module.c_command_bind_failed",
            "A C ABI Command outlived its retired Control object.");
        return;
    }
    CommandBindInvocation invocation{
        &context,
        Owner,
        World,
        context.Contexts(),
    };
    const auto callbackIdentity = AllocateHostInvocationIdentity();
    if (!callbackIdentity) { context.Reject("module.c_command_identity_exhausted", "Command callback identities are exhausted."); return; }
    HostCallbackContext<CommandBindInvocation> callback(invocation, callbackIdentity);
    TyeAbiCommandBindHostApi host{};
    host.StructSize = sizeof(host);
    host.InterfaceVersion = TYE_ABI_COMMAND_BIND_HOST_VERSION;
    host.ContractHash = TYE_ABI_COMMAND_BIND_HOST_CONTRACT_HASH;
    host.Context = callback.Context();
    host.DeclareAccess = &CAbiDeclareCommandAccess;
    host.AssociateWorld = &CAbiAssociateCommandWorld;
    host.BindControl = &CAbiBindControl;
    host.BindResource = &CAbiBindResourceUnavailable;
    host.BindCapability = &CAbiBindCapabilityUnavailable;
    host.GetEnvironment = &GetBindEnvironment;
    host.CopyCapabilityProviders = &CopyBindProviders;
    host.CopyNativeContexts = &CopyBindContexts;
    host.DeclareNativeAccess = &DeclareBindNativeAccess;
    host.Extensions = MakeCAbiHostExtensionQuery(
        TYE_ABI_HOST_SCOPE_COMMAND_BIND, &invocation, false);
    ResourceLoadInvocation loadInvocation{Loads.get(), TYE_ABI_HOST_SCOPE_COMMAND_BIND,
        host.Extensions, &Loads, Resources, Owner, context.Command(), CodeLifetime};
    loadInvocation.ConfigurationAuthority = ConfigurationAuthority;
    loadInvocation.Cancellation = cancellation;
    loadInvocation.CallbackRequests = &invocation.Requests;
    HostCallbackContext<ResourceLoadInvocation> loadCallback(loadInvocation, callbackIdentity);
    host.Extensions = MakeResourceLoadExtensionQuery(loadInvocation);
    AccessBindInvocation accessInvocation(AccessDirectory ? &*AccessDirectory : nullptr,
        context, loadInvocation, Owner, AccessGrant, host.Extensions);
    host.Extensions = accessInvocation.QueryApi();
    TyeAbiModuleError error{};
    try { ControlBindings = std::make_shared<CommandControlBindings>(); ControlBindings->Host = Controls; }
    catch (...) { context.Reject("control.binding_allocation", "Cannot retain Control binding ownership."); return; }
    std::uint32_t accepted = 0;
    try {
        ControlBindWindow controlWindow(invocation, Placement.get(), *ControlBindings);
        accepted = BindCallback(Context, &host, &error);
    } catch (...) {
        SetCAbiModuleError(&error, "control.binding_callback_failed", "The Command Bind callback threw.");
    }
    invocation.Requests.Close();
    accessInvocation.Finish();
    if (accepted == 0) {
        ControlBindings.reset();
        if (Loads) Loads->Cancel();
        auto code = ReadModuleText(
            error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
        auto message = ReadModuleText(
            error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
        context.Reject(
            code.empty() ? "module.c_command_bind_failed" : std::move(code),
            message.empty()
                ? "A C ABI Command rejected its Host binding context."
                : std::move(message));
        return;
    }
    if (Loads) {
        try {
            auto prepared = Loads->Prepare();
            if (!prepared) {
                Loads->Cancel();
                context.Reject(prepared.GetError().Code(), prepared.GetError().Message());
                return;
            }
            for (const auto& access : Loads->Accesses()) {
                auto declared = invocation.DeclareHostVerifiedAccess(access.Key, access.Mode, access.DebugName, access.Layout);
                if (!declared) {
                    Loads->Cancel();
                    context.Reject(declared.GetError().Code(), declared.GetError().Message());
                    return;
                }
            }
        } catch (...) {
            Loads->Cancel();
            context.Reject("resource.load_preparation_failed", "The candidate resource preparation failed.");
        }
    }
}

CommandResult CAbiPersistentCommand::Run(CommandRunContext& context) noexcept {
    if (RunCallback == nullptr) {
        return CommandResult::Fatal(
            "module.c_command_run_missing",
            "A C ABI Command lost its Run callback.");
    }
    const auto object = ObjectLifetime == nullptr
                            ? std::shared_ptr<void>{}
                            : ObjectLifetime->Acquire();
    if (object == nullptr) {
        return CommandResult::Fatal(
            "module.c_command_run_after_retirement",
            "A C ABI Command was invoked after its Control object retired.");
    }
    try {
        CAbiCommandRunInvocation invocation{&context, Controls};
        // These are two views of the original Executor callback, so Resource
        // and Run wrappers share its one-shot frame rather than hiding it.
        const auto original = CurrentCommandCallbackEvidence();
        const auto callbackIdentity = original.Context == &context ?
            HostCallbackExecutionScope::CurrentIdentity() : AllocateHostInvocationIdentity();
        if (!callbackIdentity) return CommandResult::Fatal(
            "module.c_command_identity_exhausted", "Command callback identities are exhausted.");
        HostCallbackContext<CAbiCommandRunInvocation> runCallback(invocation, callbackIdentity);
        TyeAbiCommandRunHostApi host{};
        host.StructSize = sizeof(host);
        host.InterfaceVersion = TYE_ABI_COMMAND_RUN_HOST_VERSION;
        host.ContractHash = TYE_ABI_COMMAND_RUN_HOST_CONTRACT_HASH;
        host.Context = runCallback.Context();
        host.Execution = ToCAbi(context);
        host.ResolveControl = &CAbiResolveControl;
        host.ResolveResource = &CAbiResolveResourceUnavailable;
        host.ResolveCapability = &CAbiResolveCapabilityUnavailable;
        host.ReleaseBorrow = &CAbiReleaseBorrow;
        host.Extensions = MakeCAbiHostExtensionQuery(
            TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
        ResourceLoadInvocation loadInvocation{Loads.get(), TYE_ABI_HOST_SCOPE_COMMAND_RUN,
            host.Extensions, nullptr, Resources, Owner, context.Command(), CodeLifetime, context.Execution()};
        loadInvocation.CallbackRequests = &invocation.Requests;
        HostCallbackContext<ResourceLoadInvocation> loadCallback(loadInvocation, callbackIdentity);
        host.Extensions = MakeResourceLoadExtensionQuery(loadInvocation);
        const auto result = [&] {
            struct CloseRequests final {
                CAbiCommandRunInvocation& Invocation;
                CommandRunContext& Context;
                ~CloseRequests() {
                    Invocation.Requests.Close();
                    CloseCommandCallbackRequests(Context);
                }
            } close{invocation, context};
            return RunCallback(Context, &host);
        }();
        if (result.StructSize < sizeof(result) ||
            !AllZero(result.Reserved) || result.Status > TYE_ABI_COMMAND_FAILURE ||
            result.Severity > static_cast<std::uint32_t>(Severity::CoreFatal) ||
            result.FailureImpact >
                static_cast<std::uint32_t>(CommandFailureImpact::StopScheduler)) {
            return CommandResult::Fatal(
                "module.c_command_result_invalid",
                "A C ABI Command returned an invalid result record.");
        }
        if (result.Status == TYE_ABI_COMMAND_SUCCESS) {
            return CommandResult::Success();
        }
        if (result.Status == TYE_ABI_COMMAND_WAITING) {
            return CommandResult::Failure(
                Severity::RecoverableError,
                "module.c_command_waiting_unsupported",
                "A C ABI Command may wait only through a compiled Trigger activation.");
        }
        auto code = CopyCAbiText(
            result.Code,
            "module.c_command_result_invalid",
            "A failed C ABI Command requires a valid error code.");
        auto message = CopyCAbiText(
            result.Message,
            "module.c_command_result_invalid",
            "A failed C ABI Command requires a valid message.",
            true);
        if (!code || !message) {
            return CommandResult::Fatal(
                "module.c_command_result_invalid",
                "A C ABI Command returned invalid result text.");
        }
        return CommandResult{
            false,
            static_cast<Severity>(result.Severity),
            static_cast<CommandFailureImpact>(result.FailureImpact),
            std::move(code).Value(),
            std::move(message).Value(),
        };
    } catch (...) {
        return CommandResult::Fatal(
            "module.c_command_bridge_failed",
            "Core could not translate a C ABI Command result.");
    }
}

void RegisterCAbiObjectLifetimeCell(ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<CAbiObjectLifetimeCell>& cell) {
    CAbiObjectLifetimeRegistry::Instance().Register(owner, world, cell);
}

void ReleaseCAbiObjectLifetimeCells(ModuleGenerationOwner owner, WorldHandle world) noexcept {
    CAbiObjectLifetimeRegistry::Instance().Release(owner, world);
}

void ReleaseCAbiObjectLifetimeCells(ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<void>& object) noexcept {
    CAbiObjectLifetimeRegistry::Instance().ReleaseObject(owner, world, object);
}

void PruneCAbiObjectLifetimeCells() noexcept {
    CAbiObjectLifetimeRegistry::Instance().Prune();
}

} // namespace tye
