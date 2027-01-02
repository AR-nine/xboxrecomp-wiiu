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
#include "kelvin_rear_gsh.h"
#include "kelvin_rear_alpha_gsh.h"
#include "kelvin_yuv420_gsh.h"
#include <stddef.h>
#include <string.h>
#include <gx2/event.h>
#include <gx2/utils.h>
#include <gx2/mem.h>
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

static bool load_programs(WHBGfxShaderGroup *s,const uint8_t *data){
    bool legacy_vs,legacy_ps;
    s->vertexShader=load_stage(data,true,&legacy_vs);
    if(!s->vertexShader)return false;
    s->pixelShader=load_stage(data,false,&legacy_ps);
    if(!s->pixelShader){release_group(s);return false;}
    /* The legacy pair can stall Latte even after CF normalization. Replace
     * both stages before creating the fetch layout. The normal matrix
     * binding supplies identity for vertices already in clip space. */
    if(data==bridge_gsh&&legacy_vs&&legacy_ps){
        release_group(s);
        hal_gx2_stage("shader.clip_replaced_by_scene");
        return load_programs(s,scene_matrix_data);
    }
    if(legacy_vs)hal_gx2_stage("shader.clip_exports_normalized");
    if(legacy_ps)hal_gx2_stage("shader.clip_pixel_normalized");
    return true;
}

static bool init_fetch_order(WHBGfxShaderGroup *s,GX2EndianSwapMode order){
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
    for(unsigned i=0;i<s->numAttributes;i++)s->attributes[i].endianSwap=order;
    GX2InitFetchShaderEx(&s->fetchShader,code,s->numAttributes,s->attributes,type,mode);
    if(s->fetchShader.program!=code||s->fetchShader.size!=bytes)return false;
    DCFlushRange(code,capacity);
    GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,code,capacity);
    return true;
}
static bool init_fetch(WHBGfxShaderGroup *s){
    return init_fetch_order(s,GX2_ENDIAN_SWAP_8_IN_32);
}
/* Keep the packed CMP bytes in guest order. The fetch stage handles the
 * source colour order once per draw without rewriting each vertex. */
