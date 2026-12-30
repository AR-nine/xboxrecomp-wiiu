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
#include <coreinit/cache.h>
static bool publish(const char *tag,void *p,uint32_t n){
    hal_gx2_alloc_note(tag,p,n);
    if(!p||!n||((uintptr_t)p&(GX2_SHADER_PROGRAM_ALIGNMENT-1)))return false;
    DCFlushRange(p,n);
    GX2Invalidate(GX2_INVALIDATE_MODE_SHADER,p,n);return true;
}
static bool publish_group(WHBGfxShaderGroup *s){
    return publish("shader_vertex",s->vertexShader->program,s->vertexShader->size)&&
           publish("shader_pixel",s->pixelShader->program,s->pixelShader->size)&&
           publish("shader_fetch",s->fetchShader.program,s->fetchShader.size);
}
static bool load_basic(WHBGfxShaderGroup *s,const uint8_t *data){
    if(!hal_gx2_owner()||!s)return false;
    memset(s,0,sizeof *s);
    if(!WHBGfxLoadGFDShaderGroup(s,0,data))return false;
    hal_gx2_fix_vertex_semantics(s->vertexShader);bool clip=hal_gx2_clip_shader(s->vertexShader);
    /* GFD has already allocated a private shader program. Normalize it
     * before publish_group flushes it and invalidates the shader cache. */
    if(clip&&hal_gx2_normalize_clip_exports(s->vertexShader->program,s->vertexShader->size))
        hal_gx2_stage("shader.clip_exports_normalized");
    if(s->vertexShader->mode!=s->pixelShader->mode||
       !WHBGfxInitShaderAttribute(s,"aPosition",0,offsetof(HalNvVertex,pos),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,clip?"aTexCoord":"aUV",0,offsetof(HalNvVertex,uv),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,clip?"aColour":"aColor",0,offsetof(HalNvVertex,color),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitFetchShader(s)||
       !publish_group(s)){WHBGfxFreeShaderGroup(s);memset(s,0,sizeof *s);return false;}
    return true;
}
void hal_xr_shader_free(WHBGfxShaderGroup *s){if(s&&hal_gx2_owner()&&hal_gx2_sync()){WHBGfxFreeShaderGroup(s);memset(s,0,sizeof *s);}}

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
       !WHBGfxLoadGFDShaderGroup(s,0,variant?shaders[variant-1]:(lighting?kelvin_lighting_matrix_data:kelvin_matrix_matrix_data)))return false;
    hal_gx2_fix_vertex_semantics(s->vertexShader);
    if(s->vertexShader->mode!=s->pixelShader->mode||
       !WHBGfxInitShaderAttribute(s,"aPosition",0,offsetof(HalNvVertex,pos),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aColor",0,offsetof(HalNvVertex,color),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aSecondary",0,offsetof(HalNvVertex,secondary),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV0",0,offsetof(HalNvVertex,uv),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV1",0,offsetof(HalNvVertex,uv_extra[0]),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV2",0,offsetof(HalNvVertex,uv_extra[1]),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,"aUV3",0,offsetof(HalNvVertex,uv_extra[2]),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitFetchShader(s)||
       !publish_group(s)){
        WHBGfxFreeShaderGroup(s);memset(s,0,sizeof *s);return false;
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
