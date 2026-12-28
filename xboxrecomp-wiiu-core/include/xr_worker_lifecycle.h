#ifndef XR_WORKER_LIFECYCLE_H
#define XR_WORKER_LIFECYCLE_H
#include <stdbool.h>
/* Natural root exit: wait for the dynamic family, permitting descendants
 * to create children. Explicit quiesce remains the cancellation path. */
bool xr_recomp_drain_workers(bool (*stop)(void));
#endif
