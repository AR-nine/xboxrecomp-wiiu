#ifndef HAL_XR_POOL_LIMITS_H
#define HAL_XR_POOL_LIMITS_H
#include <stdint.h>
#include <string.h>

enum { HAL_TEXTURE_CACHE_MAX=384u*1024u*1024u };
static inline unsigned hal_texture_budget(unsigned available){
    return available/2u>HAL_TEXTURE_CACHE_MAX?HAL_TEXTURE_CACHE_MAX:available/2u;
}
static inline int hal_texture_fits(unsigned resident,unsigned added,unsigned budget){
    return resident<=budget && added<=budget-resident;
}
/* Comparison only needs equality. Avoid a byte search after the first
 * differing word. The tail never touches the next mip or guest page. */
static inline int hal_texture_equal(const void *a,const void *b,size_t n){
    if(a==b)return 1;
    const uint8_t *x=a,*y=b;
    if(!(((uintptr_t)x|(uintptr_t)y)&3)){
        while(n>=32){
#if defined(__powerpc__)
            /* Two sequential streams compete for the Espresso data cache.
             * Hint four lines ahead without crossing the input span. */
            if(n>=160){
                __builtin_prefetch(x+128,0,1);
                __builtin_prefetch(y+128,0,1);
            }
#endif
            uint32_t diff=0;
#pragma GCC unroll 8
            for(unsigned j=0;j<32;j+=4){
                uint32_t u,v;
                memcpy(&u,__builtin_assume_aligned(x+j,4),4);
                memcpy(&v,__builtin_assume_aligned(y+j,4),4);
                diff|=u^v;
            }
            if(diff)return 0;
            x+=32;y+=32;n-=32;
        }
    }
    return !n||!memcmp(x,y,n);
}

/* Sample one 32-bit lane from each of eight spaced rows. A mismatch
 * rejects a stale key early. A sample hit alone never proves equality. */
static inline int hal_texture_rows_equal(const void *a,const void *b,size_t n,size_t pitch){
    if(a==b)return 1;
    if(pitch>=4&&pitch<=n/8&&n>=4096){
        const uint8_t *x=a,*y=b;
        size_t step=((n/8)/pitch)*pitch;
        for(unsigned k=0;k<8;k++){
            size_t off=k*step+((k*37u)%(pitch/4))*4;
            uint32_t u,v;
            memcpy(&u,x+off,4);memcpy(&v,y+off,4);
            if(u!=v)return 0;
        }
    }
    return hal_texture_equal(a,b,n);
}

/* Producer-only history. Two consecutive exact frames qualify a static
 * source. Audit every 16 frames, staggered by address. Interior changes
 * outside the probes may remain visible until the next audit. */
typedef struct {uint32_t frame;unsigned stable;} HalSourceAge;
static inline int hal_static_equal_min(size_t minimum,HalSourceAge *age,uint32_t frame,unsigned phase,
                                   int eligible,const uint8_t *ram,const uint8_t *copy,
                                   size_t n,unsigned *fast){
    unsigned gap=frame-age->frame;
    if(!eligible||n<minimum||n<16||gap>1)age->stable=0;
    if(age->stable>=2&&((frame+phase)&15u)){
        size_t offsets[]={0,4,((n-4)/2)&~3u,n-8,n-4};
        for(unsigned i=0;i<5;i++){
            uint32_t a,b;
            memcpy(&a,ram+offsets[i],4);memcpy(&b,copy+offsets[i],4);
            if(a!=b){age->stable=0;return 0;}
        }
        age->frame=frame;(*fast)++;
        return 1;
    }
    if(!hal_texture_rows_equal(ram,copy,n,128)){age->stable=0;return 0;}
    if(eligible&&n>=minimum&&n>=16&&(gap||!age->stable)&&age->stable<2)age->stable++;
    age->frame=frame;
    return 1;
}

static inline int hal_static_equal(HalSourceAge *age,uint32_t frame,unsigned phase,
                                   int eligible,const uint8_t *ram,const uint8_t *copy,
                                   size_t n,unsigned *fast){
    return hal_static_equal_min(4096,age,frame,phase,eligible,ram,copy,n,fast);
}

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

/* Halve speculative headroom on fragmentation. Always give the exact
 * aligned payload one attempt. Zero ends the bounded sequence. */
static inline unsigned hal_xr_retry_capacity(unsigned current,unsigned required){
    if(current<=required)return 0;
    unsigned half=(current/2)&~63u;
    return half>required?half:required;
}
#endif
