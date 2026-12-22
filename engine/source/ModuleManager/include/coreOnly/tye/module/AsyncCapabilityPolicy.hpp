#ifndef TYE_CORE_MODULE_MANAGER_ASYNC_CAPABILITY_POLICY_HPP
#define TYE_CORE_MODULE_MANAGER_ASYNC_CAPABILITY_POLICY_HPP

// Internal kernel contract. Capability strings are normalized before a plan
// reaches Scheduler or Executor.

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <common/include/coreOnly/tye/common/AsyncHostPolicy.hpp>
#include <common/include/coreOnly/tye/common/HostInterfaceSupport.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#include <ModuleManager/include/Support/tye/module/HostRequest.hpp>

namespace tye {
struct ModuleDescriptorSnapshot;

inline constexpr std::uint32_t AsyncHostMaxAdmittedTasks = 64;
inline constexpr std::uint32_t AsyncHostMaxExecutingTasks = 64;
inline constexpr std::uint32_t AsyncHostNestedDepthLimit = 32;
inline constexpr std::uint32_t AsyncHostWorkBudgetBytes = 1u << 20u;
inline constexpr std::uint32_t AsyncHostResultBudgetBytes = 1u << 20u;

inline constexpr std::uint64_t AsyncWorkCompletionFeatureMask =
    TYE_ABI_ASYNC_FEATURE_WORK_TOKEN |
    TYE_ABI_ASYNC_FEATURE_TRIGGER |
    TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER;
inline constexpr std::uint64_t AsyncResultFeatureMask =
    AsyncWorkCompletionFeatureMask | TYE_ABI_ASYNC_FEATURE_RESULT_BORROW;

struct AsyncCapabilityGrant final {
    std::uint64_t RequiredFeatures = 0;
    std::uint64_t OptionalFeatures = 0;
    std::uint64_t GrantedFeatures = 0;
    std::uint64_t SelectionFingerprint = 0;
    std::shared_ptr<const HostContractSelection> Selection;
    std::uint32_t QueueDepth = 1;
    std::uint32_t MaxAdmittedTasks = 0;
    std::uint32_t MaxExecutingTasks = 0;
    std::uint32_t MaxNestedDepth = 0;
    std::uint32_t WorkBudgetBytes = 0;
    std::uint32_t ResultBudgetBytes = 0;
    std::uint64_t PolicyRevision = AsyncHostPolicyRevision;
    bool SynchronousFallbackSelected = false;

