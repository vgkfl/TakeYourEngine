#include "WorldManagerPrivate.hpp"

namespace tye {
Result<std::shared_ptr<const RuntimePlanSnapshot>>
WorldManager::BuildRuntimePlanSnapshot(std::uint64_t minimumGeneration, BudgetLedger* budget) {
    return BuildRuntimePlanSnapshotImpl(minimumGeneration, budget, CachePublication::Publish);
}

Result<std::shared_ptr<const RuntimePlanSnapshot>>
WorldManager::BuildRuntimePlanSnapshotImpl(std::uint64_t minimumGeneration, BudgetLedger* budget,
                                         CachePublication cachePublication, const CandidateControlView* view) {
    if (_nextRuntimePlanGeneration == 0)
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
            "world.plan_generation_exhausted", "World runtime plan generation is exhausted.");
    // Count actual attached source owners, including prepared launcher topology,
    // before allocating or compiling this candidate's units. Shared cached units
    // still participate; no second reservation is made for their existing storage.
    std::uint64_t planBytes = 0, planRecords = 0;
    BudgetLedger* sourceLedger = nullptr;
    for (const ISystemHost* current = &_staticRoot; current;
         current = SystemHostTopologyTransaction::NextProjected(_staticRoot, *current)) {
        const ModulePlanReservation* charge = CAbiPlanReservation(*current);
        if (charge) {
            const auto& state = charge->State();
            if ((sourceLedger && sourceLedger != state.Ledger) || (budget && budget != state.Ledger))
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "module.plan_budget_owner_mismatch", "A candidate cannot combine different Host budget owners.");
            sourceLedger = state.Ledger;
            if (planBytes > state.Policy.PlanCandidateBytes || planRecords > state.Policy.PlanCandidateRecords ||
                charge->Bytes() > state.Policy.PlanCandidateBytes - planBytes ||
                charge->Records() > state.Policy.PlanCandidateRecords - planRecords)
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "module.plan_candidate_capacity", "The candidate aggregate exceeds Host Plan capacity.");
            planBytes += charge->Bytes(); planRecords += charge->Records();
        }
    }
    // Reuse the admitted sources' original Host ledger when the internal
    // caller omitted the optional argument. Never compile this new path with
    // uncovered graph storage or a private fallback ledger.
    if (!budget && sourceLedger) budget = sourceLedger;
    struct StaticInstallation final {
        ModuleHandle Module;
        ModuleGenerationOwner Owner;
        std::vector<ISystemHost*> Hosts;
    };

    const auto addHost = [](StaticInstallation& installation,
                            ISystemHost* host) {
        if (host == nullptr ||
            std::find(
                installation.Hosts.begin(),
                installation.Hosts.end(),
                host) != installation.Hosts.end()) {
            return;
        }
        installation.Hosts.push_back(host);
    };
    auto worlds = GetActiveWorlds();
    std::sort(
        worlds.begin(), worlds.end(), [](WorldHandle left, WorldHandle right) {
            if (left.Index != right.Index) {
                return left.Index < right.Index;
            }
            return left.Generation < right.Generation;
        });
    std::unordered_set<const ISystemHost*> worldRoots;
    worldRoots.reserve(worlds.size());
    _worlds.ForEach([&](WorldHandle, const World& record) {
        if (record.RootSystemHost != nullptr) {
            worldRoots.insert(record.RootSystemHost.get());
        }
    });

    std::unordered_map<
        ModuleHandle,
        StaticInstallation,
        HandleHash<ModuleHandle>> staticInstallations;
    for (const auto& [module, generationOwner] : _staticModuleBindings) {
        if (generationOwner.IsValid()) {
            staticInstallations.try_emplace(
                module, StaticInstallation{module, generationOwner, {}});
        }
    }
    for (const auto& [type, entry] : _statics) {
        static_cast<void>(type);
        if (!entry.Owner.IsValid()) {
            continue;
        }
        auto& installation = staticInstallations.try_emplace(
            entry.Owner.Module,
            StaticInstallation{entry.Owner.Module, entry.Owner, {}}).first->second;
        static_cast<void>(installation);
    }
    for (const auto& [type, entry] : _staticSystems) {
        static_cast<void>(type);
        if (!entry.Owner.IsValid()) {
            continue;
        }
        auto& installation = staticInstallations.try_emplace(
            entry.Owner.Module,
            StaticInstallation{entry.Owner.Module, entry.Owner, {}}).first->second;
        static_cast<void>(installation);
    }
    std::vector<ISystemHost*> coreChildren;
    for (auto* host : _staticRoot.PlanChildren()) {
        if (host == nullptr || worldRoots.contains(host)) {
            continue;
        }
        const auto generationOwner = host->OwnerGeneration();
        const auto owner = generationOwner.Module;
        if (!generationOwner.IsValid()) {
            coreChildren.push_back(host);
            continue;
        }
        auto& installation = staticInstallations.try_emplace(
            owner,
            StaticInstallation{owner, generationOwner, {}}).first->second;
        if (installation.Owner != generationOwner) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                "world.static_generation_owner_ambiguous",
                "Static SystemHosts for one logical module reference multiple code generations.");
        }
        addHost(installation, host);
    }
    std::sort(
        coreChildren.begin(),
        coreChildren.end(),
        [](const auto* left, const auto* right) {
            return left->Id() < right->Id();
        });

    std::vector<StaticInstallation> orderedInstallations;
    orderedInstallations.reserve(staticInstallations.size());
    for (auto& [module, installation] : staticInstallations) {
        static_cast<void>(module);
        std::sort(
            installation.Hosts.begin(),
            installation.Hosts.end(),
            [](const auto* left, const auto* right) {
                return left->Id() < right->Id();
            });
        orderedInstallations.push_back(std::move(installation));
    }
    std::sort(
        orderedInstallations.begin(),
        orderedInstallations.end(),
        [](const auto& left, const auto& right) {
            if (left.Module.Index != right.Module.Index) {
                return left.Module.Index < right.Module.Index;
            }
            return left.Module.Generation < right.Module.Generation;
        });
    std::vector<ModuleGenerationOwner> staticCapabilityProviders;
    staticCapabilityProviders.reserve(orderedInstallations.size());
    for (const auto& installation : orderedInstallations) {
        staticCapabilityProviders.push_back(installation.Owner);
    }
    AppendCandidateControlOwners(staticCapabilityProviders, {}, view);
    // Static and Core translation both consume this normalized Host context.
    // Keep the outer unit cache aligned with the existing Host translation key.
    HostBuildContext staticProviderContext;
    auto staticProviderScope = staticProviderContext.SetCapabilityProviderScope(staticCapabilityProviders);
    if (!staticProviderScope) return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(staticProviderScope.GetError());
    const auto staticProviderFingerprint = staticProviderContext.CapabilityProviderScopeFingerprint();

    auto candidateCache = decltype(_planUnitCache){};
    candidateCache.reserve(
        worlds.size() + orderedInstallations.size() + 1);
    std::vector<std::shared_ptr<const RuntimePlanUnit>> units;
    units.reserve(worlds.size() + orderedInstallations.size() + 1);
    std::unordered_map<
        std::uint64_t,
        PlanUnitId> worldUnitsByObject;
    worldUnitsByObject.reserve(worlds.size());

    const auto retainUnit = [&](CachedPlanUnit cache)
        -> Result<void> {
        units.push_back(cache.Unit);
        candidateCache.emplace(cache.Unit->Id(), std::move(cache));
        return Result<void>::Success();
    };

    for (const auto world : worlds) {
        const auto* record = _worlds.Get(world);
        if (record == nullptr) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                "world.plan_unit_source_missing",
                "An active World disappeared while its runtime plan was being built.");
        }
        const auto id = PlanUnitOf(world);
        const auto version = PlanVersionOf(world);
        const auto cached = _planUnitCache.find(id);
        std::vector<ModuleGenerationOwner> publicationOwners;
        publicationOwners.reserve(
            record->InstalledModules.size() + _staticModuleBindings.size());
        for (const auto& [module, owner] : record->InstalledModules) {
            static_cast<void>(module);
            publicationOwners.push_back(owner);
        }
        for (const auto& [module, owner] : _staticModuleBindings) {
            static_cast<void>(module);
            publicationOwners.push_back(owner);
        }
        AppendCandidateControlOwners(publicationOwners, world, view);
        const auto cachedPublication =
            cached != _planUnitCache.end() && cached->second.Unit != nullptr
                ? std::optional<RuntimePlanPublicationMetadata>(
                      BuildPublicationMetadata(
                          RuntimePlanUnitScopeKind::World,
                          publicationOwners,
                          cached->second.Unit->Commands(), {}, world))
                : std::nullopt;
        CachedPlanUnit candidate;
        if (cached != _planUnitCache.end() &&
            cached->second.Version == version &&
            cached->second.Unit != nullptr &&
            cachedPublication &&
            cached->second.Unit->Publication() == *cachedPublication &&
            cached->second.Unit->Validation() ==
                (record->Validation == ValidationMode::Release
                     ? RuntimePlanValidationMode::Release
                     : record->Validation == ValidationMode::Debug
                           ? RuntimePlanValidationMode::Debug
                           : RuntimePlanValidationMode::Safe)) {
            candidate = cached->second;
        } else {
            auto unit = BuildWorldPlanUnitImpl(world, view);
            if (!unit) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(unit.GetError());
            }
            candidate = CachedPlanUnit{version, 0, unit.Value()};
        }
        auto retained = retainUnit(std::move(candidate));
        if (!retained) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(retained.GetError());
        }
        worldUnitsByObject.emplace(id.Object, id);
    }

    const auto appendHash = [](std::uint64_t& hash, std::uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    for (const auto& installation : orderedInstallations) {
        const auto id = StaticPlanUnitOf(installation.Module);
        std::uint64_t signature = 1469598103934665603ull;
        appendHash(signature, staticProviderFingerprint);
        appendHash(signature, id.Domain);
        appendHash(signature, id.Provider);
        appendHash(signature, id.Object);
        appendHash(signature, _staticRoot.CheckPointRevision());
        appendHash(signature, installation.Owner.Module.Index);
        appendHash(signature, installation.Owner.Module.Generation);
        appendHash(signature, installation.Owner.CodeGeneration);
        for (const auto* host : installation.Hosts) {
            if (host == nullptr || host->Parent() != &_staticRoot) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "world.static_plan_host_topology_invalid",
                    "A registered Static installation SystemHost is not attached directly to StaticSystemHost.");
            }
            appendHash(signature, host->Id());
            appendHash(signature, host->Revision());
            appendHash(signature, host->LocalRevision());
        }
        if (signature == 0) {
            signature = 1;
        }

        const auto cached = _planUnitCache.find(id);
        const std::array publicationOwners{installation.Owner};
        const auto cachedPublication =
            cached != _planUnitCache.end() && cached->second.Unit != nullptr
                ? std::optional<RuntimePlanPublicationMetadata>(
                      BuildPublicationMetadata(
                          RuntimePlanUnitScopeKind::Static,
                          publicationOwners,
                          cached->second.Unit->Commands(),
                          installation.Owner))
                : std::nullopt;
        CachedPlanUnit candidate;
        if (cached != _planUnitCache.end() &&
            cached->second.InputSignature == signature &&
            cached->second.Unit != nullptr && cachedPublication &&
            cached->second.Unit->Publication() == *cachedPublication) {
            candidate = cached->second;
        } else {
            if (cached != _planUnitCache.end() && cached->second.Unit &&
                !CanAddRevision(cached->second.Unit->Revision().Value, 1))
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "world.revision_exhausted", "The cached plan unit revision space is exhausted.");
            const PlanUnitRevision revision{
                cached != _planUnitCache.end() &&
                        cached->second.Unit != nullptr
                    ? NextRevision(cached->second.Unit->Revision().Value)
                    : 1};
            const ExecutionPlanVersion version{
                revision.Value,
                revision.Value,
                revision.Value,
            };
            auto sourceHost = id.Domain ^ id.Provider ^ id.Object;
            if (sourceHost == 0) {
                sourceHost = 1;
            }
            CommandPackageBuilder<SchedulerCommand> commands(
                sourceHost, revision.Value);
            for (const auto* host : installation.Hosts) {
                HostBuildContext context;
                if (view) view->Configure(context);
                auto providerScope = context.SetCapabilityProviderScope(
                    staticCapabilityProviders);
                if (!providerScope) {
                    return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(providerScope.GetError());
                }
                auto child = _staticRoot.BuildPlanChild(*host, context);
                if (!child) {
                    EmitPlanBuildDiagnostics(_events, context, host->Id(), {}, installation.Owner);
                    return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(child.GetError());
                }
                auto merged = commands.Merge(child.Value());
                if (!merged) {
                    return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(merged.GetError());
                }
            }
            auto package = std::move(commands).Finish();
            const std::array owners{installation.Owner};
            auto publication = BuildPublicationMetadata(
                RuntimePlanUnitScopeKind::Static,
                owners,
                package,
                installation.Owner);
            // Observe both inputs before their by-value parameters can move them.
            const auto fingerprint = MakePlanUnitFingerprint(
                id, revision, version, package, RuntimePlanValidationMode::Inherit, publication);
            auto unit = RuntimePlanUnit::Create(
                id,
                revision,
                fingerprint,
                version,
                std::nullopt,
                std::move(package),
                RuntimePlanValidationMode::Inherit,
                std::move(publication));
            if (!unit) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(unit.GetError());
            }
            candidate = CachedPlanUnit{
                version, signature, unit.Value()};
        }
        auto retained = retainUnit(std::move(candidate));
        if (!retained) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(retained.GetError());
        }
    }

    const auto coreId = StaticRootPlanUnit();
    std::uint64_t coreSignature = 1469598103934665603ull;
    appendHash(coreSignature, staticProviderFingerprint);
    appendHash(coreSignature, coreId.Domain);
    appendHash(coreSignature, coreId.Provider);
    appendHash(coreSignature, coreId.Object);
    appendHash(coreSignature, _staticRoot.LocalRevision());
    appendHash(coreSignature, _staticRoot.CheckPointRevision());
    for (const auto* host : coreChildren) {
        if (host == nullptr || host->Parent() != &_staticRoot) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                "world.static_core_host_topology_invalid",
                "An unowned Core SystemHost is not attached directly to StaticSystemHost.");
        }
        appendHash(coreSignature, host->Id());
        appendHash(coreSignature, host->Revision());
        appendHash(coreSignature, host->LocalRevision());
    }
    if (coreSignature == 0) {
        coreSignature = 1;
    }
    const auto cachedCore = _planUnitCache.find(coreId);
    const auto cachedCorePublication =
        cachedCore != _planUnitCache.end() &&
                cachedCore->second.Unit != nullptr
            ? std::optional<RuntimePlanPublicationMetadata>(
                  BuildPublicationMetadata(
                      RuntimePlanUnitScopeKind::Core,
                      {},
                      cachedCore->second.Unit->Commands()))
            : std::nullopt;
    CachedPlanUnit coreCandidate;
    if (cachedCore != _planUnitCache.end() &&
        cachedCore->second.InputSignature == coreSignature &&
        cachedCore->second.Unit != nullptr && cachedCorePublication &&
        cachedCore->second.Unit->Publication() == *cachedCorePublication) {
        coreCandidate = cachedCore->second;
    } else {
        if (cachedCore != _planUnitCache.end() && cachedCore->second.Unit &&
            !CanAddRevision(cachedCore->second.Unit->Revision().Value, 1))
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                "world.revision_exhausted", "The cached core plan revision space is exhausted.");
        const PlanUnitRevision revision{
            cachedCore != _planUnitCache.end() &&
                    cachedCore->second.Unit != nullptr
                ? NextRevision(cachedCore->second.Unit->Revision().Value)
                : 1};
        const ExecutionPlanVersion coreVersion{
            revision.Value,
            revision.Value,
            revision.Value,
        };
        HostBuildContext context;
        if (view) view->Configure(context);
        auto providerScope = context.SetCapabilityProviderScope(
            staticCapabilityProviders);
        if (!providerScope) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(providerScope.GetError());
        }
        auto local = _staticRoot.BuildCorePlan(context);
        if (!local) {
            EmitPlanBuildDiagnostics(_events, context, _staticRoot.Id());
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(local.GetError());
        }
        auto sourceHost = coreId.Domain ^ coreId.Provider ^ coreId.Object;
        if (sourceHost == 0) {
            sourceHost = 1;
        }
        CommandPackageBuilder<SchedulerCommand> commands(
            sourceHost, revision.Value);
        auto mergedLocal = commands.Merge(local.Value());
        if (!mergedLocal) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(mergedLocal.GetError());
        }
        for (const auto* host : coreChildren) {
            HostBuildContext childContext;
            if (view) view->Configure(childContext);
            auto childProviderScope =
                childContext.SetCapabilityProviderScope(
                    staticCapabilityProviders);
            if (!childProviderScope) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(childProviderScope.GetError());
            }
            auto child = _staticRoot.BuildPlanChild(
                *host, childContext);
            if (!child) {
                EmitPlanBuildDiagnostics(_events, childContext, host->Id());
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(child.GetError());
            }
            auto merged = commands.Merge(child.Value());
            if (!merged) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(merged.GetError());
            }
        }
        auto package = std::move(commands).Finish();
        auto publication = BuildPublicationMetadata(
            RuntimePlanUnitScopeKind::Core,
            {},
            package);
        const auto fingerprint = MakePlanUnitFingerprint(
            coreId, revision, coreVersion, package, RuntimePlanValidationMode::Inherit, publication);
        auto unit = RuntimePlanUnit::Create(
            coreId,
            revision,
            fingerprint,
            coreVersion,
            std::nullopt,
            std::move(package),
            RuntimePlanValidationMode::Inherit,
            std::move(publication));
        if (!unit) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(unit.GetError());
        }
        coreCandidate = CachedPlanUnit{
            coreVersion, coreSignature, unit.Value()};
    }
    auto retainedCore = retainUnit(std::move(coreCandidate));
    if (!retainedCore) {
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(retainedCore.GetError());
    }

    const auto worldAccessProvider = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(&_staticRoot.Context()));
    std::vector<RuntimePlanRelation> relations;
    for (const auto& unit : units) {
        for (const auto& access : unit->Commands().Accesses) {
            if (access.Key.Domain != WorldCommandAccessDomain ||
                access.Key.Provider != worldAccessProvider) {
                continue;
            }
            const auto target = worldUnitsByObject.find(access.Key.Object);
            if (target == worldUnitsByObject.end() ||
                target->second == unit->Id()) {
                continue;
            }
            relations.push_back(RuntimePlanRelation{
                unit->Id(),
                target->second,
                RuntimePlanRelationKind::PartitionCoupling,
            });
        }
    }

    struct HostPortEndpoint final {
        HostPortObjectBridge::Snapshot Value;
        PlanUnitId Unit;
    };
    std::vector<HostPortEndpoint> portEndpoints;
    const auto stagedWorldExcluded = [&](WorldHandle handle) {
        const auto* record = _worlds.Get(handle);
        return record && record->ActivationStaged &&
            std::find(worlds.begin(), worlds.end(), handle) == worlds.end();
    };
    const auto retainPortBridge = [&](const std::shared_ptr<void>& erased)
        -> Result<void> {
        if (!erased) return Result<void>::Success();
        auto bridge = std::static_pointer_cast<HostPortObjectBridge>(erased);
        auto snapshot = bridge->Capture();
        if (snapshot.Current == HostPortObjectBridge::State::Retired) {
            return Result<void>::Success();
        }
        // Staged World sources are deliberately absent from this candidate.
        // Their projected/Launcher bridges may already exist during Install,
        // but their connections enter the graph only with explicit activation.
        if (snapshot.ObjectScope == abi::ObjectScope::World && stagedWorldExcluded(snapshot.World))
            return Result<void>::Success();
        if ((!snapshot.AllowedPorts.empty() ||
             !snapshot.AllowedRequirements.empty()) &&
            snapshot.Host == nullptr) {
            return Result<void>::Failure(
                "host_port.system_host_missing",
                "An object declaring a Host Port contract did not expose a SystemHost.");
        }
        for (const auto& allowed : snapshot.AllowedPorts) {
            const auto found = std::find_if(
                snapshot.Registrations.begin(),
                snapshot.Registrations.end(),
                [&](const auto& value) {
                    return value.Descriptor.Port == allowed.Port;
                });
            if (found == snapshot.Registrations.end()) {
                return Result<void>::Failure(
                    "host_port.registration_missing",
                    "A module object did not register a declared Host Port.");
            }
        }
        for (const auto& required : snapshot.AllowedRequirements) {
            if (required.Policy != abi::LauncherBindingPolicy::Required) {
                continue;
            }
            const auto found = std::find_if(
                snapshot.Connections.begin(),
                snapshot.Connections.end(),
                [&](const auto& value) {
                    return value.Descriptor.Port == required.Port;
                });
            if (found == snapshot.Connections.end()) {
                return Result<void>::Failure(
                    "host_port.required_connection_missing",
                    "A module object did not connect a required Host Port.");
            }
        }
        const auto unit = snapshot.ObjectScope == abi::ObjectScope::World
                              ? PlanUnitOf(snapshot.World)
                              : StaticPlanUnitOf(snapshot.Owner.Module);
        if (!unit.IsValid()) {
            return Result<void>::Failure(
                "host_port.plan_scope_missing",
                "A Host Port endpoint has no active plan unit.");
        }
        portEndpoints.push_back(
            HostPortEndpoint{std::move(snapshot), unit});
        return Result<void>::Success();
    };
    const auto collectEntries = [&](const auto& entries) -> Result<void> {
        for (const auto& [type, entry] : entries) {
            static_cast<void>(type);
            if (_hostPortProjectionActive && entry.HostPorts &&
                _excludedHostPortBridges != nullptr &&
                std::find(
                    _excludedHostPortBridges->begin(),
                    _excludedHostPortBridges->end(),
                    entry.HostPorts.get()) != _excludedHostPortBridges->end()) {
                continue;
            }
            auto retained = retainPortBridge(entry.HostPorts);
            if (!retained) return retained;
        }
        return Result<void>::Success();
    };
    auto collected = collectEntries(_statics);
    if (!collected) {
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(collected.GetError());
    }
    collected = collectEntries(_staticSystems);
    if (!collected) {
        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(collected.GetError());
    }
    for (const auto world : worlds) {
        const auto* record = _worlds.Get(world);
        if (record == nullptr) continue;
        collected = collectEntries(record->Locals);
        if (!collected) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(collected.GetError());
        }
        collected = collectEntries(record->Systems);
        if (!collected) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(collected.GetError());
        }
    }
    const auto launcherInstanceExcluded = [&](const LauncherInstanceKey& key) {
        return _launcherState->ProjectionActive &&
               _launcherState->ExcludedInstances != nullptr &&
               std::find(
                   _launcherState->ExcludedInstances->begin(),
                   _launcherState->ExcludedInstances->end(),
                   key) != _launcherState->ExcludedInstances->end();
    };
    for (const auto& [key, launcher] : _launcherState->Instances) {
        if (launcherInstanceExcluded(key)) continue;
        collected = retainPortBridge(launcher.HostPorts);
        if (!collected) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(collected.GetError());
        }
    }
    for (const auto& projected : _projectedHostPorts) {
        collected = retainPortBridge(projected);
        if (!collected) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(collected.GetError());
        }
    }

    const auto unitIndex = [&](PlanUnitId id) -> std::optional<std::size_t> {
        for (std::size_t index = 0; index < units.size(); ++index) {
            if (units[index] != nullptr && units[index]->Id() == id) {
                return index;
            }
        }
        return std::nullopt;
    };
    const auto findExport = [](
                                const RuntimePlanUnit& unit,
                                const ISystemHost& host,
                                TypeId port) -> const CommandExport* {
        const auto source = SourceExportRoot(host);
        for (const auto& value : unit.Commands().Exports) {
            if (value.SourceHost == source && value.Port == port) {
                return &value;
            }
        }
        return nullptr;
    };
    std::vector<std::vector<RuntimePlanHostPortBinding>> unitPortBindings(
        units.size());
    std::vector<std::vector<CommandPackageEdge>> unitPortEdges(units.size());
    std::vector<std::vector<RuntimePlanLauncherBinding>>
        unitLauncherBindings(units.size());
    std::unordered_map<std::uint64_t, std::size_t> connectionCounts;
    for (const auto& consumer : portEndpoints) {
        for (const auto& connection : consumer.Value.Connections) {
            std::vector<const HostPortEndpoint*> providers;
            bool incompatibleProvider = false;
            for (const auto& provider : portEndpoints) {
                for (const auto& registration :
                     provider.Value.Registrations) {
                    const auto& offered = registration.Descriptor;
                    const auto& required = connection.Descriptor;
                    if (offered.Port != required.Port ||
                        offered.Scope != required.Scope ||
                        (required.Scope == abi::ObjectScope::World &&
                         provider.Value.World != connection.TargetWorld)) {
                        continue;
                    }
                    if (offered.ContractVersion != required.ContractVersion ||
                        offered.CommandFormatVersion !=
                            required.CommandFormatVersion ||
                        offered.ContractHash != required.ContractHash ||
                        offered.CommandFormatHash != required.CommandFormatHash) {
                        incompatibleProvider = true;
                        continue;
                    }
                    providers.push_back(&provider);
                }
            }
            if (providers.empty()) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    incompatibleProvider ? "host_port.contract_mismatch"
                                         : "host_port.provider_missing",
                    incompatibleProvider
                        ? "A generation-pinned Host Port provider has an incompatible contract or Command format."
                        : "No generation-pinned provider satisfies a Host Port connection.");
            }
            if (providers.size() != 1) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "host_port.provider_ambiguous",
                    "More than one generation-pinned provider satisfies a Host Port connection.");
            }
            const auto& provider = *providers.front();
            const auto providerUnit = unitIndex(provider.Unit);
            const auto consumerUnit = unitIndex(consumer.Unit);
            if (!providerUnit || !consumerUnit) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "host_port.plan_scope_missing",
                    "A Host Port connection references a plan unit outside the candidate snapshot.");
            }
            const auto registration = std::find_if(
                provider.Value.Registrations.begin(),
                provider.Value.Registrations.end(),
                [&](const auto& value) {
                    return value.Descriptor.Port ==
                           connection.Descriptor.Port;
                });
            if (registration == provider.Value.Registrations.end()) {
                std::terminate();
            }
            const auto encodedPort = EncodeIdentity(
                registration->Identity.Index,
                registration->Identity.Generation);
            const auto used = ++connectionCounts[encodedPort];
            if (registration->Descriptor.Multiplicity ==
                    abi::HostPortMultiplicity::Single &&
                used > 1) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "host_port.multiplicity_exceeded",
                    "A single-consumer Host Port has more than one connection.");
            }
            const auto* providerExport = findExport(
                *units[*providerUnit],
                *provider.Value.Host,
                connection.Descriptor.Port);
            if (providerExport == nullptr) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "host_port.provider_export_missing",
                    "The Host Port provider did not export its declared Command boundary.");
            }
            const auto* consumerExport = findExport(
                *units[*consumerUnit],
                *consumer.Value.Host,
                connection.Descriptor.Port);
            if (consumerExport == nullptr) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                    "host_port.consumer_export_missing",
                    "The Host Port consumer did not export the Command selected for upload.");
            }
            for (const auto dependency : consumerExport->Boundary.Exits) {
                for (const auto command : providerExport->Boundary.Entries) {
                    if (dependency == command) {
                        return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                            "host_port.upload_boundary_invalid",
                            "A Host Port upload cannot depend on the same execution node.");
                    }
                    unitPortEdges[*providerUnit].push_back(
                        CommandPackageEdge{
                            dependency,
                            command,
                            ExecutionEdgeKind::Dependency});
                }
            }
            std::uint64_t scopeRevision = 1469598103934665603ull;
            const auto appendScope = [&](std::uint64_t value) {
                scopeRevision ^= value;
                scopeRevision *= 1099511628211ull;
            };
            appendScope(units[*providerUnit]->Revision().Value);
            appendScope(units[*consumerUnit]->Revision().Value);
            appendScope(encodedPort);
            const auto encodedConnection = EncodeIdentity(
                connection.Identity.Index,
                connection.Identity.Generation);
            appendScope(encodedConnection);
            if (scopeRevision == 0) scopeRevision = 1;
            RuntimePlanHostPortBinding binding{
                encodedPort,
                encodedConnection,
                connection.Descriptor.Port,
                provider.Value.Owner,
                consumer.Value.Owner,
                provider.Unit,
                consumer.Unit,
                connection.Descriptor.ContractVersion,
                connection.Descriptor.CommandFormatVersion,
                connection.Descriptor.ContractHash,
                connection.Descriptor.CommandFormatHash,
                scopeRevision,
                provider.Value.CodeLifetime,
                consumer.Value.CodeLifetime,
            };
            unitPortBindings[*providerUnit].push_back(binding);
            if (*consumerUnit != *providerUnit) {
                unitPortBindings[*consumerUnit].push_back(binding);
                relations.push_back(RuntimePlanRelation{
                    consumer.Unit,
                    provider.Unit,
                    RuntimePlanRelationKind::Dependency});
            }
        }
    }

    const auto launcherBindingExcluded = [&](std::uint64_t identity) {
        return _launcherState->ProjectionActive &&
               _launcherState->ExcludedBindings != nullptr &&
               std::find(
                   _launcherState->ExcludedBindings->begin(),
                   _launcherState->ExcludedBindings->end(),
                   identity) != _launcherState->ExcludedBindings->end();
    };
    const auto retainLauncherBinding = [&](const LauncherBindingRecord& record)
        -> Result<void> {
        const auto& view = record.View;
        if (stagedWorldExcluded(view.World)) return Result<void>::Success();
        const auto encodedBinding = EncodeIdentity(
            view.Binding.Index, view.Binding.Generation);
        const auto encodedPort = EncodeIdentity(
            view.Port.Index, view.Port.Generation);
        const auto launcherUnit = unitIndex(record.LauncherUnit);
        const auto worldUnit = unitIndex(record.WorldUnit);
        if (encodedBinding == 0 || encodedPort == 0 || !launcherUnit ||
            !worldUnit || !record.CodeLifetime ||
            (view.State != abi::LauncherBindingState::Ready &&
             view.State != abi::LauncherBindingState::Active &&
             view.State != abi::LauncherBindingState::Paused)) {
            return Result<void>::Failure(
                "launcher.binding_plan_state_invalid",
                "A Launcher Binding cannot be represented in the candidate runtime plan.");
        }
        const auto provider = std::find_if(
            portEndpoints.begin(), portEndpoints.end(),
            [&](const auto& endpoint) {
                if (endpoint.Value.Owner != view.Owner ||
                    endpoint.Value.Object != view.Launcher ||
                    endpoint.Value.ObjectScope != abi::ObjectScope::Static ||
                    endpoint.Unit != record.LauncherUnit) {
                    return false;
                }
                return std::any_of(
                    endpoint.Value.Registrations.begin(),
                    endpoint.Value.Registrations.end(),
                    [&](const auto& registration) {
                        return registration.Identity == view.Port;
                    });
            });
        if (provider == portEndpoints.end()) {
            return Result<void>::Failure(
                "launcher.binding_port_invalid",
                "A Launcher Binding does not reference its exact-generation Launcher Host Port.");
        }
        const auto consumer = std::find_if(
            portEndpoints.begin(), portEndpoints.end(),
            [&](const auto& endpoint) {
                return endpoint.Value.Owner == view.Owner &&
                       endpoint.Value.World == view.World &&
                       endpoint.Value.Object == view.Control &&
                       endpoint.Value.ObjectScope == abi::ObjectScope::World &&
                       endpoint.Unit == record.WorldUnit;
            });
        if (consumer == portEndpoints.end()) {
            return Result<void>::Failure(
                "launcher.binding_control_invalid",
                "A Launcher Binding does not reference its exact-generation World Control.");
        }
        RuntimePlanLauncherBinding binding{
            encodedBinding,
            view.Revision,
            view.World,
            view.Launcher,
            view.Control,
            view.Owner,
            encodedPort,
            record.LauncherUnit,
            record.WorldUnit,
            view.Activation,
            record.CodeLifetime,
        };
        unitLauncherBindings[*launcherUnit].push_back(binding);
        if (*worldUnit != *launcherUnit) {
            unitLauncherBindings[*worldUnit].push_back(binding);
            relations.push_back(RuntimePlanRelation{
                record.WorldUnit,
                record.LauncherUnit,
                RuntimePlanRelationKind::PartitionCoupling});
        }
        return Result<void>::Success();
    };
    for (const auto& [identity, binding] : _launcherState->Bindings) {
        if (launcherBindingExcluded(identity)) continue;
        auto retained = retainLauncherBinding(binding);
        if (!retained) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(retained.GetError());
        }
    }
    if (_launcherState->ProjectionActive &&
        _launcherState->ProjectedBindings != nullptr) {
        for (const auto& [identity, binding] :
             *_launcherState->ProjectedBindings) {
            static_cast<void>(identity);
            auto retained = retainLauncherBinding(binding);
            if (!retained) {
                return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(retained.GetError());
            }
        }
    }

    for (std::size_t index = 0; index < units.size(); ++index) {
        if (unitPortBindings[index].empty() &&
            unitPortEdges[index].empty() &&
            unitLauncherBindings[index].empty()) {
            continue;
        }
        auto commands = units[index]->Commands();
        auto appended = AppendHostPortEdges(commands.Edges, unitPortEdges[index], budget,
            {MakeTypeId("tye.world.host_port_edge_index"), _scopeProviderId,
             std::max(_nextRuntimePlanGeneration, minimumGeneration)});
        if (!appended) return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(appended.GetError());
        auto publication = units[index]->Publication();
        publication.HostPorts.insert(
            publication.HostPorts.end(),
            unitPortBindings[index].begin(),
            unitPortBindings[index].end());
        publication.LauncherBindings.insert(
            publication.LauncherBindings.end(),
            unitLauncherBindings[index].begin(),
            unitLauncherBindings[index].end());
        const auto fingerprint = MakePlanUnitFingerprint(
            units[index]->Id(), units[index]->Revision(), units[index]->Version(),
            commands, units[index]->Validation(), publication);
        auto replacement = RuntimePlanUnit::Create(
            units[index]->Id(),
            units[index]->Revision(),
            fingerprint,
            units[index]->Version(),
            units[index]->PrimaryScope(),
            std::move(commands),
            units[index]->Validation(),
            std::move(publication));
        if (!replacement) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(replacement.GetError());
        }
        units[index] = replacement.Value();
        // Binding metadata and upload edges belong to this snapshot, not the
        // reusable source unit. Reusing a decorated unit would fail the next
        // base-publication comparison and spuriously advance Static revisions.
    }

    RuntimePlanSnapshotBuilder builder;
    for (const auto& unit : units) {
        auto added = builder.AddUnit(unit);
        if (!added) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(added.GetError());
        }
    }
    for (const auto relation : relations) {
        auto added = builder.AddRelation(relation);
        if (!added) {
            return Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(added.GetError());
        }
    }

    const auto generation = std::max(_nextRuntimePlanGeneration, minimumGeneration);
    if (PlanSnapshotFinishFailureForTesting.load(std::memory_order_acquire))
        throw std::bad_alloc{};
    auto snapshot = builder.Finish(
        generation,
        ExecutionPlanVersion{generation, generation, generation});
    if (!snapshot) {
        return snapshot;
    }
    // Candidate construction reads resident cache but never replaces it. The
    // returned immutable snapshot retains candidate units independently.
    if (cachePublication == CachePublication::Publish)
        _planUnitCache = std::move(candidateCache);
    // Successful candidate builds consume generations even when later cancelled.
    _nextRuntimePlanGeneration = generation == std::numeric_limits<std::uint64_t>::max()
        ? 0 : generation + 1;
    return snapshot;
}
} // namespace tye
