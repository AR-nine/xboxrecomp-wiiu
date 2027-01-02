/* Generic fixed-function NV097 packet executor for the upstream backend ABI.
 * Registers/packet layout checked against upstream nv2a_pb_exec.c. This is
 * deliberately a subset, NOT a replacement for its complete semantics. */
#include "xr_pb_exec.h"
#include "xr_pb_writes.h"
#include "nv2a_state.h"
#include "xr_guest_pages.h"
#include "xr_nv2a_walk_internal.h"
#include "xr_profile.h"
#include <coreinit/time.h>
#include "xr_telemetry.h"
#include "nv2a_pb_state.h"
#include "nv2a_wiiu_combiner_variant.h"
#include "nv2a_backend_common.h"
#include "nv2a_wiiu_vertex.h"
#include "nv2a_regs.h"
#include "nv2a_vsh_fields.h"
#include "xr_vsh_cache.h"
#include "xr_stream32.h"
#include "xr_indexed_draw.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
static struct nv2a_pb_gpu g;
/* Immediate vertices snapshot all 16 float4 registers. Small batches use
 * the ABI inline payload. Grow only this stream, leaving INLINE_ARRAY
 * and the layout shared with other backends unchanged. */
enum { IMM_WORDS=16*4, IMM_MAX=65536 };
static bool immediate;
static uint32_t *imm_storage;
static unsigned imm_capacity,imm_high_water;
static uint32_t *vertex_words(void){
    return immediate&&imm_storage?imm_storage:g.inline_buf;
}
static bool reserve_immediate(void){
    if(g.idx_count||(!immediate&&g.inline_count)||g.inline_count>=IMM_MAX*IMM_WORDS)return false;
    unsigned capacity=imm_storage?imm_capacity:NV_MAX_INLINE;
    if(g.inline_count+IMM_WORDS>capacity){
        const unsigned next=capacity>IMM_MAX*IMM_WORDS/2?IMM_MAX*IMM_WORDS:capacity*2;
        const bool spill=!imm_storage;
        uint32_t *p=realloc(imm_storage,(size_t)next*sizeof *p);
        if(!p)return false;
        if(spill)memcpy(p,g.inline_buf,g.inline_count*sizeof *p);
        imm_storage=p;imm_capacity=next;
    }
    immediate=true;
    return true;
}
/* Packed RGBA is consumed by program_batch before triangulation. These
 * phases cannot overlap, so even a 65536-vertex packet needs no extra RAM. */
static union {uint16_t indices[NV_MAX_INDICES];uint32_t color[IMM_MAX];} expansion;
static bool rgba_bound,particle_batch;
static uint32_t rgba_word;
static unsigned particle_draws;
static uint32_t *program_vertices,*flat_vertices;
static size_t program_capacity,flat_capacity;
static bool reserve_program(uint32_t **p,size_t *capacity,size_t vertices){
    if(vertices>65536)return false;
    if(vertices<=*capacity)return true;
    uint32_t *next=realloc(*p,vertices*20*sizeof *next);
    if(!next)return false;
    *p=next;*capacity=vertices;return true;
}
/* CPU-side fixed-function expansion is not limited by the packet's inline
 * payload. 65536 vertices, up to sixteen float4 attributes. Grow on demand. */
static uint32_t *transform_vertices;
static size_t transform_capacity;
static bool reserve_transform(size_t words){
    if(words>65536u*64u)return false;
    if(words<=transform_capacity)return true;
    uint32_t *p=realloc(transform_vertices,words*sizeof *p);
    if(!p)return false;
    transform_vertices=p;transform_capacity=words;return true;
}
static struct nv2a_pb_vsh v;
static const struct nv2a_pb_backend *backend;
static XrMemory *mem;static NV2AState *device;
/* A submit owns its GPU inputs until completion. End the validation
 * interval early whenever a method can modify the guest backing store. */
static XrPbWrites writes;
static bool walking;
uint64_t nv2a_pb_ram_epoch(void){return walking?writes.epoch:0;}
bool nv2a_pb_ram_dirty(uint64_t since,uint32_t base,uint32_t size,uint32_t *off,uint32_t *length){
    return walking&&base<XR_RAM_BYTES&&size<=XR_RAM_BYTES-base&&
        xr_pb_dirty_span(&writes,since,base,size,off,length);
}
static bool fault,texture_enabled,texture_offset_set,texture_format_supported,flip_armed;
static unsigned matrix_mask;
static unsigned depth_probes[16];
static bool texture_seen[256],blend_seen[6],line_smooth_noted;
static uint32_t inline_attr_mask;
static float matrix[4][4];
static float as_float(uint32_t u);
static uint32_t as_word(float f);
enum {METHOD_WORDS=0x2000/4,DMA_FIRST=0x180,DMA_LAST=0x1a8};
typedef struct {
    XrNv2aObject object,dma[(DMA_LAST-DMA_FIRST)/4+1];
    uint32_t value[METHOD_WORDS];
    uint8_t valid[METHOD_WORDS];
    uint32_t deferred[METHOD_WORDS/32];
    bool bound;
    uint32_t dma_mask,sem_offset;
    bool sem_set,zpass_enabled;
    uint32_t zpass_draws,zpass_count;
} Subchannel;
static Subchannel subs[8];
/* Filter whole register words at END. Keep the original bits for later
 * fixed-function draws, even when a program ignores their XF state. */
static uint32_t program_ignore[METHOD_WORDS/32];
/* Indexed by register, not by writes. END must still check the current
 * enables on every draw, even when this packet did not touch the bit. */
static inline void defer_state(Subchannel *s,uint32_t method,bool active){
    unsigned i=method/4;
    uint32_t mask=0x80000000u>>(i&31);
    if(active)s->deferred[i/32]|=mask;
    else s->deferred[i/32]&=~mask;
}
static bool addr(uint32_t a);
/* GX2 uses a depth-only host surface. Keep a separate logical stencil plane
 * for each Z24S8 surface rather than scribbling over tiled/compressed guest
 * RAM. Stencil-enabled rasterization and packed guest readback remain gated.
 * Only pixels actually cleared have defined values. */
typedef struct {uint32_t offset,pitch,format,width,height;uint8_t *pixels,*known;} StencilPlane;
static StencilPlane stencil[8];
static void stencil_reset(void){
    for(unsigned i=0;i<8;i++){free(stencil[i].pixels);free(stencil[i].known);}
    memset(stencil,0,sizeof stencil);
}
static StencilPlane *stencil_find(uint32_t offset,uint32_t pitch,uint32_t format){
    for(unsigned i=0;i<8;i++)if(stencil[i].pixels&&stencil[i].offset==offset&&
        stencil[i].pitch==pitch&&stencil[i].format==format)return &stencil[i];
    return NULL;
}
bool xr_pb_stencil_sample(uint32_t offset,uint32_t pitch,uint32_t format,uint32_t x,uint32_t y,uint8_t *value){
    StencilPlane *t=stencil_find(offset,pitch,format);
    if(!value||!t||x>=t->width||y>=t->height||!t->known[y*t->width+x])return false;
    *value=t->pixels[y*t->width+x];return true;
}
static bool stencil_clear(const Subchannel *s){
    uint32_t zeta=(g.format>>4)&15,pitch=s->value[0x20c/4]>>16;
    if(zeta==1)return true; /* Z16 has no stencil component. */
    uint32_t w=g.clip_x+g.clip_w,h=g.clip_y+g.clip_h,box[4];
    if(zeta!=2||!addr(v.zeta_offset)||!pitch||(pitch&3)||w>pitch/4||h>2048||
       (uint64_t)pitch*h>XR_RAM_BYTES-(v.zeta_offset&0x03ffffffu))return false;
    if(!nv2a_clear_box(&g,w,h,box))return true;
    w=pitch/4;
    if((uint64_t)w*h>1024u*1024u)return false;
    StencilPlane *t=stencil_find(v.zeta_offset,pitch,g.format);
    if(!t){for(unsigned i=0;i<8;i++)if(!stencil[i].pixels){t=&stencil[i];break;}}
    if(!t)return false;
    if(!t->pixels||t->height<h){
        uint8_t *p=calloc((size_t)w*h,1),*k=calloc((size_t)w*h,1);
        if(!p||!k){free(p);free(k);return false;}
        if(t->pixels){memcpy(p,t->pixels,(size_t)t->width*t->height);memcpy(k,t->known,(size_t)t->width*t->height);}
        free(t->pixels);free(t->known);*t=(StencilPlane){v.zeta_offset,pitch,g.format,w,h,p,k};
    }
    for(uint32_t y=box[1];y<box[3];y++){
        size_t at=(size_t)y*w+box[0],n=box[2]-box[0];
        memset(t->pixels+at,v.zclear&255,n);memset(t->known+at,1,n);
    }
    return true;
}
static uint32_t channel,kelvin_instance,kelvin_sub;
static bool kelvin_bound;
static unsigned dma_bind_logs;
bool xr_pb_method_state(uint32_t sub,uint32_t method,uint32_t *value){
    if(sub>=8||method>=0x2000||(method&3)||!value||!subs[sub].valid[method/4])return false;
    *value=subs[sub].value[method/4];return true;
}
const uint32_t *nv2a_pb_tex_regs(void){return subs[kelvin_sub].value+NV_TEX_FIRST/4;}
const uint8_t *nv2a_pb_tex_regs_set(void){return subs[kelvin_sub].valid+NV_TEX_FIRST/4;}
bool xr_pb_subchannel_object(uint32_t sub,XrNv2aObject *out){
    if(sub>=8||!out||!subs[sub].bound)return false;
    *out=subs[sub].object;return true;
}
static bool graphics_class(uint32_t c){
    switch(c){
    case 0x97:case 0x62:case 0x39:case 0x43:case 0x5f:case 0x9f:
    case 0x19:case 0x12:case 0x42:case 0x72:case 0x89:case 0x8a:
    case 0x30:case 0x44:case 0x52:case 0x93:return true;
    default:return false;
    }
}
static bool dma_class(uint32_t c){return c==NV_DMA_FROM_MEMORY_CLASS||c==NV_DMA_TO_MEMORY_CLASS||c==NV_DMA_IN_MEMORY_CLASS;}
static bool dma_binding(Subchannel *s,uint32_t m,uint32_t p){
    unsigned i=(m-DMA_FIRST)/4;XrNv2aObject o;
    if(!xr_nv2a_resolve_object(device,p,&o)){
        if(p){xr_telemetry_note("telemetry=nv2a_dma_bind handle=%08x method=%04x status=missing",p,m);return false;}
        s->dma_mask&=~(1u<<i);memset(&s->dma[i],0,sizeof o);return true;
    }
    /* Binding an object only programs context state, without accessing its
     * aperture. Defer target, limit, address and access checks to the actual
     * operation. This permits nonresident/tiled/AGP contexts to be configured
     * without falsely claiming that we can transfer bytes through them. */
    bool valid=dma_class(o.dma_class)&&o.engine<=1;
    if(!valid||dma_bind_logs<20){
        if(valid)dma_bind_logs++;
        xr_telemetry_note("telemetry=nv2a_dma_bind handle=%08x method=%04x instance=%04x dma_class=%04x engine=%u target=%u base=%08x limit=%08x status=%s",
            p,m,o.instance,o.dma_class,o.engine,o.target,o.base,o.limit,valid?"bound":"invalid");
    }
    if(!valid)return false;
    s->dma[i]=o;s->dma_mask|=1u<<i;return true;
}
/* DMA offsets are relative to the descriptor, not virtual CPU pointers.
 * Bounds are inclusive in RAMIN and all rows are checked before copying. */
static bool dma_range(const XrNv2aObject *o,int64_t off,uint32_t bytes,bool write,uint32_t *address){
    if(!bytes||off<0||(uint64_t)off>o->limit||bytes-1>o->limit-(uint64_t)off||
       /* The Xbox uses unified RAM for the GPU's PCI system-memory DMA
        * contexts too. No host PCI mapping is performed. */
       (o->target!=0&&o->target!=2)||o->base>=XR_RAM_BYTES||(uint64_t)off>=XR_RAM_BYTES-o->base||
       bytes>XR_RAM_BYTES-o->base-(uint64_t)off||
       (write?o->dma_class==NV_DMA_FROM_MEMORY_CLASS:o->dma_class==NV_DMA_TO_MEMORY_CLASS))return false;
    *address=o->base+(uint32_t)off;
    return xr_memory_access(mem,*address,bytes,write?XR_ACCESS_WRITE:XR_ACCESS_READ);
}
static bool copy_rows(const XrNv2aObject *src,const XrNv2aObject *dst,
                      uint32_t in,uint32_t out,int32_t ipitch,int32_t opitch,
                      uint32_t length,uint32_t count){
    if(!length||!count||count>65536||((uint64_t)length*count)>XR_RAM_BYTES)return false;
    uint32_t slo=XR_RAM_BYTES,shi=0,dlo=XR_RAM_BYTES,dhi=0;
    for(uint32_t i=0;i<count;i++){
        uint32_t a,b;
        if(!dma_range(src,(int64_t)in+(int64_t)i*ipitch,length,false,&a)||
           !dma_range(dst,(int64_t)out+(int64_t)i*opitch,length,true,&b))return false;
        if(a<slo)slo=a;
        if(a+length>shi)shi=a+length;
        if(b<dlo)dlo=b;
        if(b+length>dhi)dhi=b+length;
    }
    /* Snapshot overlapping rectangles (including negative pitches) before
     * writes. Disjoint rectangles need only a single scratch row. */
    bool overlap=slo<dhi&&dlo<shi;
    size_t scratch=overlap?(size_t)length*count:length;
    if(scratch>8u*1024u*1024u)return false;
    uint8_t *buf=malloc(scratch);if(!buf)return false;
    bool ok=true;
    if(overlap)for(uint32_t i=0;i<count&&ok;i++)
        ok=xr_memory_ram_read(mem,(uint32_t)((int64_t)src->base+in+(int64_t)i*ipitch),buf+(size_t)i*length,length);
    xr_pb_written(&writes,dlo,dhi);
    for(uint32_t i=0;i<count&&ok;i++){
        if(!overlap)ok=xr_memory_ram_read(mem,(uint32_t)((int64_t)src->base+in+(int64_t)i*ipitch),buf,length);
        if(ok)ok=xr_memory_ram_write(mem,(uint32_t)((int64_t)dst->base+out+(int64_t)i*opitch),buf+(overlap?(size_t)i*length:0),length);
    }
    free(buf);return ok;
}
static bool m2mf(Subchannel *s,uint32_t notify){
    uint32_t record;
    if(notify>1||(s->dma_mask&7)!=7||s->value[NV039_FORMAT/4]!=0x101||
       !dma_range(&s->dma[0],0x10,16,true,&record))return false;
    for(uint32_t m=NV039_OFFSET_IN;m<=NV039_FORMAT;m+=4)if(!s->valid[m/4])return false;
    uint32_t length=s->value[NV039_LINE_LENGTH_IN/4],count=s->value[NV039_LINE_COUNT/4];
    if(count>2047||!copy_rows(&s->dma[1],&s->dma[2],s->value[NV039_OFFSET_IN/4],s->value[NV039_OFFSET_OUT/4],
           (int32_t)s->value[NV039_PITCH_IN/4],(int32_t)s->value[NV039_PITCH_OUT/4],length,count))return false;
    uint64_t time=xr_nv2a_notifier_time(device);
    xr_pb_written(&writes,record,record+16);
    if(!xr_guest_store(mem,record,8,time)||!xr_guest_store(mem,record+8,4,0)||
       !xr_guest_store(mem,record+12,4,0))return false;
    if(notify)xr_nv2a_buffer_notify(device);
    return true;
}
static bool surface_binding(uint32_t handle,XrNv2aObject *o){
    return xr_nv2a_resolve_object(device,handle,o)&&o->engine==1&&o->klass==0x62;
}
static bool blit(Subchannel *s,uint32_t size){
    /* Only linear unscaled SRCCOPY. Other raster ops must not silently
     * produce a source copy; keep their setup but reject execution. */
    if(!s->valid[0x19c/4]||!s->valid[0x2fc/4]||s->value[0x2fc/4]!=3||
       !s->valid[0x300/4]||!s->valid[0x304/4])return false;
    XrNv2aObject o;
    if(!surface_binding(s->value[0x19c/4],&o))return false;
    const Subchannel *surf=NULL;
    for(unsigned i=0;i<8;i++)if(subs[i].bound&&subs[i].object.klass==0x62&&subs[i].object.instance==o.instance){
        if(surf)return false; /* no ambiguous duplicated surface state */
        surf=&subs[i];
    }
    if(!surf||(surf->dma_mask&6)!=6)return false;
    for(uint32_t m=0x300;m<=0x30c;m+=4)if(!surf->valid[m/4])return false;
    /* Reject active clip/key contexts until their compositing is supported. */
    for(uint32_t m=0x184;m<=0x188;m+=4)if(s->valid[m/4]&&s->value[m/4]){
        XrNv2aObject context;
        if(!xr_nv2a_resolve_object(device,s->value[m/4],&context)||context.klass!=0x30)return false;
    }
    unsigned bpp;
    switch(surf->value[0x300/4]){
    case 1:bpp=1;break;case 4:bpp=2;break;
    case 6:case 7:case 0xa:case 0xb:bpp=4;break;default:return false;
    }
    uint32_t pitch=surf->value[0x304/4],ipitch=pitch&0xffff,opitch=pitch>>16;
    uint32_t src=s->value[0x300/4],dst=s->value[0x304/4],length=(size&0xffff)*bpp,count=size>>16;
    uint32_t sx=(src&0xffff)*bpp,dx=(dst&0xffff)*bpp;
    if(sx>ipitch||length>ipitch-sx||dx>opitch||length>opitch-dx)return false;
    uint64_t in=(uint64_t)surf->value[0x308/4]+(uint64_t)(src>>16)*ipitch+sx;
    uint64_t out=(uint64_t)surf->value[0x30c/4]+(uint64_t)(dst>>16)*opitch+dx;
    if(in>UINT32_MAX||out>UINT32_MAX)return false;
    return copy_rows(&surf->dma[1],&surf->dma[2],(uint32_t)in,(uint32_t)out,ipitch,opitch,length,count);
}
/* A queued backend cannot wait for a flip while the guest polls the
 * status word. Use conservative visibility for the asynchronous path. */
