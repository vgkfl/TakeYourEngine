#include "WorldManagerPrivate.hpp"
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>

namespace tye {
namespace {
Result<void> ValidateWorldModuleMode(WorldModuleMode mode) noexcept {
    if (mode == WorldModuleMode::Auto) {
        return Result<void>::Failure(
            "world.auto_module_mode_unsupported",
            "Automatic module installation was removed; compose explicit installations through the runtime control layer.");
    }
    if (mode != WorldModuleMode::Manual) {
        return Result<void>::Failure(
            "world.module_mode_invalid",
            "A World module mode must be Manual.");
    }
    return Result<void>::Success();
}
}

WorldManager::WorldManager(EventLog& events)
    : _events(events),
      _scopeProviderId(TakeIdentity(NextWorldScopeProviderId)),
      _staticContext(
          this,
          [](void* manager, WorldHandle world) noexcept {
              const auto* view = ControlProviderView::Current;
              if (view && view->Manager == manager)
                  return std::find(view->ActiveWorlds.begin(), view->ActiveWorlds.end(), world) != view->ActiveWorlds.end();
              return static_cast<WorldManager*>(manager)->IsActive(world);
          },
          [](void* manager, WorldHandle world) noexcept {
              return static_cast<WorldManager*>(manager)->ScopeOf(world);
          },
          ControlAccessApi()),
      _staticRoot("StaticRoot", _staticContext),
      _launcherState(std::make_unique<LauncherRuntimeState>()) {}

Result<void> WorldManager::BindHostAccessRegistry(std::uint64_t hostIdentity,
    std::shared_ptr<BudgetLedger> budget) {
    if (!hostIdentity || !budget)
        return Result<void>::Failure("access.host_binding_invalid", "Host identity and common budget are required.");
    if (_accessRegistry) {
        if (_accessHostIdentity == hostIdentity && _accessBudget == budget.get())
            return Result<void>::Success();
        return Result<void>::Failure("access.host_rebind_rejected", "A Host canonical directory cannot be replaced.");
    }
    auto prepared = AccessRegistry::Create(hostIdentity, budget, 128);
    if (!prepared) return Result<void>::Failure(prepared.GetError());
    _accessRegistry = std::move(prepared).Value();
    _accessHostIdentity = hostIdentity;
    _accessBudget = budget.get();
    return _accessRegistry->BindPublicationOwner(this, &ValidateAccessPublicationOwner, _publicationVisibility);
}

Result<void> WorldManager::BindPublicationVisibilityGate(std::shared_ptr<PublicationVisibilityGate> gate) {
    if (!gate || (_publicationVisibility && _publicationVisibility != gate))
        return Result<void>::Failure("world.publication_gate_rebind", "The Host publication gate cannot be replaced.");
    if (_accessRegistry) {
        auto bound = _accessRegistry->BindPublicationOwner(this, &ValidateAccessPublicationOwner, gate);
        if (!bound) return bound;
    }
    _publicationVisibility = std::move(gate);
    return Result<void>::Success();
}

bool WorldManager::PrepareAccessPublication(const WorldChangeCandidate& candidate,
    const RuntimePlanSnapshot& plan, HostAccessPublicationProjection& projection) const noexcept {
    projection = {};
    if (!candidate.IsValid() || candidate._state->Manager != this ||
        !candidate._state->Preflighted || !candidate._state->CandidatePlanBuilt ||
        candidate._state->AccessPlan != &plan) return false;
    projection._owner = this;
    projection._candidate = &candidate;
    projection._plan = &plan;
    return true;
}

bool WorldManager::ValidateAccessPublicationOwner(const void* context, const HostCommandAccessGrantSet& set,
    const HostAccessPublicationProjection* projection) noexcept {
    const auto& owner = *static_cast<const WorldManager*>(context);
    if (!owner._accessRegistry || owner._accessHostIdentity != set.Directory()) return false;
    const WorldChangeCandidate::State* candidate = nullptr;
    if (projection && projection->_owner) {
        if (projection->_owner != &owner || !projection->_candidate || !projection->_plan ||
            !projection->_candidate->IsValid()) return false;
        candidate = projection->_candidate->_state.get();
        if (candidate->Manager != &owner || !candidate->Preflighted || !candidate->CandidatePlanBuilt ||
            candidate->AccessPlan != projection->_plan || !candidate->AccessSetCount ||
            !std::binary_search(candidate->AccessSets.get(), candidate->AccessSets.get() + candidate->AccessSetCount,
                &set, std::less<const HostCommandAccessGrantSet*>{})) return false;
    }
    const auto installed = [&](ModuleGenerationOwner module, AsyncScopeIdentity scope) {
        const bool isStatic = scope == MakeStaticAsyncScopeIdentity(module);
        if (!isStatic && (scope.Kind != AsyncScopeKind::World ||
            AsyncScopeIdentity::World(scope.AsLegacyWorld()) != scope)) return false;
        if (candidate) {
            using Kind = WorldChangeCandidate::State::Kind;
            if (candidate->Change == Kind::DestroyWorld && !isStatic &&
                scope.AsLegacyWorld() == candidate->DestroyedWorld) return false;
            const bool affected = isStatic ? candidate->AffectsStatic :
                std::any_of(candidate->WorldBaselines.begin(), candidate->WorldBaselines.end(),
                    [&](const auto& baseline) { return baseline.Handle == scope.AsLegacyWorld(); });
            if (affected && module.Module == candidate->CandidateOwner.Module) {
                // Removed/replaced generations must never fall back to the
                // still-resident owner while this candidate is being checked.
                if (candidate->Change == Kind::UninstallStatic || candidate->Change == Kind::UninstallWorld)
                    return false;
                if (candidate->Change == Kind::Replacement)
                    return module == candidate->CandidateOwner;
                if (candidate->Change == Kind::Install) {
                    const auto* bindings = &candidate->StagedBindings;
                    if (!isStatic) {
                        const auto scopeEntry = std::find_if(candidate->StagedWorlds.begin(), candidate->StagedWorlds.end(),
                            [&](const auto& entry) { return entry.Handle == scope.AsLegacyWorld(); });
                        if (scopeEntry == candidate->StagedWorlds.end()) return false;
                        bindings = &scopeEntry->Bindings;
                    }
                    const auto staged = bindings->find(module.Module);
                    return module == candidate->CandidateOwner && staged != bindings->end() &&
                        staged->second == module;
                }
            }
        }
        if (isStatic) return owner.HasStaticModuleBinding(module);
        const auto* world = owner._worlds.Get(scope.AsLegacyWorld());
        if (!world) return false;
        const auto binding = world->InstalledModules.find(module.Module);
        return binding != world->InstalledModules.end() && binding->second == module;
    };
    if (!installed(set.Owner(), set.Scope())) return false;
    for (const auto& entry : set.Entries()) {
        if ((entry.ProviderScope != set.Scope() && entry.ProviderScope != MakeStaticAsyncScopeIdentity(entry.Provider)) ||
            !installed(entry.Provider, entry.ProviderScope)) return false;
    }
    return true;
}

WorldManager::~WorldManager() {
    // Caller-held candidates may outlive this facade. Undo their preparations
    // while resident roots still exist, then close the non-owning manager route.
    while (_candidates) {
        auto& state = *_candidates;
        state.UnlinkCandidate();
        if (!state.Committed) CancelCandidateState(state);
        state.Manager = nullptr;
    }
    if (_accessRegistry) _accessRegistry->DetachPublicationOwner();
    for (;;) {
        const auto prepared = std::find_if(
            _quiesceTransactions.begin(),
            _quiesceTransactions.end(),
            [](const auto& entry) {
                return entry.second != nullptr &&
                       entry.second->Phase.load(std::memory_order_acquire) ==
                           WorldQuiescePhase::Prepared;
            });
        if (prepared == _quiesceTransactions.end()) {
            break;
        }
        WorldQuiesceTransaction transaction{prepared->second};
        static_cast<void>(AbortInstanceQuiescence(transaction));
    }
    for (auto& [id, transaction] : _quiesceTransactions) {
        static_cast<void>(id);
        if (transaction != nullptr) {
            transaction->Manager = nullptr;
        }
    }
    _quiesceTransactions.clear();
}

Result<WorldHandle> WorldManager::CreateWorld(
    std::string name,
    ValidationMode validation,
    WorldModuleMode moduleMode,
    std::vector<WorldCommandPortDependency> commandPortDependencies,
    std::unordered_set<TypeId> selectedOptionalCommands,std::string_view bindingKey,bool transient,WorldHandle authorWorld) {
    if(bindingKey.size()>=sizeof(WorldBindingKeyV1::Key) || bindingKey.find('\0')!=bindingKey.npos)
        return Result<WorldHandle>::Failure("world.binding_key_invalid","A logical World binding key must fit its copied context contract.");
    if (name.empty()) {
        return Result<WorldHandle>::Failure(
            "world.empty_name", "A World must have a non-empty name.");
    }
    if (static_cast<std::uint8_t>(validation) >
        static_cast<std::uint8_t>(ValidationMode::Safe)) {
        return Result<WorldHandle>::Failure(
            "world.validation_mode_invalid",
            "A World validation mode must be Release, Debug, or Safe.");
    }
    const auto validMode = ValidateWorldModuleMode(moduleMode);
    if (!validMode) return Result<WorldHandle>::Failure(validMode.GetError());
    for (std::size_t index = 0; index < commandPortDependencies.size(); ++index) {
        const auto& relation = commandPortDependencies[index];
        if (!relation.FirstModule.IsValid() || !relation.SecondModule.IsValid() ||
            relation.FirstPort == 0 || relation.SecondPort == 0 ||
            (relation.ActivationModule != relation.FirstModule &&
             relation.ActivationModule != relation.SecondModule) ||
            (relation.FirstModule == relation.SecondModule &&
             relation.FirstPort == relation.SecondPort) ||
            std::find(commandPortDependencies.begin(),
                      commandPortDependencies.begin() + index, relation) !=
                commandPortDependencies.begin() + index) {
            return Result<WorldHandle>::Failure(
                "world.command_port_dependency_invalid",
                "World Command Port dependencies require distinct, valid module/port endpoints.");
        }
    }

    if (!_scopeProviderId) {
        return Result<WorldHandle>::Failure(
            "world.scope_provider_exhausted",
            "World creation requires an unexhausted Scope provider identity.");
    }
    const auto handle = _worlds.Emplace(World{
        std::move(name),
        WorldState::Running,
        validation,
        0,
        moduleMode,
        {},
        {},
        {},
        {},
        nullptr,
        1,
        1,
        std::move(commandPortDependencies),
        std::move(selectedOptionalCommands),
    });
    // Emplace publishes the identity before root construction can allocate.
    // Keep its original erase capacity armed through every failed setup path.
    auto eraseUncreated = [handle](WorldManager* manager) noexcept {
        manager->_worlds.Erase(handle);
    };
    std::unique_ptr<WorldManager, decltype(eraseUncreated)> creationGuard(
        this, eraseUncreated);
    auto* world = _worlds.Get(handle);
    WorldContext context(_staticContext, handle);
    world->RootSystemHost =
        std::make_unique<WorldSystemHost>(
            world->Name, std::move(context), ScopeOf(handle),bindingKey,transient,authorWorld);
    auto connected = world->RootSystemHost->Connect(
        _staticRoot,
        BoundaryContract::ScopedServices());
    if (!connected) {
        return Result<WorldHandle>::Failure(connected.GetError());
    }
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Construct,
            KernelDiagnosticProducer(
                MakeTypeId("tye.world.manager"), {}, handle),
            "world.created",
            "World created.",
            {HostVerifiedDiagnosticSubject(abi::MakeWorldSubject(handle))});
    });
    creationGuard.release();
    return Result<WorldHandle>::Success(handle);
}

