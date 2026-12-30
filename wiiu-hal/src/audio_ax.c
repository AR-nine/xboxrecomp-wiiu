#include "hal/audio_ax.h"
#include <sndcore2/core.h>
#include <sndcore2/voice.h>
#include <coreinit/cache.h>
#include <coreinit/mutex.h>
#include <malloc.h>
#include <string.h>
#include <math.h>

enum { DEVICE_FRAMES=HAL_AX_BUFFER_FRAMES*HAL_AX_BUFFER_COUNT, QUEUE_FRAMES=4*DEVICE_FRAMES };
typedef struct {
    AXVoice *v[2];
    int16_t *pcm[2];
    int16_t source[QUEUE_FRAMES][2];
    size_t head,tail,count,staged;
    uint32_t previous,previous_loop;
    HalAudioAxStats stats;
    unsigned underruns,rate;
    bool active,owns_ax,registered,started,dry,expected;
} Audio;
static Audio a;
/* The producer is serialized by the adapter. AX never waits for it and
 * never takes the adapter mutex, including while that mutex covers shutdown. */
static OSMutex ring;
static bool prepared;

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


/* Flush only the spans the CPU actually changed, including wraparound. */
static void flush(unsigned offset,unsigned n){
    unsigned first=n;
    if(first>DEVICE_FRAMES-offset)first=DEVICE_FRAMES-offset;
    for(unsigned c=0;c<2;c++){
        if(first)DCFlushRange(a.pcm[c]+offset,first*sizeof(int16_t));
        if(n>first)DCFlushRange(a.pcm[c],(n-first)*sizeof(int16_t));
    }
}

static void pump_locked(void){
    unsigned now=0;
    if(a.started){
        uint32_t loops=AXGetVoiceLoopCount(a.v[0]);
        now=AXGetVoiceCurrentOffsetEx(a.v[0],a.pcm[0]);
        if(now>=DEVICE_FRAMES||loops!=AXGetVoiceLoopCount(a.v[0]))return;
        uint64_t elapsed=(uint64_t)(loops-a.previous_loop)*DEVICE_FRAMES+now;
        if(elapsed<a.previous)elapsed+=DEVICE_FRAMES;
        elapsed-=a.previous;
        /* Valid PCM is one contiguous interval starting at previous. Clear
         * it as AX retires it, so an empty source feeds silence on wrap. */
        unsigned used=elapsed<a.staged?(unsigned)elapsed:(unsigned)a.staged;
        for(unsigned i=0;i<used;i++){
            unsigned index=(a.previous+i)%DEVICE_FRAMES;
            if(a.pcm[0][index]||a.pcm[1][index])a.stats.nonzero++;
            a.pcm[0][index]=a.pcm[1][index]=0;
        }
        flush(a.previous,used);
        a.stats.delivered+=used;
        a.staged-=used;
        if(used)a.dry=false;
        if(elapsed>used&&!a.dry){
            if(!a.expected)a.underruns++;
            a.dry=true;
        }
        a.previous=now;
        a.previous_loop=loops;
    }
    if(!a.count)return;
    /* At the AX frame boundary append just beyond the pending samples.
     * A short submission must not insert a full ring of silence. */
    unsigned first=(now+a.staged)%DEVICE_FRAMES;
    unsigned frames=DEVICE_FRAMES-a.staged;
    if(frames>a.count)frames=a.count;
    for(unsigned i=0;i<frames;i++){
        unsigned index=(first+i)%DEVICE_FRAMES;
        a.pcm[0][index]=a.source[a.tail][0];
        a.pcm[1][index]=a.source[a.tail][1];
        a.tail=(a.tail+1)%QUEUE_FRAMES;
    }
    flush(first,frames);
    a.count-=frames;
    a.staged+=frames;
    if(!a.started){
        a.previous_loop=AXGetVoiceLoopCount(a.v[0]);
        a.started=true;
        AXSetVoiceState(a.v[0],AX_VOICE_STATE_PLAYING);
        AXSetVoiceState(a.v[1],AX_VOICE_STATE_PLAYING);
    }
}

static void audio_frame(void){
    if(!OSTryLockMutex(&ring))return;
    if(a.active){
        a.stats.callbacks++;
        pump_locked();
    }
    OSUnlockMutex(&ring);
}

