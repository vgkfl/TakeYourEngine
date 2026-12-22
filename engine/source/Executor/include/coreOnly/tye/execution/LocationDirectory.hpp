#ifndef TYE_EXECUTION_LOCATION_DIRECTORY_HPP
#define TYE_EXECUTION_LOCATION_DIRECTORY_HPP

#include <memory>
#include <atomic>
#include <mutex>
#include <span>
#include <vector>
#include <Executor/include/coreOnly/tye/execution/ThreadLifetimeIdentity.hpp>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/HostCodeOwnerFactory.hpp>

namespace tye {

namespace detail {
enum class LocationSynchronizationPoint {
    DirectoryLock, ThreadIdentityLock, AdapterLock, RootLock, ProgressWait, DispatchWait
};
std::unique_lock<std::mutex> LockLocationMutex(std::mutex&,
    LocationSynchronizationPoint = LocationSynchronizationPoint::DirectoryLock);
}
namespace location_test {
// Core-only, default empty observation of the original synchronization point.
using SynchronizationHook = void (*)(detail::LocationSynchronizationPoint, const void*);
void SetSynchronizationHook(SynchronizationHook) noexcept;
}

// Host-owned internal service directory. No module can acquire this authority.
// The Host supplies a process-unique provider identity and keeps one directory
// across its DSOs. Tickets are Host-only; no arbitrary callback entry is exposed.
class LocationDirectory final {
public:
    enum class LeaseKind { Object, Plan, Invocation };
    class Lease final {
    public:
        ~Lease();
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
    private:
        friend class LocationDirectory;
        Lease(std::shared_ptr<LocationDirectory>, TyeAbiOpaqueHandle, LeaseKind);
        std::shared_ptr<LocationDirectory> _directory;
        TyeAbiOpaqueHandle _location;
        LeaseKind _kind;
        bool _armed = false;
        BudgetReservation _budget;
    };
    enum class WorkKind { Business, Cleanup };
    enum class WaitMode { TopLevel, HostTransactionWait, InCallbackJoin };
    enum class WorkState { Prepared, Accepted, Running, Completed, Cancelled, Failed };
    class WorkTicket;
    struct TransactionIdentity {
        std::uint64_t Owner = 0, Id = 0, Generation = 0;
        bool Valid() const noexcept { return Owner && Id && Generation; }
        friend bool operator==(const TransactionIdentity&, const TransactionIdentity&) = default;
    };
    // Immutable Host-derived input from one candidate/Quiesce transaction.
    // This describes dependencies; it owns no transaction state or queue.
    struct DispatchDependencies {
        TransactionIdentity Transaction;
        std::span<const std::shared_ptr<Lease>> Objects;
        std::span<const std::shared_ptr<WorkTicket>> Before;
    };
    // Identity allocation only. The original World transaction remains the
    // sole owner of its state; different managers sharing this Host cannot alias.
    Result<TransactionIdentity> AllocateTransactionIdentity();
    // Kernel-owned invocation attached to the original ticket. This contract is
    // never exported to modules; invocation authority remains with its typed
    // object/compiled-command owner, not with a function supplied by a module.
    class HostDispatch {
    public:
        virtual ~HostDispatch() = default;
        virtual bool Run(const std::shared_ptr<WorkTicket>&) noexcept = 0;
        // Host-only cancellation notification, outside the directory lock.
        // Signal original child work only; never wait, destroy payloads or call
        // module code. May race Run/Complete and must be idempotent.
        virtual void RequestCancellation() noexcept {}
        // Host bookkeeping only, outside the directory lock. Cancelled queued
        // work may complete on the cancelling thread without invoking a module.
        virtual void Complete(const std::shared_ptr<WorkTicket>&, bool invoked) noexcept = 0;
    private:
        friend class LocationDirectory;
        // Owned output can outlive physical dispatch. Charge follows the last
        // payload owner and is returned after all derived payload fields.
        BudgetReservation _storage;
        std::shared_ptr<BudgetReservation> _jointStorage;
        std::atomic<bool> _attached{false};
    };
    class WorkTicket final {
    public:
        ~WorkTicket();
        WorkTicket(const WorkTicket&) = delete;
        WorkTicket& operator=(const WorkTicket&) = delete;
    private:
        friend class LocationDirectory;
        WorkTicket() = default;
        std::shared_ptr<LocationDirectory> _directory;
        BudgetReservation _budget; // refund before the last directory/ledger owner
        std::shared_ptr<const void> _code;
        std::shared_ptr<Lease> _object;
        std::shared_ptr<Lease> _invocation;
        std::shared_ptr<void> _objectValue;
        std::shared_ptr<HostDispatch> _dispatch;
        std::shared_ptr<BudgetReservation> _dependencyBudget;
        std::vector<std::shared_ptr<Lease>> _waitObjects;
        std::vector<std::shared_ptr<WorkTicket>> _before;
        TransactionIdentity _transaction;
        TyeAbiOpaqueHandle _location{};
        WorkKind _kind = WorkKind::Business;
        BudgetAdmissionCategory _budgetCategory = BudgetAdmissionCategory::Ordinary;
        WorkState _phase = WorkState::Prepared;
        std::uint64_t _sequence = 0;
        std::uint32_t _reservedCell = UINT32_MAX;
        std::uint32_t _queueCell = UINT32_MAX;
        WorkTicket* _readyPrevious = nullptr; // non-owning; protected by the original directory mutex
        WorkTicket* _readyNext = nullptr;
        bool _cancel = false;
        bool _cancellationNotified = false; // delivery claim, never completion evidence
        bool _retryPending = false;
        bool _hasYielded = false;
        bool _dispatchCompleted = true;
    };
    struct WorkObservation {
        WorkState Phase;
        std::uint64_t Sequence;
        bool CancellationRequested;
        bool CapacityReserved;
        bool RetryPending;
        bool DispatchPending;
    };
    // This internal primitive owns no module function pointer. Actual lifecycle
    // dispatch must supply its existing object/transaction proof separately.
    Result<std::shared_ptr<WorkTicket>> PrepareWork(std::shared_ptr<Lease> object,
        WorkKind, std::shared_ptr<const void> code,
        std::shared_ptr<void> objectValue = {}, std::shared_ptr<Lease> invocation = {},
        BudgetAdmissionCategory budgetCategory = BudgetAdmissionCategory::Ordinary);
    bool MatchesWorkObject(const std::shared_ptr<WorkTicket>&, const std::shared_ptr<Lease>&) const;
    bool HasInvocationWorkFor(const std::shared_ptr<Lease>&) const;
    Result<std::uint64_t> AcceptWork(const std::shared_ptr<WorkTicket>&);
    Result<void> AttachDispatch(const std::shared_ptr<WorkTicket>&,
        std::shared_ptr<HostDispatch>, BudgetReservation storage);
    Result<void> AttachDispatch(const std::shared_ptr<WorkTicket>&,
        std::shared_ptr<HostDispatch>, BudgetReservation storage, const DispatchDependencies&);
    // Exact-ticket entry: never polls platform events or helps another queued
    // operation. FIFO conflict remains pending for a later top-level service.
    Result<void> DispatchWorkCurrent(std::shared_ptr<WorkTicket>);
    // Only owned Host payloads may outlive a bounded transaction wait. The
    // dependency edge is reserved before admission, not inferred after timeout.
    Result<void> DispatchAndWait(std::shared_ptr<WorkTicket>, WaitMode, std::uint64_t deadlineNs);
    Result<void> ReserveWorkCapacity(const std::shared_ptr<WorkTicket>&);
    Result<WorkObservation> InspectWork(const std::shared_ptr<WorkTicket>&) const;
    Result<void> CancelWork(const std::shared_ptr<WorkTicket>&);
    Result<std::shared_ptr<WorkTicket>> ClaimWorkCurrent(TyeAbiOpaqueHandle,
        const std::shared_ptr<WorkTicket>& expected = {});
    Result<void> FinishWorkCurrent(const std::shared_ptr<WorkTicket>&, bool success,
        std::uint64_t expectedSequence = 0);
    // The current Cleanup attempt physically returned without completing its
    // logical work. Keep its exact cell/pins/charge for a later owner attempt.
    // Only the lifecycle transaction decides whether a callback may be retried.
    Result<void> YieldCleanupWorkCurrent(const std::shared_ptr<WorkTicket>&,
        std::uint64_t expectedSequence);
    // Observation only: never pumps events, runs work, or performs task helping.
    Result<std::uint64_t> WaitForProgress(TyeAbiOpaqueHandle, std::uint64_t observed,
        std::uint64_t deadlineNs);
    static Result<std::shared_ptr<LocationDirectory>> Create(
        std::uint64_t provider, std::shared_ptr<BudgetLedger>, std::uint32_t capacity,
        const ThreadLifetimeIdentity::Storage* threadStorage = nullptr,
        std::shared_ptr<const void> implementationCode = {}, const HostCodeOwnerFactory* ownerFactory = nullptr);
    ~LocationDirectory();
    Result<TyeAbiOpaqueHandle> RegisterCurrent(const TyeLocationRegistrationV1&,
        std::shared_ptr<const void> trustedServiceCode);
    Result<std::shared_ptr<Lease>> Acquire(TyeAbiOpaqueHandle, LeaseKind);
    Result<TyeLocationHealthV1> Inspect(TyeAbiOpaqueHandle) const;
    Result<void> Wake(TyeAbiOpaqueHandle);
    Result<void> RequestClose(TyeAbiOpaqueHandle);
    Result<TyeLocationDriveReportV1> Drive(TyeAbiOpaqueHandle, const TyeLocationDriveRequestV1&);
    // Top-level Host safe point; bounded, current physical owner only. No
    // callback/Join caller may use it to enter unrelated business or lifecycle.
    void DriveCurrentOwner(std::uint64_t deadlineNs, std::uint32_t maxCallbacks = 1);
    Result<void> ResumeCurrent(TyeAbiOpaqueHandle, const TyeLocationResumeRequestV1&);
    Result<void> Unregister(TyeAbiOpaqueHandle);
    bool IsCurrentOwner(TyeAbiOpaqueHandle) const;
    bool OwnsServiceCurrent() const noexcept;
    bool MatchesRole(TyeAbiOpaqueHandle, std::uint64_t role) const;
    Result<TyeAbiOpaqueHandle> FindReadyRole(std::uint64_t role) const;
    bool UsesHostCustody(const std::shared_ptr<BudgetLedger>& ledger,
        const std::shared_ptr<const void>& code) const noexcept;
    static std::uint64_t NowNs() noexcept;
    // Internal Host storage uses the directory's existing ledger.
    Result<BudgetReservation> ReserveHostStorage(std::size_t bytes,
        BudgetAdmissionCategory category = BudgetAdmissionCategory::Ordinary);
private:
    struct State;
    explicit LocationDirectory(std::unique_ptr<State>);
    void DropLease(TyeAbiOpaqueHandle, LeaseKind) noexcept;
    void CollectCancelled(TyeAbiOpaqueHandle);
    void ReleasePreparedCapacity(WorkTicket&) noexcept;
    std::unique_ptr<State> _state;
    std::weak_ptr<LocationDirectory> _owner;
    std::shared_ptr<const void> _implementationCode;
    const HostCodeOwnerFactory* _ownerFactory = nullptr;
};
} // namespace tye
#endif
