#ifndef TYE_CORE_SCHEDULER_CORE_COMMAND_SCHEDULER_COMMAND_HPP
#define TYE_CORE_SCHEDULER_CORE_COMMAND_SCHEDULER_COMMAND_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include <Scheduler/include/Interface/tye/system/CommandResult.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <Scheduler/include/Interface/tye/system/ExecutionAffinity.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

namespace tye {

using SchedulerCommandInvoke = CommandResult (*)(
    void*, CommandRunContext&) noexcept;

struct SchedulerCommand final {
    static constexpr const char* TyeStableTypeName =
        "tye.scheduler.command";
    static constexpr std::uint32_t TyeCommandFormatVersion = 2;
    static constexpr std::uint64_t TyeCommandFormatHash =
        0xd3b6f366cab9f47dull;

    std::string Name;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    CommandScopeSet Scopes;
    ModuleGenerationOwner Owner;
    std::shared_ptr<void> Instance;
    std::shared_ptr<const CommandContextTable> Contexts;
    SchedulerCommandInvoke Invoke = nullptr;
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_COMMAND_SCHEDULER_COMMAND_HPP
