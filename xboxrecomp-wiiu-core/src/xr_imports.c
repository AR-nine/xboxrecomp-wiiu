#include "xr_imports.h"
#include <string.h>
#include <coreinit/time.h>
typedef struct {unsigned ordinal,argc;const char *name;} Entry;
static const Entry entries[]={
#define XR_IMPORT(o,n,name) {o,n,#name},
#include "xr_import_ordinals.inc"
#undef XR_IMPORT
};
bool xr_import_supported(unsigned ordinal){for(unsigned i=0;i<sizeof entries/sizeof *entries;i++)if(entries[i].ordinal==ordinal)return true;return false;}
unsigned xr_import_ordinal(const char *name){if(!name)return 0;for(unsigned i=0;i<sizeof entries/sizeof *entries;i++)if(!strcmp(entries[i].name,name))return entries[i].ordinal;return 0;}
static bool ptr(XrMemory *m,uint32_t a,unsigned n){return a&&xr_ram_span(m,a,n);}
static bool get32(XrMemory *m,uint32_t a,uint32_t *v){uint64_t x;if(!ptr(m,a,4)||!xr_guest_load(m,a,4,&x))return false;*v=(uint32_t)x;return true;}
static void put32(XrMemory *m,uint32_t a,uint32_t v){xr_guest_store(m,a,4,v);}
static XrNtStatus many(XrImports *r,uint32_t count,uint32_t va,uint32_t type,uint32_t alert,uint32_t timeout,bool keyed){
    if(alert||type>1)return XR_NT_NOT_SUPPORTED;
    if(!count||count>XR_NT_MAX_WAIT||!ptr(r->memory,va,count*4))return XR_NT_INVALID_PARAMETER;
    uint32_t ids[XR_NT_MAX_WAIT];for(unsigned i=0;i<count;i++)if(!get32(r->memory,va+4*i,&ids[i]))return XR_NT_INVALID_PARAMETER;
    int64_t t;uint64_t raw;if(timeout){if(!ptr(r->memory,timeout,8)||!xr_guest_load(r->memory,timeout,8,&raw))return XR_NT_INVALID_PARAMETER;memcpy(&t,&raw,8);}
    return xr_nt_wait_many(r->nt,ids,count,keyed,type==0,timeout?&t:NULL);
}
static uint32_t invoke(XrImports *r,unsigned ord,const uint32_t *a){
    XrMemory *m=r->memory;XrNt *nt=r->nt;XrHandle h;uint32_t v,p,actual;bool prev;XrNtStatus st;
    switch(ord){
    case 108: if(a[1]>1||!ptr(m,a[0],16))return XR_NT_INVALID_PARAMETER;return xr_ke_initialize_event(nt,a[0],a[1]==0,a[2]!=0);
    case 112:if(!ptr(m,a[0],20))return XR_NT_INVALID_PARAMETER;return xr_ke_initialize_semaphore(nt,a[0],a[1],a[2]);
    case 128:{if(!ptr(m,a[0],8))return XR_NT_INVALID_PARAMETER;uint64_t ticks=(uint64_t)OSGetTime(),hz=OSTimerClockSpeed;
        uint64_t filetime=(UINT64_C(12591158400)+ticks/hz)*10000000u+(ticks%hz)*10000000u/hz;
        xr_guest_store(m,a[0],8,filetime);return XR_NT_OK;}
    case 132:if(a[3])return XR_NT_NOT_SUPPORTED;st=xr_ke_release_semaphore(nt,a[0],a[2],&v);return st?st:v;
    case 138:st=xr_ke_reset_event(nt,a[0],&prev);return st?st:prev;
    case 145:if(a[2])return XR_NT_NOT_SUPPORTED;st=xr_ke_set_event(nt,a[0],&prev);return st?st:prev;
    case 158:return many(r,a[0],a[1],a[2],a[5],a[6],true);
    case 159:if(a[3])return XR_NT_NOT_SUPPORTED;return xr_nt_guest_wait(nt,m,a[0],true,a[4]);
    case 165:return xr_pages_alloc(r->pages,0,a[0],XR_PAGE_SIZE,true,&v,NULL)?v:0;
    case 171:return xr_pages_free(r->pages,a[0],true)?XR_NT_OK:XR_NT_INVALID_PARAMETER;
    case 184:
        if(a[1]||a[3]!=0x3000||a[4]!=4)return XR_NT_NOT_SUPPORTED;
        if(!get32(m,a[0],&p)||!get32(m,a[2],&v)||a[0]==a[2])return XR_NT_INVALID_PARAMETER;
        if(!xr_pages_alloc(r->pages,p,v,XR_PAGE_SIZE,false,&h,&actual))return XR_NT_NO_MEMORY;
        put32(m,a[0],h);put32(m,a[2],actual);return XR_NT_OK;
    case 199:
        if(a[2]!=0x8000)return XR_NT_NOT_SUPPORTED;
        if(!get32(m,a[0],&p)||!get32(m,a[1],&v)||v||a[0]==a[1]||!xr_pages_free(r->pages,p,false))return XR_NT_INVALID_PARAMETER;
        put32(m,a[0],0);put32(m,a[1],0);return XR_NT_OK;
    case 217:{uint32_t base,allocation,bytes;bool committed;if(!ptr(m,a[1],28))return XR_NT_INVALID_PARAMETER;
        if(!xr_pages_query(r->pages,a[0],&base,&allocation,&bytes,&committed))return XR_NT_NOT_SUPPORTED;
        uint32_t out[]={base,allocation,committed?4u:0u,bytes,committed?0x1000u:0x10000u,committed?4u:0u,committed?0x20000u:0u};
        for(unsigned i=0;i<7;i++)put32(m,a[1]+4*i,out[i]);
        return XR_NT_OK;}
    case 289:{if(!ptr(m,a[0],8))return XR_NT_INVALID_PARAMETER;unsigned len=0;
        if(a[1]){for(;len<0xffffu;len++){uint64_t c;if(a[1]>UINT32_MAX-len||!ptr(m,a[1]+len,1)||!xr_guest_load(m,a[1]+len,1,&c))return XR_NT_INVALID_PARAMETER;if(!c)break;}if(len==0xffffu)return XR_NT_INVALID_PARAMETER;}
        xr_guest_store(m,a[0],2,len);xr_guest_store(m,a[0]+2,2,a[1]?len+1:0);put32(m,a[0]+4,a[1]);return XR_NT_OK;}
    case 186:return xr_nt_reset_event(nt,a[0],NULL);
    case 187:return xr_nt_close(nt,a[0]);
    case 189: case 193:
        if(!ptr(m,a[0],4))return XR_NT_INVALID_PARAMETER;
        if(a[1])return XR_NT_NOT_SUPPORTED; /* no named objects */
        if(ord==189){if(a[2]>1)return XR_NT_INVALID_PARAMETER;st=xr_nt_create_event(nt,a[2]==0,a[3]!=0,&h);}
        else st=xr_nt_create_semaphore(nt,a[2],a[3],&h);
        if(!st)put32(m,a[0],h);
        return st;
    case 190:
        /* Read-only existing synchronous files; no exclusive sharing or APC. */
        if(a[4]||a[6]!=1||a[7]!=XR_FILE_OPEN||!(a[8]&0x20u)||(a[8]&~0x60u)||(a[1]&~0x80120081u)||!(a[1]&0x80000001u))return XR_NT_NOT_SUPPORTED;
        return xr_nt_guest_open(nt,m,a[0],a[2],a[3],XR_FILE_READ,XR_FILE_OPEN);
    case 219: case 236:
        if(a[1]||a[2]||a[3])return XR_NT_NOT_SUPPORTED;
        return xr_nt_guest_transfer(nt,m,a[0],a[4],a[5],a[6],a[7],ord==236);
    case 222: case 225:
        if((ord==222?a[2]:a[1])&&!ptr(m,ord==222?a[2]:a[1],4))return XR_NT_INVALID_PARAMETER;
        if(ord==222){st=xr_nt_release_semaphore(nt,a[0],a[1],&v);p=a[2];}
        else{st=xr_nt_set_event(nt,a[0],&prev);v=st?0:prev;p=a[1];}
        if(!st&&p)put32(m,p,v);
        return st;
    case 233:if(a[1])return XR_NT_NOT_SUPPORTED;return xr_nt_guest_wait(nt,m,a[0],false,a[2]);
    case 235:return many(r,a[0],a[1],a[2],a[4],a[5],false);
    default:return XR_NT_NOT_SUPPORTED;
    }
}
bool xr_import_dispatch(XrImports *r,unsigned ordinal,XrImportFrame *f){
    if(!r||!r->memory||!r->nt||!f)return false;
    const Entry *e=NULL;for(unsigned i=0;i<sizeof entries/sizeof *entries;i++)if(entries[i].ordinal==ordinal){e=&entries[i];break;}
    if(!e||(e->argc&&!ptr(r->memory,f->esp,e->argc*4))||f->esp>UINT32_MAX-e->argc*4)return false;
    if(ordinal==126||ordinal==127){uint64_t t=ordinal==126?(uint64_t)OSGetSystemTime():OSTimerClockSpeed;f->eax=(uint32_t)t;f->edx=(uint32_t)(t>>32);return true;}
    uint32_t a[9];for(unsigned i=0;i<e->argc;i++)if(!get32(r->memory,f->esp+i*4,&a[i]))return false;
    f->eax=invoke(r,ordinal,a);f->esp+=e->argc*4;return true;
}
