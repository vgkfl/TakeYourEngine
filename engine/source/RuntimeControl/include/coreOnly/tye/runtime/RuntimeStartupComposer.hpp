#ifndef TYE_RUNTIME_CONTROL_RUNTIME_STARTUP_COMPOSER_HPP
#define TYE_RUNTIME_CONTROL_RUNTIME_STARTUP_COMPOSER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <string>
#include <memory>
#include <unordered_map>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeAssemblyPlan.hpp>

namespace tye {

class EventLog;
class ModuleManager;
class WorldManager;
class ResourceConfigurationAuthority;
class BudgetLedger;

struct RuntimeStartupState final {
    RuntimeStartupState() = default;
    // Copies are observations, never a second cleanup owner.
    RuntimeStartupState(const RuntimeStartupState&);
    RuntimeStartupState& operator=(const RuntimeStartupState&);
    RuntimeStartupState(RuntimeStartupState&&) noexcept;
    RuntimeStartupState& operator=(RuntimeStartupState&&);
    std::vector<ModuleHandle> Modules;
    std::vector<WorldHandle> Worlds;
    std::unordered_map<std::string, ModuleHandle> ModulesById;
    std::unordered_map<std::string, WorldHandle> WorldsByKey;

    [[nodiscard]] bool Empty() const noexcept {
        return Modules.empty() && Worlds.empty() && ModulesById.empty() &&
               WorldsByKey.empty();
    }
private:
    friend class RuntimeStartupComposer;
    bool _snapshot = false;
    const void* _preparation = nullptr;
};

class PreparedRuntimeStartup final {
public:
    PreparedRuntimeStartup(PreparedRuntimeStartup&&) noexcept;
    PreparedRuntimeStartup& operator=(PreparedRuntimeStartup&&) noexcept;
    ~PreparedRuntimeStartup();
    PreparedRuntimeStartup(const PreparedRuntimeStartup&) = delete;
    PreparedRuntimeStartup& operator=(const PreparedRuntimeStartup&) = delete;
private:
    friend class RuntimeStartupComposer;
    struct Implementation;
    explicit PreparedRuntimeStartup(std::unique_ptr<Implementation>) noexcept;
    std::unique_ptr<Implementation> _implementation;
};

class RuntimeStartupComposer final {
public:
    RuntimeStartupComposer(
        ModuleManager& modules,
        WorldManager& worlds,
        EventLog& events, BudgetLedger* budget = nullptr) noexcept;

    // Prepare has no module/World side effects. Keep the same state object
    // through both stages; failed stages leave acquired handles in that state.
    Result<PreparedRuntimeStartup> Prepare(const RuntimeAssemblyPlan& plan);
    Result<void> LoadDefinitions(PreparedRuntimeStartup&, RuntimeStartupState&);
    Result<void> BindInstallations(PreparedRuntimeStartup&, RuntimeStartupState&,
        std::shared_ptr<const ResourceConfigurationAuthority> configuration = {},
        std::uint32_t locationWaitMilliseconds = 0);
    Result<RuntimeStartupState> Apply(
        const RuntimeAssemblyPlan& plan,
        RuntimeStartupState* unresolved);
    Result<void> ShutdownWorlds(RuntimeStartupState& state, std::uint64_t waitDeadlineNs = 0) noexcept;
    Result<void> ShutdownStaticInstallations(
        RuntimeStartupState& state, std::uint64_t waitDeadlineNs = 0) noexcept;
    Result<void> Shutdown(RuntimeStartupState& state, std::uint64_t waitDeadlineNs = 0) noexcept;

private:
    ModuleManager& _modules;
    WorldManager& _worlds;
    EventLog& _events;
    BudgetLedger* _budget; // Host-owned, borrowed only by this core composer.
};

}  // namespace tye

#endif  // TYE_RUNTIME_CONTROL_RUNTIME_STARTUP_COMPOSER_HPP
