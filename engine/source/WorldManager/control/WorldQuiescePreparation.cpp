#include "WorldManagerPrivate.hpp"

namespace tye {
world_test::QuiesceStorageAccess::Observation
world_test::QuiesceStorageAccess::Capture(const WorldQuiesceTransaction& transaction, bool target) noexcept {
    const auto& state = transaction._state;
    if (!state) return {};
    if (target) {
        if (state->Targets.empty()) return {};
        const auto& value = state->Targets.front();
        return {value.get(), value->Budget.Id(), state};
    }
    return {state.get(), state->StorageBudget.Id(), state};
}

Result<WorldQuiesceTransaction> WorldManager::PrepareInstanceQuiescence(
    ModuleGenerationOwner owner,
    abi::ObjectQuiesceReason reason, std::uint64_t waitDeadlineNs) {
    return PrepareInstanceQuiescenceImpl(
        owner, {}, reason, ObjectQuiesceSelection::OwnerAll, waitDeadlineNs);
}

Result<WorldQuiesceTransaction> WorldManager::PrepareInstanceQuiescence(
    WorldHandle world,
    ModuleGenerationOwner owner,
    abi::ObjectQuiesceReason reason, std::uint64_t waitDeadlineNs) {
    return PrepareInstanceQuiescenceImpl(
        owner, world, reason, ObjectQuiesceSelection::OwnerWorld, waitDeadlineNs);
}

Result<WorldQuiesceTransaction>
WorldManager::PrepareStaticInstanceQuiescence(
    ModuleGenerationOwner owner,
    abi::ObjectQuiesceReason reason, std::uint64_t waitDeadlineNs) {
    return PrepareInstanceQuiescenceImpl(
        owner, {}, reason, ObjectQuiesceSelection::OwnerStatic, waitDeadlineNs);
}

Result<WorldQuiesceTransaction>
WorldManager::PrepareWorldDestroyQuiescence(WorldHandle world, std::uint64_t waitDeadlineNs) {
    return PrepareInstanceQuiescenceImpl(
        {}, world, abi::ObjectQuiesceReason::WorldDestroy,
        ObjectQuiesceSelection::DestroyWorld, waitDeadlineNs);
}

bool WorldManager::MatchesQuiescenceTargets(const WorldQuiesceTransaction::State& state) const noexcept {
    using State = WorldQuiesceTransaction::State;
    if (state.RetirementPublished) return true; // Original retained targets now belong to retired candidate storage.
    if (state.Covers == State::Coverage::ExactObjects) return true; // Original controller/token checks own this set.
    if(state.Covers==State::Coverage::AuthorControls)for(const auto& target:state.AuthorTargets){
        const auto* world=_worlds.Get(target.World);
        if(!world || world->BindingRevision!=target.BindingRevision || world->CodeRevision!=target.CodeRevision)return false;
    }
    if (state.World.IsValid() && !_worlds.Get(state.World)) return false;
    std::size_t targets = 0, bindings = 0;
    bool matches = true;
    VisitQuiescenceRetirementSelection(state, _statics, _staticSystems, *_launcherState, _worlds, _staticModuleBindings,
        [&](const auto& entry, WorldHandle scope, WorldHandle) {
            using Entry = std::decay_t<decltype(entry)>;
            const auto type = [&] { if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) return entry.Descriptor.Launcher;
                else return entry.Type; }();
            constexpr std::size_t kind = std::is_same_v<Entry, ContextEntry> ? 0 :
                std::is_same_v<Entry, SystemContextEntry> ? 1 : 2;
            if (state.RuntimeShutdown && HasCommittedQuiescenceTarget(
                    entry.Owner, scope, type, kind, entry.Value, state.Token)) return;
            ++targets;
            const bool found = std::any_of(state.Targets.begin(), state.Targets.end(), [&](const auto& target) {
                return target->RetirementTarget && std::holds_alternative<Entry>(target->Record) && target->World == scope &&
                    target->IdentityType == type && target->IdentityOwner == entry.Owner &&
                    target->IdentityValue.lock().get() == entry.Value.get() &&
                    !target->IdentityValue.owner_before(entry.Value) && !entry.Value.owner_before(target->IdentityValue);
            });
            matches &= found;
        }, [&](WorldHandle scope, ModuleGenerationOwner owner) {
            ++bindings;
            matches &= std::any_of(state.ScopeBindings.begin(), state.ScopeBindings.end(), [&](const auto& original) {
                return original.World == scope && original.Owner == owner;
            });
        });
    return matches && bindings == state.ScopeBindings.size() && targets == static_cast<std::size_t>(
        std::count_if(state.Targets.begin(), state.Targets.end(), [](const auto& target) { return target->RetirementTarget; }));
}

bool WorldManager::MatchesQuiescenceTargets(const WorldChangeCandidate& candidate) const noexcept {
    if (!candidate.IsValid() || candidate._state->Manager != this || candidate._state->Committed) return false;
    const auto& transaction = candidate._state->ObjectQuiesce;
    return !transaction.IsValid() || (HasPreparedInstanceQuiescence(transaction) && MatchesQuiescenceTargets(*transaction._state));
}

