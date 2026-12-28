#ifndef HAL_PVIDEO_H
#define HAL_PVIDEO_H
#include <stdbool.h>
#include <stdint.h>
/* Ownership transfers only on true. Pixels are RGBA8, tightly packed. */
bool hal_xr_pvideo_submit(void *,uint8_t *,unsigned,unsigned,unsigned,unsigned);
unsigned hal_xr_pvideo_frames(void);
#endif
