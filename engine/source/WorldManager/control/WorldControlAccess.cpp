#include "WorldManagerPrivate.hpp"

namespace tye {
std::vector<WorldHandle> WorldManager::AuthoringWorlds()const{
    std::vector<WorldHandle> result;
    _worlds.ForEach([&](WorldHandle handle,const World& world){
        if(_worlds.IsActive(handle) && !world.ActivationStaged && world.State!=WorldState::Destroying)result.push_back(handle);
    });
    std::sort(result.begin(),result.end(),[](auto a,auto b){return a.Index<b.Index || (a.Index==b.Index && a.Generation<b.Generation);});
    return result;
}
Result<WorldManager::AuthorControlInfo> WorldManager::FindAuthorControl(WorldHandle handle,TypeId type)const{
    using Output=Result<AuthorControlInfo>;
    const auto* world=_worlds.Get(handle);
    if(!type || !world || !_worlds.IsActive(handle) || world->State==WorldState::Destroying || world->ActivationStaged)
        return Output::Failure("world.author_scope_invalid","Authoring requires a live published World and stable control type.");
    const auto found=world->Locals.find(type);
    if(found==world->Locals.end())return Output::Failure("control.provider_unavailable","The World does not have this author control.");
    const auto& entry=found->second;
    const auto installed=world->InstalledModules.find(entry.Owner.Module);
    if(!entry.Value || !entry.Owner.IsValid() || installed==world->InstalledModules.end() || installed->second!=entry.Owner)
        return Output::Failure("world.author_provider_stale","The control does not belong to the exact installed World provider.");
    if(!entry.Lifecycle || entry.Lifecycle->Scope!=abi::ObjectScope::World || !entry.Lifecycle->Interface ||
        !entry.Lifecycle->InterfaceVersion || !entry.Lifecycle->InterfaceSize || !entry.Lifecycle->ContractHash)
        return Output::Failure("world.author_control_untyped","Author operations require the provider's explicit typed control contract.");
    const auto& descriptor=*entry.Lifecycle;
    return Output::Success({{handle,type,entry.Owner,world->BindingRevision,world->CodeRevision},descriptor.InterfaceVersion,descriptor.InterfaceSize,
        descriptor.AllowedAccess,descriptor.ContractHash,bool(entry.Location)});
}
Result<WorldQuiesceTransaction> WorldManager::PrepareAuthoringQuiescence(
    std::span<const AuthorControlTarget> targets,std::uint64_t deadline){
    using Output=Result<WorldQuiesceTransaction>;
    if(targets.empty() || targets.size()>512)return Output::Failure("world.author_targets_invalid","Author control selection must contain 1 to 512 exact targets.");
    for(std::size_t i=0;i<targets.size();++i){
        const auto& target=targets[i];auto current=FindAuthorControl(target.World,target.Type);
        if(!current)return Output::Failure(current.GetError());
        if(_worlds.Get(target.World)->State!=WorldState::Paused)return Output::Failure("world.author_scope_running","Pause the original World scope and drain its actual users before author access.");
        if(current.Value().Target!=target)return Output::Failure("world.author_provider_stale","The author provider or World input revision changed before preparation.");
        if(current.Value().Located)return Output::Failure("world.author_control_location","Direct author access requires ordinary controls; location controls retain their original dispatch route.");
        for(std::size_t j=0;j<i;++j)if(targets[j].World==target.World && targets[j].Type==target.Type)
            return Output::Failure("world.author_target_duplicate","Author control selection contains a duplicate scope and type.");
        auto admission=ValidateQuiescenceAdmission(target.Owner,target.World,false);if(!admission)return Output::Failure(admission.GetError());
    }
    return PrepareInstanceQuiescenceImpl({}, {},abi::ObjectQuiesceReason::ScopedReload,
        ObjectQuiesceSelection::AuthorControls,deadline,false,targets);
}
abi::ControlAccessHostApi WorldManager::ControlAccessApi() noexcept {
    return abi::ControlAccessHostApi{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(abi::ControlAccessHostApi)),
        .InterfaceVersion = abi::ControlAccessHostApiVersion,
        .ProviderIdentity = _scopeProviderId,
        .Context = this,
        .Declare = &WorldManager::DeclareControlAccessCallback,
        .Resolve = &WorldManager::ResolveControlAccessCallback,
        .Release = &WorldManager::ReleaseControlAccessCallback,
        .QueryOwner = &WorldManager::QueryControlOwnerCallback,
        .EndExecution = &WorldManager::EndControlExecutionCallback,
    };
}