Result<WorldHandle> WorldManager::CreateStagedWorld(
    std::string name,
    ValidationMode validation,
    std::vector<WorldCommandPortDependency> commandPortDependencies,
    std::unordered_set<TypeId> selectedOptionalCommands,std::string_view bindingKey,bool transient,WorldHandle authorWorld) {
    auto created = CreateWorld(
        std::move(name), validation, WorldModuleMode::Manual,
        std::move(commandPortDependencies),
        std::move(selectedOptionalCommands),bindingKey,transient,authorWorld);
    if (!created) return created;
    auto* world = _worlds.Get(created.Value());
    world->State = WorldState::Paused;
    world->ActivationStaged = true;
    return created;
}

Result<void> WorldManager::SetModuleMode(
    WorldHandle world,
    WorldModuleMode mode) {
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->State == WorldState::Destroying) {
        return Result<void>::Failure(
            "world.invalid_module_mode_target",
            "Module mode requires an active, non-destroying World.");
    }
    auto validMode = ValidateWorldModuleMode(mode);
    if (!validMode) return validMode;
    if (record->ModuleMode == mode) {
        return Result<void>::Success();
    }
    record->ModuleMode = mode;
    return Result<void>::Success();
}

WorldModuleMode WorldManager::GetModuleMode(WorldHandle world) const noexcept {
    const auto* record = _worlds.Get(world);
    return record == nullptr ? WorldModuleMode::Manual : record->ModuleMode;
}

