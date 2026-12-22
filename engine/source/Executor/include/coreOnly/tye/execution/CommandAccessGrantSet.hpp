#pragma once

// Host-only immutable evidence. Public C++ headers forward-declare this owner;
// no C ABI transports this object or grants callers a construction interface.
#include <array>
#include <algorithm>
#include <memory>
#include <span>
#include <vector>
#include <Executor/include/coreOnly/tye/execution/AsyncRuntimeTypes.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/PublicationVisibility.hpp>
#include <common/include/coreOnly/tye/common/HostBorrowIdentity.hpp>
#include <common/include/coreOnly/tye/common/HostAdmissionGuard.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>

namespace tye {
namespace world_test { struct AccessStorageAccess; }
class AccessRegistry;
class HostCommandAccessGrantSet;
class HostNativeCommandInvocation;
class HostNativeClaimRecipe;
class HostNativeClaimOwner;
class WorldManager;
class WorldChangeCandidate;
class RuntimePlanSnapshot;
// Synchronous Host-only borrow. The Pending change retains Candidate and Plan;
// no grant, compiled node or publication owner stores this stack value.
class HostAccessPublicationProjection final {
private:
    friend class WorldManager;
    const WorldManager* _owner = nullptr;
    const WorldChangeCandidate* _candidate = nullptr;
    const RuntimePlanSnapshot* _plan = nullptr;
};
// Lifetime gate for the original WorldManager publication owner. It retains no
// World, module Object or directory payload. The owner detaches before teardown.
class HostAccessPublicationOwner final {
public:
    const std::shared_ptr<PublicationVisibilityGate>& Gate() const noexcept { return _gate; }
    bool Validate(const HostCommandAccessGrantSet& set, const PublicationVisibilityGate* gate,
                  const HostAccessPublicationProjection* projection = nullptr) const noexcept {
        return gate && _gate.get() == gate && _owner && _validate && _validate(_owner, set, projection);
    }
private:
    friend class AccessRegistry;
    friend struct world_test::AccessStorageAccess;
    std::shared_ptr<BudgetLedger> _ledger;
    BudgetReservation _budget;
    std::shared_ptr<PublicationVisibilityGate> _gate;
    const void* _owner = nullptr;
    bool _detached = false;
    bool (*_validate)(const void*, const HostCommandAccessGrantSet&, const HostAccessPublicationProjection*) noexcept = nullptr;
};
inline constexpr TypeId CanonicalAccessDomain = MakeTypeId("tye.access.canonical.v1");

struct HostAccessGuardToken { std::uint64_t Id = 0, Provider = 0; };
struct HostAccessGuardView {
    HostAccessGuardToken Token;
    const std::byte* Data = nullptr;
    std::uint64_t Bytes = 0;
};

class HostCommandAccessGrantSet final {
public:
    struct Entry final {
        ModuleGenerationOwner Provider;
        AsyncScopeIdentity ProviderScope;
        std::uint64_t Begin = 0, End = 0, LayoutRevision = 0;
        std::array<CommandAccessDeclaration, 2> Accesses;
        std::size_t AccessCount = 0;
        std::shared_ptr<const void> Grant;
        TyeAbiOpaqueHandle Handle{};
        std::uint32_t Mode = 0;
        bool (*PreparationValid)(const void*) noexcept = nullptr;
        // Native roots use physical masks under the publication gate. Resource
        // entries instead use the original-owner guard route below.
        bool (*NativeAdmissionValid)(const void*) noexcept = nullptr;
        bool (*AcquireNativeUse)(const void*, std::uint64_t, std::uint64_t, bool commit) noexcept = nullptr;
        void (*ReleaseNativeUse)(const void*, std::uint64_t, std::uint64_t) noexcept = nullptr;
        const std::byte* NativeBase = nullptr;
        std::uint64_t ReadMask = 0, WriteMask = 0;
        bool StableView = false;
        HostAdmissionRoute Admission;
        // Host-only original-owner guard route, never a second conflict ledger.
        Result<std::shared_ptr<void>> (*AdmitGuard)(const void*, std::uint64_t execution, std::uint64_t epoch) = nullptr;
        Result<HostAccessGuardView> (*BorrowGuard)(void*, CommandAccessMode) = nullptr;
        Result<TyeResourceBorrowViewV1> (*QueryNativeGuard)(void*, HostAccessGuardToken) = nullptr;
        Result<TyeResourceBorrowViewV1> (*QueryTaskNativeGuard)(void*, HostAccessGuardToken, const HostBorrowIdentity&) = nullptr;
        Result<void> (*ReleaseGuard)(void*, HostAccessGuardToken) = nullptr;
        Result<TyeAbiResourceViewV1> (*BorrowViewGuard)(void*) = nullptr;
        Result<TyeAbiResourceViewV1> (*QueryViewGuard)(void*, HostAccessGuardToken) = nullptr;
        Result<std::shared_ptr<void>> (*ReserveGuard)(void*, CommandAccessMode, const HostBorrowIdentity&) = nullptr;
        void (*EndGuardOccupation)(void*) noexcept = nullptr;
        Result<HostAccessGuardView> (*BorrowTaskGuard)(void*, const std::shared_ptr<void>&,
            const HostBorrowIdentity&, CommandAccessMode) = nullptr;
        Result<void> (*ReleaseTaskGuard)(void*, HostAccessGuardToken, const HostBorrowIdentity&) = nullptr;
        Result<TyeAbiResourceViewV1> (*BorrowTaskViewGuard)(void*, const std::shared_ptr<void>&, const HostBorrowIdentity&) = nullptr;
        Result<TyeAbiResourceViewV1> (*QueryTaskViewGuard)(void*, HostAccessGuardToken, const HostBorrowIdentity&) = nullptr;
    };
    std::uint64_t Directory() const noexcept { return _directory; }
    LogicalCommandId Command() const noexcept { return _command; }
    ModuleGenerationOwner Owner() const noexcept { return _owner; }
    AsyncScopeIdentity Scope() const noexcept { return _scope; }
    std::span<const Entry> Entries() const noexcept { return _entries; }
    bool PublicationValid(const PublicationVisibilityGate* gate,
                          const HostAccessPublicationProjection* projection = nullptr) const noexcept {
        return _publicationOwner && _publicationOwner->Validate(*this, gate, projection) && PreparationValid();
    }
    bool PreparationValid() const noexcept {
        for (const auto& entry : Entries())
            if (!entry.Grant || !entry.PreparationValid || !entry.PreparationValid(entry.Grant.get())) return false;
        return !_entries.empty();
    }
    // Conflict declarations do not authorize Borrow. This checks only that the
    // final compiler declaration is covered by a genuinely issued Grant.
    bool Covers(LogicalCommandId command, CommandAccessKey key,
                CommandAccessMode mode, const CommandAccessLayoutEvidence& layout) const noexcept {
        if (command != _command || (mode != CommandAccessMode::Read && mode != CommandAccessMode::Write)) return false;
        for (const auto& entry : Entries()) {
            for (std::size_t i = 0; i < entry.AccessCount; ++i) {
                const auto& access = entry.Accesses[i];
                if (access.Command == command && access.Key == key && access.Layout == layout &&
                    (mode == CommandAccessMode::Read || access.Mode == CommandAccessMode::Write)) return true;
            }
        }
        return false;
    }
private:
    friend class AccessRegistry;
    friend class HostNativeCommandInvocation;
    friend class HostNativeClaimRecipe;
    friend class HostNativeClaimOwner;
    friend struct world_test::AccessStorageAccess;
    HostCommandAccessGrantSet() = default;
    std::shared_ptr<BudgetLedger> _ledger;
    BudgetReservation _budget;
    std::shared_ptr<const HostAccessPublicationOwner> _publicationOwner;
    std::uint64_t _directory = 0;
    LogicalCommandId _command;
    ModuleGenerationOwner _owner;
    AsyncScopeIdentity _scope;
    std::vector<Entry> _entries;
};

struct HostNativeBorrowToken final {
    std::uint64_t Invocation = 0, Sequence = 0;
    friend bool operator==(const HostNativeBorrowToken&, const HostNativeBorrowToken&) = default;
};
struct HostNativeBatchView final {
    HostNativeBorrowToken Token;
    const std::byte* ReadData = nullptr;
    std::byte* WriteData = nullptr;
    std::uint64_t ByteExtent = 0, LayoutRevision = 0;
};

// Immutable compilation evidence, shared by all admitted uses of this node.
class HostNativeClaimRecipe final {
private:
    friend class HostNativeCommandInvocation;
    friend class HostNativeClaimOwner;
    struct Use { std::size_t Entry = 0; std::uint64_t Read = 0, Write = 0; };
    std::shared_ptr<const HostCommandAccessGrantSet> Set;
    BudgetReservation Budget;
    std::array<Use, 64> Uses{};
    std::size_t UseCount = 0;
    std::array<HostAdmissionRoute, HostAdmissionGuard::Capacity> Admissions{};
    std::size_t AdmissionCount = 0;
};

struct HostNativeUseToken final {
    std::uint64_t Invocation = 0, Sequence = 0;
};

struct HostNativeGrantUse final {
    std::shared_ptr<const void> Grant;
    CommandAccessMode Mode = CommandAccessMode::Read;
};

struct HostResolvedGrant final {
    HostNativeGrantUse Use;
    std::uint64_t Bytes = 0, LayoutRevision = 0;
    std::uint32_t Mode = 0;
    bool StableView = false;
};

class HostGuardUseSet final {
public:
    ~HostGuardUseSet() { Close(); }
    void Close() noexcept;
private:
    friend class HostNativeClaimOwner;
    struct Use {
        std::shared_ptr<void> Route, Occupation;
        HostCommandAccessGrantSet::Entry Entry;
    };
    BudgetReservation Budget;
    std::vector<Use> Uses;
};

// One physical admission. Retaining this object preserves identity/storage;
// physical use is ended explicitly, independently of payload/reference lifetime.
// These Host-only primitives do not issue Task authority. Group/Task admission
// must first validate delegation and retain the owner in its original records.
class HostNativeClaimOwner final {
public:
    ~HostNativeClaimOwner();
    Result<HostNativeUseToken> RetainPhysicalUse();
    Result<void> ReleasePhysicalUse(HostNativeUseToken);
    const std::shared_ptr<PublicationVisibilityGate>& Gate() const noexcept { return _recipe->Set->_publicationOwner->Gate(); }
    std::span<const HostAdmissionRoute> AdmissionRoutes() const noexcept {
        return {_recipe->Admissions.data(), _recipe->AdmissionCount};
    }
    std::uint64_t Identity() const noexcept { return _invocation; }
    // Caller holds Gate before the original arena mutex for new admission.
    bool AdmitsNewUses() const noexcept;
    bool Matches(LogicalCommandId command, ModuleGenerationOwner owner, AsyncScopeIdentity scope,
        std::uint64_t execution, std::uint64_t plan, std::uint64_t partition, std::uint64_t epoch) const noexcept {
        return command == _recipe->Set->Command() && owner == _recipe->Set->Owner() && scope == _recipe->Set->Scope() &&
            execution == _execution && plan == _plan && partition == _partition && epoch == _epoch;
    }
    bool Covers(const HostNativeGrantUse&) const noexcept;
    Result<HostResolvedGrant> ResolveGrant(TyeAbiOpaqueHandle) const;
    bool Overlaps(const HostNativeGrantUse&, const HostNativeGrantUse&) const noexcept;
    Result<HostNativeBatchView> View(const HostNativeGrantUse&, std::uint64_t offset, std::uint64_t bytes) const;
    Result<BudgetReservation> ReserveStorage(std::size_t bytes) const;
    Result<std::shared_ptr<HostGuardUseSet>> PrepareGuardUses(std::span<const HostNativeGrantUse>) const;
    Result<HostNativeBatchView> BorrowTaskGuard(const HostNativeGrantUse&, const std::shared_ptr<HostGuardUseSet>&,
        const HostBorrowIdentity&, std::uint64_t, std::uint64_t, HostAccessGuardToken&) const;
    Result<void> ReleaseTaskGuard(const HostNativeGrantUse&, const std::shared_ptr<HostGuardUseSet>&,
        const HostBorrowIdentity&, HostAccessGuardToken) const;
    Result<TyeAbiResourceViewV1> BorrowTaskView(const HostNativeGrantUse&, const std::shared_ptr<HostGuardUseSet>&,
        const HostBorrowIdentity&) const;
    Result<TyeAbiResourceViewV1> QueryTaskView(const HostNativeGrantUse&, const std::shared_ptr<HostGuardUseSet>&,
        const HostBorrowIdentity&, HostAccessGuardToken) const;
    Result<TyeResourceBorrowViewV1> QueryTaskResource(const HostNativeGrantUse&, const std::shared_ptr<HostGuardUseSet>&,
        const HostBorrowIdentity&, HostAccessGuardToken, std::uint64_t offset, std::uint64_t bytes) const;
    bool IsResourceNative(const HostNativeGrantUse&) const noexcept;
private:
    friend class HostNativeCommandInvocation;
    HostNativeClaimOwner() = default;
    static Result<std::shared_ptr<HostNativeClaimOwner>> Create(std::shared_ptr<const HostNativeClaimRecipe>);
    Result<void> Claim(LogicalCommandId, ModuleGenerationOwner, AsyncScopeIdentity,
        std::uint64_t execution, std::uint64_t plan, std::uint64_t partition, std::uint64_t epoch);
    void CloseCommand() noexcept;
    void SettleLocked() noexcept;
    std::shared_ptr<const HostNativeClaimRecipe> _recipe;
    BudgetReservation _budget;
    std::array<std::shared_ptr<void>, 64> _guards{};
    std::array<std::uint64_t, 256> _retainedUses{};
    std::uint64_t _invocation = 0, _nextUse = 1;
    std::uint64_t _execution = 0, _plan = 0, _partition = 0, _epoch = 0;
    bool _commandOpen = false, _physicalHeld = false;
};

// Callback-only ledger, reused by the compiled node. Descendants retain the
// particular claim owner, never this mutable callback slot. One cached owner;
// replacement only when external users still retain the previous admission.
class HostNativeCommandInvocation final {
public:
    static Result<std::unique_ptr<HostNativeCommandInvocation>> Create(
        std::shared_ptr<const HostCommandAccessGrantSet>);
    ~HostNativeCommandInvocation();
    HostNativeCommandInvocation(const HostNativeCommandInvocation&) = delete;
    HostNativeCommandInvocation& operator=(const HostNativeCommandInvocation&) = delete;
    Result<void> Claim(LogicalCommandId, ModuleGenerationOwner, AsyncScopeIdentity,
        std::uint64_t execution, std::uint64_t plan, std::uint64_t partition, std::uint64_t epoch);
    void Finish() noexcept;
    Result<HostNativeBatchView> Borrow(const void* grant, std::uint64_t offset,
        std::uint64_t bytes, CommandAccessMode mode);
    Result<void> Release(HostNativeBorrowToken);
    Result<TyeAbiResourceViewV1> BorrowView(const void* grant);
    Result<TyeResourceBorrowViewV1> QueryResource(HostNativeBorrowToken);
    Result<TyeAbiResourceViewV1> QueryView(TyeAbiResourceViewTokenV1);
    Result<void> ReleaseView(TyeAbiResourceViewTokenV1);
    std::shared_ptr<HostNativeClaimOwner> ClaimOwner() const noexcept { return _active ? _claim : nullptr; }
    Result<void> CheckDelegation(std::span<const HostNativeGrantUse>) const;
private:
    HostNativeCommandInvocation() = default;
    struct BorrowRecord { std::size_t Entry = 0; std::uint64_t Sequence = 0; CommandAccessMode Mode{}; HostAccessGuardToken Guard; bool View = false; std::uint64_t Offset = 0, Bytes = 0; };
    std::shared_ptr<const HostNativeClaimRecipe> _recipe;
    BudgetReservation _budget; // recipe retains original ledger
    std::shared_ptr<HostNativeClaimOwner> _claim;
    std::array<BorrowRecord, 256> _borrows{};
    std::array<std::shared_ptr<void>, 64> _guards{};
    std::uint64_t _invocation = 0, _nextBorrow = 1;
    bool _active = false;
};

// Used by both final Host translation and Executor compilation. This performs
// no admission and never rechecks a Resource content revision during Run.
template<class Package>
Result<void> ValidateHostGrantDeclarations(const Package& package) {
    for (const auto& set : package.HostAccessGrants()) {
        if (!set) return Result<void>::Failure("access.grant_set_missing", "A Host grant snapshot is missing.");
        bool foundCommand = false;
        for (const auto& node : package.Nodes) {
            if (node.Id.Origin != set->Command()) continue;
            foundCommand = true;
            if (node.Command.Owner != set->Owner())
                return Result<void>::Failure("access.command_owner_mismatch", "A grant set belongs to another Command owner.");
        }
        if (!foundCommand) return Result<void>::Failure("access.command_missing", "A grant set has no corresponding Command.");
        for (const auto& entry : set->Entries()) {
            for (std::size_t i = 0; i < entry.AccessCount; ++i) {
                const auto& footprint = entry.Accesses[i];
                const auto declared = std::find_if(package.Accesses.begin(), package.Accesses.end(), [&](const auto& access) {
                    return access.Command == set->Command() && access.Key == footprint.Key && access.Layout == footprint.Layout &&
                        (footprint.Mode == CommandAccessMode::Read || access.Mode == CommandAccessMode::Write);
                });
                if (declared == package.Accesses.end())
                    return Result<void>::Failure("access.grant_footprint_missing", "The graph omitted a Host grant conflict footprint.");
            }
        }
    }
    for (const auto& access : package.Accesses) {
        if (access.Key.Domain != CanonicalAccessDomain) continue;
        const auto found = std::find_if(package.HostAccessGrants().begin(), package.HostAccessGrants().end(), [&](const auto& set) {
            return set && set->Covers(access.Command, access.Key, access.Mode, access.Layout);
        });
        if (found == package.HostAccessGrants().end())
            return Result<void>::Failure("access.unproven_declaration", "A canonical declaration lacks matching Host-issued grants.");
        const auto boundaryValid = [&](const auto& boundary) {
            return std::all_of(boundary.begin(), boundary.end(), [&](const auto& id) {
                return id.Origin == access.Command && std::any_of(package.Nodes.begin(), package.Nodes.end(), [&](const auto& node) {
                    return node.Id == id && node.Command.Owner == (*found)->Owner();
                });
            });
        };
        if (!access.Boundary.IsValid() || !boundaryValid(access.Boundary.Entries) || !boundaryValid(access.Boundary.Exits))
            return Result<void>::Failure("access.command_boundary_mismatch", "A canonical footprint was moved to another execution boundary.");
    }
    return Result<void>::Success();
}
} // namespace tye
