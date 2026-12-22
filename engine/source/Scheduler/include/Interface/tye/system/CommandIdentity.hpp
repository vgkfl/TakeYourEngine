#ifndef TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_IDENTITY_HPP
#define TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_IDENTITY_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <cstddef>
#include <cstdint>

namespace tye {

using SystemHostId = std::uint64_t;

struct CommandGroupRef final {
    SystemHostId Host = 0;
    std::uint32_t Slot = 0;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Host != 0 && Generation != 0;
    }

    friend constexpr bool operator==(
        const CommandGroupRef&,
        const CommandGroupRef&) = default;
};

struct LogicalCommandId final {
    SystemHostId Host = 0;
    std::uint32_t Slot = 0;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Host != 0 && Generation != 0;
    }

    friend constexpr bool operator==(
        const LogicalCommandId&,
        const LogicalCommandId&) = default;
};

struct ExecutionNodeId final {
    LogicalCommandId Origin;
    std::uint32_t ExpansionIndex = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Origin.IsValid();
    }

    friend constexpr bool operator==(
        const ExecutionNodeId&,
        const ExecutionNodeId&) = default;
};

struct LogicalCommandIdHash final {
    std::size_t operator()(const LogicalCommandId& value) const noexcept {
        const auto host = static_cast<std::size_t>(value.Host);
        const auto slot = static_cast<std::size_t>(value.Slot);
        const auto generation = static_cast<std::size_t>(value.Generation);
        return host ^ (slot << 1u) ^ (generation << 33u);
    }
};

struct ExecutionNodeIdHash final {
    std::size_t operator()(const ExecutionNodeId& value) const noexcept {
        return LogicalCommandIdHash{}(value.Origin) ^
               (static_cast<std::size_t>(value.ExpansionIndex) << 17u);
    }
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_IDENTITY_HPP
