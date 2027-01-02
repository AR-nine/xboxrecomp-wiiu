/* MCPX front-end register subset, based on upstream apu_core.c and apu_regs.h.
 * PCM and static Xbox ADPCM voices. No GP DSP execution. */
#include "xr_boot.h"
#include "xr_apu_mmio.h"
#include "xr_apu_port.h"
#include "xr_ram_scalar.h"
#include "xr_telemetry.h"
#include "apu_regs.h"
#ifdef XR_PORT_NATIVE_SFX
#include <coreinit/core.h>
#endif
#include <stdlib.h>
#include <math.h>
#include <string.h>
typedef struct {
    unsigned bank,seg,high;
    uint64_t cursor,drained;
    uint32_t owner;
    uint16_t fade_in,phase;
    uint8_t held; /* unplayed entries in a private, already retired DMA tail */
    bool primed;
} PcmStream;
enum { SSL_OUTPUT_HZ=48000, SSL_RAMP=96, SSL_PREFILL_NS=250000000 };
enum { SSL_TAIL_COUNT=16, SSL_TAIL_FRAMES=2048 };
typedef struct {
    uint8_t pcm[SSL_TAIL_COUNT][SSL_TAIL_FRAMES*4];
} SslTail;
typedef struct {
    SslTail *tail;
    /* A prefill wait spans skipped periods and rejected AX submissions.
     * It cannot live in the transaction copy of PcmStream. */
    uint64_t prefill_until_ns;
    uint32_t prefill_owner;
    uint32_t step,remainder;
    XrSslPlayback total;
} SslRate;
enum { MIX_PERIODS=64, VOICE_WORDS=(MCPX_HW_MAX_VOICES+31)/32 };
typedef XrSfxPeriod PeriodMix;
typedef struct {
    uint64_t since, next; /* VP frames, 1500 Hz */
    unsigned traps;
    bool warned;
} IdleStop;
typedef struct {
    XrSslGeneration source;
    uint32_t generation, outstanding, retries;
    uint64_t due;
} SslRefill;
/* Separate from empty-bank retries. Time only failed attempts at the
 * current position, never time during which AX refused a valid mix. */
typedef struct {
    uint64_t due;
    unsigned reports;
    bool stationary;
} SslWatch;
struct XrApuMmio {
    SslWatch watch[MCPX_HW_MAX_VOICES];
    SslRefill refill[MCPX_HW_MAX_VOICES];
    uint32_t idle_mask[VOICE_WORDS];
    IdleStop stops[MCPX_HW_MAX_VOICES];
    PeriodMix mix[MIX_PERIODS];
#ifdef XR_PORT_NATIVE_SFX
    bool native_sfx;
    uint32_t sfx_pcm_runs,sfx_ima_runs;
#endif
    uint32_t idle_deferred, idle_reads;
    bool idle_stream;
    SslRate pcm_rate[MCPX_HW_MAX_VOICES];
    /* Never cache guest DMA mappings or pointers across ticks. */
    uint32_t live_mask[VOICE_WORDS],release_mask[VOICE_WORDS];
    uint16_t gain[4096];
    /* Shared scratch under the APU lock. The block tag is local to each
     * voice service, so a remap or a guest write cannot leave stale PCM. */
    int16_t adpcm[2*XR_ADPCM_FRAMES];
    struct {int16_t pitch;uint32_t step;} rate[MCPX_HW_MAX_VOICES];
    uint16_t pending[MCPX_HW_MAX_VOICES];
    unsigned pending_count;
    XrMemory *m;OSMutex lock;uint64_t clock_start,clock_last;XrApuClock clock;uint32_t gp_stage[4096],gp_bad_cmd,gp_bad_sge;uint32_t reg[0x80000/4];unsigned trace;uint32_t vp_seen[0x1000/4/32];bool idle_dirty;uint64_t release_frame[MCPX_HW_MAX_VOICES],sample_frame[MCPX_HW_MAX_VOICES];uint32_t sample_fraction[MCPX_HW_MAX_VOICES];struct {uint32_t address,count;} polls[128];uint32_t hrtf[HRTF_ENTRY_COUNT][16],ssl[MCPX_HW_MAX_VOICES][2];bool voice_lock[MCPX_HW_MAX_VOICES];PcmStream streams[MCPX_HW_MAX_VOICES];XrApuStreamSubmit submit;uint64_t stream_period;unsigned stream_trace;};
/* Calculate scheduled periods from a fixed time origin; no drift,
 * no dependency on the UI thread's presentation frequency. */
static void clock_locked(XrApuMmio *a){
    uint64_t now=xr_monotonic_ns();
    if(now<a->clock_last)now=a->clock_last;
    a->clock_last=now;
    uint64_t elapsed=now-a->clock_start;
    a->clock.vp_frames=(elapsed/1000000000u)*1500u+(elapsed%1000000000u)*1500u/1000000000u;
    a->clock.gp_periods=a->clock.vp_frames;
    a->clock.ep_periods=a->clock.vp_frames/8;
    a->clock.gp_reset=a->reg[(0x30000+NV_PAPU_GPRST)/4];
    a->clock.ep_reset=a->reg[(0x50000+NV_PAPU_EPRST)/4];
}
/* GP scratch is a scatter/gather address space: each 8-byte SGE
 * supplies a physical page. Do not accept arbitrary guest pointers. */
static bool gp_address(XrApuMmio *a,uint32_t off,uint32_t *phys){
    uint32_t sge=a->reg[NV_PAPU_GPSADDR/4],index=off>>12;
    uint64_t entry=(uint64_t)sge+8ull*index,page;
    if(!sge||(sge&7)||(off&3)||index>a->reg[NV_PAPU_GPSMAXSGE/4]||
       entry>XR_RAM_BYTES-8||!xr_guest_load(a->m,(uint32_t)entry,4,&page)||
       !page||(page&4095)||page>XR_RAM_BYTES-4096)return false;
    *phys=(uint32_t)page+(off&4095);return true;
}
static bool gp_read(XrApuMmio *a,uint32_t off,uint32_t *out){
    uint32_t phys;uint64_t v;
    if(!gp_address(a,off,&phys)||!xr_guest_load(a->m,phys,4,&v))return false;
    *out=(uint32_t)v;return true;
}
/* Upstream GP command protocol: 2 updates state; 3 loads initial state.
 * Copy the 24-bit state words into the GP X window (X:0x80 onward).
 * No DSP56300 instruction execution or effects processing is implied. */
static void gp_service_locked(XrApuMmio *a){
    if((a->clock.gp_reset&3)!=3)return;
    uint32_t cmd,dst,src,count,door;
    if(!gp_read(a,0x810,&cmd)||!cmd)return;
    if(!gp_address(a,0x810,&door)||!gp_read(a,0x800,&dst)||
       !gp_read(a,0x808,&src)||!gp_read(a,0x80c,&count))return;
    if(cmd==3)dst=0;
    bool ok=(cmd==2||cmd==3)&&dst<4096&&count<=4096-dst&&!(src&3)&&
        (uint64_t)src+4ull*count<=UINT64_C(0x100000000);
    for(uint32_t i=0;ok&&i<count;i++)ok=gp_read(a,src+4*i,&a->gp_stage[i]);
    if(!ok){
        if(a->gp_bad_cmd!=cmd||a->gp_bad_sge!=a->reg[NV_PAPU_GPSADDR/4]){
            a->gp_bad_cmd=cmd;a->gp_bad_sge=a->reg[NV_PAPU_GPSADDR/4];
            xr_telemetry_note("telemetry=apu_gp_rejected cmd=%08x dst=%08x src=%08x count=%u",cmd,dst,src,count);
        }
        return;
    }
    /* The producer waits for the doorbell to become zero before reuse. */
    for(uint32_t i=0;i<count;i++)a->reg[0x30000/4+0x80+dst+i]=a->gp_stage[i]&0xffffff;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if(xr_guest_store(a->m,door,4,0)){
        a->clock.gp_commands++;
        if(a->clock.gp_commands<=20)xr_telemetry_note("telemetry=apu_gp_ack cmd=%u door=%08x dst=%u src=%08x words=%u execution=state_load",cmd,door,dst,src,count);
    }
}
static unsigned stream_locked(XrApuMmio *a,const PeriodMix *slot);
static void refill_locked(XrApuMmio *a,unsigned h);
/* The bank can change on packet completion. Include both banks in this
 * per-tick list so the next segment is eligible during the same tick. */
static void pending_streams(XrApuMmio *a){
    a->pending_count=0;
    for(unsigned w=0;w<VOICE_WORDS;w++)for(uint32_t mask=a->live_mask[w];mask;mask&=mask-1){
        unsigned h=w*32+__builtin_ctz(mask);
        if(a->streams[h].held||xr_ssl_ready(a->ssl[h][0]&255,a->ssl[h][1]&255))
            a->pending[a->pending_count++]=(uint16_t)h;
        else if(a->refill[h].due && a->clock.vp_frames>=a->refill[h].due)
            refill_locked(a,h);
    }
}
static void voice_service_locked(XrApuMmio *a);
void xr_apu_tick(XrApuMmio *a){if(a){OSLockMutex(&a->lock);clock_locked(a);gp_service_locked(a);
#ifdef XR_PORT_NATIVE_SFX
    /* Synchronous catch-up before guest register changes retains the
     * original path. Only the pinned worker may enter the native mixer. */
    a->native_sfx=OSGetCoreId()==0;
#endif
    voice_service_locked(a);
#ifdef XR_PORT_NATIVE_SFX
    a->native_sfx=false;
#endif
    uint64_t now=a->clock.vp_frames;
    if(!a->submit)a->stream_period=now;
    if(now-a->stream_period>MIX_PERIODS)a->stream_period=now-MIX_PERIODS;
    if(a->stream_period<now)pending_streams(a);
    while(a->stream_period<now){
        uint64_t t=a->stream_period+1;
        PeriodMix *slot=&a->mix[t%MIX_PERIODS];
        bool buffered=slot->period==t;
        if(buffered||a->pending_count){
            unsigned n=stream_locked(a,buffered?slot:NULL);
            if(n==UINT32_MAX)break; /* sink full, retry without consuming SSL */
        }
        a->stream_period=t;
    }
    OSUnlockMutex(&a->lock);}}
