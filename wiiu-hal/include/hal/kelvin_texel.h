#pragma once
#include <gx2/sampler.h>
#include <string.h>

/* NV097 BUMP_ENV_MAT is stored 00,01,11,10. The shader evaluates
 * bm.xy * ds + bm.zw * dt, so the two off-axis terms must not alias. */
static inline void hal_kelvin_bump_matrix(float out[4],const uint32_t *regs){
    uint32_t m[4]={regs[0],regs[1],regs[3],regs[2]};
    memcpy(out,m,sizeof m);
}
#include "nv2a_backend_common.h"

/* One BT.601 chroma calculation for both 4:2:2 pixels. The last
 * pair occupies four source bytes even when its second luma is unused. */
static inline void hal_kelvin_yuv422_row(uint8_t *dst,const uint8_t *src,unsigned width,bool uyvy){
    unsigned y=uyvy?1:0;
    for(unsigned i=0;i<width;i+=2,src+=4){
        int u=src[1-y]-128,v=src[3-y]-128;
        int r=409*v+128,g=-100*u-208*v+128,b=516*u+128;
        for(unsigned k=0;k<2&&i+k<width;k++,dst+=4){
            int l=298*(src[y+2*k]-16);
            dst[0]=nv2a_clamp255((l+r)>>8);
            dst[1]=nv2a_clamp255((l+g)>>8);
            dst[2]=nv2a_clamp255((l+b)>>8);
            dst[3]=255;
        }
    }
}

/* Xbox packed pixels are little-endian even on a big-endian GX2 host.
 * Morton and pitched images share the decoder, only addressing differs. */
static inline bool hal_kelvin_unpack(uint32_t lin,const uint8_t *p,uint8_t *rgba){
    unsigned r,g,b,a=255;
    if(lin==0x13){r=g=b=p[0];}
    else if(lin==0x1f){r=g=b=255;a=p[0];}
    else if(lin==0x20){r=g=b=p[0];a=p[1];}
    else {
        unsigned t=p[0]|((unsigned)p[1]<<8);
        switch(lin){
        case 0x11:
            r=d3d8_expand_channel(t>>11,5);
            g=d3d8_expand_channel((t>>5)&63,6);
            b=d3d8_expand_channel(t&31,5);break;
        case 0x10:case 0x1c:
            r=d3d8_expand_channel((t>>10)&31,5);
            g=d3d8_expand_channel((t>>5)&31,5);
            b=d3d8_expand_channel(t&31,5);
            if(lin==0x10)a=(t>>15)*255;
            break;
        case 0x1d:
            r=((t>>8)&15)*17;g=((t>>4)&15)*17;b=(t&15)*17;a=(t>>12)*17;break;
        default:return false;
        }
    }
    rgba[0]=r;rgba[1]=g;rgba[2]=b;rgba[3]=a;
    return true;
}

/* A single mip does not imply that minification and magnification agree. */
static inline void hal_kelvin_xy_filter(GX2Sampler *sampler,uint32_t filter){
    GX2InitSamplerXYFilter(sampler,
        nv2a_tex_filter_linear(filter,1)?GX2_TEX_XY_FILTER_MODE_LINEAR:GX2_TEX_XY_FILTER_MODE_POINT,
        nv2a_tex_filter_linear(filter,0)?GX2_TEX_XY_FILTER_MODE_LINEAR:GX2_TEX_XY_FILTER_MODE_POINT,
        GX2_TEX_ANISO_RATIO_NONE);
}

/* A cubemap is exposed as six independent single-level GX2 textures.
 * Neither a border tap nor a wrapped tap can represent a neighbour. */
static inline void hal_kelvin_face_sampler(GX2Sampler *s){
    GX2InitSampler(s,GX2_TEX_CLAMP_MODE_CLAMP,GX2_TEX_XY_FILTER_MODE_LINEAR);
    GX2InitSamplerClamping(s,GX2_TEX_CLAMP_MODE_CLAMP,GX2_TEX_CLAMP_MODE_CLAMP,GX2_TEX_CLAMP_MODE_CLAMP);
    GX2InitSamplerZMFilter(s,GX2_TEX_Z_FILTER_MODE_NONE,GX2_TEX_MIP_FILTER_MODE_NONE);
    GX2InitSamplerLOD(s,0.f,0.f,0.f);
}