bool hal_xr_guest_fetch_load(WHBGfxShaderGroup *s,unsigned variant){
    if(variant>=8)return false;
    unsigned layout=variant>>1;
    bool rgba=variant&1;
    const unsigned color[]={16,12,12,16},normal[]={20,24,16,12},uv[]={24,16,20,20};
    if(!hal_gx2_owner()||!s)return false;
    memset(s,0,sizeof *s);
    if(!load_programs(s,kelvin_stream_matrix_data))return false;
    const GX2UniformBlock *b=GX2GetVertexUniformBlock(s->vertexShader,"LightingBlock");
    if(!b||b->size!=256||s->vertexShader->mode!=GX2_SHADER_MODE_UNIFORM_BLOCK||
       !WHBGfxInitShaderAttribute(s,"aPosition",0,0,GX2_ATTRIB_FORMAT_FLOAT_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aColor",0,color[layout],GX2_ATTRIB_FORMAT_UNORM_8_8_8_8)||
       !WHBGfxInitShaderAttribute(s,"aCMP",0,normal[layout],GX2_ATTRIB_FORMAT_UNORM_8_8_8_8)||
       !WHBGfxInitShaderAttribute(s,"aUV",0,uv[layout],GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aFog",0,layout?28:12,GX2_ATTRIB_FORMAT_UNORM_8_8_8_8))goto fail;
    s->attributes[1].mask=rgba?GX2_COMP_MAP(0,1,2,3):GX2_COMP_MAP(2,1,0,3);
    s->attributes[2].mask=GX2_COMP_MAP(0,1,2,3);
    if(init_fetch_order(s,GX2_ENDIAN_SWAP_NONE))return true;
fail:
    release_group(s);
    return false;
}
bool hal_xr_stream32_load(WHBGfxShaderGroup *s){
    return hal_xr_guest_fetch_load(s,0);
}
bool hal_xr_stream32_rgba_load(WHBGfxShaderGroup *s){
    return hal_xr_guest_fetch_load(s,1);
}
static bool load_basic(WHBGfxShaderGroup *s,const uint8_t *data){
    if(!hal_gx2_owner()||!s)return false;
    memset(s,0,sizeof *s);
    if(!load_programs(s,data))return false;
    bool clip=hal_gx2_clip_shader(s->vertexShader);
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
bool hal_xr_scene_matrix(const GX2VertexShader *source){
    enum { offset=1024, size=192 };
    _Static_assert(sizeof scene_matrix_data>=offset+size,"scene GFD payload");
    return source&&source->program&&source->size==size&&
        source->mode==GX2_SHADER_MODE_UNIFORM_BLOCK&&source->uniformBlockCount==1&&
        source->attribVarCount==3&&!memcmp(source->program,scene_matrix_data+offset,size);
}
const GX2VertexShader *hal_xr_identity_variant(const GX2VertexShader *source){
    /* Only the bundled CafeGLSL scene program has this exact export layout.
     * Its ALU writes R0 and scratch registers, leaving position R1 intact.
     * Change POS0's source GPR alone, preserving CALL_FS, ALU, EOP and PS. */
    static GX2VertexShader variant;
    static uint8_t code[256] __attribute__((aligned(GX2_SHADER_PROGRAM_ALIGNMENT)));
    enum { pos=16 };
    if(!hal_gx2_owner()||!hal_xr_scene_matrix(source)||
       memcmp((const uint8_t *)source->program+pos,"\x3c\x20\x00\xc0\x88\x06\x00\x94",8))return NULL;
    if(!code[pos]){
        memcpy(code,source->program,source->size);
        code[pos+1]|=0x80; /* little-endian SQ_CF_ALLOC_EXPORT_WORD0.RW_GPR bit 15 */
        DCFlushRange(code,sizeof code);
        GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,code,sizeof code);
    }
    variant=*source;
    variant.program=code;
    memset(&variant.gx2rBuffer,0,sizeof variant.gx2rBuffer);
    return &variant;
}
/* Private coverage control. Export (0,0,0,1) independently of the
 * fetched position and the matrix. Keep the scene CF and both varyings. */
const GX2VertexShader *hal_xr_center_variant(const GX2VertexShader *source){
    static GX2VertexShader point;
    static uint8_t code[256] __attribute__((aligned(GX2_SHADER_PROGRAM_ALIGNMENT)));
    if(!hal_xr_identity_variant(source))return NULL;
    if(!code[16]){
        memcpy(code,source->program,source->size);
        /* SQ_CF_ALLOC_EXPORT_WORD1 selectors 4,4,4,5 in bits 0..11. */
        code[20]=0x24;code[21]=(code[21]&0xf0)|0x0b;
        DCFlushRange(code,sizeof code);
        GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,code,sizeof code);
    }
    point=*source;point.program=code;
    memset(&point.gx2rBuffer,0,sizeof point.gx2rBuffer);
    return &point;
}

/* Use WHB's GFD metadata and fetch generator without the custom semantic
 * mask or endian overrides. Only WHBGfxFreeShaderGroup owns these stages. */
bool hal_xr_whb_scene(WHBGfxShaderGroup *s){
    if(!s||!hal_gx2_owner())return false;
    memset(s,0,sizeof *s);
    if(!WHBGfxLoadGFDShaderGroup(s,0,scene_matrix_data))return false;
    if(!WHBGfxInitShaderAttribute(s,"aPosition",0,offsetof(HalNvVertex,pos),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV",0,offsetof(HalNvVertex,uv),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aColor",0,offsetof(HalNvVertex,color),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitFetchShader(s)||!aligned_program(s->vertexShader->program)||
       !aligned_program(s->pixelShader->program)||!aligned_program(s->fetchShader.program)){
        WHBGfxFreeShaderGroup(s);memset(s,0,sizeof *s);return false;
    }
    return true;
}
bool hal_xr_yuv_shader_load(WHBGfxShaderGroup *s){return load_basic(s,kelvin_yuv420_gsh);}
bool hal_xr_shader_load(WHBGfxShaderGroup *s){return load_basic(s,bridge_gsh);}
static bool load_extended(WHBGfxShaderGroup *s,unsigned variant,bool lighting,bool skin,const uint8_t *custom){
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
        kelvin_gloss_gsh,kelvin_factor_gsh,kelvin_mist_gsh,kelvin_haze_gsh,kelvin_veil_gsh,kelvin_sunlit_gsh,kelvin_opaque_rgb_gsh,kelvin_bump_gsh,kelvin_crossfade_gsh,kelvin_streak_gsh,kelvin_lacquer_gsh,kelvin_flare_gsh,kelvin_modulate2_gsh,kelvin_bright2_gsh,kelvin_rear_gsh,kelvin_rear_alpha_gsh};
    if(variant>sizeof shaders/sizeof *shaders||
       !load_programs(s,custom?custom:skin?kelvin_skin_matrix_data:variant?shaders[variant-1]:(lighting?kelvin_lighting_matrix_data:kelvin_matrix_matrix_data)))return false;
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
    return variant&&load_extended(s,variant,false,false,NULL);
}
bool hal_xr_skin_load(WHBGfxShaderGroup *s){
    if(!load_extended(s,0,false,true,NULL))return false;
    const GX2UniformBlock *b=GX2GetVertexUniformBlock(s->vertexShader,"LightingBlock");
    if(!b||b->size!=256||s->vertexShader->mode!=GX2_SHADER_MODE_UNIFORM_BLOCK){
        release_group(s);return false;
    }
    return true;
}
bool hal_xr_lighting_load(WHBGfxShaderGroup *s){
    return load_extended(s,0,true,false,NULL);
}
bool hal_xr_matrix_load(WHBGfxShaderGroup *s,bool extended){
    return extended?load_extended(s,0,false,false,NULL):load_basic(s,scene_matrix_data);
}

bool hal_xr_raster_load(WHBGfxShaderGroup *s,bool extended){
    if(!(extended?load_extended(s,0,false,false,kelvin_raster_ext_matrix_data):
                  load_basic(s,kelvin_raster_matrix_data)))return false;
    const GX2UniformBlock *block=GX2GetVertexUniformBlock(s->vertexShader,"LightingBlock");
    if(!block||block->size!=256||s->vertexShader->mode!=GX2_SHADER_MODE_UNIFORM_BLOCK){
        release_group(s);return false;
    }
    return true;
}
