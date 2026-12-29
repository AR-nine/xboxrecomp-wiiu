/* Compile the upstream interpreter once in this translation unit to
 * share exact ALU, masked-write and exceptional floating-point rules. */
#include "nv2a_vsh_cpu.c"
#include "xr_vsh_cache.h"

typedef struct {uint8_t bank,reg,lane[4],neg,identity;} Operand;
typedef struct {
    Operand src[3];
    uint8_t mac,ilu,mr,ir,mm,im,output,om,unit,relative,dot,dst,scalar;
} Op;
struct XrVshProgram {
    unsigned length,start,inputs;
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
/* Strict dataflow recognizer. Four independent DP4 lanes, optional
 * MIN fog and pass-through varyings, then viewport MUL+RCC and MAD.
 * Reject aliases, extra writes and dependencies outside this subset. */
bool xr_vsh_lower(const XrVshProgram *p,const float c[][4],XrMatrixPlan *o){
    if(!p||p->length<6||(p->length>9&&p->length!=11))return false;
    unsigned lanes=0;
    memset(o,0,sizeof *o);
    for(unsigned i=0;i<p->length;i++){
        const Op *op=&p->ops[i];const Operand *a=op->src,*b=a+1,*d=a+2;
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
