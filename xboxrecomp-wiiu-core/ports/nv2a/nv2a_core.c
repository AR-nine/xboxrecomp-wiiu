/*
 * NV2A GPU Core - Standalone register handlers
 *
 * Adapted from xemu (Copyright (c) 2012 espes, 2015 Jannik Vogel,
 * 2018-2025 Matt Borgerson) - LGPL v2+
 *
 * Contains: PMC, PBUS, PTIMER, PFB, PCRTC, PRAMDAC register handlers,
 * nv2a_update_irq, DMA helpers, block dispatch table, and standalone init.
 */

#include "xr_boot.h"
#include "nv2a_state.h"
#include "xr_nv2a_port.h"
#include "xr_guest_pages.h"
#include "xr_telemetry.h"
#include "xr_profile.h"
#include "xr_pvideo.h"
#include "xr_nv2a_walk_internal.h"
#include <coreinit/core.h>
#include <coreinit/event.h>
#include <coreinit/time.h>
#include <coreinit/thread.h>

/* ============================================================
 * Global state
 * ============================================================ */

static NV2AState *g_nv2a = NULL;
static MemoryRegion g_vram_region;
static MemoryRegion g_ramin_region;
#define MMIO_BYTES 0x01000000u
#define PRAMIN_BASE 0x00700000u
#define USER_BASE 0x00800000u
#define XR_PGRAPH_STATUS 0x700u
#define PMC_PVIDEO_PENDING (1u<<4)
static uint32_t shadow_read(NV2AState *d,uint32_t a){return d->mmio_shadow[a/4];}
static void shadow_write(NV2AState *d,uint32_t a,uint32_t v){d->mmio_shadow[a/4]=v;}
static void pcrtc_update(NV2AState *d);
static bool bus_read(void *ctx,uint32_t a,unsigned n,uint64_t *v);
static bool bus_write(void *ctx,uint32_t a,unsigned n,uint64_t v);


NV2AState *nv2a_get_state(void) {
    return g_nv2a;
}

/* ============================================================
 * IRQ aggregation (from xemu nv2a.c)
 * ============================================================ */

void nv2a_update_irq(NV2AState *d)
{
    const uint32_t sources=NV_PMC_INTR_0_PFIFO|NV_PMC_INTR_0_PCRTC|NV_PMC_INTR_0_PGRAPH|PMC_PVIDEO_PENDING;
    uint32_t raw=d->pmc.pending_interrupts&~sources;
    uint32_t enabled=raw;
    /* Preserve the existing PFIFO mask-dependent summary. Display/graphics
     * polling must see the latched source even before its IRQ is enabled. */
    if(d->pfifo.pending_interrupts&d->pfifo.enabled_interrupts){
        raw|=NV_PMC_INTR_0_PFIFO;enabled|=NV_PMC_INTR_0_PFIFO;
    }
    if(d->pcrtc.pending_interrupts)raw|=NV_PMC_INTR_0_PCRTC;
    if(d->pcrtc.pending_interrupts&d->pcrtc.enabled_interrupts)enabled|=NV_PMC_INTR_0_PCRTC;
    if(d->pgraph.pending_interrupts)raw|=NV_PMC_INTR_0_PGRAPH;
    if(d->pgraph.pending_interrupts&d->pgraph.enabled_interrupts)enabled|=NV_PMC_INTR_0_PGRAPH;
    if(d->pvideo.regs[NV_PVIDEO_INTR])raw|=PMC_PVIDEO_PENDING;
    if(d->pvideo.regs[NV_PVIDEO_INTR]&d->pvideo.regs[NV_PVIDEO_INTR_EN])enabled|=PMC_PVIDEO_PENDING;
    d->pmc.pending_interrupts=raw;
    /* Polling visibility does not bypass the source masks or existing PMC
     * master gate. This remains a modeled IRQ level, not IRQ injection. */
    d->irq_asserted=enabled&&d->pmc.enabled_interrupts;
}

/* ============================================================
 * DMA helpers (from xemu nv2a.c)
 * ============================================================ */

/* DMA_INSTANCE addresses 16-byte PRAMIN slots. Read all four words
 * in guest byte order; do not silently treat an invalid slot as RAM. */
static bool dma_object_words(NV2AState *d,hwaddr offset,uint32_t w[4]){
    uint64_t size=memory_region_size(&d->ramin);
    if(!d->ramin_ptr||(offset&15)||offset>size||size-offset<16)return false;
    for(unsigned i=0;i<4;i++)w[i]=ldl_le_p(d->ramin_ptr+offset+4*i);
    return true;
}
static DMAObject dma_decode(const uint32_t w[4]){
    return (DMAObject){
        .dma_class=GET_MASK(w[0],NV_DMA_CLASS),
        .dma_target=GET_MASK(w[0],NV_DMA_TARGET),
        .address=((w[2]&NV_DMA_ADDRESS)|GET_MASK(w[0],NV_DMA_ADJUST))&0x07ffffffu,
        .limit=w[1],
    };
}
uint32_t xr_nv2a_channel(const NV2AState *d){
    return d->pfifo.regs[NV_PFIFO_CACHE1_PUSH1]&NV_PFIFO_CACHE1_PUSH1_CHID;
}
void xr_nv2a_set_reference(NV2AState *d,uint32_t value){
    d->dma_reference[xr_nv2a_channel(d)]=value;
}
bool xr_nv2a_resolve_object(NV2AState *d,uint32_t handle,XrNv2aObject *out){
    if(!d||!out||!d->ramin_ptr)return false;
    uint32_t config=d->pfifo.regs[NV_PFIFO_RAMHT];
    uint32_t base=GET_MASK(config,NV_PFIFO_RAMHT_BASE_ADDRESS)*4096u;
    uint32_t bytes=4096u<<GET_MASK(config,NV_PFIFO_RAMHT_SIZE);
    uint64_t limit=memory_region_size(&d->ramin);
    if(base>limit||bytes>limit-base)return false;
    /* Bounded table scan supports hash collisions without relying on a
     * particular hash search order. Reject ambiguous same-channel handles. */
    bool found=false;uint32_t ctx=0;
    for(uint32_t i=0;i<bytes;i+=8){
        const uint8_t *entry=d->ramin_ptr+base+i;
        uint32_t c=ldl_le_p(entry+4);
        if(!(c&NV_RAMHT_STATUS)||GET_MASK(c,NV_RAMHT_CHID)!=xr_nv2a_channel(d)||
           ldl_le_p(entry)!=handle)continue;
        if(found)return false;
        found=true;ctx=c;
    }
    uint32_t slot=GET_MASK(ctx,NV_RAMHT_INSTANCE),w[4];
    if(!found||!dma_object_words(d,slot*16,w))return false;
    DMAObject dma=dma_decode(w);
    *out=(XrNv2aObject){.instance=slot,.klass=w[0]&0xffu,
        .engine=GET_MASK(ctx,NV_RAMHT_ENGINE),.dma_class=dma.dma_class,.target=dma.dma_target,
        .base=(uint32_t)dma.address,.limit=(uint32_t)dma.limit};
    return true;
}
DMAObject nv_dma_load(NV2AState *d, hwaddr dma_obj_address){
    uint32_t w[4]={0};
    return dma_object_words(d,dma_obj_address,w)?dma_decode(w):(DMAObject){0};
}
void *nv_dma_map(NV2AState *d, hwaddr dma_obj_address, hwaddr *len)
{
    if(!len)return NULL;
    *len=0;
    uint32_t w[4]={0};
    if(!dma_object_words(d,dma_obj_address,w))return NULL;
    DMAObject dma=dma_decode(w);

    if (dma.address >= memory_region_size(d->vram)) {
        fprintf(stderr, "[NV2A] DMA map address 0x%llx out of VRAM range\n",
                (unsigned long long)dma.address);
        *len = 0;
        return NULL;
    }

    uint64_t bytes=(uint64_t)dma.limit+1;
    if(bytes>memory_region_size(d->vram)-dma.address)return NULL;
    void *span=xr_ram_span(d->guest_memory,(uint32_t)dma.address,(size_t)bytes);
    if(span)*len=bytes;
    return span;
}

/* ============================================================
 * PMC - card master control (from xemu pmc.c)
 * ============================================================ */

uint64_t pmc_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    uint64_t r = 0;
    switch (addr) {
    case NV_PMC_ENABLE:r=d->pmc.enable;break;
    case NV_PMC_BOOT_0:
        /* NV2A, A03, Rev 0 */
        r = 0x02A000A3;
        break;
    case NV_PMC_INTR_0:
        pcrtc_update(d);r = d->pmc.pending_interrupts;
        break;
    case NV_PMC_INTR_EN_0:
        r = d->pmc.enabled_interrupts;
        break;
    default:
        r=shadow_read(d,0x0u+(uint32_t)addr);break;
    }

    nv2a_reg_log_read(NV_PMC, addr, size, r);
    return r;
}

