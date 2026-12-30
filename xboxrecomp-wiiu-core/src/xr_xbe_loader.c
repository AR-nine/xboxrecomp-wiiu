#include "xr_boot.h"
#include "xr_xbe_loader.h"
#include "xr_kernel_data.h"
#include "xr_recomp_diagnostics.h"
#include <stdlib.h>
#include <string.h>

#define BASE 0x10000u
#define HEADER_MIN 0x178u
#define SH_SIZE 56u
#define XBE_KERNEL_THUNK_OFFSET 0x158u
#define XBE_NONKERNEL_IMPORT_OFFSET 0x15cu
#define MAX_SECTIONS 1024u
typedef struct {uint32_t flags,va,size,raw,raw_size,refs;bool pinned;} Section;
/* Single published image, consistent with the loader/ABI ownership contract.
 * Keep the validated initial bytes, not a borrowed FILE or guest header data. */
static struct {XrMemory *owner;uint8_t *bytes;Section *sections;uint32_t table,count;OSMutex lock;} backing;
static uint32_t le(const uint8_t *b){return (uint32_t)b[0]|(uint32_t)b[1]<<8|(uint32_t)b[2]<<16|(uint32_t)b[3]<<24;}
static bool inside(uint32_t a,uint32_t n,uint32_t base,uint32_t size){return a>=base&&a-base<=size&&n<=size-(a-base);}
static bool read_at(FILE *f,uint32_t offset,void *dst,uint32_t n){return xr_file_seek(f,offset,SEEK_SET)&&fread(dst,1,n,f)==n;}
static bool mapped(const Section *s,unsigned count,uint32_t h,uint32_t a,uint32_t n,bool executable){
    if(!executable&&inside(a,n,BASE,h))return true;
    for(unsigned i=0;i<count;i++)if((!executable||(s[i].flags&4))&&inside(a,n,s[i].va,executable?s[i].raw_size:s[i].size))return true;
    return false;
}
static uint32_t initialized_remaining(const Section *s,unsigned count,uint32_t h,uint32_t a){
    if(inside(a,1,BASE,h))return h-(a-BASE);
    for(unsigned i=0;i<count;i++)if(inside(a,1,s[i].va,s[i].raw_size))return s[i].raw_size-(a-s[i].va);
    return 0;
}
static XrXbeStatus result(XrXbeDiagnostic *d,XrXbeStatus st,uint32_t detail){if(d){d->status=st;d->detail=detail;}return st;}
bool xr_xbe_missing_import(const XrXbeDiagnostic *d,unsigned ordinal){
    return d&&ordinal<=XR_XBE_MAX_IMPORT_ORDINAL&&(d->missing_bits[ordinal/32]&(UINT32_C(1)<<(ordinal%32)));
}
static void missing_import(XrXbeDiagnostic *d,unsigned ordinal){
    if(d&&!xr_xbe_missing_import(d,ordinal)){d->missing_bits[ordinal/32]|=UINT32_C(1)<<(ordinal%32);d->missing_count++;}
}
const char *xr_xbe_status_name(XrXbeStatus st){
    static const char *const names[]={"ok","argument","io","header","section","entry","thunk","import","tls","memory"};
    return (unsigned)st<sizeof names/sizeof names[0]?names[st]:"unknown";
}
XrXbeStatus xr_xbe_load(FILE *f,XrMemory *mem,XrXbeImage *out,XrXbeDiagnostic *d){
    if(d)memset(d,0,sizeof *d);
    if(!f||!mem||!mem->ram||!out||out->memory||out->pages||out->initial_thread.fs||!xr_recomp_image_available())return result(d,XR_XBE_ARGUMENT,0);
    uint8_t header[HEADER_MIN];if(fseek(f,0,SEEK_END))return result(d,XR_XBE_IO,0);
    long end=ftell(f);if(end<(long)sizeof header||!read_at(f,0,header,sizeof header))return result(d,XR_XBE_IO,0);
    uint32_t total=(uint32_t)end,h=le(header+0x108),size=le(header+0x10c),count=le(header+0x11c),table=le(header+0x120);
    if(memcmp(header,"XBEH",4)||le(header+0x104)!=BASE||h<HEADER_MIN||h>total||size<h||size>XR_KERNEL_DATA_BASE-BASE||
       le(header+0x110)<HEADER_MIN||le(header+0x110)>h||!count||count>MAX_SECTIONS||
       !inside(table,count*SH_SIZE,BASE,h)||le(header+XBE_NONKERNEL_IMPORT_OFFSET))return result(d,XR_XBE_HEADER,0);
    uint32_t arena=(BASE+size+4095)&~4095u;
    uint32_t stack=le(header+0x130);if(stack<65536)stack=65536;
    if(stack>8u*1024u*1024u||arena>=XR_KERNEL_DATA_BASE||XR_KERNEL_DATA_BASE-arena<((stack+4095)&~4095u)+3*4096u)return result(d,XR_XBE_NOMEM,arena);
    uint8_t *stage=xr_boot_calloc("xbe_image",1,size);Section *sections=xr_boot_calloc("xbe_sections",count,sizeof *sections);
    XrXbeStatus st=XR_XBE_OK;uint32_t detail=0;XrXbeImage x={0};bool copied=false;
    if(!stage||!sections){st=XR_XBE_NOMEM;goto done;}
    if(!read_at(f,0,stage,h)){st=XR_XBE_IO;goto done;}
    for(unsigned i=0;i<count;i++){
        const uint8_t *p=stage+table-BASE+i*SH_SIZE;
        Section *s=&sections[i];*s=(Section){.flags=le(p),.va=le(p+4),.size=le(p+8),.raw=le(p+12),.raw_size=le(p+16)};
        if(!s->size||!inside(s->va,s->size,BASE+h,size-h)||s->raw_size>s->size||
           !inside(s->raw,s->raw_size,0,total)||(s->raw_size&&s->raw<h)){st=XR_XBE_SECTION;detail=i;goto done;}
        for(unsigned j=0;j<i;j++)if(s->va<sections[j].va+sections[j].size&&sections[j].va<s->va+s->size){st=XR_XBE_SECTION;detail=i;goto done;}
        if(s->raw_size&&!read_at(f,s->raw,stage+s->va-BASE,s->raw_size)){st=XR_XBE_IO;detail=i;goto done;}
    }
    uint32_t ep[2]={le(header+0x128)^0xa8fc57abu,le(header+0x128)^0x94859d4bu};
    bool a=mapped(sections,count,h,ep[0],1,true),b=mapped(sections,count,h,ep[1],1,true);
    if(a==b){st=XR_XBE_ENTRY;detail=le(header+0x128);goto done;}
    x.debug=b;x.entry=ep[b];x.thunks=le(header+XBE_KERNEL_THUNK_OFFSET)^(b?0xefb1f152u:0x5b6d40b6u);
    if(x.thunks){
        uint32_t avail=initialized_remaining(sections,count,h,x.thunks)/4;
        if((x.thunks&3)||!avail){st=XR_XBE_THUNK;detail=x.thunks;goto done;}
        bool terminated=false,unsupported=false;uint32_t first_missing=0;for(unsigned i=0;i<avail&&i<=4096;i++){
            uint32_t v=le(stage+x.thunks-BASE+4*i);
            if(!v){x.thunk_count=i;terminated=true;if(d)d->import_count=i;break;}
            if(i==4096||(v&0xfffff000u)!=0x80000000u){st=XR_XBE_THUNK;detail=v;goto done;}
            if(!xr_import_supported(v&4095)&&!xr_kernel_data_address(mem,v&4095)){if(!unsupported)first_missing=v&4095;unsupported=true;missing_import(d,v&4095);}
        }
        if(!terminated){st=XR_XBE_THUNK;detail=x.thunks;goto done;}
        if(unsupported){st=XR_XBE_IMPORT;detail=first_missing;goto done;}
    }
    x.tls=le(header+0x12c);
    if(x.tls){
        if(!mapped(sections,count,h,x.tls,24,false)){st=XR_XBE_TLS;detail=x.tls;goto done;}
        uint8_t *t=stage+x.tls-BASE;uint32_t start=le(t),stop=le(t+4),index=le(t+8),callback=le(t+12),zeros=le(t+16);
        if(stop<start||(stop!=start&&!mapped(sections,count,h,start,stop-start,false))||
           stop-start>65536||zeros>65536-(stop-start)||!mapped(sections,count,h,index,4,false)||
           (x.thunks&&index<x.thunks+4*(x.thunk_count+1)&&x.thunks<index+4)||
           (callback&&(!mapped(sections,count,h,callback,4,false)||le(stage+callback-BASE)))){st=XR_XBE_TLS;detail=x.tls;goto done;}
    }
    x.memory=mem;x.base=BASE;x.size=size;
    x.pages=xr_pages_create(mem,arena,XR_KERNEL_DATA_BASE-arena);if(!x.pages){st=XR_XBE_NOMEM;goto done;}
    if(!xr_memory_ram_write(mem,BASE,stage,size)){st=XR_XBE_NOMEM;goto done;}copied=true;
    if(x.thunk_count&&!xr_thunks_bind(mem,x.thunks,x.thunk_count)){st=XR_XBE_THUNK;detail=x.thunks;goto done;}
    if(x.tls?!xr_thread_guest_init_tls_directory(&x.initial_thread,mem,x.pages,stack,x.tls):
             !xr_thread_guest_init(&x.initial_thread,mem,x.pages,stack,0,0,0)){st=XR_XBE_TLS;detail=x.tls;goto done;}
    uint32_t lo=UINT32_MAX,hi=0;
    for(unsigned i=0;i<count;i++)if(sections[i].flags&4){
        if(sections[i].va<lo)lo=sections[i].va;
        uint32_t stop=sections[i].va+sections[i].size;if(stop>hi)hi=stop;
    }
    if(!xr_recomp_publish_image(mem,lo,hi)){st=XR_XBE_ARGUMENT;goto done;}
    /* Eager code and all sections used by thunk/TLS bootstrap stay resident.
     * Other data sections are initially mapped but can transition to zero
     * references; reload restores their validated original raw bytes and BSS. */
    for(unsigned i=0;i<count;i++){
        Section *s=&sections[i];uint32_t end=s->va+s->size;
        s->pinned=(s->flags&4)!=0||(x.thunks&&x.thunks<end&&x.thunks+4*(x.thunk_count+1)>s->va);
        if(x.tls){
            const uint8_t *t=stage+x.tls-BASE;uint32_t start=le(t),stop=le(t+4),index=le(t+8),callback=le(t+12);
            if((x.tls<end&&x.tls+24>s->va)||(start<end&&stop>s->va)||
               (index<end&&index+4>s->va)||(callback&&callback<end&&callback+4>s->va))s->pinned=true;
        }
        s->refs=1;xr_guest_store(mem,table+i*SH_SIZE+24,4,1);
    }
    OSInitMutex(&backing.lock);backing.owner=mem;backing.bytes=stage;backing.sections=sections;backing.table=table;backing.count=count;
    stage=NULL;sections=NULL;
    xr_kernel_data_update_clock(mem);
    *out=x;
done:
    if(st!=XR_XBE_OK){xr_thread_guest_destroy(&x.initial_thread);xr_pages_destroy(x.pages);if(copied)memset(xr_ram_span(mem,BASE,size),0,size);}
    free(stage);free(sections);return result(d,st,detail);
}
XrNtStatus xr_xbe_section_reference(XrMemory *m,uint32_t header,bool load){
    if(!m||backing.owner!=m||header<backing.table||(header-backing.table)%SH_SIZE||
        (header-backing.table)/SH_SIZE>=backing.count)return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&backing.lock);
    Section *s=&backing.sections[(header-backing.table)/SH_SIZE];XrNtStatus status=XR_NT_OK;
    if(load){
        if(s->refs==UINT32_MAX)status=XR_NT_INVALID_PARAMETER;
        else if(!s->refs&&!s->pinned){
            if(!xr_memory_ram_write(m,s->va,backing.bytes+s->va-BASE,s->size))status=XR_NT_IO_ERROR;
        }
        if(!status)s->refs++;
    }else if(!s->refs)status=XR_NT_INVALID_PARAMETER;
    else{
        --s->refs;
        if(!s->refs&&!s->pinned)memset(xr_ram_span(m,s->va,s->size),0,s->size);
    }
    if(!status)xr_guest_store(m,header+24,4,s->refs);
    OSUnlockMutex(&backing.lock);return status;
}
void xr_xbe_unload(XrXbeImage *x){
    if(!x||!x->memory)return;
    xr_recomp_clear_image(x->memory);
    if(backing.owner==x->memory){free(backing.bytes);free(backing.sections);memset(&backing,0,sizeof backing);}
    xr_thread_guest_destroy(&x->initial_thread);xr_pages_destroy(x->pages);
    void *p=xr_ram_span(x->memory,x->base,x->size);if(p)memset(p,0,x->size);
    memset(x,0,sizeof *x);
}
