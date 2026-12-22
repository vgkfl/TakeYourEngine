#ifndef TYE_ECS_SCRIPT_API_H
#define TYE_ECS_SCRIPT_API_H

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsEntityRefApi.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TyeEcsScriptInstanceV1 {
    uint32_t WorldIndex;
    uint32_t WorldGeneration;
    uint32_t Slot;
    uint32_t Generation;
} TyeEcsScriptInstanceV1;

/* Borrowed resolver. A bound runtime identity never silently follows a removed
   and reattached script. Only EntityRef + TypeId are persisted. */
typedef struct TyeScriptComponentRequestV1 {
    TyeEcsEntityRefV1 Entity;
    const void* TypeKey; /* Author library's typed token; never serialized. */
} TyeScriptComponentRequestV1;
typedef struct TyeScriptComponentAccessV1 {
    void* Context;
    uint32_t (*Acquire)(void*, const TyeScriptComponentRequestV1*,
                         TyeEcsScriptInstanceV1*, void**);
    uint32_t (*Resolve)(void*, const TyeScriptComponentRequestV1*,
                         TyeEcsScriptInstanceV1, void**);
} TyeScriptComponentAccessV1;

/* Supplied by the executing Command after declaring and borrowing its services.
   Neither this descriptor nor Data may escape the callback. No implicit access. */
typedef struct TyeScriptServicesV1 {
    uint64_t TypeId;
    uint64_t ContractHash;
    void* Data;
} TyeScriptServicesV1;

/* ECS access and entity identity are borrowed only for this callback. */
typedef struct TyeEcsScriptFrameV1 {
    uint32_t StructSize;
    uint32_t Reserved;
    uint64_t TickIndex;
    TyeEcsEntityV1 Entity;
    const TyeEcsReadApiV1* EcsRead;
    const TyeEcsWriteApiV1* EcsWrite;
    void* EcsWorld;
    const TyeEcsEntityRefApiV1* EntityRefs;
    const TyeScriptComponentAccessV1* Components;
    const TyeScriptServicesV1* Services;
} TyeEcsScriptFrameV1;

enum { TYE_SCRIPT_INT32 = 1, TYE_SCRIPT_UINT32 = 2, TYE_SCRIPT_UINT64 = 3,
       TYE_SCRIPT_BOOL = 4, TYE_SCRIPT_FLOAT = 5, TYE_SCRIPT_VEC3 = 6,
       TYE_SCRIPT_TEXT = 7, TYE_SCRIPT_ENTITY = 8, TYE_SCRIPT_COMPONENT = 9 };
enum { TYE_SCRIPT_MAX_FIELDS = 64, TYE_SCRIPT_TEXT_BYTES = 255 };
typedef struct TyeScriptFieldV1 {
    uint64_t Id;
    uint32_t Kind;
    uint32_t Editable;
    char Name[128];
    uint64_t ComponentTypeId; /* Nonzero only for TYE_SCRIPT_COMPONENT. */
    uint32_t Transient; /* Visible live value; omitted from persistent documents. */
} TyeScriptFieldV1;
/* Copied values only; no project pointer or string storage crosses the ABI. */
typedef struct TyeScriptValueV1 {
    uint32_t Kind;
    int32_t Integer;
    uint64_t Unsigned; /* Component fields store their stable target type ID. */
    float Vector[3];
    TyeEcsEntityRefV1 Entity;
    uint32_t TextSize;
    char Text[TYE_SCRIPT_TEXT_BYTES + 1];
} TyeScriptValueV1;
typedef struct TyeScriptAuthoringV1 {
    uint32_t StructSize;
    uint32_t FieldCount;
    const TyeScriptFieldV1* Fields;
    const char* DisplayName;
    const char* SourcePath;
    uint32_t (*Read)(const void*, uint64_t, TyeScriptValueV1*);
    uint32_t (*Write)(void*, uint64_t, const TyeScriptValueV1*);
} TyeScriptAuthoringV1;
typedef struct TyeScriptTypeInfoV1 {
    uint64_t TypeId;
    uint64_t ContractHash;
    uint32_t Version;
    uint32_t FieldCount;
    char Name[128];
    char SourcePath[256];
} TyeScriptTypeInfoV1;
typedef struct TyeScriptInstanceInfoV1 {
    TyeEcsScriptInstanceV1 Instance;
    TyeEcsEntityV1 Entity;
    uint64_t TypeId;
    uint32_t Enabled;
} TyeScriptInstanceInfoV1;

/* Order is local to this World. IDs are stable script type IDs, never entity slots. */
typedef struct TyeScriptExecutionInfoV1 {
    uint64_t Revision;
    uint32_t TypeCount;
    uint32_t Reserved;
} TyeScriptExecutionInfoV1;
typedef struct TyeScriptExecutionTypeV1 {
    uint64_t TypeId;
    uint32_t InstanceCount;
    uint32_t EnabledCount;
    uint64_t ExecutionGroup;
} TyeScriptExecutionTypeV1;