void pmc_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    nv2a_reg_log_write(NV_PMC, addr, size, val);

    switch (addr) {
    case NV_PMC_BOOT_0:break;
    case NV_PMC_ENABLE:d->pmc.enable=(uint32_t)val;break;
    case NV_PMC_INTR_0:
        d->pmc.pending_interrupts &= ~val;
        nv2a_update_irq(d);
        break;
    case NV_PMC_INTR_EN_0:
        d->pmc.enabled_interrupts = val;
        nv2a_update_irq(d);
        break;
    default:
        shadow_write(d,0x0u+(uint32_t)addr,(uint32_t)val);break;
    }
}

/* ============================================================
 * PBUS - bus control (from xemu pbus.c)
 * ============================================================ */

uint64_t pbus_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *s = (NV2AState *)opaque;
    PCIDevice *d = PCI_DEVICE(s);

    uint64_t r = 0;
    switch (addr) {
    case NV_PBUS_PCI_NV_0:
        r = pci_get_long(d->config + PCI_VENDOR_ID);
        break;
    case NV_PBUS_PCI_NV_1:
        r = pci_get_long(d->config + PCI_COMMAND);
        break;
    case NV_PBUS_PCI_NV_2:
        r = pci_get_long(d->config + PCI_CLASS_REVISION);
        break;
    default:
        r=shadow_read(s,0x1000u+(uint32_t)addr);break;
    }

    nv2a_reg_log_read(NV_PBUS, addr, size, r);
    return r;
}

void pbus_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *s = (NV2AState *)opaque;
    PCIDevice *d = PCI_DEVICE(s);

    nv2a_reg_log_write(NV_PBUS, addr, size, val);

    switch (addr) {
    case NV_PBUS_PCI_NV_1:
        pci_set_long(d->config + PCI_COMMAND, val);
        break;
    default:
        shadow_write(s,0x1000u+(uint32_t)addr,(uint32_t)val);break;
    }
}

/* ============================================================
 * PTIMER - time measurement (from xemu ptimer.c)
 * ============================================================ */

static uint64_t ptimer_get_clock(NV2AState *d)
{
    if (d->ptimer.numerator == 0) return 0;
    return muldiv64(muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                             d->pramdac.core_clock_freq,
                             NANOSECONDS_PER_SECOND),
                    d->ptimer.denominator,
                    d->ptimer.numerator);
}
uint64_t xr_nv2a_notifier_time(NV2AState *d){
    return (ptimer_get_clock(d)&UINT64_C(0x00ffffffffffffff))<<5;
}
void xr_nv2a_buffer_notify(NV2AState *d){
    d->pgraph.pending_interrupts|=NV_PGRAPH_INTR_BUFFER_NOTIFY;
    nv2a_update_irq(d);
}

uint64_t ptimer_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    uint64_t r = 0;
    switch (addr) {
    case NV_PTIMER_INTR_0:
        r = d->ptimer.pending_interrupts;
        break;
    case NV_PTIMER_INTR_EN_0:
        r = d->ptimer.enabled_interrupts;
        break;
    case NV_PTIMER_NUMERATOR:
        r = d->ptimer.numerator;
        break;
    case NV_PTIMER_DENOMINATOR:
        r = d->ptimer.denominator;
        break;
    case NV_PTIMER_ALARM_0:r=d->ptimer.alarm_time;break;
    case NV_PTIMER_TIME_0:
        r = (ptimer_get_clock(d) & 0x7ffffff) << 5;
        break;
    case NV_PTIMER_TIME_1:
        r = (ptimer_get_clock(d) >> 27) & 0x1fffffff;
        break;
    default:
        r=shadow_read(d,0x9000u+(uint32_t)addr);break;
    }

    nv2a_reg_log_read(NV_PTIMER, addr, size, r);
    return r;
}

void ptimer_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    nv2a_reg_log_write(NV_PTIMER, addr, size, val);

    switch (addr) {
    case NV_PTIMER_INTR_0:
        d->ptimer.pending_interrupts &= ~val;
        nv2a_update_irq(d);
        break;
    case NV_PTIMER_INTR_EN_0:
        d->ptimer.enabled_interrupts = val;
        nv2a_update_irq(d);
        break;
    case NV_PTIMER_DENOMINATOR:
        d->ptimer.denominator = val;
        break;
    case NV_PTIMER_NUMERATOR:
        d->ptimer.numerator = val;
        break;
    case NV_PTIMER_TIME_0:case NV_PTIMER_TIME_1:break;
    case NV_PTIMER_ALARM_0:
        d->ptimer.alarm_time = val;
        break;
    default:
        shadow_write(d,0x9000u+(uint32_t)addr,(uint32_t)val);break;
    }
}

/* ============================================================
 * PFB - framebuffer / memory control (from xemu pfb.c)
 * ============================================================ */

uint64_t pfb_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    uint64_t r = 0;
    switch (addr) {
    case NV_PFB_CSTATUS:
        r = memory_region_size(d->vram);
        break;
    case NV_PFB_WBC:
        r = d->pfb.regs[addr] & ~NV_PFB_WBC_FLUSH; /* Flush not pending */
        break;
    default:
        r = d->pfb.regs[addr];
        break;
    }

    nv2a_reg_log_read(NV_PFB, addr, size, r);
    return r;
}

void pfb_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    nv2a_reg_log_write(NV_PFB, addr, size, val);

    switch (addr) {
    case NV_PFB_CSTATUS:break;
    case NV_PFB_WBC: /* Flush/calibration completes synchronously in this model. */
        xr_telemetry_nv_pfb_wbc((uint32_t)val);
        d->pfb.regs[addr] = (uint32_t)val & ~NV_PFB_WBC_FLUSH;
        break;
    default:
        d->pfb.regs[addr] = val;
        break;
    }
}

/* ============================================================
 * PCRTC - CRT controller (from xemu pcrtc.c)
 * ============================================================ */

/* Nominal 60 Hz from the OSGetSystemTime-backed monotonic clock. Frame
 * wrap is the modeled VBlank boundary; latch at most once per frame.
 * Missed frames coalesce into one pending bit, never a backlog of IRQs.
 * Caller holds the MMIO/PFIFO lock. */
static void pcrtc_update(NV2AState *d){
    uint64_t now=xr_monotonic_ns();
    uint64_t elapsed=now>=d->clock_start_ns?now-d->clock_start_ns:0;
    uint64_t lines=muldiv64(elapsed,31500,1000000000);
    d->pcrtc.raster=(uint32_t)(lines%525);
    uint64_t vblank=lines/525;
    if(vblank>d->last_vblank_frame){
        d->last_vblank_frame=vblank;
        d->pcrtc.pending_interrupts|=NV_PCRTC_INTR_0_VBLANK;
    }
    /* Recompute on every read/tick, not only at the frame boundary. */
    nv2a_update_irq(d);
}
uint64_t pcrtc_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    uint64_t r = 0;
    switch (addr) {
    case NV_PCRTC_INTR_0:
        pcrtc_update(d);r = d->pcrtc.pending_interrupts;
        break;
    case NV_PCRTC_INTR_EN_0:
        r = d->pcrtc.enabled_interrupts;
        break;
    case NV_PCRTC_START:
        r = d->pcrtc.start;
        break;
    case NV_PCRTC_RASTER:
        pcrtc_update(d);r = d->pcrtc.raster;
        break;
    default:
        r=shadow_read(d,0x600000u+(uint32_t)addr);break;
    }

    nv2a_reg_log_read(NV_PCRTC, addr, size, r);
    return r;
}

void pcrtc_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    nv2a_reg_log_write(NV_PCRTC, addr, size, val);

    switch (addr) {
    case NV_PCRTC_RASTER:break;
    case NV_PCRTC_INTR_0:
        pcrtc_update(d);d->pcrtc.pending_interrupts &= ~val;
        nv2a_update_irq(d);
        break;
    case NV_PCRTC_INTR_EN_0:
        d->pcrtc.enabled_interrupts = val;
        nv2a_update_irq(d);
        break;
    case NV_PCRTC_START:
        val &= 0x07FFFFFF;
        d->pcrtc.start = val;
        break;
    default:
        shadow_write(d,0x600000u+(uint32_t)addr,(uint32_t)val);break;
    }
}

/* ============================================================
 * PRAMDAC - RAMDAC / PLL control (from xemu pramdac.c)
 * ============================================================ */

