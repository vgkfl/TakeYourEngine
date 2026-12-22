#include "WorldManagerPrivate.hpp"

namespace tye {
namespace {
std::shared_ptr<LocationCaptureStorage> MakeLocationCaptureStorage() {
    return std::shared_ptr<LocationCaptureStorage>(new LocationCaptureStorage{},
        [](LocationCaptureStorage* storage) noexcept {
            // The estimate includes this allocation. Its original charge and
            // budget owner must outlive the complete delete, including free.
            auto directory = std::move(storage->Directory);
            auto owner = std::move(storage->BudgetOwner);
            auto budget = std::move(storage->Budget);
            delete storage;
        });
}
} // namespace

world_test::StateCaptureStorageAccess::Observation
world_test::StateCaptureStorageAccess::Capture(const WorldManager::OwnedStateSnapshot& snapshot) noexcept {
    if (!snapshot.CaptureStorage) return {};
    const auto* storage = static_cast<const LocationCaptureStorage*>(snapshot.CaptureStorage.get());
    return {storage, storage->Budget.Id(), snapshot.CaptureStorage};
}

Result<std::vector<std::uint8_t>> LocationObjectFactoryAccess::RunCapture(
    const std::shared_ptr<LocationObjectConstruction>& object, const std::shared_ptr<void>& value,
    abi::QuiesceTransactionHandle transaction, const std::shared_ptr<LocationDirectory::WorkTicket>& ticket,
    std::shared_ptr<LocationCaptureStorage> storage, const LocationDirectory::DispatchDependencies& dependencies,
    bool allowRemote, std::uint64_t waitDeadlineNs) try {
    using Output = Result<std::vector<std::uint8_t>>;
    auto& s = *object->_state;
    auto budget = s.Directory->ReserveHostStorage(sizeof(CaptureDispatch) + 64, storage->Budget.Request().Category);
    if (!budget) return Output::Failure(budget.GetError());
    auto dispatch = std::make_shared<CaptureDispatch>();
    dispatch->Object = object; dispatch->Value = value; dispatch->Transaction = transaction;
    dispatch->Storage = std::move(storage);
    auto attached = s.Directory->AttachDispatch(ticket, dispatch, std::move(budget).Value(), dependencies);
    if (!attached) return Output::Failure(attached.GetError());
    auto driven = DispatchQuiesceCurrent(object, ticket, allowRemote && waitDeadlineNs, waitDeadlineNs);
    if (!driven) { static_cast<void>(s.Directory->CancelWork(ticket)); return Output::Failure(driven.GetError()); }
    const auto observed = s.Directory->InspectWork(ticket);
    if (!observed || observed.Value().DispatchPending ||
        (dispatch->Outcome && observed.Value().Phase != LocationDirectory::WorkState::Completed))
        return Output::Failure("world.location_capture_exit_unproven", "Capture success requires the original completed invocation and tail.");
    return std::move(dispatch->Outcome);
} catch (...) {
    // Attach may have installed a payload before admission itself throws.
    // Cancel that same ticket before constructing an error: Prepared work has
    // no future owner frame, while accepted work retains its physical tail.
    DiscardQuiesceTicket(object, ticket);
    return Result<std::vector<std::uint8_t>>::Failure("world.location_capture_dispatch_allocation", "Capture payload preparation failed.");
}

WorldManager::OwnedStateSnapshot::OwnedStateSnapshot(const OwnedStateSnapshot& other) {
    // Deep copies own distinct containers. Sharing their charge would allow an
    // arbitrary number of retained snapshots under one reservation.
    if (other.CaptureStorage) {
        const auto original = std::static_pointer_cast<const LocationCaptureStorage>(other.CaptureStorage);
        auto request = original->Budget.Request();
        request.Bytes = original->Budget.Bytes();
        auto reserved = original->BudgetOwner
            ? original->BudgetOwner->Reserve(request)
            : original->Directory->ReserveHostStorage(request.Bytes, request.Category);
        if (!reserved || !reserved.Value().ReclassifyValue(BudgetValueKind::Estimated, 1) || !reserved.Value().Commit())
            throw std::bad_alloc();
        auto storage = MakeLocationCaptureStorage();
        storage->Directory = original->Directory;
        storage->BudgetOwner = original->BudgetOwner;
        storage->Budget = std::move(reserved).Value();
        CaptureStorage = std::move(storage);
    }
    Owner = other.Owner; HadStaticScope = other.HadStaticScope;
    StaticControls = other.StaticControls; StaticSystems = other.StaticSystems;
    StaticLaunchers = other.StaticLaunchers; Worlds = other.Worlds; QuiesceSource = other.QuiesceSource;
}

WorldManager::OwnedStateSnapshot& WorldManager::OwnedStateSnapshot::operator=(const OwnedStateSnapshot& other) {
    if (this != &other) { OwnedStateSnapshot prepared(other); *this = std::move(prepared); }
    return *this;
}

WorldManager::OwnedStateSnapshot& WorldManager::OwnedStateSnapshot::operator=(OwnedStateSnapshot&& other) noexcept {
    if (this == &other) return *this;
    // Release old containers before their old charge, including assignment to empty.
    StaticControls = std::move(other.StaticControls); StaticSystems = std::move(other.StaticSystems);
    StaticLaunchers = std::move(other.StaticLaunchers); Worlds = std::move(other.Worlds);
    Owner = other.Owner; HadStaticScope = other.HadStaticScope; QuiesceSource = std::move(other.QuiesceSource);
    CaptureStorage = std::move(other.CaptureStorage);
    return *this;
}

Result<WorldManager::OwnedStateSnapshot>
WorldManager::CaptureQuiescedOwnedStateAtEpochBoundary(
    const WorldQuiesceTransaction& transaction, std::uint64_t waitDeadlineNs,
    std::size_t maximumBytes, std::size_t maximumTotalBytes) const {
    if (waitDeadlineNs && waitDeadlineNs <= LocationDirectory::NowNs())
        return Result<OwnedStateSnapshot>::Failure("location.wait_deadline", "Capture requires a future bounded deadline.");
    if (!HasPreparedInstanceQuiescence(transaction)) {
        return Result<OwnedStateSnapshot>::Failure(
            "module.system_quiescence_required",
            "Owned World state requires the exact Prepared Quiesce transaction.");
    }
    if (transaction._state->Covers == WorldQuiesceTransaction::State::Coverage::ExactObjects &&
        !transaction.Owner().IsValid())
        return Result<OwnedStateSnapshot>::Failure("world.quiescence_capture_owner",
            "A generation snapshot requires one exact owner; a mixed-owner cleanup transaction cannot supply it.");
    if (transaction._state->Capturing.exchange(true, std::memory_order_acq_rel))
        return Result<OwnedStateSnapshot>::Failure("world.quiescence_capture_active", "Capture cannot reenter the same transaction.");
    auto finish = [](WorldQuiesceTransaction::State* state) noexcept {
      try {
        if (state->ActiveCapture) {
            const auto* target = state->ActiveCapture;
            const auto observed = target->Location->_state->Directory->InspectWork(target->CaptureTicket);
            if (!observed || observed.Value().DispatchPending) {
                state->CapturePending = true;
                return;
            }
        }
        state->ActiveCapture = nullptr;
        state->Capturing.store(false, std::memory_order_release);
      } catch (...) {
        // An unobserved tail cannot be released by an exception in the guard.
        state->CapturePending = true;
      }
    };
    std::unique_ptr<WorldQuiesceTransaction::State, decltype(finish)> captureGuard(transaction._state.get(), finish);
    // Check the complete selection before allocating or invoking any Capture.
    // All object kinds share their original session/Root occupation authority.
    for (const auto& target : transaction._state->Targets) {
        if (!target->Capture) continue;
        auto session = std::visit([](const auto& entry) { return AccessSessionFrom(entry.AbiHostServices); }, target->Record);
        if (session) {
            auto ready = AccessRegistry::CheckCaptureReady(*session);
            if (!ready) return Result<OwnedStateSnapshot>::Failure(ready.GetError());
        }
    }
    OwnedStateSnapshot snapshot;
    std::shared_ptr<LocationCaptureStorage> storage;
    const auto located = std::find_if(transaction._state->Targets.begin(), transaction._state->Targets.end(),
        [](const auto& target) { return bool(target->Location); });
    auto directory = located != transaction._state->Targets.end()
        ? (*located)->Location->_state->Directory
        : _locationObjects ? _locationObjects->Directory : std::shared_ptr<LocationDirectory>{};
    auto budgetOwner = !directory && _accessRegistry
        ? _accessRegistry->BudgetOwner() : std::shared_ptr<BudgetLedger>{};
    if ((directory || budgetOwner) && (!transaction._state->Targets.empty() ||
                                     !transaction._state->CaptureWorlds.empty())) {
        // Container/node estimate is prepaid; payload capacity is charged by
        // the shared writer before allocation, under this same reservation.
        constexpr auto base = sizeof(LocationCaptureStorage) + sizeof(OwnedStateSnapshot);
        constexpr auto maximum = std::numeric_limits<std::size_t>::max();
        // Preserve the original per-target headroom, including scopes whose
        // module binding contributes an empty World row without any object.
        const auto scopeCount = std::max(transaction._state->Targets.size(), transaction._state->CaptureWorlds.size());
        if (scopeCount > (maximum - base) / sizeof(OwnedStateSnapshot::WorldScope))
            return Result<OwnedStateSnapshot>::Failure("world.state_capture_storage_overflow", "Capture storage estimate overflowed.");
        const auto worldBytes = scopeCount * sizeof(OwnedStateSnapshot::WorldScope);
        if (transaction._state->Targets.size() > (maximum - base - worldBytes) / 256)
            return Result<OwnedStateSnapshot>::Failure("world.state_capture_storage_overflow", "Capture storage estimate overflowed.");
        const auto bytes = base + worldBytes + transaction._state->Targets.size() * 256;
        const auto category = QuiesceBudgetCategory(transaction._state->Reason);
        auto reserved = directory
            ? directory->ReserveHostStorage(bytes, category)
            : budgetOwner->Reserve({BudgetSubsystem::Runtime, category, BudgetValueKind::Estimated,
                bytes, 1, {MakeTypeId("tye.world.state_capture"), _accessHostIdentity, transaction.Handle().Id}});
        if (!reserved) return Result<OwnedStateSnapshot>::Failure(reserved.GetError());
        auto classified = reserved.Value().ReclassifyValue(BudgetValueKind::Estimated, 1);
        if (!classified) return Result<OwnedStateSnapshot>::Failure(classified.GetError());
        auto committed = reserved.Value().Commit();
        if (!committed) return Result<OwnedStateSnapshot>::Failure(committed.GetError());
        storage = MakeLocationCaptureStorage();
        storage->Directory = std::move(directory);
        storage->BudgetOwner = std::move(budgetOwner);
        storage->Budget = std::move(reserved).Value();
        snapshot.CaptureStorage = storage;
    }
    snapshot.Owner = transaction.Owner();
    snapshot.QuiesceSource = transaction._state;
    snapshot.HadStaticScope = transaction._state->HadStaticScope;
    snapshot.Worlds.reserve(transaction._state->CaptureWorlds.size());
    for (auto handle : transaction._state->CaptureWorlds)
        snapshot.Worlds.push_back({handle, {}, {}});
    auto remainingBytes = maximumBytes;
    auto remainingTotalBytes = maximumTotalBytes;
    for (const auto& target : transaction._state->Targets) {
        if (!target->Capture) continue;
        if (storage) { storage->MaximumBytes = remainingBytes; storage->MaximumTotalBytes = remainingTotalBytes; }
        if (target->Location) {
            auto& location = *target->Location->_state;
            auto observed = location.Directory->InspectWork(target->CaptureTicket);
            if (!observed) return Result<OwnedStateSnapshot>::Failure(observed.GetError());
            const auto phase = observed.Value().Phase;
            if (phase == LocationDirectory::WorkState::Completed || phase == LocationDirectory::WorkState::Failed ||
                phase == LocationDirectory::WorkState::Cancelled) {
                auto prepared = location.Directory->PrepareWork(location.Object, LocationDirectory::WorkKind::Business, location.Code,
                    {}, {}, QuiesceBudgetCategory(transaction._state->Reason));
                if (!prepared) return Result<OwnedStateSnapshot>::Failure(prepared.GetError());
                auto capacity = location.Directory->ReserveWorkCapacity(prepared.Value());
                if (!capacity) return Result<OwnedStateSnapshot>::Failure(capacity.GetError());
                target->CaptureTicket = std::move(prepared).Value();
            }
        }
        auto call = [&]() -> Result<std::vector<std::uint8_t>> {
          if (target->Location) {
            transaction._state->ActiveCapture = target.get();
            const auto object = std::visit([](const auto& entry) { return entry.Value; }, target->Record);
            const auto& last = transaction._state->LastLocationPrepare;
            return LocationObjectFactoryAccess::RunCapture(target->Location, object,
                transaction.Handle(), target->CaptureTicket, storage,
                transaction._state->LocationDependencies(last ? std::span(&last, 1) :
                    std::span<const std::shared_ptr<LocationDirectory::WorkTicket>>{}),
                target->AllowRemote, waitDeadlineNs);
          }
          return std::visit([&](const auto& entry) {
            using Entry = std::decay_t<decltype(entry)>;
            auto* budget = storage ? &storage->Budget : nullptr;
            if constexpr (std::is_same_v<Entry, ContextEntry>) return CaptureControlState(entry, budget, remainingBytes, remainingTotalBytes);
            else if constexpr (std::is_same_v<Entry, SystemContextEntry>) return CaptureSystemState(entry, budget, remainingBytes, remainingTotalBytes);
            else return CaptureLauncherState(entry, budget, remainingBytes, remainingTotalBytes);
        }, target->Record); };
        auto captured = [&]() -> Result<std::vector<std::uint8_t>> {
            try { return call(); }
            catch (...) {
                if (!target->Location) throw;
                LocationObjectFactoryAccess::Retain(target->Location);
                return Result<std::vector<std::uint8_t>>::Failure("world.location_capture_retained", "Capture exit is unproven.");
            }
        }();
        if (!captured) return Result<OwnedStateSnapshot>::Failure(captured.GetError());
        remainingBytes -= captured.Value().size();
        remainingTotalBytes -= captured.Value().size();
        auto scope = std::find_if(snapshot.Worlds.begin(), snapshot.Worlds.end(),
            [&](const auto& value) { return value.Handle == target->World; });
        std::visit([&](const auto& entry) {
            using Entry = std::decay_t<decltype(entry)>;
            if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) {
                snapshot.StaticLaunchers.emplace(entry.Descriptor.Launcher, std::move(captured).Value());
            } else if constexpr (std::is_same_v<Entry, ContextEntry>) {
                auto& values = target->World.IsValid() ? scope->Controls : snapshot.StaticControls;
                values.emplace(entry.Type, std::move(captured).Value());
            } else {
                auto& values = target->World.IsValid() ? scope->Systems : snapshot.StaticSystems;
                values.emplace(entry.Type, std::move(captured).Value());
            }
        }, target->Record);
    }
    return Result<OwnedStateSnapshot>::Success(std::move(snapshot));
}
} // namespace tye
