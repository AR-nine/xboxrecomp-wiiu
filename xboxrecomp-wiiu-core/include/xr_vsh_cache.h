#pragma once
#include "nv2a_vsh_cpu.h"
typedef struct XrVshProgram XrVshProgram;
/* Borrowed by one draw under the PFIFO lock. */
const XrVshProgram *xr_vsh_prepare(const uint32_t words[][4],unsigned start);
void xr_vsh_eval(const XrVshProgram *plan,float constants[][4],const float input[][4],Nv2aVshOut *out);
