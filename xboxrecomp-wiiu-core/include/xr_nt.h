#ifndef XR_NT_H
#define XR_NT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef uint32_t XrNtStatus;
typedef uint32_t XrHandle;
typedef struct XrNt XrNt;
#define XR_NT_OK UINT32_C(0)
#define XR_NT_ALERTED UINT32_C(0x101)
#define XR_NT_ABANDONED UINT32_C(0x80)
#define XR_NT_MUTANT_NOT_OWNED UINT32_C(0xc0000046)
#define XR_NT_TIMEOUT UINT32_C(0x102)
#define XR_NT_INVALID_HANDLE UINT32_C(0xc0000008)
#define XR_NT_OBJECT_TYPE_MISMATCH UINT32_C(0xc0000024)
#define XR_NT_BUFFER_TOO_SMALL UINT32_C(0xc0000023)
#define XR_NT_INVALID_PARAMETER UINT32_C(0xc000000d)
#define XR_NT_NO_MEMORY UINT32_C(0xc0000017)
#define XR_NT_SHARING_VIOLATION UINT32_C(0xc0000043)
#define XR_NT_ACCESS_DENIED UINT32_C(0xc0000022)
#define XR_NT_NAME_NOT_FOUND UINT32_C(0xc0000034)
#define XR_NT_NAME_COLLISION UINT32_C(0xc0000035)
#define XR_NT_PATH_NOT_FOUND UINT32_C(0xc000003a)
#define XR_NT_NOT_A_DIRECTORY UINT32_C(0xc0000103)
#define XR_NT_FILE_IS_A_DIRECTORY UINT32_C(0xc00000ba)
#define XR_NT_NO_MORE_FILES UINT32_C(0x80000006)
#define XR_NT_EOF UINT32_C(0xc0000011)
#define XR_NT_IO_ERROR UINT32_C(0xc0000185)
#define XR_NT_NOT_SUPPORTED UINT32_C(0xc00000bb)
#define XR_NT_SEMAPHORE_LIMIT UINT32_C(0xc0000047)
#define XR_NT_MAX_WAIT 64u
enum { XR_FILE_READ=1, XR_FILE_WRITE=2, XR_FILE_DELETE=4 };
enum { XR_FILE_SUPERSEDE=0, XR_FILE_OPEN=1, XR_FILE_CREATE=2, XR_FILE_OPEN_IF=3, XR_FILE_OVERWRITE=4, XR_FILE_OVERWRITE_IF=5 };
enum { XR_FILE_SUPERSEDED=0, XR_FILE_OPENED=1, XR_FILE_CREATED=2, XR_FILE_OVERWRITTEN=3 };
typedef struct { const char *d, *t, *u, *z; } XrMounts;
/* Host-side interface only: bridge must marshal guest pointers and structures.
 * Destroy only after every user/waiter has stopped. Mount strings are copied. */
XrNt *xr_nt_create(const XrMounts *mounts);
/* app_root is an existing mounted host directory; maps game/T/U/Z subdirs.
 * Writable roots are provisioned lazily; caller owns the SD mount. */
XrNt *xr_nt_create_app_mounts(const char *app_root);
void xr_nt_destroy(XrNt *nt);
XrNtStatus xr_nt_path(XrNt *nt,const char *guest,char *host,size_t capacity,bool write);
bool xr_nt_path_is_mount_root(XrNt *nt,const char *guest);
bool xr_nt_path_is_partition0(const char *guest);
uint64_t xr_nt_system_time(XrNt *nt);
XrNtStatus xr_nt_set_system_time(XrNt *nt,uint64_t value,uint64_t *previous);
XrNtStatus xr_nt_av_set_mode(XrNt *nt,uint32_t step,uint32_t mode,uint32_t format,uint32_t pitch,uint32_t frame);
XrNtStatus xr_nt_av_option(XrNt *nt,uint32_t option,uint32_t param,uint32_t *result);
XrNtStatus xr_nt_smbus(XrNt *nt,uint32_t slave,uint32_t command,bool word,bool write,uint32_t *value);
void xr_nt_request_shutdown(XrNt *nt);
bool xr_nt_shutdown_pending(XrNt *nt);
uint32_t xr_nt_av_saved(XrNt *nt);
void xr_nt_set_av_saved(XrNt *nt,uint32_t guest);
XrNtStatus xr_nt_query_setting(XrNt *nt,uint32_t index,uint32_t *value);
XrNtStatus xr_nt_link_create(XrNt *nt,const char *name,const char *target);
XrNtStatus xr_nt_link_delete(XrNt *nt,const char *name);
XrNtStatus xr_nt_link_open(XrNt *nt,const char *name,XrHandle *out);
XrNtStatus xr_nt_link_query(XrNt *nt,XrHandle handle,char *target,size_t capacity,size_t *length);
/* A registered guest thread is backed by the calling CafeOS thread. A handle
 * and a reference outlive detach and become signaled when the thread exits. */
