#include <gx2/utils.h>
#include <whb/gfx.h>
#include <stddef.h>
#include <coreinit/cache.h>
#include <gx2r/surface.h>
#include "hal/xboxrecomp_adapter.h"
#include "hal/xr_pool_limits.h"
#include "hal/gx2_wiiu.h"
#include "hal/pvideo.h"
#include "nv2a_pb_state.h"
#include "nv2a_combiner.h"
#include "nv2a_wiiu_combiner_variant.h"
extern int nv2a_pb_dither_enabled(void);
extern float nv2a_pb_point_size(void);
extern void xr_telemetry_note(const char *,...) __attribute__((weak));
extern void xr_telemetry_checkpoint(void) __attribute__((weak));
extern uint64_t nv2a_pb_ram_epoch(void) __attribute__((weak));
extern bool nv2a_pb_ram_dirty(uint64_t,uint32_t,uint32_t,uint32_t *,uint32_t *) __attribute__((weak));
#include "hal/kelvin_texel.h"
#include "hal/kelvin_clip.h"
#include "nv2a_arena.h"
#include "rear_view.h"
#include "nv2a_wiiu_vertex.h"
#include <coreinit/cache.h>
#include <coreinit/mutex.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <math.h>
static unsigned cache_limit,evictions;
extern void xr_profile_video_upload(uint32_t,uint64_t) __attribute__((weak));
static uint64_t snapshot_ticks,upload_ticks;
/* All pushbuffer data is copied on the ack thread. Only the presenter calls GX2. */
enum { BUDGET=48*1024*1024, MAX_COMMANDS=4096, MAX_PENDING=96, QUEUE_BUDGET=128*1024*1024 };
typedef enum { COLOR, DEPTH, DRAW } Kind;
/* Frame owns immutable MEM2 runs from producer allocation through the
 * presenter's completion fence. A growth run never relocates older draws. */
typedef struct MeshRun {
    struct MeshRun *next;
    unsigned capacity,used,view,stride;
    uint8_t data[] __attribute__((aligned(GX2_VERTEX_BUFFER_ALIGNMENT)));
} MeshRun;
_Static_assert(GX2_VERTEX_BUFFER_ALIGNMENT%GX2_INDEX_BUFFER_ALIGNMENT==0,
               "arena base must also align indices");
_Static_assert(offsetof(MeshRun,data)%GX2_VERTEX_BUFFER_ALIGNMENT==0,
               "mesh storage must start aligned");
/* Only immutable texture input is shared. A queued command pins
 * the bytes, never a GX2 allocation. Removal and acquisition serialize
 * through the short queue lock. Release can run under that lock. */
typedef struct TextureSource {
    atomic_uint refs;
    struct TextureSource *next;
    unsigned owners;
    HalSourceAge age;
    bool prepared;
    uint32_t offset;
    size_t length;
    unsigned source_tag;
    uint8_t data[] __attribute__((aligned(8)));
} TextureSource;
static TextureSource *source_index[4096];
static unsigned hot_index(uint32_t offset){return ((offset>>4)*2654435761u)>>20;}
static void source_drop(TextureSource *s){
    if(atomic_fetch_sub_explicit(&s->refs,1,memory_order_acq_rel)==1)free(s);
}
typedef struct {
    HalGX2Texture planes[3];
    atomic_uint refs;
    unsigned offset,w,h,pitch;
    uint8_t edges[16];
    bool published,dirty;
    OSTime staging;
} Movie;
enum { MOVIE_SLOTS=MAX_PENDING+4 };
static Movie movies[MOVIE_SLOTS];
static WHBGfxShaderGroup movie_shader;
static bool movie_ready;
static unsigned last_movie_w,last_movie_h;
static bool movie_consumed;
/* The producer alone inserts/replaces. A queued draw pins both buffers
 * until the frame fence. Only the presentation thread invalidates GX2. */
typedef struct {
    atomic_uint refs;
    MeshRun *run;
    void *allocation;
    unsigned bytes,vc,ic,signature,layout;
    bool dirty;
} Geometry;
enum { GEO_SLOTS=2048,GEO_LIMIT=16*1024*1024 };
static Geometry sectors[GEO_SLOTS];
static unsigned geo_bytes,geo_hits,geo_fills,geo_fetch,early_hits;
typedef struct Cmd {
    Geometry *resident;
    Movie *movie;
    TextureSource *pin;
    struct Cmd *next,*tex_next,*surface_next,*checked_tail;
    uint64_t validated_epoch,tex_epoch;
    uint8_t fetch_id;
    bool matrix,lighting,fogged,projected,native,cube_face,cube_target,pooled,raw,raw_rgba,skin,rear_sprite,raster;
    Kind kind;
    uint32_t surface,target_w,target_h,target_pitch,target_format,target_zeta;
    struct Cmd *rt_owner,*rt_source,*extra[6];
    unsigned four;
    uint8_t *rt_initial;
    bool rt_needed,rt_seed,hd;
    float rgba[4],depth;
    uint8_t *vertices,*indices,*tex;
    MeshRun *run;
    unsigned view,base_vertex;
    uint32_t vc,ic,texture_offset,texture_guest_format,texture_fail;
    HalTexMipLevel mip;
    unsigned mip_count,p8_length;
    uint32_t p8_palette;
    size_t texture_bytes,packed_bytes;
    uint8_t *packed_source;
    uint32_t mip_filter,mip_control;
    bool filtered,guest_draw,yuv,shared_tex,force_alpha;
    GX2TexBorderType border;
    GX2TexClampMode clamp_u,clamp_v;
    /* Draw only. Additional sampler records never read this suffix. */
    float mvp[16],stream_params[48];
    float factors[19][4];
    HalNvDrawState state;
} Cmd;
/* The push-buffer producer initializes records on demand. Ownership
 * transfers intact to the presentation queue. */
enum { DRAW_PAGE=32 };
typedef struct DrawPage {struct DrawPage *next;unsigned used;Cmd records[DRAW_PAGE];} DrawPage;
typedef struct {Cmd *head,*tail;MeshRun *runs;DrawPage *pages;unsigned reserved,payload,used;size_t bytes;unsigned count;bool bad,video;uint32_t surface;
    uint64_t guest_ticks,dma_ticks,decode_ticks,phases[17];
    unsigned snapshot_hits,bc_pins,p8_pins,static_hits;
    uint64_t verify_ticks;
    uint32_t heading;
    float rear_vp[16];
    bool rear_pose,rear_repeat,rear_rendered;
} Frame;
extern uint32_t hal_xr_rear_heading(void) __attribute__((weak));
extern void hal_xr_rear_position(float *) __attribute__((weak));
extern bool hal_xr_rear_repeat(void) __attribute__((weak));
extern bool hal_xr_aux_mirror(void) __attribute__((weak));
/* The standalone adapter contract does not require a core telemetry sink. */
extern void xr_profile_flip(uint64_t *,uint64_t *,uint64_t *) __attribute__((weak));
extern void xr_profile_present(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,const uint64_t *) __attribute__((weak));
typedef struct {uint32_t offset,format,w,h;} ProbeKey;
static struct {bool zpass;uint32_t zpass_pixels;Cmd *tex_head[256],*surface_head[256],*surface_tail[256];ProbeKey seen[10];unsigned probes,initial_draws;uint32_t load_formats;
    /* Producer-owned 64 KiB tiles covering the guest physical aperture. */
    uint32_t frame,targets[2][64],last_target_first,last_target_end;
    /* Only PFIFO writes these counters. Observers must not contend with
     * frame retirement just to count a draw. */
    atomic_uint accepted,clip_diffuse,four_submitted;
    /* Display-owner resources, independent of the pending frame lock. */
    HalGX2Texture white;
    WHBGfxShaderGroup native_owner,native_scene;
    GX2VertexShader native_vs;
    GX2PixelShader native_ps;
    bool native_loaded;
    unsigned prepared,probe_draw_frames;
    bool geometry_seen,quad_checked;
    OSMutex page_lock;DrawPage *spare;unsigned spare_count,page_hits;
    OSMutex lock;bool registered;HalXrNvConfig cfg;Frame pending[MAX_PENDING],build;unsigned pending_head,pending_count,video_frames;size_t pending_bytes;unsigned arena_hint;HalXrPoolLimits limits;HalXrNvStats stats;WHBGfxShaderGroup four_shader[NV2A_GSH_COUNT];bool four_loaded[NV2A_GSH_COUNT];const struct nv2a_pb_backend *previous;} a;
/* The immutable vertex and index snapshots have the same lifetime.
 * Both strides are word aligned, including at the 65536 vertex limit. */
static inline void count_draw(atomic_uint *value){
    atomic_store_explicit(value,atomic_load_explicit(value,memory_order_relaxed)+1,memory_order_relaxed);
}
static unsigned stream_stride(const Cmd *c){return c->raw&&!c->skin?32u:c->four?80u:40u;}
static bool alloc_mesh(Cmd *c){
    size_t n=(size_t)c->vc*stream_stride(c);
    /* A tight arena may spill a raw draw. Retain the aligned storage
     * until the same frame fence as a normal MeshRun. */
    if(c->raw){
        n=(n+GX2_INDEX_BUFFER_ALIGNMENT-1u)&~(GX2_INDEX_BUFFER_ALIGNMENT-1u);
        c->vertices=MEMAllocFromDefaultHeapEx(n+2u*c->ic,GX2_VERTEX_BUFFER_ALIGNMENT);
    }else c->vertices=malloc(n+2u*c->ic);
    hal_gx2_alloc_note("mesh_fallback",c->vertices,n+2u*c->ic);
    if(!c->vertices)return false;
    c->indices=c->vertices+n;
    return true;
}
/* Probe by samples, accept only full vertex AND index equality. Never
 * alias mutable guest pointers or replace an in-flight generation. */
static inline bool same_vertex_bytes(const uint8_t *lhs,const uint8_t *rhs,unsigned bytes){
    /* The allocation contains exactly vc complete 32-byte records. */
    for(unsigned off=0;off<bytes;off+=32){
        uint32_t delta=0;
#pragma GCC unroll 8
        for(unsigned i=0;i<32;i+=4){
            uint32_t x,y;
            memcpy(&x,lhs+off+i,4);memcpy(&y,rhs+off+i,4);
            delta|=x^y;
        }
        if(delta)return false;
    }
    return true;
}
/* Borrow a producer-owned candidate for the current synchronous draw.
 * The core must validate the full vertex payload before using it. Only
 * resident_mesh publishes it to the consumer and takes a fence ref. */
const void *hal_xr_mesh_candidate(unsigned hash,unsigned vc,unsigned ic,const uint16_t *ids,unsigned layout){
    if(vc<192||vc>4096||!ic||ic>8192)return NULL;
    unsigned off=(vc*32u+255u)&~255u;
    Geometry *pair=sectors+((hash>>21)&~1u);
    for(unsigned way=0;way<2;way++){
        Geometry *g=pair+way;
        if(g->signature==hash&&g->layout==layout&&g->run&&g->vc==vc&&g->ic==ic&&
           !memcmp(g->run->data+off,ids,ic*2u))return g->run->data;
    }
    return NULL;
}
static bool resident_mesh(Cmd *c,const void *vertices,const uint16_t *ids){
    /* Rebinding an independent MEM2 allocation for a small strip costs
     * more than rebasing its indices in the already populated arena.
     * Keep small or moving passes on shared, sequential storage. */
    if(c->vc<192||c->vc>4096||!c->ic||c->ic>8192)return false;
    unsigned vb=c->vc*32u,ib=2*c->ic,off=(vb+255u)&~255u;
    const uint8_t *src=vertices;
    uint32_t x,y;
    memcpy(&x,src,4);memcpy(&y,src+vb-32,4);
    uint32_t middle;
    memcpy(&middle,src+((c->vc>>1)*32u)+4,4);
    unsigned hash=(x^(y*33u)^middle^c->vc^(c->ic<<16))*2654435761u;
    /* Two resident ways per bucket. Two sectors with the same end
     * points must not continually evict each other. Never rely on the
     * signature alone for mutable guest data. */
    unsigned slot=(hash>>21)&~1u;
    Geometry *g=&sectors[slot],*other=g+1;
    /* The single producer borrowed this exact allocation during the
     * current draw. The indices were compared in the lookup. */
    if(other->run&&other->run->data==src)g=other;
    if(g->run&&g->run->data==src){
        ++early_hits;
        ++geo_hits;
        goto pin;
    }
    if(other->signature==hash && (g->signature!=hash ||
       (other->run&&other->vc==c->vc&&other->ic==c->ic&&
        same_vertex_bytes(other->run->data,src,vb)&&!memcmp(other->run->data+off,ids,ib))))
        g=other;
    else if(g->signature!=hash&&g->run&&
            (!other->run||atomic_load_explicit(&g->refs,memory_order_acquire)))
        g=other;
    if(g->run&&g->vc==c->vc&&g->ic==c->ic&&
       same_vertex_bytes(g->run->data,src,vb)&&!memcmp(g->run->data+off,ids,ib)){
        ++geo_hits;
    }else{
        /* Admit only repeat candidates. A one-frame effect should not
         * compete with the track for resident storage. */
        if(g->signature!=hash){g->signature=hash;return false;}
        if(atomic_load_explicit(&g->refs,memory_order_acquire))return false;
        unsigned want=off+ib+sizeof(MeshRun)+511;
        if(want>g->bytes){
            if(want>GEO_LIMIT-geo_bytes+g->bytes)return false;
            void *ptr=MEMAllocFromDefaultHeapEx(want,256);
            if(!ptr)return false;
            if(g->allocation)MEMFreeToDefaultHeap(g->allocation);
            geo_bytes+=want-g->bytes;g->allocation=ptr;g->bytes=want;
            uintptr_t data=((uintptr_t)ptr+offsetof(MeshRun,data)+255u)&~(uintptr_t)255;
            g->run=(MeshRun *)(data-offsetof(MeshRun,data));
        }
        MeshRun *run=g->run;
        run->used=off+ib;run->view=0;run->stride=32;run->capacity=run->used;run->next=NULL;
        memcpy(run->data,src,vb);memcpy(run->data+off,ids,ib);
        DCFlushRange(run->data,run->used);
        g->vc=c->vc;g->ic=c->ic;g->layout=c->fetch_id>>1;g->dirty=true;++geo_fills;
    }
pin:
    atomic_fetch_add_explicit(&g->refs,1,memory_order_relaxed);
    c->resident=g;c->run=g->run;c->vertices=g->run->data;c->indices=c->vertices+off;
    c->base_vertex=c->view=0;c->native=true;
    if(xr_telemetry_note&&!((geo_hits+geo_fills)&8191u))
        xr_telemetry_note("telemetry=gx2_resident hits=%u fills=%u bytes=%u guest_fetch=%u early_hits=%u",
                          geo_hits,geo_fills,geo_bytes,geo_fetch,early_hits);
    return true;
}
static void release_runs(MeshRun *run){
    while(run){MeshRun *next=run->next;MEMFreeToDefaultHeap(run);run=next;}
}
/* Keep fetch ranges local. A whole-frame binding makes drivers validate
 * megabytes of unrelated geometry for every small draw. Larger meshes
 * always get a dedicated view with a zero base and the full U16 range. */
/* One shared fetch view addresses up to 32768 short or 13107 long vertices.
 * Preserve the U16 base constraint even on a mixed-index frame. */
/* Batch equal strides up to the entire U16 fetch domain. This changes
 * bindings only: primitive boundaries, base indices and ordering survive. */
static inline unsigned fetch_window(unsigned stride){return stride<<16;}
static bool plan_stream(Cmd *c,bool preview){
    Frame *f=&a.build;
    const unsigned stride=stream_stride(c);
    const unsigned vb=c->vc*stride,ib=c->ic*2;
    MeshRun *run=f->runs;
    unsigned view=run?run->used:0,start=view;
    if(run&&run->stride==stride){
        unsigned rel=(run->used-run->view+stride-1)/stride*stride;
        if(rel+vb<=fetch_window(stride)){view=run->view;start=view+rel;}
    }
    const unsigned imask=GX2_INDEX_BUFFER_ALIGNMENT-1u,vmask=GX2_VERTEX_BUFFER_ALIGNMENT-1u;
    unsigned index=(start+vb+imask)&~imask;
    unsigned end=(index+ib+vmask)&~vmask;
    if(!run||end>run->capacity){
        view=start=0;index=(vb+imask)&~imask;end=(index+ib+vmask)&~vmask;
        /* A burst used to split into one flush/invalidate pair per 512 KiB.
         * Grow overflow runs geometrically. The existing MEM2 budget and
         * fragmented-heap retry below still bound all reservations. */
        unsigned cap=a.arena_hint;
        if(run){
            /* The producer publishes one flush per run, including indices.
             * Let bursts grow to 4 MiB before splitting the next range. */
            cap=run->capacity<2*1024*1024?2*run->capacity:4*1024*1024;
            if(cap<512*1024)cap=512*1024;
        }
        if(cap<end)cap=end;
        cap=(cap+65535)&~65535u;
        unsigned available=a.limits.arena_bytes-f->reserved;
        if(cap>available)cap=available;
        if(cap<end)return !preview&&alloc_mesh(c);
        for(;;){
            run=MEMAllocFromDefaultHeapEx(sizeof *run+cap,GX2_VERTEX_BUFFER_ALIGNMENT);
            hal_gx2_alloc_note("vertex_run",run,sizeof *run+cap);
            if(run&&!((uintptr_t)run&vmask)&&(uintptr_t)run>=0x10000000u&&(uintptr_t)run<=0x50000000u-cap-sizeof *run)break;
            if(run)MEMFreeToDefaultHeap(run);
            cap=hal_xr_retry_capacity(cap,end);
            if(!cap)return !preview&&alloc_mesh(c);
        }
        run->capacity=cap;run->used=run->view=run->stride=0;run->next=f->runs;
        f->runs=run;f->reserved+=cap;
    }
    c->run=run;c->vertices=run->data+start;c->indices=run->data+index;
    if(preview)return true;
    run->view=c->view=view;run->stride=stride;
    c->base_vertex=(start-view)/stride;
    f->payload+=vb+ib;f->used+=end-run->used;run->used=end;
    return true;
}
static bool alloc_stream(Cmd *c){return plan_stream(c,false);}
/* The PFIFO producer has exclusive access to the uncommitted tail.
 * Size for the worst case before deduplication. The actual allocation
 * commits only referenced vertices and the final triangulated indices.
 * A rejected batch leaves no cursor, payload or ownership to unwind. */
static uint32_t *reserve_stream(unsigned vertices,unsigned indices,bool extended){
    if(!a.registered||a.build.bad||!vertices||vertices>65536||
       !indices||indices>NV_MAX_INDICES)return NULL;
    Cmd preview;
    /* Initialize every input to stream_stride. Avoid clearing the much
     * larger draw descriptor just to examine a candidate slice. */
    preview.raw=true;preview.skin=extended;preview.four=1;
    preview.vc=vertices;preview.ic=indices;
    return plan_stream(&preview,true)?(uint32_t *)preview.vertices:NULL;
}
uint32_t *hal_xr_stream32_reserve(unsigned vertices,unsigned indices){
    return reserve_stream(vertices,indices,false);
}
uint32_t *hal_xr_stream80_reserve(unsigned vertices,unsigned indices){
    return reserve_stream(vertices,indices,true);
}
static void release_sampler(Cmd *c){
    if(!c->pin)free(c->packed_source);
    if(c->pin)source_drop(c->pin);
    else if(!c->shared_tex)free(c->tex);
}
/* Only command metadata is reusable. GPU buffers and texture references
 * retain their normal fence lifetimes. Never acquire a.lock from here:
 * queue overflow may retire a frame with that lock already held. */
static DrawPage *page_acquire(void){
    OSLockMutex(&a.page_lock);
    DrawPage *p=a.spare;
    if(p){a.spare=p->next;a.spare_count--;a.page_hits++;}
    OSUnlockMutex(&a.page_lock);
    return p?p:malloc(sizeof *p);
}
static void pages_return(DrawPage *p){
    if(!p)return;
    OSLockMutex(&a.page_lock);
    while(p&&a.spare_count<(1024u*1024u)/sizeof *p){
        DrawPage *next=p->next;
        p->next=a.spare;a.spare=p;a.spare_count++;p=next;
    }
    OSUnlockMutex(&a.page_lock);
    while(p){DrawPage *next=p->next;free(p);p=next;}
}
static void pages_shutdown(void){
    if(xr_telemetry_note)xr_telemetry_note("telemetry=gx2_pages hits=%u retained=%u",a.page_hits,(unsigned)(a.spare_count*sizeof(DrawPage)));
    while(a.spare){DrawPage *p=a.spare;a.spare=p->next;free(p);}
    a.spare_count=0;
}
static Cmd *alloc_draw(unsigned n){
    Frame *f=&a.build;
    DrawPage *p=f->pages;
    if(!p||n>DRAW_PAGE-p->used){
        if(sizeof *p>BUDGET-f->bytes)return calloc(n,sizeof(Cmd));
        p=page_acquire();
        if(!p)return calloc(n,sizeof(Cmd));
        p->used=0;
        p->next=f->pages;f->pages=p;f->bytes+=sizeof *p;
    }
    Cmd *c=p->records+p->used;
    p->used+=n;
    memset(c,0,sizeof *c);
    for(unsigned i=1;i<n;i++)memset(c+i,0,offsetof(Cmd,mvp));
    c->pooled=true;
    return c;
}
static void free_cmd(Cmd *c){
    if(!c)return;
    if(c->resident)atomic_fetch_sub_explicit(&c->resident->refs,1,memory_order_release);
    if(c->movie)atomic_fetch_sub(&c->movie->refs,1);
    for(unsigned i=0;i<6&&c->extra[i];i++)release_sampler(c->extra[i]);
    if(!c->run&&c->vertices){
        if(c->raw)MEMFreeToDefaultHeap(c->vertices);else free(c->vertices);
    }
    free(c->rt_initial);
    release_sampler(c);
    if(!c->pooled)free(c);
}
static void free_frame(Frame *f){
    Cmd *c=f->head;
    while(c){Cmd *next=c->next;free_cmd(c);c=next;}
    pages_return(f->pages);
    release_runs(f->runs);memset(f,0,sizeof *f);
}
enum {REJECT_BUDGET=1,REJECT_DRAW_STATE,REJECT_COMBINER,REJECT_SHADER,REJECT_CLIP,REJECT_ALLOC,REJECT_VERTEX,REJECT_TEXTURE,REJECT_CLEAR};
static void reject(unsigned reason,uint32_t detail){
    a.build.bad=true;OSLockMutex(&a.lock);
    if(!a.stats.rejected)a.stats.first_reject=reason;
    a.stats.last_reject=reason;a.stats.reject_detail=detail;a.stats.rejected++;
    OSUnlockMutex(&a.lock);
}
/* Producer-only indices. Keep surface history in command order so
 * changes in pitch, format and ownership retain their alias checks. */
static unsigned bucket(uint32_t addr){return ((addr>>6)*2654435761u)>>24;}
static bool append(Cmd *c,size_t bytes){
    if(a.build.bad){free_cmd(c);return false;}
    if(a.build.count>=MAX_COMMANDS||bytes>BUDGET-a.build.bytes){
        free_cmd(c);
        reject(REJECT_BUDGET,a.build.count>=MAX_COMMANDS ? 0x80000000u|a.build.count : (uint32_t)(a.build.bytes+bytes));
        return false;
    }
    unsigned h=bucket(c->surface);
    if(a.surface_tail[h])a.surface_tail[h]->surface_next=c;else a.surface_head[h]=c;
    a.surface_tail[h]=c;
    for(unsigned i=0;i<7;i++){
        Cmd *x=i?c->extra[i-1]:c;
        if(!x)break; /* extra samplers are always consecutive */
        if(!x->tex||x->shared_tex)continue;
        h=bucket(x->texture_offset);
        x->tex_next=a.tex_head[h];a.tex_head[h]=x;
    }
    if(a.build.tail)a.build.tail->next=c;else a.build.head=c;a.build.tail=c;a.build.count++;a.build.bytes+=bytes;return true;}
static uint32_t le32(const uint8_t *b){return (uint32_t)b[0]|(uint32_t)b[1]<<8|(uint32_t)b[2]<<16|(uint32_t)b[3]<<24;}
static void put32(uint8_t *b,uint32_t v){for(unsigned i=0;i<4;i++)b[i]=(uint8_t)(v>>(8*i));}
static void putf(uint8_t *b,float f){uint32_t v;memcpy(&v,&f,4);put32(b,v);}
static float readf(const uint8_t *b){uint32_t v=le32(b);float f;memcpy(&f,&v,4);return f;}
/* D3DCOLOR and combiner constants are both numeric ARGB. Read the
 * guest DWORD once before unpacking. UB_OGL is already bytewise RGBA. */
static bool read_guest(uint32_t p,void *dst,size_t n){return n<=UINT32_MAX&&p<=UINT32_MAX-(uint32_t)(n?n-1:0)&&a.cfg.read(a.cfg.context,p,dst,n);}
/* Program outputs are tightly packed in index order by program_batch.
 * Verify the full layout before skipping generic sparse attribute decode. */
/* D3DCOLOR factors use the same UNORM conversion as nv2a_rc_unpack.
 * Cmd is zero-initialized, so unset combiner stages need no stores. */
static float factor_channel[256];
static inline void unpack_factor(uint32_t word,float dst[4]){
    if(!word)return;
    dst[0]=factor_channel[word>>16&255];dst[1]=factor_channel[word>>8&255];
    dst[2]=factor_channel[word&255];dst[3]=factor_channel[word>>24];
}
static bool packed_program(const struct nv2a_pb_draw *d,unsigned lo,unsigned hi){
    if(!d->inline_data||!d->inline_buf||lo||d->inline_bytes!=(hi+1u)*80u)return false;
    static const unsigned slot[]={0,3,4,9,10,11,12},offset[]={0,16,64,32,40,48,56};
    for(unsigned i=0;i<7;i++){
        const VertexAttr *a=&d->attr[slot[i]];
        if(a->offset!=offset[i]||a->stride!=80||a->type!=2||a->size!=(i<3?4:2))return false;
    }
    return true;
}
static bool attr(const struct nv2a_pb_draw *d,unsigned slot,unsigned index,float out[4]){
    const VertexAttr *v=&d->attr[slot];out[0]=out[1]=out[2]=0;out[3]=1;if(!v->size)return true;
    if(v->size>4)return false;
    unsigned n;
    switch(v->type){case 0:n=4;break;case 2:n=4*v->size;break;case 4:n=v->size;break;case 1:case 5:n=2*v->size;break;case 6:if(v->size!=1)return false;n=4;break;default:return false;}
    uint64_t off=(uint64_t)v->offset+(uint64_t)index*v->stride;uint8_t b[16];
    if(d->inline_data){/* inline_buf contains host-native decoded dwords, not guest-order bytes. */
        if(off+n>d->inline_bytes||!d->inline_buf)return false;
        if(v->type==2&&!(off&3)){
            memcpy(out,d->inline_buf+off/4,n);
            for(unsigned k=0;k<v->size;k++)if(!isfinite(out[k]))return false;
            return true;
        }
        for(unsigned i=0;i<n;i++){uint64_t pos=off+i;b[i]=(uint8_t)(d->inline_buf[pos/4]>>(8*(pos%4)));}
    }else if(off>UINT32_MAX||!read_guest((uint32_t)off,b,n))return false;
    if(v->type==6){nv2a_cmp_decode(le32(b),out);return true;}
    if(v->type==0){nv2a_rc_unpack(le32(b),out);return true;}
    for(unsigned i=0;i<v->size;i++){
        if(v->type==2)out[i]=readf(b+4*i);
        else if(v->type==4)out[i]=b[i]/255.f;
        else{int16_t s=(int16_t)((uint16_t)b[2*i]|(uint16_t)b[2*i+1]<<8);out[i]=v->type==1?fmaxf(-1,s/32767.f):s;}
        if(!isfinite(out[i]))return false;
    }return true;
}
/* Exact representable subset: final A*B with C=D=0, G=source alpha;
 * optional one general stage AB -> R0 for both RGB and alpha. */
