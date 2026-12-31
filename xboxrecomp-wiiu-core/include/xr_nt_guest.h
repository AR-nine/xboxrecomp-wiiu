#ifndef XR_NT_GUEST_H
#define XR_NT_GUEST_H
#include "xr_nt.h"
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
struct XrGuestPages;
/* A KEVENT is a writable 16-byte LE dispatcher header, not a HANDLE.
 * Guest waiters use native wake events only for scheduling. */
typedef enum { XR_EVENT_READ, XR_EVENT_SET, XR_EVENT_RESET, XR_EVENT_PULSE } XrGuestEventOp;
XrNtStatus xr_ke_initialize_event_guest(XrNt *nt,XrMemory *m,uint32_t va,bool manual,bool initial);
XrNtStatus xr_ke_event_guest(XrNt *nt,XrMemory *m,uint32_t va,XrGuestEventOp op,bool *previous);
XrNtStatus xr_ke_wait_many_guest(XrNt *nt,XrMemory *m,const uint32_t *ids,unsigned count,bool all,const int64_t *timeout,unsigned mode,bool alertable);
XrNtStatus xr_nt_pci_access(XrNt *nt,XrMemory *m,uint32_t bus,uint32_t slot,uint32_t reg,uint32_t buffer,uint32_t bytes,bool write);
XrNtStatus xr_nt_device_create(XrNt *nt,XrMemory *m,struct XrGuestPages *pages,uint32_t driver,uint32_t extension,uint32_t name,uint32_t type,uint32_t exclusive,uint32_t output);
XrNtStatus xr_nt_device_delete(XrNt *nt,XrMemory *m,struct XrGuestPages *pages,uint32_t device);
/* Marshals 32-bit LE guest OBJECT_ATTRIBUTES, ANSI_STRING and IO_STATUS_BLOCK.
 * These helpers are for a guest-call dispatcher, not native xbox_* imports.
 * Guest open supports all six regular-file dispositions, and OPEN,
 * CREATE/OPEN_IF for directories. Caller maps access/options,
 * rejects unsupported async/APC/access/share modes, and handles the
 * guest calling convention. The recognized root namespaces are bounded;
 * arbitrary filesystem parent handles are not supported. */
