#include <Executor/include/coreOnly/tye/executor/AsyncCAbiValidation.hpp>

#include <algorithm>
#include <iterator>
#include <limits>

namespace tye::detail {
namespace {

template <typename T>
bool CompleteRecord(const T* value) noexcept {
    return value != nullptr && value->StructSize >= sizeof(T);
}

template <typename T, std::size_t Size>
bool AllZero(const T (&values)[Size]) noexcept {
    return std::all_of(
        std::begin(values), std::end(values),
        [](const auto value) { return value == 0; });
}

Result<void> Invalid(const char* code, const char* message) noexcept {
    return Result<void>::Failure(code, message);
}

}  // namespace

Result<std::size_t> AsyncCAbiValidator::Budget(std::uint64_t bytes) noexcept {
    if (bytes > std::numeric_limits<std::size_t>::max()) {
        return Result<std::size_t>::Failure(
            "async.c_abi_budget_invalid",
            "The ABI byte budget is not representable by this Host.");
    }
    return Result<std::size_t>::Success(static_cast<std::size_t>(bytes));
}

bool AsyncCAbiValidator::IsNull(TyeAbiOpaqueHandle handle) noexcept {
    return handle.Index == 0 && handle.Generation == 0 && handle.Provider == 0;
}

bool AsyncCAbiValidator::IsValid(TyeAbiOpaqueHandle handle) noexcept {
    return handle.Index != std::numeric_limits<std::uint32_t>::max() &&
           handle.Generation != 0 && handle.Provider != 0;
}

Result<void> AsyncCAbiValidator::Execution(
    const AsyncCommandInvocationBinding& binding,
    const TyeAbiExecutionIdentity& execution) noexcept {
    const auto expectedScopeKind = [&]() noexcept -> std::uint32_t {
        switch (binding.World.Kind) {
            case AsyncScopeKind::World: return TYE_ABI_ASYNC_SCOPE_WORLD;
            case AsyncScopeKind::Static: return TYE_ABI_ASYNC_SCOPE_STATIC;
            case AsyncScopeKind::Core: return TYE_ABI_ASYNC_SCOPE_CORE;
            case AsyncScopeKind::Invalid: return TYE_ABI_ASYNC_SCOPE_INVALID;
        }
        return TYE_ABI_ASYNC_SCOPE_INVALID;
    }();
    const bool legacyWorldMatches =
        binding.World.Kind == AsyncScopeKind::World
            ? execution.World.Index == binding.World.Identity &&
                execution.World.Generation == binding.World.Generation
            : execution.World.Index == 0 && execution.World.Generation == 0;
    if (binding.ExecutionSet == 0 || binding.PlanGeneration == 0 ||
        binding.Partition == 0 || binding.Epoch == 0 ||
        !binding.Node.Origin.IsValid() || !binding.Owner.IsValid() ||
        !binding.World.IsValid() ||
        execution.ExecutionSet != binding.ExecutionSet ||
        execution.PlanGeneration != binding.PlanGeneration ||
        execution.Partition != binding.Partition ||
        execution.Epoch != binding.Epoch ||
        execution.CommandHost != binding.Node.Origin.Host ||
        execution.CommandSlot != binding.Node.Origin.Slot ||
        execution.CommandGeneration != binding.Node.Origin.Generation ||
        execution.Owner.Module.Index != binding.Owner.Module.Index ||
        execution.Owner.Module.Generation != binding.Owner.Module.Generation ||
        execution.Owner.CodeGeneration != binding.Owner.CodeGeneration ||
        !legacyWorldMatches ||
        execution.AsyncScope.Kind != expectedScopeKind ||
        execution.AsyncScope.Reserved0 != 0 ||
        execution.AsyncScope.Identity != binding.World.Identity ||
        execution.AsyncScope.Generation != binding.World.Generation ||
        !AllZero(execution.AsyncScope.Reserved)) {
        return Invalid(
            "async.c_abi_execution_mismatch",
            "The ABI execution identity does not match the active callback.");
    }
    return Result<void>::Success();
}

Result<ValidatedCAbiWorkRequest> AsyncCAbiValidator::WorkRequest(
    const TyeAbiAsyncWorkRequest* request) noexcept {
    if (!CompleteRecord(request)) {
        return Result<ValidatedCAbiWorkRequest>::Failure(
            "async.c_abi_struct_invalid",
            "The ABI WorkRequest record is incomplete.");
    }
    if (request->Reserved0 != 0 || !AllZero(request->Reserved)) {
        return Result<ValidatedCAbiWorkRequest>::Failure(
            "async.c_abi_reserved_nonzero",
            "The ABI WorkRequest contains non-zero Reserved fields.");
    }
    if (request->Kind != TYE_ABI_ASYNC_WORK_CPU &&
        request->Kind != TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION) {
        return Result<ValidatedCAbiWorkRequest>::Failure(
            "async.c_abi_enum_invalid",
            "The ABI WorkRequest contains an unknown WorkKind.");
    }
    if (request->DrainBeforeCommit > 1) {
        return Result<ValidatedCAbiWorkRequest>::Failure(
            "async.c_abi_boolean_invalid",
            "The ABI WorkRequest boolean must be zero or one.");
    }
    auto budget = Budget(request->BudgetBytes);
    if (!budget) {
        return Result<ValidatedCAbiWorkRequest>::Failure(budget.GetError());
    }
    return Result<ValidatedCAbiWorkRequest>::Success(
        ValidatedCAbiWorkRequest{
            request->Kind == TYE_ABI_ASYNC_WORK_CPU
                ? AsyncWorkKind::Cpu
                : AsyncWorkKind::ExternalCompletion,
            budget.Value(),
            request->DrainBeforeCommit == 1});
}

Result<std::size_t> AsyncCAbiValidator::LocalStateRequest(
    const AsyncCommandInvocationBinding& binding,
    const TyeAbiAsyncLocalStateRequest* request) noexcept {
    if (!CompleteRecord(request)) {
        return Result<std::size_t>::Failure(
            "async.c_abi_struct_invalid",
            "The ABI LocalState request is incomplete.");
    }
    if (request->Reserved0 != 0 || !AllZero(request->Reserved)) {
        return Result<std::size_t>::Failure(
            "async.c_abi_reserved_nonzero",
            "The ABI LocalState request contains non-zero Reserved fields.");
    }
    if (request->StateType == 0) {
        return Result<std::size_t>::Failure(
            "async.c_abi_type_invalid",
            "The ABI LocalState request requires a non-zero StateType.");
    }
    auto execution = Execution(binding, request->Execution);
    if (!execution) {
        return Result<std::size_t>::Failure(execution.GetError());
    }
    return Budget(request->BudgetBytes);
}

Result<AsyncAccessPartition> AsyncCAbiValidator::AccessPartition(
    const TyeAbiAsyncAccessPartition& source) noexcept {
    if (source.StructSize < sizeof(source)) {
        return Result<AsyncAccessPartition>::Failure(
            "async.c_abi_struct_invalid",
            "The ABI access partition record is incomplete.");
    }
    if (!AllZero(source.Reserved)) {
        return Result<AsyncAccessPartition>::Failure(
            "async.c_abi_reserved_nonzero",
            "The ABI access partition contains non-zero Reserved fields.");
    }
    if (source.Mode != TYE_ABI_ACCESS_READ &&
        source.Mode != TYE_ABI_ACCESS_WRITE) {
        return Result<AsyncAccessPartition>::Failure(
            "async.c_abi_enum_invalid",
            "The ABI access partition contains an unknown access mode.");
    }
    AsyncAccessPartition translated{
        CommandAccessKey{
            source.Domain, source.Provider, source.Object, source.Type},
        source.Mode == TYE_ABI_ACCESS_WRITE
            ? CommandAccessMode::Write
            : CommandAccessMode::Read,
        source.Begin,
        source.End};
    if (!translated.IsValid()) {
        return Result<AsyncAccessPartition>::Failure(
            "async.c_abi_access_invalid",
            "The ABI access partition requires a valid key and bounded range.");
    }
    return Result<AsyncAccessPartition>::Success(translated);
}

Result<std::vector<AsyncAccessPartition>> AsyncCAbiValidator::AccessTable(
    const TyeAbiAsyncAccessPartition* partitions,
    std::uint32_t count) noexcept {
    if (partitions == nullptr || count == 0 ||
        count > TYE_ABI_ASYNC_ACCESS_PARTITION_LIMIT) {
        return Result<std::vector<AsyncAccessPartition>>::Failure(
            "async.c_abi_access_table_invalid",
            "The ABI access table is empty or exceeds the Host limit.");
    }
    try {
        std::vector<AsyncAccessPartition> translated;
        translated.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            auto partition = AccessPartition(partitions[index]);
            if (!partition) {
                return Result<std::vector<AsyncAccessPartition>>::Failure(partition.GetError());
            }
            translated.push_back(partition.Value());
        }
        return Result<std::vector<AsyncAccessPartition>>::Success(
            std::move(translated));
    } catch (...) {
        return Result<std::vector<AsyncAccessPartition>>::Failure(
            "async.c_abi_access_allocation_failed",
            "The Host could not retain the bounded ABI access table.");
    }
}

