#include <Transform/include/Interface/tye/transform/TransformApi.h>

#include <stddef.h>

#define IS_FLOAT_MEMBER(type, member) _Generic(((type*)0)->member, float: 1, default: 0)

_Static_assert(sizeof(TyeTransformVec3V3) == 12, "Vec3 V3 must contain three floats");
_Static_assert(_Alignof(TyeTransformVec3V3) == 4, "Vec3 V3 alignment must be four");
_Static_assert(IS_FLOAT_MEMBER(TyeTransformVec3V3, X), "Vec3 X must be float");
_Static_assert(IS_FLOAT_MEMBER(TyeTransformVec3V3, Y), "Vec3 Y must be float");
_Static_assert(IS_FLOAT_MEMBER(TyeTransformVec3V3, Z), "Vec3 Z must be float");
_Static_assert(sizeof(TyeTransformQuatV3) == 16, "Quat V3 must contain four floats");
_Static_assert(_Alignof(TyeTransformQuatV3) == 4, "Quat V3 alignment must be four");
_Static_assert(IS_FLOAT_MEMBER(TyeTransformQuatV3, X), "Quat X must be float");
_Static_assert(IS_FLOAT_MEMBER(TyeTransformQuatV3, Y), "Quat Y must be float");
_Static_assert(IS_FLOAT_MEMBER(TyeTransformQuatV3, Z), "Quat Z must be float");
_Static_assert(IS_FLOAT_MEMBER(TyeTransformQuatV3, W), "Quat W must be float");
_Static_assert(sizeof(TyeTransformTrsV3) == 40, "TRS V3 must be forty bytes");
_Static_assert(_Alignof(TyeTransformTrsV3) == 4, "TRS V3 alignment must be four");
_Static_assert(offsetof(TyeTransformTrsV3, Position) == 0, "TRS position offset changed");
_Static_assert(offsetof(TyeTransformTrsV3, Rotation) == 12, "TRS rotation offset changed");
_Static_assert(offsetof(TyeTransformTrsV3, Scale) == 28, "TRS scale offset changed");
_Static_assert(offsetof(TyeTransformWorldApiV4, StructSize) == 0, "API size offset changed");
_Static_assert(offsetof(TyeTransformWorldApiV4, Version) == 4, "API version offset changed");
_Static_assert(offsetof(TyeTransformWorldApiV4, ContractHash) == 8, "API hash offset changed");
_Static_assert(offsetof(TyeTransformWorldApiV4, SetLocal) == 16, "API function offset changed");
_Static_assert(TYE_TRANSFORM_WORLD_API_VERSION_V4 == 4, "Float API version must be three");
_Static_assert(TYE_TRANSFORM_WORLD_API_HASH_V4 == UINT64_C(0x2fb94be3d9a12504),
               "Float API hash changed");
_Static_assert(TYE_TRANSFORM_OK_V3 == 0 && TYE_TRANSFORM_INVALID_V3 == 1 &&
               TYE_TRANSFORM_STALE_V3 == 2 && TYE_TRANSFORM_MISSING_V3 == 3 &&
               TYE_TRANSFORM_SINGULAR_V3 == 4 && TYE_TRANSFORM_EXCEPTION_V3 == 5 &&
               TYE_TRANSFORM_LAYOUT_V3 == 6, "Transform status values changed");

int main(void) {
    return 0;
}
