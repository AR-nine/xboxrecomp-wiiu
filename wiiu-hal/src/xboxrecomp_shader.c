#include "hal/xboxrecomp_adapter.h"
#include "hal/gx2_clip_exports.h"
#include "bridge_gsh.h"
#include "xr_matrix_shaders.h"
#include "kelvin_four_gsh.h"
#include "kelvin_composite_gsh.h"
#include "kelvin_dual_gsh.h"
#include "kelvin_threshold_gsh.h"
#include "kelvin_tint_gsh.h"
#include "kelvin_reduce_gsh.h"
#include "kelvin_spec_gsh.h"
#include "kelvin_filter_gsh.h"
#include "kelvin_untextured_gsh.h"
#include "kelvin_resolve_gsh.h"
#include "kelvin_reflection_gsh.h"
#include "kelvin_diffuse_gsh.h"
#include "kelvin_gloss_gsh.h"
#include "kelvin_factor_gsh.h"
#include "kelvin_mist_gsh.h"
#include "kelvin_haze_gsh.h"
#include "kelvin_veil_gsh.h"
#include "kelvin_sunlit_gsh.h"
#include "kelvin_opaque_rgb_gsh.h"
#include "kelvin_bump_gsh.h"
#include "kelvin_crossfade_gsh.h"
#include "kelvin_streak_gsh.h"
#include "kelvin_lacquer_gsh.h"
#include "kelvin_flare_gsh.h"
#include "kelvin_modulate2_gsh.h"
#include "kelvin_bright2_gsh.h"
#include <stddef.h>
#include <string.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/utils.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <gfd.h>
#include <gx2r/buffer.h>

static bool aligned_program(const void *p){
    return p&&!((uintptr_t)p&(GX2_SHADER_PROGRAM_ALIGNMENT-1u));
}

/* Preserve the GFD header's relocated data and the logical program size.
 * Decode into a separate, zero-filled GX2R allocation. GFD overwrites
 * the descriptor, so install its buffer only after relocation. */
static void *load_stage(const uint8_t *data,bool vertex,bool *legacy){
    *legacy=false;
    uint32_t header=vertex?GFDGetVertexShaderHeaderSize(0,data):GFDGetPixelShaderHeaderSize(0,data);
    uint32_t bytes=vertex?GFDGetVertexShaderProgramSize(0,data):GFDGetPixelShaderProgramSize(0,data);
    uint32_t capacity=hal_gx2_program_capacity(bytes);
    if(!capacity||header<(vertex?sizeof(GX2VertexShader):sizeof(GX2PixelShader)))return NULL;
    void *desc=MEMAllocFromDefaultHeapEx(header,64);
    if(!desc)return NULL;
    GX2RBuffer b={.flags=GX2R_RESOURCE_BIND_SHADER_PROGRAM|GX2R_RESOURCE_USAGE_CPU_READ|
        GX2R_RESOURCE_USAGE_CPU_WRITE|GX2R_RESOURCE_USAGE_GPU_READ|GX2R_RESOURCE_USAGE_FORCE_MEM2,
        .elemSize=capacity,.elemCount=1};
    bool created=GX2RCreateBuffer(&b);
    hal_gx2_alloc_note(vertex?"shader_vertex":"shader_pixel",created?b.buffer:NULL,capacity);
    if(!created||!aligned_program(b.buffer))goto fail;
    void *code=GX2RLockBufferEx(&b,GX2R_RESOURCE_BIND_NONE);
    if(!code)goto fail;
    memset(code,0,capacity);
    bool ok;
    if(vertex){
        GX2VertexShader *vs=desc;
        ok=GFDGetVertexShader(vs,code,0,data)&&vs->size==bytes;
        if(ok){
            hal_gx2_fix_vertex_semantics(vs);
            *legacy=hal_gx2_clip_shader(vs)&&hal_gx2_normalize_clip_exports(code,bytes);
        }
    }else{
        GX2PixelShader *ps=desc;
        ok=GFDGetPixelShader(ps,code,0,data)&&ps->size==bytes;
        *legacy=ok&&hal_gx2_normalize_clip_pixel(code,bytes);
    }
    DCFlushRange(code,capacity);
    GX2RUnlockBufferEx(&b,GX2R_RESOURCE_DISABLE_CPU_INVALIDATE|GX2R_RESOURCE_DISABLE_GPU_INVALIDATE);
    if(!ok)goto fail;
    GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,b.buffer,capacity);
    if(vertex){
        GX2VertexShader *vs=desc;
        vs->program=b.buffer;vs->gx2rBuffer=b;
    }else{
        GX2PixelShader *ps=desc;
        ps->program=b.buffer;ps->gx2rBuffer=b;
    }
    return desc;
