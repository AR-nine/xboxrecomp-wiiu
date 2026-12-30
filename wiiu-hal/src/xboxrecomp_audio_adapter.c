#include "hal/xboxrecomp_adapter.h"
#include "apu_xaudio2.h"
#include "xbox_soundtrack.h"
#include "hal/audio_ax.h"
#include <coreinit/mutex.h>
#include <math.h>
static OSMutex lock;
static bool prepared,active;
static float gain=1;
static HalMediaCallbacks transport;
void hal_xr_audio_prepare(void){if(!prepared){OSInitMutex(&lock);prepared=true;}}
int xa2_probe_channels(void){return 2;}
void xa2_request_channels(int n){(void)n;/* device advertises stereo only */}
int xa2_channels(void){return 2;}
int xa2_init(void){if(!prepared)return 0;OSLockMutex(&lock);if(!active){active=hal_audio_ax_init(48000);if(active)hal_audio_ax_set_gain(gain);}int r=active;OSUnlockMutex(&lock);return r;}
void xa2_shutdown(void){if(!prepared)return;OSLockMutex(&lock);if(active)hal_audio_ax_shutdown();active=false;OSUnlockMutex(&lock);}
int xa2_is_active(void){if(!prepared)return 0;OSLockMutex(&lock);int r=active;OSUnlockMutex(&lock);return r;}
int xa2_submit_samples(const int16_t *s,int n){if(!prepared||n<=0||!s)return 0;OSLockMutex(&lock);int r=active&&hal_audio_ax_submit_samples(s,(size_t)n);OSUnlockMutex(&lock);return r;}
void xa2_set_gain(float g){if(!prepared||!isfinite(g))return;OSLockMutex(&lock);gain=g<0?0:g>1?1:g;if(active)hal_audio_ax_set_gain(gain);OSUnlockMutex(&lock);}
void hal_xr_audio_pump(void){if(!prepared)return;OSLockMutex(&lock);if(active)hal_audio_ax_pump();OSUnlockMutex(&lock);}
int xa2_get_buffer_size(void){return HAL_AX_BUFFER_FRAMES;}
int xa2_get_buffer_count(void){return HAL_AX_BUFFER_COUNT;}
int xa2_queued_samples(void){if(!prepared)return 0;OSLockMutex(&lock);int r=active?(int)hal_audio_ax_queued_samples():0;OSUnlockMutex(&lock);return r;}
void xa2_expect_drain(void){if(!prepared)return;OSLockMutex(&lock);if(active)hal_audio_ax_expect_drain();OSUnlockMutex(&lock);}
unsigned xa2_underruns(void){if(!prepared)return 0;OSLockMutex(&lock);unsigned r=active?hal_audio_ax_underruns():0;OSUnlockMutex(&lock);return r;}
uint64_t xa2_samples_played(void){if(!prepared)return 0;OSLockMutex(&lock);uint64_t r=active?hal_audio_ax_samples_played():0;OSUnlockMutex(&lock);return r;}
void hal_xr_audio_set_transport(const HalMediaCallbacks *t){transport=t?*t:(HalMediaCallbacks){0};}
HalMediaCallbacks hal_xr_audio_media_callbacks(void){return transport;}
bool hal_xr_soundtrack_info(char *dir,size_t cap,int *soundtracks,int *songs){
    xbox_SoundtrackInfo(dir,cap,soundtracks,songs);return xbox_SoundtrackActive()!=0;
}
