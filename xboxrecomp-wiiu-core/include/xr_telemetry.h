#ifndef XR_TELEMETRY_H
#define XR_TELEMETRY_H
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
/* One default-main session, begin/end on the owner with producers quiescent.
 * Disabled by default; FILE stays owned by caller. Every emitted line flushes. */
bool xr_telemetry_begin(FILE *log);
void xr_telemetry_end(void);
void xr_telemetry_lan(const char *path);
/* Commit a rare, high-value diagnostic even after the first guest frame. */
void xr_telemetry_checkpoint(void);
bool xr_telemetry_active(void);
void xr_telemetry_note(const char *format,...);
/* Capture only checked RAM within the current stack; never recurse into a fault. */
void xr_telemetry_mem_fault(XrMemory *m,uint32_t va,size_t size,bool write,uint32_t guest_va,uint32_t esp,uint32_t kthread,uint32_t stack_base,uint32_t stack_end,const char *kind);
void xr_telemetry_icall(uint32_t target,uint32_t esp,uint32_t kthread,uint32_t host_sp);
void xr_telemetry_partition0_opened(void);
bool xr_telemetry_full_trace(void);
/* Resolved executable guest target, not a kernel thunk or return sentinel. */
void xr_telemetry_guest_target(uint32_t va);
void xr_telemetry_thread_target(uint32_t thread,uint32_t va,uint32_t esp);
void xr_telemetry_thread_batch(uint32_t thread,uint32_t va,uint32_t esp,uint32_t count);
void xr_telemetry_kernel_begin(unsigned ordinal);
void xr_telemetry_kernel_end(unsigned ordinal,bool dispatched,uint32_t eax);
typedef struct {uint32_t esp,ecx,edx,args[9],valid,vm_base,vm_size,vm_valid;} XrKernelArgs;
void xr_telemetry_kernel_error(unsigned ordinal,bool dispatched,uint32_t eax,const XrKernelArgs *args);
void xr_telemetry_critical_leave(uint32_t address,uint32_t status);
void xr_telemetry_vfs(bool returned,unsigned ordinal,const char *path,uint32_t status);
void xr_telemetry_unimpl(uint32_t va,const char *text);
void xr_telemetry_nv_method(uint32_t sub,uint32_t klass,uint32_t method,uint32_t data,bool accepted,bool unknown);
void xr_telemetry_nv_repeated(uint32_t accepted);
void xr_telemetry_nv_kelvin_stream(uint32_t sub,uint32_t method,uint32_t first_word,uint32_t count);
void xr_telemetry_nv_kelvin_range(uint32_t sub,uint32_t method,const uint32_t *values,uint32_t count);
void xr_telemetry_nv_walk(unsigned result,uint32_t words);
void xr_telemetry_nv_walk_object(unsigned result,uint32_t words,uint32_t instance,const uint32_t inst[4],bool valid);
void xr_telemetry_nv_doorbell(uint32_t put,uint32_t get,uint32_t instance,const char *status,const char *mode,uint32_t words,uint32_t blocked);
void xr_telemetry_nv_pfb_wbc(uint32_t value);
void xr_telemetry_spin_wait(uint32_t va);
void xr_telemetry_heartbeat(uint64_t pcm_frames,unsigned frames,unsigned presented,bool done,bool final);
#ifdef __cplusplus
}
#endif
#endif