    friend constexpr bool operator==(const AsyncCapabilityGrant& a, const AsyncCapabilityGrant& b) noexcept {
        return a.RequiredFeatures == b.RequiredFeatures &&
            a.OptionalFeatures == b.OptionalFeatures &&
            a.GrantedFeatures == b.GrantedFeatures &&
            a.QueueDepth == b.QueueDepth &&
            a.MaxAdmittedTasks == b.MaxAdmittedTasks &&
            a.MaxExecutingTasks == b.MaxExecutingTasks &&
            a.MaxNestedDepth == b.MaxNestedDepth &&
            a.WorkBudgetBytes == b.WorkBudgetBytes &&
            a.ResultBudgetBytes == b.ResultBudgetBytes &&
            a.PolicyRevision == b.PolicyRevision &&
            a.SynchronousFallbackSelected == b.SynchronousFallbackSelected &&
            a.SelectionFingerprint == b.SelectionFingerprint;
    }
};

namespace service {
// Trusted Host composition only. The normal loader and Source preparation
// freeze the same exact contract selection; module declarations grant nothing.
Result<void> ApplyHostAsyncSupport(ModuleDescriptorSnapshot&,
    std::span<const HostInterfaceContract>);

inline std::uint32_t MinimumWorkBudgetForAsyncFeatures(
    std::uint64_t features) noexcept {
    std::size_t minimum = 0;
    const auto include = [&](AsyncHostCapabilityRoundTrip capability) {
        minimum = std::max(
            minimum, AsyncHostMinimumWorkBudgetBytes(capability));
    };
    if ((features & AsyncWorkCompletionFeatureMask) != 0) {
        include(AsyncHostCapabilityRoundTrip::WorkCompletion);
    }
    if ((features & TYE_ABI_ASYNC_FEATURE_LOCAL_STATE) != 0) {
        include(AsyncHostCapabilityRoundTrip::LocalState);
    }
    if ((features & TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK) != 0) {
        include(AsyncHostCapabilityRoundTrip::TaskGroup);
    }
    return static_cast<std::uint32_t>(minimum);
}

inline constexpr std::uint64_t AsyncFeatureBit(
    std::string_view feature) noexcept {
    if (feature == "work-token") return TYE_ABI_ASYNC_FEATURE_WORK_TOKEN;
    if (feature == "trigger") return TYE_ABI_ASYNC_FEATURE_TRIGGER;
    if (feature == "trigger-occurrence") return TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE;
    if (feature == "result-borrow") {
        return TYE_ABI_ASYNC_FEATURE_RESULT_BORROW;
    }
    if (feature == "local-state") return TYE_ABI_ASYNC_FEATURE_LOCAL_STATE;
    if (feature == "task-group") return TYE_ABI_ASYNC_FEATURE_TASK_GROUP;
    if (feature == "structured-task") return TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
    if (feature == "access-grant") return TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT;
    if (feature == "completion-adapter") {
        return TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER;
    }
    return 0;
}

inline Result<AsyncCapabilityGrant> NegotiateAsyncCapability(
    std::span<const std::string> required,
    std::span<const std::string> optional,
    bool synchronousFallback,
    std::uint32_t queueDepth,
    std::uint32_t maxAdmittedTasks,
    std::uint32_t maxExecutingTasks,
    std::uint32_t maxNestedDepth,
    std::uint32_t workBudgetBytes,
    std::uint32_t resultBudgetBytes) {
    if (queueDepth != 1 || maxAdmittedTasks == 0 || maxExecutingTasks == 0 ||
        maxNestedDepth == 0 ||
        workBudgetBytes == 0 || resultBudgetBytes == 0) {
        return Result<AsyncCapabilityGrant>::Failure(
            "runtime_module.async_limits_invalid",
            "Async limits require QueueDepth 1 and non-zero admitted, executing, nesting, work-byte, and result-byte budgets.");
    }

    AsyncCapabilityGrant result;
    // Replaced protocol names are rejected even when optional. They must not
    // silently acquire the new task protocol or select a compatibility path.
    const auto replacedTask = [](const auto& features) {
        return std::find(features.begin(), features.end(), "task-group") !=
               features.end();
    };
    if (replacedTask(required) || replacedTask(optional)) {
        return Result<AsyncCapabilityGrant>::Failure(
            "runtime_module.async_feature_replaced",
            "The task-group feature was replaced; declare structured-task with its new contract.");
    }
    const auto collect = [](
                             std::span<const std::string> features,
                             bool requiredSet,
                             std::uint64_t& mask,
                             bool& unknown) {
        for (const auto& feature : features) {
            const auto bit = AsyncFeatureBit(feature);
            if (bit == 0) {
                unknown = true;
                if (requiredSet) return false;
                continue;
            }
            mask |= bit;
        }
        return true;
    };
    bool unknownRequired = false;
    bool unknownOptional = false;
    if (!collect(required, true, result.RequiredFeatures, unknownRequired)) {
        return Result<AsyncCapabilityGrant>::Failure(
            "runtime_module.required_host_extension_unavailable",
            "A required async Host feature is unavailable.");
    }
    static_cast<void>(collect(
        optional, false, result.OptionalFeatures, unknownOptional));

    const auto requiredChain =
        result.RequiredFeatures & (AsyncResultFeatureMask | TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE);
    if (requiredChain != 0 &&
        (result.RequiredFeatures & AsyncWorkCompletionFeatureMask) !=
            AsyncWorkCompletionFeatureMask) {
        return Result<AsyncCapabilityGrant>::Failure(
            "runtime_module.required_async_feature_dependency_missing",
            "A required Work/Trigger/Result feature set must include WorkToken, Trigger, and CompletionAdapter.");
    }

    result.QueueDepth = 1;
    result.MaxAdmittedTasks =
        std::min(maxAdmittedTasks, AsyncHostMaxAdmittedTasks);
    result.MaxExecutingTasks = std::min({
        maxExecutingTasks, AsyncHostMaxExecutingTasks, result.MaxAdmittedTasks});
    result.MaxNestedDepth =
        std::min(maxNestedDepth, AsyncHostNestedDepthLimit);
    result.WorkBudgetBytes =
        std::min(workBudgetBytes, AsyncHostWorkBudgetBytes);
    result.ResultBudgetBytes =
        std::min(resultBudgetBytes, AsyncHostResultBudgetBytes);

    const auto requiredMinimum =
        MinimumWorkBudgetForAsyncFeatures(result.RequiredFeatures);
    if (result.WorkBudgetBytes < requiredMinimum) {
        return Result<AsyncCapabilityGrant>::Failure(
            "runtime_module.required_async_budget_insufficient",
            "The Host-clamped work-byte budget cannot run every required async capability.");
    }

    result.GrantedFeatures = result.RequiredFeatures;
    result.GrantedFeatures |= result.OptionalFeatures &
        (TYE_ABI_ASYNC_FEATURE_LOCAL_STATE |
         TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT |
         TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK);
    const auto requested =
        result.RequiredFeatures | result.OptionalFeatures;
    if ((requested & AsyncWorkCompletionFeatureMask) ==
        AsyncWorkCompletionFeatureMask) {
        result.GrantedFeatures |= requested & AsyncWorkCompletionFeatureMask;
    }
    if ((requested & TYE_ABI_ASYNC_FEATURE_RESULT_BORROW) != 0 &&
        (result.GrantedFeatures & AsyncWorkCompletionFeatureMask) ==
            AsyncWorkCompletionFeatureMask) {
        result.GrantedFeatures |= TYE_ABI_ASYNC_FEATURE_RESULT_BORROW;
    }

    const auto removeUnavailableOptional = [&](std::uint64_t featureMask,
                                                AsyncHostCapabilityRoundTrip capability) {
        if (result.WorkBudgetBytes <
            AsyncHostMinimumWorkBudgetBytes(capability)) {
            result.GrantedFeatures &= ~(result.OptionalFeatures & featureMask);
        }
    };
    removeUnavailableOptional(
        AsyncResultFeatureMask,
        AsyncHostCapabilityRoundTrip::WorkCompletion);
    removeUnavailableOptional(
        TYE_ABI_ASYNC_FEATURE_LOCAL_STATE,
        AsyncHostCapabilityRoundTrip::LocalState);
    removeUnavailableOptional(
        TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK,
        AsyncHostCapabilityRoundTrip::TaskGroup);

    if ((result.GrantedFeatures & AsyncWorkCompletionFeatureMask) == AsyncWorkCompletionFeatureMask)
        result.GrantedFeatures |= requested & TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE;

    const bool optionalNotGranted = unknownOptional ||
        (result.OptionalFeatures & ~result.GrantedFeatures) != 0;
    if (optionalNotGranted && !synchronousFallback) {
        return Result<AsyncCapabilityGrant>::Failure(
            "runtime_module.optional_async_fallback_missing",
            "An unavailable optional async feature requires an explicit synchronous fallback.");
    }
    result.SynchronousFallbackSelected = optionalNotGranted;
    return Result<AsyncCapabilityGrant>::Success(result);
}

inline std::uint64_t HashAsyncText(std::string_view text) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    for (const auto character : text) {
        hash ^= static_cast<unsigned char>(character);
        hash *= 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

inline void AppendAsyncHash(
    std::uint64_t& hash,
    std::uint64_t value) noexcept {
    hash ^= value;
    hash *= 1099511628211ull;
}


}  // namespace service
}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_ASYNC_CAPABILITY_POLICY_HPP