Result<void> WorldManager::ValidateQuiescenceAdmission(ModuleGenerationOwner owner,
    WorldHandle world, bool destroysWorld, bool runtimeShutdown) const {
    for (const auto& [id, active] : _quiesceTransactions) {
        if (!active) continue;
        const auto phase = active->Phase.load(std::memory_order_acquire);
        if (phase == WorldQuiescePhase::Retired || phase == WorldQuiescePhase::Aborted) continue;
        if (runtimeShutdown && phase == WorldQuiescePhase::CommittedRetiring && !active->RetirementPublished) continue;
        const bool sameOwner = owner.IsValid() && (active->Owner == owner ||
            std::any_of(active->Participants.begin(), active->Participants.end(),
                [&](const auto& participant) { return participant.Owner == owner; }) ||
            std::any_of(active->ScopeBindings.begin(),active->ScopeBindings.end(),
                [&](const auto& binding){return binding.Owner==owner;}));
        const bool worldOverlap = world.IsValid() && (!active->World.IsValid() || active->World == world);
        if (sameOwner || (destroysWorld && worldOverlap))
            return Result<void>::Failure("world.quiescence_transaction_conflict",
                "An overlapping object Quiesce transaction is already active.");
    }
    const auto capacity = runtimeShutdown ? QuiesceRegistryCapacity : QuiesceTransactionCapacity;
    if (_quiesceTransactions.size() >= capacity || !_nextQuiesceTransaction)
        return Result<void>::Failure("world.quiescence_transaction_capacity_exhausted",
            "The bounded Host object Quiesce transaction registry is full.");
    return Result<void>::Success();
}

