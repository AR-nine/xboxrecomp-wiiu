#include "xr_boot.h"
#include "xr_icall.h"
#include "xr_game_hle.h"
#include <stdatomic.h>
#include "xr_kernel_data.h"
#include "xr_ram_scalar.h"
#include "xr_telemetry.h"
#include <stdlib.h>
#include <string.h>
#define TOKEN UINT32_C(0xfe000000)
#define TOKEN_END UINT32_C(0xfe004000)
static bool valid_slot(OSThreadSpecificID s){return s>=OS_THREAD_SPECIFIC_0&&s<=OS_THREAD_SPECIFIC_13;}
bool xr_guest_attach(XrGuestThread *t,OSThreadSpecificID s){if(!t||!t->fs||!valid_slot(s)||OSGetThreadSpecific(s))return false;OSSetThreadSpecific(s,t);return true;}
bool xr_guest_detach(XrGuestThread *t,OSThreadSpecificID s){if(!t||!valid_slot(s)||OSGetThreadSpecific(s)!=t)return false;OSSetThreadSpecific(s,NULL);return true;}
XrGuestThread *xr_guest_current(OSThreadSpecificID s){return valid_slot(s)?OSGetThreadSpecific(s):NULL;}
static bool init_thread(XrGuestThread *t,XrMemory *m,XrGuestPages *pages,uint32_t stack_bytes,uint32_t src,uint32_t bytes,uint32_t zeros,bool xbe,uint32_t requested){
    if(!t||t->fs||!m||!pages||bytes>65536||zeros>65536-bytes||stack_bytes<32768||stack_bytes>8*1024*1024||bytes+zeros>stack_bytes-16384)return false;
    /* Xbox XAPI indexes backwards from NtTib.StackBase. TlsDataSize is
       the entire block (including the first pointer), not extra zero-fill. */
    uint32_t block=((bytes+zeros+15)&~15u)+(xbe?4:0);
    if(xbe&&requested){if((requested&3)||requested>65536||requested<bytes+zeros+4)return false;block=requested;}
    if(block>stack_bytes-16384||(xbe&&block>65536))return false;
    void *from=bytes?xr_ram_span(m,src,bytes):NULL;if(bytes&&(!src||!from))return false;
    uint32_t stack=0,actual=0,pcr=0;if(!xr_pages_alloc_guest_stack(pages,stack_bytes+XR_GUEST_STACK_HEADROOM,&stack,&actual))return false;
    if(!xr_pages_alloc(pages,0,4096,4096,false,&pcr,NULL)){xr_pages_free_guest_stack(pages,stack,actual);return false;}
    /* Keep FS:[4] and the negative TLS index relative to the logical top.
       The extra page is ordinary RW guest memory, not TLS or a guard. */
    uint32_t top=stack+actual-XR_GUEST_STACK_HEADROOM,tls=top-block,prcb=pcr+0x400,kthread=pcr+0x800;
    /* A directory with zero image data still has a pointer slot. Keep its
       empty data pointer in mapped storage rather than in the upper guard. */
    uint32_t data=xbe?(block==4?tls-16:tls+4):tls;
    uint32_t sp=xbe&&block==4?data:tls;
    if(block)memset(xr_ram_span(m,sp,top-sp),0,top-sp);
    if(bytes)memmove(xr_ram_span(m,data,bytes),from,bytes);
    memset(t,0,sizeof *t);t->memory=m;t->pages=pages;t->stack=stack;t->stack_size=actual;t->fs=t->pcr=pcr;t->prcb=prcb;t->kthread=kthread;t->tls=tls;t->frame.esp=sp;t->eflags=0x202;t->tls_source=src;t->tls_bytes=bytes;t->tls_zero=zeros;t->tls_xbe=xbe;t->tls_block_bytes=block;
    xr_guest_store(m,pcr,4,0xffffffffu);xr_guest_store(m,pcr+4,4,top);xr_guest_store(m,pcr+8,4,stack);
    xr_guest_store(m,pcr+0x18,4,pcr);xr_guest_store(m,pcr+0x20,4,prcb);xr_guest_store(m,pcr+0x28,4,kthread);
    xr_guest_store(m,kthread+0x28,4,tls);if(xbe)xr_guest_store(m,tls,4,data);return true;
}
bool xr_thread_guest_init(XrGuestThread *t,XrMemory *m,XrGuestPages *pages,uint32_t stack,uint32_t src,uint32_t n,uint32_t z){return init_thread(t,m,pages,stack,src,n,z,false,0);}
bool xr_thread_guest_init_xbe(XrGuestThread *t,XrMemory *m,XrGuestPages *pages,uint32_t stack,uint32_t src,uint32_t n,uint32_t z){return init_thread(t,m,pages,stack,src,n,z,true,0);}
bool xr_thread_guest_init_child(XrGuestThread *t,const XrGuestThread *parent,uint32_t stack,uint32_t requested){
    if(!parent||!parent->fs||requested>65536)return false;
    if(parent->tls_xbe)return init_thread(t,parent->memory,parent->pages,stack,parent->tls_source,parent->tls_bytes,parent->tls_zero,true,requested?requested:parent->tls_block_bytes);
    uint32_t total=parent->tls_bytes+parent->tls_zero;
    return init_thread(t,parent->memory,parent->pages,stack,parent->tls_source,parent->tls_bytes,parent->tls_zero+(requested>total?requested-total:0),false,0);
}
bool xr_thread_guest_init_tls_directory(XrGuestThread *t,XrMemory *m,XrGuestPages *pages,uint32_t stack,uint32_t dir){
    if(!dir||dir>=XR_RAM_BYTES||24>XR_RAM_BYTES-dir||!xr_ram_span(m,dir,24))return false;
    uint64_t d[6];for(unsigned i=0;i<6;i++)if(!xr_guest_load(m,dir+4*i,4,&d[i]))return false;
    if(d[1]<d[0]||d[1]>XR_RAM_BYTES||d[2]==0||d[2]>XR_RAM_BYTES-4||!xr_ram_span(m,(uint32_t)d[2],4))return false;
    if(d[3]){uint64_t callback;if(d[3]>XR_RAM_BYTES-4||!xr_guest_load(m,(uint32_t)d[3],4,&callback)||callback)return false;}
    if(!xr_thread_guest_init_xbe(t,m,pages,stack,(uint32_t)d[0],(uint32_t)(d[1]-d[0]),(uint32_t)d[4]))return false;
    if(!xr_guest_store(m,(uint32_t)d[2],4,0u-t->tls_block_bytes/4)){xr_thread_guest_destroy(t);return false;}
    return true;
}
void xr_thread_guest_destroy(XrGuestThread *t){if(t&&t->fs){xr_pages_free(t->pages,t->pcr,false);xr_pages_free_guest_stack(t->pages,t->stack,t->stack_size);memset(t,0,sizeof *t);}}
static bool fs_ok(XrGuestThread *t,uint32_t o,unsigned n){return t&&t->fs&&(n==1||n==2||n==4||n==8)&&o<=0x400-n;}
bool xr_fs_load(XrGuestThread *t,uint32_t o,unsigned n,uint64_t *v){return fs_ok(t,o,n)&&xr_guest_load(t->memory,t->fs+o,n,v);}
bool xr_fs_store(XrGuestThread *t,uint32_t o,unsigned n,uint64_t v){return fs_ok(t,o,n)&&xr_guest_store(t->memory,t->fs+o,n,v);}
typedef struct {uint32_t address;XrNativeGuestFn fn;void *context;XrManualGuestFn manual,hook;} Entry;
/* x86 entries can start at any byte. A populated page holds relative
 * indices into the sealed entry array. A single-target page needs only
 * its base pointer. No host targets are written to guest memory. */