bool xr_apu_clock(XrApuMmio *a,XrApuClock *out){
    if(!a||!out)return false;
    OSLockMutex(&a->lock);clock_locked(a);*out=a->clock;OSUnlockMutex(&a->lock);return true;
}
static bool valid(uint32_t off,unsigned n){return (n==1||n==2||n==4)&&!(off&(n-1))&&off<0x80000&&n<=0x80000-off;}
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *v){
    XrApuMmio *a=ctx;if(!v||!valid(off,n))return false;
    OSLockMutex(&a->lock);uint32_t base=off&~3u,w=a->reg[base/4];
    if(base==NV_PAPU_XGSCNT){clock_locked(a);w=(uint32_t)(a->clock_last/100);}
    /* FIFO space, not an elapsed-frame register. Commands execute synchronously. */
    if(base==0x20000+NV1BA0_PIO_FREE){clock_locked(a);w=0x80;}
    if(a->idle_stream && (base==NV_PAPU_FEDECMETH||base==NV_PAPU_FEDECPARAM))
        a->idle_reads|=base==NV_PAPU_FEDECMETH?1u:2u;
    *v=(w>>(8*(off&3)))&(UINT32_MAX>>(32-8*n));
    /* Diagnostic-only, logarithmic volume even for a tight DSP poll. */
    unsigned slot=((off>>2)^(off>>9))&127;
    if(a->polls[slot].address!=off){a->polls[slot].address=off;a->polls[slot].count=0;}
    uint32_t reads=++a->polls[slot].count;
    if(reads==256||reads==4096||reads==65536||reads==1048576)
        xr_telemetry_note("telemetry=apu_poll off=%05x size=%u data=%08x reads=%u",off,n,(uint32_t)*v,reads);
    OSUnlockMutex(&a->lock);return true;
}
static bool dma_word(XrApuMmio *a,uint64_t dest,uint32_t word){
    return dest<=XR_RAM_BYTES-4&&!(dest&3)&&xr_guest_store(a->m,(uint32_t)dest,4,word);
}
static bool voice_word(XrApuMmio *a,unsigned off,uint32_t mask,uint32_t value){
    uint32_t voice=a->reg[NV_PAPU_FECV/4],base=a->reg[NV_PAPU_VPVADDR/4];
    uint64_t address=(uint64_t)base+voice*UINT64_C(128)+off,old;
    if(!base||voice>=MCPX_HW_MAX_VOICES||address>XR_RAM_BYTES-4||!xr_guest_load(a->m,(uint32_t)address,4,&old))return false;
    return dma_word(a,address,((uint32_t)old&~mask)|(value&mask));
}
/* VP command state: guest-owned voice descriptors are the source of truth.
 * This ports list insertion and envelope initialization, not sample mixing. */
static bool voice_addr(XrApuMmio *a,unsigned h,uint32_t *out){
    uint32_t base=a->reg[NV_PAPU_VPVADDR/4];
    uint64_t va=(uint64_t)base+128ull*h;
    if(!base||h>=MCPX_HW_MAX_VOICES||va>XR_RAM_BYTES-128||!xr_ram_span(a->m,(uint32_t)va,128))return false;
    *out=(uint32_t)va;return true;
}
static uint32_t vg(XrApuMmio *a,uint32_t va,unsigned off){uint64_t v=0;xr_guest_load(a->m,va+off,4,&v);return (uint32_t)v;}
static void vs(XrApuMmio *a,uint32_t va,unsigned off,uint32_t mask,uint32_t v){xr_guest_store(a->m,va+off,4,(vg(a,va,off)&~mask)|(v&mask));}
/* Only ordinary persistent mono/stereo S16 SSL streams are supported here.
 * Packet completion belongs to the hardware notifier, not an invented
 * XMEDIAPACKET address. Output is mixed at unity gain (no GP effects).
 * Commit cursor and notifier only after AX accepts the PCM slice. */
static void apu_irq_update(XrApuMmio *a){uint32_t *r=a->reg;uint32_t en=r[NV_PAPU_IEN/4];
    if((en&1)&&(r[NV_PAPU_ISTS/4]&en&~1u))r[NV_PAPU_ISTS/4]|=1;else r[NV_PAPU_ISTS/4]&=~1u;
}
static void forget_refill(SslRefill *r){
    *r=(SslRefill){.source=r->source};
}
bool xr_apu_watch_ssl(XrApuMmio *a,unsigned h,XrSslGeneration source){
    return xr_apu_watch_ssl_pcm(a,h,source,0);
}
bool xr_apu_watch_ssl_pcm(XrApuMmio *a,unsigned h,XrSslGeneration source,unsigned hz){
    if(hz>SSL_OUTPUT_HZ||(hz&&!source))return false;
    uint64_t q=(uint64_t)hz<<16;
    if(!a||h>=MCPX_HW_MAX_VOICES)return false;
    OSLockMutex(&a->lock);
    if(a->streams[h].held){OSUnlockMutex(&a->lock);return false;}
    SslTail *tail=a->pcm_rate[h].tail;
    /* Optional. Allocation failure keeps the fixed-rate direct path. */
    if(hz&&!tail)tail=xr_boot_calloc("ssl_tail",1,sizeof *tail);
    a->refill[h]=(SslRefill){.source=source};
    a->pcm_rate[h]=(SslRate){.tail=tail,.step=q/SSL_OUTPUT_HZ,.remainder=q%SSL_OUTPUT_HZ};
    a->streams[h].owner=a->streams[h].phase=a->streams[h].fade_in=0;
    a->streams[h].primed=false;
    OSUnlockMutex(&a->lock);
    return true;
}
bool xr_apu_ssl_playback(XrApuMmio *a,unsigned h,XrSslPlayback *out){
    if(!a||!out||h>=MCPX_HW_MAX_VOICES)return false;
    OSLockMutex(&a->lock);
    *out=a->pcm_rate[h].total;
    OSUnlockMutex(&a->lock);
    return true;
}
/* VOICE_OFF changes the guest descriptor and signals the same notifier as
 * the upstream front end. Idle traps are delivered one at a time. */
static bool voice_off(XrApuMmio *a,unsigned h){
    uint32_t va;if(!voice_addr(a,h,&va))return false;
    uint32_t fmt=vg(a,va,NV_PAVS_VOICE_CFG_FMT),state=vg(a,va,NV_PAVS_VOICE_PAR_STATE);
    unsigned bank=(fmt&NV_PAVS_VOICE_CFG_FMT_DATA_TYPE)?a->streams[h].bank:0;
    /* A private tail's DMA completion is already visible. VOICE_OFF
     * belongs to the next guest bank, even if the retired slot was reused. */
    if(a->streams[h].held)bank^=1;
    uint32_t base=a->reg[NV_PAPU_FENADDR/4];
    uint64_t notify=(uint64_t)base+16ull*(MCPX_HW_NOTIFIER_BASE_OFFSET+h*MCPX_HW_NOTIFIER_COUNT+bank)+14;
    if(base&&(notify>XR_RAM_BYTES-2||!xr_ram_span(a->m,(uint32_t)notify,2)))return false;
    if(!xr_guest_store(a->m,va+NV_PAVS_VOICE_PAR_STATE,4,state&~NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE))return false;
    a->live_mask[h/32]&=~(1u<<(h%32));
    a->release_mask[h/32]&=~(1u<<(h%32));
    forget_refill(&a->refill[h]);
    a->streams[h].held=0;
    a->pcm_rate[h].prefill_owner=0;
    a->stops[h]=(IdleStop){.since=a->clock.vp_frames};
    a->idle_mask[h/32]|=1u<<(h%32);
    a->idle_dirty=true;
    if(fmt&NV_PAVS_VOICE_CFG_FMT_DATA_TYPE)
        xr_telemetry_note("telemetry=ssl_stop voice=%04x fmt=%08x bank=%u a=%u b=%u packets=%u",
            h,fmt,bank,a->ssl[h][0]&255,a->ssl[h][1]&255,a->clock.ssl_packets);
    if(base){
        if(!xr_guest_store(a->m,(uint32_t)notify,2,0x0101))return false;
        a->reg[NV_PAPU_ISTS/4]|=NV_PAPU_ISTS_FEVINTSTS|NV_PAPU_ISTS_FENINTSTS;
        apu_irq_update(a);
    }
    return true;
}
static bool voice_release(XrApuMmio *a,unsigned h){
    uint32_t va;if(!voice_addr(a,h,&va))return false;
    uint32_t ea=(vg(a,va,NV_PAVS_VOICE_TAR_LFO_ENV)&NV_PAVS_VOICE_TAR_LFO_ENV_EA_RELEASERATE)*16;
    uint32_t ef=(vg(a,va,NV_PAVS_VOICE_CFG_MISC)&NV_PAVS_VOICE_CFG_MISC_EF_RELEASERATE)*16;
    vs(a,va,NV_PAVS_VOICE_CUR_ECNT,UINT32_MAX,ea|(ef<<16));
    vs(a,va,NV_PAVS_VOICE_PAR_STATE,NV_PAVS_VOICE_PAR_STATE_EACUR|NV_PAVS_VOICE_PAR_STATE_EFCUR,0x66000000u);
    clock_locked(a);a->release_frame[h]=a->clock.vp_frames;
    a->release_mask[h/32]|=1u<<(h%32);return true;
}
/* VP buffer addresses index the input scatter/gather list. Cache a
 * translation only within a single locked voice update. */
typedef struct {
    XrMemory *memory;
    const uint8_t *page;
    uint32_t table,index;
} PcmReader;
static inline const uint8_t *pcm_pointer(PcmReader *r,uint32_t off){
    uint32_t index=off>>12;
    if(index!=r->index){
        uint64_t entry=(uint64_t)r->table+8ull*index,pa;
        if(off>=XR_RAM_BYTES||entry>XR_RAM_BYTES-8||
           !xr_guest_load(r->memory,(uint32_t)entry,4,&pa)||
           !pa||(pa&4095)||pa>XR_RAM_BYTES-4096)return NULL;
        r->page=xr_ram_span(r->memory,(uint32_t)pa,4096);
        if(!r->page)return NULL;
        r->index=index;
    }
    return r->page+(off&4095);
}
#ifdef XR_PORT_NATIVE_SFX
static const uint8_t *sfx_page(void *ctx,uint32_t page_offset){
    return pcm_pointer(ctx,page_offset);
}
#endif
__attribute__((weak)) bool xr_port_decode_adpcm(const uint8_t *block,size_t bytes,
                                                unsigned ch,int16_t *out,size_t capacity){
    return xr_apu_decode_adpcm(block,bytes,ch,out,capacity);
}

/* The header or the last group of nibbles can cross an SGE boundary.
 * Resolve both pages before decoding anything into the current mix. */
