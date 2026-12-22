#ifndef TYE_MODULE_ASYNC_WORK_HPP
#define TYE_MODULE_ASYNC_WORK_HPP

#include <cstdint>
#include <memory>
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
class CommandRunContext;

// Callback-scoped operations only. Copies do not extend permission. Successful
// ArmSource returns the original external endpoints: their lifetime is the
// source lifetime, not this weak marker. No destructor commits an occurrence.
class AsyncWorkContext final {
    friend class CommandRunContext;
    TyeAbiHostExtensionQueryApi _query{};
    TyeAbiExecutionIdentity _execution{};
    std::weak_ptr<void> _callback;
    AsyncWorkContext(TyeAbiHostExtensionQueryApi query, TyeAbiExecutionIdentity execution,
        const std::shared_ptr<void>& callback) noexcept : _query(query), _execution(execution), _callback(callback) {}
    template<class T> static Result<T> Rejected(const TyeAbiModuleError& error) noexcept {
        return Result<T>::Failure(Error::FromBuffers(error.Code, error.Message,
            "work.sdk_operation_rejected", "The Host rejected the Work operation."));
    }
    template<class Table> Result<Table> QueryTable(std::uint64_t id, std::uint64_t hash, std::uint32_t version) const {
        if (!IsLive() || !_query.Context || !_query.QueryExtension || _query.Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN)
            return Result<Table>::Failure("work.sdk_context_expired", "A live Command callback is required.");
        TyeAbiHostExtensionRequest request{}; request.StructSize = sizeof(request);
        request.MinimumVersion = version; request.MinimumStructSize = sizeof(Table);
        request.Scope = _query.Scope; request.InterfaceId = id; request.ContractHash = hash;
        Table table{}; TyeAbiModuleError error{};
        if (!_query.QueryExtension(_query.Context, &request, &table, sizeof(table), &error)) return Rejected<Table>(error);
        const auto& header = [&]() -> const auto& {
            if constexpr (requires { table.Header; }) return table.Header;
            else return table;
        }();
        if (header.StructSize < sizeof(Table) || header.InterfaceVersion != version || header.InterfaceId != id ||
            header.ContractHash != hash || header.Scope != _query.Scope || !header.Context ||
            header.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK)
            return Result<Table>::Failure("work.sdk_contract_invalid", "The Host Work table is incomplete.");
        return Result<Table>::Success(table);
    }
    Result<TyeAbiAsyncWorkHostApi> WorkTable() const {
        auto result = QueryTable<TyeAbiAsyncWorkHostApi>(TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID,
            TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH, TYE_ABI_ASYNC_WORK_HOST_VERSION);
        if (result && (!result.Value().TriggerClaim || !result.Value().TriggerCommit || !result.Value().TriggerAbort ||
            !result.Value().ResultBorrow || !result.Value().ResultRelease))
            return Result<TyeAbiAsyncWorkHostApi>::Failure("work.sdk_contract_invalid", "The Host Work operation chain is incomplete.");
        return result;
    }
public:
    [[nodiscard]] bool IsLive() const noexcept { return !_callback.expired(); }

