#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <system_error>
#include <utility>

namespace tye {

namespace {

std::atomic<budget_ledger_test::AdmissionHook> ActiveAdmissionHook{nullptr};
std::atomic<budget_ledger_test::InitializationHook>
    ActiveInitializationHook{nullptr};
std::atomic<budget_ledger_test::RetirementHook> ActiveRetirementHook{nullptr};
std::atomic<budget_ledger_test::LockHook> ActiveLockHook{nullptr};

std::unique_lock<std::mutex> LockBudgetMutex(std::mutex& mutex) {
    try {
        if (const auto hook = ActiveLockHook.load(std::memory_order_acquire)) hook();
        return std::unique_lock<std::mutex>(mutex);
    } catch (const std::system_error&) {
        // Stop at the original facility, before a C/transaction recovery
        // boundary can reinterpret broken synchronization as admission failure.
        std::fputs("TYE fatal: Host budget synchronization failed.\n", stderr);
        std::abort();
    }
}

[[nodiscard]] constexpr bool CheckedAdd(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

void SaturatingIncrement(std::uint64_t& value) noexcept {
    if (value != std::numeric_limits<std::uint64_t>::max()) {
        ++value;
    }
}

void AdvanceRevision(std::uint64_t& revision) noexcept {
    SaturatingIncrement(revision);
}

[[nodiscard]] constexpr bool IsKnown(BudgetSubsystem value) noexcept {
    return BudgetSubsystemIndex(value) < BudgetSubsystemCount;
}

[[nodiscard]] constexpr bool IsKnown(BudgetValueKind value) noexcept {
    return BudgetValueKindIndex(value) < BudgetValueKindCount;
}

[[nodiscard]] constexpr bool IsKnown(BudgetAdmissionCategory value) noexcept {
    return BudgetCategoryIndex(value) < BudgetAdmissionCategoryCount;
}

[[nodiscard]] constexpr bool IsEmergency(
    BudgetAdmissionCategory value) noexcept {
    return value != BudgetAdmissionCategory::Ordinary &&
           IsKnown(value);
}

[[nodiscard]] constexpr std::size_t EmergencyIndex(
    BudgetAdmissionCategory value) noexcept {
    return BudgetCategoryIndex(value) - 1;
}

}  // namespace

struct BudgetLedger::ReservationSlot final {
    std::uint64_t Id = 0;
    BudgetReservationRequest Request;
    BudgetReservationState State = BudgetReservationState::Empty;
    std::size_t NextFree = std::numeric_limits<std::size_t>::max();
};

struct BudgetLedger::Account final {
    BudgetWatermarks Limits;
    std::uint64_t ChargedBytes = 0;
    std::uint64_t ReservedBytes = 0;
    std::uint64_t PolicyChargeBytes = 0;
    std::uint64_t HighWaterBytes = 0;
    std::array<std::uint64_t, BudgetAdmissionCategoryCount> CategoryBytes{};
    std::array<std::uint64_t, BudgetValueKindCount> ValueBytes{};
    std::array<std::uint64_t, BudgetValueKindCount> ValueSources{};
    std::uint64_t SoftLimitCrossings = 0;
    std::uint64_t AdmissionRejections = 0;
    std::uint64_t HardLimitRejections = 0;
    bool AboveSoftLimit = false;
};

BudgetLedgerConfig BudgetLedgerConfig::Defaults() noexcept {
    constexpr std::uint64_t MiB = 1024u * 1024u;
    BudgetLedgerConfig result;
    result.Global = {1024u * MiB, 1536u * MiB, 1792u * MiB};
    result.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)] =
        {384u * MiB, 512u * MiB, 640u * MiB};
    result.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Runtime)] =
        {192u * MiB, 256u * MiB, 320u * MiB};
    result.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Module)] =
        {192u * MiB, 256u * MiB, 320u * MiB};
    result.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)] =
        {192u * MiB, 256u * MiB, 320u * MiB};
    result.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Diagnostic)] =
        {48u * MiB, 64u * MiB, 96u * MiB};
    result.EmergencyCategoryBytes = {
        64u * MiB,
        64u * MiB,
        32u * MiB,
        96u * MiB,
    };
    return result;
}

