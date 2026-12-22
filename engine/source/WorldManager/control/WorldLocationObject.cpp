#include "WorldLocationObjectPrivate.hpp"
#include "WorldHostPortPrivate.hpp"
#include "WorldObjectHostPrivate.hpp"
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <limits>
#include <new>

namespace tye {
world_test::LocationStorageAccess::Observation
world_test::LocationStorageAccess::Capture(const LocationObjectConstruction& value) noexcept {
    const auto& state = *value._state;
    return {state.Storage, state.ObjectBudget.Id()};
}
world_test::LocationStorageAccess::Observation
world_test::LocationStorageAccess::CaptureController(const LocationObjectConstruction& value) noexcept {
    return {value._state.get(), value._state->Budget.Id()};
}
world_test::LocationStorageAccess::Observation
world_test::LocationStorageAccess::CaptureIndex(const WorldManager& manager) noexcept {
    const auto* index = manager._locationObjects.get();
    return {index, index ? index->Budget.Id() : 0};
}
void WorldManager::LocationObjectsDeleter::operator()(LocationObjects* value) const noexcept {
    if (!value) return;
    auto directory = value->Directory;
    auto code = std::move(value->ImplementationCode);
    auto storage = std::move(value->Budget);
    delete value;
}

LocationObjectConstruction::LocationObjectConstruction(std::unique_ptr<State> state)
    : _state(std::move(state)) {}

LocationObjectConstruction::~LocationObjectConstruction() = default;

LocationObjectConstruction::Phase LocationObjectConstruction::Inspect() const {
    std::lock_guard lock(_state->Mutex);
    return _state->Current;
}

Result<std::shared_ptr<LocationObjectConstruction>> LocationObjectConstruction::Create(
    std::shared_ptr<LocationDirectory> directory, TyeAbiOpaqueHandle location,
    ModuleGenerationOwner owner, Kind kind, TypeId type, WorldHandle world,
    std::shared_ptr<const void> implementationCode, const HostCodeOwnerFactory* factory) {
    using Output = Result<std::shared_ptr<LocationObjectConstruction>>;
    if ((kind != Kind::Control && kind != Kind::System && kind != Kind::Launcher) ||
        (kind == Kind::Launcher && world != WorldHandle{}) || !directory || !directory->Inspect(location) || !owner.Module.IsValid() || !owner.CodeGeneration || !type ||
        static_cast<bool>(implementationCode) != (factory != nullptr) ||
        (factory && (!factory->Create || !factory->StorageBytes)))
        return Output::Failure("world.location_input", "Trusted location and full object identity required.");
    auto budget = directory->ReserveHostStorage(sizeof(State) + sizeof(LocationObjectConstruction));
    if (!budget) return Output::Failure(budget.GetError());
    try {
        auto state = std::make_unique<State>(); state->Directory = directory; state->Location = location;
        state->Owner = owner; state->Kind = kind; state->Type = type; state->World = world;
        state->ImplementationCode = implementationCode; state->Factory = factory;
        auto committed = budget.Value().Commit();
        if (!committed) return Output::Failure(committed.GetError());
        auto result = std::shared_ptr<LocationObjectConstruction>(new LocationObjectConstruction(std::move(state)),
            [](LocationObjectConstruction* value) noexcept {
                // The original charge covers both State and this controller.
                // Keep its Directory/code dependencies and token through delete.
                auto directory = value->_state->Directory;
                auto code = std::move(value->_state->ImplementationCode);
                auto storage = std::move(value->_state->Budget);
                delete value;
            });
        // Preparation failures before a complete shared owner leave the token
        // on the caller's stack, beyond State/controller deallocation.
        result->_state->Budget = std::move(budget).Value();
        if (factory) {
            auto outer = directory->ReserveHostStorage(factory->StorageBytes);
            if (!outer) return Output::Failure(outer.GetError());
            auto done = outer.Value().Commit();
            if (!done) return Output::Failure(done.GetError());
            auto joint = factory->Create(result, std::move(implementationCode), std::move(outer).Value());
            if (!joint) return Output::Failure("world.location_owner", "Resident object owner unavailable.");
            result = std::shared_ptr<LocationObjectConstruction>(std::move(joint), result.get());
        }
        result->_owner = result; return Output::Success(std::move(result));
    } catch (...) { return Output::Failure("world.location_allocation", "Object controller preparation failed."); }
}

Result<std::shared_ptr<const HostCommandPlacementGrant>> LocationObjectConstruction::GrantCommand(
    ExecutionNodeId node, const std::shared_ptr<void>& object, std::uint64_t role) {
    using Output = Result<std::shared_ptr<const HostCommandPlacementGrant>>;
    auto& s = *_state;
    { std::lock_guard lock(s.Mutex);
      if (!node.IsValid() || !object || object.get() != s.Storage || !s.Registered ||
          s.Current != Phase::Constructed || s.QuiesceToken.Id || s.QuiesceRetired || !role || role != s.GrantedRole)
          return Output::Failure("location.command_object_ungranted", "Command requires the actual admitted location object."); }
    if (!s.Directory->MatchesRole(s.Location, role) || (!s.Directory->IsCurrentOwner(s.Location) &&
        (!s.PreparationInputs || !s.PreparationInputs->DeadlineNs)))
        return Output::Failure("location.command_role_mismatch", "The original registered role must issue the plan.");
    auto budget = s.Directory->ReserveHostStorage(sizeof(HostCommandPlacementGrant) + 64);
    if (!budget) return Output::Failure(budget.GetError());
    auto lease = s.Directory->Acquire(s.Location, LocationDirectory::LeaseKind::Plan);
    if (!lease) return Output::Failure(lease.GetError());
    auto grant = std::shared_ptr<HostCommandPlacementGrant>(new HostCommandPlacementGrant);
    auto committed = budget.Value().Commit();
    if (!committed) return Output::Failure(committed.GetError());
    grant->_code = s.Code; grant->_directory = s.Directory; grant->_budget = std::move(budget).Value();
    grant->_lease = std::move(lease).Value(); grant->_controller = _owner.lock(); grant->_object = object;
    grant->_node = node; grant->_owner = s.Owner; grant->_scope = s.World.IsValid() ?
        AsyncScopeIdentity::World(s.World) : MakeStaticAsyncScopeIdentity(s.Owner);
    grant->_location = s.Location; grant->_role = role;
    grant->_begin = [](void* p, const std::shared_ptr<void>& o, ModuleGenerationOwner owner, AsyncScopeIdentity scope, std::uint64_t r) {
        return static_cast<LocationObjectConstruction*>(p)->BeginCommand(o, owner, scope, r);
    };
    grant->_prepare = [](void* p, const std::shared_ptr<void>& o, ModuleGenerationOwner owner, AsyncScopeIdentity scope, std::uint64_t r) {
        return static_cast<LocationObjectConstruction*>(p)->PrepareCommand(o, owner, scope, r);
    };
    grant->_enter = [](void* p, const auto& ticket) {
        return static_cast<LocationObjectConstruction*>(p)->EnterCommand(ticket);
    };
    grant->_release = [](void* p, const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept {
        static_cast<LocationObjectConstruction*>(p)->ReleaseCommand(ticket);
    };
    grant->_finish = [](void* p, const auto& ticket, bool success) {
        return static_cast<LocationObjectConstruction*>(p)->FinishCommand(ticket, success);
    };
    if (s.Factory) {
        auto outer = s.Directory->ReserveHostStorage(s.Factory->StorageBytes);
        if (!outer) return Output::Failure(outer.GetError());
        auto committedOuter = outer.Value().Commit();
        if (!committedOuter) return Output::Failure(committedOuter.GetError());
        auto joint = s.Factory->Create(grant, s.ImplementationCode, std::move(outer).Value());
        if (!joint) return Output::Failure("location.command_owner_unavailable", "Resident Host grant owner unavailable.");
        auto* address = grant.get();
        return Output::Success(std::shared_ptr<const HostCommandPlacementGrant>(std::move(joint), address));
    }
    return Output::Success(std::move(grant));
}
Result<std::shared_ptr<LocationDirectory::WorkTicket>> LocationObjectConstruction::BeginCommand(
    const std::shared_ptr<void>& object, ModuleGenerationOwner owner, AsyncScopeIdentity scope, std::uint64_t role) {
    using Output = Result<std::shared_ptr<LocationDirectory::WorkTicket>>;
    auto& s = *_state;
    if (!s.Directory->IsCurrentOwner(s.Location)) return Output::Failure("location.command_owner_unavailable", "Original owner required.");
    auto prepared = PrepareCommand(object, owner, scope, role);
    if (!prepared) return prepared;
    const auto& ticket = prepared.Value();
    const auto accepted = s.Directory->AcceptWork(ticket);
    auto claimed = accepted ? s.Directory->ClaimWorkCurrent(s.Location, ticket) :
        Output::Failure(accepted.GetError());
    auto entered = claimed ? EnterCommand(ticket) :
        Result<void>::Failure(claimed.GetError());
    if (!entered) {
        static_cast<void>(s.Directory->CancelWork(ticket));
        if (claimed) static_cast<void>(s.Directory->FinishWorkCurrent(ticket, false));
        ReleaseCommand(ticket);
        return Output::Failure(entered.GetError());
    }
    return prepared;
}
Result<std::shared_ptr<LocationDirectory::WorkTicket>> LocationObjectConstruction::PrepareCommand(
    const std::shared_ptr<void>& object, ModuleGenerationOwner owner, AsyncScopeIdentity scope, std::uint64_t role) {
    using Output = Result<std::shared_ptr<LocationDirectory::WorkTicket>>;
    auto& s = *_state;
    { std::lock_guard lock(s.Mutex);
      const auto originalScope = s.World.IsValid() ? AsyncScopeIdentity::World(s.World) : MakeStaticAsyncScopeIdentity(s.Owner);
      if ((s.Current != Phase::Constructed && s.Current != Phase::CommandCallback) || s.QuiesceToken.Id || s.QuiesceRetired || !s.Registered || s.Storage != object.get() || s.Owner != owner ||
          originalScope != scope || !role || s.GrantedRole != role)
          return Output::Failure("location.command_object_busy", "The original non-busy object and complete authority are required.");
    }
    auto prepare = [&]() -> Output {
        auto invocation = s.Directory->Acquire(s.Location, LocationDirectory::LeaseKind::Invocation);
        if (!invocation) return Output::Failure(invocation.GetError());
        auto ticket = s.Directory->PrepareWork(s.Object, LocationDirectory::WorkKind::Business, s.Code,
            object, std::move(invocation).Value());
        if (!ticket) return ticket;
        auto capacity = s.Directory->ReserveWorkCapacity(ticket.Value());
        if (!capacity) return Output::Failure(capacity.GetError());
        {
            std::lock_guard lock(s.Mutex);
            // Reservation is now visible to Quiesce's admission check. If the
            // transaction won before it, refuse without publishing this ticket.
            if (s.QuiesceToken.Id || s.QuiesceRetired ||
                (s.Current != Phase::Constructed && s.Current != Phase::CommandCallback))
                return Output::Failure("location.command_object_busy", "Quiesce won command admission.");
        }
        return ticket;
    };
    try { return prepare();
    } catch (...) {
        return Output::Failure("location.command_admission_failed", "Admission failed before the module callback."); }
}
Result<void> LocationObjectConstruction::EnterCommand(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) {
    auto& s = *_state;
    if (!s.Directory->IsCurrentOwner(s.Location))
        return Result<void>::Failure("location.command_owner_unavailable", "Original owner required.");
    auto observed = s.Directory->InspectWork(ticket);
    if (!observed || observed.Value().Phase != LocationDirectory::WorkState::Running ||
        !s.Directory->MatchesWorkObject(ticket, s.Object))
        return Result<void>::Failure("location.command_ticket_mismatch", "Owner must claim the original invocation ticket.");
    std::lock_guard lock(s.Mutex);
    if (s.Current != Phase::Constructed || s.Command || s.QuiesceToken.Id || s.QuiesceRetired)
        return Result<void>::Failure("location.command_object_busy", "Queued original invocation required.");
    s.Command = ticket; s.Current = Phase::CommandCallback;
    return Result<void>::Success();
}
void LocationObjectConstruction::ReleaseCommand(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept {
    auto& s = *_state;
    auto observed = s.Directory->InspectWork(ticket);
    if (!observed || (observed.Value().Phase != LocationDirectory::WorkState::Completed &&
        observed.Value().Phase != LocationDirectory::WorkState::Cancelled &&
        observed.Value().Phase != LocationDirectory::WorkState::Failed)) return;
    std::shared_ptr<LocationDirectory::WorkTicket> retired;
    { std::lock_guard lock(s.Mutex);
      if (s.Command != ticket) return;
      retired = std::move(s.Command);
      if (s.Current == Phase::CommandCallback) s.Current = Phase::Constructed; }
}
Result<void> WorldManager::BindLocationObjectHost(std::shared_ptr<LocationDirectory> directory,
    std::weak_ptr<void> root, bool (*custody)(const std::shared_ptr<void>&, WorldManager*, LocationDirectory*) noexcept,
    std::size_t capacity, std::shared_ptr<const void> implementationCode,
    const HostCodeOwnerFactory* ownerFactory) {
    if (_locationObjects || !directory || root.expired() || !custody || !capacity || capacity > 64 ||
        static_cast<bool>(implementationCode) != (ownerFactory != nullptr))
        return Result<void>::Failure("world.location_host_binding", "One live Host root and exact Directory binding required.");
    auto budget = directory->ReserveHostStorage(sizeof(LocationObjects));
    if (!budget) return Result<void>::Failure(budget.GetError());
    try {
        auto prepared = std::unique_ptr<LocationObjects, LocationObjectsDeleter>(new LocationObjects);
        prepared->Directory = std::move(directory); prepared->Root = std::move(root); prepared->EnsureCustody = custody;
        prepared->ImplementationCode = std::move(implementationCode);
        prepared->OwnerFactory = ownerFactory;
        prepared->Capacity = capacity;
        auto committed = budget.Value().Commit(); if (!committed) return committed;
        prepared->Budget = std::move(budget).Value(); _locationObjects = std::move(prepared);
        return Result<void>::Success();
    } catch (...) { return Result<void>::Failure("world.location_host_allocation", "Bounded pending index allocation failed."); }
}

Result<void> WorldManager::RegisterLocationObject(const std::shared_ptr<LocationObjectConstruction>& object) {
    if (!object) return Result<void>::Success();
    if (!_locationObjects || object->_state->Directory != _locationObjects->Directory)
        return Result<void>::Failure("world.location_host_required", "Object requires this World's bound Host exit responsibility.");
    if (!object->_state->Directory->IsCurrentOwner(object->_state->Location) &&
        (!object->_state->PreparationInputs || !object->_state->PreparationInputs->DeadlineNs))
        return Result<void>::Failure("world.location_owner", "Construct registration requires the original owner.");
    auto root = _locationObjects->Root.lock();
    if (!root || !_locationObjects->EnsureCustody(root, this, _locationObjects->Directory.get()))
        return Result<void>::Failure("world.location_host_custody", "External Host root custody must precede Construct.");
    std::lock_guard lock(_locationObjects->Mutex);
    if (_locationObjects->Closing)
        return Result<void>::Failure("world.location_host_closing", "Location object admission is closed.");
    std::lock_guard objectLock(object->_state->Mutex);
    if (object->_state->Registered || object->_state->Current != LocationObjectConstruction::Phase::Empty)
        return Result<void>::Failure("world.location_registration", "Controller already consumed by an object owner.");
    for (std::size_t i = 0; i != _locationObjects->Capacity; ++i) {
        auto& entry = _locationObjects->Entries[i]; if (entry.Value) continue;
        entry.Value = object; entry.InFactory = true; object->_state->Registered = true;
        return Result<void>::Success();
    }
    return Result<void>::Failure("world.location_pending_capacity", "Bounded Host pending index exhausted before Construct.");
}

void WorldManager::ForgetTerminalLocationObjects() {
    if (!_locationObjects) return;
    std::array<std::shared_ptr<LocationObjectConstruction>, 64> retired;
    { std::lock_guard lock(_locationObjects->Mutex);
      for (std::size_t i = 0; i != retired.size(); ++i) {
        auto& slot = _locationObjects->Entries[i];
        auto& entry = slot.Value; if (!entry || slot.InFactory) continue;
        const auto phase = entry->Inspect();
        if (phase == LocationObjectConstruction::Phase::Rejected || phase == LocationObjectConstruction::Phase::Destroyed ||
            phase == LocationObjectConstruction::Phase::Empty) {
            { std::lock_guard objectLock(entry->_state->Mutex); entry->_state->Registered = false; }
            retired[i] = std::move(entry);
        }
      }
    }
}
void WorldManager::FinishLocationObjectRegistration(const std::shared_ptr<LocationObjectConstruction>& object) {
    if (!object || !_locationObjects) return;
    { std::lock_guard lock(_locationObjects->Mutex);
      for (auto& slot : _locationObjects->Entries) if (slot.Value == object) { slot.InFactory = false; break; } }
    ForgetTerminalLocationObjects();
}
bool WorldManager::HasPendingLocationObjects() const {
    if (!_locationObjects) return false;
    std::lock_guard lock(_locationObjects->Mutex);
    for (const auto& entry : _locationObjects->Entries) if (entry.Value) return true;
    return false;
}

Result<void> LocationObjectFactoryAccess::DispatchPreparation(LocationDirectory& directory, TyeAbiOpaqueHandle location,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, std::uint64_t waitDeadlineNs) try {
        auto driven = [&]() -> Result<void> {
            if (!directory.IsCurrentOwner(location)) {
                if (!waitDeadlineNs)
                    return Result<void>::Failure("world.location_owner", "Remote preparation requires an explicit lock-free management wait.");
                return directory.DispatchAndWait(ticket, LocationDirectory::WaitMode::HostTransactionWait, waitDeadlineNs);
            }
            auto accepted = directory.AcceptWork(ticket);
            if (!accepted) return Result<void>::Failure(accepted.GetError());
            return directory.DispatchWorkCurrent(ticket);
        }();
        if (!driven) {
            const auto observed = directory.InspectWork(ticket);
            // A physically returned author failure has an owned result. Let
            // the typed caller consume it just like the inline owner path.
            if (observed && !observed.Value().DispatchPending &&
                observed.Value().Phase == LocationDirectory::WorkState::Failed) return Result<void>::Success();
            static_cast<void>(directory.CancelWork(ticket));
        }
        return driven;
    } catch (...) {
        // Attach already transferred payload ownership to this exact ticket.
        // Keep cleanup across any fallible internal operation. Fixed Error
        // construction itself does not allocate. Prepared work has no future
        // owner frame; accepted/running work must keep its real tail.
        try { static_cast<void>(directory.CancelWork(ticket)); } catch (...) {}
        throw;
    }

Result<void> LocationObjectFactoryAccess::AttachPreparation(LocationObjectConstruction::State& s,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket,
        std::shared_ptr<LocationDirectory::HostDispatch> dispatch, BudgetReservation budget) {
        if (!s.PreparationInputs)
            return s.Directory->AttachDispatch(ticket, std::move(dispatch), std::move(budget));
        const auto& inputs = *s.PreparationInputs;
        auto attached = s.Directory->AttachDispatch(ticket, std::move(dispatch), std::move(budget),
            {inputs.Transaction, std::span(inputs.Objects.data(), inputs.Count), s.PreparationBefore ?
                std::span(&s.PreparationBefore, 1) : std::span<const std::shared_ptr<LocationDirectory::WorkTicket>>{}});
        if (attached) s.PreparationBefore = ticket;
        return attached;
    }

struct LocationObjectFactoryAccess::DestroyDispatch final : LocationDirectory::HostDispatch {
        std::weak_ptr<LocationObjectConstruction> Object;
        explicit DestroyDispatch(const std::shared_ptr<LocationObjectConstruction>& object) : Object(object) {}
        bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
            const auto object = Object.lock();
            if (!object) return false;
            try { return static_cast<bool>(object->DriveRetirementCurrent(ticket)); }
            catch (...) { Retain(object); return false; }
        }
        void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept override {}
    };

void LocationObjectFactoryAccess::RememberValue(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<void>& object, const service::ModuleSourcePreparation::ObjectRequest* request) {
        std::lock_guard lock(value->_state->Mutex);
        value->_state->ActualValue = object;
        if (request) value->_state->SourceProof = request->Preparation();
    }

Result<std::uint64_t> LocationObjectFactoryAccess::BeginQuiesceCall(const std::shared_ptr<LocationObjectConstruction>& value,
        void* object, abi::QuiesceTransactionHandle token, const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) {
        using Output = Result<std::uint64_t>;
        auto& s = *value->_state;
        if (!s.Directory->IsCurrentOwner(s.Location))
            return Output::Failure("world.location_owner", "The original Quiesce owner must claim its callback.");
        {
            std::lock_guard lock(s.Mutex);
            if (s.Current != LocationObjectConstruction::Phase::Constructed || !s.Registered ||
                s.QuiesceRetired || s.Storage != object || s.QuiesceToken != token)
                return Output::Failure("world.location_quiesce_identity", "The exact live transaction target is required.");
        }
        auto observed = s.Directory->InspectWork(ticket);
        if (!observed) return Output::Failure(observed.GetError());
        std::uint64_t sequence = observed.Value().Sequence;
        if (observed.Value().Phase != LocationDirectory::WorkState::Running || !s.Directory->MatchesWorkObject(ticket, s.Object))
            return Output::Failure("world.location_quiesce_ticket", "Quiesce requires the claimed original object ticket.");
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::QuiesceCallback; }
        return Output::Success(sequence);
    }

Result<void> LocationObjectFactoryAccess::FinishQuiesceCall(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, std::uint64_t sequence,
        bool success, bool retryCommit) {
        auto& s = *value->_state;
        auto finished = !success && retryCommit ? s.Directory->YieldCleanupWorkCurrent(ticket, sequence) :
            s.Directory->FinishWorkCurrent(ticket, success, sequence);
        if (!finished) { Retain(value); return finished; }
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Constructed; }
        auto observed = s.Directory->InspectWork(ticket);
        if (!observed) return Result<void>::Failure(observed.GetError());
        if (observed.Value().CancellationRequested)
            return Result<void>::Failure("world.location_quiesce_cancelled", "The callback physically returned after cancellation.");
        return Result<void>::Success();
    }