typedef enum { RC_COLOR, RC_TEXTURE, RC_TEXTURE_CONSTANT_ALPHA, RC_MODULATE, RC_UNKNOWN } Rc;
static bool pair(uint32_t w,unsigned x,unsigned y){unsigned p=NV2A_RC_IN(w,0),q=NV2A_RC_IN(w,1);return ((p==x&&q==y)||(p==y&&q==x))&&!NV2A_RC_IN(w,2)&&!NV2A_RC_IN(w,3);}
static bool final_source(uint32_t w,unsigned x){return w==x||pair(w,x,0x20);}
static Rc classify(const struct nv2a_pb_vsh *v,bool tex){
    if(!v->rc_set)return tex?RC_MODULATE:RC_COLOR;
    /* Final C = R0, G = R0.a. AB passes RGB and optionally scales alpha. */
    if(v->rc_ctl==0x11101&&v->rc_fcw0==0xc00&&v->rc_fcw1==0x1c80&&
       v->rc_cicw[0]==0xc8200000&&v->rc_cocw[0]==0xc0&&v->rc_aocw[0]==0xc0){
        if(v->rc_aicw[0]==0xd8301010)return RC_TEXTURE;
        if(v->rc_aicw[0]==0xd8d11010)return RC_TEXTURE_CONSTANT_ALPHA;
    }
    unsigned stages=NV2A_RC_CTL_STAGES(v->rc_ctl);
    if(v->rc_fcw1&0xffff007fu)return RC_UNKNOWN; /* E/F and flags unused */
    unsigned g=(v->rc_fcw1>>8)&255;
    if(stages==0){if(final_source(v->rc_fcw0,4)&&g==0x14)return RC_COLOR;if(final_source(v->rc_fcw0,8)&&g==0x18)return RC_TEXTURE;}
    if(stages==1&&final_source(v->rc_fcw0,12)&&g==0x1c&&(v->rc_cocw[0]==0xc0||v->rc_cocw[0]==0xc00)&&(v->rc_aocw[0]==0xc0||v->rc_aocw[0]==0xc00)){
        if(pair(v->rc_cicw[0],4,8)&&pair(v->rc_aicw[0],0x14,0x18))return RC_MODULATE;
        if(pair(v->rc_cicw[0],4,0x20)&&pair(v->rc_aicw[0],0x14,0x20))return RC_COLOR;
        if(pair(v->rc_cicw[0],8,0x20)&&pair(v->rc_aicw[0],0x18,0x20))return RC_TEXTURE;
    }return RC_UNKNOWN;
}
static bool clamp_mode(unsigned mode,GX2TexClampMode *out){
    switch(mode){case 1:*out=GX2_TEX_CLAMP_MODE_WRAP;return true;case 2:*out=GX2_TEX_CLAMP_MODE_MIRROR;return true;case 3:*out=GX2_TEX_CLAMP_MODE_CLAMP;return true;case 4:*out=GX2_TEX_CLAMP_MODE_CLAMP_BORDER;return true;default:return false;}
}
static bool packed_font(uint32_t f){switch(f){
    case 0x00:case 0x13:case 0x19:case 0x1f:case 0x02:case 0x04:case 0x05:
    case 0x03:case 0x1c:case 0x1a:case 0x10:case 0x11:case 0x1d:case 0x20:return true;
    default:return false;}}
/* A compressed or Morton snapshot is immutable for a single serialized DMA walk.
 * A nested walk, M2M, notifier or release advances the RAM epoch. Dynamic
 * images and unversioned readers always take the exact comparison path. */
static uint64_t snapshot_epoch(unsigned color){
    return (color==6||color==7||color==0x0b||color==0x0c||color==0x0e||
            color==0x0f||color==0x28||nv2a_tex_size_from_format(color))&&nv2a_pb_ram_epoch?
           nv2a_pb_ram_epoch():0;
}
static const uint8_t *guest_span(uint32_t address,size_t bytes){
    if(!a.cfg.read_span||!bytes||bytes-1>UINT32_MAX-address)return NULL;
    return a.cfg.read_span(a.cfg.context,address,bytes);
}
/* Full-frame, display-only producer. Publication and draw capture share the
 * queue mutex. A draw pins all planes through the frame retirement fence. */
static void movie_free(Movie *m){
    for(unsigned i=0;i<3;i++){
        GX2Surface *s=&m->planes[i].texture.surface;
        if(s->image)MEMFreeToDefaultHeap(s->image);
        m->planes[i]=(HalGX2Texture){0};
    }
    m->published=false;
}
static bool movie_plane(HalGX2Texture *t,unsigned w,unsigned h,const uint8_t *src){
    GX2Texture *tex=&t->texture;
    GX2Surface *s=&tex->surface;
    if(!s->image){
        s->dim=GX2_SURFACE_DIM_TEXTURE_2D;
        s->width=w;s->height=h;s->depth=s->mipLevels=1;
        s->format=GX2_SURFACE_FORMAT_UNORM_R8;
        s->tileMode=GX2_TILE_MODE_LINEAR_ALIGNED;
        s->use=GX2_SURFACE_USE_TEXTURE;
        GX2CalcSurfaceSizeAndAlignment(s);
        if(s->pitch<w||s->imageSize/h<s->pitch)return false;
        s->image=MEMAllocFromDefaultHeapEx(s->imageSize,s->alignment<256?256:s->alignment);
        if(!s->image)return false;
        memset(s->image,0,s->imageSize);
        tex->viewNumMips=tex->viewNumSlices=1;
        tex->compMap=GX2_COMP_MAP(0,0,0,5);
    }
    if(s->pitch==w)memcpy(s->image,src,w*h);
    else for(unsigned y=0;y<h;y++)memcpy((uint8_t*)s->image+y*s->pitch,src+y*w,w);
    DCFlushRange(s->image,s->imageSize);
    return true;
}
bool hal_xr_yuv420_consumed(unsigned w,unsigned h){
    if(!a.registered||!movie_ready)return false;
    OSLockMutex(&a.lock);
    bool confirmed=movie_consumed&&last_movie_w==w&&last_movie_h==h;
    OSUnlockMutex(&a.lock);
    return confirmed;
}
bool hal_xr_yuv420_publish(uint32_t dst,unsigned w,unsigned h,unsigned pitch,const uint8_t *const planes[3]){
    if(!a.registered||!movie_ready)return false;
    unsigned off=dst&0x03ffffff;
    OSTime start=OSGetSystemTime();
    OSLockMutex(&a.lock);
    Movie *m=NULL;
    for(unsigned i=0;i<MOVIE_SLOTS;i++){
        Movie *q=movies+i;
        if(q->offset==off)q->published=false;
        if(!q->published&&!atomic_load(&q->refs)&&(!m||q->offset==off))m=q;
    }
    bool ok=false;
    /* Keep RGB populated until a preceding publication was actually
     * consumed by the scene. A surface can be scanned out without a draw. */
    movie_consumed=false;
    if(m&&w>=2&&h>=2&&w<=640&&h<=480&&!((w|h)&1)&&pitch==4*w&&planes){
        const uint8_t *ram=guest_span(off,pitch*h);
        if(!ram)goto done;
        if(m->w!=w||m->h!=h)movie_free(m);
        m->offset=off;m->w=w;m->h=h;m->pitch=pitch;
        for(unsigned i=0;i<3;i++){
            unsigned shift=i!=0;
            if(!planes[i]||!movie_plane(m->planes+i,w>>shift,h>>shift,planes[i])){
                movie_free(m);goto done;
            }
        }
        memcpy(m->edges,ram,8);memcpy(m->edges+8,ram+pitch*h-8,8);
        m->staging=OSGetSystemTime()-start;
        m->dirty=m->published=ok=true;
    }
done:
    OSUnlockMutex(&a.lock);
    return ok;
}
static Movie *movie_get(const Texture *t){
    if(t->color!=0x12||!movie_ready)return NULL;
    Movie *found=NULL;
    OSLockMutex(&a.lock);
    for(unsigned i=0;i<MOVIE_SLOTS;i++){
        Movie *m=movies+i;
        if(!m->published||m->offset!=t->offset)continue;
        unsigned n=m->pitch*m->h;
        const uint8_t *ram=guest_span(m->offset,n);
        if(t->width!=m->w||t->height!=m->h||t->pitch!=m->pitch||
           !ram||memcmp(m->edges,ram,8)||memcmp(m->edges+8,ram+n-8,8))m->published=false;
        else{
            atomic_fetch_add(&m->refs,1);found=m;
            movie_consumed=true;last_movie_w=m->w;last_movie_h=m->h;
        }
        break;
    }
    OSUnlockMutex(&a.lock);
    return found;
}
static void movie_bind(Cmd *c){
    Movie *m=c->movie;
    if(m->dirty){
        OSTime start=OSGetSystemTime();
        for(unsigned i=0;i<3;i++){
            HalGX2Texture *t=m->planes+i;
            GX2Surface *s=&t->texture.surface;
            GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE,s->image,s->imageSize);
            GX2InitTextureRegs(&t->texture);
            GX2InitSampler(&t->sampler,GX2_TEX_CLAMP_MODE_CLAMP,GX2_TEX_XY_FILTER_MODE_LINEAR);
            t->valid=true;
        }
        hal_gx2_reset_texture_bindings();
        m->dirty=false;
        if(xr_profile_video_upload)xr_profile_video_upload(m->offset,m->staging+OSGetSystemTime()-start);
        static unsigned reports;
        if(xr_telemetry_note&&reports++<4)xr_telemetry_note("telemetry=xmv_gpu offset=%08x size=%ux%u",m->offset,m->w,m->h);
    }
    c->state.texture=m->planes;
    c->state.extra_count=2;
    c->state.extra_texture[0]=m->planes+1;
    c->state.extra_texture[1]=m->planes+2;
}
static TextureSource *pin_source(uint32_t offset,size_t bytes,unsigned entries){
    OSLockMutex(&a.lock);
    TextureSource *s=source_index[hot_index(offset)];
    while(s&&(s->offset!=offset||s->length!=bytes||s->source_tag!=entries))s=s->next;
    if(s)
        atomic_fetch_add_explicit(&s->refs,1,memory_order_relaxed);
    else s=NULL;
    OSUnlockMutex(&a.lock);
    return s;
}
/* Index only GX2-owned keys. A queued draw can retain the last reference
 * after eviction and publish the same immutable source again. */
static void index_source(unsigned i,TextureSource *s){
    OSLockMutex(&a.lock);
    if(!s->owners++){s->next=source_index[i];source_index[i]=s;}
    OSUnlockMutex(&a.lock);
}
static bool static_match(TextureSource *s,const uint8_t *ram,const uint8_t *copy,size_t bytes,int candidate){
    unsigned first=s->offset>>16;
    /* Even small static dictionary entries can share the pinned source.
     * Keep exact RT checks, two qualifying comparisons and periodic audits. */
    size_t minimum=s->prepared?128:4096;
    int eligible=candidate&&bytes>=minimum&&s->offset<0x08000000u&&bytes<=0x08000000u-s->offset;
    if(eligible){
        unsigned last=(s->offset+bytes-1)>>16;
        for(unsigned i=first;i<=last;i++){
            uint32_t mask=1u<<(i&31);
            if((a.targets[0][i>>5]|a.targets[1][i>>5])&mask){eligible=0;break;}
        }
    }
    return hal_static_equal_min(minimum,&s->age,a.frame,hot_index(s->offset),eligible,ram,copy,bytes,&a.build.static_hits);
}
static bool borrow_raw(Cmd *c,uint32_t offset,size_t bytes,bool chain){
    const uint8_t *ram=guest_span(offset,bytes);
    if(!ram)return false;
    TextureSource *s=pin_source(offset,bytes,0);
    if(!s)return false;
    /* Keep single-level uncompressed images and cube faces exact. */
    OSTime started=OSGetSystemTime();
    unsigned fmt=c->texture_guest_format;
    bool equal=static_match(s,ram,s->data,bytes,fmt==0x0c||fmt==0x0e||fmt==0x0f||chain);
    a.build.verify_ticks+=OSGetSystemTime()-started;
    if(!equal){source_drop(s);return false;}
    c->pin=s;c->tex=s->data;a.build.bc_pins++;
    return true;
}
/* Tags 1..256 describe P8 palettes. Other packed formats keep the
 * exact pre-expansion chain after their RGBA bytes. */
static bool borrow_encoded(Cmd *c,const Texture *t,size_t expanded,size_t packed){
    const uint8_t *ram=guest_span(t->offset,packed);
    if(!ram)return false;
    TextureSource *s=pin_source(t->offset,expanded,256u+t->color);
    if(!s)return false;
    if(!static_match(s,ram,s->data+expanded,packed,1)){
        source_drop(s);return false;
    }
    c->pin=s;c->tex=s->data;c->packed_source=s->data+expanded;c->packed_bytes=packed;
    return true;
}
static void keep_encoded(Cmd *c,size_t expanded,size_t packed){
    if(expanded>BUDGET-a.build.bytes||packed>BUDGET-a.build.bytes-expanded)return;
    c->packed_source=malloc(packed);
    if(c->packed_source){
        memcpy(c->packed_source,c->tex,packed);
        c->packed_bytes=packed;
    }
}
static bool snapshot_matches(Cmd *old,const Texture *t,size_t bytes){
    uint64_t epoch=snapshot_epoch(t->color);
    if(epoch&&old->tex_epoch==epoch)return true;
    uint32_t off=0,n=0;
    bool tracked=epoch&&old->tex_epoch&&nv2a_pb_ram_dirty&&
        nv2a_pb_ram_dirty(old->tex_epoch,t->offset,bytes,&off,&n);
    if(tracked&&!n){old->tex_epoch=epoch;return true;}
    const uint8_t *ram=guest_span(t->offset,bytes);
    if(ram){
        if(tracked?memcmp(ram+off,old->tex+off,n)!=0:!hal_texture_equal(ram,old->tex,bytes))return false;
        old->tex_epoch=epoch;
        return true;
    }
    uint8_t chunk[4096];
    for(size_t off=0;off<bytes;){
        size_t n=bytes-off;if(n>sizeof chunk)n=sizeof chunk;
        if(off>UINT32_MAX-t->offset||!read_guest(t->offset+(uint32_t)off,chunk,n))return false;
        if(memcmp(chunk,old->tex+off,n))return false;
        off+=n;
    }
    old->tex_epoch=epoch;
    return true;
}
/* Same-frame render-to-texture, only for a fully cleared pitched RGBA32/RGB565
 * target with exact aliasing and unchanged guest bytes. CPU writes, partial
 * overlaps, swizzled layouts and cross-frame dependencies are not inferred. */
static unsigned target_bpp(uint32_t fmt){
    switch(fmt&0xff0fu){case 0x103:case 0x203:return 2;case 0x104:case 0x105:case 0x204:case 0x205:case 0x108:case 0x208:return 4;default:return 0;}
}
static GX2SurfaceFormat target_gx2_format(uint32_t fmt){
    return target_bpp(fmt)==2?GX2_SURFACE_FORMAT_UNORM_R5_G6_B5:GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
}
static Cmd *target_owner(uint32_t surface,uint32_t pitch,uint32_t format){
    /* The latest command carries the exact owner chosen at capture.
     * Commands for other addresses can share this bucket. */
    Cmd *last=a.surface_tail[bucket(surface)];
    if(last&&last->surface==surface){
        Cmd *owner=last->rt_owner;
        return owner&&owner->target_pitch==pitch&&
            (owner->target_format&0xff0f)==(format&0xff0f)?owner:NULL;
    }
    Cmd *out=NULL;for(Cmd *p=a.surface_head[bucket(surface)];p;p=p->surface_next){
        if(p->surface!=surface)continue;
        if(p->rt_owner==p&&p->target_pitch==pitch&&(p->target_format&0xff0f)==(format&0xff0f))out=p;
        else if(p->rt_owner!=out)out=NULL;
    }
    return out;
}
static void capture_target(Cmd *c,const struct nv2a_pb_gpu *g,const struct nv2a_pb_vsh *v){
    c->target_w=a.cfg.width;c->target_h=a.cfg.height;c->target_pitch=g->pitch;c->target_format=g->format;c->target_zeta=v->zeta_offset;
    /* Configured viewport is an upper bound, not the guest pitch.
     * Recognize a tightly pitched SD display even on a larger host view.
     * A centered 448-line safe area still addresses the 480-line image. */
    if(target_bpp(g->format)==4&&(g->format&0xff00)==0x100&&g->pitch==640u*4&&
       a.cfg.width>=640&&a.cfg.height>=480&&
       g->clip_x+g->clip_w<=640&&g->clip_y+g->clip_h<=480&&
       (g->clip_h==448||g->clip_h==480||v->depth_enable)){
        c->target_w=640;c->target_h=480;
    }
    if((g->format&0xff00)==0x200&&target_bpp(g->format)){
        c->target_w=1u<<((g->format>>16)&15);
        c->target_h=1u<<((g->format>>24)&15);
    }
    uint64_t stride=(g->format&0xff00)==0x200?c->target_w*target_bpp(g->format):g->pitch;
    uint64_t end=(uint64_t)c->surface+stride*c->target_h;
    unsigned first=c->surface>>16,stop=end>=(2048u<<16)?2048u:(unsigned)((end+65535u)>>16);
    if(first!=a.last_target_first||stop!=a.last_target_end){
        for(unsigned i=first;i<stop;i++)
            a.targets[a.frame&1][i>>5]|=1u<<(i&31);
        a.last_target_first=first;a.last_target_end=stop;
    }
    Cmd *p=target_owner(c->surface,g->pitch,g->format);
    if(p&&(!((g->format&0xff00)==0x200&&target_bpp(g->format))||p->target_format==g->format)&&g->clip_x+g->clip_w<=p->target_w&&g->clip_y+g->clip_h<=p->target_h){
        c->rt_owner=p;c->target_w=p->target_w;c->target_h=p->target_h;
    }
}
/* A color attachment survives changes in clip and the depth attachment.
 * Record its first write, including a draw or partial clear. Allocate GX2
 * storage lazily only if a later command samples the attachment. */
static bool morton_target(const Cmd *c){return (c->target_format&0xff00)==0x200&&target_bpp(c->target_format);}
static size_t mark_primary(Cmd *c){
    if(c->rt_owner||target_bpp(c->target_format)!=4||c->target_pitch!=c->target_w*4u||c->target_h>4096||c->target_w>4096)return 0;
    size_t n=(size_t)c->target_pitch*c->target_h;
    if(n>BUDGET-a.build.bytes||!(c->rt_initial=malloc(n)))return 0;
    if(!read_guest(c->surface,c->rt_initial,n)){free(c->rt_initial);c->rt_initial=NULL;return 0;}
    c->validated_epoch=nv2a_pb_ram_epoch?nv2a_pb_ram_epoch():0;
    c->rt_seed=true;c->rt_owner=c;return n;
}
static bool alias_failure(unsigned reason,const Cmd *q,uint32_t at){
    OSLockMutex(&a.lock);
    a.stats.alias_reason=reason;a.stats.alias_addr=q->surface;
    a.stats.alias_width=q->target_w;a.stats.alias_height=q->target_h;
    a.stats.alias_pitch=q->target_pitch;a.stats.alias_format=q->target_format;
    a.stats.alias_byte=at;
    OSUnlockMutex(&a.lock);
    return false;
}
/* Return false on a known mixed GPU/CPU or overlapping alias hazard. A raw
 * RAM snapshot would lose pending GPU writes; do not silently substitute it. */
