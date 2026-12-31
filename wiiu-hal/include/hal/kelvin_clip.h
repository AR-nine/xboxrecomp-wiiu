#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
/* NV2A DP4 rows followed by viewport MUL/RCC and MAD. Cancel the
 * perspective divide algebraically so GX2 clips signed W exactly once. */
static inline void hal_kelvin_clip_rows(float dst[16],const float r[4][4],
        const float scale[4],const float offset[4],float width,float height,float depth){
    for(unsigned k=0;k<4;k++){
        float w=r[3][k];
        dst[k]=(scale[0]*r[0][k]+offset[0]*w)*(2.f/width)-w;
        dst[4+k]=w-(scale[1]*r[1][k]+offset[1]*w)*(2.f/height);
        dst[8+k]=(scale[2]*r[2][k]+offset[2]*w)/depth;
        dst[12+k]=w;
    }
}
static inline float hal_kelvin_dp4(const float *r,const float *v){
    return r[0]*v[0]+r[1]*v[1]+r[2]*v[2]+r[3]*v[3];
}
static inline void hal_kelvin_clip(float out[4],const float rows[16],const float pos[4]){
    for(unsigned j=0;j<4;j++)out[j]=hal_kelvin_dp4(rows+4*j,pos);
}

/* Native PPC float lanes. Adding one exponent unit to the magnitude
 * carries into bit 31 exactly for Inf/NaN, including negative values.
 * Copy while checking, with one branch per vertex. Only the flag is
 * combined across lanes. A rejected snapshot is never submitted. */
static inline bool hal_kelvin_store_vertex(uint8_t *dst,const float *q,unsigned words){
    uint32_t flags=0;
    #pragma GCC unroll 10
    for(unsigned i=0;i<words;i++){
        uint32_t bits;
        memcpy(&bits,q+i,4);
        memcpy(dst+4*i,&bits,4);
        flags|=(bits&0x7fffffffu)+0x00800000u;
    }
    return !(flags>>31);
}

/* Bounds are known from the index scan. Each biased half remains
 * in [0,65535], so adding the signed delta twice cannot carry/borrow
 * across the low half. Works in either native byte order. */
static inline void hal_kelvin_rebase(uint8_t *restrict out,const uint16_t *restrict in,
                                     unsigned n,unsigned low,unsigned base){
    if(low==base){memcpy(out,in,n*2u);return;}
    uint32_t delta=base-low,both=delta*65537u;
    unsigned i=0;
    if(!(((uintptr_t)out|(uintptr_t)in)&3u)){
        #pragma GCC unroll 4
        for(;i+1<n;i+=2){
            uint32_t x;
            memcpy(&x,__builtin_assume_aligned(in+i,4),4);
            x+=both;
            memcpy(__builtin_assume_aligned(out+i*2,4),&x,4);
        }
    }
    for(;i<n;i++){
        uint16_t x=(uint16_t)(in[i]+delta);
        memcpy(out+2*i,&x,2);
    }
}
/* Program batches have dense zero-based vertex storage. Validate each
 * index while writing it, without a separate min/max pass. Caller
 * discards the entire unpublished command if any index is invalid. */
static inline bool hal_kelvin_dense_indices(uint8_t *restrict out,
        const uint16_t *restrict in,unsigned n,unsigned count,unsigned base){
    if(!count||count>65536u||base>65536u-count)return false;
    unsigned invalid=0;
    /* Both halfwords fit after base addition for every valid input. */
    unsigned i=0;
    if(!(((uintptr_t)out|(uintptr_t)in)&3u)){
        uint32_t delta=base*65537u;
        #pragma GCC unroll 4
        for(;i+1<n;i+=2){
            uint32_t pair;
            memcpy(&pair,__builtin_assume_aligned(in+i,4),4);
            invalid|=(count-1u)-(pair>>16);
            invalid|=(count-1u)-(pair&65535u);
            pair+=delta;
            memcpy(__builtin_assume_aligned(out+2*i,4),&pair,4);
        }
    }
    for(;i<n;i++){
        invalid|=(count-1u)-in[i];
        uint16_t index=in[i]+base;
        memcpy(out+2*i,&index,2);
    }
    return !(invalid>>31);
}

enum {HAL_PACK_PRIMARY,HAL_PACK_OPAQUE,HAL_PACK_DIFFUSE,HAL_PACK_DOUBLE};
/* Lowered matrix programs already supply D0, normalized UVs and D1/fog
 * in native order. Move them directly into the GX2 layout while applying
 * the same four clip rows as the general packer. Only exported lanes
 * participate in the finite check. A bad batch is discarded as a unit. */
/* Keep this loop out of the state dispatcher. Inlining there forces
 * Espresso GCC to spill through CTR/LR for each vertex. */
static __attribute__((noinline,unused)) bool hal_kelvin_pack_matrix(uint32_t *restrict dst,
        const uint32_t *restrict src,unsigned count,const float *restrict rows,
        bool extended,unsigned extra_uv,bool force_fog,unsigned color_mode){
    if(extra_uv>3||(!extended&&extra_uv))return false;
    uint32_t flags=0;
    for(unsigned i=0;i<count;i++,src+=20,dst+=extended?20:10){
        /* The source is word aligned native storage. Load float lanes
         * directly with lfs instead of spilling integer words to the stack. */
        typedef float NativeLane __attribute__((may_alias));
        const NativeLane *p=(const NativeLane *)src;
        const float pos[4]={p[0],p[1],p[2],p[3]};
        /* FLOAT3 streams synthesize W=1. Keep the original DP4 order
         * and accept arbitrary signed homogeneous W on the general path. */
        if(src[3]==0x3f800000u){
            #pragma GCC unroll 4
            for(unsigned k=0;k<4;k++){
                const float *r=rows+4*k;
                float clip=r[0]*pos[0]+r[1]*pos[1]+r[2]*pos[2]+r[3];
                memcpy(dst+k,&clip,sizeof clip);
            }
        }else{
            #pragma GCC unroll 4
            for(unsigned k=0;k<4;k++){
                float clip=hal_kelvin_dp4(rows+4*k,pos);
                memcpy(dst+k,&clip,sizeof clip);
            }
        }
        dst[4]=src[8];dst[5]=src[9];
        if(color_mode==HAL_PACK_OPAQUE){
            dst[6]=dst[7]=dst[8]=0x3f800000u;dst[9]=0;
        }else if(color_mode==HAL_PACK_PRIMARY)memcpy(dst+6,src+4,16);
        else{
            for(unsigned k=0;k<3;k++){
                float doubled=p[4+k]*2.f;
                memcpy(dst+6+k,&doubled,4);
            }
            dst[9]=color_mode==HAL_PACK_DIFFUSE?0x3f800000u:src[7];
        }
        #pragma GCC unroll 10
        for(unsigned k=0;k<10;k++)flags|=(dst[k]&0x7fffffffu)+0x00800000u;
        if(extended){
            dst[10]=extra_uv>=1?src[10]:0;
            dst[11]=extra_uv>=2?src[11]:0;
            dst[12]=extra_uv>=3?src[12]:0; /* cube direction Z */
            dst[13]=dst[14]=dst[15]=0;
            memcpy(dst+16,src+16,12);
            dst[19]=force_fog?0x3f800000u:src[19];
            #pragma GCC unroll 3
            for(unsigned k=10;k<13;k++)flags|=(dst[k]&0x7fffffffu)+0x00800000u;
            #pragma GCC unroll 4
            for(unsigned k=16;k<20;k++)flags|=(dst[k]&0x7fffffffu)+0x00800000u;
        }
    }
    return !(flags>>31);
}