void WorldManager::AppendCandidateControlOwners(std::vector<ModuleGenerationOwner>& owners, WorldHandle world,
    const CandidateControlView* view) const {
    if (!view) return;
    const auto append = [&](const auto* entries) {
        if (entries) for (const auto& [type, entry] : *entries) {
            static_cast<void>(type);
            if (std::find(owners.begin(), owners.end(), entry.Owner) == owners.end()) owners.push_back(entry.Owner);
        }
    };
    append(view->Entries({}));
    if (world.IsValid()) append(view->Entries(world));
}

std::uint32_t WorldManager::DeclareControlAccessCallback(
    void* context,
    const abi::ControlAccessRequest* request,
    abi::ControlAccessToken* outToken,
    abi::ModuleError* outError) noexcept {
    // SDK context targets can retain the ordinary manager table rather than the
    // C Command table. They still use the explicit view of this actual Bind.
    const auto* window = ControlBindWindow::Current;
    if (window && window->Bindings.Host.Context == context && window->Declarations) {
        const auto& declarations = window->DeclarationHost();
        if (declarations.Context != context)
            return declarations.Declare(declarations.Context, request, outToken, outError);
    }
    return context == nullptr
               ? 0u
               : static_cast<WorldManager*>(context)->DeclareControlAccess(
                     request, outToken, outError);
}

std::uint32_t WorldManager::ResolveControlAccessCallback(
    void* context,
    abi::ControlAccessToken token,
    const abi::ExecutionContextIdentity* execution,
    abi::ControlAccessView* outView,
    abi::ModuleError* outError) noexcept {
    return context == nullptr
               ? 0u
               : static_cast<WorldManager*>(context)->ResolveControlAccess(
                     token, execution, outView, outError);
}

std::uint32_t WorldManager::ReleaseControlAccessCallback(
    void* context,
    abi::ControlAccessToken token,
    abi::ModuleError* outError) noexcept {
    return context == nullptr
               ? 0u
               : static_cast<WorldManager*>(context)->ReleaseControlAccess(
                     token, outError);
}

std::uint32_t WorldManager::QueryControlOwnerCallback(
    void* context,
    abi::ControlAccessToken token,
    ModuleGenerationOwner* outOwner,
    abi::ModuleError* outError) noexcept {
    return context == nullptr
               ? 0u
               : static_cast<WorldManager*>(context)->QueryControlOwner(
                     token, outOwner, outError);
}

void WorldManager::EndControlExecutionCallback(
    void* context,
    const abi::ExecutionContextIdentity* execution) noexcept {
    if (context != nullptr) {
        static_cast<WorldManager*>(context)->EndControlExecution(execution);
    }
}