static bool texture_target(const Cmd *c,const Texture *t,Cmd **out){
    *out=NULL;
    if(!t->width||!t->height)return true;
    Cmd *p=NULL;
    Cmd *tail=a.surface_tail[bucket(t->offset)];
    if(tail&&tail->surface==t->offset&&tail->rt_owner&&tail->rt_owner->rt_initial)
        p=tail->rt_owner;
    else for(Cmd *q=a.surface_head[bucket(t->offset)];q;q=q->surface_next)
        if(q->surface==t->offset&&q->rt_owner==q&&q->rt_initial)p=q;
    if(!p){
        if(c->four)for(Cmd *q=a.surface_head[bucket(t->offset)];q;q=q->surface_next)if(q->surface==t->offset)return alias_failure(1,q,t->pitch);
        return true;
    }
    unsigned bpp=target_bpp(p->target_format);
    uint32_t pitch=morton_target(p)?p->target_pitch:t->pitch;
    if(p->target_w!=t->width||p->target_h!=t->height||p->target_pitch!=pitch||
       (morton_target(p)?(bpp==2?t->color!=5:t->color!=6&&t->color!=7):bpp==2?t->color!=0x11:t->color!=0x12&&t->color!=0x1e))return alias_failure(2,p,t->pitch);
    uint64_t bytes=(uint64_t)pitch*t->height,end=(uint64_t)t->offset+bytes;
    if(c->rt_owner!=p&&(uint64_t)c->surface<end&&(uint64_t)t->offset<(uint64_t)c->surface+(uint64_t)c->target_pitch*c->target_h)return alias_failure(3,c,t->offset);
    /* Commands are append-only until flip. A successful prefix scan
     * remains valid for this owner and extent, even across DMA walks. */
    for(Cmd *q=p->checked_tail?p->checked_tail->next:p->next;q;q=q->next){
        if(q->rt_owner==p)continue;
        uint64_t qend=(uint64_t)q->surface+(uint64_t)q->target_pitch*q->target_h;
        if(q->surface==p->surface||((uint64_t)q->surface<end&&(uint64_t)t->offset<qend))return alias_failure(4,q,t->offset);
    }
    p->checked_tail=a.build.tail;
    /* Keep all layout and overlap checks above. A validated, GPU-owned
     * snapshot is immutable within the same synchronous DMA walk. */
    uint64_t epoch=nv2a_pb_ram_epoch?nv2a_pb_ram_epoch():0;
    if(epoch&&p->validated_epoch==epoch){
        *out=p;return true;
    }
    uint32_t first,changed;
    if(epoch&&p->validated_epoch&&nv2a_pb_ram_dirty&&bytes<=UINT32_MAX&&
       nv2a_pb_ram_dirty(p->validated_epoch,t->offset,(uint32_t)bytes,&first,&changed)){
        const uint8_t *part=changed?guest_span(t->offset+first,changed):NULL;
        if(!changed||(part&&!memcmp(part,p->rt_initial+first,changed))){
            p->validated_epoch=epoch;
            *out=p;return true;
        }
        /* Retain the full diagnostic path on any mismatch. */
    }
    const uint8_t *ram=guest_span(t->offset,(size_t)bytes);
    if(ram){
        if(!hal_texture_rows_equal(ram,p->rt_initial,(size_t)bytes,pitch)){
            size_t off=0;
            while(off<bytes&&ram[off]==p->rt_initial[off])off++;
            return alias_failure(6,p,(uint32_t)off);
        }
        p->validated_epoch=epoch;
        *out=p;return true;
    }
    uint8_t tmp[4096];
    for(size_t off=0;off<bytes;){size_t n=bytes-off;if(n>sizeof tmp)n=sizeof tmp;
        if(!read_guest(t->offset+(uint32_t)off,tmp,n))return alias_failure(5,p,(uint32_t)off);
        if(memcmp(tmp,p->rt_initial+off,n)){
            size_t j=0;while(j<n&&tmp[j]==p->rt_initial[off+j])j++;
            return alias_failure(6,p,(uint32_t)(off+j));
        }
        off+=n;
    }
    p->validated_epoch=epoch;
    *out=p;return true;
}
static bool snapshot_texture(Cmd *c,const Texture *t,bool opaque,const uint32_t *regs){
    c->mip_filter=t->filter;
    c->filtered=nv2a_tex_filter_linear(t->filter,0);
    c->texture_offset=t->offset;c->texture_guest_format=t->color;c->texture_fail=1;
    HalTexFormat fmt;bool morton=false;switch(t->color){case 0x28:fmt=HAL_TEX_RGBA8;break;case 0x06:case 0x07:case 0x0b:fmt=HAL_TEX_BGRA8;morton=true;break;case 0x12:case 0x1e:fmt=HAL_TEX_BGRA8;break;case 0x0c:fmt=HAL_TEX_BC1;break;case 0x0e:fmt=HAL_TEX_BC2;break;case 0x0f:fmt=HAL_TEX_BC3;break;case 0x24:case 0x25:fmt=HAL_TEX_RGBA8;c->yuv=true;break;default:if(!packed_font(t->color))return false;fmt=HAL_TEX_RGBA8;morton=nv2a_tex_size_from_format(t->color)!=0;break;}
    /* For single-level textures, a mip MIN filter
     * clamps both selections to level zero; preserve within-level filtering. */
    if(t->addr_u==4||t->addr_v==4){
        switch(regs[9]){
        case 0:c->border=GX2_TEX_BORDER_TYPE_TRANSPARENT_BLACK;break;
        case 0xff000000:c->border=GX2_TEX_BORDER_TYPE_BLACK;break;
        case 0xffffffff:c->border=GX2_TEX_BORDER_TYPE_WHITE;break;
        default:return false;
        }
    }
    HalTexLayout lay;if(t->face_stride||!clamp_mode(t->addr_u,&c->clamp_u)||!clamp_mode(t->addr_v,&c->clamp_v)||(t->color!=0x28&&nv2a_tex_signed_mask(t->filter))||!hal_tex_layout(fmt,t->width,t->height,&lay))return false;
    unsigned levels=(regs[1]>>16)&15;
    /* Expanded chains have no byte-for-byte RGBA equivalent in RAM.
     * Within one serialized walk reuse the immutable source by its full
     * descriptor. Single-level attachments must first resolve aliases. */
    if(t->color==0x28&&(nv2a_tex_signed_mask(t->filter)&3)!=3)return false;
    if(t->color==0x28||(morton&&levels>1)||t->color==0x0b){
        unsigned n=levels?levels:1;
        uint64_t epoch=snapshot_epoch(t->color);
        if(epoch)for(Cmd *old=a.tex_head[bucket(t->offset)];old;old=old->tex_next){
            if(old->tex_epoch!=epoch||old->texture_offset!=t->offset||
               old->texture_guest_format!=t->color||old->mip_count!=n||
               old->mip.image.width!=t->width||old->mip.image.height!=t->height)continue;
            if(t->color==0x0b&&(old->p8_palette!=t->palette||old->p8_length!=t->pal_len))continue;
            c->tex=old->tex;c->shared_tex=true;c->mip=old->mip;c->mip_count=n;
            c->texture_bytes=old->texture_bytes;c->mip_control=regs[3];
            a.build.snapshot_hits++;
            return true;
        }
    }
    if(t->color==0x28){
        /* The bump shader expects biased signed bytes in B and G. Bias
         * before bilinear filtering and retain Morton order for each mip. */
        if(!levels)levels=1;
        if(levels>13)return false;
        size_t pixels=0;
        for(unsigned i=0;i<levels;i++)
            pixels+=(size_t)nv2a_tex_level_dim(t->width,i)*nv2a_tex_level_dim(t->height,i);
        if(!pixels||pixels>(BUDGET-a.build.bytes)/4)return false;
        if(borrow_encoded(c,t,4*pixels,2*pixels)){
            c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,lay.row_bytes*lay.rows,0},true};
            c->mip_count=levels;c->texture_bytes=4*pixels;c->mip_control=regs[3];
            return true;
        }
        c->tex=malloc(4*pixels);
        if(!c->tex||!read_guest(t->offset,c->tex,2*pixels))return false;
        keep_encoded(c,4*pixels,2*pixels);
        for(size_t i=pixels;i-- >0;){
            uint8_t u=c->tex[2*i]^128,v=c->tex[2*i+1]^128;
            c->tex[i*4]=c->tex[i*4+2]=u;
            c->tex[i*4+1]=c->tex[i*4+3]=v;
        }
        c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,lay.row_bytes*lay.rows,0},true};
        c->mip_count=levels;c->texture_bytes=4*pixels;c->mip_control=regs[3];
        return true;
    }
    if(levels<=1){
        Cmd *p=NULL;if(!texture_target(c,t,&p)){c->texture_fail=5;return false;}
        if(p){
            c->rt_source=p;p->rt_needed=true;
            unsigned color=p->target_format&15;
            c->force_alpha=color==4||color==5||t->color==7||t->color==0x1e;
            return true;
        }
    }
    if(levels>1&&!morton){
        /* BC chains are tightly packed, including the final 1x1 block. */
        if(levels>13||fmt<HAL_TEX_BC1)return false;
        /* Validate all levels once per epoch. Sampler controls stay per draw. */
        for(Cmd *old=a.tex_head[bucket(t->offset)];old;old=old->tex_next){
            if(!old->tex||old->shared_tex||old->mip_count!=levels||!old->texture_bytes||
               old->texture_offset!=t->offset||old->texture_guest_format!=t->color||
               old->mip.image.width!=t->width||old->mip.image.height!=t->height)continue;
            if(snapshot_matches(old,t,old->texture_bytes)){
                c->tex=old->tex;c->shared_tex=true;c->mip=old->mip;c->mip_count=levels;
                c->texture_bytes=old->texture_bytes;c->mip_control=regs[3];
                a.build.snapshot_hits++;
                return true;
            }
        }
        size_t bytes=0;
        for(unsigned i=0;i<levels;i++){
            HalTexLayout l;
            if(!hal_tex_layout(fmt,nv2a_tex_level_dim(t->width,i),nv2a_tex_level_dim(t->height,i),&l))return false;
            if(l.rows>BUDGET/l.row_bytes||l.rows*l.row_bytes>BUDGET-bytes)return false;
            bytes+=l.rows*l.row_bytes;
        }
        if(!bytes||bytes>BUDGET-a.build.bytes)return false;
        if(!borrow_raw(c,t->offset,bytes,true)){
            c->tex=malloc(bytes);
            if(!c->tex||!read_guest(t->offset,c->tex,bytes))return false;
        }
        c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,lay.rows*lay.row_bytes,lay.row_bytes},false};
        c->mip_count=levels;c->texture_bytes=bytes;c->mip_control=regs[3];
        return true;
    }
    if(t->color==0x0b||(morton&&levels>1)){
        /* Each level restarts its Morton order. Expand backwards in place
         * and let the uploader unswizzle each level at its own dimensions. */
        if(!levels)levels=1;
        if(levels>13||(t->width&(t->width-1))||(t->height&(t->height-1)))return false;
        const bool p8=t->color==0x0b;
        bool compared=false;
        unsigned lin=nv2a_tex_linear_twin(t->color);
        unsigned bpp=p8?1u:fmt==HAL_TEX_BGRA8?4u:nv2a_tex_texel_bytes(lin);
        if(!bpp||bpp>4)return false;
        size_t count=0;
        for(unsigned i=0;i<levels;i++){
            unsigned w=nv2a_tex_level_dim(t->width,i),h=nv2a_tex_level_dim(t->height,i);
            if((w==1&&h==1&&i+1<levels)||(size_t)w*h>BUDGET/4-count)return false;
            count+=(size_t)w*h;
        }
        /* A car can bind the same P8 atlas dozens of times per frame.
         * Compare the packed chain and its palette before expanding it.
         * The source is owned by exactly one draw and charged to the queue. */
        if(p8){
            if(!t->palette||!t->pal_len||t->pal_len>256)return false;
            /* A mapped range is borrowed only during the exact comparison.
             * Misses still create a command-owned, immutable copy. */
            const uint8_t *indices=guest_span(t->offset,count);
            const uint8_t *palette=guest_span(t->palette,4*t->pal_len);
            compared=indices&&palette;
            if(compared)for(Cmd *old=a.tex_head[bucket(t->offset)];old;old=old->tex_next){
                if(!old->packed_source||old->p8_length!=t->pal_len||old->packed_bytes!=1024+count||
                   old->texture_offset!=t->offset||old->mip.image.width!=t->width||
                   old->mip.image.height!=t->height||old->mip_count!=levels)continue;
                if(!hal_texture_equal(palette,old->packed_source,4*t->pal_len)||
                   !hal_texture_rows_equal(indices,old->packed_source+1024,count,t->width))continue;
                c->tex=old->tex;c->shared_tex=true;c->mip=old->mip;c->mip_count=levels;
                c->texture_bytes=count*4;c->mip_control=regs[3];
                old->p8_palette=t->palette;old->tex_epoch=snapshot_epoch(t->color);
                a.build.snapshot_hits++;
                return true;
            }
            c->p8_length=t->pal_len;c->p8_palette=t->palette;
            c->packed_bytes=1024+count;
            /* The packed chain is a quarter of the expanded RGBA size.
             * Compare its exact indices and all live palette entries.
             * Retain both so later walks can still verify RAM changes. */
            if(compared){
                TextureSource *source=pin_source(t->offset,4*count,t->pal_len);
                if(source){
                    uint8_t *packed=source->data+4*count;
                    if(hal_texture_equal(palette,packed,4*t->pal_len)&&
                       static_match(source,indices,packed+1024,count,1)){
                        c->pin=source;c->tex=source->data;c->packed_source=packed;
                        c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,lay.row_bytes*lay.rows,0},true};
                        c->mip_count=levels;c->texture_bytes=count*4;c->mip_control=regs[3];
                        a.build.p8_pins++;
                        return true;
                    }
                    source_drop(source);
                }
            }
            c->packed_source=malloc(c->packed_bytes);
            if(!c->packed_source||!read_guest(t->palette,c->packed_source,t->pal_len*4)||
               !read_guest(t->offset,c->packed_source+1024,count))return false;
            uint32_t *pal=(uint32_t *)c->packed_source;
            for(unsigned i=t->pal_len;i<256;i++)pal[i]=0xff00ffffu;
        }else{
            /* Raw 32-bit Morton chains also match RAM byte for byte. */
            if((bpp==4&&(t->color==6||t->color==7)&&borrow_raw(c,t->offset,count*4,true))||
               (bpp<4&&borrow_encoded(c,t,count*4,count*bpp))){
                c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,lay.row_bytes*lay.rows,0},true};
                c->mip_count=levels;c->texture_bytes=count*4;c->mip_control=regs[3];
                return true;
            }
            c->tex=malloc(count*4);
            if(!c->tex||!read_guest(t->offset,c->tex,count*bpp))return false;
            if(bpp<4)keep_encoded(c,count*4,count*bpp);
            if(bpp<4)for(size_t i=count;i-- >0;)
                if(!hal_kelvin_unpack(lin,c->tex+bpp*i,c->tex+4*i))return false;
        }
        if(!compared)for(Cmd *old=a.tex_head[bucket(t->offset)];old;old=old->tex_next){
            if(!old->tex||old->shared_tex||old->texture_guest_format!=t->color||
               old->texture_offset!=t->offset||old->mip.image.width!=t->width||
               old->mip.image.height!=t->height||old->mip_count!=levels||old->texture_bytes!=count*4)continue;
            if(p8){
                if(!old->packed_source||old->packed_bytes!=c->packed_bytes||memcmp(old->packed_source,c->packed_source,c->packed_bytes))continue;
                free(c->packed_source);c->packed_source=NULL;c->packed_bytes=0;
            }else if(!hal_texture_equal(old->tex,c->tex,count*4))continue;
            if(!p8){free(c->packed_source);c->packed_source=NULL;c->packed_bytes=0;}
            free(c->tex);c->tex=old->tex;c->shared_tex=true;
            a.build.snapshot_hits++;
            break;
        }
        if(!c->shared_tex&&count*4>BUDGET-a.build.bytes)return false;
        if(p8&&!c->shared_tex){
            const uint8_t *indices=c->packed_source+1024;
            const uint32_t *pal=(const uint32_t *)c->packed_source;
            uint32_t *out=malloc(count*4);
            if(!out)return false;
            for(size_t i=0;i<count;i++)out[i]=pal[indices[i]];
            c->tex=(uint8_t *)out;
            if(c->packed_bytes>BUDGET-a.build.bytes-count*4){
                free(c->packed_source);c->packed_source=NULL;c->packed_bytes=0;
            }
        }
        c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,lay.row_bytes*lay.rows,0},true};
        c->mip_count=levels;c->texture_bytes=count*4;c->mip_control=regs[3];
        return true;
    }
    if(packed_font(t->color)){
        uint32_t lin=nv2a_tex_linear_twin(t->color),bpp=nv2a_tex_texel_bytes(lin);
        size_t packed=(size_t)t->width*bpp,pitch=morton?packed:t->pitch;
        if(!bpp||pitch<packed||pitch>BUDGET||t->height>BUDGET/pitch||lay.rows>BUDGET/lay.row_bytes||lay.rows*lay.row_bytes>BUDGET-a.build.bytes)return false;
        size_t bytes=lay.rows*lay.row_bytes;c->tex=malloc(bytes);uint8_t *row=malloc(packed);
        if(!c->tex||!row){free(row);return false;}
        /* For swizzled inputs, expand in Morton order; GX2 upload unswizzles. */
        for(unsigned y=0;y<t->height;y++){
            uint64_t address=(uint64_t)t->offset+y*(uint64_t)pitch;
            if(address>UINT32_MAX||!read_guest((uint32_t)address,row,packed)){free(row);return false;}
            for(unsigned x=0;x<t->width;x++){
                uint8_t *out=c->tex+(size_t)y*lay.row_bytes+4*x;
                if(!hal_kelvin_unpack(lin,row+x*bpp,out)){free(row);return false;}
            }
        }free(row);c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,bytes,morton?0:lay.row_bytes},morton};
        return true;
    }
    if(c->yuv){
        /* Borrow RAM only until conversion finishes. Queued frames own
         * the decoded pixels. Segmented readers still snapshot one row. */
        size_t packed=((size_t)t->width+1)/2*4,pitch=t->pitch;
        if(pitch<packed||pitch>BUDGET||t->height>BUDGET/pitch||
           lay.rows>BUDGET/lay.row_bytes||lay.rows*lay.row_bytes>BUDGET-a.build.bytes)return false;
        size_t bytes=lay.rows*lay.row_bytes;
        const uint8_t *mapped=guest_span(t->offset,(t->height-1)*pitch+packed);
        c->tex=malloc(bytes);
        uint8_t *row=mapped?NULL:malloc(packed);
        if(!c->tex||(!mapped&&!row)){free(row);return false;}
        for(unsigned y=0;y<t->height;y++){
            uint64_t address=(uint64_t)t->offset+y*(uint64_t)pitch;
            if(!mapped&&(address>UINT32_MAX||!read_guest((uint32_t)address,row,packed))){free(row);return false;}
            hal_kelvin_yuv422_row(c->tex+y*lay.row_bytes,mapped?mapped+y*pitch:row,t->width,t->color==0x25);
        }
        free(row);
        c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,bytes,lay.row_bytes},false};
        return true;
    }
    size_t pitch=morton||fmt>=HAL_TEX_BC1?lay.row_bytes:t->pitch;if(!pitch)pitch=lay.row_bytes;
    if(pitch<lay.row_bytes||pitch>BUDGET||lay.rows>BUDGET/pitch)return false;
    size_t bytes=lay.rows*pitch;
    c->force_alpha=t->color==0x1e||(t->color==0x12&&opaque);
    for(Cmd *old=a.tex_head[bucket(t->offset)];old;old=old->tex_next){
        const HalTexImage *im=&old->mip.image;
        if(!old->tex||old->shared_tex||old->mip_count>1||old->texture_offset!=t->offset||old->texture_guest_format!=t->color||
           old->force_alpha!=c->force_alpha||im->format!=fmt||im->width!=t->width||im->height!=t->height||
           im->length!=bytes||im->row_bytes!=(morton?0:pitch)||old->mip.morton!=morton)continue;
        if(snapshot_matches(old,t,bytes)){
            c->tex=old->tex;c->shared_tex=true;c->mip=old->mip;
            a.build.snapshot_hits++;return true;
        }
    }
    if(bytes>BUDGET-a.build.bytes){c->texture_fail=2;return false;}
    if((fmt<HAL_TEX_BC1&&t->color!=6&&t->color!=7)||!borrow_raw(c,t->offset,bytes,false)){
        c->tex=malloc(bytes);if(!c->tex){c->texture_fail=3;return false;}
        if(!read_guest(t->offset,c->tex,bytes)){c->texture_fail=4;return false;}
    }
    if(t->color==0x12||t->color==0x1e){
        unsigned zero=0,colored=0,samples=0;
        for(unsigned y=0;y<t->height;y+=16)for(unsigned x=0;x<t->width;x+=16){
            uint8_t *p=c->tex+(size_t)y*pitch+4*x;
            samples++;if(!p[3])zero++;if(p[0]||p[1]||p[2])colored++;
        }
        /* Keep all guest bytes intact for cross-flip comparisons.
         * Alpha override is applied by the descriptor, never to RAM. */
        OSLockMutex(&a.lock);a.stats.linear_samples=samples;a.stats.linear_zero_alpha=zero;a.stats.linear_nonblack=colored;a.stats.linear_format=t->color;a.stats.linear_opaque=t->color==0x1e||opaque;OSUnlockMutex(&a.lock);
    }
    c->mip=(HalTexMipLevel){{fmt,t->width,t->height,c->tex,bytes,morton?0:pitch},morton};
    return true;
}
static bool texture(Cmd *c,const Texture *t,bool opaque,const uint32_t *regs){
    OSTime begin=OSGetSystemTime();
    bool ok=snapshot_texture(c,t,opaque,regs);
    if(ok&&c->tex&&!c->shared_tex)c->tex_epoch=snapshot_epoch(t->color);
    a.build.decode_ticks+=OSGetSystemTime()-begin;
    return ok;
}
/* A full opaque ordered quad can establish a pitched target without a
 * redundant clear. Only accept a verified rectangle and complete RGB write. */
static bool full_quad_target(const struct nv2a_pb_draw *d,unsigned w,unsigned h){
    if(d->prim!=NV_PRIM_TRIANGLES||d->idx_count!=6||d->idx[0]!=d->idx[3]||d->idx[2]!=d->idx[4])return false;
    unsigned ix[4]={d->idx[0],d->idx[1],d->idx[2],d->idx[5]},corner[4],mask=0;
    for(unsigned i=0;i<4;i++){
        float p[4];if(!attr(d,0,ix[i],p))return false;
        unsigned x=fabsf(p[0])<=.51f?0:fabsf(p[0]-w)<=.51f?1:2;
        unsigned y=fabsf(p[1])<=.51f?0:fabsf(p[1]-h)<=.51f?1:2;
        if(x>1||y>1)return false;
        corner[i]=x|y*2;mask|=1u<<corner[i];
    }
    if(mask!=15)return false;
    for(unsigned i=0;i<4;i++){unsigned delta=corner[i]^corner[(i+1)&3];if(delta!=1&&delta!=2)return false;}
    return true;
}
/* Indices in nv2a_wiiu_combiner_variant.h. */
enum { KELVIN_RESOLVE=10, KELVIN_DIFFUSE=12, KELVIN_OPAQUE_RGB=19 };
static WHBGfxShaderGroup matrix_groups[2];
static bool matrix_ready;
static bool stream_ready,skin_ready,raster_ready;
static WHBGfxShaderGroup raster_owner[2],raster_views[NV2A_GSH_COUNT];
static const WHBGfxShaderGroup *raster_group(unsigned id){
    return id?&raster_views[id-1]:&raster_owner[0];
}
static void init_raster(void){
    if(!hal_xr_raster_load(raster_owner,false))return;
    if(!hal_xr_raster_load(raster_owner+1,true)){
        hal_xr_shader_free(raster_owner);return;
    }
    for(unsigned i=0;i<NV2A_GSH_COUNT;i++)if(a.four_loaded[i]){
        if(raster_owner[1].vertexShader->mode!=a.four_shader[i].pixelShader->mode){
            hal_xr_shader_free(raster_owner+1);hal_xr_shader_free(raster_owner);return;
        }
        raster_views[i]=raster_owner[1];
        raster_views[i].pixelShader=a.four_shader[i].pixelShader;
    }
    raster_ready=true;
}
static WHBGfxShaderGroup skin_owner,skin_views[NV2A_GSH_COUNT];
static WHBGfxShaderGroup stream_owner,rgba_owner,stream_views[8][NV2A_GSH_COUNT];
static WHBGfxShaderGroup guest_fetch[8];
static bool fetch_ok[8];
bool hal_xr_guest_fetch_ready(unsigned id){return id>=2&&id<8&&fetch_ok[id];}
static WHBGfxShaderGroup projected_group;
static bool projected_ready;
/* Fixed-function point sprites carry a center and a color. The clip
 * shader has no PointCoord varying. Generate a screen-aligned footprint
 * with the center's Z/W, using the normal GX2 modulate path for T3. */
