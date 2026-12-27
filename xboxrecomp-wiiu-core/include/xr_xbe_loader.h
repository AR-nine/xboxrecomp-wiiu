#ifndef XR_XBE_LOADER_H
#define XR_XBE_LOADER_H
#include "xr_icall.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {XR_XBE_OK=0,XR_XBE_ARGUMENT,XR_XBE_IO,XR_XBE_HEADER,XR_XBE_SECTION,
    XR_XBE_ENTRY,XR_XBE_THUNK,XR_XBE_IMPORT,XR_XBE_TLS,XR_XBE_NOMEM} XrXbeStatus;
#define XR_XBE_MAX_IMPORT_ORDINAL 4095u
typedef struct {
    XrXbeStatus status;
    uint32_t detail;
    unsigned import_count,missing_count;
    uint32_t missing_bits[128]; /* distinct unsupported ordinals, numeric order */
} XrXbeDiagnostic;
bool xr_xbe_missing_import(const XrXbeDiagnostic *diagnostic,unsigned ordinal);
typedef struct {
    XrMemory *memory;XrGuestPages *pages;XrGuestThread initial_thread;
    uint32_t base,size,entry,thunks,thunk_count,tls;bool debug;
} XrXbeImage;
/* Exclusive freshly initialized RAM, zero-initialized output. Caller owns FILE
 * and RAM. Image is data, not native executable code. No signature verification.
 * All sections must fit the low 64 MiB, no non-kernel imports; eager residency with data-section reload support.
 * On success the loader owns the page arena above the image and initial thread.
 * Only one loaded image per process (ABI global diagnostics).
 * On failure no new published image exists. Quiesce guests before unload. */
XrXbeStatus xr_xbe_load(FILE *file,XrMemory *memory,XrXbeImage *image,XrXbeDiagnostic *diagnostic);
void xr_xbe_unload(XrXbeImage *image);
/* Exact validated section header VA; immutable backing retained until unload. */
XrNtStatus xr_xbe_section_reference(XrMemory *memory,uint32_t header,bool load);
const char *xr_xbe_status_name(XrXbeStatus status);
#ifdef __cplusplus
}
#endif
#endif
