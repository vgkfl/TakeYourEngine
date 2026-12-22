#include "WorldManagerPrivate.hpp"

namespace tye {
void LocationObjectFactoryAccess::RunCommandBind(CAbiPersistentCommand& command, CommandBindContext& context) {
    const auto reject = [&](std::string_view code, std::string_view message) { context.Reject(std::move(code), std::move(message)); };
    const auto* declarations = detail::HostBuildContextAccess::ControlDeclarations(context);
    if (!declarations || declarations->Declare != &WorldManager::CandidateControlView::Declare || !declarations->Context) {
        reject("world.location_bind_authority", "Remote Bind requires the original exclusive candidate preparation context."); return;
    }
    const auto& candidate = static_cast<const WorldManager::CandidateControlView*>(declarations->Context)->Candidate;
    auto* manager = candidate.Manager;
    const auto inputs = candidate.LocationInputs;
    const auto directory = command.Placement->Directory();
    if (!inputs || !inputs->DeadlineNs || !manager->_locationObjects ||
        manager->_locationObjects->Directory != directory || inputs->DeadlineNs <= LocationDirectory::NowNs()) {
        reject("world.location_bind_authority", "An unexpired lock-free preparation wait and exact Host directory are required."); return;
    }
    auto root = manager->_locationObjects->Root.lock();
    if (!root) { reject("world.location_bind_root", "Original Host root is unavailable."); return; }
    const auto& view = *static_cast<const WorldManager::CandidateControlView*>(declarations->Context);
    const auto visit = [&](auto&& function) {
        const auto scope = [&](WorldHandle world, const auto& resident) {
            const auto* staged = view.Entries(world);
            for (const auto& [type, entry] : resident)
                if (!view.Excludes(entry, world) && (!staged || !staged->contains(type))) function(world, entry);
            if (staged) for (const auto& [type, entry] : *staged) { static_cast<void>(type); function(world, entry); }
        };
        scope({}, manager->_statics);
        manager->_worlds.ForEach([&](WorldHandle world, const World& record) { scope(world, record.Locals); });
    };
    std::size_t count = 0, worlds = 0;
    visit([&](WorldHandle, const ContextEntry&) { ++count; });
    manager->_worlds.ForEach([&](WorldHandle, const World&) { ++worlds; });
    const auto capabilities = detail::HostBuildContextAccess::Providers(context);
    std::uint64_t bytes = sizeof(CommandBindDispatch) + sizeof(CommandBindingState) + 128;
    const auto add = [&](std::size_t n, std::size_t size) {
        if (n > (std::numeric_limits<std::uint64_t>::max() - bytes) / size) return false;
        bytes += n * size; return true;
    };
    if (!add(count, sizeof(WorldManager::ControlProviderView::Provider)) || !add(worlds, sizeof(WorldHandle)) ||
        !add(capabilities.size(), sizeof(ModuleGenerationOwner))) {
        reject("world.location_bind_storage", "Bind snapshot storage overflow."); return;
    }
    auto budget = directory->ReserveHostStorage(bytes);
    if (!budget) { reject(budget.GetError().Code(), budget.GetError().Message()); return; }
    auto classified = budget.Value().ReclassifyValue(BudgetValueKind::Estimated, 1);
    if (!classified) { reject(classified.GetError().Code(), classified.GetError().Message()); return; }
    // The registry view is uniquely owned. First-bind admission already owns
    // the attempt, so transfer it rather than manufacture a second authority.
    // A timed-out original record remains rejected and never regains it.
    auto dispatch = std::make_shared<CommandBindDispatch>(command);
    dispatch->Root = std::move(root);
    auto& providers = dispatch->Providers;
    providers.Manager = manager;
    providers.Declarations = manager->ControlAccessApi();
    providers.Declarations.Context = &providers;
    providers.Declarations.Declare = &WorldManager::ControlProviderView::Declare;
    providers.Declarations.Resolve = nullptr; providers.Declarations.Release = nullptr;
    providers.Declarations.QueryOwner = nullptr; providers.Declarations.EndExecution = nullptr;
    providers.Providers.reserve(count); providers.ActiveWorlds.reserve(worlds);
    std::array<std::shared_ptr<LocationDirectory::Lease>, 64> protectedObjects = inputs->Objects;
    auto protectedCount = inputs->Count;
    bool overflow = false;
    visit([&](WorldHandle world, const ContextEntry& entry) {
        ContextEntry owned;
        owned.Owner = entry.Owner; owned.Type = entry.Type; owned.Value = entry.Value; owned.Location = entry.Location;
        if (entry.Lifecycle) {
            // Only the common validator's immutable interface contract is
            // copied. Factories/Host graphs remain under their original owner.
            owned.Lifecycle.emplace();
            auto& contract = *owned.Lifecycle; const auto& original = *entry.Lifecycle;
            contract.Scope = original.Scope; contract.Interface = original.Interface;
            contract.InterfaceVersion = original.InterfaceVersion; contract.InterfaceSize = original.InterfaceSize;
            contract.ContractHash = original.ContractHash; contract.AllowedAccess = original.AllowedAccess;
        }
        if (entry.Location) {
            const auto& lease = entry.Location->_state->Object;
            if (std::find(protectedObjects.begin(), protectedObjects.begin() + protectedCount, lease) == protectedObjects.begin() + protectedCount) {
                if (protectedCount == protectedObjects.size()) overflow = true;
                else protectedObjects[protectedCount++] = lease;
            }
        }
        providers.Providers.push_back({world, std::move(owned)});
    });
    if (overflow) { reject("world.location_bind_dependencies", "Bind provider dependencies exceed the bounded transaction capacity."); return; }
    manager->_worlds.ForEach([&](WorldHandle world, const World&) { providers.ActiveWorlds.push_back(world); });
    dispatch->CapabilityProviders.assign(capabilities.begin(), capabilities.end());
    // SDK Command state can retain this table after Bind. Own the World value
    // without retaining its removable slot or creating object -> root cycles.
    // StaticContext identity stays the original manager address (access key).
    struct ContextOwner {
        BudgetReservation Budget;
        WorldContext BindWorld, RunWorld;
        CommandContextTable Table;
    };
    const auto original = context.Contexts();
    const auto entries = original ? original->Entries.size() : 0;
    constexpr auto perEntry = sizeof(std::pair<const TypeId, CommandContextObjects>) + 64;
    if (entries > (std::numeric_limits<std::uint64_t>::max() - sizeof(ContextOwner) - 64) / perEntry) {
        reject("world.location_bind_storage", "Context storage overflow."); return;
    }
    auto contextBudget = directory->ReserveHostStorage(sizeof(ContextOwner) + 64 + entries * perEntry);
    if (!contextBudget) { reject(contextBudget.GetError().Code(), contextBudget.GetError().Message()); return; }
    auto contextClassified = contextBudget.Value().ReclassifyValue(BudgetValueKind::Estimated, 1);
    if (!contextClassified) { reject(contextClassified.GetError().Code(), contextClassified.GetError().Message()); return; }
    auto charged = contextBudget.Value().Commit();
    if (!charged) { reject(charged.GetError().Code(), charged.GetError().Message()); return; }
    auto contexts = std::make_shared<ContextOwner>();
    contexts->Budget = std::move(contextBudget).Value();
    if (original) contexts->Table = *original;
    const auto worldEntry = contexts->Table.Entries.find(TypeIdOf<WorldContext>());
    if (worldEntry != contexts->Table.Entries.end()) {
        auto& values = worldEntry->second;
        const bool shared = values.Bind == values.Run;
        if (values.Bind) { contexts->BindWorld = *static_cast<WorldContext*>(values.Bind); values.Bind = &contexts->BindWorld; }
        if (shared) values.Run = values.Bind;
        else if (values.Run) { contexts->RunWorld = *static_cast<WorldContext*>(values.Run); values.Run = &contexts->RunWorld; }
    }
    auto table = std::shared_ptr<const CommandContextTable>(contexts, &contexts->Table);
    dispatch->Context.emplace(detail::HostBuildContextAccess::OwnedInvocation(context, std::move(table),
        dispatch->CapabilityProviders, &providers.Declarations));
    auto prepared = command.Placement->Prepare();
    if (!prepared) { reject(prepared.GetError().Code(), prepared.GetError().Message()); return; }
    const auto ticket = prepared.Value();
    const auto before = candidate.LastLocationPreparation;
    auto attached = directory->AttachDispatch(ticket, dispatch, std::move(budget).Value(),
        {inputs->Transaction, std::span(protectedObjects.data(), protectedCount), before ?
            std::span(&before, 1) : std::span<const std::shared_ptr<LocationDirectory::WorkTicket>>{}});
    if (!attached) { reject(attached.GetError().Code(), attached.GetError().Message()); return; }
    auto driven = directory->DispatchAndWait(ticket, LocationDirectory::WaitMode::HostTransactionWait, inputs->DeadlineNs);
    auto observed = directory->InspectWork(ticket);
    if (!observed || observed.Value().DispatchPending || observed.Value().CancellationRequested) {
        static_cast<void>(directory->CancelWork(ticket));
        if (!driven) reject(driven.GetError().Code(), driven.GetError().Message());
        else reject("world.location_bind_exit_unproven", "Bind did not physically complete before cancellation.");
        return;
    }
    if (!dispatch->Finished || (!driven && dispatch->Context->Diagnostics().empty())) {
        if (!driven) reject(driven.GetError().Code(), driven.GetError().Message());
        else reject("world.location_bind_exit_unproven", "Original Bind frame did not finish.");
        return;
    }
    detail::HostBuildContextAccess::PublishInvocation(context, *dispatch->Context);
    command.AccessDirectory.reset();
    if (dispatch->Working.AccessDirectory)
        command.AccessDirectory.emplace(std::move(*dispatch->Working.AccessDirectory));
    command.Loads = std::move(dispatch->Working.Loads);
    command.ControlBindings = std::move(dispatch->Working.ControlBindings);
}

void DispatchLocationCommandBind(CAbiPersistentCommand& command, CommandBindContext& context) noexcept {
    try { LocationObjectFactoryAccess::RunCommandBind(command, context); }
    catch (...) { context.Reject("world.location_bind_allocation", "Could not prepare the owned remote Bind invocation."); }
}

Result<WorldManager::LocationSourceObservation> WorldManager::PrepareLocationSource(WorldHandle world,
    const service::ModuleSourcePreparation::ObjectRequest& request,
    const std::shared_ptr<LocationObjectConstruction>& location, abi::ResourceHostApi resources) {
    return PrepareLocationSourceImpl(world, request, location, resources, nullptr);
}

Result<std::shared_ptr<ISystemHost>> WorldManager::PrepareLocationPlan(WorldHandle world,
    const service::ModuleSourcePreparation::ObjectRequest& request,
    const std::shared_ptr<LocationObjectConstruction>& location, abi::ResourceHostApi resources) {
    std::shared_ptr<ISystemHost> host;
    auto prepared = PrepareLocationSourceImpl(world, request, location, resources, &host);
    if (!prepared) return Result<std::shared_ptr<ISystemHost>>::Failure(prepared.GetError());
    return Result<std::shared_ptr<ISystemHost>>::Success(std::move(host));
}

Result<std::shared_ptr<ISystemHost>> WorldManager::PrepareLocationCandidate(WorldHandle world,
    const service::ModuleSourcePreparation::ObjectRequest& request,
    const std::shared_ptr<LocationObjectConstruction>& location,
    std::optional<std::vector<std::uint8_t>> state, abi::ResourceHostApi resources) {
    std::shared_ptr<ISystemHost> host;
    const auto bytes = state ? state->capacity() : 0;
    if (bytes > std::numeric_limits<std::size_t>::max() - sizeof(state))
        return Result<std::shared_ptr<ISystemHost>>::Failure("world.location_restore_budget", "Candidate state storage overflow.");
    auto prepared = PrepareLocationSourceImpl(world, request, location, resources, &host,
        {true, state ? &*state : nullptr, bytes + sizeof(state)});
    if (!prepared) return Result<std::shared_ptr<ISystemHost>>::Failure(prepared.GetError());
    return Result<std::shared_ptr<ISystemHost>>::Success(std::move(host));
}

Result<std::vector<WorldManager::LocationQuiesceTarget>> WorldManager::SelectSourceTargets(
    WorldHandle world, std::shared_ptr<const service::ModuleSourcePreparation> proof) const {
    using Output = Result<std::vector<LocationQuiesceTarget>>;
    if (!proof || !proof->Descriptor().Location || !_locationObjects ||
        (world.IsValid() && (!_worlds.Get(world) || _worlds.Get(world)->State == WorldState::Destroying)) ||
        (!world.IsValid() && world != WorldHandle{}))
        return Output::Failure("world.candidate_source_input", "Source selection requires an active scope and bound Host directory.");
    std::vector<LocationQuiesceTarget> result;
    try {
        const auto& descriptor = proof->Descriptor();
        result.reserve(descriptor.Location->Objects.size());
        for (const auto& rule : descriptor.Location->Objects) {
            auto targetWorld = world;
            bool inScope = false;
            LocationObjectConstruction::Kind kind = LocationObjectConstruction::Kind::Control;
            if (rule.ObjectKind == TYE_PLAN_OBJECT_CONTROL) {
                const auto found = std::find_if(descriptor.Controls.begin(), descriptor.Controls.end(),
                    [&](const auto& value) { return value.Type == rule.ObjectType; });
                inScope = found != descriptor.Controls.end() &&
                    (found->Scope == abi::ObjectScope::World) == world.IsValid();
            } else if (rule.ObjectKind == TYE_PLAN_OBJECT_SYSTEM) {
                inScope = std::any_of(descriptor.Systems.begin(), descriptor.Systems.end(),
                    [&](const auto& value) { return value.Type == rule.ObjectType; });
                kind = LocationObjectConstruction::Kind::System;
            } else if (rule.ObjectKind == TYE_PLAN_OBJECT_LAUNCHER) {
                // The first World install can create a shared Launcher without
                // an explicit Static install. Its lifecycle still runs on its
                // declared location and its object always belongs to Static.
                targetWorld = {};
                if (world.IsValid() && _launcherState->Instances.contains({proof->Owner(), rule.ObjectType}))
                    continue;
                inScope = std::any_of(descriptor.Launchers.begin(), descriptor.Launchers.end(),
                    [&](const auto& value) { return value.Launcher == rule.ObjectType; });
                kind = LocationObjectConstruction::Kind::Launcher;
            }
            if (!inScope) continue;
            auto ready = _locationObjects->Directory->FindReadyRole(rule.RoleId);
            if (!ready) return Output::Failure(ready.GetError());
            auto request = service::ModuleSourcePreparation::PrepareObject(proof, rule.ObjectKind, rule.ObjectType);
            if (!request) return Output::Failure(request.GetError());
            auto controller = LocationObjectConstruction::Create(_locationObjects->Directory, ready.Value(),
                proof->Owner(), kind, rule.ObjectType, targetWorld,
                _locationObjects->ImplementationCode, _locationObjects->OwnerFactory);
            if (!controller) return Output::Failure(controller.GetError());
            result.push_back({targetWorld, std::move(request).Value(), std::move(controller).Value()});
        }
        return Output::Success(std::move(result));
    } catch (...) {
        return Output::Failure("world.candidate_source_allocation", "Host could not prepare the bounded Source selection.");
    }
}

Result<WorldChangeCandidate> WorldManager::PrepareSourceInstall(
    std::span<const LocationQuiesceTarget> objects, std::uint64_t waitDeadlineNs,
    abi::ResourceHostApi resources, std::shared_ptr<const ResourceConfigurationAuthority> configuration) {
    using Output = Result<WorldChangeCandidate>;
    using State = WorldChangeCandidate::State;
    if (objects.empty() || objects.size() > 64 || !_locationObjects)
        return Output::Failure("world.location_topology_request", "A bounded original Host object selection is required.");
    if (waitDeadlineNs && waitDeadlineNs <= LocationDirectory::NowNs())
        return Output::Failure("location.wait_permissions", "Remote candidate preparation needs a future bounded management deadline.");
    const auto& first = objects.front();
    if (!first.Controller || !first.Request.Preparation())
        return Output::Failure("world.location_topology_request", "Missing original proof or controller.");
    const auto owner = first.Request.Preparation()->Owner();
    for (std::size_t i = 0; i != objects.size(); ++i) {
        const auto& item = objects[i];
        if (!item.Controller || !item.Request.Selected() || item.Request.Preparation() != first.Request.Preparation() ||
            item.Controller->_state->Directory != _locationObjects->Directory ||
            item.Controller->_state->Owner != owner || item.Controller->_state->World != item.World ||
            item.Controller->_state->Type != item.Request.Selected()->Id ||
            item.Controller->_state->Kind != (item.Request.Control() ? LocationObjectConstruction::Kind::Control :
                item.Request.System() ? LocationObjectConstruction::Kind::System : LocationObjectConstruction::Kind::Launcher) ||
            item.Controller->Inspect() != LocationObjectConstruction::Phase::Empty ||
            (!waitDeadlineNs && !_locationObjects->Directory->IsCurrentOwner(item.Controller->_state->Location)))
            return Output::Failure("world.location_topology_owner", "Source installation requires fresh objects from its generation proof and original location owners.");
        for (std::size_t j = 0; j != i; ++j)
            if (objects[j].Controller == item.Controller ||
                (objects[j].World == item.World && objects[j].Request.Selected()->Kind == item.Request.Selected()->Kind &&
                 objects[j].Request.Selected()->Id == item.Request.Selected()->Id))
                return Output::Failure("world.location_topology_duplicate", "A scope has one prepared object per kind and type.");
        if ((item.World.IsValid() && (!_worlds.Get(item.World) || _worlds.Get(item.World)->State == WorldState::Destroying)) ||
            (!item.World.IsValid() && item.World != WorldHandle{}))
            return Output::Failure("world.invalid_handle", "Topology preparation requires a live original scope.");
        const auto* world = item.World.IsValid() ? _worlds.Get(item.World) : nullptr;
        const auto& bindings = world ? world->InstalledModules : _staticModuleBindings;
        const auto owns = [&](const auto& entries) {
            return std::any_of(entries.begin(), entries.end(), [&](const auto& value) {
                return value.second.Owner.Module == owner.Module;
            });
        };
        if (!item.Request.Launcher() && (bindings.contains(owner.Module) || owns(world ? world->Locals : _statics) ||
            owns(world ? world->Systems : _staticSystems)))
            return Output::Failure("world.install_candidate_invalid", "Source installation requires a generation not already installed in the target scope.");
    }
    auto metadata = RegisterGenerationPlanMetadata(owner, &first.Request.Preparation()->Descriptor(),
        first.Request.Preparation()->RootLifetime());
    if (!metadata) return Output::Failure(metadata.GetError());
    WorldChangeCandidate candidate;
    try {
        const auto& descriptor = first.Request.Preparation()->Descriptor();
        constexpr auto maximum = std::numeric_limits<std::size_t>::max();
        if (descriptor.Controls.size() > maximum - descriptor.Systems.size())
            return Output::Failure("world.candidate_storage_overflow", "Candidate object count overflow.");
        const auto perScope = descriptor.Controls.size() + descriptor.Systems.size();
        if (perScope > (maximum - descriptor.Launchers.size()) / objects.size())
            return Output::Failure("world.candidate_storage_overflow", "Candidate scope count overflow.");
        const auto count = perScope * objects.size() + descriptor.Launchers.size();
        constexpr auto perObject = sizeof(State::PreparedHostConnection) + sizeof(State::WorldBaseline) +
            sizeof(PreparedSourceObject) + sizeof(State::StagedWorld) + 128;
        if (count > (maximum - sizeof(State)) / perObject)
            return Output::Failure("world.candidate_storage_overflow", "Candidate storage estimate overflow.");
        auto budget = _locationObjects->Directory->ReserveHostStorage(sizeof(State) + count * perObject);
        if (!budget) return Output::Failure(budget.GetError());
        auto classified = budget.Value().ReclassifyValue(BudgetValueKind::Estimated, 1);
        if (!classified) return Output::Failure(classified.GetError());
        auto charged = budget.Value().Commit();
        if (!charged) return Output::Failure(charged.GetError());
        candidate._state = std::make_unique<State>(*this);
        auto& state = *candidate._state;
        state.Change = State::Kind::Install; state.PreviousOwner = owner; state.CandidateOwner = owner;
        state.GenerationMetadata = metadata.Value();
        state.PreparationDeadlineNs = waitDeadlineNs;
        state.PreparationStorage = std::make_shared<BudgetReservation>(std::move(budget).Value());
        OwnedStateSnapshot empty;
        empty.Owner = owner;
        empty.Worlds.reserve(objects.size());
        for (const auto& item : objects) {
            if (!item.World.IsValid()) {
                if (!item.Request.Launcher()) empty.HadStaticScope = true;
            }
            else if (std::none_of(empty.Worlds.begin(), empty.Worlds.end(),
                [&](const auto& scope) { return scope.Handle == item.World; }))
                empty.Worlds.push_back({item.World, {}, {}});
        }
        if (empty.Worlds.empty()) empty.HadStaticScope = true;
        auto staged = StageReplacement(state, resources, first.Request.Preparation()->Descriptor(), empty,
            first.Request.Preparation()->RootLifetime(), std::move(configuration), objects);
        if (!staged) return Output::Failure(staged.GetError());
        for (auto& scope : state.StagedWorlds) scope.Bindings.emplace(owner.Module, owner);
        if (state.AffectsStatic) state.StagedBindings.emplace(owner.Module, owner);
        return Output::Success(std::move(candidate));
    } catch (...) {
        return Output::Failure("world.location_topology_allocation", "Could not prepare the original candidate topology.");
    }
}

Result<WorldManager::LocationSourceObservation> WorldManager::PrepareLocationSourceImpl(WorldHandle world,
    const service::ModuleSourcePreparation::ObjectRequest& request,
    const std::shared_ptr<LocationObjectConstruction>& location, abi::ResourceHostApi resources,
    std::shared_ptr<ISystemHost>* executable,
    SourceRestoreInput restore, bool worldCommands, PreparedSourceObject* objectEntry,
    std::shared_ptr<void> hostPorts, const abi::LauncherBindingContext* launcherBinding,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration) {
    using Output = Result<LocationSourceObservation>;
    if (!location || !request.Preparation() || !request.Selected())
        return Output::Failure("world.location_source_request", "An original proof-bound request and controller are required.");
    const auto owner = request.Preparation()->Owner();
    const bool needsHost = (executable || request.Launcher()) &&
        request.Selected()->Source == TYE_LOCATION_SOURCE_PLACEMENT1;
    if (request.Launcher() && world != WorldHandle{})
        return Output::Failure("world.launcher_scope_mismatch", "Launcher Source requires its original Static scope.");
    std::uint64_t grantedRole = 0;
    if (needsHost || request.Selected()->Source == TYE_LOCATION_SOURCE_NONE) {
        const auto& declaration = request.Preparation()->Descriptor().Location;
        if (!declaration || (request.Selected()->Source != TYE_LOCATION_SOURCE_PLACEMENT1 &&
                             request.Selected()->Source != TYE_LOCATION_SOURCE_NONE))
            return Output::Failure("location.plan_source_required", "Location objects require their original placement declaration.");
        for (const auto& rule : declaration->Objects)
            if (rule.ObjectKind == request.Selected()->Kind && rule.ObjectType == request.Selected()->Id) grantedRole = rule.RoleId;
        if (!grantedRole || !location->_state->Directory->MatchesRole(location->_state->Location, grantedRole))
            return Output::Failure("location.plan_role_ungranted", "The declared object role must match the original Directory registration.");
    }
    if (world.IsValid()) {
        const auto* record = _worlds.Get(world);
        if (!record || record->State == WorldState::Destroying)
            return Output::Failure("world.invalid_handle", "Source preparation requires a live World.");
        const auto binding = record->InstalledModules.find(owner.Module);
        if (binding != record->InstalledModules.end() && binding->second != owner &&
            !(objectEntry && binding->second.CodeGeneration < owner.CodeGeneration))
            return Output::Failure("world.location_identity", "Source generation differs from the World pin.");
    } else {
        if (world != WorldHandle{}) return Output::Failure("world.invalid_handle", "Malformed static scope.");
        const auto binding = _staticModuleBindings.find(owner.Module);
        if (binding != _staticModuleBindings.end() && binding->second != owner &&
            !(objectEntry && binding->second.CodeGeneration < owner.CodeGeneration))
            return Output::Failure("world.location_identity", "Source generation differs from the Static pin.");
    }
    if (const auto* control = request.Control(); control && control->Scope !=
        (world.IsValid() ? abi::ObjectScope::World : abi::ObjectScope::Static))
        return Output::Failure("world.control_scope_mismatch", "Source Control scope differs from its descriptor.");
    const auto metadata = RetainGenerationPlanMetadata(owner);
    BudgetReservation restoreBudget;
    if (restore.OwnedStorageBytes) {
        auto reserved = location->_state->Directory->ReserveHostStorage(restore.OwnedStorageBytes);
        if (!reserved) return Output::Failure(reserved.GetError());
        auto committed = reserved.Value().Commit();
        if (!committed) return Output::Failure(committed.GetError());
        restoreBudget = std::move(reserved).Value();
    }
    auto registered = RegisterLocationObject(location);
    if (!registered) return Output::Failure(registered.GetError());
    auto forget = [this, location](WorldManager*) noexcept {
        // Candidate authority belongs only to this preparation scope, including
        // pre-Construct identity rejection where the controller remains Empty.
        { std::lock_guard lock(location->_state->Mutex); location->_state->CandidatePreparation = false; }
        FinishLocationObjectRegistration(location);
    };
    std::unique_ptr<WorldManager, decltype(forget)> registration(this, forget);
    if (restore.Enabled) {
        std::lock_guard lock(location->_state->Mutex);
        location->_state->CandidatePreparation = true;
    }
    auto build = [&](const auto& descriptor) -> Output {
        std::shared_ptr<DiagnosticBridge> diagnostics; std::shared_ptr<void> services;
        std::shared_ptr<HostPortObjectBridge> ports;
        constexpr bool launcher = std::is_same_v<std::decay_t<decltype(descriptor)>, LauncherDescriptorSnapshot>;
        auto made = [&]() -> Result<std::shared_ptr<void>> {
            if constexpr (launcher) {
                auto prepared = PrepareLauncherObject(descriptor, request.Preparation()->Descriptor(), owner, resources,
                    _capabilities, ControlAccessApi(), _events, request.Preparation()->RootLifetime(), location, &request);
                if (!prepared) return Result<std::shared_ptr<void>>::Failure(prepared.GetError());
                ports = std::move(prepared.Value().Ports); diagnostics = std::move(prepared.Value().Diagnostics);
                services = std::move(prepared.Value().Services);
                return Result<std::shared_ptr<void>>::Success(std::move(prepared.Value().Object));
            } else {
                if (hostPorts) ports = std::static_pointer_cast<HostPortObjectBridge>(hostPorts);
                else if (restore.Enabled || objectEntry) ports = CreateHostPortBridge(owner, world, descriptor.Type,
                    world.IsValid() ? abi::ObjectScope::World : abi::ObjectScope::Static,
                    request.Preparation()->Descriptor(), request.Preparation()->RootLifetime());
                return CreateOpaqueContextValue(descriptor, owner, resources, _capabilities, ControlAccessApi(), ports, launcherBinding,
                    world, _events, request.Preparation()->RootLifetime(), &diagnostics, &services, location, &request);
            }
        }();
        if (!made) return Output::Failure(made.GetError());
        auto object = std::move(made).Value();
        auto bind = [&]() -> Result<void> {
            if constexpr (launcher) return Result<void>::Success(); // shared production helper already bound
            else if constexpr (std::is_same_v<std::decay_t<decltype(descriptor)>, ControlDescriptorSnapshot>) {
                const abi::ControlBindContext context{.StructSize = sizeof(context), .World = world,
                    .Scope = world.IsValid() ? abi::ObjectScope::World : abi::ObjectScope::Static, .Controls = ControlAccessApi()};
                return BindControlEntry(descriptor, object.get(), context, owner, diagnostics.get(), CAbiObjectHostContextFrom(services), location);
            } else {
                const abi::SystemBindContext context{.StructSize = sizeof(context), .World = world,
                    .Scope = world.IsValid() ? abi::ObjectScope::World : abi::ObjectScope::Static, .Controls = ControlAccessApi()};
                return BindSystemEntry(descriptor, object.get(), context, owner, diagnostics.get(), CAbiObjectHostContextFrom(services), location);
            }
        };
        constexpr bool controlKind = std::is_same_v<std::decay_t<decltype(descriptor)>, ControlDescriptorSnapshot>;
        const bool deferBind = (restore.Enabled || objectEntry) && controlKind;
        if (!deferBind) {
            auto bound = bind();
            if (!bound) return Output::Failure(bound.GetError());
        }
        std::optional<PreparedSourcePlan<TyeLocationPlanViewV1>> retained;
        try {
            if (request.Selected()->Source == TYE_LOCATION_SOURCE_NONE) {
                if (deferBind) {
                    auto bound = bind();
                    if (!bound) return Output::Failure(bound.GetError());
                }
                if (restore.Enabled) {
                    auto restored = LocationObjectFactoryAccess::Restore(location, object, request, world, restore.Bytes);
                    if (!restored) return Output::Failure(restored.GetError());
                }
                if (objectEntry) {
                    if constexpr (controlKind) {
                        objectEntry->Control.emplace(ContextEntry{owner, descriptor.Type, object, descriptor,
                            diagnostics, ports, {}, services, location, {}, metadata});
                    } else if constexpr (launcher) {
                        objectEntry->Launcher.emplace(LauncherInstanceRecord{owner, descriptor, object,
                            diagnostics, ports, request.Preparation()->RootLifetime(), {}, nullptr, services, location, {}, metadata});
                    } else {
                        objectEntry->System.emplace(SystemContextEntry{owner, descriptor.Type, object, descriptor,
                            diagnostics, ports, {}, services, location, {}, metadata});
                    }
                }
                return Output::Success(LocationSourceObservation{owner, world, request.Selected()->Id,
                    0, request.Preparation()->Descriptor().PlanPolicyFingerprint,
                    0, request.Preparation()->Descriptor().Async.ManifestFingerprint,
                    request.Selected()->Kind, TYE_LOCATION_SOURCE_NONE, 0, 0});
            }
            auto observed = LocationObjectFactoryAccess::RunSource(location, request, world, object,
                AccessSessionFrom(services), needsHost, retained);
            if (observed && needsHost) {
                { std::lock_guard lock(location->_state->Mutex); location->_state->GrantedRole = grantedRole; }
                auto plan = worldCommands ?
                    MaterializeWorldLocationSourcePlan(std::move(*retained), object, owner, world,
                        request.Preparation()->RootLifetime(), resources, {}, configuration, AccessSessionFrom(services), location, ports, ControlAccessApi()) :
                    MaterializeStaticLocationSourcePlan(std::move(*retained), object, owner, world,
                        request.Preparation()->RootLifetime(), resources, {}, configuration, AccessSessionFrom(services), location, ports, ControlAccessApi());
                if (!plan) return Output::Failure(plan.GetError());
                if (deferBind) {
                    auto bound = bind();
                    if (!bound) return Output::Failure(bound.GetError());
                }
                if (restore.Enabled) {
                    auto restored = LocationObjectFactoryAccess::Restore(location, object, request, world, restore.Bytes);
                    if (!restored) return Output::Failure(restored.GetError());
                }
                auto host = std::move(plan).Value();
                if (objectEntry) {
                    if constexpr (controlKind) {
                        objectEntry->Control.emplace(ContextEntry{owner, descriptor.Type, object, descriptor,
                            diagnostics, ports, host, services, location, {}, metadata});
                    } else if constexpr (launcher) {
                        objectEntry->Launcher.emplace(LauncherInstanceRecord{owner, descriptor, object,
                            diagnostics, ports, request.Preparation()->RootLifetime(), host, host.get(), services, location, {}, metadata});
                    } else {
                        objectEntry->System.emplace(SystemContextEntry{owner, descriptor.Type, object, descriptor,
                            diagnostics, ports, host, services, location, {}, metadata});
                    }
                }
                if (executable) *executable = std::move(host);
            }
            return observed;
        } catch (...) {
            LocationObjectFactoryAccess::Retain(location);
            return Output::Failure("world.location_source_retained", "Unproven Source exit retains its original object, ticket and code.");
        }
    };
    if (const auto* control = request.Control()) return build(*control);
    if (const auto* system = request.System()) return build(*system);
    if (const auto* launcher = request.Launcher()) return build(*launcher);
    return Output::Failure("world.location_source_request", "No supported object in the original request.");
}

Result<void> WorldManager::PrepareLocationObjectShutdown() {
    if (!_locationObjects) return Result<void>::Success();
    const auto hostCall = _locationObjects->Root.lock();
    if (!hostCall) return Result<void>::Failure("world.location_host_expired", "Host root must own the entire shutdown invocation.");
    { std::lock_guard lock(_locationObjects->Mutex); _locationObjects->Closing = true; }
    // Snapshot the original bounded transaction registry, not a second retry
    // queue. One pass makes at most one Commit attempt per pending participant.
    std::array<std::shared_ptr<WorldQuiesceTransaction::State>, QuiesceRegistryCapacity> transactions;
    std::size_t count = 0;
    for (const auto& [id, state] : _quiesceTransactions)
        if (state && std::any_of(state->Targets.begin(), state->Targets.end(),
            [](const auto& target) { return bool(target->Location); }))
            transactions[count++] = state;
    for (std::size_t i = 0; i < count; ++i) {
        auto& state = transactions[i];
        const auto phase = state->Phase.load(std::memory_order_acquire);
        if (phase != WorldQuiescePhase::Prepared && phase != WorldQuiescePhase::ResidentRetiring) continue;
        if (phase == WorldQuiescePhase::Prepared &&
            state->Covers != WorldQuiesceTransaction::State::Coverage::ExactObjects) continue;
        const bool owner = std::all_of(state->Targets.begin(), state->Targets.end(), [](const auto& target) {
            return !target->Location || target->AllowRemote ||
                target->Location->_state->Directory->IsCurrentOwner(target->Location->_state->Location);
        });
        if (state->RollbackPending) {
            static_cast<void>(AdvanceQuiescenceRollback(state));
        } else if (owner) {
            WorldQuiesceTransaction transaction{state};
            static_cast<void>(CommitInstanceQuiescence(transaction));
        }
    }
    PumpLocationObjectRetirement();
    if (HasPendingLocationObjects())
        return Result<void>::Failure("world.location_cleanup_pending", "Original owner must finish pending/retained objects before Host contexts exit.");
    return Result<void>::Success();
}

void WorldManager::PumpLocationObjectRetirement() noexcept {
    PruneGenerationPlanMetadata();
    PruneCAbiObjectLifetimeCells();
    if (!_locationObjects) return;
    try {
    // Reconcile cancelled preparation on the management owner only. Remote
    // callbacks publish owned outcomes; they never mutate this registry.
    std::array<std::shared_ptr<WorldQuiesceTransaction::State>, QuiesceRegistryCapacity> rollback;
    std::size_t rollbackCount = 0;
    for (const auto& [id, state] : _quiesceTransactions)
        if (state && (state->RollbackPending || state->CapturePending || state->HasPendingQuiescence()) && rollbackCount < rollback.size())
            rollback[rollbackCount++] = state;
    for (std::size_t i = 0; i < rollbackCount; ++i) {
        auto& state = rollback[i];
        if (state->Advancing || state->RollingBack) continue;
        if (state->CapturePending) {
            const auto* target = state->ActiveCapture;
            if (!target || !target->Location) continue;
            const auto observed = target->Location->_state->Directory->InspectWork(target->CaptureTicket);
            if (!observed || observed.Value().DispatchPending) continue;
            state->ActiveCapture = nullptr;
            state->CapturePending = false;
            state->Capturing.store(false, std::memory_order_release);
            if (state->AbortRequested) {
                WorldQuiesceTransaction transaction{state};
                static_cast<void>(AbortInstanceQuiescence(transaction));
                continue;
            }
        }
        if (state->RollbackPending) static_cast<void>(AdvanceQuiescenceRollback(state));
        else if (state->HasPendingQuiescence()) {
            WorldQuiesceTransaction transaction{state};
            static_cast<void>(AdvanceQuiescenceCommit(transaction, false));
        }
    }
    std::array<std::shared_ptr<LocationObjectConstruction>, 64> snapshot;
    { std::lock_guard lock(_locationObjects->Mutex);
      for (std::size_t i = 0; i != snapshot.size(); ++i)
          if (!_locationObjects->Entries[i].InFactory) snapshot[i] = _locationObjects->Entries[i].Value; }
    // Only physically unreferenced objects are eligible. A normal retirement
    // pass neither closes admission nor commits another candidate's Quiesce.
    // Exact accepted tickets still enforce FIFO; later passes may be needed.
    for (const auto& entry : snapshot) if (entry) {
        auto& state = *entry->_state;
        if (state.Directory->IsCurrentOwner(state.Location)) {
            if (entry->Inspect() == LocationObjectConstruction::Phase::PendingDestroy)
                static_cast<void>(entry->DriveRetirementCurrent());
        } else static_cast<void>(state.Directory->Wake(state.Location));
    }
    snapshot = {}; ForgetTerminalLocationObjects();
    } catch (...) {
        // Keep the original registry/custody as evidence of pending cleanup;
        // retirement cannot turn a failed pump into successful physical exit.
    }
}
} // namespace tye