uint64_t pramdac_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    uint64_t r = 0;
    switch (addr & ~3) {
    case NV_PRAMDAC_NVPLL_COEFF:
        r = d->pramdac.core_clock_coeff;
        break;
    case NV_PRAMDAC_MPLL_COEFF:
        r = d->pramdac.memory_clock_coeff;
        break;
    case NV_PRAMDAC_VPLL_COEFF:
        r = d->pramdac.video_clock_coeff;
        break;
    case NV_PRAMDAC_PLL_TEST_COUNTER:
        /* emulated PLLs locked instantly */
        r = NV_PRAMDAC_PLL_TEST_COUNTER_VPLL2_LOCK
             | NV_PRAMDAC_PLL_TEST_COUNTER_NVPLL_LOCK
             | NV_PRAMDAC_PLL_TEST_COUNTER_MPLL_LOCK
             | NV_PRAMDAC_PLL_TEST_COUNTER_VPLL_LOCK;
        break;
    case NV_PRAMDAC_GENERAL_CONTROL:
        r = d->pramdac.general_control;
        break;
    case NV_PRAMDAC_FP_VDISPLAY_END:
        r = d->pramdac.fp_vdisplay_end;
        break;
    case NV_PRAMDAC_FP_VCRTC:
        r = d->pramdac.fp_vcrtc;
        break;
    case NV_PRAMDAC_FP_VSYNC_END:
        r = d->pramdac.fp_vsync_end;
        break;
    case NV_PRAMDAC_FP_VVALID_END:
        r = d->pramdac.fp_vvalid_end;
        break;
    case NV_PRAMDAC_FP_HDISPLAY_END:
        r = d->pramdac.fp_hdisplay_end;
        break;
    case NV_PRAMDAC_FP_HCRTC:
        r = d->pramdac.fp_hcrtc;
        break;
    case NV_PRAMDAC_FP_HVALID_END:
        r = d->pramdac.fp_hvalid_end;
        break;
    default:
        r=shadow_read(d,0x680000u+(uint32_t)addr);break;
    }


    nv2a_reg_log_read(NV_PRAMDAC, addr, size, r);
    return r;
}

void pramdac_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;
    uint32_t m, n, p;

    nv2a_reg_log_write(NV_PRAMDAC, addr, size, val);

    switch (addr) {
    case NV_PRAMDAC_PLL_TEST_COUNTER:break;
    case NV_PRAMDAC_NVPLL_COEFF:
        d->pramdac.core_clock_coeff = val;

        m = val & NV_PRAMDAC_NVPLL_COEFF_MDIV;
        n = (val & NV_PRAMDAC_NVPLL_COEFF_NDIV) >> 8;
        p = (val & NV_PRAMDAC_NVPLL_COEFF_PDIV) >> 16;

        if (m == 0) {
            d->pramdac.core_clock_freq = 0;
        } else {
            d->pramdac.core_clock_freq = (NV2A_CRYSTAL_FREQ * n)
                                          / (1 << p) / m;
        }
        break;
    case NV_PRAMDAC_MPLL_COEFF:
        d->pramdac.memory_clock_coeff = val;
        break;
    case NV_PRAMDAC_VPLL_COEFF:
        d->pramdac.video_clock_coeff = val;
        break;
    case NV_PRAMDAC_GENERAL_CONTROL:
        d->pramdac.general_control = val;
        break;
    case NV_PRAMDAC_FP_VDISPLAY_END:
        d->pramdac.fp_vdisplay_end = val;
        break;
    case NV_PRAMDAC_FP_VCRTC:
        d->pramdac.fp_vcrtc = val;
        break;
    case NV_PRAMDAC_FP_VSYNC_END:
        d->pramdac.fp_vsync_end = val;
        break;
    case NV_PRAMDAC_FP_VVALID_END:
        d->pramdac.fp_vvalid_end = val;
        break;
    case NV_PRAMDAC_FP_HDISPLAY_END:
        d->pramdac.fp_hdisplay_end = val;
        break;
    case NV_PRAMDAC_FP_HCRTC:
        d->pramdac.fp_hcrtc = val;
        break;
    case NV_PRAMDAC_FP_HVALID_END:
        d->pramdac.fp_hvalid_end = val;
        break;
    default:
        shadow_write(d,0x680000u+(uint32_t)addr,(uint32_t)val);break;
    }
}

/* ============================================================
 * PVIDEO - double-buffered YUY2 overlay
 * ============================================================ */

uint64_t pvideo_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;
    uint64_t r = d->pvideo.regs[addr];
    nv2a_reg_log_read(NV_PVIDEO, addr, size, r);
    return r;
}

void pvideo_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = opaque;
    nv2a_reg_log_write(NV_PVIDEO, addr, size, val);
    uint32_t *r=d->pvideo.regs;
    if(d->pvideo.trace++<64)xr_telemetry_note("telemetry=pvideo_write reg=%04x value=%08x",(unsigned)addr,(uint32_t)val);
    switch(addr){
    case NV_PVIDEO_INTR:r[addr]&=~(uint32_t)val;nv2a_update_irq(d);break;
    case NV_PVIDEO_INTR_EN:r[addr]=(uint32_t)val&0x11u;nv2a_update_irq(d);break;
    case NV_PVIDEO_STOP:r[addr]=(uint32_t)val;if(val&1)r[NV_PVIDEO_BUFFER]=0;break;
    case NV_PVIDEO_BUFFER:r[addr]=(uint32_t)val&0x11u;break;
    default:r[addr]=(uint32_t)val;break;
    }
}
static uint8_t rgb8(int x){return x<0?0:x>255?255:(uint8_t)x;}
static void yuy2_pixel(const uint8_t *p,unsigned odd,uint8_t *dst){
    int y=(int)p[odd?2:0]-16,u=(int)p[1]-128,v=(int)p[3]-128;
    if(y<0)y=0;
    dst[0]=rgb8((298*y+409*v+128)>>8);
    dst[1]=rgb8((298*y-100*u-208*v+128)>>8);
    dst[2]=rgb8((298*y+516*u+128)>>8);dst[3]=255;
}
/* An overlay request is retired on the owner tick, after snapshotting RAM.
 * Input and output are independent. Fixed-point coordinates and steps select
 * a nearest-neighbor source sample; the GX2 draw scales to the host viewport.
 * The decoder never receives an unchecked address or a live guest pointer. */
static bool pvideo_submit(NV2AState *d,unsigned bank){
    uint32_t *r=d->pvideo.regs;unsigned i=bank*4;
    uint32_t fmt=r[NV_PVIDEO_FORMAT+i],in=r[NV_PVIDEO_SIZE_IN+i],out=r[NV_PVIDEO_SIZE_OUT+i];
    unsigned w=in&2047,h=(in>>16)&2047,ow=out&4095,oh=(out>>16)&4095;
    unsigned x=r[NV_PVIDEO_POINT_OUT+i]&4095,y=(r[NV_PVIDEO_POINT_OUT+i]>>16)&4095;
    uint32_t pitch=fmt&NV_PVIDEO_FORMAT_PITCH,ds=r[NV_PVIDEO_DS_DX+i],dt=r[NV_PVIDEO_DT_DY+i];
    uint32_t point=r[NV_PVIDEO_POINT_IN+i];
    uint64_t sx=(uint64_t)(point&0x7fff)<<16,sy=(uint64_t)((point>>17)&0x7fff)<<17;
    if(!ds)ds=1u<<20;
    if(!dt)dt=1u<<20;
    if(in==UINT32_MAX){w=(unsigned)((sx+(uint64_t)(ow?ow-1:0)*ds)>>20)+1;h=(unsigned)((sy+(uint64_t)(oh?oh-1:0)*dt)>>20)+1;w=(w+1)&~1u;}
    uint64_t base=r[NV_PVIDEO_BASE+i],off=r[NV_PVIDEO_OFFSET+i],addr=base+off;
    uint64_t span=h?(uint64_t)(h-1)*pitch+2ull*w:0;
    if(!d->pvideo.sink||!w||!h||(w&1)||w>2048||h>2048||!ow||!oh||ow>2048||oh>2048||
       pitch<2u*w||(fmt&NV_PVIDEO_FORMAT_COLOR)!=0x10000u||(fmt&NV_PVIDEO_FORMAT_DISPLAY)||
       addr>=XR_RAM_BYTES||span>XR_RAM_BYTES-addr||off+span>(uint64_t)r[NV_PVIDEO_LIMIT+i]+1)return false;
    const uint8_t *src=xr_ram_span(d->guest_memory,(uint32_t)addr,(size_t)span);
    if(!src)return false;
    size_t bytes=(size_t)ow*oh*4;uint8_t *rgba=malloc(bytes);if(!rgba)return false;
    for(unsigned j=0;j<oh;j++){
        uint64_t row=(sy+(uint64_t)j*dt)>>20;if(row>=h)row=h-1;
        for(unsigned k=0;k<ow;k++){
            uint64_t col=(sx+(uint64_t)k*ds)>>20;if(col>=w)col=w-1;
            yuy2_pixel(src+row*pitch+(col&~1ull)*2,(unsigned)col&1,rgba+((size_t)j*ow+k)*4);
        }
    }
    if(!d->pvideo.sink(d->pvideo.context,rgba,ow,oh,x,y)){free(rgba);return false;}
    return true;
}
static void pvideo_tick(NV2AState *d){
    uint32_t *r=d->pvideo.regs;if(r[NV_PVIDEO_STOP]&1)return;
    unsigned bank=(r[NV_PVIDEO_BUFFER]&1)?0:1;uint32_t bit=1u<<(bank*4);
    if(!(r[NV_PVIDEO_BUFFER]&bit))return;
    bool ok=pvideo_submit(d,bank);
    if(ok)d->pvideo.submitted++;else d->pvideo.rejected++;
    if((ok?d->pvideo.submitted:d->pvideo.rejected)<=20)
        xr_telemetry_note("telemetry=pvideo_submit bank=%u ok=%u base=%08x offset=%08x in=%08x out=%08x format=%08x",bank,ok,r[NV_PVIDEO_BASE+bank*4],r[NV_PVIDEO_OFFSET+bank*4],r[NV_PVIDEO_SIZE_IN+bank*4],r[NV_PVIDEO_SIZE_OUT+bank*4],r[NV_PVIDEO_FORMAT+bank*4]);
    r[NV_PVIDEO_BUFFER]&=~bit;r[NV_PVIDEO_INTR]|=bit;nv2a_update_irq(d);
}
void xr_pvideo_set_sink(NV2AState *d,XrPvideoSink sink,void *ctx){if(d){d->pvideo.sink=sink;d->pvideo.context=ctx;}}

