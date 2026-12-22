#pragma once

#include "WorldObjectHostPrivate.hpp"

#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>
#include <WorldManager/include/coreOnly/tye/world/LocationObjectConstruction.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/HostBuildContextAccess.hpp>

#include <atomic>
#include <mutex>
#include <optional>
#include <vector>

namespace tye {

// Core-owned original Bind state. SDK code receives only authenticated value
// copies and declaration operations, never this mutable invocation.
struct CommandBindInvocation final {
    CommandBindContext* Context = nullptr;
    ModuleGenerationOwner Owner;
    WorldHandle World;
    std::shared_ptr<const CommandContextTable> Contexts;
    HostCallbackRequestWindow Requests;
    Result<void> DeclareControlProvider(TypeId type, ModuleGenerationOwner owner, std::uint64_t hash) const {
        return detail::HostBuildContextAccess::DeclareControlProvider(*Context, type, owner, hash);
    }
    std::span<const ModuleGenerationOwner> CapabilityProviderScope() const noexcept { return detail::HostBuildContextAccess::Providers(*Context); }
    bool CapabilityProviderScopeSpecified() const noexcept { return detail::HostBuildContextAccess::ProvidersSpecified(*Context); }
    Result<void> DeclareHostVerifiedAccess(CommandAccessKey key, CommandAccessMode mode,
        std::string debugName, CommandAccessLayoutEvidence layout) const {
        return detail::HostBuildContextAccess::DeclareVerifiedAccess(*Context, key, mode, std::move(debugName), std::move(layout));
    }
};

struct CAbiObjectLifetimeCell final {
    explicit CAbiObjectLifetimeCell(std::shared_ptr<void> value)
        : Value(std::move(value)) {}

    ~CAbiObjectLifetimeCell() {
        // This is only a cleanup hint. The independent flag can outlive the
        // registry during static teardown and never pins module code or data.
        if (ExpirationNotice) ExpirationNotice->store(true, std::memory_order_release);
    }

    [[nodiscard]] std::shared_ptr<void> Acquire() const noexcept {
        std::scoped_lock lock(Mutex);
        return Value;
    }

    void Release() noexcept {
        std::shared_ptr<void> retired;
        {
            std::scoped_lock lock(Mutex);
            retired = std::move(Value);
        }
        // The last value can run a module destructor that queries this cell.
        // Close acquisition under the mutex, then run that destructor outside.
    }

    mutable std::mutex Mutex;
    std::shared_ptr<void> Value;
    std::shared_ptr<std::atomic_bool> ExpirationNotice;
};

void RegisterCAbiObjectLifetimeCell(ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<CAbiObjectLifetimeCell>& cell);
void ReleaseCAbiObjectLifetimeCells(ModuleGenerationOwner owner, WorldHandle world = {}) noexcept;
// Exact prepared retirement identity; an empty World denotes Static here.
// The strong object keeps module destruction outside the registry operation.
void ReleaseCAbiObjectLifetimeCells(ModuleGenerationOwner owner, WorldHandle world,
    const std::shared_ptr<void>& object) noexcept;
void PruneCAbiObjectLifetimeCells() noexcept;

struct CommandControlBindings final {
    abi::ControlAccessHostApi Host{};
    std::vector<abi::ControlAccessToken> Tokens;
    ~CommandControlBindings();
};

struct ControlBindWindow final {
    CommandBindInvocation& Invocation;
    const HostCommandPlacementGrant* Placement;
    CommandControlBindings& Bindings;
    const abi::ControlAccessHostApi* Declarations;
    const std::uint64_t ExecutionIdentity;
    ControlBindWindow* Previous;
    static thread_local ControlBindWindow* Current;

    ControlBindWindow(CommandBindInvocation& invocation,
        const HostCommandPlacementGrant* placement, CommandControlBindings& bindings);
    ~ControlBindWindow();
    const abi::ControlAccessHostApi& DeclarationHost() const noexcept;
    bool IsCurrent() const noexcept {
        return Invocation.Requests.IsOpen() && ExecutionIdentity && HostCallbackExecutionScope::CurrentIdentity() == ExecutionIdentity;
    }
};

struct CAbiPersistentCommand final {
    void* Context = nullptr;
    std::uint32_t (TYE_ABI_CALL *BindCallback)(
        void*, const TyeAbiCommandBindHostApi*, TyeAbiModuleError*) = nullptr;
    TyeAbiCommandResult (TYE_ABI_CALL *RunCallback)(
        void*, const TyeAbiCommandRunHostApi*) = nullptr;
    ModuleGenerationOwner Owner;
    WorldHandle World;
    std::shared_ptr<const CommandContextTable> Contexts;
    std::shared_ptr<CAbiObjectLifetimeCell> ObjectLifetime;
    std::shared_ptr<const void> CodeLifetime;
    abi::ResourceHostApi Resources{};
    std::shared_ptr<ResourceLoadScope> Loads;
    std::shared_ptr<const ResourceConfigurationAuthority> ConfigurationAuthority;
    std::optional<AccessRegistry> AccessDirectory;
    AsyncRuntimeGrant AccessGrant;
    std::shared_ptr<const HostCommandPlacementGrant> Placement;
    abi::ControlAccessHostApi Controls{};
    std::shared_ptr<CommandControlBindings> ControlBindings;
    std::shared_ptr<const void> BindingInstance;

    void Bind(CommandBindContext& context) noexcept;
    void BindCurrent(CommandBindContext& context,
        ResourceLoadCancellation* cancellation = nullptr) noexcept;
    CommandResult Run(CommandRunContext& context) noexcept;
};

void DispatchLocationCommandBind(CAbiPersistentCommand& command,
    CommandBindContext& context) noexcept;

} // namespace tye
