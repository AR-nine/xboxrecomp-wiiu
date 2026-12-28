#ifndef XR_APU_MMIO_H
#define XR_APU_MMIO_H
#include "xr_cafe_platform.h"
typedef struct XrApuMmio XrApuMmio;
XrApuMmio *xr_apu_mmio_create(XrMemory *m);
void xr_apu_mmio_destroy(XrApuMmio *a);
#endif