Result<ValidatedCAbiTaskGroupRequest> AsyncCAbiValidator::TaskGroupRequest(
    const AsyncCommandInvocationBinding& binding,
    const TyeAbiAsyncTaskGroupRequest* request) noexcept {
    if (!CompleteRecord(request)) {
        return Result<ValidatedCAbiTaskGroupRequest>::Failure(
            "async.c_abi_struct_invalid",
            "The ABI TaskGroup request is incomplete.");
    }
    if (request->Reserved0 != 0 || request->Reserved1 != 0 ||
        !AllZero(request->Reserved)) {
        return Result<ValidatedCAbiTaskGroupRequest>::Failure(
            "async.c_abi_reserved_nonzero",
            "The ABI TaskGroup request contains non-zero Reserved fields.");
    }
    auto execution = Execution(binding, request->Execution);
    if (!execution) {
        return Result<ValidatedCAbiTaskGroupRequest>::Failure(execution.GetError());
    }
    if ((!IsNull(request->ParentWork) && !IsValid(request->ParentWork)) ||
        (!IsNull(request->ParentGroup) && !IsValid(request->ParentGroup))) {
        return Result<ValidatedCAbiTaskGroupRequest>::Failure(
            "async.c_abi_handle_invalid",
            "A TaskGroup parent handle must be null or fully valid.");
    }
    auto budget = Budget(request->BudgetBytes);
    if (!budget) {
        return Result<ValidatedCAbiTaskGroupRequest>::Failure(budget.GetError());
    }
    auto access = AccessTable(request->ParentAccess, request->ParentAccessCount);
    if (!access) {
        return Result<ValidatedCAbiTaskGroupRequest>::Failure(access.GetError());
    }
    return Result<ValidatedCAbiTaskGroupRequest>::Success(
        ValidatedCAbiTaskGroupRequest{
            std::move(access).Value(), budget.Value()});
}