Result<void> ValidateBudgetLedgerConfig(
    const BudgetLedgerConfig& config) {
    const auto validWatermarks = [](const BudgetWatermarks& value) noexcept {
        return value.SoftLimit < value.AdmissionLimit &&
               value.AdmissionLimit < value.HardLimit;
    };
    if (!validWatermarks(config.Global)) {
        return Result<void>::Failure(
            "budget.config_watermarks_invalid",
            "Global budget watermarks must satisfy Soft < Admission < Hard.");
    }
    std::uint64_t subsystemAdmission = 0;
    for (const auto& limits : config.Subsystems) {
        if (!validWatermarks(limits)) {
            return Result<void>::Failure(
                "budget.config_watermarks_invalid",
                "Subsystem budget watermarks must satisfy Soft < Admission < Hard.");
        }
        if (!CheckedAdd(
                subsystemAdmission,
                limits.AdmissionLimit,
                subsystemAdmission)) {
            return Result<void>::Failure(
                "budget.config_overflow",
                "Subsystem admission limits overflow the budget value range.");
        }
    }
    if (subsystemAdmission > config.Global.AdmissionLimit) {
        return Result<void>::Failure(
            "budget.config_admission_sum_invalid",
            "Subsystem admission limits exceed the global admission limit.");
    }
    std::uint64_t emergency = 0;
    for (const auto bytes : config.EmergencyCategoryBytes) {
        if (bytes == 0 || !CheckedAdd(emergency, bytes, emergency)) {
            return Result<void>::Failure(
                "budget.config_emergency_invalid",
                "Emergency category shares must be non-zero and cannot overflow.");
        }
    }
    if (emergency > config.Global.HardLimit - config.Global.AdmissionLimit) {
        return Result<void>::Failure(
            "budget.config_emergency_invalid",
            "Emergency category shares exceed the global emergency reserve.");
    }
    if (config.ReservationSlots <= config.EmergencyReservationSlots ||
        config.EmergencyReservationSlots < BudgetEmergencyCategoryCount ||
        config.EmergencyArenaBytes /
                config.EmergencyReservationSlots <
            BudgetEmergencyStorageBytesPerReservation ||
        config.CriticalDiagnosticSlots == 0 ||
        config.CriticalDiagnosticSlots >
            BudgetMaximumCriticalDiagnosticSlots ||
        config.OpaqueModuleAdmissionCharge == 0 ||
        config.GraphEstimateVersion == 0 ||
        config.DiagnosticReaderScratchLimit == 0 || config.ModuleProtocolRecords == 0 ||
        config.ModuleMetadataRecords == 0 || config.ModuleMetadataBytes == 0 ||
        !config.PlanPolicyRevision || !config.PlanSourceRecords || !config.PlanGenerationRecords ||
        !config.PlanCandidateRecords || !config.PlanSourceBytes || !config.PlanGenerationBytes ||
        !config.PlanCandidateBytes || config.PlanSourceRecords > config.PlanGenerationRecords ||
        config.PlanGenerationRecords > config.PlanCandidateRecords ||
        config.PlanSourceBytes > config.PlanGenerationBytes || config.PlanGenerationBytes > config.PlanCandidateBytes) {
        return Result<void>::Failure(
            "budget.config_capacity_invalid",
            "Budget slot, arena, opaque charge, estimate and scratch capacities must be non-zero.");
    }
    return Result<void>::Success();
}

BudgetLedger::BudgetLedger(BudgetLedgerConfig config)
    : _config(std::move(config)),
      _lifetime(std::make_shared<BudgetLedgerLifetime>(
          this, _config.EmergencyArenaBytes)),
      _slots(std::make_unique<ReservationSlot[]>(_config.ReservationSlots)),
      _global(std::make_unique<Account>()) {
    _global->Limits = _config.Global;
    for (std::size_t index = 0; index < BudgetSubsystemCount; ++index) {
        _subsystems[index] = std::make_unique<Account>();
        _subsystems[index]->Limits = _config.Subsystems[index];
    }
    for (std::size_t category = 0; category < BudgetAdmissionCategoryCount; ++category) {
        const auto [begin, end] = SlotRangeLocked(static_cast<BudgetAdmissionCategory>(category));
        _freeHeads[category] = begin;
        for (auto slot = begin; slot < end; ++slot)
            _slots[slot].NextFree = slot + 1 < end ? slot + 1 : std::numeric_limits<std::size_t>::max();
    }
}

BudgetLedger::~BudgetLedger() {
    auto lock = LockBudgetMutex(_lifetime->Mutex);
    _lifetime->Ledger.store(nullptr, std::memory_order_release);
}

Result<std::unique_ptr<BudgetLedger>> BudgetLedger::Create(
    BudgetLedgerConfig config) {
    auto valid = ValidateBudgetLedgerConfig(config);
    if (!valid) {
        return Result<std::unique_ptr<BudgetLedger>>::Failure(valid.GetError());
    }
    try {
        const auto hook =
            ActiveInitializationHook.load(std::memory_order_acquire);
        if (hook != nullptr && !hook()) {
            return Result<std::unique_ptr<BudgetLedger>>::Failure(
                "budget.emergency_storage_allocation_failed",
                "Budget emergency storage allocation failed by injection.");
        }
        return Result<std::unique_ptr<BudgetLedger>>::Success(
            std::unique_ptr<BudgetLedger>(
                new BudgetLedger(std::move(config))));
    } catch (const std::bad_alloc&) {
        return Result<std::unique_ptr<BudgetLedger>>::Failure(
            "budget.emergency_storage_allocation_failed",
            "Budget reservation and emergency storage could not be preallocated.");
    } catch (...) {
        return Result<std::unique_ptr<BudgetLedger>>::Failure(
            "budget.initialization_failed",
            "Budget ledger initialization failed.");
    }
}

