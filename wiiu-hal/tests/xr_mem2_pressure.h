#ifndef XR_MEM2_PRESSURE_H
#define XR_MEM2_PRESSURE_H

#include <coreinit/memdefaultheap.h>
#include "hal/gx2_wiiu.h"

/* Test only. Hold real default-heap allocations while the renderer runs.
 * Secure a contiguous safety margin before taking any ballast, even if
 * MEM2 heap accounting is unavailable. Never write to these regions. */
enum { XR_PRESSURE_BLOCK_MIB=32, XR_PRESSURE_BLOCKS=16 };
typedef struct {
    void *blocks[XR_PRESSURE_BLOCKS];
    unsigned count;
} XrMem2Pressure;

static inline unsigned xr_mem2_press(XrMem2Pressure *p){
    const unsigned mib=1024u*1024u;
    void *reserve=MEMAllocFromDefaultHeapEx(256u*mib,4096);
    if(!reserve)return 0;
    while(p->count<XR_PRESSURE_BLOCKS){
        void *block=MEMAllocFromDefaultHeapEx(XR_PRESSURE_BLOCK_MIB*mib,4096);
        if(!block)break;
        p->blocks[p->count++]=block;
    }
    MEMFreeToDefaultHeap(reserve);
    return p->count*XR_PRESSURE_BLOCK_MIB;
}

static inline void xr_mem2_release(XrMem2Pressure *p){
    while(p->count)MEMFreeToDefaultHeap(p->blocks[--p->count]);
}
#endif
