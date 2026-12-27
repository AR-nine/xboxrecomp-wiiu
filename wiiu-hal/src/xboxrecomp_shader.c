#include "hal/xboxrecomp_adapter.h"
#include "bridge_gsh.h"
#include <stddef.h>
#include <string.h>
#include <gx2/event.h>
bool hal_xr_shader_load(WHBGfxShaderGroup *s){
    if(!s)return false;
    memset(s,0,sizeof *s);
    if(!WHBGfxLoadGFDShaderGroup(s,0,bridge_gsh))return false;
    hal_gx2_fix_vertex_semantics(s->vertexShader);bool clip=hal_gx2_clip_shader(s->vertexShader);
    if(s->vertexShader->mode!=s->pixelShader->mode||
       !WHBGfxInitShaderAttribute(s,"aPosition",0,offsetof(HalNvVertex,pos),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitShaderAttribute(s,clip?"aTexCoord":"aUV",0,offsetof(HalNvVertex,uv),GX2_ATTRIB_FORMAT_FLOAT_32_32)||
       !WHBGfxInitShaderAttribute(s,clip?"aColour":"aColor",0,offsetof(HalNvVertex,color),GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32)||
       !WHBGfxInitFetchShader(s)){WHBGfxFreeShaderGroup(s);memset(s,0,sizeof *s);return false;}
    return true;
}
void hal_xr_shader_free(WHBGfxShaderGroup *s){if(s){GX2DrawDone();WHBGfxFreeShaderGroup(s);memset(s,0,sizeof *s);}}