Result<void> BudgetLedger::CheckAdmissionLocked(
    const BudgetReservationRequest& request, std::uint64_t previousBytes) {
    auto& subsystem = *_subsystems[BudgetSubsystemIndex(
        request.Subsystem)];
    if (request.Category == BudgetAdmissionCategory::Ordinary &&
        !_ordinaryAdmissionOpen) {
        SaturatingIncrement(subsystem.AdmissionRejections);
        SaturatingIncrement(_global->AdmissionRejections);
        AdvanceRevision(_revision);
        return Result<void>::Failure(
            "budget.admission_closed",
            "Ordinary budget admission is closed.");
    }
    std::uint64_t globalTotal = 0;
    std::uint64_t subsystemTotal = 0;
    if (!CheckedAdd(_global->ChargedBytes, _global->ReservedBytes,
                    globalTotal) ||
        globalTotal < previousBytes ||
        !CheckedAdd(globalTotal - previousBytes, request.Bytes, globalTotal) ||
        !CheckedAdd(subsystem.ChargedBytes, subsystem.ReservedBytes,
                    subsystemTotal) ||
        subsystemTotal < previousBytes ||
        !CheckedAdd(subsystemTotal - previousBytes, request.Bytes, subsystemTotal)) {
        SaturatingIncrement(_global->HardLimitRejections);
        SaturatingIncrement(subsystem.HardLimitRejections);
        AdvanceRevision(_revision);
        return Result<void>::Failure(
            "budget.hard_limit_exceeded",
            "Budget admission arithmetic overflowed.");
    }

    const auto limit = request.Category == BudgetAdmissionCategory::Ordinary
                           ? _config.Global.AdmissionLimit
                           : _config.Global.HardLimit;
    const auto subsystemLimit =
        request.Category == BudgetAdmissionCategory::Ordinary
            ? subsystem.Limits.AdmissionLimit
            : subsystem.Limits.HardLimit;
    if (globalTotal > limit || subsystemTotal > subsystemLimit) {
        auto& globalCounter =
            request.Category == BudgetAdmissionCategory::Ordinary
                ? _global->AdmissionRejections
                : _global->HardLimitRejections;
        auto& subsystemCounter =
            request.Category == BudgetAdmissionCategory::Ordinary
                ? subsystem.AdmissionRejections
                : subsystem.HardLimitRejections;
        SaturatingIncrement(globalCounter);
        SaturatingIncrement(subsystemCounter);
        AdvanceRevision(_revision);
        return Result<void>::Failure(
            request.Category == BudgetAdmissionCategory::Ordinary
                ? "budget.admission_limit_exceeded"
                : "budget.hard_limit_exceeded",
            "The global or subsystem budget limit would be exceeded.");
    }
    if (IsEmergency(request.Category)) {
        const auto category = EmergencyIndex(request.Category);
        std::uint64_t categoryTotal = 0;
        if (_emergencyCategoryUsed[category] < previousBytes || !CheckedAdd(
                _emergencyCategoryUsed[category] - previousBytes,
                request.Bytes,
                categoryTotal) ||
            categoryTotal > _config.EmergencyCategoryBytes[category]) {
            SaturatingIncrement(_global->HardLimitRejections);
            SaturatingIncrement(subsystem.HardLimitRejections);
            AdvanceRevision(_revision);
            return Result<void>::Failure(
                "budget.hard_limit_exceeded",
                "The requested emergency category share is exhausted.");
        }
    }

    const auto hook = ActiveAdmissionHook.load(std::memory_order_acquire);
    if (hook != nullptr && !hook(request.Subsystem)) {
        RecordFailureLocked();
        return Result<void>::Failure(
            "budget.admission_injected_failure",
            "Budget admission failed before any ledger state changed.");
    }

    return Result<void>::Success();
}

