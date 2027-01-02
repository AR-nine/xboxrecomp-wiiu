#ifndef XR_OHCI_H
#define XR_OHCI_H
#include "xr_cafe_platform.h"
typedef struct XrOhci XrOhci;
/* Input callback fills a 20-byte XID report. False yields a neutral report.
 * Called under controller lock; must not call back into guest USB. */
typedef bool (*XrXidInput)(void *context,uint8_t report[20]);
XrOhci *xr_ohci_create(XrMemory *m);
bool xr_ohci_attach_gamepad(XrOhci *o,XrXidInput input,void *context);
bool xr_ohci_attach_second(XrOhci *,XrXidInput,void *);
bool xr_ohci_hotplug_second(XrOhci *,XrXidInput,void *);
void xr_ohci_destroy(XrOhci *o);
void xr_ohci_tick(XrOhci *o);
bool xr_ohci_irq_pending(XrMemory *m,unsigned vector);
#endif
