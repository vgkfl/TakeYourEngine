#ifndef TYE_CORE_WORLD_MANAGER_CORE_WORLD_CONTEXT_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_WORLD_CONTEXT_HPP

// Public WorldManager contract, aggregated by TYE::ModuleSdk.

#include <stdexcept>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <WorldManager/include/Interface/tye/world/StaticContext.hpp>

namespace tye {

class WorldContext final {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.world.context";

    WorldContext() noexcept = default;
    WorldContext(
        StaticContext& statics,
        WorldHandle world) noexcept
        : _statics(&statics), _world(world) {}

    [[nodiscard]] WorldHandle GetWorld() const noexcept { return _world; }
    [[nodiscard]] bool IsValid() const noexcept {
        return _statics != nullptr && _statics->IsValid() &&
               _world.IsValid();
    }

    template <TypedControlApi TApi>
    [[nodiscard]] ControlTarget<TApi> Get() const noexcept {
        return _statics == nullptr
                   ? ControlTarget<TApi>{}
                   : _statics->Get<TApi>(_world);
    }

    template <TypedControlApi TApi>
    [[nodiscard]] ControlTarget<TApi> GetStatic() const noexcept {
        return _statics == nullptr
                   ? ControlTarget<TApi>{}
                   : _statics->Get<TApi>();
    }

    [[nodiscard]] StaticContext& GetStaticContext() const {
        if (_statics == nullptr) {
            throw std::runtime_error("WorldContext has no StaticContext.");
        }
        return *_statics;
    }

private:
    StaticContext* _statics = nullptr;
    WorldHandle _world;
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_WORLD_CONTEXT_HPP
