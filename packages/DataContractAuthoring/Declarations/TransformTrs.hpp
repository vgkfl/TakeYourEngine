#pragma once
#include <Transform/include/Interface/tye/transform/TransformApi.h>
#include "../Source/DataDeclaration.hpp"

// Local/world space is selected by the existing Transform API operation.
// No fixed world-axis basis or shared math implementation is introduced.
TYE_DATA_CONTRACT(TyeTransformTrsV3, "tye.transform.trs", 3,
    "tye.transform.trs.v3;position=world-units;quaternion=xyzw-unit;scale=unitless;space=api-selected-local-or-world;basis=world-convention;composition=parent-times-local;shear=not-represented")
