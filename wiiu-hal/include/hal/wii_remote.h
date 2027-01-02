#pragma once
#include <padscore/kpad.h>
#include <stdbool.h>
#include <math.h>

/* With the D-pad on the left the longitudinal axis measures roll. */
static inline float hal_remote_steer(float y){
    if(!isfinite(y)||fabsf(y)<=.10f)return 0;
    float x=fminf(1.f,(fabsf(y)-.10f)/.60f);
    return copysignf(x*x*(3.f-2.f*x),y);
}

/* Map Classic and Classic Pro to the same XID axes. Digital shoulders
 * also supply full travel on devices without analogue trigger sensors. */
static inline bool hal_wii_controls(const KPADStatus *s,const uint32_t **map,
    uint32_t *hold,float sticks[4],float *lt,float *rt){
    static const uint32_t cmap[]={WPAD_CLASSIC_BUTTON_UP,WPAD_CLASSIC_BUTTON_DOWN,WPAD_CLASSIC_BUTTON_LEFT,WPAD_CLASSIC_BUTTON_RIGHT,WPAD_CLASSIC_BUTTON_PLUS,WPAD_CLASSIC_BUTTON_MINUS,0,0,WPAD_CLASSIC_BUTTON_A,WPAD_CLASSIC_BUTTON_B,WPAD_CLASSIC_BUTTON_X,WPAD_CLASSIC_BUTTON_Y,0,0};
    if(s->extensionType==WPAD_EXT_CLASSIC){
        *map=cmap;*hold=s->classic.hold;
        sticks[0]=s->classic.leftStick.x;sticks[1]=s->classic.leftStick.y;
        sticks[2]=s->classic.rightStick.x;sticks[3]=s->classic.rightStick.y;
        *lt=(*hold&(WPAD_CLASSIC_BUTTON_ZL|WPAD_CLASSIC_BUTTON_L))?1.f:s->classic.leftTrigger;
        *rt=(*hold&(WPAD_CLASSIC_BUTTON_ZR|WPAD_CLASSIC_BUTTON_R))?1.f:s->classic.rightTrigger;
        return true;
    }
    if(s->extensionType==WPAD_EXT_NUNCHUK){
        static const uint32_t nmap[]={WPAD_BUTTON_UP,WPAD_BUTTON_DOWN,WPAD_BUTTON_LEFT,
            WPAD_BUTTON_RIGHT,WPAD_BUTTON_PLUS,WPAD_BUTTON_MINUS,0,0,
            WPAD_BUTTON_B,0,WPAD_BUTTON_C,0,0,0};
        sticks[2]=sticks[3]=0;
        *map=nmap;*hold=s->hold|s->nunchuk.hold;
        sticks[0]=s->nunchuk.stick.x;sticks[1]=s->nunchuk.stick.y;
        *lt=!!(*hold&WPAD_BUTTON_Z);*rt=!!(*hold&WPAD_BUTTON_A);
        return true;
    }
    if(s->extensionType==WPAD_EXT_CORE){
        static const uint32_t remote[]={WPAD_BUTTON_RIGHT,WPAD_BUTTON_LEFT,WPAD_BUTTON_UP,
            WPAD_BUTTON_DOWN,WPAD_BUTTON_PLUS,WPAD_BUTTON_MINUS,0,0,
            WPAD_BUTTON_B,WPAD_BUTTON_1,WPAD_BUTTON_A,0,0,0};
        sticks[1]=sticks[2]=sticks[3]=0;
        *map=remote;*hold=s->hold;
        sticks[0]=hal_remote_steer(s->acc.y);
        *rt=!!(*hold&WPAD_BUTTON_2);*lt=!!(*hold&WPAD_BUTTON_1);
        return true;
    }
    return false;
}