SchedulerScopeProvider WorldManager::ScopeProvider() noexcept {
    return SchedulerScopeProvider{
        WorldSchedulerScopeDomain,
        _scopeProviderId,
        this,
        [](void* context, SchedulerScopeId scope) noexcept {
            auto& worlds = *static_cast<WorldManager*>(context);
            const auto worldHandle = DecodeWorldScope(scope);
            if (scope != worlds.ScopeOf(worldHandle)) {
                return SchedulerScopeState::Unavailable;
            }
            const auto* world = worlds.Get(worldHandle);
            if (world == nullptr) {
                return SchedulerScopeState::Unavailable;
            }
            return world->State == WorldState::Running
                       ? SchedulerScopeState::Runnable
                       : SchedulerScopeState::Suspended;
        },
        [](void* context,
           SchedulerScopeId scope,
           const ScopeFailureView& failure) noexcept {
            auto& worlds = *static_cast<WorldManager*>(context);
            const auto worldHandle = DecodeWorldScope(scope);
            if (scope != worlds.ScopeOf(worldHandle)) {
                return;
            }
            worlds.ApplyScopeFailureNoexcept(worldHandle, failure);
        },
        {},
    };
}

void WorldManager::ApplyScopeFailureNoexcept(
    WorldHandle handle,
    const ScopeFailureView& failure) noexcept {
    auto* world = _worlds.Get(handle);
    if (world == nullptr || world->State == WorldState::Paused ||
        world->State == WorldState::Pausing ||
        world->State == WorldState::Destroying) {
        return;
    }

    world->State = WorldState::Pausing;
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::RecoverableError,
            DiagnosticPhase::Execute,
            KernelDiagnosticProducer(
                MakeTypeId("tye.world.manager"), {}, handle),
            std::string(failure.Code),
            std::string(failure.Message),
            {HostVerifiedDiagnosticSubject(
                abi::MakeWorldSubject(handle))});
    });
}

