#ifndef XR_DEVICE_SYNC_H
#define XR_DEVICE_SYNC_H
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
struct XrCondWaiter;
typedef struct {OSMutex lock;struct XrCondWaiter *first,*last;} XrDeviceCond;
void xr_device_cond_init(XrDeviceCond *c);
/* Caller holds external mutex on entry; returned with mutex held. Predicate
 * must be checked in a loop. NULL timeout = infinite, 0 = immediate. */
bool xr_device_cond_wait(XrDeviceCond *c,OSMutex *external,const uint32_t *milliseconds);
void xr_device_cond_signal(XrDeviceCond *c,bool all);
#ifdef __cplusplus
}
#endif
#endif