Result<WorldQuiesceTransaction>
WorldManager::PrepareInstanceQuiescenceImpl(
    ModuleGenerationOwner owner,
    WorldHandle world,
    abi::ObjectQuiesceReason reason,
    ObjectQuiesceSelection selection, std::uint64_t waitDeadlineNs, bool runtimeShutdown,
    std::span<const AuthorControlTarget> authorTargets) {
    if (waitDeadlineNs && waitDeadlineNs <= LocationDirectory::NowNs())
        return Result<WorldQuiesceTransaction>::Failure("location.wait_permissions",
            "Remote production quiescence requires a future bounded management deadline.");
    const bool destroysWorld =
        selection == ObjectQuiesceSelection::DestroyWorld;
    const auto budgetCategory = QuiesceBudgetCategory(reason);
    const bool authoring=selection==ObjectQuiesceSelection::AuthorControls;
    if(authoring && (authorTargets.empty() || authorTargets.size()>512 || runtimeShutdown))
        return Result<WorldQuiesceTransaction>::Failure("world.author_targets_invalid","A bounded set of exact author controls is required.");
    if (!destroysWorld && !authoring && !owner.IsValid()) {
        return Result<WorldQuiesceTransaction>::Failure(
            "world.invalid_generation_owner",
            "Instance quiescence requires an exact module generation owner.");
    }
    if (world.IsValid() && _worlds.Get(world) == nullptr) {
        return Result<WorldQuiesceTransaction>::Failure(
            "world.quiescence_world_invalid",
            "Object quiescence requires an active target World.");
    }
    // Terminal direct cleanup can own contexts before any installation exists.
    // Ordinary candidates and conflicting installed generations stay gated.
    if (selection == ObjectQuiesceSelection::OwnerWorld &&
        !HasModuleBinding(world, owner) &&
        (!runtimeShutdown || ModuleBindingOwner(world, owner.Module).IsValid())) {
        return Result<WorldQuiesceTransaction>::Failure(
            "world.scoped_generation_owner_invalid",
            "World-scoped quiescence requires an active World pinned to the exact module generation.");
    }
    auto admitted = ValidateQuiescenceAdmission(owner, world, destroysWorld, runtimeShutdown);
    if (!admitted) return Result<WorldQuiesceTransaction>::Failure(admitted.GetError());

    std::shared_ptr<WorldQuiesceTransaction::State> state;
    try {
        using State = WorldQuiesceTransaction::State;
        std::size_t count = 0, worlds = 0, bindings = _staticModuleBindings.size();
        const auto addCount = [&](std::size_t amount) {
            if (amount > std::numeric_limits<std::size_t>::max() - count)
                throw std::length_error("Quiesce target count overflow");
            count += amount;
        };
        addCount(_statics.size()); addCount(_staticSystems.size());
        addCount(_launcherState->Instances.size());
        _worlds.ForEach([&](WorldHandle, const World& value) {
            addCount(value.Locals.size()); addCount(value.Systems.size()); ++worlds;
            if (value.InstalledModules.size() > std::numeric_limits<std::size_t>::max() - bindings)
                throw std::length_error("Quiesce binding count overflow");
            bindings += value.InstalledModules.size();
        });
        constexpr auto perTarget = sizeof(State::TargetOwner) + sizeof(State::Participant);
        const auto maximum = std::numeric_limits<std::size_t>::max();
        const auto authorBytes=authorTargets.size()*sizeof(AuthorControlTarget);
        if (bindings > (maximum - sizeof(State) - authorBytes) / sizeof(State::ScopeBinding))
            throw std::length_error("Quiesce binding storage overflow");
        const auto base = sizeof(State) + authorBytes + bindings * sizeof(State::ScopeBinding);
        if (worlds > (maximum - base) / sizeof(WorldHandle) ||
            count > (maximum - base - worlds * sizeof(WorldHandle)) / perTarget)
            throw std::length_error("Quiesce storage overflow");
        BudgetReservation storageBudget;
        if (_accessBudget) {
            auto reserved = _accessBudget->Reserve({BudgetSubsystem::Runtime, budgetCategory,
                BudgetValueKind::Estimated, base + count * perTarget + worlds * sizeof(WorldHandle),
                1, {MakeTypeId("tye.world.quiesce"), _accessHostIdentity, _nextQuiesceTransaction}});
            if (!reserved) return Result<WorldQuiesceTransaction>::Failure(reserved.GetError());
            storageBudget = std::move(reserved).Value();
            auto committed = storageBudget.Commit();
            if (!committed) return Result<WorldQuiesceTransaction>::Failure(committed.GetError());
        }
        state = State::Create();
        state->StorageBudget = std::move(storageBudget);
        state->Targets.reserve(count);
        state->Participants.reserve(count);
        state->CaptureWorlds.reserve(worlds);
        state->ScopeBindings.reserve(bindings);
        if(authoring)state->AuthorTargets.assign(authorTargets.begin(),authorTargets.end());
    } catch (...) {
        return Result<WorldQuiesceTransaction>::Failure(
            "world.quiescence_transaction_allocation_failed",
            "Core could not allocate the object Quiesce transaction.");
    }
    state->Manager = this;
    state->Token = abi::QuiesceTransactionHandle{
        _nextQuiesceTransaction++, 1};
    state->Owner = owner;
    state->World = world;
    state->Reason = reason;
    state->RuntimeShutdown = runtimeShutdown;
    state->PreparationDeadlineNs = waitDeadlineNs;
    using Coverage = WorldQuiesceTransaction::State::Coverage;
    switch (selection) {
        case ObjectQuiesceSelection::OwnerAll: state->Covers = Coverage::OwnerAll; break;
        case ObjectQuiesceSelection::OwnerWorld: state->Covers = Coverage::OwnerWorld; break;
        case ObjectQuiesceSelection::OwnerStatic: state->Covers = Coverage::OwnerStatic; break;
        case ObjectQuiesceSelection::DestroyWorld: state->Covers = Coverage::DestroyWorld; break;
        case ObjectQuiesceSelection::AuthorControls: state->Covers = Coverage::AuthorControls; break;
    }

    Error targetFailure;
    const auto freeze = [&](const auto& entry, WorldHandle scope, bool capture)
        -> WorldQuiesceTransaction::State::Target* {
        using Entry = std::decay_t<decltype(entry)>;
        for (auto& target : state->Targets) {
            const auto* held = std::get_if<Entry>(&target->Record);
            const auto identity = [](const Entry& value) {
                if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) return value.Descriptor.Launcher;
                else return value.Type;
            };
            if (held && target->World == scope && identity(*held) == identity(entry) &&
                held->Value == entry.Value && held->Owner == entry.Owner) {
                target->Capture |= capture;
                target->RetirementTarget |= !capture;
                return target.get();
            }
        }
        if (!targetFailure.Code().empty()) return nullptr;
        try {
            BudgetReservation budget;
            if (_accessBudget) {
                const auto nameBytes = [&] {
                    if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) return entry.Descriptor.Name.size();
                    else return entry.Lifecycle ? entry.Lifecycle->Name.size() : std::size_t{0};
                }();
                if (nameBytes > std::numeric_limits<std::size_t>::max() - sizeof(WorldQuiesceTransaction::State::Target) - 1)
                    throw std::length_error("Quiesce descriptor overflow");
                auto reserved = _accessBudget->Reserve({BudgetSubsystem::Runtime, budgetCategory,
                    BudgetValueKind::Estimated, sizeof(WorldQuiesceTransaction::State::Target) + nameBytes + 1,
                    1, {MakeTypeId("tye.world.quiesce.target"), _accessHostIdentity, state->Token.Id}});
                if (!reserved) { targetFailure = reserved.GetError(); return nullptr; }
                budget = std::move(reserved).Value();
                auto committed = budget.Commit();
                if (!committed) { targetFailure = committed.GetError(); return nullptr; }
            }
            auto target = WorldQuiesceTransaction::State::MakeTarget();
            target->Budget = std::move(budget);
            target->World = scope;
            target->Capture = capture;
            target->RetirementTarget = !capture;
            target->IdentityOwner = entry.Owner;
            target->IdentityValue = entry.Value;
            if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) target->IdentityType = entry.Descriptor.Launcher;
            else target->IdentityType = entry.Type;
            target->Record = entry;
            target->Location = entry.Location;
            target->Transaction = state->Token;
            auto* result = target.get();
            state->Targets.push_back(std::move(target));
            return result;
        } catch (...) {
            targetFailure = {"world.quiescence_tracking_failed", "Core could not retain the exact Quiesce object target."};
            return nullptr;
        }
    };

    const auto append = [&](auto kind,
                            TypeId type,
                            ModuleGenerationOwner participantOwner,
                            WorldHandle scope,
                            AsyncScopeIdentity asyncScope,
                            void* storage,
                            abi::PrepareObjectQuiesceFunction prepare,
                            abi::FinishObjectQuiesceFunction commit,
                            abi::FinishObjectQuiesceFunction abort,
                            const TyeObjectLifecycleV2* cAbiLifecycle,
                            const std::shared_ptr<DiagnosticBridge>& diagnostics,
                            std::shared_ptr<AccessProviderSession> accessSession,
                            WorldQuiesceTransaction::State::Target* target)
        -> bool {
        if (!target) return false;
        // All callback pointers now refer to the immutable retained descriptor,
        // never a production container entry that publication may replace.
        std::visit([&](const auto& held) {
            using Entry = std::decay_t<decltype(held)>;
            if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) {
                cAbiLifecycle = CAbiQuiesceLifecycle(held.Descriptor);
            } else {
                cAbiLifecycle = held.Lifecycle ? CAbiQuiesceLifecycle(*held.Lifecycle) : nullptr;
            }
        }, target->Record);
        const bool any = prepare != nullptr || commit != nullptr ||
                         abort != nullptr || cAbiLifecycle != nullptr;
        if (!any && !accessSession) return true;
        const bool completeNative = prepare != nullptr &&
                                    commit != nullptr && abort != nullptr;
        if ((any && !completeNative && cAbiLifecycle == nullptr) ||
            storage == nullptr) {
            return false;
        }
        state->Participants.push_back(
            WorldQuiesceTransaction::State::Participant{
                kind, type, participantOwner, scope, asyncScope, storage,
                prepare, commit, abort,
                cAbiLifecycle,
                diagnostics, false, false, std::move(accessSession), target});
        return true;
    };
    bool complete = true;
    VisitQuiescenceRetirementSelection(*state, _statics, _staticSystems, *_launcherState, _worlds, _staticModuleBindings,
        [&](auto& entry, WorldHandle scope, WorldHandle participantWorld) {
            using Entry = std::decay_t<decltype(entry)>;
            const auto type = [&] { if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) return entry.Descriptor.Launcher;
                else return entry.Type; }();
            constexpr std::size_t kind = std::is_same_v<Entry, ContextEntry> ? 0 :
                std::is_same_v<Entry, SystemContextEntry> ? 1 : 2;
            if (runtimeShutdown && HasCommittedQuiescenceTarget(
                    entry.Owner, scope, type, kind, entry.Value, state->Token)) return;
            auto* target = freeze(entry, scope, false);
            if constexpr (std::is_same_v<Entry, LauncherInstanceRecord>) {
                complete = append(WorldQuiesceTransaction::State::Participant::Kind::Launcher,
                    entry.Descriptor.Launcher, entry.Owner, participantWorld, MakeStaticAsyncScopeIdentity(entry.Owner),
                    entry.Value.get(), entry.Descriptor.PrepareQuiesce, entry.Descriptor.CommitQuiesce,
                    entry.Descriptor.AbortQuiesce, CAbiQuiesceLifecycle(entry.Descriptor), entry.Diagnostics,
                    AccessSessionFrom(entry.AbiHostServices), target) && complete;
            } else {
                complete = append(std::is_same_v<Entry, ContextEntry> ? WorldQuiesceTransaction::State::Participant::Kind::Control :
                    WorldQuiesceTransaction::State::Participant::Kind::System,
                    entry.Type, entry.Owner, scope, scope.IsValid() ? AsyncScopeIdentity::World(scope) : MakeStaticAsyncScopeIdentity(entry.Owner),
                    entry.Value.get(), entry.Lifecycle ? entry.Lifecycle->PrepareQuiesce : nullptr,
                    entry.Lifecycle ? entry.Lifecycle->CommitQuiesce : nullptr, entry.Lifecycle ? entry.Lifecycle->AbortQuiesce : nullptr,
                    entry.Lifecycle ? CAbiQuiesceLifecycle(*entry.Lifecycle) : nullptr, entry.Diagnostics,
                    AccessSessionFrom(entry.AbiHostServices), target) && complete;
            }
        }, [&](WorldHandle scope, ModuleGenerationOwner binding) { state->ScopeBindings.push_back({scope, binding}); });
    // Capture has its own selection: no-hook objects still contribute state,
    // and a World-scoped Prepare may quiesce a Launcher without exporting it.
    if (!authoring && !runtimeShutdown && !world.IsValid()) {
        state->HadStaticScope = HasStaticModuleBinding(owner);
        for (const auto& [key, entry] : _launcherState->Instances)
            if (key.Owner == owner) freeze(entry, {}, true);
        for (const auto& [type, entry] : _statics) if (entry.Owner == owner) {
            state->HadStaticScope = true; freeze(entry, {}, true);
        }
        for (const auto& [type, entry] : _staticSystems) if (entry.Owner == owner) {
            state->HadStaticScope = true; freeze(entry, {}, true);
        }
    }
    _worlds.ForEach([&](WorldHandle handle, const World& candidate) {
        if (runtimeShutdown) return;
        if (authoring) return;
        if (world.IsValid() && world != handle) return;
        const auto binding = candidate.InstalledModules.find(owner.Module);
        if (binding == candidate.InstalledModules.end() || binding->second != owner) return;
        state->CaptureWorlds.push_back(handle);
        for (const auto& [type, entry] : candidate.Locals)
            if (entry.Owner == owner) freeze(entry, handle, true);
        for (const auto& [type, entry] : candidate.Systems)
            if (entry.Owner == owner) freeze(entry, handle, true);
    });
    if (!targetFailure.Code().empty()) return Result<WorldQuiesceTransaction>::Failure(targetFailure);
    if (!complete) {
        return Result<WorldQuiesceTransaction>::Failure(
            "world.quiescence_lifecycle_incomplete",
            "A Quiesce participant did not provide a complete Prepare/Commit/Abort lifecycle.");
    }
    return PrepareQuiescenceTargets(std::move(state));
}

