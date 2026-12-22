#ifndef TYE_CORE_SCHEDULER_CORE_PLAN_EXECUTION_AFFINITY_HPP
#define TYE_CORE_SCHEDULER_CORE_PLAN_EXECUTION_AFFINITY_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <cstdint>

namespace tye {

enum class ExecutionAffinity : std::uint8_t {
    AnyWorker,
    SchedulerThread,
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_PLAN_EXECUTION_AFFINITY_HPP
