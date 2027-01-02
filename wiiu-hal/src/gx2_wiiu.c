#include <whb/gfx.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/cache.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memfrmheap.h>
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/utils.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/state.h>
#include <gx2/registers.h>
#include <stdatomic.h>
#include <gx2r/surface.h>
#include <string.h>
#include "hal/gx2_wiiu.h"
#include "hal/gx2_material.h"

/* Standalone HAL programs need no default runtime or SD log. */
#if defined(__GNUC__) && __GNUC__ >= 10
__attribute__((access(none,2)))
#endif
extern void xr_boot_event(const char *,const void *,size_t) __attribute__((weak));
void hal_gx2_alloc_note(const char *tag,const void *ptr,size_t bytes){
    if(xr_boot_event)xr_boot_event(tag,ptr,bytes);
}
extern void xr_telemetry_note(const char *,...) __attribute__((weak));
extern void xr_telemetry_checkpoint(void) __attribute__((weak));
void hal_gx2_stage(const char *name){
    if(xr_boot_event)xr_boot_event(name,NULL,0);
}
static HalGX2HeapInfo measure_heap(MEMHeapHandle heap){
    HalGX2HeapInfo info={0,UINT32_MAX,UINT32_MAX};
    if(!heap)return info;
    info.tag=heap->tag;
    if(heap->tag==MEM_EXPANDED_HEAP_TAG){
        info.free_bytes=MEMGetTotalFreeSizeForExpHeap(heap);
        info.largest=MEMGetAllocatableSizeForExpHeapEx(heap,4096);
    }else if(heap->tag==MEM_FRAME_HEAP_TAG){
        /* A frame heap has one remaining interval. WHB may own it all
         * after display setup, which is normal for the MEM1 base heap. */
        info.free_bytes=MEMGetAllocatableSizeForFrmHeapEx(heap,4);
        info.largest=MEMGetAllocatableSizeForFrmHeapEx(heap,4096);
    }
    return info;
}
HalGX2HeapInfo hal_gx2_heap_info(bool mem2){
    MEMHeapHandle base=MEMGetBaseHeapHandle(mem2?MEM_BASE_HEAP_MEM2:MEM_BASE_HEAP_MEM1);
    HalGX2HeapInfo info=measure_heap(base);
    if(mem2&&(!info.free_bytes||info.free_bytes==UINT32_MAX)){
        /* The base heap can be fully delegated to the default allocator.
         * Query its actual containing heap, without probing large blocks. */
        void *sample=MEMAllocFromDefaultHeapEx(32,32);
        hal_gx2_alloc_note("heap_sample",sample,32);
        if(sample){
            MEMHeapHandle actual=MEMFindContainHeap(sample);
            MEMFreeToDefaultHeap(sample);
            if(actual&&actual!=base)info=measure_heap(actual);
            if(!info.free_bytes)info.free_bytes=info.largest=UINT32_MAX;
        }
    }
    return info;
}
unsigned hal_gx2_heap_budget(void){
    HalGX2HeapInfo m=hal_gx2_heap_info(true);
    if(m.free_bytes==UINT32_MAX||m.largest==UINT32_MAX)return 0;
    return m.largest<m.free_bytes?m.largest:m.free_bytes;
}
static bool create_surface(GX2Surface *s,GX2RResourceFlags flags,const char *tag){
    bool ok=GX2RCreateSurface(s,flags);
    if(!ok&&!s->imageSize)GX2CalcSurfaceSizeAndAlignment(s);
    hal_gx2_alloc_note(tag,ok?s->image:NULL,s->imageSize);
    if(ok&&!hal_gx2_surface_aligned(s)){
        GX2RDestroySurfaceEx(s,0);
        return false;
    }
    return ok;
}

/* Only the CPU1 owner is allowed to submit GX2 work. No mutex can make a
 * different core's GX2 command context safe; reject before touching GX2. */