void LocationObjectFactoryAccess::CommitQuiescence(const std::shared_ptr<LocationObjectConstruction>& value) noexcept {
        std::lock_guard lock(value->_state->Mutex); value->_state->QuiesceRetired = true;
    }

Result<std::shared_ptr<LocationObjectFactoryAccess::QuiesceDispatch>> LocationObjectFactoryAccess::PrepareQuiesceDispatch(
        const std::shared_ptr<LocationObjectConstruction>& object, const std::shared_ptr<void>& value,
        const TyeObjectLifecycleV2& lifecycle, abi::ObjectQuiesceContext context, QuiesceCall call,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket,
        const LocationDirectory::DispatchDependencies& dependencies, BudgetAdmissionCategory category) {
        using Output = Result<std::shared_ptr<QuiesceDispatch>>;
        auto& s = *object->_state;
        auto budget = s.Directory->ReserveHostStorage(sizeof(QuiesceDispatch) + 64, category);
        if (!budget) return Output::Failure(budget.GetError());
        auto dispatch = std::make_shared<QuiesceDispatch>();
        dispatch->Object = object; dispatch->Value = value; dispatch->Lifecycle = lifecycle;
        dispatch->Context = context; dispatch->Call = call;
        auto attached = s.Directory->AttachDispatch(ticket, dispatch, std::move(budget).Value(), dependencies);
        if (!attached) return Output::Failure(attached.GetError());
        return Output::Success(std::move(dispatch));
    }