Result<BudgetReservation> BudgetLedger::Reserve(
    BudgetReservationRequest request) {
    try {
        auto lock = LockBudgetMutex(_mutex);
        if (!IsKnown(request.Subsystem) || !IsKnown(request.Category) ||
            !IsKnown(request.ValueKind)) {
            RecordFailureLocked();
            return Result<BudgetReservation>::Failure(
                "budget.reservation_invalid",
                "The budget reservation contains an unknown enum value.");
        }
        auto admission = CheckAdmissionLocked(request, 0);
        if (!admission) {
            return Result<BudgetReservation>::Failure(admission.GetError());
        }
        if (_reservationIdExhausted || _nextReservationId == 0) {
            _reservationIdExhausted = true;
            RecordFailureLocked();
            return Result<BudgetReservation>::Failure(
                "budget.reservation_exhausted",
                "Budget reservation identities are exhausted.");
        }

        const auto category = BudgetCategoryIndex(request.Category);
        const auto slotIndex = _freeHeads[category];
        if (slotIndex == std::numeric_limits<std::size_t>::max()) {
            RecordFailureLocked();
            return Result<BudgetReservation>::Failure(
                "budget.reservation_capacity_exhausted",
                request.Category == BudgetAdmissionCategory::Ordinary
                    ? "The ordinary budget reservation registry is full."
                    : "The fixed reservation slots for this emergency category are full.");
        }

        std::byte* emergencyStorage = nullptr;
        std::size_t emergencyStorageBytes = 0;
        if (IsEmergency(request.Category)) {
            const auto ordinarySlots =
                _config.ReservationSlots - _config.EmergencyReservationSlots;
            const auto emergencySlot = slotIndex - ordinarySlots;
            const auto stride =
                _config.EmergencyArenaBytes /
                _config.EmergencyReservationSlots;
            if (request.EmergencyStorageBytes > stride) {
                RecordFailureLocked();
                return Result<BudgetReservation>::Failure(
                    "budget.emergency_storage_exhausted",
                    "The emergency reservation requires more fixed storage than one slot owns.");
            }
            emergencyStorage =
                _lifetime->EmergencyArena.get() + emergencySlot * stride;
            emergencyStorageBytes = request.EmergencyStorageBytes;
        } else if (request.EmergencyStorageBytes != 0) {
            RecordFailureLocked();
            return Result<BudgetReservation>::Failure(
                "budget.reservation_invalid",
                "Ordinary reservations cannot request emergency storage.");
        }

        auto& subsystem = *_subsystems[BudgetSubsystemIndex(request.Subsystem)];

        const auto id = TakeIdentity(_nextReservationId);
        _reservationIdExhausted = _nextReservationId == 0;
        auto& slot = _slots[slotIndex];
        // All fallible admission and storage checks precede this unlink.
        _freeHeads[category] = slot.NextFree;
        slot.NextFree = std::numeric_limits<std::size_t>::max();
        slot.Id = id;
        slot.Request = request;
        slot.State = BudgetReservationState::Reserved;
        _global->ReservedBytes += request.Bytes;
        subsystem.ReservedBytes += request.Bytes;
        _global->CategoryBytes[category] += request.Bytes;
        subsystem.CategoryBytes[category] += request.Bytes;
        const auto kind = BudgetValueKindIndex(request.ValueKind);
        SaturatingIncrement(_global->ValueSources[kind]);
        SaturatingIncrement(subsystem.ValueSources[kind]);
        if (request.ValueKind == BudgetValueKind::Known ||
            request.ValueKind == BudgetValueKind::Estimated) {
            _global->ValueBytes[kind] += request.Bytes;
            subsystem.ValueBytes[kind] += request.Bytes;
        } else {
            _global->PolicyChargeBytes += request.Bytes;
            subsystem.PolicyChargeBytes += request.Bytes;
        }
        if (IsEmergency(request.Category)) {
            _emergencyCategoryUsed[EmergencyIndex(request.Category)] +=
                request.Bytes;
        }
        const auto updateHighWater = [](Account& account) noexcept {
            const auto total = account.ChargedBytes + account.ReservedBytes;
            account.HighWaterBytes = std::max(account.HighWaterBytes, total);
            const auto above = total >= account.Limits.SoftLimit;
            if (above != account.AboveSoftLimit) {
                SaturatingIncrement(account.SoftLimitCrossings);
                account.AboveSoftLimit = above;
            }
        };
        updateHighWater(*_global);
        updateHighWater(subsystem);
        AdvanceRevision(_revision);
        return Result<BudgetReservation>::Success(BudgetReservation(
            _lifetime,
            slotIndex,
            id,
            request,
            emergencyStorage,
            emergencyStorageBytes));
    } catch (...) {
        return Result<BudgetReservation>::Failure(
            "budget.reservation_failed",
            "Budget reservation failed before a token was returned.");
    }
}

