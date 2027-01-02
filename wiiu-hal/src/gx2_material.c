#include "hal/gx2_material.h"
#include "hal/gx2_wiiu.h"
#include <gx2/mem.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <coreinit/cache.h>
#include <coreinit/time.h>
static uint64_t flush_ticks;
uint64_t hal_gx2_flush_ticks(void){return flush_ticks;}

/* Only for retired, CPU-owned, tightly packed linear RGBA surfaces.
 * The descriptor may swizzle BGRA but the source bytes are already final. */
bool hal_gx2_refresh_linear(HalGX2Texture *t,const void *src,size_t bytes){
    if(!t||!t->valid||t->borrowed||!src||!hal_gx2_owner())return false;
    GX2Surface *s=&t->texture.surface;
    if(!s->image||s->mipLevels!=1||s->tileMode!=GX2_TILE_MODE_LINEAR_ALIGNED||
       s->format!=GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8||s->width!=s->pitch||
       bytes!=4ull*s->pitch*s->height||bytes>s->imageSize)return false;
    memcpy(s->image,src,bytes);
    OSTime start=OSGetSystemTime();
    DCFlushRange(s->image,bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE,s->image,bytes);
    flush_ticks+=OSGetSystemTime()-start;
    hal_gx2_reset_texture_bindings();
    return true;
}
#include <gx2/registers.h>
#include <gx2/utils.h>
#include <gx2r/surface.h>
#include <string.h>
#include <math.h>

/* Exported by gx2 and present in wut's import archive, missing from this
 * installed wut header. Pitch is in block units for BC formats. */