bool hal_audio_ax_init(unsigned hz){
    if(!prepared){OSInitMutex(&ring);prepared=true;}
    if(a.active||!(hz==44100||hz==48000))return false;
    a.rate=hz;
    a.owns_ax=!AXIsInit();
    if(a.owns_ax){AXInitParams p={0};p.renderer=AX_INIT_RENDERER_48KHZ;p.pipeline=AX_INIT_PIPELINE_SINGLE;AXInitWithParams(&p);}
    if(!AXIsInit()||!AXGetInputSamplesPerSec())goto fail;
    for(unsigned c=0;c<2;c++){
        a.pcm[c]=memalign(64,DEVICE_FRAMES*sizeof(int16_t));
        if(!a.pcm[c])goto fail;
        memset(a.pcm[c],0,DEVICE_FRAMES*sizeof(int16_t));DCFlushRange(a.pcm[c],DEVICE_FRAMES*sizeof(int16_t));
        if(!setup_voice(c))goto fail;
    }
    /* App callbacks coexist with other users of AXRegisterFrameCallback. */
    a.registered=AXRegisterAppFrameCallback(audio_frame)==AX_RESULT_SUCCESS;
    OSLockMutex(&ring);
    a.active=true;
    OSUnlockMutex(&ring);
    return true;
fail:
    hal_audio_ax_shutdown();return false;
}

void hal_audio_ax_pump(void){
    if(!prepared)return;
    OSLockMutex(&ring);
    /* Keep the manual pump for hosts with no free AX callback slots. */
    if(a.active&&!a.registered)pump_locked();
    OSUnlockMutex(&ring);
}

bool hal_audio_ax_submit_samples(const int16_t *samples,size_t frames){
    if(!prepared||(!samples&&frames)||frames>QUEUE_FRAMES)return false;
    OSLockMutex(&ring);
    bool ok=a.active&&frames<=QUEUE_FRAMES-a.count;
    if(ok&&frames){
        size_t first=QUEUE_FRAMES-a.head;
        if(first>frames)first=frames;
        memcpy(a.source+a.head,samples,first*sizeof a.source[0]);
        if(first<frames)memcpy(a.source,samples+2*first,(frames-first)*sizeof a.source[0]);
        a.head=(a.head+frames)%QUEUE_FRAMES;
        a.count+=frames;
        a.expected=false;
        if(!a.registered)pump_locked();
    }
    OSUnlockMutex(&ring);
    return ok;
}
HalAudioAxStats hal_audio_ax_stats(void){
    if(!prepared)return (HalAudioAxStats){0};
    OSLockMutex(&ring);
    HalAudioAxStats s=a.stats;
    OSUnlockMutex(&ring);
    return s;
}
size_t hal_audio_ax_queued_samples(void){
    if(!prepared)return 0;
    OSLockMutex(&ring);
    size_t n=a.count+a.staged;
    OSUnlockMutex(&ring);
    return n;
}
uint64_t hal_audio_ax_samples_played(void){return hal_audio_ax_stats().delivered;}
unsigned hal_audio_ax_underruns(void){
    if(!prepared)return 0;
    OSLockMutex(&ring);
    unsigned n=a.underruns;
    OSUnlockMutex(&ring);
    return n;
}
void hal_audio_ax_set_gain(float g){
    if(!a.active||!isfinite(g))return;
    g=g<0?0:g>1?1:g;
    AXVoiceVeData ve={(uint16_t)(g*32768.f),0};
    for(unsigned c=0;c<2;c++)AXSetVoiceVe(a.v[c],&ve);
}
void hal_audio_ax_expect_drain(void){
    if(!prepared)return;
    OSLockMutex(&ring);a.expected=true;OSUnlockMutex(&ring);
}
void hal_audio_ax_shutdown(void){
    if(!prepared)return;
    /* Quiesce the consumer before releasing either voice. Never hold ring
     * while registering/deregistering callbacks or waiting for AXQuit. */
    OSLockMutex(&ring);
    a.active=false;
    OSUnlockMutex(&ring);
    if(a.registered)AXDeregisterAppFrameCallback(audio_frame);
    for(unsigned c=0;c<2;c++){
        if(a.v[c]){AXSetVoiceState(a.v[c],AX_VOICE_STATE_STOPPED);AXFreeVoice(a.v[c]);}
        free(a.pcm[c]);
    }
    if(a.owns_ax&&AXIsInit())AXQuit();
    OSLockMutex(&ring);memset(&a,0,sizeof a);OSUnlockMutex(&ring);
}
