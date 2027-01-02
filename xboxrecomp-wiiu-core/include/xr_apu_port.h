#ifndef XR_APU_PORT_H
#define XR_APU_PORT_H
#include "xr_cafe_platform.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef int (*XrPcmSubmit)(const int16_t *,int);
/* Physical RAM only, no alias masking of arbitrary MMIO or 64-bit addresses. */
bool xr_apu_dma_read(XrMemory *mem,uint64_t phys,void *out,size_t length);
bool xr_apu_dma_write(XrMemory *mem,uint64_t phys,const void *in,size_t length);
/* Decode one already-produced PCM16 stereo block from LE guest RAM.
 * Caller binds xa2_submit_samples or another synchronous consumer. max 32 frames. */
bool xr_apu_submit_pcm(XrMemory *mem,uint64_t phys,unsigned frames,XrPcmSubmit submit);
/* Actual upstream speaker routing/downmix, native floats, 32 bins, <=32 frames. */
bool xr_apu_submit_bins(const float *bins,unsigned stride,unsigned frames,XrPcmSubmit submit);
/* Owner-thread voice subset. Caller supplies decoded voice descriptors;
 * no MCPX register/envelope/HRTF emulation here. */
#define XR_APU_VOICES 32u
#define XR_ADPCM_FRAMES 64u
typedef enum { XR_APU_PCM16=0, XR_APU_XBOX_ADPCM=1 } XrApuFormat;
/* Decode a complete 36-byte-per-channel Xbox IMA block, interleaved PCM16.
 * Output capacity is in int16_t elements, not bytes. */
bool xr_apu_decode_adpcm(const uint8_t *block,size_t bytes,unsigned channels,int16_t *out,size_t capacity);
/* Optional executable override of the static voice decoder. Same contract
 * as xr_apu_decode_adpcm, called under the VP lock without allocation. */
bool xr_port_decode_adpcm(const uint8_t *block,size_t bytes,unsigned channels,int16_t *out,size_t capacity);
/* A native mix callback may handle a complete static SFX run. The source
 * mapping lasts just for the call. map() returns a validated 4 KiB guest
 * page or NULL. Output is interleaved signed stereo, accumulated without
 * clipping until the AX sink combines it with SSL. The callback owns no
 * guest state. Return false only before writing any samples. */
typedef struct { uint64_t period; int32_t pcm[64]; } XrSfxPeriod;
typedef struct {
    const uint8_t *(*map)(void *context,uint32_t page_offset);
    void *context;
    uint32_t base,position,loop_start,end;
    uint32_t phase_q21,step_q21;
    unsigned left_q15,right_q15,channels;
    bool loop;
    XrApuFormat format;
} XrSfxRun;
bool xr_port_mix_sfx(const XrSfxRun *run,XrSfxPeriod *ring,unsigned capacity,
                     uint64_t first,unsigned count);
typedef struct XrApuVoices XrApuVoices;
typedef struct {uint64_t address;uint32_t frames,loop_start,loop_end,step_q16;unsigned channels;bool loop;float gain_l,gain_r;XrApuFormat format;} XrApuVoiceConfig;
XrApuVoices *xr_apu_voices_create(XrMemory *mem);
void xr_apu_voices_destroy(XrApuVoices *voices);
bool xr_apu_voice_start(XrApuVoices *voices,unsigned voice,const XrApuVoiceConfig *config);
void xr_apu_voice_stop(XrApuVoices *voices,unsigned voice);
bool xr_apu_voice_active(const XrApuVoices *voices,unsigned voice);
/* Cursors commit only on successful submit; DSP limiter state is upstream
 * global and is not rolled back on a failed sink submission. */
bool xr_apu_voice_mix(XrApuVoices *voices,unsigned frames,XrPcmSubmit submit);
#ifdef __cplusplus
}
#endif
#endif