static bool sprite_vertices(Cmd *c,const struct nv2a_pb_draw *d,float size,float zmax){
    static const unsigned corner[]={0,1,2,0,2,3};
    uint16_t *idx=(uint16_t *)c->indices;
    c->native=true;
    for(unsigned i=0;i<d->idx_count;i++){
        float p[4],q[10]={0,0,0,0,0,0,1,1,1,1};
        const VertexAttr *pos=d->attr,*col=d->attr+3;
        if(d->inline_data&&d->inline_buf&&pos->type==2&&pos->size==3&&!pos->offset&&
           pos->stride==16&&col->type==0&&col->size==4&&col->offset==12&&col->stride==16&&
           d->idx[i]<d->inline_bytes/16){
            const uint32_t *src=d->inline_buf+4*d->idx[i];
            memcpy(p,src,12);p[3]=1.f;nv2a_rc_unpack(src[3],q+6);
        }else if(!attr(d,0,d->idx[i],p)||(col->size&&!attr(d,3,d->idx[i],q+6))||!p[3])return false;
        if(c->raster){
            /* The same centre is replayed twice. UV selects one corner,
             * with no guest position expansion or TV-to-DRC writeback. */
            memcpy(q,p,16);
            if(!hal_kelvin_sprite(c->vertices+i*160,q))return false;
        }else{
            float w=1.f/p[3];
            q[2]=p[2]/zmax*w;q[3]=w;
            for(unsigned k=0;k<4;k++){
                q[4]=(k==1||k==2);q[5]=(k>=2);
                q[0]=((2*p[0]+(2*q[4]-1)*size)/c->target_w-1)*w;
                q[1]=(1-(2*p[1]+(2*q[5]-1)*size)/c->target_h)*w;
                if(!hal_kelvin_store_vertex(c->vertices+(4*i+k)*40,q,10))return false;
            }
        }
        for(unsigned k=0;k<6;k++)idx[6*i+k]=(uint16_t)(c->base_vertex+4*i+corner[k]);
    }
    return true;
}
static void submit_draw(const struct nv2a_pb_draw *d,const float rows[4][4],
                        const float *scale,const float *offset,bool lit,bool fogged,
                        const float params[12][4],bool indexed,bool skin){
    if(a.build.bad)return;
    const struct nv2a_pb_gpu *g=nv2a_pb_gpu_state();const struct nv2a_pb_vsh *v=nv2a_pb_vsh_state();
    HalNvBlend blend={0};
    unsigned four=nv2a_wiiu_four_variant(v);
    if(!d||!d->attr||!d->idx||!d->idx_count||d->idx_count>NV_MAX_INDICES||d->program||d->attr[0].type!=2||d->attr[0].size<2||
       (d->prim!=NV_PRIM_POINTS&&d->prim!=NV_PRIM_LINES&&d->prim!=NV_PRIM_TRIANGLES&&d->prim!=NV_PRIM_TRIANGLE_STRIP)||v->stencil_enable||(v->fog_enable&&!four)||v->poly_offset||
       (g->blend_enable&&!hal_nv2a_blend_decode(g->blend_sfactor,g->blend_dfactor,g->blend_equation,g->blend_color,&blend))){reject(REJECT_DRAW_STATE,0);return;}
    if(four&&!a.four_loaded[four-1])four=0;
    if(v->fog_enable&&!four){reject(REJECT_SHADER,v->shader_prog);return;}
    /* Fold single-stage UNORM products into the clip shader. With
     * blending and dithering disabled the target clamps the product.
     * Diffuse preserves T0.a, the RGB-only program exports zero alpha. */
    unsigned direct=0;
    if(!params&&!lit&&!fogged&&(four==KELVIN_DIFFUSE||four==KELVIN_OPAQUE_RGB)&&
       !g->blend_enable&&!v->atest_enable&&target_bpp(g->format)==4){
        direct=four;four=0;
    }
    unsigned units=nv2a_wiiu_units(four);
    /* With fog disabled FOG.a is one. The RGB stage computes saturate(
     * 2 * T0 * primary). The modulate shader can fold the factor into
     * the interpolated color when alpha is completely unobservable. */
    bool twice=!four&&v->rc_set&&v->rc_ctl==0x11101&&v->rc_cicw[0]==0xc8c40000&&
        v->rc_cocw[0]==0x100c0&&v->rc_fcw0==0x130c0300&&
        ((!v->rc_aicw[0]&&!v->rc_aocw[0]&&v->rc_fcw1==0x1180)||
         (v->rc_aicw[0]==0xd8d11010&&v->rc_aocw[0]==0xc0&&v->rc_fcw1==0x1c80))&&!v->fog_enable&&
        !g->blend_enable&&!v->atest_enable&&(g->color_keep&0xff000000u)==0xff000000u&&
        g->tex.valid&&d->attr[3].size;
    bool points=d->prim==NV_PRIM_POINTS;
    float point_size=points?nv2a_pb_point_size():0.f;
    bool point3=points&&v->shader_set&&(v->shader_prog&~1u)==0x8000&&v->rc_set&&
        NV2A_RC_CTL_STAGES(v->rc_ctl)==1&&v->rc_fcw0==0xc&&v->rc_fcw1==0x1c80&&
        v->rc_cocw[0]==0xc00&&v->rc_aocw[0]==0xc00&&
        pair(v->rc_cicw[0],4,11)&&pair(v->rc_aicw[0],0x14,0x1b);
    unsigned uv_slot=point3?12:9;
    bool sprite=point3&&!d->attr[uv_slot].size&&!rows&&!params;
    if(sprite&&d->idx_count>16384){
        /* Keep each generated quad fully addressable by a 16-bit index. */
        struct nv2a_pb_draw part=*d;
        for(unsigned i=0;i<d->idx_count&&!a.build.bad;i+=16384){
            part.idx=d->idx+i;part.idx_count=d->idx_count-i;
            if(part.idx_count>16384)part.idx_count=16384;
            submit_draw(&part,rows,scale,offset,lit,fogged,params,false,skin);
        }
        return;
    }
    Rc rc=point3?RC_MODULATE:four&&!units?RC_COLOR:(four||twice||direct)?RC_MODULATE:classify(v,g->tex.valid);if(rc==RC_UNKNOWN||(rc!=RC_COLOR&&!point3&&(!g->tex.valid||!d->attr[9].size))){OSLockMutex(&a.lock);a.stats.rc_words[0]=v->rc_fcw0;a.stats.rc_words[1]=v->rc_fcw1;a.stats.rc_words[2]=v->rc_cicw[0];a.stats.rc_words[3]=v->rc_aicw[0];a.stats.rc_words[4]=v->rc_cocw[0];a.stats.rc_words[5]=v->rc_aocw[0];
        a.stats.rc_words[6]=v->rc_cicw[1];a.stats.rc_words[7]=v->rc_aicw[1];
        a.stats.rc_words[8]=v->rc_cocw[1];a.stats.rc_words[9]=v->rc_aocw[1];
        a.stats.rc_words[10]=v->shader_prog;a.stats.rc_words[11]=g->color_keep;
        a.stats.rc_words[12]=g->blend_enable;a.stats.rc_words[13]=v->atest_enable;
        a.stats.rc_words[14]=v->rc_ctl;
        OSUnlockMutex(&a.lock);reject(REJECT_COMBINER,v->rc_ctl);return;}
    if(!four&&!point3&&v->shader_set&&(v->shader_prog&~31u)){reject(REJECT_SHADER,v->shader_prog);return;}
    if(!four&&!point3&&rc!=RC_COLOR&&v->shader_set&&(v->shader_prog&31u)!=1){reject(REJECT_SHADER,v->shader_prog);return;}
    if(!g->clip_w||!g->clip_h||g->clip_x>a.cfg.width||g->clip_w>a.cfg.width-g->clip_x||g->clip_y>a.cfg.height||g->clip_h>a.cfg.height-g->clip_y){reject(REJECT_CLIP,g->clip_h);return;}
    bool cube=four&&v->shader_prog==0x61;
    Texture stages[7]={g->tex};
    const uint32_t *regs=nv2a_pb_tex_regs();
    if(point3){
        regs+=3*16;
        if(!nv2a_wiiu_four_texture(regs,stages,0)){reject(REJECT_TEXTURE,3);return;}
    }
    if(four)for(unsigned i=1;i<units;i++){
        if(!nv2a_wiiu_four_texture(regs+16*i,&stages[i],cube&&i==1)||!d->attr[9+i].size){reject(REJECT_TEXTURE,i);return;}
    }
    if(cube){
        for(unsigned i=0;i<6;i++){
            stages[i+1]=stages[1];
            stages[i+1].offset=regs[16]+i*stages[1].face_stride;
        }
        for(unsigned i=1;i<=6;i++){
            stages[i].face_stride=0;
            stages[i].addr_u=stages[i].addr_v=3;
        }
    }
    const unsigned stream_bytes=params&&!skin?32u:80u;
    unsigned count=d->inline_bytes/stream_bytes;
    const bool layout=count && count<=65536u && (params?
        d->inline_data&&d->inline_buf&&d->inline_bytes==count*stream_bytes:packed_program(d,0,count-1));
    if(skin&&(!params||!skin_ready||(!cube&&v->shader_prog!=1&&v->shader_prog!=0x21))){reject(REJECT_DRAW_STATE,0x534b4e);return;}
    if(params&&(!layout||!rows||!four||four==KELVIN_RESOLVE||!stream_ready)){
        reject(REJECT_DRAW_STATE,0x533332);return;
    }
    bool dense=rows && four!=KELVIN_RESOLVE && layout;
    unsigned lo=0,hi=count-1;
    if(!dense){
        lo=65535;hi=0;
        for(unsigned i=0;i<d->idx_count;i++){
            unsigned x=d->idx[i];if(x<lo)lo=x;if(x>hi)hi=x;
        }
    }
    /* One lifetime for the mesh and all of its sampler records. */
    unsigned records=cube?7u:four&&units?units:1u;
    if(records>7){reject(REJECT_TEXTURE,records);return;}
    Cmd *c=alloc_draw(records);if(!c){reject(REJECT_ALLOC,0);return;}c->kind=DRAW;c->guest_draw=true;c->four=four;c->surface=g->color_offset;capture_target(c,g,v);c->vc=hi-lo+1;c->ic=d->idx_count;
    /* RGB-only T0 has no vertex-color dependency. Pass Q in the unused
     * alpha varying and divide in the fragment shader, after interpolation. */
    c->projected=direct==KELVIN_OPAQUE_RGB&&d->attr[9].size==4&&!rows;
    if(c->projected&&!projected_ready){free_cmd(c);reject(REJECT_SHADER,v->shader_prog);return;}
    if(sprite){c->vc=d->idx_count*4;c->ic=d->idx_count*6;}
    c->raw=params!=NULL;c->skin=skin;
    c->raw_rgba=c->raw&&d->attr[3].type==4;
    c->fetch_id=c->raw_rgba;
    if(c->raw&&!skin&&d->attr[4].offset==28){
        unsigned fmt=d->attr[9].offset==16?1:d->attr[3].offset==12?2:3;
        c->fetch_id|=fmt<<1;
        if(!hal_xr_guest_fetch_ready(c->fetch_id))goto fail;
    }
    if(params){
        if(hi>=count||lo>hi)goto fail;
        memcpy(c->stream_params,params,sizeof c->stream_params);
        /* Disabled fog must export secondary alpha 1 even on folded
         * fog combiners. The VS uses negative control.w for this. */
        if(!v->fog_enable)c->stream_params[47]=-1.f;
    }
    unsigned stride=stream_stride(c);size_t bytes=(size_t)c->vc*stride+(size_t)c->ic*2;
    /* First draw may establish the native display or a cube face without a clear. */
    if((four||morton_target(c))&&g->pitch==c->target_w*4u)bytes+=mark_primary(c);
    if(four&&!c->rt_owner&&(g->clip_w<a.cfg.width||g->clip_h<a.cfg.height)){
        unsigned bpp=target_bpp(g->format);
        if(!bpp||g->clip_x||g->clip_y||g->pitch!=g->clip_w*bpp||v->depth_enable){
            OSLockMutex(&a.lock);
            uint32_t *info=a.stats.rt_failure;
            info[0]=g->color_offset;info[1]=g->format;info[2]=g->pitch;
            info[3]=g->clip_x;info[4]=g->clip_y;info[5]=g->clip_w;info[6]=g->clip_h;
            info[7]=v->depth_enable;info[8]=a.build.bytes;info[9]=v->shader_prog;
            OSUnlockMutex(&a.lock);
            free_cmd(c);reject(REJECT_DRAW_STATE,0x5254);return;
        }
        /* Preserve guest color contents for partial draws, blending,
         * alpha test, culling, and channel masks. Depth-dependent draws
         * require a previously initialized target. */
        c->rt_seed=g->blend_enable||v->atest_enable||v->cull_enable||
          (g->color_keep&(bpp==2?0xffffffu:0xffffffffu))||rows||!full_quad_target(d,g->clip_w,g->clip_h);
        size_t n=(size_t)g->pitch*g->clip_h;
        if(n>BUDGET-a.build.bytes||!(c->rt_initial=malloc(n))||!read_guest(c->surface,c->rt_initial,n))goto fail;
        c->validated_epoch=nv2a_pb_ram_epoch?nv2a_pb_ram_epoch():0;
        c->rt_owner=c;c->target_w=g->clip_w;c->target_h=g->clip_h;bytes+=n;
    }
    if(rows){
        c->matrix=true;
        c->lighting=lit;
        c->fogged=fogged;
        hal_kelvin_clip_rows(c->mvp,rows,scale,offset,c->target_w,c->target_h,nv2a_zmax(g->format));
    }
    bytes+=mark_primary(c);
    if((four||morton_target(c))&&c->rt_owner&&c->target_w<a.cfg.width)c->rt_owner->rt_needed=true;
    if(bytes>BUDGET-a.build.bytes)goto fail;
    if(c->fetch_id>=2)geo_fetch++;
    if(indexed&&dense&&c->raw&&!skin&&!sprite&&!cube&&!g->blend_enable&&!lo&&c->vc==count&&
       d->inline_bytes==32u*c->vc&&resident_mesh(c,d->inline_buf,d->idx))goto vertices_ready;
    if(!(four==KELVIN_RESOLVE?alloc_mesh(c):alloc_stream(c)))goto fail;
    if(rc==RC_MODULATE&&!four&&!rows&&!c->projected)c->movie=movie_get(stages);
    /* Only publish raw screen/object positions to a compatible shader.
     * Movie, projected-Q and two-pass resolve have separate vertex ABIs.
     * Preserve the exact evaluator for translucent glass. */
    c->raster=raster_ready&&c->run&&!params&&!c->movie&&!c->projected&&
              four!=KELVIN_RESOLVE&&(!cube||rows)&&(!sprite||!four);
    if(c->raster){
        float *u=c->stream_params;
        u[0]=2.f/c->target_w;u[1]=2.f/c->target_h;u[2]=1.f/nv2a_zmax(g->format);
        u[3]=rows?0.f:sprite?2.f:1.f;
        u[4]=u[5]=1.f;
        u[6]=point_size/c->target_w;u[7]=-point_size/c->target_h;
        for(unsigned i=8;i<14;i++)u[i]=1.f;
    }
    if(sprite){
        if(!sprite_vertices(c,d,point_size,nv2a_zmax(g->format)))goto fail;
        c->rear_sprite=!four&&v->depth_enable&&g->blend_enable&&d->attr[0].size==4;
        goto vertices_ready;
    }
    /* Decode only indexed vertices, including sparse buffers. Position 0 is
     * already screen-space; reconstruct clip w from D3D RHW when present. */
    const bool packed=layout && !lo && hi+1u==count;
    /* Single producer, one bit per U16 vertex. No draw owns this scratch. */
    static uint32_t seen[65536/32];
    if(!packed){
        memset(c->vertices,0,(size_t)c->vc*stride);
        memset(seen,0,((c->vc+31u)/32u)*sizeof *seen);
    }
    /* Store directly in the arena's native order, including fixed-function
     * and sparse geometry. The resolve path still reads little-endian data. */
    c->native=four!=KELVIN_RESOLVE;
    if(c->native){
        /* Adjust once during the snapshot. Local windows keep the bias
         * and the largest referenced element representable as U16. */
        if(indexed && dense && c->raw && c->run &&
           (const void *)c->vertices==(const void *)d->inline_buf &&
           c->vc<=65536u && c->base_vertex<=65536u-c->vc){
            /* IDs are in [0,vc) by construction. The final arena slice
             * matches the preview, so write adjacent U16 pairs directly. */
            hal_kelvin_rebase(c->indices,d->idx,c->ic,0,c->base_vertex);
            goto vertices_ready;
        }else if(dense){
            if(!hal_kelvin_dense_indices(c->indices,d->idx,c->ic,c->vc,c->base_vertex))goto fail;
        }else hal_kelvin_rebase(c->indices,d->idx,c->ic,lo,c->base_vertex);
    }
    else for(unsigned i=0;i<c->ic;i++){
        unsigned j=d->idx[i]-lo;
        c->indices[2*i]=(uint8_t)j;c->indices[2*i+1]=(uint8_t)(j>>8);
    }
    if(params){
        /* External producers and a failed preview can still supply a
         * detached buffer. Only the exact committed slice is zero-copy. */
        const uint32_t *src=d->inline_buf+lo*(stride/4);
        if((const void *)c->vertices!=(const void *)src)
            memmove(c->vertices,src,(size_t)c->vc*stride);
        goto vertices_ready;
    }
    const bool texels=rc!=RC_COLOR&&(g->tex.color==0x24||g->tex.color==0x25||
        g->tex.color==0x12||g->tex.color==0x1e||
        (packed_font(g->tex.color)&&!nv2a_tex_size_from_format(g->tex.color)));
    const float zmax=nv2a_zmax(g->format);
    if(c->raster){
        if(texels){
            if(!g->tex.width||!g->tex.height)goto fail;
            c->stream_params[4]=1.f/g->tex.width;c->stream_params[5]=1.f/g->tex.height;
        }
        for(unsigned t=1;t<units;t++){
            if(t==1&&v->shader_prog==4)continue; /* T0.zw */
            if(stages[t].color!=0x11&&stages[t].color!=0x12)continue;
            if(!stages[t].width||!stages[t].height)goto fail;
            c->stream_params[6+2*t]=1.f/stages[t].width;
            c->stream_params[7+2*t]=1.f/stages[t].height;
        }
    }
    const bool force_fog=!v->fog_enable&&(v->rc_fcw0==0x130c0300||v->rc_fcw0==0x13000300);
    /* Resolve all layout decisions once for dense lit/fogged batches.
     * Texel coordinates and projected UVs stay below. */
    if(rows&&packed&&c->native&&rc==RC_MODULATE&&!texels&&
       v->shader_prog!=4&&units<=2&&
       (units<2||(stages[1].color!=0x11&&stages[1].color!=0x12))){
        unsigned color=direct==KELVIN_OPAQUE_RGB?HAL_PACK_OPAQUE:
                       direct==KELVIN_DIFFUSE?HAL_PACK_DIFFUSE:twice?HAL_PACK_DOUBLE:HAL_PACK_PRIMARY;
        /* Populate small tiles while both streams are resident in L1.
         * dcbz allocates a cache line without fetching obsolete MEM2 data.
         * Only use it for complete lines owned by this arena slice, never
         * shared edges, fallback allocations, indices or borrowed data. */
        /* Even extended input + output fits in 10 KiB per tile. */
        enum { PACK_TILE=64 };
        for(unsigned first=0;first<c->vc;first+=PACK_TILE){
            unsigned n=c->vc-first;
            if(n>PACK_TILE)n=PACK_TILE;
            uint8_t *out=c->vertices+(size_t)first*stride;
            const uint32_t *in=d->inline_buf+20*first;
#ifdef ESPRESSO
            /* Prime the first four 80-byte records while allocating the
             * output lines. Keep all cache hints outside the DP4 loop.
             * Every referenced line lies inside the checked input tile. */
            if(n>=4){
                for(unsigned lane=0;lane<80;lane+=8)
                    __asm__ volatile("dcbt 0,%0" :: "r"(in+lane));
            }
            if(c->run){
                uintptr_t line=((uintptr_t)out+31u)&~(uintptr_t)31;
                uintptr_t end=(uintptr_t)out+n*stride;
                for(;line+32<=end;line+=32)
                    __asm__ volatile("dcbz 0,%0" :: "r"(line) : "memory");
            }
#endif
            if(!hal_kelvin_pack_matrix((uint32_t *)out,in,n,c->raster?NULL:c->mvp,
                                       four!=0,cube?3:units==2?2:0,force_fog,color))goto fail;
        }
        goto vertices_ready;
    }
    /* Bypass generic per-attribute conversion for a complete dense
     * rectangle/strip. Never read holes from a sparse indexed list. */
    if(!packed&&c->raster&&!rows&&!four&&!direct&&!twice&&rc==RC_MODULATE&&
       d->inline_data&&d->inline_buf&&uv_slot==9&&c->ic==c->vc&&!lo){
        const VertexAttr *p=d->attr,*col=p+3,*uv=p+9;
        unsigned dim=p->size,words=dim+3;
        if(p->type==2&&dim>=2&&dim<=4&&p->offset==0&&p->stride==words*4&&
           col->type==0&&col->size==4&&col->offset==dim*4&&col->stride==p->stride&&
           uv->type==2&&uv->size==2&&uv->offset==dim*4+4&&uv->stride==p->stride&&
           d->inline_bytes==words*4*c->vc){
            unsigned i=0;
            for(;i<c->vc&&d->idx[i]==i;i++){
                const uint32_t *src=d->inline_buf+i*words;
                float *out=(float *)(c->vertices+i*40);
                if(!hal_hud_vertex(out,src,dim))goto fail;
                nv2a_rc_unpack(src[dim],out+6);
            }
            if(i==c->vc){
                static unsigned hud;
                if(xr_telemetry_note&&!(hud++&8191u))xr_telemetry_note("telemetry=gx2_hud draws=%u dim=%u",hud,dim);
                goto vertices_ready;
            }
        }
    }
    for(unsigned i=0;i<(packed?c->vc:c->ic);i++){
        unsigned j=packed?i:d->idx[i]-lo;
        float p[4],uv[4],col[4]={1,1,1,1};
        const uint32_t *src=packed?d->inline_buf+20*j:NULL;
        if(packed){
            memcpy(p,src,16);memcpy(col,src+4,16);memcpy(uv,src+8,8);
        }else{
            uint32_t bit=1u<<(j&31);
            if(seen[j>>5]&bit)continue;
            seen[j>>5]|=bit;
            if(!attr(d,0,j+lo,p)||!attr(d,uv_slot,j+lo,uv)||(d->attr[3].size&&!attr(d,3,j+lo,col))){goto fail;}
        }
        if(rc==RC_TEXTURE||rc==RC_TEXTURE_CONSTANT_ALPHA){
            col[0]=col[1]=col[2]=1.f;
            col[3]=rc==RC_TEXTURE?1.f:(float)(v->rc_f0[0]>>24)/255.f;
        }
        if(twice||direct==KELVIN_DIFFUSE)for(unsigned k=0;k<3;k++)col[k]*=2.f;
        if(direct==KELVIN_DIFFUSE)col[3]=1.f;
        if(direct==KELVIN_OPAQUE_RGB){col[0]=col[1]=col[2]=1.f;col[3]=c->projected?uv[3]:0.f;}
        /* Write projected Q, dual UVs and diffuse alpha directly into the
         * uncommitted slice. Resolve keeps its little-endian scratch path. */
        uint8_t *vertex=c->vertices+(size_t)j*stride;
        float resolve[20];
        float *q=c->native?(float *)vertex:resolve;
        if(c->raster){
            if(!rows){
                if(d->attr[0].size!=4)p[3]=1.f;
                if(!p[3]||fabsf(p[3])<0x1p-126f)goto fail;
            }
            memcpy(q,p,16);
        }else if(rows)hal_kelvin_clip(q,c->mvp,p);
        else{
            float w=1.f;
            if(d->attr[0].size==4){
                if(p[3]==0||!isfinite(1/p[3])){goto fail;}
                w=1.f/p[3];
            }
            q[0]=(2*p[0]/c->target_w-1)*w;q[1]=(1-2*p[1]/c->target_h)*w;
            q[2]=(p[2]/zmax)*w;q[3]=w;
        }
        q[4]=texels&&!c->raster?uv[0]/g->tex.width:uv[0];
        q[5]=texels&&!c->raster?uv[1]/g->tex.height:uv[1];
        memcpy(q+6,col,sizeof col);
        if(four){
            for(unsigned k=10;k<16;k++)q[k]=0;
            for(unsigned t=1;t<units;t++){
                float u[4];if(packed)memcpy(u,src+8+2*t,8);else if(!attr(d,9+t,j+lo,u)){goto fail;}
                bool linear=!c->raster&&(stages[t].color==0x11||stages[t].color==0x12);
                q[8+2*t]=linear?u[0]/stages[t].width:u[0];q[9+2*t]=linear?u[1]/stages[t].height:u[1];
            }
            if(cube){
                if(packed)memcpy(q+12,src+12,4);
                else{
                    float z[4];if(!attr(d,11,j+lo,z)){goto fail;}
                    q[12]=z[0];
                }
            }
            if(packed)memcpy(q+16,src+16,16);
            else if(!d->attr[4].size)memset(q+16,0,16);
            else if(!attr(d,4,j+lo,q+16)){goto fail;}
            if(force_fog)q[19]=1.f;
            if(v->shader_prog==4){
                float zw[4];
                if(!d->attr[10].size||!attr(d,10,j+lo,zw)){goto fail;}
                q[10]=zw[0];q[11]=zw[1];
            }
        }
        if(c->native){
            uint32_t bad=0;
            for(unsigned k=0;k<stride/4;k++){
                uint32_t word;memcpy(&word,q+k,4);
                bad|=hal_kelvin_invalid_lane(word);
            }
            if(bad>>31)goto fail;
            continue;
        }
        for(unsigned k=0;k<stride/4;k++){
            uint32_t bits;
            memcpy(&bits,q+k,4);
            if((bits&0x7f800000u)==0x7f800000u){goto fail;}
            bits=__builtin_bswap32(bits);
            memcpy(vertex+4*k,&bits,4);
        }
    }
vertices_ready:
    if(c->movie){c->yuv=true;c->texture_offset=stages[0].offset;}
    else if(rc!=RC_COLOR){if(!texture(c,&stages[0],!four&&!g->blend_enable&&!v->atest_enable&&(g->color_keep&0xff000000u)==0xff000000u,regs)){OSLockMutex(&a.lock);a.stats.texture_fail_reason=c->texture_fail;a.stats.texture_fail_format=g->tex.color;a.stats.texture_fail_width=g->tex.width;a.stats.texture_fail_height=g->tex.height;a.stats.texture_fail_offset=g->tex.offset;a.stats.texture_fail_frame_bytes=a.build.bytes;OSUnlockMutex(&a.lock);free_cmd(c);reject(REJECT_TEXTURE,g->tex.filter);return;}if(!c->shared_tex)bytes+=c->packed_bytes+(c->texture_bytes?c->texture_bytes:c->mip.image.length);}
    /* A8 scene storage sometimes doubles as an opaque scan image. Only
     * reinterpret the zero-cleared, RGB-only scene during a separate
     * source-over composite. Leave genuine A8 masks and bloom taps intact. */
    const Cmd *scene=c->rt_source;
    if(scene&&scene->target_format==0x128&&scene->kind==COLOR&&scene->rgba[3]==0.f&&
       scene->surface!=c->surface&&scene->target_w==c->target_w&&scene->target_h==c->target_h&&
       g->blend_enable&&g->blend_sfactor==0x302&&g->blend_dfactor==0x303&&
       !v->atest_enable&&g->blend_equation==0x8006){
        c->force_alpha=true;
        for(const Cmd *w=scene->next;w;w=w->next)
            if(w->rt_owner==scene&&(w->kind==COLOR||
               (w->kind==DRAW&&(w->state.color_keep&0xff000000u)!=0xff000000u))){
                c->force_alpha=false;break;
            }
    }
    if(four){
        for(unsigned t=1;t<(cube?7:units);t++){
            Cmd *x=c+t;c->extra[t-1]=x;
            x->four=four;x->surface=c->surface;x->rt_owner=c->rt_owner;x->target_pitch=c->target_pitch;x->target_h=c->target_h;
            Cmd *same=NULL;
            for(unsigned k=0;!cube&&k<t;k++)if(!memcmp(&stages[k],&stages[t],sizeof(Texture))&&
               regs[k*16+3]==regs[t*16+3]&&regs[k*16+9]==regs[t*16+9]){same=k?c->extra[k-1]:c;break;}
            if(same){x->tex=same->tex;x->mip=same->mip;x->shared_tex=true;x->rt_source=same->rt_source;
                x->force_alpha=same->force_alpha;x->mip_count=same->mip_count;x->texture_bytes=same->texture_bytes;
                x->mip_filter=same->mip_filter;x->mip_control=same->mip_control;
                x->border=same->border;x->filtered=same->filtered;x->clamp_u=same->clamp_u;x->clamp_v=same->clamp_v;
                x->texture_offset=same->texture_offset;x->texture_guest_format=same->texture_guest_format;
            }else if(!texture(x,&stages[t],false,regs+16*(cube?1:t))){free_cmd(c);reject(REJECT_TEXTURE,t);return;}
            if(cube){
                x->cube_face=true;
                if(x->rt_source)x->rt_source->cube_target=true;
            }
            if(!x->shared_tex)bytes+=x->packed_bytes+(x->texture_bytes?x->texture_bytes:x->mip.image.length);
        }
        for(unsigned i=0;i<8;i++){unpack_factor(v->rc_f0[i],c->factors[2*i]);unpack_factor(v->rc_f1[i],c->factors[2*i+1]);}
        /* Stage 1 SET_BUMP_ENV_MAT occupies 0x1b68..0x1b74. */
        if(v->shader_prog==0xc1)hal_kelvin_bump_matrix(c->factors[14],regs+16+10);
        if(four==NV2A_GSH_FACTOR){
            if(nv2a_factor_source(v->rc_cicw[0],0)==2)memcpy(c->factors[0],c->factors[1],3*sizeof(float));
            if(nv2a_factor_source(v->rc_aicw[0],16)==2)c->factors[0][3]=c->factors[1][3];
        }
        unpack_factor(v->rc_sf[0],c->factors[16]);unpack_factor(v->rc_sf[1],c->factors[17]);
        c->factors[18][0]=(g->format&15)==3&&nv2a_pb_dither_enabled()?1.f:0.f;
    }
    c->state=(HalNvDrawState){.guest_clip=true,.clip_x=g->clip_x,.clip_y=g->clip_y,.clip_w=g->clip_w,.clip_h=g->clip_h,.source_w=c->target_w,.source_h=c->target_h,.color_keep=g->color_keep,.depth_test=v->depth_enable,.depth_write=v->depth_mask,.blend=g->blend_enable,.guest_blend=true,.blend_state=blend,.alpha_test=v->atest_enable,
      .depth_compare=(GX2CompareFunction)(v->depth_func>=0x200&&v->depth_func<=0x207?v->depth_func-0x200:7),.alpha_compare=(GX2CompareFunction)(v->atest_func>=0x200&&v->atest_func<=0x207?v->atest_func-0x200:7),.alpha_ref=(v->atest_ref&255)/255.f,.point_size=point_size,.primitive=points?(sprite?HAL_NV_TRIANGLES:HAL_NV_POINTS):d->prim==NV_PRIM_LINES?HAL_NV_LINES:d->prim==NV_PRIM_TRIANGLES?HAL_NV_TRIANGLES:HAL_NV_TRIANGLE_STRIP};
    /* NV097 winding is screen-space (Y down), as is GX2's front-face
     * selector. Cull state is per draw; lines have no polygon faces. */
    if(params||c->raster)c->state.lighting=c->stream_params;
    c->state.front_face=v->front_face==0x900?GX2_FRONT_FACE_CW:GX2_FRONT_FACE_CCW;
    if(v->cull_enable&&!points&&d->prim!=NV_PRIM_LINES){
        c->state.cull_front=v->cull_face==0x404||v->cull_face==0x408;
        c->state.cull_back=v->cull_face==0||v->cull_face==0x405||v->cull_face==0x408;
    }
    if(points&&xr_telemetry_note){
        static unsigned noted;
        unsigned bit=sprite?4u:rc==RC_COLOR?1u:2u;
        if(!(noted&bit)){
            noted|=bit;
            xr_telemetry_note("telemetry=gx2_points count=%u size_eighths=%u texture=%u unit=%u sprite=%u",
                d->idx_count,(unsigned)(point_size*8),rc!=RC_COLOR,point3?3u:0u,(unsigned)sprite);
        }
    }
    if(append(c,bytes)){
        /* Producer-only state. The clip rectangle bounds potentially
         * visible pixels. Never block a guest query on frame submission. */
        if(a.zpass){
            uint32_t area=g->clip_w*g->clip_h;
            a.zpass_pixels=area>UINT32_MAX-a.zpass_pixels?UINT32_MAX:a.zpass_pixels+area;
        }
        /* Single writer. A relaxed load/store avoids an Espresso
         * reservation loop and preserves visibility before FLIP. */
        count_draw(&a.accepted);
        if(direct==KELVIN_DIFFUSE)count_draw(&a.clip_diffuse);
        if(four&&units==4)count_draw(&a.four_submitted);
    }
    return;
fail:free_cmd(c);reject(REJECT_VERTEX,0);
}
static void queue_clear(bool depth,uint32_t mask){
    if(a.build.bad)return;
    const struct nv2a_pb_gpu *g=nv2a_pb_gpu_state();const struct nv2a_pb_vsh *v=nv2a_pb_vsh_state();
    Cmd *c=calloc(1,sizeof *c);if(!c){reject(REJECT_ALLOC,0);return;}
    c->surface=g->color_offset;capture_target(c,g,v);
    /* A smaller full, tightly pitched RGBA32/RGB565 clear establishes a target.
     * The snapshot guards CPU modification before a later texture bind. */
    size_t marker_bytes=0;
    unsigned bpp=target_bpp(g->format);
    bool full_color=mask==0xf0||(bpp==2&&mask==0x70);
    /* A full-width scissored clear does not shrink the display allocation. */
    if(!depth&&full_color&&!c->rt_owner&&bpp&&
       (!morton_target(c)||(g->clip_w==c->target_w&&g->clip_h==c->target_h))&&
       !(bpp==4&&g->pitch==c->target_w*4u&&g->clip_h<c->target_h)&&
       !g->clip_x&&!g->clip_y&&g->clip_w&&g->clip_h&&g->clip_w<=a.cfg.width&&g->clip_h<=a.cfg.height&&
       g->pitch==g->clip_w*bpp){
        uint32_t box[4];
        if(nv2a_clear_box(g,g->clip_w,g->clip_h,box)&&!box[0]&&!box[1]&&box[2]==g->clip_w&&box[3]==g->clip_h){
            marker_bytes=(size_t)g->pitch*g->clip_h;
            if(marker_bytes<=BUDGET-a.build.bytes){
                c->rt_initial=malloc(marker_bytes);
                if(c->rt_initial&&read_guest(c->surface,c->rt_initial,marker_bytes)){
                    c->validated_epoch=nv2a_pb_ram_epoch?nv2a_pb_ram_epoch():0;
                    c->rt_owner=c;c->target_w=g->clip_w;c->target_h=g->clip_h;
                }else{free(c->rt_initial);c->rt_initial=NULL;marker_bytes=0;}
            }else marker_bytes=0;
        }
    }
    marker_bytes+=mark_primary(c);
    uint32_t box[4];if(!nv2a_clear_box(g,c->target_w,c->target_h,box)){free_cmd(c);return;}
    if(bpp==2){uint32_t raw=g->clear_color;c->rgba[0]=((raw>>11)&31)/31.f;c->rgba[1]=((raw>>5)&63)/63.f;c->rgba[2]=(raw&31)/31.f;c->rgba[3]=1.f;}else nv2a_rc_unpack(g->clear_color,c->rgba);c->depth=nv2a_zclear_depth(g->format,v->zclear);
    if(!box[0]&&!box[1]&&box[2]==c->target_w&&box[3]==c->target_h&&(depth||full_color)){
        c->kind=depth?DEPTH:COLOR;append(c,marker_bytes);return;
    }
    /* GX2 native clear is whole-surface. Partial clear uses a rectangle
     * with depth ALWAYS and the precise channel write mask. */
    c->kind=DRAW;c->vc=4;c->ic=6;
    if(!alloc_stream(c)){free_cmd(c);reject(REJECT_ALLOC,0);return;}
    c->native=true;
    const unsigned idx[]={0,1,2,0,2,3};
    for(unsigned i=0;i<6;i++)((uint16_t *)c->indices)[i]=c->base_vertex+idx[i];
    for(unsigned i=0;i<4;i++){
        float p[10]={(i==0||i==3)?-1.f:1.f,i<2?1.f:-1.f,depth?c->depth:0.f,1,0,0,c->rgba[0],c->rgba[1],c->rgba[2],c->rgba[3]};
        memcpy(c->vertices+40*i,p,sizeof p);
    }
    c->state=(HalNvDrawState){.guest_clip=true,.clip_x=box[0],.clip_y=box[1],.clip_w=box[2]-box[0],.clip_h=box[3]-box[1],
        .source_w=c->target_w,.source_h=c->target_h,.color_keep=depth?0xffffffffu:~((mask&0x10?0xff0000u:0)|(mask&0x20?0xff00u:0)|(mask&0x40?0xffu:0)|(mask&0x80?0xff000000u:0)),
        .depth_test=depth,.depth_write=depth,.depth_compare=GX2_COMPARE_FUNC_ALWAYS,.alpha_compare=GX2_COMPARE_FUNC_ALWAYS,.primitive=HAL_NV_TRIANGLES};
    append(c,172+marker_bytes);
}
static void on_clear(uint32_t p){if(p&0xf0)queue_clear(false,p&0xf0);}
static void on_zclear(uint32_t p){if(p&2){reject(REJECT_CLEAR,p);return;}if(p&1)queue_clear(true,0);}
static void on_flip(uint32_t surface,uint32_t pitch){
    if(hal_xr_rear_heading)a.build.heading=hal_xr_rear_heading();
    if(a.build.heading && hal_xr_rear_position){
        float car[3];
        hal_xr_rear_position(car);
        a.build.rear_pose=hal_rear_camera(a.build.rear_vp,a.build.heading,car);
        a.build.rear_repeat=hal_xr_rear_repeat&&hal_xr_rear_repeat();
    }
    ++a.frame;memset(a.targets[a.frame&1],0,sizeof a.targets[0]);a.last_target_end=0;
    memset(a.tex_head,0,sizeof a.tex_head);
    memset(a.surface_head,0,sizeof a.surface_head);
    memset(a.surface_tail,0,sizeof a.surface_tail);
    /* Publish both vertex and index data from the CPU that wrote it.
     * Runs have cache-line-aligned storage and padded byte extents. */
    if(!a.build.bad)for(MeshRun *run=a.build.runs;run;run=run->next){
        /* One producer. Finish all outstanding writebacks before queue publication. */
        if(run->next)DCFlushRangeNoSync(run->data,run->used);
        else DCFlushRange(run->data,run->used);
    }
    (void)pitch;uint64_t queued=OSGetSystemTime();OSLockMutex(&a.lock);
    a.stats.texture_snapshot_hits+=a.build.snapshot_hits;
    /* append already charged the payload. Also account for alignment
     * and unused headroom in the queue, including burst overflow runs. */
    a.build.bytes+=a.build.reserved-a.build.payload;
    a.arena_hint=a.build.used+a.build.used/8;
    /* The presenter can reclaim pending bytes while the producer sleeps.
     * Bound the wait if scanout stalls, and never wait on the GX2 owner. */
    if(!a.build.bad&&a.build.head&&!hal_gx2_owner()&&
       (a.pending_count==MAX_PENDING||a.build.bytes>QUEUE_BUDGET-a.pending_bytes)){
        const OSTime start=OSGetSystemTime();
        do{
            OSUnlockMutex(&a.lock);
            OSSleepTicks(OSMillisecondsToTicks(1));
            OSLockMutex(&a.lock);
        }while((a.pending_count==MAX_PENDING||a.build.bytes>QUEUE_BUDGET-a.pending_bytes)&&
               OSGetSystemTime()-start<(OSTime)OSMillisecondsToTicks(1500));
    }
    if(a.build.bad||a.pending_count==MAX_PENDING||a.build.bytes>QUEUE_BUDGET-a.pending_bytes){
        a.stats.dropped++;if(!a.build.bad)a.stats.queue_overflow++;free_frame(&a.build);
    }else if(a.build.head){
        a.build.surface=surface;unsigned tail=(a.pending_head+a.pending_count)%MAX_PENDING;
        a.build.phases[2]=OSGetSystemTime()-queued;
        if(xr_profile_flip)xr_profile_flip(&a.build.guest_ticks,&a.build.dma_ticks,a.build.phases);
        a.pending[tail]=a.build;a.pending_bytes+=a.build.bytes;a.pending_count++;
        if(a.pending_count>a.stats.queue_peak)a.stats.queue_peak=a.pending_count;
        a.stats.queue_depth=a.pending_count;memset(&a.build,0,sizeof a.build);a.stats.frames++;
    }
    OSUnlockMutex(&a.lock);
}
/* A video-only flip owns a separate command list; it never completes or
 * corrupts an in-progress Kelvin frame. Host GX2 calls remain on CPU1. */
