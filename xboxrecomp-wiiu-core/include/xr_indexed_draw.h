#pragma once
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

/* One ordered, interoperable indexed draw. Its wire representation is
 * also legal for the scalar executor. No device pointer or untrusted
 * guest span escapes the checked DMA interval. */
enum { XR_INDEX_LIMIT=1022 };
typedef struct {
    const uint8_t *pairs[3];
    unsigned lengths[3], runs, indices, primitive, odd, words;
} XrIndexedDraw;

static inline uint32_t xr_draw_word(const uint8_t *p){
    uint32_t v;
    memcpy(&v,p,sizeof v);
    return __builtin_bswap32(v);
}

/* Start at the primitive word after a BEGIN header on subchannel 0.
 * Limit covers available payload, following headers and the END value.
 * Prefix, cache-aligned middle and final tail may include empty runs. */
static inline bool xr_indexed_view(const uint8_t *src,unsigned limit,XrIndexedDraw *out){
    if(limit<5)return false;
    unsigned prim=xr_draw_word(src),at=1,count=0,runs=0,odd=0;
    if(prim!=5 && prim!=6)return false;
    for(unsigned part=0;part<3&&at<limit;part++){
        unsigned hdr=xr_draw_word(src+4*at);
        if((hdr&0xe003ffffu)!=0x40001800u)break;
        unsigned words=(hdr>>18)&2047u;
        at++;
        if(words>limit-at || count+2*words>XR_INDEX_LIMIT)return false;
        if(words){
            out->pairs[runs]=src+4*at;
            out->lengths[runs]=words;
            runs++;
        }
        count+=words*2;at+=words;
    }
    if(!count||at+2>limit)return false;
    if(xr_draw_word(src+4*at)==0x41808u){
        odd=xr_draw_word(src+4*at+4);
        if(odd>65535 || count==XR_INDEX_LIMIT)return false;
        at+=2;count++;
    }
    if(at+2>limit||xr_draw_word(src+4*at)!=0x417fcu||
       xr_draw_word(src+4*at+4)!=0||count<3||(prim==5&&count%3))return false;
    out->indices=count;out->primitive=prim;out->odd=odd;
    out->words=at+2;out->runs=runs;
    return true;
}

/* Optional engine transport. Keep this opaque record in the same ordered
 * FIFO as binding changes. No guest pointers survive submission and its
 * span never changes a subsequent PUT, branch, or fence address. */
#define XR_NATIVE_MESH_TAG UINT32_C(0xc67a1e00)
#define XR_NATIVE_ARRAY_TAG UINT32_C(0xc67a1e04)
#define XR_NATIVE_INLINE_TAG UINT32_C(0xc67a1e08)

typedef struct { unsigned words,prim,count,arg; } XrNativeBatch;
/* Recognize a complete subchannel-zero primitive at an existing BEGIN.
 * Never fold command sequences containing extra state or a second range.
 * The caller bounds avail at PUT, the DMA limit and the execution budget. */
static inline uint32_t xr_compact_batch(const uint8_t *src,unsigned avail,XrNativeBatch *out){
    if(avail<5)return 0;
    unsigned hdr=xr_draw_word(src+4),n=(hdr>>18)&2047u;
    bool arrays=hdr==0x41810u||hdr==0x40041810u;
    if(!arrays&&(hdr&0xe003ffffu)!=0x40001818u)return 0;
    if(!n||n+4>avail)return 0;
    unsigned p=xr_draw_word(src);
    if(!(p==1||p==2||p==5||p==6||p==7||p==8)||
       xr_draw_word(src+4*(n+2))!=0x417fcu||xr_draw_word(src+4*(n+3)))return 0;
    if(arrays){
        unsigned range=xr_draw_word(src+8),base=range&0xffffffu,count=(range>>24)+1;
        if(base>65536u-count)return 0;
        *out=(XrNativeBatch){5,p,count,base};
        return XR_NATIVE_ARRAY_TAG;
    }
    *out=(XrNativeBatch){n+4,p,n,1};
    return XR_NATIVE_INLINE_TAG;
}
/* A run ends only at a matching END on subchannel zero. Never follow
 * guest branches here. Empty alignment headers consume a word but add
 * no payload. A failed probe has no externally visible side effects. */
enum { XR_RUN_INDEX=1,XR_RUN_INLINE=2,XR_RUN_ARRAY=3,XR_RUN_ATTR=4 };
typedef struct {unsigned words,prim,kind,count,packets;} XrDrawRun;
/* The immediate ABI commits at the last position component. Never
 * consume a color or UV belonging to the following draw. */
