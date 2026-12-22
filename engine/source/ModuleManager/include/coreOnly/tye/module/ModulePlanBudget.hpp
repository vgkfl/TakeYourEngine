#ifndef TYE_MODULE_PLAN_BUDGET_HPP
#define TYE_MODULE_PLAN_BUDGET_HPP

#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <algorithm>

namespace tye {

// Host-owned algorithm identity; configuration policy revisions cannot mask a
// change to source capture/adaptation storage estimation.
inline constexpr std::uint32_t ModulePlanStorageEstimateVersion = 2;

// One aggregate per original LoadedGeneration, shared by its object sources.
// Byte reservations remain in the existing Host Graph/global ledger.
struct ModulePlanBudgetState final {
    BudgetLedger* Ledger = nullptr;
    BudgetLedgerConfig Policy;
    BudgetScopeOwner Owner;
    std::mutex Mutex;
    std::uint64_t Bytes = 0, Records = 0;

    // Moves the provisional preflight token, never reserves its floor again.
    // This prepares a generation budget, not a module or execution grant.
    Result<void> AdoptGenerationFloor(BudgetReservation& floor, std::uint64_t bytes,
                                      std::uint64_t records) {
        std::scoped_lock lock(Mutex);
        if (!Ledger || _adopted || _started || Bytes || Records || bytes > Policy.PlanGenerationBytes ||
            records > Policy.PlanGenerationRecords || bool(floor) != (bytes != 0))
            return Result<void>::Failure("module.plan_floor_invalid", "Generation floor transfer requires an unused original budget owner.");
        if (floor) {
            const auto& request = floor.Request();
            if (floor.State() != BudgetReservationState::Reserved || floor.Bytes() != bytes ||
                request.Subsystem != BudgetSubsystem::Graph || request.Category != BudgetAdmissionCategory::Ordinary ||
                request.Owner.Domain != Owner.Domain || request.Owner.Primary != Owner.Primary ||
                request.Owner.Generation != Owner.Generation || request.EstimateVersion != ModulePlanStorageEstimateVersion)
                return Result<void>::Failure("module.plan_floor_invalid", "Generation floor token identity does not match its owner.");
            // The aggregate will cover conservatively estimated adaptation
            // storage. Classify the package before committing or moving it;
            // either failure leaves the token (and refund duty) with preflight.
            auto classified = floor.ReclassifyValue(BudgetValueKind::Estimated, ModulePlanStorageEstimateVersion);
            if (!classified) return classified;
            auto committed = floor.Commit();
            if (!committed) return committed;
            _aggregate = std::move(floor);
        }
        _floorBytes = bytes;
        _adopted = true;
        return Result<void>::Success();
    }

    [[nodiscard]] std::uint64_t PolicyFingerprint() const noexcept {
        std::uint64_t hash = 1469598103934665603ull;
        for (const std::uint64_t value : {std::uint64_t(Policy.PlanPolicyRevision), std::uint64_t(ModulePlanStorageEstimateVersion),
            std::uint64_t(Policy.PlanSourceRecords), std::uint64_t(Policy.PlanGenerationRecords),
            std::uint64_t(Policy.PlanCandidateRecords), Policy.PlanSourceBytes,
            Policy.PlanGenerationBytes, Policy.PlanCandidateBytes}) hash = (hash ^ value) * 1099511628211ull;
        return hash ? hash : 1;
    }

    [[nodiscard]] bool Supports(const TyePlanDeclarationV1& declaration) const noexcept {
        return Ledger && declaration.MinSourceSnapshotBytes <= Policy.PlanSourceBytes &&
            declaration.MinGenerationPlanBytes <= Policy.PlanGenerationBytes &&
            declaration.MinSourceRecords <= Policy.PlanSourceRecords &&
            declaration.MinGenerationRecords <= Policy.PlanGenerationRecords;
    }
private:
    friend class ModulePlanReservation;
    BudgetReservation _aggregate;
    std::uint64_t _floorBytes = 0;
    bool _adopted = false;
    bool _started = false;
};

class ModulePlanReservation final {
public:
    ModulePlanReservation() = default;
    ModulePlanReservation(const ModulePlanReservation&) = delete;
    ModulePlanReservation& operator=(const ModulePlanReservation&) = delete;
    ~ModulePlanReservation() {
        if (_state) {
            std::scoped_lock lock(_state->Mutex);
            _state->Bytes -= _bytes;
            _state->Records -= _records;
            if (_state->_aggregate) {
                // Shrinking a live token cannot fail admission. If its ledger
                // has already expired, no ledger accounting remains to update.
                (void)_state->_aggregate.Resize(std::max(_state->_floorBytes, _state->Bytes));
            }
        }
    }
    Result<void> Admit(std::shared_ptr<ModulePlanBudgetState> state,
                       std::uint64_t bytes, std::uint64_t records) {
        if (!state || !state->Ledger || _state)
            return Result<void>::Failure("module.plan_budget_required", "Plan copying requires its original Host budget owner.");
        std::scoped_lock lock(state->Mutex);
        const auto& policy = state->Policy;
        if (state->Bytes > policy.PlanGenerationBytes || state->Records > policy.PlanGenerationRecords ||
            bytes > policy.PlanSourceBytes || records > policy.PlanSourceRecords ||
            bytes > policy.PlanGenerationBytes - state->Bytes || records > policy.PlanGenerationRecords - state->Records)
            return Result<void>::Failure("module.plan_capacity", "Plan source or generation aggregate exceeds Host policy.");
        if (state->_aggregate) {
            auto resized = state->_aggregate.Resize(std::max(state->_floorBytes, state->Bytes + bytes));
            if (!resized) return resized;
        } else {
            auto reservation = state->Ledger->Reserve({BudgetSubsystem::Graph,
                BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated, bytes,
                ModulePlanStorageEstimateVersion, state->Owner});
            if (!reservation) return Result<void>::Failure(reservation.GetError());
            auto committed = reservation.Value().Commit();
            if (!committed) return committed;
            _reservation = std::move(reservation).Value();
        }
        state->Bytes += bytes; state->Records += records;
        state->_started = true;
        _bytes = bytes; _records = records; _state = std::move(state);
        return Result<void>::Success();
    }
    [[nodiscard]] std::uint64_t Bytes() const noexcept { return _bytes; }
    [[nodiscard]] std::uint64_t Records() const noexcept { return _records; }
    [[nodiscard]] const ModulePlanBudgetState& State() const noexcept { return *_state; }
private:
    std::shared_ptr<ModulePlanBudgetState> _state;
    BudgetReservation _reservation;
    std::uint64_t _bytes = 0, _records = 0;
};

} // namespace tye
#endif
