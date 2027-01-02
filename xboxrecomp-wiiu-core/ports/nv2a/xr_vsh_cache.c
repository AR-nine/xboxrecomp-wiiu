/* Compile the upstream interpreter once in this translation unit to
 * share exact ALU, masked-write and exceptional floating-point rules. */
#include "nv2a_vsh_cpu.c"
#include "xr_vsh_cache.h"
#include "nv2a_backend_common.h"

typedef struct {uint8_t bank,reg,lane[4],neg,identity;} Operand;
typedef struct {
    Operand src[3];
    uint8_t mac,ilu,mr,ir,mm,im,output,om,unit,relative,dot,dst,scalar;
} Op;
struct XrVshProgram {
    unsigned length,start,inputs;
    bool screen;
    uint32_t key[NV2A_VSH_SLOTS][4];
    Op ops[NV2A_VSH_SLOTS];
};
static bool screen_ops(const Op *);
const XrVshProgram *xr_vsh_prepare(const uint32_t words[][4],unsigned start){
    static XrVshProgram table[32];
    /* Compact metadata avoids probing 32 large programs in Espresso's
     * D-cache. A hint never authorizes a hit without comparing all bytes. */
    static uint32_t tags[32];
    static uint8_t likely_slot[256];
    static unsigned next;
    if(!words||start>=NV2A_VSH_SLOTS)return NULL;
    const uint32_t (*code)[4]=words+start;
    uint32_t tag=(code[0][1]^code[0][2]^code[0][3]^start)*2654435761u;
    unsigned bucket=tag>>24,first=likely_slot[bucket];
    for(unsigned j=0;j<32;j++){
        unsigned slot=(first+j)&31;
        if(tags[slot]!=tag)continue;
        XrVshProgram *p=&table[slot];
        if(p->length&&p->start==start&&!memcmp(p->key,code,p->length*sizeof *code)){
            if(j)likely_slot[bucket]=slot;
            return p;
        }
    }
    unsigned pc=start;
    for(;pc<NV2A_VSH_SLOTS;pc++){
        if(NV2A_VSH_MAC(words[pc])>MAC_ARL)return NULL;
        if(NV2A_VSH_FINAL(words[pc]))break;
    }
    if(pc==NV2A_VSH_SLOTS)return NULL;
    unsigned slot=next++&31;
    likely_slot[bucket]=slot;
    tags[slot]=tag;
    XrVshProgram *p=&table[slot];
    p->inputs=0;p->length=pc-start+1;p->start=start;
    memcpy(p->key,code,p->length*sizeof *code);
    for(unsigned i=0;i<p->length;i++){
        const uint32_t *w=code[i];Op *op=&p->ops[i];
        op->mac=NV2A_VSH_MAC(w);op->ilu=NV2A_VSH_ILU(w);
        op->mr=NV2A_VSH_OUT_R(w);op->ir=op->mac?1:op->mr;
        op->mm=op->mr<=12?NV2A_VSH_MAC_MASK(w):0;
        op->im=op->ir<=12?NV2A_VSH_ILU_MASK(w):0;
        op->output=NV2A_VSH_O_ADDR(w);op->unit=NV2A_VSH_O_MUX(w);
        op->om=NV2A_VSH_ORB(w)&&op->output<NV2A_VSH_O_COUNT?NV2A_VSH_O_MASK(w):0;
        op->relative=NV2A_VSH_A0X(w);
        for(unsigned k=0;k<3;k++){
            struct nv2a_vsh_src s;nv2a_vsh_src_decode(w,k,&s);
            Operand *a=&op->src[k];
            a->bank=s.mux;a->neg=s.neg;a->identity=s.swz==0x1b;
            a->reg=s.mux==NV2A_VSH_MUX_C?NV2A_VSH_CONST(w):s.mux==NV2A_VSH_MUX_V?NV2A_VSH_INPUT(w):s.reg;
            /* Only fetch streams actually consumed by an ALU operand. */
            if(a->bank==NV2A_VSH_MUX_V&&
               ((k==0&&op->mac)||(k==1&&op->mac>=MAC_MUL&&op->mac!=MAC_ADD&&op->mac!=MAC_ARL)||
                (k==2&&(op->ilu||op->mac==MAC_ADD||op->mac==MAC_MAD))))
                p->inputs|=1u<<a->reg;
            for(unsigned j=0;j<4;j++)a->lane[j]=NV2A_VSH_SWZ(s.swz,j);
        }
        /* Common transform rows have an unmodified source, a constant
         * row and a single destination component. */
        Operand *a=op->src,*b=a+1;
        unsigned mask=op->mm|op->om;
        op->dot=op->scalar=0;
        if(!op->ilu&&!op->relative&&!op->unit&&mask&&!(mask&(mask-1))&&
           !(op->mm&&op->om)&&((op->mac>=MAC_MOV&&op->mac<=MAC_MAD)||
                              op->mac==MAC_MIN||op->mac==MAC_MAX)){
            unsigned lane=3-__builtin_ctz(mask);
            op->scalar=op->mac;
            op->dst=4*(op->mm?op->mr:12+op->output)+lane;
        }
        if((op->mac==MAC_DP4||op->mac==MAC_DP3)&&!op->ilu&&!op->relative&&
           !op->unit&&mask&&!(mask&(mask-1))&&!(op->mm&&op->om)&&
           a->identity&&!a->neg&&b->identity&&!b->neg&&
           (a->bank==NV2A_VSH_MUX_V||(a->bank==NV2A_VSH_MUX_R&&a->reg<=12))&&
           b->bank==NV2A_VSH_MUX_C&&b->reg<NV2A_VSH_CONSTANTS){
            op->dot=op->mac==MAC_DP4?4:3;
            op->dst=4*(op->mm?op->mr:12+op->output)+3-__builtin_ctz(mask);
        }
    }
    p->screen=p->length==6 && screen_ops(p->ops);
    return p;
}
unsigned xr_vsh_inputs(const XrVshProgram *p){return p->inputs;}
static inline __attribute__((always_inline)) vec4 fetch(const Operand *a,float r[][4],float c[][4],const float v[][4],int rel){
    const float *p=k_zero;
    if(a->bank==NV2A_VSH_MUX_R&&a->reg<=12)p=r[a->reg];
    else if(a->bank==NV2A_VSH_MUX_V)p=v[a->reg];
    else if(a->bank==NV2A_VSH_MUX_C){
        unsigned i=a->reg+(unsigned)rel;
        if(i<NV2A_VSH_CONSTANTS)p=c[i];
    }
    vec4 val;
    if(a->identity)memcpy(val.v,p,16);
    else {
        val.v[0]=p[a->lane[0]];val.v[1]=p[a->lane[1]];
        val.v[2]=p[a->lane[2]];val.v[3]=p[a->lane[3]];
    }
    if(a->neg)for(unsigned k=0;k<4;k++)val.v[k]=-val.v[k];
    return val;
}
static inline float component(const Operand *a,unsigned lane,const float r[][4],
                              const float c[][4],const float v[][4]){
    unsigned k=a->lane[lane];
    float x=0;
    if(a->bank==NV2A_VSH_MUX_R&&a->reg<=12)x=r[a->reg][k];
    else if(a->bank==NV2A_VSH_MUX_V)x=v[a->reg][k];
    else if(a->bank==NV2A_VSH_MUX_C&&a->reg<NV2A_VSH_CONSTANTS)x=c[a->reg][k];
    return a->neg?-x:x;
}
/* Constant writes are disabled for Kelvin drawing. Read all operands
 * before either unit commits. R12 aliases oPos. */
