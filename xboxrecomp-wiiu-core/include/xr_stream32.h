#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* Validated planes share a common index origin. Order contains only
 * unique vertex IDs, in first-use order. The producer owns the target
 * until the resulting draw is published to the GX2 frame queue. */
typedef struct {
    const uint8_t *pos,*color,*normal,*uv;
    unsigned pos_stride,color_stride,normal_stride,uv_stride;
    uint32_t fog;
} XrIndexedPlanes;

/* Raw little-endian positions/UVs, RGB fog, native BGRA/RGBA diffuse, CMP11:11:10.
 * No guest pointers survive this snapshot. Extreme and nonfinite values
 * go to the checked float path, retaining its rejection diagnostics. */
static inline bool xr_stream32_pack(uint32_t dst[8],const uint8_t *p,
        const uint8_t *color,const uint8_t *normal,const uint8_t *uv,
        uint32_t fog){
    memcpy(dst,p,12);
    if(uv)memcpy(dst+6,uv,8);
    else dst[6]=dst[7]=0;
    const uint8_t *bytes=(const uint8_t *)dst;
    if((bytes[3]&127)>=95||(bytes[7]&127)>=95||(bytes[11]&127)>=95||
       (bytes[27]&127)>=95||(bytes[31]&127)>=95)return false;
    uint8_t *c=(uint8_t *)(dst+3);
    c[0]=(uint8_t)fog;c[1]=(uint8_t)(fog>>8);c[2]=(uint8_t)(fog>>16);c[3]=255;
    if(!color){c[4]=c[5]=c[6]=0;c[7]=255;}
    else memcpy(c+4,color,4);
    if(normal)memcpy(dst+5,normal,4);else dst[5]=0;
    return true;
}

/* No tagged lookup or duplicate work in this loop. The Fetch Shader
 * consumes the little-endian floats, normalized color and CMP bytes. */
static __attribute__((noinline,unused)) bool xr_stream32_gather(uint32_t *restrict dst,
        const XrIndexedPlanes *p,const uint16_t *order,unsigned low,unsigned n){
    /* Hoist stream selection and stride arithmetic out of common
     * interleaved draws. The separate bases were checked as individual
     * spans, so never read padding or a disabled attribute. */
    const unsigned stride=p->pos_stride;
    const uint8_t *pos=p->pos,*uv=p->uv,*color=p->color,*normal=p->normal;
    const uint32_t fog=p->fog;
    if(uv && p->uv_stride==stride && (!color||p->color_stride==stride) &&
       (!normal||p->normal_stride==stride)){
        for(unsigned i=0;i<n;i++,dst+=8){
            const unsigned off=(order[i]-low)*stride;
            if(!xr_stream32_pack(dst,pos+off,color?color+off:NULL,
                                 normal?normal+off:NULL,uv+off,fog))return false;
        }
        return true;
    }
    for(unsigned i=0;i<n;i++,dst+=8){
        unsigned j=order[i]-low;
        if(!xr_stream32_pack(dst,pos+j*stride,
           color?color+j*p->color_stride:NULL,
           normal?normal+j*p->normal_stride:NULL,
           uv?uv+j*p->uv_stride:NULL,fog))return false;
    }
    return true;
}
