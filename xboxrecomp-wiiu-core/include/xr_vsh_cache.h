#pragma once
#include <stdbool.h>
#include "nv2a_vsh_cpu.h"
typedef struct XrVshProgram XrVshProgram;
/* Borrowed by one draw under the PFIFO lock. */
const XrVshProgram *xr_vsh_prepare(const uint32_t words[][4],unsigned start);
void xr_vsh_eval(const XrVshProgram *plan,float constants[][4],const float input[][4],Nv2aVshOut *out);

typedef struct {
    float rows[4][4],scale[4],offset[4],uv_add[2],fog_max;
    bool color,uv,fog;
} XrMatrixPlan;
bool xr_vsh_lower(const XrVshProgram *,const float c[][4],XrMatrixPlan *);
