#ifndef XR_RAM_SCALAR_H
#define XR_RAM_SCALAR_H
#include "xr_cafe_platform.h"
#include <string.h>
/* Canonical RAM, physical and WC apertures. Aligned scalar accesses never
 * cross a page. All other cases retain the checked, wrapping bus path.
 * Kernel data is excluded so KeTickCount snapshots and all future live
 * exports retain their existing semantics. No permissions are cached. */
static inline unsigned xr_ram_protection_rights(uint8_t p){
    switch(p){case 0:return 7;case 1:return 0;case 2:return XR_ACCESS_READ;
    case 4:return XR_ACCESS_READ|XR_ACCESS_WRITE;case 0x10:return XR_ACCESS_EXECUTE;
    case 0x20:return XR_ACCESS_READ|XR_ACCESS_EXECUTE;case 0x40:return 7;default:return 0;}
}
static inline uint8_t *xr_ram_scalar_ptr(XrMemory *m,uint32_t a,unsigned n,unsigned access){
    if(!m||!m->ram||(n!=1&&n!=2&&n!=4&&n!=8)||(a&(n-1)))return NULL;
    /* One mask and range comparison for canonical RAM and its mirror.
     * Only the WC aperture may pass the second unsigned range check. */
    uint32_t off=a&0x7fffffffu;
    if(__builtin_expect(off>=XR_KERNEL_DATA_BASE,0)){
        off=a-0xf0000000u;
        if(off>=XR_KERNEL_DATA_BASE)return NULL;
    }
    if(m->page_protect){
        uint8_t p=__atomic_load_n(m->page_protect+(off>>12),__ATOMIC_ACQUIRE);
        /* Default and read/write pages share one test. Specialize the
         * constant access modes emitted for guest loads and stores. */
        if(__builtin_expect((p&~4u)!=0,0)&&p!=0x40){
            if(access==XR_ACCESS_WRITE)return NULL;
            if(access==XR_ACCESS_READ){
                if(p!=2&&p!=0x20)return NULL;
            }else if((xr_ram_protection_rights(p)&access)!=access)return NULL;
        }
    }
    return m->ram+off;
}
/* memcpy avoids type aliasing UB; known aligned addresses and byte swaps
 * lower to lhbrx/lwbrx and sthbrx/stwbrx on devkitPPC. */
static inline uint64_t xr_ram_scalar_read(const uint8_t *p,unsigned n){
    if(n==1)return *p;
    if(n==2){uint16_t x;memcpy(&x,__builtin_assume_aligned(p,2),2);return __builtin_bswap16(x);}
    if(n==4){uint32_t x;memcpy(&x,__builtin_assume_aligned(p,4),4);return __builtin_bswap32(x);}
    uint64_t x;memcpy(&x,__builtin_assume_aligned(p,8),8);return __builtin_bswap64(x);
}
static inline void xr_ram_scalar_write(uint8_t *p,unsigned n,uint64_t v){
    if(n==1){*p=(uint8_t)v;return;}
    if(n==2){uint16_t x=__builtin_bswap16((uint16_t)v);memcpy(__builtin_assume_aligned(p,2),&x,2);return;}
    if(n==4){uint32_t x=__builtin_bswap32((uint32_t)v);memcpy(__builtin_assume_aligned(p,4),&x,4);return;}
    uint64_t x=__builtin_bswap64(v);memcpy(__builtin_assume_aligned(p,8),&x,8);
}
#endif
