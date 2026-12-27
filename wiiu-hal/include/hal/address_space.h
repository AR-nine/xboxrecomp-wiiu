#ifndef HAL_ADDRESS_SPACE_H
#define HAL_ADDRESS_SPACE_H
#include "hal/endianness.h"

/* A bounded 32-bit logical address window, not a guest console mapper.
 * All reads are little-endian byte accesses; failed accesses cannot modify RAM. */
typedef struct { uint32_t base; HalByteRegion bytes; } HalAddressWindow;
static inline uint8_t *hal_address_span(HalAddressWindow w,uint32_t addr,size_t n) {
    if (addr<w.base || (uint64_t)n>UINT64_C(0x100000000)-(uint64_t)addr)
        return NULL;
    return hal_region_span(w.bytes,(size_t)(addr-w.base),n);
}
#define HAL_READ_FN(suffix,type,reader) \
static inline bool hal_addr_read_##suffix(HalAddressWindow w,uint32_t a,type *v){ \
    uint8_t *p=hal_address_span(w,a,sizeof(type)); if(!p||!v)return false; \
    *v=reader(p); return true; }
#define HAL_WRITE_FN(suffix,type,writer) \
static inline bool hal_addr_write_##suffix(HalAddressWindow w,uint32_t a,type v){ \
    uint8_t *p=hal_address_span(w,a,sizeof(type)); if(!p)return false; \
    writer(p,v); return true; }
HAL_READ_FN(u16,uint16_t,hal_load_le16)
HAL_READ_FN(u32,uint32_t,hal_load_le32)
HAL_READ_FN(u64,uint64_t,hal_load_le64)
HAL_READ_FN(f32,float,hal_load_lef32)
HAL_READ_FN(f64,double,hal_load_lef64)
HAL_WRITE_FN(u16,uint16_t,hal_store_le16)
HAL_WRITE_FN(u32,uint32_t,hal_store_le32)
HAL_WRITE_FN(u64,uint64_t,hal_store_le64)
HAL_WRITE_FN(f32,float,hal_store_lef32)
HAL_WRITE_FN(f64,double,hal_store_lef64)
#undef HAL_READ_FN
#undef HAL_WRITE_FN
static inline bool hal_addr_read_u8(HalAddressWindow w,uint32_t a,uint8_t *out){
    uint8_t *p=hal_address_span(w,a,1);if(!p||!out)return false;*out=*p;return true;
}
static inline bool hal_addr_write_u8(HalAddressWindow w,uint32_t a,uint8_t v){
    uint8_t *p=hal_address_span(w,a,1);if(!p)return false;*p=v;return true;
}
#endif