fail:
    if(created)GX2RDestroyBufferEx(&b,GX2R_RESOURCE_BIND_NONE);
    MEMFreeToDefaultHeap(desc);
    return NULL;
}

static void release_group(WHBGfxShaderGroup *s){
    if(s->fetchShaderProgram)MEMFreeToDefaultHeap(s->fetchShaderProgram);
    if(s->pixelShader){
        GX2RDestroyBufferEx(&s->pixelShader->gx2rBuffer,GX2R_RESOURCE_BIND_NONE);
        MEMFreeToDefaultHeap(s->pixelShader);
    }
    if(s->vertexShader){
        GX2RDestroyBufferEx(&s->vertexShader->gx2rBuffer,GX2R_RESOURCE_BIND_NONE);
        MEMFreeToDefaultHeap(s->vertexShader);
    }
    memset(s,0,sizeof *s);
}

/* Specialize the bundled scene pair only. Inputs r1/r2/r3 are already
 * clip XYZW, UV and RGBA. Keep the scene PS parameter slots and pass W
 * unchanged. Standalone matrix and lighting groups retain their ALU. */
static bool direct_scene(WHBGfxShaderGroup *s){
    GX2VertexShader *vs=s->vertexShader;
    GX2PixelShader *ps=s->pixelShader;
    static const uint32_t cf[]={
        0,0x89800000,                 /* CALL_FS */
        0xc001c001,0x93800688,        /* PARAM1 = r3.xyzw */
        0xc0014000,0x94000fc8,        /* PARAM0 = r2.xy__ */
        0xc000a03c,0x94200688         /* POS0 = r1.xyzw, DONE + EOP */
    };
    if(vs->size!=192||ps->size!=80||vs->attribVarCount!=3||
       vs->uniformBlockCount!=1||ps->uniformBlockCount)return false;
    GX2RBuffer *b=&vs->gx2rBuffer;
    uint32_t *code=GX2RLockBufferEx(b,GX2R_RESOURCE_BIND_NONE);
    if(!code)return false;
    memset(code,0,b->elemSize);
    for(unsigned i=0;i<sizeof cf/sizeof *cf;i++)code[i]=__builtin_bswap32(cf[i]);
    DCFlushRange(code,b->elemSize);
    GX2RUnlockBufferEx(b,GX2R_RESOURCE_DISABLE_CPU_INVALIDATE|GX2R_RESOURCE_DISABLE_GPU_INVALIDATE);
    GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,b->buffer,b->elemSize);
    vs->size=sizeof cf;
    vs->uniformBlockCount=vs->uniformVarCount=0;
    vs->uniformBlocks=NULL;vs->uniformVars=NULL;
    vs->mode=ps->mode=GX2_SHADER_MODE_UNIFORM_REGISTER;
    hal_gx2_stage("shader.scene_direct_xyzw");
    return true;
}

static bool load_programs(WHBGfxShaderGroup *s,const uint8_t *data){
    bool legacy_vs,legacy_ps;
    s->vertexShader=load_stage(data,true,&legacy_vs);
    if(!s->vertexShader)return false;
    s->pixelShader=load_stage(data,false,&legacy_ps);
    if(!s->pixelShader){release_group(s);return false;}
    /* The legacy pair can stall Latte even after CF normalization. Replace
     * both stages before creating the fetch layout. */
    if(data==bridge_gsh&&legacy_vs&&legacy_ps){
        release_group(s);
        hal_gx2_stage("shader.clip_replaced_by_scene");
        if(!load_programs(s,scene_matrix_data))return false;
        if(direct_scene(s))return true;
        release_group(s);return false;
    }
    if(data==bridge_gsh&&sizeof bridge_gsh==sizeof scene_matrix_data&&
       !memcmp(data,scene_matrix_data,sizeof scene_matrix_data)&&!direct_scene(s)){
        release_group(s);return false;
    }
    if(legacy_vs)hal_gx2_stage("shader.clip_exports_normalized");
    if(legacy_ps)hal_gx2_stage("shader.clip_pixel_normalized");
    return true;
}

