#ifndef TYE_BOOTSTRAPPER_DEFAULT_BASE_RUNTIME_CONFIGURATION_HPP
#define TYE_BOOTSTRAPPER_DEFAULT_BASE_RUNTIME_CONFIGURATION_HPP

#include <filesystem>
#include <memory>
#include <cstddef>
#include <cstdint>

#include <Scheduler/include/Interface/tye/system/CommandAccess.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionPlan.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>

namespace tye {
namespace service { class SharedEngineRelease; }

struct RuntimeProjectManagerConfiguration final {
    std::filesystem::path Manifest;
    std::filesystem::path ProjectRoot;
    std::filesystem::path LaunchProfile;
    bool RestartOnChange = true;
};

struct RuntimeChangeConfiguration final {
    std::uint32_t PollMilliseconds = 250;
    std::size_t MaxPendingChanges = 32;
    std::size_t MaxConcurrentBuilds = 2;
    std::size_t MaxStateBytes = 256u * 1024u * 1024u;
    std::size_t MaxStateBytesPerChange = 64u * 1024u * 1024u;
    std::size_t MaxQueuedRequests = 256;
    std::size_t MaxRequestsPerEpoch = 8;
    std::uint64_t RequestAgingEpochs = 8;
    std::uint32_t MaxAutomaticRetries = 2;
};

struct RuntimeBootstrapConfiguration final {
    std::filesystem::path Source;
    RuntimeProjectManagerConfiguration ProjectManager;
    AmbiguousAccessPolicy AccessPolicy = AmbiguousAccessPolicy::Reject;
    std::size_t MaxConcurrentSchedulerBuilds = 2;
    std::size_t MaxQueuedSchedulerBuilds = 16;
    ExecutionMode Mode = ExecutionMode::Parallel;
    RuntimeChangeConfiguration Changes;
    BudgetLedgerConfig Budget = BudgetLedgerConfig::Defaults();
    std::shared_ptr<service::SharedEngineRelease> EngineRelease;
};

}  // namespace tye

#endif  // TYE_BOOTSTRAPPER_DEFAULT_BASE_RUNTIME_CONFIGURATION_HPP