extern uint32_t hal_xr_zpass_estimate(const struct nv2a_pb_backend *) __attribute__((weak));
static bool zpass_method(Subchannel *s,uint32_t method,uint32_t p){
    if(g.prim)return false;
    if(method==NV097_CLEAR_REPORT_VALUE){
        if(p!=1)return false;
        s->zpass_count=0;s->zpass_draws=g.draws;
        if(backend&&backend->on_zpass_clear)backend->on_zpass_clear();
        return true;
    }
    if(method==NV097_SET_ZPASS_PIXEL_COUNT_ENABLE){
        if(p>1)return false;
        if(s->zpass_enabled&&g.draws!=s->zpass_draws)s->zpass_count=1;
        s->zpass_draws=g.draws;s->zpass_enabled=p!=0;
        if(backend&&backend->on_zpass)backend->on_zpass(p);
        return true;
    }
    const unsigned slot=(NV097_SET_CONTEXT_DMA_REPORT-DMA_FIRST)/4;
    uint32_t address,off=p&0xffffffu;
    if((off&15u)||!(s->dma_mask&(1u<<slot)))return false;
    const XrNv2aObject *dma=&s->dma[slot];
    XrGuestPages *pinned=NULL;
    /* The low-memory compatibility allocator may return a high page.
     * Only accept the observed tag collision for a live spill allocation
     * through a flat system-memory descriptor. Never truncate to 24 bits. */
    if((p>>24)==3&&dma->target==2&&!dma->base&&device){
        off=p;
        pinned=device->guest_pages;
        if(!xr_pages_pin_spill_report(pinned,off))return false;
    }else if((p>>24)!=1)return false;
    bool ok=false;
    if(!dma_range(dma,off,16,true,&address)||(address&15u))goto done;
    uint32_t count=hal_xr_zpass_estimate?hal_xr_zpass_estimate(backend):0;
    if(!count&&(s->zpass_enabled||s->zpass_count))count=1;
    uint64_t stamp=OSGetSystemTime();
    if(!xr_guest_store(mem,address,4,(uint32_t)stamp)||
       !xr_guest_store(mem,address+4,4,stamp>>32)||
       !xr_guest_store(mem,address+8,4,count))goto done;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if(!xr_guest_store(mem,address+12,4,0))goto done;
    xr_pb_written(&writes,address,address+16);
    static unsigned logs;
    if(logs++<8)xr_telemetry_note("telemetry=nv2a_zpass dma=%08x offset=%08x address=%08x estimate=%u",dma->base,off,address,count);
    ok=true;
done:
    if(pinned)xr_pages_pin(pinned,off,16,true);
    return ok;
}
static bool semaphore(Subchannel *s,bool release,uint32_t p){
    unsigned i=(NV097_SET_CONTEXT_DMA_SEMAPHORE-DMA_FIRST)/4;
    if(!s->sem_set||!(s->dma_mask&(1u<<i)))return false;
    XrNv2aObject *o=&s->dma[i];uint32_t off=s->sem_offset,address;
    if((off&3)||!dma_range(o,off,4,release,&address))return false;
    uint64_t v;
    if(release)xr_pb_written(&writes,address,address+4);
    return release?xr_guest_store(mem,address,4,p):
        (xr_guest_load(mem,address,4,&v)&&v==p);
}
/* Known setup state is retained even where the GX2 subset cannot use it
 * yet. Non-neutral deferred state prevents an incorrect draw, not just
 * a misleading success. No catch-all for unknown method addresses. */
static bool setup_state(uint32_t m){
    if((m>=0x260&&m<0x280)||(m>=0x2c0&&m<0x300)||
       (m>=0x440&&m<0x680)||(m>=0x6c0&&m<0x7c0)||
       (m>=0x840&&m<0x940)||(m>=0xa20&&m<0xa30)||
       (m>=0xa60&&m<0xb00)||(m>=0x1e40&&m<0x1e60)||
       (m>=0x3c0&&m<0x400)||(m>=0x9e0&&m<0x9f8)||
       (m>=0xa10&&m<0xa1c)||(m>=0xa30&&m<0xa50))return true;
    if(m>=0x1b00&&m<0x1c00){uint32_t lane=(m-0x1b00)%0x40;return lane!=0x18;}
    switch(m){
    case 0x288:case 0x28c:case 0x290:case 0x294:case 0x298:
    case 0x29c:case 0x2a0:case 0x2a8:case 0x2b4:
    case 0x310:case 0x314:case 0x318:case 0x31c:case 0x320:case 0x324:
    case 0x328:case 0x330:case 0x334:case 0x338:case 0x34c:
    case 0x360:case 0x364:case 0x368:case 0x36c:case 0x370:case 0x374:case 0x378:
    case 0x37c:case 0x384:case 0x388:case 0x38c:case 0x390:case 0x394:case 0x398:
    case 0x39c:case 0x3a0:case 0x3a4:case 0x3a8:case 0x3ac:case 0x3b0:case 0x3b4:
    case 0x3b8:case 0x3bc:case 0x420:case 0x424:case 0x428:case 0x42c:case 0x43c:
    case 0x9c0:case 0x9c4:case 0x9c8:case 0x9cc:case 0x9fc:
    case 0x17bc:case 0x17c0:case 0x17f8:case 0x1d78:case 0x1d7c:
    case 0x1e20:case 0x1e24:case 0x1e60:case 0x1e68:case 0x1e6c:
    case 0x1e70:case 0x1e74:case 0x1e78:case 0x1e98:case 0x1e9c:case 0x1ea0:case 0x1ea4:
        return true;
    default:return false;
    }
}
/* Fixed-function XF context row layout from upstream nv2a_pb_exec.c.
 * Preserve both the raw method state and the corresponding constant row. */
static bool xf_context(uint32_t m,uint32_t p){
    static const struct {uint32_t base,bytes,row,stride;} ranges[]={
        {0x680,0x40,0x00,0},{0x440,0x40,0x04,0},{0x480,0x100,0x08,8},
        {0x580,0x100,0x0c,8},{0x9d0,0x10,0x39,0},{0xa50,0x10,0x38,0},
        {0x840,0x100,0x40,8},{0x6c0,0x100,0x44,8}};
    for(unsigned i=0;i<sizeof ranges/sizeof ranges[0];i++){
        if(m<ranges[i].base||m>=ranges[i].base+ranges[i].bytes)continue;
        uint32_t slot=(m-ranges[i].base)/4;
        uint32_t row=ranges[i].row+(slot/16)*ranges[i].stride+(slot%16)/4;
        v.c[row][slot%4]=as_float(p);return true;
    }
    if(m>=0xa20&&m<0xa30){unsigned i=(m-0xa20)/4;v.vp_off[i]=v.c[0x3b][i]=as_float(p);return true;}
    if(m>=0xaf0&&m<0xb00){unsigned i=(m-0xaf0)/4;v.vp_scale[i]=v.c[0x3a][i]=as_float(p);return true;}
    return false;
}
static bool identity_dma(const Subchannel *s,unsigned i){
    return !(s->dma_mask&(1u<<i))||(s->dma[i].target==0&&s->dma[i].base==0&&s->dma[i].limit>=XR_RAM_BYTES-1);
}
static bool surface_context_supported(const Subchannel *s){
    return identity_dma(s,(NV097_SET_CONTEXT_DMA_COLOR-DMA_FIRST)/4)&&
           identity_dma(s,(NV097_SET_CONTEXT_DMA_ZETA-DMA_FIRST)/4);
}
static bool texture_address_supported(unsigned mode){return mode>=1&&mode<=4;}
static bool render_state_supported(const Subchannel *s){
    unsigned four=nv2a_wiiu_four_variant(&v);
    /* A point sprite can use T3 with or without an active T0. Validate its
     * independent descriptor here and let the HAL select the UV source. */
    bool point3=g.prim==NV_PRIM_POINTS&&v.shader_set&&(v.shader_prog&~1u)==0x8000;
    if(point3){
        const uint32_t *r=s->value+(NV_TEX_FIRST+0xc0)/4;
        Texture t;
        if(!nv2a_wiiu_four_texture(r,&t,0)||!addr(t.offset)||
           !xr_memory_access(mem,t.offset,(size_t)t.pitch*((t.color==0xc||t.color==0xe||t.color==0xf)?
              (t.height+3)/4:t.height),XR_ACCESS_READ))return false;
    }
    if(four){
        /* Stage zero is validated by emit/texture_span, including every mip. */
        for(unsigned stage=1;stage<nv2a_wiiu_units(four);stage++){
            Texture t;
            const uint32_t *r=s->value+(NV_TEX_FIRST+0x40*stage)/4;
            if(!nv2a_wiiu_four_texture(r,&t,stage==1&&v.shader_prog==0x61)||!addr(t.offset)||
               !xr_memory_access(mem,t.offset,t.face_stride?6u*t.face_stride:(size_t)t.pitch*((t.color==0xc||t.color==0xe||t.color==0xf)?(t.height+3)/4:t.height),XR_ACCESS_READ))return false;
        }
    }
    bool deferred=false;unsigned logged=0;
    bool program=(v.mode&3)==2;
    bool unlit=!program&&!s->value[0x314/4]&&!v.fog_enable;
    for(unsigned group=0;group<METHOD_WORDS/32;group++){
      uint32_t bits=s->deferred[group];
      if(program)bits&=~program_ignore[group];
      while(bits){
        unsigned bit=__builtin_clz(bits),i=group*32+bit;
        bits&=~(0x80000000u>>bit);
        uint32_t m=i*4;
        /* Unlit, explicit UV draws use the composite (already in screen
         * units). Model/view, projection and texgen planes are not applied
         * a second time. Enables for lighting, texgen and texture matrices
         * remain validated independently. */
        if(unlit){
            if(m==0x294||m==0x43c||(m>=0x440&&m<0x680)||
               (m>=0x840&&m<0x940)||(m>=0x9d0&&m<0x9e0)||
               (m>=0xa20&&m<0xa30)||(m>=0xa50&&m<0xa60)||
               (m>=0xaf0&&m<0xb00)||(m==0x9fc&&s->value[0x37c/4]!=0x1d00))continue;
        }
        /* Disabled stages cannot sample, and wrap/mirror/clamp-to-edge never use the
         * border color. Keep registers intact for later enabling. */
        if(m>=0x1b40&&m<0x1c00){
            unsigned stage=(m-0x1b00)/0x40;
            /* Binding a texture alone does not activate its shader stage. */
            if(v.shader_set&&!(v.shader_prog&(31u<<(stage*5))))continue;
            if(four||(point3&&stage==3)){
                unsigned reg=(m-0x1b00)%0x40;
                /* Independent project2D: offset/format/address/control/filter/rect and
                 * unused border color with wrap/mirror/clamp-edge. */
                /* Bump state persists across shader switches. Only bump
                 * sampling consumes it. Projective and cube stages ignore it. */
                unsigned mode=(v.shader_prog>>(stage*5))&31u;
                if(reg>=0x28&&(mode==1||mode==3||(stage==1&&v.shader_prog==0xc1)))continue;
                if(reg==0||reg==4||reg==8||reg==0xc||reg==0x10||reg==0x14||reg==0x1c||reg==0x24)continue;
            }
            if(!(s->value[(0x1b0c+stage*0x40)/4]&(1u<<30))&&
               !(v.shader_prog&(31u<<(stage*5))))continue;
        }
        if(m==0x310&&four&&((g.format&15)==3||(g.format&15)==8)&&s->value[i]<=1)continue;
        if(m==0x1b24&&texture_address_supported(g.tex.addr_u)&&texture_address_supported(g.tex.addr_v))continue;
        /* Polygon smoothing does not affect independent lines; line smoothing
         * does not affect polygons. GX2's single-sample line rasterizer provides
         * a coverage approximation for smooth lines (no fractional edge alpha).
         * Preserve the guest selector and explicitly diagnose the approximation. */
        if(m==0x324&&(g.prim==NV_PRIM_LINES||g.prim==NV_PRIM_POINTS)&&s->value[i]<=1)continue;
        if(m==NV097_SET_POINT_SIZE||m==NV097_SET_POINT_SMOOTH_ENABLE||
           m==NV097_SET_POINT_PARAMS_ENABLE||(m>=0xa30&&m<0xa50))continue;
        if(g.prim==NV_PRIM_POINTS&&(m==0x37c||m==0x9fc))continue;
        if(m==0x320&&s->value[i]<=1){
            if(g.prim==NV_PRIM_LINES&&!line_smooth_noted){
                line_smooth_noted=true;
                xr_telemetry_note("telemetry=nv2a_line_smooth_fallback samples=1");
            }
            continue;
        }
        /* Single-sample GX2 has no MSAA state when NV2A AA is disabled. */
        if(m==0x1d7c&&!(s->value[i]&1u))continue;
        /* Z/stencil occlusion enables hierarchical rejection optimizations,
         * not a separate depth comparison or write mask. With stencil off,
         * use GX2's ordinary depth test/write and alpha test, which implement
         * the fragment result independently of the NV2A optimization bits.
         * Stencil-enabled rendering remains explicitly unsupported. */
        if(m==0x1d84&&!v.stencil_enable)continue;
        /* Shadow/dot stage selectors do not affect ordinary stage-0 sample. */
        if((m==0x1e68||m==0x1e6c||m==0x1e74||m==0x1e78)&&
           (!(v.shader_prog&~1u)||four||point3))continue;
        /* An inclusive window enclosing the surface clip imposes no extra restriction. */
        if((m==0x2c0||m==0x2e0)&&!s->value[0x2b4/4]){
            uint32_t word=s->value[i],start=m==0x2c0?g.clip_x:g.clip_y,extent=m==0x2c0?g.clip_w:g.clip_h;
            if((word&0xffff)<=start&&(word>>16)>=start+extent)continue;
        }
        deferred=true;
        if(logged++<32)xr_telemetry_note("telemetry=nv2a_draw_deferred method=%04x data=%08x",4*i,s->value[i]);
      }
    }
    if(deferred)return false;
    /* GX2 currently substitutes white when there is no diffuse array.
     * Reject a nonwhite programmed constant rather than silently using white. */
    if(!program&&(inline_attr_mask&(1u<<3))&&!g.attr[3].size)
        for(unsigned i=0;i<4;i++)if(v.inl[3][i]!=1.f){
            xr_telemetry_note("telemetry=nv2a_draw_constant_diffuse component=%u value=%08x",i,as_word(v.inl[3][i]));
            return false;}
    /* The current backend consumes physical offsets, not nonidentity DMA
     * contexts. Keep those bindings, but do not render from the wrong RAM. */
    for(unsigned i=0;i<sizeof s->dma/sizeof s->dma[0];i++)
        if(i!=0&&i!=9&&i!=10&&!identity_dma(s,i)){
            xr_telemetry_note("telemetry=nv2a_draw_dma binding=%04x",DMA_FIRST+4*i);return false;}
    return true;
}
const struct nv2a_pb_gpu *nv2a_pb_gpu_state(void){return &g;}
const struct nv2a_pb_vsh *nv2a_pb_vsh_state(void){return &v;}
float nv2a_pb_point_size(void){
    /* NV097 uses unsigned 6.3 fixed point, with a one-pixel default. */
    unsigned raw=subs[kelvin_sub].value[NV097_SET_POINT_SIZE/4]&NV097_SET_POINT_SIZE_V_MAX;
    return raw<8?1.f:raw*(1.f/8.f);
}
int nv2a_pb_dither_enabled(void){return subs[kelvin_sub].value[0x310/4]!=0;}
const struct nv2a_pb_backend *nv2a_pb_get_backend(void){return backend;}
void nv2a_pb_set_backend(const struct nv2a_pb_backend *b){backend=b;}
static unsigned attr_bytes(VertexAttr a){if(!a.size)return 0;if(a.size>4)return 0;switch(a.type){case 0:return 4;case 2:return 4*a.size;case 4:return a.size;case 1:case 5:return 2*a.size;case 6:return a.size==1?4:0;default:return 0;}}
static float as_float(uint32_t u){float f;memcpy(&f,&u,4);return f;}
static uint32_t as_word(float f){uint32_t u;memcpy(&u,&f,4);return u;}
static bool addr(uint32_t a){return a<XR_RAM_BYTES||(a>=0x80000000u&&a<0x84000000u);}
static bool identity(void){for(unsigned i=0;i<4;i++)for(unsigned j=0;j<4;j++)if(matrix[i][j]!=(i==j?1.f:0.f))return false;return true;}
static bool transform(uint32_t *p,unsigned size){float q[4]={as_float(p[0]),as_float(p[1]),as_float(p[2]),size==4?as_float(p[3]):1.f},o[4]={0};
    for(unsigned i=0;i<4;i++)for(unsigned j=0;j<4;j++)o[i]+=matrix[i][j]*q[j];
    /* GX2 reconstructs clip coordinates from screen XYZ and reciprocal W.
     * Keep vertices behind the eye for hardware polygon clipping. */
    if(!isfinite(o[3]))return false;
    if(fabsf(o[3])<1e-8f)o[3]=copysignf(1e-8f,o[3]);
    for(unsigned i=0;i<3;i++){float t=o[i]/o[3];if(!isfinite(t))return false;p[i]=as_word(t);}if(size==4)p[3]=as_word(1.f/o[3]);return true;}
static unsigned font_bpp(uint32_t f){switch(f){
    case 0x00:case 0x13:case 0x19:case 0x1f:return 1;
    case 0x28:case 0x02:case 0x04:case 0x05:case 0x1a:case 0x10:case 0x11:case 0x1d:case 0x20:return 2;
    default:return 0;}}
static bool texture_span(unsigned levels){uint32_t w=g.tex.width,h=g.tex.height;if(!w||!h||w>4096||h>4096)return false;
    uint64_t row,rows=h;if(g.tex.color==6||g.tex.color==7||g.tex.color==0x12||g.tex.color==0x1e){row=(uint64_t)w*4;if(g.tex.color==0x12||g.tex.color==0x1e){if(g.tex.pitch<row)return false;row=g.tex.pitch;}}
    else if(font_bpp(g.tex.color)){row=(uint64_t)w*font_bpp(g.tex.color);if(!nv2a_tex_size_from_format(g.tex.color)){if(g.tex.pitch<row)return false;row=g.tex.pitch;}}
    else if(g.tex.color==0x0b){row=w;if(!g.tex.palette||!g.tex.pal_len||!xr_memory_access(mem,g.tex.palette,g.tex.pal_len*4u,XR_ACCESS_READ))return false;}
    else if(g.tex.color==0x24||g.tex.color==0x25){row=((uint64_t)w+1)/2*4;if(g.tex.pitch<row)return false;row=g.tex.pitch;}
    else if(g.tex.color==12||g.tex.color==14||g.tex.color==15){row=((w+3)/4)*(g.tex.color==12?8u:16u);rows=(h+3)/4;}else return false;
    uint64_t bytes=row*rows;
    if(levels>1){
        bool bc=g.tex.color==12||g.tex.color==14||g.tex.color==15;
        if(!bc&&g.tex.color!=0xb&&!nv2a_tex_size_from_format(g.tex.color))return false;
        unsigned bpp=(unsigned)(row/w);
        for(unsigned i=1;i<levels;i++){
            if(w==1&&h==1)return false;
            w=w>1?w/2:1;h=h>1?h/2:1;
            bytes+=!bc?(uint64_t)w*h*bpp:(uint64_t)((w+3)/4)*((h+3)/4)*(g.tex.color==12?8u:16u);
        }
    }
    return bytes<=XR_RAM_BYTES&&xr_ram_read_span(mem,g.tex.offset,(size_t)bytes)!=NULL;
}
/* One checked span per enabled stream. Sparse buffers with inaccessible
 * gaps use the original individual reads, never a relaxed permission. */
static const uint8_t *streams[16];
static unsigned stream_first;
/* Only contiguous, previously validated spans take this route.
 * Use constant-size loads so GCC can emit lwbrx even on unaligned data. */