static bool read_adpcm(PcmReader *r,uint32_t off,unsigned ch,int16_t *out){
    const uint8_t *p=pcm_pointer(r,off);
    if(!p)return false;
    uint8_t split[72];
    unsigned n=36*ch,available=4096-(off&4095);
    if(available<n){
        const uint8_t *q=pcm_pointer(r,off+available);
        if(!q)return false;
        memcpy(split,p,available);
        memcpy(split+available,q,n-available);
        p=split;
    }
    return xr_port_decode_adpcm(p,n,ch,out,2*XR_ADPCM_FRAMES);
}
static inline bool read_pcm(PcmReader *r,uint32_t off,unsigned sample,int *out){
    /* Take the most significant 16 bits of right-aligned guest PCM. */
    if(sample)off+=sample-1;
    const uint8_t *p=pcm_pointer(r,off);
    if(!p)return false;
    if(!sample){*out=((int)p[0]-128)*256;return true;}
    unsigned lo=*p;
    if((off&4095)==4095){
        p=pcm_pointer(r,off+1);
        if(!p)return false;
    }else p++;
    *out=(int16_t)(lo|((unsigned)*p<<8));
    return true;
}
static unsigned gain_q15(XrApuMmio *a,unsigned vol){
    if(vol==4095)return 0;
    if(!vol)return 32768;
    if(!a->gain[vol])a->gain[vol]=(uint16_t)(32768.f*powf(10.f,-(float)vol/1280.f)+.5f);
    return a->gain[vol];
}
/* Q21 per output frame equals Q16 per 32-frame VP period. */
static uint32_t pitch_step(XrApuMmio *a,unsigned h,int16_t pitch){
    if(!pitch)return 1u<<21;
    if(a->rate[h].pitch!=pitch){
        a->rate[h].pitch=pitch;
        a->rate[h].step=(uint32_t)(exp2f(pitch/4096.f)*2097152.f);
    }
    return a->rate[h].step;
}
/* voice_addr just validated the full 128-byte DMA span. */
static inline uint32_t voice_field(const uint8_t *base,unsigned off){
    uint32_t value;
    memcpy(&value,base+off,4);
    return __builtin_bswap32(value);
}

static inline int32_t *period_pcm(PeriodMix *slot,uint64_t t){
    if(slot->period!=t){
        memset(slot->pcm,0,sizeof slot->pcm);
        slot->period=t;
    }
    return slot->pcm;
}

/* This run fits a single input page and ends before the loop or EBO.
 * The source is packed and aligned. Integer Q21 phase preserves the
 * VP's exact nearest-sample selection at non-integer pitch. */
static inline void mix_packed(int32_t *dst,const uint8_t *src,unsigned n,
                              uint32_t phase,uint32_t step,int gl,int gr,
                              unsigned bytes,unsigned sample,unsigned ch){
    if(!(gl|gr))return;
    unsigned shift=(sample-1)*8;
    /* Most SFX are mono S16 or S24 in a 32-bit slot. Share one signed
     * Q15 product when panning is centered. Keep truncation toward zero. */
    if(ch==1&&gl==gr){
        for(unsigned i=0;i<n;i++,phase+=step){
            int value=(int16_t)(xr_ram_scalar_read(src+(phase>>21)*bytes,bytes)>>shift);
            int scaled=value*gl/32768;
            dst[2*i]+=scaled;
            dst[2*i+1]+=scaled;
        }
        return;
    }
    for(unsigned i=0;i<n;i++,phase+=step){
        const uint8_t *p=src+(phase>>21)*bytes*ch;
        int left=(int16_t)(xr_ram_scalar_read(p,bytes)>>shift);
        int right=ch==1?left:(int16_t)(xr_ram_scalar_read(p+bytes,bytes)>>shift);
        dst[2*i]+=left*gl/32768;
        dst[2*i+1]+=right*gr/32768;
    }
}

/* BA is a byte offset. CBO, LBO and inclusive EBO are source frames.
 * Schedule by VP period, including intervals split by a lock or pause.
 * Advance the same fractional phase as the timing path, even on a seek
 * past the bounded mix history. The stereo subset uses the first two
 * voice attenuations and omits DSP sends and hardware HRTF processing. */
static void mix_buffer_locked(XrApuMmio *a,uint32_t va,uint32_t fmt,
                              uint32_t cbo,uint32_t lbo,uint32_t ebo,
                              uint64_t dt,uint64_t fixed,uint32_t step){
    unsigned cs=fmt>>30,sample=(fmt>>28)&3,ch=(fmt&NV_PAVS_VOICE_CFG_FMT_STEREO)?2:1;
    unsigned spb=1+((fmt>>16)&31);
    bool loop=(fmt&NV_PAVS_VOICE_CFG_FMT_LOOP)!=0;
    uint32_t table=a->reg[NV_PAPU_VPSGEADDR/4];
    if(!table||(table&7)||ch>spb||(loop&&lbo>ebo))return;
    uint64_t now=a->clock.vp_frames;
    if(now<=a->stream_period)return;
    if(dt>now-a->stream_period)dt=now-a->stream_period;
    if(dt>MIX_PERIODS)dt=MIX_PERIODS;
    uint64_t base=fixed-dt*step;
    uint64_t start=cbo+(base>>16);
    uint32_t end=ebo+1;
    if(start>=end){
        if(!loop)return;
        start=lbo+(start-end)%(end-lbo);
    }
    uint32_t pos=(uint32_t)start,phase=((uint32_t)base&65535)<<5;
    uint32_t ba=voice_field(a->m->ram+va,NV_PAVS_VOICE_CUR_PSL_START)&0xffffffu;
    unsigned bytes=cs==3?4:cs+1;
    uint32_t vol=voice_field(a->m->ram+va,NV_PAVS_VOICE_TAR_VOLA);
    int gl=(int)gain_q15(a,(vol>>4)&4095),gr=(int)gain_q15(a,vol>>20);
    PcmReader reader={.memory=a->m,.table=table,.index=UINT32_MAX};
#ifdef XR_PORT_NATIVE_SFX
    /* CBO, status and completion remain guest-visible. PCM never goes
     * through both the generic mixer and the port's AX bus. */
    if(a->native_sfx&&spb==ch&&(cs==1||cs==2)){
        XrSfxRun r={.map=sfx_page,.context=&reader,.base=ba,.position=pos,
            .loop_start=lbo,.end=end,.phase_q21=phase,.step_q21=step,
            .left_q15=(unsigned)gl,.right_q15=(unsigned)gr,.channels=ch,
            .loop=loop,.format=cs==2?XR_APU_XBOX_ADPCM:XR_APU_PCM16};
        if(xr_port_mix_sfx(&r,a->mix,MIX_PERIODS,now-dt+1,(unsigned)dt)){
            if(cs==2)++a->sfx_ima_runs;
            else ++a->sfx_pcm_runs;
            return;
        }
    }
#endif
    /* Keep phase + 32 * step within 32 bits on the hot path. Padded
     * frames, byte PCM, odd bases and extreme pitches stay on the
     * checked reader, as do stereo pairs straddling a page boundary. */
    uint32_t block=UINT32_MAX;
    bool packed=cs!=2&&sample&&spb==ch&&!(ba&(bytes-1))&&step<=(UINT32_MAX-0x1fffffu)/32;
    unsigned frame_shift=(bytes==4?2u:1u)+(ch-1);
    for(uint64_t t=now-dt+1;t<=now;t++){
        PeriodMix *slot=&a->mix[t%MIX_PERIODS];
        for(unsigned i=0;i<32;){
            if(pos>=end){
                if(!loop)return;
                pos=lbo+(pos==end?0:(pos-end)%(end-lbo));
            }
            uint32_t address=ba+pos*spb*bytes;
            if(packed){
                unsigned span=(4096-(address&4095))>>frame_shift;
                if(end-pos<span)span=end-pos;
                if(span){
                    const uint8_t *src=pcm_pointer(&reader,address);
                    if(!src)return;
                    unsigned n=32-i;
                    if(((phase+(n-1)*step)>>21)>=span)
                        n=1+(((span-1)<<21)+0x1fffffu-phase)/step;
                    int32_t *dst=period_pcm(slot,t)+i*2;
                    if(bytes==2){
                        if(ch==1)mix_packed(dst,src,n,phase,step,gl,gr,2,1,1);
                        else mix_packed(dst,src,n,phase,step,gl,gr,2,1,2);
                    }else{
                        if(ch==1)mix_packed(dst,src,n,phase,step,gl,gr,4,sample,1);
                        else mix_packed(dst,src,n,phase,step,gl,gr,4,sample,2);
                    }
                    phase+=n*step;
                    pos+=phase>>21;
                    phase&=0x1fffffu;
                    i+=n;
                    continue;
                }
            }
            int left,right;
            if(cs==2){
                uint32_t index=pos/XR_ADPCM_FRAMES;
                if(index!=block){
                    if(!read_adpcm(&reader,ba+index*36u*spb,ch,a->adpcm))return;
                    block=index;
                }
                unsigned k=(pos%XR_ADPCM_FRAMES)*ch;
                left=a->adpcm[k];
                right=a->adpcm[k+ch-1];
            }else{
                if(!read_pcm(&reader,address,sample,&left))return;
                right=left;
                if(ch==2&&!read_pcm(&reader,address+bytes,sample,&right))return;
            }
            int32_t *dst=period_pcm(slot,t);
            dst[2*i]+=left*gl/32768;
            dst[2*i+1]+=right*gr/32768;
            i++;
            phase+=step;
            pos+=phase>>21;
            phase&=0x1fffffu;
        }
    }
}

/* Static buffer playback clock. CBO/EBO/LBO are sample indices, even for
 * ADPCM (64 source frames per compressed block). SSL streams retain their
 * separate sink-backed cursor; multipass voices have no linear buffer. */
