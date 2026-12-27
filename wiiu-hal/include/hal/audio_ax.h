#ifndef HAL_AUDIO_AX_H
#define HAL_AUDIO_AX_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
/* Single owner-thread interface. Counts are stereo frames at the source
 * rate, not scalar samples. Call pump at least once per video frame. */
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
