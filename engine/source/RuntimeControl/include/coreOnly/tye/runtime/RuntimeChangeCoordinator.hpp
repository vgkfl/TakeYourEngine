#ifndef TYE_RUNTIME_CONTROL_RUNTIME_CHANGE_COORDINATOR_HPP
#define TYE_RUNTIME_CONTROL_RUNTIME_CHANGE_COORDINATOR_HPP

// Internal kernel contract. This header is never installed for modules.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {

class ModuleManager;
class WorldManager;
class WorldQuiesceTransaction;
class BudgetLedger;
class BudgetReservation;
enum class ValidationMode : std::uint8_t;
namespace runtime_control_test { struct CoordinatorIdentityAccess; }

struct RuntimeChangeTicket final {
    std::uint64_t RequestGeneration = 0;
    ModuleHandle Module;
    WorldHandle World;

    [[nodiscard]] bool IsValid() const noexcept {
        return RequestGeneration != 0 &&
               (Module.IsValid() != World.IsValid());
    }

    friend constexpr bool operator==(
        const RuntimeChangeTicket&,
        const RuntimeChangeTicket&) = default;
};

enum class RuntimeChangeState : std::uint8_t {
    WaitingToCompile,
    Compiling,
    WaitingForLeases,
    ReadyToPublish,
    Queued,
    Published,
    Failed,
    Cancelled,
};

struct RuntimeChangeAttemptEvidence final {
    std::uint64_t Attempt = 0;
    ExecutionBuildTicket ParentTicket;
    ExecutionBuildTicket Ticket;
    std::optional<Error> RootFailure;
};

enum class RuntimeRetirementParticipantKind : std::uint8_t {
    AsyncExecution,
    WorkerArena,
    Control,
    System,
    Launcher,
};

struct RuntimeRetirementBlockerEvidence final {
    RuntimeRetirementParticipantKind Kind =
        RuntimeRetirementParticipantKind::AsyncExecution;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity Scope;
    TypeId Type = 0;
    std::uint64_t Partition = 0;
    abi::ModuleError Error;
};

struct RuntimeChangeStatus final {
    static constexpr std::size_t MaximumRetainedAttempts = 8;
    static constexpr std::size_t MaximumRetirementBlockers = 16;

    RuntimeChangeState State = RuntimeChangeState::Failed;
    std::uint64_t PlanGeneration = 0;
    std::size_t PlannedPartitions = 0;
    std::size_t CompiledPartitions = 0;
    std::size_t ReusedPartitions = 0;
    std::optional<Error> Failure;
    // Process evidence for a closure rebase. These fields are internal C++
    // state and are intentionally not part of the module ABI.
    std::uint64_t RebaseSequence = 0;
    ExecutionBuildTicket RebaseFromBuild;
    ExecutionBuildTicket RebaseToBuild;
    std::optional<Error> RebaseCause;
    std::array<RuntimeChangeAttemptEvidence, MaximumRetainedAttempts>
        RebaseAttempts{};
    std::size_t RebaseAttemptCount = 0;
    std::uint64_t OldestRebaseAttempt = 1;
    std::uint64_t NextRebaseAttempt = 1;
    std::uint64_t DroppedRebaseAttempts = 0;
    bool EvidenceIncomplete = false;
    // Queue-policy evidence owned by RuntimeControl. Coordinator-produced
    // status leaves these fields at their defaults and RuntimeControl merges
    // them into the authoritative public history snapshot.
    RuntimeChangeTicket ParentTicket;
    RuntimeChangeTicket RetryTicket;
    std::uint64_t Attempt = 1;
    RuntimeRequestPriority Priority = RuntimeRequestPriority::Interactive;
    // Exact generation attributed to the current or terminal transaction
    // state. This is an internal snapshot field, not part of ABI 13.
    ModuleGenerationOwner Owner;
    ExecutionBuildTicket BuildTicket;
    std::array<
        RuntimeRetirementBlockerEvidence,
        MaximumRetirementBlockers> RetirementBlockers{};
    std::size_t RetirementBlockerCount = 0;
    std::size_t DroppedRetirementBlockers = 0;
    bool RetirementBlocked = false;
};

class RuntimeChangeAttemptHistory final {
public:
    void Record(
        ExecutionBuildTicket parent,
        ExecutionBuildTicket ticket,
        std::optional<Error> rootFailure,
        bool rejectStorage = false) noexcept;
    void RecordMissing() noexcept;
    void CopyTo(RuntimeChangeStatus& status) const;

private:
    std::array<
        RuntimeChangeAttemptEvidence,
        RuntimeChangeStatus::MaximumRetainedAttempts> _attempts{};
    std::size_t _start = 0;
    std::size_t _count = 0;
    std::uint64_t _sequence = 0;
    std::uint64_t _dropped = 0;
    bool _evidenceIncomplete = false;
};

