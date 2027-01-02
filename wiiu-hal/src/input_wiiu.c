#include "hal/input_wiiu.h"
#include "hal/wii_remote.h"

#include <coreinit/mutex.h>
#include <coreinit/time.h>
#include <string.h>
#include <math.h>

static OSMutex input_lock;
static bool initialized;
static int primary=-2; /* first deliberate press, -1 = VPAD */
static int partner=-1;
static uint64_t pad_until;
static bool split;
static HalButtonLatch mirror[4];
void hal_input_split(bool active){
    if(!initialized)return;
    OSLockMutex(&input_lock);split=active;OSUnlockMutex(&input_lock);
}
static bool supported(unsigned ext){
    return ext==WPAD_EXT_CORE||ext==WPAD_EXT_NUNCHUK||
           ext==WPAD_EXT_CLASSIC||ext==WPAD_EXT_PRO_CONTROLLER;
}
static struct { VPADStatus data; bool valid; uint64_t next; HalButtonLatch latch; } vp;
static struct { KPADStatus data; bool valid; uint64_t next; HalButtonLatch latch; } kp[4];

static uint32_t buttons(uint32_t native,uint32_t a,uint32_t start) {
    return (native&a?HAL_INPUT_A:0)|(native&start?HAL_INPUT_START:0);
}
void hal_input_init(void) {
    OSInitMutex(&input_lock);memset(&vp,0,sizeof vp);memset(kp,0,sizeof kp);
    primary=-2;partner=-1;split=false;pad_until=0;memset(mirror,0,sizeof mirror);
    KPADInit();for(unsigned i=0;i<4;i++)KPADSetButtonProcMode(i,KPAD_BUTTON_PROC_MODE_TIGHT);initialized=true;
}
static uint64_t motor_until[4];
static int remote_channel[2]={-1,-1};
static void stop_remote(unsigned i){
    if(motor_until[i])WPADControlMotor((WPADChan)i,FALSE);
    motor_until[i]=0;
}
void hal_input_shutdown(void) {
    OSLockMutex(&input_lock);
    initialized=false;
    for(unsigned i=0;i<4;i++)stop_remote(i);
    remote_channel[0]=remote_channel[1]=-1;
    VPADStopMotor(VPAD_CHAN_0);
    OSUnlockMutex(&input_lock);
    KPADShutdown();
}
void hal_input_xid_rumble(unsigned port,uint16_t low,uint16_t high){
    if(port>1||!initialized)return;
    OSLockMutex(&input_lock);
    unsigned power=low>high?low:high;
    int ch=remote_channel[port];
    if(initialized&&ch>=0){
        if(power&&kp[ch].valid){
            WPADControlMotor((WPADChan)ch,TRUE);
            motor_until[ch]=OSGetSystemTime()+OSMillisecondsToTicks(250);
        }else stop_remote(ch);
    }else if(initialized&&vp.valid&&ch==-1){
        if(!power)VPADStopMotor(VPAD_CHAN_0);
        else{
            uint8_t pattern[15]={0};
            unsigned duty=1+(power>>13);
            for(unsigned i=0;i<24;i++)if(i%8<duty)pattern[i/8]|=0x80u>>(i%8);
            VPADControlMotor(VPAD_CHAN_0,pattern,24);
        }
    }
    OSUnlockMutex(&input_lock);
}

/* Called with the same lock from the main loop or a guest-facing consumer.
 * NO_SAMPLES is not a disconnect; preserve the last valid held state. */
