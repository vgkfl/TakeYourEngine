#ifndef TYE_CORE_MODULE_MANAGER_BASE_MODULE_BINARY_API_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_MODULE_BINARY_API_HPP

// Retired native definitions, excluded from public build/install facades.
// Use RuntimeModuleHostApi.hpp for SDK values; the production load entry uses
// ModuleProtocolCApi.h's C bootstrap/Root15, never LoadModuleFunction below.

#include <cstddef>
#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Interface/tye/diagnostic/DiagnosticHostApi.hpp>
#include <ModuleManager/include/Interface/tye/module/ModuleError.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>

namespace tye::abi {

inline constexpr std::uint32_t ModuleAbiVersion = 15;
inline constexpr const char* ModuleEntryPoint = TYE_MODULE_ENTRY_POINT;

struct StateWriter {
    void* UserData = nullptr;
    std::uint32_t (*Write)(
        void* userData,
        const void* data,
        std::size_t size) noexcept = nullptr;
};

struct StateReader {
    const void* Data = nullptr;
    std::size_t Size = 0;
};

using CaptureModuleInstanceStateFunction = std::uint32_t (*)(
    const void* instance,
    StateWriter* writer,
    ModuleError* outError) noexcept;
using RestoreModuleInstanceStateFunction = std::uint32_t (*)(
    void* instance,
    const StateReader* reader,
    ModuleError* outError) noexcept;

struct ResourceIdentity {
    std::uint32_t Index = Handle<struct ResourceIdentityTag>::InvalidIndex;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<struct ResourceIdentityTag>::InvalidIndex &&
               Generation != 0;
    }

    friend constexpr bool operator==(
        const ResourceIdentity&,
        const ResourceIdentity&) = default;
};

struct ResourceBindingView {
    std::uint64_t Token = 0;
    ModuleGenerationOwner Owner;
    std::uint32_t Present = 0;
};

enum class AccessMode : std::uint8_t {
    Read,
    Write,
};

enum class ObjectScope : std::uint8_t {
    World,
    Static,
};

enum ControlAccessFlags : std::uint8_t {
    ControlAccessNone = 0,
    ControlAccessRead = 1u << 0u,
    ControlAccessWrite = 1u << 1u,
};

struct ExecutionContextIdentity {
    std::uint64_t ExecutionSet = 0;
    std::uint64_t Epoch = 0;
    std::uint64_t CommandHost = 0;
    std::uint32_t CommandSlot = 0;
    std::uint32_t CommandGeneration = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return ExecutionSet != 0 && Epoch != 0 && CommandHost != 0 &&
               CommandGeneration != 0;
    }

    friend constexpr bool operator==(
        const ExecutionContextIdentity&,
        const ExecutionContextIdentity&) = default;
};

struct ControlAccessToken {
    std::uint64_t Id = 0;
    std::uint64_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Id != 0 && Generation != 0;
    }

    friend constexpr bool operator==(
        const ControlAccessToken&,
        const ControlAccessToken&) = default;
};

struct ControlAccessRequest {
    std::uint32_t StructSize = 0;
    ObjectScope Scope = ObjectScope::World;
    AccessMode Access = AccessMode::Read;
    std::uint16_t Reserved0 = 0;
    TypeId Type = 0;
    WorldHandle World;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t InterfaceSize = 0;
    std::uint64_t ContractHash = 0;
    ExecutionContextIdentity Execution;
};

struct ControlAccessView {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    ControlAccessToken Token;
    ModuleGenerationOwner Owner;
    const void* Interface = nullptr;
    void* Instance = nullptr;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t InterfaceSize = 0;
    std::uint64_t ContractHash = 0;
};

inline constexpr std::uint32_t ControlAccessHostApiVersion = 1;

struct ControlAccessHostApi {
    std::uint32_t StructSize = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint64_t ProviderIdentity = 0;
    void* Context = nullptr;
    std::uint32_t (*Declare)(
        void* context,
        const ControlAccessRequest* request,
        ControlAccessToken* outToken,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Resolve)(
        void* context,
        ControlAccessToken token,
        const ExecutionContextIdentity* execution,
        ControlAccessView* outView,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Release)(
        void* context,
        ControlAccessToken token,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*QueryOwner)(
        void* context,
        ControlAccessToken token,
        ModuleGenerationOwner* outOwner,
        ModuleError* outError) noexcept = nullptr;
    void (*EndExecution)(
        void* context,
        const ExecutionContextIdentity* execution) noexcept = nullptr;
    std::uint64_t Reserved[2]{};
};

