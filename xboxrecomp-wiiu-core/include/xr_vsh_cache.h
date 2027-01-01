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
    enum { XR_LIGHT_NONE, XR_LIGHT_CUBE, XR_LIGHT_DIRECTIONAL } light;
    float effects[9][4]; /* world rows, light rows, eye and coefficients */
    float uv1_scale,uv1_offset;
    bool color,uv,fog,project_uv1;
} XrMatrixPlan;
/* Reflection directions are sensitive to CMP reconstruction and rounding
 * at cube seams. Preserve the CPU D0/T1 calculation and the GX2 clip rows. */
static inline bool xr_vsh_stream_allowed(const XrMatrixPlan *plan, uint32_t shader_prog) {
    return shader_prog != 0x61 && plan->light != XR_LIGHT_CUBE && !plan->project_uv1;
}
bool xr_vsh_lower(const XrVshProgram *,const float c[][4],XrMatrixPlan *);
/* Evaluate a recognized lighting family, preserving the NV2A D0 and T1
 * outputs independently of clip position. */
void xr_vsh_light(const XrMatrixPlan *,const float input[][4],float d0[4],float t1[3]);
float xr_vsh_fog(const XrMatrixPlan *,const float position[4],uint32_t mode,float p0,float p1);