static inline uint32_t stream_word(const uint8_t *p){
    uint32_t v;
    memcpy(&v,p,sizeof v);
    return __builtin_bswap32(v);
}
/* The span excludes padding after the last element, including UBYTE3
 * and SHORT1. Never round a DMA read up to a whole word. */
static inline void unpack_words(const uint8_t *src,unsigned n,uint32_t *out){
    unsigned k=0;
    for(;k+4<=n;k+=4)out[k/4]=stream_word(src+k);
    if(k<n){
        uint32_t tail=src[k];
        if(n-k>1)tail|=(uint32_t)src[k+1]<<8;
        if(n-k>2)tail|=(uint32_t)src[k+2]<<16;
        out[k/4]=tail;
    }
}
static const uint8_t *stream_element(const VertexAttr *a,unsigned idx,unsigned n){
    uint64_t p=(uint64_t)a->offset+(uint64_t)idx*a->stride;
    if(p>UINT32_MAX||!addr((uint32_t)p))return NULL;
    return xr_ram_read_span(mem,(uint32_t)p,n);
}
/* Compute index bounds once, validate every page of each stream once.
 * Sparse indices can legally skip unmapped pages. In that case check
 * exactly the referenced elements without touching the holes. */
/* The direct path builds bounds and the GX2 remap in one pass over
 * the guest U16s. Keep the original IDs for sparse/irregular fallback. */
typedef struct {
    unsigned low,high,unique;
    uint16_t ordered[XR_INDEX_LIMIT],dense[XR_INDEX_LIMIT];
} IndexedMesh;
static uint32_t mesh_slots[65536],mesh_tag;
static unsigned indexed_calls,indexed_indices,indexed_unique,indexed_streams,extended_streams;
static uint32_t next_tag(void){
    mesh_tag+=0x10000u;
    if(!mesh_tag){memset(mesh_slots,0,sizeof mesh_slots);mesh_tag=0x10000u;}
    return mesh_tag;
}
static inline void mesh_index(IndexedMesh *mesh,unsigned i,unsigned index,uint32_t tag){
    g.idx[i]=index;
    uint32_t entry=mesh_slots[index];
    if((entry&0xffff0000u)!=tag){
        if(index<mesh->low)mesh->low=index;
        if(index>mesh->high)mesh->high=index;
        entry=mesh_slots[index]=tag|mesh->unique;
        mesh->ordered[mesh->unique++]=index;
    }
    mesh->dense[i]=(uint16_t)entry;
}
static void map_indices(const XrIndexedDraw *draw,IndexedMesh *mesh){
    mesh->low=65535;mesh->high=mesh->unique=0;
    uint32_t tag=next_tag();
    unsigned i=0;
    for(unsigned r=0;r<draw->runs;r++){
        const uint8_t *p=draw->pairs[r];
        for(unsigned j=0;j<draw->lengths[r];j++,i+=2){
            uint32_t pair=stream_word(p+4*j);
            mesh_index(mesh,i,pair&65535u,tag);
            mesh_index(mesh,i+1,pair>>16,tag);
        }
    }
    if(draw->indices&1)mesh_index(mesh,i,draw->odd,tag);
}
/* Rigid, reflected and deformed passes often share topology but never
 * share evaluated vertices. Store only the source IDs and dense mapping.
 * PFIFO serialization protects these slots. The compact program path
 * borrows the ordered IDs and remap until synchronous HAL submission.
 * Flat shading uses scratch remaps, never a borrowed cache entry. */
static IndexedMesh *map_atomic(const XrIndexedDraw *draw,IndexedMesh *mesh){
    typedef struct {unsigned count,odd; IndexedMesh ids;uint16_t original[XR_INDEX_LIMIT],native[XR_INDEX_LIMIT];} Topology;
    /* Isolate animated passes from the world working set. Two ways per
     * world bucket prevent neighboring strips with identical endpoints
     * from evicting one another. All entries own their source bytes. */
    static Topology cache[128+256];
    static uint8_t victim[128];
    static unsigned hits,misses;
    unsigned n=draw->indices;
    if(draw->runs!=1||n<24||n>XR_INDEX_LIMIT){map_indices(draw,mesh);return mesh;}
    unsigned bytes=(n&~1u)*2;
    const uint8_t *p=draw->pairs[0];
    unsigned key=(stream_word(p)^stream_word(p+bytes-4)^(n*31u)) * 2654435761u;
    bool world=v.shader_prog!=0x61;
    if(world)key^=stream_word(p+(bytes/8)*4)*2246822519u;
    unsigned bucket=key>>25;
    Topology *pair=cache+(world?128+2*bucket:bucket);
    Topology *t=NULL;
    for(unsigned way=0;way<1u+world;way++){
        Topology *slot=pair+way;
        if(slot->count==n&&slot->odd==draw->odd&&!memcmp(slot->original,p,bytes)){
            t=slot;
            if(world)victim[bucket]=way^1;
            break;
        }
    }
    if(t){
        memcpy(g.idx,t->native,2*n);
        hits++;
    }else{
        t=pair;
        if(world){t+=victim[bucket];victim[bucket]^=1;}
        map_indices(draw,&t->ids);
        memcpy(t->original,p,bytes);
        memcpy(t->native,g.idx,2*n);
        t->count=n;t->odd=draw->odd;misses++;
    }
    if(!((hits+misses)&16383u))
        xr_telemetry_note("telemetry=gx2_topology hits=%u misses=%u",hits,misses);
    return &t->ids;
}
static bool prepare_streams(const VertexAttr *attrs,const IndexedMesh *mesh){
    unsigned low=65535,high=0;
    if(!g.idx_count)return false;
    if(mesh){low=mesh->low;high=mesh->high;}
    else for(unsigned i=0;i<g.idx_count;i++){
        unsigned k=g.idx[i];
        if(k<low)low=k;
        if(k>high)high=k;
    }
    stream_first=low;
    for(unsigned j=0;j<16;j++)if(attrs[j].size){
        const VertexAttr *a=&attrs[j];
        unsigned bytes=attr_bytes(*a);
        uint64_t begin=(uint64_t)a->offset+(uint64_t)low*a->stride;
        uint64_t end=(uint64_t)a->offset+(uint64_t)high*a->stride+bytes;
        if(!bytes||end>UINT32_MAX||!addr(begin)||!addr(end-1))return false;
        streams[j]=xr_ram_read_span(mem,(uint32_t)begin,(size_t)(end-begin));
        if(!streams[j])for(unsigned i=0;i<g.idx_count;i++)
            if(!stream_element(a,g.idx[i],bytes))return false;
    }
    return true;
}
static inline bool stream_float(const uint8_t *p,float *out){
    uint32_t word=stream_word(p);
    if((word&0x7f800000u)==0x7f800000u)return false;
    memcpy(out,&word,4);
    return true;
}
static float unorm8[256];
/* Built once when the channel opens. Keep the asymmetric signed extrema
 * of the scalar decoder. CMP11 is shared by X and Y. */
static float cmp11[2048],cmp10[1024];
static inline void stream_normal(uint32_t w,float o[4]){
    o[0]=cmp11[w&2047];o[1]=cmp11[(w>>11)&2047];
    o[2]=cmp10[w>>22];o[3]=1.f;
}
static void prepare_components(void){
    rgba_bound=particle_batch=false;
    particle_draws=0;
    for(unsigned i=0;i<METHOD_WORDS;i++){
        unsigned m=i*4;
        if(((m>=0x440&&m<0x7c0)||(m>=0x840&&m<0x940)||
            (m>=0x9d0&&m<0x9e0)||(m>=0xa20&&m<0xa30)||(m>=0xa50&&m<0xa60)||(m>=0xaf0&&m<0xb00)||
            m==0x294||m==0x43c||m==0x9fc||m==0x37c))
            program_ignore[i/32]|=0x80000000u>>(i&31);
    }
    for(unsigned k=0;k<256;k++)unorm8[k]=k/255.f;
    for(unsigned k=0;k<2048;k++){
        float v[4];
        nv2a_cmp_decode(k|(k<<22),v);
        cmp11[k]=v[0];
        if(k<1024)cmp10[k]=v[2];
    }
}
static bool program_input(const VertexAttr *a,unsigned idx,const uint32_t *inl,const uint8_t *base,float o[4]){
    if(base&&!inl){
        const uint8_t *src=base+(idx-stream_first)*a->stride;
        if(a->type==2){
            if(a->size<4)o[3]=1.f;
            if(a->size<3)o[2]=0.f;
            if(a->size<2)o[1]=0.f;
            return stream_float(src,o) &&
                   (a->size<2||stream_float(src+4,o+1)) &&
                   (a->size<3||stream_float(src+8,o+2)) &&
                   (a->size<4||stream_float(src+12,o+3));
        }
        if(a->type==0||(a->type==4&&a->size==4)){
            unsigned r=a->type==0?2:0;
            o[0]=unorm8[src[r]];o[1]=unorm8[src[1]];
            o[2]=unorm8[src[2-r]];o[3]=unorm8[src[3]];
            return true;
        }
        if(a->type==6){
            o[3]=1.f;
            stream_normal(stream_word(src),o);
            return true;
        }
    }
    unsigned n=attr_bytes(*a);
    uint64_t off=(uint64_t)a->offset+(uint64_t)idx*a->stride;
    uint32_t w[4]={0};
    o[0]=o[1]=o[2]=0;o[3]=1;
    if(!n||off>UINT32_MAX)return false;
    if(inl){if(off+n>4ull*g.inline_count||(off&3))return false;memcpy(w,inl+off/4,(n+3)&~3u);}
    else{
        const uint8_t *src=base?base+(idx-stream_first)*a->stride:stream_element(a,idx,n);
        if(!src)return false;
        unpack_words(src,n,w);
    }
    if(a->type==6){stream_normal(w[0],o);return true;}
    if(a->type==0){o[0]=unorm8[(w[0]>>16)&255];o[1]=unorm8[(w[0]>>8)&255];o[2]=unorm8[w[0]&255];o[3]=unorm8[w[0]>>24];}
    else for(unsigned k=0;k<a->size;k++){
        if(a->type==2)o[k]=as_float(w[k]);
        else if(a->type==4)o[k]=unorm8[(w[0]>>(k*8))&255];
        else{int16_t t=(int16_t)(w[k/2]>>(16*(k%2)));o[k]=a->type==1?fmaxf(-1.f,t/32767.f):t;}
        if(!isfinite(o[k]))return false;
    }
    return true;
}
/* Execute the actual uploaded vertex program, converting its output to the
 * screen-space ABI consumed by GX2. Do not infer a shader from its inputs. */
/* Optional backend extension. Other sinks still receive screen coordinates. */
extern bool hal_xr_matrix_ready(const struct nv2a_pb_backend *) __attribute__((weak));
extern void hal_xr_material_draw(const struct nv2a_pb_draw *,const float [4][4],
                                 const float *,const float *,bool,bool) __attribute__((weak));
extern bool hal_xr_guest_fetch_ready(unsigned) __attribute__((weak));
extern const void *hal_xr_mesh_candidate(unsigned,unsigned,unsigned,const uint16_t *,unsigned) __attribute__((weak));
extern uint32_t *hal_xr_stream32_reserve(unsigned,unsigned) __attribute__((weak));
extern uint32_t *hal_xr_stream80_reserve(unsigned,unsigned) __attribute__((weak));
extern bool hal_xr_stream32_ready(const struct nv2a_pb_backend *) __attribute__((weak));
extern void hal_xr_stream32_draw(const struct nv2a_pb_draw *,const float [4][4],
                                 const float *,const float *,const float [12][4]) __attribute__((weak));
extern void hal_xr_indexed_draw(const struct nv2a_pb_draw *,const float [4][4],
                                 const float *,const float *,const float [12][4]) __attribute__((weak));
extern bool hal_xr_skin_ready(const struct nv2a_pb_backend *) __attribute__((weak));
extern void hal_xr_indexed_skin_draw(const struct nv2a_pb_draw *,const float [4][4],
                             const float *,const float *,const float [12][4]) __attribute__((weak));
extern void hal_xr_skin_draw(const struct nv2a_pb_draw *,const float [4][4],
                             const float *,const float *,const float [12][4]) __attribute__((weak));
static bool stream32_params(const XrMatrixPlan *m,bool fog,float k[12][4]){
    if((!xr_vsh_extended(m)&&!xr_vsh_stream_allowed(m,v.shader_prog))||!hal_xr_stream32_ready||!hal_xr_stream32_draw||
       !hal_xr_stream32_ready(backend))return false;
    memcpy(k,m->effects,sizeof m->effects);
    xr_vsh_stream_modifiers(m,k);
    if(m->fog)memcpy(k[9],m->rows[2],16);else memset(k[9],0,16);
    k[10][0]=fog?v.fog_param[0]:0.f;k[10][1]=fog?v.fog_param[1]:0.f;
    memcpy(k[10]+2,m->uv_add,8);
    k[11][0]=(float)m->light;k[11][1]=m->fog?m->fog_max:0.f;
    k[11][2]=0.f;k[11][3]=-1.f;
    if(fog){
        uint32_t mode,absolute,edge;
        if(!nv2a_fog_mode(v.fog_mode,&mode,&absolute,&edge))return false;
        k[11][2]=(float)absolute;k[11][3]=(float)mode;
    }
    /* Bound intermediate products before deferring them to the shader. */
    for(unsigned i=0;i<12;i++)for(unsigned j=0;j<4;j++)
        if(!(fabsf(k[i][j])<0x1p30f))return false;
    for(unsigned i=0;i<4;i++){
        if(!(fabsf(m->scale[i])<0x1p30f&&fabsf(m->offset[i])<0x1p30f))return false;
        for(unsigned j=0;j<4;j++)if(!(fabsf(m->rows[i][j])<0x1p30f))return false;
    }
    return true;
}
static inline float saturate_color(float x){return x>0.f?(x<1.f?x:1.f):0.f;}
/* Both fetch paths feed the same lowering rules and 20-word ABI.
 * Write each lane once. Packed byte colors already lie in [0,1]. */
static inline __attribute__((always_inline)) bool matrix_output(
        const XrMatrixPlan *m,const float input[16][4],const float *fog,
        bool normalized,bool cube,uint32_t *dst){
    memcpy(dst,input[0],16);
    if(m->light){
        float t1[3],d0[4];
        xr_vsh_light(m,input,d0,t1);
        memcpy(dst+4,d0,16);
        if(cube)memcpy(dst+10,t1,12);
    }else if(m->color){
        if(m->twice)for(unsigned k=0;k<4;k++)dst[4+k]=as_word(saturate_color(input[3][k]*2.f));
        else if(normalized)memcpy(dst+4,input[3],16);
        else for(unsigned k=0;k<4;k++)dst[4+k]=as_word(saturate_color(input[3][k]));
    }else{
        dst[4]=dst[5]=dst[6]=0;
        dst[7]=as_word(1.f);
    }
    if(m->uv){
        float u=input[9][0]+m->uv_add[0],t=input[9][1]+m->uv_add[1];
        if(!isfinite(u)||!isfinite(t))return false;
        dst[8]=as_word(u);dst[9]=as_word(t);
    }else dst[8]=dst[9]=0;
    if(!cube){
        if(m->project_uv1){
            float u=(input[0][2]+m->uv1_offset)*m->uv1_scale;
            float t=(input[0][0]+m->uv1_offset)*m->uv1_scale;
            if(!isfinite(u)||!isfinite(t))return false;
            dst[10]=as_word(u);dst[11]=as_word(t);
        }else dst[10]=dst[11]=0;
        dst[12]=0;
    }
    dst[13]=dst[14]=dst[15]=0;
    if(fog){
        memcpy(dst+16,fog,12);
        float f=xr_vsh_fog(m,input[0],v.fog_mode,v.fog_param[0],v.fog_param[1]);
        if(!isfinite(f))return false;
        dst[19]=as_word(f);
    }else{
        dst[16]=dst[17]=dst[18]=0;
        dst[19]=as_word(1.f);
    }
    return true;
}

/* The lowering pass recognizes only V0, V2, V3 and V9. Require exactly
 * the corresponding checked RAM streams here. Inline data, protected
 * holes, constant attributes and unusual formats keep program_input(). */
static bool matrix_stream_layout(const struct nv2a_pb_draw *d,unsigned inputs,
                                 const XrMatrixPlan *m){
    const VertexAttr *a=d->attr;
    bool normals=m->light&&m->light!=XR_LIGHT_CONSTANT;
    unsigned expected=1u|(normals?4u:0)|(m->color?8u:0)|(m->uv?512u:0);
    return !d->inline_data&&inputs==expected&&
           streams[0]&&a[0].type==2&&a[0].size==3&&
           (!normals||(streams[2]&&a[2].type==6&&a[2].size==1))&&
           (!m->color||(streams[3]&&(a[3].type==0||a[3].type==4)&&a[3].size==4))&&
           (!m->uv||(streams[9]&&a[9].type==2&&a[9].size==2));
}

/* Common lowered array path. Decode each unique input directly in draw
 * order. Keep the validated addresses relative to the minimum index so
 * even a nonzero first element requires no pointer before the span. */
static __attribute__((noinline)) unsigned matrix_stream_batch(
        const struct nv2a_pb_draw *d,const XrMatrixPlan *m,const float fog[3],
        uint16_t *remap,bool raw,uint32_t *restrict output,const IndexedMesh *mesh){
    /* A tagged dense slot is one load on a cache hit. Never follow a
     * previous draw's index through two dependent reads. On generation
     * wrap, clear tags before reusing the first nonzero generation. */
    uint32_t tag=mesh?0:next_tag();
    const VertexAttr *a=d->attr;
    const uint8_t *pos=streams[0],*normal=m->light&&m->light!=XR_LIGHT_CONSTANT?streams[2]:NULL;
    const uint8_t *color=m->color?streams[3]:NULL,*uv=m->uv?streams[9]:NULL;
    const unsigned red=a[3].type==0?2u:0u;
    const unsigned ps=a[0].stride,ns=a[2].stride,cs=a[3].stride,ts=a[9].stride;
    const unsigned low=stream_first;
    const bool cube=v.shader_prog==0x61;
    unsigned unique=0;
    float input[16][4];
    /* Quadratic lighting consumes normal.w as well as position.w. */
    input[0][3]=input[2][3]=1.f;
    const unsigned n=mesh?mesh->unique:d->idx_count;
    for(unsigned i=0;i<n;i++){
        unsigned index=mesh?mesh->ordered[i]:d->idx[i];
        if(!mesh){
            uint32_t cached=mesh_slots[index];
            if((cached&0xffff0000u)==tag){
                remap[i]=(uint16_t)cached;
                continue;
            }
            mesh_slots[index]=tag|unique;
            remap[i]=unique;
        }
        uint32_t *dst=output+(raw?8:20)*unique++;
        unsigned j=index-low;
        const uint8_t *p=pos+j*ps;
        if(raw){
            if(!xr_stream32_pack(dst,p,color?color+j*cs:NULL,
                   normal?normal+j*ns:NULL,uv?uv+j*ts:NULL,fog?v.fog_color:0))return 0;
            continue;
        }
        uint32_t px=stream_word(p),py=stream_word(p+4),pz=stream_word(p+8);
        if(__builtin_expect(((px&0x7f800000u)==0x7f800000u)|
                            ((py&0x7f800000u)==0x7f800000u)|
                            ((pz&0x7f800000u)==0x7f800000u),0))return 0;
        memcpy(input[0],&px,4);memcpy(input[0]+1,&py,4);memcpy(input[0]+2,&pz,4);
        if(color){
            const uint8_t *c=color+j*cs;
            input[3][0]=unorm8[c[red]];input[3][1]=unorm8[c[1]];
            input[3][2]=unorm8[c[2-red]];input[3][3]=unorm8[c[3]];
        }
        if(normal)stream_normal(stream_word(normal+j*ns),input[2]);
        if(uv){
            const uint8_t *t=uv+j*ts;
            uint32_t u=stream_word(t),w=stream_word(t+4);
            if(__builtin_expect(((u&0x7f800000u)==0x7f800000u)|
                                ((w&0x7f800000u)==0x7f800000u),0))return 0;
            memcpy(input[9],&u,4);memcpy(input[9]+1,&w,4);
        }
        if(!matrix_output(m,input,fog,true,cube,dst))return 0;
    }
    return unique;
}

