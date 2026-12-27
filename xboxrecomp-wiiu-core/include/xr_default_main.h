#ifndef XR_DEFAULT_MAIN_H
#define XR_DEFAULT_MAIN_H
#include "xr_xbe_loader.h"
#include "hal/input_wiiu.h"
#include "hal/gx2_wiiu.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Mandatory explicit application contract for the optional CafeOS starter.
 * The caller supplies independently compiled native callbacks. No x86 code
 * execution or automatic inference of a generated dispatch table. */
typedef struct {
    const char *app_relative; /* relative to the mounted SD, e.g. wiiu/apps/example */
    const char *xbe_path;     /* guest VFS path, e.g. D:\\default.xbe */
    unsigned function_capacity,viewport_width,viewport_height;
    bool (*register_functions)(const XrXbeImage *,XrIcallTable *);
    /* Main/graphics owner thread callbacks. Synchronize any shared data. */
    HalMode (*mode)(void *context);
    void (*input)(const HalInputSnapshot *,HalFramePlan,HalTouchEvent,void *context);
    HalDrawView draw_extra;
    HalDrawOverlay overlay;
    void *context;
} XrDefaultProgram;
extern const XrDefaultProgram xr_default_program;
/* Cooperative shutdown: called by guest callbacks on the guest thread.
 * Programs must return promptly on stop, with their own worker threads joined. */
bool xr_default_stop_requested(void);
#ifdef __cplusplus
}
#endif
#endif