Result<void> BudgetLedger::Transition(
    std::size_t slotIndex,
    std::uint64_t id,
    BudgetReservationState expected,
    BudgetReservationState desired) {
    try {
        auto lock = LockBudgetMutex(_mutex);
        if (slotIndex >= _config.ReservationSlots || id == 0) {
            RecordFailureLocked();
            return Result<void>::Failure(
                "budget.reservation_invalid",
                "The budget reservation identity is invalid.");
        }
        auto& slot = _slots[slotIndex];
        if (slot.Id != id || slot.State != expected) {
            RecordFailureLocked();
            return Result<void>::Failure(
                "budget.reservation_invalid",
                "The budget reservation state or owner does not match.");
        }
        auto& subsystem = *_subsystems[BudgetSubsystemIndex(
            slot.Request.Subsystem)];
        if (expected == BudgetReservationState::Reserved &&
            desired == BudgetReservationState::Committed) {
            _global->ReservedBytes -= slot.Request.Bytes;
            subsystem.ReservedBytes -= slot.Request.Bytes;
            _global->ChargedBytes += slot.Request.Bytes;
            subsystem.ChargedBytes += slot.Request.Bytes;
            slot.State = desired;
            AdvanceRevision(_revision);
            return Result<void>::Success();
        }
        if ((expected == BudgetReservationState::Reserved &&
             desired == BudgetReservationState::Cancelled) ||
            (expected == BudgetReservationState::Committed &&
             desired == BudgetReservationState::Released)) {
            if (expected == BudgetReservationState::Reserved) {
                _global->ReservedBytes -= slot.Request.Bytes;
                subsystem.ReservedBytes -= slot.Request.Bytes;
            } else {
                _global->ChargedBytes -= slot.Request.Bytes;
                subsystem.ChargedBytes -= slot.Request.Bytes;
            }
            const auto category = BudgetCategoryIndex(slot.Request.Category);
            _global->CategoryBytes[category] -= slot.Request.Bytes;
            subsystem.CategoryBytes[category] -= slot.Request.Bytes;
            const auto kind = BudgetValueKindIndex(slot.Request.ValueKind);
            if (_global->ValueSources[kind] != 0) {
                --_global->ValueSources[kind];
            }
            if (subsystem.ValueSources[kind] != 0) {
                --subsystem.ValueSources[kind];
            }
            if (slot.Request.ValueKind == BudgetValueKind::Known ||
                slot.Request.ValueKind == BudgetValueKind::Estimated) {
                _global->ValueBytes[kind] -= slot.Request.Bytes;
                subsystem.ValueBytes[kind] -= slot.Request.Bytes;
            } else {
                _global->PolicyChargeBytes -= slot.Request.Bytes;
                subsystem.PolicyChargeBytes -= slot.Request.Bytes;
            }
            if (IsEmergency(slot.Request.Category)) {
                _emergencyCategoryUsed[EmergencyIndex(slot.Request.Category)] -=
                    slot.Request.Bytes;
                const auto ordinarySlots =
                    _config.ReservationSlots -
                    _config.EmergencyReservationSlots;
                const auto stride =
                    _config.EmergencyArenaBytes /
                    _config.EmergencyReservationSlots;
                std::fill_n(
                    _lifetime->EmergencyArena.get() +
                        (slotIndex - ordinarySlots) * stride,
                    stride,
                    std::byte{});
            }
            const auto updateSoft = [](Account& account) noexcept {
                const auto total = account.ChargedBytes + account.ReservedBytes;
                const auto above = total >= account.Limits.SoftLimit;
                if (above != account.AboveSoftLimit) {
                    SaturatingIncrement(account.SoftLimitCrossings);
                    account.AboveSoftLimit = above;
                }
            };
            updateSoft(*_global);
            updateSoft(subsystem);
            slot = ReservationSlot{};
            slot.NextFree = _freeHeads[category];
            _freeHeads[category] = slotIndex;
            AdvanceRevision(_revision);
            if (const auto hook = ActiveRetirementHook.load(std::memory_order_acquire))
                hook(this, id, desired);
            return Result<void>::Success();
        }
        RecordFailureLocked();
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "The requested budget reservation transition is invalid.");
    } catch (...) {
        return Result<void>::Failure(
            "budget.reservation_failed",
            "The budget reservation transition failed.");
    }
}

Result<void> BudgetLedger::Resize(
    std::size_t slotIndex,
    std::uint64_t id,
    BudgetReservationState state,
    std::uint64_t bytes) {
    auto lock = LockBudgetMutex(_mutex);
    if (slotIndex >= _config.ReservationSlots || id == 0 ||
        (state != BudgetReservationState::Reserved &&
         state != BudgetReservationState::Committed)) {
        RecordFailureLocked();
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "Only a live reservation can change its byte charge.");
    }
    auto& slot = _slots[slotIndex];
    if (slot.Id != id || slot.State != state) {
        RecordFailureLocked();
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "The budget reservation identity changed before resize.");
    }
    const auto oldBytes = slot.Request.Bytes;
    if (oldBytes == bytes) {
        return Result<void>::Success();
    }
    if (bytes > oldBytes) {
        auto request = slot.Request;
        request.Bytes = bytes;
        auto admission = CheckAdmissionLocked(request, oldBytes);
        if (!admission) return admission;
    }
    auto& subsystem = *_subsystems[BudgetSubsystemIndex(slot.Request.Subsystem)];
    const auto ordinary = slot.Request.Category == BudgetAdmissionCategory::Ordinary;
    auto& globalStateBytes = state == BudgetReservationState::Reserved
                                 ? _global->ReservedBytes
                                 : _global->ChargedBytes;
    auto& subsystemStateBytes = state == BudgetReservationState::Reserved
                                    ? subsystem.ReservedBytes
                                    : subsystem.ChargedBytes;
    globalStateBytes = globalStateBytes - oldBytes + bytes;
    subsystemStateBytes = subsystemStateBytes - oldBytes + bytes;
    const auto category = BudgetCategoryIndex(slot.Request.Category);
    _global->CategoryBytes[category] =
        _global->CategoryBytes[category] - oldBytes + bytes;
    subsystem.CategoryBytes[category] =
        subsystem.CategoryBytes[category] - oldBytes + bytes;
    const auto kind = BudgetValueKindIndex(slot.Request.ValueKind);
    if (slot.Request.ValueKind == BudgetValueKind::Known ||
        slot.Request.ValueKind == BudgetValueKind::Estimated) {
        _global->ValueBytes[kind] =
            _global->ValueBytes[kind] - oldBytes + bytes;
        subsystem.ValueBytes[kind] =
            subsystem.ValueBytes[kind] - oldBytes + bytes;
    } else {
        _global->PolicyChargeBytes =
            _global->PolicyChargeBytes - oldBytes + bytes;
        subsystem.PolicyChargeBytes =
            subsystem.PolicyChargeBytes - oldBytes + bytes;
    }
    if (!ordinary) {
        const auto emergency = EmergencyIndex(slot.Request.Category);
        _emergencyCategoryUsed[emergency] =
            _emergencyCategoryUsed[emergency] - oldBytes + bytes;
    }
    slot.Request.Bytes = bytes;
    const auto update = [](Account& account) noexcept {
        const auto total = account.ChargedBytes + account.ReservedBytes;
        account.HighWaterBytes = std::max(account.HighWaterBytes, total);
        const auto above = total >= account.Limits.SoftLimit;
        if (above != account.AboveSoftLimit) {
            SaturatingIncrement(account.SoftLimitCrossings);
            account.AboveSoftLimit = above;
        }
    };
    update(*_global);
    update(subsystem);
    AdvanceRevision(_revision);
    return Result<void>::Success();
}