XrNtStatus xr_nt_thread_register(XrNt *nt,uint32_t key);
XrNtStatus xr_nt_thread_unregister(XrNt *nt,uint32_t key);
XrNtStatus xr_nt_thread_open(XrNt *nt,uint32_t key,XrHandle *out);
XrNtStatus xr_nt_thread_priority(XrNt *nt,uint32_t key,bool set,int32_t increment,int32_t *previous);
XrNtStatus xr_nt_thread_alert(XrNt *nt,uint32_t key,unsigned mode,bool *previous);
XrNtStatus xr_nt_thread_hold_start(XrNt *nt,uint32_t key,void *gate,bool *cancel);
void xr_nt_thread_cancel_start(XrNt *nt,uint32_t key,void *gate);
XrNtStatus xr_nt_thread_resume(XrNt *nt,uint32_t id,bool keyed,bool alert,uint32_t *previous);
XrNtStatus xr_nt_create_mutant(XrNt *nt,bool initial,XrHandle *out);
XrNtStatus xr_ke_initialize_mutant(XrNt *nt,uint32_t key,bool initial);
XrNtStatus xr_nt_mutant_release(XrNt *nt,uint32_t id,bool keyed,bool abandoned,int32_t *previous);
XrNtStatus xr_nt_pulse_event(XrNt *nt,uint32_t id,bool keyed,bool *previous);
XrNtStatus xr_nt_wait_many_ex(XrNt *nt,const uint32_t *ids,unsigned count,bool keyed,bool all,const int64_t *timeout,unsigned mode,bool alertable);
XrNtStatus xr_nt_delay(XrNt *nt,int64_t timeout,unsigned mode,bool alertable);
XrNtStatus xr_nt_close(XrNt *nt,XrHandle handle);
XrNtStatus xr_nt_create_event(XrNt *nt,bool manual,bool initial,XrHandle *out);
/* Hold a real event object across synchronous I/O; complete after IOSB. */
typedef struct Object XrNtIoEvent;
XrNtStatus xr_nt_io_event_begin(XrNt *nt,XrHandle handle,XrNtIoEvent **event);
void xr_nt_io_event_end(XrNt *nt,XrNtIoEvent *event);
XrNtStatus xr_nt_set_event(XrNt *nt,XrHandle handle,bool *previous);
XrNtStatus xr_nt_reset_event(XrNt *nt,XrHandle handle,bool *previous);
/* NULL = infinite; negative NT 100ns relative, zero poll. Positive absolute
 * deadlines intentionally unsupported until guest wall clock is provided. */
