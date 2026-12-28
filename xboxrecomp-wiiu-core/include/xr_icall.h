#ifndef XR_ICALL_H
#define XR_ICALL_H
#include "xr_imports.h"
#include <coreinit/thread.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Extra writable storage above the logical Xbox stack top, outside TLS. */
#define XR_GUEST_STACK_HEADROOM 4096u
typedef struct {XrMemory *memory;XrGuestPages *pages;XrImportFrame frame;uint32_t ebx,ecx,esi,edi,ebp,eflags;uint32_t fs,pcr,prcb,kthread,tls,stack,stack_size;uint32_t tls_source,tls_bytes,tls_zero,tls_block_bytes;bool tls_xbe;} XrGuestThread;
/* Caller supplies checked TLS template/zero-fill, no image-specific addresses. */
bool xr_thread_guest_init(XrGuestThread *t,XrMemory *mem,XrGuestPages *pages,uint32_t stack_bytes,uint32_t template_va,uint32_t template_bytes,uint32_t zero_bytes);
/* XBE-loader convention used by upstream: align data+zero to 16, add 4-byte
 * pointer slot at the low end, followed by a private copy of the template.
 * FS:[4] points one past the block; a negative index reaches the slot. */
bool xr_thread_guest_init_xbe(XrGuestThread *t,XrMemory *mem,XrGuestPages *pages,uint32_t stack_bytes,uint32_t template_va,uint32_t template_bytes,uint32_t zero_bytes);
/* Child uses the exact Xbox TlsDataSize, including the pointer slot. */
bool xr_thread_guest_init_child(XrGuestThread *t,const XrGuestThread *parent,uint32_t stack_bytes,uint32_t tls_data_size);
/* Read a 24-byte LE TLS directory from an already mapped image, initialize
 * the TLS pointer slot and signed image index. Nonempty callback lists are rejected, not silently skipped.
 * The caller owns the image mapping and excludes it from the allocator. */
bool xr_thread_guest_init_tls_directory(XrGuestThread *t,XrMemory *mem,XrGuestPages *pages,uint32_t stack_bytes,uint32_t directory_va);
void xr_thread_guest_destroy(XrGuestThread *t);
bool xr_fs_load(XrGuestThread *t,uint32_t offset,unsigned width,uint64_t *value);
bool xr_fs_store(XrGuestThread *t,uint32_t offset,unsigned width,uint64_t value);
/* Explicit, caller-owned application slot. Detach before destruction. */
bool xr_guest_attach(XrGuestThread *t,OSThreadSpecificID slot);
bool xr_guest_detach(XrGuestThread *t,OSThreadSpecificID slot);
XrGuestThread *xr_guest_current(OSThreadSpecificID slot);
typedef struct XrIcallTable XrIcallTable;
typedef bool (*XrNativeGuestFn)(XrGuestThread *,void *);
typedef void (*XrManualGuestFn)(void);
XrIcallTable *xr_icall_create(unsigned capacity);
void xr_icall_destroy(XrIcallTable *table);
bool xr_icall_add(XrIcallTable *table,uint32_t guest_va,XrNativeGuestFn function,void *context);
/* Manual functions use the checked generated-C calling convention and require
 * a CPUContext attached on the caller's thread. Their RET balances the stack. */
bool xr_icall_add_manual(XrIcallTable *table,uint32_t guest_va,XrManualGuestFn function);
XrManualGuestFn xr_icall_lookup_manual(XrIcallTable *table,uint32_t guest_va);
bool xr_icall_seal(XrIcallTable *table);
bool xr_icall_has_target(XrIcallTable *table,uint32_t address);
/* Count excludes terminator; every entry must be an accepted kernel ordinal.
 * Validation is atomic before any guest writes; caller quiesces guest threads. */
bool xr_thunks_bind(XrMemory *mem,uint32_t table_va,unsigned count);
/* Only sealed table or accepted kernel token, no host pointer in guest RAM. */
bool xr_icall(XrIcallTable *table,XrImports *imports,XrGuestThread *thread,uint32_t target);
#ifdef __cplusplus
}
#endif
#endif
