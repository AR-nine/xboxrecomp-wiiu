#ifndef NV2A_WIIU_COMBINER_VARIANT_H
#define NV2A_WIIU_COMBINER_VARIANT_H
#include "nv2a_pb_state.h"
/* Structural key of kelvin_four.gsh, generated from kelvin_four.json.
 * Factor values are independent uniforms. Other programs are not substituted. */
static inline int nv2a_wiiu_four_variant(const struct nv2a_pb_vsh *v){
    /* Two independent project2D inputs, spare1 modulation and alpha mix. */
    if(v->rc_set&&v->shader_set&&v->shader_prog==0x21&&v->rc_ctl==0x11102&&
       v->rc_cicw[0]==0xc1c90000&&v->rc_aicw[0]==0xd1d91010&&
       v->rc_cocw[0]==0xd0&&v->rc_aocw[0]==0xd0&&
       v->rc_cicw[1]==0xcdddc83d&&v->rc_aicw[1]==0xddddd83d&&
       v->rc_cocw[1]==0xc00&&v->rc_aocw[1]==0xc00&&
       v->rc_fcw0==0xc00&&v->rc_fcw1==0x80)return 3;
    if(!v->rc_set||!v->shader_set||v->shader_prog!=0x8421||v->rc_ctl!=0x11102||
       v->rc_cicw[0]!=0x11c8c931||v->rc_cicw[1]!=0x11ccca31||
       v->rc_cocw[0]!=0xc00||v->rc_cocw[1]!=0xc00||v->rc_fcw1!=0x1c80)return 0;
    if(v->rc_aicw[0]==0x11d8d931&&v->rc_aicw[1]==0x11dcda31&&
       v->rc_aocw[0]==0xc00&&v->rc_aocw[1]==0xc00&&v->rc_fcw0==0x110c0b00)return 1;
    if(!v->rc_aicw[0]&&v->rc_aicw[1]==0xdbd41010&&
       !v->rc_aocw[0]&&v->rc_aocw[1]==0xc0&&v->rc_fcw0==0xc)return 2;
    return 0;
}
/* Only independent, linear, single-mip 2D texture stages in this variant.
 * The capture layer checks the referenced byte spans. */
static inline int nv2a_wiiu_four_texture(const uint32_t *r,Texture *t){
    unsigned color=(r[1]>>8)&255,w=r[7]>>16,h=r[7]&65535,pitch=r[4]>>16;
    unsigned bpp=color==0x11?2:color==0x12?4:0;
    unsigned bc=color==0xc?8:color==0xe||color==0xf?16:0;
    if(color==6){bpp=4;w=1u<<((r[1]>>20)&15);h=1u<<((r[1]>>24)&15);pitch=w*4;}
    if(bc){w=1u<<((r[1]>>20)&15);h=1u<<((r[1]>>24)&15);pitch=((w+3)/4)*bc;}
    unsigned u=r[2]&15,v=(r[2]>>8)&15;
    if((!bpp&&!bc)||!w||!h||w>4096||h>4096||(bpp&&pitch<w*bpp)||
       !(r[3]&(1u<<30))||((r[1]>>16)&15)>1||(r[1]&4)||
       ((r[1]>>4)&15)!=2||u<1||u>3||v<1||v>3)return 0;
    *t=(Texture){.offset=r[0],.width=w,.height=h,.pitch=pitch,.color=color,
        .addr_u=u,.addr_v=v,.filter=r[5],.valid=1};
    return 1;
}
#endif
