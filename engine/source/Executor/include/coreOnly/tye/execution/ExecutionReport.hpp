#ifndef TYE_CORE_EXECUTION_EXECUTION_REPORT_HPP
#define TYE_CORE_EXECUTION_EXECUTION_REPORT_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <optional>
#include <vector>

#include <Scheduler/include/Interface/tye/system/CommandResult.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerScope.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionPlan.hpp>

namespace tye {

enum class CommandSkipReason : std::uint8_t {
    DependencyFailed,
    ScopeNotRunnable,
    CoreStopped,
    TriggerWaiting,
    TriggerNotActivated,
};

enum class CommandExecutionIssueKind : std::uint8_t {
    Failed,
    Skipped,
    Waiting,
};

struct CommandExecutionIssue final {
    ExecutionNodeId Node;
    CommandExecutionIssueKind Kind = CommandExecutionIssueKind::Failed;
    CommandSkipReason SkipReason = CommandSkipReason::DependencyFailed;
    std::optional<SchedulerScopeId> BlockingScope;
    CommandResult Result;
    CommandScopeSet Scopes;
    ModuleGenerationOwner Owner;
};

// Fixed internal diagnostics only. None means no structural rejection was
// recorded; a callback may still have returned a fatal CommandResult.
enum class ExecutionStopReason : std::uint8_t {
    None,
    GraphUnavailable,
    OperationClaimRejected,
    PlanGenerationUnavailable,
    EmptyPartitions,
    NullPartition,
    PartitionGraphUnavailable,
    DuplicatePartition,
    PartitionClaimRejected,
    StrictScheduleUnavailable,
    StrictDispatchRejected,
    CallbackReentryRejected,
    ExecutionIdentityExhausted,
    EpochIdentityExhausted,
};

constexpr const char* ExecutionStopReasonName(ExecutionStopReason reason) noexcept {
    switch (reason) {
        case ExecutionStopReason::None: return "none";
        case ExecutionStopReason::GraphUnavailable: return "graph_unavailable";
        case ExecutionStopReason::OperationClaimRejected: return "operation_claim_rejected";
        case ExecutionStopReason::PlanGenerationUnavailable: return "plan_generation_unavailable";
        case ExecutionStopReason::EmptyPartitions: return "empty_partitions";
        case ExecutionStopReason::NullPartition: return "null_partition";
        case ExecutionStopReason::PartitionGraphUnavailable: return "partition_graph_unavailable";
        case ExecutionStopReason::DuplicatePartition: return "duplicate_partition";
        case ExecutionStopReason::PartitionClaimRejected: return "partition_claim_rejected";
        case ExecutionStopReason::StrictScheduleUnavailable: return "strict_schedule_unavailable";
        case ExecutionStopReason::StrictDispatchRejected: return "strict_dispatch_rejected";
        case ExecutionStopReason::CallbackReentryRejected: return "callback_reentry_rejected";
        case ExecutionStopReason::ExecutionIdentityExhausted: return "execution_identity_exhausted";
        case ExecutionStopReason::EpochIdentityExhausted: return "epoch_identity_exhausted";
    }
    return "unknown";
}

struct ExecutionReport {
    std::size_t Executed = 0;
    std::size_t Failed = 0;
    std::size_t Skipped = 0;
    std::size_t Waiting = 0;
    std::size_t MaxParallelWidth = 0;
    bool CoreFatal = false;
    bool ConcurrentOperationRejected = false;
    ExecutionStopReason StopReason = ExecutionStopReason::None;
    std::vector<CommandExecutionIssue> Issues;
    ExecutionMode Mode = ExecutionMode::Parallel;
    std::uint64_t OrderVersion = 0;
    std::uint64_t OrderFingerprint = 0;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTION_EXECUTION_REPORT_HPP
