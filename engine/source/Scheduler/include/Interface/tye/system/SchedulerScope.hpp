#ifndef TYE_CORE_SCHEDULER_CORE_SCHEDULING_SCHEDULER_SCOPE_HPP
#define TYE_CORE_SCHEDULER_CORE_SCHEDULING_SCHEDULER_SCOPE_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <ModuleSdk/include/Support/tye/common/Severity.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

struct SchedulerScopeId final {
    TypeId Domain = 0;
    std::uint64_t Provider = 0;
    std::uint64_t Object = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Domain != 0 && Provider != 0 && Object != 0;
    }

    friend constexpr bool operator==(
        const SchedulerScopeId&,
        const SchedulerScopeId&) = default;
};

struct SchedulerScopeIdHash final {
    std::size_t operator()(SchedulerScopeId value) const noexcept {
        return static_cast<std::size_t>(value.Domain) ^
               (static_cast<std::size_t>(value.Provider) << 1u) ^
               (static_cast<std::size_t>(value.Object) << 7u);
    }
};

struct SchedulerScopeProviderKey final {
    TypeId Domain = 0;
    std::uint64_t Provider = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Domain != 0 && Provider != 0;
    }

    friend constexpr bool operator==(
        const SchedulerScopeProviderKey&,
        const SchedulerScopeProviderKey&) = default;
};

struct SchedulerScopeProviderKeyHash final {
    std::size_t operator()(SchedulerScopeProviderKey value) const noexcept {
        return static_cast<std::size_t>(value.Domain) ^
               (static_cast<std::size_t>(value.Provider) << 1u);
    }
};

enum class SchedulerScopeState : std::uint8_t {
    Runnable,
    Suspended,
    Unavailable,
};

enum class CommandFailureImpact : std::uint8_t {
    None,
    PrimaryScope,
    AllScopes,
    StopScheduler,
};

struct CommandScopeSet final {
    std::optional<SchedulerScopeId> Primary;
    std::vector<SchedulerScopeId> All;

    void Add(SchedulerScopeId scope) {
        if (scope.IsValid() &&
            std::find(All.begin(), All.end(), scope) == All.end()) {
            All.push_back(scope);
        }
    }

    [[nodiscard]] bool Contains(SchedulerScopeId scope) const noexcept {
        return std::find(All.begin(), All.end(), scope) != All.end();
    }
};

struct ScopeFailureView final {
    Severity Level = Severity::RecoverableError;
    std::string_view Code;
    std::string_view Message;
    LogicalCommandId Command;
};

struct SchedulerScopeProvider final {
    TypeId Domain = 0;
    std::uint64_t Provider = 0;
    void* Context = nullptr;
    SchedulerScopeState (*Query)(
        void*, SchedulerScopeId) noexcept = nullptr;
    void (*ApplyFailure)(
        void*, SchedulerScopeId, const ScopeFailureView&) noexcept = nullptr;
    std::shared_ptr<const void> Lifetime;

    [[nodiscard]] constexpr SchedulerScopeProviderKey Key() const noexcept {
        return SchedulerScopeProviderKey{Domain, Provider};
    }

    [[nodiscard]] bool IsValid() const noexcept {
        return Key().IsValid() && Context != nullptr && Query != nullptr &&
               ApplyFailure != nullptr;
    }
};

struct ScopeExecutionEntry final {
    SchedulerScopeId Scope;
    SchedulerScopeState State = SchedulerScopeState::Unavailable;
};

class ScopeExecutionSnapshot final {
public:
    ScopeExecutionSnapshot() = default;
    explicit ScopeExecutionSnapshot(
        std::vector<ScopeExecutionEntry> entries)
        : _entries(std::move(entries)) {
        _states.reserve(_entries.size());
        for (const auto& entry : _entries) {
            _states.emplace(entry.Scope, entry.State);
        }
    }

    [[nodiscard]] SchedulerScopeState Query(
        SchedulerScopeId scope) const noexcept {
        const auto found = _states.find(scope);
        return found == _states.end()
                   ? SchedulerScopeState::Unavailable
                   : found->second;
    }

    [[nodiscard]] std::span<const ScopeExecutionEntry> Entries() const noexcept {
        return _entries;
    }

private:
    std::vector<ScopeExecutionEntry> _entries;
    std::unordered_map<
        SchedulerScopeId,
        SchedulerScopeState,
        SchedulerScopeIdHash> _states;
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_SCHEDULING_SCHEDULER_SCOPE_HPP
