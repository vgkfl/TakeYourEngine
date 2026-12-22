#pragma once

#include "WorldTransactionStatePrivate.hpp"

namespace tye {
// This view borrows one preflighted transaction for one synchronous build.
// The transaction owns every object/reservation; tokens independently retain
// the exact provider according to its ordinary weak or located pin contract.
struct WorldManager::CandidateControlView final {
    const WorldChangeCandidate::State& Candidate;
    abi::ControlAccessHostApi Declarations;
    BudgetReservation BindIndexBudget;
    std::unique_ptr<const HostCommandRecord*[]> OwnedCommands;
    std::size_t OwnedCommandCount = 0;

    explicit CandidateControlView(const WorldChangeCandidate::State& candidate)
        : Candidate(candidate), Declarations(candidate.Manager->ControlAccessApi()) {
        Declarations.Context = this;
        Declarations.Declare = &Declare;
        // Only Declare is routed through the borrowed view. All token operations
        // remain on the manager table held by CommandControlBindings.
        Declarations.Resolve = nullptr;
        Declarations.Release = nullptr;
        Declarations.QueryOwner = nullptr;
        Declarations.EndExecution = nullptr;
    }
    static std::uint32_t Declare(void* opaque, const abi::ControlAccessRequest* request,
        abi::ControlAccessToken* token, abi::ModuleError* error) noexcept {
        const auto& view = *static_cast<const CandidateControlView*>(opaque);
        return view.Candidate.Manager->DeclareControlAccess(request, token, error, &view);
    }

    static std::array<const void*, 2> AuthorIdentity(const ISystemHost& host,
        const HostCommandRecord& record) noexcept {
        if (IsCAbiPlanSystemHost(host)) {
            const auto& command = *static_cast<const CAbiPersistentCommand*>(record.Instance.get());
            // Context is author-owned and may be shared immutable data. Its raw
            // address is not a Host-issued instance identity or uniqueness rule.
            if (!command.BindCallback) return {};
            if(command.BindingInstance)return {command.BindingInstance.get(),nullptr};
            return {command.ObjectLifetime ? command.ObjectLifetime->Acquire().get() : nullptr, nullptr};
        }
        return {record.Instance.get(), nullptr};
    }

