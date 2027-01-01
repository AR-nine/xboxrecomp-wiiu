#ifndef XR_APU_MMIO_H
#define XR_APU_MMIO_H
#include "xr_cafe_platform.h"
/* Both bank counts are segment counts, not packed descriptor words. */
static inline bool xr_ssl_ready(unsigned a,unsigned b){return a!=0 || b!=0;}
typedef struct XrApuMmio XrApuMmio;
XrApuMmio *xr_apu_mmio_create(XrMemory *m);
/* Scheduled audio periods, not completed DSP instructions. */
typedef struct {uint64_t vp_frames,gp_periods,ep_periods,gp_commands;uint32_t gp_reset,ep_reset;
    uint32_t ssl_packets,ssl_starvations,ssl_paced_periods,ssl_guarded_banks,ssl_burst_periods;} XrApuClock;
typedef int (*XrApuStreamSubmit)(const int16_t *,int);
void xr_apu_stream_set_sink(XrApuMmio *,XrApuStreamSubmit);
/* Optional live producer for a persistent SSL voice. Return a stable,
 * nonzero generation while more input is expected, zero on EOF/close.
 * Called under the APU lock. Use a nonblocking atomic read only. */
typedef uint32_t (*XrSslGeneration)(void);
bool xr_apu_watch_ssl(XrApuMmio *,unsigned voice,XrSslGeneration);
/* Rate-tagged streams allow 250 ms for a second bank on (re)start.
 * A zero generation releases the final tail. Other SSL retains guest pitch. */
bool xr_apu_watch_ssl_pcm(XrApuMmio *,unsigned voice,XrSslGeneration,unsigned hz);
typedef struct {
    uint64_t source_q16, output_frames;
    uint32_t prefill_periods, drains, reserves, single_bank_starts;
} XrSslPlayback;
bool xr_apu_ssl_playback(XrApuMmio *,unsigned voice,XrSslPlayback *);
/* Deterministic one-period PCM stream service; returns accepted output frames. */
unsigned xr_apu_stream_step(XrApuMmio *);
bool xr_apu_irq_pending(XrMemory *);
void xr_apu_tick(XrApuMmio *a);
bool xr_apu_clock(XrApuMmio *a,XrApuClock *out);
void xr_apu_mmio_destroy(XrApuMmio *a);
#endif