void xr_vsh_eval(const XrVshProgram *p,float c[][4],const float v[][4],Nv2aVshOut *out){
    /* Flat screen sprites use a translated position and depth remap.
     * Preserve the exact two rounding points and clamped reciprocal. */
    if(p->screen){
        const Op *ops=p->ops;
        const float *bias=c[ops[0].src[2].reg];
        const float z=(v[0][2]+bias[2])*c[ops[2].src[1].reg][2];
        memset(out->o,0,sizeof out->o);
        for(unsigned i=0;i<NV2A_VSH_O_COUNT;i++)out->o[i][3]=1;
        out->o[0][0]=v[0][0]+bias[0];out->o[0][1]=v[0][1]+bias[1];
        out->o[0][2]=z*rcc(bias[3])+c[ops[3].src[2].reg][2];
        out->o[0][3]=bias[3];
        memcpy(out->o[9],v[1],16);memcpy(out->o[3],v[2],16);
        out->steps=6;out->ok=1;
        return;
    }
    float r[12+NV2A_VSH_O_COUNT][4]={{0}};
    for(unsigned j=12;j<12+NV2A_VSH_O_COUNT;j++)r[j][3]=1;
    int address=0;
    for(const Op *op=p->ops;op<p->ops+p->length;op++){
        if(op->dot){
            const Operand *src=op->src;
            const float *x=src->bank==NV2A_VSH_MUX_V?v[src->reg]:r[src->reg];
            const float *y=c[src[1].reg];
            float d=x[0]*y[0]+x[1]*y[1]+x[2]*y[2];
            if(op->dot==4)d+=x[3]*y[3];
            r[op->dst>>2][op->dst&3]=d;
            continue;
        }
        if(op->scalar){
            const Operand *s=op->src;
            unsigned k=op->dst&3;
            float x=component(s,k,r,c,v);
            if(op->scalar==MAC_ADD)x+=component(s+2,k,r,c,v);
            else if(op->scalar!=MAC_MOV){
                float y=component(s+1,k,r,c,v);
                if(op->scalar==MAC_MUL)x*=y;
                else if(op->scalar==MAC_MAD)x=x*y+component(s+2,k,r,c,v);
                else if(op->scalar==MAC_MIN)x=x<y?x:y;
                else x=x>y?x:y;
            }
            r[op->dst>>2][k]=x;
            continue;
        }
        int rel=op->relative?address:0,wm=0,wi=0;
        unsigned mac=op->mac;
        vec4 a={{0}},b={{0}},d={{0}},m,l;
        if(mac)a=fetch(op->src,r,c,v,rel);
        if(mac>=MAC_MUL&&mac!=MAC_ADD&&mac!=MAC_ARL)b=fetch(op->src+1,r,c,v,rel);
        if(op->ilu||mac==MAC_ADD||mac==MAC_MAD)d=fetch(op->src+2,r,c,v,rel);
        if(mac==MAC_ARL)address=(int)floorf(a.v[0]+0.001f);
        else if(mac)m=run_mac(mac,&a,&b,&d,&wm);
        if(op->ilu)l=run_ilu(op->ilu,&d,&wi);
        if(wm&&op->mm)write_masked(r[op->mr],&m,op->mm);
        if(wm&&!op->unit&&op->om)write_masked(r[12+op->output],&m,op->om);
        if(wi&&op->im)write_masked(r[op->ir],&l,op->im);
        if(wi&&op->unit&&op->om)write_masked(r[12+op->output],&l,op->om);
    }
    memcpy(out->o,r+12,sizeof out->o);out->steps=p->length;out->ok=1;
}

