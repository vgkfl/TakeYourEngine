#ifndef TYE_COMMON_BUDGET_LEDGER_HPP
#define TYE_COMMON_BUDGET_LEDGER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <utility>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

enum class BudgetSubsystem : std::uint8_t {
    Resource,
    Runtime,
    Module,
    Graph,
    Diagnostic,
    Count,
};

enum class BudgetValueKind : std::uint8_t {
    Known,
    Estimated,
    ExternalUnknown,
    Unavailable,
    Count,
};

enum class BudgetAdmissionCategory : std::uint8_t {
    Ordinary,
    Rollback,
    Stop,
    DiagnosticCritical,
    Retirement,
    Count,
};

enum class BudgetReservationState : std::uint8_t {
    Empty,
    Reserved,
    Committed,
    Released,
    Cancelled,
};

inline constexpr std::size_t BudgetSubsystemCount =
    static_cast<std::size_t>(BudgetSubsystem::Count);
inline constexpr std::size_t BudgetValueKindCount =
    static_cast<std::size_t>(BudgetValueKind::Count);
inline constexpr std::size_t BudgetAdmissionCategoryCount =
    static_cast<std::size_t>(BudgetAdmissionCategory::Count);
inline constexpr std::size_t BudgetEmergencyCategoryCount =
    BudgetAdmissionCategoryCount - 1;
inline constexpr std::size_t BudgetMaximumCriticalDiagnosticSlots = 64;
inline constexpr std::size_t BudgetEmergencyStorageBytesPerReservation = 32;

struct BudgetWatermarks final {
    std::uint64_t SoftLimit = 0;
    std::uint64_t AdmissionLimit = 0;
    std::uint64_t HardLimit = 0;
};

struct BudgetLedgerConfig final {
    BudgetWatermarks Global;
    std::array<BudgetWatermarks, BudgetSubsystemCount> Subsystems{};
    std::array<std::uint64_t, BudgetEmergencyCategoryCount>
        EmergencyCategoryBytes{};
    std::size_t ReservationSlots = 2048;
    std::size_t EmergencyReservationSlots = 512;
    std::size_t EmergencyArenaBytes = 512u * 1024u;
    std::size_t CriticalDiagnosticSlots = 32;
    std::uint64_t OpaqueModuleAdmissionCharge = 16u * 1024u * 1024u;
    std::uint64_t UnavailableMargin = 8u * 1024u * 1024u;
    std::uint32_t GraphEstimateVersion = 1;
    std::uint64_t DiagnosticReaderScratchLimit = 8u * 1024u * 1024u;
    std::uint32_t ModuleProtocolRecords = 1024;
    std::uint32_t ModuleMetadataRecords = 65536;
    std::uint64_t ModuleMetadataBytes = 16u * 1024u * 1024u;
    std::uint32_t PlanPolicyRevision = 1;
    std::uint32_t PlanSourceRecords = 65536;
    std::uint32_t PlanGenerationRecords = 262144;
    std::uint32_t PlanCandidateRecords = 1048576;
    std::uint64_t PlanSourceBytes = 16u * 1024u * 1024u;
    std::uint64_t PlanGenerationBytes = 64u * 1024u * 1024u;
    std::uint64_t PlanCandidateBytes = 256u * 1024u * 1024u;

    [[nodiscard]] static BudgetLedgerConfig Defaults() noexcept;
};

struct BudgetScopeOwner final {
    TypeId Domain = 0;
    std::uint64_t Primary = 0;
    std::uint64_t Generation = 0;
};

struct BudgetReservationRequest final {
    BudgetSubsystem Subsystem = BudgetSubsystem::Runtime;
    BudgetAdmissionCategory Category = BudgetAdmissionCategory::Ordinary;
    BudgetValueKind ValueKind = BudgetValueKind::Estimated;
    std::uint64_t Bytes = 0;
    std::uint32_t EstimateVersion = 0;
    BudgetScopeOwner Owner;
    std::uint64_t Ticket = 0;
    std::uint64_t BuildTicket = 0;
    std::size_t EmergencyStorageBytes = 0;
};

struct BudgetValueSnapshot final {
    BudgetValueKind Kind = BudgetValueKind::Known;
    std::uint64_t Bytes = 0;
    std::uint64_t Sources = 0;
    bool HasByteValue = true;
};

