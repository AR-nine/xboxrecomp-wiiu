#ifndef XR_IMPORTS_H
#define XR_IMPORTS_H
#include "xr_nt_guest.h"
#include "xr_guest_pages.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {XrMemory *memory;XrNt *nt;XrGuestPages *pages;} XrImports;
typedef struct {uint32_t eax,esp,edx;} XrImportFrame;
/* Resolve only a real supported ordinal. Stack points at arg0 (translated
 * caller already removed/omitted return address), like upstream STACK_ARG. */
unsigned xr_import_ordinal(const char *name);
bool xr_import_supported(unsigned ordinal);
bool xr_import_dispatch(XrImports *runtime,unsigned ordinal,XrImportFrame *frame);
/* Fastcall imports receive ECX from the active guest thread, never its stack. */
bool xr_import_dispatch_ecx(XrImports *runtime,unsigned ordinal,XrImportFrame *frame,uint32_t ecx);
#ifdef __cplusplus
}
#endif
#endif
