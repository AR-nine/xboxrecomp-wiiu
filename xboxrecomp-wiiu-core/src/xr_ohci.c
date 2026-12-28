/* OHCI register subset adapted from upstream src/usb/ohci.c (two MCPX
 * controllers). No attached USB devices or TD execution in this subset. */
#include "xr_ohci.h"
#include "xr_telemetry.h"
#include <stdlib.h>
#include <string.h>
enum {REV=0,CTL=4,CMD=8,STS=12,IEN=16,IDS=20,HCCA=24,
      PERIOD=28,CHED=32,CUR=36,BHED=40,BUR=44,DONE=48,FI=52,FR=56,FN=60,
      PS=64,LS=68,RHA=72,RHB=76,RHS=80,PORT=84};
enum {SF=4,UE=16,FNO=32,RHSC=64,MIE=0x80000000u};
typedef struct {struct XrOhci *owner;OSMutex lock;uint32_t reg[25];uint64_t frame_ns;
    unsigned index,trace;} Controller;
struct XrOhci {XrMemory *m;Controller hc[2];};
static void reset(Controller *h){
    memset(h->reg,0,sizeof h->reg);h->reg[REV/4]=0x10;h->reg[FI/4]=0x27782edf;
    h->reg[PS/4]=0x3e67;h->reg[LS/4]=0x628;h->reg[RHA/4]=0x202;
    h->reg[PORT/4]=h->reg[PORT/4+1]=0x100;h->frame_ns=xr_monotonic_ns();
}
static void tick(Controller *h){
    uint64_t now=xr_monotonic_ns();
    if((h->reg[CTL/4]&0xc0)!=0x80){h->frame_ns=now;return;}
    uint64_t elapsed=(now-h->frame_ns)/1000000;
    if(!elapsed)return;
    h->frame_ns+=elapsed*1000000;uint32_t old=h->reg[FN/4];
    h->reg[FN/4]=(old+elapsed)&0xffff;
    h->reg[STS/4]|=SF;if(elapsed>0xffffu-old)h->reg[STS/4]|=FNO;
    uint32_t a=h->reg[HCCA/4];
    if(a&&(a>=XR_RAM_BYTES||a>XR_RAM_BYTES-256||!xr_guest_store(h->owner->m,a+0x80,2,h->reg[FN/4])))h->reg[STS/4]|=UE;
}
static bool access_ok(uint32_t off,unsigned n){return (n==1||n==2||n==4)&&!(off&(n-1))&&off<4096&&n<=4096-off;}
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *v){
    Controller *h=ctx;if(!v||!access_ok(off,n))return false;
    OSLockMutex(&h->lock);tick(h);uint32_t a=off&~3u,w=a/4<25?h->reg[a/4]:0;
    if(a==IDS)w=h->reg[IEN/4];
    if(a==FR&&(h->reg[CTL/4]&0xc0)==0x80){
        uint32_t fi=h->reg[FI/4]&0x3fff;
        uint64_t ns=xr_monotonic_ns()-h->frame_ns;if(ns>1000000)ns=1000000;
        w=fi-(uint32_t)(ns*fi/1000000);
    }
    *v=(w>>(8*(off&3)))&(UINT32_MAX>>(32-8*n));OSUnlockMutex(&h->lock);return true;
}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t val){
    Controller *h=ctx;if(!access_ok(off,n))return false;
    OSLockMutex(&h->lock);tick(h);
    uint32_t a=off&~3u,shift=8*(off&3),mask=(UINT32_MAX>>(32-8*n))<<shift,
        v=((uint32_t)val<<shift)&mask,old=a/4<25?h->reg[a/4]:0,next=(old&~mask)|v;
    if(h->trace++<32)xr_telemetry_note("telemetry=ohci_write hc=%u offset=%04x val=%08x",h->index,off,(uint32_t)val);
    switch(a){
    case REV:case FR:case FN:case PERIOD:case DONE:break;
    case CMD:
        if(v&1)reset(h);
        else {
            /* A list with actual descriptors needs a real USB bus executor.
             * Raise UnrecoverableError instead of fabricating completed TDs. */
            if(((v&2)&&h->reg[CHED/4])||((v&4)&&h->reg[BHED/4])){
                h->reg[STS/4]|=UE;xr_telemetry_note("telemetry=ohci_td_unsupported hc=%u cmd=%08x",h->index,v);
            }
        }break;
    case STS:h->reg[STS/4]&=~v;break;
    case IEN:h->reg[IEN/4]|=v;break;
    case IDS:h->reg[IEN/4]&=~v;break;
    case HCCA:h->reg[HCCA/4]=next&~255u;break;
    case CHED:case CUR:case BHED:case BUR:h->reg[a/4]=next&~15u;break;
    case RHA:h->reg[RHA/4]=(next&~255u)|2;break;
    case RHS:/* NPS: always powered, no connected devices or overcurrent. */break;
    case PORT:case PORT+4:
        /* Disconnected ports stay disconnected. No fake reset success. */
        h->reg[a/4]&=~(v&0x1f0000u);h->reg[a/4]&=~(v&1?2u:0u);
        if(!(h->reg[RHA/4]&0x200)){if(v&0x100)h->reg[a/4]|=0x100;if(v&0x200)h->reg[a/4]&=~0x100u;}
        break;
    default:if(a/4<25&&a<PORT)h->reg[a/4]=next;break;
    }
    OSUnlockMutex(&h->lock);return true;
}
XrOhci *xr_ohci_create(XrMemory *m){
    if(!m||!m->ram||m->ohci0.ctx||m->ohci1.ctx)return NULL;
    XrOhci *o=calloc(1,sizeof *o);if(!o)return NULL;o->m=m;
    for(unsigned i=0;i<2;i++){Controller *h=&o->hc[i];h->owner=o;h->index=i;OSInitMutex(&h->lock);reset(h);
        xr_memory_bind_device(m,i?XR_MMIO_OHCI1:XR_MMIO_OHCI0,(XrMmioDevice){h,rd,wr});}
    return o;
}
void xr_ohci_destroy(XrOhci *o){if(!o)return;for(unsigned i=0;i<2;i++)xr_memory_bind_device(o->m,i?XR_MMIO_OHCI1:XR_MMIO_OHCI0,(XrMmioDevice){0});free(o);}
bool xr_ohci_irq_pending(XrMemory *m,unsigned vector){
    /* MCPX USB0 is bus IRQ 1; USB1 is bus IRQ 9. */
    if(!m||(vector!=1&&vector!=9))return false;
    XrMmioDevice *d=vector==1?&m->ohci0:&m->ohci1;
    if(d->read!=rd||!d->ctx)return false;
    Controller *h=d->ctx;OSLockMutex(&h->lock);tick(h);
    uint32_t en=h->reg[IEN/4];bool pending=(en&MIE)&&(en&h->reg[STS/4]&~MIE);
    OSUnlockMutex(&h->lock);return pending;
}