World* WorldManager::Get(WorldHandle handle) noexcept {
    return _worlds.Get(handle);
}

const World* WorldManager::Get(WorldHandle handle) const noexcept {
    return _worlds.Get(handle);
}

ValidationMode WorldManager::GetValidationMode(
    WorldHandle handle) const noexcept {
    const auto* world = _worlds.Get(handle);
    return world == nullptr ? ValidationMode::Debug : world->Validation;
}

Result<WorldChangeCandidate> WorldManager::PrepareSourceRefresh(WorldHandle handle,TypeId type,ModuleGenerationOwner owner){
    using Output=Result<WorldChangeCandidate>;auto* world=_worlds.Get(handle);
    if(!world || !_worlds.IsActive(handle) || world->ActivationStaged || world->State==WorldState::Destroying || !world->RootSystemHost || !owner.IsValid())return Output::Failure("world.source_refresh_invalid","Source refresh requires its original published World and provider.");
    const auto found=world->Locals.find(type);
    if(found==world->Locals.end() || found->second.Owner!=owner || !found->second.SystemHost || found->second.Location || found->second.HostPorts)return Output::Failure("world.source_refresh_unsupported","Only the original ordinary Control source without Host Ports can be refreshed.");
    auto before=found->second.SystemHost;auto after=RefreshCAbiPlanSystemHost(*before);if(!after)return Output::Failure(after.GetError());
    if(SystemHostTopologyTransaction::SourcePlanFingerprint(*before)==SystemHostTopologyTransaction::SourcePlanFingerprint(*after.Value()))return Output::Failure("world.source_refresh_unchanged","The original immutable source definitions have not changed.");
    BudgetReservation reservation;
    if(_accessBudget){auto reserved=_accessBudget->Reserve({BudgetSubsystem::Graph,BudgetAdmissionCategory::Ordinary,BudgetValueKind::Estimated,
        sizeof(WorldChangeCandidate::State)+sizeof(WorldChangeCandidate::State::WorldBaseline)+sizeof(WorldChangeCandidate::State::PreparedHostConnection)+sizeof(WorldChangeCandidate::State::ResidentHostConnection),1,{MakeTypeId("tye.world.source_refresh"),_scopeProviderId,1}});
        if(!reserved)return Output::Failure(reserved.GetError());reservation=std::move(reserved).Value();auto committed=reservation.Commit();if(!committed)return Output::Failure(committed.GetError());}
    auto state=std::make_unique<WorldChangeCandidate::State>(*this);state->Change=WorldChangeCandidate::State::Kind::SourceRefresh;state->PreviousOwner=state->CandidateOwner=owner;
    if(_accessBudget)state->PreparationStorage=std::make_shared<BudgetReservation>(std::move(reservation));
    state->WorldBaselines.push_back({handle,world->RootSystemHost->Revision(),world->BindingRevision,world->CodeRevision,world->Validation,world->State});
    state->RefreshedSource.emplace(WorldChangeCandidate::State::SourceRefresh{handle,type,owner,before,after.Value()});
    state->PreparedHosts.reserve(1);state->ResidentHosts.reserve(1);
    auto connected=after.Value()->PrepareConnect(*world->RootSystemHost,BoundaryContract::ScopedServices());if(!connected)return Output::Failure(connected.GetError());
    state->PreparedHosts.push_back({after.Value().get(),world->RootSystemHost.get(),BoundaryContract::ScopedServices(),std::move(connected).Value(),after.Value(),{}});
    state->ResidentHosts.push_back({before.get(),world->RootSystemHost.get(),BoundaryContract::ScopedServices()});
    WorldChangeCandidate candidate;candidate._state=std::move(state);return Output::Success(std::move(candidate));
}