Result<WorldQuiesceTransaction> WorldManager::PrepareLocationQuiescence(
    std::span<const LocationQuiesceTarget> inputs, std::uint64_t waitDeadlineNs) {
    using Output = Result<WorldQuiesceTransaction>;
    using State = WorldQuiesceTransaction::State;
    if (inputs.empty() || inputs.size() > 64 || !_locationObjects)
        return Output::Failure("world.location_quiesce_targets", "A bounded selection of original Host objects is required.");
    if (waitDeadlineNs && waitDeadlineNs <= LocationDirectory::NowNs())
        return Output::Failure("location.wait_deadline", "Host preparation requires a future finite deadline.");
    ModuleGenerationOwner commonOwner{};
    bool mixedOwners = false;
    for (const auto& input : inputs) {
        const auto& proof = input.Request.Preparation();
        if (!proof) return Output::Failure("world.location_quiesce_identity", "Original Source proof required.");
        const auto owner = proof->Owner();
        auto admission = ValidateQuiescenceAdmission(owner, input.World, false);
        if (!admission) return Output::Failure(admission.GetError());
        if (!commonOwner.IsValid()) commonOwner = owner;
        else if (commonOwner != owner) mixedOwners = true;
    }
    auto directory = _locationObjects->Directory;
    auto root = _locationObjects->Root.lock();
    if (!root) return Output::Failure("world.location_host_expired", "Original Host root invocation required.");
    {
        std::lock_guard lock(_locationObjects->Mutex);
        if (_locationObjects->Closing) return Output::Failure("world.location_host_closing", "Host object admission closed.");
        for (const auto& input : inputs) {
            if (!input.Controller || !input.Request.Selected() ||
                !std::any_of(_locationObjects->Entries.begin(), _locationObjects->Entries.end(),
                    [&](const auto& entry) { return entry.Value == input.Controller && !entry.InFactory; }))
                return Output::Failure("world.location_quiesce_identity", "Targets must belong to this Host with their original proofs.");
        }
    }
    try {
        const auto bytes = sizeof(State) + inputs.size() * (sizeof(State::Participant) +
            sizeof(State::TargetOwner) + sizeof(WorldHandle));
        auto budget = directory->ReserveHostStorage(bytes);
        if (!budget) return Output::Failure(budget.GetError());
        auto classified = budget.Value().ReclassifyValue(BudgetValueKind::Estimated, 1);
        if (!classified) return Output::Failure(classified.GetError());
        auto committed = budget.Value().Commit();
        if (!committed) return Output::Failure(committed.GetError());
        auto state = State::Create();
        state->StorageBudget = std::move(budget).Value();
        state->Manager = this; state->Owner = mixedOwners ? ModuleGenerationOwner{} : commonOwner;
        state->Covers = State::Coverage::ExactObjects;
        state->PreparationDeadlineNs = waitDeadlineNs;
        state->Token = {_nextQuiesceTransaction++, 1};
        state->Targets.reserve(inputs.size()); state->Participants.reserve(inputs.size()); state->CaptureWorlds.reserve(inputs.size());
        for (const auto& input : inputs) {
            const auto& proof = input.Request.Preparation();
            const auto owner = proof->Owner();
            const auto selected = *input.Request.Selected();
            auto& location = *input.Controller->_state;
            if (location.Directory != directory || (!waitDeadlineNs && !directory->IsCurrentOwner(location.Location)) ||
                (input.World.IsValid() && !_worlds.Get(input.World)))
                return Output::Failure("world.location_quiesce_identity", "Original directory, owner thread and live scope required.");
            std::shared_ptr<void> object;
            {
                std::lock_guard lock(location.Mutex);
                const auto kind = location.Kind == LocationObjectConstruction::Kind::Control ? TYE_PLAN_OBJECT_CONTROL :
                    location.Kind == LocationObjectConstruction::Kind::System ? TYE_PLAN_OBJECT_SYSTEM : TYE_PLAN_OBJECT_LAUNCHER;
                object = location.ActualValue.lock();
                if (!object || object.get() != location.Storage || location.SourceProof.lock() != proof ||
                    location.Code != proof->RootLifetime() || location.Owner != owner || location.World != input.World ||
                    location.Type != selected.Id || kind != selected.Kind || !location.Registered ||
                    location.Current != LocationObjectConstruction::Phase::Constructed || location.QuiesceToken.Id || location.QuiesceRetired)
                    return Output::Failure("world.location_quiesce_identity", "The exact original live object and full identity are required.");
            }
            for (const auto& participant : state->Participants)
                if (participant.Type == selected.Id && participant.World == input.World &&
                    static_cast<unsigned>(participant.ObjectKind) ==
                        (input.Request.Control() ? 0u : input.Request.System() ? 1u : 2u))
                    return Output::Failure("world.location_quiesce_duplicate", "The captured scope/kind/type must identify one object.");
            const auto nameSize = input.Request.Control() ? input.Request.Control()->Name.size() :
                input.Request.System() ? input.Request.System()->Name.size() : input.Request.Launcher()->Name.size();
            if (nameSize > std::numeric_limits<std::size_t>::max() - sizeof(State::Target) - 1)
                return Output::Failure("world.location_quiesce_budget", "Target descriptor size overflow.");
            auto targetBudget = directory->ReserveHostStorage(sizeof(State::Target) + nameSize + 1);
            if (!targetBudget) return Output::Failure(targetBudget.GetError());
            auto targetClassified = targetBudget.Value().ReclassifyValue(BudgetValueKind::Estimated, 1);
            if (!targetClassified) return Output::Failure(targetClassified.GetError());
            auto targetCommitted = targetBudget.Value().Commit();
            if (!targetCommitted) return Output::Failure(targetCommitted.GetError());
            auto target = State::MakeTarget();
            target->Budget = std::move(targetBudget).Value(); target->World = input.World; target->Capture = true;
            target->Location = input.Controller; target->Transaction = state->Token;
            State::Participant participant;
            participant.Type = selected.Id; participant.Owner = owner; participant.World = input.World;
            participant.Scope = input.World.IsValid() ? AsyncScopeIdentity::World(input.World) : MakeStaticAsyncScopeIdentity(owner);
            participant.Storage = object.get(); participant.Diagnostics = location.Diagnostics;
            participant.AccessSession = AccessSessionFrom(location.Host); participant.TargetRecord = target.get();
            const auto record = [&](const auto& descriptor) {
                using Descriptor = std::decay_t<decltype(descriptor)>;
                if constexpr (std::is_same_v<Descriptor, LauncherDescriptorSnapshot>) {
                    LauncherInstanceRecord entry;
                    entry.Owner = owner; entry.Descriptor = descriptor; entry.Value = object;
                    entry.Diagnostics = location.Diagnostics; entry.HostPorts = location.Ports;
                    entry.CodeLifetime = location.Code; entry.AbiHostServices = location.Host;
                    target->Record = std::move(entry); participant.ObjectKind = State::Participant::Kind::Launcher;
                    participant.CAbiLifecycle = CAbiQuiesceLifecycle(std::get<LauncherInstanceRecord>(target->Record).Descriptor);
                } else {
                    using Entry = std::conditional_t<std::is_same_v<Descriptor, ControlDescriptorSnapshot>, ContextEntry, SystemContextEntry>;
                    Entry entry;
                    entry.Owner = owner; entry.Type = selected.Id; entry.Value = object; entry.Lifecycle = descriptor;
                    entry.Diagnostics = location.Diagnostics; entry.HostPorts = location.Ports; entry.AbiHostServices = location.Host;
                    target->Record = std::move(entry);
                    participant.ObjectKind = std::is_same_v<Entry, ContextEntry> ? State::Participant::Kind::Control : State::Participant::Kind::System;
                    participant.CAbiLifecycle = CAbiQuiesceLifecycle(*std::get<Entry>(target->Record).Lifecycle);
                }
            };
            if (const auto* descriptor = input.Request.Control()) record(*descriptor);
            else if (const auto* descriptor = input.Request.System()) record(*descriptor);
            else if (const auto* descriptor = input.Request.Launcher()) record(*descriptor);
            if (!participant.CAbiLifecycle) return Output::Failure("world.quiescence_lifecycle_incomplete", "Complete original lifecycle required.");
            if (input.World.IsValid()) {
                if (std::find(state->CaptureWorlds.begin(), state->CaptureWorlds.end(), input.World) == state->CaptureWorlds.end())
                    state->CaptureWorlds.push_back(input.World);
            } else state->HadStaticScope = true;
            state->Targets.push_back(std::move(target)); state->Participants.push_back(std::move(participant));
        }
        return PrepareQuiescenceTargets(std::move(state));
    } catch (...) {
        return Output::Failure("world.location_quiesce_allocation", "Location transaction preparation failed before callbacks.");
    }
}

