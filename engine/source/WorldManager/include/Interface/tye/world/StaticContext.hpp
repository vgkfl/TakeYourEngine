#ifndef TYE_CORE_WORLD_MANAGER_CORE_STATIC_CONTEXT_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_STATIC_CONTEXT_HPP

// Public WorldManager contract, aggregated by TYE::ModuleSdk.

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/Support/tye/module/ControlAccess.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerScope.hpp>

namespace tye {

class StaticContext;

struct StaticWorldTarget final {
    StaticContext* Context = nullptr;
    WorldHandle World;
};

class StaticContext final {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.static.context";

    using IsWorldActiveFunction = bool (*)(void*, WorldHandle) noexcept;
    using ResolveScopeFunction = SchedulerScopeId (*)(
        void*, WorldHandle) noexcept;

    StaticContext() noexcept = default;
    StaticContext(
        void* manager,
        IsWorldActiveFunction isWorldActive,
        ResolveScopeFunction resolveScope,
        abi::ControlAccessHostApi controls = {}) noexcept
        : _manager(manager),
          _isWorldActive(isWorldActive),
          _resolveScope(resolveScope),
          _controls(controls) {}

    [[nodiscard]] bool IsValid() const noexcept {
        return _manager != nullptr && _isWorldActive != nullptr &&
               _resolveScope != nullptr;
    }

    [[nodiscard]] StaticWorldTarget World(WorldHandle world) noexcept {
        return StaticWorldTarget{this, world};
    }

    [[nodiscard]] bool IsWorldActive(WorldHandle world) const noexcept {
        return IsValid() && world.IsValid() &&
               _isWorldActive(_manager, world);
    }

    [[nodiscard]] SchedulerScopeId ScopeOf(
        WorldHandle world) const noexcept {
        return IsValid() && world.IsValid()
                   ? _resolveScope(_manager, world)
                   : SchedulerScopeId{};
    }

    template <TypedControlApi TApi>
    [[nodiscard]] ControlTarget<TApi> Get() const noexcept {
        return ControlTarget<TApi>(
            _controls, abi::ObjectScope::Static, {});
    }

    template <TypedControlApi TApi>
    [[nodiscard]] ControlTarget<TApi> Get(WorldHandle world) const noexcept {
        return ControlTarget<TApi>(
            _controls, abi::ObjectScope::World, world);
    }

private:
    void* _manager = nullptr;
    IsWorldActiveFunction _isWorldActive = nullptr;
    ResolveScopeFunction _resolveScope = nullptr;
    abi::ControlAccessHostApi _controls{};
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_STATIC_CONTEXT_HPP
