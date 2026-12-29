#ifndef XR_PROFILE_H
#define XR_PROFILE_H
#include <stdint.h>
typedef struct {uint64_t start;unsigned slot;int sampled;} XrProfileScope;
XrProfileScope xr_profile_enter(uint32_t va);
void xr_profile_leave(XrProfileScope *scope);
#define XR_PROFILE_SCOPE(va) XrProfileScope _xr_profile_scope __attribute__((cleanup(xr_profile_leave)))=xr_profile_enter(va)
/* Producer calls under PFIFO serialization. Completed frame timings travel
 * through the HAL queue. The remaining calls belong to the presenter. */
void xr_profile_dma_begin(void);
void xr_profile_dma_end(void);
void xr_profile_flip(uint64_t *guest,uint64_t *dma);
void xr_profile_present(uint64_t guest,uint64_t dma,uint64_t decode,
                        uint64_t submit,uint64_t bind);
void xr_profile_audio(uint64_t ticks);
typedef struct {
    uint64_t guest,nv2a,tex,gx2,apu,decode,bind;
    unsigned frames;
} XrFrameProfile;
XrFrameProfile xr_profile_interval(void);
#endif