static bool program_batch(struct nv2a_pb_draw *d,VertexAttr attrs[16],bool flat,bool first,
                          XrMatrixPlan *matrix,bool *accelerated,bool *raw,float params[12][4],IndexedMesh *mesh){
    const XrVshProgram *plan=xr_vsh_prepare(v.prog,v.start);
    bool final=plan!=NULL;
    if(!final||d->idx_count>65536){xr_telemetry_note("telemetry=nv2a_vsh_failure reason=program_bounds final=%u count=%u",final,d->idx_count);return false;}
    *accelerated=hal_xr_matrix_ready&&hal_xr_material_draw&&hal_xr_matrix_ready(backend)&&
                 (v.shader_prog<=1||v.shader_prog==0x21||v.shader_prog==0x61)&&xr_vsh_lower(plan,v.c,matrix);
    const bool interpolate_fog=v.fog_enable&&(v.rc_fcw0==0x130c0300||v.rc_fcw0==0x13000300);

    /* Glass and cutouts need the guest reflection vector at the
     * cube face boundary. Opaque body geometry retains the GPU palette. */
    if(*accelerated&&(xr_vsh_cube_exact(v.shader_prog,g.blend_enable,v.atest_enable)||
        (matrix->light&&flat)||
        (v.shader_prog==0x61&&matrix->light!=XR_LIGHT_CUBE))) *accelerated=false;
    /* No flat/provoking-color emulation or projective UV substitution
     * on the full-precision skinned mesh path. A missing shader simply
     * retains the exact CPU evaluator. */
    if(*accelerated&&xr_vsh_extended(matrix)&&
       (((matrix->skinned||matrix->light==XR_LIGHT_CUBE)&&((v.shader_prog!=0x61&&v.shader_prog!=1)||interpolate_fog))||
        !hal_xr_skin_draw||!hal_xr_skin_ready||!hal_xr_skin_ready(backend)||
        !stream32_params(matrix,interpolate_fog,params)))*accelerated=false;
    /* Constant writes are disabled. Memoize pure shader invocations only
     * within this draw. Preserve per-corner results for flat shading. */
    static uint16_t previous[65536],scratch[65536];
    uint16_t *remap=mesh&&!flat?mesh->dense:scratch;
    unsigned unique=0,enabled[16],count=0;
    const bool compact=!flat;
    /* A single PROJECT2D stage owns the otherwise unused T1 pair.
     * Export oT0.zw only for a program that actually supplies Q. */
    uint64_t batch_start=OSGetSystemTime(),interp_ticks=0;
    float fog_rgb[3]={0};
    if(interpolate_fog)for(unsigned j=0;j<3;j++)fog_rgb[j]=unorm8[(v.fog_color>>(8*j))&255];
    bool projective=false;
    const float *fog=interpolate_fog?fog_rgb:NULL;
    unsigned inputs=xr_vsh_inputs(plan);
    uint32_t *direct=NULL;
    /* For matching declarations, fetch the original CMP rather than
     * materialising a 20-float effect record. Scroll, skin and glass
     * still need UV1 or a full precision palette. */
    const bool stream=*accelerated&&compact&&matrix_stream_layout(d,inputs,matrix)&&
        (!xr_vsh_extended(matrix)||xr_vsh_stream_allowed(matrix,v.shader_prog));
    unsigned layout_id=0;
    bool rgba=stream&&matrix->color&&d->attr[3].type==4;
    /* Extended draws already validated and populated this exact block
     * during palette lowering. Reuse the 48 uniform lanes and their
     * bounds checks instead of rebuilding them for the fetch path. */
    const bool packed=stream&&(xr_vsh_extended(matrix)||
                                stream32_params(matrix,interpolate_fog,params));
    if(immediate&&particle_batch&&compact&&d->prim==8&&inputs==0x209&&
       *accelerated&&matrix->color&&matrix->uv&&!matrix->light&&
       hal_xr_stream32_reserve&&stream32_params(matrix,interpolate_fog,params)){
        unsigned n=d->idx_count;
        uint32_t *out=hal_xr_stream32_reserve(n,n/4*6);
        if(out){
            unsigned i=0;
            for(;i<n;i++){
                const uint32_t *src=d->inline_buf+i*IMM_WORDS;
                if(!xr_stream32_particle(out+i*8,src,src+9*4,expansion.color[i],
                                         fog?v.fog_color:0,false))break;
            }
            if(i==n){
                *raw=rgba=true;direct=out;unique=n;remap=g.idx;
                if(++particle_draws==1||!(particle_draws&1023u))
                    xr_telemetry_note("telemetry=gx2_particles draws=%u vertices=%u stride=32",particle_draws,n);
            }
        }
    }
    if(immediate&&d->prim==8&&d->idx_count>imm_high_water){
        xr_telemetry_note("telemetry=gx2_particle_layout inputs=%04x flat=%u matrix=%u light=%u color=%u uv=%u packed=%u",
                          inputs,flat,*accelerated,*accelerated?matrix->light:0,
                          *accelerated&&matrix->color,*accelerated&&matrix->uv,*raw);
    }
    if(packed&&hal_xr_stream32_reserve){
        unsigned n=d->idx_count;
        unsigned ic=d->prim==8?n/4*6:d->prim==7&&n>=3?(n-2)*3:n;
        if(mesh){
                const VertexAttr *a=d->attr;
                const XrIndexedPlanes planes={
                    streams[0],matrix->color?streams[3]:NULL,
                    matrix->light&&matrix->light!=XR_LIGHT_CONSTANT?streams[2]:NULL,matrix->uv?streams[9]:NULL,
                    a[0].stride,a[3].stride,a[2].stride,a[9].stride,
                    fog?v.fog_color:0
                };
                unsigned fmt=xr_xbox_layout(&planes);
                if(fmt&&(!hal_xr_guest_fetch_ready||!hal_xr_guest_fetch_ready((fmt<<1)|rgba)))fmt=0;
                const uint8_t *candidate=NULL;
                if(mesh->unique>=192&&!g.blend_enable&&v.shader_prog!=0x61&&hal_xr_mesh_candidate){
                    unsigned hash=xr_fetch_key(&planes,mesh->ordered,mesh->low,mesh->unique,ic);
                    candidate=hal_xr_mesh_candidate(hash,mesh->unique,ic,mesh->dense,fmt);
                }
                if(candidate&&xr_xbox_matches(candidate,&planes,mesh->ordered,mesh->low,mesh->unique,fmt)){
                    /* No arena reservation, endian pass or guest pointer
                     * publication. From here to the HAL the data is read-only. */
                    direct=(uint32_t *)candidate;
                    layout_id=fmt;unique=mesh->unique;indexed_streams++;
                }else if((direct=hal_xr_stream32_reserve(mesh->unique,ic))&&
                         (fmt?xr_xbox_snapshot(direct,&planes,mesh->ordered,mesh->low,mesh->unique,fmt):
                       xr_stream32_gather(direct,&planes,mesh->ordered,mesh->low,mesh->unique))){
                    layout_id=fmt;
                    unique=mesh->unique;
                    indexed_streams++;
                }
        }else if((direct=hal_xr_stream32_reserve(n,ic))){
            unique=matrix_stream_batch(d,matrix,fog,remap,true,direct,NULL);
        }
        *raw=unique!=0;
    }
    if(!unique&&!reserve_program(&program_vertices,&program_capacity,d->idx_count))return false;
    if(!unique&&*accelerated&&xr_vsh_extended(matrix))direct=NULL;
    if(stream&&!unique&&!direct&&(packed||!xr_vsh_extended(matrix))){
        *raw=packed;
        unique=matrix_stream_batch(d,matrix,fog,remap,*raw,program_vertices,mesh);
        if(!unique)*raw=false;
    }
    /* A nonfinite value retries scalar decoding for its exact diagnostic.
     * No remap is published before the complete batch succeeds. */
    float input[16][4];
retry_program:
    if(!unique){
        memcpy(input,v.inl,sizeof input);
        for(unsigned k=0;k<16;k++)if((inputs&(1u<<k))&&d->attr[k].size)enabled[count++]=k;
    }
    /* Indexed geometry already owns both a dense remap and first-use
     * order. Gather extended vertices once per ID into the actual CPU1
     * arena. A failed conversion leaves the uncommitted preview unused
     * and replays the complete draw through the interpreter below. */
    if(!unique&&mesh&&!d->inline_data&&compact&&*accelerated&&xr_vsh_extended(matrix)){
        uint32_t *slice=hal_xr_stream80_reserve?
            hal_xr_stream80_reserve(mesh->unique,d->idx_count):NULL;
        uint32_t *base=slice?slice:program_vertices;
        for(unsigned i=0;i<mesh->unique;i++){
            unsigned index=mesh->ordered[i];
            for(unsigned j=0;j<count;j++){
                unsigned k=enabled[j];
                if(!program_input(&d->attr[k],index,NULL,streams[k],input[k])){
                    xr_telemetry_note("telemetry=nv2a_vsh_failure reason=input vertex=%u attr=%u",i,k);
                    return false;
                }
            }
            bool ok=(matrix->skinned||matrix->light==XR_LIGHT_CUBE)?xr_vsh_skin_pack(matrix,v.c,input,base+20*i):
                                      xr_vsh_effect_pack(matrix,input,fog,base+20*i);
            if(!ok){
                *accelerated=false;count=0;
                goto retry_program;
            }
        }
        unique=mesh->unique;
        if(slice){
            direct=slice;
            if(++extended_streams==1||!(extended_streams&16383u))
                xr_telemetry_note("telemetry=gx2_stream80 direct=%u vertices=%u",extended_streams,unique);
        }
    }
    /* Native vehicle passes already have first-use order and the exact
     * dense remap, including on retry after a skin palette miss. */
    /* Non-mesh streams discover unique IDs as they go. Reserve an upper
     * bound without committing it. Only triangle lists/strips keep the
     * original index count through topology conversion. */
    if(!unique&&!mesh&&compact&&*accelerated&&xr_vsh_extended(matrix)&&
       hal_xr_stream80_reserve&&(d->prim==5||d->prim==6))
        direct=hal_xr_stream80_reserve(d->idx_count,d->idx_count);
    const bool ordered=compact&&mesh;
    if(!unique)for(unsigned i=0;i<(ordered?mesh->unique:d->idx_count);i++){
        unsigned index,dst_index;
        if(ordered){
            index=mesh->ordered[i];
            dst_index=unique++;
        }else{
            index=d->idx[i];
            unsigned prior=previous[index];
            if(prior<i&&d->idx[prior]==index){
                remap[i]=remap[prior];
                if(!compact)memcpy(program_vertices+20*i,program_vertices+20*prior,80);
                continue;
            }
            previous[index]=i;
            dst_index=remap[i]=compact?unique++:i;
        }
        Nv2aVshOut out;
        for(unsigned slot=0;slot<count;slot++){
            unsigned k=enabled[slot];
            if(!program_input(&d->attr[k],index,d->inline_data?d->inline_buf:NULL,streams[k],input[k])){
                xr_telemetry_note("telemetry=nv2a_vsh_failure reason=input vertex=%u attr=%u",i,k);
                return false;
            }
        }
        if(*accelerated&&xr_vsh_extended(matrix)){
            uint32_t *dst=(direct?direct:program_vertices)+20*dst_index;
            bool ok=(matrix->skinned||matrix->light==XR_LIGHT_CUBE)?xr_vsh_skin_pack(matrix,v.c,input,dst):
                                      xr_vsh_effect_pack(matrix,input,fog,dst);
            if(!ok){
                direct=NULL;*accelerated=false;unique=0;count=0;
                goto retry_program;
            }
            continue;
        }
        if(*accelerated){
            if(!matrix_output(matrix,input,fog,false,v.shader_prog==0x61,
                              program_vertices+20*dst_index))return false;
            continue;
        }
        uint64_t eval_start=OSGetSystemTime();
        xr_vsh_eval(plan,v.c,input,&out);
        interp_ticks+=OSGetSystemTime()-eval_start;
        float *p=out.o[NV2A_VSH_O_POS],*col=out.o[NV2A_VSH_O_D0],*uv=out.o[NV2A_VSH_O_T0];
        /* Keep signed reciprocal W for GX2 homogeneous clipping. One vertex
         * behind the eye must not invalidate the entire primitive stream. */
        if(!out.ok||!isfinite(p[3])){xr_telemetry_note("telemetry=nv2a_vsh_failure reason=position vertex=%u ok=%u w=%08x",i,out.ok,as_word(p[3]));return false;}
        float data[20]={p[0],p[1],p[2],p[3]?1.f/p[3]:1.f,
            saturate_color(col[0]),saturate_color(col[1]),
            saturate_color(col[2]),saturate_color(col[3]),uv[0],uv[1]};
        for(unsigned t=1;t<4;t++){data[8+t*2]=out.o[NV2A_VSH_O_T0+t][0];data[9+t*2]=out.o[NV2A_VSH_O_T0+t][1];}
        for(unsigned k=0;k<4;k++)data[16+k]=saturate_color(out.o[NV2A_VSH_O_D1][k]);
        /* The supported fog variants do not consume secondary color. Carry the
         * ABGR fog constant and the per-vertex oFog factor in that varying. */
        if(interpolate_fog){
            memcpy(data+16,fog_rgb,sizeof fog_rgb);
            data[19]=nv2a_fog_factor(1,v.fog_mode,v.fog_param[0],v.fog_param[1],out.o[NV2A_VSH_O_FOG][0]);
        }
        /* T0 passthrough consumes all four lanes, including z for alpha. */
        if(v.shader_prog==1){
            data[10]=uv[2];data[11]=uv[3];
            if(uv[3]!=1.f)projective=true;
        }
        if(v.shader_prog==4){data[10]=uv[2];data[11]=uv[3];}
        /* Cube mode uses T1.xyz. Transport Z in the unused T2.x lane. */
        if(v.shader_prog==0x61)data[12]=out.o[NV2A_VSH_O_T0+1][2];
        for(unsigned k=0;k<20;k++){if(!isfinite(data[k])){xr_telemetry_note("telemetry=nv2a_vsh_failure reason=nonfinite vertex=%u component=%u",i,k);return false;}program_vertices[dst_index*20+k]=as_word(data[k]);}
    }
    /* Sample post-program positions before triangulation. oPos.xyz is in
     * surface units, and only the reciprocal of W is stored in the stream. */
    unsigned bucket=(g.clip_w==640?8:0)|(g.attr[2].type==6&&g.attr[2].size?4:0)|
                    (d->idx_count>=256?2:0)|(v.fog_enable?1:0);
    if(!*accelerated&&v.depth_enable&&depth_probes[bucket]<16&&(d->idx_count>=32||g.attr[0].size==4)){
        float zlo=INFINITY,zhi=-INFINITY;
        unsigned visible=0,positive=0,zok=0;
        float limit=nv2a_zmax(g.format);
        for(unsigned i=0;i<d->idx_count;i++){
            const uint32_t *q=program_vertices+20*(compact?remap[i]:i);
            float x=as_float(q[0]),y=as_float(q[1]),z=as_float(q[2])/limit;
            zlo=fminf(zlo,z);zhi=fmaxf(zhi,z);
            if(as_float(q[3])>0)positive++;
            if(z>=0&&z<=1){
                zok++;
                if(as_float(q[3])>0&&x>=g.clip_x&&x<g.clip_x+g.clip_w&&y>=g.clip_y&&y<g.clip_y+g.clip_h)visible++;
            }
        }
        depth_probes[bucket]++;
        xr_telemetry_note("telemetry=nv2a_depth bucket=%u target=%08x width=%u start=%u n=%u positive_w=%u in_z=%u inside=%u lo=%08x hi=%08x scale=%08x offset=%08x func=%x front=%x cull=%x",
            bucket,g.color_offset,g.clip_w,v.start,d->idx_count,positive,zok,visible,as_word(zlo),as_word(zhi),as_word(v.vp_scale[2]),as_word(v.vp_off[2]),v.depth_func,v.front_face,v.cull_enable?v.cull_face:0);
    }
    /* Replicate the provoking color on each triangle without modifying
     * position/UV or the strip's alternating winding. */
    if(d->prim==NV_PRIM_POINTS)flat=false; /* one provoking vertex per point */
    if(flat&&d->prim==NV_PRIM_LINES){
        for(unsigned i=0;i<d->idx_count;i+=2)memcpy(program_vertices+(i+(first?1:0))*20+4,program_vertices+(i+(first?0:1))*20+4,16);
        flat=false; /* no triangle expansion for independent lines */
    }
    if(flat){
        unsigned n=d->idx_count, out=0;
        unsigned groups=d->prim==8?n/4:d->prim==5?n/3:n-2;
        if(!reserve_program(&flat_vertices,&flat_capacity,(size_t)groups*(d->prim==8?6u:3u)))return false;
        for(unsigned i=0;i<groups;i++){
            unsigned t[6], count=3, provoking;
            if(d->prim==8){unsigned j=i*4;t[0]=j;t[1]=j+1;t[2]=j+2;t[3]=j;t[4]=j+2;t[5]=j+3;count=6;provoking=j+(first?0:3);}
            else if(d->prim==5){t[0]=i*3;t[1]=t[0]+1;t[2]=t[0]+2;provoking=t[first?0:2];}
            else if(d->prim==6){t[0]=i;t[1]=i+1;t[2]=i+2;provoking=t[first?0:2];if(i&1){unsigned a=t[0];t[0]=t[1];t[1]=a;}}
            else {t[0]=0;t[1]=i+1;t[2]=i+2;provoking=t[first?0:2];}
            if(out+count>flat_capacity)return false;
            for(unsigned j=0;j<count;j++,out++){
                memcpy(flat_vertices+out*20,program_vertices+t[j]*20,80);
                memcpy(flat_vertices+out*20+4,program_vertices+provoking*20+4,16);
                if(!interpolate_fog)memcpy(flat_vertices+out*20+16,program_vertices+provoking*20+16,16);
            }
        }
        d->prim=NV_PRIM_TRIANGLES;d->idx_count=out;
    }
    memset(attrs,0,16*sizeof *attrs);
    attrs[0]=(VertexAttr){0,2,4,80};attrs[3]=(VertexAttr){16,2,4,80};
    attrs[4]=(VertexAttr){64,2,4,80};
    for(unsigned t=0;t<4;t++)attrs[9+t]=(VertexAttr){32+8*t,2,2,80};
    if(*raw){
        /* Saturated ADD and full specular alpha are VS operations. */
        attrs[0]=(VertexAttr){0,2,3,32};
        attrs[2]=(VertexAttr){20,6,1,32};
        attrs[3]=(VertexAttr){16,rgba?4:0,4,32};
        attrs[4]=(VertexAttr){12,4,4,32};
        attrs[9]=(VertexAttr){24,2,2,32};
        if(layout_id){
            attrs[3].offset=layout_id==3?16:12;
            attrs[2].offset=layout_id==1?24:layout_id==2?16:12;
            attrs[9].offset=layout_id==1?16:20;
            attrs[4].offset=28;
        }
        /* Higher outputs are generated by the VS, not fetched. */
        for(unsigned i=10;i<13;i++)attrs[i]=(VertexAttr){0,2,2,0};
    }
    xr_profile_batch(OSGetSystemTime()-batch_start,interp_ticks);
    if(projective)attrs[9].size=4;
    /* The backend snapshots indices synchronously. Publish the compact
     * list directly, including to the quad and fan expanders below. */
    if(compact)d->idx=remap;
    else for(unsigned i=0;i<d->idx_count;i++)g.idx[i]=(uint16_t)i;
    d->inline_data=1;d->inline_buf=direct&&(*raw||(*accelerated&&xr_vsh_extended(matrix)))?direct:flat?flat_vertices:program_vertices;d->inline_bytes=(compact?unique:d->idx_count)*(*raw?32:80);
    return true;
}
/* 8009 is GL_BLEND_EQUATION (a query token), not an equation. */
static bool blend_equation_supported(uint32_t p){
    return p==0x8006||p==0x8007||p==0x8008||p==0x800a||p==0x800b;
}
/* Unfiltered, flushed telemetry for the first rejected BEGIN or END. */
static __attribute__((noinline)) void log_draw_rejected(const Subchannel *s,const char *phase,uint32_t prim){
            xr_telemetry_note("telemetry=nv2a_draw_rejected phase=%s prim=%u active_prim=%u indices=%u inline_words=%u clip=%u,%u,%u,%u mode=%08x stencil=%u cull=%u fog=%u color_keep=%08x blend=%u sf=%08x df=%08x eq=%08x matrix_mask=%04x pos_type=%u pos_size=%u tex_enabled=%u tex_format=%u",
                phase,prim,g.prim,g.idx_count,g.inline_count,g.clip_x,g.clip_y,g.clip_w,g.clip_h,v.mode,v.stencil_enable,v.cull_enable,v.fog_enable,g.color_keep,g.blend_enable,g.blend_sfactor,g.blend_dfactor,g.blend_equation,matrix_mask,g.attr[0].type,g.attr[0].size,texture_enabled,g.tex.color);
            xr_telemetry_note("telemetry=nv2a_draw_state depth=%u depth_write=%u zmin=%08x zmax=%08x control0=%08x shader=%08x texture_fmt=%08x texture_ctrl=%08x texture_address=%08x texture_filter=%08x texture_size=%ux%u rc_ctl=%08x rc_final0=%08x rc_final1=%08x",
                v.depth_enable,v.depth_mask,v.clip_min,v.clip_max,v.control0,v.shader_prog,s->value[0x1b04/4],s->value[0x1b0c/4],s->value[0x1b08/4],g.tex.filter,g.tex.width,g.tex.height,v.rc_ctl,v.rc_fcw0,v.rc_fcw1);
            for(unsigned unit=1;unit<4;unit++)if((v.shader_prog>>(5*unit))&31){
                const uint32_t *r=s->value+(NV_TEX_FIRST+0x40*unit)/4;
                xr_telemetry_note("telemetry=nv2a_draw_sampler unit=%u offset=%08x format=%08x address=%08x control=%08x pitch=%08x filter=%08x rect=%08x",unit,r[0],r[1],r[2],r[3],r[4],r[5],r[7]);
            }
            xr_telemetry_note("telemetry=nv2a_draw_surface color=%08x zeta=%08x format=%08x pitch=%08x",g.color_offset,v.zeta_offset,g.format,s->value[0x20c/4]);
            unsigned stages=v.rc_ctl&255;if(stages>8)stages=8;
            for(unsigned i=0;i<stages;i++)
                xr_telemetry_note("telemetry=nv2a_rc_stage index=%u cicw=%08x aicw=%08x cocw=%08x aocw=%08x c0=%08x c1=%08x",i,v.rc_cicw[i],v.rc_aicw[i],v.rc_cocw[i],v.rc_aocw[i],v.rc_f0[i],v.rc_f1[i]);
            xr_telemetry_note("telemetry=nv2a_rc_final_constants c0=%08x c1=%08x",v.rc_sf[0],v.rc_sf[1]);
            for(unsigned i=0;i<16;i++)if(g.attr[i].size)xr_telemetry_note("telemetry=nv2a_draw_attr index=%u type=%u size=%u stride=%u offset=%08x",i,g.attr[i].type,g.attr[i].size,g.attr[i].stride,g.attr[i].offset);
}
extern void xr_nt_cs_progress(void);
static bool emit(const Subchannel *s,IndexedMesh *mesh){
    bool program=(v.mode&3)==2;
    if(!backend||!backend->on_draw||!g.clip_w||!g.clip_h||g.clip_x+g.clip_w>4096||g.clip_y+g.clip_h>4096||((v.mode&3)&&!program)||v.stencil_enable||(v.fog_enable&&(!program||!nv2a_wiiu_four_variant(&v)))||
       (program&&(v.cxt_write||!v.prog_dwords))||
       (g.blend_enable&&g.blend_equation&&!blend_equation_supported(g.blend_equation)))return false;
    if(!(program&&g.attr[0].type==6&&g.attr[0].size==1)&&
       (g.attr[0].type!=2||g.attr[0].size<2||g.attr[0].size>4))return false;
    if(v.depth_enable&&(v.control0&0x10000u)){
        xr_telemetry_note("telemetry=nv2a_draw_constraint reason=z_perspective control0=%08x",v.control0);return false;
    }
    if(v.clip_set&&(as_float(v.clip_min)!=0.f||as_float(v.clip_max)<nv2a_zmax(g.format))){
        xr_telemetry_note("telemetry=nv2a_draw_constraint reason=depth_range min=%08x max=%08x",v.clip_min,v.clip_max);return false;
    }
    if(!program&&matrix_mask&&matrix_mask!=0xffffu){
        xr_telemetry_note("telemetry=nv2a_draw_constraint reason=partial_matrix mask=%04x",matrix_mask);return false;
    }
    bool xf=!program&&!identity(),inl=g.inline_count!=0;VertexAttr attrs[16];memcpy(attrs,g.attr,sizeof attrs);unsigned stride=0;
    if(inl||xf){for(unsigned i=0;i<16;i++)if(attrs[i].size){unsigned n=attr_bytes(attrs[i]);if(!n)return false;attrs[i].offset=stride;stride+=(n+3)&~3u;}
        if(!stride)return false;
        for(unsigned i=0;i<16;i++)if(attrs[i].size)attrs[i].stride=stride;
    }
    if(!inl&&!prepare_streams(g.attr,mesh))return false;
    unsigned source_vertices=0;uint32_t *batch_buf=vertex_words();
    if(inl){if((g.inline_count*4)%stride)return false;source_vertices=g.inline_count*4/stride;
        if(!source_vertices||source_vertices>65536)return false;
        if(g.idx_count){for(unsigned i=0;i<g.idx_count;i++)if(g.idx[i]>=source_vertices)return false;}
        else {if(source_vertices>NV_MAX_INDICES)return false;g.idx_count=source_vertices;for(unsigned i=0;i<g.idx_count;i++)g.idx[i]=(uint16_t)i;}
    }else if(xf){
        if(g.idx_count>65536||!reserve_transform((size_t)g.idx_count*((stride/4)+4-attrs[0].size)))return false;
        batch_buf=transform_vertices;
        /* Pull complete strided streams from the original attributes.
         * attrs[] already contains the new interleaved destination offsets. */
        for(unsigned j=0;j<16;j++)if(attrs[j].size){
            const VertexAttr *src=&g.attr[j];
            unsigned bytes=attr_bytes(*src);
            const uint8_t *base=streams[j];
            for(unsigned i=0;i<g.idx_count;i++){
                unsigned index=g.idx[i];
                const uint8_t *p=base?base+(index-stream_first)*src->stride:stream_element(src,index,bytes);
                if(!p)return false;
                unpack_words(p,bytes,batch_buf+i*(stride/4)+attrs[j].offset/4);
            }
        }
        for(unsigned i=0;i<g.idx_count;i++)g.idx[i]=(uint16_t)i;
        g.inline_count=g.idx_count*(stride/4);source_vertices=g.idx_count;inl=true;
    }
    if(g.prim==NV_PRIM_POINTS?!g.idx_count:g.prim==NV_PRIM_LINES?(g.idx_count<2||g.idx_count%2):(g.idx_count<3||(g.prim==NV_PRIM_TRIANGLES&&g.idx_count%3)))return false;
    bool quads=g.prim==8;
    if(quads&&(g.idx_count%4||g.idx_count/4>NV_MAX_INDICES/6))return false;
    if(xf){
        /* Expand homogeneous position in place, walking backward so other
         * attributes (normal, color, UV) keep their original byte values. */
        unsigned old=attrs[0].size,extra=(4-old)*4,new_stride=stride+extra;
        if(extra){
            size_t words=(size_t)source_vertices*(new_stride/4);
            if(batch_buf==g.inline_buf&&words>NV_MAX_INLINE){
                if(!reserve_transform(words))return false;
                memcpy(transform_vertices,g.inline_buf,(size_t)g.inline_count*4);
                batch_buf=transform_vertices;
            }
            for(unsigned i=source_vertices;i-- >0;){uint32_t *src=batch_buf+i*(stride/4),*dst=batch_buf+i*(new_stride/4);
                memmove(dst+4,src+old,stride-old*4);memmove(dst,src,old*4);
                if(old==2){dst[2]=0;}dst[3]=as_word(1.f);}
            attrs[0].size=4;for(unsigned j=0;j<16;j++)if(attrs[j].size){if(j)attrs[j].offset+=extra;attrs[j].stride=new_stride;}
            stride=new_stride;g.inline_count=source_vertices*(stride/4);}
        for(unsigned i=0;i<source_vertices;i++)if(!transform(batch_buf+i*(stride/4),4))return false;
    }
    g.tex.valid=texture_enabled&&texture_offset_set&&g.tex.width&&g.tex.height;
    if(texture_enabled&&((g.tex.color==0x28)!=(v.shader_prog==0xc1)))return false;
    if(texture_enabled&&(!texture_format_supported||!texture_address_supported(g.tex.addr_u)||!texture_address_supported(g.tex.addr_v)||!g.tex.valid||!texture_span((s->value[0x1b04/4]>>16)&15)))return false;
    struct nv2a_pb_draw d={.prim=g.prim,.attr=attrs,.idx=g.idx,.idx_count=g.idx_count,.inline_data=inl,.inline_buf=batch_buf,.inline_bytes=g.inline_count*4};
    XrMatrixPlan matrix;bool accelerated=false,raw=false;float params[12][4];
    if(program&&!program_batch(&d,attrs,s->value[0x37c/4]==0x1d00,s->value[0x9fc/4]==1,&matrix,&accelerated,&raw,params,mesh)){
        xr_telemetry_note("telemetry=nv2a_program_rejected start=%u dwords=%u vertices=%u",v.start,v.prog_dwords,d.idx_count);return false;
    }
    uint16_t *quad_indices=expansion.indices;
    if(d.prim==8){
        /* Each ordered quad becomes two triangles sharing the 0-2 edge.
         * Preserve vertex order, and keep the original index stream intact. */
        for(unsigned i=0,j=0;i<d.idx_count;i+=4,j+=6){
            quad_indices[j]=d.idx[i];quad_indices[j+1]=d.idx[i+1];
            quad_indices[j+2]=d.idx[i+2];
            quad_indices[j+3]=d.idx[i];quad_indices[j+4]=d.idx[i+2];quad_indices[j+5]=d.idx[i+3];
        }
        d.prim=NV_PRIM_TRIANGLES;d.idx=quad_indices;d.idx_count=d.idx_count/4*6;
    }
    if(d.prim==7){
        if(d.idx_count-2>NV_MAX_INDICES/3)return false;
        for(unsigned i=0;i<d.idx_count-2;i++){quad_indices[i*3]=d.idx[0];quad_indices[i*3+1]=d.idx[i+1];quad_indices[i*3+2]=d.idx[i+2];}
        d.prim=NV_PRIM_TRIANGLES;d.idx=quad_indices;d.idx_count=(d.idx_count-2)*3;
    }
    if(g.blend_enable){
        unsigned eq=g.blend_equation?g.blend_equation-0x8006:0;
        if(eq<6&&!blend_seen[eq]){
            blend_seen[eq]=true;
            xr_telemetry_note("telemetry=nv2a_blend_draw eq=%04x sf=%04x df=%04x prim=%u vertices=%u",g.blend_equation?g.blend_equation:0x8006,g.blend_sfactor,g.blend_dfactor,d.prim,d.idx_count);
        }
    }
    if(g.tex.valid&&!texture_seen[g.tex.color]){texture_seen[g.tex.color]=true;xr_telemetry_note("telemetry=nv2a_texture_draw format=%02x width=%u height=%u pitch=%u offset=%08x filter=%08x",g.tex.color,g.tex.width,g.tex.height,g.tex.pitch,g.tex.offset,g.tex.filter);}
    if(accelerated&&!raw&&xr_vsh_extended(&matrix)&&mesh&&hal_xr_indexed_skin_draw)
        hal_xr_indexed_skin_draw(&d,matrix.rows,matrix.scale,matrix.offset,params);
    else if(accelerated&&!raw&&xr_vsh_extended(&matrix))
        hal_xr_skin_draw(&d,matrix.rows,matrix.scale,matrix.offset,params);
    else if(raw&&mesh&&hal_xr_indexed_draw)
        hal_xr_indexed_draw(&d,matrix.rows,matrix.scale,matrix.offset,params);
    else if(raw)hal_xr_stream32_draw(&d,matrix.rows,matrix.scale,matrix.offset,params);
    else if(accelerated)hal_xr_material_draw(&d,matrix.rows,matrix.scale,matrix.offset,
        matrix.light!=XR_LIGHT_NONE,matrix.fog&&v.fog_enable&&(v.rc_fcw0==0x130c0300||v.rc_fcw0==0x13000300));
    else backend->on_draw(&d);
    g.draws++;return true;
}
static inline bool append_range(uint32_t p,uint32_t *used){
    unsigned n=(p>>24)+1,start=p&0xffffff;
    if(start>65536-n||n>NV_MAX_INDICES-*used)return false;
    uint16_t *dst=g.idx+*used;
#pragma GCC unroll 4
    for(unsigned i=0;i<n;i++)dst[i]=(uint16_t)(start+i);
    *used+=n;
    return true;
}
static bool add_index(uint32_t i){if(!g.prim||i>65535||g.idx_count>=NV_MAX_INDICES)return false;g.idx[g.idx_count++]=(uint16_t)i;return true;}
/* SET_VERTEX_DATA* current values; byte order and signed short conversion
 * follow the upstream vsh_inline_attr implementation. */