Result<WorldChangeCandidate> WorldManager::PrepareValidationMode(
    WorldHandle handle,
    ValidationMode validation) {
    auto* world = _worlds.Get(handle);
    if (world == nullptr || world->State == WorldState::Destroying) {
        return Result<WorldChangeCandidate>::Failure(
            "world.validation_candidate_invalid",
            "A validation-mode change requires an active World.");
    }
    if (static_cast<std::uint8_t>(validation) >
        static_cast<std::uint8_t>(ValidationMode::Safe)) {
        return Result<WorldChangeCandidate>::Failure(
            "world.validation_mode_invalid",
            "A World validation mode must be Release, Debug, or Safe.");
    }
    if (world->Validation == validation) {
        return Result<WorldChangeCandidate>::Failure(
            "world.validation_mode_unchanged",
            "The World already uses the requested validation mode.");
    }
    try {
        auto state = std::make_unique<WorldChangeCandidate::State>(*this);
        state->Change = WorldChangeCandidate::State::Kind::ValidationMode;
        state->CandidateValidation = validation;
        state->WorldBaselines.push_back(
            WorldChangeCandidate::State::WorldBaseline{
                handle,
                world->RootSystemHost == nullptr
                    ? 0
                    : world->RootSystemHost->Revision(),
                world->BindingRevision,
                world->CodeRevision,
                world->Validation,
            });
        WorldChangeCandidate candidate;
        candidate._state = std::move(state);
        return Result<WorldChangeCandidate>::Success(std::move(candidate));
    } catch (const std::exception& exception) {
        return Result<WorldChangeCandidate>::Failure(
            "world.validation_candidate_allocation_failed",
            exception.what());
    } catch (...) {
        return Result<WorldChangeCandidate>::Failure(
            "world.validation_candidate_allocation_failed",
            "WorldManager could not allocate the validation-mode candidate.");
    }
}

Result<WorldChangeCandidate> WorldManager::PrepareActivate(WorldHandle handle, std::uint64_t waitDeadlineNs) {
    auto* world = _worlds.Get(handle);
    if (world == nullptr || !world->ActivationStaged ||
        world->State != WorldState::Paused || world->RootSystemHost == nullptr) {
        return Result<WorldChangeCandidate>::Failure(
            "world.activation_candidate_invalid",
            "Activation requires a staged, paused World with a root SystemHost.");
    }
    try {
        auto state = std::make_unique<WorldChangeCandidate::State>(*this);
        state->Change = WorldChangeCandidate::State::Kind::ActivateWorld;
        state->ActivatedWorld = handle;
        state->PreparationDeadlineNs = waitDeadlineNs;
        if (_locationObjects) {
            auto inputs = MakeLocationPreparationInputs(_locationObjects->Directory, waitDeadlineNs);
            if (!inputs) return Result<WorldChangeCandidate>::Failure(inputs.GetError());
            state->LocationInputs = std::move(inputs).Value();
        }
        state->WorldBaselines.push_back(
            WorldChangeCandidate::State::WorldBaseline{
                handle, world->RootSystemHost->Revision(),
                world->BindingRevision, world->CodeRevision,
                world->Validation, world->State});
        WorldChangeCandidate candidate;
        candidate._state = std::move(state);
        return Result<WorldChangeCandidate>::Success(std::move(candidate));
    } catch (...) {
        return Result<WorldChangeCandidate>::Failure(
            "world.activation_candidate_allocation_failed",
            "WorldManager could not retain the World activation candidate.");
    }
}

void WorldManager::DrainCommittedEpochEvents() noexcept {
    bool emitFailed = false;
    _worlds.ForEach([this, &emitFailed](WorldHandle handle, World& world) {
        while (!emitFailed && world.PendingValidationEventCount != 0) {
            if (_events.EmitKernel([&] {
                    return Event::Create(
                    Severity::Info,
                    DiagnosticPhase::EpochBoundary,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.world.manager"), {}, handle),
                    "world.validation_mode_changed",
                    "World validation mode changed at Epoch boundary.",
                    {HostVerifiedDiagnosticSubject(
                        abi::MakeWorldSubject(handle))});
                })) {
                --world.PendingValidationEventCount;
            } else {
                emitFailed = true;
            }
        }
    });
}