bool hal_xr_pvideo_submit(void *unused,uint8_t *rgba,unsigned w,unsigned h,unsigned x,unsigned y){
    (void)unused;
    if(!a.registered||!rgba||!w||!h||x>=a.cfg.width||y>=a.cfg.height||w>2048||h>2048)return false;
    unsigned cw=w<a.cfg.width-x?w:a.cfg.width-x,ch=h<a.cfg.height-y?h:a.cfg.height-y;
    size_t bytes=(size_t)w*h*4+172;if(bytes>BUDGET)return false;
    Cmd *c=calloc(1,sizeof *c);if(!c)return false;
    c->kind=DRAW;c->vc=4;c->ic=6;
    if(!alloc_mesh(c)){free_cmd(c);return false;}
    const unsigned indices[]={0,1,2,0,2,3};
    for(unsigned i=0;i<6;i++){c->indices[2*i]=indices[i];c->indices[2*i+1]=0;}
    for(unsigned i=0;i<4;i++){
        float px=(float)(x+(i==0||i==3?0:cw)),py=(float)(y+(i<2?0:ch));
        float q[10]={2*px/a.cfg.width-1,1-2*py/a.cfg.height,0,1,
                     i==0||i==3?0:(float)cw/w,i<2?0:(float)ch/h,1,1,1,1};
        for(unsigned j=0;j<10;j++)putf(c->vertices+i*40+j*4,q[j]);
    }
    c->mip=(HalTexMipLevel){{HAL_TEX_RGBA8,w,h,rgba,(size_t)w*h*4,(size_t)w*4},false};
    c->clamp_u=c->clamp_v=GX2_TEX_CLAMP_MODE_CLAMP;c->filtered=true;c->mip_filter=0x02020000;
    c->state=(HalNvDrawState){.guest_clip=true,.clip_x=x,.clip_y=y,.clip_w=cw,.clip_h=ch,.source_w=a.cfg.width,.source_h=a.cfg.height,.depth_compare=GX2_COMPARE_FUNC_ALWAYS,.alpha_compare=GX2_COMPARE_FUNC_ALWAYS,.primitive=HAL_NV_TRIANGLES};
    OSLockMutex(&a.lock);
    if(a.pending_count==MAX_PENDING||bytes>QUEUE_BUDGET-a.pending_bytes){a.stats.queue_overflow++;a.stats.dropped++;OSUnlockMutex(&a.lock);free_cmd(c);return false;}
    c->tex=rgba;unsigned tail=(a.pending_head+a.pending_count)%MAX_PENDING;
    a.pending[tail]=(Frame){.head=c,.tail=c,.bytes=bytes,.count=1,.video=true};
    a.pending_bytes+=bytes;a.pending_count++;a.stats.frames++;a.stats.queue_depth=a.pending_count;
    if(a.pending_count>a.stats.queue_peak)a.stats.queue_peak=a.pending_count;
    OSUnlockMutex(&a.lock);return true;
}
unsigned hal_xr_pvideo_frames(void){if(!a.registered)return 0;OSLockMutex(&a.lock);unsigned n=a.video_frames;OSUnlockMutex(&a.lock);return n;}
static void on_draw(const struct nv2a_pb_draw *d){submit_draw(d,NULL,NULL,NULL,false,false,NULL,false,false);}
void hal_xr_material_draw(const struct nv2a_pb_draw *d,const float rows[4][4],
                        const float *scale,const float *offset,bool lit,bool fogged){
    submit_draw(d,rows,scale,offset,lit,fogged,NULL,false,false);
}
void hal_xr_stream32_draw(const struct nv2a_pb_draw *d,const float rows[4][4],
        const float *scale,const float *offset,const float params[12][4]){
    submit_draw(d,rows,scale,offset,params[11][0]!=0.f,params[11][3]>=0.f,params,false,false);
}
/* Private entry for a complete pre-remapped list or strip. The producer
 * assigned dense IDs while reading the guest index list. State, texture
 * binding, retirement and presentation still have a single owner. */
void hal_xr_indexed_draw(const struct nv2a_pb_draw *d,const float rows[4][4],
        const float *scale,const float *offset,const float params[12][4]){
    submit_draw(d,rows,scale,offset,params[11][0]!=0.f,params[11][3]>=0.f,params,true,false);
}
/* Same proven dense list as hal_xr_indexed_draw, with extended attributes. */
void hal_xr_indexed_skin_draw(const struct nv2a_pb_draw *d,const float rows[4][4],
        const float *scale,const float *offset,const float params[12][4]){
    submit_draw(d,rows,scale,offset,params[11][0]<4.f,params[11][3]>=0.f,params,true,true);
}
void hal_xr_skin_draw(const struct nv2a_pb_draw *d,const float rows[4][4],
        const float *scale,const float *offset,const float params[12][4]){
    submit_draw(d,rows,scale,offset,params[11][0]<4.f,params[11][3]>=0.f,params,false,true);
}
static void on_zpass(int enabled){a.zpass=enabled!=0;}
static void on_zpass_clear(void){a.zpass_pixels=0;}
static const struct nv2a_pb_backend backend={.on_zpass=on_zpass,.on_zpass_clear=on_zpass_clear,.on_clear=on_clear,.on_zclear=on_zclear,.on_draw=on_draw,.on_flip=on_flip};
uint32_t hal_xr_zpass_estimate(const struct nv2a_pb_backend *b){
    return b==&backend?a.zpass_pixels:0;
}
bool hal_xr_matrix_ready(const struct nv2a_pb_backend *b){return matrix_ready&&b==&backend;}
/* Only select packed output after the material and shader have passed
 * eligibility checks. Keep texel, projected and resolve draws on CPU. */
bool hal_xr_stream32_ready(const struct nv2a_pb_backend *b){
    if(!stream_ready||b!=&backend)return false;
    const struct nv2a_pb_gpu *g=nv2a_pb_gpu_state();
    const struct nv2a_pb_vsh *v=nv2a_pb_vsh_state();
    unsigned four=nv2a_wiiu_four_variant(v);
    if(!four||four==KELVIN_RESOLVE||!a.four_loaded[four-1])return false;
    unsigned units=nv2a_wiiu_units(four);
    if(units>2)return false;
    if(units){
        unsigned fmt=g->tex.color;
        if(!g->tex.valid||fmt==0x24||fmt==0x25||fmt==0x12||fmt==0x1e||
           (packed_font(fmt)&&!nv2a_tex_size_from_format(fmt)))return false;
    }
    if(units==2&&v->shader_prog!=0x61){
        Texture second;
        if(!nv2a_wiiu_four_texture(nv2a_pb_tex_regs()+16,&second,0)||
           second.color==0x11||second.color==0x12)return false;
    }
    return true;
}
bool hal_xr_skin_ready(const struct nv2a_pb_backend *b){
    const struct nv2a_pb_vsh *v=nv2a_pb_vsh_state();
    return skin_ready&&b==&backend&&(v->shader_prog==0x61||v->shader_prog==1||v->shader_prog==0x21);
}
static void init_matrix_groups(void){
    projected_ready=hal_xr_projected_load(&projected_group);
    if(!hal_xr_matrix_load(&matrix_groups[0],false))return;
    if(!hal_xr_matrix_load(&matrix_groups[1],true)){hal_xr_shader_free(&matrix_groups[0]);return;}
    for(unsigned i=0;i<NV2A_GSH_COUNT;i++)if(a.four_loaded[i]&&
       matrix_groups[1].vertexShader->mode!=a.four_shader[i].pixelShader->mode){
        hal_xr_shader_free(&matrix_groups[1]);hal_xr_shader_free(&matrix_groups[0]);return;
    }
    matrix_ready=true;
    if(!hal_xr_stream32_load(&stream_owner))return;
    if(!hal_xr_stream32_rgba_load(&rgba_owner)){hal_xr_shader_free(&stream_owner);return;}
    /* The cache compares group addresses. Only the two stream owners and
     * four_shader own the code referenced by these immutable views. */
    for(unsigned i=0;i<NV2A_GSH_COUNT;i++)if(a.four_loaded[i]){
        if(stream_owner.vertexShader->mode!=a.four_shader[i].pixelShader->mode){
            hal_xr_shader_free(&rgba_owner);hal_xr_shader_free(&stream_owner);return;
        }
        stream_views[0][i]=stream_owner;
        stream_views[1][i]=rgba_owner;
        for(unsigned j=0;j<2;j++)stream_views[j][i].pixelShader=a.four_shader[i].pixelShader;
    }
    for(unsigned j=2;j<8;j++){
        if(!(fetch_ok[j]=hal_xr_guest_fetch_load(&guest_fetch[j],j)))continue;
        for(unsigned i=0;i<NV2A_GSH_COUNT;i++)if(a.four_loaded[i]){
            stream_views[j][i]=guest_fetch[j];
            stream_views[j][i].pixelShader=a.four_shader[i].pixelShader;
        }
    }
    stream_ready=true;
    if(!hal_xr_skin_load(&skin_owner))return;
    for(unsigned i=0;i<NV2A_GSH_COUNT;i++)if(a.four_loaded[i]){
        if(skin_owner.vertexShader->mode!=a.four_shader[i].pixelShader->mode){
            hal_xr_shader_free(&skin_owner);return;
        }
        skin_views[i]=skin_owner;
        skin_views[i].pixelShader=a.four_shader[i].pixelShader;
    }
    skin_ready=true;
}
bool hal_xr_nv2a_register(const HalXrNvConfig *cfg){
    if(a.registered||!cfg||!cfg->read||!cfg->shader||!cfg->width||!cfg->height)return false;
    memset(&a,0,sizeof a);OSInitMutex(&a.lock);OSInitMutex(&a.page_lock);
    atomic_init(&a.accepted,0);atomic_init(&a.clip_diffuse,0);atomic_init(&a.four_submitted,0);
    for(unsigned i=0;i<256;i++)factor_channel[i]=(float)i/255.f;
    a.cfg=*cfg;
    hal_nv2a_identity_override(NULL,NULL);
    /* The scene VS consumes little-endian float words even before the
     * diagnostic pass runs, or when readback is disabled altogether. */
    const GX2VertexShader *base=cfg->shader->vertexShader;
    hal_gx2_matrix_swap_shader(hal_xr_scene_matrix(base)?base:NULL);
    hal_gx2_expand_bc_uploads(false);
    for(unsigned i=0;i<NV2A_GSH_COUNT;i++)a.four_loaded[i]=hal_xr_four_shader_load(&a.four_shader[i],i+1);
    init_matrix_groups();
    init_raster();
    /* Sample after the mandatory guest and WHB allocations. Keep this
     * immutable while producer and presenter share in-flight frames. */
    /* The default allocator can own the entire base heap. If the
     * reported capacity is unknown, prove a lower bound once, without
     * writing to the probe or holding it across guest startup. */
    unsigned heap=hal_gx2_heap_budget();
    HalGX2HeapInfo info=hal_gx2_heap_info(true);
    unsigned available=info.free_bytes==UINT32_MAX?0:info.free_bytes;
    bool probed=!available;
    if(probed){
        /* A single large allocation underestimates fragmented MEM2.
         * Hold the blocks together so no free range is counted twice.
         * No guest threads or texture uploads are running yet. */
        void *blocks[24];
        unsigned count=0;
        for(unsigned step=64u*1024u*1024u;step>=8u*1024u*1024u;step/=2){
            while(count<24&&available+step<=2u*HAL_TEXTURE_CACHE_MAX){
                void *block=MEMAllocFromDefaultHeapEx(step,4096);
                if(!block)break;
                blocks[count++]=block;
                available+=step;
            }
        }
        while(count)MEMFreeToDefaultHeap(blocks[--count]);
    }
    cache_limit=hal_texture_budget(available);
    evictions=0;
    if(xr_telemetry_note)xr_telemetry_note("telemetry=tex_budget available=%u limit=%u probed=%u",available,cache_limit,probed);
    a.limits=hal_xr_pool_limits(heap);
    if(xr_telemetry_note)xr_telemetry_note("telemetry=gx2_pool heap_bytes=%u texture_bytes=%u arena_bytes=%u seed_bytes=%u display_slots=%u cube_slots=%u",
        heap,a.limits.texture_bytes,a.limits.arena_bytes,a.limits.seed_bytes,a.limits.display_slots,a.limits.cube_slots);
    movie_consumed=false;movie_ready=hal_xr_yuv_shader_load(&movie_shader);
    a.previous=nv2a_pb_get_backend();a.registered=true;nv2a_pb_set_backend(&backend);
    return true;
}
static void release_textures(void);
static MeshRun *unfenced;
void hal_xr_nv2a_unregister(void){if(!a.registered)return;hal_nv2a_identity_override(NULL,NULL);hal_gx2_matrix_swap_shader(NULL);
    hal_gx2_expand_bc_uploads(false);
    if(a.native_loaded&&hal_gx2_sync())WHBGfxFreeShaderGroup(&a.native_owner);
    if(raster_ready){
        raster_ready=false;hal_xr_shader_free(raster_owner+1);hal_xr_shader_free(raster_owner);
    }
    if(skin_ready){skin_ready=false;hal_xr_shader_free(&skin_owner);}
    for(unsigned j=2;j<8;j++)if(fetch_ok[j]){
        hal_xr_shader_free(&guest_fetch[j]);fetch_ok[j]=false;
    }
    if(stream_ready){stream_ready=false;hal_xr_shader_free(&rgba_owner);hal_xr_shader_free(&stream_owner);}
    if(hal_gx2_healthy()){
        for(unsigned k=0;k<GEO_SLOTS;k++){
            Geometry *g=sectors+k;
            if(g->allocation&&!atomic_load(&g->refs)){
                MEMFreeToDefaultHeap(g->allocation);geo_bytes-=g->bytes;
                g->allocation=NULL;g->run=NULL;g->bytes=0;
            }
        }
    }
    release_textures();if(projected_ready){hal_xr_shader_free(&projected_group);projected_ready=false;}if(matrix_ready){matrix_ready=false;hal_xr_shader_free(&matrix_groups[0]);hal_xr_shader_free(&matrix_groups[1]);}nv2a_pb_set_backend(a.previous);for(unsigned i=0;i<MAX_PENDING;i++)free_frame(&a.pending[i]);free_frame(&a.build);pages_shutdown();for(unsigned i=0;i<NV2A_GSH_COUNT;i++)if(a.four_loaded[i])hal_xr_shader_free(&a.four_shader[i]);a.registered=false;
    if(movie_ready&&hal_gx2_sync()){
        for(unsigned i=0;i<MOVIE_SLOTS;i++)movie_free(movies+i);
        hal_xr_shader_free(&movie_shader);
    }
    movie_ready=false;
}
HalXrNvStats hal_xr_nv2a_stats(void){if(!a.registered)return (HalXrNvStats){0};OSLockMutex(&a.lock);HalXrNvStats r=a.stats;
    r.accepted=atomic_load_explicit(&a.accepted,memory_order_relaxed);
    r.clip_diffuse=atomic_load_explicit(&a.clip_diffuse,memory_order_relaxed);
    r.four_submitted=atomic_load_explicit(&a.four_submitted,memory_order_relaxed);
    OSUnlockMutex(&a.lock);return r;}
typedef struct {Frame frame;bool two,split,safe;HalGX2Offscreen second,sky_map[2];Cmd *retain,*sky_owner[2];bool sky_retain[2];uint64_t bind_ticks;HalDrawView extra;HalDrawOverlay overlay;void *context;unsigned errors,draws,yuv_draws,offscreen_passes,offscreen_samples,four,raw_draws,raw_vertices,raster_draws,raster_vertices,screen_vertices,sprite_vertices,rear_vertices,matrix_draws,matrix_vertices,lit_vertices,fog_vertices,projected_draws,reused,preserved,reseeds,feedback,cube_groups,cube_rebinds,cube_deferred,cube_hits;} Present;
enum { DRAW_TEXTURE_SLOTS=2048 };
/* Only the GX2 owner touches these entries. Snapshot identities expire
 * at frame retirement. Across frames compare every byte, including mips. */
typedef struct DrawTexture {
    struct DrawTexture *next,*older,*newer;
    Cmd key;
    const uint8_t *snapshot;
    uint64_t fingerprint;
    bool image_key;
    size_t bytes;
    uint64_t used;
    HalGX2Texture texture;
} DrawTexture;
static DrawTexture slots[DRAW_TEXTURE_SLOTS],*texture_bucket[256];
static DrawTexture *hot[4096],*lru,*mru,*vacant;
static unsigned allocated_slots,resident_bytes;
static void unlink_age(DrawTexture *s){
    if(s->older)s->older->newer=s->newer;else lru=s->newer;
    if(s->newer)s->newer->older=s->older;else mru=s->older;
}
static void touch_texture(DrawTexture *s){
    if(s==mru)return;
    if(s->older||s->newer||s==lru)unlink_age(s);
    s->older=mru;s->newer=NULL;
    if(mru)mru->newer=s;else lru=s;
    mru=s;
}
static uint64_t draw_id;

static void discard_texture(DrawTexture *s){
    if(!s->bytes)return;
    unsigned i=hot_index(s->key.texture_offset);
    if(hot[i]==s)hot[i]=NULL;
    unlink_age(s);
    evictions++;
    resident_bytes-=s->bytes;
    /* Unlink before releasing the retained copy, including on LRU reuse. */
    if(s->key.tex){
        DrawTexture **link=&texture_bucket[bucket(s->key.texture_offset)];
        while(*link&&*link!=s)link=&(*link)->next;
        if(*link)*link=s->next;
    }
    if(s->texture.valid)GX2RDestroySurfaceEx(&s->texture.texture.surface,GX2R_RESOURCE_BIND_NONE);
    if(s->key.pin){
        OSLockMutex(&a.lock);
        if(!--s->key.pin->owners){
            TextureSource **link=&source_index[i];
            while(*link&&*link!=s->key.pin)link=&(*link)->next;
            if(*link)*link=(*link)->next;
        }
        OSUnlockMutex(&a.lock);
        source_drop(s->key.pin);
    }else if(!s->image_key)free(s->key.tex);
    memset(s,0,sizeof *s);
    s->next=vacant;vacant=s;
}
static bool evict_oldest(void){
    if(!lru||lru->used==draw_id)return false;
    if(lru->snapshot&&!hal_gx2_sync())return false;
    discard_texture(lru);
    return true;
}
static void retire_textures(size_t limit){
    for(DrawTexture *s=mru;s&&s->snapshot;s=s->older)s->snapshot=NULL;
    while(resident_bytes>limit&&lru)discard_texture(lru);
}
/* Seed images are immutable snapshots, separate from writable color
 * attachments. Bound retained guest data to 8 MiB and compare every byte. */
enum { SEED_SLOTS=32 };
typedef struct {
    uint32_t addr,w,h,format;
    size_t bytes;
    uint8_t *source;
    HalGX2Texture texture;
} Seed;
static Seed seeds[SEED_SLOTS];
static size_t seed_bytes;
static unsigned next_seed;
static void drop_seed(Seed *s){
    if(!s->source)return;
    hal_gx2_texture_destroy(&s->texture);
    seed_bytes-=s->bytes;
    free(s->source);
    memset(s,0,sizeof *s);
}
/* One pressure retry, only on the GX2 owner. A failed allocation must
 * not invalidate another sampler in this draw, a partially updated cube
 * or the only copy of rendered color. Discard only reproducible caches
 * after a fence has retired the previous consumers. */
static bool trim_optional_storage(void){
    if(cache_limit>32u*1024*1024)cache_limit/=2;
    if(!hal_gx2_sync())return false;
    bool freed=false;
    for(unsigned i=0;i<DRAW_TEXTURE_SLOTS;i++){
        DrawTexture *s=&slots[i];
        if(s->texture.valid&&s->used!=draw_id){discard_texture(s);freed=true;}
    }
    for(unsigned i=0;i<SEED_SLOTS;i++)if(seeds[i].source){
        drop_seed(&seeds[i]);freed=true;
    }
    if(freed)hal_gx2_reset_texture_bindings();
    return freed;
}
static bool upload_levels(HalGX2Texture *tex,const HalTexMipLevel *levels,
                          unsigned count,bool filtered){
    if(hal_gx2_texture_create_mips(tex,levels,count,filtered))return true;
    return trim_optional_storage()&&hal_gx2_texture_create_mips(tex,levels,count,filtered);
}
/* Logical RAM spans, texture pitches and matrices always remain in guest
 * pixels. Only actual scene / scan color and matching depth get scaled. */
extern bool hal_xr_widescreen(void) __attribute__((weak));
static bool create_target(HalGX2Offscreen *target,const Cmd *c){
    GX2SurfaceFormat format=target_gx2_format(c->target_format);
    if(c->hd){
        if(hal_gx2_offscreen_create(target,1280,720,format))return true;
        if(xr_telemetry_note)xr_telemetry_note("telemetry=gx2_hd_fallback surface=%08x",c->surface);
    }
    if(hal_gx2_offscreen_create(target,c->target_w,c->target_h,format))return true;
    return trim_optional_storage()&&hal_gx2_offscreen_create(target,c->target_w,c->target_h,format);
}
/* GX2 owner only. A color attachment can outlive the Frame that produced
 * it (alternating scanouts, partial updates, feedback from the last flip).
 * Never sample a live RAM pointer here: rt_initial and tex are immutable
 * producer snapshots, so queued frames are replayed in FIFO order. */
/* Keep two partial six-face updates separate from the swap chain. */
enum { DISPLAY_COUNT=4, HISTORY_COUNT=DISPLAY_COUNT+12, HISTORY_MAX_BYTES=2*1024*1024 };
typedef struct {
    uint32_t addr,pitch,format;
    size_t bytes;
    uint8_t *marker;
    HalGX2Offscreen target;
    uint64_t stamp;
    const void *verified;
    unsigned logical_w,logical_h;
    bool hd;
} History;
static History history[HISTORY_COUNT];
static uint64_t stamp;
static void forget_color(History *s){
    if(!s->marker)return;
    hal_gx2_offscreen_destroy(&s->target);
    free(s->marker);
    memset(s,0,sizeof *s);
}
static bool full_attachment(const Cmd *c){
    return c->rt_owner==c&&c->rt_initial&&(c->target_format&0xff00)==0x100&&
        c->target_pitch==c->target_w*4&&c->target_h&&
        c->target_pitch<=HISTORY_MAX_BYTES/c->target_h&&
        ((c->target_w==640&&c->target_h==480)||
         (c->target_w==a.cfg.width&&c->target_h==a.cfg.height));
}
static bool retainable(const Cmd *c){
    if(!c->cube_target)return full_attachment(c);
    return c->rt_owner==c&&c->rt_initial&&morton_target(c)&&
           c->target_w==c->target_h&&c->target_w<=512&&c->target_pitch==c->target_w*4u;
}
static History *previous_color(uint32_t address){
    for(unsigned i=0;i<HISTORY_COUNT;i++)
        if(history[i].marker&&history[i].addr==address)return &history[i];
    return NULL;
}
/* A previously sampled face can be written one flip before its next
 * reader. Keep the render target live on an update-only flip too. */
static bool known_face(const Cmd *c){
    if(!c->rt_initial||!morton_target(c)||c->target_w!=c->target_h||
       c->target_w>512||c->target_pitch!=4u*c->target_w)return false;
    History *s=previous_color(c->surface);
    return s&&s->format==c->target_format&&s->pitch==c->target_pitch&&
           s->bytes==c->target_pitch*c->target_h;
}
static bool overlap(uint32_t x,size_t nx,uint32_t y,size_t ny){
    return x<(uint64_t)y+ny&&y<(uint64_t)x+nx;
}
/* Move, never copy ownership of MEM2 storage. A full clear overwrites
 * color even on a hit. A CPU write requires a fresh seed on partial draws. */
static bool take_color(const Cmd *c,HalGX2Offscreen *dst,Present *p){
    History *s=previous_color(c->surface);
    if(!s)return false;
    if(s->hd!=c->hd||s->pitch!=c->target_pitch||s->format!=c->target_format||
       s->bytes!=c->target_pitch*c->target_h){
        forget_color(s);
        return false;
    }
    bool keep=c->rt_seed&&hal_texture_rows_equal(s->marker,c->rt_initial,s->bytes,s->pitch);
    if(keep)p->preserved++;
    else if(c->rt_seed)p->reseeds++;
    p->reused++;
    *dst=s->target;
    free(s->marker);
    memset(s,0,sizeof *s);
    return keep;
}
static void retain_color(Cmd *c,HalGX2Offscreen *target){
    unsigned first=c->cube_target?DISPLAY_COUNT:0;
    unsigned limit=c->cube_target?DISPLAY_COUNT+a.limits.cube_slots:a.limits.display_slots;
    History *s=history+first;
    for(unsigned i=first+1;i<limit;i++)
        if(history[i].stamp<s->stamp)s=&history[i];
    forget_color(s);
    *s=(History){c->surface,c->target_pitch,c->target_format,
        c->target_pitch*c->target_h,c->rt_initial,*target,++stamp,NULL,c->target_w,c->target_h,c->hd};
    c->rt_initial=NULL;
    memset(target,0,sizeof *target);
}
static HalGX2Offscreen *prior_texture(const Cmd *x){
    bool face=x->cube_face&&x->texture_guest_format==6&&x->mip.morton;
    if(!face&&x->texture_guest_format!=0x12&&x->texture_guest_format!=0x1e)return NULL;
    History *s=previous_color(x->texture_offset);
    if(!s||((s->format&0xff00)==0x200)!=face||x->mip.image.length!=s->bytes||
       (face?x->mip.image.width*4u:x->mip.image.row_bytes)!=s->pitch||
       x->mip.image.width!=s->logical_w||
       x->mip.image.height!=s->logical_h)return NULL;
    if(s->verified==x->tex)return &s->target;
    OSTime start=OSGetSystemTime();
    bool equal=hal_texture_rows_equal(x->tex,s->marker,s->bytes,s->pitch);
    snapshot_ticks+=OSGetSystemTime()-start;
    if(!equal){
        forget_color(s);
        return NULL;
    }
    s->verified=x->tex;
    return &s->target;
}
static void release_textures(void){
    if(hal_gx2_owner()&&hal_gx2_sync()){
        release_runs(unfenced);unfenced=NULL;retire_textures(0);
        if(a.white.valid)hal_gx2_texture_destroy(&a.white);
        for(unsigned i=0;i<HISTORY_COUNT;i++)forget_color(&history[i]);
        for(unsigned i=0;i<SEED_SLOTS;i++)drop_seed(&seeds[i]);
    }
}
/* Compute two independent 32-bit lanes on Espresso. Include the edges of
 * level zero and the chain tail. Samples can reject a cache entry, but
 * only an immutable snapshot or byte equality can authorize reuse. */
