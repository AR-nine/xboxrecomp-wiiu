#pragma once
#include <padscore/kpad.h>
#include <stdbool.h>
#include <math.h>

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
    return false;
}
