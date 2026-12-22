#ifndef TYE_MODULE_RUNTIME_MODULE_HOST_API_HPP
#define TYE_MODULE_RUNTIME_MODULE_HOST_API_HPP

// Public C++ value contract used by SDK convenience wrappers. The binary
// module entry point is RuntimeModuleCApi.h; legacy load/result types live in
// the coreOnly host contract.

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

using CaptureModuleInstanceStateFunction = std::uint32_t (*) (
    const void* instance,
    StateWriter* writer,
    ModuleError* outError) noexcept;
using RestoreModuleInstanceStateFunction = std::uint32_t (*) (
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

struct ResourceBindingView final {
    std::uint64_t Token = 0;
    ModuleGenerationOwner Owner;
    std::uint32_t Present = 0;
};

enum class AccessMode : std::uint8_t { Read, Write };

enum class ObjectScope : std::uint8_t { World, Static };

enum ControlAccessFlags : std::uint8_t {
    ControlAccessNone = 0,
    ControlAccessRead = 1u << 0u,
    ControlAccessWrite = 1u << 1u,
};

struct ExecutionContextIdentity final {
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

struct ControlAccessToken final {
    std::uint64_t Id = 0;
    std::uint64_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Id != 0 && Generation != 0;
    }

    friend constexpr bool operator==(
        const ControlAccessToken&,
        const ControlAccessToken&) = default;
};

struct ControlAccessRequest final {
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

[[nodiscard]] inline bool HasValidControlAccessRequestHeader(const ControlAccessRequest* request) noexcept {
    return request && request->StructSize >= sizeof(*request) && request->Reserved0 == 0 &&
        static_cast<std::uint8_t>(request->Scope) <= static_cast<std::uint8_t>(ObjectScope::Static) &&
        static_cast<std::uint8_t>(request->Access) <= static_cast<std::uint8_t>(AccessMode::Write);
}

struct ControlAccessView final {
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

struct ControlAccessHostApi final {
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

struct ResourceLeaseToken final {
    std::uint64_t Id = 0;
    std::uint64_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Id != 0 && Generation != 0;
    }

    friend constexpr bool operator==(
        const ResourceLeaseToken&,
        const ResourceLeaseToken&) = default;
};

// The Resource domain carries the complete Id in the two opaque words. Mixing
// its high word with the provider's low word preserves the old 32-bit Id form.
// Provider carries the original full-width native generation/provider identity.
[[nodiscard]] constexpr TyeAbiOpaqueHandle EncodeResourceLeaseToken(ResourceLeaseToken token) noexcept {
    return {static_cast<std::uint32_t>(token.Id),
        static_cast<std::uint32_t>(token.Id >> 32u) ^ static_cast<std::uint32_t>(token.Generation), token.Generation};
}

[[nodiscard]] constexpr ResourceLeaseToken DecodeResourceLeaseToken(TyeAbiOpaqueHandle token) noexcept {
    return {std::uint64_t{token.Index} |
        (std::uint64_t{token.Generation ^ static_cast<std::uint32_t>(token.Provider)} << 32u), token.Provider};
}

struct ResourceLeaseRequest final {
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

// Adapters must validate the original header before reading/converting its
// remaining fields. Resource identity, layout and authority stay with the owner.
[[nodiscard]] inline bool HasValidResourceLeaseRequestHeader(const ResourceLeaseRequest* request) noexcept {
    return request && request->StructSize >= sizeof(*request) &&
        request->Reserved0 == 0 && request->Reserved1 == 0 &&
        static_cast<std::uint8_t>(request->Access) <= static_cast<std::uint8_t>(AccessMode::Write);
}
[[nodiscard]] inline bool HasValidResourceLeaseRequestHeader(const TyeAbiResourceRequest* request) noexcept {
    return request && request->StructSize >= sizeof(*request) &&
        request->Reserved0 == 0 && request->Reserved1 == 0 &&
        request->Access <= TYE_ABI_ACCESS_WRITE &&
        request->Reserved[0] == 0 && request->Reserved[1] == 0;
}

struct ResourceAccessBindingView final {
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

struct ResourcePayloadView final {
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

struct ResourceLeaseHostApi final {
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

struct HostPortIdentity final {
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

struct HostPortConnectionIdentity final {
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

struct HostPortRegistrationRequest final {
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

struct HostPortConnectionRequest final {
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

struct HostPortHostApi final {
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

struct WorldLauncherBindingIdentity final {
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

struct WorldLauncherBindingView final {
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

struct LauncherBindingContext final {
    std::uint32_t StructSize = 0;
    std::uint32_t InterfaceVersion = 0;
    WorldLauncherBindingView Binding;
    HostPortHostApi Ports;
    std::uint64_t Reserved[4]{};
};

inline constexpr std::uint32_t LauncherBindingContextVersion = 1;

struct ResourceHostApi final {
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

}  // namespace tye::abi

#endif  // TYE_MODULE_RUNTIME_MODULE_HOST_API_HPP
