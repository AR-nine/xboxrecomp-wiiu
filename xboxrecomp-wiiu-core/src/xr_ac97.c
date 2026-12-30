/* ICH/MCPX AC'97 mixer and bus-master register model.
 * PCM stereo output at 48 kHz; disconnected capture yields silence.
 * No compressed SPDIF encoding, variable-rate conversion or native IRQ yet. */
#include "xr_boot.h"
#include "xr_ac97.h"
#include "xr_telemetry.h"
#include <stdlib.h>
#include <string.h>
enum {DCH=1,CELV=2,LVBCI=4,BCIS=8,FIFOE=16,RUN=1,RESET=2};
typedef struct {uint32_t bd,addr;uint16_t remaining,sr;uint8_t civ,lvi,cr;bool loaded,exhausted,ioc;} Channel;
struct XrAc97 {XrMemory *m;XrAc97Submit submit;OSMutex lock;uint16_t codec[2][64];Channel c[4];uint32_t glob,digital;uint64_t tick_ns;unsigned traces;};
static void codec_reset(uint16_t *r){
    memset(r,0,128);r[1]=0x8000;r[9]=0x8808;r[0x26/2]=15;
    r[0x28/2]=4; /* SPDIF capability, fixed 48 kHz */
    r[0x2c/2]=r[0x2e/2]=r[0x30/2]=r[0x32/2]=r[0x34/2]=48000;
    r[0x7c/2]=0x4144;r[0x7e/2]=0x5370;
}
static void reset_channel(Channel *c){memset(c,0,sizeof *c);c->sr=DCH|CELV;}
static bool access_ok(uint32_t off,unsigned n){return (n==1||n==2||n==4)&&off<0x10000&&n<=0x10000-off;}
static Channel *channel(XrAc97 *a,uint32_t off,uint32_t *reg){
    unsigned i=off>=0x100?(off-0x100)/16:UINT32_MAX;
    if(i==4||i==7)i=3;else if(i>=3)return NULL;
    *reg=off&15;return &a->c[i];
}
static uint32_t status(XrAc97 *a){
    uint32_t v=0x300;
    for(unsigned i=0;i<4;i++){Channel *c=&a->c[i];if(((c->sr&BCIS)&&(c->cr&16))||((c->sr&LVBCI)&&(c->cr&4))||((c->sr&FIFOE)&&(c->cr&8)))v|=1u<<(i==3?4:5+i);}
    return v;
}
static uint8_t read_byte(XrAc97 *a,uint32_t off){
    if(off<0x100){uint16_t v=a->codec[off/128][(off&127)/2];return (uint8_t)(v>>(8*(off&1)));}
    if(off>=0x17c&&off<0x180)return (uint8_t)(a->digital>>(8*(off-0x17c)));
    if(off>=0x12c&&off<0x130)return (uint8_t)(a->glob>>(8*(off-0x12c)));
    if(off>=0x130&&off<0x134)return (uint8_t)(status(a)>>(8*(off-0x130)));
    uint32_t r;Channel *c=channel(a,off,&r);if(!c)return 0;
    if(r<4)return (uint8_t)(c->bd>>(8*r));
    switch(r){case 4:return c->civ;case 5:return c->lvi;case 6:return (uint8_t)c->sr;case 7:return (uint8_t)(c->sr>>8);
    case 8:return (uint8_t)c->remaining;case 9:return (uint8_t)(c->remaining>>8);case 10:return (c->civ+1)&31;case 11:return c->cr;default:return 0;}
}
static void write_byte(XrAc97 *a,uint32_t off,uint8_t v){
    if(off<0x100){
        uint16_t *r=a->codec[off/128];unsigned idx=(off&127)/2;
        if(!idx){codec_reset(r);return;}
        if(idx==0x28/2||idx>=0x7c/2||(idx>=0x2c/2&&idx<=0x34/2))return;
        unsigned shift=8*(off&1);r[idx]=(r[idx]&~(0xffu<<shift))|((uint16_t)v<<shift);
        if(idx==0x26/2)r[idx]=(r[idx]&0xff00)|15;
        if(idx==0x2a/2)r[idx]&=4; /* fixed rate */
        return;
    }
    if(off>=0x17c&&off<0x180){unsigned shift=8*(off-0x17c);a->digital=(a->digital&~(255u<<shift))|((uint32_t)v<<shift);return;}
    if(off>=0x12c&&off<0x130){
        unsigned shift=8*(off-0x12c);a->glob=(a->glob&~(255u<<shift))|((uint32_t)v<<shift);
        if(off==0x12c){if(!(v&2)){a->digital=0;for(unsigned i=0;i<4;i++)reset_channel(&a->c[i]);codec_reset(a->codec[0]);codec_reset(a->codec[1]);}a->glob&=~4u;}
        return;
    }
    if(off>=0x130&&off<0x138)return; /* ready / channel summary / CAS */
    uint32_t r;Channel *c=channel(a,off,&r);if(!c)return;
    if(r<4){if(!(c->cr&RUN)){unsigned shift=8*r;c->bd=((c->bd&~(255u<<shift))|((uint32_t)v<<shift))&~7u;}return;}
    if(r==5){c->lvi=v&31;
        if(c->exhausted&&c->civ!=c->lvi){c->civ=(c->civ+1)&31;c->exhausted=false;if(c->cr&RUN)c->sr&=~DCH;}
        if(c->civ==c->lvi)c->sr|=CELV;else c->sr&=~CELV;
    }else if(r==6)c->sr&=~(v&(LVBCI|BCIS|FIFOE));
    else if(r==11){if(v&RESET){reset_channel(c);return;}c->cr=v&0x1d;if((v&RUN)&&!c->exhausted)c->sr&=~DCH;else c->sr|=DCH;}
}
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *out){
    XrAc97 *a=ctx;if(!out||!access_ok(off,n))return false;OSLockMutex(&a->lock);*out=0;
    for(unsigned i=0;i<n;i++)*out|=(uint64_t)read_byte(a,off+i)<<(8*i);
    OSUnlockMutex(&a->lock);return true;
}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t v){
    XrAc97 *a=ctx;if(!access_ok(off,n))return false;OSLockMutex(&a->lock);
    if(xr_boot_trace_write(a->traces++,48))xr_telemetry_note("telemetry=ac97_write off=%04x size=%u data=%08x",off,n,(uint32_t)v);
    for(unsigned i=0;i<n;i++)write_byte(a,off+i,(uint8_t)(v>>(8*i)));
    OSUnlockMutex(&a->lock);return true;
}
static bool load_desc(XrAc97 *a,Channel *c){
    uint64_t ptr,flags,desc=(uint64_t)c->bd+8ull*c->civ;
    if(!c->bd||desc>XR_RAM_BYTES-8||!xr_guest_load(a->m,(uint32_t)desc,4,&ptr)||!xr_guest_load(a->m,(uint32_t)desc+4,4,&flags))return false;
    unsigned words=(uint16_t)flags;
    if(!words||ptr>=XR_RAM_BYTES||ptr&1||2ull*words>XR_RAM_BYTES-ptr)return false;
    c->addr=(uint32_t)ptr;c->remaining=words;c->ioc=(flags&0x80000000u)!=0;c->loaded=true;return true;
}
static void fail(Channel *c){c->sr|=DCH|FIFOE;c->cr&=~RUN;}
static void advance(XrAc97 *a,Channel *c,unsigned frames,bool output,bool mono){
    while(frames&&(c->cr&RUN)&&!c->exhausted){
        if(!c->loaded&&!load_desc(a,c)){fail(c);break;}
        unsigned lanes=mono?1:2,n=c->remaining/lanes;if(!n){fail(c);break;}
        if(n>frames)n=frames;
        if(n>32)n=32;
        uint8_t bytes[128]={0};
        if(output){
            if(!xr_memory_ram_read(a->m,c->addr,bytes,n*lanes*2)){fail(c);break;}
            int16_t pcm[64];for(unsigned i=0;i<n*2;i++)pcm[i]=(int16_t)((uint16_t)bytes[2*i]|((uint16_t)bytes[2*i+1]<<8));
            if(!a->submit||!a->submit(pcm,(int)n))break; /* backpressure: no fake completion */
        }else if(!xr_memory_ram_write(a->m,c->addr,bytes,n*lanes*2)){fail(c);break;}
        c->addr+=n*lanes*2;c->remaining-=n*lanes;frames-=n;
        if(c->remaining)continue;
        c->loaded=false;if(c->ioc)c->sr|=BCIS;
        if(c->civ==c->lvi){c->exhausted=true;c->sr|=DCH|CELV|LVBCI;break;}
        c->civ=(c->civ+1)&31;if(c->civ==c->lvi)c->sr|=CELV;else c->sr&=~CELV;
    }
}
void xr_ac97_step(XrAc97 *a,unsigned frames){if(!a)return;if(frames>2048)frames=2048;OSLockMutex(&a->lock);
    for(unsigned i=0;i<4;i++)advance(a,&a->c[i],frames,i==1||i==3,i==2);
    OSUnlockMutex(&a->lock);
}
void xr_ac97_tick(XrAc97 *a){if(!a)return;uint64_t now=xr_monotonic_ns(),elapsed=now-a->tick_ns;
    unsigned frames=(unsigned)((elapsed<50000000?elapsed:50000000)*48000/1000000000);
    if(frames){a->tick_ns=now;xr_ac97_step(a,frames);}
}
XrAc97 *xr_ac97_create(XrMemory *m,XrAc97Submit submit){
    if(!m||!m->ram||m->ac97.ctx)return NULL;
    XrAc97 *a=xr_boot_calloc("ac97",1,sizeof *a);if(!a)return NULL;
    a->m=m;a->submit=submit;a->glob=2;a->tick_ns=xr_monotonic_ns();OSInitMutex(&a->lock);
    for(unsigned i=0;i<2;i++)codec_reset(a->codec[i]);
    for(unsigned i=0;i<4;i++)reset_channel(&a->c[i]);
    xr_memory_bind_device(m,XR_MMIO_AC97,(XrMmioDevice){a,rd,wr});return a;
}
bool xr_ac97_irq_pending(XrMemory *m){
    if(!m||m->ac97.read!=rd)return false;
    XrAc97 *a=m->ac97.ctx;OSLockMutex(&a->lock);bool pending=(status(a)&~0x300u)!=0;OSUnlockMutex(&a->lock);return pending;
}
void xr_ac97_destroy(XrAc97 *a){if(a){xr_memory_bind_device(a->m,XR_MMIO_AC97,(XrMmioDevice){0});free(a);}}