/* Every callback must be non-throwing; RetainCode keeps code and callback state alive. */
typedef struct TyeEcsScriptTypeV1 {
    uint32_t StructSize;
    uint32_t Reserved;
    uint64_t TypeId;
    uint64_t ContractHash;
    uint32_t Version;
    uint32_t OwnerModuleIndex;
    uint32_t OwnerModuleGeneration;
    uint32_t Reserved1;
    uint64_t OwnerCodeGeneration;
    void* CodeContext;
    uint32_t (*RetainCode)(void* codeContext);
    void (*ReleaseCode)(void* codeContext);
    void* (*Create)(TyeEcsEntityV1 entity);
    void (*Destroy)(void* instance);
    uint32_t (*Tick)(void* instance, const TyeEcsScriptFrameV1* frame);
    const TyeScriptAuthoringV1* Authoring;
    /* Same authoritative Data used by Read/Write. Borrow expires at Tick return. */
    void* (*ComponentData)(void* instance);
    const void* ComponentTypeKey;
    /* Zero runs in EcsScript.Tick; nonzero requires an explicitly bound owner
       Command to call RunGroup. A type belongs to exactly one group. */
    uint64_t ExecutionGroup;
} TyeEcsScriptTypeV1;

enum {
    TYE_ECS_SCRIPT_OK_V1 = 0,
    TYE_ECS_SCRIPT_INVALID_V1 = 1,
    TYE_ECS_SCRIPT_STALE_V1 = 2,
    TYE_ECS_SCRIPT_BUSY_V1 = 3,
    TYE_ECS_SCRIPT_CALLBACK_V1 = 4,
    TYE_ECS_SCRIPT_EXCEPTION_V1 = 5,
    TYE_ECS_SCRIPT_LAYOUT_V1 = 6
};

typedef struct TyeEcsScriptWorldApiV1 {
    uint32_t StructSize;
    uint32_t Version;
    uint64_t ContractHash;
    uint32_t (*RegisterType)(void* world, const TyeEcsScriptTypeV1* type);
    uint32_t (*UnregisterType)(void* world, uint64_t typeId);
    /* ecsRead and ecsWorld require a current ECS Control borrow; neither is retained. */
    uint32_t (*Attach)(void* world, const TyeEcsReadApiV1* ecsRead,
                       const void* ecsWorld, uint64_t typeId,
                       TyeEcsEntityV1 entity, TyeEcsScriptInstanceV1* out);
    uint32_t (*Detach)(void* world, TyeEcsScriptInstanceV1 instance);
    uint32_t (*Alive)(const void* world, TyeEcsScriptInstanceV1 instance);
    uint32_t (*Count)(const void* world);
    uint32_t (*TypeCount)(const void* world);
    uint32_t (*ReadType)(const void* world, uint32_t index, TyeScriptTypeInfoV1*);
    uint32_t (*ReadField)(const void* world, uint64_t typeId, uint32_t index, TyeScriptFieldV1*);
    uint32_t (*ReadInstance)(const void* world, uint32_t index, TyeScriptInstanceInfoV1*);
    uint32_t (*ReadValue)(const void* world, TyeEcsScriptInstanceV1, uint64_t fieldId, TyeScriptValueV1*);
    uint32_t (*WriteValue)(void* world, TyeEcsScriptInstanceV1, uint64_t fieldId, const TyeScriptValueV1*);
    uint32_t (*SetEnabled)(void* world, TyeEcsScriptInstanceV1, uint32_t);
    uint32_t (*AttachReferenced)(void*, const TyeEcsReadApiV1*, const TyeEcsEntityRefApiV1*, const void*, uint64_t, TyeEcsEntityV1, TyeEcsScriptInstanceV1*);
    /* Portable authoring document. Import validates and stages the complete replacement. */
    uint32_t (*ExportDocument)(const void*, void* bytes, uint32_t capacity, uint32_t* size);
    uint32_t (*ImportDocument)(void*, const TyeEcsReadApiV1*, const TyeEcsEntityRefApiV1*, const void*, const void*, uint32_t);
    uint32_t (*DescribeExecution)(const void*, TyeScriptExecutionInfoV1*);
    uint32_t (*ReadExecutionType)(const void*, uint64_t revision, uint32_t index, TyeScriptExecutionTypeV1*);
    /* Complete permutation; stale revision / duplicate / missing types fail without mutation. */
    uint32_t (*SetExecutionOrder)(void*, uint64_t expectedRevision, const uint64_t* typeIds, uint32_t count);
    uint32_t (*RunGroup)(void*, const TyeEcsReadApiV1*, const TyeEcsWriteApiV1*,
                         void* ecsWorld, const TyeEcsEntityRefApiV1*,
                         uint64_t group, const TyeScriptServicesV1*);
} TyeEcsScriptWorldApiV1;

#ifdef __cplusplus
}
#endif

#endif
