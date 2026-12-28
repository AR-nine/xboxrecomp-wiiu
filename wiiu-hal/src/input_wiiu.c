#include "hal/input_wiiu.h"

#include <coreinit/mutex.h>
#include <coreinit/time.h>
#include <string.h>

static OSMutex input_lock;
static bool initialized;
static struct { VPADStatus data; bool valid; uint64_t next; HalButtonLatch latch; } vp;
static struct { KPADStatus data; bool valid; uint64_t next; HalButtonLatch latch; } kp[4];

static uint32_t buttons(uint32_t native,uint32_t a,uint32_t start) {
    return (native&a?HAL_INPUT_A:0)|(native&start?HAL_INPUT_START:0);
}
void hal_input_init(void) {
    OSInitMutex(&input_lock);memset(&vp,0,sizeof vp);memset(kp,0,sizeof kp);
    KPADInit();for(unsigned i=0;i<4;i++)KPADSetButtonProcMode(i,KPAD_BUTTON_PROC_MODE_TIGHT);initialized=true;
}
void hal_input_shutdown(void) { initialized=false;KPADShutdown(); }

/* Called with the same lock from the main loop or a guest-facing consumer.
 * NO_SAMPLES is not a disconnect; preserve the last valid held state. */
static void poll_locked(unsigned channel){
    uint64_t now=OSGetSystemTime(),period=OSMillisecondsToTicks(4);
    if(now>=vp.next){
        vp.next=now+period;VPADStatus data[8];VPADReadError err;
        int n=VPADRead(VPAD_CHAN_0,data,8,&err);
        if(n>0&&err==VPAD_READ_SUCCESS){
            uint32_t pressed=0;
            for(int i=0;i<n&&i<8;i++)pressed|=buttons(data[i].trigger,VPAD_BUTTON_A,VPAD_BUTTON_PLUS);
            vp.data=data[0];vp.valid=true;
            hal_button_latch_update(&vp.latch,buttons(vp.data.hold,VPAD_BUTTON_A,VPAD_BUTTON_PLUS),pressed);
        }else if(err!=VPAD_READ_NO_SAMPLES&&err!=VPAD_READ_BUSY){vp.valid=false;vp.latch=(HalButtonLatch){0};}
    }
    if(channel<4&&now>=kp[channel].next){
        kp[channel].next=now+period;KPADStatus data;KPADError err;
        if(KPADReadEx(channel,&data,1,&err)>0&&err==KPAD_ERROR_OK){
            uint32_t hold=data.hold,trigger=data.trigger,a=WPAD_BUTTON_A,start=WPAD_BUTTON_PLUS;
            if(data.extensionType==WPAD_EXT_PRO_CONTROLLER){hold=data.pro.hold;trigger=data.pro.trigger;a=WPAD_PRO_BUTTON_A;start=WPAD_PRO_BUTTON_PLUS;}
            else if(data.extensionType==WPAD_EXT_CLASSIC){hold=data.classic.hold;trigger=data.classic.trigger;a=WPAD_CLASSIC_BUTTON_A;start=WPAD_CLASSIC_BUTTON_PLUS;}
            kp[channel].data=data;kp[channel].valid=true;
            hal_button_latch_update(&kp[channel].latch,buttons(hold,a,start),buttons(trigger,a,start));
        }else if(err!=KPAD_ERROR_NO_SAMPLES&&err!=KPAD_ERROR_BUSY){kp[channel].valid=false;kp[channel].latch=(HalButtonLatch){0};}
    }
}
HalInputSnapshot hal_input_poll(unsigned channel) {
    HalInputSnapshot s={0};if(!initialized)return s;OSLockMutex(&input_lock);
    poll_locked(channel);s.vpad_valid=vp.valid;s.vpad=vp.data;
    /* UI edges are consumed separately from the guest latch. */
    vp.data.trigger=0;vp.data.release=0;
    if(channel<4){s.kpad_valid=kp[channel].valid;s.kpad=kp[channel].data;kp[channel].data.trigger=0;kp[channel].data.release=0;
        if(s.kpad.extensionType==WPAD_EXT_PRO_CONTROLLER){kp[channel].data.pro.trigger=0;kp[channel].data.pro.release=0;}
        else if(s.kpad.extensionType==WPAD_EXT_CLASSIC){kp[channel].data.classic.trigger=0;kp[channel].data.classic.release=0;}}
    OSUnlockMutex(&input_lock);return s;
}
bool hal_input_read_buttons(unsigned channel,HalPadSource source,uint32_t *out){
    if(!out)return false;
    *out=0;if(!initialized)return false;
    OSLockMutex(&input_lock);poll_locked(channel);bool valid=false;
    if(source==HAL_PAD_VPAD&&vp.valid){*out=hal_button_latch_read(&vp.latch);valid=true;}
    else if(source==HAL_PAD_KPAD&&channel<4&&kp[channel].valid){*out=hal_button_latch_read(&kp[channel].latch);valid=true;}
    OSUnlockMutex(&input_lock);return valid;
}
HalPlayerInput hal_input_route(const HalInputSnapshot *s,HalPadSource source) {
    HalPlayerInput p={0};
    p.source=source;
    if (source==HAL_PAD_VPAD && s->vpad_valid) {
        p.valid=true; p.vpad=&s->vpad;
    } else if (source==HAL_PAD_KPAD && s->kpad_valid) {
        p.valid=true; p.kpad=&s->kpad;
    }
    return p;
}
HalTouchEvent hal_input_touch(HalDisplayState *state,const HalInputSnapshot *s) {
    /* No calibration, hit-testing, or gestures while in two-player mode. */
    if (state->mode!=HAL_SINGLE || !s->vpad_valid)
        return hal_touch_event(state,false,false,0,0);
    const VPADTouchData *raw=&s->vpad.tpNormal;
    if (!raw->touched) return hal_touch_event(state,true,false,0,0);
    if (raw->validity!=VPAD_VALID) return hal_touch_event(state,false,false,0,0);
    VPADTouchData p={0};
    VPADGetTPCalibratedPointEx(VPAD_CHAN_0,VPAD_TP_854X480,&p,raw);
    return hal_touch_event(state,p.validity==VPAD_VALID,true,p.x,p.y);
}
