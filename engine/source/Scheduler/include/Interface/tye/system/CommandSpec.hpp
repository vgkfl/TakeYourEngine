#ifndef TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_SPEC_HPP
#define TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_SPEC_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <cstdint>
#include <string>
#include <vector>

#include <Scheduler/include/Interface/tye/system/CheckPoint.hpp>
#include <Scheduler/include/Interface/tye/system/ExecutionAffinity.hpp>

namespace tye {

enum class CommandDomain : std::uint8_t { Shared, Editor, Runtime };

struct CommandSpec final {
    std::string Name;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    std::vector<CheckPoint> Before;
    std::vector<CheckPoint> After;
};

struct CommandGroupSpec final {
    std::string Name;
    std::vector<CheckPoint> Before;
    std::vector<CheckPoint> After;
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_SPEC_HPP