extern uint32_t GX2GetSurfaceMipPitch(GX2Surface *surface,uint32_t level);
static bool expand_bc;
static HalPreparedBC prepared_bc;
void hal_gx2_set_bc_provider(HalPreparedBC provider){prepared_bc=provider;}
static const uint8_t *prepared_level(const HalTexMipLevel *m){
    const HalTexImage *src=&m->image;
    HalTexLayout l;
    if(!prepared_bc||m->morton||src->format<HAL_TEX_BC1||
       !hal_tex_layout(src->format,src->width,src->height,&l)||
       (src->row_bytes&&src->row_bytes!=l.row_bytes)||
       l.rows>src->length/l.row_bytes)return NULL;
    size_t bytes=0;
    const uint8_t *raw=prepared_bc(src,&bytes);
    return raw&&bytes==4ull*src->width*src->height?raw:NULL;
}
void hal_gx2_expand_bc_uploads(bool enable){expand_bc=enable;}
bool hal_gx2_texture_create_mips(HalGX2Texture *out,const HalTexMipLevel *levels,unsigned count,bool filter){
    if(!hal_gx2_owner()||!out||out->valid||!levels||!count||count>13)return false;
    const HalTexImage *src=&levels[0].image;
    HalTexLayout l;
    if(!hal_tex_layout(src->format,src->width,src->height,&l))return false;
    GX2SurfaceFormat fmt;
    switch(src->format){
        case HAL_TEX_BGRA8:case HAL_TEX_RGBA8:fmt=GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;break;
        case HAL_TEX_BC1:fmt=GX2_SURFACE_FORMAT_UNORM_BC1;break;
        case HAL_TEX_BC2:fmt=GX2_SURFACE_FORMAT_UNORM_BC2;break;
        case HAL_TEX_BC3:fmt=GX2_SURFACE_FORMAT_UNORM_BC3;break;
        default:return false;
    }
    unsigned w=src->width,h=src->height;
    for(unsigned i=0;i<count;i++){
        const HalTexImage *m=&levels[i].image;
        if(m->width!=w||m->height!=h||m->format!=src->format||!m->data)return false;
        if(i+1<count&&w==1&&h==1)return false;
        w=w>1?w/2:1;h=h>1?h/2:1;
    }
    const uint8_t *base=prepared_level(levels);
    const bool decode=base||(expand_bc&&src->format>=HAL_TEX_BC1);
    if(decode)fmt=GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    memset(out,0,sizeof *out);
    GX2Surface *s=&out->texture.surface;
    s->dim=GX2_SURFACE_DIM_TEXTURE_2D;s->width=src->width;s->height=src->height;
    s->depth=1;s->mipLevels=count;s->aa=GX2_AA_MODE1X;s->format=fmt;
    s->tileMode=GX2_TILE_MODE_LINEAR_ALIGNED;
    bool created=GX2RCreateSurface(s,GX2R_RESOURCE_BIND_TEXTURE|GX2R_RESOURCE_USAGE_CPU_WRITE|GX2R_RESOURCE_USAGE_GPU_READ|GX2R_RESOURCE_USAGE_FORCE_MEM2);
    if(!created&&!s->imageSize)GX2CalcSurfaceSizeAndAlignment(s);
    hal_gx2_alloc_note("texture",created?s->image:NULL,s->imageSize);
    if(count>1)hal_gx2_alloc_note("texture_mips",created?s->mipmaps:NULL,s->mipmapSize);
    if(!created)return false;
    out->valid=true;
    if(!s->image||(count>1&&!s->mipmaps)||s->mipLevels!=count||!hal_gx2_surface_aligned(s))goto fail;
    /* Packed single-level uploads overwrite every byte. Preserve zeroed
     * padding for tiles, partial rows and aligned tails. */
    if(decode||count!=1||s->pitch!=l.columns||l.rows!=s->imageSize/l.row_bytes||s->imageSize%l.row_bytes)
        memset(s->image,0,s->imageSize);
    if(count>1)memset(s->mipmaps,0,s->mipmapSize);
    for(unsigned i=0;i<count;i++){
        const HalTexImage *m=&levels[i].image;
        if(!hal_tex_layout(decode?HAL_TEX_RGBA8:m->format,m->width,m->height,&l))goto fail;
        uint8_t *target=s->image;size_t available=s->imageSize;
        uint32_t pitch=i?GX2GetSurfaceMipPitch(s,i):s->pitch;
        if(i){
            /* Level 1 starts at mipmaps; subsequent offsets are relative to it. */
            size_t offset=i==1?0:s->mipLevelOffset[i-1];
            size_t end=i+1<count?s->mipLevelOffset[i]:s->mipmapSize;
            if(offset>=end||end>s->mipmapSize)goto fail;
            target=(uint8_t *)s->mipmaps+offset;available=end-offset;
        }
        if(!pitch||pitch>SIZE_MAX/l.bytes_per_unit)goto fail;
        size_t row_bytes=(size_t)pitch*l.bytes_per_unit;
        const uint8_t *rgba=i?(decode?prepared_level(levels+i):NULL):base;
        if(rgba){
            HalTexImage ready={HAL_TEX_RGBA8,m->width,m->height,rgba,l.row_bytes*l.rows,l.row_bytes};
            if(!hal_tex_copy_linear(&ready,target,available,row_bytes))goto fail;
            out->prepared_levels++;
            continue;
        }
        bool ok=decode?(!levels[i].morton&&hal_tex_expand_bc(m,target,available,row_bytes)):
                levels[i].morton?hal_tex_copy_morton(m,target,available,row_bytes):
                                hal_tex_copy_linear(m,target,available,row_bytes);
        if(!ok)goto fail;
    }
    /* Publish only the two CPU-written allocations, including pitch padding.
     * GPU-written offscreen views use their own color-to-texture barrier. */
    OSTime flush_start=OSGetSystemTime();
    DCFlushRange(s->image,s->imageSize);
    if(count>1)DCFlushRange(s->mipmaps,s->mipmapSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE,s->image,s->imageSize);
    if(count>1)GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE,s->mipmaps,s->mipmapSize);
    flush_ticks+=OSGetSystemTime()-flush_start;
    out->texture.viewNumMips=count;out->texture.viewNumSlices=1;
    out->texture.compMap=GX2_COMP_MAP(0,1,2,3);
    GX2InitTextureRegs(&out->texture);
    GX2InitSampler(&out->sampler,GX2_TEX_CLAMP_MODE_WRAP,filter?GX2_TEX_XY_FILTER_MODE_LINEAR:GX2_TEX_XY_FILTER_MODE_POINT);
    GX2InitSamplerZMFilter(&out->sampler,GX2_TEX_Z_FILTER_MODE_NONE,count>1?(filter?GX2_TEX_MIP_FILTER_MODE_LINEAR:GX2_TEX_MIP_FILTER_MODE_POINT):GX2_TEX_MIP_FILTER_MODE_NONE);
    GX2InitSamplerLOD(&out->sampler,0,(float)(count-1),0);
    return true;
