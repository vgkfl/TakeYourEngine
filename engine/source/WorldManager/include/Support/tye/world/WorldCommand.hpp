#ifndef TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_HPP

// Public WorldManager contract, aggregated by TYE::ModuleSdk.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <Scheduler/include/Interface/tye/system/SchedulerCommand.hpp>

namespace tye {

struct WorldCommand final {
    static constexpr const char* TyeStableTypeName =
        "tye.world.command";
    static constexpr std::uint32_t TyeCommandFormatVersion = 2;
    static constexpr std::uint64_t TyeCommandFormatHash =
        0x4b934f1816fc020aull;

    std::string Name;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    CommandScopeSet Scopes;
    ModuleGenerationOwner Owner;
    std::shared_ptr<void> Instance;
    std::shared_ptr<const CommandContextTable> Contexts;
    SchedulerCommandInvoke Invoke = nullptr;
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_HPP