static bool timed_format(uint32_t fmt){
    unsigned sample=(fmt>>28)&3,container=fmt>>30;
    return !(fmt&(NV_PAVS_VOICE_CFG_FMT_DATA_TYPE|NV_PAVS_VOICE_CFG_FMT_MULTIPASS))&&
           ((container==0&&sample==0)||(container==1&&sample==1)||
            (container==2&&sample==1)||(container==3&&sample>=2));
}
static void buffer_voice_clock_locked(XrApuMmio *a,unsigned h){
    if(h>=MCPX_HW_MAX_VOICES)return;
        if(!(a->live_mask[h/32]&(1u<<(h%32))))return;
        uint64_t dt=a->clock.vp_frames-a->sample_frame[h];
        a->sample_frame[h]=a->clock.vp_frames;
        uint32_t va;if(!dt||a->voice_lock[h]||!voice_addr(a,h,&va))return;
        uint32_t state=voice_field(a->m->ram+va,NV_PAVS_VOICE_PAR_STATE),fmt=voice_field(a->m->ram+va,NV_PAVS_VOICE_CFG_FMT);
        if(!(state&NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)||state&NV_PAVS_VOICE_PAR_STATE_PAUSED||!timed_format(fmt))return;
        uint32_t cbo=voice_field(a->m->ram+va,NV_PAVS_VOICE_PAR_OFFSET)&0xffffffu;
        uint32_t ebo=voice_field(a->m->ram+va,NV_PAVS_VOICE_PAR_NEXT)&0xffffffu;
        uint32_t lbo=voice_field(a->m->ram+va,NV_PAVS_VOICE_CUR_PSH_SAMPLE)&0xffffffu;
        if(cbo>ebo)return;
        int16_t pitch=(int16_t)(voice_field(a->m->ram+va,NV_PAVS_VOICE_TAR_PITCH_LINK)>>16);
        /* 32 samples per VP period, pitch is signed log2(rate) / 4096.
         * Keep fractional samples across ticks, including low pitch. */
        uint64_t step=pitch_step(a,h,pitch);
        /* Saturation is unnecessary for normal uptime; bound elapsed time
         * before multiplication to prevent an integer rollover. */
        if(step&&dt>(UINT64_MAX-a->sample_fraction[h])/step)dt=(UINT64_MAX-a->sample_fraction[h])/step;
        uint64_t fixed=dt*step+a->sample_fraction[h];
        if(a->submit)mix_buffer_locked(a,va,fmt,cbo,lbo,ebo,dt,fixed,(uint32_t)step);
        uint64_t advance=fixed>>16; a->sample_fraction[h]=(uint32_t)fixed&0xffff;
        if(!advance)return;
        uint64_t end=(uint64_t)ebo+1, next=(uint64_t)cbo+advance;
        if(next>=end){
            if(fmt&NV_PAVS_VOICE_CFG_FMT_LOOP){
                if(lbo>ebo)return;
                next=lbo+(next-end)%(end-lbo);
            }else{
                vs(a,va,NV_PAVS_VOICE_PAR_OFFSET,0xffffffu,ebo);
                if(voice_off(a,h))xr_telemetry_note("telemetry=apu_buffer_done handle=%04x format=%08x ebo=%u",h,fmt,ebo);
                return;
            }
        }
        vs(a,va,NV_PAVS_VOICE_PAR_OFFSET,0xffffffu,(uint32_t)next);
}
static void buffer_clock_locked(XrApuMmio *a){
    for(unsigned w=0;w<VOICE_WORDS;w++)for(uint32_t mask=a->live_mask[w];mask;mask&=mask-1)
        buffer_voice_clock_locked(a,w*32+__builtin_ctz(mask));
}
/* FE method and argument form one trap record. The driver may acknowledge
 * ISTS before reading the pair, or release FECTL first. Do not reuse the
 * record until both halves of interrupt service are complete. */
static bool fe_busy(const uint32_t *r){
    return (r[NV_PAPU_FECTL/4]&NV_PAPU_FECTL_FEMETHMODE)==NV_PAPU_FECTL_FEMETHMODE_TRAPPED ||
           (r[NV_PAPU_ISTS/4]&NV_PAPU_ISTS_FETINTSTS);
}
/* VOICE_OFF completes the DMA notifier once. SE2FE_IDLE_VOICE instead
 * describes a level on the VP lists. A driver can acknowledge the trap
 * while its voice manager is busy and leave the voice linked. Rescan it
 * after FE release, prioritizing new stops over retries of earlier ones. */
static void idle_service_locked(XrApuMmio *a){
    if(!a->idle_dirty)return;
    uint32_t *r=a->reg,linked[VOICE_WORDS]={0};
    uint64_t now=a->clock.vp_frames;
    bool ready=!fe_busy(r)&&(r[NV_PAPU_FETFORCE1/4]&NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE)&&
        (r[NV_PAPU_FECTL/4]&NV_PAPU_FECTL_FEMETHMODE)==NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING;
    const unsigned tops[]={NV_PAPU_TVL2D,NV_PAPU_TVL3D,NV_PAPU_TVLMP};
    unsigned pick=MCPX_HW_MAX_VOICES;
    uint32_t pick_fmt=0;
    for(unsigned list=0;list<3;list++){
        unsigned h=r[tops[list]/4]&0xffff;
        while(h<MCPX_HW_MAX_VOICES){
            unsigned w=h/32;
            uint32_t bit=1u<<(h%32),va;
            if((linked[w]&bit)||!voice_addr(a,h,&va))break;
            linked[w]|=bit;
            if(a->idle_mask[w]&bit){
                IdleStop *s=&a->stops[h];
                uint32_t state=vg(a,va,NV_PAVS_VOICE_PAR_STATE),fmt=vg(a,va,NV_PAVS_VOICE_CFG_FMT);
                /* A stale descriptor write can put ACTIVE back. VOICE_ON
                 * cancels the stop under this same lock before any rescan. */
                if(!a->voice_lock[h]&&(state&NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE))
                    vs(a,va,NV_PAVS_VOICE_PAR_STATE,NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE,0);
                if(!s->warned&&now-s->since>150){
                    s->warned=true;
                    xr_telemetry_note("telemetry=apu_stop_wait handle=%04x state=%08x active_mask=%08x fmt=%08x locked=%u traps=%u fectl=%08x ists=%08x wait_ms=%u",
                        h,state,NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE,fmt,(unsigned)a->voice_lock[h],
                        s->traps,r[NV_PAPU_FECTL/4],r[NV_PAPU_ISTS/4],(unsigned)((now-s->since)*2/3));
                }
                /* A stopped voice may stay locked until the driver gets
                 * this trap. Never unlock it or change a live descriptor. */
                bool stranded=state==0&&now-s->since>=75&&!(a->live_mask[w]&bit);
                if(ready&&(!a->voice_lock[h]||stranded)&&now>=s->next&&
                   (pick==MCPX_HW_MAX_VOICES||s->next<a->stops[pick].next)){
                    pick=h;
                    pick_fmt=fmt;
                }
            }
            h=vg(a,va,NV_PAVS_VOICE_TAR_PITCH_LINK)&0xffff;
        }
    }
    a->idle_dirty=false;
    for(unsigned w=0;w<VOICE_WORDS;w++){
        /* The driver splices the VP list in guest RAM. Allow a first
         * delivery to survive a transient gap, never trap a detached id. */
        for(uint32_t gone=a->idle_mask[w]&~linked[w];gone;gone&=gone-1){
            unsigned b=__builtin_ctz(gone);
            IdleStop *s=&a->stops[w*32+b];
            if(s->traps||now-s->since>150)a->idle_mask[w]&=~(1u<<b);
        }
        if(a->idle_mask[w])a->idle_dirty=true;
    }
    if(pick==MCPX_HW_MAX_VOICES)return;
    IdleStop *s=&a->stops[pick];
    s->traps++;
    /* Keep the original single trap for persistent streams. Rate limit
     * reassertion for grouped voices awaiting their last subvoice. */
    if(pick_fmt&NV_PAVS_VOICE_CFG_FMT_PERSIST)a->idle_mask[pick/32]&=~(1u<<(pick%32));
    s->next=now+(s->warned?30:6);
    a->idle_stream=(pick_fmt&NV_PAVS_VOICE_CFG_FMT_DATA_TYPE)!=0;
    a->idle_deferred=a->idle_reads=0;
    r[NV_PAPU_FEDECMETH/4]=SE2FE_IDLE_VOICE;r[NV_PAPU_FEDECPARAM/4]=pick;
    r[NV_PAPU_FECTL/4]=(r[NV_PAPU_FECTL/4]&~(NV_PAPU_FECTL_FEMETHMODE|NV_PAPU_FECTL_FETRAPREASON))|NV_PAPU_FECTL_FEMETHMODE_TRAPPED|NV_PAPU_FECTL_FETRAPREASON_REQUESTED;
    r[NV_PAPU_ISTS/4]|=NV_PAPU_ISTS_FETINTSTS;apu_irq_update(a);
    if(s->traps<=2)xr_telemetry_note("telemetry=apu_voice_idle handle=%04x trap=%u",pick,s->traps);
}
static void voice_service_locked(XrApuMmio *a){
    buffer_clock_locked(a);
    for(unsigned w=0;w<VOICE_WORDS;w++)for(uint32_t mask=a->release_mask[w];mask;mask&=mask-1){
        unsigned h=w*32+__builtin_ctz(mask);
        uint32_t va;if(!voice_addr(a,h,&va)){a->release_mask[w]&=~(1u<<(h%32));continue;}
        uint64_t dt=a->clock.vp_frames-a->release_frame[h];if(!dt)continue;
        a->release_frame[h]=a->clock.vp_frames;
        if(a->voice_lock[h]||(vg(a,va,NV_PAVS_VOICE_PAR_STATE)&NV_PAVS_VOICE_PAR_STATE_PAUSED))continue;
        uint32_t count=vg(a,va,NV_PAVS_VOICE_CUR_ECNT),ea=count&0xffff,ef=count>>16;
        ea=dt>=ea?0:ea-(uint32_t)dt;ef=dt>=ef?0:ef-(uint32_t)dt;
        vs(a,va,NV_PAVS_VOICE_CUR_ECNT,UINT32_MAX,ea|(ef<<16));
        if(!ea)voice_off(a,h);else if(!ef)vs(a,va,NV_PAVS_VOICE_PAR_STATE,NV_PAVS_VOICE_PAR_STATE_EFCUR,0x07000000u);
    }
    idle_service_locked(a);
}
static int16_t clip_pcm(int x){return x>32767?32767:x<-32768?-32768:(int16_t)x;}
static bool stream_format(uint32_t fmt){
    unsigned ch=(fmt&NV_PAVS_VOICE_CFG_FMT_STEREO)?2:1;
    return (fmt&NV_PAVS_VOICE_CFG_FMT_DATA_TYPE)&&(fmt&NV_PAVS_VOICE_CFG_FMT_PERSIST)&&
        !(fmt&(NV_PAVS_VOICE_CFG_FMT_LOOP|NV_PAVS_VOICE_CFG_FMT_MULTIPASS))&&
        (fmt>>28)==5&&1+((fmt>>16)&31)==ch;
}
typedef struct {
    unsigned h;
    uint32_t va,notify[2];
    PcmStream next;
    uint32_t consumed;
    uint8_t played;
    uint16_t refill_gap;
    bool resumed,drain,skipped,single_bank;
} StreamAdvance;