Result<void> LocationObjectFactoryAccess::DispatchQuiesceCurrent(const std::shared_ptr<LocationObjectConstruction>& object,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool allowRemote,
        std::uint64_t waitDeadlineNs, bool* pending, bool allowAdmission) {
        if (pending) *pending = false;
        auto& s = *object->_state;
        auto observed = s.Directory->InspectWork(ticket);
        if (!observed) return Result<void>::Failure(observed.GetError());
        if (!observed.Value().DispatchPending && observed.Value().Phase != LocationDirectory::WorkState::Prepared)
            return Result<void>::Success(); // Consume the original physical result, never re-enter it.
        const bool current = s.Directory->IsCurrentOwner(s.Location);
        if (!current && !allowRemote)
            return Result<void>::Failure("world.location_owner", "This entry has no lock-free remote dispatch authority.");
        if (observed.Value().Phase == LocationDirectory::WorkState::Prepared) {
            if (!allowAdmission) {
                if (!observed.Value().DispatchPending) return Result<void>::Success();
                if (pending) *pending = true;
                return Result<void>::Failure("world.location_quiesce_pending", "Previous attempt physical tail remains pending.");
            }
            if (waitDeadlineNs && !current)
                return s.Directory->DispatchAndWait(ticket, LocationDirectory::WaitMode::HostTransactionWait, waitDeadlineNs);
            auto admitted = s.Directory->AcceptWork(ticket);
            if (!admitted) return Result<void>::Failure(admitted.GetError());
        }
        if (current) {
            auto driven = s.Directory->DispatchWorkCurrent(ticket);
            if (!driven && pending) {
                const auto status = s.Directory->InspectWork(ticket);
                *pending = status && status.Value().Sequence && status.Value().DispatchPending;
            }
            return driven;
        }
        if (pending) *pending = true;
        return Result<void>::Failure("world.location_quiesce_pending", "Original owner callback or physical tail remains pending.");
    }

