/* MCPX Ethernet register subset for an unplugged cable. Register offsets
 * and MII command fields cross-checked against the public forcedeth driver:
 * https://github.com/torvalds/linux/blob/master/drivers/net/ethernet/nvidia/forcedeth.c
 * No host networking, fabricated receive packets, or unvalidated guest DMA. */
#include "xr_boot.h"
#include "xr_nvnet.h"
#include "xr_telemetry.h"
#include <stdlib.h>
#include <string.h>
enum { IRQ=0, IRQ_MASK=4, TX_CTL=0x84, TX_STATUS=0x88,
       RX_CTL=0x94,RX_STATUS=0x98, TX_RING=0x100,RX_RING=0x104,
       RING_SIZE=0x108,LINK_SPEED=0x110,SETUP5=0x130,TXRX=0x144,
       MII_STATUS=0x180,MII_MASK=0x184,ADAPTER=0x188,MII_CTL=0x190,MII_DATA=0x194 };
enum {MII_BUSY=0x8000,MII_WRITE=0x400,PHY_CONTROL=0,PHY_STATUS=1,
      PHY_ID1=2,PHY_ID2=3,PHY_ADV=4,PHY_PARTNER=5};
struct XrNvNet {XrMemory *m;OSMutex lock;uint32_t r[0x10000/4];uint16_t phy[32];unsigned trace;};
static void phy_reset(XrNvNet *n){
    memset(n->phy,0,sizeof n->phy);
    n->phy[PHY_CONTROL]=0x1140; /* autoneg enabled, reset complete */
    n->phy[PHY_STATUS]=0x7809; /* 10/100 capabilities, no link or autoneg complete */
    n->phy[PHY_ID1]=0x0020;n->phy[PHY_ID2]=0x6051; /* virtual Broadcom-compatible PHY */
    n->phy[PHY_ADV]=0x01e1;
}
static bool good(uint32_t off,unsigned width){return (width==1||width==2||width==4)&&off<0x10000&&width<=0x10000-off;}
static void mdio(XrNvNet *n,uint32_t control){
    unsigned phy=(control>>5)&31u,reg=control&31u;
    n->r[MII_CTL/4]=control&~MII_BUSY;
    /* MCPX virtual PHY at address 1. Nonexistent PHY reads fail normally. */
    if(phy!=1){n->r[MII_DATA/4]=0xffff;n->r[MII_STATUS/4]|=1;return;}
    n->r[MII_STATUS/4]&=~1u;
    if(control&MII_WRITE){
        uint16_t value=n->r[MII_DATA/4];
        if(reg==PHY_CONTROL){if(value&0x8000)phy_reset(n);else n->phy[reg]=value&~0x0200u;}
        else if(reg!=PHY_STATUS&&reg!=PHY_ID1&&reg!=PHY_ID2&&reg!=PHY_PARTNER)n->phy[reg]=value;
    }else n->r[MII_DATA/4]=n->phy[reg];
}
static void write_word(XrNvNet *n,uint32_t a,uint32_t bits,uint32_t mask){
    uint32_t *r=&n->r[a/4],next=(*r&~mask)|bits;
    switch(a){
    case IRQ:case MII_STATUS:case TX_STATUS:case RX_STATUS:*r&=~bits;break;
    case TXRX:
        /* Reset and kick are commands, not permanently busy status. Offline
         * transmission cannot complete successfully; leave descriptors alone. */
        if(bits&0x10){n->r[TX_STATUS/4]=n->r[RX_STATUS/4]=0;n->r[IRQ/4]=0;}
        if((bits&1)&&(n->r[TX_CTL/4]&1))n->r[IRQ/4]|=8; /* TX error */
        *r=(next&~0x11u)|8;break;
    case ADAPTER:*r=next&~4u;break; /* no physical link */
    case SETUP5:*r=next|0x80000000u;break; /* internal setup ready */
    case MII_CTL:
        if(mask&0xffffu)mdio(n,next);else *r=next&~MII_BUSY;
        break;
    default:*r=next;break;
    }
}
static bool rd(void *ctx,uint32_t off,unsigned width,uint64_t *raw){
    XrNvNet *n=ctx;if(!raw||!good(off,width))return false;OSLockMutex(&n->lock);
    uint64_t v=0;for(unsigned i=0;i<width;i++){uint32_t p=off+i;v|=(uint64_t)((n->r[p/4]>>(8*(p&3)))&255u)<<(8*i);}
    *raw=v;OSUnlockMutex(&n->lock);return true;
}
static bool wr(void *ctx,uint32_t off,unsigned width,uint64_t raw){
    XrNvNet *n=ctx;if(!good(off,width))return false;OSLockMutex(&n->lock);
    if(xr_boot_trace_write(n->trace++,80))xr_telemetry_note("telemetry=nvnet_write off=%04x width=%u value=%08x",off,width,(uint32_t)raw);
    for(unsigned i=0;i<width;){uint32_t p=off+i,a=p&~3u,mask=0,bits=0;
        do{unsigned shift=8*((off+i)&3);mask|=255u<<shift;bits|=(uint32_t)((raw>>(8*i))&255u)<<shift;i++;}
        while(i<width&&((off+i)&~3u)==a);
        write_word(n,a,bits,mask);
    }
    OSUnlockMutex(&n->lock);return true;
}
XrNvNet *xr_nvnet_create(XrMemory *m){
    if(!m||!m->ram||m->nic.ctx||m->nic.read||m->nic.write)return NULL;
    XrNvNet *n=xr_boot_calloc("nvnet",1,sizeof *n);if(!n)return NULL;
    n->m=m;OSInitMutex(&n->lock);phy_reset(n);n->r[TXRX/4]=8;n->r[SETUP5/4]=0x80000000;
    if(!xr_memory_bind_device(m,XR_MMIO_NIC,(XrMmioDevice){n,rd,wr})){free(n);return NULL;}return n;
}
void xr_nvnet_destroy(XrNvNet *n){if(n){xr_memory_bind_device(n->m,XR_MMIO_NIC,(XrMmioDevice){0});free(n);}}
