#include "xr_boot.h"
#include "xr_apu_port.h"
#include "apu_speakers.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
static bool physical(uint64_t a,size_t n,uint32_t *out){
    if(a>=UINT64_C(0x80000000)&&a<UINT64_C(0x84000000))a-=UINT64_C(0x80000000);
    if(a>=XR_RAM_BYTES||n>XR_RAM_BYTES-a)return false;
    *out=(uint32_t)a;return true;
}
bool xr_apu_dma_read(XrMemory *m,uint64_t a,void *out,size_t n){uint32_t p;return physical(a,n,&p)&&xr_memory_ram_read(m,p,out,n);}
bool xr_apu_dma_write(XrMemory *m,uint64_t a,const void *in,size_t n){uint32_t p;return physical(a,n,&p)&&xr_memory_ram_write(m,p,in,n);}
bool xr_apu_submit_pcm(XrMemory *m,uint64_t a,unsigned frames,XrPcmSubmit submit){
    if(!submit||!frames||frames>32)return false;
    uint8_t bytes[128];int16_t pcm[64];if(!xr_apu_dma_read(m,a,bytes,frames*4))return false;
    for(unsigned i=0;i<frames*2;i++){uint16_t u=(uint16_t)(bytes[2*i]|((uint16_t)bytes[2*i+1]<<8));pcm[i]=(int16_t)(u<=32767?u:(int32_t)u-65536);}
    return submit(pcm,(int)frames)!=0;
}
bool xr_apu_submit_bins(const float *bins,unsigned stride,unsigned frames,XrPcmSubmit submit){
    if(!bins||!submit||!frames||frames>32||stride<frames||stride>32)return false;
    apu_spk_map map;apu_spk_default_map(map);int16_t six[32][6],stereo[32][2];
    apu_spk_mix51(bins,(int)stride,map,NULL,six,(int)frames);apu_spk_downmix(six,stereo,(int)frames);
    return submit(&stereo[0][0],(int)frames)!=0;
}
bool xr_apu_decode_adpcm(const uint8_t *block,size_t bytes,unsigned ch,int16_t *out,size_t capacity){
    static const int steps[89]={
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
        157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
        3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
    static const int adjust[8]={-1,-1,-1,-1,2,4,6,8};
    if(!block||!out||(ch!=1&&ch!=2)||bytes!=36u*ch||capacity<XR_ADPCM_FRAMES*ch)return false;
    for(unsigned c=0;c<ch;c++){
        unsigned u=block[4*c]|(unsigned)block[4*c+1]<<8;
        int s=u<=32767?(int)u:(int)u-65536;
        int idx=block[4*c+2];if(idx>=128)idx-=256;if(idx<0)idx=0;if(idx>88)idx=88;
        out[c]=(int16_t)s;
        /* Eight groups of four bytes per channel, low nibble first.
         * Xbox uses 64 output frames including the predictor; last nibble is padding. */
        for(unsigned n=0;n<63;n++){
            unsigned b=block[4*ch+(n/8)*4*ch+4*c+(n%8)/2];
            unsigned code=(b>>((n&1)*4))&15;
            int step=steps[idx],delta=(step>>3)+((code&1)?step>>2:0)+((code&2)?step>>1:0)+((code&4)?step:0);
            s+=(code&8)?-delta:delta;if(s>32767)s=32767;if(s< -32768)s=-32768;
            idx+=adjust[code&7];if(idx<0)idx=0;if(idx>88)idx=88;
            out[(n+1)*ch+c]=(int16_t)s;
        }
    }
    return true;
}
typedef struct {XrApuVoiceConfig cfg;uint64_t cursor;bool active,cache_valid;uint32_t block_index;int16_t decoded[XR_ADPCM_FRAMES*2];} Voice;
struct XrApuVoices {XrMemory *memory;Voice voice[XR_APU_VOICES];};
XrApuVoices *xr_apu_voices_create(XrMemory *m){if(!m||!m->ram)return NULL;XrApuVoices *v=xr_boot_calloc("voices",1,sizeof *v);if(v)v->memory=m;return v;}
void xr_apu_voices_destroy(XrApuVoices *v){free(v);}
bool xr_apu_voice_start(XrApuVoices *v,unsigned i,const XrApuVoiceConfig *c){
    if(!v||i>=XR_APU_VOICES||!c||!c->frames||c->frames>XR_RAM_BYTES/2||(c->channels!=1&&c->channels!=2)||!c->step_q16||c->step_q16>16*65536||!isfinite(c->gain_l)||!isfinite(c->gain_r)||c->gain_l<0||c->gain_l>1||c->gain_r<0||c->gain_r>1)return false;
    if(c->loop&&(c->loop_start>=c->loop_end||c->loop_end>c->frames))return false;
    if(c->format!=XR_APU_PCM16&&c->format!=XR_APU_XBOX_ADPCM)return false;
    uint64_t bytes=c->format==XR_APU_XBOX_ADPCM?((uint64_t)c->frames+63)/64*36*c->channels:(uint64_t)c->frames*c->channels*2;
    uint32_t p;if(bytes>XR_RAM_BYTES||!physical(c->address,(size_t)bytes,&p)||!xr_ram_span(v->memory,p,(size_t)bytes))return false;
    v->voice[i]=(Voice){.cfg=*c,.active=true};return true;
}
void xr_apu_voice_stop(XrApuVoices *v,unsigned i){if(v&&i<XR_APU_VOICES)v->voice[i].active=false;}
bool xr_apu_voice_active(const XrApuVoices *v,unsigned i){return v&&i<XR_APU_VOICES&&v->voice[i].active;}
static bool stereo_sample(XrMemory *m,Voice *voice,uint32_t frame,float out[2]){
    const XrApuVoiceConfig *c=&voice->cfg;
    if(frame>=c->frames)return false;
    if(c->format==XR_APU_XBOX_ADPCM){
        uint32_t index=frame/XR_ADPCM_FRAMES;
        if(!voice->cache_valid||voice->block_index!=index){
            uint8_t block[72];unsigned size=36*c->channels;
            if(!xr_apu_dma_read(m,c->address+(uint64_t)index*size,block,size)||!xr_apu_decode_adpcm(block,size,c->channels,voice->decoded,XR_ADPCM_FRAMES*2))return false;
            voice->block_index=index;voice->cache_valid=true;
        }
        for(unsigned i=0;i<c->channels;i++)out[i]=voice->decoded[(frame%XR_ADPCM_FRAMES)*c->channels+i]/32768.f;
        if(c->channels==1)out[1]=out[0];
        return true;
    }
    uint8_t bytes[4];if(frame>=c->frames||!xr_apu_dma_read(m,c->address+(uint64_t)frame*c->channels*2,bytes,c->channels*2))return false;
    for(unsigned i=0;i<c->channels;i++){uint16_t u=(uint16_t)(bytes[i*2]|(uint16_t)bytes[i*2+1]<<8);out[i]=(u<=32767?(int32_t)u:(int32_t)u-65536)/32768.f;}
    if(c->channels==1)out[1]=out[0];
    return true;
}
bool xr_apu_voice_mix(XrApuVoices *v,unsigned frames,XrPcmSubmit submit){
    if(!v||!frames||frames>32||!submit)return false;
    Voice next[XR_APU_VOICES];memcpy(next,v->voice,sizeof next);float bins[32][32]={{0}};
    for(unsigned i=0;i<XR_APU_VOICES;i++){Voice *o=&next[i];if(!o->active)continue;const XrApuVoiceConfig *c=&o->cfg;
        uint64_t end=(uint64_t)(c->loop?c->loop_end:c->frames)<<16,start=(uint64_t)c->loop_start<<16;
        for(unsigned j=0;j<frames&&o->active;j++){uint32_t index=(uint32_t)(o->cursor>>16),following=index+1;
            if(following>=end>>16)following=c->loop?c->loop_start:index;
            float a[2],b[2];if(!stereo_sample(v->memory,o,index,a)||!stereo_sample(v->memory,o,following,b))return false;
            float frac=(unsigned)(o->cursor&65535)/65536.f;bins[0][j]+=(a[0]+(b[0]-a[0])*frac)*c->gain_l;bins[1][j]+=(a[1]+(b[1]-a[1])*frac)*c->gain_r;
            o->cursor+=c->step_q16;if(o->cursor>=end){if(c->loop)o->cursor=start+(o->cursor-end)%(end-start);else o->active=false;}
        }
    }
    if(!xr_apu_submit_bins(&bins[0][0],32,frames,submit))return false;
    memcpy(v->voice,next,sizeof next);return true;
}
