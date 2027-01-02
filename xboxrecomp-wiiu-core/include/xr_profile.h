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
void xr_profile_flip(uint64_t *guest,uint64_t *dma,uint64_t phases[9]);
void xr_profile_batch(uint64_t total,uint64_t interp);
void xr_profile_method(unsigned phase,uint64_t ticks);
void xr_profile_present(uint64_t guest,uint64_t dma,uint64_t decode,
                        uint64_t submit,uint64_t bind,const uint64_t phases[17]);
void xr_profile_audio(uint64_t ticks);
void xr_profile_video_decode(uint64_t ticks);
void xr_profile_video_convert(uint32_t dst,uint64_t ticks);
void xr_profile_video_upload(uint32_t offset,uint64_t ticks);
typedef struct {
    uint64_t guest,nv2a,tex,gx2,apu,decode,bind,parse,vertex,state,wait,interp,unpack,submit;
    uint64_t pack,target,draw,fence,other,lookup,snapshot,cube,flush,upload;
    uint64_t tv_misc,drc,scan,finish;
    uint64_t xmv_ff,xmv_yuv,xmv_upload;
    unsigned frames;
} XrFrameProfile;
XrFrameProfile xr_profile_interval(void);
#endif
