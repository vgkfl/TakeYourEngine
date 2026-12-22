#ifndef TYE_CORE_RUNTIME_CONTROL_BASE_RUNTIME_CONTROL_TYPES_HPP
#define TYE_CORE_RUNTIME_CONTROL_BASE_RUNTIME_CONTROL_TYPES_HPP

// Internal kernel contract. This header is never installed for modules.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {

enum class RuntimeControlState : std::uint8_t {
    Cold,
    Starting,
    Running,
    Stopping,
    StoppingBlocked,
    Stopped,
    Faulted,
};

enum class RuntimeAssemblyAction : std::uint8_t {
    Unchanged,
    RestartRequired,
};

enum class RuntimeRequestPriority : std::uint8_t {
    Critical = 0,
    Interactive = 1,
    Normal = 2,
    Background = 3,
};

struct RuntimeRequestOptions final {
    RuntimeRequestPriority Priority = RuntimeRequestPriority::Interactive;
    bool AutomaticRetry = false;
    bool Deferred = false;
};

struct RuntimeControlConfig final {
    std::uint32_t PollMilliseconds = 250;
    std::size_t MaxPendingChanges = 32;
    std::size_t MaxConcurrentBuilds = 2;
    std::size_t MaxStateBytes = 256u * 1024u * 1024u;
    std::size_t MaxStateBytesPerChange = 64u * 1024u * 1024u;
    std::size_t MaxQueuedRequests = 256;
    std::size_t MaxRequestsPerEpoch = 8;
    std::uint64_t RequestAgingEpochs = 8;
    std::uint32_t MaxAutomaticRetries = 2;
    // One Host management preparation attempt shares this bounded window.
    // Zero preserves current-owner-only dispatch. Not a module ABI option.
    std::uint32_t LocationPreparationMilliseconds = 2000;
    [[nodiscard]] std::uint64_t LocationPreparationDeadlineNs() const noexcept;
};

struct RuntimeAdvanceReport final {
    RuntimeControlState State = RuntimeControlState::Cold;
    std::size_t ObservedModuleChanges = 0;
    std::size_t AcceptedModuleChanges = 0;
    std::size_t FailedModuleChanges = 0;
    std::size_t DrainedRequests = 0;
    std::size_t DeferredRequests = 0;
    std::size_t RetriedRequests = 0;
    std::size_t FailedRequests = 0;
    // ErrorCode reports a failure of the control pass itself. Per-operation
    // rejection remains recoverable and is attributed by FirstFailureCode.
    std::uint64_t ErrorCode = 0;
    std::uint64_t FirstFailureCode = 0;

    [[nodiscard]] bool HasFailures() const noexcept {
        return ErrorCode != 0 || FailedModuleChanges != 0 ||
               FailedRequests != 0;
    }
};

struct RuntimeBoundaryReport final {
    bool Ready = true;
    std::size_t ValidatedChanges = 0;
    std::uint64_t ErrorCode = 0;
};

struct RuntimeCompletionReport final {
    RuntimeControlState State = RuntimeControlState::Cold;
    std::size_t PublishedChanges = 0;
    ResourceCommitReport Resources;
};

struct RuntimeControlSnapshot final {
    RuntimeControlState State = RuntimeControlState::Cold;
    std::size_t PendingChanges = 0;
    std::size_t QueuedRequests = 0;
    std::array<std::size_t, 4> QueuedRequestsByPriority{};
    std::uint64_t OldestQueuedAge = 0;
    std::size_t RejectedRequests = 0;
    std::size_t AutomaticRetries = 0;
    std::size_t WatchedModules = 0;
    bool OwnerThreadBound = false;
    bool TicketEvidenceIncomplete = false;
    std::size_t DroppedTicketEvidence = 0;
    std::optional<Error> LastFailure;
};

}  // namespace tye

#endif  // TYE_CORE_RUNTIME_CONTROL_BASE_RUNTIME_CONTROL_TYPES_HPP
