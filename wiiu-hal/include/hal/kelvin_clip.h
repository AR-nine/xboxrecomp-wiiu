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
/* The UI emitter supplies native dwords after its ordered snapshot.
 * XY(Z)(RHW), packed diffuse and UV are tightly contiguous. */
static inline bool hal_hud_vertex(float out[10],const uint32_t *src,unsigned dim){
    if(dim<2||dim>4)return false;
    out[2]=0.f;out[3]=1.f;
    memcpy(out,src,dim*4);
    memcpy(out+4,src+dim+1,8);
    for(unsigned j=0;j<6;j++){
        uint32_t word;
        memcpy(&word,out+j,4);
        if((word&0x7f800000u)==0x7f800000u||(j==3&&!(word&0x7f800000u)))return false;
    }
    return true;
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

/* The raster shader chooses corners using UV. Validate the common
 * attributes once. The other three vertices differ in just two lanes. */
static inline bool hal_kelvin_sprite(uint8_t *dst,const float q[10]){
    if(!hal_kelvin_store_vertex(dst,q,10))return false;
    const float uv[4][2]={{0,0},{1,0},{1,1},{0,1}};
    for(unsigned k=0;k<4;k++){
        if(k){memcpy(dst+40*k,dst,16);memcpy(dst+40*k+24,dst+24,16);}
        memcpy(dst+40*k+16,uv[k],8);
    }
    return true;
}

/* Bounds are known from the index scan. Each biased half remains
 * in [0,65535], so adding the signed delta twice cannot carry/borrow
 * across the low half. Works in either native byte order. */
static inline void hal_kelvin_rebase(uint8_t *restrict out,const uint16_t *restrict in,
                                     unsigned n,unsigned low,unsigned base){
    if(low==base){memcpy(out,in,n*2u);return;}
    uint32_t delta=base-low,both=delta*65537u;
    unsigned i=0;
    /* A strip following an odd index count can leave both cursors
     * halfway through a word. Peel one lane, then process 16 IDs per
     * unrolled group. Never assume alignment across different phases. */
    if(n&&((uintptr_t)out&3u)==2&&((uintptr_t)in&3u)==2){
        uint16_t first=(uint16_t)(in[0]+delta);
        memcpy(out,&first,2);i=1;
    }
    if(!(((uintptr_t)(out+2*i)|(uintptr_t)(in+i))&3u)){
        #pragma GCC unroll 8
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
        if(count<=32768u){
            /* Test two halves with one subtraction. Any high input bit
             * fails outright. Otherwise a low-half borrow already means
             * failure, so its effect on the upper half is immaterial. */
            const uint32_t limits=(count-1u)*65537u;
            uint32_t bad=0;
            #pragma GCC unroll 4
            for(;i+1<n;i+=2){
                uint32_t pair;
                memcpy(&pair,__builtin_assume_aligned(in+i,4),4);
                bad|=pair|(limits-pair);
                pair+=delta;
                memcpy(__builtin_assume_aligned(out+2*i,4),&pair,4);
            }
            if(bad&0x80008000u)return false;
        }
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
/* Keep the arena write-only. A CPU read immediately after stfs can
 * serialize the Espresso load/store pipeline. Check source words before
 * copying and accumulate clip exceptions without inspecting the arena. */
static inline uint32_t hal_kelvin_invalid_lane(uint32_t word){
    return (word&0x7fffffffu)+0x00800000u;
}
static inline __attribute__((always_inline)) bool hal_kelvin_pack_loop(
        uint32_t *restrict dst,const uint32_t *restrict src,unsigned count,
        const float *restrict rows,bool extended,unsigned extra_uv,bool force_fog,unsigned color_mode){
    uint32_t flags=0;
    typedef float NativeLane __attribute__((may_alias));
    for(unsigned i=0;i<count;i++,src+=20,dst+=extended?20:10){
        const NativeLane *p=(const NativeLane *)src;
        /* A null row pointer selects the Latte projection path.
         * Keep object XYZW intact for replay with the rear camera. */
        if(!rows){
            for(unsigned k=0;k<4;k++){
                flags|=hal_kelvin_invalid_lane(src[k]);
                dst[k]=src[k];
            }
        }else{
            const float x=p[0],y=p[1],z=p[2],w=p[3];
            /* Keep W in the FPU. Reinterpreting it as a word here makes GCC
             * spill it to the stack and reload it for each row on Espresso. */
            const bool unit=w==1.f;
            float clip[4];
            #pragma GCC unroll 4
            for(unsigned k=0;k<4;k++){
                const float *r=rows+4*k;
                /* Preserve the original PPC multiply/add rounding when GCC
                 * schedules independent rows together. */
    #if defined(__PPC__) || defined(__powerpc__)
                float xy=__builtin_fmaf(x,r[0],y*r[1]);
                float xyz=__builtin_fmaf(z,r[2],xy);
    #else
                float xyz=r[0]*x+r[1]*y+r[2]*z;
    #endif
                clip[k]=xyz+(unit?r[3]:r[3]*w);
            }
            /* Compute independent rows before the first possible exit so
             * the loop can keep matrix coefficients in registers. */
            #pragma GCC unroll 4
            for(unsigned k=0;k<4;k++){
                if(!(__builtin_fabsf(clip[k])<=__FLT_MAX__))return false;
                ((NativeLane *)dst)[k]=clip[k];
            }
        }
        #define COPY_LANE(d,s) do { uint32_t lane=src[s]; \
            flags|=hal_kelvin_invalid_lane(lane); dst[d]=lane; } while(0)
        COPY_LANE(4,8);COPY_LANE(5,9);
        if(color_mode==HAL_PACK_OPAQUE){
            dst[6]=dst[7]=dst[8]=0x3f800000u;dst[9]=0;
        }else{
            if(color_mode==HAL_PACK_PRIMARY){
                COPY_LANE(6,4);COPY_LANE(7,5);COPY_LANE(8,6);
            }else{
                #pragma GCC unroll 3
                for(unsigned k=0;k<3;k++){
                    float doubled=p[4+k]*2.f;
                    if(!(__builtin_fabsf(doubled)<=__FLT_MAX__))return false;
                    ((NativeLane *)dst)[6+k]=doubled;
                }
            }
            if(color_mode==HAL_PACK_DIFFUSE)dst[9]=0x3f800000u;
            else COPY_LANE(9,7);
        }
        if(extended){
            if(extra_uv>=1)COPY_LANE(10,10);else dst[10]=0;
            if(extra_uv>=2)COPY_LANE(11,11);else dst[11]=0;
            if(extra_uv>=3)COPY_LANE(12,12);else dst[12]=0;
            dst[13]=dst[14]=dst[15]=0;
            COPY_LANE(16,16);COPY_LANE(17,17);COPY_LANE(18,18);
            if(force_fog)dst[19]=0x3f800000u;else COPY_LANE(19,19);
        }
        #undef COPY_LANE
    }
    return !(flags>>31);
}

static __attribute__((noinline,unused)) bool hal_kelvin_pack_matrix(uint32_t *restrict dst,
        const uint32_t *restrict src,unsigned count,const float *restrict rows,
        bool extended,unsigned extra_uv,bool force_fog,unsigned color_mode){
    if(extra_uv>3||(!extended&&extra_uv))return false;
    /* Select the stride and common color paths once per draw. */
    if(!extended){
        if(color_mode==HAL_PACK_PRIMARY)
            return hal_kelvin_pack_loop(dst,src,count,rows,false,0,false,HAL_PACK_PRIMARY);
        return hal_kelvin_pack_loop(dst,src,count,rows,false,0,false,color_mode);
    }
    /* Single-UV world draws have no secondary coordinates. Specialize
     * the lane layout once per batch rather than branching per vertex. */
    if(color_mode==HAL_PACK_PRIMARY&&!extra_uv&&!force_fog)
        return hal_kelvin_pack_loop(dst,src,count,rows,true,0,false,HAL_PACK_PRIMARY);
    if(color_mode==HAL_PACK_PRIMARY)
        return hal_kelvin_pack_loop(dst,src,count,rows,true,extra_uv,force_fog,HAL_PACK_PRIMARY);
    return hal_kelvin_pack_loop(dst,src,count,rows,true,extra_uv,force_fog,color_mode);
}
