#ifndef HAL_GX2_CLIP_EXPORTS_H
#define HAL_GX2_CLIP_EXPORTS_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Latte CF pairs are stored little-endian even on Espresso. This is
 * deliberately limited to a straight-line fetch + POS0 + PARAM0/1 VS.
 * Never walk an arbitrary program as CF (ALU and TEX clauses are data).
 * Each export class has just one DONE, on its last export. */
static inline bool hal_gx2_normalize_clip_exports(void *program,size_t bytes){
    uint32_t w[8];
    if(!program||bytes!=sizeof w)return false;
    memcpy(w,program,sizeof w);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    for(unsigned i=0;i<8;i++)w[i]=__builtin_bswap32(w[i]);
#endif
    const uint32_t barrier=1u<<31,done=0x28u<<23,exp=0x27u<<23;
    const uint32_t last=1u<<21,elem=3u<<30,gpr=0x7fu<<15,swizzle=0xfffu;
    if(w[0]||(w[1]&~barrier)!=(0x13u<<23))return false; /* CALL_FS */
    const unsigned dst[]={1u<<13|60u,2u<<13,2u<<13|1u};
    for(unsigned i=0;i<3;i++){
        /* Require the faulty double-DONE form and simple, direct exports.
         * Keep source registers, destination slots and component masks. */
        if((w[2+i*2]&~(elem|gpr))!=dst[i]||
           (w[3+i*2]&~(barrier|swizzle))!=(done|(i==2?last:0)))return false;
    }
    w[1]|=barrier;
    for(unsigned i=0;i<3;i++){
        w[2+i*2]|=elem;
        w[3+i*2]=(w[3+i*2]&swizzle)|barrier|(i==1?exp:done)|(i==2?last:0);
    }
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    for(unsigned i=0;i<8;i++)w[i]=__builtin_bswap32(w[i]);
#endif
    memcpy(program,w,sizeof w);
    return true;
}

/* Legacy clip shader: TEX, ALU, one four-component PIX0 export. Match
 * the whole CF prefix so ALU/TEX payload or unrelated exports cannot
 * be mistaken for the malformed ELEM_SIZE. CF words are little-endian. */
static inline bool hal_gx2_normalize_clip_pixel(void *program,size_t bytes){
    static const uint8_t prefix[]={
        0x30,0,0,0, 0,0,0xc0,0x80, 0x20,0,0,0, 0,0,0x0c,0xa0,
        0,0,0,0, 0x88,0x06,0x20,0x94
    };
    if(!program||bytes!=400||memcmp(program,prefix,sizeof prefix))return false;
    ((uint8_t *)program)[19]=0xc0; /* PIX0.ELEM_SIZE = 3 */
    return true;
}
#endif
