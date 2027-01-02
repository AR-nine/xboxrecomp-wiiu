#include <stddef.h>
#include "nv2a_arena.h"
#include <gx2/draw.h>
#include <gx2/displaylist.h>

/* Only record the draw. Camera, attribute-window, material and shader
 * pointers belong to the current presentation. Pinned indices include
 * the window bias, so an arena relocation is harmless. Never overwrite
 * a list referenced by an outstanding indirect buffer. */
typedef struct __attribute__((aligned(256))) {
    uint16_t indices[1024];
    uint8_t commands[512];
    unsigned count,bytes,mode,tag;
} SectorList;
static SectorList sectors[256];
extern void xr_telemetry_note(const char *,...) __attribute__((weak));
static bool sector_list(GX2PrimitiveMode mode,unsigned count,const uint16_t *indices);
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/registers.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2r/draw.h>
#include <coreinit/cache.h>
#include <string.h>
#include <math.h>
/* Ports with a native anamorphic camera opt in at link time. */
extern bool hal_xr_widescreen(void) __attribute__((weak));
static const GX2VertexShader *identity_source,*identity_variant;
void hal_nv2a_identity_override(const GX2VertexShader *source,const GX2VertexShader *variant){
    identity_source=source;identity_variant=variant;
}
static bool sector_list(GX2PrimitiveMode mode,unsigned count,const uint16_t *indices){
    if(count<24||count>1024)return false;
    unsigned key=count*2654435761u+mode;
    for(unsigned i=0;i<8;i++)key=(key^indices[i*(count-1)/7])*16777619u;
    /* Four immutable ways per set. Bound miss traffic even for sectors
     * that share their first indices. No reuse until GPU retirement. */
    SectorList *list=NULL;
    /* Keep a second choice for crowded cells without growing MEM2.
     * Tags reject unrelated payloads but never authorize a hit. */
    for(unsigned shift=24;!list;shift-=8){
        SectorList *set=sectors+((key>>shift)&252u);
        for(unsigned way=0;way<4;way++){
            SectorList *slot=set+way;
            if(!slot->count||(slot->tag==key&&slot->mode==mode&&slot->count==count&&
                              slot->bytes&&!memcmp(slot->indices,indices,2*count))){
                list=slot;break;
            }
        }
        if(shift==16)break;
    }
    if(!list)return false;
    if(list->count){
        static unsigned hits;
        if(xr_telemetry_note&&!(hits++&65535u))
            xr_telemetry_note("telemetry=gx2_list hits=%u bytes=%u",hits,list->bytes);
    }else{
        if(GX2GetDisplayListWriteStatus())return false;
        list->tag=key;list->mode=mode;
        memcpy(list->indices,indices,count*2);
        DCFlushRange(list->indices,count*2);
        GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,list->indices,count*2);
        GX2BeginDisplayListEx(list->commands,sizeof list->commands,FALSE);
        GX2DrawIndexedEx(mode,count,GX2_INDEX_TYPE_U16,list->indices,0,1);
        unsigned bytes=GX2EndDisplayList(list->commands);
        if(!bytes||bytes>sizeof list->commands||(bytes&3))return false;
        DCFlushRange(list->commands,bytes);
        list->bytes=bytes;list->count=count;
    }
    GX2CallDisplayList(list->commands,list->bytes);
    return true;
}
static uint32_t le32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint16_t le16(const uint8_t *p){return (uint16_t)(p[0]|(uint16_t)p[1]<<8);}
static bool buffer_create(GX2RBuffer *b,uint32_t count,uint32_t size,GX2RResourceFlags bind){
    b->flags=bind|GX2R_RESOURCE_USAGE_CPU_WRITE|GX2R_RESOURCE_USAGE_GPU_READ|GX2R_RESOURCE_USAGE_FORCE_MEM2;
    b->elemSize=size;b->elemCount=count;
    bool created=GX2RCreateBuffer(b);
    hal_gx2_alloc_note(bind==GX2R_RESOURCE_BIND_INDEX_BUFFER?"indices":"vertices",
                       created?b->buffer:NULL,(size_t)count*size);
    if(!created)return false;
    unsigned align=bind==GX2R_RESOURCE_BIND_INDEX_BUFFER?GX2_INDEX_BUFFER_ALIGNMENT:GX2_VERTEX_BUFFER_ALIGNMENT;
    if(!b->buffer||((uintptr_t)b->buffer&(align-1))){GX2RDestroyBufferEx(b,GX2R_RESOURCE_BIND_NONE);memset(b,0,sizeof *b);return false;}
    return true;
}
/* Flush the CPU mapping before giving it back to GX2R. We perform both
 * cache operations explicitly, so unlock need not repeat either one. */