XrNtStatus xr_nt_wait(XrNt *nt,XrHandle handle,const int64_t *timeout);
XrNtStatus xr_nt_create_semaphore(XrNt *nt,uint32_t initial,uint32_t maximum,XrHandle *out);
XrNtStatus xr_nt_release_semaphore(XrNt *nt,XrHandle handle,uint32_t count,uint32_t *previous);
/* WaitAny returns index (0..count-1); WaitAll returns zero. No partial consume. */
XrNtStatus xr_nt_wait_many(XrNt *nt,const uint32_t *ids,unsigned count,bool keyed,bool all,const int64_t *timeout);
XrNtStatus xr_ke_initialize_semaphore(XrNt *nt,uint32_t guest_address,uint32_t initial,uint32_t maximum);
XrNtStatus xr_ke_release_semaphore(XrNt *nt,uint32_t guest_address,uint32_t count,uint32_t *previous);
/* Ke-style address-keyed event registry; does not modify guest dispatcher header. */
XrNtStatus xr_ke_initialize_event(XrNt *nt,uint32_t guest_address,bool manual,bool initial);
XrNtStatus xr_ke_set_event(XrNt *nt,uint32_t guest_address,bool *previous);
XrNtStatus xr_ke_reset_event(XrNt *nt,uint32_t guest_address,bool *previous);
XrNtStatus xr_ke_wait_for_single_object(XrNt *nt,uint32_t guest_address,const int64_t *timeout);
XrNtStatus xr_ke_remove_event(XrNt *nt,uint32_t guest_address);
/* Synchronous regular files only. offset NULL uses per-object file cursor. */
XrNtStatus xr_nt_create_file_shared_ex(XrNt *nt,const char *guest,unsigned access,unsigned disposition,unsigned share,XrHandle *out,uint32_t *information);
XrNtStatus xr_nt_create_file_shared(XrNt *nt,const char *guest,unsigned access,unsigned disposition,unsigned share,XrHandle *out);
XrNtStatus xr_nt_create_file(XrNt *nt,const char *guest,unsigned access,unsigned disposition,XrHandle *out);
XrNtStatus xr_nt_read_file(XrNt *nt,XrHandle handle,void *buffer,size_t bytes,const int64_t *offset,size_t *done);
XrNtStatus xr_nt_write_file(XrNt *nt,XrHandle handle,const void *buffer,size_t bytes,const int64_t *offset,size_t *done);
XrNtStatus xr_nt_flush_file(XrNt *nt,XrHandle handle);
/* Relative timers, optional registered DPC; evaluated on waits and safe points. */
XrNtStatus xr_ke_timer_init(XrNt *nt,uint32_t key,bool manual);
XrNtStatus xr_ke_timer_set(XrNt *nt,uint32_t key,int64_t due,int32_t period_ms,bool *previous);
XrNtStatus xr_ke_timer_set_dpc(XrNt *nt,uint32_t key,int64_t due,int32_t period_ms,uint32_t dpc,bool *previous);
XrNtStatus xr_ke_timer_cancel(XrNt *nt,uint32_t key,bool *previous);
XrNtStatus xr_nt_critical_init(XrNt *nt,uint32_t guest_address);
XrNtStatus xr_nt_critical_enter(XrNt *nt,uint32_t guest_address);
XrNtStatus xr_nt_critical_leave(XrNt *nt,uint32_t guest_address);
/* Object-manager namespaces are separate from the mounted filesystem. */
XrNtStatus xr_nt_namespace_name(XrNt *nt,XrHandle root,const char *name,char *out,size_t capacity);
XrNtStatus xr_nt_open_object_directory(XrNt *nt,const char *name,XrHandle *out);
XrNtStatus xr_nt_duplicate(XrNt *nt,XrHandle handle,uint32_t options,XrHandle *out);
typedef struct {uint64_t creation,access,write,change,allocation,size;uint32_t attributes;} XrFileAttributes;
XrNtStatus xr_nt_query_attributes(XrNt *nt,const char *path,XrFileAttributes *out);
XrNtStatus xr_nt_delete_file(XrNt *nt,const char *path);
typedef struct {uint64_t size,allocation,position;uint32_t links;} XrFileInfo;
typedef struct {uint64_t total,available;} XrVolumeInfo;
/* Directory dispositions: OPEN, CREATE, OPEN_IF. Creation permission
 * is checked on the mount independently of requested handle access. */
XrNtStatus xr_nt_create_directory_shared(XrNt *nt,const char *guest,unsigned access,unsigned disposition,unsigned share,XrHandle *out,uint32_t *information);
XrNtStatus xr_nt_open_directory_shared(XrNt *nt,const char *guest,unsigned access,unsigned share,XrHandle *out);
XrNtStatus xr_nt_open_directory_access(XrNt *nt,const char *guest,unsigned access,XrHandle *out);
XrNtStatus xr_nt_open_directory(XrNt *nt,const char *guest,XrHandle *out);
XrNtStatus xr_nt_query_directory(XrNt *nt,XrHandle handle,const char *pattern,bool restart,size_t capacity,char name[256],XrFileAttributes *attributes,size_t *length);
XrNtStatus xr_nt_handle_attributes(XrNt *nt,XrHandle handle,XrFileAttributes *out);
XrNtStatus xr_nt_volume_device(XrNt *nt,XrHandle handle,uint32_t *type,uint32_t *characteristics);
/* Virtual filesystem controls: read-only metadata only. */
XrNtStatus xr_nt_fs_control(XrNt *nt,XrHandle handle,uint32_t control,uint16_t *compression);
XrNtStatus xr_nt_media_verify(XrNt *nt,XrHandle handle);
XrNtStatus xr_nt_file_info(XrNt *nt,XrHandle handle,XrFileInfo *out);
XrNtStatus xr_nt_file_set_position(XrNt *nt,XrHandle handle,uint64_t position);
XrNtStatus xr_nt_file_set_size(XrNt *nt,XrHandle handle,uint64_t size);
XrNtStatus xr_nt_volume_info(XrNt *nt,XrHandle handle,XrVolumeInfo *out);
#ifdef __cplusplus
}
#endif
#endif
