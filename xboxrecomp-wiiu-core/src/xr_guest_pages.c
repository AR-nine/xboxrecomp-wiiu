#include "xr_boot.h"
#include "xr_guest_pages.h"
#include "xr_telemetry.h"
#include <stdlib.h>
#include <string.h>
#define CONT UINT16_MAX
#define PHYS UINT32_C(0x80000000)
#define WC UINT32_C(0xf0000000)
static uint32_t page_alias(uint32_t a){return (a>=PHYS&&a<PHYS+XR_RAM_BYTES)||(a>=WC&&a<WC+XR_RAM_BYTES)?a&(XR_RAM_BYTES-1):a;}
struct XrGuestPages{XrMemory *memory;OSMutex lock;uint32_t start,count,gpu_pages;unsigned vm_oom_trace;uint16_t *run,*pins;uint8_t *kind,*persistent,*committed,*allocation_protect;bool reboot;XrPersistRun *snapshot;uint32_t *requested;uint32_t spill[XR_RAM_BYTES/XR_PAGE_SIZE/32];};
enum { VIRTUAL=1,CONTIGUOUS=2,POOL=3,KSTACK=4,DEVICE=5,GPU=6,NTVIRTUAL=7,GUESTSTACK=8 };
XrGuestPages *xr_pages_create(XrMemory *m,uint32_t start,uint32_t length){
    if(!start||!length||(start|length)&(XR_PAGE_SIZE-1)||start>=XR_KERNEL_DATA_BASE||length>XR_KERNEL_DATA_BASE-start||!xr_ram_span(m,start,length))return NULL;
    XrGuestPages *p=xr_boot_calloc("pages",1,sizeof *p);if(!p)return NULL;p->memory=m;p->start=start;p->count=length/XR_PAGE_SIZE;
    p->run=xr_boot_calloc("page_run",p->count,sizeof *p->run);p->pins=xr_boot_calloc("page_pins",p->count,sizeof *p->pins);p->kind=xr_boot_calloc("page_kind",p->count,1);p->persistent=xr_boot_calloc("page_persistent",p->count,1);p->committed=xr_boot_calloc("page_committed",p->count,1);p->allocation_protect=xr_boot_calloc("page_protect",p->count,1);p->requested=xr_boot_calloc("page_requested",p->count,sizeof *p->requested);if(!p->run||!p->pins||!p->kind||!p->requested||!p->persistent||!p->committed||!p->allocation_protect){xr_pages_destroy(p);return NULL;}OSInitMutex(&p->lock);
    for(unsigned k=0;k<m->persist_count;k++){
        XrPersistRun r=m->persist_runs[k];
        if(r.address<start||!r.pages||r.pages>=CONT||(r.address-start)%XR_PAGE_SIZE||
           (uint64_t)r.address+(uint64_t)r.pages*XR_PAGE_SIZE>(uint64_t)start+length){xr_pages_destroy(p);return NULL;}
        unsigned i=(r.address-start)/XR_PAGE_SIZE;
        for(unsigned j=0;j<r.pages;j++)if(p->run[i+j]){xr_pages_destroy(p);return NULL;}
        p->run[i]=r.pages;p->kind[i]=CONTIGUOUS;p->requested[i]=r.requested;p->persistent[i]=1;
        for(unsigned j=1;j<r.pages;j++)p->run[i+j]=CONT;
    }
    free(m->persist_runs);m->persist_runs=NULL;m->persist_count=0;return p;
}
void xr_pages_destroy(XrGuestPages *p){if(p){
    if(p->reboot){
        unsigned n=0;for(unsigned i=0;i<p->count;i++)if(p->persistent[i])n++;
        XrPersistRun *runs=p->snapshot;
        {unsigned k=0;for(unsigned i=0;i<p->count;i++)if(p->persistent[i])runs[k++]=(XrPersistRun){p->start+i*XR_PAGE_SIZE,p->run[i],p->requested[i]};
            free(p->memory->persist_runs);p->memory->persist_runs=runs;p->memory->persist_count=n;p->snapshot=NULL;}
    }
    if(p->memory)xr_memory_reset_mmio(p->memory);
    if(p->memory&&p->memory->page_protect){for(unsigned i=0;i<p->count;i++)__atomic_store_n(p->memory->page_protect+p->start/4096+i,0,__ATOMIC_RELEASE);}
    free(p->run);free(p->pins);free(p->kind);free(p->persistent);free(p->committed);free(p->allocation_protect);free(p->snapshot);free(p->requested);free(p);}}