enum { PAGE_BITS=12, PAGE_SLOTS=1u<<PAGE_BITS };
typedef struct {Entry *base;uint16_t *slots;} CallPage;
struct XrIcallTable{
    unsigned capacity,count;bool sealed,installed;Entry *entries;
    CallPage *pages;
    uint32_t first_page,page_count;
};
static void free_pages(XrIcallTable *t){
    for(unsigned i=0;i<t->page_count;i++)free(t->pages[i].slots);
    free(t->pages);t->pages=NULL;t->page_count=0;
}
XrIcallTable *xr_icall_create(unsigned cap){if(!cap||cap>1000000)return NULL;XrIcallTable *t=xr_boot_calloc("icall",1,sizeof *t);if(!t)return NULL;t->entries=xr_boot_calloc("icall_entries",cap,sizeof *t->entries);if(!t->entries){free(t);return NULL;}t->capacity=cap;return t;}
void xr_icall_destroy(XrIcallTable *t){if(t){free_pages(t);free(t->entries);free(t);}}
bool xr_icall_add(XrIcallTable *t,uint32_t a,XrNativeGuestFn f,void *ctx){if(!t||t->sealed||!f||!a||a>=TOKEN||t->count==t->capacity)return false;t->entries[t->count++]=(Entry){.address=a,.fn=f,.context=ctx};return true;}
bool xr_icall_add_manual(XrIcallTable *t,uint32_t a,XrManualGuestFn f){if(!t||t->sealed||!f||!a||a>=TOKEN||t->count==t->capacity)return false;t->entries[t->count++]=(Entry){.address=a,.manual=f};return true;}
/* Registration is a short, exclusive startup transaction. Runtime
 * lookups use only the sealed per-program table. No global hook cache. */
