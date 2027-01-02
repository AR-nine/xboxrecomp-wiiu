#pragma once
#include <stdbool.h>
#include "nv2a_vsh_cpu.h"
typedef struct XrVshProgram XrVshProgram;
/* Borrowed by one draw under the PFIFO lock. */
const XrVshProgram *xr_vsh_prepare(const uint32_t words[][4],unsigned start);
unsigned xr_vsh_inputs(const XrVshProgram *plan);
void xr_vsh_eval(const XrVshProgram *plan,float constants[][4],const float input[][4],Nv2aVshOut *out);

typedef struct {
    float rows[4][4],scale[4],offset[4],uv_add[2],fog_max;
    enum { XR_LIGHT_NONE, XR_LIGHT_CUBE, XR_LIGHT_DIRECTIONAL,
           XR_LIGHT_DIFFUSE, XR_LIGHT_SCROLL, XR_LIGHT_CONSTANT } light;
    float effects[9][4]; /* world rows, light rows, eye and coefficients */
    float uv1_scale,uv1_offset;
    bool color,uv,fog,project_uv1;
    bool skinned,full_specular,twice;
    unsigned char bone[6];
} XrMatrixPlan;
/* Reflection directions are sensitive to CMP reconstruction and rounding
 * at cube seams. Preserve the CPU D0/T1 calculation and the GX2 clip rows. */
static inline bool xr_vsh_cube_exact(uint32_t shader,bool blend,bool alpha_test){
    return shader==0x61&&(blend||alpha_test);
}
static inline bool xr_vsh_stream_allowed(const XrMatrixPlan *plan, uint32_t shader_prog) {
    return shader_prog != 0x61 && !plan->skinned && plan->light != XR_LIGHT_CUBE &&
           plan->light != XR_LIGHT_SCROLL;
}
/* The compact VS never reads the fourth specular light row outside
 * cubemap mode. Use it to convey the planar offset/scale and color
 * operation, avoiding a second walk over the packed vertex buffer. */
static inline void xr_vsh_stream_modifiers(const XrMatrixPlan *m,float params[12][4]){
    if(m->light==XR_LIGHT_CUBE||m->skinned)return;
    params[6][0]=m->project_uv1?m->uv1_offset:0.f;
    params[6][1]=m->project_uv1?m->uv1_scale:0.f;
    params[6][2]=m->project_uv1?1.f:0.f;
    params[6][3]=m->full_specular?2.f:m->twice?1.f:0.f;
}
bool xr_vsh_lower(const XrVshProgram *,const float c[][4],XrMatrixPlan *);
/* Evaluate a recognized lighting family, preserving the NV2A D0 and T1
 * outputs independently of clip position. */
static inline bool xr_vsh_extended(const XrMatrixPlan *m){
    return m->skinned||m->light==XR_LIGHT_CUBE||m->light>=XR_LIGHT_DIFFUSE;
}
bool xr_vsh_effect_pack(const XrMatrixPlan *,const float input[][4],const float *fog,uint32_t dst[20]);
bool xr_vsh_skin_pack(const XrMatrixPlan *,const float c[][4],const float input[][4],uint32_t dst[20]);
void xr_vsh_light(const XrMatrixPlan *,const float input[][4],float d0[4],float t1[3]);
void xr_vsh_light_reference(const XrMatrixPlan *,const float input[][4],float d0[4],float t1[3]);
float xr_vsh_fog(const XrMatrixPlan *,const float position[4],uint32_t mode,float p0,float p1);