    Result<void> PrepareBindingAuthority(BudgetLedger* budget) noexcept {
        try {
            const auto visit = [](const ISystemHost& root, auto&& function) {
                for (const auto* host = &root; host;
                     host = SystemHostTopologyTransaction::NextProjected(root, *host)) {
                    const auto plan = SystemHostTopologyTransaction::BindingPlan(*host);
                    for (const auto& record : plan->Commands) function(*host, *record);
                }
            };
            // Installation keeps staged World commands outside the executable
            // graph. Activation owns their first Bind while that World is still
            // unpublished; it must not gain authority over other resident work.
            const ISystemHost* activationRoot = nullptr;
            if (Candidate.Change == WorldChangeCandidate::State::Kind::ActivateWorld) {
                const auto* world = Candidate.Manager->_worlds.Get(Candidate.ActivatedWorld);
                if (!world || !world->ActivationStaged || !world->RootSystemHost)
                    return Result<void>::Failure("world.activation_candidate_invalid",
                        "First Bind requires the exact staged World being activated.");
                activationRoot = world->RootSystemHost.get();
            }
            const auto visitOwned = [&](auto&& function) {
                for (const auto& prepared : Candidate.PreparedHosts) visit(*prepared.Host, function);
                if (activationRoot) visit(*activationRoot, function);
            };
            const auto visitResident = [&](auto&& function) {
                visit(Candidate.Manager->_staticRoot, [&](const auto& host, const auto& record) {
                    for (const auto* parent = &host; activationRoot && parent; parent = parent->Parent())
                        if (parent == activationRoot) return;
                    function(host, record);
                });
            };
            std::size_t residentCount = 0, ownedCount = 0;
            constexpr auto maximum = std::numeric_limits<std::size_t>::max() / sizeof(const void*);
            bool overflow = false;
            const auto countRecord = [&](std::size_t& count) {
                if (count == maximum) overflow = true;
                else ++count;
            };
            visitOwned([&](const auto&, const auto&) { countRecord(ownedCount); });
            // Pure removal/validation transactions never authorize a first Bind.
            // They need neither an alias index nor its allocation/budget charge.
            if (!ownedCount && !overflow) return Result<void>::Success();
            visitResident([&](const auto&, const auto&) { countRecord(residentCount); });
            if (overflow || residentCount > maximum / 2 || ownedCount > maximum - residentCount * 2)
                return Result<void>::Failure("world.candidate_bind_index_overflow", "Candidate binding identity index is too large.");
            const auto bytes = (residentCount * 2 + ownedCount) * sizeof(const void*);
            if (bytes) {
                if (auto* ledger = Candidate.Manager->_accessBudget ? Candidate.Manager->_accessBudget : budget) {
                    auto reserved = ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
                        BudgetValueKind::Estimated, bytes, ledger->Config().GraphEstimateVersion,
                        {MakeTypeId("tye.world.candidate.bind"), Candidate.Manager->_scopeProviderId, 1}});
                    if (!reserved) return Result<void>::Failure(reserved.GetError());
                    BindIndexBudget = std::move(reserved).Value();
                }
                if (BindIndexBudget) {
                    auto charged = BindIndexBudget.Commit();
                    if (!charged) return charged;
                }
            }
            auto resident = residentCount ? std::make_unique<const void*[]>(residentCount * 2) : nullptr;
            std::size_t count = 0;
            visitResident([&](const auto& host, const auto& record) {
                for (const auto* identity : AuthorIdentity(host, record)) if (identity) resident[count++] = identity;
            });
            if (count) std::sort(resident.get(), resident.get() + count, std::less<const void*>{});
            OwnedCommands = ownedCount ? std::make_unique<const HostCommandRecord*[]>(ownedCount) : nullptr;
            bool shared = false;
            visitOwned([&](const auto& host, const auto& record) {
                    auto bindingLock = detail::LockSystemHostMutex(record.BindingMutex);
                    if (!record.BindingAttempted) {
                        for (const auto* identity : AuthorIdentity(host, record)) {
                            if (identity && count && std::binary_search(resident.get(), resident.get() + count, identity, std::less<const void*>{}))
                                shared = true;
                        }
                    }
                    OwnedCommands[OwnedCommandCount++] = &record;
            });
            if (shared) return Result<void>::Failure("world.candidate_bind_instance_shared",
                "A new candidate Command wrapper cannot share a resident author or Source instance.");
            if (OwnedCommandCount) std::sort(OwnedCommands.get(), OwnedCommands.get() + OwnedCommandCount,
                std::less<const HostCommandRecord*>{});
            return Result<void>::Success();
        } catch (...) {
            return Result<void>::Failure("world.candidate_bind_index_allocation", "Could not prepare candidate binding ownership evidence.");
        }
    }

    void Configure(HostBuildContext& context) const noexcept {
        detail::HostBuildContextAccess::SetControlDeclarations(context, &Declarations);
        detail::HostBuildContextAccess::SetFirstBindAuthority(context, this,
            [](const void* opaque, const HostCommandRecord& record) noexcept {
                const auto& view = *static_cast<const CandidateControlView*>(opaque);
                return view.OwnedCommandCount && std::binary_search(view.OwnedCommands.get(),
                    view.OwnedCommands.get() + view.OwnedCommandCount, &record, std::less<const HostCommandRecord*>{});
            });
    }

    const std::unordered_map<TypeId, ContextEntry>* Entries(WorldHandle world) const noexcept {
        if (!world.IsValid()) return &Candidate.StagedStatics;
        for (const auto& staged : Candidate.StagedWorlds)
            if (staged.Handle == world) return &staged.Controls;
        return nullptr;
    }

    bool Excludes(const ContextEntry& resident, WorldHandle world) const noexcept {
        using Kind = WorldChangeCandidate::State::Kind;
        if (Candidate.Change == Kind::DestroyWorld) return world == Candidate.DestroyedWorld;
        if (Candidate.Change != Kind::Replacement && Candidate.Change != Kind::UninstallWorld &&
            Candidate.Change != Kind::UninstallStatic) return false;
        const bool affected = world.IsValid() ? Entries(world) != nullptr : Candidate.AffectsStatic;
        return affected && resident.Owner == Candidate.PreviousOwner;
    }
};