XrNtStatus xr_nt_guest_attributes(XrNt *nt,XrMemory *mem,uint32_t attrs_va,uint32_t info_va);
XrNtStatus xr_nt_guest_delete(XrNt *nt,XrMemory *mem,uint32_t attrs_va);
/* Handle references retain real host objects; guest addresses are opaque bodies. */
XrNtStatus xr_nt_reference_object(XrNt *nt,XrMemory *memory,XrHandle handle,uint32_t type,uint32_t *guest);
XrNtStatus xr_nt_reference_pointer(XrNt *nt,XrMemory *memory,uint32_t guest);
XrNtStatus xr_nt_dereference_object(XrNt *nt,XrMemory *memory,uint32_t guest);
XrNtStatus xr_nt_guest_link_create(XrNt *nt,XrMemory *m,uint32_t name,uint32_t target);
XrNtStatus xr_nt_guest_link_delete(XrNt *nt,XrMemory *m,uint32_t name);
XrNtStatus xr_nt_guest_link_open(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs);
XrNtStatus xr_nt_guest_link_query(XrNt *nt,XrMemory *m,uint32_t handle,uint32_t target,uint32_t length);
XrNtStatus xr_nt_guest_open_shared(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs,uint32_t io,unsigned access,unsigned disposition,unsigned share,unsigned kind);
XrNtStatus xr_nt_guest_open_object_directory(XrNt *nt,XrMemory *m,uint32_t out,uint32_t attrs);
XrNtStatus xr_nt_guest_open_kind(XrNt *nt,XrMemory *mem,uint32_t handle_va,uint32_t attrs_va,uint32_t iosb_va,unsigned access,unsigned disposition,bool directory);
XrNtStatus xr_nt_guest_query_directory(XrNt *nt,XrMemory *m,const uint32_t *a);
XrNtStatus xr_nt_guest_open(XrNt *nt,XrMemory *mem,uint32_t handle_va,uint32_t attrs_va,uint32_t iosb_va,unsigned access,unsigned disposition);
XrNtStatus xr_nt_guest_transfer_event(XrNt *nt,XrMemory *mem,XrHandle handle,XrHandle event,uint32_t iosb_va,uint32_t buffer_va,uint32_t bytes,uint32_t offset_va,bool write);
XrNtStatus xr_nt_guest_transfer(XrNt *nt,XrMemory *mem,XrHandle handle,uint32_t iosb_va,uint32_t buffer_va,uint32_t bytes,uint32_t offset_va,bool write);
XrNtStatus xr_ke_initialize_mutant_guest(XrNt *nt,XrMemory *m,uint32_t key,bool initial);
XrNtStatus xr_nt_guest_wait_ex(XrNt *nt,XrMemory *mem,uint32_t object,bool keyed,uint32_t timeout_va,unsigned mode,bool alertable);
XrNtStatus xr_nt_guest_wait(XrNt *nt,XrMemory *mem,uint32_t object,bool keyed,uint32_t timeout_va);
typedef struct {uint32_t address,routine,context,arg1,arg2;} XrDpcCall;
XrNtStatus xr_nt_dpc_init(XrNt *nt,XrMemory *m,uint32_t va,uint32_t routine,uint32_t context);
bool xr_nt_dpc_insert(XrNt *nt,uint32_t va,uint32_t a,uint32_t b);
bool xr_nt_dpc_remove(XrNt *nt,uint32_t va);
bool xr_nt_dpc_begin(XrNt *nt);
bool xr_nt_dpc_next(XrNt *nt,XrDpcCall *call);
void xr_nt_dpc_finish(XrNt *nt,uint32_t va);
void xr_nt_dpc_end(XrNt *nt);
/* Cooperative interrupt registry. No physical interrupt delivery. */
typedef struct {uint32_t address,routine,context,irql;} XrInterruptCall;
/* Try to enumerate a level IRQ. Success holds interrupt_lock; busy defers without advancing cursor. */
bool xr_nt_interrupt_next(XrNt *nt,unsigned vector,unsigned *cursor,XrInterruptCall *call);
XrNtStatus xr_nt_interrupt_init(XrNt *nt,XrMemory *m,const uint32_t *args);
bool xr_nt_interrupt_connect(XrNt *nt,XrMemory *m,uint32_t address,bool connect);
bool xr_nt_interrupt_enter(XrNt *nt,XrMemory *m,uint32_t address,uint32_t *irql);
void xr_nt_interrupt_leave(XrNt *nt);
XrNtStatus xr_nt_reference_name(XrNt *nt,XrMemory *m,const uint32_t *args);
/* Virtual HAL shutdown list, snapshot once; callbacks run outside NT lock. */
typedef struct {uint32_t address,routine;int32_t priority;} XrShutdownCall;
XrNtStatus xr_nt_shutdown_register(XrNt *nt,XrMemory *m,uint32_t address,uint32_t routine,int32_t priority,bool enable);
unsigned xr_nt_shutdown_take(XrNt *nt,XrShutdownCall out[32]);
/* Device references and an explicit VFS file-backed built-in device. */
XrNtStatus xr_nt_device_acquire(XrNt *nt,XrMemory *m,uint32_t address,uint32_t *driver,uint32_t *stack);
XrNtStatus xr_nt_device_bind_file(XrNt *nt,XrMemory *m,uint32_t address,const char *path,unsigned access);
XrNtStatus xr_nt_device_io(XrNt *nt,XrMemory *m,uint32_t address,uint32_t major,uint32_t buffer,uint32_t length,int64_t offset,uint32_t control,uint32_t *done);
bool xr_nt_event_exists(XrNt *nt,uint32_t address);
#ifdef __cplusplus
}
#endif
#endif
