/* MCPX front-end register subset, based on upstream apu_core.c and apu_regs.h.
 * No voice execution or DSP emulation: unsupported VP methods trap visibly. */
#include "xr_apu_mmio.h"
#include "xr_telemetry.h"
#include "apu_regs.h"
#include <stdlib.h>
struct XrApuMmio {XrMemory *m;OSMutex lock;uint32_t reg[0x80000/4];unsigned trace;};
static bool valid(uint32_t off,unsigned n){return (n==1||n==2||n==4)&&!(off&(n-1))&&off<0x80000&&n<=0x80000-off;}
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *v){
    XrApuMmio *a=ctx;if(!v||!valid(off,n))return false;
    OSLockMutex(&a->lock);uint32_t base=off&~3u,w=a->reg[base/4];
    if(base==NV_PAPU_XGSCNT)w=(uint32_t)(xr_monotonic_ns()/100);
    if(base==0x20000+NV1BA0_PIO_FREE)w=0x80;
    *v=(w>>(8*(off&3)))&(UINT32_MAX>>(32-8*n));
    OSUnlockMutex(&a->lock);return true;
}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t value){
    XrApuMmio *a=ctx;if(!valid(off,n))return false;
    OSLockMutex(&a->lock);uint32_t base=off&~3u,s=8*(off&3),mask=(UINT32_MAX>>(32-8*n))<<s;
    uint32_t old=a->reg[base/4],bits=((uint32_t)value<<s)&mask,word=(old&~mask)|bits;
    bool ok=true;
    if(a->trace++<48)xr_telemetry_note("telemetry=apu_write off=%05x size=%u data=%08x",off,n,(uint32_t)value);
    if(base==NV_PAPU_ISTS)a->reg[base/4]=old&~bits;
    else if(base==NV_PAPU_XGSCNT||base==0x20000+NV1BA0_PIO_FREE){}
    else if(base==NV_PAPU_FEMEMDATA){
        uint32_t dest=a->reg[NV_PAPU_FEMEMADDR/4];
        ok=dest<XR_RAM_BYTES&&xr_guest_store(a->m,dest,4,word);
        if(ok)a->reg[base/4]=word;
    }else if(base>=0x20000&&base<0x30000){
        xr_telemetry_note("telemetry=apu_vp_unsupported off=%05x data=%08x",off,word);
        ok=false;
    }else a->reg[base/4]=word; /* configuration and GP/EP upload storage only */
    OSUnlockMutex(&a->lock);return ok;
}
XrApuMmio *xr_apu_mmio_create(XrMemory *m){
    if(!m||!m->ram||m->apu.ctx)return NULL;
    XrApuMmio *a=calloc(1,sizeof *a);if(!a)return NULL;
    a->m=m;OSInitMutex(&a->lock);
    a->reg[NV_PAPU_FECTL/4]=NV_PAPU_FECTL_FEMETHMODE_HALTED;
    xr_memory_bind_device(m,XR_MMIO_APU,(XrMmioDevice){a,rd,wr});return a;
}
void xr_apu_mmio_destroy(XrApuMmio *a){if(a){xr_memory_bind_device(a->m,XR_MMIO_APU,(XrMmioDevice){0});free(a);}}