// A management-thread snapshot of one candidate selection. It owns no
// transaction state and has no fallback to mutable World containers.
struct WorldManager::ControlProviderView final {
    struct Provider { WorldHandle World; ContextEntry Entry; };
    WorldManager* Manager = nullptr;
    std::vector<Provider> Providers;
    std::vector<WorldHandle> ActiveWorlds;
    abi::ControlAccessHostApi Declarations{};
    static inline thread_local const ControlProviderView* Current = nullptr;
    struct Frame {
        const ControlProviderView* Previous;
        explicit Frame(const ControlProviderView& view) noexcept : Previous(Current) { Current = &view; }
        ~Frame() { Current = Previous; }
    };
    const ContextEntry* Find(WorldHandle world, TypeId type) const noexcept {
        for (const auto& provider : Providers)
            if (provider.World == world && provider.Entry.Type == type) return &provider.Entry;
        return nullptr;
    }
    static std::uint32_t Declare(void* opaque, const abi::ControlAccessRequest* request,
        abi::ControlAccessToken* token, abi::ModuleError* error) noexcept {
        const auto& view = *static_cast<const ControlProviderView*>(opaque);
        return view.Manager->DeclareControlAccess(request, token, error, nullptr, &view);
    }
};

struct LocationObjectFactoryAccess::CommandBindDispatch final : LocationDirectory::HostDispatch {
    // Root is last to leave: token/resource cleanup and provider destructors
    // may still call their original manager after candidate cancellation.
    std::shared_ptr<void> Root;
    WorldManager::ControlProviderView Providers;
    std::vector<ModuleGenerationOwner> CapabilityProviders;
    ResourceLoadCancellation LoadCancellation;
    CAbiPersistentCommand Working;
    std::optional<CommandBindContext> Context;
    bool Finished = false;
    explicit CommandBindDispatch(CAbiPersistentCommand& command)
        : Working{command.Context, command.BindCallback, command.RunCallback,
            command.Owner, command.World, command.Contexts, command.ObjectLifetime, command.CodeLifetime,
            command.Resources, {}, command.ConfigurationAuthority, std::move(command.AccessDirectory),
            command.AccessGrant, command.Placement, command.Controls, {}} {}
    bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
        const auto& placement = Working.Placement;
        auto entered = placement->Enter(ticket);
        if (!entered) return false;
        WorldManager::ControlProviderView::Frame frame(Providers);
        Working.BindCurrent(*Context, &LoadCancellation);
        auto result = placement->Finish(ticket, Context->Diagnostics().empty());
        Finished = bool(result);
        return Finished && Context->Diagnostics().empty();
    }
    void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool) noexcept override {
        Working.Placement->Release(ticket);
    }
    void RequestCancellation() noexcept override { LoadCancellation.Request(); }
};

void DispatchLocationCommandBind(CAbiPersistentCommand& command, CommandBindContext& context) noexcept;