static uint64_t texture_fingerprint(const Cmd *c,size_t bytes){
    const HalTexImage *i=&c->mip.image;
    uint32_t a=2166136261u^i->width^(i->height<<16);
    uint32_t b=(uint32_t)bytes^(c->texture_guest_format<<24)^c->mip_count;
    if(i->length<4)return 0;
    size_t step=((i->length-4)/7)&~(size_t)3;
    for(unsigned k=0;k<8;k++){
        uint32_t x,y;
        memcpy(&x,c->tex+k*step,4);
        memcpy(&y,c->tex+i->length-4-k*step,4);
        a=(a^x)*16777619u;b=(b^y)*2654435761u;
    }
    uint32_t tail;
    memcpy(&tail,c->tex+bytes-4,4);
    return ((uint64_t)a<<32)|(b^tail);
}
static bool same_layout(const Cmd *a,const Cmd *b){
    const HalTexImage *x=&a->mip.image,*y=&b->mip.image;
    return a->texture_offset==b->texture_offset&&x->format==y->format&&x->width==y->width&&x->height==y->height&&x->length==y->length&&x->row_bytes==y->row_bytes&&a->mip.morton==b->mip.morton;
}
/* wut exposes the constant-one selector as component index 5. */
static void opaque_view(HalGX2Texture *view){
    view->texture.compMap=GX2_COMP_MAP(0,1,2,5);
    GX2InitTextureRegs(&view->texture);
}
extern void xr_telemetry_note(const char *,...) __attribute__((weak));
/* Base level is linear here. Decode BC endpoints for diagnostics only. */
static void probe_texture(const Cmd *c,const GX2Texture *tex){
    const GX2Surface *s=&tex->surface;
    if(!a.cfg.probe_frames||a.probes>=10||!xr_telemetry_note)return;
    ProbeKey k={c->texture_offset,c->texture_guest_format,s->width,s->height};
    for(unsigned i=0;i<a.probes;i++)if(!memcmp(&k,&a.seen[i],sizeof k))return;
    a.seen[a.probes++]=k;
    uint64_t sum[3]={0};
    const uint8_t *base=s->image;
    bool bc1=s->format==GX2_SURFACE_FORMAT_UNORM_BC1;
    for(unsigned y=0;y<k.h;y++)for(unsigned x=0;x<k.w;x++){
        if(s->format==GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8){
            const uint8_t *p=base+4*(y*s->pitch+x);
            bool bgr=tex->compMap==GX2_COMP_MAP(2,1,0,3)||tex->compMap==GX2_COMP_MAP(2,1,0,5);
            for(unsigned j=0;j<3;j++)sum[j]+=p[bgr?2-j:j];
        }else{
            const uint8_t *p=base+((y/4)*s->pitch+x/4)*(bc1?8:16)+(bc1?0:8);
            unsigned u=p[0]+256u*p[1],v=p[2]+256u*p[3],i=(p[4+y%4]>>(2*(x%4)))&3;
            for(unsigned j=0;j<3;j++){
                unsigned sh=j==0?11:j==1?5:0,m=j==1?63:31;
                unsigned l=((u>>sh)&m)*255/m,r=((v>>sh)&m)*255/m;
                sum[j]+=i==0?l:i==1?r:bc1&&u<=v?(i==2?(l+r)/2:0):i==2?(2*l+r)/3:(l+2*r)/3;
            }
        }
    }
    unsigned n=k.w*k.h;
    xr_telemetry_note("telemetry=texture_rgb offset=%08x format=%02x width=%u height=%u r=%u g=%u b=%u",
        k.offset,k.format,k.w,k.h,(unsigned)(sum[0]/n),(unsigned)(sum[1]/n),(unsigned)(sum[2]/n));
}
static bool texture_key(const DrawTexture *s,const Cmd *c,size_t bytes){
    const Cmd *old=&s->key;
    if(!old->tex||old->texture_guest_format!=c->texture_guest_format||old->force_alpha!=c->force_alpha||!same_layout(old,c)||old->mip_count!=c->mip_count)return false;
    if(c->mip_count>1&&(old->texture_bytes!=bytes||old->mip_control!=c->mip_control))return false;
    if(old->border!=c->border||old->mip_filter!=c->mip_filter||old->filtered!=c->filtered||old->clamp_u!=c->clamp_u||old->clamp_v!=c->clamp_v)return false;
    return true;
}
static HalGX2Texture *draw_texture(const Cmd *c,unsigned *hits,unsigned *uploads,unsigned *refreshes){
    const size_t bytes=c->mip_count>1?c->texture_bytes:c->mip.image.length;
    uint64_t hash=0;bool hashed=false,changed=false;
    unsigned h=bucket(c->texture_offset);
    unsigned direct=hot_index(c->texture_offset);
    DrawTexture *fast=hot[direct],*obsolete=NULL;
    /* Snapshot storage is immutable until frame retirement. Compare
     * identity only inside that generation, never across allocator reuse. */
    if(fast&&(fast->snapshot==c->tex||fast->key.tex==c->tex)&&texture_key(fast,c,bytes)){
        /* A pinned immutable source can also match across frame fences.
         * Mark the slot in flight even on a pointer-only hit. */
        touch_texture(fast);fast->snapshot=c->tex;fast->used=draw_id;
        (*hits)++;return &fast->texture;
    }
    for(DrawTexture *s=texture_bucket[h];s;s=s->next){
        if(!texture_key(s,c,bytes))continue;
        const Cmd *old=&s->key;
        if(s->snapshot!=c->tex&&old->tex!=c->tex){
            OSTime check=OSGetSystemTime();
            if(!hashed){hash=texture_fingerprint(c,bytes);hashed=true;}
            bool equal=s->fingerprint==hash&&hal_texture_rows_equal(old->tex,c->tex,bytes,c->mip.image.row_bytes);
            snapshot_ticks+=OSGetSystemTime()-check;
            if(!equal){
                /* Do not retain a movie's entire history at one offset.
                 * A NULL snapshot means all GPU readers already retired. */
                if(s->image_key&&!s->snapshot)obsolete=s;
                changed=true;continue;
            }
        }
        hot[direct]=s;touch_texture(s);s->snapshot=c->tex;s->used=draw_id;(*hits)++;return &s->texture;
    }
    OSTime miss=OSGetSystemTime();
    /* A matching descriptor and a completed retirement fence allow
     * alternating movie buffers to keep their GPU allocation. */
    if(obsolete&&!obsolete->key.pin&&obsolete->used!=draw_id&&
       hal_gx2_refresh_linear(&obsolete->texture,c->tex,bytes)){
        obsolete->snapshot=c->tex;
        obsolete->fingerprint=hash;
        obsolete->used=draw_id;
        hot[direct]=obsolete;
        touch_texture(obsolete);
        uint64_t elapsed=OSGetSystemTime()-miss;
        upload_ticks+=elapsed;
        if(xr_profile_video_upload)xr_profile_video_upload(c->texture_offset,elapsed);
        (*uploads)++;(*refreshes)++;
        return &obsolete->texture;
    }
    if(obsolete)discard_texture(obsolete);
    /* A later sampler must never evict a slot already bound by this draw. */
    if(!vacant&&allocated_slots==DRAW_TEXTURE_SLOTS&&!evict_oldest())return NULL;
    /* Reserve only after successful upload. A pressure retry can free
     * other slots during upload. */
    DrawTexture temporary={0},*s=&temporary;
    const HalTexImage *image=&c->mip.image;
    bool bgra=!c->mip.morton&&c->mip_count<=1&&image->format==HAL_TEX_BGRA8;
    if(c->mip_count>1){
        HalTexMipLevel levels[13];size_t offset=0;
        for(unsigned i=0;i<c->mip_count;i++){
            unsigned w=nv2a_tex_level_dim(c->mip.image.width,i),h=nv2a_tex_level_dim(c->mip.image.height,i);
            HalTexLayout l;if(!hal_tex_layout(c->mip.image.format,w,h,&l))return NULL;
            size_t bytes=l.row_bytes*l.rows;
            if(offset>c->texture_bytes||bytes>c->texture_bytes-offset)return NULL;
            levels[i]=(HalTexMipLevel){{c->mip.image.format,w,h,c->tex+offset,bytes,c->mip.morton?0:l.row_bytes},c->mip.morton};
            offset+=bytes;
        }
        if(offset!=c->texture_bytes||!upload_levels(&s->texture,levels,c->mip_count,c->filtered))return NULL;
        uint32_t f=c->mip_filter;int mode=nv2a_tex_filter_mip(f);
        GX2InitSamplerZMFilter(&s->texture.sampler,GX2_TEX_Z_FILTER_MODE_NONE,(GX2TexMipFilterMode)mode);
        float hi=fminf((float)(c->mip_count-1),(float)((c->mip_control>>6)&0xfff)/256.f);
        float lo=fminf(hi,(float)((c->mip_control>>18)&0xfff)/256.f);
        GX2InitSamplerLOD(&s->texture.sampler,lo,hi,nv2a_tex_lod_bias(f));
    }else{
        HalTexMipLevel level=c->mip;
        /* The hardware component map can read guest BGRA directly.
         * No CPU channel swap on a pitched movie or linear UI image. */
        if(bgra)level.image.format=HAL_TEX_RGBA8;
        if(!upload_levels(&s->texture,&level,1,c->filtered))return NULL;
    }
    if(bgra){
        s->texture.texture.compMap=c->force_alpha?GX2_COMP_MAP(2,1,0,5):GX2_COMP_MAP(2,1,0,3);
        GX2InitTextureRegs(&s->texture.texture);
    }else if(c->texture_guest_format==7||c->force_alpha)opaque_view(&s->texture);
    probe_texture(c,&s->texture.texture);
    hal_kelvin_xy_filter(&s->texture.sampler,c->mip_filter);
    GX2InitSamplerBorderType(&s->texture.sampler,c->border);
    GX2InitSamplerClamping(&s->texture.sampler,c->clamp_u,c->clamp_v,GX2_TEX_CLAMP_MODE_CLAMP);
    if(!hashed)hash=texture_fingerprint(c,bytes);
    s->key=(Cmd){.force_alpha=c->force_alpha,.texture_offset=c->texture_offset,.texture_guest_format=c->texture_guest_format,
        .mip=c->mip,.mip_count=c->mip_count,.mip_control=c->mip_control,.texture_bytes=c->texture_bytes,
        .mip_filter=c->mip_filter,.filtered=c->filtered,.border=c->border,.clamp_u=c->clamp_u,.clamp_v=c->clamp_v};
    /* A tightly packed CPU-written texture is itself an immutable copy
     * of its source. GPU render targets never enter this cache. */
    GX2Surface *surface=&s->texture.texture.surface;
    s->image_key=(bgra||c->yuv)&&surface->pitch==image->width&&
        image->row_bytes==4u*image->width&&bytes==image->row_bytes*image->height&&
        bytes<=surface->imageSize;
    uint64_t cost=(uint64_t)surface->imageSize+surface->mipmapSize+(s->image_key?0:bytes);
    size_t packed=c->packed_source?c->packed_bytes:0;
    bool share=image->format>=HAL_TEX_BC1||packed||c->texture_guest_format==6||c->texture_guest_format==7;
    if(share)cost+=sizeof(TextureSource)+packed;
    if(cost>cache_limit)goto reject;
    while(!hal_texture_fits(resident_bytes,(unsigned)cost,cache_limit))
        if(!evict_oldest())goto reject;
    TextureSource *retained=NULL;
    if(share&&c->pin&&c->pin->length==bytes){
        retained=c->pin;
        atomic_fetch_add_explicit(&retained->refs,1,memory_order_relaxed);
    }else if(share&&!packed&&image->format>=HAL_TEX_BC1){
        /* Different filters can first bind one chain before the first
         * frame has retired. Intern the raw BC bytes on the cold path so
         * subsequent frames do not compare the whole chain per sampler.
         * Never trust an offset or a fingerprint as proof of equality. */
        retained=pin_source(c->texture_offset,bytes,0);
        if(retained&&!hal_texture_equal(retained->data,c->tex,bytes)){
            source_drop(retained);
            retained=NULL;
        }
    }
    if(retained){
        s->key.pin=retained;s->key.tex=retained->data;
        index_source(direct,retained);
    }else if(share){
        TextureSource *source=malloc(sizeof *source+bytes+packed);
        if(!source)goto reject;
        atomic_init(&source->refs,1);source->owners=0;source->age=(HalSourceAge){0};
        source->prepared=s->texture.prepared_levels==(c->mip_count?c->mip_count:1);
        source->offset=c->texture_offset;source->length=bytes;
        source->source_tag=packed?(c->p8_length?c->p8_length:256u+c->texture_guest_format):0;
        memcpy(source->data,c->tex,bytes);
        if(packed)memcpy(source->data+bytes,c->packed_source,packed);
        s->key.pin=source;s->key.tex=source->data;
        index_source(direct,source);
    }else{
        s->key.tex=s->image_key?surface->image:malloc(bytes);
        if(!s->key.tex)goto reject;
        if(!s->image_key)memcpy(s->key.tex,c->tex,bytes);
    }
    if(vacant){s=vacant;vacant=s->next;}
    else s=&slots[allocated_slots++];
    *s=temporary;
    s->key.mip.image.data=s->key.tex;
    s->bytes=(unsigned)cost;resident_bytes+=s->bytes;
    s->next=texture_bucket[h];texture_bucket[h]=s;
    hot[direct]=s;touch_texture(s);
    uint64_t elapsed=OSGetSystemTime()-miss;
    upload_ticks+=elapsed;
    if(xr_profile_video_upload)xr_profile_video_upload(c->texture_offset,elapsed);
    s->used=draw_id;s->snapshot=c->tex;s->fingerprint=hash;(*uploads)++;if(changed)(*refreshes)++;return &s->texture;
reject:
    hal_gx2_texture_destroy(&temporary.texture);
    return NULL;
}
/* Six immutable, independently aligned UV variants. No per-flip GX2R
 * creation/destruction or little-endian packing on the presentation path. */
static bool ui_strip(const HalNvDrawState *state,const float m[16],bool safe,unsigned player){
    static struct {HalNvVertex quad[4];} __attribute__((aligned(256))) strips[6];
    static unsigned ready;
    if(player>2)return false;
    unsigned id=player*2+(unsigned)safe;
    HalNvVertex *q=strips[id].quad;
    if(!(ready&(1u<<id))){
        for(unsigned i=0;i<4;i++){
            float x=i&1,y=i>>1;
            q[i]=(HalNvVertex){.pos={2*x-1,1-2*y,0,1},.uv={x,hal_view_v(y,safe,player)},.color={1,1,1,1}};
        }
        DCFlushRange(q,4*sizeof *q);
        GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,q,4*sizeof *q);
        ready|=1u<<id;
    }
    HalNvMesh mesh={.vertex_count=4};
    mesh.vertices.buffer=q;mesh.vertices.elemCount=4;mesh.vertices.elemSize=sizeof *q;
    return hal_nv2a_draw(&mesh,a.cfg.shader,state,m);
}
static bool draw_region(const HalGX2Texture *tex,unsigned w,unsigned h,const float m[16],bool display,bool indexed,bool coverage,bool safe,unsigned player){
    if(display&&!coverage){
        HalNvDrawState state={.texture=tex,.primitive=HAL_NV_TRIANGLE_STRIP,.fit_display=true,
            .guest_clip=true,.clip_w=w,.clip_h=h,.source_w=w,.source_h=h};
        return ui_strip(&state,m,safe,player);
    }
    HalNvMesh mesh={0};uint8_t vertices[160];const uint8_t indices[]={0,0,1,0,2,0,0,0,2,0,3,0};
    for(unsigned i=0;i<4;i++){
        float x=i==1||i==2?1.f:0.f,y=i>=2?1.f:0.f;
        float v[10]={2*x-1,1-2*y,0,1,x,hal_view_v(y,safe,player),1,1,1,1};for(unsigned j=0;j<10;j++)putf(vertices+40*i+4*j,v[j]);
    }
    bool ok;
    if(indexed)ok=hal_nv2a_mesh_upload(&mesh,vertices,sizeof vertices,4,indices,sizeof indices,6,2);
    else{
        uint8_t expanded[6*40];
        for(unsigned i=0;i<6;i++)memcpy(expanded+i*40,vertices+indices[2*i]*40,40);
        ok=hal_nv2a_mesh_upload(&mesh,expanded,sizeof expanded,6,NULL,0,0,0);
    }
    HalNvDrawState state={.probe_coverage=coverage,.texture=tex,.primitive=HAL_NV_TRIANGLES,.fit_display=display,.guest_clip=true,.clip_w=w,.clip_h=h,.source_w=w,.source_h=h};
    if(ok)ok=hal_nv2a_draw(&mesh,a.cfg.shader,&state,m);
    hal_nv2a_mesh_destroy(&mesh);return ok;
}
static bool draw_quad(const HalGX2Texture *tex,unsigned w,unsigned h,const float m[16],bool display,bool indexed,bool coverage,bool safe){
    return draw_region(tex,w,h,m,display,indexed,coverage,safe,0);
}
static bool blit_color(const HalGX2Texture *tex,unsigned w,unsigned h,const float m[16],bool display){
    return draw_quad(tex,w,h,m,display,true,false,false);
}
/* Upload guest-order color through the ordinary texture shader; no host
 * endian assumptions about tiled RGB565 images are needed. */
static bool seed_color(const Cmd *c,const float m[16]){
    unsigned w=c->target_w,h=c->target_h,bpp=target_bpp(c->target_format);
    if(!w||!h||!bpp||!c->rt_initial)return false;
    size_t bytes=(size_t)c->target_pitch*h;
    Seed *slot=NULL;
    if(bytes && bytes<=a.limits.seed_bytes && c->target_pitch==w*bpp){
        for(unsigned i=0;i<SEED_SLOTS;i++){
            Seed *entry=&seeds[i];
            if(entry->source && entry->addr==c->surface && entry->format==c->target_format &&
               entry->w==w && entry->h==h && entry->bytes==bytes){
                if(hal_texture_rows_equal(entry->source,c->rt_initial,bytes,c->target_pitch)){
                    OSLockMutex(&a.lock);a.stats.seed_hits++;OSUnlockMutex(&a.lock);
                    return blit_color(&entry->texture,w,h,m,false);
                }
                slot=entry;
                break;
            }
        }
        OSLockMutex(&a.lock);a.stats.seed_misses++;OSUnlockMutex(&a.lock);
        if(!slot)slot=&seeds[next_seed++%SEED_SLOTS];
        /* blit_color retires its mesh before returning. */
        drop_seed(slot);
        /* The source snapshots are optional. Evict by retained bytes
         * while keeping the full-sized render targets intact. */
        while(seed_bytes+bytes>a.limits.seed_bytes)
            drop_seed(&seeds[next_seed++%SEED_SLOTS]);
    }
    size_t n=(size_t)w*h*4;
    uint8_t *rgba=malloc(n);
    if(!rgba&&trim_optional_storage())rgba=malloc(n);
    hal_gx2_alloc_note("offscreen_seed",rgba,n);
    if(!rgba)return false;
    if(morton_target(c)&&bpp==4){
        HalTexImage source={HAL_TEX_BGRA8,w,h,c->rt_initial,n,0};
        if(!hal_tex_copy_morton(&source,rgba,n,w*4)){free(rgba);return false;}
    }else for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
        size_t offset=(size_t)y*c->target_pitch+x*bpp;
        if(morton_target(c)){
            size_t texel;
            if(!hal_tex_morton_offset(w,h,x,y,&texel)||texel>=(size_t)w*h){free(rgba);return false;}
            offset=texel*bpp;
        }
        const uint8_t *src=c->rt_initial+offset;
        uint8_t *dst=rgba+((size_t)y*w+x)*4;
        if(bpp==2){if(!hal_kelvin_unpack(0x11,src,dst)){free(rgba);return false;}}
        else{dst[0]=src[2];dst[1]=src[1];dst[2]=src[0];dst[3]=src[3];}
    }
    HalGX2Texture tex={0};HalTexImage image={HAL_TEX_RGBA8,w,h,rgba,n,w*4};
    HalTexMipLevel level={image,false};
    bool ok=upload_levels(&tex,&level,1,false);free(rgba);
    if(ok&&slot){
        uint8_t *source=malloc(bytes);
        if(source){
            memcpy(source,c->rt_initial,bytes);
            *slot=(Seed){c->surface,w,h,c->target_format,bytes,source,tex};
            seed_bytes+=bytes;
            return blit_color(&slot->texture,w,h,m,false);
        }
    }
    if(ok)ok=blit_color(&tex,w,h,m,false);
    hal_gx2_texture_destroy(&tex);return ok;
}
enum { RT_SLOTS=16 };
typedef struct {Cmd *owner;HalGX2Offscreen target;bool preserve;} RenderSlot;
/* Borrow the color allocation unless this draw also writes it. In that
 * case all reads share a single immutable pre-draw copy. */
static bool sample_color(HalGX2Offscreen *target,const Cmd *src,HalGX2Texture *tex){
    if(!hal_gx2_offscreen_texture(target,tex,src->filtered))return false;
    if(src->force_alpha){
        opaque_view(tex);
        if(tex->texture.compMap!=GX2_COMP_MAP(0,1,2,5))return false;
        OSLockMutex(&a.lock);a.stats.opaque_rt_binds++;OSUnlockMutex(&a.lock);
    }
    hal_kelvin_xy_filter(&tex->sampler,src->mip_filter);
    GX2InitSamplerBorderType(&tex->sampler,src->border);
    GX2InitSamplerClamping(&tex->sampler,src->clamp_u,src->clamp_v,GX2_TEX_CLAMP_MODE_CLAMP);
    return true;
}
static bool bind_source(RenderSlot *pool,HalGX2Offscreen *active,HalGX2Offscreen *copy,
                        const Cmd *src,HalGX2Texture *tex){
    for(unsigned i=0;i<RT_SLOTS;i++){
        if(pool[i].owner!=src->rt_source)continue;
        HalGX2Offscreen *target=&pool[i].target;
        if(target==active){
            if(!copy->valid&&!hal_gx2_active_snapshot(copy)&&
               (copy->valid||!trim_optional_storage()||!hal_gx2_active_snapshot(copy)))return false;
            target=copy;
        }
        return sample_color(target,src,tex);
    }
    return false;
}
/* Only an oversized frame or arena allocation failure needs the
 * portable mesh uploader. Conversion happens once in the owned copy. */
static void unpack_for_upload(Cmd *c){
    unsigned n=c->vc*(c->four?20:10);
    for(unsigned i=0;i<n;i++){
        uint32_t u;memcpy(&u,c->vertices+4*i,4);
        u=__builtin_bswap32(u);memcpy(c->vertices+4*i,&u,4);
    }
    for(unsigned i=0;i<c->ic;i++){
        uint16_t u;memcpy(&u,c->indices+2*i,2);
        u=__builtin_bswap16(u);memcpy(c->indices+2*i,&u,2);
    }
    c->native=false;
}
/* Retain the upload allocations until one completion fence covers the
 * whole batch. Limit both command count and transient MEM2 usage. */
/* Retain fallback meshes together until a fence. Reuse the same byte
 * ceiling under memory pressure, even for a large number of tiny quads. */
enum { RETIRE_BATCH=32 };
typedef struct {HalNvMesh mesh[RETIRE_BATCH];unsigned count;size_t bytes;} MeshBatch;
static bool retire_meshes(MeshBatch *batch){
    if(!batch->count)return true;
    if(!hal_gx2_sync_at("mesh_retire"))return false;
    for(unsigned i=0;i<batch->count;i++){
        HalNvMesh *m=&batch->mesh[i];
        if(m->vertices.buffer)GX2RDestroyBufferEx(&m->vertices,GX2R_RESOURCE_BIND_NONE);
        if(m->indices.buffer)GX2RDestroyBufferEx(&m->indices,GX2R_RESOURCE_BIND_NONE);
    }
    batch->count=0;batch->bytes=0;
    return true;
}
/* Lower the two-input NV097 resolve to the clip-space texture shader.
 * RGB = saturate(2*T0 + 2*C0.a*T1), A = T0.a. Both inputs are UNORM.
 * An additive RGB pass cannot reduce a saturated channel. The intermediate
 * UNORM store may introduce one LSB of rounding. */
static bool resolve_scene(const Cmd *c,const float m[16]){
    HalNvDrawState state=c->state;
    state.combiner_factors=NULL;state.extra_count=0;
    state.guest_blend=true;state.blend=false;
    uint8_t vertices[4*40];
    for(unsigned pass=0;pass<2;pass++){
        float gain=pass?2.f*c->factors[0][3]:2.f;
        if(gain==0.f)continue;
        if(pass){
            state.texture=c->state.extra_texture[0];
            state.blend=true;state.color_keep|=0xff000000u;
            if(!hal_nv2a_blend_decode(1,1,0x8006,0,&state.blend_state))return false;
        }
        for(unsigned i=0;i<4;i++){
            const uint8_t *src=c->vertices+80*i;
            uint8_t *dst=vertices+40*i;
            memcpy(dst,src,16);
            memcpy(dst+16,src+(pass?40:16),8);
            for(unsigned j=0;j<3;j++)putf(dst+24+4*j,gain);
            putf(dst+36,1.f);
        }
        HalNvMesh mesh={0};
        if(!hal_nv2a_mesh_upload(&mesh,vertices,sizeof vertices,4,c->indices,12,6,2))return false;
        bool ok=hal_nv2a_draw(&mesh,a.cfg.shader,&state,m);
        hal_nv2a_mesh_destroy(&mesh);
        if(!ok)return false;
    }
    return true;
}
/* Keep only borrowed render-target views. Their owners survive until
 * frame retirement. RAM snapshots, previous-frame history and temporary
 * feedback copies have different lifetimes and are resolved normally. */
static bool same_cube_views(const Cmd *cached,const Cmd *draw){
    if(!cached)return false;
    for(unsigned i=0;i<HAL_GX2_FACE_COUNT;i++){
        const Cmd *a=cached->extra[i],*b=draw->extra[i];
        if(!b||!b->rt_source||a->rt_source!=b->rt_source||
           b->rt_source==draw->rt_owner||a->force_alpha!=b->force_alpha)return false;
    }
    return true;
}
/* Clear-only frames need no sampler. The first draw without a texture
 * creates one immutable white pixel for the lifetime of this adapter.
 * Do not fence and destroy it between TV/DRC views or successive flips. */
static HalGX2Texture *white_texture(void){
    if(!a.white.valid){
        static const uint8_t white[4]={255,255,255,255};
        const HalTexImage image={HAL_TEX_RGBA8,1,1,white,4,0};
        if(!hal_gx2_texture_create(&a.white,&image,false))return NULL;
    }
    return &a.white;
}
/* A black readback alone cannot distinguish a failed copy from an empty
 * frame. Check both clear colors, then vary only the index source. */
static bool probe_solid(const HalGX2Probe *p,uint32_t rgb){
    if(!p->samples||p->changed!=p->samples||p->nonuniform)return false;
    uint32_t hash=2166136261u;
    for(unsigned i=0;i<p->samples;i++)hash=(hash^rgb)*16777619u;
    return p->hash==hash;
}
/* Keep WHB metadata alive and submit only padded, cache-published code.
 * There is one owner thread and this probe runs once per registration. */