/* ============================================================
 * PGRAPH - graphics engine (stub for Phase 1)
 * ============================================================ */

uint64_t pgraph_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;
    uint64_t r=addr==NV_PGRAPH_INTR?d->pgraph.pending_interrupts:addr==NV_PGRAPH_INTR_EN?d->pgraph.enabled_interrupts:addr==XR_PGRAPH_STATUS?0:d->pgraph.regs[addr];
    nv2a_reg_log_read(NV_PGRAPH, addr, size, r);
    return r;
}

void pgraph_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;
    nv2a_reg_log_write(NV_PGRAPH, addr, size, val);
    switch(addr){case NV_PGRAPH_INTR:d->pgraph.pending_interrupts&=~val;nv2a_update_irq(d);break;
    case NV_PGRAPH_INTR_EN:d->pgraph.enabled_interrupts=(uint32_t)val;nv2a_update_irq(d);break;
    case XR_PGRAPH_STATUS:break;default:d->pgraph.regs[addr]=(uint32_t)val;break;}
}

/* ============================================================
 * PGRAPH method dispatch
 * Called when push buffer commands are parsed.
 * Routes method calls into PGRAPH register writes.
 * ============================================================ */

static uint32_t g_pgraph_method_count = 0;
static uint32_t g_pgraph_draw_count = 0;
static uint32_t g_pgraph_clear_count = 0;
static uint32_t g_pgraph_flip_count = 0;
static uint32_t g_pgraph_inline_verts = 0;
static int g_pgraph_in_begin = 0;

/* NV097 method constants for dispatch */
#define M_NO_OPERATION          0x0100
#define M_SET_SURFACE_FORMAT    0x0208
#define M_SET_SURFACE_PITCH     0x020C
#define M_SET_SURFACE_COLOR_OFF 0x0210
#define M_SET_SURFACE_ZETA_OFF  0x0214
#define M_SET_SURFACE_CLIP_H    0x0200
#define M_SET_SURFACE_CLIP_V    0x0204
#define M_CLEAR_SURFACE         0x01D0
#define M_SET_COLOR_CLEAR_VALUE 0x01D4
#define M_SET_BEGIN_END         0x17FC
#define M_INLINE_ARRAY          0x1818
#define M_FLIP_INCREMENT_WRITE  NV097_FLIP_INCREMENT_WRITE
#define M_FLIP_STALL            NV097_FLIP_STALL
#define M_SET_VIEWPORT_OFFSET   0x0A20
#define M_SET_VIEWPORT_SCALE    0x0AF0

void pgraph_method(NV2AState *d, uint32_t subchannel,
                   uint32_t method, uint32_t param)
{
    g_pgraph_method_count++;

    /* Explicit method consumer: no desktop renderer. */
    if (d->method_sink && d->method_sink(d->method_context,subchannel,method,param)) {
        if (method < 0x2000 * 4) {
            d->pgraph.regs[method / 4] = param;
        }
        return;
    }

    /* Log unhandled methods (first 20 + periodic) */
    if (g_pgraph_method_count <= 20 || (g_pgraph_method_count % 5000) == 0) {
        fprintf(stderr, "[PGRAPH] #%u UNHANDLED sub=%u 0x%04X = 0x%08X\n",
                g_pgraph_method_count, subchannel, method, param);
    }

    /* Store method parameters in PGRAPH register space */
    if (method < 0x2000 * 4) {
        d->pgraph.regs[method / 4] = param;
    }

    /* Track high-level operations (legacy counters) */
    switch (method) {
    case M_CLEAR_SURFACE:
        g_pgraph_clear_count++;
        break;

    case M_SET_BEGIN_END:
        if (param != 0) {
            g_pgraph_in_begin = 1;
            g_pgraph_draw_count++;
        } else {
            g_pgraph_in_begin = 0;
        }
        break;

    case M_INLINE_ARRAY:
        if (g_pgraph_in_begin) {
            g_pgraph_inline_verts++;
        }
        break;

    case M_FLIP_INCREMENT_WRITE:
        g_pgraph_flip_count++;
        if (g_pgraph_flip_count <= 5 || (g_pgraph_flip_count % 300) == 0) {
            fprintf(stderr, "[PGRAPH] Frame %u: %u methods, %u draws, %u clears, %u inline verts\n",
                    g_pgraph_flip_count, g_pgraph_method_count,
                    g_pgraph_draw_count, g_pgraph_clear_count,
                    g_pgraph_inline_verts);
        }
        break;

    default:
        break;
    }
}

/* ============================================================
 * PFIFO - command FIFO (stub for Phase 1)
 * Full PFIFO with push buffer processing comes in Phase 2-3.
 * ============================================================ */

/* The subset drains DMA synchronously under the PFIFO lock. Outstanding
 * GET/PUT work (including blocked work) must not look like a drained FIFO.
 * STATE and the low-water marks are status, not guest-writable controls. */
static bool pfifo_dma_idle(const NV2AState *d)
{
    return d->pfifo.regs[NV_PFIFO_CACHE1_DMA_GET] ==
           d->pfifo.regs[NV_PFIFO_CACHE1_DMA_PUT];
}

uint64_t pfifo_read(void *opaque, hwaddr addr, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    uint64_t r = 0;
    switch (addr) {
    case NV_PFIFO_CACHE1_STATUS:
        r = pfifo_dma_idle(d) ? NV_PFIFO_CACHE1_STATUS_LOW_MARK : 0;
        break;
    case NV_PFIFO_RUNOUT_STATUS:
        r = pfifo_dma_idle(d) ? NV_PFIFO_RUNOUT_STATUS_LOW_MARK : 0;
        break;
    case NV_PFIFO_CACHE1_DMA_PUSH:
        r = d->pfifo.regs[addr] & ~NV_PFIFO_CACHE1_DMA_PUSH_STATE;
        if (!pfifo_dma_idle(d)) r |= NV_PFIFO_CACHE1_DMA_PUSH_STATE;
        break;
    case NV_PFIFO_INTR_0:
        r = d->pfifo.pending_interrupts;
        break;
    case NV_PFIFO_INTR_EN_0:
        r = d->pfifo.enabled_interrupts;
        break;
    default:
        r = d->pfifo.regs[addr];
        break;
    }

    nv2a_reg_log_read(NV_PFIFO, addr, size, r);
    return r;
}

void pfifo_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    NV2AState *d = (NV2AState *)opaque;

    nv2a_reg_log_write(NV_PFIFO, addr, size, val);

    switch (addr) {
    case NV_PFIFO_CACHE1_STATUS:
    case NV_PFIFO_RUNOUT_STATUS:
        break;
    case NV_PFIFO_CACHE1_DMA_PUSH:
        d->pfifo.regs[addr] = (uint32_t)val & ~NV_PFIFO_CACHE1_DMA_PUSH_STATE;
        break;
    case NV_PFIFO_INTR_0:
        d->pfifo.pending_interrupts &= ~val;
        nv2a_update_irq(d);
        break;
    case NV_PFIFO_INTR_EN_0:
        d->pfifo.enabled_interrupts = val;
        nv2a_update_irq(d);
        break;
    default:
        d->pfifo.regs[addr] = val;
        break;
    }
}

