#ifndef TYE_MODULE_STRUCTURED_TASK_HPP
#define TYE_MODULE_STRUCTURED_TASK_HPP

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <array>
#include <span>
#include <ResourceManager/include/Support/tye/resource/ResourceAccess.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceView.hpp>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
class CommandRunContext;
class StructuredTaskContext;
class StructuredTaskGroup;

enum class TaskOutcome : std::uint32_t {
    Success = TYE_TASK_SUCCESS, Failed = TYE_TASK_FAILED, Cancelled = TYE_TASK_CANCELLED
};

// No conversion from a raw C handle: the payload type is fixed by Submit.
template<class T> class StructuredTask final {
    friend class StructuredTaskGroup;
    TyeAbiTaskHandle _handle{};
    explicit StructuredTask(TyeAbiTaskHandle handle) noexcept : _handle(handle) {}
public:
    StructuredTask() noexcept = default;
};

template<class T> struct ReclaimedTask final {
    TaskOutcome Outcome;
    // Default deleter only. Destroy in this callback, or explicitly transfer to
    // a same-generation module owner that already has a legitimate code pin.
    // Reclaim does not create a new cross-Epoch lifetime or change terminal status.
    std::unique_ptr<T> Payload;
};

namespace detail {
inline Error StructuredTaskError(const TyeAbiModuleError& error) noexcept {
    return Error::FromBuffers(error.Code, error.Message, "task.sdk_operation_rejected",
        "The Host rejected the structured task operation.");
}
inline bool StructuredTaskTableValid(const TyeStructuredTaskHostV2& table, std::uint32_t scope) noexcept {
    const auto& h = table.Header;
    return h.StructSize >= sizeof(table) && h.InterfaceVersion == TYE_STRUCTURED_TASK_VERSION &&
        h.InterfaceId == TYE_STRUCTURED_TASK_INTERFACE_ID && h.ContractHash == TYE_STRUCTURED_TASK_CONTRACT_HASH &&
        h.Scope == scope && h.Lifetime == TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK && h.Context &&
        table.Begin && table.Submit && table.Join && table.Cancel && table.Query && table.ReclaimPayload && table.ReleaseGroup;
}
template<class T> void TYE_ABI_CALL DropTaskPayload(void* object) noexcept {
    static_assert(std::is_nothrow_destructible_v<T>, "Task payload destructors must not throw.");
    delete static_cast<T*>(object);
}
}

// These copies carry no permission or owning Task state. Each call is still
// checked by the original Host invocation. The weak marker only prevents an
// escaped SDK wrapper from calling a table after its callback has ended.
class StructuredTaskContext final {
    friend class CommandRunContext;
    friend class StructuredTaskGroup;
    TyeStructuredTaskHostV2 _api{};
    std::weak_ptr<void> _callback;
    TyeAbiTaskHandle _self{};
    TyeWorkCancellationV1 _cancellation{};
    TyeAbiHostExtensionQueryApi _extensions{};
    StructuredTaskContext(TyeStructuredTaskHostV2 api, const std::shared_ptr<void>& callback,
        TyeAbiTaskHandle self = {}, TyeWorkCancellationV1 cancellation = {}, TyeAbiHostExtensionQueryApi extensions = {}) noexcept
        : _api(api), _callback(callback), _self(self), _cancellation(cancellation), _extensions(extensions) {}
    static Result<StructuredTaskContext> FromCommand(const TyeAbiHostExtensionQueryApi& query,
        const std::shared_ptr<void>& callback) {
        if (!callback || !query.Context || !query.QueryExtension || query.Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN)
            return Result<StructuredTaskContext>::Failure("task.sdk_context_invalid", "A live Command callback is required.");
        TyeAbiHostExtensionRequest request{}; request.StructSize = sizeof(request);
        request.MinimumVersion = TYE_STRUCTURED_TASK_VERSION; request.MinimumStructSize = sizeof(TyeStructuredTaskHostV2);
        request.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; request.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
        request.Scope = query.Scope;
        TyeStructuredTaskHostV2 api{}; TyeAbiModuleError error{};
        if (!query.QueryExtension(query.Context, &request, &api, sizeof(api), &error)) {
            auto e = detail::StructuredTaskError(error); return Result<StructuredTaskContext>::Failure(e);
        }
        if (!detail::StructuredTaskTableValid(api, query.Scope))
            return Result<StructuredTaskContext>::Failure("task.sdk_contract_invalid", "The Host task table is incomplete.");
        return Result<StructuredTaskContext>::Success(StructuredTaskContext(api, callback, {}, {}, query));
    }
    template<TypedResourcePayload T> static TyeGrantUseV1 Use(const ResourceLeaseBinding<T>& b) noexcept {
        return {b._grant, std::is_const_v<T> ? TYE_ABI_ACCESS_READ : TYE_ABI_ACCESS_WRITE, 0};
    }
    template<class T> static TyeGrantUseV1 Use(const ResourceViewBinding<T>& b) noexcept { return {b._grant, TYE_ABI_ACCESS_READ, 0}; }
public:
    [[nodiscard]] bool IsLive() const noexcept { return !_callback.expired(); }
    [[nodiscard]] bool IsCancellationRequested() const noexcept {
        return !IsLive() || (_cancellation.IsCancellationRequested &&
            _cancellation.IsCancellationRequested(_cancellation.Context));
    }
    Result<StructuredTaskGroup> BeginPrivate(std::uint64_t extraGroupBudgetBytes = 0) const;
    template<class... Bindings> Result<StructuredTaskGroup> BeginShared(const Bindings&... bindings) const;
    template<TypedResourcePayload T> Result<ResourceLease<const T>> Read(const ResourceLeaseBinding<const T>& binding) const {
        return ResourceLease<const T>::Borrow(_extensions, _callback.lock(), binding);
    }
    template<TypedResourcePayload T> Result<ResourceLease<T>> Write(const ResourceLeaseBinding<T>& binding) const requires (!std::is_const_v<T>) {
        return ResourceLease<T>::Borrow(_extensions, _callback.lock(), binding);
    }
    template<class T> Result<ResourceViewLease<T>> BorrowView(const ResourceViewBinding<T>& binding) const {
        return ResourceViewLease<T>::Borrow(_extensions, _callback.lock(), binding);
    }
};