Result<void> BudgetLedger::ReclassifyValue(
    std::size_t slotIndex,
    std::uint64_t id,
    BudgetReservationState state,
    BudgetValueKind kind,
    std::uint32_t estimateVersion) {
    auto lock = LockBudgetMutex(_mutex);
    if (slotIndex >= _config.ReservationSlots || id == 0 || !IsKnown(kind) ||
        (state != BudgetReservationState::Reserved &&
         state != BudgetReservationState::Committed)) {
        RecordFailureLocked();
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "The value reclassification request is invalid.");
    }
    auto& slot = _slots[slotIndex];
    if (slot.Id != id || slot.State != state) {
        RecordFailureLocked();
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "The budget reservation identity changed before reclassification.");
    }
    if (slot.Request.ValueKind == kind &&
        slot.Request.EstimateVersion == estimateVersion) {
        return Result<void>::Success();
    }
    auto& subsystem = *_subsystems[BudgetSubsystemIndex(
        slot.Request.Subsystem)];
    const auto oldKind = BudgetValueKindIndex(slot.Request.ValueKind);
    const auto newKind = BudgetValueKindIndex(kind);
    const auto bytes = slot.Request.Bytes;
    if (_global->ValueSources[oldKind] != 0) {
        --_global->ValueSources[oldKind];
    }
    if (subsystem.ValueSources[oldKind] != 0) {
        --subsystem.ValueSources[oldKind];
    }
    SaturatingIncrement(_global->ValueSources[newKind]);
    SaturatingIncrement(subsystem.ValueSources[newKind]);
    const auto oldMeasured =
        slot.Request.ValueKind == BudgetValueKind::Known ||
        slot.Request.ValueKind == BudgetValueKind::Estimated;
    const auto newMeasured = kind == BudgetValueKind::Known ||
                             kind == BudgetValueKind::Estimated;
    if (oldMeasured) {
        _global->ValueBytes[oldKind] -= bytes;
        subsystem.ValueBytes[oldKind] -= bytes;
    } else {
        _global->PolicyChargeBytes -= bytes;
        subsystem.PolicyChargeBytes -= bytes;
    }
    if (newMeasured) {
        _global->ValueBytes[newKind] += bytes;
        subsystem.ValueBytes[newKind] += bytes;
    } else {
        _global->PolicyChargeBytes += bytes;
        subsystem.PolicyChargeBytes += bytes;
    }
    slot.Request.ValueKind = kind;
    slot.Request.EstimateVersion = estimateVersion;
    AdvanceRevision(_revision);
    return Result<void>::Success();
}

BudgetSnapshot BudgetLedger::Snapshot() const {
    auto lock = LockBudgetMutex(_mutex);
    BudgetSnapshot result;
    result.Revision = _revision;
    result.EmergencyCategoryBytes = _config.EmergencyCategoryBytes;
    result.EmergencyCategoryUsed = _emergencyCategoryUsed;
    result.FailedOperations = _failedOperations;
    result.ReservationIdExhausted = _reservationIdExhausted;
    const auto copy = [](const Account& source) noexcept {
        BudgetAccountSnapshot target;
        target.Limits = source.Limits;
        target.ChargedBytes = source.ChargedBytes;
        target.ReservedBytes = source.ReservedBytes;
        target.PolicyChargeBytes = source.PolicyChargeBytes;
        target.HighWaterBytes = source.HighWaterBytes;
        target.CategoryBytes = source.CategoryBytes;
        target.SoftLimitCrossings = source.SoftLimitCrossings;
        target.AdmissionRejections = source.AdmissionRejections;
        target.HardLimitRejections = source.HardLimitRejections;
        for (std::size_t index = 0; index < BudgetValueKindCount; ++index) {
            const auto kind = static_cast<BudgetValueKind>(index);
            target.Values[index] = BudgetValueSnapshot{
                kind,
                source.ValueBytes[index],
                source.ValueSources[index],
                kind == BudgetValueKind::Known ||
                    kind == BudgetValueKind::Estimated,
            };
        }
        return target;
    };
    result.Global = copy(*_global);
    for (std::size_t index = 0; index < BudgetSubsystemCount; ++index) {
        result.Subsystems[index] = copy(*_subsystems[index]);
    }
    return result;
}

void BudgetLedger::CloseOrdinaryAdmission() {
    auto lock = LockBudgetMutex(_mutex);
    if (_ordinaryAdmissionOpen) {
        _ordinaryAdmissionOpen = false;
        AdvanceRevision(_revision);
    }
}