static bool source(const Operand *a,unsigned bank,unsigned reg,unsigned swizzle){
    if(a->bank!=bank||a->reg!=reg||a->neg)return false;
    for(unsigned i=0;i<4;i++)if(a->lane[i]!=((swizzle>>(6-i*2))&3))return false;
    return true;
}
static bool screen_ops(const Op *q){
    const unsigned mac[]={MAC_ADD,MAC_MOV,MAC_MUL,MAC_MAD,MAC_MOV,MAC_MOV};
    const unsigned dest[]={0,0,0,0,9,3},masks[]={14,1,2,2,15,15};
    for(unsigned i=0;i<6;i++){
        if(q[i].mac!=mac[i]||q[i].output!=dest[i]||q[i].om!=masks[i]||
           q[i].mm||q[i].unit||q[i].relative||q[i].ilu!=(i==1?ILU_RCC:0)||
           q[i].im!=(i==1?8:0))return false;
    }
    unsigned k=q[0].src[2].reg,z=q[2].src[1].reg,d=q[3].src[2].reg;
    return k<192&&z<192&&d<192&&source(q[0].src,2,0,26)&&source(q[0].src+2,3,k,26)&&
        source(q[1].src,3,k,27)&&source(q[1].src+2,3,k,255)&&
        source(q[2].src,1,12,170)&&source(q[2].src+1,3,z,170)&&
        source(q[3].src,1,12,170)&&source(q[3].src+1,1,1,0)&&source(q[3].src+2,3,d,27)&&
        source(q[4].src,2,1,27)&&source(q[5].src,2,2,27);
}
/* Two planar texture coordinates from position Z and X. The output
 * lanes of the viewport pair do not depend on the unused W swizzle. */
static bool planar(const XrVshProgram *p,const float c[][4],XrMatrixPlan *o){
    const Op *q=p->ops;
    for(unsigned i=4;i<11;i++)if(q[i].relative)return false;
    for(unsigned j=0;j<2;j++){
        const Op *add=q+4+j,*mul=q+8+j;
        unsigned reg=j?11:0;
        const Operand *offset=add->src+2,*scale=mul->src+1;
        if(add->mac!=MAC_ADD||add->ilu||add->mr!=reg||add->mm!=8||add->om||
           !source(add->src,2,0,j?0:0xaa)||offset->reg>=192||!source(offset,3,offset->reg,0x55)||
           mul->mac!=MAC_MUL||mul->ilu||mul->mm||mul->unit||mul->output!=10||mul->om!=(8>>j)||
           !source(mul->src,1,reg,0)||scale->reg>=192||!source(scale,3,scale->reg,0))return false;
        if(j&&(o->uv1_offset!=c[offset->reg][1]||o->uv1_scale!=c[scale->reg][0]))return false;
        o->uv1_offset=c[offset->reg][1];o->uv1_scale=c[scale->reg][0];
    }
    const Op *m=q+6,*uv=q+7,*a=q+10;
    if(m->mac!=MAC_MUL||m->ilu!=ILU_RCC||m->im!=8||m->mm||m->unit||m->output||m->om!=14||
       !source(m->src,1,12,0x1a)||m->src[1].reg>=192||!source(m->src+1,3,m->src[1].reg,0x1a)||
       !source(m->src+2,1,12,255)||uv->mac||uv->ilu!=ILU_MOV||uv->im||!uv->unit||
       uv->output!=9||uv->om!=15||!source(uv->src+2,2,9,0x1b)||
       a->mac!=MAC_MAD||a->ilu||a->mm||a->unit||a->output||a->om!=14||
       !source(a->src,1,12,0x1a)||!source(a->src+1,1,1,0)||
       a->src[2].reg>=192||!source(a->src+2,3,a->src[2].reg,0x1a))return false;
    memcpy(o->scale,c[m->src[1].reg],16);
    memcpy(o->offset,c[a->src[2].reg],16);
    o->uv=o->project_uv1=true;
    return true;
}
/* Match lighting expressions by their register dependencies. Constant
 * operands name parameter roles, never guest register numbers. */