Result<void> WorldManager::RequestPause(
    WorldHandle handle,
    std::string_view code, std::string_view message,Severity severity) {
    auto* world = _worlds.Get(handle);
    if (world == nullptr) {
        return Result<void>::Failure(
            "world.invalid_handle", "Cannot pause an inactive World.");
    }
    if (world->State == WorldState::Paused ||
        world->State == WorldState::Pausing) {
        return Result<void>::Success();
    }
    if (world->State == WorldState::Destroying) {
        return Result<void>::Failure(
            "world.destroying", "Cannot pause a destroying World.");
    }

    world->State = WorldState::Pausing;
    _events.EmitKernel([&] {
        return Event::Create(
            severity,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(
                MakeTypeId("tye.world.manager"), {}, handle),
            std::move(code),
            std::move(message),
            {HostVerifiedDiagnosticSubject(abi::MakeWorldSubject(handle))});
    });
    return Result<void>::Success();
}

void WorldManager::FinalizePauses() {
    _worlds.ForEach([this](WorldHandle handle, World& world) {
        if (world.State != WorldState::Pausing) {
            return;
        }
        world.State = WorldState::Paused;
        for (auto& [identity, binding] : _launcherState->Bindings) {
            static_cast<void>(identity);
            if (binding.View.World == handle &&
                binding.View.State == abi::LauncherBindingState::Active) {
                binding.View.State = abi::LauncherBindingState::Paused;
                binding.Context.Binding = binding.View;
            }
        }
        _events.EmitKernel([&] {
            return Event::Create(
                Severity::Info,
                DiagnosticPhase::EpochBoundary,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.world.manager"), {}, handle),
                "world.paused",
                "World reached its pause boundary.",
                {HostVerifiedDiagnosticSubject(
                    abi::MakeWorldSubject(handle))});
        });
    });
}

Result<void> WorldManager::Resume(WorldHandle handle) {
    auto* world = _worlds.Get(handle);
    if (world == nullptr) {
        return Result<void>::Failure(
            "world.invalid_handle", "Cannot resume an inactive World.");
    }
    if (world->ActivationStaged) {
        return Result<void>::Failure(
            "world.activation_required",
            "A staged World requires explicit activation before it can resume.");
    }
    if (world->State != WorldState::Paused) {
        return Result<void>::Failure(
            "world.not_paused", "World must be Paused before it can resume.");
    }

    world->State = WorldState::Recovering;
    const std::array targets{handle};
    ResumeChangeScopesAtEpochBoundary(targets);
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(
                MakeTypeId("tye.world.manager"), {}, handle),
            "world.resumed",
            "World resumed.",
            {HostVerifiedDiagnosticSubject(abi::MakeWorldSubject(handle))});
    });
    return Result<void>::Success();
}

void WorldManager::ResumeChangeScopesAtEpochBoundary(
    std::span<const WorldHandle> worlds) noexcept {
    for (const auto handle : worlds) {
        auto* world = _worlds.Get(handle);
        // Scope restoration cannot publish a dormant World's execution graph.
        if (world == nullptr || world->ActivationStaged ||
            world->State == WorldState::Destroying) {
            continue;
        }
        if (world->State == WorldState::Paused ||
            world->State == WorldState::Pausing ||
            world->State == WorldState::Recovering) {
            for (auto& [identity, binding] : _launcherState->Bindings) {
                static_cast<void>(identity);
                if (binding.View.World == handle &&
                    binding.View.State == abi::LauncherBindingState::Paused) {
                    binding.View.State = abi::LauncherBindingState::Active;
                    binding.Context.Binding = binding.View;
                }
            }
            world->State = WorldState::Running;
        }
    }
}