class StructuredTaskGroup final {
    friend class StructuredTaskContext;
    StructuredTaskContext _context;
    TyeTaskGroup _group{};
    StructuredTaskGroup(StructuredTaskContext context, TyeTaskGroup group) noexcept
        : _context(std::move(context)), _group(group) {}
    bool Live() const noexcept { return _group.Provider && _context.IsLive(); }
    static Result<void> Expired() {
        return Result<void>::Failure("task.sdk_context_expired", "The group or its submitting callback has ended.");
    }
    void Cleanup() noexcept {
        if (!Live()) return;
        TyeAbiModuleError error{};
        // No implicit Join or wait. Pending physical exit is left to Host Finish.
        _context._api.Cancel(_context._api.Header.Context, _group, TYE_TASK_CANCEL_EXPLICIT, &error);
        _context._api.ReleaseGroup(_context._api.Header.Context, _group, &error);
        _group = {};
    }
    template<class T, auto Invoke> static std::uint32_t TYE_ABI_CALL Run(const TyeTaskInvocationV2* task) noexcept {
        try {
            if (!task || task->StructSize != sizeof(*task) || task->Flags || !task->Payload || !task->Tasks ||
                !detail::StructuredTaskTableValid(*task->Tasks, TYE_ABI_HOST_SCOPE_TASK_RUN) ||
                task->Cancellation.StructSize != sizeof(TyeWorkCancellationV1) ||
                task->Cancellation.InterfaceVersion != 1 || !task->Cancellation.IsCancellationRequested)
                return TYE_TASK_FAILED;
            // One lifetime-marker allocation per Invoke, outside Host base
            // accounting. Failure returns Failed before invoking user code;
            // the original payload remains Host-owned for Reclaim or Drop.
            // Owned by this Invoke stack, never by an escaped context/group.
            auto callback = std::make_shared<unsigned char>(0);
            const auto& q = task->Extensions;
            if (q.StructSize != sizeof(q) || q.InterfaceVersion != TYE_ABI_HOST_EXTENSION_QUERY_VERSION ||
                q.InterfaceId != TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID || q.ContractHash != TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH ||
                q.Scope != TYE_ABI_HOST_SCOPE_TASK_RUN || q.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK ||
                !q.Context || !q.QueryExtension || std::any_of(std::begin(q.Reserved), std::end(q.Reserved), [](auto n) { return n != 0; }))
                return TYE_TASK_FAILED;
            StructuredTaskContext context(*task->Tasks, callback, task->Self, task->Cancellation, q);
            const auto outcome = Invoke(context, *static_cast<T*>(task->Payload));
            static_assert(std::is_same_v<std::remove_cv_t<decltype(outcome)>, TaskOutcome>);
            return static_cast<std::uint32_t>(outcome);
        } catch (...) { return TYE_TASK_FAILED; }
    }
public:
    StructuredTaskGroup(const StructuredTaskGroup&) = delete;
    StructuredTaskGroup& operator=(const StructuredTaskGroup&) = delete;
    StructuredTaskGroup(StructuredTaskGroup&& other) noexcept
        : _context(other._context), _group(std::exchange(other._group, {})) {}
    StructuredTaskGroup& operator=(StructuredTaskGroup&& other) noexcept {
        if (this != &other) { Cleanup(); _context = other._context; _group = std::exchange(other._group, {}); }
        return *this;
    }
    ~StructuredTaskGroup() noexcept { Cleanup(); }