static inline int ssl_sample(const uint8_t *p,unsigned k){
    return (int16_t)(p[2*k]|(unsigned)p[2*k+1]<<8);
}
static inline int ssl_interp(const uint8_t *pcm,unsigned frames,unsigned ch,unsigned channel,uint64_t cur){
    unsigned i=(unsigned)(cur>>16),k=i*ch+channel;
    int x=ssl_sample(pcm,k);
    if(!(cur&65535)||i+1>=frames)return x;
    int delta=ssl_sample(pcm,k+ch)-x;
    /* Product magnitude fits 32 unsigned bits. Preserve truncation
     * toward zero even for a falling edge from +32767 to -32768. */
    int diff=(int)(((unsigned)abs(delta)*((unsigned)cur&65535))>>16);
    return delta<0?x-diff:x+diff;
}
/* Common case with no fade or bank transition. Keep the local
 * cursor in 32 bits while every source index is inside this descriptor. */
static inline void ssl_mix_run(int32_t *mix,const uint8_t *pcm,unsigned n,
                               unsigned frames,unsigned ch,uint32_t cur,uint32_t step){
    if(step==65536&&!(cur&65535)){
        pcm+=2*(cur>>16)*ch;
        if(ch==2){
            for(unsigned i=0;i<2*n;i++)mix[i]+=ssl_sample(pcm,i);
        }else{
            for(unsigned i=0;i<n;i++){
                int x=ssl_sample(pcm,i);
                mix[2*i]+=x;mix[2*i+1]+=x;
            }
        }
        return;
    }
    for(unsigned i=0;i<n;i++,cur+=step){
        int left=ssl_interp(pcm,frames,ch,0,cur);
        mix[2*i]+=left;
        mix[2*i+1]+=ch==1?left:ssl_interp(pcm,frames,2,1,cur);
    }
}

/* Carry the sub-Q16 remainder across periods and SG boundaries. For
 * 44.1 kHz this advances exactly 147 source frames per 160 AX frames. */
static inline void ssl_advance(PcmStream *s,unsigned step,unsigned rem){
    unsigned phase=s->phase+rem;
    unsigned carry=phase>=SSL_OUTPUT_HZ;
    s->phase=(uint16_t)(phase-carry*SSL_OUTPUT_HZ);
    s->cursor+=step+carry;
}
/* A driver can write IN_PROGRESS after a short bank has completed.
 * Update the status only if the completion marker is still there. The
 * guest writes RAM outside the APU mutex, so compare the aligned tail
 * atomically and preserve both bytes preceding the notifier pair. */
