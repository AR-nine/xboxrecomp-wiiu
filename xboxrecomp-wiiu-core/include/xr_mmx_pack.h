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
#endif
