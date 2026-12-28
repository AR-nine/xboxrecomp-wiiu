/* Generic fixed-function NV097 packet executor for the upstream backend ABI.
 * Registers/packet layout checked against upstream nv2a_pb_exec.c. This is
 * deliberately a subset, NOT a replacement for its complete semantics. */
#include "xr_pb_exec.h"
#include "xr_telemetry.h"
#include "nv2a_pb_state.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
static struct nv2a_pb_gpu g;
static struct nv2a_pb_vsh v;
static const struct nv2a_pb_backend *backend;
static XrMemory *mem;static NV2AState *device;
static bool fault,texture_enabled,texture_offset_set,flip_armed;
static unsigned matrix_mask;
static float matrix[4][4];
const struct nv2a_pb_gpu *nv2a_pb_gpu_state(void){return &g;}
const struct nv2a_pb_vsh *nv2a_pb_vsh_state(void){return &v;}
const struct nv2a_pb_backend *nv2a_pb_get_backend(void){return backend;}
void nv2a_pb_set_backend(const struct nv2a_pb_backend *b){backend=b;}
static unsigned attr_bytes(VertexAttr a){if(!a.size)return 0;if(a.size>4)return 0;switch(a.type){case 0:return 4;case 2:return 4*a.size;case 4:return a.size;case 1:case 5:return 2*a.size;default:return 0;}}
static float as_float(uint32_t u){float f;memcpy(&f,&u,4);return f;}
static uint32_t as_word(float f){uint32_t u;memcpy(&u,&f,4);return u;}
static bool addr(uint32_t a){return a<XR_RAM_BYTES||(a>=0x80000000u&&a<0x84000000u);}
static bool read_words(uint32_t a,unsigned n,uint32_t *out){uint8_t b[16]={0};if(n>16||!addr(a)||!xr_ram_span(mem,a,n)||!xr_memory_read(mem,a,b,n))return false;
    for(unsigned i=0;i<(n+3)/4;i++)out[i]=(uint32_t)b[4*i]|(uint32_t)b[4*i+1]<<8|(uint32_t)b[4*i+2]<<16|(uint32_t)b[4*i+3]<<24;
    return true;}
static bool identity(void){for(unsigned i=0;i<4;i++)for(unsigned j=0;j<4;j++)if(matrix[i][j]!=(i==j?1.f:0.f))return false;return true;}
static bool transform(uint32_t *p,unsigned size){float q[4]={as_float(p[0]),as_float(p[1]),as_float(p[2]),size==4?as_float(p[3]):1.f},o[4]={0};
    for(unsigned i=0;i<4;i++)for(unsigned j=0;j<4;j++)o[i]+=matrix[i][j]*q[j];
    if(!isfinite(o[3])||o[3]<=0.00001f)return false;
    for(unsigned i=0;i<3;i++){float t=o[i]/o[3];if(!isfinite(t))return false;p[i]=as_word(t);}if(size==4)p[3]=as_word(1.f/o[3]);return true;}
