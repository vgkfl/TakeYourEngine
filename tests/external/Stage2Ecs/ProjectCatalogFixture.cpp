#include "EcsComponentCatalog.hpp"
#include "TestComponents.hpp"

#include <array>

namespace tye::ecs {

ComponentCatalog ProjectCatalog() noexcept {
    static const std::array catalog{
        MakeComponentType<Position>(PositionType, PositionLayout, 1,
                                    ComponentSnapshotMode::NativeBytes)};
    return catalog;
}

}  // namespace tye::ecs
