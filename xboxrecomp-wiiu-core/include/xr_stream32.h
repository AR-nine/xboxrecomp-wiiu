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

/* SET_VERTEX_DATA4UB already supplies normalized RGBA lanes, whereas
 * SET_VERTEX_DATA4F and SET_VERTEX_DATA2F store native numeric dwords.
 * Latte fetch consumes little-endian words with GX2_ENDIAN_SWAP_NONE.
 * Only implicit quads are eligible. Non-unit W, projective UVs and
 * out-of-range inputs keep the original full-precision path. */
static inline uint32_t xr_stream32_le(uint32_t word){
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(word);
#else
    return word;
#endif
}
static inline uint32_t xr_stream32_twice(uint32_t word){
    /* Expand each high bit to a complete byte without a carry between
     * channels. The remaining seven bits can be shifted in parallel. */
    uint32_t saturated=((word>>7)&0x01010101u)*255u;
    return ((word&0x7f7f7f7fu)<<1)|saturated;
}
static inline bool xr_stream32_particle(uint32_t dst[8],const uint32_t pos[4],
        const uint32_t uv[4],uint32_t rgba,uint32_t fog,bool twice){
    if(pos[3]!=0x3f800000u||uv[3]!=0x3f800000u||(uv[2]&0x7fffffffu))return false;
    if((pos[0]&0x7fffffffu)>=0x5f000000u||(pos[1]&0x7fffffffu)>=0x5f000000u||
       (pos[2]&0x7fffffffu)>=0x5f000000u||(uv[0]&0x7fffffffu)>=0x5f000000u||
       (uv[1]&0x7fffffffu)>=0x5f000000u)return false;
    dst[0]=xr_stream32_le(pos[0]);dst[1]=xr_stream32_le(pos[1]);
    dst[2]=xr_stream32_le(pos[2]);dst[3]=xr_stream32_le(fog|0xff000000u);
    dst[4]=xr_stream32_le(twice?xr_stream32_twice(rgba):rgba);dst[5]=0;
    dst[6]=xr_stream32_le(uv[0]);dst[7]=xr_stream32_le(uv[1]);
    return true;
}

/* No tagged lookup or duplicate work in this loop. The Fetch Shader
 * consumes the little-endian floats, normalized color and CMP bytes. */
/* Preserve the complete guest prefix. Latte interprets the attribute
 * offsets and the byte order. Fog occupies the last word of the snapshot.
 * The caller has checked the byte spans of the active source planes. */