Result<ValidatedCAbiTaskRequest> AsyncCAbiValidator::TaskRequest(
    const TyeAbiAsyncTaskRequest* request) noexcept {
    if (!CompleteRecord(request) || request->Invoke == nullptr) {
        return Result<ValidatedCAbiTaskRequest>::Failure(
            "async.c_abi_struct_invalid",
            "The ABI Task request is incomplete.");
    }
    if (request->Reserved0 != 0 || !AllZero(request->Reserved)) {
        return Result<ValidatedCAbiTaskRequest>::Failure(
            "async.c_abi_reserved_nonzero",
            "The ABI Task request contains non-zero Reserved fields.");
    }
    if ((request->Flags & ~TYE_ABI_ASYNC_TASK_FLAG_ALL) != 0) {
        return Result<ValidatedCAbiTaskRequest>::Failure(
            "async.c_abi_flags_invalid",
            "The ABI Task request contains unknown flag bits.");
    }
    auto budget = Budget(request->BudgetBytes);
    if (!budget) {
        return Result<ValidatedCAbiTaskRequest>::Failure(budget.GetError());
    }
    auto access = AccessTable(request->Access, request->AccessCount);
    if (!access) {
        return Result<ValidatedCAbiTaskRequest>::Failure(access.GetError());
    }
    return Result<ValidatedCAbiTaskRequest>::Success(
        ValidatedCAbiTaskRequest{
            std::move(access).Value(),
            budget.Value(),
            (request->Flags & TYE_ABI_ASYNC_TASK_FLAG_SCHEDULER_THREAD) != 0});
}