static bool init_fetch(WHBGfxShaderGroup *s){
    const GX2FetchShaderType type=GX2_FETCH_SHADER_TESSELLATION_NONE;
    const GX2TessellationMode mode=GX2_TESSELLATION_MODE_DISCRETE;
    if(!s->numAttributes||s->numAttributes>sizeof s->attributes/sizeof *s->attributes)return false;
    uint32_t bytes=GX2CalcFetchShaderSizeEx(s->numAttributes,type,mode);
    uint32_t capacity=hal_gx2_program_capacity(bytes);
    if(!capacity)return false;
    void *code=MEMAllocFromDefaultHeapEx(capacity,GX2_SHADER_PROGRAM_ALIGNMENT);
    s->fetchShaderProgram=code;
    hal_gx2_alloc_note("shader_fetch",code,capacity);
    if(!aligned_program(code))return false;
    memset(code,0,capacity);
    /* The adapter stores native Espresso float words for all streams. */
    for(unsigned i=0;i<s->numAttributes;i++){
        GX2AttribStream *v=&s->attributes[i];
        v->endianSwap=GX2_ENDIAN_SWAP_8_IN_32;
        v->mask=v->format==GX2_ATTRIB_FORMAT_FLOAT_32_32?
            GX2_COMP_MAP(0,1,4,5):GX2_COMP_MAP(0,1,2,3);
    }
    GX2InitFetchShaderEx(&s->fetchShader,code,s->numAttributes,s->attributes,type,mode);
    if(s->fetchShader.program!=code||s->fetchShader.size!=bytes)return false;
    DCFlushRange(code,capacity);
    GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,code,capacity);
    return true;
}
static bool load_basic(WHBGfxShaderGroup *s,const uint8_t *data){
    if(!hal_gx2_owner()||!s)return false;
    memset(s,0,sizeof *s);
    if(!load_programs(s,data))return false;
    bool clip=false;
    for(unsigned i=0;i<s->vertexShader->attribVarCount;i++){
        const char *name=s->vertexShader->attribVars[i].name;
        if(name&&!strcmp(name,"aTexCoord"))clip=true;
    }
    if(s->vertexShader->mode!=s->pixelShader->mode||
       !WHBGfxInitShaderAttribute(s,"aPosition",0,offsetof(HalNvVertex,pos),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,clip?"aTexCoord":"aUV",0,offsetof(HalNvVertex,uv),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,clip?"aColour":"aColor",0,offsetof(HalNvVertex,color),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !init_fetch(s)){release_group(s);return false;}
    return true;
}
void hal_xr_shader_free(WHBGfxShaderGroup *s){if(s&&hal_gx2_owner()&&hal_gx2_sync()){release_group(s);}}

bool hal_xr_projected_load(WHBGfxShaderGroup *s){
    return load_basic(s,kelvin_projected_matrix_data);
}
bool hal_xr_shader_load(WHBGfxShaderGroup *s){return load_basic(s,bridge_gsh);}
static bool load_extended(WHBGfxShaderGroup *s,unsigned variant,bool lighting){
    if(!hal_gx2_owner()||!s)return false;
    memset(s,0,sizeof *s);
    static const uint8_t *const shaders[]={kelvin_four_gsh,
        kelvin_composite_gsh,
        kelvin_dual_gsh,
        kelvin_threshold_gsh,
        kelvin_tint_gsh,
        kelvin_reduce_gsh,
        kelvin_spec_gsh,
        kelvin_filter_gsh,
        kelvin_untextured_gsh,
        kelvin_resolve_gsh,
        kelvin_reflection_gsh,
        kelvin_diffuse_gsh,
        kelvin_gloss_gsh,kelvin_factor_gsh,kelvin_mist_gsh,kelvin_haze_gsh,kelvin_veil_gsh,kelvin_sunlit_gsh,kelvin_opaque_rgb_gsh,kelvin_bump_gsh,kelvin_crossfade_gsh,kelvin_streak_gsh,kelvin_lacquer_gsh,kelvin_flare_gsh,kelvin_modulate2_gsh,kelvin_bright2_gsh};
    if(variant>sizeof shaders/sizeof *shaders||
       !load_programs(s,variant?shaders[variant-1]:(lighting?kelvin_lighting_matrix_data:kelvin_matrix_matrix_data)))return false;
    if(s->vertexShader->mode!=s->pixelShader->mode||
       !WHBGfxInitShaderAttribute(s,"aPosition",0,offsetof(HalNvVertex,pos),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aColor",0,offsetof(HalNvVertex,color),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aSecondary",0,offsetof(HalNvVertex,secondary),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV0",0,offsetof(HalNvVertex,uv),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV1",0,offsetof(HalNvVertex,uv_extra[0]),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV2",0,offsetof(HalNvVertex,uv_extra[1]),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV3",0,offsetof(HalNvVertex,uv_extra[2]),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !init_fetch(s)){
        release_group(s);return false;
    }
    return true;
}

bool hal_xr_four_shader_load(WHBGfxShaderGroup *s,unsigned variant){
    return variant&&load_extended(s,variant,false);
}
bool hal_xr_lighting_load(WHBGfxShaderGroup *s){
    return load_extended(s,0,true);
}
bool hal_xr_matrix_load(WHBGfxShaderGroup *s,bool extended){
    return extended?load_extended(s,0,false):load_basic(s,scene_matrix_data);
}
