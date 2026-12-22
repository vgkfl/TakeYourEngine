#pragma once

#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/LocationObjectConstruction.hpp>
#include "WorldCAbiCommandPrivate.hpp"
#include "WorldSourcePlanPrivate.hpp"

#include <array>
#include <mutex>

namespace tye {

class CAbiObjectHostServices;
class HostPortObjectBridge;

// Candidate-owned immutable wait input; each ticket copies its dependencies.
struct LocationPreparationInputs {
    BudgetReservation Budget;
    LocationDirectory::TransactionIdentity Transaction;
    std::uint64_t DeadlineNs = 0;
    std::array<std::shared_ptr<LocationDirectory::Lease>, 64> Objects;
    std::size_t Count = 0;
};

struct LocationObjectConstruction::State {
    std::shared_ptr<LocationDirectory> Directory;
    BudgetReservation Budget, ObjectBudget, ValueOwnerBudget;
    std::shared_ptr<const void> ImplementationCode;
    const HostCodeOwnerFactory* Factory = nullptr;
    TyeAbiOpaqueHandle Location{};
    ModuleGenerationOwner Owner;
    LocationObjectConstruction::Kind Kind = LocationObjectConstruction::Kind::Control;
    TypeId Type = 0;
    WorldHandle World;
    mutable std::mutex Mutex;
    Phase Current = Phase::Empty;
    std::shared_ptr<const void> Code;
    std::shared_ptr<LocationDirectory::Lease> Object;
    std::shared_ptr<LocationDirectory::WorkTicket> Construct, Bind, Source, Restore, Destroy;
    // Only the exclusive management preparation caller mutates these fields.
    std::shared_ptr<const LocationPreparationInputs> PreparationInputs;
    std::shared_ptr<LocationDirectory::WorkTicket> PreparationBefore;
    bool ConstructAttached = false;
    bool CandidatePreparation = false;
    std::weak_ptr<void> ActualValue;
    std::weak_ptr<const service::ModuleSourcePreparation> SourceProof;
    abi::QuiesceTransactionHandle QuiesceToken{};
    bool QuiesceRetired = false;
    std::shared_ptr<LocationDirectory::WorkTicket> Command;
    std::uint64_t GrantedRole = 0;
    TyeObjectLifecycleV2 Lifecycle{};
    void* Storage = nullptr;
    std::size_t Alignment = 0;
    std::shared_ptr<DiagnosticBridge> Diagnostics;
    std::shared_ptr<CAbiObjectHostServices> Host;
    std::shared_ptr<HostPortObjectBridge> Ports;
    std::shared_ptr<LocationObjectConstruction> Pending;
    bool Registered = false;
};

struct WorldManager::LocationObjects {
    std::shared_ptr<LocationDirectory> Directory;
    std::weak_ptr<void> Root;
    std::shared_ptr<const void> ImplementationCode;
    const HostCodeOwnerFactory* OwnerFactory = nullptr;
    bool (*EnsureCustody)(const std::shared_ptr<void>&, WorldManager*, LocationDirectory*) noexcept = nullptr;
    BudgetReservation Budget;
    struct Entry { std::shared_ptr<LocationObjectConstruction> Value; bool InFactory = false; };
    std::array<Entry, 64> Entries;
    mutable std::mutex Mutex;
    bool Closing = false;
    std::size_t Capacity = 64;
};

enum class QuiesceCall { Prepare, Commit, Abort };
inline TyeAbiOpaqueHandle ToCAbi(abi::QuiesceTransactionHandle transaction) noexcept {
    return abi::QuiesceHandleToWire(transaction);
}
inline BudgetAdmissionCategory QuiesceBudgetCategory(abi::ObjectQuiesceReason reason) noexcept {
    return reason == abi::ObjectQuiesceReason::Stop ? BudgetAdmissionCategory::Stop :
        (reason == abi::ObjectQuiesceReason::WorldDestroy || reason == abi::ObjectQuiesceReason::Uninstall) ?
            BudgetAdmissionCategory::Retirement : BudgetAdmissionCategory::Ordinary;
}
struct LocationCaptureStorage;
struct LocationObjectFactoryAccess {
    struct CommandBindDispatch;
    static void RunCommandBind(CAbiPersistentCommand&, CommandBindContext&);
    static Result<void> DispatchPreparation(LocationDirectory& directory, TyeAbiOpaqueHandle location,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, std::uint64_t waitDeadlineNs);
    static Result<void> AttachPreparation(LocationObjectConstruction::State& s,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket,
        std::shared_ptr<LocationDirectory::HostDispatch> dispatch, BudgetReservation budget);
    struct CaptureDispatch;
    static Result<std::vector<std::uint8_t>> RunCapture(
        const std::shared_ptr<LocationObjectConstruction>&, const std::shared_ptr<void>&,
        abi::QuiesceTransactionHandle, const std::shared_ptr<LocationDirectory::WorkTicket>&,
        std::shared_ptr<LocationCaptureStorage>, const LocationDirectory::DispatchDependencies&,
        bool allowRemote, std::uint64_t waitDeadlineNs);
    struct DestroyDispatch;
    static void RememberValue(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<void>& object, const service::ModuleSourcePreparation::ObjectRequest* request);
    static Result<std::uint64_t> BeginQuiesceCall(const std::shared_ptr<LocationObjectConstruction>& value,
        void* object, abi::QuiesceTransactionHandle token, const std::shared_ptr<LocationDirectory::WorkTicket>& ticket);
    static Result<void> FinishQuiesceCall(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, std::uint64_t sequence,
        bool success, bool retryCommit);
    static void CommitQuiescence(const std::shared_ptr<LocationObjectConstruction>& value) noexcept;
    struct QuiesceDispatch final : LocationDirectory::HostDispatch {
        std::shared_ptr<LocationObjectConstruction> Object;
        std::shared_ptr<void> Value;
        TyeObjectLifecycleV2 Lifecycle{};
        abi::ObjectQuiesceContext Context{};
        QuiesceCall Call = QuiesceCall::Prepare;
        abi::ModuleError Error{};
        bool Accepted = false, Finished = false;
        bool ProvedComplete(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) const;
        bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override;
        void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept override;
    };
    static Result<std::shared_ptr<QuiesceDispatch>> PrepareQuiesceDispatch(
        const std::shared_ptr<LocationObjectConstruction>& object, const std::shared_ptr<void>& value,
        const TyeObjectLifecycleV2& lifecycle, abi::ObjectQuiesceContext context, QuiesceCall call,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket,
        const LocationDirectory::DispatchDependencies& dependencies, BudgetAdmissionCategory category);
    static Result<void> DispatchQuiesceCurrent(const std::shared_ptr<LocationObjectConstruction>& object,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool allowRemote = false,
        std::uint64_t waitDeadlineNs = 0, bool* pending = nullptr, bool allowAdmission = true);
    static void EndQuiescence(const std::shared_ptr<LocationObjectConstruction>& value,
        abi::QuiesceTransactionHandle token) noexcept;
    static void DiscardQuiesceTicket(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept;
    static void Abandon(const std::shared_ptr<LocationObjectConstruction>& value, bool constructReturned = false) noexcept;
    static Result<void> Prepare(const std::shared_ptr<LocationObjectConstruction>& value,
        ModuleGenerationOwner owner, LocationObjectConstruction::Kind kind, TypeId type, WorldHandle world,
        const TyeObjectLifecycleV2& lifecycle, std::size_t bytes, std::size_t alignment,
        std::shared_ptr<const void> code, bool sourceWork = false);
    static Result<void> Begin(const std::shared_ptr<LocationObjectConstruction>& value, void* storage,
        std::shared_ptr<DiagnosticBridge> diagnostics, std::shared_ptr<CAbiObjectHostServices> host,
        std::shared_ptr<HostPortObjectBridge> ports, const std::shared_ptr<LocationDirectory::WorkTicket>& claimed);
    static std::shared_ptr<void> WrapValue(const std::shared_ptr<LocationObjectConstruction>& value,
        void* storage);
    static void Retain(const std::shared_ptr<LocationObjectConstruction>& value);
    static Result<void> Complete(const std::shared_ptr<LocationObjectConstruction>& value, bool constructed);
    struct ConstructDispatch;
    static Result<void> RunConstruct(const std::shared_ptr<LocationObjectConstruction>& object,
        const std::shared_ptr<void>& value, std::size_t bytes,
        std::shared_ptr<DiagnosticBridge> diagnostics, std::shared_ptr<CAbiObjectHostServices> host,
        std::shared_ptr<HostPortObjectBridge> ports, std::uint32_t& constructed, TyeAbiModuleError& error);
    static void LastOwner(const std::shared_ptr<LocationObjectConstruction>& value, void* storage) noexcept;
    static Result<void> BeginBind(const std::shared_ptr<LocationObjectConstruction>& value,
        void* storage, ModuleGenerationOwner owner, LocationObjectConstruction::Kind kind, WorldHandle world, TypeId type,
        const TyeAbiObjectHostContext* host, const std::shared_ptr<LocationDirectory::WorkTicket>& claimed);
    static Result<void> BeginSource(const std::shared_ptr<LocationObjectConstruction>& value,
        void* storage, const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
        const std::shared_ptr<LocationDirectory::WorkTicket>& claimed);
    static Result<void> FinishSource(const std::shared_ptr<LocationObjectConstruction>& value, bool success);
    struct SourceDispatch;
    static Result<WorldManager::LocationSourceObservation> RunSource(
        const std::shared_ptr<LocationObjectConstruction>&,
        const service::ModuleSourcePreparation::ObjectRequest&, WorldHandle,
        const std::shared_ptr<void>&, std::shared_ptr<AccessProviderSession>, bool,
        std::optional<PreparedSourcePlan<TyeLocationPlanViewV1>>&);
    static Result<void> FinishBind(const std::shared_ptr<LocationObjectConstruction>& value, bool success);
    static Result<void> BeginRestore(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<void>& object,
        const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
        const std::shared_ptr<LocationDirectory::WorkTicket>& claimed);
    static Result<void> FinishRestore(const std::shared_ptr<LocationObjectConstruction>& value, bool success);
    struct RestoreDispatch;
    static Result<void> Restore(const std::shared_ptr<LocationObjectConstruction>& object,
        const std::shared_ptr<void>& value, const service::ModuleSourcePreparation::ObjectRequest& request,
        WorldHandle world, const std::vector<std::uint8_t>* bytes);
    struct BindDispatch;
    static Result<void> RunBind(const std::shared_ptr<LocationObjectConstruction>& location, void* value,
        ModuleGenerationOwner owner, LocationObjectConstruction::Kind kind, WorldHandle world, TypeId type,
        const TyeAbiObjectHostContext* host);
};

} // namespace tye