std::uint32_t WorldManager::DeclareControlAccess(
    const abi::ControlAccessRequest* request,
    abi::ControlAccessToken* outToken,
    abi::ModuleError* outError, const CandidateControlView* view,
    const ControlProviderView* frozen) noexcept {
    if (outToken != nullptr) *outToken = {};
    if (request == nullptr || outToken == nullptr ||
        !abi::HasValidControlAccessRequestHeader(request) || request->Type == 0 ||
        request->InterfaceVersion == 0 || request->InterfaceSize == 0 ||
        request->ContractHash == 0 ||
        request->Execution.ExecutionSet != 0 ||
        request->Execution.Epoch != 0 ||
        request->Execution.CommandHost == 0 ||
        request->Execution.CommandGeneration == 0 ||
        (request->Scope == abi::ObjectScope::Static && request->World.IsValid())) {
        SetModuleError(
            outError,
            "control.access_request_invalid",
            "A typed Control declaration requires a complete binding identity and contract.");
        return 0;
    }

    const ContextEntry* entry = nullptr;
    if (frozen) {
        if (request->Scope == abi::ObjectScope::World || !request->World.IsValid())
            entry = frozen->Find(request->World, request->Type);
    } else if (request->Scope == abi::ObjectScope::World) {
        const auto* world = _worlds.Get(request->World);
        if (world != nullptr) {
            const auto found = world->Locals.find(request->Type);
            if (found != world->Locals.end()) entry = &found->second;
        }
    } else if (!request->World.IsValid()) {
        const auto found = _statics.find(request->Type);
        if (found != _statics.end()) entry = &found->second;
    }
    if (view) {
        if (entry && view->Excludes(*entry, request->World)) entry = nullptr;
        const auto* controls = request->Scope == abi::ObjectScope::World || !request->World.IsValid()
            ? view->Entries(request->World) : nullptr;
        if (controls) {
            const auto found = controls->find(request->Type);
            if (found != controls->end()) entry = &found->second;
        }
    }
    if (entry == nullptr || !entry->Lifecycle || entry->Value == nullptr) {
        SetModuleError(
            outError,
            "control.provider_unavailable",
            "The requested typed Control is not present in the selected scope.");
        return 0;
    }
    const auto& descriptor = *entry->Lifecycle;
    const auto requiredAccess =
        request->Access == abi::AccessMode::Write
            ? abi::ControlAccessWrite
            : abi::ControlAccessRead;
    if (descriptor.Scope != request->Scope || descriptor.Interface == nullptr ||
        descriptor.InterfaceVersion != request->InterfaceVersion ||
        descriptor.InterfaceSize != request->InterfaceSize ||
        descriptor.ContractHash != request->ContractHash) {
        SetModuleError(
            outError,
            "control.contract_mismatch",
            "The typed Control provider does not match the requested scope or interface contract.");
        return 0;
    }
    if ((descriptor.AllowedAccess & requiredAccess) == 0) {
        SetModuleError(
            outError,
            "control.access_denied",
            "The typed Control descriptor does not permit the requested access mode.");
        return 0;
    }

    try {
    CommandAccessKey accessKey{};
    const auto* window = ControlBindWindow::Current;
    if (entry->Location) {
        const LogicalCommandId command{request->Execution.CommandHost, request->Execution.CommandSlot, request->Execution.CommandGeneration};
        const auto& state = *entry->Location->_state;
        if (!window || !window->Placement || !window->Invocation.Context ||
            window->Bindings.Host.Context != this ||
            window->Invocation.Context->Command() != command ||
            (request->Scope == abi::ObjectScope::World && window->Invocation.World != request->World) ||
            window->Placement->Node().Origin != command ||
            window->Placement->Owner() != window->Invocation.Owner ||
            window->Placement->Scope() != (window->Invocation.World.IsValid()
                ? AsyncScopeIdentity::World(window->Invocation.World)
                : MakeStaticAsyncScopeIdentity(window->Invocation.Owner)) ||
            !window->Placement->MatchesLocation(state.Directory.get(), state.Location) ||
            state.Owner != entry->Owner || state.World != request->World ||
            !window->Placement->CurrentOwner()) {
            SetModuleError(outError, "control.location_binding_mismatch", "Control binding requires the actual same-location Command bind window."); return 0;
        }
    }
    if (window) {
        const LogicalCommandId command{request->Execution.CommandHost, request->Execution.CommandSlot, request->Execution.CommandGeneration};
        if (window->Bindings.Host.Context != this || window->Invocation.Context->Command() != command) {
            SetModuleError(outError, "control.binding_identity_mismatch", "The declaration does not match the Host Command bind window."); return 0;
        }
        const auto mix = [](std::uint64_t a, std::uint64_t b) { a ^= b + 0x9e3779b97f4a7c15ull + (a << 6u) + (a >> 2u); return a ? a : 1; };
        auto providerKey = mix(mix(mix(_scopeProviderId, entry->Owner.Module.Index), entry->Owner.Module.Generation), entry->Owner.CodeGeneration);
        auto objectKey = mix(mix(static_cast<std::uint64_t>(request->Scope),
            static_cast<std::uint64_t>(request->World.Index) << 32u | request->World.Generation), request->Type);
        accessKey = {ControlCommandAccessDomain, providerKey, objectKey, request->Type};
        auto declared = window->Invocation.Context->DeclareAccess(accessKey,
            request->Access == abi::AccessMode::Write ? CommandAccessMode::Write : CommandAccessMode::Read, "typed-control");
        if (declared) declared = window->Invocation.DeclareControlProvider(request->Type, entry->Owner, descriptor.ContractHash);
        if (!declared) { SetModuleError(outError, declared.GetError().Code().data(), declared.GetError().Message().data()); return 0; }
    }
        std::scoped_lock lock(_controlAccessMutex);
        const auto id = TakeControlIdentity(_nextControlToken);
        if (!id) {
            SetModuleError(
                outError,
                "control.token_exhausted",
                "The typed Control token identity space is exhausted.");
            return 0;
        }
        _controlTokens.emplace(
            id,
            ControlTokenRecord{
                .Kind = ControlTokenKind::Binding,
                .CallerCommand = LogicalCommandId{
                    request->Execution.CommandHost,
                    request->Execution.CommandSlot,
                    request->Execution.CommandGeneration},
                .CallerNode = window && window->Placement ? window->Placement->Node() : ExecutionNodeId{},
                .CallerOwner = window ? window->Invocation.Owner : ModuleGenerationOwner{},
                .CallerWorld = window ? window->Invocation.World : request->World,
                .CallerScope = window && window->Placement ? window->Placement->Scope() : AsyncScopeIdentity{},
                .ProviderWorld = request->World,
                .Access = request->Access,
                .Type = request->Type,
                .ProviderOwner = entry->Owner,
                .BindingInstance = entry->Value,
                .LeaseInstance = entry->Location ? entry->Value : std::shared_ptr<void>{},
                .Interface = descriptor.Interface,
                .InterfaceVersion = descriptor.InterfaceVersion,
                .InterfaceSize = descriptor.InterfaceSize,
                .ContractHash = descriptor.ContractHash,
                .Location = entry->Location,
                .AccessKey = accessKey,
                .LocationBound = bool(entry->Location),
                .CommandBound = window != nullptr,
            });
        if (window) {
            try { window->Bindings.Tokens.push_back({id, _scopeProviderId}); }
            catch (...) { _controlTokens.erase(id); throw; }
        }
        *outToken = abi::ControlAccessToken{id, _scopeProviderId};
        if (outError != nullptr) *outError = {};
        return 1;
    } catch (...) {
        SetModuleError(
            outError,
            "control.token_allocation_failed",
            "Core could not retain the typed Control binding token.");
        return 0;
    }
}