void LocationObjectFactoryAccess::EndQuiescence(const std::shared_ptr<LocationObjectConstruction>& value,
        abi::QuiesceTransactionHandle token) noexcept {
        std::lock_guard lock(value->_state->Mutex);
        if (value->_state->QuiesceToken == token) value->_state->QuiesceToken = {};
    }

void LocationObjectFactoryAccess::DiscardQuiesceTicket(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept {
        if (ticket) try { static_cast<void>(value->_state->Directory->CancelWork(ticket)); } catch (...) {}
    }

void LocationObjectFactoryAccess::Abandon(const std::shared_ptr<LocationObjectConstruction>& value, bool constructReturned) noexcept {
        if (!value) return;
        auto& s = *value->_state;
        try {
            std::shared_ptr<LocationDirectory::WorkTicket> construct;
            bool attached = false;
            { std::lock_guard lock(s.Mutex);
              if (s.Current == LocationObjectConstruction::Phase::Retained ||
                  s.Current == LocationObjectConstruction::Phase::Rejected ||
                  s.Current == LocationObjectConstruction::Phase::Constructed ||
                  s.Current == LocationObjectConstruction::Phase::PendingDestroy ||
                  s.Current == LocationObjectConstruction::Phase::Destroying ||
                  s.Current == LocationObjectConstruction::Phase::Destroyed) return;
              construct = s.Construct; attached = s.ConstructAttached; }
            if (attached && !constructReturned) {
                if (construct) static_cast<void>(s.Directory->CancelWork(construct));
                return; // Only this original dispatch may reconcile its result.
            }
            // ConstructDispatch::Complete owns failed/uninvoked cleanup once
            // an attached invocation exists. An outer bounded waiter must not
            // clear its storage while that original callback can still return.
            { std::lock_guard lock(s.Mutex);
              if (s.Current != LocationObjectConstruction::Phase::Empty &&
                  s.Current != LocationObjectConstruction::Phase::Preparing &&
                  s.Current != LocationObjectConstruction::Phase::Constructing) return;
              if (s.ConstructAttached && !constructReturned) return;
              s.Current = LocationObjectConstruction::Phase::Rejected;
              s.Construct.reset(); }
            if (s.Bind) static_cast<void>(s.Directory->CancelWork(s.Bind));
            if (s.Source) static_cast<void>(s.Directory->CancelWork(s.Source));
            if (s.Restore) static_cast<void>(s.Directory->CancelWork(s.Restore));
            if (s.Destroy) static_cast<void>(s.Directory->CancelWork(s.Destroy));
            s.Bind.reset(); s.Source.reset(); s.Restore.reset(); s.Destroy.reset(); s.Object.reset();
            s.Host.reset(); s.Diagnostics.reset(); s.Ports.reset();
            // Once the value owner has adopted storage, its original deleter
            // must free that allocation before refunding this same token.
            if (!s.Storage) { static_cast<void>(s.ObjectBudget.Release()); s.Code.reset(); }
            static_cast<void>(s.ValueOwnerBudget.Release());
        } catch (...) { /* caller still retains the controller and its original pins */ }
    }

Result<void> LocationObjectFactoryAccess::Prepare(const std::shared_ptr<LocationObjectConstruction>& value,
        ModuleGenerationOwner owner, LocationObjectConstruction::Kind kind, TypeId type, WorldHandle world,
        const TyeObjectLifecycleV2& lifecycle, std::size_t bytes, std::size_t alignment,
        std::shared_ptr<const void> code, bool sourceWork) {
        auto& s = *value->_state;
        {
            std::lock_guard lock(s.Mutex);
            if (s.Current != LocationObjectConstruction::Phase::Empty || s.Kind != kind || s.Owner != owner || s.Type != type ||
                s.World != world || !code || (!s.Directory->IsCurrentOwner(s.Location) &&
                    (!s.PreparationInputs || !s.PreparationInputs->DeadlineNs)))
                return Result<void>::Failure("world.location_identity", "Original object generation/scope/owner required.");
            s.Current = LocationObjectConstruction::Phase::Preparing;
        }
        auto prepare = [&]() -> Result<void> {
            auto budget = s.Directory->ReserveHostStorage(bytes);
            if (!budget) return Result<void>::Failure(budget.GetError());
            auto committed = budget.Value().Commit();
            if (!committed) return committed;
            s.ObjectBudget = std::move(budget).Value();
            if (s.Factory) {
                auto outer = s.Directory->ReserveHostStorage(s.Factory->StorageBytes);
                if (!outer) return Result<void>::Failure(outer.GetError());
                auto done = outer.Value().Commit(); if (!done) return done;
                s.ValueOwnerBudget = std::move(outer).Value();
            }
            if (!s.Object) {
                auto lease = s.Directory->Acquire(s.Location, LocationDirectory::LeaseKind::Object);
                if (!lease) return Result<void>::Failure(lease.GetError());
                s.Object = std::move(lease).Value();
            }
            s.Code = code; s.Lifecycle = lifecycle; s.Alignment = alignment;
            for (auto* target : {&s.Destroy, &s.Construct, &s.Bind, &s.Source, &s.Restore}) {
                if (target == &s.Source && !sourceWork) continue;
                if (target == &s.Restore && !s.CandidatePreparation) continue;
                auto ticket = s.Directory->PrepareWork(s.Object, target == &s.Destroy ?
                    LocationDirectory::WorkKind::Cleanup : LocationDirectory::WorkKind::Business, code);
                if (!ticket) return Result<void>::Failure(ticket.GetError());
                *target = std::move(ticket).Value();
                auto slot = s.Directory->ReserveWorkCapacity(*target); if (!slot) return slot;
            }
            // Allocate before Construct: the last-value deleter only accepts
            // this exact cleanup ticket and never allocates or calls a module.
            auto dispatchBudget = s.Directory->ReserveHostStorage(sizeof(DestroyDispatch) + 64);
            if (!dispatchBudget) return Result<void>::Failure(dispatchBudget.GetError());
            auto dispatch = std::make_shared<DestroyDispatch>(value);
            auto attached = s.Directory->AttachDispatch(s.Destroy, std::move(dispatch), std::move(dispatchBudget).Value());
            if (!attached) return attached;
            return Result<void>::Success();
        };
        try { auto r = prepare(); if (!r) Abandon(value); return r; }
        catch (...) { Abandon(value); return Result<void>::Failure("world.location_prepare", "Object preparation failed before Construct."); }
    }

Result<void> LocationObjectFactoryAccess::Begin(const std::shared_ptr<LocationObjectConstruction>& value, void* storage,
        std::shared_ptr<DiagnosticBridge> diagnostics, std::shared_ptr<CAbiObjectHostServices> host,
        std::shared_ptr<HostPortObjectBridge> ports, const std::shared_ptr<LocationDirectory::WorkTicket>& claimed) {
        auto& s = *value->_state;
        const auto observed = s.Directory->InspectWork(claimed);
        if (claimed != s.Construct || !observed || observed.Value().Phase != LocationDirectory::WorkState::Running ||
            !s.Directory->IsCurrentOwner(s.Location))
            return Result<void>::Failure("world.location_construct_ticket", "Construct requires its exact claimed ticket on the original owner.");
        s.Storage = storage; s.Diagnostics = std::move(diagnostics); s.Host = std::move(host); s.Ports = std::move(ports);
        std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Constructing;
        return Result<void>::Success();
    }

std::shared_ptr<void> LocationObjectFactoryAccess::WrapValue(const std::shared_ptr<LocationObjectConstruction>& value,
        void* address) {
        auto& s = *value->_state;
        // The exclusive preparation caller adopts the raw allocation before
        // shared_ptr control-block preparation (which can invoke its deleter).
        s.Storage = address;
        auto storage = std::shared_ptr<void>(address,
            [value, code = s.Code, alignment = s.Alignment](void* pointer) mutable noexcept {
                const auto phase = value->Inspect();
                if (phase == LocationObjectConstruction::Phase::Constructed) {
                    LastOwner(value, pointer);
                } else if (phase != LocationObjectConstruction::Phase::Retained) {
                    BudgetReservation budget;
                    {
                        std::lock_guard lock(value->_state->Mutex);
                        budget = std::move(value->_state->ObjectBudget);
                        value->_state->Storage = nullptr;
                    }
                    ::operator delete(pointer, std::align_val_t(alignment));
                    // budget refunds here, after real deallocation.
                    value->_state->Code.reset();
                }
                code.reset();
            });
        if (!s.Factory) return storage; // statically resident Host only
        auto joint = s.Factory->Create(std::move(storage), s.ImplementationCode, std::move(s.ValueOwnerBudget));
        if (!joint) throw std::bad_alloc();
        return std::shared_ptr<void>(std::move(joint), address);
    }

void LocationObjectFactoryAccess::Retain(const std::shared_ptr<LocationObjectConstruction>& value) {
        auto& s = *value->_state;
        std::lock_guard lock(s.Mutex);
        s.Pending = value->_owner.lock();
        s.Current = LocationObjectConstruction::Phase::Retained;
    }

Result<void> LocationObjectFactoryAccess::Complete(const std::shared_ptr<LocationObjectConstruction>& value, bool constructed) {
        auto& s = *value->_state;
        auto finished = s.Directory->FinishWorkCurrent(s.Construct, constructed);
        if (!finished) { Retain(value); return finished; }
        std::lock_guard lock(s.Mutex);
        s.Current = constructed ? LocationObjectConstruction::Phase::Constructed : LocationObjectConstruction::Phase::Preparing;
        return Result<void>::Success();
    }

struct LocationObjectFactoryAccess::ConstructDispatch final : LocationDirectory::HostDispatch {
        // All callback inputs/results belong to this original invocation. No
        // pointer refers to the caller's descriptor, error or output variables.
        std::shared_ptr<LocationObjectConstruction> Object;
        std::shared_ptr<void> Value;
        std::shared_ptr<DiagnosticBridge> Diagnostics;
        std::shared_ptr<CAbiObjectHostServices> Host;
        std::shared_ptr<HostPortObjectBridge> Ports;
        std::size_t Bytes = 0;
        TyeAbiModuleError Error{};
        std::uint32_t Constructed = 0;
        Result<void> Outcome = Result<void>::Failure("world.location_construct_incomplete", "Construct has not proved complete physical execution.");
        bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
            try {
                auto begun = Begin(Object, Value.get(), Diagnostics, Host, Ports, ticket);
                if (!begun) { Outcome = std::move(begun); return false; }
                auto& lifecycle = Object->_state->Lifecycle;
                Constructed = lifecycle.Construct(lifecycle.Context, Value.get(), Bytes, &ObjectHostContext(*Host), &Error);
                Outcome = LocationObjectFactoryAccess::Complete(Object, Constructed != 0);
                return Outcome.IsSuccess() && Constructed != 0;
            } catch (...) {
                Retain(Object);
                return false;
            }
        }
        void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept override {
            if (!Constructed) Abandon(Object, true);
            else { std::lock_guard lock(Object->_state->Mutex); Object->_state->Construct.reset(); }
        }
    };

