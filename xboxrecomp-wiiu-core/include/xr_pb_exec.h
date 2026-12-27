#ifndef XR_PB_EXEC_H
#define XR_PB_EXEC_H
#include "xr_nv2a_port.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Single-owner NV097 fixed-function subset; no object/DMA context switching,
 * programmable vertex shaders, or full upstream executor semantics. */
bool xr_pb_init(XrMemory *mem,NV2AState *gpu);
void xr_pb_shutdown(void);
XrPbResult xr_pb_execute(uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words);
/* Failed walks poison this executor. Caller must discard its queued frame,
 * unregister the backend, and reinitialize before submitting another stream. */
bool xr_pb_faulted(void);
#ifdef __cplusplus
}
#endif
#endif
