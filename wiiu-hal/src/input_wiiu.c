#include "hal/input_wiiu.h"

void hal_input_init(void) { KPADInit(); }
void hal_input_shutdown(void) { KPADShutdown(); }

HalInputSnapshot hal_input_poll(unsigned channel) {
    HalInputSnapshot s={0};
    VPADReadError err;
    s.vpad_valid=VPADRead(VPAD_CHAN_0,&s.vpad,1,&err)>0 &&
                 err==VPAD_READ_SUCCESS;
    if (channel<4)
        s.kpad_valid=KPADRead(channel,&s.kpad,1)>0;
    return s;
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
