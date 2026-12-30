#ifndef HAL_XR_POOL_LIMITS_H
#define HAL_XR_POOL_LIMITS_H

/* Budget only optional storage. Keep active target dimensions, the
 * guest address space and the per-frame command limits independent. */
typedef struct {
    unsigned texture_bytes,arena_bytes,seed_bytes;
    unsigned display_slots,cube_slots;
} HalXrPoolLimits;

static inline HalXrPoolLimits hal_xr_pool_limits(unsigned heap_bytes){
    const unsigned mib=1024u*1024u;
    if(heap_bytes>=512u*mib)
        return (HalXrPoolLimits){48*mib,48*mib,8*mib,4,12};
    if(heap_bytes>=256u*mib)
        return (HalXrPoolLimits){24*mib,24*mib,4*mib,4,6};
    /* Keep the scene, both scanouts and one complete reflection cube. */
    return (HalXrPoolLimits){12*mib,12*mib,2*mib,3,6};
}

/* Already allocated BC surfaces may need eight times the source bytes.
 * Borrow only the resident expansion cost and release it under pressure. */
static inline unsigned hal_xr_texture_retention(unsigned base,unsigned extra,int pressure){
    const unsigned cap=64u*1024u*1024u;
    if(!base||pressure||base>=cap)return base;
    return base+(extra>cap-base?cap-base:extra);
}

/* Halve speculative headroom on fragmentation. Always give the exact
 * aligned payload one attempt. Zero ends the bounded sequence. */
static inline unsigned hal_xr_retry_capacity(unsigned current,unsigned required){
    if(current<=required)return 0;
    unsigned half=(current/2)&~63u;
    return half>required?half:required;
}
#endif