struct BudgetAccountSnapshot final {
    BudgetWatermarks Limits;
    std::uint64_t ChargedBytes = 0;
    std::uint64_t ReservedBytes = 0;
    std::uint64_t PolicyChargeBytes = 0;
    std::uint64_t HighWaterBytes = 0;
    std::array<std::uint64_t, BudgetAdmissionCategoryCount> CategoryBytes{};
    std::array<BudgetValueSnapshot, BudgetValueKindCount> Values{};
    std::uint64_t SoftLimitCrossings = 0;
    std::uint64_t AdmissionRejections = 0;
    std::uint64_t HardLimitRejections = 0;
};

struct BudgetSnapshot final {
    std::uint64_t Revision = 1;
    BudgetAccountSnapshot Global;
    std::array<BudgetAccountSnapshot, BudgetSubsystemCount> Subsystems{};
    std::array<std::uint64_t, BudgetEmergencyCategoryCount>
        EmergencyCategoryBytes{};
    std::array<std::uint64_t, BudgetEmergencyCategoryCount>
        EmergencyCategoryUsed{};
    std::uint64_t FailedOperations = 0;
    bool ReservationIdExhausted = false;
    bool Complete = true;
};

class BudgetLedger;

struct BudgetLedgerLifetime final {
    BudgetLedgerLifetime(
        BudgetLedger* ledger,
        std::size_t emergencyArenaBytes)
        : Ledger(ledger),
          EmergencyArena(
              std::make_unique<std::byte[]>(emergencyArenaBytes)),
          EmergencyArenaBytes(emergencyArenaBytes) {}

    std::mutex Mutex;
    std::atomic<BudgetLedger*> Ledger;
    std::unique_ptr<std::byte[]> EmergencyArena;
    std::size_t EmergencyArenaBytes = 0;
};

class BudgetReservation final {
public:
    BudgetReservation() noexcept = default;
    ~BudgetReservation();

    BudgetReservation(const BudgetReservation&) = delete;
    BudgetReservation& operator=(const BudgetReservation&) = delete;
    BudgetReservation(BudgetReservation&& other) noexcept;
    BudgetReservation& operator=(BudgetReservation&& other) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] BudgetReservationState State() const noexcept;
    [[nodiscard]] std::uint64_t Id() const noexcept { return _id; }
    [[nodiscard]] std::uint64_t Bytes() const noexcept { return _bytes; }
    [[nodiscard]] const BudgetReservationRequest& Request() const noexcept {
        return _request;
    }
    [[nodiscard]] std::span<std::byte> EmergencyStorage() const noexcept {
        if (_lifetime == nullptr) {
            return {};
        }
        return {_emergencyStorage, _emergencyStorageBytes};
    }

    Result<void> Commit();
    Result<void> Resize(std::uint64_t bytes);
    Result<void> ReclassifyValue(
        BudgetValueKind kind,
        std::uint32_t estimateVersion = 0);
    Result<void> Cancel();
    Result<void> Release();

private:
    friend class BudgetLedger;

    BudgetReservation(
        std::shared_ptr<BudgetLedgerLifetime> lifetime,
        std::size_t slot,
        std::uint64_t id,
        BudgetReservationRequest request,
        std::byte* emergencyStorage,
        std::size_t emergencyStorageBytes) noexcept;
    void Reset() noexcept;

    std::shared_ptr<BudgetLedgerLifetime> _lifetime;
    std::size_t _slot = std::numeric_limits<std::size_t>::max();
    std::uint64_t _id = 0;
    std::uint64_t _bytes = 0;
    BudgetReservationRequest _request;
    BudgetReservationState _state = BudgetReservationState::Empty;
    std::byte* _emergencyStorage = nullptr;
    std::size_t _emergencyStorageBytes = 0;
};

