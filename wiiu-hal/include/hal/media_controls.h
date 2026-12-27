#ifndef HAL_MEDIA_CONTROLS_H
#define HAL_MEDIA_CONTROLS_H
#include "hal/display_state.h"
typedef struct {
    void *context;
    void (*previous)(void *);
    void (*next)(void *);
    void (*toggle_pause)(void *);
    void (*volume)(void *,float);
} HalMediaCallbacks;
/* No touch action is allowed in 2P, even if an event was queued earlier. */
static inline void hal_media_touch(HalFramePlan plan,HalTouchEvent e,const HalMediaCallbacks *c){
    if(!c||!plan.overlay_touch||plan.drc_view!=HAL_VIEW_AUXILIARY||!e.active||e.y<415||e.y>470)return;
    if(e.x>=34&&e.x<=119&&e.pressed){if(c->previous)c->previous(c->context);}
    else if(e.x>=136&&e.x<=222&&e.pressed){if(c->toggle_pause)c->toggle_pause(c->context);}
    else if(e.x>=239&&e.x<=324&&e.pressed){if(c->next)c->next(c->context);}
    else if(e.x>=367&&e.x<=786&&c->volume)c->volume(c->context,(e.x-367)/419.f);
}
#endif