Result<WorldChangeCandidate> WorldManager::PrepareDestroy(
    WorldHandle handle, std::uint64_t waitDeadlineNs) {
    auto* world = _worlds.Get(handle);
    if (world == nullptr) {
        return Result<WorldChangeCandidate>::Failure(
            "world.invalid_handle", "Cannot destroy an inactive World.");
    }
    if (world->State != WorldState::Paused &&
        world->State != WorldState::Destroying) {
        return Result<WorldChangeCandidate>::Failure(
            "world.must_pause",
            "World must reach Paused before a destroy transaction starts.");
    }

    try {
        auto state = std::make_unique<WorldChangeCandidate::State>(*this);
        state->Change = WorldChangeCandidate::State::Kind::DestroyWorld;
        state->DestroyedWorld = handle;
        state->WorldBaselines.push_back(
            WorldChangeCandidate::State::WorldBaseline{
                handle,
                world->RootSystemHost == nullptr
                    ? 0
                    : world->RootSystemHost->Revision(),
                world->BindingRevision,
                world->CodeRevision,
                world->Validation,
                WorldState::Destroying,
            });

        _worlds.ReserveErases(1);
        state->ExcludedLauncherBindings.reserve(
            _launcherState->Bindings.size());
        state->ExcludedLauncherInstances.reserve(
            _launcherState->Instances.size());
        state->RetiredLauncherBindings.reserve(
            _launcherState->Bindings.size());
        state->RetiredLauncherInstances.reserve(
            _launcherState->Instances.size());
        state->ExcludedHostPorts.reserve(
            world->Locals.size() + world->Systems.size() +
            _launcherState->Instances.size());
        state->ResidentHosts.reserve(1);

        if (world->RootSystemHost == nullptr) {
            return Result<WorldChangeCandidate>::Failure(
                "world.destroy_root_missing",
                "A destroy candidate requires the resident World root SystemHost.");
        }
        const auto rootConnection =
            world->RootSystemHost->ConnectionSnapshot();
        if (rootConnection.Parent == nullptr) {
            return Result<WorldChangeCandidate>::Failure(
                "world.destroy_topology_missing",
                "The World root is not attached to the runtime topology.");
        }
        state->ResidentHosts.push_back(
            WorldChangeCandidate::State::ResidentHostConnection{
                world->RootSystemHost.get(),
                rootConnection.Parent,
                rootConnection.Boundary,
            });

        for (const auto& [identity, binding] : _launcherState->Bindings) {
            if (binding.View.World == handle) {
                state->ExcludedLauncherBindings.push_back(identity);
            }
        }
        for (const auto& [key, launcher] : _launcherState->Instances) {
            bool ownerRemainsInstalled = HasStaticModuleBinding(key.Owner);
            _worlds.ForEach(
                [&](WorldHandle candidateHandle, const World& candidate) {
                    if (candidateHandle == handle) return;
                    const auto found = candidate.InstalledModules.find(
                        key.Owner.Module);
                    if (found != candidate.InstalledModules.end() &&
                        found->second == key.Owner) {
                        ownerRemainsInstalled = true;
                    }
                });
            if (!RetainLauncherInstanceAfterScopeRemoval(
                    key,
                    launcher,
                    _launcherState->Bindings,
                    ownerRemainsInstalled,
                    handle)) {
                state->ExcludedLauncherInstances.push_back(key);
                if (launcher.HostPorts != nullptr) {
                    state->ExcludedHostPorts.push_back(
                        launcher.HostPorts.get());
                }
            }
        }
        const auto collectPorts = [&](const auto& entries) {
            for (const auto& [type, entry] : entries) {
                static_cast<void>(type);
                if (entry.HostPorts != nullptr) {
                    state->ExcludedHostPorts.push_back(entry.HostPorts.get());
                }
            }
        };
        collectPorts(world->Locals);
        collectPorts(world->Systems);

        auto objectQuiesce = PrepareWorldDestroyQuiescence(handle, waitDeadlineNs);
        if (!objectQuiesce) {
            return Result<WorldChangeCandidate>::Failure(Error::Compose(
                "world.destroy_quiesce_busy",
                {"World destroy Quiesce Prepare returned [",
                 objectQuiesce.GetError().Code(), "]: ",
                 objectQuiesce.GetError().Message()}));
        }
        state->ObjectQuiesce = std::move(objectQuiesce).Value();
        world->State = WorldState::Destroying;

        WorldChangeCandidate candidate;
        candidate._state = std::move(state);
        return Result<WorldChangeCandidate>::Success(std::move(candidate));
    } catch (const std::exception& exception) {
        return Result<WorldChangeCandidate>::Failure(
            "world.destroy_candidate_allocation_failed", exception.what());
    } catch (...) {
        return Result<WorldChangeCandidate>::Failure(
            "world.destroy_candidate_allocation_failed",
            "WorldManager could not prepare the destroy transaction.");
    }
}