struct ResourceLeaseToken {
    std::uint64_t Id = 0;
    std::uint64_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Id != 0 && Generation != 0;
    }

    friend constexpr bool operator==(
        const ResourceLeaseToken&,
        const ResourceLeaseToken&) = default;
};

struct ResourceLeaseRequest {
    std::uint32_t StructSize = 0;
    AccessMode Access = AccessMode::Read;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    TypeId Type = 0;
    ResourceIdentity Resource;
    std::uint64_t ExpectedPayloadRevision = 0;
    std::uint32_t PayloadSize = 0;
    std::uint32_t PayloadAlignment = 0;
    ExecutionContextIdentity Execution;
};

struct ResourceAccessBindingView {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    ResourceLeaseToken Token;
    std::uint64_t LayoutRevision = 0;
    void* LayoutContext = nullptr;
    std::uint32_t (*ValidateLayout)(
        const void* context,
        std::uint64_t expectedRevision) noexcept = nullptr;
    std::uint32_t (*TryClaimLayout)(
        void* context,
        std::uint64_t expectedRevision) noexcept = nullptr;
    void (*ReleaseLayoutClaim)(void* context) noexcept = nullptr;
    std::uint64_t Reserved1 = 0;
};

struct ResourcePayloadView {
    std::uint32_t StructSize = 0;
    AccessMode Access = AccessMode::Read;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    TypeId Type = 0;
    ResourceLeaseToken Token;
    ResourceIdentity Resource;
    ModuleGenerationOwner Owner;
    const void* Payload = nullptr;
    std::uint64_t PayloadRevision = 0;
    std::uint32_t PayloadSize = 0;
    std::uint32_t PayloadAlignment = 0;
    std::uint64_t Reserved2 = 0;
};

inline constexpr std::uint32_t ResourceLeaseHostApiVersion = 1;

struct ResourceLeaseHostApi {
    std::uint32_t StructSize = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint64_t ProviderIdentity = 0;
    void* Context = nullptr;
    std::uint32_t (*Declare)(
        void* context,
        const ResourceLeaseRequest* request,
        ResourceAccessBindingView* outBinding,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Borrow)(
        void* context,
        ResourceLeaseToken binding,
        const ResourceLeaseRequest* request,
        ResourcePayloadView* outView,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Release)(
        void* context,
        ResourceLeaseToken token,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Query)(
        void* context,
        ResourceLeaseToken token,
        ResourcePayloadView* outView,
        ModuleError* outError) noexcept = nullptr;
    void (*EndExecution)(
        void* context,
        const ExecutionContextIdentity* execution) noexcept = nullptr;
    std::uint64_t Reserved[1]{};
};

struct HostPortIdentity {
    std::uint32_t Index = Handle<struct HostPortIdentityTag>::InvalidIndex;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != Handle<struct HostPortIdentityTag>::InvalidIndex &&
               Generation != 0;
    }

    friend constexpr bool operator==(
        const HostPortIdentity&,
        const HostPortIdentity&) = default;
};

struct HostPortConnectionIdentity {
    std::uint32_t Index =
        Handle<struct HostPortConnectionIdentityTag>::InvalidIndex;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index !=
                   Handle<struct HostPortConnectionIdentityTag>::InvalidIndex &&
               Generation != 0;
    }

    friend constexpr bool operator==(
        const HostPortConnectionIdentity&,
        const HostPortConnectionIdentity&) = default;
};

struct HostPortRegistrationRequest {
    std::uint32_t StructSize = 0;
    ObjectScope Scope = ObjectScope::World;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    TypeId Port = 0;
    TypeId ProviderObject = 0;
    WorldHandle World;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
    ModuleGenerationOwner ProviderOwner;
};

struct HostPortConnectionRequest {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    TypeId Port = 0;
    ObjectScope Scope = ObjectScope::World;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    WorldHandle World;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
    ModuleGenerationOwner ConsumerOwner;
};

inline constexpr std::uint32_t HostPortHostApiVersion = 1;

struct HostPortHostApi {
    std::uint32_t StructSize = 0;
    std::uint32_t InterfaceVersion = 0;
    void* Context = nullptr;
    std::uint32_t (*Register)(
        void* context,
        const HostPortRegistrationRequest* request,
        HostPortIdentity* outPort,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Unregister)(
        void* context,
        HostPortIdentity port,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Connect)(
        void* context,
        const HostPortConnectionRequest* request,
        HostPortConnectionIdentity* outConnection,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Disconnect)(
        void* context,
        HostPortConnectionIdentity connection,
        ModuleError* outError) noexcept = nullptr;
    std::uint64_t Reserved[4]{};
};

