#ifndef TYE_TRANSFORM_AUTHORING_API_H
#define TYE_TRANSFORM_AUTHORING_API_H
#include <Transform/include/Interface/tye/transform/TransformApi.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct TyeTransformAuthoringValueV1 {
    TyeTransformNodeV4 Node;
    TyeTransformTrsV3 Local;
} TyeTransformAuthoringValueV1;
typedef struct TyeTransformAuthoringTokenV1 {
    uint64_t Value;
    uint32_t WorldIndex,WorldGeneration;
} TyeTransformAuthoringTokenV1;
typedef struct TyeTransformAuthoringApiV1 {
    /* The hierarchy is a borrowed, sealed ECS candidate (or current owner
       view). All propagation is validated before any live owner is adopted. */
    uint32_t (*Prepare)(void*,const TyeTransformHierarchyV1*,const void*,
        const TyeTransformAuthoringValueV1*,uint32_t,const TyeTransformNodeV4*,uint32_t,
        TyeTransformAuthoringTokenV1*);
    uint32_t (*Ready)(const void*,TyeTransformAuthoringTokenV1);
    uint32_t (*Adopt)(void*,TyeTransformAuthoringTokenV1);
    uint32_t (*Abort)(void*,TyeTransformAuthoringTokenV1);
} TyeTransformAuthoringApiV1;
#ifdef __cplusplus
}
#endif
#endif