typedef struct {
    unsigned mac,a,b,c,temp,output,ilu,im;
} LightingStep;
#define R(i) (0x1000u | ((i)<<8) | 27)
#define V(i) (0x2000u | ((i)<<8) | 27)
#define K(i) (0x3000u | ((i)<<8) | 27)
#define SW(x,s) (((x)&~255u)|(s))
#define X(x) SW(x,0)
#define Y(x) SW(x,85)
#define Z(x) SW(x,170)
#define W(x) SW(x,255)
#define NEG(x) ((x)|0x8000u)
#define DST(r,m) (((r)<<4)|(m))
#define ILU_OUT(r,m) (256|DST(r,m))
#define POS(k,m) {MAC_DP4,V(0),K(k),0,0,DST(0,m),0,0}
#define VIEW {MAC_MUL,R(12),K(4),W(R(12)),0,DST(0,14),ILU_RCC,8}
#define PROJECT {MAC_MAD,R(12),X(R(1)),K(5),0,DST(0,14),0,0}
#define STEP(op,a,b,c,r,m) {MAC_##op,a,b,c,DST(r,m),0,0,0}
#define EMIT(op,a,b,c,r,m) {MAC_##op,a,b,c,0,DST(r,m),0,0}
static const LightingStep directional[]={
    STEP(ADD,V(0),0,NEG(K(6)),2,14),
    STEP(DP3,V(2),K(7),0,5,1),
    {MAC_DP3,R(2),R(2),V(3),DST(3,1),ILU_OUT(3,14),ILU_MOV,0},
    STEP(MOV,K(8),0,0,9,9),
    {MAC_MUL,V(2),W(R(5)),W(R(3)),DST(6,14),0,ILU_RSQ,1},
    EMIT(ADD,SW(V(9),21),0,SW(K(9),21),9,12),
    STEP(MUL,R(2),W(R(1)),0,4,14),
    STEP(ADD,R(6),0,R(6),7,14),
    POS(0,8),STEP(ADD,R(7),0,NEG(K(7)),8,14),
    POS(1,4),STEP(DP3,R(4),R(8),0,9,4),POS(3,1),
    {MAC_DP4,V(0),K(2),R(9),0,DST(0,2),ILU_LIT,2},
    EMIT(MUL,W(V(3)),Z(R(1)),0,3,1),
    EMIT(MIN,Z(R(12)),Z(K(10)),0,5,15),VIEW,PROJECT
};
static const LightingStep reflection[]={
    STEP(DP3,V(2),K(6),0,2,8),STEP(DP3,V(2),K(7),0,2,4),
    STEP(DP3,V(2),K(8),0,2,2),STEP(MOV,W(V(2)),0,0,2,1),
    {MAC_DP4,R(2),K(9),V(9),DST(3,8),ILU_OUT(9,15),ILU_MOV,0},
    STEP(DP4,R(2),K(10),0,3,4),STEP(DP4,R(2),K(11),0,3,2),
    STEP(DP4,R(2),K(12),0,3,1),STEP(DP4,V(0),K(6),0,4,8),
    EMIT(DP4,R(3),R(2),0,3,14),
    STEP(DP4,V(0),K(7),0,4,4),STEP(DP4,V(0),K(8),0,4,2),
    STEP(ADD,K(13),0,NEG(R(4)),5,14),
    STEP(ADD,SW(R(2),26),0,SW(R(2),26),9,14),
    STEP(DP3,R(5),R(5),0,6,1),POS(1,4),
    {MAC_DP4,V(0),K(0),W(R(6)),0,DST(0,8),ILU_RSQ,1},
    POS(2,2),STEP(MUL,R(5),W(R(1)),0,7,14),
    STEP(DP3,R(7),R(2),0,8,1),STEP(DP3,R(2),R(7),0,10,1),
    EMIT(MAD,SW(R(9),26),W(R(8)),NEG(SW(R(7),26)),10,14),
    STEP(MAX,W(R(10)),NEG(W(R(10))),0,11,1),
    STEP(ADD,W(K(14)),0,NEG(W(R(11))),0,1),POS(3,1),
    STEP(MUL,W(R(0)),W(R(0)),0,2,8),STEP(MUL,X(R(2)),X(R(2)),0,3,8),
    STEP(MUL,X(R(3)),W(R(0)),0,4,8),
    STEP(MAD,X(R(4)),Y(K(14)),X(K(14)),5,8),VIEW,
    EMIT(MIN,X(R(5)),Z(K(14)),0,3,1),PROJECT
};
/* Three 3x4 rows are blended per vertex. The two address registers
 * are relative to the first set, while the third term is absolute.
 * All projection and illumination constants are named by role. */
#define XYZ(s) SW(s,26)
#define PAL(i) (0x4000u|((i)<<8)|27u)
#define REL(op,a,b,c,r) {MAC_##op,a,b,c,0x100u|DST(r,15),0,0,0}
static const LightingStep weighted[]={
    {MAC_ARL,X(V(4)),0,0,0,0,0,0},
    STEP(MOV,W(V(0)),0,0,9,1),
    REL(MUL,X(V(5)),PAL(0),0,6), REL(MUL,X(V(5)),PAL(1),0,7),
    REL(MUL,X(V(5)),PAL(2),0,8),
    {MAC_ARL,Y(V(4)),0,0,0,0,0,0},
    STEP(MOV,W(V(2)),0,0,0,1),
    REL(MAD,Y(V(5)),PAL(0),R(6),6), REL(MAD,Y(V(5)),PAL(1),R(7),7),
    REL(MAD,Y(V(5)),PAL(2),R(8),8),
    STEP(MAD,Z(V(5)),PAL(3),R(6),6,15), STEP(MAD,Z(V(5)),PAL(4),R(7),7,15),
    STEP(MAD,Z(V(5)),PAL(5),R(8),8,15),
    STEP(DP4,V(0),R(6),0,9,8),STEP(DP4,V(0),R(7),0,9,4),STEP(DP4,V(0),R(8),0,9,2),
    STEP(DP3,XYZ(V(2)),XYZ(R(6)),0,10,8),STEP(DP3,XYZ(V(2)),XYZ(R(7)),0,10,4),
    STEP(DP3,XYZ(V(2)),XYZ(R(8)),0,10,2),
    {MAC_DP4,R(9),K(6),V(9),DST(2,8),ILU_OUT(9,15),ILU_MOV,0},
    STEP(DP3,XYZ(R(10)),XYZ(K(6)),0,0,8),
    STEP(DP3,XYZ(R(10)),XYZ(K(7)),0,0,4),
    STEP(DP3,XYZ(R(10)),XYZ(K(8)),0,0,2),
    STEP(DP4,R(9),K(7),0,2,4),STEP(DP4,R(9),K(8),0,2,2),
    STEP(ADD,XYZ(K(13)),0,NEG(XYZ(R(2))),3,14),
    EMIT(DP4,R(9),K(0),0,0,8),
    STEP(DP3,XYZ(R(3)),XYZ(R(3)),0,3,1),
    EMIT(DP4,R(9),K(1),0,0,4),
    {MAC_DP4,R(9),K(2),W(R(3)),0,DST(0,2),ILU_RSQ,1},
    EMIT(DP4,R(9),K(3),0,0,1),
    STEP(MUL,XYZ(R(3)),W(R(1)),0,3,14),
    {MAC_DP3,XYZ(R(0)),XYZ(R(3)),W(R(12)),DST(5,1),0,ILU_RCC,8},
    STEP(DP4,R(0),K(9),0,11,8),
    STEP(MAX,W(R(5)),NEG(W(R(5))),0,5,1),
    STEP(ADD,W(K(14)),0,NEG(W(R(5))),5,1),
    STEP(DP4,R(0),K(10),0,11,4),
    STEP(MUL,W(R(5)),W(R(5)),0,5,8),STEP(MUL,X(R(5)),X(R(5)),0,5,8),
    STEP(MUL,X(R(5)),W(R(5)),0,5,8),
    STEP(DP4,R(0),K(11),0,11,2),STEP(DP4,R(0),K(12),0,11,1),
    STEP(DP3,XYZ(R(3)),XYZ(R(0)),0,4,1),
    STEP(ADD,XYZ(R(0)),0,XYZ(R(0)),4,14),
    STEP(MAD,X(R(5)),Y(K(14)),X(K(14)),5,8),
    EMIT(MUL,XYZ(R(12)),XYZ(K(4)),0,0,14),
    EMIT(DP4,R(11),R(0),0,3,14),
    EMIT(MAD,XYZ(R(4)),W(R(4)),NEG(XYZ(R(3))),10,14),
    EMIT(MIN,X(R(5)),Z(K(14)),0,3,1),
    EMIT(MAD,XYZ(R(12)),X(R(1)),XYZ(K(5)),0,14)
};
#undef REL
#undef PAL
#undef XYZ
#undef R
#undef V
#undef K
#undef SW
#undef X
#undef Y
#undef Z
#undef W
#undef NEG
#undef DST
#undef ILU_OUT
#undef POS
#undef VIEW
#undef PROJECT
#undef STEP
#undef EMIT