static void publish_buffer(GX2RBuffer *b,void *mapping){
    unsigned bytes=b->elemSize*b->elemCount;
    DCFlushRange(mapping,bytes);
    GX2RUnlockBufferEx(b,GX2R_RESOURCE_DISABLE_CPU_INVALIDATE|GX2R_RESOURCE_DISABLE_GPU_INVALIDATE);
    GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,b->buffer,bytes);
}
static bool mesh_upload(HalNvMesh *o,const void *verts,size_t bytes,uint32_t vc,
                         const void *indices,size_t ib,uint32_t ic,unsigned is,unsigned stride){
    if(!hal_gx2_owner()||!o||o->vertices.buffer||o->indices.buffer||!verts||!vc||vc>262144||bytes<(size_t)vc*stride||
       (ic&&(!indices||ic>1048576||(is!=2&&is!=4)||ib<(size_t)ic*is)))return false;
    /* Check all index values before GPU allocation. */
    const uint8_t *ix=indices;
    for(uint32_t i=0;i<ic;i++){uint32_t v=is==2?le16(ix+i*2):le32(ix+i*4);if(v>=vc)return false;}
    memset(o,0,sizeof *o);
    if(!buffer_create(&o->vertices,vc,sizeof(HalNvVertex),GX2R_RESOURCE_BIND_VERTEX_BUFFER))goto fail;
    HalNvVertex *v=GX2RLockBufferEx(&o->vertices,GX2R_RESOURCE_BIND_NONE);
    if(!v)goto fail;
    const uint8_t *src=verts;bool valid=true;
    for(uint32_t i=0;i<vc;i++){
        float values[20]={0};
        for(unsigned j=0;j<stride/4;j++){
            uint32_t bits=le32(src+(size_t)i*stride+j*4);memcpy(&values[j],&bits,4);
            if(!isfinite(values[j]))valid=false;
        }
        memcpy(&v[i],values,sizeof *v);
    }
    publish_buffer(&o->vertices,v);
    if(!valid)goto fail;
    if(ic){
        if(!buffer_create(&o->indices,ic,is,GX2R_RESOURCE_BIND_INDEX_BUFFER))goto fail;
        void *p=GX2RLockBufferEx(&o->indices,GX2R_RESOURCE_BIND_NONE);if(!p)goto fail;
        if(is==2){uint16_t *d=p;for(uint32_t i=0;i<ic;i++)d[i]=le16(ix+i*2);}
        else{uint32_t *d=p;for(uint32_t i=0;i<ic;i++)d[i]=le32(ix+i*4);}
        publish_buffer(&o->indices,p);
    }
    o->vertex_count=vc;o->index_count=ic;o->index_size=is;return true;
fail:
    hal_nv2a_mesh_destroy(o);return false;
}
bool hal_nv2a_mesh_upload(HalNvMesh *o,const void *v,size_t b,uint32_t vc,const void *ix,size_t ib,uint32_t ic,unsigned is){return mesh_upload(o,v,b,vc,ix,ib,ic,is,40);}
bool hal_nv2a_mesh_upload_extended(HalNvMesh *o,const void *v,size_t b,uint32_t vc,const void *ix,size_t ib,uint32_t ic,unsigned is){return mesh_upload(o,v,b,vc,ix,ib,ic,is,80);}
void hal_nv2a_mesh_destroy(HalNvMesh *m){
    if(!hal_gx2_owner()||!m)return;
    /* Safe when a queued GPU command still references the resource. */
    if((m->vertices.buffer||m->indices.buffer)&&!hal_gx2_sync())return;
    if(m->vertices.buffer)GX2RDestroyBufferEx(&m->vertices,GX2R_RESOURCE_BIND_NONE);
    if(m->indices.buffer)GX2RDestroyBufferEx(&m->indices,GX2R_RESOURCE_BIND_NONE);
    memset(m,0,sizeof *m);
}
/* NV097 uses a single blend function for RGBA. GX2 has a separate
 * alpha lane; color factors must select the corresponding alpha there. */