static _Atomic(OSThread *) owner;
static atomic_uint rejected;
static bool in_frame, fault; static unsigned fault_code;
static unsigned frames,target_w,target_h;
static GX2ColorBuffer *target_color,*view_color;
static GX2DepthBuffer *target_depth,*view_depth;
static GX2ContextState *view_context;
static void restore_after_copy(void);
static bool probe_halves(HalGX2Probe *p,unsigned *halves){
    if(!p||!hal_gx2_owner()||!in_frame||!target_color)return false;
    memset(p,0,sizeof *p);
    const GX2Surface *src=&target_color->surface;
    if(src->format!=GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8||src->aa!=GX2_AA_MODE1X||!src->width||!src->height)return false;
    GX2Surface dst={.dim=GX2_SURFACE_DIM_TEXTURE_2D,.width=src->width,.height=src->height,.depth=1,.mipLevels=1,.format=src->format,.aa=GX2_AA_MODE1X,.tileMode=GX2_TILE_MODE_LINEAR_ALIGNED};
    GX2RResourceFlags flags=GX2R_RESOURCE_BIND_TEXTURE|GX2R_RESOURCE_USAGE_CPU_READ|GX2R_RESOURCE_USAGE_CPU_WRITE|GX2R_RESOURCE_USAGE_GPU_WRITE;
    if(!create_surface(&dst,flags,"probe"))return false;
    bool ok=false;
    uint8_t *data=GX2RLockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_WRITE);
    if(data){
        memset(data,0x5a,dst.imageSize);DCFlushRange(data,dst.imageSize);GX2RUnlockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_WRITE);
        /* Publish color writes to the copy engine before the CPU probe. */
        GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER|GX2_INVALIDATE_MODE_TEXTURE,
                      src->image,src->imageSize);
        GX2CopySurface(src,0,0,&dst,0,0);
        if(!hal_gx2_sync_at("readback"))return false; /* Keep in-flight destination alive. */
        restore_after_copy();
        {
            data=GX2RLockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_READ);
            if(data){
                DCInvalidateRange(data,dst.imageSize);
                p->width=dst.width;p->height=dst.height;p->hash=2166136261u;
                uint32_t first=0;bool have_first=false;
                for(unsigned y=0;y<18;y++)for(unsigned x=0;x<32;x++){
                    size_t off=((size_t)((2*y+1)*dst.height/36)*dst.pitch+(2*x+1)*dst.width/64)*4;
                    if(off+4>dst.imageSize)continue;
                    uint32_t rgb=(uint32_t)data[off]<<16|(uint32_t)data[off+1]<<8|data[off+2];
                    p->samples++;p->hash=(p->hash^rgb)*16777619u;
                    if(rgb==0x5a5a5a&&data[off+3]==0x5a)continue;
                    p->changed++;p->nonblack+=rgb!=0;
                    if(halves&&rgb)halves[x>=16]++;
                    if(!have_first){first=rgb;have_first=true;}else p->nonuniform+=rgb!=first;
                }
                GX2RUnlockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_READ);
                ok=p->changed!=0;
            }
        }
    }
    GX2RDestroySurfaceEx(&dst,0);return ok;
}
bool hal_gx2_probe(HalGX2Probe *p){return probe_halves(p,NULL);}
bool hal_gx2_target_size(unsigned *w,unsigned *h){
    if(!hal_gx2_owner()||!in_frame||!target_w||!target_h||!w||!h)return false;
    *w=target_w;*h=target_h;return true;
}
bool hal_gx2_offscreen_create(HalGX2Offscreen *t,unsigned w,unsigned h,GX2SurfaceFormat format){
    if(!hal_gx2_owner()||!t||t->valid||!w||!h||w>4096||h>4096||
       (format!=GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8&&format!=GX2_SURFACE_FORMAT_UNORM_R5_G6_B5))return false;
    memset(t,0,sizeof *t);
    t->color.surface=(GX2Surface){.dim=GX2_SURFACE_DIM_TEXTURE_2D,.width=w,.height=h,.depth=1,.mipLevels=1,
        .format=format,.aa=GX2_AA_MODE1X,.tileMode=GX2_TILE_MODE_DEFAULT};
    if(!create_surface(&t->color.surface,GX2R_RESOURCE_BIND_COLOR_BUFFER|GX2R_RESOURCE_BIND_TEXTURE|
        GX2R_RESOURCE_USAGE_GPU_WRITE|GX2R_RESOURCE_USAGE_GPU_READ|GX2R_RESOURCE_USAGE_FORCE_MEM2,"offscreen_color"))return false;
    t->color.viewNumSlices=1;GX2InitColorBufferRegs(&t->color);
    t->depth.surface=(GX2Surface){.dim=GX2_SURFACE_DIM_TEXTURE_2D,.width=w,.height=h,.depth=1,.mipLevels=1,
        .format=GX2_SURFACE_FORMAT_FLOAT_R32,.aa=GX2_AA_MODE1X,.tileMode=GX2_TILE_MODE_DEFAULT};
    if(!create_surface(&t->depth.surface,GX2R_RESOURCE_BIND_DEPTH_BUFFER|GX2R_RESOURCE_USAGE_GPU_WRITE|
        GX2R_RESOURCE_USAGE_GPU_READ|GX2R_RESOURCE_USAGE_FORCE_MEM2,"offscreen_depth")){
        GX2RDestroySurfaceEx(&t->color.surface,0);memset(t,0,sizeof *t);return false;
    }
    t->depth.viewNumSlices=1;t->depth.depthClear=1.f;GX2InitDepthBufferRegs(&t->depth);
    GX2InitDepthBufferHiZEnable(&t->depth,FALSE);
    t->valid=true;return true;
}
static bool copy_color(HalGX2Offscreen *t,const GX2ColorBuffer *color){
    if(!hal_gx2_healthy()||!in_frame||!color||!t||color==&t->color)return false;
    const GX2Surface *src=&color->surface;
    if(!hal_gx2_offscreen_create(t,src->width,src->height,src->format))return false;
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER|GX2_INVALIDATE_MODE_TEXTURE,src->image,src->imageSize);
    if(!hal_gx2_sync())return false;
    GX2CopySurface(src,0,0,&t->color.surface,0,0);
    if(!hal_gx2_sync())return false;
    restore_after_copy();
    return true;
}
bool hal_gx2_view_snapshot(HalGX2Offscreen *t){return copy_color(t,view_color);}
bool hal_gx2_active_snapshot(HalGX2Offscreen *t){return copy_color(t,target_color);}
/* Utility draws can leave inherited register state in a shadow context.
 * Reset before rebinding the target, never between ordinary draw calls. */
