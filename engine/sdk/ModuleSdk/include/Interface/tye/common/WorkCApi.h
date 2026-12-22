#ifndef TYE_COMMON_WORK_C_API_H
#define TYE_COMMON_WORK_C_API_H
#include <stdint.h>
#if defined(_WIN32)
#define TYE_WORK_CALL __cdecl
#else
#define TYE_WORK_CALL
#endif
#ifdef __cplusplus
extern "C" {
#endif
#pragma pack(push, 8)
/* Host-owned read-only context. Query performs no allocation or wait. Task and
 * Import contexts expire when Invoke/Import returns. External completion contexts
 * expire when their executor declares no further work access; this declaration
 * is NOT proof that its DSO stack has exited. Never retain ordinary payload views. */
typedef struct TyeWorkCancellationV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    const void* Context;
    uint32_t (TYE_WORK_CALL *IsCancellationRequested)(const void*);
} TyeWorkCancellationV1;
#define TYE_WORK_SOURCE_PENDING 0u
#define TYE_WORK_SOURCE_DRAINED 1u
#define TYE_WORK_SOURCE_FAILED 2u
/* Explicit external-source adapter. Host takes Release responsibility only when
 * Arm succeeds. The source retains its thread/driver ownership; no native-thread
 * ownership is transferred. All callbacks must return without waiting.
 * PollDrained may report DRAINED only after actual join/fence/unregister-and-drain
 * proves no execution can return to source code. An executor's Exit declaration
 * or a callback counter alone is not that proof. Release also requires the
 * executor's final-access declaration; Ready before declaration remains pending.
 * After a successful Arm, the caller must arrange the final-access declaration
 * even if cancellation or launch failure prevents execution from starting. It
 * may declare from the Arm caller once no executor can access the endpoints;
 * do not depend on a callback that will never start. Ready before Arm returns
 * does not transfer this obligation or invalidate the returned context.
 * Host holds the producer's code
 * pin through the complete callback and Release return. Do not reenter this
 * source's operations from these callbacks. Failure remains a retirement blocker. */
typedef struct TyeWorkSourceV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    void* Context;
    void (TYE_WORK_CALL *RequestCancel)(void*);
    uint32_t (TYE_WORK_CALL *PollDrained)(void*);
    void (TYE_WORK_CALL *Release)(void*);
} TyeWorkSourceV1;
#pragma pack(pop)
#ifdef __cplusplus
}
#endif
#endif