bool WorldManager::ValidateCommandControl(const ControlTokenRecord& record,
    const abi::ExecutionContextIdentity* execution) noexcept {
    if (!record.CommandBound) return !record.LocationBound;
    const auto callback = CurrentCommandCallbackEvidence();
    auto location = record.Location.lock();
    if (!callback.Context || !execution || callback.Context->Execution() != *execution ||
        callback.Context->Command() != record.CallerCommand) return false;
    if (record.LocationBound) {
        if (!location || !callback.Placement) return false;
        const auto& state = *location->_state;
        if (!callback.Placement->MatchesLocation(state.Directory.get(), state.Location) ||
            !callback.Placement->CurrentOwner() ||
            callback.Placement->Node() != record.CallerNode ||
            callback.Placement->Owner() != record.CallerOwner ||
            callback.Placement->Scope() != record.CallerScope ||
            record.CallerScope != (record.CallerWorld.IsValid()
                ? AsyncScopeIdentity::World(record.CallerWorld)
                : MakeStaticAsyncScopeIdentity(record.CallerOwner)) ||
            (record.ProviderWorld.IsValid() && record.ProviderWorld != record.CallerWorld)) return false;
        std::lock_guard lock(state.Mutex);
        if (!state.Registered || state.Owner != record.ProviderOwner ||
            state.World != record.ProviderWorld ||
            state.QuiesceRetired || state.QuiesceToken.Id ||
            (state.Current != LocationObjectConstruction::Phase::Constructed && state.Current != LocationObjectConstruction::Phase::CommandCallback)) return false;
    }
    return std::any_of(callback.Accesses.begin(), callback.Accesses.end(), [&](const auto& access) {
        return access.Key == record.AccessKey && (record.Access == abi::AccessMode::Read || access.Mode == CommandAccessMode::Write);
    });
}