// One selection rule supplies both the frozen retirement inventory and its
// later validation. Capture eligibility remains independent of retirement.
template<class State, class Controls, class Systems, class Launchers, class Worlds, class Bindings, class Visit, class Binding>
void VisitQuiescenceRetirementSelection(const State& state, Controls& statics, Systems& staticSystems,
    Launchers& launchers, Worlds& worlds, const Bindings& staticBindings, Visit&& visit, Binding&& binding) {
    using Coverage = typename State::Coverage;
    const auto coverage = state.Covers;
    if(coverage==Coverage::AuthorControls){
        for(std::size_t i=0;i<state.AuthorTargets.size();++i){
            const auto& input=state.AuthorTargets[i];auto* world=worlds.Get(input.World);if(!world)continue;
            const auto found=world->Locals.find(input.Type);if(found==world->Locals.end())continue;
            bool firstBinding=true;
            for(std::size_t j=0;j<i;++j)if(state.AuthorTargets[j].World==input.World && state.AuthorTargets[j].Owner==found->second.Owner){firstBinding=false;break;}
            if(firstBinding)binding(input.World,found->second.Owner);
            visit(found->second,input.World,input.World);
        }
        return;
    }
    const bool destroy = coverage == Coverage::DestroyWorld;
    const auto installedStatic = [&](ModuleGenerationOwner owner) {
        const auto found = staticBindings.find(owner.Module);
        return found != staticBindings.end() && found->second == owner;
    };
    if (coverage == Coverage::OwnerAll || coverage == Coverage::OwnerStatic) {
        if (installedStatic(state.Owner)) binding(WorldHandle{}, state.Owner);
        for (auto& [type, entry] : statics) if (entry.Owner == state.Owner) visit(entry, WorldHandle{}, WorldHandle{});
        for (auto& [type, entry] : staticSystems) if (entry.Owner == state.Owner) visit(entry, WorldHandle{}, WorldHandle{});
    }
    if (coverage != Coverage::OwnerStatic) {
        worlds.ForEach([&](WorldHandle handle, auto& world) {
            if (state.World.IsValid() && state.World != handle) return;
            for (const auto& [module, owner] : world.InstalledModules)
                if (destroy || owner == state.Owner) binding(handle, owner);
            for (auto& [type, entry] : world.Locals) if (destroy || entry.Owner == state.Owner) visit(entry, handle, handle);
            for (auto& [type, entry] : world.Systems) if (destroy || entry.Owner == state.Owner) visit(entry, handle, handle);
        });
    }
    for (auto& [key, launcher] : launchers.Instances) {
        if (!destroy && key.Owner != state.Owner) continue;
        if (coverage != Coverage::OwnerAll) {
            bool remainsInstalled = coverage != Coverage::OwnerStatic && installedStatic(key.Owner);
            worlds.ForEach([&](WorldHandle handle, const auto& world) {
                if (handle == state.World) return;
                const auto found = world.InstalledModules.find(key.Owner.Module);
                if (found != world.InstalledModules.end() && found->second == key.Owner) remainsInstalled = true;
            });
            if (RetainLauncherInstanceAfterScopeRemoval(key, launcher, launchers.Bindings, remainsInstalled, state.World)) continue;
        }
        visit(launcher, WorldHandle{}, state.World);
    }
}

struct LocationCaptureStorage final {
    std::shared_ptr<LocationDirectory> Directory;
    std::shared_ptr<BudgetLedger> BudgetOwner;
    BudgetReservation Budget;
    std::size_t MaximumBytes = std::numeric_limits<std::size_t>::max();
    std::size_t MaximumTotalBytes = std::numeric_limits<std::size_t>::max();
};

struct LocationObjectFactoryAccess::CaptureDispatch final : LocationDirectory::HostDispatch {
    using Output = Result<std::vector<std::uint8_t>>;
    std::shared_ptr<LocationObjectConstruction> Object;
    std::shared_ptr<void> Value;
    abi::QuiesceTransactionHandle Transaction{};
    std::shared_ptr<LocationCaptureStorage> Storage;
    Output Outcome = Output::Failure("world.location_capture_incomplete", "Capture has not proved complete physical execution.");
    bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
        try {
            auto begun = BeginQuiesceCall(Object, Value.get(), Transaction, ticket);
            if (!begun) { Outcome = Output::Failure(begun.GetError()); return false; }
            auto& s = *Object->_state;
            const auto kind = s.Kind;
            auto captured = CaptureCAbiState(s.Lifecycle, Value.get(), &Storage->Budget,
                kind == LocationObjectConstruction::Kind::Control ? "module.c_control_state_capture_failed" :
                kind == LocationObjectConstruction::Kind::System ? "module.c_system_state_capture_failed" : "launcher.c_state_capture_failed",
                kind == LocationObjectConstruction::Kind::Control ? "A C ABI Control rejected state capture." :
                kind == LocationObjectConstruction::Kind::System ? "A C ABI System rejected state capture." : "A C ABI static Launcher rejected state capture.",
                Storage->MaximumBytes, Storage->MaximumTotalBytes);
            auto finished = FinishQuiesceCall(Object, ticket, begun.Value(), captured.IsSuccess(), false);
            if (!finished) Outcome = Output::Failure(finished.GetError());
            else Outcome = std::move(captured);
            return Outcome.IsSuccess();
        } catch (...) { Retain(Object); return false; }
    }
    void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool) noexcept override {}
};
} // namespace tye