static bool ssl_restore_done(XrApuMmio *a,uint32_t addr){
    uint8_t *tail=xr_ram_scalar_ptr(a->m,addr-2,4,XR_ACCESS_WRITE);
    if(!tail)return false;
    uint32_t *word=(uint32_t *)tail;
    uint32_t raw=__atomic_load_n(word,__ATOMIC_ACQUIRE);
    uint32_t le=__builtin_bswap32(raw);
    if((le>>16)!=0x8001)return false;
    uint32_t next=__builtin_bswap32((le&0xffffu)|0x01010000u);
    return __atomic_compare_exchange_n(word,&raw,next,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
}
/* Only committed DMA completions arm a retry. SET_SSL clears packet
 * ownership. An empty persistent FIFO head has its own VP notification,
 * distinct from retiring another packet (apu_vp.c, count == 0). */
static void refill_locked(XrApuMmio *a,unsigned h){
    SslRefill *r=&a->refill[h];
    uint32_t va,base=a->reg[NV_PAPU_FENADDR/4];
    if(!base||!voice_addr(a,h,&va)||r->source()!=r->generation){
        forget_refill(r);
        return;
    }
    uint32_t state=vg(a,va,NV_PAVS_VOICE_PAR_STATE),fmt=vg(a,va,NV_PAVS_VOICE_CFG_FMT);
    if(!(state&NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)||!stream_format(fmt)||
       (a->release_mask[h/32]&(1u<<(h%32)))){
        forget_refill(r);
        return;
    }
    if(a->voice_lock[h]||(state&NV_PAVS_VOICE_PAR_STATE_PAUSED))return;
    uint32_t bits=NV_PAPU_ISTS_FEVINTSTS|NV_PAPU_ISTS_FENINTSTS;
    uint32_t repaired=0,status[2],notify[2];
    for(unsigned b=0;b<2;b++){
        uint64_t addr=(uint64_t)base+16ull*(MCPX_HW_NOTIFIER_BASE_OFFSET+h*MCPX_HW_NOTIFIER_COUNT+b)+14;
        uint64_t word;
        if(addr>XR_RAM_BYTES-2||!xr_guest_load(a->m,(uint32_t)addr,2,&word))return;
        notify[b]=(uint32_t)addr;
        status[b]=(uint32_t)word;
    }
    /* Only repair a busy queue head if BOTH counts are zero. Some drivers
     * stop scanning at the first busy byte, hiding the completed peer.
     * Limit the empty-head signal to this exact same-source pair. A new
     * 8000, an unrelated retired slot or two retired banks stay untouched. */
    unsigned head=a->streams[h].bank,peer=head^1u;
    bool empty_head=!xr_ssl_ready(a->ssl[h][0]&255,a->ssl[h][1]&255)&&
                    r->outstanding==(1u<<peer)&&status[peer]==0x0101&&status[head]==0x8001;
    uint32_t eligible=r->outstanding|(empty_head?1u<<head:0u);
    for(unsigned b=0;b<2;b++){
        if((eligible&(1u<<b))&&status[b]==0x8001&&ssl_restore_done(a,notify[b]))
            repaired|=1u<<b;
    }
    /* First retry after 100 ms, then back off to 500 ms and 2 seconds. */
    r->due=a->clock.vp_frames+(r->retries?3000:750);
    if((a->reg[NV_PAPU_ISTS/4]&bits)==bits&&!repaired)return;
    a->reg[NV_PAPU_ISTS/4]|=bits;
    apu_irq_update(a);
    r->retries++;
    if(repaired||(r->retries&(r->retries-1))==0)
        xr_telemetry_note("telemetry=ssl_refill_irq voice=%04x generation=%u attempt=%u bank=%u outstanding=%u status_a=%04x status_b=%04x repaired=%u empty_head=%u",
                          h,r->generation,r->retries,a->streams[h].bank,r->outstanding,status[0],status[1],repaired,(unsigned)empty_head);
}
enum { SSL_STALL_PERIODS=150 }; /* 100 ms at 1500 VP periods/s */
static void ssl_report(XrApuMmio *a,unsigned h,const PcmStream *s,const char *reason,
                       uint64_t entry,uint32_t address,uint32_t desc,int pitch){
    unsigned n=++a->watch[h].reports;
    if(n>8 && (n&(n-1)))return;
    xr_telemetry_note("telemetry=ssl_segment voice=%04x reason=%s bank=%u seg=%u cursor=%u a=%u b=%u entry=%llx addr=%08x desc=%08x frames=%u pitch=%d count=%u",
        h,reason,s->bank,s->seg,(unsigned)(s->cursor>>16),a->ssl[h][0]&255,a->ssl[h][1]&255,
        (unsigned long long)entry,address,desc,desc&65535,pitch,n);
}
/* A descriptor may be unplayable even though SET_SSL has advertised
 * segments. Separate validation from interpolation and packet retirement.
 * Never keep a guest pointer across a period or an AX retry. */
typedef struct {
    const uint8_t *pcm;
    unsigned frames;
    uint32_t notify;
} SslSegment;
typedef enum { SSL_WAIT, SSL_SKIP, SSL_PLAY } SslDecision;

static __attribute__((noinline)) SslDecision ssl_segment(XrApuMmio *a,unsigned h,
        const PcmStream *s,unsigned ch,int pitch,uint32_t step,bool stalled,SslSegment *out){
    unsigned bank=s->bank;
    uint32_t cfg=a->ssl[h][bank],n=cfg&255;
    SslWatch *watch=&a->watch[h];
    uint32_t table=a->reg[NV_PAPU_VPSSLADDR/4];
    uint64_t ent=(uint64_t)table+8ull*((cfg>>8)+s->seg);
    uint64_t pa=0,len=0;
    bool readable=s->seg<n&&table&&ent<=XR_RAM_BYTES-8&&
        xr_guest_load(a->m,(uint32_t)ent,4,&pa)&&xr_guest_load(a->m,(uint32_t)ent+4,4,&len);
    unsigned frames=(unsigned)len&65535;
    uint64_t end=(uint64_t)frames<<16;
    uint32_t notify=0;
    if(s->seg+1>=n){
        uint32_t base=a->reg[NV_PAPU_FENADDR/4];
        uint64_t addr=(uint64_t)base+16ull*(MCPX_HW_NOTIFIER_BASE_OFFSET+h*MCPX_HW_NOTIFIER_COUNT+bank)+14;
        if(!base||addr>XR_RAM_BYTES-2||!xr_ram_span(a->m,(uint32_t)addr,2)){
            /* Never release ownership without a safe notifier. */
            if(stalled){
                ssl_report(a,h,s,"wait_notifier",ent,pa,len,pitch);
                watch->due=a->clock.vp_frames+SSL_STALL_PERIODS;
            }
            return SSL_WAIT;
        }
        notify=(uint32_t)addr;
    }
    const uint8_t *pcm=NULL;
    const char *bad=NULL;
    if(!readable)bad="descriptor";
    else if(!pa||pa>=XR_RAM_BYTES||2ull*ch*frames>XR_RAM_BYTES-pa)bad="address";
    else if(!frames)bad="length";
    else if(s->cursor>=end)bad="cursor";
    else if(!step||((len>>16)&3)!=1||1+((len>>18)&31)!=ch||((len>>23)&1)!=(ch==2)){
        /* The guest may still be publishing the format. */
        if(!stalled)return SSL_WAIT;
        bad=step?"stalled_format":"stalled_pitch";
    }else if(stalled&&watch->stationary)bad="stalled_cursor";
    else if(!(pcm=xr_ram_span(a->m,(uint32_t)pa,2u*ch*frames)))bad="mapping";
    out->notify=notify;
    if(bad){
        ssl_report(a,h,s,bad,ent,pa,len,pitch);
        return SSL_SKIP;
    }
    out->frames=frames;
    out->pcm=pcm;
    return SSL_PLAY;
}
/* A 16+1 handoff can leave the producer just one 46 ms packet to
 * refill the long bank. After AX accepts a period, finish the DMA read
 * into mixer-owned storage while the guest still owns neither buffer.
 * Only the bank we copied is released. Its original phase and order
 * survive arbitrary reuse of the guest memory, including an AX retry. */
static void ssl_reserve(XrApuMmio *a,StreamAdvance *p,PcmStream *s){
    unsigned h=p->h,bank=s->bank;
    unsigned peer=a->ssl[h][bank^1]&255,n=a->ssl[h][bank]&255;
    /* The successor may be a full bank. Release the current DMA
     * only after making a private copy, even on a 16+12 transition.
     * Reject descriptors outside the supported music bank geometry. */
    if(!peer||peer>SSL_TAIL_COUNT||n<s->seg+4||n>s->seg+SSL_TAIL_COUNT||s->cursor>=(32u<<16))return;
    SslRate *rate=&a->pcm_rate[h];
    if(!rate->tail||a->refill[h].source()!=s->owner||
       !(voice_field(a->m->ram+p->va,NV_PAVS_VOICE_CFG_FMT)&NV_PAVS_VOICE_CFG_FMT_STEREO))return;
    PcmStream probe=*s;
    SslSegment desc[SSL_TAIL_COUNT];
    unsigned count=n-s->seg;
    for(unsigned i=0;i<count;i++,probe.seg++){
        if(ssl_segment(a,h,&probe,2,0,rate->step,false,&desc[i])!=SSL_PLAY||
           desc[i].frames!=SSL_TAIL_FRAMES)return;
        probe.cursor=0;
    }
    for(unsigned i=0;i<count;i++)
        memcpy(rate->tail->pcm[SSL_TAIL_COUNT-count+i],desc[i].pcm,SSL_TAIL_FRAMES*4);
    s->held=(uint8_t)count;
    p->notify[bank]=desc[count-1].notify;
    rate->total.reserves++;
}
static unsigned stream_locked(XrApuMmio *a,const PeriodMix *slot){
    if(!a->submit)return 0;
    StreamAdvance changes[MCPX_HW_MAX_VOICES];unsigned count=0;int32_t mix[64];
    if(slot)memcpy(mix,slot->pcm,sizeof mix);
    else memset(mix,0,sizeof mix);
    for(unsigned id=0;id<a->pending_count;id++){
        unsigned h=a->pending[id];uint32_t va;
        SslWatch *watch=&a->watch[h];
        if(a->voice_lock[h]||!voice_addr(a,h,&va)){watch->due=0;continue;}
        uint32_t state=voice_field(a->m->ram+va,NV_PAVS_VOICE_PAR_STATE),fmt=voice_field(a->m->ram+va,NV_PAVS_VOICE_CFG_FMT);
        if(!(state&NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)||(state&NV_PAVS_VOICE_PAR_STATE_PAUSED)||!stream_format(fmt)){
            watch->due=0;
            continue;
        }
        unsigned ch=(fmt&NV_PAVS_VOICE_CFG_FMT_STEREO)?2:1;
        int16_t pitch=(int16_t)(voice_field(a->m->ram+va,NV_PAVS_VOICE_TAR_PITCH_LINK)>>16);
        uint32_t step=(pitch< -12288||pitch>12288)?0:pitch_step(a,h,pitch)>>5;
        bool stalled=watch->due && a->clock.vp_frames>=watch->due;
        StreamAdvance p={.h=h,.va=va,.next=a->streams[h]};
        PcmStream *s=&p.next;
        SslRate *rate=&a->pcm_rate[h];
        unsigned rem=0;
        if(rate->step){
            SslRefill *r=&a->refill[h];
            /* pending[] may outlive the last packet within a batched tick.
             * Empty banks use the refill IRQ path, never a prefill timeout. */
            if(!s->held&&!xr_ssl_ready(a->ssl[h][0]&255,a->ssl[h][1]&255))continue;
            uint32_t owner=r->source();
            /* EOF may arrive before the first period has been accepted.
             * Keep the queued tail at its original rate, without waiting. */
            uint32_t queued=owner?owner:rate->prefill_owner;
            if(queued&&!s->held&&s->owner!=queued){
                /* A new producer has its own sample origin. A sub-sample
                 * remainder belongs to the previous drained track only. */
                if(!s->seg&&s->drained&&s->cursor<65536u)s->cursor=0;
                s->owner=queued;
                s->phase=0;
                s->primed=false;
            }
            /* Never gate an EOF tail, a one-shot stream, or a release.
             * In steady state the guest refills one bank while we play
             * the other. No borrowing time from the remaining PCM. */
            bool paired=s->held?(a->ssl[h][s->bank^1]&255)!=0:
                        ((a->ssl[h][0]&255)&&(a->ssl[h][1]&255));
            if(owner&&!s->primed&&!paired&&
               !(a->release_mask[h/32]&(1u<<(h%32)))){
                /* Some producers cannot post B until A has completed.
                 * Repeated SET_SSL and AX retries must not extend the wait. */
                bool starting=rate->prefill_owner!=owner;
                if(starting){
                    rate->prefill_owner=owner;
                    rate->prefill_until_ns=a->clock_last+SSL_PREFILL_NS;
                }
                if(starting||a->clock_last<rate->prefill_until_ns){
                    watch->due=0;
                    rate->total.prefill_periods++;
                    if(r->outstanding&&r->generation==owner){
                        if(!r->due)r->due=a->clock.vp_frames+150;
                        else if(a->clock.vp_frames>=r->due)refill_locked(a,h);
                    }
                    continue;
                }
                /* Select and validate the ready bank normally. In particular
                 * don't fake a notification or bypass the descriptor watch. */
                p.single_bank=true;
            }
            if(s->owner){
                if(!s->primed)s->fade_in=SSL_RAMP;
                s->primed=true;
                step=rate->step;
                rem=rate->remainder;
            }
        }
        /* A producer can refill the bank it just released first. Select
         * on the transaction copy so a rejected sink cannot consume it.
         * Never synthesize completion for the empty descriptor. */
        if(!s->held&&!(a->ssl[h][s->bank]&255) && (a->ssl[h][s->bank^1]&255)){
            s->bank^=1;
            s->seg=s->high=0;
            s->cursor=0;
        }
        unsigned j=0;
        /* A period can cross multiple SG entries and finish both banks.
         * Keep the fractional phase and defer all ownership changes until
         * the sink accepts the entire mix, including short final packets. */
        while(j<32&&!p.notify[s->bank]){
            unsigned bank=s->bank;
            SslSegment desc;
            SslDecision decision=SSL_PLAY;
            if(s->held){
                desc=(SslSegment){rate->tail->pcm[SSL_TAIL_COUNT-s->held],SSL_TAIL_FRAMES,0};
            }else{
                if(!(a->ssl[h][bank]&255))break;
                decision=ssl_segment(a,h,s,ch,pitch,step,stalled,&desc);
            }
            if(decision==SSL_WAIT)break;
            stalled=false;
            uint32_t notify=desc.notify;
            bool last=p.notify[1-bank]||!(a->ssl[h][1-bank]&255);
            if(decision==SSL_SKIP){
                s->cursor=0;
                s->phase=0;
                p.skipped=true;
                goto finished_segment;
            }
            const uint8_t *pcm=desc.pcm;
            unsigned frames=desc.frames;
            uint64_t end=(uint64_t)frames<<16;
            if(s->drained){
                uint64_t gap=a->clock.vp_frames+1-s->drained;
                if(gap>=6&&gap<=1500){
                    p.refill_gap=(uint16_t)gap;
                    p.resumed=true;
                }
                s->drained=0;
            }
            bool tail=s->owner&&last&&(notify||s->held==1);
            uint64_t before=s->cursor;
            unsigned run=32-j;
            uint64_t final=before+(run-1)*step;
            if(!rem&&!s->fade_in&&final<end&&(!tail||end-final>SSL_RAMP*step)){
                ssl_mix_run(mix+2*j,pcm,run,frames,ch,(uint32_t)before,step);
                s->cursor+=run*step;
                j+=run;
            }
            for(;j<32&&s->cursor<end;j++,ssl_advance(s,step,rem)){
                /* One monotone source cursor. Fade just this voice over
                 * 2 ms if the last descriptor runs out before refill. */
                unsigned gain=s->fade_in?SSL_RAMP-(--s->fade_in):SSL_RAMP;
                unsigned stride=step+(rem!=0);
                if(tail&&end-s->cursor<=SSL_RAMP*stride){
                    unsigned left=(unsigned)(end-s->cursor-1)/stride;
                    if(left<gain)gain=left;
                    s->fade_in=(uint16_t)(SSL_RAMP-gain);
                }
                int x=ssl_interp(pcm,frames,ch,0,s->cursor);
                int y=ch==1?x:ssl_interp(pcm,frames,ch,1,s->cursor);
                mix[2*j]+=gain==SSL_RAMP?x:x*(int)gain/SSL_RAMP;
                mix[2*j+1]+=gain==SSL_RAMP?y:y*(int)gain/SSL_RAMP;
            }
            if(s->owner)p.consumed+=(uint32_t)(s->cursor-before);
            if(s->cursor<end){
                unsigned pos=(unsigned)(s->cursor>>16);
                if(pos>s->high)s->high=pos;
                break;
            }
            s->cursor-=end; /* preserve fractional pitch across valid boundaries */
finished_segment:
            s->seg++;s->high=0;
            bool copied_end=false;
            if(s->held){
                s->held--;
                copied_end=!s->held;
            }
            if(notify||copied_end){
                if(notify)p.notify[bank]=notify;
                s->bank^=1;s->seg=0;
                if(last){
                    s->drained=a->clock.vp_frames+1;
                    /* Priming belongs to the producer, not the bank. Keep
                     * the fractional clock and the tail's fade-in on refill. */
                    if(s->owner){
                        if(a->refill[h].source())p.drain=true;
                        else {
                            s->owner=s->fade_in=s->phase=0;
                            s->primed=false;
                        }
                    }
                }
            }
        }
        p.played=(uint8_t)j;
        if(j||p.skipped||p.notify[0]||p.notify[1])changes[count++]=p;
        else if(!watch->due && xr_ssl_ready(a->ssl[h][0]&255,a->ssl[h][1]&255)){
            watch->due=a->clock.vp_frames+SSL_STALL_PERIODS;
            watch->stationary=false;
        }
    }
    if(!count&&!slot)return 0;
    int16_t pcm[64];for(unsigned i=0;i<64;i++)pcm[i]=clip_pcm(mix[i]);
    if(!a->submit(pcm,32))return UINT32_MAX;
    for(unsigned i=0;i<count;i++){
        StreamAdvance *p=&changes[i];PcmStream *s=&a->streams[p->h];
        unsigned first=s->bank;
        SslRefill *r=&a->refill[p->h];
        if(p->played&&r->retries){
            if(r->source()==r->generation)
                xr_telemetry_note("telemetry=ssl_refill_resumed voice=%04x generation=%u attempts=%u frames=%u",
                                  p->h,r->generation,r->retries,(unsigned)p->played);
            r->retries=0;
        }
        SslWatch *watch=&a->watch[p->h];
        if(p->skipped||p->notify[0]||p->notify[1]||s->cursor!=p->next.cursor||
           s->seg!=p->next.seg||s->bank!=p->next.bank)watch->due=0;
        else if(!watch->due){
            watch->due=a->clock.vp_frames+SSL_STALL_PERIODS;
            watch->stationary=true;
        }
        *s=p->next;
        SslRate *rate=&a->pcm_rate[p->h];
        rate->prefill_owner=0;
        if(p->single_bank&&p->consumed&&++rate->total.single_bank_starts<=8)
            xr_telemetry_note("telemetry=ssl_single_bank voice=%04x a=%u b=%u wait_ms=%u",
                p->h,a->ssl[p->h][0]&255,a->ssl[p->h][1]&255,SSL_PREFILL_NS/1000000u);
        if(p->resumed&&++a->clock.ssl_starvations<=8)
            xr_telemetry_note("telemetry=ssl_late voice=%04x periods=%u segments=%u alternate=%u",
                p->h,p->refill_gap,a->ssl[p->h][first]&255,a->ssl[p->h][first^1]&255);
        if(p->consumed||p->drain){
            XrSslPlayback *t=&a->pcm_rate[p->h].total;
            t->source_q16+=p->consumed;
            t->output_frames+=p->played;
            t->drains+=p->drain;
        }
        if(p->consumed&&!s->held&&!p->notify[0]&&!p->notify[1]&&!p->skipped)
            ssl_reserve(a,p,s);
        vs(a,p->va,NV_PAVS_VOICE_PAR_OFFSET,0xffffffu,s->high);
        for(unsigned b=0;b<2;b++){
            unsigned bank=first^b;
            if(!p->notify[bank])continue;
            a->ssl[p->h][bank]=0;
            if(r->source){
                uint32_t owner=r->source();
                if(owner!=r->generation)forget_refill(r);
                if(owner){
                    r->generation=owner;
                    r->outstanding|=1u<<bank;
                    if(!xr_ssl_ready(a->ssl[p->h][0]&255,a->ssl[p->h][1]&255))
                        r->due=a->clock.vp_frames+150;
                    r->retries=0;
                }
            }
            xr_guest_store(a->m,p->notify[bank],2,0x0101);
            a->reg[NV_PAPU_ISTS/4]|=NV_PAPU_ISTS_FEVINTSTS|NV_PAPU_ISTS_FENINTSTS;apu_irq_update(a);
            if(a->clock.ssl_packets++<20)xr_telemetry_note("telemetry=apu_ssl_done voice=%04x bank=%u notify=%08x",p->h,bank,p->notify[bank]);
        }
    }
    return 32;
}
void xr_apu_stream_set_sink(XrApuMmio *a,XrApuStreamSubmit cb){if(a){OSLockMutex(&a->lock);a->submit=cb;a->stream_period=a->clock.vp_frames;OSUnlockMutex(&a->lock);}}
unsigned xr_apu_stream_step(XrApuMmio *a){
    if(!a)return 0;
    OSLockMutex(&a->lock);
    clock_locked(a);pending_streams(a);
    unsigned n=stream_locked(a,NULL);
    OSUnlockMutex(&a->lock);
    return n==UINT32_MAX?0:n;
}
bool xr_apu_irq_pending(XrMemory *m){if(!m||!m->apu.ctx||m->apu.read!=rd)return false;XrApuMmio *a=m->apu.ctx;OSLockMutex(&a->lock);bool pending=(a->reg[NV_PAPU_ISTS/4]&1)!=0;OSUnlockMutex(&a->lock);return pending;}
static bool voice_on(XrApuMmio *a,uint32_t arg){
    uint32_t *r=a->reg,va,prev=0,head,feav=r[NV_PAPU_FEAV/4];
    unsigned h=arg&0xffffu,list=(feav>>16)&3,antecedent=feav&0xffffu;
    unsigned ea=arg>>28,ef=(arg>>24)&15;
    const unsigned top[]={0,NV_PAPU_TVL2D,NV_PAPU_TVL3D,NV_PAPU_TVLMP};
    if(ea>7||ef>7||!voice_addr(a,h,&va))return false;
    if(list)head=r[top[list]/4]&0xffffu;
    else{
        if(antecedent==h||!voice_addr(a,antecedent,&prev))return false;
        head=vg(a,prev,NV_PAVS_VOICE_TAR_PITCH_LINK)&0xffffu;
    }
    if(head==h||(head!=0xffffu&&head>=MCPX_HW_MAX_VOICES))return false;
    vs(a,va,NV_PAVS_VOICE_TAR_PITCH_LINK,0xffffu,head);
    if(list)r[top[list]/4]=h;else vs(a,prev,NV_PAVS_VOICE_TAR_PITCH_LINK,0xffffu,h);
    vs(a,va,NV_PAVS_VOICE_PAR_OFFSET,0xffffffu,0);
    uint32_t mask=NV_PAVS_VOICE_PAR_STATE_EACUR|NV_PAVS_VOICE_PAR_STATE_EFCUR|NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE;
    vs(a,va,NV_PAVS_VOICE_PAR_STATE,mask,(ea<<28)|(ef<<24)|NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    if(ea>=1&&ea<=3){
        uint32_t t=ea==2?0:((vg(a,va,ea==1?NV_PAVS_VOICE_CFG_ENV0:NV_PAVS_VOICE_CFG_ENVA)>>12)&0xfff)*16;
        vs(a,va,NV_PAVS_VOICE_CUR_ECNT,0xffff,t);
    }
    if(ef>=1&&ef<=3){
        uint32_t t=ef==2?0:((vg(a,va,ef==1?NV_PAVS_VOICE_CFG_ENV1:NV_PAVS_VOICE_CFG_ENVF)>>12)&0xfff)*16;
        vs(a,va,NV_PAVS_VOICE_CUR_ECNT,0xffff0000u,t<<16);
    }
    /* Some drivers restart the persistent voice after a late refill.
     * Preserve only the drain time for starvation accounting. */
    uint64_t drained=a->streams[h].drained;
    forget_refill(&a->refill[h]);
    a->watch[h]=(SslWatch){0};
    a->pcm_rate[h].prefill_owner=0;
    a->streams[h]=(PcmStream){0};a->idle_mask[h/32]&=~(1u<<(h%32));
    a->live_mask[h/32]|=1u<<(h%32);a->release_mask[h/32]&=~(1u<<(h%32));
    clock_locked(a);a->sample_frame[h]=a->clock.vp_frames;a->sample_fraction[h]=0;
    uint32_t fmt=vg(a,va,NV_PAVS_VOICE_CFG_FMT);
    if(stream_format(fmt))a->streams[h].drained=drained;
    xr_telemetry_note("telemetry=apu_voice_on handle=%04x list=%u format=%08x renderer=%s ebo=%u",h,list,fmt,timed_format(fmt)?((fmt>>30)==2?"buffer_adpcm":"buffer_pcm"):stream_format(fmt)?"stream_pcm":"unmodeled",vg(a,va,NV_PAVS_VOICE_PAR_NEXT)&0xffffffu);
    return true;
}
/* Port upstream VP configuration and command state, not playback. */
static bool vp_write(XrApuMmio *a,uint32_t m,uint32_t v){
    uint32_t *r=a->reg,*vp=r+0x20000/4;
    if(m>=NV1BA0_PIO_SET_SUBMIX_HEADROOM&&m<NV1BA0_PIO_SET_SUBMIX_HEADROOM+4*NUM_MIXBINS){vp[m/4]=v&7;return true;}
    if(m>=NV1BA0_PIO_SET_HRIR&&m<=NV1BA0_PIO_SET_HRIR_X){
        uint32_t index=vp[NV1BA0_PIO_SET_CURRENT_HRTF_ENTRY/4];
        if(index>=HRTF_ENTRY_COUNT)return false;
        a->hrtf[index][(m-NV1BA0_PIO_SET_HRIR)/4]=v;return true;
    }
    if(m>=NV1BA0_PIO_SET_SSL_SEGMENT_OFFSET&&m<NV1BA0_PIO_SET_SSL_SEGMENT_OFFSET+8*64){
        uint32_t base=r[NV_PAPU_VPSSLADDR/4];
        return base&&dma_word(a,(uint64_t)base+8ull*vp[NV1BA0_PIO_SET_CURRENT_SSL/4]+m-NV1BA0_PIO_SET_SSL_SEGMENT_OFFSET,v);
    }
    if(m>=NV1BA0_PIO_SET_OUTBUF_BA&&m<NV1BA0_PIO_SET_OUTBUF_BA+32){vp[m/4]=v&0x007fff00u;return true;}
    switch(m){
    case NV1BA0_PIO_SET_CURRENT_INBUF_SGE:
    case NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE:vp[m/4]=v;return true;
    case NV1BA0_PIO_SET_CURRENT_INBUF_SGE_OFFSET:
    case NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE_OFFSET:{
        uint32_t index=vp[(m==NV1BA0_PIO_SET_CURRENT_INBUF_SGE_OFFSET?NV1BA0_PIO_SET_CURRENT_INBUF_SGE:NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE)/4],base=r[NV_PAPU_VPSGEADDR/4];
        return base&&dma_word(a,(uint64_t)base+8ull*index,v&0xfffff000u);
    }
    case NV1BA0_PIO_SET_CURRENT_SSL:
        if((v&63)||v>=MCPX_HW_MAX_SSL_PRDS*NV_PSGE_SIZE)return false;
        vp[m/4]=v;return true;
    case NV1BA0_PIO_SET_CONTEXT_DMA_NOTIFY:
    case NV1BA0_PIO_SET_CURRENT_SSL_CONTEXT_DMA:vp[m/4]=v;return true;
    case NV1BA0_PIO_SET_CURRENT_HRTF_ENTRY:
        if((v&0xffff)>=HRTF_ENTRY_COUNT)return false;
        vp[m/4]=v&0xffff;return true;
    case NV1BA0_PIO_SET_HRTF_HEADROOM:vp[m/4]=v&7;return true;
    case NV1BA0_PIO_SET_HRTF_SUBMIXES:vp[m/4]=v&0x1f1f1f1f;return true;
    case NV1BA0_PIO_SET_CURRENT_VOICE:
        if(v>=MCPX_HW_MAX_VOICES)return false;
        r[NV_PAPU_FECV/4]=v;return true;
    case NV1BA0_PIO_VOICE_ON:return voice_on(a,v);
    case NV1BA0_PIO_VOICE_OFF:
        clock_locked(a);
        if(!voice_off(a,v&NV1BA0_PIO_VOICE_OFF_HANDLE))return false;
        vp[m/4]=v;return true;
    case NV1BA0_PIO_VOICE_RELEASE:
        if(!voice_release(a,v&NV1BA0_PIO_VOICE_RELEASE_HANDLE))return false;
        vp[m/4]=v;return true;
    case NV1BA0_PIO_VOICE_PAUSE:{
        clock_locked(a);buffer_voice_clock_locked(a,v&NV1BA0_PIO_VOICE_PAUSE_HANDLE);
        uint32_t va;
        if(!voice_addr(a,v&NV1BA0_PIO_VOICE_PAUSE_HANDLE,&va))return false;
        a->watch[v&NV1BA0_PIO_VOICE_PAUSE_HANDLE].due=0;
        a->streams[v&NV1BA0_PIO_VOICE_PAUSE_HANDLE].drained=0;
        if(v&NV1BA0_PIO_VOICE_PAUSE_ACTION){
            unsigned h=v&NV1BA0_PIO_VOICE_PAUSE_HANDLE;
            /* Resume the same producer without a new prefill deadline. */
            if(a->streams[h].owner)a->streams[h].fade_in=SSL_RAMP;
        }
        vs(a,va,NV_PAVS_VOICE_PAR_STATE,NV_PAVS_VOICE_PAR_STATE_PAUSED,
           (v&NV1BA0_PIO_VOICE_PAUSE_ACTION)?NV_PAVS_VOICE_PAR_STATE_PAUSED:0);
        return true;
    }
    case NV1BA0_PIO_SET_ANTECEDENT_VOICE:r[NV_PAPU_FEAV/4]=v;return true;
    case NV1BA0_PIO_VOICE_LOCK:
        clock_locked(a);buffer_voice_clock_locked(a,r[NV_PAPU_FECV/4]);
        if(r[NV_PAPU_FECV/4]>=MCPX_HW_MAX_VOICES)return false;
        a->watch[r[NV_PAPU_FECV/4]].due=0;
        a->voice_lock[r[NV_PAPU_FECV/4]]=(v&1)!=0;return true;
    case NV1BA0_PIO_SET_VOICE_SSL_A:case NV1BA0_PIO_SET_VOICE_SSL_B:{
        unsigned h=r[NV_PAPU_FECV/4],bank=m==NV1BA0_PIO_SET_VOICE_SSL_B;
        if(h>=MCPX_HW_MAX_VOICES)return false;
        a->refill[h].outstanding&=~(1u<<bank);
        if(v&255)a->refill[h].due=0;
        if(bank==a->streams[h].bank)a->watch[h].due=0;
        a->ssl[h][bank]=v;
        if(!a->streams[h].held&&!xr_ssl_ready(a->ssl[h][0]&255,a->ssl[h][1]&255))
            a->pcm_rate[h].prefill_owner=0;
        if(a->stream_trace++<24)xr_telemetry_note("telemetry=apu_ssl_config voice=%04x bank=%u value=%08x",h,bank,v);
        return true;
    }
    case NV1BA0_PIO_SET_VOICE_CFG_VBIN:return voice_word(a,NV_PAVS_VOICE_CFG_VBIN,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_CFG_FMT:return voice_word(a,NV_PAVS_VOICE_CFG_FMT,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_CFG_ENV0:return voice_word(a,NV_PAVS_VOICE_CFG_ENV0,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_CFG_ENVA:return voice_word(a,NV_PAVS_VOICE_CFG_ENVA,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_CFG_ENV1:return voice_word(a,NV_PAVS_VOICE_CFG_ENV1,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_CFG_ENVF:return voice_word(a,NV_PAVS_VOICE_CFG_ENVF,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_CFG_MISC:return voice_word(a,NV_PAVS_VOICE_CFG_MISC,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_TAR_HRTF:return voice_word(a,NV_PAVS_VOICE_CFG_HRTF_TARGET,0xffff,v);
    case NV1BA0_PIO_SET_VOICE_TAR_VOLA:return voice_word(a,NV_PAVS_VOICE_TAR_VOLA,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_TAR_VOLB:return voice_word(a,NV_PAVS_VOICE_TAR_VOLB,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_TAR_VOLC:return voice_word(a,NV_PAVS_VOICE_TAR_VOLC,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_LFO_ENV:return voice_word(a,NV_PAVS_VOICE_TAR_LFO_ENV,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_TAR_FCA:return voice_word(a,NV_PAVS_VOICE_TAR_FCA,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_TAR_FCB:return voice_word(a,NV_PAVS_VOICE_TAR_FCB,UINT32_MAX,v);
    case NV1BA0_PIO_SET_VOICE_TAR_PITCH:
        clock_locked(a);buffer_voice_clock_locked(a,r[NV_PAPU_FECV/4]);
        return voice_word(a,NV_PAVS_VOICE_TAR_PITCH_LINK,0xffff0000u,v);
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_BASE:return voice_word(a,NV_PAVS_VOICE_CUR_PSL_START,0x00ffffff,v);
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_LBO:return voice_word(a,NV_PAVS_VOICE_CUR_PSH_SAMPLE,0x00ffffff,v);
    case NV1BA0_PIO_SET_VOICE_BUF_CBO:
        if(r[NV_PAPU_FECV/4]>=MCPX_HW_MAX_VOICES)return false;
        clock_locked(a);a->sample_frame[r[NV_PAPU_FECV/4]]=a->clock.vp_frames;
        a->sample_fraction[r[NV_PAPU_FECV/4]]=0;
        return voice_word(a,NV_PAVS_VOICE_PAR_OFFSET,0x00ffffff,v);
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_EBO:return voice_word(a,NV_PAVS_VOICE_PAR_NEXT,0x00ffffff,v);
    default:
        /* Upstream ignores undefined FE methods. Preserve diagnostic
         * readback for the configuration window, without claiming effects. */
        if(m>=0x100&&m<0x1000){
            vp[m/4]=v;unsigned k=m/4;uint32_t bit=1u<<(k&31);
            if(!(a->vp_seen[k/32]&bit)){
                a->vp_seen[k/32]|=bit;
                xr_telemetry_note("telemetry=apu_vp_shadow method=%04x data=%08x effects=unmodeled",m,v);
            }
            return true;
        }
        return false;
    }
}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t value){
    XrApuMmio *a=ctx;if(!valid(off,n))return false;
    OSLockMutex(&a->lock);uint32_t base=off&~3u,s=8*(off&3),mask=(UINT32_MAX>>(32-8*n))<<s;
    uint32_t old=a->reg[base/4],bits=((uint32_t)value<<s)&mask,word=(old&~mask)|bits;
    bool ok=true;
    if(xr_boot_trace_write(a->trace++,48))xr_telemetry_note("telemetry=apu_write off=%05x size=%u data=%08x",off,n,(uint32_t)value);
    if(base==NV_PAPU_ISTS){a->reg[base/4]=old&~bits;apu_irq_update(a);}
    else if(base==NV_PAPU_IEN){a->reg[base/4]=word;apu_irq_update(a); }
    else if(base==NV_PAPU_XGSCNT||base==0x20000+NV1BA0_PIO_FREE){}
    else if(base==NV_PAPU_FEMEMDATA){
        uint32_t dest=a->reg[NV_PAPU_FEMEMADDR/4];
        ok=dest<XR_RAM_BYTES&&xr_guest_store(a->m,dest,4,word);
        if(ok)a->reg[base/4]=word;
    }else if(base>=0x20000&&base<0x30000){
        /* Execute PIO normally, without overwriting a pending idle trap. */
        if(!fe_busy(a->reg)){
            a->reg[NV_PAPU_FEDECMETH/4]=base-0x20000;
            a->reg[NV_PAPU_FEDECPARAM/4]=word;
        }else if(a->idle_stream)a->idle_deferred++;
        ok=n==4&&vp_write(a,base-0x20000,word);
        if(!ok)xr_telemetry_note("telemetry=apu_vp_unsupported off=%05x data=%08x",off,word);
    }else{
        if(old!=word&&(base==NV_PAPU_VPVADDR||base==NV_PAPU_VPSSLADDR||base==NV_PAPU_FENADDR))
            for(unsigned h=0;h<MCPX_HW_MAX_VOICES;h++){
                forget_refill(&a->refill[h]);
                a->pcm_rate[h].prefill_owner=0;
                a->watch[h].due=0;
            }
        if(base==NV_PAPU_VPVADDR&&old!=word){
            memset(a->idle_mask,0,sizeof a->idle_mask);
            a->idle_dirty=false;
        }
        a->reg[base/4]=word;
        if((base==0x30000+NV_PAPU_GPRST||base==0x50000+NV_PAPU_EPRST)&&old!=word)
            xr_telemetry_note("telemetry=apu_dsp_control off=%05x old=%08x value=%08x execution=unmodeled",base,old,word);
    } /* configuration and GP/EP upload storage only */
    if(a->idle_stream && !fe_busy(a->reg)){
        unsigned h=a->reg[NV_PAPU_FEDECPARAM/4]&0xffffu;
        if(h<MCPX_HW_MAX_VOICES)
            xr_telemetry_note("telemetry=ssl_idle_ack voice=%04x reads=%u protected_writes=%u a=%u b=%u packets=%u",
                h,a->idle_reads,a->idle_deferred,a->ssl[h][0]&255,a->ssl[h][1]&255,a->clock.ssl_packets);
        a->idle_stream=false;
    }
    OSUnlockMutex(&a->lock);return ok;
}
XrApuMmio *xr_apu_mmio_create(XrMemory *m){
    if(!m||!m->ram||m->apu.ctx)return NULL;
    XrApuMmio *a=xr_boot_calloc("apu",1,sizeof *a);if(!a)return NULL;
    a->m=m;OSInitMutex(&a->lock);a->clock_start=a->clock_last=xr_monotonic_ns();
    a->reg[NV_PAPU_FECTL/4]=NV_PAPU_FECTL_FEMETHMODE_HALTED;
    a->reg[NV_PAPU_TVL2D/4]=a->reg[NV_PAPU_TVL3D/4]=a->reg[NV_PAPU_TVLMP/4]=0xffff;
    xr_memory_bind_device(m,XR_MMIO_APU,(XrMmioDevice){a,rd,wr});return a;
}
void xr_apu_mmio_destroy(XrApuMmio *a){
    if(!a)return;
    xr_memory_bind_device(a->m,XR_MMIO_APU,(XrMmioDevice){0});
    for(unsigned h=0;h<MCPX_HW_MAX_VOICES;h++)free(a->pcm_rate[h].tail);
    free(a);
}
