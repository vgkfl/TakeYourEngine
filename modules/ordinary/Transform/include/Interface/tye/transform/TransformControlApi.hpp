#ifndef TYE_TRANSFORM_CONTROL_API_HPP
#define TYE_TRANSFORM_CONTROL_API_HPP

#include <Transform/include/Interface/tye/transform/TransformApi.h>
#include <Transform/include/Interface/tye/transform/TransformAuthoringApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::transform {

struct TransformControlApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.transform.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 5;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId("tye.transform.control.v5;hierarchy-v1;trs-v3;prepared-authoring");

    TyeTransformWorldApiV4 World;
    void* (*GetWorld)(void*) noexcept = nullptr;
    TyeTransformAuthoringApiV1 Authoring{};
};

}  // namespace tye::transform

#endif