static void restore_view(GX2ContextState *context){
    GX2SetContextState(context);
    GX2SetDefaultState();
    GX2SetStreamOutEnable(FALSE);
    hal_gx2_reset_texture_bindings();
}
static void bind_target(GX2ColorBuffer *c,GX2DepthBuffer *d){
    GX2SetColorBuffer(c,GX2_RENDER_TARGET_0);GX2SetDepthBuffer(d);
    /* Restore full coverage for single-sample targets after context loads. */
    GX2SetAAMask(0xff,0xff,0xff,0xff);
    GX2SetAlphaToMask(FALSE,GX2_ALPHA_TO_MASK_MODE_NON_DITHERED);
    target_color=c;target_depth=d;target_w=c->surface.width;target_h=c->surface.height;
    GX2SetViewport(0,0,target_w,target_h,0,1);GX2SetScissor(0,0,target_w,target_h);
}
/* GX2CopySurface can disturb the bound context. Restore the destination
 * of subsequent draws, which need not be the source of the snapshot.
 * restore_view also invalidates the cached sampler and vertex bindings. */
static void restore_after_copy(void){
    if(view_context&&target_color&&target_depth){
        restore_view(view_context);
        bind_target(target_color,target_depth);
    }
}
bool hal_gx2_offscreen_bind(HalGX2Offscreen *t){
    if(!hal_gx2_healthy()||!in_frame||!t||!t->valid)return false;
    bind_target(&t->color,&t->depth);return true;
}
bool hal_gx2_offscreen_restore(void){
    if(!hal_gx2_healthy()||!in_frame||!view_color||!view_depth)return false;
    restore_view(view_context);bind_target(view_color,view_depth);return true;
}
bool hal_gx2_offscreen_sample(HalGX2Offscreen *t){
    if(!hal_gx2_healthy()||!in_frame||!t||!t->valid||target_color==&t->color)return false;
    /* Transition on the same ordered GX2 stream. The CPU never touches
     * the allocation. Copies and retirement still use completion fences. */
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER|GX2_INVALIDATE_MODE_TEXTURE,t->color.surface.image,t->color.surface.imageSize);
    return true;
}
void hal_gx2_offscreen_destroy(HalGX2Offscreen *t){
    if(!t||!t->valid||!hal_gx2_owner()||target_color==&t->color||!hal_gx2_sync())return;
    hal_gx2_offscreen_destroy_retired(t);
}
void hal_gx2_offscreen_destroy_retired(HalGX2Offscreen *t){
    if(!t||!t->valid||!hal_gx2_owner()||target_color==&t->color)return;
    GX2RDestroySurfaceEx(&t->depth.surface,0);GX2RDestroySurfaceEx(&t->color.surface,0);memset(t,0,sizeof *t);
}
void hal_gx2_clear_active(bool color,bool depth,const float c[4],float z){
    if(!hal_gx2_healthy()||!in_frame||!target_color||!target_depth)return;
    GX2ColorBuffer *saved_color=target_color;GX2DepthBuffer *saved_depth=target_depth;
    if(color&&c)GX2ClearColor(saved_color,c[0],c[1],c[2],c[3]);
    if(depth)GX2ClearDepthStencilEx(saved_depth,z,0,GX2_CLEAR_FLAGS_DEPTH);
    if(color||depth){restore_view(view_context);bind_target(saved_color,saved_depth);}
}
typedef struct { GX2ContextState *state; uint32_t size, hash; } ContextSeal;
static ContextSeal tv,drc;
static uint32_t hash_list(const GX2ContextState *s,uint32_t size){
    uint32_t h=2166136261u;
    for(unsigned i=0;i<size/4;i++)h=(h^s->shadowDisplayList[i])*16777619u;
    return h;
}
bool hal_gx2_owner(void){
    OSThread *t=atomic_load_explicit(&owner,memory_order_acquire);
    if(t&&t==OSGetCurrentThread()&&OSGetCoreId()==1)return true;
    atomic_fetch_add(&rejected,1);return false;
}
unsigned hal_gx2_rejected_calls(void){return atomic_load(&rejected);}
unsigned hal_gx2_frames(void){return frames;}
unsigned hal_gx2_fault_code(void){return fault_code;} /* owner only */
/* Pin this submission before waiting. The most recent timestamp can
 * change while DrawDone is waiting. A timeout only permits reuse after
 * the GPU actually retires this batch. Never resubmit a failed draw. */
