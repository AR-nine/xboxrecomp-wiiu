#ifndef XR_PB_EXEC_H
#define XR_PB_EXEC_H
#include "xr_nv2a_port.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Single-owner fixed-function subset with RAMHT object/DMA bindings and
 * checked setup-state storage. Not a full PGRAPH implementation. */
bool xr_pb_init(XrMemory *mem,NV2AState *gpu);
void xr_pb_shutdown(void);
XrPbResult xr_pb_execute(uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words);
/* Failed walks poison this executor. Caller must discard its queued frame,
 * unregister the backend, and reinitialize before submitting another stream. */
bool xr_pb_faulted(void);
/* Read from the FIFO owner, or after joining the worker. Includes
 * accepted scalar ENDs with no vertices, exactly as in pb_routes. */
uint32_t xr_pb_scalar_ends(void);
/* Introspection of successfully submitted methods (current channel).
 * Returns false for unprogrammed slots. */
bool xr_pb_method_state(uint32_t sub,uint32_t method,uint32_t *value);
/* Defined pixels in the logical Z24S8 stencil plane, not guest RAM readback. */
bool xr_pb_stencil_sample(uint32_t offset,uint32_t pitch,uint32_t format,uint32_t x,uint32_t y,uint8_t *value);
bool xr_pb_subchannel_object(uint32_t sub,XrNv2aObject *out);
#ifdef __cplusplus
}
#endif
#endif
