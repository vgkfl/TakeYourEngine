#ifndef TYE_FBX_MESH_VIEW_H
#define TYE_FBX_MESH_VIEW_H

#include <stdint.h>

#define TYE_FBX_MESH_VIEW_ID UINT64_C(0xd5429904f524a9d7)
#define TYE_FBX_MESH_VIEW_LAYOUT_HASH UINT64_C(0x791e4c69b3a04f21)
#define TYE_FBX_MESH_VIEW_VERSION 1u
#define TYE_FBX_MESH_VERTEX_ARRAY_ID UINT64_C(0xb14451dd5987b415)
#define TYE_FBX_MESH_INDEX_ARRAY_ID UINT64_C(0xe95b08d30cfdc1ee)
#define TYE_FBX_MESH_PART_ARRAY_ID UINT64_C(0xa3e58707116f43a2)
#define TYE_FBX_MESH_VERTEX_FORMAT UINT64_C(0xa37e02b41feb3fb1)
#define TYE_FBX_MESH_INDEX_FORMAT UINT64_C(0x34e20362376ca2d1)
#define TYE_FBX_MESH_PART_FORMAT UINT64_C(0xade1553e65c31397)
#define TYE_FBX_MESH_CODEC_ID UINT64_C(0xd5ed1773050c4aec)
#define TYE_FBX_MESH_REPRESENTATION UINT64_C(0x7f2236b9f62fdaf0)
#define TYE_FBX_MESH_RECIPE UINT64_C(0xe75931c7d7f63a8e)

typedef struct TyeFbxMeshVertexV1 {
    float Position[3];
    float Normal[3];
    float TexCoord[2];
    uint32_t BoneIndices[4];
    float BoneWeights[4];
} TyeFbxMeshVertexV1;

typedef struct TyeFbxMeshPartV1 {
    uint32_t FirstIndex;
    uint32_t IndexCount;
    uint32_t MaterialIndex;
} TyeFbxMeshPartV1;

#endif
