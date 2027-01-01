#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Physical, half-open ranges within one synchronous push-buffer walk.
 * Holes between writes may be compared again. A nested walk invalidates
 * the outer history both on entry and on return. */
enum { XR_PB_WRITES=16 };
typedef struct {
    uint64_t epoch, floor;
    struct { uint32_t lo,hi; } ranges[XR_PB_WRITES];
} XrPbWrites;
static inline void xr_pb_writes_reset(XrPbWrites *w){
    w->floor=++w->epoch;
}
static inline void xr_pb_written(XrPbWrites *w,uint32_t lo,uint32_t hi){
    unsigned i=++w->epoch%XR_PB_WRITES;
    w->ranges[i].lo=lo;
    w->ranges[i].hi=hi;
}
static inline bool xr_pb_dirty_span(const XrPbWrites *w,uint64_t epoch,uint32_t base,
                                    uint32_t size,uint32_t *offset,uint32_t *length){
    if(!epoch||epoch<w->floor||w->epoch-epoch>XR_PB_WRITES||
       !size||size>UINT32_MAX-base)return false;
    uint32_t end=base+size,lo=end,hi=base;
    while(epoch!=w->epoch){
        unsigned i=++epoch%XR_PB_WRITES;
        uint32_t a=w->ranges[i].lo,b=w->ranges[i].hi;
        if(a>=end||b<=base)continue;
        if(a<lo)lo=a<base?base:a;
        if(b>hi)hi=b>end?end:b;
    }
    *offset=hi>lo?lo-base:0;
    *length=hi>lo?hi-lo:0;
    return true;
}
