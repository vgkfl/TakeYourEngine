#ifndef TYE_DATA_LAYOUT_C_API_H
#define TYE_DATA_LAYOUT_C_API_H
#include <stdint.h>

#define TYE_DATA_LAYOUT_RECORD_VERSION 1u
#define TYE_DATA_LAYOUT_MAX_FIELDS 256u
#pragma pack(push,8)

/* Immutable metadata for a published, fixed C data contract. This table is
 * never permission to cast an owner's private/native object. Fields are
 * borrowed only while the exact catalog provider generation is retained. */
typedef struct TyeDataLayoutFieldV1 {
    uint64_t Name;
    uint64_t Type;
    uint64_t Offset;
    uint64_t Size;
    uint64_t Alignment;
} TyeDataLayoutFieldV1;

typedef struct TyeDataLayoutV1 {
    uint32_t StructSize;
    uint32_t RecordVersion;
    uint64_t Type;
    uint32_t Version;
    uint32_t FieldCount;
    uint64_t Semantics;
    uint64_t ElementBytes;
    uint64_t ElementAlignment;
    uint64_t LayoutHash;
    const TyeDataLayoutFieldV1* Fields;
} TyeDataLayoutV1;
#pragma pack(pop)
#endif