/* ============================================================
 * Stub handler for unimplemented blocks
 * ============================================================ */

uint64_t nv2a_stub_read(void *opaque, hwaddr addr, unsigned int size)
{
    (void)opaque; (void)size;
    NV2A_DPRINTF("stub read: addr=0x%llx size=%d\n",
                 (unsigned long long)addr, size);
    return 0;
}

void nv2a_stub_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size)
{
    (void)opaque; (void)size;
    NV2A_DPRINTF("stub write: addr=0x%llx val=0x%llx size=%d\n",
                 (unsigned long long)addr, (unsigned long long)val, size);
}

/* ============================================================
 * Block dispatch table (from xemu nv2a.c)
 * ============================================================ */

#define ENTRY(NAME, LNAME, OFFSET, SIZE) [NV_##NAME] = { \
    .name   = #NAME,                                      \
    .offset = OFFSET,                                     \
    .size   = SIZE,                                       \
    .ops    = { .read = LNAME##_read, .write = LNAME##_write }, \
}
#define STUB_ENTRY(NAME, OFFSET, SIZE) [NV_##NAME] = { \
    .name   = #NAME,                                    \
    .offset = OFFSET,                                   \
    .size   = SIZE,                                     \
    .ops    = { .read = nv2a_stub_read, .write = nv2a_stub_write }, \
}

const NV2ABlockInfo blocktable[NV_NUM_BLOCKS] = {
    ENTRY(PMC,      pmc,      0x000000, 0x001000),
    ENTRY(PBUS,     pbus,     0x001000, 0x001000),
    ENTRY(PFIFO,    pfifo,    0x002000, 0x002000),
    STUB_ENTRY(PFIFO_CACHE,   0x003000, 0x001000),
    STUB_ENTRY(PRMA,          0x007000, 0x001000),
    ENTRY(PVIDEO,   pvideo,   0x008000, 0x001000),
    ENTRY(PTIMER,   ptimer,   0x009000, 0x001000),
    STUB_ENTRY(PCOUNTER,      0x00a000, 0x001000),
    STUB_ENTRY(PVPE,          0x00b000, 0x001000),
    STUB_ENTRY(PTV,           0x00d000, 0x001000),
    STUB_ENTRY(PRMFB,         0x0a0000, 0x020000),
    STUB_ENTRY(PRMVIO,        0x0c0000, 0x001000),
    ENTRY(PFB,      pfb,      0x100000, 0x001000),
    STUB_ENTRY(PSTRAPS,       0x101000, 0x001000),
    ENTRY(PGRAPH,   pgraph,   0x400000, 0x002000),
    ENTRY(PCRTC,    pcrtc,    0x600000, 0x001000),
    STUB_ENTRY(PRMCIO,        0x601000, 0x001000),
    ENTRY(PRAMDAC,  pramdac,  0x680000, 0x001000),
    STUB_ENTRY(PRMDIO,        0x681000, 0x001000),
    /* NV_PRAMIN = 19 */
    { .name = NULL },
    /* NV_USER = 20 */
    STUB_ENTRY(USER,          0x800000, 0x800000),
};

#undef ENTRY
#undef STUB_ENTRY

/* ============================================================
 * MMIO dispatch (for VEH handler integration)
 * ============================================================ */

/* Legacy upstream entry points use the very same width-aware checked bus.
 * The upstream ABI has no error return for an invalid address. */
uint64_t nv2a_mmio_read(NV2AState *d, hwaddr addr, unsigned int size){
    uint64_t v=0;if(addr<MMIO_BYTES)bus_read(d,(uint32_t)addr,size,&v);return v;
}
void nv2a_mmio_write(NV2AState *d, hwaddr addr,uint64_t val,unsigned int size){
    if(addr<MMIO_BYTES)bus_write(d,(uint32_t)addr,size,val);
}

/* ============================================================
 * Standalone initialization
 * ============================================================ */

NV2AState *nv2a_init_standalone(uint8_t *vram_ptr, uint32_t vram_size,
                                 uint8_t *ramin_ptr, uint32_t ramin_size)
{
    if (g_nv2a) return g_nv2a;

    NV2AState *d = (NV2AState *)xr_boot_calloc("nv2a",1, sizeof(NV2AState));
    if (!d) return NULL;
    d->mmio_shadow=xr_boot_calloc("mmio",MMIO_BYTES/4,sizeof(uint32_t));if(!d->mmio_shadow){free(d);return NULL;}
    d->clock_start_ns=xr_monotonic_ns();
    d->pmc.enable=NV_PMC_ENABLE_PFIFO|NV_PMC_ENABLE_PGRAPH;
    d->pgraph.regs[NV_PGRAPH_FIFO]=NV_PGRAPH_FIFO_ACCESS;

    /* Set up VRAM */
    g_vram_region.size = vram_size;
    d->vram = &g_vram_region;
    d->vram_ptr = vram_ptr;
    d->vram_pci.size = vram_size;

    /* Set up RAMIN */
    g_ramin_region.size = ramin_size;
    d->ramin.size = ramin_size;
    d->ramin_ptr = ramin_ptr;

    /* PCI config space: NV2A vendor/device */
    pci_set_long(d->parent_obj.config + PCI_VENDOR_ID, 0x02A010DE); /* NVIDIA NV2A */
    pci_set_long(d->parent_obj.config + PCI_CLASS_REVISION, 0x030000A1);

    /* Default PLL: 233 MHz core clock (Xbox default) */
    d->pramdac.core_clock_coeff = 0x00011C01; /* n=0x1C, m=1, p=1 */
    d->pramdac.core_clock_freq = (uint64_t)NV2A_CRYSTAL_FREQ * 0x1C / 2; /* ~233 MHz */
    /* Nominal 200 MHz memory and 27 MHz video PLLs, not sensed hardware. */
    d->pramdac.memory_clock_coeff=0x00000c01;
    d->pramdac.video_clock_coeff=0x00005132;

    /* Default timer divisors */
    d->ptimer.numerator = 1;
    d->ptimer.denominator = 1;

    /* Initialize PFIFO mutex */
    qemu_mutex_init(&d->pfifo.lock);
    qemu_cond_init(&d->pfifo.fifo_cond);
    qemu_cond_init(&d->pfifo.fifo_idle_cond);

    g_nv2a = d;

    fprintf(stderr, "[NV2A] Standalone GPU initialized: VRAM=%uMB RAMIN=%uKB\n",
            vram_size / (1024*1024), ramin_size / 1024);

    return d;
}

/* Register-model port. PRAMIN is native private byte storage, not a guest VA. */
NV2AState *xr_nv2a_create(XrMemory *mem){
    if(!mem||g_nv2a)return NULL;
    /* Register backing storage, not a guest DMA span. Individual DMA
     * mappings above still use xr_ram_span and reject guard pages. */
    uint8_t *vram=mem->ram;if(!vram)return NULL;
    uint8_t *ramin=xr_boot_calloc("ramin",1,1024*1024);if(!ramin)return NULL;
    NV2AState *d=nv2a_init_standalone(vram,XR_RAM_BYTES,ramin,1024*1024);
    if(!d){free(ramin);return NULL;}d->guest_memory=mem;return d;
}
void xr_nv2a_destroy(NV2AState *d){if(!d||d!=g_nv2a)return;xr_nv2a_worker_stop(d);free(d->ramin_ptr);free(d->mmio_shadow);free(d);g_nv2a=NULL;}
/* DMA holds the PFIFO mutex across the flip callback. The presenter
 * must be able to retire pending frames while the producer waits for
 * queue space. PCRTC catches up from its monotonic clock next tick. */
