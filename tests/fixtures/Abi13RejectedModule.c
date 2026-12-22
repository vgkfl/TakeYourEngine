#include <stdint.h>

/* Frozen entry name only: ABI 14 must reject this DSO before invoking it.
 * The pointee records deliberately remain opaque; no current header is used. */
#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#define CALL __cdecl
#else
#define EXPORT __attribute__((visibility("default")))
#define CALL
#endif
EXPORT uint32_t CALL TYE_LoadModule_v13(const void* host, void* module, void* error) {
    (void)host;
    (void)module;
    (void)error;
    return 0;
}
