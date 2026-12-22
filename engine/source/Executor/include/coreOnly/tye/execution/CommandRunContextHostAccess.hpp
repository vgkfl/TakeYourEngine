#ifndef TYE_CORE_EXECUTION_COMMAND_RUN_CONTEXT_HOST_ACCESS_HPP
#define TYE_CORE_EXECUTION_COMMAND_RUN_CONTEXT_HOST_ACCESS_HPP

// Internal kernel contract. This header is never installed for modules.

#include <memory>
#include <utility>

#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>

namespace tye::detail {

class CommandRunContextHostAccess final {
public:
    static bool TrackControlHost(CommandRunContext& context, const abi::ControlAccessHostApi& host) noexcept {
        return context.RegisterControlLeaseHost(host);
    }
    static void EndControls(CommandRunContext& context) noexcept {
        for (const auto& host : context._controlLeaseHosts) host.EndExecution(host.Context, &context._execution);
        context._controlLeaseHosts.clear();
    }
    struct Metadata final {
        std::uint64_t PlanGeneration = 0;
        std::uint64_t Partition = 0;
        ModuleGenerationOwner Owner;
        WorldHandle World;
    };

    [[nodiscard]] static CommandRunContext Create(
        LogicalCommandId command,
        std::shared_ptr<const CommandContextTable> contexts,
        abi::ExecutionContextIdentity execution) noexcept {
        return Create(
            command, std::move(contexts), execution, Metadata{});
    }

    [[nodiscard]] static CommandRunContext Create(
        LogicalCommandId command,
        std::shared_ptr<const CommandContextTable> contexts,
        abi::ExecutionContextIdentity execution,
        Metadata metadata) noexcept {
        return CommandRunContext(
            command,
            std::move(contexts),
            execution,
            metadata.PlanGeneration,
            metadata.Partition,
            metadata.Owner,
            metadata.World);
    }

    [[nodiscard]] static Metadata Inspect(
        const CommandRunContext& context) noexcept {
        return Metadata{
            context._planGeneration,
            context._partition,
            context._owner,
            context._world,
        };
    }
};

}  // namespace tye::detail

#endif  // TYE_CORE_EXECUTION_COMMAND_RUN_CONTEXT_HOST_ACCESS_HPP
