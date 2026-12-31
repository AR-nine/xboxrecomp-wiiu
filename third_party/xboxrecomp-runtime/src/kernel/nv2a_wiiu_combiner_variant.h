#ifndef NV2A_WIIU_COMBINER_VARIANT_H
#define NV2A_WIIU_COMBINER_VARIANT_H
#include "nv2a_pb_state.h"
/* Same order as the baked shaders. Factors are supplied at draw time.
 * Only enabled stages participate in the key. Fog-capable shaders interpolate oFog. */
#define NV2A_GSH_COUNT 28
#define NV2A_GSH_MIST 15
#define NV2A_GSH_FACTOR 14
static const struct {
    uint32_t program, control, final0, final1;
    uint32_t ci[8],ai[8],co[8],ao[8];
} nv2a_programs[NV2A_GSH_COUNT]={
    /* four */
    {0x00008421u, 0x00011102u, 0x110c0b00u, 0x00001c80u,
     {0x11c8c931u, 0x11ccca31u},
     {0x11d8d931u, 0x11dcda31u},
     {0x00000c00u, 0x00000c00u},
     {0x00000c00u, 0x00000c00u}},
    /* composite */
    {0x00008421u, 0x00011102u, 0x0000000cu, 0x00001c80u,
     {0x11c8c931u, 0x11ccca31u},
     {0x00000000u, 0xdbd41010u},
     {0x00000c00u, 0x00000c00u},
     {0x00000000u, 0x000000c0u}},
    /* dual */
    {0x00000021u, 0x00011102u, 0x00000c00u, 0x00000080u,
     {0xc1c90000u, 0xcdddc83du},
     {0xd1d91010u, 0xddddd83du},
     {0x000000d0u, 0x00000c00u},
     {0x000000d0u, 0x00000c00u}},
    /* threshold */
    {0x00008421u, 0x00011104u, 0x0108090eu, 0x00000080u,
     {0xc820c140u, 0xc920c140u, 0xca20c140u, 0xcb20c140u},
     {0xd830d150u, 0xd930d150u, 0xda30d150u, 0xdb30d150u},
     {0x00010800u, 0x00010900u, 0x00000c00u, 0x00000500u},
     {0x00010800u, 0x00010900u, 0x00000c00u, 0x00000500u}},
    /* tint */
    {0x00000001u, 0x00011102u, 0x130c0300u, 0x00001880u,
     {0xc8c40000u, 0xd8c120ccu},
     {0x00000000u, 0x00000000u},
     {0x000100c0u, 0x00000c00u},
     {0x00000000u, 0x00000000u}},
    /* reduce */
    {0x00008421u, 0x00011102u, 0x00000c0du, 0x00000080u,
     {0xc8c1c9c2u, 0xcac1cbc2u},
     {0xd8d1d9d2u, 0xdad1dbd2u},
     {0x00000c00u, 0x00000d00u},
     {0x00000c00u, 0x00000d00u}},
    /* spec */
    {0x00000001u, 0x00011101u, 0x130c0300u, 0x00001c80u,
     {0xc8c40000u},
     {0xd8d11010u},
     {0x000100c0u},
     {0x000000c0u}},
    /* filter */
    {0x00000421u, 0x00011102u, 0x00000c00u, 0x00000080u,
     {0xc8c1c9c2u, 0xcac120ccu},
     {0xd8d1d9d2u, 0xdad130dcu},
     {0x00000c00u, 0x00000c00u},
     {0x00000c00u, 0x00000c00u}},
    /* untextured */
    {0x00000000u, 0x00011101u, 0x130c0300u, 0x00001180u,
     {0xc8c40000u},
     {0x00000000u},
     {0x000100c0u},
     {0x00000000u}},
    /* resolve */
    {0x00000021u, 0x00011101u, 0x00000c00u, 0x00001c80u,
     {0xc9d120c8u},
     {0xd8301010u},
     {0x00010c00u},
     {0x000000c0u}},
    /* reflection */
    {0x00000061u, 0x00011108u, 0x011d000cu, 0x00002080u,
     {0xc8c40000u, 0x00000000u, 0x00000000u, 0x1cc9cc3cu, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u},
     {0x31d430d1u, 0xd8dc1010u, 0xdcd11010u, 0x00000000u, 0xd8d91010u, 0xdcd11010u, 0xdd30c150u, 0x1dd11010u},
     {0x000100c0u, 0x00000000u, 0x00000000u, 0x00000c00u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u},
     {0x00000c00u, 0x000000c0u, 0x000000c0u, 0x00000000u, 0x000000c0u, 0x000000d0u, 0x00000d00u, 0x000200d0u}},
    /* diffuse */
    {0x00000001u, 0x00011101u, 0x00000c00u, 0x00001c80u,
     {0xc8c40000u},
     {0xd8301010u},
     {0x000100c0u},
     {0x000000c0u}},
    /* gloss */
    {0x00000061u, 0x00011105u, 0x00000c00u, 0x00001c80u,
     {0xc9200000u, 0x00000000u, 0x00000000u, 0xc1dd20ccu, 0x00000000u},
     {0xc1d430d1u, 0xd930c150u, 0x1dd11010u, 0xdc30dd30u, 0xdcd81010u},
     {0x000000c0u, 0x00000000u, 0x00000000u, 0x00000c00u, 0x00000000u},
     {0x00000c00u, 0x00000d00u, 0x000200d0u, 0x00000c00u, 0x000000c0u}},
    {1,0x11101,0xc00,0x1c80,{0xc8c10000},{0xd8d11010},{0xc0},{0xc0}},
    {1,0x11101,0x130c0300,0x1180,{0xc8c40000},{0},{0x100c0},{0}},
    {1,0x11101,0x130c0300,0x1c80,{0xc8c10000},{0xd2301010},{0xc0},{0xc0}},
    {1,0x11101,0x130c0300,0x1c80,{0xc8c10000},{0xd8d21010},{0xc0},{0xc0}},
    {0x1,0x11102,0x130c0300,0x1c80,{0xc8c40000,0xdcc120cc},{0xd8d41010,0x0},{0x100c0,0xc00},{0xc0,0x0}},
    {0x1,0x11101,0xc00,0x80,{0xc8200000},{0xd8301010},{0xc0},{0xc0}},
    {0xc1,0x11101,0xc00,0x3c80,{0xc4200000},{0xd9301010},{0xc0},{0xc0}},
    {0x21,0x11102,0xc00,0x80,{0xc1c90000,0xcdddc83d},{0xd1d91010,0xddddd83d},{0xd0,0xc00},{0xd0,0xc00}},
    {0x4,0x11101,0x13000300,0x1c80,{0x34280000},{0x34281010},{0xc0},{0xc0}},
    {0x61,0x11103,0xc,0x1c80,{0xc9d10000,0xc8c40000,0x14cdcc34},{0xd9d11010,0xd8301010,0x0},{0xd0,0x100c0,0xc00},{0xd0,0xc0,0x0}},
    {0x1,0x1,0xc,0x1c80,{0x4080000},{0x14200000},{0x10c00},{0xc00}},
    {0x1,0x11101,0xc,0x1c80,{0xc8c40000},{0xd8d41010},{0x100c0},{0xc0}},
    {0x1,0x11101,0xc00,0x80,{0xc8200000},{0x0},{0x100c0},{0x0}},
    /* rear: two independent 2D samples, preserve destination alpha. */
    {0x21u,0x11102u,0xc00u,0x1c80u,
     {0xc8d80000u,0xc9d9cc39u},{0,0xc9d9cc39u},
     {0xc0u,0xc00u},{0,0xc00u}},
    /* RGB = saturate(2*T0*V0), alpha = V0.a independent of texture alpha. */
    {1,1,0xc,0x1c80,{0x08040000},{0x14200000},{0x10c00},{0xc00}},
};
/* T0 and constant are UNORM, so signed/unsigned identity coincide.
 * Only AB is written. C and D have no observable result. */