    // Caller owns source until success. Host alone calls source.Release after
    // its real physical-exit proof. ConfirmExit means last access, not a join.
    Result<TyeAbiExternalWorkV1> ArmSource(std::uint64_t trigger, const TyeWorkSourceV1& source,
        std::uint64_t budgetBytes, bool drainBeforeCommit = false) const {
        auto api = QueryTable<TyeWorkSourceHostV1>(TYE_WORK_SOURCE_HOST_INTERFACE_ID,
            TYE_WORK_SOURCE_HOST_CONTRACT_HASH, TYE_WORK_SOURCE_HOST_VERSION);
        if (!api) return Result<TyeAbiExternalWorkV1>::Failure(api.GetError());
        if (!api.Value().Arm) return Result<TyeAbiExternalWorkV1>::Failure("work.sdk_contract_invalid", "Missing ArmSource.");
        TyeAbiAsyncWorkRequest request{}; request.StructSize = sizeof(request);
        request.Kind = TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION; request.BudgetBytes = budgetBytes;
        request.DrainBeforeCommit = drainBeforeCommit ? 1u : 0u;
        TyeAbiExternalWorkV1 work{}; work.StructSize = sizeof(work); TyeAbiModuleError error{};
        if (!api.Value().Arm(api.Value().Header.Context, trigger, &request, &source, &work, &error))
            return Rejected<TyeAbiExternalWorkV1>(error);
        return Result<TyeAbiExternalWorkV1>::Success(work);
    }
    Result<TyeAbiAsyncTriggerView> Occurrence(std::uint64_t trigger) const {
        auto api = QueryTable<TyeTriggerOccurrenceHostV1>(TYE_TRIGGER_OCCURRENCE_INTERFACE_ID,
            TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH, TYE_TRIGGER_OCCURRENCE_VERSION);
        if (!api) return Result<TyeAbiAsyncTriggerView>::Failure(api.GetError());
        if (!api.Value().Query) return Result<TyeAbiAsyncTriggerView>::Failure("work.sdk_contract_invalid", "Missing occurrence query.");
        TyeAbiAsyncTriggerView view{}; view.StructSize = sizeof(view); TyeAbiModuleError error{};
        if (!api.Value().Query(api.Value().Header.Context, trigger, &view, &error)) return Rejected<TyeAbiAsyncTriggerView>(error);
        return Result<TyeAbiAsyncTriggerView>::Success(view);
    }
    Result<TyeAbiAsyncTriggerClaim> Claim(std::uint64_t trigger, std::uint64_t sequence) const {
        auto api = WorkTable();
        if (!api) return Result<TyeAbiAsyncTriggerClaim>::Failure(api.GetError());
        TyeAbiAsyncTriggerClaim claim{}; TyeAbiModuleError error{};
        if (!api.Value().TriggerClaim(api.Value().Context, trigger, sequence, &claim, &error)) return Rejected<TyeAbiAsyncTriggerClaim>(error);
        return Result<TyeAbiAsyncTriggerClaim>::Success(claim);
    }
    Result<void> Commit(TyeAbiAsyncTriggerClaim claim) const { return FinishClaim(claim, true); }
    Result<void> Abort(TyeAbiAsyncTriggerClaim claim) const { return FinishClaim(claim, false); }
    Result<TyeAbiAsyncResultView> BorrowResult(TyeAbiOpaqueHandle result, std::uint64_t type, std::uint32_t version) const {
        auto api = WorkTable();
        if (!api) return Result<TyeAbiAsyncResultView>::Failure(api.GetError());
        TyeAbiAsyncResultView view{}; view.StructSize = sizeof(view); TyeAbiModuleError error{};
        if (!api.Value().ResultBorrow(api.Value().Context, result, &_execution, type, version, &view, &error))
            return Rejected<TyeAbiAsyncResultView>(error);
        return Result<TyeAbiAsyncResultView>::Success(view);
    }
    Result<void> ReleaseResult(TyeAbiOpaqueHandle borrow) const {
        auto api = WorkTable(); if (!api) return Result<void>::Failure(api.GetError());
        TyeAbiModuleError error{};
        if (!api.Value().ResultRelease(api.Value().Context, borrow, &error)) return Rejected<void>(error);
        return Result<void>::Success();
    }
private:
    Result<void> FinishClaim(TyeAbiAsyncTriggerClaim claim, bool commit) const {
        auto api = WorkTable(); if (!api) return Result<void>::Failure(api.GetError());
        TyeAbiModuleError error{};
        const auto operation = commit ? api.Value().TriggerCommit : api.Value().TriggerAbort;
        if (!operation(api.Value().Context, claim, &error)) return Rejected<void>(error);
        return Result<void>::Success();
    }
};
}
#endif
