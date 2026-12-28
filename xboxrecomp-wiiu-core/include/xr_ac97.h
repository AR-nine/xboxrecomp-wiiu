#ifndef XR_AC97_H
#define XR_AC97_H
#include "xr_cafe_platform.h"
#include <stdint.h>
typedef struct XrAc97 XrAc97;
typedef int (*XrAc97Submit)(const int16_t *,int);
XrAc97 *xr_ac97_create(XrMemory *,XrAc97Submit);
void xr_ac97_destroy(XrAc97 *);
void xr_ac97_step(XrAc97 *,unsigned frames);
void xr_ac97_tick(XrAc97 *);
bool xr_ac97_irq_pending(XrMemory *);
#endif