class RuntimeChangeCoordinator final {
    friend struct runtime_control_test::CoordinatorIdentityAccess;
public:
    RuntimeChangeCoordinator(
        ModuleManager& modules,
        WorldManager& worlds,
        Scheduler& scheduler,
        RuntimeControlConfig config = {},
        BudgetLedger* budget = nullptr) noexcept;
    ~RuntimeChangeCoordinator();

    RuntimeChangeCoordinator(const RuntimeChangeCoordinator&) = delete;
    RuntimeChangeCoordinator& operator=(const RuntimeChangeCoordinator&) = delete;

    Result<RuntimeChangeTicket> Install(
        WorldHandle world, ModuleHandle module);
    Result<RuntimeChangeTicket> InstallStatic(ModuleHandle module);
    Result<RuntimeChangeTicket> Uninstall(
        WorldHandle world, ModuleHandle module);
    Result<RuntimeChangeTicket> UninstallStatic(ModuleHandle module);
    Result<RuntimeChangeTicket> RequestReload(ModuleHandle module);
    Result<RuntimeChangeTicket> RequestReload(
        WorldHandle world,
        ModuleHandle module);
    Result<RuntimeChangeTicket> RequestUnload(ModuleHandle module);
    Result<RuntimeChangeTicket> RequestValidationMode(
        WorldHandle world,
        ValidationMode validation);
    Result<RuntimeChangeTicket> RequestSourceRefresh(WorldHandle,TypeId,ModuleGenerationOwner);
    Result<RuntimeChangeTicket> DestroyWorld(WorldHandle world);
    Result<RuntimeChangeTicket> ActivateWorld(WorldHandle world);

    RuntimeChangeStatus Poll(RuntimeChangeTicket ticket);
    [[nodiscard]] RuntimeChangeStatus Query(
        RuntimeChangeTicket ticket) const;
    [[nodiscard]] bool AcknowledgeTerminalHistory(
        RuntimeChangeTicket ticket) noexcept;
    Result<void> Cancel(RuntimeChangeTicket ticket, bool deferCleanup = false);
    Result<void> CancelPendingChange(ModuleHandle module);
    void PrepareControlThread() noexcept;
    [[nodiscard]] bool ValidateReadyAtEpochBoundary(
        std::size_t* validated = nullptr) const noexcept;
    std::size_t CompletePublicationsAtEpochBoundary() noexcept;
    std::size_t DrainRetiredChanges() noexcept;
    [[nodiscard]] std::size_t PendingCount() const noexcept;
    // Control-owner safe point. False retains the entire coordinator and its
    // dependencies until original Scheduler hook holders have returned and
    // every candidate's rollback or physical retirement has completed.
    [[nodiscard]] bool PrepareStop() noexcept;

private:
    struct PendingChange;
    struct RuntimeRetirementSlot;
    struct PublicationLease;
    class ManagementClaim;
    Result<RuntimeChangeTicket> InstallImpl(WorldHandle, ModuleHandle);
    Result<RuntimeChangeTicket> InstallStaticImpl(ModuleHandle);
    Result<RuntimeChangeTicket> UninstallImpl(WorldHandle, ModuleHandle);
    Result<RuntimeChangeTicket> UninstallStaticImpl(ModuleHandle);
    Result<RuntimeChangeTicket> RequestReloadImpl(ModuleHandle);
    Result<RuntimeChangeTicket> RequestReloadImpl(WorldHandle, ModuleHandle);
    Result<RuntimeChangeTicket> RequestUnloadImpl(ModuleHandle);
    Result<RuntimeChangeTicket> RequestValidationModeImpl(WorldHandle, ValidationMode);
    Result<RuntimeChangeTicket> DestroyWorldImpl(WorldHandle);
    Result<RuntimeChangeTicket> ActivateWorldImpl(WorldHandle);
    RuntimeChangeStatus PollImpl(RuntimeChangeTicket);
    void PrepareControlThreadImpl() noexcept;
    std::size_t DrainRetiredChangesImpl() noexcept;
    bool PrepareStopImpl() noexcept;
    static void RefreshObservation(PendingChange&);

    [[nodiscard]] bool PruneAcknowledgedHistoryLocked(
        std::size_t historyLimit,
        std::shared_ptr<PendingChange>& retired) noexcept;