    // The caller declares TOTAL payload cost, including dynamic allocations.
    // No implicit sizeof-only accounting and no SDK-added Host base charge.
    template<class T, auto Invoke>
    Result<StructuredTask<T>> Submit(std::unique_ptr<T>& payload, std::uint64_t payloadBudgetBytes) {
        return SubmitUses<T, Invoke>(payload, payloadBudgetBytes, {});
    }
    template<class T, auto Invoke, class... Bindings>
    Result<StructuredTask<T>> SubmitShared(std::unique_ptr<T>& payload, std::uint64_t payloadBudgetBytes, const Bindings&... bindings) {
        static_assert(sizeof...(Bindings) > 0 && sizeof...(Bindings) <= 64);
        const std::array<TyeGrantUseV1, sizeof...(Bindings)> uses{StructuredTaskContext::Use(bindings)...};
        return SubmitUses<T, Invoke>(payload, payloadBudgetBytes, uses);
    }
private:
    template<class T, auto Invoke>
    Result<StructuredTask<T>> SubmitUses(std::unique_ptr<T>& payload, std::uint64_t payloadBudgetBytes, std::span<const TyeGrantUseV1> uses) {
        static_assert(!std::is_array_v<T> && std::is_nothrow_destructible_v<T>);
        if (!Live() || !payload || payloadBudgetBytes < sizeof(T))
            return Result<StructuredTask<T>>::Failure("task.sdk_payload_invalid", "A live group, owned payload and its total byte cost are required.");
        TyeTaskRequestV2 request{}; request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        if (!uses.empty()) { request.AccessMode = TYE_TASK_GRANTED_ACCESS; request.Access = uses.data(); request.AccessCount = uses.size(); }
        request.Payload = {sizeof(TyeTaskPayloadV1), 0, payload.get(), &detail::DropTaskPayload<T>, payloadBudgetBytes};
        request.Invoke = &Run<T, Invoke>;
        TyeAbiTaskHandle task{}; TyeAbiModuleError error{};
        if (!_context._api.Submit(_context._api.Header.Context, _group, &request, &task, &error)) {
            auto e = detail::StructuredTaskError(error); return Result<StructuredTask<T>>::Failure(e);
        }
        payload.release(); // the Host has already taken responsibility, including Drop
        return Result<StructuredTask<T>>::Success(StructuredTask<T>(task));
    }
public:
    // Wait completion and Task outcome are separate: Failed/Cancelled can mean
    // the wait has completed. Query for status; Join again only if it did not
    // finish waiting (e.g. deadline with work still running).
    Result<void> Join(std::uint64_t maxWaitNs) {
        if (!Live()) return Expired();
        TyeAbiModuleError error{};
        if (!_context._api.Join(_context._api.Header.Context, _group, maxWaitNs, &error)) {
            auto e = detail::StructuredTaskError(error); return Result<void>::Failure(e);
        }
        return Result<void>::Success();
    }
    Result<void> Cancel() {
        if (!Live()) return Expired();
        TyeAbiModuleError error{};
        if (!_context._api.Cancel(_context._api.Header.Context, _group, TYE_TASK_CANCEL_EXPLICIT, &error)) {
            auto e = detail::StructuredTaskError(error); return Result<void>::Failure(e);
        }
        return Result<void>::Success();
    }
    Result<TyeTaskGroupStatusV1> Query() const {
        if (!Live()) return Result<TyeTaskGroupStatusV1>::Failure("task.sdk_context_expired", "The callback or group has ended.");
        TyeTaskGroupStatusV1 status{}; status.StructSize = sizeof(status); TyeAbiModuleError error{};
        if (!_context._api.Query(_context._api.Header.Context, _group, &status, &error)) {
            auto e = detail::StructuredTaskError(error); return Result<TyeTaskGroupStatusV1>::Failure(e);
        }
        return Result<TyeTaskGroupStatusV1>::Success(status);
    }
    template<class T> Result<ReclaimedTask<T>> Reclaim(StructuredTask<T>& task) {
        if (!Live()) return Result<ReclaimedTask<T>>::Failure("task.sdk_context_expired", "The submitting callback has ended.");
        TyeTaskReclaimV1 reclaimed{}; reclaimed.StructSize = sizeof(reclaimed); TyeAbiModuleError error{};
        if (!_context._api.ReclaimPayload(_context._api.Header.Context, task._handle, &reclaimed, &error)) {
            auto e = detail::StructuredTaskError(error); return Result<ReclaimedTask<T>>::Failure(e);
        }
        task._handle = {};
        if (reclaimed.StructSize != sizeof(reclaimed) || reclaimed.Payload.StructSize != sizeof(reclaimed.Payload) ||
            reclaimed.Payload.Flags || !reclaimed.Payload.Object || reclaimed.Payload.Drop != &detail::DropTaskPayload<T> ||
            reclaimed.Status < TYE_TASK_SUCCESS || reclaimed.Status > TYE_TASK_CANCELLED) {
            if (reclaimed.Payload.Object && reclaimed.Payload.Drop) reclaimed.Payload.Drop(reclaimed.Payload.Object);
            return Result<ReclaimedTask<T>>::Failure("task.sdk_reclaim_contract_invalid", "The Host returned an incompatible typed payload.");
        }
        return Result<ReclaimedTask<T>>::Success({static_cast<TaskOutcome>(reclaimed.Status),
            std::unique_ptr<T>(static_cast<T*>(reclaimed.Payload.Object))});
    }
    Result<void> Release() {
        if (!Live()) return Expired();
        TyeAbiModuleError error{};
        if (!_context._api.ReleaseGroup(_context._api.Header.Context, _group, &error)) {
            auto e = detail::StructuredTaskError(error); return Result<void>::Failure(e);
        }
        _group = {};
        return Result<void>::Success();
    }
};

