#ifndef XR_GUEST_PAGES_H
#define XR_GUEST_PAGES_H
#include "xr_cafe_platform.h"
#include "xr_nt.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct XrGuestPages XrGuestPages;
#define XR_PAGE_SIZE 4096u
/* Caller reserves an exclusive physical RAM range, disjoint from XBE, stacks,
 * existing guest allocations and device scratch storage. Eager zeroed pages. */
XrGuestPages *xr_pages_create(XrMemory *memory,uint32_t start,uint32_t length);
void xr_pages_destroy(XrGuestPages *pages);
bool xr_pages_mark_persistent(XrGuestPages *pages,uint32_t address,uint32_t bytes,bool persist);
bool xr_pages_request_reboot(XrGuestPages *pages);
/* requested=0 chooses a free range. alignment must be power of two >=4096.
 * Physical alias is returned for contiguous allocations, low VA otherwise. */
bool xr_pages_alloc(XrGuestPages *pages,uint32_t requested,uint32_t bytes,uint32_t alignment,bool contiguous,uint32_t *address,uint32_t *actual_bytes);
bool xr_pages_free(XrGuestPages *pages,uint32_t address,bool contiguous);
/* Guest NT reservations are separate from internal stack/PCR allocations.
 * Only the exclusive linear MEM2 arena is supported; no mirrored VA grants. */
XrNtStatus xr_pages_vm_allocate(XrGuestPages *pages,uint32_t *base,uint32_t *bytes,uint32_t zero_bits,uint32_t type,uint32_t protect);
XrNtStatus xr_pages_vm_free(XrGuestPages *pages,uint32_t *base,uint32_t *bytes,uint32_t type);
bool xr_pages_vm_query(XrGuestPages *pages,uint32_t address,uint32_t out[7]);
/* Bounded physical allocation and separately owned pool/stack allocations. */
bool xr_pages_alloc_contiguous_range(XrGuestPages *pages,uint32_t bytes,uint32_t low,uint32_t high,uint32_t alignment,uint32_t *address);
/* Track low-window spill allocations separately from ordinary DMA pages. */
bool xr_pages_alloc_low_spill(XrGuestPages *,uint32_t bytes,uint32_t low,uint32_t alignment,uint32_t *out);
bool xr_pages_pin_spill_report(XrGuestPages *,uint32_t phys);
bool xr_pages_alloc_pool(XrGuestPages *pages,uint32_t bytes,uint32_t *address);
bool xr_pages_free_pool(XrGuestPages *pages,uint32_t address);
uint32_t xr_pages_pool_size(XrGuestPages *pages,uint32_t address);
/* Dedicated top-of-arena physical reservation, never ordinary pool/free. */
bool xr_pages_claim_gpu(XrGuestPages *pages,uint32_t bytes,uint32_t *address);
bool xr_pages_map_io(XrGuestPages *pages,uint32_t phys,uint32_t bytes,uint32_t protect,uint32_t *address);
bool xr_pages_unmap_io(XrGuestPages *pages,uint32_t address,uint32_t bytes);
bool xr_pages_alloc_device(XrGuestPages *pages,uint32_t bytes,uint32_t *address);
bool xr_pages_free_device(XrGuestPages *pages,uint32_t address);
bool xr_pages_alloc_stack(XrGuestPages *pages,uint32_t bytes,uint32_t *top);
bool xr_pages_free_stack(XrGuestPages *pages,uint32_t top,uint32_t base);
/* Dedicated managed guest stack: one immutable NOACCESS page on each side.
 * base/actual describe only the usable range; release also frees guards. */
bool xr_pages_alloc_guest_stack(XrGuestPages *pages,uint32_t bytes,uint32_t *base,uint32_t *actual);
bool xr_pages_free_guest_stack(XrGuestPages *pages,uint32_t base,uint32_t actual);
/* Pin tracked committed pages and prevent freeing pinned runs. */
bool xr_pages_pin(XrGuestPages *pages,uint32_t address,uint32_t bytes,bool unlock);
/* Resolve and pin a managed committed data allocation containing phys.
 * Never infer DMA from the XBE, guard pages, free RAM or GPU object memory. */
bool xr_pages_dma_acquire(XrGuestPages *pages,uint32_t phys,uint32_t *lo,uint32_t *hi);
void xr_pages_dma_release(XrGuestPages *pages,uint32_t lo,uint32_t hi);
/* Page protection scoped to owned virtual/contiguous runs. */
bool xr_pages_protect(XrGuestPages *pages,uint32_t address,uint32_t bytes,uint32_t protection);
uint32_t xr_pages_protection(XrGuestPages *pages,uint32_t address);
bool xr_pages_statistics(XrGuestPages *pages,uint32_t out[9]);
bool xr_pages_allocation_info(XrGuestPages *pages,uint32_t address,uint32_t *size);
/* Only the exclusive allocator arena is described; untracked memory fails. */
bool xr_pages_query(XrGuestPages *pages,uint32_t address,uint32_t *base,uint32_t *allocation,uint32_t *bytes,bool *committed);
#ifdef __cplusplus
}
#endif
#endif