static bool inline_attr(uint32_t m,uint32_t p){
    unsigned a,k;float *d;
    if(m>=0x1880&&m<0x1900){a=(m-0x1880)/8;k=((m-0x1880)%8)/4;d=v.inl[a];d[k]=as_float(p);d[2]=0;d[3]=1;}
    else if(m>=0x1900&&m<0x1940){a=(m-0x1900)/4;d=v.inl[a];d[0]=(float)(int16_t)p;d[1]=(float)(int16_t)(p>>16);d[2]=0;d[3]=1;}
    else if(m>=0x1940&&m<0x1980){a=(m-0x1940)/4;d=v.inl[a];for(k=0;k<4;k++)d[k]=unorm8[(p>>(8*k))&255];}
    else if(m>=0x1980&&m<0x1a00){a=(m-0x1980)/8;k=((m-0x1980)%8)/2;d=v.inl[a];d[k]=(float)(int16_t)p;d[k+1]=(float)(int16_t)(p>>16);}
    else if(m>=0x1a00&&m<0x1b00){a=(m-0x1a00)/16;k=((m-0x1a00)%16)/4;v.inl[a][k]=as_float(p);}
    else return false;
    if(a==3){rgba_bound=m==0x194c;rgba_word=p;}
    inline_attr_mask|=1u<<a;return true;
}
static void capture_immediate(void){
    _Static_assert(sizeof v.inl==IMM_WORDS*sizeof(uint32_t),"Kelvin immediate layout");
    uint32_t *dst=vertex_words()+g.inline_count;
    if(!g.inline_count){
        particle_batch=false;
        if(g.prim==8&&rgba_bound&&(v.mode&3)==2&&v.shader_prog<=1){
            const XrVshProgram *plan=xr_vsh_prepare(v.prog,v.start);
            particle_batch=plan&&xr_vsh_inputs(plan)==0x209;
        }
    }
    if(!rgba_bound)particle_batch=false;
    if(particle_batch){
        /* The active program is immutable between BEGIN and END. Retain
         * every used float lane, including W and UV.zw, for exact retry. */
        memcpy(dst,v.inl[0],16);
        memcpy(dst+3*4,v.inl[3],16);
        memcpy(dst+9*4,v.inl[9],16);
        expansion.color[g.inline_count/IMM_WORDS]=rgba_word;
    }else memcpy(dst,v.inl,sizeof v.inl);
    g.inline_count+=IMM_WORDS;
}
/* Commit current attributes only on the last component of position.
 * Use the existing bounded inline storage and restore array descriptors
 * after END so following indexed draws keep their original layout. */
