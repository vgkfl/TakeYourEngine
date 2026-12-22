#ifndef TYE_CORE_WORLD_MANAGER_CORE_WORLD_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_WORLD_HPP

// Internal kernel contract. This header is never installed for modules.

#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <WorldManager/include/coreOnly/tye/world/ValidationMode.hpp>
#include <WorldManager/include/coreOnly/tye/world/ContextEntry.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldState.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldModuleMode.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

namespace tye {

struct ModuleBindingLifetime final {
    std::shared_ptr<const void> Code;
    std::shared_ptr<const void> Metadata;
};

using ModuleCodeLifetimeMap = std::unordered_map<
    ModuleHandle,
    ModuleBindingLifetime,
    HandleHash<ModuleHandle>>;

struct WorldCommandPortDependency final {
    ModuleHandle FirstModule;
    TypeId FirstPort = 0;
    ModuleHandle SecondModule;
    TypeId SecondPort = 0;
    ModuleHandle ActivationModule;

    friend bool operator==(const WorldCommandPortDependency&,
                           const WorldCommandPortDependency&) = default;
};

struct World {
    std::string Name;
    WorldState State = WorldState::Running;
    ValidationMode Validation = ValidationMode::Debug;
    std::uint64_t PendingValidationEventCount = 0;
    WorldModuleMode ModuleMode = WorldModuleMode::Manual;
    std::unordered_map<
        ModuleHandle,
        ModuleGenerationOwner,
        HandleHash<ModuleHandle>> InstalledModules;
    ModuleCodeLifetimeMap InstalledModuleLifetimes;
    std::unordered_map<TypeId, ContextEntry> Locals;
    std::unordered_map<TypeId, SystemContextEntry> Systems;
    std::unique_ptr<WorldSystemHost> RootSystemHost;
    std::uint64_t BindingRevision = 1;
    std::uint64_t CodeRevision = 1;
    std::vector<WorldCommandPortDependency> CommandPortDependencies;
    std::unordered_set<TypeId> SelectedOptionalCommands;
    bool ActivationStaged = false;
};

static_assert(std::is_nothrow_move_constructible_v<World>);

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_WORLD_HPP