bool xr_nv2a_try_tick(NV2AState *d){
    if(!d||!OSTryLockMutex(&d->pfifo.lock.cs))return false;
    pcrtc_update(d);pvideo_tick(d);
    qemu_mutex_unlock(&d->pfifo.lock);
    return true;
}
void xr_nv2a_tick(NV2AState *d){
    if(!d)return;
    qemu_mutex_lock(&d->pfifo.lock);
    pcrtc_update(d);pvideo_tick(d);
    qemu_mutex_unlock(&d->pfifo.lock);
}
bool xr_nv2a_is_bound(XrMemory *mem){return mem&&g_nv2a&&g_nv2a->guest_memory==mem&&mem->nv2a.ctx==g_nv2a;}
bool xr_nv2a_irq_pending(XrMemory *mem){
    NV2AState *d=g_nv2a;if(!d||d->guest_memory!=mem||mem->nv2a.ctx!=d)return false;
    /* IRQ 3 is level-triggered and is polled before APU IRQ 5. Defer a
     * busy poll without acknowledging it or blocking audio on a draw. */
    if(d->queue){
        if(!OSTryLockMutex(&d->pfifo.lock.cs))return false;
    }else qemu_mutex_lock(&d->pfifo.lock);
    pcrtc_update(d);bool asserted=d->irq_asserted;
    qemu_mutex_unlock(&d->pfifo.lock);return asserted;
}
void xr_nv2a_set_method_sink(NV2AState *d,XrNv2aMethodSink cb,void *ctx){if(d){d->method_sink=cb;d->method_context=ctx;}}
bool xr_nv2a_method(NV2AState *d,uint32_t sub,uint32_t method,uint32_t value){
    if(!d||!d->method_sink||sub>=8||method>=0x2000||(method&3))return false;
    if(!d->method_sink(d->method_context,sub,method,value))return false;
    d->pgraph.regs[method/4]=value;return true;
}
void xr_nv2a_set_dma_sink(NV2AState *d,XrNv2aDmaSink sink,void *ctx){if(d){d->dma_sink=sink;d->dma_context=ctx;}}
void xr_nv2a_set_guest_pages(NV2AState *d,XrGuestPages *p){if(d)d->guest_pages=p;}
enum {DMA_PUSH0=1,DMA_PUSH1=2,DMA_PUSH=4,DMA_PULL0=8};
static unsigned control_reg(uint32_t a){
    switch(a){case 0x2000+NV_PFIFO_CACHE1_PUSH0:return DMA_PUSH0;
    case 0x2000+NV_PFIFO_CACHE1_PUSH1:return DMA_PUSH1;
    case 0x2000+NV_PFIFO_CACHE1_DMA_PUSH:return DMA_PUSH;
    case 0x2000+NV_PFIFO_CACHE1_PULL0:return DMA_PULL0;default:return 0;}
}
static bool active_user(NV2AState *d,uint32_t a){return a>=USER_BASE&&a<USER_BASE+32*0x10000u&&((a-USER_BASE)>>16)==(d->pfifo.regs[NV_PFIFO_CACHE1_PUSH1]&31);}
static bool user_alias(NV2AState *d,uint32_t a,uint32_t *reg){
    if(!active_user(d,a))return false;
    switch(a&0xffff){case NV_USER_DMA_PUT:*reg=NV_PFIFO_CACHE1_DMA_PUT;return true;case NV_USER_DMA_GET:*reg=NV_PFIFO_CACHE1_DMA_GET;return true;default:return false;}
}
static bool is_w1c(uint32_t a){return a==NV_PMC_INTR_0||a==0x8000+NV_PVIDEO_INTR||a==0x2000+NV_PFIFO_INTR_0||a==0x9000+NV_PTIMER_INTR_0||a==0x400000+NV_PGRAPH_INTR||a==0x600000+NV_PCRTC_INTR_0;}
static const NV2ABlockInfo *known(uint32_t a){
    for(unsigned i=0;i<NV_NUM_BLOCKS;i++){const NV2ABlockInfo *b=&blocktable[i];if(b->name&&b->ops.read!=nv2a_stub_read&&a>=b->offset&&(uint64_t)a+4<=b->offset+b->size)return b;}return NULL;
}
static uint32_t word_read(NV2AState *d,uint32_t a){
    if(a>=USER_BASE&&a<USER_BASE+32*0x10000u&&(a&0xffff)==NV_USER_REF)
        return d->dma_reference[(a-USER_BASE)>>16];
    uint32_t reg;if(user_alias(d,a,&reg))return d->pfifo.regs[reg];
    if(a>=PRAMIN_BASE&&a<PRAMIN_BASE+memory_region_size(&d->ramin))return ldl_le_p(d->ramin_ptr+a-PRAMIN_BASE);
    const NV2ABlockInfo *b=known(a);return b?(uint32_t)b->ops.read(d,a-b->offset,4):shadow_read(d,a);
}
static void word_write(NV2AState *d,uint32_t a,uint32_t v){
    if(a>=USER_BASE&&a<USER_BASE+32*0x10000u&&(a&0xffff)==NV_USER_REF)return;
    uint32_t reg;if(user_alias(d,a,&reg)){
        if(reg==NV_PFIFO_CACHE1_DMA_GET&&!v)d->dma_physical=false;
        d->pfifo.regs[reg]=v;return;
    }
    if(a>=PRAMIN_BASE&&a<PRAMIN_BASE+memory_region_size(&d->ramin)){
        uint32_t offset=a-PRAMIN_BASE;
        if((offset&~15u)==(d->pfifo.regs[NV_PFIFO_CACHE1_DMA_INSTANCE]&0xffff)*16&&
           ldl_le_p(d->ramin_ptr+offset)!=v)d->dma_physical=false;
        stl_le_p(d->ramin_ptr+offset,v);return;
    }
    if((a==0x2000+NV_PFIFO_CACHE1_DMA_INSTANCE||
        a==0x2000+NV_PFIFO_CACHE1_PUSH1)&&word_read(d,a)!=v)d->dma_physical=false;
    if(a==0x2000+NV_PFIFO_CACHE1_DMA_GET&&!v)d->dma_physical=false;
    const NV2ABlockInfo *b=known(a);if(b)b->ops.write(d,a-b->offset,v,4);else shadow_write(d,a,v);
}
static bool kick_reg(NV2AState *d,uint32_t a){uint32_t reg;if(user_alias(d,a,&reg))return reg==NV_PFIFO_CACHE1_DMA_PUT;
    return a==0x2000+NV_PFIFO_CACHE1_DMA_PUT||a==0x2000+NV_PFIFO_CACHE1_PUSH0||a==0x2000+NV_PFIFO_CACHE1_PUSH1||a==0x2000+NV_PFIFO_CACHE1_DMA_PUSH||a==0x2000+NV_PFIFO_CACHE1_PULL0||a==0x400000+NV_PGRAPH_FIFO||a==NV_PMC_ENABLE;}
/* Return the reason rather than silently discarding a doorbell. The
 * bootstrap accepts unprogrammed FIFO controls only for a USER submit
 * backed by a tracked data allocation; explicit disables remain honored. */
