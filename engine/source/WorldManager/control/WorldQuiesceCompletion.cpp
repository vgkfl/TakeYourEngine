#include "WorldManagerPrivate.hpp"

namespace tye {
bool WorldManager::AdvanceQuiescenceRollback(
    std::shared_ptr<WorldQuiesceTransaction::State> state) noexcept {
    if (state->RollingBack) return false;
    state->RollingBack = true;
    const auto releaseRollback = [](WorldQuiesceTransaction::State* value) noexcept { value->RollingBack = false; };
    std::unique_ptr<WorldQuiesceTransaction::State, decltype(releaseRollback)> rolling(state.get(), releaseRollback);
    bool pending = false, failed = false;
    state->RollbackPending = true;
    try {
        for (auto iterator = state->Participants.rbegin(); iterator != state->Participants.rend(); ++iterator) {
            if (iterator->Committed) continue;
            auto* target = iterator->TargetRecord;
            if (target && target->Location && !target->PrepareObserved) {
                auto& directory = target->Location->_state->Directory;
                const auto observed = directory->InspectWork(target->PrepareTicket);
                if (!observed || observed.Value().DispatchPending) { pending = true; break; }
                // The publication of the original dispatch tail is the read
                // barrier for its owned result, including a late success.
                target->PrepareObserved = true;
                iterator->Prepared = target->PrepareDispatch && target->PrepareDispatch->Accepted;
            }
            if (!iterator->Prepared) continue;
            if (iterator->AbortFailed) { failed = true; continue; }
            abi::ModuleError error{};
            bool dispatchPending = false;
            if (!AbortQuiesceParticipant(*iterator, target->Transaction, error, &dispatchPending)) {
                // Pending describes this dispatch observation, not the result
                // of the callback. Its tail may finish before InspectWork;
                // keep reconciliation scheduled to consume that exact result.
                if (dispatchPending) {
                    pending = true;
                    break;
                }
                if (target && target->Location) {
                    const auto observed = target->Location->_state->Directory->InspectWork(target->AbortTicket);
                    if (!observed || observed.Value().DispatchPending) { pending = true; break; }
                }
                failed = true;
                iterator->AbortFailed = true;
                continue;
            }
            iterator->Prepared = false;
            if (iterator->Diagnostics) {
                iterator->Diagnostics->AbortQuiesce();
                iterator->Diagnostics->SetPhase(DiagnosticPhase::Runtime);
            }
        }
        state->RollbackPending = pending;
        if (pending || failed || state->RetirementStarted) {
            state->Phase.store(WorldQuiescePhase::ResidentRetiring, std::memory_order_release);
            return false;
        }
        for (auto& participant : state->Participants)
            if (participant.AccessSession) participant.AccessSession->Abort();
        state->Phase.store(WorldQuiescePhase::Aborted, std::memory_order_release);
        _quiesceTransactions.erase(state->Token.Id);
        state->ReleaseTargets();
        return true;
    } catch (...) {
        state->RollbackPending = true;
        state->Phase.store(WorldQuiescePhase::ResidentRetiring, std::memory_order_release);
        return false;
    }
}

Result<WorldQuiesceCommitReport> WorldManager::CommitInstanceQuiescence(
    WorldQuiesceTransaction& transaction) noexcept {
    if(transaction._state && transaction._state->Covers==WorldQuiesceTransaction::State::Coverage::AuthorControls)
        return Result<WorldQuiesceCommitReport>::Failure("world.author_gate_release_required","Author gates protect live controls; release them with Abort after the separate domain adoption.");
    return AdvanceQuiescenceCommit(transaction, true);
}

Result<WorldManager::QuiescedControlView> WorldManager::ReadQuiescedControl(
    const WorldQuiesceTransaction& transaction,const AuthorControlTarget& requested,
    std::uint32_t version,std::uint32_t bytes,std::uint64_t hash,abi::AccessMode access)const{
    using Output=Result<QuiescedControlView>;
    if(!version || !bytes || !hash || (access!=abi::AccessMode::Read && access!=abi::AccessMode::Write) ||
        !HasPreparedInstanceQuiescence(transaction) ||
        transaction._state->Covers!=WorldQuiesceTransaction::State::Coverage::AuthorControls ||
        !MatchesQuiescenceTargets(*transaction._state))
        return Output::Failure("world.author_gate_invalid","Native author access requires this owner's exact live prepared author gate and complete contract.");
    auto current=FindAuthorControl(requested.World,requested.Type);if(!current)return Output::Failure(current.GetError());
    if(_worlds.Get(requested.World)->State!=WorldState::Paused)return Output::Failure("world.author_scope_running","The original author World must remain paused until this access is returned.");
    const auto& info=current.Value();
    const auto allowed=access==abi::AccessMode::Read?abi::ControlAccessRead:abi::ControlAccessWrite;
    if(info.Target!=requested || info.Located || info.InterfaceVersion!=version ||
        info.InterfaceSize!=bytes || info.ContractHash!=hash || (info.AllowedAccess&allowed)==0)
        return Output::Failure("world.author_contract_mismatch","The current author control differs from the selected provider, interface or access contract. Type="+
            std::to_string(requested.Type)+", version="+std::to_string(info.InterfaceVersion)+", bytes="+std::to_string(info.InterfaceSize)+", access="+std::to_string(info.AllowedAccess));
    for(const auto& target:transaction._state->Targets){
        if(target->World!=requested.World || target->IdentityOwner!=requested.Owner || target->IdentityType!=requested.Type)continue;
        const auto* held=std::get_if<ContextEntry>(&target->Record);
        if(!held || !held->Value || !held->Lifecycle || held->Location || !held->Lifecycle->Interface)continue;
        QuiescedControlView view;view.Info=info;view.Interface=held->Lifecycle->Interface;view.Instance=held->Value.get();
        view.Gate=IsNativeCAbiDescriptor(*held->Lifecycle)?abi::QuiesceHandleFromWire(abi::QuiesceHandleToWire(transaction.Handle())):transaction.Handle();
        view.Object=held->Value;view.Metadata=held->GenerationMetadata;return Output::Success(std::move(view));
    }
    return Output::Failure("world.author_control_not_selected","This author gate does not protect the requested control instance.");
}

Result<WorldQuiesceCommitReport> WorldManager::AdvanceQuiescenceCommit(
    WorldQuiesceTransaction& transaction, bool retryFailed) noexcept {
    if (transaction._state && transaction._state->Advancing)
        return Result<WorldQuiesceCommitReport>::Failure("world.quiescence_commit_active", "The original root cannot reenter its active callback advancement.");
    if (transaction._state && transaction._state->RollbackPending)
        return Result<WorldQuiesceCommitReport>::Failure("world.quiescence_prepare_pending", "Cancelled preparation must physically return and reconcile before retirement.");
    if (transaction._state && transaction._state->Capturing.load(std::memory_order_acquire))
        return Result<WorldQuiesceCommitReport>::Failure("world.quiescence_capture_active", "Capture must physically return before Commit.");
    const bool prepared = HasPreparedInstanceQuiescence(transaction);
    const bool retry =
        transaction.IsValid() && transaction._state->Manager == this &&
        transaction.Phase() == WorldQuiescePhase::ResidentRetiring &&
        _quiesceTransactions.find(transaction.Handle().Id) !=
            _quiesceTransactions.end() &&
        _quiesceTransactions.find(transaction.Handle().Id)->second ==
            transaction._state;
    if (!prepared && !retry) {
        return Result<WorldQuiesceCommitReport>::Failure(
            "world.quiescence_transaction_not_committable",
            "Only the exact Prepared or ResidentRetiring object Quiesce transaction can Commit.");
    }
    const auto original = transaction._state;
    auto& state = *original;
    state.Advancing = true;
    const auto releaseAdvance = [](WorldQuiesceTransaction::State* value) noexcept { value->Advancing = false; };
    std::unique_ptr<WorldQuiesceTransaction::State, decltype(releaseAdvance)> advancing(&state, releaseAdvance);
    if (!MatchesQuiescenceTargets(state))
        return Result<WorldQuiesceCommitReport>::Failure("world.quiescence_targets_changed",
            "The current retirement set is not covered by the original prepared object identities and scope bindings.");
    // ResidentRetiring is not evidence that every collected object accepted
    // Prepare. Keep the whole inventory closed until every original target
    // has completed a matching Prepare/Commit pair.
    state.RetirementStarted = true;
    state.Phase.store(WorldQuiescePhase::ResidentRetiring, std::memory_order_release);
    WorldQuiesceCommitReport report;
    for (auto& participant : state.Participants)
        if (participant.AccessSession) participant.AccessSession->Retire();
    const auto commitPrepared = [&](bool newlyPrepared = false) {
        for (auto& participant : state.Participants) {
            if (participant.Committed || !participant.Prepared) continue;
            auto error = participant.CommitError;
            if (retryFailed || participant.CommitPending || newlyPrepared) {
                const bool admit = (retryFailed || newlyPrepared) && !participant.CommitPending;
                bool pending = false;
                if (CommitQuiesceParticipant(participant, participant.TargetRecord->Transaction, error, &pending, admit)) {
                    participant.CommitPending = false;
                    participant.Committed = true;
                    continue;
                }
                participant.CommitPending = pending;
                participant.CommitError = error;
            }
            if (!error.Code[0]) abi::SetModuleError(&error, "world.quiescence_commit_failed",
                "A module object could not confirm retirement at Commit.");
            AppendQuiesceBlocker(report, participant, error);
        }
    };
    if (!state.PreparingRemainder) commitPrepared();
    if (!report.HasBlockers() && std::any_of(state.Participants.begin(), state.Participants.end(),
            [](const auto& participant) { return !participant.Committed; })) {
        report = PrepareQuiescenceRemainder(original);
        if (!report.HasBlockers()) {
            if (!MatchesQuiescenceTargets(state))
                return Result<WorldQuiesceCommitReport>::Failure("world.quiescence_targets_changed",
                    "A new retirement Prepare changed the original inventory; the complete root remains pinned.");
            commitPrepared(true);
        }
    }
    if (!MatchesQuiescenceTargets(state)) {
        state.Phase.store(WorldQuiescePhase::ResidentRetiring, std::memory_order_release);
        return Result<WorldQuiesceCommitReport>::Failure("world.quiescence_targets_changed",
            "A Commit callback changed the retirement inventory; successful participants remain committed and pinned.");
    }
    if (report.HasBlockers()) {
        state.Phase.store(
            WorldQuiescePhase::ResidentRetiring,
            std::memory_order_release);
    } else {
        state.Phase.store(
            WorldQuiescePhase::CommittedRetiring,
            std::memory_order_release);
        // Every callback has physically returned. Production/retired entries
        // now own destruction ordering; extra transaction pins must not defer
        // it until a caller happens to drop its terminal transaction handle.
        state.ReleaseTargets(state.Covers != WorldQuiesceTransaction::State::Coverage::ExactObjects);
        if (state.Covers == WorldQuiesceTransaction::State::Coverage::ExactObjects) {
            WorldQuiesceTransaction terminal{original};
            RetireInstanceQuiescence(terminal);
        }
    }
    return Result<WorldQuiesceCommitReport>::Success(report);
}

Result<void> WorldManager::AbortInstanceQuiescence(
    WorldQuiesceTransaction& transaction) noexcept {
    if (!transaction.IsValid() || transaction._state->Manager != this) {
        return Result<void>::Failure(
            "world.quiescence_transaction_invalid",
            "The object Quiesce transaction does not belong to this WorldManager.");
    }
    auto& state = *transaction._state;
    if (state.Capturing.load(std::memory_order_acquire)) {
        // Reentrant calls inside a synchronous Capture remain rejected. After
        // a bounded wait returned, remember the caller's explicit exit intent
        // (including transaction destruction) until its original tail returns.
        if (state.CapturePending) state.AbortRequested = true;
        return Result<void>::Failure("world.quiescence_capture_active", "Capture must physically return before Abort.");
    }
    auto expected = WorldQuiescePhase::Prepared;
    if (!state.Phase.compare_exchange_strong(
            expected, WorldQuiescePhase::ResidentRetiring,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return Result<void>::Failure(
            "world.quiescence_transaction_not_abortable",
            "Only a Prepared object Quiesce transaction can Abort.");
    }
    if (!AdvanceQuiescenceRollback(transaction._state)) {
        return Result<void>::Failure(
            "world.quiescence_abort_resident_retiring",
            "An object Quiesce participant could not restore production after Abort.");
    }
    return Result<void>::Success();
}

bool WorldManager::HasPreparedInstanceQuiescence(
    const WorldQuiesceTransaction& transaction) const noexcept {
    if (!transaction.IsValid() || transaction._state->Manager != this ||
        transaction.Phase() != WorldQuiescePhase::Prepared) {
        return false;
    }
    const auto found = _quiesceTransactions.find(transaction.Handle().Id);
    return found != _quiesceTransactions.end() &&
           found->second == transaction._state;
}

bool WorldManager::HasCommittedInstanceQuiescence(
    ModuleGenerationOwner owner,
    WorldHandle world, const std::shared_ptr<void>& object) const noexcept {
    return std::any_of(
        _quiesceTransactions.begin(), _quiesceTransactions.end(),
        [&](const auto& entry) {
            const auto& state = entry.second;
            if (state == nullptr || state->Owner != owner ||
                state->Covers == WorldQuiesceTransaction::State::Coverage::ExactObjects) return false;
            const auto phase = state->Phase.load(std::memory_order_acquire);
            if (phase != WorldQuiescePhase::CommittedRetiring) {
                return false;
            }
            using Coverage = WorldQuiesceTransaction::State::Coverage;
            const bool covered = state->Covers == Coverage::OwnerAll ||
                (state->Covers == Coverage::OwnerWorld && world.IsValid() && state->World == world) ||
                (state->Covers == Coverage::OwnerStatic && !world.IsValid());
            return covered && std::any_of(state->Targets.begin(), state->Targets.end(), [&](const auto& target) {
                return target->RetirementTarget && target->World == world && target->IdentityOwner == owner &&
                    target->IdentityValue.lock().get() == object.get() &&
                    !target->IdentityValue.owner_before(object) && !object.owner_before(target->IdentityValue);
            });
        });
}

bool WorldManager::MatchesQuiesceSnapshot(const WorldQuiesceTransaction& transaction,
    const OwnedStateSnapshot& snapshot) const noexcept {
    if (!HasPreparedInstanceQuiescence(transaction) || snapshot.QuiesceSource.lock() != transaction._state ||
        snapshot.Owner != transaction.Owner()) return false;
    const auto& state = *transaction._state;
    if (snapshot.HadStaticScope != state.HadStaticScope || snapshot.Worlds.size() != state.CaptureWorlds.size()) return false;
    std::size_t records = snapshot.StaticControls.size() + snapshot.StaticSystems.size() + snapshot.StaticLaunchers.size();
    for (auto handle : state.CaptureWorlds) {
        if (std::count_if(snapshot.Worlds.begin(), snapshot.Worlds.end(),
            [&](const auto& scope) { return scope.Handle == handle; }) != 1) return false;
    }
    for (const auto& scope : snapshot.Worlds) records += scope.Controls.size() + scope.Systems.size();
    std::size_t selected = 0;
    for (const auto& target : state.Targets) {
        if (!target->Capture) continue;
        ++selected;
        const auto scope = std::find_if(snapshot.Worlds.begin(), snapshot.Worlds.end(),
            [&](const auto& value) { return value.Handle == target->World; });
        const bool found = std::visit([&](const auto& entry) {
            using Entry = std::decay_t<decltype(entry)>;
            if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>)
                return snapshot.StaticLaunchers.contains(entry.Descriptor.Launcher);
            else if constexpr (std::is_same_v<Entry, ContextEntry>)
                return target->World.IsValid() ? scope != snapshot.Worlds.end() && scope->Controls.contains(entry.Type)
                    : snapshot.StaticControls.contains(entry.Type);
            else return target->World.IsValid() ? scope != snapshot.Worlds.end() && scope->Systems.contains(entry.Type)
                    : snapshot.StaticSystems.contains(entry.Type);
        }, target->Record);
        if (!found) return false;
    }
    return records == selected;
}

void WorldManager::RetireInstanceQuiescence(
    WorldQuiesceTransaction& transaction) noexcept {
    if (!transaction.IsValid() || transaction._state->Manager != this ||
        transaction.Phase() != WorldQuiescePhase::CommittedRetiring) {
        return;
    }
    transaction._state->Phase.store(
        WorldQuiescePhase::Retired, std::memory_order_release);
    _quiesceTransactions.erase(transaction.Handle().Id);
    // Direct startup rollback/Stop also retires objects without a published
    // WorldChangeCandidate. Return the same exact command cells before dropping
    // their identity markers, otherwise a command can pin its original object
    // and module generation after the World has already gone.
    transaction._state->ReleaseRetiringCommandCells();
    transaction._state->ReleaseTargets();
}

Result<void> WorldManager::ResumeQuiescenceForRuntimeShutdown(ModuleGenerationOwner owner,
    WorldHandle world, const char* blockerCode) {
    // Reconcile original dispatch tails before asking the same transaction to
    // roll forward. This also reaches failed Prepare with no escaped handle.
    PumpLocationObjectRetirement();
    std::array<std::shared_ptr<WorldQuiesceTransaction::State>, QuiesceRegistryCapacity> retained;
    std::size_t count = 0;
    for (const auto& [id, state] : _quiesceTransactions)
        if (state) retained[count++] = state;
    for (std::size_t i = 0; i != count; ++i) {
        const auto& state = retained[i];
        const bool sameOwner = owner.IsValid() && (state->Owner == owner ||
            std::any_of(state->Targets.begin(), state->Targets.end(),
                [&](const auto& target) { return target->RetirementTarget && target->IdentityOwner == owner; }));
        const bool worldOverlap = world.IsValid() && (!state->World.IsValid() || state->World == world);
        if (!sameOwner && !worldOverlap) continue;
        const auto phase = state->Phase.load(std::memory_order_acquire);
        if (phase == WorldQuiescePhase::Aborted || phase == WorldQuiescePhase::Retired) continue;
        if (state->RetirementPublished || phase == WorldQuiescePhase::Preparing ||
            phase == WorldQuiescePhase::Prepared)
            return Result<void>::Failure("world.quiescence_transaction_conflict",
                "The original preparation or published candidate must return its retirement ownership before shutdown.");
        if (phase == WorldQuiescePhase::CommittedRetiring) continue;
        WorldQuiesceTransaction transaction{state};
        auto committed = CommitInstanceQuiescence(transaction);
        if (!committed) return Result<void>::Failure(committed.GetError());
        if (committed.Value().HasBlockers())
            return Result<void>::Failure(blockerCode,
                "Shutdown retains the original object transaction until all participants physically Commit.");
    }
    return Result<void>::Success();
}

bool WorldManager::HasCommittedQuiescenceTarget(ModuleGenerationOwner owner, WorldHandle world,
    TypeId type, std::size_t recordKind, const std::shared_ptr<void>& object,
    abi::QuiesceTransactionHandle except) const noexcept {
    for (const auto& [id, state] : _quiesceTransactions) {
        if (!state || state->Token == except || state->RetirementPublished ||
            state->Phase.load(std::memory_order_acquire) != WorldQuiescePhase::CommittedRetiring) continue;
        for (const auto& target : state->Targets)
            if (target->RetirementTarget && target->World == world && target->IdentityOwner == owner &&
                target->IdentityType == type && target->Record.index() == recordKind &&
                target->IdentityValue.lock().get() == object.get() &&
                !target->IdentityValue.owner_before(object) && !object.owner_before(target->IdentityValue)) return true;
    }
    return false;
}

void WorldManager::RetireShutdownQuiescence() noexcept {
    std::array<std::shared_ptr<WorldQuiesceTransaction::State>, QuiesceRegistryCapacity> finished;
    std::size_t count = 0;
    for (const auto& [id, state] : _quiesceTransactions) {
        if (!state || state->RetirementPublished ||
            state->Phase.load(std::memory_order_acquire) != WorldQuiescePhase::CommittedRetiring) continue;
        using Coverage = WorldQuiesceTransaction::State::Coverage;
        bool active = state->Covers == Coverage::DestroyWorld && _worlds.Get(state->World);
        if (state->Covers == Coverage::OwnerAll || state->Covers == Coverage::OwnerStatic)
            active |= HasStaticModuleBinding(state->Owner);
        if (state->Covers == Coverage::OwnerAll || state->Covers == Coverage::OwnerWorld)
            _worlds.ForEach([&](WorldHandle handle, const World&) {
                if (!state->World.IsValid() || state->World == handle)
                    active |= HasModuleBinding(handle, state->Owner);
            });
        for (const auto& target : state->Targets) {
            if (!target->RetirementTarget) continue;
            const auto sameObject = [&](const auto& entry) {
                return entry.Owner == target->IdentityOwner && entry.Value.get() == target->IdentityValue.lock().get() &&
                    !entry.Value.owner_before(target->IdentityValue) && !target->IdentityValue.owner_before(entry.Value);
            };
            std::visit([&](const auto& record) {
                using Entry = std::decay_t<decltype(record)>;
                if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) {
                    for (const auto& [key, entry] : _launcherState->Instances)
                        if (entry.Descriptor.Launcher == target->IdentityType && sameObject(entry)) active = true;
                } else {
                    const auto contains = [&](const auto& entries) {
                        const auto found = entries.find(target->IdentityType);
                        return found != entries.end() && sameObject(found->second);
                    };
                    const auto* world = _worlds.Get(target->World);
                    if constexpr (std::is_same_v<Entry, ContextEntry>)
                        active |= target->World.IsValid() ? world && contains(world->Locals) : contains(_statics);
                    else active |= target->World.IsValid() ? world && contains(world->Systems) : contains(_staticSystems);
                }
            }, target->Record);
        }
        if (!active) finished[count++] = state;
    }
    for (std::size_t i = 0; i != count; ++i) {
        WorldQuiesceTransaction transaction{finished[i]};
        RetireInstanceQuiescence(transaction);
    }
}
} // namespace tye
