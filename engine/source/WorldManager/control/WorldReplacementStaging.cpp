#include "WorldReplacementStagingPrivate.hpp"

namespace tye {
Result<void> WorldManager::StageReplacement(
    WorldChangeCandidate::State& state,
    abi::ResourceHostApi resources,
    const ModuleDescriptorSnapshot& descriptor,
    const OwnedStateSnapshot& previousState,
    std::shared_ptr<const void> codeLifetime,
    std::shared_ptr<const ResourceConfigurationAuthority> configuration,
    std::span<const LocationQuiesceTarget> sources) {
    ReplacementStaging staging{*this, state, resources, descriptor, previousState,
        codeLifetime, configuration, sources, state.CandidateOwner};
    if (auto result = staging.ValidateInputs(); !result) return result;
    if (auto result = staging.ValidateInventory(); !result) return result;
    if (auto result = staging.CaptureExcludedHostPorts(); !result) return result;
    if (auto result = staging.ReserveLauncherTransaction(); !result) return result;
    if (auto result = staging.StageLaunchers(); !result) return result;
    if (auto result = staging.StageStaticControls(); !result) return result;
    if (auto result = staging.StageWorldControls(); !result) return result;
    if (auto result = staging.FinalizeLauncherBindings(); !result) return result;
    if (auto result = staging.BindControls(); !result) return result;
    if (auto result = staging.RestoreControls(); !result) return result;
    if (auto result = staging.StageSystems(); !result) return result;
    if (auto result = staging.ValidateComplete(); !result) return result;
    return PrepareCandidateTopology(state, codeLifetime);
}

auto WorldManager::ReplacementStaging::ValidateComplete() -> Result<void> {
    auto& stagedStatics = state.StagedStatics;
    auto& stagedWorlds = state.StagedWorlds;
    auto& stagedStaticSystems = state.StagedStaticSystems;
    bool incompleteWorld = false;
    for (std::size_t index = 0; index < stagedWorlds.size(); ++index) {
        const auto expectedControls =
            candidateWorldControlTypes.size() -
            optionalLauncherControlSkips[index];
        if (stagedWorlds[index].Controls.size() != expectedControls ||
            stagedWorlds[index].Systems.size() !=
                candidateSystemTypes.size()) {
            incompleteWorld = true;
            break;
        }
    }
    if ((previousState.HadStaticScope &&
         (stagedStatics.size() != candidateStaticControlTypes.size() ||
          stagedStaticSystems.size() != candidateSystemTypes.size())) ||
        incompleteWorld) {
        return Result<void>::Failure(
            "module.reload_incomplete_candidate_topology",
            "Not every candidate Context was staged for every captured World scope.");
    }

    if (consumedSourceCount != sources.size())
        return Result<void>::Failure("world.candidate_source_unused", "Every Source input must match an object required by the common installation inventory.");
    return Result<void>::Success();
}
} // namespace tye