static _Atomic(OSThread *) installer;
static XrIcallTable *install_table;
static bool invalid_hook;
bool xr_register_hle_hook(uint32_t va,XrManualGuestFn native_fn){
    OSThread *self=OSGetCurrentThread();
    if(!self||atomic_load(&installer)!=self||!install_table)return false;
    if(va&&va<TOKEN&&native_fn){
        for(unsigned i=0;i<install_table->count;i++){
            Entry *e=&install_table->entries[i];
            if(e->address!=va)continue;
            if(e->hook)break;
            e->hook=native_fn;
            return true;
        }
    }
    invalid_hook=true;
    return false;
}
bool xr_icall_install_hle(XrIcallTable *t,bool (*install)(void)){
    if(!t||!install||t->sealed||t->installed)return false;
    OSThread *expected=NULL,*self=OSGetCurrentThread();
    if(!self||!atomic_compare_exchange_strong(&installer,&expected,self))return false;
    install_table=t;invalid_hook=false;
    bool ok=install()&&!invalid_hook;
    install_table=NULL;
    for(unsigned i=0;i<t->count;i++){
        Entry *e=&t->entries[i];
        if(!ok)e->hook=NULL;
        else if(e->hook)e->manual=e->hook;
    }
    t->installed=ok;
    atomic_store(&installer,NULL);
    return ok;
}
static int cmp(const void *a,const void *b){uint32_t x=((const Entry *)a)->address,y=((const Entry *)b)->address;return x<y?-1:x!=y;}
bool xr_icall_seal(XrIcallTable *t){
    if(!t||t->sealed)return false;
    if(!t->count){t->sealed=true;return true;}
    qsort(t->entries,t->count,sizeof *t->entries,cmp);
    for(unsigned i=1;i<t->count;i++)
        if(t->entries[i-1].address==t->entries[i].address)return false;
    t->first_page=t->entries[0].address>>PAGE_BITS;
    unsigned n=(t->entries[t->count-1].address>>PAGE_BITS)-t->first_page+1;
    t->pages=xr_boot_calloc("icall_pages",n,sizeof *t->pages);
    if(!t->pages)return false;
    t->page_count=n;
    for(unsigned i=0;i<t->count;i++){
        Entry *e=t->entries+i;
        CallPage *p=t->pages+((e->address>>PAGE_BITS)-t->first_page);
        if(!p->base){p->base=e;continue;}
        if(!p->slots){
            p->slots=xr_boot_calloc("icall_slots",PAGE_SLOTS,sizeof *p->slots);
            if(!p->slots){free_pages(t);return false;}
        }
        /* Empty slots also map to the first entry. The exact address
         * comparison below distinguishes them without a sentinel. */
        p->slots[e->address&(PAGE_SLOTS-1)]=(uint16_t)(e-p->base);
    }
    t->sealed=true;
    return true;
}
static inline Entry *find(XrIcallTable *t,uint32_t a){
    if(!t||!t->sealed)return NULL;
    uint32_t i=(a>>PAGE_BITS)-t->first_page;
    if(i>=t->page_count)return NULL;
    const CallPage *p=t->pages+i;
    Entry *e=p->base;
    if(p->slots)e+=p->slots[a&(PAGE_SLOTS-1)];
    return e&&e->address==a?e:NULL;
}
XrManualGuestFn xr_lookup_hle_hook(XrIcallTable *t,uint32_t a){
    Entry *e=find(t,a);
    return e?e->hook:NULL;
}
bool xr_icall_has_target(XrIcallTable *t,uint32_t a){return find(t,a)!=NULL;}
XrManualGuestFn xr_icall_lookup_manual(XrIcallTable *t,uint32_t a){Entry *e=find(t,a);return e?e->manual:NULL;}
bool xr_thunks_bind(XrMemory *m,uint32_t a,unsigned count){if(!a||!count||count>4096||!xr_ram_span(m,a,count*4))return false;
    for(unsigned i=0;i<count;i++){uint64_t u;if(!xr_guest_load(m,a+4*i,4,&u)||(u&0xfffff000u)!=0x80000000u||(!xr_import_supported((unsigned)u&4095)&&!xr_kernel_data_address(m,(unsigned)u&4095)))return false;}
    for(unsigned i=0;i<count;i++){uint64_t u;xr_guest_load(m,a+4*i,4,&u);unsigned ord=(unsigned)u&4095;uint32_t data=xr_kernel_data_address(m,ord);xr_guest_store(m,a+4*i,4,data?data:TOKEN+4*ord);}return true;
}
bool xr_icall(XrIcallTable *t,XrImports *r,XrGuestThread *thread,uint32_t target){if(!thread||!r||thread->memory!=r->memory)return false;
    if(target>=TOKEN&&target<TOKEN_END&&!(target&3))return xr_import_dispatch_ecx(r,(target-TOKEN)/4,&thread->frame,thread->ecx);
    Entry *e=find(t,target);if(!e)return false;
    /* Never cache the execute permission. VirtualProtect may change it
     * between two calls to the same translated function. */
    XrMemory *m=thread->memory;
    if(target<XR_KERNEL_DATA_BASE&&m&&m->ram){
        if(m->page_protect){
            uint8_t page=__atomic_load_n(m->page_protect+(target>>12),__ATOMIC_ACQUIRE);
            if(!(xr_ram_protection_rights(page)&XR_ACCESS_EXECUTE))return false;
        }
    }else if(!xr_memory_access(m,target,1,XR_ACCESS_EXECUTE))return false;
    xr_telemetry_guest_target(target); /* before entering potentially nonreturning guest code */
    if(e->manual){e->manual();return true;}
    return e->fn(thread,e->context);
}