bool hal_gx2_sync_at(const char *phase){
    if(!hal_gx2_owner()||fault_code==3)return false;
    GX2Flush();
    OSTime target=GX2GetLastSubmittedTimeStamp();
    if(GX2DrawDone())return true;
    OSTime retired=GX2GetRetiredTimeStamp();
    if(target>0&&retired>=target)return true;
    /* Allow one wait for a delayed completion, not another global flush. */
    if(target>0){
        /* Preserve the phase on SD even if the OS wait never returns. */
        if(xr_telemetry_note){
            xr_telemetry_note("telemetry=gx2_fence_wait phase=%s frame=%u target=%lld retired=%lld",
                phase,frames,(long long)target,(long long)retired);
            if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
        }
        GX2WaitTimeStamp(target);
    }
    OSTime after=GX2GetRetiredTimeStamp();
    bool complete=target>0&&after>=target;
    if(!complete){fault_code=3;fault=true;}
    if(xr_telemetry_note){
        xr_telemetry_note("telemetry=gx2_fence phase=%s frame=%u target=%lld retired=%lld after=%lld recovered=%u",
            phase,frames,(long long)target,(long long)retired,(long long)after,(unsigned)complete);
        if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
    }
    return complete;
}
bool hal_gx2_sync(void){return hal_gx2_sync_at("resource");}
bool hal_gx2_probe_draw_state(void){
    if(!hal_gx2_sync_at("geometry_state"))return false;
    /* The boot log stops at the first swap, which may be clear-only. */
    if(xr_telemetry_note)xr_telemetry_note("telemetry=gx2_state_retired frame=%u",frames);
    if(xr_telemetry_checkpoint)xr_telemetry_checkpoint();
    return true;
}
static bool seal(ContextSeal *s,GX2ContextState *p){
    if(!p||((uintptr_t)p&(GX2_CONTEXT_STATE_ALIGNMENT-1)))return false;
    uint32_t n=p->shadowDisplayListSize;
    if(!n||n>sizeof p->shadowDisplayList||(n&3))return false;
    if(n>=12&&!p->shadowDisplayList[0]&&!p->shadowDisplayList[1]&&!p->shadowDisplayList[2])return false;
    /* Only flush the CPU-generated command list, never the GPU-written
     * shadow register storage. The list itself must stay immutable. */
    DCFlushRange(p->shadowDisplayList,n);
    s->state=p;s->size=n;s->hash=hash_list(p,n);return true;
}
static bool intact(const ContextSeal *s){
    return s->state&&s->state->shadowDisplayListSize==s->size&&hash_list(s->state,s->size)==s->hash;
}
bool hal_gx2_healthy(void){
    if(!hal_gx2_owner()||fault)return false;
    if(!intact(&tv)||!intact(&drc)){fault_code=!intact(&tv)?1:2;fault=true;return false;}
    return true;
}
bool hal_gx2_init(void){
    OSThread *t=OSGetCurrentThread(),*empty=NULL;
    if(!t||!atomic_compare_exchange_strong(&owner,&empty,t))return false;
    if(!OSSetThreadAffinity(t,OS_THREAD_ATTRIB_AFFINITY_CPU1)||OSGetCoreId()!=1){
        atomic_store(&owner,NULL);return false;
    }
    atomic_store(&rejected,0);frames=0;fault_code=0;in_frame=fault=false;
    hal_gx2_stage("GX2Init.begin");
    if(!WHBGfxInit()){hal_gx2_stage("GX2Init.failed");atomic_store(&owner,NULL);return false;}
    hal_gx2_stage("GX2Init.returned");
    GX2ColorBuffer *color[]={WHBGfxGetTVColourBuffer(),WHBGfxGetDRCColourBuffer()};
    GX2DepthBuffer *depth[]={WHBGfxGetTVDepthBuffer(),WHBGfxGetDRCDepthBuffer()};
    for(unsigned i=0;i<2;i++){
        GX2Surface *c=color[i]?&color[i]->surface:NULL;
        GX2Surface *z=depth[i]?&depth[i]->surface:NULL;
        hal_gx2_alloc_note(i?"drc_color":"tv_color",c?c->image:NULL,c?c->imageSize:0);
        hal_gx2_alloc_note(i?"drc_depth":"tv_depth",z?z->image:NULL,z?z->imageSize:0);
        if(!hal_gx2_surface_aligned(c)||!hal_gx2_surface_aligned(z)){
            hal_gx2_stage("GX2Init.invalid_target");
            WHBGfxShutdown();atomic_store(&owner,NULL);return false;
        }
    }
    hal_gx2_stage("GX2Init.fence");
    /* A timed-out GPU still owns WHB storage. Keep ownership until
     * process exit so neither shutdown nor reinit recycles it. */
    if(!hal_gx2_sync_at("whb_init"))return false;
    if(!seal(&tv,WHBGfxGetTVContextState())||!seal(&drc,WHBGfxGetDRCContextState())){
        WHBGfxShutdown();atomic_store(&owner,NULL);return false;
    }
    return true;
}
/* Startup control independent of GFD, MatrixBlock, textures and NV2A.
 * Latte CF words are little endian. Native attribute floats use fetch swap.
 * CALL_FS, PARAM0 = R2.xyzw, POS0 = R1.xy01, then PIX0 = R0.xyzw. */
