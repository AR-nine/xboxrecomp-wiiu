#ifndef XR_GAME_HLE_H
#define XR_GAME_HLE_H
#include "xr_icall.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional port entry point, linked directly into the default program.
 * Called after generated registration and before sealing the table. */
bool game_hle_hooks(void);

/* Only valid on the installer thread inside the registration callback.
 * Replacements use the generated void(void) ABI, including guest RET. */
bool xr_register_hle_hook(uint32_t va, XrManualGuestFn native_fn);

/* Custom entry points may invoke the same transactional registration.
 * Call at most once successfully per table, before starting any workers. */
bool xr_icall_install_hle(XrIcallTable *table, bool (*install)(void));

/* For opted-in direct function entries. NULL means run translated code. */
XrManualGuestFn xr_lookup_hle_hook(XrIcallTable *table, uint32_t va);

#ifdef __cplusplus
}
#endif
#endif