fail:
    hal_gx2_texture_destroy(out);return false;
}
bool hal_gx2_texture_create(HalGX2Texture *out,const HalTexImage *src,bool filter){
    if(!src)return false;
    HalTexMipLevel level={*src,false};return hal_gx2_texture_create_mips(out,&level,1,filter);
}
bool hal_gx2_offscreen_texture(HalGX2Offscreen *target,HalGX2Texture *view,bool filtered){
    if(!view||view->valid||!hal_gx2_offscreen_sample(target))return false;
    memset(view,0,sizeof *view);
    view->texture.surface=target->color.surface;
    view->texture.viewNumMips=1;view->texture.viewNumSlices=1;
    view->texture.compMap=target->color.surface.format==GX2_SURFACE_FORMAT_UNORM_R5_G6_B5?GX2_COMP_MAP(0,1,2,5):GX2_COMP_MAP(0,1,2,3);GX2InitTextureRegs(&view->texture);
    GX2InitSampler(&view->sampler,GX2_TEX_CLAMP_MODE_CLAMP,filtered?GX2_TEX_XY_FILTER_MODE_LINEAR:GX2_TEX_XY_FILTER_MODE_POINT);
    view->valid=true;view->borrowed=true;return true;
}
/* Cache descriptors, not stack addresses. Borrowed views and samplers
 * may be rewritten in place. Context restores invalidate every slot. */
static struct {bool valid;GX2Texture image;GX2Sampler sampler;} last_bound_tex[HAL_GX2_FACE_FIRST+HAL_GX2_FACE_COUNT];
/* Only the GX2 owner touches slot zero. A context restore invalidates
 * this descriptor even if the underlying MEM2 allocation is unchanged. */
static struct {const void *base;unsigned bytes,stride;} attrib;
void hal_gx2_reset_attrib_binding(void){attrib.base=NULL;}
bool hal_gx2_bind_attrib(const void *base,unsigned bytes,unsigned stride){
    if(attrib.base==base&&attrib.bytes==bytes&&attrib.stride==stride)return false;
    GX2SetAttribBuffer(0,bytes,stride,base);
    attrib.base=base;attrib.bytes=bytes;attrib.stride=stride;
    return true;
}
static unsigned binding_epoch,cube_epoch;
unsigned hal_gx2_cube_epoch(void){return cube_epoch;}
unsigned hal_gx2_binding_epoch(void){return binding_epoch;}
void hal_gx2_reset_texture_bindings(void){
    ++binding_epoch;
    ++cube_epoch;
    hal_gx2_reset_attrib_binding();
    for(unsigned i=0;i<HAL_GX2_FACE_FIRST+HAL_GX2_FACE_COUNT;i++)last_bound_tex[i].valid=false;
}
/* Six 2D resources implement one cube. A write to an existing MEM2
 * address leaves the descriptor byte-identical. In that case force the
 * entire group to bind again before the next draw, including samplers. */