static bool native_scene_init(void){
    static uint8_t code[3][256] __attribute__((aligned(GX2_SHADER_PROGRAM_ALIGNMENT)));
    WHBGfxShaderGroup *src=&a.native_owner,*dst=&a.native_scene;
    if(!hal_xr_whb_scene(src))return false;
    a.native_loaded=true;
    if(src->vertexShader->size!=192||src->pixelShader->size!=80||src->fetchShader.size!=64)return false;
    memset(code,0,sizeof code);
    memcpy(code[0],src->vertexShader->program,192);
    memcpy(code[1],src->pixelShader->program,80);
    memcpy(code[2],src->fetchShader.program,64);
    DCFlushRange(code,sizeof code);
    GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,code,sizeof code);
    *dst=*src;a.native_vs=*src->vertexShader;a.native_ps=*src->pixelShader;
    dst->vertexShader=&a.native_vs;dst->pixelShader=&a.native_ps;
    a.native_vs.program=code[0];a.native_ps.program=code[1];
    memset(&a.native_vs.gx2rBuffer,0,sizeof a.native_vs.gx2rBuffer);
    memset(&a.native_ps.gx2rBuffer,0,sizeof a.native_ps.gx2rBuffer);
    dst->fetchShader.program=dst->fetchShaderProgram=code[2];
    return true;
}
static void probe_quad(void){
    /* Compare native PPC order first, preserving the independent hardware
     * check for BC expansion. Restore the scene ABI if the control fails. */
    hal_gx2_matrix_swap_shader(NULL);
    HalGX2Offscreen target={0};
    HalGX2Probe clear={0},bright={0},quad={0},plain={0},alt[2]={{0}};
    bool tried=false,selected=false;
    HalGX2Probe center={0},native[2]={{0}};
    bool center_valid=false,native_ready=false,native_ok[2]={false,false},use_native=false;
    HalGX2Probe direct[2]={{0}};
    bool direct_ok[2]={false,false},enabled=false,attempted=false;
    HalGX2Probe checks[2]={{0}};
    bool complete[2]={false,false};
    bool cleared=false,drawn=false,readable=false,plain_ok=false,bright_ok=false;
    if(hal_gx2_offscreen_create(&target,64,64,GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8)&&
       hal_gx2_offscreen_bind(&target)){
        const float black[]={0,0,0,1},light[]={1,1,1,1};
        float identity[16];hal_mvp_identity(identity);
        hal_gx2_clear_active(true,true,light,1.f);
        bright_ok=hal_gx2_probe(&bright)&&probe_solid(&bright,0xffffffu);
        if(hal_gx2_healthy()){
            hal_gx2_clear_active(true,true,black,1.f);
            cleared=hal_gx2_probe(&clear);
        }
        if(hal_gx2_healthy()){
            HalGX2Texture *white=white_texture();
            drawn=white&&blit_color(white,64,64,identity,false);
            if(drawn)readable=hal_gx2_probe(&quad);
            if(white&&hal_gx2_healthy()){
                hal_gx2_clear_active(true,true,black,1.f);
                plain_ok=draw_quad(white,64,64,identity,false,false,false,false)&&hal_gx2_probe(&plain);
                /* Try changing only MatrixBlock byte order when both paths
                 * produced verified black. Never calibrate on stale copies. */
                if(bright_ok&&cleared&&readable&&plain_ok&&hal_gx2_healthy()&&
                   bright.samples==clear.samples&&quad.samples==clear.samples&&
                   plain.samples==clear.samples&&probe_solid(&clear,0)&&
                   probe_solid(&quad,0)&&probe_solid(&plain,0)&&
                   a.cfg.shader->vertexShader->mode==GX2_SHADER_MODE_UNIFORM_BLOCK){
                    tried=true;
                    hal_gx2_matrix_swap_shader(a.cfg.shader->vertexShader);
                    for(unsigned i=0;i<2;i++){
                        HalGX2Probe reset={0};
                        hal_gx2_clear_active(true,true,black,1.f);
                        if(!hal_gx2_probe(&reset)||reset.samples!=clear.samples||!probe_solid(&reset,0)||
                           !draw_quad(white,64,64,identity,false,i==0,false,false)||!hal_gx2_probe(&alt[i])||
                           alt[i].samples!=clear.samples||!probe_solid(&alt[i],0xffffffu))break;
                        selected=i==1;
                    }
                    if(!selected)hal_gx2_matrix_swap_shader(NULL);
                    /* The verified swapped-MatrixBlock console retired RGBA
                     * draws but stalled on the first linear BC3 fetch. */
                    hal_gx2_expand_bc_uploads(selected);
                }
                /* Separate raster coverage from sampled RGB and vertex color.
                 * The selector view borrows the white pixel without editing it. */
                HalGX2Texture ones=*white;
                ones.texture.compMap=GX2_COMP_MAP(5,5,5,5);
                GX2InitTextureRegs(&ones.texture);
                for(unsigned i=0;i<2&&hal_gx2_healthy();i++){
                    HalGX2Probe reset={0};
                    hal_gx2_clear_active(true,true,black,1.f);
                    if(!hal_gx2_probe(&reset))break;
                    complete[i]=draw_quad(i?&ones:white,64,64,identity,false,false,i==0,false)&&
                        hal_gx2_probe(&checks[i])&&bright_ok&&reset.samples==bright.samples&&
                        probe_solid(&reset,0)&&checks[i].samples==reset.samples&&
                        checks[i].changed==reset.samples;
                }
                const GX2VertexShader *vs=a.cfg.shader->vertexShader;
                const GX2VertexShader *variant=hal_xr_identity_variant(vs);
                if(variant&&!selected&&hal_gx2_healthy()){
                    attempted=true;
                    hal_nv2a_identity_override(vs,variant);
                    for(unsigned i=0;i<2&&hal_gx2_healthy();i++){
                        HalGX2Probe reset={0};
                        hal_gx2_clear_active(true,true,black,1.f);
                        if(!hal_gx2_probe(&reset))break;
                        direct_ok[i]=draw_quad(white,64,64,identity,false,i==0,false,false)&&
                            hal_gx2_probe(&direct[i])&&bright_ok&&reset.samples==bright.samples&&
                            probe_solid(&reset,0)&&direct[i].samples==reset.samples&&
                            probe_solid(&direct[i],0xffffffu);
                    }
                    /* tried implies two independent, verified black baseline draws. */
                    enabled=tried&&direct_ok[0]&&direct_ok[1];
                    if(!enabled)hal_nv2a_identity_override(NULL,NULL);
                }
                if(variant&&!enabled&&!selected&&hal_gx2_healthy()){
                    const GX2VertexShader *point=hal_xr_center_variant(vs);
                    HalGX2Probe reset={0};
                    hal_gx2_clear_active(true,true,black,1.f);
                    if(point&&hal_gx2_probe(&reset)){
                        HalNvMesh mesh={0};
                        uint8_t v[40]={0};
                        putf(v+12,1.f);
                        for(unsigned j=6;j<10;j++)putf(v+4*j,1.f);
                        HalNvDrawState state={.texture=white,.primitive=HAL_NV_POINTS,
                            .point_size=32.f,.probe_coverage=true,.guest_clip=true,
                            .clip_w=64,.clip_h=64,.source_w=64,.source_h=64};
                        hal_nv2a_identity_override(vs,point);
                        center_valid=hal_nv2a_mesh_upload(&mesh,v,sizeof v,1,NULL,0,0,0)&&
                            hal_nv2a_draw(&mesh,a.cfg.shader,&state,identity)&&hal_gx2_probe(&center)&&
                            bright_ok&&reset.samples==bright.samples&&probe_solid(&reset,0)&&
                            center.samples==reset.samples&&center.changed==reset.samples;
                        hal_nv2a_identity_override(NULL,NULL);
                        hal_nv2a_mesh_destroy(&mesh);
                    }
                    native_ready=hal_gx2_healthy()&&native_scene_init();
                    if(native_ready){
                        const WHBGfxShaderGroup *saved=a.cfg.shader;
                        a.cfg.shader=&a.native_scene;
                        for(unsigned i=0;i<2&&hal_gx2_healthy();i++){
                            hal_gx2_clear_active(true,true,black,1.f);
                            if(!hal_gx2_probe(&reset))break;
                            native_ok[i]=draw_quad(white,64,64,identity,false,i==0,false,false)&&
                                hal_gx2_probe(&native[i])&&bright_ok&&reset.samples==bright.samples&&
                                probe_solid(&reset,0)&&native[i].samples==reset.samples&&
                                probe_solid(&native[i],0xffffffu);
                        }
                        use_native=tried&&native_ok[0]&&native_ok[1];
                        if(!use_native)a.cfg.shader=saved;
                    }
                }
            }
        }
        hal_gx2_offscreen_restore();
    }
    hal_gx2_offscreen_destroy(&target);
    bool black_ok=cleared&&probe_solid(&clear,0);
    bool control=bright_ok&&black_ok&&bright.samples==clear.samples;
    bool valid=control&&drawn&&readable&&quad.samples==clear.samples&&quad.changed==quad.samples;
    bool linear=control&&plain_ok&&plain.samples==clear.samples&&plain.changed==plain.samples;
    bool verified_native=valid&&linear&&probe_solid(&quad,0xffffffu)&&probe_solid(&plain,0xffffffu);
    bool fallback=!selected&&!verified_native&&!enabled&&!use_native&&
                  hal_xr_scene_matrix(a.cfg.shader->vertexShader);
    if(fallback)hal_gx2_matrix_swap_shader(a.cfg.shader->vertexShader);
    if(xr_telemetry_note){
        xr_telemetry_note("telemetry=gx2_upload_policy bc_to_rgba=%u",(unsigned)selected);
        xr_telemetry_note("telemetry=gx2_native_probe center_valid=%u center_lit=%u loaded=%u indexed_lit=%u linear_lit=%u enabled=%u",
            (unsigned)center_valid,center.nonblack,(unsigned)native_ready,native[0].nonblack,native[1].nonblack,(unsigned)use_native);
        xr_telemetry_note("telemetry=gx2_quad_position tried=%u indexed_lit=%u linear_lit=%u indexed_white=%u linear_white=%u enabled=%u",
            (unsigned)attempted,direct[0].nonblack,direct[1].nonblack,(unsigned)direct_ok[0],
            (unsigned)direct_ok[1],(unsigned)enabled);
        xr_telemetry_note("telemetry=gx2_quad_coverage valid=%u lit=%u white=%u ones_valid=%u ones_lit=%u ones_white=%u",
            (unsigned)complete[0],checks[0].nonblack,(unsigned)(complete[0]&&probe_solid(&checks[0],0xffffffu)),
            (unsigned)complete[1],checks[1].nonblack,(unsigned)(complete[1]&&probe_solid(&checks[1],0xffffffu)));
        xr_telemetry_note("telemetry=gx2_quad_variant linear_lit=%u tried=%u indexed_lit=%u linear_alt_lit=%u matrix_swap=%u scene_default=%u",
            plain.nonblack,(unsigned)tried,alt[0].nonblack,alt[1].nonblack,(unsigned)(selected||fallback),(unsigned)fallback);
        xr_telemetry_note("telemetry=gx2_quad_control clear_white=%u clear_black=%u linear_valid=%u linear_white=%u",
            (unsigned)bright_ok,(unsigned)black_ok,(unsigned)linear,(unsigned)(linear&&probe_solid(&plain,0xffffffu)));
        xr_telemetry_note(
            "telemetry=gx2_quad_probe clear_read=%u clear_rgb=%u drawn=%u quad_read=%u lit=%u samples=%u valid=%u white=%u",
            (unsigned)cleared,clear.nonblack,(unsigned)drawn,(unsigned)readable,quad.nonblack,quad.samples,
            (unsigned)valid,(unsigned)(valid&&probe_solid(&quad,0xffffffu)));
    }
}
/* The TV pass has retired and WHB has already bound the DRC. Borrow the
 * finished TV color (including its aperture correction) until the swap. */
static bool mirror_tv(void){
    GX2ColorBuffer *tv=WHBGfxGetTVColourBuffer(),*pad=WHBGfxGetDRCColourBuffer();
    if(!tv||!pad||tv->surface.image==pad->surface.image||
       tv->surface.aa!=GX2_AA_MODE1X)return false;
    HalGX2Offscreen source={.color=*tv,.valid=true};
    HalGX2Texture view={0};
    if(!hal_gx2_offscreen_texture(&source,&view,true))return false;
    HalNvDrawState state={.texture=&view,.primitive=HAL_NV_TRIANGLE_STRIP};
    float m[16];hal_mvp_identity(m);
    return ui_strip(&state,m,false,0);
}
/* Replay only full-resolution perspective submissions. Neither a cube
 * face nor a history texture is a camera. The TV fence has retired, but
 * the vertex arena and source snapshots still belong to this frame. */
static bool rear_mesh(const Cmd *c){
    return c->kind==DRAW&&(c->matrix||c->rear_sprite)&&c->native&&c->run&&c->ic&&
           c->rt_owner&&c->rt_owner->hd&&!c->rt_owner->cube_target&&
           c->state.depth_test&&!c->rt_source&&!c->movie&&!c->yuv;
}
/* Diagnostic only: a submitted draw can be entirely clipped. Probe
 * indexed vertices, never sparse padding, and count each batch once.
 * This tests frustum membership, not visibility after occlusion. */
static bool rear_inside(const Cmd *c,const float *matrix,unsigned stride){
    /* Identity palettes retain object-space position in the first
     * three lanes. Skinned vertices require a separate bone transform. */
    bool dome=c->skin&&c->stream_params[44]==4.f;
    if(c->skin&&!c->extra[5]&&!dome)return false;
    for(unsigned j=0;j<c->ic;j+=1+c->ic/32){
        unsigned i=((const uint16_t *)c->indices)[j]-c->base_vertex;
        if(i>=c->vc)continue;
        const uint8_t *v=c->vertices+(size_t)i*stride;
        float p[4];
        if(dome){
            hal_kelvin_clip(p,matrix,(const float *)v);
        }else if(c->skin){
            const float *f=(const float *)v;
            float pos[4]={f[0],f[1],f[2],1};
            float sk[4]={hal_kelvin_dp4(f+6,pos),hal_kelvin_dp4(f+10,pos),hal_kelvin_dp4(f+16,pos),1};
            hal_kelvin_clip(p,matrix,sk);
        }else if(c->raw){
            float pos[4]={0,0,0,1};
            for(unsigned k=0;k<3;k++){
                uint32_t bits;memcpy(&bits,v+4*k,4);
                bits=__builtin_bswap32(bits);memcpy(pos+k,&bits,4);
            }
            hal_kelvin_clip(p,matrix,pos);
        }else if(c->raster){
            if(c->rear_sprite){
                const float *f=(const float *)v,*u=c->stream_params;
                float w=1.f/f[3],centre[]={(f[0]*u[0]-1)*w,(1-f[1]*u[1])*w,w,1};
                for(unsigned k=0;k<3;k++)p[k]=hal_kelvin_dp4(matrix+4*k,centre);
                p[3]=p[2];p[2]=(p[3]-.15f)*(500.f/499.85f);
            }else hal_kelvin_clip(p,matrix,(const float *)v);
        }else memcpy(p,v,sizeof p);
        if(p[2]>0&&p[2]<p[3]&&fabsf(p[0])<=p[3]&&fabsf(p[1])<=p[3])return true;
    }
    return false;
}
/* No cockpit, HUD, video, depth-tested decals or feedback surfaces.
 * Only replay perspective sky geometry from the main colour attachment. */
