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
    float effects[12][4]; /* LightingBlock after the clip matrix */
    float uv1_scale,uv1_offset;
    bool color,uv,fog,project_uv1,gpu_effects;
} XrMatrixPlan;
bool xr_vsh_lower(const XrVshProgram *,const float c[][4],XrMatrixPlan *);
/* Evaluate a recognized lighting family, preserving the NV2A D0 and T1
 * outputs independently of clip position. */
void xr_vsh_light(const XrMatrixPlan *,const float input[][4],float d0[4],float t1[3]);