void BudgetLedger::OpenOrdinaryAdmission() {
    auto lock = LockBudgetMutex(_mutex);
    if (!_ordinaryAdmissionOpen) {
        _ordinaryAdmissionOpen = true;
        AdvanceRevision(_revision);
    }
}

bool BudgetLedger::OrdinaryAdmissionOpen() const {
    auto lock = LockBudgetMutex(_mutex);
    return _ordinaryAdmissionOpen;
}

void BudgetLedger::RecordFailureLocked() noexcept {
    SaturatingIncrement(_failedOperations);
    AdvanceRevision(_revision);
}

std::pair<std::size_t, std::size_t> BudgetLedger::SlotRangeLocked(
    BudgetAdmissionCategory category) const noexcept {
    const auto ordinarySlots =
        _config.ReservationSlots - _config.EmergencyReservationSlots;
    if (category == BudgetAdmissionCategory::Ordinary) {
        return {0, ordinarySlots};
    }
    const auto categoryIndex = EmergencyIndex(category);
    const auto base =
        _config.EmergencyReservationSlots / BudgetEmergencyCategoryCount;
    const auto remainder =
        _config.EmergencyReservationSlots % BudgetEmergencyCategoryCount;
    const auto before = categoryIndex * base +
                        std::min(categoryIndex, remainder);
    const auto count = base + (categoryIndex < remainder ? 1u : 0u);
    return {ordinarySlots + before, ordinarySlots + before + count};
}

BudgetReservation::BudgetReservation(
    std::shared_ptr<BudgetLedgerLifetime> lifetime,
    std::size_t slot,
    std::uint64_t id,
    BudgetReservationRequest request,
    std::byte* emergencyStorage,
    std::size_t emergencyStorageBytes) noexcept
    : _lifetime(std::move(lifetime)),
      _slot(slot),
      _id(id),
      _bytes(request.Bytes),
      _request(request),
      _state(BudgetReservationState::Reserved),
      _emergencyStorage(emergencyStorage),
      _emergencyStorageBytes(emergencyStorageBytes) {}

BudgetReservation::~BudgetReservation() {
    Reset();
}

BudgetReservation::BudgetReservation(BudgetReservation&& other) noexcept
    : _lifetime(std::move(other._lifetime)),
      _slot(std::exchange(
          other._slot, std::numeric_limits<std::size_t>::max())),
      _id(std::exchange(other._id, 0)),
      _bytes(std::exchange(other._bytes, 0)),
      _request(other._request),
      _state(std::exchange(other._state, BudgetReservationState::Empty)),
      _emergencyStorage(std::exchange(other._emergencyStorage, nullptr)),
      _emergencyStorageBytes(std::exchange(
          other._emergencyStorageBytes, 0)) {}

BudgetReservation& BudgetReservation::operator=(
    BudgetReservation&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    Reset();
    _lifetime = std::move(other._lifetime);
    _slot = std::exchange(
        other._slot, std::numeric_limits<std::size_t>::max());
    _id = std::exchange(other._id, 0);
    _bytes = std::exchange(other._bytes, 0);
    _request = other._request;
    _state = std::exchange(other._state, BudgetReservationState::Empty);
    _emergencyStorage = std::exchange(other._emergencyStorage, nullptr);
    _emergencyStorageBytes = std::exchange(
        other._emergencyStorageBytes, 0);
    return *this;
}

BudgetReservation::operator bool() const noexcept {
    return _lifetime != nullptr &&
           _lifetime->Ledger.load(std::memory_order_acquire) != nullptr &&
           _id != 0 &&
           (_state == BudgetReservationState::Reserved ||
            _state == BudgetReservationState::Committed);
}

BudgetReservationState BudgetReservation::State() const noexcept {
    return _state;
}

Result<void> BudgetReservation::Commit() {
    if (_lifetime == nullptr || _state != BudgetReservationState::Reserved) {
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "Only a reserved budget token can be committed.");
    }
    auto lifetimeLock = LockBudgetMutex(_lifetime->Mutex);
    auto* ledger = _lifetime->Ledger.load(std::memory_order_acquire);
    if (ledger == nullptr) {
        return Result<void>::Failure(
            "budget.ledger_expired",
            "The budget ledger expired before the token was committed.");
    }
    auto result = ledger->Transition(
        _slot,
        _id,
        BudgetReservationState::Reserved,
        BudgetReservationState::Committed);
    if (result) {
        _state = BudgetReservationState::Committed;
    }
    return result;
}

Result<void> BudgetReservation::Resize(std::uint64_t bytes) {
    if (_lifetime == nullptr ||
        (_state != BudgetReservationState::Reserved &&
         _state != BudgetReservationState::Committed)) {
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "Only a live budget token can be resized.");
    }
    auto lifetimeLock = LockBudgetMutex(_lifetime->Mutex);
    auto* ledger = _lifetime->Ledger.load(std::memory_order_acquire);
    if (ledger == nullptr) {
        return Result<void>::Failure(
            "budget.ledger_expired",
            "The budget ledger expired before the token was resized.");
    }
    auto result = ledger->Resize(_slot, _id, _state, bytes);
    if (result) {
        _bytes = bytes;
        _request.Bytes = bytes;
    }
    return result;
}