static bool immediate_attr(uint32_t m,uint32_t p){
    if(m<0x1880){
        bool three=m<=0x1508;
        v.inl[0][(m-(three?0x1500:0x1518))/4]=as_float(p);
        if(three)v.inl[0][3]=1;
    }else if(!inline_attr(m,p))return false;
    if(m!=0x1508&&m!=0x1524&&m!=0x1884&&m!=0x1900&&m!=0x1940&&m!=0x1984&&m!=0x1a0c)return true;
    if(!reserve_immediate()){
        xr_telemetry_note("telemetry=nv2a_immediate_rejected prim=%u indices=%u words=%u immediate=%u",
                          g.prim,g.idx_count,g.inline_count,(unsigned)immediate);
        return false;
    }
    capture_immediate();
    return true;
}
static __attribute__((noinline)) bool finish_primitive(const Subchannel *s){
    /* BEGIN/END with no vertex submissions has no raster work. Keep
     * deferred state intact for validation on the next populated draw. */
    if(!g.idx_count&&!g.inline_count)return true;
    VertexAttr saved[16];
    if(immediate){
        memcpy(saved,g.attr,sizeof saved);
        for(unsigned i=0;i<16;i++)g.attr[i]=(VertexAttr){i*16,2,4,256};
    }
    bool ok=render_state_supported(s)&&emit(s,NULL);
    if(immediate){
        memcpy(g.attr,saved,sizeof saved);
        unsigned vertices=g.inline_count/IMM_WORDS;
        if(ok&&vertices>imm_high_water){
            imm_high_water=vertices;
            xr_telemetry_note("telemetry=nv2a_immediate prim=%u vertices=%u capacity=%u mode=%x shader=%x rgba=%u batch=%u w=%08x",
                              g.prim,vertices,imm_capacity/IMM_WORDS,v.mode,v.shader_prog,
                              rgba_bound,particle_batch,as_word(v.inl[0][3]));
        }
    }
    return ok;
}
static inline uint32_t *combiner_row(uint32_t m){
    switch(m&~31u){
    case 0x260:return v.rc_aicw;
    case 0xa60:return v.rc_f0;
    case 0xa80:return v.rc_f1;
    case 0xaa0:return v.rc_aocw;
    case 0xac0:return v.rc_cicw;
    case 0x1e40:return v.rc_cocw;
    default:return NULL;
    }
}
static bool kelvin_method(Subchannel *s,uint32_t m,uint32_t p,bool *unknown){
    if(m==0x17fc){
        if(p){if(g.prim||(p!=NV_PRIM_POINTS&&p!=NV_PRIM_LINES&&p!=NV_PRIM_TRIANGLES&&p!=NV_PRIM_TRIANGLE_STRIP&&p!=7&&p!=8))return false;immediate=false;g.prim=p;g.idx_count=g.inline_count=0;return true;}
        if(!g.prim)return true;
        if(!finish_primitive(s)){
            return false;
        }
        g.prim=g.idx_count=g.inline_count=0;return true;
    }
    if(m>=0x1720&&m<0x1760){if(g.prim||!addr(p))return false;g.attr[(m-0x1720)/4].offset=p;return true;}
    if(m>=0x1760&&m<0x17a0){if(g.prim)return false;VertexAttr *a=&g.attr[(m-0x1760)/4];a->type=p&15;a->size=(p>>4)&15;a->stride=(p>>8)&255;return !a->size||attr_bytes(*a);}
    if(m>=0x680&&m<0x6c0){if(g.prim)return false;unsigned i=(m-0x680)/4;float f=as_float(p);if(!isfinite(f))return false;matrix[i/4][i%4]=f;matrix_mask|=1u<<i;v.c[i/4][i%4]=f;return true;}
    if(g.prim&&((m>=0x1880&&m<0x1b00)||(m>=0x1500&&m<=0x1508)||(m>=0x1518&&m<=0x1524)))
        return immediate_attr(m,p);
    if(g.prim&&immediate&&m!=0x17fc)return false;
    if(g.prim&&m!=0x17fc&&m!=0x1810&&m!=0x1818&&m!=0x1800&&m!=0x1808)return false;
    /* 32 rows of the polygon stipple bitmap are inert when stipple is
     * disabled. Only the enable state gates this non-stipple renderer. */
    if(m>=0x1480&&m<0x1500)return true;
    if(m>=0x1880&&m<0x1b00)return inline_attr(m,p);
    /* The program and constant upload windows advance their current row
     * after component W (including repeated packet method addresses). */
    if(m>=0xb00&&m<0xb80){unsigned k=((m-0xb00)/4)&3;if(v.load>=NV2A_VSH_SLOTS)return false;
        v.prog[v.load][k]=p;v.prog_dwords++;if(k==3)v.load++;return true;}
    if(m>=0xb80&&m<0xc00){unsigned k=((m-0xb80)/4)&3;if(v.cload>=NV2A_VSH_CONSTANTS)return false;
        float f=as_float(p);if(v.cload<4){if(!isfinite(f))return false;matrix[v.cload][k]=f;matrix_mask|=1u<<(v.cload*4+k);}
        v.c[v.cload][k]=f;v.const_dwords++;if(k==3)v.cload++;return true;}
    uint32_t *rc=combiner_row(m);
    if(rc){rc[(m&31)/4]=p;return true;}
    if(m>=0x440&&m<0xb00&&xf_context(m,p)){defer_state(s,m,p!=0);return true;}
    switch(m){
    /* NV20 VTXBUF_VALIDATE (0x1710): vertex fetch reads guest RAM
     * directly on every draw, so no cached vertex array needs invalidation.
     * Preserve the ordering boundary and require the documented zero word. */
    case 0x1710:if(p)return false;__atomic_thread_fence(__ATOMIC_SEQ_CST);return true;
    case 0x288:v.rc_fcw0=p;return true;
    case 0x28c:v.rc_fcw1=p;return true;
    case 0x1e60:v.rc_ctl=p;v.rc_set=1;return true;
    case 0x1e70:v.shader_prog=p;v.shader_set=1;return true;
    case 0x1e20:case 0x1e24:v.rc_sf[(m-0x1e20)/4]=p;return true;
    case 0x290:v.control0=p;defer_state(s,m,(p&0x1000)!=0);return true;
    case 0x1d78:v.zminmax=p;defer_state(s,m,(p&0xf0u)!=0);return true;
    case 0x394:v.clip_min=p;v.clip_set=1;return true;
    case 0x398:v.clip_max=p;v.clip_set=1;return true;
    case 0x200:g.clip_x=p&65535;g.clip_w=p>>16;return true;
    case 0x204:g.clip_y=p&65535;g.clip_h=p>>16;return true;
    case 0x208:g.format=p;return true;case 0x20c:g.pitch=p&65535;return true;
    case 0x210:if(!addr(p))return false;g.color_offset=p;return true;
    case 0x214:v.zeta_offset=p;return addr(p);
    case 0x300:v.atest_enable=p!=0;return p<=1;case 0x304:g.blend_enable=p;return p<=1;
    case 0x30c:v.depth_enable=p!=0;return p<=1;case 0x35c:v.depth_mask=p!=0;return p<=1;
    case 0x354:v.depth_func=p;return p>=0x200&&p<=0x207;case 0x33c:v.atest_func=p;return p>=0x200&&p<=0x207;
    /* The hardware consumes the low byte, including when the XDK sends
     * a full 32-bit mask/reference. Retain the raw method word separately. */
    case 0x340:v.atest_ref=p&0xffu;return true;
    case 0x344:case 0x348:
        if(!(p<=1||(p>=0x300&&p<=0x308)||(p>=0x8001&&p<=0x8004)))return false;
        if(m==0x344)g.blend_sfactor=p;else g.blend_dfactor=p;return true;
    case 0x350:if(!blend_equation_supported(p))return false;g.blend_equation=p;return true;
    case 0x358:g.color_keep=~((p&1?0x000000ffu:0)|(p&0x100?0x0000ff00u:0)|(p&0x10000?0x00ff0000u:0)|(p&0x1000000?0xff000000u:0));return !(p&~0x01010101u);
    case 0x308:v.cull_enable=p!=0;return p<=1;
    case 0x32c:v.stencil_enable=p!=0;return p<=1;
    case 0x2a4:v.fog_enable=p!=0;return p<=1;
    case 0x34c:g.blend_color=p;return true;
    case 0x360:v.stencil_wmask=p&0xffu;return true;
    case 0x364:v.stencil_func=p&15;return p>=0x200&&p<=0x207;
    case 0x368:v.stencil_ref=p&0xffu;return true;
    case 0x36c:v.stencil_rmask=p&0xffu;return true;
    case 0x370:case 0x374:case 0x378:v.stencil_op[(m-0x370)/4]=p;return true;
    case NV097_SET_POINT_SIZE:return true; /* latched in Subchannel.value */
    case NV097_SET_POINT_PARAMS_ENABLE:case NV097_SET_POINT_SMOOTH_ENABLE:return p<=1;
    case 0x380:return true;
    case 0x37c:if(p!=0x1d00&&p!=0x1d01)return false;defer_state(s,m,p==0x1d00);return true;
    case 0x38c:case 0x390:if(p<0x1b00||p>0x1b02)return false;defer_state(s,m,p!=0x1b02);return true;
    case 0x39c:if(p!=0x404&&p!=0x405&&p!=0x408)return false;v.cull_face=p;return true;
    case 0x3a0:if(p!=0x900&&p!=0x901)return false;v.front_face=p;return true;
    case 0x9c0:case 0x9c4:case 0x9c8:v.fog_param[(m-0x9c0)/4]=as_float(p);return true;
    case 0x29c:v.fog_mode=p;return true;
    case 0x2a0:v.fog_gen=p;return true;
    case 0x2a8:v.fog_color=p;return true;
    /* NV097_SET_SWATH_WIDTH controls raster scheduling, not the logical
     * primitives. Keep the selector in method state; GX2 tiles internally.
     * Restrict to the small encoded width field, not an arbitrary word. */
    case 0x9f8:return p<=4||p==0xf;
    case 0x147c:if(p>1)return false;defer_state(s,m,p!=0);return true;
    /* NV20TCL_LIGHT_MODEL_TWO_SIDE_ENABLE. The current backend has no
     * fixed-function lighting evaluation; disabled is the neutral mode. */
    case 0x17c4:if(p>1)return false;defer_state(s,m,p!=0);return true;
    /* Kelvin edge flag (0x16bc): retain the boolean state. The filled
     * triangle subset has no edge-mask implementation; a disabled edge
     * therefore remains deferred rather than silently rendering it. */
    case 0x16bc:if(p>1)return false;defer_state(s,m,p==0);return true;
    /* Setup can select fixed or program mode and the range bit. Actual
     * programmable drawing is rejected by emit(), not by register setup. */
    case 0x1e94:if((p&~6u)!=0)return false;v.mode=p;v.mode_sets++;return true;
    case 0x1e98:if(p>1)return false;v.cxt_write=p!=0;defer_state(s,m,p!=0);return true;
    case 0x1e9c:if(p>=NV2A_VSH_SLOTS)return false;v.load=p;v.prog_loads++;return true;
    case 0x1ea0:if(p>=NV2A_VSH_SLOTS)return false;v.start=p;v.prog_starts++;return true;
    case 0x1ea4:if(p>=NV2A_VSH_CONSTANTS)return false;v.cload=p;v.const_loads++;return true;
    case 0x1b00:if(!addr(p))return false;g.tex.offset=p;texture_offset_set=true;return true;
    case 0x1b04:g.tex.color=(p>>8)&255;g.tex.width=g.tex.height=0;
        texture_format_supported=!(p&4)&&((p>>4)&15)<=2&&
            (((p>>16)&15)<=1||(((p>>16)&15)<=13&&(g.tex.color==0x28||g.tex.color==12||g.tex.color==14||g.tex.color==15)));
        if(g.tex.color==6||g.tex.color==7||g.tex.color==0x0b||g.tex.color==12||g.tex.color==14||g.tex.color==15||(font_bpp(g.tex.color)&&nv2a_tex_size_from_format(g.tex.color))){g.tex.width=1u<<((p>>20)&15);g.tex.height=1u<<((p>>24)&15);}else if(g.tex.color!=0x12&&g.tex.color!=0x1e&&g.tex.color!=0x24&&g.tex.color!=0x25&&!font_bpp(g.tex.color))texture_format_supported=false;return true;
    case 0x1b08:g.tex.addr_u=p&15;g.tex.addr_v=(p>>8)&15;return true;
    case 0x1b0c:texture_enabled=(p&(1u<<30))!=0;return true;
    case 0x1b10:g.tex.pitch=p>>16;return true;
    case 0x1b14:g.tex.filter=p;return true;
    case 0x1b1c:g.tex.width=p>>16;g.tex.height=p&65535;return true;
    case 0x1b20:if(!addr(p&~0x3fu))return false;g.tex.palette=p&~0x3fu;g.tex.pal_len=256u>>((p>>2)&3u);return true;
    /* Z compression controls native NV2A storage, not logical depth values.
     * The GX2 subset uses a host depth surface; retain the requested flag
     * in the Kelvin method state without claiming NV2A compressed readback. */
    case 0x1d80:return p<=1;
    /* NV097_SET_OCCLUDE_ZSTENCIL_EN accepts a two-bit state (observed
     * hardware selectors 0, 1, 3). Nonzero occlusion modes remain deferred
     * because the depth-only backend has no equivalent implementation. */
    case 0x1d84:if(p&~3u)return false;defer_state(s,m,p!=0);return true;
    case 0x1d8c:v.zclear=p;return true;case 0x1d90:g.clear_color=p;return true;
    case 0x1d98:g.clear_rect_h=p;g.clear_rect_set=1;return true;case 0x1d9c:g.clear_rect_v=p;g.clear_rect_set=1;return true;
    /* CLEAR_SURFACE color lanes are independent. GX2 implements partial clears with a masked rectangle. */
    case 0x1d94:if(!backend||!surface_context_supported(s)||(p&~0xf3u))return false;
        if((p&2)&&!stencil_clear(s)){xr_telemetry_note("telemetry=nv2a_stencil_clear_rejected format=%08x pitch=%08x offset=%08x clip=%ux%u",g.format,s->value[0x20c/4],v.zeta_offset,g.clip_w,g.clip_h);return false;}
        if(backend->on_zclear)backend->on_zclear(p&~2u);
        if(backend->on_clear)backend->on_clear(p);
        return true;
    case 0x1810:return g.prim&&append_range(p,&g.idx_count);
    case 0x1800:if(g.idx_count>NV_MAX_INDICES-2)return false;return add_index(p&65535)&&add_index(p>>16);case 0x1808:return add_index(p);
    case 0x1818:if(!g.prim||g.inline_count==NV_MAX_INLINE)return false;g.inline_buf[g.inline_count++]=p;return true;
    /* Eye vector XYZ is retained in per-object method words. It is inert for
     * explicit UV/color draws and vertex programs; the existing lighting and
     * fixed-function texgen gates still reject draws relying on those modes. */
    case 0x181c:case 0x1820:case 0x1824:return true;
    case 0x12c:if(flip_armed)return false;flip_armed=true;if(g.flip_modulo)g.flip_write=(g.flip_write+1)%g.flip_modulo;return true;
    case 0x130:if(!flip_armed||!surface_context_supported(s)||!backend||!backend->on_flip)return false;flip_armed=false;backend->on_flip(g.color_offset,g.pitch);xr_nt_cs_progress();return true;
    default:
        if(setup_state(m)){defer_state(s,m,p!=0);return true;}
        *unknown=true;return false;
    }
}
static bool method_impl(uint32_t sub,uint32_t m,uint32_t p,bool *unknown,uint32_t *klass_out){
    if(fault||sub>=8||xr_nv2a_channel(device)!=channel)return false;
    Subchannel *s=&subs[sub];
    if(m!=0)*klass_out=s->bound?s->object.klass:(sub==0&&!kelvin_bound?0x97:0xffff);
    if(m==0){
        XrNv2aObject o;
        if(!xr_nv2a_resolve_object(device,p,&o))return false;
        *klass_out=o.klass;
        if(!graphics_class(o.klass)){*unknown=true;return false;}
        if(g.prim||o.engine!=1)return false;
        if(!s->bound||s->object.instance!=o.instance||s->object.klass!=o.klass)memset(s,0,sizeof *s);
        s->bound=true;s->object=o;
        if(o.klass==0x97&&!kelvin_bound){kelvin_bound=true;kelvin_instance=o.instance;kelvin_sub=sub;}
        return true;
    }
    if(m==0x50){xr_nv2a_set_reference(device,p);return true;}
    /* Preserve the original implicit subchannel-0 Kelvin mode for synthetic
     * callers that never issue SET_OBJECT. Other subchannels require binding. */
    if(!s->bound&&(sub!=0||kelvin_bound))return false;
    uint32_t klass=s->bound?s->object.klass:0x97;
    if(m==0x100||m==0x108||m==0x110)return !g.prim;
    if(m==0x104)return p==0&&!g.prim; /* no asynchronous notifier completion */
    if(klass==0x97){
        if((m>=0x180&&m<=0x1a8&&m!=0x18c))return !g.prim&&dma_binding(s,m,p);
        if(m==0x1d0||m==NV097_SET_SEMAPHORE_OFFSET){s->sem_offset=p;s->sem_set=true;return !(p&3);}
        if(m==0x1d4)return semaphore(s,false,p);
        if(m==0x1d8||m==NV097_BACK_END_WRITE_SEMAPHORE_RELEASE)return semaphore(s,true,p);
        if(m==0x120||m==0x124||m==0x128){if(m==0x120)g.flip_read=p;else if(m==0x124)g.flip_write=p;else g.flip_modulo=p;return true;}
        if(kelvin_bound&&(sub!=kelvin_sub||s->object.instance!=kelvin_instance)){
            /* More than one rendering context is not yet implemented. */
            *unknown=true;return false;
        }
        if(m==NV097_CLEAR_REPORT_VALUE||m==NV097_SET_ZPASS_PIXEL_COUNT_ENABLE||
           m==NV097_GET_REPORT)return zpass_method(s,m,p);
        return kelvin_method(s,m,p,unknown);
    }
    if(klass==0x62){
        if(m==0x180||m==0x184||m==0x188)return dma_binding(s,m,p);
        if(m==0x300||m==0x304||m==0x308||m==0x30c)return true;
    }
    if(klass==0x39){
        if(m>=0x180&&m<=0x188)return dma_binding(s,m,p);
        if(m>=NV039_OFFSET_IN&&m<=NV039_FORMAT)return true;
        if(m==NV039_BUFFER_NOTIFY)return m2mf(s,p);
    }
    if(klass==0x5f||klass==0x9f){
        if(m==0x180)return dma_binding(s,m,p);
        if(m==0x19c){XrNv2aObject o;return surface_binding(p,&o);}
        if(m>=0x184&&m<=0x198){
            XrNv2aObject o;
            if(!p)return true;
            if(!xr_nv2a_resolve_object(device,p,&o)||o.engine!=1)return false;
            if(o.klass==0x30)return true;
            switch(m){case 0x184:return o.klass==0x17||o.klass==0x57;
            case 0x188:return o.klass==0x19;case 0x18c:return o.klass==0x44;
            case 0x190:return o.klass==0x43;case 0x194:return o.klass==0x12;
            case 0x198:return o.klass==0x72;default:return false;}
        }
        if(m==0x2fc||m==0x300||m==0x304)return true;
        if(m==0x308)return blit(s,p);
    }
    if(klass==0x43&&m==0x300)return p<=0xff;
    /* NV04 context pattern: colors and the two halves of the 64-bit
     * monochrome bitmap are object-local, not Kelvin render registers.
     * Non-SRCCOPY raster execution remains rejected by blit(). */
    if(klass==0x44){
        switch(m){case 0x300:return p>=1&&p<=3;
        case 0x304:return p==1||p==2;
        case 0x308:return p<=2;
        case 0x30c:return p==1||p==2;
        case 0x310:case 0x314:case 0x318:case 0x31c:return true;
        default:break;}
    }
    if(klass==0x19&&(m==0x300||m==0x304))return true;
    if((klass==0x12||klass==0x72)&&m==0x300)return true;
    /* 0x89 is scaled image from memory; 0x8a is image from CPU.
     * Retain known setup methods only, reject actual scale/inline uploads. */
    if(klass==0x89||klass==0x8a){
        if(m==0x180||(klass==0x89&&m==0x184))return dma_binding(s,m,p);
        if(m==0x2fc||m==0x300||m==0x304||m==0x308||m==0x30c||
           (klass==0x89&&(m==0x310||m==0x314||m==0x400||m==0x404||m==0x408)))return true;
    }
    if(m==0x180&&klass!=0x30)return dma_binding(s,m,p);
    *unknown=true;return false;
}
/* Count accepted source packets, not their emulated register writes.
 * One count per contiguous upload. Emit each scalar/range signature once. */
