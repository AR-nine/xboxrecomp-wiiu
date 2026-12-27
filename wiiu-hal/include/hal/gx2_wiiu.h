#ifndef HAL_GX2_WIIU_H
#define HAL_GX2_WIIU_H
#include "hal/display_state.h"
typedef void (*HalDrawView)(HalView view, void *context);
typedef void (*HalDrawOverlay)(void *context);

bool hal_gx2_init(void);
void hal_gx2_shutdown(void);
/* Renders each physical display separately. Callback may issue GX2 draws
 * within the active WHB context. Overlay is called only in single mode. */
void hal_gx2_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,
                   void *context);
#endif
