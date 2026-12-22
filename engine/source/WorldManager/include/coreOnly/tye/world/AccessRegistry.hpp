#ifndef TYE_WORLD_ACCESS_REGISTRY_HPP
#define TYE_WORLD_ACCESS_REGISTRY_HPP

#include <array>
#include <memory>
#include <span>
#include <mutex>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncRuntimeTypes.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandAccessGrantSet.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>

namespace tye {
namespace world_test { struct AccessStorageAccess; }
class ResourceAccessProof;
class CommandBindContext;

enum class AccessMode : std::uint8_t { Read, Write, StructureWrite };
enum class AccessRepresentation : std::uint8_t { Inherit, Native, StableView };
struct AccessRange final { std::uint64_t Begin = 0, End = 0; };
struct AccessBackingHandle final {
    std::uint32_t Index = 0, Generation = 0;
    std::uint64_t Provider = 0;
    bool IsValid() const noexcept { return Provider && Generation; }
    friend bool operator==(const AccessBackingHandle&, const AccessBackingHandle&) = default;
};
struct AccessConsumer final {
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    LogicalCommandId Command;
    AccessMode Mode = AccessMode::Read;
};

// Owned by an Object Host bridge. The existing candidate/quiesce transaction
// drives this admission latch; it owns no cancellation or quiesce token table.
class AccessProviderSession final {
public:
    ModuleGenerationOwner Owner() const noexcept { return _owner; }
    AsyncScopeIdentity Scope() const noexcept { return _scope; }
    const AsyncRuntimeGrant& RuntimeGrant() const noexcept { return _grant; }
    std::uint64_t Instance() const noexcept { return _instance; }
    void* Context() const noexcept { return reinterpret_cast<void*>(static_cast<std::uintptr_t>(_instance)); }
    void Publish() noexcept;
    void Prepare() noexcept;
    void Abort() noexcept;
    void Retire() noexcept;
    bool AdmissionOpen() const noexcept;
    bool PreparationOpen() const noexcept;
private:
    friend class AccessRegistry;
    friend class CAbiObjectHostServices;
    friend struct world_test::AccessStorageAccess;
    bool ProviderGranted() const noexcept;
    std::shared_ptr<BudgetLedger> _ledger;
    BudgetReservation _budget;
    std::shared_ptr<const HostAccessPublicationOwner> _publicationOwner;
    std::weak_ptr<void> _directory;
    std::shared_ptr<const void> _codeLifetime;
    AsyncRuntimeGrant _grant;
    std::uint64_t _ownerThread = 0;
    mutable std::mutex _mutex;
    ModuleGenerationOwner _owner;
    AsyncScopeIdentity _scope;
    std::uint64_t _provider = 0, _instance = 0;
    bool _published = false, _prepared = false, _retired = false;
};

// Internal Host input. The C adapter must wrap native owner cleanup before
// calling this layer; this shared reference is not a borrowed module Object.
struct NativeAccessBacking final {
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    void* Base = nullptr;
    std::uint64_t ByteExtent = 0, Alignment = 0, LayoutRevision = 0;
    std::span<const AccessRange> Partitions;
    std::shared_ptr<const void> CodeLifetime;
    std::shared_ptr<const void> StorageOwner;
    std::uint32_t (*Authorize)(const void*, const AccessConsumer&, std::uint32_t) = nullptr;
    std::shared_ptr<AccessProviderSession> Session;
};

// One canonical directory per Host, shared by World/provider sessions. Provider
// below names the Host directory, never a module session or an individual World.
// Host ownership, native Command invocation and publication closure are connected.
// Internal native Task and Resource-native Command/Task paths are connected.
// Internal StableView Command is connected; StableView Task and public C remain closed.
class AccessRegistry final {
    friend class AccessProviderSession;
    friend struct world_test::AccessStorageAccess;
    struct State;
    struct Root;
public:
    // Immutable bind result, not runtime authority. Revocation cannot destroy
    // this version while a compiled plan still holds it.
    class Grant final {
    public:
        Grant() = default;
        ~Grant();
        Grant(const Grant&) = delete;
        Grant& operator=(const Grant&) = delete;
        ModuleGenerationOwner ProviderOwner() const noexcept;
        AsyncScopeIdentity ProviderScope() const noexcept;
        const AccessConsumer& Consumer() const noexcept { return _consumer; }
        AccessRange Range() const noexcept { return _range; }
        std::uint64_t LayoutRevision() const noexcept;
        TyeAbiOpaqueHandle Handle() const noexcept { return _handle; }
        std::span<const CommandAccessDeclaration> Footprint() const noexcept { return {_footprint.data(), _count}; }
        // Preparation-only: native revocation/session, or Resource captured
        // revision/layout/source evidence. NOT a per-Run or admitted-Task borrow
        // gate: legal content writes must not require re-Bind of a persistent plan.
        // Runtime must use the original Manager binding/layout/physical guard.
        bool AdmissionOpen() const noexcept;
        bool PublicationReady() const noexcept;
        AccessRepresentation Representation() const noexcept { return _representation; }
        bool SameBackingVersion(const Grant& other) const noexcept { return _root == other._root; }
    private:
        friend class AccessRegistry;
        friend struct world_test::AccessStorageAccess;
        static std::shared_ptr<Grant> Create();
        std::shared_ptr<Root> _root;
        std::shared_ptr<const ResourceAccessProof> _resourceProof;
        AccessRepresentation _representation = AccessRepresentation::Native;
        AccessConsumer _consumer;
        AccessRange _range;
        std::array<CommandAccessDeclaration, 2> _footprint;
        std::size_t _count = 0;
        BudgetReservation _budget;
        TyeAbiOpaqueHandle _handle{};
        bool _inheritedSelection = false;
    };
    static Result<std::unique_ptr<AccessRegistry>> Create(
        std::uint64_t hostDirectoryProvider, std::shared_ptr<BudgetLedger> budget,
        std::size_t capacity = 128);
    ~AccessRegistry();
    AccessRegistry(const AccessRegistry&) = delete;
    AccessRegistry& operator=(const AccessRegistry&) = delete;
    AccessRegistry(AccessRegistry&&) noexcept = default;
    AccessRegistry& operator=(AccessRegistry&&) = delete;
    // Cold Provider bridge only: integer lookup never dereferences module Context.
    // The returned view retains original State/Session, never the Host facade.
    static Result<AccessRegistry> ResolveProvider(void* context);
    // Trusted Object-to-Command bridge. Retains the original directory only;
    // it neither issues a Provider role nor owns Host detach/retirement.
    static Result<AccessRegistry> CommandView(const AccessProviderSession&);
    bool CommandAvailable() const noexcept;
    bool ProviderAvailable() const noexcept;
    std::shared_ptr<AccessProviderSession> ProviderSession() const noexcept { return _providerSession; }
    std::shared_ptr<BudgetLedger> BudgetOwner() const noexcept;
    // Prepared Object snapshot preflight; reads original Root occupation,
    // including roots retained only by old grants. Never waits for use to end.
    static Result<void> CheckCaptureReady(const AccessProviderSession&);
    Result<AccessBackingHandle> RegisterProviderNative(NativeAccessBacking descriptor);
    Result<AccessBackingHandle> RegisterProviderNative(const TyeNativeBackingV1& descriptor);
    // Serial Host setup only, before concurrent session/plan use. Early sessions
    // share this same owner evidence; the first gate binding precedes workers.
    // The same owner/gate may be repeated, never replaced or revived after detach.
    Result<void> BindPublicationOwner(const void*,
        bool (*)(const void*, const HostCommandAccessGrantSet&, const HostAccessPublicationProjection*) noexcept,
        std::shared_ptr<PublicationVisibilityGate>);
    void DetachPublicationOwner() noexcept;
    Result<std::shared_ptr<AccessProviderSession>> CreateProviderSession(
        ModuleGenerationOwner owner, AsyncScopeIdentity scope,
        const AsyncRuntimeGrant* grant = nullptr, std::shared_ptr<const void> codeLifetime = {});
    Result<AccessBackingHandle> RegisterNative(const NativeAccessBacking& descriptor);
    // Trusted Bind scope supplies its exact source and scope. Per-consumer
    // evidence lives in the view; the shared root owns only the original version.
    Result<AccessBackingHandle> FromResource(std::shared_ptr<const ResourceAccessProof>, AsyncScopeIdentity);
    // Host preparation only. The boolean is evidence supplied by the future
    // publication bridge, not a public caller-controlled authorization flag.
    Result<std::shared_ptr<const Grant>> BindResource(AccessBackingHandle,
        AccessConsumer, AccessRepresentation, TyeResourceViewKeyV1, bool hostDependencyApproved);
    Result<AccessBackingHandle> Alias(ModuleGenerationOwner owner, AccessBackingHandle root,
                                     std::uint64_t offset, std::uint64_t length);
    Result<std::shared_ptr<const Grant>> Bind(AccessBackingHandle backing,
        std::uint64_t layoutRevision, std::uint32_t partition, AccessConsumer consumer,
        bool hostDependencyApproved);
    // Host bridge only. Captures an immutable snapshot in the original Bind
    // recorder; current publication independently verifies scope and closure.
    Result<void> CaptureCommandGrants(CommandBindContext&, AsyncScopeIdentity,
        std::span<const std::shared_ptr<const Grant>>);
    Result<std::shared_ptr<const Grant>> BindNativeCommand(CommandBindContext&, AsyncScopeIdentity,
        AccessBackingHandle, std::uint64_t layoutRevision, std::uint32_t partition, AccessMode);
    Result<std::shared_ptr<const Grant>> BindCommand(CommandBindContext&, AsyncScopeIdentity,
        const TyeAccessRequestV1&);
    Result<void> Revoke(ModuleGenerationOwner owner, AccessBackingHandle backing);
    Result<void> Release(ModuleGenerationOwner owner, AccessBackingHandle backing);
private:
    enum class Ownership { Host, View };
    explicit AccessRegistry(std::shared_ptr<State> state,
        Ownership ownership, std::shared_ptr<AccessProviderSession> session = {})
        : _state(std::move(state)), _providerSession(std::move(session)), _ownership(ownership) {}
    static void RetireSession(AccessProviderSession&) noexcept;
    bool ProviderAllowedLocked(bool preparation, bool cleanup) const noexcept;
    std::shared_ptr<State> _state;
    std::shared_ptr<AccessProviderSession> _providerSession;
    Ownership _ownership;
};
} // namespace tye
#endif