static inline unsigned nv2a_factor_source(uint32_t icw,unsigned lane){
    unsigned a=icw>>24,b=(icw>>16)&255;
    if((a&0x1f)!=lane+8){unsigned tmp=a;a=b;b=tmp;}
    if((a!=lane+8&&a!=lane+0xc8)||(b&0xe0 && (b&0xe0)!=0xc0))return 0;
    unsigned src=(b&31)-lane;
    return src==1||src==2?src:0;
}
static inline int nv2a_wiiu_four_variant(const struct nv2a_pb_vsh *v){
    if(!v->rc_set||!v->shader_set)return 0;
    for(unsigned i=0;i<NV2A_GSH_COUNT;i++){
        /* A bound program that does not read FOG is unchanged by SET_FOG_ENABLE.
         * Programs that do read it are baked with the secondary fog varying. */
        if(!v->fog_enable&&i+1==NV2A_GSH_MIST)continue;
        if(v->shader_prog!=nv2a_programs[i].program||v->rc_ctl!=nv2a_programs[i].control||
           v->rc_fcw0!=nv2a_programs[i].final0||v->rc_fcw1!=nv2a_programs[i].final1)continue;
        if(i+1==NV2A_GSH_FACTOR&&v->rc_cocw[0]==0xc0&&v->rc_aocw[0]==0xc0&&
           nv2a_factor_source(v->rc_cicw[0],0)&&nv2a_factor_source(v->rc_aicw[0],16))return i+1;
        unsigned j=0;
        for(;j<(v->rc_ctl&255);j++)
            if(v->rc_cicw[j]!=nv2a_programs[i].ci[j]||v->rc_aicw[j]!=nv2a_programs[i].ai[j]||
               v->rc_cocw[j]!=nv2a_programs[i].co[j]||v->rc_aocw[j]!=nv2a_programs[i].ao[j])break;
        if(j==(v->rc_ctl&255))return i+1;
    }
    return 0;
}
static inline unsigned nv2a_wiiu_units(unsigned variant){
    if(!variant||variant>NV2A_GSH_COUNT)return 0;
    unsigned mode=nv2a_programs[variant-1].program;
    if(mode==4)return 0; /* PASSTHRU consumes coordinates, no texture. */
    unsigned units=0;
    while(mode){units++;mode>>=5;}
    return units;
}
/* Only independent, linear, single-mip 2D texture stages in this variant.
 * The capture layer checks the referenced byte spans. */
