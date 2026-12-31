#pragma once
#include "hal/nv2a_gx2.h"
/* Private entry point for the producer's aligned MeshRun views.
 * External meshes must enter via hal_nv2a_draw_stream. */
bool hal_nv2a_draw_aligned(const HalNvMesh *,const WHBGfxShaderGroup *,
                          const HalNvDrawState *,const float mvp[16],
                          unsigned stride,bool *rebound);
