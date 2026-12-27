#ifndef XR_RECOMP_SERVICES_H
#define XR_RECOMP_SERVICES_H
#include "xr_icall.h"
#ifdef __cplusplus
extern "C" {
#endif
/* These functions implement the portable generated-C ABI. Native PPC TLS
 * relocations from desktop-style __thread declarations are not supported. */
typedef XrManualGuestFn recomp_func_t;
recomp_func_t recomp_lookup_kernel(uint32_t va);
recomp_func_t recomp_lookup_manual(uint32_t va);
uint64_t xbox_ReadTimeStampCounter(void);
void xbox_Cpuid(uint32_t leaf,uint32_t subleaf,uint32_t out[4]);
extern volatile int g_xbox_spin_sleep,g_xbox_irq_pending;
void xbox_SpinWait(uint32_t va);
uint32_t xbox_PortIn(uint32_t port,int width);
void xbox_PortOut(uint32_t port,uint32_t value,int width);
void recomp_debug_service(uint32_t service,uint32_t arg_va);
void recomp_unimpl(const char *text,uint32_t va);
/* Copy the most recent per-thread diagnostic, and return its sequence.
 * Zero means none or no attached thread. */
unsigned xr_recomp_last_diagnostic(char *buffer,size_t capacity);
bool xr_recomp_shutdown_notifications(void);
/* Root-only normal-exit barrier; drains active workers before shutdown callbacks. */
bool xr_recomp_quiesce_workers(void);
/* Model MXCSR register bits without changing the native PPC FPSCR. */
bool xr_recomp_set_mxcsr(uint32_t value,uint32_t instruction_va);
#ifdef __cplusplus
}
#endif
#endif