static inline int nv2a_wiiu_four_texture(const uint32_t *r,Texture *t,int cube){
    unsigned color=(r[1]>>8)&255,w=r[7]>>16,h=r[7]&65535,pitch=r[4]>>16;
    unsigned bpp=color==0x11?2:color==0x12?4:0;
    unsigned bc=color==0xc?8:color==0xe||color==0xf?16:0;
    if(color==6||color==5){bpp=color==5?2:4;w=1u<<((r[1]>>20)&15);h=1u<<((r[1]>>24)&15);pitch=w*bpp;}
    if(bc){w=1u<<((r[1]>>20)&15);h=1u<<((r[1]>>24)&15);pitch=((w+3)/4)*bc;}
    unsigned u=r[2]&15,v=(r[2]>>8)&15;
    if((!bpp&&!bc)||!w||!h||w>4096||h>4096||(bpp&&pitch<w*bpp)||
       !(r[3]&(1u<<30))||((r[1]>>16)&15)>1||!!(r[1]&4)!=cube||
       (cube&&(color!=6||w!=h||w>1024))||
       ((r[1]>>4)&15)!=2||u<1||u>4||v<1||v>4)return 0;
    *t=(Texture){.face_stride=cube?((pitch*h+127u)&~127u):0,.offset=r[0],.width=w,.height=h,.pitch=pitch,.color=color,
        .addr_u=u,.addr_v=v,.filter=r[5],.valid=1};
    return 1;
}
#endif