Result<void> LocationObjectFactoryAccess::RunConstruct(const std::shared_ptr<LocationObjectConstruction>& object,
        const std::shared_ptr<void>& value, std::size_t bytes,
        std::shared_ptr<DiagnosticBridge> diagnostics, std::shared_ptr<CAbiObjectHostServices> host,
        std::shared_ptr<HostPortObjectBridge> ports, std::uint32_t& constructed, TyeAbiModuleError& error) try {
        auto& s = *object->_state;
        auto budget = s.Directory->ReserveHostStorage(sizeof(ConstructDispatch) + 64);
        if (!budget) return Result<void>::Failure(budget.GetError());
        auto dispatch = std::make_shared<ConstructDispatch>();
        dispatch->Object = object; dispatch->Value = value; dispatch->Bytes = bytes;
        dispatch->Diagnostics = std::move(diagnostics); dispatch->Host = std::move(host); dispatch->Ports = std::move(ports);
        const auto ticket = s.Construct;
        auto attached = AttachPreparation(s, ticket, dispatch, std::move(budget).Value());
        if (!attached) return attached;
        { std::lock_guard lock(s.Mutex); s.ConstructAttached = true; }
        auto driven = DispatchPreparation(*s.Directory, s.Location, ticket, s.PreparationInputs ? s.PreparationInputs->DeadlineNs : 0);
        if (!driven) return driven;
        constructed = dispatch->Constructed; error = dispatch->Error;
        const auto observed = s.Directory->InspectWork(ticket);
        if (!observed || observed.Value().DispatchPending)
            return Result<void>::Failure("world.location_construct_exit_unproven", "Construct dispatch has not completed its physical tail.");
        if (observed.Value().CancellationRequested && dispatch->Outcome)
            return Result<void>::Failure("world.location_construct_cancelled", "Construct physically returned after cancellation.");
        if (dispatch->Outcome && observed.Value().Phase != (constructed ?
            LocationDirectory::WorkState::Completed : LocationDirectory::WorkState::Failed))
            return Result<void>::Failure("world.location_construct_exit_unproven", "Construct result does not match its original ticket terminal state.");
        return std::move(dispatch->Outcome);
    } catch (...) {
        return Result<void>::Failure("world.location_construct_dispatch_allocation", "Construct payload preparation failed.");
    }