struct WorldLauncherBindingIdentity {
    std::uint32_t Index =
        Handle<struct WorldLauncherBindingIdentityTag>::InvalidIndex;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index !=
                   Handle<struct WorldLauncherBindingIdentityTag>::InvalidIndex &&
               Generation != 0;
    }

    friend constexpr bool operator==(
        const WorldLauncherBindingIdentity&,
        const WorldLauncherBindingIdentity&) = default;
};

enum class LauncherActivation : std::uint8_t {
    OnDemand,
    AlwaysActive,
};

enum class LauncherBindingPolicy : std::uint8_t {
    Required,
    Optional,
};

enum class LauncherBindingState : std::uint8_t {
    Reserved,
    Preparing,
    Ready,
    Active,
    Paused,
    Quiescing,
    Retired,
    Cancelled,
};

struct WorldLauncherBindingView {
    std::uint32_t StructSize = 0;
    LauncherActivation Activation = LauncherActivation::OnDemand;
    LauncherBindingPolicy Policy = LauncherBindingPolicy::Required;
    LauncherBindingState State = LauncherBindingState::Reserved;
    std::uint8_t Reserved0 = 0;
    WorldLauncherBindingIdentity Binding;
    std::uint64_t Revision = 0;
    WorldHandle World;
    TypeId Launcher = 0;
    TypeId Control = 0;
    ModuleGenerationOwner Owner;
    HostPortIdentity Port;
    std::uint32_t Reserved1 = 0;
};

struct LauncherBindingContext {
    std::uint32_t StructSize = 0;
    std::uint32_t InterfaceVersion = 0;
    WorldLauncherBindingView Binding;
    HostPortHostApi Ports;
    std::uint64_t Reserved[4]{};
};

inline constexpr std::uint32_t LauncherBindingContextVersion = 1;

struct ResourceHostApi {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    void* Context = nullptr;
    std::uint32_t (*Allocate)(
        void* context,
        TypeId type,
        ResourceIdentity* outHandle,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*Release)(
        void* context,
        TypeId type,
        ResourceIdentity handle,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*RetainForReload)(
        void* context,
        TypeId type,
        ResourceIdentity handle,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*IsActive)(
        void* context,
        TypeId type,
        ResourceIdentity handle) noexcept = nullptr;
    std::uint32_t (*PrepareBinding)(
        void* context,
        TypeId type,
        ResourceIdentity handle,
        std::uint64_t token,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*CommitBinding)(
        void* context,
        TypeId type,
        ResourceIdentity handle,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*RollbackBinding)(
        void* context,
        TypeId type,
        ResourceIdentity handle,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*GetRevision)(
        void* context,
        TypeId type,
        ResourceIdentity handle,
        std::uint64_t* outRevision,
        ModuleError* outError) noexcept = nullptr;
    std::uint32_t (*ReadBinding)(
        void* context,
        TypeId type,
        ResourceIdentity handle,
        ResourceBindingView* outBinding,
        ModuleError* outError) noexcept = nullptr;
    ResourceLeaseHostApi Leases;
};

struct ModuleLoadHostContext {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    ModuleGenerationOwner Owner;
    ResourceHostApi Resources;
    ControlAccessHostApi Controls;
    HostPortHostApi Ports;
    DiagnosticHostApi Diagnostics;
};

struct ModuleBinaryApi {
    std::uint32_t AbiVersion = 0;
    std::uint32_t StructSize = 0;
    std::uint64_t BuildId = 0;
    std::uint64_t InterfaceId = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t InterfaceSize = 0;
    const void* Interface = nullptr;
    void* Instance = nullptr;
    // Destroy must synchronously stop and join every thread created by this
    // module generation. After it returns, no generation code may execute and
    // no saved host API may be used.
    void (*Destroy)(void* instance) noexcept = nullptr;
    CaptureModuleInstanceStateFunction CaptureInstanceState = nullptr;
    RestoreModuleInstanceStateFunction RestoreInstanceState = nullptr;
};

using LoadModuleFunction = std::uint32_t (*)(
    std::uint32_t hostAbiVersion,
    const ModuleLoadHostContext* host,
    ModuleBinaryApi* outApi,
    ModuleError* outError) noexcept;

}  // namespace tye::abi

#endif  // TYE_CORE_MODULE_MANAGER_BASE_MODULE_BINARY_API_HPP