std::uint32_t WorldManager::ResolveControlAccess(
    abi::ControlAccessToken token,
    const abi::ExecutionContextIdentity* execution,
    abi::ControlAccessView* outView,
    abi::ModuleError* outError) noexcept {
    if (!token.IsValid() || token.Generation != _scopeProviderId ||
        execution == nullptr ||
        !execution->IsValid() || outView == nullptr ||
        outView->StructSize < sizeof(abi::ControlAccessView) ||
        outView->Reserved != 0) {
        if (outView != nullptr) *outView = {};
        SetModuleError(
            outError,
            "control.lease_request_invalid",
            "A typed Control lease requires a valid binding token and execution identity.");
        return 0;
    }
    *outView = {};
    try {
        std::scoped_lock lock(_controlAccessMutex);
        const auto binding = _controlTokens.find(token.Id);
        if (binding == _controlTokens.end() ||
            binding->second.Kind != ControlTokenKind::Binding) {
            SetModuleError(
                outError,
                "control.access_token_invalid",
                "The typed Control binding token is stale or unknown.");
            return 0;
        }
        const auto& record = binding->second;
        if (!ValidateCommandControl(record, execution)) {
            SetModuleError(outError, "control.location_execution_mismatch", "Control borrow requires the current compiled callback and access grant."); return 0;
        }
        if (record.CommandBound && !detail::CommandRunContextHostAccess::TrackControlHost(
            *CurrentCommandCallbackEvidence().Context, ControlAccessApi())) {
            SetModuleError(outError, "control.execution_tracking_failed", "Cannot retain callback cleanup."); return 0;
        }
        if (record.CallerCommand.Host != execution->CommandHost ||
            record.CallerCommand.Slot != execution->CommandSlot ||
            record.CallerCommand.Generation != execution->CommandGeneration) {
            SetModuleError(
                outError,
                "control.lease_execution_mismatch",
                "The typed Control binding belongs to another Command execution.");
            return 0;
        }
        auto instance = record.BindingInstance.lock();
        if (instance == nullptr) {
            SetModuleError(
                outError,
                "control.lease_stale",
                "The typed Control provider instance has retired.");
            return 0;
        }
        const auto leaseId = TakeControlIdentity(_nextControlToken);
        if (!leaseId) {
            SetModuleError(
                outError,
                "control.token_exhausted",
                "The typed Control token identity space is exhausted.");
            return 0;
        }
        auto lease = record;
        lease.Kind = ControlTokenKind::Lease;
        lease.LeaseInstance = instance;
        lease.Execution = *execution;
        const abi::ControlAccessView view{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ControlAccessView)),
            .Token = abi::ControlAccessToken{leaseId, _scopeProviderId},
            .Owner = lease.ProviderOwner,
            .Interface = lease.Interface,
            .Instance = instance.get(),
            .InterfaceVersion = lease.InterfaceVersion,
            .InterfaceSize = lease.InterfaceSize,
            .ContractHash = lease.ContractHash,
        };
        _controlTokens.emplace(leaseId, std::move(lease));
        *outView = view;
        if (outError != nullptr) *outError = {};
        return 1;
    } catch (...) {
        SetModuleError(
            outError,
            "control.lease_allocation_failed",
            "Core could not retain the typed Control borrow token.");
        return 0;
    }
}

