#ifndef HAL_DISPLAY_STATE_H
#define HAL_DISPLAY_STATE_H
#include <stdbool.h>
#include <stdint.h>

enum { HAL_TV_WIDTH=1280, HAL_TV_HEIGHT=720,
       HAL_DRC_WIDTH=854, HAL_DRC_HEIGHT=480 };
typedef enum { HAL_SINGLE, HAL_TWO_PLAYER } HalMode;
typedef enum { HAL_VIEW_PRIMARY, HAL_VIEW_AUXILIARY, HAL_VIEW_SECOND_PLAYER } HalView;
typedef enum { HAL_PAD_NONE, HAL_PAD_VPAD, HAL_PAD_KPAD } HalPadSource;
typedef struct {
    HalMode mode;
    bool touch_armed;
    bool touch_down;
} HalDisplayState;
typedef struct {
    HalView tv_view, drc_view;
    HalPadSource player1, player2;
    bool auxiliary_view, overlay, overlay_touch;
} HalFramePlan;
typedef struct { bool active, pressed, released; uint16_t x,y; } HalTouchEvent;

static inline HalDisplayState hal_display_init(void) {
    return (HalDisplayState){HAL_SINGLE,false,false};
}
/* Set once before sampling/dispatch and building a frame, on owner thread. */
static inline void hal_display_mode(HalDisplayState *state,HalMode mode) {
    if (state->mode!=mode) {
        state->mode=mode;
        state->touch_armed=false;
        state->touch_down=false;
    }
}
static inline HalFramePlan hal_display_plan(const HalDisplayState *state) {
    if (state->mode==HAL_TWO_PLAYER)
        return (HalFramePlan){HAL_VIEW_PRIMARY,HAL_VIEW_SECOND_PLAYER,
            HAL_PAD_KPAD,HAL_PAD_VPAD,false,false,false};
    return (HalFramePlan){HAL_VIEW_PRIMARY,HAL_VIEW_AUXILIARY,
        HAL_PAD_VPAD,HAL_PAD_NONE,true,true,true};
}
/* Invalid samples cannot create actions; on returning from 2P, a real
 * released touch sample is required before accepting a new gesture. */
static inline HalTouchEvent hal_touch_event(HalDisplayState *state,
    bool sample_valid,bool down,uint16_t x,uint16_t y) {
    HalTouchEvent e={0};
    if (state->mode!=HAL_SINGLE) {
        state->touch_armed=false; state->touch_down=false; return e;
    }
    if (!sample_valid) return e;
    if (!down) {
        e.released=state->touch_down;
        state->touch_down=false; state->touch_armed=true; return e;
    }
    if (!state->touch_armed || x>=HAL_DRC_WIDTH || y>=HAL_DRC_HEIGHT) return e;
    e.active=true; e.pressed=!state->touch_down; e.x=x; e.y=y;
    state->touch_down=true;
    return e;
}
#endif
