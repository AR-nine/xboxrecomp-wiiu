/* Compile the upstream interpreter once in this translation unit to
 * share exact ALU, masked-write and exceptional floating-point rules. */
#include "nv2a_vsh_cpu.c"
#include "xr_vsh_cache.h"

typedef struct {uint8_t bank,reg,lane[4],neg,identity;} Operand;
typedef struct {
    Operand src[3];
    uint8_t mac,ilu,mr,ir,mm,im,output,om,unit,relative;
} Op;
struct XrVshProgram {
    unsigned length,start;
    uint32_t key[NV2A_VSH_SLOTS][4];
    Op ops[NV2A_VSH_SLOTS];
};
const XrVshProgram *xr_vsh_prepare(const uint32_t words[][4],unsigned start){
    static XrVshProgram table[32];
    static unsigned next;
    if(!words||start>=NV2A_VSH_SLOTS)return NULL;
    const uint32_t (*code)[4]=words+start;
    for(unsigned j=0;j<32;j++){
        XrVshProgram *p=&table[j];
        if(p->length&&p->start==start&&p->key[0][1]==code[0][1]&&
           !memcmp(p->key,code,p->length*sizeof *code))return p;
    }
    unsigned pc=start;
    for(;pc<NV2A_VSH_SLOTS;pc++){
        if(NV2A_VSH_MAC(words[pc])>MAC_ARL)return NULL;
        if(NV2A_VSH_FINAL(words[pc]))break;
    }
    if(pc==NV2A_VSH_SLOTS)return NULL;
    XrVshProgram *p=&table[next++%32];
    p->length=pc-start+1;p->start=start;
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
            for(unsigned j=0;j<4;j++)a->lane[j]=NV2A_VSH_SWZ(s.swz,j);
        }
    }
    return p;
}
static inline vec4 fetch(const Operand *a,float r[][4],float c[][4],const float v[][4],int rel){
    const float *p=k_zero;
    if(a->bank==NV2A_VSH_MUX_R&&a->reg<=12)p=r[a->reg];
    else if(a->bank==NV2A_VSH_MUX_V)p=v[a->reg];
    else if(a->bank==NV2A_VSH_MUX_C){
        unsigned i=a->reg+(unsigned)rel;
        if(i<NV2A_VSH_CONSTANTS)p=c[i];
    }
    vec4 val;
    if(a->identity)memcpy(val.v,p,16);
    else for(unsigned k=0;k<4;k++)val.v[k]=p[a->lane[k]];
    if(a->neg)for(unsigned k=0;k<4;k++)val.v[k]=-val.v[k];
    return val;
}
/* Constant writes are disabled for Kelvin drawing. Read all operands
 * before either unit commits. R12 aliases oPos. */
void xr_vsh_eval(const XrVshProgram *p,float c[][4],const float v[][4],Nv2aVshOut *out){
    float r[12+NV2A_VSH_O_COUNT][4]={{0}};
    for(unsigned j=12;j<12+NV2A_VSH_O_COUNT;j++)r[j][3]=1;
    int address=0;
    for(const Op *op=p->ops;op<p->ops+p->length;op++){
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