void WorldManager::RetireWorldControlBindings(WorldHandle world) noexcept {
    for (;;) {
        decltype(_controlTokens)::node_type removed;
        {
            std::scoped_lock lock(_controlAccessMutex);
            auto found = std::find_if(_controlTokens.begin(), _controlTokens.end(), [&](const auto& entry) {
                return entry.second.Kind == ControlTokenKind::Binding &&
                    (entry.second.CallerWorld == world || entry.second.ProviderWorld == world);
            });
            if (found == _controlTokens.end()) break;
            removed = _controlTokens.extract(found);
        }
        // A located binding pins its provider until its original scope retires.
        // Final object release must run outside the token owner mutex.
    }
}

std::uint32_t WorldManager::ReleaseControlAccess(
    abi::ControlAccessToken token,
    abi::ModuleError* outError) noexcept {
    if (!token.IsValid() || token.Generation != _scopeProviderId) {
        SetModuleError(
            outError,
            "control.lease_invalid",
            "The typed Control token is invalid.");
        return 0;
    }
    std::shared_ptr<void> releasedInstance;
    try {
        std::scoped_lock lock(_controlAccessMutex);
        const auto found = _controlTokens.find(token.Id);
        if (found == _controlTokens.end()) {
            SetModuleError(
                outError,
                "control.lease_already_released",
                "The typed Control token was already released or is stale.");
            return 0;
        }
        releasedInstance = std::move(found->second.LeaseInstance);
        _controlTokens.erase(found);
    } catch (...) {
        SetModuleError(
            outError,
            "control.lease_release_failed",
            "Core could not release the typed Control token.");
        return 0;
    }
    if (outError != nullptr) *outError = {};
    return 1;
}

std::uint32_t WorldManager::QueryControlOwner(
    abi::ControlAccessToken token,
    ModuleGenerationOwner* outOwner,
    abi::ModuleError* outError) noexcept {
    if (outOwner != nullptr) *outOwner = {};
    if (!token.IsValid() || token.Generation != _scopeProviderId ||
        outOwner == nullptr) {
        SetModuleError(
            outError,
            "control.access_token_invalid",
            "The typed Control token is invalid.");
        return 0;
    }
    try {
        std::scoped_lock lock(_controlAccessMutex);
        const auto found = _controlTokens.find(token.Id);
        if (found == _controlTokens.end()) {
            SetModuleError(
                outError,
                "control.access_token_invalid",
                "The typed Control token is stale or unknown.");
            return 0;
        }
        if (found->second.Kind == ControlTokenKind::Lease &&
            !ValidateCommandControl(found->second, &found->second.Execution)) {
            SetModuleError(outError, "control.location_execution_mismatch", "The Control lease is outside its original callback."); return 0;
        }
        *outOwner = found->second.ProviderOwner;
    } catch (...) {
        SetModuleError(
            outError,
            "control.access_owner_unavailable",
            "Core could not query the typed Control token owner.");
        return 0;
    }
    if (outError != nullptr) *outError = {};
    return 1;
}

void WorldManager::EndControlExecution(
    const abi::ExecutionContextIdentity* execution) noexcept {
    if (execution == nullptr || !execution->IsValid()) return;
    for (;;) {
        std::shared_ptr<void> releasedInstance;
        {
            std::scoped_lock lock(_controlAccessMutex);
            const auto found = std::find_if(
                _controlTokens.begin(),
                _controlTokens.end(),
                [&](const auto& entry) {
                    return entry.second.Kind == ControlTokenKind::Lease &&
                           entry.second.Execution == *execution;
                });
            if (found == _controlTokens.end()) return;
            releasedInstance = std::move(found->second.LeaseInstance);
            _controlTokens.erase(found);
        }
        releasedInstance.reset();
    }
}
} // namespace tye
