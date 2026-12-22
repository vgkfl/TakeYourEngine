#ifndef TYE_ECS_SCRIPT_AUTHORING_API_H
#define TYE_ECS_SCRIPT_AUTHORING_API_H
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsAuthoringApi.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct TyeScriptAuthoringFieldV1 {
    uint64_t Id;
    TyeScriptValueV1 Value;
} TyeScriptAuthoringFieldV1;
typedef struct TyeScriptAuthoringInstanceV1 {
    TyeEcsEntityV1 Entity;
    TyeEcsEntityRefV1 Reference;
    uint64_t Type,ContractHash;
    uint32_t Version,Enabled;
    const TyeScriptAuthoringFieldV1* Fields;
    uint32_t FieldCount;
} TyeScriptAuthoringInstanceV1;
typedef struct TyeScriptAuthoringTokenV1 {
    uint64_t Value;
    uint32_t WorldIndex,WorldGeneration;
} TyeScriptAuthoringTokenV1;
typedef struct TyeScriptAuthoringRemovalV1 {
    TyeEcsEntityV1 Entity;
    uint64_t Type;
} TyeScriptAuthoringRemovalV1;
typedef struct TyeScriptAuthoringApiV1 {
    /* Scope bounds references and contains retired/new members. Only supplied
       entity/type pairs, explicit removals and scripts on removed ECS members
       are replaced. A removal requires an existing pair in this same scope.
       Other scripts retain their state; execution order remains World-owned.
       ECS must already be sealed and all owner calls use exclusive borrows. */
    uint32_t (*Prepare)(void*,const TyeEcsAuthoringApiV1*,const void*,TyeEcsAuthoringTokenV1,
        const TyeEcsEntityV1*,uint32_t,const TyeScriptAuthoringInstanceV1*,uint32_t,
        const TyeScriptAuthoringRemovalV1*,uint32_t,
        TyeScriptAuthoringTokenV1*);
    uint32_t (*Ready)(const void*,TyeScriptAuthoringTokenV1);
    uint32_t (*Adopt)(void*,TyeScriptAuthoringTokenV1);
    uint32_t (*Abort)(void*,TyeScriptAuthoringTokenV1);
    /* Finish retires replaced user states after all participant adoptions.
       Adoption itself never runs a script lifecycle callback. */
    uint32_t (*Finish)(void*,TyeScriptAuthoringTokenV1);
    uint32_t (*ReadScope)(const void*,const TyeEcsEntityV1*,uint32_t,
        TyeScriptInstanceInfoV1*,uint32_t,uint32_t*);
    uint32_t (*SynchronizeTypes)(void*,const TyeEcsScriptTypeV1*,uint32_t,
        const TyeEcsReadApiV1*,const TyeEcsEntityRefApiV1*,const void*);
} TyeScriptAuthoringApiV1;
#ifdef __cplusplus
}
#endif
#endif