static bool blend_factor(uint32_t value,GX2BlendMode *rgb,GX2BlendMode *alpha){
    switch(value){
    case 0: *rgb=*alpha=GX2_BLEND_MODE_ZERO;break;
    case 1: *rgb=*alpha=GX2_BLEND_MODE_ONE;break;
    case 0x300:*rgb=GX2_BLEND_MODE_SRC_COLOR;*alpha=GX2_BLEND_MODE_SRC_ALPHA;break;
    case 0x301:*rgb=GX2_BLEND_MODE_INV_SRC_COLOR;*alpha=GX2_BLEND_MODE_INV_SRC_ALPHA;break;
    case 0x302:*rgb=*alpha=GX2_BLEND_MODE_SRC_ALPHA;break;
    case 0x303:*rgb=*alpha=GX2_BLEND_MODE_INV_SRC_ALPHA;break;
    case 0x304:*rgb=*alpha=GX2_BLEND_MODE_DST_ALPHA;break;
    case 0x305:*rgb=*alpha=GX2_BLEND_MODE_INV_DST_ALPHA;break;
    case 0x306:*rgb=GX2_BLEND_MODE_DST_COLOR;*alpha=GX2_BLEND_MODE_DST_ALPHA;break;
    case 0x307:*rgb=GX2_BLEND_MODE_INV_DST_COLOR;*alpha=GX2_BLEND_MODE_INV_DST_ALPHA;break;
    case 0x308:*rgb=GX2_BLEND_MODE_SRC_ALPHA_SAT;*alpha=GX2_BLEND_MODE_ONE;break;
    case 0x8001:*rgb=GX2_BLEND_MODE_BLEND_FACTOR;*alpha=GX2_BLEND_MODE_CONSTANT_ALPHA;break;
    case 0x8002:*rgb=GX2_BLEND_MODE_INV_BLEND_FACTOR;*alpha=GX2_BLEND_MODE_INV_CONSTANT_ALPHA;break;
    case 0x8003:*rgb=*alpha=GX2_BLEND_MODE_CONSTANT_ALPHA;break;
    case 0x8004:*rgb=*alpha=GX2_BLEND_MODE_INV_CONSTANT_ALPHA;break;
    default:return false;
    }
    return true;
}
bool hal_nv2a_blend_decode(uint32_t src,uint32_t dst,uint32_t equation,uint32_t argb,HalNvBlend *out){
    HalNvBlend b={.constant_argb=argb};
    if(!out||!blend_factor(src,&b.src,&b.src_alpha)||!blend_factor(dst,&b.dst,&b.dst_alpha))return false;
    switch(equation){
    case 0:case 0x8006:b.equation=GX2_BLEND_COMBINE_MODE_ADD;break;
    case 0x800a:b.equation=GX2_BLEND_COMBINE_MODE_SUB;break;
    case 0x800b:b.equation=GX2_BLEND_COMBINE_MODE_REV_SUB;break;
    case 0x8007:b.equation=GX2_BLEND_COMBINE_MODE_MIN;break;
    case 0x8008:b.equation=GX2_BLEND_COMBINE_MODE_MAX;break;
    default:return false;
    }
    /* MIN/MAX compare unscaled components, independent of blend factors. */
    if(equation==0x8007||equation==0x8008)b.src=b.dst=b.src_alpha=b.dst_alpha=GX2_BLEND_MODE_ONE;
    *out=b;return true;
}
static void guest_blend(const HalNvDrawState *s,const HalNvDrawState *previous){
    if(!previous||s->blend!=previous->blend)
        GX2SetColorControl(GX2_LOGIC_OP_COPY,s->blend?1:0,FALSE,TRUE);
    if(!s->blend)return;
    const HalNvBlend *b=&s->blend_state;uint32_t c=b->constant_argb;
    const HalNvBlend *old=previous&&previous->blend?&previous->blend_state:NULL;
    if(!old||old->constant_argb!=c)
        GX2SetBlendConstantColor(((c>>16)&255)/255.f,((c>>8)&255)/255.f,(c&255)/255.f,(c>>24)/255.f);
    if(old&&old->src==b->src&&old->dst==b->dst&&old->equation==b->equation&&
       old->src_alpha==b->src_alpha&&old->dst_alpha==b->dst_alpha)return;
    GX2SetBlendControl(GX2_RENDER_TARGET_0,b->src,b->dst,b->equation,TRUE,b->src_alpha,b->dst_alpha,b->equation);
}
static HalNvUniformIndex pixel_ring,vertex_ring;
void hal_nv2a_uniform_stats(void){
    if(xr_telemetry_note)xr_telemetry_note(
        "telemetry=gx2_uniforms vs_hits=%u vs_uploads=%u ps_hits=%u ps_uploads=%u",
        vertex_ring.hits,vertex_ring.misses,pixel_ring.hits,pixel_ring.misses);
}
static bool pixel_factors(const GX2PixelShader *ps,const float *f){
    static uint32_t slots[2048][128] __attribute__((aligned(GX2_UNIFORM_BLOCK_ALIGNMENT)));
    static unsigned next;
    const GX2UniformBlock *b=GX2GetPixelUniformBlock(ps,"CombinerBlock");
    if(!b||b->size>sizeof slots[0]||b->size<19*16)return false;
    unsigned key=hal_nv2a_bucket(NULL,f);
    unsigned cached=hal_nv2a_uniform_lookup(&pixel_ring,key,NULL,f);
    if(cached){
        GX2SetPixelUniformBlock(b->offset,b->size,slots[cached-1]);
        return true;
    }
    if(next==2048){
        if(!hal_gx2_sync())return false;
        hal_nv2a_uniform_retire(&pixel_ring);next=0;
    }
    uint32_t *dst=slots[next++];
    hal_nv2a_pixel_constants(dst,f,19*4);
    memset(dst+19*4,0,sizeof slots[0]-19*16);
    DCFlushRange(dst,sizeof slots[0]);GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK,dst,sizeof slots[0]);
    hal_nv2a_uniform_publish(&pixel_ring,key,next-1,NULL,f);
    GX2SetPixelUniformBlock(b->offset,b->size,dst);return true;
}
static bool lighting_block(const GX2VertexShader *vs,const float *matrix,const float *params){
    static uint32_t slots[2048][64] __attribute__((aligned(GX2_UNIFORM_BLOCK_ALIGNMENT)));
    static unsigned next;
    const GX2UniformBlock *b=GX2GetVertexUniformBlock(vs,"LightingBlock");
    if(!b||b->size!=sizeof slots[0])return false;
    unsigned key=hal_nv2a_bucket(matrix,params);
    unsigned cached=hal_nv2a_uniform_lookup(&vertex_ring,key,matrix,params);
    if(cached){
        GX2SetVertexUniformBlock(b->offset,256,slots[cached-1]);
        return true;
    }
    if(next==2048){
        if(!hal_gx2_sync())return false;
        hal_nv2a_uniform_retire(&vertex_ring);next=0;
    }
    /* Latte requires little-endian std140 storage (matrix_swap=1).
     * Apply that order to the complete block even on unreadable scanouts. */
    uint32_t *dst=slots[next++];
    hal_nv2a_pixel_constants(dst,matrix,16);
    hal_nv2a_pixel_constants(dst+16,params,48);
    DCFlushRange(dst,256);GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK,dst,256);
    hal_nv2a_uniform_publish(&vertex_ring,key,next-1,matrix,params);
    GX2SetVertexUniformBlock(b->offset,256,dst);return true;
}
bool hal_nv2a_draw(const HalNvMesh *m,const WHBGfxShaderGroup *shader,const HalNvDrawState *s,const float mvp[16]){
    return hal_nv2a_draw_stream(m,shader,s,mvp,0,NULL);
}
bool hal_nv2a_draw_stream(const HalNvMesh *m,const WHBGfxShaderGroup *shader,
                          const HalNvDrawState *s,const float mvp[16],
                          unsigned stride,bool *rebound){
    if(!m||((uintptr_t)m->vertices.buffer&(GX2_VERTEX_BUFFER_ALIGNMENT-1u))||
       (m->index_count&&((uintptr_t)m->indices.buffer&(GX2_INDEX_BUFFER_ALIGNMENT-1u))))return false;
    return hal_nv2a_draw_aligned(m,shader,s,mvp,stride,rebound,false);
}
/* Keep a restricted box only within a private stream pass. Clipped HUD
 * strips often share one box across several shader and texture changes. */