static bool lighting(const XrVshProgram *p,const float c[][4],XrMatrixPlan *o){
    bool skin=p->length==sizeof weighted/sizeof *weighted;
    bool cube=skin||p->length==sizeof reflection/sizeof *reflection;
    if(!cube&&p->length!=sizeof directional/sizeof *directional)return false;
    const LightingStep *steps=skin?weighted:cube?reflection:directional;
    /* The unmodulated LIT variant exports specular directly. */
    const LightingStep spec={MAC_MOV,0x11aa,0,0,0,0x31,0,0};
    o->full_specular=!cube && p->ops[14].mac==MAC_MOV;
    o->skinned=skin;
    memset(o->bone,255,sizeof o->bone);
    const float *k[15]={0};
    for(unsigned i=0;i<p->length;i++){
        const LightingStep *s=o->full_specular&&i==14?&spec:steps+i;
        const Op *op=p->ops+i;
        unsigned t=op->mm?op->mr*16u+op->mm:0;
        unsigned out=op->om?op->unit*256u+op->output*16u+op->om:0;
        if(op->relative)t|=0x100;
        if(op->mac!=s->mac||op->ilu!=s->ilu||op->im!=s->im||
           t!=s->temp||out!=s->output)return false;
        unsigned src[3]={s->a,s->b,s->c};
        for(unsigned j=0;j<3;j++)if(src[j]){
            const Operand *a=op->src+j;
            unsigned id=(src[j]>>8)&15,bank=(src[j]>>12)&7;
            if(a->neg!=(src[j]>>15))return false;
            if(bank==4u){
                if(a->bank!=NV2A_VSH_MUX_C||a->reg>=NV2A_VSH_CONSTANTS||id>=6||
                   (o->bone[id]!=255&&o->bone[id]!=a->reg))return false;
                o->bone[id]=a->reg;
            }else if(a->bank!=bank)return false;
            else if(bank==NV2A_VSH_MUX_C){
                if(a->reg>=NV2A_VSH_CONSTANTS||(k[id]&&k[id]!=c[a->reg]))return false;
                k[id]=c[a->reg];
            }else if(a->reg!=id)return false;
            for(unsigned l=0;l<4;l++)if(a->lane[l]!=((src[j]>>(6-2*l))&3))return false;
        }
    }
    for(unsigned i=0;i<(cube?15u:11u);i++){
        if(!k[i])return false;
        for(unsigned j=0;j<4;j++)if(!isfinite(k[i][j]))return false;
        if(i<4)memcpy(o->rows[i],k[i],16);
    }
    memcpy(o->scale,k[4],16);memcpy(o->offset,k[5],16);
    o->uv=true;o->light=cube?XR_LIGHT_CUBE:XR_LIGHT_DIRECTIONAL;
    if(cube){
        for(unsigned i=0;i<9;i++)memcpy(o->effects[i],k[i+6],16);
    }else{
        o->color=true;o->fog=true;o->fog_max=k[10][2];
        memcpy(o->effects[7],k[6],16);memcpy(o->effects[3],k[7],16);
        memcpy(o->effects[8],k[8],16);memcpy(o->uv_add,k[9],8);
    }
    return true;
}
/* Remaining affine effects. The first four complete DP4 outputs have
 * already been accepted. Keep UV1 distinct from the projected pair. */
