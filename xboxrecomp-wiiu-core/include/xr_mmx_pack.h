#ifndef XR_MMX_PACK_H
#define XR_MMX_PACK_H

#include "recomp_types.h"

/* CVTPS2PI -> PSRAD -> PACKSSDW -> PACKUSWB -> PUNPCKLBW ->
 * PUNPCKLWD. Only the low two bytes survive the two unpacks. Signed
 * word saturation followed by unsigned byte saturation is just sat_u8.
 * Keep both interleaved fields even when the guest filler is nonzero. */
/* Keep the packed conversion in one leaf. Inlining it into each arm
 * of a large guest loop can defeat block recompilation in Cemu. */
static __attribute__((noinline,unused)) RecompMmx xr_mmx_expand_u8(float low,float high,unsigned shift,RecompMmx fill){
    RecompMmx out;
    const unsigned n=shift<32?shift:31;
    const uint32_t a=recomp_sat_u8(MMX_CVT_F2I(low,0)>>n);
    const uint32_t b=recomp_sat_u8(MMX_CVT_F2I(high,0)>>n);
    out.ud[0]=a|((uint32_t)fill.ub[0]<<8)|((uint32_t)fill.uw[0]<<16);
    out.ud[1]=b|((uint32_t)fill.ub[1]<<8)|((uint32_t)fill.uw[1]<<16);
    return out;
}
/* Convert a rounded fixed-point component. Nonpositive and unordered
 * inputs give zero after saturation. Out-of-range CVTPS2PI also gives
 * zero (the integer-indefinite result is negative). */
static inline uint32_t xr_pack_q15(float v){
    if(!(v>0 && v<0x1p31f))return 0;
    if(v>=255*32768.f)return 255;
#if defined(__PPC__) || defined(__powerpc__)
    double biased=(double)v+0x1.8p52;
    uint64_t bits;
    memcpy(&bits,&biased,sizeof bits);
    return (uint32_t)bits>>15;
#else
    return (uint32_t)MMX_CVT_F2I(v,0)>>15;
#endif
}

/* Combine adjacent MOVQ writes only inside a checked guest page.
 * Keep the original bus order for MMIO, faults and page crossings. */
static inline void xr_mmx_store_pair(CPUContext *cpu,uint32_t dest,RecompMmx lo,RecompMmx hi){
    uint8_t *dst=xr_vector_span(cpu,dest,16,XR_ACCESS_WRITE);
    if(dst){
        memcpy(__builtin_assume_aligned(dst,4),&lo,8);
        memcpy(__builtin_assume_aligned(dst+8,4),&hi,8);
    }else{
        xr_mmx_store_ctx(cpu,dest,lo);
        xr_mmx_store_ctx(cpu,dest+8,hi);
    }
}

/* Replicated chroma lanes. Keep both intermediate MMX registers
 * live for the subsequent high-word unpack. */
static inline void xr_mmx_chroma(RecompMmx *value,RecompMmx *saved,
                                 RecompXmm *out,RecompMmx fill,RecompMmx bias){
    uint32_t x=value->ud[0],f=fill.ud[0];
    uint32_t a=(x&255)|((f&255)<<8);
    uint32_t b=((x>>8)&255)|(f&0xff00);
    saved->ud[0]=a|(b<<16);
    saved->ud[1]=((x>>16)&255)|((f>>8)&0xff00)|((x>>8)&0xff0000)|(f&0xff000000);
    value->ud[0]=(a|(f<<16))+bias.ud[0];
    value->ud[1]=(b|(f&0xffff0000))+bias.ud[1];
    out->f[0]=out->f[1]=(float)value->d[0];
    out->f[2]=out->f[3]=(float)value->d[1];
}

/* Both lanes use the unmodified dword inputs. Keep the shifted sum
 * for subsequent instructions as well as the two masked results. */
static inline void xr_mmx_butterfly(RecompMmx *__restrict__ tmp,RecompMmx *__restrict__ left,
                                    RecompMmx *__restrict__ right,RecompMmx mask){
    for(unsigned i=0;i<2;i++){
        uint32_t r=right->ud[i],s=(tmp->ud[i]+r)<<16;
        tmp->ud[i]=s;
        left->ud[i]=(left->ud[i]&mask.ud[i])|s;
        right->ud[i]=(r&mask.ud[i])|s;
    }
}

/* Four planes in structure-of-arrays form. Preserve all temporary
 * registers and round each SSE arithmetic instruction separately. */
