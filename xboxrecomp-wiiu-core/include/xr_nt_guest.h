#ifndef XR_NT_GUEST_H
#define XR_NT_GUEST_H
#include "xr_nt.h"
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Marshals 32-bit LE guest OBJECT_ATTRIBUTES, ANSI_STRING and IO_STATUS_BLOCK.
 * These helpers are for a guest-call dispatcher, not native xbox_* imports.
 * Guest open currently supports only XR_FILE_OPEN. Caller maps access/options,
 * rejects async/APC/root-handle/share modes it
 * cannot support, and handles the guest calling convention. */
XrNtStatus xr_nt_guest_attributes(XrNt *nt,XrMemory *mem,uint32_t attrs_va,uint32_t info_va);
XrNtStatus xr_nt_guest_delete(XrNt *nt,XrMemory *mem,uint32_t attrs_va);
XrNtStatus xr_nt_guest_open(XrNt *nt,XrMemory *mem,uint32_t handle_va,uint32_t attrs_va,uint32_t iosb_va,unsigned access,unsigned disposition);
XrNtStatus xr_nt_guest_transfer(XrNt *nt,XrMemory *mem,XrHandle handle,uint32_t iosb_va,uint32_t buffer_va,uint32_t bytes,uint32_t offset_va,bool write);
XrNtStatus xr_nt_guest_wait(XrNt *nt,XrMemory *mem,uint32_t object,bool keyed,uint32_t timeout_va);
#ifdef __cplusplus
}
#endif
#endif
