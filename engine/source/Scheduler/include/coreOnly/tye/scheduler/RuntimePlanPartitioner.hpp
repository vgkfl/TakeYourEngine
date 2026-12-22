#ifndef TYE_CORE_SCHEDULER_CORE_PLAN_RUNTIME_PLAN_PARTITIONER_HPP
#define TYE_CORE_SCHEDULER_CORE_PLAN_RUNTIME_PLAN_PARTITIONER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <vector>

#include <Executor/include/coreOnly/tye/execution/ExecutionPlan.hpp>

namespace tye {

struct RuntimePlanPartitionerConfig final {
    AmbiguousAccessPolicy AccessPolicy = AmbiguousAccessPolicy::Reject;
    std::uint64_t ExecutorContractVersion = 1;
    ExecutionMode Mode = ExecutionMode::Parallel;
};

class RuntimePlanPartitioner final {
public:
    static Result<std::vector<ExecutionPartitionPlan>> Build(
        const RuntimePlanSnapshot& snapshot,
        RuntimePlanPartitionerConfig config = {});
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_PLAN_RUNTIME_PLAN_PARTITIONER_HPP