Result<void> WorldManager::DestroyWorldForRuntimeShutdown(
    WorldHandle handle, std::uint64_t waitDeadlineNs) {
    auto* world = _worlds.Get(handle);
    if (world == nullptr) {
        return Result<void>::Failure(
            "world.invalid_handle", "Cannot destroy an inactive World.");
    }
    if (world->State != WorldState::Paused &&
        world->State != WorldState::Destroying) {
        return Result<void>::Failure(
            "world.must_pause", "World must reach Paused before destruction.");
    }

    std::vector<ModuleGenerationOwner> launcherOwners;
    try {
        launcherOwners.reserve(_launcherState->Bindings.size());
        for (const auto& [identity, binding] : _launcherState->Bindings) {
            static_cast<void>(identity);
            if (binding.View.World != handle) continue;
            if (std::find(
                    launcherOwners.begin(), launcherOwners.end(),
                    binding.View.Owner) == launcherOwners.end()) {
                launcherOwners.push_back(binding.View.Owner);
            }
        }
    } catch (...) {
        return Result<void>::Failure(
            "world.launcher_destroy_allocation_failed",
            "Core could not prepare the World Launcher retirement set.");
    }

    WorldQuiesceTransaction quiesce;
    bool alreadyCommitted = false;
    auto resumed = ResumeQuiescenceForRuntimeShutdown({}, handle, "world.shutdown_retirement_blocked");
    if (!resumed) return resumed;
    const auto retained = std::find_if(_quiesceTransactions.begin(), _quiesceTransactions.end(),
        [&](const auto& entry) {
            return entry.second && !entry.second->RetirementPublished &&
                entry.second->Covers == WorldQuiesceTransaction::State::Coverage::DestroyWorld &&
                entry.second->World == handle &&
                entry.second->Phase.load(std::memory_order_acquire) == WorldQuiescePhase::CommittedRetiring;
        });
    if (retained != _quiesceTransactions.end()) {
        quiesce = WorldQuiesceTransaction{retained->second};
        alreadyCommitted = true;
    } else if (world->State == WorldState::Paused) {
        auto objectQuiesce = PrepareInstanceQuiescenceImpl({}, handle,
            abi::ObjectQuiesceReason::WorldDestroy, ObjectQuiesceSelection::DestroyWorld, waitDeadlineNs, true);
        if (!objectQuiesce) {
            return Result<void>::Failure(Error::Compose(
                "world.destroy_quiesce_busy",
                {"World shutdown Quiesce Prepare returned [",
                 objectQuiesce.GetError().Code(), "]: ",
                 objectQuiesce.GetError().Message()}));
        }
        quiesce = std::move(objectQuiesce).Value();
    } else {
        return Result<void>::Failure("world.shutdown_quiesce_state_missing",
            "A Destroying World has no retained shutdown Quiesce transaction.");
    }
    world->State = WorldState::Destroying;
    if (!alreadyCommitted) {
        auto committed = CommitInstanceQuiescence(quiesce);
        if (!committed) {
            return Result<void>::Failure(committed.GetError());
        }
        if (committed.Value().HasBlockers()) {
            const auto& blocker = committed.Value().Blockers.front();
            const auto failure = Error::FromBuffers(
                blocker.Error.Code, blocker.Error.Message, "", "");
            return Result<void>::Failure(Error::Compose(
                "world.shutdown_retirement_blocked",
                {"A World object Commit callback retained retirement blocker [",
                 failure.Code(), "]."}));
        }
    }
    RetireWorldControlBindings(handle);
    for (auto& [type, system] : world->Systems) {
        static_cast<void>(type);
        RetireSystemEntryAtCommit(system);
    }
    world->Systems.clear();
    for (auto& [type, control] : world->Locals) {
        static_cast<void>(type);
        RetireControlEntryAtCommit(control);
    }
    world->Locals.clear();
    for (auto iterator = _launcherState->Bindings.begin();
         iterator != _launcherState->Bindings.end();) {
        if (iterator->second.View.World == handle) {
            iterator->second.View.State = abi::LauncherBindingState::Retired;
            iterator->second.Context.Binding = iterator->second.View;
            iterator = _launcherState->Bindings.erase(iterator);
        } else {
            ++iterator;
        }
    }
    for (const auto owner : launcherOwners) {
        bool remainsInstalled = HasStaticModuleBinding(owner);
        _worlds.ForEach([&](WorldHandle candidateHandle, const World& candidate) {
            if (candidateHandle == handle) return;
            const auto found = candidate.InstalledModules.find(owner.Module);
            if (found != candidate.InstalledModules.end() &&
                found->second == owner) {
                remainsInstalled = true;
            }
        });
        for (auto iterator = _launcherState->Instances.begin();
             iterator != _launcherState->Instances.end();) {
            if (iterator->first.Owner != owner ||
                RetainLauncherInstanceAfterScopeRemoval(
                    iterator->first,
                    iterator->second,
                    _launcherState->Bindings,
                    remainsInstalled,
                    handle)) {
                ++iterator;
                continue;
            }
            if (iterator->second.Host != nullptr) {
                iterator->second.Host->Disconnect();
            }
            RetireAccessSession(iterator->second.AbiHostServices);
            iterator = _launcherState->Instances.erase(iterator);
        }
    }
    _planUnitCache.clear();
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Destroy,
            KernelDiagnosticProducer(
                MakeTypeId("tye.world.manager"), {}, handle),
            "world.destroyed",
            "World LocalContext destroyed.",
            {HostVerifiedDiagnosticSubject(abi::MakeWorldSubject(handle))});
    });
    _worlds.Erase(handle);
    RetireInstanceQuiescence(quiesce);
    RetireShutdownQuiescence();
    return Result<void>::Success();
}
} // namespace tye
