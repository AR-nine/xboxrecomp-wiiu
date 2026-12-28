#include "xr_nv2a_port.h"
static bool valid(uint32_t a,uint32_t lo,uint32_t hi){return !(a&3)&&a>=lo&&a<hi;}
static XrPbResult fetch(XrMemory *m,uint32_t *get,uint32_t lo,uint32_t hi,uint32_t budget,uint32_t *n,uint32_t *word){
    if(*n>=budget)return XR_PB_LIMIT;
    uint64_t v;if(!valid(*get,lo,hi)||!xr_guest_load(m,*get,4,&v))return XR_PB_BAD_ADDRESS;
    *word=(uint32_t)v;*get+=4;(*n)++;return XR_PB_DONE;
}
static XrPbResult walk(NV2AState *d,XrMemory *mem,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words,bool relative){
    uint32_t n=0,ret=0;bool called=false;XrPbResult r=XR_PB_DONE;
    if(!d||!mem||lo>=hi||hi>XR_RAM_BYTES||((lo|hi|get|put)&3)||get<lo||get>hi||put<lo||put>hi||!xr_memory_access(mem,lo,hi-lo,XR_ACCESS_READ)){r=XR_PB_BAD_ADDRESS;goto end;}
    while(get!=put||called){uint32_t w;r=fetch(mem,&get,lo,hi,budget,&n,&w);if(r)break;
        if((w&3)==1||(w&0xe0000003u)==0x20000000u){uint32_t dest=(w&3)==1?w&~3u:w&0x1ffffffcu;if(relative&&dest>=hi-lo){r=XR_PB_BAD_ADDRESS;break;}get=(relative?lo:0)+dest;}
        else if((w&3)==2){if(called){r=XR_PB_BAD_COMMAND;break;}called=true;ret=get;uint32_t dest=w&~3u;if(relative&&dest>=hi-lo){r=XR_PB_BAD_ADDRESS;break;}get=(relative?lo:0)+dest;}
        else if((w&0xffff0003u)==0x00020000u){if(!called){r=XR_PB_BAD_COMMAND;break;}get=ret;called=false;}
        else{uint32_t mode=w&0xe0030003u;if(mode!=0&&mode!=0x40000000u){r=XR_PB_BAD_COMMAND;break;}
            uint32_t count=(w>>18)&0x7ff,sub=(w>>13)&7,method=w&0x1ffc;
            if(count&&(mode==0&&method+4*(count-1)>=0x2000)){r=XR_PB_BAD_COMMAND;break;}
            if(count>(hi-get)/4||(!called&&get<=put&&count>(put-get)/4)){r=XR_PB_BAD_ADDRESS;break;}
            for(uint32_t i=0;i<count;i++){uint32_t v;r=fetch(mem,&get,lo,hi,budget,&n,&v);if(r)goto end;
                if(!xr_nv2a_method(d,sub,method,v)){r=XR_PB_SINK_REJECTED;goto end;}if(!mode)method+=4;
            }
        }
        if(get!=put&&!valid(get,lo,hi)){r=XR_PB_BAD_ADDRESS;break;}
    }
end:if(words)*words=n;return r;
}

XrPbResult xr_nv2a_walk(NV2AState *d,XrMemory *m,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words){return walk(d,m,lo,hi,get,put,budget,words,false);}
XrPbResult xr_nv2a_walk_dma(NV2AState *d,XrMemory *m,uint32_t lo,uint32_t hi,uint32_t get,uint32_t put,uint32_t budget,uint32_t *words){return walk(d,m,lo,hi,get,put,budget,words,true);}
