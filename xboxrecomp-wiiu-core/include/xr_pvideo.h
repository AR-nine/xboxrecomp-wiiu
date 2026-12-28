#ifndef XR_PVIDEO_H
#define XR_PVIDEO_H
#include "xr_nv2a_port.h"
/* Successful sink takes ownership of packed RGBA bytes; on failure the core frees them.
 * Callback runs in the device tick, must not call back into NV2A or wait on GX2. */
typedef bool (*XrPvideoSink)(void *,uint8_t *,unsigned,unsigned,unsigned,unsigned);
void xr_pvideo_set_sink(NV2AState *,XrPvideoSink,void *);
#endif
