#ifndef TYE_CORE_EXECUTOR_COMPILED_EXECUTION_GRAPH_HPP
#define TYE_CORE_EXECUTOR_COMPILED_EXECUTION_GRAPH_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <memory>
#include <span>

#include <Scheduler/include/Interface/tye/system/SchedulerScope.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionPlan.hpp>
#include <Executor/include/coreOnly/tye/executor/ExecutionDiagnostics.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {

class Executor;
class CompiledExecutionPartition;

class CompiledExecutionGraph final {
public:
    ~CompiledExecutionGraph();

    CompiledExecutionGraph(const CompiledExecutionGraph&) = delete;
    CompiledExecutionGraph& operator=(const CompiledExecutionGraph&) = delete;
    CompiledExecutionGraph(CompiledExecutionGraph&&) noexcept;
    CompiledExecutionGraph& operator=(CompiledExecutionGraph&&) noexcept;

    [[nodiscard]] std::size_t NodeCount() const noexcept;
    [[nodiscard]] std::size_t CheckPointCount() const noexcept;
    [[nodiscard]] std::span<const SchedulerScopeId> Scopes() const noexcept;
    [[nodiscard]] bool UsesProvider(
        SchedulerScopeProviderKey provider) const noexcept;
    [[nodiscard]] std::span<const Error> Diagnostics() const noexcept;
    [[nodiscard]] ExecutionMode Mode() const noexcept;
    [[nodiscard]] std::span<const ExecutionNodeId> StrictOrder() const noexcept;
    [[nodiscard]] std::uint64_t OrderFingerprint() const noexcept;
    [[nodiscard]] CompiledGraphDiagnosticView DiagnosticGraph() const noexcept;
    [[nodiscard]] std::uint64_t DiagnosticExecutionIdentity() const noexcept;

private:
    friend class Executor;
    friend class CompiledExecutionPartition;
    struct Impl;

    explicit CompiledExecutionGraph(std::unique_ptr<Impl> implementation) noexcept;

    std::unique_ptr<Impl> _implementation;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_COMPILED_EXECUTION_GRAPH_HPP