static bool output_is(const Op *q,unsigned mac,unsigned out,unsigned mask){
    return q->mac==mac&&!q->ilu&&!q->im&&!q->mm&&!q->unit&&q->output==out&&q->om==mask;
}
static bool constant_is(const Operand *a,unsigned sw){
    return a->reg<NV2A_VSH_CONSTANTS&&source(a,3,a->reg,sw);
}
static bool effects(const XrVshProgram *p,const float c[][4],XrMatrixPlan *o){
    const Op *q=p->ops+4,*end=p->ops+p->length-1;
    if(p->length!=7&&p->length!=9&&p->length!=11)return false;
    for(const Op *x=q;x<=end;x++)if(x->relative)return false;
    const bool scroll=p->length==9;
    unsigned sw=scroll?26u:27u;
    if(!output_is(end,MAC_MAD,0,14)||!source(end->src,1,12,sw)||
       !source(end->src+1,1,1,0)||!constant_is(end->src+2,sw))return false;
    const Op *m=scroll?q:end-1,*rc=scroll?q+1:m;
    if(m->mac!=MAC_MUL||m->mm||m->unit||m->output||m->om!=14||
       !source(m->src,1,12,sw)||!constant_is(m->src+1,sw)||
       rc->ilu!=ILU_RCC||rc->im!=8||!source(rc->src+2,1,12,255))return false;
    if(scroll){
        if(m->ilu||m->im||rc->mac!=MAC_MOV||rc->unit||rc->mm||
           rc->output!=9||rc->om!=15||!source(rc->src,2,9,27))return false;
        const Op *copy=q+2,*shift=q+3;
        if(copy->mac||copy->ilu!=ILU_MOV||copy->im||copy->mm||!copy->unit||
           copy->output!=10||copy->om!=7||!source(copy->src+2,2,10,0x5b)||
           !output_is(shift,MAC_ADD,10,8)||!source(shift->src,2,10,0)||
           !constant_is(shift->src+2,255))return false;
        o->light=XR_LIGHT_SCROLL;o->uv=true;
        o->effects[0][0]=c[shift->src[2].reg][3];
    }else if(p->length==7){
        if(!output_is(q,MAC_MOV,3,15)||!constant_is(q->src,27))return false;
        o->light=XR_LIGHT_CONSTANT;
        memcpy(o->effects[0],c[q->src[0].reg],16);
    }else{
        const Op *dp=q+1,*fog=q+2,*scale=q+3,*bias=q+4;
        if(!output_is(q,MAC_MOV,9,15)||!source(q->src,2,9,27)||
           dp->mac!=MAC_DP3||dp->ilu||dp->im||dp->om||dp->mr!=2||dp->mm!=15||
           !source(dp->src,2,2,27)||!constant_is(dp->src+1,27)||
           !output_is(fog,MAC_MIN,5,15)||!source(fog->src,1,12,170)||
           !constant_is(fog->src+1,170)||
           scale->mac!=MAC_MUL||scale->ilu||scale->im||scale->om||scale->mr!=3||scale->mm!=15||
           !source(scale->src,1,2,27)||!constant_is(scale->src+1,27)||
           !output_is(bias,MAC_ADD,3,15)||!source(bias->src,1,3,27)||!constant_is(bias->src+2,27))return false;
        o->light=XR_LIGHT_DIFFUSE;o->uv=true;o->fog=true;
        o->fog_max=c[fog->src[1].reg][2];
        memcpy(o->effects[0],c[dp->src[1].reg],16);
        memcpy(o->effects[1],c[scale->src[1].reg],16);
        memcpy(o->effects[2],c[bias->src[2].reg],16);
    }
    memcpy(o->scale,c[m->src[1].reg],16);
    memcpy(o->offset,c[end->src[2].reg],16);
    return true;
}

/* The viewport multiply can precede UV transfer. The parallel reciprocal
 * still sees the original position W. The optional color is either an
 * ILU copy or a doubled particle color, saturated at the output. */
static bool delayed_rcc(const XrVshProgram *p,const float c[][4],XrMatrixPlan *o){
    const Op *mul=p->ops+4,*tex=mul+1,*mad=p->ops+p->length-1;
    if(p->length!=7&&p->length!=8)return false;
    for(const Op *x=mul;x<=mad;x++)if(x->relative||x->mm)return false;
    if(mul->mac!=MAC_MUL||mul->ilu||mul->unit||mul->output||mul->om!=14||
       !source(mul->src,1,12,0x1a)||mul->src[1].reg>=192||!source(mul->src+1,3,mul->src[1].reg,0x1a)||
       tex->mac!=MAC_MOV||tex->ilu!=ILU_RCC||tex->unit||tex->im!=8||tex->output!=9||tex->om!=15||
       !source(tex->src,2,9,0x1b)||!source(tex->src+2,1,12,0xff)||
       mad->mac!=MAC_MAD||mad->ilu||mad->unit||mad->output||mad->om!=14||
       !source(mad->src,1,12,0x1a)||!source(mad->src+1,1,1,0)||
       mad->src[2].reg>=192||!source(mad->src+2,3,mad->src[2].reg,0x1a))return false;
    if(p->length==8){
        const Op *color=tex+1;
        if(color->output!=3||color->om!=15||color->im||!source(color->src+2,2,3,0x1b))return false;
        if(color->mac==MAC_ADD&&!color->ilu&&!color->unit&&source(color->src,2,3,0x1b))o->twice=true;
        else if(color->mac||color->ilu!=ILU_MOV||!color->unit)return false;
        o->color=true;
    }
    o->uv=true;
    memcpy(o->scale,c[mul->src[1].reg],16);
    memcpy(o->offset,c[mad->src[2].reg],16);
    return true;
}

bool xr_vsh_effect_pack(const XrMatrixPlan *m,const float v[][4],const float *fog,uint32_t dst[20]){
    float out[20]={0};
    memcpy(out,v[0],16);
    if(m->uv){
        if(v[9][3]!=1.f)return false;
        memcpy(out+4,v[9],8);
    }
    if(m->light==XR_LIGHT_DIFFUSE)memcpy(out+6,v[2],12);
    if(m->light==XR_LIGHT_SCROLL)memcpy(out+10,v[10],8);
    if(fog)memcpy(out+12,fog,12);
    for(unsigned i=0;i<15;i++)if(!(fabsf(out[i])<0x1p25f))return false;
    memcpy(dst,out,sizeof out);
    return true;
}

/* Native HalNvVertex lanes. Preserve full precision after blending and
 * avoid a second quantization of the CMP normal. Do not publish any
 * partially prepared draw. Unusual W, invalid addresses and exceptional
 * arithmetic fall back to the original program before submission. */
