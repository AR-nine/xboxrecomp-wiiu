#ifndef XR_GUEST_PAGES_H
#define XR_GUEST_PAGES_H
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct XrGuestPages XrGuestPages;
#define XR_PAGE_SIZE 4096u
/* Caller reserves an exclusive physical RAM range, disjoint from XBE, stacks,
 * existing guest allocations and device scratch storage. Eager zeroed pages. */
XrGuestPages *xr_pages_create(XrMemory *memory,uint32_t start,uint32_t length);
void xr_pages_destroy(XrGuestPages *pages);
/* requested=0 chooses a free range. alignment must be power of two >=4096.
 * Physical alias is returned for contiguous allocations, low VA otherwise. */
bool xr_pages_alloc(XrGuestPages *pages,uint32_t requested,uint32_t bytes,uint32_t alignment,bool contiguous,uint32_t *address,uint32_t *actual_bytes);
bool xr_pages_free(XrGuestPages *pages,uint32_t address,bool contiguous);
/* Only the exclusive allocator arena is described; untracked memory fails. */
bool xr_pages_query(XrGuestPages *pages,uint32_t address,uint32_t *base,uint32_t *allocation,uint32_t *bytes,bool *committed);
#ifdef __cplusplus
}
#endif
#endif