static bool alloc_kind(XrGuestPages *p,uint32_t requested,uint32_t bytes,uint32_t align,unsigned kind,uint32_t low,uint32_t high,uint32_t *out,uint32_t *actual){
    if(!p||!out||!bytes||bytes>XR_RAM_BYTES||align<XR_PAGE_SIZE||(align&(align-1))||align>XR_RAM_BYTES||low>high)return false;
    uint32_t count=(bytes+XR_PAGE_SIZE-1)/XR_PAGE_SIZE;if(count>p->count)return false;
    if(requested&&(requested<p->start||requested>=XR_RAM_BYTES||requested&(align-1)))return false;
    OSLockMutex(&p->lock);bool ok=false;
    uint32_t first=requested?(requested-p->start)/XR_PAGE_SIZE:0;
    for(uint32_t i=first;i<=p->count-count;i++){
        uint32_t addr=p->start+i*XR_PAGE_SIZE;
        if(addr<low||addr&(align-1)){if(requested)break;continue;}
        if((uint64_t)addr+count*XR_PAGE_SIZE-1>high)break;
        uint32_t j=0;while(j<count&&!p->run[i+j])j++;
        if(j!=count){if(requested)break;i+=j;continue;}
        void *span=xr_ram_span(p->memory,addr,count*XR_PAGE_SIZE);if(!span)break;
        memset(span,0,count*XR_PAGE_SIZE);p->run[i]=(uint16_t)count;p->kind[i]=(uint8_t)kind;p->requested[i]=bytes;
        for(j=1;j<count;j++)p->run[i+j]=CONT;
        if(kind==GUESTSTACK){
            /* Publish guard permissions while the allocation is still owned
             * by the allocator lock; never expose a reclaimable guard. */
            for(j=0;j<count;j++)__atomic_store_n(p->memory->page_protect+addr/XR_PAGE_SIZE+j,
                (uint8_t)((j==0||j==count-1)?1:4),__ATOMIC_RELEASE);
        }
        *out=addr|(kind==CONTIGUOUS?PHYS:0);if(actual)*actual=count*XR_PAGE_SIZE;ok=true;break;
    }OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_alloc(XrGuestPages *p,uint32_t requested,uint32_t bytes,uint32_t align,bool contiguous,uint32_t *out,uint32_t *actual){
    return alloc_kind(p,requested,bytes,align,contiguous?CONTIGUOUS:VIRTUAL,0,UINT32_MAX,out,actual);
}
bool xr_pages_alloc_contiguous_range(XrGuestPages *p,uint32_t bytes,uint32_t low,uint32_t high,uint32_t align,uint32_t *out){
    if(!align)align=XR_PAGE_SIZE;
    if(align<XR_PAGE_SIZE&&(align&(align-1))==0)align=XR_PAGE_SIZE;
    return alloc_kind(p,0,bytes,align,CONTIGUOUS,low,high,out,NULL);
}
bool xr_pages_alloc_low_spill(XrGuestPages *p,uint32_t bytes,uint32_t low,uint32_t alignment,uint32_t *out){
    if(!xr_pages_alloc_contiguous_range(p,bytes,low,XR_RAM_BYTES-1u,alignment,out))return false;
    unsigned i=(page_alias(*out)-p->start)/XR_PAGE_SIZE;
    OSLockMutex(&p->lock);
    p->spill[i/32]|=1u<<(i%32);
    OSUnlockMutex(&p->lock);
    return true;
}
static bool free_kind(XrGuestPages *p,uint32_t address,unsigned kind,uint32_t exact_top){
    if(!p||(address&(XR_PAGE_SIZE-1))||((address&PHYS)!=0)!=(kind==CONTIGUOUS))return false;
    uint32_t a=address&~PHYS;if(a<p->start||a>=p->start+p->count*XR_PAGE_SIZE)return false;
    uint32_t i=(a-p->start)/XR_PAGE_SIZE;OSLockMutex(&p->lock);uint16_t count=p->run[i];bool ok=count&&count!=CONT&&p->kind[i]==kind;
    if(ok&&(kind==KSTACK||kind==GUESTSTACK))ok=exact_top==a+count*XR_PAGE_SIZE;
    if(ok)for(uint32_t j=0;j<count;j++)if(p->pins[i+j]){ok=false;break;}
    if(ok){memset(p->committed+i,0,count);p->allocation_protect[i]=0;for(unsigned j=0;j<count;j++)__atomic_store_n(p->memory->page_protect+(a/4096)+j,0,__ATOMIC_RELEASE);memset(p->run+i,0,count*sizeof *p->run);p->kind[i]=0;p->spill[i/32]&=~(1u<<(i%32));p->persistent[i]=0;p->requested[i]=0;}OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_free(XrGuestPages *p,uint32_t address,bool contiguous){return free_kind(p,address,contiguous?CONTIGUOUS:VIRTUAL,0);}
bool xr_pages_alloc_pool(XrGuestPages *p,uint32_t bytes,uint32_t *out){return alloc_kind(p,0,bytes,XR_PAGE_SIZE,POOL,0,UINT32_MAX,out,NULL);}
bool xr_pages_free_pool(XrGuestPages *p,uint32_t a){return free_kind(p,a,POOL,0);}
uint32_t xr_pages_pool_size(XrGuestPages *p,uint32_t a){
    if(!p||a<p->start||a>=p->start+p->count*XR_PAGE_SIZE||(a&(XR_PAGE_SIZE-1)))return 0;
    uint32_t i=(a-p->start)/XR_PAGE_SIZE;OSLockMutex(&p->lock);
    uint32_t n=p->kind[i]==POOL?p->requested[i]:0;OSUnlockMutex(&p->lock);return n;
}
bool xr_pages_claim_gpu(XrGuestPages *p,uint32_t bytes,uint32_t *address){
    if(!p||!address||!bytes)return false;
    if(bytes==UINT32_MAX)bytes=128u*1024u;
    if(bytes>XR_RAM_BYTES)return false;
    uint32_t pages=(bytes+XR_PAGE_SIZE-1)/XR_PAGE_SIZE;
    OSLockMutex(&p->lock);bool ok=false;
    if(pages<=p->count){
        if(p->gpu_pages)ok=pages<=p->gpu_pages;
        else{
            uint32_t i=p->count-pages,j=0;
            while(j<pages&&!p->run[i+j])j++;
            if(j==pages){
                uint32_t base=p->start+i*XR_PAGE_SIZE;
                memset(xr_ram_span(p->memory,base,pages*XR_PAGE_SIZE),0,pages*XR_PAGE_SIZE);
                p->run[i]=(uint16_t)pages;p->kind[i]=GPU;p->requested[i]=bytes;
                for(j=1;j<pages;j++)p->run[i+j]=CONT;
                p->gpu_pages=pages;ok=true;
            }
        }
        if(ok)*address=(p->start+p->count*XR_PAGE_SIZE-bytes)|PHYS;
    }
    OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_map_io(XrGuestPages *p,uint32_t phys,uint32_t bytes,uint32_t protect,uint32_t *address){
    return p&&xr_memory_map_mmio(p->memory,phys,bytes,protect,address);
}
bool xr_pages_unmap_io(XrGuestPages *p,uint32_t address,uint32_t bytes){
    return p&&xr_memory_unmap_mmio(p->memory,address,bytes);
}
bool xr_pages_alloc_device(XrGuestPages *p,uint32_t n,uint32_t *a){return alloc_kind(p,0,n,XR_PAGE_SIZE,DEVICE,0,UINT32_MAX,a,NULL);}
bool xr_pages_free_device(XrGuestPages *p,uint32_t a){return free_kind(p,a,DEVICE,0);}
bool xr_pages_alloc_stack(XrGuestPages *p,uint32_t bytes,uint32_t *top){
    uint32_t base,actual;if(!top||!alloc_kind(p,0,bytes,XR_PAGE_SIZE,KSTACK,0,UINT32_MAX,&base,&actual))return false;
    *top=base+actual;return true;
}
bool xr_pages_free_stack(XrGuestPages *p,uint32_t top,uint32_t base){return free_kind(p,base,KSTACK,top);}
bool xr_pages_alloc_guest_stack(XrGuestPages *p,uint32_t bytes,uint32_t *base,uint32_t *actual){
    if(!p||!p->memory->page_protect||!base||!actual||!bytes||bytes>XR_RAM_BYTES-2*XR_PAGE_SIZE)return false;
    uint32_t allocation,total,usable=(bytes+XR_PAGE_SIZE-1)&~(XR_PAGE_SIZE-1);
    if(!alloc_kind(p,0,usable+2*XR_PAGE_SIZE,XR_PAGE_SIZE,GUESTSTACK,0,UINT32_MAX,&allocation,&total))return false;
    *base=allocation+XR_PAGE_SIZE;*actual=total-2*XR_PAGE_SIZE;return true;
}
bool xr_pages_free_guest_stack(XrGuestPages *p,uint32_t base,uint32_t actual){
    if(base<XR_PAGE_SIZE||!actual||(actual&(XR_PAGE_SIZE-1))||(uint64_t)base+actual+XR_PAGE_SIZE>XR_KERNEL_DATA_BASE)return false;
    return free_kind(p,base-XR_PAGE_SIZE,GUESTSTACK,base+actual+XR_PAGE_SIZE);
}
bool xr_pages_allocation_info(XrGuestPages *p,uint32_t a,uint32_t *bytes){
    if(!p||!bytes)return false;
    a=page_alias(a);
    if(a<p->start||a>=p->start+p->count*XR_PAGE_SIZE)return false;
    uint32_t i=(a-p->start)/XR_PAGE_SIZE;OSLockMutex(&p->lock);
    bool ok=p->run[i]!=0;if(ok){while(i&&p->run[i]==CONT)i--;*bytes=p->run[i]*XR_PAGE_SIZE;}
    OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_query(XrGuestPages *p,uint32_t a,uint32_t *base,uint32_t *alloc,uint32_t *bytes,bool *committed){
    uint32_t out[7];if(!base||!alloc||!bytes||!committed||!xr_pages_vm_query(p,a,out))return false;
    *base=out[0];*alloc=out[1];*bytes=out[3];*committed=out[4]==0x1000;return true;
}
static unsigned run_base(XrGuestPages *p,unsigned i){while(i&&p->run[i]==CONT)i--;return i;}
static bool is_committed(XrGuestPages *p,unsigned i){return p->run[i]&&(p->kind[run_base(p,i)]!=NTVIRTUAL||p->committed[i]);}
bool xr_pages_dma_acquire(XrGuestPages *p,uint32_t phys,uint32_t *lo,uint32_t *hi){
    if(!p||!lo||!hi||phys<p->start||phys>=p->start+p->count*XR_PAGE_SIZE)return false;
    OSLockMutex(&p->lock);
    unsigned i=run_base(p,(phys-p->start)/XR_PAGE_SIZE),n=p->run[i];
    unsigned kind=p->kind[i];bool ok=n&&n!=CONT&&(kind==CONTIGUOUS||kind==VIRTUAL||kind==NTVIRTUAL||kind==POOL);
    uint32_t a=p->start+i*XR_PAGE_SIZE,end=a+n*XR_PAGE_SIZE;
    if(ok)ok=xr_memory_access(p->memory,a,end-a,XR_ACCESS_READ);
    if(ok)for(unsigned j=0;j<n;j++)if(!is_committed(p,i+j)||p->pins[i+j]==UINT16_MAX){ok=false;break;}
    if(ok){for(unsigned j=0;j<n;j++)p->pins[i+j]++;*lo=a;*hi=end;}
    OSUnlockMutex(&p->lock);return ok;
}
void xr_pages_dma_release(XrGuestPages *p,uint32_t lo,uint32_t hi){if(hi>lo)xr_pages_pin(p,lo,hi-lo,true);}
bool xr_pages_pin_spill_report(XrGuestPages *p,uint32_t phys){
    if(!p||(phys&15)||phys<p->start||phys>=p->start+p->count*XR_PAGE_SIZE)return false;
    unsigned i=(phys-p->start)/XR_PAGE_SIZE;
    OSLockMutex(&p->lock);
    unsigned owner=run_base(p,i);
    bool ok=p->kind[owner]==CONTIGUOUS&&(p->spill[owner/32]&(1u<<(owner%32)))&&
        is_committed(p,i)&&p->pins[i]!=UINT16_MAX&&
        phys-p->start-owner*XR_PAGE_SIZE+16<=p->requested[owner];
    if(ok)p->pins[i]++;
    OSUnlockMutex(&p->lock);
    return ok;
}
bool xr_pages_pin(XrGuestPages *p,uint32_t a,uint32_t bytes,bool unlock){
    if(!p||!bytes)return false;
    uint32_t original=a;a=page_alias(a);
    if(a<p->start){
        /* Image and reserved kernel DMA pages are permanent, not managed
         * allocations. Access rights still reject guard/virtual NULL. */
        return (uint64_t)a+bytes<=p->start&&
            xr_memory_access(p->memory,original,bytes,XR_ACCESS_READ|XR_ACCESS_WRITE)&&
            (a>=XR_PAGE_SIZE||original>=PHYS);
    }
    if((uint64_t)a+bytes>(uint64_t)p->start+p->count*XR_PAGE_SIZE)return false;
    uint32_t first=(a-p->start)/XR_PAGE_SIZE,last=(a-p->start+bytes-1)/XR_PAGE_SIZE;
    OSLockMutex(&p->lock);bool ok=true;
    for(uint32_t i=first;i<=last;i++){
        unsigned owner=run_base(p,i);
        if(!is_committed(p,i)||(p->kind[owner]==GUESTSTACK&&(i==owner||i==owner+p->run[owner]-1))||
           (unlock?!p->pins[i]:p->pins[i]==UINT16_MAX)){ok=false;break;}
    }
    if(ok)for(uint32_t i=first;i<=last;i++){if(unlock)p->pins[i]--;else p->pins[i]++;}
    OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_mark_persistent(XrGuestPages *p,uint32_t a,uint32_t bytes,bool persist){
    if(!p||a<PHYS||a>=PHYS+XR_RAM_BYTES||(a&(XR_PAGE_SIZE-1))||!bytes)return false;
    a-=PHYS;if(a<p->start||a>=p->start+p->count*XR_PAGE_SIZE)return false;
    unsigned i=(a-p->start)/XR_PAGE_SIZE;OSLockMutex(&p->lock);
    bool ok=p->kind[i]==CONTIGUOUS&&p->run[i]&&p->run[i]!=CONT&&(bytes==p->requested[i]||bytes==p->run[i]*XR_PAGE_SIZE);
    if(ok)p->persistent[i]=persist;
    OSUnlockMutex(&p->lock);return ok;
}
bool xr_pages_request_reboot(XrGuestPages *p){
    if(!p)return false;
    OSLockMutex(&p->lock);
    if(!p->snapshot)p->snapshot=calloc(p->count,sizeof *p->snapshot);
    p->reboot=p->snapshot!=NULL;bool ok=p->reboot;OSUnlockMutex(&p->lock);return ok;
}
static bool protection_valid(uint32_t prot){return prot==1||prot==2||prot==4||prot==0x10||prot==0x20||prot==0x40;}
bool xr_pages_protect(XrGuestPages *p,uint32_t a,uint32_t bytes,uint32_t prot){
    if(!p||!p->memory->page_protect||!bytes||!protection_valid(prot))return false;
    a=page_alias(a);
    if(a<p->start||(uint64_t)a+bytes>(uint64_t)p->start+p->count*XR_PAGE_SIZE)return false;
    uint32_t first=(a-p->start)/XR_PAGE_SIZE,last=(a-p->start+bytes-1)/XR_PAGE_SIZE,base=first;
    OSLockMutex(&p->lock);while(base&&p->run[base]==CONT)base--;
    bool ok=p->run[base]&&p->run[base]!=CONT&&(p->kind[base]==VIRTUAL||p->kind[base]==CONTIGUOUS||p->kind[base]==NTVIRTUAL)&&last<base+p->run[base];
    if(ok)for(unsigned i=first;i<=last;i++)if(p->pins[i]||!is_committed(p,i)){ok=false;break;}
    if(ok)for(unsigned i=first;i<=last;i++)__atomic_store_n(p->memory->page_protect+p->start/4096+i,(uint8_t)prot,__ATOMIC_RELEASE);
    OSUnlockMutex(&p->lock);return ok;
}
uint32_t xr_pages_protection(XrGuestPages *p,uint32_t a){
    uint32_t size;if(!xr_pages_allocation_info(p,a,&size))return 1;
    uint8_t prot=__atomic_load_n(p->memory->page_protect+(a&(XR_RAM_BYTES-1))/4096,__ATOMIC_ACQUIRE);return prot?prot:4;
}
/* Reserve/commit are tracked separately, even though the backing MEM2
 * allocation is already physically present. Uncommitted pages deny access. */
enum { VM_COMMIT=0x1000,VM_RESERVE=0x2000,VM_DECOMMIT=0x4000,VM_RELEASE=0x8000,VM_TOP_DOWN=0x100000,VM_NOZERO=0x800000 };
static bool vm_span(XrGuestPages *p,uint32_t a,uint32_t bytes,unsigned *first,unsigned *count){
    if(!p||!bytes||a<p->start||(uint64_t)a+bytes>(uint64_t)p->start+p->count*XR_PAGE_SIZE)return false;
    *first=(a-p->start)/XR_PAGE_SIZE;
    *count=(unsigned)(((uint64_t)(a&(XR_PAGE_SIZE-1))+bytes+XR_PAGE_SIZE-1)/XR_PAGE_SIZE);
    return *count<=p->count-*first;
}
static void vm_protect(XrGuestPages *p,unsigned i,unsigned prot){
    __atomic_store_n(p->memory->page_protect+p->start/XR_PAGE_SIZE+i,(uint8_t)prot,__ATOMIC_RELEASE);
}
XrNtStatus xr_pages_vm_allocate(XrGuestPages *p,uint32_t *base,uint32_t *bytes,uint32_t zero_bits,uint32_t type,uint32_t protect){
    if(!p||!base||!bytes||!*bytes||zero_bits>21||!protection_valid(protect))return XR_NT_INVALID_PARAMETER;
    if(!(type&(VM_RESERVE|VM_COMMIT))||(type&~(VM_RESERVE|VM_COMMIT|VM_TOP_DOWN|VM_NOZERO)))return XR_NT_NOT_SUPPORTED;
    /* MEM_NOZERO is a permitted allocation hint; zero fresh pages anyway to avoid exposing stale guest data. */
    uint32_t a=*base,n=*bytes;unsigned first=0,count=0;
    uint64_t ceiling=(uint64_t)(UINT32_MAX>>zero_bits)+1;
    bool reserve=(type&VM_RESERVE)||!a,commit=(type&VM_COMMIT)!=0;
    if(a){if(!vm_span(p,a,n,&first,&count))return XR_NT_INVALID_PARAMETER;}
    else{if(n>XR_RAM_BYTES)return XR_NT_NO_MEMORY;count=(n+XR_PAGE_SIZE-1)/XR_PAGE_SIZE;}
    if(!count||count>p->count)return XR_NT_NO_MEMORY;
    OSLockMutex(&p->lock);XrNtStatus st=XR_NT_NO_MEMORY;
    bool report=false;unsigned free_pages=0,largest=0,reserved=0,streak=0;
    if(reserve){
        bool found=false;
        for(unsigned step=0;step<=p->count-count;step++){
            unsigned i=a?first:((type&VM_TOP_DOWN)?p->count-count-step:step);
            if(i<=p->count-count&&(uint64_t)p->start+(i+count)*XR_PAGE_SIZE<=ceiling){
                unsigned j=0;while(j<count&&!p->run[i+j])j++;
                if(j==count){first=i;found=true;break;}
            }
            if(a)break;
        }
        if(!found){
            if(a)st=0xc0000018u;
            else if(p->vm_oom_trace<8){
                p->vm_oom_trace++;report=true;
                for(unsigned i=0;i<p->count;i++){
                    if(!p->run[i]&&(uint64_t)p->start+(i+1)*XR_PAGE_SIZE<=ceiling){free_pages++;if(++streak>largest)largest=streak;}
                    else streak=0;
                    if(p->kind[i]==NTVIRTUAL)for(unsigned j=0;j<p->run[i];j++)if(!p->committed[i+j])reserved++;
                }
            }
            goto done;
        }
        p->run[first]=count;p->kind[first]=NTVIRTUAL;p->requested[first]=count*XR_PAGE_SIZE;p->allocation_protect[first]=protect;
        for(unsigned j=1;j<count;j++)p->run[first+j]=CONT;
    }else{
        unsigned owner=run_base(p,first);
        if(p->kind[owner]!=NTVIRTUAL||first+count>owner+p->run[owner]){st=0xc0000018u;goto done;}
        if((uint64_t)p->start+(first+count)*XR_PAGE_SIZE>ceiling){st=XR_NT_INVALID_PARAMETER;goto done;}
        /* Recommit preserves existing protection. */
    }
    for(unsigned j=0;j<count;j++){
        unsigned i=first+j;
        if(commit){
            if(!p->committed[i]){memset(p->memory->ram+p->start+i*XR_PAGE_SIZE,0,XR_PAGE_SIZE); p->committed[i]=1;vm_protect(p,i,protect);}
        }else vm_protect(p,i,1);
    }
    *base=p->start+first*XR_PAGE_SIZE;*bytes=count*XR_PAGE_SIZE;st=XR_NT_OK;
done:OSUnlockMutex(&p->lock);
    if(report)xr_telemetry_note("telemetry=vm_reserve_oom bytes=%08x type=%08x free_pages=%u largest_run=%u uncommitted_reserved=%u arena_pages=%u",n,type,free_pages,largest,reserved,p->count);
    return st;
}
XrNtStatus xr_pages_vm_free(XrGuestPages *p,uint32_t *base,uint32_t *bytes,uint32_t type){
    if(!p||!base||!bytes||!*base)return XR_NT_INVALID_PARAMETER;
    if(type!=VM_RELEASE&&type!=VM_DECOMMIT)return XR_NT_NOT_SUPPORTED;
    uint32_t a=*base,n=*bytes;unsigned first,count;
    if(type==VM_RELEASE&&(n||(a&(XR_PAGE_SIZE-1))))return XR_NT_INVALID_PARAMETER;
    if(!vm_span(p,a,n?n:1,&first,&count))return XR_NT_INVALID_PARAMETER;
    OSLockMutex(&p->lock);XrNtStatus st=XR_NT_INVALID_PARAMETER;
    unsigned owner=run_base(p,first);
    if(p->kind[owner]!=NTVIRTUAL)goto done;
    if(type==VM_RELEASE||!n){if(first!=owner||a!=p->start+owner*XR_PAGE_SIZE)goto done;count=p->run[owner];}
    if(first+count>owner+p->run[owner])goto done;
    for(unsigned j=0;j<count;j++)if(p->pins[first+j]){st=XR_NT_ACCESS_DENIED;goto done;}
    for(unsigned j=0;j<count;j++){p->committed[first+j]=0;vm_protect(p,first+j,type==VM_RELEASE?0:1);}
    if(type==VM_RELEASE){memset(p->run+owner,0,count*sizeof *p->run);p->kind[owner]=0;p->requested[owner]=0;p->allocation_protect[owner]=0;*base=0;*bytes=0;}
    else{*base=p->start+first*XR_PAGE_SIZE;*bytes=count*XR_PAGE_SIZE;}
    st=XR_NT_OK;
done:OSUnlockMutex(&p->lock);return st;
}
bool xr_pages_vm_query(XrGuestPages *p,uint32_t a,uint32_t out[7]){
    if(!p||!out||a<p->start||a>=p->start+p->count*XR_PAGE_SIZE)return false;
    unsigned i=(a-p->start)/XR_PAGE_SIZE,owner,j,end;OSLockMutex(&p->lock);
    if(!p->run[i]){
        j=i;while(j&&!p->run[j-1])j--;end=i+1;while(end<p->count&&!p->run[end])end++;
        uint32_t r[]={p->start+j*XR_PAGE_SIZE,0,0,(end-j)*XR_PAGE_SIZE,0x10000,0,0};memcpy(out,r,sizeof r);
    }else{
        owner=run_base(p,i);j=i;end=owner+p->run[owner];
        bool ntvirtual=p->kind[owner]==NTVIRTUAL;bool committed=!ntvirtual||p->committed[i];uint32_t prot=__atomic_load_n(p->memory->page_protect+p->start/XR_PAGE_SIZE+i,__ATOMIC_ACQUIRE);
        if(!prot)prot=4;
        /* Query groups adjacent pages of the same allocation, state, protection. */
        while(j>owner&&(!ntvirtual||p->committed[j-1])==committed){uint32_t x=__atomic_load_n(p->memory->page_protect+p->start/XR_PAGE_SIZE+j-1,__ATOMIC_ACQUIRE);if((x?x:4)!=prot)break;j--;}
        unsigned k=i+1;while(k<end&&(!ntvirtual||p->committed[k])==committed){uint32_t x=__atomic_load_n(p->memory->page_protect+p->start/XR_PAGE_SIZE+k,__ATOMIC_ACQUIRE);if((x?x:4)!=prot)break;k++;}
        uint32_t r[]={p->start+j*XR_PAGE_SIZE,p->start+owner*XR_PAGE_SIZE,p->allocation_protect[owner]?p->allocation_protect[owner]:4,(k-j)*XR_PAGE_SIZE,committed?VM_COMMIT:VM_RESERVE,committed?prot:0,0x20000};memcpy(out,r,sizeof r);
    }
    OSUnlockMutex(&p->lock);return true;
}
bool xr_pages_statistics(XrGuestPages *p,uint32_t out[9]){
    if(!p||!out)return false;
    memset(out,0,9*sizeof *out);out[0]=36;out[1]=XR_RAM_BYTES/XR_PAGE_SIZE;
    OSLockMutex(&p->lock);
    for(uint32_t i=0;i<p->count;i++){
        if(!p->run[i]){out[2]++;continue;}
        if(p->run[i]==CONT)continue;
        uint32_t n=p->run[i];
        if(p->kind[i]==VIRTUAL){out[3]+=n*XR_PAGE_SIZE;out[4]+=n*XR_PAGE_SIZE;}
        else if(p->kind[i]==NTVIRTUAL){out[4]+=n*XR_PAGE_SIZE;for(unsigned j=0;j<n;j++){if(p->committed[i+j])out[3]+=XR_PAGE_SIZE;else out[2]++;}}
        else if((p->kind[i]==POOL||p->kind[i]==DEVICE))out[6]+=n;
        else if(p->kind[i]==KSTACK||p->kind[i]==GUESTSTACK)out[7]+=n;
    }
    OSUnlockMutex(&p->lock);return true;
}