bool hal_gx2_prepare_cube(const HalGX2Texture faces[6],bool rewritten){
    for(unsigned i=0;i<6&&!rewritten;i++){
        unsigned slot=HAL_GX2_FACE_FIRST+i;
        rewritten=!last_bound_tex[slot].valid||
            memcmp(&last_bound_tex[slot].image,&faces[i].texture,sizeof(GX2Texture))||
            memcmp(&last_bound_tex[slot].sampler,&faces[i].sampler,sizeof(GX2Sampler));
    }
    if(!rewritten)return false;
    ++cube_epoch;
    for(unsigned i=0;i<6;i++){
        /* Borrowed faces have already crossed COLOR_BUFFER -> TEXTURE
         * via hal_gx2_offscreen_sample in this draw's ordered stream. */
        const GX2Surface *s=&faces[i].texture.surface;
        if(!faces[i].borrowed)GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE,s->image,s->imageSize);
        last_bound_tex[HAL_GX2_FACE_FIRST+i].valid=false;
    }
    return true;
}
void hal_gx2_texture_bind(const HalGX2Texture *t,unsigned unit){
    if(!hal_gx2_owner()||!t||!t->valid)return;
    if(unit>=HAL_GX2_FACE_FIRST+HAL_GX2_FACE_COUNT){GX2SetPixelTexture(&t->texture,unit);GX2SetPixelSampler(&t->sampler,unit);return;}
    bool image=!last_bound_tex[unit].valid||memcmp(&last_bound_tex[unit].image,&t->texture,sizeof t->texture);
    bool sampler=!last_bound_tex[unit].valid||memcmp(&last_bound_tex[unit].sampler,&t->sampler,sizeof t->sampler);
    if(!image&&!sampler)return;
    if(unit>=HAL_GX2_FACE_FIRST)++cube_epoch;
    if(image){
        GX2SetPixelTexture(&t->texture,unit);
        last_bound_tex[unit].image=t->texture;
    }
    if(sampler){
        GX2SetPixelSampler(&t->sampler,unit);
        last_bound_tex[unit].sampler=t->sampler;
    }
    last_bound_tex[unit].valid=true;
}
void hal_gx2_texture_destroy(HalGX2Texture *t){
    if(!hal_gx2_owner())return;
    if(t&&t->valid&&!t->borrowed){if(!hal_gx2_sync())return;GX2RDestroySurfaceEx(&t->texture.surface,GX2R_RESOURCE_BIND_NONE);}
    if(t)memset(t,0,sizeof *t);
}
void hal_gx2_blend(bool enabled){
    if(!hal_gx2_owner())return;
    GX2SetColorControl(GX2_LOGIC_OP_COPY,enabled?1:0,FALSE,TRUE);
    if(enabled)GX2SetBlendControl(GX2_RENDER_TARGET_0,GX2_BLEND_MODE_SRC_ALPHA,GX2_BLEND_MODE_INV_SRC_ALPHA,
        GX2_BLEND_COMBINE_MODE_ADD,TRUE,GX2_BLEND_MODE_ONE,GX2_BLEND_MODE_INV_SRC_ALPHA,GX2_BLEND_COMBINE_MODE_ADD);
}
void hal_mvp_identity(float m[16]){
    memset(m,0,16*sizeof *m);m[0]=m[5]=m[10]=m[15]=1;
}
void hal_mvp_camera(float m[16],SceneCamera c,float aspect){
    float sy=sinf(c.yaw),cy=cosf(c.yaw),sp=sinf(c.pitch),cp=cosf(c.pitch),f=1/tanf(c.fov*.5f);
    float right[4]={cy,0,-sy,0},up[4]={-sy*sp,cp,-cy*sp,0},forward[4]={sy*cp,sp,cy*cp,0};
    right[3]=-(right[0]*c.pos.x+right[1]*c.pos.y+right[2]*c.pos.z);
    up[3]=-(up[0]*c.pos.x+up[1]*c.pos.y+up[2]*c.pos.z);
    forward[3]=-(forward[0]*c.pos.x+forward[1]*c.pos.y+forward[2]*c.pos.z);
    const float n=.25f,far=80.0f,a=far/(far-n);
    for(unsigned i=0;i<4;i++){
        m[i*4]=right[i]*f/aspect;
        m[i*4+1]=up[i]*f;
        m[i*4+2]=forward[i]*a-(i==3?n*a:0);
        m[i*4+3]=forward[i];
    }
}
static const GX2VertexShader *swap_matrix;
void hal_gx2_matrix_swap_shader(const GX2VertexShader *shader){swap_matrix=shader;}
void hal_gx2_pack_mvp(const GX2VertexShader *s,void *dst,const float m[16]){
    if(s!=swap_matrix||!s){memcpy(dst,m,64);return;}
    for(unsigned j=0;j<16;j++){
        uint32_t bits;memcpy(&bits,m+j,4);
        bits=__builtin_bswap32(bits);memcpy((uint8_t *)dst+j*4,&bits,4);
    }
}
bool hal_gx2_mvp_bind(const GX2VertexShader *s,const char *name,const float m[16]){
    if(!hal_gx2_owner()||!s||!name||!m)return false;
    if(s->mode==GX2_SHADER_MODE_UNIFORM_BLOCK){
        /* MatrixBlock is the explicit std140 interface of scene.vert. Each
         * draw retains unique storage until the GX2 command stream is done. */
        static float slots[2048][64] __attribute__((aligned(GX2_UNIFORM_BLOCK_ALIGNMENT)));
        static unsigned next;
        if(strcmp(name,"uModelViewProj"))return false;
        for(unsigned i=0;i<s->uniformBlockCount;i++){
            const GX2UniformBlock *b=&s->uniformBlocks[i];
            if(!b->name||strcmp(b->name,"MatrixBlock")||b->size!=64)continue;
            if(next==2048){if(!hal_gx2_sync())return false;next=0;}
            float *dst=slots[next++];
            hal_gx2_pack_mvp(s,dst,m);
            DCFlushRange(dst,64);GX2Invalidate(GX2_INVALIDATE_MODE_UNIFORM_BLOCK,dst,64);
            GX2SetVertexUniformBlock(b->offset,b->size,dst);return true;
        }
        return false;
    }
    if(s->mode!=GX2_SHADER_MODE_UNIFORM_REGISTER)return false;
    for(unsigned i=0;i<s->uniformVarCount;i++){
        const GX2UniformVar *u=&s->uniformVars[i];
        if(u->name&&!strcmp(u->name,name)&&u->type==GX2_SHADER_VAR_TYPE_FLOAT4X4&&u->count==1&&u->block==-1){
            GX2SetVertexUniformReg(u->offset,16,m);return true;
        }
    }
    return false;
}

