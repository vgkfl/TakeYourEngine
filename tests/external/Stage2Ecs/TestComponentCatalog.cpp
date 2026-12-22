#include "TestComponents.hpp"
#include "../../../modules/core/Ecs/base/EcsComponentCatalog.hpp"

#include <array>

tye::ecs::ComponentCatalog Stage2ComponentCatalog() {
    static const std::array catalog{
        tye::ecs::MakeComponentType<Position>(
            PositionType, PositionLayout, 1,
            tye::ecs::ComponentSnapshotMode::NativeBytes),
        tye::ecs::MakeComponentType<Velocity>(
            VelocityType, VelocityLayout, 1,
            tye::ecs::ComponentSnapshotMode::NativeBytes)};
    return catalog;
}