Result<void> BudgetReservation::ReclassifyValue(
    BudgetValueKind kind,
    std::uint32_t estimateVersion) {
    if (_lifetime == nullptr ||
        (_state != BudgetReservationState::Reserved &&
         _state != BudgetReservationState::Committed)) {
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "Only a live budget token can be reclassified.");
    }
    auto lifetimeLock = LockBudgetMutex(_lifetime->Mutex);
    auto* ledger = _lifetime->Ledger.load(std::memory_order_acquire);
    if (ledger == nullptr) {
        return Result<void>::Failure(
            "budget.ledger_expired",
            "The budget ledger expired before the token was reclassified.");
    }
    auto result = ledger->ReclassifyValue(
        _slot, _id, _state, kind, estimateVersion);
    if (result) {
        _request.ValueKind = kind;
        _request.EstimateVersion = estimateVersion;
    }
    return result;
}

Result<void> BudgetReservation::Cancel() {
    if (_lifetime == nullptr || _state != BudgetReservationState::Reserved) {
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "Only a reserved budget token can be cancelled.");
    }
    auto lifetimeLock = LockBudgetMutex(_lifetime->Mutex);
    auto* ledger = _lifetime->Ledger.load(std::memory_order_acquire);
    if (ledger == nullptr) {
        return Result<void>::Failure(
            "budget.ledger_expired",
            "The budget ledger expired before the token was cancelled.");
    }
    auto result = ledger->Transition(
        _slot,
        _id,
        BudgetReservationState::Reserved,
        BudgetReservationState::Cancelled);
    if (result) {
        _state = BudgetReservationState::Cancelled;
        _lifetime.reset();
        _emergencyStorage = nullptr;
        _emergencyStorageBytes = 0;
    }
    return result;
}

Result<void> BudgetReservation::Release() {
    if (_lifetime == nullptr || _state != BudgetReservationState::Committed) {
        return Result<void>::Failure(
            "budget.reservation_invalid",
            "Only a committed budget token can be released.");
    }
    auto lifetimeLock = LockBudgetMutex(_lifetime->Mutex);
    auto* ledger = _lifetime->Ledger.load(std::memory_order_acquire);
    if (ledger == nullptr) {
        return Result<void>::Failure(
            "budget.ledger_expired",
            "The budget ledger expired before the token was released.");
    }
    auto result = ledger->Transition(
        _slot,
        _id,
        BudgetReservationState::Committed,
        BudgetReservationState::Released);
    if (result) {
        _state = BudgetReservationState::Released;
        _lifetime.reset();
        _emergencyStorage = nullptr;
        _emergencyStorageBytes = 0;
    }
    return result;
}

void BudgetReservation::Reset() noexcept {
    if (_lifetime == nullptr) {
        return;
    }
    try {
        auto lifetimeLock = LockBudgetMutex(_lifetime->Mutex);
        auto* ledger = _lifetime->Ledger.load(std::memory_order_acquire);
        if (ledger != nullptr && _state == BudgetReservationState::Reserved) {
            static_cast<void>(ledger->Transition(
                _slot,
                _id,
                BudgetReservationState::Reserved,
                BudgetReservationState::Cancelled));
        } else if (ledger != nullptr &&
                   _state == BudgetReservationState::Committed) {
            static_cast<void>(ledger->Transition(
                _slot,
                _id,
                BudgetReservationState::Committed,
                BudgetReservationState::Released));
        }
    } catch (...) {
    }
    _lifetime.reset();
    _slot = std::numeric_limits<std::size_t>::max();
    _id = 0;
    _bytes = 0;
    _state = BudgetReservationState::Empty;
    _emergencyStorage = nullptr;
    _emergencyStorageBytes = 0;
}

namespace budget_ledger_test {

void SetAdmissionHook(AdmissionHook hook) noexcept {
    ActiveAdmissionHook.store(hook, std::memory_order_release);
}

void SetInitializationHook(InitializationHook hook) noexcept {
    ActiveInitializationHook.store(hook, std::memory_order_release);
}
void SetRetirementHook(RetirementHook hook) noexcept {
    ActiveRetirementHook.store(hook, std::memory_order_release);
}
void SetLockHook(LockHook hook) noexcept {
    ActiveLockHook.store(hook, std::memory_order_release);
}

bool SetNextReservationId(
    BudgetLedger& ledger, std::uint64_t next) noexcept {
    auto lock = LockBudgetMutex(ledger._mutex);
    if (next == 0 || ledger._nextReservationId == 0 ||
        ledger._reservationIdExhausted || next < ledger._nextReservationId)
        return false;
    ledger._nextReservationId = next;
    return true;
}

bool SetRevision(BudgetLedger& ledger, std::uint64_t revision) noexcept {
    auto lock = LockBudgetMutex(ledger._mutex);
    ledger._revision = revision;
    return true;
}

}  // namespace budget_ledger_test
}  // namespace tye
