#ifndef XR_PROFILE_H
#define XR_PROFILE_H
#include <stdint.h>
typedef struct {uint64_t start;unsigned slot;int sampled;} XrProfileScope;
XrProfileScope xr_profile_enter(uint32_t va);
void xr_profile_leave(XrProfileScope *scope);
#define XR_PROFILE_SCOPE(va) XrProfileScope _xr_profile_scope __attribute__((cleanup(xr_profile_leave)))=xr_profile_enter(va)
#endif
