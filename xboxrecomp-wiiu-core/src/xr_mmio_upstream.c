/* Exact ABI from nv2a_state.h / apu.h; separate archive member so the
 * platform-only test does not require the unported device models. */
#include "xr_nv2a_port.h"
struct NV2AState;struct MCPXAPUState;
extern uint64_t mcpx_apu_mmio_read(struct MCPXAPUState *,uint64_t,unsigned);
extern void mcpx_apu_mmio_write(struct MCPXAPUState *,uint64_t,uint64_t,unsigned);
static bool ap_read(void *d,uint32_t a,unsigned n,uint64_t *v){if(!d)return false;*v=mcpx_apu_mmio_read(d,a,n);return true;}
static bool ap_write(void *d,uint32_t a,unsigned n,uint64_t v){if(!d)return false;mcpx_apu_mmio_write(d,a,v,n);return true;}
void xr_memory_bind_upstream_devices(XrMemory *m,struct NV2AState *nv,struct MCPXAPUState *apu){xr_memory_bind(m,xr_nv2a_bus(nv),(XrMmioDevice){apu,ap_read,ap_write});}
