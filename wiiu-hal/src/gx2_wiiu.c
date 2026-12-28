#include <whb/gfx.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/cache.h>
#include <gx2/clear.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/state.h>
#include <stdatomic.h>
#include <gx2r/surface.h>
#include <string.h>
#include "hal/gx2_wiiu.h"

/* Only the CPU1 owner is allowed to submit GX2 work. No mutex can make a
 * different core's GX2 command context safe; reject before touching GX2. */
static _Atomic(OSThread *) owner;
static atomic_uint rejected;
static bool in_frame, fault; static unsigned fault_code;
static unsigned frames,target_w,target_h;
static GX2ColorBuffer *target_color;
bool hal_gx2_probe(HalGX2Probe *p){
    if(!p||!hal_gx2_owner()||!in_frame||!target_color)return false;
    memset(p,0,sizeof *p);
    const GX2Surface *src=&target_color->surface;
    if(src->format!=GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8||src->aa!=GX2_AA_MODE1X||!src->width||!src->height)return false;
    GX2Surface dst={.dim=GX2_SURFACE_DIM_TEXTURE_2D,.width=src->width,.height=src->height,.depth=1,.mipLevels=1,.format=src->format,.aa=GX2_AA_MODE1X,.tileMode=GX2_TILE_MODE_LINEAR_ALIGNED};
    GX2RResourceFlags flags=GX2R_RESOURCE_BIND_TEXTURE|GX2R_RESOURCE_USAGE_CPU_READ|GX2R_RESOURCE_USAGE_CPU_WRITE|GX2R_RESOURCE_USAGE_GPU_WRITE;
    if(!GX2RCreateSurface(&dst,flags))return false;
    bool ok=false;
    uint8_t *data=GX2RLockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_WRITE);
    if(data){
        memset(data,0x5a,dst.imageSize);GX2RUnlockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_WRITE);
        GX2CopySurface(src,0,0,&dst,0,0);
        if(hal_gx2_sync()){
            data=GX2RLockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_READ);
            if(data){
                p->width=dst.width;p->height=dst.height;p->hash=2166136261u;
                uint32_t first=0;bool have_first=false;
                for(unsigned y=0;y<18;y++)for(unsigned x=0;x<32;x++){
                    size_t off=((size_t)((2*y+1)*dst.height/36)*dst.pitch+(2*x+1)*dst.width/64)*4;
                    if(off+4>dst.imageSize)continue;
                    uint32_t rgb=(uint32_t)data[off]<<16|(uint32_t)data[off+1]<<8|data[off+2];
                    p->samples++;p->hash=(p->hash^rgb)*16777619u;
                    if(rgb==0x5a5a5a&&data[off+3]==0x5a)continue;
                    p->changed++;p->nonblack+=rgb!=0;
                    if(!have_first){first=rgb;have_first=true;}else p->nonuniform+=rgb!=first;
                }
                GX2RUnlockSurfaceEx(&dst,0,GX2R_RESOURCE_USAGE_CPU_READ);
                ok=p->changed!=0;
            }
        }
    }
    GX2RDestroySurfaceEx(&dst,0);return ok;
}
bool hal_gx2_target_size(unsigned *w,unsigned *h){
    if(!hal_gx2_owner()||!in_frame||!target_w||!target_h||!w||!h)return false;
    *w=target_w;*h=target_h;return true;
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
/* Some Cemu GX2DrawDone calls return FALSE when no new work was
 * submitted (e.g. immediately after WHB's own fence). Check the
 * retired/submitted timestamps before treating that as a fault. */
bool hal_gx2_sync(void){
    if(!hal_gx2_owner())return false;
    GX2Flush();
    if(GX2DrawDone()||GX2GetRetiredTimeStamp()>=GX2GetLastSubmittedTimeStamp())return true;
    fault_code=3;fault=true;return false;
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
    if(!WHBGfxInit()){atomic_store(&owner,NULL);return false;}
    if(!hal_gx2_sync()||!seal(&tv,WHBGfxGetTVContextState())||!seal(&drc,WHBGfxGetDRCContextState())){
        WHBGfxShutdown();atomic_store(&owner,NULL);return false;
    }
    return true;
}
void hal_gx2_shutdown(void){
    if(!hal_gx2_owner()||in_frame)return;
    hal_gx2_sync();WHBGfxShutdown();atomic_store_explicit(&owner,NULL,memory_order_release);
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
    if(!hal_gx2_healthy()||in_frame)return false;
    in_frame=true;
    WHBGfxBeginRender();
    WHBGfxBeginRenderTV();
    clear_target(WHBGfxGetTVColourBuffer(),WHBGfxGetTVDepthBuffer());
    if(!hal_gx2_healthy())goto failed;
    GX2SetContextState(tv.state);
    target_color=WHBGfxGetTVColourBuffer();target_w=WHBGfxGetTVColourBuffer()->surface.width;target_h=WHBGfxGetTVColourBuffer()->surface.height;
    if(draw)draw(plan.tv_view,ctx);
    WHBGfxFinishRenderTV();
    if(!hal_gx2_healthy())goto failed;
    WHBGfxBeginRenderDRC();
    clear_target(WHBGfxGetDRCColourBuffer(),WHBGfxGetDRCDepthBuffer());
    if(!hal_gx2_healthy())goto failed;
    GX2SetContextState(drc.state);
    target_color=WHBGfxGetDRCColourBuffer();target_w=WHBGfxGetDRCColourBuffer()->surface.width;target_h=WHBGfxGetDRCColourBuffer()->surface.height;
    if(draw)draw(plan.drc_view,ctx);
    if(plan.drc_view==HAL_VIEW_AUXILIARY&&plan.overlay&&overlay)overlay(ctx);
    if(!hal_gx2_healthy())goto failed;
    WHBGfxFinishRenderDRC();
    WHBGfxFinishRender(); /* swap, flush and fence in WHB */
    bool ok=hal_gx2_sync();
    in_frame=false;target_color=NULL;
    if(ok)frames++;else {fault_code=3;fault=true;}
    return ok;
failed:
    in_frame=false;target_color=NULL;return false;
}