    [[nodiscard]] std::shared_ptr<PendingChange> Find(
        RuntimeChangeTicket ticket) const;
    [[nodiscard]] static bool HasMatchingReadyToken(
        const PendingChange& pending,
        bool validateEnvironment = true) noexcept;
    static bool HasMatchingReadyInputs(const PendingChange&, bool validateEnvironment) noexcept;
    static bool PrepareAccessPublication(void*, const ExecutionBuildTicket&, const RuntimePlanSnapshot&,
        bool claimed, HostAccessPublicationProjection&) noexcept;
    static void MarkFailure(
        PendingChange& pending,
        Error failure,
        bool publicationRejected = false) noexcept;
    enum class RetirementAdmission { RequireDrained, WorldBinding, AdoptPreferred };
    [[nodiscard]] Result<void> ReserveRequest(
        ModuleHandle module,
        RetirementAdmission admission = RetirementAdmission::RequireDrained);
    [[nodiscard]] Result<void> ReserveWorldRequest(
        WorldHandle world,
        bool allowDestroying = false);
    [[nodiscard]] Result<std::shared_ptr<PendingChange>>
    AllocatePendingChange(
        ModuleHandle module,
        const char* faultStage = nullptr,
        WorldHandle world = {});
    [[nodiscard]] Result<void> ValidateStateBudget(
        std::size_t bytes,
        std::uint64_t excludeRequestGeneration = 0) const;
    [[nodiscard]] std::size_t RemainingStateBudget(std::uint64_t excludeRequestGeneration) const;
    auto CaptureStateForChange(
        const WorldQuiesceTransaction& transaction, std::uint64_t deadlineNs,
        std::uint64_t excludeRequestGeneration = 0) const;
    Result<RuntimeChangeTicket> RegisterTopologyChange(
        std::shared_ptr<PendingChange> pending);
    Result<void> SubmitBuild(PendingChange& pending);
    Result<void> Rebase(
        PendingChange& pending,
        const Error* staleCause = nullptr);
    [[nodiscard]] Result<std::shared_ptr<BudgetReservation>>
    ReserveChangeBudget(
        const PendingChange& pending,
        std::size_t stateBytes,
        const std::shared_ptr<const RuntimePlanSnapshot>& plan) const;
    void StartWaitingBuilds();
    Result<void> HoldScope(
        PendingChange& pending,
        WorldHandle world,
        std::string_view code, std::string_view message);
    void ReleaseScopes(PendingChange& pending) noexcept;
    static void CommitBeforeExecutionSwap(void* context) noexcept;
    static bool TryClaimExecutionSwap(void* context) noexcept;
    static bool ApplyOwnerState(void* context) noexcept;
    static void CommitAfterExecutionSwap(void* context) noexcept;
    static void CommitAfterRegistryVisible(void* context) noexcept;
    static bool ArmPublicationAtQueue(void* context) noexcept;
    static void CommitPublicationAtQueue(void* context) noexcept;
    static void CancelPublication(void* context) noexcept;
    static void SupersedePublication(void* context) noexcept;
    static void CleanupChange(PendingChange& pending) noexcept;
    static void CancelChange(PendingChange& pending, bool publicationRejected = false) noexcept;
    void ReleaseRetirementSlot(PendingChange& pending) noexcept;
    void DrainDeferredCleanups() noexcept;

    ModuleManager& _modules;
    WorldManager& _worlds;
    Scheduler& _scheduler;
    BudgetLedger* _budget = nullptr;
    RuntimeControlConfig _config;
    bool _publicationGateBound = false;
    std::atomic_flag _managementClaim = ATOMIC_FLAG_INIT;
    mutable std::mutex _mutex;
    std::unordered_map<
        std::uint64_t,
        std::shared_ptr<PendingChange>> _pending;
    std::unordered_map<ModuleHandle, std::uint64_t, HandleHash<ModuleHandle>>
        _pendingByModule;
    std::unordered_map<WorldHandle, std::uint64_t, HandleHash<WorldHandle>>
        _pendingByWorld;
    std::unordered_map<
        WorldHandle,
        std::pair<std::size_t, bool>,
        HandleHash<WorldHandle>> _scopeHolds;
    std::uint64_t _nextRequestGeneration = 1;
    std::unique_ptr<RuntimeRetirementSlot[]> _retirementSlots;
    std::size_t _retirementSlotCount = 0;
};

}  // namespace tye

#endif  // TYE_RUNTIME_CONTROL_RUNTIME_CHANGE_COORDINATOR_HPP