static void poll_locked(unsigned channel){
    uint64_t now=OSGetSystemTime(),period=OSMillisecondsToTicks(4);
    for(unsigned i=0;i<4;i++)
        if(motor_until[i]&&(now>=motor_until[i]||!kp[i].valid))stop_remote(i);
    if(now>=vp.next){
        vp.next=now+period;VPADStatus data[8];VPADReadError err;
        int n=VPADRead(VPAD_CHAN_0,data,8,&err);
        if(n>0&&err==VPAD_READ_SUCCESS){
            uint32_t pressed=0;
            for(int i=0;i<n&&i<8;i++)pressed|=buttons(data[i].trigger,VPAD_BUTTON_A,VPAD_BUTTON_PLUS);
            if(pressed||data[0].hold||data[0].trigger||
               fabsf(data[0].leftStick.x)>.1f||fabsf(data[0].leftStick.y)>.1f||
               fabsf(data[0].rightStick.x)>.1f||fabsf(data[0].rightStick.y)>.1f){
                primary=-1;pad_until=now+OSMillisecondsToTicks(350);
            }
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
            if(data.extensionType==WPAD_EXT_NUNCHUK){
                hold|=data.nunchuk.hold;trigger|=data.nunchuk.trigger;
                a=WPAD_BUTTON_B;
            }
            if(data.extensionType==WPAD_EXT_CORE)a=WPAD_BUTTON_B;
            if(primary==-2&&supported(data.extensionType)&&(hold||trigger))primary=(int)channel;
            kp[channel].data=data;kp[channel].valid=supported(data.extensionType);
            hal_button_latch_update(&mirror[channel],buttons(hold,a,start),buttons(trigger,a,start));
            hal_button_latch_update(&kp[channel].latch,buttons(hold,a,start),buttons(trigger,a,start));
        }else if(err!=KPAD_ERROR_NO_SAMPLES&&err!=KPAD_ERROR_BUSY){kp[channel].valid=false;mirror[channel]=(HalButtonLatch){0};kp[channel].latch=(HalButtonLatch){0};}
    }
}
HalInputSnapshot hal_input_poll(unsigned channel) {
    HalInputSnapshot s={0};if(!initialized)return s;OSLockMutex(&input_lock);
    s.kpad_channel=-1;
    if(channel==HAL_KPAD_ANY){
        for(unsigned i=0;i<4;i++){
            poll_locked(i);
            if(kp[i].valid){s.kpad_mask|=1u<<i;if(channel==HAL_KPAD_ANY)channel=i;}
        }
    }else poll_locked(channel);
    s.vpad_valid=vp.valid;s.vpad=vp.data;
    /* UI edges are consumed separately from the guest latch. */
    vp.data.trigger=0;vp.data.release=0;
    if(channel<4){s.kpad_channel=channel;s.kpad_valid=kp[channel].valid;s.kpad=kp[channel].data;kp[channel].data.trigger=0;kp[channel].data.release=0;
        if(s.kpad.extensionType==WPAD_EXT_NUNCHUK){kp[channel].data.nunchuk.trigger=0;kp[channel].data.nunchuk.release=0;}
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
/* The XID packet is byte-oriented; signed stick axes are explicitly LE. */
static void axis(uint8_t *out,float x){
    if(!isfinite(x))x=0;
    if(x>1)x=1;else if(x< -1)x=-1;
    int16_t v=(int16_t)(x<0?x*32768.f:x*32767.f);
    out[0]=(uint8_t)v;out[1]=(uint8_t)((uint16_t)v>>8);
}
static uint8_t pressure(float x){return !isfinite(x)||x<=0?0:x>=1?255:(uint8_t)(x*255.f);}
bool hal_input_xid_report(void *context,uint8_t out[20]){
    bool second=context!=NULL;if(!out)return false;memset(out,0,20);out[1]=20;
    if(!initialized)return false;
    OSLockMutex(&input_lock);poll_locked(0);
    uint32_t hold=0,latch=0;float sticks[4]={0},lt=0,rt=0;
    bool valid=false;const uint32_t *map=NULL;
    static const uint32_t vmap[]={VPAD_BUTTON_UP,VPAD_BUTTON_DOWN,VPAD_BUTTON_LEFT,VPAD_BUTTON_RIGHT,VPAD_BUTTON_PLUS,VPAD_BUTTON_MINUS,VPAD_BUTTON_STICK_L,VPAD_BUTTON_STICK_R,VPAD_BUTTON_A,VPAD_BUTTON_B,VPAD_BUTTON_X,VPAD_BUTTON_Y,VPAD_BUTTON_R,VPAD_BUTTON_L};
    static const uint32_t pmap[]={WPAD_PRO_BUTTON_UP,WPAD_PRO_BUTTON_DOWN,WPAD_PRO_BUTTON_LEFT,WPAD_PRO_BUTTON_RIGHT,WPAD_PRO_BUTTON_PLUS,WPAD_PRO_BUTTON_MINUS,WPAD_PRO_BUTTON_STICK_L,WPAD_PRO_BUTTON_STICK_R,WPAD_PRO_BUTTON_A,WPAD_PRO_BUTTON_B,WPAD_PRO_BUTTON_X,WPAD_PRO_BUTTON_Y,WPAD_PRO_BUTTON_R,WPAD_PRO_BUTTON_L};
    for(unsigned k=1;k<4;k++)poll_locked(k);
    int first=primary;
    /* With VPAD present the remote always owns XID 1. In a single view
     * the same sample may also feed XID 0, with independent edge latches. */
    if(vp.valid)first=-1;
    if(first>=0&&!kp[first].valid)first=primary=-2;
    if(first<0&&!vp.valid){
        for(int k=0;k<4;k++)if(kp[k].valid){first=k;break;}
    }
    if(first>=0&&vp.valid)partner=-1;
    else if(partner<0||partner==first||!kp[partner].valid){
        partner=-2;
        for(int k=0;k<4;k++)if(k!=first&&kp[k].valid){partner=k;break;}
    }
    bool duplicate=!second&&vp.valid&&partner>=0&&
        hal_input_mirror(split,OSGetSystemTime()>=pad_until,kp[partner].valid);
    if(!second&&!duplicate)for(unsigned k=0;k<4;k++)mirror[k].pending=0;
    int selected=(second||duplicate)?partner:first;
    if(selected==-2&&!second&&vp.valid)selected=-1;
    remote_channel[second?1:0]=selected;
    if(selected==-1&&vp.valid){
        const VPADStatus *s=&vp.data;map=vmap;hold=s->hold;latch=hal_button_latch_read(&vp.latch);
        sticks[0]=s->leftStick.x;sticks[1]=s->leftStick.y;sticks[2]=s->rightStick.x;sticks[3]=s->rightStick.y;
        lt=(hold&VPAD_BUTTON_ZL)!=0;rt=(hold&VPAD_BUTTON_ZR)!=0;valid=true;
    }else for(unsigned i=0;i<4&&!valid;i++){
        if((int)i!=selected||!kp[i].valid)continue;const KPADStatus *s=&kp[i].data;
        if(s->extensionType==WPAD_EXT_PRO_CONTROLLER){map=pmap;hold=s->pro.hold;
            sticks[0]=s->pro.leftStick.x;sticks[1]=s->pro.leftStick.y;sticks[2]=s->pro.rightStick.x;sticks[3]=s->pro.rightStick.y;
            lt=(hold&WPAD_PRO_BUTTON_ZL)!=0;rt=(hold&WPAD_PRO_BUTTON_ZR)!=0;
        }else if(!hal_wii_controls(s,&map,&hold,sticks,&lt,&rt))continue;
        remote_channel[second?1:0]=(int)i;
        latch=hal_button_latch_read(duplicate?&mirror[i]:&kp[i].latch);valid=true;
    }
    if(valid){
        for(unsigned i=0;i<8;i++)if(hold&map[i])out[2]|=1u<<i;
        for(unsigned i=8;i<14;i++)if(hold&map[i])out[i-4]=255;
        if(latch&HAL_INPUT_A)out[4]=255;
        if(latch&HAL_INPUT_START)out[2]|=0x10;
        out[10]=pressure(lt);out[11]=pressure(rt);
        for(unsigned i=0;i<4;i++)axis(out+12+2*i,sticks[i]);
    }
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