static bool triangle_view(GX2ColorBuffer *color,GX2ContextState *context,
                          GX2DepthBuffer *depth,HalGX2Triangle *result){
    static uint32_t programs[3][64] __attribute__((aligned(GX2_SHADER_PROGRAM_ALIGNMENT)));
    static const uint32_t vs_words[]={0,0x89800000,0xc0014000,0x94000688,0xc000a03c,0x94200b08};
    static const uint32_t ps_words[]={0xc0000000,0x94200688};
    static float vertices[6][6] __attribute__((aligned(GX2_VERTEX_BUFFER_ALIGNMENT)))={
        {-.94f,-.70f,1,0,0,1},{-.06f,-.70f,0,1,0,1},{-.50f,.70f,0,0,1,1},
        { .06f,-.70f,1,0,0,1},{ .94f,-.70f,0,1,0,1},{ .50f,.70f,0,0,1,1}};
    GX2VertexShader vs={.mode=GX2_SHADER_MODE_UNIFORM_REGISTER,.size=sizeof vs_words,
        .program=programs[0],.regs={.sq_pgm_resources_vs=0x103,.num_spi_vs_out_id=1,
        .spi_vs_out_id={0xffffff80u},.sq_vtx_semantic_clear=0xffffffffu,
        .num_sq_vtx_semantic=2,.sq_vtx_semantic={0,1},
        .vgt_vertex_reuse_block_cntl=14,.vgt_hos_reuse_depth=16}};
    GX2PixelShader ps={.mode=GX2_SHADER_MODE_UNIFORM_REGISTER,.size=sizeof ps_words,
        .program=programs[1],.regs={.sq_pgm_resources_ps=0x200001,.sq_pgm_exports_ps=2,
        .spi_ps_in_control_0=0x10000001,.num_spi_ps_input_cntl=1,.spi_ps_input_cntls={0x80},
        .cb_shader_mask=15,.cb_shader_control=1,.db_shader_control=0x10}};
    GX2AttribStream attr[2]={
        {.location=0,.format=GX2_ATTRIB_FORMAT_FLOAT_32_32,.mask=GX2_COMP_MAP(0,1,4,5),.endianSwap=GX2_ENDIAN_SWAP_8_IN_32},
        {.location=1,.offset=8,.format=GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32,.mask=GX2_COMP_MAP(0,1,2,3),.endianSwap=GX2_ENDIAN_SWAP_8_IN_32}};
    GX2FetchShader fetch={0};
    if(GX2CalcFetchShaderSizeEx(2,GX2_FETCH_SHADER_TESSELLATION_NONE,GX2_TESSELLATION_MODE_DISCRETE)>sizeof programs[2])return false;
    for(unsigned j=0;j<6;j++)programs[0][j]=__builtin_bswap32(vs_words[j]);
    for(unsigned j=0;j<2;j++)programs[1][j]=__builtin_bswap32(ps_words[j]);
    GX2InitFetchShaderEx(&fetch,(uint8_t *)programs[2],2,attr,GX2_FETCH_SHADER_TESSELLATION_NONE,GX2_TESSELLATION_MODE_DISCRETE);
    DCFlushRange(programs,sizeof programs);GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,programs,sizeof programs);
    DCFlushRange(vertices,sizeof vertices);GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,vertices,sizeof vertices);
    view_context=context;
    target_color=color;target_depth=depth;
    WHBGfxClearColor(0,0,0,1);
    HalGX2Probe black={0},draw={0};
    bool clear=hal_gx2_probe(&black)&&black.samples==576&&black.changed==576&&!black.nonblack;
    if(!hal_gx2_healthy())return false;
    for(unsigned i=0;i<2;i++){
        if(i){restore_view(context);bind_target(color,depth);}
        GX2SetViewport(0,0,color->surface.width,color->surface.height,0,1);
        GX2SetScissor(0,0,color->surface.width,color->surface.height);
        GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW,FALSE,FALSE);
        GX2SetDepthOnlyControl(FALSE,FALSE,GX2_COMPARE_FUNC_ALWAYS);
        GX2SetAlphaTest(FALSE,GX2_COMPARE_FUNC_ALWAYS,0.f);
        GX2SetColorControl(GX2_LOGIC_OP_COPY,0,FALSE,TRUE);
        GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA,0,0,0,0,0,0,0);
        GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_REGISTER);
        GX2SetFetchShader(&fetch);GX2SetVertexShader(&vs);GX2SetPixelShader(&ps);
        GX2SetAttribBuffer(0,sizeof vertices,sizeof vertices[0],vertices);
        hal_gx2_stage(i?"triangle.restored":"triangle.whb");
        GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES,3,3*i,1);
        if(!hal_gx2_sync_at(i?"triangle_restored":"triangle_whb"))return false;
    }
    unsigned halves[2]={0};
    result->valid=probe_halves(&draw,halves)&&clear&&draw.samples==576&&draw.changed==576;
    result->left=halves[0];result->right=halves[1];
    return hal_gx2_healthy();
}
bool hal_gx2_boot_triangle(HalGX2Triangle out[2]){
    if(!out||!hal_gx2_healthy()||in_frame||frames)return false;
    memset(out,0,2*sizeof *out);
    in_frame=true;
    WHBGfxBeginRender();
    WHBGfxBeginRenderTV();
    bool ok=triangle_view(WHBGfxGetTVColourBuffer(),tv.state,WHBGfxGetTVDepthBuffer(),out);
    if(ok){
        WHBGfxFinishRenderTV();
        WHBGfxBeginRenderDRC();
        ok=triangle_view(WHBGfxGetDRCColourBuffer(),drc.state,WHBGfxGetDRCDepthBuffer(),out+1);
    }
    if(ok){
        WHBGfxFinishRenderDRC();
        WHBGfxFinishRender();
        ok=hal_gx2_sync_at("triangle_present");
    }
    in_frame=false;target_color=NULL;target_depth=NULL;view_context=NULL;hal_gx2_reset_texture_bindings();
    return ok;
}
void hal_gx2_shutdown(void){
    if(!hal_gx2_owner()||in_frame)return;
    if(!hal_gx2_sync())return;
    WHBGfxShutdown();atomic_store_explicit(&owner,NULL,memory_order_release);
}
static void clear_target(GX2ColorBuffer *c,GX2DepthBuffer *d){
    GX2ClearColor(c,0,0,0,1);
    /* WHB uses FLOAT_R32 depth on current wut; don't request stencil on
     * a depth-only surface. The view context is restored after the clear. */
    GX2ClearDepthStencilEx(d,d->depthClear,d->stencilClear,
        d->surface.format==GX2_SURFACE_FORMAT_FLOAT_R32?GX2_CLEAR_FLAGS_DEPTH:
        GX2_CLEAR_FLAGS_DEPTH|GX2_CLEAR_FLAGS_STENCIL);
}
bool hal_gx2_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,void *ctx){
    return hal_gx2_frame_retain(plan,draw,overlay,ctx,NULL);
}
bool hal_gx2_frame_retain(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,
                          void *ctx,const void *drc_image){
    if(!hal_gx2_healthy()||in_frame)return false;
    in_frame=true;
    WHBGfxBeginRender();
    /* WHB owns context initialization. Rebind the complete view after
     * each clear and context restore, including the first geometry pass. */
    WHBGfxBeginRenderTV();
    clear_target(WHBGfxGetTVColourBuffer(),WHBGfxGetTVDepthBuffer());
    if(!hal_gx2_healthy())goto failed;
    restore_view(tv.state);
    view_color=WHBGfxGetTVColourBuffer();view_depth=WHBGfxGetTVDepthBuffer();view_context=tv.state;
    bind_target(view_color,view_depth);
    if(draw)draw(plan.tv_view,ctx);
    if(fault)goto failed;
    WHBGfxFinishRenderTV();
    if(!hal_gx2_healthy())goto failed;
    WHBGfxBeginRenderDRC();
    if(!frames||!drc_image||drc_image!=WHBGfxGetDRCColourBuffer()->surface.image||
       plan.drc_view!=HAL_VIEW_AUXILIARY||(plan.overlay&&overlay)){
        clear_target(WHBGfxGetDRCColourBuffer(),WHBGfxGetDRCDepthBuffer());
        if(!hal_gx2_healthy())goto failed;
        restore_view(drc.state);
        view_color=WHBGfxGetDRCColourBuffer();view_depth=WHBGfxGetDRCDepthBuffer();view_context=drc.state;
        bind_target(view_color,view_depth);
        if(draw)draw(plan.drc_view,ctx);
        if(plan.drc_view==HAL_VIEW_AUXILIARY&&plan.overlay&&overlay)overlay(ctx);
    }
    if(!hal_gx2_healthy())goto failed;
    WHBGfxFinishRenderDRC();
    if(!frames)hal_gx2_stage("GX2SwapScanBuffers.begin");
    WHBGfxFinishRender(); /* swap, flush and fence in WHB */
    if(!frames)hal_gx2_stage("GX2SwapScanBuffers.returned");
    bool ok=hal_gx2_sync_at("whb_swap");
    in_frame=false;target_color=view_color=NULL;target_depth=view_depth=NULL;view_context=NULL;
    if(!frames)hal_gx2_stage(ok?"GX2SwapScanBuffers.ready":"GX2SwapScanBuffers.failed");
    if(ok)frames++;else {fault_code=3;fault=true;}
    return ok;
failed:
    in_frame=false;target_color=view_color=NULL;target_depth=view_depth=NULL;view_context=NULL;return false;
}