namespace budget_ledger_test {

using AdmissionHook = bool (*)(BudgetSubsystem) noexcept;
using InitializationHook = bool (*)() noexcept;
// Passive observation under the original ledger mutex. No allocation,
// blocking or runtime reentry is allowed in the test callback.
using RetirementHook = void (*)(const BudgetLedger*, std::uint64_t, BudgetReservationState) noexcept;
// Host facility fault injection at the original mutex acquisition, not an
// admission refusal/module callback. Default null; isolated fatal probes only.
using LockHook = void (*)();
void SetAdmissionHook(AdmissionHook hook) noexcept;
void SetInitializationHook(InitializationHook hook) noexcept;
void SetRetirementHook(RetirementHook hook) noexcept;
void SetLockHook(LockHook hook) noexcept;
// Forward-only positioning of a live original counter; never reopen exhaustion.
bool SetNextReservationId(BudgetLedger& ledger, std::uint64_t next) noexcept;
bool SetRevision(BudgetLedger& ledger, std::uint64_t revision) noexcept;

}  // namespace budget_ledger_test

class BudgetLedger final {
public:
    static Result<std::unique_ptr<BudgetLedger>> Create(
        BudgetLedgerConfig config);
    ~BudgetLedger();

    BudgetLedger(const BudgetLedger&) = delete;
    BudgetLedger& operator=(const BudgetLedger&) = delete;

    Result<BudgetReservation> Reserve(
        BudgetReservationRequest request);
    [[nodiscard]] BudgetSnapshot Snapshot() const;
    [[nodiscard]] const BudgetLedgerConfig& Config() const noexcept {
        return _config;
    }
    void CloseOrdinaryAdmission();
    void OpenOrdinaryAdmission();
    [[nodiscard]] bool OrdinaryAdmissionOpen() const;

private:
    friend class BudgetReservation;
    friend bool budget_ledger_test::SetNextReservationId(
        BudgetLedger& ledger, std::uint64_t next) noexcept;
    friend bool budget_ledger_test::SetRevision(
        BudgetLedger& ledger, std::uint64_t revision) noexcept;

    struct ReservationSlot;
    struct Account;

    explicit BudgetLedger(BudgetLedgerConfig config);
    Result<void> Transition(
        std::size_t slot,
        std::uint64_t id,
        BudgetReservationState expected,
        BudgetReservationState desired);
    Result<void> Resize(
        std::size_t slot,
        std::uint64_t id,
        BudgetReservationState state,
        std::uint64_t bytes);
    Result<void> ReclassifyValue(
        std::size_t slot,
        std::uint64_t id,
        BudgetReservationState state,
        BudgetValueKind kind,
        std::uint32_t estimateVersion);
    void RecordFailureLocked() noexcept;
    Result<void> CheckAdmissionLocked(
        const BudgetReservationRequest& request, std::uint64_t previousBytes);
    [[nodiscard]] std::pair<std::size_t, std::size_t>
    SlotRangeLocked(BudgetAdmissionCategory category) const noexcept;

    BudgetLedgerConfig _config;
    std::shared_ptr<BudgetLedgerLifetime> _lifetime;
    std::unique_ptr<ReservationSlot[]> _slots;
    std::array<std::size_t, BudgetAdmissionCategoryCount> _freeHeads{};
    mutable std::mutex _mutex;
    std::unique_ptr<Account> _global;
    std::array<std::unique_ptr<Account>, BudgetSubsystemCount> _subsystems;
    std::array<std::uint64_t, BudgetEmergencyCategoryCount>
        _emergencyCategoryUsed{};
    std::uint64_t _nextReservationId = 1;
    std::uint64_t _revision = 1;
    std::uint64_t _failedOperations = 0;
    bool _ordinaryAdmissionOpen = true;
    bool _reservationIdExhausted = false;
};

Result<void> ValidateBudgetLedgerConfig(
    const BudgetLedgerConfig& config);

// An aliasing shared_ptr to Value retains the original reservation through
// Value's complete destruction, including foreign payload/deleter callbacks.
template<class T>
struct BudgetOwnedValue final {
    std::shared_ptr<BudgetReservation> Budget;
    T Value;
};

[[nodiscard]] constexpr std::size_t BudgetSubsystemIndex(
    BudgetSubsystem subsystem) noexcept {
    return static_cast<std::size_t>(subsystem);
}

[[nodiscard]] constexpr std::size_t BudgetValueKindIndex(
    BudgetValueKind kind) noexcept {
    return static_cast<std::size_t>(kind);
}

[[nodiscard]] constexpr std::size_t BudgetCategoryIndex(
    BudgetAdmissionCategory category) noexcept {
    return static_cast<std::size_t>(category);
}

}  // namespace tye

#endif  // TYE_COMMON_BUDGET_LEDGER_HPP
