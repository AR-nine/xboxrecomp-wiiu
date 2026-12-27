#ifndef XR_IO_H
#define XR_IO_H
#include "xr_imports.h"
/* Xbox ABI offsets (public Cxbx/OpenXDK declarations, cross-checked with
 * local upstream call signatures). The completion registration is explicit
 * because the public Xbox stack declaration does not establish its ABI. */
#define XR_IRP_HEADER 0x68u
#define XR_IO_STACK 0x18u
#define XR_IRP_STATUS 0x10u
#define XR_IRP_CURRENT 0x58u
#define XR_IO_PENDING 0x103u
#define XR_IO_INVALID_REQUEST 0xc0000010u
#define XR_IO_MORE_PROCESSING 0xc0000016u
typedef struct XrIoState XrIoState;
XrIoState *xr_io_create(void);
void xr_io_destroy(XrIoState *io);
XrIoState *xr_nt_io(XrNt *nt);
bool xr_recomp_io_callback(XrImports *r,uint32_t routine,const uint32_t *args,unsigned count,uint32_t *result);
uint32_t xr_io_import(XrImports *r,unsigned ordinal,const uint32_t *a);
/* Explicit completion registration for native/independent test drivers. */
XrNtStatus xr_io_set_completion(XrImports *r,uint32_t irp,uint32_t routine,uint32_t context,uint8_t control);
#endif
