#ifndef HAL_INPUT_WIIU_H
#define HAL_INPUT_WIIU_H
#include <vpad/input.h>
#include <padscore/kpad.h>
#include "hal/display_state.h"

/* Native snapshots; never reinterpret these as another platform's structs. */
typedef struct {
    bool vpad_valid, kpad_valid;
    VPADStatus vpad;
    KPADStatus kpad;
} HalInputSnapshot;
typedef struct {
    HalPadSource source;
    bool valid;
    const VPADStatus *vpad;
    const KPADStatus *kpad;
} HalPlayerInput;

void hal_input_init(void);
void hal_input_shutdown(void);
HalInputSnapshot hal_input_poll(unsigned kpad_channel);
HalPlayerInput hal_input_route(const HalInputSnapshot *input, HalPadSource source);
HalTouchEvent hal_input_touch(HalDisplayState *state,const HalInputSnapshot *input);
#endif
