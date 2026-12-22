#ifndef TYE_FBX_SKIN_VIEW_H
#define TYE_FBX_SKIN_VIEW_H

#include <stdint.h>

#define TYE_FBX_SKELETON_VIEW_ID UINT64_C(0x6e8ce5bb359ed1a1)
#define TYE_FBX_SKELETON_VIEW_LAYOUT_HASH UINT64_C(0x62f273bc503aee21)
#define TYE_FBX_SKIN_VIEW_ID UINT64_C(0xcfe52ffed0559814)
#define TYE_FBX_SKIN_VIEW_LAYOUT_HASH UINT64_C(0xc471bbc863255e2a)
#define TYE_FBX_SKIN_VIEW_VERSION 1u
#define TYE_FBX_SKELETON_INFO_ARRAY_ID UINT64_C(0x5d012b7c4a9f7401)
#define TYE_FBX_SKELETON_BONE_ARRAY_ID UINT64_C(0xbea047cad0ec57a6)
#define TYE_FBX_SKELETON_NAME_ARRAY_ID UINT64_C(0x0b56f1d223337ed0)
#define TYE_FBX_SKIN_JOINT_ARRAY_ID UINT64_C(0xb9d852c719e04183)
#define TYE_FBX_SKIN_NAME_ARRAY_ID UINT64_C(0x630104f58bc71dee)
#define TYE_FBX_SKELETON_INFO_FORMAT UINT64_C(0x41f21e6bde53d82b)
#define TYE_FBX_SKELETON_BONE_FORMAT UINT64_C(0xb83ff63230bc7e81)
#define TYE_FBX_SKELETON_NAME_FORMAT UINT64_C(0x3e92937c8728b29d)
#define TYE_FBX_SKIN_JOINT_FORMAT UINT64_C(0xf9f972130fa213e4)
#define TYE_FBX_SKIN_NAME_FORMAT UINT64_C(0x82c7a54fae9109ad)
#define TYE_FBX_SKELETON_CODEC_ID UINT64_C(0x767a58d0dcd5183e)
#define TYE_FBX_SKELETON_REPRESENTATION UINT64_C(0xfa964c4aa67a26d2)
#define TYE_FBX_SKELETON_RECIPE UINT64_C(0xb204ac65af99910e)
#define TYE_FBX_SKIN_CODEC_ID UINT64_C(0x6066fe51d430da51)
#define TYE_FBX_SKIN_REPRESENTATION UINT64_C(0xa9a23fe475dc501a)
#define TYE_FBX_SKIN_RECIPE UINT64_C(0x675d146311ae835f)

/* Axes use signed X/Y/Z indices: +/-1, +/-2, +/-3. */
typedef struct TyeFbxSkeletonInfoV1 {
    uint32_t BoneCount;
    int32_t RootMotionBoneIndex;
    float SourceUnitMeters;
    float ImportScale;
    int32_t AxisRight;
    int32_t AxisUp;
    int32_t AxisFront;
} TyeFbxSkeletonInfoV1;

typedef struct TyeFbxSkeletonBoneV1 {
    int32_t ParentIndex;
    uint32_t NameOffset;
    uint32_t NameBytes;
    float Translation[3];
    float Rotation[4];
    float Scale[3];
} TyeFbxSkeletonBoneV1;

/* InverseBind is column-major and maps mesh-local geometry to bind bone space. */
typedef struct TyeFbxSkinJointV1 {
    uint32_t NameOffset;
    uint32_t NameBytes;
    float InverseBind[16];
} TyeFbxSkinJointV1;

#endif
