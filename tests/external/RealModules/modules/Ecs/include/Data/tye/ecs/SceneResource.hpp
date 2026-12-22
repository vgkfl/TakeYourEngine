#pragma once
#include <cstdint>
namespace tye::real {
struct SceneResource final {
    static constexpr const char* TyeStableTypeName =
        "tye.real.ecs.scene_resource";

    std::uint32_t SpawnCount = 0;
    std::uint32_t SceneVersion = 1;
};
}
