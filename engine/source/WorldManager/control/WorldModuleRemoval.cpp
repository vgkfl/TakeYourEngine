#include "WorldManagerPrivate.hpp"

namespace tye {
Result<void> WorldManager::CommitLocalPairReplacementAtEpochBoundary(
    PreparedLocalPairReplacement& prepared) {
    auto* record = _worlds.Get(prepared.World);
    if (record == nullptr || prepared.Committed ||
        prepared.CandidateHost == nullptr) {
        return Result<void>::Failure(
            "world.prepared_pair_invalid_commit",
            "A local pair replacement can be committed only once to its active World.");
    }

    ISystemHost* residentHost = nullptr;
    ISystemHost* residentParent = nullptr;
    BoundaryContract residentBoundary;
    if (const auto oldSystem = record->Systems.find(prepared.SystemType);
        oldSystem != record->Systems.end()) {
        residentHost = EntrySystemHost(oldSystem->second);
        if (residentHost != nullptr) {
            const auto connection = residentHost->ConnectionSnapshot();
            residentParent = connection.Parent;
            residentBoundary = connection.Boundary;
            if (residentParent == nullptr) {
                return Result<void>::Failure(
                    "world.prepared_pair_resident_topology_missing",
                    "The resident SystemHost lost its parent before replacement.");
            }
            residentHost->Disconnect();
        }
    }
    if (!prepared.CandidateHost->CommitPreparedConnect(
            prepared.CandidateConnection)) {
        if (residentHost != nullptr) {
            auto restored = residentHost->Connect(
                *residentParent, residentBoundary);
            if (!restored) {
                std::terminate();
            }
        }
        return Result<void>::Failure(
            "world.prepared_pair_connection_superseded",
            "The staged SystemHost connection changed before publication.");
    }

    const auto restoreTopology = [&]() noexcept {
        if (_schedulerTopology.Cancel != nullptr) {
            _schedulerTopology.Cancel(_schedulerTopology.Context);
        }
        prepared.CandidateHost->Disconnect();
        if (residentHost != nullptr) {
            auto restored = residentHost->Connect(
                *residentParent,
                residentBoundary);
            if (!restored) {
                std::terminate();
            }
        }
        auto restaged = prepared.CandidateHost->PrepareConnect(
            *record->RootSystemHost,
            BoundaryContract::ScopedServices());
        if (!restaged) {
            std::terminate();
        }
        prepared.CandidateConnection = std::move(restaged).Value();
    };
    if (_schedulerTopology.Context != nullptr) {
        if (_schedulerTopology.Prepare == nullptr ||
            _schedulerTopology.Commit == nullptr ||
            _schedulerTopology.Cancel == nullptr) {
            restoreTopology();
            return Result<void>::Failure(
                "scheduler.topology_callbacks_incomplete",
                "Scheduler topology transaction callbacks are incomplete.");
        }
        auto topology = _schedulerTopology.Prepare(
            _schedulerTopology.Context);
        if (!topology) {
            restoreTopology();
            return topology;
        }
    }

    if (const auto oldSystem = record->Systems.find(prepared.SystemType);
        oldSystem != record->Systems.end()) {
        prepared.RetiredSystem = record->Systems.extract(oldSystem);
    }
    if (const auto oldControl = record->Locals.find(prepared.ControlType);
        oldControl != record->Locals.end()) {
        prepared.RetiredControl = record->Locals.extract(oldControl);
    }

    const auto metadata = RetainGenerationPlanMetadata(prepared.CandidateOwner);
    for (auto& [type, entry] : prepared.CandidateControls) {
        static_cast<void>(type);
        entry.GenerationMetadata = metadata;
    }
    for (auto& [type, entry] : prepared.CandidateSystems) {
        static_cast<void>(type);
        entry.GenerationMetadata = metadata;
    }
    record->Locals.insert(
        prepared.CandidateControls.extract(prepared.ControlType));
    record->Systems.insert(
        prepared.CandidateSystems.extract(prepared.SystemType));

    if (prepared.PreviousOwner.IsValid()) {
        const auto stillInstalled =
            std::any_of(
                record->Locals.begin(),
                record->Locals.end(),
                [&](const auto& item) {
                    return item.second.Owner == prepared.PreviousOwner;
                }) ||
            std::any_of(
                record->Systems.begin(),
                record->Systems.end(),
                [&](const auto& item) {
                    return item.second.Owner == prepared.PreviousOwner;
                });
        if (!stillInstalled) {
            prepared.RetiredModule = record->InstalledModules.extract(
                prepared.PreviousOwner.Module);
            prepared.RetiredBindingLifetime = record->InstalledModuleLifetimes.extract(
                prepared.PreviousOwner.Module);
        }
    }
    if (!record->InstalledModules.contains(
            prepared.CandidateOwner.Module)) {
        record->InstalledModules.insert(
            prepared.CandidateModules.extract(
                prepared.CandidateOwner.Module));
        auto lifetime = prepared.CandidateBindingLifetimes.extract(prepared.CandidateOwner.Module);
        if (lifetime.empty()) std::terminate();
        // Registration can also occur after this native pair was prepared.
        lifetime.mapped().Metadata = metadata;
        const auto inserted = record->InstalledModuleLifetimes.insert(std::move(lifetime));
        if (!inserted.inserted) std::terminate();
    }

    record->CodeRevision = NextRevision(record->CodeRevision);

    prepared.CandidateHost = nullptr;
    prepared.Committed = true;
    if (_schedulerTopology.Commit != nullptr) {
        _schedulerTopology.Commit(_schedulerTopology.Context);
    }
    return Result<void>::Success();
}

void WorldManager::CancelLocalPairReplacementAtEpochBoundary(
    PreparedLocalPairReplacement& prepared) noexcept {
    if (!prepared.Committed && prepared.CandidateHost != nullptr) {
        prepared.CandidateHost->CancelPreparedConnect(
            prepared.CandidateConnection);
        prepared.CandidateHost = nullptr;
    }
}

void WorldManager::RetireLocalPairReplacementAtEpochBoundary(
    PreparedLocalPairReplacement& prepared) noexcept {
    prepared.RetiredSystem = {};
    prepared.RetiredControl = {};
    prepared.RetiredModule = {};
    prepared.RetiredBindingLifetime = {};
    PruneGenerationPlanMetadata();
}

std::size_t WorldManager::RemoveLocalsOwnedBy(ModuleHandle owner) {
    std::size_t removed = 0;
    _worlds.ForEach([&](WorldHandle worldHandle, World& world) {
        for (auto iterator = world.Locals.begin();
             iterator != world.Locals.end();) {
            if (iterator->second.Owner.Module == owner) {
                if (HasCommittedInstanceQuiescence(
                        iterator->second.Owner, worldHandle, iterator->second.Value)) {
                    RetireControlEntryAtCommit(iterator->second);
                } else {
                    StopControlEntry(
                        iterator->second, _events, worldHandle);
                }
                iterator = world.Locals.erase(iterator);
                ++removed;
            } else {
                ++iterator;
            }
        }
    });
    return removed;
}

std::size_t WorldManager::RemoveStaticsOwnedBy(ModuleHandle owner) {
    std::size_t removed = 0;
    for (auto iterator = _statics.begin(); iterator != _statics.end();) {
        if (iterator->second.Owner.Module == owner) {
            if (HasCommittedInstanceQuiescence(iterator->second.Owner, {}, iterator->second.Value)) {
                RetireControlEntryAtCommit(iterator->second);
            } else {
                StopControlEntry(iterator->second, _events, {});
            }
            iterator = _statics.erase(iterator);
            ++removed;
        } else {
            ++iterator;
        }
    }
    return removed;
}

std::size_t WorldManager::RemoveSystemsOwnedBy(ModuleHandle owner) {
    std::size_t removed = 0;
    _worlds.ForEach([&](WorldHandle worldHandle, World& world) {
        for (auto iterator = world.Systems.begin();
             iterator != world.Systems.end();) {
            if (iterator->second.Owner.Module == owner) {
                if (HasCommittedInstanceQuiescence(
                        iterator->second.Owner, worldHandle, iterator->second.Value)) {
                    RetireSystemEntryAtCommit(iterator->second);
                } else {
                    StopSystemEntry(
                        iterator->second, _events, worldHandle);
                }
                iterator = world.Systems.erase(iterator);
                ++removed;
            } else {
                ++iterator;
            }
        }
    });
    for (auto iterator = _staticSystems.begin();
         iterator != _staticSystems.end();) {
        if (iterator->second.Owner.Module == owner) {
            if (HasCommittedInstanceQuiescence(iterator->second.Owner, {}, iterator->second.Value)) {
                RetireSystemEntryAtCommit(iterator->second);
            } else {
                StopSystemEntry(iterator->second, _events, {});
            }
            iterator = _staticSystems.erase(iterator);
            ++removed;
        } else {
            ++iterator;
        }
    }
    return removed;
}

Result<std::size_t> WorldManager::RemoveModuleFromWorldAtEpochBoundary(
    WorldHandle world,
    ModuleHandle owner) {
    auto* record = _worlds.Get(world);
    if (record == nullptr || record->State == WorldState::Destroying || !owner.IsValid()) {
        return Result<std::size_t>::Failure(
            "world.invalid_module_uninstall_target",
            "Module removal requires an active World and a valid module handle.");
    }

    const auto installedOwner = record->InstalledModules.find(owner);
    ModuleGenerationOwner generationOwner =
        installedOwner == record->InstalledModules.end()
            ? ModuleGenerationOwner{}
            : installedOwner->second;
    const auto matchesGeneration = [&](const auto& entries) {
        for (const auto& [type, entry] : entries) {
            static_cast<void>(type);
            if (entry.Owner.Module != owner) continue;
            if (!entry.Owner.IsValid()) return false;
            if (!generationOwner.IsValid()) generationOwner = entry.Owner;
            if (entry.Owner != generationOwner) return false;
        }
        return true;
    };
    if (!matchesGeneration(record->Locals) || !matchesGeneration(record->Systems))
        return Result<std::size_t>::Failure("world.module_generation_owner_mismatch",
            "World removal requires one exact generation for all participants.");

    WorldQuiesceTransaction transaction;
    if (generationOwner.IsValid()) {
        auto resumed = ResumeQuiescenceForRuntimeShutdown(generationOwner, world,
            "world.module_shutdown_retirement_blocked");
        if (!resumed) return Result<std::size_t>::Failure(resumed.GetError());
        for (const auto& [id, state] : _quiesceTransactions) {
            static_cast<void>(id);
            if (state && state->RuntimeShutdown && !state->RetirementPublished &&
                state->Covers == WorldQuiesceTransaction::State::Coverage::OwnerWorld &&
                state->Owner == generationOwner && state->World == world) {
                transaction = WorldQuiesceTransaction{state};
                break;
            }
        }
        if (!transaction.IsValid()) {
            auto prepared = PrepareInstanceQuiescenceImpl(generationOwner, world,
                abi::ObjectQuiesceReason::Stop, ObjectQuiesceSelection::OwnerWorld, 0, true);
            if (!prepared) return Result<std::size_t>::Failure(prepared.GetError());
            transaction = std::move(prepared).Value();
        }
        if (transaction.Phase() != WorldQuiescePhase::CommittedRetiring) {
            auto committed = CommitInstanceQuiescence(transaction);
            if (!committed) return Result<std::size_t>::Failure(committed.GetError());
            if (committed.Value().HasBlockers()) return Result<std::size_t>::Failure(
                "world.module_shutdown_retirement_blocked",
                "World module removal retains its transaction until all Quiesce participants Commit.");
        }
    }
    bool ownerRemainsInstalled =
        generationOwner.IsValid() && HasStaticModuleBinding(generationOwner);
    _worlds.ForEach([&](WorldHandle handle, const World& candidate) {
        if (handle == world) return;
        const auto found = candidate.InstalledModules.find(owner);
        if (found != candidate.InstalledModules.end() &&
            found->second == generationOwner) {
            ownerRemainsInstalled = true;
        }
    });

    std::size_t removed = 0;
    for (auto iterator = record->Systems.begin();
         iterator != record->Systems.end();) {
        if (iterator->second.Owner.Module == owner) {
            RetireSystemEntryAtCommit(iterator->second);
            iterator = record->Systems.erase(iterator);
            ++removed;
        } else {
            ++iterator;
        }
    }
    for (auto iterator = record->Locals.begin();
         iterator != record->Locals.end();) {
        if (iterator->second.Owner.Module == owner) {
            RetireControlEntryAtCommit(iterator->second);
            iterator = record->Locals.erase(iterator);
            ++removed;
        } else {
            ++iterator;
        }
    }
    for (auto iterator = _launcherState->Bindings.begin();
         iterator != _launcherState->Bindings.end();) {
        if (iterator->second.View.World == world &&
            iterator->second.View.Owner == generationOwner) {
            iterator = _launcherState->Bindings.erase(iterator);
        } else {
            ++iterator;
        }
    }
    for (auto iterator = _launcherState->Instances.begin();
         iterator != _launcherState->Instances.end();) {
        if (iterator->first.Owner != generationOwner ||
            RetainLauncherInstanceAfterScopeRemoval(
                iterator->first,
                iterator->second,
                _launcherState->Bindings,
                ownerRemainsInstalled,
                world)) {
            ++iterator;
            continue;
        }
        if (iterator->second.Host != nullptr) {
            iterator->second.Host->Disconnect();
        }
        RetireAccessSession(iterator->second.AbiHostServices);
        iterator = _launcherState->Instances.erase(iterator);
    }
    record->InstalledModules.erase(owner);
    record->InstalledModuleLifetimes.erase(owner);
    record->BindingRevision = NextRevision(record->BindingRevision);
    RetireInstanceQuiescence(transaction);
    RetireShutdownQuiescence();
    _planUnitCache.clear();
    return Result<std::size_t>::Success(removed);
}

Result<std::size_t> WorldManager::RemoveStaticModuleAtEpochBoundary(
    ModuleHandle owner, std::uint64_t waitDeadlineNs) {
    const auto staticBinding = _staticModuleBindings.find(owner);
    ModuleGenerationOwner generationOwner =
        staticBinding == _staticModuleBindings.end()
            ? ModuleGenerationOwner{}
            : staticBinding->second;
    const auto matchesGeneration = [&](const auto& entries) {
        for (const auto& [type, entry] : entries) {
            if (entry.Owner.Module != owner) continue;
            if (!generationOwner.IsValid()) generationOwner = entry.Owner;
            if (entry.Owner != generationOwner) return false;
        }
        return true;
    };
    if (!matchesGeneration(_statics) || !matchesGeneration(_staticSystems)) {
        return Result<std::size_t>::Failure(
            "world.static_generation_owner_mismatch",
            "Static removal requires one exact generation for all participants.");
    }
    auto resumed = ResumeQuiescenceForRuntimeShutdown(generationOwner, {}, "world.static_shutdown_retirement_blocked");
    if (!resumed) return Result<std::size_t>::Failure(resumed.GetError());
    bool ownerRemainsInstalled = false;
    _worlds.ForEach([&](WorldHandle, const World& world) {
        const auto found = world.InstalledModules.find(owner);
        if (found != world.InstalledModules.end() &&
            found->second == generationOwner) {
            ownerRemainsInstalled = true;
        }
    });
    WorldQuiesceTransaction transaction;
    for (const auto& [id, state] : _quiesceTransactions) {
        if (state != nullptr && state->RuntimeShutdown && !state->RetirementPublished &&
            state->Covers == WorldQuiesceTransaction::State::Coverage::OwnerStatic && state->Owner == generationOwner) {
            transaction = WorldQuiesceTransaction{state};
            break;
        }
    }
    if (generationOwner.IsValid()) {
        if (!transaction.IsValid()) {
            auto prepared = PrepareInstanceQuiescenceImpl(generationOwner, {},
                abi::ObjectQuiesceReason::Stop, ObjectQuiesceSelection::OwnerStatic, waitDeadlineNs, true);
            if (!prepared) {
                return Result<std::size_t>::Failure(prepared.GetError());
            }
            transaction = std::move(prepared).Value();
        }
        if (transaction.Phase() != WorldQuiescePhase::CommittedRetiring) {
            const auto committed = CommitInstanceQuiescence(transaction);
            if (!committed) {
                return Result<std::size_t>::Failure(committed.GetError());
            }
            if (committed.Value().HasBlockers()) {
                return Result<std::size_t>::Failure(
                    "world.static_shutdown_retirement_blocked",
                    "Static removal retains its transaction until all Quiesce participants Commit.");
            }
        }
    }

    std::size_t removed = 0;
    for (auto iterator = _staticSystems.begin();
         iterator != _staticSystems.end();) {
        if (iterator->second.Owner.Module == owner) {
            RetireSystemEntryAtCommit(iterator->second);
            iterator = _staticSystems.erase(iterator);
            ++removed;
        } else {
            ++iterator;
        }
    }
    for (auto iterator = _statics.begin(); iterator != _statics.end();) {
        if (iterator->second.Owner.Module == owner) {
            RetireControlEntryAtCommit(iterator->second);
            iterator = _statics.erase(iterator);
            ++removed;
        } else {
            ++iterator;
        }
    }
    for (auto iterator = _launcherState->Instances.begin();
         iterator != _launcherState->Instances.end();) {
        if (iterator->first.Owner != generationOwner ||
            RetainLauncherInstanceAfterScopeRemoval(
                iterator->first,
                iterator->second,
                _launcherState->Bindings,
                ownerRemainsInstalled)) {
            ++iterator;
            continue;
        }
        if (iterator->second.Host != nullptr) {
            iterator->second.Host->Disconnect();
        }
        RetireAccessSession(iterator->second.AbiHostServices);
        iterator = _launcherState->Instances.erase(iterator);
    }
    _staticModuleBindings.erase(owner);
    _staticModuleLifetimes.erase(owner);
    RetireInstanceQuiescence(transaction);
    RetireShutdownQuiescence();
    _planUnitCache.clear();
    return Result<std::size_t>::Success(removed);
}
} // namespace tye
