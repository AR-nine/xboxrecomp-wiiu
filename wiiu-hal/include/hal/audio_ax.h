#ifndef HAL_AUDIO_AX_H
#define HAL_AUDIO_AX_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
/* Capacity, not a pre-roll requirement. */
enum { HAL_AX_BUFFER_FRAMES=1024, HAL_AX_BUFFER_COUNT=8 };
/* Producer and lifecycle calls are serialized by the owner. The AX app
 * callback consumes stereo frames at source rate independently of GX2.
 * Keep calling pump as a fallback if AX has no free callback slot. */
typedef struct {
    uint64_t delivered,nonzero; /* Source frames retired by AX, before gain. */
    uint32_t callbacks;
} HalAudioAxStats;
HalAudioAxStats hal_audio_ax_stats(void);
bool hal_audio_ax_init(unsigned source_hz);
void hal_audio_ax_shutdown(void);
void hal_audio_ax_pump(void);
bool hal_audio_ax_submit_samples(const int16_t *interleaved,size_t frames);
size_t hal_audio_ax_queued_samples(void);
uint64_t hal_audio_ax_samples_played(void);
unsigned hal_audio_ax_underruns(void);
void hal_audio_ax_set_gain(float gain);
void hal_audio_ax_expect_drain(void);
#endif