Result<void> WorldManager::PrepareQuiescenceDispatches(
    WorldQuiesceTransaction::State& state, bool remainder, std::size_t* failureIndex) {
    const auto identify = [&](const auto* target) {
        if (!failureIndex) return;
        const auto found = std::find_if(state.Participants.begin(), state.Participants.end(),
            [&](const auto& participant) { return participant.TargetRecord == target; });
        *failureIndex = static_cast<std::size_t>(found - state.Participants.begin());
    };
    const auto selected = [&](const auto& target) {
        return !remainder || std::any_of(state.Participants.begin(), state.Participants.end(),
            [&](const auto& participant) { return participant.TargetRecord == target.get() &&
                !participant.Prepared && !participant.Committed; });
    };
    if (remainder) {
        // Cancellation is not an exit observation. Consume every original tail
        // before replacing its token, payload or pre-reserved cleanup work.
        for (auto& target : state.Targets) if (selected(target) && target->Location) {
            identify(target.get());
            for (const auto& ticket : {target->PrepareTicket, target->CaptureTicket, target->CommitTicket, target->AbortTicket}) {
                if (!ticket) continue;
                LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, ticket);
                auto observed = target->Location->_state->Directory->InspectWork(ticket);
                if (!observed || observed.Value().DispatchPending)
                    return Result<void>::Failure("world.quiescence_round_pending", "The original callback payload must physically return before a new Prepare round.");
            }
        }
        if (!_nextQuiesceTransaction) {
            if (failureIndex) *failureIndex = state.Participants.size();
            return Result<void>::Failure("world.quiescence_transaction_capacity_exhausted", "The non-reusable Quiesce identity space is exhausted.");
        }
        const abi::QuiesceTransactionHandle round{_nextQuiesceTransaction++, 1};
        state.LastLocationPrepare.reset();
        for (auto& target : state.Targets) if (selected(target)) {
            identify(target.get());
            if (target->Location) {
                auto& location = *target->Location->_state;
                std::lock_guard lock(location.Mutex);
                if (location.QuiesceToken.Id && location.QuiesceToken != target->Transaction)
                    return Result<void>::Failure("world.location_quiesce_identity", "The original round no longer owns this controller.");
                // End the old round and install the new one under the same
                // controller lock: even a failed reservation stays closed.
                location.QuiesceToken = round;
            }
            target->PrepareDispatch.reset(); target->CommitDispatch.reset(); target->AbortDispatch.reset();
            target->PrepareTicket.reset(); target->CaptureTicket.reset(); target->CommitTicket.reset(); target->AbortTicket.reset();
            target->Transaction = round;
            target->PrepareObserved = false; target->CommitReturned = false;
        }
        for (auto& participant : state.Participants) if (!participant.Prepared && !participant.Committed) {
            participant.AbortFailed = false; participant.CommitPending = false; participant.CommitError = {};
        }
    }
    // Initial admission and retirement rounds use the same four-ticket and
    // immutable payload preparation. A round consumes no additional root slot.
    for (auto& target : state.Targets) {
        if (!selected(target) || !target->Location) continue;
        identify(target.get());
        auto& location = *target->Location->_state;
        if (!_locationObjects || location.Directory != _locationObjects->Directory ||
            (!target->AllowRemote && remainder && !location.Directory->IsCurrentOwner(location.Location)) ||
            (!remainder && !state.PreparationDeadlineNs && !location.Directory->IsCurrentOwner(location.Location)))
            return Result<void>::Failure("world.location_quiesce_identity", "Quiesce must run on its original registered object owner.");
        const auto valid = std::visit([&](const auto& entry) {
            std::lock_guard lock(location.Mutex);
            return location.Registered && location.Storage == entry.Value.get() &&
                location.ActualValue.lock() == entry.Value && location.Owner == entry.Owner &&
                location.World == target->World && location.Current == LocationObjectConstruction::Phase::Constructed &&
                (remainder ? location.QuiesceToken == target->Transaction : !location.QuiesceToken.Id) && !location.QuiesceRetired;
        }, target->Record);
        if (!valid) return Result<void>::Failure("world.location_quiesce_identity", "The original live object cannot join this Quiesce round.");
        if (!remainder) {
            target->AllowRemote = state.PreparationDeadlineNs != 0;
            if (state.ProtectedLocationCount == state.ProtectedLocationObjects.size())
                return Result<void>::Failure("location.wait_dependency_capacity", "Quiesce protected objects exceed the bounded Host dependency set.");
            if (!state.LocationTransaction.Valid()) {
                auto identity = location.Directory->AllocateTransactionIdentity();
                if (!identity) return Result<void>::Failure(identity.GetError());
                state.LocationTransaction = identity.Value();
            }
            state.ProtectedLocationObjects[state.ProtectedLocationCount++] = location.Object;
        }
        for (auto* ticket : {&target->CommitTicket, &target->AbortTicket, &target->PrepareTicket, &target->CaptureTicket}) {
            const auto category = ticket == &target->AbortTicket ? BudgetAdmissionCategory::Rollback :
                remainder ? BudgetAdmissionCategory::Retirement : QuiesceBudgetCategory(state.Reason);
            auto prepared = location.Directory->PrepareWork(location.Object,
                ticket == &target->CommitTicket || ticket == &target->AbortTicket ?
                    LocationDirectory::WorkKind::Cleanup : LocationDirectory::WorkKind::Business, location.Code, {}, {}, category);
            if (!prepared) return Result<void>::Failure(prepared.GetError());
            *ticket = std::move(prepared).Value();
            auto reserved = location.Directory->ReserveWorkCapacity(*ticket);
            if (!reserved) return Result<void>::Failure(reserved.GetError());
        }
        { std::lock_guard lock(location.Mutex);
          if (location.Directory->HasInvocationWorkFor(location.Object))
              return Result<void>::Failure("world.location_commands_pending", "Queued or running invocations must drain before Quiesce.");
          location.QuiesceToken = target->Transaction; }
    }
    std::sort(state.Participants.begin(), state.Participants.end(), [](const auto& left, const auto& right) {
        return std::tie(left.World.Index, left.World.Generation, left.ObjectKind, left.Type) <
            std::tie(right.World.Index, right.World.Generation, right.ObjectKind, right.Type);
    });
    for (auto& participant : state.Participants) {
        auto* target = participant.TargetRecord;
        if (!target->Location || (remainder && (participant.Prepared || participant.Committed))) continue;
        identify(target);
        if (!participant.CAbiLifecycle)
            return Result<void>::Failure("world.location_quiesce_lifecycle", "Location transaction requires its original complete C lifecycle.");
        const abi::ObjectQuiesceContext context{.StructSize = sizeof(context), .Reason = state.Reason,
            .Transaction = target->Transaction, .Owner = participant.Owner, .World = participant.World};
        const auto object = std::visit([](const auto& entry) { return entry.Value; }, target->Record);
        const auto before = state.LastLocationPrepare ? std::span(&state.LastLocationPrepare, 1) :
            std::span<std::shared_ptr<LocationDirectory::WorkTicket>>{};
        for (const auto call : {QuiesceCall::Prepare, QuiesceCall::Commit, QuiesceCall::Abort}) {
            auto& payload = call == QuiesceCall::Prepare ? target->PrepareDispatch :
                call == QuiesceCall::Commit ? target->CommitDispatch : target->AbortDispatch;
            const auto& ticket = call == QuiesceCall::Prepare ? target->PrepareTicket :
                call == QuiesceCall::Commit ? target->CommitTicket : target->AbortTicket;
            const auto dependencies = call == QuiesceCall::Prepare ? state.LocationDependencies(before) : state.LocationDependencies();
            const auto category = call == QuiesceCall::Abort ? BudgetAdmissionCategory::Rollback :
                remainder ? BudgetAdmissionCategory::Retirement : QuiesceBudgetCategory(state.Reason);
            auto prepared = LocationObjectFactoryAccess::PrepareQuiesceDispatch(target->Location, object,
                *participant.CAbiLifecycle, context, call, ticket, dependencies, category);
            if (!prepared) return Result<void>::Failure(prepared.GetError());
            payload = std::move(prepared).Value();
        }
        state.LastLocationPrepare = target->PrepareTicket;
    }
    return Result<void>::Success();
}