static inline bool xr_ribbon_vertex(const uint8_t *p,unsigned words){
    return words>=10&&xr_draw_word(p)==0x4194c&&
           xr_draw_word(p+8)==0x818c8&&xr_draw_word(p+20)==0x101a00;
}
static inline bool xr_attr_run(const uint8_t *src,unsigned limit,XrDrawRun *out){
    if(limit<3)return false;
    unsigned prim=xr_draw_word(src);
    if(prim!=5&&prim!=6&&prim!=8)return false;
    unsigned at=1,n=0,packets=0;
    while(at<limit){
        if(xr_ribbon_vertex(src+4*at,limit-at)){
            if(++n>65536)return false;
            at+=10;packets+=3;
            continue;
        }
        unsigned h=xr_draw_word(src+4*at++);
        if(h==0x417fc){
            if(n<3||(prim==5&&n%3)||(prim==8&&n%4)||at>=limit||xr_draw_word(src+4*at))return false;
            *out=(XrDrawRun){at+1,prim,XR_RUN_ATTR,n,packets};
            return true;
        }
        /* 2F position commits an implicit z=0,w=1. The four UV
         * sets are independent, not padded 4F position data. */
        if(h!=0x4194c&&h!=0x81880&&h!=0x101a00&&
           h!=0x818c8&&h!=0x818d0&&h!=0x818d8&&h!=0x818e0)return false;
        unsigned words=h>>18;
        if(words>limit-at)return false;
        if((h==0x101a00||h==0x81880)&&++n>65536)return false;
        at+=words;packets++;
    }
    return false;
}
static inline bool xr_draw_run(const uint8_t *src,unsigned limit,
                                unsigned max_indices,unsigned max_inline,XrDrawRun *out){
    if(limit<3)return false;
    unsigned prim=xr_draw_word(src),at=1,kind=0,count=0,packets=0;
    if(prim!=1&&prim!=2&&(prim<5||prim>8))return false;
    while(at<limit){
        unsigned header=xr_draw_word(src+4*at++);
        if(header==0x417fc){
            if(at>=limit||xr_draw_word(src+4*at)||(!count&&packets))return false;
            *out=(XrDrawRun){at+1,prim,kind,count,packets};
            return true;
        }
        unsigned n=(header>>18)&2047,reg=header&0x1ffc;
        if(n>limit-at)return false;
        if((header&0xe003e003u)!=0x40000000u&&
           ((header&0xe003e003u)!=0||n!=1))return false;
        unsigned mode=reg==0x1800||reg==0x1808?XR_RUN_INDEX:
                      reg==0x1818?XR_RUN_INLINE:reg==0x1810?XR_RUN_ARRAY:0;
        if(!mode||(kind&&mode!=kind))return false;
        kind=mode;
        if(reg==0x1810){
            for(unsigned i=0;i<n;i++){
                unsigned range=xr_draw_word(src+4*(at+i)),span=1+(range>>24);
                if((range&0xffffffu)>65536-span||span>max_indices-count)return false;
                count+=span;
            }
        }else{
            unsigned size=reg==0x1800?n*2:n;
            if(size>(reg==0x1818?max_inline:max_indices)-count)return false;
            if(reg==0x1808)for(unsigned i=0;i<n;i++)
                if(xr_draw_word(src+4*(at+i))>65535)return false;
            count+=size;
        }
        at+=n;packets++;
    }
    return false;
}
static inline bool xr_batch_tag(uint32_t tag){
    return tag==XR_NATIVE_ARRAY_TAG||tag==XR_NATIVE_INLINE_TAG;
}
/* Array references retain the current device streams. Inline data is
 * copied into the command itself before the guest can reuse it. */
static inline bool xr_native_batch(uint32_t tag,const uint8_t *src,
                                   unsigned avail,XrNativeBatch *out){
    if(avail<5 || !xr_batch_tag(tag))return false;
    unsigned meta=xr_draw_word(src),words=meta>>16,n=meta&4095,p=meta>>12&15;
    unsigned arg=xr_draw_word(src+4);
    if(!n||words<5||words>avail||xr_draw_word(src+4*(words-1))!=~meta||
       !(p==1||p==2||p==5||p==6||p==7||p==8))return false;
    if(tag==XR_NATIVE_ARRAY_TAG){
        if(arg>65536-n||words!=4+(n+255)/256)return false;
    }else{
        if(!arg||arg>64||words<4+n*arg||
           words>4+n*arg+(p==1?3u:0u))return false;
    }
    *out=(XrNativeBatch){words,p,n,arg};
    return true;
}
static inline unsigned xr_mesh_meta(unsigned words,unsigned prim,unsigned count) {
    return (words<<16)|(prim<<12)|count;
}

/* The tag has already been consumed. Only the three original reservation
 * lengths (no prefix / bulk / prefix+bulk) are valid. Verify the trailer
 * before accessing the index span, even when the allocation wraps later. */
static inline bool xr_native_view(const uint8_t *src,unsigned limit,XrIndexedDraw *out) {
    if(limit<5)return false;
    unsigned meta=xr_draw_word(src),n=meta&4095,prim=(meta>>12)&15;
    unsigned words=meta>>16,base=4+n/2+2*(n&1);
    if((prim!=5 && prim!=6)||n<3||n>XR_INDEX_LIMIT||(prim==5&&n%3)||
       words<base||words>base+2||words>limit||
       xr_draw_word(src+4*(words-1))!=~meta)return false;
    out->pairs[0]=src+4;
    out->lengths[0]=n/2;
    out->runs=1;
    out->indices=n;
    out->primitive=prim;
    out->words=words;
    const uint8_t *tail=src+4+4*(n/2);
    out->odd=(n&1)?(unsigned)tail[0]|((unsigned)tail[1]<<8):0;
    return true;
}
