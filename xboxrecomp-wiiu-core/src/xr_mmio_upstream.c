/* Exact ABI from nv2a_state.h / apu.h; separate archive member so the
 * platform-only test does not require the unported device models. */
#include "xr_cafe_platform.h"
struct NV2AState;struct MCPXAPUState;
extern uint64_t nv2a_mmio_read(struct NV2AState *,uint64_t,unsigned);
extern void nv2a_mmio_write(struct NV2AState *,uint64_t,uint64_t,unsigned);
extern uint64_t mcpx_apu_mmio_read(struct MCPXAPUState *,uint64_t,unsigned);
extern void mcpx_apu_mmio_write(struct MCPXAPUState *,uint64_t,uint64_t,unsigned);
static bool nv_read(void *d,uint32_t a,unsigned n,uint64_t *v){if(!d)return false;*v=nv2a_mmio_read(d,a,n);return true;}
static bool nv_write(void *d,uint32_t a,unsigned n,uint64_t v){if(!d)return false;nv2a_mmio_write(d,a,v,n);return true;}
static bool ap_read(void *d,uint32_t a,unsigned n,uint64_t *v){if(!d)return false;*v=mcpx_apu_mmio_read(d,a,n);return true;}
static bool ap_write(void *d,uint32_t a,unsigned n,uint64_t v){if(!d)return false;mcpx_apu_mmio_write(d,a,v,n);return true;}
void xr_memory_bind_upstream_devices(XrMemory *m,struct NV2AState *nv,struct MCPXAPUState *apu){xr_memory_bind(m,(XrMmioDevice){nv,nv_read,nv_write},(XrMmioDevice){apu,ap_read,ap_write});}
