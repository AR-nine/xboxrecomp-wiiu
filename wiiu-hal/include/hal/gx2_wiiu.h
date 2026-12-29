#ifndef HAL_GX2_WIIU_H
#define HAL_GX2_WIIU_H
#include "hal/display_state.h"
#include <stdint.h>
#include <gx2/surface.h>
typedef void (*HalDrawView)(HalView view, void *context);
typedef void (*HalDrawOverlay)(void *context);

bool hal_gx2_init(void);
void hal_gx2_shutdown(void);
/* Only the CPU1 thread that initialized GX2 may issue graphics calls. */
bool hal_gx2_owner(void);
unsigned hal_gx2_rejected_calls(void);
unsigned hal_gx2_frames(void);
unsigned hal_gx2_fault_code(void);
bool hal_gx2_healthy(void);
bool hal_gx2_sync(void);
typedef struct {uint32_t width,height,samples,changed,nonblack,nonuniform,hash;} HalGX2Probe;
/* Owner thread, active view, diagnostic only. Sample a linear GPU copy. */
bool hal_gx2_probe(HalGX2Probe *probe);
bool hal_gx2_target_size(unsigned *w,unsigned *h);
/* Owner-thread offscreen resources. Bind only during an active view. */
typedef struct {GX2ColorBuffer color;GX2DepthBuffer depth;bool valid;} HalGX2Offscreen;
bool hal_gx2_offscreen_create(HalGX2Offscreen *target,unsigned width,unsigned height,GX2SurfaceFormat format);
bool hal_gx2_active_snapshot(HalGX2Offscreen *target);
bool hal_gx2_view_snapshot(HalGX2Offscreen *target);
bool hal_gx2_offscreen_bind(HalGX2Offscreen *target);
bool hal_gx2_offscreen_restore(void);
bool hal_gx2_offscreen_sample(HalGX2Offscreen *target);
void hal_gx2_offscreen_destroy(HalGX2Offscreen *target);
void hal_gx2_clear_active(bool color,bool depth,const float rgba[4],float z);
/* Renders each physical display separately. Callback may issue GX2 draws
 * within the active WHB context. Overlay is called only in single mode. */
bool hal_gx2_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,
                   void *context);
#endif