static struct { bool active; HalNvRect box; unsigned w,h,epoch; } pass_box;
void hal_nv2a_end_scissor(void){
    if(!pass_box.active)return;
    if(pass_box.epoch==hal_gx2_binding_epoch())
        GX2SetScissor(0,0,pass_box.w,pass_box.h);
    pass_box.active=false;
}
bool hal_nv2a_draw_aligned(const HalNvMesh *m,const WHBGfxShaderGroup *shader,
                          const HalNvDrawState *s,const float mvp[16],
                          unsigned stride,bool *rebound,bool pass){
    if(!hal_gx2_owner()||!m||!m->vertices.buffer||!shader||!shader->vertexShader||!shader->pixelShader||!s||!mvp||
       (unsigned)s->primitive>HAL_NV_POINTS||(unsigned)s->depth_compare>7||(unsigned)s->alpha_compare>7||
       (m->index_count&&!m->indices.buffer)||
       (s->texture&&(!s->texture->valid||!hal_gx2_surface_aligned(&s->texture->texture.surface)))||
       s->sampler_slot>15)return false;
    if(s->extra_count){
        if(s->extra_count>HAL_GX2_FACE_COUNT)return false;
        for(unsigned i=0;i<s->extra_count;i++){
            const HalGX2Texture *t=s->extra_texture[i];
            if(!t||!t->valid||!hal_gx2_surface_aligned(&t->texture.surface))return false;
        }
    }
    unsigned target_w=0,target_h=0;
    if(s->guest_clip&&(!s->source_w||!s->source_h||!s->clip_w||!s->clip_h||
       s->clip_x>s->source_w||s->clip_w>s->source_w-s->clip_x||
       s->clip_y>s->source_h||s->clip_h>s->source_h-s->clip_y||
       !hal_gx2_target_size(&target_w,&target_h)))return false;
    uint32_t count=m->index_count?m->index_count:m->vertex_count;
    if(s->primitive==HAL_NV_POINTS?(!count||!isfinite(s->point_size)||s->point_size<0):s->primitive==HAL_NV_LINES?(count<2||count%2):(count<3||(s->primitive==HAL_NV_TRIANGLES&&count%3)))return false;
    if(shader->vertexShader->mode!=shader->pixelShader->mode)return false;
    /* Only immutable streamed groups owned by this renderer can reuse
     * bindings. Disarm before any command so all error exits are cold. */
    static struct {
        bool valid;
        unsigned epoch,target_w,target_h;
        HalNvPixelKey pixel;
        HalNvVertexKey vertex;
        GX2ShaderMode mode;
        const WHBGfxShaderGroup *shader;
        const GX2VertexShader *vs;
        const GX2PixelShader *ps;
        HalNvDrawState draw;
    } cache;
    unsigned epoch=hal_gx2_binding_epoch();
    bool stream=stride&&s->guest_blend&&!s->probe_coverage&&!s->probe_state;
    bool retain=pass&&stream&&s->guest_clip;
    if(!retain)hal_nv2a_end_scissor();
    bool reuse=stream&&cache.valid&&cache.epoch==epoch;
    cache.valid=false;
    GX2RBuffer transformed={0};bool clip=hal_gx2_clip_shader(shader->vertexShader);
    /* Kelvin vertices are already homogeneous clip coordinates. A baked
     * seven-attribute shader has no MatrixBlock. Do not silently discard
     * a nonidentity transform supplied by another caller. */
    bool kelvin=s->combiner_factors&&shader->vertexShader->attribVarCount==7&&
        !shader->vertexShader->uniformBlockCount&&!shader->vertexShader->uniformVarCount;
    bool identity=true;
    for(unsigned i=0;i<16;i++)if(mvp[i]!=(i%5==0?1.f:0.f)){identity=false;break;}
    /* The input is already an uploaded HalNvVertex. Reuse it for the
     * identity case rather than allocating and fencing a second copy. */
    const GX2VertexShader *vs=shader->vertexShader;
    if(identity&&vs==identity_source&&identity_variant)vs=identity_variant;
    /* A new mode may change register allocation, so republish both
     * stages. Within a mode compare each immutable binding separately. */
    bool same_mode=reuse&&cache.mode==shader->vertexShader->mode;
    bool same_vs=same_mode&&cache.vs==vs;
    bool same_ps=same_mode&&cache.ps==shader->pixelShader;
    if(!same_mode)GX2SetShaderMode(shader->vertexShader->mode);
    /* Combiner views share an immutable fetch program. Include its
     * register image as well as its address in the identity check. */
    if(!same_mode||!cache.shader||(cache.shader!=shader&&
       memcmp(&cache.shader->fetchShader,&shader->fetchShader,sizeof shader->fetchShader)))
        GX2SetFetchShader(&shader->fetchShader);
    if(!same_vs)GX2SetVertexShader(vs);
    if(!same_ps)GX2SetPixelShader(shader->pixelShader);
    bool transform=clip&&!identity;
    if(kelvin&&!identity)return false;
    if(stride){
        if((stride!=40&&stride!=sizeof(HalNvVertex)&&!(stride==32&&s->lighting))||transform||!rebound||
           m->vertices.elemSize!=1||!m->index_count||m->index_size!=2)return false;
        unsigned capacity=m->vertices.elemCount/stride;
        if(m->vertex_count>capacity)return false;
    }
    if(transform){
        if(!buffer_create(&transformed,m->vertex_count,sizeof(HalNvVertex),GX2R_RESOURCE_BIND_VERTEX_BUFFER))return false;
        HalNvVertex *dest=GX2RLockBufferEx(&transformed,GX2R_RESOURCE_BIND_NONE);
        if(!dest){GX2RDestroyBufferEx(&transformed,GX2R_RESOURCE_BIND_NONE);return false;}
        const HalNvVertex *src=m->vertices.buffer;
        for(unsigned i=0;i<m->vertex_count;i++){dest[i]=src[i];hal_mvp_transform(dest[i].pos,mvp,src[i].pos);}
        publish_buffer(&transformed,dest);
    }else{
        const float *matrix=s->lighting||(!kelvin&&!clip)?mvp:NULL;
        bool upload=stream?hal_nv2a_vertex_update(&cache.vertex,same_vs,matrix,s->lighting):matrix!=NULL;
        if(upload){
            if(s->lighting){
                if(!lighting_block(shader->vertexShader,mvp,s->lighting))return false;
            }else if(!hal_gx2_mvp_bind(shader->vertexShader,"uModelViewProj",mvp))return false;
        }
    }
    /* Match the restored boot draw. Default clip and polygon state come
     * from restore_view. Only change the guest culling and depth controls. */
    const HalNvDrawState *prev=&cache.draw;
    if(!reuse||prev->front_face!=s->front_face||prev->cull_front!=s->cull_front||prev->cull_back!=s->cull_back)
        GX2SetCullOnlyControl(s->front_face,s->cull_front,s->cull_back);
    if(!reuse||prev->depth_test!=s->depth_test||prev->depth_write!=s->depth_write||
       (s->depth_test&&prev->depth_compare!=s->depth_compare))
        GX2SetDepthOnlyControl(s->depth_test,s->depth_write,
            s->depth_test?s->depth_compare:GX2_COMPARE_FUNC_ALWAYS);
    if(!reuse||prev->alpha_test!=s->alpha_test||
       (s->alpha_test&&(prev->alpha_compare!=s->alpha_compare||prev->alpha_ref!=s->alpha_ref)))
        GX2SetAlphaTest(s->alpha_test,s->alpha_test?s->alpha_compare:GX2_COMPARE_FUNC_ALWAYS,
            s->alpha_test?s->alpha_ref:0.f);
    if(!reuse||prev->blend!=s->blend||
       (s->blend&&memcmp(&prev->blend_state,&s->blend_state,sizeof(HalNvBlend)))){
        if(s->guest_blend)guest_blend(s,reuse?prev:NULL);else hal_gx2_blend(s->blend);
    }
    float point_w=s->point_size>0?s->point_size:1.f,point_h=point_w;
    bool viewport=false,scissor=false,channels=false;
    if(s->guest_clip){
        /* Vertices already use full-target NDC. Clip in physical output
         * pixels instead of applying the guest viewport a second time. */
        HalNvRect rect={0,0,target_w,target_h};
        if(s->fit_display&&s->source_w==640&&s->source_h==480 &&
           !(hal_xr_widescreen && hal_xr_widescreen()))
            rect=hal_nv2a_fit_480(target_w,target_h);
        HalNvRect box=hal_nv2a_scissor(s,rect);
        /* Only the previous streamed guest clip guarantees full coverage
         * and RGBA on return. Context restores change the binding epoch. */
        bool restored=reuse&&cache.target_w==target_w&&cache.target_h==target_h;
        viewport=!restored||rect.x||rect.y||rect.w!=target_w||rect.h!=target_h;
        scissor=!restored||box.x||box.y||box.w!=target_w||box.h!=target_h;
        channels=!restored||s->color_keep;
        if(s->primitive==HAL_NV_POINTS){
            point_w=point_w*rect.w/s->source_w;
            point_h=point_h*rect.h/s->source_h;
        }
        if(viewport)GX2SetViewport(rect.x,rect.y,rect.w,rect.h,0,1);
        if(retain){
            bool known=pass_box.active&&pass_box.epoch==epoch;
            bool restricted=box.x||box.y||box.w!=target_w||box.h!=target_h;
            if(known?memcmp(&pass_box.box,&box,sizeof box)!=0:scissor)
                GX2SetScissor(box.x,box.y,box.w,box.h);
            pass_box.active=restricted;
            pass_box.box=box;pass_box.w=target_w;pass_box.h=target_h;pass_box.epoch=epoch;
            scissor=false;
        }else if(scissor)GX2SetScissor(box.x,box.y,box.w,box.h);
    }
    if(channels){
        unsigned mask=0;
        if(!(s->color_keep&0xff0000))mask|=GX2_CHANNEL_MASK_R;
        if(!(s->color_keep&0xff00))mask|=GX2_CHANNEL_MASK_G;
        if(!(s->color_keep&0xff))mask|=GX2_CHANNEL_MASK_B;
        if(!(s->color_keep&0xff000000))mask|=GX2_CHANNEL_MASK_A;
        GX2SetTargetChannelMasks((GX2ChannelMask)mask,0,0,0,0,0,0,0);
    }
    if(s->texture)hal_gx2_texture_bind(s->texture,s->sampler_slot);
    /* An unchanged CombinerBlock is still bound. A hit neither advances
     * the uniform ring nor modifies a slot that Latte might be reading. */
    bool publish=stream?hal_nv2a_pixel_update(&cache.pixel,same_ps,s->combiner_factors)
                       :s->combiner_factors!=NULL;
    if(publish&&!pixel_factors(shader->pixelShader,s->combiner_factors))return false;
    if(s->extra_count){
        unsigned first=s->extra_count==HAL_GX2_FACE_COUNT?HAL_GX2_FACE_FIRST:1;
        for(unsigned i=0;i<s->extra_count;i++){
            hal_gx2_texture_bind(s->extra_texture[i],first+i);
        }
    }
    if(stride)*rebound=hal_gx2_bind_attrib(m->vertices.buffer,m->vertices.elemCount,stride);
    else{
        hal_gx2_reset_attrib_binding();
        const GX2RBuffer *vb=transform?&transformed:&m->vertices;
        GX2SetAttribBuffer(0,vb->elemCount*vb->elemSize,sizeof(HalNvVertex),vb->buffer);
    }
    GX2PrimitiveMode mode=s->primitive==HAL_NV_LINES?GX2_PRIMITIVE_MODE_LINES:s->primitive==HAL_NV_TRIANGLE_STRIP?GX2_PRIMITIVE_MODE_TRIANGLE_STRIP:GX2_PRIMITIVE_MODE_TRIANGLES;
    if(s->primitive==HAL_NV_POINTS){
        mode=GX2_PRIMITIVE_MODE_POINTS;
        GX2SetPointSize(fmaxf(1.f,point_w),fmaxf(1.f,point_h));
    }
    /* On timeout the GPU still owns every bound allocation. */
    if(s->probe_state&&!hal_gx2_probe_draw_state())return false;
    if(s->probe_coverage)GX2SetColorControl(GX2_LOGIC_OP_SET,0,FALSE,TRUE);
    if(m->index_count){
        if(!(stream&&stride==32&&m->index_size==2&&s->depth_test&&!s->blend&&
             (mode==GX2_PRIMITIVE_MODE_TRIANGLE_STRIP||mode==GX2_PRIMITIVE_MODE_TRIANGLES)&&
             sector_list(mode,count,m->indices.buffer)))
            GX2DrawIndexedEx(mode,count,m->index_size==2?GX2_INDEX_TYPE_U16:GX2_INDEX_TYPE_U32,m->indices.buffer,0,1);
    }
    else GX2DrawEx(mode,count,0,1);
    if(s->probe_coverage)GX2SetColorControl(GX2_LOGIC_OP_COPY,0,FALSE,TRUE);
    if(viewport)GX2SetViewport(0,0,target_w,target_h,0,1);
    if(scissor)GX2SetScissor(0,0,target_w,target_h);
    if(channels)GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA,0,0,0,0,0,0,0);
    if(stream){
        cache.target_w=target_w;cache.target_h=target_h;
        cache.epoch=epoch;cache.mode=shader->vertexShader->mode;cache.shader=shader;cache.vs=vs;cache.ps=shader->pixelShader;
        memcpy(&cache.draw,s,offsetof(HalNvDrawState,texture));
        cache.valid=true;
    }
    if(transform){if(!hal_gx2_sync())return false;GX2RDestroyBufferEx(&transformed,GX2R_RESOURCE_BIND_NONE);}
    return true;
}
void hal_nv2a_clear(HalView view,bool color,bool depth,const float c[4],float d){
    (void)view;hal_gx2_clear_active(color,depth,c,d);
}
bool hal_nv2a_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,void *ctx){
    return hal_gx2_frame(plan,draw,overlay,ctx);
}
