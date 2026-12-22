#ifndef TYE_FBX_CLIP_VIEW_H
#define TYE_FBX_CLIP_VIEW_H

#include <stdint.h>

#define TYE_FBX_CLIP_VIEW_ID UINT64_C(0x2c903d9bd3fa8ef4)
#define TYE_FBX_CLIP_VIEW_LAYOUT_HASH UINT64_C(0x952507c27af980d6)
#define TYE_FBX_CLIP_VIEW_VERSION 1u
#define TYE_FBX_CLIP_INFO_ARRAY_ID UINT64_C(0x499c0ddc540b4e11)
#define TYE_FBX_CLIP_TRACK_ARRAY_ID UINT64_C(0x4829125cd3446040)
#define TYE_FBX_CLIP_SAMPLE_ARRAY_ID UINT64_C(0xcc2c10757d2d41b3)
#define TYE_FBX_CLIP_INFO_FORMAT UINT64_C(0x03c328fbf346b190)
#define TYE_FBX_CLIP_TRACK_FORMAT UINT64_C(0xeaa0e8d3b0ba73df)
#define TYE_FBX_CLIP_SAMPLE_FORMAT UINT64_C(0xc09d138a2cc06436)
#define TYE_FBX_CLIP_CODEC_ID UINT64_C(0xf2cd085644c2eaf8)
#define TYE_FBX_CLIP_REPRESENTATION UINT64_C(0x4bceded366062c1b)
#define TYE_FBX_CLIP_RECIPE UINT64_C(0x3631d3691540ba76)

/* Axis values are signed X/Y/Z indices: +/-1, +/-2, +/-3. */
typedef struct TyeFbxClipInfoV1 {
    float DurationSeconds;
    float SampleRate;
    uint32_t BoneCount;
    int32_t RootMotionBoneIndex;
    float SourceUnitMeters;
    float ImportScale;
    float CycleDeltaX;
    float CycleDeltaY;
    float CycleDeltaZ;
    int32_t AxisRight;
    int32_t AxisUp;
    int32_t AxisFront;
} TyeFbxClipInfoV1;

typedef struct TyeFbxClipTrackV1 {
    uint32_t BoneIndex;
    uint32_t FirstSample;
    uint32_t SampleCount;
} TyeFbxClipTrackV1;

typedef struct TyeFbxClipSampleV1 {
    float TimeSeconds;
    float Translation[3];
    float Rotation[4];
    float Scale[3];
} TyeFbxClipSampleV1;

#endif
