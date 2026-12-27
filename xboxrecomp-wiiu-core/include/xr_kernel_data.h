#ifndef XR_KERNEL_DATA_H
#define XR_KERNEL_DATA_H
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Data region is reserved from XBE images and page allocators. Data thunks
 * point to guest virtual addresses, not host pointers or callable tokens. */
void xr_kernel_data_init(XrMemory *memory);
uint32_t xr_kernel_data_address(const XrMemory *memory,unsigned ordinal);
/* Configure only externally provisioned bytes, before any guest threads.
 * Never sources/derives keys or enables unavailable device/object exports. */
bool xr_kernel_data_supply(XrMemory *memory,unsigned ordinal,const void *bytes,size_t size);
bool xr_kernel_data_set_image_path(XrMemory *memory,const char *path);
void xr_kernel_data_refresh(XrMemory *memory,uint32_t physical_offset,size_t bytes);
#ifdef __cplusplus
}
#endif
#endif