static bool texture_span(void){uint32_t w=g.tex.width,h=g.tex.height;if(!w||!h||w>4096||h>4096)return false;
    uint64_t row,rows=h;if(g.tex.color==6||g.tex.color==0x12){row=(uint64_t)w*4;if(g.tex.color==0x12){if(g.tex.pitch<row)return false;row=g.tex.pitch;}}
    else if(g.tex.color==12||g.tex.color==14||g.tex.color==15){row=((w+3)/4)*(g.tex.color==12?8u:16u);rows=(h+3)/4;}else return false;
    uint64_t bytes=row*rows;return bytes<=XR_RAM_BYTES&&xr_ram_span(mem,g.tex.offset,(size_t)bytes)!=NULL;
}
static bool emit(void){
    if(!backend||!backend->on_draw||!g.clip_w||!g.clip_h||v.mode||v.stencil_enable||v.cull_enable||v.fog_enable)return false;
    if(g.attr[0].type!=2||g.attr[0].size<3||g.attr[0].size>4)return false;
    if(matrix_mask&&matrix_mask!=0xffffu)return false;
    bool xf=!identity(),inl=g.inline_count!=0;VertexAttr attrs[16];memcpy(attrs,g.attr,sizeof attrs);unsigned stride=0;
    if(inl||xf){for(unsigned i=0;i<16;i++)if(attrs[i].size){unsigned n=attr_bytes(attrs[i]);if(!n)return false;attrs[i].offset=stride;stride+=(n+3)&~3u;}
        if(!stride)return false;
        for(unsigned i=0;i<16;i++)if(attrs[i].size)attrs[i].stride=stride;
    }
    if(inl){if(g.idx_count||(g.inline_count*4)%stride)return false;g.idx_count=g.inline_count*4/stride;if(g.idx_count>65536)return false;
        for(unsigned i=0;i<g.idx_count;i++)g.idx[i]=(uint16_t)i;
    }else if(xf){if(g.idx_count>65536||g.idx_count>NV_MAX_INLINE/(stride/4))return false;
        for(unsigned i=0;i<g.idx_count;i++)for(unsigned j=0;j<16;j++)if(attrs[j].size){uint64_t p=(uint64_t)g.attr[j].offset+(uint64_t)g.idx[i]*g.attr[j].stride;
            if(p>UINT32_MAX||!read_words((uint32_t)p,attr_bytes(attrs[j]),g.inline_buf+i*(stride/4)+attrs[j].offset/4))return false;}
        for(unsigned i=0;i<g.idx_count;i++)g.idx[i]=(uint16_t)i;
        g.inline_count=g.idx_count*(stride/4);inl=true;
    }
    if(g.idx_count<3||(g.prim==NV_PRIM_TRIANGLES&&g.idx_count%3))return false;
    if(xf){if(attrs[0].size!=4)return false;for(unsigned i=0;i<g.idx_count;i++)if(!transform(g.inline_buf+i*(stride/4)+attrs[0].offset/4,4))return false;}
    if(!inl){for(unsigned j=0;j<16;j++)if(attrs[j].size){unsigned bytes=attr_bytes(attrs[j]);if(!bytes)return false;
        for(unsigned i=0;i<g.idx_count;i++){uint64_t p=(uint64_t)attrs[j].offset+(uint64_t)g.idx[i]*attrs[j].stride;if(p>UINT32_MAX||!addr((uint32_t)p)||!xr_ram_span(mem,(uint32_t)p,bytes))return false;}}}
    g.tex.valid=texture_enabled&&texture_offset_set&&g.tex.width&&g.tex.height;
    if(texture_enabled&&(!g.tex.valid||!texture_span()))return false;
    struct nv2a_pb_draw d={.prim=g.prim,.attr=attrs,.idx=g.idx,.idx_count=g.idx_count,.inline_data=inl,.inline_buf=g.inline_buf,.inline_bytes=g.inline_count*4};
    backend->on_draw(&d);g.draws++;return true;
}
static bool add_index(uint32_t i){if(!g.prim||g.inline_count||i>65535||g.idx_count>=NV_MAX_INDICES)return false;g.idx[g.idx_count++]=(uint16_t)i;return true;}
static bool method_impl(uint32_t sub,uint32_t m,uint32_t p,bool *unknown){if(fault||sub!=0)return false;
    if(m>=0x1720&&m<0x1760){if(g.prim||!addr(p))return false;g.attr[(m-0x1720)/4].offset=p;return true;}
    if(m>=0x1760&&m<0x17a0){if(g.prim)return false;VertexAttr *a=&g.attr[(m-0x1760)/4];a->type=p&15;a->size=(p>>4)&15;a->stride=(p>>8)&255;return !a->size||attr_bytes(*a);}
    if(m>=0x680&&m<0x6c0){if(g.prim)return false;unsigned i=(m-0x680)/4;float f=as_float(p);if(!isfinite(f))return false;matrix[i/4][i%4]=f;matrix_mask|=1u<<i;return true;}
    if(g.prim&&m!=0x17fc&&m!=0x1810&&m!=0x1818&&m!=0x1800&&m!=0x1808)return false;
    switch(m){
    case 0x200:g.clip_x=p&65535;g.clip_w=p>>16;return g.clip_x==0&&g.clip_w!=0;
    case 0x204:g.clip_y=p&65535;g.clip_h=p>>16;return g.clip_y==0&&g.clip_h!=0;
    case 0x208:g.format=p;return true;case 0x20c:g.pitch=p&65535;return true;
    case 0x210:if(!addr(p))return false;g.color_offset=p;return true;
    case 0x214:v.zeta_offset=p;return addr(p);
    case 0x300:v.atest_enable=p!=0;return p<=1;case 0x304:g.blend_enable=p;return p<=1;
    case 0x30c:v.depth_enable=p!=0;return p<=1;case 0x35c:v.depth_mask=p!=0;return p<=1;
    case 0x354:v.depth_func=p;return p>=0x200&&p<=0x207;case 0x33c:v.atest_func=p;return p>=0x200&&p<=0x207;
    case 0x340:v.atest_ref=p&255;return p<=255;case 0x344:g.blend_sfactor=p;return p==0x302;
    case 0x348:g.blend_dfactor=p;return p==0x303;case 0x350:g.blend_equation=p;return p==0x8006;
    case 0x358:return p==0x01010101;case 0x308:case 0x32c:case 0x2a4:return p==0;
    case 0x1e94:v.mode=p&3;return p==0; /* fixed only */
    case 0x1b00:if(!addr(p))return false;g.tex.offset=p;texture_offset_set=true;return true;
    case 0x1b04:if((p&4)||((p>>16)&15)>1||((p>>4)&15)>2)return false;g.tex.color=(p>>8)&255;g.tex.width=g.tex.height=0;
        if(g.tex.color==6||g.tex.color==12||g.tex.color==14||g.tex.color==15){g.tex.width=1u<<((p>>20)&15);g.tex.height=1u<<((p>>24)&15);}else if(g.tex.color!=0x12)return false;return true;
    case 0x1b08:g.tex.addr_u=p&15;g.tex.addr_v=(p>>8)&15;return g.tex.addr_u==1&&g.tex.addr_v==1;
    case 0x1b0c:texture_enabled=(p&(1u<<30))!=0;return true;
    case 0x1b10:g.tex.pitch=p>>16;return true;
    case 0x1b14:g.tex.filter=p;return true;
    case 0x1b1c:g.tex.width=p>>16;g.tex.height=p&65535;return g.tex.width&&g.tex.height;
    case 0x1d8c:v.zclear=p;return true;case 0x1d90:g.clear_color=p;return true;
    case 0x1d98:g.clear_rect_h=p;g.clear_rect_set=1;return true;case 0x1d9c:g.clear_rect_v=p;g.clear_rect_set=1;return true;
    case 0x1d94:if(!backend||(p&~0xf1u)||((p&0xf0)&&((p&0xf0)!=0xf0)))return false;
        if(backend->on_zclear)backend->on_zclear(p);
        if(backend->on_clear)backend->on_clear(p);
        return true;
    case 0x17fc:if(p){if(g.prim||(p!=NV_PRIM_TRIANGLES&&p!=NV_PRIM_TRIANGLE_STRIP))return false;g.prim=p;g.idx_count=g.inline_count=0;return true;}
        if(!g.prim||!emit())return false;
        g.prim=g.idx_count=g.inline_count=0;return true;
    case 0x1810:{uint32_t count=(p>>24)+1,start=p&0xffffff;if(start>65535||count>65536-start||count>NV_MAX_INDICES-g.idx_count)return false;for(unsigned i=0;i<count;i++)if(!add_index(start+i))return false;return true;}
    case 0x1800:return add_index(p&65535)&&add_index(p>>16);case 0x1808:return add_index(p);
    case 0x1818:if(!g.prim||g.idx_count||g.inline_count==NV_MAX_INLINE)return false;g.inline_buf[g.inline_count++]=p;return true;
    case 0x12c:if(flip_armed)return false;flip_armed=true;return true;
    case 0x130:if(!flip_armed||!backend||!backend->on_flip)return false;flip_armed=false;backend->on_flip(g.color_offset,g.pitch);return true;
    default:*unknown=true;return false;
    }
}
static bool method(void *ctx,uint32_t sub,uint32_t m,uint32_t p){(void)ctx;bool unknown=false;bool ok=method_impl(sub,m,p,&unknown);xr_telemetry_nv_method(sub,m,p,ok,unknown);return ok;}
static XrPbResult execute(uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words,bool relative){if(words)*words=0;if(!device||fault)return XR_PB_SINK_REJECTED;uint32_t n=0;XrPbResult r=relative?xr_nv2a_walk_dma(device,mem,lo,hi,get,put,budget,&n):xr_nv2a_walk(device,mem,lo,hi,get,put,budget,&n);if(words)*words=n;if(r)fault=true;return r;}
static XrPbResult dma_execute(void *ctx,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t *words,bool relative){(void)ctx;return execute(lo,hi,get,put,65536,words,relative);}
bool xr_pb_init(XrMemory *m,NV2AState *gpu){if(mem||!m||!m->ram||!gpu)return false;mem=m;device=gpu;memset(&g,0,sizeof g);memset(&v,0,sizeof v);memset(matrix,0,sizeof matrix);for(unsigned i=0;i<4;i++)matrix[i][i]=1;matrix_mask=0;fault=texture_enabled=texture_offset_set=flip_armed=false;xr_nv2a_set_method_sink(gpu,method,NULL);xr_nv2a_set_dma_sink(gpu,dma_execute,NULL);return true;}
void xr_pb_shutdown(void){if(device){xr_nv2a_set_dma_sink(device,NULL,NULL);xr_nv2a_set_method_sink(device,NULL,NULL);}device=NULL;mem=NULL;backend=NULL;}
bool xr_pb_faulted(void){return fault;}
XrPbResult xr_pb_execute(uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words){uint32_t n=0;XrPbResult r=execute(lo,hi,get,put,budget,&n,false);if(words)*words=n;xr_telemetry_nv_walk(r,n);return r;}