void LocationObjectFactoryAccess::LastOwner(const std::shared_ptr<LocationObjectConstruction>& value, void* storage) noexcept {
        auto& s = *value->_state;
        {
            std::lock_guard lock(s.Mutex);
            if (s.Current != LocationObjectConstruction::Phase::Constructed || s.Storage != storage) return;
            if (!s.Registered) s.Pending = value->_owner.lock();
            s.Current = LocationObjectConstruction::Phase::PendingDestroy;
        }
        // No module callback here, even if the last owner happens to be local.
        // Original owner later claims the exact pre-reserved Destroy ticket.
        try {
            if (s.Bind) { static_cast<void>(s.Directory->CancelWork(s.Bind)); s.Bind.reset(); }
            if (s.Source) { static_cast<void>(s.Directory->CancelWork(s.Source)); s.Source.reset(); }
            if (s.Restore) { static_cast<void>(s.Directory->CancelWork(s.Restore)); s.Restore.reset(); }
            static_cast<void>(s.Directory->AcceptWork(s.Destroy));
        } catch (...) {}
    }

Result<void> LocationObjectFactoryAccess::BeginBind(const std::shared_ptr<LocationObjectConstruction>& value,
        void* storage, ModuleGenerationOwner owner, LocationObjectConstruction::Kind kind, WorldHandle world, TypeId type,
        const TyeAbiObjectHostContext* host, const std::shared_ptr<LocationDirectory::WorkTicket>& claimed) {
        auto& s = *value->_state;
        { std::lock_guard lock(s.Mutex);
          if (s.Current != LocationObjectConstruction::Phase::Constructed || !s.Registered ||
              s.Storage != storage || s.Kind != kind || s.Owner != owner || s.World != world || s.Type != type ||
              !s.Host || host != &ObjectHostContext(*s.Host) || !s.Bind || !s.Directory->IsCurrentOwner(s.Location))
              return Result<void>::Failure("world.location_bind_identity", "Exact candidate object, Host context and original owner required."); }
        const auto observed = s.Directory->InspectWork(claimed);
        if (claimed != s.Bind || !observed || observed.Value().Phase != LocationDirectory::WorkState::Running)
            return Result<void>::Failure("world.location_bind_ticket", "Bind requires its exact claimed invocation.");
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Binding; }
        return Result<void>::Success();
    }

Result<void> LocationObjectFactoryAccess::BeginSource(const std::shared_ptr<LocationObjectConstruction>& value,
        void* storage, const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
        const std::shared_ptr<LocationDirectory::WorkTicket>& claimed) {
        auto& s = *value->_state;
        const auto* selected = request.Selected();
        { std::lock_guard lock(s.Mutex);
          if (!selected || s.Current != LocationObjectConstruction::Phase::Constructed || !s.Registered ||
              s.Storage != storage || s.Owner != request.Preparation()->Owner() || s.World != world ||
              s.Type != selected->Id || !s.Source || !s.Directory->IsCurrentOwner(s.Location) ||
              (s.Kind == LocationObjectConstruction::Kind::Control ? !request.Control() :
               s.Kind == LocationObjectConstruction::Kind::System ? !request.System() : !request.Launcher()))
              return Result<void>::Failure("world.location_source_identity", "The exact prepared object and original owner are required."); }
        const auto observed = s.Directory->InspectWork(claimed);
        if (claimed != s.Source || !observed || observed.Value().Phase != LocationDirectory::WorkState::Running)
            return Result<void>::Failure("world.location_source_ticket", "Source requires its exact claimed invocation.");
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Sourcing; }
        return Result<void>::Success();
    }

Result<void> LocationObjectFactoryAccess::FinishSource(const std::shared_ptr<LocationObjectConstruction>& value, bool success) {
        auto& s = *value->_state;
        auto finished = s.Directory->FinishWorkCurrent(s.Source, success);
        if (!finished) { Retain(value); return finished; }
        auto observed = s.Directory->InspectWork(s.Source);
        s.Source.reset();
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Constructed; }
        if (!observed) return Result<void>::Failure(observed.GetError());
        if (observed.Value().CancellationRequested)
            return Result<void>::Failure("world.location_source_cancelled", "Source Release returned physically after cancellation.");
        return Result<void>::Success();
    }

Result<void> LocationObjectFactoryAccess::FinishBind(const std::shared_ptr<LocationObjectConstruction>& value, bool success) {
        auto& s = *value->_state;
        auto finished = s.Directory->FinishWorkCurrent(s.Bind, success);
        if (!finished) { Retain(value); return finished; }
        auto observed = s.Directory->InspectWork(s.Bind);
        s.Bind.reset();
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Constructed; }
        if (!observed) return Result<void>::Failure(observed.GetError());
        if (observed.Value().CancellationRequested)
            return Result<void>::Failure("world.location_bind_cancelled", "Bind returned physically after candidate cancellation.");
        return Result<void>::Success();
    }

Result<void> LocationObjectFactoryAccess::BeginRestore(const std::shared_ptr<LocationObjectConstruction>& value,
        const std::shared_ptr<void>& object,
        const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
        const std::shared_ptr<LocationDirectory::WorkTicket>& claimed) {
        auto& s = *value->_state;
        const auto* selected = request.Selected();
        { std::lock_guard lock(s.Mutex);
          if (!selected || !s.CandidatePreparation || s.Current != LocationObjectConstruction::Phase::Constructed ||
              !s.Registered || s.Storage != object.get() || s.Owner != request.Preparation()->Owner() ||
              s.World != world || s.Type != selected->Id || s.Bind || s.Source || !s.Restore || s.Command ||
              !s.Directory->IsCurrentOwner(s.Location) ||
              (s.Kind == LocationObjectConstruction::Kind::Control ? !request.Control() :
               s.Kind == LocationObjectConstruction::Kind::System ? !request.System() : !request.Launcher()))
              return Result<void>::Failure("world.location_restore_identity", "Original unpublished candidate and completed preparation required."); }
        const auto observed = s.Directory->InspectWork(claimed);
        if (claimed != s.Restore || !observed || observed.Value().Phase != LocationDirectory::WorkState::Running)
            return Result<void>::Failure("world.location_restore_ticket", "Restore requires its exact claimed invocation.");
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Restoring; }
        return Result<void>::Success();
    }

