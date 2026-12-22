#pragma once

#include "WorldManagerPrivate.hpp"

namespace tye {
// Stack-only staging context. All objects/reservations stay in the original
// candidate; input lifetimes are borrowed from StageReplacement's parameters.
// StageReplacement is the sole phase orchestrator and preserves their order.
struct WorldManager::ReplacementStaging final {
    WorldManager& manager;
    WorldChangeCandidate::State& state;
    abi::ResourceHostApi resources;
    const ModuleDescriptorSnapshot& descriptor;
    const OwnedStateSnapshot& previousState;
    const std::shared_ptr<const void>& codeLifetime;
    const std::shared_ptr<const ResourceConfigurationAuthority>& configuration;
    std::span<const LocationQuiesceTarget> sources;
    ModuleGenerationOwner ownerGeneration;
    bool ownerWideQuiescence = false;
    std::size_t consumedSourceCount = 0;
    std::unordered_set<TypeId> candidateWorldControlTypes{};
    std::unordered_set<TypeId> candidateStaticControlTypes{};
    std::unordered_set<TypeId> candidateSystemTypes{};
    std::vector<std::size_t> optionalLauncherControlSkips{};

    Result<void> ValidateInputs();
    Result<void> ValidateInventory();
    Result<void> CaptureExcludedHostPorts();
    Result<void> ReserveLauncherTransaction();
    Result<void> StageLaunchers();
    Result<void> StageStaticControls();
    Result<void> StageWorldControls();
    Result<void> FinalizeLauncherBindings();
    Result<void> BindControls();
    Result<void> RestoreControls();
    Result<void> StageSystems();
    Result<void> ValidateComplete();

    const LocationQuiesceTarget* sourceFor(WorldHandle, std::uint32_t, TypeId);
    Result<PreparedSourceObject> prepareSource(const LocationQuiesceTarget&,
        const std::vector<std::uint8_t>*, std::shared_ptr<void> ports = {},
        const abi::LauncherBindingContext* binding = nullptr);
    std::vector<ControlDescriptorSnapshot>::const_iterator findControl(TypeId);
    Result<void> stageSystem(WorldHandle, const SystemDescriptorSnapshot&,
        const std::vector<std::uint8_t>*, std::unordered_map<TypeId, ContextEntry>*,
        std::unordered_map<TypeId, SystemContextEntry>&);
};
} // namespace tye
