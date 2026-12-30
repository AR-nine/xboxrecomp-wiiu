#ifndef XR_CAFE_PLATFORM_H
#define XR_CAFE_PLATFORM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <coreinit/mutex.h>
#ifdef __cplusplus
extern "C" {
#endif
#define XR_RAM_BYTES (64u*1024u*1024u)
#define XR_KERNEL_DATA_BYTES 0x10000u
#define XR_KERNEL_DATA_BASE (XR_RAM_BYTES-XR_KERNEL_DATA_BYTES)
#define XR_NV2A_BASE UINT32_C(0xfd000000)
#define XR_APU_BASE UINT32_C(0xfe800000)
#define XR_AC97_BASE UINT32_C(0xfec00000)
#define XR_OHCI0_BASE UINT32_C(0xfed00000)
#define XR_OHCI1_BASE UINT32_C(0xfed08000)
#define XR_NIC_BASE UINT32_C(0xfef00000)
typedef enum {XR_MMIO_NONE,XR_MMIO_NV2A,XR_MMIO_APU,XR_MMIO_AC97,XR_MMIO_OHCI0,XR_MMIO_OHCI1,XR_MMIO_NIC} XrMmioRegion;
typedef bool (*XrMmioRead)(void *,uint32_t,unsigned,uint64_t *);
typedef bool (*XrMmioWrite)(void *,uint32_t,unsigned,uint64_t);
typedef struct {void *ctx;XrMmioRead read;XrMmioWrite write;} XrMmioDevice;
/* x86 I/O ports are a different address space from MMIO. A device model
 * (including PCI configuration, if implemented) may explicitly bind it. */
typedef struct {void *ctx;XrMmioRead read;XrMmioWrite write;} XrPortBus;
typedef struct {uint32_t address,pages,requested;} XrPersistRun;
#define XR_MMIO_ALIAS_BASE UINT32_C(0x90000000)
#define XR_MMIO_ALIAS_END UINT32_C(0xa0000000)
#define XR_MMIO_ALIAS_COUNT 64u
typedef struct {uint32_t va,phys,size,protect;} XrMmioAlias;
typedef struct {uint8_t *ram;uint8_t *page_protect;XrPersistRun *persist_runs;uint32_t persist_count;XrMmioDevice nv2a,apu,ac97,ohci0,ohci1,nic;XrPortBus ports;uint32_t kernel_data_mask;uint64_t kernel_start_ns;OSMutex mmio_alias_lock;XrMmioAlias mmio_aliases[XR_MMIO_ALIAS_COUNT];} XrMemory;
/* Init/shutdown and device binding require quiescent guest threads. */
bool xr_memory_init(XrMemory *m);
void xr_memory_shutdown(XrMemory *m);
void xr_memory_bind(XrMemory *m,XrMmioDevice nv2a,XrMmioDevice apu);
/* Actual device ranges; APU is 512 KiB (not 1 MiB). Optional devices must
 * be bound explicitly; absence is not a register read of zero. */
XrMmioRegion xr_memory_mmio_region(uint32_t address,size_t bytes);
/* MMIO mappings consume VA only, never guest RAM. Physical ranges are
 * bounded to one known window; cache hints have no host-cache effects. */
bool xr_memory_map_mmio(XrMemory *m,uint32_t phys,uint32_t bytes,uint32_t protect,uint32_t *va);
bool xr_memory_unmap_mmio(XrMemory *m,uint32_t va,uint32_t bytes);
void xr_memory_reset_mmio(XrMemory *m);
XrMmioRegion xr_memory_resolved_mmio_region(XrMemory *m,uint32_t address,size_t bytes);
bool xr_memory_bind_device(XrMemory *m,XrMmioRegion region,XrMmioDevice device);
void xr_memory_bind_ports(XrMemory *m,XrPortBus ports);
bool xr_port_read(XrMemory *m,uint16_t port,unsigned width,uint32_t *value);
bool xr_port_write(XrMemory *m,uint16_t port,unsigned width,uint32_t value);
struct NV2AState;struct MCPXAPUState;
void xr_memory_bind_upstream_devices(XrMemory *m,struct NV2AState *nv,struct MCPXAPUState *apu);
/* RAM or one scalar MMIO transaction (1/2/4/8 bytes); LE byte buffers.
 * Bulk operations which must never touch a device use the RAM-only APIs. */
bool xr_memory_read(void *m,uint32_t address,void *dst,size_t bytes);
bool xr_memory_write(XrMemory *m,uint32_t address,const void *src,size_t bytes);
bool xr_memory_ram_read(void *m,uint32_t address,void *dst,size_t bytes);
bool xr_memory_ram_write(XrMemory *m,uint32_t address,const void *src,size_t bytes);
/* Scalar guest access, unaligned RAM/NV2A allowed; other MMIO requires
 * naturally aligned transactions inside one device. Values are host-native. */
bool xr_guest_load(XrMemory *m,uint32_t address,unsigned width,uint64_t *value);
bool xr_guest_store(XrMemory *m,uint32_t address,unsigned width,uint64_t value);
/* Contiguous RAM-only span for DMA. Does not cross a physical wrap. */
void *xr_ram_span(XrMemory *m,uint32_t address,size_t bytes);
/* Read-only DMA snapshot view. Valid only for the synchronous consumer.
 * Never keep this pointer in a queued draw. */
const uint8_t *xr_ram_read_span(XrMemory *m,uint32_t address,size_t bytes);
/* Explicit direction checks. Raw writable spans require both R and W. */
enum {XR_ACCESS_READ=1,XR_ACCESS_WRITE=2,XR_ACCESS_EXECUTE=4};
bool xr_memory_access(XrMemory *m,uint32_t address,size_t bytes,unsigned access);
typedef struct XrThread XrThread;
typedef int (*XrThreadEntry)(void *);
XrThread *xr_thread_start(XrThreadEntry entry,void *arg,size_t stack_bytes,int priority);
/* Joinable thread with an explicit nonempty CafeOS CPU affinity mask. */
XrThread *xr_thread_start_affinity(XrThreadEntry entry,void *arg,size_t stack_bytes,int priority,uint32_t affinity);
bool xr_thread_join(XrThread **thread,int *result);
void xr_mutex_init(OSMutex *m);void xr_mutex_lock(OSMutex *m);void xr_mutex_unlock(OSMutex *m);
uint64_t xr_monotonic_ns(void);void xr_sleep_ns(uint64_t ns);
/* Host paths only; guest path translation/mount policy is separate. */
FILE *xr_file_open(const char *path,const char *mode);
bool xr_file_read(FILE *f,void *data,size_t bytes,size_t *done);
bool xr_file_write(FILE *f,const void *data,size_t bytes,size_t *done);
bool xr_file_seek(FILE *f,int64_t offset,int origin);
bool xr_file_close(FILE *f);
#ifdef __cplusplus
}
#endif
#endif
