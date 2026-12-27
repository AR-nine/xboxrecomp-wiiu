#include <whb/gfx.h>
#include "hal/gx2_wiiu.h"

bool hal_gx2_init(void) { return WHBGfxInit()!=0; }
void hal_gx2_shutdown(void) { WHBGfxShutdown(); }

void hal_gx2_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,
                   void *ctx) {
    WHBGfxBeginRender();
    WHBGfxBeginRenderTV();
    WHBGfxClearColor(0,0,0,1);
    if(draw) draw(plan.tv_view,ctx);
    WHBGfxFinishRenderTV();
    WHBGfxBeginRenderDRC();
    WHBGfxClearColor(0,0,0,1);
    if(draw) draw(plan.drc_view,ctx);
    if(plan.drc_view==HAL_VIEW_AUXILIARY && plan.overlay && overlay) overlay(ctx);
    WHBGfxFinishRenderDRC();
    WHBGfxFinishRender();
}

