#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* Raw little-endian positions/UVs, RGB fog, BGRA diffuse, CMP11:11:10.
 * No guest pointers survive this snapshot. Extreme and nonfinite values
 * go to the checked float path, retaining its rejection diagnostics. */
static inline bool xr_stream32_pack(uint32_t dst[8],const uint8_t *p,
        const uint8_t *color,bool rgba,const uint8_t *normal,const uint8_t *uv,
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
    else if(rgba){c[4]=color[2];c[5]=color[1];c[6]=color[0];c[7]=color[3];}
    else memcpy(c+4,color,4);
    if(normal)memcpy(dst+5,normal,4);else dst[5]=0;
    return true;
}