Result<void> LocationObjectFactoryAccess::FinishRestore(const std::shared_ptr<LocationObjectConstruction>& value, bool success) {
        auto& s = *value->_state;
        auto finished = s.Directory->FinishWorkCurrent(s.Restore, success);
        if (!finished) { Retain(value); return finished; }
        auto observed = s.Directory->InspectWork(s.Restore);
        s.Restore.reset();
        { std::lock_guard lock(s.Mutex); s.Current = LocationObjectConstruction::Phase::Constructed; s.CandidatePreparation = false; }
        if (!observed) return Result<void>::Failure(observed.GetError());
        if (observed.Value().CancellationRequested)
            return Result<void>::Failure("world.location_restore_cancelled", "Restore physically returned after cancellation.");
        return Result<void>::Success();
    }

struct LocationObjectFactoryAccess::BindDispatch final : LocationDirectory::HostDispatch {
        std::shared_ptr<LocationObjectConstruction> Object;
        std::shared_ptr<void> Value;
        ModuleGenerationOwner Owner;
        LocationObjectConstruction::Kind Kind{};
        WorldHandle World;
        TypeId Type = 0;
        std::shared_ptr<CAbiObjectHostServices> Host;
        Result<void> Outcome = Result<void>::Failure("world.location_bind_incomplete", "Bind has not proved complete physical execution.");
        bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
            try {
                auto begun = BeginBind(Object, Value.get(), Owner, Kind, World, Type, &ObjectHostContext(*Host), ticket);
                if (!begun) { Outcome = std::move(begun); return false; }
                auto invoke = [&]() -> Result<void> {
                    try {
                        ObjectHostBindWindow providerQuery(&ObjectHostContext(*Host));
                        TyeAbiModuleError error{};
                        const auto& lifecycle = Object->_state->Lifecycle;
                        if (lifecycle.Bind(lifecycle.Context, Value.get(), &ObjectHostContext(*Host), &error))
                            return Result<void>::Success();
                        auto code = ReadModuleText(error.Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY);
                        auto message = ReadModuleText(error.Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY);
                        return Result<void>::Failure(code.empty() ? (Kind == LocationObjectConstruction::Kind::System ?
                            "world.c_system_bind_failed" : "world.c_control_bind_failed") : std::move(code),
                            message.empty() ? "A C ABI object rejected its bind context." : std::move(message));
                    } catch (...) {
                        return Result<void>::Failure("world.location_bind_exception", "Location Bind threw; the unpublished candidate will retire on its owner.");
                    }
                };
                auto bound = invoke(); // BindWindow is closed before ticket completion.
                auto finished = FinishBind(Object, bound.IsSuccess());
                // Keep the preconstructed failure until both bodies physically
                // return. An exception converting an author error cannot leave
                // the earlier Begin success visible as the final Bind result.
                Outcome = bound ? std::move(finished) : std::move(bound);
                return Outcome.IsSuccess();
            } catch (...) {
                Retain(Object);
                return false;
            }
        }
        void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept override {}
    };

Result<void> LocationObjectFactoryAccess::RunBind(const std::shared_ptr<LocationObjectConstruction>& location, void* value,
        ModuleGenerationOwner owner, LocationObjectConstruction::Kind kind, WorldHandle world, TypeId type,
        const TyeAbiObjectHostContext* host) try {
        auto& s = *location->_state;
        auto actual = s.ActualValue.lock();
        if (!actual || actual.get() != value || !s.Host || host != &ObjectHostContext(*s.Host))
            return Result<void>::Failure("world.location_bind_identity", "Bind requires the retained original object and Host context.");
        auto budget = s.Directory->ReserveHostStorage(sizeof(BindDispatch) + 64);
        if (!budget) return Result<void>::Failure(budget.GetError());
        auto dispatch = std::make_shared<BindDispatch>();
        dispatch->Object = location; dispatch->Value = std::move(actual); dispatch->Owner = owner;
        dispatch->Kind = kind; dispatch->World = world; dispatch->Type = type; dispatch->Host = s.Host;
        const auto ticket = s.Bind;
        auto attached = AttachPreparation(s, ticket, dispatch, std::move(budget).Value());
        if (!attached) return attached;
        auto driven = DispatchPreparation(*s.Directory, s.Location, ticket, s.PreparationInputs ? s.PreparationInputs->DeadlineNs : 0);
        if (!driven) return driven;
        const auto observed = s.Directory->InspectWork(ticket);
        if (!observed || observed.Value().DispatchPending)
            return Result<void>::Failure("world.location_bind_exit_unproven", "Bind dispatch has not completed its physical tail.");
        if (dispatch->Outcome && observed.Value().Phase != LocationDirectory::WorkState::Completed)
            return Result<void>::Failure("world.location_bind_exit_unproven", "Bind success requires the original completed ticket.");
        return std::move(dispatch->Outcome);
    } catch (...) {
        return Result<void>::Failure("world.location_bind_dispatch_allocation", "Bind payload preparation failed.");
    }

struct LocationObjectFactoryAccess::SourceDispatch final : LocationDirectory::HostDispatch {
    using Output = Result<WorldManager::LocationSourceObservation>;
    std::shared_ptr<LocationObjectConstruction> Object;
    service::ModuleSourcePreparation::ObjectRequest Request;
    WorldHandle World;
    std::shared_ptr<void> Value;
    std::shared_ptr<AccessProviderSession> Access;
    bool RetainPlan = false;
    std::optional<PreparedSourcePlan<TyeLocationPlanViewV1>> Plan;
    Output Outcome = Output::Failure("world.location_source_incomplete", "Source has not proved complete physical execution.");
    explicit SourceDispatch(const service::ModuleSourcePreparation::ObjectRequest& request) : Request(request) {}
    Output Capture() {
        return CaptureLocationSourceSnapshot(Request, World, Value, Access, RetainPlan, Plan);
    }
    bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
        try {
            auto begun = BeginSource(Object, Value.get(), Request, World, ticket);
            if (!begun) { Outcome = Output::Failure(begun.GetError()); return false; }
            auto captured = Capture(); // original Source Release has returned
            auto finished = FinishSource(Object, captured.IsSuccess());
            if (!finished) Outcome = Output::Failure(finished.GetError());
            else Outcome = std::move(captured);
            return Outcome.IsSuccess();
        } catch (...) {
            Retain(Object);
            return false;
        }
    }
    void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept override {}
};
Result<WorldManager::LocationSourceObservation> LocationObjectFactoryAccess::RunSource(
    const std::shared_ptr<LocationObjectConstruction>& object,
    const service::ModuleSourcePreparation::ObjectRequest& request, WorldHandle world,
    const std::shared_ptr<void>& value, std::shared_ptr<AccessProviderSession> access, bool retain,
    std::optional<PreparedSourcePlan<TyeLocationPlanViewV1>>& plan) try {
    using Output = Result<WorldManager::LocationSourceObservation>;
    auto& s = *object->_state;
    auto budget = s.Directory->ReserveHostStorage(sizeof(SourceDispatch) + 64);
    if (!budget) return Output::Failure(budget.GetError());
    auto dispatch = std::make_shared<SourceDispatch>(request);
    dispatch->Object = object; dispatch->Value = value; dispatch->World = world;
    dispatch->Access = std::move(access); dispatch->RetainPlan = retain;
    const auto ticket = s.Source;
    auto attached = AttachPreparation(s, ticket, dispatch, std::move(budget).Value());
    if (!attached) return Output::Failure(attached.GetError());
    auto driven = DispatchPreparation(*s.Directory, s.Location, ticket, s.PreparationInputs ? s.PreparationInputs->DeadlineNs : 0);
    if (!driven) return Output::Failure(driven.GetError());
    const auto observed = s.Directory->InspectWork(ticket);
    if (!observed || observed.Value().DispatchPending ||
        (dispatch->Outcome && observed.Value().Phase != LocationDirectory::WorkState::Completed))
        return Output::Failure("world.location_source_exit_unproven", "Source success requires the original completed invocation and tail.");
    if (dispatch->Outcome) plan = std::move(dispatch->Plan);
    return std::move(dispatch->Outcome);
} catch (...) {
    return Result<WorldManager::LocationSourceObservation>::Failure("world.location_source_dispatch_allocation", "Source payload preparation failed.");
}

