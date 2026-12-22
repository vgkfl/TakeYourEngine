#ifndef TYE_WAV_PCM_VIEW_H
#define TYE_WAV_PCM_VIEW_H
#include <stdint.h>
#define TYE_WAV_VIEW_ID UINT64_C(0x9b7a12c6869c10f1)
#define TYE_WAV_VIEW_LAYOUT_HASH UINT64_C(0x71c29ad037af0111)
#define TYE_WAV_VIEW_VERSION 1u
#define TYE_WAV_INFO_ARRAY_ID UINT64_C(0x9b7a12c6869c10f2)
#define TYE_WAV_SAMPLE_ARRAY_ID UINT64_C(0x9b7a12c6869c10f3)
#define TYE_WAV_INFO_FORMAT UINT64_C(0x9b7a12c6869c10f4)
#define TYE_WAV_SAMPLE_FORMAT UINT64_C(0x9b7a12c6869c10f5)
#define TYE_WAV_CODEC_ID UINT64_C(0x9b7a12c6869c10f6)
#define TYE_WAV_REPRESENTATION UINT64_C(0x9b7a12c6869c10f7)
#define TYE_WAV_RECIPE UINT64_C(0x9b7a12c6869c10f8)
// Read-only arrays: exactly one info record, followed by Frames*Channels
// normalized float32 samples, interleaved. Rate is Hz; Reserved must be zero.
typedef struct TyeWavPcmInfoV1 {uint32_t Rate,Channels,Frames,Reserved;} TyeWavPcmInfoV1;
#endif
