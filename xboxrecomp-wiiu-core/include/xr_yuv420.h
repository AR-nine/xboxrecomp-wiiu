#ifndef XR_YUV420_H
#define XR_YUV420_H
#include <stdint.h>
#include <string.h>

/* Q15 limited-range 4:2:0. Guest stores little-endian ARGB words.
 * Width must be divisible by four, height by two. Planes must be disjoint. */
static inline uint32_t xr_yuv_byte(int q){
    if((unsigned)q<256u*32768u)return (unsigned)q>>15;
    return q<0?0u:255u;
}
static inline void xr_yuv420_argb(const uint8_t *y,const uint8_t *u,const uint8_t *v,
        unsigned width,unsigned height,unsigned yp,unsigned cp,uint8_t *restrict dst,unsigned dp){
    for(unsigned row=0;row<height;row+=2){
        for(unsigned col=0;col<width;col+=4){
            uint32_t yy[2];
            memcpy(yy,y+row*yp+col,4);
            memcpy(yy+1,y+(row+1)*yp+col,4);
            #pragma GCC unroll 2
            for(unsigned k=0;k<2;k++){
                unsigned pos=(row/2)*cp+col/2+k;
                int a=u[pos]-128,b=v[pos]-128;
                int blue=66126*a,green=-26640*b-12812*a,red=52298*b;
                #pragma GCC unroll 2
                for(unsigned j=0;j<2;j++){
                    #pragma GCC unroll 2
                    for(unsigned i=0;i<2;i++){
                        unsigned x=2*k+i;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
                        unsigned shift=24-8*x;
#else
                        unsigned shift=8*x;
#endif
                        int l=((int)((yy[j]>>shift)&255)-16)*38139;
                        uint32_t pixel=0xff000000u|xr_yuv_byte(l+blue)|
                            (xr_yuv_byte(l+green)<<8)|(xr_yuv_byte(l+red)<<16);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
                        pixel=__builtin_bswap32(pixel);
#endif
                        memcpy(dst+(row+j)*dp+4*(col+x),&pixel,4);
                    }
                }
            }
        }
    }
}
#endif
