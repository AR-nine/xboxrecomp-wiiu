#ifndef HAL_ENDIANNESS_H
#define HAL_ENDIANNESS_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <float.h>

_Static_assert(sizeof(float)==4 && FLT_RADIX==2 && FLT_MANT_DIG==24,
               "IEEE binary32 required");
_Static_assert(sizeof(double)==8 && DBL_MANT_DIG==53,
               "IEEE binary64 required");

/* Unaligned-safe, aliasing-safe byte operations. Optimizers can lower these
 * into native loads/byte-reverse instructions where alignment permits.
 * These functions are for byte storage, not MMIO or atomic operations. */
static inline uint16_t hal_load_le16(const void *p) {
    const uint8_t *b=p;
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1]<<8));
}
static inline uint32_t hal_load_le32(const void *p) {
    const uint8_t *b=p;
    return (uint32_t)b[0] | ((uint32_t)b[1]<<8) |
           ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
}
static inline uint64_t hal_load_le64(const void *p) {
    const uint8_t *b=p;
    return (uint64_t)hal_load_le32(b) | ((uint64_t)hal_load_le32(b+4)<<32);
}
static inline void hal_store_le16(void *p,uint16_t v) {
    uint8_t *b=p; b[0]=(uint8_t)v; b[1]=(uint8_t)(v>>8);
}
static inline void hal_store_le32(void *p,uint32_t v) {
    uint8_t *b=p;
    for (unsigned i=0;i<4;i++) b[i]=(uint8_t)(v>>(8*i));
}
static inline void hal_store_le64(void *p,uint64_t v) {
    uint8_t *b=p; hal_store_le32(b,(uint32_t)v);
    hal_store_le32(b+4,(uint32_t)(v>>32));
}
static inline float hal_load_lef32(const void *p) {
    uint32_t v=hal_load_le32(p); float f; memcpy(&f,&v,sizeof f); return f;
}
static inline double hal_load_lef64(const void *p) {
    uint64_t v=hal_load_le64(p); double f; memcpy(&f,&v,sizeof f); return f;
}
static inline void hal_store_lef32(void *p,float f) {
    uint32_t v; memcpy(&v,&f,sizeof v); hal_store_le32(p,v);
}
static inline void hal_store_lef64(void *p,double f) {
    uint64_t v; memcpy(&v,&f,sizeof v); hal_store_le64(p,v);
}
/* A checked byte-buffer range, deliberately NOT a console address mapper. */
typedef struct { uint8_t *data; size_t size; } HalByteRegion;
static inline uint8_t *hal_region_span(HalByteRegion r, size_t offset, size_t n) {
    if (!r.data || offset>r.size || n>r.size-offset) return NULL;
    return r.data+offset;
}
#endif
