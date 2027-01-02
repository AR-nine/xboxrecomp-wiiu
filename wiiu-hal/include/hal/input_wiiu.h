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
    unsigned kpad_mask;
    int kpad_channel;
} HalInputSnapshot;
typedef struct {
    HalPadSource source;
    bool valid;
    const VPADStatus *vpad;
    const KPADStatus *kpad;
} HalPlayerInput;

/* Normalized Xbox-style A/Start bits, independent from GX2.
 * Latch captures transitions until a consumer reads, even after release. */
enum { HAL_INPUT_A=1, HAL_INPUT_START=2 };
typedef struct { uint32_t held,pending; } HalButtonLatch;
static inline void hal_button_latch_update(HalButtonLatch *l,uint32_t held,uint32_t pressed){
    l->pending|=(held&~l->held)|pressed;l->held=held;
}
static inline uint32_t hal_button_latch_read(HalButtonLatch *l){
    uint32_t result=l->held|l->pending;l->pending=0;return result;
}
bool hal_input_read_buttons(unsigned kpad_channel,HalPadSource source,uint32_t *buttons);
/* One XID packet, VPAD preferred, otherwise a compatible KPAD. */
bool hal_input_xid_report(void *context,uint8_t report[20]);
void hal_input_init(void);
void hal_input_split(bool active);
static inline bool hal_input_mirror(bool split,bool pad_idle,bool remote_active){
    return !split&&pad_idle&&remote_active;
}
void hal_input_shutdown(void);
enum { HAL_KPAD_ANY=4 };
HalInputSnapshot hal_input_poll(unsigned kpad_channel);
HalPlayerInput hal_input_route(const HalInputSnapshot *input, HalPadSource source);
HalTouchEvent hal_input_touch(HalDisplayState *state,const HalInputSnapshot *input);
#endif