static inline unsigned xr_xbox_layout(const XrIndexedPlanes *p){
    unsigned s=p->pos_stride;
    if(!p->color||!p->uv||s!=p->color_stride||s!=p->uv_stride||
       (p->normal&&p->normal_stride!=s))return 0;
    uintptr_t color=(uintptr_t)p->color-(uintptr_t)p->pos;
    uintptr_t uv=(uintptr_t)p->uv-(uintptr_t)p->pos;
    uintptr_t normal=(uintptr_t)p->normal-(uintptr_t)p->pos;
    if(!p->normal&&color==12&&uv==16&&s>=24)return 1;
    if(uv!=20||s<28)return 0;
    if(color==12&&(!p->normal||normal==16))return 2;
    if(color==16&&(!p->normal||normal==12))return 3;
    return 0;
}
static inline bool xr_xbox_snapshot(uint32_t *dst,const XrIndexedPlanes *p,
    const uint16_t *order,unsigned low,unsigned n,unsigned layout){
    uint32_t fog=xr_stream32_le(p->fog|0xff000000);
    const unsigned uv=layout==1?16:20,stride=p->pos_stride;
    const uint8_t *base=p->pos;
    /* Keep the Xbox fetch layout intact. On aligned streams read whole
     * words directly from RAM and validate the register values, avoiding
     * five additional byte loads per vertex. The queue still owns a
     * snapshot: the guest may overwrite its source immediately after PUT. */
    if(!(((uintptr_t)base|stride)&3u)){
        for(unsigned i=0;i<n;i++,dst+=8){
            if(i+6<n)__builtin_prefetch(base+(order[i+6]-low)*stride,0,1);
            const uint8_t *src=__builtin_assume_aligned(base+(order[i]-low)*stride,4);
            uint32_t w[7];
            memcpy(w,src,24);
            if(layout!=1)memcpy(w+6,src+24,4);else w[6]=0;
            /* Reject all five lanes with one conditional branch. Bits
             * below the exponent cannot carry into its top byte. */
            unsigned invalid=0;
#pragma GCC unroll 3
            for(unsigned k=0;k<3;k++)
                invalid|=(xr_stream32_le(w[k])&0x7f000000u)+0x21000000u;
            invalid|=(xr_stream32_le(w[uv/4])&0x7f000000u)+0x21000000u;
            invalid|=(xr_stream32_le(w[uv/4+1])&0x7f000000u)+0x21000000u;
            if(__builtin_expect(invalid>>31,0))return false;
#pragma GCC unroll 7
            for(unsigned k=0;k<7;k++)dst[k]=w[k];
            dst[7]=fog;
        }
        return true;
    }
    for(unsigned i=0;i<n;i++,dst+=8){
        const uint8_t *src=base+(order[i]-low)*stride;
        if(i+4<n)__builtin_prefetch(base+(order[i+4]-low)*stride,0,1);
        /* Small unaligned-safe loads avoid an out-of-line block copy on
         * Espresso. Pack four exponent checks without inter-byte carry. */
#pragma GCC unroll 6
        for(unsigned j=0;j<6;j++)memcpy(dst+j,src+4*j,4);
        if(layout==1)dst[6]=0;
        else memcpy(dst+6,src+24,4);
        dst[7]=fog;
        unsigned lanes=((unsigned)src[3]<<24)|(src[7]<<16)|(src[11]<<8)|src[uv+3];
        if(__builtin_expect((((lanes&0x7f7f7f7fu)+0x21212121u)&0x80808080u)||
                            (src[uv+7]&127u)>=95,0))return false;
    }
    return true;
}
static __attribute__((noinline,unused)) bool xr_stream32_gather(uint32_t *restrict dst,
        const XrIndexedPlanes *p,const uint16_t *order,unsigned low,unsigned n){
    /* Hoist stream selection and stride arithmetic out of common
     * interleaved draws. The separate bases were checked as individual
     * spans, so never read padding or a disabled attribute. */
    const unsigned stride=p->pos_stride;
    const uint8_t *pos=p->pos,*uv=p->uv,*color=p->color,*normal=p->normal;
    const uint32_t fog=p->fog;
    /* The native fetch descriptor consumes byte-order-preserving
     * XYZ, BGRA, CMP and UV dwords. No float or colour expansion.
     * Fold the high-byte domain checks into one branch per vertex. */
    if(uv&&color&&stride==p->uv_stride&&stride==p->color_stride&&
       (!normal||stride==p->normal_stride)){
        const uint32_t tint=xr_stream32_le(fog|0xff000000u);
        for(unsigned i=0;i<n;i++,dst+=8){
            unsigned j=(order[i]-low)*stride;
            if(i+4<n)__builtin_prefetch(pos+(order[i+4]-low)*stride,0,1);
            memcpy(dst,pos+j,12);dst[3]=tint;
            memcpy(dst+4,color+j,4);
            if(normal)memcpy(dst+5,normal+j,4);else dst[5]=0;
            memcpy(dst+6,uv+j,8);
            const uint8_t *d=(const uint8_t *)dst;
            unsigned lanes=((unsigned)d[3]<<24u)|(d[7]<<16u)|(d[11]<<8u)|d[27];
            if(__builtin_expect((((lanes&0x7f7f7f7fu)+0x21212121u)&0x80808080u)||
                                (d[31]&127u)>=95,0))return false;
        }
        return true;
    }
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

/* Compare only bytes consumed by the fetch program. The producer has
 * checked the plane spans and index bounds. Never trust an address or
 * a sampled signature as evidence that a guest mesh stayed immutable. */
static inline bool xr_xbox_matches(const uint8_t *resident,const XrIndexedPlanes *p,
        const uint16_t *order,unsigned low,unsigned n,unsigned layout){
    const uint32_t fog=xr_stream32_le(p->fog|0xff000000u);
    if(layout>3)return false;
    if(!layout){
        for(unsigned i=0;i<n;i++,resident+=32){
            unsigned j=order[i]-low;
            uint32_t packed[8];
            if(!xr_stream32_pack(packed,p->pos+j*p->pos_stride,
                   p->color?p->color+j*p->color_stride:NULL,
                   p->normal?p->normal+j*p->normal_stride:NULL,
                   p->uv?p->uv+j*p->uv_stride:NULL,p->fog)||
               memcmp(resident,packed,32))return false;
        }
        return true;
    }
    for(unsigned i=0;i<n;i++,resident+=32){
        const uint8_t *src=p->pos+(order[i]-low)*p->pos_stride;
        uint32_t diff=0;
#pragma GCC unroll 8
        for(unsigned k=0;k<8;k++){
            uint32_t x,y;
            memcpy(&x,resident+4*k,4);
            if(k==7)y=fog;
            else if(layout==1&&k==6)y=0;
            else memcpy(&y,src+4*k,4);
            diff|=x^y;
        }
        if(diff)return false;
    }
    return true;
}

/* Same key on both sides of the ABI, including mixed-endian hosts.
 * Samples are read in memory order, not as guest float values. */
static inline unsigned xr_fetch_key(const XrIndexedPlanes *p,const uint16_t *order,
                                    unsigned low,unsigned vc,unsigned ic){
    uint32_t first,last,mid;
    memcpy(&first,p->pos+(order[0]-low)*p->pos_stride,4);
    memcpy(&last,p->pos+(order[vc-1]-low)*p->pos_stride,4);
    memcpy(&mid,p->pos+(order[vc>>1]-low)*p->pos_stride+4,4);
    return (first^(last*33u)^mid^vc^(ic<<16))*2654435761u;
}