static const char *dma_kick(NV2AState *d,uint32_t *words,const char **mode,uint32_t *blocked){
    uint32_t *r=d->pfifo.regs,raw_get=r[NV_PFIFO_CACHE1_DMA_GET],raw_put=r[NV_PFIFO_CACHE1_DMA_PUT];
    uint32_t instance=(r[NV_PFIFO_CACHE1_DMA_INSTANCE]&0xffff)*16;
    uint32_t inst[4]={0};bool inst_valid=dma_object_words(d,instance,inst);
    DMAObject dma=dma_decode(inst);uint64_t bytes=(uint64_t)dma.limit+1,base=dma.address;
    /* A descriptor can advertise a larger aperture than installed RAM;
     * absolute DMA is still restricted to a pinned allocation in RAM. */
    bool linear=inst_valid&&(dma.dma_class==NV_DMA_FROM_MEMORY_CLASS||dma.dma_class==NV_DMA_IN_MEMORY_CLASS)&&dma.dma_target==0&&
       base<XR_RAM_BYTES&&bytes>=4&&!(base&3)&&!(bytes&3);
    bool absent=inst_valid&&!instance&&!inst[0]&&!inst[1]&&!inst[2]&&!inst[3];
    uint32_t get=raw_get&0x0fffffffu,put=raw_put&0x0fffffffu;
    /* Prefer native object-relative offsets. Identity RAM descriptors and
     * clearly absolute pointers may use the physical allocation path. */
    bool direct=(d->user_pending||d->dma_physical)&&(absent||(linear&&
        (d->dma_physical||!base||(!raw_get&&put==base)||((raw_put>bytes||bytes>XR_RAM_BYTES-base)&&put>=base&&put<=base+bytes))));
    *mode=direct?"physical":"object";
    if(!d->dma_sink)return "no_sink";
    if(raw_get==raw_put){d->user_pending=false;return "idle";}
    if(absent&&!d->user_pending)return "await_user";
    if(r[NV_PFIFO_CACHE1_DMA_STATE]&NV_PFIFO_CACHE1_DMA_STATE_ERROR)return "dma_error";
    *blocked=0;
    if(!(d->pmc.enable&NV_PMC_ENABLE_PFIFO))*blocked|=0x10;
    if(!(d->pmc.enable&NV_PMC_ENABLE_PGRAPH))*blocked|=0x20;
    if(!(d->pgraph.regs[NV_PGRAPH_FIFO]&NV_PGRAPH_FIFO_ACCESS))*blocked|=0x40;
    unsigned require=direct?d->dma_programmed:15;
    if((require&DMA_PUSH0)&&!(r[NV_PFIFO_CACHE1_PUSH0]&NV_PFIFO_CACHE1_PUSH0_ACCESS))*blocked|=DMA_PUSH0;
    if((require&DMA_PUSH1)&&!(r[NV_PFIFO_CACHE1_PUSH1]&NV_PFIFO_CACHE1_PUSH1_MODE))*blocked|=DMA_PUSH1;
    if((require&DMA_PUSH)&&!(r[NV_PFIFO_CACHE1_DMA_PUSH]&NV_PFIFO_CACHE1_DMA_PUSH_ACCESS))*blocked|=DMA_PUSH;
    if((require&DMA_PULL0)&&!(r[NV_PFIFO_CACHE1_PULL0]&NV_PFIFO_CACHE1_PULL0_ACCESS))*blocked|=DMA_PULL0;
    if(*blocked)return "blocked";
    XrPbResult result=XR_PB_BAD_ADDRESS;
    *words=0;
    if(direct){
        uint32_t lo=0,hi=0;
        bool exact_base=false;
        /* The first PUT may be an empty buffer's base rather than an end.
         * Inspect PUT itself before PUT-1, which may belong to another run. */
        if(!raw_get&&put>0&&put<XR_RAM_BYTES&&!(put&3)&&
           xr_pages_dma_acquire(d->guest_pages,put,&lo,&hi)){
            exact_base=put==lo;
            bool covered=absent||(lo>=base&&hi<=base+bytes);
            xr_pages_dma_release(d->guest_pages,lo,hi);
            if(exact_base&&covered){
                r[NV_PFIFO_CACHE1_DMA_GET]=raw_put;
                d->dma_physical=true;d->user_pending=false;
                return "done"; /* no walk, no accepted packet */
            }
        }
        if(!exact_base&&put>0&&put<=XR_RAM_BYTES&&!(put&3)&&!(get&3)&&get<XR_RAM_BYTES&&
           xr_pages_dma_acquire(d->guest_pages,get?get:put-1,&lo,&hi)){
            uint32_t first=get?get:lo;
            if(first>=lo&&first<hi&&put>=lo&&put<=hi&&(!linear||(lo>=base&&hi<=base+bytes)))
                result=d->dma_sink(d->dma_context,lo,hi,first,put,words,false);
            xr_pages_dma_release(d->guest_pages,lo,hi);
        }
    }else if(linear&&bytes<=XR_RAM_BYTES-base&&raw_get<=bytes&&raw_put<=bytes&&!(raw_get&3)&&!(raw_put&3)){
        result=d->dma_sink(d->dma_context,(uint32_t)base,(uint32_t)(base+bytes),(uint32_t)(base+raw_get),(uint32_t)(base+raw_put),words,true);
    }
    d->user_pending=false;
    if(result&&!direct)xr_telemetry_nv_walk_object(result,*words,instance/16,inst,inst_valid);
    else xr_telemetry_nv_walk(result,*words);
    if(result==XR_PB_DONE){d->dma_physical=direct;r[NV_PFIFO_CACHE1_DMA_GET]=raw_put;return "done";}
    SET_MASK(r[NV_PFIFO_CACHE1_DMA_STATE],NV_PFIFO_CACHE1_DMA_STATE_ERROR,(uint32_t)(result==XR_PB_BAD_ADDRESS?NV_PFIFO_CACHE1_DMA_STATE_ERROR_PROTECTION:NV_PFIFO_CACHE1_DMA_STATE_ERROR_RESERVED_CMD));
    d->pfifo.pending_interrupts|=NV_PFIFO_INTR_0_DMA_PUSHER;nv2a_update_irq(d);
    switch(result){case XR_PB_BAD_ADDRESS:return "bad_address";case XR_PB_BAD_COMMAND:return "bad_command";case XR_PB_LIMIT:return "budget";default:return "sink_rejected";}
}
static bool valid_access(NV2AState *d,uint32_t a,unsigned n){return d&&(n==1||n==2||n==4||n==8)&&a<MMIO_BYTES&&n<=MMIO_BYTES-a;}
/* The producer lock orders USER writes from all guest threads. The CPU1
 * worker never takes that lock. Only it runs a queued PUT, under the normal
 * PFIFO mutex, and only dma_kick may advance GET. One slot may be executing
 * while the guest assembles and posts the next slot. */
typedef struct {
    OSEvent ready,accepted,retired;
    unsigned ack;
    unsigned completion; /* 0 running, 1 waiter registered, 2 retired */
    uint32_t address,value,capacity;
    uint8_t *copy;
    bool released,quit;
    const uint8_t *base,*captured;
    uint32_t end,limit,bytes;
    XrNv2aLinearCheck check;
} DmaJob;
/* Register only if CPU1 has not yet released the source. Every signal
 * has exactly one waiter and is consumed before this slot is reused. */
