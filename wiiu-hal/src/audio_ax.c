#include "hal/audio_ax.h"
#include <sndcore2/core.h>
#include <sndcore2/voice.h>
#include <coreinit/cache.h>
#include <coreinit/time.h>
#include <malloc.h>
#include <string.h>
#include <math.h>
enum { DEVICE_FRAMES=4096, QUEUE_FRAMES=16384 };
typedef struct {
    AXVoice *v[2];
    int16_t *pcm[2];
    int16_t source[QUEUE_FRAMES][2];
    uint8_t valid[DEVICE_FRAMES];
    size_t head,tail,count,staged;
    uint32_t previous,previous_loop;
    uint64_t played;
    unsigned underruns,rate;
    bool active,owns_ax,started,dry,expected;
    float gain;
} Audio;
static Audio a;

static bool setup_voice(unsigned c){
    AXVoice *v=a.v[c]=AXAcquireVoice(20,NULL,NULL);
    if(!v)return false;
    AXVoiceOffsets o={AX_VOICE_FORMAT_LPCM16,AX_VOICE_LOOP_ENABLED,0,DEVICE_FRAMES-1,0,a.pcm[c]};
    AXSetVoiceOffsets(v,&o);
    AXSetVoiceSrcType(v,AX_VOICE_SRC_TYPE_LINEAR);
    if(AXSetVoiceSrcRatio(v,(float)a.rate/(float)AXGetInputSamplesPerSec())!=AX_VOICE_RATIO_RESULT_SUCCESS)return false;
    AXVoiceVeData ve={0x8000,0};AXSetVoiceVe(v,&ve);
    AXVoiceDeviceMixData tv[6]={0},drc[4]={0};
    tv[c].bus[0].volume=0x8000;drc[c].bus[0].volume=0x8000;
    if(AXSetVoiceDeviceMix(v,AX_DEVICE_TYPE_TV,0,tv)!=AX_RESULT_SUCCESS)return false;
    /* TV is mandatory; DRC audio availability can depend on the host setting. */
    (void)AXSetVoiceDeviceMix(v,AX_DEVICE_TYPE_DRC,0,drc);
    return true;
}
static void fill_slot(unsigned i){
    int16_t l=0,r=0;
    if(a.count){l=a.source[a.tail][0];r=a.source[a.tail][1];a.tail=(a.tail+1)%QUEUE_FRAMES;a.count--;a.valid[i]=1;a.staged++;}
    else a.valid[i]=0;
    a.pcm[0][i]=l;a.pcm[1][i]=r;
}
bool hal_audio_ax_init(unsigned hz){
    if(a.active||!(hz==44100||hz==48000))return false;
    memset(&a,0,sizeof a);a.rate=hz;a.gain=1;
    a.owns_ax=!AXIsInit();
    if(a.owns_ax){AXInitParams p={0};p.renderer=AX_INIT_RENDERER_48KHZ;p.pipeline=AX_INIT_PIPELINE_SINGLE;AXInitWithParams(&p);}
    if(!AXIsInit()||!AXGetInputSamplesPerSec())goto fail;
    for(unsigned c=0;c<2;c++){
        a.pcm[c]=memalign(64,DEVICE_FRAMES*sizeof(int16_t));
        if(!a.pcm[c])goto fail;
        memset(a.pcm[c],0,DEVICE_FRAMES*sizeof(int16_t));DCFlushRange(a.pcm[c],DEVICE_FRAMES*sizeof(int16_t));
        if(!setup_voice(c))goto fail;
    }
    a.active=true;return true;
fail:
    hal_audio_ax_shutdown();return false;
}
static void begin_if_ready(void){
    if(a.started||!a.count)return;
    for(unsigned i=0;i<DEVICE_FRAMES;i++)fill_slot(i);
    for(unsigned c=0;c<2;c++)DCFlushRange(a.pcm[c],DEVICE_FRAMES*sizeof(int16_t));
    a.previous=0;a.previous_loop=AXGetVoiceLoopCount(a.v[0]);a.started=true;a.dry=false;
    AXSetVoiceState(a.v[0],AX_VOICE_STATE_PLAYING);AXSetVoiceState(a.v[1],AX_VOICE_STATE_PLAYING);
}
void hal_audio_ax_pump(void){
    if(!a.active)return;
    if(!a.started){begin_if_ready();return;}
    uint32_t now=AXGetVoiceCurrentOffsetEx(a.v[0],a.pcm[0]);
    uint32_t loops=AXGetVoiceLoopCount(a.v[0]);
    if(now>=DEVICE_FRAMES)return;
    uint32_t wrap=loops-a.previous_loop;
    uint64_t elapsed=(uint64_t)wrap*DEVICE_FRAMES+now;
    if(elapsed<a.previous){/* Some implementations report a modulo offset without loop count. */
        elapsed+=DEVICE_FRAMES;
    }
    elapsed-=a.previous;
    if(elapsed>=DEVICE_FRAMES){
        /* Playback overran the refill budget. Stop before reusing device data.
         * Account at most the actual staged frames; further loops replay stale bytes. */
        a.played+=a.staged;a.staged=0;memset(a.valid,0,sizeof a.valid);
        if(!a.expected&&!a.dry)a.underruns++;
        a.dry=true;a.started=false;
        for(unsigned c=0;c<2;c++){AXSetVoiceState(a.v[c],AX_VOICE_STATE_STOPPED);AXSetVoiceCurrentOffset(a.v[c],0);}
        return;
    }
    if(!elapsed)return;
    unsigned i=a.previous;
    for(uint32_t n=0;n<(uint32_t)elapsed;n++){
        if(a.valid[i]){a.played++;a.staged--;a.dry=false;}
        else if(!a.dry){if(!a.expected)a.underruns++;a.dry=true;}
        fill_slot(i);i=(i+1)%DEVICE_FRAMES;
    }
    /* Flush only consumed spans, split at the device-ring wrap. */
    unsigned first=(unsigned)elapsed;
    if(first>DEVICE_FRAMES-a.previous)first=DEVICE_FRAMES-a.previous;
    for(unsigned c=0;c<2;c++){
        DCFlushRange(a.pcm[c]+a.previous,first*sizeof(int16_t));
        if(elapsed>first)DCFlushRange(a.pcm[c],((unsigned)elapsed-first)*sizeof(int16_t));
    }
    a.previous=now;a.previous_loop=loops;
}
bool hal_audio_ax_submit_samples(const int16_t *samples,size_t frames){
    if(!a.active||(!samples&&frames)||frames>QUEUE_FRAMES)return false;
    hal_audio_ax_pump();
    if(frames>QUEUE_FRAMES-a.count)return false;
    for(size_t i=0;i<frames;i++){
        a.source[a.head][0]=samples[i*2];a.source[a.head][1]=samples[i*2+1];
        a.head=(a.head+1)%QUEUE_FRAMES;a.count++;
    }
    if(frames)a.expected=false;
    begin_if_ready();return true;
}
size_t hal_audio_ax_queued_samples(void){hal_audio_ax_pump();return a.count+a.staged;}
uint64_t hal_audio_ax_samples_played(void){hal_audio_ax_pump();return a.played;}
unsigned hal_audio_ax_underruns(void){hal_audio_ax_pump();return a.underruns;}
void hal_audio_ax_set_gain(float g){if(!a.active||!isfinite(g))return;a.gain=g<0?0:g>1?1:g;AXVoiceVeData ve={(uint16_t)(a.gain*32768.f),0};for(unsigned c=0;c<2;c++)if(a.v[c])AXSetVoiceVe(a.v[c],&ve);}
void hal_audio_ax_expect_drain(void){a.expected=true;}
void hal_audio_ax_shutdown(void){
    for(unsigned c=0;c<2;c++){
        if(a.v[c]){AXSetVoiceState(a.v[c],AX_VOICE_STATE_STOPPED);AXFreeVoice(a.v[c]);}
        free(a.pcm[c]);
    }
    if(a.owns_ax&&AXIsInit())AXQuit();
    memset(&a,0,sizeof a);
}