bool xr_vsh_skin_pack(const XrMatrixPlan *m,const float c[][4],const float v[][4],uint32_t dst[20]){
    if(v[0][3]!=1.f || v[2][3]!=1.f)return false;
    /* Use the full-float Latte lighting path for rigid objects too.
     * Identity palette rows keep the original CMP normal and avoid the
     * second packed normal conversion on reflective windows. */
    if(!m->skinned){
        if(m->light!=XR_LIGHT_CUBE)return false;
        float rigid[20]={v[0][0],v[0][1],v[0][2],v[2][2],v[9][0],v[9][1],
                         1,0,0,0, 0,1,0,0, v[2][0],v[2][1], 0,0,1,0};
        for(unsigned i=0;i<20;i++)if(!(fabsf(rigid[i])<0x1p25f))return false;
        memcpy(dst,rigid,sizeof rigid);
        return true;
    }
    unsigned address[2];
    for(unsigned i=0;i<2;i++){
        float x=v[4][i]+.001f;
        if(!(x>=-192.f && x<192.f))return false;
        address[i]=(unsigned)(int)floorf(x);
    }
    float out[20]={v[0][0],v[0][1],v[0][2],v[2][2],v[9][0],v[9][1]};
    out[14]=v[2][0];out[15]=v[2][1];
    for(unsigned j=0;j<3;j++){
        unsigned x=m->bone[j]+address[0],y=m->bone[j]+address[1];
        if(x>=NV2A_VSH_CONSTANTS||y>=NV2A_VSH_CONSTANTS)return false;
        const float *a=c[x],*b=c[y],*fixed=c[m->bone[j+3]];
        for(unsigned k=0;k<4;k++){
            float val=v[5][0]*a[k];
            val=v[5][1]*b[k]+val;
            out[(j==0?6:j==1?10:16)+k]=v[5][2]*fixed[k]+val;
        }
    }
    for(unsigned i=0;i<20;i++)if(!(fabsf(out[i])<0x1p25f))return false;
    memcpy(dst,out,sizeof out);
    return true;
}

/* Strict dataflow recognizer. Four independent DP4 lanes, optional
 * MIN fog and pass-through varyings, then viewport MUL+RCC and MAD.
 * Reject aliases, extra writes and dependencies outside this subset. */
bool xr_vsh_lower(const XrVshProgram *p,const float c[][4],XrMatrixPlan *o){
    if(!p||p->length<6)return false;
    unsigned lanes=0;
    memset(o,0,sizeof *o);
    if(p->length>11)return lighting(p,c,o);
    if(p->length==10)return false;
    for(unsigned i=0;i<p->length;i++){
        const Op *op=&p->ops[i];const Operand *a=op->src,*b=a+1,*d=a+2;
        if(i==4&&lanes==15&&effects(p,c,o))break;
        if(i==4&&lanes==15&&(p->length==7||p->length==8)&&
           op->mac==MAC_MUL&&!op->ilu){
            if(!delayed_rcc(p,c,o))return false;
            break;
        }
        if(p->length==11&&i==4){
            if(lanes!=15||!planar(p,c,o))return false;
            break;
        }
        if(op->relative||op->mm||op->unit||!op->om)return false;
        if(i+2==p->length){
            if(lanes!=15||op->mac!=MAC_MUL||op->ilu!=ILU_RCC||op->im!=8||
               op->output||op->om!=14||!source(a,1,12,0x1b)||
               !source(b,3,b->reg,0x1b)||b->reg>=192||!source(d,1,12,255))return false;
            memcpy(o->scale,c[b->reg],16);
            continue;
        }
        if(op->ilu||op->im)return false;
        if(i+1==p->length){
            if(op->mac!=MAC_MAD||op->output||op->om!=14||
               !source(a,1,12,0x1b)||!source(b,1,1,0)||
               !source(d,3,d->reg,0x1b)||d->reg>=192)return false;
            memcpy(o->offset,c[d->reg],16);
        }else if(op->mac==MAC_DP4&&!op->output&&!(op->om&(op->om-1))&&
                 !(lanes&op->om)&&source(a,2,0,0x1b)&&source(b,3,b->reg,0x1b)&&b->reg<192){
            lanes|=op->om;
            memcpy(o->rows[3-__builtin_ctz(op->om)],c[b->reg],16);
        }else if(op->mac==MAC_MIN&&op->output==5&&op->om==15&&(lanes&2)&&
                 !o->fog&&source(a,1,12,0xaa)&&source(b,3,b->reg,0xaa)&&b->reg<192){
            o->fog=true;o->fog_max=c[b->reg][2];
        }else if(op->mac==MAC_MOV&&op->output==3&&op->om==15&&!o->color&&source(a,2,3,0x1b)){
            o->color=true;
        }else if(op->output==9&&!o->uv&&op->mac==MAC_MOV&&op->om==15&&source(a,2,9,0x1b)){
            o->uv=true;
        }else if(op->output==9&&!o->uv&&op->mac==MAC_ADD&&op->om==12&&
                 source(a,2,9,0x15)&&source(d,3,d->reg,0x15)&&d->reg<192){
            o->uv=true;memcpy(o->uv_add,c[d->reg],8);
        }else return false;
    }
    for(unsigned i=0;i<4;i++){
        for(unsigned j=0;j<4;j++)if(!isfinite(o->rows[i][j]))return false;
        if(!isfinite(o->scale[i])||!isfinite(o->offset[i]))return false;
    }
    return true;
}

static inline float light_dp3(const float *a,const float *b){
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
}
static inline float light_dp4(const float *a,const float *b){
    return light_dp3(a,b)+a[3]*b[3];
}

#if defined(ESPRESSO) && (defined(__PPC__) || defined(__powerpc__))
/* One position and one normal in the two lanes. Keep the order of the
 * existing Espresso DP3 (y product, then x and z fused adds), and apply
 * translation only to the position. Do not depend on the GQRs. */
