#ifndef HAL_GX2_WIIU_H
#define HAL_GX2_WIIU_H
#include "hal/display_state.h"
#include <stdint.h>
#include <stddef.h>
#include <gx2/surface.h>

/* The command stream uses the executable length. Only the allocation
 * and CPU/GPU cache maintenance include the final partial block. */
static inline uint32_t hal_gx2_program_capacity(uint32_t bytes){
    const uint32_t mask=GX2_SHADER_PROGRAM_ALIGNMENT-1u;
    return bytes<=UINT32_MAX-mask?(bytes+mask)&~mask:0;
}
static inline bool hal_gx2_surface_aligned(const GX2Surface *s){
    if(!s||!s->image||!s->imageSize||!s->alignment||(s->alignment&(s->alignment-1)))return false;
    uintptr_t mask=s->alignment-1;
    return !((uintptr_t)s->image&mask)&&
        (s->mipLevels<=1||(s->mipmaps&&s->mipmapSize&&!((uintptr_t)s->mipmaps&mask)));
}
typedef void (*HalDrawView)(HalView view, void *context);
typedef void (*HalDrawOverlay)(void *context);

typedef struct {unsigned tag,free_bytes,largest;} HalGX2HeapInfo;
/* Query only during setup. UINT32_MAX denotes an unavailable measurement. */
HalGX2HeapInfo hal_gx2_heap_info(bool mem2);
unsigned hal_gx2_heap_budget(void);
/* Only the numeric address is logged. Storage may still be uninitialized. */
#if defined(__GNUC__) && __GNUC__ >= 10
__attribute__((access(none,2)))
#endif
void hal_gx2_alloc_note(const char *tag,const void *ptr,size_t bytes);
bool hal_gx2_init(void);
typedef struct {unsigned valid,left,right;} HalGX2Triangle;
bool hal_gx2_boot_triangle(HalGX2Triangle out[2]);
void hal_gx2_shutdown(void);
/* Only the CPU1 thread that initialized GX2 may issue graphics calls. */
bool hal_gx2_owner(void);
unsigned hal_gx2_rejected_calls(void);
unsigned hal_gx2_frames(void);
/* Only reuse a fenced auxiliary image from the immediately preceding
 * frame. WHB still copies it to the next scan buffer and swaps both. */
bool hal_gx2_frame_retain(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,
                          void *context,const void *drc_image);
unsigned hal_gx2_fault_code(void);
bool hal_gx2_healthy(void);
bool hal_gx2_sync(void);
bool hal_gx2_sync_at(const char *phase);
bool hal_gx2_probe_draw_state(void);
void hal_gx2_stage(const char *name);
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
/* Only after a successful frame fence covering all uses of this surface. */
void hal_gx2_offscreen_destroy_retired(HalGX2Offscreen *target);
void hal_gx2_clear_active(bool color,bool depth,const float rgba[4],float z);
/* Renders each physical display separately. Callback may issue GX2 draws
 * within the active WHB context. Overlay is called only in single mode. */
bool hal_gx2_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,
                   void *context);
#endif
