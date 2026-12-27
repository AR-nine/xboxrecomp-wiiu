#include "xr_guest_pages.h"
#include <stdlib.h>
#include <string.h>
#define CONT UINT16_MAX
#define PHYS UINT32_C(0x80000000)
struct XrGuestPages{XrMemory *memory;OSMutex lock;uint32_t start,count;uint16_t *run;uint8_t *kind;};
XrGuestPages *xr_pages_create(XrMemory *m,uint32_t start,uint32_t length){
    if(!start||!length||(start|length)&(XR_PAGE_SIZE-1)||start>=XR_RAM_BYTES||length>XR_RAM_BYTES-start||!xr_ram_span(m,start,length))return NULL;
    XrGuestPages *p=calloc(1,sizeof *p);if(!p)return NULL;p->memory=m;p->start=start;p->count=length/XR_PAGE_SIZE;
    p->run=calloc(p->count,sizeof *p->run);p->kind=calloc(p->count,1);if(!p->run||!p->kind){xr_pages_destroy(p);return NULL;}OSInitMutex(&p->lock);return p;
}
void xr_pages_destroy(XrGuestPages *p){if(p){free(p->run);free(p->kind);free(p);}}
bool xr_pages_alloc(XrGuestPages *p,uint32_t requested,uint32_t bytes,uint32_t align,bool contiguous,uint32_t *out,uint32_t *actual){
    if(!p||!out||!bytes||bytes>XR_RAM_BYTES||align<XR_PAGE_SIZE||(align&(align-1))||align>XR_RAM_BYTES)return false;
    uint32_t count=(bytes+XR_PAGE_SIZE-1)/XR_PAGE_SIZE;if(count>p->count)return false;
    if(requested&&(requested<p->start||requested>=XR_RAM_BYTES||requested&(align-1)))return false;
    OSLockMutex(&p->lock);bool ok=false;
    uint32_t first=requested?(requested-p->start)/XR_PAGE_SIZE:0;
    for(uint32_t i=first;i<=p->count-count;i++){
        uint32_t addr=p->start+i*XR_PAGE_SIZE;
        if(addr&(align-1)){if(requested)break;continue;}
        uint32_t j=0;while(j<count&&!p->run[i+j])j++;
        if(j!=count){if(requested)break;i+=j;continue;}
        void *span=xr_ram_span(p->memory,addr,count*XR_PAGE_SIZE);if(!span)break;
        memset(span,0,count*XR_PAGE_SIZE);p->run[i]=(uint16_t)count;p->kind[i]=contiguous?2:1;
        for(j=1;j<count;j++)p->run[i+j]=CONT;
        *out=addr|(contiguous?PHYS:0);if(actual)*actual=count*XR_PAGE_SIZE;ok=true;break;
    }OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_free(XrGuestPages *p,uint32_t address,bool contiguous){
    if(!p||(address&(XR_PAGE_SIZE-1))||((address&PHYS)!=0)!=contiguous)return false;
    uint32_t a=address&~PHYS;if(a<p->start||a>=p->start+p->count*XR_PAGE_SIZE)return false;
    uint32_t i=(a-p->start)/XR_PAGE_SIZE;OSLockMutex(&p->lock);uint16_t count=p->run[i];bool ok=count&&count!=CONT&&p->kind[i]==(contiguous?2:1);
    if(ok){memset(p->run+i,0,count*sizeof *p->run);p->kind[i]=0;}OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_query(XrGuestPages *p,uint32_t a,uint32_t *base,uint32_t *alloc,uint32_t *bytes,bool *committed){
    if(!p||!base||!alloc||!bytes||!committed||a<p->start||a>=p->start+p->count*XR_PAGE_SIZE)return false;
    uint32_t i=(a-p->start)/XR_PAGE_SIZE,j=i,end;OSLockMutex(&p->lock);
    if(!p->run[i]){while(j&&!p->run[j-1])j--;end=i+1;while(end<p->count&&!p->run[end])end++;*alloc=0;*committed=false;}
    else{while(j&&p->run[j]==CONT)j--;end=j+p->run[j];*alloc=p->start+j*XR_PAGE_SIZE;*committed=true;}
    *base=p->start+j*XR_PAGE_SIZE;*bytes=(end-j)*XR_PAGE_SIZE;OSUnlockMutex(&p->lock);return true;
}