inline Result<StructuredTaskGroup> StructuredTaskContext::BeginPrivate(std::uint64_t extraGroupBudgetBytes) const {
    if (!IsLive()) return Result<StructuredTaskGroup>::Failure("task.sdk_context_expired", "The callback has ended.");
    TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request);
    request.AccessMode = TYE_TASK_NO_SHARED_ACCESS; request.Parent = _self.Group;
    request.ExtraBudgetBytes = extraGroupBudgetBytes;
    TyeTaskGroup group{}; TyeAbiModuleError error{};
    if (!_api.Begin(_api.Header.Context, &request, &group, &error)) {
        auto e = detail::StructuredTaskError(error); return Result<StructuredTaskGroup>::Failure(e);
    }
    return Result<StructuredTaskGroup>::Success(StructuredTaskGroup(*this, group));
}
template<class... Bindings>
Result<StructuredTaskGroup> StructuredTaskContext::BeginShared(const Bindings&... bindings) const {
    static_assert(sizeof...(Bindings) > 0 && sizeof...(Bindings) <= 64);
    if (!IsLive()) return Result<StructuredTaskGroup>::Failure("task.sdk_context_expired", "The callback has ended.");
    const std::array<TyeGrantUseV1, sizeof...(Bindings)> uses{Use(bindings)...};
    TyeTaskGroupRequestV1 request{}; request.StructSize = sizeof(request); request.Parent = _self.Group;
    request.AccessMode = TYE_TASK_GRANTED_ACCESS; request.Access = uses.data(); request.AccessCount = uses.size();
    TyeTaskGroup group{}; TyeAbiModuleError error{};
    if (!_api.Begin(_api.Header.Context, &request, &group, &error)) {
        auto e = detail::StructuredTaskError(error); return Result<StructuredTaskGroup>::Failure(e);
    }
    return Result<StructuredTaskGroup>::Success(StructuredTaskGroup(*this, group));
}
}
#endif
