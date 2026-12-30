#ifndef XR_RECOMP_DIAGNOSTICS_H
#define XR_RECOMP_DIAGNOSTICS_H
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif

/* ABI names and widths match upstream. The offset describes the low 64 MiB
 * only, not mirrors or MMIO. Use checked xr_ram_span/MEM macros for access. */
extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_code_lo, g_xbox_code_hi;
#define ICALL_TRACE_SIZE 16
extern volatile uint32_t g_icall_trace[ICALL_TRACE_SIZE];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;
void recomp_icall_not_code_log(uint32_t va);
void recomp_icall_fail_log(uint32_t va);

/* The process-global compatibility window describes one loaded image.
 * Loader/unloader must run with guest threads quiescent. */
bool xr_recomp_image_available(void);
bool xr_recomp_publish_image(XrMemory *mem,uint32_t lo,uint32_t hi);
void xr_recomp_clear_image(XrMemory *mem);
/* Synchronized snapshot for readers (including the 64-bit count on PPC). */
typedef struct {uint64_t count;uint32_t index,targets[ICALL_TRACE_SIZE];} XrIcallTrace;
void xr_recomp_trace_snapshot(XrIcallTrace *out);
/* Periodic observers must not delay scanout. On contention leave out untouched. */
bool xr_recomp_trace_try_snapshot(XrIcallTrace *out);
#ifdef __cplusplus
}
#endif
#endif