/* CafeGLSL v0.2.0 emits all semantic slots marked clear, even though
 * the reflection declares live input slots. Match GX2's active-slot mask. */
void hal_gx2_fix_vertex_semantics(GX2VertexShader *s){
    if(!s||s->regs.sq_vtx_semantic_clear!=UINT32_MAX||!s->regs.num_sq_vtx_semantic||s->regs.num_sq_vtx_semantic>32)return;
    uint32_t active=0;for(unsigned i=0;i<s->regs.num_sq_vtx_semantic;i++)if(s->regs.sq_vtx_semantic[i]!=0xff)active|=UINT32_C(1)<<i;
    s->regs.sq_vtx_semantic_clear=~active;
}
bool hal_gx2_clip_shader(const GX2VertexShader *s){
    if(!s||s->uniformBlockCount||s->uniformVarCount||s->attribVarCount!=3)return false;
    bool uv=false,col=false,pos=false;for(unsigned i=0;i<s->attribVarCount;i++){const char *n=s->attribVars[i].name;if(!n)continue;uv|=!strcmp(n,"aTexCoord");col|=!strcmp(n,"aColour");pos|=!strcmp(n,"aPosition");}return uv&&col&&pos;
}
void hal_mvp_transform(float out[4],const float m[16],const float p[4]){float q[4];for(unsigned i=0;i<4;i++)q[i]=m[i]*p[0]+m[4+i]*p[1]+m[8+i]*p[2]+m[12+i]*p[3];memcpy(out,q,sizeof q);}
