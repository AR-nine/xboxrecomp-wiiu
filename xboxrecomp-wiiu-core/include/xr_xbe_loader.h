#ifndef XR_XBE_LOADER_H
#define XR_XBE_LOADER_H
#include "xr_icall.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {XR_XBE_OK=0,XR_XBE_ARGUMENT,XR_XBE_IO,XR_XBE_HEADER,XR_XBE_SECTION,
    XR_XBE_ENTRY,XR_XBE_THUNK,XR_XBE_IMPORT,XR_XBE_TLS,XR_XBE_NOMEM} XrXbeStatus;
typedef struct {XrXbeStatus status;uint32_t detail;} XrXbeDiagnostic;
typedef struct {
    XrMemory *memory;XrGuestPages *pages;XrGuestThread initial_thread;
    uint32_t base,size,entry,thunks,thunk_count,tls;bool debug;
} XrXbeImage;
/* Exclusive freshly initialized RAM, zero-initialized output. Caller owns FILE
 * and RAM. Image is data, not native executable code. No signature verification.
 * All sections must fit the low 64 MiB, no demand loading or non-kernel imports.
 * On success the loader owns the page arena above the image and initial thread.
 * Only one loaded image per process (ABI global diagnostics).
 * On failure no new published image exists. Quiesce guests before unload. */
XrXbeStatus xr_xbe_load(FILE *file,XrMemory *memory,XrXbeImage *image,XrXbeDiagnostic *diagnostic);
void xr_xbe_unload(XrXbeImage *image);
const char *xr_xbe_status_name(XrXbeStatus status);
#ifdef __cplusplus
}
#endif
#endif
