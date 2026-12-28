#ifndef XR_OHCI_H
#define XR_OHCI_H
#include "xr_cafe_platform.h"
typedef struct XrOhci XrOhci;
/* Both MCPX controllers, initially with no attached USB device. */
XrOhci *xr_ohci_create(XrMemory *m);
void xr_ohci_destroy(XrOhci *o);
bool xr_ohci_irq_pending(XrMemory *m,unsigned vector);
#endif