Result<void> LocationObjectConstruction::FinishCommand(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool success) {
    auto& s = *_state;
    { std::lock_guard lock(s.Mutex);
      if (!ticket || ticket != s.Command || s.Current != Phase::CommandCallback)
          return Result<void>::Failure("location.command_ticket_mismatch", "Physical Finish requires the original invocation ticket."); }
    auto finished = s.Directory->FinishWorkCurrent(ticket, success);
    if (!finished) { LocationObjectFactoryAccess::Retain(_owner.lock()); return finished; }
    auto observed = s.Directory->InspectWork(ticket);
    ReleaseCommand(ticket);
    if (!observed) return Result<void>::Failure(observed.GetError());
    if (observed.Value().CancellationRequested) return Result<void>::Failure("location.command_cancelled", "Callback physically returned after cancellation.");
    return Result<void>::Success();
}

Result<void> LocationObjectConstruction::DriveRetirementCurrent(
    const std::shared_ptr<LocationDirectory::WorkTicket>& claimed) {
    const auto caller = _owner.lock();
    auto& s = *_state;
    if (!s.Directory->IsCurrentOwner(s.Location))
        return Result<void>::Failure("world.location_owner", "Only the original location owner may Destroy.");
    {
        std::lock_guard lock(s.Mutex);
        if (s.Current != Phase::PendingDestroy)
            return Result<void>::Failure("world.location_retirement_phase", "No pending uninvoked Destroy.");
    }
    auto observed = s.Directory->InspectWork(s.Destroy);
    if (!observed) return Result<void>::Failure(observed.GetError());
    if (observed.Value().Phase == LocationDirectory::WorkState::Prepared) {
        auto admitted = s.Directory->AcceptWork(s.Destroy);
        if (!admitted) return Result<void>::Failure(admitted.GetError());
    }
    if (!claimed) {
        auto driven = s.Directory->DispatchWorkCurrent(s.Destroy);
        if (!driven) return Result<void>::Failure(driven.GetError());
        return Inspect() == Phase::Destroyed ? Result<void>::Success() :
            Result<void>::Failure("world.location_cleanup_pending", "Original FIFO cleanup has not physically completed.");
    }
    if (claimed != s.Destroy || observed.Value().Phase != LocationDirectory::WorkState::Running)
        return Result<void>::Failure("world.location_cleanup_ticket", "Destroy requires the exact running cleanup ticket.");
    { std::lock_guard lock(s.Mutex); s.Current = Phase::Destroying; }
    try {
        if (s.Host) BeginObjectHostRetire(*s.Host);
        if (s.Diagnostics) { s.Diagnostics->BeginQuiesce(); s.Diagnostics->SetPhase(DiagnosticPhase::Destroy); }
        BeginLocationHostPortRetire(s.Ports);
        s.Lifecycle.Destroy(s.Lifecycle.Context, s.Storage);
        if (s.Diagnostics) s.Diagnostics->CloseCallbacksAndWait();
        FinishLocationHostPortRetire(s.Ports);
    } catch (...) {
        std::lock_guard lock(s.Mutex); s.Current = Phase::Retained;
        return Result<void>::Failure("world.location_destroy_failed", "Partial Destroy retained; it must not be retried.");
    }
    ::operator delete(s.Storage, std::align_val_t(s.Alignment)); s.Storage = nullptr;
    static_cast<void>(s.ObjectBudget.Release());
    auto finished = s.Directory->FinishWorkCurrent(s.Destroy, true);
    if (!finished) { std::lock_guard lock(s.Mutex); s.Current = Phase::Retained; return finished; }
    s.Destroy.reset(); s.Object.reset(); s.Host.reset(); s.Diagnostics.reset(); s.Ports.reset(); s.Code.reset();
    std::shared_ptr<LocationObjectConstruction> retired;
    { std::lock_guard lock(s.Mutex); s.Current = Phase::Destroyed; retired = std::move(s.Pending); }
    return Result<void>::Success();
}

bool LocationObjectFactoryAccess::QuiesceDispatch::ProvedComplete(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) const {
            const auto observed = Object->_state->Directory->InspectWork(ticket);
            return observed && !observed.Value().DispatchPending &&
                (!Accepted || observed.Value().Phase == LocationDirectory::WorkState::Completed);
        }

bool LocationObjectFactoryAccess::QuiesceDispatch::Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept {
            Accepted = Finished = false; Error = {};
            try {
                auto begun = BeginQuiesceCall(Object, Value.get(), Context.Transaction, ticket);
                if (!begun) {
                    abi::SetModuleError(&Error, begun.GetError().Code().data(), begun.GetError().Message().data()); return false;
                }
                TyeAbiModuleError error{};
                if (Call == QuiesceCall::Prepare) {
                    const TyeAbiObjectQuiesceContext context{sizeof(context), static_cast<std::uint32_t>(Context.Reason),
                        ToCAbi(Context.Transaction), ToCAbi(Context.Owner), ToCAbi(Context.World), {0, 0}};
                    Accepted = Lifecycle.PrepareQuiesce(Lifecycle.Context, Value.get(), &context, &error) != 0;
                } else {
                    const auto callback = Call == QuiesceCall::Commit ? Lifecycle.CommitQuiesce : Lifecycle.AbortQuiesce;
                    Accepted = callback(Lifecycle.Context, Value.get(), ToCAbi(Context.Transaction), &error) != 0;
                }
                if (!Accepted) SetModuleError(&Error, error.Code, error.Message);
                auto finished = FinishQuiesceCall(Object, ticket, begun.Value(), Accepted, Call == QuiesceCall::Commit);
                if (!finished) {
                    abi::SetModuleError(&Error, finished.GetError().Code().data(), finished.GetError().Message().data()); return false;
                }
                if (Call == QuiesceCall::Commit && Accepted) CommitQuiescence(Object);
                Finished = true;
                return Accepted;
            } catch (...) {
                Retain(Object);
                abi::SetModuleError(&Error, "world.location_quiesce_retained", "Unproven physical callback exit retains its original target.");
                return false;
            }
        }

void LocationObjectFactoryAccess::QuiesceDispatch::Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept {}

} // namespace tye