WorldQuiesceCommitReport WorldManager::PrepareQuiescenceRemainder(
    const std::shared_ptr<WorldQuiesceTransaction::State>& state) noexcept {
    WorldQuiesceCommitReport report;
    auto current = std::find_if(state->Participants.begin(), state->Participants.end(),
        [](const auto& participant) { return !participant.Committed; });
    try {
        if (!state->PreparingRemainder) {
            std::size_t failureIndex = state->Participants.size();
            auto prepared = PrepareQuiescenceDispatches(*state, true, &failureIndex);
            if (!prepared) {
                if (failureIndex < state->Participants.size()) current = state->Participants.begin() + failureIndex;
                abi::ModuleError error{}; abi::SetModuleError(&error, prepared.GetError().Code().data(), prepared.GetError().Message().data());
                AppendQuiesceBlocker(report, *current, error); return report;
            }
            state->PreparingRemainder = true;
        }
        for (current = state->Participants.begin(); current != state->Participants.end(); ++current) {
            if (current->Committed) continue;
            auto* target = current->TargetRecord;
            if (current->Prepared && !target->Location) continue;
            if (current->Prepared && target->Location && target->PrepareObserved) {
                const auto observed = target->Location->_state->Directory->InspectWork(target->PrepareTicket);
                if (observed && !observed.Value().DispatchPending && target->PrepareDispatch &&
                    target->PrepareDispatch->ProvedComplete(target->PrepareTicket)) continue;
            }
            const abi::ObjectQuiesceContext context{.StructSize = sizeof(context), .Reason = state->Reason,
                .Transaction = target->Transaction, .Owner = current->Owner, .World = current->World};
            abi::ModuleError error{};
            if (current->Diagnostics) current->Diagnostics->SetPhase(DiagnosticPhase::Quiesce);
            if (PrepareQuiesceParticipant(*current, context, error)) {
                current->Prepared = true; target->PrepareObserved = true;
                if (current->Diagnostics) current->Diagnostics->BeginQuiesce();
                continue;
            }
            if (!error.Code[0]) abi::SetModuleError(&error, "world.object_quiesce_prepare_failed", "A retirement participant rejected its new Prepare round.");
            AppendQuiesceBlocker(report, *current, error);
            if (target->Location) {
                auto observed = target->Location->_state->Directory->InspectWork(target->PrepareTicket);
                // An accepted remote Prepare is resumed with its same payload;
                // it is not a new round and must not be committed as a subset.
                if (!observed || observed.Value().DispatchPending) return report;
            }
            state->PreparingRemainder = false;
            for (auto& participant : state->Participants) if (!participant.Committed && participant.TargetRecord->Location) {
                auto* pending = participant.TargetRecord;
                LocationObjectFactoryAccess::DiscardQuiesceTicket(pending->Location, pending->PrepareTicket);
                LocationObjectFactoryAccess::DiscardQuiesceTicket(pending->Location, pending->CaptureTicket);
            }
            static_cast<void>(AdvanceQuiescenceRollback(state));
            return report;
        }
        state->PreparingRemainder = false;
        return report;
    } catch (...) {
        abi::ModuleError error{}; abi::SetModuleError(&error, "world.quiescence_round_failed", "The original root retains its retirement round after preparation failed.");
        if (current != state->Participants.end()) AppendQuiesceBlocker(report, *current, error);
        // Reservation/payload construction can throw before any callback was
        // entered. Those partial tickets are reclaimed by the next setup;
        // they must not become an unobservable pending Prepare forever.
        if (std::exchange(state->PreparingRemainder, false)) {
            for (auto& participant : state->Participants) if (!participant.Committed && participant.TargetRecord->Location) {
                auto* pending = participant.TargetRecord;
                LocationObjectFactoryAccess::DiscardQuiesceTicket(pending->Location, pending->PrepareTicket);
                LocationObjectFactoryAccess::DiscardQuiesceTicket(pending->Location, pending->CaptureTicket);
            }
            static_cast<void>(AdvanceQuiescenceRollback(state));
        }
        return report;
    }
}

