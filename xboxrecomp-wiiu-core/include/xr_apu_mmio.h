#ifndef XR_APU_MMIO_H
#define XR_APU_MMIO_H
#include "xr_cafe_platform.h"
typedef struct XrApuMmio XrApuMmio;
XrApuMmio *xr_apu_mmio_create(XrMemory *m);
/* Scheduled audio periods, not completed DSP instructions. */
typedef struct {uint64_t vp_frames,gp_periods,ep_periods,gp_commands;uint32_t gp_reset,ep_reset;} XrApuClock;
void xr_apu_tick(XrApuMmio *a);
bool xr_apu_clock(XrApuMmio *a,XrApuClock *out);
void xr_apu_mmio_destroy(XrApuMmio *a);
#endif