Result<AsyncTriggerClaim> AsyncCAbiValidator::TriggerClaim(
    const TyeAbiAsyncTriggerClaim& claim) noexcept {
    if (!IsValid(claim.Trigger) || claim.TargetHost == 0 ||
        claim.TargetSlot == std::numeric_limits<std::uint32_t>::max() ||
        claim.TargetGeneration == 0 || claim.Sequence == 0 ||
        claim.ClaimRevision == 0) {
        return Result<AsyncTriggerClaim>::Failure(
            "async.c_abi_trigger_claim_invalid",
            "The ABI TriggerClaim contains an invalid handle, target, sequence, or revision.");
    }
    return Result<AsyncTriggerClaim>::Success(
        AsyncTriggerClaim{
            AsyncTriggerBindingHandle{
                claim.Trigger.Index,
                claim.Trigger.Generation,
                claim.Trigger.Provider},
            ExecutionNodeId{LogicalCommandId{
                claim.TargetHost,
                claim.TargetSlot,
                claim.TargetGeneration}, 0},
            claim.Sequence,
            claim.ClaimRevision});
}

Result<AsyncCancelReason> AsyncCAbiValidator::CancelReason(
    std::uint32_t reason) noexcept {
    switch (reason) {
        case TYE_ABI_ASYNC_CANCEL_EXPLICIT:
            return Result<AsyncCancelReason>::Success(
                AsyncCancelReason::Explicit);
        case TYE_ABI_ASYNC_CANCEL_QUIESCE:
            return Result<AsyncCancelReason>::Success(
                AsyncCancelReason::Quiesce);
        case TYE_ABI_ASYNC_CANCEL_STOP:
            return Result<AsyncCancelReason>::Success(AsyncCancelReason::Stop);
        case TYE_ABI_ASYNC_CANCEL_WORLD_DESTROY:
            return Result<AsyncCancelReason>::Success(
                AsyncCancelReason::WorldDestroy);
        case TYE_ABI_ASYNC_CANCEL_DEADLINE:
            return Result<AsyncCancelReason>::Success(
                AsyncCancelReason::Deadline);
        case TYE_ABI_ASYNC_CANCEL_NO_PROGRESS:
            return Result<AsyncCancelReason>::Success(
                AsyncCancelReason::NoProgress);
        default:
            return Result<AsyncCancelReason>::Failure(
                "async.c_abi_enum_invalid",
                "The ABI cancellation request contains an unknown reason.");
    }
}

Result<void> AsyncCAbiValidator::ResultBorrow(
    const AsyncCommandInvocationBinding& binding,
    TyeAbiOpaqueHandle result,
    const TyeAbiExecutionIdentity* execution,
    const TyeAbiAsyncResultView* output) noexcept {
    if (!IsValid(result) || execution == nullptr || !OutputRecord(output)) {
        return Invalid(
            "async.c_abi_result_borrow_invalid",
            "The ABI ResultBorrow input is incomplete or invalid.");
    }
    return Execution(binding, *execution);
}

}  // namespace tye::detail