static bool rear_sky(const Cmd *c){
    /* A 32 by 7 strip grid with a duplicated longitude seam. The
     * atmosphere uses a rendered map, LEQUAL and no depth writes. Do
     * not admit arbitrary screen-space postprocessing/feedback here. */
    if(c->kind==DRAW&&c->matrix&&c->raw&&c->native&&c->run&&
       c->rt_owner&&c->rt_owner->hd&&!c->rt_owner->cube_target&&
       c->rt_source&&c->rt_source!=c->rt_owner&&!c->rt_source->cube_target&&
       !c->state.depth_write&&!c->state.blend&&!c->state.alpha_test&&
       !c->extra[5]&&!c->lighting&&c->skin&&c->stream_params[44]==4.f&&c->four==3&&
       c->vc==33*8&&c->ic==32*7*6)return true;
    if(c->kind!=DRAW||!c->matrix||!c->native||!c->run||!c->ic||
       !c->rt_owner||!c->rt_owner->hd||c->rt_owner->cube_target||
       c->state.depth_test||c->state.blend||c->state.alpha_test||c->extra[5]||
       c->lighting||c->rt_source||c->movie||c->yuv)return false;
    float length=hal_rear_dot(c->mvp+12,c->mvp+12);
    return length>1.e-8f&&isfinite(length);
}
static bool rear_horizon(const float identity[16]){
    /* Guest clipping can discard the entire sky before submission. Keep
     * an untextured daylight gradient behind surviving sky geometry. */
    static const float horizon[4]={.79f,.84f,.89f,1};
    static HalNvVertex sky[4] __attribute__((aligned(256)))={
        {.pos={-1,1,0,1},.color={.21f,.37f,.66f,1}},
        {.pos={ 1,1,0,1},.color={.21f,.37f,.66f,1}},
        {.pos={-1,0,0,1},.color={.79f,.84f,.89f,1}},
        {.pos={ 1,0,0,1},.color={.79f,.84f,.89f,1}}};
    static bool ready;
    hal_gx2_clear_active(true,false,horizon,1.f);
    if(!ready){
        DCFlushRange(sky,sizeof sky);
        GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,sky,sizeof sky);
        ready=true;
    }
    HalNvMesh m={.vertex_count=4};
    m.vertices.buffer=sky;m.vertices.elemCount=4;m.vertices.elemSize=sizeof *sky;
    HalNvDrawState state={.texture=white_texture(),.primitive=HAL_NV_TRIANGLE_STRIP};
    return state.texture&&hal_nv2a_draw(&m,a.cfg.shader,&state,identity);
}
static bool rear_scene(Present *p){
    if(!p->frame.rear_pose||!hal_rear_target())return false;
    /* World sectors share their camera transform, while wheel/body
     * matrices are object-local. Find the largest set of identical
     * full-size transforms, excluding skinned geometry. */
    typedef struct { const Cmd *ref; unsigned score; } View;
    View views[64]={0};
    const Cmd *ref=NULL;
    unsigned best=0;
    Cmd *sky_first=NULL,*sky_end=NULL;
    for(Cmd *c=p->frame.head;c;c=c->next){
        if(rear_sky(c)){
            if(!sky_first)sky_first=c;
            sky_end=c->next;
        }
        if(!rear_mesh(c)||!c->matrix||c->lighting||c->extra[5]||c->state.blend)continue;
        float norm=hal_rear_dot(c->mvp+12,c->mvp+12);
        if(!(norm>.95f&&norm<1.05f))continue;
        unsigned key;
        memcpy(&key,c->mvp+15,4);
        for(unsigned j=0;j<64;j++){
            View *v=&views[((key^(key>>16))+j)&63];
            if(!v->ref)v->ref=c;
            else if(memcmp(v->ref->mvp,c->mvp,64))continue;
            if(++v->score>best){ref=c;best=v->score;}
            break;
        }
    }
    HalRearTransform basis;
    if(!ref||best<2||!hal_rear_basis(&basis,p->frame.rear_vp,ref->mvp))return false;
    float world[16];
    hal_rear_object(world,&basis,ref->mvp);
    unsigned issued=0,objects=0,packed=0,paint=0,hits=0,uploads=0,refreshes=0;
    static unsigned frames;
    bool probe=xr_telemetry_note&&!(frames++%60);
    unsigned inside=0,body=0,sprites=0;
    float identity[16];hal_mvp_identity(identity);
    hal_gx2_reset_attrib_binding();
    if(!rear_horizon(identity))return false;
    HalRearTransform rotation=basis;
    for(unsigned j=0;j<3;j++)rotation.rows[j][3]=0;
    unsigned skies=0,sky_inside=0;
    for(unsigned pass=0;pass<2&&!p->errors;pass++)for(Cmd *c=pass?p->frame.head:sky_first;c&&(pass||c!=sky_end);c=c->next){
        bool sky=pass==0;
        if(!(sky?rear_sky(c):rear_mesh(c)))continue;
        const HalRearTransform *transform=sky?&rotation:&basis;
        unsigned id=c->extra[5]?KELVIN_DIFFUSE:c->four;
        if(id&&!a.four_loaded[id-1])continue;
        unsigned count=id?nv2a_wiiu_units(id):1;
        if(count>4||(!count&&!id))continue;
        /* Quads are expanded in disjoint slices. Transform once after
         * TV, then reject entire invisible batches before texture work.
         * Cull only distant DRC particles, never vehicles or the sky. */
        if(c->rear_sprite&&c->raster)sprites++;
        if(c->rear_sprite&&!c->raw&&!c->raster){
            bool visible=false;
            if(c->vc%4||stream_stride(c)!=40)continue;
            for(unsigned j=0;j<c->vc;j+=4){
                float *q=(float *)(c->vertices+40u*j);
                hal_rear_sprite(&basis,q);
                float w=q[3];
                visible|=w>=.15f&&w<=250.f&&
                    !((q[0]<-w&&q[20]<-w)||(q[0]>w&&q[20]>w)||
                      (q[1]<-w&&q[21]<-w)||(q[1]>w&&q[21]>w));
            }
            if(!visible)continue;
            sprites++;
        }
        HalNvDrawState s=c->state;
        s.guest_clip=true;s.clip_x=s.clip_y=0;
        s.clip_w=s.source_w=REAR_W;s.clip_h=s.source_h=REAR_H;
        s.depth_compare=GX2_COMPARE_FUNC_LEQUAL;
        if(sky)s.depth_test=s.depth_write=false;
        s.color_keep=0;s.fit_display=false;s.probe_state=false;
        s.texture=NULL;s.extra_count=count?count-1:0;
        memset(s.extra_texture,0,sizeof s.extra_texture);
        ++draw_id;
        HalGX2Texture atmosphere[2];
        unsigned i;
        for(i=0;i<count;i++){
            const Cmd *x=i?c->extra[i-1]:c;
            if(!x)break;
            HalGX2Texture *tex;
            if(x->rt_source){
                if(!sky||i>=2)break;
                unsigned slot=x->rt_source==p->sky_owner[0]?0:1;
                tex=atmosphere+i;
                *tex=(HalGX2Texture){0};
                if(p->sky_owner[slot]!=x->rt_source||!p->sky_map[slot].valid||
                   !sample_color(&p->sky_map[slot],x,tex))break;
            }else tex=x->tex?draw_texture(x,&hits,&uploads,&refreshes):white_texture();
            if(!tex)break;
            if(!i)s.texture=tex;
            else s.extra_texture[i-1]=tex;
        }
        if(i!=count)continue;
        unsigned stride=stream_stride(c);
        float local[16];
        bool shared=!sky&&c->matrix&&!memcmp(ref->mvp,c->mvp,64);
        float *matrix=shared?world:local;
        float rear_params[48];
        if(c->raster&&c->rear_sprite){
            /* Keep the command immutable. The rear shader reconstructs
             * a centre in clip XYW, then offsets the corners in rear NDC. */
            memcpy(local,transform->rows,sizeof transform->rows);
            memset(local+12,0,16);
            memcpy(rear_params,c->stream_params,sizeof rear_params);
            rear_params[3]=3.f;
            s.lighting=rear_params;
        }else if(c->raw||c->raster){
            if(!shared)hal_rear_object(matrix,transform,c->mvp);
            /* A distant sky can extend beyond the 500-unit scene far
             * plane. Keep perspective XY/W, fixing Z halfway in clip. */
            if(sky)for(unsigned j=0;j<4;j++)matrix[8+j]=.5f*matrix[12+j];
        }else{
            /* Packed clip vertices have no source-space position left.
             * Each reservation is disjoint. Change only XYZW after TV. */
            if(!c->rear_sprite)for(unsigned j=0;j<c->vc;j++){
                float *q=(float *)(c->vertices+(size_t)j*stride);
                hal_rear_transform(transform,q,q,1.f);
            }
            DCFlushRange(c->vertices,c->vc*stride);
            GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,c->vertices,c->vc*stride);
            packed++;
        }
        unsigned bound=c->vc*stride,remaining=c->run->used-c->view;
        if(bound<fetch_window(stride))bound=fetch_window(stride);
        HalNvMesh m={.vertex_count=c->base_vertex+c->vc,.index_count=c->ic,.index_size=2};
        m.vertices.buffer=c->run->data+c->view;
        m.vertices.elemSize=1;m.vertices.elemCount=remaining<bound?remaining:bound;
        m.indices.buffer=c->indices;
        const WHBGfxShaderGroup *shader=c->raster?raster_group(id):c->skin?&skin_views[id-1]:
            c->raw?&stream_views[c->fetch_id][id-1]:id?&a.four_shader[id-1]:a.cfg.shader;
        bool rebound;
        if(!hal_nv2a_draw_aligned(&m,shader,&s,(c->raw||c->raster)?matrix:identity,stride,&rebound,true)){
            p->errors++;break;
        }
        if(c->raster)p->rear_vertices+=c->vc;
        if(sky){
            skies++;
            if(probe&&(c->raw||c->raster)&&rear_inside(c,matrix,stride))sky_inside++;
            continue;
        }
        issued++;
        if(probe&&rear_inside(c,(c->raw||c->raster)?matrix:identity,stride)){
            inside++;body+=c->extra[5]!=NULL;
        }
        objects+=c->matrix&&!shared;
        paint+=c->extra[5]!=NULL;
    }
    hal_nv2a_end_scissor();
    if(xr_telemetry_note&&(probe||p->errors))
        xr_telemetry_note("telemetry=gx2_rear frames=%u heading=%08x target=854x480 draws=%u world=%u objects=%u paint=%u packed=%u uploads=%u errors=%u inside=%u body=%u sprites=%u sky=%u horizon=1 sky_maps=%u sky_inside=%u",
            frames,p->frame.heading,issued,best,objects,paint,packed,uploads,p->errors,inside,body,sprites,skies,p->sky_map[0].valid+2*p->sky_map[1].valid,sky_inside);
    return issued!=0;
}
static void render_view(HalView view,void *ctx){
    Present *p=ctx;
    if(view!=HAL_VIEW_PRIMARY){
        if(view==HAL_VIEW_SECOND_PLAYER&&!p->errors){
            if(p->split){
                HalGX2Texture tex={0};float id[16];hal_mvp_identity(id);
                if(!p->second.valid||!hal_gx2_offscreen_texture(&p->second,&tex,true)||
                   !draw_region(&tex,p->second.color.surface.width,p->second.color.surface.height,
                                id,true,true,false,p->safe,2))p->errors++;
            }else if(!p->extra&&!mirror_tv())p->errors++;
        }
        if(view==HAL_VIEW_AUXILIARY&&!p->errors){
            bool rear=rear_scene(p);
            p->frame.rear_rendered=rear&&!p->errors;
            if(!rear&&!p->errors&&hal_xr_aux_mirror&&hal_xr_aux_mirror()){
                if(!mirror_tv())p->errors++;
                else if(xr_telemetry_note&&hal_gx2_frames()<=2)
                    xr_telemetry_note("telemetry=gx2_aux source=tv");
            }
        }
        if(p->extra)p->extra(view,p->context);
        return;
    }
    float m[16];hal_mvp_identity(m);
    unsigned hits=0,uploads=0,refreshes=0;
    RenderSlot rt[RT_SLOTS]={0};
    MeshBatch batch={0};
    for(unsigned i=0;i<HISTORY_COUNT;i++)history[i].verified=NULL;
    snapshot_ticks=upload_ticks=0;
    uint64_t *phase=p->frame.phases;
    OSTime start=OSGetSystemTime();
    unsigned flushes=0,streamed=0,binds=0;
    hal_gx2_reset_attrib_binding();
    for(MeshRun *run=p->frame.runs;run;run=run->next){
        GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,run->data,run->used);
        flushes++;
    }
    bool scene_frame=false;
    for(Cmd *q=p->frame.head;q;q=q->next){
        if(q->resident&&q->resident->dirty){
            GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,q->vertices,q->run->used);
            q->resident->dirty=false;flushes++;
        }
        if(!scene_frame&&q->rt_needed&&full_attachment(q))scene_frame=true;
    }
    phase[5]+=OSGetSystemTime()-start;
    HalGX2Offscreen *active=NULL,*output=NULL;
    bool cube_written=true,safe=false;
    unsigned safe_draws=0,full_draws=0;
    const Cmd *cached_cube=NULL;
    unsigned published_epoch=0;
    bool published=false;
    HalGX2Texture faces[HAL_GX2_FACE_COUNT]={0};
    /* Slots remain owned by this frame through the last resolve. */
    unsigned last_slot=0;
    if(hal_xr_widescreen && hal_xr_widescreen()){
        for(Cmd *q=p->frame.head;q;q=q->next){
            Cmd *owner=q->rt_owner;
            if(!owner || !full_attachment(owner) || owner->cube_target ||
               owner->target_w!=640 || owner->target_h!=480)continue;
            if(q->surface==p->frame.surface){
                if(scene_frame || previous_color(q->surface) ||
                   (q->guest_draw && q->state.depth_test)){
                    owner->hd=owner->rt_needed=true;
                }
                /* The full-size color source of the final resolve is the
                 * main scene. Keep secondary bloom and feedback taps small. */
                Cmd *scene=q->rt_source;
                if(scene && full_attachment(scene) && !scene->cube_target &&
                   scene->target_w==640 && scene->target_h==480 &&
                   scene->surface!=q->surface)scene->hd=true;
            }
        }
    }
    for(Cmd *c=p->frame.head;c;c=c->next){
        HalGX2Offscreen *dest=NULL;
        bool display=c->surface==p->frame.surface;
        bool preserve=false;
        if(display&&full_attachment(c)&&(scene_frame||previous_color(c->surface)))c->rt_needed=true;
        if(c==c->rt_owner&&!c->cube_target&&known_face(c)){
            if(!c->rt_needed)p->cube_deferred++;
            c->cube_target=c->rt_needed=true;
        }
        if(c->rt_owner==c||!c->rt_owner){
            /* Invalidate any stale view before its storage is repurposed. */
            for(unsigned i=0;i<HISTORY_COUNT;i++){
                History *s=&history[i];
                if(!s->marker||!overlap(s->addr,s->bytes,c->surface,(size_t)c->target_pitch*c->target_h))continue;
                if(s->addr!=c->surface||!retainable(c)||!c->rt_needed)forget_color(s);
            }
        }
        /* Trace a bounded sample at the point of surface selection. */
        extern void xr_telemetry_note(const char *,...) __attribute__((weak));
        static unsigned mesh_samples;
        if(xr_telemetry_note && mesh_samples<48 && c->guest_draw && c->ic>=256 && c->state.depth_test && c->target_w==640){
            ++mesh_samples;
            xr_telemetry_note("telemetry=gx2_mesh surface=%08x scan=%08x display=%u sampled=%u indices=%u clip=%u,%u,%u,%u",
                c->surface,p->frame.surface,(unsigned)display,(unsigned)(c->rt_owner&&c->rt_owner->rt_needed),c->ic,c->state.clip_x,c->state.clip_y,c->state.clip_w,c->state.clip_h);
        }
        if(!display||(c->rt_owner&&c->rt_owner->rt_needed)){
            if(!c->rt_owner||!c->rt_owner->rt_needed)continue;
            unsigned i=last_slot;
            if(rt[i].owner!=c->rt_owner){
                for(i=0;i<RT_SLOTS&&rt[i].owner!=c->rt_owner&&rt[i].owner;i++){}
                if(i==RT_SLOTS){p->errors++;continue;}
                last_slot=i;
            }
            if(!rt[i].owner){
                if(retainable(c))rt[i].preserve=take_color(c,&rt[i].target,p);
                if(c!=c->rt_owner||(!rt[i].target.valid&&!create_target(&rt[i].target,c))){p->errors++;continue;}
                if(c->hd){
                    const GX2Surface *color=&rt[i].target.color.surface,*depth=&rt[i].target.depth.surface;
                    bool hd=color->width==1280&&color->height==720&&depth->width==1280&&depth->height==720;
                    if(hd){
                        OSLockMutex(&a.lock);
                        unsigned hits=display?++a.stats.hd_display:++a.stats.hd_scene;
                        OSUnlockMutex(&a.lock);
                        if(hits==1 && xr_telemetry_note)
                            xr_telemetry_note("telemetry=gx2_hd display=%u addr=%08x color=%ux%u depth=%ux%u tiles=%u,%u",
                                display,c->surface,color->width,color->height,depth->width,depth->height,
                                color->tileMode,depth->tileMode);
                    }
                }
                rt[i].owner=c->rt_owner;
            }
            dest=&rt[i].target;preserve=rt[i].preserve;
        }
        if(display)output=dest;
        if(c->guest_draw&&c->rt_owner&&c->rt_owner->hd){
            if(hal_nv2a_safe_area(&c->state))safe_draws++;
            else if(c->state.clip_h==480&&c->state.clip_w==640)full_draws++;
        }
        if(dest&&c->rt_owner->cube_target){
            cube_written=true;
            cached_cube=NULL;
        }
        /* A draw into the current initialized target changes no
         * attachments. Keep clocks and clear handling off this path. */
        if(dest!=active||c->kind!=DRAW||c==c->rt_owner){
            OSTime target_start=OSGetSystemTime();
            hal_nv2a_end_scissor();
            if(dest!=active){
                if(!(dest?hal_gx2_offscreen_bind(dest):hal_gx2_offscreen_restore())){p->errors++;continue;}
                active=dest;
            }
            if(dest&&c->rt_owner==c){
                /* First-use draw targets can leave edge pixels uncovered.
                 * Never expose recycled MEM2 contents through the next filter. */
                const float black[4]={0,0,0,0};
                bool initialize=c->cube_target&&!preserve&&c->kind!=COLOR;
                /* Fold initial depth setup into the first explicit clear. A seed
                 * blit between clears must still observe the old ordering. */
                if(c->kind!=DRAW&&!c->rt_seed){
                    hal_nv2a_clear(view,initialize||c->kind==COLOR,true,
                                   c->kind==COLOR?c->rgba:black,c->kind==DEPTH?c->depth:1.f);
                    if(!display)p->offscreen_passes++;
                    phase[6]+=OSGetSystemTime()-target_start;
                    continue;
                }
                hal_nv2a_clear(view,initialize||(c->kind==DRAW&&!c->rt_seed),true,black,1.f);
            }
            if(dest&&c->rt_owner==c&&c->rt_seed&&!preserve&&!seed_color(c,m)){p->errors++;continue;}
            if(c->kind!=DRAW){hal_nv2a_clear(view,c->kind==COLOR,c->kind==DEPTH,c->rgba,c->depth);if(!display)p->offscreen_passes++;phase[6]+=OSGetSystemTime()-target_start;continue;}
            phase[6]+=OSGetSystemTime()-target_start;
        }
        if(p->frame.rear_pose&&c->rt_source&&rear_sky(c)){
            p->sky_owner[0]=c->rt_source;
            Cmd *other=c->extra[0]?c->extra[0]->rt_source:NULL;
            if(other&&other!=c->rt_owner&&!other->cube_target)p->sky_owner[1]=other;
        }
        HalGX2Offscreen snapshot={0};HalGX2Texture borrowed={0};++draw_id;
        HalGX2Texture ordinary[3]={0};
        unsigned count=c->four?nv2a_wiiu_units(c->four):1,t;
        if(c->extra[5])count=7;
        c->state.extra_count=count?count-1:0;
        OSTime bind_start=OSGetSystemTime();
        uint64_t prior_flush=hal_gx2_flush_ticks();
        HalGX2Texture *more=count==7?faces:ordinary;
        bool reuse=count==7&&same_cube_views(cached_cube,c);
        if(count==7&&!reuse){
            published=false;
            cached_cube=NULL;
            memset(faces,0,sizeof faces);
        }
        unsigned face_uploads=uploads;
        for(t=0;t<count;t++){
            if(c->movie){movie_bind(c);t=count;break;}
            if(t==1&&count==7){
                /* A new base paint map on unit zero cannot dirty a face. */
                face_uploads=uploads;
                if(reuse){
                    for(unsigned i=0;i<HAL_GX2_FACE_COUNT;i++)c->state.extra_texture[i]=faces+i;
                    p->offscreen_samples+=HAL_GX2_FACE_COUNT;
                    p->cube_hits++;
                    t=count;
                    break;
                }
            }
            Cmd *x=t?c->extra[t-1]:c;
            if(!x)break;
            HalGX2Texture *tex=t?&more[t-1]:&borrowed;
            if(x->rt_source){
                if(!bind_source(rt,active,&snapshot,x,tex))break;
                p->offscreen_samples++;
            }else if(x->tex){
                HalGX2Offscreen *prior=prior_texture(x);
                if(prior){
                    if(!sample_color(prior,x,tex))break;
                    p->feedback++;
                }else{
                    tex=draw_texture(x,&hits,&uploads,&refreshes);
                    if(!tex)break;
                }
            }else if(!t&&!c->four){
                tex=white_texture();
                if(!tex)break;
            }else break;
            if(t&&x->cube_face){
                /* Never change a shared cache entry's 2D sampler. */
                if(tex!=&more[t-1])more[t-1]=*tex;
                tex=&more[t-1];
                hal_kelvin_face_sampler(&tex->sampler);
            }
            if(t)c->state.extra_texture[t-1]=tex;
            else c->state.texture=tex;
        }
        if(count==7&&t==count){
            /* Do not publish a partial set. Reuploads can recycle the
             * address of a retired texture with the same dimensions. */
            OSTime cube_start=OSGetSystemTime();
            /* Only T0 may change between these draws. The epoch also
             * covers context restores, pressure retries and writes to
             * any of the six reserved units. Never skip a first bind. */
            bool ready=reuse&&published&&!cube_written&&published_epoch==hal_gx2_cube_epoch();
            bool changed=!ready&&hal_gx2_prepare_cube(more,cube_written||uploads!=face_uploads);
            if(ready)c->state.extra_count=0;
            published=false;
            cube_written=dest&&c->rt_owner->cube_target;
            if(!cube_written&&!snapshot.valid){
                bool complete=true;
                for(unsigned i=0;i<HAL_GX2_FACE_COUNT;i++)
                    if(!c->extra[i]->rt_source)complete=false;
                if(complete)cached_cube=c;
            }
            phase[10]+=OSGetSystemTime()-cube_start;
            p->cube_groups++;
            if(changed)p->cube_rebinds++;
            static unsigned logged_faces;
            if(xr_telemetry_note&&logged_faces<3){
                unsigned rendered=0;
                for(unsigned i=0;i<6;i++)if(c->extra[i]->rt_source)rendered|=1u<<i;
                Cmd *face=c->extra[0]->rt_source;
                xr_telemetry_note("telemetry=gx2_cube base=%08x size=%u rendered_mask=%02x lod=0 rebind=%u fmt=%08x pitch=%u",
                    c->extra[0]->texture_offset,more[0].texture.surface.width,rendered,(unsigned)changed,
                    face?face->target_format:0,face?face->target_pitch:0);
                logged_faces++;
            }
        }
        phase[11]+=hal_gx2_flush_ticks()-prior_flush;
        p->bind_ticks+=OSGetSystemTime()-bind_start;
        /* Unused sampler slots do not need duplicate T0 descriptors. */
        if(!count){
            c->state.texture=white_texture();
            if(!c->state.texture){p->errors++;break;}
        }
        if(c->four)c->state.combiner_factors=&c->factors[0][0];
        c->state.fit_display=display&&!dest;
        if(c->four==KELVIN_RESOLVE&&c->vc==4&&c->ic==6&&t==2&&count==2&&c->rt_source&&
           c->extra[0]->rt_source&&!c->state.depth_test&&!c->state.alpha_test&&
           !c->state.blend&&c->state.primitive==HAL_NV_TRIANGLES&&
           target_bpp(c->target_format)==4){
            bool ok=resolve_scene(c,m);
            if(!ok)p->errors++;
            else{
                if(display)p->draws++;else p->offscreen_passes++;
                OSLockMutex(&a.lock);unsigned n=++a.stats.scene_resolves;OSUnlockMutex(&a.lock);
                if(xr_telemetry_note&&n<=4)xr_telemetry_note(
                    "telemetry=gx2_resolve scene=%08x bloom=%08x dst=%08x display=%u gain_alpha=%u cull=%u/%u",
                    c->texture_offset,c->extra[0]->texture_offset,c->surface,(unsigned)display,
                    (unsigned)(255.f*c->factors[0][3]+.5f),c->state.cull_front,c->state.cull_back);
            }
            hal_gx2_offscreen_destroy(&snapshot);
            continue;
        }
        OSTime draw_start=OSGetSystemTime();
        HalNvMesh mesh={0};
        bool packed=c->run!=NULL||c->raw;
        if(packed){
            const unsigned bytes=c->vc*stream_stride(c);
            const unsigned limit=fetch_window(stream_stride(c));
            const unsigned bound=bytes>limit?bytes:limit;
            unsigned remaining=c->run?c->run->used-c->view:bytes;
            mesh.vertices.buffer=c->run?c->run->data+c->view:c->vertices;
            if(!c->run){
                unsigned n=(unsigned)(c->indices-c->vertices)+c->ic*2u;
                DCFlushRange(c->vertices,n);
                GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,c->vertices,n);
                flushes++;
            }
            mesh.vertices.elemCount=remaining<bound?remaining:bound;
            mesh.vertices.elemSize=1;
            mesh.indices.buffer=c->indices;mesh.index_size=2;
            mesh.vertex_count=c->base_vertex+c->vc;mesh.index_count=c->ic;
        }
        else if(c->native)unpack_for_upload(c);
        bool uploaded=packed||(c->four?hal_nv2a_mesh_upload_extended(&mesh,c->vertices,(size_t)c->vc*80,c->vc,c->indices,(size_t)c->ic*2,c->ic,2):hal_nv2a_mesh_upload(&mesh,c->vertices,(size_t)c->vc*40,c->vc,c->indices,(size_t)c->ic*2,c->ic,2));
        bool ok=uploaded&&t==count;
        if(ok){
            const WHBGfxShaderGroup *shader=c->raster?raster_group(c->four):c->skin?&skin_views[c->four-1]:
                c->raw?&stream_views[c->fetch_id][c->four-1]:c->movie?&movie_shader:c->projected?&projected_group:
                c->four?&a.four_shader[c->four-1]:a.cfg.shader;
            /* Clear-only frames do not exercise the fetch/texture path.
             * Separate the first few submissions once, never in steady state. */
            if(a.cfg.probe_frames&&xr_telemetry_note&&a.prepared>=63&&a.prepared<=224&&c->state.texture){
                unsigned fmt=c->texture_guest_format;
                uint32_t bit=fmt<32?1u<<fmt:0;
                if(bit&&!(a.load_formats&bit)){
                    a.load_formats|=bit;
                    const GX2Surface *surf=&c->state.texture->texture.surface;
                    xr_telemetry_note("telemetry=gx2_loading_draw frame=%u guest_fmt=%02x fmt=%x size=%ux%u pitch=%u vertices=%u",
                                      hal_gx2_frames(),fmt,surf->format,surf->width,surf->height,surf->pitch,c->vc);
                    if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
                }
            }
            bool probe=a.cfg.probe_frames&&a.initial_draws<3;
            if(probe){
                const GX2Surface *tex=c->state.texture?&c->state.texture->texture.surface:NULL;
                if(xr_telemetry_note)xr_telemetry_note(
                    "telemetry=gx2_first_draw n=%u frame=%u vs=%u ps=%u variant=%u stride=%u vertices=%u indices=%u vb=%p ib=%p tex=%p fmt=%x size=%ux%u pitch=%u"
                    " vs_addr=%p vs_alloc=%u ps_addr=%p ps_alloc=%u fetch=%u fetch_addr=%p fetch_alloc=%u"
                    " vb_align=%u ib_align=%u tex_align=%u",
                    a.initial_draws+1,hal_gx2_frames(),shader->vertexShader->size,shader->pixelShader->size,
                    c->four,packed?stream_stride(c):(unsigned)sizeof(HalNvVertex),c->vc,c->ic,
                    mesh.vertices.buffer,mesh.indices.buffer,tex?tex->image:NULL,tex?tex->format:0,
                    tex?tex->width:0,tex?tex->height:0,tex?tex->pitch:0,
                    shader->vertexShader->program,shader->vertexShader->gx2rBuffer.elemSize,
                    shader->pixelShader->program,shader->pixelShader->gx2rBuffer.elemSize,
                    shader->fetchShader.size,shader->fetchShader.program,hal_gx2_program_capacity(shader->fetchShader.size),
                    (unsigned)GX2_VERTEX_BUFFER_ALIGNMENT,(unsigned)GX2_INDEX_BUFFER_ALIGNMENT,tex?tex->alignment:0);
                if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
                if(!a.initial_draws&&!hal_gx2_sync_at("before_geometry"))break;
                c->state.probe_state=!a.initial_draws;
            }
            if(packed){
                bool rebound=false;
                ok=hal_nv2a_draw_aligned(&mesh,shader,&c->state,(c->raw||c->raster)?c->mvp:m,stream_stride(c),&rebound,true);
                if(ok){streamed++;binds+=rebound;}
            }else ok=hal_nv2a_draw(&mesh,shader,&c->state,m);
            if(probe&&ok){
                if(!hal_gx2_sync_at("geometry"))break;
                if(xr_telemetry_note)xr_telemetry_note("telemetry=gx2_draw_retired n=%u frame=%u",a.initial_draws+1,hal_gx2_frames());
                a.initial_draws++;
                if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
            }
            if(ok&&c->raster){
                if(c->matrix){p->raster_draws++;p->raster_vertices+=c->vc;}
                else if(c->stream_params[3]==2.f)p->sprite_vertices+=c->vc;
                else p->screen_vertices+=c->vc;
            }
            if(ok&&c->projected)p->projected_draws++;
            else if(ok&&c->matrix){
                p->matrix_draws++;p->matrix_vertices+=c->vc;
                if(c->raw){p->raw_draws++;p->raw_vertices+=c->vc;}
                if(c->skin&&xr_telemetry_note){
                    static unsigned calls[6],vertices[6];
                    unsigned mode=(unsigned)c->stream_params[44];
                    if(mode<6){
                        vertices[mode]+=c->vc;
                        if(++calls[mode]==1||!(calls[mode]&4095u))
                            xr_telemetry_note("telemetry=gx2_skin mode=%u draws=%u vertices=%u",mode,calls[mode],vertices[mode]);
                    }
                }
                if(c->lighting)p->lit_vertices+=c->vc;
                if(c->fogged)p->fog_vertices+=c->vc;
            }
        }
        phase[7]+=OSGetSystemTime()-draw_start;
        if(ok&&count==7&&cached_cube){
            published_epoch=hal_gx2_cube_epoch();
            published=true;
        }
        if(ok&&count==4)p->four++;
        if(!ok)p->errors++;else if(!display)p->offscreen_passes++;else if(c->guest_draw){p->draws++;if(c->yuv)p->yuv_draws++;}
        if(uploaded&&!packed){
            batch.mesh[batch.count++]=mesh;
            batch.bytes+=(size_t)c->vc*(c->four?80:40)+(size_t)c->ic*2;
        }
        hal_gx2_offscreen_destroy(&snapshot);
        if((batch.count==RETIRE_BATCH||batch.bytes>=2u*1024*1024)&&!retire_meshes(&batch)){
            p->errors++;break;
        }
    }
    if(hal_gx2_fault_code()!=3){
        hal_nv2a_end_scissor();
        if(!retire_meshes(&batch))p->errors++;
        if(active&&!hal_gx2_offscreen_restore())p->errors++;
        if(output&&!p->errors){
            HalGX2Texture resolved={0};
            safe=safe_draws>0;
            if(p->two&&!p->extra){
                unsigned bands=0;
                for(Cmd *q=p->frame.head;q;q=q->next)
                    if(q->kind==DRAW&&q->rt_owner&&q->rt_owner->hd&&!q->rt_owner->cube_target)
                        bands|=hal_split_band(&q->state);
                p->split=bands==3||bands==12;
                if(p->split){
                    p->safe=safe=bands==12;
                    static unsigned views;
                    if(xr_telemetry_note&&!(views++%120))
                        xr_telemetry_note("telemetry=gx2_split tv=1 drc=2 bands=%u",bands);
                }
            }
            static unsigned reported,frames;
            unsigned aperture=safe?448:480;
            if(xr_telemetry_note&&(reported!=aperture||!(++frames&255))){
                reported=aperture;
                xr_telemetry_note("telemetry=gx2_aperture lines=%u centered=%u full=%u",aperture,safe_draws,full_draws);
            }
            if(!hal_gx2_offscreen_texture(output,&resolved,true)||
               !draw_region(&resolved,output->color.surface.width,output->color.surface.height,m,true,true,false,safe,p->split?1:0))p->errors++;
        }
        /* Final display blit precedes retirement. A subsequent overlapping
         * write in the same frame supersedes the earlier attachment. */
        for(unsigned i=0;i<RT_SLOTS&&rt[i].owner;i++){
            Cmd *owner=rt[i].owner;
            bool keep=!p->errors&&retainable(owner);
            if(keep)for(Cmd *q=owner->next;q;q=q->next){
                if(q->rt_owner!=owner&&overlap(owner->surface,owner->target_pitch*owner->target_h,
                                             q->surface,(size_t)q->target_pitch*q->target_h)){
                    keep=false;break;
                }
            }
            if(p->split&&output==&rt[i].target){
                p->second=rt[i].target;
                p->retain=keep?owner:NULL;
                memset(&rt[i].target,0,sizeof rt[i].target);
            }else if(!p->errors&&(owner==p->sky_owner[0]||owner==p->sky_owner[1])){
                /* Keep the original surface alive through the DRC fence.
                 * This is a transfer of ownership, never a GPU copy. */
                unsigned slot=owner==p->sky_owner[0]?0:1;
                p->sky_map[slot]=rt[i].target;p->sky_retain[slot]=keep;
                memset(&rt[i].target,0,sizeof rt[i].target);
            }else if(keep)retain_color(owner,&rt[i].target);
            /* Untransferred surfaces retire together at the render fence. */
        }
    }
    phase[9]+=snapshot_ticks;phase[12]+=upload_ticks;
    if(xr_telemetry_note&&!(hal_gx2_frames()%60))
        xr_telemetry_note("telemetry=tex_cache resident=%u limit=%u evictions=%u uploads=%u bc_pins=%u p8_pins=%u bc_verify_us=%llu static_hits=%u",resident_bytes,cache_limit,evictions,uploads,p->frame.bc_pins,p->frame.p8_pins,(unsigned long long)OSTicksToMicroseconds(p->frame.verify_ticks),p->frame.static_hits);
    start=OSGetSystemTime();
    bool synced=hal_gx2_sync_at("render");
    phase[8]+=OSGetSystemTime()-start;
    if(synced){
        for(unsigned i=0;i<RT_SLOTS&&rt[i].owner;i++)
            if(rt[i].target.valid)hal_gx2_offscreen_destroy_retired(&rt[i].target);
        release_runs(unfenced);unfenced=NULL;retire_textures(cache_limit);
    }else{
        /* A failed fence does not grant permission to free GPU input. */
        for(Cmd *q=p->frame.head;q;q=q->next)q->movie=NULL;
        while(p->frame.runs){
            MeshRun *run=p->frame.runs;p->frame.runs=run->next;
            run->next=unfenced;unfenced=run;
        }
    }
    OSLockMutex(&a.lock);a.stats.rt_reused+=p->reused;a.stats.rt_preserved+=p->preserved;
    a.stats.arena_draws+=streamed;a.stats.attrib_binds+=binds;
    a.stats.arena_flushes+=flushes;
    a.stats.rt_reseeds+=p->reseeds;a.stats.rt_feedback+=p->feedback;
    a.stats.cube_groups+=p->cube_groups;a.stats.cube_rebinds+=p->cube_rebinds;
    a.stats.cube_deferred+=p->cube_deferred;a.stats.cube_hits+=p->cube_hits;
    a.stats.texture_hits+=hits;a.stats.texture_uploads+=uploads;a.stats.texture_refreshes+=refreshes;OSUnlockMutex(&a.lock);
    if(!synced){p->errors++;return;}
    /* Exercise the scene pipeline on the first primary presentation, even
     * while the guest is still submitting clear-only frames. */
    if(a.cfg.probe_frames&&!a.quad_checked&&hal_gx2_healthy()){
        a.quad_checked=true;
        if(xr_telemetry_note)xr_telemetry_note("telemetry=gx2_quad_begin frame=%u draws=%u",hal_gx2_frames(),p->draws);
        if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
        probe_quad();
        if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
        if(!hal_gx2_healthy()){p->errors++;return;}
    }
    /* Avoid synchronous 1080p readback on the first few fade frames.
     * Space the four attempts across startup and stop on visible variation. */
    if(a.cfg.probe_frames&&p->draws&&a.probe_draw_frames<128){
        unsigned n=++a.probe_draw_frames;
        if(n==8||n==32||n==64||n==128){
            HalGX2Probe result={0};
            bool readable=hal_gx2_probe(&result);
            OSLockMutex(&a.lock);
            a.stats.probe_attempts++;
            a.stats.probe_ok=readable;
            a.stats.probe=result;
            OSUnlockMutex(&a.lock);
            if(readable&&result.nonuniform)a.probe_draw_frames=128;
            if(xr_telemetry_note)xr_telemetry_note(
                "telemetry=gx2_probe_result draw_frame=%u readable=%u samples=%u nonblack=%u nonuniform=%u",
                n,(unsigned)readable,result.samples,result.nonblack,result.nonuniform);
            if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
        }
    }
    if(p->extra)p->extra(view,p->context);
}
static void render(HalView view,void *ctx){
    Present *p=ctx;
    OSTime begin=OSGetSystemTime();
    render_view(view,ctx);
    p->frame.phases[view==HAL_VIEW_PRIMARY?13:14]+=OSGetSystemTime()-begin;
}
static void overlay(void *ctx){Present *p=ctx;if(p->overlay)p->overlay(p->context);}
bool hal_xr_nv2a_present(HalFramePlan plan,HalDrawView extra,HalDrawOverlay ov,void *context){
    if(!hal_gx2_owner()||!a.registered)return false;
    Present p={.two=plan.drc_view==HAL_VIEW_SECOND_PLAYER,.extra=extra,.overlay=ov,.context=context};
    OSLockMutex(&a.lock);
    if(a.pending_count){
        p.frame=a.pending[a.pending_head];memset(&a.pending[a.pending_head],0,sizeof(Frame));
        a.pending_head=(a.pending_head+1)%MAX_PENDING;
        a.pending_count--;a.pending_bytes-=p.frame.bytes;a.stats.queue_depth=a.pending_count;
    }
    unsigned queued=a.pending_count;
    OSUnlockMutex(&a.lock);
    if(!p.frame.head)return false;
    if(plan.drc_view==HAL_VIEW_AUXILIARY&&plan.player2==HAL_PAD_KPAD&&!extra){
        unsigned bands=0;
        for(Cmd *q=p.frame.head;q;q=q->next)
            if(q->kind==DRAW&&q->rt_owner&&full_attachment(q->rt_owner)&&!q->rt_owner->cube_target)
                bands|=hal_split_band(&q->state);
        if(bands==3||bands==12){
            plan.drc_view=HAL_VIEW_SECOND_PLAYER;plan.overlay=false;
            p.two=true;
        }
    }
    extern void hal_input_split(bool) __attribute__((weak));
    if(hal_input_split)hal_input_split(p.two);
    /* Record the handoff before WHB, arena invalidation or texture upload.
     * Bound the checkpoints even for titles that only clear at startup. */
    bool checkpoint=false;
    if(a.cfg.probe_frames&&xr_telemetry_note&&(a.prepared<225||!a.geometry_seen)){
        const Cmd *draw=p.frame.head;
        while(draw&&draw->kind!=DRAW)draw=draw->next;
        unsigned n=a.prepared+1;
        checkpoint=n<=8||n==16||n==32||(n>=63&&n<=68)||(n>68&&n%8==0)||(!a.geometry_seen&&draw);
        if(checkpoint){
            xr_telemetry_note("telemetry=gx2_prepare n=%u surface=%08x queued=%u commands=%u geometry=%u vertices=%u indices=%u",
                a.prepared+1,p.frame.surface,queued,p.frame.count,(unsigned)(draw!=NULL),draw?draw->vc:0,draw?draw->ic:0);
            if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
        }
        a.prepared++;
        if(draw)a.geometry_seen=true;
    }
    OSTime begin=OSGetSystemTime();
    /* No pointers to commands or guest memory survive the fence. Retain
     * the WHB color attachment for at most one contiguous present. */
    static unsigned last_rear,holds;
    static const void *last_image;
    bool clean=plan.drc_view==HAL_VIEW_AUXILIARY&&!extra&&!(plan.overlay&&ov);
    const void *keep=clean&&p.frame.rear_pose&&p.frame.rear_repeat&&
        last_rear==hal_gx2_frames()?last_image:NULL;
    last_image=NULL;
    if(!hal_gx2_frame_retain(plan,render,ov?overlay:NULL,&p,keep)){
        p.errors++;
        while(p.frame.runs){
            MeshRun *run=p.frame.runs;p.frame.runs=run->next;
            run->next=unfenced;unfenced=run;
        }
    }else if(p.frame.rear_rendered&&!p.errors&&clean){
        last_image=WHBGfxGetDRCColourBuffer()->surface.image;
        last_rear=hal_gx2_frames();
    }else if(keep&&!p.errors&&keep==WHBGfxGetDRCColourBuffer()->surface.image){
        if(xr_telemetry_note&&!(holds++%120))
            xr_telemetry_note("telemetry=gx2_rear_hold frame=%u source=%u",hal_gx2_frames(),last_rear);
    }
    OSTime finish=OSGetSystemTime();
    p.frame.phases[15]=finish-begin-p.frame.phases[13]-p.frame.phases[14];
    for(unsigned i=0;i<2;i++)if(p.sky_map[i].valid&&hal_gx2_healthy()){
        if(p.sky_retain[i]&&!p.errors)retain_color(p.sky_owner[i],&p.sky_map[i]);
        else hal_gx2_offscreen_destroy(&p.sky_map[i]);
    }
    if(p.second.valid){
        if(p.retain&&!p.errors)retain_color(p.retain,&p.second);
        else if(hal_gx2_healthy())hal_gx2_offscreen_destroy(&p.second);
    }
    if(!p.errors&&p.frame.rear_pose&&plan.drc_view==HAL_VIEW_AUXILIARY){
        /* A second set of pointer-only hits belongs to the DRC fence.
         * Clear the aliases before free_frame releases source bytes. */
        retire_textures(cache_limit);
    }
    if(p.matrix_draws&&!(hal_gx2_frames()%60))hal_nv2a_uniform_stats();
    /* A 60-frame sample alone can permanently alias the alternating
     * rear refresh. Sample the paired frame when it has real work. */
    if(xr_telemetry_note&&p.matrix_draws&&(!(hal_gx2_frames()%60)||p.errors||
       (p.rear_vertices&&hal_gx2_frames()%60==1)))
        xr_telemetry_note("telemetry=gx2_stream32 frame=%u ready=%u draws=%u vertices=%u cpu_matrix_draws=%u cpu_matrix_vertices=%u errors=%u raster=%u matrix_gpu=%u screen_gpu=%u sprites_gpu=%u rear_gpu=%u",
            hal_gx2_frames(),(unsigned)stream_ready,p.raw_draws,p.raw_vertices,
            p.matrix_draws-p.raw_draws-p.raster_draws,p.matrix_vertices-p.raw_vertices-p.raster_vertices,p.errors,
            (unsigned)raster_ready,p.raster_vertices,p.screen_vertices,p.sprite_vertices,p.rear_vertices);
    if(checkpoint){
        xr_telemetry_note("telemetry=gx2_present_result n=%u surface=%08x draws=%u errors=%u fault=%u",
                          a.prepared,p.frame.surface,p.draws,p.errors,hal_gx2_fault_code());
        if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
    }
    bool video=p.frame.video;
    p.frame.phases[16]=OSGetSystemTime()-finish;
    if(!p.errors&&xr_profile_present)
        xr_profile_present(p.frame.guest_ticks,p.frame.dma_ticks,p.frame.decode_ticks,
                           OSGetSystemTime()-begin,p.bind_ticks,p.frame.phases);
    /* A failed fence cannot authorize recycling GPU-visible memory. */
    if(p.errors)for(Cmd *q=p.frame.head;q;q=q->next)q->resident=NULL;
    free_frame(&p.frame);
    if(checkpoint&&a.prepared>=63&&a.prepared<=68){
        xr_telemetry_note("telemetry=gx2_released n=%u",a.prepared);
        if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
    }
    OSLockMutex(&a.lock);a.stats.render_errors+=p.errors;if(!p.errors){a.stats.draws_presented+=p.draws;a.stats.offscreen_passes+=p.offscreen_passes;a.stats.offscreen_samples+=p.offscreen_samples;a.stats.four_presented+=p.four;a.stats.matrix_draws+=p.matrix_draws;a.stats.matrix_vertices+=p.matrix_vertices;a.stats.lit_vertices+=p.lit_vertices;a.stats.fog_vertices+=p.fog_vertices;a.stats.projected_draws+=p.projected_draws;a.stats.yuv_draws_presented+=p.yuv_draws;if(video)a.video_frames++;}OSUnlockMutex(&a.lock);return !p.errors;}