Result<WorldQuiesceTransaction> WorldManager::PrepareQuiescenceTargets(
    std::shared_ptr<WorldQuiesceTransaction::State> state) {
    using Output = Result<WorldQuiesceTransaction>;
    auto dispatches = PrepareQuiescenceDispatches(*state, false, nullptr);
    if (!dispatches) return Output::Failure(dispatches.GetError());
    try {
        _quiesceTransactions.emplace(state->Token.Id, state);
    } catch (...) {
        return Result<WorldQuiesceTransaction>::Failure(
            "world.quiescence_tracking_failed",
            "Core could not publish the Host-owned Quiesce transaction marker.");
    }

    // From registration until Prepared is published, this stack frame owns
    // rollback even if diagnostic allocation throws before a handle escapes.
    // Pending remote tails stay in the original registry for reconciliation.
    auto rollbackPreparing = [this, &state](WorldManager*) noexcept {
        if (!state || state->Phase.load(std::memory_order_acquire) != WorldQuiescePhase::Preparing)
            return;
        for (auto& target : state->Targets) if (target->Location) {
            LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, target->PrepareTicket);
            LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, target->CaptureTicket);
        }
        static_cast<void>(AdvanceQuiescenceRollback(state));
    };
    std::unique_ptr<WorldManager, decltype(rollbackPreparing)> preparationGuard(this, rollbackPreparing);

    Error failure;
    for (auto& participant : state->Participants)
        if (participant.AccessSession) participant.AccessSession->Prepare();
    for (auto& participant : state->Participants) {
        if (participant.Diagnostics != nullptr) {
            participant.Diagnostics->SetPhase(DiagnosticPhase::Quiesce);
        }
        abi::ModuleError error{};
        const abi::ObjectQuiesceContext context{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ObjectQuiesceContext)),
            .Reason = state->Reason,
            .Transaction = participant.TargetRecord->Transaction,
            .Owner = participant.Owner,
            .World = participant.World,
        };
        if (PrepareQuiesceParticipant(participant, context, error, state->PreparationDeadlineNs)) {
            participant.Prepared = true;
            if (participant.Diagnostics != nullptr) {
                participant.Diagnostics->BeginQuiesce();
            }
            continue;
        }
        if (participant.Diagnostics != nullptr) {
            participant.Diagnostics->SetPhase(DiagnosticPhase::Runtime);
        }
        failure = Error::FromBuffers(error.Code, error.Message,
            "world.object_quiesce_prepare_failed", "A module object rejected Quiesce Prepare.");
        const auto eventCode =
            participant.ObjectKind ==
                    WorldQuiesceTransaction::State::Participant::Kind::Control
                ? "world.control_quiesce_rejected"
                : participant.ObjectKind ==
                          WorldQuiesceTransaction::State::Participant::Kind::System
                      ? "world.system_quiesce_rejected"
                      : "world.launcher_quiesce_rejected";
        _events.EmitKernel([&] {
            return Event::Create(
                Severity::RecoverableError,
                DiagnosticPhase::Quiesce,
                KernelDiagnosticProducer(
                    participant.Type,
                    participant.Owner,
                    participant.World),
                eventCode,
                "Module object Quiesce Prepare returned [" + std::string(failure.Code()) +
                    "]: " + std::string(failure.Message()),
                WorldObjectDiagnosticSubjects(
                    participant.Owner, participant.World));
        });
        break;
    }
    if (!failure.Code().empty()) {
        // Failure propagation belongs to this original transaction, not to
        // Directory's FIFO or a second lifecycle cancellation service.
        for (auto& target : state->Targets) if (target->Location) {
            LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, target->PrepareTicket);
            LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, target->CaptureTicket);
        }
        const bool restored = AdvanceQuiescenceRollback(state);
        return Result<WorldQuiesceTransaction>::Failure(
            restored ? failure.Code()
                     : "world.quiescence_prepare_rollback_failed",
            restored ? failure.Message()
                     : "A participant failed Prepare and an earlier participant could not Abort; the generation remains resident and closed.");
    }
    state->Phase.store(
        WorldQuiescePhase::Prepared, std::memory_order_release);
    return Result<WorldQuiesceTransaction>::Success(
        WorldQuiesceTransaction{std::move(state)});
}
} // namespace tye
