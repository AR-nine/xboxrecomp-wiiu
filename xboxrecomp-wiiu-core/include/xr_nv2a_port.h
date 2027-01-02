#ifndef XR_NV2A_PORT_H
#define XR_NV2A_PORT_H
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct NV2AState NV2AState;
typedef bool (*XrNv2aMethodSink)(void *,uint32_t,uint32_t,uint32_t);
/* Single upstream register-model instance; owner serializes lifecycle/methods.
 * Single-channel DMA subset with optional CPU1 submission. */
NV2AState *xr_nv2a_create(XrMemory *mem);
void xr_nv2a_destroy(NV2AState *d);
/* Start before attaching guest workers. Stop after guest exit, before HAL teardown. */
typedef struct {uint32_t submitted,snapshots,core,slots,ahead;} XrNvWorkerStats;
bool xr_nv2a_worker_start(NV2AState *d);
void xr_nv2a_worker_drain(NV2AState *d);
XrNvWorkerStats xr_nv2a_worker_stop(NV2AState *d);
XrMmioDevice xr_nv2a_bus(NV2AState *d);
/* Advance nominal display timing from the monotonic clock without MMIO
 * reads. Serialized with guest bus accesses; call before device teardown. */
void xr_nv2a_tick(NV2AState *d);
bool xr_nv2a_try_tick(NV2AState *d);
/* Snapshot enabled device IRQ without holding the bus across an ISR. */
bool xr_nv2a_irq_pending(XrMemory *mem);
bool xr_nv2a_is_bound(XrMemory *mem);
void xr_nv2a_set_method_sink(NV2AState *d,XrNv2aMethodSink sink,void *ctx);
bool xr_nv2a_method(NV2AState *d,uint32_t sub,uint32_t method,uint32_t param);
typedef struct {
    uint32_t instance, klass, engine, dma_class, target, base, limit;
} XrNv2aObject;
/* Caller owns the PFIFO execution context; no recursive bus lock. */
bool xr_nv2a_resolve_object(NV2AState *d,uint32_t handle,XrNv2aObject *out);
void xr_nv2a_set_reference(NV2AState *d,uint32_t value);
uint32_t xr_nv2a_channel(const NV2AState *d);
uint64_t xr_nv2a_notifier_time(NV2AState *d);
void xr_nv2a_buffer_notify(NV2AState *d);
typedef enum {XR_PB_DONE,XR_PB_BAD_ADDRESS,XR_PB_BAD_COMMAND,XR_PB_LIMIT,XR_PB_SINK_REJECTED} XrPbResult;
typedef XrPbResult (*XrNv2aDmaSink)(void *,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t *words,bool relative);
struct XrGuestPages;
void xr_nv2a_set_guest_pages(NV2AState *d,struct XrGuestPages *pages);
void xr_nv2a_set_dma_sink(NV2AState *d,XrNv2aDmaSink sink,void *ctx);
/* DMA object branches are offsets relative to the object base. */
XrPbResult xr_nv2a_walk_dma(NV2AState *d,XrMemory *mem,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words);
/* Bounded DMA walk in a caller-owned physical RAM range [lo,hi). GET/PUT are
 * physical byte addresses. Stops on rejected method; no automatic retry. */
XrPbResult xr_nv2a_walk(NV2AState *d,XrMemory *mem,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words);
#ifdef __cplusplus
}
#endif
#endif