static __attribute__((noipa,unused,optimize("fp-contract=off"))) uint32_t
xr_xmm_plane_mask(RecompXmm x[8]){
    float a=x[0].f[0],b=x[0].f[1],c=x[0].f[2];
#pragma GCC unroll 4
    for(unsigned i=0;i<4;i++){
        x[2].f[i]=b*x[5].f[i];
        x[3].f[i]=c*x[6].f[i];
        x[1].f[i]=((a*x[4].f[i]+x[2].f[i])+x[3].f[i])-x[7].f[i];
    }
    return XMM_MOVEMASK(x[1]);
}

/* All loads precede all stores, including for overlapping spans. */
static inline void xr_mmx_copy64(CPUContext *cpu,uint32_t dest,uint32_t source){
    const uint8_t *s=xr_vector_span(cpu,source,64,XR_ACCESS_READ);
    if(s)memcpy(cpu->mm,__builtin_assume_aligned(s,4),64);
    else for(unsigned i=0;i<8;i++)cpu->mm[i]=xr_mmx_load_ctx(cpu,source+8*i);
    uint8_t *d=xr_vector_span(cpu,dest,64,XR_ACCESS_WRITE);
    if(d)memcpy(__builtin_assume_aligned(d,4),cpu->mm,64);
    else for(unsigned i=0;i<8;i++)xr_mmx_store_ctx(cpu,dest+8*i,cpu->mm[i]);
}

/* Four-lane Q15 color matrix. The recognizer checks the entire register
 * sequence, including the optional OR mask. No assumptions about the
 * guest coefficients, filler bytes, image dimensions or memory layout. */
static __attribute__((noinline,unused,optimize("fp-contract=off"))) void
xr_mmx_color4(RecompMmx m[8],RecompXmm x[8],int mask){
    /* With zero unpack fill and replicated constants there is no
     * need to materialize the four unpack/shuffle intermediates. */
    if(!m[4].q&&m[5].ud[0]==m[5].ud[1]&&m[7].ud[0]==m[7].ud[1]&&m[7].uw[0]==m[7].uw[1]){
        uint32_t pixels=m[0].ud[0],bias=m[7].uw[0];
        uint32_t scale=(uint32_t)(m[5].w[0]+m[5].w[1]);
        uint32_t base=mask?(m[7].ud[0]<<20):0;
        RecompXmm sum;
#pragma GCC unroll 4
        for(unsigned i=0;i<4;i++){
            int16_t y=(int16_t)(((pixels>>(8*i))&255)+bias);
            float l=(float)(int32_t)((uint32_t)y*scale);
            float u=x[1].f[i],v=x[2].f[i];
            x[3].f[i]=u*x[6].f[i];
            sum.f[i]=(l+v*x[5].f[i])+x[3].f[i];
            uint32_t g=xr_pack_q15(sum.f[i])<<8;
            m[i>>1].ud[i&1]=base|xr_pack_q15(u*x[4].f[i]+l)|g|(xr_pack_q15(v*x[7].f[i]+l)<<16);
            if(i>=2)m[2].ud[i&1]=g;
        }
        x[0]=XMM_SHUFFLE(sum,sum,0x2e);
        return;
    }
    RecompMmx y=MMX_PADDW(MMX_PUNPCKLBW(m[0],m[4]),m[7]);
    int scale[2]={m[5].w[0]+m[5].w[1],m[5].w[2]+m[5].w[3]};
    RecompMmx pad;
    for(unsigned j=0;j<2;j++)
        pad.ud[j]=((uint32_t)m[4].ub[j]<<8)|((uint32_t)m[4].uw[j]<<16);
    RecompMmx base=mask?MMX_PSLLD(m[7],20):MMX_ZERO();
    base.q|=pad.q|(pad.q<<16)|(pad.q<<8);
    RecompMmx out[2]={base,base},green=pad;
    RecompXmm sum,product;
    /* Keep all four packed results in registers until the final stores. */
#pragma GCC unroll 4
    for(unsigned i=0;i<4;i++){
        /* PMADDWD wraps in 32 bits, even for -32768 * -65536. */
        float l=(float)(int32_t)((uint32_t)y.w[i]*(uint32_t)scale[i&1]);
        float u=x[1].f[i],v=x[2].f[i];
        float blue=u*x[4].f[i]+l;
        float red=v*x[7].f[i]+l;
        product.f[i]=u*x[6].f[i];
        sum.f[i]=(l+v*x[5].f[i])+product.f[i];
        uint32_t g=xr_pack_q15(sum.f[i]);
        out[i>>1].ud[i&1]|=xr_pack_q15(blue)|(g<<8)|(xr_pack_q15(red)<<16);
        if(i>=2)green.ud[i&1]|=g;
    }
    m[0]=out[0];m[1]=out[1];m[2]=MMX_PSLLQ(green,8);
    x[0]=XMM_SHUFFLE(sum,sum,0x2e);x[3]=product;
}
#endif
