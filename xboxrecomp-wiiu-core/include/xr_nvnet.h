#ifndef XR_NVNET_H
#define XR_NVNET_H
#include "xr_cafe_platform.h"
typedef struct XrNvNet XrNvNet;
/* Offline MCPX Ethernet: no host network access or packet DMA. */
XrNvNet *xr_nvnet_create(XrMemory *memory);
void xr_nvnet_destroy(XrNvNet *net);
#endif
