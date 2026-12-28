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
/* Optional explicit provision file: XRK1, uint32 LE record count, then
 * uint16 LE ordinal, uint16 LE payload length, payload bytes. All-or-nothing.
 * Absent or rejected data never becomes an available export. */
typedef enum {XR_KEYS_OK=0,XR_KEYS_ABSENT,XR_KEYS_INVALID,XR_KEYS_IO} XrKeysStatus;
XrKeysStatus xr_kernel_data_load_keys(XrMemory *memory,FILE *file);
XrKeysStatus xr_kernel_data_load_keys_file(XrMemory *memory,const char *trusted_path);
struct XrNt;
XrKeysStatus xr_kernel_data_load_keys_vfs(XrMemory *memory,struct XrNt *nt,const char *guest_path);
uint32_t xr_kernel_data_type(const XrMemory *memory,unsigned ordinal);
#define XR_OBJECT_REGION_OFFSET 0x1000u
#define XR_OBJECT_REGION_STRIDE 32u
#define XR_OBJECT_REGION_CAPACITY ((XR_KERNEL_DATA_BYTES-XR_OBJECT_REGION_OFFSET)/XR_OBJECT_REGION_STRIDE)
bool xr_kernel_data_set_image_path(XrMemory *memory,const char *path);
/* Monotonic CafeOS milliseconds, modulo ULONG with zero skipped. Publish
 * to the guest LE word atomically; safe with concurrent readers/updaters. */
uint32_t xr_kernel_data_update_clock(XrMemory *memory);
void xr_kernel_data_refresh(XrMemory *memory,uint32_t physical_offset,size_t bytes);
/* Checked contiguous RAM chunk, including a coherent tick snapshot if it
 * overlaps the volatile export. Caller validates range and permissions. */
void xr_kernel_data_copy_read(XrMemory *memory,uint32_t physical_offset,void *dst,size_t bytes);
#ifdef __cplusplus
}
#endif
#endif