static inline void accept_snapshot(DmaJob *job){
    if(__atomic_exchange_n(&job->ack,2,__ATOMIC_ACQ_REL)==1)
        OSSignalEvent(&job->accepted);
}
static inline void wait_snapshot(DmaJob *job){
    unsigned pending=0;
    /* CPU2 revisits the last PUT when scheduling the next slot. A
     * published snapshot needs an acquire, not a failed compare/exchange
     * on CPU1's cache line. Preserve the waiter handshake for races. */
    for(unsigned i=0;i<32;i++){
        if(__atomic_load_n(&job->ack,__ATOMIC_RELAXED)==2){
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            return;
        }
    }
    if(__atomic_compare_exchange_n(&job->ack,&pending,1,false,
                                   __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
        OSWaitEvent(&job->accepted);
}
typedef struct XrDmaQueue {
    OSMutex submit;
    DmaJob jobs[2],*current,*pending;
    XrThread *thread;
    uint32_t next;
    uint64_t released_at,async_ticks;
    unsigned ahead;
    XrNvWorkerStats stats;
} XrDmaQueue;
static bool write_locked(void *,uint32_t,unsigned,uint64_t);
static bool read_locked(void *,uint32_t,unsigned,uint64_t *);

static int dma_worker(void *arg){
    NV2AState *d=arg;
    XrDmaQueue *q=d->queue;
    q->stats.core=OSGetCoreId();
    for(unsigned i=0;;i^=1){
        DmaJob *job=&q->jobs[i];
        OSWaitEvent(&job->ready);
        if(job->quit)break;
        q->current=job;
        job->released=false;
        q->stats.submitted++;
        q->stats.slots|=1u<<i;
        write_locked(d,job->address,4,job->value);
        if(job->released)q->async_ticks+=OSGetSystemTime()-q->released_at;
        q->current=NULL;
        if(!job->released)accept_snapshot(job);
        /* FIFO ordering protects slot reuse. Only a consumer that won
         * registration can receive a signal and must consume it first. */
        if(__atomic_exchange_n(&job->completion,2,__ATOMIC_ACQ_REL)==1)
            OSSignalEvent(&job->retired);
        if(q->stats.submitted==1||!(q->stats.submitted&255u))
            xr_telemetry_note("telemetry=nv2a_worker core=%u puts=%u snapshots=%u slots=%u post_ack_us=%llu",
                q->stats.core,q->stats.submitted,q->stats.snapshots,q->stats.slots,
                (unsigned long long)OSTicksToMicroseconds(q->async_ticks));
    }
    return 0;
}
bool xr_nv2a_worker_start(NV2AState *d){
    if(!d||d->queue||!d->dma_sink)return false;
    XrDmaQueue *q=calloc(1,sizeof *q);
    if(!q)return false;
    OSInitMutex(&q->submit);
    for(unsigned i=0;i<2;i++){
        OSInitEvent(&q->jobs[i].ready,false,OS_EVENT_MODE_AUTO);
        OSInitEvent(&q->jobs[i].accepted,false,OS_EVENT_MODE_AUTO);
        OSInitEvent(&q->jobs[i].retired,false,OS_EVENT_MODE_AUTO);
    }
    d->queue=q;
    q->thread=xr_thread_start_affinity(dma_worker,d,512*1024,16,OS_THREAD_ATTRIB_AFFINITY_CPU1);
    if(!q->thread){d->queue=NULL;free(q);return false;}
    return true;
}
static void drain_submitted(XrDmaQueue *q){
    /* submit serializes producers. Acknowledging the newest PUT implies
     * every older slot retired on the single FIFO worker. Reads following
     * the first drain therefore need no event operations. */
    if(q->pending){
        DmaJob *job=q->pending;
        unsigned running=0;
        if(__atomic_load_n(&job->completion,__ATOMIC_ACQUIRE)!=2 &&
           __atomic_compare_exchange_n(&job->completion,&running,1,false,
                                       __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
            OSWaitEvent(&job->retired);
        q->pending=NULL;
    }
}
void xr_nv2a_worker_drain(NV2AState *d){
    XrDmaQueue *q=d?d->queue:NULL;
    if(!q)return;
    OSLockMutex(&q->submit);
    drain_submitted(q);
    OSUnlockMutex(&q->submit);
}
/* Lifecycle operations require stopped guest workers and a live backend. */
XrNvWorkerStats xr_nv2a_worker_stop(NV2AState *d){
    XrDmaQueue *q=d?d->queue:NULL;
    if(!q)return (XrNvWorkerStats){0};
    drain_submitted(q);
    DmaJob *job=&q->jobs[q->next];
    job->quit=true;
    OSSignalEvent(&job->ready);
    if(!xr_thread_join(&q->thread,NULL))abort();
    XrNvWorkerStats stats=q->stats;
    stats.ahead=q->ahead;
    d->queue=NULL;
    for(unsigned i=0;i<2;i++)free(q->jobs[i].copy);
    free(q);
    return stats;
}

/* Called under PFIFO to capture a candidate contiguous range.
 * The Xbox owns its bound DMA resources until the real GET/reference
 * fence. Copy command words so the CPU can immediately reuse the ring. */
const uint8_t *xr_nv2a_snapshot(NV2AState *d,const uint8_t *src,uint32_t size){
    XrDmaQueue *q=d->queue;
    DmaJob *job=q?q->current:NULL;
    if(!job||job->released||!size||size>2u*1024*1024)return NULL;
    if(job->captured==src&&job->bytes==size)return job->copy;
    if(size>job->capacity){
        unsigned capacity=(size+65535u)&~65535u;
        uint8_t *p=realloc(job->copy,capacity);
        if(!p)return NULL;
        job->capacity=capacity;job->copy=p;
    }
    memcpy(job->copy,src,size);
    return job->copy;
}
void xr_nv2a_snapshot_ready(NV2AState *d,const uint8_t *ram,uint32_t end,
                            uint32_t limit,XrNv2aLinearCheck check){
    XrDmaQueue *q=d->queue;
    DmaJob *job=q->current;
    job->base=ram;job->end=end;job->limit=limit;job->check=check;
    job->released=true;
    q->stats.snapshots++;
    q->released_at=OSGetSystemTime();
    accept_snapshot(job);
}
static bool bus_read(void *ctx,uint32_t addr,unsigned n,uint64_t *v){
    NV2AState *d=ctx;
    XrDmaQueue *q=d?d->queue:NULL;
    if(!q)return read_locked(ctx,addr,n,v);
    OSLockMutex(&q->submit);
    /* PFB write-combine flush is a CPU producer barrier, not GPU idle.
     * The worker never writes this register. All bus callers serialize here. */
    if(v&&n==4&&addr==0x100410u){
        *v=pfb_read(d,NV_PFB_WBC,4);
        OSUnlockMutex(&q->submit);
        return true;
    }
    drain_submitted(q);
    bool ok=read_locked(ctx,addr,n,v);
    OSUnlockMutex(&q->submit);
    return ok;
}
/* The last acknowledged linear tail cannot rebind subchannels. While
 * CPU1 owns it, CPU2 can freeze a consecutive range within the same
 * physical aperture. GET and reference reads still drain in FIFO order.
 * Never speculate through a jump, a fence or a change of DMA mapping. */
static bool queue_ahead(DmaJob *prev,DmaJob *job,uint32_t address,uint32_t put){
    if(!prev||!prev->released||prev->address!=address||prev->value!=prev->end||
       put<=prev->end||put>prev->limit||put>XR_KERNEL_DATA_BASE||(put&3))return false;
    uint32_t n=put-prev->end;
    if(n<64||n>job->capacity||!prev->check)return false;
    const uint8_t *src=prev->base+prev->end;
    memcpy(job->copy,src,n);
    if(!prev->check(job->copy,n))return false;
    job->captured=src;job->bytes=n;
    return true;
}
static bool bus_write(void *ctx,uint32_t addr,unsigned n,uint64_t v){
    NV2AState *d=ctx;
    XrDmaQueue *q=d?d->queue:NULL;
    if(!q)return write_locked(ctx,addr,n,v);
    OSLockMutex(&q->submit);
    bool ok=true;
    if(n==4&&addr==0x100410u){
        __atomic_thread_fence(__ATOMIC_RELEASE);
        pfb_write(d,NV_PFB_WBC,v,4);
    }else if(n==4&&addr>=USER_BASE&&addr<USER_BASE+32*0x10000u&&
       (addr&0xffff)==NV_USER_DMA_PUT){
        DmaJob *job=&q->jobs[q->next];
        /* One accepted slot plus at most one frozen slot in flight. */
        /* Synchronous submissions were acknowledged before bus_write
         * returned. Only an ahead submission can still own its source. */
        if(q->pending&&q->pending->captured)wait_snapshot(q->pending);
        job->captured=NULL;
        bool ahead=queue_ahead(q->pending,job,addr,(uint32_t)v);
        __atomic_store_n(&job->ack,0,__ATOMIC_RELAXED);
        __atomic_store_n(&job->completion,0,__ATOMIC_RELAXED);
        job->address=addr;job->value=(uint32_t)v;
        q->next^=1;
        OSSignalEvent(&job->ready);
        if(!ahead)wait_snapshot(job);
        else if(!(q->ahead++&1023u))xr_telemetry_note("telemetry=nv2a_ahead puts=%u bytes=%u",q->ahead,job->bytes);
        q->pending=job;
    }else{
        drain_submitted(q);
        ok=write_locked(ctx,addr,n,v);
    }
    OSUnlockMutex(&q->submit);
    return ok;
}

static bool read_locked(void *ctx,uint32_t a,unsigned n,uint64_t *v){
    NV2AState *d=ctx;if(!v||!valid_access(d,a,n))return false;
    qemu_mutex_lock(&d->pfifo.lock);uint64_t result=0;unsigned done=0;
    while(done<n){uint32_t addr=a+done,aligned=addr&~3u;unsigned lane=addr&3,c=4-lane;if(c>n-done)c=n-done;
        uint32_t mask=c==4?UINT32_MAX:(1u<<(8*c))-1;result|=(uint64_t)((word_read(d,aligned)>>(lane*8))&mask)<<(8*done);done+=c;}
    *v=result;qemu_mutex_unlock(&d->pfifo.lock);return true;
}
static bool write_locked(void *ctx,uint32_t a,unsigned n,uint64_t v){
    NV2AState *d=ctx;if(!valid_access(d,a,n))return false;
    qemu_mutex_lock(&d->pfifo.lock);unsigned done=0;bool kick=false,doorbell=false;
    while(done<n){uint32_t addr=a+done,aligned=addr&~3u;unsigned lane=addr&3,c=4-lane;if(c>n-done)c=n-done;
        uint32_t mask=(c==4?UINT32_MAX:(1u<<(8*c))-1)<<(lane*8),part=((uint32_t)(v>>(8*done))<<(lane*8))&mask;
        /* W1C must never clear latched bits in untouched byte lanes. */
        uint32_t value=is_w1c(aligned)||mask==UINT32_MAX?part:(word_read(d,aligned)&~mask)|part;
        word_write(d,aligned,value);d->dma_programmed|=control_reg(aligned);
        if(aligned>=USER_BASE&&aligned<USER_BASE+32*0x10000u&&(aligned&0xffff)==NV_USER_DMA_PUT){
            if(active_user(d,aligned)){doorbell=true;d->user_pending=true;}
            else xr_telemetry_nv_doorbell(value,d->pfifo.regs[NV_PFIFO_CACHE1_DMA_GET],d->pfifo.regs[NV_PFIFO_CACHE1_DMA_INSTANCE],"inactive_channel","none",0,0);
        }
        kick|=kick_reg(d,aligned);done+=c;}
    if(kick){
        uint32_t *r=d->pfifo.regs,words=0,blocked=0;const char *mode="none";
        bool report=doorbell||d->user_pending;
        if(doorbell)xr_telemetry_nv_doorbell(r[NV_PFIFO_CACHE1_DMA_PUT],r[NV_PFIFO_CACHE1_DMA_GET],r[NV_PFIFO_CACHE1_DMA_INSTANCE],"submit","pending",0,0);
        xr_profile_dma_begin();
        const char *status=dma_kick(d,&words,&mode,&blocked);
        xr_profile_dma_end();
        if(report)xr_telemetry_nv_doorbell(r[NV_PFIFO_CACHE1_DMA_PUT],r[NV_PFIFO_CACHE1_DMA_GET],r[NV_PFIFO_CACHE1_DMA_INSTANCE],status,mode,words,blocked);
    }
    qemu_mutex_unlock(&d->pfifo.lock);return true;
}
XrMmioDevice xr_nv2a_bus(NV2AState *d){return (XrMmioDevice){d,bus_read,bus_write};}