/* A ring wrap can split BEGIN, payload and END across CPU1 jobs.
 * Only validated packet sinks may extend a native continuation. */
static bool assembling;
static unsigned split_submits,split_cube;
static unsigned routes[8],audit_frames,grouped[9],run_packets,empty_pairs;
uint32_t xr_pb_scalar_ends(void){return routes[0];}
static uint32_t audited[2][64];
static inline void audit_method(unsigned m,unsigned count,unsigned range){
    if(m>=8192)return;
    uint32_t mask=1u<<((m>>2)&31),*slot=&audited[range][m>>7];
    if(!(*slot&mask)){
        *slot|=mask;
        xr_telemetry_note("telemetry=pb_site first=%04x words=%u range=%u",m,count,range);
    }
}
/* Preserve the original END count including redundant ENDs. Describe
 * input layout before finish_primitive restores temporary attributes. */
typedef struct {
    unsigned prim,kind,mode,shader,layout[16],source,header,called;
} EndSignature;
extern unsigned xr_pb_writer(unsigned addr) __attribute__((weak));
/* Optional last-writer hints only. On ring reuse a writer that was
 * not instrumented can leave an old hint. Never dispatch by this PC. */
static unsigned end_pc,end_header,end_call;
void xr_pb_origin(unsigned address,unsigned called,unsigned first){
    end_pc=xr_pb_writer?xr_pb_writer(address):0;
    end_header=first&0xe003ffff;
    end_call=called;
}
static struct { EndSignature key; unsigned count; } end_sites[256];
static unsigned end_used,end_overflow,begin_pc,begin_header,begin_call;
static void audit_end(void){
    EndSignature k={g.prim,immediate?3:g.inline_count?2:g.idx_count?1:0,v.mode,v.shader_prog,
                    {0},begin_pc,begin_header,begin_call};
    for(unsigned i=0;i<16;i++){
        VertexAttr a=g.attr[i];
        if(a.size)k.layout[i]=a.type|(a.size<<4)|(a.stride<<8);
    }
    unsigned i=0;
    while(i<end_used&&memcmp(&k,&end_sites[i].key,sizeof k))i++;
    if(i==256){end_overflow++;return;}
    if(i==end_used){
        end_sites[i].key=k;end_used++;
        xr_telemetry_note("telemetry=pb_origin id=%u prim=%u kind=%u mode=%x shader=%x writer=%08x first=%08x call=%u",
            i,k.prim,k.kind,k.mode,k.shader,k.source,k.header,k.called);
        for(unsigned j=0;j<16;j++)if(k.layout[j])
            xr_telemetry_note("telemetry=pb_layout id=%u attr=%u format=%x",i,j,k.layout[j]);
    }
    end_sites[i].count++;
}
static void audit_totals(void){
    for(unsigned i=0;i<end_used;i++)if(end_sites[i].count){
        xr_telemetry_note("telemetry=pb_count flips=%u id=%u n=%u",audit_frames,i,end_sites[i].count);
        end_sites[i].count=0;
    }
    if(end_overflow)xr_telemetry_note("telemetry=pb_overflow count=%u",end_overflow);
}
static bool method(void *ctx,uint32_t sub,uint32_t m,uint32_t p){
    (void)ctx;bool unknown=false;uint32_t klass=0xffff;
    /* Raw stream payload and FLIP belong to the DMA walker. FLIP
     * can close a frame, so never span it with a method timer. */
    bool timed=m!=0x130&&m!=0x1818&&m!=0x1800&&m!=0x1808;
    uint64_t t=timed?OSGetSystemTime():0;
    /* A scalar write inside the run relinquishes the fast path.
     * Kelvin register mirrors are already current for scalar replay. */
    if(assembling&&sub==0&&m!=0x50)assembling=false;
    if(m==0x17fc){
        if(p){begin_pc=end_pc;begin_header=end_header;begin_call=end_call;}
        else if(!fault&&sub<8)audit_end();
    }
    bool ok=method_impl(sub,m,p,&unknown,&klass);
    if(ok){
        audit_method(m,1,0);
        routes[m==0x17fc&&!p?0:1]++;
        if(m==0x130&&!(++audit_frames%60)){
            audit_totals();
            xr_telemetry_note("telemetry=gx2_spans flips=%u submitted=%u cube=%u",audit_frames,split_submits,split_cube);
            xr_telemetry_note("telemetry=gx2_runs flips=%u points=%u lines=%u triangles=%u strips=%u fans=%u quads=%u packets=%u empty=%u",
                audit_frames,grouped[1],grouped[2],grouped[5],grouped[6],grouped[7],grouped[8],run_packets,empty_pairs);
            xr_telemetry_note("telemetry=pb_routes flips=%u scalar_draws=%u scalar_methods=%u ranges=%u payloads=%u tagged_mesh=%u legacy_mesh=%u tagged_batches=%u folded_batches=%u",
                audit_frames,routes[0],routes[1],routes[2],routes[3],routes[4],routes[5],routes[6],routes[7]);}
        subs[sub].value[m/4]=p;subs[sub].valid[m/4]=1;}
    if(timed)xr_profile_method(m==0x17fc&&!p,OSGetSystemTime()-t);
    /* Include early dispatch/context failures, not just emit() failures. */
    if(!ok&&m==0x17fc&&sub<8)log_draw_rejected(&subs[sub],p?"begin":"end",p?p:g.prim);
    xr_telemetry_nv_method(sub,klass,m,p,ok,unknown);return ok;
}
/* Both packet sinks bypass method_impl only for the currently bound
 * Kelvin object or the default unbound synthetic subchannel. */
static inline bool packet_kelvin(uint32_t sub){
    if(fault||sub>=8||xr_nv2a_channel(device)!=channel)return false;
    Subchannel *s=subs+sub;
    if(!s->bound)return !sub&&!kelvin_bound;
    return s->object.klass==0x97&&sub==kelvin_sub&&s->object.instance==kelvin_instance;
}
/* Collapse complete, incrementing Kelvin uploads. No action registers,
 * flip, DMA writes or END in these ranges. Validate the entire destination
 * before modifying anything so a bad packet can fault on its exact word. */
static bool stream_payload(uint32_t,uint32_t,const uint8_t *,uint32_t,uint32_t *);
static bool state_packet(uint32_t sub,uint32_t m,const uint8_t *src,
                         uint32_t n,uint32_t *shadow){
    if(assembling&&!sub&&g.prim){
        if(n==1&&m>=0x1800&&m<=0x1818)return stream_payload(sub,m,src,n,shadow);
        /* A single typed register run can end at most one vertex.
         * Use the scalar conversion rules, including signed 2S/4S,
         * packed colors and implicit W, without dispatching each word
         * through the object, timing and DMA layers. */
        unsigned width=m<0x1900?8:m<0x1980?4:m<0x1a00?8:16;
        bool attribute=m>=0x1880&&m<0x1b00&&(m%width)+4*n<=width;
        bool position=(m>=0x1500&&m+4*n<=0x150c)||(m>=0x1518&&m+4*n<=0x1528);
        if((attribute||position)&&packet_kelvin(0)){
            for(unsigned k=0;k<n;k++){
                unsigned val=stream_word(src+4*k);
                if(!immediate_attr(m+k*4,val))return false;
                shadow[k]=subs[0].value[m/4+k]=val;
                subs[0].valid[m/4+k]=1;
            }
            xr_telemetry_nv_kelvin_range(0,m,shadow,n);
            return true;
        }
    }
    const uint32_t end=m+n*4;
    bool rows=!(m&15)&&!(n&3);
    bool transform=rows&&m>=0x680&&end<=0x6c0;
    bool code=rows&&m>=0xb00&&end<=0xb80;
    bool constants=rows&&m>=0xb80&&end<=0xc00;
    /* Position W commits a vertex before subsequent attribute writes.
     * Retain scalar ordering when one packet crosses that boundary. */
    bool xyzw=rows&&((m==0x1a00&&n==4)||(m>=0x1a10&&end<=0x1b00));
    bool combiner=(m>=0x260&&end<=0x280)||(m>=0xa60&&end<=0xae0)||
                  (m>=0x1e40&&end<=0x1e60);
    bool offsets=m>=0x1720&&end<=0x1760;
    bool formats=m>=0x1760&&end<=0x17a0;
    if(!(transform||code||constants||xyzw||offsets||formats||combiner)||
       (g.prim&&!xyzw)||!packet_kelvin(sub))return false;
    Subchannel *s=subs+sub;
    if((code&&v.load+n/4>NV2A_VSH_SLOTS)||
       (constants&&v.cload+n/4>NV2A_VSH_CONSTANTS))return false;
    unsigned row=transform?(m-0x680)/16:v.cload;
    unsigned mirrored=(transform||constants)&&row<4?(4-row)*4:0;
    if(mirrored>n)mirrored=n;
    /* Constants 0..3 alias the fixed transform. Let the scalar path
     * report a non-finite component before committing any packet state. */
    for(unsigned i=0;i<mirrored;i++)
        if(!isfinite(as_float(stream_word(src+4*i))))return false;
    uint64_t start=OSGetSystemTime();
    if(xyzw&&m==0x1a00&&g.prim&&!reserve_immediate())return false;
    if(offsets||formats){
        for(unsigned i=0;i<n;i++){
            uint32_t p=stream_word(src+4*i);
            if(offsets){if(!addr(p))return false;}
            else{
                VertexAttr a={.type=p&15,.size=(p>>4)&15};
                if(a.size&&!attr_bytes(a))return false;
            }
        }
    }
    uint32_t *data=s->value+m/4;
    for(unsigned i=0;i<n;i++)shadow[i]=data[i]=stream_word(src+4*i);
    memset(s->valid+m/4,1,n);
    if(mirrored){
        memcpy(matrix+row,data,mirrored*4);
        matrix_mask|=((1u<<mirrored)-1)<<(row*4);
    }
    if(combiner){
        /* Contiguous registers need not be adjacent in the host struct. */
        for(unsigned i=0;i<n;){
            unsigned reg=m+4*i,slot=(reg&31)/4,len=8-slot;
            if(len>n-i)len=n-i;
            memcpy(combiner_row(reg)+slot,data+i,len*4);
            i+=len;
        }
    }else if(code){
        memcpy(v.prog+v.load,data,n*4);
        v.load+=n/4;v.prog_dwords+=n;
    }else if(constants||transform){
        memcpy(v.c+row,data,n*4);
        if(constants){v.cload+=n/4;v.const_dwords+=n;}
    }else if(xyzw){
        unsigned attr=(m-0x1a00)/16;
        memcpy(v.inl+attr,data,n*4);
        inline_attr_mask|=((1u<<(n/4))-1)<<attr;
        if(attr<=3&&attr+n/4>3)rgba_bound=false;
        if(!attr&&g.prim)capture_immediate();
    }else{
        VertexAttr *a=g.attr+(m-(offsets?0x1720:0x1760))/4;
        for(unsigned i=0;i<n;i++){
            uint32_t p=data[i];
            if(offsets)a[i].offset=p;
            else{
                a[i].type=p&15;
                a[i].size=(p>>4)&15;
                a[i].stride=(p>>8)&255;
            }
        }
    }
    xr_profile_method(0,OSGetSystemTime()-start);
    audit_method(m,n,1);routes[2]++;
    xr_telemetry_nv_kelvin_range(sub,m,data,n);
    return true;
}
/* Commit both the cursor and last method word only on complete success.
 * Scalar replay overwrites scratch beyond the cursor and faults at the
 * original word if an interior index is malformed. */
static bool stream_payload(uint32_t sub,uint32_t m,const uint8_t *src,
                           uint32_t count,uint32_t *shadow){
    if(m<0x1800||m>0x1818||(m&7)||!g.prim||immediate||!packet_kelvin(sub))return false;
    if(m==0x1800){
        if(count>(NV_MAX_INDICES-g.idx_count)/2)return false;
        uint16_t *dst=g.idx+g.idx_count;
        /* On Espresso one byte-reversed word load and a halfword
         * rotation supply both U16 indices. Odd destinations keep the
         * halfword stores, with no reads beyond the packet. */
        if(!((uintptr_t)dst&3)){
#pragma GCC unroll 4
            for(uint32_t i=0;i<count;i++){
                uint32_t pair=stream_word(src+4*i);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
                pair=(pair>>16)|(pair<<16);
#endif
                memcpy(__builtin_assume_aligned(dst+2*i,4),&pair,4);
            }
        }else for(uint32_t i=0;i<count;i++){
            uint32_t pair=stream_word(src+4*i);
            dst[2*i]=(uint16_t)pair;
            dst[2*i+1]=(uint16_t)(pair>>16);
        }
        g.idx_count+=2*count;
    }else if(m==0x1808){
        if(count>NV_MAX_INDICES-g.idx_count)return false;
        uint16_t *dst=g.idx+g.idx_count;
        for(unsigned i=0;i<count;i++){
            uint32_t index=stream_word(src+4*i);
            if(index>65535)return false;
            dst[i]=(uint16_t)index;
        }
        g.idx_count+=count;
    }else if(m==0x1810){
        uint32_t used=g.idx_count;
        for(unsigned i=0;i<count;i++)
            if(!append_range(stream_word(src+4*i),&used))return false;
        g.idx_count=used;
    }else if(m==0x1818){
        if(count>NV_MAX_INLINE-g.inline_count)return false;
        uint32_t *dst=g.inline_buf+g.inline_count;
#pragma GCC unroll 4
        for(uint32_t i=0;i<count;i++)dst[i]=stream_word(src+4*i);
        g.inline_count+=count;
    }else return false;
    *shadow=subs[sub].value[m/4]=stream_word(src+4*(count-1));
    subs[sub].valid[m/4]=1;
    audit_method(m,count,1);routes[3]++;
    xr_telemetry_nv_kelvin_stream(sub,m,stream_word(src),count);
    return true;
}
/* A complete indexed mesh can bypass BEGIN / NON_INC / END dispatch.
 * Decode it only under the same producer lock as the scalar executor.
 * The existing emit path owns all clip, texture, combiner and GX2 fences. */
/* An unmodified program never recognizes private mesh records. The
 * producer and consumer agree at device initialization, before any PUT. */
extern bool xr_port_native_draws(void) __attribute__((weak));
static bool native_draws;
static unsigned native_submitted;

/* An engine submission may follow fixed-function or unusual object state.
 * Replay its operations in order without constructing a second packet. */
static unsigned replay_mesh(const XrIndexedDraw *d,bool *ok){
    *ok=xr_nv2a_method(device,0,0x17fc,d->primitive);
    for(unsigned i=0;*ok&&i<d->lengths[0];i++)
        *ok=xr_nv2a_method(device,0,0x1800,stream_word(d->pairs[0]+4*i));
    if(*ok&&(d->indices&1))*ok=xr_nv2a_method(device,0,0x1808,d->odd);
    if(*ok)*ok=xr_nv2a_method(device,0,0x17fc,0);
    return d->words;
}

/* The command envelope has already validated the full DMA interval.
 * Keep device state transitions, bypass per-word packet dispatch. */
/* A linear array has a known dense mapping. Match the same immutable
 * MEM2 buffers as indexed triangles, without walking the hash remapper.
 * Expanded quads and fans have a different index count. */
static bool finish_arrays(unsigned prim){
    if((v.mode&3)!=2||g.idx_count>XR_INDEX_LIMIT||(prim!=5&&prim!=6))
        return finish_primitive(subs);
    static IndexedMesh linear;
    unsigned n=g.idx_count;
    linear.low=g.idx[0];linear.high=linear.low+n-1;linear.unique=n;
    for(unsigned i=0;i<n;i++){
        linear.ordered[i]=g.idx[i];linear.dense[i]=(uint16_t)i;
    }
    return render_state_supported(subs)&&emit(subs,&linear);
}
/* Adjacent screen triangles and quads with no intervening state share the same
 * material. Limit the merge to complete sprites with the exact active
 * inline stride. Never cross depth/query boundaries or consume a header
 * from the following PUT. */