static inline void cube_basis(const float k[][4],const float *p,const float *normal,
                              float v[3],float n[4]) {
    float px,py,pz,nx,ny,nz,x,y,z;
    __asm__(
        ".machine push\n\t.machine gekko\n\t"
        "lfs %6,0(%[p])\n\tlfs %7,4(%[p])\n\tlfs %8,8(%[p])\n\t"
        "lfs %0,0(%[n])\n\tlfs %1,4(%[n])\n\tlfs %2,8(%[n])\n\t"
        "ps_merge00 %6,%6,%0\n\tps_merge00 %7,%7,%1\n\tps_merge00 %8,%8,%2\n\t"
        "lfs %0,4(%[k])\n\tlfs %1,20(%[k])\n\tlfs %2,36(%[k])\n\t"
        "ps_muls0 %0,%7,%0\n\tps_muls0 %1,%7,%1\n\tps_muls0 %2,%7,%2\n\t"
        "lfs %3,0(%[k])\n\tlfs %4,16(%[k])\n\tlfs %5,32(%[k])\n\t"
        "ps_madds0 %0,%6,%3,%0\n\tps_madds0 %1,%6,%4,%1\n\tps_madds0 %2,%6,%5,%2\n\t"
        "lfs %3,8(%[k])\n\tlfs %4,24(%[k])\n\tlfs %5,40(%[k])\n\t"
        "ps_madds0 %0,%8,%3,%0\n\tps_madds0 %1,%8,%4,%1\n\tps_madds0 %2,%8,%5,%2\n\t"
        "ps_merge11 %3,%0,%0\n\tps_merge11 %4,%1,%1\n\tps_merge11 %5,%2,%2\n\t"
        ".machine pop"
        : "=&f"(px),"=&f"(py),"=&f"(pz),"=&f"(nx),"=&f"(ny),"=&f"(nz),
          "=&f"(x),"=&f"(y),"=&f"(z)
        : [k]"b"(k),[p]"b"(p),[n]"b"(normal),
          "m"(k[0]),"m"(k[1]),"m"(k[2]),
          "m"(*(const float (*)[3])p),"m"(*(const float (*)[3])normal));
    n[0]=nx;n[1]=ny;n[2]=nz;
    v[0]=k[7][0]-(px+k[0][3]*p[3]);
    v[1]=k[7][1]-(py+k[1][3]*p[3]);
    v[2]=k[7][2]-(pz+k[2][3]*p[3]);
}
#endif

static inline __attribute__((always_inline)) void light_eval(
        const XrMatrixPlan *plan,const float input[][4],float d0[4],float t1[3],bool paired){
    const float (*k)[4]=plan->effects;
    const float *p=input[0],*normal=input[2],*eye=k[7],*coeff=k[8];
    const bool cube=plan->light==XR_LIGHT_CUBE;
    float n[4],v[3];
#if defined(ESPRESSO) && (defined(__PPC__) || defined(__powerpc__))
    if(paired && cube)cube_basis(k,p,normal,v,n);
    else
#else
    (void)paired;
#endif
    for(unsigned j=0;j<3;j++){
        n[j]=cube?light_dp3(k[j],normal):normal[j];
        v[j]=cube?eye[j]-light_dp4(k[j],p):p[j]-eye[j];
    }
    n[3]=normal[3];
    float len2=light_dp3(v,v);
    float inv=len2>0.f?1.f/sqrtf(len2):0.f;
    for(unsigned j=0;j<3;j++)v[j]*=inv;
    if(cube){
        /* The guest's quadratic light form already encodes material scale.
         * Apply register-combiner scaling only in the pixel stage. */
        float l[4];
#ifdef ESPRESSO
#pragma GCC unroll 4
#endif
        for(unsigned j=0;j<4;j++)l[j]=light_dp4(k[3+j],n);
        d0[0]=d0[1]=d0[2]=light_dp4(l,n);
        float d=light_dp3(v,n),f=coeff[3]-fabsf(d),f2=f*f;
#ifdef ESPRESSO
#pragma GCC unroll 3
#endif
        for(unsigned j=0;j<3;j++)t1[j]=(n[j]+n[j])*d-v[j];
        float a=f2*f2*f*coeff[1]+coeff[0];
        d0[3]=a<coeff[2]?a:coeff[2];
    }else{
        float d=light_dp3(n,k[3]),r[3];
        for(unsigned j=0;j<3;j++){
            float h=n[j]*d;
            r[j]=h+h-k[3][j];
            d0[j]=input[3][j];
            t1[j]=0.f;
        }
        vec4 arg={{coeff[0],light_dp3(v,r),0.f,coeff[3]}};
        int wr;
        d0[3]=(plan->full_specular?1.f:input[3][3])*run_ilu(ILU_LIT,&arg,&wr).v[2];
    }
    for(unsigned j=0;j<4;j++)d0[j]=d0[j]>0.f?(d0[j]<1.f?d0[j]:1.f):0.f;
}

void xr_vsh_light(const XrMatrixPlan *plan,const float input[][4],float d0[4],float t1[3]){
    light_eval(plan,input,d0,t1,true);
}

/* Separate section. The production link discards this scalar test oracle. */
void xr_vsh_light_reference(const XrMatrixPlan *plan,const float input[][4],
                            float d0[4],float t1[3]){
    light_eval(plan,input,d0,t1,false);
}

/* The recognized oFog MIN precedes viewport scale, offset and RCC.
 * Keep the full factor through interpolation. The final combiner clamps it. */
float xr_vsh_fog(const XrMatrixPlan *plan,const float p[4],uint32_t mode,float p0,float p1){
    float distance=0.f;
    if(plan->fog){
        float z=light_dp4(plan->rows[2],p);
        distance=z<plan->fog_max?z:plan->fog_max;
    }
    return nv2a_fog_factor(1,mode,p0,p1,distance);
}