static unsigned hud_joins;
static unsigned hud_tail(const uint8_t *src,unsigned avail,unsigned used,
                         unsigned count,unsigned *joined){
    if(v.depth_enable||v.shader_prog!=1||subs[0].zpass_enabled||
       count>4096||used>=avail||xr_draw_word(src+4*used)!=0x417fc)return used;
    unsigned stride=0;
    for(unsigned i=0;i<16;i++)if(g.attr[i].size)
        stride+=(attr_bytes(g.attr[i])+3)/4;
    unsigned unit=(g.prim==5?3:4)*stride;
    if(!unit||count%unit)return used;
    while(*joined<31&&used<avail&&xr_draw_word(src+4*used)==0x417fc){
        XrNativeBatch next;
        const uint8_t *data=src+4*(used+1);
        if(xr_compact_batch(data,avail-used-1,&next)!=XR_NATIVE_INLINE_TAG||
           next.prim!=g.prim||next.count%unit||next.count>4096-count)break;
        if(!stream_payload(0,0x1818,data+8,next.count,&device->pgraph.regs[0x1818/4]))break;
        count+=next.count;
        used+=1+next.words;
        (*joined)++;
    }
    return used;
}
static unsigned port_batch(const uint8_t *src,unsigned avail,uint32_t tag,bool *ok){
    XrNativeBatch b;
    bool folded=!tag;
    if(!native_draws)return 0;
    if(folded){
        tag=xr_compact_batch(src,avail,&b);
        if(!tag||g.prim||!packet_kelvin(0)||
           b.count>(tag==XR_NATIVE_ARRAY_TAG?NV_MAX_INDICES:NV_MAX_INLINE))return 0;
    }else if(!xr_native_batch(tag,src,avail,&b))return 0;
    /* Distinguish guest-generated envelopes from native port submissions. */
    routes[folded?7:6]++;
    bool arrays=tag==XR_NATIVE_ARRAY_TAG;
    if(!g.prim&&packet_kelvin(0)&&(arrays?b.count<=NV_MAX_INDICES:b.count*b.arg<=NV_MAX_INLINE)){
        uint64_t begin=OSGetSystemTime();
        unsigned joined=0;
        immediate=false;g.prim=b.prim;g.inline_count=g.idx_count=0;
        if(!arrays){
            unsigned words=b.arg*b.count;
            if(!stream_payload(0,0x1818,src+8,words,&device->pgraph.regs[0x1818/4])){
                g.prim=0;
                goto legacy;
            }
            if(folded&&(b.prim==5||b.prim==8))
                b.words=hud_tail(src,avail,b.words,words,&joined);
        }else{
            g.idx_count=b.count;
#pragma GCC unroll 4
            for(unsigned i=0;i<b.count;i++)g.idx[i]=(uint16_t)(b.arg+i);
            unsigned tail=(b.count-1)&~255u;
            unsigned last=(b.arg+tail)|(((b.count-1)&255)<<24);
            subs[0].value[0x1810/4]=device->pgraph.regs[0x1810/4]=last;
            subs[0].valid[0x1810/4]=1;
            xr_telemetry_nv_kelvin_stream(0,0x1810,b.arg|((b.count<256?b.count-1:255)<<24),1+tail/256);
        }
        subs[0].value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=b.prim;
        subs[0].valid[0x17fc/4]=1;
        *ok=arrays?finish_arrays(b.prim):finish_primitive(subs);
        xr_profile_method(1,OSGetSystemTime()-begin);
        xr_telemetry_nv_kelvin_stream(0,0x17fc,b.prim,1+*ok+joined*2);
        if(*ok&&joined){
            routes[7]+=joined;hud_joins+=joined;
            if(hud_joins==joined||(hud_joins>>10)!=((hud_joins-joined)>>10))
                xr_telemetry_note("telemetry=gx2_hud joined=%u",hud_joins);
        }
        if(!*ok){
            log_draw_rejected(subs,"end",g.prim);
            xr_telemetry_nv_method(0,0x97,0x17fc,0,false,false);
            return b.words;
        }
        subs[0].value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=0;
        g.prim=g.idx_count=g.inline_count=0;
        goto submitted;
    }
legacy:
    *ok=xr_nv2a_method(device,0,0x17fc,b.prim);
    if(*ok&&tag==XR_NATIVE_INLINE_TAG){
        unsigned n=b.arg*b.count;
        if(!stream_payload(0,0x1818,src+8,n,&device->pgraph.regs[0x1818/4]))
            for(unsigned i=0;*ok&&i<n;i++)
                *ok=xr_nv2a_method(device,0,0x1818,stream_word(src+8+i*4));
    }else if(*ok){
        for(unsigned i=0;*ok&&i<b.count;i+=256){
            unsigned span=b.count-i<256?b.count-i:256;
            *ok=xr_nv2a_method(device,0,0x1810,(b.arg+i)|((span-1)<<24));
        }
    }
    if(*ok)*ok=xr_nv2a_method(device,0,0x17fc,0);
submitted:
    if(*ok&&!folded){
        static unsigned issued[2];
        unsigned count=++issued[tag==XR_NATIVE_INLINE_TAG];
        if(count==1||!(count&16383u))
            xr_telemetry_note("telemetry=gx2_batch inline=%u draws=%u prim=%u",tag==XR_NATIVE_INLINE_TAG,count,b.prim);
    }
    return b.words;
}
static unsigned nested_mesh(const uint8_t *src,unsigned avail,uint32_t native,bool *ok){
    if(xr_batch_tag(native))return port_batch(src,avail,native,ok);
    XrIndexedDraw draw;
    if(!native||!native_draws||!xr_native_view(src,avail,&draw))return 0;
    return replay_mesh(&draw,ok);
}

/* Submit a whole validated run on the FIFO owner. Preserve the two
 * register mirrors and exact method accounting, including failure at END. */
/* Consume adjacent RGBA/UV/XYZW tuples as one burst. The scanner
 * has certified every word. Only the final tuple survives in PGRAPH,
 * but each position commits a separate snapshot of the active inputs. */
static inline void mirror_tuple(unsigned slot,uint32_t word){
    device->pgraph.regs[slot]=subs[0].value[slot]=word;
    subs[0].valid[slot]=1;
}
static unsigned draw_run(const uint8_t *src,unsigned avail,bool *ok){
    XrDrawRun run;
    if(g.prim||!packet_kelvin(0)||
       (!xr_draw_run(src,avail,NV_MAX_INDICES,NV_MAX_INLINE,&run)&&
        !xr_attr_run(src,avail,&run)))return 0;
    unsigned at=1;
    g.prim=run.prim;immediate=false;g.inline_count=g.idx_count=0;
    subs[0].valid[0x17fc/4]=1;
    subs[0].value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=g.prim;
    if(!run.count){
        /* Matched, genuinely empty BEGIN/END. No backend call or draw. */
        xr_telemetry_nv_kelvin_stream(0,0x17fc,g.prim,2);
        subs[0].value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=0;
        g.prim=0;empty_pairs++;*ok=true;
        return run.words;
    }
    if(run.kind==XR_RUN_ATTR){
        uint64_t start=OSGetSystemTime();
        while(at<run.words-2){
            const uint8_t *tuple=src+4*at;
            if(xr_ribbon_vertex(tuple,run.words-2-at)){
                do{
                    if(!reserve_immediate()){*ok=false;return at;}
                    inline_attr(0x194c,stream_word(tuple+4));
                    v.inl[9][0]=as_float(stream_word(tuple+12));
                    v.inl[9][1]=as_float(stream_word(tuple+16));
                    v.inl[9][2]=0;v.inl[9][3]=1;
                    for(unsigned k=0;k<4;k++)
                        v.inl[0][k]=as_float(stream_word(tuple+24+4*k));
                    inline_attr_mask|=0x201;
                    capture_immediate();
                    at+=10;tuple+=40;
                }while(xr_ribbon_vertex(tuple,run.words-2-at));
                tuple-=40;
                mirror_tuple(0x194c/4,rgba_word);
                for(unsigned k=0;k<2;k++)mirror_tuple(0x18c8/4+k,stream_word(tuple+12+4*k));
                for(unsigned k=0;k<4;k++)mirror_tuple(0x1a00/4+k,stream_word(tuple+24+4*k));
                continue;
            }
            unsigned h=xr_draw_word(src+4*at++),slot=(h&0x1ffc)>>2,n=h>>18;
            for(unsigned k=0;k<n;k++){
                unsigned value=stream_word(src+4*at++);
                device->pgraph.regs[slot+k]=subs[0].value[slot+k]=value;
                subs[0].valid[slot+k]=1;
                inline_attr((slot+k)*4,value);
            }
            if(h==0x101a00||h==0x81880){
                if(!reserve_immediate()){*ok=false;return at;}
                capture_immediate();
            }
        }
        xr_telemetry_nv_kelvin_stream(0,xr_draw_word(src+4)&0x1ffc,stream_word(src+8),
                                       run.words-3-run.packets);
        xr_profile_method(0,OSGetSystemTime()-start);
    }
    while(at<run.words-2){
        unsigned h=xr_draw_word(src+4*at++),reg=h&0x1ffc,n=h>>18&2047;
        if(n&&!stream_payload(0,reg,src+4*at,n,&device->pgraph.regs[reg/4])){
            *ok=false;
            return at+n;
        }
        at+=n;
    }
    uint64_t start=OSGetSystemTime();
    *ok=finish_primitive(subs);
    xr_profile_method(1,OSGetSystemTime()-start);
    xr_telemetry_nv_kelvin_stream(0,0x17fc,g.prim,1+*ok);
    if(!*ok){
        log_draw_rejected(subs,"end",g.prim);
        xr_telemetry_nv_method(0,0x97,0x17fc,0,false,false);
        return run.words;
    }
    /* emit() advanced g.draws before a following GET_REPORT. Keep the
     * visibility latch when a later CLEAR or state transition reuses it. */
    if(subs[0].zpass_enabled&&g.draws!=subs[0].zpass_draws)subs[0].zpass_count=1;
    grouped[run.prim]++;
    run_packets+=run.packets;
    subs[0].value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=0;
    g.prim=g.idx_count=g.inline_count=0;
    return run.words;
}
/* Snapshot owners may change across a split draw. Never keep a source
 * pointer in the continuation. Rebuild the dense IDs once, at submit,
 * using the exact same cube policy as a contiguous tagged vehicle. */
static unsigned span_draw(const uint8_t *src,unsigned avail,bool *ok){
    if(!avail||!packet_kelvin(0))return 0;
    unsigned p=stream_word(src);
    if(p){
        if(g.prim||!(p==1||p==2||(p>=5&&p<=8)))return 0;
        begin_pc=end_pc;begin_header=end_header;begin_call=end_call;
        assembling=true;immediate=false;g.prim=p;g.idx_count=g.inline_count=0;
        subs[0].valid[0x17fc/4]=1;
        subs[0].value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=p;
        xr_telemetry_nv_kelvin_stream(0,0x17fc,p,1);
        *ok=true;
        return 1;
    }
    if(!assembling||!g.prim)return 0;
    assembling=false;
    uint64_t start=OSGetSystemTime();
    bool populated=g.idx_count||g.inline_count;
    if(!g.inline_count&&g.idx_count&&g.idx_count<=XR_INDEX_LIMIT&&
       (g.prim==5||g.prim==6)&&(v.mode&3)==2){
        static IndexedMesh remapped;
        remapped.low=65535;remapped.high=remapped.unique=0;
        unsigned tag=next_tag();
        for(unsigned i=0;i<g.idx_count;i++)mesh_index(&remapped,i,g.idx[i],tag);
        *ok=render_state_supported(subs)&&emit(subs,&remapped);
    }else *ok=finish_primitive(subs);
    xr_profile_method(1,OSGetSystemTime()-start);
    if(!*ok){
        log_draw_rejected(subs,"end",g.prim);
        xr_telemetry_nv_method(0,0x97,0x17fc,0,false,false);
        return 1;
    }
    if(populated){split_submits++;split_cube+=v.shader_prog==0x61;}
    else empty_pairs++;
    subs[0].value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=0;
    g.prim=g.idx_count=g.inline_count=0;
    xr_telemetry_nv_kelvin_stream(0,0x17fc,0,1);
    return 1;
}
static unsigned indexed_draw(const uint8_t *src,unsigned avail,uint32_t native,bool *ok){
    if(xr_batch_tag(native))return port_batch(src,avail,native,ok);
    if(!native&&native_draws){
        unsigned used=port_batch(src,avail,0,ok);
        if(used)return used;
    }
    XrIndexedDraw draw;
    if(native){
        if(!native_draws || !xr_native_view(src,avail,&draw))return 0;
        if(g.prim || ((v.mode&3)!=2&&(v.mode&3)!=0) || !packet_kelvin(0))return replay_mesh(&draw,ok);
    }else if(g.prim || (v.mode&3)!=2 || !packet_kelvin(0) ||
             !xr_indexed_view(src,avail,&draw)){
        if(!native_draws)return 0;
        unsigned used=draw_run(src,avail,ok);
        return used?used:span_draw(src,avail,ok);
    }
    Subchannel *s=subs;
    /* A complete draw has no control transfers or side-effecting writes
     * before END. Commit the original shadow values, including on errors. */
    static IndexedMesh mesh;
    uint64_t begin=OSGetSystemTime();
    /* Tiny strips stay on the tag remapper. */
    IndexedMesh *mapped=&mesh;
    if(native&&(v.shader_prog==0x61||((v.mode&3)==2&&draw.indices>=48)))mapped=map_atomic(&draw,&mesh);
    else map_indices(&draw,&mesh);
    uint64_t pack=OSGetSystemTime()-begin;
    unsigned last=draw.runs-1;
    uint32_t last_pair=stream_word(draw.pairs[last]+4*(draw.lengths[last]-1));
    immediate=false;
    g.prim=draw.primitive;g.idx_count=draw.indices;g.inline_count=0;
    s->value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=draw.primitive;
    s->value[0x1800/4]=device->pgraph.regs[0x1800/4]=last_pair;
    s->valid[0x17fc/4]=s->valid[0x1800/4]=1;
    if(draw.indices&1){
        s->value[0x1808/4]=device->pgraph.regs[0x1808/4]=draw.odd;
        s->valid[0x1808/4]=1;
    }
    *ok=render_state_supported(s)&&emit(s,mapped);
    xr_profile_batch(pack,0);
    xr_profile_method(1,OSGetSystemTime()-begin);
    xr_telemetry_nv_kelvin_stream(0,0x17fc,draw.primitive,1+*ok);
    xr_telemetry_nv_kelvin_stream(0,0x1800,stream_word(draw.pairs[0]),draw.indices/2);
    if(draw.indices&1)xr_telemetry_nv_kelvin_stream(0,0x1808,draw.odd,1);
    if(!*ok){
        log_draw_rejected(s,"end",g.prim);
        xr_telemetry_nv_method(0,0x97,0x17fc,0,false,false);
        return draw.words;
    }
    s->value[0x17fc/4]=device->pgraph.regs[0x17fc/4]=0;
    g.prim=g.idx_count=g.inline_count=0;
    if(native&&v.shader_prog==0x61){
        static unsigned glass,paint;
        if(xr_vsh_cube_exact(v.shader_prog,g.blend_enable,v.atest_enable))glass++;else paint++;
        if(!((glass+paint)&2047u))xr_telemetry_note("telemetry=gx2_vehicle cube_exact=%u cube_opaque=%u",glass,paint);
    }
    if(native && (++native_submitted==1 || !(native_submitted&16383u)))
        xr_telemetry_note("telemetry=gx2_direct submitted=%u prim=%u count=%u",native_submitted,draw.primitive,draw.indices);
    routes[native?4:5]++;
    indexed_calls++;
    indexed_indices+=draw.indices;
    indexed_unique+=mapped->unique;
    if(indexed_calls==1||!(indexed_calls&65535u))
        xr_telemetry_note("telemetry=gx2_indexed draws=%u indices=%u unique=%u arena=%u",
                          indexed_calls,indexed_indices,indexed_unique,indexed_streams);
    return draw.words;
}
/* Inspect headers on the immutable copy. Reject implicit class changes,
 * control flow, reads/writes of guest synchronization words, queries and
 * any class that can blit or notify. These keep the synchronous live walk. */
static bool linear_kelvin(const uint8_t *data,unsigned bytes){
    for(unsigned i=0;i<bytes;){
        uint32_t w=stream_word(data+i),mode=w&0xe0030003u;
        unsigned n=(w>>18)&0x7ff,sub=(w>>13)&7,first=w&0x1ffc;
        if(native_draws&&xr_batch_tag(w)){
            XrNativeBatch b;
            if(!xr_native_batch(w,data+i+4,(bytes-i)/4-1,&b))return false;
            i+=4*(1+b.words);
            continue;
        }
        if(w==XR_NATIVE_MESH_TAG&&native_draws){
            XrIndexedDraw draw;
            if(!xr_native_view(data+i+4,(bytes-i)/4-1,&draw))return false;
            i+=4*(1+draw.words);
            continue;
        }
        if(mode&&mode!=0x40000000u)return false;
        i+=4;
        if(n>(bytes-i)/4)return false;
        if(!n)continue;
        unsigned last=first+(mode?0:4*(n-1));
        if(subs[sub].bound?subs[sub].object.klass!=0x97:(sub!=0||kelvin_bound))return false;
        /* SET_REFERENCE only writes a PFIFO register. Its read is
         * serialized with the actual completion of the worker. */
        if(first==0x50&&last==first){i+=n*4;continue;}
        if(first<0x100||last>=0x2000||
           (first<=0x1d8&&last>=0x1d4)||
           (first<=NV097_GET_REPORT&&last>=NV097_CLEAR_REPORT_VALUE)||
           (first<=NV097_BACK_END_WRITE_SEMAPHORE_RELEASE&&
            last>=NV097_BACK_END_WRITE_SEMAPHORE_RELEASE))return false;
        i+=n*4;
    }
    return true;
}
static XrPbResult execute(uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words,bool relative){if(words)*words=0;if(!device||fault)return XR_PB_SINK_REJECTED;uint32_t n=0;
    bool nested=walking;walking=true;xr_pb_writes_reset(&writes);
    XrPbResult r=xr_nv2a_walk_streams(device,mem,lo,hi,get,put,budget,&n,relative,method,stream_payload,state_packet,nested?NULL:linear_kelvin,nested?nested_mesh:indexed_draw);
    walking=nested;
    if(nested)xr_pb_writes_reset(&writes);
    if(words)*words=n;
    if(r)fault=true;
    return r;
}
static XrPbResult dma_execute(void *ctx,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t *words,bool relative){
    (void)ctx;
    /* A legal DMA submission can exceed 256 KiB. Size the bounded walk from
     * its validated aperture, allowing a modest number of branch/call visits.
     * Keep a hard upper bound for cyclic or malformed streams. */
    uint64_t budget=hi>lo?(uint64_t)(hi-lo)/4*4:0;
    if(budget<65536)budget=65536;
    if(budget>4u*1024u*1024u)budget=4u*1024u*1024u;
    XrPbResult r=execute(lo,hi,get,put,(uint32_t)budget,words,relative);
    if(r==XR_PB_LIMIT)xr_telemetry_note("telemetry=nv2a_walk_limit lo=%08x hi=%08x get=%08x put=%08x budget=%u relative=%u",lo,hi,get,put,(uint32_t)budget,relative);
    return r;
}
bool xr_pb_init(XrMemory *m,NV2AState *gpu){if(mem||!m||!m->ram||!gpu)return false;mem=m;device=gpu;native_draws=xr_port_native_draws&&xr_port_native_draws();memset(grouped,0,sizeof grouped);assembling=false;split_submits=split_cube=hud_joins=run_packets=empty_pairs=0;end_used=end_overflow=begin_pc=begin_header=begin_call=0;native_submitted=audit_frames=0;memset(routes,0,sizeof routes);memset(audited,0,sizeof audited);indexed_calls=indexed_indices=indexed_unique=indexed_streams=extended_streams=0;immediate=false;imm_high_water=NV_MAX_INLINE/IMM_WORDS;prepare_components();memset(depth_probes,0,sizeof depth_probes);memset(texture_seen,0,sizeof texture_seen);memset(blend_seen,0,sizeof blend_seen);line_smooth_noted=false;memset(&g,0,sizeof g);memset(&v,0,sizeof v);for(unsigned i=0;i<16;i++)v.inl[i][3]=1.f;memset(subs,0,sizeof subs);channel=xr_nv2a_channel(gpu);kelvin_bound=false;kelvin_instance=kelvin_sub=dma_bind_logs=0;memset(matrix,0,sizeof matrix);for(unsigned i=0;i<4;i++)matrix[i][i]=1;matrix_mask=inline_attr_mask=0;fault=texture_enabled=texture_offset_set=texture_format_supported=flip_armed=false;xr_nv2a_set_method_sink(gpu,method,NULL);xr_nv2a_set_dma_sink(gpu,dma_execute,NULL);return true;}
void xr_pb_shutdown(void){if(device){xr_nv2a_worker_stop(device);xr_nv2a_set_dma_sink(device,NULL,NULL);xr_nv2a_set_method_sink(device,NULL,NULL);}stencil_reset();free(imm_storage);imm_storage=NULL;imm_capacity=0;immediate=false;free(transform_vertices);transform_vertices=NULL;transform_capacity=0;free(program_vertices);free(flat_vertices);program_vertices=flat_vertices=NULL;program_capacity=flat_capacity=0;device=NULL;mem=NULL;backend=NULL;}
bool xr_pb_faulted(void){return fault;}
XrPbResult xr_pb_execute(uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words){uint32_t n=0;XrPbResult r=execute(lo,hi,get,put,budget,&n,false);if(words)*words=n;xr_telemetry_nv_walk(r,n);return r;}
